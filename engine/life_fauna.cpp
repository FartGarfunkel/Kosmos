// life_fauna.cpp: creatures alive (life.h): the Creature component, its behaviour nodes, flyer and swimmer steering,
// and the Fauna spawner.
//  - Behaviour is a BehaviorTree.CPP tree per temperament (data/ai/life_*.xml) on the kits' Brain, with the kits'
//    Perception (sight, hearing, factions "fauna_prey" / "fauna_predator", hostileTo by temperament), Health and,
//    for walkers, NavAgent. The Life* nodes below hide the medium: LifeRoam walks to a point near home, circles in the
//    air and lands, or swims to a point in the water; LifeFlee runs, climbs away or dives away.
//  - Herds: members share a herd id; one leads (LifeRoam, LifeGraze) and the others keep a formation slot behind it
//    (LifeFollowHerd), graze when it grazes and flee together when any of them is hurt or sees a threat (LifeHerdAlarm).
//  - Weather and time: day creatures rest at night (and nocturnal ones by day), everyone shelters in storms and heavy
//    snow, and it is slower when the temperature is far from what its species likes (env::temperatureAt).
//  - Fauna: a terrain's grid of spawn cells (flat: squares; planets: cube-sphere cells). A cell's content is a pure
//    function of (world seed, cell): empty or a group of one species from the world's roster (lifeFaunaRoster),
//    picked by the biome at the cell and the medium (water cells get swimmers). Cells near players are filled,
//    far ones emptied; killed cells are remembered (saved) and stay empty; tamed creatures are never removed.
//    Only the server (or a single player) spawns; spawned entities replicate to clients like any other.
#include <algorithm>
#include <unordered_set>

#include "anim_internal.h"
#include "environment.h"
#include "kits.h"
#include "life_internal.h"
#include "nav.h"
#include "net.h"
#include "vfx.h"

