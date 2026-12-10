// scene.cpp: reflection helpers, the built-in components, behaviours and the Scene. See scene.h.
#include "scene.h"

#include "crash.h"
#include "graphics.h"
#include "terrain_edits.h"

#include <algorithm>
#include <list>
#include <random>

namespace kosmos {

// ---- reflection -----------------------------------------------------------------------------------------------------
Field makeField(const char* path, FieldType t, std::function<void*(void*)> p, float mn, float mx, const char* tip) {
  Field f;
  std::string s(path);
  auto dot = s.find_last_of('.');
  f.name = dot == std::string::npos ? s : s.substr(dot + 1);
  f.type = t;
  f.ptr = std::move(p);
  f.min = mn;
  f.max = mx;
  f.tip = tip ? tip : "";
  return f;
}
Field enumField(Field f, std::vector<std::string> names) {
  f.type = FieldType::Enum;
  f.enumNames = std::move(names);
  return f;
}
Field inGroup(Field f, const char* g) {
  f.group = g;
  return f;
}
Field assetField(Field f, const char* kinds) {
  f.hint = std::string("asset:") + kinds;
  return f;
}
Field entityField(Field f) {
  f.hint = "entity";
  return f;
}
PropSpec propSpec(const std::string& name, json def, const std::string& tip, float mn, float mx, const std::string& type) {
  PropSpec p;
  p.name = name;
  p.def = std::move(def);
  p.tip = tip;
  p.min = mn;
  p.max = mx;
  p.type = type;
  return p;
}

json fieldGet(void* c, const Field& f) {
  void* p = f.ptr(c);
  switch (f.type) {
    case FieldType::Bool: return *(bool*)p;
    case FieldType::Int: return *(int*)p;
    case FieldType::Enum: return f.enumNames.empty() ? json(*(u8*)p) : json(f.enumNames[std::min<size_t>(*(u8*)p, f.enumNames.size() - 1)]);
    case FieldType::Float: return *(float*)p;
    case FieldType::Double:
    case FieldType::Angle: return *(double*)p;
    case FieldType::U64: return *(u64*)p;
    case FieldType::Vec3:
    case FieldType::Color: { vec3 v = *(vec3*)p; return json::array({v.x, v.y, v.z}); }
    case FieldType::DVec3: { dvec3 v = *(dvec3*)p; return json::array({v.x, v.y, v.z}); }
    case FieldType::String: return *(std::string*)p;
  }
  return nullptr;
}

bool fieldSet(void* c, const Field& f, const json& v) {
  void* p = f.ptr(c);
  try {
    switch (f.type) {
      case FieldType::Bool: *(bool*)p = v.is_boolean() ? v.get<bool>() : v.get<double>() != 0; break;
      case FieldType::Int: *(int*)p = v.get<int>(); break;
      case FieldType::Enum:
        if (v.is_string()) {
          auto it = std::find(f.enumNames.begin(), f.enumNames.end(), v.get<std::string>());
          if (it == f.enumNames.end()) return false;
          *(u8*)p = (u8)(it - f.enumNames.begin());
        } else *(u8*)p = (u8)v.get<int>();
        break;
      case FieldType::Float: *(float*)p = v.get<float>(); break;
      case FieldType::Double:
      case FieldType::Angle: *(double*)p = v.get<double>(); break;
      case FieldType::U64: *(u64*)p = v.is_string() ? std::stoull(v.get<std::string>()) : v.get<u64>(); break;
      case FieldType::Vec3:
      case FieldType::Color: *(vec3*)p = vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>()); break;
      case FieldType::DVec3: *(dvec3*)p = dvec3(v[0].get<double>(), v[1].get<double>(), v[2].get<double>()); break;
      case FieldType::String: *(std::string*)p = v.get<std::string>(); break;
    }
    return true;
  } catch (std::exception&) {
    return false;
  }
}

static std::vector<ComponentType>& typeList() {
  static std::vector<ComponentType> v;
  return v;
}
void registerComponentType(ComponentType t) {
  t.module = currentModule();
  auto& v = typeList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& x) { return x.name == t.name; }), v.end());
  v.push_back(std::move(t));
}
const std::vector<ComponentType>& componentTypes() { return typeList(); }
const ComponentType* componentType(const std::string& name) {
  for (auto& t : typeList())
    if (t.name == name) return &t;
  return nullptr;
}
void dropModuleComponentTypes(int m) {
  auto& v = typeList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& x) { return x.module == m; }), v.end());
}

static std::vector<Behaviour>& behList() {
  static std::vector<Behaviour> v;
  return v;
}
void registerBehaviour(Behaviour b) {
  b = crash::guardBehaviour(std::move(b));   // a throw switches it off for that entity instead of ending the editor
  b.module = currentModule();
  auto& v = behList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& x) { return x.name == b.name; }), v.end());
  v.push_back(std::move(b));
}
static std::function<const Behaviour*(const std::string&)> g_behResolver;
void setBehaviourResolver(std::function<const Behaviour*(const std::string&)> fn) { g_behResolver = std::move(fn); }
const Behaviour* findBehaviour(const std::string& name) {
  for (auto& b : behList())
    if (b.name == name) return &b;
  return g_behResolver ? g_behResolver(name) : nullptr;
}
const std::vector<Behaviour>& behaviours() { return behList(); }
void dropModuleBehaviours(int m) {
  auto& v = behList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& x) { return x.module == m; }), v.end());
}

// ---- components -----------------------------------------------------------------------------------------------------
dvec3 Body::gravityAt(dvec3 local) const {
  double r = glm::length(local);
  if (r < 1e-9) return dvec3(0);
  // outside: inverse square; inside (dug down into it): a body of even density pulls less the deeper you go, falling
  // off linearly to nothing at the centre (it used to grow toward 4x at half depth)
  double g = r >= radius || radius <= 0 ? mu / (r * r) : mu * r / (radius * radius * radius);
  return -local / r * g;
}

void Body::update(Scene& s, double dt) {
  if (!entity) return;
  Entity* par = s.get(entity->parent);
  Body* pb = par ? par->get<Body>() : nullptr;
  if (pb && onRails) entity->pos = orbit.position(s.time, pb->mu);
  entity->rot = spin.rotation(s.time);
}

