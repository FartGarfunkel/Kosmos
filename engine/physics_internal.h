// physics_internal.h: what physics.cpp, physics_character.cpp and physics_vehicle.cpp share (Jolt types). Nothing
// outside physics*.cpp includes this: the rest of the engine sees only physics.h.
#pragma once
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
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>

#include <algorithm>
#include <climits>
#include <mutex>
#include <unordered_set>

namespace kosmos {

class PhysShape {
 public:
  JPH::RefConst<JPH::Shape> s;
};

// Floating origin (Physics::setOrigin): Jolt positions = frame positions - the world's origin (each Physics world has
// its own: Impl::origin). Only Impl::toR/toD (positions) apply it; directions, velocities and differences never do.
inline JPH::Vec3 toJ(vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
inline JPH::Vec3 toJ(dvec3 v) { return JPH::Vec3((float)v.x, (float)v.y, (float)v.z); }
inline vec3 toF(JPH::Vec3Arg v) { return vec3(v.GetX(), v.GetY(), v.GetZ()); }
inline JPH::Quat toQ(dquat q) { return JPH::Quat((float)q.x, (float)q.y, (float)q.z, (float)q.w).Normalized(); }
inline dquat fromQ(JPH::QuatArg q) { return dquat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }
dvec3 gravityOf(const Physics* P, dvec3 p);   // gravityAt, never NaN/inf

// layers: object layer = PhysLayer value; one extra layer (NONE) collides with nothing (disabled characters)
constexpr int NUM_LAYERS = (int)PhysLayer::Count + 1;
constexpr JPH::ObjectLayer L_NONE = (JPH::ObjectLayer)PhysLayer::Count;
inline JPH::ObjectLayer OL(PhysLayer l) { return (JPH::ObjectLayer)l; }

// query filters
class QLayers final : public JPH::ObjectLayerFilter {
 public:
  u32 bits;
  explicit QLayers(u32 b) : bits(b) {}
  bool ShouldCollide(JPH::ObjectLayer l) const override { return l != L_NONE && ((bits >> l) & 1u); }
};
class QBodies final : public JPH::BodyFilter {
 public:
  JPH::BodyID ignore;
  bool sensors;
  const std::vector<BodyId>* more;   // (polishC) QueryFilter::ignoreMore
  explicit QBodies(const QueryFilter& f) : ignore(f.ignore == NO_BODY ? JPH::BodyID() : JPH::BodyID(f.ignore)), sensors(f.sensors), more(&f.ignoreMore) {}
  bool ShouldCollide(const JPH::BodyID& id) const override {
    if (id == ignore) return false;
    for (BodyId b : *more)
      if (id == JPH::BodyID(b)) return false;
    return true;
  }
  bool ShouldCollideLocked(const JPH::Body& b) const override { return sensors || !b.IsSensor(); }
};

// a surface on mesh triangles (terrain): Jolt keeps a material per triangle, we keep our surface index in it
class SurfaceMat final : public JPH::PhysicsMaterial {
 public:
  int index = -1;
};
const SurfaceMat* surfaceMat(int index);   // one per surface index (made once, never freed: shapes keep pointers)
int surfaceIndexOf(const JPH::Body& b, const JPH::SubShapeID& sub);   // the triangle's surface, -1 if none

struct LayerMasks {
  u32 mask[NUM_LAYERS] = {};
  u32 bpMask[4] = {};
  void set(int a, int b, bool on);
  void defaults();
};
class BPLayers final : public JPH::BroadPhaseLayerInterface {
 public:
  JPH::uint GetNumBroadPhaseLayers() const override { return 4; }
  JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override;
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l) const override;
#endif
};
class ObjVsBP final : public JPH::ObjectVsBroadPhaseLayerFilter {
 public:
  const LayerMasks* m = nullptr;
  bool ShouldCollide(JPH::ObjectLayer o, JPH::BroadPhaseLayer b) const override { return (m->mask[o] & m->bpMask[b.GetValue() & 3]) != 0; }
};
class ObjPairs final : public JPH::ObjectLayerPairFilter {
 public:
  const LayerMasks* m = nullptr;
  bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return (m->mask[a] >> b) & 1u; }
};

struct VehicleImpl {
  JPH::Ref<JPH::VehicleConstraint> c;
  std::unique_ptr<QLayers> wheelLayers;   // what the wheel casts may hit (outlives the tester that points at it)
  JPH::BodyID body;
  VehicleType type = VehicleType::Wheeled;
  float throttle = 0, steer = 0, brake = 0, handbrake = 0;
};
struct JointImpl {
  JPH::Ref<JPH::TwoBodyConstraint> c;   // null once broken
  JointType type = JointType::Fixed;
  JPH::BodyID a, b;
  JPH::Vec3 la = JPH::Vec3::sZero(), lb = JPH::Vec3::sZero();   // anchors in each body's frame (b invalid: lbW is the world point)
  JPH::RVec3 lbW = JPH::RVec3::sZero();
  float breakForce = 0, breakTorque = 0;
  u64 user = 0;
};
struct ContactPair {
  int n = 0;
  u64 ua = 0, ub = 0;
  bool sensor = false;
};
inline u64 pairKey(JPH::BodyID a, JPH::BodyID b) {
  u32 x = a.GetIndexAndSequenceNumber(), y = b.GetIndexAndSequenceNumber();
  if (x > y) std::swap(x, y);
  return ((u64)x << 32) | y;
}
struct PrevPose {   // a body's pose before the last fixed step (drawn poses interpolate from it)
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  u64 step = 0;     // the step it was taken before
};

