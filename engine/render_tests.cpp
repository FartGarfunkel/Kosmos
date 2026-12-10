// render_tests.cpp: measurement commands for the renderer's known gaps (polish pass B). They drive the editor camera and
// report frame times, so a fix can be checked by numbers instead of by eye:
//   terrain.fly <terrain> [speed m/s] [seconds] [altitude m]   fly over a planet (great circle) or a flat world (straight),
//                                                              then `terrain.fly status`: frame ms (mean, p99, worst),
//                                                              frames over 16.7 ms, the terrain's LOD selection ms
#include <algorithm>

#include "app.h"
#include <glm/gtx/quaternion.hpp>

#include "graphics.h"
#include "planet.h"
#include "render.h"
#include "scene.h"

namespace kosmos {

namespace {
json fail(const std::string& m) { return json{{"error", m}}; }

Entity* entityArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

struct Fly {
  bool on = false;
  u32 entity = 0;
  double speed = 300, seconds = 10, alt = 150, t = 0, last = 0;
  dvec3 dir0{0, 1, 0}, axis{1, 0, 0};   // sphere: start direction and the great circle's axis (terrain-local)
  dvec3 start{0}, heading{1, 0, 0};     // plane: start point and heading (terrain-local)
  std::vector<double> frameMs, selectMs, terrainMs, classifyMs, aheadMs, fadesMs, reqMs, evMs, sortMs, chunks;
  json result;
};
Fly& fly() {
  static Fly f;
  return f;
}

// the last finished frame's time in one profiler scope (summed over calls)
double scopeMs(const char* name) {
  int id = profiler::intern(name);
  auto& h = profiler::history();
  if (h.empty()) return 0;
  double ms = 0;
  for (auto& e : h.back().entries)
    if (e.id == id) ms += e.ms;
  return ms;
}

json summarize(std::vector<double> v) {
  if (v.empty()) return json::object();
  double sum = 0, worst = 0;
  int over = 0, over33 = 0;
  for (double x : v) sum += x, worst = std::max(worst, x), over += x > 16.7, over33 += x > 33.3;
  std::sort(v.begin(), v.end());
  auto pct = [&](double p) { return v[std::min(v.size() - 1, (size_t)(p * (double)v.size()))]; };
  return json{{"frames", (int)v.size()}, {"meanMs", sum / (double)v.size()}, {"p50Ms", pct(0.5)}, {"p99Ms", pct(0.99)},
              {"worstMs", worst}, {"over16_7", over}, {"over16_7Pct", 100.0 * over / (double)v.size()}, {"over33_3", over33}};
}

void flyStep(double) {
  Fly& F = fly();
  if (!F.on) return;
  Engine& en = engine();
  Entity* e = en.scene.get(F.entity);
  Terrain* tr = e ? e->get<Terrain>() : nullptr;
  if (!tr || !tr->rt) {
    F.on = false;
    F.result = fail("the terrain went away");
    return;
  }
  double now = nowSeconds();
  if (F.last > 0) {
    F.frameMs.push_back((now - F.last) * 1000.0);
    F.selectMs.push_back(scopeMs("select"));
    F.terrainMs.push_back(scopeMs("terrain"));
    F.classifyMs.push_back(scopeMs("classify"));
    F.aheadMs.push_back(scopeMs("look-ahead"));
    F.fadesMs.push_back(scopeMs("fades"));
    F.reqMs.push_back(scopeMs("requests + evict"));
    F.evMs.push_back(scopeMs("evict"));
    F.sortMs.push_back(scopeMs("want sort"));
    F.chunks.push_back(0);
  }
  F.last = now;
  F.t += en.dt;
  WorldXf xf = en.scene.world(e);
  Camera& c = en.editorCam;
  if (tr->p.shape == TerrainShape::Plane) {
    dvec3 p = F.start + F.heading * (F.speed * F.t);
    dvec3 g = tr->rt->groundBelow(p);
    double y = std::max(g.y, (double)(tr->p.ocean ? tr->p.seaLevel : -1e9)) + F.alt;
    c.pos = xf.toWorld(dvec3(p.x, y, p.z));
    c.rot = glm::quatLookAt(glm::normalize(xf.rot * (F.heading - dvec3(0, 0.12, 0))), xf.rot * dvec3(0, 1, 0));
  } else {
    double R = tr->p.radius + F.alt;
    double ang = F.speed * F.t / R;
    dvec3 d = glm::normalize(glm::angleAxis(ang, F.axis) * F.dir0);
    double r = std::max(tr->rt->surfaceRadius(d), tr->p.ocean ? tr->p.radius + tr->p.seaLevel : 0.0);
    dvec3 fwd = glm::normalize(glm::cross(F.axis, d));
    c.pos = xf.toWorld(d * (r + F.alt));
    c.rot = glm::quatLookAt(glm::normalize(xf.rot * (fwd - d * 0.12)), xf.rot * d);
  }
  if (F.t >= F.seconds) {
    F.on = false;
    F.result = json{{"frame", summarize(F.frameMs)}, {"select", summarize(F.selectMs)}, {"terrainUpdate", summarize(F.terrainMs)},
                    {"classify", summarize(F.classifyMs)}, {"lookAhead", summarize(F.aheadMs)}, {"fades", summarize(F.fadesMs)},
                    {"requests", summarize(F.reqMs)}, {"evict", summarize(F.evMs)}, {"wantSort", summarize(F.sortMs)},
                    {"distanceM", F.speed * F.t}};
    KLOG("terrain.fly: done, %d frames", (int)F.frameMs.size());
  }
}
}  // namespace

json pbrLodStats();   // render_pbr.cpp
json occlusionStats();   // render_occlusion.cpp

void renderTargetsRegisterCommands();   // render_rtt.cpp
json lightShadowStats();                // render_pbr.cpp
json giStats();                         // render_gi.cpp
void registerRenderTests();
void registerRenderTests() {
  renderTargetsRegisterCommands();
  registerCommand("render.gi", "render.gi [off|low|medium|high] [debug off|irradiance|sky|probes] [strength x] [bounce x]: real-time global illumination; "
                  "its cascades read back (voxels, probes off, mean irradiance and sky share: a debugging aid)",
                  [](auto& a) {
                    auto& rs = engine().rs;
                    for (size_t i = 1; i < a.size(); i++) {
                      if (a[i] == "off") rs.gi = 0;
                      else if (a[i] == "low") rs.gi = 1;
                      else if (a[i] == "medium") rs.gi = 2;
                      else if (a[i] == "high") rs.gi = 3;
                      else if (a[i] == "debug" && i + 1 < a.size()) {
                        std::string m = a[++i];
                        rs.giDebug = m == "irradiance" ? 1 : m == "probes" ? 2 : m == "sky" ? 3 : 0;
                        rs.debugView = rs.giDebug == 1 ? 10 : rs.giDebug == 3 ? 11 : 0;
                      } else if (a[i] == "strength" && i + 1 < a.size()) rs.giIntensity = std::stof(a[++i]);
                      else if (a[i] == "bounce" && i + 1 < a.size()) rs.giBounce = std::stof(a[++i]);
                    }
                    json j = giStats();
                    j["level"] = rs.gi, j["debug"] = rs.giDebug, j["strength"] = rs.giIntensity, j["bounce"] = rs.giBounce;
                    return j;
                  });
  registerCommand("render.lens", "render.lens [dof off|auto|<metres>] [fstop <n>] [blur on|off] [shutter <0-1>]: depth of field + motion blur for cameras without their own",
                  [](auto& a) {
                    auto& rs = engine().rs;
                    for (size_t i = 1; i + 1 < a.size(); i += 2) {
                      if (a[i] == "dof") rs.dofFocus = a[i + 1] == "off" ? 0.0f : a[i + 1] == "auto" ? -1.0f : std::stof(a[i + 1]);
                      else if (a[i] == "fstop") rs.dofFStop = std::stof(a[i + 1]);
                      else if (a[i] == "blur") rs.motionBlur = a[i + 1] == "on" || a[i + 1] == "1";
                      else if (a[i] == "shutter") rs.motionBlurShutter = std::stof(a[i + 1]);
                    }
                    return json{{"dof", rs.dof}, {"dofFocus", rs.dofFocus}, {"fstop", rs.dofFStop}, {"motionBlur", rs.motionBlur},
                                {"shutter", rs.motionBlurShutter}, {"quality", rs.quality}};
                  });
  registerCommand("render.lightshadows", "render.lightshadows [cache on|off] [atlas <px>] [max <n>]: point/spot light shadow atlas (tiles drawn / kept)",
                  [](auto& a) {
                    auto& rs = engine().rs;
                    for (size_t i = 1; i + 1 < a.size(); i += 2) {
                      if (a[i] == "cache") rs.lightShadowCache = a[i + 1] == "on" || a[i + 1] == "1";
                      else if (a[i] == "atlas") rs.lightShadowAtlas = std::stoi(a[i + 1]);
                      else if (a[i] == "max") rs.lightShadowMax = std::stoi(a[i + 1]);
                    }
                    json j = lightShadowStats();
                    j["cache"] = rs.lightShadowCache, j["atlas"] = rs.lightShadowAtlas, j["max"] = rs.lightShadowMax;
                    return j;
                  });
  // a model-heavy scene for measurements: n copies of a model on the ground in front of the camera (a grid with jitter,
  // random turns and sizes), each its own entity with a MeshRenderer
  registerCommand("render.bench.models",
                  "render.bench.models <count> [model=data/samples/Lantern/Lantern.glb] [spacing m=4] [scale=1]: copies of a "
                  "model on the ground ahead (one entity each, under 'Bench'); render.bench.models clear removes them",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    if (a.size() > 1 && a[1] == "clear") {
                      int n = 0;
                      if (Entity* b = sc.find("Bench")) {
                        sc.destroy(b->id);
                        n = 1;
                      }
                      return json{{"cleared", n}};
                    }
                    int n = a.size() > 1 ? std::stoi(a[1]) : 1000;
                    std::string model = a.size() > 2 ? a[2] : "data/samples/Lantern/Lantern.glb";
                    double sp = a.size() > 3 ? std::stod(a[3]) : 4.0;
                    float scale = a.size() > 4 ? std::stof(a[4]) : 1.0f;
                    const Camera& c = en.editorCam;
                    u32 frame = sc.planetAt(c.pos);
                    WorldXf fx = sc.world(frame);
                    dvec3 up = frame ? glm::normalize(c.pos - fx.pos) : fx.rot * dvec3(0, 1, 0);
                    for (auto& [id, e] : sc.entities())
                      if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) up = sc.world(e.get()).rot * dvec3(0, 1, 0);
                    dvec3 fw = c.forward() - up * glm::dot(c.forward(), up);
                    fw = glm::length(fw) > 1e-3 ? glm::normalize(fw) : glm::normalize(glm::cross(up, dvec3(1, 0, 0)));
                    dvec3 rt = glm::cross(fw, up);
                    Entity* root = sc.create("Bench", 0);
                    int side = (int)std::ceil(std::sqrt((double)n));
                    Rng rng(7);
                    int made = 0;
                    for (int i = 0; i < n; i++) {
                      int gx = i % side, gz = i / side;
                      dvec3 p = c.pos + fw * (8.0 + gz * sp + rng.range(-0.4, 0.4) * sp) + rt * ((gx - side * 0.5) * sp + rng.range(-0.4, 0.4) * sp);
                      dvec3 hit, nrm;
                      u32 hitId = 0;
                      if (!en.raycastWorld(p + up * 400.0, -up, 1200.0, hit, nrm, hitId)) continue;
                      Entity* e = sc.create("b", root->id);
                      e->pos = hit;
                      e->rot = glm::angleAxis(rng.range(0, TAU), up) * glm::rotation(dvec3(0, 1, 0), up);
                      float s = scale * (float)rng.range(0.8, 1.25);
                      e->scale = vec3(s);
                      auto* mr = sc.add<MeshRenderer>(e);
                      mr->model = model;
                      mr->resolve();
                      made++;
                    }
                    return json{{"made", made}, {"model", model}};
                  });
  registerCommand("render.occlusion", "render.occlusion [on|off]: occlusion culling from earlier frames' depth; answers what the last view tested and hid",
                  [](auto& a) {
                    RenderSettings& rs = engine().rs;
                    if (a.size() > 1) rs.occlusionCulling = a[1] == "on" || a[1] == "1";
                    json j = occlusionStats();
                    j["on"] = rs.occlusionCulling;
                    return j;
                  });
  registerCommand("render.lods", "render.lods [on|off] [bias] | impostors on|off: model levels of detail (simplified by size on screen); answers how many instances draw each level",
                  [](auto& a) {
                    RenderSettings& rs = engine().rs;
                    if (a.size() > 1 && a[1] != "impostors") rs.modelLods = a[1] == "on" || a[1] == "1";
                    if (a.size() > 2 && (a[1] == "impostors")) rs.impostors = a[2] == "on" || a[2] == "1";
                    else if (a.size() > 2) rs.lodBias = std::stof(a[2]);
                    json j = pbrLodStats();
                    j["on"] = rs.modelLods;
                    j["bias"] = rs.lodBias;
                    return j;
                  });
  engine().addUpdateHook(flyStep);
  registerCommand("terrain.fly",
                  "terrain.fly <terrain> [speed m/s=300] [seconds=10] [altitude m=150] | status | stop: fly the editor camera over a "
                  "terrain and measure frame times (worst, p99, frames over 16.7 ms) and the LOD selection",
                  [](auto& a) {
                    Fly& F = fly();
                    if (a.size() > 1 && a[1] == "status")
                      return F.on ? json{{"running", true}, {"t", F.t}, {"frames", (int)F.frameMs.size()}} : F.result;
                    if (a.size() > 1 && a[1] == "stop") {
                      F.on = false;
                      return json("stopped");
                    }
                    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
                    Terrain* tr = e ? e->get<Terrain>() : nullptr;
                    if (!tr) return fail("terrain.fly <terrain entity> [speed] [seconds] [altitude]");
                    F = Fly{};
                    F.entity = e->id;
                    if (a.size() > 2) F.speed = std::stod(a[2]);
                    if (a.size() > 3) F.seconds = std::stod(a[3]);
                    if (a.size() > 4) F.alt = std::stod(a[4]);
                    WorldXf xf = engine().scene.world(e);
                    dvec3 camL = xf.toLocal(engine().editorCam.pos);
                    if (tr->p.shape == TerrainShape::Plane) {
                      F.start = dvec3(camL.x, 0, camL.z);
                      dvec3 fw = glm::inverse(xf.rot) * engine().editorCam.forward();
                      F.heading = glm::length(dvec3(fw.x, 0, fw.z)) > 0.1 ? glm::normalize(dvec3(fw.x, 0, fw.z)) : dvec3(1, 0, 0);
                    } else {
                      F.dir0 = glm::length(camL) > 1 ? glm::normalize(camL) : dvec3(0, 1, 0);
                      dvec3 fw = glm::inverse(xf.rot) * engine().editorCam.forward();
                      dvec3 ax = glm::cross(F.dir0, fw);
                      F.axis = glm::length(ax) > 1e-3 ? glm::normalize(ax) : glm::normalize(glm::cross(F.dir0, dvec3(0.3, 0.1, 0.9)));
                    }
                    F.on = true;
                    return json{{"started", true}, {"speed", F.speed}, {"seconds", F.seconds}, {"altitude", F.alt}};
                  });
}

}  // namespace kosmos
