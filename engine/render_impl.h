// render_impl.h: the renderer's private state, shared by render.cpp (frame, terrain, lines), render_pbr.cpp (models,
// lights, shadows) and render_post.cpp (bloom, eye adaptation, tonemap, FXAA). Not for use outside those files.
#pragma once
#include <glad/gl.h>

#include "planet.h"
#include "render.h"

namespace kosmos {

struct Shader {
  std::string name;
  std::string defs;                  // extra #defines: one file can give several programs (e.g. "SHADOW")
  GLuint prog = 0;
  std::unordered_map<std::string, GLint> locs;
  std::vector<std::string> files;
  std::vector<i64> mtimes;
  std::string surface;               // (polishC) a material's surface function file: pbr.glsl's #include "@surface" (materials.h)
  Shader(const char* n, const char* d = "") : name(n), defs(d) {}
  GLint loc(const char* n) {
    auto it = locs.find(n);
    if (it != locs.end()) return it->second;
    GLint l = glGetUniformLocation(prog, n);
    locs[n] = l;
    return l;
  }
  void set(const char* n, float v) { glProgramUniform1f(prog, loc(n), v); }
  void set(const char* n, int v) { glProgramUniform1i(prog, loc(n), v); }
  void set(const char* n, vec2 v) { glProgramUniform2fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, vec3 v) { glProgramUniform3fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, vec4 v) { glProgramUniform4fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, ivec4 v) { glProgramUniform4iv(prog, loc(n), 1, &v.x); }
  void set(const char* n, const mat3& m) { glProgramUniformMatrix3fv(prog, loc(n), 1, GL_FALSE, &m[0][0]); }
  void set(const char* n, const mat4& m) { glProgramUniformMatrix4fv(prog, loc(n), 1, GL_FALSE, &m[0][0]); }
};

struct GpuMesh {
  GLuint vbo = 0, ibo = 0;
  u32 count = 0, solid = 0;
  vec3 bmin{0}, bmax{0};
  size_t bytes = 0;
  bool live = false;
};
struct DLine {
  dvec3 a, b;
  vec4 c;
};
struct LineVert {
  vec3 p;
  vec4 c;
};

struct Frustum {
  vec4 pl[6];
  void from(const mat4& m) {
    for (int i = 0; i < 4; i++) {
      pl[0][i] = m[i][3] + m[i][0];
      pl[1][i] = m[i][3] - m[i][0];
      pl[2][i] = m[i][3] + m[i][1];
      pl[3][i] = m[i][3] - m[i][1];
      pl[4][i] = m[i][3] - m[i][2];   // reversed-Z near plane (z <= w)
      pl[5][i] = m[i][2];             // far: z >= 0 (infinite, never culls much)
    }
    for (auto& p : pl) p /= glm::length(vec3(p));
  }
  bool sphere(vec3 c, float r) const {
    for (int i = 0; i < 5; i++)
      if (glm::dot(vec3(pl[i]), c) + pl[i].w < -r) return false;
    return true;
  }
};

// light clusters: a fixed view-space grid (tiles x slices); slices are exponential in view depth
constexpr int CL_X = 16, CL_Y = 9, CL_Z = 24, CL_COUNT = CL_X * CL_Y * CL_Z;
constexpr int CL_MAX_PER = 96;                 // lights per cluster (more are dropped, the heat map shows it)
constexpr int CL_INDEX_CAP = CL_COUNT * 48;    // shared index list capacity
constexpr float CL_NEAR = 0.1f, CL_FAR = 2000.0f;
constexpr int MAX_DIR_LIGHTS = 4;
constexpr int SHADOW_CASCADES = 4;
// point/spot light shadows (render_pbr.cpp): tiles of one depth atlas, a spot light one, a point light six (cube faces);
// tile sizes from the light's size on screen and brightness, within the atlas; kept while nothing in range changes
constexpr int LS_MIN_TILE = 128;
constexpr int LS_MAX_LIGHTS = 32;
constexpr int LS_MAX_TILES = 192;               // (lighting.glsl ShadowTiles, uniform block 9)
struct LightShadowTile {
  mat4 VP;                         // camera-relative world -> this tile's clip space
  ivec4 rect;                      // pixels in the atlas: x, y, size, size
  vec3 axis{0}, u{0}, v{0};        // a cube face's direction and sides (caster culling); axis 0: a spot
};
struct LightShadowLight {
  int light = 0;                   // index into the view's light list
  u64 key = 0;                     // entity (cache key)
  bool point = false, draw = true, dynamic = false;
  int firstTile = 0, tiles = 1, size = 0;
  vec4 sphere{0};                  // camera-relative position, range
  u64 paramHash = 0;               // where it is, what it covers, its tiles
};

// std140 per-view data every lit shader reads (shaders/lighting.glsl: FrameData)
struct FrameUbo {
  mat4 shadowVP[SHADOW_CASCADES];  // camera-relative world -> cascade clip
  vec4 cascadeSplits;              // view depth where each cascade ends
  vec4 cascadeTexel;               // world size of a shadow texel per cascade
  vec4 camFwd;                     // xyz camera forward, w near
  vec4 sunDir;                     // xyz toward the sun, w 1 = shadows on
  vec4 sunColor;                   // rgb radiance of the sun (0 when there is none)
  vec4 clusterParams;              // x cluster near, y log(far/near), z bias scale, w shadow distance
  ivec4 clusterDims;               // x, y, z, w = directional light count
  ivec4 misc;                      // x debug view, y shadow res, z light count, w 0
  vec4 screen;                     // w, h, 1/w, 1/h
  vec4 shadowParams;               // x PCF radius (texels), y 1/res, z fade start, w 0
  // motion vectors (render_taa.cpp): previous camera-relative world -> previous clip, and this frame's un-jittered one
  mat4 prevViewProj;
  mat4 viewProjNoJitter;
  mat4 frameReproj;                // camera-relative now -> previous camera-relative, for things still on the ground's frame
  vec4 jitter;                     // xy this frame's sub-pixel jitter (ndc), z 1 = motion vectors wanted, w seconds since
};

// per-view frame state passed between the stages
struct FrameCtx {
  const Camera* cam = nullptr;
  const FrameScene* sc = nullptr;
  const RenderSettings* rs = nullptr;
  ViewTarget* vt = nullptr;
  float aspect = 1;
  mat4 P{1}, V{1}, VP{1};
  Frustum fr;
  bool hasSun = false;
  StarDraw sunStar;                // the lit sun: stars[0], else a shadow-casting directional Light far away
  dvec3 sunPos{0};                 // world (a star), or far along sunDir
  vec3 sunDir{0, 1, 0};            // toward the sun, from the camera
  vec3 sunRadiance{0};             // terrain convention: colour * intensity * 0.05
  const PlanetDraw* near = nullptr;   // the planet the camera is on / nearest (up, sky colour)
  vec3 planetCenter{0, -1e7f, 0};  // camera-relative
  vec3 skyColor{0.03f};
  bool shadowsOn = false;
  mat4 shadowVP[SHADOW_CASCADES];
  vec4 splits{0}, texel{0};
  vec4 cascadeCenter[SHADOW_CASCADES];   // camera-relative centre + radius (culling)
  vec3 lightX{1, 0, 0}, lightY{0, 1, 0}, lightZ{0, 0, 1};   // light-space basis (world)
  int dirLights = 0, pointLights = 0;
  std::vector<LightShadowLight> lsLights;   // point/spot lights with shadows this view, and their atlas tiles
  std::vector<LightShadowTile> lsTiles;
  // the frame the cascades are anchored in (planet / flat land under the camera) and each cascade's ideal box in it,
  // for the cascade cache (render_shadow_cache.cpp)
  dvec3 shadowO{0};
  dquat shadowQ{1, 0, 0, 0};
  u64 shadowAnchor = 0;
  dvec3 lightL[3];                       // light basis in the anchor's frame
  dvec3 cascadeL[SHADOW_CASCADES];       // box centres in the anchor's frame
  float cascadeR[SHADOW_CASCADES] = {};  // box half sizes
  // TAA (render_taa.cpp, set by taaBeginView): P and VP above carry the jitter; these do not
  mat4 VPnoJitter{1}, prevVP{1};   // this frame's / the previous frame's camera-relative view-projection
  dvec3 prevCamPos{0};             // the previous frame's camera (previous camera-relative positions)
  vec2 jitter{0};                  // ndc
  mat4 frameReproj{1};             // camera-relative now -> previous camera-relative through the ground's frame
  float frameDt = 0;               // scene seconds since this view's previous frame (wind sway motion)
  bool motion = false;             // motion vectors are written this frame
  bool movingModels = false;       // (polishB) a drawn model moved or animated since last frame (motion blur, render_dof.cpp)
  u64 frameNo = 0;                 // Renderer frames (endFrame), for per-entity previous transforms
};

struct Renderer::Impl {
  std::vector<GpuMesh> meshes{1};
  std::vector<u32> freeSlots;
  GLuint vao = 0, lineVao = 0, lineVbo = 0, emptyVao = 0, matUbo = 0;
  size_t lineCap = 0;
  u64 matVersion = 0;
  Shader voxel{"voxel"}, lines{"lines"}, post{"post"};
  std::vector<DLine> dlines;
  double nextPoll = 0;

