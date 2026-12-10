// vehicle_internal.h: what vehicle_damage.cpp (body mesh, dents, impacts, saving, drawing), vehicle_parts.cpp (slots,
// part effects, repair, loose parts), vehicle_nodebeam.cpp (soft-body shell) and vehicle_editor.cpp (the Vehicle
// panel) share. Nothing else includes it.
#pragma once
#include "app.h"
#include "kits.h"
#include "physics_components.h"
#include "vehicle_damage.h"

namespace kosmos {

// the deformable body of one vehicle (vehicle space = the chassis body's frame, metres)
struct VehicleDamageRt {
  std::string builtFrom;           // what the mesh was made from (rebuilt when it changes)
  bool gltf = false;               // a copy of the MeshRenderer's model (else the procedural body)
  // the mesh: CPU vertices, triangles (absolute indices) and the drawn model
  std::vector<ModelVertex> verts;
  std::vector<u32> tris;
  DynMesh dyn;                     // procedural body (its model is `model`)
  std::shared_ptr<Model> model;    // what is drawn: dyn.model, or the glTF copy
  const Model* source = nullptr;   // glTF: the model it copies (the MeshRenderer's draw is swapped for the copy)
  u64 sourceVersion = 0;
  std::vector<int> nodeTag;        // glTF: per node, the slot index it belongs to (-1: the body)
  std::vector<int> nodeOf;         // glTF: per vertex, the node it is drawn by
  // per vertex
  std::vector<vec3> rest;          // vehicle space
  std::vector<vec3> meshRest;      // glTF: mesh space (procedural: = rest)
  std::vector<mat3> toMesh;        // glTF: vehicle-space offsets -> mesh space
  std::vector<u32> restNormals;
  std::vector<vec3> weldN;         // one normal per place (all vertices at a corner share it: dents keep seams closed)
  std::vector<vec3> off;           // the dents (vehicle space)
  std::vector<float> limit, stiff; // crumple zone of each vertex: deepest dent, stiffness
  std::vector<int> tag;            // slot index the vertex belongs to (-1: the body shell)
  std::vector<std::string> slots;  // slot index -> slot name
  vec3 half{1};                    // the chassis box (Vehicle halfSize)
  bool cabin = false;
  vec3 cabinCenter{0}, cabinHalf{0};
  // heat map (unlit bands by deformation)
  DynMesh heat;
  bool heatDirty = true;
  // saving / replication: the dents as a compact string, remade when they change
  std::string blob;
  bool blobDirty = false;
  std::string pendingBlob;         // loaded before the mesh existed
  // collision boxes applied (vehicle space)
  std::vector<std::pair<vec3, vec3>> boxes;
  BodyId boxesOn = NO_BODY;
  // node-beam shell
  BodyId shell = NO_BODY;
  u32 shellGen = 0;
  BodyId shellCore = NO_BODY;
  ivec3 lat{0};                    // lattice nodes per axis
  vec3 latMin{0}, latMax{0};       // lattice box (vehicle space)
  std::vector<vec3> nodeRest;
  std::vector<std::array<std::pair<int, float>, 8>> ffd;   // per mesh vertex: lattice corners and weights
  std::vector<float> savedRest;    // saved beam rest lengths (applied when the shell is made)
  std::vector<u8> savedState;
  double shellMs = 0;              // its solver cost (softbody bench), ms per step
  // misc runtime
  u64 lastImpactFrame = 0;
  json lastImpact;
  std::vector<json> impactLog;     // the last few impacts (reports)
  bool lightsShown = false;
  float lightsFlash = 0;
};

// vehicle_damage.cpp
struct CabinShape {               // the cabin of a car or truck: a frustum on the chassis box (front is -z)
  bool on = false;
  float y0 = 0, y1 = 0, xb = 0, xt = 0;   // bottom and top heights, half widths at the bottom and the top
  vec2 zb{0}, zt{0};                      // z range at the bottom and at the top
};
CabinShape cabinShape(const Vehicle& v);
std::string packBlob(const std::vector<u8>& raw);   // deflate + base64 (saves, the network)
std::vector<u8> unpackBlob(const std::string& s);
VehicleDamage* damageOf(Entity& e);
Vehicle* vehicleOf(Entity& e);
Entity* vehicleArg(Scene& sc, const std::vector<std::string>& a, size_t i);   // entity arg, else driven, else nearest
bool authority();                                    // this machine decides damage (offline or the server)
WorldXf frameXfOf(const Scene& sc);
bool vehiclePose(Entity& e, dvec3& pos, dquat& rot); // the chassis body's pose (frame space), else the entity's
void bodyEnsure(Scene& sc, Entity& e, VehicleDamage& d);   // (re)build the body mesh when its sources changed
void bodyApplyOffsets(VehicleDamageRt& r);           // offsets -> vertices -> normals -> GPU
void bodyHideSlot(VehicleDamageRt& r, int slotIndex, bool hidden);
int slotIndex(VehicleDamageRt& r, const std::string& slot);
float meanDent(const VehicleDamageRt& r, int tag = -2, vec3 c = vec3(0), vec3 h = vec3(-1));   // tag -2: all
void dentsChanged(Entity& e, VehicleDamage& d);       // stats, saving, collision, heat map
json damageJson(Entity& e);
// vehicle_parts.cpp
bool isPanelKind(PartKind k);     // door, hood, trunk, bumper, light, window: geometry on the body
std::unordered_map<u32, vec3>& looseKicks();
struct PartSpec {                 // defaults per kind (an item's data.part overrides)
  float toughness = 30000;        // N s of impulse that takes it from 100 to 0
  float breakImpulse = 0;         // N s that tears it off (panels; 0 = never)
  float mass = 10;
  vec3 color{0.3f};
};
PartSpec partSpec(PartKind k);
json partStats(const std::string& item);             // the item's data.part (or {})
void partsImpact(Scene& sc, Entity& vehicle, VehicleDamage& d, vec3 point, vec3 dir, float impulse, float speed,
                 const std::vector<int>& crushed, json& report);
void partsFrame(Scene& sc, double dt);               // fluids, temperatures, wear, effects on the vehicle, loose parts
void partsDraw(const Scene& sc, FrameScene& fs);      // loose parts, headlights
void registerVehicleParts();
// vehicle_nodebeam.cpp
void nodeBeamFrame(Scene& sc, Entity& e, VehicleDamage& d, double dt);
void nodeBeamRemove(VehicleDamageRt& r);
json nodeBeamInfo(Entity& e, VehicleDamage& d);
void nodeBeamRepair(Entity& e, VehicleDamage& d, vec3 point, float radius, float amount);
void nodeBeamSave(const VehicleDamage& d, json& j);
void nodeBeamLoad(VehicleDamage& d, const json& j);
// vehicle_editor.cpp
void vehiclePanel();

}  // namespace kosmos
