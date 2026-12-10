// vehicle_nodebeam.cpp: the high-fidelity damage level (VehicleDamage mode NodeBeam): the body as a soft-body lattice
// of nodes and beams (softbody.h; BeamNG's idea of a node-beam truss, no code from it) round the vehicle's rigid core.
//  - Nodes fill the body's bounds (beamRes across the width); every node is joined to its 26 neighbours. Beams are stiff
//    until their strain passes beamYield, then their rest length follows (bent for good); past beamBreak they break.
//  - The core (the Vehicle's chassis: wheels, engine, gearbox stay Jolt's VehicleConstraint) keeps the middle of the car:
//    nodes there are two-way springs to it (the shell pulls the core back in a crash), its collision is cut to the cabin,
//    so the front and rear are crumple zones made of beams. The shell never collides with its own core.
//  - The visual mesh follows the lattice (trilinear free-form deformation of each vertex by its cell's 8 nodes), with the
//    core's lag taken out; normals are recomputed. Part damage comes from how far the nodes round a part moved, and a
//    panel whose beams broke comes off.
//  - Saved: the beams' rest lengths (quantised against the original) and which are broken.
#include "vehicle_internal.h"

namespace kosmos {

namespace {

constexpr int DIRS[13][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, -1, 0}, {1, 0, 1}, {1, 0, -1},
                             {0, 1, 1}, {0, 1, -1}, {1, 1, 1}, {1, 1, -1}, {1, -1, 1}, {1, -1, -1}};

struct NbExtra {   // per vehicle, beside the runtime (kept here: nobody else needs it)
  std::vector<int> attached;      // node indices sprung to the core
  double nextStats = 0, nextSave = 0;
  std::string beamBlob;           // the saved state, remade at most once a second
  std::vector<float> partDeform;  // per part slot index: mean node movement round it (m)
  int brokenSeen = 0;
};
std::unordered_map<const VehicleDamageRt*, NbExtra>& extras() {
  static std::unordered_map<const VehicleDamageRt*, NbExtra> m;
  return m;
}

int nodeIndex(ivec3 n, ivec3 c) { return c.x + c.y * n.x + c.z * n.x * n.y; }

bool makeShell(Scene& sc, Entity& e, VehicleDamage& d, VehicleDamageRt& r) {
  Vehicle* v = vehicleOf(e);
  if (!v || !v->alive() || r.rest.empty()) return false;
  // the lattice over the body's bounds
  vec3 mn(1e30f), mx(-1e30f);
  for (auto& p : r.rest) mn = glm::min(mn, p), mx = glm::max(mx, p);
  mn -= vec3(0.02f), mx += vec3(0.02f);
  vec3 ext = mx - mn;
  int nx = std::clamp(d.beamRes, 2, 10);
  ivec3 n(nx, std::clamp((int)std::round(nx * ext.y / ext.x), 2, 12), std::clamp((int)std::round(nx * ext.z / ext.x), 2, 24));
  r.lat = n, r.latMin = mn, r.latMax = mx;
  r.nodeRest.clear();
  for (int z = 0; z < n.z; z++)
    for (int y = 0; y < n.y; y++)
      for (int x = 0; x < n.x; x++) r.nodeRest.push_back(mn + ext * vec3(x / float(n.x - 1), y / float(n.y - 1), z / float(n.z - 1)));
  SoftBodyDesc sd;
  sd.verts = r.nodeRest;
  sd.mass = std::max(10.0f, d.shellMass);
  for (int z = 0; z < n.z; z++)
    for (int y = 0; y < n.y; y++)
      for (int x = 0; x < n.x; x++)
        for (auto& dd : DIRS) {
          ivec3 o(x + dd[0], y + dd[1], z + dd[2]);
          if (o.x < 0 || o.y < 0 || o.z < 0 || o.x >= n.x || o.y >= n.y || o.z >= n.z) continue;
          sd.edges.push_back((u32)nodeIndex(n, ivec3(x, y, z)));
          sd.edges.push_back((u32)nodeIndex(n, o));
        }
  // the outside as faces (queries see it; vertices are what collide)
  auto quad = [&](ivec3 a, ivec3 b, ivec3 c, ivec3 dd) {
    u32 ia = nodeIndex(n, a), ib = nodeIndex(n, b), ic = nodeIndex(n, c), id = nodeIndex(n, dd);
    sd.tris.insert(sd.tris.end(), {ia, ib, ic, ia, ic, id});
  };
  for (int i = 0; i + 1 < n.y; i++)
    for (int j = 0; j + 1 < n.z; j++) {
      quad({0, i, j}, {0, i, j + 1}, {0, i + 1, j + 1}, {0, i + 1, j});
      quad({n.x - 1, i, j}, {n.x - 1, i + 1, j}, {n.x - 1, i + 1, j + 1}, {n.x - 1, i, j + 1});
    }
  sd.faceConstraints = false;
  sd.compliance = 0;
  sd.iterations = 8;
  sd.linearDamping = 0.05f;
  sd.friction = 0.6f;
  sd.vertexRadius = 0.04f;
  sd.yieldStrain = std::max(0.001f, d.beamYield);
  sd.breakStrain = std::max(d.beamYield * 1.5f, d.beamBreak);
  sd.plasticRate = 0.6f;
  sd.maxPlastic = 0.55f;
  sd.sleep = false;
  sd.layer = PhysLayer::Debris;   // (wheel casts skip it; it still hits the world and other vehicles)
  sd.user = e.id;
  dvec3 bp;
  dquat bq;
  vehiclePose(e, bp, bq);
  sd.pos = bp, sd.rot = bq;
  r.shell = softBodyAdd(sd);
  if (r.shell == NO_BODY) return false;
  r.shellGen = physics().generation();
  r.shellCore = v->body;
  softBodyIgnore(r.shell, v->body);
  // the core: the cabin's stretch of the car (front and rear are crumple zones of beams)
  NbExtra& X = extras()[&r];
  X = NbExtra{};
  vec3 hs = v->d.halfSize;
  float cz0 = -0.42f * hs.z, cz1 = 0.55f * hs.z;
  for (size_t i = 0; i < r.nodeRest.size(); i++) {
    vec3 p = r.nodeRest[i];
    if (p.z >= cz0 && p.z <= cz1) softBodyAttach(r.shell, (int)i, v->body, p, std::clamp(d.coupling, 0.05f, 1.0f)), X.attached.push_back((int)i);
  }
  std::vector<std::pair<vec3, vec3>> boxes = {{vec3(0, 0, (cz0 + cz1) * 0.5f), vec3(hs.x, hs.y, (cz1 - cz0) * 0.5f)}};
  if (r.cabin) boxes.push_back({r.cabinCenter, r.cabinHalf * vec3(0.98f, 1, 0.98f)});
  vehicleSetChassisBoxes(v->body, boxes);
  r.boxesOn = v->body;
  if (!r.savedRest.empty()) {   // the saved deformation (rest lengths relative to the originals)
    std::vector<u32> pairs;
    std::vector<float> orig;
    softBodyEdges(r.shell, pairs, nullptr, &orig, nullptr);
    std::vector<float> rest(orig.size());
    for (size_t i = 0; i < orig.size(); i++) rest[i] = orig[i] * (1 + (i < r.savedRest.size() ? r.savedRest[i] : 0));
    softBodySetRest(r.shell, rest, r.savedState);
  }
  // the visual mesh's free-form deformation: each vertex in its lattice cell
  r.ffd.resize(r.rest.size());
  for (size_t i = 0; i < r.rest.size(); i++) {
    vec3 t = (r.rest[i] - mn) / ext * vec3(n - 1);
    ivec3 c = glm::clamp(ivec3(glm::floor(t)), ivec3(0), n - 2);
    vec3 f = glm::clamp(t - vec3(c), 0.0f, 1.0f);
    for (int k = 0; k < 8; k++) {
      ivec3 o((k & 1), (k >> 1) & 1, (k >> 2) & 1);
      float w = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y) * (o.z ? f.z : 1 - f.z);
      r.ffd[i][k] = {nodeIndex(n, c + o), w};
    }
  }
  r.shellMs = softBodyBench(r.shell, 60);
  KLOG("vehicle %s: node-beam shell %d nodes, %zu beams, %zu sprung to the core (%.3f ms per step on one thread)", e.name.c_str(), (int)r.nodeRest.size(),
       sd.edges.size() / 2, X.attached.size(), r.shellMs);
  (void)sc;
  return true;
}