  // models, lights, shadows (render_pbr.cpp)
  Shader pbr{"pbr"}, pbrShadow{"pbr", "SHADOW"}, voxelShadow{"shadow"}, cluster{"cluster"};
  GLuint modelVao = 0;
  GLuint frameUbo = 0, lightBuf = 0, clusterBuf = 0, indexBuf = 0, counterBuf = 0, instBuf = 0, jointBuf = 0;
  size_t lightCap = 0, instCap = 0, jointCap = 0;
  GLuint shadowTex = 0, shadowFbo[SHADOW_CASCADES] = {};
  int shadowRes = 0;
  GLuint lsAtlas = 0, lsFbo = 0, lsTileBuf = 0;   // point/spot light shadow atlas, its tiles (uniform block 9)
  int lsAtlasSize = 0;
  GLuint whiteTex = 0, normalTex = 0;
  struct Batch;                    // render_pbr.cpp
  struct PbrState;
  PbrState* pbrState = nullptr;

  // post (render_post.cpp)
  Shader bloom{"bloom"}, expHist{"exposure", "HISTOGRAM"}, expAvg{"exposure", "AVERAGE"}, tonemap{"tonemap"}, fxaa{"fxaa"};
  GLuint expReadBuf = 0;           // exposure copied here for the stats, read a frame later (no stall)
  void* expFence = nullptr;        // GLsync
  void* expReadPtr = nullptr;      // persistently mapped expReadBuf
  float lastExposure = 1;

