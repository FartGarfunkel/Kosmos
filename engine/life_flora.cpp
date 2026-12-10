// life_flora.cpp: climate, biomes and procedural plants (life.h).
//
// A species id is "<form>:<seed>". Everything about it (shape, size, colours, niche, how it scatters) is rolled from
// the seed and the climate of the terrain it grows on, so it needs no storage. Shapes are grown into an abstract
// structure first (branches as polylines with radii, leaf clusters, fronds, petals...) with one random stream, then
// emitted as triangles for the near or the far LOD with another: both LODs are the same plant.
// Trees are grown the way DokuQuest's tree grower does it (gen/tree_grow.cpp, the owner's own code): a trunk that
// tapers and leans as it climbs, limbs at golden-angle azimuths and the species' angle, limbs out of limbs, leafy
// crowns at their ends shaped by the crown style (round, spread, column, umbrella, weep, helix, cone, palm), but as
// continuous tubes and leaf blobs instead of cells.
#include <FastNoiseLite.h>

#include <algorithm>
#include <mutex>

#include "app.h"
#include "life_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

// ---- colours --------------------------------------------------------------------------------------------------------
static vec3 hsv2rgb(float h, float s, float v) {
  h = h - std::floor(h);
  vec3 k = glm::clamp(glm::abs(glm::fract(vec3(h) + vec3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f)) * 6.0f - vec3(3.0f)) - vec3(1.0f), vec3(0.0f), vec3(1.0f));
  return v * glm::mix(vec3(1.0f), k, s);
}
static vec3 rgb2hsv(vec3 c) {
  float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b}), d = mx - mn;
  float h = 0;
  if (d > 1e-6f) {
    if (mx == c.r) h = std::fmod((c.g - c.b) / d, 6.0f);
    else if (mx == c.g) h = (c.b - c.r) / d + 2;
    else h = (c.r - c.g) / d + 4;
    h /= 6;
    if (h < 0) h += 1;
  }
  return vec3(h, mx > 1e-6f ? d / mx : 0.0f, mx);
}
static vec3 hueShift(vec3 c, float deg) {   // rotate round the grey axis (as space.cpp's palettes do)
  float a = glm::radians(deg), cs = std::cos(a), sn = std::sin(a);
  vec3 k(0.57735f);
  return glm::clamp(c * cs + glm::cross(k, c) * sn + k * glm::dot(k, c) * (1 - cs), vec3(0), vec3(1));
}
static vec3 saturate(vec3 c, float s) {
  float g = glm::dot(c, vec3(0.3f, 0.59f, 0.11f));
  return glm::clamp(glm::mix(vec3(g), c, s), vec3(0), vec3(1));
}

// ---- climate --------------------------------------------------------------------------------------------------------
Climate lifeClimate(const PlanetParams& p) {
  Climate c;
  c.seed = hashCombine(p.seed, 0x4C494645ULL);   // "LIFE"
  c.flat = p.shape == TerrainShape::Plane;
  c.radius = p.radius;
  c.ocean = p.ocean;
  c.seaLevel = p.seaLevel;
  c.snowLine = p.snowLine;
  c.maxHeight = p.maxHeight;
  c.leaf = p.grassColor, c.soil = p.soilColor, c.rock = p.rockColor, c.sand = p.sandColor;
  // warmth: the generator's palettes put the snow line far up on hot worlds and below the sea on cold ones
  float ratio = p.snowLine / std::max(30.0f, p.maxHeight);
  float t = ratio < 0 ? 0.1f : ratio > 2 ? 0.88f : std::clamp(0.3f + (ratio - 0.3f) * 0.45f, 0.2f, 0.8f);
  vec3 g = rgb2hsv(p.grassColor);
  if (g.y < 0.25f && g.z > 0.6f) t = std::min(t, 0.18f);   // pale, grey-blue "grass": frost
  c.temperature = t;
  // wetness: a sea, and how green the living colour is
  float m = p.ocean ? 0.55f : 0.22f;
  float green = p.grassColor.g - std::max(p.grassColor.r, p.grassColor.b);
  m += std::clamp(green * 1.2f, -0.25f, 0.12f);
  if (t > 0.8f) m -= 0.12f;
  c.moisture = std::clamp(m, 0.05f, 0.95f);
  // alien: a saturated living colour outside the yellow-brown-green band
  float hue = g.x * 360.0f;
  float off = hue < 25 ? 25 - hue : hue > 150 ? std::min(hue - 150, 385 - hue) : 0.0f;
  c.alien = g.y > 0.2f ? std::clamp(off / 45.0f, 0.0f, 1.0f) : 0.0f;
  c.life = t < 0.12f ? 0.35f : 1.0f;
  return c;
}

Climate lifeClimateOf(const Scene& sc, u32 te) {
  Entity* e = sc.get(te);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t) return Climate{};
  Climate c = lifeClimate(t->p);
  if (Atmosphere* a = e->get<Atmosphere>()) {
    c.sky = a->rayleigh;
    c.life *= std::clamp(0.4f + a->density * 0.6f, 0.4f, 1.0f);
  } else if (!c.flat) c.life *= 0.3f;   // no air: lichens and crystals
  if (Body* b = e->get<Body>()) c.gravity = (float)b->surfaceGravity();
  else
    for (auto& [id, ep] : sc.entities())
      if (World* w = ep->get<World>()) c.gravity = glm::length(w->gravity);
  return c;
}

static FastNoiseLite biomeNoise(u64 seed, int salt, float freq) {
  FastNoiseLite n;
  n.SetSeed((int)(hashCombine(seed, (u64)salt) % 2000000011ULL));
  n.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
  n.SetFractalType(FastNoiseLite::FractalType_FBm);
  n.SetFractalOctaves(3);
  n.SetFrequency(freq);
  return n;
}

BiomeSample lifeBiomeAt(const PlanetGen& gen, const Climate& c, dvec3 p) {
  BiomeSample b;
  b.altitude = (float)gen.altitude(p);
  double wl = c.flat ? 900.0 : std::max(200.0, c.radius * 0.3);
  FastNoiseLite nt = biomeNoise(c.seed, 1, (float)(1.0 / wl)), nm = biomeNoise(c.seed, 2, (float)(1.0 / wl));
  float lat;
  if (c.flat) {
    FastNoiseLite nl = biomeNoise(c.seed, 3, 1.0f / 9000.0f);
    lat = 0.5f + 0.5f * nl.GetNoise((float)p.x, (float)p.z);
  } else lat = (float)(std::abs(p.y) / std::max(1.0, glm::length(p)));
  float t = c.temperature + 0.16f - lat * 0.32f;
  float above = std::max(0.0f, b.altitude - c.seaLevel);
  t -= above / std::max(60.0f, c.snowLine - c.seaLevel) * 0.3f;
  t += nt.GetNoise((float)p.x, (float)p.y, (float)p.z) * 0.1f;
  float m = c.moisture + nm.GetNoise((float)p.x, (float)p.y, (float)p.z) * 0.34f;
  if (c.ocean && above < 12) m += 0.15f * (1 - above / 12);
  b.temperature = std::clamp(t, 0.0f, 1.0f);
  b.moisture = std::clamp(m, 0.0f, 1.0f);
  return b;
}

const char* lifeBiomeName(const BiomeSample& b) {
  float t = b.temperature, m = b.moisture;
  if (t < 0.16f) return m < 0.4f ? "ice" : "tundra";
  if (t < 0.34f) return m < 0.3f ? "cold steppe" : "taiga";
  if (t < 0.66f) return m < 0.25f ? "steppe" : m < 0.5f ? "grassland" : m < 0.78f ? "forest" : "swamp";
  return m < 0.2f ? "desert" : m < 0.45f ? "savanna" : m < 0.7f ? "dry forest" : "rainforest";
}

float lifeNicheFit(const BiomeSample& b, vec2 temp, vec2 moist) {
  float dt = (b.temperature - temp.x) / std::max(0.02f, temp.y), dm = (b.moisture - moist.x) / std::max(0.02f, moist.y);
  return std::exp(-(dt * dt + dm * dm) * 0.9f);
}

// ---- names ----------------------------------------------------------------------------------------------------------
static std::string madeUpName(u64 seed, int syllables) {
  static const char* on[] = {"b", "c", "d", "f", "g", "h", "k", "l", "m", "n", "p", "r", "s", "t", "v", "z", "br", "gr", "kl", "th", "sh", "dr", "qu", "xy"};
  static const char* nu[] = {"a", "e", "i", "o", "u", "ae", "io", "ou", "y", "ea"};
  Rng r(seed);
  std::string s;
  for (int i = 0; i < syllables; i++) s += std::string(on[r.next() % 24]) + nu[r.next() % 10];
  if (r.chance(0.5)) s += on[r.next() % 16];
  s[0] = (char)std::toupper((unsigned char)s[0]);
  return s;
}

// ---- species --------------------------------------------------------------------------------------------------------
// where each form grows best on its own (temperature centre, half-width, moisture centre, half-width)
static const vec4 kFormNiche[] = {
    {0.5f, 0.26f, 0.62f, 0.3f},  {0.3f, 0.22f, 0.5f, 0.35f},  {0.8f, 0.18f, 0.68f, 0.3f}, {0.5f, 0.36f, 0.45f, 0.36f},
    {0.82f, 0.2f, 0.12f, 0.18f}, {0.72f, 0.24f, 0.25f, 0.24f}, {0.5f, 0.45f, 0.5f, 0.45f}, {0.5f, 0.35f, 0.5f, 0.42f},
    {0.55f, 0.26f, 0.6f, 0.3f},  {0.6f, 0.25f, 0.8f, 0.25f},   {0.45f, 0.3f, 0.75f, 0.3f}, {0.5f, 0.5f, 0.2f, 0.4f}};
static const char* kForms[] = {"tree", "conifer", "palm", "bush", "cactus", "succulent", "alien", "grass", "flower", "fern", "mushroom", "crystal"};
const char* floraFormName(FloraForm f) { return (int)f < (int)FloraForm::Count ? kForms[(int)f] : "?"; }

bool lifeFloraParse(const std::string& id, FloraForm& form, u64& seed) {
  size_t c = id.find(':');
  std::string f = c == std::string::npos ? id : id.substr(0, c);
  int k = -1;
  for (int i = 0; i < (int)FloraForm::Count; i++)
    if (f == kForms[i]) k = i;
  if (k < 0) return false;
  form = (FloraForm)k;
  seed = 1;
  if (c != std::string::npos) {
    const std::string s = id.substr(c + 1);
    if (s.empty() || !std::all_of(s.begin(), s.end(), ::isdigit)) seed = hashString(s);
    else seed = std::stoull(s);
  }
  return true;
}
std::string lifeFloraId(FloraForm form, u64 seed) { return std::string(floraFormName(form)) + ":" + std::to_string(seed); }

