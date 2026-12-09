// space.cpp: Kepler orbits, spin, the procedural galaxy, star-system generation. See space.h.
#include "space.h"

#include <algorithm>

#include "scene.h"

namespace kosmos {

// ---- Kepler ---------------------------------------------------------------------------------------------------------
double solveKepler(double M, double e) {
  M = std::fmod(M, TAU);
  if (M < 0) M += TAU;
  double E = e < 0.8 ? M : PI;
  for (int i = 0; i < 50; i++) {
    double d = (E - e * std::sin(E) - M) / (1 - e * std::cos(E));
    E -= d;
    if (std::abs(d) < 1e-13) break;
  }
  return E;
}

// orbital maths in the classic z-up frame, then turned into the game's y-up frame: (x, y, z) -> (x, z, -y)
static dvec3 toGame(dvec3 v) { return {v.x, v.z, -v.y}; }
static dvec3 fromGame(dvec3 v) { return {v.x, -v.z, v.y}; }
static dvec3 perifocalToStd(const Orbit& o, double px, double py) {
  double cO = std::cos(o.lan), sO = std::sin(o.lan), ci = std::cos(o.inc), si = std::sin(o.inc), cw = std::cos(o.argp), sw = std::sin(o.argp);
  double x = (cO * cw - sO * sw * ci) * px + (-cO * sw - sO * cw * ci) * py;
  double y = (sO * cw + cO * sw * ci) * px + (-sO * sw + cO * cw * ci) * py;
  double z = (sw * si) * px + (cw * si) * py;
  return {x, y, z};
}

dvec3 Orbit::position(double t, double mu) const {
  double n = std::sqrt(mu / (a * a * a));
  double E = solveKepler(M0 + n * t, e);
  double px = a * (std::cos(E) - e), py = a * std::sqrt(1 - e * e) * std::sin(E);
  return toGame(perifocalToStd(*this, px, py));
}
dvec3 Orbit::velocity(double t, double mu) const {
  double n = std::sqrt(mu / (a * a * a));
  double E = solveKepler(M0 + n * t, e);
  double r = a * (1 - e * std::cos(E));
  double f = std::sqrt(mu * a) / r;
  double vx = -f * std::sin(E), vy = f * std::sqrt(1 - e * e) * std::cos(E);
  return toGame(perifocalToStd(*this, vx, vy));
}
void Orbit::points(double mu, int n, std::vector<dvec3>& out) const {
  out.clear();
  for (int i = 0; i < n; i++) {
    double E = TAU * i / n;
    out.push_back(toGame(perifocalToStd(*this, a * (std::cos(E) - e), a * std::sqrt(1 - e * e) * std::sin(E))));
  }
}
Orbit Orbit::fromState(dvec3 rg, dvec3 vg, double mu, double t) {
  dvec3 r = fromGame(rg), v = fromGame(vg);
  Orbit o;
  double rl = glm::length(r), v2 = glm::dot(v, v);
  dvec3 h = glm::cross(r, v);
  double hl = glm::length(h);
  dvec3 nv(-h.y, h.x, 0);
  double nl = glm::length(nv);
  dvec3 ev = ((v2 - mu / rl) * r - glm::dot(r, v) * v) / mu;
  o.e = std::min(glm::length(ev), 0.999);
  double energy = v2 / 2 - mu / rl;
  o.a = energy < 0 ? -mu / (2 * energy) : rl;   // (escape trajectories are clamped to a circle for now)
  o.inc = std::acos(std::clamp(h.z / hl, -1.0, 1.0));
  o.lan = nl > 1e-9 ? std::atan2(nv.y, nv.x) : 0;
  dvec3 nodeDir = nl > 1e-9 ? nv / nl : dvec3(1, 0, 0);
  double nu;
  if (o.e > 1e-9) {
    o.argp = std::atan2(glm::dot(glm::cross(nodeDir, ev), h) / hl, glm::dot(nodeDir, ev));
    nu = std::atan2(glm::dot(glm::cross(ev, r), h) / hl, glm::dot(ev, r));
  } else {
    o.argp = 0;
    nu = std::atan2(glm::dot(glm::cross(nodeDir, r), h) / hl, glm::dot(nodeDir, r));
  }
  double E = 2 * std::atan(std::sqrt((1 - o.e) / (1 + o.e)) * std::tan(nu / 2));
  double M = E - o.e * std::sin(E);
  o.M0 = M - std::sqrt(mu / (o.a * o.a * o.a)) * t;
  return o;
}
json Orbit::toJson() const { return {{"a", a}, {"e", e}, {"inc", inc}, {"lan", lan}, {"argp", argp}, {"M0", M0}}; }
Orbit Orbit::fromJson(const json& j) {
  Orbit o;
  o.a = j.value("a", 1e6);
  o.e = j.value("e", 0.0);
  o.inc = j.value("inc", 0.0);
  o.lan = j.value("lan", 0.0);
  o.argp = j.value("argp", 0.0);
  o.M0 = j.value("M0", 0.0);
  return o;
}

dquat Spin::rotation(double t) const {
  double ang = phase + (period != 0 ? TAU * t / period : 0);
  return glm::angleAxis(tilt, dvec3(1, 0, 0)) * glm::angleAxis(ang, dvec3(0, 1, 0));
}

// ---- stars ----------------------------------------------------------------------------------------------------------
const char* starClassName(StarClass c) {
  static const char* n[] = {"O", "B", "A", "F", "G", "K", "M", "White dwarf", "Giant"};
  return n[(int)c];
}

vec3 blackbodyColor(float k) {   // Tanner Helland's fit, normalised so the brightest channel is 1
  double t = std::clamp(k, 1000.0f, 40000.0f) / 100.0;
  double r, g, b;
  if (t <= 66) {
    r = 255;
    g = 99.4708025861 * std::log(t) - 161.1195681661;
    b = t <= 19 ? 0 : 138.5177312231 * std::log(t - 10) - 305.0447927307;
  } else {
    r = 329.698727446 * std::pow(t - 60, -0.1332047592);
    g = 288.1221695283 * std::pow(t - 60, -0.0755148492);
    b = 255;
  }
  vec3 c = glm::clamp(vec3(r, g, b) / 255.0f, vec3(0), vec3(1));
  return c / std::max(c.x, std::max(c.y, c.z));
}

// stellar population by number (main sequence fractions, plus remnants and giants)
struct ClassRow { StarClass c; double frac; float tMin, tMax, mMin, mMax; };
static const ClassRow kClasses[] = {
    {StarClass::M, 0.735, 2400, 3700, 0.08f, 0.45f},   {StarClass::K, 0.12, 3700, 5200, 0.45f, 0.8f},
    {StarClass::G, 0.075, 5200, 6000, 0.8f, 1.04f},    {StarClass::F, 0.03, 6000, 7500, 1.04f, 1.4f},
    {StarClass::A, 0.006, 7500, 10000, 1.4f, 2.1f},     {StarClass::B, 0.0013, 10000, 30000, 2.1f, 16},
    {StarClass::O, 0.0000003, 30000, 40000, 16, 60},    {StarClass::WhiteDwarf, 0.03, 8000, 25000, 0.5f, 1.1f},
    {StarClass::Giant, 0.0027, 3500, 5200, 1.0f, 6.0f},
};

static StarInfo rollStar(u64 seed) {
  Rng r(seed);
  double x = r.uniform() * (0.735 + 0.12 + 0.075 + 0.03 + 0.006 + 0.0013 + 0.0000003 + 0.03 + 0.0027), acc = 0;
  const ClassRow* row = &kClasses[0];
  for (auto& c : kClasses) {
    acc += c.frac;
    if (x < acc) { row = &c; break; }
  }
  StarInfo s;
  s.seed = seed;
  s.cls = row->c;
  float f = (float)r.uniform();
  s.temperature = row->tMin + (row->tMax - row->tMin) * f;
  s.mass = row->mMin + (row->mMax - row->mMin) * f;
  if (s.cls == StarClass::WhiteDwarf) {
    s.radius = 0.012f;
    s.luminosity = 0.003f * (s.temperature / 10000.0f);
  } else if (s.cls == StarClass::Giant) {
    s.radius = 10.0f + 30.0f * (float)r.uniform();
    s.luminosity = s.radius * s.radius * std::pow(s.temperature / 5778.0f, 4.0f);
  } else {
    s.radius = std::pow(s.mass, 0.8f);
    s.luminosity = std::pow(s.mass, 3.5f);
  }
  s.color = blackbodyColor(s.temperature);
  s.name = makeName(seed);
  return s;
}

double Galaxy::density(dvec3 p) const {
  double r = std::sqrt(p.x * p.x + p.z * p.z);
  double disc = std::exp(-r / 14000.0);
  double h = 300.0 + 0.004 * r;   // the disc flares outward
  double vert = std::exp(-std::abs(p.y) / h);
  double th = std::atan2(p.z, p.x);
  double k = 1.0 / std::tan(glm::radians(13.0));   // spiral pitch 13 degrees
  double armPhase = arms * (th - std::log(std::max(r, 500.0) / 1000.0) * k / arms);
  double arm = std::pow(0.5 + 0.5 * std::cos(armPhase), 3.0);
  double bulge = 5.0 * std::exp(-(r * r + 4 * p.y * p.y) / (2 * coreLy * coreLy * 0.15));
  double edge = r > radiusLy ? std::exp(-(r - radiusLy) / 3000.0) : 1.0;
  return 0.0256 * (disc * vert * (0.3 + 0.7 * arm) * edge + bulge);
}

static u64 packStarId(i64 cx, i64 cy, i64 cz, int idx) {
  return (u64(cx & 0xfffff) << 44) | (u64(cy & 0xfffff) << 24) | (u64(cz & 0xfffff) << 4) | u64(idx & 15);
}
static i64 sext20(u64 v) { return (v & 0x80000) ? i64(v) - 0x100000 : i64(v); }

void Galaxy::starsInCell(i64 cx, i64 cy, i64 cz, std::vector<StarInfo>& out) const {
  dvec3 o = dvec3(cx, cy, cz) * CELL_LY;
  double lambda = std::min(density(o + CELL_LY * 0.5) * CELL_LY * CELL_LY * CELL_LY, 30.0);
  u64 cs = hashCombine(hashCombine(hashCombine(seed, u64(cx)), u64(cy)), u64(cz));
  Rng r(cs);
  int n = 0;   // Poisson (Knuth)
  double L = std::exp(-lambda), p = 1;
  for (;;) {
    p *= r.uniform();
    if (p <= L || n >= 15) break;
    n++;
  }
  for (int i = 0; i < n; i++) {
    StarInfo s = rollStar(hashCombine(cs, u64(i) + 1));
    s.id = packStarId(cx, cy, cz, i);
    s.posLy = o + dvec3(r.uniform(), r.uniform(), r.uniform()) * CELL_LY;
    out.push_back(std::move(s));
  }
}

std::vector<StarInfo> Galaxy::starsNear(dvec3 pos, double radius, size_t max) const {
  std::vector<StarInfo> all;
  i64 r = (i64)std::ceil(radius / CELL_LY);
  i64 c0x = (i64)std::floor(pos.x / CELL_LY), c0y = (i64)std::floor(pos.y / CELL_LY), c0z = (i64)std::floor(pos.z / CELL_LY);
  for (i64 z = -r; z <= r; z++)
    for (i64 y = -r; y <= r; y++)
      for (i64 x = -r; x <= r; x++) starsInCell(c0x + x, c0y + y, c0z + z, all);
  std::erase_if(all, [&](auto& s) { return glm::distance(s.posLy, pos) > radius; });
  std::sort(all.begin(), all.end(), [&](auto& a, auto& b) { return glm::distance2(a.posLy, pos) < glm::distance2(b.posLy, pos); });
  if (all.size() > max) all.resize(max);
  return all;
}

bool Galaxy::star(u64 id, StarInfo& out) const {
  i64 cx = sext20((id >> 44) & 0xfffff), cy = sext20((id >> 24) & 0xfffff), cz = sext20((id >> 4) & 0xfffff);
  std::vector<StarInfo> v;
  starsInCell(cx, cy, cz, v);
  for (auto& s : v)
    if (s.id == id) {
      out = s;
      return true;
    }
  return false;
}

StarInfo Galaxy::homeStar() const {
  // a G star near the solar circle, in an arm
  for (double rad = 20; rad < 400; rad += 40) {
    auto near = starsNear(dvec3(0, 0, 26000), rad, 100000);
    for (auto& s : near)
      if (s.cls == StarClass::G) return s;
  }
  StarInfo s = rollStar(seed);
  s.cls = StarClass::G;
  return s;
}

std::string makeName(u64 seed, int smin, int smax) {
  static const char* syl[] = {"ka", "ro", "mi", "tu", "sel", "dor", "an", "vex", "li", "os", "qua", "ri", "zen", "tha",
                              "bel", "nor", "ae", "cy", "dra", "phi", "lo", "mar", "nu", "tes", "gal", "ion", "ur", "ke",
                              "sa", "vo", "rin", "ex", "ty", "hal", "mo", "ze", "pra", "ul", "en", "chi", "or", "ma"};
  Rng r(seed ^ 0x6e616d65ULL);
  int n = r.irange(smin, smax);
  std::string s;
  for (int i = 0; i < n; i++) s += syl[r.next() % (sizeof(syl) / sizeof(syl[0]))];
  s[0] = (char)toupper(s[0]);
  if (r.chance(0.12)) s += r.chance(0.5) ? " Prime" : strf("-%d", r.irange(2, 99));
  return s;
}

// ---- star systems ---------------------------------------------------------------------------------------------------
static vec3 hueShift(vec3 c, float deg) {   // rotate a colour round the grey axis (alien palettes)
  float a = glm::radians(deg), cs = std::cos(a), sn = std::sin(a);
  vec3 k(0.57735f);
  return glm::clamp(c * cs + glm::cross(k, c) * sn + k * glm::dot(k, c) * (1 - cs), vec3(0), vec3(1));
}

static void rollPalette(PlanetParams& p, Rng& r, double tempK, bool& ocean, vec3& sky, vec3& water) {
  if (tempK > 330) {   // hot: deserts, red rock
    p.grassColor = vec3(0.55f, 0.42f, 0.22f);
    p.soilColor = vec3(0.62f, 0.36f, 0.2f);
    p.rockColor = vec3(0.52f, 0.3f, 0.22f);
    p.sandColor = vec3(0.86f, 0.66f, 0.42f);
    p.snowColor = vec3(0.9f, 0.85f, 0.75f);
    p.snowLine = 5000;
    ocean = r.chance(0.15);
    sky = vec3(0.9f, 0.55f, 0.3f);
  } else if (tempK < 235) {   // cold: ice
    p.grassColor = vec3(0.75f, 0.82f, 0.88f);
    p.soilColor = vec3(0.55f, 0.58f, 0.62f);
    p.rockColor = vec3(0.4f, 0.43f, 0.5f);
    p.sandColor = vec3(0.7f, 0.74f, 0.8f);
    p.snowColor = vec3(0.95f, 0.97f, 1.0f);
    p.snowLine = -50;
    ocean = r.chance(0.25);
    sky = vec3(0.5f, 0.65f, 1.0f);
  } else {   // temperate
    ocean = r.chance(0.85);
    sky = vec3(0.18f, 0.42f, 1.0f);
  }
  water = vec3(0.02f, 0.13f, 0.21f);
  if (r.chance(0.3)) {   // alien: turn the living colours (and sometimes the sky and sea) round the hue wheel
    float h = (float)r.range(60, 300);
    p.grassColor = hueShift(p.grassColor, h);
    if (r.chance(0.5)) sky = hueShift(sky, (float)r.range(-120, 120));
    if (r.chance(0.4)) water = hueShift(vec3(0.05f, 0.2f, 0.25f), h * 0.7f);
  }
  p.grassColor *= (float)r.range(0.85, 1.15);
  p.rockColor *= (float)r.range(0.8, 1.2);
}

u32 generateSystem(Scene& scene, const StarInfo& star, const SpaceScale& sc) {
  scene.clear();
  scene.name = star.name;
  scene.starId = star.id;
  Rng r(star.seed ^ 0x53595354ULL);
  double muSun = 4 * PI * PI * std::pow(sc.metersPerAU, 3) / (sc.yearSeconds * sc.yearSeconds);

  Entity* se = scene.create(star.name);
  Body* sb = scene.add<Body>(se);
  sb->kind = BodyKind::Star;
  sb->radius = std::max(500.0, star.radius * 0.00465 * sc.metersPerAU);
  sb->mu = muSun * star.mass;
  sb->spin.period = 0;
  sb->spin.tilt = 0;
  Star* st = scene.add<Star>(se);
  st->temperature = star.temperature;
  st->intensity = 20;
  st->starId = star.id;
  st->cls = star.cls;

  int nPlanets = star.cls == StarClass::M ? r.irange(2, 6) : r.irange(3, 8);
  double hz = std::sqrt(std::max(star.luminosity, 0.0005f));   // habitable zone, AU
  double aAU = hz * r.range(0.3, 0.5);
  u32 home = 0;
  double homeScore = -1e9;
  for (int k = 0; k < nPlanets; k++) {
    if (k) aAU *= r.range(1.45, 1.95);
    double tempK = 278.0 * std::pow(star.luminosity, 0.25) / std::sqrt(aAU);
    bool giant = tempK < 160 && r.chance(0.6);
    u64 pseed = hashCombine(star.seed, u64(k) + 101);
    std::string name = makeName(pseed);
    Entity* pe = scene.create(name, se->id);
    Body* pb = scene.add<Body>(pe);
    pb->orbit.a = aAU * sc.metersPerAU;
    pb->orbit.e = std::min(std::abs(r.normal()) * 0.05, 0.25);
    pb->orbit.inc = glm::radians(r.normal() * 2.0);
    pb->orbit.lan = r.range(0, TAU);
    pb->orbit.argp = r.range(0, TAU);
    pb->orbit.M0 = r.range(0, TAU);
    pb->spin.period = r.range(sc.dayMin, sc.dayMax) * (r.chance(0.1) ? -1 : 1);
    pb->spin.tilt = glm::radians(std::clamp(r.normal() * 18.0, -60.0, 60.0));
    pb->spin.phase = r.range(0, TAU);
    if (giant) {
      pb->kind = BodyKind::GasGiant;
      pb->radius = sc.planetRadiusMax * r.range(2.5, 5.0);
      pb->mu = sc.surfaceGravity * r.range(1.5, 2.5) * pb->radius * pb->radius;
      Atmosphere* a = scene.add<Atmosphere>(pe);
      a->height = (float)(pb->radius * 0.06);
      a->rayleigh = hueShift(vec3(0.9f, 0.6f, 0.35f), (float)r.range(-60, 200));
      a->density = 2.5f;
      continue;
    }
    pb->kind = BodyKind::Planet;
    pb->radius = std::round(r.range(sc.planetRadiusMin, sc.planetRadiusMax) / 50) * 50;
    pb->mu = sc.surfaceGravity * r.range(0.55, 1.35) * pb->radius * pb->radius;
    Terrain* t = scene.add<Terrain>(pe);
    t->p.seed = pseed;
    t->p.radius = pb->radius;
    double sizeF = pb->radius / 2000.0;
    t->p.continentFreq = (float)r.range(0.7, 1.6);
    t->p.continentHeight = (float)(r.range(40, 90) * sizeF);
    t->p.mountainHeight = (float)(r.range(80, 260) * sizeF);
    t->p.mountainFreq = (float)r.range(0.6, 1.8);
    t->p.hillHeight = (float)r.range(8, 30);
    t->p.warp = (float)r.range(0.1, 0.8);
    t->p.caves = (float)r.range(0.2, 0.9);
    t->p.ores = (float)r.range(0.3, 0.8);
    t->p.maxHeight = t->p.continentHeight + t->p.mountainHeight + t->p.hillHeight + 30;
    t->p.snowLine = (float)(t->p.maxHeight * r.range(0.45, 0.8));
    bool ocean = true;
    vec3 sky, water;
    rollPalette(t->p, r, tempK, ocean, sky, water);
    t->p.ocean = ocean;
    t->p.seaLevel = ocean ? (float)r.range(-5, 15) : 0;
    t->waterColor = water;
    t->onEdited(scene, Field{});
    bool atmo = r.chance(tempK > 150 && tempK < 450 ? 0.9 : 0.4);
    if (atmo) {
      Atmosphere* a = scene.add<Atmosphere>(pe);
      a->height = (float)(pb->radius * r.range(0.15, 0.22));
      a->rayleigh = sky;
      a->density = (float)r.range(0.6, 1.6);
      a->mie = (float)r.range(0.2, 0.9);
    }
    double score = -std::abs(tempK - 285) + (ocean ? 60 : 0) + (atmo ? 60 : 0);
    if (score > homeScore) homeScore = score, home = pe->id;
    // moons
    int nMoons = r.chance(0.6) ? r.irange(1, 2) : 0;
    double soi = sphereOfInfluence(pb->orbit.a, pb->mu, sb->mu);
    for (int m = 0; m < nMoons; m++) {
      double am = pb->radius * r.range(4.0, 9.0) * (m + 1);
      if (am > soi * 0.45) break;
      u64 mseed = hashCombine(pseed, u64(m) + 7);
      Entity* me = scene.create(makeName(mseed, 2, 2), pe->id);
      Body* mb = scene.add<Body>(me);
      mb->kind = BodyKind::Moon;
      mb->radius = std::round(pb->radius * r.range(0.25, 0.45) / 50) * 50;
      mb->mu = sc.surfaceGravity * r.range(0.15, 0.4) * mb->radius * mb->radius;
      mb->orbit.a = am;
      mb->orbit.e = std::abs(r.normal()) * 0.03;
      mb->orbit.inc = glm::radians(r.normal() * 5.0);
      mb->orbit.lan = r.range(0, TAU);
      mb->orbit.M0 = r.range(0, TAU);
      mb->spin.period = mb->orbit.period(pb->mu);   // tidally locked
      mb->spin.tilt = 0;
      Terrain* mt = scene.add<Terrain>(me);
      mt->p.seed = mseed;
      mt->p.radius = mb->radius;
      mt->p.ocean = false;
      mt->p.caves = (float)r.range(0.3, 1.0);
      mt->p.continentHeight = 20;
      mt->p.mountainHeight = (float)r.range(30, 90);
      mt->p.hillHeight = 10;
      mt->p.maxHeight = 140;
      float g = (float)r.range(0.35, 0.6);
      mt->p.grassColor = mt->p.soilColor = vec3(g * 0.95f, g * 0.93f, g * 0.9f);
      mt->p.rockColor = vec3(g * 0.75f);
      mt->p.sandColor = vec3(g * 1.1f);
      mt->p.snowLine = 10000;
      mt->onEdited(scene, Field{});
    }
  }
  KLOG("system %s (%s, %.0f K): %d planets, home: %s", star.name.c_str(), starClassName(star.cls), star.temperature, nPlanets,
       scene.get(home) ? scene.get(home)->name.c_str() : "-");
  return home;
}

}  // namespace kosmos
