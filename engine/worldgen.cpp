// worldgen.cpp: the runtime side of worldgen.h: commands (biome.*, worldgen.*), hot reload of the biome files, and
// registration of the biome scatter manager (worldgen_scatter.cpp), structures (worldgen_struct.cpp) and trees
// (tree.cpp).
#include "worldgen.h"

#include "app.h"
#include "core.h"
#include <filesystem>
#include "scene.h"

namespace kosmos {

void worldgenScatterRegister();   // worldgen_scatter.cpp
void worldgenStructRegister();    // worldgen_struct.cpp
void treeRegister();              // tree.cpp

json worldgenBiomeJson(const PlanetGen& gen, dvec3 p) {
  if (!gen.hasBiomes()) return json();
  BiomeHit h = gen.biome(p);
  auto D = worldgenData();
  if (h.biome < 0 || h.biome >= (int)D->biomes.size()) return json();
  json j{{"name", D->biomes[h.biome].name}, {"blend", h.blend}, {"temperature", h.temperature}, {"humidity", h.humidity}};
  j["second"] = h.second >= 0 && h.second < (int)D->biomes.size() ? json(D->biomes[h.second].name) : json();
  return j;
}

static json fail(const std::string& m) { return json{{"error", m}}; }

// the terrain under the camera / player, and the point on its ground there (terrain-local)
static Entity* viewTerrain(dvec3& local, const std::vector<std::string>& a, size_t argAt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  dvec3 w = en.editorCam.pos;
  if (en.playing() && !en.players.empty())
    if (Entity* pl = sc.get(en.players[0].entity)) w = sc.world(pl).pos;
  if (a.size() >= argAt + 3) w = dvec3(std::stod(a[argAt]), std::stod(a[argAt + 1]), std::stod(a[argAt + 2]));
  Entity* best = nullptr;
  double bd = 1e300;
  for (auto& [id, e] : sc.entities()) {
    Terrain* t = e->get<Terrain>();
    if (!t || !t->rt) continue;
    dvec3 l = sc.world(e.get()).toLocal(w);
    double d = t->p.shape == TerrainShape::Plane ? std::abs(l.y) : std::abs(glm::length(l) - t->p.radius);
    if (d < bd) bd = d, best = e.get(), local = l;
  }
  return best;
}

void registerWorldgen() {
  worldgenData();
  // hot reload: the files' times, checked once a second; terrains regenerate when the data changes (each generator
  // holds the data version it was made with)
  engine().addUpdateHook([](double) {
    static double nextCheck = 0;
    static std::string stamp;
    if (nowSeconds() > nextCheck) {
      nextCheck = nowSeconds() + 1.0;
      std::string st;
      std::error_code ec;
      auto add = [&](const std::string& f) {
        auto t = std::filesystem::last_write_time(f, ec);
        if (!ec) st += f + strf(":%lld;", (long long)t.time_since_epoch().count());
      };
      add(paths::data("biomes.json"));
      if (!paths::project().empty())
        for (auto& f : listDir(paths::projectFile("data/biomes"))) add(paths::projectFile("data/biomes/" + f));
      if (stamp.empty()) stamp = st;
      else if (st != stamp) stamp = st, worldgenReload();
    }
    static u64 seen = 0;
    u64 v = worldgenVersion();
    if (v == seen) return;
    bool first = seen == 0;
    seen = v;
    if (first) return;
    for (auto& [id, e] : engine().scene.entities())
      if (Terrain* t = e->get<Terrain>(); t && t->rt && t->p.genVersion >= 2 && t->rt->gen().dataVersion() != v) t->rt->setParams(t->p);
    KLOG("worldgen: data reloaded (version %llu)", (unsigned long long)v);
  });
  registerCommand("worldgen.reload", "worldgen.reload: read data/biomes.json and the project's data/biomes/*.json again", [](auto&) {
    worldgenReload();
    auto D = worldgenData();
    return json{{"biomes", D->biomes.size()}, {"ores", D->ores.size()}, {"caveBiomes", D->caveBiomes.size()}, {"structures", D->structures.size()},
                {"strata", D->strata.size()}, {"materials", materials().count()}};
  });
  registerCommand("biome.list", "biome.list: the loaded biomes, ores, cave biomes and structures", [](auto&) {
    auto D = worldgenData();
    json b = json::array(), o = json::array(), c = json::array(), s = json::array();
    for (auto& x : D->biomes)
      b.push_back({{"name", x.name}, {"temperature", {x.temperature.x, x.temperature.y}}, {"humidity", {x.humidity.x, x.humidity.y}},
                   {"top", materialName(x.top)}, {"scatter", x.scatter.size()}});
    for (auto& x : D->ores) o.push_back({{"name", x.name}, {"material", materialName(x.material)}, {"depth", {x.depth.x, x.depth.y}}, {"tiers", {x.tiers.x, x.tiers.y}}});
    for (auto& x : D->caveBiomes) c.push_back({{"name", x.name}, {"depth", {x.depth.x, x.depth.y}}, {"scatter", x.scatter.size()}});
    for (auto& x : D->structures) s.push_back({{"name", x.name}, {"underground", x.underground}, {"spacing", x.spacing}, {"rooms", x.rooms.size()}});
    return json{{"biomes", b}, {"ores", o}, {"caveBiomes", c}, {"structures", s}};
  });
  registerCommand("biome.at", "biome.at [x y z]: the biome, ground material and climate under the camera/player (or a world point)", [](auto& a) {
    dvec3 l;
    Entity* e = viewTerrain(l, a, 1);
    if (!e) return fail("no terrain");
    Terrain* t = e->get<Terrain>();
    dvec3 g = t->rt->groundBelow(l);
    json j{{"terrain", e->name}, {"genVersion", t->p.genVersion}, {"tier", t->p.tier}};
    j["biome"] = worldgenBiomeJson(t->rt->gen(), g);
    j["material"] = materialName(t->rt->materialAt(g));
    j["altitude"] = t->rt->gen().altitude(g);
    return j;
  });
  registerCommand("worldgen.column", "worldgen.column [depth=60] [step=1]: the materials straight down from the ground under the camera/player",
                  [](auto& a) {
                    dvec3 l;
                    Entity* e = viewTerrain(l, a, 3);
                    if (!e) return fail("no terrain");
                    Terrain* t = e->get<Terrain>();
                    double depth = a.size() > 1 ? std::stod(a[1]) : 60, step = a.size() > 2 ? std::max(0.1, std::stod(a[2])) : 1.0;
                    dvec3 g = t->rt->groundBelow(l), up = t->rt->upAt(g);
                    json col = json::array();
                    std::string last;
                    for (double d = 0.2; d <= depth; d += step) {
                      dvec3 p = g - up * d;
                      bool air = t->rt->density(p) > 0;
                      std::string m = air ? "air" : materialName(t->rt->gen().materialAt(p, nullptr));
                      if (m != last) col.push_back({{"from", d}, {"material", m}}), last = m;
                    }
                    return json{{"terrain", e->name}, {"column", col}};
                  });
  registerCommand("worldgen.ores", "worldgen.ores [radius=24] [depth=40]: count ore samples in a box under the camera/player (by material)",
                  [](auto& a) {
                    dvec3 l;
                    Entity* e = viewTerrain(l, a, 3);
                    if (!e) return fail("no terrain");
                    Terrain* t = e->get<Terrain>();
                    double r = a.size() > 1 ? std::stod(a[1]) : 24, depth = a.size() > 2 ? std::stod(a[2]) : 40;
                    dvec3 g = t->rt->groundBelow(l), up = t->rt->upAt(g);
                    dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
                    std::map<std::string, int> n;
                    int total = 0;
                    double t0 = nowSeconds();
                    for (double y = 1; y < depth; y += 1)
                      for (double x = -r; x <= r; x += 1)
                        for (double z = -r; z <= r; z += 1) {
                          dvec3 p = g - up * y + e1 * x + e2 * z;
                          u8 m = t->rt->gen().materialAt(p, nullptr);
                          total++;
                          if (materials()[m].ore) n[materialName(m)]++;
                        }
                    json j{{"terrain", e->name}, {"tier", t->p.tier}, {"samples", total}, {"ms", (nowSeconds() - t0) * 1000}};
                    for (auto& [k, v] : n) j["ores"][k] = v;
                    return j;
                  });
  registerCommand("worldgen.bench", "worldgen.bench [chunks=64]: chunk generation time (level 0 and 2) on this terrain with and without biomes",
                  [](auto& a) {
                    dvec3 l;
                    Entity* e = viewTerrain(l, a, 2);
                    if (!e) return fail("no terrain");
                    Terrain* t = e->get<Terrain>();
                    int n = a.size() > 1 ? std::max(4, std::stoi(a[1])) : 64;
                    dvec3 g = t->rt->groundBelow(l);
                    json out;
                    for (int v : {1, 2}) {
                      PlanetParams P = t->p;
                      P.genVersion = v;
                      PlanetGen G(P);
                      for (int level : {0, 2}) {
                        float vox = P.voxel * float(1 << level);
                        double cs = CHUNK * (double)vox;
                        VoxelSamples s;
                        double t0 = nowSeconds();
                        int surf = 0;
                        for (int i = 0; i < n; i++) {
                          dvec3 o = glm::floor(g / cs) * cs + dvec3((i % 4) - 2, ((i / 4) % 4) - 2, (i / 16) - 2) * cs;
                          surf += G.fillChunk(s, o, vox, nullptr, true);
                        }
                        out[strf("gen%d_L%d_msPerChunk", v, level)] = (nowSeconds() - t0) * 1000 / n;
                        out[strf("gen%d_L%d_surface", v, level)] = surf;
                      }
                    }
                    return out;
                  });
  registerCommand("biome.find", "biome.find <biome> [terrain] [altitude m=2]: put the editor camera over that biome (the sunlit side first; planets)",
                  [](auto& a) {
                    if (a.size() < 2) return fail("biome.find <biome> [terrain] [altitude]");
                    Scene& sc = engine().scene;
                    std::vector<Entity*> ts;
                    for (auto& [id, e] : sc.entities())
                      if (Terrain* t = e->get<Terrain>(); t && t->rt && t->p.shape == TerrainShape::Sphere && (a.size() < 3 || a[2] == "*" || e->name == a[2])) ts.push_back(e.get());
                    double alt = a.size() > 3 ? std::stod(a[3]) : 2.0;
                    auto D = worldgenData();
                    int want = D->find(a[1]);
                    if (want < 0) return fail("unknown biome " + a[1]);
                    for (Entity* e : ts) {
                      Terrain* t = e->get<Terrain>();
                      WorldXf xf = sc.world(e);
                      dvec3 toSun(0, 1, 0);
                      for (auto& [sid, se] : sc.entities())
                        if (se->get<Star>()) toSun = glm::normalize(xf.toLocal(sc.world(se.get()).pos));
                      double best = -2;
                      dvec3 bd(0);
                      const int N = 3000;
                      for (int i = 0; i < N; i++) {   // a Fibonacci sphere
                        double y = 1 - (i + 0.5) * 2.0 / N, r = std::sqrt(1 - y * y), ph = i * 2.399963229728653;
                        dvec3 d(std::cos(ph) * r, y, std::sin(ph) * r);
                        double sun = glm::dot(d, toSun);
                        if (sun < best) continue;
                        BiomeHit h = t->rt->gen().biome(d * t->p.radius);
                        if (h.biome != want || h.blend > 0.25f) continue;
                        if (t->p.ocean && t->rt->gen().height(d) < t->p.seaLevel + 1) continue;
                        // a little off the sub-solar point (the light comes from the side)
                        double score = 1 - std::abs(sun - 0.8);
                        if (score > best) best = score, bd = d;
                      }
                      if (best < -1) continue;
                      double lat = glm::degrees(std::asin(std::clamp(bd.y, -1.0, 1.0))), lon = glm::degrees(std::atan2(bd.z, bd.x));
                      json r = runCommand(strf("cam.goto \"%s\" %g %g %g", e->name.c_str(), alt, lat, lon));
                      return json{{"terrain", e->name}, {"lat", lat}, {"lon", lon}, {"sun", glm::dot(bd, toSun)}, {"goto", r}};
                    }
                    return fail("not found on a sunlit side");
                  });
  registerCommand("worldgen.cavecam", "worldgen.cavecam [min height m=5] [range m=60]: put the editor camera in the biggest open cave near the camera/player (tests)",
                  [](auto& a) {
                    dvec3 l;
                    Entity* e = viewTerrain(l, a, 99);
                    if (!e) return fail("no terrain");
                    Terrain* t = e->get<Terrain>();
                    double minH = a.size() > 1 ? std::stod(a[1]) : 5, range = a.size() > 2 ? std::stod(a[2]) : 60;
                    dvec3 g = t->rt->groundBelow(l), up = t->rt->upAt(g);
                    dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
                    double best = 0;
                    dvec3 bp(0);
                    for (double x = -range; x <= range; x += 6)
                      for (double z = -range; z <= range; z += 6) {
                        dvec3 c = t->rt->groundBelow(g + e1 * x + e2 * z);
                        double top = -1;
                        for (double d = 6; d < t->p.maxDepth; d += 1) {
                          bool air = t->rt->density(c - up * d) > 0;
                          if (air && top < 0) top = d;
                          if (!air && top >= 0) {
                            double h = d - top;
                            if (h > best && h >= minH) best = h, bp = c - up * (d - 1.7);
                            top = -1;
                          }
                        }
                      }
                    if (best <= 0) return fail("no cave that tall here");
                    Engine& en = engine();
                    WorldXf xf = en.scene.world(e);
                    dvec3 wp = xf.toWorld(bp), wu = xf.rot * up, wf = xf.rot * e1;
                    en.editorCam.pos = wp;
                    en.editorCam.rot = glm::quatLookAt(glm::normalize(wf), glm::normalize(wu));
                    return json{{"terrain", e->name}, {"height", best}, {"depth", glm::length(g - bp)}};
                  });
  worldgenScatterRegister();
  worldgenStructRegister();
  treeRegister();
}

}  // namespace kosmos
