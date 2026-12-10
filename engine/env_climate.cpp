// env_climate.cpp: climate per world and the moving weather systems (environment.h), the Climate component, the
// Weather panel and the env.weather / env.forecast / env.timelapse / env.skip / env.systems commands.
//
// Climate: temperature by latitude (the sun's latitude moves with the seasons: a planet's axial tilt and its place on
// its orbit; flat worlds: Climate::latitude and a year of 8 DayCycle days), altitude (a lapse rate play-scaled so the
// terrain's snow line sits near 0 °C), time of day; humidity from the climate and the sea; prevailing winds (planets:
// trade winds near the equator, westerlies further out; flat worlds: Climate::windHeading) that veer slowly.
//
// Weather systems are a pure function of (world seed, weather clock), so every machine computes the same ones:
//  - flat worlds: a grid that moves with the steering wind aloft; each cell, each epoch, may hold one system;
//  - planets: a few slots per planet; each slot, each epoch, may hold one system somewhere on the globe; all of them
//    turn with the steering flow about the spin axis (as the clouds do).
// Kinds: Front (a long rain band with a gust front ahead and cold air behind, storms at its leading edge), Low (a
// turning rain area, counter-clockwise in the north), Cell (a short-lived thunderstorm with a cold outflow), High (clear,
// calm, turning the other way). Each forms, matures and dies over its life.
#include <algorithm>

#include "env_internal.h"
#include "imgui.h"
#include "vfx_internal.h"
#include "world_render.h"