  // GPU time per stage (ring of 4 renders x 3 stages: shadows, scene, post)
  GLuint stamps[4][3] = {};
  bool stampPending[4] = {};
  int stampFrame = 0;

  // terrain from the arena (render_terrain.cpp): no geometry stage; LODFADE dithers fading chunks
  Shader voxelTerrain{"voxel", "TERRAIN NO_GEOMETRY"}, voxelTerrainFade{"voxel", "TERRAIN NO_GEOMETRY LODFADE"};
  Shader terrainShadow{"shadow", "TERRAIN"}, terrainTexgen{"terrain_texgen"};

  std::vector<Shader*> shaders() {
    return {&voxel, &lines, &post, &pbr, &pbrShadow, &voxelShadow, &cluster, &bloom, &expHist, &expAvg, &tonemap, &fxaa,
            &voxelTerrain, &voxelTerrainFade, &terrainShadow, &terrainTexgen};
  }
  // programs owned by the lighting passes (render_lighting.h): compiled and hot-reloaded with the ones above, but a
  // failure there never stops the renderer from starting (the pass falls back or switches itself off)
  std::vector<Shader*> extraShaders;
  u64 frameNo = 1;                 // ++ in Renderer::endFrame
  bool everythingCompiled = false; // every subsystem's programs compiled once (Renderer::compileEverything)
  GLuint prevInstBuf = 0, prevJointBuf = 0;   // previous model / joint matrices, parallel to instBuf / jointBuf (velocity)
  size_t prevInstCap = 0, prevJointCap = 0;
};

bool compileShader(Shader& sh, std::string& log);
// Subsystems whose programs compile on first use (VFX, water, world meshes, voxel bricks, 2D) list them here: the
// renderer compiles every listed program on its first frame, counts them in the start-up log ("shaders (every
// subsystem): N/M") and puts their errors in its shader log (Problems), so a broken one shows before it is ever drawn.
// Safe to call from static initialisers.
void addShaderSet(std::function<void(std::vector<Shader*>&)> fn);
// Far from a flat world's origin (driving for thousands of km) floats near the terrain origin lose metres: the sky's
// virtual planet, "up" and the noise that textures ground and sea are anchored here instead, on a FLAT_WRAP grid
// under the camera (ground texture and wave noise jump once per grid line, 8 km apart). render.cpp
constexpr double FLAT_WRAP = 8192;
dvec3 flatAnchor(const PlanetDraw& pd, dvec3 camPos);
// render_terrain.cpp: the terrain arena and its multi-draw passes (render_terrain.h for the settings and the arena API)
void terrainRenderInit(Renderer::Impl& I);
void terrainRenderShutdown(Renderer::Impl& I);
void terrainPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st);    // collect + cull this view's chunks (once)
void terrainDrawMain(Renderer::Impl& I, FrameCtx& f, RenderStats& st);   // into the bound view
// terrain chunks into a shadow map; `keep` decides by bounding sphere (camera-relative centre, radius). Leaves
// voxelShadow and the VoxelVertex vao bound.
void drawTerrainShadows(Renderer::Impl& I, FrameCtx& f, const mat4& lightVP, RenderStats& st, const std::function<bool(vec3, float)>& keep);
json terrainRenderStats();
u64 terrainShadowHash(const std::function<bool(vec3, float)>& keep);   // the terrain casters passing `keep` (cache key)
// render_shadow_cache.cpp: sun cascades kept between frames, terrain depth cached per cascade, staggered updates
struct ShadowTargets {
  bool cached = false;   // false: draw every caster straight into the final maps
  GLuint finalTex = 0, staticTex = 0, finalFbo[SHADOW_CASCADES] = {}, staticFbo[SHADOW_CASCADES] = {};
};
ShadowTargets shadowCacheBegin(Renderer::Impl& I, FrameCtx& f, int plan[SHADOW_CASCADES]);   // plan: 0 keep, 1 moving casters, 2 all
void shadowCacheShutdown(Renderer::Impl& I);
json shadowCacheStats();
// render_terrain_tex.cpp: material textures (generated on the GPU or loaded), the noise lattice, their uniforms
void terrainTexInit(Renderer::Impl& I);
void terrainTexShutdown(Renderer::Impl& I);
void terrainBindMaterials(Renderer::Impl& I, Shader& s);