FloraSpecies lifeFloraSpecies(const std::string& id, const Climate& c) {
  FloraSpecies s;
  if (!lifeFloraParse(id, s.form, s.seed)) s.form = FloraForm::Bush, s.seed = hashString(id);
  s.id = lifeFloraId(s.form, s.seed);
  Rng r(hashCombine(s.seed, (u64)s.form * 7919 + 11));
  s.name = madeUpName(hashCombine(s.seed, 77), r.irange(2, 3));
  // colours: the world's living colour, darker for trees, turned a little per species; now and then autumn hues
  vec3 base = saturate(c.leaf, 1.25f);
  s.leaf = hueShift(base, (float)r.range(-18, 18)) * (float)r.range(0.75, 1.1);
  if (r.chance(0.14)) s.leaf = saturate(hueShift(base, (float)r.range(-70, -35)), 1.3f) * 1.05f;   // reds, oranges
  s.bark = glm::mix(c.soil, vec3(0.30f, 0.22f, 0.15f), 0.55f) * (float)r.range(0.7, 1.15);
  if (r.chance(0.12)) s.bark = vec3(0.78f, 0.76f, 0.70f) * (float)r.range(0.85, 1.0);   // pale bark
  float ah = (float)r.uniform();
  s.accent = hsv2rgb(ah, (float)r.range(0.55, 0.9), (float)r.range(0.75, 1.0));
  // niche, size and scattering by form (centres moved a little per species)
  // a world's species have adapted to it: their niches sit between their form's and the world's mean climate, spread
  // by the seed, so the forms a palette picks grow somewhere on that world and split its biomes between them
  auto niche = [&](float t, float tw, float m, float mw) {
    s.temp = vec2(std::clamp(glm::mix(t, c.temperature, 0.55f) + (float)r.range(-0.12, 0.12), 0.0f, 1.0f), tw);
    s.moist = vec2(std::clamp(glm::mix(m, c.moisture, 0.55f) + (float)r.range(-0.14, 0.14), 0.0f, 1.0f), mw);
  };
  auto scatter = [&](float dens, float maxD, float lod, float clump, float thr) {
    s.density = dens * (float)r.range(0.7, 1.3), s.maxDistance = maxD, s.lodDistance = lod, s.clump = clump * (float)r.range(0.7, 1.4);
    s.clumpThreshold = thr + (float)r.range(-0.1, 0.1);
  };
  switch (s.form) {
    case FloraForm::Tree:
      niche(0.5f, 0.26f, 0.62f, 0.3f), s.height = (float)r.range(5, 13);
      scatter(0.0045f, 600, 100, 200, 0.0f);
      s.collider = ScatterCollider::Trunk, s.colliderHeight = s.height * 0.55f;
      break;
    case FloraForm::Conifer:
      niche(0.3f, 0.22f, 0.5f, 0.35f), s.height = (float)r.range(8, 19);
      scatter(0.0055f, 700, 110, 260, -0.05f);
      s.collider = ScatterCollider::Trunk, s.colliderHeight = s.height * 0.6f;
      s.leaf = glm::mix(s.leaf, vec3(0.06f, 0.16f, 0.1f), 0.45f);
      break;
    case FloraForm::Palm:
      niche(0.8f, 0.18f, 0.68f, 0.3f), s.height = (float)r.range(5, 11);
      scatter(0.003f, 500, 90, 160, 0.05f);
      s.collider = ScatterCollider::Trunk, s.colliderHeight = s.height * 0.7f, s.maxSlope = 22;
      break;
    case FloraForm::Bush:
      niche(0.5f, 0.36f, 0.45f, 0.36f), s.height = (float)r.range(0.7, 2.4);
      scatter(0.03f, 180, 45, 90, -0.2f);
      s.wind = 0.5f, s.sink = 0.12f, s.alignToNormal = 0.3f, s.maxSlope = 38;
      break;
    case FloraForm::Cactus:
      niche(0.82f, 0.2f, 0.12f, 0.18f), s.height = (float)r.range(1.2, 6);
      scatter(0.006f, 350, 60, 120, -0.1f);
      s.collider = ScatterCollider::Trunk, s.colliderHeight = s.height * 0.8f, s.wind = 0, s.sink = 0.1f;
      s.leaf = saturate(glm::mix(s.leaf, vec3(0.2f, 0.5f, 0.26f), 0.78f), 1.2f) * 1.1f;   // cactus green whatever the land
      break;
    case FloraForm::Succulent:
      niche(0.72f, 0.24f, 0.25f, 0.24f), s.height = (float)r.range(0.35, 1.2);
      scatter(0.03f, 120, 30, 50, -0.15f);
      s.wind = 0.1f, s.shadows = s.height > 0.8f, s.sink = 0.05f, s.alignToNormal = 0.5f, s.maxSlope = 40;
      s.leaf = glm::mix(s.leaf, vec3(0.35f, 0.5f, 0.4f), 0.5f);
      break;
    case FloraForm::Alien:
      niche(0.5f, 0.45f, 0.5f, 0.45f), s.height = (float)r.range(1.0, 8.0);
      scatter(s.height > 4 ? 0.004f : 0.015f, 400, 70, 140, 0.0f);
      s.collider = s.height > 2.5f ? ScatterCollider::Trunk : ScatterCollider::None, s.colliderHeight = s.height * 0.6f, s.wind = 0.3f;
      s.leaf = saturate(hueShift(base, (float)r.range(60, 300)), 1.4f);
      s.accent = hsv2rgb(ah, 0.85f, 1.0f);
      break;
    case FloraForm::Grass:
      niche(0.5f, 0.35f, 0.5f, 0.42f), s.height = (float)r.range(0.3, 0.95);
      scatter(2.2f, 55, 25, 40, -0.4f);
      s.fadeStart = 0.55f, s.shadows = false, s.wind = 1, s.sink = 0.02f, s.alignToNormal = 0.6f, s.maxSlope = 35, s.scaleMin = 0.75f, s.scaleMax = 1.35f;
      s.leaf = saturate(c.leaf, 1.15f) * (float)r.range(0.95, 1.35);
      break;
    case FloraForm::Flower:
      niche(0.55f, 0.26f, 0.6f, 0.3f), s.height = (float)r.range(0.3, 0.8);
      scatter(0.35f, 70, 25, 25, 0.1f);
      s.fadeStart = 0.6f, s.shadows = false, s.wind = 0.8f, s.sink = 0.02f, s.alignToNormal = 0.4f, s.maxSlope = 30;
      break;
    case FloraForm::Fern:
      niche(0.6f, 0.25f, 0.8f, 0.25f), s.height = (float)r.range(0.5, 1.5);
      scatter(0.09f, 90, 30, 60, -0.1f);
      s.shadows = false, s.wind = 0.6f, s.sink = 0.05f, s.alignToNormal = 0.5f, s.maxSlope = 40;
      s.leaf = saturate(s.leaf, 1.2f) * 1.15f;
      break;
    case FloraForm::Mushroom: {
      bool giant = c.alien > 0.3f || r.chance(0.2);
      niche(0.45f, 0.3f, 0.75f, 0.3f), s.height = giant ? (float)r.range(2.0, 6.0) : (float)r.range(0.15, 0.5);
      scatter(giant ? 0.004f : 0.05f, giant ? 300 : 60, giant ? 60 : 20, giant ? 90 : 20, 0.2f);
      s.wind = 0, s.shadows = giant, s.sink = 0.03f;
      if (giant) s.collider = ScatterCollider::Trunk, s.colliderHeight = s.height * 0.7f;
      break;
    }
    case FloraForm::Crystal:
      niche(0.5f, 0.5f, 0.2f, 0.4f), s.height = (float)r.range(0.5, 3.0);
      scatter(0.008f, 250, 50, 80, 0.0f);
      s.wind = 0, s.alignToNormal = 0.7f, s.sink = 0.15f, s.maxSlope = 60;
      s.collider = s.height > 1.2f ? ScatterCollider::Sphere : ScatterCollider::None;
      s.accent = hsv2rgb((float)r.uniform(), (float)r.range(0.4, 0.8), 1.0f);
      break;
    default: break;
  }
  s.colliderRadius = std::max(0.12f, s.height * (s.form == FloraForm::Cactus ? 0.08f : s.form == FloraForm::Crystal ? 0.25f : 0.035f));
  if (s.form == FloraForm::Grass || s.form == FloraForm::Flower) s.lodDistance = 30;
  return s;
}

// ---- geometry -------------------------------------------------------------------------------------------------------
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
const Ico& ico(int subdiv) {
  static const Ico I[3] = {icosphere(0), icosphere(1), icosphere(2)};
  return I[std::clamp(subdiv, 0, 2)];
}

// cheap smooth-ish lumps without a noise object: a few seeded sine waves over the direction
float lumps(vec3 d, u64 seed) {
  Rng r(seed);
  float s = 0;
  for (int k = 0; k < 3; k++) {
    vec3 ax = glm::normalize(vec3((float)r.range(-1, 1), (float)r.range(-1, 1), (float)r.range(-1, 1)) + vec3(1e-3f));
    s += std::sin(glm::dot(d, ax) * (float)r.range(2.5, 5.0) + (float)r.range(0, TAU)) / (float)(k + 1);
  }
  return s * 0.55f;
}

struct Builder {
  WMesh& m;
  float H = 1;          // the plant's height (wind weights)
  float windExp = 1.5f; // stiffer low down
  float windMul = 1;
  float wind(vec3 p) const { return std::clamp(std::pow(std::clamp(p.y / std::max(H, 0.05f), 0.0f, 1.0f), windExp) * windMul, 0.0f, 1.0f); }

