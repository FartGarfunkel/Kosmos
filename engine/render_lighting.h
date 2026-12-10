// render_lighting.h: the lighting/sky/anti-aliasing passes' hooks (render_sky.cpp, render_taa.cpp, render_ao.cpp,
// render_look.cpp, render_space.cpp), shared with render.cpp, render_pbr.cpp, render_post.cpp and the VFX passes.
// Not for use outside the renderer.
//
// Frame order inside Renderer::render (render.cpp):
//   pbrPrepare, worldPrepare -> skyPrepare (LUT atmosphere, sky light capture, binds them) -> taaBeginView (jitter)
//   -> shadows -> geometry (+ velocity/indirect MRTs) -> aoRun (GTAO + contact shadows, composite) -> post.glsl
//   (+ spaceDrawSky before it) -> vfxAfterPost -> taaResolve -> postRun (bloom, exposure, tonemap/grade, sun rays,
//   upscale) -> view passes.
#pragma once
#include "render_impl.h"

namespace kosmos {

// GPU time of one pass, from timestamp pairs read a few frames late (never stalls); shown by `render.passes`
struct PassTimer {
  const char* name = "";
  GLuint q[4][2] = {};
  bool pend[4] = {};
  int i = 0;
  bool active = false;
  double ms = 0;        // smoothed
  double lastMs = 0;    // the last reading
  void begin();
  void end();
  void destroy();
};
std::vector<PassTimer*>& passTimers();   // every pass timer, for `render.passes` and the Rendering panel

void lightingInit(Renderer::Impl& I);       // Renderer::init, before the shaders compile
void lightingShutdown(Renderer::Impl& I);

// ---- render_sky.cpp: LUT atmosphere + sky light (IBL) ----------------------------------------------------------------
void skyInit(Renderer::Impl& I);
void skyShutdown(Renderer::Impl& I);
// per view, before the shadows: picks the atmosphere round the camera, builds its LUTs, captures and filters the sky
// light when the sun or camera moved, binds uniform blocks 2 (SkyLight) and 3 (AtmoParams) and units 11-15
void skyPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st);
void skyBindLit();                                         // block 2 + unit 12 for lit shaders (pbrBindFrame)
void skyPostUniforms(Renderer::Impl& I, const FrameCtx& f, Shader& post);   // planets, sun, the LUT planet (post.glsl)
// effects drawn after post.glsl (particles, clouds, trails): "uApOn" 1 when the aerial perspective volume is valid for
// this view (atmosphere.glsl aerialPerspective), else 0; textures stay bound from skyPrepare
void skySetEffectUniforms(Shader& s, const FrameCtx& f);
bool skyLutActive(const FrameCtx& f);
bool skyCameraInAir(const FrameCtx& f);                    // the camera is inside the LUT atmosphere (under a sky)
vec3 skySunAtCamera(const FrameCtx& f);                    // the sun's colour reaching the eye (transmittance), for flares
vec3 skyIrradianceAt(vec3 n);                              // CPU copy of the SH (a frame late): HUDs, weather haze

// ---- render_taa.cpp: jitter, velocity, TAA resolve, FSR1 upscale, dynamic resolution -------------------------------
void taaInit(Renderer::Impl& I);
void taaShutdown(Renderer::Impl& I);
void taaBeginView(Renderer::Impl& I, FrameCtx& f);         // jittered projection (f.P, f.VP), previous matrices
void taaGeometryTargets(Renderer::Impl& I, FrameCtx& f);   // after clearing vt.fbo: MRT attachments 1-2, their clears
// colour masks of the scene's extra targets: turn on around draws whose shaders write them (lighting.glsl):
// location 1 velocity (models), location 2 indirect light (terrain, models, foliage); off for everything else
void lightingMrt(bool velocity, bool indirect);
GLuint lightingIndirectTex(const FrameCtx& f);
GLuint lightingVelocityTex(const FrameCtx& f);
void taaResolve(Renderer::Impl& I, FrameCtx& f, RenderStats& st);     // hdrTex <- TAA(hdrTex, history, velocity)
void taaEndView(Renderer::Impl& I, FrameCtx& f);           // remember this frame's matrices
bool taaActive(const FrameCtx& f);
// render scale < 1 (fixed or dynamic resolution): the 3D image is drawn into an internal smaller view and upscaled
ViewTarget& taaRenderTarget(Renderer::Impl& I, ViewTarget& out, const RenderSettings& rs, double lastGpuMs, const Camera& cam);
float taaRenderScale(const ViewTarget& out);
bool taaSharpens(const FrameCtx& f);                       // postRun: tonemap into ldrTex, then taaSharpen (RCAS)
void taaSharpen(Renderer::Impl& I, FrameCtx& f);
void taaUpscale(Renderer::Impl& I, FrameCtx& f, ViewTarget& out);   // EASU + RCAS into out.outTex (+ depth)
vec2 taaJitterNdc(const FrameCtx& f);
mat4 taaPrevViewProj(const FrameCtx& f);                   // previous camera-relative view-projection (unjittered)
// a body moving on its own (a far planet: orbit, spin): camera-relative now -> last frame's camera-relative for points on
// it (motion vectors; key: its entity). Call once per view per frame with its current world transform.
mat4 taaBodyReproj(const FrameCtx& f, u64 key, dvec3 pos, dquat rot);

