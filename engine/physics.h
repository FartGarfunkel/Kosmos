// physics.h: Jolt Physics behind a small API (no Jolt types leak out, so the game module never needs Jolt headers).
// One physics world simulates the "active frame": the planet the player is on (its local, rotating frame: terrain is
// static there). Gravity is a function of position (toward the planet's centre, inverse square), applied per body;
// `gravityAt` is the single source of gravity (bodies, characters and vehicles all read it).
// Characters are Jolt CharacterVirtual capsules whose "up" follows gravity, so they walk all the way round a planet.
// Shapes can be built on worker threads (terrain chunks build their colliders while they mesh).
//
// Beyond bodies: collision layers + masks, sensors (triggers), contact events (drained on the main thread after each
// step), queries (multi-hit rays, sphere/box casts, overlaps), joints (fixed, point, hinge, slider, distance, cone;
// motors, limits, breakable), wheeled/motorcycle/tracked vehicles (Jolt VehicleConstraint; gravity per vehicle from
// gravityAt, so they drive round planets), buoyancy in a spherical ocean, and debug drawing.
// Scene components that use all this (Vehicle, Joint; RigidBody layer/sensor) are in physics_components.h.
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
ShapePtr makeBoxesShape(const std::vector<VoxelGrid::Box>& boxes, float voxel);   // boxes in voxel units. Thread-safe.
// parts placed as they are (their own coordinates); one part is returned as is. Thread-safe.
ShapePtr makeCompoundShape(const std::vector<ShapePtr>& parts, vec3* centerOfMass = nullptr);

// ---- collision layers -----------------------------------------------------------------------------------------------
// Every body is on one layer; a symmetric mask table says which layers collide (setLayersCollide). Defaults:
// Static: not Static/Trigger. Trigger: only Dynamic, Character, Vehicle. Debris: only Static, Dynamic, Vehicle.
// Auto (BodyDesc only) = Static for static bodies, Trigger for sensors, else Dynamic.
enum class PhysLayer : u8 { Auto, Static, Dynamic, Character, Vehicle, Trigger, Debris, Count };
const char* physLayerName(PhysLayer l);
inline u32 layerBit(PhysLayer l) { return 1u << (u32)l; }
constexpr u32 LAYERS_ALL = 0xffffffffu;

enum class Motion : u8 { Static, Kinematic, Dynamic };
struct BodyDesc {
  ShapePtr shape;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  Motion motion = Motion::Dynamic;
  float density = 1000;     // kg/m3 (mass comes from shape volume)
  float friction = 0.6f, restitution = 0.15f;
  u64 user = 0;             // the owning entity id
  PhysLayer layer = PhysLayer::Auto;
  bool sensor = false;      // a trigger volume: reports overlaps (TriggerEnter/Exit), no collision response.
                            // Static sensors are made kinematic so they also see sleeping bodies and characters.
  float gravityScale = 1;   // multiplies gravityAt for this body (0 = floats)
};
struct RayHit {             // also the result of shape casts and overlaps
  BodyId body = NO_BODY;
  u64 user = 0;
  dvec3 pos{0};
  vec3 normal{0, 1, 0};
  double dist = 0;
};
struct QueryFilter {
  u32 layers = LAYERS_ALL;  // layerBit(...) | ...
  BodyId ignore = NO_BODY;
  bool sensors = false;     // include trigger volumes
};

// ---- contact events -------------------------------------------------------------------------------------------------
// Collected during the step (worker threads), handed out on the main thread: physics().events() holds the events of
// the last step() call. Begin/End are per body pair (End also comes when a body falls asleep or is removed: Jolt only
// keeps contacts of awake bodies). Hit = a new contact with an approach speed over `hitSpeed` (impulse estimated).
enum class ContactKind : u8 { Begin, End, Hit, TriggerEnter, TriggerExit, JointBreak };
const char* contactKindName(ContactKind k);
struct ContactEvent {
  ContactKind kind = ContactKind::Begin;
  BodyId bodyA = NO_BODY, bodyB = NO_BODY;
  u64 userA = 0, userB = 0;    // owning entities (0: terrain or nothing)
  dvec3 point{0};              // contact point, frame space (Begin, Hit)
  vec3 normal{0};              // from A toward B
  float speed = 0;             // approach speed along the normal, m/s
  float impulse = 0;           // Hit: estimated impulse (N s); JointBreak: the force (N) or torque (N m) that broke it
  u32 joint = 0;               // JointBreak: the joint
};

