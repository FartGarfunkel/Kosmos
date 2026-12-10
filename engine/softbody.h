// softbody.h: soft bodies (Jolt SoftBody behind a Jolt-free API, physics_softbody.cpp), the SoftBody component
// (softbody.cpp) and two things the vehicle damage system shares with it: DynMesh (a model whose vertices change every
// frame, drawn by the PBR renderer like any glTF model) and runtime tuning of Jolt vehicles (engine torque, per-wheel
// grip / toe / radius, the chassis collision box).
//
// Soft bodies are particles joined by edges (XPBD): cloth and flags (faces: stretch, shear and bend from the faces),
// ropes (a chain of edges), pressure bodies (a closed mesh with gas pressure: jelly, balloons), volumes (tetrahedra:
// rubbery blocks) and node-beam structures (any edges, with PLASTICITY: a beam stretched or squashed past its yield
// strain keeps part of it as a new rest length, past its break strain it breaks). They collide with the world (rigid
// bodies, terrain colliders, characters) and push what they hit; gravity is gravityAt (planets), wind is env::windAt
// as aerodynamic drag/lift per face, so a flag streams and flaps in the wind and hangs when it drops.
// Pinned vertices (inverse mass 0) are moved to targets (the entity, another entity, bones); attachments are two-way
// springs to a rigid body (the soft body pulls the body back: a cape on a character, a shell round a vehicle's core).
//
// Component SoftBody (Physics category): kind Cloth / Flag / Rope / Bridge / Jelly / Cube / Mesh, size, resolution,
// mass, compliances, pressure, pins (top edge, pole edge, corners, ends...), attachTo (an entity: pins follow it),
// drag/lift (wind), colour/texture. Created in play; in the editor the rest shape is drawn.
// Commands: softbody.spawn <kind> [x y z], softbody.demo (a flag on a pole, a rope bridge with crates, a jelly blob),
// softbody.info [entity], softbody.bench <entity> [steps] (ms per step, single thread), softbody.debug on|off.
// For other systems (capes, hair cards, sails): softBodyAdd/softBodyPin/softBodyAttach/softBodySetWind below, or the
// component with attachTo + softBodyPinTargets(entity, worldTargets) every frame (bones).
#pragma once
#include "assets.h"
#include "scene.h"

