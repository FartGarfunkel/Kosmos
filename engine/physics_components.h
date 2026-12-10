// physics_components.h: scene components and engine glue for physics beyond plain bodies (see physics.h for the API).
//   Vehicle   - a drivable car/truck (wheeled), motorcycle or tracked vehicle (Jolt VehicleConstraint). Created in play
//               mode for direct children of the active frame (like RigidBody); drive it with Vehicle::drive().
//   Joint     - joins this entity's body to another entity's body (or the world): fixed, point, hinge, slider,
//               distance, cone; limits, motor, breakable (force / torque). `broken` turns true when it snaps.
//   Ladder    - a climbable box (local Y up the ladder, +Z its face): characters climb it (drawn as rails and rungs).
//   PhysicsSurface - the surface (data/materials.json name) of this entity's body: friction, restitution, tyre grip,
//               footstep and impact sounds.
//   RigidBody (scene.h) has `layer` (collision layer) and `isSensor` (trigger volume: overlaps, no collision).
// Feel events (feelEvent / onFeelEvent): footsteps, landings, jumps, impacts, skids and splashes with the surface they
// happened on; by default each plays a synth sound picked by the surface's sound tag (settings "feelSounds").
// Events, each frame after the physics step (main thread):
//   - physics().events(): every contact event of the step (Begin/End/Hit/TriggerEnter/TriggerExit/JointBreak);
//   - Behaviour::contact(scene, self, script, event) for the Script entities involved (event.userA is always `self`,
//     event.userB the other entity; terrain is reported as the planet entity);
//   - Behaviour::lateUpdate(scene, entity, script, dt): after the step and the body -> entity sync (follow cameras).
// Commands: physics.debug, physics.info, physics.layers, physics.events, physics.ray, physics.sphere, physics.overlap,
// physics.vehicles. Editor panel: View > Physics.
#pragma once
#include "scene.h"

