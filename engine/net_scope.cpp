// net_scope.cpp: interest management (server) and snapshots (both sides). Main thread only.
//  Server, each replication tick, per client (Torque's ghosting, NetConnection::ghostWritePacket):
//   1. scope: the ghost roots (NetObject entities whose parent has none) near its players (a spatial hash; in within
//      `radius`, out beyond radius * hysteresis), plus its own, plus `radius < 0` ones, filtered by ownerOnly and
//      net::setVisibility. A root brings everything under it.
//   2. ghosts that left scope are removed on the client (S_DESTROY) after a short grace time; new ones are queued.
//   3. every ghost with something to send (a spawn, changed fields, a moved transform) gets a priority (distance,
//      in view, moving across the view, interest, ticks it has waited) and they go highest first while the client's
//      bandwidth budget lasts: spawns and field patches as reliable world messages, transforms into snapshot packets
//      of at most SNAP_MTU bytes. Whatever did not fit waits, and its priority grows.
//  Snapshot transforms are deltas against the last state the client acknowledged for that entity (its acks say
//  which packets came: newest + 32 bits); a lost packet's transforms go again unless they changed since.
//  Client: decodes the packets, keeps each entity's last RECV_RING states as baselines, feeds the interpolation.
#include <enet/enet.h>

#include <algorithm>

#include "net_internal.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }
static bool extrasTravel(const std::string& type) { return type != Terrain::TYPE && type != Grid::TYPE; }

