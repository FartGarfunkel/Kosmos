// streaming.cpp: stream sources, readiness holds, additive loads (streaming.h).
// Anchors and hysteresis after DokuQuest's StreamAnchor{pos, radius} (src/world/world.h, world.cpp World::stream; the
// owner's own code); the host keeping remote players' ground loaded after its LevelNet::streamAnchors.
#include "streaming.h"

#include <algorithm>

#include "app.h"
#include "net.h"

namespace kosmos {

// A place that must stay loaded while it exists: terrain detail is requested round it (not drawn from it) and, in the
// planet physics runs on, colliders within 14 m of it are built (a portal's far side, a parked ship, a quest area).
struct StreamAnchor : Component {
  static constexpr const char* TYPE = "StreamAnchor";
  const char* typeName() const override { return TYPE; }
  float radius = 64;           // metres of ground it keeps (detail follows the terrain's own distances)
  bool colliders = true;       // physics ground round it too (things resting there do not fall through)
};

namespace {
struct Hold {
  u32 frame = 0;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  double since = 0;
  std::string why;
  bool body = false;           // a prop's body (pinned here each frame), not a character
};
struct Additive {
  std::string path;
  u32 parent = 0, root = 0;
  dvec3 pos{0};
  std::function<void(u32)> done;
  std::atomic<int> state{0};   // 0 parsing (a job), 1 ready to make, 2 failed
  json file;
  std::vector<size_t> order;   // entities, parents first
  size_t next = 0;
  std::unordered_map<u32, u32> remap;
  std::vector<u32> made;
  double started = 0, mainMs = 0;
};
struct State {
  std::unordered_map<u32, Hold> holds;
  std::vector<std::shared_ptr<Additive>> adds;
  int sources = 0, anchors = 0, predicted = 0;
  double lastHoldMs = 0, worstHoldMs = 0;
  int holdsReleased = 0, holdsTimedOut = 0;
  double lastAdditiveMs = 0, lastAdditiveMainMs = 0, worstAdditiveSliceMs = 0;
};
State& S() {
  static State s;
  return s;
}
u32 frameOf(const Scene& sc, u32 id) {   // the planet / flat land an entity stands in
  for (const Entity* e = sc.get(id); e; e = sc.get(e->parent))
    if (e->get<Body>() || e->get<Terrain>()) return e->id;
  return 0;
}
}  // namespace

StreamBudgets& streaming::budgets() {
  static StreamBudgets b;
  return b;
}

static std::function<bool(u32, dvec3)> g_readyCheck;
void streaming::setReadyCheck(std::function<bool(u32, dvec3)> fn) { g_readyCheck = std::move(fn); }

bool streaming::ready(u32 frame, dvec3 pos, double radius) {
  Scene& sc = engine().scene;
  if (g_readyCheck && !g_readyCheck(frame, pos)) return false;
  Entity* fe = sc.get(frame);
  Terrain* t = fe ? fe->get<Terrain>() : nullptr;
  if (!t || !t->rt) return true;
  bool colliders = sc.playing && sc.activeFrame == frame && physics().ready();
  return t->rt->readyAround(pos, radius, colliders);
}

void streaming::hold(u32 entity, const char* why) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  if (!e) return;
  Hold h;
  h.frame = frameOf(sc, entity);
  h.pos = e->pos;   // (frame-local: players are children of their planet)
  h.since = nowSeconds();
  h.why = why ? why : "";
  if (h.frame && e->parent == h.frame && ready(h.frame, h.pos, budgets().colliderRadius)) return;   // nothing to wait for
  S().holds[entity] = h;
}
bool streaming::held(u32 entity) { return S().holds.count(entity) > 0; }