namespace kosmos {

using namespace lifeimpl;

CreatureRt& lifeCreatureRt(Creature& c) {
  if (!c.rt) c.rt = std::make_shared<CreatureRt>();
  return *c.rt;
}

static std::unordered_set<Creature*>& creatures() {
  static std::unordered_set<Creature*> s;
  return s;
}
static std::unordered_set<Fauna*>& faunas() {
  static std::unordered_set<Fauna*> s;
  return s;
}

static u32 terrainAbove(const Scene& sc, const Entity* e) {
  for (const Entity* p = e ? sc.get(e->parent) : nullptr; p; p = sc.get(p->parent))
    if (p->get<Terrain>()) return p->id;
  return 0;
}
static bool walker(BodyPlan p) { return p != BodyPlan::Flyer && p != BodyPlan::Swimmer; }
static float scaleOf(const Entity& e) { return std::max(1e-3f, (std::abs(e.scale.x) + std::abs(e.scale.y) + std::abs(e.scale.z)) / 3); }
static double gameClock() { return engine().scene.time; }

bool lifeIsNight(const Scene& sc, dvec3 p) {
  u32 planet = sc.planetAt(p);
  dvec3 up(0, 1, 0);
  if (Entity* pe = sc.get(planet); pe && pe->get<Terrain>() && pe->get<Terrain>()->p.shape == TerrainShape::Sphere) up = glm::normalize(p - sc.world(pe).pos);
  for (auto& [id, e] : sc.entities())
    if (e->get<Star>() || e->get<DayCycle>()) {
      dvec3 s = sc.world(e.get()).pos - p;
      if (glm::length2(s) < 1) continue;
      return glm::dot(glm::normalize(s), up) < -0.04;
    }
  return false;
}

// terrain-local helpers
struct Frame {
  Entity* te = nullptr;
  Terrain* ter = nullptr;
  WorldXf xf;
  bool ok() const { return ter && ter->rt; }
  dvec3 up(dvec3 local) const { return ter->rt->upAt(local); }
  double groundHeight(dvec3 local) const {   // the generator's height under a point (fast; no caves or edits)
    const PlanetGen& g = ter->rt->gen();
    return g.flat() ? g.heightAt(dvec3(local.x, 0, local.z)) : g.height(glm::normalize(local));
  }
  dvec3 groundPoint(dvec3 local) const {     // on the base surface + height
    const PlanetGen& g = ter->rt->gen();
    if (g.flat()) return dvec3(local.x, groundHeight(local), local.z);
    dvec3 d = glm::normalize(local);
    return d * (ter->p.radius + groundHeight(local));
  }
  double altitude(dvec3 local) const { return ter->rt->gen().altitude(local); }
};
static Frame frameOf(Scene& sc, u32 te) {
  Frame f;
  f.te = sc.get(te);
  f.ter = f.te ? f.te->get<Terrain>() : nullptr;
  if (f.te) f.xf = sc.world(f.te);
  return f;
}
static dvec3 tangentDir(dvec3 up, double ang) {
  dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
  return e1 * std::cos(ang) + e2 * std::sin(ang);
}
static vec3 horizontal(vec3 v, vec3 up) { return v - up * glm::dot(v, up); }
static bool moves3d(BodyPlan p) { return p == BodyPlan::Flyer || p == BodyPlan::Swimmer; }
static dquat facing(dvec3 fwd, dvec3 up) {   // entity rotation: -Z along fwd, +Y along up (as NavAgent turns agents)
  fwd = glm::normalize(fwd);
  dvec3 u = up - fwd * glm::dot(up, fwd);
  if (glm::length2(u) < 1e-10) u = glm::cross(fwd, dvec3(1, 0, 0));
  u = glm::normalize(u);
  return glm::normalize(glm::quat_cast(dmat3(glm::normalize(glm::cross(fwd, u)), u, -fwd)));
}
static bool inWater(Scene& sc, const Frame& f, dvec3 local, double minDepth, WaterQuery* out = nullptr) {
  WaterQuery q = kit::waterAt(sc, f.xf.toWorld(local));
  if (out) *out = q;
  return q.inWater && q.depth >= minDepth;
}

// ---- the creature -------------------------------------------------------------------------------------------------------
static void forgetCreature(Creature* c);   // (below: also out of its herd)
Creature::~Creature() { forgetCreature(this); }
void Creature::onRemove(Scene&) {
  forgetCreature(this);
  rt.reset();
}

static void noteKilled(Scene& sc, u32 terrain, u64 key) {
  if (!key) return;
  Entity* te = sc.get(terrain);
  Fauna* f = te ? te->get<Fauna>() : nullptr;
  if (!f) return;
  f->killedAt.resize(f->killed.size(), sc.time);
  auto it = std::find(f->killed.begin(), f->killed.end(), key);
  if (it == f->killed.end()) f->killed.push_back(key), f->killedAt.push_back(sc.time);
  else f->killedAt[it - f->killed.begin()] = sc.time;
}
// the killed list: slots whose time has come fill again (regrowMinutes), and only the newest maxKilled are kept
static void pruneKilled(Fauna& f, double now) {
  f.killedAt.resize(f.killed.size(), now);
  size_t keep = 0;
  for (size_t i = 0; i < f.killed.size(); i++) {
    bool regrown = f.regrowMinutes > 0 && now - f.killedAt[i] > f.regrowMinutes * 60.0;
    if (regrown) continue;
    f.killed[keep] = f.killed[i], f.killedAt[keep] = f.killedAt[i], keep++;
  }
  f.killed.resize(keep), f.killedAt.resize(keep);
  size_t cap = (size_t)std::max(0, f.maxKilled);
  if (f.killed.size() > cap) {   // (in the order they died: the oldest go)
    size_t drop = f.killed.size() - cap;
    f.killed.erase(f.killed.begin(), f.killed.begin() + drop), f.killedAt.erase(f.killedAt.begin(), f.killedAt.begin() + drop);
  }
}

// obstacle feelers for flyers and swimmers: a ray along the way they want to go (trees, rocks, buildings, cliffs and
// overhangs: physics colliders, else the terrain's own field) a few times a second. A blocked way turns toward the
// first clear one of a fan of turns (and climbs for flyers, rises or dives for swimmers), held for a moment.
static bool feelRay(Scene& sc, const Frame& f, dvec3 from, vec3 dir, double len, double& dist) {
  dvec3 ow = f.xf.toWorld(from), dw = f.xf.rot * dvec3(dir), hit, n;
  if (animGroundRay(sc, f.te->id, ow, dw, len, hit, n, true)) {
    dist = glm::distance(hit, ow);
    return true;
  }
  dist = len;
  return false;
}
static vec3 avoidObstacles(Scene& sc, CreatureRt& rt, const Frame& f, dvec3 centre, dvec3 up, vec3 dirWant, float speed, float body, double goalDist,
                           bool flyer, float& slow) {
  double now = gameClock();
  slow = 1;
  if (now >= rt.nextFeel) {
    rt.nextFeel = now + 0.1 + 0.05 * ((u64)(uintptr_t)&rt % 7) / 7.0;
    double look = std::max(2.5, speed * 1.8 + body * 2.0);
    double reach = std::min(look, std::max(0.5, goalDist - body));   // (the goal itself may sit on the ground)
    double d = 0;
    bool blocked = feelRay(sc, f, centre, dirWant, reach, d);
    rt.feelClear = (float)d;
    if (blocked) {
      vec3 u = vec3(up), best(0);
      double bestD = -1;
      static const float yaws[] = {0.45f, -0.45f, 0.9f, -0.9f, 1.4f, -1.4f, 2.1f, -2.1f};
      const float pitches[] = {flyer ? 0.55f : 0.5f, 0.0f, flyer ? 1.0f : -0.5f};
      bool clear = false;
      for (float pi : pitches)
        for (int yi = -1; yi < 8 && !clear; yi++) {
          float yaw = yi < 0 ? 0.0f : yaws[yi];
          if (yi < 0 && pi == 0) continue;   // (straight ahead was the blocked one)
          vec3 dir = glm::angleAxis(yaw, u) * dirWant;
          vec3 side = glm::cross(dir, u);
          if (glm::length2(side) > 1e-8f) dir = glm::angleAxis(pi, glm::normalize(side)) * dir;
          double dd = 0;
          clear = !feelRay(sc, f, centre, glm::normalize(dir), look, dd);   // the first clear way (small turns first)
          if (clear || dd > bestD) bestD = clear ? look : dd, best = glm::normalize(dir);
        }
      if (bestD > 0) {
        rt.avoidDir = best;
        rt.avoidUntil = now + 0.7;
        rt.avoids++;
      }
    } else if (now > rt.avoidUntil)
      rt.avoidDir = vec3(0);
  }
  if (glm::length2(rt.avoidDir) < 0.5f) return dirWant;
  if (rt.feelClear < std::max(1.0f, speed * 0.6f)) slow = 0.4f;   // close: brake while turning
  return rt.avoidDir;
}

// flyers and swimmers move themselves toward rt.goal
static void steer(Scene& sc, Creature& c, CreatureRt& rt, const Frame& f, double dt) {
  Entity& e = *c.entity;
  if (e.parent != f.te->id) return;   // (only direct children of the terrain: positions are terrain-local)
  float s = scaleOf(e);
  const CreatureSpecies& sp = rt.sp;
  dvec3 pos = e.pos, up = f.up(pos);
  bool flyer = sp.plan == BodyPlan::Flyer;
  double ground = f.altitude(f.groundPoint(pos));
  double alt = f.altitude(pos) - ground;
  if (flyer && rt.steer == CreatureRt::Steer::Circle) {   // keep circling home at cruise height
    rt.circleAngle += (float)(dt * std::max(1.0f, rt.goalSpeed) / std::max(6.0f, c.homeRadius * 0.6f));
    dvec3 hu = f.up(c.home);
    dvec3 g = c.home + tangentDir(hu, rt.circleAngle) * (double)std::max(6.0f, c.homeRadius * 0.6f);
    g = f.groundPoint(g);
    rt.goal = g + hu * (double)(sp.cruiseHeight * std::sqrt(s));
  }
  if (rt.steer == CreatureRt::Steer::None) {   // resting: flyers sit on the ground, swimmers drift
    rt.airVel *= (float)std::exp(-3 * dt);
    if (flyer) {
      dvec3 gp = f.groundPoint(pos);
      if (alt > 0.05) e.pos = glm::mix(pos, gp, std::min(1.0, dt * 3));
      c.medium = alt > 0.4 ? CreatureMedium::Air : CreatureMedium::Ground;
    }
    rt.bank = 0;
    return;
  }
  dvec3 to = rt.goal - pos;
  double dist = glm::length(to);
  bool landing = rt.steer == CreatureRt::Steer::Land;
  float want = rt.goalSpeed * std::sqrt(s);
  if (landing) want = (float)std::clamp(dist * 0.8, 0.6, (double)want);
  vec3 v = rt.airVel;
  vec3 desired = dist > 1e-3 ? vec3(to / dist) * want : vec3(0);
  // turn at a limited rate, accelerate gently
  float maxTurn = flyer ? 1.6f : 1.2f;
  float sp0 = glm::length(v);
  vec3 dirNow = sp0 > 0.05f ? v / sp0 : (glm::length(desired) > 0 ? glm::normalize(desired) : vec3(-e.rot * dvec3(0, 0, 1)));
  vec3 dirWant = glm::length(desired) > 1e-4f ? glm::normalize(desired) : dirNow;
  if (want > 0.05f) {   // obstacles on the way
    float slow = 1;
    double body = std::max(0.3, (double)sp.height * s);
    dvec3 centre = flyer ? pos + up * (body * 0.5) : pos;
    dirWant = avoidObstacles(sc, rt, f, centre, up, dirWant, std::max(sp0, want), std::max(sp.length * s, 0.3f), dist, flyer, slow);
    want *= slow;
  }
  float ang = std::acos(std::clamp(glm::dot(dirNow, dirWant), -1.0f, 1.0f));
  vec3 dirNew = dirWant;
  if (ang > maxTurn * dt && ang > 1e-4f) {
    vec3 ax = glm::cross(dirNow, dirWant);
    ax = glm::length2(ax) > 1e-10f ? glm::normalize(ax) : vec3(up);
    dirNew = glm::angleAxis(maxTurn * (float)dt, ax) * dirNow;
  }
  float spNew = sp0 + std::clamp(want - sp0, -4.0f * (float)dt, 2.5f * (float)dt);
  v = dirNew * spNew;
  dvec3 np = pos + dvec3(v) * dt;
  if (flyer) {
    double g2 = f.altitude(f.groundPoint(np));
    double a2 = f.altitude(np) - g2;
    double minAlt = landing ? 0.0 : 1.5 * s;
    if (a2 < minAlt) {   // over a rise: lifted onto the clearance, never flung (no velocity from the push)
      vec3 u = vec3(f.up(np));
      np += f.up(np) * (minAlt - a2);
      float down = glm::dot(v, u);
      if (down < 0) v -= u * down;
    }
    if (landing && (dist < 0.4 || a2 < 0.08)) {   // touched down
      np = f.groundPoint(np);
      v = vec3(0);
      rt.steer = CreatureRt::Steer::None;
    }
    c.medium = (rt.steer == CreatureRt::Steer::None && a2 < 0.3) ? CreatureMedium::Ground : CreatureMedium::Air;
  } else {   // a swimmer stays under the surface and over the floor
    WaterQuery q;
    double body = std::max(0.3, (double)sp.height * s);
    bool wet = inWater(sc, f, np, body * 0.6, &q);
    double floorAlt = f.altitude(f.groundPoint(np));
    if (!wet || f.altitude(np) - floorAlt < body * 0.7) {   // turn back toward deeper water
      np = pos;
      v = -v * 0.3f;
      rt.goal = c.home;
    }
    c.medium = CreatureMedium::Water;
  }
  rt.airVel = v;
  e.pos = np;
  vec3 hv = v;
  if (glm::length(hv) > 0.15f) {
    dvec3 fwd = glm::normalize(dvec3(hv));
    dvec3 upn = f.up(np);
    // flyers pitch with their climb (a little), swimmers follow their path
    dvec3 fl = flyer ? glm::normalize(fwd - upn * glm::dot(fwd, upn) * 0.6) : fwd;
    dquat want = facing(fl, upn);
    e.rot = glm::normalize(glm::slerp(e.rot, want, std::min(1.0, dt * 6.0)));
  }
  rt.bank = flyer && c.medium == CreatureMedium::Air ? std::clamp(rt.turnRate * 0.35f, -0.7f, 0.7f) : 0.0f;
  if (!flyer) rt.bank = 0;
}

static double g_creatureUpdateMs = 0;   // this frame's Creature updates (life.stats)
struct UpdateTimer {
  double t0 = nowSeconds();
  ~UpdateTimer() { g_creatureUpdateMs += (nowSeconds() - t0) * 1000; }
};

void Creature::update(Scene& sc, double dt) {
  UpdateTimer timer;
  creatures().insert(this);
  if (!entity) return;
  CreatureRt& rt = lifeCreatureRt(*this);
  u64 key = hashCombine(species, (u64)plan);
  if (rt.key != key) rt.sp = lifeCreatureSpecies(species, plan), rt.key = key, rt.pose = PoseState{};
  Entity& e = *entity;
  rt.terrain = terrainAbove(sc, &e);
  Frame f = frameOf(sc, rt.terrain);
  float s = scaleOf(e);
  // motion, measured
  WorldXf xf = sc.world(&e);
  dvec3 pos = f.te ? f.xf.toLocal(xf.pos) : xf.pos;
  dquat rot = f.te ? glm::inverse(f.xf.rot) * xf.rot : xf.rot;
  if (dt > 0) {
    if (!rt.havePos || glm::distance(pos, rt.lastPos) > 30) rt.lastPos = pos, rt.lastRot = rot, rt.havePos = true;
    dvec3 up = f.ok() ? f.up(pos) : dvec3(0, 1, 0);
    vec3 v = vec3((pos - rt.lastPos) / dt);
    rt.vel += (v - rt.vel) * (float)(1 - std::exp(-dt * 10));
    vec3 vh = horizontal(rt.vel, vec3(up));
    rt.speed = moves3d(plan) ? glm::length(rt.vel) : glm::length(vh);
    vec3 f0 = vec3(rt.lastRot * dvec3(0, 0, -1)), f1 = vec3(rot * dvec3(0, 0, -1));
    f0 = horizontal(f0, vec3(up)), f1 = horizontal(f1, vec3(up));
    float turn = 0;
    if (glm::length2(f0) > 1e-8f && glm::length2(f1) > 1e-8f) {
      f0 = glm::normalize(f0), f1 = glm::normalize(f1);
      turn = std::atan2(glm::dot(glm::cross(f0, f1), vec3(up)), glm::dot(f0, f1)) / (float)dt;
    }
    rt.turnRate += (turn - rt.turnRate) * (float)(1 - std::exp(-dt * 8));
    rt.lastPos = pos, rt.lastRot = rot;
  }
  bool sim = !engine().simulates || engine().simulates(e);
  Health* h = e.get<Health>();
  bool dead = h && h->dead;
  // death and revival
  if (dead && !rt.deadSeen) {
    rt.deadSeen = true;
    if (Brain* b = e.get<Brain>()) b->enabled = false;
    if (e.get<NavAgent>()) navStop(e.id);
    rt.steer = CreatureRt::Steer::None;
    rt.eating = rt.resting = false;
    if (sim && spawnKey) noteKilled(sc, rt.terrain, spawnKey);
  } else if (!dead && rt.deadSeen) {
    rt.deadSeen = false;
    if (Brain* b = e.get<Brain>()) b->enabled = true;
  }
  if (h) {
    if (rt.lastHealth >= 0 && h->current < rt.lastHealth - 0.01f && !dead) {
      rt.hurtAt = gameClock();
      rt.attacker = h->lastAttacker;
      if (sim) animTrigger(e.id, "hurt");   // (copies on other machines get it through the Animator's trigger counters)
    }
    rt.lastHealth = h->current;
  }
  if (FootIK* fk = e.get<FootIK>()) {
    float w = (dead || medium != CreatureMedium::Ground) ? 0.0f : 1.0f;
    if (fk->weight != w) fk->weight = w;
  }
  // flyers and swimmers steer themselves; walkers in deep water swim
  if (sc.playing && sim && !dead && f.ok() && !walker(plan) && dt > 0) steer(sc, *this, rt, f, dt);
  if (walker(plan) && f.ok() && sim && nowSeconds() > rt.nextWater) {
    rt.nextWater = nowSeconds() + 0.25 + (e.id % 7) * 0.01;
    double hip = std::max(0.2, (double)rt.sp.hipHeight * s);
    medium = inWater(sc, f, pos + f.up(pos) * hip, hip * 0.2) ? CreatureMedium::Water : CreatureMedium::Ground;
  }
  if (plan == BodyPlan::Swimmer) medium = CreatureMedium::Water;
  // look at the one it watches: a threat or prey, else a player close by
  rt.lookWeight = 0;
  if (Perception* p = e.get<Perception>(); p && p->target && !dead)
    if (Entity* te = sc.get(p->target)) rt.lookAt = kit::actorCenter(sc, *te), rt.lookWeight = 1;
  if (rt.lookWeight == 0 && !dead && glm::distance(engine().editorCam.pos, xf.pos) < 60)
    if (u32 pl = kit::playerEntity(0))
      if (Entity* pe = sc.get(pl); pe && glm::distance(sc.world(pe).pos, xf.pos) < 8 + rt.sp.height * 3) rt.lookAt = kit::actorCenter(sc, *pe), rt.lookWeight = 0.8f;
  // anim graph parameters (speed and turn fill themselves)
  if (rt.eating && gameClock() > rt.eatUntil && rt.eatUntil > 0) rt.eating = false, rt.eatUntil = 0;
  float ws = rt.sp.walkSpeed * s, rs = rt.sp.runSpeed * s;
  float pace = std::max(rt.speed, medium == CreatureMedium::Water ? 0.3f * s : 0.0f) / s;
  float gait = std::clamp((rt.speed - ws) / std::max(0.1f, rs - ws), 0.0f, 1.0f);
  bool flying = medium == CreatureMedium::Air;
  if (flying) gait = std::clamp((rt.speed - rt.sp.walkSpeed * 4 * s) / std::max(1.0f, rs), 0.0f, 0.8f) * (glm::dot(rt.vel, vec3(f.ok() ? f.up(pos) : dvec3(0, 1, 0))) < -0.5f ? 1.0f : 0.6f);
  pace = std::max(0.05f, pace);
  if (std::abs(pace - rt.sentPace) > 0.02f && animSetFloat(e.id, "pace", pace)) rt.sentPace = pace;   // (false until the graph is bound)
  if (std::abs(gait - rt.sentGait) > 0.02f && animSetFloat(e.id, "gait", gait)) rt.sentGait = gait;
  int flags = (flying ? 1 : 0) | (medium == CreatureMedium::Water ? 2 : 0) | (rt.eating && !dead ? 4 : 0) | (dead ? 8 : 0);
  if (flags != rt.sentFlags) {
    bool ok = animSetBool(e.id, "flying", flags & 1);
    ok &= animSetBool(e.id, "swimming", flags & 2);
    ok &= animSetBool(e.id, "eating", flags & 4);
    ok &= animSetBool(e.id, "dead", flags & 8);
    if (ok) rt.sentFlags = flags;
  }
  if (dead) state = "dead";
  else if (tamed) state = "tamed";
  else if (Brain* b = e.get<Brain>()) state = b->node.empty() ? b->status : b->node;
}

// ---- behaviour nodes ------------------------------------------------------------------------------------------------------
namespace {

struct Me {
  Entity* e = nullptr;
  Creature* c = nullptr;
  CreatureRt* rt = nullptr;
  Frame f;
  float s = 1;
  bool ok() const { return c && rt && f.ok() && e->parent == f.te->id; }
};
Me me(ai::NodeCtx& n) {
  Me m;
  m.e = &n.self;
  m.c = n.self.get<Creature>();
  if (!m.c) return m;
  m.rt = &lifeCreatureRt(*m.c);
  m.f = frameOf(n.sc, m.rt->terrain ? m.rt->terrain : terrainAbove(n.sc, m.e));
  m.s = scaleOf(n.self);
  return m;
}
u32 entityPort(ai::NodeCtx& n, const char* port, const char* def) {
  std::string v = n.port(port, def);
  if (v.empty()) return 0;
  char* end = nullptr;
  double id = std::strtod(v.c_str(), &end);
  if (end && *end == 0 && id > 0 && n.sc.get((u32)id)) return (u32)id;
  Entity* e = kit::entityArg(v);
  return e && e->id != n.self.id ? e->id : 0;
}
dvec3 localOf(ai::NodeCtx& n, const Frame& f, u32 ent) {
  Entity* e = n.sc.get(ent);
  return e ? f.xf.toLocal(kit::actorCenter(n.sc, *e)) : dvec3(0);
}
void setSpeed(Me& m, bool run) {
  if (NavAgent* na = m.e->get<NavAgent>()) {
    float k = 1;
    if (m.f.ok()) {   // far from its comfortable temperature: sluggish
      float comfort = -20 + 60 * m.rt->sp.temp.x, t = env::temperatureAt(m.f.xf.toWorld(m.e->pos));
      k = std::clamp(1.0f - std::max(0.0f, std::abs(t - comfort) - 15) * 0.02f, 0.6f, 1.0f);
    }
    na->speed = (run ? m.rt->sp.runSpeed : m.rt->sp.walkSpeed) * m.s * k;
  }
}
dvec3 navPoint(ai::NodeCtx& n, const Me& m, dvec3 local) {   // terrain-local -> the agent's nav frame
  u32 fr = navFrameOf(n.self.id);
  return fr ? n.sc.world(fr).toLocal(m.f.xf.toWorld(local)) : local;
}
bool flyer(const Me& m) { return m.c->plan == BodyPlan::Flyer; }
bool swimmer(const Me& m) { return m.c->plan == BodyPlan::Swimmer; }
double clockNow() { return gameClock(); }
Rng& nodeRng(ai::NodeCtx& n) {
  static std::unordered_map<u32, Rng> rngs;
  auto it = rngs.find(n.self.id);
  if (it == rngs.end()) it = rngs.emplace(n.self.id, Rng(hashCombine(n.self.id, 0x5EED))).first;
  return it->second;
}
// a point in the water near p (terrain-local), or p itself
dvec3 waterPointNear(ai::NodeCtx& n, const Me& m, dvec3 p, double radius) {
  Rng& r = nodeRng(n);
  double body = std::max(0.3, (double)m.rt->sp.height * m.s);
  for (int k = 0; k < 10; k++) {
    dvec3 up = m.f.up(p);
    dvec3 q = m.f.groundPoint(p + tangentDir(up, r.range(0, TAU)) * r.range(radius * 0.3, radius));
    WaterQuery w;
    dvec3 probe = q + m.f.up(q) * body;
    if (!inWater(n.sc, m.f, probe, body * 0.5, &w)) continue;
    double depth = w.depth + body;   // from the floor to the surface
    return q + m.f.up(q) * std::clamp(r.range(body, depth - body * 0.5), body, std::max(body, depth - body * 0.5));
  }
  return m.c->home;
}
void stopAll(ai::NodeCtx& n) {
  if (n.self.get<NavAgent>()) navStop(n.self.id);
  if (Creature* c = n.self.get<Creature>(); c && c->rt && c->plan == BodyPlan::Swimmer) c->rt->goal = n.self.pos, c->rt->goalSpeed = 0.2f;
}

}  // namespace
// herds: members by herd id (rebuilt each frame by the fauna hook; a creature that goes leaves at once, so brains that
// tick before the hook never see a dangling member)
static std::unordered_map<u64, std::vector<Creature*>>& herds() {
  static std::unordered_map<u64, std::vector<Creature*>> h;
  return h;
}
static void forgetCreature(Creature* c) {
  creatures().erase(c);
  for (auto& [k, v] : herds()) std::erase(v, c);
}
namespace {
Creature* herdLeader(Scene& sc, Creature& self) {
  auto it = herds().find(self.herd);
  if (it == herds().end()) return nullptr;
  Creature* lead = nullptr;
  for (Creature* c : it->second)
    if (c->leader && c->entity && !(c->entity->get<Health>() && c->entity->get<Health>()->dead)) lead = c;
  if (!lead) {   // the lowest id alive takes over
    for (Creature* c : it->second)
      if (c->entity && !(c->entity->get<Health>() && c->entity->get<Health>()->dead) && (!lead || c->entity->id < lead->entity->id)) lead = c;
    if (lead) lead->leader = true;
  }
  (void)sc;
  return lead;
}

void registerNodes() {
  using ai::Status;
  // --- conditions ---
  ai::registerCondition("LifeTamed", [](ai::NodeCtx& n) {
    Creature* c = n.self.get<Creature>();
    return c && c->tamed && c->owner && n.sc.get(c->owner);
  });
  ai::registerCondition("LifeHurt", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.rt) return false;
    double within = n.portNum("seconds", 4);
    if (clockNow() - m.rt->hurtAt > within) return false;
    n.set("attacker", (double)m.rt->attacker);
    n.set("threat", (double)m.rt->attacker);
    return m.rt->attacker != 0 && n.sc.get(m.rt->attacker) != nullptr;
  }, {"seconds"});
  ai::registerCondition("LifeThreat", [](ai::NodeCtx& n) {
    Me m = me(n);
    Perception* p = n.self.get<Perception>();
    if (!m.rt || !p || !p->target || m.c->tamed) return false;
    Entity* t = n.sc.get(p->target);
    if (!t) return false;
    double r = n.portNum("radius", p->sight);
    if (glm::distance(kit::actorCenter(n.sc, *t), kit::actorCenter(n.sc, n.self)) > r) return false;
    n.set("threat", (double)p->target);
    return true;
  }, {"radius"});
  ai::registerCondition("LifeHerdAlarm", [](ai::NodeCtx& n) {
    Creature* c = n.self.get<Creature>();
    if (!c || !c->herd || c->tamed) return false;
    auto it = herds().find(c->herd);
    if (it == herds().end()) return false;
    for (Creature* o : it->second) {
      if (o == c || !o->rt || !o->entity) continue;
      if (clockNow() - o->rt->hurtAt < 5 && o->rt->attacker && n.sc.get(o->rt->attacker)) {
        n.set("threat", (double)o->rt->attacker);
        return true;
      }
      if (Perception* p = o->entity->get<Perception>(); p && p->target && n.sc.get(p->target))
        if (const Perception::Known* k = p->find(p->target); k && k->visible) {
          n.set("threat", (double)p->target);
          return true;
        }
    }
    return false;
  });
  ai::registerCondition("LifeShouldRest", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return false;
    dvec3 w = m.f.xf.toWorld(n.self.pos);
    json& st = n.state();
    if (clockNow() < st.value("next", 0.0)) return st.value("rest", false);
    bool night = lifeIsNight(n.sc, w);
    float wi = 0;
    WeatherType wt = env::weatherAt(w, &wi);
    bool storm = (wt == WeatherType::Storm && wi > 0.3f) || (wt == WeatherType::Snow && wi > 0.7f);
    bool rest = storm || (m.rt->sp.nocturnal ? !night : night);
    st["next"] = clockNow() + 2.0;
    st["rest"] = rest;
    return rest;
  });
  // --- actions ---
  ai::registerAction("LifeRoam", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    Rng& r = nodeRng(n);
    json& st = n.state();
    double radius = n.portNum("radius", m.c->homeRadius);
    if (flyer(m)) {   // circle home for a while, then land near it
      if (n.first) {
        m.rt->steer = CreatureRt::Steer::Circle;
        m.rt->goalSpeed = m.rt->sp.walkSpeed * 4;
        st["until"] = clockNow() + r.range(15, 35);
        st["phase"] = 0;
      }
      if (st.value("phase", 0) == 0 && clockNow() > st.value("until", 0.0)) {
        dvec3 hu = m.f.up(m.c->home);
        m.rt->goal = m.f.groundPoint(m.c->home + tangentDir(hu, r.range(0, TAU)) * r.range(2, radius * 0.5));
        m.rt->steer = CreatureRt::Steer::Land;
        m.rt->goalSpeed = m.rt->sp.walkSpeed * 3;
        st["phase"] = 1;
      }
      if (st.value("phase", 0) == 1 && m.rt->steer == CreatureRt::Steer::None) return Status::Success;
      return Status::Running;
    }
    if (swimmer(m)) {
      if (n.first || clockNow() > st.value("until", 0.0)) {
        m.rt->goal = waterPointNear(n, m, m.c->home, radius);
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = m.rt->sp.walkSpeed;
        st["until"] = clockNow() + 20;
      }
      return glm::distance(n.self.pos, m.rt->goal) < std::max(0.6, (double)m.rt->sp.length * m.s) ? Status::Success : Status::Running;
    }
    // walkers: a reachable point near home
    if (n.first || !st.contains("goal")) {
      setSpeed(m, false);
      u32 fr = navFrameOf(n.self.id);
      dvec3 home = navPoint(n, m, m.c->home), out;
      if (!fr || !navRandomPoint(fr, home, (float)radius, out)) {
        if (fr) navRequestArea(fr, home, (float)radius + 10, 30);
        st["wait"] = clockNow() + 1.0;
        if (clockNow() < st.value("wait", 0.0)) return Status::Running;
        return Status::Failure;
      }
      navSetTarget(n.self.id, out);
      st["goal"] = {out.x, out.y, out.z};
      st["until"] = clockNow() + 25;
    }
    NavAgent* na = n.self.get<NavAgent>();
    if (na && na->arrived) return Status::Success;
    return clockNow() > st.value("until", 0.0) ? Status::Success : Status::Running;
  }, {"radius"}, [](ai::NodeCtx& n) { stopAll(n); });
  ai::registerAction("LifeGraze", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    if (flyer(m) && m.c->medium == CreatureMedium::Air) return Status::Success;
    json& st = n.state();
    if (n.first) {
      stopAll(n);
      st["until"] = clockNow() + n.portNum("seconds", 5) * nodeRng(n).range(0.6, 1.4);
      m.rt->eating = true;
      m.rt->eatUntil = 0;
    }
    if (clockNow() > st.value("until", 0.0)) {
      m.rt->eating = false;
      return Status::Success;
    }
    return Status::Running;
  }, {"seconds"}, [](ai::NodeCtx& n) {
    if (Creature* c = n.self.get<Creature>(); c && c->rt) c->rt->eating = false;
  });
  ai::registerAction("LifeRest", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    if (n.first) {
      stopAll(n);
      if (flyer(m) && m.c->medium == CreatureMedium::Air) {
        m.rt->goal = m.f.groundPoint(n.self.pos);
        m.rt->steer = CreatureRt::Steer::Land;
        m.rt->goalSpeed = m.rt->sp.walkSpeed * 3;
      }
      m.rt->resting = true;
    }
    return Status::Running;
  }, {}, [](ai::NodeCtx& n) {
    if (Creature* c = n.self.get<Creature>(); c && c->rt) c->rt->resting = false;
  });
  ai::registerAction("LifeFlee", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    u32 from = entityPort(n, "from", "{threat}");
    if (!from) return Status::Failure;
    double want = n.portNum("distance", 22);
    dvec3 mine = n.self.pos, them = localOf(n, m.f, from);
    double d = glm::distance(mine, them);
    if (d >= want) return Status::Success;
    json& st = n.state();
    m.rt->eating = false;
    if (n.first || clockNow() > st.value("re", 0.0)) {
      st["re"] = clockNow() + 0.8;
      dvec3 up = m.f.up(mine), away = mine - them;
      away -= up * glm::dot(away, up);
      away = glm::length(away) > 1e-4 ? glm::normalize(away) : tangentDir(up, nodeRng(n).range(0, TAU));
      dvec3 goal = mine + away * (want - d + 6.0);
      if (flyer(m)) {
        m.rt->goal = m.f.groundPoint(goal) + m.f.up(goal) * (double)(m.rt->sp.cruiseHeight * 1.5f + 6);
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = m.rt->sp.runSpeed;
      } else if (swimmer(m)) {
        m.rt->goal = waterPointNear(n, m, goal, 4);
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = m.rt->sp.runSpeed;
      } else {
        setSpeed(m, true);
        u32 fr = navFrameOf(n.self.id);
        dvec3 gl = navPoint(n, m, m.f.groundPoint(goal)), snapped;
        if (fr && navClosestPoint(fr, gl, snapped, 8.0f)) gl = snapped;
        navSetTarget(n.self.id, gl);
      }
    }
    return Status::Running;
  }, {"from", "distance"}, [](ai::NodeCtx& n) {
    Me m = me(n);
    if (m.ok() && walker(m.c->plan)) setSpeed(m, false);
    if (m.rt && !walker(m.c->plan)) m.rt->goalSpeed = m.rt->sp.walkSpeed;
  });
  ai::registerAction("LifeChase", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    u32 t = entityPort(n, "target", "{target}");
    Entity* te = n.sc.get(t);
    if (!te || (te->get<Health>() && te->get<Health>()->dead)) return Status::Failure;
    double range = n.portNum("range", 1.6);
    dvec3 tl = localOf(n, m.f, t);
    double d = glm::distance(n.self.pos, tl);
    if (d <= range + m.rt->sp.length * m.s * 0.5) return Status::Success;
    if (d > m.rt->sp.sight * 2.5 + 10) return Status::Failure;   // got away
    json& st = n.state();
    m.rt->eating = false;
    if (n.first || clockNow() > st.value("re", 0.0)) {
      st["re"] = clockNow() + 0.4;
      if (flyer(m) || swimmer(m)) {
        m.rt->goal = tl;
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = m.rt->sp.runSpeed;
      } else {
        setSpeed(m, true);
        navFollow(n.self.id, t, (float)std::max(0.5, range * 0.7));
      }
    }
    return Status::Running;
  }, {"target", "range"}, [](ai::NodeCtx& n) {
    Me m = me(n);
    if (m.ok() && walker(m.c->plan)) {
      setSpeed(m, false);
      navStop(n.self.id);
    }
  });
  ai::registerAction("LifeWarn", [](ai::NodeCtx& n) {   // a territorial display: face it, rear, roar; then give up waiting
    Me m = me(n);
    if (!m.ok()) return Status::Failure;
    u32 t = entityPort(n, "target", "{threat}");
    if (!t) return Status::Failure;
    json& st = n.state();
    if (n.first) {
      stopAll(n);
      st["until"] = clockNow() + n.portNum("seconds", 4);
      st["next"] = 0.0;
    }
    dvec3 tl = localOf(n, m.f, t), up = m.f.up(n.self.pos), d = tl - n.self.pos;
    d -= up * glm::dot(d, up);
    if (glm::length(d) > 1e-3) n.self.rot = glm::normalize(glm::slerp(n.self.rot, facing(glm::normalize(d), up), 0.3));
    if (clockNow() > st.value("next", 0.0)) {
      st["next"] = clockNow() + 1.6;
      animTrigger(n.self.id, "attack");
      kit::floatText(kit::actorCenter(n.sc, n.self) + n.sc.world(m.f.te).rot * up * (double)(m.rt->sp.height * m.s), "!", vec4(1, 0.4f, 0.2f, 1), 0.8f);
    }
    return clockNow() > st.value("until", 0.0) ? Status::Failure : Status::Running;
  }, {"target", "seconds"});
  ai::registerAction("LifeFollowHerd", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok() || !m.c->herd) return Status::Failure;
    Creature* lead = herdLeader(n.sc, *m.c);
    if (!lead || lead == m.c || !lead->entity || !lead->rt) return Status::Failure;   // the leader roams
    auto& members = herds()[m.c->herd];
    int slot = 0;
    for (Creature* o : members)
      if (o != lead && o->entity && o->entity->id < n.self.id) slot++;
    Entity& L = *lead->entity;
    float spacing = std::max(1.2f, lead->rt->sp.length * scaleOf(L) * 1.3f);
    int row = slot / 3 + 1, col = slot % 3 - 1;
    dvec3 off(col * spacing * 1.1 + (row % 2) * spacing * 0.4, 0, row * spacing);   // behind (+Z) the leader, in rows of three
    dvec3 target = L.pos + L.rot * off;
    json& st = n.state();
    double d = glm::distance(n.self.pos, target);
    bool leaderStill = lead->rt->speed < 0.15f;
    if (flyer(m)) {
      if (lead->medium == CreatureMedium::Air) {
        m.rt->goal = target;
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = std::max(lead->rt->speed / std::max(0.2f, m.s), m.rt->sp.walkSpeed * 3) * (d > spacing * 2 ? 1.3f : 1.0f);
      } else if (m.rt->steer != CreatureRt::Steer::None && m.rt->steer != CreatureRt::Steer::Land) {
        m.rt->goal = m.f.groundPoint(target);
        m.rt->steer = CreatureRt::Steer::Land;
        m.rt->goalSpeed = m.rt->sp.walkSpeed * 3;
      }
      return Status::Running;
    }
    if (swimmer(m)) {
      m.rt->goal = target;
      m.rt->steer = CreatureRt::Steer::Goto;
      m.rt->goalSpeed = std::max(lead->rt->speed / std::max(0.2f, m.s), m.rt->sp.walkSpeed) * (d > spacing * 2 ? 1.3f : 1.0f);
      return Status::Running;
    }
    if (n.first || clockNow() > st.value("re", 0.0)) {
      st["re"] = clockNow() + 0.5;
      if (d > spacing * 0.6) {
        if (NavAgent* na = n.self.get<NavAgent>()) {   // keep up: faster the further behind
          float catchUp = (float)std::clamp(d / (spacing * 3), 0.0, 1.0);
          na->speed = std::clamp(lead->rt->speed + catchUp * m.rt->sp.runSpeed * m.s, m.rt->sp.walkSpeed * m.s, m.rt->sp.runSpeed * m.s);
        }
        u32 fr = navFrameOf(n.self.id);
        dvec3 gl = navPoint(n, m, target), snapped;
        if (fr && navClosestPoint(fr, gl, snapped, 4.0f)) gl = snapped;
        navSetTarget(n.self.id, gl);
        m.rt->eating = false;
      } else if (leaderStill) {
        navStop(n.self.id);
        m.rt->eating = lead->rt->eating && nodeRng(n).chance(0.85);
      }
    }
    return Status::Running;
  }, {}, [](ai::NodeCtx& n) {
    stopAll(n);
    if (Creature* c = n.self.get<Creature>(); c && c->rt) c->rt->eating = false;
  });
  ai::registerAction("LifeFollowOwner", [](ai::NodeCtx& n) {
    Me m = me(n);
    if (!m.ok() || !m.c->owner) return Status::Failure;
    Entity* o = n.sc.get(m.c->owner);
    if (!o) return Status::Failure;
    dvec3 ol = localOf(n, m.f, o->id);
    double d = glm::distance(n.self.pos, ol);
    json& st = n.state();
    if (n.first || clockNow() > st.value("re", 0.0)) {
      st["re"] = clockNow() + 0.5;
      if (walker(m.c->plan)) {
        setSpeed(m, d > 8);
        navFollow(n.self.id, o->id, 2.5f + m.rt->sp.length * m.s);
      } else {
        dvec3 up = m.f.up(ol);
        m.rt->goal = flyer(m) ? ol + up * (double)(3 + m.rt->sp.cruiseHeight * 0.3f) + tangentDir(up, clockNow() * 0.4) * 4.0 : waterPointNear(n, m, ol, 4);
        m.rt->steer = CreatureRt::Steer::Goto;
        m.rt->goalSpeed = d > 10 ? m.rt->sp.runSpeed : m.rt->sp.walkSpeed * (flyer(m) ? 3 : 1);
      }
    }
    return Status::Running;
  }, {}, [](ai::NodeCtx& n) { stopAll(n); });
}

}  // namespace

