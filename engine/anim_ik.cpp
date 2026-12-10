// anim_ik.cpp: inverse kinematics on the Animator's pose, after physics and before drawing.
//  - two-bone IK (ported from Esoterica), used by foot IK, IKTarget components and animIKGoal();
//  - FootIK: ground under each foot by raycast along the local up (physics colliders, else the terrain's own SDF),
//    pelvis lowered so the lowest foot reaches, legs solved, feet turned to the slope, optional body tilt;
//  - LookAt: a spine/neck/head chain shares the turn toward a target.
// Everything works in model space; "up" comes from the planet under the entity (radial) or the flat frame's +Y.
#include "anim_internal.h"
#include "creature_move.h"   // (polishA)

#include <algorithm>

namespace kosmos {

u32 animFrameOf(const Scene& sc, const Entity& e) {
  u32 top = 0;
  for (Entity* p = sc.get(e.parent); p; p = sc.get(p->parent)) {
    if (p->get<Body>() || p->get<Terrain>()) return p->id;
    top = p->id;
  }
  return top;
}

dvec3 animUpAt(const Scene& sc, const Entity& e, const WorldXf& xf) {
  if (dvec3 cu; creatureSurfaceUp(e, cu)) return cu;   // (polishA) a crawler on a wall or ceiling: its own up
  u32 planet = sc.bodyOf(e.id);
  if (planet && planet != e.id) {
    dvec3 d = xf.pos - sc.world(planet).pos;
    if (glm::length2(d) > 1e-6) return glm::normalize(d);
  }
  u32 frame = animFrameOf(sc, e);
  return frame ? glm::normalize(sc.world(frame).rot * dvec3(0, 1, 0)) : dvec3(0, 1, 0);
}

bool animGroundRay(const Scene& sc, u32 frame, dvec3 oW, dvec3 dW, double maxDist, dvec3& hitW, dvec3& nW, bool usePhysics, bool* fromPhysics) {
  WorldXf fx = sc.world(frame);
  if (fromPhysics) *fromPhysics = false;
  dvec3 o = fx.toLocal(oW), d = glm::inverse(fx.rot) * dW;
  if (usePhysics && sc.playing && physics().ready() && frame == sc.activeFrame) {   // colliders: terrain near players, props, grids
    RayHit h;
    QueryFilter f;
    f.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);
    if (physics().raycast(o, vec3(d), maxDist, h, f)) {
      hitW = fx.toWorld(h.pos);
      nW = fx.rot * dvec3(h.normal);
      if (fromPhysics) *fromPhysics = true;
      return true;
    }
  }
  Entity* fe = sc.get(frame);   // the terrain itself (the editor; places without colliders yet)
  Terrain* t = fe ? fe->get<Terrain>() : nullptr;
  if (t && t->rt) {
    dvec3 h, n;
    if (t->rt->raycast(o, d, maxDist, h, &n)) {
      hitW = fx.toWorld(h);
      nW = fx.rot * n;
      return true;
    }
  }
  return false;
}

static quat limitRot(quat q, float maxAngle) {
  q = glm::normalize(q);
  if (q.w < 0) q = -q;
  float ang = 2 * std::acos(std::clamp(q.w, -1.0f, 1.0f));
  if (ang <= maxAngle || ang < 1e-6f) return q;
  vec3 ax = vec3(q.x, q.y, q.z) / std::sin(ang * 0.5f);
  return glm::angleAxis(maxAngle, glm::normalize(ax));
}
static void setGlobalRot(const AnimSkeleton& sk, Pose& p, const std::vector<mat4>& g, int node, quat R) {
  int par = sk.parent[node];
  quat PR = par >= 0 ? rotOf(g[par]) : quat(1, 0, 0, 0);
  p.r[node] = glm::normalize(glm::inverse(PR) * R);
}
static void regather(const AnimSkeleton& sk, const Pose& p, std::vector<mat4>& g, int node) {
  int i = sk.pos[node];
  animGlobals(sk, p, g, i, sk.end[i]);
}

