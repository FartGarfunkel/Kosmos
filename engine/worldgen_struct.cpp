// worldgen_struct.cpp: structures streamed with the world. The generator places them (deterministic per region cell,
// PlanetGen::structuresIn) and carves their rooms into the field; this spawns their prefabs as entities near players
// while playing (the server, or a game without a network session: entities replicate to clients), fires the spawn
// hooks (C++ worldgenOnStructure, Luau event "structureSpawned"(root entity, name, id, first)), and removes them again
// when everyone is far away. Pieces: a single "prefab" at the structure's origin, or each room's prefab at its floor
// centre (prefabs are authored with their origin there, +z forward, on the 2 m grid).
#include "app.h"
#include "graphics.h"
#include "net.h"
#include "prefabs.h"
#include "scene.h"
#include "script.h"
#include "worldgen.h"

namespace kosmos {

std::string wgAssetPath(const std::string& p) {   // project-relative paths in the data -> what the asset cache reads
  if (p.empty() || isAbsPath(p) || p.find(':') != std::string::npos) return p;
  if (!paths::project().empty() && fileExists(paths::projectFile(p))) return paths::projectFile(p);
  return p;
}

using StructureHook = std::function<void(Scene&, u32 root, const std::string& name, u64 id, bool first)>;
static std::vector<StructureHook>& hooks() {
  static std::vector<StructureHook> h;
  return h;
}
void worldgenOnStructure(StructureHook fn) { hooks().push_back(std::move(fn)); }

namespace {
struct Live { u32 terrain = 0, root = 0; double farSince = 0; };
std::unordered_map<u64, Live> g_live;
std::unordered_set<u64> g_seen;   // spawned before (this session): hooks get first = false after
double g_spawnRange = 140, g_dropRange = 220;

u32 spawnPiece(Scene& sc, const std::string& path, u32 parent, dvec3 local, dquat rot) {
  std::string p = wgAssetPath(path);
  if (p.ends_with(".json")) {
    u32 id = prefabs::instantiate(sc, p, parent, local);
    if (Entity* e = sc.get(id)) e->rot = rot * e->rot;
    return id;
  }
  Entity* e = sc.create(p.substr(p.find_last_of('/') + 1), parent);
  e->pos = local, e->rot = rot;
  sc.add<MeshRenderer>(e)->model = p;
  return e->id;
}

void spawnStructure(Scene& sc, Entity* te, const WgPlaced& s, const WgStructure& S) {
  Entity* root = sc.create(S.name, te->id);
  root->pos = s.pos, root->rot = s.rot;
  root->addTag("structure");
  root->addTag("structure:" + S.name);
  if (!S.prefab.empty()) spawnPiece(sc, S.prefab, root->id, dvec3(0), dquat(1, 0, 0, 0));
  for (auto& r : s.rooms)
    if (r.room >= 0 && r.room < (int)S.rooms.size() && !S.rooms[r.room].prefab.empty())
      spawnPiece(sc, S.rooms[r.room].prefab, root->id, dvec3((r.lo.x + r.hi.x) * 0.5f, r.lo.y, (r.lo.z + r.hi.z) * 0.5f), dquat(1, 0, 0, 0));
  bool first = g_seen.insert(s.id).second;
  g_live[s.id] = {te->id, root->id, 0};
  for (auto& h : hooks()) h(sc, root->id, S.name, s.id, first);
  script::emit("structureSpawned", json::array({root->id, S.name, std::to_string(s.id), first}));
  if (!S.event.empty()) script::emit(S.event, json::array({root->id, std::to_string(s.id), first}));
}

void update(double) {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (!sc.playing || net::role() == NetRole::Client) {
    g_live.clear();   // (play/stop restores the scene: what was spawned is gone)
    return;
  }
  double now = nowSeconds();
  std::unordered_set<u64> near;
  std::vector<u32> tids;
  for (auto& [id, e] : sc.entities()) if (e->get<Terrain>()) tids.push_back(id);
  for (u32 id : tids) {
    Entity* e = sc.get(id);
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t || !t->rt || !t->rt->gen().hasBiomes()) continue;
    WorldXf xf = sc.world(e);
    std::vector<dvec3> views;
    for (auto& [frame, local] : sc.physicsViewers) if (frame == id) views.push_back(local);
    for (auto& v : sc.lodViewers) views.push_back(xf.toLocal(v));
    auto D = worldgenData();
    for (dvec3 v : views) {
      std::vector<WgPlaced> list;
      t->rt->gen().structuresIn(v - dvec3(g_spawnRange), v + dvec3(g_spawnRange), list);
      for (auto& s : list) {
        if (glm::distance(s.pos, v) > g_spawnRange + s.radius) continue;
        near.insert(s.id);
        if (g_live.count(s.id) || s.def < 0 || s.def >= (int)D->structures.size()) continue;
        spawnStructure(sc, e, s, D->structures[s.def]);
      }
      for (auto& [sid, L] : g_live)   // within the drop range: still wanted
        if (L.terrain == id)
          if (Entity* r = sc.get(L.root); r && glm::distance(r->pos, v) < g_dropRange) near.insert(sid);
    }
  }
  for (auto it = g_live.begin(); it != g_live.end();) {
    if (near.count(it->first)) { it->second.farSince = 0; ++it; continue; }
    if (it->second.farSince == 0) it->second.farSince = now;
    if (now - it->second.farSince > 5) {
      if (sc.get(it->second.root)) sc.destroy(it->second.root);
      it = g_live.erase(it);
    } else ++it;
  }
}
}  // namespace

