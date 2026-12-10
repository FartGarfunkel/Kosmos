// kit_melee.cpp: (polishD) the blade, shields, dismemberment and tool actions of the combat kit (kits.h §8).
//  - The blade: a held weapon's edge (item "weapon.edge": two points in the hand socket's frame, "edgeRadius") swept
//    through the world each frame of a move's live window: from the hand socket when the attacker's animation swings
//    it (Combatant.swingPath), its pose interpolated between the frames, else along the move's arc from the shoulder.
//    The sweep meets raised shields first, then flesh: each animated body's bones as capsules from the skin (the bone
//    struck is the hit zone), else the actor's capsule; then the world through Jolt sphere casts along the edge
//    (loose bodies are knocked away at the contact point, walls and rock stop the blade). A hit gives hit stop (both
//    animations held a moment), a camera kick, blood or sparks lit by the scene, decals, a sound by surface and the
//    powered-ragdoll hit reaction where the blade went in. In a session the server sweeps, with the bodies of a
//    client's swing moved back to where that client saw them (net::rewoundPose).
//  - Shields: an item with "shield" data in the off hand is a box in front of a raised guard (or at the off-hand
//    socket). A blade driven square into it is stopped (the attacker recoils, or with a heavy weapon the defender is
//    pushed), a glancing one slides off; it costs the defender stamina and the shield wear (broken at 1); a guard
//    raised in the parry window staggers the attacker. Shots meet it too (kit_weapons.cpp).
//  - Dismemberment (the Dismember component, per species): each severable bone has its own health; a heavy enough
//    cutting blow on it severs it: the body hides that bone's vertices (anim_bones.cpp) and the limb falls as its own
//    physics piece with the same model showing only that limb. Gore (blood, decals) can be turned off per species and
//    by the "gore" setting.
//  - Tool actions: a press picks its move from what the attacker aims at (item "actions", else from its tags: an axe
//    chops trees and fights, a pickaxe mines rock, ore and terrain): a chop or a mining strike lands on the aimed
//    target (damage of the action's type, terrain dug, "toolHit" event for the game's resources).
// DokuQuest (the owner's game) gave the baseline: blade keys along drawn poses, the shield box, parry timing.
#include <deque>
#include <set>

#include "anim.h"
#include "audio.h"
#include "camera_rig.h"
#include "character.h"
#include "kit_internal.h"
#include "life.h"
#include "net.h"
#include "physics.h"
#include "physics_components.h"
#include "vfx.h"
#include "voxel.h"

