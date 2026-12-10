// physics.cpp: Jolt Physics wrapper. See physics.h. Sections: layers, the world (gravity, buoyancy, contacts),
// characters, bodies, queries, joints, vehicles, debug drawing, shapes.
#include "physics.h"

#include <Jolt/Jolt.h>
// (Jolt.h first)
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Physics/Vehicle/MotorcycleController.h>
#include <Jolt/Physics/Vehicle/TrackedVehicleController.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Renderer/DebugRendererSimple.h>

#include <algorithm>
#include <climits>
#include <unordered_set>

using namespace JPH;

namespace kosmos {

class PhysShape {
 public:
  RefConst<Shape> s;
};

// Floating origin (Physics::setOrigin): Jolt positions = frame positions - g_origin. Only toR/toD (positions) apply it;
// directions, velocities and differences never do.
static dvec3 g_origin{0};
static inline RVec3 toR(dvec3 v) {
  v -= g_origin;
  return RVec3(v.x, v.y, v.z);
}
static inline Vec3 toJ(vec3 v) { return Vec3(v.x, v.y, v.z); }
static inline Vec3 toJ(dvec3 v) { return Vec3((float)v.x, (float)v.y, (float)v.z); }
static inline dvec3 toD(RVec3Arg v) { return dvec3(v.GetX(), v.GetY(), v.GetZ()) + g_origin; }
static inline vec3 toF(Vec3Arg v) { return vec3(v.GetX(), v.GetY(), v.GetZ()); }
static inline Quat toQ(dquat q) { return Quat((float)q.x, (float)q.y, (float)q.z, (float)q.w).Normalized(); }
static inline dquat fromQ(QuatArg q) { return dquat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }
// gravityAt, never NaN/inf (a body exactly at a planet's centre has no "down")
static dvec3 gravityOf(const Physics* P, dvec3 p) {
  dvec3 g = P->gravityAt(p);
  return std::isfinite(g.x) && std::isfinite(g.y) && std::isfinite(g.z) ? g : dvec3(0);
}

// ---- layers ---------------------------------------------------------------------------------------------------------
// Object layer = PhysLayer value; one extra layer (NONE) collides with nothing (disabled characters).
constexpr int NUM_LAYERS = (int)PhysLayer::Count + 1;
constexpr ObjectLayer L_NONE = (ObjectLayer)PhysLayer::Count;
static inline ObjectLayer OL(PhysLayer l) { return (ObjectLayer)l; }
static int bpOf(ObjectLayer l) {   // broad phase: 0 static, 1 moving, 2 triggers, 3 debris
  if (l == OL(PhysLayer::Static)) return 0;
  if (l == OL(PhysLayer::Trigger)) return 2;
  if (l == OL(PhysLayer::Debris)) return 3;
  return 1;
}
const char* physLayerName(PhysLayer l) {
  static const char* n[] = {"Auto", "Static", "Dynamic", "Character", "Vehicle", "Trigger", "Debris"};
  return (int)l < (int)PhysLayer::Count ? n[(int)l] : "None";
}
const char* contactKindName(ContactKind k) {
  static const char* n[] = {"Begin", "End", "Hit", "TriggerEnter", "TriggerExit", "JointBreak"};
  return n[std::min((int)k, 5)];
}

struct LayerMasks {
  u32 mask[NUM_LAYERS] = {};
  u32 bpMask[4] = {};
  void set(int a, int b, bool on) {
    if (on) mask[a] |= 1u << b, mask[b] |= 1u << a;
    else mask[a] &= ~(1u << b), mask[b] &= ~(1u << a);
    for (auto& m : bpMask) m = 0;
    for (int l = 1; l < NUM_LAYERS; l++) bpMask[bpOf((ObjectLayer)l)] |= 1u << l;
  }
  void defaults() {
    for (auto& m : mask) m = 0;
    using P = PhysLayer;
    auto on = [&](P a, std::initializer_list<P> bs) { for (P b : bs) set((int)a, (int)b, true); };
    on(P::Static, {P::Dynamic, P::Character, P::Vehicle, P::Debris});
    on(P::Dynamic, {P::Dynamic, P::Character, P::Vehicle, P::Trigger, P::Debris});
    on(P::Character, {P::Character, P::Vehicle, P::Trigger});
    on(P::Vehicle, {P::Vehicle, P::Trigger, P::Debris});
  }
};
class BPLayers final : public BroadPhaseLayerInterface {
 public:
  uint GetNumBroadPhaseLayers() const override { return 4; }
  BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer l) const override { return BroadPhaseLayer((BroadPhaseLayer::Type)bpOf(l)); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  const char* GetBroadPhaseLayerName(BroadPhaseLayer l) const override {
    static const char* n[] = {"STATIC", "MOVING", "TRIGGER", "DEBRIS"};
    return n[l.GetValue() & 3];
  }
#endif
};
class ObjVsBP final : public ObjectVsBroadPhaseLayerFilter {
 public:
  const LayerMasks* m = nullptr;
  bool ShouldCollide(ObjectLayer o, BroadPhaseLayer b) const override { return (m->mask[o] & m->bpMask[b.GetValue() & 3]) != 0; }
};
class ObjPairs final : public ObjectLayerPairFilter {
 public:
  const LayerMasks* m = nullptr;
  bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override { return (m->mask[a] >> b) & 1u; }
};
// query filters
class QLayers final : public ObjectLayerFilter {
 public:
  u32 bits;
  explicit QLayers(u32 b) : bits(b) {}
  bool ShouldCollide(ObjectLayer l) const override { return l != L_NONE && ((bits >> l) & 1u); }
};
class QBodies final : public BodyFilter {
 public:
  BodyID ignore;
  bool sensors;
  explicit QBodies(const QueryFilter& f) : ignore(f.ignore == NO_BODY ? BodyID() : BodyID(f.ignore)), sensors(f.sensors) {}
  bool ShouldCollide(const BodyID& id) const override { return id != ignore; }
  bool ShouldCollideLocked(const Body& b) const override { return sensors || !b.IsSensor(); }
};

// ---- the world --------------------------------------------------------------------------------------------------------
struct CharacterImpl;
struct VehicleImpl {
  Ref<VehicleConstraint> c;
  BodyID body;
  VehicleType type = VehicleType::Wheeled;
  float throttle = 0, steer = 0, brake = 0, handbrake = 0;
};
struct JointImpl {
  Ref<TwoBodyConstraint> c;   // null once broken
  JointType type = JointType::Fixed;
  BodyID a, b;
  Vec3 la = Vec3::sZero(), lb = Vec3::sZero();   // anchors in each body's frame (b invalid: lbW is the world point)
  RVec3 lbW = RVec3::sZero();
  float breakForce = 0, breakTorque = 0;
  u64 user = 0;
};
struct ContactPair {
  int n = 0;
  u64 ua = 0, ub = 0;
  bool sensor = false;
};
static u64 pairKey(BodyID a, BodyID b) {
  u32 x = a.GetIndexAndSequenceNumber(), y = b.GetIndexAndSequenceNumber();
  if (x > y) std::swap(x, y);
  return ((u64)x << 32) | y;
}

class DbgRenderer final : public DebugRendererSimple {
 public:
  const DebugLineFn* fn = nullptr;
  void DrawLine(RVec3Arg a, RVec3Arg b, ColorArg c) override {
    if (fn) (*fn)(toD(a), toD(b), vec4(c.r, c.g, c.b, c.a) / 255.0f);
  }
  void DrawText3D(RVec3Arg, const string_view&, ColorArg, float) override {}
};

struct Physics::Impl : public PhysicsStepListener, public ContactListener {
  LayerMasks masks;
  BPLayers bp;
  ObjVsBP ovb;
  ObjPairs op;
  PhysicsSystem sys;
  std::unique_ptr<TempAllocatorImpl> temp;
  std::unique_ptr<JobSystemThreadPool> jobs;
  std::vector<CharacterImpl*> chars;
  std::unordered_map<u32, std::unique_ptr<VehicleImpl>> vehicles;   // by chassis body
  std::unordered_set<u32> vehicleBodies;                            // read by the step listener
  std::unordered_map<JointId, JointImpl> joints;
  JointId nextJoint = 1;
  std::unordered_map<RagdollId, Ref<Ragdoll>> ragdolls;
  RagdollId nextRagdoll = 1;
  // contacts (worker threads write under cmu; the main thread reads after the step)
  std::mutex cmu;
  std::unordered_map<u64, ContactPair> pairs;
  std::vector<ContactEvent> pending, events;
  std::vector<std::pair<RVec3, Vec3>> dbgContacts;
  std::unique_ptr<DbgRenderer> dbg;
  Physics* owner = nullptr;