// node movement (vehicle space) with the core's lag taken out: what the body looks bent by
void nodeOffsets(Entity& e, VehicleDamageRt& r, std::vector<vec3>& off, bool drawn) {
  std::vector<vec3> cur;
  off.clear();
  dvec3 bp;
  dquat bq;
  if (drawn) bp = e.pos, bq = e.rot;
  else vehiclePose(e, bp, bq);
  if (!softBodyLocal(r.shell, bp, bq, cur, drawn) || cur.size() != r.nodeRest.size()) return;
  vec3 lag(0);
  NbExtra& X = extras()[&r];
  for (int i : X.attached) lag += cur[i] - r.nodeRest[i];
  if (!X.attached.empty()) lag /= (float)X.attached.size();
  off.resize(cur.size());
  for (size_t i = 0; i < cur.size(); i++) {
    vec3 o = cur[i] - r.nodeRest[i] - lag;
    off[i] = glm::length(o) < 0.004f ? vec3(0) : o;
  }
}

}  // namespace

void nodeBeamRemove(VehicleDamageRt& r) {
  if (r.shell != NO_BODY && r.shellGen == physics().generation()) {
    physics().remove(r.shell);
    if (r.shellCore != NO_BODY && physics().exists(r.shellCore)) vehicleResetChassis(r.shellCore);
  }
  bool had = r.shell != NO_BODY;
  r.shell = NO_BODY;
  r.shellCore = NO_BODY;
  r.boxesOn = NO_BODY;
  extras().erase(&r);
  if (had && !r.off.empty()) {   // back to the saved dents
    std::fill(r.off.begin(), r.off.end(), vec3(0));
    r.pendingBlob = r.blob;
    r.builtFrom.clear();
  }
}