namespace kosmos {

struct Vehicle : Component {
  static constexpr const char* TYPE = "Vehicle";
  const char* typeName() const override { return TYPE; }
  VehicleDesc d;                                // reflected settings (pose and user come from the entity)
  std::string gears = "2.66 1.78 1.3 1.0 0.74";  // gear ratios, 1st gear first
  float maxSteerDeg = 32, maxPitchRollDeg = 180;
  vec3 color{0.72f, 0.12f, 0.1f};
  bool trailer = false;                         // no driver: its wheels roll free (towed with a Joint), no parking brake
  // runtime
  BodyId body = NO_BODY;                        // the chassis (physics() vehicle calls take it)
  u32 gen = 0;                                  // physics world generation the body belongs to
  VehicleTelemetry telemetry;                   // refreshed after every step
  bool alive() const;                           // has a body in the current physics world
  void drive(float throttle, float steer, float brake, float handbrake) const;
  VehicleDesc desc() const;                     // d with gears and angles filled in
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override; // playing: rebuilt with the new settings
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;
};

struct Joint : Component {
  static constexpr const char* TYPE = "Joint";
  const char* typeName() const override { return TYPE; }
  JointType type = JointType::Hinge;
  int other = 0;                                // entity id of the other body, 0 = the world
  vec3 anchor{0};                               // this entity's local space
  vec3 otherAnchor{0};                          // Distance: the other end (other entity's space; world: this entity's)
  vec3 axis{0, 1, 0};                           // hinge / slider / cone axis, this entity's local space
  float zeroAngle = 0;                          // (polishC) hinge: the angle the scene's pose reads (degrees; a door
                                                // saved half open: 45); limits and position targets count from 0
  bool limits = false;
  float limitMin = -45, limitMax = 45;          // hinge, cone: degrees; slider, distance: metres
  float springFrequency = 0, springDamping = 0.5f;
  float friction = 0;
  MotorMode motor = MotorMode::Off;
  float motorTarget = 0;                        // hinge: deg/s or deg; slider: m/s or m
  float motorMaxForce = 2000;                   // N or N m
  float breakForce = 0, breakTorque = 0;        // 0 = unbreakable
  bool broken = false;
  // runtime
  JointId id = NO_JOINT;
  u32 gen = 0;
  BodyId bodyA = NO_BODY, bodyB = NO_BODY;
  float value() const;                          // hinge/cone degrees, slider/distance metres
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;      // editor: shows the anchor and axis while physics.debug is on
};

struct Ladder : Component {
  static constexpr const char* TYPE = "Ladder";
  const char* typeName() const override { return TYPE; }
  vec3 size{0.3f, 1.5f, 0.05f};                 // half extents: x width, y height (up the ladder), z depth
  float speed = 2.6f;                           // climbing speed, m/s
  float reach = 0.55f;                          // how far in front of its face (+Z) you can be and still climb
  bool visible = true;                          // draw rails and rungs (off when a model shows the ladder)
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;
};
struct PhysicsSurface : Component {
  static constexpr const char* TYPE = "PhysicsSurface";
  const char* typeName() const override { return TYPE; }
  std::string surface = "metal";                // a material name in data/materials.json (its physics fields)
  BodyId applied = NO_BODY;                     // runtime: the body it was given to
};

struct FeelEvent {
  std::string kind;      // "step", "land", "jump", "impact", "skid", "splash"
  u32 entity = 0, other = 0;
  dvec3 pos{0};          // world
  float speed = 0;       // landing / impact / slip speed, m/s
  int surface = -1;      // surface() index; -1 none, -2 a ladder
  bool quiet = false;    // crouched steps
};
void feelEvent(const FeelEvent& e);             // to the listeners, then the default sound
void onFeelEvent(std::function<void(const FeelEvent&)> fn);   // game code: dropped with its module
std::string surfaceSound(int surface);          // the sound tag ("stone", "snow", "ladder"...)
// ---- hovercraft and flying vehicles (vehicle_kinds.cpp) ---------------------------------------------------------------
// Both are a dynamic box body the engine creates in play (direct children of the active frame, like Vehicle), pushed by
// forces every physics step, under the planet's gravity, so they work round planets and on flat worlds.
struct HoverCraft : Component {   // after Torque3D's HoverVehicle: spring "stabilisers" over ground and water
  static constexpr const char* TYPE = "HoverCraft";
  const char* typeName() const override { return TYPE; }
  vec3 size{1.1f, 0.35f, 2.2f};                 // half extents (m)
  float mass = 900;                             // kg
  float hoverHeight = 0.9f;                     // rest height of the skirt over the ground (m)
  float spring = 4, damping = 0.7f;             // stabiliser stiffness (x weight per metre) and damping ratio
  float thrust = 9, reverse = 5;                // m/s^2 forward / back
  float turnRate = 1.8f;                        // rad/s at full steer
  float grip = 1.2f;                            // 1/s: how fast sideways drift dies (0 = ice)
  float drag = 0.08f;                           // 1/s air drag
  bool overWater = true;                        // hovers on the sea too
  vec3 color{0.95f, 0.55f, 0.1f};
  BodyId body = NO_BODY;
  u32 gen = 0;
  float in[4] = {0, 0, 0, 0};                   // runtime: throttle, steer, brake, handbrake
  float altitude = 0;                           // runtime: mean skirt height
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;
};
struct Flyer : Component {   // a simple VTOL: holds its height by itself, tilts toward where it goes
  static constexpr const char* TYPE = "Flyer";
  const char* typeName() const override { return TYPE; }
  vec3 size{1.4f, 0.5f, 2.6f};
  float mass = 1200;
  float maxSpeed = 40, climbSpeed = 8;          // m/s
  float accel = 12;                             // m/s^2 the engines can add
  float turnRate = 1.4f;                        // rad/s
  float tilt = 0.35f;                           // radians of pitch/roll at full acceleration (looks)
  float response = 1.6f;                        // 1/s: how fast the velocity follows the stick
  vec3 color{0.85f, 0.85f, 0.9f};
  BodyId body = NO_BODY;
  u32 gen = 0;
  float in[4] = {0, 0, 0, 0};                   // runtime: forward (-1..1), turn (-1..1), lift (-1..1), brake
  double heading = 0;                           // runtime: yaw it holds (radians about up)
  bool headingSet = false;
  float washT = 0;                              // runtime: seconds to the next downwash puff
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;
};

// Anything a player can drive (Vehicle, HoverCraft, Flyer): one command, whatever it is
struct DriveCmd {
  float throttle = 0, steer = 0, brake = 0, handbrake = 0, lift = 0;   // lift: flyers up (+) / down (-)
};
BodyId driveBody(const Entity& e);              // its body (NO_BODY if none or not in this physics world)
bool drivable(const Entity& e);
void driveApply(Entity& e, const DriveCmd& c);  // hand the command to the body (next steps use it)
float driveSpeed(const Entity& e);              // m/s along its forward
void registerVehicleKinds();                    // HoverCraft, Flyer: components and their step hook
void vehicleKindsAfterStep(Scene& s);           // create bodies, sync poses (physicsAfterStep calls it)

// flip a vehicle back onto its wheels where it lies (keeps its heading); false if it is not on its side or roof
bool vehicleFlip(Entity& e, bool force = false);
bool simulatedHere(const Entity& e);            // its body is the truth on this machine (else it follows the network)
// a correction moved the body at once (network vehicles): its drawn pose keeps where it was and eases over (~0.2 s)
void addDrawOffset(u32 entity, dvec3 dpos, dquat drot);
void applyDrawOffset(Entity& e, double dt);     // after the body -> entity sync

void registerPhysicsComponents();
void remotePlayers(double dt);                  // controllers.cpp: other machines' players drawn smoothly, their footsteps               // Engine::init: component types, commands, the Physics panel
void physicsAfterStep(Scene& s, double dt);     // Engine::updatePlay, after the step: vehicles, joints, events, water, debug
BodyId entityBody(const Entity* e);             // its RigidBody, Grid or Vehicle body (NO_BODY if none)
// (parity1) colliders from models (physics_shapes.cpp): the shape a RigidBody asks for (Mesh/Convex read the entity's
// MeshRenderer model from its glTF file, at the entity's scale; cached per model, scale and hull count). Null while
// the model has no geometry yet (or none at all: err says why). A Mesh on a dynamic body becomes Convex.
ShapePtr rigidBodyShape(const Entity& e, const RigidBody& rb, std::string* err = nullptr);
BodyDesc rigidBodyDesc(const Entity& e, const RigidBody& rb);   // shape (may be null), pose, motion, material, layer
// a model's triangles in model space (node transforms applied, rest pose): glTF file, else the loaded model's GPU copy
bool modelTriangles(const std::string& model, std::vector<vec3>& verts, std::vector<u32>& idx, std::string* err = nullptr);
struct PhysicsDebugState {
  bool on = false;
  PhysicsDebug opts;
};
PhysicsDebugState& physicsDebug();

}  // namespace kosmos
