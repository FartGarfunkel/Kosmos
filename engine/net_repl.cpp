// net_repl.cpp: replication, both sides (the protocol is described at the top of net.cpp). Main thread only.
//  Server tick: entities born and gone (gone -> DESTROY to whoever has them); this machine's terrain edits and grid
//  voxels -> TEDIT / VEDIT in log order; component fields that changed (10 Hz) get versions; the world for machines
//  that just said hello; then interest management sends each machine its spawns, field patches and snapshots
//  (net_scope.cpp).
//  Client tick: the same detection for what this machine changed (sent to the server, which orders it, applies it and
//  passes it on), and the transforms of the entities it owns and does not predict, unreliable, with the snapshot acks.
#include <enet/enet.h>

#include <algorithm>

#include "flight.h"
#include "physics_components.h"
#include "net_internal.h"
#include "streaming.h"
#include "terrain_edits.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }
bool isPlayerEntity(const Entity& e) {
  auto* s = e.get<Script>();
  return s && (s->behaviour == "Player" || s->behaviour == "Character");
}
static bool isPlayer(const Entity& e) { return isPlayerEntity(e); }
bool ownsHere(const Entity& e) {
  auto* n = e.get<NetObject>();
  return !n || n->owner == S().me;
}
void giveBack(u32 id) {
  State& st = S();
  Entity* e = sc().get(id);
  auto* n = e ? e->get<NetObject>() : nullptr;
  if (st.role != NetRole::Client || !n || n->owner != st.me) return;
  n->owner = 0;
  Rep& rep = st.reps[id];
  rep.interp.reset();
  rep.interpParent = e->parent;
  rebase(*e, rep);
}
static bool inRange(u32 id, u32 peer) { return peer == 0 ? id < (1u << ID_SHIFT) : (id >> ID_SHIFT) == peer; }
static Terrain* terrainOf(u32 id) {
  Entity* e = sc().get(id);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  return t && t->rt ? t : nullptr;
}

// ---- component fields on the wire: each field's raw value by its reflected type --------------------------------------
static void putField(Writer& w, void* c, const Field& f) {
  void* p = f.ptr(c);
  switch (f.type) {
    case FieldType::Bool: w.u8_(*(bool*)p ? 1 : 0); break;
    case FieldType::Int: w.svar(*(int*)p); break;
    case FieldType::Enum: w.u8_(*(u8*)p); break;
    case FieldType::Float: w.f32(*(float*)p); break;
    case FieldType::Double:
    case FieldType::Angle: w.f64(*(double*)p); break;
    case FieldType::U64: w.var(*(u64*)p); break;
    case FieldType::Vec3:
    case FieldType::Color: w.raw(p, sizeof(vec3)); break;
    case FieldType::DVec3: w.raw(p, sizeof(dvec3)); break;
    case FieldType::String: w.str(*(std::string*)p); break;
  }
}
static void getField(Reader& r, void* c, const Field& f) {
  void* p = f.ptr(c);
  switch (f.type) {
    case FieldType::Bool: *(bool*)p = r.u8_() != 0; break;
    case FieldType::Int: *(int*)p = (int)r.svar(); break;
    case FieldType::Enum: *(u8*)p = r.u8_(); break;
    case FieldType::Float: *(float*)p = r.f32(); break;
    case FieldType::Double:
    case FieldType::Angle: *(double*)p = r.f64(); break;
    case FieldType::U64: *(u64*)p = r.var(); break;
    case FieldType::Vec3:
    case FieldType::Color: r.raw(p, sizeof(vec3)); break;
    case FieldType::DVec3: r.raw(p, sizeof(dvec3)); break;
    case FieldType::String: *(std::string*)p = r.str(); break;
  }
}
// Extra save data beyond the fields (Script props...) travels as a msgpack merge patch. Terrain edits and grid voxels
// have messages of their own. A Script's props.local is the player's split-screen index on its own machine: never sent.
static bool extrasTravel(const std::string& type) { return type != Terrain::TYPE && type != Grid::TYPE; }
static json extrasOf(Component* c) {
  json j = json::object();
  c->save(j);
  if (!strcmp(c->typeName(), Script::TYPE) && j.contains("props") && j["props"].is_object()) j["props"].erase("local");
  return j;
}
static json mergeDiff(const json& a, const json& b) {   // RFC 7386 patch taking a to b
  if (!a.is_object() || !b.is_object()) return b;
  json p = json::object();
  for (auto& [k, v] : b.items()) {
    auto it = a.find(k);
    if (it == a.end()) p[k] = v;
    else if (*it != v) p[k] = it->is_object() && v.is_object() ? mergeDiff(*it, v) : v;
  }
  for (auto& [k, v] : a.items())
    if (!b.contains(k)) p[k] = nullptr;
  return p;
}
static CompBase baseOf(Component* c, const ComponentType* t) {
  CompBase b;
  for (auto& f : t->fields) {
    Writer w;
    putField(w, c, f);
    b.fields.push_back(std::move(w.b));
  }
  b.ver.assign(b.fields.size(), 0);
  b.who.assign(b.fields.size(), 0);
  if (extrasTravel(t->name)) b.extra = extrasOf(c);
  return b;
}
void rebase(Entity& e, Rep& rep) {
  rep.comps.clear();
  for (auto& c : e.comps)
    if (auto* t = componentType(c->typeName())) rep.comps[t->name] = baseOf(c.get(), t);
}

// client: a server-owned component (net::serverOwned) changed on this machine (a script, the inspector, a cheat) is put
// back to the server's last word, so what the player sees is what the server has
static u64 g_restored = 0;
static void restoreServerOwned(Component& c, const ComponentType& t, const CompBase& b) {
  const Field* changed = nullptr;
  for (size_t i = 0; i < t.fields.size() && i < b.fields.size(); i++) {
    if (b.fields[i].empty()) continue;
    Writer now;
    putField(now, &c, t.fields[i]);
    if (now.b == b.fields[i]) continue;
    Reader rr(b.fields[i].data(), b.fields[i].size());
    getField(rr, &c, t.fields[i]);
    changed = &t.fields[i];
  }
  bool extra = false;
  if (extrasTravel(t.name) && b.extra.is_object() && !b.extra.empty() && extrasOf(&c) != b.extra) {
    c.load(sc(), b.extra);
    extra = true;
  }
  if (changed || extra) {
    if (changed) c.onEdited(sc(), *changed);
    if (g_restored++ < 8) KLOG("net: %s's %s is the server's to change: put back to its values", c.entity ? c.entity->name.c_str() : "?", t.name.c_str());
  }
}

// The entity's component changes since the baseline (which it then updates): [n] then per component
// [type][op 0 change, 1 new, 2 removed][n fields][(index, value)...][has extra][msgpack merge patch]. False if none.
static bool diffEntity(Entity& e, Rep& rep, Writer& out, const std::function<void(const std::string&, int)>& changed = nullptr) {
  Writer body;
  u64 n = 0;
  std::vector<std::string> present;
  for (auto& c : e.comps) {
    const ComponentType* t = componentType(c->typeName());
    if (!t) continue;
    present.push_back(t->name);
    if (isServerOwned(t->name)) {   // the server's to change (its patches keep this baseline): a change made here goes back
      if (auto bit = rep.comps.find(t->name); bit != rep.comps.end()) restoreServerOwned(*c, *t, bit->second);
      continue;
    }
    bool fresh = !rep.comps.count(t->name);
    CompBase& b = rep.comps[t->name];
    b.fields.resize(t->fields.size());
    Writer fw;
    u64 nf = 0;
    for (size_t i = 0; i < t->fields.size(); i++) {
      Writer one;
      putField(one, c.get(), t->fields[i]);
      if (!fresh && one.b == b.fields[i]) continue;
      fw.u8_((u8)i);
      fw.raw(one.b);
      b.fields[i] = std::move(one.b);
      nf++;
      if (changed) changed(t->name, (int)i);
    }
    json patch;
    bool extra = false;
    if (extrasTravel(t->name)) {
      json ex = extrasOf(c.get());
      if (fresh) patch = ex, extra = !ex.empty();
      else if (ex != b.extra) patch = mergeDiff(b.extra, ex), extra = !patch.empty();
      b.extra = std::move(ex);
      if (extra && changed) changed(t->name, -1);
    }
    if (!fresh && !nf && !extra) continue;
    body.str(t->name);
    body.u8_(fresh ? 1 : 0);
    body.var(nf);
    body.raw(fw.b);
    body.u8_(extra ? 1 : 0);
    if (extra) body.blob(json::to_msgpack(patch));
    n++;
  }
  for (auto it = rep.comps.begin(); it != rep.comps.end();) {
    if (std::find(present.begin(), present.end(), it->first) == present.end() && !isServerOwned(it->first)) {
      body.str(it->first);
      body.u8_(2);
      n++;
      it = rep.comps.erase(it);
    } else ++it;
  }
  if (!n) return false;
  out.var(n);
  out.raw(body.b);
  return true;
}