namespace kosmos {
using namespace kiti;

// ---- components -----------------------------------------------------------------------------------------------------
struct Dismember : Component {
  static constexpr const char* TYPE = "Dismember";
  const char* typeName() const override { return TYPE; }
  std::string bones = "head neck arm hand leg foot tail wing";   // bone names (substrings) that can be cut off
  std::string fatal = "head neck";   // cutting these kills
  float limbHealth = 0.3f;           // each limb's own health, a share of Health.max
  float severShare = 0.12f;          // the least single cutting blow (a share of Health.max) that takes a limb off
  bool gore = true;                  // blood and its decals
  vec3 blood{0.38f, 0.02f, 0.02f};
  float limbLife = 45;               // seconds a cut-off limb stays (0 = for good)
  std::string severed;               // the bones cut off (the server's; replicated): "b_Head_05 b_LeftLeg01_015"
  // runtime
  std::map<int, float> hurt;         // node -> damage taken
  std::string applied;               // `severed` as hidden on this machine
  bool synced = false;
};
struct SeveredLimb : Component {     // a cut-off limb: the model frozen in its pose, only that bone's subtree shown
  static constexpr const char* TYPE = "SeveredLimb";
  const char* typeName() const override { return TYPE; }
  std::string bone;
  float life = 45;
  json pose = json::array();         // per node [tx ty tz rx ry rz rw sx sy sz]
  float age = 0;
  bool hidden = false;
  void save(json& j) const override { j["pose"] = pose; }
  void load(Scene&, const json& j) override {
    if (j.contains("pose")) pose = j["pose"];
  }
};

namespace {
constexpr int EDGE_PTS = 4;
struct Swing {   // the attacker's blade between frames (authority)
  bool have = false, socket = false;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  int move = -1;
  std::vector<u32> deflected, pushed;
  bool stopped = false;
};
std::unordered_map<u32, Swing>& swings() { static std::unordered_map<u32, Swing> m; return m; }
struct Freeze { float left = 0, speed = 1; };
std::unordered_map<u32, Freeze>& freezes() { static std::unordered_map<u32, Freeze> m; return m; }
struct PendingPush { u32 entity; vec3 v, w; int tries = 0; float waited = 0; };
std::vector<PendingPush>& pending() { static std::vector<PendingPush> v; return v; }
bool g_debug = false;
std::vector<json>* g_record = nullptr;   // melee.sweep: the hits of one test step

std::vector<std::string> words(const std::string& s) {
  std::vector<std::string> v;
  std::string w;
  for (char ch : s + " ")
    if (ch == ' ' || ch == ',' || ch == '|') {
      if (!w.empty()) v.push_back(w), w.clear();
    } else w += ch;
  return v;
}
dvec3 vecIn(const json& j) {
  if (!j.is_array() || j.size() < 3) return dvec3(0);
  return dvec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
}

const ItemDef* held(Scene& sc, u32 id, const char* slot) {
  Entity* e = sc.get(id);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  if (!eq) return nullptr;
  auto it = eq->worn.find(slot);
  return it == eq->worn.end() || it->second.empty() ? nullptr : items::def(it->second.id);
}
const json& weaponData(const ItemDef* d) {
  static const json none = json::object();
  return d && d->data.contains("weapon") && d->data["weapon"].is_object() ? d->data["weapon"] : none;
}
float numOr(const json& j, const char* k, float def) { return j.contains(k) && j[k].is_number() ? j[k].get<float>() : def; }
vec3 v3(const json& j, vec3 def) {
  if (!j.is_array() || j.size() < 3) return def;
  return vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}
Entity* findSocket(Scene& sc, Entity& e, const std::string& names) {   // "socket:<name>" below the actor
  std::vector<std::string> want;
  for (auto& w : words(names)) want.push_back("socket:" + w);
  std::vector<u32> stack(e.children.begin(), e.children.end());
  while (!stack.empty()) {
    Entity* c = sc.get(stack.back());
    stack.pop_back();
    if (!c) continue;
    for (auto& w : want)
      if (c->name == w) return c;
    stack.insert(stack.end(), c->children.begin(), c->children.end());
  }
  return nullptr;
}
void aimOf(Scene& sc, Entity& e, dvec3& fwd, dvec3& up) {
  WorldXf w = sc.world(&e);
  up = upAt(sc, w.pos);
  fwd = w.rot * dvec3(0, 0, -1);
  fwd -= up * glm::dot(fwd, up);
  fwd = glm::length(fwd) > 1e-6 ? glm::normalize(fwd) : dvec3(1, 0, 0);
  if (Script* s = e.get<Script>()) {
    double p = s->props.value("pitch", 0.0);
    fwd = glm::normalize(fwd * std::cos(p) + up * std::sin(p));
  }
}
void eyeOf(Scene& sc, Entity& e, dvec3& o, dvec3& d) {
  for (auto& pv : localPlayers())
    if (pv.entity == e.id) {
      o = pv.eye, d = pv.fwd;
      return;
    }
  ActorShape s;
  kit::actorShape(sc, e, s);
  o = s.base + s.up * (double)(s.height * 0.9f);
  dvec3 up;
  aimOf(sc, e, d, up);
}
int peerOf(u32 id) {
  if (!net::inSession() || net::role() != NetRole::Host) return 0;
  for (auto& p : net::players())
    if (p.entity == id) return p.peer;
  return 0;
}
// rays and boxes
bool rayBox(dvec3 o, dvec3 d, double len, dvec3 c, dquat rot, dvec3 half, double& t, dvec3& n) {
  dquat inv = glm::inverse(rot);
  dvec3 lo = inv * (o - c), ld = inv * d;
  double t0 = 0, t1 = len;
  int ax = -1;
  double sgn = 1;
  for (int i = 0; i < 3; i++) {
    if (std::abs(ld[i]) < 1e-12) {
      if (lo[i] < -half[i] || lo[i] > half[i]) return false;
      continue;
    }
    double a = (-half[i] - lo[i]) / ld[i], b = (half[i] - lo[i]) / ld[i];
    double s = -1;
    if (a > b) std::swap(a, b), s = 1;
    if (a > t0) t0 = a, ax = i, sgn = s;
    t1 = std::min(t1, b);
    if (t0 > t1) return false;
  }
  if (ax < 0) return false;   // (started inside)
  t = t0;
  dvec3 ln(0);
  ln[ax] = sgn;
  n = rot * ln;
  return true;
}
// closest points of segments p1q1 and p2q2: s, t along each
double segSeg(dvec3 p1, dvec3 q1, dvec3 p2, dvec3 q2, double& s, double& t) {
  dvec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
  double a = glm::dot(d1, d1), e = glm::dot(d2, d2), f = glm::dot(d2, r);
  s = t = 0;
  if (a < 1e-12 && e < 1e-12) return glm::length(r);
  if (a < 1e-12) t = std::clamp(f / e, 0.0, 1.0);
  else {
    double c = glm::dot(d1, r);
    if (e < 1e-12) s = std::clamp(-c / a, 0.0, 1.0);
    else {
      double b = glm::dot(d1, d2), den = a * e - b * b;
      s = den > 1e-12 ? std::clamp((b * f - c * e) / den, 0.0, 1.0) : 0.0;
      t = (b * s + f) / e;
      if (t < 0) t = 0, s = std::clamp(-c / a, 0.0, 1.0);
      else if (t > 1) t = 1, s = std::clamp((b - c) / a, 0.0, 1.0);
    }
  }
  return glm::length((p1 + d1 * s) - (p2 + d2 * t));
}
dquat basisY(dvec3 y, dvec3 hint) {   // a rotation whose +Y is y
  y = glm::normalize(y);
  dvec3 x = glm::cross(hint, y);
  if (glm::length(x) < 1e-6) x = glm::cross(dvec3(1, 0, 0), y);
  if (glm::length(x) < 1e-6) x = glm::cross(dvec3(0, 0, 1), y);
  x = glm::normalize(x);
  dvec3 z = glm::cross(x, y);
  return glm::quat_cast(dmat3(x, y, z));
}
void freeze(Scene& sc, u32 id, float secs) {   // hit stop: its animation held a moment
  Entity* e = sc.get(id);
  Animator* an = e ? e->get<Animator>() : nullptr;
  if (!an)
    for (u32 c : e ? e->children : std::vector<u32>{})
      if (Entity* ce = sc.get(c); ce && (an = ce->get<Animator>())) {
        id = c;
        break;
      }
  if (!an || secs <= 0) return;
  Freeze& f = freezes()[id];
  if (f.left <= 0) f.speed = an->speed;
  f.left = std::max(f.left, secs);
  an->speed = f.speed * 0.04f;
}
bool goreOn(Entity* e) {
  if (!settings().value("gore", true)) return false;
  if (e && (e->hasTag("bloodless") || e->hasTag("robot") || e->hasTag("metal"))) return false;
  if (Dismember* d = e ? e->get<Dismember>() : nullptr) return d->gore;
  return true;
}
vec3 bloodOf(Entity* e) {
  Dismember* d = e ? e->get<Dismember>() : nullptr;
  return d ? d->blood : vec3(0.38f, 0.02f, 0.02f);
}
}  // namespace

// ---- effects: here and on every client ------------------------------------------------------------------------------
namespace {
void fxHere(const json& m) {
  Scene& sc = engine().scene;
  std::string k = m.value("k", std::string());
  dvec3 p = vecIn(m.value("p", json())), n = vecIn(m.value("n", json()));
  if (glm::length(n) < 1e-6) n = upAt(sc, p);
  n = glm::normalize(n);
  u32 a = m.value("a", 0u), t = m.value("t", 0u);
  float stop = m.value("stop", 0.0f), kick = m.value("kick", 0.0f);
  if (stop > 0) {
    if (a) freeze(sc, a, stop);
    if (t) freeze(sc, t, stop);
  }
  if (kick > 0)
    for (auto& pv : localPlayers())
      if (pv.entity == a || pv.entity == t) cameraShake(pv.index, pv.entity == t ? kick * 1.4f : kick);
  std::string snd = m.value("s", std::string());
  if (!snd.empty()) audio::playAt(snd, p, m.value("v", 0.8f));
  if (engine().server) return;
  json cj = m.value("c", json::array({0.38, 0.02, 0.02}));
  vec3 col = v3(cj, vec3(0.38f, 0.02f, 0.02f));
  auto burst = [&](const char* preset, int count) {
    if (u32 v = vfxSpawn(preset, p)) {
      if (Entity* ve = sc.get(v)) {
        ve->rot = basisY(n, dvec3(0, 0, 1));
        if (count > 0) vfxBurst(v, count);
        if (auto* pe = ve->get<ParticleEmitter>(); pe && std::string(preset) == "blood") pe->colorA = col, pe->colorB = col * 0.6f;
      }
    }
  };
  if (k == "blood") {
    burst("blood", 0);
    if (m.value("decal", false)) {   // where the spray lands: below and behind the wound
      dvec3 up = upAt(sc, p), dir = glm::normalize(n * 0.4 - up);
      RayHit h;
      WorldXf fx = frameXf(sc);
      if (physics().ready() && physics().raycast(fx.toLocal(p), vec3(glm::inverse(fx.rot) * dir), 3.0, h))
        vfxSpawnDecal(fx.toWorld(h.pos), fx.rot * dvec3(h.normal), "blood", m.value("size", 0.6f), vec4(col * 2.2f, 0.95f), 40, DecalMode::Lit,
                      (float)((a * 7 + t * 13) % 360));
    }
  } else if (k == "sparks") burst("sparks", 0);
  else if (k == "chips" || k == "dust") burst("dust", 0);
}
void fxOut(Scene& sc, const json& m) {
  (void)sc;
  fxHere(m);
  if (net::inSession() && net::role() == NetRole::Host) net::rpc(net::RPC_OTHERS, "melee.fx", m);
}
json fxMsg(const char* kind, dvec3 p, dvec3 n, const std::string& sound, float vol) {
  return json{{"k", kind}, {"p", vecJson(p)}, {"n", vecJson(n)}, {"s", sound}, {"v", vol}};
}
}  // namespace

// ---- shields ----------------------------------------------------------------------------------------------------------
namespace {
struct ShieldBox { u32 owner = 0; dvec3 c{0}; dquat rot{1, 0, 0, 0}; dvec3 half{0.28, 0.38, 0.04}; dvec3 normal{0}; };
const json* shieldData(Scene& sc, u32 id) {
  const ItemDef* d = held(sc, id, "offhand");
  if (!d || !d->data.contains("shield")) return nullptr;
  return &d->data["shield"];
}
// the box a raised shield makes: in front of the chest, turned (up to `reach` degrees from the facing) and raised or
// lowered to meet what comes (`toward`: the blade's path, a shot's origin), as an arm would
bool shieldOf(Scene& sc, Entity& e, ShieldBox& b, const dvec3* toward = nullptr) {
  Combatant* c = e.get<Combatant>();
  const json* sd = c && c->blocking && c->staggerT <= 0 ? shieldData(sc, e.id) : nullptr;
  if (!sd) return false;
  if (Health* h = e.get<Health>(); h && h->dead) return false;
  vec3 size = v3(sd->value("size", json()), vec3(0.6f, 0.7f, 0.06f));
  b.owner = e.id;
  b.half = dvec3(size) * 0.5;
  ActorShape s;
  kit::actorShape(sc, e, s);
  dvec3 fwd, up;
  aimOf(sc, e, fwd, up);
  fwd -= s.up * glm::dot(fwd, s.up);
  fwd = glm::length(fwd) > 1e-6 ? glm::normalize(fwd) : dvec3(1, 0, 0);
  double hgt = s.height * 0.62;
  if (toward) {
    dvec3 to = *toward - s.base;
    hgt = std::clamp(glm::dot(to, s.up), (double)s.height * 0.4, (double)s.height * 0.85);
    to -= s.up * glm::dot(to, s.up);
    double reach = glm::radians(sd->value("reach", 75.0));
    if (glm::length(to) > 1e-6) {
      to = glm::normalize(to);
      double ang = std::acos(std::clamp(glm::dot(to, fwd), -1.0, 1.0));
      if (ang <= reach) fwd = to;
      else {   // as far round as the arm goes
        dvec3 side = glm::normalize(to - fwd * glm::dot(to, fwd) + dvec3(1e-9));
        fwd = glm::normalize(fwd * std::cos(reach) + side * std::sin(reach));
      }
    }
  }
  b.c = s.base + s.up * hgt + fwd * (double)(s.radius + 0.22f);
  if (sd->contains("socket"))   // (a game whose animation holds the shield: its socket's place)
    if (Entity* so = findSocket(sc, e, sd->value("socket", std::string()))) b.c = sc.world(so).pos + fwd * 0.06;
  dvec3 right = glm::normalize(glm::cross(fwd, s.up)), u2 = glm::cross(right, fwd);
  b.rot = glm::quat_cast(dmat3(right, u2, -fwd));
  b.normal = fwd;
  return true;
}
void wearShield(Scene& sc, u32 owner, float dmg) {
  Entity* e = sc.get(owner);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  const json* sd = shieldData(sc, owner);
  if (!eq || !sd) return;
  auto it = eq->worn.find("offhand");
  if (it == eq->worn.end()) return;
  float dur = std::max(1.0f, sd->value("durability", 150.0f));
  it->second.wear = std::min(1.0f, it->second.wear + dmg / dur);
  eq->rev++;
  if (it->second.wear >= 1.0f) {
    std::string id = it->second.id;
    it->second.clear();
    equipmentStats(sc, *e);
    if (Combatant* c = e->get<Combatant>()) c->blocking = false;
    fxOut(sc, fxMsg("chips", kit::actorCenter(sc, *e), dvec3(0), "synth:wood.break", 1.0f));
    kit::send(sc, "shieldBroken", owner, 0, json{{"item", id}});
  }
}
}  // namespace

namespace kiti {
// a shot's ray against raised shields (kit_weapons.cpp): the nearest, if before maxDist
bool shieldRay(Scene& sc, u32 ignore, dvec3 o, dvec3 d, double maxDist, double& dist, u32& owner, dvec3& normal) {
  bool any = false;
  for (u32 id : frameLists(sc).actors) {
    Entity* e = sc.get(id);
    ShieldBox b;
    if (!e || id == ignore || !shieldOf(sc, *e, b, &o)) continue;
    double t;
    dvec3 n;
    if (rayBox(o, d, maxDist, b.c, b.rot, b.half, t, n) && t < maxDist) maxDist = dist = t, owner = id, normal = n, any = true;
  }
  return any;
}
// a shot stopped by a shield: wear, stamina, sparks
void shieldTakesShot(Scene& sc, u32 owner, u32 shooter, float dmg, dvec3 at, dvec3 n) {
  Entity* e = sc.get(owner);
  Combatant* c = e ? e->get<Combatant>() : nullptr;
  if (!c) return;
  c->stamina = std::max(0.0f, c->stamina - c->blockCost * 0.5f);
  c->sinceSpend = 0;
  fxOut(sc, fxMsg("sparks", at, n, "synth:hook_clank", 0.8f));
  kit::send(sc, "blocked", owner, shooter, json{{"shield", true}, {"shot", true}, {"blow", dmg}});
  wearShield(sc, owner, dmg * 0.5f);
}
}  // namespace kiti

// ---- dismemberment ----------------------------------------------------------------------------------------------------
namespace {
bool nameHas(const std::string& name, const std::string& list) {
  std::string l = lower(name);
  for (auto& w : words(list))
    if (!w.empty() && l.find(lower(w)) != std::string::npos) return true;
  return false;
}
// the severable bone at or above a struck one
int severNode(u32 id, int node, const Dismember& dm) {
  for (int n = node, depth = 0; n >= 0 && depth < 4; n = animBoneParent(id, n), depth++)
    if (nameHas(animBoneName(id, n), dm.bones) && animBoneParent(id, n) >= 0) return n;
  return -1;
}
bool underHidden(u32 id, int node) {   // not drawn (a severed limb; for a cut-off piece: everything but its limb)
  bool inv = false;
  std::vector<int> h = animHiddenBones(id, &inv);
  if (h.empty()) return false;
  for (int n = node; n >= 0; n = animBoneParent(id, n))
    if (std::find(h.begin(), h.end(), n) != h.end()) return !inv;
  return inv;
}
void applySevered(Entity& e, Dismember& dm) {   // every machine: hide what the server cut off
  if (dm.synced && dm.applied == dm.severed) return;   // (the first time always: an id from an earlier scene may be hidden)
  std::vector<int> roots;
  for (auto& b : words(dm.severed))
    if (int n = animBoneNode(e.id, b); n >= 0) roots.push_back(n);
  if (!dm.severed.empty() && roots.empty()) return;   // (the model is not drawn yet)
  animHideBones(e.id, roots);
  dm.applied = dm.severed, dm.synced = true;
}
// the limb as its own physics piece: a capsule body round its bones carrying the same model, frozen in this pose,
// showing only that limb
u32 spawnLimb(Scene& sc, Entity& e, int node, dvec3 cutDir, float speed) {
  Animator* an = e.get<Animator>();
  MeshRenderer* mr = e.get<MeshRenderer>();
  if (!an || !mr || !an->model || an->nodes.size() != an->model->nodes.size()) return 0;
  std::vector<AnimBoneCapsule> caps, mine;
  animBoneCapsules(e.id, caps);
  for (auto& c : caps)
    for (int n = c.node; n >= 0; n = animBoneParent(e.id, n))
      if (n == node) {
        mine.push_back(c);
        break;
      }
  dvec3 joint;
  if (!animBoneWorld(e.id, node, joint)) return 0;
  dvec3 far = joint;
  float r = 0.03f;
  for (auto& c : mine) {
    for (dvec3 p : {c.a, c.b})
      if (glm::distance(p, joint) > glm::distance(far, joint)) far = p;
    r = std::max(r, c.radius);
  }
  WorldXf W = sc.world(&e);
  if (glm::distance(far, joint) < 0.02) far = joint + W.rot * dvec3(0, -0.1, 0);
  dvec3 axis = far - joint, center = (joint + far) * 0.5;
  double len = glm::length(axis);
  r = std::min(r, (float)(len * 0.5));
  WorldXf fx = frameXf(sc);
  Entity* L = sc.create("limb:" + animBoneName(e.id, node), sc.activeFrame);
  dquat P = basisY(axis, W.rot * dvec3(0, 0, 1));
  L->pos = fx.toLocal(center);
  L->rot = glm::inverse(fx.rot) * P;
  RigidBody* rb = sc.add<RigidBody>(L);
  rb->shape = PropShape::Box;   // (a box: a capsule rolls away down any slope)
  rb->size = vec3(r * 0.85f, std::max(0.01f, (float)len * 0.5f), r * 0.85f);
  rb->density = 950, rb->friction = 0.95f, rb->restitution = 0.05f;
  rb->color = vec3(0.5f, 0.15f, 0.12f);
  Entity* M = sc.create("mesh", L->id);
  M->pos = glm::inverse(P) * (W.pos - center);
  M->rot = glm::inverse(P) * W.rot;
  M->scale = e.scale;
  MeshRenderer* m2 = sc.add<MeshRenderer>(M);
  m2->model = mr->model, m2->texture = mr->texture, m2->tint = mr->tint, m2->material = mr->material;
  m2->resolve();
  Animator* a2 = sc.add<Animator>(M);
  a2->playing = false;
  SeveredLimb* sl = sc.add<SeveredLimb>(M);
  sl->bone = animBoneName(e.id, node);
  Dismember* dm = e.get<Dismember>();
  sl->life = dm ? dm->limbLife : 45;
  const Model& md = *an->model;
  json pose = json::array();
  for (size_t i = 0; i < md.nodes.size(); i++) {   // local TRS from the drawn globals (ragdolls included)
    int p = md.nodes[i].parent;
    mat4 G = an->nodes[i], Lm = p >= 0 ? glm::inverse(an->nodes[(size_t)p]) * G : G;
    vec3 t = vec3(Lm[3]), s(glm::length(vec3(Lm[0])), glm::length(vec3(Lm[1])), glm::length(vec3(Lm[2])));
    quat q = glm::normalize(glm::quat_cast(mat3(vec3(Lm[0]) / std::max(s.x, 1e-6f), vec3(Lm[1]) / std::max(s.y, 1e-6f), vec3(Lm[2]) / std::max(s.z, 1e-6f))));
    pose.push_back(json::array({t.x, t.y, t.z, q.x, q.y, q.z, q.w, s.x, s.y, s.z}));
  }
  sl->pose = pose;
  // what hung on its sockets (a sword in the hand) goes with it
  std::vector<u32> stack(e.children.begin(), e.children.end());
  while (!stack.empty()) {
    Entity* c = sc.get(stack.back());
    stack.pop_back();
    if (!c) continue;
    if (Socket* so = c->get<Socket>(); so && so->found >= 0) {
      bool under = false;
      for (int n = so->found; n >= 0 && !under; n = animBoneParent(e.id, n)) under = n == node;
      if (under) {
        std::vector<u32> kids = c->children;
        for (u32 k : kids) sc.setParent(k, L->id, true);
        continue;
      }
    }
    stack.insert(stack.end(), c->children.begin(), c->children.end());
  }
  dvec3 up = upAt(sc, center);
  dvec3 v = glm::normalize(cutDir + up * 0.6) * (double)std::clamp(speed, 0.8f, 2.5f);
  pending().push_back({L->id, vec3(glm::inverse(fx.rot) * v), vec3(glm::inverse(fx.rot) * glm::cross(up, cutDir)) * 6.0f, 0});
  return L->id;
}
// a cutting blow on a bone: its own health, then off
void cutBone(Scene& sc, Entity& e, int node, float cut, u32 src, dvec3 at, dvec3 dir) {
  Dismember* dm = e.get<Dismember>();
  Health* h = e.get<Health>();
  if (!dm || !h || cut <= 0 || node < 0) return;
  int sn = severNode(e.id, node, *dm);
  if (sn < 0 || underHidden(e.id, sn)) return;
  float& hurt = dm->hurt[sn];
  hurt += cut;
  float mx = std::max(1.0f, h->max);
  if (hurt < dm->limbHealth * mx || cut < dm->severShare * mx) return;
  std::string bone = animBoneName(e.id, sn);
  dm->severed += (dm->severed.empty() ? "" : " ") + bone;
  applySevered(e, *dm);
  dvec3 jp = at;
  animBoneWorld(e.id, sn, jp);
  u32 limb = spawnLimb(sc, e, sn, dir, cut * 0.05f);
  if (net::inSession() && net::role() == NetRole::Host)   // (the cut on every machine, also on bodies whose fields do not replicate)
    net::rpc(net::RPC_OTHERS, "melee.sever", json{{"e", e.id}, {"bone", bone}});
  if (goreOn(&e)) {
    json m = fxMsg("blood", jp, -dir, "synth:wood.break", 0.7f);
    m["decal"] = true, m["size"] = 1.0f, m["c"] = vecJson(dm->blood), m["t"] = e.id;
    fxOut(sc, m);
  }
  bool fatal = nameHas(bone, dm->fatal);
  kit::send(sc, "severed", e.id, src, json{{"bone", bone}, {"limb", limb}, {"fatal", fatal}, {"point", vecJson(jp)}});
  if (fatal && !h->dead) kit::kill(sc, e.id, src, "severed");
}
}  // namespace

// ---- the blade ------------------------------------------------------------------------------------------------------
namespace {
struct Contact {
  int kind = 0;          // 1 shield, 2 flesh, 3 world
  u32 entity = 0;        // the shield's owner / the actor / the body's entity
  int node = -1;         // flesh: the bone (-1: the capsule)
  dvec3 p{0}, n{0};
  BodyId body = NO_BODY;
  double sub = 1;        // where in the step
};
struct Edge { dvec3 a, b; };
Edge edgeAt(const MeleeSwing& mv, dvec3 pos, dquat rot) { return {pos + rot * dvec3(mv.edgeA), pos + rot * dvec3(mv.edgeB)}; }
// the arc fallback: from the shoulder, swept across the live window (slashes across, thrusts straight out)
void arcPose(Scene& sc, Entity& e, const MeleeSwing& m, float t, dvec3& pos, dquat& rot) {
  dvec3 fwd, up;
  aimOf(sc, e, fwd, up);
  dvec3 right = glm::normalize(glm::cross(fwd, up));
  ActorShape s;
  kit::actorShape(sc, e, s);
  pos = s.base + s.up * (double)(s.height * 0.78f) + right * (m.leftHand ? -0.25 : 0.25);
  float k = m.hitTo > m.hitFrom ? std::clamp((t - m.hitFrom) / (m.hitTo - m.hitFrom), 0.0f, 1.0f) : 1.0f;
  double ang = glm::radians((double)m.arc * (0.5 - k));
  dvec3 dir = glm::normalize(fwd * std::cos(ang) + right * std::sin(ang));
  double thrust = m.arc == 0 ? 0.75 + 0.25 * k : 1.0;
  pos += dir * (m.arcLen * thrust - (double)m.edgeB.y);   // (the edge's tip at the arc's reach)
  rot = basisY(dir, up);
}
// a body's flesh (bones, else its capsule), moved back to where `viewT` saw it
struct Flesh { u32 id; std::vector<AnimBoneCapsule> caps; bool bones; };
void fleshOf(Scene& sc, Entity& o, double viewT, Flesh& f) {
  f.id = o.id;
  f.bones = animBoneCapsules(o.id, f.caps) > 0;
  if (f.bones)
    std::erase_if(f.caps, [&](const AnimBoneCapsule& c) { return underHidden(o.id, c.node); });
  if (!f.bones || f.caps.empty()) {
    ActorShape s;
    f.caps.clear();
    f.bones = false;
    if (!kit::actorShape(sc, o, s)) return;
    AnimBoneCapsule c;
    c.a = s.base + s.up * (double)s.radius, c.b = s.base + s.up * (double)std::max(s.radius, s.height - s.radius), c.radius = s.radius;
    f.caps.push_back(c);
  }
  if (viewT > 0) {   // lag compensation: the whole body where it was then
    dvec3 pThen;
    dquat rThen;
    WorldXf fx = frameXf(sc), w = sc.world(&o);
    if (net::rewoundPose(o.id, viewT, pThen, rThen)) {
      dvec3 pNow = fx.toLocal(w.pos);
      dquat rNow = glm::inverse(fx.rot) * w.rot, d = rThen * glm::inverse(rNow);
      auto mv = [&](dvec3 p) { return fx.toWorld(pThen + d * (fx.toLocal(p) - pNow)); };
      for (auto& c : f.caps) c.a = mv(c.a), c.b = mv(c.b);
    }
  }
}
}  // namespace

namespace kiti {
void meleeSweep(Scene& sc, Entity& e, Combatant& c, const MeleeSwing& mv, float t0, float t1) {
  Swing& sw = swings()[e.id];
  if (sw.move != c.combo) sw = Swing{}, sw.move = c.combo;   // (a new move: its own sweep)
  // where the blade comes from: the hand socket when the animation swings it, else the arc
  Entity* so = findSocket(sc, e, mv.socket);
  bool sock = false;
  if (so && c.swingPath != 2) {
    std::string st = lower(animState(e.id));
    for (u32 ch : e.children)
      if (st.empty()) st = lower(animState(ch));
    sock = c.swingPath == 1 || st.find("attack") != std::string::npos || st.find("swing") != std::string::npos || st.find("slash") != std::string::npos ||
           st.find("strike") != std::string::npos || st.find("chop") != std::string::npos || st.find("stab") != std::string::npos;
  }
  dvec3 pos1;
  dquat rot1;
  if (sock) {
    WorldXf w = sc.world(so);
    pos1 = w.pos, rot1 = w.rot;
  } else arcPose(sc, e, mv, std::min(t1, mv.hitTo), pos1, rot1);
  bool live = t1 >= mv.hitFrom && t0 <= mv.hitTo && !sw.stopped;
  dvec3 pos0 = pos1;
  dquat rot0 = rot1;
  float ta = std::max(t0, mv.hitFrom), tb = std::min(t1, mv.hitTo);
  if (sock) {
    if (sw.have && sw.socket) pos0 = sw.pos, rot0 = sw.rot;
    else live = false;   // (the first frame: where the blade was is not known yet)
  } else arcPose(sc, e, mv, ta, pos0, rot0);
  sw.have = true, sw.socket = sock, sw.pos = pos1, sw.rot = rot1;
  if (!live || (int)c.hitThisMove.size() >= mv.strikes) return;
  auto poseAt = [&](double s, dvec3& p, dquat& r) {
    if (sock) p = glm::mix(pos0, pos1, s), r = glm::slerp(rot0, rot1, s);
    else arcPose(sc, e, mv, (float)(ta + (tb - ta) * s), p, r);
  };
  Edge E0 = edgeAt(mv, pos0, rot0), E1 = edgeAt(mv, pos1, rot1);
  dvec3 pm;
  dquat rm;
  poseAt(0.5, pm, rm);
  Edge Em = edgeAt(mv, pm, rm);
  double travel = glm::distance(E0.b, Em.b) + glm::distance(Em.b, E1.b);
  int n = std::clamp((int)std::ceil(travel / 0.04), 1, 32);
  int peer = peerOf(e.id);
  double viewT = peer > 0 ? net::viewTime(peer) : 0;
  // who can be struck: shields and flesh near the blade's path (rewound for a client's swing)
  dvec3 mid = (E0.a + E1.b) * 0.5;
  double reachR = travel + glm::distance(E1.a, E1.b) + 3.0;
  std::vector<ShieldBox> shields;
  std::vector<Flesh> flesh;
  for (u32 id : frameLists(sc).actors) {
    Entity* o = sc.get(id);
    if (!o || id == e.id || std::find(c.hitThisMove.begin(), c.hitThisMove.end(), id) != c.hitThisMove.end()) continue;
    if (std::find(sw.deflected.begin(), sw.deflected.end(), id) != sw.deflected.end()) continue;
    if (glm::distance(kit::actorCenter(sc, *o), mid) > reachR) continue;
    Health* h = o->get<Health>();
    if (h && h->dead && !o->get<Dismember>()) continue;   // (corpses only for cutting up)
    ShieldBox b;
    if (shieldOf(sc, *o, b, &mid)) {
      if (viewT > 0) {
        dvec3 pThen;
        dquat rThen;
        WorldXf fx = frameXf(sc), w = sc.world(o);
        if (net::rewoundPose(id, viewT, pThen, rThen)) {
          dquat d = (fx.rot * rThen) * glm::inverse(w.rot);
          b.c = fx.toWorld(pThen) + d * (b.c - w.pos), b.rot = d * b.rot, b.normal = d * b.normal;
        }
      }
      if (g_debug) KLOG("melee: %s's shield at (%.2f %.2f %.2f) facing (%.2f %.2f %.2f)", o->name.c_str(), b.c.x, b.c.y, b.c.z, b.normal.x, b.normal.y, b.normal.z);
      shields.push_back(b);
    }
    Flesh f;
    fleshOf(sc, *o, viewT, f);
    if (!f.caps.empty()) flesh.push_back(std::move(f));
  }
  if (g_debug)
    KLOG("melee: %s sweep %s (%s): %d steps, tip (%.2f %.2f %.2f) -> (%.2f %.2f %.2f), %d shields, %d bodies, peer %d rewound %.0f ms", e.name.c_str(), mv.name,
         sock ? "socket" : "arc", n, E0.b.x, E0.b.y, E0.b.z, E1.b.x, E1.b.y, E1.b.z, (int)shields.size(), (int)flesh.size(), peer,
         viewT > 0 ? (net::serverTime() - viewT) * 1000.0 : 0.0);
  float bladeR = std::max(0.01f, mv.edgeRadius);
  WorldXf fx = frameXf(sc);
  QueryFilter qf;
  dvec3 prevA = E0.a, prevB = E0.b;
  dquat prevR = rot0;
  for (int i = 1; i <= n && (int)c.hitThisMove.size() < mv.strikes && !sw.stopped; i++) {
    double s = (double)i / n;
    dvec3 p;
    dquat r;
    poseAt(s, p, r);
    Edge cur = edgeAt(mv, p, r);
    dvec3 motion = cur.b - prevB;
    Contact best;
    best.sub = 2;
    // 1. raised shields: the edge's points through the step, and the edge where it ends up
    for (auto& b : shields) {
      if (std::find(sw.deflected.begin(), sw.deflected.end(), b.owner) != sw.deflected.end()) continue;   // (slid off it already)
      for (int k = 0; k <= EDGE_PTS; k++) {
        double u = (double)k / EDGE_PTS;
        dvec3 a0 = glm::mix(prevA, prevB, u), a1 = glm::mix(cur.a, cur.b, u), d = a1 - a0;
        double len = glm::length(d), t;
        dvec3 nn;
        if (len > 1e-6 && rayBox(a0, d / len, len, b.c, b.rot, b.half + dvec3(bladeR), t, nn) && t / len < best.sub)
          best = Contact{1, b.owner, -1, a0 + d / len * t, b.normal, NO_BODY, t / len};
      }
      double t;
      dvec3 nn, d = cur.b - cur.a;
      double len = glm::length(d);
      if (best.kind != 1 && len > 1e-6 && rayBox(cur.a, d / len, len, b.c, b.rot, b.half, t, nn)) best = Contact{1, b.owner, -1, cur.a + d / len * t, b.normal, NO_BODY, 1};
    }
    // 2. flesh: the edge against each bone's capsule (and the tip's path, so a fast blade does not pass through)
    if (best.kind == 0)
      for (auto& f : flesh) {
        if (std::find(c.hitThisMove.begin(), c.hitThisMove.end(), f.id) != c.hitThisMove.end()) continue;
        double bestGap = 1e9;
        Contact hit;
        for (auto& cp : f.caps) {
          double s1, t1;
          double dEdge = segSeg(cur.a, cur.b, cp.a, cp.b, s1, t1);
          dvec3 onBlade = glm::mix(cur.a, cur.b, s1), onAxis = glm::mix(cp.a, cp.b, t1);
          double s2, t2;
          double dTip = segSeg(prevB, cur.b, cp.a, cp.b, s2, t2);
          if (dTip < dEdge) dEdge = dTip, onBlade = glm::mix(prevB, cur.b, s2), onAxis = glm::mix(cp.a, cp.b, t2);
          double gap = dEdge - cp.radius - bladeR;
          if (gap > 0.0 || gap >= bestGap) continue;
          bestGap = gap;
          dvec3 nn = onBlade - onAxis;
          nn = glm::length(nn) > 1e-6 ? glm::normalize(nn) : -glm::normalize(motion + dvec3(1e-9));
          hit = Contact{2, f.id, f.bones ? cp.node : -1, onAxis + nn * (double)cp.radius, nn, NO_BODY, s};
        }
        if (hit.kind) {
          best = hit;
          break;
        }
      }
    // 3. the world: sphere casts along the edge's points (Jolt): props are knocked, walls stop the blade
    if (best.kind == 0 && physics().ready() && sc.playing)
      for (int k = 1; k <= EDGE_PTS && best.kind == 0; k++) {
        double u = (double)k / EDGE_PTS;
        dvec3 a0 = glm::mix(prevA, prevB, u), a1 = glm::mix(cur.a, cur.b, u), d = a1 - a0;
        double len = glm::length(d);
        if (len < 1e-5) continue;
        RayHit h;
        qf.ignore = NO_BODY;
        for (int tries = 0; tries < 3; tries++) {
          if (!physics().sphereCast(fx.toLocal(a0), bladeR, vec3(glm::inverse(fx.rot) * (d / len)), len, h, qf)) break;
          u32 who = (u32)h.user;
          bool mine = false;
          for (Entity* x = sc.get(who); x && !mine; x = x->parent ? sc.get(x->parent) : nullptr) mine = x->id == e.id;
          if (mine || h.dist <= 1e-6) {   // (our own body parts, or a cast that began inside something)
            qf.ignore = h.body;
            continue;
          }
          u32 owner = who;
          for (Entity* x = sc.get(who); x; x = x->parent ? sc.get(x->parent) : nullptr)
            if (x->get<Health>()) {
              owner = x->id;
              break;
            }
          Entity* oe = sc.get(owner);
          bool actor = oe && oe->get<Health>() && owner != sc.activeFrame;
          if (actor && std::find(c.hitThisMove.begin(), c.hitThisMove.end(), owner) != c.hitThisMove.end()) break;
          if (actor && std::find(sw.deflected.begin(), sw.deflected.end(), owner) != sw.deflected.end()) break;
          best = Contact{actor ? 2 : 3, actor ? owner : who, -1, fx.toWorld(h.pos), fx.rot * dvec3(h.normal), h.body, s};
          break;
        }
      }
    prevA = cur.a, prevB = cur.b, prevR = r;
    if (best.kind == 0) continue;
    dvec3 dir = glm::length(motion) > 1e-6 ? glm::normalize(motion) : glm::normalize(cur.b - cur.a);
    if (g_debug) KLOG("melee: %s %s -> kind %d entity %u node %d at (%.2f %.2f %.2f)", e.name.c_str(), mv.name, best.kind, best.entity, best.node, best.p.x, best.p.y, best.p.z);
    if (best.kind == 1) {   // ---- a shield
      Entity* d = sc.get(best.entity);
      Combatant* dc = d ? d->get<Combatant>() : nullptr;
      if (!dc) continue;
      const json* sd = shieldData(sc, best.entity);
      // square on when the blade points into the face or drives into it; glancing when it lies along the face and slides
      dvec3 edgeDir = glm::normalize(cur.b - cur.a + dvec3(1e-9)), fn = glm::normalize(best.n);
      double square = std::max(std::abs(glm::dot(edgeDir, fn)), std::abs(glm::dot(dir, fn)));
      float dmg = mv.damage;
      if (dc->blockT < dc->parryWindow && dc->stamina >= dc->parryCost) {   // parried: the attacker reels
        dc->stamina -= dc->parryCost, dc->sinceSpend = 0;
        sw.stopped = true;
        combatStagger(sc, e, c, 1.2f, "parried");
        json m = fxMsg("sparks", best.p, best.n, "synth:hook_clank", 1.0f);
        m["a"] = e.id, m["t"] = best.entity, m["stop"] = 0.14f, m["kick"] = 0.35f;
        fxOut(sc, m);
        kit::send(sc, "parried", best.entity, e.id, json{{"blow", dmg}, {"shield", true}, {"point", vecJson(best.p)}});
        break;
      }
      float glance = sd ? sd->value("glance", 0.42f) : 0.42f;
      if (square < glance) {   // glancing: it slides off; the blade goes on (not into this one)
        sw.deflected.push_back(best.entity);
        dc->stamina = std::max(0.0f, dc->stamina - dc->blockCost * 0.4f * mv.impact), dc->sinceSpend = 0;
        wearShield(sc, best.entity, dmg * 0.2f);
        json m = fxMsg("sparks", best.p, best.n, "synth:hook_clank", 0.6f);
        m["a"] = e.id, m["stop"] = 0.04f;
        fxOut(sc, m);
        kit::send(sc, "deflected", best.entity, e.id, json{{"blow", dmg}, {"angle", glm::degrees(std::acos(std::clamp(square, 0.0, 1.0)))}});
        continue;
      }
      // square on: the blade stops; the attacker recoils, or a heavy blow drives the defender back
      sw.stopped = true;
      float cost = dc->blockCost * mv.impact * std::max(0.5f, dmg / 14.0f);
      float stability = sd ? sd->value("stability", 1.5f) : 1.5f;
      json m = fxMsg("sparks", best.p, best.n, "synth:hook_clank", 0.9f);
      m["a"] = e.id, m["t"] = best.entity, m["stop"] = 0.08f + 0.03f * mv.impact, m["kick"] = 0.2f * mv.impact;
      fxOut(sc, m);
      wearShield(sc, best.entity, dmg * 0.5f);
      if (dc->stamina < cost) {   // too tired to hold it: the guard breaks and the rest goes through
        dc->stamina = 0, dc->sinceSpend = 0;
        combatStagger(sc, *d, *dc, 0.8f, "guard broken");
        kit::send(sc, "guardBroken", best.entity, e.id, json{{"shield", true}});
        DamageInfo di;
        di.amount = dmg * 0.5f, di.source = e.id, di.point = best.p, di.hasPoint = true, di.dir = vec3(dir), di.traced = true;
        kit::damage(sc, best.entity, di);
        break;
      }
      dc->stamina -= cost, dc->sinceSpend = 0;
      float keep = sd ? sd->value("keep", 0.0f) : 0.0f;
      if (keep > 0) {
        DamageInfo di;
        di.amount = dmg * keep, di.source = e.id, di.point = best.p, di.hasPoint = true, di.dir = vec3(dir), di.traced = true;
        kit::damage(sc, best.entity, di);
      }
      if (mv.impact >= stability) {   // heavy: the defender is driven back
        dvec3 push = dir - upAt(sc, best.p) * glm::dot(dir, upAt(sc, best.p));
        if (glm::length(push) > 1e-6) {
          push = glm::normalize(push) * (double)(1.2f * mv.impact);
          if (Character* ch = engine().character(best.entity, false)) ch->setVelocity(ch->velocity() + vec3(glm::inverse(fx.rot) * push));
          pushRemote(sc, *d, push);
        }
      } else combatStagger(sc, e, c, 0.45f, "recoil");
      kit::send(sc, "blocked", best.entity, e.id, json{{"blow", dmg}, {"shield", true}, {"solid", true}, {"point", vecJson(best.p)}});
      break;
    }
    if (best.kind == 2) {   // ---- flesh
      Entity* o = sc.get(best.entity);
      if (!o) continue;
      c.hitThisMove.push_back(best.entity);
      std::string bone = best.node >= 0 ? animBoneName(best.entity, best.node) : std::string();
      if (bone.empty() && best.body != NO_BODY)
        if (Entity* part = sc.get((u32)physics().userOf(best.body)); part && part->id != best.entity) bone = part->name;   // (a body part)
      Health* h = o->get<Health>();
      bool corpse = h && h->dead;
      DamageInfo d;
      d.amount = mv.damage;
      d.type = "physical";
      d.source = e.id;
      d.point = best.p;
      d.hasPoint = true;
      d.zone = bone;
      d.dir = vec3(dir);
      d.knockback = 2.2f * mv.impact;
      d.pierce = mv.pierce;
      d.traced = true;
      float dealt = corpse ? 0.0f : kit::damage(sc, best.entity, d);
      bool armoured = h && h->armour >= 20;
      bool gore = goreOn(o) && !armoured;
      json m = fxMsg(gore ? "blood" : "sparks", best.p, best.n, armoured ? "synth:hook_clank" : (d.multiplier > 1.2f ? "synth:crit" : "synth:hit"), 0.9f);
      m["a"] = e.id, m["t"] = best.entity, m["stop"] = corpse ? 0.03f : 0.05f + 0.035f * mv.impact, m["kick"] = corpse ? 0.0f : 0.12f + 0.1f * mv.impact;
      m["decal"] = gore, m["c"] = vecJson(bloodOf(o));
      fxOut(sc, m);
      if (!d.cancel) {
        c.hitStop = std::max(c.hitStop, 0.05f + 0.035f * mv.impact);
        if (mv.cut > 0) cutBone(sc, *o, best.node, mv.damage * mv.cut * (corpse ? 1.0f : std::max(1.0f, d.multiplier)), e.id, best.p, dir);
        if (corpse && best.body != NO_BODY) physics().addImpulseAt(best.body, vec3(glm::inverse(fx.rot) * dir) * (6.0f * mv.impact), fx.toLocal(best.p));
      }
      if (g_record) g_record->push_back(json{{"target", best.entity}, {"bone", bone}, {"zone", d.zone}, {"damage", dealt}, {"point", vecJson(best.p)}});
      kit::send(sc, "attackHit", e.id, best.entity,
                json{{"move", mv.name}, {"damage", dealt}, {"zone", d.zone}, {"bone", bone}, {"point", vecJson(best.p)}, {"normal", vecJson(best.n)}, {"corpse", corpse}});
      continue;
    }
    // ---- the world: loose things are knocked away, the rest stops the blade
    Entity* we = sc.get(best.entity);
    RigidBody* rb = we ? we->get<RigidBody>() : nullptr;
    int surf = best.body != NO_BODY ? physics().bodySurface(best.body) : -1;
    std::string tag = surf >= 0 ? surfaceSound(surf) : (rb ? "wood" : "stone");
    if (rb && rb->motion == Motion::Dynamic && best.body != NO_BODY) {
      if (std::find(sw.pushed.begin(), sw.pushed.end(), best.entity) == sw.pushed.end()) {
        sw.pushed.push_back(best.entity);
        float speed = (float)(glm::length(motion) * n / std::max(1e-3f, tb - ta));   // the edge's speed there, m/s
        float imp = std::clamp(speed, 2.0f, 14.0f) * 0.35f * mv.impact * std::max(0.5f, mv.weight);
        physics().addImpulseAt(best.body, vec3(glm::inverse(fx.rot) * dir) * imp, fx.toLocal(best.p));
        json m = fxMsg("dust", best.p, best.n, "synth:" + tag + ".dig", 0.6f);
        m["a"] = e.id, m["stop"] = 0.03f;
        fxOut(sc, m);
        kit::send(sc, "bladeHit", e.id, best.entity, json{{"point", vecJson(best.p)}, {"surface", tag}, {"impulse", imp}});
      }
      continue;
    }
    sw.stopped = true;
    bool hard = tag == "stone" || tag == "metal" || tag == "glass";
    json m = fxMsg(hard ? "sparks" : "dust", best.p, best.n, "synth:" + tag + ".dig", 0.9f);
    m["a"] = e.id, m["stop"] = 0.1f, m["kick"] = 0.15f;
    fxOut(sc, m);
    c.hitStop = std::max(c.hitStop, 0.1f);
    kit::send(sc, "bladeStopped", e.id, best.entity, json{{"point", vecJson(best.p)}, {"normal", vecJson(best.n)}, {"surface", tag}});
    if (hard) combatStagger(sc, e, c, 0.3f, "recoil");
    break;
  }
  (void)prevR;
}

// ---- tool actions -----------------------------------------------------------------------------------------------------
namespace {
json actionsOf(const ItemDef* d) {
  if (!d) return json::array();
  if (d->data.contains("actions") && d->data["actions"].is_array()) return d->data["actions"];
  const json& w = weaponData(d);
  float dmg = numOr(w, "damage", 10);
  if (d->hasTag("axe")) return json::array({json{{"target", "tree wood"}, {"move", "chop"}, {"type", "wood"}, {"damage", dmg * 1.5f}}, json{{"target", "creature"}, {"move", "swing"}}});
  if (d->hasTag("pickaxe"))
    return json::array({json{{"target", "rock ore terrain"}, {"move", "mine"}, {"type", "mining"}, {"damage", dmg * 1.5f}, {"dig", 0.35}}, json{{"target", "creature"}, {"move", "swing"}}});
  return json::array();
}
// what the aim lands on: tree, rock, ore, terrain, creature, object ("" nothing)
std::string classify(Scene& sc, u32 hit, u32& owner) {
  owner = hit;
  if (!hit || hit == sc.activeFrame) return hit ? "terrain" : "";
  for (Entity* x = sc.get(hit); x; x = x->parent ? sc.get(x->parent) : nullptr) {
    for (const char* t : {"tree", "wood", "ore", "rock", "stone"})
      if (x->hasTag(t)) {
        owner = x->id;
        return std::string(t) == "wood" ? "tree" : std::string(t) == "stone" ? "rock" : t;
      }
    if (Plant* p = x->get<Plant>()) {
      owner = x->id;
      std::string sp = p->species.substr(0, p->species.find(':'));
      return sp == "tree" || sp == "conifer" || sp == "palm" || sp == "bush" ? "tree" : sp == "crystal" ? "ore" : "object";
    }
    if (x->get<Terrain>()) return owner = x->id, "terrain";
    if (x->get<Health>()) return owner = x->id, "creature";
  }
  return "object";
}
bool aimHit(Scene& sc, Entity& e, double reach, u32& hit, dvec3& at, dvec3& n) {
  dvec3 o, d;
  eyeOf(sc, e, o, d);
  ActorHit ah;
  if (!kit::hitscan(sc, o, d, reach, ah, e.id)) return false;
  hit = ah.entity, at = ah.point, n = ah.normal;
  return true;
}
}  // namespace

// a press: the action the aim picks ("" = an ordinary swing). Sets the Combatant's tool fields.
std::string meleeToolPick(Scene& sc, Entity& e, Combatant& c) {
  c.tool = -1, c.toolKind.clear(), c.toolTarget = 0, c.toolDone = false;
  json acts = actionsOf(held(sc, e.id, "mainhand"));
  if (acts.empty()) return "";
  u32 hit = 0, owner = 0;
  dvec3 at, n;
  std::string kind = aimHit(sc, e, 2.6, hit, at, n) ? classify(sc, hit, owner) : "";
  if (g_debug) {
    dvec3 o, d;
    eyeOf(sc, e, o, d);
    KLOG("melee: %s aims from (%.2f %.2f %.2f) along (%.2f %.2f %.2f): %u '%s' (%d actions)", e.name.c_str(), o.x, o.y, o.z, d.x, d.y, d.z, hit, kind.c_str(), (int)acts.size());
  }
  for (size_t i = 0; i < acts.size(); i++) {
    const json& a = acts[i];
    std::string tg = a.value("target", std::string()), mvn = a.value("move", std::string("swing"));
    bool match = tg == "any" || (!kind.empty() && nameHas(kind, tg)) || (kind.empty() && nameHas("creature", tg) && mvn == "swing");
    if (!match) continue;
    if (mvn == "swing") return "";
    c.tool = (int)i, c.toolKind = mvn, c.toolTarget = owner;
    return mvn;
  }
  return "";
}
// the strike of a chop / mining move, at its live window: on what the aim finds now
void meleeToolStrike(Scene& sc, Entity& e, Combatant& c, const MeleeSwing& mv) {
  if (c.toolDone || c.tool < 0) return;
  c.toolDone = true;
  json acts = actionsOf(held(sc, e.id, "mainhand"));
  if (c.tool >= (int)acts.size()) return;
  const json& a = acts[(size_t)c.tool];
  u32 hit = 0, owner = 0;
  dvec3 at, n;
  if (!aimHit(sc, e, 2.6, hit, at, n)) {
    kit::send(sc, "toolMiss", e.id, 0, json{{"action", c.toolKind}});
    return;
  }
  std::string kind = classify(sc, hit, owner);
  if (!nameHas(kind, a.value("target", std::string()))) {
    kit::send(sc, "toolMiss", e.id, owner, json{{"action", c.toolKind}, {"target", kind}});
    return;
  }
  float dmg = a.value("damage", mv.damage);
  std::string type = a.value("type", std::string("physical"));
  float dealt = 0;
  Entity* te = sc.get(owner);
  if (te && te->get<Health>() && owner != sc.activeFrame) {
    DamageInfo d;
    d.amount = dmg, d.type = type, d.source = e.id, d.point = at, d.hasPoint = true, d.traced = true, d.ignoreInvuln = true;
    dealt = kit::damage(sc, owner, d);
  }
  float dig = a.value("dig", 0.0f);
  WorldXf fx = frameXf(sc);
  if (kind == "terrain" && dig > 0)
    if (Entity* f = sc.get(sc.activeFrame))
      if (Terrain* t = f->get<Terrain>(); t && t->rt) {
        SdfEdit ed;
        ed.kind = EditKind::Dig;
        ed.center = fx.toLocal(at);
        ed.radius = dig;
        ed.normal = vec3(t->rt->upAt(ed.center));
        ed.author = e.id;
        t->rt->edit(ed);
      }
  bool wood = kind == "tree";
  std::string snd = a.value("sound", std::string(wood ? "synth:wood.dig" : "synth:stone.dig"));
  json m = fxMsg(wood ? "chips" : "sparks", at, n, snd, 0.9f);
  m["a"] = e.id, m["stop"] = 0.06f, m["kick"] = 0.12f;
  fxOut(sc, m);
  c.hitStop = std::max(c.hitStop, 0.06f);
  kit::send(sc, "toolHit", e.id, owner,
            json{{"action", c.toolKind}, {"target", kind}, {"point", vecJson(at)}, {"normal", vecJson(n)}, {"damage", dealt}, {"amount", dmg}, {"type", type}, {"dig", dig}});
}

void meleeFrame(Scene& sc, double dt) {
  float f = (float)dt;
  for (auto it = freezes().begin(); it != freezes().end();) {   // hit stop: animations held, then let go
    Entity* e = sc.get(it->first);
    Animator* an = e ? e->get<Animator>() : nullptr;
    it->second.left -= f;
    if (!an || it->second.left <= 0) {
      if (an) an->speed = it->second.speed;
      it = freezes().erase(it);
    } else ++it;
  }
  for (size_t i = 0; i < pending().size();) {   // a new limb's throw, once its body exists
    PendingPush& p = pending()[i];
    Entity* e = sc.get(p.entity);
    RigidBody* rb = e ? e->get<RigidBody>() : nullptr;
    if (rb && rb->body != NO_BODY) {
      // terrain colliders are built only near players and moving bodies: held where it was cut until the ground
      // under it is in (like a ragdoll waits), then thrown
      dvec3 pos;
      dquat rot;
      physics().transform(rb->body, pos, rot);
      WorldXf fx = frameXf(sc);
      vec3 up = vec3(glm::inverse(fx.rot) * upAt(sc, fx.toWorld(pos)));
      RayHit h;
      bool ground = physics().raycast(pos + dvec3(up) * 0.3, -up, 3.0, h, rb->body);
      if (!ground && p.waited < 2.0f && sc.playing) {
        sc.physicsViewers.push_back({sc.activeFrame, pos});
        physics().setVelocity(rb->body, vec3(0));
        physics().setAngularVelocity(rb->body, vec3(0));
        p.waited += std::max(f, 1e-3f);
        i++;
        continue;
      }
      physics().setVelocity(rb->body, p.v);
      physics().setAngularVelocity(rb->body, p.w);
    }
    if (!rb || rb->body != NO_BODY || ++p.tries > 30) pending().erase(pending().begin() + (long)i);
    else i++;
  }
  static bool wasPlaying = false;
  if (!sc.playing) {
    if (!swings().empty()) swings().clear();
    if (wasPlaying) animForgetHidden();   // (play stopped: the scene comes back as it was)
    wasPlaying = false;
    return;
  }
  wasPlaying = true;
  std::vector<u32> gone;
  for (auto& [id, ep] : sc.entities()) {
    if (Dismember* dm = ep->get<Dismember>()) applySevered(*ep, *dm);
    if (SeveredLimb* sl = ep->get<SeveredLimb>()) {
      if (!sl->hidden)
        if (int nd = animBoneNode(id, sl->bone); nd >= 0) animHideBones(id, {nd}, true), sl->hidden = true;
      sl->age += f;
      if (sl->life > 0 && sl->age > sl->life && authority(sc, id) && ep->parent) gone.push_back(ep->parent);
    }
  }
  for (u32 g : gone) sc.destroy(g);
  for (auto it = swings().begin(); it != swings().end();) {
    Entity* e = sc.get(it->first);
    Combatant* c = e ? e->get<Combatant>() : nullptr;
    if (!c || !c->move) it = swings().erase(it);
    else ++it;
  }
}

void registerMelee() {
  ComponentType t{"Dismember", "Gameplay",
                  "Limbs that can be cut off (per species): each severable bone has its own health; a heavy enough cutting blow there severs it (the body hides "
                  "it, the limb falls as its own physics piece). Gore can be off.",
                  {}, [] { return std::make_unique<Dismember>(); }};
  t.fields = {KFIELD(Dismember, bones, FieldType::String, 0, 0, "bone names (parts) that can be cut off"),
              KFIELD(Dismember, fatal, FieldType::String, 0, 0, "cutting these kills"),
              KFIELD(Dismember, limbHealth, FieldType::Float, 0, 2, "each limb's health, a share of Health.max"),
              KFIELD(Dismember, severShare, FieldType::Float, 0, 2, "the least single cut (share of Health.max) that severs"),
              KFIELD(Dismember, gore, FieldType::Bool, 0, 0, "blood and decals"), KFIELD(Dismember, blood, FieldType::Color),
              KFIELD(Dismember, limbLife, FieldType::Float, 0, 600, "seconds a cut-off limb stays (0 = for good)"),
              KFIELD(Dismember, severed, FieldType::String, 0, 0, "bones cut off (read-only; the server's)")};
  registerComponentType(t);
  ComponentType l{"SeveredLimb", "Gameplay", "A cut-off limb (made by Dismember): the model frozen in its pose showing only that bone's part.", {},
                  [] { return std::make_unique<SeveredLimb>(); }};
  l.fields = {KFIELD(SeveredLimb, bone, FieldType::String), KFIELD(SeveredLimb, life, FieldType::Float, 0, 600)};
  registerComponentType(l);
  animAddPoseLayer("SeveredLimb", [](Entity& e, const Model&, const AnimSkeleton&, Pose& pose, std::vector<mat4>&, double) {
    SeveredLimb* sl = e.get<SeveredLimb>();
    if (!sl || !sl->pose.is_array() || sl->pose.size() != pose.t.size()) return;
    for (size_t i = 0; i < pose.t.size(); i++) {
      const json& p = sl->pose[i];
      if (!p.is_array() || p.size() != 10) continue;
      pose.t[i] = vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
      pose.r[i] = quat(p[6].get<float>(), p[3].get<float>(), p[4].get<float>(), p[5].get<float>());
      pose.s[i] = vec3(p[7].get<float>(), p[8].get<float>(), p[9].get<float>());
    }
  });
  animAddPoseLayer("Dismember", [](Entity&, const Model&, const AnimSkeleton&, Pose&, std::vector<mat4>&, double) {});   // (so clip players run the late pass)
  net::serverOwned().push_back("Dismember");
  RpcOptions o;
  o.reliable = false;
  net::rpcRegister("melee.fx", [](const NetCall& c) {
    if (net::role() == NetRole::Client) fxHere(c.args);
  }, o);
  net::rpcRegister("melee.sever", [](const NetCall& c) {   // the server cut a limb off: hide it here
    if (net::role() != NetRole::Client) return;
    Scene& sc = engine().scene;
    Entity* e = sc.get(c.args.value("e", 0u));
    std::string bone = c.args.value("bone", std::string());
    if (!e || bone.empty()) return;
    Dismember* dm = e->get<Dismember>();
    if (!dm) dm = sc.add<Dismember>(e);
    if (!dm) return;
    std::vector<std::string> cut = words(dm->severed);
    bool had = std::find(cut.begin(), cut.end(), bone) != cut.end();
    if (!had) dm->severed += (dm->severed.empty() ? "" : " ") + bone;
    applySevered(*e, *dm);
    (void)had;   // (the falling piece is the server's: it replicates like anything spawned in a session)
  });
  registerCommand("melee.sweep",
                  "melee.sweep <attacker> <ax ay az> <bx by bz> [bx2 by2 bz2]: one blade step (world points: the edge's hilt and tip, then where the tip "
                  "ends) through the sweep as a move would; what it struck",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    if (a.size() < 8) return fail("melee.sweep <attacker> ax ay az bx by bz [tx ty tz]");
                    Entity* e = kit::entityArg(a[1]);
                    Combatant* c = e ? e->get<Combatant>() : nullptr;
                    if (!c) return fail("the attacker needs a Combatant");
                    dvec3 A(num(a[2]), num(a[3]), num(a[4])), B(num(a[5]), num(a[6]), num(a[7]));
                    dvec3 B2 = a.size() >= 11 ? dvec3(num(a[8]), num(a[9]), num(a[10])) : B;
                    // a test move: the edge from A to B, swept so its tip goes from B to B2 (turning about A)
                    MeleeSwing mv;
                    mv.name = "test";
                    mv.hitFrom = 0, mv.hitTo = 1, mv.strikes = 3, mv.damage = (float)num(a.size() > 11 ? a[11] : "20", 20), mv.impact = 1, mv.cut = 1;
                    mv.socket = "__none__";
                    mv.edgeA = vec3(0), mv.edgeB = vec3(0, (float)glm::distance(A, B), 0);
                    c->hitThisMove.clear();
                    swings().erase(e->id);
                    // drive it through a socket-less step: two poses about A
                    dquat r0 = basisY(B - A, dvec3(0, 1, 0)), r1 = basisY(B2 - A, dvec3(0, 1, 0));
                    Entity* tmp = sc.create("socket:__sweep", e->id);
                    WorldXf pw = sc.world(e);
                    tmp->pos = glm::inverse(pw.rot) * (A - pw.pos), tmp->rot = glm::inverse(pw.rot) * r0;
                    mv.socket = "__sweep";
                    int keep = c->swingPath;
                    c->swingPath = 1;
                    std::vector<json> hits;
                    g_record = &hits;
                    meleeSweep(sc, *e, *c, mv, 0, 0.5f);
                    tmp->rot = glm::inverse(pw.rot) * r1;
                    meleeSweep(sc, *e, *c, mv, 0.5f, 1);
                    g_record = nullptr;
                    c->swingPath = keep;
                    sc.destroy(tmp->id);
                    swings().erase(e->id);
                    return json{{"hits", hits}, {"stopped", c->staggerT > 0}};
                  });
  registerCommand("melee.bones", "melee.bones <entity>: its bones' hit capsules (world) and what is cut off", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!e) return fail("no such entity");
    std::vector<AnimBoneCapsule> caps;
    animBoneCapsules(e->id, caps);
    json r = json::array();
    for (auto& c : caps)
      r.push_back(json{{"node", c.node}, {"bone", animBoneName(e->id, c.node)}, {"a", vecJson(c.a)}, {"b", vecJson(c.b)}, {"radius", c.radius}, {"hidden", underHidden(e->id, c.node)}});
    Dismember* dm = e->get<Dismember>();
    Animator* an = e->get<Animator>();
    return json{{"bones", r}, {"severed", dm ? dm->severed : ""}, {"animated", an && an->valid}, {"nodes", an ? an->nodes.size() : 0},
                {"model", an && an->model ? an->model->nodes.size() : 0}, {"skins", an && an->model ? an->model->skins.size() : 0}};
  });
  static std::deque<json> log;   // melee.log: the last combat events
  kit::on("*", [](Scene&, const kit::Event& ev) {
    static const std::set<std::string> want = {"attackStart", "attackHit", "blocked", "parried", "deflected", "guardBroken", "staggered", "bladeHit",
                                               "bladeStopped", "shieldBroken", "severed", "toolHit", "toolMiss", "died"};
    if (!want.count(ev.name)) return;
    log.push_back(json{{"event", ev.name}, {"entity", ev.entity}, {"other", ev.other}, {"args", ev.args}});
    if (log.size() > 64) log.pop_front();
  });
  registerCommand("melee.log", "melee.log [clear]: the last combat events (attackHit, blocked, parried, deflected, severed, toolHit...)", [](auto& a) {
    json r = json::array();
    for (auto& x : log) r.push_back(x);
    if (a.size() > 1 && a[1] == "clear") log.clear();
    return r;
  });
  registerCommand("combat.face", "combat.face <entity> <target> [degrees]: turn an entity (an NPC) about its up to face another (or that far to its side)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    Entity* t = kit::entityArg(a.size() > 2 ? a[2] : "");
    if (!e || !t) return fail("combat.face <entity> <target>");
    WorldXf w = sc.world(e);
    dvec3 up = upAt(sc, w.pos), d = kit::actorCenter(sc, *t) - kit::actorCenter(sc, *e);
    d -= up * glm::dot(d, up);
    if (glm::length(d) < 1e-6) return fail("same place");
    d = glm::normalize(d);
    if (a.size() > 3) {   // turned away by this many degrees (about up)
      double r = glm::radians(num(a[3]));
      dvec3 side = glm::normalize(glm::cross(up, d));
      d = glm::normalize(d * std::cos(r) + side * std::sin(r));
    }
    dvec3 x = glm::normalize(glm::cross(up, -d));
    dquat want = glm::quat_cast(dmat3(x, up, -d));   // -Z toward the target
    WorldXf pw = e->parent ? sc.world(sc.get(e->parent)) : WorldXf{};
    e->rot = glm::inverse(pw.rot) * want;
    return json{{"ok", true}};
  });
  registerCommand("melee.shield", "melee.shield <entity> [x y z]: its raised shield's box (turned to meet a blade at that world point)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!e) return fail("no such entity");
    ShieldBox b;
    dvec3 t = a.size() >= 5 ? dvec3(num(a[2]), num(a[3]), num(a[4])) : dvec3(0);
    if (!shieldOf(sc, *e, b, a.size() >= 5 ? &t : nullptr)) return json{{"raised", false}};
    return json{{"raised", true}, {"center", vecJson(b.c)}, {"normal", vecJson(b.normal)}, {"right", vecJson(b.rot * dvec3(1, 0, 0))}, {"up", vecJson(b.rot * dvec3(0, 1, 0))},
                {"half", vecJson(b.half)}};
  });
  registerCommand("melee.debug", "melee.debug on|off: each blade contact in the log", [](auto& a) {
    g_debug = a.size() < 2 || a[1] != "off";
    return json{{"debug", g_debug}};
  });
}
}  // namespace kiti

}  // namespace kosmos
