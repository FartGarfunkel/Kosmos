// render_water.cpp: water rendering (water.h, render_water.h; shaders/water_fft.glsl, water_common.glsl,
// water_surface.glsl; post.glsl draws the analytic sea further out and underwater fog with the same material).
//
// Per frame (once per scene time): the three FFT cascades (233 m, 60 m, 15 m tiles) of the sea state water_sim.cpp
// sets from the wind; displacement and normal/foam arrays with mips, last frame's displacement kept for motion vectors.
// Per view:
//   - the near-field sea: nested square rings of 64 x 64 cells round the camera on a lattice fixed to the world (flat
//     seas: the frame's x/z through a FLAT_WRAP grid point; planets: a tangent plane at an anchor that is moved when
//     the camera has gone far from it, bent onto the sphere). Each ring is twice as coarse as the one inside it and has
//     a hole where that one is (9 index buffers for the hole's offsets); vertices morph onto the coarser lattice near
//     a ring's edge (CDLOD), so there are no cracks. Waves displace it up to WaterSettings::nearDistance; past the last
//     ring post.glsl's analytic sea has the same normals and light.
//   - WaterVolume tops (pools, lakes), spline rivers (wrForEachWater) and heightfields (waterFieldSet).
//   - all of it after the opaque scene: colour and depth are copied first (refraction, screen-space reflections) and
//     the water writes depth and motion vectors, so post.glsl hazes it and TAA follows the waves.
#include <imgui.h>

#include <algorithm>
#include <cstring>

#include "app.h"
#include "kits.h"
#include "planet.h"
#include "render_lighting.h"
#include "render_water.h"
#include "water.h"
#include "world_render.h"

namespace kosmos {

namespace {

constexpr int GRID_N = 64;        // cells per ring side (a multiple of 4)
constexpr int MAX_LEVELS = 14;

struct WaterUbo {                 // std140: water_common.glsl WaterParams
  vec4 tile, off[3], sea, center, rot0, rot1, rot2, tanO, tanU, tanV, nearP, color, absorb, wind, cam;
  vec4 boxRot0, boxRot1, boxRot2, boxC, boxColor;
};
static_assert(sizeof(WaterUbo) == 16 * 22);

struct SceneCopy {
  GLuint color = 0, depth = 0;
  ivec2 size{0};
};

struct FieldGpu {
  int w = 0, h = 0;
  WaterField desc;
  std::vector<vec2> data;         // height, depth per vertex
  GLuint tex = 0, ibo = 0;
  u32 indexCount = 0;
  bool dirty = true, live = false;
};

struct SeaView {                  // this view's near-field sea
  const PlanetDraw* pd = nullptr;
  bool flat = false, mesh = false;
  double Rs = 0, camH = 0;
  float s0 = 1;
  int levels = 0;
  dvec2 centers[MAX_LEVELS];
  int holes[MAX_LEVELS] = {};
};

struct WaterState {
  int size = 0;                   // FFT texels per cascade
  Shader fSpectrum{"water_fft", "SPECTRUM"}, fModulate{"water_fft", "MODULATE"}, fButterfly{"water_fft", "BUTTERFLY"}, fFft{"water_fft", "FFT"},
      fTranspose{"water_fft", "TRANSPOSE"}, fUnpack{"water_fft", "UNPACK"}, fMips{"water_fft", "MIPS"};
  Shader sea{"water_surface"}, box{"water_surface", "BOX"}, river{"water_surface", "RIVER"}, field{"water_surface", "FIELD"};
  bool compiled = false, registered = false;
  GLuint spectrum = 0, disp = 0, dispPrev = 0, norm = 0, fftBuf = 0, butterfly = 0;
  int mips = 1;
  u64 specKey = ~0ull;
  double lastTime = -1e30;
  bool fftValid = false;
  bool moved = false;             // the waves were updated this frame (else last frame's map = this frame's: no motion)
  GLuint vao = 0, gridIbo[10] = {};
  u32 gridCount[10] = {};
  GLuint ubo = 0;
  WaterUbo u{};
  std::unordered_map<const ViewTarget*, SceneCopy> copies;
  // planet entity -> the near field's tangent plane: anchor (planet-local unit vector) and its first axis (planet-local)
  struct Anchor { dvec3 a{0}, u{0}; };
  std::unordered_map<u64, Anchor> anchors;
  SeaView view;
  std::vector<FieldGpu> fields{1};
  PassTimer tFft{"water waves (FFT)"}, tDraw{"water surfaces"};
  int drawnBoxes = 0, drawnRivers = 0, drawnFields = 0;
  int anchorMoves = 0;            // planet seas: times the near field's lattice was re-anchored (water.info)
  dvec2 camOnLattice{0};
};
WaterState* gW = nullptr;
WaterState& W() {
  if (!gW) gW = new WaterState();
  return *gW;
}

std::vector<Shader*> allShaders(WaterState& w) {
  return {&w.fSpectrum, &w.fModulate, &w.fButterfly, &w.fFft, &w.fTranspose, &w.fUnpack, &w.fMips, &w.sea, &w.box, &w.river, &w.field};
}

const char* sizeDef(int n) { return n == 128 ? " SIZE128" : n == 512 ? " SIZE512" : ""; }

bool fftReady(WaterState& w) {
  for (Shader* s : {&w.fSpectrum, &w.fModulate, &w.fButterfly, &w.fFft, &w.fTranspose, &w.fUnpack, &w.fMips})
    if (!s->prog) return false;
  return true;
}

const int kWaterSetReg = (addShaderSet([](std::vector<Shader*>& out) {   // (start-up compile and count: render.cpp)
  for (Shader* s : allShaders(W())) out.push_back(s);
}), 0);

void compileAll(Renderer::Impl& I, WaterState& w) {
  std::string log;
  for (Shader* s : allShaders(w)) compileShader(*s, log);
  if (!log.empty()) KERR("%s", log.c_str());
  if (!w.registered) {   // hot reload with the renderer's own programs
    for (Shader* s : allShaders(w)) I.extraShaders.push_back(s);
    w.registered = true;
  }
  w.compiled = true;
}

GLuint makeArray(GLenum fmt, int n, int levels, bool mipFilter) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &t);
  glTextureStorage3D(t, levels, fmt, n, n, WATER_CASCADES);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, mipFilter ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, mipFilter ? GL_LINEAR : GL_NEAREST);
  glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_REPEAT);
  if (mipFilter) glTextureParameterf(t, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);
  return t;
}

