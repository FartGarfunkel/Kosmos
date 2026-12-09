// physics.cpp: Jolt Physics wrapper. See physics.h.
#include "physics.h"

#include <Jolt/Jolt.h>
// (Jolt.h first)
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>

using namespace JPH;

namespace kosmos {

class PhysShape {
 public:
  RefConst<Shape> s;
};

static inline RVec3 toR(dvec3 v) { return RVec3(v.x, v.y, v.z); }
static inline Vec3 toJ(vec3 v) { return Vec3(v.x, v.y, v.z); }
static inline Vec3 toJ(dvec3 v) { return Vec3((float)v.x, (float)v.y, (float)v.z); }
static inline dvec3 toD(RVec3Arg v) { return dvec3(v.GetX(), v.GetY(), v.GetZ()); }
static inline vec3 toF(Vec3Arg v) { return vec3(v.GetX(), v.GetY(), v.GetZ()); }
static inline Quat toQ(dquat q) { return Quat((float)q.x, (float)q.y, (float)q.z, (float)q.w).Normalized(); }
static inline dquat fromQ(QuatArg q) { return dquat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }

namespace Layers {
constexpr ObjectLayer STATIC = 0, MOVING = 1;
}
class BPLayers final : public BroadPhaseLayerInterface {
 public:
  uint GetNumBroadPhaseLayers() const override { return 2; }
  BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer l) const override { return BroadPhaseLayer(l == Layers::STATIC ? 0 : 1); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  const char* GetBroadPhaseLayerName(BroadPhaseLayer l) const override { return l.GetValue() == 0 ? "STATIC" : "MOVING"; }
#endif
};
class ObjVsBP final : public ObjectVsBroadPhaseLayerFilter {
 public:
  bool ShouldCollide(ObjectLayer o, BroadPhaseLayer b) const override { return o == Layers::MOVING || b.GetValue() == 1; }
};
class ObjPairs final : public ObjectLayerPairFilter {
 public:
  bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override { return a == Layers::MOVING || b == Layers::MOVING; }
};

struct CharacterImpl;

struct Physics::Impl : public PhysicsStepListener {
  BPLayers bp;
  ObjVsBP ovb;
  ObjPairs op;
  PhysicsSystem sys;
  std::unique_ptr<TempAllocatorImpl> temp;
  std::unique_ptr<JobSystemThreadPool> jobs;
  std::vector<CharacterImpl*> chars;
  Physics* owner = nullptr;
  void OnStep(const PhysicsStepListenerContext& ctx) override {   // gravity toward the planet, per body
    const BodyLockInterface& li = ctx.mPhysicsSystem->GetBodyLockInterfaceNoLock();
    BodyIDVector ids;
    ctx.mPhysicsSystem->GetActiveBodies(EBodyType::RigidBody, ids);
    for (const BodyID& id : ids) {
      BodyLockWrite lock(li, id);
      if (!lock.Succeeded()) continue;
      Body& b = lock.GetBody();
      if (!b.IsDynamic()) continue;
      dvec3 g = owner->gravityAt(toD(b.GetCenterOfMassPosition()));
      b.AddForce(toJ(g) / b.GetMotionProperties()->GetInverseMass());
    }
  }
};

struct CharacterImpl : public Character {
  Ref<CharacterVirtual> cv;
  Physics::Impl* P = nullptr;
  vec3 move{0};
  bool jumpQueued = false;
  float jet = 0;
  vec3 upv{0, 1, 0};
  void update(float, vec3 mv, bool j, float jt) override {
    move = mv;
    jumpQueued |= j;
    jet = jt;
  }
  void substep(float dt) {
    dvec3 pos = toD(cv->GetPosition());
    dvec3 g = P->owner->gravityAt(pos);
    double gl = glm::length(g);
    upv = gl > 1e-6 ? vec3(-g / gl) : (glm::length(upv) > 0.5f ? upv : vec3(0, 1, 0));
    Vec3 up = toJ(upv);
    cv->SetUp(up);
    cv->SetRotation(Quat::sFromTo(Vec3::sAxisY(), up));
    cv->UpdateGroundVelocity();
    Vec3 vel = cv->GetLinearVelocity();
    Vec3 vertical = up * vel.Dot(up);
    Vec3 horiz = vel - vertical;
    Vec3 want = toJ(move);
    want -= up * want.Dot(up);
    bool ground = cv->GetGroundState() == CharacterVirtual::EGroundState::OnGround;
    Vec3 nv;
    if (ground && (vertical - cv->GetGroundVelocity()).Dot(up) < 0.1f) {
      nv = cv->GetGroundVelocity() + want;
      if (jumpQueued) nv += up * jumpSpeed;
    } else {
      float k = std::min(1.0f, dt * 2.5f);   // some air control
      nv = vertical + horiz + (want - horiz) * k;
    }
    nv += toJ(g) * dt;
    if (jet > 0) nv += up * jet * dt;
    cv->SetLinearVelocity(nv);
    CharacterVirtual::ExtendedUpdateSettings s;
    s.mStickToFloorStepDown = -up * 0.5f;
    s.mWalkStairsStepUp = up * 0.4f;
    cv->ExtendedUpdate(dt, toJ(g), s, P->sys.GetDefaultBroadPhaseLayerFilter(Layers::MOVING),
                       P->sys.GetDefaultLayerFilter(Layers::MOVING), {}, {}, *P->temp);
    jumpQueued = false;
  }
  dvec3 position() const override { return toD(cv->GetPosition()); }
  void setPosition(dvec3 p) override { cv->SetPosition(toR(p)); }
  vec3 velocity() const override { return toF(cv->GetLinearVelocity()); }
  void setVelocity(vec3 v) override { cv->SetLinearVelocity(toJ(v)); }
  bool onGround() const override { return cv->GetGroundState() == CharacterVirtual::EGroundState::OnGround; }
  vec3 up() const override { return upv; }
};

static void joltTrace(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char buf[1024];
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  KLOG("jolt: %s", buf);
}

static bool g_joltGlobal = false;

bool Physics::init() {
  if (impl_) return true;
  if (!g_joltGlobal) {
    RegisterDefaultAllocator();
    Trace = joltTrace;
    Factory::sInstance = new Factory();
    RegisterTypes();
    g_joltGlobal = true;
  }
  impl_ = new Impl();
  impl_->owner = this;
  impl_->temp = std::make_unique<TempAllocatorImpl>(32 * 1024 * 1024);
  int th = std::max(1, (int)std::thread::hardware_concurrency() / 2 - 1);
  impl_->jobs = std::make_unique<JobSystemThreadPool>(cMaxPhysicsJobs, cMaxPhysicsBarriers, th);
  impl_->sys.Init(65536, 0, 65536, 20480, impl_->bp, impl_->ovb, impl_->op);
  impl_->sys.SetGravity(Vec3::sZero());   // gravity is ours (OnStep), per body, toward the planet
  impl_->sys.AddStepListener(impl_);
  accum_ = 0;
  KLOG("physics: Jolt ready (%d threads, double precision)", th);
  return true;
}

void Physics::shutdown() {
  if (!impl_) return;
  clear();
  impl_->sys.RemoveStepListener(impl_);
  delete impl_;
  impl_ = nullptr;
}

void Physics::clear() {
  if (!impl_) return;
  for (auto* c : impl_->chars) delete c;
  impl_->chars.clear();
  BodyIDVector ids;
  impl_->sys.GetBodies(ids);
  BodyInterface& bi = impl_->sys.GetBodyInterface();
  for (auto& id : ids) {
    if (bi.IsAdded(id)) bi.RemoveBody(id);
    bi.DestroyBody(id);
  }
}

void Physics::step(float dt) {
  if (!impl_) return;
  const float h = 1.0f / 60.0f;
  accum_ += std::min(dt, 0.1f);
  int n = 0;
  while (accum_ >= h && n < 4) {
    for (auto* c : impl_->chars) c->substep(h);
    impl_->sys.Update(h, 1, impl_->temp.get(), impl_->jobs.get());
    accum_ -= h;
    n++;
  }
  if (n == 4) accum_ = 0;
}

static ObjectLayer layerOf(Motion m) { return m == Motion::Static ? Layers::STATIC : Layers::MOVING; }

BodyId Physics::add(const BodyDesc& d) {
  if (!impl_ || !d.shape || !d.shape->s) return NO_BODY;
  EMotionType mt = d.motion == Motion::Static ? EMotionType::Static : d.motion == Motion::Kinematic ? EMotionType::Kinematic : EMotionType::Dynamic;
  BodyCreationSettings s(d.shape->s, toR(d.pos), toQ(d.rot), mt, layerOf(d.motion));
  s.mFriction = d.friction;
  s.mRestitution = d.restitution;
  s.mUserData = d.user;
  if (d.motion == Motion::Dynamic) {
    MassProperties mp = d.shape->s->GetMassProperties();
    if (mp.mMass > 0) {
      mp.ScaleToMass(mp.mMass * d.density / 1000.0f);
      s.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
      s.mMassPropertiesOverride = mp;
    }
  }
  BodyID id = impl_->sys.GetBodyInterface().CreateAndAddBody(s, d.motion == Motion::Static ? EActivation::DontActivate : EActivation::Activate);
  return id.IsInvalid() ? NO_BODY : id.GetIndexAndSequenceNumber();
}

void Physics::remove(BodyId id) {
  if (!impl_ || id == NO_BODY) return;
  BodyInterface& bi = impl_->sys.GetBodyInterface();
  BodyID b(id);
  if (bi.IsAdded(b)) bi.RemoveBody(b);
  bi.DestroyBody(b);
}
void Physics::setShape(BodyId id, ShapePtr s) {
  if (!impl_ || id == NO_BODY || !s) return;
  impl_->sys.GetBodyInterface().SetShape(BodyID(id), s->s, true, EActivation::Activate);
}
bool Physics::transform(BodyId id, dvec3& pos, dquat& rot) const {
  if (!impl_ || id == NO_BODY) return false;
  RVec3 p;
  Quat q;
  impl_->sys.GetBodyInterface().GetPositionAndRotation(BodyID(id), p, q);
  pos = toD(p);
  rot = fromQ(q);
  return true;
}
void Physics::setTransform(BodyId id, dvec3 pos, dquat rot, bool wake) {
  if (!impl_ || id == NO_BODY) return;
  impl_->sys.GetBodyInterface().SetPositionAndRotation(BodyID(id), toR(pos), toQ(rot), wake ? EActivation::Activate : EActivation::DontActivate);
}
vec3 Physics::velocity(BodyId id) const { return impl_ && id != NO_BODY ? toF(impl_->sys.GetBodyInterface().GetLinearVelocity(BodyID(id))) : vec3(0); }
void Physics::setVelocity(BodyId id, vec3 v) {
  if (impl_ && id != NO_BODY) impl_->sys.GetBodyInterface().SetLinearVelocity(BodyID(id), toJ(v));
}
void Physics::addImpulse(BodyId id, vec3 i) {
  if (impl_ && id != NO_BODY) impl_->sys.GetBodyInterface().AddImpulse(BodyID(id), toJ(i));
}
bool Physics::isActive(BodyId id) const { return impl_ && id != NO_BODY && impl_->sys.GetBodyInterface().IsActive(BodyID(id)); }
void Physics::wakeIn(dvec3 mn, dvec3 mx) {
  if (!impl_) return;
  impl_->sys.GetBodyInterface().ActivateBodiesInAABox(AABox(toJ(mn), toJ(mx)), impl_->sys.GetDefaultBroadPhaseLayerFilter(Layers::MOVING),
                                                     impl_->sys.GetDefaultLayerFilter(Layers::MOVING));
}

bool Physics::raycast(dvec3 o, vec3 dir, double maxDist, RayHit& hit, BodyId ignore) const {
  if (!impl_) return false;
  RRayCast ray{toR(o), toJ(glm::normalize(dir) * (float)maxDist)};
  RayCastResult res;
  IgnoreSingleBodyFilter one(BodyID(ignore == NO_BODY ? BodyID::cInvalidBodyID : ignore));
  BodyFilter all;
  bool ok = impl_->sys.GetNarrowPhaseQuery().CastRay(ray, res, {}, {}, ignore == NO_BODY ? all : (const BodyFilter&)one);
  if (!ok) return false;
  RVec3 p = ray.GetPointOnRay(res.mFraction);
  hit.pos = toD(p);
  hit.dist = res.mFraction * maxDist;
  hit.body = res.mBodyID.GetIndexAndSequenceNumber();
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), res.mBodyID);
  if (lock.Succeeded()) {
    hit.normal = toF(lock.GetBody().GetWorldSpaceSurfaceNormal(res.mSubShapeID2, p));
    hit.user = lock.GetBody().GetUserData();
  }
  return true;
}

