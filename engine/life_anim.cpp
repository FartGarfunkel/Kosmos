// life_anim.cpp: the Creature pose layer (anim.h procedural pose layers): what baked clips cannot know.
//  - Spring chains: tails, ears and antennae (CreatureSpecies::springs) trail behind the body's real motion. Each
//    bone's tip is a verlet point in world space pulled toward where the animation puts it, kept at the bone's
//    length, and the bone turns to point at it (the same idea as Godot's SpringBoneSimulator3D; written small here:
//    a shared SpringBones component can take these chains over by name).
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
quat fromTo(vec3 a, vec3 b) {
  a = glm::normalize(a), b = glm::normalize(b);
  float d = glm::dot(a, b);
  if (d > 0.99999f) return quat(1, 0, 0, 0);
  if (d < -0.9999f) {
    vec3 ax = glm::cross(a, std::abs(a.x) < 0.9f ? vec3(1, 0, 0) : vec3(0, 1, 0));
    return glm::angleAxis(float(PI), glm::normalize(ax));
  }
  vec3 c = glm::cross(a, b);
  return glm::normalize(quat(1 + d, c.x, c.y, c.z));
}
quat clampAngle(quat q, float maxA) {
  q = glm::normalize(q);
  if (q.w < 0) q = -q;
  float ang = 2 * std::acos(std::clamp(q.w, -1.0f, 1.0f));
  if (ang <= maxA || ang < 1e-6f) return q;
  vec3 ax = vec3(q.x, q.y, q.z) / std::sin(ang * 0.5f);
  return glm::angleAxis(maxA, glm::normalize(ax));
}
quat globalRot(const std::vector<mat4>& g, int n) { return rotOf(g[n]); }
// set node n's rotation so its global rotation becomes R (parent's global from g)
void setGlobal(const AnimSkeleton& sk, Pose& p, const std::vector<mat4>& g, int n, quat R) {
  int par = sk.parent[n];
  quat PR = par >= 0 ? rotOf(g[par]) : quat(1, 0, 0, 0);
  p.r[n] = glm::normalize(glm::inverse(PR) * R);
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
  // springs
  if (near && !dead && fdt > 0) {
    dvec3 grav = -glm::normalize(animUpAt(sc, e, xf));
    for (auto& ch : ps.chains) {
      size_t n = ch.nodes.size();
      if (ch.cur.size() != n) ch.cur.assign(n, dvec3(0)), ch.prev.assign(n, dvec3(0)), ch.init = false;
      for (size_t i = 0; i < n; i++) {
        int b = ch.nodes[i];
        int child = -1;
        for (int k = 0; k < sk.n; k++)
          if (sk.parent[k] == b) {
            child = k;
            break;
          }
        vec3 head = vec3(g[b][3]);
        vec3 tipM = child >= 0 ? vec3(g[child][3]) : head + globalRot(g, b) * (vec3(m.nodes[b].t) * 0.8f);
        if (glm::length2(tipM - head) < 1e-10f) continue;
        dvec3 headW = xf.toWorld(dvec3(head * e.scale)), animTipW = xf.toWorld(dvec3(tipM * e.scale));
        double len = glm::distance(headW, animTipW);
        if (!ch.init || glm::distance(ch.cur[i], animTipW) > len * 4 + 1.0) ch.cur[i] = ch.prev[i] = animTipW;
        dvec3 vel = (ch.cur[i] - ch.prev[i]) * 0.72;   // drag
        dvec3 next = ch.cur[i] + vel + (animTipW - ch.cur[i]) * (double)std::min(1.0f, 9.0f * fdt) + grav * (double)(0.6f * fdt * fdt);
        dvec3 dir = next - headW;
        next = glm::length(dir) > 1e-9 ? headW + glm::normalize(dir) * len : animTipW;
        ch.prev[i] = ch.cur[i];
        ch.cur[i] = next;
        vec3 fromW = vec3(glm::normalize(animTipW - headW)), toW = vec3(glm::normalize(next - headW));
        quat inv = quat(glm::inverse(xf.rot));
        quat dM = clampAngle(inv * fromTo(fromW, toW) * glm::inverse(inv), 1.0f);
        setGlobal(sk, p, g, b, dM * globalRot(g, b));
        animPoseGlobals(sk, p, g);
      }
      ch.init = true;
    }
  } else
    for (auto& ch : ps.chains) ch.init = false;
  (void)s;
  g_poseNs.fetch_add((u64)((nowSeconds() - t0) * 1e9));
}

}  // namespace

double lifeTakePoseMs() { return g_poseNs.exchange(0) * 1e-6; }
void lifeRegisterAnim() { animAddPoseLayer("Creature", creaturePoseLayer); }

}  // namespace kosmos