// Ported from Esoterica Code/Engine/Animation/IK/TwoBoneIK.cpp (MIT, Copyright (c) 2022-2026 Bobby Anguelov and Kirill Bazhenov)
// (TwoBoneSolver::Solve: bend the mid joint about its hinge to reach the distance, then swing the root onto the target;
// collinear chains take the hinge from the reference pose.) Adapted to glm, column-vector quaternions and a pole.
bool twoBoneIK(const AnimSkeleton& sk, Pose& p, std::vector<mat4>& g, int c, vec3 target, float w, const vec3* pole, const quat* endRot) {
  if (c < 0 || w <= 0) return false;
  int b = sk.parent[c];
  if (b < 0) return false;
  int a = sk.parent[b];
  if (a < 0) return false;
  vec3 p0 = vec3(g[a][3]), p1 = vec3(g[b][3]), p2 = vec3(g[c][3]);
  quat R0 = rotOf(g[a]), R1 = rotOf(g[b]), R2 = rotOf(g[c]), R2orig = R2;
  vec3 T = glm::mix(p2, target, w);   // effector blend
  vec3 v1 = p1 - p0, v2 = p2 - p1, vHD = T - p0;
  float l1 = glm::length(v1), l2 = glm::length(v2), lh = glm::length(vHD);
  if (l1 < 1e-6f || l2 < 1e-6f || lh < 1e-6f) return false;
  vec3 v1n = v1 / l1, v2n = v2 / l2;
  float cosT = std::clamp(-glm::dot(v1n, v2n), -1.0f, 1.0f);
  float theta = std::acos(cosT);
  float cosTD = std::clamp((l1 * l1 + l2 * l2 - lh * lh) / (2 * l1 * l2), -1.0f, 1.0f);
  float delta = std::acos(cosTD) - theta;
  vec3 hingeMS;
  if (std::abs(cosT + 1) < 1e-5f) {   // collinear: the reference pose's bend
    vec3 v1r = vec3(sk.rest[b][3] - sk.rest[a][3]), v2r = vec3(sk.rest[c][3] - sk.rest[b][3]);
    vec3 cr = glm::cross(v2r, v1r);
    vec3 hingeLS = glm::length2(cr) > 1e-10f ? glm::normalize(glm::inverse(rotOf(sk.rest[b])) * cr) : vec3(1, 0, 0);
    hingeMS = R1 * hingeLS;
  } else {
    hingeMS = glm::normalize(glm::cross(v2n, v1n));
  }
  quat qh = glm::angleAxis(delta, hingeMS);
  R1 = qh * R1;
  R2 = qh * R2;
  p2 = p1 + qh * (p2 - p1);
  quat q0 = fromToQ(p2 - p0, vHD);
  R0 = q0 * R0, R1 = q0 * R1, R2 = q0 * R2;
  p1 = p0 + q0 * (p1 - p0);
  if (pole) {   // turn the chain about root->target so the mid joint points at the pole
    vec3 ax = glm::normalize(vHD);
    vec3 k = p1 - p0, pl = *pole - p0;
    k -= ax * glm::dot(k, ax), pl -= ax * glm::dot(pl, ax);
    if (glm::length2(k) > 1e-10f && glm::length2(pl) > 1e-10f) {
      k = glm::normalize(k), pl = glm::normalize(pl);
      float ang = std::atan2(glm::dot(glm::cross(k, pl), ax), glm::dot(k, pl));
      quat qp = glm::angleAxis(ang * w, ax);
      R0 = qp * R0, R1 = qp * R1, R2 = qp * R2;
    }
  }
  if (endRot) R2 = glm::slerp(R2, *endRot, w);
  else R2 = glm::slerp(R2, R2orig, w);   // the end keeps the orientation it had (feet stay as animated)
  setGlobalRot(sk, p, g, a, R0);
  p.r[b] = glm::normalize(glm::inverse(R0) * R1);
  p.r[c] = glm::normalize(glm::inverse(R1) * R2);
  regather(sk, p, g, a);
  return true;
}

// ---- foot IK --------------------------------------------------------------------------------------------------------
struct FootIKRt {
  const Model* model = nullptr;
  u64 version = 0;
  struct Leg {
    int c = -1;
    float offset = 0;            // how far the foot moves along up to stand on the ground (m, smoothed)
    vec3 normal{0, 1, 0};        // model space, smoothed
    vec3 anim{0};                // this frame's animated position (model)
    quat animRot{1, 0, 0, 0};
    float h0 = 0;                // the animation's foot height over the model's ground plane (m), before any tilt
    // the last ground hit, reused as a plane near where it was found (terrain SDF rays cost ~15 us; physics rays less)
    dvec3 rayBase{1e30}, rayPoint{0}, rayNormal{0, 1, 0};
    float rayAge = 1e9f;
    bool rayHit = false, rayPhys = false;
    // step planning (frame-local positions: the planet turns under world space)
    enum class St : u8 { Free, Locked, Step } st = St::Free;
    float len = 0;               // the leg's length (m)
    float hRest = 0;             // the rest pose's foot height (m)
    dvec3 lastAnimF{0};          // last frame's animated target (on the ground), frame-local
    vec3 lastAnim{0};            // and in the model
    float hLow = 0;              // the clip's lowest foot height lately (m)
    bool haveAnim = false;
    dvec3 lockF{0};              // where the planted foot stands
    dquat lockR{1, 0, 0, 0};     // and how it is turned
    dvec3 stepFrom{0};
    dquat stepFromR{1, 0, 0, 0};
    float stepT = 0, stepDur = 0.2f, cool = 0;
    dvec3 relOff{0};             // released: offset from the animated spot, fading out
    dquat relR{1, 0, 0, 0};
    float relT = 1;
    // slip measurement (the drawn foot, frame-local)
    dvec3 lastDrawn{0};
    bool haveDrawn = false;
  };
  std::vector<Leg> legs;
  int pelvis = -1;
  float w = 0;
  vec3 ground{0, 1, 0};          // mean ground normal (model space), smoothed
  bool init = false;
  dvec3 lastPos{0};              // the entity (frame-local) last frame: its speed
  bool havePos = false;
  float bodySpeed = 0;
  // slip over the last second (anim.footik info)
  double slipAcc = 0, contactAcc = 0, timeAcc = 0;
  FootSlip slip;
  int steps = 0;
};