// ---- joints ---------------------------------------------------------------------------------------------------------
using JointId = u32;
constexpr JointId NO_JOINT = 0;
enum class JointType : u8 { Fixed, Point, Hinge, Slider, Distance, Cone };
enum class MotorMode : u8 { Off, Velocity, Position };
struct JointDesc {
  JointType type = JointType::Fixed;
  BodyId a = NO_BODY, b = NO_BODY;   // b = NO_BODY: attached to the world (the frame)
  dvec3 pointA{0}, pointB{0};        // anchors, frame space (pointB only for Distance; the others use pointA)
  vec3 axis{0, 1, 0};                // hinge axis / slider direction / cone axis (frame space)
  bool limits = false;
  float limitMin = 0, limitMax = 0;  // hinge: radians; slider, distance: metres; cone: limitMax = half angle (rad)
  float springFrequency = 0, springDamping = 0;   // soft limits (Hz, 0 = hard)
  float friction = 0;                // hinge N m / slider N
  MotorMode motor = MotorMode::Off;
  float motorTarget = 0;             // velocity (rad/s or m/s) or position (rad or m)
  float motorMaxForce = 10000;       // N (slider) or N m (hinge)
  float breakForce = 0, breakTorque = 0;   // N, N m; 0 = unbreakable
  u64 user = 0;
};

// ---- vehicles -------------------------------------------------------------------------------------------------------
// The chassis is a box body (forward = -Z, up = +Y, right = +X, like everything in Kosmos); wheels are Jolt ray-cast
// wheels (cylinder casts) with suspension, tyre friction curves, engine torque curve, gearbox and differentials.
enum class VehicleType : u8 { Wheeled, Motorcycle, Tracked };
enum class DriveType : u8 { RearWheel, FrontWheel, AllWheel };
struct VehicleDesc {
  VehicleType type = VehicleType::Wheeled;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  u64 user = 0;
  float mass = 1300;                     // kg
  vec3 halfSize{0.9f, 0.35f, 2.1f};      // chassis box
  vec3 comOffset{0, -0.35f, 0};          // centre of mass relative to the box centre (low = stable; here: the floor)
  float friction = 0.5f;                 // chassis friction
  // wheels: `axles` rows from frontAxle (m ahead of the centre) to rearAxle (m behind), at +-trackWidth, wheelY high
  int axles = 2;
  float frontAxle = 1.35f, rearAxle = 1.3f, trackWidth = 0.85f, wheelY = -0.05f;
  float wheelRadius = 0.36f, wheelWidth = 0.25f;
  float suspMin = 0.12f, suspMax = 0.38f, suspFrequency = 1.5f, suspDamping = 0.5f;
  float antiRoll = 2500;                 // N/m per axle, 0 = none
  float grip = 1.0f;                     // tyre friction multiplier (longitudinal and lateral)
  float maxSteer = 0.55f;                // radians (front axle; rear axles of 3+ axle trucks don't steer)
  float brakeTorque = 1500, handbrakeTorque = 4000;   // N m per wheel (handbrake: rear axle)
  // engine and gearbox
  float maxTorque = 450, minRpm = 900, maxRpm = 6500;
  bool autoGear = true;
  std::vector<float> gears{2.66f, 1.78f, 1.3f, 1.0f, 0.74f};
  float reverseGear = -2.9f, finalDrive = 3.42f, shiftUpRpm = 4800, shiftDownRpm = 2000, clutchStrength = 10;
  DriveType drive = DriveType::RearWheel;
  float limitedSlip = 1.4f;              // differential limited-slip ratio (large = open)
  float maxPitchRoll = 3.1416f;          // radians; < pi keeps it from rolling over
};
struct WheelState {
  bool contact = false;
  u64 groundUser = 0;
  vec3 localPos{0};                      // wheel centre relative to the chassis (entity) frame
  quat localRot{1, 0, 0, 0};             // maps a Y-axis cylinder (axle = local Y) onto the wheel, spin included
  float suspension = 0;                  // current suspension length, m
  float angularVelocity = 0;             // rad/s
  float slipLong = 0, slipLat = 0;       // wheeled vehicles: longitudinal slip ratio, lateral slip angle (rad)
  float radius = 0.3f, width = 0.2f;
};
struct VehicleTelemetry {
  float speed = 0;                       // m/s along the chassis forward (negative = reversing)
  float rpm = 0;
  int gear = 0;                          // -1 reverse, 0 neutral, 1..
  bool shifting = false;
  float throttle = 0, steer = 0, brake = 0, handbrake = 0;
  int wheelsOnGround = 0;
  std::vector<WheelState> wheels;
};