void worldgenStructRegister() {
  engine().addUpdateHook(update);
  registerCommand("structure.near", "structure.near [range m=400]: placed structures near the camera/player (generator data; spawned ones while playing)",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    double range = a.size() > 1 ? std::stod(a[1]) : 400;
                    dvec3 w = en.editorCam.pos;
                    if (en.playing() && !en.players.empty())
                      if (Entity* pl = sc.get(en.players[0].entity)) w = sc.world(pl).pos;
                    json out = json::array();
                    auto D = worldgenData();
                    for (auto& [id, e] : sc.entities()) {
                      Terrain* t = e->get<Terrain>();
                      if (!t || !t->rt || !t->rt->gen().hasBiomes()) continue;
                      WorldXf xf = sc.world(e.get());
                      dvec3 v = xf.toLocal(w);
                      if (std::abs(t->rt->gen().altitude(v)) > range + 500) continue;
                      // (cells round the point: structuresIn covers the box's neighbourhood)
                      std::vector<WgPlaced> list;
                      t->rt->gen().structuresIn(v - dvec3(range), v + dvec3(range), list);
                      std::unordered_set<u64> seen;
                      for (auto& s : list) {
                        if (!seen.insert(s.id).second) continue;
                        double d = glm::distance(s.pos, v);
                        if (d > range) continue;
                        dvec3 wp = xf.toWorld(s.pos);
                        out.push_back({{"terrain", e->name}, {"name", D->structures[s.def].name}, {"id", std::to_string(s.id)}, {"distance", d},
                                       {"rooms", s.rooms.size()}, {"world", {wp.x, wp.y, wp.z}}, {"spawned", g_live.count(s.id) ? g_live[s.id].root : 0}});
                      }
                    }
                    return json{{"structures", out}};
                  });
  registerCommand("structure.cam", "structure.cam [index=0] [inside]: put the editor camera at a structure from structure.near (inside: in its first room)",
                  [](auto& a) {
                    json n = runCommand("structure.near 600");
                    auto& L = n["structures"];
                    size_t i = a.size() > 1 ? (size_t)std::stoi(a[1]) : 0;
                    if (i >= L.size()) return json{{"error", "no structure near"}};
                    bool inside = a.size() > 2 && a[2] == "inside";
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    Entity* te = nullptr;
                    for (auto& [id, e] : sc.entities()) if (e->name == L[i]["terrain"].get<std::string>()) te = e.get();
                    if (!te) return json{{"error", "terrain gone"}};
                    Terrain* t = te->get<Terrain>();
                    WorldXf xf = sc.world(te);
                    dvec3 w(L[i]["world"][0].get<double>(), L[i]["world"][1].get<double>(), L[i]["world"][2].get<double>());
                    dvec3 lp = xf.toLocal(w);
                    std::vector<WgPlaced> list;
                    t->rt->gen().structuresIn(lp - dvec3(1), lp + dvec3(1), list);
                    const WgPlaced* s = nullptr;
                    for (auto& x : list) if (std::to_string(x.id) == L[i]["id"].get<std::string>()) s = &x;
                    if (!s) return json{{"error", "not found"}};
                    dvec3 up = t->rt->upAt(s->pos), fwd = s->rot * dvec3(0, 0, 1), cam;
                    dvec3 look;
                    if (inside && !s->rooms.empty()) {
                      auto& r = s->rooms[0];
                      vec3 c = (r.lo + r.hi) * 0.5f;
                      cam = s->pos + s->rot * dvec3(c.x, r.lo.y + 1.7, r.lo.z + 0.8);
                      look = s->pos + s->rot * dvec3(c.x, r.lo.y + 1.5, r.hi.z + 6);
                    } else {
                      cam = s->pos - fwd * 22.0 + up * 9.0;
                      look = s->pos + up * 2.0;
                    }
                    en.editorCam.pos = xf.toWorld(cam);
                    en.editorCam.rot = glm::quatLookAt(glm::normalize(xf.rot * (look - cam)), glm::normalize(xf.rot * up));
                    return L[i];
                  });
}

}  // namespace kosmos