static bool footLike(const std::string& n) {
  std::string l = lowerStr(n);
  for (const char* k : {"foot", "ankle", "hand", "paw", "hoof"})
    if (l.find(k) != std::string::npos) return true;
  return false;
}
static std::vector<std::string> words(const std::string& s) {
  std::vector<std::string> v;
  std::string cur;
  for (char ch : s) {
    if (ch == ',' || ch == ';' || ch == ' ' || ch == '\t') {
      if (!cur.empty()) v.push_back(cur), cur.clear();
    } else cur += ch;
  }
  if (!cur.empty()) v.push_back(cur);
  return v;
}
static void resolveFeet(FootIKRt& rt, const FootIK& fk, const AnimSkeleton& sk) {
  rt.legs.clear();
  rt.pelvis = -1;
  rt.model = sk.model;
  rt.version = sk.version;
  rt.init = false;
  const Model& m = *sk.model;
  std::vector<int> ends;
  // (polishA) the legs and pelvis: the component's, else the model's .import.json "rig": {"legs": "...", "pelvis": "..."}
  std::string legsDesc = fk.legs, pelvisName = fk.pelvis;
  if (legsDesc.empty() || pelvisName.empty()) {
    json rig = assetImportSettings(m.path).value("rig", json::object());
    if (legsDesc.empty() && rig.is_object()) legsDesc = rig.value("legs", std::string());
    if (pelvisName.empty() && rig.is_object()) pelvisName = rig.value("pelvis", std::string());
  }
  for (auto& w : words(legsDesc)) {
    int c = sk.find(w);
    if (c >= 0 && sk.parent[c] >= 0 && sk.parent[sk.parent[c]] >= 0) ends.push_back(c);
  }
  if (legsDesc.empty()) {   // feet by name, near the ground in the rest pose, the topmost of each chain
    float lo = 1e30f;
    for (int i = 0; i < sk.n; i++)
      if (sk.joint[i] >= 0) lo = std::min(lo, sk.rest[i][3].y);
    for (int i : sk.order) {
      if (sk.joint[i] < 0 || !footLike(m.nodes[i].name)) continue;
      int par = sk.parent[i];
      if (par >= 0 && footLike(m.nodes[par].name)) continue;
      if (sk.rest[i][3].y - lo > 0.3f * sk.height) continue;
      if (par < 0 || sk.parent[par] < 0) continue;
      ends.push_back(i);
    }
  }
  for (int c : ends) {
    FootIKRt::Leg L;
    L.c = c;
    int b = sk.parent[c], a = sk.parent[b];
    L.len = glm::length(vec3(sk.rest[b][3] - sk.rest[a][3])) + glm::length(vec3(sk.rest[c][3] - sk.rest[b][3]));   // model units
    L.hRest = sk.rest[c][3].y;
    rt.legs.push_back(L);
  }
  if (rt.legs.empty()) return;
  if (!pelvisName.empty()) rt.pelvis = sk.find(pelvisName);
  if (rt.pelvis < 0) {   // the lowest common ancestor of the legs' upper bones
    int a = sk.parent[sk.parent[rt.legs[0].c]];
    int lca = sk.parent[a] >= 0 ? sk.parent[a] : a;
    for (auto& L : rt.legs) {
      int up = sk.parent[sk.parent[L.c]];
      while (lca >= 0 && !(sk.isAncestor(lca, up) && lca != up)) lca = sk.parent[lca];
    }
    rt.pelvis = lca;
  }
}

static dvec3 cameraPos() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty()) return en.players[0].cam.pos;
  return en.editorCam.pos;
}