  // a tube along a polyline (parallel-transported frames); ribs: radial ridges (cacti); ellip: the cross-section's
  // second axis scale (flat leaves); capTop: a rounded end
  void tube(const std::vector<vec3>& P, const std::vector<float>& R, int sides, vec4 col, u8 mat, float ribs = 0, int ribN = 0,
            bool capTop = false, float ellip = 1, vec4 tipCol = vec4(-1)) {
    size_t n = P.size();
    if (n < 2 || sides < 3) return;
    std::vector<vec3> T(n), N(n), B(n);
    for (size_t i = 0; i < n; i++) {
      vec3 d = P[std::min(i + 1, n - 1)] - P[i > 0 ? i - 1 : 0];
      T[i] = glm::length2(d) > 1e-12f ? glm::normalize(d) : vec3(0, 1, 0);
    }
    vec3 ref = std::abs(T[0].y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0);
    N[0] = glm::normalize(glm::cross(T[0], ref));
    for (size_t i = 0; i < n; i++) {
      if (i) {
        vec3 q = N[i - 1] - T[i] * glm::dot(N[i - 1], T[i]);
        N[i] = glm::length2(q) > 1e-10f ? glm::normalize(q) : N[i - 1];
      }
      B[i] = glm::cross(T[i], N[i]);
    }
    u32 i0 = m.base();
    for (size_t i = 0; i < n; i++) {
      float f = n > 1 ? float(i) / float(n - 1) : 0.0f;
      vec4 c = tipCol.x >= 0 ? glm::mix(col, tipCol, f) : col;
      for (int s = 0; s <= sides; s++) {
        float a = float(TAU) * float(s) / float(sides);
        float rr = R[i] * (1 + ribs * std::cos(ribN * a));
        vec3 d = N[i] * std::cos(a) + B[i] * std::sin(a) * ellip;
        vec3 nrm = N[i] * std::cos(a) * ellip + B[i] * std::sin(a);
        if (ribs > 0) nrm += (N[i] * -std::sin(a) + B[i] * std::cos(a)) * (-ribs * ribN * std::sin(ribN * a)) * 0.6f;
        vec3 p = P[i] + d * rr;
        m.add(p, nrm, vec2(float(s) / sides, f), c, mat, wind(p));
      }
    }
    for (size_t i = 0; i + 1 < n; i++)
      for (int s = 0; s < sides; s++) {
        u32 a = i0 + (u32)(i * (sides + 1) + s), b = a + (u32)(sides + 1);
        m.quad(a, b, b + 1, a + 1);
      }
    if (capTop) {
      vec3 tip = P[n - 1] + T[n - 1] * R[n - 1] * 0.6f;
      u32 c = m.base();
      vec4 cc = tipCol.x >= 0 ? tipCol : col;
      m.add(tip, T[n - 1], vec2(0.5f, 1), cc, mat, wind(tip));
      u32 ring = i0 + (u32)((n - 1) * (sides + 1));
      for (int s = 0; s < sides; s++) m.tri(c, ring + s, ring + s + 1);
    }
  }
  // a lumpy blob (leaf clusters, bushes): flat-shaded facets
  void blob(vec3 c, vec3 r, int subdiv, float lump, u64 seed, vec4 col, float jitter, u8 mat, float windOverride = -1) {
    const Ico& I = ico(subdiv);
    std::vector<vec3> p(I.v.size());
    for (size_t i = 0; i < I.v.size(); i++) p[i] = c + I.v[i] * r * (1.0f + lump * lumps(I.v[i], seed));
    Rng rr(seed ^ 0xB10Bull);
    for (auto& f : I.f) {
      vec3 a = p[f.x], b = p[f.y], d = p[f.z];
      vec3 nrm = glm::cross(b - a, d - a);
      float j = 1.0f + ((float)rr.uniform() - 0.5f) * 2.0f * jitter;
      vec4 cc(glm::clamp(vec3(col) * j, vec3(0), vec3(1)), col.a);
      u32 i0 = m.base();
      for (vec3 q : {a, b, d}) m.add(q, nrm, vec2(0), cc, mat, windOverride >= 0 ? windOverride : wind(q));
      m.tri(i0, i0 + 1, i0 + 2);
    }
  }
  // a smooth ellipsoid (caps, pods, berries): smooth normals
  void ellipsoid(vec3 c, vec3 r, int subdiv, vec4 col, u8 mat, const mat3& rot = mat3(1)) {
    const Ico& I = ico(subdiv);
    u32 i0 = m.base();
    for (vec3 d : I.v) {
      vec3 p = c + rot * (d * r);
      m.add(p, rot * (d / glm::max(r, vec3(1e-4f))), vec2(0), col, mat, wind(p));
    }
    for (auto& f : I.f) m.tri(i0 + f.x, i0 + f.y, i0 + f.z);
  }
  // a ribbon (blades, fronds, petals): points with half-widths and a side direction per point
  void strip(const std::vector<vec3>& P, const std::vector<float>& W, const std::vector<vec3>& S, vec4 c0, vec4 c1, u8 mat, bool pointed = true) {
    size_t n = P.size();
    if (n < 2) return;
    u32 i0 = m.base();
    for (size_t i = 0; i < n; i++) {
      float f = float(i) / float(n - 1);
      vec3 t = P[std::min(i + 1, n - 1)] - P[i > 0 ? i - 1 : 0];
      vec3 nrm = glm::cross(t, S[i]);
      if (nrm.y < 0) nrm = -nrm;
      vec4 c = glm::mix(c0, c1, f);
      if (pointed && i == n - 1) {
        m.add(P[i], nrm, vec2(0.5f, f), c, mat, wind(P[i]));
      } else {
        m.add(P[i] - S[i] * W[i], nrm, vec2(0, f), c, mat, wind(P[i]));
        m.add(P[i] + S[i] * W[i], nrm, vec2(1, f), c, mat, wind(P[i]));
      }
    }
    size_t full = pointed ? n - 1 : n;
    for (size_t i = 0; i + 1 < full; i++) {
      u32 a = i0 + (u32)(i * 2);
      m.quad(a, a + 1, a + 3, a + 2);
    }
    if (pointed) {
      u32 a = i0 + (u32)((n - 2) * 2);
      m.tri(a, a + 1, a + 2);
    }
  }
  // a pointed prism (crystals)
  void prism(vec3 base, vec3 dir, float r, float len, int sides, vec4 col, u8 mat) {
    dir = glm::normalize(dir);
    vec3 e1 = glm::normalize(glm::cross(dir, std::abs(dir.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0))), e2 = glm::cross(dir, e1);
    float body = len * 0.78f;
    vec3 tip = base + dir * len;
    for (int s = 0; s < sides; s++) {
      float a0 = float(TAU) * s / sides, a1 = float(TAU) * (s + 1) / sides;
      vec3 d0 = e1 * std::cos(a0) + e2 * std::sin(a0), d1 = e1 * std::cos(a1) + e2 * std::sin(a1);
      vec3 p0 = base + d0 * r, p1 = base + d1 * r, q0 = p0 + dir * body, q1 = p1 + dir * body;
      vec3 n = glm::normalize(d0 + d1);
      u32 i0 = m.base();
      vec4 lit = vec4(glm::min(vec3(col) * 1.25f, vec3(1)), 1);
      m.add(p0, n, vec2(0), col, mat, 0), m.add(p1, n, vec2(0), col, mat, 0), m.add(q1, n, vec2(0), lit, mat, 0), m.add(q0, n, vec2(0), lit, mat, 0);
      m.quad(i0, i0 + 1, i0 + 2, i0 + 3);
      vec3 tn = glm::normalize(glm::cross(q1 - q0, tip - q0));
      u32 k = m.base();
      m.add(q0, tn, vec2(0), lit, mat, 0), m.add(q1, tn, vec2(0), lit, mat, 0), m.add(tip, tn, vec2(0), vec4(1), mat, 0);
      m.tri(k, k + 1, k + 2);
    }
  }
};

vec4 c4(vec3 c, float a = 1) { return vec4(glm::clamp(c, vec3(0), vec3(1)), a); }

// ---- trees: DokuQuest's grower (gen/tree_grow.cpp) with polylines instead of cells ----------------------------------
struct Branch {
  std::vector<vec3> p;
  std::vector<float> r;
  int depth = 0;
};
struct LeafBall {
  vec3 c{0};
  float r = 1;
  vec3 squash{1};
};
struct Strand {
  vec3 a{0};
  float len = 1;
};
struct TreeShape {
  std::vector<Branch> branches;
  std::vector<LeafBall> leaves;
  std::vector<Strand> strands;
};
enum Crown { CROWN_ROUND, CROWN_SPREAD, CROWN_COLUMN, CROWN_UMBRELLA, CROWN_WEEP, CROWN_HELIX };

struct Grower {
  Rng r;
  float H = 7, R0 = 0.3f, taper = 0.45f, curve = 0.18f, crownStart = 0.5f, limbAngle = 48, limbLen = 0.42f, leafRadius = 2.3f;
  int limbMin = 3, limbMax = 5, depth = 2;
  Crown crown = CROWN_ROUND;
  TreeShape out;
  explicit Grower(u64 seed) : r(seed) {}
  float range(float a, float b) { return (float)r.range(a, b); }
  vec3 bend(vec3 dir, float amount) {
    dir += vec3(range(-1, 1), range(-0.4f, 0.4f), range(-1, 1)) * amount;
    return glm::normalize(dir);
  }
  void leafEnd(vec3 q) {
    float rr = leafRadius * range(0.85f, 1.15f);
    switch (crown) {
      case CROWN_SPREAD: out.leaves.push_back({q + vec3(0, 0.4f, 0), rr, vec3(1, 2.0f, 1)}); break;
      case CROWN_COLUMN: out.leaves.push_back({q, rr, vec3(1.3f, 0.6f, 1.3f)}); break;
      case CROWN_UMBRELLA: out.leaves.push_back({q + vec3(0, 0.3f, 0), rr, vec3(1, 3.0f, 1)}); break;
      case CROWN_WEEP:
        out.leaves.push_back({q, rr * 0.8f, vec3(1)});
        for (int s = 0; s < 4; s++) {
          float a = range(0, (float)TAU), d = range(0.3f, 1.0f) * rr * 0.8f;
          out.strands.push_back({q + vec3(std::cos(a) * d, -rr * 0.3f, std::sin(a) * d), range(1.0f, 2.8f)});
        }
        break;
      default: out.leaves.push_back({q, rr, vec3(1, 1.15f, 1)}); break;
    }
  }
  // a limb from p along dir: length len, radius from rad down; limbs out of it while depth lasts, leaves at its end
  void limb(vec3 p, vec3 dir, float len, float rad, int d, int level) {
    const float step = 0.5f;
    int n = std::max(1, (int)std::round(len / step));
    float endRad = std::max(0.03f, rad * 0.35f);
    Branch b;
    b.depth = level;
    b.p.push_back(p), b.r.push_back(rad);
    vec3 q = p;
    bool branched = false;
    for (int i = 0; i < n; i++) {
      vec3 d2 = bend(dir, curve * 0.6f);
      if (crown == CROWN_WEEP || crown == CROWN_SPREAD) d2.y -= 0.04f * i / n;
      dir = glm::normalize(d2);
      vec3 nq = q + dir * step;
      float rb = rad + (endRad - rad) * float(i + 1) / n;
      b.p.push_back(nq), b.r.push_back(rb);
      q = nq;
      if (d > 0 && !branched && i >= n * 0.55f) {
        branched = true;
        int k = 2 + (r.uniform() < 0.4 ? 1 : 0);
        for (int j = 0; j < k; j++) {
          float a = (j - (k - 1) * 0.5f) * 0.9f + range(-0.3f, 0.3f);
          vec3 side = glm::normalize(vec3(-dir.z, 0.0f, dir.x) + vec3(0, 1e-4f, 0));
          vec3 nd = glm::normalize(dir * std::cos(a) + side * std::sin(a) + vec3(0, 0.25f, 0));
          limb(q, nd, len * 0.45f, rb * 0.7f, d - 1, level + 1);
        }
      }
    }
    out.branches.push_back(std::move(b));
    leafEnd(q);
  }
  void grow() {
    vec3 p(0), dir(0, 1, 0);
    Branch trunk;
    const float step = 0.5f;
    int n = std::max(2, (int)std::round(H / step));
    float spin = range(0, (float)TAU);
    std::vector<std::pair<vec3, float>> path;
    for (int i = 0; i < n; i++) {
      float t = float(i) / n, rad = R0 * (1 - (1 - taper) * t);
      path.push_back({p, rad});
      trunk.p.push_back(p), trunk.r.push_back(rad * (i == 0 ? 1.35f : 1.0f));   // a flared foot
      if (crown == CROWN_HELIX) {
        spin += 0.6f;
        dir = glm::normalize(vec3(std::cos(spin) * 0.6f, 1.0f, std::sin(spin) * 0.6f));
      } else {
        dir = bend(dir, curve * 0.25f);
        if (dir.y < 0.78f) dir = glm::normalize(vec3(dir.x, 0.78f, dir.z));
      }
      p += dir * step;
    }
    trunk.p.push_back(p), trunk.r.push_back(R0 * taper);
    out.branches.push_back(trunk);
    vec3 top = p;
    int limbs = limbMin + (int)(r.uniform() * (limbMax - limbMin + 1));
    const float golden = 2.39996f;
    float az = range(0, (float)TAU);
    int startI = std::clamp((int)(path.size() * crownStart), 1, (int)path.size() - 1);
    for (int j = 0; j < limbs; j++) {
      az += golden;
      int at = startI + (int)((path.size() - 1 - startI) * (limbs > 1 ? (float)j / (limbs - 1) : 1.0f) * range(0.7f, 1.0f));
      const auto& base = path[std::clamp(at, 0, (int)path.size() - 1)];
      float el = glm::radians(limbAngle + range(-10, 10));
      vec3 d(std::cos(az) * std::sin(el), std::cos(el), std::sin(az) * std::sin(el));
      limb(base.first, d, limbLen * H * range(0.8f, 1.1f), std::max(0.05f, base.second * 0.6f), depth, 1);
    }
    limb(top, glm::normalize(dir + vec3(0, 0.5f, 0)), std::max(0.8f, H * 0.15f), R0 * taper, 0, 1);   // the top goes on into leaves
  }
};

