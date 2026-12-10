// anim_ragdoll.cpp: the Ragdoll component. Built from the skeleton when it activates:
//  - parts: skin joints whose vertices span at least `minBone` of the model's height get a capsule fitted to those
//    vertices (smaller joints' vertices join their parent's part);
//  - joints: swing-twist at each part's joint, centred on the average relative pose seen in the model's clips, with
//    the clips' range of motion (+ `limitMargin`) as limits (knees bend the way the animations bend them);
//  - the starting pose is the pose on screen, and each part starts with the velocity it had (last two frames).
// While active the pose comes from the bodies; turning it off blends back to the animation over `blendBack`.
#include "anim_internal.h"

#include <algorithm>

namespace kosmos {

struct RagdollRt {
  enum class St : u8 { Off, Active, Blending };
  St st = St::Off;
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

static bool activate(RagdollRt& rt, Ragdoll& rc, AnimInstance& in, Animator& an, const Model& m, Entity& e) {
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
  {   // terrain colliders exist only near players and moving bodies: ask for them here and wait until they are in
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
  float dtv = std::max(rt.lastDt, 1e-3f);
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
    P.mass = rc.density * (3.14159f * pd.radius * pd.radius * (2 * pd.halfHeight) + 4.18879f * pd.radius * pd.radius * pd.radius);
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
  rt.warned = false;
  u32 owner = 0;
  if (Character* ch = characterOf(e, owner)) {
    ch->setEnabled(false);
    rt.charOwner = owner;
  }
  if (rt.impulsePending) physics().ragdollImpulse(rt.id, -1, rt.impulse);
  rt.impulsePending = false;
  KLOG("ragdoll on %s: %d parts", e.name.c_str(), (int)rt.parts.size());
  return true;
}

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

void ragdollFrame(Scene& sc) {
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
    if (rc->active && rt.st != RagdollRt::St::Active) {
      activate(rt, *rc, in, *an, *m, e);
    } else if (!rc->active && rt.st == RagdollRt::St::Active) {
      deactivate(rt, *rc, in, *an, e);
    }
    if (rt.st == RagdollRt::St::Active) {
      active++;
      if (rt.frame == sc.activeFrame && physics().ragdollPose(rt.id, rt.bp, rt.br) && !rt.bp.empty())
        sc.physicsViewers.push_back({rt.frame, rt.bp[0]});   // terrain colliders round it while it is down
      if (rt.impulsePending) physics().ragdollImpulse(rt.id, -1, rt.impulse), rt.impulsePending = false;
      if (rc->followRoot) follow(rt, in, e);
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
  WorldXf fx = engine().scene.world(rt.frame);
  dquat xri = glm::inverse(xf.rot);
  vec3 s3 = glm::max(glm::abs(rt.scale), vec3(1e-6f));
  std::vector<mat4>& G = in.globals;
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
      mat4 local = nd < (int)rt.frozen.t.size() ? trs(rt.frozen.t[nd], rt.frozen.r[nd], rt.frozen.s[nd]) : mat4(1);
      G[nd] = par >= 0 ? G[par] * local : local;
    }
  }
  rt.lastXf = xf;
  return true;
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
  return rc && rc->rt && rc->rt->st == RagdollRt::St::Active;
}

}  // namespace kosmos
