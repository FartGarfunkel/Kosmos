// environment.cpp: the shared environment (environment.h). Once per frame (an update hook, after the world moved) the
// scene is boiled down into an immutable snapshot: the worlds (planets by sphere of influence, the flat world) with their
// resolved climate, the weather systems near the viewers, the terrain wind maps and ground-cover maps; the authored
// Weather zones; the local wind sources. Every query (any thread) reads the snapshot:
//   wind = profile(z) x shape(terrain, mix(prevailing + systems, authored zones)) + gusts + flutter + sources
// Gusts are frozen turbulence carried by the wind (value noise in a frame that moves with the prevailing flow): the
// same function as shaders/env_wind.glsl, so the GPU's foliage and particles and the CPU's cloth and hair feel the same
// gust at the same place and time.
#include "env_internal.h"

#include <algorithm>
#include <vector>

#include "vfx_internal.h"
#include "world_render.h"

namespace kosmos {

namespace envi {

dvec3 cameraPos() {
  Engine& en = engine();
  if ((en.mode == Mode::Game || en.playing()) && !en.players.empty()) return en.players[0].cam.pos;
  return en.editorCam.pos;
}
float smooth01(float a, float b, float x) {
  float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3 - 2 * t);
}

namespace {
std::mutex g_mu;
std::shared_ptr<const Snap> g_snap = std::make_shared<Snap>();
std::mutex g_srcMu;
std::vector<SourceSnap> g_sources;
u64 g_frame = 0;
double g_buildMs = 0;   // the snapshot's cost per frame (smoothed)
}  // namespace

std::shared_ptr<const Snap> snapshot() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_snap;
}

const WorldSnap* worldOf(const Snap& s, dvec3 p) {
  const WorldSnap* best = nullptr;
  double bestR = 1e300;
  for (const WorldSnap& w : s.worlds) {
    if (w.flat) continue;
    double d = glm::distance(w.xf.pos, p);
    if (d < w.soi && w.soi < bestR) best = &w, bestR = w.soi;
  }
  if (best) return best;
  for (const WorldSnap& w : s.worlds)
    if (w.flat) return &w;
  return nullptr;
}
const WorldSnap* worldById(const Snap& s, u32 id) {
  for (const WorldSnap& w : s.worlds)
    if (w.entity == id || w.terrainEnt == id) return &w;
  return nullptr;
}

void basis(const WorldSnap& w, dvec3 l, dvec3& east, dvec3& north, dvec3& up) {
  if (w.flat) {
    east = dvec3(1, 0, 0), north = dvec3(0, 0, 1), up = dvec3(0, 1, 0);
    return;
  }
  double r = glm::length(l);
  up = r > 1e-9 ? l / r : dvec3(0, 1, 0);
  dvec3 e = glm::cross(dvec3(0, 1, 0), up);   // the spin axis is the frame's +y
  east = glm::length2(e) > 1e-12 ? glm::normalize(e) : dvec3(1, 0, 0);
  north = glm::cross(up, east);
}
double altitudeOf(const WorldSnap& w, dvec3 l) { return w.flat ? l.y : glm::length(l) - w.radius; }
float latitudeOf(const WorldSnap& w, dvec3 l) {
  if (w.flat) return glm::radians(w.c.latitude);
  double r = glm::length(l);
  return r > 1e-9 ? (float)std::asin(std::clamp(l.y / r, -1.0, 1.0)) : 0.0f;
}
float groundHeight(const WorldSnap& w, dvec3 l) {
  for (auto& m : w.maps) {
    WindCell c;
    if (m->sample(l, c)) return c.h;
  }
  if (w.field.gen) {
    dvec3 q = w.flat ? dvec3(l.x, 0, l.z) : glm::normalize(l) * w.radius;
    return w.field.gen->heightAt(q);
  }
  return w.seaLevel;
}

