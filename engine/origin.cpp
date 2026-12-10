// origin.cpp: the floating origin for huge flat worlds, the world.* and terrain.heightmap commands, and
// registerWorldBuilding() (scatter, splines, the endless road: world.h).
//
// Precision plan for driving thousands of km (see world.h):
//  - positions are doubles everywhere (entities, terrain chunk origins, physics API); the GPU gets camera-relative
//    floats; the terrain noise is evaluated in double precision;
//  - plane terrain node keys cover +-33,000 km (planet.cpp);
//  - the renderer anchors flat-world "up", sky, sea waves and ground texture noise near the camera (render.cpp);
//  - physics: Jolt runs in double precision, and here its origin follows the players on flat worlds (rebased every
//    `rebaseDistance` metres onto a `grid`), so its float parts stay exact. Physics listeners hear about each rebase.
#include <algorithm>

#include "app.h"
#include "physics_components.h"
#include "streaming.h"
#include "world.h"

namespace kosmos {

void registerScatter();
void registerSplines();
void registerRoads();

static json fail(const std::string& m) { return json{{"error", m}}; }

OriginSettings& originSettings() {
  static OriginSettings s;
  return s;
}

namespace {

// the jitter probe: per frame, the tracked entity's frame position and what the GPU sees (camera-relative floats)
struct Probe {
  int left = 0;
  u32 entity = 0;
  std::vector<dvec3> pos;
  std::vector<double> dt;
  std::vector<double> gpuErr;   // |float(world - cam) - (world - cam)|
  std::vector<double> camRel;   // camera-to-entity distance (chase camera steadiness)
  dvec3 physLocal{0};
};
Probe& probe() {
  static Probe p;
  return p;
}

u32 trackedEntity(Engine& en) {
  if (en.players.empty()) return 0;
  u32 pl = en.players[0].entity;
  for (auto& [id, e] : en.scene.entities())
    if (Script* s = e->get<Script>(); s && s->behaviour == "Car" && pl && s->props.value("driver", 0u) == pl) return id;
  return pl;
}

void originHook(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  OriginSettings& o = originSettings();
  // floating origin: only while simulating a flat world (planets are small enough)
  if (o.enabled && sc.playing && physics().ready() && !en.players.empty()) {
    Entity* fe = sc.get(sc.activeFrame);
    Terrain* t = fe ? fe->get<Terrain>() : nullptr;
    if (t && t->p.shape == TerrainShape::Plane) {
      dvec3 focus = sc.world(fe).toLocal(en.players[0].cam.pos);
      if (Entity* te = sc.get(trackedEntity(en)); te && te->parent == fe->id) focus = te->pos;
      dvec3 d = focus - physics().origin();
      if (std::sqrt(d.x * d.x + d.z * d.z) > o.rebaseDistance) {
        dvec3 no(std::round(focus.x / o.grid) * o.grid, 0, std::round(focus.z / o.grid) * o.grid);
        KLOG("floating origin: physics rebased to %.0f, %.0f (%.1f km from the frame's origin)", no.x, no.z, glm::length(no) / 1000);
        physics().setOrigin(no);
        o.rebases++;
      }
    }
  }
  // jitter probe
  Probe& p = probe();
  if (p.left > 0 && !en.players.empty()) {
    if (Entity* e = sc.get(p.entity)) {
      p.pos.push_back(e->pos);
      p.dt.push_back(dt);
      WorldXf w = sc.world(e);
      dvec3 rel = w.pos - en.players[0].cam.pos;
      vec3 f = vec3(rel);
      p.gpuErr.push_back(glm::length(dvec3(f) - rel));
      p.camRel.push_back(glm::length(rel));
      p.physLocal = e->pos - physics().origin();
    }
    p.left--;
  }
}

json probeReport() {
  Probe& p = probe();
  size_t n = p.pos.size();
  if (n < 4) return fail("not enough samples (world.jitter start <frames>, then world.jitter)");
  // frame-to-frame velocity changes (m/s): a smooth drive has small, steady values; precision jitter shows as spikes
  double sumSpeed = 0, sumDv2 = 0, maxDv = 0, maxGpu = 0, camMin = 1e300, camMax = 0, sumCam = 0, sumCam2 = 0;
  int m = 0;
  std::vector<dvec3> v;
  for (size_t i = 1; i < n; i++) v.push_back((p.pos[i] - p.pos[i - 1]) / std::max(1e-6, p.dt[i]));
  for (size_t i = 1; i < v.size(); i++) {
    double dv = glm::length(v[i] - v[i - 1]);
    sumDv2 += dv * dv, maxDv = std::max(maxDv, dv);
    m++;
  }
  for (auto& x : v) sumSpeed += glm::length(x);
  for (size_t i = 0; i < n; i++) {
    maxGpu = std::max(maxGpu, p.gpuErr[i]);
    camMin = std::min(camMin, p.camRel[i]), camMax = std::max(camMax, p.camRel[i]);
    sumCam += p.camRel[i], sumCam2 += p.camRel[i] * p.camRel[i];
  }
  double camMean = sumCam / n;
  // second differences of position over physics steps (60 Hz): what "the car shakes" would look like
  double sum2 = 0, max2 = 0;
  int k = 0;
  std::vector<dvec3> steps;   // positions where the entity moved (one per physics step at high frame rates)
  for (size_t i = 0; i < n; i++)
    if (steps.empty() || glm::length(p.pos[i] - steps.back()) > 1e-9) steps.push_back(p.pos[i]);
  for (size_t i = 1; i + 1 < steps.size(); i++) {
    double a = glm::length(steps[i + 1] - steps[i] * 2.0 + steps[i - 1]);
    sum2 += a * a, max2 = std::max(max2, a), k++;
  }
  dvec3 last = p.pos.back();
  return json{{"samples", n},
              {"distanceFromOriginKm", glm::length(dvec3(last.x, 0, last.z)) / 1000},
              {"meanSpeed", sumSpeed / std::max<size_t>(1, v.size())},
              {"dvRms", std::sqrt(sumDv2 / std::max(1, m))},
              {"dvMax", maxDv},
              {"secondDiffRms", std::sqrt(sum2 / std::max(1, k))},
              {"secondDiffMax", max2},
              {"physicsSteps", steps.size()},
              {"gpuFloatErrorMax", maxGpu},
              {"cameraDistance", {{"mean", camMean}, {"min", camMin}, {"max", camMax}, {"std", std::sqrt(std::max(0.0, sumCam2 / n - camMean * camMean))}}},
              {"physicsOrigin", {physics().origin().x, physics().origin().y, physics().origin().z}},
              {"joltSpacePos", {p.physLocal.x, p.physLocal.y, p.physLocal.z}},
              {"rebases", originSettings().rebases}};
}

Entity* focusTerrain(Scene& sc) {
  Engine& en = engine();
  Entity* t = sc.get(en.focusPlanet());
  if (t && t->get<Terrain>()) return t;
  for (auto& [id, e] : sc.entities())
    if (e->get<Terrain>()) return e.get();
  return nullptr;
}

}  // namespace

void registerWorldBuilding() {
  registerScatter();
  registerSplines();
  registerRoads();
  engine().addUpdateHook(originHook);

  registerCommand("world.origin", "world.origin [on|off] [rebase metres] [grid metres]: the floating origin (flat worlds) and where physics is "
                                  "anchored now",
                  [](auto& a) {
                    OriginSettings& o = originSettings();
                    if (a.size() > 1) o.enabled = a[1] != "off" && a[1] != "0";
                    if (a.size() > 2) o.rebaseDistance = std::max(50.0, std::stod(a[2]));
                    if (a.size() > 3) o.grid = std::max(1.0, std::stod(a[3]));
                    dvec3 po = physics().origin();
                    return json{{"enabled", o.enabled}, {"rebaseDistance", o.rebaseDistance}, {"grid", o.grid}, {"rebases", o.rebases},
                                {"physicsOrigin", {po.x, po.y, po.z}}};
                  });
  registerCommand("world.jitter", "world.jitter start [frames] | world.jitter: record the driven car's (or player's) motion per frame, then "
                                  "report smoothness and float precision (floating-origin test)",
                  [](auto& a) {
                    Engine& en = engine();
                    if (a.size() > 1 && a[1] == "start") {
                      Probe& p = probe();
                      p = Probe{};
                      p.entity = trackedEntity(en);
                      if (!p.entity) return fail("play first (a player, ideally driving)");
                      p.left = a.size() > 2 ? std::stoi(a[2]) : 600;
                      return json{{"entity", p.entity}, {"frames", p.left}};
                    }
                    return probeReport();
                  });
  registerCommand("world.teleport", "world.teleport x z: the player (or the car they drive) to terrain-local x, z on the ground (flat worlds)",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    if (a.size() < 3) return fail("world.teleport x z");
                    Entity* te = focusTerrain(sc);
                    if (!te) return fail("no terrain");
                    Terrain* t = te->get<Terrain>();
                    dvec3 g = t->rt->groundBelow(dvec3(std::stod(a[1]), 0, std::stod(a[2])));
                    if (!en.playing() || en.players.empty()) {
                      en.editorCam.pos = sc.world(te).toWorld(g + dvec3(0, 6, 12));
                      return json{{"camera", {g.x, g.y, g.z}}};
                    }
                    u32 id = trackedEntity(en);
                    Entity* e = sc.get(id);
                    if (!e) return fail("no player");
                    if (Vehicle* v = e->get<Vehicle>()) {
                      dvec3 p = g + dvec3(0, 1.5, 0);
                      e->pos = p;
                      if (v->body != NO_BODY) physics().setTransform(v->body, p, e->rot), physics().setVelocity(v->body, vec3(0));
                    } else if (Character* c = en.character(id, false)) {
                      c->setPosition(g + dvec3(0, 1.2, 0));
                      c->setVelocity(vec3(0));
                      e->pos = g + dvec3(0, 1.2, 0);
                      streaming::hold(id, "travel");   // until the ground there is in (streaming.h)
                    }
                    return json{{"entity", id}, {"pos", {g.x, g.y, g.z}}};
                  });
  registerCommand("terrain.heightmap", "terrain.heightmap <path|off> [metres/pixel] [height m] [offset m] [blend 0..1] [tile 0|1]: a 16-bit PNG/RAW "
                                       "as the flat terrain's base height (warp is turned off so it is followed exactly)",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    Entity* te = focusTerrain(sc);
                    Terrain* t = te ? te->get<Terrain>() : nullptr;
                    if (!t) return fail("no terrain");
                    if (t->p.shape != TerrainShape::Plane) return fail("heightmaps are for flat terrains (shape Plane)");
                    if (a.size() < 2) return json{{"heightmap", t->p.heightmap}, {"hmPixel", t->p.hmPixel}, {"hmHeight", t->p.hmHeight}, {"hmOffset", t->p.hmOffset},
                                                  {"hmBlend", t->p.hmBlend}, {"hmTile", t->p.hmTile}};
                    editorPushUndo("terrain.heightmap");
                    if (a[1] == "off") t->p.heightmap.clear();
                    else {
                      std::string err;
                      auto hm = loadHeightmap(a[1], &err);
                      if (!hm) return fail(err);
                      t->p.heightmap = a[1];
                      if (a.size() > 2) t->p.hmPixel = std::max(0.01f, std::stof(a[2]));
                      if (a.size() > 3) t->p.hmHeight = std::stof(a[3]);
                      if (a.size() > 4) t->p.hmOffset = std::stof(a[4]);
                      if (a.size() > 5) t->p.hmBlend = std::clamp(std::stof(a[5]), 0.0f, 1.0f);
                      if (a.size() > 6) t->p.hmTile = a[6] == "1";
                      t->p.warp = 0;
                      t->p.maxHeight = std::max(t->p.maxHeight, t->p.hmOffset + t->p.hmHeight + 40);
                      t->p.maxDepth = std::max(t->p.maxDepth, -t->p.hmOffset + 40);
                    }
                    t->onEdited(sc, Field{});
                    auto hm = t->p.heightmap.empty() ? nullptr : loadHeightmap(t->p.heightmap);
                    return json{{"heightmap", t->p.heightmap}, {"pixels", hm ? json{hm->w, hm->h} : json()},
                                {"sizeKm", hm ? json{hm->w * t->p.hmPixel * 0.001, hm->h * t->p.hmPixel * 0.001} : json()},
                                {"maxHeight", t->p.maxHeight}};
                  });
}

}  // namespace kosmos