void Terrain::onAdd(Scene&) {
  rt = std::make_unique<PlanetTerrain>();
  if (entity && p.shape == TerrainShape::Sphere)
    if (auto* b = entity->get<Body>()) p.radius = b->radius;
  rt->setParams(p);
}
void Terrain::onEdited(Scene&, const Field&) {
  if (entity && p.shape == TerrainShape::Sphere)
    if (auto* b = entity->get<Body>()) b->radius = p.radius;
  rt->setParams(p);
}

double DayCycle::now(const Scene& s) const { return std::fmod(timeOfDay + s.time / std::max(1.0, dayLength), 1.0); }
void DayCycle::update(Scene& s, double) {
  if (!entity) return;
  double th = TAU * (now(s) - 0.25);   // 0 at sunrise (east), pi/2 at noon (overhead)
  dvec3 dir(std::cos(th), std::sin(th), 0);
  dir = glm::angleAxis(tilt, dvec3(1, 0, 0)) * dir;
  entity->pos = dir * distance;
}
void Terrain::update(Scene& s, double) {
  KPROFILE("terrain");
  if (!rt || !entity) return;
  WorldXf xf = s.world(entity);
  std::vector<dvec3> lod, phys;
  for (auto& v : s.lodViewers) lod.push_back(xf.toLocal(v));
  rt->streamViewers.clear();   // (anchors: detail requested round them, never drawn from them)
  for (auto& v : s.streamViewers) rt->streamViewers.push_back(xf.toLocal(v));
  for (auto& [frame, local] : s.physicsViewers)
    if (frame == entity->id) phys.push_back(local);
  rt->update(lod, phys, s.playing && s.activeFrame == entity->id && physics().ready());
}
// ---- saving what a terrain's edits made ----------------------------------------------------------------------------------
// Live edits: a short log is a JSON array ("edits", readable and diffable in project scenes, the old format); a longer
// one is 32-byte records ("editLog": base64 of a KED1 blob, which carries the first sequence number). Baked chunks
// (old edits, terrain_bake.cpp): in a world store's region files ("store"), by reference in this process's memory
// snapshots ("bakedRef": undo, play/stop), else in the JSON ("baked": base64 KBC1 blobs).
namespace {
struct LayerRegistry {   // layers memory snapshots point at (the newest few dozen kept alive)
  std::mutex mu;
  std::list<std::shared_ptr<const BakedLayer>> keep;
};
LayerRegistry& layerRegistry() {
  static LayerRegistry r;
  return r;
}
std::string layerRef(const std::shared_ptr<const BakedLayer>& l) {
  auto& R = layerRegistry();
  std::lock_guard lk(R.mu);
  R.keep.remove(l);
  R.keep.push_front(l);
  while (R.keep.size() > 48) R.keep.pop_back();
  return strf("%llx", (unsigned long long)(uintptr_t)l.get());
}
std::shared_ptr<const BakedLayer> layerFromRef(const std::string& ref) {
  auto& R = layerRegistry();
  std::lock_guard lk(R.mu);
  for (auto& l : R.keep)
    if (strf("%llx", (unsigned long long)(uintptr_t)l.get()) == ref) return l;
  return nullptr;
}
thread_local SaveFor g_saveFor = SaveFor::File;
}  // namespace

SaveFor saveFor() { return g_saveFor; }
SaveScope::SaveScope(SaveFor f) : prev(g_saveFor) { g_saveFor = f; }
SaveScope::~SaveScope() { g_saveFor = prev; }

// (polishA) save filters: entities that come back by themselves stay out of files and world stores
static std::vector<std::function<bool(const Entity&)>>& saveFilters() {
  static std::vector<std::function<bool(const Entity&)>> v;
  return v;
}
void addSaveFilter(std::function<bool(const Entity&)> leaveOut) { saveFilters().push_back(std::move(leaveOut)); }
bool savesEntity(const Scene& sc, const Entity& e) {
  if (saveFor() != SaveFor::File && saveFor() != SaveFor::Store) return true;
  for (const Entity* x = &e; x; x = x->parent ? sc.get(x->parent) : nullptr)
    for (auto& f : saveFilters())
      if (f(*x)) return false;
  return true;
}

void Terrain::save(json& j) const {
  if (!rt) return void(j["edits"] = json::array());
  auto layer = rt->baked();
  bool bakedAny = layer && !layer->chunks.empty();
  if (!bakedAny && rt->editCount() <= 256) j["edits"] = rt->editsToJson();
  else {
    std::vector<u8> blob = rt->logBlob(rt->editBase());
    j["editLog"] = base64Encode(blob.data(), blob.size());
  }
  if (!bakedAny) return;
  j["bakedLineage"] = std::to_string(layer->lineage);
  j["bakedSeq"] = std::to_string(layer->seq);
  if (saveFor() == SaveFor::Store && storeSave && storeSave(*this, j)) return;
  if (saveFor() == SaveFor::Memory) return void(j["bakedRef"] = layerRef(layer));
  j["bakedPlane"] = layer->plane;
  j["bakedVoxel"] = layer->voxel;
  if (saveFor() == SaveFor::Net) {   // the keys only (stubs on the client; regions come when it asks: net_repl.cpp)
    std::vector<u8> keys = layer->keyList();
    return void(j["netBaked"] = base64Encode(keys.data(), keys.size()));
  }
  json a = json::array();
  size_t stubs = 0;
  for (auto& [k, b] : layer->chunks)
    if (b->stub) stubs++;
    else a.push_back(base64Encode(b->blob.data(), b->blob.size()));
  if (stubs) KWARN("terrain: %zu baked chunks of '%s' are not loaded and are not in this save", stubs, entity ? entity->name.c_str() : "?");
  j["baked"] = std::move(a);
}

