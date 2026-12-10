// worldgen_scatter.cpp: the biome scatter manager. For every generator-2 terrain with biomes it owns one Scatter layer
// per biome scatter entry (per model when an entry lists several), restricted to that biome (an early biome test per
// tile and candidate, then the biome's own ground material), and the cave biomes' layers on cave floors. The layers
// are not scene entities: they are built from the data (worldgen.h), rebuilt when it changes, and drawn and collided
// like any Scatter (wind from env::, colliders near players). Trees (entries with "tree") are choppable: tree.cpp
// promotes their instances to entities.
#include <algorithm>

#include "app.h"
#include "life.h"
#include "scene.h"
#include "world.h"
#include "worldgen.h"

namespace kosmos {

std::string worldgenMeshPath(const Scatter& s, const PlanetParams& P);   // tree.cpp
struct WgLayer {
  std::unique_ptr<Scatter> s;
  int biome = -1, cave = -1;
  std::string name;
  json tree;                     // choppable (Tree fields)
  std::string model;             // Model layers: the model (or prefab) they draw
  std::string prefab;            // the prefab the entry named (promotion spawns it)
  double ms = 0;                 // main-thread update time (smoothed)
  double acc = 0;                // time since its last update
};
struct WgTerrain {
  u64 key = 0;
  std::vector<WgLayer> layers;
  std::shared_ptr<std::unordered_set<u64>> hidden = std::make_shared<std::unordered_set<u64>>();
  std::unordered_map<u64, dvec3> hiddenPos;
};
static std::unordered_map<u32, WgTerrain>& terrains() {
  static std::unordered_map<u32, WgTerrain> m;
  return m;
}

// a prefab's first model (its first MeshRenderer), so prefabs can be scattered as instanced models
static std::string prefabModel(const std::string& path) {
  if (!path.ends_with(".json")) return path;
  json j;
  std::string full = isAbsPath(path) ? path : paths::projectFile(path);
  if (!loadJson(full, j)) return "";
  for (auto& e : j.value("entities", json::array()))
    if (e.contains("components") && e["components"].contains("MeshRenderer"))
      return e["components"]["MeshRenderer"].value("model", std::string());
  return "";
}

static ScatterCollider colliderOf(const std::string& c, ScatterCollider def) {
  return c == "none" ? ScatterCollider::None : c == "trunk" ? ScatterCollider::Trunk : c == "sphere" ? ScatterCollider::Sphere : c == "box" ? ScatterCollider::Box : def;
}

static void buildLayer(WgTerrain& T, Entity* te, const Climate& clim, const PlanetParams& P, const WgScatter& e, int biome, int cave,
                       const std::string& owner, int idx) {
  std::vector<std::string> models = e.models;
  if (models.empty()) models.push_back("");
  for (size_t mi = 0; mi < models.size(); mi++) {
    auto s = std::make_unique<Scatter>();
    Scatter& L = *s;
    u64 seed = hashCombine(hashString(owner), (u64)idx * 31 + mi);
    if (!models[mi].empty()) {
      scatterPreset(L, ScatterKind::Model);
      L.model = wgAssetPath(prefabModel(models[mi]));
      if (L.model.empty()) {
        KWARN("worldgen: %s: no model in '%s'", owner.c_str(), models[mi].c_str());
        continue;
      }
      L.collider = ScatterCollider::None;
    } else if (!e.flora.empty()) {
      std::string id = e.flora + ":" + std::to_string(hashCombine(P.seed, seed) % 1000000000ULL);
      FloraSpecies sp = lifeFloraSpecies(id, clim);
      lifeFloraLayer(L, sp);
    } else {
      const std::string& k = e.kind;
      ScatterKind kind = k == "bush" ? ScatterKind::Bush : k == "conifer" ? ScatterKind::Conifer : k == "tree" || k == "broadleaf" ? ScatterKind::Broadleaf
                         : k == "rock" ? ScatterKind::Rock : ScatterKind::Grass;
      scatterPreset(L, kind);
    }
    L.seed = seed % 1000000007ULL;
    L.density = std::max(0.0f, e.density) / (float)models.size();
    L.maxDistance = e.maxDistance;
    L.fadeStart = e.fadeStart;
    L.lodDistance = e.lodDistance;
    L.noiseScale = e.cluster, L.noiseThreshold = e.clusterThreshold, L.noiseFalloff = e.clusterFalloff;
    L.minSlope = e.slope.x, L.maxSlope = e.slope.y;
    L.minAltitude = e.altitude.x, L.maxAltitude = e.altitude.y;
    L.scaleMin = e.scale.x, L.scaleMax = std::max(e.scale.x, e.scale.y);
    L.randomYaw = e.randomYaw;
    if (e.raw.contains("align")) L.alignToNormal = e.align;
    if (e.raw.contains("sink")) L.sink = e.sink;
    L.color = e.tint;
    L.colorVariation = e.colorVariation;
    if (e.hasShadows) L.castShadows = e.shadows;
    if (e.wind >= 0) L.wind = e.wind;
    else if (L.kind == ScatterKind::Model) L.wind = 0.6f;   // game models sway too (by height: swayHeight)
    if (e.stiffness > 0) L.wind *= std::max(0.0f, 1 - e.stiffness);
    // glTF models sway by height: small things (grass, flowers) fully at their own size, trees from the crown
    L.swayHeight = e.raw.value("swayHeight", L.kind == ScatterKind::Model ? (e.kind == "tree" || e.kind == "conifer" || e.kind == "palm" ? 6.0f : 0.6f) : 0.0f);
    if (!e.collider.empty()) L.collider = colliderOf(e.collider, L.collider);
    if (e.raw.contains("colliderRadius")) L.colliderRadius = e.colliderRadius;
    if (e.raw.contains("colliderHeight")) L.colliderHeight = e.colliderHeight;
    if (!e.tree.is_null() && L.collider == ScatterCollider::None) L.collider = ScatterCollider::Trunk;
    L.aboveWater = true;
    L.niche = false;   // the biome decides, not the species' own climate niche
    L.biome = biome;
    if (cave >= 0) {
      const WgCaveBiome& C = worldgenData()->caveBiomes[cave];
      L.cave = true, L.caveDepth = C.depth;
      L.materials = "";
      // cave biomes share the underground by regions: this layer grows where its region noise is high
      L.noiseScale = C.region, L.noiseThreshold = 1 - 2 * std::clamp(C.share, 0.05f, 0.95f) - 0.0f, L.noiseFalloff = 0.15f;
      L.noiseThreshold = std::clamp(L.noiseThreshold * 0.6f, -0.9f, 0.9f);
    } else {
      const WgBiome& B = worldgenData()->biomes[biome];
      L.materials = materialName(B.top);
      if (e.kind == "rock" || L.kind == ScatterKind::Rock) L.materials += "," + materialName(B.sub);
    }
    L.entity = te;
    L.onAdd(engine().scene);
    L.hidden = T.hidden;
    WgLayer W;
    W.s = std::move(s);
    W.biome = biome, W.cave = cave;
    W.name = owner + "/" + std::to_string(idx) + (models.size() > 1 ? "/" + std::to_string(mi) : "");
    W.tree = e.tree;
    W.model = W.s->model;
    W.prefab = models[mi].ends_with(".json") ? wgAssetPath(models[mi]) : "";
    if (W.model.empty()) W.model = worldgenMeshPath(*W.s, P);   // procedural: served as a model (tree.cpp)
    T.layers.push_back(std::move(W));
  }
}

static void rebuild(WgTerrain& T, Entity* te, Terrain& t) {
  T.layers.clear();
  T.hidden = std::make_shared<std::unordered_set<u64>>();
  for (auto& [id, p] : T.hiddenPos) T.hidden->insert(id);
  auto D = worldgenData();
  const PlanetParams& P = t.p;
  Climate clim = lifeClimateOf(engine().scene, te->id);
  std::vector<std::string> only;
  {
    std::string cur;
    for (char c : P.biomes + ",") {
      if (c == ',' || c == ' ') {
        if (!cur.empty()) only.push_back(cur);
        cur.clear();
      } else cur += c;
    }
  }
  for (int i = 0; i < (int)D->biomes.size(); i++) {
    const WgBiome& B = D->biomes[i];
    if (!only.empty() && std::find(only.begin(), only.end(), B.name) == only.end()) continue;
    if (B.beach && !P.ocean) continue;
    for (int k = 0; k < (int)B.scatter.size(); k++) buildLayer(T, te, clim, P, B.scatter[k], i, -1, B.name, k);
  }
  if (P.caves > 0 || P.caverns > 0)
    for (int i = 0; i < (int)D->caveBiomes.size(); i++)
      for (int k = 0; k < (int)D->caveBiomes[i].scatter.size(); k++)
        buildLayer(T, te, clim, P, D->caveBiomes[i].scatter[k], -1, i, "cave:" + D->caveBiomes[i].name, k);
}

static double g_scatterMs = 0;
static void updateAll(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  double t0 = nowSeconds();
  auto& M = terrains();
  for (auto it = M.begin(); it != M.end();) {   // terrains that went (or stopped wanting biomes)
    Entity* e = sc.get(it->first);
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t || !t->rt || !t->rt->gen().hasBiomes()) it = M.erase(it);
    else ++it;
  }
  for (auto& [id, e] : sc.entities()) {
    Terrain* t = e->get<Terrain>();
    if (!t || !t->rt || !t->rt->gen().hasBiomes() || !e->enabled) continue;
    u64 key = hashCombine(hashCombine(t->rt->gen().dataVersion(), t->p.seed), hashString(t->p.biomes) + (t->p.ocean ? 1 : 0) + u64(t->p.caves > 0) * 2 +
                                                                                     u64(t->p.caverns > 0) * 4 + hashString(t->p.toJson().dump()) * 0);
    WgTerrain& T = M[id];
    if (T.key != key) {
      T.key = key;
      rebuild(T, e.get(), *t);
    }
    // cave layers only while a viewer is underground on this terrain
    bool under = false;
    WorldXf xf = sc.world(e.get());
    for (auto& v : sc.lodViewers) {
      dvec3 l = xf.toLocal(v);
      double alt = t->rt->gen().altitude(l);
      dvec3 q = t->p.shape == TerrainShape::Plane ? dvec3(l.x, 0, l.z) : glm::normalize(l) * t->p.radius;
      if (alt < t->rt->gen().heightAt(q) - 3) under = true;
    }
    // each layer every 4th frame, staggered (drawing reads the tiles every frame; placement runs on jobs anyway);
    // choppable layers with colliders every frame while playing (players walk into them)
    static u64 frame = 0;
    frame++;
    int li = 0;
    for (auto& L : T.layers) {
      li++;
      if (L.cave >= 0 && !under) continue;
      bool every = sc.playing && L.s->collider != ScatterCollider::None;
      L.acc += dt;
      if (!every && (frame + li) % 4 != 0) continue;
      double ldt = L.acc;
      L.acc = 0;
      L.s->entity = e.get();
      double l0 = nowSeconds();
      L.s->update(sc, ldt);
      L.ms = L.ms * 0.95 + (nowSeconds() - l0) * 1000 * 0.05;
    }
  }
  g_scatterMs = g_scatterMs * 0.95 + (nowSeconds() - t0) * 1000 * 0.05;
}

