// vfx_internal.h: state shared by vfx_render.cpp (hooks, textures, timers), vfx_particles.cpp, vfx_weather.cpp,
// vfx_clouds.cpp, vfx_decals.cpp and vfx_editor.cpp. Not for use outside them.
#pragma once
#include "assets.h"
#include "render_impl.h"
#include "vfx.h"

namespace kosmos {

// GPU time of one VFX stage: timestamp pairs (TIME_ELAPSED queries cannot nest inside the renderer's own), read a few
// frames late so nothing waits
struct GpuTimer {
  GLuint q[8][2] = {};
  bool pend[8] = {};
  u64 issued[8] = {};           // engine frame the pair was issued (only read 3+ frames later: asking earlier flushes)
  int i = 0;
  bool active = false;
  double ms = 0, frameMs = 0;   // smoothed per call / summed over this frame's calls
  double minMs = 0;             // the least of the last 64 samples: the cost without other programs on the GPU
  double recent[64] = {};
  int nRecent = 0;
  u64 frame = 0;
  void begin();
  void end();
  void destroy();
};

constexpr int VFX_TEX_SIZE = 512;    // every layer of the shared texture array
constexpr int VFX_TEX_LAYERS = 40;

// per view (ViewTarget) resources
struct VfxView {
  ivec2 size{0};
  GLuint depthCopy = 0;              // the scene depth after opaque geometry (DEPTH32F, sampled as a float)
  GLuint particleFbo = 0;            // hdrTex + depth (particles, rain: depth-tested, no depth writes)
  // clouds: low-res march -> temporal history (ping-pong) -> full-res composite
  ivec2 cloudSize{0};
  GLuint cloudRaw = 0, cloudRawD = 0, cloudHist[2] = {}, cloudHistD[2] = {};
  int hist = 0;
  bool histValid = false;
  mat4 prevVP{1};
  dvec3 prevCam{0}, prevFramePos{0};
  dquat prevFrameRot{1, 0, 0, 0};
  u32 prevCloudEntity = 0;
  u64 lastFrame = 0;
  u32 frameIndex = 0;
};

struct VfxGlobals {
  bool inited = false, failed = false;
  std::vector<Shader*> shaders;      // compiled by us, hot-reloaded by vfxPollShaders
  double nextPoll = 0;
  // the texture array shared by particles and decals
  GLuint texArray = 0;
  std::unordered_map<std::string, vec4> texInfo;   // name/path -> (layer, cols, rows, ready)
  int nextLayer = 0;
  struct PendingTex { std::string path; TextureRef ref; int layer; };
  std::vector<PendingTex> pending;
  GLuint curlTex = 0;                // 64^3 curl noise (particles' turbulence)
  GLuint texFbo[2] = {};             // blits user images into layers
  std::unordered_map<const ViewTarget*, VfxView> views;
  GpuTimer tSim, tParticles, tClouds, tWeather, tDecals, tSurface, tOcclusion, tCopy, tTrails;
  u64 simulatedFrame = ~0ull;
  double cpuSimMs = 0, cpuOpaqueMs = 0, cpuPostMs = 0, cpuUpdateMs = 0;   // CPU time to submit (smoothed)
  bool enabled = true;          // vfx.enable: every VFX pass on/off (A/B timing)
  bool simulateInEditor = true;
  // (polish B, not yet verified on screen: off by default; vfx.opt media|motion 1 turns them on)
  bool particleMedia = false;   // clouds in front, the weather's haze and water lie over particles
  bool particleMotion = false;  // particles write motion vectors (TAA)
  bool paused = false;
};
VfxGlobals& vfxG();
bool vfxEnsureInit(Renderer::Impl& I);
Shader* vfxShader(const char* name, const char* defs = "");   // created + compiled once, hot-reloaded
int vfxTextureLayer(const std::string& nameOrPath, int* cols = nullptr, int* rows = nullptr);   // -1 while loading
VfxView& vfxView(FrameCtx& f);
void vfxCopyDepth(FrameCtx& f, VfxView& v);
void vfxRestoreSceneState(FrameCtx& f);   // vt.fbo, viewport, depth test GREATER + writes, culling, no blend
// the world frame an entity lives in: the nearest Body ancestor (a planet) or the world (0); its transform
u32 vfxFrameOf(const Scene& sc, u32 entity);
// up and gravity at a world point (planet: radial; flat world / space: the World component)
dvec3 vfxUpAt(const Scene& sc, dvec3 worldPos, u32 frame);
// common uniforms for shaders that light things like the terrain does (sun, sky, planet centre)
void vfxSetLightUniforms(Shader& s, const FrameCtx& f);

// particles (vfx_particles.cpp)
void particlesRegister();
void particlesUpdate(double dt);                              // CPU: emitters -> spawn list (update hook)
void particlesSimulate(Renderer::Impl& I, FrameCtx& f, VfxView& v);   // GPU, once per frame (first view)
void particlesReadback();                                     // stats counters, a few frames late
void particlesDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v);       // per view: sort + draw into hdrTex
void particlesShutdown();
struct ParticleStats { int alive = 0, capacity = 0, emitters = 0, slots = 0; int spawnedLastFrame = 0; u32 collisions = 0, subMade = 0; };
ParticleStats particlesStats();
void particlesClearAll();
json presetJson(const std::string& name);                     // {"name", "oneShot", "parts": [emitter json...]}
json emitterToJson(const ParticleEmitter& pe);                // fields + curves
void emitterFromJson(ParticleEmitter& pe, const json& j);

