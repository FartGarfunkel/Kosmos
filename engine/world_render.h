// world_render.h: the GPU side of the world-building subsystems (scatter/foliage, splines, roads): procedural meshes,
// static instance buffers, and per-view batches the renderer draws after the opaque models and into every shadow map
// (render_world.cpp, shaders/worldmesh.glsl). Main thread only.
//
// A batch is a mesh (procedural, or a glTF model) times an instance buffer, placed in a double-precision frame
// (`origin`, `rot`: e.g. a scatter tile or a road piece on a terrain). Instances are floats relative to that frame, so
// a forest 3,000 km from the world origin is as steady as one at the origin. Distance fading thins instances out by
// their random value (no popping), wind sways vertices by their `wind` weight.
#pragma once
#include "render.h"

namespace kosmos {

struct Model;

// one vertex format for procedural foliage, rocks and extruded spline meshes (32 bytes)
struct WVertex {
  vec3 pos{0};
  u32 normal = 0;       // packNormal()
  vec2 uv{0};           // roads/rivers: u across (0..1), v along (metres)
  u8 color[4] = {255, 255, 255, 255};   // linear-ish vertex colour; roads: a = lane count for markings
  u8 mat = 0;           // WMat: how the fragment shader paints it
  u8 wind = 0;          // 0..255: how much the wind moves this vertex (blade tip 255, trunk base 0)
  u8 pad[2] = {0, 0};
};
static_assert(sizeof(WVertex) == 32);
enum WMat : u8 {
  WMAT_COLOR = 0,   // vertex colour x instance tint
  WMAT_FOLIAGE,     // + light through leaves/blades, softened normals
  WMAT_BARK,
  WMAT_ROCK,
  WMAT_ASPHALT,     // lane markings from uv (color.a = lanes)
  WMAT_DIRT,        // wheel ruts
  WMAT_GRAVEL,
  WMAT_WATER,       // flowing along v
  WMAT_METAL,
  WMAT_WOOD,
  WMAT_CONCRETE,
  WMAT_GLOW,        // vertex colour x tint, also glowing (alien bulbs, crystals: life_flora.cpp)
};
struct WMesh {
  std::vector<WVertex> v;
  std::vector<u32> i;
  vec3 bmin{1e30f}, bmax{-1e30f};
  void add(vec3 p, vec3 n, vec2 uv, vec4 color, u8 mat, float wind = 0);   // a vertex (bounds grow)
  void tri(u32 a, u32 b, u32 c) { i.insert(i.end(), {a, b, c}); }
  void quad(u32 a, u32 b, u32 c, u32 d) { i.insert(i.end(), {a, b, c, a, c, d}); }
  u32 base() const { return (u32)v.size(); }
  void append(const WMesh& o, const mat4& m);                              // merge another mesh, transformed
  bool empty() const { return i.empty(); }
};
struct WInstance {     // std430 in the shader (48 bytes)
  vec4 posScale{0, 0, 0, 1};   // position in the batch frame, uniform scale
  vec4 rot{0, 0, 0, 1};        // quaternion x, y, z, w (batch frame)
  vec4 tint{1, 1, 1, 0.5f};    // rgb multiplies the colour; a = random 0..1 (fading order, wind phase)
};
static_assert(sizeof(WInstance) == 48);

u32 wrCreateMesh(const WMesh& m);    // 0 for an empty mesh
void wrDestroyMesh(u32 h);
u32 wrCreateInstances(const WInstance* inst, size_t n);
void wrDestroyInstances(u32 h);
size_t wrGpuBytes();

struct WBatch {
  u32 mesh = 0;                    // a procedural mesh, or
  const Model* model = nullptr;    // a glTF model (base colour + texture, alpha mask, two-sided; not skinned)
  u32 instances = 0, count = 1;    // instance buffer (0: one instance at the frame's origin)
  dvec3 origin{0};                 // world position of the frame the instances are in
  dquat rot{1, 0, 0, 0};           // world rotation of that frame
  vec3 center{0};                  // bounds in that frame (frustum and shadow culling)
  float radius = 1e9f;
  float fadeStart = 1e9f, fadeEnd = 1e9f;   // metres from the camera: instances thin out between, gone after
  float wind = 0;                  // sway strength (0 = still)
  float swayHeight = 0;            // glTF models: the height (model metres) that sways fully (0 = 6 m: trees)
  vec3 windDir{1, 0, 0};           // world direction the wind pushes (in the ground's plane)
  vec4 windMean{0, 0, 0, -1};      // the environment's mean wind here (env::windMeanAt: xyz m/s world, w gustiness): the
                                   // shader takes the wind field (env_wind.glsl) from it; w < 0: windDir and WindSettings
  vec3 up{0, 1, 0};                // world up at the batch
  vec3 phaseOrigin{0};             // the frame's position modulo a few km (steady wind phase as the camera moves)
  float depthPull = 0;             // drawn this fraction of its distance nearer the eye (roads over the ground)
  bool shadows = true;
  // shadow cost: skip shadow maps (far cascades) whose texels are too coarse for this batch's instances: it casts only
  // where instanceRadius covers at least minShadowTexels texels (0 = into every map it touches)
  float instanceRadius = 0, minShadowTexels = 0;
  bool twoSided = false;
  u64 entity = 0;                  // highlighted when selected in the editor
  // water (spline rivers): not drawn with the opaque world; the water pass draws it with the water material
  // (render_water.cpp through wrForEachWater): flow speed along +v (m/s), width (m), uv tiling (m per v), colour
  bool water = false;
  float waterFlow = 0, waterWidth = 1, waterTiling = 1;
  vec4 waterColor{0.06f, 0.22f, 0.22f, 1.0f};   // rgb, a = clarity
};
// A source of batches, asked once per view (each render: editor viewport, every split-screen player). Sources pick by
// distance themselves; the renderer culls by frustum and shadow boxes. Engine sources are registered once at init.
using WSource = std::function<void(const Camera& cam, std::vector<WBatch>& out)>;
void wrAddSource(WSource fn);

struct WorldRenderStats {
  int batches = 0, drawn = 0, culled = 0, shadowDraws = 0;
  size_t instances = 0, triangles = 0;
  double cpuMs = 0;
};
const WorldRenderStats& wrStats();   // of the last view rendered
// the water batches of this view (rivers), for the water pass: the vertex array with the batch's mesh bound and its
// index count (WVertex layout: location 0 pos, 1 normal, 2 uv)
void wrForEachWater(const std::function<void(const WBatch& b, u32 vao, u32 indexCount)>& fn);

// foliage wind settings (scatter.cpp: the Scatter panel / `scatter.wind`). With the environment's wind field (worlds
// with air, environment.h) foliage follows the field; angle and strength are then the prevailing wind of worlds without
// a Climate component (strength 1 = 4 m/s), and speed the sway frequency.
struct WindSettings {
  float angle = 0.6f;      // radians, the direction the wind blows toward in the ground plane (x toward z)
  float strength = 1.0f;   // 0 calm .. 3 storm
  float speed = 1.4f;      // sway frequency
  float gust = 0.5f;       // gust amplitude
};
WindSettings& windSettings();

}  // namespace kosmos