// ops: 0 changed fields + a merge patch of the extra data, 1 a new component, 2 removed, 3 changed fields + the whole
// extra data (interest management: the client may have missed patches in between)
bool applyPatch(Reader& r, Entity& e, Rep& rep, const std::function<bool(const std::string&, int)>& skip) {
  Scene& s = sc();
  u64 n = r.var();
  for (u64 i = 0; i < n && r.ok; i++) {
    std::string type = r.str();
    u8 op = r.u8_();
    const ComponentType* t = componentType(type);
    if (!t) {
      KWARN("net: unknown component '%s' (a different build of the game?)", type.c_str());
      return false;
    }
    // skip(type, -2): the whole component is refused (a client's change to what it may not change): read past it
    bool refuseAll = skip && skip(type, -2);
    if (op == 2) {
      if (refuseAll) continue;
      if (Component* c = e.get(type)) s.removeComponent(&e, c);
      rep.comps.erase(type);
      continue;
    }
    if (refuseAll) {
      u64 nf = r.var();
      for (u64 k = 0; k < nf && r.ok; k++) {
        u8 idx = r.u8_();
        if (idx >= t->fields.size()) return r.ok = false;
        Field f = t->fields[idx];
        alignas(16) u8 tmp[64] = {};
        std::string str;
        f.ptr = [&](void*) -> void* { return f.type == FieldType::String ? (void*)&str : (void*)tmp; };
        getField(r, nullptr, f);
      }
      if (r.u8_()) r.blob();
      continue;
    }
    Component* c = e.get(type);
    if (!c) c = s.addComponent(&e, type);
    if (!c) return false;
    CompBase& b = rep.comps[type];
    if (op == 1) b = CompBase{};
    b.fields.resize(t->fields.size());
    const Field* changed = nullptr;
    u64 nf = r.var();
    for (u64 k = 0; k < nf && r.ok; k++) {
      u8 idx = r.u8_();
      if (idx >= t->fields.size()) return r.ok = false;
      if (skip && skip(type, idx)) {   // ours is newer: read past it
        Field f = t->fields[idx];
        alignas(16) u8 tmp[64] = {};
        std::string str;
        f.ptr = [&](void*) -> void* { return f.type == FieldType::String ? (void*)&str : (void*)tmp; };
        getField(r, nullptr, f);
        continue;
      }
      const u8* at = r.p;
      getField(r, c, t->fields[idx]);
      b.fields[idx].assign(at, r.p);
      changed = &t->fields[idx];
    }
    if (r.u8_()) {
      json patch = json::from_msgpack(r.blob(), true, false);
      if (patch.is_discarded()) return r.ok = false;
      if (skip && skip(type, -1)) {
        if (changed) c->onEdited(s, *changed);
        continue;
      }
      if (op == 1 || op == 3 || !b.extra.is_object()) b.extra = json::object();
      b.extra.merge_patch(patch);
      json full = b.extra;
      if (!strcmp(c->typeName(), Script::TYPE)) {   // keep this machine's own split-screen index
        auto* scr = static_cast<Script*>(c);
        if (scr->props.contains("local") && full.contains("props") && full["props"].is_object()) full["props"]["local"] = scr->props["local"];
      }
      c->load(s, full);
    }
    if (changed) c->onEdited(s, *changed);
  }
  return r.ok;
}

// ---- entities as a whole ----------------------------------------------------------------------------------------------
static NetObject* ensureNetObject(Entity& e, int owner) {
  if (auto* n = e.get<NetObject>()) return n;
  auto* n = sc().add<NetObject>(&e);
  if (n) n->owner = owner;
  return n;
}
Entity* loadEntityJson(const json& je) {
  Scene& s = sc();
  u32 id = je.value("id", 0u);
  if (!id) return nullptr;
  Entity* old = s.get(id);
  u32 oldParent = old ? old->parent : 0;
  s.loadEntity(je);
  Entity* e = s.get(id);
  if (!e) return nullptr;
  if (!old || oldParent != e->parent) {   // keep the children lists right (Scene::load does this for whole scenes)
    if (Entity* op = old ? s.get(oldParent) : nullptr) std::erase(op->children, id);
    if (Entity* p = s.get(e->parent)) {
      if (std::find(p->children.begin(), p->children.end(), id) == p->children.end()) p->children.push_back(id);
    } else e->parent = 0;
  }
  s.revision++;
  return e;
}
static void collectTree(u32 id, std::vector<u32>& out) {
  Entity* e = sc().get(id);
  if (!e) return;
  out.push_back(id);
  for (u32 k : e->children) collectTree(k, out);
}
void destroyHere(u32 id) {
  std::vector<u32> ids;
  collectTree(id, ids);
  for (u32 i : ids) {
    S().known.erase(i);
    S().reps.erase(i);
    S().journals.erase(i);
    S().opJournals.erase(i);
    S().terrains.erase(i);
  }
  sc().destroy(id);
}
static void fixIdRange() {   // a scene load (undo, stop) may move nextId: keep making ids in this machine's range
  State& st = S();
  Scene& s = sc();
  if (s.nextId >= st.idBase && s.nextId < st.idEnd) return;
  u32 m = st.idBase;
  for (auto& [id, e] : s.entities())
    if (id >= st.idBase && id < st.idEnd) m = std::max(m, id + 1);
  s.nextId = m;
}

// ---- grids: every voxel set() goes to the journal; journals are sent each tick --------------------------------------
using Cells = std::vector<std::pair<ivec3, u8>>;
static void attachJournals() {
  for (auto& [id, e] : sc().entities())
    if (Grid* g = e->get<Grid>()) {
      Journal& j = S().journals[id];
      if (!j) j = std::make_shared<Cells>();
      if (g->grid.journal != j) g->grid.journal = j;
      OpJournal& o = S().opJournals[id];
      if (!o) o = std::make_shared<std::vector<VoxelOp>>();
      if (g->grid.opJournal != o) g->grid.opJournal = o;
    }
}
static void detachJournals() {
  for (auto& [id, e] : sc().entities())
    if (Grid* g = e->get<Grid>()) g->grid.journal.reset(), g->grid.opJournal.reset();
  S().journals.clear();
  S().opJournals.clear();
}
// a shaped voxel edit on the wire: [grid][kind][box: a b | sphere: c r][material]
static void writeOp(Writer& w, u32 id, const VoxelOp& op) {
  w.var(id);
  w.u8_(op.kind);
  if (op.kind == 0) {
    for (int i = 0; i < 3; i++) w.svar(op.a[i]);
    for (int i = 0; i < 3; i++) w.svar(op.b[i]);
  } else {
    for (int i = 0; i < 3; i++) w.f32(op.c[i]);
    w.f32(op.r);
  }
  w.u8_(op.m);
}
static bool readOp(Reader& r, u32& id, VoxelOp& op) {
  id = (u32)r.var();
  op.kind = r.u8_();
  if (op.kind == 0) {
    for (int i = 0; i < 3; i++) op.a[i] = (int)r.svar();
    for (int i = 0; i < 3; i++) op.b[i] = (int)r.svar();
  } else {
    for (int i = 0; i < 3; i++) op.c[i] = r.f32();
    op.r = r.f32();
  }
  op.m = r.u8_();
  if (op.m >= Materials::MAX) op.m = 0;
  return r.ok && op.kind <= 1 && std::isfinite(op.c.x + op.c.y + op.c.z + op.r);
}
static double opVoxels(const VoxelOp& op) {   // how many voxels it touches (rate limits)
  if (op.kind == 0) {
    dvec3 d = glm::abs(dvec3(op.b - op.a)) + 1.0;
    return d.x * d.y * d.z;
  }
  return 4.19 * (double)op.r * op.r * op.r;
}
static void applyOp(u32 id, const VoxelOp& op) {   // somebody else's: not journaled back
  Entity* e = sc().get(id);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g) return;
  Journal keep = g->grid.journal;
  OpJournal keepOps = g->grid.opJournal;
  g->grid.journal.reset(), g->grid.opJournal.reset();
  g->grid.apply(op);
  g->grid.journal = keep, g->grid.opJournal = keepOps;
  S().voxelOpsIn++;
}
static void writeCells(Writer& w, u32 id, const Cells& cells, size_t from, size_t n) {
  w.var(id);
  w.var(n);
  for (size_t i = from; i < from + n; i++) {
    w.svar(cells[i].first.x), w.svar(cells[i].first.y), w.svar(cells[i].first.z);
    w.u8_(cells[i].second);
  }
}
// this machine's voxel changes on one grid, in order: single cells (VEDIT) and shaped edits (VOP: a sphere or a box
// travels as itself, not as the cells it changed), interleaved as they happened
static void flushJournal(u32 id) {
  auto it = S().journals.find(id);
  auto ot = S().opJournals.find(id);
  Cells* c = it != S().journals.end() && it->second ? it->second.get() : nullptr;
  std::vector<VoxelOp>* ops = ot != S().opJournals.end() && ot->second ? ot->second.get() : nullptr;
  if ((!c || c->empty()) && (!ops || ops->empty())) return;
  auto sendCells = [&](size_t from, size_t to) {
    for (size_t at = from; at < to; at += 2048) {
      Writer w(isServer() ? S_VEDIT : C_VEDIT);
      writeCells(w, id, *c, at, std::min<size_t>(2048, to - at));
      if (isServer()) broadcast(CH_WORLD, w);
      else toServer(CH_WORLD, w);
    }
  };
  size_t done = 0, total = c ? c->size() : 0;
  if (ops)
    for (auto& op : *ops) {
      size_t upTo = std::min<size_t>(op.cellsBefore, total);
      if (upTo > done) sendCells(done, upTo), done = upTo;
      Writer w(isServer() ? S_VOP : C_VOP);
      if (isServer()) w.u8_(0);   // (the author: 0 = the server itself)
      writeOp(w, id, op);
      if (isServer()) broadcast(CH_WORLD, w);
      else toServer(CH_WORLD, w);
      S().voxelOpsOut++;
    }
  if (total > done) sendCells(done, total);
  S().editsOut += total;
  if (c) c->clear();
  if (ops) ops->clear();
}
static bool readCells(Reader& r, u32& id, Cells& cells) {
  id = (u32)r.var();
  u64 n = r.var();
  if (n > (isServer() ? 4096u : 65536u)) return false;   // (a client's message: at most 4096 voxels)
  cells.resize(n);
  for (auto& [p, m] : cells) {
    p.x = (int)r.svar(), p.y = (int)r.svar(), p.z = (int)r.svar();
    m = r.u8_();
    if (m >= Materials::MAX) m = 0;
  }
  return r.ok;
}
static void applyCells(u32 id, const Cells& cells) {   // somebody else's: not journaled back
  Entity* e = sc().get(id);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g) return;
  Journal keep = g->grid.journal;
  g->grid.journal.reset();
  for (auto& [p, m] : cells) g->grid.set(p, m);
  g->grid.journal = keep;
  S().editsIn += cells.size();
}

