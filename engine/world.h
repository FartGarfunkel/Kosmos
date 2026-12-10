// world.h: world building for large outdoor worlds (registerWorldBuilding() in Engine::init):
//  - Scatter (scatter.cpp): foliage and props on a terrain by rules. What: procedural grass tufts, bushes, conifers,
//    broadleaf trees, rocks, or any glTF model. Where: density, terrain material, slope, altitude, noise clumping,
//    never on edited ground or roads. How: random scale/yaw, align to the ground normal, sink, LOD and fade distances.
//    Placement is deterministic from the terrain seed (+ the layer seed), generated per tile on the job pool (tiles
//    line up with the terrain's chunk grid on flat worlds and with a cube-sphere grid on planets), drawn instanced per
//    tile with frustum culling, wind sway and distance thinning (world_render.h). Trees and rocks get static colliders
//    near players.
//  - Spline (spline.cpp): a curve of control points (Catmull-Rom, Bezier with handles, or linear; open or closed) that
//    extrudes a profile (road with lane markings, dirt road, path, river, railway, wall) with UV tiling, repeats props
//    along it (posts, fences, power poles, guard rails, or a glTF model), and conforms the terrain to itself: live
//    (a TerrainShaper: move a point and the ground follows) or baked into the terrain's edit log (SdfEdits).
//    The editor edits points with gizmos (viewport tool + Splines panel).
//  - RoadGenerator (road.cpp): an endless procedural road for driving games: a deterministic chain of straights and
//    transition curves keyed by its seed, steered round steep ground and the sea, with a smoothed height profile; built
//    and shaped into the terrain piece by piece ahead of the viewer and dropped behind. `road.generate [km]`.
//  - Floating origin (origin.cpp): on flat worlds the physics frame is rebased near the players (positions everywhere
//    stay doubles in the terrain's frame), so driving thousands of km from the origin is as steady as at home.
// Heightmaps (16-bit PNG/RAW as a flat terrain's base height) are Terrain fields (planet.h) with a `terrain.heightmap`
// command here.
#pragma once
#include "scene.h"
#include "world_render.h"

namespace kosmos {

// ---- scatter --------------------------------------------------------------------------------------------------------
enum class ScatterKind : u8 { Grass, Bush, Conifer, Broadleaf, Rock, Model, Flora };
enum class ScatterCollider : u8 { None, Trunk, Sphere, Box };
struct ScatterRt;
struct Scatter : Component {
  static constexpr const char* TYPE = "Scatter";
  const char* typeName() const override { return TYPE; }
  ScatterKind kind = ScatterKind::Grass;   // changing it loads that kind's defaults
  std::string model;                        // Model: glTF path (project-relative)
  std::string species;                      // Flora: a procedural species id ("tree:1234", life.h), grown by the species provider
  u64 seed = 1;                             // mixed with the terrain's seed: layers differ, worlds repeat
  float density = 2.5f;                     // instances per square metre
  float maxDistance = 60;                   // metres: nothing beyond
  float fadeStart = 0.6f;                   // fraction of maxDistance where instances start thinning out
  float lodDistance = 25;                   // procedural trees/rocks: simpler mesh beyond this
  // where
  std::string materials = "soil";           // terrain materials it grows on (comma separated names; empty = any)
  float minSlope = 0, maxSlope = 32, slopeFalloff = 6;   // degrees
  float minAltitude = -10000, maxAltitude = 10000, altitudeFalloff = 10;   // metres above the base surface
  bool aboveWater = true;                   // nothing under the sea
  float noiseScale = 0;                     // metres: clumps (forests, meadows); 0 = even cover
  float noiseThreshold = 0;                 // -1..1: higher = fewer, smaller clumps
  float noiseFalloff = 0.3f;                // soft clump edges
  // how
  float scaleMin = 0.8f, scaleMax = 1.25f;
  bool randomYaw = true;
  float alignToNormal = 0.5f;               // 0 straight up .. 1 along the ground's normal
  float sink = 0.03f;                       // metres (times the scale) into the ground
  vec3 color{1};                            // tint (grass also takes the terrain's grass colour)
  float colorVariation = 0.15f;
  bool castShadows = false;
  float wind = 1;                           // how much the wind moves it
  // physics (play mode, near players and vehicles)
  ScatterCollider collider = ScatterCollider::None;
  float colliderRadius = 0.3f, colliderHeight = 5;   // metres at scale 1 (trunk: capsule; sphere: radius)
  float colliderRange = 40;
  // read-only
  int instances = 0, tiles = 0;
  ScatterRt* rt = nullptr;
  // (worldgen) run-time settings of the layers the biome manager owns (worldgen_scatter.cpp); not saved
  int biome = -1;                           // grows only where this biome is (tiles and candidates elsewhere skipped early)
  bool cave = false;                        // on cave floors between caveDepth metres under the ground, not on the surface
  vec2 caveDepth{8, 120};
  bool niche = true;                        // Flora: the species' climate niche filters candidates
  float swayHeight = 0;                     // Model: the model height (m) that sways fully in the wind (0 = 6: trees)
  std::shared_ptr<const std::unordered_set<u64>> hidden;   // instance ids taken out (promoted to entities: trees)