namespace kosmos {
namespace envi {

static const char* kKindNames[] = {"front", "low", "cell", "high"};
static const char* kForceNames[] = {"auto", "clear", "rain", "snow", "storm", "dust"};

// ---- the climate ------------------------------------------------------------------------------------------------------
static Climate* findClimate(const Scene& sc, const Entity* e) {
  if (!e) return nullptr;
  if (Climate* c = e->get<Climate>()) return c;
  for (u32 ch : e->children)
    if (const Entity* ce = sc.get(ch))
      if (Climate* c = ce->get<Climate>()) return c;
  return nullptr;
}

Climate* climateOf(Scene& sc, u32 worldEntity, bool create) {
  Entity* e = sc.get(worldEntity);
  if (!e) return nullptr;
  if (Climate* c = findClimate(sc, e)) return c;
  return create ? sc.add<Climate>(e) : nullptr;
}

ClimateP resolveClimate(const Scene& sc, const Entity* we, const Terrain* t, bool flat, double radius) {
  ClimateP p;
  const Climate* c = findClimate(sc, we);
  p.authored = c != nullptr;
  u64 tseed = t ? t->p.seed : (u64)we->id * 7919;
  p.seed = hashCombine(tseed, c && c->seed ? c->seed : 0x5eed);   // adding a Climate (seed 0) keeps the same weather
  if (c) {
    p.simulate = c->simulate;
    p.temperature = c->temperature, p.latitude = std::clamp(c->latitude, -89.0f, 89.0f), p.seasonSwing = c->seasonSwing;
    p.humidity = c->humidity, p.windSpeed = c->windSpeed, p.heading = c->windHeading;
    p.gustiness = c->gustiness, p.storminess = c->storminess, p.shelter = c->shelter;
    p.force = c->force, p.forceIntensity = c->forceIntensity, p.timeOffset = c->timeOffset;
  } else {
    // no Climate component: the legacy foliage wind (Scatter panel / scatter.wind) is the prevailing wind
    const WindSettings& ws = windSettings();
    p.heading = ws.angle;
    p.windSpeed = ws.strength * 4.0f;
    p.gustiness = std::clamp(0.2f + ws.gust * 0.3f, 0.0f, 1.0f);
    p.storminess = 0.45f;
  }
  p.size = c && c->systemSize > 0 ? c->systemSize : flat ? 2500.0f : (float)std::max(300.0, radius * 0.3);
  float snowLine = t ? std::max(t->p.snowLine, 40.0f) : 400.0f;
  p.lapse = std::clamp((p.temperature + 2.0f) / snowLine, 0.0065f, 0.15f);
  // the year
  p.yearLength = c && c->yearLength > 0 ? c->yearLength : 0;
  if (p.yearLength <= 0) {
    if (const Body* b = we->get<Body>()) {
      const Entity* par = sc.get(we->parent);
      const Body* pb = par ? par->get<Body>() : nullptr;
      if (pb && pb->kind != BodyKind::Star) {   // a moon: its planet's year
        const Entity* gp = sc.get(par->parent);
        const Body* gb = gp ? gp->get<Body>() : nullptr;
        if (gb) p.yearLength = pb->orbit.period(gb->mu);
      } else if (pb) p.yearLength = b->orbit.period(pb->mu);
    } else {
      for (auto& [id, e] : sc.entities())
        if (const DayCycle* d = e->get<DayCycle>()) { p.yearLength = d->dayLength * 28; break; }   // four seasons of seven days
    }
    if (!(p.yearLength > 60)) p.yearLength = 4 * 3600;
  }
  return p;
}

// seasons, the sun, the systems near the viewers
void prepareWorld(const Scene& sc, WorldSnap& w, const std::vector<dvec3>& viewersLocal) {
  const ClimateP& c = w.c;
  double t = w.t;
  w.yearPhase = (float)std::fmod(t / c.yearLength + hash01(hashCombine(c.seed, 11)) + 10.0, 1.0);
  double tilt = 0.41;
  if (const Entity* e = sc.get(w.entity))
    if (const Body* b = e->get<Body>()) tilt = b->spin.tilt;
  tilt *= c.seasonSwing;
  w.declination = (float)std::asin(std::clamp(std::sin(tilt) * std::sin(TAU * w.yearPhase), -1.0, 1.0));
  // the nearest star
  double best = 1e300;
  for (auto& [id, e] : sc.entities())
    if (e->get<Star>() && e->enabled) {
      dvec3 sp = sc.world(e.get()).pos;
      double d = glm::distance(sp, w.xf.pos);
      if (d < best && d > 1e-3) best = d, w.sunL = glm::normalize(glm::inverse(w.xf.rot) * (sp - w.xf.pos)), w.hasSun = true;
    }
  // the steering flow aloft (systems and clouds drift with it)
  float steer = std::max(3.0f, c.windSpeed * 1.4f);
  if (w.flat) w.steer = vec2(std::cos(c.heading), std::sin(c.heading)) * steer;
  else w.omega = w.radius > 1 ? steer / w.radius : 0.0;
  if (!c.simulate || !w.air) return;   // no air, no weather
  if (w.flat) {
    double reach = c.size * 7.0;
    for (dvec3 v : viewersLocal) {
      std::vector<WSystem> got;
      systemsNear(w, v, t, got, reach);
      for (auto& s : got)
        if (std::none_of(w.systems.begin(), w.systems.end(), [&](const WSystem& x) { return x.id == s.id; })) w.systems.push_back(s);
      w.sysLo = glm::min(w.sysLo, vec2((float)(v.x - reach * 0.6), (float)(v.z - reach * 0.6)));
      w.sysHi = glm::max(w.sysHi, vec2((float)(v.x + reach * 0.6), (float)(v.z + reach * 0.6)));
    }
  } else systemsNear(w, dvec3(0), t, w.systems, 1e30);
}

// ---- the systems (pure functions of seed and time) --------------------------------------------------------------------
static float lifeCurve(float a) { return smooth01(0.0f, 0.22f, a) * (1.0f - smooth01(0.62f, 1.0f, a)); }

static bool makeSystem(const ClimateP& c, u64 h, double t, double E, WSystem& s, double base) {
  Rng r(h);
  if (r.uniform() > 0.12 + 0.75 * c.storminess) return false;
  double u = r.uniform();
  s.kind = u < 0.28 ? SysKind::Front : u < 0.53 ? SysKind::Low : u < 0.8 ? SysKind::Cell : SysKind::High;
  s.born = base + r.uniform() * E;
  s.dur = E * (s.kind == SysKind::Cell ? 0.35 + 0.35 * r.uniform() : 0.9 + 1.1 * r.uniform());
  if (t < s.born || t > s.born + s.dur) return false;
  s.age = (float)((t - s.born) / s.dur);
  s.life = lifeCurve(s.age);
  float scale[] = {1.3f, 1.0f, 0.28f, 1.7f};
  s.r = c.size * (0.7 + 0.6 * r.uniform()) * scale[(int)s.kind];
  s.strength = (float)(0.35 + 0.65 * r.uniform());
  s.id = h;
  s.spin = c.latitude >= 0 ? 1.0f : -1.0f;
  return true;
}

static double epochOf(const WorldSnap& w) {
  float sp = w.flat ? glm::length(w.steer) : (float)(w.omega * w.radius);
  return std::clamp(2.2 * w.c.size / std::max(sp, 2.0f), 600.0, 5400.0);
}

void systemsNear(const WorldSnap& w, dvec3 l, double t, std::vector<WSystem>& out, double reach) {
  const ClimateP& c = w.c;
  double E = epochOf(w);
  if (w.flat) {
    double G = 2.2 * c.size;
    dvec2 V(w.steer.x, w.steer.y);
    dvec2 q = dvec2(l.x, l.z) - V * t;
    i64 ci = (i64)std::floor(q.x / G), cj = (i64)std::floor(q.y / G);
    int R = (int)std::ceil(reach / G) + 1;
    R = std::min(R, 6);
    i64 k0 = (i64)std::floor(t / E);
    for (int dj = -R; dj <= R; dj++)
      for (int di = -R; di <= R; di++)
        for (i64 k = k0 - 2; k <= k0; k++) {
          u64 h = hashCombine(hashCombine(hashCombine(c.seed, (u64)(ci + di)), (u64)(cj + dj)), (u64)k);
          WSystem s;
          if (!makeSystem(c, h, t, E, s, (double)k * E)) continue;
          Rng r(h ^ 0xC0FFEE);
          dvec2 q0((ci + di + r.uniform()) * G, (cj + dj + r.uniform()) * G);
          dvec2 own = dvec2(r.uniform() - 0.5, r.uniform() - 0.5) * (0.25 * glm::length(V));
          if (s.kind == SysKind::Cell) own *= 2.0;
          dvec2 pos = q0 + V * t + own * (t - s.born);
          if (glm::distance(pos, dvec2(l.x, l.z)) > reach + s.r * 2.5) continue;
          s.c = dvec3(pos.x, 0, pos.y);
          dvec2 dv = V + own;
          double dl = glm::length(dv);
          s.drift = dl > 1e-6 ? vec2(dv / dl) : vec2(1, 0);
          out.push_back(s);
        }
  } else {
    double area = 4 * PI * w.radius * w.radius;
    int S = std::clamp((int)std::round(area / (PI * c.size * c.size * 3.0)), 6, 40);
    for (int sl = 0; sl < S; sl++) {
      u64 hs = hashCombine(c.seed, 1000 + sl);
      double off = hash01(hs) * E;
      i64 k0 = (i64)std::floor((t - off) / E);
      for (i64 k = k0 - 2; k <= k0; k++) {
        u64 h = hashCombine(hs, (u64)k);
        WSystem s;
        if (!makeSystem(c, h, t, E, s, off + (double)k * E)) continue;
        Rng r(h ^ 0xC0FFEE);
        double y = std::sin(std::asin(r.uniform() * 2 - 1) * 0.85), az = r.uniform() * TAU;
        double rr = std::sqrt(std::max(0.0, 1 - y * y));
        dvec3 c0(rr * std::cos(az), y, rr * std::sin(az));
        dquat turn = glm::angleAxis(std::fmod(w.omega * t, TAU), dvec3(0, 1, 0));
        s.c = (turn * c0) * w.radius;
        s.spin = y >= 0 ? 1.0f : -1.0f;
        s.drift = vec2(w.omega >= 0 ? 1 : -1, 0);
        if (reach < 1e29 && glm::distance(s.c, glm::normalize(l) * w.radius) > reach + s.r * 2.5) continue;
        out.push_back(s);
      }
    }
  }
}

// the offset from a system's centre to a point, in (east, north) metres at the point
static bool offsetTo(const WorldSnap& w, const WSystem& s, dvec3 l, const dvec3& E, const dvec3& N, vec2& d2, vec2& drift) {
  if (w.flat) {
    d2 = vec2((float)(l.x - s.c.x), (float)(l.z - s.c.z));
    drift = s.drift;
    return true;
  }
  dvec3 pn = glm::normalize(l), cn = glm::normalize(s.c);
  double cs = std::clamp(glm::dot(pn, cn), -1.0, 1.0);
  double ang = std::acos(cs);
  if (ang * w.radius > s.r * 4) return false;
  dvec3 away = pn * cs - cn;   // tangent at p, pointing away from the centre
  double al = glm::length(away);
  dvec3 off = al > 1e-12 ? away / al * (ang * w.radius) : dvec3(0);
  d2 = vec2((float)glm::dot(off, E), (float)glm::dot(off, N));
  drift = s.drift;
  return true;
}

Air airAt(const WorldSnap& w, dvec3 l, const std::vector<WSystem>* list) {
  Air a;
  const ClimateP& c = w.c;
  if (c.force != ForceWeather::Auto) {   // the panel's force: one weather everywhere (the field reads c.force too)
    if (c.force == ForceWeather::Storm) a.wind = prevailing(w, l) * 0.8f, a.gust = 0.4f, a.lightning = 8 * c.forceIntensity;
    a.cloud = c.force == ForceWeather::Clear ? -1.0f : 0.9f;
    return a;
  }
  std::vector<WSystem> local;
  if (!list) {
    bool inside = !w.systems.empty() || !w.flat;
    if (w.flat) inside = l.x > w.sysLo.x && l.x < w.sysHi.x && l.z > w.sysLo.y && l.z < w.sysHi.y;
    if (inside) list = &w.systems;
    else {
      systemsNear(w, l, w.t, local, c.size * 3.0);
      list = &local;
    }
  }
  dvec3 E, N, U;
  basis(w, l, E, N, U);
  for (const WSystem& s : *list) {
    vec2 d2, drift;
    if (!offsetTo(w, s, l, E, N, d2, drift)) continue;
    float dist = glm::length(d2), r = (float)s.r;
    if (dist > r * 4.5f) continue;
    float q = dist / r, k = s.strength * s.life;
    vec2 rd = dist > 1e-3f ? d2 / dist : vec2(1, 0);
    vec2 t2(-rd.y, rd.x);   // counter-clockwise on the map
    vec2 perp(-drift.y, drift.x);
    switch (s.kind) {
      case SysKind::Front: {
        float u = glm::dot(d2, drift) / (0.32f * r), v = glm::dot(d2, perp) / (1.5f * r);
        float band = 1 - smooth01(0.55f, 1.0f, std::sqrt(u * u + v * v));
        float lead = smooth01(-0.1f, 0.6f, u);
        a.rain += k * band * (0.55f + 0.45f * smooth01(-0.6f, 0.5f, u));
        a.storm += k * band * lead * (s.strength > 0.55f ? 1.0f : 0.45f);
        float gf = std::exp(-std::pow((u - 1.25f) / 0.45f, 2.0f)) * (1 - smooth01(0.7f, 1.05f, std::abs(v)));
        a.wind += drift * (5 + 9 * s.strength) * s.life * gf;
        a.gust += 0.45f * gf * s.life;
        float cold = smooth01(0.4f, -1.2f, u) * (1 - smooth01(0.8f, 1.1f, std::abs(v)));
        a.temp -= 6 * s.strength * s.life * cold;
        a.wind += drift * (2.5f * s.strength * s.life * cold);
        a.pressure -= 6 * k * band;
        float shield = 1 - smooth01(0.6f, 1.0f, std::sqrt(std::pow((u - 1.5f) / 2.6f, 2.0f) + v * v));
        a.cloud += 0.95f * s.life * std::max(shield, band);
        if (s.strength > 0.55f) a.lightning += 4 * k * band * lead;
        break;
      }
      case SysKind::Low: {
        float prof = q < 0.3f ? q / 0.3f : std::pow(0.3f / q, 0.6f);
        float fade = 1 - smooth01(1.6f, 2.6f, q);
        float vmax = 5 + 10 * s.strength;
        a.wind += (t2 * (s.spin * 0.9f) - rd * 0.3f) * vmax * prof * fade * s.life;
        float band = 0.75f + 0.25f * std::sin(3 * std::atan2(rd.y, rd.x) * s.spin + 5 * q);
        a.rain += k * (1 - smooth01(0.25f, 0.95f, q)) * band;
        if (s.strength > 0.7f) a.storm += 0.3f * k * (1 - smooth01(0.2f, 0.7f, q));
        a.cloud += s.life * (1 - smooth01(0.6f, 1.4f, q));
        a.pressure -= (8 + 14 * s.strength) * s.life * std::exp(-q * q * 1.5f);
        a.gust += 0.2f * s.life * (1 - smooth01(0.5f, 1.5f, q));
        break;
      }
      case SysKind::Cell: {
        float core = 1 - smooth01(0.15f, 1.0f, q);
        float mature = smooth01(0.15f, 0.4f, s.age) * (1 - smooth01(0.75f, 1.0f, s.age));
        a.rain += k * core;
        a.storm += k * core;
        float of = std::exp(-std::pow((q - 0.9f) / 0.5f, 2.0f)) * mature;
        a.wind += rd * (4 + 10 * s.strength) * of;
        a.gust += 0.6f * of;
        a.temp -= 5 * k * core;
        a.cloud += s.life * (1 - smooth01(0.5f, 1.6f, q));
        a.lightning += 10 * k * core + 2 * s.life * (1 - smooth01(1.0f, 4.0f, q));
        a.pressure += 2 * of;
        break;
      }
      case SysKind::High: {
        float sh = 1 - smooth01(0.3f, 1.0f, q);
        float prof = q < 0.5f ? q / 0.5f : std::pow(0.5f / q, 0.8f);
        a.wind += t2 * (-s.spin) * (1.5f + 2 * s.strength) * s.life * prof * (1 - smooth01(1.5f, 2.5f, q));
        a.calm *= 1 - 0.45f * sh * s.life;
        a.cloud -= 0.8f * sh * s.life;
        a.pressure += 12 * s.strength * s.life * sh;
        a.gust -= 0.15f * sh * s.life;
        break;
      }
    }
  }
  a.rain = std::clamp(a.rain, 0.0f, 1.0f);
  a.storm = std::clamp(std::min(a.storm, a.rain), 0.0f, 1.0f);
  a.cloud = std::clamp(a.cloud, -1.0f, 1.0f);
  return a;
}

// ---- climate averages -------------------------------------------------------------------------------------------------
vec2 prevailing(const WorldSnap& w, dvec3 l) {
  const ClimateP& c = w.c;
  float off = (float)(c.seed & 511);
  float tt = (float)std::fmod(w.t, 1024.0 * 2400.0);
  float veer = 0.45f * envNoise(vec3(tt / 2400.0f, off, 3.3f));
  float sp = c.windSpeed * (1.0f + 0.25f * envNoise(vec3(tt / 1500.0f, 7.1f, off)));
  if (w.flat) {
    double h = c.heading + veer;
    return vec2((float)std::cos(h), (float)std::sin(h)) * sp;
  }
  float phi = latitudeOf(w, l);
  float ue = -std::cos(3 * std::abs(phi));
  float vn = std::abs(phi) < glm::radians(60.0f) ? -0.35f * std::sin(6 * phi) : 0.0f;
  vec2 v(ue, vn);
  float cv = std::cos(veer), sv = std::sin(veer);
  return vec2(v.x * cv - v.y * sv, v.x * sv + v.y * cv) * sp;
}

float climateTemperature(const WorldSnap& w, dvec3 l, float* season) {
  const ClimateP& c = w.c;
  float phi = latitudeOf(w, l), dec = w.declination;
  float T;
  if (w.flat) {
    float now = std::pow(std::max(0.0f, std::cos(phi - dec)), 1.3f), mean = std::pow(std::max(0.0f, std::cos(phi)), 1.3f);
    T = c.temperature + 44 * (now - mean);
  } else {
    T = c.temperature - 33.9f + 44 * std::pow(std::max(0.0f, std::cos(phi - dec)), 1.3f);
  }
  dvec3 up = w.flat ? dvec3(0, 1, 0) : glm::normalize(l);
  if (w.hasSun) T += 5.0f * (float)std::clamp(glm::dot(w.sunL, up) * 2.0, -1.0, 1.0);
  double alt = altitudeOf(w, l) - w.seaLevel;
  T -= c.lapse * (float)std::max(0.0, alt);
  if (season) {
    float s = w.yearPhase * 4;
    if (phi < 0) s = std::fmod(s + 2, 4.0f);
    *season = s;
  }
  return T;
}

float baseHumidity(const WorldSnap& w, dvec3 l) {
  double alt = altitudeOf(w, l) - w.seaLevel;
  float h = w.c.humidity + (w.ocean ? 0.08f : -0.05f) - 0.15f * smooth01(30, 300, (float)alt);
  dvec3 up = w.flat ? dvec3(0, 1, 0) : glm::normalize(l);
  if (w.hasSun) h += 0.1f * (float)std::clamp(-glm::dot(w.sunL, up) * 2.0, -1.0, 1.0);   // damper at night
  return std::clamp(h, 0.02f, 1.0f);
}

// ---- clouds -------------------------------------------------------------------------------------------------------------
bool cloudMotion(u32 worldEntity, double& t, vec2& steer, double& omega) {
  auto s = snapshot();
  const WorldSnap* w = worldById(*s, worldEntity);
  if (!w || !w->air || (!w->c.simulate && w->c.force == ForceWeather::Auto)) return false;
  t = w->t, steer = w->steer, omega = w->omega;
  return true;
}

void cloudZones(u32 frame, std::vector<WeatherZone>& out) {
  auto s = snapshot();
  const WorldSnap* w = nullptr;
  for (auto& x : s->worlds)
    if ((x.flat ? 0u : x.entity) == frame) { w = &x; break; }
  if (!w || !w->c.simulate || w->c.force != ForceWeather::Auto || w->systems.empty()) return;
  // the cloud layer's middle (zones are spheres in the shader: put them at the clouds' height)
  const Scene& sc = engine().scene;
  double mid = w->flat ? 2400 : w->radius * 0.05;
  for (auto& [id, e] : sc.entities())
    if (const Clouds* c = e->get<Clouds>(); c && e->enabled && vfxFrameOf(sc, id) == frame) {
      mid = c->altitude + c->thickness * 0.5;
      break;
    }
  dvec3 cam = w->xf.toLocal(cameraPos());
  struct Z { double d; WeatherZone z; };
  std::vector<Z> zs;
  auto add = [&](dvec3 c, vec2 off, double r, double fall, float cover, float storm) {
    dvec3 E, N, U;
    basis(*w, c, E, N, U);
    dvec3 p = c + E * (double)off.x + N * (double)off.y;
    if (w->flat) p.y = mid;
    else p = glm::normalize(p) * (w->radius + mid);
    double d = glm::distance(p, cam) - r;
    zs.push_back({d, WeatherZone{p, (float)r, (float)fall, cover / 0.85f, storm}});
  };
  for (const WSystem& sy : w->systems) {
    float k = sy.strength * sy.life;
    double r = sy.r;
    vec2 perp(-sy.drift.y, sy.drift.x);
    switch (sy.kind) {
      case SysKind::Front:
        for (int i = -1; i <= 1; i++)
          add(sy.c, perp * (float)(i * 0.9 * r) + sy.drift * (float)(0.25 * r), r * 0.5, r * 0.55, 0.95f * sy.life, sy.strength > 0.55f ? k : 0.3f * k);
        break;
      case SysKind::Low: add(sy.c, vec2(0), r * 0.55, r * 0.7, 0.9f * sy.life, 0.35f * k); break;
      case SysKind::Cell: add(sy.c, vec2(0), r * 0.5, r * 0.8, sy.life, k); break;
      case SysKind::High: add(sy.c, vec2(0), r * 0.4, r * 0.8, -0.8f * sy.life, 0); break;
    }
  }
  std::sort(zs.begin(), zs.end(), [](const Z& a, const Z& b) { return a.d < b.d; });
  int room = 8;
  for (auto& z : out)
    if (z.radius > 0) room--;
  for (int i = 0; i < (int)zs.size() && i < room; i++) out.push_back(zs[i].z);
}

// ---- forecasts: the same world at another time --------------------------------------------------------------------------
static std::shared_ptr<Snap> snapAt(const Snap& s, u32 world, double dt) {
  auto o = std::make_shared<Snap>(s);
  for (auto& w : o->worlds) {
    if (w.entity != world) continue;
    w.t += dt;
    const ClimateP& c = w.c;
    w.yearPhase = (float)std::fmod(w.t / c.yearLength + hash01(hashCombine(c.seed, 11)) + 10.0, 1.0);
    double tilt = 0.41;
    if (const Entity* e = engine().scene.get(w.entity))
      if (const Body* b = e->get<Body>()) tilt = b->spin.tilt;
    tilt *= c.seasonSwing;
    w.declination = (float)std::asin(std::clamp(std::sin(tilt) * std::sin(TAU * w.yearPhase), -1.0, 1.0));
    w.systems.clear();
    w.sysLo = vec2(1e30f), w.sysHi = vec2(-1e30f);
  }
  return o;
}

struct Fc { double t; WeatherType type; float intensity, temp, wind, clouds, rain, snow, storm, dust; };
static std::vector<Fc> forecast(dvec3 p, double minutes, double step) {
  std::vector<Fc> out;
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, p);
  if (!w) return out;
  for (double dt = 0; dt <= minutes * 60 + 1e-6; dt += step) {
    auto o = snapAt(*s, w->entity, dt);
    env::Sample smp;
    AirField f = fieldAt(*o, p, false);
    Fc c{w->t + dt, WeatherType::Clear, 0, f.temperature, (float)glm::length(f.mean), 0, f.rain, f.snow, f.storm, f.dust};
    float base = 0.25f + std::max(0.0f, w->c.humidity - 0.3f) * 0.6f;
    c.clouds = std::clamp(base + f.cloud, 0.0f, 1.0f);
    c.intensity = std::max({f.rain, f.snow, f.dust});
    c.type = c.intensity <= 0.01f ? WeatherType::Clear : f.storm >= c.intensity * 0.99f && f.storm > 0.35f ? WeatherType::Storm
           : f.rain >= std::max(f.snow, f.dust) ? WeatherType::Rain : f.snow >= f.dust ? WeatherType::Snow : WeatherType::Dust;
    out.push_back(c);
  }
  return out;
}

// ---- the Weather panel ------------------------------------------------------------------------------------------------
static u32 worldUnderCamera() {
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, cameraPos());
  return w ? w->entity : 0;
}