void freeFft(WaterState& w) {
  GLuint t[] = {w.spectrum, w.disp, w.dispPrev, w.norm};
  glDeleteTextures(4, t);
  GLuint b[] = {w.fftBuf, w.butterfly};
  glDeleteBuffers(2, b);
  w.spectrum = w.disp = w.dispPrev = w.norm = w.fftBuf = w.butterfly = 0;
  w.size = 0;
}

// (re)build the FFT's textures and buffers for n texels per cascade
void ensureFft(Renderer::Impl& I, WaterState& w, int n) {
  if (w.size == n && w.disp) return;
  freeFft(w);
  w.size = n;
  w.mips = (int)std::log2((float)n) + 1;
  for (Shader* s : {&w.fSpectrum, &w.fModulate, &w.fButterfly, &w.fFft, &w.fTranspose, &w.fUnpack, &w.fMips}) {
    std::string base = s->defs.substr(0, s->defs.find(' '));
    s->defs = base + sizeDef(n);
  }
  std::string log;
  for (Shader* s : {&w.fSpectrum, &w.fModulate, &w.fButterfly, &w.fFft, &w.fTranspose, &w.fUnpack, &w.fMips}) compileShader(*s, log);
  if (!log.empty()) KERR("%s", log.c_str());
  (void)I;
  w.spectrum = makeArray(GL_RGBA32F, n, 1, false);
  w.disp = makeArray(GL_RGBA16F, n, w.mips, true);
  w.dispPrev = makeArray(GL_RGBA16F, n, w.mips, true);
  w.norm = makeArray(GL_RGBA16F, n, w.mips, true);
  float zero[4] = {0, 0, 0, 0};
  for (GLuint t : {w.disp, w.dispPrev, w.norm})
    for (int l = 0; l < w.mips; l++) glClearTexImage(t, l, GL_RGBA, GL_FLOAT, zero);
  glCreateBuffers(1, &w.fftBuf);
  glNamedBufferStorage(w.fftBuf, (GLsizeiptr)WATER_CASCADES * 8 * n * n * 8, nullptr, 0);
  int stages = (int)std::log2((float)n);
  glCreateBuffers(1, &w.butterfly);
  glNamedBufferStorage(w.butterfly, (GLsizeiptr)stages * n * 16, nullptr, 0);
  if (w.fButterfly.prog) {
    glUseProgram(w.fButterfly.prog);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, w.butterfly);
    glDispatchCompute(std::max(1, n / 2 / 64), stages, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }
  w.specKey = ~0ull;
  w.fftValid = false;
}

void setSpectrumUniforms(Shader& s, const WaveParams& P) {
  vec4 c[4];
  for (int i = 0; i < 4; i++) c[i] = i < WATER_CASCADES ? vec4(P.tile[i], P.kmin[i], P.kmax[i], P.chop) : vec4(1);
  glProgramUniform4fv(s.prog, s.loc("uCascade"), 4, &c[0].x);
  s.set("uSpec", vec4(P.alpha, P.peakOmega, P.windSpeed, P.windAngle));
  s.set("uSpec2", vec4(P.depth, P.swell, P.detail, P.spread));
  glProgramUniform2i(s.prog, s.loc("uSeed"), P.seed.x, P.seed.y);
  s.set("uTime", P.timeWrapped);
  s.set("uOmega0", P.omega0);
}

