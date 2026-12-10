// anim_ragdoll.cpp: the Ragdoll component. Built from the skeleton when it activates:
//  - parts: skin joints whose vertices span at least `minBone` of the model's height get a capsule fitted to those
//    vertices (smaller joints' vertices join their parent's part);
//  - joints: swing-twist at each part's joint, centred on the average relative pose seen in the model's clips, with
//    the clips' range of motion (+ `limitMargin`) as limits (knees bend the way the animations bend them);
//  - the starting pose is the pose on screen, and each part starts with the velocity it had (last two frames).
// While active the pose comes from the bodies; turning it off blends back to the animation over `blendBack`.
// Powered and partial ragdolls (and hit reactions, which are both for a moment): the parts are pulled toward the
// animated pose by a velocity drive (Physics::ragdollDrive, strength per part), parts outside `simulate` follow the
// animation exactly, and the local pose blends between the two, so IK and pose layers still run on top. They use the
// Debris layer (they hit the world, not their own character capsule) and never move the entity.
#include "anim_internal.h"
#include "kits.h"

#include <algorithm>

namespace kosmos {

struct RagdollRt {
  enum class St : u8 { Off, Active, Blending };
  enum class Mode : u8 { Full, Powered, Hit };
  St st = St::Off;
  Mode mode = Mode::Full;
  std::vector<float> strength;   // per part: how hard it follows the animation (0 limp .. 1 as animated)
  std::vector<u8> simNode;       // per node: 1 = from physics, 0 = as animated (partial)
  bool partial = false;
  std::vector<mat4> animG;       // the animated pose's globals (model space) from the last late pass: drive targets
  bool haveAnimG = false;
  float hitT = 0, hitDur = 0.6f, w = 1;   // hit reactions: time in, length, physics' share of the pose
  bool hitPending = false;
  dvec3 hitPoint{0};
  vec3 hitImpulse{0};
  float hitSecs = -1;
  RagdollId id = NO_RAGDOLL;
  u32 gen = 0, frame = 0;
  float blendT = 0, blendDur = 0.6f;
  vec3 impulse{0};
  bool impulsePending = false;
  float blendOverride = -1;
  struct Part {
    int node = -1, parent = -1;
    vec3 offT{0};        // capsule centre in the joint's frame (joint units)
    quat offR{1, 0, 0, 0};
    float js = 1;        // the joint's rest scale
    float radius = 0, half = 0, mass = 0;
  };
  std::vector<Part> parts;
  std::vector<int> partOf;   // node -> part (-1)
  Pose frozen, from;         // local pose when it activated / when it ended
  std::vector<mat4> hist;    // globals two frames back (velocities)
  WorldXf histXf, lastXf;
  float lastDt = 0;
  bool haveHist = false;
  std::vector<dvec3> bp;
  std::vector<dquat> br;
  u32 charOwner = 0;
  vec3 scale{1};
  bool warned = false;
  float waited = 0;          // seconds spent waiting for ground colliders before starting
};

static int g_activeRagdolls = 0;
int ragdollActiveCount() { return g_activeRagdolls; }

static u32 frameOfEntity(const Scene& sc, const Entity& e) { return animFrameOf(sc, e); }
static Character* characterOf(const Entity& e, u32& owner) {
  owner = e.id;
  if (Character* c = engine().character(e.id, false)) return c;
  owner = e.parent;
  return e.parent ? engine().character(e.parent, false) : nullptr;
}

// ---- building -------------------------------------------------------------------------------------------------------
static quat basisQ(vec3 x, vec3 y) {   // rotation whose X and Y axes are these (y made perpendicular)
  x = glm::normalize(x);
  y = glm::normalize(y - x * glm::dot(x, y));
  return glm::normalize(glm::quat_cast(mat3(x, y, glm::cross(x, y))));
}
static vec3 anyPerp(vec3 v) {
  vec3 a = std::abs(v.x) < 0.9f ? vec3(1, 0, 0) : vec3(0, 1, 0);
  return glm::normalize(glm::cross(v, a));
}

static bool buildParts(RagdollRt& rt, const Ragdoll& rc, const AnimSkeleton& sk, const Model& m) {
  rt.parts.clear();
  rt.partOf.assign(sk.n, -1);
  if (m.skins.empty() || m.skins[0].boundsCount.size() != m.skins[0].joints.size()) return false;
  const Skin& skin = m.skins[0];
  std::vector<int> jointOfNode(sk.n, -1);
  for (size_t j = 0; j < skin.joints.size(); j++)
    if (skin.joints[j] >= 0 && skin.joints[j] < sk.n) jointOfNode[skin.joints[j]] = (int)j;
  float minLen = std::max(rc.minBone, 0.0f) * sk.height;
  std::vector<vec3> bmin(sk.n, vec3(1e30f)), bmax(sk.n, vec3(-1e30f));
  auto restScale = [&](int nd) { return glm::length(vec3(sk.rest[nd][0])); };
  for (int nd : sk.order) {
    int j = jointOfNode[nd];
    if (j < 0 || skin.boundsCount[j] <= 0) continue;
    vec3 ext = skin.boundsMax[j] - skin.boundsMin[j];
    float size = std::max(ext.x, std::max(ext.y, ext.z)) * restScale(nd);
    int parentPart = -1;
    for (int a = sk.parent[nd]; a >= 0 && parentPart < 0; a = sk.parent[a]) parentPart = rt.partOf[a];
    if (size >= minLen && rt.parts.size() < 64) {
      RagdollRt::Part p;
      p.node = nd;
      p.parent = rt.parts.empty() ? -1 : (parentPart >= 0 ? parentPart : 0);
      p.js = restScale(nd);
      rt.partOf[nd] = (int)rt.parts.size();
      rt.parts.push_back(p);
      bmin[nd] = skin.boundsMin[j], bmax[nd] = skin.boundsMax[j];
    } else if (parentPart >= 0) {   // too small: its vertices join the part above
      int pn = rt.parts[parentPart].node;
      mat4 M = skin.inverseBind[jointOfNode[pn]] * glm::inverse(skin.inverseBind[j]);   // its bind frame -> the part's
      for (int c = 0; c < 8; c++) {
        vec3 q((c & 1) ? skin.boundsMax[j].x : skin.boundsMin[j].x, (c & 2) ? skin.boundsMax[j].y : skin.boundsMin[j].y,
               (c & 4) ? skin.boundsMax[j].z : skin.boundsMin[j].z);
        vec3 w = vec3(M * vec4(q, 1));
        bmin[pn] = glm::min(bmin[pn], w), bmax[pn] = glm::max(bmax[pn], w);
      }
    }
  }
  if (rt.parts.empty()) return false;
  for (auto& p : rt.parts) {   // capsule along the box's longest side
    vec3 lo = bmin[p.node], hi = bmax[p.node], c = (lo + hi) * 0.5f, e = hi - lo;
    int ax = e.x >= e.y && e.x >= e.z ? 0 : (e.y >= e.z ? 1 : 2);
    float r = (e[(ax + 1) % 3] + e[(ax + 2) % 3]) * 0.25f * std::max(rc.thickness, 0.05f);
    r = std::min(r, e[ax] * 0.5f);
    vec3 axis(0);
    axis[ax] = 1;
    p.offT = c;
    p.offR = fromToQ(vec3(0, 1, 0), axis);
    p.radius = std::max(r, 1e-4f);
    p.half = std::max(e[ax] * 0.5f - r, 1e-4f);
  }
  return true;
}

// part transform (model space) from a joint global
static void partXf(const RagdollRt::Part& p, const mat4& G, vec3& pos, quat& rot) {
  pos = vec3(G * vec4(p.offT, 1));
  rot = glm::normalize(rotOf(G) * p.offR);
}

static void sampleGlobals(const AnimSkeleton& sk, const Model& m, std::vector<std::vector<mat4>>& out) {
  Pose p;
  std::vector<mat4> g;
  for (auto& c : m.clips) {
    int n = std::clamp((int)(c.duration * 12), 2, 48);
    for (int i = 0; i < n; i++) {
      restPose(m, p);
      sampleClip(c, c.duration * (float)i / (float)(n - 1), p);
      animGlobals(sk, p, g);
      out.push_back(g);
    }
  }
}

// per part: how hard it follows the animation, and which nodes come from physics (partial ragdolls)
static void partStrengths(RagdollRt& rt, const Ragdoll& rc, const AnimSkeleton& sk, RagdollRt::Mode mode, int hitPart) {
  size_t np = rt.parts.size();
  rt.simNode.assign(sk.n, 1);
  rt.partial = false;
  if (!rc.simulate.empty()) {   // only these bones (and what hangs below them) simulate
    std::vector<u8> mask(sk.n, 0);
    std::string cur;
    auto flush = [&] {
      int b = cur.empty() ? -1 : sk.find(cur);
      if (b >= 0)
        for (int i = sk.pos[b]; i < sk.end[sk.pos[b]]; i++) mask[sk.order[i]] = 1;
      cur.clear();
    };
    for (char c : rc.simulate + " ") {
      if (c == ' ' || c == ',' || c == ';') flush();
      else cur += c;
    }
    if (std::find(mask.begin(), mask.end(), 1) != mask.end()) rt.simNode = mask, rt.partial = true;
  }
  // hops between parts (hit reactions: the struck part gives way, its neighbours less, the rest holds)
  std::vector<int> hops(np, 1000);
  if (hitPart >= 0 && hitPart < (int)np) {
    hops[hitPart] = 0;
    for (int pass = 0; pass < 8; pass++)
      for (size_t i = 0; i < np; i++) {
        int p = rt.parts[i].parent;
        if (p < 0) continue;
        hops[i] = std::min(hops[i], hops[p] + 1);
        hops[p] = std::min(hops[p], hops[i] + 1);
      }
  }
  rt.strength.assign(np, 0.0f);
  for (size_t i = 0; i < np; i++) {
    bool sim = rt.simNode[rt.parts[i].node] != 0;
    float s = 0;
    if (mode == RagdollRt::Mode::Powered) s = i == 0 ? 1.0f : std::clamp(rc.strength, 0.0f, 1.0f);
    else if (mode == RagdollRt::Mode::Hit) s = i == 0 ? 1.0f : hops[i] == 0 ? 0.03f : hops[i] == 1 ? 0.25f : hops[i] == 2 ? 0.55f : 0.85f;
    if (!sim) s = 1;   // partial: outside the simulated bones the parts follow the animation
    rt.strength[i] = s;
  }
}

static bool activate(RagdollRt& rt, Ragdoll& rc, AnimInstance& in, Animator& an, const Model& m, Entity& e, RagdollRt::Mode mode, int* hitPart = nullptr) {
  Scene& sc = engine().scene;
  const AnimSkeleton& sk = in.sk;
  if (!sc.playing || !physics().ready()) {
    if (!rt.warned) KWARN("ragdoll on %s: needs play mode (physics)", e.name.c_str());
    rt.warned = true;
    return false;
  }
  u32 frame = frameOfEntity(sc, e);
  if (frame != sc.activeFrame) {
    if (!rt.warned) KWARN("ragdoll on %s: it is not in the physics frame (the player's planet)", e.name.c_str());
    rt.warned = true;
    return false;
  }
  if (mode != RagdollRt::Mode::Hit) {   // terrain colliders exist only near players and moving bodies: ask for them here and wait until they are in
    WorldXf fx0 = sc.world(frame), xf0 = sc.world(&e);
    dvec3 up = animUpAt(sc, e, xf0), hit, n;
    bool phys = false;
    bool ground = animGroundRay(sc, frame, xf0.pos + up * 1.0, -up, 4.0, hit, n, true, &phys);
    if (ground && !phys && rt.waited < 2.0f) {
      sc.physicsViewers.push_back({frame, fx0.toLocal(xf0.pos)});
      rt.waited += std::max(engine().dt, 1e-3);
      return false;
    }
    rt.waited = 0;
  }
  if (an.nodes.size() != (size_t)sk.n || !buildParts(rt, rc, sk, m)) {
    if (!rt.warned) KWARN("ragdoll on %s: the model has no skinned skeleton to build from", e.name.c_str());
    rt.warned = true;
    return false;
  }
  WorldXf fx = sc.world(frame), xf = sc.world(&e);
  dquat fri = glm::inverse(fx.rot);
  vec3 s3 = e.scale;
  float s = (std::abs(s3.x) + std::abs(s3.y) + std::abs(s3.z)) / 3;
  rt.scale = s3;
  const std::vector<mat4>& G = an.nodes;   // the pose on screen
  // relative rotations seen in the clips (and now): joint limits
  std::vector<std::vector<mat4>> samples;
  samples.push_back(G);
  sampleGlobals(sk, m, samples);
  float margin = (float)std::max(rc.limitMargin, 0.0);
  RagdollDesc d;
  d.density = rc.density;
  d.friction = rc.friction;
  d.user = e.id;
  d.layer = mode == RagdollRt::Mode::Full ? PhysLayer::Dynamic : PhysLayer::Debris;   // powered / hit: not against its own character
  auto capVolume = [](float r, float h) { return 3.14159f * r * r * (2 * h) + 4.18879f * r * r * r; };
  if (rc.totalMass > 0) {   // a total mass: the density that gives it
    float vol = 0;
    for (auto& P : rt.parts) vol += capVolume(P.radius * P.js * s, P.half * P.js * s);
    if (vol > 1e-9f) d.density = rc.totalMass / vol;
  }
  float dtv = std::max(rt.lastDt, 1e-3f);
  int nearest = -1;
  double nearestD = 1e30;
  for (size_t i = 0; i < rt.parts.size(); i++) {
    RagdollRt::Part& P = rt.parts[i];
    RagdollPartDesc pd;
    pd.parent = P.parent;
    float js = P.js * s;
    pd.radius = P.radius * js;
    pd.halfHeight = P.half * js;
    vec3 pm;
    quat rm;
    partXf(P, G[P.node], pm, rm);
    dvec3 pw = xf.toWorld(dvec3(pm * s3));
    dquat rw = xf.rot * dquat(rm);
    pd.pos = fx.toLocal(pw);
    pd.rot = glm::normalize(fri * rw);
    P.mass = d.density * capVolume(pd.radius, pd.halfHeight);
    if (double dd = glm::distance(pw, rt.hitPoint); dd < nearestD) nearestD = dd, nearest = (int)i;
    if (rt.haveHist && rt.hist.size() == G.size()) {   // momentum: where this part was a frame earlier
      vec3 pm0;
      quat rm0;
      partXf(P, rt.hist[P.node], pm0, rm0);
      dvec3 pw0 = rt.histXf.toWorld(dvec3(pm0 * s3));
      dquat rw0 = rt.histXf.rot * dquat(rm0);
      pd.velocity = vec3(fri * (pw - pw0)) / dtv;
      dquat dq = glm::normalize(rw * glm::inverse(rw0));
      if (dq.w < 0) dq = -dq;
      double ang = 2 * std::acos(std::clamp(dq.w, -1.0, 1.0));
      if (ang > 1e-5) pd.angularVelocity = vec3(fri * (glm::normalize(dvec3(dq.x, dq.y, dq.z)) * (ang / dtv)));
      if (glm::length(pd.velocity) > 30) pd.velocity = glm::normalize(pd.velocity) * 30.0f;
      if (glm::length(pd.angularVelocity) > 30) pd.angularVelocity = glm::normalize(pd.angularVelocity) * 30.0f;
    }
    if (P.parent >= 0) {
      const RagdollRt::Part& Q = rt.parts[P.parent];
      vec3 qm;
      quat qr;
      partXf(Q, G[Q.node], qm, qr);
      vec3 pivot = vec3(G[P.node][3]);   // the joint, model space
      // pivots in each part's frame, metres
      pd.pivotSelf = glm::inverse(rm) * ((pivot - pm) * s3);
      pd.pivotParent = glm::inverse(qr) * ((pivot - qm) * s3);
      // twist axis: along the part, away from the joint
      vec3 tw(0, 1, 0);
      if (glm::dot(rm * tw, pm - pivot) < 0) tw = -tw;
      quat frameSelf = basisQ(tw, anyPerp(tw));
      // relative rotations (parent part -> this part) over the samples
      std::vector<quat> rel;
      rel.reserve(samples.size());
      for (auto& sg : samples) {
        vec3 a, b;
        quat ra, rb;
        partXf(Q, sg[Q.node], a, ra);
        partXf(P, sg[P.node], b, rb);
        rel.push_back(glm::normalize(glm::inverse(ra) * rb));
      }
      quat mean(0, 0, 0, 0);
      for (auto q : rel) mean = mean + (glm::dot(mean, q) < 0 ? -q : q);
      mean = glm::length(mean) > 1e-6f ? glm::normalize(mean) : rel[0];
      quat frameParent = glm::normalize(mean * frameSelf);
      float swing = 0, tmin = 0, tmax = 0;
      for (auto q : rel) {
        quat D = glm::normalize(glm::inverse(frameParent) * q * frameSelf);
        if (D.w < 0) D = -D;
        vec3 x = D * vec3(1, 0, 0);
        swing = std::max(swing, std::acos(std::clamp(x.x, -1.0f, 1.0f)));
        quat sw = fromToQ(vec3(1, 0, 0), x);
        quat twq = glm::inverse(sw) * D;   // what is left is a turn about X
        float t = 2 * std::atan2(twq.x, twq.w);
        while (t > 3.14159f) t -= 6.28318f;
        while (t < -3.14159f) t += 6.28318f;
        tmin = std::min(tmin, t), tmax = std::max(tmax, t);
      }
      pd.frameSelf = frameSelf;
      pd.frameParent = frameParent;
      pd.swing = std::clamp(swing + margin, 0.2f, 2.6f);
      pd.twistMin = std::clamp(tmin - margin, -3.0f, -0.1f);
      pd.twistMax = std::clamp(tmax + margin, 0.1f, 3.0f);
      pd.jointFriction = rc.jointFriction * P.mass;
    }
    d.parts.push_back(pd);
  }
  rt.id = physics().addRagdoll(d);
  if (rt.id == NO_RAGDOLL) {
    KWARN("ragdoll on %s: physics refused it", e.name.c_str());
    return false;
  }
  rt.gen = physics().generation();
  rt.frame = frame;
  rt.frozen = an.pose;
  rt.st = RagdollRt::St::Active;
  rt.mode = mode;
  rt.warned = false;
  rt.w = 1;
  rt.haveAnimG = false;
  if (hitPart) *hitPart = nearest;
  partStrengths(rt, rc, sk, mode, mode == RagdollRt::Mode::Hit ? nearest : -1);
  u32 owner = 0;
  if (mode == RagdollRt::Mode::Full && !rt.partial)
    if (Character* ch = characterOf(e, owner)) {   // limp: the controller lets go
      ch->setEnabled(false);
      rt.charOwner = owner;
    }
  if (rt.impulsePending) physics().ragdollImpulse(rt.id, -1, rt.impulse);
  rt.impulsePending = false;
  static const char* mn[] = {"", " (powered)", " (hit reaction)"};
  if (mode != RagdollRt::Mode::Hit) KLOG("ragdoll on %s: %d parts%s%s", e.name.c_str(), (int)rt.parts.size(), mn[(int)mode], rt.partial ? " (partial)" : "");
  return true;
}
// a limp ragdoll that moves the entity (followRoot): what movers (NavAgents, root motion, controllers) give way to
static bool limp(const RagdollRt& rt) { return rt.st == RagdollRt::St::Active && rt.mode == RagdollRt::Mode::Full && !rt.partial; }

static void deactivate(RagdollRt& rt, Ragdoll& rc, AnimInstance& in, Animator& an, Entity& e) {
  const AnimSkeleton& sk = in.sk;
  if (an.nodes.size() == (size_t)sk.n) {   // the pose it lies in, as local transforms: blend from there
    restPose(*sk.model, rt.from);
    for (int nd = 0; nd < sk.n; nd++) {
      int par = sk.parent[nd];
      mat4 L = par >= 0 ? glm::inverse(an.nodes[par]) * an.nodes[nd] : an.nodes[nd];
      rt.from.t[nd] = vec3(L[3]);
      rt.from.s[nd] = vec3(glm::length(vec3(L[0])), glm::length(vec3(L[1])), glm::length(vec3(L[2])));
      rt.from.r[nd] = rotOf(L);
    }
  }
  if (rt.id != NO_RAGDOLL) physics().removeRagdoll(rt.id);
  rt.id = NO_RAGDOLL;
  float bb = rt.blendOverride >= 0 ? rt.blendOverride : rc.blendBack;
  rt.blendOverride = -1;
  rt.st = bb > 0 && rt.from.t.size() == (size_t)sk.n ? RagdollRt::St::Blending : RagdollRt::St::Off;
  rt.blendT = 0;
  rt.blendDur = bb;
  if (rt.charOwner) {
    Scene& sc = engine().scene;
    u32 owner = 0;
    if (Character* ch = characterOf(e, owner); ch && owner == rt.charOwner) {
      if (owner == e.id) {
        WorldXf xf = sc.world(&e), fx = sc.world(frameOfEntity(sc, e));
        dvec3 up = animUpAt(sc, e, xf);
        ch->setPosition(fx.toLocal(xf.pos + up * (double)(ch->height * 0.5f + 0.05f)));
      }
      ch->setVelocity(vec3(0));
      ch->setEnabled(true);
    }
    rt.charOwner = 0;
  }
}

// the entity follows its ragdoll (so it stands up where it fell and stays in view)
static void follow(RagdollRt& rt, AnimInstance& in, Entity& e) {
  Scene& sc = engine().scene;
  if (e.parent != rt.frame || !physics().ragdollPose(rt.id, rt.bp, rt.br) || rt.bp.empty()) return;
  const RagdollRt::Part& R = rt.parts[0];
  WorldXf fx = sc.world(rt.frame);
  dvec3 rootW = fx.toWorld(rt.bp[0]);
  dvec3 up = animUpAt(sc, e, WorldXf{rootW, fx.rot});
  dvec3 hit, n;
  dvec3 ground = rootW - up * (double)(R.radius * R.js * glm::length(rt.scale) / 1.732f);
  if (animGroundRay(sc, rt.frame, rootW + up * 0.1, -up, 3.0, hit, n)) ground = hit;
  // facing: the root joint's forward (+Z of the model at rest) laid flat
  quat jr = glm::normalize(quat(rt.br[0]) * glm::inverse(R.offR));   // the root joint, frame space
  vec3 fwdJ = glm::inverse(rotOf(in.sk.rest[R.node])) * vec3(0, 0, 1);
  dvec3 f = fx.rot * dvec3(jr * fwdJ);
  f -= up * glm::dot(f, up);
  dquat rotW = sc.world(&e).rot;
  if (glm::length(f) > 0.3) {
    f = glm::normalize(f);
    rotW = glm::quat_cast(dmat3(glm::cross(up, f), up, f));
  }
  e.pos = fx.toLocal(ground);
  e.rot = glm::normalize(glm::inverse(fx.rot) * rotW);
}

// powered parts toward the animated pose (the last late pass's), frame space
static void drive(RagdollRt& rt, Scene& sc, Entity& e, float dt) {
  if (!rt.haveAnimG || rt.animG.empty() || dt <= 0) return;
  WorldXf fx = sc.world(rt.frame), xf = sc.world(&e);
  dquat fri = glm::inverse(fx.rot);
  vec3 s3 = rt.scale;
  std::vector<dvec3> pos(rt.parts.size());
  std::vector<dquat> rot(rt.parts.size());
  for (size_t i = 0; i < rt.parts.size(); i++) {
    vec3 pm;
    quat rm;
    partXf(rt.parts[i], rt.animG[rt.parts[i].node], pm, rm);
    pos[i] = fx.toLocal(xf.toWorld(dvec3(pm * s3)));
    rot[i] = glm::normalize(fri * xf.rot * dquat(rm));
  }
  physics().ragdollDrive(rt.id, pos, rot, rt.strength, dt);
}
static int nearestPart(RagdollRt& rt, Scene& sc, dvec3 worldPoint) {
  if (!physics().ragdollPose(rt.id, rt.bp, rt.br) || rt.bp.empty()) return 0;
  WorldXf fx = sc.world(rt.frame);
  int best = 0;
  double bd = 1e30;
  for (size_t i = 0; i < rt.bp.size(); i++)
    if (double d = glm::distance(fx.toWorld(rt.bp[i]), worldPoint); d < bd) bd = d, best = (int)i;
  return best;
}

// the struck part gets the hit's velocity (whatever it weighs)
static void kick(RagdollRt& rt, int part) {
  if (part < 0) return;
  float m = physics().mass(physics().ragdollBody(rt.id, part));
  physics().ragdollImpulse(rt.id, part, rt.hitImpulse * std::max(m, 0.01f));
}

void ragdollFrame(Scene& sc, double dt) {
  int active = 0;
  for (auto& [id, ep] : sc.entities()) {
    Entity& e = *ep;
    Ragdoll* rc = e.get<Ragdoll>();
    if (!rc) continue;
    if (!rc->rt) rc->rt = std::make_shared<RagdollRt>();
    RagdollRt& rt = *rc->rt;
    if (rt.st == RagdollRt::St::Active && (rt.gen != physics().generation() || !physics().ragdollExists(rt.id))) {
      rt.st = RagdollRt::St::Off;   // physics was cleared (play/stop)
      rt.id = NO_RAGDOLL;
      rt.charOwner = 0;
    }
    Animator* an = e.get<Animator>();
    const Model* m = an ? animModel(e) : nullptr;
    if (!an || !m || !e.enabled) continue;
    AnimInstance& in = animInstance(*an);
    if (in.sk.model != m || in.sk.version != m->version) continue;   // bound by the pass first
    const Health* hp = e.get<Health>();
    bool dead = hp && hp->dead;
    RagdollRt::Mode want = rc->powered && !dead ? RagdollRt::Mode::Powered : RagdollRt::Mode::Full;   // the dead go limp
    if (rc->active && rt.st == RagdollRt::St::Active && rt.mode != want) {   // a hit reaction (or power) turns into what is asked now
      rt.mode = want;
      partStrengths(rt, *rc, in.sk, want, -1);
      rt.w = 1;
      u32 owner = 0;
      if (want == RagdollRt::Mode::Full && !rt.partial && !rt.charOwner)
        if (Character* ch = characterOf(e, owner)) ch->setEnabled(false), rt.charOwner = owner;
    }
    if (rc->active && rt.st != RagdollRt::St::Active) {
      activate(rt, *rc, in, *an, *m, e, want);
    } else if (!rc->active && rt.st == RagdollRt::St::Active && rt.mode != RagdollRt::Mode::Hit) {
      deactivate(rt, *rc, in, *an, e);
    }
    if (rt.hitPending) {   // a hit reaction: start one, or push the ragdoll that is already there
      rt.hitPending = false;
      if (rt.st != RagdollRt::St::Active) {
        int part = -1;
        if (!dead && activate(rt, *rc, in, *an, *m, e, RagdollRt::Mode::Hit, &part)) {
          rt.hitT = 0;
          rt.hitDur = rt.hitSecs > 0 ? rt.hitSecs : std::max(0.1f, rc->hitTime);
          kick(rt, part);
        }
      } else {
        int part = nearestPart(rt, sc, rt.hitPoint);
        if (rt.mode == RagdollRt::Mode::Hit) {   // hit again: the reaction goes on, now from this part
          rt.hitT = std::min(rt.hitT, 0.1f * rt.hitDur);
          partStrengths(rt, *rc, in.sk, RagdollRt::Mode::Hit, part);
        }
        kick(rt, part);
      }
    }
    if (rt.st == RagdollRt::St::Active) {
      if (rt.mode == RagdollRt::Mode::Hit) {   // in fast, hold, out over the second half; then gone
        rt.hitT += (float)dt;
        rt.w = std::min(1.0f, rt.hitT / 0.05f) * (1 - glm::smoothstep(0.5f * rt.hitDur, rt.hitDur, rt.hitT));
        if (rt.hitT >= rt.hitDur) {
          physics().removeRagdoll(rt.id);
          rt.id = NO_RAGDOLL;
          rt.st = RagdollRt::St::Off;
          rt.haveHist = false;
          continue;
        }
      }
      if (rt.mode != RagdollRt::Mode::Hit) active++;
      if (rt.frame == sc.activeFrame && physics().ragdollPose(rt.id, rt.bp, rt.br) && !rt.bp.empty())
        sc.physicsViewers.push_back({rt.frame, rt.bp[0]});   // terrain colliders round it while it is down
      if (rt.impulsePending) physics().ragdollImpulse(rt.id, -1, rt.impulse), rt.impulsePending = false;
      if (rt.mode != RagdollRt::Mode::Full || rt.partial) drive(rt, sc, e, (float)dt);
      if (rc->followRoot && limp(rt)) follow(rt, in, e);
    }
    if (!rc->active) rt.warned = false;
  }
  g_activeRagdolls = active;
}

// late pass (worker threads): the pose from the bodies, or blending back from where it lay
bool ragdollPose(AnimInstance& in, Animator& an, const Model&, Entity& e, const WorldXf& xf, double dt) {
  Ragdoll* rc = e.get<Ragdoll>();
  if (!rc || !rc->rt) return false;
  RagdollRt& rt = *rc->rt;
  const AnimSkeleton& sk = in.sk;
  if (rt.st == RagdollRt::St::Off) {   // remember the last two poses (velocities when it starts)
    rt.haveHist = an.nodes.size() == (size_t)sk.n && rt.lastDt > 0;
    rt.hist = an.nodes;
    rt.histXf = rt.lastXf;
    rt.lastXf = xf;
    rt.lastDt = (float)dt;
    return false;
  }
  if (rt.st == RagdollRt::St::Blending) {
    rt.blendT += (float)dt / std::max(rt.blendDur, 1e-3f);
    float w = glm::smoothstep(0.0f, 1.0f, std::min(rt.blendT, 1.0f));
    Pose& p = in.final;
    for (size_t k = 0; k < p.t.size() && k < rt.from.t.size(); k++) {
      p.t[k] = glm::mix(rt.from.t[k], p.t[k], w);
      p.s[k] = glm::mix(rt.from.s[k], p.s[k], w);
      p.r[k] = glm::slerp(rt.from.r[k], p.r[k], w);
    }
    if (rt.blendT >= 1) rt.st = RagdollRt::St::Off;
    rt.lastXf = xf;
    rt.lastDt = (float)dt;
    return false;
  }
  std::vector<dvec3> bp;
  std::vector<dquat> br;
  if (!physics().ragdollPose(rt.id, bp, br) || bp.size() != rt.parts.size()) return false;
  bool full = limp(rt);
  Pose& p = in.final;   // (the animated pose here)
  if (!full) animGlobals(sk, p, rt.animG), rt.haveAnimG = true;   // the drive's targets next frame
  WorldXf fx = engine().scene.world(rt.frame);
  dquat xri = glm::inverse(xf.rot);
  vec3 s3 = glm::max(glm::abs(rt.scale), vec3(1e-6f));
  std::vector<mat4> tmpG;
  std::vector<mat4>& G = full ? in.globals : tmpG;
  G.resize(sk.n);
  for (int nd : sk.order) {
    int pi = rt.partOf[nd];
    if (pi >= 0 && pi < (int)bp.size()) {
      const RagdollRt::Part& P = rt.parts[pi];
      vec3 pm = vec3(xri * (fx.toWorld(bp[pi]) - xf.pos)) / s3;
      quat rm = glm::normalize(quat(xri * fx.rot * br[pi]));
      mat4 M = trs(pm, glm::normalize(rm * glm::inverse(P.offR)), vec3(P.js));
      G[nd] = M * glm::translate(mat4(1), -P.offT);
    } else {
      int par = sk.parent[nd];
      const Pose& lp = full ? rt.frozen : p;
      mat4 local = nd < (int)lp.t.size() ? trs(lp.t[nd], lp.r[nd], lp.s[nd]) : mat4(1);
      G[nd] = par >= 0 ? G[par] * local : local;
    }
  }
  rt.lastXf = xf;
  if (full) return true;
  // powered / partial / hit: the physics' local pose where it simulates, blended over the animation by w; IK and the
  // pose layers then run on top (return false)
  float w = std::clamp(rt.w, 0.0f, 1.0f);
  for (int nd : sk.order) {
    if (nd >= (int)rt.simNode.size() || !rt.simNode[nd]) continue;
    int par = sk.parent[nd];
    mat4 L = par >= 0 ? glm::inverse(G[par]) * G[nd] : G[nd];
    vec3 t = vec3(L[3]);
    quat r = rotOf(L);
    if (glm::dot(r, p.r[nd]) < 0) r = -r;
    p.r[nd] = glm::normalize(glm::slerp(p.r[nd], r, w));
    if (par < 0 || rt.partOf[nd] == 0) p.t[nd] = glm::mix(p.t[nd], t, w);   // (joints keep their lengths below the root)
  }
  return false;
}

// ---- component glue and the API -------------------------------------------------------------------------------------
void Ragdoll::onEdited(Scene&, const Field& f) {
  if (f.name != "active" && rt && rt->st == RagdollRt::St::Active) KLOG("ragdoll: shape settings apply the next time it activates");
}
void Ragdoll::onRemove(Scene&) {
  if (!rt) return;
  if (rt->id != NO_RAGDOLL) physics().removeRagdoll(rt->id);
  rt->id = NO_RAGDOLL;
  if (rt->charOwner) {
    if (Character* ch = engine().character(rt->charOwner, false)) ch->setEnabled(true);
    rt->charOwner = 0;
  }
  rt->st = RagdollRt::St::Off;
}

bool animRagdoll(u32 entity, bool on, vec3 impulse, float blendBack) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  if (!e || !e->get<Animator>()) return false;
  Ragdoll* rc = e->get<Ragdoll>();
  if (!rc) rc = sc.add<Ragdoll>(e);
  if (!rc) return false;
  if (!rc->rt) rc->rt = std::make_shared<RagdollRt>();
  rc->active = on;
  if (on && glm::length(impulse) > 0) rc->rt->impulse = impulse, rc->rt->impulsePending = true;
  if (!on && blendBack >= 0) rc->rt->blendOverride = blendBack;
  return true;
}
json animRagdollInfo(u32 entity) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  Ragdoll* rc = e ? e->get<Ragdoll>() : nullptr;
  if (!rc || !rc->rt) return json{{"error", "no ragdoll"}};
  RagdollRt& rt = *rc->rt;
  static const char* st[] = {"off", "active", "blending"};
  json r{{"state", st[(int)rt.st]}, {"id", rt.id}, {"frame", rt.frame}};
  std::vector<dvec3> bp;
  std::vector<dquat> br;
  bool have = rt.id != NO_RAGDOLL && physics().ragdollPose(rt.id, bp, br);
  const Model* m = e->get<Animator>() ? animModel(*e) : nullptr;
  json parts = json::array();
  for (size_t i = 0; i < rt.parts.size(); i++) {
    auto& P = rt.parts[i];
    json pj{{"bone", m && P.node < (int)m->nodes.size() ? m->nodes[P.node].name : std::to_string(P.node)}, {"parent", P.parent},
            {"radius", P.radius * P.js * rt.scale.x}, {"half", P.half * P.js * rt.scale.x}, {"mass", P.mass}};
    if (have && i < bp.size()) {
      BodyId b = physics().ragdollBody(rt.id, (int)i);
      vec3 v = physics().velocity(b);
      pj["pos"] = {bp[i].x, bp[i].y, bp[i].z};
      pj["vel"] = {v.x, v.y, v.z};
      pj["awake"] = physics().isActive(b);
    }
    parts.push_back(pj);
  }
  r["parts"] = parts;
  return r;
}
bool animRagdollActive(u32 entity) {
  Entity* e = engine().scene.get(entity);
  Ragdoll* rc = e ? e->get<Ragdoll>() : nullptr;
  return rc && rc->rt && rc->rt->st == RagdollRt::St::Active && rc->rt->mode != RagdollRt::Mode::Hit;
}
bool animRagdollDown(u32 entity) {
  Entity* e = engine().scene.get(entity);
  Ragdoll* rc = e ? e->get<Ragdoll>() : nullptr;
  return rc && rc->rt && limp(*rc->rt);
}
bool animRagdollHit(u32 entity, dvec3 worldPoint, vec3 velocity, float seconds) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  if (!e || !e->get<Animator>() || !sc.playing) return false;
  Ragdoll* rc = e->get<Ragdoll>();
  if (!rc) rc = sc.add<Ragdoll>(e);
  if (!rc) return false;
  if (!rc->rt) rc->rt = std::make_shared<RagdollRt>();
  RagdollRt& rt = *rc->rt;
  vec3 fi = vec3(glm::inverse(sc.world(animFrameOf(sc, *e)).rot) * dvec3(velocity));   // physics works in the frame
  if (rt.st == RagdollRt::St::Active && limp(rt)) {   // already down: just a push (spread over the parts by mass)
    float total = 0;
    for (auto& P : rt.parts) total += P.mass;
    rt.impulse = fi * std::max(total, 1.0f) * 0.3f, rt.impulsePending = true;
    return true;
  }
  rt.hitPending = true;
  rt.hitPoint = worldPoint;
  rt.hitImpulse = fi;
  rt.hitSecs = seconds;
  return true;
}

}  // namespace kosmos
