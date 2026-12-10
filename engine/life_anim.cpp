// life_anim.cpp: the Creature pose layer (anim.h procedural pose layers): what baked clips cannot know.
//  - Spring chains (tails, ears, antennae: CreatureSpecies::springs) are the creature's SpringBones component
//    (anim.h, anim_spring.cpp): they swing after IK and blow in the environment's wind.
//  - Lean and bank: walkers lean a little into turns, flyers bank (CreatureRt::bank, set by their steering).
//  - Look: the neck and head turn toward CreatureRt::lookAt (a threat, prey, the player), shared along the neck.
// It runs on animation worker threads for many creatures: it only reads the scene and writes this entity's state.
#include "anim_internal.h"
#include "life_internal.h"

namespace kosmos {

using namespace lifeimpl;

namespace {

std::atomic<u64> g_poseNs{0};   // time in the layer, all threads (life.stats)

std::vector<std::string> splitWords(const std::string& s) {
  std::vector<std::string> v;
  std::string cur;
  for (char ch : s) {
    if (ch == ' ' || ch == ',' || ch == '\t') {
      if (!cur.empty()) v.push_back(cur), cur.clear();
    } else cur += ch;
  }
  if (!cur.empty()) v.push_back(cur);
  return v;
}
int exactNode(const Model& m, const std::string& n) {
  for (size_t i = 0; i < m.nodes.size(); i++)
    if (m.nodes[i].name == n) return (int)i;
  return -1;
}
void buildPose(PoseState& ps, const Model& m, const std::string& spec) {
  ps = PoseState{};
  ps.model = &m;
  ps.version = m.version;
  ps.spec = spec;
  std::string cur;
  auto flush = [&] {
    PoseState::Chain c;
    for (auto& w : splitWords(cur)) {
      int n = exactNode(m, w);
      if (n >= 0) c.nodes.push_back(n);
    }
    if (!c.nodes.empty()) ps.chains.push_back(c);
    cur.clear();
  };
  for (char ch : spec) {
    if (ch == ';') flush();
    else cur += ch;
  }
  flush();
  ps.head = exactNode(m, "head");
  ps.pelvis = exactNode(m, "pelvis");
  ps.root = exactNode(m, "root");
  for (const char* n : {"neck0", "neck1"})
    if (int k = exactNode(m, n); k >= 0) ps.neck.push_back(k);
}
dvec3 viewerPos() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty()) return en.players[0].cam.pos;
  return en.editorCam.pos;
}

void creaturePoseLayer(Entity& e, const Model& m, const AnimSkeleton& sk, Pose& p, std::vector<mat4>& g, double dt) {
  Creature* cr = e.get<Creature>();
  if (!cr || !cr->rt) return;
  double t0 = nowSeconds();
  CreatureRt& rt = *cr->rt;
  PoseState& ps = rt.pose;
  if (ps.model != &m || ps.version != m.version || ps.spec != rt.sp.springs) buildPose(ps, m, rt.sp.springs);
  Scene& sc = engine().scene;
  WorldXf xf = sc.world(&e);
  float s = std::max(1e-3f, (std::abs(e.scale.x) + std::abs(e.scale.y) + std::abs(e.scale.z)) / 3);
  float fdt = (float)std::clamp(dt, 0.0, 0.05);
  bool near = glm::distance(viewerPos(), xf.pos) < 80;
  bool dead = rt.deadSeen;
  // lean into turns (walkers), bank (flyers): a roll of the whole body about its forward axis
  float wantLean = rt.bank != 0 ? rt.bank : std::clamp(-rt.turnRate * rt.speed * 0.04f, -0.22f, 0.22f);
  if (dead) wantLean = 0;
  ps.lean += (wantLean - ps.lean) * (1 - std::exp(-6 * fdt));
  if (std::abs(ps.lean) > 1e-4f) {
    int b = rt.bank != 0 ? ps.root : ps.pelvis;
    if (b >= 0) {
      p.r[b] = glm::normalize(glm::angleAxis(ps.lean, vec3(0, 0, -1)) * p.r[b]);
      animPoseGlobals(sk, p, g);
    }
  }
  // look: neck and head share a turn toward the point
  float wantW = dead ? 0.0f : rt.lookWeight;
  vec2 want(0);
  if (wantW > 0 && ps.head >= 0) {
    vec3 hp = vec3(g[ps.head][3]);
    dvec3 hw = xf.toWorld(dvec3(hp * e.scale));
    vec3 d = vec3(glm::inverse(xf.rot) * (rt.lookAt - hw));
    if (glm::length2(d) > 1e-6f) {
      d = glm::normalize(d);
      float yaw = std::atan2(-d.x, -d.z), pitch = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
      if (std::abs(yaw) < 2.2f) want = vec2(std::clamp(yaw, -1.2f, 1.2f), std::clamp(pitch, -0.5f, 0.6f)) * wantW;
    }
  }
  ps.look += (want - ps.look) * (1 - std::exp(-5 * fdt));
  if (glm::length2(ps.look) > 1e-6f && ps.head >= 0) {
    int n = (int)ps.neck.size() + 1;
    auto turn = [&](int b) {
      quat q = glm::angleAxis(ps.look.x / n, vec3(0, 1, 0)) * glm::angleAxis(ps.look.y / n, vec3(1, 0, 0));
      p.r[b] = glm::normalize(q * p.r[b]);
    };
    for (int b : ps.neck) turn(b);
    turn(ps.head);
    animPoseGlobals(sk, p, g);
  }
  // springs: the creature's SpringBones component (anim_spring.cpp) swings its chains after IK, in the wind
  (void)near;
  (void)s;
  g_poseNs.fetch_add((u64)((nowSeconds() - t0) * 1e9));
}

}  // namespace

