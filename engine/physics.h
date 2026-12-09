// physics.h: Jolt Physics behind a small API (no Jolt types leak out, so the game module never needs Jolt headers).
// One physics world simulates the "active frame": the planet the player is on (its local, rotating frame: terrain is
// static there). Gravity is a function of position (toward the planet's centre, inverse square), applied per body.
// Characters are Jolt CharacterVirtual capsules whose "up" follows gravity, so they walk all the way round a planet.
// Shapes can be built on worker threads (terrain chunks build their colliders while they mesh).
#pragma once
#include "voxel.h"

namespace kosmos {

using BodyId = u32;
constexpr BodyId NO_BODY = 0xffffffffu;

class PhysShape;   // a Jolt shape (ref-counted)
using ShapePtr = std::shared_ptr<PhysShape>;
ShapePtr makeMeshShape(const MeshData& m);   // uses the solid part (no skirts). Thread-safe.
ShapePtr makeBoxShape(vec3 halfExtents);
ShapePtr makeSphereShape(float radius);
ShapePtr makeCapsuleShape(float halfHeight, float radius);
ShapePtr makeGridShape(const VoxelGrid& g, vec3* centerOfMass = nullptr);   // compound of the grid's greedy boxes

enum class Motion : u8 { Static, Kinematic, Dynamic };
struct BodyDesc {
  ShapePtr shape;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  Motion motion = Motion::Dynamic;
  float density = 1000;     // kg/m3 (mass comes from shape volume)
  float friction = 0.6f, restitution = 0.15f;
  u64 user = 0;             // the owning entity id
};
struct RayHit {
  BodyId body = NO_BODY;
  u64 user = 0;
  dvec3 pos{0};
  vec3 normal{0, 1, 0};
  double dist = 0;
};

class Character {   // walking capsule
 public:
  virtual ~Character() = default;
  // move: desired horizontal velocity (m/s, any direction: the up part is dropped). jump: jump this frame.
  // jet: upward thrust acceleration (m/s^2) while held (jetpack), 0 = none.
  virtual void update(float dt, vec3 moveVelocity, bool jump, float jet) = 0;
  virtual dvec3 position() const = 0;      // capsule centre
  virtual void setPosition(dvec3 p) = 0;
  virtual vec3 velocity() const = 0;
  virtual void setVelocity(vec3 v) = 0;
  virtual bool onGround() const = 0;
  virtual vec3 up() const = 0;
  float height = 1.8f, radius = 0.35f, jumpSpeed = 5.0f;
};

class Physics {
 public:
  bool init();
  void shutdown();
  bool ready() const { return impl_ != nullptr; }
  void clear();                              // remove every body and character
  void step(float dt);                       // fixed 60 Hz substeps
  BodyId add(const BodyDesc& d);
  void remove(BodyId id);
  void setShape(BodyId id, ShapePtr s);
  bool transform(BodyId id, dvec3& pos, dquat& rot) const;
  void setTransform(BodyId id, dvec3 pos, dquat rot, bool wake = true);
  vec3 velocity(BodyId id) const;
  void setVelocity(BodyId id, vec3 v);
  void addImpulse(BodyId id, vec3 impulse);
  bool isActive(BodyId id) const;
  void wakeIn(dvec3 mn, dvec3 mx);
  bool raycast(dvec3 origin, vec3 dir, double maxDist, RayHit& hit, BodyId ignore = NO_BODY) const;
  Character* createCharacter(dvec3 pos, float height = 1.8f, float radius = 0.35f);
  void destroyCharacter(Character* c);
  int bodyCount() const;
  int activeCount() const;
  // gravity at a position of the active frame. Default: none (space). Planets set it.
  std::function<dvec3(dvec3)> gravityAt = [](dvec3) { return dvec3(0); };
  struct Impl;
 private:
  Impl* impl_ = nullptr;
  double accum_ = 0;
};
Physics& physics();

}  // namespace kosmos