void nodeBeamFrame(Scene& sc, Entity& e, VehicleDamage& d, double dt) {
  if (!d.rt) return;
  VehicleDamageRt& r = *d.rt;
  Vehicle* v = vehicleOf(e);
  bool live = sc.playing && v && v->alive() && d.enabled;
  if (r.shell != NO_BODY && (r.shellGen != physics().generation() || !physics().exists(r.shell) || !live || r.shellCore != v->body)) nodeBeamRemove(r);
  if (!live) return;
  if (r.shell == NO_BODY && !makeShell(sc, e, d, r)) return;
  NbExtra& X = extras()[&r];
  // the look: the mesh follows the lattice
  std::vector<vec3> off;
  nodeOffsets(e, r, off, true);
  if (off.empty()) return;
  for (size_t i = 0; i < r.off.size() && i < r.ffd.size(); i++) {
    vec3 o(0);
    for (auto& [ni, w] : r.ffd[i]) o += off[ni] * w;
    r.off[i] = o;
  }
  bodyApplyOffsets(r);
  // stats, part damage and panels torn off (the deciding machine), saved state: a few times a second
  double now = engine().time;
  if (now < X.nextStats) return;
  X.nextStats = now + 0.25;
  float mx = 0;
  for (auto& o : off) mx = std::max(mx, glm::length(o));
  d.maxDent = mx;
  r.heatDirty = true;
  SoftBodyInfo info;
  softBodyInfo(r.shell, info);
  if (!authority()) return;
  std::vector<u32> pairs;
  std::vector<u8> state;
  softBodyEdges(r.shell, pairs, nullptr, nullptr, &state);
  for (VehiclePart* p : vehicleParts(e)) {
    if (!p->entity || p->item.empty() || !p->attached) continue;
    vec3 c = vec3(p->entity->pos);
    quat iq = glm::inverse(quat(p->entity->rot));
    vec3 h = p->size + vec3(0.18f);
    double sum = 0;
    int cnt = 0;
    for (size_t i = 0; i < off.size(); i++) {
      vec3 l = iq * (r.nodeRest[i] - c);
      if (glm::any(glm::greaterThan(glm::abs(l), h))) continue;
      sum += glm::length(off[i]), cnt++;
    }
    if (!cnt) {   // a small part between nodes: the nearest node
      float bd = 1e9f;
      int bi = -1;
      for (size_t i = 0; i < r.nodeRest.size(); i++)
        if (float dd = glm::distance(r.nodeRest[i], c); dd < bd) bd = dd, bi = (int)i;
      if (bi >= 0) sum = glm::length(off[bi]), cnt = 1;
    }
    float deform = (float)(sum / std::max(1, cnt));
    float worst = p->kind == PartKind::Body ? 100.0f : std::clamp(100.0f - deform / (isPanelKind(p->kind) ? 0.15f : 0.25f) * 100.0f, 0.0f, 100.0f);
    if (p->kind != PartKind::Body && worst < p->condition - 0.5f) {
      bool broke = p->condition > 0 && worst <= 0;
      p->condition = worst;
      kit::send(sc, "vehiclePartDamaged", e.id, 0, json{{"slot", p->slot}, {"condition", p->condition}});
      if (broke) kit::send(sc, "vehiclePartBroken", e.id, 0, json{{"slot", p->slot}, {"kind", partKindName(p->kind)}});
    }
    // a panel whose beams broke comes off
    if (isPanelKind(p->kind) && p->kind != PartKind::Light && p->kind != PartKind::Window && info.broken > X.brokenSeen) {
      int total = 0, broken = 0;
      for (size_t k = 0; k + 1 < pairs.size(); k += 2) {
        vec3 mid = (r.nodeRest[pairs[k]] + r.nodeRest[pairs[k + 1]]) * 0.5f;
        vec3 l = iq * (mid - c);
        if (glm::any(glm::greaterThan(glm::abs(l), p->size + vec3(0.25f)))) continue;
        total++, broken += state[k / 2] == 2;
      }
      if (total > 0 && broken * 3 >= total) vehicleDetach(sc, e, p->slot, true, vec3(0, 3, 0));
    }
  }
  X.brokenSeen = info.broken;
  if (VehiclePart* body = vehicleSlot(e, "body")) body->condition = std::clamp(100.0f - info.plastic * 400.0f - info.broken * 0.4f, 0.0f, 100.0f);
  (void)dt;
}