// tree.cpp: the choppable layers of a terrain and hiding of promoted instances
struct WgTreeLayer { Scatter* s; json tree; std::string model, prefab, name; };
void worldgenTreeLayers(u32 terrain, std::vector<WgTreeLayer>& out) {
  auto it = terrains().find(terrain);
  if (it == terrains().end()) return;
  for (auto& L : it->second.layers)
    if (!L.tree.is_null()) out.push_back({L.s.get(), L.tree, L.model, L.prefab, L.name});
}
// the instances promoted to entities (Tree.source of the terrain's trees): hidden from the layers; only the tiles round
// the ones that came or went regenerate
void worldgenSyncHidden(u32 terrain, const std::unordered_map<u64, dvec3>& ids) {
  auto it = terrains().find(terrain);
  if (it == terrains().end()) return;
  WgTerrain& T = it->second;
  std::vector<dvec3> changed;
  for (auto& [id, p] : ids) if (!T.hiddenPos.count(id)) changed.push_back(p);
  for (auto& [id, p] : T.hiddenPos) if (!ids.count(id)) changed.push_back(p);
  if (changed.empty()) return;
  T.hiddenPos = ids;
  auto h = std::make_shared<std::unordered_set<u64>>();
  for (auto& [id, p] : ids) h->insert(id);
  T.hidden = h;
  for (auto& L : T.layers) {
    L.s->hidden = h;
    for (dvec3 p : changed) scatterRefresh(*L.s, p - dvec3(1), p + dvec3(1));
  }
}