  BodyInterface& bi() { return sys.GetBodyInterface(); }
  VehicleImpl* vehicle(BodyId id) {
    auto it = vehicles.find(id);
    return it == vehicles.end() ? nullptr : it->second.get();
  }
  bool valid(BodyID id) const {
    if (id.IsInvalid()) return false;
    BodyLockRead lock(sys.GetBodyLockInterface(), id);
    return lock.Succeeded();
  }

  // gravity toward the planet (scaled per body by its gravity factor) and buoyancy in the ocean
  void OnStep(const PhysicsStepListenerContext& ctx) override {
    const BodyLockInterface& li = ctx.mPhysicsSystem->GetBodyLockInterfaceNoLock();
    BodyIDVector ids;
    ctx.mPhysicsSystem->GetActiveBodies(EBodyType::RigidBody, ids);
    const Water w = owner->water;
    for (const BodyID& id : ids) {
      BodyLockWrite lock(li, id);
      if (!lock.Succeeded()) continue;
      Body& b = lock.GetBody();
      if (!b.IsDynamic()) continue;
      MotionProperties* mp = b.GetMotionProperties();
      RVec3 com = b.GetCenterOfMassPosition();
      dvec3 g = gravityOf(owner, toD(com));
      float gf = mp->GetGravityFactor();
      if (gf != 0) b.AddForce(toJ(g) * gf / mp->GetInverseMass());
      if (!w.on) continue;
      dvec3 rel = toD(com) - w.center;
      double r = w.flat ? glm::dot(toD(com), w.up) : glm::length(rel);   // height (flat) or distance from the centre
      if ((!w.flat && r < 1e-3) || r - b.GetWorldSpaceBounds().GetExtent().Length() > w.radius) continue;
      float vol = b.GetShape()->GetVolume();
      if (vol <= 0) continue;
      dvec3 n = w.flat ? w.up : rel / r;
      float buoy = w.density * vol * mp->GetInverseMass();   // = water density / body density
      float gs = vehicleBodies.count(id.GetIndexAndSequenceNumber()) ? 1.0f : gf;
      dvec3 surf = w.flat ? toD(com) - w.up * (r - w.radius) : w.center + n * w.radius;
      b.ApplyBuoyancyImpulse(toR(surf), toJ(n), buoy, w.linearDrag, w.angularDrag, Vec3::sZero(), toJ(g) * gs,
                             ctx.mDeltaTime);
    }
  }

  // contacts: Begin/End per body pair (counting sub-shape contacts), Hit for fast new contacts
  void OnContactAdded(const Body& b1, const Body& b2, const ContactManifold& m, ContactSettings& cs) override {
    bool sensor = b1.IsSensor() || b2.IsSensor();
    RVec3 p = m.GetWorldSpaceContactPointOn1(0);
    Vec3 n = m.mWorldSpaceNormal;
    float approach = 0, imp = 0;
    if (!sensor) {
      approach = std::max(0.0f, -(b2.GetPointVelocity(p) - b1.GetPointVelocity(p)).Dot(n));
      float i1 = b1.IsDynamic() ? b1.GetMotionProperties()->GetInverseMass() : 0.0f;
      float i2 = b2.IsDynamic() ? b2.GetMotionProperties()->GetInverseMass() : 0.0f;
      if (i1 + i2 > 0) imp = approach * (1 + cs.mCombinedRestitution) / (i1 + i2);
    }
    ContactEvent e;
    e.bodyA = b1.GetID().GetIndexAndSequenceNumber();
    e.bodyB = b2.GetID().GetIndexAndSequenceNumber();
    e.userA = b1.GetUserData();
    e.userB = b2.GetUserData();
    e.point = toD(p);
    e.normal = toF(n);
    e.speed = approach;
    std::lock_guard lk(cmu);
    if (owner->debugContacts) dbgContacts.push_back({p, n});
    ContactPair& pr = pairs[pairKey(b1.GetID(), b2.GetID())];
    if (pr.n++ == 0) {
      pr.ua = e.userA, pr.ub = e.userB, pr.sensor = sensor;
      e.kind = sensor ? ContactKind::TriggerEnter : ContactKind::Begin;
      pending.push_back(e);
    }
    if (!sensor && approach >= owner->hitSpeed) {
      e.kind = ContactKind::Hit;
      e.impulse = imp;
      pending.push_back(e);
    }
  }
  void OnContactPersisted(const Body&, const Body&, const ContactManifold& m, ContactSettings&) override {
    if (!owner->debugContacts) return;
    std::lock_guard lk(cmu);
    dbgContacts.push_back({m.GetWorldSpaceContactPointOn1(0), m.mWorldSpaceNormal});
  }
  void OnContactRemoved(const SubShapeIDPair& sp) override {
    std::lock_guard lk(cmu);
    auto it = pairs.find(pairKey(sp.GetBody1ID(), sp.GetBody2ID()));
    if (it == pairs.end() || --it->second.n > 0) return;
    ContactEvent e;
    e.kind = it->second.sensor ? ContactKind::TriggerExit : ContactKind::End;
    e.bodyA = sp.GetBody1ID().GetIndexAndSequenceNumber();
    e.bodyB = sp.GetBody2ID().GetIndexAndSequenceNumber();
    e.userA = it->second.ua;
    e.userB = it->second.ub;
    pending.push_back(e);
    pairs.erase(it);
  }