// ---- terrain: the edit log in the server's order ---------------------------------------------------------------------
static void sendLog(_ENetPeer* to, u32 id, Terrain& t) {   // the live log (older edits are baked): one KED1 blob
  Writer w(S_TSYNC);
  w.var(id);
  w.blob(t.rt->logBlob(t.rt->editBase()));
  if (to) sendTo(to, CH_WORLD, w);
  else broadcast(CH_WORLD, w);
}
static void flushEditsServer(u32 id, Terrain& t) {   // this machine's new edits go out in log order
  TerrainSync& ts = S().terrains[id];
  int n = t.rt->editCount();
  if (n > ts.known)
    for (auto& e : t.rt->editsFrom(ts.known)) {
      Writer w(S_TEDIT);
      w.var(id);
      w.var((u64)ts.known++);
      w.u8_(0);
      w.var(0);
      writeEdit(w, e);
      broadcast(CH_WORLD, w);
      S().editsOut++;
    }
  else if (n < ts.known) sendLog(nullptr, id, t);   // undone or cleared here: everyone gets the whole log
  ts.known = ts.confirmed = n;
}
static void flushEditsClient(u32 id, Terrain& t) {
  TerrainSync& ts = S().terrains[id];
  int n = t.rt->editCount();
  if (n > ts.known) {
    for (auto& e : t.rt->editsFrom(ts.known)) {
      u32 seq = ++ts.seq;
      ts.pending.push_back({seq, e});
      Writer w(C_TEDIT);
      w.var(id);
      w.var(seq);
      writeEdit(w, e);
      toServer(CH_WORLD, w);
      S().editsOut++;
    }
  } else if (n < ts.known && !ts.syncing) {   // undone or cleared here: the server's log is the truth
    Writer w(C_TSYNC);
    w.var(id);
    toServer(CH_WORLD, w);
    ts.syncing = true;
  }
  ts.known = n;
}
// a server-ordered edit arrives: ours (echoed: now confirmed) or somebody else's (goes before our pending ones)
static void onEdit(u32 id, u32 index, u8 author, u32 seq, const SdfEdit& e) {
  Terrain* t = terrainOf(id);
  if (!t) return;
  flushEditsClient(id, *t);
  TerrainSync& ts = S().terrains[id];
  S().editsIn++;
  if (ts.syncing || (int)index < ts.confirmed) return;
  if ((int)index > ts.confirmed) {   // out of step (should not happen on an ordered channel): take the whole log
    Writer w(C_TSYNC);
    w.var(id);
    toServer(CH_WORLD, w);
    ts.syncing = true;
    return;
  }
  ts.confirmed++;
  if (author == S().me && !ts.pending.empty() && ts.pending.front().first == seq) {
    ts.pending.pop_front();
    return;
  }
  bool overlap = false;
  for (auto& [s, p] : ts.pending) overlap |= glm::distance(p.center, e.center) < (double)(p.reach() + e.reach());
  if (!overlap) t->rt->edit(e);   // (edits that don't touch commute: appending is the same terrain)
  else {   // it must come before our pending edits: rebuild the (live part of the) log in the server's order
    u64 base = t->rt->editBase();
    std::vector<SdfEdit> all = t->rt->editsFrom((int)base);
    for (auto it = ts.pending.rbegin(); it != ts.pending.rend(); ++it)
      for (size_t i = all.size(); i-- > 0;)
        if (sameEdit(all[i], it->second)) {
          all.erase(all.begin() + (long)i);
          break;
        }
    all.push_back(e);
    for (auto& [s, p] : ts.pending) all.push_back(p);
    t->rt->loadLog(all, base, t->rt->baked());
  }
  ts.known = t->rt->editCount();
}

// ---- start / stop -----------------------------------------------------------------------------------------------------
void replStart() {
  State& st = S();
  st.known.clear();
  st.reps.clear();
  st.terrains.clear();
  st.lastSnap = st.snapBits = 0;
  st.rtt = 0;
  st.echoT = -1;
  st.fieldVersion = 0;
  for (auto& [id, e] : sc().entities()) {
    st.known.insert(id);
    // (kit entities too: an NPC with a Brain but no body or script was otherwise simulated again on every client)
    if (isServer() && !e->get<NetObject>() &&
        (e->get<RigidBody>() || e->get<Grid>() || e->get<Script>() || e->get("Brain") || e->get("Health") || e->get("NavAgent") || e->get("Inventory")))
      ensureNetObject(*e, 0);
    if (e->get<NetObject>()) rebase(*e, st.reps[id]);
    if (Terrain* t = e->get<Terrain>(); t && t->rt) st.terrains[id].known = st.terrains[id].confirmed = t->rt->editCount();
  }
  attachJournals();
  predictStart();
  historyClear();
  engine().simulates = [](const Entity& e) { return ownsHere(e); };
}
void replStop() {
  detachJournals();
  predictStop();
  historyClear();
  S().known.clear();
  S().reps.clear();
  S().terrains.clear();
  engine().simulates = nullptr;
}
int replicatedCount() {
  int n = 0;
  for (auto& [id, e] : sc().entities()) n += e->get<NetObject>() != nullptr;
  return n;
}
double meanDelay() {
  double s = 0;
  int n = 0;
  for (auto& [id, r] : S().reps)
    if (!r.interp.hist.empty()) s += r.interp.delay, n++;
  return n ? s / n : 0;
}

// ---- remote entities follow the network (NetObject::update, every frame before physics and drawing) --------------------
void entityFrame(Entity& e, double dt) {
  State& st = S();
  if (st.role == NetRole::Off) return;
  if (predictsHere(e)) return predictEntityFrame(e, dt);   // ours, moved by commands at the tick (net_predict.cpp)
  if (ownsHere(e)) return;
  if (st.role == NetRole::Client && simulatedHere(e)) return;   // pulled along by what we predict (a hitched trailer)
  if (movedByServer(e)) {   // a client's player the server moves from its commands: the truth is right here
    if (isPlayer(e) && !engine().server && engine().playing()) {
      WorldXf w = sc().world(&e);
      renderer().box(w.pos, w.rot, vec3(0.35f, 0.9f, 0.35f), vec4(0.35f, 0.85f, 1.0f, 1.0f));
    }
    return;
  }
  auto it = st.reps.find(e.id);
  if (it == st.reps.end() || it->second.interp.hist.empty() || e.parent != it->second.interpParent) return;
  Rep& rep = it->second;
  dvec3 p;
  dquat q;
  if (!rep.interp.view(nowSeconds(), p, q)) return;
  e.pos = p;
  e.rot = q;
  Engine& en = engine();
  if (!en.playing()) return;
  vec3 v = vec3(rep.interp.vel);
  bool player = isPlayer(e);
  if (player && e.parent == sc().activeFrame)   // a capsule in our physics where the remote player is (props hit it)
    if (Character* c = en.character(e.id, true)) c->setPosition(p), c->setVelocity(v);
  BodyId b = NO_BODY;
  bool dyn = false;
  if (auto* rb = e.get<RigidBody>()) b = rb->body, dyn = rb->motion == Motion::Dynamic;
  if (auto* g = e.get<Grid>(); g && b == NO_BODY) b = g->body, dyn = g->physicsMode == GridPhysics::Dynamic;
  if (b != NO_BODY) {   // our copy of a body someone else simulates: pinned to where they say it is
    physics().setTransform(b, p, q, true);
    if (dyn) physics().setVelocity(b, v);
  }
  if (player && !en.server) {   // players have no model yet: a box where they stand
    WorldXf w = sc().world(&e);
    renderer().box(w.pos, w.rot, vec3(0.35f, 0.9f, 0.35f), vec4(0.35f, 0.85f, 1.0f, 1.0f));
  }
}