// ---- noise (shaders/env_wind.glsl envNoise: the same) ---------------------------------------------------------------
static inline float latticeHash(int x, int y, int z) {
  u32 h = (u32)(x & 1023) * 73856093u ^ (u32)(y & 1023) * 19349663u ^ (u32)(z & 1023) * 83492791u;
  u32 st = h * 747796405u + 2891336453u;   // pcg
  u32 wd = ((st >> ((st >> 28u) + 4u)) ^ st) * 277803737u;
  h = (wd >> 22u) ^ wd;
  return (float)(h >> 8) * (2.0f / 16777216.0f) - 1.0f;
}
float envNoise(vec3 x) {
  vec3 fl = glm::floor(x);
  vec3 f = x - fl;
  vec3 u = f * f * (3.0f - 2.0f * f);
  int ix = (int)fl.x, iy = (int)fl.y, iz = (int)fl.z;
  float a = latticeHash(ix, iy, iz), b = latticeHash(ix + 1, iy, iz);
  float c = latticeHash(ix, iy + 1, iz), d = latticeHash(ix + 1, iy + 1, iz);
  float e = latticeHash(ix, iy, iz + 1), g = latticeHash(ix + 1, iy, iz + 1);
  float h = latticeHash(ix, iy + 1, iz + 1), k = latticeHash(ix + 1, iy + 1, iz + 1);
  float x0 = glm::mix(glm::mix(a, b, u.x), glm::mix(c, d, u.x), u.y);
  float x1 = glm::mix(glm::mix(e, g, u.x), glm::mix(h, k, u.x), u.y);
  return glm::mix(x0, x1, u.z);
}

// the noise frame of a world at time t: q = M * local + T (metres). Flat: the flow carries it (-steer t); planets: it
// turns with the steering flow about the spin axis. Plus a slow drift along y so the gusts change shape as they go.
static void noiseFrame(const WorldSnap& w, double t, dmat3& M, dvec3& T) {
  if (w.flat) {
    M = dmat3(1);
    dvec3 v(w.steer.x * 0.75, 0, w.steer.y * 0.75);
    T = -v * t + dvec3(0, t * 0.6, 0);
  } else {
    M = dmat3(glm::mat3_cast(glm::angleAxis(-std::fmod(w.omega * 0.75 * t, TAU), dvec3(0, 1, 0))));
    T = dvec3(0, t * 0.6, 0);
  }
}
static vec3 wrapLattice(dvec3 q, double L) {
  dvec3 c = q / L;
  for (int i = 0; i < 3; i++) c[i] -= std::floor(c[i] / 1024.0) * 1024.0;
  return vec3(c);
}

vec3 gustNoise(const WorldSnap& w, dvec3 l, double t, float G, dvec3 m, dvec3 upW, const dquat& frameRot) {
  (void)frameRot;
  double sp = glm::length(m);
  if (sp < 1e-4 || G <= 0) return vec3(0);
  dmat3 M;
  dvec3 T;
  noiseFrame(w, t, M, T);
  dvec3 q = M * l + T;
  vec3 q1 = wrapLattice(q, GUST_L);
  vec3 q2 = wrapLattice(q * 1.0 + dvec3(0, t * 1.7, 0), FLUTTER_L);
  float n1 = envNoise(q1), n2 = envNoise(q1 + vec3(37.1f, 11.3f, 5.7f)), n3 = envNoise(q2);
  float n4 = envNoise(q2 + vec3(13.7f, 3.1f, 29.3f)), n5 = envNoise(q2 + vec3(7.3f, 41.9f, 17.1f));
  dvec3 side = glm::cross(upW, m);
  double sl = glm::length(side);
  side = sl > 1e-9 ? side / sl : dvec3(0);
  dvec3 g = m * (double)(std::max(-0.9f, G * 1.1f * n1)) + side * (double)(G * 0.45f * n2) * sp;
  g += (side * (double)n4 + upW * (double)n5 * 0.5 + m / sp * (double)n3) * (double)(G * 0.22f) * sp;
  return vec3(g);
}

// ---- the field --------------------------------------------------------------------------------------------------------
static float profile(float z) {   // log law over short grass (z0 = 8 cm), x1 at 10 m; more aloft
  const float z0 = 0.08f;
  z = std::clamp(z, 0.25f, 600.0f);
  float f = std::log((z + z0) / z0) / std::log((10 + z0) / z0);
  return std::min(f, 1.6f);
}