void buildTree(Builder& b, const FloraSpecies& s, bool lo) {
  Grower g(hashCombine(s.seed, 0x7EEull));
  Rng r(hashCombine(s.seed, 0x7EE5ull));
  g.H = s.height * 0.72f;
  g.crown = (Crown)(r.next() % 6);
  g.R0 = (float)r.range(0.022, 0.034) * s.height;
  g.taper = (float)r.range(0.35, 0.55);
  g.curve = (float)r.range(0.06, 0.32);
  g.crownStart = (float)r.range(0.4, 0.65);
  g.limbAngle = (float)r.range(28, 65);
  g.limbLen = (float)r.range(0.25, 0.55);
  g.limbMin = r.irange(2, 4), g.limbMax = g.limbMin + r.irange(1, 3);
  g.depth = r.irange(1, 2);
  g.leafRadius = (float)r.range(1.4, 2.6) * std::sqrt(s.height / 8.0f);
  if (g.crown == CROWN_COLUMN) g.limbAngle = (float)r.range(18, 30), g.limbLen = (float)r.range(0.18, 0.26);
  if (g.crown == CROWN_UMBRELLA) g.crownStart = (float)r.range(0.75, 0.9), g.limbAngle = (float)r.range(40, 70);
  g.grow();
  b.H = s.height;
  vec4 bark = c4(s.bark), leaf = c4(s.leaf);
  for (auto& br : g.out.branches) {
    if (lo && br.depth >= 2) continue;
    int sides = lo ? (br.depth == 0 ? 5 : 3) : (br.depth == 0 ? 8 : br.depth == 1 ? 6 : 4);
    b.tube(br.p, br.r, sides, bark, WMAT_BARK, 0, 0, br.depth > 0);
  }
  Rng lr(hashCombine(s.seed, 0x1EAFull));
  int k = 0;
  for (auto& L : g.out.leaves) {
    vec3 rad = vec3(L.r) / L.squash;
    vec4 lc = c4(vec3(leaf) * (float)lr.range(0.85, 1.15));
    b.blob(L.c, rad, lo ? 0 : 1, 0.28f, hashCombine(s.seed, (u64)k++), lc, 0.12f, WMAT_FOLIAGE);
  }
  for (auto& st : g.out.strands) {
    if (lo) continue;
    std::vector<vec3> P;
    std::vector<float> W;
    std::vector<vec3> S;
    for (int i = 0; i <= 4; i++) {
      float f = i / 4.0f;
      P.push_back(st.a - vec3(0, st.len * f, 0));
      W.push_back(0.18f * (1 - f * 0.6f));
      S.push_back(glm::normalize(vec3(std::cos(st.a.x * 3.1f), 0, std::sin(st.a.z * 2.7f)) + vec3(1e-3f)));
    }
    b.strip(P, W, S, leaf, c4(vec3(leaf) * 1.15f), WMAT_FOLIAGE);
  }
}

void buildConifer(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xC0F1ull));
  float H = s.height;
  b.H = H;
  int style = r.irange(0, 2);   // 0 spire, 1 cypress column, 2 umbrella pine
  float R0 = H * (float)r.range(0.018, 0.028);
  std::vector<vec3> P;
  std::vector<float> R;
  float lean = (float)r.range(-0.04, 0.04);
  for (int i = 0; i <= 6; i++) {
    float f = i / 6.0f;
    P.push_back(vec3(lean * H * f * f, H * f * 0.97f, 0));
    R.push_back(R0 * (1 - f * 0.85f) * (i == 0 ? 1.3f : 1.0f));
  }
  b.tube(P, R, lo ? 4 : 7, c4(s.bark), WMAT_BARK);
  vec4 needle = c4(s.leaf);
  if (style == 1) {   // a tall column of foliage
    int n = lo ? 3 : 6;
    for (int i = 0; i < n; i++) {
      float f = (i + 0.5f) / n, y = H * (0.15f + f * 0.8f);
      float rad = H * 0.11f * std::sin(f * 3.0f + 0.25f) + 0.2f;
      b.blob(vec3(lean * H * f * f, y, 0), vec3(rad, H * 0.16f, rad), lo ? 0 : 1, 0.15f, hashCombine(s.seed, (u64)i), needle, 0.1f, WMAT_FOLIAGE);
    }
    return;
  }
  int tiers = style == 2 ? r.irange(2, 3) : r.irange(5, 9);
  if (lo) tiers = std::max(2, tiers / 2);
  float start = style == 2 ? 0.7f : (float)r.range(0.15, 0.35), droop = (float)r.range(0.1, 0.5), width = (float)r.range(0.2, 0.34);
  int sides = lo ? 6 : 9;
  for (int t = 0; t < tiers; t++) {
    float f = float(t) / tiers;
    float y0 = H * (start + (1 - start) * f * 0.92f);
    float h = H * (1 - start) / tiers * (style == 2 ? 1.2f : 1.9f);
    float rad = H * width * (style == 2 ? 1.1f : (1 - f * 0.82f));
    vec4 col = needle * vec4(vec3(0.85f + 0.2f * f), 1);
    u32 tip = b.m.base();
    vec3 cen(lean * H * sq((y0 + h) / H), y0 + h, 0);
    b.m.add(cen, vec3(0, 1, 0), vec2(0), c4(vec3(col) * 1.15f), WMAT_FOLIAGE, b.wind(cen));
    float slope = rad / h, twist = 0.4f * t;
    for (int k = 0; k <= sides; k++) {
      float a = float(TAU) * k / sides + twist;
      vec3 d(std::cos(a), 0, std::sin(a));
      float drop = (k % 2 ? droop : 0.0f) * h * 0.4f;
      vec3 p = vec3(lean * H * sq(y0 / H), y0 - drop, 0) + d * rad * (k % 2 ? 0.9f : 1.0f);
      b.m.add(p, glm::normalize(d + vec3(0, slope, 0)), vec2(0), c4(vec3(col) * 0.8f), WMAT_FOLIAGE, b.wind(p));
    }
    for (int k = 0; k < sides; k++) b.m.tri(tip, tip + 2 + k, tip + 1 + k);
    u32 c = b.m.base();
    vec3 under(lean * H * sq(y0 / H), y0 + h * 0.15f, 0);
    b.m.add(under, vec3(0, -1, 0), vec2(0), c4(vec3(col) * 0.45f), WMAT_FOLIAGE, b.wind(under));
    for (int k = 0; k < sides; k++) b.m.tri(c, tip + 1 + k, tip + 2 + k);
  }
}

void buildPalm(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xBA1Bull));
  float H = s.height;
  b.H = H;
  float la = (float)r.range(0, TAU), lean = (float)r.range(0.05, 0.4);
  vec3 ld(std::cos(la), 0, std::sin(la));
  std::vector<vec3> P;
  std::vector<float> R;
  float R0 = H * (float)r.range(0.025, 0.035);
  int n = lo ? 5 : 14;
  for (int i = 0; i <= n; i++) {
    float f = float(i) / n;
    P.push_back(ld * (lean * H * f * f) + vec3(0, H * f, 0));
    float ring = lo ? 1.0f : 1.0f + 0.07f * float(i % 2);
    R.push_back(R0 * (1.25f - 0.45f * f) * ring);
  }
  vec4 bark = c4(s.bark * 1.1f);
  b.tube(P, R, lo ? 4 : 7, bark, WMAT_BARK, 0, 0, true);
  vec3 top = P.back();
  int fronds = r.irange(7, 11);
  float L = H * (float)r.range(0.35, 0.5);
  vec4 leaf = c4(s.leaf), leaf2 = c4(s.leaf * 1.2f);
  for (int k = 0; k < fronds; k++) {
    float a = float(TAU) * k / fronds + (float)r.range(-0.2, 0.2);
    vec3 dir = glm::normalize(vec3(std::cos(a), (float)r.range(0.2, 0.7), std::sin(a)));
    vec3 side = glm::normalize(vec3(-std::sin(a), 0, std::cos(a)));
    std::vector<vec3> sp;
    vec3 q = top;
    int segs = 7;
    float droopK = (float)r.range(0.12, 0.22);
    for (int i = 0; i <= segs; i++) {
      sp.push_back(q);
      q += dir * (L / segs);
      dir = glm::normalize(dir - vec3(0, droopK, 0));
    }
    if (lo) {
      std::vector<float> W;
      std::vector<vec3> S;
      for (int i = 0; i <= segs; i++) W.push_back(L * 0.14f * std::sin(3.1416f * (i + 0.5f) / (segs + 1))), S.push_back(side);
      b.strip(sp, W, S, leaf, leaf2, WMAT_FOLIAGE);
      continue;
    }
    for (int i = 1; i < segs; i++) {   // leaflets both sides, drooping
      float w = L * 0.28f * std::sin(3.1416f * float(i) / segs);
      for (float sd : {-1.0f, 1.0f}) {
        vec3 o = sp[i] + side * sd * w + vec3(0, -w * 0.45f, 0);
        std::vector<vec3> lp = {sp[i], glm::mix(sp[i], o, 0.5f) + vec3(0, w * 0.05f, 0), o};
        vec3 along = glm::normalize(sp[i + 1] - sp[i]);
        std::vector<float> lw = {0.02f * L, 0.05f * L, 0.0f};
        std::vector<vec3> ls = {along, along, along};
        b.strip(lp, lw, ls, leaf, leaf2, WMAT_FOLIAGE);
      }
    }
  }
  if (r.chance(0.6))
    for (int k = 0; k < r.irange(3, 5); k++) {
      float a = float(TAU) * k / 4.0f;
      b.ellipsoid(top + vec3(std::cos(a) * R0 * 1.6f, -R0 * 1.5f, std::sin(a) * R0 * 1.6f), vec3(R0 * 1.1f), 0, c4(glm::mix(s.bark, s.leaf, 0.4f)), WMAT_COLOR);
    }
}

void buildBush(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xB054ull));
  float H = s.height;
  b.H = H * 1.6f;
  int n = lo ? 2 : r.irange(3, 7);
  vec4 leaf = c4(s.leaf);
  float spread = (float)r.range(0.3, 0.7);
  Rng pr(hashCombine(s.seed, 0xB055ull));   // positions: the same for both LODs
  std::vector<std::pair<vec3, float>> balls;
  int total = r.irange(3, 7);
  for (int i = 0; i < total; i++) {
    float a = (float)pr.range(0, TAU), d = (float)pr.range(0, spread) * H * 0.6f;
    float rad = H * (float)pr.range(0.32, 0.48);
    balls.push_back({vec3(std::cos(a) * d, H * 0.55f + (float)pr.range(-0.15, 0.25) * H, std::sin(a) * d), rad});
  }
  if (lo) {   // one blob round them all
    vec3 lo3(1e9f), hi3(-1e9f);
    for (auto& [c, rr] : balls) lo3 = glm::min(lo3, c - vec3(rr)), hi3 = glm::max(hi3, c + vec3(rr));
    b.blob((lo3 + hi3) * 0.5f, (hi3 - lo3) * 0.5f, 0, 0.2f, s.seed, leaf, 0.12f, WMAT_FOLIAGE);
    (void)n;
    return;
  }
  for (size_t i = 0; i < balls.size(); i++) {
    std::vector<vec3> P = {vec3(0), balls[i].first * vec3(0.6f, 0.7f, 0.6f)};
    std::vector<float> R = {H * 0.04f, H * 0.025f};
    b.tube(P, R, 4, c4(s.bark), WMAT_BARK);
    b.blob(balls[i].first, vec3(balls[i].second), 1, 0.25f, hashCombine(s.seed, i), c4(vec3(leaf) * (float)r.range(0.9, 1.1)), 0.15f, WMAT_FOLIAGE);
  }
  if (r.chance(0.45)) {   // berries or blossoms
    int k = r.irange(8, 20);
    for (int i = 0; i < k; i++) {
      auto& [c, rr] = balls[r.next() % balls.size()];
      vec3 d = glm::normalize(vec3((float)r.range(-1, 1), (float)r.range(-0.2, 1), (float)r.range(-1, 1)) + vec3(1e-3f));
      b.ellipsoid(c + d * rr * 0.98f, vec3(H * 0.035f), 0, c4(s.accent), WMAT_COLOR);
    }
  }
}