// ---- spawning ---------------------------------------------------------------------------------------------------------------
std::vector<u64> lifeFaunaRoster(const Climate& c, u64 seed, int count) {
  // slots ask for kinds of creature, so every world has grazers and hunters, something in the air and in the sea
  struct Want {
    int plan;          // -1 any walker
    int temper;        // -1 any
  };
  const int GENTLE = -2;   // anything but a predator
  std::vector<Want> slots = {{(int)BodyPlan::Quadruped, (int)Temperament::Herd}, {-1, (int)Temperament::Predator}, {-1, (int)Temperament::Skittish},
                             {(int)BodyPlan::Flyer, GENTLE}, {(int)BodyPlan::Swimmer, GENTLE}, {(int)BodyPlan::Hexapod, GENTLE}, {(int)BodyPlan::Biped, GENTLE},
                             {(int)BodyPlan::Quadruped, (int)Temperament::Territorial}, {(int)BodyPlan::Serpent, -1}, {(int)BodyPlan::Flyer, (int)Temperament::Predator},
                             {(int)BodyPlan::Swimmer, (int)Temperament::Herd}, {-1, (int)Temperament::Passive}, {(int)BodyPlan::Hexapod, (int)Temperament::Predator}};
  std::vector<u64> out;
  u64 base = hashCombine(c.seed, seed ^ 0xFA7AULL);
  for (size_t i = 0; i < slots.size() && (int)out.size() < count; i++) {
    const Want& w = slots[i];
    if (w.plan == (int)BodyPlan::Swimmer && !c.ocean) continue;
    if (w.plan == (int)BodyPlan::Flyer && c.life < 0.5f) continue;
    u64 found = 0;
    for (int k = 0; k < 64 && !found; k++) {
      u64 s = hash64(hashCombine(base, i * 1000 + k)) % 100000000ULL + 1;
      BodyPlan p = lifeCreaturePlanOf(s);
      if (w.plan >= 0 ? (int)p != w.plan : !walker(p)) continue;
      Temperament t = lifeCreatureSpecies(s, p).temperament;
      if (w.temper >= 0 ? (int)t != w.temper : w.temper == GENTLE && t == Temperament::Predator) continue;
      found = s;
    }
    if (!found) found = hash64(hashCombine(base, i)) % 100000000ULL + 1;
    out.push_back(found);
  }
  for (int i = 0; (int)out.size() < count; i++) out.push_back(hash64(hashCombine(base, 7777 + i)) % 100000000ULL + 1);
  return out;
}

