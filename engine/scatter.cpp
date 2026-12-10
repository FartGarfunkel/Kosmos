// scatter.cpp: foliage and props scattered over a terrain by rules (world.h: Scatter). See world.h for the overview.
//
// Tiles: flat worlds use square tiles of a power-of-two number of LOD0 terrain chunks (so they line up with the
// terrain's chunk grid); planets use a cube-sphere grid (six faces, tan-warped so cells are near-square). A tile is
// generated on the job pool from a snapshot of the terrain's field (generator + edits + shapers): candidate points come
// from a per-tile, per-instance RNG keyed by the terrain seed, the layer seed and the tile, so the same world always
// grows the same plants, and an edit only removes the plants it touches. Each candidate is snapped to the generator's
// surface, filtered (noise clumps, slope, altitude, water, material, roads, edits) and given a transform. Ready tiles
// upload one instance buffer and are drawn as one instanced batch (world_render.h) with frustum culling, distance
// thinning and wind; trees and rocks get static colliders near players and vehicles while playing.
#include <FastNoiseLite.h>
#include <imgui.h>

#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <unordered_set>

#include "app.h"
#include "assets.h"
#include "environment.h"
#include "world.h"
#include "worldgen.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

// ---- procedural meshes ----------------------------------------------------------------------------------------------
namespace {

struct Ico {
  std::vector<vec3> v;
  std::vector<uvec3> f;
};
Ico icosphere(int subdiv) {
  const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
  Ico m;
  m.v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
  for (auto& p : m.v) p = glm::normalize(p);
  m.f = {{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
         {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
  for (int s = 0; s < subdiv; s++) {
    std::unordered_map<u64, u32> mid;
    auto midpoint = [&](u32 a, u32 b) {
      u64 k = a < b ? (u64(a) << 32 | b) : (u64(b) << 32 | a);
      auto it = mid.find(k);
      if (it != mid.end()) return it->second;
      m.v.push_back(glm::normalize(m.v[a] + m.v[b]));
      return mid[k] = (u32)m.v.size() - 1;
    };
    std::vector<uvec3> nf;
    for (auto& f : m.f) {
      u32 a = midpoint(f.x, f.y), b = midpoint(f.y, f.z), c = midpoint(f.z, f.x);
      nf.insert(nf.end(), {{f.x, a, c}, {f.y, b, a}, {f.z, c, b}, {a, b, c}});
    }
    m.f = nf;
  }
  return m;
}

// a lumpy blob (leaves, bushes, rocks): flat-shaded so it reads as facets of foliage or stone
void addBlob(WMesh& out, vec3 c, vec3 radius, int subdiv, float lump, u64 seed, vec4 color, float colorJitter, u8 mat, float windPerY) {
  Ico ico = icosphere(subdiv);
  FastNoiseLite n;
  n.SetSeed((int)(seed % 100000));
  n.SetFrequency(1.3f);
  n.SetFractalType(FastNoiseLite::FractalType_FBm);
  n.SetFractalOctaves(2);
  std::vector<vec3> p(ico.v.size());
  for (size_t i = 0; i < ico.v.size(); i++) {
    vec3 d = ico.v[i];
    float k = 1.0f + lump * n.GetNoise(d.x * 1.7f, d.y * 1.7f, d.z * 1.7f);
    p[i] = c + d * radius * k;
  }
  Rng r(seed);
  for (auto& f : ico.f) {
    vec3 a = p[f.x], b = p[f.y], cc = p[f.z];
    vec3 nrm = glm::normalize(glm::cross(b - a, cc - a));
    float j = 1.0f + (float(r.uniform()) - 0.5f) * 2.0f * colorJitter;
    vec4 col(vec3(color) * j, color.a);
    u32 i0 = out.base();
    for (vec3 q : {a, b, cc}) out.add(q, nrm, vec2(0), col, mat, std::clamp(q.y * windPerY, 0.0f, 1.0f));
    out.tri(i0, i0 + 1, i0 + 2);
  }
}

// a tapered cylinder along y (trunks, branches, poles), smooth-shaded sides
void addCylinder(WMesh& out, vec3 a, vec3 b, float ra, float rb, int sides, vec4 color, u8 mat, float windPerY, bool caps = false) {
  vec3 ax = glm::normalize(b - a);
  vec3 e1 = glm::normalize(glm::cross(ax, std::abs(ax.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0))), e2 = glm::cross(ax, e1);
  u32 i0 = out.base();
  for (int s = 0; s <= sides; s++) {
    float t = float(TAU) * s / sides;
    vec3 d = e1 * std::cos(t) + e2 * std::sin(t);
    vec3 pa = a + d * ra, pb = b + d * rb;
    out.add(pa, d, vec2(float(s) / sides, 0), color, mat, std::clamp(pa.y * windPerY, 0.0f, 1.0f));
    out.add(pb, d, vec2(float(s) / sides, 1), color, mat, std::clamp(pb.y * windPerY, 0.0f, 1.0f));
  }
  for (int s = 0; s < sides; s++) out.quad(i0 + s * 2, i0 + s * 2 + 2, i0 + s * 2 + 3, i0 + s * 2 + 1);
  if (caps) {
    u32 c = out.base();
    out.add(b, ax, vec2(0), color, mat, std::clamp(b.y * windPerY, 0.0f, 1.0f));
    for (int s = 0; s < sides; s++) {
      float t0 = float(TAU) * s / sides, t1 = float(TAU) * (s + 1) / sides;
      u32 k = out.base();
      out.add(b + (e1 * std::cos(t0) + e2 * std::sin(t0)) * rb, ax, vec2(0), color, mat, std::clamp(b.y * windPerY, 0.0f, 1.0f));
      out.add(b + (e1 * std::cos(t1) + e2 * std::sin(t1)) * rb, ax, vec2(0), color, mat, std::clamp(b.y * windPerY, 0.0f, 1.0f));
      out.tri(c, k, k + 1);
    }
  }
}

// a cone of foliage (conifer tiers), closed underneath
void addCone(WMesh& out, float y0, float h, float r, int sides, vec4 color, float windPerY, float twist) {
  u32 tip = out.base();
  out.add(vec3(0, y0 + h, 0), vec3(0, 1, 0), vec2(0), color * vec4(1.15f, 1.15f, 1.15f, 1), WMAT_FOLIAGE, std::clamp((y0 + h) * windPerY, 0.0f, 1.0f));
  float slope = r / h;
  for (int s = 0; s <= sides; s++) {
    float t = float(TAU) * s / sides + twist;
    vec3 d(std::cos(t), 0, std::sin(t));
    float droop = (s % 2) ? -0.25f : 0.0f;   // a ragged lower edge
    out.add(vec3(d * r) + vec3(0, y0 + droop, 0), glm::normalize(d + vec3(0, slope, 0)), vec2(0), color * vec4(0.8f, 0.8f, 0.8f, 1),
            WMAT_FOLIAGE, std::clamp(y0 * windPerY, 0.0f, 1.0f));
  }
  for (int s = 0; s < sides; s++) out.tri(tip, tip + 2 + s, tip + 1 + s);
  u32 c = out.base();
  out.add(vec3(0, y0 + 0.2f, 0), vec3(0, -1, 0), vec2(0), color * vec4(0.5f, 0.5f, 0.5f, 1), WMAT_FOLIAGE, std::clamp(y0 * windPerY, 0.0f, 1.0f));
  for (int s = 0; s < sides; s++) out.tri(c, tip + 1 + s, tip + 2 + s);
}

void grassTuft(WMesh& m) {
  Rng r(77);
  const int blades = 11;
  for (int b = 0; b < blades; b++) {
    float a = float(r.uniform() * TAU), dist = float(std::sqrt(r.uniform())) * 0.14f;
    vec3 base(std::cos(a) * dist, 0, std::sin(a) * dist);
    float H = 0.3f + float(r.uniform()) * 0.38f, Wd = 0.03f + float(r.uniform()) * 0.022f;
    float face = float(r.uniform() * TAU), leanA = float(r.uniform() * TAU), lean = 0.12f + float(r.uniform()) * 0.3f;
    vec3 fn(std::cos(face), 0, std::sin(face)), side(-fn.z, 0, fn.x), leanDir(std::cos(leanA), 0, std::sin(leanA));
    u32 i0 = m.base();
    const int L = 4;
    for (int k = 0; k <= L; k++) {
      float f = float(k) / L;
      vec3 c = base + leanDir * (lean * H * f * f) + vec3(0, H * f, 0);
      float w = Wd * (1 - f * f);
      vec4 col(0.42f + 0.58f * f, 0.45f + 0.55f * f, 0.4f + 0.6f * f, f);
      vec3 n = glm::normalize(fn + vec3(0, 0.6f, 0) - leanDir * 0.3f);
      float wind = std::pow(f, 1.5f);
      if (k < L) {
        m.add(c - side * w, n, vec2(0, f), col, WMAT_FOLIAGE, wind);
        m.add(c + side * w, n, vec2(1, f), col, WMAT_FOLIAGE, wind);
      } else m.add(c, n, vec2(0.5f, 1), col, WMAT_FOLIAGE, wind);
    }
    for (int k = 0; k < L - 1; k++) m.quad(i0 + k * 2, i0 + k * 2 + 1, i0 + k * 2 + 3, i0 + k * 2 + 2);
    m.tri(i0 + (L - 1) * 2, i0 + (L - 1) * 2 + 1, i0 + L * 2);
  }
}

void buildKind(ScatterKind k, bool lo, WMesh& m) {
  const vec4 bark(0.36f, 0.26f, 0.18f, 1);
  switch (k) {
    case ScatterKind::Grass: grassTuft(m); break;
    case ScatterKind::Bush:
      if (lo) addBlob(m, vec3(0, 0.45f, 0), vec3(0.8f, 0.6f, 0.8f), 0, 0.2f, 11, vec4(0.20f, 0.34f, 0.12f, 1), 0.15f, WMAT_FOLIAGE, 0.5f);
      else
        for (int i = 0; i < 3; i++) {
          Rng r(100 + i);
          vec3 c(float(r.uniform() - 0.5) * 0.7f, 0.35f + float(r.uniform()) * 0.3f, float(r.uniform() - 0.5) * 0.7f);
          addBlob(m, c, vec3(0.45f + float(r.uniform()) * 0.2f), 1, 0.25f, 200 + i, vec4(0.20f, 0.34f, 0.12f, 1), 0.18f, WMAT_FOLIAGE, 0.5f);
        }
      break;
    case ScatterKind::Conifer: {
      const vec4 needles(0.09f, 0.20f, 0.10f, 1);
      addCylinder(m, vec3(0), vec3(0, 7.4f, 0), 0.2f, 0.05f, lo ? 4 : 6, bark, WMAT_BARK, 1 / 9.0f);
      int tiers = lo ? 2 : 5;
      for (int t = 0; t < tiers; t++) {
        float f = float(t) / tiers;
        float y0 = 1.3f + f * 5.6f, h = lo ? 3.6f : 2.3f, r = 2.2f * (1 - f * 0.8f);
        addCone(m, y0, h, r, lo ? 6 : 9, needles * vec4(0.9f + 0.1f * t, 0.9f + 0.1f * t, 0.9f + 0.1f * t, 1), 1 / 9.0f, 0.4f * t);
      }
      break;
    }
    case ScatterKind::Broadleaf: {
      const vec4 leaves(0.17f, 0.32f, 0.11f, 1);
      addCylinder(m, vec3(0), vec3(0, 4.2f, 0), 0.28f, 0.14f, lo ? 4 : 7, bark, WMAT_BARK, 1 / 8.0f);
      if (lo) addBlob(m, vec3(0, 5.0f, 0), vec3(2.6f, 2.1f, 2.6f), 0, 0.15f, 31, leaves, 0.12f, WMAT_FOLIAGE, 1 / 8.0f);
      else {
        addCylinder(m, vec3(0, 3.0f, 0), vec3(1.3f, 4.6f, 0.3f), 0.12f, 0.05f, 5, bark, WMAT_BARK, 1 / 8.0f);
        addCylinder(m, vec3(0, 3.3f, 0), vec3(-1.0f, 4.8f, -0.7f), 0.11f, 0.05f, 5, bark, WMAT_BARK, 1 / 8.0f);
        Rng r(41);
        for (int i = 0; i < 6; i++) {
          float a = float(i) / 6 * float(TAU) + float(r.uniform()) * 0.5f, d = i == 0 ? 0.0f : 1.2f + float(r.uniform()) * 0.5f;
          vec3 c(std::cos(a) * d, 4.9f + float(r.uniform()) * 1.4f - (i == 0 ? -0.6f : 0.0f), std::sin(a) * d);
          addBlob(m, c, vec3(1.3f + float(r.uniform()) * 0.6f), 1, 0.22f, 300 + i, leaves, 0.18f, WMAT_FOLIAGE, 1 / 8.0f);
        }
      }
      break;
    }
    case ScatterKind::Rock:
      addBlob(m, vec3(0, 0.15f, 0), vec3(1.0f, 0.62f, 0.85f), lo ? 1 : 2, 0.35f, 501, vec4(0.85f, 0.85f, 0.85f, 1), 0.06f, WMAT_ROCK, 0);
      break;
    case ScatterKind::Model:
    case ScatterKind::Flora: break;   // a glTF model / a species provider's mesh
  }
}

// ---- tiles ----------------------------------------------------------------------------------------------------------
// cube-sphere faces: axis a = face/2, sign by face%2; (u, v) on the face's other two axes, tan-warped
const int kUAxis[3] = {2, 0, 0}, kVAxis[3] = {1, 2, 1};
dvec3 cubeDir(int face, double u, double v) {
  int a = face / 2;
  dvec3 p(0);
  p[a] = face % 2 ? -1.0 : 1.0;
  p[kUAxis[a]] = std::tan(u * PI * 0.25);
  p[kVAxis[a]] = std::tan(v * PI * 0.25);
  return glm::normalize(p);
}
void dirToFace(dvec3 d, int& face, double& u, double& v) {
  dvec3 ad = glm::abs(d);
  int a = ad.x >= ad.y && ad.x >= ad.z ? 0 : ad.y >= ad.z ? 1 : 2;
  face = a * 2 + (d[a] < 0 ? 1 : 0);
  u = std::atan(d[kUAxis[a]] / ad[a]) * 4.0 / PI;
  v = std::atan(d[kVAxis[a]] / ad[a]) * 4.0 / PI;
}

struct TileId {
  int face = -1;   // -1: flat
  i64 x = 0, z = 0;
  u64 key() const {
    if (face < 0) return (u64(x) & 0xfffffffULL) << 28 | (u64(z) & 0xfffffffULL);
    return (1ULL << 63) | (u64(face) << 56) | (u64(x) & 0xfffffffULL) << 28 | (u64(z) & 0xfffffffULL);
  }
};

struct TileGeom {   // where a tile is (terrain-local); thread-safe value
  TileId id;
  bool plane = true;
  double T = 16, R = 1;   // flat: tile size; sphere: radius
  int N = 1;              // sphere: tiles per face side
  dvec3 origin{0};
  double area = 0;
  dvec3 point(double s, double t) const {
    if (plane) return dvec3((id.x + s) * T, 0, (id.z + t) * T);
    double du = 2.0 / N;
    return cubeDir(id.face, -1 + (id.x + s) * du, -1 + (id.z + t) * du) * R;
  }
};

TileGeom tileGeom(TileId id, bool plane, double T, double R) {
  TileGeom g;
  g.id = id, g.plane = plane, g.T = T, g.R = R;
  if (!plane) g.N = std::max(1, (int)std::ceil(R * PI * 0.5 / T));
  g.origin = g.point(0.5, 0.5);
  if (plane) g.area = T * T;
  else {
    dvec3 a = g.point(0, 0), b = g.point(1, 0), c = g.point(1, 1), d = g.point(0, 1);
    g.area = glm::length(glm::cross(b - a, d - a)) * 0.5 + glm::length(glm::cross(b - c, d - c)) * 0.5;
  }
  return g;
}

TileId tileAt(dvec3 q, bool plane, double T, int N) {
  TileId id;
  if (plane) {
    id.x = (i64)std::floor(q.x / T);
    id.z = (i64)std::floor(q.z / T);
    return id;
  }
  double u, v;
  dirToFace(glm::normalize(q), id.face, u, v);
  id.x = std::clamp((i64)std::floor((u + 1) * 0.5 * N), (i64)0, (i64)N - 1);
  id.z = std::clamp((i64)std::floor((v + 1) * 0.5 * N), (i64)0, (i64)N - 1);
  return id;
}

// Ported from godot_voxel terrain/instancing/voxel_instance_generator.cpp (LinearFalloffRange) (MIT, Copyright (c)
// 2016-2024 Marc Gilleron): discard outside [min, max], thin out quadratically across the falloff bands (density is
// points per square metre, so the square reads as an even gradient over a surface).
struct LinearFalloffRange {
  float min0, min1, max0, max1, minFalloff, maxFalloff;
  LinearFalloffRange(float mn, float mx, float fMin, float fMax)
      : min0(mn), min1(mn + fMin), max0(mx - fMax), max1(mx), minFalloff(std::max(fMin, 1e-4f)), maxFalloff(std::max(fMax, 1e-4f)) {}
  bool discard(float v, float rnd) const {
    if (v < min0 || v > max1) return true;
    if (v < min1) {
      float d = (v - min0) / minFalloff;
      return rnd > d * d;
    }
    if (v > max0) {
      float d = (max1 - v) / maxFalloff;
      return rnd > d * d;
    }
    return false;
  }
};

std::mutex g_speciesMu;
ScatterSpeciesProvider g_species;   // Flora layers (scatterSetSpeciesProvider)
ScatterSpeciesProvider speciesProvider() {
  std::lock_guard lk(g_speciesMu);
  return g_species;
}

struct LayerParams {   // what a placement job needs from the component (a copy)
  ScatterKind kind = ScatterKind::Grass;
  std::string species;                       // Flora
  std::function<bool(const std::string&, const PlanetGen&, dvec3, dvec3, float)> keep;
  u64 seed = 1;
  float density = 1, minSlope = 0, maxSlope = 90, slopeFalloff = 0, minAlt = -1e4f, maxAlt = 1e4f, altFalloff = 0;
  bool aboveWater = true;
  float noiseScale = 0, noiseThreshold = 0, noiseFalloff = 0;
  float scaleMin = 1, scaleMax = 1, align = 0, sink = 0, colorVariation = 0;
  bool randomYaw = true;
  vec3 tint{1};
  u64 matMask = 0;   // 0 = any
  int biome = -1;    // (worldgen)
  bool cave = false;
  vec2 caveDepth{8, 120};
  std::shared_ptr<const std::unordered_set<u64>> hidden;
};

struct TileResult {
  u64 key = 0;
  u32 version = 0;
  dvec3 origin{0};
  std::vector<WInstance> inst;
  std::vector<u64> ids;   // stable instance ids (worldgen: promotion to entities)
  vec3 bmin{0}, bmax{0};
  double ms = 0;
  int candidates = 0;
};
struct Shared {
  std::mutex mu;
  std::vector<TileResult> results;
  std::atomic<int> inFlight{0};
  std::atomic<bool> alive{true};
};

// the ground under a base-surface point: the height function, then the generator's SDF searched along "up" and
// bisected. Searching for the first solid->air crossing going up is ported from godot_voxel's
// snap_surface_points_from_generator_sdf (voxel_instance_generator.cpp, MIT, Copyright (c) 2016-2024 Marc Gilleron).
bool snapToGround(const PlanetGen& gen, dvec3 q, dvec3 up, dvec3& out) {
  const PlanetParams& P = gen.params();
  double h0 = gen.flat() ? gen.heightAt(q) : gen.height(glm::normalize(q));
  dvec3 mid = q + up * h0;
  const int K = 7;
  double D = P.warp * 22.0 + P.detailHeight * 2.0 + 3.0, step = 2 * D / (K - 1);
  float prev = gen.density(mid - up * D, nullptr);
  for (int j = 1; j < K; j++) {
    dvec3 p = mid + up * (-D + step * j);
    float d = gen.density(p, nullptr);
    if (prev < 0 && d >= 0) {   // solid below, air above: bisect between the two samples
      double a = -D + step * (j - 1), b = -D + step * j;
      for (int k = 0; k < 6; k++) {
        double m = (a + b) * 0.5;
        (gen.density(mid + up * m, nullptr) < 0 ? a : b) = m;
      }
      out = mid + up * ((a + b) * 0.5);
      return true;
    }
    prev = d;
  }
  return false;
}

void placeTile(const LayerParams& L, const TerrainField& F, const TileGeom& g, TileResult& r) {
  const PlanetGen& gen = *F.gen;
  const PlanetParams& P = gen.params();
  bool plane = gen.flat();
  u64 tileSeed = hashCombine(hashCombine(P.seed, L.seed * 0x9E3779B97F4A7C15ULL + (u64)L.kind), g.id.key());
  Rng tr(tileSeed);
  int n = (int)std::floor(L.density * g.area + tr.uniform());
  r.candidates = n;
  r.origin = g.origin;
  if (n <= 0) return;
  // the tile's box (with room for its relief) for picking edits and shapers
  double reachUp = P.maxHeight + 10, reachDown = P.maxDepth + 10;
  dvec3 lo, hi;
  if (plane) lo = dvec3(g.id.x * g.T, -reachDown, g.id.z * g.T), hi = dvec3((g.id.x + 1) * g.T, reachUp, (g.id.z + 1) * g.T);
  else {
    lo = dvec3(1e300), hi = dvec3(-1e300);
    for (double s : {0.0, 1.0})
      for (double t : {0.0, 1.0}) {
        dvec3 c = g.point(s, t), u = glm::normalize(c);
        lo = glm::min(lo, glm::min(c + u * reachUp, c - u * reachDown));
        hi = glm::max(hi, glm::max(c + u * reachUp, c - u * reachDown));
      }
  }
  bool shaped = false;
  for (auto& s : F.shapers()) shaped |= s->touches(lo, hi);
  // (worldgen) a biome's layer: nothing to do in tiles where its biome is nowhere (9 probes)
  if (L.biome >= 0 && gen.hasBiomes()) {
    bool any = false;
    for (int j = 0; j < 9 && !any; j++) {
      BiomeHit h = gen.biome(g.point(0.05 + 0.45 * (j % 3), 0.05 + 0.45 * (j / 3)));
      any = h.biome == L.biome || h.second == L.biome;
    }
    if (!any) return;
  }
  FastNoiseLite noise;
  if (L.noiseScale > 0) {
    noise.SetSeed((int)(hashCombine(P.seed, L.seed) % 1000003));
    noise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    noise.SetFrequency(1.0f);
    noise.SetFractalType(FastNoiseLite::FractalType_FBm);
    noise.SetFractalOctaves(3);
  }
  LinearFalloffRange slopeF(L.minSlope, L.maxSlope, L.minSlope > 0 ? L.slopeFalloff : 0, L.slopeFalloff);
  LinearFalloffRange altF(L.minAlt, L.maxAlt, L.altFalloff, L.altFalloff);
  r.bmin = vec3(1e30f), r.bmax = vec3(-1e30f);
  for (int k = 0; k < n; k++) {
    Rng ri(hashCombine(tileSeed, (u64)k));   // per instance: a rejection never moves the others
    double s = ri.uniform(), t = ri.uniform();
    float rNoise = (float)ri.uniform(), rSlope = (float)ri.uniform(), rAlt = (float)ri.uniform(), rScale = (float)ri.uniform();
    float rYaw = (float)ri.uniform(), rCol = (float)ri.uniform(), rFade = (float)ri.uniform(), rKeep = (float)ri.uniform();
    dvec3 q = g.point(s, t), up = plane ? dvec3(0, 1, 0) : glm::normalize(q);
    // clumps: godot_voxel's noise filter (threshold, quadratic falloff)
    if (L.noiseScale > 0) {
      dvec3 nq = q / (double)L.noiseScale;
      float nv = noise.GetNoise(nq.x, nq.y, nq.z) - L.noiseThreshold;
      if (L.noiseFalloff <= 0 ? nv <= 0 : (nv < 0 || rNoise > sq(nv / L.noiseFalloff))) continue;
    }
    u64 iid = hashCombine(tileSeed, (u64)k * 2 + 1);
    if (L.hidden && L.hidden->count(iid)) continue;   // (worldgen) promoted to an entity
    if (L.biome >= 0 && !L.cave) {
      BiomeHit h = gen.biome(q);
      if (h.biome != L.biome && h.second != L.biome) continue;
    }
    dvec3 p;
    if (L.cave) {   // (worldgen) cave floors: scan down the column for air over rock, pick one of the floors
      double h0 = plane ? gen.heightAt(q) : gen.height(up);
      dvec3 floors[8];
      int nf = 0;
      double stepD = 2.0;
      float prev = gen.density(q + up * (h0 - L.caveDepth.x), nullptr);
      for (double dd = L.caveDepth.x + stepD; dd <= L.caveDepth.y && nf < 8; dd += stepD) {
        float cur = gen.density(q + up * (h0 - dd), nullptr);
        if (prev > 0 && cur <= 0) {
          double a = dd - stepD, b = dd;   // a: air, b: rock
          for (int it = 0; it < 6; it++) {
            double m = (a + b) * 0.5;
            (gen.density(q + up * (h0 - m), nullptr) > 0 ? a : b) = m;
          }
          floors[nf++] = q + up * (h0 - (a + b) * 0.5);
        }
        prev = cur;
      }
      if (!nf) continue;
      p = floors[std::min(nf - 1, int(rKeep * nf))];
    } else {
      if (!snapToGround(gen, q, up, p)) continue;
      double alt = gen.altitude(p);
      if (L.aboveWater && P.ocean && alt < P.seaLevel + 0.2) continue;
      if (altF.discard((float)alt, rAlt)) continue;
    }
    const double e = 0.2;
    float d0 = gen.density(p, nullptr);
    dvec3 nrm(gen.density(p + dvec3(e, 0, 0), nullptr) - d0, gen.density(p + dvec3(0, e, 0), nullptr) - d0, gen.density(p + dvec3(0, 0, e), nullptr) - d0);
    nrm = glm::length(nrm) > 1e-9 ? glm::normalize(nrm) : up;
    float slope = (float)glm::degrees(std::acos(std::clamp(glm::dot(nrm, up), -1.0, 1.0)));
    if (slopeF.discard(slope, rSlope)) continue;
    if (L.matMask && !L.cave) {
      u8 m = gen.materialAt(p - up * 0.05, nullptr);
      if (!(L.matMask & (1ULL << (m & 63)))) continue;
    }
    if (shaped && F.shapedWeight(p) > 0.02f) continue;   // roads, rivers
    if (F.editedAt(p, 0.3)) continue;   // nothing grows where the ground was dug, built up or painted (live or baked)
    if (L.keep && !L.keep(L.species, gen, p, up, rKeep)) continue;   // Flora: the species' biome niche
    float scale = glm::mix(L.scaleMin, L.scaleMax, rScale);
    dvec3 axis = glm::normalize(glm::mix(up, nrm, (double)std::clamp(L.align, 0.0f, 1.0f)));
    quat rot = glm::rotation(vec3(0, 1, 0), vec3(axis));
    if (L.randomYaw) rot = rot * glm::angleAxis(rYaw * float(TAU), vec3(0, 1, 0));
    dvec3 foot = p - axis * (double)(L.sink * scale);
    WInstance wi;
    vec3 rel = vec3(foot - g.origin);
    wi.posScale = vec4(rel, scale);
    wi.rot = vec4(rot.x, rot.y, rot.z, rot.w);
    float v = 1.0f + (rCol - 0.5f) * 2.0f * L.colorVariation;
    vec3 hue = L.tint * vec3(v, v * (1.0f + (rFade - 0.5f) * L.colorVariation * 0.6f), v);
    wi.tint = vec4(hue, rFade);
    r.inst.push_back(wi);
    r.ids.push_back(iid);
    r.bmin = glm::min(r.bmin, rel);
    r.bmax = glm::max(r.bmax, rel);
  }
}

}  // namespace

// ---- runtime --------------------------------------------------------------------------------------------------------
struct ScatterRt {
  struct Tile {
    TileId id;
    dvec3 origin{0};
    u32 gpu = 0;
    u32 count = 0;
    std::vector<WInstance> inst;   // kept for colliders
    std::vector<u64> ids;          // (worldgen) stable instance ids
    vec3 center{0};
    float radius = 0;
    bool ready = false, queued = false;
    u32 version = 1, built = 0;
    double lastWanted = 0, dist = 0;
  };
  Entity* self = nullptr;
  u32 terrain = 0;
  WorldXf xf;
  bool plane = true;
  double T = 16, R = 1;
  int N = 1;
  std::unordered_map<u64, Tile> tiles;
  std::shared_ptr<Shared> sh = std::make_shared<Shared>();
  TerrainField field;              // last seen (edits/shapers diffs)
  std::string paramsKey;           // the terrain settings the tiles were made with
  u32 meshHi = 0, meshLo = 0;
  float meshRadius = 1;
  ScatterKind meshKind = ScatterKind::Model;
  std::string meshSpecies;         // Flora: the species (and terrain settings) the meshes were grown for
  vec3 meshBmin{-0.5f, 0, -0.5f}, meshBmax{0.5f, 1, 0.5f};
  ModelRef model;
  u32 version = 1;
  LayerParams lp;
  std::vector<dvec3> lookPrev, lookVel;   // cameras last frame (look-ahead)
  double lookTime = 0;
  std::string matKey = "\x01";   // the materials string the mask was made from
  u64 matMask = 0;
  double genMs = 0;
  int genCount = 0;
  const PlanetGen* pjGen = nullptr;   // (worldgen) the terrain settings string, made once per generator
  std::string pj;
  std::vector<std::pair<dvec3, double>> walkViewers;   // the last tile walk's viewers, when, and what it left queued
  double walkTime = -1e9;
  int walkPending = 1;
  // colliders: (tile key, instance) -> body
  std::unordered_map<u64, std::unordered_map<u32, BodyId>> bodies;
  u32 physGen = 0;
  std::unordered_map<int, ShapePtr> shapes;   // by scale bucket
  void freeTile(Tile& t) {
    if (t.gpu) wrDestroyInstances(t.gpu);
    t.gpu = 0;
  }
};

static std::unordered_set<Scatter*>& layers() {
  static std::unordered_set<Scatter*> s;
  return s;
}

void scatterPreset(Scatter& s, ScatterKind k) {
  Scatter d;   // defaults
  s.kind = k;
  s.density = d.density, s.maxDistance = d.maxDistance, s.fadeStart = d.fadeStart, s.lodDistance = d.lodDistance;
  s.materials = "soil", s.minSlope = 0, s.maxSlope = 32, s.slopeFalloff = 6;
  s.noiseScale = 0, s.noiseThreshold = 0, s.noiseFalloff = 0.3f;
  s.scaleMin = 0.8f, s.scaleMax = 1.25f, s.alignToNormal = 0.5f, s.sink = 0.03f, s.colorVariation = 0.15f;
  s.castShadows = false, s.wind = 1, s.collider = ScatterCollider::None, s.colliderRange = 40;
  switch (k) {
    case ScatterKind::Grass:
      s.density = 2.5f, s.maxDistance = 60, s.fadeStart = 0.55f, s.alignToNormal = 0.6f, s.sink = 0.02f, s.scaleMin = 0.75f, s.scaleMax = 1.35f;
      s.noiseScale = 40, s.noiseThreshold = -0.45f, s.noiseFalloff = 0.35f;
      break;
    case ScatterKind::Bush:
      s.density = 0.03f, s.maxDistance = 160, s.fadeStart = 0.8f, s.lodDistance = 45, s.castShadows = true, s.wind = 0.5f;
      s.scaleMin = 0.6f, s.scaleMax = 1.5f, s.sink = 0.15f, s.alignToNormal = 0.3f;
      break;
    case ScatterKind::Conifer:
      s.density = 0.006f, s.maxDistance = 700, s.fadeStart = 0.85f, s.lodDistance = 110, s.castShadows = true, s.wind = 0.35f;
      s.materials = "soil,snow", s.maxSlope = 30, s.scaleMin = 0.7f, s.scaleMax = 1.5f, s.alignToNormal = 0.05f, s.sink = 0.3f;
      s.noiseScale = 260, s.noiseThreshold = -0.05f, s.noiseFalloff = 0.35f;
      s.collider = ScatterCollider::Trunk, s.colliderRadius = 0.25f, s.colliderHeight = 6;
      break;
    case ScatterKind::Broadleaf:
      s.density = 0.004f, s.maxDistance = 600, s.fadeStart = 0.85f, s.lodDistance = 100, s.castShadows = true, s.wind = 0.4f;
      s.maxSlope = 25, s.scaleMin = 0.75f, s.scaleMax = 1.35f, s.alignToNormal = 0.05f, s.sink = 0.3f;
      s.noiseScale = 200, s.noiseThreshold = 0.1f, s.noiseFalloff = 0.3f;
      s.collider = ScatterCollider::Trunk, s.colliderRadius = 0.32f, s.colliderHeight = 4.5f;
      break;
    case ScatterKind::Rock:
      s.density = 0.006f, s.maxDistance = 320, s.fadeStart = 0.8f, s.lodDistance = 60, s.castShadows = true, s.wind = 0;
      s.materials = "", s.maxSlope = 60, s.scaleMin = 0.35f, s.scaleMax = 2.2f, s.alignToNormal = 0.8f, s.sink = 0.25f, s.colorVariation = 0.1f;
      s.noiseScale = 120, s.noiseThreshold = -0.2f, s.noiseFalloff = 0.4f;
      s.collider = ScatterCollider::Sphere, s.colliderRadius = 0.6f;
      break;
    case ScatterKind::Model:
      s.density = 0.01f, s.maxDistance = 300, s.fadeStart = 0.85f, s.castShadows = true, s.wind = 0.3f, s.materials = "";
      s.collider = ScatterCollider::Box;
      break;
    case ScatterKind::Flora:   // a procedural species (the life subsystem sets the rest from the species)
      s.density = 0.004f, s.maxDistance = 500, s.fadeStart = 0.85f, s.lodDistance = 90, s.castShadows = true, s.wind = 0.4f;
      s.materials = "", s.maxSlope = 30, s.alignToNormal = 0.05f, s.sink = 0.2f;
      s.collider = ScatterCollider::Trunk, s.colliderRadius = 0.3f, s.colliderHeight = 5;
      break;
  }
}
void scatterSetSpeciesProvider(ScatterSpeciesProvider p) {
  {
    std::lock_guard lk(g_speciesMu);
    g_species = std::move(p);
  }
  for (Scatter* s : layers()) {   // grown and placed again with the new provider
    if (!s->rt || s->kind != ScatterKind::Flora) continue;
    s->rt->meshSpecies.clear();
    s->rt->version++;
    for (auto& [k, t] : s->rt->tiles) t.version = s->rt->version;
  }
}

Scatter::Scatter() = default;
Scatter::~Scatter() {
  layers().erase(this);
  if (rt) {
    rt->sh->alive = false;
    for (auto& [k, t] : rt->tiles) rt->freeTile(t);
    if (rt->meshHi) wrDestroyMesh(rt->meshHi);
    if (rt->meshLo && rt->meshLo != rt->meshHi) wrDestroyMesh(rt->meshLo);
    if (physics().ready() && physics().generation() == rt->physGen)
      for (auto& [k, m] : rt->bodies)
        for (auto& [i, b] : m) physics().remove(b);
    delete rt;
  }
}
void Scatter::onAdd(Scene&) {
  if (!rt) rt = new ScatterRt();
  layers().insert(this);
}
void Scatter::onRemove(Scene& s) {
  layers().erase(this);
  if (!rt) return;
  if (physics().ready() && physics().generation() == rt->physGen)
    for (auto& [k, m] : rt->bodies)
      for (auto& [i, b] : m) physics().remove(b);
  rt->bodies.clear();
  for (auto& [k, t] : rt->tiles) rt->freeTile(t);
  rt->tiles.clear();
  (void)s;
}
void Scatter::onEdited(Scene&, const Field& f) {
  if (f.name == "kind") scatterPreset(*this, kind);
  if (!rt) return;
  rt->version++;
  for (auto& [k, t] : rt->tiles) t.version = rt->version;
}

static u64 materialMask(const std::string& list) {
  u64 m = 0;
  std::string cur;
  auto flush = [&] {
    if (cur.empty()) return;
    if (cur == "grass") cur = "soil";   // grass is painted on soil (voxel.glsl)
    int id = materials().find(cur);
    if (id > 0 || cur == "air") m |= 1ULL << (id & 63);
    else KWARN("scatter: unknown material '%s'", cur.c_str());
    cur.clear();
  };
  for (char c : list) {
    if (c == ',' || c == ' ' || c == ';') flush();
    else cur += (char)std::tolower((unsigned char)c);
  }
  flush();
  return m;
}

static Entity* terrainOf(const Scene& sc, Entity* e) {
  for (Entity* p = e; p; p = sc.get(p->parent))
    if (p->get<Terrain>()) return p;
  return nullptr;
}

void scatterInvalidate(u32 terrainEntity, dvec3 lo, dvec3 hi) {
  for (Scatter* s : layers()) {
    if (!s->rt || s->rt->terrain != terrainEntity) continue;
    ScatterRt& r = *s->rt;
    for (auto& [k, t] : r.tiles) {
      double ext = r.plane ? r.T : r.T * 1.5;
      if (t.origin.x + ext < lo.x || t.origin.x - ext > hi.x || t.origin.z + ext < lo.z || t.origin.z - ext > hi.z) continue;
      if (!r.plane && (t.origin.y + ext < lo.y || t.origin.y - ext > hi.y)) continue;
      t.version = ++r.version;
    }
  }
}

void scatterNear(const Scatter& s, dvec3 local, double radius, std::vector<ScatterInstance>& out) {
  if (!s.rt) return;
  const ScatterRt& R = *s.rt;
  for (auto& [k, t] : R.tiles) {
    if (!t.ready || glm::distance(t.origin, local) > radius + R.T * 1.5) continue;
    for (u32 i = 0; i < t.count && i < t.ids.size(); i++) {
      const WInstance& wi = t.inst[i];
      dvec3 p = t.origin + dvec3(vec3(wi.posScale));
      if (glm::distance(p, local) > radius) continue;
      out.push_back({t.ids[i], p, quat(wi.rot.w, wi.rot.x, wi.rot.y, wi.rot.z), wi.posScale.w, vec3(wi.tint)});
    }
  }
}
bool scatterBuildMesh(const Scatter& s, const PlanetParams& P, bool lo, WMesh& out) {
  if (s.kind == ScatterKind::Model) return false;
  if (s.kind == ScatterKind::Flora) {
    auto prov = speciesProvider();
    if (!prov.mesh || s.species.empty()) return false;
    return prov.mesh(s.species, P, lo, out) && !out.empty();
  }
  buildKind(s.kind, lo, out);
  return !out.empty();
}
double scatterGenMs(const Scatter& s) { return s.rt ? s.rt->genMs : 0.0; }
void scatterRefresh(Scatter& s, dvec3 lo, dvec3 hi) {
  if (!s.rt) return;
  ScatterRt& r = *s.rt;
  for (auto& [k, t] : r.tiles) {
    double ext = r.plane ? r.T : r.T * 1.5;
    if (t.origin.x + ext < lo.x || t.origin.x - ext > hi.x || t.origin.z + ext < lo.z || t.origin.z - ext > hi.z) continue;
    if (!r.plane && (t.origin.y + ext < lo.y || t.origin.y - ext > hi.y)) continue;
    t.version = ++r.version;
  }
}

void Scatter::update(Scene& sc, double) {
  if (!rt) onAdd(sc);
  ScatterRt& R = *rt;
  R.self = entity;
  Entity* te = entity ? terrainOf(sc, entity) : nullptr;
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter || !ter->rt || !entity->enabled) {
    instances = tiles = 0;
    return;
  }
  Engine& en = engine();
  bool gpu = !en.server;
  R.terrain = te->id;
  R.xf = sc.world(te);
  const PlanetTerrain& pt = *ter->rt;
  TerrainField F = pt.field();
  const PlanetParams& P = pt.params();
  R.plane = P.shape == TerrainShape::Plane;
  R.R = P.radius;
  double c0 = CHUNK * (double)P.voxel;
  double want = std::clamp((double)maxDistance / 6.0, c0, 512.0);
  double T = c0;
  while (T < want) T *= 2;
  // settings that change every tile: start over
  if (R.pjGen != F.gen.get()) R.pjGen = F.gen.get(), R.pj = P.toJson().dump();
  const std::string& pj = R.pj;
  std::string key = pj + strf("|%g|%d|%d|%d", T, (int)kind, biome, (int)cave) + (kind == ScatterKind::Flora ? "|" + species : "");
  LayerParams lp;
  lp.kind = kind, lp.seed = seed, lp.density = std::max(0.0f, density);
  if (kind == ScatterKind::Flora) lp.species = species, lp.keep = niche ? speciesProvider().keep : nullptr;
  lp.biome = biome, lp.cave = cave, lp.caveDepth = caveDepth, lp.hidden = hidden;
  lp.minSlope = minSlope, lp.maxSlope = maxSlope, lp.slopeFalloff = slopeFalloff;
  lp.minAlt = minAltitude, lp.maxAlt = maxAltitude, lp.altFalloff = altitudeFalloff, lp.aboveWater = aboveWater;
  lp.noiseScale = noiseScale, lp.noiseThreshold = noiseThreshold, lp.noiseFalloff = noiseFalloff;
  lp.scaleMin = scaleMin, lp.scaleMax = std::max(scaleMin, scaleMax), lp.align = alignToNormal, lp.sink = sink;
  lp.colorVariation = colorVariation, lp.randomYaw = randomYaw;
  lp.tint = color * (kind == ScatterKind::Grass ? P.grassColor * 1.6f : kind == ScatterKind::Rock ? P.rockColor * 1.1f : vec3(1));
  if (kind == ScatterKind::Bush || kind == ScatterKind::Conifer || kind == ScatterKind::Broadleaf)   // foliage follows the planet's palette
    lp.tint *= glm::mix(vec3(1), glm::clamp(P.grassColor / vec3(0.30f, 0.42f, 0.16f), vec3(0.3f), vec3(3.0f)), 0.7f);
  if (R.matKey != materials) R.matKey = materials, R.matMask = materialMask(materials);
  lp.matMask = R.matMask;
  if (key != R.paramsKey) {
    R.paramsKey = key;
    R.sh->alive = false;   // results of the old settings never arrive
    R.sh = std::make_shared<Shared>();
    R.T = T;
    R.N = R.plane ? 1 : std::max(1, (int)std::ceil(R.R * PI * 0.5 / T));
    for (auto& [k, t] : R.tiles) R.freeTile(t);
    R.tiles.clear();
    R.version++;
    R.field = F;
  }
  R.lp = lp;
  // edits and shapers since last frame: regenerate the tiles they touch
  if (F.gen != R.field.gen) R.field.gen = F.gen;
  if (F.edits != R.field.edits) {
    std::vector<std::pair<dvec3, dvec3>> boxes;
    bool all = !R.field.edits;
    if (R.field.edits) TerrainField::changedBoxes(R.field, F, boxes, all);
    if (all) scatterInvalidate(te->id, dvec3(-1e300), dvec3(1e300));   // another log (a save): every tile again
    for (auto& [lo, hi] : boxes) scatterInvalidate(te->id, lo, hi);
    if (R.field.edits) {   // shapers that came or went
      const auto& SA = R.field.shapers();
      const auto& SB = F.shapers();
      for (auto& s : SA)
        if (std::find(SB.begin(), SB.end(), s) == SB.end()) scatterInvalidate(te->id, s->lo - 30.0, s->hi + 30.0);
      for (auto& s : SB)
        if (std::find(SA.begin(), SA.end(), s) == SA.end()) scatterInvalidate(te->id, s->lo - 30.0, s->hi + 30.0);
    }
    R.field = F;
  }
  // meshes / model
  std::string floraKey = kind == ScatterKind::Flora ? species + "|" + strf("%llu", (unsigned long long)hashString(pj)) : "";
  if (gpu && (R.meshKind != kind || R.meshSpecies != floraKey)) {
    if (R.meshHi) wrDestroyMesh(R.meshHi);
    if (R.meshLo && R.meshLo != R.meshHi) wrDestroyMesh(R.meshLo);
    R.meshHi = R.meshLo = 0;
    R.meshKind = kind;
    R.meshSpecies = floraKey;
    if (kind != ScatterKind::Model) {
      WMesh hi, lo;
      if (kind == ScatterKind::Flora) {
        auto prov = speciesProvider();
        if (prov.mesh && !species.empty()) {
          prov.mesh(species, P, false, hi);
          prov.mesh(species, P, true, lo);
        }
      } else {
        buildKind(kind, false, hi);
        buildKind(kind, true, lo);
      }
      R.meshHi = wrCreateMesh(hi);
      R.meshLo = lo.empty() ? R.meshHi : wrCreateMesh(lo);
      R.meshRadius = hi.empty() ? 1.0f : std::max(glm::length(hi.bmin), glm::length(hi.bmax));
      if (!hi.empty()) R.meshBmin = hi.bmin, R.meshBmax = hi.bmax;
    }
  }
  if (kind == ScatterKind::Model) {
    if (model.empty()) R.model.reset();
    else if (!R.model || R.model->path != model) R.model = assets().model(model);
    if (R.model && R.model->ready()) R.meshRadius = std::max(glm::length(R.model->bmin), glm::length(R.model->bmax));
  }

  // results from the workers
  double now = nowSeconds();
  {
    std::vector<TileResult> res;
    {
      std::lock_guard lk(R.sh->mu);
      res.swap(R.sh->results);
    }
    for (auto& r : res) {
      auto it = R.tiles.find(r.key);
      if (it == R.tiles.end()) continue;
      ScatterRt::Tile& t = it->second;
      t.queued = false;
      if (r.version < t.built) continue;
      R.freeTile(t);
      t.inst = std::move(r.inst);
      t.ids = std::move(r.ids);
      t.count = (u32)t.inst.size();
      if (gpu && t.count) t.gpu = wrCreateInstances(t.inst.data(), t.inst.size());
      t.center = t.count ? (r.bmin + r.bmax) * 0.5f : vec3(0);
      t.radius = t.count ? glm::length(r.bmax - r.bmin) * 0.5f + R.meshRadius * lp.scaleMax : 0;
      t.ready = true;
      t.built = r.version;
      // the bodies of a regenerated tile go (they come back from the new instances)
      if (auto b = R.bodies.find(r.key); b != R.bodies.end()) {
        if (physics().ready() && physics().generation() == R.physGen)
          for (auto& [i, id] : b->second) physics().remove(id);
        R.bodies.erase(b);
      }
      R.genMs = R.genMs * 0.9 + r.ms * 0.1;
      R.genCount++;
    }
  }

  // which tiles: round every camera (drawing), and round physics viewers (colliders) while playing
  std::vector<std::pair<dvec3, double>> viewers;   // terrain-local, range
  if (gpu) {
    std::vector<dvec3> cams;
    for (auto& v : sc.lodViewers) cams.push_back(R.xf.toLocal(v));
    // look-ahead (like the terrain's): tiles where a fast viewer will be in ~2 s are made now
    double dtv = now - R.lookTime;
    if (R.lookPrev.size() != cams.size()) R.lookPrev = cams, R.lookVel.assign(cams.size(), dvec3(0));
    for (size_t i = 0; i < cams.size(); i++) {
      viewers.push_back({cams[i], (double)maxDistance});
      dvec3 vel = dtv > 1e-4 && dtv < 0.5 ? (cams[i] - R.lookPrev[i]) / dtv : dvec3(0);
      if (glm::length(vel) > 2000) vel = dvec3(0);
      R.lookVel[i] = glm::mix(R.lookVel[i], vel, 0.15);
      double sp = glm::length(R.lookVel[i]);
      if (sp > 8) viewers.push_back({cams[i] + R.lookVel[i] * std::min(2.0, (double)maxDistance / sp), (double)maxDistance * 0.6});
    }
    R.lookPrev = cams;
    R.lookTime = now;
  }
  bool phys = sc.playing && physics().ready() && sc.activeFrame == te->id && collider != ScatterCollider::None;
  if (phys)
    for (auto& [frame, local] : sc.physicsViewers)
      if (frame == te->id) viewers.push_back({local, (double)colliderRange});
  std::vector<std::pair<double, ScatterRt::Tile*>> queue;
  // the walk over the tiles round the viewers: again when a viewer moved a quarter tile, tiles are still waiting, a
  // second passed (it keeps them wanted), or the tiles changed
  bool walk = R.walkPending > 0 || now - R.walkTime > 1.0 || viewers.size() != R.walkViewers.size();
  for (size_t i = 0; i < viewers.size() && !walk; i++)
    walk = glm::distance(viewers[i].first, R.walkViewers[i].first) > R.T * 0.25 || viewers[i].second != R.walkViewers[i].second;
  for (auto& [k, t] : R.tiles) if (!walk && (t.built < t.version) && !t.queued) walk = true;
  if (walk) R.walkViewers = viewers, R.walkTime = now;
  else viewers.clear();
  for (auto& [v, range] : viewers) {
    dvec3 up = R.plane ? dvec3(0, 1, 0) : glm::normalize(v);
    dvec3 base = R.plane ? dvec3(v.x, 0, v.z) : up * R.R;
    double ground = R.plane ? F.gen->heightAt(base) : F.gen->height(up);
    double above = std::max(0.0, glm::dot(v - base, up) - ground);
    if (above > range) continue;
    double r = std::sqrt(range * range - above * above) + R.T * 0.75;
    std::unordered_set<u64> seen;
    auto consider = [&](TileId id) {
      u64 k = id.key();
      if (!seen.insert(k).second) return;
      auto [it, fresh] = R.tiles.try_emplace(k);
      ScatterRt::Tile& t = it->second;
      if (fresh) {
        t.id = id;
        t.origin = tileGeom(id, R.plane, R.T, R.R).origin;
        t.version = R.version;
      }
      double d = glm::distance(base, t.origin);
      if (d > r + R.T) return;
      t.lastWanted = now;
      t.dist = d;
      if ((!t.ready || t.built < t.version) && !t.queued) queue.push_back({d - (t.ready ? 0 : 1e6), &t});
    };
    if (R.plane) {
      i64 x0 = (i64)std::floor((base.x - r) / R.T), x1 = (i64)std::floor((base.x + r) / R.T);
      i64 z0 = (i64)std::floor((base.z - r) / R.T), z1 = (i64)std::floor((base.z + r) / R.T);
      for (i64 z = z0; z <= z1; z++)
        for (i64 x = x0; x <= x1; x++) consider(TileId{-1, x, z});
    } else {   // sample the tangent disk: crossing cube faces needs no special case
      dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
      double st = R.T * 0.5;
      for (double a = -r; a <= r; a += st)
        for (double b = -r; b <= r; b += st)
          if (a * a + b * b <= r * r) consider(tileAt(base + e1 * a + e2 * b, false, R.T, R.N));
    }
  }
  // generate, nearest first (tiles never drawn yet before tiles being refreshed)
  std::sort(queue.begin(), queue.end(), [](auto& a, auto& b) { return a.first < b.first; });
  int budget = std::max(0, jobs().threads() * 2 - R.sh->inFlight.load());
  if (walk) R.walkPending = std::max(0, (int)queue.size() - budget);
  for (auto& [prio, t] : queue) {
    if (budget-- <= 0) break;
    t->queued = true;
    R.sh->inFlight++;
    auto sh = R.sh;
    TileGeom g = tileGeom(t->id, R.plane, R.T, R.R);
    u32 ver = t->version;
    LayerParams L = lp;
    TerrainField field = F;
    int pr = 500000 - (int)std::min(t->dist, 400000.0);
    jobs().submit(
        [sh, g, ver, L, field] {
          if (!sh->alive) {
            sh->inFlight--;
            return;
          }
          double t0 = nowSeconds();
          TileResult r;
          r.key = g.id.key();
          r.version = ver;
          placeTile(L, field, g, r);
          r.ms = (nowSeconds() - t0) * 1000;
          std::lock_guard lk(sh->mu);
          sh->results.push_back(std::move(r));
          sh->inFlight--;
        },
        pr);
  }
  // forget tiles nobody wanted for a while
  for (auto it = R.tiles.begin(); walk && it != R.tiles.end();) {
    if (!it->second.queued && now - it->second.lastWanted > 3.0) {
      if (auto b = R.bodies.find(it->first); b != R.bodies.end()) {
        if (physics().ready() && physics().generation() == R.physGen)
          for (auto& [i, id] : b->second) physics().remove(id);
        R.bodies.erase(b);
      }
      R.freeTile(it->second);
      it = R.tiles.erase(it);
    } else ++it;
  }

  // colliders near players and vehicles
  if (R.physGen != physics().generation()) R.bodies.clear(), R.physGen = physics().generation();
  if (phys) {
    std::unordered_map<u64, std::unordered_set<u32>> need;
    double cr = colliderRange;
    for (auto& [frame, local] : sc.physicsViewers) {
      if (frame != te->id) continue;
      for (auto& [k, t] : R.tiles) {
        if (!t.ready || glm::distance(t.origin, local) > cr + R.T * 1.5) continue;
        for (u32 i = 0; i < t.count; i++)
          if (glm::distance(t.origin + dvec3(vec3(t.inst[i].posScale)), local) < cr) need[k].insert(i);
      }
    }
    for (auto it = R.bodies.begin(); it != R.bodies.end();) {   // drop the ones nobody is near
      auto nk = need.find(it->first);
      for (auto b = it->second.begin(); b != it->second.end();) {
        if (nk == need.end() || !nk->second.count(b->first)) {
          physics().remove(b->second);
          b = it->second.erase(b);
        } else ++b;
      }
      it = it->second.empty() ? R.bodies.erase(it) : std::next(it);
    }
    for (auto& [k, set] : need) {
      ScatterRt::Tile& t = R.tiles[k];
      for (u32 i : set) {
        if (R.bodies[k].count(i)) continue;
        const WInstance& wi = t.inst[i];
        float s = wi.posScale.w;
        int bucket = (int)std::lround(s * 20);
        float q = bucket / 20.0f;
        dquat rot = dquat(quat(wi.rot.w, wi.rot.x, wi.rot.y, wi.rot.z));
        dvec3 axis = rot * dvec3(0, 1, 0), foot = t.origin + dvec3(vec3(wi.posScale));
        BodyDesc d;
        d.motion = Motion::Static;
        d.rot = rot;
        d.user = entity->id;
        d.friction = 0.7f;
        ShapePtr& sp = R.shapes[bucket * 4 + (int)collider];
        if (collider == ScatterCollider::Trunk) {
          float rad = colliderRadius * q, half = std::max(0.05f, colliderHeight * q * 0.5f - rad);
          if (!sp) sp = makeCapsuleShape(half, rad);
          d.pos = foot + axis * (double)(colliderHeight * q * 0.5f);
        } else if (collider == ScatterCollider::Sphere) {
          float rad = colliderRadius * q;
          if (!sp) sp = makeSphereShape(rad);
          d.pos = foot + axis * (double)(rad * 0.45f);
        } else {
          vec3 bmin = R.model && R.model->ready() ? R.model->bmin : vec3(-0.5f, 0, -0.5f), bmax = R.model && R.model->ready() ? R.model->bmax : vec3(0.5f, 1, 0.5f);
          if (kind == ScatterKind::Flora) bmin = R.meshBmin, bmax = R.meshBmax;
          if (!sp) sp = makeBoxShape(glm::max((bmax - bmin) * 0.5f * q, vec3(0.05f)));
          d.pos = foot + rot * dvec3((bmin + bmax) * 0.5f * q);
        }
        d.shape = sp;
        BodyId b = physics().add(d);
        if (b != NO_BODY) R.bodies[k][i] = b;
      }
    }
  } else if (!R.bodies.empty() && physics().ready() && physics().generation() == R.physGen) {
    for (auto& [k, m] : R.bodies)
      for (auto& [i, b] : m) physics().remove(b);
    R.bodies.clear();
  }
  int n = 0, ready = 0;
  for (auto& [k, t] : R.tiles) n += t.count, ready += t.ready;
  instances = n;
  tiles = ready;
}

// ---- drawing --------------------------------------------------------------------------------------------------------
static void scatterSource(const Camera& cam, std::vector<WBatch>& out) {
  const WindSettings& wd = windSettings();
  for (Scatter* s : layers()) {
    if (!s->rt || !s->entity || !s->entity->enabled || !s->rt->terrain) continue;
    ScatterRt& R = *s->rt;
    bool model = s->kind == ScatterKind::Model;
    if (model ? !(R.model && R.model->ready()) : !R.meshHi) continue;
    dvec3 camL = R.xf.toLocal(cam.pos);
    dvec3 wl(std::cos(wd.angle), 0, std::sin(wd.angle));
    for (auto& [k, t] : R.tiles) {
      if (!t.ready || !t.gpu || !t.count) continue;
      double d = glm::distance(camL, t.origin + dvec3(t.center));
      if (d - t.radius > s->maxDistance) continue;
      WBatch b;
      if (model) b.model = R.model.get();
      else b.mesh = d - t.radius > s->lodDistance ? R.meshLo : R.meshHi;
      b.instances = t.gpu;
      b.count = t.count;
      b.origin = R.xf.toWorld(t.origin);
      b.rot = R.xf.rot;
      b.center = t.center;
      b.radius = t.radius;
      b.fadeEnd = s->maxDistance;
      b.fadeStart = s->maxDistance * std::clamp(s->fadeStart, 0.0f, 0.99f);
      dvec3 up = R.plane ? dvec3(0, 1, 0) : glm::normalize(t.origin);
      dvec3 wdir = wl - up * glm::dot(wl, up);
      if (glm::length(wdir) < 1e-6) wdir = glm::cross(up, dvec3(0, 0, 1));
      b.windDir = vec3(R.xf.rot * glm::normalize(wdir));
      b.up = vec3(R.xf.rot * up);
      b.wind = s->wind;
      b.swayHeight = s->swayHeight;
      if (s->wind > 0) {   // the environment's wind field at this tile (the shader samples the field near the camera)
        dvec3 at = R.xf.toWorld(t.origin + dvec3(t.center) + up * 2.0);
        dvec3 m = env::windMeanAt(at);
        b.windMean = vec4(vec3(m), 0.35f);
      }
      dvec3 po = t.origin;
      for (int i = 0; i < 3; i++) po[i] -= std::floor(po[i] / 4096.0) * 4096.0;
      b.phaseOrigin = vec3(po);
      b.shadows = s->castShadows;
      // grass and pebbles only into the near cascades; trees everywhere (beyond lodDistance with the simple mesh)
      static const float kTexels[] = {24, 10, 3, 3, 8, 4, 4};
      b.instanceRadius = R.meshRadius * (s->scaleMin + s->scaleMax) * 0.5f;
      b.minShadowTexels = kTexels[(int)s->kind];
      b.twoSided = s->kind == ScatterKind::Grass || s->kind == ScatterKind::Flora;   // blades, fronds, petals
      b.entity = s->entity->id;
      out.push_back(b);
    }
  }
}

// ---- commands and panel ---------------------------------------------------------------------------------------------
static const char* kKindNames[] = {"grass", "bush", "conifer", "broadleaf", "rock", "model", "flora"};

static Entity* focusTerrain(Scene& sc) {
  Engine& en = engine();
  if (en.playing() && !en.players.empty())
    if (Entity* p = sc.get(en.players[0].entity))
      if (Entity* t = terrainOf(sc, p)) return t;
  Entity* t = sc.get(en.focusPlanet());
  if (t && t->get<Terrain>()) return t;
  for (auto& [id, e] : sc.entities())
    if (e->get<Terrain>()) return e.get();
  return nullptr;
}

static void scatterPanel() {
  WindSettings& w = windSettings();
  ImGui::TextDisabled("Wind: foliage follows the environment's wind field (Weather panel).");
  ImGui::TextDisabled("Worlds without a Climate component blow this way (strength 1 = 4 m/s):");
  float deg = glm::degrees(w.angle);
  if (ImGui::SliderFloat("direction", &deg, -180, 180, "%.0f deg")) w.angle = glm::radians(deg);
  ImGui::SliderFloat("strength", &w.strength, 0, 3);
  ImGui::SliderFloat("speed", &w.speed, 0.1f, 4);
  ImGui::SliderFloat("gusts", &w.gust, 0, 1.5f);
  ImGui::Separator();
  Scene& sc = engine().scene;
  if (ImGui::BeginTable("layers", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
    ImGui::TableSetupColumn("layer");
    ImGui::TableSetupColumn("kind");
    ImGui::TableSetupColumn("tiles");
    ImGui::TableSetupColumn("instances");
    ImGui::TableSetupColumn("ms/tile");
    ImGui::TableHeadersRow();
    for (Scatter* s : layers()) {
      if (!s->entity || !s->rt) continue;
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(strf("%s##%u", s->entity->name.c_str(), s->entity->id).c_str(), editorSelection() == s->entity->id))
        editorSelection() = s->entity->id;
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(kKindNames[(int)s->kind]);
      ImGui::TableNextColumn();
      ImGui::Text("%d", s->tiles);
      ImGui::TableNextColumn();
      ImGui::Text("%d", s->instances);
      ImGui::TableNextColumn();
      ImGui::Text("%.2f", s->rt->genMs);
    }
    ImGui::EndTable();
  }
  const WorldRenderStats& st = wrStats();
  ImGui::Text("drawn: %d batches, %zu instances, %.1fk triangles, %d culled", st.drawn, st.instances, st.triangles / 1000.0, st.culled);
  ImGui::Text("GPU: %s", fmtBytes((double)wrGpuBytes()).c_str());
  ImGui::Separator();
  ImGui::TextDisabled("Add a layer to the terrain in view:");
  for (int k = 0; k < 5; k++) {
    if (k) ImGui::SameLine();
    if (ImGui::Button(kKindNames[k])) runCommand(std::string("scatter.add ") + kKindNames[k]);
  }
  (void)sc;
}

void registerScatter() {
  ComponentType t;
  t.name = "Scatter";
  t.category = "World";
  t.help = "Foliage and props scattered over the terrain it is on (or under): grass, bushes, trees, rocks or a model";
  t.make = [] { return std::make_unique<Scatter>(); };
  const char* G = "Where", *H = "How", *Ph = "Physics";
  t.fields = {
      enumField(KFIELD(Scatter, kind, FieldType::Enum), {"Grass", "Bush", "Conifer", "Broadleaf", "Rock", "Model", "Flora"}),
      KFIELD(Scatter, model, FieldType::String, 0, 0, "Model: glTF path"),
      KFIELD(Scatter, species, FieldType::String, 0, 0, "Flora: procedural species id, e.g. tree:1234 (life.flora)"),
      KFIELD(Scatter, seed, FieldType::U64),
      KFIELD(Scatter, density, FieldType::Float, 0, 10, "instances per square metre"),
      KFIELD(Scatter, maxDistance, FieldType::Float, 5, 3000, "metres: nothing beyond"),
      KFIELD(Scatter, fadeStart, FieldType::Float, 0, 1, "where thinning starts (fraction of maxDistance)"),
      KFIELD(Scatter, lodDistance, FieldType::Float, 0, 2000, "simpler mesh beyond (m)"),
      inGroup(KFIELD(Scatter, materials, FieldType::String, 0, 0, "terrain materials, comma separated (empty = any)"), G),
      inGroup(KFIELD(Scatter, minSlope, FieldType::Float, 0, 90, "degrees"), G),
      inGroup(KFIELD(Scatter, maxSlope, FieldType::Float, 0, 90, "degrees"), G),
      inGroup(KFIELD(Scatter, slopeFalloff, FieldType::Float, 0, 45, "degrees"), G),
      inGroup(KFIELD(Scatter, minAltitude, FieldType::Float, -10000, 10000, "metres above the base surface"), G),
      inGroup(KFIELD(Scatter, maxAltitude, FieldType::Float, -10000, 10000), G),
      inGroup(KFIELD(Scatter, altitudeFalloff, FieldType::Float, 0, 500), G),
      inGroup(KFIELD(Scatter, aboveWater, FieldType::Bool), G),
      inGroup(KFIELD(Scatter, noiseScale, FieldType::Float, 0, 2000, "clump size in metres (0 = even)"), G),
      inGroup(KFIELD(Scatter, noiseThreshold, FieldType::Float, -1, 1, "higher = fewer clumps"), G),
      inGroup(KFIELD(Scatter, noiseFalloff, FieldType::Float, 0, 1), G),
      inGroup(KFIELD(Scatter, scaleMin, FieldType::Float, 0.05f, 10), H),
      inGroup(KFIELD(Scatter, scaleMax, FieldType::Float, 0.05f, 10), H),
      inGroup(KFIELD(Scatter, randomYaw, FieldType::Bool), H),
      inGroup(KFIELD(Scatter, alignToNormal, FieldType::Float, 0, 1, "0 up .. 1 ground normal"), H),
      inGroup(KFIELD(Scatter, sink, FieldType::Float, 0, 2, "metres into the ground (x scale)"), H),
      inGroup(KFIELD(Scatter, color, FieldType::Color), H),
      inGroup(KFIELD(Scatter, colorVariation, FieldType::Float, 0, 1), H),
      inGroup(KFIELD(Scatter, castShadows, FieldType::Bool), H),
      inGroup(KFIELD(Scatter, wind, FieldType::Float, 0, 3), H),
      inGroup(enumField(KFIELD(Scatter, collider, FieldType::Enum), {"None", "Trunk (capsule)", "Sphere", "Box (model bounds)"}), Ph),
      inGroup(KFIELD(Scatter, colliderRadius, FieldType::Float, 0.02f, 10), Ph),
      inGroup(KFIELD(Scatter, colliderHeight, FieldType::Float, 0.1f, 50), Ph),
      inGroup(KFIELD(Scatter, colliderRange, FieldType::Float, 5, 200, "metres round players and vehicles"), Ph),
      inGroup(KFIELD(Scatter, instances, FieldType::Int, 0, 0, "read-only"), "Stats"),
      inGroup(KFIELD(Scatter, tiles, FieldType::Int, 0, 0, "read-only"), "Stats"),
  };
  registerComponentType(t);
  wrAddSource(scatterSource);

  registerCommand("scatter.add", "scatter.add <grass|bush|conifer|broadleaf|rock|model|flora> [model path | species]: a scatter layer on the terrain in view",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    std::string k = a.size() > 1 ? a[1] : "grass";
                    int kind = -1;
                    for (int i = 0; i < 7; i++)
                      if (k == kKindNames[i]) kind = i;
                    if (kind < 0) return fail("scatter.add <grass|bush|conifer|broadleaf|rock|model|flora> [model | species]");
                    Entity* te = focusTerrain(sc);
                    if (!te) return fail("no terrain");
                    editorPushUndo("scatter.add");
                    std::string nm = k;
                    nm[0] = (char)std::toupper((unsigned char)nm[0]);
                    Entity* e = sc.create(nm, te->id);
                    Scatter* s = sc.add<Scatter>(e);
                    scatterPreset(*s, (ScatterKind)kind);
                    if (a.size() > 2) (kind == (int)ScatterKind::Flora ? s->species : s->model) = a[2];
                    s->seed = hashString(nm) % 1000;
                    return json{{"id", e->id}, {"name", e->name}, {"terrain", te->id}};
                  });
  registerCommand("scatter.list", "scatter.list: every scatter layer with its tiles, instances and generation time", [](auto&) {
    json out = json::array();
    for (Scatter* s : layers()) {
      if (!s->entity || !s->rt) continue;
      int queued = 0;
      for (auto& [k, t] : s->rt->tiles) queued += t.queued;
      out.push_back({{"id", s->entity->id}, {"name", s->entity->name}, {"kind", kKindNames[(int)s->kind]}, {"tiles", s->tiles},
                     {"queued", queued}, {"instances", s->instances}, {"tileSize", s->rt->T}, {"msPerTile", s->rt->genMs},
                     {"generated", s->rt->genCount}, {"colliders", [&] {
                        size_t n = 0;
                        for (auto& [k, m] : s->rt->bodies) n += m.size();
                        return n;
                      }()}});
    }
    const WorldRenderStats& st = wrStats();
    return json{{"layers", out},
                {"drawn", {{"batches", st.drawn}, {"culled", st.culled}, {"instances", st.instances}, {"triangles", st.triangles}, {"shadowDraws", st.shadowDraws}, {"cpuMs", st.cpuMs}}},
                {"gpuBytes", wrGpuBytes()}};
  });
  registerCommand("scatter.wind", "scatter.wind [strength] [direction deg] [speed] [gust]: the wind every foliage layer sways in", [](auto& a) {
    WindSettings& w = windSettings();
    if (a.size() > 1) w.strength = std::stof(a[1]);
    if (a.size() > 2) w.angle = glm::radians(std::stof(a[2]));
    if (a.size() > 3) w.speed = std::stof(a[3]);
    if (a.size() > 4) w.gust = std::stof(a[4]);
    return json{{"strength", w.strength}, {"direction", glm::degrees(w.angle)}, {"speed", w.speed}, {"gust", w.gust}};
  });
  registerCommand("scatter.near", "scatter.near <layer entity> [x y z] [count]: the nearest instances (terrain-local position, scale) to a point "
                                  "(default: the first player, else the editor camera)",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    Entity* e = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
                    Scatter* s = e ? e->get<Scatter>() : nullptr;
                    if (!s || !s->rt || !s->rt->terrain) return fail("scatter.near <layer entity> [x y z] [count]");
                    ScatterRt& R = *s->rt;
                    dvec3 p;
                    if (a.size() > 4) p = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
                    else if (Entity* pl = en.playing() && !en.players.empty() ? sc.get(en.players[0].entity) : nullptr) p = R.xf.toLocal(sc.world(pl).pos);
                    else p = R.xf.toLocal(en.editorCam.pos);
                    size_t count = a.size() > 5 ? std::stoul(a[5]) : a.size() == 3 ? std::stoul(a[2]) : 5;
                    std::vector<std::pair<double, dvec4>> all;
                    for (auto& [k, t] : R.tiles)
                      for (auto& wi : t.inst) {
                        dvec3 q = t.origin + dvec3(vec3(wi.posScale));
                        all.push_back({glm::distance(q, p), dvec4(q, wi.posScale.w)});
                      }
                    std::sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.first < y.first; });
                    json out = json::array();
                    for (size_t i = 0; i < std::min(count, all.size()); i++)
                      out.push_back({{"pos", {all[i].second.x, all[i].second.y, all[i].second.z}}, {"scale", all[i].second.w}, {"dist", all[i].first}});
                    return out;
                  });
  registerCommand("scatter.regen", "scatter.regen: regenerate every scatter tile", [](auto&) {
    int n = 0;
    for (Scatter* s : layers())
      if (s->rt) {
        s->rt->version++;
        for (auto& [k, t] : s->rt->tiles) t.version = s->rt->version, n++;
      }
    return json{{"tiles", n}};
  });
  editorAddPanel("Scatter", scatterPanel);
}

}  // namespace kosmos