void Terrain::load(Scene&, const json& j) {
  if (!rt) rt = std::make_unique<PlanetTerrain>();
  std::vector<SdfEdit> edits;
  u64 first = 0;
  if (j.contains("editLog") && j["editLog"].is_string()) {
    std::vector<u8> blob = base64Decode(j["editLog"].get_ref<const std::string&>());
    if (!unpackEditBlob(blob.data(), blob.size(), edits, &first)) KWARN("terrain: damaged edit log in '%s'", entity ? entity->name.c_str() : "?");
  } else if (j.contains("edits") && j["edits"].is_array()) {
    edits.reserve(j["edits"].size());
    for (auto& e : j["edits"]) edits.push_back(SdfEdit::fromJson(e));
  } else if (!j.contains("baked") && !j.contains("bakedRef") && !j.contains("store") && !j.contains("netBaked"))
    return;   // (a component patch without the log: keep it)
  std::shared_ptr<const BakedLayer> layer;
  auto cur = rt->baked();
  u64 lineage = j.contains("bakedLineage") ? std::stoull(j.value("bakedLineage", std::string("0"))) : 0;
  u64 seq = j.contains("bakedSeq") ? std::stoull(j.value("bakedSeq", std::string("0"))) : 0;
  if (cur && lineage && cur->lineage == lineage && cur->seq == seq) layer = cur;   // the same baked ground: keep it (no rebuild)
  else if (j.contains("bakedRef")) {
    layer = layerFromRef(j.value("bakedRef", std::string()));
    if (!layer) KERR("terrain: a memory snapshot's baked ground is gone (%s)", entity ? entity->name.c_str() : "?");
  } else if (j.contains("netBaked") && j["netBaked"].is_string()) {   // a server's: stubs, fetched region by region
    std::vector<u8> keys = base64Decode(j["netBaked"].get_ref<const std::string&>());
    layer = BakedLayer::fromKeyList(keys.data(), keys.size(), lineage ? lineage : newGuid(), seq, j.value("bakedPlane", p.shape == TerrainShape::Plane),
                                    j.value("bakedVoxel", p.voxel));
    if (!j.contains("editLog") && !j.contains("edits")) first = seq;   // (the log's tail comes after the scene: TLOG)
  } else if (j.contains("store")) {   // the world store has the baked ground and the newest live edits (its journal)
    if (!(storeLoad && storeLoad(*this, j, edits, first, layer))) KERR("terrain: no world store holds the ground of '%s'", entity ? entity->name.c_str() : "?");
  } else if (j.contains("baked") && j["baked"].is_array()) {
    auto l = std::make_shared<BakedLayer>();
    l->lineage = lineage ? lineage : newGuid();
    l->seq = seq ? seq : first;
    l->plane = j.value("bakedPlane", p.shape == TerrainShape::Plane);
    l->voxel = j.value("bakedVoxel", p.voxel);
    for (auto& b : j["baked"]) {
      if (!b.is_string()) continue;
      std::vector<u8> d = base64Decode(b.get_ref<const std::string&>());
      if (auto bc = decodeBakedBlob(d.data(), d.size())) l->chunks[terrainNodeKey(l->plane, bc->level, bc->c)] = bc;
    }
    layer = l;
  }
  rt->loadLog(edits, first, layer);
}

// Grid: voxel_runtime.cpp

void RigidBody::onRemove(Scene&) {
  if (body != NO_BODY && physics().ready()) physics().remove(body);
  body = NO_BODY;
}

static const std::vector<std::string> kMotion = {"Static", "Kinematic", "Dynamic"};