// a place on the ground a few metres round `around` (terrain-local), the k-th of a ring. Planets and flat worlds alike:
// "up" and the ground come from the terrain (a flat world's up is +Y; the old sphere-only maths put a joining player
// on a flat world near its origin, ~1.2 km from a host who had walked away from it)
static dvec3 spotNear(u32 planet, dvec3 around, int k) {
  Terrain* t = terrainOf(planet);
  dvec3 up = t ? t->rt->upAt(around) : glm::length(around) > 1e-6 ? glm::normalize(around) : dvec3(0, 1, 0);
  dvec3 t1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), t2 = glm::cross(up, t1);
  double ang = k * 1.3, d = 2.5 + 0.6 * k;
  dvec3 p = around + (t1 * std::cos(ang) + t2 * std::sin(ang)) * d;
  if (!t) return p;
  dvec3 g = t->rt->groundBelow(p + up * 4.0);   // (from a little above: the ground under the spot, or over it if it is buried)
  if (!std::isfinite(g.x) || glm::distance(g, p) > 200) g = p;
  return g + t->rt->upAt(g) * 1.2;
}

// ---- server -----------------------------------------------------------------------------------------------------------
void sendWorld(Peer& p) {
  State& st = S();
  Engine& en = engine();
  u32 base = u32(p.id) << ID_SHIFT, end = (u32(p.id) + 1) << ID_SHIFT, next = base;
  for (auto& [id, e] : sc().entities())
    if (id >= base && id < end) next = std::max(next, id + 1);
  u32 planet = sc().activeFrame;   // where it starts: next to a player of this machine, else on the active planet
  bool hasPos = false;
  dvec3 pos{0};
  for (auto& lp : en.players)
    if (Entity* pe = sc().get(lp.entity); pe && terrainOf(pe->parent)) {
      planet = pe->parent;
      pos = spotNear(planet, pe->pos, p.id);
      hasPos = true;
      break;
    }
  Writer w(S_WELCOME);
  w.u8_(p.id);
  w.u32_(base);
  w.u32_(end);
  w.u32_(next);
  w.f64(nowSeconds());
  w.f32((float)st.rate);
  w.var(planet);
  w.u8_(hasPos);
  w.f64(pos.x), w.f64(pos.y), w.f64(pos.z);
  w.str(st.sessionName);
  w.u8_(st.dedicated);
  w.f32((float)st.tickRate);
  w.u8_(st.serverMove ? 1 : 0);
  w.var(p.resumes.size());   // its players we kept (a reconnect): [local][entity]
  for (auto& [local, id] : p.resumes) w.u8_((u8)local), w.var(id);
  json rec = recordFor(p);   // its players' records by split-screen index
  w.blob(rec.empty() ? std::vector<u8>{} : json::to_msgpack(rec));
  sendTo(p.peer, CH_WORLD, w);
  // the world without the replicated entities (they come by scope, nearest first) and without the terrain edit logs
  // (they stream after it, so the player is in at once), in pieces: the client shows how much has come
  // (baked terrain goes as the list of its chunks: the client asks for regions as its terrain wants them, C_TBAKE)
  json scene;
  {
    SaveScope net(SaveFor::Net);
    scene = sceneForJoin();
  }
  std::vector<u32> logs;
  if (scene.contains("entities"))
    for (auto& je : scene["entities"])
      if (je.contains("components") && je["components"].contains("Terrain")) {
        json& tj = je["components"]["Terrain"];
        if (tj.contains("edits") || tj.contains("editLog")) logs.push_back(je.value("id", 0u));
        tj.erase("edits");
        tj.erase("editLog");
      }
  std::vector<u8> blob = packJson(scene);
  constexpr size_t PIECE = 32 * 1024;
  u64 logBytes = 0;
  std::vector<Writer> logMsgs;
  for (u32 tid : logs) {   // the live edits, 1024 records (32 KB) a piece: [terrain][first sequence][end][KED1]
    Terrain* t = terrainOf(tid);
    if (!t) continue;
    u64 base = t->rt->editBase(), end = (u64)t->rt->editCount();
    std::vector<SdfEdit> edits = t->rt->editsFrom((int)base);
    for (size_t at = 0; at < edits.size(); at += 1024) {
      std::vector<SdfEdit> part(edits.begin() + (long)at, edits.begin() + (long)std::min(edits.size(), at + 1024));
      Writer w(S_TLOG);
      w.var(tid);
      w.var(base + at);
      w.var(end);
      w.blob(packEditBlob(part, base + at));
      logBytes += w.b.size();
      logMsgs.push_back(std::move(w));
    }
  }
  for (size_t at = 0; at < blob.size() || at == 0; at += PIECE) {
    Writer s(S_SCENE);
    s.var(blob.size());
    s.var(at);
    s.var(logBytes);
    std::vector<u8> piece(blob.begin() + (long)at, blob.begin() + (long)std::min(blob.size(), at + PIECE));
    s.blob(piece);
    sendTo(p.peer, CH_WORLD, s);
    if (blob.empty()) break;
  }
  for (auto& t : logMsgs) sendTo(p.peer, CH_WORLD, t);
  p.motdAt = nowSeconds() + 1.5;
  p.state = 2;
  p.joinedAt = nowSeconds();
  p.sent.assign(SENT_RING, {});
  p.ghosts.clear();
  p.credit = 0;
  p.lastPass = 0;
  p.ack = p.ackDone = 0;
  p.nextSeq = 1;
  p.hasViewHint = false;   // where it will be: next to a player of ours, else at a spawn point
  if (hasPos) p.viewHint = sc().world(planet).toWorld(pos), p.hasViewHint = true;
  else
    for (auto& [id, e] : sc().entities())
      if (e->get<SpawnPoint>()) p.viewHint = sc().world(e.get()).pos, p.hasViewHint = true;
  if (!p.resumes.empty()) resumePlayer(p);   // (after the ghosts are reset: their spawns are queued)
  st.playersDirty = true;
  KLOG("net: %s is in: sent the world (%s, then %s of terrain changes)", p.name.c_str(), fmtBytes((double)blob.size()).c_str(), fmtBytes((double)logBytes).c_str());
}

void peerGone(Peer& p, bool keep) {   // its players leave with it (or wait for it: dropped); the rest the server simulates
  std::vector<u32> drop;
  for (auto& [id, e] : sc().entities())
    if (auto* n = e->get<NetObject>(); n && n->owner == p.id) {
      if (isPlayer(*e)) {
        if (!keepOrDropPlayer(p, *e, keep)) drop.push_back(id);
      } else n->owner = 0;
    }
  for (u32 id : drop) {
    if (!sc().get(id)) continue;
    std::vector<u32> tree;
    collectTree(id, tree);
    destroyHere(id);
    for (u32 t : tree) predictForget(t), ghostGone(t);
  }
  S().playersDirty = true;
}

QState stateOf(Entity& e, const NetObject& n) {
  auto it = S().reps.find(e.id);
  if (n.owner != 0 && it != S().reps.end() && it->second.hasRaw) {   // a client's: what it said, not our drawn copy
    QState q = it->second.raw;
    q.id = e.id;
    return q;
  }
  // what moves at the physics steps: its drawn pose (between the last two steps, one step behind). The step pose
  // stands still on frames without a step, and stamped with the snapshot's time it reads as a stutter on clients
  if (e.parent && e.parent == sc().activeFrame) {
    Engine& en = engine();
    if (Character* c = en.character(e.id, false); c && !c->manual && c->world() == &physics())
      return quantize(e.id, e.parent, c->drawPosition(), e.rot);
    if (auto* rb = e.get<RigidBody>(); rb && rb->motion == Motion::Dynamic && rb->body != NO_BODY) {
      dvec3 p;
      dquat r;
      if (physics().drawTransform(rb->body, p, r)) return quantize(e.id, e.parent, p, r);
    }
  }
  return quantize(e.id, e.parent, e.pos, e.rot);
}

