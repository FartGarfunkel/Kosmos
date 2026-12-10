// render_terrain.h: the terrain's GPU side (render_terrain.cpp, render_terrain_tex.cpp, render_shadow_cache.cpp).
//  - Chunk meshes live in a few big GPU buffers (an arena of 64 MB pages, suballocated with best-fit free lists): 16-byte
//    vertices packed relative to the chunk (positions as 16-bit fixed point in voxel units), 16-bit indices, and a
//    palette of up to 8 materials per chunk. No buffer is created or deleted per chunk.
//  - Per view, visible chunks are collected once (frustum + planet horizon culling, nearest first) and drawn with
//    glMultiDrawElementsIndirect: surfaces and skirts as separate draws per arena page; every shadow cascade reuses the
//    same list with its own box test. Per-draw data (camera-relative origin, fades, palette) sits in an SSBO.
//  - LOD cross-fades: PlanetTerrain hands out per-chunk fade-in/fade-out values; the shaders dither (lod_fade.glsl).
//  - Materials: textured triplanar (procedural texture arrays made on the GPU, or PNGs from data/textures/terrain)
//    with anti-tiling and macro variation, or the old procedural colours (TerrainGfx::material = 0).
// Settings (TerrainGfx) are global: the options screen and the terrain.gfx command change them live.
#pragma once
#include "voxel.h"

namespace kosmos {

struct TerrainGfx {
  bool multiDraw = true;        // arena + multi-draw indirect (false: one draw per chunk, for comparisons)
  bool horizonCull = true;      // skip planet chunks below the horizon (behind the planet's solid core)
  bool sortNearFirst = true;    // nearest chunks first (cheap early-z rejection of what is behind them)
  float lodFade = 0.5f;         // seconds of dithered cross-fade when octree nodes split or merge (0: pop)
  int material = 1;             // 0 procedural colours (the old look), 1 textured triplanar
  float texScale = 1.0f;        // texture world size multiplier
  float macroVariation = 1.0f;  // 0..1 large-scale colour variation (Terrain3D-style)
  float detile = 1.0f;          // 0..1 per-cell rotation of the texture (anti-tiling)
  int texRes = 512;             // generated texture size per material layer
  bool shadowCache = true;      // cascades keep terrain depth between frames (re-rendered when it moves/changes)
  int shadowFilter = 1;         // 0 3x3 PCF, 1 Vogel disk + interleaved gradient noise
  float uploadBudgetMs = 3.0f;  // main-thread time per frame for new chunk meshes (GPU upload + bookkeeping)
};
TerrainGfx& terrainGfx();

// A chunk mesh packed for the GPU (packTerrainMesh runs on worker threads).
struct TerrainVertexP {
  u16 x, y, z, w;     // position: (p / voxel + 4) * 1024 (covers -4 .. 60 voxels); w unused
  u32 normal;         // GL_INT_2_10_10_10_REV
  u8 mat, ao, flags, slot;   // material id, AO, flags (1 skirt, 2 sharp, 4 crease), palette slot 0..7
};
static_assert(sizeof(TerrainVertexP) == 16);
constexpr float TERRAIN_QPOS = 1024.0f, TERRAIN_QOFS = 4.0f;
constexpr int TERRAIN_PALETTE = 8;

struct PackedTerrainMesh {
  struct Piece { u32 firstIndex, count, baseVertex; };   // each piece's indices are < 65,536 from its base vertex
  std::vector<TerrainVertexP> verts;
  std::vector<u16> indices;
  std::vector<Piece> solid, skirt;
  u8 palette[TERRAIN_PALETTE] = {};
  int palCount = 0;
  vec3 bmin{0}, bmax{0};
  size_t tris = 0;
  bool empty() const { return indices.empty(); }
};
void packTerrainMesh(const MeshData& m, float voxel, PackedTerrainMesh& out);   // any thread

// LOD fades for any other path (scatter tiles, model LODs, impostors), the same rule as terrain (shaders/lod_fade.glsl):
// once per frame call begin(), then presence(id, wanted) for every version you might draw; draw the ones with a
// presence above 0. A version swapping for another: the coming one discards with lodFadeDiscard(c, p, 0), the going
// one with lodFadeDiscard(c, 1, p_coming) (its coarser stand-in stays at 1 until the finer one is in).
class LodFade {
 public:
  explicit LodFade(float seconds = 0.5f) : seconds_(seconds) {}
  void begin(double now);                       // once per frame
  float presence(u64 id, bool wanted);          // 0..1, rising while wanted, falling after
  void setSeconds(float s) { seconds_ = s; }
  size_t tracked() const { return p_.size(); }
 private:
  std::unordered_map<u64, std::pair<float, u64>> p_;   // presence, last frame asked
  float seconds_, step_ = 1;
  u64 frame_ = 0;
  double last_ = 0;
};

// The arena (main thread). Handles are never 0; a freed handle's slot is reused.
u32 terrainGpuUpload(const PackedTerrainMesh& p);
void terrainGpuFree(u32 h);
size_t terrainGpuBytes();          // bytes in use
double terrainUploadMs();          // main-thread time terrains spent applying chunk results this frame
void terrainUploadSpend(double ms);   // (PlanetTerrain::applyResults adds its time; the budget is shared by all)
void terrainUploadFrameReset();    // once per frame (Renderer::endFrame)
bool terrainGpuEnabled();          // false on a dedicated server (no GL): chunks are not packed or uploaded

}  // namespace kosmos