void buildCactus(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xCAC7ull));
  float H = s.height;
  b.H = H;
  b.windMul = 0;
  int style = r.irange(0, 3);
  vec4 green = c4(s.leaf);
  int ribN = r.irange(8, 14);
  float ribs = lo ? 0.0f : (float)r.range(0.06, 0.14);
  int sides = lo ? 6 : 20;
  auto column = [&](vec3 base, vec3 up, float h, float rad, bool flower) {
    std::vector<vec3> P;
    std::vector<float> R;
    int n = lo ? 3 : 7;
    for (int i = 0; i <= n; i++) {
      float f = float(i) / n;
      P.push_back(base + up * h * f);
      R.push_back(rad * (f > 0.85f ? std::sqrt(std::max(0.05f, (1 - f) / 0.15f)) * 0.7f + 0.3f : 1.0f));
    }
    b.tube(P, R, sides, green, WMAT_COLOR, ribs, ribN, true);
    if (flower && !lo) b.ellipsoid(P.back() + up * rad * 0.5f, vec3(rad * 0.45f, rad * 0.25f, rad * 0.45f), 1, c4(s.accent), WMAT_COLOR);
  };
  bool flowers = r.chance(0.5);
  if (style == 0) {   // a saguaro: a column with arms that turn up
    float rad = H * (float)r.range(0.07, 0.1);
    column(vec3(0), vec3(0, 1, 0), H, rad, flowers);
    int arms = r.irange(0, 4);
    for (int k = 0; k < arms; k++) {
      float a = (float)r.range(0, TAU), y = H * (float)r.range(0.3, 0.6), out = (float)r.range(0.25, 0.45) * H * 0.5f;
      vec3 d(std::cos(a), 0, std::sin(a));
      std::vector<vec3> P = {vec3(0, y, 0), d * out * 0.6f + vec3(0, y + out * 0.1f, 0), d * out + vec3(0, y + out * 0.5f, 0)};
      std::vector<float> R = {rad * 0.6f, rad * 0.65f, rad * 0.65f};
      b.tube(P, R, sides, green, WMAT_COLOR, ribs, ribN);
      column(P.back(), vec3(0, 1, 0), H * (float)r.range(0.2, 0.4), rad * 0.65f, flowers);
    }
  } else if (style == 1) {   // a barrel
    float rad = H * 0.45f;
    std::vector<vec3> P;
    std::vector<float> R;
    int n = lo ? 4 : 9;
    for (int i = 0; i <= n; i++) {
      float f = float(i) / n;
      P.push_back(vec3(0, H * f, 0));
      R.push_back(rad * std::max(0.08f, std::sin(0.25f + f * 2.75f)));
    }
    b.tube(P, R, sides, green, WMAT_COLOR, ribs * 1.3f, ribN, true);
    if (flowers && !lo)
      for (int k = 0; k < 6; k++) {
        float a = float(TAU) * k / 6;
        b.ellipsoid(vec3(std::cos(a) * rad * 0.25f, H * 0.98f, std::sin(a) * rad * 0.25f), vec3(rad * 0.12f), 0, c4(s.accent), WMAT_COLOR);
      }
  } else if (style == 2) {   // pads
    Rng pr(hashCombine(s.seed, 0xBADull));
    struct Pad {
      vec3 c;
      float yaw, tilt, r;
    };
    std::vector<Pad> pads;
    pads.push_back({vec3(0, H * 0.22f, 0), (float)pr.range(0, TAU), 0, H * 0.24f});
    for (int i = 1; i < 9; i++) {
      const Pad& p = pads[pr.next() % pads.size()];
      float yaw = p.yaw + (float)pr.range(-0.8, 0.8), tilt = (float)pr.range(-0.6, 0.6);
      vec3 up(std::sin(tilt) * std::cos(yaw + 1.57f), std::cos(tilt), std::sin(tilt) * std::sin(yaw + 1.57f));
      Pad q{p.c + up * p.r * 1.6f, yaw, tilt, p.r * (float)pr.range(0.7, 0.95)};
      if (q.c.y + q.r > H * 1.1f) continue;
      pads.push_back(q);
    }
    for (auto& p : pads) {
      mat3 rot = mat3(glm::rotate(mat4(1), p.yaw, vec3(0, 1, 0)) * glm::rotate(mat4(1), p.tilt, vec3(0, 0, 1)));
      b.ellipsoid(p.c, vec3(p.r * 0.75f, p.r, p.r * 0.18f), lo ? 0 : 1, green, WMAT_COLOR, rot);
    }
  } else {   // organ pipes
    int k = r.irange(4, 9);
    for (int i = 0; i < k; i++) {
      float a = (float)r.range(0, TAU), d = (float)r.range(0, 0.25) * H * 0.5f;
      vec3 up = glm::normalize(vec3(std::cos(a) * d * 0.25f, 1, std::sin(a) * d * 0.25f));
      column(vec3(std::cos(a) * d, 0, std::sin(a) * d), up, H * (float)r.range(0.55, 1.0), H * (float)r.range(0.045, 0.06), flowers && r.chance(0.5));
    }
  }
}

void buildSucculent(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0x5CC1ull));
  float H = s.height;
  b.H = H;
  b.windMul = 0.3f;
  int leaves = lo ? 6 : r.irange(10, 22);
  float flat = (float)r.range(0.35, 0.6), spread = (float)r.range(0.6, 1.2);
  vec4 c0 = c4(s.leaf), c1 = r.chance(0.4) ? c4(glm::mix(s.leaf, s.accent, 0.6f)) : c4(s.leaf * 1.2f);
  for (int i = 0; i < leaves; i++) {
    float a = 2.39996f * i, f = float(i) / leaves;
    float len = H * (0.6f + 0.6f * (1 - f)) * 0.9f;
    float el = glm::radians(15.0f + 65.0f * (1 - f) * spread);
    vec3 d(std::cos(a) * std::sin(el), std::cos(el), std::sin(a) * std::sin(el));
    std::vector<vec3> P;
    std::vector<float> R;
    for (int k = 0; k <= 3; k++) {
      float t = k / 3.0f;
      P.push_back(d * len * t - vec3(0, len * 0.12f * t * t, 0));
      R.push_back(H * 0.09f * (1 - t * 0.92f));
    }
    b.tube(P, R, lo ? 3 : 5, c0, WMAT_FOLIAGE, 0, 0, false, flat, c1);
  }
  if (!lo && r.chance(0.3)) {   // a flower stalk
    std::vector<vec3> P = {vec3(0), vec3(0, H * 1.2f, 0), vec3(0.05f * H, H * 2.2f, 0)};
    std::vector<float> R = {H * 0.03f, H * 0.02f, H * 0.012f};
    b.tube(P, R, 4, c4(s.bark), WMAT_COLOR);
    for (int k = 0; k < 8; k++) b.ellipsoid(vec3(0.05f * H, H * (1.6f + 0.08f * k), 0) + vec3(std::cos(k * 2.4f), 0, std::sin(k * 2.4f)) * H * 0.07f, vec3(H * 0.05f), 0, c4(s.accent), WMAT_COLOR);
  }
}

void buildAlien(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xA11Eull));
  float H = s.height;
  b.H = H;
  int style = r.irange(0, 5);
  vec4 stem = c4(glm::mix(s.leaf, s.bark, 0.35f)), body = c4(s.leaf), glow = c4(s.accent);
  int sides = lo ? 4 : 7;
  if (style == 0) {   // lanterns: curving stalks with glowing bulbs
    int k = r.irange(3, 7);
    for (int i = 0; i < k; i++) {
      float a = (float)r.range(0, TAU), h = H * (float)r.range(0.5, 1.0), bendA = (float)r.range(0.1, 0.5);
      std::vector<vec3> P;
      std::vector<float> R;
      for (int j = 0; j <= 5; j++) {
        float f = j / 5.0f;
        P.push_back(vec3(std::cos(a), 0, std::sin(a)) * (bendA * h * f * f) + vec3(0, h * f, 0));
        R.push_back(H * 0.025f * (1 - f * 0.6f));
      }
      b.tube(P, R, sides, stem, WMAT_COLOR);
      b.ellipsoid(P.back(), vec3(H * (float)r.range(0.06, 0.11)), lo ? 0 : 1, glow, WMAT_GLOW);
    }
  } else if (style == 1) {   // spirals
    int k = r.irange(1, 3);
    for (int i = 0; i < k; i++) {
      float a0 = (float)r.range(0, TAU), rad = H * (float)r.range(0.08, 0.18), turns = (float)r.range(1.5, 3.5);
      std::vector<vec3> P;
      std::vector<float> R;
      int n = lo ? 10 : 30;
      for (int j = 0; j <= n; j++) {
        float f = float(j) / n, a = a0 + f * turns * float(TAU);
        P.push_back(vec3(std::cos(a) * rad * (1 - f * 0.5f), H * f, std::sin(a) * rad * (1 - f * 0.5f)));
        R.push_back(H * 0.04f * (1 - f * 0.85f));
      }
      b.tube(P, R, sides, body, WMAT_COLOR, 0, 0, true, 1, glow);
      if (!lo)
        for (int j = 3; j < n; j += 5) b.ellipsoid(P[j] + vec3(0, R[j] * 1.5f, 0), vec3(R[j] * 1.2f), 0, glow, WMAT_GLOW);
    }
  } else if (style == 2) {   // an umbrella cap with strands under it
    std::vector<vec3> P;
    std::vector<float> R;
    float tilt = (float)r.range(-0.15, 0.15);
    for (int j = 0; j <= 5; j++) {
      float f = j / 5.0f;
      P.push_back(vec3(tilt * H * f * f, H * 0.85f * f, 0));
      R.push_back(H * 0.05f * (1.3f - f * 0.5f));
    }
    b.tube(P, R, sides, stem, WMAT_COLOR);
    float capR = H * (float)r.range(0.3, 0.55);
    b.ellipsoid(P.back() + vec3(0, H * 0.06f, 0), vec3(capR, H * 0.12f, capR), lo ? 1 : 2, body, WMAT_COLOR);
    if (!lo) {
      int k = r.irange(8, 16);
      for (int i = 0; i < k; i++) {
        float a = float(TAU) * i / k, d = capR * (float)r.range(0.5, 0.9), len = H * (float)r.range(0.15, 0.45);
        vec3 a0 = P.back() + vec3(std::cos(a) * d, 0, std::sin(a) * d);
        std::vector<vec3> SP = {a0, a0 - vec3(0, len * 0.5f, 0), a0 - vec3(0, len, 0)};
        std::vector<float> SR = {H * 0.012f, H * 0.01f, H * 0.006f};
        b.tube(SP, SR, 3, glow, WMAT_GLOW);
      }
    }
  } else if (style == 3) {   // a coral fan: branching in a plane
    Rng cr(hashCombine(s.seed, 0xC0Aull));
    float yaw = (float)cr.range(0, TAU);
    vec3 side(std::cos(yaw), 0, std::sin(yaw));
    std::function<void(vec3, vec3, float, float, int)> grow = [&](vec3 p, vec3 d, float len, float rad, int depth) {
      std::vector<vec3> P = {p, p + d * len * 0.5f, p + d * len};
      std::vector<float> R = {rad, rad * 0.85f, rad * 0.7f};
      if (!lo || depth <= 1) b.tube(P, R, sides, depth > 2 ? glow : body, WMAT_COLOR, 0, 0, depth >= 3);
      if (depth >= 3) return;
      for (float sgn : {-1.0f, 1.0f}) {
        float a = sgn * (float)cr.range(0.3, 0.7);
        vec3 nd = glm::normalize(d * std::cos(a) + side * std::sin(a));
        grow(P.back(), nd, len * 0.72f, rad * 0.7f, depth + 1);
      }
    };
    grow(vec3(0), vec3(0, 1, 0), H * 0.38f, H * 0.05f, 0);
  } else if (style == 4) {   // balloon pods on necks
    int k = r.irange(3, 6);
    for (int i = 0; i < k; i++) {
      float a = (float)r.range(0, TAU), d = H * (float)r.range(0.1, 0.3), h = H * (float)r.range(0.35, 0.8);
      vec3 top(std::cos(a) * d, h, std::sin(a) * d);
      std::vector<vec3> P = {vec3(0), top * 0.5f + vec3(0, h * 0.1f, 0), top};
      std::vector<float> R = {H * 0.04f, H * 0.03f, H * 0.025f};
      b.tube(P, R, sides, stem, WMAT_COLOR);
      float pr = H * (float)r.range(0.12, 0.22);
      b.ellipsoid(top + vec3(0, pr * 0.8f, 0), vec3(pr, pr * 1.2f, pr), lo ? 1 : 2, i % 2 ? body : glow, i % 2 ? WMAT_COLOR : WMAT_GLOW);
    }
  } else {   // tube clusters with glowing rims
    int k = r.irange(4, 10);
    for (int i = 0; i < k; i++) {
      float a = (float)r.range(0, TAU), d = H * (float)r.range(0, 0.2), h = H * (float)r.range(0.4, 1.0), rad = H * (float)r.range(0.04, 0.08);
      vec3 base(std::cos(a) * d, 0, std::sin(a) * d), up = glm::normalize(vec3(std::cos(a) * 0.15f, 1, std::sin(a) * 0.15f));
      std::vector<vec3> P = {base, base + up * h * 0.5f, base + up * h};
      std::vector<float> R = {rad * 0.8f, rad, rad * 1.15f};
      b.tube(P, R, sides, body, WMAT_COLOR);
      std::vector<vec3> RP = {base + up * h * 0.97f, base + up * h * 1.01f};
      std::vector<float> RR = {rad * 1.2f, rad * 1.25f};
      b.tube(RP, RR, sides, glow, WMAT_GLOW);
    }
  }
}