void registerBuiltinComponents() {
  {
    ComponentType t{"Body", "Space", "A celestial body: orbit (Kepler), spin, mass.", {}, [] { return std::make_unique<Body>(); }};
    t.fields = {
        enumField(KFIELD(Body, kind, FieldType::Enum), {"Star", "Planet", "Moon", "GasGiant", "Asteroid"}),
        KFIELD(Body, radius, FieldType::Double, 10, 1e6, "metres"),
        KFIELD(Body, mu, FieldType::Double, 0, 0, "gravitational parameter G*M (m^3/s^2)"),
        KFIELD(Body, onRails, FieldType::Bool),
        inGroup(KFIELD(Body, orbit.a, FieldType::Double, 0, 0, "semi-major axis (m)"), "Orbit"),
        inGroup(KFIELD(Body, orbit.e, FieldType::Double, 0, 0.99f, "eccentricity"), "Orbit"),
        inGroup(KFIELD(Body, orbit.inc, FieldType::Angle, -180, 180, "inclination"), "Orbit"),
        inGroup(KFIELD(Body, orbit.lan, FieldType::Angle, 0, 360, "ascending node"), "Orbit"),
        inGroup(KFIELD(Body, orbit.argp, FieldType::Angle, 0, 360, "argument of periapsis"), "Orbit"),
        inGroup(KFIELD(Body, orbit.M0, FieldType::Angle, 0, 360, "mean anomaly at t=0"), "Orbit"),
        inGroup(KFIELD(Body, spin.period, FieldType::Double, 0, 0, "seconds per turn"), "Spin"),
        inGroup(KFIELD(Body, spin.tilt, FieldType::Angle, -90, 90, "axial tilt"), "Spin"),
        inGroup(KFIELD(Body, spin.phase, FieldType::Angle, 0, 360), "Spin"),
    };
    registerComponentType(t);
  }
  {
    ComponentType t{"Terrain", "Space", "Smooth voxel planet surface (edits are saved).", {}, [] { return std::make_unique<Terrain>(); }};
    t.fields = {
        enumField(KFIELD(Terrain, p.shape, FieldType::Enum), {"Sphere (planet)", "Plane (endless flat world)"}),
        enumField(KFIELD(Terrain, p.style, FieldType::Enum), {"Smooth", "Blocks", "Sharp"}),
        KFIELD(Terrain, p.seed, FieldType::U64),
        KFIELD(Terrain, p.genVersion, FieldType::Int, 0, 0, "generator version: old worlds keep theirs (terrain.upgrade moves to the newest)"),
        KFIELD(Terrain, p.radius, FieldType::Double, 100, 50000, "metres (on a plane: the size of continents)"),
        KFIELD(Terrain, p.voxel, FieldType::Float, 0.1f, 2.0f, "finest voxel size (m)"),
        KFIELD(Terrain, p.lodDistance, FieldType::Float, 1.2f, 8.0f, "detail distance (node sizes)"),
        inGroup(KFIELD(Terrain, p.continentFreq, FieldType::Float, 0.2f, 4.0f), "Shape"),
        inGroup(KFIELD(Terrain, p.continentHeight, FieldType::Float, 0, 400), "Shape"),
        inGroup(KFIELD(Terrain, p.mountainFreq, FieldType::Float, 0.2f, 6.0f), "Shape"),
        inGroup(KFIELD(Terrain, p.mountainHeight, FieldType::Float, 0, 800), "Shape"),
        inGroup(KFIELD(Terrain, p.hillHeight, FieldType::Float, 0, 100), "Shape"),
        inGroup(KFIELD(Terrain, p.detailHeight, FieldType::Float, 0, 6), "Shape"),
        inGroup(KFIELD(Terrain, p.warp, FieldType::Float, 0, 2, "cliffs, overhangs, arches"), "Shape"),
        inGroup(KFIELD(Terrain, p.maxHeight, FieldType::Float, 10, 2000, "envelope above radius"), "Shape"),
        inGroup(KFIELD(Terrain, p.maxDepth, FieldType::Float, 10, 1000, "caves/digging depth"), "Shape"),
        inGroup(KFIELD(Terrain, p.caves, FieldType::Float, 0, 1), "Underground"),
        inGroup(KFIELD(Terrain, p.ores, FieldType::Float, 0, 1), "Underground"),
        inGroup(KFIELD(Terrain, p.soilDepth, FieldType::Float, 0, 10), "Underground"),
        inGroup(KFIELD(Terrain, p.caverns, FieldType::Float, 0, 1, "big caverns (generator 2+)"), "Underground"),
        inGroup(KFIELD(Terrain, p.tier, FieldType::Int, 1, 10, "ore and structure tier (worldgen data)"), "Underground"),
        inGroup(KFIELD(Terrain, p.biomes, FieldType::String, 0, 0, "biomes: empty all, none off, or names (generator 2+)"), "Look"),
        inGroup(KFIELD(Terrain, p.ocean, FieldType::Bool), "Water"),
        inGroup(KFIELD(Terrain, p.seaLevel, FieldType::Float, -200, 200), "Water"),
        inGroup(KFIELD(Terrain, waterColor, FieldType::Color), "Water"),
        inGroup(KFIELD(Terrain, p.snowLine, FieldType::Float, -100, 1000), "Look"),
        inGroup(KFIELD(Terrain, p.grassColor, FieldType::Color), "Look"),
        inGroup(KFIELD(Terrain, p.soilColor, FieldType::Color), "Look"),
        inGroup(KFIELD(Terrain, p.rockColor, FieldType::Color), "Look"),
        inGroup(KFIELD(Terrain, p.sandColor, FieldType::Color), "Look"),
        inGroup(KFIELD(Terrain, p.snowColor, FieldType::Color), "Look"),
        inGroup(KFIELD(Terrain, p.heightmap, FieldType::String, 0, 0, "flat terrains: 16-bit PNG/RAW base height (terrain.heightmap)"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmPixel, FieldType::Float, 0.1f, 200, "metres per pixel"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmHeight, FieldType::Float, 0, 8000, "metres for the full 16-bit range"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmOffset, FieldType::Float, -2000, 2000, "metres added"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmBlend, FieldType::Float, 0, 1, "0 generator .. 1 heightmap"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmTile, FieldType::Bool, 0, 0, "repeat the image"), "Heightmap"),
        inGroup(KFIELD(Terrain, p.hmFade, FieldType::Float, 0, 5000, "metres it fades into the generator at its border"), "Heightmap"),
    };
    t.version = 2;   // 2: genVersion (terrains saved before it are generator 1)
    t.migrate = [](json& c, int from) {
      if (from < 2 && !c.contains("genVersion")) c["genVersion"] = 1;
    };
    registerComponentType(t);
  }
  {
    ComponentType t{"Atmosphere", "Space", "Scattering sky (seen from the ground and from space).", {}, [] { return std::make_unique<Atmosphere>(); }};
    t.fields = {KFIELD(Atmosphere, height, FieldType::Float, 10, 5000, "metres above radius"),
                KFIELD(Atmosphere, rayleigh, FieldType::Color, 0, 0, "sky colour (scattering per channel)"),
                KFIELD(Atmosphere, density, FieldType::Float, 0, 5), KFIELD(Atmosphere, mie, FieldType::Float, 0, 4, "haze")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Star", "Space", "Light source of a system.", {}, [] { return std::make_unique<Star>(); }};
    t.fields = {KFIELD(Star, temperature, FieldType::Float, 1500, 40000, "K"), KFIELD(Star, intensity, FieldType::Float, 0, 100)};
    registerComponentType(t);
  }
  {
    ComponentType t{"Grid", "Building", "Voxel building grid (2.5 cm .. 2 m voxels; cubes, smooth or sharp; destructible).", {}, [] { return std::make_unique<Grid>(); }};
    t.fields = {KFIELD(Grid, voxelSize, FieldType::Float, 0.025f, 2.0f, "metres"),
                enumField(KFIELD(Grid, style, FieldType::Enum), {"Cubes", "Smooth", "Sharp"}),
                enumField(KFIELD(Grid, physicsMode, FieldType::Enum), {"None", "Static", "Dynamic"}),
                enumField(KFIELD(Grid, renderMode, FieldType::Enum), {"Auto", "Mesh", "RayMarch"}),
                KFIELD(Grid, castShadows, FieldType::Bool),
                KFIELD(Grid, density, FieldType::Float, 10, 20000, "kg/m3 (dynamic)"),
                inGroup(KFIELD(Grid, destructible, FieldType::Bool, 0, 0, "pieces cut off from the anchor fall"), "Destruction"),
                inGroup(enumField(KFIELD(Grid, anchor, FieldType::Enum), {"None", "Base", "Terrain"}), "Destruction"),
                inGroup(KFIELD(Grid, anchorLayers, FieldType::Int, 1, 64, "Base: bottom layers that hold it up"), "Destruction"),
                inGroup(KFIELD(Grid, support, FieldType::Int, 0, 100000, "voxels one voxel of a thin neck holds up (0 = off): heavier parts hanging by a thread break off"), "Destruction"),
                inGroup(KFIELD(Grid, maxPieces, FieldType::Int, 1, 256, "falling pieces per split"), "Destruction"),
                inGroup(KFIELD(Grid, debrisVoxels, FieldType::Int, 0, 100000, "smaller pieces are short-lived debris"), "Destruction"),
                inGroup(KFIELD(Grid, debrisLifetime, FieldType::Float, 0.5f, 60, "seconds"), "Destruction"),
                inGroup(KFIELD(Grid, lifetime, FieldType::Float, 0, 600, "> 0: removed after this long in play"), "Destruction"),
                inGroup(KFIELD(Grid, splitFrom, FieldType::Int, 0, 0, "the grid this piece was cut from (network sync)"), "Destruction"),
                inGroup(KFIELD(Grid, splitOffset, FieldType::Vec3, 0, 0, "where in that grid (voxels)"), "Destruction")};
    registerComponentType(t);
  }
  {
    ComponentType t{"RigidBody", "Physics", "A physical prop (box, sphere, capsule, cylinder, or the model's mesh / convex hulls).", {}, [] { return std::make_unique<RigidBody>(); }};
    t.fields = {enumField(KFIELD(RigidBody, shape, FieldType::Enum, 0, 0, "Mesh/Convex: from this entity's MeshRenderer model"), {"Box", "Sphere", "Capsule", "Cylinder", "Mesh", "Convex"}),
                KFIELD(RigidBody, size, FieldType::Vec3, 0.01f, 50, "box half extents; x radius; capsule/cylinder (radius, half height)"),
                KFIELD(RigidBody, hulls, FieldType::Int, 1, 32, "Convex: split the model into up to this many hulls"),
                KFIELD(RigidBody, continuous, FieldType::Bool, 0, 0, "continuous collision: fast things do not tunnel through thin walls"),
                enumField(KFIELD(RigidBody, motion, FieldType::Enum), kMotion),
                KFIELD(RigidBody, density, FieldType::Float, 1, 20000, "kg/m3"),
                KFIELD(RigidBody, friction, FieldType::Float, 0, 2), KFIELD(RigidBody, restitution, FieldType::Float, 0, 1),
                KFIELD(RigidBody, color, FieldType::Color),
                enumField(KFIELD(RigidBody, layer, FieldType::Enum), {"Auto", "Static", "Dynamic", "Character", "Vehicle", "Trigger", "Debris"}),
                KFIELD(RigidBody, isSensor, FieldType::Bool, 0, 0, "trigger volume: reports overlaps, nothing collides"),
                KFIELD(RigidBody, triggerTags, FieldType::String, 0, 0, "sensor: only entities with one of these tags (space-separated) trigger it; empty: all")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Script", "Game", "Runs a behaviour: built into the engine, from the game code, or a Luau script.", {}, [] { return std::make_unique<Script>(); }};
    t.fields = {KFIELD(Script, behaviour, FieldType::String)};
    registerComponentType(t);
  }
  {
    ComponentType t{"World", "World", "Scene settings: gravity where no planet pulls.", {}, [] { return std::make_unique<World>(); }};
    t.fields = {KFIELD(World, gravity, FieldType::Vec3, 0, 0, "m/s2 (planets pull toward their centre instead)")};
    registerComponentType(t);
  }
  {
    ComponentType t{"DayCycle", "World", "Moves a sun across the sky of a flat world.", {}, [] { return std::make_unique<DayCycle>(); }};
    t.fields = {KFIELD(DayCycle, dayLength, FieldType::Double, 10, 86400, "seconds"), KFIELD(DayCycle, timeOfDay, FieldType::Double, 0, 1, "0.25 sunrise, 0.5 noon, 0.75 sunset"),
                KFIELD(DayCycle, tilt, FieldType::Angle, -80, 80), KFIELD(DayCycle, distance, FieldType::Double)};
    registerComponentType(t);
  }
  {
    ComponentType t{"PrefabLink", "World", "Made from a prefab file.", {}, [] { return std::make_unique<PrefabLink>(); }};
    t.fields = {KFIELD(PrefabLink, path, FieldType::String, 0, 0, "project-relative prefab file")};
    t.addable = false;
    registerComponentType(t);
  }
  {
    ComponentType t{"SpawnPoint", "Game", "Where players appear.", {}, [] { return std::make_unique<SpawnPoint>(); }};
    t.fields = {KFIELD(SpawnPoint, team, FieldType::Int, 0, 8)};
    registerComponentType(t);
  }
}

// ---- entities -------------------------------------------------------------------------------------------------------
Component* Entity::get(const std::string& type) const {
  for (auto& c : comps)
    if (type == c->typeName()) return c.get();
  return nullptr;
}

u64 newGuid() {
  static std::mutex mu;
  static std::mt19937_64 rng([] {
    std::random_device rd;
    return (u64(rd()) << 32) ^ rd() ^ (u64)(nowSeconds() * 1e9);
  }());
  std::lock_guard lk(mu);
  u64 g = 0;
  while (!g) g = rng();
  return g;
}

void Scene::setGuid(Entity& e, u64 g) {
  if (e.guid) {
    auto it = guids_.find(e.guid);
    if (it != guids_.end() && it->second == e.id) guids_.erase(it);
  }
  if (!g) g = newGuid();
  auto it = guids_.find(g);
  if (it != guids_.end() && it->second != e.id && get(it->second)) g = newGuid();   // taken (a copy of an entity): a new one
  e.guid = g;
  guids_[g] = e.id;
}
Entity* Scene::findGuid(u64 g) const {
  auto it = guids_.find(g);
  if (it == guids_.end()) return nullptr;
  Entity* e = get(it->second);
  return e && e->guid == g ? e : nullptr;
}

Entity* Scene::create(const std::string& nm, u32 parent) {
  auto e = std::make_unique<Entity>();
  while (ents_.count(nextId)) nextId++;   // (polishA) never an id in use (a client's player arrives with its network id
                                          // before nextId has passed it: a new entity would have replaced the player)
  e->id = nextId++;
  e->name = nm;
  Entity* r = e.get();
  ents_[r->id] = std::move(e);
  setGuid(*r, 0);
  if (parent && get(parent)) {
    r->parent = parent;
    get(parent)->children.push_back(r->id);
  }
  revision++;
  return r;
}

void Scene::destroy(u32 id) {
  Entity* e = get(id);
  if (!e) return;
  auto kids = e->children;
  for (u32 k : kids) destroy(k);
  for (auto& c : e->comps) c->onRemove(*this);
  if (Entity* p = get(e->parent)) p->children.erase(std::remove(p->children.begin(), p->children.end(), id), p->children.end());
  guids_.erase(e->guid);
  ents_.erase(id);
  revision++;
}

Entity* Scene::get(u32 id) const {
  auto it = ents_.find(id);
  return it == ents_.end() ? nullptr : it->second.get();
}
Entity* Scene::find(const std::string& nm) const {
  for (auto& [id, e] : ents_)
    if (e->name == nm) return e.get();
  return nullptr;
}
// (parity1) tags
bool Entity::addTag(const std::string& t) {
  if (t.empty() || hasTag(t)) return false;
  tags.push_back(t);
  return true;
}
bool Entity::removeTag(std::string_view t) {
  auto it = std::find(tags.begin(), tags.end(), t);
  if (it == tags.end()) return false;
  tags.erase(it);
  return true;
}
std::vector<u32> Scene::findTagged(std::string_view tag) const {
  std::vector<u32> r;
  for (auto& [id, e] : ents_)
    if (e->hasTag(tag)) r.push_back(id);
  std::sort(r.begin(), r.end());
  return r;
}
std::vector<u32> Scene::roots() const {
  std::vector<u32> r;
  for (auto& [id, e] : ents_)
    if (!e->parent) r.push_back(id);
  std::sort(r.begin(), r.end());
  return r;
}

void Scene::setParent(u32 id, u32 parent, bool keepWorld) {
  Entity* e = get(id);
  if (!e || id == parent) return;
  for (u32 p = parent; p; p = get(p) ? get(p)->parent : 0)
    if (p == id) return;   // no cycles
  WorldXf w = world(e);
  if (Entity* op = get(e->parent)) op->children.erase(std::remove(op->children.begin(), op->children.end(), id), op->children.end());
  e->parent = get(parent) ? parent : 0;
  if (e->parent) get(e->parent)->children.push_back(id);
  if (keepWorld) {
    WorldXf pw = e->parent ? world(e->parent) : WorldXf{};
    e->pos = pw.toLocal(w.pos);
    e->rot = glm::inverse(pw.rot) * w.rot;
  }
  revision++;
}

WorldXf Scene::world(u32 id) const { return world(get(id)); }
WorldXf Scene::world(const Entity* e) const {
  if (!e) return {};
  if (!e->parent) return {e->pos, e->rot};
  const Entity* p = get(e->parent);
  WorldXf pw = world(p);
  if ((e->get<Body>() && p && p->get<Body>()) || e->get<SpaceFrame>()) return {pw.pos + e->pos, e->rot};   // orbits and space frames are inertial
  return {pw.pos + pw.rot * e->pos, pw.rot * e->rot};
}

Component* Scene::addComponent(Entity* e, const std::string& type) {
  if (!e) return nullptr;
  if (Component* c = e->get(type)) return c;
  const ComponentType* t = componentType(type);
  if (!t) return nullptr;
  auto c = t->make();
  c->entity = e;
  Component* r = c.get();
  e->comps.push_back(std::move(c));
  r->onAdd(*this);
  revision++;
  return r;
}
void Scene::removeComponent(Entity* e, Component* c) {
  if (!e || !c) return;
  c->onRemove(*this);
  e->comps.erase(std::remove_if(e->comps.begin(), e->comps.end(), [&](auto& x) { return x.get() == c; }), e->comps.end());
  revision++;
}

u32 Scene::bodyOf(u32 id) const {
  for (const Entity* e = get(id); e; e = get(e->parent))
    if (e->get<Body>()) return e->id;
  return 0;
}

u32 Scene::planetAt(dvec3 wp) const {
  // the innermost body whose sphere of influence contains the point (stars count as the outermost)
  u32 best = 0;
  double bestR = 1e300;
  for (auto& [id, e] : ents_) {
    Body* b = e->get<Body>();
    if (!b || b->kind == BodyKind::Star) continue;
    const Entity* par = get(e->parent);
    Body* pb = par ? par->get<Body>() : nullptr;
    double soi = pb ? sphereOfInfluence(b->orbit.a, b->mu, pb->mu) : b->radius * 20;
    soi = std::max(soi, b->radius * 3);
    double d = glm::distance(world(e.get()).pos, wp);
    if (d < soi && soi < bestR) best = id, bestR = soi;
  }
  return best;
}

void Scene::update(double dt) {
  if (!paused) time += dt * timeScale;
  // bodies first (parents before children: sort by depth)
  std::vector<std::pair<int, Entity*>> order;
  order.reserve(ents_.size());
  for (auto& [id, e] : ents_) {
    int d = 0;
    for (Entity* p = get(e->parent); p; p = get(p->parent)) d++;
    order.push_back({d, e.get()});
  }
  std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first < b.first : a.second->id < b.second->id; });
  for (auto& [d, e] : order)
    if (auto* b = e->get<Body>()) b->update(*this, dt);
  for (auto& [d, e] : order) {
    if (!e->enabled) continue;
    for (auto& c : e->comps)
      if (strcmp(c->typeName(), Body::TYPE) != 0) c->update(*this, dt);
  }
}

