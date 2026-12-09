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
};
class Materials {
 public:
  static constexpr int MAX = 64;
  void load();                      // data/materials.json (hot-reloaded)
  int find(const std::string& name) const;   // 0 if unknown (0 is "air")
  const Material& operator[](int i) const { return list_[i < (int)list_.size() ? i : 0]; }
  int count() const { return (int)list_.size(); }
  u64 version() const { return version_; }
 private:
  std::vector<Material> list_;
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
void meshSurfaceNets(const VoxelSamples& s, float voxel, bool skirts, MeshData& out, vec3 skirtDown = vec3(0));

// Cube meshing of the same samples: the voxel at sample (x,y,z) is a cube centred there, solid where d < 0. Faces
// between solid and air only, with per-corner ambient occlusion (the classic block look). Cells 0..CHUNK-1.
void meshBlocks(const VoxelSamples& s, float voxel, MeshData& out);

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

// ---- building grids -------------------------------------------------------------------------------------------------
// A sparse grid of material ids (0 = empty), meshed as cubes (greedy) or smooth (surface nets over the occupancy).
enum class GridStyle : u8 { Cubes, Smooth };
class VoxelGrid {
 public:
  static constexpr int GC = 16;   // grid chunk side (voxels)
  float voxel = 0.25f;            // voxel size in metres (0.025 .. 1)
  GridStyle style = GridStyle::Cubes;

  u8 get(ivec3 p) const;
  void set(ivec3 p, u8 m);
  void fillBox(ivec3 a, ivec3 b, u8 m);                      // inclusive
  void fillSphere(vec3 centerVox, float radiusVox, u8 m);   // in voxel units
  int count() const { return count_; }
  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }
  void markDirty() { dirty_ = true; }
  void bounds(ivec3& mn, ivec3& mx) const;
  void mesh(MeshData& out) const;   // whole grid in one mesh (grids are small; chunked meshing comes with big grids)
  // Greedy box decomposition (for physics: a compound of boxes, so grids can be dynamic bodies)
  struct Box { ivec3 a, b; u8 m; };
  std::vector<Box> boxes() const;
  // raycast in grid-local metres: hit voxel and the empty voxel before it (for placing)
  bool raycast(vec3 origin, vec3 dir, float maxDist, ivec3& hit, ivec3& before) const;
  json toJson() const;              // run-length encoded
  void fromJson(const json& j);
  std::shared_ptr<std::vector<std::pair<ivec3, u8>>> journal;   // when set, set() logs each change here (network sync)
 private:
  struct Chunk { u8 v[GC * GC * GC] = {}; int n = 0; };
  std::unordered_map<u64, std::unique_ptr<Chunk>> chunks_;
  int count_ = 0;
  bool dirty_ = true;
  static u64 key(ivec3 c);
};

// smooth-min helpers used by brushes and generators
inline float smin(float a, float b, float k) {
  float h = std::max(k - std::abs(a - b), 0.0f) / k;
  return std::min(a, b) - h * h * k * 0.25f;
}
inline float smax(float a, float b, float k) { return -smin(-a, -b, k); }

}  // namespace kosmos