json nodeBeamInfo(Entity& e, VehicleDamage& d) {
  json j = {{"id", e.id}, {"name", e.name}, {"mode", d.mode == DamageMode::NodeBeam ? "NodeBeam" : "Mesh"}};
  if (!d.rt || d.rt->shell == NO_BODY) return j.update(json{{"shell", false}}), j;
  VehicleDamageRt& r = *d.rt;
  SoftBodyInfo i;
  softBodyInfo(r.shell, i);
  j.update(json{{"shell", true}, {"nodes", i.verts}, {"beams", i.edges}, {"lattice", {r.lat.x, r.lat.y, r.lat.z}}, {"yielded", i.yielded}, {"broken", i.broken},
                {"maxStrain", i.maxStrain}, {"meanPlastic", i.plastic}, {"maxNodeMoveM", d.maxDent}, {"sprung", extras()[&r].attached.size()},
                {"msPerStepOneThread", r.shellMs}, {"msPerSecondAt60Hz", r.shellMs * physics().stepRate}});
  return j;
}

void nodeBeamRepair(Entity& e, VehicleDamage& d, vec3 point, float radius, float amount) {
  if (!d.rt || d.rt->shell == NO_BODY) return;
  dvec3 bp;
  dquat bq;
  vehiclePose(e, bp, bq);
  softBodyRestore(d.rt->shell, amount, bp + bq * dvec3(point), radius);
}