  void checkJoints(float h);
  void removeVehicle(BodyId id);
  void removeJointsOn(BodyID b);
};

// ---- characters -----------------------------------------------------------------------------------------------------
struct CharacterImpl : public Character {
  Ref<CharacterVirtual> cv;
  Physics::Impl* P = nullptr;
  vec3 move{0};
  bool jumpQueued = false, on = true;
  float jet = 0;
  vec3 upv{0, 1, 0};
  void update(float, vec3 mv, bool j, float jt) override {
    move = mv;
    jumpQueued |= j;
    jet = jt;
  }
  void substep(float dt) {
    dvec3 pos = toD(cv->GetPosition());
    dvec3 g = gravityOf(P->owner, pos);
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
    // gravity: standing on the ground, only the part into the ground (the part along a slope slid characters
    // downhill ~0.16*sin(slope) m/s: the "sinking" while standing still); falling or jumping, all of it
    Vec3 gJ = toJ(g);
    if (ground && !jumpQueued) {
      Vec3 n = cv->GetGroundNormal();
      if (n.LengthSq() > 0.5f) gJ = n * gJ.Dot(n);
    }
    nv += gJ * dt;
    if (jet > 0) nv += up * jet * dt;
    cv->SetLinearVelocity(nv);
    CharacterVirtual::ExtendedUpdateSettings s;
    s.mStickToFloorStepDown = -up * 0.5f;
    s.mWalkStairsStepUp = up * 0.4f;
    ObjectLayer L = OL(PhysLayer::Character);
    cv->ExtendedUpdate(dt, toJ(g), s, P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp);
    jumpQueued = false;
  }
  dvec3 position() const override { return toD(cv->GetPosition()); }
  void setPosition(dvec3 p) override { cv->SetPosition(toR(p)); }
  vec3 velocity() const override { return toF(cv->GetLinearVelocity()); }
  void setVelocity(vec3 v) override { cv->SetLinearVelocity(toJ(v)); }
  bool onGround() const override { return cv->GetGroundState() == CharacterVirtual::EGroundState::OnGround; }
  vec3 up() const override { return upv; }
  void setEnabled(bool e) override {
    if (e == on) return;
    on = e;
    BodyID ib = cv->GetInnerBodyID();
    if (!ib.IsInvalid()) P->bi().SetObjectLayer(ib, e ? OL(PhysLayer::Character) : L_NONE);
    move = vec3(0);
    jumpQueued = false;
    jet = 0;
    cv->SetLinearVelocity(Vec3::sZero());
  }
  bool enabled() const override { return on; }
  void simulate(float dt) override {
    if (on && dt > 0) substep(dt);
  }
  void refresh() override {
    ObjectLayer L = OL(PhysLayer::Character);
    cv->RefreshContacts(P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp);
  }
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
  impl_->masks.defaults();
  impl_->ovb.m = impl_->op.m = &impl_->masks;
  impl_->temp = std::make_unique<TempAllocatorImpl>(32 * 1024 * 1024);
  int th = std::max(1, (int)std::thread::hardware_concurrency() / 2 - 1);
  impl_->jobs = std::make_unique<JobSystemThreadPool>(cMaxPhysicsJobs, cMaxPhysicsBarriers, th);
  impl_->sys.Init(65536, 0, 65536, 20480, impl_->bp, impl_->ovb, impl_->op);
  impl_->sys.SetGravity(Vec3::sZero());   // gravity is ours (OnStep), per body, toward the planet
  PhysicsSettings ps = impl_->sys.GetPhysicsSettings();
  ps.mStepListenerBatchesPerJob = INT_MAX;   // gravity + vehicle listeners run in order on one job (no races)
  impl_->sys.SetPhysicsSettings(ps);
  impl_->sys.AddStepListener(impl_);
  impl_->sys.SetContactListener(impl_);
  accum_ = 0;
  KLOG("physics: Jolt ready (%d threads, double precision)", th);
  return true;
}

void Physics::shutdown() {
  if (!impl_) return;
  clear();
  impl_->sys.RemoveStepListener(impl_);
  impl_->sys.SetContactListener(nullptr);
  delete impl_;
  impl_ = nullptr;
}

void Physics::clear() {
  if (!impl_) return;
  for (auto& [id, r] : impl_->ragdolls) r->RemoveFromPhysicsSystem();
  impl_->ragdolls.clear();   // (a ragdoll destroys its own bodies)
  for (auto& [id, j] : impl_->joints)
    if (j.c) impl_->sys.RemoveConstraint(j.c);
  impl_->joints.clear();
  std::vector<u32> vs;
  for (auto& [id, v] : impl_->vehicles) vs.push_back(id);
  for (u32 id : vs) impl_->removeVehicle(id);
  for (auto* c : impl_->chars) delete c;
  impl_->chars.clear();
  BodyIDVector ids;
  impl_->sys.GetBodies(ids);
  BodyInterface& bi = impl_->bi();
  for (auto& id : ids) {
    if (bi.IsAdded(id)) bi.RemoveBody(id);
    bi.DestroyBody(id);
  }
  std::lock_guard lk(impl_->cmu);
  impl_->pairs.clear();
  impl_->pending.clear();
  impl_->events.clear();
  impl_->dbgContacts.clear();
  gen_++;
  g_origin = dvec3(0);   // an empty world starts at the frame's origin again
}

static std::vector<std::function<void(dvec3, dvec3)>>& rebaseListeners() {
  static std::vector<std::function<void(dvec3, dvec3)>> v;
  return v;
}
void Physics::addRebaseListener(std::function<void(dvec3, dvec3)> fn) { rebaseListeners().push_back(std::move(fn)); }
dvec3 Physics::origin() const { return g_origin; }
void Physics::setOrigin(dvec3 o) {
  dvec3 from = g_origin;
  if (o == from) return;
  if (impl_) {   // move the simulated world by -(o - from): every body, character and world-anchored joint
    dvec3 dd = o - from;
    RVec3 d(dd.x, dd.y, dd.z);
    BodyInterface& bi = impl_->bi();
    BodyIDVector ids;
    impl_->sys.GetBodies(ids);
    for (auto& id : ids) bi.SetPosition(id, bi.GetPosition(id) - d, EActivation::DontActivate);
    for (auto* c : impl_->chars) c->cv->SetPosition(c->cv->GetPosition() - d);
    for (auto& [jid, j] : impl_->joints)
      if (j.b.IsInvalid()) {   // anchored to the world: its anchor lives in Jolt's space
        j.lbW -= d;
        if (j.c) j.c->NotifyShapeChanged(BodyID(), Vec3((float)dd.x, (float)dd.y, (float)dd.z));
      }
    std::lock_guard lk(impl_->cmu);
    impl_->dbgContacts.clear();
  }
  g_origin = o;
  for (auto& fn : rebaseListeners()) fn(from, o);
}

void Physics::step(float dt) {
  if (!impl_) return;
  const float h = 1.0f / std::clamp(stepRate, 10.0f, 1000.0f);
  const int maxSteps = std::max(4, (int)std::ceil(stepRate / 30.0f));   // catch up to 1/30 s per frame
  accum_ += std::min(dt, 0.1f);
  impl_->events.clear();
  int n = 0;
  while (accum_ >= h && n < maxSteps) {
    if (n == 0) {
      std::lock_guard lk(impl_->cmu);
      impl_->dbgContacts.clear();
    }
    for (auto* c : impl_->chars)
      if (c->on && !c->manual) c->substep(h);
    impl_->sys.Update(h, 1, impl_->temp.get(), impl_->jobs.get());
    impl_->checkJoints(h);
    accum_ -= h;
    n++;
    steps_++;
  }
  if (n == maxSteps) accum_ = 0;
  // hand the events over; several Hits of one pair in a step (mesh triangles) become one, the strongest
  std::lock_guard lk(impl_->cmu);
  std::unordered_map<u64, size_t> hitAt;
  for (auto& e : impl_->pending) {
    if (e.kind == ContactKind::Hit) {
      u64 k = pairKey(BodyID(e.bodyA), BodyID(e.bodyB));
      auto it = hitAt.find(k);
      if (it != hitAt.end()) {
        ContactEvent& prev = impl_->events[it->second];
        if (e.impulse > prev.impulse) prev = e;
        continue;
      }
      hitAt[k] = impl_->events.size();
    }
    impl_->events.push_back(e);
  }
  impl_->pending.clear();
}

const std::vector<ContactEvent>& Physics::events() const {
  static const std::vector<ContactEvent> none;
  return impl_ ? impl_->events : none;
}

// ---- bodies ---------------------------------------------------------------------------------------------------------
BodyId Physics::add(const BodyDesc& d) {
  if (!impl_ || !d.shape || !d.shape->s) return NO_BODY;
  EMotionType mt = d.motion == Motion::Static ? EMotionType::Static : d.motion == Motion::Kinematic ? EMotionType::Kinematic : EMotionType::Dynamic;
  PhysLayer layer = d.layer != PhysLayer::Auto ? d.layer : d.sensor ? PhysLayer::Trigger : d.motion == Motion::Static ? PhysLayer::Static : PhysLayer::Dynamic;
  if (d.sensor && mt == EMotionType::Static) mt = EMotionType::Kinematic;   // active: sees sleeping bodies too
  BodyCreationSettings s(d.shape->s, toR(d.pos), toQ(d.rot), mt, OL(layer));
  s.mFriction = d.friction;
  s.mRestitution = d.restitution;
  s.mUserData = d.user;
  s.mIsSensor = d.sensor;
  if (d.sensor) s.mCollideKinematicVsNonDynamic = true;   // triggers also notice kinematic bodies (moving platforms, doors)
  s.mGravityFactor = d.gravityScale;
  if (mt == EMotionType::Dynamic) {
    MassProperties mp = d.shape->s->GetMassProperties();
    if (mp.mMass > 0) {
      mp.ScaleToMass(mp.mMass * d.density / 1000.0f);
      s.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
      s.mMassPropertiesOverride = mp;
    }
  }
  BodyID id = impl_->bi().CreateAndAddBody(s, mt == EMotionType::Static ? EActivation::DontActivate : EActivation::Activate);
  return id.IsInvalid() ? NO_BODY : id.GetIndexAndSequenceNumber();
}

void Physics::remove(BodyId id) {
  if (!impl_ || id == NO_BODY) return;
  BodyID b(id);
  if (!impl_->valid(b)) return;   // stale (cleared world, removed twice)
  impl_->removeVehicle(id);
  impl_->removeJointsOn(b);
  BodyInterface& bi = impl_->bi();
  if (bi.IsAdded(b)) bi.RemoveBody(b);
  bi.DestroyBody(b);
}
bool Physics::exists(BodyId id) const { return impl_ && id != NO_BODY && impl_->valid(BodyID(id)); }
void Physics::setShape(BodyId id, ShapePtr s) {
  if (!impl_ || id == NO_BODY || !s) return;
  impl_->bi().SetShape(BodyID(id), s->s, true, EActivation::Activate);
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
  impl_->bi().SetPositionAndRotation(BodyID(id), toR(pos), toQ(rot), wake ? EActivation::Activate : EActivation::DontActivate);
}
vec3 Physics::velocity(BodyId id) const { return impl_ && id != NO_BODY ? toF(impl_->sys.GetBodyInterface().GetLinearVelocity(BodyID(id))) : vec3(0); }
vec3 Physics::angularVelocity(BodyId id) const { return impl_ && id != NO_BODY ? toF(impl_->sys.GetBodyInterface().GetAngularVelocity(BodyID(id))) : vec3(0); }
void Physics::setVelocity(BodyId id, vec3 v) {
  if (impl_ && id != NO_BODY) impl_->bi().SetLinearVelocity(BodyID(id), toJ(v));
}
void Physics::addImpulse(BodyId id, vec3 i) {
  if (impl_ && id != NO_BODY) impl_->bi().AddImpulse(BodyID(id), toJ(i));
}
void Physics::addForce(BodyId id, vec3 f) {
  if (impl_ && id != NO_BODY) impl_->bi().AddForce(BodyID(id), toJ(f));
}
float Physics::mass(BodyId id) const {
  if (!impl_ || id == NO_BODY) return 0;
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return 0;
  float im = lock.GetBody().GetMotionProperties()->GetInverseMass();
  return im > 0 ? 1.0f / im : 0.0f;
}
u64 Physics::userOf(BodyId id) const { return impl_ && id != NO_BODY ? impl_->sys.GetBodyInterface().GetUserData(BodyID(id)) : 0; }
bool Physics::isActive(BodyId id) const { return impl_ && id != NO_BODY && impl_->sys.GetBodyInterface().IsActive(BodyID(id)); }
void Physics::wakeIn(dvec3 mn, dvec3 mx) {
  if (!impl_) return;
  ObjectLayer L = OL(PhysLayer::Dynamic);
  impl_->bi().ActivateBodiesInAABox(AABox(toJ(mn - g_origin), toJ(mx - g_origin)), impl_->sys.GetDefaultBroadPhaseLayerFilter(L), impl_->sys.GetDefaultLayerFilter(L));
}
void Physics::setLayer(BodyId id, PhysLayer l) {
  if (impl_ && id != NO_BODY && l != PhysLayer::Auto && l < PhysLayer::Count) impl_->bi().SetObjectLayer(BodyID(id), OL(l));
}
PhysLayer Physics::layerOf(BodyId id) const {
  if (!impl_ || id == NO_BODY) return PhysLayer::Auto;
  ObjectLayer l = impl_->sys.GetBodyInterface().GetObjectLayer(BodyID(id));
  return l < (ObjectLayer)PhysLayer::Count ? (PhysLayer)l : PhysLayer::Auto;
}
void Physics::setLayersCollide(PhysLayer a, PhysLayer b, bool c) {
  if (impl_ && a != PhysLayer::Auto && b != PhysLayer::Auto && a < PhysLayer::Count && b < PhysLayer::Count) impl_->masks.set((int)a, (int)b, c);
}
bool Physics::layersCollide(PhysLayer a, PhysLayer b) const { return impl_ && ((impl_->masks.mask[(int)a] >> (int)b) & 1u); }

// ---- queries --------------------------------------------------------------------------------------------------------
static void fillHit(const Physics::Impl* P, BodyID body, SubShapeID sub, RVec3 p, Vec3 normal, bool surfaceNormal, double dist, RayHit& hit) {
  hit.pos = toD(p);
  hit.dist = dist;
  hit.body = body.GetIndexAndSequenceNumber();
  hit.normal = toF(normal);
  BodyLockRead lock(P->sys.GetBodyLockInterface(), body);
  if (!lock.Succeeded()) return;
  if (surfaceNormal) hit.normal = toF(lock.GetBody().GetWorldSpaceSurfaceNormal(sub, p));
  hit.user = lock.GetBody().GetUserData();
}

bool Physics::raycast(dvec3 o, vec3 dir, double maxDist, RayHit& hit, BodyId ignore) const {
  QueryFilter f;
  f.ignore = ignore;
  return raycast(o, dir, maxDist, hit, f);
}
bool Physics::raycast(dvec3 o, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_ || glm::length(dir) < 1e-9f) return false;
  RRayCast ray{toR(o), toJ(glm::normalize(dir) * (float)maxDist)};
  RayCastResult res;
  QLayers lf(f.layers);
  QBodies bf(f);
  if (!impl_->sys.GetNarrowPhaseQuery().CastRay(ray, res, {}, lf, bf)) return false;
  fillHit(impl_, res.mBodyID, res.mSubShapeID2, ray.GetPointOnRay(res.mFraction), Vec3::sAxisY(), true, res.mFraction * maxDist, hit);
  return true;
}
int Physics::raycastAll(dvec3 o, vec3 dir, double maxDist, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_ || glm::length(dir) < 1e-9f) return 0;
  RRayCast ray{toR(o), toJ(glm::normalize(dir) * (float)maxDist)};
  ClosestHitPerBodyCollisionCollector<CastRayCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  impl_->sys.GetNarrowPhaseQuery().CastRay(ray, RayCastSettings(), col, {}, lf, bf);
  col.Sort();
  for (auto& r : col.mHits) {
    RayHit h;
    fillHit(impl_, r.mBodyID, r.mSubShapeID2, ray.GetPointOnRay(r.mFraction), Vec3::sAxisY(), true, r.mFraction * maxDist, h);
    hits.push_back(h);
  }
  return (int)hits.size();
}
static bool castShape(const Physics::Impl* P, const Shape* sh, dvec3 o, Quat rot, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) {
  if (glm::length(dir) < 1e-9f) return false;
  RVec3 base = toR(o);
  RShapeCast sc = RShapeCast::sFromWorldTransform(sh, Vec3::sOne(), RMat44::sRotationTranslation(rot, base), toJ(glm::normalize(dir) * (float)maxDist));
  ShapeCastSettings ss;
  ss.mReturnDeepestPoint = true;
  ClosestHitCollisionCollector<CastShapeCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  P->sys.GetNarrowPhaseQuery().CastShape(sc, ss, base, col, {}, lf, bf);
  if (!col.HadHit()) return false;
  const ShapeCastResult& r = col.mHit;
  fillHit(P, r.mBodyID2, r.mSubShapeID2, base + r.mContactPointOn2, -r.mPenetrationAxis.NormalizedOr(Vec3::sAxisY()), false, r.mFraction * maxDist, hit);
  return true;
}
bool Physics::sphereCast(dvec3 o, float radius, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_ || radius <= 0) return false;
  RefConst<Shape> s = new SphereShape(radius);
  return castShape(impl_, s, o, Quat::sIdentity(), dir, maxDist, hit, f);
}
bool Physics::boxCast(dvec3 o, dquat rot, vec3 h, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_) return false;
  h = glm::max(h, vec3(0.01f));
  RefConst<Shape> s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, glm::min(h.x, glm::min(h.y, h.z)) * 0.5f));
  return castShape(impl_, s, o, toQ(rot), dir, maxDist, hit, f);
}
static int overlapShape(const Physics::Impl* P, const Shape* sh, dvec3 c, Quat rot, std::vector<RayHit>& hits, const QueryFilter& f) {
  hits.clear();
  RVec3 base = toR(c);
  CollideShapeSettings cs;
  AllHitCollisionCollector<CollideShapeCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  P->sys.GetNarrowPhaseQuery().CollideShape(sh, Vec3::sOne(), RMat44::sRotationTranslation(rot, base), cs, base, col, {}, lf, bf);
  std::unordered_set<u32> seen;
  for (auto& r : col.mHits) {
    if (!seen.insert(r.mBodyID2.GetIndexAndSequenceNumber()).second) continue;
    RayHit h;
    fillHit(P, r.mBodyID2, r.mSubShapeID2, base + r.mContactPointOn2, -r.mPenetrationAxis.NormalizedOr(Vec3::sAxisY()), false, 0, h);
    hits.push_back(h);
  }
  return (int)hits.size();
}
int Physics::overlapSphere(dvec3 c, float radius, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_ || radius <= 0) return 0;
  RefConst<Shape> s = new SphereShape(radius);
  return overlapShape(impl_, s, c, Quat::sIdentity(), hits, f);
}
int Physics::overlapBox(dvec3 c, dquat rot, vec3 h, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_) return 0;
  h = glm::max(h, vec3(0.01f));
  RefConst<Shape> s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, glm::min(h.x, glm::min(h.y, h.z)) * 0.5f));
  return overlapShape(impl_, s, c, toQ(rot), hits, f);
}

