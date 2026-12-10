// kit_water.cpp: water volumes (kits.h §5). waterAt() answers "how deep, where is the surface, which way does it
// flow" for boxes (WaterVolume) and the active frame's sea, for any system (buoyancy, characters, audio, VFX, AI).
// Dynamic bodies in a box get buoyancy (density x submerged volume x g) and drag toward the flow as impulses each
// frame through the physics API (the sea's buoyancy stays in physics.cpp, by Jolt). Characters float at the surface,
// swim up with jump and dive with crouch, and drift with the flow; things entering or leaving water send
// waterEnter / waterExit (with the speed, for splashes). A real swim state (strokes, treading animation, breath,
// no walking on the bottom) needs a hook in controllers.cpp: see the kits report.
#include "audio.h"
#include "kit_internal.h"
#include "nav.h"

namespace kosmos {
using namespace kiti;

namespace {
struct SeaInfo { bool on = false, flat = false; double radius = 0; };
SeaInfo seaOf(const Scene& sc) {
  SeaInfo s;
  Entity* f = sc.get(sc.activeFrame);
  Terrain* t = f ? f->get<Terrain>() : nullptr;
  if (!t || !t->p.ocean) return s;
  s.on = true;
  s.flat = t->p.shape == TerrainShape::Plane;
  s.radius = s.flat ? t->p.seaLevel : t->p.radius + t->p.seaLevel;
  return s;
}
std::unordered_map<u32, bool>& wet() { static std::unordered_map<u32, bool> m; return m; }

float bodyVolume(const Entity& e, float& halfH) {
  if (RigidBody* rb = e.get<RigidBody>()) {
    vec3 s = rb->size;
    if (rb->shape == PropShape::Box) {
      halfH = std::max({s.x, s.y, s.z}) * 0.8f;
      return 8 * s.x * s.y * s.z;
    }
    if (rb->shape == PropShape::Sphere) {
      halfH = s.x;
      return 4.18879f * s.x * s.x * s.x;
    }
    halfH = s.y + s.x;
    return 3.14159f * s.x * s.x * 2 * s.y + 4.18879f * s.x * s.x * s.x;
  }
  if (Grid* g = e.get<Grid>()) {
    halfH = 0.5f;
    return std::max(0.01f, g->voxelSize * g->voxelSize * g->voxelSize) * 8;   // (rough: grids float through Jolt's sea)
  }
  halfH = 0.3f;
  return 0.1f;
}
}  // namespace

namespace kit {
WaterQuery waterAt(Scene& sc, dvec3 w) {
  WaterQuery best;
  best.depth = -1e30;
  for (auto& [id, e] : sc.entities()) {
    WaterVolume* v = e->get<WaterVolume>();
    if (!v || v->global || !e->enabled) continue;
    WorldXf xf = sc.world(e.get());
    dvec3 half = dvec3(v->size) * dvec3(e->scale), l = xf.toLocal(w);
    if (std::abs(l.x) > half.x || std::abs(l.z) > half.z || l.y < -half.y) continue;
    double depth = half.y - l.y;
    if (depth > best.depth) {
      best.inWater = depth > 0;
      best.depth = depth;
      best.surface = xf.toWorld(dvec3(l.x, half.y, l.z));
      best.up = xf.rot * dvec3(0, 1, 0);
      best.flow = vec3(xf.rot * dvec3(v->flow));
      best.density = v->density;
      best.drag = v->drag;
      best.volume = id;
    }
  }
  if (best.inWater) return best;
  SeaInfo s = seaOf(sc);
  if (s.on) {
    WorldXf fx = frameXf(sc);
    dvec3 p = fx.toLocal(w);
    double r = s.flat ? p.y : glm::length(p);
    dvec3 upL = s.flat ? dvec3(0, 1, 0) : (r > 1e-6 ? p / r : dvec3(0, 1, 0));
    double depth = s.radius - r;
    if (depth > best.depth) {
      best = WaterQuery{};
      best.inWater = depth > 0;
      best.depth = depth;
      best.up = fx.rot * upL;
      best.surface = fx.toWorld(p + upL * depth);
      best.density = 1000;
      best.drag = 0.5f;
      for (auto& [id, e] : sc.entities())   // a global WaterVolume gives the sea its properties
        if (WaterVolume* v = e->get<WaterVolume>(); v && v->global && e->enabled) {
          best.density = v->density;
          best.drag = v->drag;
          best.flow = vec3(fx.rot * dvec3(v->flow));
        }
    }
  }
  if (best.depth < -1e29) best.depth = -1e9;
  return best;
}
}  // namespace kit

namespace kiti {
void waterFrame(Scene& sc, double dt) {
  Engine& en = engine();
  // outlines (editor, and while playing if asked)
  if (!en.server)
    for (auto& [id, e] : sc.entities())
      if (WaterVolume* v = e->get<WaterVolume>(); v && v->outline && !v->global && e->enabled) {
        WorldXf xf = sc.world(e.get());
        vec3 half = v->size * e->scale;
        vec4 c(v->color, 1);
        renderer().box(xf.pos, xf.rot, half, c);
        for (int i = -3; i <= 3; i++) {   // the surface, so it reads as water
          double f = i / 4.0;
          renderer().line(xf.toWorld(dvec3(-half.x, half.y, half.z * f)), xf.toWorld(dvec3(half.x, half.y, half.z * f)), c * 0.8f);
          renderer().line(xf.toWorld(dvec3(half.x * f, half.y, -half.z)), xf.toWorld(dvec3(half.x * f, half.y, half.z)), c * 0.8f);
        }
      }
  if (dt <= 0 || !sc.playing) {
    if (!sc.playing) wet().clear();
    return;
  }
  Physics& P = physics();
  WorldXf fx = frameXf(sc);
  dquat toF = glm::inverse(fx.rot);
  // bodies in boxes: buoyancy + drag toward the flow (the sea's buoyancy is Jolt's, physics.cpp)
  if (P.ready())
    for (auto& [vid, ve] : sc.entities()) {
      WaterVolume* v = ve->get<WaterVolume>();
      if (!v || v->global || !ve->enabled) continue;
      WorldXf xf = sc.world(ve.get());
      vec3 half = v->size * ve->scale;
      std::vector<RayHit> hits;
      P.overlapBox(fx.toLocal(xf.pos), toF * xf.rot, half, hits);
      for (auto& h : hits) {
        float m = P.mass(h.body);
        Entity* be = sc.get((u32)h.user);
        if (m <= 0 || !be) continue;
        dvec3 p;
        dquat q;
        P.transform(h.body, p, q);
        WaterQuery wq = kit::waterAt(sc, fx.toWorld(p));
        if (wq.volume != vid) continue;
        float hh = 0.3f, vol = bodyVolume(*be, hh);
        float sub = (float)std::clamp((wq.depth + hh) / (2.0 * hh), 0.0, 1.0);
        if (sub <= 0) continue;
        dvec3 g = P.gravityAt(p);
        dvec3 upF = toF * wq.up;
        dvec3 buoy = upF * (double)(v->density * vol * sub) * glm::length(g);   // N
        vec3 vel = P.velocity(h.body), rel = vel - vec3(toF * dvec3(wq.flow));
        float k = std::min(1.0f, v->drag * sub * (float)dt);
        vec3 imp = vec3(buoy * dt) - rel * (m * k);
        P.addImpulse(h.body, imp);
      }
    }
  // characters float and swim; things entering and leaving water
  for (auto& lp : en.players) {
    Character* ch = en.character(lp.entity, false);
    Entity* e = sc.get(lp.entity);
    if (!ch || !e || !ch->enabled()) continue;
    if (Health* h = e->get<Health>(); h && h->dead) continue;
    dvec3 c = fx.toWorld(ch->position());
    WaterQuery wq = kit::waterAt(sc, c);
    if (!wq.inWater) continue;
    WaterVolume* v = wq.volume ? sc.get(wq.volume)->get<WaterVolume>() : nullptr;
    if (v && !v->affectCharacters) continue;
    float submerged = (float)std::clamp((wq.depth + ch->height * 0.5) / ch->height, 0.0, 1.0);
    if (submerged < 0.55f || ch->onGround()) continue;   // wading: walk as usual
    vec3 vel = ch->velocity(), up = vec3(toF * wq.up);
    float vUp = glm::dot(vel, up);
    bool kbm = kbmFor(lp.pad);
    float want = (float)std::clamp((wq.depth - 0.35) * 2.5, -2.0, 2.0);   // float with the head out
    if (actions().down("jump", en.input, lp.pad, kbm)) want = 3.0f;          // swim up
    if (actions().down("crouch", en.input, lp.pad, kbm)) want = -2.5f;       // dive
    float g = (float)glm::length(P.gravityAt(ch->position()));
    vel += up * g * (float)dt;                                   // buoyancy holds the body up (cancels gravity)...
    vel += up * (want - vUp) * std::min(1.0f, 5.0f * (float)dt);   // ...and a spring floats it to the surface
    vec3 flowF = vec3(toF * dvec3(wq.flow)), horiz = vel - up * glm::dot(vel, up);
    if (glm::length(flowF) > 0) vel += (flowF - horiz) * std::min(1.0f, wq.drag * 0.3f * (float)dt);   // drift with the current
    ch->setVelocity(vel);
  }
  std::vector<u32> watch = frameLists(sc).actors;
  for (auto& [id, e] : sc.entities())
    if (RigidBody* rb = e->get<RigidBody>(); rb && rb->motion == Motion::Dynamic && rb->body != NO_BODY) watch.push_back(id);
  for (u32 id : watch) {
    Entity* e = sc.get(id);
    if (!e) continue;
    dvec3 c = kit::actorCenter(sc, *e);
    WaterQuery wq = kit::waterAt(sc, c);
    bool in = wq.inWater;
    auto it = wet().find(id);
    if (it == wet().end()) {   // first seen: no event for being where it started
      wet()[id] = in;
      continue;
    }
    if (it->second == in) continue;
    it->second = in;
    float speed = 0;
    if (Character* ch = en.character(id, false)) speed = glm::length(ch->velocity());
    else if (RigidBody* rb = e->get<RigidBody>(); rb && rb->body != NO_BODY) speed = glm::length(P.velocity(rb->body));
    if (in && speed > 1.5f) audio::playAt(speed > 5 ? "synth:splash" : "synth:splash_small", wq.surface, std::min(1.0f, 0.3f + speed * 0.1f));
    kit::send(sc, in ? "waterEnter" : "waterExit", id, wq.volume, json{{"speed", speed}, {"depth", wq.depth}, {"surface", vecJson(wq.surface)}});
  }
}

void registerWater() {
  ComponentType t{"WaterVolume", "Gameplay", "A box of water (pools, rivers, lava; its top is the surface) or the frame's sea (global): buoyancy, drag, flow, swimming, splash events.", {}, [] { return std::make_unique<WaterVolume>(); }};
  t.fields = {KFIELD(WaterVolume, size, FieldType::Vec3, 0.05f, 2000, "half extents (m); the top face is the surface"),
              KFIELD(WaterVolume, global, FieldType::Bool, 0, 0, "the frame's sea instead of a box"),
              KFIELD(WaterVolume, density, FieldType::Float, 1, 20000, "kg/m3"),
              KFIELD(WaterVolume, flow, FieldType::Vec3, -50, 50, "current, m/s (entity frame)"),
              KFIELD(WaterVolume, drag, FieldType::Float, 0, 20, "1/s toward the flow"),
              KFIELD(WaterVolume, affectCharacters, FieldType::Bool, 0, 0, "characters float and swim"),
              KFIELD(WaterVolume, outline, FieldType::Bool, 0, 0, "draw its box"),
              KFIELD(WaterVolume, color, FieldType::Color)};
  registerComponentType(t);
  registerCommand("water.at", "water.at [x y z | player]: depth, surface and flow at a world point (default: player 1's centre)", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 w(0);
    if (a.size() >= 4) w = dvec3(num(a[1]), num(a[2]), num(a[3]));
    else if (Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player")) w = kit::actorCenter(sc, *e);
    else return fail("give x y z");
    WaterQuery q = kit::waterAt(sc, w);
    return json{{"inWater", q.inWater}, {"depth", q.depth}, {"surface", vecJson(q.surface)}, {"flow", vecJson(q.flow)}, {"density", q.density}, {"volume", q.volume}};
  });
}
}  // namespace kiti

}  // namespace kosmos
