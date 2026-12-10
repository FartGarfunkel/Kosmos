// flight.h: flying from the ground to orbit and to other planets with no loading and no teleport (flight_*.cpp).
//
// Frames (flight_frames.cpp). Physics simulates one frame, Scene::activeFrame:
//   - a planet's own frame (the planet entity: centre at 0, turning with it; terrain and its colliders live there),
//   - a body's space frame (a SpaceFrame entity, a child of the planet or star: centred on it, NOT turning; orbits are
//     true ellipses there and the body's gravity pulls; the star's space frame holds everything between the planets).
//   The frame follows the local player's ship (or the player): up out of the air into the planet's space frame at
//   `exit` (above the mountains and the atmosphere), back down at `entry` (hysteresis); out of a planet's sphere of
//   influence (x1.03) into its parent's space frame; into a planet's (x0.97) from there. A switch carries the entity
//   exactly: the same world position, rotation, velocity (incl. the frame's turn: v + w x r) and spin, and the pose it is
//   drawn from, so nothing jumps. Everything moving near the focus switches with it (a "bubble": ships in formation, a
//   floating player, cargo); the rest of the old frame stays where it was until physics returns there.
//   frames::switchTo(entity, frame) is the engine API (persistence/streaming calls it; frames::onSwitch tells them).
// Ships (flight_ship.cpp): a Ship component on an entity with a body (a voxel Grid hull, a RigidBody, or its own box):
//   thrusters driven by DokuQuest's ship engines (the six handlings as data: data/flight/ships.json), reticle (mouse) or
//   stick (pad) steering, flight assist (velocity hold, horizon levelling in air, gravity held off), Newtonian with the
//   assist off, drag and lift from the planet's atmosphere and the wind (env::windAt), a landing helper (ground probes,
//   gear springs), a pulse drive between planets, a pilot seat (Interactable "Fly"), cockpit and chase cameras.
// Interiors (flight_realm.cpp): a Ship with `interior` gets its own physics world (DokuQuest's ship realm): its hull as
//   static geometry, gravity plates along the ship's -Y, the people and things inside simulated in the ship's own frame
//   (children of the ship entity). Walk in through the door or ramp (the interior box) and you move into it; walk out
//   and you are back in the outside world. However the ship flies, turns or switches frames, the inside stands still.
// Personal flight: physics.h SuitParams (jetpack, zero-G, mag boots), driven by the Character behaviour.
// Commands: frame.*, ship.*, suit.* (live API).
#pragma once
#include "app.h"

