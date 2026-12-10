// planet.cpp: the planet generator and the LOD octree terrain. See planet.h.
#include "planet.h"

#include <FastNoiseLite.h>

#include <algorithm>

#include "physics.h"
#include "render.h"
#include "render_terrain.h"

namespace kosmos {

struct EditList {
  std::vector<SdfEdit> v;
  std::vector<ShaperPtr> shapers;   // procedural shapers (roads, rivers): applied before the edits, not saved
};

// the shapers whose box holds p (plane: by x/z; sphere: the box grown by how far they move the ground)
static void shapersAt(const EditList* e, dvec3 lo, dvec3 hi, bool plane, std::vector<const TerrainShaper*>& out) {
  out.clear();
  if (!e) return;
  for (auto& s : e->shapers) {
    double m = plane ? 0.0 : s->maxDelta + 8.0;
    if (lo.x > s->hi.x + m || hi.x < s->lo.x - m || lo.z > s->hi.z + m || hi.z < s->lo.z - m) continue;
    if (!plane && (lo.y > s->hi.y + m || hi.y < s->lo.y - m)) continue;
    out.push_back(s.get());
  }
}

// ---- params ---------------------------------------------------------------------------------------------------------
static json v3j(vec3 v) { return json::array({v.x, v.y, v.z}); }
static vec3 jv3(const json& j, vec3 d) { return j.is_array() && j.size() == 3 ? vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>()) : d; }

json PlanetParams::toJson() const {
  return {{"shape", (int)shape}, {"style", (int)style}, {"seed", std::to_string(seed)}, {"radius", radius}, {"voxel", voxel}, {"maxHeight", maxHeight}, {"maxDepth", maxDepth},
          {"ocean", ocean}, {"seaLevel", seaLevel}, {"continentFreq", continentFreq}, {"continentHeight", continentHeight},
          {"mountainFreq", mountainFreq}, {"mountainHeight", mountainHeight}, {"hillHeight", hillHeight},
          {"detailHeight", detailHeight}, {"warp", warp}, {"caves", caves}, {"ores", ores}, {"snowLine", snowLine},
          {"soilDepth", soilDepth}, {"lodDistance", lodDistance}, {"grassColor", v3j(grassColor)}, {"soilColor", v3j(soilColor)},
          {"rockColor", v3j(rockColor)}, {"sandColor", v3j(sandColor)}, {"snowColor", v3j(snowColor)},
          {"heightmap", heightmap}, {"hmPixel", hmPixel}, {"hmHeight", hmHeight}, {"hmOffset", hmOffset}, {"hmBlend", hmBlend},
          {"hmTile", hmTile}, {"hmFade", hmFade}};
}
void PlanetParams::fromJson(const json& j) {
  PlanetParams d;
  shape = (TerrainShape)j.value("shape", 0);
  style = (TerrainStyle)j.value("style", 0);
  seed = std::stoull(j.value("seed", std::string("1")));
  radius = j.value("radius", d.radius);
  voxel = j.value("voxel", d.voxel);
  maxHeight = j.value("maxHeight", d.maxHeight);
  maxDepth = j.value("maxDepth", d.maxDepth);
  ocean = j.value("ocean", d.ocean);
  seaLevel = j.value("seaLevel", d.seaLevel);
  continentFreq = j.value("continentFreq", d.continentFreq);
  continentHeight = j.value("continentHeight", d.continentHeight);
  mountainFreq = j.value("mountainFreq", d.mountainFreq);
  mountainHeight = j.value("mountainHeight", d.mountainHeight);
  hillHeight = j.value("hillHeight", d.hillHeight);
  detailHeight = j.value("detailHeight", d.detailHeight);
  warp = j.value("warp", d.warp);
  caves = j.value("caves", d.caves);
  ores = j.value("ores", d.ores);
  snowLine = j.value("snowLine", d.snowLine);
  soilDepth = j.value("soilDepth", d.soilDepth);
  lodDistance = j.value("lodDistance", d.lodDistance);
  grassColor = jv3(j.value("grassColor", json()), d.grassColor);
  soilColor = jv3(j.value("soilColor", json()), d.soilColor);
  rockColor = jv3(j.value("rockColor", json()), d.rockColor);
  sandColor = jv3(j.value("sandColor", json()), d.sandColor);
  snowColor = jv3(j.value("snowColor", json()), d.snowColor);
  heightmap = j.value("heightmap", d.heightmap);
  hmPixel = j.value("hmPixel", d.hmPixel);
  hmHeight = j.value("hmHeight", d.hmHeight);
  hmOffset = j.value("hmOffset", d.hmOffset);
  hmBlend = j.value("hmBlend", d.hmBlend);
  hmTile = j.value("hmTile", d.hmTile);
  hmFade = j.value("hmFade", d.hmFade);
}

// ---- generator ------------------------------------------------------------------------------------------------------
struct PlanetGen::Noise {
  FastNoiseLite continent, mountain, hills, detail, warp[3], cave1, cave2, ore, oreType, soil;
  u8 oreMat[4] = {MAT_ROCK, MAT_ROCK, MAT_ROCK, MAT_ROCK};
};

PlanetGen::PlanetGen(const PlanetParams& p) : p_(p), n_(std::make_unique<Noise>()) {
  int s = (int)(p.seed % 2000000011ULL);
  auto setup = [&](FastNoiseLite& n, int salt, double freq, FastNoiseLite::FractalType ft, int oct, float gain = 0.5f, float lac = 2.0f) {
    n.SetSeed(s + salt * 7919);
    n.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    n.SetFrequency((float)freq);
    n.SetFractalType(ft);
    n.SetFractalOctaves(oct);
    n.SetFractalGain(gain);
    n.SetFractalLacunarity(lac);
  };
  double R = std::max(p.radius, 50.0);
  setup(n_->continent, 1, p.continentFreq / (R * 0.9), FastNoiseLite::FractalType_FBm, 4);
  setup(n_->mountain, 2, p.mountainFreq * 3.0 / R, FastNoiseLite::FractalType_Ridged, 5, 0.5f, 2.1f);
  setup(n_->hills, 3, 1.0 / 140.0, FastNoiseLite::FractalType_FBm, 3);
  setup(n_->detail, 4, 1.0 / 9.0, FastNoiseLite::FractalType_FBm, 2);
  for (int i = 0; i < 3; i++) setup(n_->warp[i], 5 + i, 1.0 / 70.0, FastNoiseLite::FractalType_FBm, 2);
  setup(n_->cave1, 8, 1.0 / 45.0, FastNoiseLite::FractalType_None, 1);
  setup(n_->cave2, 9, 1.0 / 45.0, FastNoiseLite::FractalType_None, 1);
  setup(n_->ore, 10, 1.0 / 5.0, FastNoiseLite::FractalType_FBm, 2);
  setup(n_->oreType, 11, 1.0 / 60.0, FastNoiseLite::FractalType_None, 1);
  setup(n_->soil, 12, 1.0 / 20.0, FastNoiseLite::FractalType_None, 1);
  const char* ores[] = {"iron_ore", "copper_ore", "gold_ore", "crystal"};
  for (int i = 0; i < 4; i++) {
    int m = materials().find(ores[i]);
    n_->oreMat[i] = m ? (u8)m : (u8)MAT_ROCK;
  }
  if (flat() && !p.heightmap.empty()) {
    std::string err;
    hm_ = loadHeightmap(p.heightmap, &err);
    if (!hm_) KWARN("terrain: %s", err.c_str());
  }
}
PlanetGen::~PlanetGen() = default;