Character* Physics::createCharacter(dvec3 pos, float height, float radius) {
  if (!impl_) return nullptr;
  float halfCyl = std::max(0.05f, height * 0.5f - radius);
  Ref<CharacterVirtualSettings> s = new CharacterVirtualSettings();
  s->mShape = new CapsuleShape(halfCyl, radius);
  s->mInnerBodyShape = s->mShape;
  s->mInnerBodyLayer = Layers::MOVING;
  s->mMaxSlopeAngle = DegreesToRadians(50.0f);
  s->mSupportingVolume = Plane(Vec3::sAxisY(), halfCyl);   // contacts on the lower hemisphere carry us
  s->mMass = 80;
  s->mMaxStrength = 400;
  s->mCharacterPadding = 0.02f;
  s->mPenetrationRecoverySpeed = 1.0f;
  auto* c = new CharacterImpl();
  c->P = impl_;
  c->height = height;
  c->radius = radius;
  c->cv = new CharacterVirtual(s, toR(pos), Quat::sIdentity(), 0, &impl_->sys);
  impl_->chars.push_back(c);
  return c;
}
void Physics::destroyCharacter(Character* c) {
  if (!impl_ || !c) return;
  auto& v = impl_->chars;
  v.erase(std::remove(v.begin(), v.end(), (CharacterImpl*)c), v.end());
  delete c;
}

