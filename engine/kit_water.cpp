// kit_water.cpp: water volumes (kits.h §5). waterAt() answers "how deep, where is the surface, which way does it
// flow" for boxes (WaterVolume) and the active frame's sea, for any system (buoyancy, characters, audio, VFX, AI).
// Dynamic bodies in a box get buoyancy (density x submerged volume x g) and drag toward the flow as impulses each
// frame through the physics API (the sea's buoyancy stays in physics.cpp, by Jolt). Characters float at the surface,
// swim up with jump and dive with crouch, and drift with the flow; things entering or leaving water send
// waterEnter / waterExit (with the speed, for splashes). A real swim state (strokes, treading animation, breath,
// no walking on the bottom) needs a hook in controllers.cpp: see the kits report.
#include "audio.h"
#include "env_internal.h"
#include "kit_internal.h"
#include "nav.h"
#include "water.h"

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

}  // namespace

namespace kit {
// the water volumes, gathered once per frame with their bounds (not every entity per query: characters, bodies and
// particles ask many times a step); a query only looks at the volumes whose bounding sphere holds the point
struct VolCache {
  u64 frame = ~0ull, rev = ~0ull;
  struct V { u32 id; WorldXf xf; dvec3 half; double r2; const WaterVolume* v; };
  std::vector<V> vols;
};
static VolCache& volCache(Scene& sc) {
  static VolCache c;
  if (c.frame == engine().frame && c.rev == sc.revision) return c;
  c.frame = engine().frame, c.rev = sc.revision;
  c.vols.clear();
  for (auto& [id, e] : sc.entities()) {
    WaterVolume* v = e->get<WaterVolume>();
    if (!v || v->global || !e->enabled) continue;
    dvec3 half = dvec3(v->size) * dvec3(e->scale);
    c.vols.push_back({id, sc.world(e.get()), half, glm::dot(half, half), v});
  }
  return c;
}
WaterQuery waterAt(Scene& sc, dvec3 w) {
  WaterQuery best;
  best.depth = -1e30;
  for (auto& V : volCache(sc).vols) {
    dvec3 d = w - V.xf.pos;
    if (glm::dot(d, d) > V.r2) continue;   // (outside its bounding sphere)
    const WaterVolume* v = V.v;
    const WorldXf& xf = V.xf;
    dvec3 half = V.half, l = xf.toLocal(w);
    u32 id = V.id;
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
  {   // spline rivers (their current) and poured water (the environment's shallow-water simulation, fluid_water.cpp)
    WaterQuery fq;
    if (fluidWaterAt(sc, w, fq) && fq.depth > best.depth) best = fq;
  }
  if (best.inWater) return best;
  SeaInfo s = seaOf(sc);
  if (s.on) {
    WorldXf fx = frameXf(sc);
    dvec3 p = fx.toLocal(w);
    double r = s.flat ? p.y : glm::length(p);
    dvec3 upL = s.flat ? dvec3(0, 1, 0) : (r > 1e-6 ? p / r : dvec3(0, 1, 0));
    double depth = s.radius - r;
    WaveSample ws;   // the waves that are drawn (water_sim.cpp)
    bool waves = waterSurfaceAt(p, ws);
    if (waves) depth = ws.depth;
    if (depth > best.depth) {
      best = WaterQuery{};
      best.inWater = depth > 0;
      best.depth = depth;
      best.up = fx.rot * upL;
      best.surface = fx.toWorld(waves ? ws.surface : p + upL * depth);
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
        // Jolt's buoyancy on the submerged part of the body's shape: lift, drag and angular drag toward the flow
        P.buoyancy(h.body, fx.toLocal(wq.surface), vec3(toF * wq.up), v->density, vec3(toF * dvec3(wq.flow)), (float)dt, 0.5f * v->drag, 0.05f);
      }
    }
  // characters swim by themselves (physics_character.cpp, in their fixed steps through physics().waterQuery, which
  // controllers.cpp points at kit::waterAt): predicted online like the rest of their movement. Here: entering and
  // leaving water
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
  registerWaterSim();   // the sea's waves on the CPU (water_sim.cpp): buoyancy and waterAt follow them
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