// ---- joints ---------------------------------------------------------------------------------------------------------
JointId Physics::addJoint(const JointDesc& d) {
  if (!impl_ || d.a == NO_BODY || !exists(d.a) || (d.b != NO_BODY && !exists(d.b)) || d.a == d.b) return NO_JOINT;
  BodyID a(d.a), b = d.b == NO_BODY ? BodyID() : BodyID(d.b);
  Vec3 axis = glm::length(d.axis) > 1e-6f ? toJ(glm::normalize(d.axis)) : Vec3::sAxisY();
  Vec3 normal = axis.GetNormalizedPerpendicular();
  RVec3 pa = toR(d.pointA), pb = toR(d.pointB);
  SpringSettings spring(ESpringMode::FrequencyAndDamping, d.springFrequency, d.springDamping);
  Ref<TwoBodyConstraintSettings> s;
  switch (d.type) {
    case JointType::Fixed: {
      auto* f = new FixedConstraintSettings;
      f->mPoint1 = f->mPoint2 = pa;
      s = f;
      break;
    }
    case JointType::Point: {
      auto* p = new PointConstraintSettings;
      p->mPoint1 = p->mPoint2 = pa;
      s = p;
      break;
    }
    case JointType::Hinge: {
      auto* h = new HingeConstraintSettings;
      h->mPoint1 = h->mPoint2 = pa;
      h->mHingeAxis1 = h->mHingeAxis2 = axis;
      h->mNormalAxis1 = h->mNormalAxis2 = normal;
      if (d.limits) {
        h->mLimitsMin = std::clamp(d.limitMin, -JPH_PI, 0.0f);
        h->mLimitsMax = std::clamp(d.limitMax, 0.0f, JPH_PI);
        h->mLimitsSpringSettings = spring;
      }
      h->mMaxFrictionTorque = d.friction;
      h->mMotorSettings = MotorSettings(2.0f, 1.0f);
      h->mMotorSettings.SetTorqueLimit(d.motorMaxForce);
      s = h;
      break;
    }
    case JointType::Slider: {
      auto* sl = new SliderConstraintSettings;
      sl->mPoint1 = sl->mPoint2 = pa;
      sl->mSliderAxis1 = sl->mSliderAxis2 = axis;
      sl->mNormalAxis1 = sl->mNormalAxis2 = normal;
      if (d.limits) {
        sl->mLimitsMin = std::min(d.limitMin, 0.0f);
        sl->mLimitsMax = std::max(d.limitMax, 0.0f);
        sl->mLimitsSpringSettings = spring;
      }
      sl->mMaxFrictionForce = d.friction;
      sl->mMotorSettings = MotorSettings(2.0f, 1.0f);
      sl->mMotorSettings.SetForceLimit(d.motorMaxForce);
      s = sl;
      break;
    }
    case JointType::Distance: {
      auto* di = new DistanceConstraintSettings;
      di->mPoint1 = pa;
      di->mPoint2 = pb;
      if (d.limits) {
        di->mMinDistance = std::max(0.0f, std::min(d.limitMin, d.limitMax));
        di->mMaxDistance = std::max(d.limitMin, d.limitMax);
      }
      di->mLimitsSpringSettings = spring;
      s = di;
      break;
    }
    case JointType::Cone: {
      auto* c = new ConeConstraintSettings;
      c->mPoint1 = c->mPoint2 = pa;
      c->mTwistAxis1 = c->mTwistAxis2 = axis;
      c->mHalfConeAngle = d.limits ? std::clamp(d.limitMax, 0.0f, JPH_PI) : 0.5f;
      s = c;
      break;
    }
  }
  BodyInterface& bi = impl_->bi();
  TwoBodyConstraint* c = bi.CreateConstraint(s, a, b);
  if (!c) return NO_JOINT;
  JointImpl j;
  j.c = c;
  j.type = d.type;
  j.a = a;
  j.b = b;
  j.la = Vec3(bi.GetWorldTransform(a).InversedRotationTranslation() * pa);
  if (b.IsInvalid()) j.lbW = d.type == JointType::Distance ? pb : pa;
  else j.lb = Vec3(bi.GetWorldTransform(b).InversedRotationTranslation() * (d.type == JointType::Distance ? pb : pa));
  j.breakForce = d.breakForce;
  j.breakTorque = d.breakTorque;
  j.user = d.user;
  impl_->sys.AddConstraint(c);
  bi.ActivateBody(a);
  if (!b.IsInvalid()) bi.ActivateBody(b);
  JointId id = impl_->nextJoint++;
  impl_->joints[id] = std::move(j);
  if (d.motor != MotorMode::Off) setJointMotor(id, d.motor, d.motorTarget);
  return id;
}
void Physics::removeJoint(JointId id) {
  if (!impl_) return;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end()) return;
  if (it->second.c) impl_->sys.RemoveConstraint(it->second.c);
  impl_->joints.erase(it);
}
void Physics::Impl::removeJointsOn(BodyID b) {
  for (auto it = joints.begin(); it != joints.end();) {
    if (it->second.a == b || it->second.b == b) {
      if (it->second.c) sys.RemoveConstraint(it->second.c);
      it = joints.erase(it);
    } else ++it;
  }
}
bool Physics::jointExists(JointId id) const {
  if (!impl_) return false;
  auto it = impl_->joints.find(id);
  return it != impl_->joints.end() && it->second.c;
}
int Physics::jointCount() const { return impl_ ? (int)impl_->joints.size() : 0; }
void Physics::setJointMotor(JointId id, MotorMode m, float target) {
  if (!impl_) return;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end() || !it->second.c) return;
  JointImpl& j = it->second;
  EMotorState st = m == MotorMode::Velocity ? EMotorState::Velocity : m == MotorMode::Position ? EMotorState::Position : EMotorState::Off;
  if (j.type == JointType::Hinge) {
    auto* h = static_cast<HingeConstraint*>(j.c.GetPtr());
    h->SetMotorState(st);
    if (m == MotorMode::Velocity) h->SetTargetAngularVelocity(target);
    else if (m == MotorMode::Position) h->SetTargetAngle(target);
  } else if (j.type == JointType::Slider) {
    auto* s = static_cast<SliderConstraint*>(j.c.GetPtr());
    s->SetMotorState(st);
    if (m == MotorMode::Velocity) s->SetTargetVelocity(target);
    else if (m == MotorMode::Position) s->SetTargetPosition(target);
  } else return;
  impl_->bi().ActivateBody(j.a);
  if (!j.b.IsInvalid()) impl_->bi().ActivateBody(j.b);
}
float Physics::jointValue(JointId id) const {
  if (!impl_) return 0;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end() || !it->second.c) return 0;
  const JointImpl& j = it->second;
  if (j.type == JointType::Hinge) return static_cast<const HingeConstraint*>(j.c.GetPtr())->GetCurrentAngle();
  if (j.type == JointType::Slider) return static_cast<const SliderConstraint*>(j.c.GetPtr())->GetCurrentPosition();
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  RVec3 wa = bi.GetWorldTransform(j.a) * j.la;
  RVec3 wb = j.b.IsInvalid() ? j.lbW : bi.GetWorldTransform(j.b) * j.lb;
  RVec3 dw = wa - wb;
  return (float)glm::length(dvec3(dw.GetX(), dw.GetY(), dw.GetZ()));
}
void Physics::Impl::checkJoints(float h) {
  for (auto& [id, j] : joints) {
    if (!j.c || (j.breakForce <= 0 && j.breakTorque <= 0)) continue;
    float f = 0, t = 0;
    TwoBodyConstraint* c = j.c.GetPtr();
    switch (j.type) {
      case JointType::Fixed:
        f = static_cast<FixedConstraint*>(c)->GetTotalLambdaPosition().Length();
        t = static_cast<FixedConstraint*>(c)->GetTotalLambdaRotation().Length();
        break;
      case JointType::Point: f = static_cast<PointConstraint*>(c)->GetTotalLambdaPosition().Length(); break;
      case JointType::Hinge: {
        auto* hc = static_cast<HingeConstraint*>(c);
        auto r = hc->GetTotalLambdaRotation();
        f = hc->GetTotalLambdaPosition().Length();
        t = std::sqrt(r[0] * r[0] + r[1] * r[1]) + std::abs(hc->GetTotalLambdaRotationLimits());
        break;
      }
      case JointType::Slider: {
        auto* sc = static_cast<SliderConstraint*>(c);
        auto p = sc->GetTotalLambdaPosition();
        f = std::sqrt(p[0] * p[0] + p[1] * p[1]) + std::abs(sc->GetTotalLambdaPositionLimits());
        t = sc->GetTotalLambdaRotation().Length();
        break;
      }
      case JointType::Distance: f = std::abs(static_cast<DistanceConstraint*>(c)->GetTotalLambdaPosition()); break;
      case JointType::Cone:
        f = static_cast<ConeConstraint*>(c)->GetTotalLambdaPosition().Length();
        t = std::abs(static_cast<ConeConstraint*>(c)->GetTotalLambdaRotation());
        break;
    }
    f /= h;
    t /= h;
    bool byF = j.breakForce > 0 && f > j.breakForce, byT = j.breakTorque > 0 && t > j.breakTorque;
    if (!byF && !byT) continue;
    sys.RemoveConstraint(j.c);
    j.c = nullptr;
    ContactEvent e;
    e.kind = ContactKind::JointBreak;
    e.bodyA = j.a.GetIndexAndSequenceNumber();
    e.bodyB = j.b.IsInvalid() ? NO_BODY : j.b.GetIndexAndSequenceNumber();
    e.userA = j.user;
    e.impulse = byF ? f : t;
    e.joint = id;
    BodyLockRead lock(sys.GetBodyLockInterface(), j.a);
    if (lock.Succeeded()) e.point = toD(lock.GetBody().GetCenterOfMassPosition());
    std::lock_guard lk(cmu);
    pending.push_back(e);
  }
}