void serverTick(double now, bool fieldsDue) {
  State& st = S();
  Scene& s = sc();
  double t0 = nowSeconds();
  fixIdRange();
  // entities born and gone (parents before children: ids ascending). New ones reach clients by scope.
  std::vector<u32> born, gone;
  for (auto& [id, e] : s.entities())
    if (!st.known.count(id)) born.push_back(id);
  for (u32 id : st.known)
    if (!s.get(id)) gone.push_back(id);
  std::sort(born.begin(), born.end());
  for (u32 id : gone) {
    st.known.erase(id), st.reps.erase(id), st.journals.erase(id), st.opJournals.erase(id), st.terrains.erase(id);
    predictForget(id);   // (ids come back: a rejoining machine numbers its new player as before)
    ghostGone(id);
  }
  for (u32 id : born) {
    Entity* e = s.get(id);
    ensureNetObject(*e, 0);
    st.known.insert(id);
    rebase(*e, st.reps[id]);
    if (Terrain* t = e->get<Terrain>(); t && t->rt) st.terrains[id].known = st.terrains[id].confirmed = t->rt->editCount();
    st.playersDirty |= isPlayer(*e);
  }
  attachJournals();
  // what this machine changed: terrain edits, voxels (to everyone, in order), fields (versions: sent by scope)
  for (auto& [id, e] : s.entities()) {
    if (Terrain* t = e->get<Terrain>(); t && t->rt) flushEditsServer(id, *t);
    if (e->get<Grid>()) flushJournal(id);
  }
  if (fieldsDue)
    for (auto& [id, e] : s.entities()) {
      auto* n = e->get<NetObject>();
      if (n && n->fields) detectChanges(*e, st.reps[id], 0);
    }
  // machines that just said hello get the world now: after this tick's news, so nothing arrives twice
  for (auto& p : st.peers)
    if (p.state == 1) sendWorld(p);
  serveRegionAsks();
  scopeTick(now);   // spawns, despawns, field patches and snapshots per client, under its budget
  double ms = (nowSeconds() - t0) * 1000.0;
  st.tickMs = st.tickMs * 0.9 + ms * 0.1;
  st.tickMsMax = std::max(st.tickMsMax * 0.995, ms);
}

// ---- baked terrain regions on request ---------------------------------------------------------------------------------
// A client's terrain wants a chunk it knows only as a stub (its stubs came with the scene): it asks for that chunk's
// region (8^3 level-0 chunks a side, coarser levels by their corner); the server answers once every chunk of it is in
// its own memory (a region still in its world store's files is fetched first), in messages of about 64 KB.
static std::unordered_map<u32, std::unordered_set<u64>> g_asked;   // client: (terrain -> regions asked for)
static std::unordered_map<u32, std::vector<std::shared_ptr<const BakedChunk>>> g_arrived;   // client: joined once a tick
static u64 g_regionsIn = 0, g_regionBytesIn = 0, g_regionsOut = 0, g_regionBytesOut = 0;

void serveRegionAsks() {
  State& st = S();
  std::unordered_map<u32, std::unordered_map<u64, std::vector<std::shared_ptr<const BakedChunk>>>> index;   // per tick
  for (auto& p : st.peers) {
    if (p.state != 2 || p.regionAsks.empty()) continue;
    std::vector<std::pair<u32, u64>> keep;
    for (auto& [tid, region] : p.regionAsks) {
      Terrain* t = terrainOf(tid);
      auto L = t ? t->rt->baked() : nullptr;
      if (!L) continue;
      auto& idx = index[tid];
      if (idx.empty())
        for (auto& [k, b] : L->chunks) idx[bakedRegionOf(b->level, b->c)].push_back(b);
      auto it = idx.find(region);
      if (it == idx.end()) continue;
      bool all = true;
      for (auto& b : it->second)
        if (b->stub) {
          all = false;
          if (t->rt->onMissing) t->rt->onMissing(b->level, b->c);   // (our world store reads it; asked again next tick)
        }
      if (!all) {
        keep.push_back({tid, region});
        continue;
      }
      size_t at = 0;
      while (at < it->second.size()) {
        Writer w(S_TBAKED);
        w.var(tid);
        size_t n = 0, bytes = 0, start = at;
        while (at < it->second.size() && (n == 0 || bytes + it->second[at]->blob.size() < 64 * 1024)) bytes += it->second[at++]->blob.size(), n++;
        w.var(n);
        for (size_t i = start; i < at; i++) w.blob(it->second[i]->blob);
        g_regionBytesOut += w.b.size();
        sendTo(p.peer, CH_WORLD, w);
      }
      g_regionsOut++;
    }
    p.regionAsks = std::move(keep);
  }
}

static void askRegion(u32 terrain, int level, ivec3 c) {   // client: once per region
  u64 r = bakedRegionOf(level, c);
  if (!g_asked[terrain].insert(r).second) return;
  Writer w(C_TBAKE);
  w.var(terrain);
  w.var(r);
  toServer(CH_WORLD, w);
}
static void watchStubs(u32 id, Terrain& t) {   // client: this terrain's missing baked chunks come from the server
  t.rt->onMissing = [id](int level, ivec3 c) {
    if (S().role == NetRole::Client) askRegion(id, level, c);
  };
}
json regionStats() {
  size_t asked = 0;
  for (auto& [t, s] : g_asked) asked += s.size();
  return {{"regionsAsked", asked}, {"regionsIn", g_regionsIn}, {"regionBytesIn", g_regionBytesIn}, {"regionsOut", g_regionsOut}, {"regionBytesOut", g_regionBytesOut}};
}

// ---- authority: what a client may make and change -------------------------------------------------------------------
static std::vector<std::string> g_spawnable = {"Script", "NetObject", "RigidBody", "Grid", "MeshRenderer", "Light", "AudioSource", "PrefabLink"};
static std::function<bool(int, const json&)> g_spawnFilter;
static std::function<bool(int, const Entity&, const std::string&)> g_patchFilter;
std::vector<std::string>& clientSpawnable() { return g_spawnable; }
static std::vector<std::string> g_playerSpawnable = {"CameraRig", "Animator", "FootIK", "LookAt", "Ragdoll", "SpringBones"};
std::vector<std::string>& playerSpawnable() { return g_playerSpawnable; }
void setSpawnFilter(std::function<bool(int, const json&)> fn) { g_spawnFilter = std::move(fn); }
void setPatchFilter(std::function<bool(int, const Entity&, const std::string&)> fn) { g_patchFilter = std::move(fn); }
static std::vector<std::string> g_serverOwned;
std::vector<std::string>& serverOwned() { return g_serverOwned; }
bool isServerOwned(const std::string& c) { return std::find(g_serverOwned.begin(), g_serverOwned.end(), c) != g_serverOwned.end(); }
struct ArriveHook {
  PlayerArriveFn fn;
  int module = 0;
  std::weak_ptr<int> alive;
};
static std::map<std::string, ArriveHook> g_arrive;
void onPlayerArrive(const std::string& name, PlayerArriveFn fn) {
  ArriveHook h{std::move(fn), currentModule(), {}};
  if (h.module) {   // dropped with its module (like RPCs: its update hook goes, and with it this token)
    auto tok = std::make_shared<int>(0);
    h.alive = tok;
    engine().addUpdateHook([tok](double) {});
  }
  g_arrive[name] = std::move(h);
}
void place(u32 id) {
  if (!isServer()) return;
  Entity* e = sc().get(id);
  auto* n = e ? e->get<NetObject>() : nullptr;
  Peer* p = n && n->owner ? peerById(n->owner) : nullptr;
  if (!p || p->state != 2) return;
  Rep& rep = S().reps[id];
  QState q = quantize(id, e->parent, e->pos, e->rot);
  rep.raw = q;
  rep.hasRaw = true;
  // its clock when it hears this: the states it sent before then still say the old place
  rep.rawClientT = nowSeconds() + p->clock.off + p->rtt * 0.0005;
  rep.interp.reset();
  rep.interpParent = e->parent;
  Writer w(S_CORRECT);
  w.var(id);
  writeState(w, q);
  sendTo(p->peer, CH_EVENT, w);
}
void beforeWorldReplace() {
  if (!isServer()) return;
  savePlayerRecords();   // (what each client's players carry now)
}
void afterWorldReplace() {
  if (!isServer()) return;
  State& st = S();
  std::vector<u32> stale;   // client players the save held (their machines make them again)
  for (auto& [id, e] : sc().entities())
    if (id >= (1u << ID_SHIFT) && isPlayer(*e)) stale.push_back(id);
  for (u32 id : stale)
    if (sc().get(id)) sc().destroy(id);
  st.kept.clear();
  replStart();   // (fresh replication state: everything in the new scene is known, nothing sent yet)
  int n = 0;
  for (auto& p : st.peers)
    if (p.state == 2) {
      p.state = 1;   // the world goes out again on the next tick (sendWorld)
      p.resumes.clear();
      p.spawned = 0;
      p.regionAsks.clear();
      n++;
    }
  st.playersDirty = true;
  KLOG("net: the world was replaced (a save loaded): %d client(s) get it again", n);
  connLog(strf("The host loaded a save: the world goes to %d player(s) again", n));
}
// server: a client's player is here (spawned or resumed): what the server owns on it comes from the server's hooks
void playerArrived(Peer& p, Entity& e, bool resumed) {
  int local = e.get<Script>() ? e.get<Script>()->props.value("local", 0) : 0;
  json rec = recordForLocal(p, local);
  std::vector<std::pair<std::string, ArriveHook>> hs(g_arrive.begin(), g_arrive.end());   // (hooks may register more)
  for (auto& [n, h] : hs) {
    if (h.module && h.alive.expired()) continue;
    if (Entity* again = sc().get(e.id)) h.fn(p.id, local, *again, rec, resumed);
  }
}
static constexpr int SPAWN_CAP = 512;   // live entities a client may have made