// ---- field changes (server) ------------------------------------------------------------------------------------------
static void putFieldBytes(Writer& w, void* c, const Field& f) {   // (same encoding as net_repl.cpp putField)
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
static json extrasOf(Component* c) {
  json j = json::object();
  c->save(j);
  if (!strcmp(c->typeName(), Script::TYPE) && j.contains("props") && j["props"].is_object()) j["props"].erase("local");
  return j;
}

bool detectChanges(Entity& e, Rep& rep, u8 writer) {
  State& st = S();
  u32 ver = st.fieldVersion + 1;
  bool any = false;
  std::vector<const char*> present;
  for (auto& c : e.comps) {
    const ComponentType* t = componentType(c->typeName());
    if (!t) continue;
    present.push_back(t->name.c_str());
    bool fresh = !rep.comps.count(t->name);
    CompBase& b = rep.comps[t->name];
    size_t n = t->fields.size();
    b.fields.resize(n);
    b.ver.resize(n, 0);
    b.who.resize(n, 0);
    Writer one;
    for (size_t i = 0; i < n; i++) {
      one.b.clear();
      putFieldBytes(one, c.get(), t->fields[i]);
      if (!fresh && one.b == b.fields[i]) continue;
      b.fields[i] = one.b;
      b.ver[i] = ver, b.who[i] = writer;
      any = true;
    }
    if (extrasTravel(t->name)) {
      json ex = extrasOf(c.get());
      if (fresh || ex != b.extra) {
        b.extra = std::move(ex);
        b.extraVer = ver, b.extraWho = writer;
        any = true;
      }
    }
  }
  for (auto it = rep.comps.begin(); it != rep.comps.end();) {
    bool here = false;
    for (auto* p : present) here |= it->first == p;
    if (!here) {
      rep.removed.push_back({it->first, ver});
      if (rep.removed.size() > 16) rep.removed.erase(rep.removed.begin());
      it = rep.comps.erase(it);
      any = true;
    } else ++it;
  }
  if (any) rep.ver = st.fieldVersion = ver;
  return any;
}

// the changes a client has not seen (since version `since`), not the ones it made itself: PATCH body (op 3: fields +
// whole extra data; op 2: removed)
static bool writeGhostFields(Writer& w, Rep& rep, u32 since, u8 peer) {
  Writer body;
  u64 n = 0;
  for (auto& [name, b] : rep.comps) {
    Writer fw;
    u64 nf = 0;
    for (size_t i = 0; i < b.fields.size() && i < b.ver.size(); i++)
      if (b.ver[i] > since && b.who[i] != peer) {
        fw.u8_((u8)i);
        fw.raw(b.fields[i]);
        nf++;
      }
    bool ex = extrasTravel(name) && b.extraVer > since && b.extraWho != peer;
    if (!nf && !ex) continue;
    body.str(name);
    body.u8_(3);
    body.var(nf);
    body.raw(fw.b);
    body.u8_(ex ? 1 : 0);
    if (ex) body.blob(json::to_msgpack(b.extra));
    n++;
  }
  for (auto& [name, v] : rep.removed)
    if (v > since && !rep.comps.count(name)) {
      body.str(name);
      body.u8_(2);
      n++;
    }
  if (!n) return false;
  w.var(n);
  w.raw(body.b);
  return true;
}

// ---- this tick's replicated entities -----------------------------------------------------------------------------------
struct GEnt {
  u32 id = 0, root = 0;
  Entity* e = nullptr;
  NetObject* n = nullptr;
  dvec3 world{0}, vel{0};
  float interest = 0;
  bool player = false, xform = true, stateDone = false;
  QState state;
};
struct View {
  dvec3 pos, fwd;
};
struct Tick {
  std::vector<GEnt> ents;
  std::unordered_map<u32, int> index;
  std::unordered_map<u32, std::vector<int>> members;   // root -> its NetObject entities (root first)
  std::vector<int> roots, always, custom;              // roots: all; always: radius < 0; custom: radius > 0
  std::unordered_map<u64, std::vector<int>> grid;      // default-radius roots by cell
  double cell = 300;
  int find(u32 id) const {
    auto it = index.find(id);
    return it == index.end() ? -1 : it->second;
  }
  const QState& state(int i) {
    GEnt& g = ents[(size_t)i];
    if (!g.stateDone) g.state = stateOf(*g.e, *g.n), g.stateDone = true;
    return g.state;
  }
};
static std::unordered_map<u32, dvec3> g_prevWorld;
static u64 cellKey(i64 x, i64 y, i64 z) { return (u64(x & 0x1fffff) << 42) | (u64(y & 0x1fffff) << 21) | u64(z & 0x1fffff); }

static void buildTick(Tick& T, double dt) {
  State& st = S();
  Scene& s = sc();
  std::unordered_map<u32, WorldXf> frames;   // parent world transforms (most entities share a planet)
  auto parentXf = [&](u32 pid) -> const WorldXf& {
    auto it = frames.find(pid);
    if (it != frames.end()) return it->second;
    return frames[pid] = pid ? s.world(pid) : WorldXf{};
  };
  for (auto& [id, e] : s.entities()) {
    auto* n = e->get<NetObject>();
    if (!n) continue;
    GEnt g;
    g.id = id;
    g.e = e.get();
    g.n = n;
    g.root = id;
    for (Entity* p = s.get(e->parent); p && p->get<NetObject>(); p = s.get(p->parent)) g.root = p->id;
    g.world = parentXf(e->parent).toWorld(e->pos);
    auto pw = g_prevWorld.find(id);
    g.vel = pw != g_prevWorld.end() && dt > 0 ? (g.world - pw->second) / dt : dvec3(0);
    g.player = isPlayerEntity(*e);
    g.interest = n->priority > 0 ? n->priority : (g.player || e->get("Vehicle")) ? 0.75f : 0.f;
    g.xform = n->transform && !(e->get<Body>() && e->get<Body>()->onRails);
    T.index[id] = (int)T.ents.size();
    T.ents.push_back(g);
  }
  g_prevWorld.clear();
  for (auto& g : T.ents) g_prevWorld[g.id] = g.world;
  T.cell = std::max(16.0, st.radius * 0.5);
  for (int i = 0; i < (int)T.ents.size(); i++) {
    GEnt& g = T.ents[(size_t)i];
    if (g.root != g.id) continue;
    T.roots.push_back(i);
    if (g.n->radius < 0) T.always.push_back(i);
    else if (g.n->radius > 0) T.custom.push_back(i);
    else T.grid[cellKey((i64)std::floor(g.world.x / T.cell), (i64)std::floor(g.world.y / T.cell), (i64)std::floor(g.world.z / T.cell))].push_back(i);
  }
  for (int i = 0; i < (int)T.ents.size(); i++) T.members[T.ents[(size_t)i].root].push_back(i);
  for (auto& [r, v] : T.members)   // root first, then by depth-ish (ids grow with creation: parents first)
    std::sort(v.begin(), v.end(), [&](int a, int b) {
      bool ra = T.ents[(size_t)a].id == r, rb = T.ents[(size_t)b].id == r;
      return ra != rb ? ra : T.ents[(size_t)a].id < T.ents[(size_t)b].id;
    });
}

// Ported from Torque3D Engine/source/T3D/gameBase/gameBase.cpp GameBase::getUpdatePriority (MIT, Copyright (c) 2012
// GarageGames, LLC): each weight 0..1 (distance, in the field of view, speed across the view, interest, updates
// skipped), weighted together. Changed: several viewers (split-screen: the best counts); the field-of-view test uses
// the cosine of the half angle itself (Torque's cosFov * 1.5 never passes for a 90 degree view).
static float updatePriority(const GEnt& g, const std::vector<View>& views, double visibleDistance, int skips) {
  const float sUpFov = 1.0f, sUpDistance = 0.4f, sUpVelocity = 0.4f, sUpSkips = 0.2f, sUpInterest = 0.2f;
  const double cosFov = 0.5;   // 60 degrees either side of where the player looks
  float wSkips = skips * 0.5f, wInterest = g.interest, best = wSkips * sUpSkips + wInterest * sUpInterest;
  for (auto& v : views) {
    dvec3 pos = g.world - v.pos;
    double dist = glm::length(pos);
    if (dist == 0.0) dist = 0.001;
    pos *= 1.0 / dist;
    float wDistance = dist < visibleDistance ? float(1.0 - dist / visibleDistance) : 0.0f;
    bool inFov = glm::dot(pos, v.fwd) > cosFov;
    float wFov = inFov ? 1.0f : 0.0f;
    float wVelocity = 0.0f;
    if (inFov) wVelocity = std::min(1.0f, (float)(glm::length(glm::cross(v.fwd, g.vel)) / visibleDistance));
    best = std::max(best, wFov * sUpFov + wDistance * sUpDistance + wVelocity * sUpVelocity + wSkips * sUpSkips + wInterest * sUpInterest);
  }
  return best;
}

// ---- spawning a ghost on one client: the entity, everything under it that has no NetObject of its own, and the
//      NetObject children waiting for it (parents always first) -----------------------------------------------------
static size_t spawnTree(Peer& p, u32 id) {
  Entity* e = sc().get(id);
  if (!e) return 0;
  Writer w(S_SPAWN);
  w.blob(packJson(entityToJson(*e)));
  sendTo(p.peer, CH_WORLD, w);
  size_t bytes = w.b.size();
  if (e->get<NetObject>()) {
    Ghost& g = p.ghosts[id];
    g.state = 1;
    g.fieldVer = S().fieldVersion;
    g.hasSent = g.hasAcked = false;   // (its first snapshot record is absolute and carries a fresh time)
    g.sentSeq = 0;
    g.ackedSeq = p.nextSeq;           // (acks of packets from before this spawn never count for it)
    g.skips = 0;
  }
  for (u32 c : std::vector<u32>(e->children)) {
    Entity* ce = sc().get(c);
    if (!ce) continue;
    if (ce->get<NetObject>()) {
      auto it = p.ghosts.find(c);
      if (it != p.ghosts.end() && it->second.state == 0) bytes += spawnTree(p, c);
    } else bytes += spawnTree(p, c);
  }
  return bytes;
}

void ghostMade(Peer& p, u32 id, bool resend) {
  Ghost& g = p.ghosts[id];
  g.root = id;
  for (Entity* e = sc().get(sc().get(id) ? sc().get(id)->parent : 0); e && e->get<NetObject>(); e = sc().get(e->parent)) g.root = e->id;
  g.state = resend ? 0 : 1;
  g.fieldVer = S().fieldVersion;
  g.since = nowSeconds();
  g.ackedSeq = p.nextSeq;
}

void ghostGone(u32 id) {
  bool anyone = false;
  Writer w(S_DESTROY);
  w.var(id);
  for (auto& p : S().peers) {
    auto it = p.ghosts.find(id);
    if (it == p.ghosts.end()) continue;
    anyone = true;
    if (it->second.state == 1 && p.state == 2) sendTo(p.peer, CH_WORLD, w);
    p.ghosts.erase(it);
  }
  if (!anyone) broadcast(CH_WORLD, w);   // (a static entity: everyone has it)
}

// ---- acks -------------------------------------------------------------------------------------------------------------
void onAcks(Peer& p, u32 ack, u32 bits) {
  if (!ack || ack >= p.nextSeq || p.sent.empty()) return;
  if (ack > p.ack) p.ack = ack;
  if (ack <= p.ackDone) return;
  u32 from = std::max(p.ackDone + 1, ack >= (u32)SENT_RING ? ack - SENT_RING + 1 : 1u);
  for (u32 s = from; s <= ack; s++) {
    SentSnap& ss = p.sent[s % SENT_RING];
    if (ss.seq != s) continue;
    bool got = s == ack || (ack - s <= 32 && ((bits >> (ack - s - 1)) & 1));
    (got ? p.snapsGot : p.snapsLost)++;
    for (auto& rec : ss.recs) {
      auto it = p.ghosts.find(rec.id);
      if (it == p.ghosts.end()) continue;
      Ghost& g = it->second;
      if (s < g.ackedSeq && !g.hasAcked) continue;   // (from before it was spawned)
      if (got) {
        if (!g.hasAcked || s > g.ackedSeq) g.acked = rec.s, g.ackedSeq = s, g.ackedIdx = rec.idx, g.hasAcked = true;
      } else if (g.sentSeq == s) g.sentSeq = 0;   // lost: goes again (unless it changed meanwhile: then the new state goes)
    }
    ss.recs.clear();
  }
  p.ackDone = ack;
}
void writeAcks(Writer& w) {
  w.var(S().lastSnap);
  w.u32_(S().snapBits);
}

// ---- one client's pass --------------------------------------------------------------------------------------------------
struct SnapOut {
  Peer& p;
  double now;
  Writer recs;
  u64 n = 0;
  u32 prevId = 0;
  bool first = true;
  std::vector<SentSnap::Rec> sent;
  size_t bytes = 0, recBytes = 0;   // all packets / the records in them (charged as they were added)
  explicit SnapOut(Peer& pp, double t) : p(pp), now(t) {}
  void flush(bool force) {
    if (!n && !force) return;
    State& st = S();
    u32 seq = p.nextSeq++;
    Writer w(S_SNAP);
    w.var(seq);
    w.f64(now);
    w.f64(sc().time);
    w.f32((float)sc().timeScale);
    w.f64(p.echoT);
    w.u16_((u16)std::clamp((now - p.echoAt) * 1000.0, 0.0, 65535.0));
    w.u8_(first ? 1 : 0);
    if (first) writePredAcks(p, w);
    w.var(n);
    w.raw(recs.b);
    sendTo(p.peer, CH_MOVE, w);
    bytes += w.b.size();
    SentSnap& ss = p.sent[seq % SENT_RING];
    ss.seq = seq;
    ss.recs = std::move(sent);
    sent.clear();
    recs.b.clear();
    st.snapBytes = st.snapBytes * 0.95 + (double)w.b.size() * 0.05;
    st.snapEnts = st.snapEnts * 0.95 + (double)n * 0.05;
    p.recsOut += n;
    n = 0;
    prevId = 0;
    first = false;
  }
  size_t add(u32 id, Ghost& g, const QState& c) {   // one transform record (returns its bytes)
    if (recs.b.size() > SNAP_MTU - 64) flush(false);
    size_t at = recs.b.size();
    u32 seq = p.nextSeq;   // the packet it will go in
    recs.svar((i64)id - (i64)prevId);
    prevId = id;
    bool delta = g.hasAcked && seq - g.ackedSeq < 250 && g.sendIdx - g.ackedIdx < (u32)RECV_RING - 4;
    if (!delta) {
      recs.u8_(8);
      writeState(recs, c);
    } else {
      const QState& b = g.acked;
      u8 fl = (c.samePos(b) ? 0 : 1) | (c.sameRot(b) ? 0 : 2) | (c.parent == b.parent ? 0 : 4);
      recs.u8_(fl);
      recs.u8_((u8)(seq - g.ackedSeq));
      if (fl & 4) recs.var(c.parent);
      if (fl & 1)
        for (int k = 0; k < 3; k++) recs.svar(c.p[k] - b.p[k]);
      if (fl & 2)
        for (int k = 0; k < 4; k++) recs.svar(c.q[k] - b.q[k]);
    }
    g.sent = c;
    g.hasSent = true;
    g.sentSeq = seq;
    g.sendIdx++;
    sent.push_back({id, g.sendIdx, c});
    n++;
    recBytes += recs.b.size() - at;
    return recs.b.size() - at;
  }
};

static void peerPass(Peer& p, Tick& T, double now) {
  State& st = S();
  double dt = p.lastPass > 0 ? std::clamp(now - p.lastPass, 0.0, 0.5) : 1.0 / std::max(1.0, st.rate);
  p.lastPass = now;
  p.credit = std::min(p.credit + st.bandwidth * dt, st.bandwidth * dt * 2.0);
  if (p.sent.size() != SENT_RING) p.sent.assign(SENT_RING, {});
  // viewers: its players (where they are and look)
  std::vector<View> views;
  for (auto& g : T.ents)
    if (g.player && g.n->owner == p.id) views.push_back({g.world, glm::normalize(sc().world(g.e).rot * dvec3(0, 0, -1))});
  if (views.empty() && p.hasViewHint) views.push_back({p.viewHint, dvec3(0, 0, -1)});
  // 1. scope (per root)
  std::vector<u8> in(T.ents.size(), 0);
  double R = std::max(1.0, st.radius), Rout = R * std::max(1.0, st.hysteresis);
  auto ghosted = [&](u32 id) {
    auto it = p.ghosts.find(id);
    return it != p.ghosts.end();
  };
  auto near = [&](int i, double r) {
    double ro = ghosted(T.ents[(size_t)i].id) ? r * std::max(1.0, st.hysteresis) : r;
    for (auto& v : views)
      if (glm::distance2(v.pos, T.ents[(size_t)i].world) < ro * ro) return true;
    return false;
  };
  for (int i : T.always) in[(size_t)i] = 1;
  for (int i : T.custom) in[(size_t)i] = near(i, T.ents[(size_t)i].n->radius);
  int reach = (int)std::ceil(Rout / T.cell);
  for (auto& v : views) {
    i64 cx = (i64)std::floor(v.pos.x / T.cell), cy = (i64)std::floor(v.pos.y / T.cell), cz = (i64)std::floor(v.pos.z / T.cell);
    for (i64 x = cx - reach; x <= cx + reach; x++)
      for (i64 y = cy - reach; y <= cy + reach; y++)
        for (i64 z = cz - reach; z <= cz + reach; z++) {
          auto it = T.grid.find(cellKey(x, y, z));
          if (it == T.grid.end()) continue;
          for (int i : it->second)
            if (!in[(size_t)i]) in[(size_t)i] = near(i, R);
        }
  }
  for (int i : T.roots) {
    GEnt& g = T.ents[(size_t)i];
    if (g.n->owner == p.id) in[(size_t)i] = 1;
    else if (g.n->ownerOnly) in[(size_t)i] = 0;
    if (st.visibility) {
      int v = st.visibility(*g.e, p.id);
      if (v != 0) in[(size_t)i] = v > 0;
    }
  }
  // 2. what left scope goes (after 0.5 s out: no flicker at the edge); what came in is queued
  std::vector<u32> drop;
  for (auto& [id, g] : p.ghosts) {
    int i = T.find(id);
    if (i < 0) {
      drop.push_back(id);
      continue;
    }
    GEnt& ge = T.ents[(size_t)i];
    int ri = T.find(ge.root);
    bool stays = ge.root == g.root && ri >= 0 && in[(size_t)ri];
    if (stays) {
      g.outSince = -1;
      continue;
    }
    if (g.outSince < 0) g.outSince = now;
    if (now - g.outSince >= 0.5 || ge.root != g.root) drop.push_back(id);
  }
  for (u32 id : drop) {
    auto it = p.ghosts.find(id);
    if (it == p.ghosts.end()) continue;
    bool top = true;   // only the topmost ghost of what goes is destroyed on the client (it takes its subtree)
    for (Entity* e = sc().get(sc().get(id) ? sc().get(id)->parent : 0); e; e = sc().get(e->parent))
      if (std::find(drop.begin(), drop.end(), e->id) != drop.end()) top = false;
    if (top && it->second.state == 1) {
      Entity* e = sc().get(id);
      auto* n = e ? e->get<NetObject>() : nullptr;
      if (!n || n->owner != p.id) {
        Writer w(S_DESTROY);
        w.var(id);
        sendTo(p.peer, CH_WORLD, w);
        p.credit -= (double)w.b.size();
      }
    }
    p.ghosts.erase(it);
  }
  for (int ri : T.roots) {
    if (!in[(size_t)ri]) continue;
    for (int i : T.members[T.ents[(size_t)ri].id]) {
      GEnt& ge = T.ents[(size_t)i];
      if (p.ghosts.count(ge.id)) continue;
      Ghost g;
      g.root = ge.root;
      g.since = now;
      g.fieldVer = st.fieldVersion;
      g.ackedSeq = p.nextSeq;
      g.state = ge.n->owner == p.id ? 1 : 0;   // (its own: it has them)
      p.ghosts[ge.id] = g;
    }
  }
  // 3. what each ghost needs, by priority, while the budget lasts
  struct Cand {
    float prio;
    u32 id;
    int i;
  };
  std::vector<Cand> cands;
  int live = 0;
  for (auto& [id, g] : p.ghosts) {
    int i = T.find(id);
    if (i < 0) continue;
    GEnt& ge = T.ents[(size_t)i];
    live += g.state == 1;
    bool own = ge.n->owner == p.id, need = false;
    if (own && g.state == 1) {   // its own: only what the server changed in its fields (never transforms or spawns)
      auto rit = st.reps.find(id);
      need = ge.n->fields && rit != st.reps.end() && rit->second.ver > g.fieldVer;
    } else if (g.state == 0) {
      Entity* par = sc().get(ge.e->parent);
      if (par && par->get<NetObject>()) {   // a NetObject parent not there yet: it comes with the parent
        auto pit = p.ghosts.find(par->id);
        if (pit == p.ghosts.end() || pit->second.state == 0) continue;
      }
      need = true;
    } else {
      auto rit = st.reps.find(id);
      if (ge.n->fields && rit != st.reps.end() && rit->second.ver > g.fieldVer) need = true;
      if (!need && ge.xform) {
        const QState& c = T.state(i);
        need = !g.hasSent || g.sentSeq == 0 || !c.samePos(g.sent) || !c.sameRot(g.sent) || c.parent != g.sent.parent;
        need |= g.restAt >= 0 && now >= g.restAt;   // (polishC) it stopped: its place once more
      }
    }
    if (!need) {
      g.skips = 0;
      continue;
    }
    float pr = updatePriority(ge, views, std::max(st.radius, 1.0), g.skips) + (g.state == 0 ? 0.5f : 0.f);
    g.prio = pr;
    cands.push_back({pr, id, i});
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.prio != b.prio ? a.prio > b.prio : a.id < b.id; });
  SnapOut out(p, now);
  size_t served = 0;
  for (auto& c : cands) {
    if (p.credit <= 0) break;
    auto git = p.ghosts.find(c.id);
    if (git == p.ghosts.end()) continue;
    Ghost& g = git->second;
    GEnt& ge = T.ents[(size_t)c.i];
    if (g.state == 0) {
      p.credit -= (double)spawnTree(p, c.id);
      served++;
      continue;
    }
    auto rit = st.reps.find(c.id);
    if (ge.n->fields && rit != st.reps.end() && rit->second.ver > g.fieldVer) {
      Writer w(S_PATCH);
      w.var(c.id);
      w.var(p.patchSeq);   // (its own changes up to this one are in: older news must not undo newer ones of its own)
      if (writeGhostFields(w, rit->second, g.fieldVer, p.id)) {
        sendTo(p.peer, CH_WORLD, w);
        p.credit -= (double)w.b.size();
      }
      g.fieldVer = rit->second.ver;
    }
    if (ge.xform && ge.n->owner != p.id) {
      const QState& s = T.state(c.i);
      bool changed = !g.hasSent || g.sentSeq == 0 || !s.samePos(g.sent) || !s.sameRot(g.sent) || s.parent != g.sent.parent;
      bool rest = !changed && g.restAt >= 0 && now >= g.restAt;   // (polishC) the stop, said twice
      if (changed || rest) {
        p.credit -= (double)out.add(c.id, g, s);
        g.restAt = changed ? now + 0.1 : -1;
      }
    }
    g.skips = 0;
    served++;
  }
  for (size_t k = served; k < cands.size(); k++)
    if (auto it = p.ghosts.find(cands[k].id); it != p.ghosts.end()) it->second.skips = (u16)std::min(60000, it->second.skips + 1);
  out.flush(true);
  p.credit -= (double)out.bytes - (double)out.recBytes;   // (headers and acks; the records were charged one by one)
  p.inScope = live;
  p.pending = (int)(cands.size() - served);
}