// ---- vehicles -------------------------------------------------------------------------------------------------------
static void scaleCurve(LinearCurve& c, float k) {
  for (auto& p : c.mPoints) p.mY *= k;
}

BodyId Physics::addVehicle(const VehicleDesc& d) {
  if (!impl_) return NO_BODY;
  BodyInterface& bi = impl_->bi();
  vec3 hs = glm::max(d.halfSize, vec3(0.05f));
  RefConst<Shape> box = new BoxShape(toJ(hs), std::min(cDefaultConvexRadius, glm::min(hs.x, glm::min(hs.y, hs.z)) * 0.5f));
  auto sr = OffsetCenterOfMassShapeSettings(toJ(d.comOffset), box).Create();
  if (sr.HasError()) return NO_BODY;
  BodyCreationSettings s(sr.Get(), toR(d.pos), toQ(d.rot), EMotionType::Dynamic, OL(PhysLayer::Vehicle));
  s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
  s.mMassPropertiesOverride.mMass = std::max(1.0f, d.mass);
  s.mGravityFactor = 0;   // the vehicle applies gravityAt itself (OverrideGravity, every step)
  s.mFriction = d.friction;
  s.mUserData = d.user;
  Body* body = bi.CreateBody(s);
  if (!body) return NO_BODY;
  BodyID id = body->GetID();
  bi.AddBody(id, EActivation::Activate);

  VehicleConstraintSettings vs;
  vs.mUp = Vec3::sAxisY();
  vs.mForward = Vec3(0, 0, -1);
  vs.mMaxPitchRollAngle = std::clamp(d.maxPitchRoll, 0.1f, JPH_PI);
  const Vec3 down(0, -1, 0);
  auto baseWheel = [&](WheelSettings* w, Vec3 pos) {
    w->mPosition = pos;
    w->mSuspensionDirection = down;
    w->mSteeringAxis = Vec3::sAxisY();
    w->mWheelUp = Vec3::sAxisY();
    w->mWheelForward = Vec3(0, 0, -1);
    w->mSuspensionMinLength = std::min(d.suspMin, d.suspMax);
    w->mSuspensionMaxLength = std::max(d.suspMin, d.suspMax);
    w->mSuspensionSpring = SpringSettings(ESpringMode::FrequencyAndDamping, d.suspFrequency, d.suspDamping);
    w->mRadius = d.wheelRadius;
    w->mWidth = d.wheelWidth;
  };
  float wheelMass = std::clamp(d.mass * 0.015f, 6.0f, 150.0f);
  auto wvWheel = [&](Vec3 pos, bool steer, bool handbrake) {
    auto* w = new WheelSettingsWV;
    baseWheel(w, pos);
    w->mInertia = 0.5f * wheelMass * d.wheelRadius * d.wheelRadius;
    w->mMaxSteerAngle = steer ? d.maxSteer : 0.0f;
    w->mMaxBrakeTorque = d.brakeTorque;
    w->mMaxHandBrakeTorque = handbrake ? d.handbrakeTorque : 0.0f;
    scaleCurve(w->mLongitudinalFriction, d.grip);
    scaleCurve(w->mLateralFriction, d.grip);
    vs.mWheels.push_back(w);
    return w;
  };
  auto setEngine = [&](VehicleEngineSettings& e, VehicleTransmissionSettings& t) {
    e.mMaxTorque = d.maxTorque;
    e.mMinRPM = d.minRpm;
    e.mMaxRPM = std::max(d.maxRpm, d.minRpm + 100);
    t.mMode = d.autoGear ? ETransmissionMode::Auto : ETransmissionMode::Manual;
    if (!d.gears.empty()) {
      t.mGearRatios.clear();
      for (float g : d.gears) t.mGearRatios.push_back(g);
    }
    t.mReverseGearRatios = {d.reverseGear < 0 ? d.reverseGear : -d.reverseGear};
    t.mShiftUpRPM = d.shiftUpRpm;
    t.mShiftDownRPM = d.shiftDownRpm;
    t.mClutchStrength = d.clutchStrength;
  };
  float collideRadiusFraction = 0.1f;
  if (d.type == VehicleType::Motorcycle) {
    const float caster = 0.45f;
    auto* front = wvWheel(Vec3(0, d.wheelY, -d.frontAxle), true, false);
    front->mSuspensionDirection = Vec3(0, -1, -std::tan(caster)).Normalized();
    front->mSteeringAxis = front->mWheelUp = -front->mSuspensionDirection;
    wvWheel(Vec3(0, d.wheelY, d.rearAxle), false, true);
    auto* c = new MotorcycleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    c->mDifferentials.resize(1);
    c->mDifferentials[0].mLeftWheel = -1;
    c->mDifferentials[0].mRightWheel = 1;
    c->mDifferentials[0].mDifferentialRatio = d.finalDrive;
    vs.mController = c;
    collideRadiusFraction = 1.0f;   // rounded tyre
  } else if (d.type == VehicleType::Tracked) {
    int n = std::clamp(d.axles, 3, 12);
    auto* c = new TrackedVehicleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    for (int t = 0; t < 2; t++) {   // 0 left (-X), 1 right (+X)
      VehicleTrackSettings& tr = c->mTracks[t];
      tr.mWheels.clear();
      for (int i = 0; i < n; i++) {
        float z = glm::mix(-d.frontAxle, d.rearAxle, i / float(n - 1));
        bool idler = i == 0 || i == n - 1;
        auto* w = new WheelSettingsTV;
        baseWheel(w, Vec3(t == 0 ? -d.trackWidth : d.trackWidth, d.wheelY + (idler ? 0.25f * d.wheelRadius : 0.0f), z));
        if (idler) w->mSuspensionMaxLength = w->mSuspensionMinLength;
        w->mLongitudinalFriction *= d.grip;
        w->mLateralFriction *= d.grip;
        tr.mWheels.push_back((uint)vs.mWheels.size());
        vs.mWheels.push_back(w);
      }
      tr.mDrivenWheel = tr.mWheels.back();   // the rear sprocket
      tr.mMaxBrakeTorque = d.brakeTorque * 10;
      tr.mDifferentialRatio = d.finalDrive;
    }
    vs.mController = c;
  } else {
    int axles = std::clamp(d.axles, 1, 8);
    std::vector<int> driven;
    for (int a = 0; a < axles; a++) {
      float z = axles == 1 ? 0.0f : glm::mix(-d.frontAxle, d.rearAxle, a / float(axles - 1));
      bool steer = a == 0 || (axles >= 4 && a == 1);
      bool rear = a == axles - 1 || (axles >= 3 && a == axles - 2);
      for (int side = 0; side < 2; side++) wvWheel(Vec3(side == 0 ? -d.trackWidth : d.trackWidth, d.wheelY, z), steer, rear);
      bool drive = d.drive == DriveType::AllWheel || (d.drive == DriveType::FrontWheel && a == 0) || (d.drive == DriveType::RearWheel && rear);
      if (drive) driven.push_back(a);
      if (d.antiRoll > 0) {
        VehicleAntiRollBar bar;
        bar.mLeftWheel = 2 * a;
        bar.mRightWheel = 2 * a + 1;
        bar.mStiffness = d.antiRoll;
        vs.mAntiRollBars.push_back(bar);
      }
    }
    auto* c = new WheeledVehicleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    for (int a : driven) {
      VehicleDifferentialSettings ds;
      ds.mLeftWheel = 2 * a;
      ds.mRightWheel = 2 * a + 1;
      ds.mDifferentialRatio = d.finalDrive;
      ds.mLimitedSlipRatio = d.limitedSlip;
      ds.mEngineTorqueRatio = 1.0f / driven.size();
      c->mDifferentials.push_back(ds);
    }
    c->mDifferentialLimitedSlipRatio = d.limitedSlip;
    vs.mController = c;
  }

  auto v = std::make_unique<VehicleImpl>();
  v->body = id;
  v->type = d.type;
  v->c = new VehicleConstraint(*body, vs);
  v->c->SetVehicleCollisionTester(new VehicleCollisionTesterCastCylinder(OL(PhysLayer::Vehicle), collideRadiusFraction));
  Physics* P = this;
  v->c->OverrideGravity(toJ(gravityOf(this, d.pos)));
  v->c->SetPreStepCallback([P](VehicleConstraint& vc, const PhysicsStepListenerContext&) {   // gravity of a round planet
    vc.OverrideGravity(toJ(gravityOf(P, toD(vc.GetVehicleBody()->GetCenterOfMassPosition()))));
  });
  if (d.type == VehicleType::Tracked) static_cast<TrackedVehicleController*>(v->c->GetController())->SetDriverInput(0, 1, 1, 0);
  impl_->sys.AddConstraint(v->c);
  impl_->sys.AddStepListener(v->c);
  u32 key = id.GetIndexAndSequenceNumber();
  impl_->vehicleBodies.insert(key);
  impl_->vehicles[key] = std::move(v);
  return key;
}