static std::string spawnRefusal(Peer& p, const json& je, bool player) {
  if (!je.contains("components") || !je["components"].is_object()) return "";
  int players = 0;
  for (auto& [id, e] : sc().entities())
    if (auto* n = e->get<NetObject>(); n && n->owner == p.id && isPlayer(*e)) players++;
  if (player) {
    if (players >= 4) return "a machine has at most 4 players";
    for (auto& [k, v] : je["components"].items())
      if (std::find(g_spawnable.begin(), g_spawnable.end(), k) == g_spawnable.end() &&
          std::find(g_playerSpawnable.begin(), g_playerSpawnable.end(), k) == g_playerSpawnable.end())
        return "a player with a " + k + " (net::playerSpawnable)";
    return g_spawnFilter && !g_spawnFilter(p.id, je) ? "the game said no" : "";
  }
  if (!p.spawns.take(20, 60)) return "too many at once";
  if (p.spawned >= SPAWN_CAP) return strf("it has made %d entities already", SPAWN_CAP);
  for (auto& [k, v] : je["components"].items())
    if (std::find(g_spawnable.begin(), g_spawnable.end(), k) == g_spawnable.end()) return "a " + k + " component (net::clientSpawnable)";
  if (g_spawnFilter && !g_spawnFilter(p.id, je)) return "the game said no";
  return "";
}
// a client's voxels: its own grid, or a grid within reach of one of its players; at most 4000 voxels a second
static std::string voxelRefusal(Peer& p, Entity& g, const std::vector<std::pair<ivec3, u8>>& cells) {
  State& st = S();
  if (!p.voxels.take(4000, 8000, (double)cells.size())) return "too many voxels at once";
  auto* n = g.get<NetObject>();
  if (n && n->owner == p.id) return "";
  Grid* grid = g.get<Grid>();
  if (!grid || st.reach <= 0) return "";
  WorldXf gx = sc().world(&g);
  std::vector<dvec3> me;
  for (auto& [id, e] : sc().entities())
    if (auto* pn = e->get<NetObject>(); pn && pn->owner == p.id && isPlayer(*e)) me.push_back(sc().world(e.get()).pos);
  for (auto& [c, m] : cells) {
    dvec3 w = gx.toWorld((dvec3(c) + 0.5) * (double)grid->voxelSize);
    bool near = false;
    for (auto& v : me) near |= glm::distance(v, w) < st.reach;
    if (!near) return "out of reach";
  }
  return "";
}

void onClientMessage(Peer& p, u8 type, Reader& r) {
  State& st = S();
  Scene& s = sc();
  double now = nowSeconds();
  switch (type) {
    case C_STATE: {
      u32 ack = (u32)r.var(), bits = r.u32_();
      double ct = r.f64();
      float rtt = r.u16_();
      if (!r.ok) return;
      onAcks(p, ack, bits);
      p.clock.heard(ct, now);
      if (ct > p.echoT) p.echoT = ct, p.echoAt = now, p.rtt = rtt;
      u64 n = r.var();
      for (u64 i = 0; i < n && r.ok; i++) {
        u32 id = (u32)r.var();
        QState q = readState(r, id);
        Entity* e = s.get(id);
        auto* no = e ? e->get<NetObject>() : nullptr;
        if (!r.ok || !no || no->owner != p.id || movedByServer(*e)) continue;   // (server-moved: commands say where)
        Rep& rep = st.reps[id];
        if (rep.hasRaw && ct <= rep.rawClientT) continue;   // older than what we have
        if (rep.hasRaw && rep.raw.parent == q.parent && st.maxSpeed > 0 && rep.rawClientT >= 0) {   // no faster than allowed
          double vmax = st.maxSpeed;
          if (const Ship* ship = e->get<Ship>()) vmax = std::max(vmax, (double)ship->pulseSpeed * 1.2);   // (a ship its pilot flies: flight.h)
          double dist = glm::distance(qPos(q), qPos(rep.raw)), allowed = vmax * std::max(ct - rep.rawClientT, 0.05) + 3.0;
          if (dist > allowed) {
            p.violations++;
            st.rejected++;
            if (now - rep.lastCorrect > 0.5) {   // put it back where it was (at most twice a second)
              rep.lastCorrect = now;
              Writer w(S_CORRECT);
              w.var(id);
              writeState(w, rep.raw);
              sendTo(p.peer, CH_EVENT, w);
              st.corrections++;
              KWARN("net: %s moved %.1f m in %.2f s (allowed %.1f): corrected", p.name.c_str(), dist, ct - rep.rawClientT, allowed);
            }
            continue;
          }
        }
        rep.raw = q;
        rep.hasRaw = true;
        rep.rawClientT = ct;
        if (rep.interpParent != q.parent) {
          rep.interp.reset();
          rep.interpParent = q.parent;
          if (e->parent != q.parent && s.get(q.parent)) s.setParent(id, q.parent, false);
        }
        rep.interp.push(ct, now, p.clock.off, qPos(q), qRot(q));
      }
      break;
    }
    case C_SPAWN: {
      json je;
      if (!unpackJson(r.blob(), je, CLIENT_INFLATE_MAX) || !je.is_object()) return;
      u32 id = je.value("id", 0u);
      bool player = false;
      if (je.contains("components") && je["components"].is_object() && je["components"].contains("Script")) {
        std::string b = je["components"]["Script"].value("behaviour", "");
        player = b == "Player" || b == "Character";
      }
      std::string why = spawnRefusal(p, je, player);
      if (!id || !inRange(id, p.id) || s.get(id) || !why.empty()) {   // not theirs to make: it goes away on their side
        if (!why.empty()) {
          st.rejected++;
          KWARN("net: %s may not make that entity: %s", p.name.c_str(), why.c_str());
        }
        Writer w(S_DESTROY);
        w.var(id);
        sendTo(p.peer, CH_WORLD, w);
        return;
      }
      if (!player) p.spawned++;
      int owner = player ? p.id : 0;   // players stay with their machine; anything else the server simulates
      je["components"]["NetObject"]["owner"] = owner;
      if (player)   // what the server owns on a player (health, items...) is never the client's to say
        for (auto& c : g_serverOwned) je["components"].erase(c);
      Entity* e = loadEntityJson(je);
      if (!e) return;
      st.known.insert(id);
      rebase(*e, st.reps[id]);
      attachJournals();
      predictForget(id);
      ghostMade(p, id, owner != p.id);   // the maker has it (it hears it back if it lost the ownership); others by scope
      st.playersDirty |= player;
      if (player) playerArrived(p, *e, false);   // (after the baseline: what the hooks set goes to its machine as patches)
      break;
    }
    case C_DESTROY: {
      u32 id = (u32)r.var();
      Entity* e = s.get(id);
      auto* n = e ? e->get<NetObject>() : nullptr;
      if (!e || !n || n->owner != p.id) {   // only its own (the rest goes through the game's RPCs)
        st.rejected++;
        return;
      }
      if (!isPlayer(*e)) p.spawned = std::max(0, p.spawned - 1);
      std::vector<u32> tree;
      collectTree(id, tree);
      destroyHere(id);
      for (u32 t : tree) {
        predictForget(t);
        p.ghosts.erase(t);   // (the sender destroyed it already)
        ghostGone(t);
      }
      st.playersDirty = true;
      break;
    }
    case C_PATCH: {
      u32 id = (u32)r.var();
      Entity* e = s.get(id);
      auto* n = e ? e->get<NetObject>() : nullptr;
      u32 seq = (u32)r.var();
      if (!e || !n || !r.ok) return;
      int owner = n->owner;
      bool own = owner == p.id;
      Rep& rep = st.reps[id];
      // what this machine changed since the last field tick is ours (writer 0), not the client's: a server-side change
      // (its player picked something up) tagged with the client would never be sent back to it
      if (n->fields) detectChanges(*e, rep, 0);
      Rep scratch;   // applied against a copy: the server's baseline still sees the change, tagged with its writer
      scratch.comps = rep.comps;
      // not its own: only components the game lets it change (setPatchFilter); the rest is read past and dropped.
      // Server-owned components (health, items...) are never a client's to change, not even on its own player.
      auto deny = [&](const std::string& comp, int) { return isServerOwned(comp) || (!own && !(g_patchFilter && g_patchFilter(p.id, *e, comp))); };
      bool refused = false;
      if (!applyPatch(r, *e, scratch, [&](const std::string& comp, int f) { bool d = deny(comp, f); refused |= d; return d; })) return;
      if (refused) st.rejected++;
      if (seq > p.patchSeq) p.patchSeq = seq;
      if (auto* n2 = e->get<NetObject>(); n2 && n2->owner != owner) n2->owner = owner;   // ownership is the server's call
      detectChanges(*e, rep, p.id);   // other clients get it by scope; never echoed to the writer
      break;
    }
    case C_TEDIT: {
      u32 id = (u32)r.var(), seq = (u32)r.var();
      SdfEdit e = readEdit(r);
      Terrain* t = terrainOf(id);
      if (!r.ok || !t) return;
      bool ok = p.edits.take(20, 40) && std::isfinite(e.center.x) && std::isfinite(e.center.y) && std::isfinite(e.center.z) && e.radius > 0 && e.radius <= 16 &&
                glm::length(e.center) < t->p.radius + t->p.maxHeight + 64;
      if (ok && st.reach > 0) {   // near one of its players on that planet
        bool near = false;
        for (auto& [eid, pe] : s.entities())
          if (auto* n = pe->get<NetObject>(); n && n->owner == p.id && pe->parent == id && isPlayer(*pe))
            near |= glm::distance(pe->pos, e.center) < st.reach;
        ok = near;
      }
      if (!ok) {   // refused: its log goes back to the server's
        st.rejected++;
        sendLog(p.peer, id, *t);
        return;
      }
      flushEditsServer(id, *t);   // (this machine's own edits first: the log order is the send order)
      TerrainSync& ts = st.terrains[id];
      t->rt->edit(e);
      Writer w(S_TEDIT);
      w.var(id);
      w.var((u64)ts.known);
      w.u8_(p.id);
      w.var(seq);
      writeEdit(w, e);
      ts.known = ts.confirmed = t->rt->editCount();
      broadcast(CH_WORLD, w);
      st.editsIn++;
      break;
    }
    case C_TSYNC: {
      u32 id = (u32)r.var();
      if (Terrain* t = terrainOf(id)) sendLog(p.peer, id, *t);
      break;
    }
    case C_TBAKE: {   // baked ground it needs: [terrain][region] (answered by serveRegionAsks)
      u32 id = (u32)r.var();
      u64 region = r.var();
      if (!r.ok || !terrainOf(id) || p.regionAsks.size() > 4096 || !p.regions.take(200, 2000)) {
        st.rejected++;
        return;
      }
      p.regionAsks.push_back({id, region});
      break;
    }
    case C_VOP: {   // a client's shaped edit: checked (reach, size, rate), run here, then everyone runs it in our order
      u32 id;
      VoxelOp op;
      if (!readOp(r, id, op) || !s.get(id) || !s.get(id)->get<Grid>()) return;
      Entity& ge = *s.get(id);
      Grid* grid = ge.get<Grid>();
      std::string why;
      bool mine = ge.get<NetObject>() && ge.get<NetObject>()->owner == p.id;
      if (op.kind == 1 && (op.r <= 0 || op.r > 64)) why = "a sphere too big";
      else if (op.kind == 0 && glm::compMax(glm::abs(op.b - op.a)) > 128) why = "a box too big";
      else if (!p.voxels.take(4000, 8000, std::min(opVoxels(op) * 0.02, 7999.0) + 1)) why = "too many edits at once";   // (a shaped edit costs ~2% of its cells)
      else if (!mine && st.reach > 0) {
        WorldXf gx = s.world(&ge);
        dvec3 at = gx.toWorld((op.kind == 0 ? (dvec3(op.a + op.b) * 0.5 + 0.5) : dvec3(op.c)) * (double)grid->grid.voxel);
        bool near = false;
        for (auto& [eid, pe] : s.entities())
          if (auto* pn = pe->get<NetObject>(); pn && pn->owner == p.id && isPlayer(*pe)) near |= glm::distance(s.world(pe.get()).pos, at) < st.reach;
        if (!near) why = "out of reach";
      }
      if (!why.empty()) {
        st.rejected++;
        KWARN("net: %s's voxel edit refused: %s", p.name.c_str(), why.c_str());
        Writer w(S_SPAWN);   // its copy of the grid goes back to the server's
        w.blob(packJson(entityToJson(ge)));
        sendTo(p.peer, CH_WORLD, w);
        return;
      }
      flushJournal(id);
      applyOp(id, op);
      Writer w(S_VOP);
      w.u8_(p.id);
      writeOp(w, id, op);
      broadcast(CH_WORLD, w);   // (to the sender too: everyone ends with the server's order; a fill is the same run twice)
      break;
    }
    case C_VEDIT: {
      u32 id;
      Cells cells;
      if (!readCells(r, id, cells) || !s.get(id) || !s.get(id)->get<Grid>()) return;
      if (std::string why = voxelRefusal(p, *s.get(id), cells); !why.empty()) {   // reach, rate, ownership
        st.rejected++;
        KWARN("net: %s's grid edit refused: %s", p.name.c_str(), why.c_str());
        Writer w(S_SPAWN);   // its copy of the grid goes back to the server's
        w.blob(packJson(entityToJson(*s.get(id))));
        sendTo(p.peer, CH_WORLD, w);
        return;
      }
      flushJournal(id);
      applyCells(id, cells);
      Writer w(S_VEDIT);
      writeCells(w, id, cells, 0, cells.size());
      broadcast(CH_WORLD, w);   // to the sender too: everyone ends with the server's order
      break;
    }
  }
}