void scopeTick(double now) {
  State& st = S();
  static double last = 0;
  double dt = last > 0 ? now - last : 0;
  last = now;
  double t0 = nowSeconds();
  Tick T;
  buildTick(T, dt);
  for (auto& p : st.peers)
    if (p.state == 2) peerPass(p, T, now);
  st.scopeMs = st.scopeMs * 0.9 + (nowSeconds() - t0) * 1000.0 * 0.1;
}

// ---- the scene a joining client gets: everything but the ghosts (they come by scope) ------------------------------------
json sceneForJoin() {
  Scene& s = sc();
  std::unordered_set<u32> ghost;
  for (auto& [id, e] : s.entities()) {
    bool g = false;
    for (Entity* x = e.get(); x && !g; x = s.get(x->parent)) g = x->get<NetObject>() != nullptr;
    if (g) ghost.insert(id);
  }
  json j = s.save();
  if (j.contains("entities") && j["entities"].is_array()) {
    json keep = json::array();
    for (auto& je : j["entities"])
      if (!ghost.count(je.value("id", 0u))) keep.push_back(je);
    j["entities"] = std::move(keep);
  }
  return j;
}

json scopeStatus(const Peer& p) {
  int live = 0, toSpawn = 0;
  for (auto& [id, g] : p.ghosts) (g.state == 1 ? live : toSpawn)++;
  return {{"ghosts", live}, {"toSpawn", toSpawn}, {"waiting", p.pending}, {"creditKB", p.credit / 1024.0}, {"records", p.recsOut}};
}