void Physics::Impl::removeVehicle(BodyId id) {
  auto it = vehicles.find(id);
  if (it == vehicles.end()) return;
  sys.RemoveStepListener(it->second->c);
  sys.RemoveConstraint(it->second->c);
  vehicles.erase(it);
  vehicleBodies.erase(id);
}
bool Physics::isVehicle(BodyId id) const { return impl_ && impl_->vehicles.count(id); }
int Physics::vehicleCount() const { return impl_ ? (int)impl_->vehicles.size() : 0; }

void Physics::setVehicleInput(BodyId id, float th, float st, float br, float hb) {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return;
  th = std::clamp(th, -1.0f, 1.0f), st = std::clamp(st, -1.0f, 1.0f), br = std::clamp(br, 0.0f, 1.0f), hb = std::clamp(hb, 0.0f, 1.0f);
  bool changed = th != v->throttle || st != v->steer || br != v->brake || hb != v->handbrake;
  v->throttle = th, v->steer = st, v->brake = br, v->handbrake = hb;
  VehicleController* c = v->c->GetController();
  if (v->type == VehicleType::Tracked) {
    float fwd = th, left = 1, right = 1, brake = std::max(br, hb);
    if (std::abs(st) > 0.05f) {
      Vec3 vel = impl_->bi().GetLinearVelocity(v->body);
      float speed = vel.Dot(impl_->bi().GetRotation(v->body) * Vec3(0, 0, -1));
      if (brake == 0 && std::abs(th) < 0.05f && std::abs(speed) < 1.5f) {   // pivot turn on the spot
        fwd = std::abs(st);
        (st > 0 ? right : left) = -1;
      } else (st > 0 ? right : left) = 1.0f - 0.5f * std::abs(st);
    }
    static_cast<TrackedVehicleController*>(c)->SetDriverInput(fwd, left, right, brake);
  } else static_cast<WheeledVehicleController*>(c)->SetDriverInput(th, st, br, hb);
  if (changed && (th != 0 || st != 0 || hb < 0.5f)) impl_->bi().ActivateBody(v->body);
}

