// kit_brain.cpp: AI brains (kits.h §6) on BehaviorTree.CPP 4.11 (third_party/behaviortree_cpp, MIT). A Brain runs a
// BT.CPP v4 XML tree (Groot2-compatible format; project file, else data/ai/) at its tick rate, inside a per-frame time
// budget shared round-robin by every brain. The tree's blackboard gets these keys before each tick: self, target
// (Perception's), hasTarget, targetVisible, targetDistance, targetPos ("x y z"), health (0..1), heard, noisePos.
// Plain values (numbers, strings, bools) are copied back to Brain.blackboard (saved, inspector, Luau ai.get).
// Kosmos nodes (ports are strings; "{key}" reads the blackboard; a target is an entity id/name, "player", or "x y z"):
//   actions:    MoveTo target distance | Follow target distance | Wander radius | Patrol [points] | Flee from distance
//               | Stop | FaceTarget target | Attack target damage range cooldown type knockback | Wait seconds
//               | Sleep msec | PlayAnim clip | Say text seconds cooldown | SetSpeed speed | Emit event
//   conditions: HasTarget | CanSee target | InRange target range | HealthBelow fraction | HealthAbove fraction
//               | Heard seconds | IsDead target
//   decorators: Delay delay_msec, Timeout msec (game time: BT.CPP's own use threads and wall-clock time)
// Custom nodes: ai::registerAction / registerCondition (C++, dropped with the game module) and ai.action /
// ai.condition in Luau. Everything else of BT.CPP works as documented (Sequence, Fallback, Reactive*, Parallel,
// Script, preconditions such as _skipIf="health > 0.5", SubTree...).
#include <behaviortree_cpp/bt_factory.h>
#include <behaviortree_cpp/decorator_node.h>

#include <set>
#include <sstream>

#include "anim.h"
#include "graphics.h"
#include "kit_internal.h"
#include "nav.h"