float PlanetGen::height(dvec3 dir) const { return heightAt(dir * p_.radius); }

float PlanetGen::heightAt(dvec3 q) const {
  double hmH = 0, hmW = 0;   // flat terrains: the heightmap's height here and how much of it to take
  if (hm_) {
    double px = q.x / p_.hmPixel + hm_->w * 0.5, py = q.z / p_.hmPixel + hm_->h * 0.5;
    hmH = hm_->sample(px, py, p_.hmTile) * p_.hmHeight + p_.hmOffset;
    hmW = std::clamp((double)p_.hmBlend, 0.0, 1.0);
    if (!p_.hmTile) {   // fade into the generator at the image's border
      double edge = std::min(std::min(px, hm_->w - 1 - px), std::min(py, hm_->h - 1 - py)) * p_.hmPixel;
      hmW *= glm::smoothstep(0.0, std::max(1.0, (double)p_.hmFade), edge);
    }
    if (hmW >= 0.9999) return (float)hmH;
  }
  float h = heightNoise(q);
  return hmW > 0 ? float(h + (hmH - h) * hmW) : h;
}

float PlanetGen::heightNoise(dvec3 q) const {
  float c = n_->continent.GetNoise(q.x, q.y, q.z);
  float land = glm::smoothstep(-0.25f, 0.35f, c);
  float h = p_.continentHeight * (2 * land - 1);
  float m = n_->mountain.GetNoise(q.x, q.y, q.z) * 0.5f + 0.5f;
  h += p_.mountainHeight * m * m * glm::smoothstep(0.05f, 0.6f, c);
  h += n_->hills.GetNoise(q.x, q.y, q.z) * p_.hillHeight * (0.4f + 0.6f * land);
  return h;
}

float PlanetGen::baseField(dvec3 p, float* oreOut, float* soilOut, float voxel) const {
  dvec3 w = p;
  if (p_.warp > 0) {   // 3D warp of the lookup point: cliffs, overhangs and arches
    double k = p_.warp * 22.0;
    w += dvec3(n_->warp[0].GetNoise(p.x, p.y, p.z), n_->warp[1].GetNoise(p.x, p.y, p.z), n_->warp[2].GetNoise(p.x, p.y, p.z)) * k;
  }
  float d;
  if (flat()) d = float(p.y - heightAt(dvec3(w.x, 0, w.z)));
  else {
    double r = glm::length(p);
    if (r < 1e-6) return -1e6f;
    d = float(r - p_.radius - height(glm::normalize(w)));
  }
  float soilN = n_->soil.GetNoise(p.x, p.y, p.z);
  if (soilOut) *soilOut = soilN;
  float depth = -d;
  // spaghetti caves: tunnels where two noise sheets cross. Only carved where a tunnel really is (within a few metres):
  // elsewhere the estimate would flatten the field's depth, and coarse levels of detail would mesh stairs from it.
  // Tunnels are metres wide, so levels with voxels over 1.5 m skip them.
  if (p_.caves > 0 && voxel <= 1.5f && depth > 0.5f && depth < p_.maxDepth) {
    float open = std::max(glm::smoothstep(2.0f, 12.0f, depth), glm::smoothstep(0.55f, 0.8f, soilN));   // entrances
    float t = 0.075f * p_.caves * open * glm::smoothstep(p_.maxDepth, p_.maxDepth * 0.7f, depth);
    if (t > 0.004f) {
      float c1 = n_->cave1.GetNoise(p.x, p.y, p.z), c2 = n_->cave2.GetNoise(p.x, p.y, p.z);
      float caveD = (std::max(std::abs(c1), std::abs(c2)) - t) * 15.0f;
      if (caveD < 3.0f) d = std::max(d, -caveD);
    }
  }
  if (oreOut) *oreOut = n_->ore.GetNoise(p.x, p.y, p.z);
  return d;
}

float PlanetGen::detail(dvec3 p) const { return n_->detail.GetNoise(p.x, p.y, p.z) * p_.detailHeight; }

int PlanetGen::oreTypeAt(dvec3 p) const {
  float t = n_->oreType.GetNoise(p.x, p.y, p.z) * 0.5f + 0.5f;
  return std::clamp(int(t * 4.0f), 0, 3);
}

u8 PlanetGen::pickMaterial(dvec3 p, float d, float ore, int oreType, float voxel) const {
  if (d >= 0) return MAT_AIR;
  // coarse levels of detail take their surface colour from a sample up to a voxel underground: thicken the surface
  // layer with the voxel size so a planet seen from orbit wears its soil, sand and snow, not the rock beneath
  float depth = std::max(0.0f, -d - voxel * 1.5f);
  float thr = 1.0f - 0.32f * p_.ores;
  if (voxel <= 1.0f && ore > thr && -d > 0.3f) return n_->oreMat[oreType];
  double alt = altitude(p);
  float soilN = n_->soil.GetNoise(p.x, p.y, p.z);
  float soilD = p_.soilDepth * (0.6f + 0.8f * (soilN * 0.5f + 0.5f));
  if (depth < soilD) {
    if (p_.ocean && alt < p_.seaLevel + 1.8 + soilN * 1.2) return MAT_SAND;
    if (alt > p_.snowLine + soilN * 25.0f) return MAT_SNOW;
    return MAT_SOIL;
  }
  return depth < 35.0f ? MAT_ROCK : MAT_DEEPROCK;
}

float PlanetGen::shape(dvec3 p, float d, const std::vector<const TerrainShaper*>& list, float* wOut) const {
  float wMax = 0;
  if (!list.empty()) {
    dvec3 q = flat() ? dvec3(p.x, 0, p.z) : glm::normalize(p) * p_.radius;
    double alt = altitude(p);
    for (const TerrainShaper* s : list) {
      float h = 0, w = 0;
      if (!s->sample(q, h, w) || w <= 0) continue;
      w = std::min(w, 1.0f);
      d = glm::mix(d, float(alt - h), w);
      wMax = std::max(wMax, w);
    }
  }
  if (wOut) *wOut = wMax;
  return d;
}

float PlanetGen::density(dvec3 p, const EditList* edits) const {
  float d = baseField(p, nullptr, nullptr, p_.voxel), w = 0;
  if (edits && !edits->shapers.empty()) {
    thread_local std::vector<const TerrainShaper*> sh;
    shapersAt(edits, p, p, flat(), sh);
    d = shape(p, d, sh, &w);
  }
  if (std::abs(d) < p_.detailHeight * 2 + 4) d += detail(p) * (1 - w);
  if (edits) {
    u8 m = 0;
    for (auto& e : edits->v) {
      dvec3 rel = p - e.center;
      if (std::abs(rel.x) > e.reach() || std::abs(rel.y) > e.reach() || std::abs(rel.z) > e.reach()) continue;
      e.apply(vec3(rel), d, m, p_.voxel);
    }
  }
  return d;
}

u8 PlanetGen::materialAt(dvec3 p, const EditList* edits) const {
  float ore = 0;
  float d = baseField(p, &ore, nullptr, p_.voxel);
  u8 m = pickMaterial(p, std::min(d, -0.01f), ore, oreTypeAt(p), p_.voxel);
  if (edits)
    for (auto& e : edits->v) {
      dvec3 rel = p - e.center;
      if (glm::length(rel) > e.reach()) continue;
      float dd = -0.01f;
      e.apply(vec3(rel), dd, m, p_.voxel);
    }
  return m;
}