static void footIK(AnimInstance& in, FootIK& fk, Entity& e, const WorldXf& xf, double dt) {
  Scene& sc = engine().scene;
  AnimSkeleton& sk = in.sk;
  if (!fk.rt) fk.rt = std::make_shared<FootIKRt>();
  FootIKRt& rt = *fk.rt;
  if (rt.model != sk.model || rt.version != sk.version) resolveFeet(rt, fk, sk);
  if (rt.legs.empty()) return;
  Pose& p = in.final;
  auto& g = in.globals;
  vec3 s3 = e.scale;
  float s = std::max((std::abs(s3.x) + std::abs(s3.y) + std::abs(s3.z)) / 3, 1e-6f);
  dvec3 W = animUpAt(sc, e, xf);
  vec3 upM = glm::normalize(vec3(glm::inverse(xf.rot) * W));
  float k = rt.init ? 1 - std::exp(-fk.smoothing * (float)dt) : 1.0f;
  float want = glm::distance(cameraPos(), xf.pos) > fk.lodDistance ? 0.0f : std::clamp(fk.weight, 0.0f, 1.0f);
  rt.w = rt.init ? rt.w + (want - rt.w) * (1 - std::exp(-4.0f * (float)dt)) : want;
  if (rt.w < 1e-3f) {
    rt.init = false;
    for (auto& L : rt.legs) L.st = FootIKRt::Leg::St::Free, L.relT = 1, L.haveAnim = L.haveDrawn = false;
    rt.havePos = false;
    return;
  }
  u32 frame = animFrameOf(sc, e);
  // the height the animation gives each foot, over the body's own sole plane (polishA: model Y, not gravity's up: a body
  // leaning along a slope would count the slope into it; the same for upright bodies)
  for (auto& L : rt.legs) L.h0 = g[L.c][3].y * s;
  // 1. body tilt toward the ground under the feet (last frame's estimate)
  // (polishA) bodyTilt < 0: automatic, 0.8 for four or more legs (animals, spiders), none for two
  const float tilt = fk.bodyTilt < 0 ? (rt.legs.size() >= 4 ? 0.8f : 0.0f) : fk.bodyTilt;
  if (tilt > 0 && rt.pelvis >= 0 && rt.init) {
    // turn about the middle of the feet at pelvis height: front and back legs share the slope
    // (polishA: from the body's own up, not gravity's: a body its mover already leans along the slope is not tilted twice)
    quat q = glm::slerp(quat(1, 0, 0, 0), limitRot(fromToQ(vec3(0, 1, 0), rt.ground), 0.6f), std::clamp(tilt, 0.0f, 1.0f) * rt.w);
    vec3 pp = vec3(g[rt.pelvis][3]), c(0);
    for (auto& L : rt.legs) c += vec3(g[L.c][3]);
    c /= (float)rt.legs.size();
    c += upM * glm::dot(pp - c, upM);
    vec3 np = c + q * (pp - c);
    int par = sk.parent[rt.pelvis];
    mat4 PG = par >= 0 ? g[par] : mat4(1);
    p.t[rt.pelvis] = vec3(glm::inverse(PG) * vec4(np, 1));
    setGlobalRot(sk, p, g, rt.pelvis, q * rotOf(g[rt.pelvis]));
    regather(sk, p, g, rt.pelvis);
  }
  // 2. the ground under each foot
  float lowest = 0;
  vec3 nsum(0);
  for (auto& L : rt.legs) {
    vec3 pc = vec3(g[L.c][3]);
    L.anim = pc;
    L.animRot = rotOf(g[L.c]);
    float h = glm::dot(pc, upM) * s;   // the (tilted) foot's height over the model's ground plane (m)
    dvec3 Pw = xf.pos + xf.rot * dvec3(pc * s3);
    dvec3 base = Pw - W * (double)h;
    dvec3 o = base + W * (double)fk.rayUp, hit, n;
    double len = fk.rayUp + fk.rayDown;
    float off = 0;
    vec3 nm = upM;
    L.rayAge += (float)dt;
    double reuse = L.rayPhys ? 0.05 : 0.25;   // metres the foot may move before a new ray
    bool fresh = !(glm::length2(base - L.rayBase) < reuse * reuse && L.rayAge < (L.rayPhys ? 0.1f : 0.4f));
    bool got = L.rayHit;
    if (fresh) {
      got = animGroundRay(sc, frame, o, -W, len, hit, n, true, &L.rayPhys);
      if (got) L.rayPoint = hit, L.rayNormal = glm::normalize(n);
      L.rayBase = base, L.rayHit = got, L.rayAge = 0;
      if (fk.debug && got) in.dbg.push_back({hit, hit + n * 0.15, vec4(0.2f, 1, 0.3f, 1)});
    }
    if (got) {   // the ground as the plane through the last hit: where the line base + t*up meets it
      double dn = glm::dot(W, L.rayNormal);
      double t = std::abs(dn) > 0.2 ? glm::dot(L.rayPoint - base, L.rayNormal) / dn : glm::dot(L.rayPoint - base, W);
      off = std::clamp((float)t, -fk.rayDown, fk.rayUp);
      nm = glm::normalize(vec3(glm::inverse(xf.rot) * L.rayNormal));
      if (glm::dot(nm, upM) < 0.2f) nm = upM;   // a wall: keep upright
    }
    // how far the foot must move along up: onto the ground plus the height the animation gives it
    float need = got ? off + L.h0 - h : 0.0f;
    L.offset += (need - L.offset) * k;
    L.normal = glm::normalize(glm::mix(L.normal, nm, k));
    lowest = std::min(lowest, L.offset);
    nsum += L.normal;
    if (fk.debug) in.dbg.push_back({o, o - W * len, got ? vec4(0.6f, 0.6f, 0.6f, 1) : vec4(1, 0.2f, 0.2f, 1)});
  }
  if (glm::length2(nsum) > 1e-8f) rt.ground = glm::normalize(glm::mix(rt.ground, glm::normalize(nsum), k));
  // 3. pelvis down so the lowest foot reaches
  float drop = std::max(lowest, -fk.maxPelvisDrop) * rt.w;
  if (rt.pelvis >= 0 && drop < 0) {
    int pp = sk.parent[rt.pelvis];
    mat3 PL = pp >= 0 ? mat3(g[pp]) : mat3(1);
    p.t[rt.pelvis] += glm::inverse(PL) * (upM * (drop / s));
    regather(sk, p, g, rt.pelvis);
  }
  // 4. legs onto their targets, feet turned to the slope. Step planning: a foot the animation has put down (low, and
  //    not travelling with the body, or still in the clip) is locked where it stands (frame-local: planets turn) until
  //    the animation lifts it; then it follows the animation again, the gap fading over the swing. A locked foot the
  //    body has moved away from (turning on the spot, a pace the clips don't match) steps to its animated spot when
  //    the strain grows, at most half the legs at once.
  WorldXf fx = sc.world(frame);
  dquat qMF = glm::normalize(glm::inverse(fx.rot) * xf.rot);   // model -> frame rotation
  dvec3 Wf = glm::normalize(glm::inverse(fx.rot) * W);         // up, frame space
  auto toFrame = [&](vec3 m) { return fx.toLocal(xf.toWorld(dvec3(m * s3))); };
  auto toModel = [&](dvec3 f) { return vec3(xf.toLocal(fx.toWorld(f))) / s3; };
  auto flat = [&](dvec3 v) { return v - Wf * glm::dot(v, Wf); };
  float fdt = (float)dt;
  dvec3 posF = fx.toLocal(xf.pos);
  if (fdt > 0) {
    float v = rt.havePos && glm::distance(posF, rt.lastPos) < 5 ? (float)(glm::length(flat(posF - rt.lastPos)) / dt) : 0.0f;
    rt.bodySpeed += (v - rt.bodySpeed) * (1 - std::exp(-10 * fdt));
    rt.lastPos = posF, rt.havePos = true;
  }
  bool lock = fk.lockFeet && fdt > 0 && rt.init && rt.bodySpeed < fk.lockMaxSpeed;   // (moving faster: the clips carry the feet)
  int stepping = 0;
  for (auto& L : rt.legs) stepping += L.st == FootIKRt::Leg::St::Step;
  int maxStepping = std::max(1, (int)rt.legs.size() / 2);
  auto ease = [](float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); };
  for (auto& L : rt.legs) {
    vec3 target = L.anim + upM * (L.offset / s);
    quat align = glm::slerp(quat(1, 0, 0, 0), limitRot(fromToQ(upM, L.normal), (float)fk.maxFootAngle), std::clamp(fk.footAlign, 0.0f, 1.0f));
    quat er = align * L.animRot;
    using St = FootIKRt::Leg::St;
    float lenM = std::max(L.len * s, 0.02f);
    dvec3 aF = toFrame(target);
    dquat aR = glm::normalize(qMF * dquat(er));
    // what the animation does with this foot: its speed in the world and in the clip, and how high it lifts it
    float vWorld = 0, vClip = 0;
    if (L.haveAnim && fdt > 0) {
      vWorld = (float)(glm::length(flat(aF - L.lastAnimF)) / dt);
      vClip = glm::length(vec3(target - L.lastAnim) - upM * glm::dot(target - L.lastAnim, upM)) * s / fdt;
    }
    if (!L.haveAnim) L.hLow = L.h0;
    L.hLow = std::min(L.h0, L.hLow + fdt * 0.05f * lenM);   // the clip's lowest foot height (relaxes slowly)
    L.lastAnimF = aF, L.lastAnim = target, L.haveAnim = true;
    float liftTol = std::max(0.01f, 0.035f * lenM), still = 0.15f * std::sqrt(lenM);
    bool planted = L.h0 - L.hLow < liftTol && (vClip < still || vWorld < 0.5f * rt.bodySpeed + still);
    L.cool = std::max(0.0f, L.cool - fdt);
    // the hip, to know how far the leg reaches
    int hipNode = sk.parent[sk.parent[L.c]];
    vec3 hipM = vec3(g[hipNode][3]);
    auto overreach = [&](dvec3 f) { return glm::distance(toModel(f), hipM) * s > 0.97f * lenM; };
    auto release = [&](dvec3 fromF, dquat fromR) {
      L.st = St::Free;
      L.relOff = fromF - aF;
      L.relR = glm::normalize(fromR * glm::inverse(aR));
      L.relT = 0;
      L.cool = 0.08f;
    };
    if (!lock) {
      if (L.st != St::Free) L.st = St::Free, L.relT = 1;
    } else if (L.st == St::Free) {
      if (planted && L.cool <= 0) {   // put down: lock where it is drawn now
        float f = 1 - ease(L.relT);
        L.lockF = aF + L.relOff * (double)f;
        L.lockR = glm::normalize(glm::slerp(dquat(1, 0, 0, 0), L.relR, (double)f) * aR);
        L.st = St::Locked;
      }
    } else if (L.st == St::Locked) {
      float strain = (float)glm::length(flat(L.lockF - aF));
      bool over = overreach(L.lockF);
      if (!planted) release(L.lockF, L.lockR);   // the animation lifts it
      else if (strain > fk.stepStrain * lenM || over) {
        if (stepping < maxStepping) {
          L.st = St::Step, L.stepFrom = L.lockF, L.stepFromR = L.lockR, L.stepT = 0;
          L.stepDur = std::max(0.08f, fk.stepTime * std::sqrt(lenM));
          stepping++;
        } else if (over || strain > 2.5f * fk.stepStrain * lenM) release(L.lockF, L.lockR);   // never stretch a leg
      }
    } else {   // a step
      L.stepT += fdt / L.stepDur;
      if (!planted && L.stepT < 0.5f) {
        float e0 = ease(L.stepT);
        release(glm::mix(L.stepFrom, aF, (double)e0), glm::slerp(L.stepFromR, aR, (double)e0));
      } else if (L.stepT >= 1) {
        L.st = St::Locked, L.lockF = aF, L.lockR = aR;
        rt.steps++;
      }
    }
    dvec3 dF = aF;
    dquat dR = aR;
    if (L.st == St::Locked) dF = L.lockF, dR = L.lockR;
    else if (L.st == St::Step) {
      float e0 = ease(L.stepT);
      dF = glm::mix(L.stepFrom, aF, (double)e0) + Wf * (double)(fk.stepHeight * lenM * std::sin(3.14159265f * std::min(L.stepT, 1.0f)));
      dR = glm::normalize(glm::slerp(L.stepFromR, aR, (double)e0));
    } else if (L.relT < 1) {
      L.relT = std::min(1.0f, L.relT + fdt / 0.18f);
      float f = 1 - ease(L.relT);
      dF = aF + L.relOff * (double)f;
      dR = glm::normalize(glm::slerp(dquat(1, 0, 0, 0), L.relR, (double)f) * aR);
    }
    if (L.st != St::Free || L.relT < 1) target = toModel(dF), er = glm::normalize(quat(glm::inverse(qMF) * dR));
    twoBoneIK(sk, p, g, L.c, target, rt.w, nullptr, &er);
    if (fk.debug) {
      dvec3 tw = xf.pos + xf.rot * dvec3(target * s3);
      vec4 col = L.st == St::Locked ? vec4(0.2f, 0.6f, 1, 1) : L.st == St::Step ? vec4(1, 0.9f, 0.2f, 1) : vec4(1, 0.3f, 0.2f, 1);
      in.dbg.push_back({tw - W * 0.04, tw + W * 0.04, col});
    }
    // slip: how fast the drawn foot moves while it touches the ground
    if (fdt > 0) {
      dvec3 drawnF = toFrame(vec3(g[L.c][3]));
      dvec3 drawnW = fx.toWorld(drawnF);
      bool contact = L.rayHit && glm::dot(drawnW - L.rayPoint, L.rayNormal) - L.hLow < std::max(0.008, 0.012 * lenM);
      float v = L.haveDrawn ? (float)(glm::length(flat(drawnF - L.lastDrawn)) / dt) : 0.0f;
      if (v < 30 && contact) rt.slipAcc += v * dt, rt.contactAcc += dt;
      rt.timeAcc += dt;
      L.lastDrawn = drawnF, L.haveDrawn = true;
    }
  }
  if (rt.timeAcc > rt.legs.size() * 1.0) {
    rt.slip.slip = rt.contactAcc > 1e-6 ? (float)(rt.slipAcc / rt.contactAcc) : 0.0f;
    rt.slip.contact = (float)(rt.contactAcc / rt.timeAcc);
    rt.slipAcc = rt.contactAcc = rt.timeAcc = 0;
  }
  rt.slip.legs = (int)rt.legs.size();
  rt.slip.locked = rt.slip.stepping = 0;
  for (auto& L : rt.legs) rt.slip.locked += L.st == FootIKRt::Leg::St::Locked, rt.slip.stepping += L.st == FootIKRt::Leg::St::Step;
  rt.slip.steps = rt.steps;
  rt.init = true;
}
FootSlip animFootSlip(u32 entity) {
  Entity* e = engine().scene.get(entity);
  FootIK* fk = e ? e->get<FootIK>() : nullptr;
  return fk && fk->rt ? fk->rt->slip : FootSlip{};
}

