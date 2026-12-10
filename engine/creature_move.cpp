// creature_move.cpp: (polishA) CreatureMover: see creature_move.h.
#include "creature_move.h"

#include <algorithm>
#include <map>
#include <tuple>

#include "anim.h"
#include "anim_internal.h"
#include "app.h"
#include "assets.h"
#include "graphics.h"

namespace kosmos {

namespace {

// gravity's up at the entity: from its planet's centre, else its frame's +Y
dvec3 gravityUp(const Scene& sc, const Entity& e, const WorldXf& xf) {
  u32 planet = sc.bodyOf(e.id);
  if (planet && planet != e.id) {
    dvec3 d = xf.pos - sc.world(planet).pos;
    if (glm::length2(d) > 1e-6) return glm::normalize(d);
  }
  u32 frame = animFrameOf(sc, e);
  return frame ? glm::normalize(sc.world(frame).rot * dvec3(0, 1, 0)) : dvec3(0, 1, 0);
}
dvec3 flatten(dvec3 v, dvec3 n) { return v - n * glm::dot(v, n); }
dvec3 safeNorm(dvec3 v, dvec3 fallback) {
  double l = glm::length(v);
  return l > 1e-9 ? v / l : fallback;
}
// turn a toward b by at most maxAngle radians (unit vectors); returns the rotation used
dquat turnToward(dvec3& a, dvec3 b, double maxAngle) {
  double c = std::clamp(glm::dot(a, b), -1.0, 1.0), ang = std::acos(c);
  if (ang < 1e-6) return dquat(1, 0, 0, 0);
  dvec3 ax = glm::cross(a, b);
  if (glm::length2(ax) < 1e-12) ax = std::abs(a.x) < 0.9 ? glm::cross(a, dvec3(1, 0, 0)) : glm::cross(a, dvec3(0, 1, 0));
  dquat q = glm::angleAxis(std::min(ang, maxAngle), glm::normalize(ax));
  a = glm::normalize(q * a);
  return q;
}
float sizeOf(const Entity& e, const CreatureMover& cm) {
  if (cm.size > 0) return cm.size;
  const MeshRenderer* mr = e.get<MeshRenderer>();
  if (!mr || !mr->ref || !mr->ref->ready()) return 1.0f;
  vec3 d = (mr->ref->bmax - mr->ref->bmin) * glm::abs(e.scale);
  return std::max({d.x, d.z, 0.2f});
}
bool hasClip(const Entity& e, const std::string& c) {
  const MeshRenderer* mr = e.get<MeshRenderer>();
  if (!mr || !mr->ref || !mr->ref->ready() || c.empty()) return false;
  for (auto& k : mr->ref->clips)
    if (k.name == c) return true;
  return false;
}

// a walk/run clip's own ground speed (model units/s): how fast its feet travel backward while they are down (lowest
// fifth of their swing), median over the feet; 0 if it cannot tell (no feet, feet that never lift, root motion clips)
float clipGroundSpeed(const Model& m, const std::string& name, bool minusZ) {
  static std::map<std::tuple<const Model*, u64, std::string>, float> cache;
  auto key = std::make_tuple(&m, m.version, name);
  if (auto it = cache.find(key); it != cache.end()) return it->second;
  float result = 0;
  const AnimClip* clip = nullptr;
  for (auto& c : m.clips)
    if (c.name == name) clip = &c;
  std::vector<int> feet;
  float lo = 1e30f, hi = -1e30f;
  for (size_t i = 0; i < m.nodes.size(); i++) lo = std::min(lo, m.nodes[i].global[3].y), hi = std::max(hi, m.nodes[i].global[3].y);
  for (size_t i = 0; i < m.nodes.size(); i++) {
    std::string l = m.nodes[i].name;
    for (auto& ch : l) ch = (char)std::tolower((unsigned char)ch);
    bool footy = l.find("foot") != std::string::npos || l.find("paw") != std::string::npos || l.find("hoof") != std::string::npos ||
                 l.find("ankle") != std::string::npos;
    if (footy && m.nodes[i].global[3].y - lo < 0.3f * (hi - lo)) feet.push_back((int)i);
  }
  if (clip && clip->duration > 0 && !feet.empty()) {
    const int N = 48;
    std::vector<std::vector<vec3>> P(feet.size(), std::vector<vec3>(N));
    Pose p;
    std::vector<mat4> nodes, joints;
    for (int k = 0; k < N; k++) {
      restPose(m, p);
      sampleClip(*clip, clip->duration * k / N, p);
      poseMatrices(m, p, nodes, joints);
      for (size_t f = 0; f < feet.size(); f++) P[f][k] = vec3(nodes[feet[f]][3]);
    }
    std::vector<float> speeds;
    float dt = clip->duration / N, sgn = minusZ ? -1.0f : 1.0f;
    for (auto& tr : P) {
      float y0 = 1e30f, y1 = -1e30f;
      for (auto& q : tr) y0 = std::min(y0, q.y), y1 = std::max(y1, q.y);
      if (y1 - y0 < 1e-3f) continue;
      float thr = y0 + 0.2f * (y1 - y0), back = 0, time = 0;
      for (int k = 0; k < N; k++) {
        const vec3 &a = tr[k], &b = tr[(k + 1) % N];
        if (a.y <= thr && b.y <= thr) back += -(b.z - a.z) * sgn, time += dt;
      }
      if (time > 0 && back > 0) speeds.push_back(back / time);
    }
    if (!speeds.empty()) {
      std::sort(speeds.begin(), speeds.end());
      result = speeds[speeds.size() / 2];
    }
  }
  return cache[key] = result;
}

void step(Scene& sc, Entity& e, CreatureMover& cm, double dt) {
  WorldXf xf = sc.world(&e);
  dvec3 G = gravityUp(sc, e, xf);
  dvec3 zAxis = xf.rot * dvec3(0, 0, cm.forwardMinusZ ? -1 : 1);
  if (glm::length2(cm.up) < 0.5) cm.up = cm.crawl ? glm::normalize(xf.rot * dvec3(0, 1, 0)) : G;
  if (glm::length2(cm.fwd) < 0.5) cm.fwd = zAxis;
  dvec3 U = glm::normalize(cm.up);
  dvec3 F = safeNorm(flatten(cm.fwd, U), safeNorm(flatten(zAxis, U), glm::cross(U, dvec3(1, 0, 0))));
  u32 frame = animFrameOf(sc, e);
  const double size = sizeOf(e, cm), probe = std::max(size * 0.5, 0.3);
  // steering: the way to the target, flattened onto the surface it is on
  double want = 0;
  if (cm.going) {
    dvec3 tgt = cm.target;
    if (cm.follow) {
      if (Entity* f = sc.get(cm.follow)) tgt = sc.world(f).pos;
      else cm.going = false;
    }
    dvec3 D = tgt - xf.pos;
    dvec3 Dp = flatten(D, U);
    if (glm::length(D) < cm.arrive) cm.going = false;
    else {
      // (the target straight through the surface it is on, the other side of a slab: keep going, an edge comes)
      bool through = glm::length(Dp) < 0.05 * glm::length(D);
      if (!through) turnToward(F, glm::normalize(Dp), glm::radians((double)cm.turnRate) * dt);
      // slow down while turning hard (it turns before it runs off)
      double align = !through ? glm::dot(F, glm::normalize(Dp)) : 1.0;
      want = (cm.running ? cm.runSpeed : cm.speed) * std::clamp(0.25 + 0.75 * align, 0.15, 1.0);
    }
  }
  dvec3 pos = xf.pos + F * (want * dt);
  // the surface
  dvec3 newUp = U, hit, n;
  bool found = false;
  if (cm.crawl) {
    if (want > 0 && animGroundRay(sc, frame, pos + U * (probe * 0.4), F, probe * 0.9 + want * dt, hit, n, true) && glm::dot(n, U) < 0.7) {
      newUp = glm::normalize(n), found = true;   // a wall ahead (an inside corner): climb it
    } else if (animGroundRay(sc, frame, pos + U * probe, -U, probe * 2.2, hit, n, true)) {
      newUp = glm::normalize(n), found = true;
    } else if (animGroundRay(sc, frame, pos - U * (probe * 0.6) + F * (probe * 0.2), -F, probe * 1.6, hit, n, true)) {
      newUp = glm::normalize(n), found = true;   // past an outside edge: the face round the corner
    }
    if (found) {
      // turn the body (quickly at corners, its heading with it) and stick to the surface under it
      dquat q = turnToward(U, newUp, std::max(glm::radians(240.0) * dt, 0.0));
      F = safeNorm(flatten(q * F, U), F);
      if (animGroundRay(sc, frame, pos + U * probe, -U, probe * 2.4, hit, n, true)) pos = hit + U * (double)cm.height;
      cm.fallSpeed = 0;
    }
  } else {
    // four probes under the body: the plane it stands on (the slope it leans with)
    dvec3 R = glm::normalize(glm::cross(F, G));
    double fr = size * 0.35, sd = size * 0.2;
    dvec3 pts[4] = {pos + F * fr, pos - F * fr, pos + R * sd, pos - R * sd}, hp[4];
    bool ok[4];
    for (int i = 0; i < 4; i++) ok[i] = animGroundRay(sc, frame, pts[i] + G * (probe * 2), -G, probe * 5, hp[i], n, true);
    if (animGroundRay(sc, frame, pos + G * (probe * 2), -G, probe * 5, hit, n, true)) {
      found = true;
      pos = hit + G * (double)cm.height;
      dvec3 plane = G;
      if (ok[0] && ok[1] && ok[2] && ok[3]) plane = safeNorm(glm::cross(hp[2] - hp[3], hp[0] - hp[1]), G);
      else plane = glm::normalize(n);
      if (glm::dot(plane, G) < 0) plane = -plane;
      newUp = safeNorm(glm::mix(G, plane, (double)std::clamp(cm.align, 0.0f, 1.0f)), G);
      turnToward(U, newUp, glm::radians(180.0) * dt);
      F = safeNorm(flatten(F, U), F);
      cm.fallSpeed = 0;
    }
  }
  if (!found) {   // nothing under it: it falls, turning upright
    cm.fallSpeed = std::min(cm.fallSpeed + 9.81 * dt, 50.0);
    dvec3 drop = -G * (cm.fallSpeed * dt);
    if (animGroundRay(sc, frame, pos + G * 0.05, -G, glm::length(drop) + 0.05, hit, n, true)) pos = hit, cm.fallSpeed = 0, newUp = glm::normalize(n);
    else pos += drop;
    turnToward(U, G, glm::radians(270.0) * dt);
    F = safeNorm(flatten(F, U), F);
  }
  cm.onSurface = found;
  // a new surface: settled on one more than 45 degrees from the last
  if (glm::length2(cm.settledUp) < 0.5) cm.settledUp = U;
  if (found && glm::dot(U, newUp) > 0.985 && glm::dot(U, cm.settledUp) < 0.7) cm.transitions++, cm.settledUp = U;
  // how fast it really goes (along the surface): the clip
  double moved = dt > 0 ? glm::length(flatten(pos - xf.pos, U)) / dt : 0;
  cm.moved += ((float)moved - cm.moved) * (float)(1 - std::exp(-8 * dt));
  cm.up = U, cm.fwd = F;
  // place it: rotation from (right, up, forward)
  dvec3 Z = cm.forwardMinusZ ? -F : F;
  dvec3 X = glm::normalize(glm::cross(U, Z));
  dquat rot = glm::normalize(glm::quat_cast(dmat3(X, U, glm::cross(X, U))));
  Entity* parent = e.parent ? sc.get(e.parent) : nullptr;
  WorldXf pw = parent ? sc.world(parent) : WorldXf{};
  dvec3 local = pw.toLocal(pos);
  if (parent) local /= dvec3(parent->scale);
  e.pos = local;
  e.rot = glm::normalize(glm::inverse(pw.rot) * rot);
  // clips
  if (Animator* an = e.get<Animator>(); an && an->graph.empty()) {
    const MeshRenderer* mr = e.get<MeshRenderer>();
    float sc3 = (std::abs(e.scale.x) + std::abs(e.scale.y) + std::abs(e.scale.z)) / 3;
    auto natural = [&](const std::string& c, double fallback) {   // the clip's own pace, else the creature's speed
      float v = mr && mr->ref && mr->ref->ready() ? clipGroundSpeed(*mr->ref, c, cm.forwardMinusZ) * sc3 : 0.0f;
      return v > 0.05f ? (double)v : fallback;
    };
    double walkRef = cm.clipSpeed > 0 ? cm.clipSpeed : natural(cm.walkClip, cm.speed);
    double runRef = natural(cm.runClip, cm.runSpeed);
    std::string c = cm.idleClip;
    double sp = 1;
    if (cm.moved > 0.15f * cm.speed) {
      bool run = cm.moved > 0.5f * (cm.speed + cm.runSpeed) && hasClip(e, cm.runClip);
      c = run ? cm.runClip : cm.walkClip;
      sp = std::clamp(cm.moved / (run ? runRef : walkRef), 0.4, 2.5);
    }
    if (!hasClip(e, c)) c = hasClip(e, cm.walkClip) && cm.moved > 0.15f * cm.speed ? cm.walkClip : an->clip;
    if (an->clip != c) an->clip = c;
    an->speed = (float)sp;
    an->loop = true;
    cm.clipNow = c;
  }
}

void creatureFrame(double dt) {
  Scene& sc = engine().scene;
  if (!sc.playing || dt <= 0) return;
  dt = std::min(dt, 0.1);
  std::vector<Entity*> list;   // (FootIK and Animators are added outside the walk over the entities)
  for (auto& [id, e] : sc.entities())
    if (e->enabled && e->get<CreatureMover>()) list.push_back(e.get());
  for (Entity* e : list) {
    CreatureMover& cm = *e->get<CreatureMover>();
    if (!e->get<Animator>() && e->get<MeshRenderer>()) sc.add<Animator>(e);
    if (cm.footIK && !e->get<FootIK>()) sc.add<FootIK>(e);   // (no legs found: it does nothing)
    step(sc, *e, cm, dt);
  }
}

}  // namespace

bool creatureSurfaceUp(const Entity& e, dvec3& up) {
  const CreatureMover* cm = e.get<CreatureMover>();
  if (!cm || !cm->crawl || glm::length2(cm->up) < 0.5) return false;
  up = glm::normalize(cm->up);
  return true;
}

void registerCreatureMover() {
  {
    ComponentType t{"CreatureMover", "Animation",
                    "Moves an imported creature model: steering to a target, on the ground (body along the slope) or crawling on walls and ceilings; "
                    "idle/walk/run clips by speed; foot IK.",
                    {}, [] { return std::make_unique<CreatureMover>(); }};
    t.fields = {KFIELD(CreatureMover, crawl, FieldType::Bool, 0, 0, "walls and ceilings: its own down is the surface under it (spiders)"),
                KFIELD(CreatureMover, speed, FieldType::Float, 0, 20, "walking, m/s"), KFIELD(CreatureMover, runSpeed, FieldType::Float, 0, 40, "running, m/s"),
                KFIELD(CreatureMover, turnRate, FieldType::Float, 10, 1000, "degrees per second"),
                KFIELD(CreatureMover, align, FieldType::Float, 0, 1, "ground: 0 upright, 1 the body lies along the slope"),
                KFIELD(CreatureMover, height, FieldType::Float, -2, 2, "its origin above the surface"),
                KFIELD(CreatureMover, size, FieldType::Float, 0, 20, "body length for the probes (0: from the model)"),
                KFIELD(CreatureMover, clipSpeed, FieldType::Float, 0, 20, "m/s at which the walk clip plays at its own pace (0: speed)"),
                inGroup(KFIELD(CreatureMover, idleClip, FieldType::String), "Clips"), inGroup(KFIELD(CreatureMover, walkClip, FieldType::String), "Clips"),
                inGroup(KFIELD(CreatureMover, runClip, FieldType::String), "Clips"), KFIELD(CreatureMover, footIK, FieldType::Bool, 0, 0, "feet planted on the ground"),
                KFIELD(CreatureMover, forwardMinusZ, FieldType::Bool, 0, 0, "the model faces -Z"),
                inGroup(KFIELD(CreatureMover, going, FieldType::Bool), "Order"), inGroup(KFIELD(CreatureMover, running, FieldType::Bool), "Order"),
                inGroup(KFIELD(CreatureMover, target, FieldType::DVec3, 0, 0, "world position"), "Order"),
                inGroup(entityField(KFIELD(CreatureMover, follow, FieldType::Int, 0, 0, "an entity to go to")), "Order"),
                inGroup(KFIELD(CreatureMover, arrive, FieldType::Float, 0.05f, 20, "close enough (m)"), "Order")};
    registerComponentType(t);
  }
  engine().addUpdateHook(creatureFrame);
  auto entityOf = [](const std::string& s) -> Entity* {
    Scene& sc = engine().scene;
    if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
    return sc.find(s);
  };
  auto mover = [](Entity* e) -> CreatureMover* {
    CreatureMover* cm = e->get<CreatureMover>();
    if (!cm) cm = engine().scene.add<CreatureMover>(e);
    return cm;
  };
  registerCommand("creature.go", "creature.go <entity> <x y z | entity> [run]: walk (or run) there, on the ground or (crawl) over walls and ceilings",
                  [entityOf, mover](auto& a) {
                    Entity* e = a.size() > 2 ? entityOf(a[1]) : nullptr;
                    if (!e) return json{{"error", "creature.go <entity> <x y z | entity> [run]"}};
                    CreatureMover* cm = mover(e);
                    bool num = a.size() > 4 && !a[2].empty() && (std::isdigit((unsigned char)a[2][0]) || a[2][0] == '-');
                    if (num) cm->target = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])), cm->follow = 0;
                    else if (Entity* t = entityOf(a[2])) cm->follow = t->id;
                    else return json{{"error", "no target " + a[2]}};
                    cm->going = true;
                    cm->running = a.back() == "run";
                    return json{{"entity", e->id}, {"going", true}, {"running", cm->running}};
                  });
  registerCommand("creature.stop", "creature.stop <entity>", [entityOf](auto& a) {
    Entity* e = a.size() > 1 ? entityOf(a[1]) : nullptr;
    if (CreatureMover* cm = e ? e->get<CreatureMover>() : nullptr) cm->going = false;
    return json{{"stopped", e ? e->id : 0}};
  });
  registerCommand("creature.crawl", "creature.crawl <entity> [on|off]: walls and ceilings", [entityOf, mover](auto& a) {
    Entity* e = a.size() > 1 ? entityOf(a[1]) : nullptr;
    if (!e) return json{{"error", "creature.crawl <entity> [on|off]"}};
    CreatureMover* cm = mover(e);
    cm->crawl = a.size() < 3 || a[2] != "off";
    return json{{"crawl", cm->crawl}};
  });
  registerCommand("creature.info", "creature.info <entity>: where it is, its up (the surface), speed, clip, surface changes, feet", [entityOf](auto& a) {
    Entity* e = a.size() > 1 ? entityOf(a[1]) : nullptr;
    CreatureMover* cm = e ? e->get<CreatureMover>() : nullptr;
    if (!cm) return json{{"error", "creature.info <entity with a CreatureMover>"}};
    WorldXf xf = engine().scene.world(e);
    FootSlip fs = animFootSlip(e->id);
    return json{{"pos", {xf.pos.x, xf.pos.y, xf.pos.z}}, {"up", {cm->up.x, cm->up.y, cm->up.z}}, {"onSurface", cm->onSurface}, {"going", cm->going},
                {"speed", cm->moved}, {"clip", cm->clipNow}, {"transitions", cm->transitions}, {"crawl", cm->crawl},
                {"walkClipSpeed", [&] {
                   const MeshRenderer* mr = e->get<MeshRenderer>();
                   return mr && mr->ref && mr->ref->ready() ? clipGroundSpeed(*mr->ref, cm->walkClip, cm->forwardMinusZ) * e->scale.x : 0.0f;
                 }()},
                {"feet", {{"legs", fs.legs}, {"slip", fs.slip}, {"contact", fs.contact}, {"locked", fs.locked}, {"steps", fs.steps}}}};
  });
}

}  // namespace kosmos