bool PlanetGen::fillChunk(VoxelSamples& s, dvec3 origin, float voxel, const EditList* edits) const {
  // 1. the smooth part of the field on a coarse lattice (every 4 samples), trilinearly interpolated per sample
  constexpr int STEP = 4, LN = (SN + STEP - 1) / STEP + 1;   // lattice points cover samples -2 .. -2+4*(LN-1)
  float lat[LN * LN * LN], latOre[LN * LN * LN], latType[LN * LN * LN], latW[LN * LN * LN];
  bool allAir = true, allSolid = true;
  float margin = voxel * STEP * 1.8f + p_.detailHeight + voxel * 2;
  // shapers (roads, rivers) that reach this chunk: blended into the lattice; they also calm the fine detail
  thread_local std::vector<const TerrainShaper*> sh;
  shapersAt(edits, origin - dvec3(SPAD * voxel), origin + dvec3((CHUNK + 2) * voxel), flat(), sh);
  for (int k = 0; k < LN; k++)
    for (int j = 0; j < LN; j++)
      for (int i = 0; i < LN; i++) {
        dvec3 p = origin + dvec3(-SPAD + i * STEP, -SPAD + j * STEP, -SPAD + k * STEP) * (double)voxel;
        int li = (k * LN + j) * LN + i;
        // the lattice keeps only the terrain's offset from the sphere; each sample adds its exact sphere distance
        // back, so the planet stays perfectly round at every level of detail (interpolating |p| itself made facets)
        float sphereD = float(altitude(p));
        float d = baseField(p, &latOre[li], nullptr, voxel);
        latW[li] = 0;
        if (!sh.empty()) d = shape(p, d, sh, &latW[li]);
        lat[li] = d - sphereD;
        latType[li] = (float)oreTypeAt(p);
        allAir &= d > margin;
        allSolid &= d < -margin;
      }
  // edits touching this chunk
  std::vector<const SdfEdit*> mine;
  if (edits) {
    dvec3 lo = origin - dvec3(SPAD * voxel), hi = origin + dvec3((CHUNK + 2) * voxel);
    for (auto& e : edits->v) {
      double r = e.reach();
      if (e.center.x + r < lo.x || e.center.x - r > hi.x || e.center.y + r < lo.y || e.center.y - r > hi.y ||
          e.center.z + r < lo.z || e.center.z - r > hi.z)
        continue;
      mine.push_back(&e);
    }
  }
  if ((allAir || allSolid) && mine.empty()) return false;

  // 2. per sample: interpolate, add fine detail near the surface, pick the material
  for (int z = -SPAD; z < SN - SPAD; z++)
    for (int y = -SPAD; y < SN - SPAD; y++)
      for (int x = -SPAD; x < SN - SPAD; x++) {
        float fx = (x + SPAD) / float(STEP), fy = (y + SPAD) / float(STEP), fz = (z + SPAD) / float(STEP);
        int ix = std::min((int)fx, LN - 2), iy = std::min((int)fy, LN - 2), iz = std::min((int)fz, LN - 2);
        float tx = fx - ix, ty = fy - iy, tz = fz - iz;
        auto L = [&](const float* a, int i, int j, int k) { return a[((iz + k) * LN + (iy + j)) * LN + (ix + i)]; };
        auto tri = [&](const float* a) {
          float x00 = glm::mix(L(a, 0, 0, 0), L(a, 1, 0, 0), tx), x10 = glm::mix(L(a, 0, 1, 0), L(a, 1, 1, 0), tx);
          float x01 = glm::mix(L(a, 0, 0, 1), L(a, 1, 0, 1), tx), x11 = glm::mix(L(a, 0, 1, 1), L(a, 1, 1, 1), tx);
          return glm::mix(glm::mix(x00, x10, ty), glm::mix(x01, x11, ty), tz);
        };
        dvec3 p = origin + dvec3(x, y, z) * (double)voxel;
        float d = float(altitude(p)) + tri(lat);
        if (std::abs(d) < margin) d += sh.empty() ? detail(p) : detail(p) * (1 - tri(latW));
        int i = VoxelSamples::idx(x, y, z);
        s.d[i] = d;
        // materials are picked from the undisturbed field so a dug hole shows what was really there
        int ot = (int)L(latType, tx > 0.5f, ty > 0.5f, tz > 0.5f);
        s.m[i] = pickMaterial(p, std::min(d, -0.001f), tri(latOre), ot, voxel);
      }
  // 3. edits, in order
  for (const SdfEdit* e : mine) {
    double r = e->reach();
    ivec3 lo = glm::max(ivec3(glm::floor((e->center - r - origin) / (double)voxel)), ivec3(-SPAD));
    ivec3 hi = glm::min(ivec3(glm::ceil((e->center + r - origin) / (double)voxel)), ivec3(SN - SPAD - 1));
    for (int z = lo.z; z <= hi.z; z++)
      for (int y = lo.y; y <= hi.y; y++)
        for (int x = lo.x; x <= hi.x; x++) {
          int i = VoxelSamples::idx(x, y, z);
          vec3 rel = vec3(origin + dvec3(x, y, z) * (double)voxel - e->center);
          e->apply(rel, s.d[i], s.m[i], voxel);
        }
  }
  bool neg = false, pos = false;
  for (int i = 0; i < SN * SN * SN && !(neg && pos); i++) (s.d[i] < 0 ? neg : pos) = true;
  return neg && pos;
}

// ---- terrain runtime ------------------------------------------------------------------------------------------------
struct PlanetTerrain::Chunk {
  u64 key = 0;
  int level = 0;
  ivec3 c{0};
  bool ready = false, queued = false, empty = true;
  u32 mesh = 0;
  size_t tris = 0, bytes = 0;
  u32 built = 0, want = 1;
  u64 lastUsed = 0;
  vec3 bmin{0}, bmax{0};
  ShapePtr shape;
  BodyId body = NO_BODY;
  i8 maySurface = -1;   // -1 unknown, 0 no (all air or all rock: never generated), 1 yes
  // LOD fades (updateFades): presence 0..1, state 0 not drawn, 1 wanted (in drawSet_), 2 replaced by finer nodes still
  // fading in (kept as it is until they are done), 3 leaving (presence falls); per octant: the presence of the finer
  // nodes drawn under it (it draws where the dither is at or over that)
  float fadeP = 0;
  u8 fadeState = 0;
  bool fadeFresh = false;
  u8 fadeOct[8] = {}, fadeSet = 0;
  std::vector<std::pair<u64, u8>> fadeBelow;   // state 2: the nearest drawn finer nodes (key, octant), found once
};

struct PlanetTerrain::Shared {
  std::mutex mu;
  struct Result {
    u64 key;
    u32 version;
    PackedTerrainMesh mesh;   // packed for the GPU arena on the worker (render_terrain.h)
    ShapePtr shape;
    double ms;
  };
  std::vector<Result> results;
  std::atomic<int> inFlight{0};
  std::atomic<bool> alive{true};
};

// Node keys. Spheres: level 7 bits + 3 x 19-bit signed coordinates (+-262,144 nodes: +-2,097 km at LOD0 with 0.25 m
// voxels, far beyond any planet). Planes are thin and endless: level 5 bits, y 13 bits (+-32 km of height), x and z 23
// bits each (+-4.19 M nodes: +-33,554 km at LOD0), so a flat world drives for thousands of km without key collisions.
u64 PlanetTerrain::key(int level, ivec3 c) const {
  if (params_.shape == TerrainShape::Plane) {
    auto m = [](int v, u32 bits) { return u64(u32(v) & ((1u << bits) - 1)); };
    return (u64(level) << 59) | (m(c.y, 13) << 46) | (m(c.x, 23) << 23) | m(c.z, 23);
  }
  auto m = [](int v) { return u64(u32(v) & 0x7ffff); };
  return (u64(level) << 57) | (m(c.x) << 38) | (m(c.y) << 19) | m(c.z);
}