namespace kosmos {

// ---- frames -----------------------------------------------------------------------------------------------------------
enum class FrameKind : u8 { None, Planet, Space, Flat };
struct FrameMotion {            // a frame in the world (the star system's inertial frame), now
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  dvec3 vel{0};                 // m/s
  dvec3 spin{0};                // angular velocity (rad/s, world): a planet's day
  dvec3 toWorld(dvec3 local) const { return pos + rot * local; }
  dvec3 toLocal(dvec3 world) const { return glm::inverse(rot) * (world - pos); }
  dvec3 velocityAt(dvec3 local, dvec3 localVel) const;   // world velocity of a point moving in the frame
};
struct FrameSwitch {            // one switch, as logged (frame.log)
  double time = 0;
  u32 entity = 0, from = 0, to = 0;
  dvec3 worldPos{0}, worldVelBefore{0}, worldVelAfter{0};
  dvec3 localVelBefore{0}, localVelAfter{0};
  double posError = 0;          // |world position after - before| (m)
  double drawError = 0;         // |drawn world position after - before| (m)
};
namespace frames {
FrameKind kind(const Scene& sc, u32 frame);
u32 frameOf(const Scene& sc, u32 entity);          // the frame its physics lives in (inside a ship: the ship's frame)
u32 bodyOf(const Scene& sc, u32 frame);            // the Body whose gravity is felt there
u32 spaceOf(Scene& sc, u32 body, bool create = true);   // a body's space frame
FrameMotion motion(const Scene& sc, u32 frame);    // at scene.time
dvec3 gravityIn(const Scene& sc, u32 frame, dvec3 local);   // the gravity physics applies there
// the engine API: move an entity (its body or character, velocity, spin, drawn pose; passengers ride along) into
// another frame. false: not possible (no such frame). The active frame does not change (activate does that).
bool switchTo(Scene& sc, u32 entity, u32 frame);
// physics now simulates `frame`: the bubble round `focus` (moving things near it that fit there) switches with it, the
// rest of the old frame is frozen (bodies dropped, characters held) until physics comes back
void activate(Scene& sc, u32 frame, u32 focus);
u32 focusOf(const Scene& sc, int localPlayer = 0); // what the frame follows: the ship a player is in or flies, else them
void onSwitch(std::function<void(u32 entity, u32 from, u32 to)> fn);
double entryRadius(const Scene& sc, u32 body);     // into the planet's own frame below this (m from its centre)
double exitRadius(const Scene& sc, u32 body);      // out to its space frame above this
double soiRadius(const Scene& sc, u32 body);       // its sphere of influence (at least 3 radii)
const std::vector<FrameSwitch>& log();
bool authority();                                  // this machine decides frame switches (offline or the host)
}  // namespace frames

// ---- ships --------------------------------------------------------------------------------------------------------------
struct ShipInput {              // one step of what the pilot asks (also a network command)
  float thrust = 0, brake = 0;  // 0..1 (W / S, the triggers)
  float roll = 0;               // -1 left .. 1 right (A / D, LB / RB)
  float lift = 0;               // -1 down .. 1 up (Ctrl / Space; pad B / A): the vertical thrusters
  vec2 stick{0};                // the steering (x + right yaw, y + nose up): the reticle (mouse) or the pad's stick, -1..1
  bool boost = false, land = false, pulse = false, assist = true;
};
struct ShipEngine {             // DokuQuest's ship engine, in metres (data/flight/ships.json)
  float thrustForce = 40, maxSpeed = 180, minSpeed = 1, falloff = 0.7f, minSpeedForce = 5;
  float boostThrustForce = 500, boostMaxSpeed = 1100, boostFalloff = 0.7f, boostingTurnDamp = 0.1f;
  float directionBrakeMin = 1, directionBrake = 1.5f, reverseBrake = 0.5f, overspeedBrake = 3, lowSpeedTurnDamper = 1;
  float turnBrakeMin = 1, turnBrakeMax = 2, turnStrength = 1, rollAmount = 2, rollForce = 1.25f, rollAutoTime = 2;
};
struct ShipHandling {
  std::string name;
  ShipEngine space, planet;
};
const ShipHandling& shipHandling(const std::string& name);   // "" or unknown: corvette
std::vector<std::string> shipHandlingNames();
// the shared flight numbers (data/flight/ships.json, + the project's; re-read when the file changes)
struct ShipNums {
  float kTurn = 2, turnRudder = 0.4f, mouseDeadPx = 30, mouseMaxPx = 450, mouseRadPerPx = 0.0022f, padDead = 0.2f;
  float bankDown = 45, bankUp = 30, rudderToRollSpace = 0.15f, levelRollMin = 5, levelRollMax = 110, levelPitchMin = -10, levelPitchMax = 45;
  float thrustSmooth = 0.2f, thrustDecay = 20, linearDamping = 0.01f;
  float groundSoft = 20, groundSoftForce = 35, groundHard = 5, pitchSoftDown = 25, pitchSoftHeight = 10;
  float directionBrakeVertical = 5, lift = 8.6f, liftAccel = 13.7f;
  float landReach = 100, landMaxSpeed = 80, landMaxAngle = 45, landPress = 0.5f, helperTurn = 0.4f, helperRoll = 1.5f, sinkFast = 12, sinkSlow = 1.5f;
  float pulseCharge = 2, pulseSpool = 0.1f, pulsePerMetre = 0.5f, pulseMin = 300, marginPlanet = 5000, marginStar = 20000, pulseExit = 150;
  float pulseCooldown = 2, alignDeg = 10, alignRate = 0.6f;
  std::vector<ShipHandling> handlings;
};
const ShipNums& shipNums();

enum class ShipPhase : u8 { Parked, Flying, Landing, Landed, PulseCharge, Pulse };
const char* shipPhaseName(ShipPhase p);
struct Ship : Component {
  static constexpr const char* TYPE = "Ship";
  const char* typeName() const override { return TYPE; }
  std::string handling = "corvette";   // fighter light heavy heavyHover corvette hover (data/flight/ships.json)
  vec3 size{3, 1.5f, 6};               // its own box hull (half extents) when the entity has no Grid or RigidBody
  float mass = 0;                      // kg; 0 = from the hull's density
  vec3 seat{0, 0.6f, -3};              // the pilot's seat (ship-local: -Z is the nose)
  vec3 eye{0, 1.3f, -3};               // the cockpit camera
  vec3 exitPos{0, 0, 0};               // where the pilot stands up (ship-local; 0: beside the seat)
  float gear = 1.2f;                   // landing gear: how far the feet reach under where they attach (m)
  vec3 gearSpread{2, 0, 3.5f};         // the gear feet's half spread (x, z) about their centre
  bool gearAuto = true;                // the gear's centre: the hull's bottom centre (off: gearAt)
  vec3 gearAt{0};                      // the gear's centre (ship space) when not gearAuto
  bool interior = false;               // a walkable inside (its own physics world: flight_realm.cpp)
  vec3 interiorMin{-2, 0, -4}, interiorMax{2, 3, 4};   // the inside (ship-local box): who is in it is aboard
  float interiorGravity = 9.81f;       // gravity plates (m/s^2 along the ship's -Y; 0 = weightless inside)
  // a deployable ramp (Grid hulls): standing on its gear, steps (one voxel high, two deep, `rampWidth` wide) go out from
  // rampFrom (the first step's voxel, x at its left) down and back until they reach the ground; lifting off stows them
  bool ramp = false;
  vec3 rampFrom{0};
  float rampWidth = 12, rampMax = 16;
  float dragArea = 0.6f;               // drag coefficient x frontal area per tonne (m^2)
  float lift = 0.15f;                  // wing lift per tonne at full air density (N per (m/s)^2)
  float pulseSpeed = 20000;            // the pulse drive's top speed (m/s)
  vec3 color{0.8f, 0.82f, 0.86f};
  // runtime (not saved)
  BodyId body = NO_BODY;               // the hull's body when the ship makes its own (no Grid/RigidBody)
  u32 gen = 0;
  u32 pilot = 0;                       // the entity flying it (0: nobody)
  ShipInput in;                        // what the pilot asks now
  ShipPhase phase = ShipPhase::Parked;
  float speed = 0;                     // DokuQuest's speed along the nose (the engine's own state)
  float throttle = 0;                  // the eased throttle
  vec3 w{0};                           // the turn it wants (pitch x, yaw y, roll z; rad/s, ship space)
  float landHold = 0, pulseCharge = 0, pulseSpeedNow = 0, gearOut = 1, airDensity = 0, altitude = 0;
  float thr = 0, retro = 0;            // the main drive and the retros (0..1+, effects and sounds)
  vec3 rcs{0};                         // attitude jets (pitch, yaw, roll -1..1)
  int gearDown = 0;                    // gear feet touching
  float ground = 1e9f;                 // height over the ground under it (m; 1e9: none in reach)
  dvec3 groundAt{0};                   // that ground point (frame space; colliders are built round it)
  float groundWait = 0;                // landing: seconds waited for the ground to stream in
  bool autopilot = false;              // flown by ship.autopilot (no pilot needed)
  vec3 accel{0}, lastVel{0};           // how its velocity changed over the last step (suit dampers alongside follow it)
  std::string say;                     // a word for the pilot ("Too fast to land")
  double sayT = -1e9;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;
};
BodyId shipBody(const Entity& e);      // the hull's body in the physics world (NO_BODY: none here)
// network: the machine whose pilot flies it simulates it (the server when nobody's client owns it, else that client);
// the others' copies follow the replicated pose. Frame switches are decided where the ship is flown.
bool shipFlownHere(const Entity& e);
Entity* shipOf(Scene& sc, u32 entity); // the ship an entity is aboard (inside it, or flying it), else null
Entity* pilotedBy(Scene& sc, u32 player);   // the ship a player flies, else null
bool shipBoard(Scene& sc, Entity& ship, Entity& player);   // take the pilot's seat (false: taken, too far)
void shipLeave(Scene& sc, Entity& ship);                    // the pilot stands up
ShipInput readShipInput(Engine& en, const LocalPlayer& lp, Entity& ship);   // actions -> a step of input
u32 spawnShip(Scene& sc, u32 frame, dvec3 pos, dquat rot, const std::string& kind);   // "shuttle" (walk-in) or "fighter"

// ---- interiors ----------------------------------------------------------------------------------------------------------
Physics* realmOf(const Scene& sc, u32 ship);        // the inside's physics world (null: none)
bool insideShip(const Scene& sc, const Entity& ship, dvec3 shipLocal, float margin = 0);
// move a character between the outside world and a ship's inside (false: no realm, no character)
bool realmEnter(Scene& sc, Entity& ship, Entity& who);
bool realmExit(Scene& sc, Entity& ship, Entity& who);

void registerFlight();                 // components, commands, hooks (registerPhysicsComponents calls it)
void flightAfterStep(Scene& s, double dt);   // bodies, frames, interiors (physicsAfterStep calls it)

}  // namespace kosmos
