// vehicle_damage.h: vehicle damage, parts and repair (engine features for driving / survival games).
//
// VehicleDamage (on a Vehicle entity) makes where you hit what deforms and breaks, at one of two fidelity levels:
//  - Mesh (default, cheap): a Hit on the chassis (the contact's point, normal, impulse) plastically dents the body mesh
//    there: everything in front of the struck plane is pushed in by a depth from the impact energy and the crush
//    stiffness of the zone it hit (crumple zones: stiffness and the deepest a dent may go), over the other body's
//    footprint (a wall flattens the whole front, a pole digs a narrow trench), with a little crumple noise. Dents add
//    up, are saved and replicated (quantised per-vertex offsets), and can shrink the chassis collision box.
//  - NodeBeam (high fidelity, the player's car): a soft-body lattice of nodes and beams round a rigid core (the
//    chassis keeps the wheels, engine and gearbox); beams yield (their rest length follows: bent for good) and break.
//    The visual mesh follows the nodes (lattice deformation); the core feels the shell through two-way springs.
// The body is a glTF model (the entity's MeshRenderer, copied per vehicle) or, without one, a procedural body built
// from the chassis box (shell, cabin, panels, lights and windows per part slot). Heat-map view: deformation colours.
//
// VehiclePart (on child entities of the vehicle, one per slot: "engine", "wheel_fl", "hood"...) is a slot and the part
// in it: kind, the item it is (data/items/vehicle_parts.json: variants such as a stronger engine or off-road tyres),
// condition, fluids (fuel, coolant, oil, charge), engine temperature. Impacts damage the parts near them; the parts
// drive the vehicle: engine power, stalling and smoke; a leaking radiator overheats the engine; bent suspension pulls;
// punctured or worn tyres lose grip; a lost wheel drops the corner; broken lights go dark; windows shatter; hood, trunk,
// doors and bumpers come off past their break impulse and fly as loose rigid bodies you can pick up (ItemPickup).
// Repair and swapping use the kits' Interactable on each slot (hold the interact action): remove a part with a
// wrench (screwdriver for lights and windows; it drops as a carryable item), install a carried part, repair with a
// repair kit or scrap, hammer out dents with a hammer (the body slot), refuel / refill with a fuel can, coolant, oil.
// Everything runs on the server (or offline); clients ask through the kits' interaction routing.
//
// Events (kit::send, to C++ kit::on and Luau; for sounds and games): vehicleImpact {pos, speed, impulse, energy,
// depth, parts}, vehiclePartDamaged {slot, condition}, vehiclePartBroken {slot, kind}, vehiclePartDetached {slot,
// loose}, vehiclePartInstalled {slot, item}, vehicleWindowShattered {slot}, vehicleEngine {state: stall|start|overheat},
// vehicleRepaired {slot, amount}.
// Commands: vehicle.damage, vehicle.crash <km/h> [wall|pole], vehicle.parts, vehicle.repair, vehicle.swap,
// vehicle.detach, vehicle.refuel, vehicle.heatmap, vehicle.nodebeam, vehicle.cost. Editor panel: "Vehicle".
#pragma once
#include "softbody.h"

