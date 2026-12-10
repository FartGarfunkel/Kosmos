// physics_softbody.cpp: soft bodies on Jolt (softbody.h) and the damage hooks into Jolt vehicles.
// Soft bodies: SoftBodySharedSettings built from a SoftBodyDesc (faces -> stretch/shear/bend edges, extra edges, tetra
// volumes, pressure), one settings object per body (plasticity edits its rest lengths). Before every fixed step (a step
// hook, main thread, physics idle) each soft body gets: its drawn-pose history, plasticity and breaking of edges from the
// last step's lengths, gravity (gravityAt: the world's gravity is ours, Jolt's is zero), wind drag and lift per face,
// pinned vertices driven to their targets, and two-way spring attachments to rigid bodies (impulses both ways).
// Vehicles: multipliers on what Physics::addVehicle set (engine torque, brakes, per-wheel friction curves, toe, radius,
// suspension frequency) and a replacement chassis box, for vehicle_damage.cpp / vehicle_parts.cpp.
#include "physics_internal.h"
#include "softbody.h"

#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>
#include <Jolt/Physics/Vehicle/TrackedVehicleController.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

using namespace JPH;

namespace kosmos {

namespace {

constexpr float BROKEN_COMPLIANCE = 1e10f;   // an edge with this much give pulls on nothing

struct Attach {
  int v = 0;
  BodyID body;
  Vec3 local = Vec3::sZero();
  float k = 0.6f;
};
struct SoftRt {
  Ref<SoftBodySharedSettings> s;          // ours alone: plasticity writes its rest lengths
  u32 gen = 0;
  std::vector<float> rest0, comp0;        // per edge (the body's order): original rest length and compliance
  std::vector<u8> state;                  // per edge: 0 ok, 1 yielded, 2 broken
  float yield = 0, brk = 0, rate = 0.5f, maxPlastic = 0.6f;
  float drag = 0, lift = 0, gravityScale = 1;
  Vec3 wind = Vec3::sZero();              // frame space
  std::unordered_map<int, dvec3> pins;    // vertex -> target (frame space)
  std::vector<Attach> attach;
  std::vector<Vec3> prev;                 // vertex positions relative to prevCom before the last step
  dvec3 prevCom{0};
  u64 prevStep = 0;
  int yielded = 0, broken = 0;
  float maxStrain = 0;
  Ref<GroupFilterTable> group;            // softBodyIgnore
};
std::unordered_map<u32, SoftRt> g_soft;
int g_hook = 0;
u32 g_hookGen = 0;
u32 g_nextGroup = 0x50000;

Physics::Impl* P() { return physics().impl(); }   // (soft bodies live in the main physics world; ships' interiors have their own)
SoftRt* rtOf(BodyId id) {
  auto it = g_soft.find(id);
  return it == g_soft.end() || it->second.gen != physics().generation() ? nullptr : &it->second;
}

void plasticity(SoftRt& r, SoftBodyMotionProperties& mp) {
  if (r.yield <= 0 && r.brk <= 0) return;
  auto& edges = r.s->mEdgeConstraints;
  const auto& vs = mp.GetVertices();
  r.maxStrain = 0;
  for (size_t i = 0; i < edges.size() && i < r.state.size(); i++) {
    if (r.state[i] == 2) continue;
    SoftBodySharedSettings::Edge& e = edges[i];
    float L = (vs[e.mVertex[1]].mPosition - vs[e.mVertex[0]].mPosition).Length();
    float rest = std::max(e.mRestLength, 1e-4f);
    float strain = (L - rest) / rest;
    r.maxStrain = std::max(r.maxStrain, std::abs(strain));
    float total = std::abs(rest - r.rest0[i]) / std::max(r.rest0[i], 1e-4f);
    if ((r.brk > 0 && std::abs(strain) > r.brk) || total > r.maxPlastic) {
      e.mCompliance = BROKEN_COMPLIANCE;
      r.state[i] = 2;
      r.broken++;
      continue;
    }
    if (r.yield > 0 && std::abs(strain) > r.yield) {
      float target = L / (1.0f + (strain > 0 ? r.yield : -r.yield));
      e.mRestLength = rest + (target - rest) * r.rate;
      if (r.state[i] == 0) r.state[i] = 1, r.yielded++;
    }
  }
}

// gravity, wind, pins and spring attachments: velocities only (Jolt moves the particles)
void forces(SoftRt& r, JPH::Body& b, SoftBodyMotionProperties& mp, float h, std::vector<std::tuple<BodyID, Vec3, RVec3>>& rigidImpulses) {
  RMat44 com = b.GetCenterOfMassTransform();
  RMat44 inv = com.InversedRotationTranslation();
  auto& vs = mp.GetVertices();
  // gravity at the centre (bodies the size of a car: one sample is plenty)
  dvec3 g = gravityOf(&physics(), P()->toD(com.GetTranslation())) * (double)r.gravityScale;
  Vec3 gl = com.Multiply3x3Transposed(toJ(g)) * h;
  for (auto& v : vs)
    if (v.mInvMass > 0) v.mVelocity += gl;
  // wind: per face, pressure drag along the normal on the air speed across it, and a little skin friction / lift along
  // it (a flag streams); shared by its three particles (by their inverse mass: pinned ones take none)
  if ((r.drag > 0 || r.lift > 0) && !r.s->mFaces.empty()) {
    Vec3 wind = com.Multiply3x3Transposed(r.wind);
    const float rho = 1.225f;
    for (const auto& f : r.s->mFaces) {
      auto& a = vs[f.mVertex[0]];
      auto& bb = vs[f.mVertex[1]];
      auto& c = vs[f.mVertex[2]];
      Vec3 n = (bb.mPosition - a.mPosition).Cross(c.mPosition - a.mPosition);
      float n2 = n.Length();
      if (n2 < 1e-9f) continue;
      float area = 0.5f * n2;
      n /= n2;
      Vec3 rel = wind - (a.mVelocity + bb.mVelocity + c.mVelocity) / 3.0f;
      float vn = rel.Dot(n);
      Vec3 F = n * (0.5f * rho * r.drag * area * vn * std::abs(vn));
      Vec3 t = rel - n * vn;
      F += t * (0.5f * rho * r.lift * area * t.Length());
      float w = a.mInvMass + bb.mInvMass + c.mInvMass;
      if (w <= 0) continue;
      // impulse F*h shared over the face's mass: dv = F h / m_face, given to each particle
      float mFace = 3.0f / w;
      Vec3 dv = F * (h / mFace);
      if (a.mInvMass > 0) a.mVelocity += dv;
      if (bb.mInvMass > 0) bb.mVelocity += dv;
      if (c.mInvMass > 0) c.mVelocity += dv;
    }
  }
  // pinned particles: to their targets within this step
  for (auto& [vi, target] : r.pins) {
    if (vi < 0 || vi >= (int)vs.size()) continue;
    auto& v = vs[vi];
    if (v.mInvMass > 0) continue;
    Vec3 t = Vec3(inv * P()->toR(target));
    v.mVelocity = (t - v.mPosition) / h;
  }
  // two-way springs to rigid bodies: the particle's velocity is pulled toward the anchor's and the body gets the
  // opposite impulse (momentum kept)
  if (!r.attach.empty()) {
    const BodyLockInterface& li = P()->sys.GetBodyLockInterfaceNoLock();
    for (const Attach& at : r.attach) {
      if (at.v < 0 || at.v >= (int)vs.size()) continue;
      auto& v = vs[at.v];
      BodyLockRead lk(li, at.body);
      if (!lk.Succeeded()) continue;
      const JPH::Body& rb = lk.GetBody();
      RVec3 wp = rb.GetCenterOfMassTransform() * (at.local - rb.GetShape()->GetCenterOfMass());
      Vec3 pv = rb.GetPointVelocity(wp);
      Vec3 target = Vec3(inv * wp);
      Vec3 want = com.Multiply3x3Transposed(pv) + (target - v.mPosition) / h * at.k;
      if (v.mInvMass <= 0) {
        v.mVelocity = want;
        continue;
      }
      Vec3 dv = (want - v.mVelocity) * at.k;
      v.mVelocity += dv;
      if (rb.IsDynamic()) rigidImpulses.push_back({at.body, com.Multiply3x3(-dv / v.mInvMass), wp});
    }
  }
}

void stepHook(float h) {
  Physics::Impl* I = P();
  if (!I) return;
  u32 gen = physics().generation();
  std::erase_if(g_soft, [&](auto& kv) { return kv.second.gen != gen || !I->valid(BodyID(kv.first)); });
  std::vector<std::tuple<BodyID, Vec3, RVec3>> impulses;
  const BodyLockInterface& li = I->sys.GetBodyLockInterfaceNoLock();
  for (auto& [id, r] : g_soft) {
    BodyLockWrite lk(li, BodyID(id));
    if (!lk.Succeeded()) continue;
    JPH::Body& b = lk.GetBody();
    if (!b.IsSoftBody()) continue;
    auto& mp = *static_cast<SoftBodyMotionProperties*>(b.GetMotionProperties());
    bool awake = b.IsActive();
    if (!awake && (!r.pins.empty() || !r.attach.empty() || ((r.drag > 0 || r.lift > 0) && r.wind.LengthSq() > 0.25f)))
      awake = true, I->sys.GetBodyInterfaceNoLock().ActivateBody(b.GetID());
    if (!awake) continue;
    // where it is now (drawn poses interpolate from here to where this step leaves it)
    RVec3 c = b.GetCenterOfMassPosition();
    r.prevCom = P()->toD(c);
    r.prev.resize(mp.GetVertices().size());
    Mat44 rot = Mat44::sRotation(b.GetRotation());
    for (size_t i = 0; i < r.prev.size(); i++) r.prev[i] = rot * mp.GetVertices()[i].mPosition;
    r.prevStep = physics().stepCount();
    plasticity(r, mp);
    forces(r, b, mp, h, impulses);
  }
  BodyInterface& bi = I->sys.GetBodyInterfaceNoLock();
  for (auto& [bid, imp, at] : impulses) bi.AddImpulse(bid, imp, at);
}

void ensureHook() {
  Physics& ph = physics();
  if (!ph.ready()) return;
  if (g_hookGen != ph.generation() || !g_hook) {
    if (g_hook) ph.removeStepHook(g_hook);
    g_hook = ph.addStepHook(stepHook);
    g_hookGen = ph.generation();
  }
}

template <class Fn>
bool withSoft(BodyId id, Fn fn) {   // fn(JPH::Body&, SoftBodyMotionProperties&, SoftRt&) under a write lock
  Physics::Impl* I = P();
  SoftRt* r = rtOf(id);
  if (!I || !r || id == NO_BODY) return false;
  BodyLockWrite lk(I->sys.GetBodyLockInterface(), BodyID(id));
  if (!lk.Succeeded() || !lk.GetBody().IsSoftBody()) return false;
  fn(lk.GetBody(), *static_cast<SoftBodyMotionProperties*>(lk.GetBody().GetMotionProperties()), *r);
  return true;
}

}  // namespace

// ---- creation ------------------------------------------------------------------------------------------------------------
BodyId softBodyAdd(const SoftBodyDesc& d) {
  Physics::Impl* I = P();
  if (!I || d.verts.empty()) return NO_BODY;
  ensureHook();
  Ref<SoftBodySharedSettings> s = new SoftBodySharedSettings;
  size_t n = d.verts.size();
  float defInv = d.mass > 0 ? (float)n / d.mass : 1.0f;
  for (size_t i = 0; i < n; i++) {
    SoftBodySharedSettings::Vertex v;
    v.mPosition = Float3(d.verts[i].x, d.verts[i].y, d.verts[i].z);
    v.mInvMass = i < d.invMass.size() ? std::max(0.0f, d.invMass[i]) : defInv;
    s->mVertices.push_back(v);
  }
  for (size_t i = 0; i + 2 < d.tris.size(); i += 3) {
    u32 a = d.tris[i], b = d.tris[i + 1], c = d.tris[i + 2];
    if (a >= n || b >= n || c >= n || a == b || b == c || a == c) continue;
    s->AddFace(SoftBodySharedSettings::Face(a, b, c));
  }
  if (d.faceConstraints && !s->mFaces.empty()) {
    SoftBodySharedSettings::VertexAttributes va(d.compliance, d.shearCompliance, d.bendCompliance < 0 ? FLT_MAX : d.bendCompliance);
    s->CreateConstraints(&va, 1, d.bendCompliance < 0 ? SoftBodySharedSettings::EBendType::None
                                 : d.dihedralBend ? SoftBodySharedSettings::EBendType::Dihedral : SoftBodySharedSettings::EBendType::Distance);
  }
  // extra edges after CreateConstraints (it starts its list afresh)
  for (size_t i = 0; i + 1 < d.edges.size(); i += 2) {
    u32 a = d.edges[i], b = d.edges[i + 1];
    if (a >= n || b >= n || a == b) continue;
    if (s->mVertices[a].mInvMass <= 0 && s->mVertices[b].mInvMass <= 0) continue;
    SoftBodySharedSettings::Edge e(a, b, i / 2 < d.edgeCompliance.size() ? d.edgeCompliance[i / 2] : d.compliance);
    e.mRestLength = std::max(1e-4f, glm::distance(d.verts[a], d.verts[b]));
    s->mEdgeConstraints.push_back(e);
  }
  for (size_t i = 0; i + 3 < d.tets.size(); i += 4) {
    u32 a = d.tets[i], b = d.tets[i + 1], c = d.tets[i + 2], e = d.tets[i + 3];
    if (a >= n || b >= n || c >= n || e >= n) continue;
    s->mVolumeConstraints.push_back(SoftBodySharedSettings::Volume(a, b, c, e, d.volumeCompliance));
  }
  if (!s->mVolumeConstraints.empty()) s->CalculateVolumeConstraintVolumes();
  s->mVertexRadius = std::max(0.0f, d.vertexRadius);
  s->Optimize();
  SoftBodyCreationSettings cs(s, P()->toR(d.pos), toQ(d.rot), OL(d.layer == PhysLayer::Auto ? PhysLayer::Dynamic : d.layer));
  cs.mUserData = d.user;
  cs.mNumIterations = (uint32)std::clamp(d.iterations, 1, 64);
  cs.mLinearDamping = d.linearDamping;
  cs.mMaxLinearVelocity = d.maxSpeed;
  cs.mFriction = d.friction;
  cs.mRestitution = d.restitution;
  cs.mPressure = d.pressure;
  cs.mGravityFactor = 0;   // gravity is ours (gravityAt), given in the step hook
  cs.mAllowSleeping = d.sleep;
  cs.mUpdatePosition = true;
  cs.mMakeRotationIdentity = true;
  BodyID id = I->bi().CreateAndAddSoftBody(cs, EActivation::Activate);
  if (id.IsInvalid()) return NO_BODY;
  SoftRt& r = g_soft[id.GetIndexAndSequenceNumber()];
  r = SoftRt{};
  r.s = s;
  r.gen = physics().generation();
  r.yield = d.yieldStrain, r.brk = d.breakStrain, r.rate = std::clamp(d.plasticRate, 0.0f, 1.0f), r.maxPlastic = std::max(0.01f, d.maxPlastic);
  r.drag = d.drag, r.lift = d.lift, r.gravityScale = d.gravityScale;
  for (auto& e : s->mEdgeConstraints) r.rest0.push_back(e.mRestLength), r.comp0.push_back(e.mCompliance);
  r.state.assign(s->mEdgeConstraints.size(), 0);
  return id.GetIndexAndSequenceNumber();
}

bool isSoftBody(BodyId id) { return rtOf(id) != nullptr; }
int softBodyCount() {
  int n = 0;
  for (auto& [id, r] : g_soft) n += r.gen == physics().generation();
  return n;
}
int softBodyVertexCount(BodyId id) {
  SoftRt* r = rtOf(id);
  return r ? (int)r->s->mVertices.size() : 0;
}

// ---- reading -------------------------------------------------------------------------------------------------------------
bool softBodyPositions(BodyId id, std::vector<dvec3>& out, bool drawn) {
  Physics::Impl* I = P();
  SoftRt* r = rtOf(id);
  if (!I || !r) return false;
  BodyLockRead lk(I->sys.GetBodyLockInterface(), BodyID(id));
  if (!lk.Succeeded() || !lk.GetBody().IsSoftBody()) return false;
  const JPH::Body& b = lk.GetBody();
  const auto& vs = static_cast<const SoftBodyMotionProperties*>(b.GetMotionProperties())->GetVertices();
  RMat44 com = b.GetCenterOfMassTransform();
  out.resize(vs.size());
  bool lerp = drawn && physics().interpolate && r->prevStep + 1 == physics().stepCount() && r->prev.size() == vs.size();
  double a = physics().alpha();
  for (size_t i = 0; i < vs.size(); i++) {
    dvec3 p = P()->toD(com * vs[i].mPosition);
    if (lerp) p = glm::mix(r->prevCom + dvec3(toF(r->prev[i])), p, a);
    out[i] = p;
  }
  return true;
}
bool softBodyLocal(BodyId id, dvec3 origin, dquat rot, std::vector<vec3>& out, bool drawn) {
  std::vector<dvec3> p;
  if (!softBodyPositions(id, p, drawn)) return false;
  dquat ir = glm::inverse(rot);
  out.resize(p.size());
  for (size_t i = 0; i < p.size(); i++) out[i] = vec3(ir * (p[i] - origin));
  return true;
}
bool softBodyVelocities(BodyId id, std::vector<vec3>& out) {
  return withSoft(id, [&](JPH::Body& b, SoftBodyMotionProperties& mp, SoftRt&) {
    Mat44 rot = Mat44::sRotation(b.GetRotation());
    out.resize(mp.GetVertices().size());
    for (size_t i = 0; i < out.size(); i++) out[i] = toF(rot * mp.GetVertices()[i].mVelocity);
  });
}

// ---- control ---------------------------------------------------------------------------------------------------------------
void softBodyPin(BodyId id, int v, dvec3 p) {
  withSoft(id, [&](JPH::Body&, SoftBodyMotionProperties& mp, SoftRt& r) {
    if (v < 0 || v >= (int)mp.GetVertices().size()) return;
    mp.GetVertex(v).mInvMass = 0;
    r.pins[v] = p;
  });
}
void softBodyUnpin(BodyId id, int v, float invMass) {
  withSoft(id, [&](JPH::Body& b, SoftBodyMotionProperties& mp, SoftRt& r) {
    if (v < 0 || v >= (int)mp.GetVertices().size()) return;
    r.pins.erase(v);
    mp.GetVertex(v).mInvMass = std::max(0.0f, invMass);
    P()->sys.GetBodyInterfaceNoLock().ActivateBody(b.GetID());
  });
}
void softBodyAttach(BodyId id, int v, BodyId rigid, vec3 local, float k) {
  SoftRt* r = rtOf(id);
  if (!r || rigid == NO_BODY) return;
  Attach a;
  a.v = v, a.body = BodyID(rigid), a.local = toJ(local), a.k = std::clamp(k, 0.0f, 1.0f);
  for (auto& x : r->attach)
    if (x.v == v && x.body == a.body) {
      x = a;
      return;
    }
  r->attach.push_back(a);
}
void softBodyDetachAll(BodyId id, BodyId rigid) {
  if (SoftRt* r = rtOf(id)) std::erase_if(r->attach, [&](const Attach& a) { return rigid == NO_BODY || a.body == BodyID(rigid); });
}
void softBodySetWind(BodyId id, vec3 w) {
  if (SoftRt* r = rtOf(id)) r->wind = toJ(w);
}
void softBodyAddImpulse(BodyId id, dvec3 at, vec3 imp, float radius) {
  withSoft(id, [&](JPH::Body& b, SoftBodyMotionProperties& mp, SoftRt&) {
    RMat44 com = b.GetCenterOfMassTransform();
    Vec3 lp = Vec3(com.InversedRotationTranslation() * P()->toR(at));
    Vec3 li = com.Multiply3x3Transposed(toJ(imp));
    float mass = 0;
    std::vector<int> hit;
    for (size_t i = 0; i < mp.GetVertices().size(); i++) {
      const auto& v = mp.GetVertices()[i];
      if (v.mInvMass > 0 && (v.mPosition - lp).Length() <= radius) hit.push_back((int)i), mass += 1.0f / v.mInvMass;
    }
    if (mass <= 0) return;
    for (int i : hit) mp.GetVertex(i).mVelocity += li / mass;
    P()->sys.GetBodyInterfaceNoLock().ActivateBody(b.GetID());
  });
}
void softBodyIgnore(BodyId id, BodyId rigid) {
  Physics::Impl* I = P();
  SoftRt* r = rtOf(id);
  if (!I || !r || rigid == NO_BODY) return;
  if (!r->group) {
    r->group = new GroupFilterTable(2);
    r->group->DisableCollision(0, 1);
  }
  CollisionGroup::GroupID gid = g_nextGroup++;
  BodyLockInterface const& li = I->sys.GetBodyLockInterface();
  {
    BodyLockWrite a(li, BodyID(id));
    if (a.Succeeded()) a.GetBody().SetCollisionGroup(CollisionGroup(r->group, gid, 0));
  }
  BodyLockWrite b(li, BodyID(rigid));
  if (b.Succeeded()) b.GetBody().SetCollisionGroup(CollisionGroup(r->group, gid, 1));
}

bool softBodyInfo(BodyId id, SoftBodyInfo& o) {
  o = SoftBodyInfo{};
  return withSoft(id, [&](JPH::Body& b, SoftBodyMotionProperties& mp, SoftRt& r) {
    o.verts = (int)mp.GetVertices().size();
    o.faces = (int)r.s->mFaces.size();
    o.edges = (int)r.s->mEdgeConstraints.size();
    o.tets = (int)r.s->mVolumeConstraints.size();
    for (auto& v : mp.GetVertices()) o.pinned += v.mInvMass <= 0;
    o.yielded = r.yielded, o.broken = r.broken, o.maxStrain = r.maxStrain;
    o.volume = r.s->mFaces.empty() ? 0.0f : mp.GetVolume();
    double sum = 0;
    for (size_t i = 0; i < r.rest0.size(); i++) sum += std::abs(r.s->mEdgeConstraints[i].mRestLength - r.rest0[i]) / std::max(1e-4f, r.rest0[i]);
    o.plastic = r.rest0.empty() ? 0.0f : (float)(sum / r.rest0.size());
    o.active = b.IsActive();
    o.center = P()->toD(b.GetCenterOfMassPosition());
  });
}
bool softBodyEdges(BodyId id, std::vector<u32>& pairs, std::vector<float>* rest, std::vector<float>* original, std::vector<u8>* state) {
  SoftRt* r = rtOf(id);
  if (!r) return false;
  auto& es = r->s->mEdgeConstraints;
  pairs.clear();
  if (rest) rest->clear();
  for (auto& e : es) {
    pairs.push_back(e.mVertex[0]), pairs.push_back(e.mVertex[1]);
    if (rest) rest->push_back(e.mRestLength);
  }
  if (original) *original = r->rest0;
  if (state) *state = r->state;
  return true;
}
void softBodySetRest(BodyId id, const std::vector<float>& rest, const std::vector<u8>& state) {
  SoftRt* r = rtOf(id);
  if (!r) return;
  auto& es = r->s->mEdgeConstraints;
  r->yielded = r->broken = 0;
  for (size_t i = 0; i < es.size(); i++) {
    if (i < rest.size() && rest[i] > 0) es[i].mRestLength = rest[i];
    u8 st = i < state.size() ? state[i] : 0;
    r->state[i] = st;
    es[i].mCompliance = st == 2 ? BROKEN_COMPLIANCE : r->comp0[i];
    r->yielded += st == 1, r->broken += st == 2;
  }
}
void softBodyRestore(BodyId id, float amount, dvec3 center, float radius) {
  withSoft(id, [&](JPH::Body& b, SoftBodyMotionProperties& mp, SoftRt& r) {
    auto& es = r.s->mEdgeConstraints;
    RMat44 com = b.GetCenterOfMassTransform();
    Vec3 lc = Vec3(com.InversedRotationTranslation() * P()->toR(center));
    amount = std::clamp(amount, 0.0f, 1.0f);
    for (size_t i = 0; i < es.size(); i++) {
      auto& e = es[i];
      float w = 1;
      if (radius > 0) {
        Vec3 mid = (mp.GetVertex(e.mVertex[0]).mPosition + mp.GetVertex(e.mVertex[1]).mPosition) * 0.5f;
        float d = (mid - lc).Length();
        if (d > radius) continue;
        w = 1 - d / radius;
      }
      float k = std::clamp(amount * (0.5f + w), 0.0f, 1.0f);
      e.mRestLength += (r.rest0[i] - e.mRestLength) * k;
      if (r.state[i] == 2 && k >= 0.5f) r.state[i] = 0, e.mCompliance = r.comp0[i], r.broken--;
      if (r.state[i] == 1 && std::abs(e.mRestLength - r.rest0[i]) < r.rest0[i] * 0.002f) r.state[i] = 0, r.yielded--;
    }
    P()->sys.GetBodyInterfaceNoLock().ActivateBody(b.GetID());
  });
}

double softBodyBench(BodyId id, int steps) {
  Physics::Impl* I = P();
  SoftRt* r = rtOf(id);
  if (!I || !r || steps <= 0) return -1;
  // a copy of it far above the world (nothing to collide with): the solver's own cost
  RVec3 pos;
  {
    BodyLockRead lk(I->sys.GetBodyLockInterface(), BodyID(id));
    if (!lk.Succeeded()) return -1;
    pos = lk.GetBody().GetPosition();
  }
  SoftBodyCreationSettings cs(r->s, pos + RVec3(0, 50000, 0), Quat::sIdentity(), OL(PhysLayer::Debris));
  cs.mGravityFactor = 0;
  cs.mAllowSleeping = false;
  {
    BodyLockRead lk(I->sys.GetBodyLockInterface(), BodyID(id));
    if (lk.Succeeded()) cs.mNumIterations = static_cast<const SoftBodyMotionProperties*>(lk.GetBody().GetMotionProperties())->GetNumIterations();
  }
  JPH::Body* b = I->bi().CreateSoftBody(cs);
  if (!b) return -1;
  auto* mp = static_cast<SoftBodyMotionProperties*>(b->GetMotionProperties());
  for (auto& v : mp->GetVertices()) v.mVelocity = Vec3(0, -3, 0.5f);   // moving, so every constraint works
  float h = 1.0f / std::clamp(physics().stepRate, 10.0f, 1000.0f);
  double t0 = nowSeconds();
  for (int i = 0; i < steps; i++) mp->CustomUpdate(h, *b, I->sys);
  double ms = (nowSeconds() - t0) * 1000.0 / steps;
  I->bi().DestroyBody(b->GetID());
  return ms;
}

void softBodyDebugDraw(BodyId id, const std::function<void(dvec3, dvec3, vec4)>& line) {
  std::vector<dvec3> p;
  SoftRt* r = rtOf(id);
  if (!r || !softBodyPositions(id, p, true)) return;
  auto& es = r->s->mEdgeConstraints;
  for (size_t i = 0; i < es.size(); i++) {
    u32 a = es[i].mVertex[0], b = es[i].mVertex[1];
    if (a >= p.size() || b >= p.size()) continue;
    u8 st = i < r->state.size() ? r->state[i] : 0;
    if (st == 2) continue;
    float plastic = std::abs(es[i].mRestLength - r->rest0[i]) / std::max(1e-4f, r->rest0[i]);
    float strain = (float)(glm::distance(p[a], p[b]) - es[i].mRestLength) / std::max(1e-4f, es[i].mRestLength);
    vec4 c = st == 1 ? glm::mix(vec4(1, 0.8f, 0.1f, 1), vec4(1, 0.1f, 0.05f, 1), std::clamp(plastic * 4, 0.0f, 1.0f))
                     : glm::mix(vec4(0.3f, 0.9f, 0.4f, 1), vec4(0.2f, 0.5f, 1, 1), std::clamp(std::abs(strain) * 20, 0.0f, 1.0f));
    line(p[a], p[b], c);
  }
}

// ---- vehicles: tuning for damage and parts -------------------------------------------------------------------------------
namespace {
struct WheelBase {
  LinearCurve lon, lat;
  Vec3 forward = Vec3(0, 0, -1), up = Vec3::sAxisY();
  float radius = 0.3f, brake = 0, freq = 1.5f;
};
struct VehBase {
  u32 gen = 0;
  float torque = 0;
  std::vector<WheelBase> wheels;
  RefConst<Shape> shape;
};
std::unordered_map<u32, VehBase> g_veh;

VehBase* baseOf(BodyId id, VehicleImpl*& v) {
  Physics::Impl* I = P();
  v = I ? I->vehicle(id) : nullptr;
  if (!v) return nullptr;
  VehBase& b = g_veh[id];
  if (b.gen == physics().generation() && !b.wheels.empty()) return &b;
  b = VehBase{};
  b.gen = physics().generation();
  VehicleController* c = v->c->GetController();
  if (v->type == VehicleType::Tracked) b.torque = static_cast<TrackedVehicleController*>(c)->GetEngine().mMaxTorque;
  else b.torque = static_cast<WheeledVehicleController*>(c)->GetEngine().mMaxTorque;
  for (Wheel* w : v->c->GetWheels()) {
    const WheelSettings* s = w->GetSettings();
    WheelBase wb;
    wb.forward = s->mWheelForward, wb.up = s->mWheelUp, wb.radius = s->mRadius, wb.freq = s->mSuspensionSpring.mFrequency;
    if (v->type != VehicleType::Tracked) {
      const auto* sw = static_cast<const WheelSettingsWV*>(s);
      wb.lon = sw->mLongitudinalFriction, wb.lat = sw->mLateralFriction, wb.brake = sw->mMaxBrakeTorque;
    }
    b.wheels.push_back(wb);
  }
  BodyLockRead lk(I->sys.GetBodyLockInterface(), v->body);
  if (lk.Succeeded()) b.shape = lk.GetBody().GetShape();
  return &b;
}
void scaled(LinearCurve& out, const LinearCurve& base, float k) {
  out = base;
  for (auto& p : out.mPoints) p.mY *= k;
}
}  // namespace

bool vehicleApplyTuning(BodyId id, const VehicleTuning& t) {
  VehicleImpl* v;
  VehBase* b = baseOf(id, v);
  if (!b) return false;
  VehicleController* c = v->c->GetController();
  float torque = b->torque * std::max(0.0f, t.torque);
  if (v->type == VehicleType::Tracked) static_cast<TrackedVehicleController*>(c)->GetEngine().mMaxTorque = torque;
  else static_cast<WheeledVehicleController*>(c)->GetEngine().mMaxTorque = torque;
  const Wheels& ws = v->c->GetWheels();
  for (size_t i = 0; i < ws.size() && i < b->wheels.size(); i++) {
    // (the settings are this vehicle's own: addVehicle made them per wheel)
    auto* s = const_cast<WheelSettings*>(ws[i]->GetSettings());
    const WheelBase& wb = b->wheels[i];
    float toe = i < t.toe.size() ? t.toe[i] : 0.0f;
    s->mWheelForward = toe != 0 ? (Quat::sRotation(wb.up, toe) * wb.forward).Normalized() : wb.forward;
    s->mRadius = wb.radius * std::clamp(i < t.radius.size() ? t.radius[i] : 1.0f, 0.1f, 2.0f);
    s->mSuspensionSpring.mFrequency = wb.freq * std::clamp(i < t.spring.size() ? t.spring[i] : 1.0f, 0.2f, 3.0f);
    if (v->type != VehicleType::Tracked) {
      auto* sw = static_cast<WheelSettingsWV*>(s);
      float g = std::clamp(i < t.grip.size() ? t.grip[i] : 1.0f, 0.0f, 3.0f);
      scaled(sw->mLongitudinalFriction, wb.lon, g);
      scaled(sw->mLateralFriction, wb.lat, g);
      sw->mMaxBrakeTorque = wb.brake * std::max(0.0f, t.brake);
    }
  }
  return true;
}

json vehicleTuningInfo(BodyId id) {
  VehicleImpl* v;
  VehBase* b = baseOf(id, v);
  if (!b) return json();
  VehicleController* c = v->c->GetController();
  float torque = v->type == VehicleType::Tracked ? static_cast<TrackedVehicleController*>(c)->GetEngine().mMaxTorque
                                                 : static_cast<WheeledVehicleController*>(c)->GetEngine().mMaxTorque;
  json w = json::array();
  auto peak = [](const LinearCurve& lc) {
    float m = 0;
    for (auto& p : lc.mPoints) m = std::max(m, p.mY);
    return m;
  };
  for (const Wheel* wh : v->c->GetWheels()) {
    const WheelSettings* s = wh->GetSettings();
    json j = {{"radius", s->mRadius}, {"forward", {s->mWheelForward.GetX(), s->mWheelForward.GetY(), s->mWheelForward.GetZ()}}, {"springHz", s->mSuspensionSpring.mFrequency}};
    if (v->type != VehicleType::Tracked) {
      auto* sw = static_cast<const WheelSettingsWV*>(s);
      j["gripLong"] = peak(sw->mLongitudinalFriction), j["gripLat"] = peak(sw->mLateralFriction), j["brake"] = sw->mMaxBrakeTorque;
    }
    w.push_back(j);
  }
  return json{{"torque", torque}, {"baseTorque", b->torque}, {"wheels", w}};
}

bool vehicleSetChassisBoxes(BodyId id, const std::vector<std::pair<vec3, vec3>>& boxes) {
  VehicleImpl* v;
  VehBase* b = baseOf(id, v);
  if (!b || !b->shape || boxes.empty()) return false;
  Vec3 com = b->shape->GetCenterOfMass();
  StaticCompoundShapeSettings cs;
  for (auto& [c, h0] : boxes) {
    vec3 h = glm::max(h0, vec3(0.05f));
    cs.AddShape(toJ(c), Quat::sIdentity(), new BoxShape(toJ(h), std::min(cDefaultConvexRadius, glm::min(h.x, glm::min(h.y, h.z)) * 0.5f)));
  }
  auto inner = cs.Create();
  if (inner.HasError()) return false;
  auto sr = OffsetCenterOfMassShapeSettings(com - inner.Get()->GetCenterOfMass(), inner.Get()).Create();
  if (sr.HasError()) return false;
  P()->bi().SetShape(v->body, sr.Get(), false, EActivation::Activate);
  return true;
}
bool vehicleResetChassis(BodyId id) {
  VehicleImpl* v;
  VehBase* b = baseOf(id, v);
  if (!b || !b->shape) return false;
  P()->bi().SetShape(v->body, b->shape, false, EActivation::Activate);
  return true;
}

bool bodyBounds(BodyId id, dvec3& mn, dvec3& mx) {
  Physics::Impl* I = P();
  if (!I || id == NO_BODY) return false;
  BodyLockRead lk(I->sys.GetBodyLockInterface(), BodyID(id));
  if (!lk.Succeeded()) return false;
  AABox b = lk.GetBody().GetWorldSpaceBounds();
  mn = dvec3(toF(b.mMin)) + P()->origin;
  mx = dvec3(toF(b.mMax)) + P()->origin;
  return true;
}

}  // namespace kosmos
