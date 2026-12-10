// water_sim.cpp: the sea state and the waves on the CPU (water.h). Once per frame the sea state is set from the
// settings and the environment's mean wind round the focus point (smoothed: a sea takes seconds to answer a gust), and
// the two big cascades of the same spectrum the GPU uses (shaders/water_fft.glsl) are inverse-FFT'd here on a 64 x 64
// grid. A cascade's band holds no waves beyond index 16 of its tile (the bands are kept apart), so this grid holds
// exactly the waves of those cascades with 4+ samples per wave (Catmull-Rom between them): buoyancy, swimming and
// kit::waterAt follow what is drawn (the 15 m cascade's ripples, under 3.75 m long, are left out; `water.check`
// compares the two). The spectrum maths and the hash are the shader's, line for line.
#include <atomic>
#include <complex>

#include "app.h"
#include "environment.h"
#include "physics.h"
#include "planet.h"
#include "scene.h"
#include "vfx.h"
#include "water.h"

namespace kosmos {

namespace {

constexpr int M = 64;              // CPU grid per cascade
constexpr int CPU_CASCADES = 2;    // the 233 m and 60 m cascades
constexpr float BAND = 16.0f;      // a cascade's waves end at this index of its tile
constexpr double PERIOD = 512.0;   // seconds: every wave's frequency is a whole number of turns per period
constexpr float WG = 9.81f;
constexpr float WPI = 3.14159265358979f;
using cf = std::complex<float>;

WaterSettings gSettings;
WaveParams gParams;
dvec3 gFocus{0};
bool gFocusSet = false;
vec2 gWindSmooth{0};
double gLastTime = -1e30;

struct WaveField {
  float v[CPU_CASCADES][4][M * M];   // per cascade: displacement u, height, displacement v, vertical velocity
};
WaveField gField[2];
std::atomic<int> gCur{0};
bool gFieldValid = false;
u64 gSpecKey = 0;
cf gH0[CPU_CASCADES][M * M][2];      // h0(k), conj(h0(-k))

struct Sea {
  bool on = false, flat = false;
  double level = 0;                  // flat: sea height; planet: sea radius
};
Sea gSea;

// ---- the spectrum (water_fft.glsl SPECTRUM) --------------------------------------------------------------------------
vec2 hash2(glm::uvec2 x) {
  u32 h32 = x.y + 374761393u + x.x * 3266489917u;
  h32 = 2246822519u * (h32 ^ (h32 >> 15));
  h32 = 3266489917u * (h32 ^ (h32 >> 13));
  u32 n = h32 ^ (h32 >> 16);
  glm::uvec2 rz(n, n * 48271u);
  return vec2((rz.x >> 1) & 0x7FFFFFFFu, (rz.y >> 1) & 0x7FFFFFFFu) / float(0x7FFFFFFF);
}
vec2 gaussian(vec2 x) {
  float r = std::sqrt(-2.0f * std::log(std::max(x.x, 1e-7f)));
  float th = 2.0f * WPI * x.y;
  return vec2(r * std::cos(th), r * std::sin(th));
}
vec2 dispersion(float k, float depth) {
  float a = std::min(k * depth, 20.0f);
  float b = std::tanh(a);
  float w = std::sqrt(WG * k * b);
  return vec2(w, 0.5f * WG * (b + a * (1.0f - b * b)) / std::max(w, 1e-6f));
}
float lhNorm(float s) {
  float a = std::sqrt(s);
  return s < 0.4f ? (0.5f / WPI) + s * (0.220636f + s * (-0.109f + s * 0.090f)) : (1.0f / std::sqrt(WPI)) * (a * 0.5f + (1.0f / a) * 0.0625f);
}
float hasselmann(const WaveParams& P, float w, float theta) {
  float wp = P.peakOmega, p = w / wp;
  float s = w <= wp ? 6.97f * std::pow(std::abs(p), 4.06f) : 9.77f * std::pow(std::abs(p), -2.33f - 1.45f * (P.windSpeed * wp / WG - 1.17f));
  float sxi = 16.0f * std::tanh(wp / w) * P.swell * P.swell;
  return lhNorm(s + sxi) * std::pow(std::abs(std::cos((theta - P.windAngle) * 0.5f)), 2.0f * (s + sxi));
}
float tma(const WaveParams& P, float w) {
  float wp = P.peakOmega;
  float sigma = w <= wp ? 0.07f : 0.09f;
  float r = std::exp(-(w - wp) * (w - wp) / (2.0f * sigma * sigma * wp * wp));
  float jonswap = (P.alpha * WG * WG) / std::pow(w, 5.0f) * std::exp(-1.25f * std::pow(wp / w, 4.0f)) * std::pow(3.3f, r);
  float wh = std::min(w * std::sqrt(P.depth / WG), 2.0f);
  float kd = wh <= 1.0f ? 0.5f * wh * wh : 1.0f - 0.5f * (2.0f - wh) * (2.0f - wh);
  return jonswap * kd;
}
// the amplitude of the wave at centred index (ix, iy) of cascade c (the shader: amplitude())
vec2 amplitude(const WaveParams& P, int c, int ix, int iy) {
  float L = P.tile[c];
  float dk = 2.0f * WPI / L;
  vec2 kv = vec2((float)ix, (float)iy) * dk;
  float k = glm::length(kv) + 1e-6f;
  if (k < P.kmin[c] || k >= P.kmax[c]) return vec2(0);
  float theta = std::atan2(kv.x, kv.y);
  vec2 d = dispersion(k, P.depth);
  float wnorm = d.y / k * dk * dk;
  float s = tma(P, d.x);
  float dir = glm::mix(0.5f / WPI, hasselmann(P, d.x, theta), 1.0f - P.spread) * std::exp(-(1.0f - P.detail) * (1.0f - P.detail) * k * k);
  glm::uvec2 h = glm::uvec2(u32(ix + P.seed.x + c * 7919), u32(iy + P.seed.y + c * 104729));
  return gaussian(hash2(h)) * std::sqrt(std::max(2.0f * s * dir * wnorm, 0.0f)) * P.scale;
}

// in-place radix-2 FFT with a positive exponent (the GPU's direction), no normalisation
void fft(cf* a, int n, int stride) {
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(a[i * stride], a[j * stride]);
  }
  for (int len = 2; len <= n; len <<= 1) {
    float ang = 2.0f * WPI / (float)len;
    cf wl(std::cos(ang), std::sin(ang));
    for (int i = 0; i < n; i += len) {
      cf w(1, 0);
      for (int j = 0; j < len / 2; j++) {
        cf u = a[(i + j) * stride], v = a[(i + j + len / 2) * stride] * w;
        a[(i + j) * stride] = u + v;
        a[(i + j + len / 2) * stride] = u - v;
        w *= wl;
      }
    }
  }
}

void buildSpectrum(const WaveParams& P) {
  for (int c = 0; c < CPU_CASCADES; c++)
    for (int j = 0; j < M; j++)
      for (int i = 0; i < M; i++) {
        int ix = i - M / 2, iy = j - M / 2;
        vec2 a = amplitude(P, c, ix, iy), b = amplitude(P, c, -ix, -iy);
        gH0[c][j * M + i][0] = cf(a.x, a.y);
        gH0[c][j * M + i][1] = cf(b.x, -b.y);
      }
}

// the field at time t (the shader's MODULATE, FFT and UNPACK on the CPU grid)
void buildField(const WaveParams& P, WaveField& F) {
  static cf A[M * M], B[M * M];
  for (int c = 0; c < CPU_CASCADES; c++) {
    float dk = 2.0f * WPI / P.tile[c];
    for (int j = 0; j < M; j++)
      for (int i = 0; i < M; i++) {
        vec2 kv = vec2((float)(i - M / 2), (float)(j - M / 2)) * dk;
        float k = glm::length(kv) + 1e-6f;
        vec2 ku = kv / k;
        float w = std::sqrt(WG * k * std::tanh(std::min(k * P.depth, 20.0f)));
        w = std::floor(w / P.omega0 + 0.5f) * P.omega0;
        cf m = std::polar(1.0f, w * P.timeWrapped);
        const cf* h0 = gH0[c][j * M + i];
        cf h = h0[0] * m + h0[1] * std::conj(m);
        cf ht = cf(0, w) * (h0[0] * m - h0[1] * std::conj(m));   // d/dt
        cf hi(-h.imag(), h.real());
        cf hx = hi * (ku.y * P.chop), hz = hi * (ku.x * P.chop);
        A[j * M + i] = hx + cf(0, 1) * h;      // real: displacement along u, imaginary: height
        B[j * M + i] = hz + cf(0, 1) * ht;     // real: displacement along v, imaginary: vertical velocity
      }
    for (cf* X : {A, B}) {
      for (int j = 0; j < M; j++) fft(X + j * M, M, 1);   // along the spectrum's x (pairs with v)
      for (int i = 0; i < M; i++) fft(X + i, M, M);       // along its y (pairs with u)
    }
    // X[j][i] now holds the field at (v = i, u = j): out(u, v) = sum S[y][x] e^{2 pi i (x v + y u) / M}
    for (int v = 0; v < M; v++)
      for (int u = 0; u < M; u++) {
        float sgn = ((u ^ v) & 1) ? -1.0f : 1.0f;
        cf a = A[u * M + v] * sgn, b = B[u * M + v] * sgn;
        int o = v * M + u;
        F.v[c][0][o] = a.real();
        F.v[c][1][o] = a.imag();
        F.v[c][2][o] = b.real();
        F.v[c][3][o] = b.imag();
      }
  }
}

// Catmull-Rom, wrapping; (u, v) in metres in the cascade's plane
vec4 catmullRom(float t) {
  float t2 = t * t, t3 = t2 * t;
  return vec4(-0.5f * t3 + t2 - 0.5f * t, 1.5f * t3 - 2.5f * t2 + 1.0f, -1.5f * t3 + 2.0f * t2 + 0.5f * t, 0.5f * t3 - 0.5f * t2);
}
vec4 sampleField(const WaveField& F, int c, double u, double v, float tile) {
  // (the GPU's maps are sampled with texel i's centre at (i + 0.5) / n: the drawn sea is the field half a GPU texel
  // back, so the CPU reads it there too)
  int n = gSettings.fftSize <= 128 ? 128 : gSettings.fftSize >= 512 ? 512 : 256;   // (render_water.cpp runFft)
  double shift = 0.5 * M / n;
  double fu = u / tile * M - shift, fv = v / tile * M - shift;
  double iu = std::floor(fu), iv = std::floor(fv);
  vec4 wu = catmullRom((float)(fu - iu)), wv = catmullRom((float)(fv - iv));
  int x0 = ((int)std::fmod(iu, (double)M) + M) % M, y0 = ((int)std::fmod(iv, (double)M) + M) % M;
  vec4 r(0);
  for (int j = 0; j < 4; j++) {
    int y = (y0 + j - 1 + M) % M;
    for (int i = 0; i < 4; i++) {
      int x = (x0 + i - 1 + M) % M, o = y * M + x;
      float w = wu[i] * wv[j];
      for (int k = 0; k < 4; k++) r[k] += F.v[c][k][o] * w;
    }
  }
  return r;
}
// the wave height (and vertical velocity) over planar point (u, v): finds the point whose displaced position lands here
vec2 heightAt(const WaveField& F, const WaveParams& P, double u, double v) {
  double u0 = u, v0 = v;
  for (int it = 0; it < 4; it++) {
    double du = 0, dv = 0;
    for (int c = 0; c < CPU_CASCADES; c++) {
      vec4 s = sampleField(F, c, u0, v0, P.tile[c]);
      du += s.x, dv += s.z;
    }
    u0 = u - du, v0 = v - dv;
  }
  vec2 h(0);
  for (int c = 0; c < CPU_CASCADES; c++) {
    vec4 s = sampleField(F, c, u0, v0, P.tile[c]);
    h += vec2(s.y, s.w);
  }
  return h;
}
// planets: the three planar projections of the sphere point blended by its normal (the renderer's triplanar)
vec3 triWeights(dvec3 n) {
  vec3 w = glm::pow(glm::abs(vec3(n)), vec3(8.0f));
  return w / std::max(w.x + w.y + w.z, 1e-6f);
}
// (the heights are blended with weights whose squares sum to 1, as water_common.glsl waterTriWaveWeights: the waves keep
// their height where projections overlap)
vec2 sphereHeight(const WaveField& F, const WaveParams& P, dvec3 ps, vec3 w) {
  vec2 h(0);
  vec3 wv = w / std::sqrt(std::max(glm::dot(w, w), 1e-6f));
  if (w.x > 0.01f) h += heightAt(F, P, ps.y, ps.z) * wv.x;
  if (w.y > 0.01f) h += heightAt(F, P, ps.z, ps.x) * wv.y;
  if (w.z > 0.01f) h += heightAt(F, P, ps.x, ps.y) * wv.z;
  return h;
}

void updateSea(Scene& sc) {
  gSea = Sea{};
  Entity* f = sc.get(sc.activeFrame);
  Terrain* t = f ? f->get<Terrain>() : nullptr;
  if (!t || !t->p.ocean) return;
  gSea.on = true;
  gSea.flat = t->p.shape == TerrainShape::Plane;
  gSea.level = gSea.flat ? t->p.seaLevel : t->p.radius + t->p.seaLevel;
}

// the sea state for this frame: wind (settings, or the weather's), smoothed
void updateParams(Scene& sc, double dt) {
  WaterSettings& S = gSettings;
  WaveParams& P = gParams;
  dvec3 focus = gFocusSet ? gFocus : engine().editorCam.pos;
  // the wind in the frame's plane: flat worlds' x/z; on a planet the cascades are planar projections of the planet
  // frame, so the wind's direction is taken in the dominant projection under the focus
  vec2 wind(std::cos(S.windHeading), std::sin(S.windHeading));
  wind *= S.windSpeed;
  float rainI = 0;
  if (S.weatherWind > 0) {
    dvec3 ww = env::windMeanAt(focus);   // (the slow wind: a sea answers the mean, not the gusts)
    if (glm::length(ww) > 0.05) {
      u32 fr = sc.planetAt(focus);
      Entity* fe = sc.get(fr ? fr : sc.activeFrame);
      WorldXf fx = fe ? sc.world(fe) : WorldXf{};
      dvec3 wl = glm::inverse(fx.rot) * ww;
      vec2 w2;
      Terrain* t = fe ? fe->get<Terrain>() : nullptr;
      if (!t || t->p.shape == TerrainShape::Plane) w2 = vec2((float)wl.x, (float)wl.z);
      else {
        dvec3 n = glm::normalize(fx.toLocal(focus));
        vec3 a = glm::abs(vec3(n));
        w2 = a.x >= a.y && a.x >= a.z ? vec2((float)wl.y, (float)wl.z) : a.y >= a.z ? vec2((float)wl.z, (float)wl.x) : vec2((float)wl.x, (float)wl.y);
      }
      wind = glm::mix(wind, w2, std::clamp(S.weatherWind, 0.0f, 1.0f));
    }
    WeatherType wt = env::weatherAt(focus, &rainI);
    if (wt != WeatherType::Rain && wt != WeatherType::Storm) rainI = 0;
  }
  float a = dt > 0 ? 1.0f - std::exp(-(float)dt / 8.0f) : 1.0f;
  if (glm::length(gWindSmooth) < 1e-4f) gWindSmooth = wind;
  gWindSmooth += (wind - gWindSmooth) * a;
  P.wind = gWindSmooth;
  P.rain = rainI;
  float U = std::max(0.5f, glm::length(gWindSmooth));
  P.windSpeed = U;
  // waves travel toward -k in the FFT's convention: the spectrum points into the wind so the sea runs downwind
  P.windAngle = std::atan2(gWindSmooth.y, gWindSmooth.x) + WPI;
  float F = std::max(100.0f, S.fetch);
  P.alpha = 0.076f * std::pow(U * U / (F * WG), 0.22f);
  P.peakOmega = 22.0f * std::pow(WG * WG / (U * F), 1.0f / 3.0f);
  P.depth = std::max(1.0f, S.depth);
  P.swell = S.swell;
  P.detail = S.detail;
  P.spread = S.spread;
  P.chop = S.choppiness;
  P.scale = std::max(0.0f, S.waveScale);
  // each cascade holds wave numbers up to index 16 of its tile (the next one takes over from there), so the CPU's 64-grid
  // has at least 4 samples per wave of the cascades it runs
  for (int c = 0; c < WATER_CASCADES; c++) {
    P.kmin[c] = c == 0 ? 0.0f : BAND * 2.0f * WPI / P.tile[c - 1];
    P.kmax[c] = c == WATER_CASCADES - 1 ? 1e9f : BAND * 2.0f * WPI / P.tile[c];
  }
  P.time = sc.time;
  P.omega0 = (float)(2.0 * PI / PERIOD);
  P.timeWrapped = (float)std::fmod(std::fmod(sc.time, PERIOD) + PERIOD, PERIOD);
  u64 k = 0x3a7e5;
  // (quantised so a slowly turning wind rebuilds the spectrum a few times a second, not every frame)
  for (float v : {P.alpha * 1e5f, P.peakOmega * 1e3f, U * 20.0f, P.windAngle * 200.0f, P.depth, P.swell * 100.0f, P.detail * 100.0f,
                  P.spread * 100.0f, P.scale * 100.0f})
    k = hashCombine(k, (u64)(i64)std::llround(v));
  P.key = k;
}

void frameUpdate(double dt) {
  Scene& sc = engine().scene;
  updateSea(sc);
  updateParams(sc, dt);
  gParams.on = gSettings.enabled;
  if (!gSettings.enabled || !gSea.on) {
    gFieldValid = false;
    return;
  }
  if (gParams.key != gSpecKey) {
    buildSpectrum(gParams);
    gSpecKey = gParams.key;
    gLastTime = -1e30;
  }
  if (gFieldValid && gLastTime == gParams.time) return;
  int back = 1 - gCur.load();
  buildField(gParams, gField[back]);
  gCur.store(back);
  gFieldValid = true;
  gLastTime = gParams.time;
}

// physics (physics.cpp OnStep): the wave surface under a body
bool physicsWaves(dvec3 p, dvec3& surface, vec3& normal, vec3& velocity) {
  WaveSample s;
  if (!waterSurfaceAt(p, s)) return false;
  surface = s.surface;
  normal = vec3(s.normal);
  velocity = s.velocity;
  return true;
}

}  // namespace