// ---- client -----------------------------------------------------------------------------------------------------------
bool loadWorld(Reader& r) {   // S_SCENE pieces: [total][offset][terrain log bytes after it][piece]
  State& st = S();
  Engine& en = engine();
  JoinState& js = st.join;
  u64 total = r.var(), at = r.var(), logBytes = r.var();
  std::vector<u8> piece = r.blob();
  if (!r.ok || total > (512u << 20) || at != js.worldBuf.size()) return false;
  js.worldBytes = total;
  js.logBytes = logBytes;
  js.worldBuf.insert(js.worldBuf.end(), piece.begin(), piece.end());
  js.worldGot = js.worldBuf.size();
  if (js.worldBuf.size() < total) return true;   // more to come
  json j;
  bool ok = unpackJson(js.worldBuf, j) && j.is_object();
  js.worldBuf.clear();
  js.worldBuf.shrink_to_fit();
  if (!ok) return false;
  if (en.playing()) en.stop();
  if (!st.restore) {   // this machine's own scene comes back when it leaves
    st.restoreScene = en.scene.save();
    st.restoreScene["_path"] = en.scene.path;
    st.restore = true;
  }
  en.scene.clear();
  en.scene.load(j);
  en.scene.path.clear();   // (saving must not write the server's world over a file of ours)
  en.scene.nextId = st.idNext;
  g_asked.clear();
  g_arrived.clear();
  for (auto& [id, e] : en.scene.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->rt) watchStubs(id, *t);
  replStart();
  en.spawnPlanet = st.spawnPlanet;
  en.play();   // (it may pick another machine's player for us: ours are made below)
  for (size_t i = 0; i < en.players.size(); i++) {
    LocalPlayer& lp = en.players[i];
    bool kept = false;
    for (auto& [id, local] : st.resumeEntities) kept |= local == (int)i;
    if (kept) {   // the server kept this player of ours: it comes back as a spawn, and we take it then
      if (lp.entity && inRange(lp.entity, st.me) && sc().get(lp.entity)) sc().destroy(lp.entity);   // (play() made a new one)
      lp.entity = 0;
      continue;
    }
    if (!(lp.entity && inRange(lp.entity, st.me) && sc().get(lp.entity))) lp.entity = en.spawnPlayer((int)i);   // (play() may have)
    Entity* e = sc().get(lp.entity);
    if (!e) continue;
    e->name = i ? strf("%s (%d)", st.name.c_str(), (int)i + 1) : st.name;
    if (st.hasSpawnPos && e->parent == st.spawnPlanet) e->pos = i ? spotNear(e->parent, st.spawnPos, (int)i + 4) : st.spawnPos;
    else e->pos = spotNear(e->parent, e->pos, st.me + (int)i * 8);
    if (st.records.contains(std::to_string(i))) {   // where we were last time (the server restores what we had)
      applyRecordHere(*e, st.records[std::to_string(i)]);
      st.recordApplied.insert(e->id);
    }
    streaming::hold(lp.entity, "join");   // nobody falls before the ground (and its baked regions) under them is in
  }
  st.cstate = 3;
  KLOG("net: in the world: %d entities, our player %u", (int)sc().entities().size(), en.players.empty() ? 0u : en.players[0].entity);
  return true;
}

