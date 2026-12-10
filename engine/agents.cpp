// agents.cpp: NPC movement on the navigation meshes (see nav.h). The NavAgent component, one DetourCrowd per navmesh
// region (path following, steering, local avoidance), the behaviours (Idle, MoveTo, Follow, Wander, Patrol), events,
// the agent API, the nav.* commands and the Navigation editor panel.
// The crowds step inside the scene update (the first NavAgent updated each frame steps them all), so agents and their
// debug drawing are current in the frame being rendered; the tile scheduler and events run in an update hook after it.
#include <imgui.h>

#include <algorithm>

#include "anim.h"
#include "app.h"
#include "navmesh.h"
#include <DetourCommon.h>
#include "physics_components.h"
#include "twod.h"

namespace kosmos {

struct NavAgentRt {
  int region = 0;           // navmesh region id (0 = none)
  int idx = -1;             // crowd slot
  u32 frame = 0;
  dvec3 written{0};         // the pos we wrote last (anything else moving the entity makes it jump there)
  bool hasWritten = false;
  u64 paramsHash = 0;
  // the order being carried out
  NavMode mode = NavMode::Idle;
  dvec3 lastTarget{0};
  u64 lastTargetEntity = 0;
  std::string lastPatrol;
  std::vector<dvec3> patrol;
  int patrolIdx = 0;
  bool restart = false;     // the API gave the same order again: carry it out again
  dvec3 home{0};
  bool homeSet = false;
  bool moving = false;      // a move request is active
  bool hasGoal = false;     // where it means to go (tiles are built along the way), even before it can move
  dvec3 goal{0};            // frame-local
  dvec3 snapped{0};         // the goal's nearest point on the mesh (what the crowd steers to)
  bool snapFinal = false;   // ... and the goal's own tile was built when it was found (else it may move)
  bool via = false;         // heading for a waypoint on the way (the goal's tiles are not built yet)
  float reach = 0;          // extra mesh round it while it looks for a way round (stuck at the end of a partial path)
  double wallStuck = 0;     // seconds held still by a wall that is no wall (see the write-back loop)
  double waitUntil = 0, requested = 0, retryAt = 0;
  double bestDist = 1e30, bestTime = 0;   // progress toward the goal (stalls: crowds, partial paths)
  int replans = 0;
  bool unreachableSent = false;
  vec3 vel{0};
};

namespace navi {
namespace {

std::vector<NavAgent*>& agents() {
  static auto* v = new std::vector<NavAgent*>();   // never destroyed (components may die after static teardown)
  return *v;
}
struct Events {
  std::vector<NavEvent> pending;
  std::vector<std::weak_ptr<std::function<void(const NavEvent&)>>> listeners;
};
Events& events() {
  static auto* e = new Events();
  return *e;
}
double clock_ = 0;     // nav time: advances with the simulation (pauses, waits)
double crowdMs_ = 0, tickMs_ = 0;
int moving_ = 0, waiting_ = 0;

bool alive(Scene& sc, NavAgent* a) { return a->entity && sc.get(a->entity->id) == a->entity; }

void leave(NavAgent* a) {
  NavAgentRt& rt = *a->rt;
  if (rt.idx >= 0)
    if (Region* r = regionById(rt.region); r && r->crowd) r->crowd->removeAgent(rt.idx);
  rt.idx = -1;
  rt.moving = false;
}

dtCrowdAgentParams crowdParams(const NavAgent& a) {
  dtCrowdAgentParams p{};
  p.radius = std::max(0.05f, a.radius);
  p.height = std::max(0.1f, a.height);
  p.maxAcceleration = std::max(0.1f, a.acceleration);
  p.maxSpeed = std::max(0.0f, a.speed);
  p.collisionQueryRange = p.radius * 12.0f;
  p.pathOptimizationRange = p.radius * 30.0f;
  p.updateFlags = DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OPTIMIZE_VIS | DT_CROWD_OPTIMIZE_TOPO |
                  (a.avoidance ? DT_CROWD_OBSTACLE_AVOIDANCE | DT_CROWD_SEPARATION : 0);
  p.obstacleAvoidanceType = 3;
  p.separationWeight = 2.0f;
  p.queryFilterType = 0;
  p.userData = const_cast<NavAgent*>(&a);
  return p;
}
u64 paramsHash(const NavAgent& a) {
  return hashCombine(hashCombine(u64(a.radius * 1000) * 3 + u64(a.height * 1000) * 7, u64(a.speed * 1000) * 11 + u64(a.acceleration * 1000) * 13), a.avoidance);
}

void join(NavAgent* a, Region& r) {
  NavAgentRt& rt = *a->rt;
  dtPolyRef ref;
  vec3 q, p = r.toNav(a->entity->pos);
  if (!nearestPoly(r, p, vec3(a->radius * 2 + 0.5f, 3.0f, a->radius * 2 + 0.5f), ref, q) && !nearestPoly(r, p, vec3(4, 24, 4), ref, q)) return;
  dtCrowdAgentParams ap = crowdParams(*a);
  int idx = r.crowd->addAgent(glm::value_ptr(q), &ap);
  if (idx < 0) {
    a->status = strf("crowd full (%d agents per region)", MAX_AGENTS_PER_REGION);
    return;
  }
  rt.idx = idx;
  rt.paramsHash = paramsHash(*a);
  rt.moving = false;
  a->entity->pos = r.toFrame(q);
  rt.written = a->entity->pos;
  rt.hasWritten = true;
}

std::vector<dvec3> parsePatrol(std::string s) {
  std::vector<dvec3> out;
  for (char& c : s)
    if (c == ',' || c == '(' || c == ')' || c == '[' || c == ']') c = ' ';
  size_t a = 0;
  while (a <= s.size()) {
    size_t b = s.find(';', a);
    if (b == std::string::npos) b = s.size();
    double x, y, z;
    if (sscanf(s.substr(a, b - a).c_str(), "%lf %lf %lf", &x, &y, &z) == 3) out.push_back(dvec3(x, y, z));
    a = b + 1;
  }
  return out;
}

void emit(NavAgent* a, NavEventKind k) {
  events().pending.push_back({a->entity->id, k, a->entity->pos});
  // arrivals are events, not news: dozens of creatures arrive every second (with nav.debug on they are logged); a target that
  // can't be reached is logged once per agent and target (unreachableSent)
  if (k == NavEventKind::Unreachable || (k == NavEventKind::Arrived && showMesh()))
    KLOG("nav: %s %s at %.1f %.1f %.1f", a->entity->name.c_str(), k == NavEventKind::Arrived ? "arrived" : "can't reach its target, stopped",
         a->entity->pos.x, a->entity->pos.y, a->entity->pos.z);
}

// close enough to a goal: within the arrival distance across the region's ground, and within a body height up/down
bool near(Region& r, dvec3 a, dvec3 b, float dist, float height) {
  vec3 d = r.toNav(a) - r.toNav(b);
  return d.x * d.x + d.z * d.z <= dist * dist && std::abs(d.y) <= std::max(height, 1.0f);
}

// Ask the crowd for a path to `goal`. When the goal's tile is not built yet (far away, or out of this region on a
// planet), head for the furthest built ground on the way instead (a waypoint): more tiles come in, the agent moves on,
// and on a planet it is handed to the next region; each new request gets closer.
bool request(NavAgent* a, Region& r, dvec3 goal) {
  NavAgentRt& rt = *a->rt;
  rt.hasGoal = true;
  rt.goal = goal;
  dtPolyRef ref;
  vec3 np, q = r.toNav(goal);
  bool direct = tileBuilt(r, q) && (nearestPoly(r, q, vec3(2, 4, 2), ref, np) || nearestPoly(r, q, vec3(8, 16, 8), ref, np));
  rt.via = false;
  if (!direct) {
    vec3 from = r.toNav(a->entity->pos);
    vec2 d(q.x - from.x, q.z - from.z);
    float len = glm::length(d), W = config().tileWidth();
    for (float t = len - W * 0.5f; t > W * 0.5f && !rt.via; t -= W * 0.5f) {
      vec3 p = from + vec3(d.x, q.y - from.y, d.y) * (t / len);
      if (glm::length(vec2(p.x, p.z)) > r.radius || !tileBuilt(r, p)) continue;
      rt.via = nearestPoly(r, p, vec3(W * 0.25f, 64.0f, W * 0.25f), ref, np);
    }
    if (!rt.via) {
      a->status = "waiting for the navmesh toward its target";
      rt.retryAt = clock_ + 0.5;
      if (rt.moving) r.crowd->resetMoveTarget(rt.idx);
      rt.moving = false;
      return false;
    }
  }
  r.crowd->requestMoveTarget(rt.idx, ref, glm::value_ptr(np));
  dvec3 snapped = r.toFrame(np);
  if (!rt.moving || glm::distance(snapped, rt.snapped) > 1.0) {   // a new point to make progress toward (else keep timing the stall)
    rt.bestTime = clock_;
    rt.bestDist = 1e30;
  }
  rt.moving = true;
  rt.snapped = snapped;
  rt.snapFinal = direct;
  rt.requested = clock_;
  return true;
}

void halt(NavAgent* a, Region& r) {
  NavAgentRt& rt = *a->rt;
  if (rt.moving) r.crowd->resetMoveTarget(rt.idx);
  rt.moving = false;
}

// while moving: no progress toward the goal for a while (a crowd in the way, a partial path, tiles still coming)?
bool stuck(NavAgent* a, Region& r, dvec3 goal) {
  NavAgentRt& rt = *a->rt;
  const dtCrowdAgent* ag = r.crowd->getAgent(rt.idx);
  if (ag->targetState == DT_CROWDAGENT_TARGET_REQUESTING || ag->targetState == DT_CROWDAGENT_TARGET_WAITING_FOR_QUEUE ||
      ag->targetState == DT_CROWDAGENT_TARGET_WAITING_FOR_PATH)
    return false;   // a path is on its way
  double d = glm::distance(a->entity->pos, goal);
  // nearer than before, or walking on at a fair pace (a way round may lead away from the goal for a while)
  bool walking = ag->state != DT_CROWDAGENT_STATE_INVALID && dtVlen(ag->vel) > ag->params.maxSpeed * 0.3f;
  if (d < rt.bestDist - 0.2 || walking) {
    rt.bestDist = d;
    rt.bestTime = clock_;
    return false;
  }
  return clock_ - rt.bestTime > 2.0;
}

// stalled behind others who already stopped nearer the goal: as good as there (many agents sent to one point)
bool crowded(NavAgent* a, Region& r, dvec3 goal) {
  const dtCrowdAgent* ag = r.crowd->getAgent(a->rt->idx);
  vec3 g = r.toNav(goal);
  float mine = glm::distance(vec2(ag->npos[0], ag->npos[2]), vec2(g.x, g.z));
  for (int i = 0; i < ag->nneis; i++) {
    const dtCrowdAgent* n = r.crowd->getAgent(ag->neis[i].idx);
    auto* na = n ? static_cast<NavAgent*>(n->params.userData) : nullptr;
    if (!na || na == a || !na->arrived) continue;   // only agents that are where they meant to be
    float theirs = glm::distance(vec2(n->npos[0], n->npos[2]), vec2(g.x, g.z)), reach = a->radius + na->radius + 0.6f;
    if (theirs < a->radius + na->radius + 0.2f) return true;   // standing on my spot
    if (glm::distance(na->rt->goal, goal) < 3.0 && ag->neis[i].dist <= reach * reach && theirs < mine) return true;   // queued behind them
  }
  return false;
}

void behave(Scene& sc, NavAgent* a, Region& r) {
  NavAgentRt& rt = *a->rt;
  Entity* e = a->entity;
  bool changed = rt.restart || a->mode != rt.mode || (a->mode == NavMode::MoveTo && a->target != rt.lastTarget) ||
                 (a->mode == NavMode::Follow && a->targetEntity != rt.lastTargetEntity) || (a->mode == NavMode::Patrol && a->patrol != rt.lastPatrol);
  if (changed) {   // a new order: start over
    rt.restart = false;
    rt.mode = a->mode;
    rt.lastTarget = a->target;
    rt.lastTargetEntity = a->targetEntity;
    rt.lastPatrol = a->patrol;
    rt.patrol = parsePatrol(a->patrol);
    rt.patrolIdx = 0;
    rt.homeSet = false;
    rt.waitUntil = rt.retryAt = 0;
    rt.replans = 0;
    rt.reach = 0;
    rt.unreachableSent = false;
    rt.hasGoal = false;
    a->arrived = false;
    halt(a, r);
  }
  dvec3 pos = e->pos;
  switch (a->mode) {
    case NavMode::Idle:
      halt(a, r);
      rt.hasGoal = false;
      a->status = "idle";
      break;
    case NavMode::MoveTo:
    case NavMode::Patrol: {
      if (a->mode == NavMode::MoveTo && a->arrived) {
        rt.hasGoal = false;
        break;
      }
      if (a->mode == NavMode::Patrol && rt.patrol.empty()) {
        halt(a, r);
        a->status = "no patrol points (\"x y z; x y z; ...\")";
        break;
      }
      dvec3 goal = a->mode == NavMode::MoveTo ? a->target : rt.patrol[rt.patrolIdx % rt.patrol.size()];
      rt.hasGoal = true;
      rt.goal = goal;
      // there: at the goal, or at its nearest point on the mesh when that is close to it, or queued behind others there
      if (rt.moving && !rt.snapFinal && tileBuilt(r, r.toNav(goal))) request(a, r, goal);   // its tile came in: aim at the real thing
      else if (rt.moving && rt.via && clock_ - rt.requested > (near(r, pos, rt.snapped, 2.0f, a->height) ? 0.5 : 3.0)) request(a, r, goal);   // further on
      bool snapOk = rt.moving && rt.snapFinal && near(r, rt.snapped, goal, a->arrivalDistance + 2.0f, 1e9f);   // the goal was off the mesh (in the air, underground, a wall)
      const char* why = near(r, pos, goal, a->arrivalDistance, a->height)                        ? "arrived"
                        : snapOk && near(r, pos, rt.snapped, a->arrivalDistance, a->height) ? "arrived (at the nearest point on the mesh)"
                                                                                             : nullptr;
      if (!why && rt.moving && glm::distance(pos, rt.snapped) < a->arrivalDistance + 5.0 && stuck(a, r, rt.snapped) && crowded(a, r, rt.snapped))
        why = "arrived (others got there first)";
      if (why) {
        a->status = why;
        halt(a, r);
        a->arrivals++;
        if (a->mode == NavMode::MoveTo) {
          a->arrived = true;
          emit(a, NavEventKind::Arrived);
        } else {
          emit(a, NavEventKind::PatrolPoint);
          rt.patrolIdx = (rt.patrolIdx + 1) % (int)rt.patrol.size();
          rt.waitUntil = clock_ + a->pause;
        }
        rt.replans = 0;
        rt.reach = 0;
        break;
      }
      if (clock_ < rt.waitUntil) {
        a->status = "waiting at a patrol point";
        break;
      }
      if (!rt.moving) {
        if (clock_ >= rt.retryAt && request(a, r, goal))
          a->status = rt.via ? "on its way (more mesh is being built ahead)" : a->mode == NavMode::MoveTo ? "moving to its target" : "patrolling";
        break;
      }
      if (stuck(a, r, rt.snapped)) {
        const dtCrowdAgent* ag = r.crowd->getAgent(rt.idx);
        if (ag->targetState == DT_CROWDAGENT_TARGET_VALID && !ag->partial) {   // a full path: others are in the way, keep at it
          a->status = "blocked by others";
          if (clock_ - rt.requested > 6.0) request(a, r, goal);   // a fresh path now and then
          break;
        }
        rt.bestTime = clock_;   // each step below gets its own two seconds
        if (rt.reach < 200.0f) rt.bestTime += 2.0;   // ... and time for the wider mesh to be built
        // the path ends short of the goal: build the mesh wider round it (a way round may lie outside the tiles built
        // along the straight line), try again; then give up for a while
        if (rt.reach < 200.0f) {
          rt.reach = std::min(200.0f, std::max(rt.reach, config().buildRadius) * 1.6f);
          a->status = strf("looking for a way round (mesh out to %.0f m)", rt.reach);
          request(a, r, goal);
        } else if (rt.replans < 3) {
          rt.replans++;
          request(a, r, goal);
        } else {
          halt(a, r);
          rt.retryAt = clock_ + 15.0;   // the world may change (edits, grids): look again now and then
          rt.replans = 0;
          rt.reach = 0;
          a->status = strf("can't get closer (%.1f m away)", glm::distance(pos, goal));
          if (!rt.unreachableSent) emit(a, NavEventKind::Unreachable);
          rt.unreachableSent = true;
          if (a->mode == NavMode::Patrol) rt.patrolIdx = (rt.patrolIdx + 1) % (int)rt.patrol.size();   // skip that point
        }
      }
      break;
    }
    case NavMode::Follow: {
      Entity* t = sc.get((u32)a->targetEntity);
      if (!t || t == e) {
        halt(a, r);
        rt.hasGoal = false;
        a->status = "nothing to follow (set targetEntity)";
        break;
      }
      dvec3 tp = sc.world(rt.frame).toLocal(sc.world(t).pos);
      rt.hasGoal = true;
      rt.goal = tp;
      float keep = std::max(a->arrivalDistance, a->radius * 2);
      if (near(r, pos, tp, keep, a->height + 1.0f)) {
        halt(a, r);
        if (!a->arrived) {
          a->arrived = true;
          a->arrivals++;
          emit(a, NavEventKind::Arrived);
        }
        a->status = "following (close)";
        break;
      }
      if (a->arrived && near(r, pos, tp, keep + 0.75f, a->height + 1.0f)) break;   // a little slack before setting off again
      a->arrived = false;
      if ((!rt.moving && clock_ >= rt.retryAt) || (rt.moving && clock_ - rt.requested > 0.25 && glm::distance(rt.goal, tp) > 0.5)) request(a, r, tp);
      if (rt.moving) a->status = "following";
      break;
    }
    case NavMode::Wander: {
      if (!rt.homeSet) {
        rt.home = pos;
        rt.homeSet = true;
      }
      rt.hasGoal = false;
      if (rt.moving) {
        if (near(r, pos, rt.goal, std::max(a->arrivalDistance, 0.5f), a->height) || stuck(a, r, rt.goal)) {
          halt(a, r);
          rt.waitUntil = clock_ + a->pause * (0.5 + frand());
          a->status = "wandering (resting)";
        }
        break;
      }
      if (clock_ < rt.waitUntil) break;
      dtPolyRef ref, pr = 0;
      vec3 hq, pt;
      if (!nearestPoly(r, r.toNav(rt.home), vec3(2, 4, 2), ref, hq) && !nearestPoly(r, r.toNav(pos), vec3(2, 4, 2), ref, hq)) break;
      for (int tries = 0; tries < 4; tries++)
        if (dtStatusSucceed(r.query->findRandomPointAroundCircle(ref, glm::value_ptr(hq), a->wanderRadius, &filter(), frand, &pr, glm::value_ptr(pt))) && pr &&
            glm::distance(vec2(pt.x, pt.z), vec2(hq.x, hq.z)) <= a->wanderRadius * 1.15f)
          break;
        else pr = 0;
      if (!pr) {
        rt.waitUntil = clock_ + 0.5;
        break;
      }
      r.crowd->requestMoveTarget(rt.idx, pr, glm::value_ptr(pt));
      rt.moving = true;
      rt.goal = rt.snapped = r.toFrame(pt);
      rt.requested = rt.bestTime = clock_;
      rt.bestDist = 1e30;
      a->status = "wandering";
      break;
    }
  }
}

void draw(Scene& sc, NavAgent* a, Region* r) {
  NavAgentRt& rt = *a->rt;
  Entity* e = a->entity;
  WorldXf fx = sc.world(rt.frame);
  Terrain* t = sc.get(rt.frame) ? sc.get(rt.frame)->get<Terrain>() : nullptr;
  dvec3 up = t && t->rt ? t->rt->upAt(e->pos) : dvec3(0, 1, 0), wup = fx.rot * up;
  // (debug lines are drawn at twice their colour into HDR: dark, saturated colours stay recognisable)
  vec4 col = rt.idx < 0 ? vec4(0.6f, 0.02f, 0.02f, 1)
             : a->mode == NavMode::Wander ? vec4(0.06f, 0.5f, 0.04f, 1)
             : a->mode == NavMode::MoveTo ? (a->arrived ? vec4(0.5f, 0.5f, 0.5f, 1) : vec4(0.6f, 0.2f, 0.01f, 1))
             : a->mode == NavMode::Follow ? vec4(0.5f, 0.03f, 0.45f, 1)
             : a->mode == NavMode::Patrol ? vec4(0.5f, 0.45f, 0.01f, 1)
                                          : vec4(0.2f, 0.2f, 0.2f, 1);
  if (showAgents()) {
    dvec3 feet = fx.toWorld(e->pos + up * 0.05), head = fx.toWorld(e->pos + up * (double)a->height);
    renderer().circle(feet, wup, a->radius, col, 16);
    renderer().circle(head, wup, a->radius * 0.6, col, 12);
    renderer().line(feet, head, col);
    dvec3 fwd = e->rot * dvec3(0, 0, -1);
    dvec3 chest = e->pos + up * (double)(a->height * 0.7f);
    renderer().line(fx.toWorld(chest), fx.toWorld(chest + fwd * (double)(a->radius * 2.0f)), col);
  }
  if (showPaths() && r && rt.idx >= 0 && rt.moving) {
    const dtCrowdAgent* ag = r->crowd->getAgent(rt.idx);
    dvec3 lift = up * 0.2, prev = e->pos + lift;
    for (int i = 0; i < ag->ncorners; i++) {
      dvec3 c = r->toFrame(&ag->cornerVerts[i * 3]) + lift;
      renderer().line(fx.toWorld(prev), fx.toWorld(c), col);
      prev = c;
    }
    dvec3 g = rt.goal + lift;
    renderer().line(fx.toWorld(g - up * 0.2), fx.toWorld(g + up * 1.0), col);
  }
}

}  // namespace

// ---- the frame step (from NavAgent::update) ------------------------------------------------------------------------------
void tick(Scene& sc, double dt) {
  double t0 = nowSeconds();
  bool sim = (sc.playing || simulateInEditor()) && dt > 0;
  if (sim) clock_ += std::min(dt, 0.25);
  for (auto& r : allRegions()) r->agents = 0;
  moving_ = waiting_ = 0;
  std::vector<std::pair<NavAgent*, Region*>> live;
  for (NavAgent* a : agents()) {
    if (!alive(sc, a)) continue;
    NavAgentRt& rt = *a->rt;
    Entity* e = a->entity;
    Entity* pe = sc.get(e->parent);
    u32 frame = pe && pe->get<Terrain>() ? pe->id : 0;
    if (!e->enabled || !frame) {
      leave(a);
      if (!frame) a->status = "not on a terrain: make it a child of a Terrain entity";
      continue;
    }
    if (engine().simulates && !engine().simulates(*e)) {   // another machine walks it: the network moves this copy
      leave(a);
      a->status = "simulated by another machine";
      continue;
    }
    if (animRagdollDown(e->id)) {   // limp: the ragdoll moves the entity (a revive puts it back on the mesh)
      leave(a);
      a->status = "ragdoll";
      continue;
    }
    if (rt.frame != frame) leave(a);
    rt.frame = frame;
    if (rt.idx >= 0 && rt.hasWritten && glm::distance(e->pos, rt.written) > 0.01) leave(a);   // moved by someone else: jump there
    Region* r = regionById(rt.region);
    if (r && (r->frame != frame || r->size != navSizeIndex(a->size, a->radius))) r = nullptr;
    // planets: leaving the region, or heading out of it from well inside -> a region anchored ahead takes over
    if (r && glm::length(e->pos - r->anchor) > r->radius) r = nullptr;
    if (r && r->sphere && rt.hasGoal && glm::length(rt.goal - r->anchor) > r->radius && glm::length(e->pos - r->anchor) > r->radius * 0.6) {
      dvec3 up = glm::normalize(e->pos), d = rt.goal - e->pos;
      d -= up * glm::dot(d, up);
      dvec3 ahead = glm::length(d) > 1e-6 ? e->pos + glm::normalize(d) * (r->radius * 0.5) : e->pos;
      leave(a);
      r = newRegion(frame, glm::normalize(ahead) * glm::length(e->pos), navSizeIndex(a->size, a->radius));
      if (r) KLOG("nav: %s handed to region %d (heading out of the old one)", e->name.c_str(), r->id);
      if (!r) continue;
    }
    if (!r) {
      leave(a);
      r = regionAt(frame, e->pos, true, navSizeIndex(a->size, a->radius));
      if (!r) continue;
    }
    if (rt.region != r->id) leave(a);
    rt.region = r->id;
    if (rt.idx < 0) join(a, *r);
    if (rt.idx < 0) {
      if (a->status.rfind("crowd full", 0) != 0) a->status = "waiting for the navmesh here";
      waiting_++;
      continue;
    }
    r->agents++;
    if (u64 h = paramsHash(*a); h != rt.paramsHash) {
      dtCrowdAgentParams ap = crowdParams(*a);
      r->crowd->updateAgentParameters(rt.idx, &ap);
      rt.paramsHash = h;
    }
    if (sim) behave(sc, a, *r);
    live.push_back({a, r});
  }
  double tc = nowSeconds();
  if (sim)
    for (auto& r : allRegions())
      if (r->agents > 0) r->crowd->update((float)std::min(dt, 0.1), nullptr);
  crowdMs_ = crowdMs_ * 0.9 + (nowSeconds() - tc) * 1000 * 0.1;
  // back onto the entities: feet on the mesh, facing where they walk, upright for the ground they are on
  for (auto& [a, r] : live) {
    NavAgentRt& rt = *a->rt;
    Entity* e = a->entity;
    const dtCrowdAgent* ag = r->crowd->getAgent(rt.idx);
    if (!ag || !ag->active) {
      rt.idx = -1;
      continue;
    }
    // Tiles are built separately, and Recast can keep a sliver of ground on one side of a tile edge that the other
    // side dropped: an edge with no link across, a wall at zero clearance that local avoidance refuses to pass. An
    // agent held still by such a "wall" (wanting to move, nobody near) advances along its own path corridor (always
    // walkable mesh) until it is clear.
    if (sim && rt.moving) {
      float want = std::sqrt(ag->dvel[0] * ag->dvel[0] + ag->dvel[2] * ag->dvel[2]);
      float got = std::sqrt(ag->vel[0] * ag->vel[0] + ag->vel[2] * ag->vel[2]);
      bool crowd = false;
      for (int i = 0; i < ag->nneis && !crowd; i++) {
        const dtCrowdAgent* n = r->crowd->getAgent(ag->neis[i].idx);
        float reach = ag->params.radius + n->params.radius + 0.3f;
        crowd = ag->neis[i].dist < reach * reach;
      }
      rt.wallStuck = want > 0.3f && got < want * 0.15f && !crowd ? rt.wallStuck + dt : 0;
      if (rt.wallStuck > 0.3) {
        dtCrowdAgent* ea = r->crowd->getEditableAgent(rt.idx);
        float step = (float)std::min(dt, 0.1), np[3] = {ea->npos[0] + ea->dvel[0] * step, ea->npos[1], ea->npos[2] + ea->dvel[2] * step};
        if (ea->corridor.movePosition(np, r->query, &filter())) memcpy(ea->npos, ea->corridor.getPos(), sizeof(float) * 3);
      }
    }
    e->pos = r->toFrame(ag->npos);
    rt.written = e->pos;
    rt.hasWritten = true;
    rt.vel = vec3(ag->vel[0], ag->vel[1], ag->vel[2]);
    float sp = glm::length(vec2(rt.vel.x, rt.vel.z));
    moving_ += sp > 0.05f;
    if (sp > 0.05f && dt > 0) {
      Terrain* t = sc.get(rt.frame)->get<Terrain>();
      dvec3 up = t->rt->upAt(e->pos);
      dvec3 fwd = r->rot * dvec3(rt.vel.x, 0, rt.vel.z);
      fwd = fwd - up * glm::dot(fwd, up);
      if (glm::length(fwd) > 1e-6) {
        fwd = glm::normalize(fwd);
        dquat want = glm::normalize(glm::quat_cast(dmat3(glm::normalize(glm::cross(fwd, up)), up, -fwd)));
        e->rot = glm::normalize(glm::slerp(e->rot, want, std::min(1.0, dt * 10.0)));
      }
    }
  }
  if (showAgents() || showPaths())
    for (NavAgent* a : agents())
      if (alive(sc, a) && a->rt->frame && sc.get(a->rt->frame)) draw(sc, a, regionById(a->rt->region));
  drawMesh(sc);
  tickMs_ = tickMs_ * 0.9 + (nowSeconds() - t0) * 1000 * 0.1;
  NavStats& st = stats();
  st.crowdMs = crowdMs_;
  st.tickMs = tickMs_;
  st.agentsMoving = moving_;
  st.agentsWaiting = waiting_;
}

void agentDemands(Scene& sc, std::vector<Demand>& out) {
  float R = config().buildRadius;
  int n = 0;
  for (NavAgent* a : agents()) {
    if (!alive(sc, a) || !a->entity->enabled) continue;
    n++;
    Region* r = regionById(a->rt->region);
    if (!r) continue;
    Demand d{r->id, r->toNav(a->entity->pos), std::max(R, a->rt->reach)};
    if (a->rt->hasGoal) {
      d.hasTarget = true;
      d.target = r->toNav(a->rt->goal);
    }
    out.push_back(d);
    if (a->mode == NavMode::Wander && a->rt->homeSet && a->wanderRadius + 4 > R)
      out.push_back({r->id, r->toNav(a->rt->home), std::min(a->wanderRadius + 4, 150.0f)});
  }
  stats().agents = n;
}

void agentsAutoSize(Config& c) {
  if (!c.autoAgent) return;
  Scene& sc = engine().scene;
  bool any = false;
  float r = 0, h = 0, climb = 1e9f, slope = 1e9f;
  for (NavAgent* a : agents()) {
    if (!alive(sc, a) || navSizeIndex(a->size, a->radius) != 0) continue;   // (the big ones have their own navmeshes)
    any = true;
    r = std::max(r, a->radius);
    h = std::max(h, a->height);
    climb = std::min(climb, a->maxClimb);
    slope = std::min(slope, a->maxSlope);
  }
  if (!any) return;
  c.agentRadius = std::clamp(r, 0.05f, 5.0f);
  c.agentHeight = std::clamp(h, 0.1f, 20.0f);
  c.agentClimb = std::clamp(climb, 0.0f, 5.0f);
  c.agentSlope = std::clamp(slope, 0.0f, 89.0f);
}

void dispatchEvents() {
  Events& ev = events();
  if (ev.pending.empty()) return;
  std::vector<NavEvent> list;
  list.swap(ev.pending);
  std::erase_if(ev.listeners, [](auto& w) { return w.expired(); });
  auto ls = ev.listeners;
  for (auto& e : list)
    for (auto& w : ls)
      if (auto f = w.lock()) (*f)(e);
}

}  // namespace navi

// ---- the component ------------------------------------------------------------------------------------------------------
using namespace navi;

NavAgent::NavAgent() : rt(new NavAgentRt()) { agents().push_back(this); }
NavAgent::~NavAgent() {
  leave(this);
  auto& v = agents();
  v.erase(std::remove(v.begin(), v.end(), this), v.end());
  delete rt;
}
void NavAgent::update(Scene& sc, double dt) {
  static u64 last = ~0ull;   // the first agent each frame steps them all
  if (engine().frame == last) return;
  last = engine().frame;
  tick(sc, dt);
}

void navOnEvent(std::function<void(const NavEvent&)> fn) {
  // the callback is owned by an update hook of the registering module: when that module unloads, the hook and the
  // callback go with it, and the weak pointer kept here expires instead of calling into unloaded code
  auto sp = std::make_shared<std::function<void(const NavEvent&)>>(std::move(fn));
  engine().addUpdateHook([sp](double) {});
  events().listeners.push_back(sp);
}

static NavAgent* agentOf(u32 id) {
  Entity* e = engine().scene.get(id);
  return e ? e->get<NavAgent>() : nullptr;
}
bool navSetTarget(u32 agent, dvec3 p) {
  NavAgent* a = agentOf(agent);
  if (!a) return false;
  a->mode = NavMode::MoveTo;
  a->target = p;
  a->rt->restart = true;
  return true;
}
bool navFollow(u32 agent, u32 target, float distance) {
  NavAgent* a = agentOf(agent);
  if (!a) return false;
  a->mode = NavMode::Follow;
  a->targetEntity = target;
  a->arrivalDistance = distance;
  a->rt->restart = true;
  return true;
}
bool navWander(u32 agent, float radius) {
  NavAgent* a = agentOf(agent);
  if (!a) return false;
  a->mode = NavMode::Wander;
  a->wanderRadius = radius;
  a->rt->restart = true;
  return true;
}
bool navPatrol(u32 agent, const std::vector<dvec3>& pts) {
  NavAgent* a = agentOf(agent);
  if (!a) return false;
  a->mode = NavMode::Patrol;
  a->patrol.clear();
  for (auto& p : pts) a->patrol += strf("%s%.3f %.3f %.3f", a->patrol.empty() ? "" : "; ", p.x, p.y, p.z);
  a->rt->restart = true;
  return true;
}
bool navStop(u32 agent) {
  NavAgent* a = agentOf(agent);
  if (!a) return false;
  a->mode = NavMode::Idle;
  return true;
}

// ---- commands and the panel ---------------------------------------------------------------------------------------------
static json fail(const std::string& m) { return json{{"error", m}}; }
static const Camera& viewCam() {
  Engine& en = engine();
  return en.playing() && !en.players.empty() ? en.players[0].cam : en.editorCam;
}
static u32 viewTerrain() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty() && en.players[0].entity)
    if (u32 f = navFrameOf(en.players[0].entity)) return f;
  u32 f = en.focusPlanet();
  if (f && en.scene.get(f)->get<Terrain>()) return f;
  for (auto& [id, e] : en.scene.entities())
    if (e->get<Terrain>()) return id;
  return 0;
}
// the ground where the view looks (else under the camera), frame-local
static bool viewGround(u32 frame, dvec3& out) {
  Engine& en = engine();
  Entity* fe = en.scene.get(frame);
  Terrain* t = fe ? fe->get<Terrain>() : nullptr;
  if (!t || !t->rt) return false;
  const Camera& cam = viewCam();
  WorldXf fx = en.scene.world(fe);
  dvec3 hit, n;
  u32 ent = 0;
  if (en.raycastWorld(cam.pos, cam.forward(), 3000, hit, n, ent) && navFrameOf(ent) == frame) {
    out = fx.toLocal(hit);
    return true;
  }
  out = t->rt->groundBelow(fx.toLocal(cam.pos));
  return true;
}
static bool isTestAgent(const Entity& e) { return e.get<NavAgent>() && e.name.rfind("Nav test agent", 0) == 0; }