// a prop's body: kept still where it was put until the ground (and its colliders) under it is in. Play start puts every
// dynamic body standing in the physics frame on hold whose ground is not ready yet (a saved scene's props sank through
// ground whose colliders were still being built).
static BodyId bodyOfEntity(Entity& e) {
  if (auto* rb = e.get<RigidBody>(); rb && rb->motion == Motion::Dynamic) return rb->body;
  if (auto* g = e.get<Grid>(); g && g->physicsMode == GridPhysics::Dynamic) return g->body;
  return NO_BODY;
}
static bool dynamicBody(Entity& e) {
  if (auto* rb = e.get<RigidBody>()) return rb->motion == Motion::Dynamic && !rb->isSensor;
  if (auto* g = e.get<Grid>()) return g->physicsMode == GridPhysics::Dynamic;
  return false;
}
void streaming::holdBody(u32 entity, const char* why) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  if (!e || !dynamicBody(*e)) return;
  Hold h;
  h.frame = frameOf(sc, entity);
  if (!h.frame || e->parent != h.frame) return;   // (bodies of the frame physics runs in only)
  h.pos = e->pos, h.rot = e->rot, h.since = nowSeconds(), h.why = why ? why : "", h.body = true;
  if (ready(h.frame, h.pos, 4.0)) return;
  S().holds[entity] = h;
}
static bool g_holdProps = true;   // stream.props off: the old behaviour (tests compare)
static void holdPropsAtPlay(Scene& sc) {
  if (!g_holdProps) return;
  if (engine().simulates && net::role() == NetRole::Client) return;   // (a client's copies follow the server)
  int n = 0;
  for (auto& [id, e] : sc.entities())
    if (e->parent == sc.activeFrame && dynamicBody(*e) && !engine().character(id, false)) {
      size_t before = S().holds.size();
      streaming::holdBody(id, "props at play start");
      n += S().holds.size() > before;
    }
  if (n) KLOG("streaming: %d prop(s) held until the ground under them is in", n);
}

bool streaming::pinCharacter(u32 entity, Character& c) {
  auto it = S().holds.find(entity);
  if (it == S().holds.end()) return false;
  c.setPosition(it->second.pos);   // where it was put, not where one frame of falling took it
  c.setVelocity(vec3(0));
  return true;
}

void streaming::loadAdditive(const std::string& path, u32 parent, dvec3 pos, std::function<void(u32)> done) {
  auto a = std::make_shared<Additive>();
  a->path = path, a->parent = parent, a->pos = pos, a->done = std::move(done), a->started = nowSeconds();
  S().adds.push_back(a);
  jobs().submit([a] {   // read and parse off the main thread; order the entities parents first
    json j;
    if (!loadJson(a->path, j) || !j.is_object() || !j.contains("entities") || !j["entities"].is_array()) {
      a->state = 2;
      return;
    }
    std::unordered_map<u32, size_t> at;
    auto& es = j["entities"];
    for (size_t i = 0; i < es.size(); i++) at[es[i].value("id", 0u)] = i;
    std::vector<std::pair<int, size_t>> byDepth;
    for (size_t i = 0; i < es.size(); i++) {
      int d = 0;
      for (u32 p = es[i].value("parent", 0u); p && at.count(p) && d < 256; p = es[at[p]].value("parent", 0u)) d++;
      byDepth.push_back({d, i});
    }
    std::stable_sort(byDepth.begin(), byDepth.end(), [](auto& x, auto& y) { return x.first < y.first; });
    for (auto& [d, i] : byDepth) a->order.push_back(i);
    a->file = std::move(j);
    a->state = 1;
  });
}

static void stepAdditive(Additive& a, double budgetMs) {
  Scene& sc = engine().scene;
  double t0 = nowSeconds();
  auto& es = a.file["entities"];
  if (!a.root) {   // the root everything goes under, and fresh ids for all of them
    Entity* r = sc.create(a.file.value("name", std::string("Loaded")), sc.get(a.parent) ? a.parent : 0);
    r->pos = a.pos;
    a.root = r->id;
    for (auto& je : es) a.remap[je.value("id", 0u)] = sc.nextId++;
  }
  json versions = a.file.contains("componentVersions") ? a.file["componentVersions"] : json::object();
  while (a.next < a.order.size()) {
    json je = es[a.order[a.next++]];
    u32 oid = je.value("id", 0u), op = je.value("parent", 0u);
    je["id"] = a.remap[oid];
    je["parent"] = a.remap.count(op) ? a.remap[op] : a.root;
    je["guid"] = std::to_string(newGuid());
    sc.loadEntity(je, &versions);
    u32 id = a.remap[oid];
    if (Entity* e = sc.get(id))
      if (Entity* p = sc.get(e->parent)) p->children.push_back(id);
    a.made.push_back(id);
    if ((nowSeconds() - t0) * 1000 > budgetMs) break;
  }
  sc.revision++;
  double ms = (nowSeconds() - t0) * 1000;
  a.mainMs += ms;
  S().worstAdditiveSliceMs = std::max(S().worstAdditiveSliceMs, ms);
}