namespace kosmos {
using namespace kiti;

struct BrainRt {
  BT::Tree tree;
  BT::Blackboard::Ptr bb;
  bool built = false, broken = false;
  std::string error, file;
  i64 mtime = 0;
  double next = 0;
  std::string lastNode;
};

namespace {
struct Cur { Scene* sc = nullptr; Entity* e = nullptr; Brain* b = nullptr; };
Cur g_cur;
double g_clock = 0;   // brain clock: game time while playing
size_t g_rr = 0;      // round-robin start
struct BrainStats { int brains = 0, ticked = 0, deferred = 0; double ms = 0, msAvg = 0, msMax = 0, perTickUs = 0; } g_stats;
std::unordered_map<u32, bool> g_unreachable;
std::unordered_map<u32, double> g_lastAttack;
std::set<Brain*>& liveBrains() { static std::set<Brain*> s; return s; }

struct NodeEntry {
  std::string name;
  ai::NodeFn tick;
  std::function<void(ai::NodeCtx&)> halt;
  std::function<bool(ai::NodeCtx&)> cond;
  std::vector<std::string> ports;
  bool condition = false;
  u64 epoch = 0;
};
std::map<std::string, std::shared_ptr<NodeEntry>>& nodes() { static std::map<std::string, std::shared_ptr<NodeEntry>> m; return m; }

// ---- reading ports: "{key}" from the blackboard (any plain type), else the attribute's text --------------------------
std::string anyToString(const BT::Any& a) {
  if (a.empty()) return "";
  if (a.isType<bool>()) return a.cast<bool>() ? "true" : "false";
  if (a.isType<std::string>() || a.isString()) return a.cast<std::string>();
  if (a.isNumber()) {
    double v = a.cast<double>();
    return v == std::floor(v) && std::abs(v) < 1e15 ? std::to_string((long long)v) : strf("%g", v);
  }
  auto s = a.tryCast<std::string>();
  return s ? s.value() : "";
}
json anyToJson(const BT::Any& a) {
  if (a.empty()) return nullptr;
  if (a.isType<bool>()) return a.cast<bool>();
  if (a.isType<std::string>() || a.isString()) return a.cast<std::string>();
  if (a.isNumber()) return a.cast<double>();
  return nullptr;
}
std::string bbString(const BT::Blackboard* bb, const std::string& key) {
  if (!bb) return "";
  auto e = bb->getEntry(key);
  if (!e) return "";
  std::unique_lock lk(e->entry_mutex);
  return anyToString(e->value);
}
void bbSet(const BT::Blackboard::Ptr& bb, const std::string& key, const json& v) {
  if (!bb || key.empty()) return;
  try {
    if (v.is_boolean()) bb->set<bool>(key, v.get<bool>());
    else if (v.is_number()) bb->set<double>(key, v.get<double>());
    else if (v.is_string()) bb->set<std::string>(key, v.get<std::string>());
    else if (v.is_null()) bb->unset(key);
  } catch (const std::exception& ex) {
    KWARN("brain: blackboard key '%s': %s", key.c_str(), ex.what());
  }
}
std::string portOf(const BT::TreeNode* n, const std::string& name, const std::string& def) {
  auto& ip = n->config().input_ports;
  auto it = ip.find(name);
  if (it == ip.end() || it->second.empty()) return def;
  const std::string& raw = it->second;
  if (raw.size() > 2 && raw.front() == '{' && raw.back() == '}') {
    std::string key = raw.substr(1, raw.size() - 2);
    BT::Blackboard* bb = n->config().blackboard.get();
    if (!key.empty() && key[0] == '@' && bb) bb = bb->rootBlackboard(), key = key.substr(1);
    std::string v = bbString(bb, key);
    return v.empty() ? def : v;
  }
  return raw;
}

// ---- the node classes ---------------------------------------------------------------------------------------------------------
struct NodeImpl {
  BT::TreeNode* node = nullptr;
  json state = json::object();
};
ai::Status run(NodeEntry& e, NodeImpl& impl, bool first, double& last) {
  if (!g_cur.e) return ai::Status::Failure;
  double dt = first ? 0.0 : g_clock - last;
  last = g_clock;
  if (first) impl.state = json::object();
  ai::NodeCtx ctx{*g_cur.sc, *g_cur.e, *g_cur.b, dt, first, &impl};
  return e.tick ? e.tick(ctx) : ai::Status::Failure;
}
BT::NodeStatus toBT(ai::Status s) { return s == ai::Status::Running ? BT::NodeStatus::RUNNING : s == ai::Status::Success ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE; }

class KAction : public BT::StatefulActionNode {
 public:
  KAction(const std::string& n, const BT::NodeConfig& c, std::shared_ptr<NodeEntry> e) : BT::StatefulActionNode(n, c), e_(std::move(e)) { impl_.node = this; }
  BT::NodeStatus onStart() override { return toBT(run(*e_, impl_, true, last_)); }
  BT::NodeStatus onRunning() override { return toBT(run(*e_, impl_, false, last_)); }
  void onHalted() override {
    if (!e_->halt || !g_cur.e) return;
    ai::NodeCtx ctx{*g_cur.sc, *g_cur.e, *g_cur.b, 0, false, &impl_};
    e_->halt(ctx);
  }
 private:
  std::shared_ptr<NodeEntry> e_;
  NodeImpl impl_;
  double last_ = 0;
};
class KCondition : public BT::ConditionNode {
 public:
  KCondition(const std::string& n, const BT::NodeConfig& c, std::shared_ptr<NodeEntry> e) : BT::ConditionNode(n, c), e_(std::move(e)) { impl_.node = this; }
  BT::NodeStatus tick() override {
    if (!g_cur.e || !e_->cond) return BT::NodeStatus::FAILURE;
    ai::NodeCtx ctx{*g_cur.sc, *g_cur.e, *g_cur.b, 0, true, &impl_};
    return e_->cond(ctx) ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE;
  }
 private:
  std::shared_ptr<NodeEntry> e_;
  NodeImpl impl_;
};
// game-time Delay and Timeout (BT.CPP's run a timer thread per node, on the wall clock)
class KDelay : public BT::DecoratorNode {
 public:
  KDelay(const std::string& n, const BT::NodeConfig& c) : BT::DecoratorNode(n, c) {}
  static BT::PortsList providedPorts() { return {BT::InputPort<BT::AnyTypeAllowed>("delay_msec")}; }
  void halt() override {
    started_ = false;
    BT::DecoratorNode::halt();
  }
 private:
  BT::NodeStatus tick() override {
    if (!started_) started_ = true, t0_ = g_clock, setStatus(BT::NodeStatus::RUNNING);
    if (g_clock - t0_ < kiti::num(portOf(this, "delay_msec", "0")) / 1000.0) return BT::NodeStatus::RUNNING;
    BT::NodeStatus s = child_node_->executeTick();
    if (s != BT::NodeStatus::RUNNING) started_ = false, resetChild();
    return s;
  }
  bool started_ = false;
  double t0_ = 0;
};
class KTimeout : public BT::DecoratorNode {
 public:
  KTimeout(const std::string& n, const BT::NodeConfig& c) : BT::DecoratorNode(n, c) {}
  static BT::PortsList providedPorts() { return {BT::InputPort<BT::AnyTypeAllowed>("msec")}; }
  void halt() override {
    started_ = false;
    BT::DecoratorNode::halt();
  }
 private:
  BT::NodeStatus tick() override {
    if (!started_) started_ = true, t0_ = g_clock;
    if (g_clock - t0_ > kiti::num(portOf(this, "msec", "1000")) / 1000.0) {
      haltChild();
      started_ = false;
      return BT::NodeStatus::FAILURE;
    }
    BT::NodeStatus s = child_node_->executeTick();
    if (s != BT::NodeStatus::RUNNING) started_ = false, resetChild();
    return s;
  }
  bool started_ = false;
  double t0_ = 0;
};

BT::BehaviorTreeFactory& factory() {
  static BT::BehaviorTreeFactory* f = nullptr;
  if (!f) {
    f = new BT::BehaviorTreeFactory();   // (never freed: trees may outlive static destruction order)
    for (const char* n : {"Sleep", "Delay", "Timeout"}) f->unregisterBuilder(n);
    f->registerNodeType<KDelay>("Delay");
    f->registerNodeType<KTimeout>("Timeout");
  }
  return *f;
}
void addToFactory(const std::shared_ptr<NodeEntry>& e) {
  BT::TreeNodeManifest m;
  m.type = e->condition ? BT::NodeType::CONDITION : BT::NodeType::ACTION;
  m.registration_ID = e->name;
  for (auto& p : e->ports) m.ports.insert(BT::InputPort<BT::AnyTypeAllowed>(p));   // (untyped: any blackboard value)
  auto& f = factory();
  f.unregisterBuilder(e->name);
  if (e->condition) f.registerBuilder(m, [e](const std::string& n, const BT::NodeConfig& c) { return std::make_unique<KCondition>(n, c, e); });
  else f.registerBuilder(m, [e](const std::string& n, const BT::NodeConfig& c) { return std::make_unique<KAction>(n, c, e); });
}
void rebuildAll() {
  for (Brain* b : liveBrains())
    if (b->rt) b->rt->built = false, b->rt->broken = false;
}

// ---- helpers for the built-in nodes -----------------------------------------------------------------------------------------------
struct Tgt { bool ok = false; u32 ent = 0; dvec3 w{0}; };
Tgt target(ai::NodeCtx& c, const std::string& port, const std::string& def = "{target}") {
  Tgt t;
  std::string s = c.port(port, def);
  if (s.empty() || s == "0") return t;
  std::istringstream ss(s);
  double x, y, z;
  if (ss >> x >> y >> z) {
    t.ok = true;
    t.w = dvec3(x, y, z);
    return t;
  }
  Entity* e = nullptr;
  char* end = nullptr;
  double id = std::strtod(s.c_str(), &end);
  if (end && *end == 0 && id > 0) e = c.sc.get((u32)id);
  if (!e) e = kit::entityArg(s);
  if (!e || e->id == c.self.id) return t;
  t.ok = true;
  t.ent = e->id;
  t.w = kit::actorCenter(c.sc, *e);
  return t;
}
dvec3 feetOf(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  if (!e) return dvec3(0);
  ActorShape s;
  return kit::actorShape(sc, *e, s) ? s.base : sc.world(e).pos;
}
// world -> the agent's navigation frame
dvec3 toNav(Scene& sc, u32 agent, dvec3 w) {
  u32 f = navFrameOf(agent);
  return f ? sc.world(f).toLocal(w) : toFrame(sc, w);
}
double distTo(ai::NodeCtx& c, const Tgt& t) {
  dvec3 me = kit::actorCenter(c.sc, c.self);
  if (!t.ent) return glm::distance(me, t.w);
  Entity* o = c.sc.get(t.ent);
  ActorShape a, b;
  double r = 0;
  if (kit::actorShape(c.sc, c.self, a)) r += a.radius;
  if (o && kit::actorShape(c.sc, *o, b)) r += b.radius;
  return std::max(0.0, glm::distance(me, t.w) - r);
}
void face(ai::NodeCtx& c, dvec3 w) {
  WorldXf xf = c.sc.world(&c.self);
  dvec3 up = upAt(c.sc, xf.pos), d = w - xf.pos;
  d -= up * glm::dot(d, up);
  if (glm::length(d) < 1e-4) return;
  WorldXf px = c.self.parent ? c.sc.world(c.self.parent) : WorldXf{};
  dvec3 fl = glm::inverse(px.rot) * glm::normalize(d), ul = glm::inverse(px.rot) * up;
  c.self.rot = glm::quatLookAt(fl, ul);
}

// navigation orders remember the node that gave them: a branch being halted after another one started (BT.CPP halts
// the old branch after ticking the new one) must not cancel the new branch's order
std::unordered_map<u32, const void*>& navOwner() { static std::unordered_map<u32, const void*> m; return m; }
void own(ai::NodeCtx& c) { navOwner()[c.self.id] = c.impl; }
bool mode(ai::NodeCtx& c, NavMode m) {
  NavAgent* na = c.self.get<NavAgent>();
  return na && na->mode == m;
}

void builtins() {
  using ai::Status;
  auto stopNav = [](ai::NodeCtx& c) {
    auto it = navOwner().find(c.self.id);
    if (it == navOwner().end() || it->second != c.impl) return;   // someone else's order now
    navOwner().erase(it);
    navStop(c.self.id);
  };
  ai::registerAction("MoveTo", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok) return Status::Failure;
    double arrive = c.portNum("distance", 0.8);
    dvec3 goal = t.ent ? feetOf(c.sc, t.ent) : t.w;
    if (c.first) g_unreachable.erase(c.self.id);
    if (c.first || g_clock > c.state().value("re", 0.0) || !mode(c, NavMode::MoveTo)) {
      c.state()["re"] = g_clock + 0.5;
      own(c);
      navSetTarget(c.self.id, toNav(c.sc, c.self.id, goal));
      if (NavAgent* na = c.self.get<NavAgent>()) na->arrivalDistance = (float)std::max(0.3, arrive * 0.8);
    }
    if (g_unreachable[c.self.id]) return Status::Failure;
    return glm::distance(feetOf(c.sc, c.self.id), goal) <= arrive + 0.3 ? Status::Success : Status::Running;
  }, {"target", "distance"}, stopNav);
  ai::registerAction("Follow", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok || !t.ent) return Status::Failure;
    double d = c.portNum("distance", 1.5);
    if (c.first || (u32)c.state().value("who", 0u) != t.ent || !mode(c, NavMode::Follow)) {
      c.state()["who"] = t.ent;
      own(c);
      navFollow(c.self.id, t.ent, (float)d);
    }
    return distTo(c, t) <= d + 0.2 ? Status::Success : Status::Running;
  }, {"target", "distance"}, stopNav);
  ai::registerAction("Wander", [](ai::NodeCtx& c) {
    if (c.first || !mode(c, NavMode::Wander)) {
      own(c);
      navWander(c.self.id, (float)c.portNum("radius", 10));
    }
    return Status::Running;
  }, {"radius"}, stopNav);
  ai::registerAction("Patrol", [](ai::NodeCtx& c) {
    if (c.first || (!mode(c, NavMode::Patrol) && !mode(c, NavMode::Wander))) {
      own(c);
      std::string pts = c.port("points", "");
      NavAgent* na = c.self.get<NavAgent>();
      if (pts.empty() && na) pts = na->patrol;
      std::vector<dvec3> v;
      std::stringstream ss(pts);
      std::string one;
      while (std::getline(ss, one, ';')) {
        std::istringstream p(one);
        double x, y, z;
        if (p >> x >> y >> z) v.push_back(dvec3(x, y, z));
      }
      if (v.empty()) navWander(c.self.id, 8);
      else navPatrol(c.self.id, v);
    }
    return Status::Running;
  }, {"points"}, stopNav);
  ai::registerAction("Flee", [](ai::NodeCtx& c) {
    Tgt t = target(c, "from");
    if (!t.ok) return Status::Failure;
    double want = c.portNum("distance", 15);
    dvec3 me = feetOf(c.sc, c.self.id);
    if (glm::distance(me, t.w) >= want) return Status::Success;
    if (c.first || g_clock > c.state().value("re", 0.0) || !mode(c, NavMode::MoveTo)) {
      c.state()["re"] = g_clock + 1.0;
      own(c);
      dvec3 up = upAt(c.sc, me), away = me - t.w;
      away -= up * glm::dot(away, up);
      away = glm::length(away) > 1e-4 ? glm::normalize(away) : dvec3(1, 0, 0);
      dvec3 goal = me + away * (want - glm::distance(me, t.w) + 4.0);
      u32 f = navFrameOf(c.self.id);
      dvec3 gl = toNav(c.sc, c.self.id, goal), snapped;
      if (f && navClosestPoint(f, gl, snapped, 6.0f)) gl = snapped;
      navSetTarget(c.self.id, gl);
      if (NavAgent* na = c.self.get<NavAgent>()) na->arrivalDistance = 0.6f;
    }
    return Status::Running;
  }, {"from", "distance"}, stopNav);
  ai::registerAction("Stop", [](ai::NodeCtx& c) {
    navStop(c.self.id);
    return Status::Success;
  });
  ai::registerAction("FaceTarget", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok) return Status::Failure;
    face(c, t.w);
    return Status::Success;
  }, {"target"});
  ai::registerAction("Attack", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok || !t.ent) return Status::Failure;
    Entity* o = c.sc.get(t.ent);
    if (!o || (o->get<Health>() && o->get<Health>()->dead)) return Status::Failure;
    if (distTo(c, t) > c.portNum("range", 2.0)) return Status::Failure;
    face(c, t.w);
    double cd = c.portNum("cooldown", 1.0);
    if (g_clock - g_lastAttack[c.self.id] < cd) return Status::Running;
    g_lastAttack[c.self.id] = g_clock;
    DamageInfo d;
    d.amount = (float)c.portNum("damage", 10);
    d.type = c.port("type", "physical");
    d.source = c.self.id;
    d.knockback = (float)c.portNum("knockback", 3);
    d.point = t.w;
    d.hasPoint = true;
    d.dir = vec3(glm::normalize(t.w - kit::actorCenter(c.sc, c.self)));
    kit::damage(c.sc, t.ent, d);
    kit::send(c.sc, "attacked", c.self.id, t.ent, json{{"dealt", d.dealt}});
    return Status::Success;
  }, {"target", "damage", "range", "cooldown", "type", "knockback"});
  // the combat kit (kits.h §8): a melee move of what it holds (a Combatant is added if missing), and a gun's shot
  ai::registerAction("Melee", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok || !t.ent || distTo(c, t) > c.portNum("range", 2.4)) return Status::Failure;
    face(c, t.w);
    if (!c.self.get<Combatant>()) c.sc.add<Combatant>(&c.self);
    Combatant* cb = c.self.get<Combatant>();
    if (cb->move) return Status::Running;
    return combat::attack(c.sc, c.self.id) ? Status::Success : Status::Failure;
  }, {"target", "range"});
  ai::registerAction("Shoot", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    if (!t.ok || !t.ent || distTo(c, t) > c.portNum("range", 40) || !weapons::def(c.sc, c.self.id)) return Status::Failure;
    face(c, t.w);
    ActorShape s;
    kit::actorShape(c.sc, c.self, s);
    dvec3 o = s.base + s.up * (double)(s.height * 0.85f);
    if (Entity* te = c.sc.get(t.ent)) t.w = kit::actorCenter(c.sc, *te);
    return weapons::trigger(c.sc, c.self.id, true, true, o, t.w - o) ? Status::Success : Status::Running;
  }, {"target", "range"});
  ai::registerAction("Wait", [](ai::NodeCtx& c) {
    if (c.first) c.state()["until"] = g_clock + c.portNum("seconds", 1);
    return g_clock >= c.state().value("until", 0.0) ? Status::Success : Status::Running;
  }, {"seconds"});
  ai::registerAction("Sleep", [](ai::NodeCtx& c) {
    if (c.first) c.state()["until"] = g_clock + c.portNum("msec", 1000) / 1000.0;
    return g_clock >= c.state().value("until", 0.0) ? Status::Success : Status::Running;
  }, {"msec"});
  // the entity's Animator, or one on a child (a model under the actor)
  auto animatorOf = [](ai::NodeCtx& c) -> std::pair<u32, Animator*> {
    if (Animator* a = c.self.get<Animator>()) return {c.self.id, a};
    for (u32 ch : c.self.children)
      if (Entity* ce = c.sc.get(ch))
        if (Animator* a2 = ce->get<Animator>()) return {ch, a2};
    return {0, nullptr};
  };
  ai::registerAction("PlayAnim", [animatorOf](ai::NodeCtx& c) {   // a graph state when the Animator has a graph, else a clip
    auto [id, a] = animatorOf(c);
    if (!a) return Status::Failure;
    std::string clip = c.port("clip", "");
    if (!a->graph.empty()) return animPlay(id, clip, (float)c.portNum("fade", 0.2)) ? Status::Success : Status::Failure;
    a->clip = clip;
    return Status::Success;
  }, {"clip", "fade"});
  ai::registerAction("SetAnimParam", [animatorOf](ai::NodeCtx& c) {   // value: a number, true/false, or "trigger"
    auto [id, a] = animatorOf(c);
    if (!a) return Status::Failure;
    std::string p = c.port("param", ""), v = c.port("value", "trigger");
    bool ok = v == "trigger" ? animTrigger(id, p) : v == "true" || v == "false" ? animSetBool(id, p, v == "true") : animSetFloat(id, p, (float)std::atof(v.c_str()));
    return ok ? Status::Success : Status::Failure;
  }, {"param", "value"});
  ai::registerAction("Say", [](ai::NodeCtx& c) {
    std::string text = c.port("text", "...");
    double cd = c.portNum("cooldown", 0);
    static std::unordered_map<u64, double> said;   // (entity, text) -> when
    u64 key = hashCombine(c.self.id, hashString(text));
    if (cd > 0 && said.count(key) && g_clock - said[key] < cd && g_clock >= said[key]) return Status::Success;
    said[key] = g_clock;
    ActorShape s;
    dvec3 at = kit::actorShape(c.sc, c.self, s) ? s.base + s.up * (double)(s.height + 0.35f) : c.sc.world(&c.self).pos;
    kit::floatText(at, text, vec4(1, 0.95f, 0.7f, 1), (float)c.portNum("seconds", 2), 0.2f);
    KLOG("%s says: %s", c.self.name.c_str(), text.c_str());
    kit::send(c.sc, "say", c.self.id, 0, json{{"text", text}});
    return Status::Success;
  }, {"text", "seconds", "cooldown"});
  ai::registerAction("SetSpeed", [](ai::NodeCtx& c) {
    if (NavAgent* na = c.self.get<NavAgent>()) na->speed = (float)c.portNum("speed", na->speed);
    return Status::Success;
  }, {"speed"});
  ai::registerAction("Emit", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    kit::send(c.sc, c.port("event", "brain"), c.self.id, t.ent);
    return Status::Success;
  }, {"event", "target"});
  ai::registerCondition("HasTarget", [](ai::NodeCtx& c) {
    Perception* p = c.self.get<Perception>();
    return p && p->target && c.sc.get(p->target);
  });
  ai::registerCondition("CanSee", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    return t.ok && t.ent && ai::canSee(c.sc, c.self.id, t.ent);
  }, {"target"});
  ai::registerCondition("InRange", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target");
    return t.ok && distTo(c, t) <= c.portNum("range", 2);
  }, {"target", "range"});
  ai::registerCondition("HealthBelow", [](ai::NodeCtx& c) {
    Health* h = c.self.get<Health>();
    return h && h->fraction() < c.portNum("fraction", 0.3);
  }, {"fraction"});
  ai::registerCondition("HealthAbove", [](ai::NodeCtx& c) {
    Health* h = c.self.get<Health>();
    return !h || h->fraction() > c.portNum("fraction", 0.5);
  }, {"fraction"});
  ai::registerCondition("Heard", [](ai::NodeCtx& c) {
    Perception* p = c.self.get<Perception>();
    if (!p) return false;
    double within = c.portNum("seconds", p->memory);
    for (auto& k : p->known)
      if (perceptionClock() - k.lastHeard <= within) return true;
    return false;
  }, {"seconds"});
  ai::registerCondition("IsDead", [](ai::NodeCtx& c) {
    Tgt t = target(c, "target", "self");
    Entity* e = t.ent ? c.sc.get(t.ent) : &c.self;
    Health* h = e ? e->get<Health>() : nullptr;
    return h && h->dead;
  }, {"target"});
}