// weather (vfx_weather.cpp)
void weatherRegister();
void weatherUpdate(double dt);                                // the camera's weather, wind, lightning
void weatherOcclusion(Renderer::Impl& I, FrameCtx& f);        // top-down height map round the camera (when stale)
void weatherSurface(Renderer::Impl& I, FrameCtx& f, VfxView& v);  // wet ground, snow cover, cloud shadows
void weatherDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v);     // rain/snow/dust + splashes into hdrTex
void weatherShutdown();
struct WeatherState {           // the weather felt where the camera is (blended over zones)
  WeatherType type = WeatherType::Clear;
  float intensity = 0, rain = 0, snow = 0, dust = 0, storm = 0;
  float wetness = 0, snowCover = 0;   // surfaces, eased over time
  float haze = 0, flash = 0;
  bool wetOn = true, coverOn = true;
  dvec3 wind{0};                // world space at the camera
  u32 frame = 0;                // the world (planet entity or 0) the camera is on
};
const WeatherState& weatherState();
// zones that thicken the clouds of a planet (cloud shader): xyz centre in the planet frame, w radius (0 = global)
struct WeatherZone { dvec3 center; float radius, falloff, intensity, storm; };
std::vector<WeatherZone> weatherZones(u32 frame);
float weatherCoverageBoost(u32 frame, float* storm);          // global zones only

// clouds (vfx_clouds.cpp)
void cloudsRegister();
void cloudsRender(Renderer::Impl& I, FrameCtx& f, VfxView& v);   // after post: march, resolve, composite (+ haze)
void cloudsShutdown();
struct CloudShadowParams {      // for the surface pass: the cloud layer of the planet under the camera
  bool on = false;
  Shader* bind = nullptr;
};
bool cloudsSetShadowUniforms(Shader& s, const FrameCtx& f);   // false: no cloud layer here
bool cloudsActive(const FrameCtx& f);                         // a cloud layer covers this view's world
double cloudsGpuMs();
vec4 cloudsHaze(const FrameCtx& f);                           // the weather's haze over this view: rgb lit colour, a density (1/m)

// decals (vfx_decals.cpp)
void decalsRegister();
void decalsDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v);
void decalsShutdown();
int decalsCount();
bool decalsAny();                                             // decal entities or throw-away decals exist
bool particlesAny();                                          // emitters or particles still out
bool weatherSurfacesAny();                                    // wet ground or snow cover to draw

// trails (vfx_trails.cpp)
void trailsRegister();
void trailsUpdate();
void trailsDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v);
bool trailsAny();
void trailsShutdown();

// lightning bolts (vfx_lightning.cpp): strikes follow the weather's flashes (vfxLastLightning)
void lightningRegister();
void lightningDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v);   // after post: the bolt into hdrTex
void lightningShutdown();
bool lightningAny();
int lightningStrikes();

// editor + commands (vfx_editor.cpp)
void vfxEditorRegister();

}  // namespace kosmos