u32 lifeSpawnCreature(Scene& sc, u32 terrain, dvec3 local, u64 seed, int planI, float scale, u64 herd) {
  Entity* te = sc.get(terrain);
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter || !ter->rt) return 0;
  BodyPlan plan = planI < 0 ? lifeCreaturePlanOf(seed) : (BodyPlan)planI;
  CreatureSpecies s = lifeCreatureSpecies(seed, plan);
  Entity* e = sc.create(s.name, terrain);
  e->pos = local;
  dvec3 up = ter->rt->upAt(local);
  Rng r(hashCombine(seed, (u64)(local.x * 7 + local.z * 13 + local.y)));
  e->rot = facing(tangentDir(up, r.range(0, TAU)), up);
  e->scale = vec3(scale);
  MeshRenderer* mr = sc.add<MeshRenderer>(e);
  mr->model = s.path;
  mr->resolve();
  Animator* an = sc.add<Animator>(e);
  an->graph = "data/life/creature.animgraph.json";
  Creature* c = sc.add<Creature>(e);
  c->species = seed, c->plan = plan, c->temperament = s.temperament, c->herd = herd, c->home = local;
  c->homeRadius = std::clamp(12.0f + s.length * scale * 8, 12.0f, 60.0f);
  c->medium = plan == BodyPlan::Swimmer ? CreatureMedium::Water : plan == BodyPlan::Flyer ? CreatureMedium::Air : CreatureMedium::Ground;
  Health* h = sc.add<Health>(e);
  h->max = h->current = std::round(s.health * scale * scale);
  h->destroyAfter = 30;
  h->hurtSound = s.height * scale > 1.2f ? "synth:hurt" : "";
  Perception* p = sc.add<Perception>(e);
  p->sight = s.sight, p->hearing = s.hearing, p->eyeHeight = std::max(0.2f, s.height * scale * 0.85f);
  p->faction = s.temperament == Temperament::Predator ? "fauna_predator" : "fauna_prey";
  p->hostileTo = s.temperament == Temperament::Predator ? "player fauna_prey"
                 : s.temperament == Temperament::Passive ? ""
                 : s.temperament == Temperament::Territorial ? "player fauna_predator"
                 : "player fauna_predator";
  p->tickRate = 4;
  Brain* b = sc.add<Brain>(e);
  b->tree = std::string("ai/life_") + temperamentName(s.temperament) + ".xml";
  b->tickRate = 5;
  b->navAgent = walker(plan);   // flyers and swimmers steer themselves
  float reach = std::max(1.0f, s.length * scale * 0.6f);
  b->blackboard = {{"damage", std::round(s.damage * scale)}, {"reach", reach}, {"territory", std::clamp(s.sight * 0.6f, 8.0f, 25.0f)}, {"roam", c->homeRadius}};
  if (walker(plan)) {
    NavAgent* na = sc.add<NavAgent>(e);
    na->mode = NavMode::Idle;
    na->speed = s.walkSpeed * scale;
    na->radius = std::clamp(s.length * scale * 0.25f, 0.2f, 0.6f);
    na->height = std::clamp(s.height * scale, 0.3f, 4.0f);
    na->wanderRadius = c->homeRadius;
    if (!s.feet.empty() && plan != BodyPlan::Serpent) {
      FootIK* fk = sc.add<FootIK>(e);
      fk->legs = s.feet;
      float hip = s.hipHeight;   // model units (the entity scale applies on top)
      fk->rayUp = std::max(0.15f, hip * scale * 0.7f), fk->rayDown = std::max(0.2f, hip * scale * 0.9f);
      fk->maxPelvisDrop = std::max(0.05f, hip * scale * 0.35f);
      fk->bodyTilt = plan == BodyPlan::Quadruped ? 0.75f : plan == BodyPlan::Hexapod ? 0.9f : 0.15f;
      fk->lodDistance = 60;
    }
  } else if (plan == BodyPlan::Flyer) {
    if (!s.feet.empty()) {
      FootIK* fk = sc.add<FootIK>(e);
      fk->legs = s.feet;
      fk->rayUp = std::max(0.1f, s.hipHeight * scale * 0.6f), fk->rayDown = std::max(0.15f, s.hipHeight * scale);
      fk->maxPelvisDrop = s.hipHeight * scale * 0.3f;
      fk->weight = 0;
    }
  }
  if (plan != BodyPlan::Swimmer) {   // killed: limp (the kits' death join); hits make the struck part give way. Swimmers (and
    // anything whose ragdoll can't start: a server, another planet) play the Die clip instead
    Ragdoll* rd = sc.add<Ragdoll>(e);
    rd->totalMass = s.mass * scale * scale * scale;
    rd->minBone = plan == BodyPlan::Serpent ? 0.02f : 0.05f;
    rd->blendBack = 0.8f;
    rd->hitTime = 0.45f;
  }
  if (!s.springs.empty()) {   // tails, ears, antennae: SpringBones (anim.h), in the environment's wind
    SpringBones* sb = sc.add<SpringBones>(e);
    sb->chains = s.springs;
    sb->stiffness = 3.0f, sb->stiffnessTip = 0.6f, sb->drag = 0.3f, sb->gravity = 0.3f, sb->wind = 0.8f;
    sb->radius = std::max(0.01f, s.length * scale * 0.02f);
  }
  if (s.temperament != Temperament::Predator && s.temperament != Temperament::Territorial) {   // gentle ones can be tamed
    Interactable* it = sc.add<Interactable>(e);
    it->prompt = "Tame";
    it->range = 2.5f + s.length * scale * 0.5f;
    it->offset = vec3(0, s.height * 0.6f, 0);
  }
  return e->id;
}