// ---- long bodies on the ground (serpents) ---------------------------------------------------------------------------
// The clips lie on a flat plane; the ground isn't. Each joint along the spine and the tail is put back at the height
// the clip gives it over the ground under it (rays, reused as planes near where they hit, as FootIK does): the pelvis
// moves along up, then every bone turns (in its vertical plane) so the next joint lands on its spot, from the pelvis
// out to the head and to the tail tip.
bool g_serpentGround = true;   // life.ground on|off (comparisons)
namespace {
void groundSetGlobalRot(const AnimSkeleton& sk, Pose& p, const std::vector<mat4>& g, int n, quat R) {
  int par = sk.parent[n];
  quat PR = par >= 0 ? rotOf(g[par]) : quat(1, 0, 0, 0);
  p.r[n] = glm::normalize(glm::inverse(PR) * R);
}
quat groundLimit(quat q, float maxA) {
  q = glm::normalize(q);
  if (q.w < 0) q = -q;
  float ang = 2 * std::acos(std::clamp(q.w, -1.0f, 1.0f));
  if (ang <= maxA || ang < 1e-6f) return q;
  return glm::angleAxis(maxA, glm::normalize(vec3(q.x, q.y, q.z) / std::sin(ang * 0.5f)));
}
void buildGround(BodyGround& G, const Model& m) {
  G = BodyGround{};
  G.model = &m;
  G.version = m.version;
  int pel = exactNode(m, "pelvis");
  if (pel < 0) return;
  G.fwd.push_back(pel), G.back.push_back(pel);
  for (int k = 0; k < 64; k++) {
    int b = exactNode(m, "spine" + std::to_string(k));
    if (b < 0) break;
    G.fwd.push_back(b);
  }
  if (int h = exactNode(m, "head"); h >= 0) G.fwd.push_back(h);
  for (int k = 0; k < 64; k++) {
    int b = exactNode(m, "tail" + std::to_string(k));
    if (b < 0) break;
    G.back.push_back(b);
  }
  G.fj.resize(G.fwd.size()), G.bj.resize(G.back.size());
}
void serpentGroundLayer(Entity& e, const Model& m, const AnimSkeleton& sk, Pose& p, std::vector<mat4>& g, double dt) {
  Creature* cr = e.get<Creature>();
  if (!cr || !cr->rt || cr->plan != BodyPlan::Serpent || engine().server || !g_serpentGround) return;
  CreatureRt& rt = *cr->rt;
  BodyGround& G = rt.ground;
  if (rt.deadSeen || cr->medium != CreatureMedium::Ground) {
    G.init = false;
    return;
  }
  double t0 = nowSeconds();
  if (G.model != &m || G.version != m.version) buildGround(G, m);
  if (G.fwd.size() < 2 && G.back.size() < 2) return;
  Scene& sc = engine().scene;
  WorldXf xf = sc.world(&e);
  if (glm::distance(viewerPos(), xf.pos) > 70) {
    G.init = false;
    return;
  }
  u32 frame = animFrameOf(sc, e);
  vec3 s3 = e.scale;
  float s = std::max(1e-3f, (std::abs(s3.x) + std::abs(s3.y) + std::abs(s3.z)) / 3);
  dvec3 W = animUpAt(sc, e, xf);
  vec3 upM = glm::normalize(vec3(glm::inverse(xf.rot) * W));
  float fdt = (float)std::clamp(dt, 0.0, 0.1);
  float k = G.init ? 1 - std::exp(-12 * fdt) : 1.0f;
  float reach = std::max(0.3f, sk.height * s * 1.5f);
  // the ground's height under a model-space point (m along up; 0 = on it), from a ray or the plane of the last one
  auto groundBelow = [&](BodyGround::Joint& J, vec3 pm, float& h) {
    dvec3 w = xf.toWorld(dvec3(pm * s3));
    J.age += fdt;
    double reuse = J.phys ? 0.06 : 0.2;
    if (!(glm::length2(w - J.rayBase) < reuse * reuse && J.age < (J.phys ? 0.12f : 0.35f))) {
      dvec3 hit, n;
      J.hit = animGroundRay(sc, frame, w + W * (double)reach, -W, reach * 2.5, hit, n, true, &J.phys);
      if (J.hit) J.point = hit, J.normal = glm::normalize(n);
      J.rayBase = w, J.age = 0;
    }
    if (!J.hit) return false;
    double dn = glm::dot(W, J.normal);
    double t = std::abs(dn) > 0.2 ? glm::dot(w - J.point, J.normal) / dn : glm::dot(w - J.point, W);   // along up, to the plane
    h = (float)t;
    return true;
  };
  // the clip's own heights over its flat ground (it may lift the head): kept over the real ground
  std::vector<float> hf(G.fwd.size()), hb(G.back.size());
  for (size_t i = 0; i < G.fwd.size(); i++) hf[i] = glm::dot(vec3(g[G.fwd[i]][3]), upM) * s;
  for (size_t i = 0; i < G.back.size(); i++) hb[i] = glm::dot(vec3(g[G.back[i]][3]), upM) * s;
  // 1. the pelvis onto its ground
  int pel = G.fwd[0];
  float h = 0;
  if (groundBelow(G.fj[0], vec3(g[pel][3]), h)) {
    float need = hf[0] - h;
    G.fj[0].need += (need - G.fj[0].need) * k;
    int par = sk.parent[pel];
    mat3 PL = par >= 0 ? mat3(g[par]) : mat3(1);
    p.t[pel] += glm::inverse(PL) * (upM * (G.fj[0].need / s));
    animPoseGlobals(sk, p, g);
  }
  // 2. out along both chains: each bone turns so the next joint sits at its height over the ground
  auto chain = [&](const std::vector<int>& nodes, std::vector<BodyGround::Joint>& js, const std::vector<float>& ha, size_t first) {
    for (size_t i = first; i + 1 < nodes.size(); i++) {
      int b = nodes[i], c = nodes[i + 1];
      vec3 pb = vec3(g[b][3]), pc = vec3(g[c][3]);
      float hc = 0;
      if (!groundBelow(js[i + 1], pc, hc)) continue;
      float need = ha[i + 1] - hc;
      js[i + 1].need += (need - js[i + 1].need) * k;
      vec3 tc = pc + upM * (js[i + 1].need / s);
      if (glm::length2(pc - pb) < 1e-10f || glm::length2(tc - pb) < 1e-10f) continue;
      quat q = groundLimit(fromToQ(pc - pb, tc - pb), 0.9f);
      groundSetGlobalRot(sk, p, g, b, q * rotOf(g[b]));
      animPoseGlobals(sk, p, g);
    }
  };
  chain(G.fwd, G.fj, hf, 0);
  chain(G.back, G.bj, hb, 1);   // (the pelvis was turned for the front: the tail bends from its first joint)
  G.init = true;
  g_poseNs.fetch_add((u64)((nowSeconds() - t0) * 1e9));
}
}  // namespace

double lifeTakePoseMs() { return g_poseNs.exchange(0) * 1e-6; }
void lifeRegisterAnim() {
  animAddPoseLayer("Creature", creaturePoseLayer);
  animAddPoseLayer("Creature", serpentGroundLayer);   // (polishA) serpents follow the ground along their length
}

}  // namespace kosmos