void worldgenScatterRegister() {
  engine().addUpdateHook(updateAll);
  // free the layers (their GPU meshes) while GL is alive: as a function-static map they were destroyed at exit, after
  // the context, and deleting their buffers crashed every quit
  engine().addShutdownHook([] { terrains().clear(); });
  registerCommand("biome.scatter", "biome.scatter: the biome scatter layers per terrain (instances, tiles, placement ms) and the manager's main-thread cost",
                  [](auto&) {
                    json out{{"managerMs", g_scatterMs}};
                    for (auto& [id, T] : terrains()) {
                      Entity* e = engine().scene.get(id);
                      json ls = json::array();
                      int total = 0;
                      for (auto& L : T.layers) {
                        total += L.s->instances;
                        if (L.s->instances || L.s->tiles)
                          ls.push_back({{"layer", L.name}, {"kind", (int)L.s->kind}, {"instances", L.s->instances}, {"tiles", L.s->tiles},
                                        {"genMs", L.s->rt ? scatterGenMs(*L.s) : 0.0}, {"updateMs", L.ms}});
                      }
                      out["terrains"][e ? e->name : std::to_string(id)] = {{"layers", T.layers.size()}, {"instances", total}, {"hidden", T.hidden->size()}, {"active", ls}};
                    }
                    return out;
                  });
}

}  // namespace kosmos