// what is the same all the way up a column of air: the free-stream wind (prevailing + systems + zones), the ground
static Column columnImpl(const Snap& s, const WorldSnap& w, dvec3 l, Air* airOut, float* zoneShare) {
  Column c;
  c.w = &w;
  basis(w, l, c.E, c.N, c.U);
  vec2 ws = prevailing(w, l);
  Air air;
  if (w.c.simulate || w.c.force != ForceWeather::Auto) air = airAt(w, l);
  ws = ws * air.calm + air.wind;
  float G = w.c.gustiness + air.gust;
  // authored zones (their frame: the planet, or 0 = the flat world)
  u32 vframe = w.flat ? 0 : w.entity;
  vec2 zw(0);
  float zsum = 0;
  dvec3 p = w.xf.toWorld(l);
  for (const ZoneSnap& z : s.zones) {
    if (z.frame != vframe) continue;
    float wt = 1;
    if (z.radius > 0) wt = 1.0f - glm::smoothstep(z.radius, z.radius + std::max(z.falloff, 1.0f), (float)glm::distance(z.pos, p));
    if (wt <= 0) continue;
    zw += vec2(std::cos(z.heading), std::sin(z.heading)) * z.windSpeed * wt;
    G = glm::mix(G, z.gustiness, std::min(1.0f, wt));
    zsum += wt;
  }
  if (zsum > 0) ws = glm::mix(ws, zw / zsum, std::min(1.0f, zsum));   // the zones' own wind where they are
  c.ws = ws;
  c.G = G;
  for (auto& m : w.maps)
    if (m->sample(l, c.cell)) { c.map = true; break; }
  c.ground = c.map ? c.cell.h : groundHeight(w, l);
  if (airOut) *airOut = air;
  if (zoneShare) *zoneShare = std::min(1.0f, zsum);
  return c;
}
Column columnAt(const Snap& s, const WorldSnap& w, dvec3 l) { return columnImpl(s, w, l, nullptr, nullptr); }

dvec3 meanInColumn(const Column& c, float z, float* gust) {
  float gAdd = 0;
  vec2 ws = c.map ? shapeWind(nullptr, &c.cell, c.ws, z, c.w->c.shelter, &gAdd) : c.ws;
  if (gust) *gust = std::clamp(c.G + gAdd, 0.0f, 1.2f);
  ws *= profile(z);
  return c.w->xf.rot * (c.E * (double)ws.x + c.N * (double)ws.y);
}

AirField fieldAt(const Snap& s, dvec3 p, bool gusts) {
  AirField f;
  const WorldSnap* w = worldOf(s, p);
  if (!w) {   // deep space
    f.temperature = -100, f.humidity = 0, f.pressure = 0;
    return f;
  }
  dvec3 l = w->xf.toLocal(p);
  float season = 0;
  f.temperature = climateTemperature(*w, l, &season);
  if (!w->air) {
    f.humidity = 0, f.pressure = 0;
    return f;
  }
  f.simulated = w->c.simulate;
  double alt = altitudeOf(*w, l);
  Air air;
  Column col = columnImpl(s, *w, l, &air, &f.zoneWeight);
  vec2 ws = col.ws;
  f.cloud = air.cloud;
  f.pressure = 1013 + air.pressure - (float)std::max(0.0, alt - w->seaLevel) * 0.12f;
  f.lightning = air.lightning;
  float z = (float)(alt - col.ground);
  dvec3 m = meanInColumn(col, z, &f.gust);
  f.mean = m;
  f.wind = m;
  if (gusts) f.wind += dvec3(gustNoise(*w, l, w->t, f.gust, m, w->xf.rot * col.U, w->xf.rot));
  // temperature and humidity with the weather
  f.temperature += air.temp;
  f.humidity = std::clamp(baseHumidity(*w, l) + air.rain * 0.35f + std::max(0.0f, air.cloud) * 0.1f, 0.02f, 1.0f);
  // what falls: rain or snow by temperature, dust in dry windy country
  float P = std::clamp(air.rain, 0.0f, 1.0f);
  float hum = w->c.humidity;
  float snowFrac = 1.0f - smooth01(-0.8f, 1.2f, f.temperature);
  float wet = smooth01(0.12f, 0.3f, hum);
  f.rain = P * (1 - snowFrac) * wet;
  f.snow = P * snowFrac * wet;
  f.storm = std::clamp(air.storm, 0.0f, 1.0f) * (1 - snowFrac) * wet;
  float speed = glm::length(ws);
  f.dust = std::clamp(P * (1 - wet) + (1 - wet) * smooth01(9, 16, speed) * 0.7f, 0.0f, 1.0f);
  switch (w->c.force) {
    case ForceWeather::Auto: break;
    case ForceWeather::Clear: f.rain = f.snow = f.storm = f.dust = 0; break;
    case ForceWeather::Rain: f.rain = w->c.forceIntensity, f.snow = f.storm = f.dust = 0; break;
    case ForceWeather::Snow:
      f.snow = w->c.forceIntensity, f.rain = f.storm = f.dust = 0;
      f.temperature = std::min(f.temperature, -1.0f - 5.0f * w->c.forceIntensity);   // forced snow comes with the cold
      break;
    case ForceWeather::Storm: f.rain = f.storm = w->c.forceIntensity, f.snow = f.dust = 0; break;
    case ForceWeather::Dust: f.dust = w->c.forceIntensity, f.rain = f.snow = f.storm = 0; break;
  }
  if (f.rain > 0 || f.snow > 0) f.temperature -= 2.0f * std::max(f.rain, f.snow);
  return f;
}

