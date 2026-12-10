// voxel.h: everything voxel that is not planet-specific.
//  - Materials: the material table (data/materials.json), shared by terrain, building grids and the shaders.
//  - VoxelSamples + meshSurfaceNets(): smooth meshing of a signed-distance field (one SDF + one material channel:
//    the triangles it makes are both drawn and collided with).
//  - meshBlocky(): cube meshing (greedy) for building grids.
//  - VoxelGrid: a building grid of small voxels (2.5 cm .. 1 m) that can be meshed as cubes or smooth.
//  - SdfEdit: brush operations (add, dig, flatten, paint) applied to any SDF; terrain keeps them as an edit log.
// Density convention everywhere: d < 0 solid, d > 0 air, in metres (roughly a signed distance).
#pragma once
#include "core.h"

#include <unordered_set>

namespace kosmos {

// ---- materials ------------------------------------------------------------------------------------------------------
struct Material {
  std::string name;
  vec3 color{0.5f}, color2{0.4f};   // base and variation colour (procedural texturing blends them by noise)
  float roughness = 0.9f;
  float hardness = 1.0f;            // pickaxe/multitool time multiplier
  float emissive = 0.0f;
  float noiseScale = 1.0f;          // size of the colour variation, metres
  bool ore = false;                 // ores are drawn with a hard edge (never blended into the land round them)
  bool planetTint = false;          // soil/rock/sand/snow take the planet's palette instead of their own colours
  // (worldgen) a biome ground: painted like a planet ground of this kind (1 soil with grass on top, 2 rock, 3 sand,
  // 4 snow, 5 deep rock) but in its own colours (color = the top: grass/sand/snow/rock, color2 = the earth under grass),
  // shifted by the planet's palette so alien worlds stay alien. 0 = not a ground. JSON "ground": "grass|rock|sand|snow|deeprock"
  u8 ground = 0;
};
class Materials {
 public:
  static constexpr int MAX = 64;
  void load();                      // data/materials.json (hot-reloaded)
  int find(const std::string& name) const;   // 0 if unknown (0 is "air")
  // (worldgen) a material defined at run time (biome files' "materials"): added after the file's ones, or updated in
  // place when the name is known; kept through reloads of materials.json. Returns its id (0 when the table is full).
  int define(const Material& m);
  static Material fromJson(const json& e);
  const Material& operator[](int i) const { return list_[i < (int)list_.size() ? i : 0]; }
  int count() const { return (int)list_.size(); }
  u64 version() const { return version_; }
 private:
  std::vector<Material> list_, runtime_;
  u64 version_ = 0;
};
Materials& materials();
// fixed ids used by the generator (data/materials.json must list these first, in this order)
enum : u8 { MAT_AIR = 0, MAT_SOIL = 1, MAT_ROCK = 2, MAT_SAND = 3, MAT_SNOW = 4, MAT_DEEPROCK = 5 };

// ---- meshes ---------------------------------------------------------------------------------------------------------
struct VoxelVertex {
  float x, y, z;   // metres, relative to the chunk/grid origin
  u32 normal;      // GL_INT_2_10_10_10_REV
  u8 mat, ao, flags, pad;   // flags: 1 = skirt
};
static_assert(sizeof(VoxelVertex) == 20);
u32 packNormal(vec3 n);
vec3 unpackNormal(u32 p);

struct MeshData {
  std::vector<VoxelVertex> verts;
  std::vector<u32> indices;
  u32 solidIndexCount = 0;   // indices [0, solidIndexCount) are real surface; the rest are LOD skirts (not collided)
  vec3 bmin{1e30f}, bmax{-1e30f};
  bool empty() const { return indices.empty(); }
  void clear() { verts.clear(); indices.clear(); solidIndexCount = 0; bmin = vec3(1e30f); bmax = vec3(-1e30f); }
};

// ---- SDF samples and the smooth mesher ------------------------------------------------------------------------------
constexpr int CHUNK = 32;          // cells per chunk side
constexpr int SPAD = 2;            // samples before cell 0 (the mesher builds cells -1..CHUNK-1 and needs one more for normals)
constexpr int SN = CHUNK + 4;      // samples per axis: -2 .. CHUNK+1
struct VoxelSamples {
  float d[SN * SN * SN];
  u8 m[SN * SN * SN];
  static int idx(int x, int y, int z) { return ((z + SPAD) * SN + (y + SPAD)) * SN + (x + SPAD); }
  float at(int x, int y, int z) const { return d[idx(x, y, z)]; }
};
// Meshes cells -1..CHUNK-1 of the sample grid (quads owned by edges starting in [0,CHUNK)^3, so neighbouring chunks of
// the same size meet exactly). voxel = cell size in metres. skirts: hang a short wall off the mesh's open border
// (hides cracks against chunks of another level of detail).
// skirtDown: the direction skirts hang (terrain: toward the planet's centre); zero = into the surface (-normal).
// sharp: dual contouring: each cell's vertex minimises a QEF of its edge crossings and their normals (voxel_dc.cpp),
// so carved corners, walls and roads keep crisp edges; vertices are flagged (flags bit 2) for flat shading at creases.
void meshSurfaceNets(const VoxelSamples& s, float voxel, bool skirts, MeshData& out, vec3 skirtDown = vec3(0), bool sharp = false);
void addSkirts(MeshData& out, float voxel, vec3 skirtDown);   // the skirt walls (meshSurfaceNets calls it)
// voxel_dc.cpp: the QEF vertex of one cell. c = the 8 corner values, g = their gradients (sample units); returns the
// vertex in [0,1]^3 cell space (falls back to the mass point when the solve leaves the cell). rank: how many independent
// planes pinned it (1 a flat or smooth surface, 2 an edge, 3 a corner)
vec3 qefCellVertex(const float c[8], const vec3 g[8], vec3 massPoint, int* rank = nullptr);
vec3 qefSolve(const vec3* points, const vec3* normals, int count, vec3 massPoint, int* rank = nullptr);   // cell space

// Cube meshing of the same samples: the voxel at sample (x,y,z) is a cube centred there, solid where d < 0. Faces
// between solid and air only, with per-corner ambient occlusion (the classic block look). Cells 0..CHUNK-1.
void meshBlocks(const VoxelSamples& s, float voxel, MeshData& out);

// Terrain/grid style -> mesher (Smooth: surface nets, Blocks: cubes, Sharp: dual contouring)
enum class MeshStyle : u8 { Smooth, Blocks, Sharp };
void meshSamples(const VoxelSamples& s, float voxel, MeshStyle style, bool skirts, MeshData& out, vec3 skirtDown = vec3(0));

// ---- edits (brushes) ------------------------------------------------------------------------------------------------
enum class EditKind : u8 { Add, Dig, Flatten, Paint, Smooth };
enum class BrushShape : u8 { Sphere, Cube, Cylinder };
struct SdfEdit {
  EditKind kind = EditKind::Dig;
  BrushShape shape = BrushShape::Sphere;
  u8 material = MAT_SOIL;
  float radius = 1.5f;
  float strength = 1.0f;     // flatten: how far toward the plane (0..1)
  dvec3 center{0};           // in the volume's local frame
  vec3 normal{0, 1, 0};      // flatten: plane normal (usually "up"); cube/cylinder: orientation axis
  u32 author = 0;            // player id (networking, undo per player)
  // apply to one sample: p = sample position relative to `center`
  void apply(vec3 p, float& d, u8& m, float voxel) const;
  float reach() const { return radius * 1.5f + 1.0f; }   // bounds half-size
  json toJson() const;
  static SdfEdit fromJson(const json& j);
};

// ---- building grids (voxel_grid.cpp) --------------------------------------------------------------------------------
// A sparse grid of material ids (0 = empty), meshed as cubes (greedy), smooth (surface nets over the occupancy) or
// sharp (dual contouring). Storage: 16^3 chunks; a chunk that is all one material keeps no array (solid interiors of
// big 2.5 cm structures cost a few bytes). Edits mark 32^3 "mesh chunks" dirty (with the 2-voxel border the meshers
// read), so a big grid re-meshes, re-culls and rebuilds physics only where it changed (voxel_runtime.cpp).
enum class GridStyle : u8 { Cubes, Smooth, Sharp };
// a shaped edit as it travels over the network (the receiver runs the same fill: a few bytes instead of every cell)
struct VoxelOp {
  u8 kind = 0;                 // 0 box (a..b inclusive), 1 sphere (c, r in voxel units)
  ivec3 a{0}, b{0};
  vec3 c{0};
  float r = 0;
  u8 m = 0;
  u32 cellsBefore = 0;         // the cell journal's length when it ran (keeps ops and single cells in order)
};
class VoxelGrid {
 public:
  static constexpr int GC = 16;      // storage chunk side (voxels)
  static constexpr int MC = CHUNK;   // mesh chunk side (32 voxels): the unit of re-meshing, culling and physics
  float voxel = 0.25f;               // voxel size in metres (0.025 .. 2)
  GridStyle style = GridStyle::Cubes;
  std::vector<u32> palette;          // optional: voxel values index these colours (RGBA8, .vox) instead of materials