void Scene::buildFrame(FrameScene& fs) const {
  fs.planets.clear();
  fs.stars.clear();
  fs.meshes.clear();
  fs.grids.clear();
  fs.time = time;
  for (auto& [id, e] : ents_) {
    if (!e->enabled) continue;
    WorldXf xf = world(e.get());
    if (Star* st = e->get<Star>()) {
      StarDraw sd;
      sd.center = xf.pos;
      if (Body* b = e->get<Body>()) sd.radius = b->radius;
      else sd.radius = glm::length(xf.pos) * 0.00465;   // a sun without a body: the real sun's size in the sky
      sd.color = blackbodyColor(st->temperature);
      sd.intensity = st->intensity;
      fs.stars.push_back(sd);
      continue;
    }
    Body* b = e->get<Body>();
    Terrain* tr = e->get<Terrain>();
    bool flatT = tr && tr->p.shape == TerrainShape::Plane;
    if (b || flatT) {
      PlanetDraw pd;
      pd.entity = id;
      pd.center = xf.pos;
      pd.rot = xf.rot;
      pd.terrainPos = xf.pos;
      pd.terrainRot = xf.rot;
      pd.radius = b ? b->radius : 0;
      pd.gasGiant = b && b->kind == BodyKind::GasGiant;
      pd.flat = flatT;
      if (Terrain* t = tr) {
        pd.terrain = t->rt.get();
        pd.ocean = t->p.ocean;
        pd.seaRadius = flatT ? t->p.seaLevel : t->p.radius + t->p.seaLevel;   // flat: the sea's height
        pd.waterColor = t->waterColor;
        pd.palette[0] = t->p.grassColor;
        pd.palette[1] = t->p.soilColor;
        pd.palette[2] = t->p.rockColor;
        pd.palette[3] = t->p.sandColor;
        pd.palette[4] = t->p.snowColor;
      }
      if (Atmosphere* a = e->get<Atmosphere>()) {
        pd.atmosphere = true;
        pd.atmoRadius = pd.radius + a->height;   // flat: radius 0, so this is the atmosphere's height
        pd.rayleigh = a->rayleigh;
        pd.atmoDensity = a->density;
        pd.mie = a->mie;
      }
      fs.planets.push_back(pd);
    }
    // (Mesh/Convex bodies are drawn by their MeshRenderer)
    if (RigidBody* rb = e->get<RigidBody>(); rb && !(rb->isSensor && playing) && rb->shape != PropShape::Mesh && rb->shape != PropShape::Convex) {
      MeshDraw md;
      md.mesh = rb->shape == PropShape::Box ? renderer().unitBox() : renderer().unitSphere();
      md.pos = xf.pos;
      md.rot = xf.rot;
      md.scale = rb->shape == PropShape::Box ? rb->size : rb->shape == PropShape::Cylinder ? vec3(rb->size.x, rb->size.y, rb->size.x) : vec3(rb->size.x);
      md.tint = vec4(rb->color, 1);
      md.entity = id;
      fs.meshes.push_back(md);
    }
    for (auto& c : e->comps) c->draw(*this, xf, fs);
  }
  // the brightest star lights the scene
  std::sort(fs.stars.begin(), fs.stars.end(), [](auto& a, auto& b) { return a.intensity > b.intensity; });
  graphicsBuildFrame(*this, fs);   // models and lights
}