// ---- client: a snapshot packet --------------------------------------------------------------------------------------------
void onSnapshot(Reader& r) {
  State& st = S();
  if (st.cstate != 3) return;
  u32 seq = (u32)r.var();
  double ts = r.f64(), sceneT = r.f64();
  float tscale = r.f32();
  double echoT = r.f64();
  double hold = r.u16_() / 1000.0;
  u8 flags = r.u8_();
  if (!r.ok || !seq) return;
  // which packets came (for our acks)
  if (seq > st.lastSnap) {
    u32 d = seq - st.lastSnap;
    st.snapBits = d >= 32 ? 0 : st.snapBits << d;
    if (st.lastSnap && d <= 32) st.snapBits |= 1u << (d - 1);
    st.lastSnap = seq;
  } else if (seq < st.lastSnap && st.lastSnap - seq <= 32) {
    u32 bit = 1u << (st.lastSnap - seq - 1);
    if (st.snapBits & bit) return;   // (a duplicate)
    st.snapBits |= bit;
  } else return;
  bool newest = seq == st.lastSnap;
  double now = nowSeconds();
  if (newest) {
    st.serverClock.heard(ts, now);
    Scene& scn = sc();   // the scene clock follows the server's (orbits, days)
    scn.timeScale = tscale;
    double target = sceneT + std::max(0.0, now + st.serverClock.off - ts) * tscale, d = target - scn.time;
    scn.time = std::fabs(d) > 2 ? target : scn.time + d * 0.1;
    if (echoT > 0) {
      double rtt = (now - echoT - hold) * 1000.0;
      if (rtt >= 0 && rtt < 10000) st.rtt = st.rtt <= 0 ? (float)rtt : st.rtt * 0.9f + (float)rtt * 0.1f;
    }
  }
  if (flags & 1) readPredAcks(r);
  u64 n = r.var();
  Scene& scn = sc();
  u32 id = 0;
  for (u64 i = 0; i < n && r.ok; i++) {
    id = (u32)((i64)id + r.svar());
    u8 fl = r.u8_();
    QState s;
    bool ok = true;
    auto rit = st.reps.find(id);
    if (fl & 8) s = readState(r, id);
    else {
      u32 base = seq - r.u8_();
      const QState* b = nullptr;
      if (rit != st.reps.end())
        for (auto& rc : rit->second.recv)
          if (rc.seq == base && rc.s.id == id) b = &rc.s;
      if (b) s = *b;
      else ok = false;
      if (fl & 4) s.parent = (u32)r.var();
      if (fl & 1)
        for (int k = 0; k < 3; k++) s.p[k] += r.svar();
      if (fl & 2)
        for (int k = 0; k < 4; k++) s.q[k] = (i16)(s.q[k] + r.svar());
    }
    if (!r.ok) return;
    if (!ok || rit == st.reps.end()) {
      st.decodeFails += !ok;
      continue;
    }
    Entity* e = scn.get(id);
    if (!e || ownsHere(*e)) continue;
    Rep& rep = rit->second;
    s.id = id;
    rep.recv[rep.recvAt++ % RECV_RING] = {seq, s};
    if (seq <= rep.lastSeq) continue;   // (late: a baseline only)
    rep.lastSeq = seq;
    if (rep.interpParent != s.parent) {
      rep.interp.reset();
      rep.interpParent = s.parent;
    }
    if (e->parent != s.parent && (!s.parent || scn.get(s.parent))) scn.setParent(id, s.parent, false);
    rep.interp.push(ts, now, st.serverClock.off, qPos(s), qRot(s));
  }
}