void streaming::update(double) {
  State& st = S();
  Engine& en = engine();
  Scene& sc = en.scene;
  // sources: anchors (detail everywhere; colliders in the frame physics runs in) and look-ahead points
  sc.streamViewers.clear();
  st.anchors = st.predicted = 0;
  for (auto& [id, e] : sc.entities()) {
    auto* a = e->get<StreamAnchor>();
    if (!a || !e->enabled) continue;
    sc.streamViewers.push_back(sc.world(e.get()).pos);
    st.anchors++;
    if (a->colliders && sc.playing && frameOf(sc, id) == sc.activeFrame && e->parent == sc.activeFrame) sc.physicsViewers.push_back({sc.activeFrame, e->pos});
  }
  if (sc.playing)
    for (auto& [id, e] : sc.entities()) {   // characters moving fast: colliders where they will be in ~0.6 s
      if (e->parent != sc.activeFrame) continue;
      Character* c = en.character(id, false);
      if (!c) continue;
      vec3 v = c->velocity();
      if (glm::length(v) > 4.0f) sc.physicsViewers.push_back({sc.activeFrame, c->position() + dvec3(v) * 0.6}), st.predicted++;
    }
  static bool wasPlaying = false;   // play started: props wait for their ground
  if (sc.playing && !wasPlaying) holdPropsAtPlay(sc);
  wasPlaying = sc.playing;
  for (auto& [id, h] : st.holds)   // held props: colliders are built round them, and they stay put meanwhile
    if (h.body && sc.playing && h.frame == sc.activeFrame) {
      sc.physicsViewers.push_back({h.frame, h.pos});
      if (Entity* e = sc.get(id); e && physics().ready())
        if (BodyId b = bodyOfEntity(*e); b != NO_BODY && physics().exists(b)) {
          physics().setTransform(b, h.pos, h.rot, false);
          physics().setVelocity(b, vec3(0));
          physics().setAngularVelocity(b, vec3(0));
          e->pos = h.pos, e->rot = h.rot;
        }
    }
  st.sources = (int)(sc.lodViewers.size() + sc.streamViewers.size() + sc.physicsViewers.size());
  // holds: let go once the ground under them is in
  double now = nowSeconds();
  for (auto it = st.holds.begin(); it != st.holds.end();) {
    Hold& h = it->second;
    Entity* e = sc.get(it->first);
    bool gone = !e || !sc.playing, ok = !gone && ready(h.frame, h.pos, h.body ? 4.0 : budgets().colliderRadius);
    bool late = now - h.since > budgets().holdSeconds;
    if (gone || ok || late) {
      double ms = (now - h.since) * 1000;
      if (!gone) {
        st.lastHoldMs = ms;
        st.worstHoldMs = std::max(st.worstHoldMs, ms);
        (ok ? st.holdsReleased : st.holdsTimedOut)++;
        if (ok && !h.body) KLOG("streaming: %s ready after %.0f ms (%s)", e->name.c_str(), ms, h.why.c_str());
        else KWARN("streaming: the ground under %s was not ready after %.0f s (%s): let go", e->name.c_str(), ms / 1000, h.why.c_str());
      }
      it = st.holds.erase(it);
    } else
      ++it;
  }
  // additive loads, a few entities a frame
  double budget = budgets().instantiateMs;
  for (auto it = st.adds.begin(); it != st.adds.end();) {
    Additive& a = **it;
    if (a.state == 0) {
      ++it;
      continue;
    }
    if (a.state == 2) {
      KERR("streaming: cannot load %s", a.path.c_str());
      if (a.done) a.done(0);
      it = st.adds.erase(it);
      continue;
    }
    if (budget > 0) {
      double t0 = nowSeconds();
      stepAdditive(a, budget);
      budget -= (nowSeconds() - t0) * 1000;
    }
    if (a.next >= a.order.size()) {
      st.lastAdditiveMs = (nowSeconds() - a.started) * 1000;
      st.lastAdditiveMainMs = a.mainMs;
      KLOG("streaming: %s is in (%zu entities, %.1f ms on the main thread over %.0f ms)", a.path.c_str(), a.made.size(), a.mainMs, st.lastAdditiveMs);
      if (a.done) a.done(a.root);
      it = st.adds.erase(it);
    } else
      ++it;
  }
}