// the waves for this scene time: spectrum (when the sea state changed), modulate, 2 x FFT, unpack, mips
void runFft(Renderer::Impl& I, WaterState& w, const WaveParams& P, double time) {
  const WaterSettings& S = waterSettings();
  int n = S.fftSize <= 128 ? 128 : S.fftSize >= 512 ? 512 : 256;
  ensureFft(I, w, n);
  if (!fftReady(w)) {
    w.fftValid = false;
    return;
  }
  w.moved = false;
  if (w.fftValid && time == w.lastTime && P.key == w.specKey) return;
  w.moved = true;
  double dt = w.lastTime > -1e29 ? std::clamp(time - w.lastTime, 0.0, 0.25) : 0.0;
  w.lastTime = time;
  w.tFft.begin();
  // amplitudes: the scale is applied in the spectrum (sqrt of energy), keyed with the rest
  if (P.key != w.specKey) {
    Shader& s = w.fSpectrum;
    glUseProgram(s.prog);
    setSpectrumUniforms(s, P);
    glBindImageTexture(0, w.spectrum, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glDispatchCompute(n / 16, n / 16, WATER_CASCADES);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    w.specKey = P.key;
  }
  // last frame's displacement stays for the motion vectors: the two maps take turns
  std::swap(w.disp, w.dispPrev);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, w.fftBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, w.butterfly);
  {
    Shader& s = w.fModulate;
    glUseProgram(s.prog);
    setSpectrumUniforms(s, P);
    glBindImageTexture(0, w.spectrum, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA32F);
    glDispatchCompute(n / 16, n / 16, WATER_CASCADES);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }
  for (int pass = 0; pass < 2; pass++) {
    glUseProgram(w.fFft.prog);
    glDispatchCompute(1, n, WATER_CASCADES * 4);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    if (pass == 0) {
      glUseProgram(w.fTranspose.prog);
      glDispatchCompute(n / 32, n / 32, WATER_CASCADES * 4);
      glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }
  }
  {
    Shader& s = w.fUnpack;
    glUseProgram(s.prog);
    // foam (GodotOceanWaves' rates): grows where the waves fold, fades over a few seconds
    float amount = std::clamp(S.foam * 4.0f, 0.0f, 10.0f);
    float grow = (float)dt * amount * 7.5f, decay = std::exp(-(float)dt * std::max(0.5f, 10.0f - amount) * 1.15f);
    // (each cascade folds on its own: the whitecap threshold on the Jacobian rises with the foam setting)
    s.set("uFoam", vec4(0.7f + 0.1f * std::min(S.foam, 3.0f), grow, decay, 0));
    glBindImageTexture(0, w.disp, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, w.norm, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    glDispatchCompute(n / 16, n / 16, WATER_CASCADES);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
  }
  {   // mips of both maps, all cascades per level
    Shader& s = w.fMips;
    glUseProgram(s.prog);
    glBindTextureUnit(0, w.disp);
    glBindTextureUnit(1, w.norm);
    for (int l = 1; l < w.mips; l++) {
      int sz = std::max(1, n >> l);
      s.set("uSrcLevel", l - 1);
      glBindImageTexture(0, w.disp, l, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
      glBindImageTexture(1, w.norm, l, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
      glDispatchCompute((sz + 7) / 8, (sz + 7) / 8, WATER_CASCADES);
      glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    }
  }
  w.tFft.end();
  w.fftValid = true;
}

// index buffers: the full grid (ring 0) and rings with the inner ring's hole at offsets (-1..1, -1..1) cells
void ensureGrid(WaterState& w) {
  if (w.vao) return;
  glCreateVertexArrays(1, &w.vao);
  const int N = GRID_N;
  for (int v = 0; v < 10; v++) {
    std::vector<u16> idx;
    int dx = v == 0 ? 0 : (v - 1) % 3 - 1, dy = v == 0 ? 0 : (v - 1) / 3 - 1;
    int h0x = N / 4 + dx, h1x = 3 * N / 4 + dx, h0y = N / 4 + dy, h1y = 3 * N / 4 + dy;
    for (int j = 0; j < N; j++)
      for (int i = 0; i < N; i++) {
        if (v > 0 && i >= h0x && i < h1x && j >= h0y && j < h1y) continue;
        u16 a = (u16)(j * (N + 1) + i), b = (u16)(a + 1), c = (u16)(a + N + 1), d = (u16)(c + 1);
        // (alternate the diagonal so the mesh has no grain)
        if (((i ^ j) & 1) == 0) idx.insert(idx.end(), {a, c, b, b, c, d});
        else idx.insert(idx.end(), {a, c, d, a, d, b});
      }
    glCreateBuffers(1, &w.gridIbo[v]);
    glNamedBufferStorage(w.gridIbo[v], (GLsizeiptr)(idx.size() * sizeof(u16)), idx.data(), 0);
    w.gridCount[v] = (u32)idx.size();
  }
  glCreateBuffers(1, &w.ubo);
  glNamedBufferStorage(w.ubo, sizeof(WaterUbo), nullptr, GL_DYNAMIC_STORAGE_BIT);
}

void ensureCopy(SceneCopy& c, ivec2 size) {
  if (c.color && c.size == size) return;
  if (c.color) {
    GLuint t[] = {c.color, c.depth};
    glDeleteTextures(2, t);
  }
  c.size = size;
  glCreateTextures(GL_TEXTURE_2D, 1, &c.color);
  glTextureStorage2D(c.color, 1, GL_RGBA16F, size.x, size.y);
  glCreateTextures(GL_TEXTURE_2D, 1, &c.depth);
  glTextureStorage2D(c.depth, 1, GL_DEPTH32F_STENCIL8, size.x, size.y);   // (the format of the view depth it copies)
  for (GLuint t : {c.color, c.depth}) {
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, t == c.color ? GL_LINEAR : GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, t == c.color ? GL_LINEAR : GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
}

vec3 absorbOf(vec3 col, float clarity) {
  float m = std::max({col.r, col.g, col.b, 1e-3f});
  return (vec3(0.06f) + 0.45f * (vec3(1.0f) - col / m)) / std::max(clarity, 0.05f);   // (water_common.glsl waterAbsorbOf)
}

// the sea with waves in this view: the near planet's ocean or the flat world's sea
void pickSea(WaterState& w, FrameCtx& f) {
  SeaView& V = w.view;
  V = SeaView{};
  const Camera& cam = *f.cam;
  const PlanetDraw* pd = f.near;
  if (!pd || !pd->ocean || pd->gasGiant) return;
  V.pd = pd;
  V.flat = pd->flat;
  const WaterSettings& S = waterSettings();
  WaterUbo& u = w.u;
  dvec3 anchor, U, Vv, up;
  if (V.flat) {
    up = pd->terrainRot * dvec3(0, 1, 0);
    U = pd->terrainRot * dvec3(1, 0, 0);
    Vv = pd->terrainRot * dvec3(0, 0, 1);
    anchor = flatAnchor(*pd, cam.pos) + up * pd->seaRadius;
    dvec3 la = glm::inverse(pd->terrainRot) * (anchor - pd->terrainPos);
    for (int c = 0; c < WATER_CASCADES; c++) {
      double L = waveParams().tile[c];
      u.off[c] = vec4((float)(std::fmod(la.x, L) / L), (float)(std::fmod(la.z, L) / L), 0, 0);
    }
    V.camH = glm::dot(cam.pos - anchor, up);
    u.center = vec4(vec3(anchor - cam.pos), 0);
    u.rot0 = vec4(vec3(U), 0), u.rot1 = vec4(vec3(up), 0), u.rot2 = vec4(vec3(Vv), 0);
    u.tanO = u.center;
    u.sea = vec4(1, (float)pd->seaRadius, 0, S.nearDistance);
  } else {
    V.Rs = pd->seaRadius;
    dvec3 rel = cam.pos - pd->center;
    double r = glm::length(rel);
    V.camH = r - V.Rs;
    dvec3 camL = glm::inverse(pd->rot) * (rel / std::max(r, 1e-9));
    // The lattice lies on a tangent plane at an anchor; vertices are its points pushed out onto the sphere. Far from the
    // anchor the projection stretches the lattice, so the anchor follows the camera, but in small steps that land on a
    // point of the coarsest ring's lattice, with the plane's axes carried along without a twist (parallel transport):
    // near the camera the new lattice is the old one to within millimetres, and the rings never jump. (It used to move
    // once the camera was 1.5 km away, re-laying every ring at once: a visible jump.)
    WaterState::Anchor& A = w.anchors[pd->entity];
    double hc = std::max(std::abs(V.camH), 6.0);
    double s0c = std::clamp(std::exp2(std::round(std::log2(hc / 24.0))), 0.25, 32.0);
    double targetC = std::max(S.nearDistance / 0.8, 64.0);
    int levelsC = std::clamp((int)std::ceil(std::log2(targetC / (GRID_N * 0.5 * s0c))) + 1, 1, MAX_LEVELS);
    double step = 2.0 * s0c * std::exp2(levelsC - 1);   // the coarsest ring's snapping step
    if (glm::length(A.a) < 0.5 || glm::dot(A.a, camL) < 0.5) {   // first look (or a teleport): anchor under the camera
      A.a = camL;
      dvec3 refL = std::abs(camL.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
      A.u = glm::normalize(glm::cross(refL, camL));
    } else {
      dvec3 a0 = A.a, u0 = A.u, v0 = glm::cross(a0, u0);
      double k = glm::dot(camL, a0);
      dvec3 T = camL / k - a0;   // the camera on the unit tangent plane
      dvec2 c(glm::dot(T, u0) * V.Rs, glm::dot(T, v0) * V.Rs);
      if (std::max(std::abs(c.x), std::abs(c.y)) > step) {
        dvec2 snap = glm::round(c / step) * step;
        dvec3 a1 = glm::normalize(a0 + (u0 * snap.x + v0 * snap.y) / V.Rs);
        dvec3 ax = glm::cross(a0, a1), u1 = u0;   // the shortest turn from the old anchor to the new one (Rodrigues)
        double sn = glm::length(ax), cs = glm::dot(a0, a1);
        if (sn > 1e-12) {
          ax /= sn;
          u1 = u0 * cs + glm::cross(ax, u0) * sn + ax * glm::dot(ax, u0) * (1.0 - cs);
        }
        A.a = a1;
        A.u = glm::normalize(u1 - a1 * glm::dot(u1, a1));
        w.anchorMoves++;
      }
    }
    dvec3 aL = A.a;
    dvec3 uL = A.u, vL = glm::cross(aL, uL);
    up = pd->rot * aL;
    U = pd->rot * uL;
    Vv = pd->rot * vL;
    anchor = pd->center + up * V.Rs;
    mat3 R = mat3(glm::mat3_cast(pd->rot));
    u.center = vec4(vec3(pd->center - cam.pos), 0);
    u.rot0 = vec4(R[0], 0), u.rot1 = vec4(R[1], 0), u.rot2 = vec4(R[2], 0);
    u.tanO = vec4(vec3(anchor - cam.pos), 0);
    for (auto& o : u.off) o = vec4(0);
    u.sea = vec4(2, (float)V.Rs, 0, S.nearDistance);
  }
  u.tanU = vec4(vec3(U), 0);
  u.tanV = vec4(vec3(Vv), 0);
  // the camera on the lattice (planets: its central projection onto the tangent plane)
  dvec2 cq(0);
  bool onPlane = true;
  if (V.flat) cq = dvec2(glm::dot(cam.pos - anchor, U), glm::dot(cam.pos - anchor, Vv));
  else {
    dvec3 r = cam.pos - pd->center;
    double k = glm::dot(r, up);
    onPlane = k > 1e-3;
    if (onPlane) {
      dvec3 T = pd->center + r * (V.Rs / k) - anchor;
      cq = dvec2(glm::dot(T, U), glm::dot(T, Vv));
    }
  }
  u.cam = vec4((float)cq.x, (float)cq.y, cam.nearZ, 0);
  w.camOnLattice = cq;
  // the near-field mesh: only near the water (from high up the analytic sea is all there is)
  double limit = V.flat ? 2500.0 : std::min(2000.0, V.Rs * 0.5);
  V.mesh = S.enabled && onPlane && std::abs(V.camH) < limit;
  if (V.mesh) {
    double h = std::max(std::abs(V.camH), 6.0);
    V.s0 = (float)std::clamp(std::exp2(std::round(std::log2(h / 24.0))), 0.25, 32.0);
    double target = std::max(S.nearDistance / 0.8, 64.0);
    V.levels = std::clamp((int)std::ceil(std::log2(target / (GRID_N * 0.5 * V.s0))) + 1, 1, MAX_LEVELS);
    for (int L = 0; L < V.levels; L++) {
      double s = V.s0 * std::exp2(L);
      V.centers[L] = glm::round(cq / (2 * s)) * (2 * s);
      if (L > 0) {
        dvec2 d = glm::round((V.centers[L - 1] - V.centers[L]) / s);
        int dx = std::clamp((int)d.x, -1, 1), dy = std::clamp((int)d.y, -1, 1);
        V.holes[L] = 1 + (dx + 1) + (dy + 1) * 3;
      }
    }
    double half = GRID_N * 0.5 * V.s0 * std::exp2(V.levels - 1);
    dvec2 c = V.centers[V.levels - 1];
    u.nearP = vec4((float)c.x, (float)c.y, (float)half, (float)V.camH);
    u.sea.z = (float)half;
  } else {
    u.nearP = vec4(0, 0, 0, (float)V.camH);
  }
  vec3 wc = pd->waterColor;
  u.color = vec4(wc, S.clarity);
  u.absorb = vec4(absorbOf(wc, S.clarity), S.foam);
}

// the WaterVolume holding the camera (underwater fog in post.glsl)
void pickBox(WaterState& w, const Camera& cam) {
  WaterUbo& u = w.u;
  u.boxC = vec4(0);
  Scene& sc = engine().scene;
  double best = -1;
  for (auto& [id, e] : sc.entities()) {
    WaterVolume* v = e->get<WaterVolume>();
    if (!v || v->global || !e->enabled) continue;
    WorldXf xf = sc.world(e.get());
    dvec3 half = dvec3(v->size) * dvec3(e->scale), l = xf.toLocal(cam.pos);
    if (std::abs(l.x) > half.x || std::abs(l.z) > half.z || std::abs(l.y) > half.y + 0.5) continue;
    double depth = half.y - l.y;
    if (depth < best) continue;
    best = depth;
    mat3 R = mat3(glm::mat3_cast(xf.rot));
    u.boxRot0 = vec4(R[0], (float)half.x);
    u.boxRot1 = vec4(R[1], (float)half.y);
    u.boxRot2 = vec4(R[2], (float)half.z);
    u.boxC = vec4(vec3(xf.pos - cam.pos), 1);
    u.boxColor = vec4(v->color * 0.35f, waterSettings().clarity);
  }
}

void bindWaterTextures(WaterState& w, GLuint sceneColor, GLuint sceneDepth) {
  glBindBufferBase(GL_UNIFORM_BUFFER, 8, w.ubo);
  glBindTextureUnit(24, w.disp);
  glBindTextureUnit(25, w.norm);
  glBindTextureUnit(28, w.moved ? w.dispPrev : w.disp);
  if (sceneColor) glBindTextureUnit(26, sceneColor);
  if (sceneDepth) glBindTextureUnit(27, sceneDepth);
}

void uploadField(FieldGpu& F) {
  if (!F.dirty) return;
  F.dirty = false;
  if (!F.tex) {
    glCreateTextures(GL_TEXTURE_2D, 1, &F.tex);
    glTextureStorage2D(F.tex, 1, GL_RG32F, F.w, F.h);
    glTextureParameteri(F.tex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(F.tex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    std::vector<u32> idx;
    for (int j = 0; j + 1 < F.h; j++)
      for (int i = 0; i + 1 < F.w; i++) {
        u32 a = j * F.w + i, b = a + 1, c = a + F.w, d = c + 1;
        idx.insert(idx.end(), {a, c, b, b, c, d});
      }
    glCreateBuffers(1, &F.ibo);
    glNamedBufferStorage(F.ibo, (GLsizeiptr)(idx.size() * 4), idx.data(), 0);
    F.indexCount = (u32)idx.size();
  }
  glTextureSubImage2D(F.tex, 0, 0, 0, F.w, F.h, GL_RG, GL_FLOAT, F.data.data());
}

}  // namespace

// ---- public: heightfields ---------------------------------------------------------------------------------------------
u32 waterFieldCreate(int resX, int resZ) {
  if (resX < 2 || resZ < 2 || resX > 1024 || resZ > 1024) return 0;
  WaterState& w = W();
  u32 h = 0;
  for (u32 i = 1; i < w.fields.size(); i++)
    if (!w.fields[i].live) h = i;
  if (!h) h = (u32)w.fields.size(), w.fields.emplace_back();
  FieldGpu& F = w.fields[h];
  F = FieldGpu{};
  F.w = resX, F.h = resZ;
  F.data.assign((size_t)resX * resZ, vec2(0));
  F.live = true;
  return h;
}
void waterFieldSet(u32 h, const WaterField& d, const float* heights, const float* depths) {
  WaterState& w = W();
  if (!h || h >= w.fields.size() || !w.fields[h].live) return;
  FieldGpu& F = w.fields[h];
  F.desc = d;
  size_t n = (size_t)F.w * F.h;
  if (heights)
    for (size_t i = 0; i < n; i++) F.data[i].x = heights[i];
  if (depths)
    for (size_t i = 0; i < n; i++) F.data[i].y = depths[i];
  if (heights || depths) F.dirty = true;
}
void waterFieldDestroy(u32 h) {
  WaterState& w = W();
  if (!h || h >= w.fields.size() || !w.fields[h].live) return;
  FieldGpu& F = w.fields[h];
  if (F.tex) glDeleteTextures(1, &F.tex);
  if (F.ibo) glDeleteBuffers(1, &F.ibo);
  F = FieldGpu{};
}

// ---- the renderer's hooks --------------------------------------------------------------------------------------------
const PlanetDraw* waterSeaPlanet() { return gW && waterSettings().enabled ? gW->view.pd : nullptr; }

void waterPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)st;
  WaterState& w = W();
  const WaterSettings& S = waterSettings();
  w.view = SeaView{};
  w.u = WaterUbo{};
  if (!S.enabled) {   // (post.glsl must not see last frame's sea or box)
    if (w.ubo) glNamedBufferSubData(w.ubo, 0, sizeof(WaterUbo), &w.u);
    return;
  }
  if (!w.compiled) compileAll(I, w);
  ensureGrid(w);
  waterSetFocus(f.cam->pos);   // (the sea state's wind is read here)
  const WaveParams& P = waveParams();
  runFft(I, w, P, f.sc->time);
  pickSea(w, f);
  pickBox(w, *f.cam);
  WaterUbo& u = w.u;
  u.tile = vec4(P.tile[0], P.tile[1], P.tile[2], w.fftValid ? 1.0f : 0.0f);
  // the camera's depth under the waves (post.glsl: the waterline, underwater)
  float camDepth = -(float)w.view.camH;
  if (w.view.pd && w.view.pd->entity == engine().scene.activeFrame) {
    Scene& sc = engine().scene;
    if (Entity* fe = sc.get(sc.activeFrame)) {
      WaveSample ws;
      if (waterSurfaceAt(sc.world(fe).toLocal(f.cam->pos), ws)) camDepth = (float)ws.depth;
    }
  }
  int flags = (S.refraction ? 1 : 0) | (S.reflections ? 2 : 0) | (S.caustics ? 4 : 0) | (S.underwater ? 8 : 0) | (S.rain ? 16 : 0);
  u.wind = vec4(P.wind, P.rain, w.view.pd ? camDepth : -1e4f);
  u.cam.w = (float)flags;
  glNamedBufferSubData(w.ubo, 0, sizeof(WaterUbo), &u);
  bindWaterTextures(w, 0, 0);
}

void waterDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  WaterState& w = W();
  const WaterSettings& S = waterSettings();
  w.drawnBoxes = w.drawnRivers = w.drawnFields = 0;
  if (!S.enabled || !w.compiled) return;
  // what is there to draw
  bool sea = w.view.mesh && w.sea.prog;
  std::vector<std::pair<Entity*, WaterVolume*>> boxes;
  for (auto& [id, e] : engine().scene.entities())
    if (WaterVolume* v = e->get<WaterVolume>(); v && !v->global && e->enabled) boxes.push_back({e.get(), v});
  bool rivers = false;
  wrForEachWater([&](const WBatch&, u32, u32) { rivers = true; });
  bool fields = false;
  for (auto& F : w.fields) fields |= F.live && F.desc.visible;
  if (!sea && boxes.empty() && !rivers && !fields) return;

  w.tDraw.begin();
  ViewTarget& vt = *f.vt;
  SceneCopy& c = w.copies[&vt];
  ensureCopy(c, vt.size);
  glCopyImageSubData(vt.color, GL_TEXTURE_2D, 0, 0, 0, 0, c.color, GL_TEXTURE_2D, 0, 0, 0, 0, vt.size.x, vt.size.y, 1);
  glCopyImageSubData(vt.depth, GL_TEXTURE_2D, 0, 0, 0, 0, c.depth, GL_TEXTURE_2D, 0, 0, 0, 0, vt.size.x, vt.size.y, 1);
  bindWaterTextures(w, c.color, c.depth);
  pbrBindFrame(I);
  skyBindLit();
  lightingMrt(f.motion, false);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);   // (seen from below too)
  glDisable(GL_BLEND);
  float t = (float)std::fmod(f.sc->time, 3600.0);
  const Camera& cam = *f.cam;

  if (sea) {
    Shader& s = w.sea;
    glUseProgram(s.prog);
    s.set("uViewProj", f.VP);
    s.set("uTime", t);
    s.set("uGridN", GRID_N);
    glBindVertexArray(w.vao);
    const SeaView& V = w.view;
    for (int L = 0; L < V.levels; L++) {
      float cell = V.s0 * std::exp2((float)L);
      s.set("uLevel", vec4((float)V.centers[L].x, (float)V.centers[L].y, cell, L + 1 < V.levels ? 1.0f : 0.0f));
      int v = L == 0 ? 0 : V.holes[L];
      glVertexArrayElementBuffer(w.vao, w.gridIbo[v]);
      glDrawElements(GL_TRIANGLES, (GLsizei)w.gridCount[v], GL_UNSIGNED_SHORT, nullptr);
      st.drawCalls++;
      st.triangles += w.gridCount[v] / 3;
    }
  }
  if (!boxes.empty() && w.box.prog) {
    Shader& s = w.box;
    glUseProgram(s.prog);
    s.set("uViewProj", f.VP);
    s.set("uTime", t);
    glBindVertexArray(w.vao);
    Scene& sc = engine().scene;
    for (auto& [e, v] : boxes) {
      WorldXf xf = sc.world(e);
      vec3 half = v->size * vec3(e->scale);
      dvec3 top = xf.toWorld(dvec3(0, half.y, 0));
      if (!f.fr.sphere(vec3(top - cam.pos), glm::length(vec2(half.x, half.z)) + 1.0f)) continue;
      mat3 R = mat3(glm::mat3_cast(xf.rot));
      s.set("uBoxC", vec3(top - cam.pos));
      s.set("uBoxRot", R);
      s.set("uBoxHalf", vec4(half.x, half.z, 0.45f, 0));
      s.set("uWaterCol", vec4(v->color * 0.35f, S.clarity));
      s.set("uFlow", v->flow);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
      st.drawCalls++;
      w.drawnBoxes++;
    }
  }
  if (rivers && w.river.prog) {
    Shader& s = w.river;
    glUseProgram(s.prog);
    s.set("uViewProj", f.VP);
    s.set("uTime", t);
    wrForEachWater([&](const WBatch& b, u32 vao, u32 count) {
      vec3 o = vec3(b.origin - cam.pos);
      mat3 R = mat3(glm::mat3_cast(b.rot));
      if (!f.fr.sphere(o + R * b.center, b.radius)) return;
      s.set("uOrigin", o);
      s.set("uRot", R);
      s.set("uRiver", vec4(b.waterFlow, b.waterWidth, b.waterTiling, 0.6f));
      s.set("uWaterCol", vec4(vec3(b.waterColor), b.waterColor.a * S.clarity));
      glBindVertexArray(vao);
      glDrawElements(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_INT, nullptr);
      st.drawCalls++;
      w.drawnRivers++;
    });
  }
  if (fields && w.field.prog) {
    Shader& s = w.field;
    glUseProgram(s.prog);
    s.set("uViewProj", f.VP);
    s.set("uTime", t);
    glBindVertexArray(w.vao);
    for (auto& F : w.fields) {
      if (!F.live || !F.desc.visible) continue;
      uploadField(F);
      const WaterField& d = F.desc;
      mat3 R = mat3(glm::mat3_cast(d.rot));
      vec3 cr = vec3(d.center - cam.pos);
      if (!f.fr.sphere(cr, glm::length(d.halfSize) + 50.0f)) continue;
      s.set("uBoxC", cr);
      s.set("uBoxRot", R);
      s.set("uBoxHalf", vec4(d.halfSize, d.ripples, 0));
      s.set("uWaterCol", vec4(d.color, d.clarity * S.clarity));
      s.set("uFlow", d.flow);
      glProgramUniform2i(s.prog, s.loc("uFieldRes"), F.w, F.h);
      glBindTextureUnit(29, F.tex);
      glVertexArrayElementBuffer(w.vao, F.ibo);
      glDrawElements(GL_TRIANGLES, (GLsizei)F.indexCount, GL_UNSIGNED_INT, nullptr);
      st.drawCalls++;
      w.drawnFields++;
    }
  }
  glBindVertexArray(I.vao);
  glEnable(GL_CULL_FACE);
  lightingMrt(false, false);
  w.tDraw.end();
}

bool waterParamsBound() { return gW && gW->ubo; }
void waterBindPost() {
  if (!gW || !gW->ubo) return;
  WaterState& w = *gW;
  glBindBufferBase(GL_UNIFORM_BUFFER, 8, w.ubo);
  glBindTextureUnit(24, w.disp);
  glBindTextureUnit(25, w.norm);
  glBindTextureUnit(28, w.moved ? w.dispPrev : w.disp);
}

void waterShutdown(Renderer::Impl& I) {
  if (!gW) return;
  WaterState& w = *gW;
  freeFft(w);
  for (auto& [vt, c] : w.copies) {
    GLuint t[] = {c.color, c.depth};
    glDeleteTextures(2, t);
  }
  for (auto& F : w.fields) {
    if (F.tex) glDeleteTextures(1, &F.tex);
    if (F.ibo) glDeleteBuffers(1, &F.ibo);
  }
  if (w.vao) glDeleteVertexArrays(1, &w.vao);
  glDeleteBuffers(10, w.gridIbo);
  if (w.ubo) glDeleteBuffers(1, &w.ubo);
  for (PassTimer* p : {&w.tFft, &w.tDraw}) p->destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : allShaders(w)) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gW;
  gW = nullptr;
}

// ---- commands ------------------------------------------------------------------------------------------------------------
namespace {
struct SettingRef {
  const char* name;
  float* f = nullptr;
  bool* b = nullptr;
  int* i = nullptr;
  const char* help;
};
std::vector<SettingRef> settingRefs() {
  WaterSettings& S = waterSettings();
  return {{"enabled", nullptr, &S.enabled, nullptr, "FFT waves and water surfaces"},
          {"fftSize", nullptr, nullptr, &S.fftSize, "128 / 256 / 512"},
          {"windSpeed", &S.windSpeed, nullptr, nullptr, "m/s without weather"},
          {"windHeading", &S.windHeading, nullptr, nullptr, "radians"},
          {"weatherWind", &S.weatherWind, nullptr, nullptr, "0..1 the environment's wind"},
          {"fetch", &S.fetch, nullptr, nullptr, "m of open water"},
          {"swell", &S.swell, nullptr, nullptr, "0..2"},
          {"spread", &S.spread, nullptr, nullptr, "0..1"},
          {"detail", &S.detail, nullptr, nullptr, "0..1"},
          {"choppiness", &S.choppiness, nullptr, nullptr, "0..1.5"},
          {"depth", &S.depth, nullptr, nullptr, "m"},
          {"waveScale", &S.waveScale, nullptr, nullptr, "x wave height"},
          {"foam", &S.foam, nullptr, nullptr, "0..3"},
          {"nearDistance", &S.nearDistance, nullptr, nullptr, "m of displaced mesh"},
          {"reflections", nullptr, &S.reflections, nullptr, "screen-space reflections"},
          {"refraction", nullptr, &S.refraction, nullptr, "see into the water"},
          {"caustics", nullptr, &S.caustics, nullptr, "light nets under water"},
          {"underwater", nullptr, &S.underwater, nullptr, "fog and waterline under water"},
          {"rain", nullptr, &S.rain, nullptr, "rain rings"},
          {"clarity", &S.clarity, nullptr, nullptr, "x absorption length"}};
}
json settingsJson() {
  json j;
  for (auto& r : settingRefs()) {
    if (r.f) j[r.name] = *r.f;
    if (r.b) j[r.name] = *r.b;
    if (r.i) j[r.name] = *r.i;
  }
  return j;
}

// (tests) local players with no entity of their own (play mode without a player) see what the editor camera sees
void syncIdlePlayers() {
  Engine& en = engine();
  for (auto& p : en.players)
    if (!p.entity || !en.scene.get(p.entity)) p.cam.pos = en.editorCam.pos, p.cam.rot = en.editorCam.rot;
}

// the editor camera `height` m over the still water under it, looking `pitch` deg below the horizon toward `yaw` deg;
// or `look x y z tx ty tz`: at a world point looking at another, upright on the world under it
json waterCam(const std::vector<std::string>& a) {
  Scene& sc = engine().scene;
  Camera& c = engine().editorCam;
  if (a.size() >= 8 && a[1] == "look") {
    dvec3 p(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])), t(std::stod(a[5]), std::stod(a[6]), std::stod(a[7]));
    u32 fp = engine().focusPlanet();
    Entity* fe = fp ? sc.get(fp) : nullptr;
    Terrain* ft = fe ? fe->get<Terrain>() : nullptr;
    dvec3 up(0, 1, 0);
    if (fe && ft) up = ft->p.shape == TerrainShape::Plane ? sc.world(fe).rot * dvec3(0, 1, 0) : glm::normalize(p - sc.world(fe).pos);
    c.pos = p;
    c.rot = glm::quatLookAt(glm::normalize(t - p), up);
    syncIdlePlayers();
    return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}};
  }
  double height = a.size() > 1 ? std::stod(a[1]) : 2.0, pitch = a.size() > 2 ? std::stod(a[2]) : 5.0, yaw = a.size() > 3 ? std::stod(a[3]) : 0.0;
  Entity* te = nullptr;
  u32 fp = engine().focusPlanet();
  if (fp) te = sc.get(fp);
  if (!te || !te->get<Terrain>())
    for (auto& [id, e] : sc.entities())
      if (Terrain* t = e->get<Terrain>(); t && t->p.ocean) te = e.get();
  Terrain* t = te ? te->get<Terrain>() : nullptr;
  if (!t) return json{{"error", "no terrain with a sea"}};
  WorldXf xf = sc.world(te);
  dvec3 l = xf.toLocal(c.pos), up, north;
  if (t->p.shape == TerrainShape::Plane) {
    l.y = t->p.seaLevel + height;
    up = xf.rot * dvec3(0, 1, 0);
    north = xf.rot * dvec3(0, 0, -1);
  } else {
    dvec3 n = glm::normalize(l);
    l = n * (t->p.radius + t->p.seaLevel + height);
    up = xf.rot * n;
    dvec3 ax = xf.rot * dvec3(0, 1, 0);
    north = glm::normalize(ax - up * glm::dot(ax, up));
    if (!std::isfinite(north.x)) north = glm::normalize(glm::cross(up, dvec3(1, 0, 0)));
  }
  c.pos = xf.toWorld(l);
  dvec3 east = glm::cross(north, up);
  double y = glm::radians(yaw), p = glm::radians(pitch);
  dvec3 fwd = glm::normalize((north * std::cos(y) + east * std::sin(y)) * std::cos(p) - up * std::sin(p));
  c.rot = glm::quatLookAt(fwd, up);
  syncIdlePlayers();
  return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}};
}

