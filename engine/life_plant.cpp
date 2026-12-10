// life_plant.cpp: the Plant component (one procedural plant on its own: previews, gardens, prefabs), the Scatter
// species provider (meshes and the biome niche test for Flora layers) and the flora commands: life.climate,
// life.flora, life.populate (life.h). The species and their meshes are in life_flora.cpp.
#include <algorithm>
#include <mutex>

#include "app.h"
#include "life_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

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
                          if (a[2] == floraFormName((FloraForm)i)) f = (FloraForm)i;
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