  Scatter();
  ~Scatter() override;
  void onAdd(Scene&) override;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
};
void scatterPreset(Scatter& s, ScatterKind k);
// (worldgen) the instances of a layer near a terrain-local point: stable ids (seed, tile, candidate) and placement
struct ScatterInstance { u64 id = 0; dvec3 pos{0}; quat rot{1, 0, 0, 0}; float scale = 1; vec3 tint{1}; };
void scatterNear(const Scatter& s, dvec3 local, double radius, std::vector<ScatterInstance>& out);
void scatterRefresh(Scatter& s, dvec3 lo, dvec3 hi);
double scatterGenMs(const Scatter& s);
bool scatterBuildMesh(const Scatter& s, const PlanetParams& terrain, bool lo, WMesh& out);   // a layer's procedural mesh                 // a tile's placement time (job thread, smoothed)   // regenerate this layer's tiles in a terrain-local box
void scatterInvalidate(u32 terrainEntity, dvec3 lo, dvec3 hi);   // regenerate every layer's tiles in a terrain-local box
// Flora layers: a subsystem (life_flora.cpp) grows the meshes of a species id and may refuse a candidate point (its
// biome niche). `mesh` runs on the main thread (lo: the simpler LOD); `keep` runs on placement jobs (thread-safe):
// rnd is a 0..1 value fixed for that candidate. Both get the terrain's parameters (climate, palette, seed).
struct ScatterSpeciesProvider {
  std::function<bool(const std::string& species, const PlanetParams& terrain, bool lo, WMesh& out)> mesh;
  std::function<bool(const std::string& species, const PlanetGen& gen, dvec3 p, dvec3 up, float rnd)> keep;
};
void scatterSetSpeciesProvider(ScatterSpeciesProvider p);

// ---- splines --------------------------------------------------------------------------------------------------------
enum class SplineType : u8 { CatmullRom, Bezier, Linear };
enum class SplineProfile : u8 { None, Road, DirtRoad, Path, River, Rail, Wall };
enum class SplineRepeat : u8 { None, Posts, Fence, PowerPoles, GuardRail, Model };
enum class SplineConform : u8 { None, Shape };   // Shape: live terrain shaper. Edits are baked with spline.bake
enum class SplineUp : u8 { Terrain, Parallel };  // up = the terrain's up (roads) or a parallel-transport frame (rails in the air)
struct SplinePoint {
  dvec3 pos{0};          // entity-local
  dvec3 handle{0};       // Bezier: out-handle offset (the in-handle mirrors it); zero = automatic
  float width = 1;       // multiplies the spline's width here
  float tilt = 0;        // degrees of banking
};
struct SplineSample {    // a baked point (entity-local)
  dvec3 pos{0}, tangent{0, 0, -1}, up{0, 1, 0};
  double dist = 0;       // arc length from the start
  float width = 1, tilt = 0;
};
struct SplineRt;
struct Spline : Component {
  static constexpr const char* TYPE = "Spline";
  const char* typeName() const override { return TYPE; }
  SplineType type = SplineType::CatmullRom;
  bool closed = false;
  SplineUp upMode = SplineUp::Terrain;
  float resolution = 2;               // metres between baked samples
  SplineProfile profile = SplineProfile::Road;
  float width = 7;                    // metres (road: the paved part)
  int lanes = 2;                      // road markings: lanes (0 = none)
  float shoulder = 1.0f;              // metres of gravel beside the paved part
  float thickness = 0.5f;             // metres the sides reach down (hide the ground's seams)
  float uvTiling = 1;                 // texture metres per uv unit along
  float heightOffset = 0.04f;         // metres above the shaped ground
  bool drape = false;                 // follow the terrain's surface instead of the points' heights
  SplineConform conform = SplineConform::Shape;
  float falloff = 6;                  // metres over which the shaped ground blends back into the terrain
  float depth = 0;                    // river: channel depth below the water (m)
  float flowSpeed = 1.2f;             // river: how fast the water runs along the spline (m/s; the water's normal maps)
  SplineRepeat repeat = SplineRepeat::None;
  std::string repeatModel;            // Model: glTF path
  float repeatSpacing = 4;            // metres
  float repeatOffset = 0;             // metres right of the edge (negative: inward), from the paved edge
  bool repeatBothSides = false;
  bool castShadows = true;
  bool collide = false;               // a physics collider from the mesh (bridges where there is no ground)
  std::vector<SplinePoint> points;    // saved with the entity
  // read-only
  float length = 0;
  SplineRt* rt = nullptr;