// the settings are the user's (like the terrain's rendering settings): saved in settings.json under "water", loaded at
// start; the Water panel and water.set change them live
void settingsLoad() {
  const json& j = settings().value("water", json::object());
  if (!j.is_object()) return;
  for (auto& r : settingRefs()) {
    auto it = j.find(r.name);
    if (it == j.end()) continue;
    if (r.f && it->is_number()) *r.f = it->get<float>();
    if (r.b && it->is_boolean()) *r.b = it->get<bool>();
    if (r.i && it->is_number_integer()) *r.i = it->get<int>();
  }
  WaterSettings& S = waterSettings();
  S.fftSize = S.fftSize <= 128 ? 128 : S.fftSize >= 512 ? 512 : 256;
}
void settingsSave() {
  settings()["water"] = settingsJson();
  saveSettings();
}

struct SliderRange { const char* name; float lo, hi; const char* fmt; };
const SliderRange kRanges[] = {{"windSpeed", 0, 30, "%.1f m/s"}, {"windHeading", -3.1416f, 3.1416f, "%.2f rad"}, {"weatherWind", 0, 1, "%.2f"},
                               {"fetch", 1000, 300000, "%.0f m"}, {"swell", 0, 2, "%.2f"}, {"spread", 0, 1, "%.2f"},
                               {"detail", 0, 1, "%.2f"}, {"choppiness", 0, 1.5f, "%.2f"}, {"depth", 2, 400, "%.0f m"},
                               {"waveScale", 0, 3, "%.2f"}, {"foam", 0, 3, "%.2f"}, {"nearDistance", 100, 2000, "%.0f m"},
                               {"clarity", 0.1f, 4, "%.2f"}};