// render_pbr.cpp
void pbrInit(Renderer::Impl& I);
void pbrShutdown(Renderer::Impl& I);
void pbrPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st);          // sun, lights, clusters, instances
void pbrShadows(Renderer::Impl& I, FrameCtx& f, RenderStats& st);          // cascades (models, meshes, terrain)
void pbrBindFrame(Renderer::Impl& I);                                      // UBO + SSBOs + shadow map for lit shaders
void pbrDrawModels(Renderer::Impl& I, FrameCtx& f, RenderStats& st, bool transparent);
bool shadowCaster(const FrameCtx& f, int cascade, vec3 centerRel, float radius);   // in cascade's light box?

// render_world.cpp: world-building batches (scatter, splines; world_render.h)
void worldPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st);   // ask the sources for this view's batches
void worldShadows(Renderer::Impl& I, FrameCtx& f, const mat4& lightVP, const std::function<bool(vec3, float)>& keep);
void worldDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st);      // after the opaque models

// voxel_render.cpp: building grids (meshed chunks culled one by one, or ray-marched bricks) into the bound view / into
// the bound shadow map (`keep` as in drawTerrainShadows)
void voxelDrawGrids(Renderer::Impl& I, FrameCtx& f, RenderStats& st);
void voxelDrawGridShadows(Renderer::Impl& I, FrameCtx& f, RenderStats& st, const mat4& lightVP, const std::function<bool(vec3, float)>& keep);
json voxelRenderStats();

// render_post.cpp
void postInit(Renderer::Impl& I);
void postShutdown(Renderer::Impl& I);
void postResize(ViewTarget& vt);
void postDestroy(ViewTarget& vt);
void postRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st);           // bloom, exposure, tonemap, FXAA -> outTex

// vfx_render.cpp: particles, weather, clouds, decals
void vfxAfterOpaque(Renderer::Impl& I, FrameCtx& f, RenderStats& st);    // opaque done: decals, wet/snowy ground, particle sim
void vfxAfterPost(Renderer::Impl& I, FrameCtx& f, RenderStats& st);      // sky done (hdrTex): clouds, haze, particles, rain/snow

}  // namespace kosmos
