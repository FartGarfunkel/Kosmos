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
// Feel: drawn poses interpolate between fixed steps (drawTransform, Character::drawPosition: no judder at 144 Hz);
// surfaces (friction, grip, traction, sounds) come from data/materials.json, per terrain triangle; characters walk with
// DokuQuest's movement feel, swim in waterQuery's water and climb ladderQuery's ladders (physics_character.cpp).
// Scene components that use all this (Vehicle, Joint; RigidBody layer/sensor) are in physics_components.h.
#pragma once
#include "voxel.h"

namespace kosmos {

using BodyId = u32;
constexpr BodyId NO_BODY = 0xffffffffu;

class Physics;
class PhysShape;   // a Jolt shape (ref-counted)
using ShapePtr = std::shared_ptr<PhysShape>;
ShapePtr makeMeshShape(const MeshData& m);   // uses the solid part (no skirts). Thread-safe.
ShapePtr makeBoxShape(vec3 halfExtents);
ShapePtr makeSphereShape(float radius);
ShapePtr makeCapsuleShape(float halfHeight, float radius);
ShapePtr makeCylinderShape(float halfHeight, float radius);   // round in XZ, along Y (physics_shapes.cpp)
// triangle soup (static and kinematic bodies only; Jolt does not collide dynamic meshes with meshes). Thread-safe.
ShapePtr makeTriangleShape(const std::vector<vec3>& verts, const std::vector<u32>& idx);
ShapePtr makeConvexHullShape(const std::vector<vec3>& points);   // null if the points are flat or too few
// convex decomposition: the triangles' connected pieces, then greedy plane cuts (the cut that most shrinks the hulls'
// volume) until there are maxHulls or no cut helps; one hull returned as is, more as a compound. Thread-safe.
ShapePtr makeConvexHullsShape(const std::vector<vec3>& verts, const std::vector<u32>& idx, int maxHulls, int* hullCount = nullptr);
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
  float maxSpeed = 500;     // m/s Jolt holds it under (ships and things in space need far more: setMaxSpeed)
  bool continuous = false;  // continuous collision (Jolt LinearCast): fast small bodies do not tunnel through thin walls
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
  std::vector<BodyId> ignoreMore;   // (polishC) more bodies to skip (Luau ignore lists: entities, their capsules, children)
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
  int surfaceA = -1, surfaceB = -1;   // Begin, Hit: the surfaces that touched (surface(), sound tags for impacts)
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
  float zero = 0;                    // (polishC) hinge: the angle the bodies' pose now reads (rad); angles, limits and
                                     // position targets count from the pose at 0 (default: the pose now is 0)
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
  // what the wheels roll on: not characters (a kinematic capsule launched cars) or small debris (rubble dipped the
  // chassis); the chassis still hits both
  u32 wheelLayers = (1u << 1) | (1u << 2) | (1u << 4);   // Static | Dynamic | Vehicle
  int velocitySteps = 0;                 // solver velocity iterations for this body (0 = default; trucks, tanks: 15+)
  bool towed = false;                    // a trailer: no engine on the wheels (they roll free)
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
  int surface = -1;                      // what it rolls on (surface(); tyre sounds and dust)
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

// ---- surfaces (physics materials) -----------------------------------------------------------------------------------
// One per voxel material (same index as materials()), from the physics fields of data/materials.json (+ the project's):
// friction, restitution, grip (tyres), traction and speed (feet: ice ~0.15 traction, mud ~0.6 speed) and a sound tag
// (footsteps, impacts, tyres pick their sounds by it). Terrain triangles carry their voxel's surface; other bodies take
// one with Physics::setBodySurface (the SurfaceMaterial component). Reloaded with materials.json.
struct PhysSurface {
  std::string name, sound = "default";
  float friction = 0.6f, restitution = 0.1f, grip = 1, traction = 1, speed = 1;
};
const PhysSurface& surface(int index);              // index < 0 or unknown: the default surface
int surfaceIndex(const std::string& name);      // -1 if unknown
int surfaceCount();
void loadSurfaces();                            // (re)reads data/materials.json; physics() calls it when materials reload

// ---- water and ladders (what characters swim in and climb) ----------------------------------------------------------
struct WaterSample {
  bool in = false;          // under the surface
  double depth = 0;         // metres below the surface (negative: above it)
  vec3 up{0, 1, 0};         // the surface's up (frame space)
  vec3 flow{0};             // current, m/s (frame space)
  float density = 1000;
};
struct LadderSample {
  bool on = false;
  vec3 up{0, 1, 0};         // the ladder's climbing direction (frame space)
  vec3 out{0, 0, 1};        // from the ladder toward where you stand (its face)
  float speed = 2.6f;       // climbing speed, m/s
  double top = 0;           // metres along `up` from the query point to the ladder's top
};

// ---- characters -----------------------------------------------------------------------------------------------------
// Movement feel after DokuQuest (blocks were metres there, so its speeds carry over; its gravity was 28 m/s^2, so
// jumps are set by height here and gravity comes from gravityAt). All of it runs in fixed physics steps from the
// input alone (no frame time), so network prediction replays it exactly.
// Personal flight, after DokuQuest's jetpack.h and flight_model.h (numbers: data/flight/suit.json; ours are metres and
// the planet's gravity, DokuQuest's pushes were over its 28 m/s^2 gravity, so the jetpack's are gravity multiples):
//   - jetpack where there is gravity: jump held in the air lights it (a fresh press up there, held a moment after
//     leaving the ground, or while falling) if the tank holds minLight; a kick for kickTime, then a push a little
//     stronger than gravity up to `climb`, steering through the air up to airTop; crouch held hovers where you are;
//     hops within freeRange of the ground are free; the tank refills on the ground (a hull with mag boots counts);
//     airless (space frames) kicks and pushes harder;
//   - zero-G flight off the ground where gravity is weaker than `zeroG` or the frame is space: thrust along the way
//     pushed (6 axes) toward `top` (boost: boostTop), dampers that bring you to rest against refVel (a ship nearby),
//     roll; floating, the tank never runs out (it refills faster than the thrusters burn);
//   - mag boots: a surface under the feet within magReach becomes "down" (magG): walk on hulls, the ship carries you.
struct SuitParams {
  bool pack = false;   // wears a jetpack (zero-G thrusters come with it). Off unless the project turns it on
                       // (data/flight/suit.json "jetpack": {"wear": true}: the space template and the kosmos project do;
                       // or the Character's Script prop "jetpack"): holding jump in the air must not fly in other games
  float tank = 2.75f, minLight = 0.5f;               // seconds of burn; what lighting it needs
  float kickG = 2.0f, kickTime = 0.4f;               // ignition kick (x gravity, on top of the push) and how long
  float holdG = 1.21f, climb = 12;                   // the push while held (x gravity), the climb's top speed (m/s)
  float airAccel = 14, airTop = 6;                   // steering in the air while it burns (m/s^2, m/s)
  float sideBurn = 2.5f, freeRange = 3, hoverBurn = 0.6f;
  float refill = 0.5f, refillFloat = 2.5f;           // tank seconds back per second: on the ground; floating
  float airlessKick = 1.75f, airlessHold = 1.33f, airlessAir = 1.5f;
  float accel = 6, top = 7, boostAccel = 11, boostTop = 11;   // zero-G thrusters (m/s^2, m/s)
  float brake = 11, settle = 0.15f, floor = 2;       // dampers: firmest pull, ease near the stop (s), the last of it
  float burn = 0.3f, boostBurn = 2, dampBurn = 0.5f; // zero-G fuel per second of full push (x boost), dampers
  float rollRate = 1.6f;                             // rad/s
  float zeroG = 0.6f;                                // m/s^2: weaker gravity than this is none
  float magReach = 0.6f, magG = 9.81f;               // mag boots: surface within this under the feet; its pull
};
struct CharacterParams {
  float height = 1.8f, radius = 0.35f;              // standing capsule
  float crouchHeight = 1.25f, crawlHeight = 0.7f;   // crouched / prone capsules (feet stay put)
  float eye = 1.62f, crouchEye = 1.12f, crawlEye = 0.42f, swimEye = 1.45f;   // eye heights over the feet
  float accel = 14, airAccel = 3, waterAccel = 6;   // 1/s: how fast the velocity turns toward what is asked
  float jumpHeight = 1.1f;                          // metres (jump held to the top)
  float jumpCutGravity = 2.6f;                      // gravity x while rising with jump let go (short hops)
  float fallGravity = 1.35f;                        // gravity x while falling (snappier arcs; 1 = plain physics)
  float coyoteTime = 0.13f, jumpBuffer = 0.14f;     // seconds
  float maxFall = 60;                               // m/s
  float stepHeight = 0.4f, maxSlopeDeg = 50;
  bool edgeGuard = true;                            // crouching: don't walk off edges
  bool autoCrawl = true;                            // walking into a low gap ducks (crouch, else crawl) by itself
  bool ledgeGrab = true;                            // falling or jumping at a wall with a top in reach: hang on it
  float ledgeReach = 2.1f;                          // metres over the feet the hands reach (the ledge's top)
  float floatDepth = 0.55f;                         // treading water: the capsule centre this far under the surface
  float swimUp = 2.2f, swimDown = 2.5f;             // m/s with jump / crouch held in the water
  float mass = 80, strength = 400;                  // kg, N (pushing bodies)
  SuitParams suit;                                  // jetpack, zero-G thrusters, mag boots
};
struct CharacterInput {     // one step of what the player wants
  vec3 move{0};             // wanted velocity along the ground (m/s, frame space; the up part is dropped). Swimming: along `look`
  vec3 look{0, 0, -1};      // where the eyes look (frame space): swimming follows it, ladders climb down when you look down
  bool jump = false;        // held. A fresh press jumps (coyote time, buffering); letting go while rising cuts the jump
  bool jumpPressed = false; // went down this step (from the command, so replays agree)
  bool crouch = false;      // held: the crouched capsule (never stands up into a ceiling), edge guard
  bool crawl = false;       // pressed: prone on / off
  bool swimUp = false, swimDown = false;   // held in the water (besides jump / crouch)
  float jet = 0;            // old API: upward thrust (m/s^2) while held, 0 = none
  // personal flight (SuitParams): the jetpack runs on jump (held) and crouch (hover); zero-G flight on these
  vec3 fly{0};              // zero-G: the push wanted (frame space, length 0..1: forward/back, sideways, up/down)
  vec3 upWant{0};           // zero-G: the up the player's view has (frame space; 0 = keep): the body turns with it
  bool boost = false;       // zero-G: boost (run held)
  bool dampers = true;      // zero-G: let go and the thrusters stop you (against refVel)
  vec3 refVel{0};           // zero-G: what the dampers stop you against (a ship alongside), frame m/s
  vec3 refAccel{0};         // zero-G: how that reference speeds up (a ship's thrust and fall): the dampers follow it
  bool space = false;       // the frame is space (no air): off the ground is zero-G flight, the jetpack is airless
  bool magBoots = false;    // stick to the surface under the feet
  vec3 wind{0};             // the air's motion here (frame m/s, environment.h): it drags at you in the air, more when jetting
};
enum class Stance : u8 { Stand, Crouch, Crawl };
struct CharacterState {     // what a step changes besides position and velocity (network replays restore it)
  float coyote = 0, buffer = 0, air = 0, swimPhase = 0, platformYaw = 0;
  Stance stance = Stance::Stand;
  bool prone = false, jumped = false, jumpHeld = false, swimming = false, ladder = false, underwater = false;
  u32 landings = 0, jumps = 0;
  float landSpeed = 0;      // the last landing's speed into the ground, m/s
  // personal flight
  float fuel = -1;          // jetpack tank, seconds of burn (-1: full)
  float ignite = 0;         // ignition kick left (s)
  bool jetting = false;     // the jetpack burns (this step)
  bool zeroG = false;       // flying in zero-G (this step)
  bool mag = false;         // the mag boots hold (this step)
  vec3 thrust{0};           // zero-G: the push this step (m/s^2, frame space: effects, sounds)
  bool hanging = false;     // holding a ledge (jump / forward climbs up, crouch lets go)
  float climbT = 0;         // climbing over a ledge: seconds left
  vec3 ledge{0}, ledgeOut{0};   // the ledge's top edge point (frame space) and the way from the wall toward the player
  Stance autoStance = Stance::Stand;   // what a low gap ahead asked for (auto-crawl)
};
class Character {   // walking capsule
 public:
  virtual ~Character() = default;
  virtual void setInput(const CharacterInput& in) = 0;   // presses latch until a step uses them
  // old API: move = velocity, jump = pressed this frame (no jump cut), jet = thrust
  virtual void update(float dt, vec3 moveVelocity, bool jump, float jet) = 0;
  virtual void setParams(const CharacterParams& p) = 0;  // a new height/radius rebuilds the shapes
  virtual const CharacterParams& params() const = 0;
  virtual dvec3 position() const = 0;      // the standing capsule's centre (crouched, the feet stay at the same place)
  virtual dvec3 drawPosition() const = 0;  // between the last two physics steps: what to draw at 144 Hz (no judder)
  virtual void setPosition(dvec3 p) = 0;
  // drawn from here toward position() over this step (a frame switch moves where it is drawn from along with it)
  virtual void setDrawFrom(dvec3 prev) = 0;
  virtual dvec3 drawFrom() const = 0;
  virtual Physics* world() const = 0;      // the world it lives in (physics(), or a ship's interior)
  virtual vec3 velocity() const = 0;
  virtual void setVelocity(vec3 v) = 0;
  virtual bool onGround() const = 0;
  virtual vec3 up() const = 0;
  virtual dvec3 feet() const = 0;          // the bottom of the capsule
  virtual float eyeHeight() const = 0;     // eyes over the feet for the stance (cameras ease toward it)
  virtual const CharacterState& state() const = 0;
  virtual void setState(const CharacterState& s) = 0;
  virtual int groundSurface() const = 0;   // the surface under the feet (-1 none)
  virtual u64 groundUser() const = 0;      // the entity under the feet (0: terrain or nothing)
  virtual vec3 groundVelocity() const = 0;
  virtual float waterDepth() const = 0;    // capsule centre below the surface (negative: above), -1e9 = no water
  virtual BodyId bodyId() const = 0;       // the inner body (ignore it in camera rays)
  // disabled: not simulated and collides with nothing (e.g. while driving a vehicle); position still settable
  virtual void setEnabled(bool on) = 0;
  virtual bool enabled() const = 0;
  // stepped by hand (network prediction, server-side commands): step() leaves it alone; simulate() moves it one step
  // now with the last input; refresh() re-reads its ground contacts after setPosition (before a replay)
  bool manual = false;
  virtual void simulate(float dt) = 0;
  virtual void refresh() = 0;
  float height = 1.8f, radius = 0.35f;     // current capsule (crouching makes it shorter)
  float jumpSpeed = 0;                     // > 0: a fixed jump speed (m/s) instead of params().jumpHeight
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
  // the waves (water_sim.cpp waterSurfaceAt): the surface point, normal and water velocity over a frame-space point;
  // null or false = the still sea above. Called from physics jobs: must only read.
  bool (*waves)(dvec3 framePos, dvec3& surface, vec3& normal, vec3& velocity) = nullptr;
};

class Physics {
 public:
  bool init();
  // Sub-worlds: physics() is the main world (the active frame). A ship's interior (flight_realm.cpp) is another Physics
  // made with initSub: it shares the main world's worker threads, is stepped one fixed step at a time (stepOnce, in
  // lockstep with the main world: from one of its step hooks) and draws with the main world's alpha (clock). Each world
  // has its own floating origin, bodies, characters and gravityAt.
  bool initSub(Physics& main, int maxBodies = 4096);
  void stepOnce(float h);                    // one fixed step now (sub-worlds; events of this step only)
  const Physics* clock = nullptr;            // sub-worlds: interpolate with this world's alpha
  void shutdown();
  bool ready() const { return impl_ != nullptr; }
  void clear();                              // remove every body, joint, vehicle and character
  u32 generation() const { return gen_; }    // bumps on clear(): ids kept from before are stale
  void step(float dt);                       // fixed substeps at stepRate (Hz)
  float stepRate = 60;                       // project setting (Project Settings > physics rate)
  float stepRemainder() const { return (float)accum_; }   // simulated time owed (s)
  float alpha() const;                       // stepRemainder / step: how far between the last two steps to draw (0..1)
  u64 stepCount() const { return steps_; }
  // Smooth motion: what to draw between the last two fixed steps (interpolated, one step behind; a body that was moved
  // by hand or just woke is drawn where it is). Characters: Character::drawPosition().
  bool drawTransform(BodyId id, dvec3& pos, dquat& rot) const;
  // the pose a body is drawn from (where it was before the last step; false: it did not move in it). A frame switch
  // (flight_frames.cpp) moves it with the body, so the drawn motion goes on without a pop.
  bool prevPose(BodyId id, dvec3& pos, dquat& rot) const;
  void setPrevPose(BodyId id, dvec3 pos, dquat rot);
  // move a body by an offset and a turn (about its position) together with the pose it is drawn from: corrections
  // (network vehicles) that don't break the interpolation
  void nudge(BodyId id, dvec3 dpos, dquat drot);
  bool interpolate = true;                   // off: draw the raw step poses (to compare)
  // called before every fixed step on the main thread with the step length (vehicle input queues, hover forces)
  int addStepHook(std::function<void(float h)> fn);
  void removeStepHook(int id);
  BodyId add(const BodyDesc& d);
  void remove(BodyId id);                    // also removes its vehicle and any joint on it (stale ids are ignored)
  bool exists(BodyId id) const;
  void setShape(BodyId id, ShapePtr s);
  bool transform(BodyId id, dvec3& pos, dquat& rot) const;
  void setTransform(BodyId id, dvec3 pos, dquat rot, bool wake = true);
  vec3 velocity(BodyId id) const;            // of its centre of mass
  vec3 angularVelocity(BodyId id) const;
  dvec3 centerOfMass(BodyId id) const;       // frame space
  void setMaxSpeed(BodyId id, float metresPerSecond);   // the fastest Jolt lets it go (default 500 m/s)
  float maxSpeed(BodyId id) const;
  void setVelocity(BodyId id, vec3 v);
  void setAngularVelocity(BodyId id, vec3 w);
  void addTorque(BodyId id, vec3 torque);    // for this step
  void addForceAt(BodyId id, vec3 force, dvec3 point);   // for this step, at a frame-space point
  void addImpulseAt(BodyId id, vec3 impulse, dvec3 point);   // N s at a frame-space point (knockback, explosions)
  void addAngularImpulse(BodyId id, vec3 impulse);           // N m s
  // Jolt's buoyancy for a body in water with a flat surface (surfacePoint, up): lift by the submerged volume, drag
  // (linear and angular) toward the water's flow. Call once per step while it is in the water (WaterVolume boxes).
  // false if it is not under the surface at all.
  bool buoyancy(BodyId id, dvec3 surfacePoint, vec3 up, float density, vec3 flow, float dt, float linearDrag = 0.5f, float angularDrag = 0.05f);
  vec3 inertiaTimes(BodyId id, vec3 w) const;   // I * w (world): torques that turn a body at any mass
  // surfaces: friction, restitution and the sound tag of a whole body (terrain triangles have their own)
  void setBodySurface(BodyId id, int surface);
  int bodySurface(BodyId id) const;          // -1: none
  int surfaceAt(BodyId id, u32 subShape) const;   // a contact's surface: the triangle's (terrain) or the body's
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
  // the drivetrain's own state, for networking: [engine rpm, gear, clutch, wheel spins...]; set adds nothing else
  bool vehicleState(BodyId chassis, std::vector<float>& out) const;
  void setVehicleState(BodyId chassis, const std::vector<float>& in);
  int vehicleCount() const;
  // ragdolls
  RagdollId addRagdoll(const RagdollDesc& d);
  void removeRagdoll(RagdollId r);
  bool ragdollExists(RagdollId r) const;
  bool ragdollPose(RagdollId r, std::vector<dvec3>& pos, std::vector<dquat>& rot) const;   // per part, frame space
  void ragdollImpulse(RagdollId r, int part, vec3 impulse);   // part < 0: spread over all parts (by mass)
  // (polishA, powered ragdolls) pull each part toward a pose (frame space): its velocities move strength[i] (0..1) of
  // the way to what reaches the target in dt; 1 = follows like a keyframed body, 0 = limp
  void ragdollDrive(RagdollId r, const std::vector<dvec3>& pos, const std::vector<dquat>& rot, const std::vector<float>& strength, float dt);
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
  // The frame turns (a planet's spin, rad/s, frame space): bodies faster than coriolisSpeed also feel the Coriolis
  // force -2 w x v (ships and rockets leaving a spinning planet fly true; slow things don't need it). 0 = off.
  vec3 frameSpin{0};
  float coriolisSpeed = 40;
  Water water;
  // what characters swim in: null = the sea (water). The kits' WaterVolume plugs its waterAt in here.
  std::function<bool(dvec3 framePos, WaterSample& out)> waterQuery;
  bool waterAt(dvec3 framePos, WaterSample& out) const;   // waterQuery, else the sea
  // what lies on the ground scales tyre grip and foot traction at a frame-space point (snow, slush, ice, wet ground:
  // environment.h env::gripAt plugs in here; 0.1..1). Null = 1. Called from Jolt's threads too.
  std::function<float(dvec3 framePos)> groundGrip;
  // ladders characters climb (physics_components sets it from Ladder components)
  std::function<bool(dvec3 framePos, LadderSample& out)> ladderQuery;
  struct Impl;
  Impl* impl() const { return impl_; }   // (physics_softbody.cpp: soft bodies and vehicle damage work on Jolt through it)
 private:
  bool initWorld(Physics* main, int maxBodies);
  void fixedStep(float h);
  void takeEvents();
  Impl* impl_ = nullptr;
  double accum_ = 0;
  u32 gen_ = 1;
  u64 steps_ = 0;
};
Physics& physics();

}  // namespace kosmos