void buildGrass(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0x6A55ull));
  float H = s.height;
  b.H = H;
  int blades = lo ? r.irange(4, 6) : r.irange(7, 15);
  float width = (float)r.range(0.02, 0.05), lean = (float)r.range(0.1, 0.45), spread = (float)r.range(0.08, 0.2);
  bool heads = r.chance(0.3);
  vec3 leaf = s.leaf;
  Rng br(hashCombine(s.seed, 0x6A56ull));
  for (int k = 0; k < blades; k++) {
    float a = (float)br.range(0, TAU), dist = (float)std::sqrt(br.uniform()) * spread;
    vec3 base(std::cos(a) * dist, 0, std::sin(a) * dist);
    float h = H * (float)br.range(0.55, 1.0), face = (float)br.range(0, TAU), la = (float)br.range(0, TAU), ln = lean * (float)br.range(0.5, 1.2);
    vec3 side(-std::sin(face), 0, std::cos(face)), leanDir(std::cos(la), 0, std::sin(la));
    std::vector<vec3> P;
    std::vector<float> W;
    std::vector<vec3> S;
    int L = lo ? 2 : 4;
    for (int i = 0; i <= L; i++) {
      float f = float(i) / L;
      P.push_back(base + leanDir * (ln * h * f * f) + vec3(0, h * f, 0));
      W.push_back(width * (1 - f * f) * (float)br.range(0.8, 1.2));
      S.push_back(side);
    }
    b.strip(P, W, S, c4(leaf * 0.45f, 0.0f), c4(leaf * 1.05f, 1.0f), WMAT_FOLIAGE);
    if (heads && !lo && k % 3 == 0) b.ellipsoid(P.back() + vec3(0, h * 0.06f, 0), vec3(width * 0.7f, h * 0.09f, width * 0.7f), 0, c4(glm::mix(leaf, vec3(0.85f, 0.75f, 0.45f), 0.7f)), WMAT_FOLIAGE);
  }
}

void buildFlower(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xF10Eull));
  float H = s.height;
  b.H = H;
  int stems = r.irange(1, 5), petals = r.irange(4, 9);
  float headR = H * (float)r.range(0.07, 0.14), cup = (float)r.range(0.0, 0.7);
  vec4 stemC = c4(s.leaf * 0.9f), petal = c4(s.accent), petal2 = c4(glm::mix(s.accent, vec3(1), (float)r.range(0.0, 0.5)));
  vec4 centre = r.chance(0.5) ? c4(vec3(0.95f, 0.8f, 0.2f)) : c4(vec3(0.15f, 0.1f, 0.05f));
  Rng sr(hashCombine(s.seed, 0xF10Full));
  for (int k = 0; k < stems; k++) {
    float a = (float)sr.range(0, TAU), d = (float)sr.range(0, 0.12) * (stems > 1 ? 1.0f : 0.0f), h = H * (float)sr.range(0.7, 1.0);
    vec3 base(std::cos(a) * d, 0, std::sin(a) * d), tip = base + vec3(std::cos(a) * h * 0.1f, h, std::sin(a) * h * 0.1f);
    if (!lo) {
      std::vector<vec3> P = {base, glm::mix(base, tip, 0.5f) + vec3(0.02f, 0, 0), tip};
      std::vector<float> R = {H * 0.012f, H * 0.01f, H * 0.008f};
      b.tube(P, R, 3, stemC, WMAT_FOLIAGE);
    } else {
      std::vector<vec3> P = {base, tip}, S = {vec3(1, 0, 0), vec3(1, 0, 0)};
      std::vector<float> W = {H * 0.012f, H * 0.008f};
      b.strip(P, W, S, stemC, stemC, WMAT_FOLIAGE, false);
    }
    float face = (float)sr.range(0, TAU);
    for (int p = 0; p < (lo ? std::min(petals, 4) : petals); p++) {
      float pa = face + float(TAU) * p / petals;
      vec3 out(std::cos(pa), cup, std::sin(pa));
      vec3 side(-std::sin(pa), 0, std::cos(pa));
      std::vector<vec3> P = {tip, tip + out * headR * 0.55f, tip + out * headR};
      std::vector<float> W = {headR * 0.1f, headR * 0.35f, 0};
      std::vector<vec3> S = {side, side, side};
      b.strip(P, W, S, petal, petal2, WMAT_COLOR);
    }
    if (!lo) b.ellipsoid(tip + vec3(0, headR * 0.12f, 0), vec3(headR * 0.28f, headR * 0.18f, headR * 0.28f), 0, centre, WMAT_COLOR);
  }
  if (!lo)
    for (int k = 0; k < 3; k++) {   // leaves at the foot
      float a = (float)r.range(0, TAU);
      vec3 d(std::cos(a), 0.6f, std::sin(a)), side(-std::sin(a), 0, std::cos(a));
      std::vector<vec3> P = {vec3(0), d * H * 0.15f, d * H * 0.3f + vec3(0, -H * 0.05f, 0)};
      std::vector<float> W = {H * 0.02f, H * 0.05f, 0};
      std::vector<vec3> S = {side, side, side};
      b.strip(P, W, S, stemC, stemC, WMAT_FOLIAGE);
    }
}

void buildFern(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xFE7Bull));
  float H = s.height;
  b.H = H;
  int fronds = lo ? 4 : r.irange(5, 10);
  vec4 c0 = c4(s.leaf * 0.7f), c1 = c4(s.leaf * 1.15f);
  for (int k = 0; k < fronds; k++) {
    float a = float(TAU) * k / fronds + (float)r.range(-0.25, 0.25), len = H * (float)r.range(0.8, 1.2);
    vec3 dir = glm::normalize(vec3(std::cos(a) * 0.45f, 1, std::sin(a) * 0.45f)), side(-std::sin(a), 0, std::cos(a));
    std::vector<vec3> sp;
    vec3 q(0);
    int segs = 8;
    for (int i = 0; i <= segs; i++) {
      sp.push_back(q);
      q += dir * (len / segs);
      dir = glm::normalize(dir + vec3(std::cos(a), -0.55f, std::sin(a)) * 0.22f);
    }
    if (lo) {
      std::vector<float> W;
      std::vector<vec3> S;
      for (int i = 0; i <= segs; i++) W.push_back(len * 0.12f * std::sin(3.1416f * (i + 0.5f) / (segs + 1))), S.push_back(side);
      b.strip(sp, W, S, c0, c1, WMAT_FOLIAGE);
      continue;
    }
    for (int i = 1; i < segs; i++) {
      float w = len * 0.16f * std::sin(3.1416f * float(i) / segs);
      vec3 along = glm::normalize(sp[i + 1] - sp[i]);
      for (float sd : {-1.0f, 1.0f}) {
        vec3 o = sp[i] + side * sd * w + along * w * 0.4f;
        std::vector<vec3> P = {sp[i], glm::mix(sp[i], o, 0.5f) + vec3(0, w * 0.08f, 0), o};
        std::vector<float> W = {w * 0.12f, w * 0.22f, 0};
        std::vector<vec3> S = {along, along, along};
        b.strip(P, W, S, c0, c1, WMAT_FOLIAGE);
      }
    }
  }
}

void buildMushroom(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0x3005ull));
  float H = s.height;
  b.H = H;
  b.windMul = 0;
  int n = H > 1.5f ? r.irange(1, 3) : r.irange(1, 6);
  float capShape = (float)r.range(0.25, 0.9);   // flat .. tall dome
  vec4 stem = c4(glm::mix(vec3(0.85f, 0.82f, 0.75f), s.bark, 0.3f)), cap = c4(s.accent * 0.85f), gills = c4(s.accent * 0.4f);
  bool spots = r.chance(0.45);
  Rng pr(hashCombine(s.seed, 0x3006ull));
  for (int k = 0; k < n; k++) {
    float a = (float)pr.range(0, TAU), d = k ? (float)pr.range(0.1, 0.45) * H : 0.0f, h = H * (float)pr.range(0.55, 1.0);
    vec3 base(std::cos(a) * d, 0, std::sin(a) * d), top = base + vec3(std::cos(a) * h * 0.12f, h, std::sin(a) * h * 0.12f);
    float rs = h * (float)pr.range(0.07, 0.12), cr = h * (float)pr.range(0.35, 0.6);
    std::vector<vec3> P = {base, glm::mix(base, top, 0.5f), top};
    std::vector<float> R = {rs * 1.3f, rs, rs * 0.9f};
    b.tube(P, R, lo ? 4 : 7, stem, WMAT_COLOR);
    // the cap: rings from the rim up to the crown, and the gills under it
    int ring = lo ? 6 : H < 1 ? 8 : 12, rows = lo ? 2 : H < 1 ? 3 : 5;   // small ones: fewer facets
    u32 i0 = b.m.base();
    for (int j = 0; j <= rows; j++) {
      float f = float(j) / rows, ang = f * 1.5708f;
      float rr = cr * std::cos(ang), yy = cr * capShape * std::sin(ang);
      for (int q = 0; q <= ring; q++) {
        float t = float(TAU) * q / ring;
        vec3 dd(std::cos(t), 0, std::sin(t));
        vec3 p = top + dd * rr + vec3(0, yy - cr * 0.08f, 0);
        b.m.add(p, glm::normalize(dd * std::cos(ang) * capShape + vec3(0, std::sin(ang), 0)), vec2(0), cap, WMAT_COLOR, 0);
      }
    }
    for (int j = 0; j < rows; j++)
      for (int q = 0; q < ring; q++) {
        u32 a0 = i0 + (u32)(j * (ring + 1) + q), b0 = a0 + (u32)(ring + 1);
        b.m.quad(a0, a0 + 1, b0 + 1, b0);
      }
    u32 c = b.m.base();
    b.m.add(top - vec3(0, cr * 0.02f, 0), vec3(0, -1, 0), vec2(0), gills, WMAT_COLOR, 0);
    for (int q = 0; q <= ring; q++) {
      float t = float(TAU) * q / ring;
      b.m.add(top + vec3(std::cos(t) * cr, -cr * 0.08f, std::sin(t) * cr), vec3(0, -1, 0), vec2(0), gills, WMAT_COLOR, 0);
    }
    for (int q = 0; q < ring; q++) b.m.tri(c, c + 2 + q, c + 1 + q);
    if (spots && !lo)
      for (int q = 0; q < (H < 1 ? 3 : 7); q++) {
        float t = (float)pr.range(0, TAU), f = (float)pr.range(0.2, 0.8), ang = f * 1.5708f;
        vec3 p = top + vec3(std::cos(t) * cr * std::cos(ang), cr * capShape * std::sin(ang) - cr * 0.06f, std::sin(t) * cr * std::cos(ang));
        b.ellipsoid(p, vec3(cr * 0.09f, cr * 0.04f, cr * 0.09f), 0, c4(vec3(0.95f, 0.93f, 0.88f)), WMAT_COLOR);
      }
  }
}