void Physics::setVehicleGear(BodyId id, int gear) {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return;
  VehicleTransmission& t = v->type == VehicleType::Tracked ? static_cast<TrackedVehicleController*>(v->c->GetController())->GetTransmission()
                                                            : static_cast<WheeledVehicleController*>(v->c->GetController())->GetTransmission();
  t.Set(std::clamp(gear, -1, (int)t.mGearRatios.size()), 1.0f);
  impl_->bi().ActivateBody(v->body);
}

bool Physics::vehicleTelemetry(BodyId id, VehicleTelemetry& t) const {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return false;
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  t.speed = bi.GetLinearVelocity(v->body).Dot(bi.GetRotation(v->body) * Vec3(0, 0, -1));
  const VehicleController* c = v->c->GetController();
  const VehicleEngine* eng;
  const VehicleTransmission* tr;
  if (v->type == VehicleType::Tracked) {
    eng = &static_cast<const TrackedVehicleController*>(c)->GetEngine();
    tr = &static_cast<const TrackedVehicleController*>(c)->GetTransmission();
  } else {
    eng = &static_cast<const WheeledVehicleController*>(c)->GetEngine();
    tr = &static_cast<const WheeledVehicleController*>(c)->GetTransmission();
  }
  t.rpm = eng->GetCurrentRPM();
  t.gear = tr->GetCurrentGear();
  t.shifting = tr->IsSwitchingGear();
  t.throttle = v->throttle, t.steer = v->steer, t.brake = v->brake, t.handbrake = v->handbrake;
  t.wheelsOnGround = 0;
  t.wheels.clear();
  const Wheels& ws = v->c->GetWheels();
  for (uint i = 0; i < ws.size(); i++) {
    const Wheel* w = ws[i];
    WheelState s;
    s.contact = w->HasContact();
    if (s.contact) {
      t.wheelsOnGround++;
      s.groundUser = bi.GetUserData(w->GetContactBodyID());
    }
    s.suspension = w->GetSuspensionLength();
    s.angularVelocity = w->GetAngularVelocity();
    s.radius = w->GetSettings()->mRadius;
    s.width = w->GetSettings()->mWidth;
    if (v->type != VehicleType::Tracked) {
      s.slipLong = static_cast<const WheelWV*>(w)->mLongitudinalSlip;
      s.slipLat = static_cast<const WheelWV*>(w)->mLateralSlip;
    }
    Mat44 m = v->c->GetWheelLocalTransform(i, Vec3::sAxisY(), Vec3::sAxisX());
    s.localPos = toF(m.GetTranslation());
    Quat q = m.GetQuaternion().Normalized();
    s.localRot = quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
    t.wheels.push_back(s);
  }
  return true;
}