// ---- characters -----------------------------------------------------------------------------------------------------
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
  // disabled: not simulated and collides with nothing (e.g. while driving a vehicle); position still settable
  virtual void setEnabled(bool on) = 0;
  virtual bool enabled() const = 0;
  // stepped by hand (network prediction, server-side commands): step() leaves it alone; simulate() moves it one step
  // now with the last update() input; refresh() re-reads its ground contacts after setPosition (before a replay)
  bool manual = false;
  virtual void simulate(float dt) = 0;
  virtual void refresh() = 0;
  float height = 1.8f, radius = 0.35f, jumpSpeed = 5.0f;
};

// ---- ragdolls -------------------------------------------------------------------------------------------------------
// Capsule bodies joined by swing-twist joints (a Jolt Ragdoll: parts are stabilised, parents and initially touching
// parts do not collide). anim_ragdoll.cpp builds them from a skeleton.
using RagdollId = u32;
constexpr RagdollId NO_RAGDOLL = 0;
struct RagdollPartDesc {
  int parent = -1;                   // index of the parent part (parents come first); -1 = the root
  float radius = 0.05f, halfHeight = 0.1f;   // capsule along the part's local Y
  dvec3 pos{0};                      // frame space
  dquat rot{1, 0, 0, 0};
  vec3 velocity{0}, angularVelocity{0};
  // the joint to the parent, in each part's own frame (from its centre): pivot and the constraint frame (X = twist
  // axis, Y = plane axis). The joint is centred when the two frames line up.
  vec3 pivotSelf{0}, pivotParent{0};
  quat frameSelf{1, 0, 0, 0}, frameParent{1, 0, 0, 0};
  float swing = 0.6f;                // cone half angle (rad)
  float twistMin = -0.3f, twistMax = 0.3f;
  float jointFriction = 0;           // N m
};
struct RagdollDesc {
  std::vector<RagdollPartDesc> parts;
  float density = 1000, friction = 0.8f, restitution = 0.05f;
  float linearDamping = 0.05f, angularDamping = 0.6f;
  u64 user = 0;                      // the owning entity (contact events)
  PhysLayer layer = PhysLayer::Dynamic;
};

// ---- debug drawing --------------------------------------------------------------------------------------------------
struct PhysicsDebug {
  bool shapes = true, terrain = false, contacts = true, joints = true, velocities = false, sleeping = true;
  dvec3 center{0};          // frame space: only bodies within `radius` of this are drawn
  double radius = 40;
};
using DebugLineFn = std::function<void(dvec3 a, dvec3 b, vec4 color)>;   // frame-space line

struct Water {              // the ocean of the active frame (buoyancy + drag for bodies under it)
  bool on = false;
  bool flat = false;        // flat world: a plane at height `radius` along `up`; else a sphere round `center`
  dvec3 center{0};
  dvec3 up{0, 1, 0};
  double radius = 0;
  float density = 1000, linearDrag = 0.5f, angularDrag = 0.05f;
};