// ---- building and ticking ------------------------------------------------------------------------------------------------------
std::string treePath(const std::string& rel) {
  if (rel.empty()) return "";
  if (isAbsPath(rel)) return rel;   // (platform)
  if (!paths::project().empty() && fileExists(paths::projectFile(rel))) return paths::projectFile(rel);
  if (fileExists(paths::data(rel))) return paths::data(rel);
  std::string base = rel.substr(rel.find_last_of('/') + 1);
  if (fileExists(paths::data("ai/" + base))) return paths::data("ai/" + base);
  return "";
}
void fillBlackboard(Scene& sc, Entity& e, BrainRt& rt) {
  auto& bb = rt.bb;
  bbSet(bb, "self", (double)e.id);
  bbSet(bb, "_clock", g_clock);
  Perception* p = e.get<Perception>();
  u32 t = p ? p->target : 0;
  Entity* te = sc.get(t);
  bbSet(bb, "target", (double)(te ? t : 0));
  bbSet(bb, "hasTarget", te != nullptr);
  const Perception::Known* k = p && te ? p->find(t) : nullptr;
  bbSet(bb, "targetVisible", k && k->visible);
  dvec3 tp = k ? k->lastPos : dvec3(0);
  bbSet(bb, "targetDistance", te ? glm::distance(kit::actorCenter(sc, e), tp) : 1e9);
  bbSet(bb, "targetPos", te ? strf("%.3f %.3f %.3f", tp.x, tp.y, tp.z) : std::string());
  Health* h = e.get<Health>();
  bbSet(bb, "health", h ? (double)h->fraction() : 1.0);
  bool heard = false;
  dvec3 np(0);
  if (p)
    for (auto& x : p->known)
      if (x.lastHeard > x.lastSeen && x.lastHeard > -1e8) heard = true, np = x.lastPos;
  bbSet(bb, "heard", heard);
  bbSet(bb, "noisePos", heard ? strf("%.3f %.3f %.3f", np.x, np.y, np.z) : std::string());
}
bool build(Scene& sc, Entity& e, Brain& b) {
  BrainRt& rt = *b.rt;
  rt.built = false;
  rt.file = treePath(b.tree);
  std::string text;
  if (rt.file.empty() || !readFile(rt.file, text)) {
    rt.broken = true;
    rt.error = "no tree file '" + b.tree + "'";
    b.status = "error: " + rt.error;
    KWARN("brain on '%s': %s", e.name.c_str(), rt.error.c_str());
    return false;
  }
  rt.mtime = fileMTime(rt.file);
  if (b.navAgent && !e.get<NavAgent>()) sc.add<NavAgent>(&e)->mode = NavMode::Idle;   // (MoveTo/Follow/Flee nodes walk through it)
  rt.bb = BT::Blackboard::create();
  for (auto& [k, v] : b.blackboard.items()) bbSet(rt.bb, k, v);
  fillBlackboard(sc, e, rt);
  try {
    rt.tree = factory().createTreeFromText(text, rt.bb);
  } catch (const std::exception& ex) {
    rt.broken = true;
    rt.error = ex.what();
    b.status = "error: " + rt.error;
    KWARN("brain on '%s' (%s): %s", e.name.c_str(), b.tree.c_str(), ex.what());
    return false;
  }
  rt.built = true;
  rt.broken = false;
  rt.error.clear();
  rt.next = 0;
  return true;
}
void halt(Scene& sc, Entity* e, Brain& b) {
  if (!b.rt || !b.rt->built) return;
  Cur keep = g_cur;
  g_cur = {&sc, e, &b};
  try {
    b.rt->tree.haltTree();
  } catch (const std::exception&) {
  }
  g_cur = keep;
  b.rt->tree = BT::Tree();
  b.rt->built = false;
}
const char* statusName(BT::NodeStatus s) {
  switch (s) {
    case BT::NodeStatus::RUNNING: return "running";
    case BT::NodeStatus::SUCCESS: return "success";
    case BT::NodeStatus::FAILURE: return "failure";
    case BT::NodeStatus::SKIPPED: return "skipped";
    default: return "idle";
  }
}
}  // namespace