// ---- save / load ----------------------------------------------------------------------------------------------------
json entityToJson(const Entity& e) {
  json j;
  j["id"] = e.id;
  j["guid"] = std::to_string(e.guid);
  j["name"] = e.name;
  j["parent"] = e.parent;
  j["pos"] = {e.pos.x, e.pos.y, e.pos.z};
  j["rot"] = {e.rot.w, e.rot.x, e.rot.y, e.rot.z};
  j["scale"] = {e.scale.x, e.scale.y, e.scale.z};
  j["enabled"] = e.enabled;
  if (!e.tags.empty()) j["tags"] = e.tags;   // (parity1)
  json cs = json::object();
  for (auto& c : e.comps) {
    json cj = json::object();
    if (const ComponentType* t = componentType(c->typeName()))
      for (auto& f : t->fields) cj[f.name] = fieldGet(c.get(), f);
    c->save(cj);
    if (AssetRefHooks::save && (saveFor() == SaveFor::File || saveFor() == SaveFor::Store)) AssetRefHooks::save(*c, cj);   // (polishA)
    cs[c->typeName()] = cj;
  }
  j["components"] = cs;
  return j;
}

json Scene::componentVersions() {
  json v = json::object();
  for (auto& t : componentTypes()) v[t.name] = t.version;
  return v;
}