// ---- characters -----------------------------------------------------------------------------------------------------
// ---- ragdolls -------------------------------------------------------------------------------------------------------
RagdollId Physics::addRagdoll(const RagdollDesc& d) {
  if (!impl_ || d.parts.empty()) return NO_RAGDOLL;
  Ref<RagdollSettings> rs = new RagdollSettings();
  rs->mSkeleton = new Skeleton();
  RVec3 origin = toR(d.parts[0].pos);
  std::vector<Mat44> mats;
  ObjectLayer layer = OL(d.layer == PhysLayer::Auto ? PhysLayer::Dynamic : d.layer);
  for (size_t i = 0; i < d.parts.size(); i++) {
    const RagdollPartDesc& p = d.parts[i];
    int parent = p.parent >= 0 && p.parent < (int)i ? p.parent : -1;
    rs->mSkeleton->AddJoint(std::to_string(i), parent);
    Ref<CapsuleShape> cap = new CapsuleShape(std::max(p.halfHeight, 0.002f), std::max(p.radius, 0.004f));
    cap->SetDensity(std::max(d.density, 1.0f));
    RagdollSettings::Part part;
    part.SetShape(cap);
    part.mPosition = toR(p.pos);
    part.mRotation = toQ(p.rot);
    part.mMotionType = EMotionType::Dynamic;
    part.mObjectLayer = layer;
    part.mMotionQuality = EMotionQuality::LinearCast;   // thin limbs must not tunnel through the ground
    part.mFriction = d.friction;
    part.mRestitution = d.restitution;
    part.mLinearDamping = d.linearDamping;
    part.mAngularDamping = d.angularDamping;
    part.mLinearVelocity = toJ(p.velocity);
    part.mAngularVelocity = toJ(p.angularVelocity);
    if (parent >= 0) {
      Ref<SwingTwistConstraintSettings> c = new SwingTwistConstraintSettings();
      c->mSpace = EConstraintSpace::LocalToBodyCOM;
      c->mPosition1 = RVec3(p.pivotParent.x, p.pivotParent.y, p.pivotParent.z);
      c->mTwistAxis1 = toJ(p.frameParent * vec3(1, 0, 0)).Normalized();
      c->mPlaneAxis1 = toJ(p.frameParent * vec3(0, 1, 0)).Normalized();
      c->mPosition2 = RVec3(p.pivotSelf.x, p.pivotSelf.y, p.pivotSelf.z);
      c->mTwistAxis2 = toJ(p.frameSelf * vec3(1, 0, 0)).Normalized();
      c->mPlaneAxis2 = toJ(p.frameSelf * vec3(0, 1, 0)).Normalized();
      c->mNormalHalfConeAngle = c->mPlaneHalfConeAngle = std::clamp(p.swing, 0.01f, 3.0f);
      c->mTwistMinAngle = std::clamp(p.twistMin, -3.1f, 0.0f);
      c->mTwistMaxAngle = std::clamp(p.twistMax, 0.0f, 3.1f);
      c->mMaxFrictionTorque = p.jointFriction;
      part.mToParent = c;
    }
    rs->mParts.push_back(part);
    mats.push_back(Mat44::sRotationTranslation(toQ(p.rot), Vec3(toR(p.pos) - origin)));
  }
  rs->Stabilize();
  rs->DisableParentChildCollisions(mats.data(), 0.0f);   // parents, and parts touching in the starting pose
  rs->CalculateBodyIndexToConstraintIndex();
  RagdollId id = impl_->nextRagdoll++;
  Ragdoll* r = rs->CreateRagdoll((CollisionGroup::GroupID)id, d.user, &impl_->sys);
  if (!r) return NO_RAGDOLL;
  r->AddToPhysicsSystem(EActivation::Activate);
  impl_->ragdolls[id] = r;
  return id;
}
void Physics::removeRagdoll(RagdollId id) {
  if (!impl_) return;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return;
  it->second->RemoveFromPhysicsSystem();
  impl_->ragdolls.erase(it);
}
bool Physics::ragdollExists(RagdollId id) const { return impl_ && impl_->ragdolls.count(id); }
int Physics::ragdollCount() const { return impl_ ? (int)impl_->ragdolls.size() : 0; }
bool Physics::ragdollPose(RagdollId id, std::vector<dvec3>& pos, std::vector<dquat>& rot) const {
  if (!impl_) return false;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return false;
  const Ragdoll& r = *it->second;
  size_t n = r.GetBodyCount();
  pos.resize(n), rot.resize(n);
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  for (size_t i = 0; i < n; i++) {
    RVec3 p;
    Quat q;
    bi.GetPositionAndRotation(r.GetBodyID((int)i), p, q);
    pos[i] = toD(p);
    rot[i] = fromQ(q);
  }
  return true;
}
void Physics::ragdollImpulse(RagdollId id, int part, vec3 imp) {
  if (!impl_) return;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return;
  Ragdoll& r = *it->second;
  BodyInterface& bi = impl_->bi();
  if (part >= 0) {
    if (part < (int)r.GetBodyCount()) bi.AddImpulse(r.GetBodyID(part), toJ(imp));
    return;
  }
  float total = 0;
  for (size_t i = 0; i < r.GetBodyCount(); i++) total += mass(r.GetBodyID((int)i).GetIndexAndSequenceNumber());
  if (total <= 0) return;
  for (size_t i = 0; i < r.GetBodyCount(); i++) {
    BodyID b = r.GetBodyID((int)i);
    bi.AddImpulse(b, toJ(imp * (mass(b.GetIndexAndSequenceNumber()) / total)));
  }
}
BodyId Physics::ragdollBody(RagdollId id, int part) const {
  if (!impl_) return NO_BODY;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end() || part < 0 || part >= (int)it->second->GetBodyCount()) return NO_BODY;
  return it->second->GetBodyID(part).GetIndexAndSequenceNumber();
}

Character* Physics::createCharacter(dvec3 pos, float height, float radius, u64 user) {
  if (!impl_) return nullptr;
  float halfCyl = std::max(0.05f, height * 0.5f - radius);
  Ref<CharacterVirtualSettings> s = new CharacterVirtualSettings();
  s->mShape = new CapsuleShape(halfCyl, radius);
  s->mInnerBodyShape = s->mShape;
  s->mInnerBodyLayer = OL(PhysLayer::Character);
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
  c->cv = new CharacterVirtual(s, toR(pos), Quat::sIdentity(), user, &impl_->sys);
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

// ---- debug drawing --------------------------------------------------------------------------------------------------
class NearFilter final : public BodyDrawFilter {
 public:
  Vec3 c;
  float r2;
  bool terrain;
  bool ShouldDraw(const Body& b) const override {
    if (!terrain && b.IsStatic() && b.GetUserData() == 0) return false;   // terrain chunk colliders
    AABox bb = b.GetWorldSpaceBounds();
    if (bb.Contains(c)) return false;   // the viewer is inside it (a first-person camera in its own capsule)
    return (bb.GetClosestPoint(c) - c).LengthSq() < r2;
  }
};
void Physics::debugDraw(const PhysicsDebug& o, const DebugLineFn& line) {
  if (!impl_) return;
  if (!impl_->dbg) impl_->dbg = std::make_unique<DbgRenderer>();
  DbgRenderer& r = *impl_->dbg;
  r.fn = &line;
  r.SetCameraPos(toR(o.center));
  if (o.shapes || o.velocities) {
    BodyManager::DrawSettings ds;
    ds.mDrawShape = o.shapes;
    ds.mDrawShapeWireframe = true;
    ds.mDrawShapeColor = o.sleeping ? BodyManager::EShapeColor::SleepColor : BodyManager::EShapeColor::MotionTypeColor;
    ds.mDrawVelocity = o.velocities;
    NearFilter f;
    f.c = toJ(o.center - g_origin);
    f.r2 = (float)(o.radius * o.radius);
    f.terrain = o.terrain;
    impl_->sys.DrawBodies(ds, &r, &f);
  }
  if (o.joints) {
    impl_->sys.DrawConstraints(&r);
    impl_->sys.DrawConstraintLimits(&r);
  }
  if (o.contacts) {
    std::lock_guard lk(impl_->cmu);
    for (auto& [p, n] : impl_->dbgContacts) {
      dvec3 c = toD(p), nn = dvec3(toF(n));
      line(c, c + nn * 0.4, vec4(1, 0.9f, 0.1f, 1));
      line(c - dvec3(0.06, 0, 0), c + dvec3(0.06, 0, 0), vec4(1, 0.3f, 0.1f, 1));
      line(c - dvec3(0, 0.06, 0), c + dvec3(0, 0.06, 0), vec4(1, 0.3f, 0.1f, 1));
      line(c - dvec3(0, 0, 0.06), c + dvec3(0, 0, 0.06), vec4(1, 0.3f, 0.1f, 1));
    }
  }
  r.fn = nullptr;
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
ShapePtr makeBoxesShape(const std::vector<VoxelGrid::Box>& boxes, float voxel) {
  if (boxes.empty()) return nullptr;
  auto box = [&](const VoxelGrid::Box& b) {
    vec3 mn = vec3(b.a) * voxel, mx = vec3(b.b + 1) * voxel, h = (mx - mn) * 0.5f;
    float m = std::min(h.x, std::min(h.y, h.z));
    return std::pair<Vec3, Ref<Shape>>(toJ((mn + mx) * 0.5f), new BoxShape(toJ(h), std::min(cDefaultConvexRadius, m * 0.5f)));
  };
  auto p = std::make_shared<PhysShape>();
  if (boxes.size() == 1) {
    auto [c, sh] = box(boxes[0]);
    p->s = new RotatedTranslatedShape(c, Quat::sIdentity(), sh);
    return p;
  }
  StaticCompoundShapeSettings s;
  for (auto& b : boxes) {
    auto [c, sh] = box(b);
    s.AddShape(c, Quat::sIdentity(), sh);
  }
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  p->s = r.Get();
  return p;
}
ShapePtr makeCompoundShape(const std::vector<ShapePtr>& parts, vec3* com) {
  StaticCompoundShapeSettings s;
  const PhysShape* only = nullptr;
  int n = 0;
  for (auto& part : parts)
    if (part && part->s) s.AddShape(Vec3::sZero(), Quat::sIdentity(), part->s), only = part.get(), n++;
  if (!n) return nullptr;
  auto p = std::make_shared<PhysShape>();
  if (n == 1) p->s = only->s;
  else {
    auto r = s.Create();
    if (r.HasError()) return nullptr;
    p->s = r.Get();
  }
  if (com) *com = toF(p->s->GetCenterOfMass());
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
