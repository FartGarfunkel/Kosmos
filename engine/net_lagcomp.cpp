// net_lagcomp.cpp: lag compensation (server). Main thread only.
//  Every frame (at most 120 times a second) the server records where each replicated entity with something to hit
//  is (characters: capsules; rigid bodies: their shapes; vehicles: chassis boxes), only when it moved, about 1.2 s
//  deep. A client's commands carry the server time of what it was looking at (its interpolation shows others in the
//  past: NetCmd::viewT), so a shot it fires is traced against where everything was at that moment
//  (net::rewindRaycast), and against the static world as it is now. The approach is Valve's ("Latency Compensating
//  Methods in Client/Server In-game Protocol Design", 2001) and O3DE Multiplayer's rewind; the code is Kosmos's own.
//  Poses are kept in the active physics frame (the frame rays are cast in), through every parent between: a player
//  standing on a moving ship or platform is rewound to where the ship had carried it, not only where it stood on it.
//  Entities outside the active frame (another planet) are not tracked; a frame change empties a track.
#include <algorithm>

#include "net_internal.h"
#include "physics_components.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }

struct HitShape {
  u8 kind = 0;            // 0 capsule (along local y), 1 box, 2 sphere
  vec3 half{0};           // box half extents
  float radius = 0, halfHeight = 0;   // capsule: radius and half the straight part; sphere: radius
};
struct Sample {
  double t;
  u32 parent;
  dvec3 pos;
  dquat rot;
};
struct Track {
  HitShape shape;
  std::deque<Sample> s;
};
static std::unordered_map<u32, Track> g_tracks;
static double g_lastRecord = 0, g_lastSweep = 0;

static bool shapeOf(Entity& e, HitShape& sh) {
  if (Character* c = engine().character(e.id, false)) {
    if (!c->enabled()) return false;   // (driving: the vehicle is what gets hit)
    sh.kind = 0;
    sh.radius = c->radius;
    sh.halfHeight = std::max(0.f, c->height * 0.5f - c->radius);
    return true;
  }
  if (auto* rb = e.get<RigidBody>(); rb && !rb->isSensor) {
    if (rb->shape == PropShape::Box) sh.kind = 1, sh.half = rb->size;
    else if (rb->shape == PropShape::Sphere) sh.kind = 2, sh.radius = rb->size.x;
    else sh.kind = 0, sh.radius = rb->size.x, sh.halfHeight = rb->size.y;
    return true;
  }
  if (auto* v = e.get<Vehicle>()) {
    sh.kind = 1;
    sh.half = v->d.halfSize;
    return true;
  }
  return false;
}

void historyClear() {
  g_tracks.clear();
  g_lastRecord = g_lastSweep = 0;
}

static bool under(u32 id, u32 ancestor);
void historyRecord(double now) {
  if (now - g_lastRecord < 1.0 / 120.0) return;
  g_lastRecord = now;
  Scene& s = sc();
  u32 frame = s.activeFrame;
  WorldXf fx = frame ? s.world(frame) : WorldXf{};
  dquat ifr = glm::inverse(fx.rot);
  for (auto& [id, e] : s.entities()) {
    if (!e->get<NetObject>()) continue;
    if (frame && e->parent != frame && !under(e->parent, frame)) continue;   // (not in the frame rays are cast in)
    HitShape sh;
    if (!shapeOf(*e, sh)) continue;
    Track& tr = g_tracks[id];
    tr.shape = sh;
    Sample cur{now, frame, e->pos, e->rot};
    if (e->parent != frame) {   // riding something (a ship, a platform): where its parents carry it, in the frame
      WorldXf w = s.world(e.get());
      cur.pos = fx.toLocal(w.pos);
      cur.rot = glm::normalize(ifr * w.rot);
    }
    auto same = [&](const Sample& a) { return a.parent == cur.parent && a.pos == cur.pos && a.rot == cur.rot; };
    size_t n = tr.s.size();
    if (n >= 2 && same(tr.s[n - 1]) && same(tr.s[n - 2])) tr.s[n - 1].t = now;   // still: the last sample stretches
    else tr.s.push_back(cur);
    while (tr.s.size() > 2 && tr.s[1].t < now - 1.2) tr.s.pop_front();
  }
  if (now - g_lastSweep > 1.0) {   // entities gone
    g_lastSweep = now;
    std::erase_if(g_tracks, [](auto& kv) { return !sc().get(kv.first); });
  }
}