// cells: flat squares, or cube-sphere cells on planets (keys stable for a given cell size)
namespace {
const int kU[3] = {2, 0, 0}, kV[3] = {1, 2, 1};
dvec3 cubeDir(int face, double u, double v) {
  int a = face / 2;
  dvec3 p(0);
  p[a] = face % 2 ? -1.0 : 1.0;
  p[kU[a]] = std::tan(u * PI * 0.25);
  p[kV[a]] = std::tan(v * PI * 0.25);
  return glm::normalize(p);
}
void dirToFace(dvec3 d, int& face, double& u, double& v) {
  dvec3 ad = glm::abs(d);
  int a = ad.x >= ad.y && ad.x >= ad.z ? 0 : ad.y >= ad.z ? 1 : 2;
  face = a * 2 + (d[a] < 0 ? 1 : 0);
  u = std::atan(d[kU[a]] / ad[a]) * 4.0 / PI;
  v = std::atan(d[kV[a]] / ad[a]) * 4.0 / PI;
}
struct Cell {
  u64 key = 0;
  dvec3 center{0};   // on the base surface
};
struct CellGrid {
  bool plane = true;
  double size = 64, R = 1;
  int N = 1;
  Cell at(dvec3 q) const {
    Cell c;
    if (plane) {
      i64 x = (i64)std::floor(q.x / size), z = (i64)std::floor(q.z / size);
      c.key = hashCombine(0xCE11ULL, (u64)(x * 73856093LL) ^ (u64)(z * 19349663LL)) | 1;
      c.center = dvec3((x + 0.5) * size, 0, (z + 0.5) * size);
      return c;
    }
    int face;
    double u, v;
    dirToFace(glm::normalize(q), face, u, v);
    i64 x = std::clamp((i64)std::floor((u + 1) * 0.5 * N), (i64)0, (i64)N - 1), z = std::clamp((i64)std::floor((v + 1) * 0.5 * N), (i64)0, (i64)N - 1);
    c.key = hashCombine(0xCE12ULL + (u64)face, (u64)(x * 73856093LL) ^ (u64)(z * 19349663LL)) | 1;
    double du = 2.0 / N;
    c.center = cubeDir(face, -1 + (x + 0.5) * du, -1 + (z + 0.5) * du) * R;
    return c;
  }
};
}  // namespace