static const char* kTypeNames[] = {"clear", "rain", "snow", "storm", "dust"};
static ImU32 typeColor(WeatherType t, float a) {
  int al = (int)(std::clamp(a, 0.0f, 1.0f) * 255);
  switch (t) {
    case WeatherType::Rain: return IM_COL32(70, 130, 255, al);
    case WeatherType::Snow: return IM_COL32(230, 235, 255, al);
    case WeatherType::Storm: return IM_COL32(170, 80, 255, al);
    case WeatherType::Dust: return IM_COL32(220, 160, 80, al);
    default: return IM_COL32(255, 220, 90, al / 3);
  }
}

static double g_lapse = 1;   // the panel's time-lapse rate

void drawWeatherPanel() {
  Engine& en = engine();
  Scene& sc = en.scene;
  dvec3 cam = cameraPos();
  env::Sample o = env::sample(cam);
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, cam);
  if (!w) {
    ImGui::TextDisabled("no planet or flat world here (deep space: no weather)");
    return;
  }
  static const char* seasons[] = {"spring", "summer", "autumn", "winter"};
  ImGui::Text("%s %.0f%%   %.1f °C   humidity %.0f%%   clouds %.0f%%", kTypeNames[(int)o.weather], o.intensity * 100, o.temperature,
              o.humidity * 100, o.cloudCover * 100);
  dvec3 E, N, U;
  basis(*w, w->xf.toLocal(cam), E, N, U);
  dvec3 ml = glm::inverse(w->xf.rot) * o.windMean;
  double head = glm::degrees(std::atan2(glm::dot(ml, N), glm::dot(ml, E)));
  ImGui::Text("wind %.1f m/s mean, %.1f now, toward %.0f deg   %.0f hPa   %s (%.2f)", glm::length(o.windMean), glm::length(o.wind), head, o.pressure,
              seasons[(int)o.season % 4], o.season);
  ImGui::Text("ground: snow %.1f cm   wet %.0f%%   grip x%.2f%s", o.snowDepth * 100, o.wetness * 100, env::gripAt(cam),
              o.lightning > 0.5f ? "   lightning nearby" : "");
  ImGui::Separator();
  Climate* c = climateOf(sc, w->entity, false);
  if (!c) {
    ImGui::TextWrapped("This world runs on the default climate (weather %s). Add a Climate component to tune it.",
                       w->c.simulate ? "simulated" : "off");
    if (ImGui::Button("Add Climate to this world")) {
      editorPushUndo("add Climate");
      climateOf(sc, w->entity, true);
    }
  } else {
    bool sim = c->simulate;
    if (ImGui::Checkbox("simulate weather", &sim)) editorPushUndo("weather"), c->simulate = sim;
    ImGui::SameLine();
    ImGui::TextDisabled("(the rest is in the Inspector: Climate)");
    int f = (int)c->force;
    ImGui::SetNextItemWidth(110);
    if (ImGui::Combo("force", &f, kForceNames, 6)) editorPushUndo("force weather"), c->force = (ForceWeather)f;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    float fi = c->forceIntensity;
    if (ImGui::SliderFloat("intensity", &fi, 0, 1)) c->forceIntensity = fi;
    ImGui::SetNextItemWidth(140);
    ImGui::SliderFloat("storminess", &c->storminess, 0, 1);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    ImGui::SliderFloat("wind m/s", &c->windSpeed, 0, 25);
  }
  // time
  ImGui::Text("weather clock %.0f s (offset %+.0f s)   year %.0f%%   %d systems", w->t, w->c.timeOffset, w->yearPhase * 100, (int)w->systems.size());
  for (double r : {1.0, 10.0, 60.0, 300.0}) {
    char b[32];
    snprintf(b, sizeof b, r == 1 ? "real time" : "%gx", r);
    if (ImGui::RadioButton(b, std::abs(sc.timeScale - r) < 1e-6)) sc.timeScale = r, g_lapse = r;
    ImGui::SameLine();
  }
  ImGui::TextDisabled("time-lapse (whole scene)");
  if (c) {
    if (ImGui::SmallButton("-10 min")) c->timeOffset -= 600;
    ImGui::SameLine();
    if (ImGui::SmallButton("+10 min")) c->timeOffset += 600;
    ImGui::SameLine();
    if (ImGui::SmallButton("+1 h")) c->timeOffset += 3600;
    ImGui::SameLine();
    if (ImGui::SmallButton("now")) c->timeOffset = 0;
    ImGui::SameLine();
    ImGui::TextDisabled("weather only");
  }
  // the forecast strip: 2 hours, one cell per minute
  static double lastFc = -1;
  static std::vector<Fc> fc;
  if (nowSeconds() - lastFc > 1.0) fc = forecast(cam, 120, 60), lastFc = nowSeconds();
  if (fc.empty()) return;
  ImGui::Text("forecast here, next 2 h (bars: weather; line: temperature; dots: wind)");
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p0 = ImGui::GetCursorScreenPos();
  float W = std::max(200.0f, ImGui::GetContentRegionAvail().x), H = 90;
  dl->AddRectFilled(p0, ImVec2(p0.x + W, p0.y + H), IM_COL32(20, 24, 32, 255));
  float tmin = 1e9f, tmax = -1e9f, wmax = 1;
  for (auto& x : fc) tmin = std::min(tmin, x.temp), tmax = std::max(tmax, x.temp), wmax = std::max(wmax, x.wind);
  if (tmax - tmin < 4) tmin -= 2, tmax += 2;
  float cw = W / fc.size();
  for (size_t i = 0; i < fc.size(); i++) {
    const Fc& x = fc[i];
    float x0 = p0.x + i * cw;
    dl->AddRectFilled(ImVec2(x0, p0.y + H * (1 - x.clouds) * 0.3f), ImVec2(x0 + cw, p0.y + H * 0.3f), IM_COL32(120, 120, 130, 90));
    if (x.type != WeatherType::Clear) dl->AddRectFilled(ImVec2(x0, p0.y + H - H * 0.7f * x.intensity), ImVec2(x0 + cw - 1, p0.y + H), typeColor(x.type, 0.9f));
    if (i > 0) {
      auto ty = [&](float t) { return p0.y + H - (t - tmin) / (tmax - tmin) * H * 0.9f - 4; };
      dl->AddLine(ImVec2(x0 - cw * 0.5f, ty(fc[i - 1].temp)), ImVec2(x0 + cw * 0.5f, ty(x.temp)), IM_COL32(255, 120, 60, 255), 2);
    }
    dl->AddCircleFilled(ImVec2(x0 + cw * 0.5f, p0.y + H - x.wind / wmax * H * 0.85f), 1.5f, IM_COL32(150, 255, 150, 220));
    if (i % 30 == 0) {
      dl->AddLine(ImVec2(x0, p0.y), ImVec2(x0, p0.y + H), IM_COL32(255, 255, 255, 40));
      char b[16];
      snprintf(b, sizeof b, "+%dm", (int)i);
      dl->AddText(ImVec2(x0 + 2, p0.y + 2), IM_COL32(200, 200, 200, 200), b);
    }
  }
  ImGui::InvisibleButton("forecast", ImVec2(W, H));
  if (ImGui::IsItemHovered()) {
    int i = std::clamp((int)((ImGui::GetMousePos().x - p0.x) / cw), 0, (int)fc.size() - 1);
    const Fc& x = fc[i];
    ImGui::SetTooltip("+%d min: %s %.0f%%, %.1f °C, wind %.1f m/s, clouds %.0f%%%s", i, kTypeNames[(int)x.type], x.intensity * 100, x.temp, x.wind,
                      x.clouds * 100, c ? "\nclick: jump the weather there" : "");
    if (c && ImGui::IsItemClicked()) c->timeOffset += i * 60.0;
  }
  ImGui::Text("%.1f .. %.1f °C, wind up to %.1f m/s", tmin, tmax, wmax);
  // the systems near here
  if (ImGui::TreeNode("weather systems near here")) {
    for (auto& sy : w->systems) {
      dvec3 cl = w->xf.toLocal(cam);
      double d = w->flat ? glm::distance(dvec2(cl.x, cl.z), dvec2(sy.c.x, sy.c.z)) : glm::distance(glm::normalize(cl) * w->radius, sy.c);
      if (d > sy.r * 6) continue;
      ImGui::Text("%-5s  %.1f km away  r %.1f km  strength %.2f  life %.2f (age %.0f%%)", kKindNames[(int)sy.kind], d / 1000, sy.r / 1000,
                  sy.strength, sy.life, sy.age * 100);
    }
    ImGui::TreePop();
  }
}