void buildCrystal(Builder& b, const FloraSpecies& s, bool lo) {
  Rng r(hashCombine(s.seed, 0xC575ull));
  float H = s.height;
  b.H = H;
  b.windMul = 0;
  int n = lo ? 3 : r.irange(3, 9);
  bool glows = r.chance(0.5);
  for (int k = 0; k < n; k++) {
    float a = (float)r.range(0, TAU), tilt = k ? (float)r.range(0.15, 0.65) : (float)r.range(0, 0.15);
    vec3 dir(std::cos(a) * std::sin(tilt), std::cos(tilt), std::sin(a) * std::sin(tilt));
    float len = H * (k ? (float)r.range(0.35, 0.8) : 1.0f), rad = len * (float)r.range(0.1, 0.18);
    vec4 col = c4(s.accent * (float)r.range(0.75, 1.0));
    b.prism(dir * rad * 0.5f - vec3(0, rad * 0.4f, 0), dir, rad, len, 6, col, glows && k % 2 == 0 ? WMAT_GLOW : WMAT_COLOR);
  }
}

}  // namespace

void lifeFloraMesh(const FloraSpecies& s, bool lo, WMesh& out) {
  Builder b{out};
  switch (s.form) {
    case FloraForm::Tree: buildTree(b, s, lo); break;
    case FloraForm::Conifer: buildConifer(b, s, lo); break;
    case FloraForm::Palm: buildPalm(b, s, lo); break;
    case FloraForm::Bush: buildBush(b, s, lo); break;
    case FloraForm::Cactus: buildCactus(b, s, lo); break;
    case FloraForm::Succulent: buildSucculent(b, s, lo); break;
    case FloraForm::Alien: buildAlien(b, s, lo); break;
    case FloraForm::Grass: buildGrass(b, s, lo); break;
    case FloraForm::Flower: buildFlower(b, s, lo); break;
    case FloraForm::Fern: buildFern(b, s, lo); break;
    case FloraForm::Mushroom: buildMushroom(b, s, lo); break;
    case FloraForm::Crystal: buildCrystal(b, s, lo); break;
    default: buildBush(b, s, lo); break;
  }
}

void lifeFloraLayer(Scatter& L, const FloraSpecies& s) {
  scatterPreset(L, ScatterKind::Flora);
  L.species = s.id;
  L.seed = hashString(s.id) % 100000;
  L.density = s.density, L.maxDistance = s.maxDistance, L.lodDistance = s.lodDistance, L.fadeStart = s.fadeStart;
  L.noiseScale = s.clump, L.noiseThreshold = s.clumpThreshold, L.noiseFalloff = 0.35f;
  L.scaleMin = s.scaleMin, L.scaleMax = s.scaleMax, L.alignToNormal = s.alignToNormal, L.sink = s.sink * s.height * 0.1f + 0.02f;
  L.maxSlope = s.maxSlope, L.wind = s.wind, L.castShadows = s.shadows;
  L.collider = s.collider, L.colliderRadius = s.colliderRadius, L.colliderHeight = s.colliderHeight;
  L.colorVariation = s.form == FloraForm::Grass ? 0.18f : 0.1f;
  L.materials = s.form == FloraForm::Conifer ? "soil,snow"
                : s.form == FloraForm::Cactus || s.form == FloraForm::Succulent || s.form == FloraForm::Palm ? "soil,sand"
                : s.form == FloraForm::Crystal || s.form == FloraForm::Alien || s.form == FloraForm::Mushroom ? ""
                : "soil";
}

std::vector<std::string> lifeFloraPalette(const Climate& c, int richness) {
  // every form's fit to the world: its niche against the world's middle climate, widened (worlds have many biomes)
  struct W {
    FloraForm f;
    float w;
  };
  std::vector<W> ws;
  BiomeSample mid;
  mid.temperature = c.temperature, mid.moisture = c.moisture;
  for (int i = 0; i < (int)FloraForm::Count; i++) {
    FloraForm f = (FloraForm)i;
    vec4 n = kFormNiche[i];
    float fit = lifeNicheFit(mid, vec2(n.x, n.y * 1.6f), vec2(n.z, n.w * 1.6f));
    if (f == FloraForm::Alien) fit = 0.15f + c.alien * 1.2f;
    if (f == FloraForm::Crystal) fit = 0.08f + (1 - c.life) * 1.5f;
    if (f == FloraForm::Mushroom) fit *= 0.6f + c.alien;
    if (c.life < 0.5f && f != FloraForm::Crystal && f != FloraForm::Alien && f != FloraForm::Succulent && f != FloraForm::Mushroom) fit *= c.life * c.life;   // airless: hardy forms
    ws.push_back({f, fit});
  }
  Rng r(hashCombine(c.seed, 0xF10Aull));
  std::vector<std::string> out;
  std::vector<int> count((int)FloraForm::Count, 0);
  auto pick = [&](std::initializer_list<FloraForm> among, bool firstOfGroup) -> FloraForm {
    if (firstOfGroup) {   // the best-fitting form of a size class comes first, then weighted draws
      FloraForm best = *among.begin();
      float bw = -1;
      for (auto& w : ws)
        for (FloraForm f : among)
          if (w.f == f && w.w > bw) bw = w.w, best = f;
      return best;
    }
    float tot = 0;
    for (auto& w : ws)
      for (FloraForm f : among)
        if (w.f == f) tot += w.w / (1 + count[(int)f] * 1.5f);
    float x = (float)r.uniform() * tot;
    for (auto& w : ws)
      for (FloraForm f : among)
        if (w.f == f) {
          x -= w.w / (1 + count[(int)f] * 1.5f);
          if (x <= 0) return f;
        }
    return *among.begin();
  };
  auto add = [&](FloraForm f) {
    count[(int)f]++;
    out.push_back(lifeFloraId(f, hashCombine(c.seed, out.size() * 131 + (u64)f) % 1000000));
  };
  int n = std::max(3, richness);
  using F = FloraForm;
  // big plants, mid plants, small plants (the NMS recursion: trees, then bushes, then grass and flowers)
  int big = std::max(1, n * 3 / 10), midN = std::max(1, n * 3 / 10), small = n - big - midN;
  for (int i = 0; i < big; i++) add(pick({F::Tree, F::Conifer, F::Palm, F::Alien, F::Cactus, F::Mushroom, F::Crystal}, i == 0));
  for (int i = 0; i < midN; i++) add(pick({F::Bush, F::Succulent, F::Fern, F::Alien, F::Crystal, F::Cactus}, i == 0));
  if (c.life > 0.5f) add(F::Grass), small--;
  for (int i = 0; i < small; i++) add(pick({F::Grass, F::Flower, F::Fern, F::Mushroom, F::Succulent, F::Crystal}, false));
  return out;
}

// ---- Plant (one on its own) and the meshes shared by Plants and the panel ----------------------------------------------
struct PlantMeshes {
  u32 hi = 0, lo = 0;
  float radius = 1;
  int trisHi = 0, trisLo = 0;
  double ms = 0;
};
static std::unordered_map<std::string, PlantMeshes>& plantMeshCache() {
  static std::unordered_map<std::string, PlantMeshes> c;
  return c;
}
static const PlantMeshes& plantMeshes(const std::string& species, const Climate& c) {
  std::string key = species + "|" + std::to_string(c.seed) + "|" + std::to_string((int)(c.temperature * 100)) + std::to_string((int)(c.leaf.g * 100));
  auto& cache = plantMeshCache();
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  PlantMeshes pm;
  double t0 = nowSeconds();
  FloraSpecies s = lifeFloraSpecies(species, c);
  WMesh hi, lo;
  lifeFloraMesh(s, false, hi);
  lifeFloraMesh(s, true, lo);
  pm.ms = (nowSeconds() - t0) * 1000;
  lifeNoteGenerated(false, pm.ms);
  if (!engine().server) {
    pm.hi = wrCreateMesh(hi);
    pm.lo = lo.empty() ? pm.hi : wrCreateMesh(lo);
  }
  pm.radius = hi.empty() ? 1.0f : std::max(glm::length(hi.bmin), glm::length(hi.bmax));
  pm.trisHi = (int)hi.i.size() / 3, pm.trisLo = (int)lo.i.size() / 3;
  return cache[key] = pm;
}

struct PlantRt {
  std::string key;
  Climate climate;
  FloraSpecies sp;
  const PlantMeshes* meshes = nullptr;
  u32 inst = 0;
  float instScale = -1;
  u32 frame = 0;
  BodyId body = NO_BODY;
  u32 physGen = 0;
  ~PlantRt() {
    if (inst && !engine().server) wrDestroyInstances(inst);
    if (body != NO_BODY && physics().ready() && physics().generation() == physGen) physics().remove(body);
  }
};
static std::unordered_set<Plant*>& plants() {
  static std::unordered_set<Plant*> s;
  return s;
}
static u32 terrainAbove(const Scene& sc, const Entity* e) {
  for (const Entity* p = e ? sc.get(e->parent) : nullptr; p; p = sc.get(p->parent))
    if (p->get<Terrain>()) return p->id;
  return 0;
}
Plant::~Plant() { plants().erase(this); }
void Plant::onRemove(Scene&) {
  plants().erase(this);
  rt.reset();
}
void Plant::update(Scene& sc, double) {
  plants().insert(this);
  if (!entity) return;
  u32 te = terrainAbove(sc, entity);
  Entity* tent = sc.get(te);
  Terrain* ter = tent ? tent->get<Terrain>() : nullptr;
  Climate c = ter ? lifeClimate(ter->p) : Climate{};
  std::string key = species + "|" + std::to_string(c.seed);
  if (!rt || rt->key != key) {
    rt = std::make_shared<PlantRt>();
    rt->key = key;
    rt->climate = c;
    rt->sp = lifeFloraSpecies(species, c);
    rt->meshes = &plantMeshes(species, c);
  }
  float sc1 = (std::abs(entity->scale.x) + std::abs(entity->scale.y) + std::abs(entity->scale.z)) / 3;
  if (!engine().server && sc1 != rt->instScale) {
    if (rt->inst) wrDestroyInstances(rt->inst);
    WInstance wi;
    wi.posScale = vec4(0, 0, 0, sc1);
    wi.tint = vec4(1, 1, 1, 0.5f);
    rt->inst = wrCreateInstances(&wi, 1);
    rt->instScale = sc1;
  }
  // a static collider while playing, in the physics frame
  bool want = collide && sc.playing && physics().ready() && te && sc.activeFrame == te && rt->sp.collider != ScatterCollider::None;
  if (rt->body != NO_BODY && (!want || physics().generation() != rt->physGen)) {
    if (physics().generation() == rt->physGen) physics().remove(rt->body);
    rt->body = NO_BODY;
  }
  if (want && rt->body == NO_BODY) {
    WorldXf fx = sc.world(te), xf = sc.world(entity);
    dquat rot = glm::inverse(fx.rot) * xf.rot;
    dvec3 foot = fx.toLocal(xf.pos), axis = rot * dvec3(0, 1, 0);
    BodyDesc d;
    d.motion = Motion::Static;
    d.rot = rot;
    d.user = entity->id;
    if (rt->sp.collider == ScatterCollider::Sphere) {
      float rad = rt->sp.colliderRadius * sc1;
      d.shape = makeSphereShape(rad);
      d.pos = foot + axis * (double)(rad * 0.45f);
    } else {
      float rad = rt->sp.colliderRadius * sc1, h = rt->sp.colliderHeight * sc1;
      d.shape = makeCapsuleShape(std::max(0.05f, h * 0.5f - rad), rad);
      d.pos = foot + axis * (double)(h * 0.5f);
    }
    rt->body = physics().add(d);
    rt->physGen = physics().generation();
  }
}

