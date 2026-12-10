// env_accum.cpp: what the weather leaves on the ground (environment.h): snow that builds up and melts, wet ground and
// puddles that dry, ice on still water below 0 °C, and the grip all of that leaves tyres and feet.
//
// Round every viewer a 192 x 192 map of 0.5 m cells (96 m, the size of the rain's roof map) keeps snow depth and
// wetness. A new map starts from the climate's snowpack (the snow the last hours of the deterministic weather left,
// so every machine starts from the same) and then integrates the weather felt (simulation and authored zones): snow
// sticks less on steep ground and drifts deeper in the lee (the wind map), melts above 0 °C and faster in rain; rain
// wets, sun, warmth and wind dry, puddles gather in hollows. Feet and wheels press tracks into the snow. Surface
// shaders draw it (shaders/env_accum.glsl, vfx_surface.glsl); physics asks gripAt through Physics::groundGrip.
// Ice: WaterVolumes and the sea near players freeze over below 0 °C into a static slab you can stand on.
#include <glm/gtx/quaternion.hpp>

#include <algorithm>

#include "env_internal.h"
#include "kits.h"
#include "physics_components.h"
#include "render_impl.h"
#include "world_render.h"

namespace kosmos {
namespace envi {

namespace {
constexpr int AN = 192;
constexpr double ACELL = 0.5;
constexpr float SNOW_RATE = 0.02f / 60.0f;   // m/s of snow at intensity 1 (2 cm a minute: play-scaled)
constexpr float MELT_RATE = 0.012f / 60.0f;  // m/s per °C above 0

struct Live {
  u32 world = 0;
  dvec3 o{0}, E{1, 0, 0}, N{0, 0, 1}, U{0, 1, 0};   // centre, frame-local
  std::vector<float> snow, wet;                     // snow: m of fresh snow it would be (pressing changes the depth, not this)
  std::vector<u8> stick, lee, hollow, exposed;      // 0..255: snow sticks, lee drifts, puddles, open sky
  std::vector<u8> press;                            // 0..255: pressed by feet and wheels (depth x 1 - 0.7 press)
  bool terrainReady = false, building = false;
  double lastUsed = 0, lastPub = -1;
  int expCursor = 0;
  std::shared_ptr<const AccumMap> pub;
  GLuint tex = 0;
  bool texDirty = true;
};
struct IceState {
  float thickness = 0;
  BodyId body = NO_BODY;
  u32 physGen = 0;
  dvec3 at{0};
  u32 mesh = 0;
  float meshI = -1;
  vec3 meshSize{0};
  WorldXf xf;
  vec3 half{0};
};
struct AState {
  std::vector<std::unique_ptr<Live>> maps;
  std::mutex mu;
  struct Done { Live* map; std::vector<u8> stick, lee, hollow; };
  std::vector<Done> done;
  double lastScene = -1;
  std::unordered_map<u32, IceState> ice;   // WaterVolume entity (or world entity | 0x80000000 for its sea)
  std::mutex iceMu;
  std::unordered_map<u32, float> iceRead;  // what other threads see
  float lastSnowRate = 0, lastMelt = 0, lastRain = 0, lastT = 0;
};
AState& A() {
  static AState s;
  return s;
}
}  // namespace

struct AccumMap {
  u32 world = 0;
  dvec3 o{0}, E{1, 0, 0}, N{0, 0, 1};
  std::vector<float> snow, wet;
  bool sample(dvec3 l, float& s, float& w) const {
    dvec3 d = l - o;
    double x = glm::dot(d, E) / ACELL + AN * 0.5 - 0.5, y = glm::dot(d, N) / ACELL + AN * 0.5 - 0.5;
    if (x < 0 || y < 0 || x > AN - 1.001 || y > AN - 1.001) return false;
    int i = (int)x, j = (int)y;
    float fx = (float)(x - i), fy = (float)(y - j);
    auto L = [&](const std::vector<float>& v) {
      return glm::mix(glm::mix(v[j * AN + i], v[j * AN + i + 1], fx), glm::mix(v[(j + 1) * AN + i], v[(j + 1) * AN + i + 1], fx), fy);
    };
    s = L(snow), w = L(wet);
    return true;
  }
};

// the felt precipitation (zones + simulation) at a world point
static void feltNow(const Snap& s, dvec3 p, float& rain, float& snow, float& T, float& wind) {
  AirField f = fieldAt(s, p, false);
  float ch[4] = {f.rain, f.snow, f.storm, f.dust};
  const WorldSnap* w = worldOf(s, p);
  u32 vframe = w ? (w->flat ? 0 : w->entity) : 0;
  float zsum = 0, zr = 0, zs = 0;
  for (const ZoneSnap& z : s.zones) {
    if (z.frame != vframe) continue;
    float wt = z.radius > 0 ? 1.0f - glm::smoothstep(z.radius, z.radius + std::max(z.falloff, 1.0f), (float)glm::distance(z.pos, p)) : 1.0f;
    if (wt <= 0) continue;
    zsum += wt;
    if (z.type == WeatherType::Rain || z.type == WeatherType::Storm) zr = std::max(zr, z.intensity * wt);
    if (z.type == WeatherType::Snow) zs = std::max(zs, z.intensity * wt);
  }
  float k = 1 - std::min(1.0f, zsum);
  rain = std::max(zr, ch[0] * k);
  snow = std::max(zs, ch[1] * k);
  T = f.temperature;
  if (zs > 0.05f) T = std::min(T, -2.0f - 6.0f * zs);   // an authored snow zone is cold
  wind = (float)glm::length(f.mean);
}

// the snow the last hours of weather left at a point (deterministic: the weather is a function of time)
float climaticSnowpack(const WorldSnap& w, dvec3 l, double t) {
  static std::mutex mu;
  static std::unordered_map<u64, float> cache;
  u64 key = hashCombine(hashCombine(w.entity, (u64)(i64)std::floor(t / 60)), hashCombine((u64)(i64)std::floor(l.x / 100), hashCombine((u64)(i64)std::floor(l.y / 100), (u64)(i64)std::floor(l.z / 100))));
  {
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
  }
  if (!w.air) return 0;
  float depth = 0;
  const double step = 300;
  WorldSnap ws = w;
  ws.maps.clear(), ws.accum.clear();
  for (int i = 36; i >= 1; i--) {
    double ti = t - i * step;
    ws.t = ti;
    ws.yearPhase = (float)std::fmod(ti / w.c.yearLength + hash01(hashCombine(w.c.seed, 11)) + 10.0, 1.0);
    ws.declination = w.declination;   // a few hours: the season barely moves
    ws.systems.clear();
    if (w.c.simulate) systemsNear(ws, l, ti, ws.systems, w.c.size * 3.0);
    ws.sysLo = vec2(-1e30f), ws.sysHi = vec2(1e30f);
    Air a = (w.c.simulate || w.c.force != ForceWeather::Auto) ? airAt(ws, l, &ws.systems) : Air{};
    float T = climateTemperature(ws, l) + a.temp;
    float P = std::clamp(a.rain, 0.0f, 1.0f) * smooth01(0.12f, 0.3f, w.c.humidity);
    if (w.c.force == ForceWeather::Snow) P = w.c.forceIntensity, T = std::min(T, -2.0f);
    else if (w.c.force != ForceWeather::Auto) P = 0;
    float snowFrac = 1.0f - smooth01(-0.8f, 1.2f, T);
    depth += P * snowFrac * SNOW_RATE * (float)step;
    depth -= std::max(0.0f, T) * MELT_RATE * (float)step * (1 + P * (1 - snowFrac));
    depth = std::clamp(depth, 0.0f, 2.0f);
  }
  std::lock_guard<std::mutex> lk(mu);
  if (cache.size() > 4096) cache.clear();
  cache[key] = depth;
  return depth;
}

// terrain-dependent factors of a map (a job): slope, lee, hollows
static void terrainFactors(const Live& m, const TerrainField& f, bool flat, double radius, const WindMap* wm, vec2 windDir,
                           std::vector<u8>& stick, std::vector<u8>& lee, std::vector<u8>& hollow) {
  std::vector<float> h((size_t)AN * AN, 0);
  double half = AN * 0.5 - 0.5;
  for (int j = 0; j < AN; j++)
    for (int i = 0; i < AN; i++) {
      dvec3 p = m.o + m.E * ((i - half) * ACELL) + m.N * ((j - half) * ACELL);
      if (f.gen) h[j * AN + i] = f.gen->heightAt(flat ? dvec3(p.x, 0, p.z) : glm::normalize(p) * radius);
    }
  stick.assign((size_t)AN * AN, 255), lee.assign((size_t)AN * AN, 0), hollow.assign((size_t)AN * AN, 0);
  auto H = [&](int x, int y) { return h[std::clamp(y, 0, AN - 1) * AN + std::clamp(x, 0, AN - 1)]; };
  for (int j = 0; j < AN; j++)
    for (int i = 0; i < AN; i++) {
      float gx = (H(i + 1, j) - H(i - 1, j)) / (float)(2 * ACELL), gy = (H(i, j + 1) - H(i, j - 1)) / (float)(2 * ACELL);
      float slope = std::atan(std::sqrt(gx * gx + gy * gy));
      stick[j * AN + i] = (u8)(255 * (1 - smooth01(glm::radians(32.0f), glm::radians(48.0f), slope)));
      // a hollow: lower than the ring 3 m round it
      float ring = 0;
      for (int k = 0; k < 8; k++) ring += H(i + (int)std::lround(std::cos(k * 0.785) * 6), j + (int)std::lround(std::sin(k * 0.785) * 6));
      ring /= 8;
      hollow[j * AN + i] = (u8)(255 * smooth01(0.03f, 0.35f, ring - h[j * AN + i]) * (1 - smooth01(0.08f, 0.25f, std::sqrt(gx * gx + gy * gy))));
      // lee of the wind map's obstacles (snow drifts)
      if (wm) {
        dvec3 p = m.o + m.E * ((i - half) * ACELL) + m.N * ((j - half) * ACELL);
        WindCell c;
        if (wm->sample(p, c)) {
          float up = std::atan2(-windDir.y, -windDir.x);
          float fk = up / (float)(TAU / 8);
          if (fk < 0) fk += 8;
          int k0 = (int)fk % 8, k1 = (k0 + 1) % 8;
          float Hh = glm::mix(c.up8[k0], c.up8[k1], fk - std::floor(fk));
          lee[j * AN + i] = (u8)(255 * std::clamp(Hh / 8.0f, 0.0f, 1.0f));
        }
      }
    }
}

void accumUpdate(const Scene& sc, Snap& s, const std::vector<std::pair<u32, dvec3>>& viewers, double) {
  AState& st = A();
  double now = nowSeconds();
  double dt = st.lastScene < 0 ? 0 : std::clamp(s.sceneTime - st.lastScene, 0.0, 600.0);   // scene time: time-lapse speeds it up
  st.lastScene = s.sceneTime;
  {
    std::lock_guard<std::mutex> l(st.mu);
    for (auto& d : st.done)
      for (auto& m : st.maps)
        if (m.get() == d.map) m->stick = std::move(d.stick), m->lee = std::move(d.lee), m->hollow = std::move(d.hollow), m->terrainReady = true, m->building = false;
    st.done.clear();
  }
  // maps round viewers (move with them, keeping what lies on the overlap)
  for (auto& [wid, vp] : viewers) {
    WorldSnap* w = nullptr;
    for (auto& x : s.worlds)
      if (x.entity == wid) w = &x;
    if (!w || !w->air) continue;
    dvec3 l = w->xf.toLocal(vp);
    if (std::abs(altitudeOf(*w, l) - groundHeight(*w, l)) > 60) continue;   // flying high: nothing to track
    Live* use = nullptr;
    for (auto& m : st.maps) {
      if (m->world != wid) continue;
      dvec3 d = l - m->o;
      if (std::abs(glm::dot(d, m->E)) < AN * ACELL * 0.25 && std::abs(glm::dot(d, m->N)) < AN * ACELL * 0.25) { use = m.get(); break; }
    }
    if (use) {
      use->lastUsed = now;
      continue;
    }
    auto nm = std::make_unique<Live>();
    nm->world = wid;
    dvec3 E, N, U;
    basis(*w, l, E, N, U);
    dvec3 o = l;
    if (w->flat) o = dvec3(std::round(l.x / 4) * 4, 0, std::round(l.z / 4) * 4);
    else o = glm::normalize(dvec3(std::round(l.x / 4) * 4, std::round(l.y / 4) * 4, std::round(l.z / 4) * 4)) * w->radius;
    basis(*w, o, E, N, U);
    nm->o = o, nm->E = E, nm->N = N, nm->U = U;
    float base = climaticSnowpack(*w, o, w->t);
    nm->snow.assign((size_t)AN * AN, base);
    nm->wet.assign((size_t)AN * AN, 0);
    nm->exposed.assign((size_t)AN * AN, 255);
    nm->press.assign((size_t)AN * AN, 0);
    nm->stick.assign((size_t)AN * AN, 255), nm->lee.assign((size_t)AN * AN, 0), nm->hollow.assign((size_t)AN * AN, 0);
    nm->lastUsed = now;
    // carry over the old map's cells that overlap (tracks and drifts stay where they were)
    for (auto& m : st.maps) {
      if (m->world != wid) continue;
      double half = AN * 0.5 - 0.5;
      float sumWet = 0;
      for (float x : m->wet) sumWet += x;
      sumWet /= m->wet.size();
      for (int j = 0; j < AN; j++)
        for (int i = 0; i < AN; i++) {
          dvec3 p = o + E * ((i - half) * ACELL) + N * ((j - half) * ACELL);
          dvec3 d = p - m->o;
          int oi = (int)std::lround(glm::dot(d, m->E) / ACELL + half), oj = (int)std::lround(glm::dot(d, m->N) / ACELL + half);
          size_t k = (size_t)j * AN + i;
          if (oi >= 0 && oj >= 0 && oi < AN && oj < AN)
            nm->snow[k] = m->snow[oj * AN + oi], nm->wet[k] = m->wet[oj * AN + oi], nm->press[k] = m->press[oj * AN + oi];
          else nm->wet[k] = sumWet;
        }
      break;
    }
    // terrain factors on a job
    nm->building = true;
    Live* mp = nm.get();
    TerrainField f = w->field;
    bool flat = w->flat;
    double radius = w->radius;
    std::shared_ptr<const WindMap> wm = w->maps.empty() ? nullptr : w->maps[0];
    AirField fc = fieldAt(s, w->xf.toWorld(o), false);
    dvec3 ml = glm::inverse(w->xf.rot) * fc.mean;
    vec2 wd((float)glm::dot(ml, E), (float)glm::dot(ml, N));
    Live copy;
    copy.o = o, copy.E = E, copy.N = N;
    st.maps.push_back(std::move(nm));
    jobs().submit([mp, copy, f, flat, radius, wm, wd] {
      std::vector<u8> stick, lee, hollow;
      terrainFactors(copy, f, flat, radius, wm.get(), wd, stick, lee, hollow);
      AState& st = A();
      std::lock_guard<std::mutex> l(st.mu);
      st.done.push_back({mp, std::move(stick), std::move(lee), std::move(hollow)});
    }, 1);
  }
  // forget unused maps (not while their job runs)
  std::erase_if(st.maps, [&](const std::unique_ptr<Live>& m) {
    bool drop = !m->building && now - m->lastUsed > 30;
    if (drop && m->tex && !engine().server) glDeleteTextures(1, &m->tex);
    return drop;
  });
  // integrate the weather
  Physics& P = physics();
  bool phys = P.ready() && sc.playing;
  std::vector<dvec3> feet;   // tracks: characters' feet, wheels on the ground (world)
  if (sc.playing) {
    for (auto& [id, e] : sc.entities()) {
      Character* ch = engine().character(id, false);
      if (ch && ch->onGround()) {
        WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
        feet.push_back(fx.toWorld(ch->feet()));
      }
      if (const Vehicle* v = e->get<Vehicle>(); v && v->body != NO_BODY && P.ready()) {
        VehicleTelemetry tl;
        if (P.vehicleTelemetry(v->body, tl)) {
          WorldXf ex = sc.world(e.get());
          for (auto& wh : tl.wheels)
            if (wh.contact) feet.push_back(ex.toWorld(dvec3(wh.localPos) - dvec3(0, wh.radius, 0)));
        }
      }
    }
  }
  for (auto& m : st.maps) {
    WorldSnap* w = nullptr;
    for (auto& x : s.worlds)
      if (x.entity == m->world) w = &x;
    if (!w) continue;
    float rain = 0, snow = 0, T = 0, wind = 0;
    dvec3 cw = w->xf.toWorld(m->o + m->U * (double)groundHeight(*w, m->o) * (w->flat ? 1.0 : 0.0));
    if (!w->flat) cw = w->xf.toWorld(glm::normalize(m->o) * (w->radius + groundHeight(*w, m->o) + 1.0));
    else cw = w->xf.toWorld(dvec3(m->o.x, groundHeight(*w, m->o) + 1.0, m->o.z));
    feltNow(s, cw, rain, snow, T, wind);
    st.lastSnowRate = snow, st.lastRain = rain, st.lastT = T;
    float melt = std::max(0.0f, T) * MELT_RATE * (1.0f + 2.0f * rain);
    st.lastMelt = melt;
    float sunny = 1.0f;
    if (w->hasSun) sunny = 0.5f + std::clamp((float)glm::dot(w->sunL, w->flat ? dvec3(0, 1, 0) : glm::normalize(m->o)) * 2.0f, 0.0f, 1.0f);
    float dry = (1.0f / 600.0f) * (1.0f + std::max(T, 0.0f) / 15.0f) * (1.0f + wind / 8.0f) * sunny;
    float fdt = (float)dt;
    bool any = false;
    if (fdt > 0) {
      for (size_t k = 0; k < m->snow.size(); k++) {
        float ex = m->exposed[k] / 255.0f;
        float add = snow * SNOW_RATE * fdt * ex * (m->stick[k] / 255.0f) * (1.0f + 0.8f * m->lee[k] / 255.0f);
        float sn = m->snow[k] + add - melt * fdt;
        if (m->press[k] && add > 0) m->press[k] = (u8)std::max(0.0f, m->press[k] - 255.0f * add / std::max(0.02f, m->snow[k]));   // fresh snow fills tracks
        m->snow[k] = std::clamp(sn, 0.0f, 2.0f);
        float wt = m->wet[k] + (rain * ex * fdt / 90.0f) + std::min(m->snow[k], melt * fdt) * 20.0f - dry * fdt * (m->snow[k] > 0.02f ? 0.2f : 1.0f);
        m->wet[k] = std::clamp(wt, 0.0f, 1.0f + 0.4f * m->hollow[k] / 255.0f);   // hollows hold water: puddles
      }
      any = true;
    }
    // tracks: pressed snow under feet and wheels (to a quarter, a little each frame while standing)
    double half = AN * 0.5 - 0.5;
    for (dvec3 fw : feet) {
      dvec3 fl = w->xf.toLocal(fw) - m->o;
      double x = glm::dot(fl, m->E) / ACELL + half, y = glm::dot(fl, m->N) / ACELL + half;
      int r = 1;
      for (int j = (int)y - r; j <= (int)y + r + 1; j++)
        for (int i = (int)x - r; i <= (int)x + r + 1; i++) {
          if (i < 0 || j < 0 || i >= AN || j >= AN) continue;
          float d = (float)std::hypot(i - x, j - y) * (float)ACELL;
          if (d > 0.45f) continue;
          u8& pr = m->press[j * AN + i];
          u8 want = (u8)(255 * (1.0f - 0.6f * d / 0.45f));
          if (want > pr && m->snow[j * AN + i] > 0.002f) pr = want, any = true;
        }
    }
    // open sky: rays up from cells (a few hundred a frame, in the physics frame only)
    if (phys && m->terrainReady && m->world == sc.activeFrame) {
      for (int n = 0; n < 384; n++) {
        int k = m->expCursor;
        m->expCursor = (m->expCursor + 7919) % (AN * AN);
        int i = k % AN, j = k / AN;
        dvec3 p = m->o + m->E * ((i - half) * ACELL) + m->N * ((j - half) * ACELL);
        dvec3 up = w->flat ? dvec3(0, 1, 0) : glm::normalize(p);
        double gh = groundHeight(*w, p);
        dvec3 g = w->flat ? dvec3(p.x, gh + 0.4, p.z) : up * (w->radius + gh + 0.4);
        RayHit hit;
        m->exposed[k] = P.raycast(g, vec3(up), 40.0, hit) ? 0 : 255;
      }
    }
    if (any) m->texDirty = true;
    // publish for other threads (10 Hz)
    if (now - m->lastPub > 0.1) {
      auto pub = std::make_shared<AccumMap>();
      pub->world = m->world, pub->o = m->o, pub->E = m->E, pub->N = m->N;
      pub->snow.resize(m->snow.size());
      for (size_t k = 0; k < m->snow.size(); k++) pub->snow[k] = m->snow[k] * (1.0f - 0.7f * m->press[k] / 255.0f);
      pub->wet = m->wet;
      m->pub = pub;
      m->lastPub = now;
    }
    if (m->pub) w->accum.push_back(m->pub);
  }

  // ---- ice on still water ----
  if (dt > 0) {
    Scene& scm = engine().scene;
    std::vector<u32> seen;
    auto grow = [&](IceState& is, float T, float fdt) {
      if (T < 0) is.thickness += -T * 0.00002f * fdt / (1.0f + is.thickness * 8.0f);
      else is.thickness -= T * 0.00004f * fdt;
      is.thickness = std::clamp(is.thickness, 0.0f, 1.0f);
    };
    for (auto& [id, e] : sc.entities()) {
      const WaterVolume* v = e->get<WaterVolume>();
      if (!v || v->global || !e->enabled) continue;
      if (glm::length(v->flow) > 0.3f) continue;   // running water doesn't freeze
      WorldXf xf = sc.world(e.get());
      vec3 half = v->size * e->scale;
      dvec3 top = xf.toWorld(dvec3(0, half.y, 0));
      AirField f = fieldAt(s, top, false);
      IceState& is = st.ice[id];
      if (is.thickness == 0 && is.body == NO_BODY && f.temperature < -3) is.thickness = 0.06f;   // found frozen
      grow(is, f.temperature, (float)dt);
      is.xf = xf, is.half = half;
      seen.push_back(id);
    }
    // the sea under viewers
    for (auto& w : s.worlds) {
      if (!w.ocean || !w.air) continue;
      for (auto& [wid, vp] : viewers) {
        if (wid != w.entity) continue;
        dvec3 l = w.xf.toLocal(vp);
        double sea = w.seaLevel;
        if (std::abs(altitudeOf(w, l) - sea) > 80) continue;
        dvec3 up = w.flat ? dvec3(0, 1, 0) : glm::normalize(l);
        dvec3 sp = w.flat ? dvec3(l.x, sea, l.z) : up * (w.radius + sea);
        if (groundHeight(w, l) > sea - 0.5) {   // over land: keep the sheet where it is
          if (!st.ice.count(w.entity | 0x80000000u)) continue;
        }
        u32 key = w.entity | 0x80000000u;
        AirField f = fieldAt(s, w.xf.toWorld(sp), false);
        IceState& is = st.ice[key];
        if (is.thickness == 0 && f.temperature < -3) is.thickness = 0.08f;
        grow(is, f.temperature, (float)dt);
        dvec3 snapP = w.flat ? dvec3(std::round(l.x / 16) * 16, sea, std::round(l.z / 16) * 16) : sp;
        if (glm::distance(snapP, is.at) > 16 || is.body == NO_BODY) is.at = snapP;
        WorldXf ix;
        ix.pos = w.xf.toWorld(is.at);
        ix.rot = w.xf.rot * (w.flat ? dquat(1, 0, 0, 0) : glm::rotation(dvec3(0, 1, 0), up));
        is.xf = ix, is.half = vec3(48, 0, 48);
        seen.push_back(key);
        break;
      }
    }
    // bodies you can stand on (play mode), meshes to see
    int iceSurf = surfaceIndex("ice");
    WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
    for (auto it = st.ice.begin(); it != st.ice.end();) {
      IceState& is = it->second;
      bool keep = std::find(seen.begin(), seen.end(), it->first) != seen.end();
      bool solid = keep && is.thickness > 0.04f && phys;
      if (is.body != NO_BODY && (!solid || is.physGen != P.generation() || !P.exists(is.body))) {
        if (is.physGen == P.generation() && P.exists(is.body)) P.remove(is.body);
        is.body = NO_BODY;
      }
      if (solid) {
        dvec3 c = fx.toLocal(is.xf.toWorld(dvec3(0, is.half.y - is.thickness * 0.4, 0)));
        dquat r = glm::inverse(fx.rot) * is.xf.rot;
        if (is.body == NO_BODY) {
          BodyDesc d;
          d.motion = Motion::Static;
          d.layer = PhysLayer::Static;
          d.shape = makeBoxShape(vec3(is.half.x, std::max(0.02f, is.thickness * 0.5f), is.half.z));
          d.pos = c, d.rot = r;
          d.friction = 0.05f;
          is.body = P.add(d);
          is.physGen = P.generation();
          if (is.body != NO_BODY && iceSurf >= 0) P.setBodySurface(is.body, iceSurf);
        } else P.setTransform(is.body, c, r, false);
      }
      if (!keep && is.body == NO_BODY) {
        if (is.mesh) wrDestroyMesh(is.mesh);
        it = st.ice.erase(it);
        continue;
      }
      ++it;
    }
    std::lock_guard<std::mutex> l(st.iceMu);
    st.iceRead.clear();
    for (auto& [k, is] : st.ice) st.iceRead[k] = is.thickness;
    (void)scm;
  }
}

float accumSnow(const Snap& s, dvec3 p, float* wet) {
  const WorldSnap* w = worldOf(s, p);
  if (!w) return -1;
  dvec3 l = w->xf.toLocal(p);
  for (auto& m : w->accum) {
    float sn, we;
    if (m->sample(l, sn, we)) {
      if (wet) *wet = std::min(we, 1.0f);
      return sn;
    }
  }
  return -1;
}

float iceOnWater(dvec3 p) {
  AState& st = A();
  Scene& sc = engine().scene;
  std::lock_guard<std::mutex> l(st.iceMu);
  if (st.iceRead.empty()) return 0;
  float best = 0;
  for (auto& [k, t] : st.iceRead) {
    if (t <= 0) continue;
    auto it = st.ice.find(k);
    if (it == st.ice.end()) continue;
    const IceState& is = it->second;
    dvec3 d = is.xf.toLocal(p);
    if (std::abs(d.x) <= is.half.x + 0.5 && std::abs(d.z) <= is.half.z + 0.5 && std::abs(d.y - is.half.y) < 3) best = std::max(best, t);
  }
  (void)sc;
  return best;
}

static bool accumAnyImpl() {
  for (auto& m : A().maps)
    if (m->pub) return true;
  return false;
}
bool accumAny() { return accumAnyImpl(); }

json accumStats() {
  AState& st = A();
  json maps = json::array();
  for (auto& m : st.maps) {
    float mx = 0, mean = 0, wmean = 0;
    for (float x : m->snow) mx = std::max(mx, x), mean += x;
    for (float x : m->wet) wmean += x;
    mean /= std::max<size_t>(1, m->snow.size());
    wmean /= std::max<size_t>(1, m->wet.size());
    maps.push_back({{"world", m->world}, {"terrainReady", m->terrainReady}, {"snowMeanCm", mean * 100}, {"snowMaxCm", mx * 100}, {"wetMean", wmean}});
  }
  json ice = json::array();
  for (auto& [k, is] : st.ice) ice.push_back({{"key", k}, {"thicknessCm", is.thickness * 100}, {"body", is.body != NO_BODY}});
  return json{{"maps", maps}, {"ice", ice}, {"felt", {{"snow", st.lastSnowRate}, {"rain", st.lastRain}, {"tempC", st.lastT}, {"meltCmPerMin", st.lastMelt * 6000}}}};
}

// ice slabs drawn as world batches
static void iceSource(const Camera& cam, std::vector<WBatch>& out) {
  AState& st = A();
  for (auto& [k, is] : st.ice) {
    if (is.thickness < 0.01f) continue;
    vec3 size(is.half.x * 2, is.thickness, is.half.z * 2);
    if (!is.mesh || std::abs(is.meshI - is.thickness) > 0.01f || is.meshSize != size) {
      if (is.mesh) wrDestroyMesh(is.mesh);
      WMesh m;
      vec3 h(is.half.x, is.thickness * 0.5f, is.half.z);
      vec4 col(0.78f, 0.86f, 0.93f, 1);
      vec3 c[8];
      for (int i = 0; i < 8; i++) c[i] = vec3(i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z);
      auto face = [&](int a, int b, int cc, int d, vec3 n) {
        u32 base = m.base();
        m.add(c[a], n, vec2(0), col, WMAT_COLOR);
        m.add(c[b], n, vec2(0), col, WMAT_COLOR);
        m.add(c[cc], n, vec2(0), col, WMAT_COLOR);
        m.add(c[d], n, vec2(0), col, WMAT_COLOR);
        m.quad(base, base + 1, base + 2, base + 3);
      };
      face(2, 6, 7, 3, vec3(0, 1, 0));
      face(0, 1, 5, 4, vec3(0, -1, 0));
      face(0, 2, 3, 1, vec3(0, 0, -1));
      face(4, 5, 7, 6, vec3(0, 0, 1));
      face(0, 4, 6, 2, vec3(-1, 0, 0));
      face(1, 3, 7, 5, vec3(1, 0, 0));
      is.mesh = wrCreateMesh(m);
      is.meshI = is.thickness, is.meshSize = size;
    }
    WBatch b;
    b.mesh = is.mesh;
    b.origin = is.xf.toWorld(dvec3(0, is.half.y + is.thickness * 0.1 - is.thickness * 0.5, 0));
    b.rot = is.xf.rot;
    b.radius = glm::length(size) * 0.5f;
    b.shadows = false;
    b.depthPull = 0.0005f;
    (void)cam;
    out.push_back(b);
  }
}

void registerAccum() {
  wrAddSource(iceSource);
  // tyres and feet on snow, slush, ice and wet ground (Physics::groundGrip, frame space; any thread)
  physics().groundGrip = [](dvec3 framePos) {
    auto s = snapshot();
    return env::gripAt(s->physFrame.toWorld(framePos));
  };
  registerCommand("env.snow", "env.snow: ground cover round the viewers (snow depth, wetness, ice) and what is falling", [](auto&) { return accumStats(); });
  registerCommand("env.snow.set", "env.snow.set <metres> [wet 0..1]: set the snow depth (and wetness) everywhere in the tracked maps (tests)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "env.snow.set <metres> [wet]"}};
    float d = std::stof(a[1]);
    for (auto& m : A().maps) {
      std::fill(m->snow.begin(), m->snow.end(), d);
      std::fill(m->press.begin(), m->press.end(), 0);
      if (a.size() > 2) std::fill(m->wet.begin(), m->wet.end(), std::stof(a[2]));
      m->texDirty = true, m->lastPub = -1;
    }
    return json{{"ok", true}, {"maps", A().maps.size()}};
  });
}

}  // namespace envi