json Scene::save() const {
  json j;
  j["format"] = "kosmos.scene/2";   // 2: entity guids, componentVersions
  j["componentVersions"] = componentVersions();
  j["name"] = name;
  j["time"] = time;
  j["timeScale"] = timeScale;
  j["starId"] = std::to_string(starId);
  j["nextId"] = nextId;
  j["activeFrame"] = activeFrame;
  json es = json::array();
  std::vector<u32> ids;
  for (auto& [id, e] : ents_) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (u32 id : ids)
    if (savesEntity(*this, *get(id))) es.push_back(entityToJson(*get(id)));
  j["entities"] = es;
  return j;
}

void Scene::loadEntity(const json& je, const json* versions) {
  u32 id = je.value("id", 0u);
  Entity* e = get(id);
  if (!e) {
    auto ne = std::make_unique<Entity>();
    ne->id = id;
    e = ne.get();
    ents_[id] = std::move(ne);
  }
  // its guid: the file's; else (a scene from before guids) one made from the scene and the id, so loading the same old
  // file again gives the same guids
  u64 g = 0;
  if (auto it = je.find("guid"); it != je.end()) g = it->is_string() ? std::stoull(it->get<std::string>()) : it->is_number_unsigned() ? it->get<u64>() : 0;
  if (!g) g = e->guid ? e->guid : hashCombine(hashString(name) ^ 0x6b6f736d6f730001ull, id);
  if (g != e->guid) setGuid(*e, g);
  e->name = je.value("name", "Entity");
  e->parent = je.value("parent", 0u);
  if (je.contains("pos")) e->pos = dvec3(je["pos"][0].get<double>(), je["pos"][1].get<double>(), je["pos"][2].get<double>());
  if (je.contains("rot")) e->rot = dquat(je["rot"][0].get<double>(), je["rot"][1].get<double>(), je["rot"][2].get<double>(), je["rot"][3].get<double>());
  if (je.contains("scale")) e->scale = vec3(je["scale"][0].get<float>(), je["scale"][1].get<float>(), je["scale"][2].get<float>());
  e->enabled = je.value("enabled", true);
  e->tags.clear();   // (parity1)
  if (auto it = je.find("tags"); it != je.end() && it->is_array())
    for (auto& t : *it)
      if (t.is_string()) e->addTag(t.get<std::string>());
  const json& cs = je.contains("components") ? je["components"] : json::object();
  // drop components not in the file
  for (size_t i = 0; i < e->comps.size();) {
    if (!cs.contains(e->comps[i]->typeName())) {
      e->comps[i]->onRemove(*this);
      e->comps.erase(e->comps.begin() + i);
    } else i++;
  }
  for (auto& [type, cj] : cs.items()) {
    const ComponentType* t = componentType(type);
    if (!t) {
      KWARN("scene: unknown component '%s' on '%s' (skipped)", type.c_str(), e->name.c_str());
      continue;
    }
    // data written by an older version of this component: migrate a copy first
    const json* cjp = &cj;
    json migrated;
    if (t->version > 1 && t->migrate) {
      int from = 1;
      if (versions && versions->is_object()) from = versions->value(type, 1);
      else if (!versions) from = t->version;
      if (from < t->version) {
        migrated = cj;
        t->migrate(migrated, from);
        cjp = &migrated;
      }
    }
    json fixedRefs;   // (polishA) asset paths that moved: found again by id
    if (AssetRefHooks::fix && cjp->is_object() && cjp->contains("$assets")) fixedRefs = *cjp, AssetRefHooks::fix(type, fixedRefs), cjp = &fixedRefs;
    const json& cv = *cjp;
    Component* c = e->get(type);
    bool fresh = !c;
    json before;
    if (!fresh)
      for (auto& f : t->fields) before[f.name] = fieldGet(c, f);
    if (fresh) {
      auto nc = t->make();
      nc->entity = e;
      c = nc.get();
      e->comps.push_back(std::move(nc));
    }
    const Field* changed = nullptr;
    for (auto& f : t->fields)
      if (cv.contains(f.name)) {
        fieldSet(c, f, cv[f.name]);
        if (!fresh && before[f.name] != cv[f.name]) changed = &f;
      }
    if (fresh) c->onAdd(*this);
    else if (changed) c->onEdited(*this, *changed);
    c->load(*this, cv);
  }
}