int Physics::bodyCount() const { return impl_ ? (int)impl_->sys.GetNumBodies() : 0; }
int Physics::activeCount() const { return impl_ ? (int)impl_->sys.GetNumActiveBodies(EBodyType::RigidBody) : 0; }

Physics& physics() {
  static Physics p;
  return p;
}

// ---- shapes ---------------------------------------------------------------------------------------------------------
ShapePtr makeMeshShape(const MeshData& m) {
  if (m.solidIndexCount < 3) return nullptr;
  VertexList verts;
  verts.reserve(m.verts.size());
  for (auto& v : m.verts) verts.push_back(Float3(v.x, v.y, v.z));
  IndexedTriangleList tris;
  tris.reserve(m.solidIndexCount / 3);
  for (u32 i = 0; i + 2 < m.solidIndexCount; i += 3) tris.push_back(IndexedTriangle(m.indices[i], m.indices[i + 1], m.indices[i + 2], 0));
  MeshShapeSettings s(std::move(verts), std::move(tris));
  s.Sanitize();
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = r.Get();
  return p;
}
ShapePtr makeBoxShape(vec3 h) {
  float mn = std::min(h.x, std::min(h.y, h.z));
  auto p = std::make_shared<PhysShape>();
  p->s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, mn * 0.5f));
  return p;
}
ShapePtr makeSphereShape(float r) {
  auto p = std::make_shared<PhysShape>();
  p->s = new SphereShape(r);
  return p;
}
ShapePtr makeCapsuleShape(float hh, float r) {
  auto p = std::make_shared<PhysShape>();
  p->s = new CapsuleShape(hh, r);
  return p;
}
ShapePtr makeGridShape(const VoxelGrid& g, vec3* com) {
  auto boxes = g.boxes();
  if (boxes.empty()) return nullptr;
  StaticCompoundShapeSettings s;
  for (auto& b : boxes) {
    vec3 mn = vec3(b.a) * g.voxel, mx = vec3(b.b + 1) * g.voxel;
    vec3 h = (mx - mn) * 0.5f;
    float m = std::min(h.x, std::min(h.y, h.z));
    s.AddShape(toJ((mn + mx) * 0.5f), Quat::sIdentity(), new BoxShape(toJ(h), std::min(cDefaultConvexRadius, m * 0.5f)));
  }
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = r.Get();
  if (com) *com = toF(p->s->GetCenterOfMass());
  return p;
}

}  // namespace kosmos
