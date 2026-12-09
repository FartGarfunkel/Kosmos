// render.h: the OpenGL 4.5 renderer.
// Large worlds: every position is a double until the last moment; the GPU sees positions relative to the camera
// (floats are exact near the eye). Depth is reversed-Z with an infinite far plane and a float depth buffer, so a pebble
// at 10 cm and a planet at 1,000 km share one depth buffer without fighting.
// A view (ViewTarget) is an offscreen HDR target: the editor shows it in a panel, the game blits it, split-screen
// renders one view per player. Sky, sun, stars, oceans and atmospheres are drawn per pixel in the post pass from the
// depth buffer (analytic spheres: seamless from orbit to the beach). Shaders live in shaders/*.glsl (one file holds
// all stages, #include allowed) and hot-reload when saved.
#pragma once
#include "voxel.h"

namespace kosmos {

struct Camera {
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  float fovY = glm::radians(60.0f);
  float nearZ = 0.05f;
  dvec3 forward() const { return rot * dvec3(0, 0, -1); }
  dvec3 right() const { return rot * dvec3(1, 0, 0); }
  dvec3 up() const { return rot * dvec3(0, 1, 0); }
  mat4 proj(float aspect) const;   // reversed-Z, infinite far
  mat4 view() const;               // rotation only: world positions must already be camera-relative
};

struct ViewTarget {
  ivec2 size{0};
  u32 fbo = 0, color = 0, depth = 0;   // HDR scene
  u32 outFbo = 0, outTex = 0;          // tonemapped result (RGBA8)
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
struct FrameScene {
  std::vector<PlanetDraw> planets;
  std::vector<StarDraw> stars;   // [0] is the lit sun
  std::vector<MeshDraw> meshes;
  double time = 0;
  u64 selected = 0;              // entity to outline in the editor
};

struct RenderSettings {
  int debugView = 0;             // 0 lit, 1 normals, 2 LOD levels, 3 AO, 4 materials
  bool wireframe = false;
  bool skirts = true;
  bool atmosphere = true;
  bool stars = true;
  float exposure = 1.0f;
  float ambient = 0.12f;
  bool showChunkBounds = false;
};

struct RenderStats {
  int drawCalls = 0, chunksDrawn = 0, chunksCulled = 0;
  size_t triangles = 0;
  double gpuMs = 0;
};

class Renderer {
 public:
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
  void reloadShaders();
  void pollShaderChanges();
  const std::string& shaderLog() const { return shaderLog_; }
  RenderStats stats;
  u32 unitBox() const { return unitBox_; }
  u32 unitSphere() const { return unitSphere_; }
  struct Impl;
 private:
  Impl* impl_ = nullptr;
  size_t meshBytes_ = 0;
  std::string shaderLog_;
  u32 unitBox_ = 0, unitSphere_ = 0;
};
Renderer& renderer();

}  // namespace kosmos