static bool poseAt(const Track& tr, double t, u32& parent, dvec3& pos, dquat& rot) {
  if (tr.s.empty()) return false;
  auto it = std::upper_bound(tr.s.begin(), tr.s.end(), t, [](double v, const Sample& s) { return v < s.t; });
  if (it == tr.s.begin()) {   // older than the history: the oldest we have
    parent = it->parent, pos = it->pos, rot = it->rot;
    return true;
  }
  const Sample& a = *std::prev(it);
  if (it == tr.s.end() || it->parent != a.parent) {
    parent = a.parent, pos = a.pos, rot = a.rot;
    return true;
  }
  const Sample& b = *it;
  double k = b.t > a.t ? std::clamp((t - a.t) / (b.t - a.t), 0.0, 1.0) : 1.0;
  parent = a.parent;
  pos = glm::mix(a.pos, b.pos, k);
  rot = glm::slerp(a.rot, b.rot, k);
  return true;
}

bool rewoundPose(u32 entity, double serverT, dvec3& pos, dquat& rot) {
  auto it = g_tracks.find(entity);
  u32 parent;
  return it != g_tracks.end() && poseAt(it->second, serverT, parent, pos, rot);
}

// ---- ray tests (ray: o + d t, |d| = 1) ----------------------------------------------------------------------------------
static bool raySphere(dvec3 o, dvec3 d, dvec3 c, double r, double& t) {
  dvec3 oc = o - c;
  double b = glm::dot(oc, d), cc = glm::dot(oc, oc) - r * r, h = b * b - cc;
  if (h < 0) return false;
  h = std::sqrt(h);
  t = -b - h;
  if (t < 0) t = -b + h;
  return t >= 0;
}
static bool rayCapsule(dvec3 o, dvec3 d, dvec3 pa, dvec3 pb, double r, double& t) {   // (after Inigo Quilez's capIntersect)
  dvec3 ba = pb - pa, oa = o - pa;
  double baba = glm::dot(ba, ba), bard = glm::dot(ba, d), baoa = glm::dot(ba, oa), rdoa = glm::dot(d, oa), oaoa = glm::dot(oa, oa);
  double a = baba - bard * bard, b = baba * rdoa - baoa * bard, c = baba * oaoa - baoa * baoa - r * r * baba;
  if (a > 1e-12) {
    double h = b * b - a * c;
    if (h >= 0) {
      double tt = (-b - std::sqrt(h)) / a, y = baoa + tt * bard;
      if (y > 0 && y < baba && tt >= 0) {
        t = tt;
        return true;
      }
    }
  }
  double t1, t2;   // the caps
  bool h1 = raySphere(o, d, pa, r, t1), h2 = raySphere(o, d, pb, r, t2);
  if (!h1 && !h2) return false;
  t = h1 && h2 ? std::min(t1, t2) : h1 ? t1 : t2;
  return true;
}
static bool rayBox(dvec3 o, dvec3 d, dvec3 c, dquat q, vec3 half, double& t, dvec3& nLocal) {
  dquat iq = glm::inverse(q);
  dvec3 lo = iq * (o - c), ld = iq * d;
  double tmin = -1e300, tmax = 1e300;
  int axis = 0;
  for (int i = 0; i < 3; i++) {
    double h = half[i];
    if (std::abs(ld[i]) < 1e-12) {
      if (lo[i] < -h || lo[i] > h) return false;
      continue;
    }
    double t1 = (-h - lo[i]) / ld[i], t2 = (h - lo[i]) / ld[i];
    if (t1 > t2) std::swap(t1, t2);
    if (t1 > tmin) tmin = t1, axis = i;
    tmax = std::min(tmax, t2);
    if (tmin > tmax) return false;
  }
  if (tmax < 0) return false;
  t = tmin >= 0 ? tmin : tmax;
  nLocal = dvec3(0);
  nLocal[axis] = ld[axis] > 0 ? -1 : 1;
  return true;
}

static bool under(u32 id, u32 ancestor) {
  for (Entity* e = sc().get(id); e; e = e->parent ? sc().get(e->parent) : nullptr)
    if (e->id == ancestor) return true;
  return false;
}