// ---- Brain ---------------------------------------------------------------------------------------------------------------------
Brain::Brain() : rt(new BrainRt) { liveBrains().insert(this); }
Brain::~Brain() {
  liveBrains().erase(this);
  if (rt && rt->built) {
    Cur keep = g_cur;
    g_cur = {};
    try {
      rt->tree.haltTree();
    } catch (const std::exception&) {
    }
    g_cur = keep;
  }
  delete rt;
}
void Brain::onEdited(Scene& sc, const Field&) {
  halt(sc, entity, *this);
  rt->broken = false;
}
void Brain::onRemove(Scene& sc) {
  halt(sc, entity, *this);
  if (entity) navStop(entity->id);
}
void Brain::save(json& j) const { j["blackboard"] = blackboard; }
void Brain::load(Scene&, const json& j) {
  if (j.contains("blackboard") && j["blackboard"].is_object()) blackboard = j["blackboard"];
}

// ---- NodeCtx ------------------------------------------------------------------------------------------------------------------
namespace ai {
std::string NodeCtx::port(const std::string& name, const std::string& def) const {
  return impl ? portOf(static_cast<NodeImpl*>(impl)->node, name, def) : def;
}
double NodeCtx::portNum(const std::string& name, double def) const { return kiti::num(port(name, ""), def); }
json NodeCtx::get(const std::string& key) const {
  if (!brain.rt || !brain.rt->bb) return brain.blackboard.value(key, json());
  auto e = brain.rt->bb->getEntry(key);
  if (!e) return nullptr;
  std::unique_lock lk(e->entry_mutex);
  return anyToJson(e->value);
}
void NodeCtx::set(const std::string& key, const json& v) {
  brain.blackboard[key] = v;
  if (brain.rt) bbSet(brain.rt->bb, key, v);
}
json& NodeCtx::state() const { return static_cast<NodeImpl*>(impl)->state; }

void registerAction(const std::string& name, NodeFn tick, std::vector<std::string> ports, std::function<void(NodeCtx&)> haltFn) {
  auto e = std::make_shared<NodeEntry>();
  e->name = name;
  e->tick = std::move(tick);
  e->halt = std::move(haltFn);
  e->ports = std::move(ports);
  e->epoch = moduleEpoch();
  nodes()[name] = e;
  addToFactory(e);
  rebuildAll();
}
void registerCondition(const std::string& name, std::function<bool(NodeCtx&)> check, std::vector<std::string> ports) {
  auto e = std::make_shared<NodeEntry>();
  e->name = name;
  e->cond = std::move(check);
  e->condition = true;
  e->ports = std::move(ports);
  e->epoch = moduleEpoch();
  nodes()[name] = e;
  addToFactory(e);
  rebuildAll();
}
void reloadTrees() {
  Scene& sc = engine().scene;
  for (auto& [id, e] : sc.entities())
    if (Brain* b = e->get<Brain>()) {
      halt(sc, e.get(), *b);
      b->rt->broken = false;
    }
}
double budgetMs() { return settings().value("aiBudgetMs", 2.0); }
json get(Scene& sc, u32 entity, const std::string& key) {
  Entity* e = sc.get(entity);
  Brain* b = e ? e->get<Brain>() : nullptr;
  if (!b) return nullptr;
  if (b->rt && b->rt->bb) {
    auto en = b->rt->bb->getEntry(key);
    if (en) {
      std::unique_lock lk(en->entry_mutex);
      return anyToJson(en->value);
    }
  }
  return b->blackboard.value(key, json());
}
void set(Scene& sc, u32 entity, const std::string& key, const json& v) {
  Entity* e = sc.get(entity);
  Brain* b = e ? e->get<Brain>() : nullptr;
  if (!b) return;
  b->blackboard[key] = v;
  if (b->rt) bbSet(b->rt->bb, key, v);
}
}  // namespace ai