  u8 get(ivec3 p) const;
  void set(ivec3 p, u8 m);
  void fillBox(ivec3 a, ivec3 b, u8 m);                      // inclusive
  void fillSphere(vec3 centerVox, float radiusVox, u8 m);   // in voxel units
  int count() const { return count_; }
  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }
  void markDirty() { dirty_ = true; allDirty_ = true; rev_++; }   // everything re-meshes
  void bounds(ivec3& mn, ivec3& mx) const;        // storage-chunk aligned
  void tightBounds(ivec3& mn, ivec3& mx) const;   // the exact voxel bounds
  void mesh(MeshData& out) const;   // whole grid in one mesh (small grids, navigation); big grids mesh per chunk
  // Greedy box decomposition (for physics: a compound of boxes, so grids can be dynamic bodies)
  struct Box { ivec3 a, b; u8 m; };
  std::vector<Box> boxes() const;
  void boxesIn(ivec3 lo, ivec3 size, std::vector<Box>& out) const;   // boxes of one region (a mesh chunk)
  // raycast in grid-local metres: hit voxel and the empty voxel before it (for placing). Skips empty chunks.
  bool raycast(vec3 origin, vec3 dir, float maxDist, ivec3& hit, ivec3& before, float* dist = nullptr) const;
  json toJson() const;              // run-length encoded (old scenes); Grid saves use toBinary
  void fromJson(const json& j);
  std::vector<u8> toBinary() const;                // compact: chunks + palette + deflate (format in voxel_grid.cpp)
  bool fromBinary(const u8* data, size_t size);
  std::shared_ptr<std::vector<std::pair<ivec3, u8>>> journal;   // when set, set() logs each change here (network sync)
  std::shared_ptr<std::vector<VoxelOp>> opJournal;   // when set, fillBox/fillSphere log themselves here instead of their cells
  void apply(const VoxelOp& op);                     // run a shaped edit (as fillBox / fillSphere)