PlanetTerrain::PlanetTerrain() : shared_(std::make_shared<Shared>()) {
  chunks_.reserve(32768);   // (no rehash of tens of thousands of nodes in the middle of a flight)
  edits_ = std::make_shared<EditList>();
  setParams(params_);
}
PlanetTerrain::~PlanetTerrain() {
  shared_->alive = false;
  for (auto& [k, ch] : chunks_) freeChunk(*ch);
}

void PlanetTerrain::setParams(const PlanetParams& p) {
  bool reshape = p.shape != params_.shape;   // node keys differ per shape
  params_ = p;
  params_.voxel = std::clamp(params_.voxel, 0.05f, 8.0f);
  params_.lodDistance = std::clamp(params_.lodDistance, 1.1f, 8.0f);
  gen_ = std::make_shared<PlanetGen>(params_);
  double c0 = CHUNK * (double)params_.voxel;
  // sphere: the root holds the whole planet. plane: roots are 2 km+ tiles laid round the viewer, endlessly
  double reach = params_.shape == TerrainShape::Plane ? std::max(2048.0, (double)(params_.maxHeight + params_.maxDepth))
                                                      : params_.radius + params_.maxHeight + c0;
  int root = 0;
  while (c0 * double(1 << root) < reach && root < 18) root++;
  if (c0 != c0_ || root != rootLevel_ || reshape) {   // the octree's shape changed: start over
    for (auto& [k, ch] : chunks_) freeChunk(*ch);
    chunks_.clear();
    drawSet_.clear();
  }
  c0_ = c0;
  rootLevel_ = root;
  version_++;
  for (auto& [k, ch] : chunks_) ch->want = version_, ch->maySurface = -1;   // the ground moved: classify nodes again
}

bool PlanetTerrain::shellHit(int level, ivec3 c) const {
  double S = c0_ * double(1 << level);
  dvec3 lo = dvec3(c) * S, hi = lo + S;
  if (params_.shape == TerrainShape::Plane) {
    double m = params_.voxel * double(1 << level) * 3;
    return lo.y <= params_.maxHeight + m && hi.y >= -params_.maxDepth - m;
  }
  dvec3 cl = glm::clamp(dvec3(0), lo, hi);
  double dmin = glm::length(cl);
  dvec3 far = glm::max(glm::abs(lo), glm::abs(hi));
  double dmax = glm::length(far);
  double m = params_.voxel * double(1 << level) * 3;
  return dmin <= params_.radius + params_.maxHeight + m && dmax >= params_.radius - params_.maxDepth - m;
}

PlanetTerrain::Chunk* PlanetTerrain::touch(int level, ivec3 c) {
  u64 k = key(level, c);
  auto it = chunks_.find(k);
  if (it == chunks_.end()) {
    auto ch = std::make_unique<Chunk>();
    ch->key = k;
    ch->level = level;
    ch->c = c;
    ch->want = version_;
    it = chunks_.emplace(k, std::move(ch)).first;
  }
  Chunk* ch = it->second.get();
  if (ch->c != c && !ch->queued) {   // a node a whole key range away (tens of thousands of km): take the slot over
    freeChunk(*ch);
    *ch = Chunk{};
    ch->key = k, ch->level = level, ch->c = c, ch->want = version_;
  }
  ch->lastUsed = frame_;
  if (ch->maySurface < 0) ch->maySurface = (i8)field().surfaceClass(level, c);
  return ch;
}

int TerrainField::surfaceClass(int level, ivec3 c) const {
  // where is the ground under this node? The height function (no caves, no warp) at its centre, with a margin
  // for slopes inside the node, the warp, detail and a few voxels. Nodes clearly above it are all air; nodes clearly
  // below it are rock (caves only matter at the finest levels, near the viewer: select() lets those through).
  const PlanetParams& p = gen->params();
  double S = chunkSize(level);
  dvec3 centre = (dvec3(c) + 0.5) * S;
  bool plane = p.shape == TerrainShape::Plane;
  double rc = plane ? centre.y : glm::length(centre), half = S * 0.8660254;
  double surf = plane ? gen->heightAt(dvec3(centre.x, 0, centre.z)) : p.radius + gen->height(glm::normalize(centre));
  double margin = S * 1.2 + p.warp * 22.0 + p.detailHeight + p.voxel * double(1 << level) * 4;
  if (edits)   // roads and rivers move the ground by up to maxDelta here
    for (auto& s : edits->shapers)
      if (s->touches(dvec3(c) * S, dvec3(c) * S + S)) margin = std::max(margin, S * 1.2 + s->maxDelta + 4.0);
  if (rc - half > surf + margin) return 0;
  if (rc + half < surf - margin) return 2;   // under the ground: only caves
  return 1;
}

bool TerrainField::meshChunk(int level, ivec3 c, MeshData& out) const {
  out.clear();
  thread_local std::unique_ptr<VoxelSamples> samples;
  if (!samples) samples = std::make_unique<VoxelSamples>();
  float voxel = gen->params().voxel * float(1 << level);
  if (!gen->fillChunk(*samples, dvec3(c) * chunkSize(level), voxel, edits.get())) return false;
  meshSamples(*samples, voxel, (MeshStyle)gen->params().style, false, out);
  return !out.empty();
}

const std::vector<SdfEdit>& TerrainField::editList() const { return edits->v; }
const std::vector<ShaperPtr>& TerrainField::shapers() const { return edits->shapers; }
float TerrainField::shapedWeight(dvec3 p) const {
  if (!edits || edits->shapers.empty()) return 0;
  bool plane = gen->flat();
  dvec3 q = plane ? dvec3(p.x, 0, p.z) : glm::normalize(p) * gen->params().radius;
  std::vector<const TerrainShaper*> sh;
  shapersAt(edits.get(), p, p, plane, sh);
  float wMax = 0;
  for (auto* s : sh) {
    float h = 0, w = 0;
    if (s->sample(q, h, w)) wMax = std::max(wMax, w);
  }
  return wMax;
}

bool PlanetTerrain::ready(int level, ivec3 c) const {
  auto it = chunks_.find(key(level, c));
  return it != chunks_.end() && it->second->ready;
}

void PlanetTerrain::drawSubtree(int level, ivec3 c) {
  auto it = chunks_.find(key(level, c));
  if (it != chunks_.end() && it->second->ready) {
    it->second->lastUsed = frame_;
    drawSet_.push_back(it->second->key);
    return;
  }
  if (level == 0) return;
  for (int i = 0; i < 8; i++) {
    ivec3 cc = c * 2 + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
    if (chunks_.count(key(level - 1, cc))) drawSubtree(level - 1, cc);
  }
}

static double boxDist(dvec3 p, dvec3 lo, dvec3 hi) { return glm::length(p - glm::clamp(p, lo, hi)); }

bool PlanetTerrain::wanted(const Chunk& ch, double dist) const {
  if (ch.maySurface == 1) return true;
  if (ch.maySurface == 0) return false;
  // underground: caves are carved at levels with voxels up to 1.5 m, and only worth meshing near a viewer
  return params_.caves > 0 && params_.voxel * float(1 << ch.level) <= 1.5f && dist < 48.0;
}

