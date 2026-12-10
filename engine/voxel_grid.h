// voxel_grid.h: building grids at runtime, for big grids of micro-voxels (a 20 x 20 x 5 m structure of 2.5 cm voxels).
//  - voxel_runtime.cpp: the Grid component. Edits mark 32^3 mesh chunks dirty; only those are re-meshed (worker jobs),
//    culled one by one when drawn, and get new physics parts (boxes, or the drawn triangles for static smooth grids);
//    the grid's one Jolt body is a compound of the parts, rebuilt on a job.
//  - voxel_render.cpp: drawing (chunk meshes with the voxel shader; or GPU ray marching of 8^3 bricks for dense grids
//    of small voxels, which writes depth so lighting, shadows, fog and post effects match meshed geometry).
//  - voxel_destruct.cpp: after edits, voxels no longer connected to an anchor (the grid's base, the terrain) split off
//    into new dynamic Grid entities that fall; tiny pieces become short-lived debris. Deterministic from the edit.
//  - voxel_io.cpp: MagicaVoxel .vox import/export, glTF -> voxels.
//  - voxel_tools.cpp: world-space ray casts and carving, the Voxels panel, voxel.* commands, test structures.
#pragma once
#include "scene.h"

namespace kosmos {

struct GridRuntime {
  struct MChunk {
    bool mesh = false;         // has triangles in the grid's GPU mesh buffer (voxel_render.cpp)
    u32 tris = 0;
    ShapePtr shape;            // physics part (grid-local)
    u32 want = 1, built = 0;   // versions: re-mesh while built < want
    bool queued = false;
  };
  struct Result {
    u64 key = 0;
    u32 version = 0;
    MeshData mesh;
    bool meshed = false;
    ShapePtr shape;
    double ms = 0;
  };
  struct Shared {
    std::mutex mu;
    std::vector<Result> results;
    ShapePtr compound;         // the latest compound built on a job
    vec3 com{0};
    double compoundMs = 0;     // how long building it took
    u32 compoundVersion = 0;
    std::atomic<int> inFlight{0};
    std::atomic<bool> alive{true};
  };
  std::unordered_map<u64, MChunk> chunks;    // mesh chunks
  std::shared_ptr<Shared> shared = std::make_shared<Shared>();
  // what the chunks were built for (a change rebuilds them)
  float builtVoxel = -1;
  int builtStyle = -1, builtShape = -1;
  bool builtRay = false;
  bool rayMarch = false;
  int shapeKind = 0;                         // 0 none, 1 boxes, 2 triangles
  u32 partsVersion = 0, compoundWanted = 0, compoundApplied = 0;
  bool compoundQueued = false;
  u32 gpu = 0;                               // voxel_render.cpp handle
  u64 savedHash = 0, savedRev = 0;           // skip re-loading an unchanged grid (undo, play/stop)
  double age = 0;                            // seconds in play (lifetime)
  vec3 spawnVelocity{0}, spawnAngular{0};    // a piece cut off a moving grid keeps its motion
  dvec3 blastCenter{0};                      // the last explosion that carved this grid (world), for its pieces
  float blast = 0;
  u32 waitFor = 0;                           // a new piece: no body until this grid's new shape is in (no overlap)
  bool splitApplied = false;                 // this piece's voxels are already gone from its source grid
  double sinceSpawn = 0;
  // stats
  int pending = 0, tris = 0, lastBatch = 0;
  double lastBatchMs = 0, lastBatchStart = 0, lastMeshMs = 0, lastSplitMs = 0;
  size_t gpuBytes = 0;
  ~GridRuntime();
};

// ---- queries and edits in world space (voxel_tools.cpp) -------------------------------------------------------------
struct VoxelHit {
  u32 entity = 0;
  ivec3 voxel{0}, before{0};   // the hit voxel and the empty one in front of it (grid coordinates)
  dvec3 pos{0};                // world
  vec3 normal{0, 1, 0};        // world
  double dist = 0;
  u8 material = 0;
};
// DDA through every grid's chunks (empty chunks are skipped): bullets, picking, placing. `ignore` = an entity to skip.
bool voxelRaycast(const Scene& s, dvec3 origin, dvec3 dir, double maxDist, VoxelHit& hit, u32 ignore = 0);
// a sphere of voxels set to `material` (0 = carve) in every grid it touches; destruction follows in play. Returns the
// number of grids changed.
int voxelSphere(Scene& s, dvec3 worldCenter, float radius, u8 material = 0);
// an explosion: carves the sphere, pieces it cuts loose fly away from the centre (speed `blast` m/s at the centre,
// falling off with distance) and dynamic bodies within 3 radii get an impulse. Returns the grids changed.
int voxelExplode(Scene& s, dvec3 worldCenter, float radius, float blast);

// ---- destruction (voxel_destruct.cpp) -------------------------------------------------------------------------------
struct SplitResult {
  int islands = 0, pieces = 0, debris = 0, dropped = 0;
  int moved = 0;              // voxels that left the grid
  int visited = 0;            // voxels the search touched
  int snapped = 0;            // pieces that broke off at a thin neck (Grid::support)
  double ms = 0;
  std::vector<u32> spawned;   // new entities
};
// Finds the pieces that `seeds` (solid voxels next to removed ones) no longer connect to the grid's anchor and makes
// them new dynamic grids. Deterministic: same voxels + same seeds -> same pieces, in the same order.
SplitResult voxelSplit(Scene& s, Entity& e, Grid& g, std::vector<ivec3> seeds);
// seeds from removed voxels: their solid 6-neighbours, sorted and unique
std::vector<ivec3> splitSeeds(const VoxelGrid& g, const std::vector<ivec3>& removed);

// ---- import / export (voxel_io.cpp) ---------------------------------------------------------------------------------
// .vox: every model of the file (scene-graph translations applied); colours go to the grid's palette, or to the
// nearest material when toMaterials.
bool voxImport(const std::string& path, VoxelGrid& out, bool toMaterials, std::string& err);
bool voxExport(const VoxelGrid& g, const std::string& path, std::string& err);
// glTF/GLB -> voxels at `voxelSize` (model units = metres): surface voxels from triangle/box overlap, then the inside
// filled (solid) unless the mesh is open. Colours from the materials' base colour and texture.
bool voxelizeModel(const std::string& path, float voxelSize, bool solid, VoxelGrid& out, std::string& err);

// ---- GPU side (voxel_render.cpp, main thread) -----------------------------------------------------------------------
u32 voxelGpuCreate();
void voxelGpuDestroy(u32 h);
// keep the GPU copy in step: bricks of the dirty mesh chunks (ray marching) and the palette
void voxelGpuSync(u32 h, const VoxelGrid& g, const std::vector<ivec3>& dirty, bool all, bool rayMarch);
size_t voxelGpuBytes(u32 h);
// one chunk's mesh (grid-local positions) into the grid's mesh buffer; null or empty removes it
void voxelGpuSetChunk(u32 h, u64 key, const MeshData* m);
void voxelGpuClearChunks(u32 h);
int voxelGpuChunkCount(u32 h);
bool voxelGpuAvailable();   // false without a renderer (dedicated server)

void registerVoxelTools();  // voxel.* commands, the Voxels panel, the voxel update hook (app.cpp)

}  // namespace kosmos