using namespace envi;

// ---- GPU: the map round the camera -------------------------------------------------------------------------------------
bool env::bindAccum(Shader& sh, const Camera& cam) {
  if (!sh.prog) return false;
  AState& st = A();
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, cam.pos);
  Live* best = nullptr;
  if (w) {
    dvec3 l = w->xf.toLocal(cam.pos);
    double bd = 1e300;
    for (auto& m : st.maps) {
      if (m->world != w->entity) continue;
      double d = glm::distance(m->o, l);
      if (d < bd) bd = d, best = m.get();
    }
  }
  if (!best) {
    sh.set("uEnvAccOn", 0);
    return false;
  }
  if (!best->tex) {
    glCreateTextures(GL_TEXTURE_2D, 1, &best->tex);
    glTextureStorage2D(best->tex, 1, GL_RG16F, AN, AN);
    glTextureParameteri(best->tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(best->tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(best->tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(best->tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    best->texDirty = true;
  }
  static float meanSnow = 0, meanWet = 0;
  if (best->texDirty) {
    std::vector<float> rg((size_t)AN * AN * 2);
    double ms = 0, mw = 0;
    for (size_t k = 0; k < (size_t)AN * AN; k++) {
      float sd = best->snow[k] * (1.0f - 0.7f * best->press[k] / 255.0f);
      rg[k * 2] = sd, rg[k * 2 + 1] = std::min(best->wet[k], 1.4f);
      ms += sd, mw += std::min(best->wet[k], 1.0f);
    }
    meanSnow = (float)(ms / (AN * AN)), meanWet = (float)(mw / (AN * AN));
    glTextureSubImage2D(best->tex, 0, 0, 0, AN, AN, GL_RG, GL_FLOAT, rg.data());
    best->texDirty = false;
  }
  // beyond the map: the map's average (the same weather fell there)
  sh.set("uEnvAccFar", vec2(glm::smoothstep(0.002f, 0.05f, meanSnow), meanWet));
  // camera-relative -> map axes (E, N, U); the corner in those axes
  dvec3 Ew = w->xf.rot * best->E, Nw = w->xf.rot * best->N, Uw = w->xf.rot * best->U;
  dmat3 toMap = glm::transpose(dmat3(Ew, Nw, Uw));
  double half = AN * ACELL * 0.5;
  dvec3 cornerRel = w->xf.toWorld(best->o) - cam.pos - Ew * half - Nw * half;
  sh.set("uEnvAccOn", 1);
  sh.set("uEnvAccToMap", mat3(toMap));
  sh.set("uEnvAccMin", vec3(toMap * cornerRel));
  sh.set("uEnvAccInv", vec2((float)(1.0 / (AN * ACELL))));
  glBindTextureUnit(25, best->tex);
  return true;
}

}  // namespace kosmos