class Physics {
 public:
  bool init();
  void shutdown();
  bool ready() const { return impl_ != nullptr; }
  void clear();                              // remove every body, joint, vehicle and character
  u32 generation() const { return gen_; }    // bumps on clear(): ids kept from before are stale
  void step(float dt);                       // fixed substeps at stepRate (Hz)
  float stepRate = 60;                       // project setting (Project Settings > physics rate)
  float stepRemainder() const { return (float)accum_; }   // simulated time owed (s): extrapolate drawn poses by it
  u64 stepCount() const { return steps_; }
  BodyId add(const BodyDesc& d);
  void remove(BodyId id);                    // also removes its vehicle and any joint on it (stale ids are ignored)
  bool exists(BodyId id) const;
  void setShape(BodyId id, ShapePtr s);
  bool transform(BodyId id, dvec3& pos, dquat& rot) const;
  void setTransform(BodyId id, dvec3 pos, dquat rot, bool wake = true);
  vec3 velocity(BodyId id) const;
  vec3 angularVelocity(BodyId id) const;
  void setVelocity(BodyId id, vec3 v);
  void addImpulse(BodyId id, vec3 impulse);
  void addForce(BodyId id, vec3 force);      // for this step
  float mass(BodyId id) const;
  u64 userOf(BodyId id) const;
  bool isActive(BodyId id) const;
  void wakeIn(dvec3 mn, dvec3 mx);
  // layers
  void setLayer(BodyId id, PhysLayer l);
  PhysLayer layerOf(BodyId id) const;
  void setLayersCollide(PhysLayer a, PhysLayer b, bool collide);
  bool layersCollide(PhysLayer a, PhysLayer b) const;
  // queries (frame space). Single-hit raycast with `ignore` skips sensors.
  bool raycast(dvec3 origin, vec3 dir, double maxDist, RayHit& hit, BodyId ignore = NO_BODY) const;
  bool raycast(dvec3 origin, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const;
  int raycastAll(dvec3 origin, vec3 dir, double maxDist, std::vector<RayHit>& hits, const QueryFilter& f = {}) const;   // closest hit per body, sorted
  bool sphereCast(dvec3 origin, float radius, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f = {}) const;
  bool boxCast(dvec3 origin, dquat rot, vec3 halfExtents, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f = {}) const;
  int overlapSphere(dvec3 center, float radius, std::vector<RayHit>& hits, const QueryFilter& f = {}) const;   // one per body
  int overlapBox(dvec3 center, dquat rot, vec3 halfExtents, std::vector<RayHit>& hits, const QueryFilter& f = {}) const;
  // contact events of the last step() call (main thread)
  const std::vector<ContactEvent>& events() const;
  float hitSpeed = 1.0f;                     // m/s: new contacts faster than this also report a Hit
  // joints
  JointId addJoint(const JointDesc& d);
  void removeJoint(JointId j);
  bool jointExists(JointId j) const;         // false once broken or removed
  void setJointMotor(JointId j, MotorMode m, float target);
  float jointValue(JointId j) const;         // hinge angle (rad), slider position (m), distance (m)
  int jointCount() const;
  // vehicles (keyed by the chassis body)
  BodyId addVehicle(const VehicleDesc& d);
  bool isVehicle(BodyId chassis) const;
  // throttle -1..1 (negative = reverse when stopped, auto gearbox), steer -1..1 (+ = right), brake, handbrake 0..1
  void setVehicleInput(BodyId chassis, float throttle, float steer, float brake, float handbrake);
  void setVehicleGear(BodyId chassis, int gear);   // manual gearbox: -1 reverse, 0 neutral, 1..
  bool vehicleTelemetry(BodyId chassis, VehicleTelemetry& t) const;
  int vehicleCount() const;
  // ragdolls
  RagdollId addRagdoll(const RagdollDesc& d);
  void removeRagdoll(RagdollId r);
  bool ragdollExists(RagdollId r) const;
  bool ragdollPose(RagdollId r, std::vector<dvec3>& pos, std::vector<dquat>& rot) const;   // per part, frame space
  void ragdollImpulse(RagdollId r, int part, vec3 impulse);   // part < 0: spread over all parts (by mass)
  BodyId ragdollBody(RagdollId r, int part) const;
  int ragdollCount() const;
  // characters
  Character* createCharacter(dvec3 pos, float height = 1.8f, float radius = 0.35f, u64 user = 0);
  void destroyCharacter(Character* c);
  int bodyCount() const;
  int activeCount() const;
  // Floating origin: Jolt simulates positions relative to this frame-space point, kept near the players (origin.cpp
  // moves it on flat worlds), so Jolt's float parts (broadphase bounds, world-anchored joints) stay exact thousands of
  // km out. Every position in this API stays frame space; nothing outside physics.cpp sees the shift. setOrigin moves
  // the simulated world (bodies, characters, world-anchored joints) in one go and calls the listeners. clear() resets it.
  void setOrigin(dvec3 o);
  dvec3 origin() const;
  void addRebaseListener(std::function<void(dvec3 from, dvec3 to)> fn);
  // debug: lines for shapes (wireframe), contacts, joints and wheels, velocities
  void debugDraw(const PhysicsDebug& o, const DebugLineFn& line);
  bool debugContacts = false;                // record contact points during steps (debugDraw shows them)
  // gravity at a position of the active frame. Default: none (space). Planets set it.
  std::function<dvec3(dvec3)> gravityAt = [](dvec3) { return dvec3(0); };
  Water water;
  struct Impl;
 private:
  Impl* impl_ = nullptr;
  double accum_ = 0;
  u32 gen_ = 1;
  u64 steps_ = 0;
};
Physics& physics();

}  // namespace kosmos