  // ---- big grids ----
  static u64 key(ivec3 c);          // chunk coordinates (21 bits each, signed) <-> a map key
  static ivec3 unkey(u64 k);
  void clear();
  size_t memoryBytes() const;
  int chunkCount() const { return (int)chunks_.size(); }
  u64 revision() const { return rev_; }            // bumps on every change
  // Mesh chunks (MC^3 voxels) changed since the last call. Returns true when everything must be redone (load, style).
  bool takeDirty(std::vector<ivec3>& meshChunks);
  std::vector<ivec3> meshChunks() const;           // every mesh chunk holding voxels, sorted
  std::vector<ivec3> chunkCoords() const;          // every storage chunk, sorted (deterministic order)
  // a storage chunk's 4096 voxels (x fastest): its own array, or decoded into `scratch`; null when it is uniform (all
  // `uniform`) or missing (uniform 0)
  const u8* chunkData(ivec3 c, u8& uniform, u8* scratch) const;
  void extract(ivec3 origin, ivec3 size, u8* out) const;   // dense copy, x fastest
  void compact();                                  // every chunk: uniform, or packed when it holds <= 16 materials
  void packIdle(double now, double after = 2.0);   // re-pack chunks not edited for `after` seconds (call each frame)
  void touchMeshChunk(ivec3 mc) { dirtyMesh_.insert(key(mc)), lastDirtyKey_ = ~0ull, rev_++, dirty_ = true; }   // re-mesh it
  // voxels cleared since the last call (destruction seeds), when trackRemovals is on
  bool trackRemovals = false;
  std::vector<ivec3> takeRemoved() { return std::move(removed_); }
  bool removedOverflow() const { return removedOverflow_; }
 private:
  // A chunk is uniform (no arrays: every voxel `uni`), packed (pk: 1, 2 or 4-bit indices into pal, for chunks of at
  // most 16 materials: a wall chunk of brick and air takes 512 bytes) or dense (v: one byte per voxel, while edited).
  struct Chunk {
    std::unique_ptr<u8[]> v, pk;
    u8 uni = 0, bits = 0, npal = 0;
    u8 pal[16] = {};
    int n = 0;                 // solid voxels
    u8 at(int i) const {
      if (v) return v[i];
      if (!pk) return uni;
      int b = i * bits;
      return pal[(pk[b >> 3] >> (b & 7)) & ((1 << bits) - 1)];
    }
    bool uniform() const { return !v && !pk; }
    void dense();              // unpack (or expand a uniform chunk) for writing
    bool pack();               // dense -> packed or uniform when it can; false if it stays dense
  };
  std::unordered_map<u64, Chunk> chunks_;
  int count_ = 0;
  bool dirty_ = true, allDirty_ = true, removedOverflow_ = false;
  u64 rev_ = 1, lastDirtyKey_ = ~0ull;
  std::unordered_set<u64> dirtyMesh_;
  std::vector<ivec3> removed_;
  std::unordered_map<u64, double> packAt_;   // dense chunks and when they were last written
  mutable ivec3 bmin_{0}, bmax_{0};   // cached chunk bounds (bounds() is hot: ray casts)
  mutable bool boundsValid_ = false;
  void chunkAdded(ivec3 c) {
    if (boundsValid_) bmin_ = glm::min(bmin_, c * GC), bmax_ = glm::max(bmax_, c * GC + GC - 1);
  }
  void markMeshDirty(ivec3 p);                 // one voxel changed
  void markMeshDirtyBox(ivec3 lo, ivec3 hi);   // a box of voxels changed (inclusive)
  friend class VoxelAccess;
};
// Fast sequential voxel reads (caches the last chunk). Not thread-safe across grids being edited.
class VoxelAccess {
 public:
  explicit VoxelAccess(const VoxelGrid& g) : g_(g) {}
  u8 get(ivec3 p) {
    u64 k = VoxelGrid::key(p >> 4);
    if (k != key_) {
      key_ = k;
      auto it = g_.chunks_.find(k);
      ch_ = it == g_.chunks_.end() ? nullptr : &it->second;
    }
    if (!ch_) return 0;
    ivec3 l = p & 15;
    return ch_->at((l.z * 16 + l.y) * 16 + l.x);
  }
  bool lastChunkEmpty() const { return ch_ == nullptr; }   // after get(): its 16^3 chunk holds nothing
 private:
  const VoxelGrid& g_;
  u64 key_ = ~0ull;
  const VoxelGrid::Chunk* ch_ = nullptr;
};
// grid occupancy -> an SDF the smooth meshers read, from a padded block ((MC+4)^3 materials). Smooth: solid -0.5,
// empty +0.5 voxel (the classic look). Sharp: a centre-weighted 3x3x3 blur of the occupancy, so flat faces stay on
// voxel boundaries, one-voxel walls survive, and the gradients (dual contouring's normals) are smooth.
void gridSamples(const u8* block, float voxel, bool sharp, VoxelSamples& s);
// Sharp grid style: dual contouring of occupancy with face normals where the surface is flat and blurred-gradient
// normals elsewhere (voxel_dc.cpp). Same block, cells and quad ownership as meshSurfaceNets; positions cell-relative to
// voxel centres (the caller adds (origin + 0.5) * voxel).
void meshGridSharp(const u8* block, float voxel, MeshData& out);
// solid cells of a dense block (x fastest) -> merged boxes (in voxel units, + offset)
void voxelGreedyBoxes(const u8* d, ivec3 size, ivec3 offset, std::vector<VoxelGrid::Box>& out);
// Greedy cube mesh of one mesh chunk from a dense padded block (VoxelSamples layout: (MC+4)^3 materials, 2 voxels of
// border), positions offset by `origin` metres. Faces toward the border voxels are culled like interior faces.
void meshGridCubes(const u8* block, float voxel, vec3 origin, MeshData& out);

// smooth-min helpers used by brushes and generators
inline float smin(float a, float b, float k) {
  float h = std::max(k - std::abs(a - b), 0.0f) / k;
  return std::min(a, b) - h * h * k * 0.25f;
}
inline float smax(float a, float b, float k) { return -smin(-a, -b, k); }

}  // namespace kosmos