struct FaunaRt {
  std::vector<u64> roster;
  u64 rosterKey = 0;
  struct Slot {
    std::vector<u32> ents;
    double lastWanted = 0;
  };
  std::unordered_map<u64, Slot> cells;    // cells decided (with or without creatures out)
  double next = 0;
  bool adopted = false;                   // leftovers from a loaded save were cleared
  int wasPlaying = -1;                    // play started or stopped: the cells start over
  std::string climateKey;
  Climate climate;
};

Fauna::~Fauna() { faunas().erase(this); }
void Fauna::onRemove(Scene& sc) {
  faunas().erase(this);
  if (rt)
    for (auto& [k, sl] : rt->cells)
      for (u32 id : sl.ents)
        if (Entity* e = sc.get(id); e && e->get<Creature>() && !e->get<Creature>()->tamed) sc.destroy(id);
  rt.reset();
}
void Fauna::save(json& j) const {   // [[key, scene time it died], ...]
  json k = json::array();
  for (size_t i = 0; i < killed.size(); i++) k.push_back(json::array({killed[i], i < killedAt.size() ? killedAt[i] : 0.0}));
  j["killed"] = k;
}
void Fauna::load(Scene& sc, const json& j) {
  killed.clear(), killedAt.clear();
  if (j.contains("killed") && j["killed"].is_array())
    for (auto& k : j["killed"]) {
      if (k.is_array() && k.size() >= 2 && k[0].is_number()) killed.push_back(k[0].get<u64>()), killedAt.push_back(k[1].is_number() ? k[1].get<double>() : sc.time);
      else if (k.is_number()) killed.push_back(k.get<u64>()), killedAt.push_back(sc.time);   // (older saves: keys alone)
    }
}