  Spline();
  ~Spline() override;
  void onAdd(Scene&) override;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
  void changed();                     // points edited from code: rebuild the mesh and the shaping
  // curve queries, entity-local
  dvec3 evaluate(int segment, double t) const;   // segment i runs from point i to i+1 (wraps when closed)
  int segments() const;
  void bake(std::vector<SplineSample>& out, double step) const;
};
// SdfEdits along a spline (flatten + cut + fill), appended to its terrain's edit log: permanent, saved, networked
int splineBakeEdits(Scene& sc, Entity& e);

// ---- the endless road -------------------------------------------------------------------------------------------------
struct RoadRt;
struct RoadGenerator : Component {
  static constexpr const char* TYPE = "RoadGenerator";
  const char* typeName() const override { return TYPE; }
  u64 seed = 7;
  dvec3 start{0};                     // terrain-local start (y ignored)
  float heading = 0;                  // degrees: the direction it sets off in (0 = +x)
  float keepHeading = 0.6f;           // 0 wanders anywhere .. 1 holds its heading (cross-country highway)
  float width = 7;
  int lanes = 2;
  float shoulder = 1.2f;
  float falloff = 10;                 // metres: minimum blend into the terrain (deep cuts and fills get wider banks)
  float minRadius = 300;              // metres: tightest curve
  float straightness = 0.55f;         // share of straights
  float smoothing = 220;              // metres: the height profile's smoothing window
  float lookAhead = 2500, keepBehind = 1200;   // metres of road kept built round the viewer
  bool poles = true;                  // power poles on the right
  float poleSpacing = 45;
  bool shape = true;                  // shape the terrain under it (else the road floats on its profile)
  // read-only
  float generatedKm = 0, viewerKm = 0;
  int pieces = 0;
  RoadRt* rt = nullptr;

  RoadGenerator();
  ~RoadGenerator() override;
  void onAdd(Scene&) override;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
  bool pointAt(double metres, dvec3& pos, dvec3& dir);   // terrain-local point on the centreline (generates as needed)
  void generateTo(double metres);
};

// ---- floating origin ------------------------------------------------------------------------------------------------
struct OriginSettings {
  bool enabled = true;
  double rebaseDistance = 2000;       // metres from the physics origin before it moves
  double grid = 1024;                 // the origin snaps to this grid
  int rebases = 0;
};
OriginSettings& originSettings();

void registerWorldBuilding();         // Engine::init: components, commands, panels, render sources

}  // namespace kosmos
