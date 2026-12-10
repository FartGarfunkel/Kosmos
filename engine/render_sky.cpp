// render_sky.cpp: the sky as a light source and the LUT atmosphere (render_lighting.h).
//
// LUT atmosphere (Hillaire 2020, ported from Wicked Engine: shaders/atmosphere.glsl, sky_lut.glsl). For the planet the
// camera is on or near (a flat world's virtual Earth-sized planet too) four tables are built on the GPU:
//   transmittance 256x64 and multiple scattering 32x32   when the atmosphere's parameters change;
//   sky view 192x108 and aerial perspective 32x32x32     every frame (they follow the camera and the sun).
// post.glsl draws that planet's sky from the sky view and the haze over the ground, the sea, clouds and particles from
// the aerial-perspective volume (ray marching per pixel only from space or past the volume's range). Far planets keep
// the analytic single-scattering model, which uses the same density model (scale heights 20 % / 6 % of the shell), so
// the two agree.
//
// Sky light (IBL): the sky round the camera is drawn into a small cubemap by post.glsl itself (variant CAPTURE: no
// geometry, no sun disc, the planet's sunlit ground below the horizon) whenever the sun turns or the camera moves far
// enough, then prefiltered for GGX reflections (ibl.glsl PREFILTER) and projected onto 9 spherical harmonics (ibl.glsl
// SH) for diffuse light. Lit shaders read both through shaders/skylight.glsl. With the sky light off the CPU writes the
// old hemisphere ambient into the same harmonics.
#include <stb_image.h>
#include <tinyexr.h>

#include <algorithm>

#include "assets.h"
#include "render_lighting.h"
#include "render_water.h"