void Fauna::update(Scene&, double) { faunas().insert(this); }

// spawning and despawning: after the scene update (entities may be made and removed here), every half second
void Fauna::step(Scene& sc) {
  if (!entity) return;
  Entity* te = entity;
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter) {   // under a terrain: work for it
    u32 t = terrainAbove(sc, entity);
    te = sc.get(t);
    ter = te ? te->get<Terrain>() : nullptr;
  }
  if (!rt) rt = std::make_shared<FaunaRt>();
  FaunaRt& R = *rt;
  Engine& en = engine();
  if (R.wasPlaying != (int)sc.playing) R.cells.clear(), R.adopted = false, R.wasPlaying = (int)sc.playing;
  bool client = net::role() == NetRole::Client;
  bool active = enabled && ter && ter->rt && !client && (sc.playing || inEditor);
  if (!active) {
    alive = (int)R.cells.size();
    return;
  }
  double now = nowSeconds();
  if (now < R.next) return;
  R.next = now + 0.5;
  double t0 = nowSeconds();
  pruneKilled(*this, sc.time);
  if (!R.adopted) {   // creatures a save kept from earlier cells: they come back from their cells (only killed and tamed are state)
    R.adopted = true;
    std::vector<u32> old;
    for (auto& [id, ep] : sc.entities())
      if (Creature* cr = ep->get<Creature>(); cr && cr->spawnKey && !cr->tamed && ep->parent == te->id) old.push_back(id);
    for (u32 id : old) sc.destroy(id);
    if (!old.empty()) KLOG("life: %zu creatures from earlier cells cleared (they respawn from their cells)", old.size());
  }
  // the world's roster (by its climate) and its cells
  Climate c = lifeClimateOf(sc, te->id);
  u64 rk = hashCombine(c.seed, seed * 31 + (u64)species);
  if (rk != R.rosterKey) R.roster = lifeFaunaRoster(c, seed, std::clamp(species, 1, 24)), R.rosterKey = rk, R.climate = c;
  CellGrid G;
  G.plane = ter->p.shape == TerrainShape::Plane;
  G.size = std::max(16.0f, cellSize);
  G.R = ter->p.radius;
  G.N = std::max(1, (int)std::ceil(G.R * PI * 0.5 / G.size));
  WorldXf fx = sc.world(te);
  // players (or the editor camera when spawning in the editor)
  std::vector<dvec3> viewers;
  for (auto& lp : en.players)
    if (Entity* pe = sc.get(lp.entity)) viewers.push_back(fx.toLocal(sc.world(pe).pos));
  if (sc.playing)
    for (auto& p : net::players())
      if (Entity* pe = sc.get(p.entity)) viewers.push_back(fx.toLocal(sc.world(pe).pos));
  if (viewers.empty() || (!sc.playing && inEditor)) viewers.push_back(fx.toLocal(en.editorCam.pos));
  // cells wanted, nearest first
  struct Want {
    double d;
    Cell c;
  };
  std::vector<Want> want;
  std::unordered_set<u64> seen;
  for (dvec3 v : viewers) {
    dvec3 up = ter->rt->upAt(v);
    dvec3 base = G.plane ? dvec3(v.x, 0, v.z) : up * G.R;
    double ground = G.plane ? ter->rt->gen().heightAt(base) : ter->rt->gen().height(up);
    if (glm::dot(v - base, up) - ground > spawnRadius * 1.5) continue;   // high above: nothing
    double step = G.size * 0.5;
    dvec3 e1 = G.plane ? dvec3(1, 0, 0) : glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0)));
    dvec3 e2 = G.plane ? dvec3(0, 0, 1) : glm::cross(up, e1);
    for (double a = -spawnRadius; a <= spawnRadius; a += step)
      for (double b = -spawnRadius; b <= spawnRadius; b += step) {
        if (a * a + b * b > spawnRadius * spawnRadius) continue;
        Cell cl = G.at(base + e1 * a + e2 * b);
        if (!seen.insert(cl.key).second) continue;
        double d = glm::distance(base, cl.center);
        if (d > spawnRadius + G.size * 0.5) continue;
        want.push_back({d, cl});
      }
  }
  std::sort(want.begin(), want.end(), [](const Want& a, const Want& b) { return a.d < b.d; });
  int count = 0;
  for (auto& [k, sl] : R.cells) count += (int)sl.ents.size();
  std::unordered_set<u64> killedSet(killed.begin(), killed.end());
  u64 worldSeed = hashCombine(c.seed, seed);
  int made = 0;
  for (auto& w : want) {
    auto it = R.cells.find(w.c.key);
    if (it != R.cells.end()) {
      it->second.lastWanted = now;
      continue;
    }
    if (count >= maxCreatures || made >= 6) continue;   // a few groups per half second
    // the cell's content: a pure function of the world and the cell
    Rng r(hashCombine(worldSeed, w.c.key));
    dvec3 cp = w.c.center;
    double cu = r.range(0, TAU), cd = r.range(0, G.size * 0.35);
    dvec3 cup = ter->rt->upAt(cp);
    dvec3 q = G.plane ? cp + dvec3(std::cos(cu), 0, std::sin(cu)) * cd : glm::normalize(cp + tangentDir(cup, cu) * cd) * G.R;
    double h = G.plane ? ter->rt->gen().heightAt(dvec3(q.x, 0, q.z)) : ter->rt->gen().height(glm::normalize(q));
    dvec3 qu = ter->rt->upAt(q);
    dvec3 groundP = (G.plane ? dvec3(q.x, 0, q.z) : glm::normalize(q) * G.R) + qu * h;
    bool water = ter->p.ocean && h < ter->p.seaLevel - 1.5;
    BiomeSample bio = lifeBiomeAt(ter->rt->gen(), c, groundP);
    float chance = std::clamp(0.42f * density * c.life * (water ? 0.5f : 1.0f), 0.0f, 0.95f);
    float roll = (float)r.uniform();
    // the species: the roster weighted by the biome, among those that live in this medium
    float tot = 0;
    std::vector<float> wts(R.roster.size(), 0);
    for (size_t i = 0; i < R.roster.size(); i++) {
      BodyPlan p = lifeCreaturePlanOf(R.roster[i]);
      if (water != (p == BodyPlan::Swimmer)) continue;
      if (p == BodyPlan::Flyer && !flyers) continue;
      if (p == BodyPlan::Swimmer && !swimmers) continue;
      CreatureSpecies sp = lifeCreatureSpecies(R.roster[i], p);
      wts[i] = 0.1f + lifeNicheFit(bio, sp.temp, sp.moist);
      tot += wts[i];
    }
    float pick = (float)r.uniform() * tot;
    int si = -1;
    for (size_t i = 0; i < wts.size() && si < 0; i++) {
      pick -= wts[i];
      if (wts[i] > 0 && pick <= 0) si = (int)i;
    }
    R.cells[w.c.key].lastWanted = now;   // decided (empty cells too: nothing to do until they are dropped)
    if (roll > chance || si < 0 || tot <= 0) continue;
    u64 spSeed = R.roster[si];
    BodyPlan plan = lifeCreaturePlanOf(spSeed);
    CreatureSpecies sp = lifeCreatureSpecies(spSeed, plan);
    if (dayNight && sc.playing) {
      bool night = lifeIsNight(sc, fx.toWorld(groundP));
      if (sp.nocturnal != night && r.chance(0.8)) continue;   // most of them are asleep somewhere
    }
    int n = r.irange(sp.herdMin, sp.herdMax);
    u64 herd = n > 1 ? hashCombine(w.c.key, spSeed) : 0;
    auto& slot = R.cells[w.c.key];
    for (int k = 0; k < n; k++) {
      u64 key = hashCombine(w.c.key, (u64)k + 1) | 1;
      if (killedSet.count(key)) continue;
      double a = r.range(0, TAU), d = k ? r.range(1.0, 2.0 + n * 0.8) * std::max(1.0f, sp.length) : 0.0;
      dvec3 p = G.plane ? groundP + dvec3(std::cos(a), 0, std::sin(a)) * d : groundP + tangentDir(qu, a) * d;
      double hh = G.plane ? ter->rt->gen().heightAt(dvec3(p.x, 0, p.z)) : ter->rt->gen().height(glm::normalize(p));
      dvec3 pu = ter->rt->upAt(p);
      p = (G.plane ? dvec3(p.x, 0, p.z) : glm::normalize(p) * G.R) + pu * hh;
      float scale = (float)r.range(0.85, 1.15);
      if (plan == BodyPlan::Swimmer) {
        double depth = ter->p.seaLevel - hh;
        p += pu * std::clamp(depth * r.range(0.3, 0.7), (double)sp.height * scale, std::max((double)sp.height * scale, depth - sp.height * scale));
      } else if (plan == BodyPlan::Flyer)
        p += pu * (double)(r.chance(0.5) ? sp.cruiseHeight * r.range(0.6, 1.0) : 0.0);
      else if (ter->p.ocean && hh < ter->p.seaLevel + 0.1)
        continue;   // walkers stay out of the sea
      u32 id = lifeSpawnCreature(sc, te->id, p, spSeed, (int)plan, scale, herd);
      if (!id) continue;
      Creature* cr = sc.get(id)->get<Creature>();
      cr->spawnKey = key;
      cr->leader = k == 0 && herd;
      cr->home = groundP;
      slot.ents.push_back(id);
      count++;
    }
    made++;
  }
  // drop cells nobody is near (their creatures go; tamed ones stay and are forgotten by the cell)
  for (auto it = R.cells.begin(); it != R.cells.end();) {
    bool far = now - it->second.lastWanted > 1.2;
    if (far) {
      bool keepAny = false;
      for (u32 id : it->second.ents) {
        Entity* e = sc.get(id);
        if (!e) continue;
        Creature* cr = e->get<Creature>();
        if (cr && cr->tamed) continue;
        // still close to a player (it followed one, or the player stopped at the edge): keep it for now
        dvec3 lp = e->pos;
        bool nearV = false;
        for (dvec3 v : viewers) nearV |= glm::distance(lp, v) < despawnRadius;
        if (nearV) {
          keepAny = true;
          continue;
        }
        sc.destroy(id);
      }
      if (!keepAny) {
        it = R.cells.erase(it);
        continue;
      }
    }
    // forget creatures that are gone (killed and removed, tamed away)
    std::erase_if(it->second.ents, [&](u32 id) {
      Entity* e = sc.get(id);
      return !e || !e->get<Creature>() || e->get<Creature>()->tamed;
    });
    ++it;
  }
  alive = 0;
  for (auto& [k, sl] : R.cells) alive += (int)sl.ents.size();
  cells = (int)R.cells.size();
  spawnMs = (nowSeconds() - t0) * 1000;
}