static bool panelFront = false;
static void panel() {
  Scene& sc = engine().scene;
  ImGuiViewport* vp = ImGui::GetMainViewport();   // first use: a floating window at the right, over the inspector
  ImGui::SetWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 470, vp->WorkPos.y + 60), panelFront ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
  ImGui::SetWindowSize(ImVec2(450, 560), panelFront ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
  if (panelFront) ImGui::SetWindowFocus();
  panelFront = false;
  NavStats st = navStats();
  bool anyAgents = false;
  for (NavAgent* a : agents()) anyAgents |= a->entity && sc.get(a->entity->id) == a->entity;
  if (!anyAgents) drawMesh(sc);   // agents draw it otherwise (this panel is drawn before the scene updates)
  ImGui::Text("Regions %d   tiles %d   polygons %d", st.regions, st.tiles, st.polys);
  ImGui::Text("Wanted %d   queued %d   building %d   built %d so far", st.wanted, st.queued, st.building, st.tilesBuilt);
  ImGui::Text("Tile build: last %.0f ms   avg %.0f (terrain %.0f, Recast %.0f)   max %.0f", st.lastBuildMs, st.avgBuildMs, st.avgTerrainMs, st.avgRecastMs, st.maxBuildMs);
  ImGui::Text("Agents %d (%d moving, %d waiting)   crowd %.2f ms   all agents %.2f ms", st.agents, st.agentsMoving, st.agentsWaiting, st.crowdMs, st.tickMs);
  ImGui::Text("Scheduler %.2f ms per frame", st.schedMs);
  ImGui::Text("Terrain chunk cache: %d chunks, %s", st.cacheChunks, fmtBytes((double)st.cacheBytes).c_str());
  ImGui::Separator();
  ImGui::Checkbox("Show navmesh", &showMesh());
  ImGui::SameLine();
  ImGui::Checkbox("Paths", &showPaths());
  ImGui::SameLine();
  ImGui::Checkbox("Agents", &showAgents());
  ImGui::Checkbox("Simulate agents in the editor (not only in Play)", &simulateInEditor());
  if (ImGui::Button("Build round the view")) runCommand("nav.build");
  ImGui::SameLine();
  if (ImGui::Button("Rebuild all")) rebuildAll();
  if (ImGui::Button("Spawn 10 test agents")) runCommand("nav.spawn 10");
  ImGui::SameLine();
  if (ImGui::Button("Send all to view centre")) runCommand("nav.goto");
  ImGui::SameLine();
  if (ImGui::Button("Remove test agents")) runCommand("nav.despawn");

  static Config edit = settingsConfig();
  static bool synced = false;
  if (!synced) edit = settingsConfig(), synced = true;
  bool apply = false;
  auto done = [&] { apply |= ImGui::IsItemDeactivatedAfterEdit(); };
  if (ImGui::CollapsingHeader("Build settings", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SliderFloat("Cell size", &edit.cellSize, 0.1f, 1.0f, "%.2f m"), done();
    ImGui::SliderFloat("Cell height", &edit.cellHeight, 0.05f, 0.5f, "%.2f m"), done();
    ImGui::SliderInt("Tile size", &edit.tileCells, 32, 256, "%d cells"), done();
    ImGui::TextDisabled("  = %.1f m tiles", edit.tileWidth());
    if (ImGui::Checkbox("Agent size from the agents", &edit.autoAgent)) apply = true;
    ImGui::BeginDisabled(edit.autoAgent);
    ImGui::SliderFloat("Agent radius", &edit.agentRadius, 0.1f, 3.0f, "%.2f m"), done();
    ImGui::SliderFloat("Agent height", &edit.agentHeight, 0.3f, 6.0f, "%.2f m"), done();
    ImGui::SliderFloat("Max climb", &edit.agentClimb, 0.0f, 2.0f, "%.2f m"), done();
    ImGui::SliderFloat("Max slope", &edit.agentSlope, 0.0f, 85.0f, "%.0f deg"), done();
    ImGui::EndDisabled();
    const Config& e = config();
    ImGui::TextDisabled("  in effect: radius %.2f, height %.2f, climb %.2f, slope %.0f", e.agentRadius, e.agentHeight, e.agentClimb, e.agentSlope);
    ImGui::SliderFloat("Mesh round each agent", &edit.buildRadius, 8.0f, 200.0f, "%.0f m"), done();
    ImGui::SliderFloat("Planet region radius", &edit.regionRadius, 100.0f, 1000.0f, "%.0f m"), done();
    if (ImGui::Checkbox("Not under the sea", &edit.avoidWater)) apply = true;
    ImGui::SliderInt("Parallel tile builds", &edit.maxJobs, 1, 12), done();
  }
  if (apply) {
    settingsConfig() = edit;
    applySettings();
  }
  if (ImGui::CollapsingHeader("Agents")) {
    int shown = 0;
    for (NavAgent* a : agents()) {
      if (!a->entity || sc.get(a->entity->id) != a->entity || shown++ > 60) continue;
      static const char* modes[] = {"Idle", "MoveTo", "Follow", "Wander", "Patrol"};
      std::string label = strf("%s##nav%u", a->entity->name.c_str(), a->entity->id);
      if (ImGui::Selectable(label.c_str(), editorSelection() == a->entity->id)) editorSelection() = a->entity->id;
      ImGui::SameLine(200);
      ImGui::TextDisabled("%s: %s", modes[(int)a->mode % 5], a->status.c_str());
    }
  }
}

void registerNavComponents() {
  ComponentType t{"NavAgent", "AI", "Walks its entity over the navigation mesh (DetourCrowd: paths, steering, avoidance). "
                  "Make it a child of a Terrain entity; its position is the agent's feet.", {}, [] { return std::make_unique<NavAgent>(); }};
  t.fields = {
      inGroup(enumField(KFIELD(NavAgent, mode, FieldType::Enum), {"Idle", "MoveTo", "Follow", "Wander", "Patrol"}), "Behaviour"),
      inGroup(KFIELD(NavAgent, target, FieldType::DVec3, 0, 0, "MoveTo: where to go (terrain-local)"), "Behaviour"),
      inGroup(KFIELD(NavAgent, targetEntity, FieldType::U64, 0, 0, "Follow: the entity id to follow"), "Behaviour"),
      inGroup(KFIELD(NavAgent, arrivalDistance, FieldType::Float, 0.1f, 10.0f, "close enough (Follow: the distance kept)"), "Behaviour"),
      inGroup(KFIELD(NavAgent, wanderRadius, FieldType::Float, 1.0f, 200.0f, "Wander: how far from where it started"), "Behaviour"),
      inGroup(KFIELD(NavAgent, pause, FieldType::Float, 0.0f, 30.0f, "Wander/Patrol: seconds to wait at each point"), "Behaviour"),
      inGroup(KFIELD(NavAgent, patrol, FieldType::String, 0, 0, "Patrol: \"x y z; x y z; ...\" terrain-local, in a loop"), "Behaviour"),
      inGroup(KFIELD(NavAgent, speed, FieldType::Float, 0.0f, 20.0f, "m/s"), "Movement"),
      inGroup(KFIELD(NavAgent, acceleration, FieldType::Float, 0.5f, 50.0f, "m/s2"), "Movement"),
      inGroup(KFIELD(NavAgent, avoidance, FieldType::Bool, 0, 0, "steer round other agents"), "Movement"),
      inGroup(enumField(KFIELD(NavAgent, size, FieldType::Enum), {"Auto", "Human", "Large", "Vehicle"}), "Size"),
      inGroup(KFIELD(NavAgent, radius, FieldType::Float, 0.1f, 3.0f, "m"), "Size"),
      inGroup(KFIELD(NavAgent, height, FieldType::Float, 0.3f, 6.0f, "m"), "Size"),
      inGroup(KFIELD(NavAgent, maxClimb, FieldType::Float, 0.0f, 2.0f, "step height, m (navmesh build: the lowest of all agents)"), "Size"),
      inGroup(KFIELD(NavAgent, maxSlope, FieldType::Float, 0.0f, 85.0f, "degrees (navmesh build: the lowest of all agents)"), "Size"),
  };
  registerComponentType(t);
  {
    ComponentType l{"NavLink", "AI", "A link agents may take off the navmesh (a jump, a drop, a ladder, a door): from here to `end` (this entity's space).",
                    {}, [] { return std::make_unique<NavLink>(); }};
    l.fields = {enumField(KFIELD(NavLink, kind, FieldType::Enum), {"Jump", "Drop", "Ladder", "Door"}), KFIELD(NavLink, end, FieldType::Vec3, 0, 0, "the far end (local)"),
                KFIELD(NavLink, bidirectional, FieldType::Bool, 0, 0, "both ways"), KFIELD(NavLink, radius, FieldType::Float, 0.1f, 3.0f, "m"),
                KFIELD(NavLink, enabled, FieldType::Bool)};
    registerComponentType(l);
  }
  navi::init();
  editorAddPanel("Navigation", panel);

  registerCommand("nav.build", "nav.build [radius]: build the navmesh round where the view looks (kept 10 min)", [](auto& a) {
    u32 f = viewTerrain();
    dvec3 g;
    if (!f || !viewGround(f, g)) return fail("no terrain in view");
    float r = a.size() > 1 ? std::stof(a[1]) : 48.0f;
    pinArea(f, g, r, 600);
    return json{{"frame", f}, {"center", {g.x, g.y, g.z}}, {"radius", r}};
  });
  registerCommand("nav.panel", "nav.panel: bring the Navigation panel to the front (View menu opens it)", [](auto&) {
    panelFront = true;
    return json("ok");
  });
  registerCommand("nav.debug", "nav.debug on|off|mesh|paths|agents: show the navmesh (and paths, agents)", [](auto& a) {
    std::string w = a.size() > 1 ? a[1] : "on";
    if (w == "on" || w == "off") showMesh() = showPaths() = showAgents() = w == "on";
    else if (w == "mesh") showMesh() = !showMesh();
    else if (w == "paths") showPaths() = !showPaths();
    else if (w == "agents") showAgents() = !showAgents();
    else return fail("nav.debug on|off|mesh|paths|agents");
    return json{{"mesh", showMesh()}, {"paths", showPaths()}, {"agents", showAgents()}};
  });
  registerCommand("nav.sim", "nav.sim on|off: agents move in the editor too (they always do in Play)", [](auto& a) {
    if (a.size() > 1) simulateInEditor() = a[1] == "on" || a[1] == "1";
    return json(simulateInEditor());
  });
  registerCommand("nav.spawn", "nav.spawn <count> [radius]: wandering test agents round where the view looks", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    int n = a.size() > 1 ? std::clamp(std::stoi(a[1]), 1, 500) : 10;
    float rad = a.size() > 2 ? std::stof(a[2]) : 10.0f;
    u32 f = viewTerrain();
    dvec3 c;
    if (!f || !viewGround(f, c)) return fail("no terrain in view");
    Terrain* t = sc.get(f)->get<Terrain>();
    dvec3 up = t->rt->upAt(c), ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), az = glm::cross(ax, up);
    if (!en.playing()) editorPushUndo("nav.spawn");
    Rng rng(hash64((u64)(nowSeconds() * 1000)));
    int made = 0, k = 0;
    for (auto& [id, e] : sc.entities()) k += isTestAgent(*e);
    for (int i = 0; i < n; i++)
      for (int tries = 0; tries < 10; tries++) {
        double ang = rng.uniform() * TAU, d = std::sqrt(rng.uniform()) * rad;
        dvec3 g = t->rt->groundBelow(c + (ax * std::cos(ang) + az * std::sin(ang)) * d + up * 2.0);
        if (t->p.ocean && t->rt->gen().altitude(g) < t->p.seaLevel + 0.2) continue;   // not in the sea
        Entity* e = sc.create(strf("Nav test agent %d", ++k), f);
        e->pos = g;
        NavAgent* na = sc.add<NavAgent>(e);
        na->mode = NavMode::Wander;
        na->wanderRadius = std::max(10.0f, rad);
        made++;
        break;
      }
    return json{{"spawned", made}, {"frame", f}, {"center", {c.x, c.y, c.z}}};
  });
  registerCommand("nav.despawn", "nav.despawn: remove the agents nav.spawn made", [](auto&) {
    Scene& sc = engine().scene;
    std::vector<u32> ids;
    for (auto& [id, e] : sc.entities())
      if (isTestAgent(*e)) ids.push_back(id);
    if (!ids.empty() && !engine().playing()) editorPushUndo("nav.despawn");
    for (u32 id : ids) sc.destroy(id);
    return json{{"removed", ids.size()}};
  });
  registerCommand("nav.goto", "nav.goto [x y z]: send every agent to a world point (default: where the view looks)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    dvec3 w;
    if (a.size() >= 4) w = dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3]));
    else {
      u32 f = viewTerrain();
      dvec3 g;
      if (!f || !viewGround(f, g)) return fail("no terrain in view");
      w = sc.world(f).toWorld(g);
    }
    // a formation (sunflower spiral) round the point, nearest agents to the middle: they can't all stand on it
    std::vector<std::pair<double, NavAgent*>> list;
    for (NavAgent* ag : agents())
      if (ag->entity && sc.get(ag->entity->id) == ag->entity && ag->entity->parent)
        list.push_back({glm::distance(sc.world(ag->entity).pos, w), ag});
    std::sort(list.begin(), list.end(), [](auto& x, auto& y) { return x.first < y.first; });
    for (size_t i = 0; i < list.size(); i++) {
      NavAgent* ag = list[i].second;
      WorldXf fx = sc.world(ag->entity->parent);
      dvec3 c = fx.toLocal(w);
      Terrain* t = sc.get(ag->entity->parent)->get<Terrain>();
      dvec3 up = t && t->rt ? t->rt->upAt(c) : dvec3(0, 1, 0);
      dvec3 ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), az = glm::cross(ax, up);
      double sp = (ag->radius * 2 + 0.35) * std::sqrt((double)i), ang = i * 2.39996;
      dvec3 p = c + (ax * std::cos(ang) + az * std::sin(ang)) * sp, q;
      // the spot, slid over the mesh from the middle (stops at edges: every spot can be reached from the middle)
      if (i > 0 && navMoveAlong(ag->entity->parent, c, p, q)) p = q;
      else if (i > 0 && t && t->rt) p = t->rt->groundBelow(p);
      navSetTarget(ag->entity->id, p);
    }
    return json{{"agents", list.size()}, {"target", {w.x, w.y, w.z}}};
  });
  registerCommand("nav.path", "nav.path x y z x y z: a path between two world points on the terrain in view", [](auto& a) {
    if (a.size() < 7) return fail("nav.path x1 y1 z1 x2 y2 z2");
    Scene& sc = engine().scene;
    u32 f = viewTerrain();
    if (!f) return fail("no terrain");
    WorldXf fx = sc.world(f);
    dvec3 p0 = fx.toLocal(dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3])));
    dvec3 p1 = fx.toLocal(dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6])));
    std::vector<dvec3> pts;
    bool partial = false;
    if (!navFindPath(f, p0, p1, pts, &partial)) return fail("no path (yet: the tiles there are being built, try again)");
    json j = json::array();
    double len = 0;
    for (size_t i = 0; i < pts.size(); i++) {
      dvec3 w = fx.toWorld(pts[i]);
      j.push_back({w.x, w.y, w.z});
      if (i) len += glm::distance(pts[i], pts[i - 1]);
    }
    return json{{"points", j}, {"length", len}, {"partial", partial}};
  });
  registerCommand("nav.agent", "nav.agent <entity>: an agent's crowd state, path corridor and the links of its polygon (debugging)", [](auto& a) {
    NavAgent* ag = a.size() > 1 ? agentOf((u32)std::stoul(a[1])) : nullptr;
    if (!ag) return fail("nav.agent <entity id>");
    Region* r = regionById(ag->rt->region);
    json j{{"status", ag->status}, {"region", ag->rt->region}, {"slot", ag->rt->idx}};
    if (r) {
      vec3 q = r->toNav(ag->entity->pos);
      j["navPos"] = {q.x, q.y, q.z};
      j["regionAnchor"] = {r->anchor.x, r->anchor.y, r->anchor.z};
      json tl = json::array();
      for (auto& [k, t] : r->tiles)
        if (t.ref) tl.push_back({t.tx, t.tz, t.polys});
      j["tiles"] = tl;
      const dtNavMesh* m = r->mesh;
      for (int i = 0; i < m->getMaxTiles() && !j.contains("tileBounds"); i++)
        if (const dtMeshTile* t = m->getTile(i); t && t->header)
          j["tileBounds"] = {t->header->x, t->header->y, t->header->bmin[0], t->header->bmin[1], t->header->bmin[2], t->header->bmax[0], t->header->bmax[1], t->header->bmax[2]};
    }
    if (!r || ag->rt->idx < 0) return j;
    const dtCrowdAgent* ca = r->crowd->getAgent(ag->rt->idx);
    const dtNavMesh* m = r->mesh;
    auto polyJ = [&](dtPolyRef ref) {
      const dtMeshTile* t = nullptr;
      const dtPoly* p = nullptr;
      json pj{{"ref", std::to_string(ref)}};
      if (dtStatusFailed(m->getTileAndPolyByRef(ref, &t, &p))) return pj;
      pj["tile"] = {t->header->x, t->header->y};
      json links = json::array();
      for (unsigned int k = p->firstLink; k != DT_NULL_LINK; k = t->links[k].next) {
        const dtLink& l = t->links[k];
        links.push_back({{"to", std::to_string(l.ref)}, {"edge", l.edge}, {"side", l.side}, {"bmin", l.bmin}, {"bmax", l.bmax}});
      }
      pj["links"] = links;
      json vs = json::array();
      for (int k = 0; k < p->vertCount; k++) {
        const float* v = &t->verts[p->verts[k] * 3];
        dvec3 f = r->toFrame(v);
        vs.push_back({std::round(f.x * 100) / 100, std::round(f.y * 100) / 100, std::round(f.z * 100) / 100});
      }
      pj["verts"] = vs;
      return pj;
    };
    json path = json::array();
    for (int k = 0; k < ca->corridor.getPathCount() && k < 8; k++) path.push_back(polyJ(ca->corridor.getPath()[k]));
    json corners = json::array();
    for (int k = 0; k < ca->ncorners; k++) {
      dvec3 f = r->toFrame(&ca->cornerVerts[k * 3]);
      corners.push_back({{"pos", {f.x, f.y, f.z}}, {"flags", ca->cornerFlags[k]}, {"poly", std::to_string(ca->cornerPolys[k])}});
    }
    dvec3 np = r->toFrame(ca->npos);
    j["npos"] = {np.x, np.y, np.z};
    j["vel"] = {ca->vel[0], ca->vel[1], ca->vel[2]};
    j["dvel"] = {ca->dvel[0], ca->dvel[1], ca->dvel[2]};
    j["nvel"] = {ca->nvel[0], ca->nvel[1], ca->nvel[2]};
    j["state"] = ca->state;
    j["targetState"] = ca->targetState;
    j["partial"] = ca->partial;
    j["corridorLength"] = ca->corridor.getPathCount();
    j["path"] = path;
    j["corners"] = corners;
    j["neighbours"] = ca->nneis;
    return j;
  });
  registerCommand("nav.query", "nav.query ray x y z x y z | closest x y z [r] | random x y z r: navmesh queries (world points, terrain in view)", [](auto& a) {
    Scene& sc = engine().scene;
    u32 f = viewTerrain();
    if (!f || a.size() < 5) return fail("nav.query ray x y z x y z | closest x y z [r] | random x y z r");
    WorldXf fx = sc.world(f);
    auto P = [&](size_t i) { return fx.toLocal(dvec3(std::stod(a[i]), std::stod(a[i + 1]), std::stod(a[i + 2]))); };
    auto J = [&](dvec3 p) { dvec3 w = fx.toWorld(p); return json::array({w.x, w.y, w.z}); };
    dvec3 out;
    if (a[1] == "ray" && a.size() >= 8) {
      bool blocked = navRaycast(f, P(2), P(5), &out);
      return json{{"blocked", blocked}, {"hit", J(out)}};
    }
    if (a[1] == "closest") {
      bool ok = navClosestPoint(f, P(2), out, a.size() > 5 ? std::stof(a[5]) : 4.0f);
      return ok ? json{{"point", J(out)}} : fail("no navmesh near (yet)");
    }
    if (a[1] == "random" && a.size() >= 6) {
      bool ok = navRandomPoint(f, P(2), std::stof(a[5]), out);
      return ok ? json{{"point", J(out)}} : fail("no navmesh there (yet)");
    }
    return fail("nav.query ray|closest|random ...");
  });
  registerCommand("nav.rebuild", "nav.rebuild: drop every navmesh and build again", [](auto&) {
    rebuildAll();
    return json("rebuilding");
  });
  // scenarios with numbers: `nav.test setup` builds them ahead of player 1 (flat worlds), `nav.test run` measures
  // (after the tiles are in), `nav.test door` shuts the door, `nav.test grid` runs A* on a maze and a tilemap
  registerCommand("nav.test", "nav.test setup|run|door|agents|grid: navigation scenarios (links, agent sizes, a door, grid A*) with numbers", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    static u32 frame = 0, doorId = 0;
    static dvec3 base(0);
    std::string what = a.size() > 1 ? a[1] : "run";
    auto P = [&](double x, double y, double z) { return base + dvec3(x, y, z); };
    auto pathLen = [](const std::vector<dvec3>& p) {
      double l = 0;
      for (size_t i = 1; i < p.size(); i++) l += glm::distance(p[i], p[i - 1]);
      return l;
    };
    auto hops = [](const std::vector<dvec3>& p) {   // vertical hops in the straight path: links taken
      int n = 0;
      for (size_t i = 1; i < p.size(); i++) {
        dvec3 d = p[i] - p[i - 1];
        if (std::abs(d.y) > 0.6 && std::abs(d.y) > glm::length(dvec2(d.x, d.z)) * 0.5) n++;
      }
      return n;
    };
    if (what == "grid") {
      // a 40 x 40 maze of walls with one way through; then the same on a Tilemap entity
      auto wall = [](ivec2 c) { return (c.x == 10 && c.y != 35) || (c.x == 20 && c.y != 3) || (c.x == 30 && c.y != 20); };
      std::vector<ivec2> out;
      double t0 = nowSeconds();
      bool ok = navGridPath({0, 0}, {39, 0}, [&](ivec2 c) { return c.x >= 0 && c.y >= 0 && c.x < 40 && c.y < 40 && !wall(c); }, out);
      double ms = (nowSeconds() - t0) * 1000;
      Entity* te = sc.create("Nav test tilemap", 0);
      Tilemap* tm = sc.add<Tilemap>(te);
      for (int y = -5; y <= 5; y++) tm->set(5, y, 1);   // a wall with no gap: the way is round its ends
      std::vector<ivec2> tp;
      bool tok = navTilemapPath(te->id, {0, 0}, {10, 0}, tp);
      bool crosses = false;
      for (auto& c : tp) crosses |= c.x == 5 && c.y >= -5 && c.y <= 5;
      sc.destroy(te->id);
      return json{{"maze", {{"found", ok}, {"cells", out.size()}, {"ms", ms}}}, {"tilemap", {{"found", tok}, {"cells", tp.size()}, {"crossesWall", crosses}}}};
    }
    if (what == "setup") {
      Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
      if (!pe) return json{{"error", "play first"}};
      frame = navFrameOf(pe->id);
      Entity* fe = sc.get(frame);
      Terrain* t = fe ? fe->get<Terrain>() : nullptr;
      if (!t || t->p.shape != TerrainShape::Plane) return json{{"error", "a flat world (sandbox)"}};
      dvec3 g = t->rt->groundBelow(pe->pos + dvec3(40, 50, 0));
      for (int i = 0; i < 64 && t->p.ocean && g.y < t->p.seaLevel + 2; i++)   // dry land (under the sea nothing is walkable)
        g = t->rt->groundBelow(pe->pos + dvec3(std::cos(i * 2.4) * (40 + i * 15), 50, std::sin(i * 2.4) * (40 + i * 15)));
      base = g + dvec3(0, 6, 0);   // (a platform clear of the ground's bumps)
      auto box = [&](const char* name, dvec3 c, vec3 half, Motion m = Motion::Static) {
        Entity* e = sc.create(name, frame);
        e->pos = c;
        RigidBody* rb = sc.add<RigidBody>(e);
        rb->shape = PropShape::Box;
        rb->size = half;
        rb->motion = m;
        return e;
      };
      // a floor so the ground's bumps don't matter, 40 x 40 m
      box("NT floor", P(0, 0.25, 0), vec3(20, 0.25f, 20));
      // a 1 m block (jump up / drop down: links found at its ledges) and a 3 m tower with a ladder on its west side
      box("NT block", P(-10, 1.0, -10), vec3(2.5f, 0.5f, 2.5f));
      box("NT tower", P(10, 2.0, -10), vec3(2.5f, 1.5f, 2.5f));
      Entity* lad = sc.create("NT ladder", frame);
      lad->pos = P(7.4, 2.0, -10);
      lad->rot = glm::angleAxis(-PI / 2, dvec3(0, 1, 0));   // its face (+Z) to the west
      sc.add<Ladder>(lad)->size = vec3(0.3f, 1.5f, 0.05f);
      // a wall across z = 8 with a 1.6 m gap at x = 0 (a person fits, a big creature doesn't), open at its far ends
      box("NT wall W", P(-8.8, 1.5, 8), vec3(8, 1, 0.3f));
      box("NT wall E", P(8.8, 1.5, 8), vec3(8, 1, 0.3f));
      // a wall across z = 14 with a door (kinematic) beside its opening at x = 0
      box("NT wall2 W", P(-10.75, 1.5, 14), vec3(9.25f, 1, 0.3f));
      box("NT wall2 E", P(7.75, 1.5, 14), vec3(6.25f, 1, 0.3f));   // (open from x 14 to the edge: the long way round)
      doorId = box("NT door", P(3.0, 1.5, 15), vec3(1.0f, 1, 0.2f), Motion::Kinematic)->id;
      navRequestArea(frame, base, 30, 120, NavSize::Human);
      navRequestArea(frame, base, 30, 120, NavSize::Large);
      return json{{"base", {base.x, base.y, base.z}}};
    }
    if (!frame) return json{{"error", "nav.test setup first"}};
    if (what == "door") {   // shut it
      if (Entity* d = sc.get(doorId)) d->pos = P(0, 1.5, 14);
      return json("shut");
    }
    if (what == "agents") {   // a person to the tower's top (ladder), another onto the block (jump), a big one through the wall
      auto agent = [&](const char* name, dvec3 from, dvec3 to, float r) {
        Entity* e = sc.create(name, frame);
        e->pos = from;
        NavAgent* na = sc.add<NavAgent>(e);
        na->radius = r;
        na->height = r > 1 ? 2.6f : 1.8f;
        na->mode = NavMode::MoveTo;
        na->target = to;
        return e->id;
      };
      json r;
      r["ladder"] = agent("NT climber", P(0, 0.5, -10), P(10, 3.5, -10), 0.4f);
      r["jump"] = agent("NT jumper", P(-16, 0.5, -10), P(-10, 1.5, -10), 0.4f);
      r["big"] = agent("NT big", P(0, 0.5, 2), P(0, 0.5, 11), 1.1f);
      r["door"] = agent("NT walker", P(0, 0.5, 11), P(0, 0.5, 18), 0.4f);
      return r;
    }
    json r;
    std::vector<dvec3> path;
    bool part = false;
    bool ok = navFindPath(frame, P(-16, 0.5, -10), P(-10, 1.5, -10), path, &part);
    r["jumpOntoBlock"] = {{"found", ok && !part}, {"length", pathLen(path)}, {"hops", hops(path)}};
    ok = navFindPath(frame, P(-10, 1.5, -10), P(-16, 0.5, -10), path, &part);
    r["dropOffBlock"] = {{"found", ok && !part}, {"length", pathLen(path)}, {"hops", hops(path)}};
    ok = navFindPath(frame, P(10, 3.5, -10), P(16, 0.5, -10), path, &part);
    r["dropOffTower"] = {{"found", ok && !part}, {"length", pathLen(path)}, {"hops", hops(path)}};
    ok = navFindPath(frame, P(0, 0.5, -10), P(10, 3.5, -10), path, &part);
    r["ladderToTower"] = {{"found", ok && !part}, {"length", pathLen(path)}, {"hops", hops(path)}};
    ok = navFindPath(frame, P(0, 0.5, 2), P(0, 0.5, 11), path, &part, NavSize::Human);
    r["gapHuman"] = {{"found", ok && !part}, {"length", pathLen(path)}};
    ok = navFindPath(frame, P(0, 0.5, 2), P(0, 0.5, 11), path, &part, NavSize::Large);
    r["gapLarge"] = {{"found", ok && !part}, {"length", pathLen(path)}};
    ok = navFindPath(frame, P(0, 0.5, 11), P(0, 0.5, 18), path, &part);
    r["throughDoorway"] = {{"found", ok && !part}, {"length", pathLen(path)}};
    if (a.size() > 2 && a[2] == "verbose") {   // diagnostics: where the ends snap onto the mesh, links baked into the tiles
      json snaps = json::object();
      auto snap = [&](const char* n, dvec3 p) {
        dvec3 q;
        snaps[n] = navClosestPoint(frame, p, q, 2.0f) ? json::array({q.x - base.x, q.y - base.y, q.z - base.z}) : json(nullptr);
      };
      snap("blockTop", P(-10, 1.5, -10)), snap("towerTop", P(10, 3.5, -10)), snap("floorW", P(-16, 0.5, -10)), snap("gapSouth", P(0, 0.5, 2)), snap("gapNorth", P(0, 0.5, 11));
      r["snaps"] = snaps;
      std::string map;   // the platform from above, every 2 m: '#' on it, '.' only the ground below, ' ' nothing
      for (int z = -19; z <= 19; z += 2) {
        for (int x = -19; x <= 19; x += 2) {
          dvec3 q;
          map += navClosestPoint(frame, P(x, 0.5, z), q, 1.0f) ? (std::abs(q.y - base.y - 0.5) < 0.3 || std::abs(q.y - base.y - 1.5) < 0.3 || std::abs(q.y - base.y - 3.5) < 0.3 ? '#' : '.') : ' ';
        }
        map += "|";
      }
      r["map"] = map;
      int links[3] = {0, 0, 0};
      for (auto& rg : allRegions()) {
        const dtNavMesh* m = rg->mesh;
        for (int i = 0; i < m->getMaxTiles(); i++)
          if (const dtMeshTile* tl = m->getTile(i); tl && tl->header) {
            links[std::clamp(rg->size, 0, 2)] += tl->header->offMeshConCount;
            if (rg->size == 0)
              for (int k = 0; k < tl->header->offMeshConCount; k++) {
                const dtOffMeshConnection& c = tl->offMeshCons[k];
                dvec3 a = rg->toFrame(&c.pos[0]) - base, b = rg->toFrame(&c.pos[3]) - base;
                r["linkList"].push_back(strf("%u: %.1f %.1f %.1f -> %.1f %.1f %.1f", c.userId, a.x, a.y, a.z, b.x, b.y, b.z));
              }
          }
      }
      r["linksHumanLargeVehicle"] = {links[0], links[1], links[2]};
    }
    {
      int links[3] = {0, 0, 0};
      for (auto& rg : allRegions())
        for (int i = 0; i < rg->mesh->getMaxTiles(); i++)
          if (const dtMeshTile* tl = static_cast<const dtNavMesh*>(rg->mesh)->getTile(i); tl && tl->header) links[std::clamp(rg->size, 0, 2)] += tl->header->offMeshConCount;
      r["linksHumanLargeVehicle"] = {links[0], links[1], links[2]};
    }
    json ag = json::object();
    for (auto& [id, e] : sc.entities())
      if (NavAgent* na = e->get<NavAgent>(); na && e->name.rfind("NT ", 0) == 0)
        ag[e->name] = {{"arrived", na->arrived}, {"pos", {e->pos.x - base.x, e->pos.y - base.y, e->pos.z - base.z}}, {"status", na->status}};
    r["agents"] = ag;
    return r;
  });
  registerCommand("nav.stats", "nav.stats: navmesh and agent numbers", [](auto& a) {
    NavStats s = navStats();
    Scene& sc = engine().scene;
    int arrived = 0;
    json list = json::array();
    for (NavAgent* ag : agents()) {
      if (!ag->entity || sc.get(ag->entity->id) != ag->entity) continue;
      arrived += ag->arrived;
      if (a.size() > 1 && a[1] == "agents") {
        dvec3 p = ag->entity->pos;
        json aj{{"id", ag->entity->id}, {"name", ag->entity->name}, {"mode", (int)ag->mode}, {"status", ag->status}, {"arrived", ag->arrived},
                {"pos", {p.x, p.y, p.z}}, {"region", ag->rt->region}, {"slot", ag->rt->idx}};
        if (Region* r = regionById(ag->rt->region); r && ag->rt->idx >= 0) {
          const dtCrowdAgent* ca = r->crowd->getAgent(ag->rt->idx);
          aj["crowd"] = {{"state", ca->state}, {"target", ca->targetState}, {"partial", ca->partial}, {"corners", ca->ncorners},
                         {"speed", std::sqrt(ca->vel[0] * ca->vel[0] + ca->vel[2] * ca->vel[2])}, {"replans", ag->rt->replans}};
        }
        list.push_back(aj);
      }
    }
    const Config& c = config();
    json j{{"regions", s.regions}, {"tiles", s.tiles}, {"polys", s.polys}, {"wanted", s.wanted}, {"queued", s.queued}, {"building", s.building},
           {"tilesBuilt", s.tilesBuilt}, {"lastBuildMs", s.lastBuildMs}, {"lastRecastMs", s.lastRecastMs}, {"avgBuildMs", s.avgBuildMs}, {"avgTerrainMs", s.avgTerrainMs}, {"avgRecastMs", s.avgRecastMs}, {"lastChunks", s.lastChunks}, {"lastMeshed", s.lastMeshed},
           {"maxBuildMs", s.maxBuildMs}, {"agents", s.agents}, {"moving", s.agentsMoving}, {"waiting", s.agentsWaiting}, {"arrived", arrived},
           {"crowdMs", s.crowdMs}, {"agentsMs", s.tickMs}, {"schedMs", s.schedMs}, {"cacheChunks", s.cacheChunks}, {"cacheBytes", s.cacheBytes},
           {"config", c.toJson()}};
    if (!list.empty()) j["list"] = list;
    return j;
  });
}

}  // namespace kosmos