// ---- render_ao.cpp: GTAO (+ bent normals) and contact shadows, applied to the opaque image -------------------------
void aoInit(Renderer::Impl& I);
void aoShutdown(Renderer::Impl& I);
void aoRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st);          // after opaque geometry, before post.glsl

// ---- render_look.cpp: tonemapper, colour grading, sun rays, flare, vignette, quality presets, benchmark ------------
void lookInit(Renderer::Impl& I);
void lookShutdown(Renderer::Impl& I);
void lookTonemapUniforms(Renderer::Impl& I, const FrameCtx& f, Shader& tonemap);   // tonemap.glsl extras
bool lookFog(const FrameCtx& f, vec4& fog, vec3& up);
bool lookHdri(const FrameCtx& f, std::string& path, float& intensity, float& rotation, bool& background);   // (polishB)       // height fog for post.glsl (the world's Look)

// ---- render_occlusion.cpp: occlusion culling from the previous frames' depth (a farthest-depth tile map, read back) -----
void occlusionInit(Renderer::Impl& I);
void occlusionShutdown(Renderer::Impl& I);
void occlusionBegin(FrameCtx& f);                          // first thing in a view: the newest map that arrived
bool occlusionHidden(const FrameCtx& f, vec3 centerRel, float radius);   // a ball hidden behind earlier frames' depth
void occlusionBuild(Renderer::Impl& I, FrameCtx& f);       // after the opaque pass: this frame's map, read back later
json occlusionStats();

// ---- render_gi.cpp: real-time global illumination (voxel cascades + irradiance probes; gi.glsl) ----------------------
void giInit(Renderer::Impl& I);
void giShutdown(Renderer::Impl& I);
bool giVoxelizeSphere(const FrameCtx& f, vec4& sphere);   // this view voxelises a GI cascade: its bounds (camera-relative)
void giPlan(Renderer::Impl& I, FrameCtx& f);              // before pbrShadows: which cascade, where
void giUpdate(Renderer::Impl& I, FrameCtx& f, RenderStats& st);   // after the shadow maps: voxelise, light, probes
void giBind();                                            // uniform block 11, texture units 10 and 23 (pbrBindFrame)
void giDebugDraw(Renderer::Impl& I, FrameCtx& f);         // probes as spheres (render.gi debug probes)
void pbrVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& P, const mat4& VP);   // render_pbr.cpp
void terrainVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& S, const mat4* VPs, int nVP, const std::function<bool(vec3, float)>& keep);   // render_terrain.cpp
void voxelGridsVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& S, const std::function<bool(vec3, float)>& keep);   // voxel_render.cpp

// ---- render_dof.cpp: motion blur + depth of field after TAA ---------------------------------------------------------
void dofInit(Renderer::Impl& I);
void dofShutdown(Renderer::Impl& I);
void dofMotionBlurRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st);
GLuint taaMotionTex(const FrameCtx& f);   // render_taa.cpp: this frame's resolved per-pixel motion (0 without TAA)

// ---- render_probes.cpp: reflection probes (box-projected cubemaps; skylight.glsl skySpecularAt) ----------------------
void probesInit(Renderer::Impl& I);
void probesShutdown(Renderer::Impl& I);
void probesPrepareView(Renderer::Impl& I, FrameCtx& f);   // this view's list (pbrPrepare)
void probesBind();                                        // uniform block 10 + texture unit 17 (pbrBindFrame)

// ---- render_impostor.cpp: octahedral impostor cards for far models -------------------------------------------------
void impostorInit(Renderer::Impl& I);
void impostorShutdown(Renderer::Impl& I);
bool impostorAllowed(const Model& m);                      // not skinned, no blended materials
void impostorBegin();                                      // a view's cards start empty (pbrPrepare)
void impostorAdd(const Model* m, vec3 centerRel, float radius, quat rot, float fadeA, float fadeB);
void impostorDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st);   // after the opaque models
json impostorStats();

// ---- render_space.cpp: real stars (Galaxy), baked nebula backdrop, planet globe impostors ---------------------------
void spaceInit(Renderer::Impl& I);
void spaceShutdown(Renderer::Impl& I);
void spaceDrawSky(Renderer::Impl& I, FrameCtx& f, RenderStats& st);   // into the scene before post.glsl (depth 0 only)
bool spaceBackdropOn(const FrameCtx& f);                   // the baked backdrop replaces post.glsl's procedural band
// the terrain loop (render.cpp), per planet: true = skip its chunks, a painted globe stands in (far, or none loaded)
bool spaceGlobeFor(FrameCtx& f, const PlanetDraw& pd, int chunks);
void spaceDrawRings(Renderer::Impl& I, FrameCtx& f);              // planets' rings over hdrTex, after post.glsl
void spaceRegister();                                              // the Rings component (registerLighting)

}  // namespace kosmos