// ---- per frame: herds, stats; adoption after loads ---------------------------------------------------------------------------
static void lifeFrame(double) {
  Scene& sc = engine().scene;
  double t0 = nowSeconds();
  auto& H = herds();
  for (auto& [k, v] : H) v.clear();
  int n = 0;
  std::vector<std::pair<Entity*, Component*>> extraAgents;
  for (Creature* c : creatures()) {
    if (!c->entity) continue;
    n++;
    if (c->herd) H[c->herd].push_back(c);
    // flyers and swimmers steer themselves: their Brain adds no NavAgent (Brain::navAgent); one from an older save goes
    if (!walker(c->plan) && (!engine().simulates || engine().simulates(*c->entity)))
      if (Component* na = c->entity->get(NavAgent::TYPE)) {
        extraAgents.push_back({c->entity, na});
        if (Brain* b = c->entity->get<Brain>()) b->navAgent = false;
      }
  }
  for (auto& [e, na] : extraAgents) sc.removeComponent(e, na);
  std::erase_if(H, [](auto& kv) { return kv.second.empty(); });
  for (Fauna* f : std::vector<Fauna*>(faunas().begin(), faunas().end()))   // (spawning may remove components: a copy)
    if (faunas().count(f)) f->step(sc);
  LifeStats& st = lifeStatsMut();
  st.creatures = n;
  st.faunaComponents = (int)faunas().size();
  st.springMs = lifeTakePoseMs();
  st.faunaMs = 0;
  for (Fauna* f : faunas()) st.faunaMs += f->spawnMs;
  st.creatureMs = g_creatureUpdateMs + (nowSeconds() - t0) * 1000;   // updates + herds + spawning
  g_creatureUpdateMs = 0;
}

void lifeRegisterFauna() {
  ComponentType c;
  c.name = "Creature";
  c.category = "AI";
  c.help = "A procedural creature (life.h): its species seed picks the body, skin, clips and behaviour; Fauna spawns them";
  c.make = [] { return std::make_unique<Creature>(); };
  c.fields = {
      KFIELD(Creature, species, FieldType::U64, 0, 0, "species seed (life.creature <seed>)"),
      enumField(KFIELD(Creature, plan, FieldType::Enum), {"Biped", "Quadruped", "Hexapod", "Serpent", "Flyer", "Swimmer"}),
      enumField(KFIELD(Creature, temperament, FieldType::Enum), {"Passive", "Skittish", "Territorial", "Predator", "Herd"}),
      KFIELD(Creature, herd, FieldType::U64, 0, 0, "creatures with the same herd move together"),
      KFIELD(Creature, leader, FieldType::Bool),
      KFIELD(Creature, home, FieldType::DVec3, 0, 0, "terrain-local point it keeps near"),
      KFIELD(Creature, homeRadius, FieldType::Float, 2, 200),
      enumField(KFIELD(Creature, medium, FieldType::Enum), {"Ground", "Air", "Water"}),
      KFIELD(Creature, tamed, FieldType::Bool),
      KFIELD(Creature, owner, FieldType::Int, 0, 0, "entity that tamed it"),
      KFIELD(Creature, spawnKey, FieldType::U64, 0, 0, "Fauna cell slot (0: placed by hand)"),
      KFIELD(Creature, state, FieldType::String, 0, 0, "read-only"),
  };
  registerComponentType(c);
  ComponentType f;
  f.name = "Fauna";
  f.category = "World";
  f.help = "Spawns this world's procedural creatures round players (deterministic cells by biome; killed ones stay dead)";
  f.make = [] { return std::make_unique<Fauna>(); };
  f.fields = {
      KFIELD(Fauna, enabled, FieldType::Bool),
      KFIELD(Fauna, seed, FieldType::U64, 0, 0, "mixed with the world's seed"),
      KFIELD(Fauna, species, FieldType::Int, 1, 24, "how many species live here"),
      KFIELD(Fauna, density, FieldType::Float, 0, 4, "groups per cell (x the biome)"),
      KFIELD(Fauna, cellSize, FieldType::Float, 16, 512, "metres"),
      KFIELD(Fauna, spawnRadius, FieldType::Float, 20, 600, "metres round players"),
      KFIELD(Fauna, despawnRadius, FieldType::Float, 30, 900, "metres: removed beyond"),
      KFIELD(Fauna, maxCreatures, FieldType::Int, 0, 1000),
      KFIELD(Fauna, flyers, FieldType::Bool),
      KFIELD(Fauna, swimmers, FieldType::Bool),
      KFIELD(Fauna, dayNight, FieldType::Bool, 0, 0, "nocturnal species by night, the rest by day"),
      KFIELD(Fauna, inEditor, FieldType::Bool, 0, 0, "spawn in the editor too (round the camera)"),
      KFIELD(Fauna, regrowMinutes, FieldType::Float, 0, 10000, "game minutes until a killed creature's slot fills again (0 = never)"),
      KFIELD(Fauna, maxKilled, FieldType::Int, 0, 100000, "the killed list keeps the newest this many"),
      inGroup(KFIELD(Fauna, alive, FieldType::Int, 0, 0, "read-only"), "Stats"),
      inGroup(KFIELD(Fauna, cells, FieldType::Int, 0, 0, "read-only"), "Stats"),
      inGroup(KFIELD(Fauna, spawnMs, FieldType::Double, 0, 0, "read-only"), "Stats"),
  };
  registerComponentType(f);
  registerNodes();
  // untamed creatures a Fauna spawned come back from their cells: saves don't keep them (only kills and tames count)
  addSaveFilter([](const Entity& e) {
    const Creature* c = e.get<Creature>();
    return c && c->spawnKey && !c->tamed;
  });
  engine().addUpdateHook(lifeFrame);
  // taming: interact with a gentle creature
  kit::on("interact", [](Scene& sc, const kit::Event& ev) {
    Entity* e = sc.get(ev.entity);
    Creature* c = e ? e->get<Creature>() : nullptr;
    if (!c || c->tamed || (e->get<Health>() && e->get<Health>()->dead)) return;
    c->tamed = true;
    c->owner = ev.other;
    if (Perception* p = e->get<Perception>()) p->hostileTo = "fauna_predator";
    if (Interactable* it = e->get<Interactable>()) it->enabled = false;
    kit::floatText(kit::actorCenter(sc, *e), "Tamed!", vec4(0.5f, 1, 0.6f, 1), 1.5f);
    kit::send(sc, "tamed", e->id, ev.other);
  });
}

}  // namespace kosmos