// the weather felt: authored zones win where they are, the simulation fills the rest
struct Felt { float rain = 0, snow = 0, storm = 0, dust = 0; WeatherType type = WeatherType::Clear; float intensity = 0; };
static Felt feltAt(const Snap& s, dvec3 p, const AirField& f) {
  Felt r;
  const WorldSnap* w = worldOf(s, p);
  u32 vframe = w ? (w->flat ? 0 : w->entity) : 0;
  float zsum = 0;
  for (const ZoneSnap& z : s.zones) {
    if (z.frame != vframe) continue;
    float wt = 1;
    if (z.radius > 0) wt = 1.0f - glm::smoothstep(z.radius, z.radius + std::max(z.falloff, 1.0f), (float)glm::distance(z.pos, p));
    if (wt <= 0) continue;
    zsum += wt;
    float i = z.intensity * wt;
    switch (z.type) {
      case WeatherType::Rain: r.rain = std::max(r.rain, i); break;
      case WeatherType::Snow: r.snow = std::max(r.snow, i); break;
      case WeatherType::Storm: r.rain = std::max(r.rain, i), r.storm = std::max(r.storm, i); break;
      case WeatherType::Dust: r.dust = std::max(r.dust, i); break;
      default: break;
    }
  }
  float k = 1 - std::min(1.0f, zsum);
  r.rain = std::max(r.rain, f.rain * k), r.snow = std::max(r.snow, f.snow * k);
  r.storm = std::max(r.storm, f.storm * k), r.dust = std::max(r.dust, f.dust * k);
  r.intensity = std::max({r.rain, r.snow, r.dust});
  r.type = r.intensity <= 0.01f ? WeatherType::Clear : r.storm >= r.intensity * 0.99f && r.storm > 0.35f ? WeatherType::Storm
         : r.rain >= std::max(r.snow, r.dust) ? WeatherType::Rain : r.snow >= r.dust ? WeatherType::Snow : WeatherType::Dust;
  if (r.type == WeatherType::Clear) r.intensity = 0;
  return r;
}

// for vfx_weather.cpp: the simulation's channels at a point (rain, snow, storm, dust) and the zones' share
float simChannels(dvec3 p, float out[4]) {
  auto s = snapshot();
  AirField f = fieldAt(*s, p, false);
  out[0] = f.rain, out[1] = f.snow, out[2] = f.storm, out[3] = f.dust;
  return f.zoneWeight;
}

