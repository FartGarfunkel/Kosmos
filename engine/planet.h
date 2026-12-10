// planet.h: smooth voxel planets.
//  - PlanetParams: everything that shapes a planet (all live-editable in the inspector; a change regenerates).
//  - PlanetGen: the signed-distance generator (continents, ridged mountains, hills, 3D-warped cliffs and overhangs,
//    spaghetti caves, ore veins, surface materials). Thread-safe (const), used by worker jobs.
//  - PlanetTerrain: the runtime. An octree of 32^3-cell chunks over the planet volume; nodes near the camera split
//    down to the finest voxel (PlanetParams::voxel), far ones stay coarse, so the same planet is seen from orbit and
//    from its surface. Chunks are generated and meshed on worker threads; the drawn LOD0 meshes are also the physics
//    colliders. Edits (SdfEdit) are kept as an ordered log applied during generation, so every level of detail
//    shows them, saves are tiny (seed + edits) and edits replicate over the network as small messages.
// All positions here are in the planet's local frame: origin at its centre, rotating with it.
#pragma once
#include <map>

#include "voxel.h"

namespace kosmos {

// Sphere: a planet (origin at its centre). Plane: an endless flat world (origin at sea-level-ish zero, y up), for
// driving games, RPG worlds, survival maps; same generator, same tools, same LOD, endless in x and z.
enum class TerrainShape : u8 { Sphere, Plane };

// Smooth: surface nets (Astroneer, No Man's Sky). Blocks: cubes of `voxel` size (Minecraft, Ace of Spades), same
// generator, edits and physics. Sharp: dual contouring (QEF vertices): dug walls, flattened roads and cube brushes keep
// crisp edges while the natural ground stays smooth.
enum class TerrainStyle : u8 { Smooth, Blocks, Sharp };

// Generator versions (DokuQuest's genVersion, docs/audit/B_world.md item 3): a terrain keeps the version it was made
// with, so a later change to PlanetGen never moves the ground under an old world's edits. PlanetGen branches on
// params().genVersion wherever its output changes; bump CURRENT and note what changed here. Scenes from before this
// field read as 1. "Upgrade terrain" (terrain.upgrade) bakes every edit first, then takes the new version: only ground
// never edited (never baked) comes out of the new generator.
//   1: the generator of 2026-12 (continents, ridged mountains, hills, 3D warp, spaghetti caves, 4 ores)
//   2: (worldgen) data-driven biomes (ground materials, shape tweaks), strata, ores by depth/tier/biome, caverns,
//      structures carved into the field (worldgen.h)
constexpr int CURRENT_GEN_VERSION = 2;

struct PlanetParams {
  int genVersion = CURRENT_GEN_VERSION;
  TerrainShape shape = TerrainShape::Sphere;
  TerrainStyle style = TerrainStyle::Smooth;
  u64 seed = 1;
  double radius = 2000;          // metres (sea-level-ish base radius); on a plane: the size of continents
  float voxel = 0.25f;           // finest cell size, metres
  float maxHeight = 320;         // envelope above the radius (culling and the octree shell)
  float maxDepth = 120;          // how deep caves and digging can reach below the radius
  bool ocean = true;
  float seaLevel = 0;            // ocean surface relative to the radius
  float continentFreq = 1.0f;
  float continentHeight = 70;
  float mountainFreq = 1.0f;
  float mountainHeight = 200;
  float hillHeight = 18;
  float detailHeight = 1.2f;
  float warp = 0.35f;            // 3D warp: cliffs, overhangs, arches
  float caves = 0.5f;            // 0 none .. 1 many
  float ores = 0.5f;
  float snowLine = 170;          // metres above the radius
  float soilDepth = 1.6f;
  float lodDistance = 4.0f;      // a node splits when the camera is closer than this many node sizes
  // (worldgen, generator 2+) biomes, ores and structures come from worldgen.h's data
  std::string biomes;            // which biomes: "" all, "none" off (the old look), or a comma list of names
  int tier = 1;                  // ore/structure tier (Starbound-style: the home world 1, farther worlds higher)
  float caverns = 0.4f;          // 0 none .. 1 many big caverns (tunnels: `caves`)
  // palette (the shader paints soil/grass/rock/sand/snow from these; ores use their own material colours)
  vec3 grassColor{0.30f, 0.42f, 0.16f}, soilColor{0.36f, 0.26f, 0.16f}, rockColor{0.42f, 0.40f, 0.38f};
  vec3 sandColor{0.76f, 0.68f, 0.48f}, snowColor{0.92f, 0.94f, 0.97f};
  // flat terrains: a 16-bit heightmap (PNG or RAW) as the base height, centred on the origin, blended with the
  // generator (whose detail noise always stays on top). heightmap.cpp
  std::string heightmap;         // project-relative or absolute path; empty = none
  float hmPixel = 4;             // metres per pixel
  float hmHeight = 200;          // metres for the full 16-bit range
  float hmOffset = 0;            // metres added to every height (0 = the base surface)
  float hmBlend = 1;             // 0 the generator only .. 1 the heightmap only
  bool hmTile = false;           // repeat the image; else the generator takes over outside it
  float hmFade = 150;            // metres over which the image fades into the generator at its border
  json toJson() const;
  void fromJson(const json& j);
  // (polishB) how far below the radius the octree shell must reach: maxDepth is measured from the local ground (caves,
  // digging), and the ground itself can sit this much below the radius (low continents, valleys, the warp)
  double shellDepth() const { return maxDepth + continentHeight + hillHeight + detailHeight + warp * 22.0 + 2.0; }
};

// A 16-bit height image (heightmap.cpp): PNG (16 or 8 bit, grey) or RAW/R16 (little-endian, square or with a width
// from the file name: name_<w>x<h>.raw). Cached by path and file time, shared by every generator that uses it.
struct Heightmap {
  int w = 0, h = 0;
  std::vector<u16> px;
  double sample(double x, double y, bool tile) const;   // bilinear, in pixels; 0..1 (clamped at the border unless tile)
};
std::shared_ptr<const Heightmap> loadHeightmap(const std::string& path, std::string* err = nullptr);

// A procedural change of the generated ground (roads, rivers, building pads): applied inside the generator at every
// level of detail, before edits. Unlike edits it is not logged or saved: whatever made it (a spline, the road
// generator) regenerates it from its own data. PlanetTerrain::setShaper adds/replaces/removes one by key.
struct TerrainShaper {
  virtual ~TerrainShaper() = default;
  dvec3 lo{0}, hi{0};      // terrain-local box round the ground it makes (plane: its x/z extent and lowest/highest
                           // target height; sphere: the shaped surface points)
  float maxDelta = 0;      // the most it moves the ground from the generator's height (deepest cut / highest fill), m
  // the ground it wants at q (a base-surface point: plane (x, 0, z), sphere dir * radius): `height` above the base
  // surface and `w` 0..1 how much (1 = exactly that). False = no change here.
  virtual bool sample(dvec3 q, float& height, float& w) const = 0;
  virtual bool touches(dvec3 boxLo, dvec3 boxHi) const {   // finer test than the box: which chunks must rebuild
    return boxLo.x <= hi.x && boxHi.x >= lo.x && boxLo.y <= hi.y + maxDelta + 50 && boxHi.y >= lo.y - maxDelta - 50 &&
           boxLo.z <= hi.z && boxHi.z >= lo.z;
  }
};
using ShaperPtr = std::shared_ptr<const TerrainShaper>;

struct EditList;     // ordered edit log + spatial index + shapers + baked chunks (terrain_edits.h: copy-on-write
                     // snapshots shared with worker jobs)
struct BakedLayer;   // per-chunk fields the old edits were baked into (terrain_edits.h)
struct BakedChunk;

struct BiomeHit;
struct WgPlaced;
class PlanetGen {
 public:
  explicit PlanetGen(const PlanetParams& p);
  ~PlanetGen();
  const PlanetParams& params() const { return p_; }
  // terrain height (metres above the radius) along a unit direction: no caves, no 3D warp
  float height(dvec3 dir) const;
  float heightAt(dvec3 q) const;   // height at a surface point (sphere: dir*radius; plane: (x, 0, z))
  bool flat() const { return p_.shape == TerrainShape::Plane; }
  double altitude(dvec3 p) const { return flat() ? p.y : glm::length(p) - p_.radius; }   // above the base surface
  // full density at one point (base + detail + caves + edits): raycasts, spawning, tools
  float density(dvec3 p, const EditList* edits) const;
  u8 materialAt(dvec3 p, const EditList* edits) const;
  // (worldgen) biomes, structures (worldgen_gen.cpp); hasBiomes false on generator 1 or with biomes "none"
  bool hasBiomes() const { return (bool)wg_; }
  BiomeHit biome(dvec3 p) const;
  void structuresIn(dvec3 lo, dvec3 hi, std::vector<WgPlaced>& out) const;   // placed structures whose boxes meet the box
  u64 dataVersion() const;
  // fill a chunk's samples. origin = position of sample (0,0,0). Returns false if the chunk is uniform (nothing to mesh;
  // the samples are then only filled when `always`). A baked chunk (edits->baked) is read instead of generated.
  bool fillChunk(VoxelSamples& s, dvec3 origin, float voxel, const EditList* edits, bool always = false) const;
 private:
  struct Noise;
  PlanetParams p_;
  std::unique_ptr<Noise> n_;
  struct Wg;                                // worldgen state (worldgen_gen.cpp); null = generator 1 behaviour
  std::shared_ptr<Wg> wg_;
  struct WgSample { int b0 = -1, b1 = -1; float blend = 0; int ore = -1; float oreScore = -1, carve = 0; };
  void wgInit();
  float wgHeight(dvec3 q, float c, float land, float mountain, float hills, BiomeHit* bh, bool pads) const;
  float wgCarve(dvec3 p, float d, float voxel, const std::vector<WgPlaced>* st) const;
  float wgRooms(dvec3 p, float d, const std::vector<WgPlaced>& st) const;
  std::shared_ptr<const WgPlaced> placeCell(int def, int face, i64 x, i64 z, int N) const;   // a structure cell (cached per thread)
  void wgOre(dvec3 p, float depth, int biome, WgSample& s) const;
  u8 wgMaterial(dvec3 p, float d, const WgSample& s, float voxel) const;
  float baseField(dvec3 p, float* oreOut, float* soilOut, float voxel = 0, WgSample* ws = nullptr, const std::vector<WgPlaced>* st = nullptr) const;
  float heightBiome(dvec3 q, BiomeHit* bh, bool pads = true) const;
  float detail(dvec3 p) const;
  u8 pickMaterial(dvec3 p, float d, float ore, int oreType, float voxel = 0) const;
  int oreTypeAt(dvec3 p) const;
  std::shared_ptr<const Heightmap> hm_;
  float heightNoise(dvec3 q) const;   // the generator's own relief (heightAt blends a heightmap over it)
  // pull d toward the ground the shapers want (roads, rivers); wOut = their strongest weight here
  float shape(dvec3 p, float d, const std::vector<const TerrainShaper*>& list, float* wOut) const;
};

// A snapshot of a terrain's field (generator + edit log + shapers) that any thread can mesh from while the terrain
// changes: the exact surface of any area, loaded or not (navigation meshes, AI, scatter). Chunk c at `level` has its
// origin at c * chunkSize(level); level 0 is what players walk on.
struct TerrainField {
  std::shared_ptr<const PlanetGen> gen;
  std::shared_ptr<const EditList> edits;
  double chunkSize(int level) const { return CHUNK * (double)gen->params().voxel * double(1 << level); }
  int surfaceClass(int level, ivec3 c) const;   // cheap estimate: 0 all air, 1 may hold the surface, 2 under it (caves)
  bool meshChunk(int level, ivec3 c, MeshData& out) const;   // no skirts; false if the chunk has no surface
  // edits (the log is indexed: these only look near the box)
  void editsIn(dvec3 lo, dvec3 hi, std::vector<const SdfEdit*>& out) const;   // live edits whose reach meets the box
  bool editedAt(dvec3 p, double margin = 0.3) const;         // within an edit's reach (+margin), live or baked
  // boxes where edits changed the ground (live edits' reach boxes, baked level-0 chunks), for vertical extents
  void editBoxes(dvec3 lo, dvec3 hi, std::vector<std::pair<dvec3, dvec3>>& out) const;
  // where `now` differs from `before` (two snapshots of one terrain): boxes of the edits that differ. all = true when
  // that is not known edit by edit (another log or baked layer was loaded): treat everything as changed
  static void changedBoxes(const TerrainField& before, const TerrainField& now, std::vector<std::pair<dvec3, dvec3>>& out, bool& all);
  const std::vector<ShaperPtr>& shapers() const;
  float shapedWeight(dvec3 p) const;                         // 0..1: how much shapers (roads, rivers) own the ground here
  bool inShell(int level, ivec3 c) const;                    // a node the octree can hold (between the deepest digging and the highest peak)
};

struct TerrainStats {
  int chunks = 0, drawn = 0, queued = 0, colliders = 0;
  size_t triangles = 0, gpuBytes = 0;
  int edits = 0;            // live edits (not yet baked)
  u64 editSeq = 0;          // edits ever made (the next edit's sequence number)
  int bakedChunks = 0, bakes = 0;
  size_t bakedBytes = 0;
  double lastGenMs = 0, bakeMs = 0, bakeMainMs = 0;
};

struct TerrainDraw {   // one chunk to draw: the renderer adds the planet's transform
  u32 mesh;            // terrain arena handle (render_terrain.h)
  dvec3 origin;        // chunk origin, planet-local
  float voxel;
  int level;
  vec3 bmin, bmax;     // mesh bounds relative to origin
  float fadeIn = 1;    // LOD cross-fade (PlanetTerrain::updateFades): drawn where the dither noise is under fadeIn
  u8 fadeOct[8] = {};  //   and at or over fadeOct[octant] / 255 (the finer nodes drawn inside it)
  bool caster = true;  // casts shadows (the nodes the octree wants now; not the ones on their way out)
};

class PlanetTerrain {
 public:
  PlanetTerrain();
  ~PlanetTerrain();
  void setParams(const PlanetParams& p);         // regenerates everything (meshes stay until replaced)
  const PlanetParams& params() const { return params_; }
  const PlanetGen& gen() const { return *gen_; }
  TerrainField field() const { return {gen_, edits_}; }
  // Per frame: `lodViewers` drive detail (cameras), `physicsViewers` drive colliders (players, dynamic bodies).
  void update(const std::vector<dvec3>& lodViewers, const std::vector<dvec3>& physicsViewers, bool physics);
  std::vector<dvec3> streamViewers;   // more places that want detail (stream anchors, streaming.h): requested, not drawn
  void collect(std::vector<TerrainDraw>& out) const;   // the chunk set to draw this frame (no holes during LOD changes)
  // queries (planet-local)
  float density(dvec3 p) const;
  u8 materialAt(dvec3 p) const;                  // the material at p (edits included); in air: the ground just under it
  bool raycast(dvec3 origin, dvec3 dir, double maxDist, dvec3& hit, dvec3* normal = nullptr) const;
  double surfaceRadius(dvec3 dir) const;         // radius of the ground along a direction (searches the real field)
  dvec3 upAt(dvec3 p) const { return params_.shape == TerrainShape::Plane ? dvec3(0, 1, 0) : glm::normalize(p); }
  dvec3 groundBelow(dvec3 p) const;              // the ground point under (or over) p, along "up"
  // streaming (streaming.h): the level-0 ground round p is generated (and has colliders, when asked) and none of its
  // baked chunks is still missing; groundKnown: the field at p is the real one (not a baked chunk still on its way)
  bool readyAround(dvec3 p, double radius, bool colliders) const;
  bool groundKnown(dvec3 p) const;
  // edits. Every edit gets the next sequence number; the log holds [editBase(), editCount()), the ones before were
  // baked into chunks (see bake). Edits are stored as 32-byte records (terrain_edits.h): edit() rounds e to them.
  void edit(const SdfEdit& e);
  bool undoEdit();                                   // the newest live edit (baked ones are final)
  int editCount() const;                             // = the next edit's sequence number
  u64 editBase() const;                              // the oldest live edit's sequence number
  std::vector<SdfEdit> editsFrom(int first) const;   // live edits [max(first, editBase), count): new since (network sync)
  json editsToJson() const;                          // the live edits as JSON objects (old format)
  void editsFromJson(const json& j);                 // a JSON array of edits from sequence 0 (old scenes)
  std::vector<u8> logBlob(u64 from = 0) const;       // live edits from `from` as one KED1 blob (32 bytes each)
  // replace the log: edits[0] has sequence `first`; `baked` holds everything before it (null with first 0: nothing).
  // Chunks the change touches rebuild; the rest stay.
  void loadLog(const std::vector<SdfEdit>& edits, u64 first, std::shared_ptr<const BakedLayer> baked);
  void clearEdits();
  // baking (terrain_bake.cpp): edits older than keepSeconds are baked, at every level of detail they reach, into
  // quantised per-chunk fields, and leave the log, so it stays short however long a world is played. On in worlds with
  // a store (worldstore.h); terrain.bake runs a pass anywhere.
  struct BakePolicy {
    bool enabled = false;
    int minEdits = 128;           // a pass starts when this many edits are old enough
    double keepSeconds = 8;       // newer edits stay live (undo, fast digging)
  } bake;
  void bakeNow(bool all);                            // start a pass now (all: the newest edits too); no-op while one runs
  bool bakeWait(double timeoutSec);                  // block until the pass running now is in (tools, flushes, tests)
  bool baking() const;
  std::shared_ptr<const BakedLayer> baked() const;
  // a pass finished: its chunks (every one written at sequence `seq`); a world store writes them to its region files
  std::function<void(const std::vector<std::shared_ptr<const BakedChunk>>& chunks, u64 seq)> onBaked;
  // baked chunks known but not here (stubs: a world store's region files, a server's): the terrain never generates
  // them (the coarser node stays drawn) and asks this for them, every frame it wants them (dedupe there)
  std::function<void(int level, ivec3 c)> onMissing;
  void addBaked(const std::vector<std::shared_ptr<const BakedChunk>>& chunks);   // they arrived (or new stubs)
  int missingWanted() const { return missingWanted_; }   // stub chunks the octree wanted last frame
  // shapers (roads, rivers: see TerrainShaper), one per key; null removes. Chunks the old or new one touches rebuild.
  void setShaper(u64 key, ShaperPtr s);
  int shaperCount() const;
  const TerrainStats& stats() const { return stats_; }
  void dropColliders();                           // when the physics world goes away
  int colliderCount() const;
 private:
  struct Chunk;
  struct Shared;
  struct BakePass;
  std::shared_ptr<BakePass> bakePass_;
  std::vector<std::pair<u64, double>> editTimes_;   // (sequence, when) of live edits made here: bake age
  double bakeRetryAt_ = 0;
  int missingWanted_ = 0, missingCount_ = 0;
  void bakeUpdate();
  void markBox(dvec3 lo, dvec3 hi);                 // chunks (every level) whose samples the box reaches rebuild
  void markAll();
  void publish(std::shared_ptr<const EditList> nl);  // the new log, and the chunks it changed
  PlanetParams params_;
  std::shared_ptr<const PlanetGen> gen_;
  std::shared_ptr<const EditList> edits_;
  std::shared_ptr<Shared> shared_;
  std::unordered_map<u64, std::unique_ptr<Chunk>> chunks_;
  std::vector<u64> drawSet_;
  TerrainStats stats_;
  u32 version_ = 1;
  u64 frame_ = 0;
  int rootLevel_ = 0;
  double c0_ = 8;   // LOD0 chunk size, metres
  std::map<u64, ShaperPtr> shaperMap_;
  std::vector<dvec3> lookPrev_, lookVel_;   // viewers' last positions and smoothed velocities (look-ahead)
  double lookTime_ = 0;
  // LOD cross-fades (draw collection): last frame's draw set, and the nodes it dropped that still fade out
  std::vector<u64> shown_, fadingOut_;
  double fadeNow_ = 0;
  void updateFades();
  std::vector<u64> bodyKeys_, evict_;   // chunks with a collider; chunks to free (a few hundred a frame)
  u64 key(int level, ivec3 c) const;   // octree node key (planes: +-33,000 km at LOD0 with 0.25 m voxels)
  Chunk* touch(int level, ivec3 c);
  void request(Chunk& ch, double dist);
  // LOD selection walks the octree through child pointers (no hash lookups per node), and only when a viewer moved
  // or the tree changed (results, edits, evictions) since the last walk (selectNeeded)
  void select(Chunk* self, dvec3 cam, std::vector<std::pair<double, Chunk*>>& want, int depth);
  Chunk* kidOf(Chunk& p, int i);     // child i (made when missing)
  Chunk* findKid(Chunk& p, int i);   // child i if it exists (linked on the way)
  u8 kidShell(Chunk& p);             // which children lie in the shell (cached)
  void unlink(Chunk& ch);            // before a chunk is erased or reused
  void classify(Chunk& ch);          // maySurface, when unknown
  bool selectNeeded(const std::vector<dvec3>& viewers);
  std::vector<dvec3> selViewers_;
  u32 selVersion_ = 0;
  u64 selFrame_ = 0;
  bool selDirty_ = true;
  int newBudget_ = 0;                // nodes a walk may still create this frame (the rest come next frames)
  size_t evictBucket_ = 0;           // the eviction scan's place in chunks_ (a few thousand buckets a frame)
  bool shellHit(int level, ivec3 c) const;
  bool wanted(const Chunk& ch, double dist) const;
  bool ready(int level, ivec3 c) const;
  void drawSubtree(Chunk* ch);
  void applyResults();
  void updateColliders(const std::vector<dvec3>& viewers, bool physics);
  void freeChunk(Chunk& ch);
};

void registerTerrainPersistCommands();   // terrain_bake.cpp

}  // namespace kosmos
