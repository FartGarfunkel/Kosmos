// scene.h: entities, components and reflection.
// An Entity has a name, a parent, a local transform (double position, quaternion) and components. Components describe
// their fields once (Field list in their ComponentType); from that one description come the inspector, saving and
// loading, undo, play-mode restore and the live API's get/set. The game module registers its own behaviours (Script)
// and components the same way; everything it registers is dropped when it hot-reloads.
//
// Frames: a child's transform is in its parent's frame (a player on a planet lives in the planet's rotating frame).
// Exception: a Body orbiting another Body is placed by its orbit in the parent's *inertial* frame (moons do not spin
// with their planet).
#pragma once
#include "planet.h"
#include "physics.h"
#include "render.h"
#include "space.h"

namespace kosmos {

class Entity;
class Scene;
struct WorldXf;
struct AnimEvent;   // anim.h

// ---- reflection -----------------------------------------------------------------------------------------------------
enum class FieldType : u8 { Bool, Int, Float, Double, U64, Vec3, Color, DVec3, String, Enum, Angle };
struct Field {
  std::string name;
  FieldType type = FieldType::Float;
  std::function<void*(void*)> ptr;   // component -> field address
  float min = 0, max = 0;            // slider range (0,0 = free drag)
  std::string tip;
  std::vector<std::string> enumNames;
  std::string group;                 // inspector section
  std::string hint;                  // the inspector's picker: "asset:model" (texture audio script prefab ui animgraph tileset
                                     // scene; "asset:model,prefab"), "entity" (an Int/U64 entity id), "entityname" (a String)
};
json fieldGet(void* comp, const Field& f);
bool fieldSet(void* comp, const Field& f, const json& v);
// KFIELD(Type, member.path, FieldType, min, max, "tip") -> a Field reading comp->member.path
#define KFIELD(T, member, ftype, ...) \
  ::kosmos::makeField(#member, ftype, [](void* o) -> void* { return &static_cast<T*>(o)->member; }, ##__VA_ARGS__)
Field makeField(const char* path, FieldType t, std::function<void*(void*)> p, float mn = 0, float mx = 0, const char* tip = "");
Field enumField(Field f, std::vector<std::string> names);
Field inGroup(Field f, const char* group);
Field assetField(Field f, const char* kinds);   // a String holding a file path: picker, thumbnail, drop from the Assets panel
Field entityField(Field f);                     // an Int/U64 holding an entity id: picker, drop from the Hierarchy

struct Component {
  virtual ~Component() = default;
  virtual const char* typeName() const = 0;
  Entity* entity = nullptr;
  virtual void onAdd(Scene&) {}
  virtual void onRemove(Scene&) {}
  virtual void onEdited(Scene&, const Field&) {}   // a field changed (inspector, API, undo)
  virtual void update(Scene&, double dt) {}         // every frame, editing or playing
  virtual void save(json&) const {}                 // extra data beyond the fields
  virtual void load(Scene&, const json&) {}
  virtual void draw(const Scene&, const WorldXf&, FrameScene&) const {}   // extra things to draw (buildFrame)
};
struct ComponentType {
  std::string name, category, help;
  std::vector<Field> fields;
  std::function<std::unique_ptr<Component>()> make;
  bool addable = true;
  int module = 0;
  // versions: a scene records each component type's version ("componentVersions", kosmos.scene/2; older files are
  // version 1). Loading data written by an older version runs migrate(component JSON, from) first, before the fields
  // are set. Bump version when a field's meaning or default changes (Terrain 2: genVersion, absent = 1).
  int version = 1;
  std::function<void(json& comp, int fromVersion)> migrate;
};
void registerComponentType(ComponentType t);
const std::vector<ComponentType>& componentTypes();
const ComponentType* componentType(const std::string& name);
void dropModuleComponentTypes(int module);

// ---- entities -------------------------------------------------------------------------------------------------------
class Entity {
 public:
  u32 id = 0;                        // this session's handle (network id ranges, undo); not stable across files
  u64 guid = 0;                      // stable 64-bit id: saved, the same on every machine and in every save of a world
  std::string name;
  u32 parent = 0;
  std::vector<u32> children;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  vec3 scale{1};
  bool enabled = true;
  // (parity1) tags/groups ("enemy", "door", "pickup"): saved with scenes and prefabs, edited in the Inspector, found with
  // Scene::findTagged, the Hierarchy filter "#enemy", Luau scene.tagged / e.tags / e:hasTag
  std::vector<std::string> tags;
  bool hasTag(std::string_view t) const { return std::find(tags.begin(), tags.end(), t) != tags.end(); }
  bool addTag(const std::string& t);      // false if it had it (or t is empty)
  bool removeTag(std::string_view t);     // false if it did not have it
  std::vector<std::unique_ptr<Component>> comps;
  Component* get(const std::string& type) const;
  template <class T> T* get() const {
    for (auto& c : comps)
      if (c->typeName() == T::TYPE || strcmp(c->typeName(), T::TYPE) == 0) return static_cast<T*>(c.get());
    return nullptr;
  }
};
struct WorldXf {
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  dvec3 toWorld(dvec3 local) const { return pos + rot * local; }
  dvec3 toLocal(dvec3 world) const { return glm::inverse(rot) * (world - pos); }
};

// ---- built-in components --------------------------------------------------------------------------------------------
enum class BodyKind : u8 { Star, Planet, Moon, GasGiant, Asteroid };
struct Body : Component {
  static constexpr const char* TYPE = "Body";
  const char* typeName() const override { return TYPE; }
  BodyKind kind = BodyKind::Planet;
  double radius = 2000;
  double mu = 3.9e7;           // gravitational parameter G*M (m^3/s^2): surface gravity = mu / r^2
  Orbit orbit;                 // around the parent entity's Body (none if the parent has no Body)
  Spin spin;
  bool onRails = true;
  double surfaceGravity() const { return mu / (radius * radius); }
  dvec3 gravityAt(dvec3 local) const;   // planet-local position -> acceleration
  void update(Scene&, double dt) override;
};
struct Terrain : Component {
  static constexpr const char* TYPE = "Terrain";
  const char* typeName() const override { return TYPE; }
  PlanetParams p;
  vec3 waterColor{0.02f, 0.13f, 0.21f};
  std::unique_ptr<PlanetTerrain> rt;
  // a world store holding this terrain's baked chunks (worldstore.cpp): saves made for it write {"store": ...} instead
  // of the chunks, and loads of such a reference ask it for them
  static inline std::function<bool(const Terrain&, json&)> storeSave;
  static inline std::function<bool(Terrain&, const json&, std::vector<SdfEdit>& edits, u64& first, std::shared_ptr<const BakedLayer>& baked)> storeLoad;
  void onAdd(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};
struct Atmosphere : Component {
  static constexpr const char* TYPE = "Atmosphere";
  const char* typeName() const override { return TYPE; }
  float height = 400;                 // metres above the radius
  vec3 rayleigh{0.18f, 0.42f, 1.0f};
  float density = 1.0f, mie = 0.4f;
};
struct Star : Component {
  static constexpr const char* TYPE = "Star";
  const char* typeName() const override { return TYPE; }
  float temperature = 5800;
  float intensity = 20;
  u64 starId = 0;
  StarClass cls = StarClass::G;
};
enum class GridPhysics : u8 { None, Static, Dynamic };
enum class GridRender : u8 { Auto, Mesh, RayMarch };   // Auto: ray-march dense grids of small voxels
enum class GridAnchor : u8 { None, Base, Terrain };    // what holds a destructible grid up (voxel_destruct.cpp)
struct GridRuntime;                                    // chunk meshes, physics parts, GPU data (voxel_grid.h)
struct Grid : Component {   // methods in voxel_runtime.cpp
  static constexpr const char* TYPE = "Grid";
  const char* typeName() const override { return TYPE; }
  VoxelGrid grid;
  GridPhysics physicsMode = GridPhysics::Static;
  float voxelSize = 0.25f;
  u8 style = 0;                // 0 cubes, 1 smooth, 2 sharp
  u8 renderMode = 0;           // GridRender
  bool castShadows = true;
  float density = 1000;        // kg/m3 (dynamic grids)
  // destruction: pieces cut off from the anchor fall as new dynamic grids
  bool destructible = false;
  u8 anchor = (u8)GridAnchor::Base;
  int anchorLayers = 1;        // Base: voxel layers at the bottom that hold the grid up
  int support = 0;             // structural support: the voxels of weight one voxel of a thin neck holds (0 = off). A part
                               // held only through a thin neck (a 1-voxel column, a beam) heavier than that breaks off
  int maxPieces = 16;          // per split; the smallest beyond this become debris
  int debrisVoxels = 64;       // pieces smaller than this are debris (short-lived, debris layer)
  float debrisLifetime = 5;    // seconds
  float lifetime = 0;          // > 0: removed after this many seconds of play (debris)
  int splitFrom = 0;           // a piece cut off this entity: clients remove its voxels there too (network)
  vec3 splitOffset{0};         // the piece's voxel (0,0,0) in the source grid's coordinates
  BodyId body = NO_BODY;
  vec3 com{0};                 // centre of mass offset (dynamic grids)
  std::shared_ptr<GridRuntime> rt;
  // a world store (worldstore.cpp) keeps grids as their own files, written only when changed: saves made for it write
  // {"store": ...} instead of the voxels, and loads of such a reference read the file
  static inline std::function<bool(const Grid&, json&)> storeSave;
  static inline std::function<bool(Grid&, const json&)> storeLoad;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
  void onRemove(Scene&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
  void draw(const Scene&, const WorldXf&, FrameScene&) const override;
};
// Mesh: the entity's MeshRenderer model as a triangle mesh (static/kinematic; a dynamic body uses Convex instead).
// Convex: convex hull(s) of that model, split into up to `hulls` pieces (physics_shapes.cpp). Both follow the
// entity's scale; `size` is unused for them.
enum class PropShape : u8 { Box, Sphere, Capsule, Cylinder, Mesh, Convex };
struct RigidBody : Component {
  static constexpr const char* TYPE = "RigidBody";
  const char* typeName() const override { return TYPE; }
  PropShape shape = PropShape::Box;
  vec3 size{0.5f};             // box half extents / radius in x / capsule and cylinder (radius, half height)
  int hulls = 1;               // Convex: most convex pieces the model is split into (1 = one hull round everything)
  bool continuous = false;     // continuous collision (fast small things do not pass through thin walls)
  Motion motion = Motion::Dynamic;
  float density = 600, friction = 0.6f, restitution = 0.2f;
  vec3 color{0.8f, 0.5f, 0.2f};
  PhysLayer layer = PhysLayer::Auto;   // collision layer (physics.h)
  bool isSensor = false;               // trigger volume: overlap events, no collision (hidden while playing)
  std::string triggerTags;             // (parity1) sensor: only entities with one of these tags (space-separated) trigger it
  BodyId body = NO_BODY;
  void onRemove(Scene&) override;
  void onEdited(Scene& s, const Field&) override { onRemove(s); }   // playing: re-made with the new settings
  void draw(const Scene&, const WorldXf&, FrameScene&) const override;   // physics.debug outline (physics_components.cpp)
};
struct Script : Component {   // a game-module behaviour bound by name (survives hot reload)
  static constexpr const char* TYPE = "Script";
  const char* typeName() const override { return TYPE; }
  std::string behaviour;
  json props = json::object();
  bool started = false;
  // a scripting language (script.cpp) keeps live props while it runs and writes them back here before any save
  static inline void (*syncProps)(const Script&) = nullptr;
  void save(json& j) const override {
    if (syncProps) syncProps(*this);
    j["props"] = props;
  }
  void load(Scene&, const json& j) override { if (j.contains("props")) props = j["props"]; }
};
// Scene-wide settings: gravity where no planet pulls (flat worlds, interiors, space stations), and the like.
struct World : Component {
  static constexpr const char* TYPE = "World";
  const char* typeName() const override { return TYPE; }
  vec3 gravity{0, -9.81f, 0};
};
// Walks its entity (a sun) across the sky of a flat world: sunrise at 0.25, noon at 0.5, sunset at 0.75.
struct DayCycle : Component {
  static constexpr const char* TYPE = "DayCycle";
  const char* typeName() const override { return TYPE; }
  double dayLength = 1200;    // seconds per day
  double timeOfDay = 0.32;    // at scene time 0
  double tilt = 0.45;         // how far south the sun's path leans (radians)
  double distance = 1.5e11;   // metres
  double now(const Scene& s) const;   // 0..1
  void update(Scene&, double dt) override;
};
// Marks an entity made from a prefab file (for "open prefab" / "update from prefab").
// The root of a live prefab instance (prefab_live.cpp, prefabs.h): which file, which entity of the file each entity of
// the instance is (parts: {"<entity id>": <prefab entity id>}), and what the instance changed (overrides: "<prefab
// id>|<what>": name pos rot scale enabled parent Type.field +Type -Type -entity). Saved with the scene, kept by undo.
struct PrefabLink : Component {
  static constexpr const char* TYPE = "PrefabLink";
  const char* typeName() const override { return TYPE; }
  std::string path;   // project-relative
  json parts = json::object();
  json overrides = json::array();
  void save(json& j) const override {
    if (!parts.empty()) j["parts"] = parts;
    if (!overrides.empty()) j["overrides"] = overrides;
  }
  void load(Scene&, const json& j) override {
    parts = j.contains("parts") && j["parts"].is_object() ? j["parts"] : json::object();
    overrides = j.contains("overrides") && j["overrides"].is_array() ? j["overrides"] : json::array();
  }
};
struct SpawnPoint : Component {
  static constexpr const char* TYPE = "SpawnPoint";
  const char* typeName() const override { return TYPE; }
  int team = 0;
};
// A space frame (flight.h): an inertial frame centred on its parent body that does not turn with it. Ships in space and
// floating players live in one (a planet's near it, the star's between the planets). Scene::world places it like an
// orbit (parent's position, its own rotation).
struct SpaceFrame : Component {
  static constexpr const char* TYPE = "SpaceFrame";
  const char* typeName() const override { return TYPE; }
};

// A behaviour's settings (its Script::props keys), shown in the inspector as real widgets with a reset to the default.
// type: bool int float string vec3 color enum (options) asset:<kinds> entity list curve json; empty = from the default.
// Behaviour code reads them as before: s.props.value("speed", 4.2).
struct PropSpec {
  std::string name, type;
  json def;
  float min = 0, max = 0;            // slider range (0,0: free drag)
  std::string tip, group;
  std::vector<std::string> options;  // enum choices
};
PropSpec propSpec(const std::string& name, json def, const std::string& tip = "", float min = 0, float max = 0, const std::string& type = "");

// behaviours: game code attached to entities through Script
struct NetCall;   // net.h
struct Behaviour {
  std::string name, help;
  std::function<void(Scene&, Entity&, Script&)> start, stop;
  std::function<void(Scene&, Entity&, Script&, double dt)> update;
  std::function<void(Scene&, Entity&, Script&, const ContactEvent&)> contact;   // optional: physics events (userA = self)
  std::function<void(Scene&, Entity&, Script&, double dt)> lateUpdate;          // optional: after the physics step
  std::function<void(Scene&, Entity&, Script&, const AnimEvent&)> animEvent;   // optional: its Animator's events (anim.h)
  std::function<void(Scene&, Entity&, Script&, const NetCall&)> netEvent;       // optional: net::sendEvent (net.h)
  int module = 0;
  std::vector<PropSpec> props;       // optional: its settings, for the inspector (and Help > Reference)
};
void registerBehaviour(Behaviour b);
const Behaviour* findBehaviour(const std::string& name);
// names no registered behaviour has (e.g. "lua:scripts/door.lua"): a scripting language supplies them (stable pointers)
void setBehaviourResolver(std::function<const Behaviour*(const std::string&)> fn);
const std::vector<Behaviour>& behaviours();
void dropModuleBehaviours(int module);

// What a Scene::save() is for. File (the default): everything goes into the JSON. Memory: snapshots this process keeps
// (undo, play/stop): big immutable data (baked terrain) is kept by reference. Store: a world store writes the scene and
// keeps baked chunks in its own region files. Set it round a save with SaveScope.
// Net: a joining client's copy; baked terrain goes as a list of what exists, the client asks for regions as it needs them.
enum class SaveFor : u8 { File, Memory, Store, Net };
SaveFor saveFor();
struct SaveScope {
  SaveFor prev;
  explicit SaveScope(SaveFor f);
  ~SaveScope();
  SaveScope(const SaveScope&) = delete;
  SaveScope& operator=(const SaveScope&) = delete;
};
u64 newGuid();   // a random non-zero 64-bit entity id
// (polishA) entities that are not written into file and world-store saves because they come back by themselves (a
// Fauna's untamed creatures). Network copies and memory snapshots (undo, play/stop) keep everything. A filter returns
// true to leave an entity (and everything under it) out.
void addSaveFilter(std::function<bool(const Entity&)> leaveOut);
bool savesEntity(const Scene& sc, const Entity& e);
// (polishA) stable asset ids (asset_ids.cpp): saving a component adds its asset paths' ids ("$assets": {field: id});
// loading one whose file is gone finds the file again by its id (renamed or moved) before the fields are set
struct AssetRefHooks {
  static inline std::function<void(const Component&, json&)> save;
  static inline std::function<void(const std::string& type, json&)> fix;
};   // false: it or an ancestor is left out of a save made now (saveFor())

// ---- the scene ------------------------------------------------------------------------------------------------------
class Scene {
 public:
  std::string name = "Untitled";
  std::string path;                 // file it was loaded from / saved to
  double time = 0;                  // simulation clock, seconds (orbits, spins)
  double timeScale = 1;
  bool paused = false;
  bool playing = false;             // play mode: scripts and physics run
  u32 activeFrame = 0;              // the entity (a planet) physics simulates in
  u64 starId = 0;
  std::vector<dvec3> lodViewers;    // world positions that drive terrain detail this frame (cameras)
  std::vector<dvec3> streamViewers; // more of them that are not cameras (stream anchors: streaming.h); requested, not drawn
  std::vector<std::pair<u32, dvec3>> physicsViewers;   // (frame entity, local pos): players and bodies near terrain
  u64 revision = 0;                 // bumps on any structural change (editor caches)

  Entity* create(const std::string& name, u32 parent = 0);
  void destroy(u32 id);
  Entity* get(u32 id) const;
  Entity* findGuid(u64 guid) const;
  Entity* find(const std::string& name) const;
  std::vector<u32> findTagged(std::string_view tag) const;   // (parity1) every entity with the tag, by id
  std::vector<u32> roots() const;
  void setParent(u32 id, u32 parent, bool keepWorld = true);
  WorldXf world(u32 id) const;
  WorldXf world(const Entity* e) const;
  Component* addComponent(Entity* e, const std::string& type);
  template <class T> T* add(Entity* e) { return static_cast<T*>(addComponent(e, T::TYPE)); }
  void removeComponent(Entity* e, Component* c);
  u32 bodyOf(u32 id) const;          // nearest ancestor (or self) that is a Body
  u32 planetAt(dvec3 worldPos) const;   // the Body whose sphere of influence holds the point (0 = deep space)

  void update(double dt);
  void buildFrame(FrameScene& fs) const;
  json save() const;
  void load(const json& j);          // updates in place where it can (fast undo / play-stop restore)
  // prefabs: an entity and everything under it, as JSON (projects/<p>/prefabs/*.prefab.json)
  json saveSubtree(u32 root) const;
  // new ids; returns the new root (remap: prefab id -> new id). Prefab links inside keep pointing at their entities.
  u32 instantiate(const json& prefab, u32 parent, dvec3 pos, std::unordered_map<u32, u32>* remapOut = nullptr);
  void clear();
  const std::unordered_map<u32, std::unique_ptr<Entity>>& entities() const { return ents_; }
  u32 nextId = 1;
  // one entity, in place by id (Scene::load; network spawns fix up children lists). versions: the file's
  // "componentVersions" (null: this engine's own, as for network spawns)
  void loadEntity(const json& je, const json* versions = nullptr);
  static json componentVersions();   // {"Type": version} of every registered component type
 private:
  std::unordered_map<u32, std::unique_ptr<Entity>> ents_;
  std::unordered_map<u64, u32> guids_;
  void setGuid(Entity& e, u64 guid);
};

json entityToJson(const Entity& e);
void registerBuiltinComponents();

}  // namespace kosmos
