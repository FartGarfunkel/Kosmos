// physics_components.h: scene components and engine glue for physics beyond plain bodies (see physics.h for the API).
//   Vehicle   - a drivable car/truck (wheeled), motorcycle or tracked vehicle (Jolt VehicleConstraint). Created in play
//               mode for direct children of the active frame (like RigidBody); drive it with Vehicle::drive().
//   Joint     - joins this entity's body to another entity's body (or the world): fixed, point, hinge, slider,
//               distance, cone; limits, motor, breakable (force / torque). `broken` turns true when it snaps.
//   RigidBody (scene.h) has `layer` (collision layer) and `isSensor` (trigger volume: overlaps, no collision).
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

void registerPhysicsComponents();               // Engine::init: component types, commands, the Physics panel
void physicsAfterStep(Scene& s, double dt);     // Engine::updatePlay, after the step: vehicles, joints, events, water, debug
BodyId entityBody(const Entity* e);             // its RigidBody, Grid or Vehicle body (NO_BODY if none)
struct PhysicsDebugState {
  bool on = false;
  PhysicsDebug opts;
};
PhysicsDebugState& physicsDebug();

}  // namespace kosmos