namespace kosmos {
bool skyCubemapToEquirect(const std::string& file, int& w, int& h, std::vector<float>& rgba, std::string& err);   // (polishA) sky_ldr.cpp

// ---- pass timers ------------------------------------------------------------------------------------------------------
std::vector<PassTimer*>& passTimers() {
  static std::vector<PassTimer*> v;
  return v;
}
void PassTimer::begin() {
  if (!q[0][0]) {
    for (auto& p : q) glCreateQueries(GL_TIMESTAMP, 2, p);
    passTimers().push_back(this);
  }
  // pairs issued at least two uses ago (asking about the newest can flush the pipeline on some drivers)
  for (int d = 2; d <= 4; d++) {
    int k = (i + 4 - d) % 4;
    if (!pend[k]) continue;
    GLint avail = 0;
    glGetQueryObjectiv(q[k][1], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) continue;
    GLuint64 a = 0, b = 0;
    glGetQueryObjectui64v(q[k][0], GL_QUERY_RESULT, &a);
    glGetQueryObjectui64v(q[k][1], GL_QUERY_RESULT, &b);
    lastMs = b > a ? (b - a) / 1e6 : 0.0;
    ms = ms <= 0 ? lastMs : ms * 0.9 + lastMs * 0.1;
    pend[k] = false;
  }
  active = !pend[i];
  if (active) glQueryCounter(q[i][0], GL_TIMESTAMP);
}
void PassTimer::end() {
  if (!active) return;
  glQueryCounter(q[i][1], GL_TIMESTAMP);
  pend[i] = true;
  i = (i + 1) % 4;
  active = false;
}
void PassTimer::destroy() {
  if (q[0][0])
    for (auto& p : q) glDeleteQueries(2, p);
  auto& v = passTimers();
  v.erase(std::remove(v.begin(), v.end(), this), v.end());
  const char* n = name;
  *this = PassTimer{};
  name = n;
}

namespace {

constexpr double FLAT_R = 6360000.0;   // post.glsl: the flat sky's virtual planet

struct AtmoUbo {   // std140, shaders/atmosphere.glsl AtmoParams
  vec4 radii, rayleigh, mie, mieExt, ozone, ground, sun, sunDir, cam, tan;
  mat4 camRot;
};
static_assert(sizeof(AtmoUbo) == 16 * 10 + 64);
struct SkyUbo {    // std140, shaders/skylight.glsl SkyLight (the SH part is written by ibl.glsl SH)
  vec4 sh[9];
  vec4 params;     // x specular mips - 1, y scale, z specular valid, w unused
  vec4 floor;      // rgb night floor, w AO applied later
};

struct SkyView {
  GLuint trans = 0, multi = 0, skyview = 0, aerial = 0, atmoUbo = 0, skyUbo = 0;
  u64 lutKey = 0;               // parameters the transmittance / multiple-scattering tables were built for
  GLuint capture = 0, spec = 0, fbo[6] = {};
  int res = 0, levels = 0;
  bool iblValid = false;
  vec3 lastSun{0};
  dvec3 lastCam{0};
  double lastTime = -1e9;
  u64 lastPlanet = ~0ull;
  bool lastLut = false;
  u64 lastHdri = 0;
  // this frame
  bool lut = false;
  const PlanetDraw* pd = nullptr;
  AtmoUbo atmo{};
};

struct SkyState {
  Shader lTrans{"sky_lut", "TRANSMITTANCE"}, lMulti{"sky_lut", "MULTISCAT"}, lView{"sky_lut", "SKYVIEW"}, lAerial{"sky_lut", "AERIAL"};
  Shader capture{"post", "CAPTURE"}, prefilter{"ibl", "PREFILTER"}, sh{"ibl", "SH"};
  GLuint black = 0, zeroDepth = 0;
  std::unordered_map<const ViewTarget*, SkyView> views;
  SkyView* cur = nullptr;
  PassTimer tLut{"sky LUTs (view + aerial)"}, tLutStatic{"sky LUTs (transmittance + multi)"}, tCapture{"sky light capture"},
      tFilter{"sky light filter"};
  int captures = 0;
  // the HDRI sky (Look.hdri): loaded on a worker, uploaded with mips; key: what the sky light was captured with
  std::string hdriPath;
  GLuint hdriTex = 0;
  ivec2 hdriSize{0};
  bool hdriLoading = false;
  u64 hdriKey = 0;
  int hdriLoads = 0;
};
SkyState* gS = nullptr;

// ---- HDRI skies -------------------------------------------------------------------------------------------------------
// An equirectangular picture (.hdr through stb_image, .exr through tinyexr) round the world's "up": post.glsl shows it
// where nothing else is (variant CAPTURE: the sky light is captured from it, so it lights everything)
struct HdriImage {
  std::string path, error;
  int w = 0, h = 0;
  std::vector<float> rgba;
};
void hdriRequest(const std::string& path) {
  auto& S = *gS;
  if (S.hdriPath == path) return;
  S.hdriPath = path;
  if (path.empty()) {
    if (S.hdriTex) glDeleteTextures(1, &S.hdriTex);
    S.hdriTex = 0;
    return;
  }
  S.hdriLoading = true;
  std::string file = assets().resolve(path);
  jobs().submit([path, file] {
    auto img = std::make_shared<HdriImage>();
    img->path = path;
    if (skyCubemapToEquirect(file, img->w, img->h, img->rgba, img->error)) {   // (polishA) LDR cubemaps (sky_ldr.cpp)
    } else if (file.size() > 4 && file.compare(file.size() - 4, 4, ".exr") == 0) {
      float* px = nullptr;
      const char* err = nullptr;
      if (LoadEXR(&px, &img->w, &img->h, file.c_str(), &err) == TINYEXR_SUCCESS) {
        img->rgba.assign(px, px + (size_t)img->w * img->h * 4);
        free(px);
      } else {
        img->error = err ? err : "cannot read";
        if (err) FreeEXRErrorMessage(err);
      }
    } else {
      int c = 0;
      float* px = stbi_loadf(file.c_str(), &img->w, &img->h, &c, 4);
      if (px) {
        img->rgba.assign(px, px + (size_t)img->w * img->h * 4);
        stbi_image_free(px);
      } else img->error = stbi_failure_reason() ? stbi_failure_reason() : "cannot read";
    }
    jobs().runOnMain([img] {
      if (!gS || gS->hdriPath != img->path) return;   // (another one asked for since)
      auto& S = *gS;
      S.hdriLoading = false;
      if (!img->error.empty() || img->w <= 0) {
        KERR("HDRI sky %s: %s", img->path.c_str(), img->error.c_str());
        return;
      }
      if (S.hdriTex) glDeleteTextures(1, &S.hdriTex);
      glCreateTextures(GL_TEXTURE_2D, 1, &S.hdriTex);
      int levels = 1 + (int)std::floor(std::log2((float)std::max(img->w, img->h)));
      glTextureStorage2D(S.hdriTex, levels, GL_RGBA16F, img->w, img->h);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      for (auto& v : img->rgba) v = std::min(v, 60000.0f);   // (half floats)
      glTextureSubImage2D(S.hdriTex, 0, 0, 0, img->w, img->h, GL_RGBA, GL_FLOAT, img->rgba.data());
      glGenerateTextureMipmap(S.hdriTex);
      glTextureParameteri(S.hdriTex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTextureParameteri(S.hdriTex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTextureParameteri(S.hdriTex, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTextureParameteri(S.hdriTex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      S.hdriSize = ivec2(img->w, img->h);
      S.hdriLoads++;
      KLOG("HDRI sky %s: %dx%d", img->path.c_str(), img->w, img->h);
    });
  }, 1);
}

GLuint makeTex2D(GLenum fmt, int w, int h) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, fmt, w, h);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}

void ensureView(SkyView& v) {
  if (v.trans) return;
  v.trans = makeTex2D(GL_RGBA16F, 256, 64);
  v.multi = makeTex2D(GL_RGBA16F, 32, 32);
  v.skyview = makeTex2D(GL_RGBA16F, 192, 108);
  glTextureParameteri(v.skyview, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
  glCreateTextures(GL_TEXTURE_3D, 1, &v.aerial);
  glTextureStorage3D(v.aerial, 1, GL_RGBA16F, 32, 32, 32);
  glTextureParameteri(v.aerial, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(v.aerial, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(v.aerial, w, GL_CLAMP_TO_EDGE);
  glCreateBuffers(1, &v.atmoUbo);
  glNamedBufferStorage(v.atmoUbo, sizeof(AtmoUbo), nullptr, GL_DYNAMIC_STORAGE_BIT);
  glCreateBuffers(1, &v.skyUbo);
  SkyUbo z{};
  glNamedBufferStorage(v.skyUbo, sizeof(SkyUbo), &z, GL_DYNAMIC_STORAGE_BIT);
}

void ensureCapture(SkyView& v, int res) {
  if (v.capture && v.res == res) return;
  if (v.capture) {
    GLuint t[2] = {v.capture, v.spec};
    glDeleteTextures(2, t);
    glDeleteFramebuffers(6, v.fbo);
  }
  v.res = res;
  v.levels = std::max(1, (int)std::log2((float)res) - 1);   // down to 4x4
  for (GLuint* t : {&v.capture, &v.spec}) {
    glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, t);
    glTextureStorage2D(*t, t == &v.capture ? (int)std::log2((float)res) + 1 : v.levels, GL_RGBA16F, res, res);
    glTextureParameteri(*t, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(*t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(*t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(*t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glCreateFramebuffers(6, v.fbo);
  for (int f = 0; f < 6; f++) glNamedFramebufferTextureLayer(v.fbo[f], GL_COLOR_ATTACHMENT0, v.capture, 0, f);
  v.iblValid = false;
}

// a cube face's direction for (s, t) in -1..1 (the GL cubemap convention; ibl.glsl faceDir)
vec3 faceDir(int face, float s, float t) {
  switch (face) {
    case 0: return vec3(1, -t, -s);
    case 1: return vec3(-1, -t, s);
    case 2: return vec3(s, 1, t);
    case 3: return vec3(s, -1, -t);
    case 4: return vec3(s, -t, 1);
    default: return vec3(-s, -t, -1);
  }
}
// post.glsl's camera for a face: rd = rot * (ndc.x, ndc.y, -1) must be faceDir(face, ndc.x, ndc.y)
mat3 faceRot(int face) {
  vec3 c = faceDir(face, 0, 0);
  return mat3(faceDir(face, 1, 0) - c, faceDir(face, 0, 1) - c, -c);
}

// the camera's height over the planet's surface and its position relative to the centre (world axes, metres)
struct AtmoGeom {
  double R = 0, Ra = 0;
  dvec3 camRel{0};
};
bool atmoGeom(const PlanetDraw& pd, const Camera& cam, AtmoGeom& g) {
  if (!pd.atmosphere || pd.gasGiant) return false;
  if (pd.flat) {
    dvec3 up = pd.terrainRot * dvec3(0, 1, 0);
    double h = glm::dot(cam.pos - pd.terrainPos, up);
    g.R = FLAT_R;
    g.Ra = FLAT_R + pd.atmoRadius;
    g.camRel = up * (FLAT_R + h);
  } else {
    g.R = pd.radius;
    g.Ra = pd.atmoRadius;
    g.camRel = cam.pos - pd.center;
  }
  return g.Ra > g.R + 1.0;
}

vec3 groundAlbedo(const PlanetDraw& pd) {
  vec3 a = pd.terrain ? (pd.palette[0] * 0.4f + pd.palette[1] * 0.3f + pd.palette[2] * 0.3f) : vec3(0.3f);
  if (pd.ocean) a = glm::mix(a, pd.waterColor + vec3(0.03f), 0.4f);
  return glm::clamp(a, vec3(0.03f), vec3(0.6f));
}

void fillAtmo(FrameCtx& f, SkyView& v, const AtmoGeom& g) {
  const PlanetDraw& pd = *v.pd;
  const Camera& cam = *f.cam;
  AtmoUbo& u = v.atmo;
  double unit = (g.Ra - g.R) / 100.0;
  float R = (float)(g.R / unit), Ra = (float)(g.Ra / unit);
  float dens = pd.atmoDensity;
  // Kosmos's density model (post.glsl atmosphere()): vertical optical depth rayleigh * 0.2 * density, Mie 0.03 * mie
  vec3 betaR = pd.rayleigh * 0.2f * dens / 20.0f;
  float betaM = 0.03f * pd.mie * dens / 6.0f;
  u.radii = vec4(R, Ra, (float)unit, 1);
  u.rayleigh = vec4(betaR, -1.0f / 20.0f);
  u.mie = vec4(vec3(betaM), -1.0f / 6.0f);
  u.mieExt = vec4(vec3(betaM * 1.1f), 0.76f);
  u.ozone = vec4(vec3(0.000650f, 0.001881f, 0.000085f) * dens * 0.8f, 0);   // Earth's ozone, by the shell's hundredths
  double h = glm::length(g.camRel) / unit;
  double hor = std::sqrt(std::max(h * h - (double)R * R, 0.0)) + std::sqrt((double)Ra * Ra - (double)R * R);
  u.ground = vec4(groundAlbedo(pd), (float)std::clamp(hor, 20.0, 256.0));
  vec3 sunL = f.hasSun ? f.sunStar.color * f.sunStar.intensity : vec3(0);
  double sd = glm::distance(f.sunStar.center, cam.pos);
  float sunCos = f.hasSun && sd > 0 ? (float)std::cos(std::asin(std::min(1.0, f.sunStar.radius / sd))) : 0.9999f;
  u.sun = vec4(sunL, sunCos);
  u.sunDir = vec4(f.sunDir, 1);
  vec3 camU = vec3(g.camRel / unit);
  u.cam = vec4(camU, (float)std::max(h, (double)R + 0.02));
  float th = std::tan(cam.fovY * 0.5f);
  u.tan = vec4(th * f.aspect, th, 0, 0);
  u.camRot = mat4(mat3(glm::mat3_cast(cam.rot)));
  u.camRot[3] = vec4(h < Ra ? 1.0f : 0.0f, 0, 0, 1);
}

u64 lutKey(const AtmoUbo& u) {
  const float* p = &u.radii.x;
  u64 k = 0x51ed;
  for (int i = 0; i < 24; i++) k = hashCombine(k, (u64)(i64)std::llround(p[i] * 1e6));   // radii .. ground rgb
  return k;
}

void dispatchLut(Shader& s, GLuint tex, ivec3 groups, bool layered = false) {
  glUseProgram(s.prog);
  glBindImageTexture(0, tex, 0, layered ? GL_TRUE : GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
  glDispatchCompute(groups.x, groups.y, groups.z);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
}

// the old hemisphere ambient as SH (the sky light off, or nothing captured yet)
void legacySH(const FrameCtx& f, SkyUbo& u) {
  vec3 up = glm::length(f.planetCenter) > 0 ? glm::normalize(-f.planetCenter) : vec3(0, 1, 0);
  float sunUp = glm::dot(up, f.sunDir);
  float day = 0.08f + 0.92f * glm::smoothstep(-0.25f, 0.2f, sunUp);
  vec3 k = f.skyColor * day * 6.0f;
  u.sh[0] = vec4(k * 0.55f / 0.282095f, 0);
  vec3 k1 = k * 0.45f / 0.488603f;
  u.sh[1] = vec4(k1 * up.y, 0);
  u.sh[2] = vec4(k1 * up.z, 0);
  u.sh[3] = vec4(k1 * up.x, 0);
  for (int i = 4; i < 9; i++) u.sh[i] = vec4(0);
}

}  // namespace

void skyInit(Renderer::Impl& I) {
  gS = new SkyState();
  auto& S = *gS;
  for (Shader* s : {&S.lTrans, &S.lMulti, &S.lView, &S.lAerial, &S.capture, &S.prefilter, &S.sh}) I.extraShaders.push_back(s);
  glCreateTextures(GL_TEXTURE_2D, 1, &S.black);
  glTextureStorage2D(S.black, 1, GL_RGBA16F, 1, 1);
  float z[4] = {0, 0, 0, 1};
  glClearTexImage(S.black, 0, GL_RGBA, GL_FLOAT, z);
  glCreateTextures(GL_TEXTURE_2D, 1, &S.zeroDepth);
  glTextureStorage2D(S.zeroDepth, 1, GL_DEPTH_COMPONENT32F, 1, 1);
  float zd = 0;
  glClearTexImage(S.zeroDepth, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &zd);
}

void skyShutdown(Renderer::Impl& I) {
  if (!gS) return;
  auto& S = *gS;
  for (auto& [vt, v] : S.views) {
    GLuint t[] = {v.trans, v.multi, v.skyview, v.aerial, v.capture, v.spec};
    glDeleteTextures(6, t);
    GLuint b[] = {v.atmoUbo, v.skyUbo};
    glDeleteBuffers(2, b);
    if (v.fbo[0]) glDeleteFramebuffers(6, v.fbo);
  }
  GLuint t[] = {S.black, S.zeroDepth};
  glDeleteTextures(2, t);
  for (PassTimer* p : {&S.tLut, &S.tLutStatic, &S.tCapture, &S.tFilter}) p->destroy();
  if (S.hdriTex) glDeleteTextures(1, &S.hdriTex);
  auto& ex = I.extraShaders;
  for (Shader* s : {&S.lTrans, &S.lMulti, &S.lView, &S.lAerial, &S.capture, &S.prefilter, &S.sh}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gS;
  gS = nullptr;
}

void skyBindLit() {
  if (!gS || !gS->cur) return;
  glBindBufferBase(GL_UNIFORM_BUFFER, 2, gS->cur->skyUbo);
  if (gS->cur->spec) glBindTextureUnit(12, gS->cur->spec);
}

bool skyLutActive(const FrameCtx& f) {
  (void)f;
  return gS && gS->cur && gS->cur->lut;
}

bool skyCameraInAir(const FrameCtx& f) { return skyLutActive(f) && gS->cur->atmo.camRot[3].x > 0.5f; }

// the sun's light through the air to the camera: the transmittance LUT's value is on the GPU, so use the analytic
// optical depth of the same density model (good enough for a flare's tint)
vec3 skySunAtCamera(const FrameCtx& f) {
  if (!f.hasSun) return vec3(0);
  vec3 c = f.sunStar.color;
  if (!skyLutActive(f)) return c;
  const AtmoUbo& u = gS->cur->atmo;
  vec3 camU = vec3(u.cam);
  float h = glm::length(camU);
  float mu = glm::dot(camU / h, f.sunDir);
  float alt = std::max(h - u.radii.x, 0.0f);
  float airmass = 1.0f / std::max(mu + 0.15f * std::pow(std::max(93.885f - glm::degrees(std::acos(std::clamp(mu, -1.0f, 1.0f))), 0.1f), -1.253f), 0.03f);
  vec3 tau = (vec3(u.rayleigh) * 20.0f * std::exp(-alt / 20.0f) + vec3(u.mieExt) * 6.0f * std::exp(-alt / 6.0f)) * std::min(airmass, 40.0f);
  return c * glm::exp(-tau);
}

void skySetEffectUniforms(Shader& s, const FrameCtx& f) {
  bool on = skyLutActive(f) && gS->cur->atmo.camRot[3].x > 0.5f;
  s.set("uApOn", on ? 1 : 0);
}

void skyPostUniforms(Renderer::Impl& I, const FrameCtx& f, Shader& Pp) {
  (void)I;
  const Camera& cam = *f.cam;
  const FrameScene& sc = *f.sc;
  const RenderSettings& rs = *f.rs;
  const StarDraw* sun = f.hasSun ? &f.sunStar : nullptr;
  vec3 sunCol = sun ? sun->color * sun->intensity : vec3(0);
  Pp.set("uExposure", rs.exposure);
  Pp.set("uHdrOut", 1);
  // 1: the procedural star dust, 2: its galaxy band too (when the baked backdrop is not there, render_space.cpp)
  Pp.set("uStars", rs.stars ? (spaceBackdropOn(f) ? 1 : 3) : 0);
  Pp.set("uAtmos", rs.atmosphere ? 1 : 0);
  Pp.set("uTime", (float)std::fmod(sc.time, 10000.0));
  Pp.set("uSunPos", sun ? vec3(sun->center - cam.pos) : vec3(0, 1e9f, 0));
  Pp.set("uSunRadius", sun ? (float)sun->radius : 1.0f);
  Pp.set("uSunColor", sunCol);
  // planets far to near (the shader composites in this order), at most 8
  std::vector<const PlanetDraw*> pl;
  for (auto& p : sc.planets) pl.push_back(&p);
  std::sort(pl.begin(), pl.end(), [&](auto a, auto b) { return glm::distance2(a->center, cam.pos) < glm::distance2(b->center, cam.pos); });
  if (pl.size() > 8) pl.resize(8);
  std::reverse(pl.begin(), pl.end());
  vec4 A[8], B[8], Ry[8], W[8], G[8];
  mat3 Rot[8];
  int lutIndex = -1, waterIndex = -1;
  const SkyView* v = gS ? gS->cur : nullptr;
  for (size_t i = 0; i < pl.size(); i++) {
    const PlanetDraw& p = *pl[i];
    if (p.flat) {   // see post.glsl: origin, atmosphere height, sea level, kind 2
      A[i] = vec4(vec3(flatAnchor(p, cam.pos) - cam.pos), 0.0f);
      B[i] = vec4(p.atmosphere ? (float)p.atmoRadius : 0.f, (float)(p.seaRadius), 2.0f, p.atmoDensity);
      Rot[i] = mat3(glm::mat3_cast(p.terrainRot));
    } else {
      A[i] = vec4(vec3(p.center - cam.pos), (float)p.radius);
      B[i] = vec4(p.atmosphere ? (float)p.atmoRadius : 0.f, p.ocean ? (float)p.seaRadius : 0.f, p.gasGiant ? 1.f : 0.f, p.atmoDensity);
      Rot[i] = mat3(glm::mat3_cast(p.rot));
    }
    Ry[i] = vec4(p.rayleigh, p.mie);
    W[i] = vec4(p.waterColor, p.ocean ? 1.f : 0.f);
    G[i] = vec4(groundAlbedo(p), p.terrain ? 1.f : 0.f);
    if (v && v->lut && v->pd == &p) lutIndex = (int)i;
    if (&p == waterSeaPlanet()) waterIndex = (int)i;
  }
  Pp.set("uPlanetCount", (int)pl.size());
  Pp.set("uLutPlanet", lutIndex);
  Pp.set("uWaterPlanet", waterIndex);   // its sea has the FFT waves and a near-field mesh (render_water.cpp)
  vec4 fog(0);
  vec3 fogUp(0, 1, 0);
  if (!lookFog(f, fog, fogUp)) fog = vec4(0);
  Pp.set("uFog", fog);
  Pp.set("uFogUp", fogUp);
  // (polishB) how far under the ground the camera is (a cave, a dig): no sunlit haze on what it sees there, with or
  // without the GI (post.glsl). The terrain's own field, along "up"; again when the camera moved or now and then.
  {
    static dvec3 lastPos(1e300);
    static u64 lastEnt = ~0ull, lastFrame = 0;
    static float under = 0;
    static u64 frames = 0;
    frames++;
    const PlanetDraw* pd = f.near;
    if (!pd || !pd->terrain) under = 0, lastEnt = ~0ull;
    else if (pd->entity != lastEnt || glm::distance(lastPos, cam.pos) > 0.25 || frames - lastFrame > 30) {
      dvec3 local = glm::inverse(pd->terrainRot) * (cam.pos - pd->terrainPos);
      dvec3 g = pd->terrain->groundBelow(local);
      double depth = pd->flat ? g.y - local.y : glm::length(g) - glm::length(local);
      under = (float)glm::smoothstep(1.0, 5.0, depth);
      lastPos = cam.pos, lastEnt = pd->entity, lastFrame = frames;
    }
    Pp.set("uUnderground", under);
  }
  // the HDRI sky: round the world's up at the camera, turned by its rotation
  std::string hp;
  float hInt = 1, hRot = 0;
  bool hBg = true;
  bool hdri = lookHdri(f, hp, hInt, hRot, hBg);
  if (gS) hdriRequest(hdri ? hp : std::string());
  int hMode = hdri && gS && gS->hdriTex ? (hBg ? 2 : 1) : 0;
  Pp.set("uHdri", hMode);
  if (hMode) {
    vec3 up(0, 1, 0), ref(0, 0, 1);
    if (f.near && f.near->flat) up = vec3(f.near->terrainRot * dvec3(0, 1, 0)), ref = vec3(f.near->terrainRot * dvec3(0, 0, 1));
    else if (f.near) up = vec3(glm::normalize(cam.pos - f.near->center)), ref = vec3(f.near->rot * dvec3(0, 1, 0));
    vec3 X = glm::cross(up, ref);
    if (glm::length2(X) < 1e-6f) X = glm::cross(up, std::abs(up.x) < 0.9f ? vec3(1, 0, 0) : vec3(0, 0, 1));
    X = glm::normalize(X);
    vec3 Z = glm::cross(X, up);
    float a = glm::radians(hRot);
    vec3 Xr = X * std::cos(a) + Z * std::sin(a), Zr = glm::cross(Xr, up);
    Pp.set("uHdriRot", mat3(Xr, up, Zr));
    // (the sky light's capture reads the mip whose texels match its own)
    float capLod = std::max(0.0f, std::log2((float)gS->hdriSize.x / (4.0f * std::max(16, rs.skyLightRes))));
    Pp.set("uHdriParams", vec2(hInt, capLod));
    glBindTextureUnit(16, gS->hdriTex);
  }
  if (!pl.empty()) {
    GLsizei n = (GLsizei)pl.size();
    glProgramUniform4fv(Pp.prog, Pp.loc("uPlanet"), n, &A[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uPlanetB"), n, &B[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uRayleigh"), n, &Ry[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uWater"), n, &W[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uGround"), n, &G[0].x);
    glProgramUniformMatrix3fv(Pp.prog, Pp.loc("uPlanetRot"), n, GL_FALSE, &Rot[0][0][0]);
  }
}

void skyPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)st;
  if (!gS) return;
  auto& S = *gS;
  const RenderSettings& rs = *f.rs;
  const Camera& cam = *f.cam;
  SkyView& v = S.views[f.vt];
  S.cur = &v;
  ensureView(v);

  // 1. the LUT atmosphere: the planet under (or nearest) the camera, while the camera is within a few radii of its air
  v.lut = false;
  v.pd = nullptr;
  AtmoGeom g;
  bool progs = S.lTrans.prog && S.lMulti.prog && S.lView.prog && S.lAerial.prog;
  if (rs.lutAtmosphere && rs.atmosphere && progs && f.near && atmoGeom(*f.near, cam, g) && glm::length(g.camRel) < g.Ra * 6.0) {
    v.pd = f.near;
    v.lut = true;
    fillAtmo(f, v, g);
  } else {
    v.atmo = AtmoUbo{};
  }
  glNamedBufferSubData(v.atmoUbo, 0, sizeof(AtmoUbo), &v.atmo);
  glBindBufferBase(GL_UNIFORM_BUFFER, 3, v.atmoUbo);
  glBindTextureUnit(14, v.trans);
  glBindTextureUnit(11, v.multi);
  glBindTextureUnit(15, v.skyview);
  glBindTextureUnit(13, v.aerial);
  if (v.lut) {
    u64 key = lutKey(v.atmo);
    if (key != v.lutKey) {   // the atmosphere changed (or is new): its fixed tables
      S.tLutStatic.begin();
      dispatchLut(S.lTrans, v.trans, ivec3(256 / 8, 64 / 8, 1));
      dispatchLut(S.lMulti, v.multi, ivec3(32, 32, 1));
      S.tLutStatic.end();
      v.lutKey = key;
    }
    S.tLut.begin();
    dispatchLut(S.lView, v.skyview, ivec3((192 + 7) / 8, (108 + 7) / 8, 1));
    dispatchLut(S.lAerial, v.aerial, ivec3(4, 4, 8), true);
    S.tLut.end();
  }

  // 2. the sky light
  SkyUbo su{};
  float scale = rs.ambient / 0.12f;
  bool ibl = rs.skyLight && S.capture.prog && S.prefilter.prog && S.sh.prog;
  if (ibl) {
    int res = std::clamp(rs.skyLightRes, 32, 512);
    ensureCapture(v, res);
    // recapture when the sun turned, the camera moved for (relative to its height), the world changed, or now and then
    double alt = 10;
    if (f.near) alt = f.near->flat ? std::abs(glm::dot(cam.pos - f.near->terrainPos, f.near->terrainRot * dvec3(0, 1, 0)))
                                   : std::max(0.0, glm::distance(cam.pos, f.near->center) - f.near->radius);
    double now = nowSeconds();
    u64 hk = 0;   // (the HDRI sky changed: recapture)
    {
      std::string hp;
      float hi = 1, hr = 0;
      bool hb = true;
      if (lookHdri(f, hp, hi, hr, hb)) hk = hashCombine(std::hash<std::string>()(hp), (u64)(hi * 1000) ^ (u64)(i64)(hr * 100) << 20 ^ (u64)S.hdriLoads << 40);
    }
    bool due = v.lastHdri != hk || !v.iblValid || glm::dot(v.lastSun, f.sunDir) < std::cos(glm::radians(0.25f)) ||
               glm::distance(v.lastCam, cam.pos) > std::max(4.0, alt * 0.05) || v.lastPlanet != (f.near ? f.near->entity : 0) ||
               v.lastLut != v.lut || now - v.lastTime > 1.5;
    if (due && S.capture.prog) {
      S.tCapture.begin();
      Shader& C = S.capture;
      glUseProgram(C.prog);
      skyPostUniforms(I, f, C);
      C.set("uTan", vec2(1.0f));
      C.set("uNear", cam.nearZ);
      glBindTextureUnit(0, S.black);
      glBindTextureUnit(1, S.zeroDepth);
      glBindBufferBase(GL_UNIFORM_BUFFER, 2, v.skyUbo);   // (the ground below the horizon reads last capture's light)
      glDisable(GL_DEPTH_TEST);
      glDisable(GL_CULL_FACE);
      glDisable(GL_BLEND);
      glBindVertexArray(I.emptyVao);
      glViewport(0, 0, v.res, v.res);
      for (int face = 0; face < 6; face++) {
        glBindFramebuffer(GL_FRAMEBUFFER, v.fbo[face]);
        C.set("uCamRot", faceRot(face));
        glDrawArrays(GL_TRIANGLES, 0, 3);
      }
      glGenerateTextureMipmap(v.capture);
      S.tCapture.end();
      S.tFilter.begin();
      glCopyImageSubData(v.capture, GL_TEXTURE_CUBE_MAP, 0, 0, 0, 0, v.spec, GL_TEXTURE_CUBE_MAP, 0, 0, 0, 0, v.res, v.res, 6);
      Shader& P = S.prefilter;
      glUseProgram(P.prog);
      glBindTextureUnit(0, v.capture);
      P.set("uSrcSize", (float)v.res);
      P.set("uSamples", 48);
      for (int L = 1; L < v.levels; L++) {
        int size = std::max(1, v.res >> L);
        float x = (float)L / (float)(v.levels - 1);
        P.set("uSize", size);
        P.set("uRough", 1.0f - std::sqrt(std::max(0.0f, 1.0f - x)));   // inverse of lod = r * (2 - r)
        glBindImageTexture(0, v.spec, L, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glDispatchCompute((size + 7) / 8, (size + 7) / 8, 6);
      }
      Shader& H = S.sh;
      glUseProgram(H.prog);
      int shMip = std::max(0, (int)std::log2((float)v.res) - 4);   // 16 x 16 per face
      H.set("uSize", std::max(1, v.res >> shMip));
      H.set("uLod", (float)shMip);
      H.set("uWindow", 0.76f);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 23, v.skyUbo);
      glDispatchCompute(1, 1, 1);
      glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_UNIFORM_BARRIER_BIT);
      S.tFilter.end();
      v.iblValid = true;
      v.lastSun = f.sunDir;
      v.lastCam = cam.pos;
      v.lastTime = now;
      v.lastPlanet = f.near ? f.near->entity : 0;
      v.lastLut = v.lut;
      v.lastHdri = hk;
      S.captures++;
    }
    su.params = vec4((float)(v.levels - 1), scale, 1, 0);
    su.floor = vec4(vec3(0.010f, 0.012f, 0.016f) * scale, 0);
    // the harmonics stay as the GPU wrote them: only the parameters after them are updated
    glNamedBufferSubData(v.skyUbo, offsetof(SkyUbo, params), sizeof(vec4) * 2, &su.params);
  } else {
    legacySH(f, su);
    su.params = vec4(0, rs.ambient, 0, 0);
    su.floor = vec4(vec3(0.015f), 0);
    glNamedBufferSubData(v.skyUbo, 0, sizeof(SkyUbo), &su);
    v.iblValid = false;
  }
  skyBindLit();
}

}  // namespace kosmos