// ---- registration, commands ------------------------------------------------------------------------------------------
static json fcJson(const std::vector<Fc>& v) {
  json a = json::array();
  for (auto& x : v)
    a.push_back({{"t", x.t}, {"weather", kTypeNames[(int)x.type]}, {"intensity", std::round(x.intensity * 100) / 100},
                 {"tempC", std::round(x.temp * 10) / 10}, {"wind", std::round(x.wind * 10) / 10}, {"clouds", std::round(x.clouds * 100) / 100}});
  return a;
}

void registerClimate() {
  ComponentType t{"Climate", "Environment",
                  "The climate and weather of the world it is on (put it on the planet or the flat terrain): temperature, seasons, "
                  "humidity, prevailing wind, how stormy, and moving weather systems (deterministic from the seed and the clock). "
                  "Worlds with air simulate weather without it; this tunes or forces it. Weather zones still override locally.",
                  {}, [] { return std::make_unique<Climate>(); }};
  t.fields = {KFIELD(Climate, simulate, FieldType::Bool, 0, 0, "moving weather systems (fronts, lows, storms, highs)"),
              KFIELD(Climate, seed, FieldType::U64, 0, 0, "mixed with the terrain's seed"),
              KFIELD(Climate, temperature, FieldType::Float, -80, 80, "°C yearly mean at sea level (planets: at 35° latitude)"),
              KFIELD(Climate, latitude, FieldType::Float, -89, 89, "flat worlds: degrees north (seasons' strength, lows turn this way)"),
              KFIELD(Climate, seasonSwing, FieldType::Float, 0, 3, "x the seasons' strength"),
              KFIELD(Climate, yearLength, FieldType::Double, 0, 1e7, "seconds (0: planets their orbit; flat worlds 28 DayCycle days)"),
              KFIELD(Climate, humidity, FieldType::Float, 0, 1, "0 desert (dust instead of rain) .. 1 wet"),
              KFIELD(Climate, windSpeed, FieldType::Float, 0, 30, "m/s prevailing at 10 m"),
              KFIELD(Climate, windHeading, FieldType::Angle, 0, 360, "flat worlds: where it blows toward (0 = +x east, 90 = +z north)"),
              KFIELD(Climate, gustiness, FieldType::Float, 0, 1),
              KFIELD(Climate, storminess, FieldType::Float, 0, 1, "how often weather systems form"),
              KFIELD(Climate, systemSize, FieldType::Float, 0, 50000, "m radius of a typical system (0 = auto)"),
              KFIELD(Climate, shelter, FieldType::Float, 0, 2, "how much hills, cliffs and buildings shelter and channel the wind"),
              enumField(KFIELD(Climate, force, FieldType::Enum), {"Auto", "Clear", "Rain", "Snow", "Storm", "Dust"}),
              KFIELD(Climate, forceIntensity, FieldType::Float, 0, 1),
              KFIELD(Climate, timeOffset, FieldType::Double, -1e7, 1e7, "seconds added to the weather clock")};
  registerComponentType(t);
  editorAddPanel("Weather", drawWeatherPanel, "Rendering");

  registerCommand("env.weather", "env.weather <auto|clear|rain|snow|storm|dust> [intensity]: force the weather of the camera's world (Climate.force)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "env.weather <auto|clear|rain|snow|storm|dust> [intensity]"}};
    int k = -1;
    for (int i = 0; i < 6; i++)
      if (a[1] == kForceNames[i]) k = i;
    if (k < 0) return json{{"error", "unknown weather " + a[1]}};
    Climate* c = climateOf(engine().scene, worldUnderCamera(), true);
    if (!c) return json{{"error", "no world here"}};
    c->force = (ForceWeather)k;
    if (a.size() > 2) c->forceIntensity = std::clamp(std::stof(a[2]), 0.0f, 1.0f);
    return json{{"ok", true}, {"force", kForceNames[k]}, {"intensity", c->forceIntensity}};
  });
  registerCommand("env.forecast", "env.forecast [minutes] [step s] [x y z]: the weather coming to a point (deterministic: what will happen)", [](auto& a) {
    double minutes = a.size() > 1 ? std::stod(a[1]) : 60, step = a.size() > 2 ? std::max(5.0, std::stod(a[2])) : 120;
    dvec3 p = a.size() >= 6 ? dvec3(std::stod(a[3]), std::stod(a[4]), std::stod(a[5])) : cameraPos();
    return json{{"forecast", fcJson(forecast(p, std::min(minutes, 24 * 60.0), step))}};
  });
  registerCommand("env.timelapse", "env.timelapse <rate>: scene time runs this many times faster (weather, sun, orbits; 1 = real time)", [](auto& a) {
    if (a.size() < 2) return json{{"timeScale", engine().scene.timeScale}};
    engine().scene.timeScale = std::clamp(std::stod(a[1]), 0.0, 10000.0);
    return json{{"timeScale", engine().scene.timeScale}};
  });
  registerCommand("env.skip", "env.skip <seconds>: move the camera's world's weather clock (Climate.timeOffset); 'env.skip now' resets", [](auto& a) {
    Climate* c = climateOf(engine().scene, worldUnderCamera(), true);
    if (!c) return json{{"error", "no world here"}};
    if (a.size() > 1 && a[1] == "now") c->timeOffset = 0;
    else if (a.size() > 1) c->timeOffset += std::stod(a[1]);
    return json{{"timeOffset", c->timeOffset}};
  });
  registerCommand("env.climate", "env.climate [on|off]: the climate of the camera's world (adds a Climate component when changed)", [](auto& a) {
    auto s = snapshot();
    const WorldSnap* w = worldOf(*s, cameraPos());
    if (!w) return json{{"error", "no world here"}};
    if (a.size() > 1) {
      Climate* c = climateOf(engine().scene, w->entity, true);
      c->simulate = a[1] == "on";
    }
    const ClimateP& c = w->c;
    return json{{"world", w->entity}, {"authored", c.authored}, {"simulate", c.simulate}, {"temperature", c.temperature}, {"humidity", c.humidity},
                {"windSpeed", c.windSpeed}, {"headingDeg", glm::degrees(c.heading)}, {"storminess", c.storminess}, {"systemSize", c.size},
                {"yearLength", c.yearLength}, {"lapsePerKm", c.lapse * 1000}, {"declinationDeg", glm::degrees(w->declination)}};
  });
  registerCommand("env.systems", "env.systems [range km]: weather systems near the camera (kind, distance, radius, strength, life)", [](auto& a) {
    auto s = snapshot();
    dvec3 cam = cameraPos();
    const WorldSnap* w = worldOf(*s, cam);
    if (!w) return json{{"error", "no world here"}};
    double range = a.size() > 1 ? std::stod(a[1]) * 1000 : 1e30;
    dvec3 cl = w->xf.toLocal(cam);
    dvec3 E, N, U;
    basis(*w, cl, E, N, U);
    json v = json::array();
    for (auto& sy : w->systems) {
      vec2 d2, dr;
      if (!offsetTo(*w, sy, cl, E, N, d2, dr) && !w->flat) continue;
      double d = glm::length(d2);
      if (d > range) continue;
      v.push_back({{"kind", kKindNames[(int)sy.kind]}, {"distanceKm", d / 1000}, {"bearingDeg", glm::degrees(std::atan2(-d2.y, -d2.x))},
                   {"radiusKm", sy.r / 1000}, {"strength", sy.strength}, {"life", sy.life}, {"age", sy.age}, {"id", sy.id}});
    }
    std::sort(v.begin(), v.end(), [](const json& x, const json& y) { return x["distanceKm"].get<double>() < y["distanceKm"].get<double>(); });
    return json{{"systems", v}, {"weatherTime", w->t}};
  });
}

}  // namespace envi
}  // namespace kosmos