// ---- the snapshot ---------------------------------------------------------------------------------------------------
static void buildSnapshot(double dt) {
  double t0 = nowSeconds();
  Engine& en = engine();
  const Scene& sc = en.scene;
  auto s = std::make_shared<Snap>();
  s->frame = ++g_frame;
  s->sceneTime = sc.time;
  s->physFrame = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
  // viewers: cameras and players (where the detail goes)
  std::vector<dvec3> viewers;
  viewers.push_back(en.editorCam.pos);
  for (auto& p : en.players) {
    viewers.push_back(p.cam.pos);
    if (const Entity* pe = sc.get(p.entity)) viewers.push_back(sc.world(pe).pos);
  }
  // worlds
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    const Body* b = e->get<Body>();
    const Terrain* t = e->get<Terrain>();
    bool flat = t && t->p.shape == TerrainShape::Plane && !b;
    if (b && b->kind == BodyKind::Star) continue;
    if (!b && !flat) continue;
    if (flat) {   // a flat world inside a planet's frame is not one (only top-level flat terrains)
      bool under = false;
      for (const Entity* a = sc.get(e->parent); a; a = sc.get(a->parent))
        if (a->get<Body>()) under = true;
      if (under) continue;
    }
    WorldSnap w;
    w.entity = id;
    w.flat = flat;
    w.xf = sc.world(e.get());
    if (!t && b)
      for (u32 c : e->children)
        if (const Entity* ce = sc.get(c); ce && ce->get<Terrain>()) { t = ce->get<Terrain>(), w.terrainEnt = c; break; }
    if (t && !w.terrainEnt) w.terrainEnt = id;
    if (b) {
      w.radius = b->radius;
      const Entity* par = sc.get(e->parent);
      const Body* pb = par ? par->get<Body>() : nullptr;
      w.soi = std::max(pb ? sphereOfInfluence(b->orbit.a, b->mu, pb->mu) : b->radius * 20, b->radius * 3);
      w.air = e->get<Atmosphere>() != nullptr && b->kind != BodyKind::Asteroid;
    } else {
      w.radius = 0;
      w.soi = 1e300;
      w.air = true;   // flat worlds have a sky
    }
    if (t) {
      w.ocean = t->p.ocean;
      w.seaLevel = t->p.seaLevel;
      w.snowLine = t->p.snowLine;
      if (t->rt) w.field = t->rt->field();
      if (!flat && !b) w.radius = t->p.radius;
      if (b && t->p.radius > 0) w.radius = t->p.radius;
    }
    w.c = resolveClimate(sc, e.get(), t, flat, w.radius);
    w.t = sc.time + w.c.timeOffset;
    std::vector<dvec3> vl;
    for (dvec3 v : viewers) vl.push_back(w.xf.toLocal(v));
    prepareWorld(sc, w, vl);
    s->worlds.push_back(std::move(w));
  }
  // authored zones
  for (auto& [id, e] : sc.entities()) {
    const Weather* wc = e->get<Weather>();
    if (!wc || !e->enabled) continue;
    ZoneSnap z;
    z.frame = vfxFrameOf(sc, id);
    z.pos = sc.world(e.get()).pos;
    z.radius = wc->radius, z.falloff = wc->falloff, z.intensity = wc->intensity, z.windSpeed = wc->windSpeed;
    z.gustiness = wc->gustiness, z.heading = wc->windHeading, z.type = wc->type;
    s->zones.push_back(z);
  }
  // wind sources still blowing
  {
    std::lock_guard<std::mutex> l(g_srcMu);
    double now = sc.time;
    std::erase_if(g_sources, [now](const SourceSnap& x) { return x.until < now || x.start > now + 5; });
    s->sources = g_sources;
  }
  // the maps round viewers (built on jobs; the snapshot takes the finished ones)
  std::vector<std::pair<u32, dvec3>> vw;
  for (dvec3 v : viewers)
    if (const WorldSnap* w = worldOf(*s, v)) vw.push_back({w->entity, v});
  windMapsUpdate(sc, *s, vw);
  accumUpdate(sc, *s, vw, dt);
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_snap = s;
  }
  g_buildMs = g_buildMs * 0.95 + (nowSeconds() - t0) * 1000 * 0.05;
}

}  // namespace envi

using namespace envi;