WaterSettings& waterSettings() { return gSettings; }
const WaveParams& waveParams() { return gParams; }
void waterSetFocus(dvec3 p) {
  gFocus = p;
  gFocusSet = true;
}

bool waterSurfaceAt(dvec3 p, WaveSample& out) {
  if (!gSea.on) return false;
  out = WaveSample{};
  const WaveParams& P = gParams;
  bool waves = gFieldValid;
  const WaveField& F = gField[gCur.load()];
  if (gSea.flat) {
    vec2 h = waves ? heightAt(F, P, p.x, p.z) : vec2(0);
    out.surface = dvec3(p.x, gSea.level + h.x, p.z);
    out.depth = out.surface.y - p.y;
    out.velocity = vec3(0, h.y, 0);
    if (waves) {
      const double e = 0.6;
      double hx = heightAt(F, P, p.x + e, p.z).x - heightAt(F, P, p.x - e, p.z).x;
      double hz = heightAt(F, P, p.x, p.z + e).x - heightAt(F, P, p.x, p.z - e).x;
      out.normal = glm::normalize(dvec3(-hx / (2 * e), 1.0, -hz / (2 * e)));
    }
    return true;
  }
  double r = glm::length(p);
  if (r < 1e-6) return false;
  dvec3 n = p / r;
  dvec3 ps = n * gSea.level;
  vec3 w = triWeights(n);
  vec2 h = waves ? sphereHeight(F, P, ps, w) : vec2(0);
  out.surface = n * (gSea.level + h.x);
  out.depth = gSea.level + h.x - r;
  out.velocity = vec3(n * (double)h.y);
  out.normal = n;
  if (waves) {
    dvec3 t1 = glm::normalize(glm::cross(n, std::abs(n.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), t2 = glm::cross(n, t1);
    const double e = 0.6;
    auto hAt = [&](dvec3 q) {
      dvec3 nq = glm::normalize(q);
      return (double)sphereHeight(F, P, nq * gSea.level, triWeights(nq)).x;
    };
    double d1 = hAt(ps + t1 * e) - hAt(ps - t1 * e), d2 = hAt(ps + t2 * e) - hAt(ps - t2 * e);
    out.normal = glm::normalize(n - t1 * (d1 / (2 * e)) - t2 * (d2 / (2 * e)));
  }
  return true;
}

double waterWaveHeight(dvec3 p) {
  WaveSample s;
  if (!waterSurfaceAt(p, s)) return 0;
  return gSea.flat ? s.surface.y - gSea.level : glm::length(s.surface) - gSea.level;
}

void registerWaterCommands();   // render_water.cpp

void registerWaterSim() {
  static bool done = false;
  if (done) return;
  done = true;
  registerWaterCommands();
  engine().addUpdateHook([](double dt) { frameUpdate(dt); });
  physics().water.waves = physicsWaves;
  registerCommand("water.waves", "water.waves [x y z]: the sea's wave height, normal and motion at a world point (default: the camera); the sea state", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 w = a.size() >= 4 ? dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3])) : engine().editorCam.pos;
    Entity* f = sc.get(sc.activeFrame);
    WorldXf fx = f ? sc.world(f) : WorldXf{};
    WaveSample s;
    bool ok = waterSurfaceAt(fx.toLocal(w), s);
    const WaveParams& P = gParams;
    return json{{"sea", ok}, {"height", ok ? waterWaveHeight(fx.toLocal(w)) : 0.0}, {"depth", s.depth}, {"surface", {s.surface.x, s.surface.y, s.surface.z}},
                {"normal", {s.normal.x, s.normal.y, s.normal.z}}, {"velocity", {s.velocity.x, s.velocity.y, s.velocity.z}},
                {"wind", {P.wind.x, P.wind.y}}, {"windSpeed", P.windSpeed}, {"peakWavelength", 2 * PI * WG / (P.peakOmega * P.peakOmega)},
                {"rain", P.rain}, {"time", P.time}};
  });
}

}  // namespace kosmos