bool rewindRaycastAt(double T, dvec3 origin, dvec3 dir, double maxDist, NetRewindHit& hit, u32 ignore) {
  if (glm::length(dir) < 1e-12) return false;
  dir = glm::normalize(dir);
  hit = NetRewindHit{};
  hit.at = T;
  double best = maxDist;
  bool any = false;
  RayHit wh;   // the static world, as it is
  QueryFilter f;
  f.layers = layerBit(PhysLayer::Static);
  if (physics().ready() && physics().raycast(origin, vec3(dir), maxDist, wh, f)) {
    best = wh.dist;
    hit.entity = 0, hit.pos = wh.pos, hit.normal = wh.normal, hit.dist = wh.dist;
    any = true;
  }
  u32 frame = sc().activeFrame;
  for (auto& [id, tr] : g_tracks) {
    if (ignore && under(id, ignore)) continue;
    u32 parent;
    dvec3 p;
    dquat q;
    if (!poseAt(tr, T, parent, p, q) || parent != frame) continue;
    double t = 0;
    dvec3 n(0);
    bool h = false;
    const HitShape& s = tr.shape;
    if (s.kind == 0) {
      dvec3 ax = q * dvec3(0, 1, 0) * (double)s.halfHeight;
      h = rayCapsule(origin, dir, p - ax, p + ax, s.radius, t);
      if (h) {
        dvec3 at = origin + dir * t, seg = glm::normalize(ax == dvec3(0) ? dvec3(0, 1, 0) : ax);
        double k = std::clamp(glm::dot(at - p, seg), -(double)s.halfHeight, (double)s.halfHeight);
        n = glm::normalize(at - (p + seg * k));
      }
    } else if (s.kind == 1) {
      dvec3 nl;
      h = rayBox(origin, dir, p, q, s.half, t, nl);
      if (h) n = q * nl;
    } else {
      h = raySphere(origin, dir, p, s.radius, t);
      if (h) n = glm::normalize(origin + dir * t - p);
    }
    if (h && t < best) {
      best = t;
      hit.entity = id, hit.pos = origin + dir * t, hit.normal = vec3(n), hit.dist = t;
      any = true;
    }
  }
  return any;
}

double viewTime(int peer) {
  double now = nowSeconds();
  if (peer <= 0) return now;
  Peer* p = peerById(peer);
  if (!p) return now;
  if (p->viewT > 0 && now - p->viewT < 1.5) return p->viewT;
  return now - (p->rtt * 0.5e-3 + 0.1);   // (no commands from it: half its round trip and a typical interpolation delay)
}

bool rewindRaycast(int peer, dvec3 origin, dvec3 dir, double maxDist, NetRewindHit& hit, u32 ignore) {
  return rewindRaycastAt(viewTime(peer), origin, dir, maxDist, hit, ignore);
}

// ---- the test: a client shoots at what it sees, the server answers what the ray hit rewound and not rewound -------------
static json g_lagResult;
static json hitJson(bool h, const NetRewindHit& x) {
  return {{"hit", h && x.entity != 0}, {"entity", x.entity}, {"world", h && x.entity == 0}, {"dist", x.dist}};
}