namespace kosmos {

// ---- DynMesh: a model whose vertices change (soft bodies, dented vehicles) --------------------------------------------
// One mesh, one node; primitives are index ranges with a material each, and can be hidden (a door that fell off).
// Fill verts/idx/prims/mats, create() once (main thread, GL), then change positions and upload().
struct DynMesh {
  struct Prim {
    u32 first = 0, count = 0;           // index range
    int material = 0;
    bool visible = true;
    int tag = -1;                       // what it belongs to (vehicle part slot index...)
  };
  std::vector<ModelVertex> verts;
  std::vector<u32> idx;
  std::vector<Prim> prims;
  std::vector<PbrMaterial> mats;
  std::shared_ptr<Model> model;         // what the renderer draws (null until create())
  bool create();                        // GL buffers + the Model; false without GL (dedicated server)
  void upload();                        // vertices changed (positions, normals)
  void syncPrims();                     // prims' visibility / materials changed
  void destroy();
  bool ready() const { return model && model->vbo; }
  // positions -> vertices; normals: smooth over each vertex's faces (vertices only share faces they index)
  void setPositions(const std::vector<vec3>& p, bool normals = true);
  // normals of a deformed copy of a rest mesh: the rest normal turned the way its faces turned (keeps hard edges)
  void deformNormals(const std::vector<vec3>& rest, const std::vector<vec3>& cur, const std::vector<u32>& restNormals);
};
u32 packSnorm10(vec3 n, float w = 0);   // GL_INT_2_10_10_10_REV (normals w = 0, tangents w = +-1)
vec3 unpackSnorm10(u32 p);
PbrMaterial makeMaterial(vec3 color, float metallic, float roughness, vec3 emissive = vec3(0), bool doubleSided = false);

// ---- soft bodies (physics) ---------------------------------------------------------------------------------------------
struct SoftBodyDesc {
  std::vector<vec3> verts;              // rest positions, relative to pos/rot
  std::vector<float> invMass;           // per vertex: 0 = pinned (moved by softBodyPin only); empty = `mass` spread evenly
  float mass = 1;                       // kg (when invMass is empty)
  std::vector<u32> tris;                // faces, counter-clockwise seen from outside (collision queries, pressure, wind)
  bool faceConstraints = true;          // make stretch / shear / bend edges from the faces
  float compliance = 0;                 // m/N (inverse stiffness) of face edges: 0 = stiff
  float shearCompliance = 0;
  float bendCompliance = -1;            // < 0: no bending resistance (cloth folds freely)
  bool dihedralBend = false;            // bend by the angle between faces (true cloth) instead of distances
  std::vector<u32> edges;               // extra edges, pairs of vertex indices (ropes, beams)
  std::vector<float> edgeCompliance;    // per extra edge (empty: `compliance`)
  std::vector<u32> tets;                // volume constraints: tetrahedra, 4 indices each
  float volumeCompliance = 0;
  float pressure = 0;                   // n*R*T of the enclosed gas (closed meshes: jelly, balloons)
  int iterations = 6;                   // solver iterations per step
  float linearDamping = 0.1f, friction = 0.5f, restitution = 0, gravityScale = 1;
  float vertexRadius = 0.02f;           // particles keep this far off what they touch
  float maxSpeed = 200;                 // m/s per particle
  bool sleep = true;
  // plasticity and breaking, for every edge (node-beam): strain = (length - rest) / rest
  float yieldStrain = 0;                // > 0: past this the rest length follows the edge (permanent deformation)
  float breakStrain = 0;                // > 0: past this the edge breaks (no force any more)
  float plasticRate = 0.5f;             // share of the strain past yield that becomes permanent per step
  float maxPlastic = 0.6f;              // an edge whose rest length moved this share from the original breaks
  // aerodynamics (per face, from the wind set with softBodySetWind)
  float drag = 0;                       // pressure drag coefficient (cloth ~1.2)
  float lift = 0;                       // skin friction / lift along the face (~0.05..0.3: flags stream)
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  u64 user = 0;
  PhysLayer layer = PhysLayer::Dynamic;
};
struct SoftBodyInfo {
  int verts = 0, faces = 0, edges = 0, tets = 0, pinned = 0;
  int yielded = 0, broken = 0;          // edges bent for good / broken
  float maxStrain = 0;                  // the largest strain seen in the last step
  float volume = 0;                     // enclosed volume (closed meshes), m3
  float plastic = 0;                    // mean |rest - original| / original over the edges
  bool active = false;
  dvec3 center{0};                      // frame space
};
BodyId softBodyAdd(const SoftBodyDesc& d);   // NO_BODY on failure; remove with physics().remove
bool isSoftBody(BodyId id);
int softBodyCount();
int softBodyVertexCount(BodyId id);
// every vertex, frame space; drawn = between the last two steps (smooth at any frame rate)
bool softBodyPositions(BodyId id, std::vector<dvec3>& out, bool drawn = true);
// relative to a frame-space pose (what a renderer at that pose needs), floats
bool softBodyLocal(BodyId id, dvec3 origin, dquat rot, std::vector<vec3>& out, bool drawn = true);
bool softBodyVelocities(BodyId id, std::vector<vec3>& out);
void softBodyPin(BodyId id, int vertex, dvec3 framePos);    // pinned vertex (inverse mass 0): there by the next step
void softBodyUnpin(BodyId id, int vertex, float invMass);   // free again (and stop following its target)
// two-way spring between a vertex and a point on a rigid body (local to the body's frame): the vertex is pulled to the
// point and the body feels the pull back. stiffness 0..1: share of the gap closed per step.
void softBodyAttach(BodyId id, int vertex, BodyId rigid, vec3 rigidLocal, float stiffness = 0.6f);
void softBodyDetachAll(BodyId id, BodyId rigid = NO_BODY);   // NO_BODY: every attachment
void softBodySetWind(BodyId id, vec3 windFrame);            // air velocity (m/s, frame space) round it
void softBodyAddImpulse(BodyId id, dvec3 framePoint, vec3 impulse, float radius);   // spread over vertices within radius
void softBodyIgnore(BodyId id, BodyId rigid);               // never collide with this body (a shell round its core)
bool softBodyInfo(BodyId id, SoftBodyInfo& out);
// edges in the body's (optimised) order: pairs, and per edge rest / original rest / state (0 ok, 1 yielded, 2 broken)
bool softBodyEdges(BodyId id, std::vector<u32>& pairs, std::vector<float>* rest = nullptr, std::vector<float>* original = nullptr,
                   std::vector<u8>* state = nullptr);
void softBodySetRest(BodyId id, const std::vector<float>& rest, const std::vector<u8>& state);   // saved deformation back
// repair: rest lengths eased back toward the original by `amount` (0..1); broken edges near `center` (frame, radius,
// radius <= 0: all) join again when amount reaches them
void softBodyRestore(BodyId id, float amount, dvec3 center = dvec3(0), float radius = -1);
// one soft body's update cost: steps it `steps` times on this thread (a copy, not in the world), ms per step
double softBodyBench(BodyId id, int steps);
void softBodyDebugDraw(BodyId id, const std::function<void(dvec3, dvec3, vec4)>& line);   // edges by strain / state

// ---- runtime tuning of a Physics::addVehicle vehicle (damage and parts) ------------------------------------------------
// Multipliers on what addVehicle set (captured the first time); applied before the next step. Wheel order: front
// axle first, left (-X) then right.
struct VehicleTuning {
  float torque = 1;                     // engine max torque (0: stalled / no engine)
  float brake = 1;
  std::vector<float> grip;              // per wheel: tyre friction (punctured ~0.35, worn ~0.7)
  std::vector<float> toe;               // per wheel: radians the wheel points off straight (bent: the car pulls)
  std::vector<float> radius;            // per wheel: multiplier (a lost wheel: the hub, ~0.25)
  std::vector<float> spring;            // per wheel: suspension frequency multiplier (broken springs)
};
bool vehicleApplyTuning(BodyId chassis, const VehicleTuning& t);
json vehicleTuningInfo(BodyId chassis);   // what the engine and wheels have now (diagnostics: vehicle.tuning)
// the chassis collision shape as boxes (centre, half extents; vehicle space): a dented body gets smaller boxes, a cabin
// its own box. Mass and centre of mass stay as they were.
bool vehicleSetChassisBoxes(BodyId chassis, const std::vector<std::pair<vec3, vec3>>& boxes);
bool vehicleResetChassis(BodyId chassis);
bool bodyBounds(BodyId id, dvec3& mn, dvec3& mx);   // world-space bounds of any body (frame space)

// ---- the SoftBody component ---------------------------------------------------------------------------------------------
enum class SoftKind : u8 { Cloth, Flag, Rope, Bridge, Jelly, Cube, Mesh };
enum class SoftPin : u8 { None, TopEdge, PoleEdge, TopCorners, Ends, First, Custom };
struct SoftBodyRt;   // runtime (softbody.cpp)
struct SoftBody : Component {
  static constexpr const char* TYPE = "SoftBody";
  const char* typeName() const override { return TYPE; }
  SoftKind kind = SoftKind::Cloth;
  vec3 size{2, 1.5f, 0};                // cloth/flag: width x height; rope/bridge: x = length (z: bridge width); jelly: x = radius; cube: edge
  int resolution = 16;                  // particles along the longest side
  float mass = 2;                       // kg
  float compliance = 0.0001f;           // stretch (m/N, 0 = stiff)
  float shearCompliance = 0.0002f;
  float bendCompliance = 1.0f;          // < 0: no bend constraints (cloth: ~1 drapes, 0.01 is card)
  float pressure = 0;                   // jelly / balloons
  int iterations = 8;
  float damping = 0.1f;
  float friction = 0.5f;
  float thickness = 0.04f;              // rope radius / particle radius
  float gravityScale = 1;
  float drag = 1.2f, lift = 0.15f;      // wind (env::windAt)
  float windScale = 1;
  SoftPin pin = SoftPin::TopEdge;
  std::string pins;                     // Custom: vertex indices "0 5 10"
  int attachTo = 0;                     // entity whose transform the pins follow (0: this entity)
  bool twoWay = false;                  // attachTo's body feels the pull (springs instead of pins)
  std::string model;                    // Mesh kind: a glTF (its first mesh)
  vec3 color{0.8f, 0.15f, 0.12f};
  std::string texture;                  // optional base colour texture (flags)
  float roughness = 0.8f;
  bool castShadows = true;
  // runtime
  BodyId body = NO_BODY;
  u32 gen = 0;
  std::shared_ptr<SoftBodyRt> rt;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
};
// bones / custom anchors: this frame's world targets for the pinned vertices in pin order (overrides attachTo this frame)
void softBodyPinTargets(Entity& e, const std::vector<dvec3>& worldTargets);
void registerSoftBodies();

}  // namespace kosmos