json streaming::stats() {
  State& st = S();
  Scene& sc = engine().scene;
  json holds = json::array();
  for (auto& [id, h] : st.holds) holds.push_back({{"entity", id}, {"frame", h.frame}, {"seconds", nowSeconds() - h.since}, {"why", h.why}, {"body", h.body}});
  int missing = 0;
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->rt) missing += t->rt->missingWanted();
  StreamBudgets& b = budgets();
  return {{"sources", st.sources}, {"anchors", st.anchors}, {"lookAhead", st.predicted}, {"holds", holds},
          {"holdsReleased", st.holdsReleased}, {"holdsTimedOut", st.holdsTimedOut}, {"lastHoldMs", st.lastHoldMs}, {"worstHoldMs", st.worstHoldMs},
          {"bakedChunksWaited", missing}, {"additiveLoads", st.adds.size()}, {"lastAdditiveMs", st.lastAdditiveMs},
          {"lastAdditiveMainMs", st.lastAdditiveMainMs}, {"worstAdditiveSliceMs", st.worstAdditiveSliceMs},
          {"budgets", {{"terrainUploadMs", b.terrainUploadMs}, {"instantiateMs", b.instantiateMs}, {"captureMs", b.captureMs}, {"holdSeconds", b.holdSeconds}}},
          {"io", "world store IO thread (world.status)"}};
}

void registerStreaming() {
  {
    ComponentType t{"StreamAnchor", "World", "Keeps the ground round it loaded (detail, and colliders where physics runs): portals, landing sites, quest areas.", {}, [] { return std::make_unique<StreamAnchor>(); }};
    t.fields = {KFIELD(StreamAnchor, radius, FieldType::Float, 8, 4096, "metres"), KFIELD(StreamAnchor, colliders, FieldType::Bool, 0, 0, "physics ground too")};
    registerComponentType(t);
  }
  engine().addUpdateHook([](double dt) { streaming::update(dt); });
  auto num = [](const std::vector<std::string>& a, size_t i, double d) { return a.size() > i ? std::stod(a[i]) : d; };
  registerCommand("stream.status", "stream.status: stream sources, holds (readiness gates), additive loads, budgets", [](auto&) { return streaming::stats(); });
  registerCommand("stream.budget", "stream.budget [terrainUploadMs] [instantiateMs] [holdSeconds]: per-frame streaming budgets", [num](auto& a) {
    StreamBudgets& b = streaming::budgets();
    b.terrainUploadMs = num(a, 1, b.terrainUploadMs);
    b.instantiateMs = num(a, 2, b.instantiateMs);
    b.holdSeconds = num(a, 3, b.holdSeconds);
    return streaming::stats()["budgets"];
  });
  registerCommand("stream.ready", "stream.ready <frame entity> <x y z> [radius]: is the ground round a frame-local point loaded", [num](auto& a) {
    if (a.size() < 5) return json{{"error", "stream.ready <frame> x y z [radius]"}};
    return json{{"ready", streaming::ready((u32)std::stoul(a[1]), dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])), num(a, 5, 14.0))}};
  });
  registerCommand("stream.props", "stream.props [on|off]: hold props at play start until their ground is in (default on)", [](auto& a) {
    if (a.size() > 1) g_holdProps = a[1] != "off";
    return json{{"holdProps", g_holdProps}};
  });
  registerCommand("stream.ground", "stream.ground <terrain entity> <x y z>: the ground point under (or over) a frame-local point", [](auto& a) {
    if (a.size() < 5) return json{{"error", "stream.ground <terrain> x y z"}};
    Entity* e = engine().scene.get((u32)std::stoul(a[1]));
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t || !t->rt) return json{{"error", "not a terrain"}};
    dvec3 g = t->rt->groundBelow(dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])));
    return json{{"ground", {g.x, g.y, g.z}}};
  });
  registerCommand("stream.hold", "stream.hold <entity>: hold a character until the ground under it is loaded", [](auto& a) {
    if (a.size() < 2) return json{{"error", "stream.hold <entity>"}};
    streaming::hold((u32)std::stoul(a[1]), "stream.hold");
    return json{{"held", streaming::held((u32)std::stoul(a[1]))}};
  });
  registerCommand("stream.load", "stream.load <scene file> [x y z] [parent]: its entities into the live scene, a few a frame, under one root (unload: delete the root)", [num](auto& a) {
    if (a.size() < 2) return json{{"error", "stream.load <file> [x y z] [parent]"}};
    std::string p = a[1];
    if (!fileExists(p)) p = paths::projectFile(a[1]);
    if (!fileExists(p)) return json{{"error", "no such file"}};
    streaming::loadAdditive(p, a.size() > 5 ? (u32)std::stoul(a[5]) : 0, dvec3(num(a, 2, 0), num(a, 3, 0), num(a, 4, 0)));
    return json{{"loading", p}};
  });
}

}  // namespace kosmos
