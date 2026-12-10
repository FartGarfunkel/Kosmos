// worldgen_gen.cpp: the data side of world generation (worldgen.h) and the generator-2 parts of PlanetGen: biome map
// from climate (temperature, humidity, altitude, distance to the sea), per-biome ground materials and shape tweaks,
// strata, ores by depth/tier/biome, caverns, and structures (surface pads, rooms carved into the field).
// Biome selection is our own: every biome is a soft box in (temperature, humidity) and an altitude window; the two
// strongest give the material (dithered by a 20 m noise at borders) and all of them, squared and normalised, blend
// the shape, so borders are smooth in height and patchy in colour.
#include <FastNoiseLite.h>

#include <algorithm>
#include <mutex>

#include "life.h"
#include "worldgen.h"

namespace kosmos {

// ---- data -----------------------------------------------------------------------------------------------------------
namespace {
std::mutex g_mu;
std::shared_ptr<const WorldgenData> g_data;
std::atomic<u64> g_ver{0};

vec2 jv2(const json& j, const char* k, vec2 d) {
  if (!j.contains(k)) return d;
  const json& v = j[k];
  if (v.is_array() && v.size() >= 2) return vec2(v[0].get<float>(), v[1].get<float>());
  if (v.is_number()) return vec2(v.get<float>(), v.get<float>());
  return d;
}
vec3 jv3(const json& j, const char* k, vec3 d) {
  if (!j.contains(k)) return d;
  const json& v = j[k];
  if (v.is_array() && v.size() >= 3) return vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
  if (v.is_number()) return vec3(v.get<float>());
  return d;
}
u8 matOf(const std::string& n, u8 def) {
  if (n.empty()) return def;
  int id = materials().find(n);
  if (id <= 0) KWARN("worldgen: unknown material '%s'", n.c_str());
  return id > 0 ? (u8)id : def;
}
// a ground slot: a material name, or {"kind", "color", "color2", ...} = an automatic material "<biome>.<slot>"
u8 groundSlot(const std::string& biome, const char* slot, const json& g, u8 def, const char* defKind) {
  if (!g.contains(slot)) return def;
  const json& v = g[slot];
  if (v.is_string()) return matOf(v.get<std::string>(), def);
  if (!v.is_object()) return def;
  json m = v;
  m["name"] = biome + "." + slot;
  if (!m.contains("ground")) m["ground"] = v.value("kind", std::string(defKind));
  if (!m.contains("noiseScale")) m["noiseScale"] = 2.5;
  if (!m.contains("hardness")) m["hardness"] = 0.6;
  int id = materials().define(Materials::fromJson(m));
  return id > 0 ? (u8)id : def;
}
WgScatter parseScatter(const json& e) {
  WgScatter s;
  s.raw = e;
  s.kind = e.value("kind", s.kind);
  s.flora = e.value("flora", std::string());
  if (e.contains("models") && e["models"].is_array())
    for (auto& m : e["models"]) if (m.is_string()) s.models.push_back(m.get<std::string>());
  if (e.contains("model") && e["model"].is_string()) s.models.push_back(e["model"].get<std::string>());
  if (e.contains("prefab") && e["prefab"].is_string()) s.models.push_back(e["prefab"].get<std::string>());
  s.density = e.value("density", s.density);
  s.maxDistance = e.value("maxDistance", s.maxDistance);
  s.fadeStart = e.value("fadeStart", s.fadeStart);
  s.lodDistance = e.value("lodDistance", s.lodDistance);
  s.cluster = e.value("cluster", s.cluster);
  s.clusterThreshold = e.value("clusterThreshold", s.clusterThreshold);
  s.clusterFalloff = e.value("clusterFalloff", s.clusterFalloff);
  s.slope = jv2(e, "slope", s.slope);
  s.altitude = jv2(e, "altitude", s.altitude);
  s.scale = jv2(e, "scale", s.scale);
  s.randomYaw = e.value("randomYaw", s.randomYaw);
  s.hasShadows = e.contains("shadows");
  s.shadows = e.value("shadows", s.shadows);
  s.align = e.value("align", s.align);
  s.sink = e.value("sink", s.sink);
  s.tint = jv3(e, "tint", s.tint);
  s.colorVariation = e.value("colorVariation", s.colorVariation);
  s.collider = e.value("collider", std::string());
  s.colliderRadius = e.value("colliderRadius", s.colliderRadius);
  s.colliderHeight = e.value("colliderHeight", s.colliderHeight);
  s.wind = e.value("wind", s.wind);
  s.stiffness = e.value("stiffness", s.stiffness);
  if (e.contains("tree")) s.tree = e["tree"];
  return s;
}
// merge arrays of named entries: same name replaces, new names append
void mergeNamed(json& into, const json& add) {
  if (!add.is_array()) return;
  if (!into.is_array()) into = json::array();
  for (auto& e : add) {
    std::string n = e.is_object() ? e.value("name", std::string()) : std::string();
    bool done = false;
    if (!n.empty())
      for (auto& x : into)
        if (x.is_object() && x.value("name", std::string()) == n) { x = e; done = true; break; }
    if (!done) into.push_back(e);
  }
}

static std::shared_ptr<WorldgenData> buildImpl(bool withProject);
// A game's biome files must never take the engine down: a field of the wrong type (a number given as a list...) threw
// out of here at startup and aborted the editor. Now the error is reported and the engine's own biomes are used.
std::shared_ptr<WorldgenData> build() {
  try {
    return buildImpl(true);
  } catch (const std::exception& e) {
    KERR("worldgen: the project's data/biomes files could not be used (%s); using the engine's biomes until they are fixed", e.what());
    try {
      return buildImpl(false);
    } catch (const std::exception& e2) {
      KERR("worldgen: data/biomes.json could not be used either (%s)", e2.what());
      return std::make_shared<WorldgenData>();
    }
  }
}
static std::shared_ptr<WorldgenData> buildImpl(bool withProject) {
  json all = json::object();
  auto take = [&](const json& j) {
    if (!j.is_object()) return;
    if (j.value("replace", false)) all = json::object();
    for (const char* k : {"materials", "biomes", "ores", "caveBiomes", "structures"})
      if (j.contains(k)) mergeNamed(all[k], j[k]);
    if (j.contains("strata")) all["strata"] = j["strata"];   // one list: the last file's
  };
  json j;
  if (loadJson(paths::data("biomes.json"), j)) take(j);
  std::string dir = paths::projectFile("data/biomes");
  if (withProject && !paths::project().empty()) {
    std::vector<std::string> files = listDir(dir);
    std::sort(files.begin(), files.end());
    for (auto& f : files) {
      if (!f.ends_with(".json")) continue;
      json pj;
      if (loadJson(dir + "/" + f, pj)) take(pj);
      else KWARN("worldgen: could not read %s/%s", dir.c_str(), f.c_str());
    }
  }
  auto d = std::make_shared<WorldgenData>();
  for (auto& m : all.value("materials", json::array())) materials().define(Materials::fromJson(m));
  for (auto& b : all.value("biomes", json::array())) {
    WgBiome B;
    B.name = b.value("name", "biome");
    B.temperature = jv2(b, "temperature", B.temperature);
    B.humidity = jv2(b, "humidity", B.humidity);
    B.altitude = jv2(b, "altitude", B.altitude);
    B.weight = b.value("weight", B.weight);
    B.beach = b.value("shore", false);
    json g = b.value("ground", json::object());
    B.top = groundSlot(B.name, "top", g, MAT_SOIL, "grass");
    B.sub = groundSlot(B.name, "sub", g, MAT_SOIL, "grass");
    B.shore = groundSlot(B.name, "shore", g, MAT_SAND, "sand");
    B.snow = groundSlot(B.name, "snow", g, MAT_SNOW, "snow");
    json sh = b.value("shape", json::object());
    B.hills = sh.value("hills", B.hills);
    B.mountains = sh.value("mountains", B.mountains);
    B.dunes = sh.value("dunes", B.dunes);
    B.offset = sh.value("offset", B.offset);
    B.flatten = sh.value("flatten", B.flatten);
    for (auto& s : b.value("scatter", json::array())) B.scatter.push_back(parseScatter(s));
    d->biomes.push_back(std::move(B));
  }
  for (auto& s : all.value("strata", json::array())) {
    WgStratum S;
    S.material = matOf(s.value("material", std::string("rock")), MAT_ROCK);
    S.from = s.value("from", 0.0f);
    S.jitter = s.value("jitter", 3.0f);
    S.core = s.value("core", 0.0f);
    d->strata.push_back(S);
  }
  if (d->strata.empty()) d->strata = {{MAT_ROCK, 0, 3, 0}, {MAT_DEEPROCK, 35, 4, 0}};
  std::stable_sort(d->strata.begin(), d->strata.end(), [](auto& a, auto& b) { return a.from < b.from; });
  for (auto& o : all.value("ores", json::array())) {
    WgOre O;
    O.name = o.value("name", "ore");
    O.material = matOf(o.value("material", O.name), MAT_ROCK);
    O.depth = jv2(o, "depth", O.depth);
    O.size = std::max(0.5f, o.value("size", O.size));
    O.rarity = std::clamp(o.value("rarity", O.rarity), 0.0f, 1.0f);
    O.vein = o.value("shape", std::string("blob")) == "vein";
    vec2 t = jv2(o, "tiers", vec2(1, 99));
    if (o.contains("tier")) t = vec2(o["tier"].get<float>());
    O.tiers = ivec2(t);
    if (o.contains("biomes") && o["biomes"].is_object())
      for (auto& [k, v] : o["biomes"].items()) O.biomes.push_back({k, v.get<float>()});
    if (O.material != MAT_ROCK) d->ores.push_back(std::move(O));
  }
  for (auto& c : all.value("caveBiomes", json::array())) {
    WgCaveBiome C;
    C.name = c.value("name", "cave");
    C.depth = jv2(c, "depth", C.depth);
    C.region = c.value("region", C.region);
    C.share = c.value("share", C.share);
    for (auto& s : c.value("scatter", json::array())) C.scatter.push_back(parseScatter(s));
    d->caveBiomes.push_back(std::move(C));
  }
  for (auto& s : all.value("structures", json::array())) {
    WgStructure S;
    S.name = s.value("name", "structure");
    S.prefab = s.value("prefab", std::string());
    S.event = s.value("event", std::string());
    S.underground = s.value("placement", std::string("surface")) == "underground";
    S.spacing = std::max(32.0f, s.value("spacing", S.spacing));
    S.chance = s.value("chance", S.chance);
    S.depth = jv2(s, "depth", S.depth);
    S.size = jv3(s, "size", S.size);
    S.pad = s.value("pad", S.underground ? 0.0f : std::max(S.size.x, S.size.z) * 0.75f);
    vec2 t = jv2(s, "tiers", vec2(1, 99));
    S.tiers = ivec2(t);
    for (auto& b : s.value("biomes", json::array())) if (b.is_string()) S.biomes.push_back(b);
    for (auto& r : s.value("rooms", json::array())) {
      WgRoom R;
      R.prefab = r.value("prefab", std::string());
      vec3 sz = jv3(r, "size", vec3(8, 4, 8));
      R.size = glm::max(ivec3(2), ivec3(glm::round(sz / 2.0f)) * 2);
      R.weight = r.value("weight", 1.0f);
      R.max = r.value("max", 99);
      for (auto& dr : r.value("doors", json::array()))
        if (dr.is_array() && dr.size() >= 4) R.doors.push_back(ivec4(dr[0].get<int>(), dr[1].get<int>(), dr[2].get<int>(), dr[3].get<int>()));
      if (R.doors.empty())   // a door in the middle of each wall
        R.doors = {{R.size.x, 0, R.size.z / 2, 0}, {0, 0, R.size.z / 2, 1}, {R.size.x / 2, 0, R.size.z, 2}, {R.size.x / 2, 0, 0, 3}};
      S.rooms.push_back(std::move(R));
    }
    vec2 rc = jv2(s, "roomCount", vec2(4, 8));
    S.roomCount = ivec2(rc);
    d->structures.push_back(std::move(S));
  }
  return d;
}
}  // namespace

int WorldgenData::find(const std::string& b) const {
  for (int i = 0; i < (int)biomes.size(); i++) if (biomes[i].name == b) return i;
  return -1;
}
std::shared_ptr<const WorldgenData> worldgenData() {
  std::lock_guard lk(g_mu);
  if (!g_data) {
    auto d = build();
    d->version = ++g_ver;
    g_data = d;
  }
  return g_data;
}
void worldgenReload() {
  auto d = build();
  std::lock_guard lk(g_mu);
  d->version = ++g_ver;
  g_data = d;
}
u64 worldgenVersion() { return g_ver.load(); }
std::string materialName(u8 m) { return materials()[m].name; }

// ---- generator 2 ----------------------------------------------------------------------------------------------------
static const int kUAxis[3] = {2, 0, 0}, kVAxis[3] = {1, 2, 1};
static dvec3 cubeDir(int face, double u, double v) {
  int a = face / 2;
  dvec3 p(0);
  p[a] = face % 2 ? -1.0 : 1.0;
  p[kUAxis[a]] = std::tan(u * PI * 0.25);
  p[kVAxis[a]] = std::tan(v * PI * 0.25);
  return glm::normalize(p);
}
static void dirToFace(dvec3 d, int& face, double& u, double& v) {
  dvec3 ad = glm::abs(d);
  int a = ad.x >= ad.y && ad.x >= ad.z ? 0 : ad.y >= ad.z ? 1 : 2;
  face = a * 2 + (d[a] < 0 ? 1 : 0);
  u = std::atan(d[kUAxis[a]] / ad[a]) * 4.0 / PI;
  v = std::atan(d[kVAxis[a]] / ad[a]) * 4.0 / PI;
}

struct PlanetGen::Wg {
  std::shared_ptr<const WorldgenData> data;
  std::vector<int> biomes, ores, structs;
  float climT = 0.5f, climM = 0.5f, tempNoise = 0.14f, humNoise = 0.4f;
  FastNoiseLite nt, nm, nl, dune, cavern, soil;   // (soil: the same field as the generator's own)
  std::vector<FastNoiseLite> oreA, oreB;
  float oreLo = 1e9f, oreHi = -1e9f;
  u64 key = 0;   // structure cache key (this generator's seed, data and tier)
};

static FastNoiseLite wgNoise(u64 seed, int salt, float freq, int oct) {
  FastNoiseLite n;
  n.SetSeed((int)(hashCombine(seed, (u64)salt) % 2000000011ULL));
  n.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
  n.SetFrequency(freq);
  n.SetFractalType(oct > 1 ? FastNoiseLite::FractalType_FBm : FastNoiseLite::FractalType_None);
  n.SetFractalOctaves(oct);
  return n;
}

void PlanetGen::wgInit() {
  if (p_.biomes == "none") return;
  auto w = std::make_shared<Wg>();
  w->data = worldgenData();
  const WorldgenData& D = *w->data;
  // which biomes: all, or the listed names
  std::vector<std::string> only;
  {
    std::string cur;
    for (char c : p_.biomes + ",") {
      if (c == ',' || c == ' ') {
        if (!cur.empty()) only.push_back(cur);
        cur.clear();
      } else cur += c;
    }
  }
  for (int i = 0; i < (int)D.biomes.size(); i++) {
    if (!only.empty() && std::find(only.begin(), only.end(), D.biomes[i].name) == only.end()) continue;
    if (D.biomes[i].beach && !p_.ocean) continue;
    w->biomes.push_back(i);
  }
  for (int i = 0; i < (int)D.ores.size(); i++) {
    const WgOre& o = D.ores[i];
    if (p_.tier < o.tiers.x || p_.tier > o.tiers.y) continue;
    w->ores.push_back(i);
    w->oreA.push_back(wgNoise(p_.seed, 300 + i, 1.0f / (o.vein ? o.size * 5.0f : o.size * 1.6f), o.vein ? 1 : 2));
    w->oreB.push_back(wgNoise(p_.seed, 400 + i, 1.0f / (o.size * 5.0f), 1));
    w->oreLo = std::min(w->oreLo, o.depth.x), w->oreHi = std::max(w->oreHi, o.depth.y);
  }
  for (int i = 0; i < (int)D.structures.size(); i++) {
    const WgStructure& s = D.structures[i];
    if (p_.tier < s.tiers.x || p_.tier > s.tiers.y) continue;
    w->structs.push_back(i);
  }
  Climate c = lifeClimate(p_);
  w->climT = c.temperature, w->climM = c.moisture;
  double wl = flat() ? 900.0 : std::clamp(p_.radius * 0.2, 200.0, 900.0);
  u64 cs = hashCombine(p_.seed, 0x42494F4DULL);   // "BIOM"
  w->nt = wgNoise(cs, 1, float(1.0 / wl), 3);
  w->nm = wgNoise(cs, 2, float(1.0 / wl), 3);
  w->nl = wgNoise(cs, 3, 1.0f / 9000.0f, 2);
  w->dune = wgNoise(cs, 4, 1.0f / 38.0f, 1);
  w->cavern = wgNoise(cs, 5, 1.0f / 64.0f, 2);
  w->soil.SetSeed((int)(p_.seed % 2000000011ULL) + 12 * 7919);
  w->soil.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
  w->soil.SetFrequency(1.0f / 20.0f);
  w->soil.SetFractalType(FastNoiseLite::FractalType_None);
  w->key = hashCombine(hashCombine(p_.seed, D.version), (u64)p_.tier * 131 + (u64)(p_.radius * 8) + (flat() ? 7 : 0));
  if (w->biomes.empty() && D.biomes.size()) KWARN("worldgen: no biome matches '%s'", p_.biomes.c_str());
  wg_ = w;
}
u64 PlanetGen::dataVersion() const { return wg_ ? wg_->data->version : 0; }

static float biomeScore(const WgBiome& b, float t, float m, float alt) {
  float dt = (t - b.temperature.x) / std::max(0.02f, b.temperature.y), dm = (m - b.humidity.x) / std::max(0.02f, b.humidity.y);
  float s = std::exp(-(dt * dt + dm * dm)) * b.weight;
  if (b.altitude.x > -9e3f) s *= glm::smoothstep(b.altitude.x - 4, b.altitude.x + 4, alt);
  if (b.altitude.y < 9e3f) s *= 1 - glm::smoothstep(b.altitude.y - 4, b.altitude.y + 4, alt);
  return s;
}

float PlanetGen::wgHeight(dvec3 q, float c, float land, float mountain, float hillsN, BiomeHit* bh, bool pads) const {
  const Wg& W = *wg_;
  const WorldgenData& D = *W.data;
  float base = p_.continentHeight * (2 * land - 1);
  float mount = p_.mountainHeight * mountain * mountain * glm::smoothstep(0.05f, 0.6f, c);
  float hills = hillsN * p_.hillHeight * (0.4f + 0.6f * land);
  float h0 = base + mount + hills;
  if (W.biomes.empty()) return h0;
  float t, m;
  {   // the climate here (temperature by latitude and height, humidity; wetter near the sea)
    float lat = flat() ? 0.5f + 0.5f * W.nl.GetNoise((float)q.x, (float)q.z) : (float)(std::abs(q.y) / std::max(1.0, glm::length(q)));
    float above = std::max(0.0f, h0 - p_.seaLevel);
    t = W.climT + 0.16f - lat * 0.32f - above / std::max(60.0f, p_.snowLine - p_.seaLevel) * 0.3f;
    t += W.nt.GetNoise((float)q.x, (float)q.y, (float)q.z) * W.tempNoise;
    m = W.climM + W.nm.GetNoise((float)q.x, (float)q.y, (float)q.z) * W.humNoise;
    if (p_.ocean && above < 40) m += 0.12f * (1 - above / 40);
    t = std::clamp(t, 0.0f, 1.0f), m = std::clamp(m, 0.0f, 1.0f);
  }
  float sum = 0, wm = 0, wh = 0, off = 0, dun = 0, fl = 0;
  float s0 = 0, s1 = 0;
  int b0 = -1, b1 = -1;
  float alt = h0 - p_.seaLevel;
  for (int i : W.biomes) {
    const WgBiome& B = D.biomes[i];
    float s = biomeScore(B, t, m, alt);
    if (s > s0) s1 = s0, b1 = b0, s0 = s, b0 = i;
    else if (s > s1) s1 = s, b1 = i;
    float w = s * s;
    sum += w;
    wm += w * B.mountains, wh += w * B.hills, off += w * B.offset, dun += w * B.dunes, fl += w * B.flatten;
  }
  if (sum < 1e-12f) {   // nothing fits: the nearest box wins outright
    b0 = W.biomes[0];
    const WgBiome& B = D.biomes[b0];
    sum = 1, wm = B.mountains, wh = B.hills, off = B.offset, dun = B.dunes, fl = B.flatten, s0 = 1, s1 = 0;
  }
  wm /= sum, wh /= sum, off /= sum, dun /= sum, fl /= sum;
  float keep = 1 - std::clamp(fl, 0.0f, 1.0f);
  float h = base + mount * wm * keep + hills * wh * keep + off;
  if (dun > 0.01f) {
    float r = 1 - std::abs(W.dune.GetNoise((float)q.x, (float)q.y * 0.6f, (float)q.z));
    h += dun * (r * r - 0.4f) * glm::smoothstep(p_.seaLevel + 1, p_.seaLevel + 6, h);
  }
  if (bh) {
    bh->biome = b0, bh->second = b1;
    bh->blend = s0 + s1 > 0 ? s1 / (s0 + s1) : 0;
    bh->temperature = t, bh->humidity = m;
  }
  if (pads && !W.structs.empty()) {   // surface structures flatten their pad (inside their own cell: one lookup)
    for (int di : W.structs) {
      const WgStructure& S = D.structures[di];
      if (S.underground || S.pad <= 0) continue;
      int f = -1, N = 1;
      i64 cx, cz;
      if (flat()) cx = (i64)std::floor(q.x / S.spacing), cz = (i64)std::floor(q.z / S.spacing);
      else {
        N = std::max(1, (int)std::ceil(p_.radius * PI * 0.5 / S.spacing));
        double u, v;
        dirToFace(glm::normalize(q), f, u, v);
        cx = std::clamp((i64)std::floor((u + 1) * 0.5 * N), (i64)0, (i64)N - 1), cz = std::clamp((i64)std::floor((v + 1) * 0.5 * N), (i64)0, (i64)N - 1);
      }
      auto P = placeCell(di, f, cx, cz, N);
      if (!P) continue;
      const WgPlaced& s = *P;
      dvec3 up = flat() ? dvec3(0, 1, 0) : glm::normalize(s.pos);
      dvec3 basePt = flat() ? dvec3(s.pos.x, 0, s.pos.z) : up * p_.radius;
      double dist = glm::length(q - basePt);
      float w = 1 - glm::smoothstep(S.pad * 0.6f, S.pad * 1.4f, (float)dist);
      float padH = float(glm::dot(s.pos - basePt, up));
      if (w > 0) h = glm::mix(h, padH, w);
    }
  }
  return h;
}

// stretched along "up" so caverns are wider than tall
static dvec3 cavernSpace(dvec3 p, bool flat, double R) {
  if (flat) return dvec3(p.x, p.y * 1.8, p.z);
  double r = glm::length(p);
  return p * ((R + (r - R) * 1.8) / std::max(r, 1e-6));
}

float PlanetGen::wgCarve(dvec3 p, float d, float voxel, const std::vector<WgPlaced>* st) const {
  const Wg& W = *wg_;
  float depth = -d;
  if (p_.caverns > 0 && voxel <= 4.0f && depth > 4 && depth < p_.maxDepth * 0.95f) {
    dvec3 c = cavernSpace(p, flat(), p_.radius);
    float n = W.cavern.GetNoise((float)c.x, (float)c.y, (float)c.z);
    float thr = 0.62f - 0.3f * p_.caverns;
    thr += (1 - glm::smoothstep(4.0f, 22.0f, depth)) * 0.6f + glm::smoothstep(p_.maxDepth * 0.7f, p_.maxDepth * 0.95f, depth) * 0.6f;
    float cd = (thr - n) * 60.0f;
    if (cd < 8.0f) d = std::max(d, -cd);
  }
  if (!W.structs.empty()) {
    if (st) {
      if (!st->empty()) d = wgRooms(p, d, *st);
    } else {
      thread_local std::vector<WgPlaced> near;
      near.clear();
      structuresIn(p - dvec3(0.5), p + dvec3(0.5), near);
      if (!near.empty()) d = wgRooms(p, d, near);
    }
  }
  return d;
}

float PlanetGen::wgRooms(dvec3 p, float d, const std::vector<WgPlaced>& st) const {
  for (const WgPlaced& s : st) {
    dvec3 rel = p - s.pos;
    if (glm::dot(rel, rel) > sq((double)s.radius + 1.0)) continue;
    vec3 l = vec3(glm::conjugate(s.rot) * rel);
    for (auto& r : s.rooms) {
      vec3 c = (r.lo + r.hi) * 0.5f, h = (r.hi - r.lo) * 0.5f;
      vec3 q = glm::abs(l - c) - h;
      float sd = glm::length(glm::max(q, vec3(0))) + std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
      d = std::max(d, -sd);
    }
  }
  return d;
}

void PlanetGen::wgOre(dvec3 p, float depth, int biome, WgSample& s) const {
  const Wg& W = *wg_;
  if (W.ores.empty() || depth < W.oreLo || depth > W.oreHi) return;
  const WorldgenData& D = *W.data;
  for (size_t k = 0; k < W.ores.size(); k++) {
    const WgOre& o = D.ores[W.ores[k]];
    if (depth < o.depth.x || depth > o.depth.y) continue;
    float bias = 1;
    if (biome >= 0 && !o.biomes.empty())
      for (auto& [n, b] : o.biomes) if (D.biomes[biome].name == n) bias = b;
    if (bias <= 0) continue;
    float thr, v;
    if (o.vein) {
      float a = W.oreA[k].GetNoise((float)p.x, (float)p.y, (float)p.z), b = W.oreB[k].GetNoise((float)p.x, (float)p.y, (float)p.z);
      v = 1 - std::max(std::abs(a), std::abs(b));
      thr = glm::mix(0.86f, 0.95f, o.rarity);
    } else {
      v = W.oreA[k].GetNoise((float)p.x, (float)p.y, (float)p.z);
      thr = glm::mix(0.52f, 0.78f, o.rarity);
    }
    thr -= (p_.ores - 0.5f) * 0.15f + 0.08f * std::log2(bias);
    thr += (1 - glm::smoothstep(o.depth.x, o.depth.x + 3, depth)) * 0.3f + (1 - glm::smoothstep(o.depth.y, o.depth.y - 3, depth)) * 0.3f;
    float score = (v - thr) / std::max(0.02f, 1 - thr);
    if (score > s.oreScore) s.oreScore = score, s.ore = (int)k;
  }
}

u8 PlanetGen::wgMaterial(dvec3 p, float d, const WgSample& s, float voxel) const {
  if (d >= 0) return MAT_AIR;
  const Wg& W = *wg_;
  const WorldgenData& D = *W.data;
  float depth = std::max(0.0f, -d - voxel * 1.5f);
  if (voxel <= 1.0f && s.ore >= 0 && s.oreScore > 0 && -d > 0.3f) return D.ores[W.ores[s.ore]].material;
  float soilN = W.soil.GetNoise(p.x, p.y, p.z);
  int b = s.b0;
  if (s.b1 >= 0) {   // borders: patches of the neighbour, more of them the closer the two are
    float pick = glm::smoothstep(0.25f, 0.5f, s.blend) * 0.5f;
    if (soilN * 0.5f + 0.5f < pick) b = s.b1;
  }
  float soilD = p_.soilDepth * (0.6f + 0.8f * (soilN * 0.5f + 0.5f));
  if (depth < soilD) {
    double alt = altitude(p);
    u8 top = MAT_SOIL, sub = MAT_SOIL, shore = MAT_SAND, snow = MAT_SNOW;
    if (b >= 0) top = D.biomes[b].top, sub = D.biomes[b].sub, shore = D.biomes[b].shore, snow = D.biomes[b].snow;
    if (p_.ocean && alt < p_.seaLevel + 1.8 + soilN * 1.2) return shore;
    if (alt > p_.snowLine + soilN * 25.0f) return snow;
    return depth < std::max(0.4f, soilD * 0.5f) ? top : sub;
  }
  u8 m = MAT_ROCK;
  if (!flat()) {
    double r = glm::length(p);
    for (auto& S : D.strata)
      if (S.core > 0 && r < S.core * p_.radius) m = S.material;
    if (m != MAT_ROCK) return m;
  }
  for (auto& S : D.strata)
    if (S.core <= 0 && depth >= S.from + soilN * S.jitter) m = S.material;
  return m;
}

BiomeHit PlanetGen::biome(dvec3 p) const {
  BiomeHit h;
  if (!wg_) return h;
  dvec3 q = flat() ? dvec3(p.x, 0, p.z) : glm::normalize(p) * p_.radius;
  heightBiome(q, &h, false);
  return h;
}
BiomeHit biomeAt(const PlanetGen& gen, dvec3 p) { return gen.biome(p); }

// ---- structures -----------------------------------------------------------------------------------------------------
namespace {
struct CellCache {
  std::unordered_map<u64, std::shared_ptr<const WgPlaced>> map;   // null = nothing in that cell
};
thread_local CellCache t_cells;

// lay out a dungeon: rooms on a 2 m grid joined door to door by 2 m passages
void layoutRooms(const WgStructure& S, Rng& r, std::vector<WgPlaced::Room>& out) {
  std::vector<int> used(S.rooms.size(), 0);
  auto pickRoom = [&]() {
    float tot = 0;
    for (size_t i = 0; i < S.rooms.size(); i++) if (used[i] < S.rooms[i].max) tot += S.rooms[i].weight;
    float x = (float)r.uniform() * tot;
    for (size_t i = 0; i < S.rooms.size(); i++) {
      if (used[i] >= S.rooms[i].max) continue;
      x -= S.rooms[i].weight;
      if (x <= 0) return (int)i;
    }
    return -1;
  };
  static const ivec3 kDir[4] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
  struct Open { ivec3 at; int dir; };
  std::vector<Open> open;
  std::vector<std::pair<ivec3, ivec3>> boxes;
  int first = pickRoom();
  if (first < 0) return;
  const WgRoom& R0 = S.rooms[first];
  ivec3 lo0 = -ivec3(R0.size.x / 4 * 2, 0, R0.size.z / 4 * 2);
  boxes.push_back({lo0, lo0 + R0.size});
  out.push_back({vec3(lo0), vec3(lo0 + R0.size), first});
  used[first]++;
  for (auto& dr : R0.doors) open.push_back({lo0 + ivec3(dr), dr.w});
  int want = r.irange(S.roomCount.x, std::max(S.roomCount.x, S.roomCount.y));
  for (int tries = 0; tries < 200 && (int)boxes.size() < want && !open.empty(); tries++) {
    size_t oi = (size_t)r.irange(0, (int)open.size() - 1);
    Open o = open[oi];
    int ri = pickRoom();
    if (ri < 0) break;
    const WgRoom& R = S.rooms[ri];
    int need = o.dir ^ 1;   // the opposite face
    std::vector<int> cand;
    for (int i = 0; i < (int)R.doors.size(); i++) if (R.doors[i].w == need) cand.push_back(i);
    if (cand.empty()) continue;
    ivec4 dr = R.doors[cand[(size_t)r.irange(0, (int)cand.size() - 1)]];
    ivec3 lo = o.at + kDir[o.dir] * 2 - ivec3(dr);
    ivec3 hi = lo + R.size;
    bool hit = false;
    for (auto& [a, b] : boxes)
      if (lo.x < b.x + 1 && hi.x > a.x - 1 && lo.y < b.y + 1 && hi.y > a.y - 1 && lo.z < b.z + 1 && hi.z > a.z - 1) { hit = true; break; }
    if (hit) continue;
    open.erase(open.begin() + (long)oi);
    boxes.push_back({lo, hi});
    out.push_back({vec3(lo), vec3(hi), ri});
    used[ri]++;
    // the passage: 2 m wide, 2.6 m high, through the 2 m of rock between the doors
    vec3 a = vec3(o.at), b = vec3(o.at + kDir[o.dir] * 2);
    vec3 side = o.dir < 2 ? vec3(0, 0, 1) : vec3(1, 0, 0);
    vec3 plo = glm::min(a, b) - side * 1.0f - vec3(kDir[o.dir]) * 0.0f, phi = glm::max(a, b) + side * 1.0f + vec3(0, 2.6f, 0);
    plo -= glm::abs(vec3(kDir[o.dir])) * 0.5f, phi += glm::abs(vec3(kDir[o.dir])) * 0.5f;
    out.push_back({plo, phi, -1});
    for (int i = 0; i < (int)R.doors.size(); i++)
      if (R.doors[i] != dr) open.push_back({lo + ivec3(R.doors[i]), R.doors[i].w});
  }
}
}  // namespace

std::shared_ptr<const WgPlaced> PlanetGen::placeCell(int di, int f, i64 x, i64 z, int N) const {
  const Wg& W = *wg_;
  const WorldgenData& D = *W.data;
  const WgStructure& S = D.structures[di];
  double sp = S.spacing;
  if (t_cells.map.size() > 4096) t_cells.map.clear();
      u64 ck = hashCombine(hashCombine(W.key, (u64)di * 977 + (u64)(f + 1)), (u64(x) & 0xffffffffULL) << 32 | (u64(z) & 0xffffffffULL));
  auto it = t_cells.map.find(ck);
  if (it == t_cells.map.end()) {
    std::shared_ptr<WgPlaced> P;
    Rng r(ck);
    if (r.uniform() < S.chance) {
      float reach = std::max({S.size.x, S.size.z, S.pad * 1.4f});
      double m = std::clamp(reach / sp, 0.05, 0.4);
      double s = r.range(m, 1 - m), t = r.range(m, 1 - m);
      dvec3 q, up;
      if (f < 0) q = dvec3((x + s) * sp, 0, (z + t) * sp), up = dvec3(0, 1, 0);
      else {
        double du = 2.0 / N;
        up = cubeDir(f, -1 + (x + s) * du, -1 + (z + t) * du);
        q = up * p_.radius;
      }
      BiomeHit bh;
      float h = heightBiome(q, &bh, false);
      bool ok = !(S.biomes.size() && (bh.biome < 0 || std::find(S.biomes.begin(), S.biomes.end(), D.biomes[bh.biome].name) == S.biomes.end()));
      if (!S.underground && p_.ocean && h < p_.seaLevel + 1) ok = false;
      if (ok) {
        P = std::make_shared<WgPlaced>();
        P->def = di;
        P->id = ck;
        double depth = S.underground ? r.range(S.depth.x, std::max(S.depth.x, S.depth.y)) : 0.0;
        P->pos = q + up * (double)h - up * depth;
        double yaw = r.irange(0, 3) * PI * 0.5;
        P->rot = dquat(glm::rotation(dvec3(0, 1, 0), up)) * glm::angleAxis(yaw, dvec3(0, 1, 0));
        if (S.rooms.empty()) P->rooms.push_back({vec3(-S.size.x * 0.5f, 0.05f, -S.size.z * 0.5f), vec3(S.size.x * 0.5f, S.size.y, S.size.z * 0.5f), -1});
        else {
          layoutRooms(S, r, P->rooms);
          if (S.underground && !P->rooms.empty()) {   // an entrance shaft up from the first room
            auto& R0 = P->rooms[0];
            vec3 c = (R0.lo + R0.hi) * 0.5f;
            P->rooms.push_back({vec3(c.x - 1.5f, R0.hi.y - 0.5f, c.z - 1.5f), vec3(c.x + 1.5f, (float)depth + 4.0f, c.z + 1.5f), -2});
          }
        }
        for (auto& rm : P->rooms) P->radius = std::max(P->radius, std::max(glm::length(rm.lo), glm::length(rm.hi)));
      }
    }
    it = t_cells.map.emplace(ck, P).first;
  }
  return it->second;
}

void PlanetGen::structuresIn(dvec3 lo, dvec3 hi, std::vector<WgPlaced>& out) const {
  if (!wg_ || wg_->structs.empty()) return;
  const Wg& W = *wg_;
  const WorldgenData& D = *W.data;
  if (t_cells.map.size() > 4096) t_cells.map.clear();
  dvec3 mid = (lo + hi) * 0.5;
  for (int di : W.structs) {
    const WgStructure& S = D.structures[di];
    double sp = S.spacing;
    // cells round the box's centre (structures stay inside their cell, so the cell and its neighbours cover it)
    std::vector<std::tuple<int, i64, i64>> cells;
    int N = 1;
    if (flat()) {
      i64 x0 = (i64)std::floor(lo.x / sp) - 1, x1 = (i64)std::floor(hi.x / sp) + 1;
      i64 z0 = (i64)std::floor(lo.z / sp) - 1, z1 = (i64)std::floor(hi.z / sp) + 1;
      for (i64 z = z0; z <= z1; z++)
        for (i64 x = x0; x <= x1; x++) cells.push_back({-1, x, z});
    } else {   // the cells of the box's corners and centre, and their neighbours
      N = std::max(1, (int)std::ceil(p_.radius * PI * 0.5 / sp));
      for (int c = 0; c < 9; c++) {
        dvec3 q = c == 8 ? mid : dvec3(c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z);
        if (glm::length(q) < 1e-6) continue;
        int f;
        double u, v;
        dirToFace(glm::normalize(q), f, u, v);
        i64 cx = (i64)std::floor((u + 1) * 0.5 * N), cz = (i64)std::floor((v + 1) * 0.5 * N);
        for (int dz = -1; dz <= 1; dz++)
          for (int dx = -1; dx <= 1; dx++) {
            i64 x = cx + dx, z = cz + dz;
            if (x < 0 || z < 0 || x >= N || z >= N) continue;
            auto key = std::make_tuple(f, x, z);
            if (std::find(cells.begin(), cells.end(), key) == cells.end()) cells.push_back(key);
          }
      }
    }
    for (auto [f, x, z] : cells) {
      auto P = placeCell(di, f, x, z, N);
      if (!P) continue;
      dvec3 cl = glm::clamp(P->pos, lo, hi);
      if (glm::length(P->pos - cl) > P->radius + 1.0) continue;
      bool dup = false;
      for (auto& o : out) dup |= o.id == P->id;
      if (!dup) out.push_back(*P);
    }
  }
}

}  // namespace kosmos