struct CharacterImpl;
class DbgRenderer;
struct Physics::Impl : public JPH::PhysicsStepListener, public JPH::ContactListener {
  LayerMasks masks;
  BPLayers bp;
  ObjVsBP ovb;
  ObjPairs op;
  JPH::PhysicsSystem sys;
  std::unique_ptr<JPH::TempAllocatorImpl> temp;
  std::unique_ptr<JPH::JobSystemThreadPool> ownJobs;
  JPH::JobSystem* jobs = nullptr;   // ownJobs, or the main world's (sub-worlds share its threads)
  dvec3 origin{0};                  // floating origin (setOrigin)
  JPH::RVec3 toR(dvec3 v) const {
    v -= origin;
    return JPH::RVec3(v.x, v.y, v.z);
  }
  dvec3 toD(JPH::RVec3Arg v) const { return dvec3(v.GetX(), v.GetY(), v.GetZ()) + origin; }
  std::vector<CharacterImpl*> chars;
  std::unordered_map<u32, std::unique_ptr<VehicleImpl>> vehicles;   // by chassis body
  std::unordered_set<u32> vehicleBodies;                            // read by the step listener
  std::unordered_map<JointId, JointImpl> joints;
  JointId nextJoint = 1;
  std::unordered_map<RagdollId, JPH::Ref<JPH::Ragdoll>> ragdolls;
  RagdollId nextRagdoll = 1;
  // contacts (worker threads write under cmu; the main thread reads after the step)
  std::mutex cmu;
  std::unordered_map<u64, ContactPair> pairs;
  std::vector<ContactEvent> pending, events;
  std::vector<std::pair<JPH::RVec3, JPH::Vec3>> dbgContacts;
  std::unique_ptr<DbgRenderer> dbg;
  Physics* owner = nullptr;
  // smooth motion: poses before the last step, of the bodies that moved in it
  std::unordered_map<u32, PrevPose> prev;
  // surfaces of whole bodies (setBodySurface)
  std::unordered_map<u32, int> bodySurfaces;
  // bodies whose shape was replaced since the last step: contacts cached by the step (wheel contact sub-shape ids)
  // still point into the OLD shape, so their triangle can't be looked up in the new one until the next step
  std::unordered_set<u32> reshaped;
  std::vector<std::pair<int, std::function<void(float)>>> stepHooks;
  int nextHook = 1;

  JPH::BodyInterface& bi() { return sys.GetBodyInterface(); }
  VehicleImpl* vehicle(BodyId id) {
    auto it = vehicles.find(id);
    return it == vehicles.end() ? nullptr : it->second.get();
  }
  bool valid(JPH::BodyID id) const {
    if (id.IsInvalid()) return false;
    JPH::BodyLockRead lock(sys.GetBodyLockInterface(), id);
    return lock.Succeeded();
  }
  int surfaceOf(const JPH::Body& b, const JPH::SubShapeID& sub) const;   // triangle material, else the body's

  void OnStep(const JPH::PhysicsStepListenerContext& ctx) override;
  void OnContactAdded(const JPH::Body& b1, const JPH::Body& b2, const JPH::ContactManifold& m, JPH::ContactSettings& cs) override;
  void OnContactPersisted(const JPH::Body&, const JPH::Body&, const JPH::ContactManifold& m, JPH::ContactSettings&) override;
  void OnContactRemoved(const JPH::SubShapeIDPair& sp) override;

  void checkJoints(float h);
  void removeVehicle(BodyId id);
  void removeJointsOn(JPH::BodyID b);
  void capturePrev();   // before a step: where the moving bodies are
};

// characters (physics_character.cpp)
struct CharacterImpl : public Character {
  JPH::Ref<JPH::CharacterVirtual> cv;
  Physics::Impl* P = nullptr;
  CharacterParams prm;
  CharacterInput in;
  CharacterState st;
  bool on = true, crawlLatch = false, pressLatch = false, legacyJump = false, lastJumpIn = false;
  vec3 upv{0, 1, 0};
  dvec3 prevPos{0}, curPos{0};   // before and after the last step (drawPosition)
  u64 curStep = 0;
  JPH::RefConst<JPH::Shape> shapes[3];   // stand, crouch, crawl
  float shapeH = 0, shapeR = 0;          // what they were built for
  int groundSurf = -1;
  u64 groundUsr = 0;
  float waterD = -1e9f;
  void buildShapes();
  bool setStance(Stance s);              // false: no room (a ceiling)
  void substep(float dt);
  void zeroGStep(float dt, dvec3 g);     // flying in zero-G (SuitParams)
  void ledgeStep(float dt, bool pressed); // hanging on a ledge, climbing over it
  // CharacterBase
  void setInput(const CharacterInput& i) override;
  void update(float dt, vec3 mv, bool j, float jt) override;
  void setParams(const CharacterParams& p) override;
  const CharacterParams& params() const override { return prm; }
  dvec3 position() const override;
  dvec3 drawPosition() const override;
  void setPosition(dvec3 p) override;
  void setDrawFrom(dvec3 p) override;
  dvec3 drawFrom() const override;
  Physics* world() const override;
  vec3 velocity() const override;
  void setVelocity(vec3 v) override;
  bool onGround() const override;
  vec3 up() const override { return upv; }
  dvec3 feet() const override;
  float eyeHeight() const override;
  const CharacterState& state() const override { return st; }
  void setState(const CharacterState& s) override;
  int groundSurface() const override { return groundSurf; }
  u64 groundUser() const override { return groundUsr; }
  vec3 groundVelocity() const override;
  float waterDepth() const override { return waterD; }
  BodyId bodyId() const override;
  void setEnabled(bool e) override;
  bool enabled() const override { return on; }
  void simulate(float dt) override;
  void refresh() override;
};

}  // namespace kosmos