// ---- the API ----------------------------------------------------------------------------------------------------------
static dvec3 sourcesAt(const Snap& s, dvec3 p) {
  dvec3 w(0);
  double now = s.sceneTime;
  for (const SourceSnap& x : s.sources) {
    dvec3 d = p - x.pos;
    double r = glm::length(d);
    if (r > x.radius || now < x.start) continue;
    double life = std::clamp((x.until - now) / std::max(1e-3, x.until - x.start), 0.0, 1.0);
    double fall = 1.0 - r / x.radius;
    dvec3 dir = glm::dot(x.dir, x.dir) > 1e-12 ? glm::normalize(x.dir) : (r > 1e-6 ? d / r : dvec3(0));
    w += dir * (double)x.speed * fall * life;
  }
  return w;
}

dvec3 env::windMeanAt(dvec3 p) { return fieldAt(*snapshot(), p, false).mean; }
dvec3 env::windAt(dvec3 p) {
  auto s = snapshot();
  return fieldAt(*s, p, true).wind + sourcesAt(*s, p);
}
float env::temperatureAt(dvec3 p) { return fieldAt(*snapshot(), p, false).temperature; }
float env::humidityAt(dvec3 p) { return fieldAt(*snapshot(), p, false).humidity; }
WeatherType env::weatherAt(dvec3 p, float* intensity) {
  auto s = snapshot();
  Felt r = feltAt(*s, p, fieldAt(*s, p, false));
  if (intensity) *intensity = r.intensity;
  return r.type;
}
void env::addWindSource(dvec3 p, float radius, float speed, float seconds, dvec3 dir) {
  double now = engine().scene.time;
  std::lock_guard<std::mutex> l(g_srcMu);
  if (g_sources.size() > 256) g_sources.erase(g_sources.begin());
  g_sources.push_back({p, dir, std::max(0.1f, radius), speed, now, now + std::max(0.05f, seconds)});
}

env::Sample env::sample(dvec3 p) {
  auto s = snapshot();
  AirField f = fieldAt(*s, p, true);
  Felt r = feltAt(*s, p, f);
  Sample o;
  o.wind = f.wind + sourcesAt(*s, p);
  o.windMean = f.mean;
  o.gustiness = f.gust;
  o.temperature = f.temperature;
  o.humidity = f.humidity;
  o.weather = r.type, o.intensity = r.intensity;
  o.rain = r.rain, o.snow = r.snow, o.storm = r.storm, o.dust = r.dust;
  o.lightning = f.lightning + r.storm * 6;
  o.pressure = f.pressure;
  o.airDensity = f.pressure <= 0 ? 0 : 1.225f * (f.pressure / 1013.0f) * (288.15f / (273.15f + f.temperature));
  o.simulated = f.simulated;
  if (const WorldSnap* w = worldOf(*s, p)) {
    dvec3 l = w->xf.toLocal(p);
    float base = 0.25f + std::max(0.0f, w->c.humidity - 0.3f) * 0.6f;
    o.cloudCover = std::clamp(base + f.cloud, 0.0f, 1.0f);
    if (w->c.force == ForceWeather::Clear) o.cloudCover = 0.05f;
    else if (w->c.force != ForceWeather::Auto) o.cloudCover = std::max(o.cloudCover, 0.7f + 0.3f * w->c.forceIntensity);
    climateTemperature(*w, l, &o.season);
  }
  float wet = 0;
  float sd = accumSnow(*s, p, &wet);
  if (sd >= 0) o.snowDepth = sd, o.wetness = wet;
  else if (const WorldSnap* w = worldOf(*s, p)) o.snowDepth = climaticSnowpack(*w, w->xf.toLocal(p), w->t);
  return o;
}
float env::snowDepthAt(dvec3 p) {
  auto s = snapshot();
  float sd = accumSnow(*s, p, nullptr);
  if (sd >= 0) return sd;
  const WorldSnap* w = worldOf(*s, p);
  return w ? climaticSnowpack(*w, w->xf.toLocal(p), w->t) : 0.0f;
}
float env::wetnessAt(dvec3 p) {
  float wet = 0;
  return accumSnow(*snapshot(), p, &wet) >= 0 ? wet : 0.0f;
}
float env::iceAt(dvec3 p) { return iceOnWater(p); }
float env::gripAt(dvec3 p) {
  auto s = snapshot();
  float wet = 0;
  float sd = accumSnow(*s, p, &wet);
  if (sd < 0) return 1;
  float g = 1;
  if (sd > 0.005f) {   // packed snow ~0.45, deep powder ~0.3; slush (warm) worse
    float t = fieldAt(*s, p, false).temperature;
    float k = smooth01(0.005f, 0.12f, sd);
    float snowGrip = t > 0.5f ? 0.3f : 0.42f - 0.1f * smooth01(0.1f, 0.4f, sd);
    g = glm::mix(1.0f, snowGrip, k);
  }
  g *= 1.0f - 0.15f * smooth01(0.3f, 0.9f, wet);   // wet asphalt / mud
  if (iceOnWater(p) > 0.02f) g = std::min(g, 0.15f);
  return std::clamp(g, 0.1f, 1.0f);
}
double env::time() {
  auto s = snapshot();
  dvec3 c = cameraPos();
  if (const WorldSnap* w = worldOf(*s, c)) return w->t;
  return s->sceneTime;
}