// ---- look-at --------------------------------------------------------------------------------------------------------
vec3 lookAxisVec(LookAxis a) {
  static const vec3 v[] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
  return v[std::min((int)a, 5)];
}
struct LookAtRt {
  const Model* model = nullptr;
  u64 version = 0;
  LookAxis axis = LookAxis::PosZ;
  std::vector<int> chain;        // root first, the head last
  std::vector<float> share;
  vec3 fwdModel{0, 0, 1};        // the model's forward (LookAt::axis)
  vec3 fwdLocal{0, 0, 1};        // the head's forward in its own frame
  vec3 dir{0, 0, 1};             // smoothed look direction (model space)
  float w = 0;
  bool init = false;
};
static void resolveLook(LookAtRt& rt, const LookAt* la, const AnimSkeleton& sk) {
  rt = LookAtRt{};
  rt.model = sk.model;
  rt.version = sk.version;
  rt.axis = la ? la->axis : LookAxis::PosZ;
  rt.fwdModel = rt.dir = lookAxisVec(rt.axis);
  if (la && !la->bones.empty()) {
    for (auto& w : words(la->bones)) {
      int b = sk.find(w);
      if (b >= 0) rt.chain.push_back(b);
    }
  } else {
    int head = sk.find("head");
    if (head < 0) head = sk.find("neck");
    for (int i = 0, b = head; i < 3 && b >= 0 && sk.parent[b] >= 0; i++, b = sk.parent[b]) rt.chain.insert(rt.chain.begin(), b);
  }
  if (rt.chain.empty()) return;
  float tot = 0;
  for (size_t i = 0; i < rt.chain.size(); i++) rt.share.push_back(1.0f + (float)i), tot += 1.0f + (float)i;
  for (auto& v : rt.share) v /= tot;
  int head = rt.chain.back();
  rt.fwdLocal = glm::normalize(glm::inverse(rotOf(sk.rest[head])) * rt.fwdModel);   // glTF models face +Z (LookAt::axis)
}
static bool lookTarget(const LookAt* la, dvec3& out) {
  Scene& sc = engine().scene;
  if (!la || la->target.empty()) return false;
  if (la->target == "camera") {
    out = cameraPos();
    return true;
  }
  const std::string& t = la->target;
  Entity* te = std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; }) ? sc.get((u32)std::stoul(t)) : sc.find(t);
  if (!te) return false;
  WorldXf x = sc.world(te);
  out = x.pos;
  if (MeshRenderer* mr = te->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready())
    out = x.toWorld(dvec3((mr->ref->bmin + mr->ref->bmax) * 0.5f * te->scale));
  return true;
}
static void lookAt(AnimInstance& in, LookAt* la, Entity& e, const WorldXf& xf, double dt) {
  AnimSkeleton& sk = in.sk;
  std::shared_ptr<LookAtRt>& rtp = la ? la->rt : in.apiLook;
  if (!rtp) rtp = std::make_shared<LookAtRt>();
  LookAtRt& rt = *rtp;
  if (rt.model != sk.model || rt.version != sk.version || (la && la->axis != rt.axis)) resolveLook(rt, la, sk);
  if (rt.chain.empty()) return;
  dvec3 tw;
  float want = 0;
  if (in.lookWeight > 0) tw = in.lookPoint, want = in.lookWeight;
  else if (lookTarget(la, tw)) want = la ? la->weight : 1.0f;
  vec3 s3 = e.scale;
  Pose& p = in.final;
  auto& g = in.globals;
  int head = rt.chain.back();
  vec3 eye = vec3(g[head][3]);
  if (want > 0) {
    vec3 tm = vec3(glm::inverse(xf.rot) * (tw - xf.pos)) / s3;
    vec3 to = tm - eye;
    if (glm::length2(to) > 1e-10f) {
      to = glm::normalize(to);
      float ang = std::acos(std::clamp(glm::dot(to, rt.fwdModel), -1.0f, 1.0f));   // off the body's forward (LookAt::axis)
      float lim = la ? (float)la->maxAngle : 1.3f;
      float fade = 1 - glm::smoothstep(lim, lim + 0.35f, ang);
      want *= fade;
      float k = rt.init ? 1 - std::exp(-(la ? la->speed : 5.0f) * (float)dt) : 1.0f;
      rt.dir = glm::normalize(glm::mix(rt.dir, to, k));
    } else want = 0;
  }
  float kw = rt.init ? 1 - std::exp(-(la ? la->speed : 5.0f) * (float)dt) : 1.0f;
  rt.w += (want - rt.w) * kw;
  rt.init = true;
  if (rt.w < 1e-3f) return;
  float remaining = 1;
  for (size_t i = 0; i < rt.chain.size(); i++) {
    int b = rt.chain[i];
    vec3 fwd = rotOf(g[head]) * rt.fwdLocal;
    quat q = fromToQ(fwd, rt.dir);
    float frac = remaining > 1e-5f ? rt.share[i] / remaining : 1.0f;
    remaining -= rt.share[i];
    setGlobalRot(sk, p, g, b, glm::slerp(quat(1, 0, 0, 0), q, std::clamp(frac, 0.0f, 1.0f) * rt.w) * rotOf(g[b]));
    regather(sk, p, g, b);
  }
}