static void plantSource(const Camera& cam, std::vector<WBatch>& out) {
  Scene& sc = engine().scene;
  const WindSettings& wd = windSettings();
  for (Plant* p : plants()) {
    if (!p->entity || !p->entity->enabled || !p->rt || !p->rt->meshes || !p->rt->meshes->hi || !p->rt->inst) continue;
    WorldXf xf = sc.world(p->entity);
    double d = glm::distance(cam.pos, xf.pos);
    const PlantMeshes& pm = *p->rt->meshes;
    WBatch b;
    b.mesh = d > p->rt->sp.lodDistance ? pm.lo : pm.hi;
    b.instances = p->rt->inst;
    b.count = 1;
    b.origin = xf.pos;
    b.rot = xf.rot;
    b.center = vec3(0, p->rt->sp.height * 0.5f, 0);
    b.radius = pm.radius * std::max(1.0f, p->rt->instScale);
    b.wind = p->rt->sp.wind * p->wind;
    dvec3 up = xf.rot * dvec3(0, 1, 0);
    dvec3 wl = xf.rot * dvec3(std::cos(wd.angle), 0, std::sin(wd.angle));
    dvec3 wdir = wl - up * glm::dot(wl, up);
    b.windDir = vec3(glm::length(wdir) > 1e-6 ? glm::normalize(wdir) : dvec3(1, 0, 0));
    b.up = vec3(up);
    dvec3 po = xf.pos;
    for (int i = 0; i < 3; i++) po[i] -= std::floor(po[i] / 4096.0) * 4096.0;
    b.phaseOrigin = vec3(po);
    b.shadows = p->castShadows;
    b.twoSided = true;
    b.entity = p->entity->id;
    out.push_back(b);
  }
}

// ---- registration ---------------------------------------------------------------------------------------------------
void lifeRegisterFlora() {
  ScatterSpeciesProvider prov;
  prov.mesh = [](const std::string& species, const PlanetParams& P, bool lo, WMesh& out) {
    double t0 = nowSeconds();
    FloraSpecies s = lifeFloraSpecies(species, lifeClimate(P));
    lifeFloraMesh(s, lo, out);
    if (!lo) lifeNoteGenerated(false, (nowSeconds() - t0) * 1000);
    return !out.empty();
  };
  // the niche test runs for every candidate on placement jobs: the species is rolled once per (species, world)
  prov.keep = [](const std::string& species, const PlanetGen& gen, dvec3 p, dvec3, float rnd) {
    struct Entry {
      vec2 temp, moist;
    };
    static std::mutex mu;
    static std::unordered_map<u64, Entry> cache;
    const PlanetParams& P = gen.params();
    u64 key = hashCombine(hashString(species), P.seed ^ (u64)(P.snowLine * 10) ^ ((u64)(P.grassColor.g * 1000) << 20));
    Entry e;
    {
      std::lock_guard lk(mu);
      auto it = cache.find(key);
      if (it != cache.end()) e = it->second;
      else {
        FloraSpecies s = lifeFloraSpecies(species, lifeClimate(P));
        e = cache[key] = {s.temp, s.moist};
      }
    }
    Climate c = lifeClimate(P);
    BiomeSample b = lifeBiomeAt(gen, c, p);
    return rnd < std::min(1.0f, lifeNicheFit(b, e.temp, e.moist) * 1.4f);
  };
  scatterSetSpeciesProvider(prov);

  ComponentType t;
  t.name = "Plant";
  t.category = "World";
  t.help = "One procedural plant (life.h): a species id such as tree:1234, palm:7 or alien:42, grown from its seed";
  t.make = [] { return std::make_unique<Plant>(); };
  t.fields = {
      KFIELD(Plant, species, FieldType::String, 0, 0, "<form>:<seed>; forms: tree conifer palm bush cactus succulent alien grass flower fern mushroom crystal"),
      KFIELD(Plant, castShadows, FieldType::Bool),
      KFIELD(Plant, collide, FieldType::Bool, 0, 0, "a static collider while playing (trees, cacti, big plants)"),
      KFIELD(Plant, wind, FieldType::Float, 0, 3),
  };
  registerComponentType(t);
  wrAddSource(plantSource);

  registerCommand("life.climate", "life.climate [terrain] [x y z]: the world's climate and the biome at a point (default: the view's ground)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    u32 te = a.size() > 1 && std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? (u32)std::stoul(a[1]) : en.focusPlanet();
    Entity* e = sc.get(te);
    if (!e || !e->get<Terrain>()) {
      for (auto& [id, ep] : sc.entities())
        if (ep->get<Terrain>()) { e = ep.get(); break; }
    }
    if (!e || !e->get<Terrain>() || !e->get<Terrain>()->rt) return fail("no terrain");
    Terrain* t = e->get<Terrain>();
    Climate c = lifeClimateOf(sc, e->id);
    dvec3 p;
    if (a.size() > 4) p = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
    else {
      dvec3 o = sc.world(e).toLocal(en.editorCam.pos);
      p = t->rt->groundBelow(o);
    }
    BiomeSample b = lifeBiomeAt(t->rt->gen(), c, p);
    return json{{"terrain", e->id}, {"temperature", c.temperature}, {"moisture", c.moisture}, {"alien", c.alien}, {"life", c.life}, {"gravity", c.gravity},
                {"point", {p.x, p.y, p.z}}, {"biome", lifeBiomeName(b)}, {"localTemperature", b.temperature}, {"localMoisture", b.moisture}, {"altitude", b.altitude},
                {"flora", lifeFloraPalette(c, 10)}};
  });
  registerCommand("life.flora", "life.flora <seed | form:seed> [form]: a plant species (shape, size, niche, triangles, generation ms); "
                                "life.flora place <species> plants one where the view looks",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    if (a.size() < 2) return fail("life.flora <seed | form:seed> [form] | life.flora place <species>");
                    bool place = a[1] == "place";
                    std::string id = place ? (a.size() > 2 ? a[2] : "tree:1") : a[1];
                    FloraForm f;
                    u64 seed;
                    if (!lifeFloraParse(id, f, seed)) {   // a bare seed: its form from the seed, or the one given
                      seed = std::all_of(id.begin(), id.end(), ::isdigit) ? std::stoull(id) : hashString(id);
                      f = (FloraForm)(hash64(seed) % (u64)FloraForm::Count);
                      if (a.size() > 2 && !place)
                        for (int i = 0; i < (int)FloraForm::Count; i++)
                          if (a[2] == kForms[i]) f = (FloraForm)i;
                      id = lifeFloraId(f, seed);
                    }
                    u32 te = en.focusPlanet();
                    Entity* tent = sc.get(te);
                    if (!tent || !tent->get<Terrain>())
                      for (auto& [eid, ep] : sc.entities())
                        if (ep->get<Terrain>()) { tent = ep.get(); break; }
                    Climate c = tent && tent->get<Terrain>() ? lifeClimate(tent->get<Terrain>()->p) : Climate{};
                    double t0 = nowSeconds();
                    FloraSpecies s = lifeFloraSpecies(id, c);
                    WMesh hi, lo;
                    lifeFloraMesh(s, false, hi);
                    double msHi = (nowSeconds() - t0) * 1000;
                    lifeFloraMesh(s, true, lo);
                    double ms = (nowSeconds() - t0) * 1000;
                    json j{{"species", s.id}, {"name", s.name}, {"form", floraFormName(s.form)}, {"height", s.height}, {"trianglesHi", hi.i.size() / 3},
                           {"trianglesLo", lo.i.size() / 3}, {"msHi", msHi}, {"ms", ms}, {"niche", {{"temperature", {s.temp.x, s.temp.y}}, {"moisture", {s.moist.x, s.moist.y}}}},
                           {"density", s.density}, {"maxDistance", s.maxDistance}, {"collider", (int)s.collider}};
                    if (place) {
                      if (!tent || !tent->get<Terrain>() || !tent->get<Terrain>()->rt) return fail("no terrain");
                      Terrain* t = tent->get<Terrain>();
                      WorldXf fx = sc.world(tent);
                      dvec3 o, d, hit, n;
                      u32 hitE = 0;
                      en.pickRay(en.editorCam, vec2(0), o, d);
                      dvec3 g = en.raycastWorld(o, d, 5000, hit, n, hitE) ? t->rt->groundBelow(fx.toLocal(hit)) : t->rt->groundBelow(fx.toLocal(en.editorCam.pos));
                      if (!en.playing()) editorPushUndo("life.flora place");
                      Entity* pe = sc.create(s.name + " (" + floraFormName(s.form) + ")", tent->id);
                      pe->pos = g;
                      dvec3 up = t->rt->upAt(g);
                      pe->rot = dquat(glm::rotation(dvec3(0, 1, 0), up));
                      sc.add<Plant>(pe)->species = s.id;
                      j["entity"] = pe->id;
                    }
                    return j;
                  });
  registerCommand("life.populate", "life.populate [flora|fauna|all] [richness]: give the world in view its procedural flora (Scatter layers by "
                                   "its biome palette) and fauna (a Fauna spawner); replaces an earlier one",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    std::string what = a.size() > 1 ? a[1] : "all";
                    int rich = a.size() > 2 ? std::clamp(std::stoi(a[2]), 3, 40) : 10;
                    Entity* tent = sc.get(en.focusPlanet());
                    if (en.playing() && !en.players.empty())
                      if (Entity* pl = sc.get(en.players[0].entity))
                        if (u32 tt = terrainAbove(sc, pl)) tent = sc.get(tt);
                    if (!tent || !tent->get<Terrain>())
                      for (auto& [eid, ep] : sc.entities())
                        if (ep->get<Terrain>()) { tent = ep.get(); break; }
                    if (!tent || !tent->get<Terrain>()) return fail("no terrain");
                    if (!en.playing()) editorPushUndo("life.populate");
                    Climate c = lifeClimateOf(sc, tent->id);
                    json out{{"terrain", tent->id}};
                    if (what == "flora" || what == "all") {
                      for (u32 ch : std::vector<u32>(tent->children))
                        if (Entity* ce = sc.get(ch); ce && ce->name == "Flora") sc.destroy(ch);
                      Entity* group = sc.create("Flora", tent->id);
                      json layers = json::array();
                      for (auto& id : lifeFloraPalette(c, rich)) {
                        FloraSpecies s = lifeFloraSpecies(id, c);
                        Entity* le = sc.create(s.name + " (" + floraFormName(s.form) + ")", group->id);
                        Scatter* L = sc.add<Scatter>(le);
                        lifeFloraLayer(*L, s);
                        layers.push_back({{"entity", le->id}, {"species", id}, {"name", s.name}});
                      }
                      out["flora"] = layers;
                    }
                    if (what == "fauna" || what == "all") {
                      Fauna* f = tent->get<Fauna>();
                      if (!f) f = sc.add<Fauna>(tent);
                      out["fauna"] = {{"entity", tent->id}, {"species", f->species}};
                    }
                    return out;
                  });
}

}  // namespace kosmos
