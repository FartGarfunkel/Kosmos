// net_repl.cpp: replication, both sides (the protocol is described at the top of net.cpp). Main thread only.
//  Server tick: entities born and gone -> SPAWN / DESTROY; this machine's terrain edits and grid voxels -> TEDIT / VEDIT
//  in log order; component fields that changed (10 Hz) -> PATCH; then the world for machines that just said hello;
//  then a transform snapshot per machine (only what is near its players, delta against the snapshot it acknowledged).
//  Client tick: the same detection for what this machine changed (sent to the server, which orders it, applies it and
//  passes it on), and the transforms of the entities it owns (its players), unreliable, with the snapshot ack.
#include <enet/enet.h>

#include <algorithm>

#include "net_internal.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }
static bool isPlayer(const Entity& e) {
  auto* s = e.get<Script>();
  return s && s->behaviour == "Player";
}
bool ownsHere(const Entity& e) {
  auto* n = e.get<NetObject>();
  return !n || n->owner == S().me;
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
  if (extrasTravel(t->name)) b.extra = extrasOf(c);
  return b;
}
static void rebase(Entity& e, Rep& rep) {
  rep.comps.clear();
  for (auto& c : e.comps)
    if (auto* t = componentType(c->typeName())) rep.comps[t->name] = baseOf(c.get(), t);
}