// the Water panel: every setting (saved when an edit ends), the sea state and the pass cost
void panelWater() {
  WaterSettings& S = waterSettings();
  bool save = false;
  ImGui::TextWrapped("Sea waves (FFT), pools, rivers and water surfaces. Saved for this user.");
  for (auto& r : settingRefs()) {
    ImGui::PushID(r.name);
    if (r.b) {
      if (ImGui::Checkbox(r.name, r.b)) save = true;
    } else if (r.i) {   // fftSize
      int sel = S.fftSize <= 128 ? 0 : S.fftSize >= 512 ? 2 : 1;
      const char* items[] = {"128", "256", "512"};
      if (ImGui::Combo(r.name, &sel, items, 3)) S.fftSize = 128 << sel, save = true;
    } else if (r.f) {
      float lo = 0, hi = 10;
      const char* fmt = "%.2f";
      for (auto& k : kRanges)
        if (!strcmp(k.name, r.name)) lo = k.lo, hi = k.hi, fmt = k.fmt;
      ImGui::SliderFloat(r.name, r.f, lo, hi, fmt);
      save |= ImGui::IsItemDeactivatedAfterEdit();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.help);
    ImGui::PopID();
  }
  if (ImGui::Button("Defaults")) {
    S = WaterSettings{};
    save = true;
  }
  const WaveParams& P = waveParams();
  ImGui::Separator();
  ImGui::Text("sea: %s, wind %.1f m/s, tiles %.0f / %.0f / %.0f m", P.on ? "on" : "none here", glm::length(P.wind), P.tile[0], P.tile[1], P.tile[2]);
  if (gW) ImGui::Text("GPU: FFT %.3f ms, surfaces %.3f ms", gW->tFft.ms, gW->tDraw.ms);
  if (save) settingsSave();
}
}  // namespace