// ---- everything after the pose: IK of every kind ---------------------------------------------------------------------
void animApplyIK(AnimInstance& in, Animator&, const Model&, Entity& e, const WorldXf& xf, double dt) {
  if (engine().server) return;   // visual only
  if (FootIK* fk = e.get<FootIK>()) footIK(in, *fk, e, xf, dt);
  LookAt* la = e.get<LookAt>();
  if (la || in.lookWeight > 0) lookAt(in, la, e, xf, dt);
  auto goal = [&](const IKGoal& gl) {
    int c = in.sk.find(gl.bone);
    if (c < 0) return;
    vec3 s3 = e.scale;
    dquat ri = glm::inverse(xf.rot);
    vec3 t = vec3(ri * (gl.pos - xf.pos)) / s3;
    vec3 pole = gl.hasPole ? vec3(ri * (gl.pole - xf.pos)) / s3 : vec3(0);
    quat r = gl.hasRot ? quat(ri * gl.rot) : quat(1, 0, 0, 0);
    twoBoneIK(in.sk, in.final, in.globals, c, t, gl.weight, gl.hasPole ? &pole : nullptr, gl.hasRot ? &r : nullptr);
  };
  for (auto& gl : in.goals) goal(gl);
  for (auto& gl : in.frameGoals) goal(gl);
  animApplySprings(in, e, xf, dt);   // hair, tails, capes: secondary motion on the final pose (anim_spring.cpp)
}