void PlanetTerrain::select(int level, ivec3 c, dvec3 cam, std::vector<std::pair<double, Chunk*>>& want, int depth) {
  if (!shellHit(level, c)) return;
  double S = c0_ * double(1 << level);
  double dist = boxDist(cam, dvec3(c) * S, dvec3(c) * S + S);
  double cost = dist / S;
  Chunk* self = touch(level, c);
  if (!wanted(*self, dist)) return;
  bool split = level > 0 && dist < params_.lodDistance * S;
  if (split) {
    ivec3 kids[8];
    int nk = 0;
    bool allReady = true;
    for (int i = 0; i < 8; i++) {
      ivec3 cc = c * 2 + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      if (!shellHit(level - 1, cc)) continue;
      Chunk* k = touch(level - 1, cc);
      double Sk = S * 0.5;
      if (!wanted(*k, boxDist(cam, dvec3(cc) * Sk, dvec3(cc) * Sk + Sk))) continue;
      kids[nk++] = cc;
      if (!k->ready) {
        allReady = false;
        if (!k->queued) want.push_back({cost, k});
      }
    }
    if (allReady) {
      for (int i = 0; i < nk; i++) select(level - 1, kids[i], cam, want, depth + 1);
      return;
    }
    if (self->ready) {   // keep the coarse node until every child can replace it
      drawSet_.push_back(self->key);
      if (self->built < self->want && !self->queued) want.push_back({cost, self});
      return;
    }
    if (!self->queued) want.push_back({cost - 0.5, self});
    for (int i = 0; i < nk; i++) drawSubtree(level - 1, kids[i]);
    return;
  }
  if ((!self->ready || self->built < self->want) && !self->queued) want.push_back({cost, self});
  if (self->ready) drawSet_.push_back(self->key);
  else if (level > 0)   // merging: show the children we still have until this node is ready
    for (int i = 0; i < 8; i++) {
      ivec3 cc = c * 2 + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      if (chunks_.count(key(level - 1, cc))) drawSubtree(level - 1, cc);
    }
}

void PlanetTerrain::request(Chunk& ch, double cost) {
  ch.queued = true;
  shared_->inFlight++;
  stats_.queued++;
  auto sh = shared_;
  auto gen = gen_;
  auto edits = edits_;
  u64 key = ch.key;
  u32 version = ch.want;
  int level = ch.level;
  float voxel = params_.voxel * float(1 << level);
  dvec3 origin = dvec3(ch.c) * (c0_ * double(1 << level));
  int prio = 1000000 - (int)std::min(cost * 1000.0, 999999.0);
  jobs().submit(
      [sh, gen, edits, key, version, level, voxel, origin] {
        if (!sh->alive) {
          sh->inFlight--;
          return;
        }
        double t0 = nowSeconds();
        thread_local std::unique_ptr<VoxelSamples> samples;
        if (!samples) samples = std::make_unique<VoxelSamples>();
        Shared::Result r;
        r.key = key;
        r.version = version;
        vec3 down = gen->flat() ? vec3(0, -1, 0) : vec3(-glm::normalize(origin + dvec3(CHUNK * 0.5 * voxel)));
        thread_local MeshData mesh;
        mesh.clear();
        if (gen->fillChunk(*samples, origin, voxel, edits.get())) {
          meshSamples(*samples, voxel, (MeshStyle)gen->params().style, true, mesh, down);
        }
        if (level == 0 && mesh.solidIndexCount) r.shape = makeMeshShape(mesh);
        if (terrainGpuEnabled()) packTerrainMesh(mesh, voxel, r.mesh);   // (a dedicated server draws nothing)
        r.ms = (nowSeconds() - t0) * 1000;
        std::lock_guard lk(sh->mu);
        sh->results.push_back(std::move(r));
        sh->inFlight--;
      },
      prio);
}

void PlanetTerrain::freeChunk(Chunk& ch) {
  if (ch.mesh) terrainGpuFree(ch.mesh);
  if (ch.body != NO_BODY && physics().ready()) physics().remove(ch.body);
  ch.mesh = 0;
  ch.body = NO_BODY;
  ch.ready = false;
}

void PlanetTerrain::applyResults() {
  std::vector<Shared::Result> res;
  {
    std::lock_guard lk(shared_->mu);
    res.swap(shared_->results);
  }
  // upload budget: shared by every terrain this frame (TerrainGfx::uploadBudgetMs); the rest waits a frame
  double t0 = nowSeconds(), spent = terrainUploadMs(), budget = terrainGfx().uploadBudgetMs;
  size_t i = 0;
  for (; i < res.size(); i++) {
    auto& r = res[i];
    auto it = chunks_.find(r.key);
    if (it == chunks_.end()) continue;
    Chunk& ch = *it->second;
    ch.queued = false;
    if (r.version < ch.built) continue;
    if (ch.mesh) terrainGpuFree(ch.mesh);
    ch.mesh = r.mesh.empty() ? 0 : terrainGpuUpload(r.mesh);
    ch.empty = r.mesh.empty();
    ch.tris = r.mesh.tris;
    ch.bytes = r.mesh.verts.size() * sizeof(TerrainVertexP) + r.mesh.indices.size() * 2;
    ch.bmin = r.mesh.bmin;
    ch.bmax = r.mesh.bmax;
    ch.ready = true;
    ch.built = r.version;
    ch.shape = r.shape;
    if (ch.body != NO_BODY && physics().ready()) {   // the ground changed under a live collider
      if (ch.shape) physics().setShape(ch.body, ch.shape);
      else {
        physics().remove(ch.body);
        ch.body = NO_BODY;
      }
      double S = c0_;
      dvec3 o = dvec3(ch.c) * S;
      physics().wakeIn(o - 1.0, o + S + 1.0);
    }
    stats_.lastGenMs = stats_.lastGenMs * 0.95 + r.ms * 0.05;
    if (spent + (nowSeconds() - t0) * 1000 > budget) {   // (at least one result per terrain per frame)
      i++;
      break;
    }
  }
  terrainUploadSpend((nowSeconds() - t0) * 1000);
  if (i < res.size()) {
    std::lock_guard lk(shared_->mu);
    shared_->results.insert(shared_->results.begin(), std::make_move_iterator(res.begin() + i), std::make_move_iterator(res.end()));
  }
}

void PlanetTerrain::updateColliders(const std::vector<dvec3>& viewers, bool on) {
  const double R = 14.0;   // colliders within this many metres of a viewer
  if (!on) {
    for (u64 k : bodyKeys_) {
      auto it = chunks_.find(k);
      if (it == chunks_.end() || it->second->body == NO_BODY) continue;
      if (physics().ready()) physics().remove(it->second->body);
      it->second->body = NO_BODY;
    }
    bodyKeys_.clear();
    return;
  }
  std::unordered_map<u64, bool> need;
  for (dvec3 v : viewers) {
    ivec3 lo = ivec3(glm::floor((v - R) / c0_)), hi = ivec3(glm::floor((v + R) / c0_));
    for (int z = lo.z; z <= hi.z; z++)
      for (int y = lo.y; y <= hi.y; y++)
        for (int x = lo.x; x <= hi.x; x++) {
          ivec3 c(x, y, z);
          if (!shellHit(0, c)) continue;
          Chunk* ch = touch(0, c);
          if (!wanted(*ch, 0)) continue;
          need[ch->key] = true;
          if ((!ch->ready || ch->built < ch->want) && !ch->queued) request(*ch, -1.0);   // physics first
        }
  }
  // (only the chunks that have a body or want one: not the whole octree every frame)
  for (auto& [k, yes] : need) {
    auto it = chunks_.find(k);
    if (it == chunks_.end()) continue;
    Chunk* ch = it->second.get();
    if (ch->ready && ch->shape && ch->body == NO_BODY) {
      BodyDesc d;
      d.shape = ch->shape;
      d.pos = dvec3(ch->c) * c0_;
      d.motion = Motion::Static;
      d.friction = 0.8f;
      ch->body = physics().add(d);
      bodyKeys_.push_back(k);
    }
  }
  size_t n = 0;
  for (u64 k : bodyKeys_) {
    auto it = chunks_.find(k);
    if (it == chunks_.end() || it->second->body == NO_BODY) continue;
    if (!need.count(k)) {
      physics().remove(it->second->body);
      it->second->body = NO_BODY;
      continue;
    }
    bodyKeys_[n++] = k;
  }
  bodyKeys_.resize(n);
  std::sort(bodyKeys_.begin(), bodyKeys_.end());
  bodyKeys_.erase(std::unique(bodyKeys_.begin(), bodyKeys_.end()), bodyKeys_.end());
}