void clientTick(double now, bool fieldsDue) {
  State& st = S();
  Scene& s = sc();
  if (st.cstate != 3) return;
  fixIdRange();
  std::vector<u32> born, gone;
  for (auto& [id, e] : s.entities())
    if (!st.known.count(id)) born.push_back(id);
  for (u32 id : st.known)
    if (!s.get(id)) gone.push_back(id);
  std::sort(born.begin(), born.end());
  for (u32 id : gone) {
    st.known.erase(id), st.reps.erase(id), st.journals.erase(id), st.opJournals.erase(id), st.terrains.erase(id);
    Writer w(C_DESTROY);
    w.var(id);
    toServer(CH_WORLD, w);
  }
  for (u32 id : born) {
    Entity* e = s.get(id);
    ensureNetObject(*e, st.me)->owner = st.me;
    if (isPlayer(*e) && !st.recordApplied.count(id)) {   // a split-screen player who joined later: its record too
      std::string k = std::to_string(e->get<Script>()->props.value("local", 0));
      if (st.records.is_object() && st.records.contains(k)) applyRecordHere(*e, st.records[k]);
      st.recordApplied.insert(id);
    }
    st.known.insert(id);
    rebase(*e, st.reps[id]);
    Writer w(C_SPAWN);
    w.blob(packJson(entityToJson(*e)));
    toServer(CH_WORLD, w);
  }
  attachJournals();
  for (auto& [id, chunks] : g_arrived)   // baked regions that came: one new layer per terrain per tick
    if (Terrain* t = terrainOf(id)) t->rt->addBaked(chunks);
  g_arrived.clear();
  for (auto& [id, e] : s.entities()) {
    if (Terrain* t = e->get<Terrain>(); t && t->rt) flushEditsClient(id, *t);
    if (e->get<Grid>()) flushJournal(id);
  }
  if (fieldsDue)
    for (auto& [id, e] : s.entities()) {
      auto* n = e->get<NetObject>();
      if (!n || !n->fields || n->owner != st.me) continue;   // (only our own: the server decides about the rest)
      Writer w(C_PATCH);
      w.var(id);
      u32 seq = st.patchSeq + 1;
      w.var(seq);
      auto key = [id](const std::string& comp, int field) { return hashCombine(hashCombine(id, hashString(comp)), (u64)(field + 1)); };
      if (diffEntity(*e, st.reps[id], w, [&](const std::string& comp, int field) { st.patchPending[key(comp, field)] = seq; })) {
        st.patchSeq = seq;
        toServer(CH_WORLD, w);
      }
    }
  // our entities' transforms (players): while they move, for 0.5 s after, then once a second; with the snapshot ack
  Writer body;
  u64 n = 0;
  for (auto& [id, e] : s.entities()) {
    auto* no = e->get<NetObject>();
    if (!no || no->owner != st.me || !no->transform || e->get<Body>() || predictsHere(*e)) continue;   // (predicted: commands)
    Rep& rep = st.reps[id];
    QState q = quantize(id, e->parent, e->pos, e->rot);
    bool moved = rep.sent.id != id || !q.samePos(rep.sent) || !q.sameRot(rep.sent) || q.parent != rep.sent.parent;
    if (moved) rep.lastChange = now;
    if (!moved && now - rep.lastChange > 0.5 && now - rep.lastSentAt < 1.0) continue;
    body.var(id);
    writeState(body, q);
    rep.sent = q;
    rep.lastSentAt = now;
    n++;
  }
  Writer w(C_STATE);
  writeAcks(w);
  w.f64(now);
  w.u16_((u16)std::clamp(st.rtt, 0.f, 65535.f));
  w.var(n);
  w.raw(body.b);
  toServer(CH_MOVE, w);
}

void onServerMessage(u8 type, Reader& r) {
  State& st = S();
  Scene& s = sc();
  if (st.cstate != 3 && type != S_SNAP) return;   // (nothing applies before the world is here)
  switch (type) {
    case S_SNAP: onSnapshot(r); break;
    case S_SPAWN: {
      json je;
      if (!unpackJson(r.blob(), je) || !je.is_object()) return;
      Entity* e = loadEntityJson(je);
      if (!e) return;
      st.known.insert(e->id);
      rebase(*e, st.reps[e->id]);
      if (auto rit = st.resumeEntities.find(e->id); rit != st.resumeEntities.end()) {   // our own player, kept for us while we were away
        int local = rit->second;
        st.resumeEntities.erase(rit);
        if (Script* scr = e->get<Script>()) scr->props["local"] = local;
        Engine& en = engine();
        if (local < (int)en.players.size()) en.players[(size_t)local].entity = e->id;
        if (Character* c = en.character(e->id, true)) c->setPosition(e->pos), c->setVelocity(vec3(0));
        streaming::hold(e->id, "join");
        KLOG("net: we have our player %d back (%u)", local + 1, e->id);
      }
      if (Terrain* t = e->get<Terrain>(); t && t->rt) {
        st.terrains[e->id].known = st.terrains[e->id].confirmed = t->rt->editCount();
        watchStubs(e->id, *t);
      }
      attachJournals();
      break;
    }
    case S_DESTROY: {
      u32 id = (u32)r.var();
      if (s.get(id)) destroyHere(id);
      break;
    }
    case S_PATCH: {   // [id][our last patch the server had taken in][body]
      u32 id = (u32)r.var(), ack = (u32)r.var();
      Entity* e = s.get(id);
      if (!e) break;
      auto key = [id](const std::string& comp, int field) { return hashCombine(hashCombine(id, hashString(comp)), (u64)(field + 1)); };
      applyPatch(r, *e, st.reps[id], [&](const std::string& comp, int field) {
        auto it = st.patchPending.find(key(comp, field));
        if (it == st.patchPending.end()) return false;
        if (it->second > ack) return true;   // we changed it since: the server's older news would undo it
        st.patchPending.erase(it);
        return false;
      });
      break;
    }
    case S_TLOG: {   // a piece of a terrain's live edit log, streaming after the world: [terrain][first seq][end][KED1]
      u32 id = (u32)r.var();
      u64 at = r.var(), total = r.var();
      std::vector<u8> blob = r.blob();
      st.join.logGot += blob.size() + 8;
      std::vector<SdfEdit> part;
      Terrain* t = terrainOf(id);
      if (!t || !unpackEditBlob(blob.data(), blob.size(), part)) break;
      TerrainSync& ts = st.terrains[id];
      if (at != (u64)t->rt->editCount()) break;   // (out of step: the next live edit asks for the whole log)
      for (auto& e : part) t->rt->edit(e);
      ts.known = ts.confirmed = t->rt->editCount();
      if (at + part.size() >= total)
        KLOG("net: %s's terrain changes are in (%llu live, %llu baked before them)", s.get(id)->name.c_str(),
             (unsigned long long)(total - t->rt->editBase()), (unsigned long long)t->rt->editBase());
      break;
    }
    case S_TBAKED: {   // baked ground we asked for: [terrain][n][KBC1 blobs]
      u32 id = (u32)r.var();
      u64 n = r.var();
      Terrain* t = terrainOf(id);
      std::vector<std::shared_ptr<const BakedChunk>> got;
      for (u64 i = 0; i < n && i < 4096 && r.ok; i++) {
        std::vector<u8> b = r.blob();
        g_regionBytesIn += b.size();
        if (auto c = decodeBakedBlob(b.data(), b.size())) got.push_back(c);
      }
      if (t && r.ok) g_arrived[id].insert(g_arrived[id].end(), got.begin(), got.end());
      g_regionsIn++;
      break;
    }
    case S_TEDIT: {
      u32 id = (u32)r.var(), index = (u32)r.var();
      u8 author = r.u8_();
      u32 seq = (u32)r.var();
      SdfEdit e = readEdit(r);
      if (r.ok) onEdit(id, index, author, seq, e);
      break;
    }
    case S_TSYNC: {   // the server's live log (KED1 from its base): ours is rebuilt in its order
      u32 id = (u32)r.var();
      std::vector<u8> blob = r.blob();
      Terrain* t = terrainOf(id);
      std::vector<SdfEdit> srv;
      u64 sFirst = 0;
      if (!t || !unpackEditBlob(blob.data(), blob.size(), srv, &sFirst)) return;
      u64 base = t->rt->editBase();
      std::vector<SdfEdit> all;
      if (sFirst > base) {   // the server baked some of what we hold as edits: ours up to where its own begin
        all = t->rt->editsFrom((int)base);
        if (all.size() < sFirst - base) KWARN("net: %s's log has a gap (%llu edits we never had)", s.get(id)->name.c_str(), (unsigned long long)(sFirst - base - all.size()));
        all.resize(std::min<size_t>(all.size(), sFirst - base));
      }
      for (u64 q = std::max(sFirst, base); q - sFirst < srv.size(); q++) all.push_back(srv[q - sFirst]);
      t->rt->loadLog(all, base, t->rt->baked());
      TerrainSync& ts = st.terrains[id];
      ts.pending.clear();
      ts.known = ts.confirmed = t->rt->editCount();
      ts.syncing = false;
      KLOG("net: %s's terrain log taken from the server (%d edits)", s.get(id)->name.c_str(), ts.known);
      break;
    }
    case S_VEDIT: {
      u32 id;
      Cells cells;
      if (!readCells(r, id, cells)) return;
      flushJournal(id);
      applyCells(id, cells);
      break;
    }
    case S_VOP: {
      r.u8_();   // (who made it)
      u32 id;
      VoxelOp op;
      if (!readOp(r, id, op)) return;
      flushJournal(id);
      applyOp(id, op);
      break;
    }
    case S_CORRECT: {   // the server would not take where we went (or moved us: net::place): back to where it has us
      u32 id = (u32)r.var();
      QState q = readState(r, id);
      Entity* e = s.get(id);
      if (!r.ok || !e) return;
      if (q.parent != e->parent && s.get(q.parent)) s.setParent(id, q.parent, false);
      e->pos = qPos(q);
      e->rot = qRot(q);
      if (Character* c = engine().character(id, false)) c->setPosition(e->pos), c->setVelocity(vec3(0));
      st.corrections++;
      KLOG("net: the server placed %s at (%.1f %.1f %.1f)", e->name.c_str(), e->pos.x, e->pos.y, e->pos.z);
      break;
    }
  }
}

}  // namespace kosmos::net