void nodeBeamSave(const VehicleDamage& d, json& j) {
  if (!d.rt) return;
  VehicleDamageRt& r = *d.rt;
  if (r.shell == NO_BODY) {
    if (!r.savedRest.empty()) {   // what was loaded, not yet on a shell
      std::vector<u8> b;
      for (size_t i = 0; i < r.savedRest.size(); i++) {
        i16 q = (i16)std::clamp((int)std::lround(r.savedRest[i] * 10000), -32000, 32000);
        b.push_back(u8(q & 255)), b.push_back(u8((q >> 8) & 255)), b.push_back(i < r.savedState.size() ? r.savedState[i] : 0);
      }
      j["beams"] = packBlob(b);
    }
    return;
  }
  NbExtra& X = extras()[&r];
  double now = engine().time;
  if (now >= X.nextSave || X.beamBlob.empty()) {
    X.nextSave = now + 1.0;
    std::vector<u32> pairs;
    std::vector<float> rest, orig;
    std::vector<u8> state;
    softBodyEdges(r.shell, pairs, &rest, &orig, &state);
    std::vector<u8> b;
    bool any = false;
    for (size_t i = 0; i < rest.size(); i++) {
      float rel = orig[i] > 0 ? rest[i] / orig[i] - 1 : 0;
      i16 q = (i16)std::clamp((int)std::lround(rel * 10000), -32000, 32000);
      any |= q != 0 || state[i] != 0;
      b.push_back(u8(q & 255)), b.push_back(u8((q >> 8) & 255)), b.push_back(state[i]);
    }
    X.beamBlob = any ? packBlob(b) : std::string();
  }
  if (!X.beamBlob.empty()) j["beams"] = X.beamBlob;
}

void nodeBeamLoad(VehicleDamage& d, const json& j) {
  if (!d.rt) return;
  VehicleDamageRt& r = *d.rt;
  std::string s = j.value("beams", std::string());
  if (r.shell != NO_BODY) {
    NbExtra& X = extras()[&r];
    if (s == X.beamBlob) return;
    X.beamBlob = s;
  }
  r.savedRest.clear(), r.savedState.clear();
  if (s.empty()) {
    if (r.shell != NO_BODY) {
      std::vector<u32> pairs;
      std::vector<float> orig;
      softBodyEdges(r.shell, pairs, nullptr, &orig, nullptr);
      softBodySetRest(r.shell, orig, std::vector<u8>(orig.size(), 0));
    }
    return;
  }
  std::vector<u8> b = unpackBlob(s);
  for (size_t i = 0; i + 2 < b.size(); i += 3) {
    i16 q = (i16)(b[i] | (b[i + 1] << 8));
    r.savedRest.push_back(q / 10000.0f), r.savedState.push_back(b[i + 2]);
  }
  if (r.shell != NO_BODY) {   // (relative -> absolute against this shell's originals)
    std::vector<u32> pairs;
    std::vector<float> orig;
    softBodyEdges(r.shell, pairs, nullptr, &orig, nullptr);
    std::vector<float> rest(orig.size());
    for (size_t i = 0; i < orig.size(); i++) rest[i] = orig[i] * (1 + (i < r.savedRest.size() ? r.savedRest[i] : 0));
    softBodySetRest(r.shell, rest, r.savedState);
  }
}

}  // namespace kosmos