void PlanetTerrain::update(const std::vector<dvec3>& lodViewers, const std::vector<dvec3>& physicsViewers, bool phys) {
  frame_++;
  {
    KPROFILE("apply results");
    applyResults();
  }
  KPROFILE_BEGIN(profSel, "select");
  drawSet_.clear();
  stats_.queued = 0;
  std::vector<std::pair<double, Chunk*>> want;
  // detail follows the nearest viewer (split-screen: each player's camera)
  dvec3 cam = lodViewers.empty() ? dvec3(0, params_.shape == TerrainShape::Plane ? 200.0 : params_.radius * 4, 0) : lodViewers[0];
  if (lodViewers.size() > 1) {
    double best = 1e300;
    for (auto& v : lodViewers) {
      double d = std::abs(gen_->altitude(v));
      if (d < best) best = d, cam = v;
    }
  }
  auto roots = [&](dvec3 v, std::vector<ivec3>& out) {
    out.clear();
    if (params_.shape == TerrainShape::Sphere) {
      for (int i = 0; i < 8; i++) out.push_back(ivec3((i & 1) - 1, ((i >> 1) & 1) - 1, ((i >> 2) & 1) - 1));
      return;
    }
    double S = c0_ * double(1 << rootLevel_);   // plane: tiles round the viewer (a ring of 4 tiles each way)
    int cx = (int)std::floor(v.x / S), cz = (int)std::floor(v.z / S);
    int y0 = (int)std::floor((-params_.maxDepth) / S), y1 = (int)std::floor(params_.maxHeight / S);
    for (int z = cz - 4; z <= cz + 4; z++)
      for (int x = cx - 4; x <= cx + 4; x++)
        for (int y = y0; y <= y1; y++) out.push_back(ivec3(x, y, z));
  };
  std::vector<ivec3> rs;
  roots(cam, rs);
  for (auto& r : rs) select(rootLevel_, r, cam, want, 0);
  // extra viewers: make sure their nearby fine chunks exist too
  for (size_t v = 0; v < lodViewers.size(); v++)
    if (lodViewers[v] != cam) {
      std::vector<u64> keep = drawSet_;
      roots(lodViewers[v], rs);
      for (auto& r : rs) select(rootLevel_, r, lodViewers[v], want, 0);
      drawSet_ = keep;
    }
  // look-ahead: where a fast viewer (a car, an aircraft) will be in ~2.5 s gets its detail requested now, so the ground
  // ahead is ready when it arrives (requested, not drawn; cost-sorted with the rest)
  KPROFILE_BEGIN(profAhead, "look-ahead");
  double now = nowSeconds(), dt = now - lookTime_;
  if (lookPrev_.size() != lodViewers.size()) lookPrev_ = lodViewers, lookVel_.assign(lodViewers.size(), dvec3(0));
  for (size_t v = 0; v < lodViewers.size(); v++) {
    dvec3 vel = dt > 1e-4 && dt < 0.5 ? (lodViewers[v] - lookPrev_[v]) / dt : dvec3(0);
    if (glm::length(vel) > 2000) vel = dvec3(0);   // a teleport, not a journey
    lookVel_[v] = glm::mix(lookVel_[v], vel, 0.15);
    double speed = glm::length(lookVel_[v]);
    if (speed < 8 || frame_ % 3) continue;   // (it only requests: every third frame is plenty, and halves select's cost)
    dvec3 ahead = lodViewers[v] + lookVel_[v] * std::min(2.5, 600.0 / speed);
    std::vector<u64> keep = drawSet_;
    roots(ahead, rs);
    for (auto& r : rs) select(rootLevel_, r, ahead, want, 0);
    drawSet_ = keep;
  }
  lookPrev_ = lodViewers;
  lookTime_ = now;
  KPROFILE_END(profAhead);
  KPROFILE_END(profSel);
  KPROFILE_BEGIN(profCol, "colliders");
  updateColliders(physicsViewers, phys);
  KPROFILE_END(profCol);
  KPROFILE_BEGIN(profReq, "requests + evict");
  std::sort(want.begin(), want.end(), [](auto& a, auto& b) { return a.first < b.first; });
  int budget = std::max(0, jobs().threads() * 6 - shared_->inFlight.load());
  for (auto& [cost, ch] : want) {
    if (budget <= 0) break;
    if (ch->queued) continue;
    request(*ch, cost);
    budget--;
  }
  // evict chunks nobody has looked at for a while
  // (scanned every 30 frames; at most 256 freed a frame, so a big jump never frees thousands in one frame)
  if (frame_ % 30 == 0 && evict_.empty())
    for (auto& [k, ch] : chunks_)
      if (!ch->queued && ch->lastUsed + 240 < frame_ && ch->body == NO_BODY) evict_.push_back(k);
  for (int e = 0; e < 256 && !evict_.empty(); e++) {
    u64 k = evict_.back();
    evict_.pop_back();
    auto it = chunks_.find(k);
    if (it == chunks_.end() || it->second->queued || it->second->lastUsed + 240 >= frame_ || it->second->body != NO_BODY) continue;
    freeChunk(*it->second);
    chunks_.erase(it);
  }
  KPROFILE_END(profReq);
  std::sort(drawSet_.begin(), drawSet_.end());
  drawSet_.erase(std::unique(drawSet_.begin(), drawSet_.end()), drawSet_.end());
  {
    KPROFILE("fades");
    updateFades();
  }
  KPROFILE("stats");
  stats_.chunks = (int)chunks_.size();
  stats_.drawn = (int)drawSet_.size();
  stats_.queued = shared_->inFlight.load();
  stats_.colliders = (int)bodyKeys_.size();
  if (frame_ % 30 == 1) {   // (display numbers: every 30 frames, not a walk over the whole octree each frame)
    stats_.triangles = 0;
    stats_.gpuBytes = 0;
    for (auto& [k, ch] : chunks_) stats_.gpuBytes += ch->bytes;
    for (u64 k : drawSet_) stats_.triangles += chunks_[k]->tris;
  }
  stats_.edits = (int)edits_->v.size();
}