// procedural pose layers (anim.h): component name -> function
struct PoseLayer {
  const char* component;
  AnimPoseLayerFn fn;
};
static std::vector<PoseLayer>& poseLayers() {
  static std::vector<PoseLayer> v;
  return v;
}
void animAddPoseLayer(const char* component, AnimPoseLayerFn fn) { poseLayers().push_back({component, fn}); }
void animPoseGlobals(const AnimSkeleton& sk, const Pose& pose, std::vector<mat4>& globals) { animGlobals(sk, pose, globals); }
bool animHasPoseLayer(const Entity& e) {
  for (auto& l : poseLayers())
    if (e.get(l.component)) return true;
  return false;
}

void animLate(AnimInstance& in, Animator& an, const Model& m, Entity& e, double dt) {
  in.dbg.clear();
  if (an.pose.t.size() != (size_t)in.sk.n) return;
  Scene& sc = engine().scene;
  WorldXf xf = sc.world(&e);
  Pose& p = in.final;
  p.t = an.pose.t, p.r = an.pose.r, p.s = an.pose.s, p.w = an.pose.w;
  if (!ragdollPose(in, an, m, e, xf, dt)) {
    animGlobals(in.sk, p, in.globals);
    for (auto& l : poseLayers())
      if (e.get(l.component)) {
        l.fn(e, m, in.sk, p, in.globals, dt);
        animGlobals(in.sk, p, in.globals);
      }
    animApplyIK(in, an, m, e, xf, dt);
  }
  an.nodes = in.globals;
  if (!animHiddenJoints(e.id, in.sk, m, in.globals, an.joints)) animJoints(m, in.globals, an.joints);   // (severed limbs: anim_bones.cpp)
  an.model = &m;
  an.modelVersion = m.version;
  an.valid = true;
}

}  // namespace kosmos