void registerLagCommands() {
  rpcRegister("net.lagtest", [](const NetCall& c) {   // server
    auto v3 = [](const json& a) { return dvec3(a[0].get<double>(), a[1].get<double>(), a[2].get<double>()); };
    if (!c.args.contains("o") || !c.args.contains("d")) return;
    dvec3 o = v3(c.args["o"]), d = v3(c.args["d"]);
    u32 target = c.args.value("target", 0u), shooter = c.args.value("shooter", 0u);
    double now = nowSeconds(), vt = viewTime(c.from);
    Peer* p = peerById(c.from);
    bool fromCommands = p && p->viewT > 0 && now - p->viewT < 1.5;   // (its commands say what it saw; else its own word, clamped)
    if (!fromCommands && c.args.contains("viewT")) vt = std::clamp(c.args["viewT"].get<double>(), now - 1.0, now);
    NetRewindHit rw, pr;
    bool hr = rewindRaycastAt(vt, o, d, 1000, rw, shooter), hp = rewindRaycastAt(now, o, d, 1000, pr, shooter);
    json r = {{"rewound", hitJson(hr, rw)}, {"present", hitJson(hp, pr)}, {"rewindMs", (now - vt) * 1000.0}, {"target", target}};
    dvec3 a, b;
    dquat qa, qb;
    if (target && rewoundPose(target, vt, a, qa) && rewoundPose(target, now, b, qb)) r["targetMovedM"] = glm::distance(a, b);
    r["hitTarget"] = hr && rw.entity == target;
    r["hitTargetWithoutRewind"] = hp && pr.entity == target;
    KLOG("net: lag test from peer %d: rewound %.0f ms -> %s; without rewind -> %s", c.from, (now - vt) * 1000.0,
         hr && rw.entity == target ? "HIT" : "miss", hp && pr.entity == target ? "HIT" : "miss");
    rpc(c.from, "net.lagtest.result", r);
  }, {RpcFrom::AnyPeer, true, false, 30});
  rpcRegister("net.lagtest.result", [](const NetCall& c) {
    g_lagResult = c.args;
    g_lagResult["at"] = nowSeconds();
    KLOG("net: lag test result: %s", c.args.dump().c_str());
  }, {RpcFrom::Server, true, false, 30});
  registerCommand("net.lagtest", "net.lagtest [entity|result]: (client) fire a ray at another player (or the entity) where we see it; the server "
                  "traces it rewound to what we saw and at the present, and answers", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "result") return g_lagResult.is_null() ? json{{"error", "no result yet"}} : g_lagResult;
    State& st = S();
    if (st.role != NetRole::Client || st.cstate != 3) return json{{"error", "join a game first"}};
    Engine& en = engine();
    Entity* me = en.players.empty() ? nullptr : sc().get(en.players[0].entity);
    if (!me) return json{{"error", "no player"}};
    Entity* tgt = nullptr;
    if (a.size() > 1) tgt = sc().get((u32)std::stoul(a[1]));
    double bd = 1e300;
    if (!tgt)
      for (auto& [id, e] : sc().entities())
        if (id != me->id && isPlayerEntity(*e) && e->parent == me->parent && !ownsHere(*e))
          if (double d = glm::distance(e->pos, me->pos); d < bd) bd = d, tgt = e.get();
    if (!tgt) return json{{"error", "nobody to aim at"}};
    Character* ch = en.character(me->id, false);
    dvec3 up = ch ? dvec3(ch->up()) : dvec3(0, 1, 0);
    dvec3 o = me->pos + up * 0.6, d = glm::normalize(tgt->pos - o);
    double viewT = serverTime() - meanDelay();
    g_lagResult = nullptr;
    rpc(0, "net.lagtest", {{"o", {o.x, o.y, o.z}}, {"d", {d.x, d.y, d.z}}, {"target", tgt->id}, {"shooter", me->id}, {"viewT", viewT}});
    return json{{"fired", tgt->id}, {"distance", glm::distance(o, tgt->pos)}, {"interpDelayMs", meanDelay() * 1000.0}, {"rttMs", st.rtt},
                {"then", "net.lagtest result"}};
  });
  registerCommand("net.rewind", "net.rewind <peer | -msAgo | @serverTime> <ox oy oz> <dx dy dz> [maxDist]: (server) a ray (active frame) rewound to "
                  "what that client saw, to that many ms ago, or to a server time", [](auto& a) -> json {
    if (a.size() < 8) return json{{"error", "net.rewind <peer | -msAgo> ox oy oz dx dy dz [maxDist]"}};
    dvec3 o(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])), d(std::stod(a[5]), std::stod(a[6]), std::stod(a[7]));
    NetRewindHit h;
    double maxD = a.size() > 8 ? std::stod(a[8]) : 1000;
    bool hit = a[1][0] == '@'   ? rewindRaycastAt(std::stod(a[1].substr(1)), o, d, maxD, h)   // (a server time: net.pose's "t")
               : a[1][0] == '-' ? rewindRaycastAt(nowSeconds() + std::stod(a[1]) * 0.001, o, d, maxD, h)
                                : rewindRaycast(std::stoi(a[1]), o, d, maxD, h);
    json r = {{"hit", hit}, {"entity", h.entity}, {"dist", h.dist}, {"rewindMs", (nowSeconds() - h.at) * 1000.0}, {"tracked", g_tracks.size()}};
    if (hit) r["pos"] = {h.pos.x, h.pos.y, h.pos.z};
    return r;
  });
  registerCommand("net.pose", "net.pose <entity> [msAgo]: (server) where lag compensation has it (active frame), now or that long ago", [](auto& a) -> json {
    if (a.size() < 2) return json{{"error", "net.pose <entity> [msAgo]"}};
    dvec3 p;
    dquat q;
    double t = nowSeconds() - (a.size() > 2 ? std::stod(a[2]) * 0.001 : 0.0);
    if (!rewoundPose((u32)std::stoul(a[1]), t, p, q)) return json{{"error", "not tracked"}};
    return json{{"pos", {p.x, p.y, p.z}}, {"t", t}};
  });
}

}  // namespace kosmos::net