// LOD cross-fades, by presence. Every drawn node has a presence p (0..1) and, per octant, the presence q of the
// finer nodes drawn inside it; it draws where the dither noise n is under p and at or over q (lod_fade.glsl). Along any
// pixel's chain of nodes, coarse to fine, the coarsest has p = 1, so the intervals [q, p) always cover [0, 1): no
// holes, whatever mix of splits and merges is under way, and no pattern flips (a presence only ever rises or falls).
//  - split: the children enter rising from 0; the parent stays as it is (state 2) until all of them are at 1;
//  - merge: the parent enters at 1 under its children, which fall to 0 (state 3) and go;
//  - edits rebuild a node in place (same key): no fade. Nodes still fading are kept from eviction.
void PlanetTerrain::updateFades() {
  double now = nowSeconds(), T = terrainGfx().lodFade;
  float step = T > 0 ? (float)(std::clamp(now - fadeNow_, 0.0, 0.25) / T) : 1.0f;
  fadeNow_ = now;
  auto find = [&](u64 k) -> Chunk* {
    auto it = chunks_.find(k);
    return it == chunks_.end() ? nullptr : it->second.get();
  };
  auto tracked = [&](int level, ivec3 c) -> Chunk* {
    Chunk* ch = level >= 0 && level <= rootLevel_ ? find(key(level, c)) : nullptr;
    return ch && ch->c == c && ch->fadeState ? ch : nullptr;
  };
  // 1. the wanted set rises (a node new this frame starts at 0; a merge sets it to 1 in step 3)
  for (u64 k : drawSet_) {
    Chunk* ch = find(k);
    if (!ch) continue;
    ch->fadeFresh = ch->fadeState == 0;
    if (ch->fadeFresh) ch->fadeP = 0;
    ch->fadeState = 1;
    ch->fadeP = std::min(1.0f, ch->fadeP + step);
    memset(ch->fadeOct, 0, sizeof ch->fadeOct);
    ch->fadeSet = 0;
  }
  // 2. the rest of last frame's drawn nodes
  std::vector<u64> left;
  std::set_difference(shown_.begin(), shown_.end(), drawSet_.begin(), drawSet_.end(), std::back_inserter(left));
  // the nearest drawn nodes under (level, c), up to 3 levels down, into `out` with the octant they are in
  std::function<void(int, ivec3, u8, int, std::vector<std::pair<u64, u8>>&)> walk = [&](int level, ivec3 c, u8 oct, int depth,
                                                                                       std::vector<std::pair<u64, u8>>& out) {
    if (level < 0) return;
    if (Chunk* ch = tracked(level, c)) {
      out.push_back({ch->key, oct});
      return;
    }
    if (depth > 1 && level > 0)
      for (int i = 0; i < 8; i++) walk(level - 1, c * 2 + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), oct, depth - 1, out);
  };
  auto findBelow = [&](Chunk& ch) {
    ch.fadeBelow.clear();
    if (ch.level > 0)
      for (int o = 0; o < 8; o++) walk(ch.level - 1, ch.c * 2 + ivec3(o & 1, (o >> 1) & 1, (o >> 2) & 1), (u8)o, 3, ch.fadeBelow);
  };
  size_t n = 0;
  for (u64 k : left) {
    Chunk* ch = find(k);
    if (!ch || !ch->fadeState) continue;
    if (!ch->ready || !ch->mesh || T <= 0) {
      ch->fadeState = 0;
      continue;
    }
    if (ch->fadeState == 1) {   // just left the wanted set: replaced by finer nodes (split), or going (merge)
      findBelow(*ch);
      ch->fadeState = ch->fadeBelow.empty() ? 3 : 2;
    }
    memset(ch->fadeOct, 0, sizeof ch->fadeOct);
    if (ch->fadeState == 2) {   // stays until the finer nodes have all come in
      bool any = false, done = true;
      float q[8] = {2, 2, 2, 2, 2, 2, 2, 2};
      for (int pass = 0; pass < 2 && !any; pass++) {
        if (pass) findBelow(*ch);   // the ones it knew are gone (replaced in turn): look again
        for (auto& [dk, o] : ch->fadeBelow) {
          Chunk* d = find(dk);
          if (!d || !d->fadeState) continue;
          any = true;
          done &= d->fadeState == 1 && d->fadeP >= 1.0f;
          q[o] = std::min(q[o], d->fadeP);
        }
      }
      if (any && done) {
        ch->fadeState = 0;
        continue;
      }
      if (any)
        for (int o = 0; o < 8; o++) ch->fadeOct[o] = q[o] > 1.5f ? 0 : (u8)std::lround(std::clamp(q[o], 0.0f, 1.0f) * 255.0f);
      else ch->fadeState = 3;
    }
    if (ch->fadeState == 3) {   // merged into a coarser node (or simply gone): falls
      ch->fadeP -= step;
      if (ch->fadeP <= 0) {
        ch->fadeState = 0;
        continue;
      }
    }
    left[n++] = k;
  }
  left.resize(n);
  // 3. leaving nodes tell the nearest drawn coarser node over them: a fresh one is a merge (it comes in at once,
  //    under them), and in that octant it draws only where they no longer do
  for (u64 k : left) {
    Chunk* ch = find(k);
    if (ch->fadeState != 3) continue;
    ivec3 c = ch->c;
    for (int l = ch->level + 1, up = 0; l <= rootLevel_ && up < 4; l++, up++) {
      ivec3 pc = ivec3(glm::floor(dvec3(c) * 0.5));
      Chunk* a = tracked(l, pc);
      if (a) {
        if (a->fadeState == 1) {
          if (a->fadeFresh) a->fadeP = 1.0f;
          ivec3 o = c - pc * 2;
          int oi = o.x | o.y << 1 | o.z << 2;
          u8 q = (u8)std::lround(std::clamp(ch->fadeP, 0.0f, 1.0f) * 255.0f);
          a->fadeOct[oi] = (a->fadeSet >> oi & 1) ? std::min(a->fadeOct[oi], q) : q;
          a->fadeSet |= u8(1 << oi);
        }
        break;
      }
      c = pc;
    }
  }
  for (u64 k : left) find(k)->lastUsed = frame_;
  fadingOut_ = left;
  shown_.clear();
  std::merge(drawSet_.begin(), drawSet_.end(), left.begin(), left.end(), std::back_inserter(shown_));
}

void PlanetTerrain::collect(std::vector<TerrainDraw>& out) const {
  auto add = [&](const Chunk& ch) {
    double S = c0_ * double(1 << ch.level);
    TerrainDraw d{ch.mesh, dvec3(ch.c) * S, params_.voxel * float(1 << ch.level), ch.level, ch.bmin, ch.bmax};
    d.fadeIn = ch.fadeState ? ch.fadeP : 1.0f;
    d.caster = ch.fadeState <= 1;
    memcpy(d.fadeOct, ch.fadeOct, sizeof d.fadeOct);
    out.push_back(d);
  };
  for (u64 k : drawSet_) {
    auto it = chunks_.find(k);
    if (it != chunks_.end() && it->second->mesh) add(*it->second);
  }
  for (u64 k : fadingOut_) {
    auto it = chunks_.find(k);
    if (it != chunks_.end() && it->second->mesh && it->second->fadeState >= 2) add(*it->second);
  }
}

float PlanetTerrain::density(dvec3 p) const { return gen_->density(p, edits_.get()); }

