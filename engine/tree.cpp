// tree.cpp: choppable trees. A Tree entity takes damage through the kits' Health pipeline (any weapon, tool or
// explosion); at zero it falls: the trunk becomes a dynamic body (wood: it floats through the physics buoyancy) that
// topples away from the last hit, lands with a thud and dust, and after `breakAfter` seconds breaks into `logs` item
// pickups; the stump stays. Scatter trees of the biome layers (entries with "tree") become Tree entities when a
// player comes near (the server, or a game without a session), go back to instances when nobody touched them and
// everyone left, and stay entities once hit: so the world store saves them and the network replicates them like any
// entity, and every machine hides the instances its Tree entities came from (Tree.source).
// Procedural trees are served as models: "wgmesh:<key>" (the layer's mesh, built by the scatter code).
#include <glm/gtx/quaternion.hpp>

#include "app.h"
#include "assets.h"
#include "audio.h"
#include "graphics.h"
#include "kits.h"
#include "net.h"
#include "physics.h"
#include "prefabs.h"
#include "scene.h"
#include "vfx.h"
#include "world.h"
#include "worldgen.h"

namespace kosmos {

struct Tree : Component {
  static constexpr const char* TYPE = "Tree";
  const char* typeName() const override { return TYPE; }
  float health = 50;            // damage to fell it (its Health starts here)
  std::string item = "wood";    // what it breaks into
  int logs = 3;
  float breakAfter = 4;         // seconds on the ground before it breaks into logs
  std::string trunk;            // model of the part that falls ("" = the entity's MeshRenderer model)
  std::string stump;            // model left standing ("" = a procedural stump)
  float stumpHeight = 0.45f, trunkRadius = 0.3f;   // metres at scale 1 (procedural stump, its collider)
  u64 source = 0;               // the scatter instance it was promoted from (hidden while this exists)
  int state = 0;                // 0 standing, 1 falling, 2 down, 3 stump
  // runtime
  u32 felled = 0;
  float timer = 0;
  dvec3 hitFrom{0};             // world point the last blow came from
  bool pushed = false, landed = false;
  void step(Scene& sc, double dt);   // (from an update hook: it makes and removes entities)
};

// ---- procedural meshes as models ------------------------------------------------------------------------------------
namespace {
std::mutex g_meshMu;
std::unordered_map<std::string, std::function<void(WMesh&)>> g_meshes;   // key -> builder

void wmeshToModel(const WMesh& m, ModelData& out, bool doubleSided) {
  out.verts.reserve(m.v.size());
  for (auto& v : m.v) {
    ModelVertex mv{};
    mv.pos = v.pos;
    mv.normal = packModelNormal(unpackNormal(v.normal));
    mv.tangent = packModelTangent(vec4(1, 0, 0, 1));
    mv.uv = v.uv;
    mv.weights[0] = 65535;
    mv.color = u32(v.color[0]) | u32(v.color[1]) << 8 | u32(v.color[2]) << 16 | 0xff000000u;
    out.verts.push_back(mv);
  }
  out.indices = m.i;
  Primitive p;
  p.firstIndex = 0, p.indexCount = (u32)m.i.size(), p.material = 0;
  p.bmin = m.bmin, p.bmax = m.bmax;
  ModelMesh mesh;
  mesh.name = "tree";
  mesh.prims.push_back(p);
  out.meshes.push_back(mesh);
  PbrMaterial mat;
  mat.name = "bark+leaves";
  mat.metallic = 0, mat.roughness = 0.85f, mat.doubleSided = doubleSided;
  out.materials = {mat};
  out.materialImage = {-1};
  ModelNode n;
  n.name = "tree";
  n.mesh = 0;
  out.nodes.push_back(n);
  out.drawNodes = {0};
}

void stumpMesh(WMesh& m, float r, float h) {
  const int S = 10;
  vec4 bark(0.36f, 0.25f, 0.16f, 1), ring(0.72f, 0.58f, 0.38f, 1);
  for (int i = 0; i <= S; i++) {
    float a = i * 6.2831853f / S;
    vec3 n(std::cos(a), 0, std::sin(a));
    m.add(n * r * 1.1f + vec3(0, -0.3f, 0), n, vec2(0), bark, 0);
    m.add(n * r + vec3(0, h, 0), n, vec2(0), bark, 0);
  }
  for (int i = 0; i < S; i++) m.quad(i * 2, i * 2 + 1, i * 2 + 3, i * 2 + 2);
  u32 c = m.base();
  m.add(vec3(0, h + 0.03f, 0), vec3(0, 1, 0), vec2(0), ring, 0);
  for (int i = 0; i <= S; i++) {
    float a = i * 6.2831853f / S;
    m.add(vec3(std::cos(a) * r, h, std::sin(a) * r), vec3(0, 1, 0), vec2(0), ring, 0);
  }
  for (int i = 0; i < S; i++) m.tri(c, c + 2 + i, c + 1 + i);
}

bool provideMesh(const std::string& path, ModelData& out, std::string& err) {
  std::string key = path.substr(path.find(':') + 1);
  std::function<void(WMesh&)> fn;
  if (key.starts_with("stump/")) {
    float r = 0.3f, h = 0.45f;
    std::sscanf(key.c_str() + 6, "%f/%f", &r, &h);
    fn = [r, h](WMesh& m) { stumpMesh(m, r, h); };
  } else {
    std::lock_guard lk(g_meshMu);
    auto it = g_meshes.find(key);
    if (it != g_meshes.end()) fn = it->second;
  }
  if (!fn) return err = "unknown worldgen mesh " + key, false;
  WMesh m;
  fn(m);
  if (m.empty()) return err = "empty mesh", false;
  wmeshToModel(m, out, true);
  return true;
}
}  // namespace

std::string worldgenMeshPath(const Scatter& s, const PlanetParams& P) {
  std::string key = strf("%llx", (unsigned long long)hashCombine(hashString(s.species + "|" + std::to_string((int)s.kind)), hashString(P.toJson().dump())));
  Scatter copy;
  copy.kind = s.kind, copy.species = s.species;
  PlanetParams pp = P;
  std::lock_guard lk(g_meshMu);
  g_meshes[key] = [copy = std::make_shared<Scatter>(std::move(copy)), pp](WMesh& m) { scatterBuildMesh(*copy, pp, false, m); };
  return "wgmesh:" + key;
}

// ---- felling ----------------------------------------------------------------------------------------------------------
struct WgTreeLayer { Scatter* s; json tree; std::string model, prefab, name; };
void worldgenTreeLayers(u32 terrain, std::vector<WgTreeLayer>& out);     // worldgen_scatter.cpp
void worldgenSyncHidden(u32 terrain, const std::unordered_map<u64, dvec3>& ids);

static bool authority() { return net::role() != NetRole::Client; }

void Tree::step(Scene& sc, double dt) {
  if (!entity || !sc.playing || !authority()) return;
  Health* h = entity->get<Health>();
  WorldXf xf = sc.world(entity);
  dvec3 up = xf.rot * dvec3(0, 1, 0);
  if (state == 0) {
    if (!h || !h->dead) return;
    // fall: the trunk (a copy of the model) becomes a dynamic body; this entity becomes the stump
    MeshRenderer* mr = entity->get<MeshRenderer>();
    std::string model = !trunk.empty() ? wgAssetPath(trunk) : mr ? mr->model : "";
    Entity* f = sc.create(entity->name + " (felled)", entity->parent);
    f->pos = entity->pos, f->rot = entity->rot, f->scale = entity->scale;
    f->pos += (f->rot * dvec3(0, stumpHeight + 0.05, 0)) * (double)entity->scale.y;
    f->addTag("felled");
    if (!model.empty()) sc.add<MeshRenderer>(f)->model = model;
    RigidBody* rb = sc.add<RigidBody>(f);
    rb->shape = PropShape::Convex, rb->hulls = 4, rb->motion = Motion::Dynamic, rb->density = 500, rb->friction = 0.8f;
    felled = f->id;
    state = 1, timer = 0, pushed = false, landed = false;
    if (mr) mr->model = !stump.empty() ? wgAssetPath(stump) : strf("wgmesh:stump/%g/%g", trunkRadius, stumpHeight);
    if (RigidBody* sr = entity->get<RigidBody>()) {
      sr->shape = PropShape::Cylinder, sr->size = vec3(trunkRadius, stumpHeight * 0.5f, 0), sr->motion = Motion::Static;
      sr->onRemove(sc);   // re-made with the stump's shape
    }
    PlayParams pp;
    pp.spatial = true, pp.pos = xf.pos + up * 2.0;
    audio::play("synth:tree_creak", pp);
    kit::send(sc, "treeFelled", entity->id, h->lastAttacker);
    return;
  }
  Entity* f = sc.get(felled);
  timer += (float)dt;
  if (state == 1 || state == 2) {
    RigidBody* rb = f ? f->get<RigidBody>() : nullptr;
    if (!f) { state = 3; return; }
    if (!pushed && rb && rb->body != NO_BODY) {   // topple away from the blow: spin about the axis across it
      dvec3 away = xf.pos - hitFrom;
      away -= up * glm::dot(away, up);
      if (glm::length(away) < 1e-3 || hitFrom == dvec3(0)) away = xf.rot * dvec3(1, 0, 0);
      away = glm::normalize(away);
      WorldXf fx = sc.world(f);
      dvec3 axis = glm::normalize(glm::cross(up, away));
      dquat toFrame = glm::inverse(sc.world(sc.get(f->parent)).rot);   // physics runs in the terrain's frame
      physics().setAngularVelocity(rb->body, vec3(toFrame * (axis * 0.55)));
      physics().setVelocity(rb->body, vec3(toFrame * (away * 0.4)));
      (void)fx;
      pushed = true;
    }
    if (state == 1 && pushed && rb && rb->body != NO_BODY) {
      dvec3 fu = sc.world(f).rot * dvec3(0, 1, 0);
      float tilt = (float)glm::degrees(std::acos(std::clamp(glm::dot(fu, up), -1.0, 1.0)));
      float spin = glm::length(physics().angularVelocity(rb->body));
      if ((tilt > 60 && spin < 0.6f) || timer > 6) {   // on the ground: thud and dust
        state = 2, timer = 0;
        dvec3 mid = sc.world(f).pos + fu * 3.0 * (double)f->scale.y;
        PlayParams pp;
        pp.spatial = true, pp.pos = mid;
        audio::play("synth:thud", pp);
        u32 dust = vfxSpawn("smoke", mid);
        if (Entity* d = sc.get(dust)) d->addTag("tree_dust");
        kit::send(sc, "treeLanded", entity->id);
      }
    }
    if (state == 2 && timer > breakAfter) {   // into logs along the trunk
      WorldXf fx = sc.world(f);
      dvec3 fu = fx.rot * dvec3(0, 1, 0);
      for (int i = 0; i < logs; i++) {
        ItemStack st(item, 1);
        items::spawnPickup(sc, st, fx.pos + fu * (0.8 + i * 1.6) * (double)f->scale.y + up * 0.4, vec3(0));
      }
      std::vector<u32> dust;   // the dust goes too
      for (auto& [id, e] : sc.entities())
        if (e->hasTag("tree_dust") && glm::distance(sc.world(e.get()).pos, fx.pos) < 30) dust.push_back(id);
      for (u32 id : dust) sc.destroy(id);
      sc.destroy(felled);
      felled = 0;
      state = 3;
      kit::send(sc, "treeBroken", entity->id);
    }
  }
}

// ---- promotion of scatter trees -------------------------------------------------------------------------------------
static u32 promote(Scene& sc, Entity* te, const WgTreeLayer& L, const ScatterInstance& in) {
  const json& tj = L.tree;
  u32 id = 0;
  dquat rot = dquat(in.rot);
  if (!L.prefab.empty()) {
    id = prefabs::instantiate(sc, L.prefab, te->id, in.pos);
    if (Entity* e = sc.get(id)) e->rot = rot, e->scale = vec3(in.scale);
  } else {
    Entity* e = sc.create("Tree", te->id);
    e->pos = in.pos, e->rot = rot, e->scale = vec3(in.scale);
    sc.add<MeshRenderer>(e)->model = L.model;
    id = e->id;
  }
  Entity* e = sc.get(id);
  if (!e) return 0;
  e->addTag("tree");
  Tree* t = e->get<Tree>();
  if (!t) {
    t = sc.add<Tree>(e);
    t->health = tj.value("health", t->health);
    t->item = tj.value("item", t->item);
    t->logs = tj.value("logs", t->logs);
    t->breakAfter = tj.value("breakAfter", t->breakAfter);
    t->trunk = tj.value("trunk", t->trunk);
    t->stump = tj.value("stump", t->stump);
    t->stumpHeight = tj.value("stumpHeight", t->stumpHeight);
    t->trunkRadius = tj.value("trunkRadius", L.s->colliderRadius);
  }
  t->source = in.id;
  if (!e->get<Health>()) {
    Health* h = sc.add<Health>(e);
    h->max = h->current = t->health;
    h->invulnTime = 0.05f;
    h->hurtSound = "synth:thud", h->deathSound = "";
    h->knockbackScale = 0;
  }
  if (!e->get<RigidBody>()) {
    RigidBody* rb = sc.add<RigidBody>(e);
    rb->motion = Motion::Static, rb->shape = PropShape::Convex, rb->hulls = 4;
  }
  return id;
}

static void treesUpdate(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (sc.playing && authority()) {   // felling (entities made and removed here, not inside the scene's update)
    std::vector<u32> ids;
    for (auto& [id, e] : sc.entities())
      if (Tree* t = e->get<Tree>(); t && t->state != 3) ids.push_back(id);
    for (u32 id : ids)
      if (Entity* e = sc.get(id))
        if (Tree* t = e->get<Tree>()) t->step(sc, dt);
  }
  static double next = 0;
  double now = nowSeconds();
  if (now < next) return;
  next = now + 0.25;
  // every machine: the instances its Tree entities came from are hidden
  std::unordered_map<u32, std::unordered_map<u64, dvec3>> hidden;
  std::vector<std::pair<u32, Tree*>> trees;
  for (auto& [id, e] : sc.entities())
    if (Tree* t = e->get<Tree>(); t && t->source) hidden[e->parent][t->source] = e->pos, trees.push_back({id, t});
  for (auto& [tid, e] : sc.entities())
    if (e->get<Terrain>()) worldgenSyncHidden(tid, hidden[tid]);
  if (!sc.playing || !authority()) return;
  // promote choppable instances near players; untouched ones go back when everyone left
  std::vector<u32> tids;
  for (auto& [tid, e] : sc.entities()) if (e->get<Terrain>()) tids.push_back(tid);
  for (u32 tid : tids) {
    Entity* ep = sc.get(tid);
    if (!ep) continue;
    auto e = ep;   // (promote() makes entities: no iterator held)
    Terrain* t = e->get<Terrain>();
    if (!t || !t->rt || !t->rt->gen().hasBiomes()) continue;
    std::vector<dvec3> players;
    for (auto& [frame, local] : sc.physicsViewers) if (frame == tid) players.push_back(local);
    std::vector<WgTreeLayer> layers;
    worldgenTreeLayers(tid, layers);
    for (dvec3 p : players)
      for (auto& L : layers) {
        std::vector<ScatterInstance> near;
        scatterNear(*L.s, p, 8.0, near);
        for (auto& in : near)
          if (!hidden[tid].count(in.id)) {
            promote(sc, e, L, in);
            hidden[tid][in.id] = in.pos;
          }
      }
    std::vector<u32> drop;
    for (auto& [id, tr] : trees) {
      Entity* te = sc.get(id);
      if (!te || te->parent != tid || tr->state != 0) continue;
      Health* h = te->get<Health>();
      if (h && h->current < h->max) continue;   // touched: stays an entity
      bool near = false;
      for (dvec3 p : players) near |= glm::distance(p, te->pos) < 30;
      if (!near) drop.push_back(id);
    }
    for (u32 id : drop) sc.destroy(id);
  }
}

void treeRegister() {
  assetsAddModelProvider("wgmesh", provideMesh);
  ComponentType t;
  t.name = "Tree";
  t.category = "Gameplay";
  t.help = "A choppable tree: its Health takes the blows; at zero the trunk falls (a dynamic body), breaks into item pickups, the stump stays";
  t.make = [] { return std::make_unique<Tree>(); };
  t.fields = {
      KFIELD(Tree, health, FieldType::Float, 1, 10000, "damage to fell it"),
      KFIELD(Tree, item, FieldType::String, 0, 0, "item id it breaks into"),
      KFIELD(Tree, logs, FieldType::Int, 0, 50, "how many"),
      KFIELD(Tree, breakAfter, FieldType::Float, 0, 120, "seconds on the ground before it breaks"),
      KFIELD(Tree, trunk, FieldType::String, 0, 0, "model that falls (empty: this entity's model)"),
      KFIELD(Tree, stump, FieldType::String, 0, 0, "model left standing (empty: a procedural stump)"),
      KFIELD(Tree, stumpHeight, FieldType::Float, 0.05f, 3),
      KFIELD(Tree, trunkRadius, FieldType::Float, 0.05f, 3),
      KFIELD(Tree, source, FieldType::U64, 0, 0, "the scatter instance it was (hidden while this exists)"),
      KFIELD(Tree, state, FieldType::Int, 0, 3, "0 standing, 1 falling, 2 down, 3 stump"),
  };
  registerComponentType(t);
  // where the blow came from (the side it falls away from)
  kit::onDamage([](Scene& sc, Entity& e, DamageInfo& d) {
    Tree* t = e.get<Tree>();
    if (!t) return;
    if (d.source) if (Entity* s = sc.get(d.source)) t->hitFrom = sc.world(s).pos;
    if (t->hitFrom == dvec3(0) && d.hasPoint) t->hitFrom = d.point - dvec3(d.dir) * 2.0;
  });
  engine().addUpdateHook(treesUpdate);
  registerCommand("tree.chop", "tree.chop [damage=1000] [from x y z]: hit the Tree nearest the camera/player (tests); from: where the blow comes from",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    dvec3 w = en.editorCam.pos;
                    u32 pl = 0;
                    if (!en.players.empty())
                      if (Entity* p = sc.get(en.players[0].entity)) w = sc.world(p).pos, pl = p->id;
                    u32 best = 0;
                    double bd = 1e300;
                    for (auto& [id, e] : sc.entities())
                      if (Tree* t = e->get<Tree>(); t && t->state == 0) {
                        double d = glm::distance(sc.world(e.get()).pos, w);
                        if (d < bd) bd = d, best = id;
                      }
                    if (!best) return json{{"error", "no standing tree"}};
                    DamageInfo d;
                    d.amount = a.size() > 1 ? std::stof(a[1]) : 1000;
                    d.source = pl;
                    if (a.size() > 4) {
                      d.source = 0;
                      sc.get(best)->get<Tree>()->hitFrom = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
                    }
                    float dealt = kit::damage(sc, best, d);
                    return json{{"tree", best}, {"distance", bd}, {"dealt", dealt}};
                  });
  registerCommand("tree.goto", "tree.goto [range=300]: move the first player 4 m from the nearest choppable scatter tree (tests)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    if (en.players.empty()) return json{{"error", "not playing"}};
    Entity* pl = sc.get(en.players[0].entity);
    if (!pl) return json{{"error", "no player"}};
    double r = a.size() > 1 ? std::stod(a[1]) : 300;
    for (auto& [tid, e] : sc.entities()) {
      Terrain* t = e->get<Terrain>();
      if (!t || !t->rt) continue;
      WorldXf xf = sc.world(e.get());
      dvec3 p = xf.toLocal(sc.world(pl).pos);
      std::vector<WgTreeLayer> layers;
      worldgenTreeLayers(tid, layers);
      ScatterInstance best;
      double bd = 1e300;
      for (auto& L : layers) {
        std::vector<ScatterInstance> near;
        scatterNear(*L.s, p, r, near);
        for (auto& in : near)
          if (double d = glm::distance(in.pos, p); d < bd) bd = d, best = in;
      }
      if (bd > 1e299) continue;
      dvec3 up = t->rt->upAt(best.pos);
      dvec3 side = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0)));
      dvec3 g = t->rt->groundBelow(best.pos + side * 4.0 + up * 3.0) + up * 1.2;
      dvec3 w = xf.toWorld(g);
      runCommand(strf("lua scene.player().worldPosition = vec3(%.6f, %.6f, %.6f)", w.x, w.y, w.z));
      dvec3 tw = xf.toWorld(best.pos + up * 2.0);
      en.editorCam.pos = xf.toWorld(g + side * 7.0 + up * 2.5);
      en.editorCam.rot = glm::quatLookAt(glm::normalize(tw - en.editorCam.pos), glm::normalize(xf.rot * up));
      return json{{"terrain", e->name}, {"distance", bd}, {"tree", {tw.x, tw.y, tw.z}}};
    }
    return json{{"error", "no choppable tree in range"}};
  });
  registerCommand("tree.list", "tree.list [range=60]: Tree entities near the camera/player (state, health, source instance)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    dvec3 w = en.editorCam.pos;
    if (!en.players.empty())
      if (Entity* p = sc.get(en.players[0].entity)) w = sc.world(p).pos;
    double r = a.size() > 1 ? std::stod(a[1]) : 60;
    json out = json::array();
    for (auto& [id, e] : sc.entities())
      if (Tree* t = e->get<Tree>()) {
        double d = glm::distance(sc.world(e.get()).pos, w);
        if (d > r) continue;
        Health* h = e->get<Health>();
        out.push_back({{"id", id}, {"distance", d}, {"state", t->state}, {"health", h ? h->current : 0.0f}, {"source", std::to_string(t->source)},
                       {"felled", t->felled}});
      }
    int felled = 0;
    for (auto& [id, e] : sc.entities()) felled += e->hasTag("felled");
    return json{{"trees", out}, {"fallingBodies", felled}};
  });
}

}  // namespace kosmos