void registerWaterCommands();
void registerWaterCommands() {
  settingsLoad();
  editorAddPanel("Water", panelWater, "Rendering");
  registerCommand("water.set", "water.set <setting> <value>: the water's settings (water.get lists them; saved)", [](auto& a) {
    if (a.size() < 3) return json{{"error", "water.set <setting> <value>"}};
    for (auto& r : settingRefs())
      if (a[1] == r.name) {
        if (r.f) *r.f = std::stof(a[2]);
        if (r.b) *r.b = a[2] == "1" || a[2] == "true" || a[2] == "on";
        if (r.i) *r.i = std::stoi(a[2]);
        settingsSave();
        return settingsJson();
      }
    return json{{"error", "no such setting: " + a[1]}};
  });
  registerCommand("water.get", "the water's settings", [](auto&) { return settingsJson(); });
  registerCommand("water.cam", "water.cam [height m] [pitch deg] [yaw deg] | look x y z tx ty tz: the editor camera over the still sea under it, or at a point looking at another (tests; also moves play-mode views that have no player)", [](auto& a) { return waterCam(a); });
  // the CPU's waves (buoyancy, waterAt) against the GPU's: heights at points round the camera from a readback of the two
  // big cascades' displacement maps (flat seas)
  registerCommand("water.check", "water.check: compare the CPU wave heights (physics) with the GPU's (what is drawn) round the camera", [](auto&) {
    WaterState* w = gW;
    Scene& sc = engine().scene;
    Entity* fe = sc.get(sc.activeFrame);
    Terrain* t = fe ? fe->get<Terrain>() : nullptr;
    if (!w || !w->disp || !t || t->p.shape != TerrainShape::Plane) return json{{"error", "needs the renderer and a flat world with a sea"}};
    int n = w->size;
    std::vector<vec4> px[2];
    for (int c = 0; c < 2; c++) {
      px[c].resize((size_t)n * n);
      glGetTextureSubImage(w->disp, 0, 0, 0, c, n, n, 1, GL_RGBA, GL_FLOAT, (GLsizei)(px[c].size() * sizeof(vec4)), px[c].data());
    }
    const WaveParams& P = waveParams();
    auto gpuDisp = [&](double x, double z) {   // GL's bilinear rule: texel i's centre at (i + 0.5) / n
      vec3 d(0);
      for (int c = 0; c < 2; c++) {
        double fu = x / P.tile[c] * n - 0.5, fv = z / P.tile[c] * n - 0.5;
        double iu = std::floor(fu), iv = std::floor(fv);
        float a = (float)(fu - iu), b = (float)(fv - iv);
        auto at = [&](double i, double j) {
          int ii = (((int)std::fmod(i, (double)n)) + n) % n, jj = (((int)std::fmod(j, (double)n)) + n) % n;
          return vec3(px[c][(size_t)jj * n + ii]);
        };
        d += glm::mix(glm::mix(at(iu, iv), at(iu + 1, iv), a), glm::mix(at(iu, iv + 1), at(iu + 1, iv + 1), a), b);
      }
      return d;
    };
    dvec3 camL = sc.world(fe).toLocal(engine().editorCam.pos);
    double sumD = 0, sumH = 0, maxD = 0;
    json pts = json::array();
    for (int k = 0; k < 24; k++) {
      double x = camL.x + std::cos(k * 2.4) * k * 7.0, z = camL.z + std::sin(k * 2.4) * k * 7.0;
      double u0 = x, v0 = z;
      for (int it = 0; it < 4; it++) {
        vec3 d = gpuDisp(u0, v0);
        u0 = x - d.x, v0 = z - d.z;
      }
      double hg = gpuDisp(u0, v0).y;
      double hc = waterWaveHeight(dvec3(x, t->p.seaLevel, z));
      sumD += (hg - hc) * (hg - hc);
      sumH += hg * hg;
      maxD = std::max(maxD, std::abs(hg - hc));
      if (k < 6) pts.push_back({x, z, hg, hc});
    }
    return json{{"rmsHeight", std::sqrt(sumH / 24)}, {"rmsDiff", std::sqrt(sumD / 24)}, {"maxDiff", maxD}, {"samples x z gpu cpu", pts}};
  });
  // a heightfield of water where the camera looks (the API a shallow-water simulation uses: waterFieldCreate/Set)
  registerCommand("water.field.demo", "water.field.demo [size m] [off]: a 64 x 64 water heightfield (a mound of water spreading out) where the camera looks; off removes it", [](auto& a) {
    static u32 h = 0;
    if (a.size() > 1 && a[1] == "off") {
      waterFieldDestroy(h);
      h = 0;
      return json("removed");
    }
    float size = a.size() > 1 ? std::stof(a[1]) : 8.0f;
    Engine& en = engine();
    dvec3 hit, n;
    u32 id = 0;
    if (!en.raycastWorld(en.editorCam.pos, en.editorCam.forward(), 500, hit, n, id)) return json{{"error", "look at the ground"}};
    if (!h) h = waterFieldCreate(64, 64);
    WaterField d;
    d.center = hit + n * 0.05;
    d.rot = glm::rotation(dvec3(0, 1, 0), n);
    d.halfSize = vec2(size * 0.5f);
    std::vector<float> hts(64 * 64), dep(64 * 64);
    for (int j = 0; j < 64; j++)
      for (int i = 0; i < 64; i++) {
        float x = (i / 63.0f) * 2 - 1, z = (j / 63.0f) * 2 - 1, r = std::sqrt(x * x + z * z);
        float hgt = std::max(0.0f, 0.45f * (1.0f - r * r)) + 0.04f * std::sin(r * 18.0f) * (1.0f - r);
        hts[j * 64 + i] = hgt;
        dep[j * 64 + i] = r < 0.95f ? hgt + 0.05f : 0.0f;
      }
    waterFieldSet(h, d, hts.data(), dep.data());
    return json{{"handle", h}, {"center", {d.center.x, d.center.y, d.center.z}}};
  });
  registerCommand("water.info", "the water renderer: GPU ms (FFT, surfaces), the near-field sea, what was drawn", [](auto&) {
    WaterState* w = gW;
    if (!w) return json{{"renderer", false}};
    const SeaView& V = w->view;
    return json{{"fftMs", w->tFft.ms}, {"surfacesMs", w->tDraw.ms}, {"fftSize", w->size}, {"fftValid", w->fftValid},
                {"sea", V.pd != nullptr}, {"flat", V.flat}, {"mesh", V.mesh}, {"levels", V.levels}, {"finestCell", V.s0},
                {"nearHalfExtent", w->u.sea.z}, {"cameraHeight", V.camH}, {"cameraDepth", w->u.wind.w}, {"boxes", w->drawnBoxes},
                {"rivers", w->drawnRivers}, {"fields", w->drawnFields}, {"anchorMoves", w->anchorMoves},
                {"cameraOnLattice", {w->camOnLattice.x, w->camOnLattice.y}}};
  });
}

}  // namespace kosmos