void Scene::load(const json& j) {
  name = j.value("name", "Untitled");
  time = j.value("time", 0.0);
  timeScale = j.value("timeScale", 1.0);
  starId = std::stoull(j.value("starId", std::string("0")));
  activeFrame = j.value("activeFrame", 0u);
  // component versions of the file (kosmos.scene/1 had none: every component is version 1)
  json versions = j.contains("componentVersions") && j["componentVersions"].is_object() ? j["componentVersions"] : json::object();
  std::unordered_map<u32, bool> keep;
  if (j.contains("entities"))
    for (auto& je : j["entities"]) keep[je.value("id", 0u)] = true;
  std::vector<u32> gone;
  for (auto& [id, e] : ents_)
    if (!keep.count(id)) gone.push_back(id);
  for (u32 id : gone)
    if (Entity* e = get(id)) {
      for (auto& c : e->comps) c->onRemove(*this);
      guids_.erase(e->guid);
      ents_.erase(id);
    }
  if (j.contains("entities"))
    for (auto& je : j["entities"]) loadEntity(je, &versions);
  for (auto& [id, e] : ents_) e->children.clear();
  for (auto& [id, e] : ents_)
    if (Entity* p = get(e->parent)) p->children.push_back(id);
    else e->parent = 0;
  for (auto& [id, e] : ents_) std::sort(e->children.begin(), e->children.end());
  u32 maxId = 0;
  for (auto& [id, e] : ents_) maxId = std::max(maxId, id);
  nextId = std::max(j.value("nextId", 1u), maxId + 1);
  revision++;
}

json Scene::saveSubtree(u32 root) const {
  json es = json::array();
  std::vector<u32> stack{root};
  while (!stack.empty()) {
    u32 id = stack.back();
    stack.pop_back();
    const Entity* e = get(id);
    if (!e) continue;
    es.push_back(entityToJson(*e));
    for (u32 k : e->children) stack.push_back(k);
  }
  return json{{"format", "kosmos.prefab/2"}, {"componentVersions", componentVersions()}, {"root", root}, {"entities", es}};
}

u32 Scene::instantiate(const json& pf, u32 parent, dvec3 pos, std::unordered_map<u32, u32>* remapOut) {
  if (!pf.contains("entities")) return 0;
  std::unordered_map<u32, u32> remap;   // prefab ids -> fresh ids
  for (auto& je : pf["entities"]) remap[je.value("id", 0u)] = nextId++;
  u32 oldRoot = pf.value("root", 0u);
  json versions = pf.contains("componentVersions") && pf["componentVersions"].is_object() ? pf["componentVersions"] : json::object();
  std::vector<u32> made;
  for (auto je : pf["entities"]) {   // only the new entities load (the rest of the scene is untouched)
    u32 oid = je.value("id", 0u);
    je["id"] = remap[oid];
    je["guid"] = std::to_string(newGuid());   // every instance is its own
    if (je.contains("components") && je["components"].contains("PrefabLink"))   // (live prefabs: its parts are entity ids)
      if (json& pl = je["components"]["PrefabLink"]; pl.contains("parts") && pl["parts"].is_object()) {
        json np = json::object();
        for (auto& [k, v] : pl["parts"].items())
          if (u32 o = (u32)std::strtoul(k.c_str(), nullptr, 10); remap.count(o)) np[std::to_string(remap[o])] = v;
        pl["parts"] = np;
      }
    if (oid == oldRoot) {
      je["parent"] = get(parent) ? parent : 0;
      je["pos"] = {pos.x, pos.y, pos.z};
    } else je["parent"] = remap.count(je.value("parent", 0u)) ? remap[je.value("parent", 0u)] : parent;
    loadEntity(je, &versions);
    made.push_back(remap[oid]);
  }
  for (u32 id : made)
    if (Entity* e = get(id))
      if (Entity* p = get(e->parent)) p->children.push_back(id);
  revision++;
  if (remapOut) *remapOut = remap;
  return remap[oldRoot];
}

void Scene::clear() {
  for (auto& [id, e] : ents_)
    for (auto& c : e->comps) c->onRemove(*this);
  ents_.clear();
  guids_.clear();
  nextId = 1;
  time = 0;
  activeFrame = 0;
  revision++;
}

}  // namespace kosmos