namespace kosmos {

enum class DamageMode : u8 { Mesh, NodeBeam };
enum class PartKind : u8 { Body, Engine, Gearbox, Radiator, Battery, FuelTank, Wheel, Suspension, Door, Hood, Trunk, Bumper, Light, Window, Seat, Other };
const char* partKindName(PartKind k);
PartKind partKindFrom(const std::string& name);

struct CrumpleZone {           // a box in the body's normalised space (-1..1 of the chassis half extents)
  std::string name;
  vec3 min{-1}, max{1};
  float stiffness = 1;        // multiplies the body's crush stiffness
  float limit = 0.3f;         // m: the deepest a dent can go here
};

struct VehicleDamageRt;       // vehicle_damage.cpp
struct VehicleDamage : Component {
  static constexpr const char* TYPE = "VehicleDamage";
  const char* typeName() const override { return TYPE; }
  DamageMode mode = DamageMode::Mesh;
  bool enabled = true;
  float stiffness = 6;        // MN/m: the body's crush stiffness (a wall at 30 km/h dents ~12 cm)
  float deformScale = 1;      // dents x this
  float minImpact = 1500;     // J: knocks softer than this leave nothing
  float spread = 0.35f;       // m: how far past the struck area a dent fades out
  float wrinkle = 0.45f;      // crumple noise and buckling
  bool updateCollision = true;   // the chassis box shrinks where it is crushed (coarse)
  bool partsDamage = true;    // impacts damage the parts near them (and break panels off)
  bool simulate = true;       // fluids, temperatures and wear run
  bool heatmap = false;       // draw deformation colours (green .. red) instead of the paint
  bool lights = false;        // headlights on (the vehicle_lights action toggles it)
  vec3 paint{0, 0, 0};        // procedural body colour (0 0 0: the Vehicle's colour)
  // node-beam
  int beamRes = 5;            // lattice nodes across the width
  float beamYield = 0.02f;    // strain where beams start to bend for good
  float beamBreak = 0.3f;     // strain where they break
  float shellMass = 200;      // kg of the soft shell
  float coupling = 0.45f;     // 0..1: how hard the shell holds on to the core
  // read-only
  float maxDent = 0;          // m, the deepest point
  float energy = 0;           // J absorbed so far
  int impacts = 0;
  std::vector<CrumpleZone> zones;   // saved as "zones"
  std::shared_ptr<VehicleDamageRt> rt;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};

struct VehiclePart : Component {
  static constexpr const char* TYPE = "VehiclePart";
  const char* typeName() const override { return TYPE; }
  std::string slot;           // its name on the vehicle ("engine", "wheel_fl", "hood"...)
  PartKind kind = PartKind::Other;
  std::string item;           // the part in the slot (an item id), "" = empty
  float condition = 100;      // 0..100 (tyres: tread left; the body: how straight it is)
  float level = 0, capacity = 0;   // fluids: fuel / coolant / oil (litres), charge (Ah)
  float temperature = 20;     // engines: coolant temperature, deg C
  bool running = false;       // engines: turning
  vec3 size{0.25f};           // half extents (slot space): what it covers and its loose shape
  int wheel = -1;             // Wheel: the Vehicle's wheel index; Suspension: its axle
  float bend = 0;             // Suspension / Wheel: misalignment (radians, + pulls right)
  bool attached = true;       // false: a loose part lying in the world
  // runtime
  BodyId body = NO_BODY;      // loose parts: their rigid body
  u32 gen = 0;
  u32 fx = 0;                 // smoke / steam effect entity
  std::shared_ptr<DynMesh> mesh;   // loose parts: what they look like
  void onRemove(Scene&) override;
};

// ---- API ---------------------------------------------------------------------------------------------------------------
// a dent (vehicle space): point on the body, direction into it, depth (m), the struck area's half extents across the
// direction (0: a point) and how far past it the dent fades. Returns the deepest push.
float vehicleDent(Entity& vehicle, vec3 point, vec3 dir, float depth, vec2 footprint = vec2(0), float spread = -1);
// a whole impact as the physics reports it (frame space): dents + part damage + events. other: the body hit.
void vehicleImpact(Entity& vehicle, dvec3 framePoint, vec3 frameDirIn, float speed, float impulse, BodyId other = NO_BODY);
// hammer out dents round a point (vehicle space; radius < 0: everywhere): amount 0..1 of what is there
void vehicleHammer(Entity& vehicle, vec3 point, float radius, float amount);
void vehicleRepairAll(Entity& vehicle);
VehiclePart* vehicleSlot(Entity& vehicle, const std::string& slot);
std::vector<VehiclePart*> vehicleParts(Entity& vehicle);
// default slots and parts for a Vehicle ("car", "truck", "bike", "trailer"...); keeps slots that are there
void vehicleSetupParts(Scene& sc, Entity& vehicle, const std::string& kind = "");
// a part leaves its slot: dropped as a world item (pickup with the part's state), thrown when `fly`
u32 vehicleDetach(Scene& sc, Entity& vehicle, const std::string& slot, bool fly = false, vec3 kick = vec3(0));
// a part item (stack with its tag) goes into a slot; false if the slot is taken or does not take it
bool vehicleInstall(Scene& sc, Entity& vehicle, const std::string& slot, const std::string& item, const json& tag = json());
bool vehicleDamageDrawsBody(const Entity& e);
// Vehicle::draw asks this (physics_components.cpp): bit 0 = the damage system draws the body, bit 1+i = wheel i is gone
u32 vehicleDamageDrawMask(const Entity& e);
// vehicle.spawn (vehicles.cpp): give a new vehicle damage and parts (project.json "vehicleDamage": false turns it off)
void vehicleDamageOnSpawn(Scene& sc, Entity& vehicle, const std::string& kind);
void registerVehicleDamage();

}  // namespace kosmos
