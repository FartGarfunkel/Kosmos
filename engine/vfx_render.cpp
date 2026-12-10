// vfx_render.cpp: the VFX subsystem's frame hooks, shared GPU resources (the texture array every particle and decal
// samples, the curl-noise volume, per-view depth copies), GPU timers, shader hot reload and registerVfx().
// The renderer calls two hooks (render.cpp):
//   vfxAfterOpaque: opaque geometry is in vt.color/vt.depth -> depth copy, particle simulation (once per frame, it
//                   collides with this depth), the weather's roof map, decals, wet ground / snow cover / cloud shadows.
//   vfxAfterPost:   post.glsl has drawn the sky, sea and atmosphere into hdrTex -> clouds composited with their aerial
//                   perspective, then particles and rain/snow (depth-tested against the scene, not writing depth).
#include <imgui.h>

#include "app.h"
#include "assets.h"
#include "vfx_internal.h"

namespace kosmos {

VfxGlobals& vfxG() {
  static VfxGlobals g;
  return g;
}

// ---- timers ---------------------------------------------------------------------------------------------------------
void GpuTimer::begin() {
  if (!q[0][0])
    for (auto& p : q) glCreateQueries(GL_TIMESTAMP, 2, p);
  u64 fr = engine().frame;
  if (fr != frame) {   // a new frame: what the last one summed becomes the figure shown
    frame = fr;
    frameMs = 0;
  }
  for (int k = 0; k < 8; k++) {
    if (!pend[k] || fr < issued[k] + 3) continue;
    GLint avail = 0;
    glGetQueryObjectiv(q[k][1], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) continue;
    GLuint64 a = 0, b = 0;
    glGetQueryObjectui64v(q[k][0], GL_QUERY_RESULT, &a);
    glGetQueryObjectui64v(q[k][1], GL_QUERY_RESULT, &b);
    double v = (b - a) / 1e6;
    ms = ms * 0.85 + v * 0.15;
    recent[nRecent++ % 64] = v;
    minMs = 1e9;
    for (int r = 0; r < std::min(nRecent, 64); r++) minMs = std::min(minMs, recent[r]);
    pend[k] = false;
  }
  active = !pend[i];
  if (active) glQueryCounter(q[i][0], GL_TIMESTAMP);
}
void GpuTimer::end() {
  if (!active) return;
  glQueryCounter(q[i][1], GL_TIMESTAMP);
  pend[i] = true;
  issued[i] = engine().frame;
  i = (i + 1) % 8;
  active = false;
  frameMs += ms;
}
void GpuTimer::destroy() {
  if (q[0][0])
    for (auto& p : q) glDeleteQueries(2, p);
  *this = GpuTimer{};
}

// ---- shaders ----------------------------------------------------------------------------------------------------------
Shader* vfxShader(const char* name, const char* defs) {
  auto& g = vfxG();
  for (Shader* s : g.shaders)
    if (s->name == name && s->defs == defs) return s;
  Shader* s = new Shader(name, defs);
  std::string log;
  if (!compileShader(*s, log)) KERR("%s", log.c_str());
  g.shaders.push_back(s);
  return s;
}
// every VFX program, compiled at start-up with the renderer's (addShaderSet): a broken one shows in the count and in
// Problems before it is first used
static const int kVfxSetReg = (addShaderSet([](std::vector<Shader*>& out) {
  static const char* const list[][2] = {
      {"clouds_comp", ""}, {"clouds_march", ""}, {"clouds_noise", "DETAIL"}, {"clouds_noise", "SHAPE"}, {"clouds_resolve", ""},
      {"vfx_blit", ""}, {"vfx_decal", ""}, {"vfx_lightning", ""}, {"vfx_particles", ""}, {"vfx_particles", "VELOCITY"},
      {"vfx_particles_sim", "EMIT"}, {"vfx_particles_sim", "FINISH"}, {"vfx_particles_sim", "KEYS"}, {"vfx_particles_sim", "KICK"},
      {"vfx_particles_sim", "PREFIX"}, {"vfx_particles_sim", "SCATTER"}, {"vfx_particles_sim", "SIM"},
      {"vfx_particles_sim", "SUBEMIT"}, {"vfx_particles_sim", "SUBKICK"}, {"vfx_surface", ""}, {"vfx_textures", ""},
      {"vfx_textures", "CURL"}, {"vfx_trail", ""}, {"vfx_weather", ""}};
  for (auto& e : list) out.push_back(vfxShader(e[0], e[1]));
}), 0);
static bool generateBuiltins();
static void pollShaders() {
  auto& g = vfxG();
  double t = nowSeconds();
  if (t < g.nextPoll) return;
  g.nextPoll = t + 0.3;
  for (Shader* s : g.shaders)
    for (size_t i = 0; i < s->files.size(); i++)
      if (fileMTime(s->files[i]) != s->mtimes[i]) {
        std::string log;
        if (compileShader(*s, log)) {
          KLOG("shader %s%s%s reloaded", s->name.c_str(), s->defs.empty() ? "" : ":", s->defs.c_str());
          if (s->name == "vfx_textures" && g.texArray) generateBuiltins();
        } else KERR("%s", log.c_str());
        break;
      }
}

// ---- the texture array ----------------------------------------------------------------------------------------------
struct BuiltinTex { const char* name; int kind, cols, rows; };
static const BuiltinTex kBuiltins[] = {
    {"soft", 0, 1, 1},   {"smoke", 1, 2, 2},  {"fire", 2, 8, 8},    {"spark", 3, 1, 1},  {"star", 4, 1, 1},     {"ring", 5, 1, 1},
    {"splash", 6, 4, 4}, {"snow", 7, 1, 1},   {"debris", 8, 2, 2},  {"flare", 9, 1, 1},  {"scorch", 10, 1, 1},  {"blood", 11, 2, 2},
    {"paint", 12, 2, 2}, {"dirt", 13, 1, 1},  {"crack", 14, 1, 1},  {"bullet", 15, 1, 1}};

std::vector<std::string> vfxTextureNames() {
  std::vector<std::string> v;
  for (auto& b : kBuiltins) v.push_back(b.name);
  return v;
}

// draw every built-in texture into its layer (again when vfx_textures.glsl is saved: they hot-reload too)
static bool generateBuiltins() {
  auto& g = vfxG();
  Shader* gen = vfxShader("vfx_textures");
  Shader* curl = vfxShader("vfx_textures", "CURL");
  if (!gen->prog || !curl->prog) return false;
  glUseProgram(gen->prog);
  glBindImageTexture(0, g.texArray, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
  gen->set("uSize", VFX_TEX_SIZE);
  int layer = 0;
  for (auto& b : kBuiltins) {
    gen->set("uKind", b.kind);
    gen->set("uLayer", layer);
    glDispatchCompute(VFX_TEX_SIZE / 8, VFX_TEX_SIZE / 8, 1);
    g.texInfo[b.name] = vec4((float)layer, (float)b.cols, (float)b.rows, 1);
    layer++;
  }
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glGenerateTextureMipmap(g.texArray);
  glUseProgram(curl->prog);
  glBindImageTexture(0, g.curlTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
  glDispatchCompute(8, 8, 64);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
  return true;
}

static bool initTextures() {
  auto& g = vfxG();
  glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &g.texArray);
  int levels = (int)std::log2((float)VFX_TEX_SIZE) + 1;
  glTextureStorage3D(g.texArray, levels, GL_RGBA8, VFX_TEX_SIZE, VFX_TEX_SIZE, VFX_TEX_LAYERS);
  glTextureParameteri(g.texArray, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTextureParameteri(g.texArray, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(g.texArray, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(g.texArray, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTextureParameterf(g.texArray, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);
  // curl noise for turbulence: 64^3, tiles
  glCreateTextures(GL_TEXTURE_3D, 1, &g.curlTex);
  glTextureStorage3D(g.curlTex, 1, GL_RGBA16F, 64, 64, 64);
  glTextureParameteri(g.curlTex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(g.curlTex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(g.curlTex, w, GL_REPEAT);
  glCreateFramebuffers(2, g.texFbo);
  if (!generateBuiltins()) return false;
  g.nextLayer = (int)(sizeof kBuiltins / sizeof kBuiltins[0]);
  return true;
}

int vfxTextureLayer(const std::string& key, int* cols, int* rows) {
  auto& g = vfxG();
  if (!g.inited) return -1;   // (no GL yet, or a dedicated server)
  std::string k = key.empty() ? "soft" : key;
  auto it = g.texInfo.find(k);
  if (it == g.texInfo.end()) {   // an image file: load it, copy it into the next free layer when ready
    if (!fileExists(assets().resolve(k)) || g.nextLayer >= VFX_TEX_LAYERS) {
      KWARN("vfx: no texture '%s' (built-in names: soft, smoke, fire, ...; or the texture array is full)", k.c_str());
      g.texInfo[k] = g.texInfo["soft"];
      return vfxTextureLayer("soft", cols, rows);
    }
    int layer = g.nextLayer++;
    g.texInfo[k] = vec4((float)layer, 1, 1, 0);
    g.pending.push_back({k, assets().texture(k, false), layer});
    it = g.texInfo.find(k);
  }
  if (cols) *cols = (int)it->second.y;
  if (rows) *rows = (int)it->second.z;
  return it->second.w > 0.5f ? (int)it->second.x : -1;
}

// image files that finished loading: drawn into their layer (resampled to the layer's size, made linear)
static void uploadPending() {
  auto& g = vfxG();
  if (g.pending.empty()) return;
  Shader* bl = vfxShader("vfx_blit");
  bool any = false;
  for (size_t i = 0; i < g.pending.size();) {
    auto& p = g.pending[i];
    AssetState st = p.ref->state.load();
    if (st == AssetState::Loading) { i++; continue; }
    if (st == AssetState::Ready && p.ref->id && bl->prog) {
      glNamedFramebufferTextureLayer(g.texFbo[1], GL_COLOR_ATTACHMENT0, g.texArray, 0, p.layer);
      glBindFramebuffer(GL_FRAMEBUFFER, g.texFbo[1]);
      glViewport(0, 0, VFX_TEX_SIZE, VFX_TEX_SIZE);
      glDisable(GL_DEPTH_TEST);
      glDisable(GL_BLEND);
      glDisable(GL_CULL_FACE);
      glUseProgram(bl->prog);
      glBindTextureUnit(0, p.ref->id);
      glBindVertexArray(0);
      GLuint vao;
      glCreateVertexArrays(1, &vao);
      glBindVertexArray(vao);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      glDeleteVertexArrays(1, &vao);
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      g.texInfo[p.path].w = 1;
      any = true;
      KLOG("vfx: texture %s -> layer %d", p.path.c_str(), p.layer);
    } else {
      KWARN("vfx: could not load texture %s", p.path.c_str());
      g.texInfo[p.path] = g.texInfo["soft"];
    }
    g.pending.erase(g.pending.begin() + i);
  }
  if (any) glGenerateTextureMipmap(g.texArray);
}

bool vfxEnsureInit(Renderer::Impl& I) {
  auto& g = vfxG();
  if (g.inited) return true;
  if (g.failed) return false;
  g.failed = true;
  if (!initTextures()) {
    KERR("vfx: texture shaders failed; effects are off until they compile (fix and save)");
    g.failed = false;   // retried next frame (the shader may be fixed and hot-reloaded)
    return false;
  }
  g.inited = true;
  g.failed = false;
  KLOG("vfx: %d built-in textures, curl noise ready", g.nextLayer);
  return true;
}

// ---- per view -------------------------------------------------------------------------------------------------------
VfxView& vfxView(FrameCtx& f) {
  auto& g = vfxG();
  VfxView& v = g.views[f.vt];
  ViewTarget& vt = *f.vt;
  if (v.size != vt.size || !v.depthCopy) {
    if (v.depthCopy) glDeleteTextures(1, &v.depthCopy);
    if (v.particleFbo) glDeleteFramebuffers(1, &v.particleFbo);
    v.size = vt.size;
    glCreateTextures(GL_TEXTURE_2D, 1, &v.depthCopy);
    glTextureStorage2D(v.depthCopy, 1, GL_DEPTH32F_STENCIL8, vt.size.x, vt.size.y);   // (the format of the view depth it copies)
    glTextureParameteri(v.depthCopy, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(v.depthCopy, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(v.depthCopy, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(v.depthCopy, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateFramebuffers(1, &v.particleFbo);
    v.histValid = false;
  }
  // the view's HDR target may have been re-made (resize): attach the current one
  glNamedFramebufferTexture(v.particleFbo, GL_COLOR_ATTACHMENT0, vt.hdrTex, 0);
  glNamedFramebufferTexture(v.particleFbo, GL_DEPTH_ATTACHMENT, vt.depth, 0);
  if (v.lastFrame != engine().frame) {
    v.lastFrame = engine().frame;
    v.frameIndex++;
  }
  return v;
}

void vfxCopyDepth(FrameCtx& f, VfxView& v) {
  ivec2 s = f.vt->size;
  glCopyImageSubData(f.vt->depth, GL_TEXTURE_2D, 0, 0, 0, 0, v.depthCopy, GL_TEXTURE_2D, 0, 0, 0, 0, s.x, s.y, 1);
}

void vfxRestoreSceneState(FrameCtx& f) {
  glBindFramebuffer(GL_FRAMEBUFFER, f.vt->fbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_CULL_FACE);
  glCullFace(GL_BACK);
  glDisable(GL_BLEND);
}

void vfxSetLightUniforms(Shader& s, const FrameCtx& f) {
  s.set("uPlanetCenter", f.planetCenter);
  s.set("uSkyColor", f.skyColor);
  s.set("uAmbient", f.rs->ambient);
}

// ---- frames and "up" ------------------------------------------------------------------------------------------------
u32 vfxFrameOf(const Scene& sc, u32 entity) {
  for (const Entity* e = sc.get(entity); e; e = sc.get(e->parent))
    if (e->get<Body>()) return e->id;
  return 0;
}
dvec3 vfxUpAt(const Scene& sc, dvec3 p, u32 frame) {
  // the planet under p first: the weather's frame can be the system or the star (rain then fell sideways or "up"
  // wherever the camera was not on top of the planet)
  if (const Entity* pe = sc.get(sc.planetAt(p)); pe && pe->get<Body>() && !pe->get<Star>()) return glm::normalize(p - sc.world(pe).pos);
  if (const Entity* fe = sc.get(frame); fe && fe->get<Body>() && !fe->get<Star>()) return glm::normalize(p - sc.world(fe).pos);
  for (auto& [id, e] : sc.entities()) {
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) return sc.world(e.get()).rot * dvec3(0, 1, 0);
  }
  for (auto& [id, e] : sc.entities())
    if (World* w = e->get<World>(); w && glm::length2(w->gravity) > 1e-6) return -glm::normalize(dvec3(w->gravity));
  return dvec3(0, 1, 0);
}

// ---- the hooks (render.cpp) -----------------------------------------------------------------------------------------
static void smooth(double& v, double t0) { v = v * 0.9 + (nowSeconds() - t0) * 1000.0 * 0.1; }

void vfxAfterOpaque(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  auto& g = vfxG();
  if (!g.enabled || !vfxEnsureInit(I)) return;
  double c0 = nowSeconds();
  uploadPending();
  if (f.rs->wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
  VfxView& v = vfxView(f);
  // the scene's depth, copied once for everything that reads it while drawing into this view (only when needed)
  bool needDepth = particlesAny() || decalsAny() || weatherSurfacesAny() || trailsAny() || cloudsActive(f);
  if (needDepth) {
    g.tCopy.begin();
    vfxCopyDepth(f, v);
    g.tCopy.end();
  }
  if (g.simulatedFrame != engine().frame) {   // once per frame, in the first view (split-screen draws several)
    g.simulatedFrame = engine().frame;
    double s0 = nowSeconds();
    g.tSim.begin();
    particlesSimulate(I, f, v);
    g.tSim.end();
    smooth(g.cpuSimMs, s0);
    particlesReadback();
  }
  g.tOcclusion.begin();
  weatherOcclusion(I, f);
  g.tOcclusion.end();
  vfxRestoreSceneState(f);
  pbrBindFrame(I);
  // wet ground / snow cover / cloud shadows first, then decals over them (a scorch mark or a footprint made on snowy
  // ground shows on the snow; drawn the other way round the snow pass painted over every decal)
  g.tSurface.begin();
  weatherSurface(I, f, v);
  g.tSurface.end();
  vfxRestoreSceneState(f);
  pbrBindFrame(I);
  g.tDecals.begin();
  decalsDraw(I, f, v);
  g.tDecals.end();
  vfxRestoreSceneState(f);
  if (f.rs->wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
  smooth(g.cpuOpaqueMs, c0);
}

void vfxAfterPost(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  auto& g = vfxG();
  if (!g.inited || !g.enabled) return;
  double c0 = nowSeconds();
  VfxView& v = vfxView(f);
  pbrBindFrame(I);
  g.tClouds.begin();
  cloudsRender(I, f, v);
  g.tClouds.end();
  g.tParticles.begin();
  particlesDraw(I, f, v);
  g.tParticles.end();
  g.tTrails.begin();
  trailsDraw(I, f, v);
  lightningDraw(I, f, v);   // (lightning bolts: vfx_lightning.cpp)
  g.tTrails.end();
  g.tWeather.begin();
  weatherDraw(I, f, v);
  g.tWeather.end();
  // back to what post.glsl left (postRun binds its own targets next)
  glBindFramebuffer(GL_FRAMEBUFFER, f.vt->hdrFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  glBindVertexArray(I.emptyVao);
  smooth(g.cpuPostMs, c0);
}

static void shutdownAll() {
  auto& g = vfxG();
  particlesShutdown();
  weatherShutdown();
  cloudsShutdown();
  decalsShutdown();
  trailsShutdown();
  lightningShutdown();
  if (engine().server) return;
  for (auto& [vt, v] : g.views) {
    GLuint t[] = {v.depthCopy, v.cloudRaw, v.cloudRawD, v.cloudHist[0], v.cloudHist[1], v.cloudHistD[0], v.cloudHistD[1]};
    glDeleteTextures(7, t);
    glDeleteFramebuffers(1, &v.particleFbo);
  }
  g.views.clear();
  if (g.texArray) glDeleteTextures(1, &g.texArray);
  if (g.curlTex) glDeleteTextures(1, &g.curlTex);
  if (g.texFbo[0]) glDeleteFramebuffers(2, g.texFbo);
  for (GpuTimer* t : {&g.tSim, &g.tParticles, &g.tClouds, &g.tWeather, &g.tDecals, &g.tSurface, &g.tOcclusion, &g.tCopy, &g.tTrails}) t->destroy();
  for (Shader* s : g.shaders) {
    if (s->prog) glDeleteProgram(s->prog);
    delete s;
  }
  g.shaders.clear();
  g.texInfo.clear();
  g.pending.clear();
  g.inited = false;
}

void registerVfx() {
  particlesRegister();
  weatherRegister();
  cloudsRegister();
  decalsRegister();
  trailsRegister();
  lightningRegister();
  vfxEditorRegister();
  engine().addUpdateHook([](double dt) {
    double c0 = nowSeconds();
    if (vfxG().inited) pollShaders();
    weatherUpdate(dt);
    particlesUpdate(dt);
    trailsUpdate();
    smooth(vfxG().cpuUpdateMs, c0);
  });
  engine().addShutdownHook(shutdownAll);
}

}  // namespace kosmos