env::Sampler::Sampler() : s_(snapshot()) {}
dvec3 env::Sampler::wind(dvec3 p) const { return fieldAt(*s_, p, true).wind + sourcesAt(*s_, p); }
dvec3 env::Sampler::windMean(dvec3 p) const { return fieldAt(*s_, p, false).mean; }
float env::Sampler::temperature(dvec3 p) const { return fieldAt(*s_, p, false).temperature; }

// ---- commands -----------------------------------------------------------------------------------------------------------
static const char* kWeatherNames[] = {"clear", "rain", "snow", "storm", "dust"};

static dvec3 pointArg(const std::vector<std::string>& a, size_t at) {
  if (a.size() >= at + 3) return dvec3(std::stod(a[at]), std::stod(a[at + 1]), std::stod(a[at + 2]));
  return cameraPos();
}
static json vecJ(dvec3 v) { return json::array({v.x, v.y, v.z}); }

void registerEnvironment() {
  registerClimate();
  registerAccum();
  registerSprings();
  registerFluids();
  engine().addUpdateHook([](double dt) {
    KPROFILE("environment");
    buildSnapshot(dt);
  });
  engine().addShutdownHook([] { windGpuShutdown(); });
  registerCommand("env.at", "env.at [x y z]: wind (m/s), temperature (°C), humidity, weather, clouds, snow, grip at a point (default: the camera)", [](auto& a) {
    dvec3 p = pointArg(a, 1);
    env::Sample o = env::sample(p);
    auto s = snapshot();
    AirField f = fieldAt(*s, p, false);
    const WorldSnap* w = worldOf(*s, p);
    dvec3 E(1, 0, 0), N(0, 0, 1), U(0, 1, 0);
    double ground = 0;
    if (w) {
      dvec3 l = w->xf.toLocal(p);
      basis(*w, l, E, N, U);
      E = w->xf.rot * E, N = w->xf.rot * N, U = w->xf.rot * U;
      ground = altitudeOf(*w, l) - groundHeight(*w, l);
    }
    double head = std::atan2(glm::dot(o.windMean, N), glm::dot(o.windMean, E));
    return json{{"wind", vecJ(o.wind)}, {"windSpeed", glm::length(o.wind)}, {"windMean", vecJ(o.windMean)}, {"meanSpeed", glm::length(o.windMean)},
                {"heading", glm::degrees(head)}, {"gustiness", o.gustiness}, {"aboveGround", ground},
                {"temperatureC", o.temperature}, {"humidity", o.humidity}, {"weather", kWeatherNames[(int)o.weather]}, {"intensity", o.intensity},
                {"rain", o.rain}, {"snow", o.snow}, {"storm", o.storm}, {"dust", o.dust}, {"clouds", o.cloudCover}, {"lightningPerMin", o.lightning},
                {"pressure", o.pressure}, {"airDensity", o.airDensity}, {"season", o.season}, {"snowDepth", o.snowDepth}, {"wetness", o.wetness},
                {"grip", env::gripAt(p)}, {"ice", env::iceAt(p)}, {"simulated", o.simulated}, {"zoneShare", f.zoneWeight},
                {"world", w ? w->entity : 0}, {"weatherTime", w ? w->t : s->sceneTime}, {"sources", s->sources.size()}};
  });
  registerCommand("env.gust", "env.gust <radius> <speed> [seconds] [x y z]: a local wind source (a blast, a downwash) at the camera or a point", [](auto& a) {
    if (a.size() < 3) return json{{"error", "env.gust <radius> <speed> [seconds] [x y z]"}};
    dvec3 p = a.size() >= 7 ? dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6])) : cameraPos();
    env::addWindSource(p, std::stof(a[1]), std::stof(a[2]), a.size() > 3 ? std::stof(a[3]) : 1.0f);
    return json{{"ok", true}};
  });
  registerCommand("env.probe", "env.probe [n] [spacing m] [height m]: an n x n grid of wind samples round the camera, along the ground (east/north components)", [](auto& a) {
    int n = a.size() > 1 ? std::clamp(std::stoi(a[1]), 1, 33) : 9;
    double sp = a.size() > 2 ? std::stod(a[2]) : 20;
    double hgt = a.size() > 3 ? std::stod(a[3]) : 2;
    auto s = snapshot();
    dvec3 c = cameraPos();
    const WorldSnap* w = worldOf(*s, c);
    if (!w) return json{{"error", "no world here"}};
    dvec3 cl = w->xf.toLocal(c), E, N, U;
    basis(*w, cl, E, N, U);
    json rows = json::array();
    double t0 = nowSeconds();
    float lo = 1e9f, hi = 0;
    for (int j = 0; j < n; j++) {
      json row = json::array();
      for (int i = 0; i < n; i++) {
        dvec3 l = cl + E * ((i - (n - 1) * 0.5) * sp) + N * ((j - (n - 1) * 0.5) * sp);
        dvec3 up = w->flat ? dvec3(0, 1, 0) : glm::normalize(l);
        double alt = altitudeOf(*w, l);
        l += up * ((double)groundHeight(*w, l) + hgt - alt);
        dvec3 v = fieldAt(*s, w->xf.toWorld(l), false).mean;
        dvec3 vl = glm::inverse(w->xf.rot) * v;
        float spd = (float)glm::length(v);
        lo = std::min(lo, spd), hi = std::max(hi, spd);
        row.push_back(json::array({std::round(glm::dot(vl, E) * 10) / 10, std::round(glm::dot(vl, N) * 10) / 10}));
      }
      rows.push_back(row);
    }
    return json{{"rows (south to north, west to east: [east, north] m/s)", rows}, {"min", lo}, {"max", hi},
                {"usPerSample", (nowSeconds() - t0) * 1e6 / (n * n)}};
  });
  registerCommand("env.gpucheck", "env.gpucheck [points] [spread m]: the wind shaders see (env_wind.glsl, read back) against env::windAt round the camera", [](auto& a) {
    return windGpuCheck(a.size() > 1 ? std::clamp(std::stoi(a[1]), 1, 4096) : 256, a.size() > 2 ? std::stod(a[2]) : 80.0);
  });
  registerCommand("env.stats", "env.stats: worlds, weather systems, wind maps and ground-cover maps the environment keeps", [](auto&) {
    auto s = snapshot();
    json ws = json::array();
    for (auto& w : s->worlds)
      ws.push_back({{"entity", w.entity}, {"flat", w.flat}, {"air", w.air}, {"simulate", w.c.simulate}, {"systems", w.systems.size()},
                    {"maps", w.maps.size()}, {"accum", w.accum.size()}, {"weatherTime", w.t}, {"declinationDeg", glm::degrees(w.declination)},
                    {"yearPhase", w.yearPhase}, {"systemSize", w.c.size}, {"steer", {w.steer.x, w.steer.y}}, {"omega", w.omega}});
    // cost of one query
    dvec3 c = cameraPos();
    double t0 = nowSeconds();
    dvec3 acc(0);
    for (int i = 0; i < 2000; i++) acc += env::windAt(c + dvec3(i * 0.37, 0, i * 0.11));
    double us = (nowSeconds() - t0) * 1e6 / 2000;
    return json{{"worlds", ws}, {"zones", s->zones.size()}, {"sources", s->sources.size()}, {"usPerWindAt", us}, {"frameMs", g_buildMs},
                {"fluids", fluidStats()}, {"wind", windStats()}, {"accum", accumStats()}};
  });
}

}  // namespace kosmos