// ---- stress test: many moving replicated entities (server) ---------------------------------------------------------------
struct Stress {
  struct One { u32 id; dvec3 anchor; double r, w, ph; };
  std::vector<One> ents;
  u32 frame = 0;
  dvec3 up{0, 1, 0};
};
static Stress g_stress;

void stressFrame() {
  if (g_stress.ents.empty()) return;
  Scene& s = sc();
  double t = nowSeconds();
  dvec3 up = g_stress.up, t1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), t2 = glm::cross(up, t1);
  for (auto& o : g_stress.ents)
    if (Entity* e = s.get(o.id)) {
      double a = o.ph + t * o.w;
      e->pos = o.anchor + (t1 * std::cos(a) + t2 * std::sin(a)) * o.r;
      e->rot = glm::angleAxis(-a, up);
    }
}

void registerScopeCommands() {
  registerCommand("net.stress", "net.stress <n> [radius m] [speed m/s] [moving %]: n replicated entities moving in circles round the "
                  "host's player (server; 0 removes them)", [](auto& a) {
    if (!isServer()) return json{{"error", "host first (net.host)"}};
    Scene& s = sc();
    for (auto& o : g_stress.ents) s.destroy(o.id);
    g_stress.ents.clear();
    int n = a.size() > 1 ? std::stoi(a[1]) : 2000;
    double R = a.size() > 2 ? std::stod(a[2]) : 800, speed = a.size() > 3 ? std::stod(a[3]) : 3, moving = a.size() > 4 ? std::stod(a[4]) / 100.0 : 1.0;
    Engine& en = engine();
    Entity* pe = en.players.empty() ? nullptr : s.get(en.players[0].entity);
    u32 frame = pe ? pe->parent : s.activeFrame;
    dvec3 c = pe ? pe->pos : dvec3(0);
    Entity* fe = s.get(frame);
    Terrain* t = fe ? fe->get<Terrain>() : nullptr;
    g_stress.up = t && t->rt ? t->rt->upAt(c) : dvec3(0, 1, 0);
    dvec3 up = g_stress.up, t1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), t2 = glm::cross(up, t1);
    Rng rng(1234);
    for (int i = 0; i < n; i++) {
      double ang = rng.range(0, TAU), rad = std::sqrt(rng.uniform()) * R;
      Entity* e = s.create(strf("netstress %d", i), frame);
      dvec3 anchor = c + (t1 * std::cos(ang) + t2 * std::sin(ang)) * rad + up * 2.0;
      e->pos = anchor;
      s.add<NetObject>(e);
      bool mv = rng.uniform() < moving;
      g_stress.ents.push_back({e->id, anchor, mv ? rng.range(2, 6) : 0.0, mv ? speed / 4.0 * rng.range(0.5, 1.5) : 0.0, rng.range(0, TAU)});
    }
    return json{{"entities", n}, {"radius", R}, {"frame", frame}};
  });
}

}  // namespace kosmos::net