bool PlanetTerrain::raycast(dvec3 o, dvec3 dir, double maxDist, dvec3& hit, dvec3* normal) const {
  dir = glm::normalize(dir);
  bool plane = params_.shape == TerrainShape::Plane;
  double outer = plane ? params_.maxHeight + 2 : params_.radius + params_.maxHeight + 2;
  double t = 0;
  if (plane) {   // jump down to the top of the terrain's band
    if (o.y > outer) {
      if (dir.y >= 0) return false;
      t = (o.y - outer) / -dir.y;
    }
  } else {   // jump to the terrain shell if we start outside it
    double b = glm::dot(o, dir), c = glm::dot(o, o) - outer * outer;
    if (c > 0) {
      double disc = b * b - c;
      if (disc < 0 || b > 0) return false;
      t = -b - std::sqrt(disc);
    }
  }
  double prevT = t;
  float d = density(o + dir * t);
  if (d < 0) return false;   // starting inside rock
  for (int i = 0; i < 600 && t < maxDist; i++) {
    dvec3 p = o + dir * t;
    d = density(p);
    if (d < 0) {   // crossed: bisect between prevT and t
      double a = prevT, bb = t;
      for (int k = 0; k < 20; k++) {
        double m = (a + bb) * 0.5;
        (density(o + dir * m) < 0 ? bb : a) = m;
      }
      hit = o + dir * bb;
      if (normal) {
        double e = params_.voxel * 0.5;
        dvec3 g(density(hit + dvec3(e, 0, 0)) - density(hit - dvec3(e, 0, 0)), density(hit + dvec3(0, e, 0)) - density(hit - dvec3(0, e, 0)),
                density(hit + dvec3(0, 0, e)) - density(hit - dvec3(0, 0, e)));
        *normal = glm::length(g) > 1e-9 ? glm::normalize(g) : upAt(hit);
      }
      return true;
    }
    prevT = t;
    if (plane ? (p.y > outer + 1 && dir.y > 0) : (glm::length(p) > outer + 1 && glm::dot(p, dir) > 0)) return false;   // left the terrain
    t += std::max((double)d * 0.6, 0.05 + t * 0.0004);
  }
  return false;
}

double PlanetTerrain::surfaceRadius(dvec3 dir) const {
  dir = glm::normalize(dir);
  double top = params_.radius + params_.maxHeight + 1, step = std::max(0.5, params_.voxel * 2.0);
  double r = top;
  while (r > params_.radius - params_.maxDepth && density(dir * r) > 0) r -= std::max(step, (double)density(dir * r) * 0.7);
  double a = r, b = r + step * 2;
  for (int i = 0; i < 24; i++) {
    double m = (a + b) * 0.5;
    (density(dir * m) < 0 ? a : b) = m;
  }
  return b;
}

dvec3 PlanetTerrain::groundBelow(dvec3 p) const {
  if (params_.shape == TerrainShape::Sphere) return glm::normalize(p) * surfaceRadius(p);
  double top = params_.maxHeight + 1, step = std::max(0.5, params_.voxel * 2.0), y = top;
  while (y > -params_.maxDepth && density(dvec3(p.x, y, p.z)) > 0) y -= std::max(step, (double)density(dvec3(p.x, y, p.z)) * 0.7);
  double a = y, b = y + step * 2;
  for (int i = 0; i < 24; i++) {
    double m = (a + b) * 0.5;
    (density(dvec3(p.x, m, p.z)) < 0 ? a : b) = m;
  }
  return dvec3(p.x, b, p.z);
}

void PlanetTerrain::edit(const SdfEdit& e) {
  auto nl = std::make_shared<EditList>(*edits_);
  nl->v.push_back(e);
  edits_ = nl;
  version_++;
  double r = e.reach();
  for (auto& [k, ch] : chunks_) {
    double S = c0_ * double(1 << ch->level), m = params_.voxel * double(1 << ch->level) * 3;
    dvec3 lo = dvec3(ch->c) * S - m, hi = dvec3(ch->c) * S + S + m;
    if (e.center.x + r < lo.x || e.center.x - r > hi.x || e.center.y + r < lo.y || e.center.y - r > hi.y || e.center.z + r < lo.z ||
        e.center.z - r > hi.z)
      continue;
    ch->want = version_;
  }
  // urgent: rebuild the finest touched chunks right away so the dig feels instant
  ivec3 lo = ivec3(glm::floor((e.center - r) / c0_)), hi = ivec3(glm::floor((e.center + r) / c0_));
  for (int z = lo.z; z <= hi.z; z++)
    for (int y = lo.y; y <= hi.y; y++)
      for (int x = lo.x; x <= hi.x; x++) {
        auto it = chunks_.find(key(0, {x, y, z}));
        if (it != chunks_.end() && !it->second->queued) request(*it->second, -2.0);
      }
}

bool PlanetTerrain::undoEdit() {
  if (edits_->v.empty()) return false;
  json j = editsToJson();
  j.erase(j.size() - 1);
  editsFromJson(j);
  return true;
}
int PlanetTerrain::editCount() const { return (int)edits_->v.size(); }
std::vector<SdfEdit> PlanetTerrain::editsFrom(int first) const {
  return {edits_->v.begin() + std::clamp(first, 0, editCount()), edits_->v.end()};
}
json PlanetTerrain::editsToJson() const {
  json a = json::array();
  for (auto& e : edits_->v) a.push_back(e.toJson());
  return a;
}
void PlanetTerrain::editsFromJson(const json& j) {
  auto nl = std::make_shared<EditList>();
  nl->shapers = edits_->shapers;
  if (j.is_array())
    for (auto& e : j) nl->v.push_back(SdfEdit::fromJson(e));
  // find where the two logs part; every edit after that (in either) marks chunks for rebuild
  size_t same = 0;
  while (same < nl->v.size() && same < edits_->v.size() && nl->v[same].toJson() == edits_->v[same].toJson()) same++;
  std::vector<SdfEdit> changed(edits_->v.begin() + same, edits_->v.end());
  changed.insert(changed.end(), nl->v.begin() + same, nl->v.end());
  edits_ = nl;
  if (changed.empty()) return;
  version_++;
  for (auto& [k, ch] : chunks_) {
    double S = c0_ * double(1 << ch->level), m = params_.voxel * double(1 << ch->level) * 3;
    dvec3 lo = dvec3(ch->c) * S - m, hi = dvec3(ch->c) * S + S + m;
    for (auto& e : changed) {
      double r = e.reach();
      if (e.center.x + r < lo.x || e.center.x - r > hi.x || e.center.y + r < lo.y || e.center.y - r > hi.y ||
          e.center.z + r < lo.z || e.center.z - r > hi.z)
        continue;
      ch->want = version_;
      break;
    }
  }
}
void PlanetTerrain::clearEdits() { editsFromJson(json::array()); }

void PlanetTerrain::setShaper(u64 k, ShaperPtr s) {
  auto it = shaperMap_.find(k);
  ShaperPtr old = it == shaperMap_.end() ? nullptr : it->second;
  if (old == s) return;
  if (s) shaperMap_[k] = s;
  else if (it != shaperMap_.end()) shaperMap_.erase(it);
  auto nl = std::make_shared<EditList>(*edits_);
  nl->shapers.clear();
  for (auto& [key, sp] : shaperMap_) nl->shapers.push_back(sp);
  edits_ = nl;
  // rebuild the chunks the old or the new shaper touches (the rest of the ground did not change)
  version_++;
  for (auto& [kk, ch] : chunks_) {
    double S = c0_ * double(1 << ch->level), m = params_.voxel * double(1 << ch->level) * 3;
    dvec3 lo = dvec3(ch->c) * S - m, hi = dvec3(ch->c) * S + S + m;
    if ((old && old->touches(lo, hi)) || (s && s->touches(lo, hi))) {
      ch->want = version_;
      ch->maySurface = -1;
    }
  }
}
int PlanetTerrain::shaperCount() const { return (int)shaperMap_.size(); }
void PlanetTerrain::dropColliders() { updateColliders({}, false); }
int PlanetTerrain::colliderCount() const { return stats_.colliders; }

}  // namespace kosmos
