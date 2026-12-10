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

double lifeTakePoseMs() { return g_poseNs.exchange(0) * 1e-6; }
void lifeRegisterAnim() { animAddPoseLayer("Creature", creaturePoseLayer); }

}  // namespace kosmos