namespace kiti {
void brainsReloadIfChanged() {
  for (Brain* b : liveBrains())
    if (b->rt && (b->rt->built || b->rt->broken) && !b->rt->file.empty() && fileMTime(b->rt->file) != b->rt->mtime) {
      KLOG("brain: %s changed, rebuilding", b->tree.c_str());
      halt(engine().scene, b->entity, *b);
      b->rt->broken = false;
    }
}

void brainsFrame(Scene& sc, double dt) {
  if (!sc.playing) {   // Stop: trees start over next play
    for (Brain* b : liveBrains())
      if (b->rt->built) {
        halt(sc, b->entity, *b);
        b->status.clear();
        b->node.clear();
      }
    g_unreachable.clear();
    g_lastAttack.clear();
    navOwner().clear();
    return;
  }
  if (dt <= 0) return;
  g_clock += dt;
  std::vector<u32> ids;
  for (auto& [id, e] : sc.entities())
    if (e->get<Brain>()) ids.push_back(id);
  if (ids.empty()) return;
  std::sort(ids.begin(), ids.end());
  double t0 = nowSeconds(), budget = ai::budgetMs() / 1000.0;
  size_t n = ids.size(), start = g_rr % n;
  int ticked = 0, deferred = 0;
  for (size_t k = 0; k < n; k++) {
    size_t idx = (start + k) % n;
    if (k > 0 && nowSeconds() - t0 > budget) {   // out of time: the rest go first next frame
      g_rr = idx;
      deferred = (int)(n - k);
      break;
    }
    Entity* e = sc.get(ids[idx]);
    Brain* b = e ? e->get<Brain>() : nullptr;
    if (!b || !b->enabled || !e->enabled) continue;
    if (engine().simulates && !engine().simulates(*e)) continue;   // another machine runs it
    BrainRt& rt = *b->rt;
    if (Health* h = e->get<Health>(); h && h->dead) {
      if (rt.built) halt(sc, e, *b), navStop(e->id);
      b->status = "dead";
      b->node.clear();
      continue;
    }
    if (!rt.built) {
      if (rt.broken || !build(sc, *e, *b)) continue;
    }
    if (g_clock < rt.next) continue;
    rt.next = g_clock + 1.0 / std::max(0.5f, b->tickRate);
    fillBlackboard(sc, *e, rt);
    g_cur = {&sc, e, b};
    ticked++;
    BT::NodeStatus st = BT::NodeStatus::IDLE;
    try {
      st = rt.tree.tickOnce();
    } catch (const std::exception& ex) {
      rt.broken = true;
      rt.error = ex.what();
      b->status = "error: " + rt.error;
      KWARN("brain on '%s': %s", e->name.c_str(), ex.what());
      g_cur = {};
      halt(sc, e, *b);
      continue;
    }
    g_cur = {};
    if (!(e = sc.get(ids[idx])) || !(b = e->get<Brain>())) continue;   // (a node may have removed it)
    b->status = statusName(st);
    std::string running;
    rt.tree.applyVisitor([&](const BT::TreeNode* nd) {
      if (nd->type() == BT::NodeType::ACTION && nd->status() == BT::NodeStatus::RUNNING) running = nd->registrationName();
    });
    if (b->debug && running != rt.lastNode) KLOG("brain %s: %s -> %s (%s)", e->name.c_str(), rt.lastNode.c_str(), running.c_str(), b->status.c_str());
    rt.lastNode = running;
    b->node = running;
    for (auto& key : rt.bb->getKeyNames()) {   // plain values back to the component (saved, inspector, scripts)
      if (key.empty() || key[0] == '_') continue;
      auto en = rt.bb->getEntry(key);
      if (!en) continue;
      std::unique_lock lk(en->entry_mutex);
      json v = anyToJson(en->value);
      if (!v.is_null()) b->blackboard[key] = v;
    }
  }
  if (g_rr >= n) g_rr = 0;
  double ms = (nowSeconds() - t0) * 1000;
  g_stats.brains = (int)n;
  g_stats.ticked = ticked;
  g_stats.deferred = deferred;
  g_stats.ms = ms;
  g_stats.msAvg = g_stats.msAvg * 0.95 + ms * 0.05;
  g_stats.msMax = std::max(g_stats.msMax * 0.999, ms);
  if (ticked) g_stats.perTickUs = g_stats.perTickUs * 0.9 + ms * 1000 / ticked * 0.1;
}

void registerBrains() {
  ComponentType t{"Brain", "AI", "Runs a BehaviorTree.CPP v4 XML tree (ai/*.xml) with Kosmos nodes (MoveTo, Follow, Patrol, Flee, Attack, Say...) on a tick budget.", {}, [] { return std::make_unique<Brain>(); }};
  t.fields = {KFIELD(Brain, tree, FieldType::String, 0, 0, "BT.CPP v4 XML (project-relative; data/ai/ is the fallback)"), KFIELD(Brain, enabled, FieldType::Bool),
              KFIELD(Brain, tickRate, FieldType::Float, 0.5f, 60, "ticks per second"), KFIELD(Brain, debug, FieldType::Bool, 0, 0, "log what it does"),
              KFIELD(Brain, navAgent, FieldType::Bool, 0, 0, "add a NavAgent when it has none (off: flyers, swimmers, anything that moves itself)"),
              KFIELD(Brain, status, FieldType::String, 0, 0, "read-only"), KFIELD(Brain, node, FieldType::String, 0, 0, "read-only: the running action")};
  registerComponentType(t);
  builtins();
  navOnEvent([](const NavEvent& ev) {
    if (ev.kind == NavEventKind::Unreachable) g_unreachable[ev.agent] = true;
  });
  onEpochDrop([](u64 ep) {
    std::vector<std::string> gone;
    for (auto& [k, e] : nodes())
      if (e->epoch == ep) gone.push_back(k);
    for (auto& k : gone) {
      factory().unregisterBuilder(k);
      nodes().erase(k);
    }
    if (!gone.empty()) rebuildAll();
  });
  registerCommand("ai.list", "ai.list: every brain (status, running node, target)", [](auto&) {
    json r = json::array();
    for (auto& [id, e] : engine().scene.entities())
      if (Brain* b = e->get<Brain>()) {
        Perception* p = e->get<Perception>();
        Health* h = e->get<Health>();
        r.push_back(json{{"id", id}, {"name", e->name}, {"tree", b->tree}, {"status", b->status}, {"node", b->node}, {"target", p ? p->target : 0},
                         {"health", h ? h->current : -1}, {"error", b->rt->error}});
      }
    return r;
  });
  registerCommand("ai.bb", "ai.bb <entity> [key json]: a brain's blackboard (or set one value)", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    Brain* b = e ? e->get<Brain>() : nullptr;
    if (!b) return fail("no Brain on that entity");
    if (a.size() > 3) {
      json v = json::parse(a[3], nullptr, false);
      ai::set(engine().scene, e->id, a[2], v.is_discarded() ? json(a[3]) : v);
    }
    return b->blackboard;
  });
  registerCommand("ai.reload", "ai.reload: rebuild every brain's tree", [](auto&) {
    ai::reloadTrees();
    return json{{"ok", true}};
  });
  registerCommand("ai.budget", "ai.budget [ms]: the per-frame time all brains may use", [](auto& a) {
    if (a.size() > 1) settings()["aiBudgetMs"] = std::max(0.05, num(a[1], 2));
    return json(ai::budgetMs());
  });
  registerCommand("ai.spawn", "ai.spawn <count> [tree] [faction] [radius]: test NPCs (NavAgent, Health, Perception, Brain) round player 1", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    int n = a.size() > 1 ? std::clamp((int)num(a[1], 10), 1, 2000) : 10;
    std::string tree = a.size() > 2 ? a[2] : "ai/wander.xml", faction = a.size() > 3 ? a[3] : "wildlife";
    double rad = a.size() > 4 ? num(a[4], 20) : 20;
    Entity* f = sc.get(sc.activeFrame);
    Terrain* t = f ? f->get<Terrain>() : nullptr;
    Entity* p = sc.get(kit::playerEntity(0));
    if (!t || !t->rt || !p) return fail("play in a world with terrain first");
    Rng rng(hash64((u64)(nowSeconds() * 1000)));
    dvec3 c = p->pos;
    for (int i = 0; i < n; i++) {
      double ang = rng.uniform() * TAU, d = std::sqrt(rng.uniform()) * rad;
      Entity* e = sc.create(strf("AI test %d", i + 1), sc.activeFrame);
      e->pos = t->rt->groundBelow(c + dvec3(std::cos(ang) * d, 30, std::sin(ang) * d));
      sc.add<NavAgent>(e)->mode = NavMode::Idle;
      sc.add<Health>(e)->numbers = false;
      sc.add<Perception>(e)->faction = faction;
      sc.add<Brain>(e)->tree = tree;
    }
    return json{{"spawned", n}, {"tree", tree}};
  });
  registerCommand("ai.stats", "ai.stats: brains, how many ticked last frame, time per frame and per tick", [](auto&) {
    return json{{"brains", g_stats.brains}, {"tickedLastFrame", g_stats.ticked}, {"deferredLastFrame", g_stats.deferred}, {"ms", g_stats.ms},
                {"msAvg", g_stats.msAvg}, {"msMax", g_stats.msMax}, {"usPerTick", g_stats.perTickUs}, {"budgetMs", ai::budgetMs()},
                {"perception", perceptionStats()}};
  });
  registerCommand("ai.nodes", "ai.nodes: the Kosmos behaviour-tree nodes (and their ports)", [](auto&) {
    json r = json::object();
    for (auto& [k, e] : nodes()) r[k] = json{{"kind", e->condition ? "condition" : "action"}, {"ports", e->ports}};
    return r;
  });
  registerCommand("ai.tree", "ai.tree <entity>: the tree's nodes and their status now", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    Brain* b = e ? e->get<Brain>() : nullptr;
    if (!b || !b->rt->built) return fail("no running brain on that entity");
    json r = json::array();
    b->rt->tree.applyVisitor([&](const BT::TreeNode* nd) { r.push_back(json{{"name", nd->name()}, {"type", nd->registrationName()}, {"status", statusName(nd->status())}}); });
    return r;
  });
}
}  // namespace kiti

}  // namespace kosmos
