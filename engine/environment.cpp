// environment.cpp: the shared environment (environment.h). First version: wind from the Weather zones (vfx), or the
// scatter wind settings where no zone blows, plus short-lived local sources; a simple temperature and humidity model.
// The weather simulation replaces the insides of these functions, not their signatures.
#include "environment.h"

#include <algorithm>
#include <vector>

#include "app.h"
#include "vfx.h"
#include "world_render.h"

namespace kosmos {

namespace {
// where "here" is for commands: the editor camera, or player 1's in game mode / Play
dvec3 cameraPos() {
  Engine& en = engine();
  if ((en.mode == Mode::Game || en.playing()) && !en.players.empty()) return en.players[0].cam.pos;
  return en.editorCam.pos;
}
struct WindSource {
  dvec3 pos, dir;
  float radius, speed;
  double start, until;
};
std::vector<WindSource>& sources() {
  static std::vector<WindSource> s;
  return s;
}

// the terrain a world point belongs to, and its local position there
const Terrain* terrainAt(const Scene& sc, dvec3 p, dvec3& local, dvec3& upW) {
  u32 f = sc.planetAt(p);
  const Entity* e = sc.get(f);
  const Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t) {
    for (auto& [id, en] : sc.entities())   // a flat world's land is not a body: take it as the frame
      if (const Terrain* tt = en->get<Terrain>(); tt && tt->rt && tt->p.shape == TerrainShape::Plane) {
        e = en.get(), t = tt;
        break;
      }
  }
  if (!t || !t->rt) return nullptr;
  WorldXf xf = sc.world(e);
  local = xf.toLocal(p);
  upW = xf.rot * t->rt->upAt(local);
  return t;
}

// where no Weather zone blows: the foliage wind (scatter panel / scatter.wind) as a velocity in the ground plane
dvec3 fallbackWind(const Scene& sc, dvec3 p, double time) {
  const WindSettings& w = windSettings();
  if (w.strength <= 0) return dvec3(0);
  dvec3 local, up(0, 1, 0);
  const Terrain* t = terrainAt(sc, p, local, up);
  dvec3 dir(std::cos(w.angle), 0, std::sin(w.angle));
  if (t) {
    dir -= up * glm::dot(dir, up);
    if (glm::length(dir) < 1e-6) dir = glm::cross(up, dvec3(1, 0, 0));
    dir = glm::normalize(dir);
  }
  double gust = 1.0 + w.gust * 0.5 * (std::sin(time * 0.7 + p.x * 0.013) * 0.6 + std::sin(time * 1.9 + p.z * 0.021) * 0.4);
  return dir * (double)(w.strength * 4.0f) * gust;   // strength 1 ≈ a 4 m/s breeze, 3 ≈ 12 m/s
}
}  // namespace

dvec3 env::windMeanAt(dvec3 p) {
  const Scene& sc = engine().scene;
  dvec3 w = vfxWindAt(p);
  if (glm::dot(w, w) < 1e-12) w = fallbackWind(sc, p, engine().time);
  return w;
}

dvec3 env::windAt(dvec3 p) {
  dvec3 w = windMeanAt(p);
  double now = engine().time;
  for (const WindSource& s : sources()) {
    dvec3 d = p - s.pos;
    double r = glm::length(d);
    if (r > s.radius) continue;
    double life = std::clamp((s.until - now) / std::max(1e-3, s.until - s.start), 0.0, 1.0);
    double fall = 1.0 - r / s.radius;
    dvec3 dir = glm::dot(s.dir, s.dir) > 1e-12 ? glm::normalize(s.dir) : (r > 1e-6 ? d / r : dvec3(0));
    w += dir * (double)s.speed * fall * life;
  }
  return w;
}

WeatherType env::weatherAt(dvec3 p, float* intensity) { return vfxWeatherAt(p, intensity); }

// 15 °C at sea level, -6.5 °C per km up, colder toward a planet's poles, a day/night swing, cooler under rain or snow
float env::temperatureAt(dvec3 p) {
  const Scene& sc = engine().scene;
  dvec3 local, up(0, 1, 0);
  const Terrain* t = terrainAt(sc, p, local, up);
  float tc = 15.0f;
  if (t) {
    double alt = t->rt->gen().altitude(local) - t->p.seaLevel;
    tc -= (float)std::max(0.0, alt) * 0.0065f;
    if (t->p.shape != TerrainShape::Plane) {   // latitude from the planet's spin axis (its local y)
      double lat = std::asin(std::clamp(glm::normalize(local).y, -1.0, 1.0));
      tc += 12.0f - 40.0f * (float)std::pow(std::abs(std::sin(lat)), 1.5);
    }
  }
  for (auto& [id, e] : sc.entities())   // day and night: the nearest star's height over this point's horizon
    if (e->get<Star>()) {
      dvec3 toSun = glm::normalize(sc.world(e.get()).pos - p);
      tc += 5.0f * (float)std::clamp(glm::dot(toSun, up) * 2.0, -1.0, 1.0);
      break;
    }
  float wi = 0;
  WeatherType wt = vfxWeatherAt(p, &wi);
  if (wt == WeatherType::Rain || wt == WeatherType::Storm) tc -= 3.0f * wi;
  if (wt == WeatherType::Snow) tc = std::min(tc, -2.0f - 6.0f * wi);
  if (wt == WeatherType::Dust) tc += 4.0f * wi;
  return tc;
}

float env::humidityAt(dvec3 p) {
  float wi = 0;
  WeatherType wt = vfxWeatherAt(p, &wi);
  switch (wt) {
    case WeatherType::Rain:
    case WeatherType::Storm: return std::clamp(0.6f + 0.4f * wi, 0.0f, 1.0f);
    case WeatherType::Snow: return 0.75f;
    case WeatherType::Dust: return std::clamp(0.3f - 0.2f * wi, 0.05f, 1.0f);
    default: return 0.5f;
  }
}

void env::addWindSource(dvec3 p, float radius, float speed, float seconds, dvec3 dir) {
  double now = engine().time;
  sources().push_back({p, dir, std::max(0.1f, radius), speed, now, now + std::max(0.05f, seconds)});
}

void registerEnvironment() {
  engine().addUpdateHook([](double) {
    double now = engine().time;
    std::erase_if(sources(), [now](const WindSource& s) { return s.until < now; });
  });
  registerCommand("env.at", "env.at [x y z]: wind (m/s), temperature (°C), humidity and weather at a point (default: the camera)", [](auto& a) {
    dvec3 p = a.size() >= 4 ? dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3])) : cameraPos();
    dvec3 w = env::windAt(p);
    float wi = 0;
    WeatherType wt = env::weatherAt(p, &wi);
    static const char* names[] = {"clear", "rain", "snow", "storm", "dust"};
    return json{{"wind", {w.x, w.y, w.z}}, {"windSpeed", glm::length(w)}, {"temperatureC", env::temperatureAt(p)},
                {"humidity", env::humidityAt(p)}, {"weather", names[(int)wt]}, {"intensity", wi}, {"sources", sources().size()}};
  });
  registerCommand("env.gust", "env.gust <radius> <speed> [seconds] [x y z]: a local wind source (a blast, a downwash) at the camera or a point", [](auto& a) {
    if (a.size() < 3) return json{{"error", "env.gust <radius> <speed> [seconds] [x y z]"}};
    dvec3 p = a.size() >= 7 ? dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6])) : cameraPos();
    env::addWindSource(p, std::stof(a[1]), std::stof(a[2]), a.size() > 3 ? std::stof(a[3]) : 1.0f);
    return json{{"ok", true}};
  });
}

}  // namespace kosmos
