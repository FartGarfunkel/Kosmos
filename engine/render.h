// render.h: the OpenGL 4.5 renderer.
// Large worlds: every position is a double until the last moment; the GPU sees positions relative to the camera
// (floats are exact near the eye). Depth is reversed-Z with an infinite far plane and a float depth buffer, so a pebble
// at 10 cm and a planet at 1,000 km share one depth buffer without fighting.
// A view (ViewTarget) is an offscreen HDR target: the editor shows it in a panel, the game blits it, split-screen
// renders one view per player. Sky, sun, stars, oceans and atmospheres are drawn per pixel in the post pass from the
// depth buffer (analytic spheres: seamless from orbit to the beach). Shaders live in shaders/*.glsl (one file holds
// all stages, #include allowed) and hot-reload when saved.
// Models (glTF, assets.h) are drawn instanced with a PBR forward+ shader: point/spot lights are culled into view-space
// clusters on the GPU, the sun casts 4 stabilised shadow cascades, and the HDR result goes through bloom, eye
// adaptation, ACES and FXAA (render_pbr.cpp, render_post.cpp).
#pragma once
#include "voxel.h"

namespace kosmos {

struct Model;   // assets.h

struct Camera {
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  float fovY = glm::radians(60.0f);
  float nearZ = 0.05f;
  bool ortho = false;              // orthographic (2D): sees orthoHeight metres top to bottom, +-orthoDepth along the view
  float orthoHeight = 10.0f, orthoDepth = 1000.0f;
  // (polishB) lens: depth of field when focusDistance != 0 (< 0: focus on the middle of the view; render_dof.cpp),
  // f-stop (0: the render settings'), motion blur scale (0: none)
  float focusDistance = 0, fStop = 0, motionBlur = 1;
  dvec3 forward() const { return rot * dvec3(0, 0, -1); }
  dvec3 right() const { return rot * dvec3(1, 0, 0); }
  dvec3 up() const { return rot * dvec3(0, 1, 0); }
  mat4 proj(float aspect) const;   // reversed-Z, infinite far (ortho: linear depth over +-orthoDepth)
  mat4 view() const;               // rotation only: world positions must already be camera-relative
};

struct ViewTarget {
  ivec2 size{0};
  u32 fbo = 0, color = 0, depth = 0;   // HDR scene
  u32 outFbo = 0, outTex = 0;          // tonemapped result (RGBA8)
  u32 hdrFbo = 0, hdrTex = 0;          // after sky/ocean/atmosphere (HDR), before bloom and tonemap
  u32 ldrFbo = 0, ldrTex = 0;          // tonemapped, luma in alpha (FXAA reads it)
  u32 bloomTex = 0, bloomFbo[8] = {};  // bloom chain (mip i = 1/2^(i+1) size)
  int bloomLevels = 0;
  u32 exposureBuf = 0;                 // eye adaptation state (histogram + exposure), per view
  double exposureTime = 0;
  void resize(ivec2 s);
  void destroy();
};

struct PlanetDraw {
  const class PlanetTerrain* terrain = nullptr;   // null: no surface (gas giant / star)
  dvec3 center{0};
  dquat rot{1, 0, 0, 0};
  dvec3 terrainPos{0};    // where terrain chunk origins are measured from (the terrain entity)
  dquat terrainRot{1, 0, 0, 0};
  bool flat = false;      // an endless flat world: up = terrainRot * y, sea and sky are drawn as planes / a virtual planet
  double radius = 1000;
  bool ocean = false;
  double seaRadius = 0;
  vec3 waterColor{0.02f, 0.12f, 0.2f};
  bool atmosphere = false;
  double atmoRadius = 0;
  vec3 rayleigh{0.18f, 0.42f, 1.0f};   // relative scattering per colour
  float atmoDensity = 1.0f, mie = 0.4f;
  vec3 palette[5];                     // grass, soil, rock, sand, snow
  u64 entity = 0;
  bool gasGiant = false;
  vec3 bandColor{0.8f, 0.6f, 0.4f};
};
struct StarDraw {
  dvec3 center{0};
  double radius = 50000;
  vec3 color{1.0f, 0.95f, 0.85f};
  float intensity = 20.0f;
};
struct MeshDraw {   // a grid or a prop
  u32 mesh = 0;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  vec3 scale{1};
  vec4 tint{1};
  u64 entity = 0;
};
struct GridDraw {        // a building grid: meshed chunks (culled one by one) or ray-marched bricks (voxel_render.cpp)
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  u64 entity = 0;
  u32 gpu = 0;            // the grid's GPU data: chunk meshes (one buffer), bricks for ray marching, its palette
  bool rayMarch = false;
  bool castShadows = true;
  float voxel = 0.25f;
};
struct ModelDraw {   // one MeshRenderer: draws of the same model are instanced together
  const Model* model = nullptr;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  vec3 scale{1};
  vec4 tint{1};
  bool castShadows = true;
  bool receiveDecals = true;      // false: decals skip it (characters, creatures; MeshRenderer.decals)
  u32 texOverride = 0;            // a texture (GL) shown instead of the base colour texture (MeshRenderer.texture: images,
  int texSlot = -1;               //   render targets "rt:<name>"), on material texSlot (-1: every material)
  float texGlow = 0;              //   > 0: it glows (a screen) this bright instead of being lit
  vec2 metalRough{-1};            // per-instance material override (MeshRenderer): metallic, roughness (< 0: the model's)
  vec3 emissive{0};               // extra emission (linear HDR), added to the model's
  u32 material = 0;               // (polishC) a material asset with a surface shader (materials.h handle; 0: the model's)
  u64 entity = 0;
  const mat4* nodes = nullptr;    // animated pose: model-space matrix per node (null: rest pose)
  const mat4* joints = nullptr;   // animated pose: joint matrices, Model::jointCount (null: rest pose)
  int morphBase = -1;             // (polishA) blend shapes: its weights in FrameScene::morphWeights (-1: none)
  u32 screenTex = 0;              // (polishA) a VideoPlayer's picture (sRGB GL texture) as base colour + emission
  int screenMat = -1;             //   on this material (-1: all)
  float screenGlow = 1;           //   emission strength
};
enum class LightType : u8 { Directional, Point, Spot };
struct LightDraw {
  LightType type = LightType::Point;
  dvec3 pos{0};
  vec3 dir{0, 0, -1};             // where it shines (world)
  vec3 color{1};                  // colour * intensity
  float range = 10;
  float innerCos = 0.95f, outerCos = 0.85f;
  bool castShadows = false;       // a directional light that casts shadows is the sun when there is no star
  u64 entity = 0;
};
struct FrameScene {
  std::vector<PlanetDraw> planets;
  std::vector<StarDraw> stars;   // [0] is the lit sun
  std::vector<MeshDraw> meshes;
  std::vector<GridDraw> grids;
  std::vector<ModelDraw> models;
  std::vector<LightDraw> lights;
  std::vector<float> morphWeights;  // (polishA) blend-shape weights of the models that have some (ModelDraw::morphBase)
  double time = 0;
  u64 selected = 0;              // entity to outline in the editor
};

struct RenderSettings {
  // 0 lit, 1 normals, 2 LOD levels, 3 AO, 4 materials, 5 faces, 6 albedo, 7 metallic/roughness, 8 light count,
  // 9 shadow cascades
  int debugView = 0;
  bool wireframe = false;
  bool skirts = true;
  bool atmosphere = true;
  bool stars = true;
  float exposure = 1.0f;         // manual exposure; with auto exposure on, a multiplier on top (compensation)
  float ambient = 0.12f;
  bool showChunkBounds = false;
  // sun shadows: 4 cascades over shadowDistance
  bool shadows = true;
  int shadowRes = 2048;
  float shadowDistance = 150;    // metres
  float cascadeSplit = 0.8f;     // 0 even splits .. 1 logarithmic
  float shadowBias = 1.0f;       // scales the slope and normal-offset bias
  float shadowSoftness = 1.0f;   // PCF radius in texels
  int terrainShadowCascades = 4; // terrain chunks cast into the first N cascades (cost)
  // point/spot lights with castShadows: tiles of one atlas (a point light six), sized by the light's size on screen and
  // brightness; the most important lightShadowMax get one; tiles are kept while the light and what is near it stay
  int lightShadowAtlas = 4096;   // pixels (0: no point/spot shadows)
  int lightShadowMax = 16;
  bool lightShadowCache = true;
  // post
  bool bloom = true;
  float bloomStrength = 0.05f;
  float bloomRadius = 1.0f;
  bool autoExposure = true;
  float exposureKey = 0.28f;     // average scene brightness after exposure
  float exposureMinEV = -2.0f, exposureMaxEV = 2.0f;
  float adaptSpeed = 1.5f;       // 1/s
  bool fxaa = true;              // FXAA when TAA is off (the Low preset's anti-aliasing)
  // ---- lighting, sky, anti-aliasing and look (render_lighting.h; presets: applyQualityPreset) ----
  int quality = 2;               // the preset these came from: 0 Low, 1 Medium, 2 High, 3 Ultra, -1 custom
  bool skyLight = true;          // ambient light and reflections from the captured sky (IBL); off: flat hemisphere ambient
  int skyLightRes = 128;         // sky capture cubemap size (64, 128, 256)
  bool lutAtmosphere = true;     // Hillaire LUT atmosphere (multiple scattering, aerial perspective) for the planet you are on
  bool taa = true;               // temporal anti-aliasing (jitter + history); replaces FXAA
  float taaSharpness = 0.25f;    // sharpening after TAA / upscaling (RCAS), 0..1
  float renderScale = 1.0f;      // 3D resolution relative to the view, 0.5..1 (upscaled with FSR1 EASU)
  bool dynamicResolution = false;   // adjust renderScale to hold gpuBudgetMs
  float gpuBudgetMs = 14.0f;     // dynamic resolution's target GPU time per view
  bool ao = true;                // ground-truth ambient occlusion (GTAO, half resolution, bent normals)
  float aoRadius = 1.2f;         // metres
  float aoStrength = 1.0f;
  int aoQuality = 1;             // 0 low (2 slices), 1 medium (3), 2 high (4)
  bool contactShadows = true;    // short screen-space shadow rays toward the sun (grass, pebbles, feet)
  int tonemapper = 1;            // 0 ACES (fit), 1 AgX
  float agxContrast = 1.4f;
  bool sunRays = true;           // screen-space light shafts from the sun (DokuQuest)
  float sunRaysStrength = 0.35f;
  bool lensFlare = false;        // ghosts and a star on the sun (DokuQuest)
  float vignette = 0.15f;
  bool grading = true;           // the world's Look (colour grading LUT) when it has one
  bool heightFog = true;         // ground fog that fades into the sky colour behind it (Look component sets it)
  bool galaxyStars = true;       // real stars of the galaxy round the system (point sprites by magnitude)
  bool nebula = true;            // the system's baked nebula / galaxy backdrop
  bool globes = true;            // distant planets drawn as painted globes, cross-fading to their terrain
  bool modelLods = true;         // models draw simplified levels by their size on screen (assets_lod.cpp), cross-faded
  float lodBias = 1.0f;          // > 1: simpler levels sooner (cheaper), < 1: later
  bool impostors = true;         // far models (a few pixels across) as octahedral impostor cards
  bool motionBlur = true;        // along each pixel's motion (needs TAA); presets: High and Ultra
  float motionBlurShutter = 0.5f;   // fraction of a frame the "shutter" is open
  bool dof = true;               // depth of field for cameras with a focus distance; presets: High and Ultra
  float dofFocus = 0;            // the focus for cameras without their own (0: none, < 0: the middle of the view)
  float dofFStop = 2.8f;
  int gi = 3;                    // global illumination (render_gi.cpp): 0 off, 1 low, 2 medium, 3 high; presets: Low off
  float giIntensity = 1.0f;      // the bounced light's strength
  float giBounce = 0.9f;         // how much of the bounced light bounces again (0: one bounce)
  int giDebug = 0;               // 1 the indirect light alone (debug view 10), 2 the probes
  bool giDrive = true;           // this view moves and refreshes the GI cascades (render-to-texture and probe views: no)
  bool reflectionProbes = true;  // ReflectionProbe boxes reflect their own surroundings (render_probes.cpp)
  int probeRes = 128;            // their cubemaps' size
  bool occlusionCulling = true;  // skip models and terrain chunks hidden behind what earlier frames drew (render_occlusion.cpp)
};
// Low / Medium / High / Ultra: every quality field above (and shadows, bloom). Keeps the look fields (exposure, colour,
// fog). render_look.cpp; `render.quality <0-3|auto>`, and a GPU benchmark picks one on first run.
void applyQualityPreset(RenderSettings& rs, int level);
void registerLighting();   // render_look.cpp: the Look component, render.quality / render.passes, the Lighting panel

struct RenderStats {
  int drawCalls = 0, chunksDrawn = 0, chunksCulled = 0;
  size_t triangles = 0;
  double gpuMs = 0;
  int models = 0, modelsDrawn = 0, modelsCulled = 0, modelBatches = 0;   // instances / instanced draw calls
  int lights = 0, lightsVisible = 0, shadowDraws = 0, spotShadows = 0;   // spotShadows: point/spot lights with shadows
  int shadowTiles = 0, shadowTilesDrawn = 0;                             // their atlas tiles, those redrawn this frame
  double shadowMs = 0, opaqueMs = 0, postMs = 0;                         // GPU time per stage
  double cpuMs = 0, cpuPrepMs = 0, cpuShadowMs = 0;                      // CPU time to submit the view
  float exposure = 1;                                                    // what eye adaptation chose
};

// a pass other subsystems add to every view (the 2D renderer, twod_render.cpp). It runs at the end of render(), after
// tonemapping: vt->outTex holds the view's final colour and vt->depth its 3D depth (reversed-Z) to test against.
struct ViewPass {
  ViewTarget* vt = nullptr;
  const Camera* cam = nullptr;
  const FrameScene* scene = nullptr;
  const RenderSettings* rs = nullptr;
  mat4 viewProj{1};                // camera-relative world -> clip
  float aspect = 1;
};
using ViewPassFn = std::function<void(const ViewPass&)>;

class Renderer {
 public:
  void addViewPass(ViewPassFn fn) { viewPasses_.push_back(std::move(fn)); }
  bool init();
  void shutdown();
  u32 createMesh(const MeshData& m);   // main thread; 0 for empty
  void destroyMesh(u32 h);
  size_t meshBytes() const { return meshBytes_; }
  void render(ViewTarget& vt, const Camera& cam, const FrameScene& scene, const RenderSettings& rs);
  void blitToScreen(const ViewTarget& vt, ivec2 screen, ivec4 rect /* x,y,w,h from bottom-left */);
  bool screenshot(const ViewTarget& vt, const std::string& path);
  // debug lines in world doubles, drawn by every view this frame, cleared by endFrame()
  void line(dvec3 a, dvec3 b, vec4 color);
  void box(dvec3 center, dquat rot, vec3 half, vec4 color);
  void circle(dvec3 center, dvec3 normal, double radius, vec4 color, int seg = 48);
  void polyline(const std::vector<dvec3>& pts, vec4 color, bool closed);
  void endFrame();
  bool ready() const { return impl_ != nullptr; }   // (a GL context: not a dedicated server)
  void reloadShaders();
  void compileEverything();            // every program of every subsystem (addShaderSet), counted and logged
  void pollShaderChanges();
  json dumpShaderSources(const std::string& dir);   // (platform) every program's stages, for tools/shadercheck
  const std::string& shaderLog() const { return shaderLog_; }
  RenderStats stats;
  u32 unitBox() const { return unitBox_; }
  u32 unitSphere() const { return unitSphere_; }
  struct Impl;
 private:
  Impl* impl_ = nullptr;
  size_t meshBytes_ = 0;
  std::vector<ViewPassFn> viewPasses_;
  std::string shaderLog_;
  u32 unitBox_ = 0, unitSphere_ = 0;
};
Renderer& renderer();

// Render-to-texture (render_rtt.cpp): a Camera with a target name (scene_camera.cpp) draws into "rt:<name>", a texture
// models (MeshRenderer.texture) and UI images can show. The texture is upright like loaded images; mirror swaps left
// and right. Main thread.
struct Texture;
bool renderTargetDue(const std::string& name, double rateHz, double now);
void renderTargetRender(const std::string& name, const Camera& cam, ivec2 size, bool mirror, const FrameScene& fs, const RenderSettings& rs);
std::shared_ptr<Texture> renderTargetTexture(const std::string& name);   // null without a renderer
json renderTargetStats();
void reflectionProbesUpdate(const FrameScene& fs);   // render_probes.cpp: captures due this frame (before the views)
void renderTargetsShutdown();

}  // namespace kosmos