// The entity's component changes since the baseline (which it then updates): [n] then per component
// [type][op 0 change, 1 new, 2 removed][n fields][(index, value)...][has extra][msgpack merge patch]. False if none.
static bool diffEntity(Entity& e, Rep& rep, Writer& out) {
  Writer body;
  u64 n = 0;
  std::vector<std::string> present;
  for (auto& c : e.comps) {
    const ComponentType* t = componentType(c->typeName());
    if (!t) continue;
    present.push_back(t->name);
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
    }
    json patch;
    bool extra = false;
    if (extrasTravel(t->name)) {
      json ex = extrasOf(c.get());
      if (fresh) patch = ex, extra = !ex.empty();
      else if (ex != b.extra) patch = mergeDiff(b.extra, ex), extra = !patch.empty();
      b.extra = std::move(ex);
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
    if (std::find(present.begin(), present.end(), it->first) == present.end()) {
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

static bool applyPatch(Reader& r, Entity& e, Rep& rep) {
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
    if (op == 2) {
      if (Component* c = e.get(type)) s.removeComponent(&e, c);
      rep.comps.erase(type);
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
      const u8* at = r.p;
      getField(r, c, t->fields[idx]);
      b.fields[idx].assign(at, r.p);
      changed = &t->fields[idx];
    }
    if (r.u8_()) {
      json patch = json::from_msgpack(r.blob(), true, false);
      if (patch.is_discarded()) return r.ok = false;
      if (op == 1 || !b.extra.is_object()) b.extra = json::object();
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
static Entity* loadEntityJson(const json& je) {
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
static void destroyHere(u32 id) {
  std::vector<u32> ids;
  collectTree(id, ids);
  for (u32 i : ids) {
    S().known.erase(i);
    S().reps.erase(i);
    S().journals.erase(i);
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
    }
}
static void detachJournals() {
  for (auto& [id, e] : sc().entities())
    if (Grid* g = e->get<Grid>()) g->grid.journal.reset();
  S().journals.clear();
}
static void writeCells(Writer& w, u32 id, const Cells& cells, size_t from, size_t n) {
  w.var(id);
  w.var(n);
  for (size_t i = from; i < from + n; i++) {
    w.svar(cells[i].first.x), w.svar(cells[i].first.y), w.svar(cells[i].first.z);
    w.u8_(cells[i].second);
  }
}
static void flushJournal(u32 id) {   // this machine's voxel changes on one grid, in order
  auto it = S().journals.find(id);
  if (it == S().journals.end() || !it->second || it->second->empty()) return;
  Cells& c = *it->second;
  for (size_t at = 0; at < c.size(); at += 2048) {
    Writer w(isServer() ? S_VEDIT : C_VEDIT);
    writeCells(w, id, c, at, std::min<size_t>(2048, c.size() - at));
    if (isServer()) broadcast(CH_WORLD, w);
    else toServer(CH_WORLD, w);
  }
  S().editsOut += c.size();
  c.clear();
}
static bool readCells(Reader& r, u32& id, Cells& cells) {
  id = (u32)r.var();
  u64 n = r.var();
  if (n > 65536) return false;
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
static void sendLog(_ENetPeer* to, u32 id, Terrain& t) {
  Writer w(S_TSYNC);
  w.var(id);
  w.blob(packJson(t.rt->editsToJson()));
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
  else {   // it must come before our pending edits: rebuild the log in the server's order
    std::vector<SdfEdit> all = t->rt->editsFrom(0);
    for (auto it = ts.pending.rbegin(); it != ts.pending.rend(); ++it)
      for (size_t i = all.size(); i-- > 0;)
        if (sameEdit(all[i], it->second)) {
          all.erase(all.begin() + (long)i);
          break;
        }
    all.push_back(e);
    for (auto& [s, p] : ts.pending) all.push_back(p);
    json j = json::array();
    for (auto& x : all) j.push_back(x.toJson());
    t->rt->editsFromJson(j);
  }
  ts.known = t->rt->editCount();
}

// ---- start / stop -----------------------------------------------------------------------------------------------------
void replStart() {
  State& st = S();
  st.known.clear();
  st.reps.clear();
  st.terrains.clear();
  st.snaps.assign(SNAP_RING, {});
  st.lastSnap = 0;
  for (auto& [id, e] : sc().entities()) {
    st.known.insert(id);
    if (isServer() && !e->get<NetObject>() && (e->get<RigidBody>() || e->get<Grid>() || e->get<Script>())) ensureNetObject(*e, 0);
    if (e->get<NetObject>()) rebase(*e, st.reps[id]);
    if (Terrain* t = e->get<Terrain>(); t && t->rt) st.terrains[id].known = st.terrains[id].confirmed = t->rt->editCount();
  }
  attachJournals();
  engine().simulates = [](const Entity& e) { return ownsHere(e); };
}
void replStop() {
  detachJournals();
  S().known.clear();
  S().reps.clear();
  S().terrains.clear();
  S().snaps.clear();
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
void entityFrame(Entity& e) {
  State& st = S();
  if (st.role == NetRole::Off || ownsHere(e)) return;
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

// a place on the ground a few metres round `around` (planet-local), the k-th of a ring
static dvec3 spotNear(u32 planet, dvec3 around, int k) {
  dvec3 up = glm::normalize(around);
  dvec3 t1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), t2 = glm::cross(up, t1);
  double ang = k * 1.3, d = 2.5 + 0.6 * k;
  dvec3 p = around + (t1 * std::cos(ang) + t2 * std::sin(ang)) * d;
  Terrain* t = terrainOf(planet);
  double r = t ? t->rt->surfaceRadius(p) + 1.2 : glm::length(around);
  return glm::normalize(p) * r;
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
  sendTo(p.peer, CH_WORLD, w);
  Writer s(S_SCENE);
  std::vector<u8> blob = packJson(sc().save());
  s.blob(blob);
  sendTo(p.peer, CH_WORLD, s);
  p.state = 2;
  p.joinedAt = nowSeconds();
  p.sent.assign(SENT_RING, {});
  st.playersDirty = true;
  KLOG("net: %s is in: sent the world (%s)", p.name.c_str(), fmtBytes((double)blob.size()).c_str());
}

void peerGone(Peer& p) {   // its players leave with it; whatever else it owned, the server simulates from now on
  std::vector<u32> drop;
  for (auto& [id, e] : sc().entities())
    if (auto* n = e->get<NetObject>(); n && n->owner == p.id) {
      if (isPlayer(*e)) drop.push_back(id);
      else n->owner = 0;
    }
  for (u32 id : drop) {
    if (!sc().get(id)) continue;
    destroyHere(id);
    Writer w(S_DESTROY);
    w.var(id);
    broadcast(CH_WORLD, w);
  }
  S().playersDirty = true;
}

static QState stateOf(Entity& e, const NetObject& n) {
  auto it = S().reps.find(e.id);
  if (n.owner != 0 && it != S().reps.end() && it->second.hasRaw) {   // a client's: what it said, not our drawn copy
    QState q = it->second.raw;
    q.id = e.id;
    return q;
  }
  return quantize(e.id, e.parent, e.pos, e.rot);
}

struct Cand { QState s; dvec3 world; float radius; int owner; };

static void sendSnapshot(Peer& p, const std::vector<Cand>& cands, double now) {
  State& st = S();
  std::vector<dvec3> viewers;   // its players
  for (auto& c : cands)
    if (c.owner == p.id)
      if (Entity* e = sc().get(c.s.id); e && isPlayer(*e)) viewers.push_back(c.world);
  std::vector<QState> cur;
  for (auto& c : cands) {
    if (c.owner == p.id) continue;   // it simulates those itself
    double R = c.radius == 0 ? st.radius : c.radius;
    bool near = R < 0;
    for (auto& v : viewers) near = near || glm::distance2(v, c.world) < R * R;
    if (near) cur.push_back(c.s);
  }
  static const std::vector<QState> none;
  const std::vector<QState>* base = &none;
  u32 baseSeq = 0;
  if (p.ack && p.sent[p.ack % SENT_RING].seq == p.ack) base = &p.sent[p.ack % SENT_RING].s, baseSeq = p.ack;
  const auto& B = *base;
  Writer body;
  u64 nChanged = 0;
  u32 prev = 0;
  size_t bi = 0;
  std::vector<u32> removed;
  for (auto& c : cur) {
    while (bi < B.size() && B[bi].id < c.id) removed.push_back(B[bi++].id);
    const QState* b = bi < B.size() && B[bi].id == c.id ? &B[bi++] : nullptr;
    u8 fl = 0;
    if (!b) fl = 8;
    else fl = (c.samePos(*b) ? 0 : 1) | (c.sameRot(*b) ? 0 : 2) | (c.parent == b->parent ? 0 : 4);
    if (!fl) continue;
    body.var(c.id - prev);
    prev = c.id;
    body.u8_(fl);
    if (fl & 8) writeState(body, c);
    else {
      if (fl & 4) body.var(c.parent);
      if (fl & 1)
        for (int k = 0; k < 3; k++) body.svar(c.p[k] - b->p[k]);
      if (fl & 2)
        for (int k = 0; k < 4; k++) body.svar(c.q[k] - b->q[k]);
    }
    nChanged++;
  }
  while (bi < B.size()) removed.push_back(B[bi++].id);
  u32 seq = p.nextSeq++;
  Writer w(S_SNAP);
  w.var(seq);
  w.var(baseSeq);
  w.f64(now);
  w.f64(sc().time);
  w.f32((float)sc().timeScale);
  w.var(nChanged);
  w.raw(body.b);
  w.var(removed.size());
  prev = 0;
  for (u32 id : removed) w.var(id - prev), prev = id;
  p.sent[seq % SENT_RING] = {seq, std::move(cur)};
  sendTo(p.peer, CH_MOVE, w);
  st.snapBytes = st.snapBytes * 0.95 + w.b.size() * 0.05;
  st.snapEnts = st.snapEnts * 0.95 + (double)nChanged * 0.05;
}

void serverTick(double now, bool fieldsDue) {
  State& st = S();
  Scene& s = sc();
  fixIdRange();
  // entities born and gone (parents before children: ids ascending)
  std::vector<u32> born, gone;
  for (auto& [id, e] : s.entities())
    if (!st.known.count(id)) born.push_back(id);
  for (u32 id : st.known)
    if (!s.get(id)) gone.push_back(id);
  std::sort(born.begin(), born.end());
  for (u32 id : gone) {
    st.known.erase(id), st.reps.erase(id), st.journals.erase(id), st.terrains.erase(id);
    Writer w(S_DESTROY);
    w.var(id);
    broadcast(CH_WORLD, w);
  }
  for (u32 id : born) {
    Entity* e = s.get(id);
    ensureNetObject(*e, 0);
    st.known.insert(id);
    rebase(*e, st.reps[id]);
    if (Terrain* t = e->get<Terrain>(); t && t->rt) st.terrains[id].known = st.terrains[id].confirmed = t->rt->editCount();
    Writer w(S_SPAWN);
    w.blob(packJson(entityToJson(*e)));
    broadcast(CH_WORLD, w);
    st.playersDirty |= isPlayer(*e);
  }
  attachJournals();
  // what this machine changed: terrain edits, voxels, fields
  for (auto& [id, e] : s.entities()) {
    if (Terrain* t = e->get<Terrain>(); t && t->rt) flushEditsServer(id, *t);
    if (e->get<Grid>()) flushJournal(id);
  }
  if (fieldsDue)
    for (auto& [id, e] : s.entities()) {
      auto* n = e->get<NetObject>();
      if (!n || !n->fields) continue;
      Writer w(S_PATCH);
      w.var(id);
      if (diffEntity(*e, st.reps[id], w)) broadcast(CH_WORLD, w);
    }
  // machines that just said hello get the world now: after this tick's news, so nothing arrives twice
  for (auto& p : st.peers)
    if (p.state == 1) sendWorld(p);
  // snapshots
  std::vector<Cand> cands;
  for (auto& [id, e] : s.entities()) {
    auto* n = e->get<NetObject>();
    if (!n || !n->transform || (e->get<Body>() && e->get<Body>()->onRails)) continue;
    cands.push_back({stateOf(*e, *n), s.world(e.get()).pos, n->radius, n->owner});
  }
  std::sort(cands.begin(), cands.end(), [](auto& a, auto& b) { return a.s.id < b.s.id; });
  for (auto& p : st.peers)
    if (p.state == 2) sendSnapshot(p, cands, now);
}

void onClientMessage(Peer& p, u8 type, Reader& r) {
  State& st = S();
  Scene& s = sc();
  double now = nowSeconds();
  switch (type) {
    case C_STATE: {
      u32 ack = (u32)r.var();
      double ct = r.f64();
      if (!r.ok) return;
      p.clock.heard(ct, now);
      if (ack > p.ack) p.ack = ack;
      u64 n = r.var();
      for (u64 i = 0; i < n && r.ok; i++) {
        u32 id = (u32)r.var();
        QState q = readState(r, id);
        Entity* e = s.get(id);
        auto* no = e ? e->get<NetObject>() : nullptr;
        if (!r.ok || !no || no->owner != p.id) continue;
        Rep& rep = st.reps[id];
        if (rep.hasRaw && ct <= rep.rawClientT) continue;   // older than what we have
        if (rep.hasRaw && rep.raw.parent == q.parent && st.maxSpeed > 0 && rep.rawClientT >= 0) {   // no faster than allowed
          double dist = glm::distance(qPos(q), qPos(rep.raw)), allowed = st.maxSpeed * std::max(ct - rep.rawClientT, 0.05) + 3.0;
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
      if (!unpackJson(r.blob(), je) || !je.is_object()) return;
      u32 id = je.value("id", 0u);
      if (!id || !inRange(id, p.id) || s.get(id)) {   // not an id of theirs: it goes away on their side
        Writer w(S_DESTROY);
        w.var(id);
        sendTo(p.peer, CH_WORLD, w);
        return;
      }
      bool player = false;
      if (je.contains("components") && je["components"].contains("Script"))
        player = je["components"]["Script"].value("behaviour", "") == "Player";
      int owner = player ? p.id : 0;   // players stay with their machine; anything else the server simulates
      je["components"]["NetObject"]["owner"] = owner;
      Entity* e = loadEntityJson(je);
      if (!e) return;
      st.known.insert(id);
      rebase(*e, st.reps[id]);
      attachJournals();
      Writer w(S_SPAWN);
      w.blob(packJson(entityToJson(*e)));
      broadcast(CH_WORLD, w, owner == p.id ? p.id : -1);   // (the maker hears it back if it lost the ownership)
      st.playersDirty |= player;
      break;
    }
    case C_DESTROY: {
      u32 id = (u32)r.var();
      Entity* e = s.get(id);
      auto* n = e ? e->get<NetObject>() : nullptr;
      if (!e || (n && n->owner != p.id && n->owner != 0)) return;
      destroyHere(id);
      Writer w(S_DESTROY);
      w.var(id);
      broadcast(CH_WORLD, w, p.id);
      st.playersDirty = true;
      break;
    }
    case C_PATCH: {
      u32 id = (u32)r.var();
      Entity* e = s.get(id);
      auto* n = e ? e->get<NetObject>() : nullptr;
      if (!e || !n || (n->owner != p.id && n->owner != 0)) return;
      Writer w(S_PATCH);
      w.var(id);
      w.raw(r.p, (size_t)(r.e - r.p));
      int owner = n->owner;
      if (!applyPatch(r, *e, st.reps[id])) return;
      if (auto* n2 = e->get<NetObject>(); n2 && n2->owner != owner) n2->owner = owner;   // ownership is the server's call
      broadcast(CH_WORLD, w, p.id);
      break;
    }
    case C_TEDIT: {
      u32 id = (u32)r.var(), seq = (u32)r.var();
      SdfEdit e = readEdit(r);
      Terrain* t = terrainOf(id);
      if (!r.ok || !t) return;
      bool ok = std::isfinite(e.center.x) && std::isfinite(e.center.y) && std::isfinite(e.center.z) && e.radius > 0 && e.radius <= 16 &&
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
    case C_VEDIT: {
      u32 id;
      Cells cells;
      if (!readCells(r, id, cells) || !s.get(id) || !s.get(id)->get<Grid>()) return;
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
bool loadWorld(Reader& r) {
  State& st = S();
  Engine& en = engine();
  json j;
  if (!unpackJson(r.blob(), j) || !j.is_object()) return false;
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
  replStart();
  en.spawnPlanet = st.spawnPlanet;
  en.play();   // (it may pick another machine's player for us: ours are made below)
  for (size_t i = 0; i < en.players.size(); i++) {
    LocalPlayer& lp = en.players[i];
    if (lp.entity && inRange(lp.entity, st.me) && sc().get(lp.entity)) continue;
    lp.entity = en.spawnPlayer((int)i);
    Entity* e = sc().get(lp.entity);
    if (!e) continue;
    e->name = i ? strf("%s (%d)", st.name.c_str(), (int)i + 1) : st.name;
    if (st.hasSpawnPos && e->parent == st.spawnPlanet) e->pos = i ? spotNear(e->parent, st.spawnPos, (int)i + 4) : st.spawnPos;
    else e->pos = spotNear(e->parent, e->pos, st.me + (int)i * 8);
  }
  st.cstate = 3;
  KLOG("net: in the world: %d entities, our player %u", (int)sc().entities().size(), en.players.empty() ? 0u : en.players[0].entity);
  return true;
}

static void onSnapshot(Reader& r) {
  State& st = S();
  if (st.cstate != 3) return;
  u32 seq = (u32)r.var(), baseSeq = (u32)r.var();
  double ts = r.f64(), sceneT = r.f64();
  float tscale = r.f32();
  if (!r.ok || seq <= st.lastSnap) return;
  static const std::vector<QState> none;
  const std::vector<QState>* base = &none;
  if (baseSeq) {
    const State::Snap& sn = st.snaps[baseSeq % SNAP_RING];
    if (sn.seq != baseSeq) return;   // (too old to decode: our ack makes the next one decodable)
    base = &sn.s;
  }
  const auto& B = *base;
  u64 n = r.var();
  std::vector<QState> changed;
  changed.reserve(n);
  u32 id = 0;
  for (u64 i = 0; i < n && r.ok; i++) {
    id += (u32)r.var();
    u8 fl = r.u8_();
    if (fl & 8) {
      changed.push_back(readState(r, id));
      continue;
    }
    auto it = std::lower_bound(B.begin(), B.end(), id, [](const QState& s, u32 v) { return s.id < v; });
    if (it == B.end() || it->id != id) return;
    QState s = *it;
    if (fl & 4) s.parent = (u32)r.var();
    if (fl & 1)
      for (int k = 0; k < 3; k++) s.p[k] += r.svar();
    if (fl & 2)
      for (int k = 0; k < 4; k++) s.q[k] = (i16)(s.q[k] + r.svar());
    changed.push_back(s);
  }
  u64 nr = r.var();
  std::vector<u32> removed;
  id = 0;
  for (u64 i = 0; i < nr && r.ok; i++) id += (u32)r.var(), removed.push_back(id);
  if (!r.ok) return;
  std::vector<QState> full;   // the base, minus what left, with what changed
  full.reserve(B.size() + changed.size());
  size_t ci = 0, ri = 0;
  for (auto& b : B) {
    while (ci < changed.size() && changed[ci].id < b.id) full.push_back(changed[ci++]);
    if (ci < changed.size() && changed[ci].id == b.id) {
      full.push_back(changed[ci++]);
      continue;
    }
    while (ri < removed.size() && removed[ri] < b.id) ri++;
    if (ri < removed.size() && removed[ri] == b.id) continue;
    full.push_back(b);
  }
  while (ci < changed.size()) full.push_back(changed[ci++]);
  st.lastSnap = seq;
  double now = nowSeconds();
  st.serverClock.heard(ts, now);
  Scene& scn = sc();   // the scene clock follows the server's (orbits, days)
  scn.timeScale = tscale;
  double target = sceneT + std::max(0.0, now + st.serverClock.off - ts) * tscale, d = target - scn.time;
  scn.time = std::fabs(d) > 2 ? target : scn.time + d * 0.1;
  for (auto& s : full) {
    Entity* e = scn.get(s.id);
    if (!e || ownsHere(*e)) continue;
    Rep& rep = st.reps[s.id];
    if (rep.interpParent != s.parent) {
      rep.interp.reset();
      rep.interpParent = s.parent;
    }
    if (e->parent != s.parent && (!s.parent || scn.get(s.parent))) scn.setParent(s.id, s.parent, false);
    rep.interp.push(ts, now, st.serverClock.off, qPos(s), qRot(s));
  }
  st.snapEnts = st.snapEnts * 0.95 + (double)changed.size() * 0.05;
  st.snaps[seq % SNAP_RING] = {seq, std::move(full)};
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
    st.known.erase(id), st.reps.erase(id), st.journals.erase(id), st.terrains.erase(id);
    Writer w(C_DESTROY);
    w.var(id);
    toServer(CH_WORLD, w);
  }
  for (u32 id : born) {
    Entity* e = s.get(id);
    ensureNetObject(*e, st.me)->owner = st.me;
    st.known.insert(id);
    rebase(*e, st.reps[id]);
    Writer w(C_SPAWN);
    w.blob(packJson(entityToJson(*e)));
    toServer(CH_WORLD, w);
  }
  attachJournals();
  for (auto& [id, e] : s.entities()) {
    if (Terrain* t = e->get<Terrain>(); t && t->rt) flushEditsClient(id, *t);
    if (e->get<Grid>()) flushJournal(id);
  }
  if (fieldsDue)
    for (auto& [id, e] : s.entities()) {
      auto* n = e->get<NetObject>();
      if (!n || !n->fields || (n->owner != st.me && n->owner != 0)) continue;   // (other clients' are theirs to change)
      Writer w(C_PATCH);
      w.var(id);
      if (diffEntity(*e, st.reps[id], w)) toServer(CH_WORLD, w);
    }
  // our entities' transforms (players): while they move, for 0.5 s after, then once a second; with the snapshot ack
  Writer body;
  u64 n = 0;
  for (auto& [id, e] : s.entities()) {
    auto* no = e->get<NetObject>();
    if (!no || no->owner != st.me || !no->transform || e->get<Body>()) continue;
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
  w.var(st.lastSnap);
  w.f64(now);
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
      if (Terrain* t = e->get<Terrain>(); t && t->rt) st.terrains[e->id].known = st.terrains[e->id].confirmed = t->rt->editCount();
      attachJournals();
      break;
    }
    case S_DESTROY: {
      u32 id = (u32)r.var();
      if (s.get(id)) destroyHere(id);
      break;
    }
    case S_PATCH: {
      u32 id = (u32)r.var();
      Entity* e = s.get(id);
      if (e) applyPatch(r, *e, st.reps[id]);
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
    case S_TSYNC: {
      u32 id = (u32)r.var();
      json j;
      Terrain* t = terrainOf(id);
      if (!unpackJson(r.blob(), j) || !t) return;
      t->rt->editsFromJson(j);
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
    case S_CORRECT: {   // the server would not take where we went: back to where it has us
      u32 id = (u32)r.var();
      QState q = readState(r, id);
      Entity* e = s.get(id);
      if (!r.ok || !e) return;
      e->pos = qPos(q);
      e->rot = qRot(q);
      if (Character* c = engine().character(id, false)) c->setPosition(e->pos), c->setVelocity(vec3(0));
      st.corrections++;
      KWARN("net: the server put %s back", e->name.c_str());
      break;
    }
  }
}

}  // namespace kosmos::net
