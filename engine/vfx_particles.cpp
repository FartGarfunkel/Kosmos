// vfx_particles.cpp: GPU particles (see vfx.h). The CPU walks the ParticleEmitters each frame (update hook): rates,
// bursts and distance-based emission become spawn records; every emitter owns a "slot" (its transform, shape, forces
// and look, uploaded each frame; its colour/alpha/size curves baked into a texture row). The GPU does the rest
// (shaders/vfx_particles_sim.glsl): emit from a dead list, simulate into the other alive list, then per view a
// distance-bucket sort (4096 log buckets, counting sort) and one indirect draw for every particle in the scene.
// Frames: world-space particles live in their planet's rotating frame (they stay put on a turning, orbiting planet);
// local-space particles ride their emitter. A slot outlives its emitter until its last particle dies.
#include <algorithm>
#include <glm/gtc/packing.hpp>

#include "app.h"
#include "assets.h"
#include "graphics.h"
#include "render_lighting.h"
#include "render_water.h"
#include "environment.h"
#include "vfx_internal.h"

namespace kosmos {

constexpr u32 P_CAP = 1u << 20;       // particles in the pool (48 bytes each)
constexpr int MAX_SLOTS = 1024;
constexpr int CURVE_W = 64;
constexpr int NBUCKETS = 4096;
constexpr u32 MESH_PTS_CAP = 65536;   // mesh-surface spawn points (all meshes together)
constexpr u32 MESH_PTS_PER = 2048;

// ---- curves -----------------------------------------------------------------------------------------------------------
vec4 VfxCurve::eval(float t) const {
  if (keys.empty()) return vec4(1);
  if (t <= keys.front().t) return keys.front().v;
  for (size_t i = 1; i < keys.size(); i++)
    if (t <= keys[i].t) {
      float span = std::max(keys[i].t - keys[i - 1].t, 1e-5f);
      return glm::mix(keys[i - 1].v, keys[i].v, (t - keys[i - 1].t) / span);
    }
  return keys.back().v;
}
json VfxCurve::toJson() const {
  json a = json::array();
  for (auto& k : keys) a.push_back({k.t, k.v.x, k.v.y, k.v.z, k.v.w});
  return a;
}
void VfxCurve::fromJson(const json& j) {
  if (!j.is_array()) return;
  keys.clear();
  for (auto& k : j) {
    if (!k.is_array() || k.size() < 2) continue;
    CurveKey c;
    c.t = std::clamp(k[0].get<float>(), 0.0f, 1.0f);
    c.v = vec4(k[1].get<float>(), k.size() > 2 ? k[2].get<float>() : 0.f, k.size() > 3 ? k[3].get<float>() : 0.f, k.size() > 4 ? k[4].get<float>() : 1.f);
    keys.push_back(c);
    if ((int)keys.size() >= VFX_CURVE_KEYS) break;
  }
  std::sort(keys.begin(), keys.end(), [](auto& a, auto& b) { return a.t < b.t; });
}
static VfxCurve scalarCurve(std::initializer_list<std::pair<float, float>> kv) {
  VfxCurve c;
  for (auto& [t, v] : kv) c.keys.push_back({t, vec4(v, 0, 0, 1)});
  return c;
}
static VfxCurve colorCurve(std::initializer_list<std::pair<float, vec3>> kv) {
  VfxCurve c;
  for (auto& [t, v] : kv) c.keys.push_back({t, vec4(v, 1)});
  return c;
}

// ---- GPU layouts (shaders/vfx_particle_common.glsl) ----------------------------------------------------------------
struct GpuSlot {
  mat4 toWorld, spawnXf, spawnPrev;
  vec4 shape, box, speed, emitVel, life, rot, grav, gravC, wind, noise, collide, colA, colB, flip;
  vec4 sub;   // sub-emitter: x target slot + 1 (0 none), y particles per event, z trigger mask (1 death, 2 hit), w inherit
  vec4 env;   // x: share of the environment's wind field (env_wind.glsl) each particle feels where it is
};
static_assert(sizeof(GpuSlot) == 448);
struct GpuCounters {
  i32 dead;
  u32 alive, aliveNew, emitted;
  u32 simArgs[4], drawArgs[4], viewArgs[4];
  u32 collisions, subRecords, subMade, pad0;
  u32 subArgs[4];
};
static_assert(sizeof(GpuCounters) == 96);
constexpr u32 SUB_CAP = 65536;   // sub-emitter events per frame (32 bytes each)
constexpr int HMAP_RES = 512;    // off-screen collisions: a top-down depth map round the camera
constexpr double HMAP_HALF = 64, HMAP_ABOVE = 150, HMAP_RANGE = 500;

struct SlotState {
  bool used = false;
  u32 entity = 0;              // 0: retired (its particles are still out)
  double freeAt = 0;
  u32 frame = 0;               // world-space slots: the frame (planet) they live in
  dvec3 anchor{0};             // ... and their origin in that frame
  bool local = false;
  dvec3 originW{0};            // slot-local -> world
  dquat rotW{1, 0, 0, 0};
  mat4 spawnXf{1}, spawnPrev{1};
  bool havePrev = false;
  u64 curveVersion = 0;
  float maxLife = 1;
  GpuSlot g{};
};

struct PState {
  bool gpu = false;
  GLuint particles = 0, alive[2] = {}, dead = 0, counters = 0, slotBuf = 0, spawn = 0, drawList = 0, buckets = 0, light = 0,
         meshPts = 0, keys = 0, curves = 0, readBuf = 0, subBuf = 0;
  // off-screen collisions: the ground round the camera seen from above (depth), redrawn when the camera moved
  GLuint hmap = 0, hmapFbo = 0;
  bool hmapValid = false, anyCollide = false;
  u32 hmapFrame = 0;
  dvec3 hmapEyeL{0}, hmapUpL{0, 1, 0}, hmapRightL{1, 0, 0};   // in the frame
  double hmapTime = -1;
  std::unordered_map<const ViewTarget*, GLuint> velFbo;   // per view: the TAA velocity target + the view's depth
  size_t spawnCap = 0;
  int cur = 0;                 // which alive list holds the living
  void* readPtr = nullptr;
  GLsync fence = nullptr;
  GpuCounters last{};
  std::vector<SlotState> slots{MAX_SLOTS};
  int highSlot = 0;            // slots in use are below this
  std::vector<glm::uvec4> records;
  u32 total = 0;
  double dt = 0, simTime = 0;
  dvec3 refOrigin{0};          // the camera the slots' transforms are relative to (this frame)
  bool clearRequested = false;
  int emitters = 0;
  struct MeshPts { u32 offset = 0, count = 0; u64 version = 0; };
  std::unordered_map<std::string, MeshPts> meshes;
  u32 meshUsed = 0;
};
static PState& P() {
  static PState s;
  return s;
}

// ---- the component ----------------------------------------------------------------------------------------------------
static void defaultCurves(ParticleEmitter& pe) {
  pe.sizeCurve = scalarCurve({{0, 1}, {1, 1}});
  pe.colorCurve = colorCurve({{0, vec3(1)}});
  pe.alphaCurve = scalarCurve({{0, 0}, {0.1f, 1}, {0.7f, 1}, {1, 0}});
}
void ParticleEmitter::onAdd(Scene&) {
  if (sizeCurve.keys.empty() && colorCurve.keys.empty() && alphaCurve.keys.empty()) defaultCurves(*this);
}
void ParticleEmitter::onRemove(Scene&) {
  auto& s = P();
  if (slot >= 0 && slot < MAX_SLOTS && s.slots[slot].entity == (entity ? entity->id : 0)) {
    s.slots[slot].entity = 0;
    s.slots[slot].freeAt = s.simTime + lifeMax + 0.5;
  }
  slot = -1;
}
void ParticleEmitter::onEdited(Scene&, const Field& f) {
  if (f.name == "space" && slot >= 0) {   // a different frame: start a fresh slot (the old particles finish)
    auto& s = P();
    s.slots[slot].entity = 0;
    s.slots[slot].freeAt = s.simTime + lifeMax + 0.5;
    slot = -1;
  }
  if (f.name == "playing" && playing) restart();
}
void ParticleEmitter::save(json& j) const {
  j["curves"] = {{"size", sizeCurve.toJson()}, {"color", colorCurve.toJson()}, {"alpha", alphaCurve.toJson()}};
}
void ParticleEmitter::load(Scene&, const json& j) {
  if (!j.contains("curves")) return;
  const json& c = j["curves"];
  json before = {sizeCurve.toJson(), colorCurve.toJson(), alphaCurve.toJson()};
  if (c.contains("size")) sizeCurve.fromJson(c["size"]);
  if (c.contains("color")) colorCurve.fromJson(c["color"]);
  if (c.contains("alpha")) alphaCurve.fromJson(c["alpha"]);
  if (json{sizeCurve.toJson(), colorCurve.toJson(), alphaCurve.toJson()} != before) curveVersion++;
}
void ParticleEmitter::restart() {
  time = 0;
  spawnAcc = 0;
  nextBurst = 0;
  started = false;
  finished = false;
}

json emitterToJson(const ParticleEmitter& pe) {
  json j;
  if (const ComponentType* t = componentType(ParticleEmitter::TYPE))
    for (auto& f : t->fields) j[f.name] = fieldGet((void*)&pe, f);
  pe.save(j);
  return j;
}
void emitterFromJson(ParticleEmitter& pe, const json& j) {
  if (const ComponentType* t = componentType(ParticleEmitter::TYPE))
    for (auto& f : t->fields)
      if (j.contains(f.name)) fieldSet(&pe, f, j[f.name]);
  Scene& sc = engine().scene;
  pe.load(sc, j);
  pe.curveVersion++;
}

// ---- presets ----------------------------------------------------------------------------------------------------------
using Part = std::function<void(ParticleEmitter&)>;
struct Preset { const char* name; const char* help; bool oneShot; std::vector<Part> parts; };

static void base(ParticleEmitter& p) {
  ParticleEmitter d;
  defaultCurves(d);
  d.slot = p.slot;
  d.entity = p.entity;
  p = d;
}
static const std::vector<Preset>& presets() {
  static const std::vector<Preset> v = {
      {"fire", "flames (flipbook, additive), embers and a little smoke", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 38, p.shape = EmitShape::Cone, p.radius = 0.35f, p.coneAngle = 0.25f, p.speedMin = 0.6f, p.speedMax = 1.4f;
          p.lifeMin = 0.6f, p.lifeMax = 1.0f, p.sizeMin = 0.35f, p.sizeMax = 0.55f, p.gravityScale = -0.25f, p.turbulence = 2.5f;
          p.turbulenceScale = 0.8f, p.drag = 0.6f, p.texture = "fire", p.flipCols = 8, p.flipRows = 8, p.flipFps = 0;
          p.blend = ParticleBlend::Additive, p.intensity = 2.2f, p.colorA = vec3(1), p.colorB = vec3(1, 0.85f, 0.7f), p.softness = 0.3f;
          p.randomRotation = false;
          p.sizeCurve = scalarCurve({{0, 0.6f}, {0.3f, 1}, {1, 0.4f}});
          p.colorCurve = colorCurve({{0, vec3(1, 0.9f, 0.7f)}, {0.5f, vec3(1, 0.6f, 0.25f)}, {1, vec3(0.6f, 0.15f, 0.05f)}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.15f, 1}, {0.7f, 0.8f}, {1, 0}});
        },
        [](ParticleEmitter& p) {
          base(p);
          p.rate = 10, p.shape = EmitShape::Cone, p.radius = 0.3f, p.coneAngle = 0.35f, p.speedMin = 1.2f, p.speedMax = 2.6f;
          p.lifeMin = 1.2f, p.lifeMax = 2.4f, p.sizeMin = 0.015f, p.sizeMax = 0.03f, p.gravityScale = -0.08f, p.turbulence = 5;
          p.turbulenceScale = 0.6f, p.texture = "flare", p.blend = ParticleBlend::Additive, p.intensity = 8;
          p.colorA = vec3(1, 0.6f, 0.2f), p.colorB = vec3(1, 0.35f, 0.08f), p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 1}, {0.8f, 0.8f}, {1, 0}});
        },
        [](ParticleEmitter& p) {
          base(p);
          p.rate = 6, p.shape = EmitShape::Cone, p.radius = 0.25f, p.coneAngle = 0.2f, p.speedMin = 1.0f, p.speedMax = 1.6f;
          p.lifeMin = 3, p.lifeMax = 5, p.sizeMin = 0.5f, p.sizeMax = 0.8f, p.gravityScale = -0.06f, p.drag = 0.4f;
          p.turbulence = 0.8f, p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1, p.lit = true;
          p.colorA = vec3(0.16f), p.colorB = vec3(0.26f), p.randomRotation = true, p.rotationSpeed = 0.4f;
          p.sizeCurve = scalarCurve({{0, 0.6f}, {1, 3.0f}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.2f, 0.6f}, {1, 0}});
        }}},
      {"smoke", "a lit, rising, spreading smoke column", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 14, p.shape = EmitShape::Sphere, p.radius = 0.3f, p.speedMin = 0.6f, p.speedMax = 1.2f, p.spread = 0.3f;
          p.lifeMin = 4, p.lifeMax = 7, p.sizeMin = 0.6f, p.sizeMax = 1.0f, p.gravityScale = -0.05f, p.drag = 0.35f;
          p.turbulence = 0.7f, p.turbulenceScale = 2.0f, p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1;
          p.lit = true, p.colorA = vec3(0.45f), p.colorB = vec3(0.6f), p.rotationSpeed = 0.3f, p.softness = 1.0f;
          p.sizeCurve = scalarCurve({{0, 0.5f}, {1, 4.0f}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.15f, 0.6f}, {0.6f, 0.4f}, {1, 0}});
        }}},
      {"sparks", "a burst of hot sparks that bounce off the ground", true,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 0, p.burstCount = 120, p.duration = 0.1f, p.loop = false, p.shape = EmitShape::Hemisphere, p.radius = 0.05f;
          p.speedMin = 3, p.speedMax = 9, p.spread = 0.2f, p.lifeMin = 0.5f, p.lifeMax = 1.4f, p.sizeMin = 0.012f, p.sizeMax = 0.025f;
          p.gravityScale = 1, p.drag = 0.3f, p.collide = true, p.bounce = 0.45f, p.friction = 0.3f, p.texture = "spark";
          p.facing = ParticleFacing::Velocity, p.stretch = 0.03f, p.blend = ParticleBlend::Additive, p.intensity = 10;
          p.colorA = vec3(1, 0.8f, 0.4f), p.colorB = vec3(1, 0.5f, 0.15f), p.softness = 0;
          p.colorCurve = colorCurve({{0, vec3(1, 0.95f, 0.8f)}, {0.6f, vec3(1, 0.55f, 0.2f)}, {1, vec3(0.8f, 0.2f, 0.05f)}});
          p.alphaCurve = scalarCurve({{0, 1}, {0.7f, 1}, {1, 0}});
        }}},
      // (polishD, combat: kit_melee.cpp) a spray of dark red drops that fall and stop on the ground
      {"blood", "a spray of blood drops (melee hits on flesh; decals are kit_melee.cpp's)", true,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 0, p.burstCount = 40, p.duration = 0.08f, p.loop = false, p.shape = EmitShape::Hemisphere, p.radius = 0.04f;
          p.speedMin = 1.2f, p.speedMax = 4.0f, p.spread = 0.5f, p.lifeMin = 0.5f, p.lifeMax = 1.1f, p.sizeMin = 0.012f, p.sizeMax = 0.03f;
          p.gravityScale = 1, p.drag = 0.4f, p.collide = true, p.bounce = 0.0f, p.friction = 1.0f, p.texture = "spark";
          p.facing = ParticleFacing::Velocity, p.stretch = 0.015f, p.blend = ParticleBlend::Alpha, p.lit = true, p.intensity = 1;
          p.colorA = vec3(0.35f, 0.01f, 0.01f), p.colorB = vec3(0.22f, 0.0f, 0.0f), p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 1}, {0.8f, 1}, {1, 0}});
        }}},
      {"dust", "lit dust kicked up from the ground (set ratePerMeter for wheels)", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 12, p.shape = EmitShape::Hemisphere, p.radius = 0.5f, p.speedMin = 0.4f, p.speedMax = 1.5f, p.spread = 0.4f;
          p.lifeMin = 2, p.lifeMax = 4, p.sizeMin = 0.4f, p.sizeMax = 0.8f, p.gravityScale = 0.03f, p.drag = 1.2f;
          p.turbulence = 0.4f, p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1, p.lit = true;
          p.colorA = vec3(0.62f, 0.52f, 0.38f), p.colorB = vec3(0.72f, 0.62f, 0.48f), p.rotationSpeed = 0.2f, p.softness = 0.8f;
          p.sizeCurve = scalarCurve({{0, 0.5f}, {1, 2.5f}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.15f, 0.5f}, {1, 0}});
        }}},
      {"explosion", "flash, fireball, smoke, sparks and debris", true,
       {[](ParticleEmitter& p) {   // flash
          base(p);
          p.rate = 0, p.burstCount = 3, p.duration = 0.1f, p.loop = false, p.lifeMin = 0.12f, p.lifeMax = 0.2f;
          p.sizeMin = 3.5f, p.sizeMax = 4.5f, p.speedMin = 0, p.speedMax = 0, p.texture = "flare", p.blend = ParticleBlend::Additive;
          p.intensity = 25, p.colorA = vec3(1, 0.85f, 0.6f), p.colorB = vec3(1, 0.8f, 0.5f), p.softness = 0.5f;
          p.alphaCurve = scalarCurve({{0, 1}, {1, 0}});
        },
        [](ParticleEmitter& p) {   // fireball
          base(p);
          p.rate = 0, p.burstCount = 45, p.duration = 0.1f, p.loop = false, p.shape = EmitShape::Sphere, p.radius = 0.6f;
          p.speedMin = 2, p.speedMax = 7, p.drag = 3.5f, p.gravityScale = -0.15f, p.lifeMin = 0.6f, p.lifeMax = 1.3f;
          p.sizeMin = 1.0f, p.sizeMax = 1.8f, p.texture = "fire", p.flipCols = 8, p.flipRows = 8, p.flipFps = 0;
          p.blend = ParticleBlend::Additive, p.intensity = 5, p.turbulence = 3, p.turbulenceScale = 2, p.softness = 0.8f;
          p.sizeCurve = scalarCurve({{0, 0.5f}, {0.3f, 1.3f}, {1, 1.6f}});
          p.colorCurve = colorCurve({{0, vec3(1, 0.95f, 0.8f)}, {0.4f, vec3(1, 0.55f, 0.2f)}, {1, vec3(0.4f, 0.1f, 0.03f)}});
          p.alphaCurve = scalarCurve({{0, 1}, {0.6f, 0.7f}, {1, 0}});
        },
        [](ParticleEmitter& p) {   // smoke
          base(p);
          p.rate = 0, p.burstCount = 36, p.duration = 0.1f, p.loop = false, p.shape = EmitShape::Sphere, p.radius = 0.8f;
          p.speedMin = 1, p.speedMax = 4.5f, p.drag = 1.6f, p.gravityScale = -0.08f, p.lifeMin = 3.5f, p.lifeMax = 7;
          p.sizeMin = 1.4f, p.sizeMax = 2.2f, p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1, p.lit = true;
          p.colorA = vec3(0.12f), p.colorB = vec3(0.22f), p.turbulence = 1.2f, p.turbulenceScale = 3, p.rotationSpeed = 0.3f, p.softness = 1.5f;
          p.sizeCurve = scalarCurve({{0, 0.6f}, {0.2f, 1.2f}, {1, 3.2f}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.08f, 0.85f}, {0.5f, 0.6f}, {1, 0}});
        },
        [](ParticleEmitter& p) {   // sparks
          base(p);
          p.rate = 0, p.burstCount = 160, p.duration = 0.1f, p.loop = false, p.shape = EmitShape::Sphere, p.radius = 0.3f;
          p.speedMin = 6, p.speedMax = 18, p.lifeMin = 0.6f, p.lifeMax = 1.8f, p.sizeMin = 0.02f, p.sizeMax = 0.04f;
          p.gravityScale = 1, p.drag = 0.4f, p.collide = true, p.bounce = 0.35f, p.texture = "spark", p.facing = ParticleFacing::Velocity;
          p.stretch = 0.025f, p.blend = ParticleBlend::Additive, p.intensity = 12, p.colorA = vec3(1, 0.75f, 0.35f);
          p.colorB = vec3(1, 0.5f, 0.15f), p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 1}, {0.75f, 1}, {1, 0}});
        },
        [](ParticleEmitter& p) {   // debris
          base(p);
          p.rate = 0, p.burstCount = 28, p.duration = 0.1f, p.loop = false, p.shape = EmitShape::Hemisphere, p.radius = 0.4f;
          p.speedMin = 5, p.speedMax = 13, p.spread = 0.3f, p.lifeMin = 2.5f, p.lifeMax = 4, p.sizeMin = 0.06f, p.sizeMax = 0.16f;
          p.gravityScale = 1, p.collide = true, p.bounce = 0.25f, p.friction = 0.6f, p.texture = "debris", p.flipCols = 2;
          p.flipRows = 2, p.flipFps = -1, p.lit = true, p.colorA = vec3(0.3f, 0.26f, 0.22f), p.colorB = vec3(0.45f, 0.4f, 0.33f);
          p.rotationSpeed = 8, p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 1}, {0.85f, 1}, {1, 0}});
        }}},
      {"magic", "swirling glowing motes and stars", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 60, p.shape = EmitShape::Sphere, p.radius = 0.6f, p.fromSurface = true, p.speedMin = 0.1f, p.speedMax = 0.4f;
          p.lifeMin = 1, p.lifeMax = 2.2f, p.sizeMin = 0.07f, p.sizeMax = 0.15f, p.turbulence = 4, p.turbulenceScale = 0.5f;
          p.drag = 0.8f, p.texture = "star", p.blend = ParticleBlend::Additive, p.intensity = 2.5f, p.rotationSpeed = 2;
          p.colorA = vec3(0.45f, 0.4f, 1), p.colorB = vec3(0.9f, 0.4f, 1), p.softness = 0;
          p.sizeCurve = scalarCurve({{0, 0.2f}, {0.3f, 1}, {1, 0.3f}});
          p.colorCurve = colorCurve({{0, vec3(1)}, {1, vec3(0.5f, 0.7f, 1)}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.2f, 1}, {1, 0}});
        }}},
      {"rain splash", "a drop hitting the ground: ripple, crown and droplets", true,
       {[](ParticleEmitter& p) {   // ripple ring
          base(p);
          p.rate = 0, p.burstCount = 1, p.duration = 0.05f, p.loop = false, p.speedMin = 0, p.speedMax = 0;
          p.lifeMin = 0.5f, p.lifeMax = 0.6f, p.sizeMin = 0.12f, p.sizeMax = 0.14f, p.texture = "ring";
          p.facing = ParticleFacing::Flat, p.randomRotation = true, p.colorA = vec3(0.8f, 0.85f, 0.9f), p.colorB = p.colorA;
          p.lit = true, p.softness = 0;
          p.sizeCurve = scalarCurve({{0, 0.2f}, {1, 2.5f}});
          p.alphaCurve = scalarCurve({{0, 0.8f}, {1, 0}});
        },
        [](ParticleEmitter& p) {   // crown
          base(p);
          p.rate = 0, p.burstCount = 1, p.duration = 0.05f, p.loop = false, p.speedMin = 0, p.speedMax = 0;
          p.lifeMin = 0.25f, p.lifeMax = 0.3f, p.sizeMin = 0.09f, p.sizeMax = 0.11f, p.texture = "splash", p.flipCols = 4;
          p.flipRows = 4, p.flipFps = 0, p.randomRotation = false, p.colorA = vec3(0.85f, 0.9f, 1), p.colorB = p.colorA;
          p.lit = true, p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 1}, {1, 1}});
        },
        [](ParticleEmitter& p) {   // droplets
          base(p);
          p.rate = 0, p.burstCount = 7, p.duration = 0.05f, p.loop = false, p.shape = EmitShape::Cone, p.coneAngle = 0.7f;
          p.radius = 0.02f, p.speedMin = 1.0f, p.speedMax = 2.2f, p.lifeMin = 0.25f, p.lifeMax = 0.45f, p.sizeMin = 0.006f;
          p.sizeMax = 0.012f, p.gravityScale = 1, p.texture = "spark", p.facing = ParticleFacing::Velocity, p.stretch = 0.02f;
          p.colorA = vec3(0.8f, 0.85f, 0.95f), p.colorB = p.colorA, p.lit = true, p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 0.9f}, {1, 0}});
        }}},
      {"fountain", "water thrown up that falls and bounces", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 400, p.shape = EmitShape::Cone, p.radius = 0.05f, p.coneAngle = 0.08f, p.speedMin = 6.5f, p.speedMax = 7.5f;
          p.lifeMin = 1.6f, p.lifeMax = 2.4f, p.sizeMin = 0.02f, p.sizeMax = 0.04f, p.gravityScale = 1, p.collide = true;
          p.bounce = 0.2f, p.collideKill = 0.5f, p.texture = "spark", p.facing = ParticleFacing::Velocity, p.stretch = 0.02f;
          p.colorA = vec3(0.75f, 0.85f, 1), p.colorB = vec3(0.9f, 0.95f, 1), p.lit = true, p.softness = 0, p.maxParticles = 4000;
          p.alphaCurve = scalarCurve({{0, 0.7f}, {0.85f, 0.6f}, {1, 0}});
        }}},
      {"snow puff", "powder snow kicked up (a footstep, a landing)", true,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 0, p.burstCount = 40, p.duration = 0.05f, p.loop = false, p.shape = EmitShape::Hemisphere, p.radius = 0.2f;
          p.speedMin = 0.5f, p.speedMax = 2.2f, p.lifeMin = 0.8f, p.lifeMax = 1.8f, p.sizeMin = 0.08f, p.sizeMax = 0.2f;
          p.gravityScale = 0.15f, p.drag = 2.5f, p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1;
          p.lit = true, p.colorA = vec3(0.95f), p.colorB = vec3(1), p.softness = 0.3f;
          p.sizeCurve = scalarCurve({{0, 0.6f}, {1, 2.0f}});
          p.alphaCurve = scalarCurve({{0, 0.8f}, {1, 0}});
        }}},
      {"embers", "glowing embers drifting up (camp fires, burning wrecks)", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 25, p.shape = EmitShape::Box, p.boxSize = vec3(0.6f, 0.1f, 0.6f), p.speedMin = 0.3f, p.speedMax = 1.0f;
          p.lifeMin = 2, p.lifeMax = 4, p.sizeMin = 0.01f, p.sizeMax = 0.025f, p.gravityScale = -0.05f, p.turbulence = 3;
          p.turbulenceScale = 0.8f, p.drag = 0.5f, p.texture = "flare", p.blend = ParticleBlend::Additive, p.intensity = 10;
          p.colorA = vec3(1, 0.45f, 0.1f), p.colorB = vec3(1, 0.7f, 0.3f), p.softness = 0;
          p.alphaCurve = scalarCurve({{0, 0}, {0.1f, 1}, {0.7f, 0.8f}, {1, 0}});
        }}},
      {"firework", "shells that rise and burst into falling stars (a sub-emitter: every shell's death sets off its burst)", false,
       {[](ParticleEmitter& p) {   // the shells
          base(p);
          p.rate = 0.8f, p.shape = EmitShape::Cone, p.radius = 0.1f, p.coneAngle = 0.12f, p.speedMin = 22, p.speedMax = 30;
          p.lifeMin = 1.4f, p.lifeMax = 2.0f, p.sizeMin = 0.08f, p.sizeMax = 0.1f, p.gravityScale = 1, p.texture = "flare";
          p.blend = ParticleBlend::Additive, p.intensity = 12, p.colorA = vec3(1, 0.8f, 0.5f), p.colorB = p.colorA, p.softness = 0;
          p.subEmitter = "firework 1", p.subTrigger = SubTrigger::Death, p.subCount = 90, p.subInherit = 0.2f;
          p.alphaCurve = scalarCurve({{0, 1}, {1, 1}});
        },
        [](ParticleEmitter& p) {   // the burst (made by the shells only)
          base(p);
          p.rate = 0, p.shape = EmitShape::Sphere, p.speedMin = 7, p.speedMax = 11, p.spread = 1, p.lifeMin = 1.2f, p.lifeMax = 2.2f;
          p.sizeMin = 0.05f, p.sizeMax = 0.09f, p.gravityScale = 0.6f, p.drag = 0.9f, p.texture = "spark";
          p.facing = ParticleFacing::Velocity, p.stretch = 0.04f, p.blend = ParticleBlend::Additive, p.intensity = 14;
          p.colorA = vec3(1, 0.35f, 0.2f), p.colorB = vec3(0.35f, 0.6f, 1), p.softness = 0, p.maxParticles = 60000;
          p.colorCurve = colorCurve({{0, vec3(1)}, {0.6f, vec3(1, 0.9f, 0.7f)}, {1, vec3(0.6f, 0.3f, 0.1f)}});
          p.alphaCurve = scalarCurve({{0, 1}, {0.7f, 0.8f}, {1, 0}});
        }}},
      {"steam", "white steam rising fast and thinning out", false,
       {[](ParticleEmitter& p) {
          base(p);
          p.rate = 20, p.shape = EmitShape::Cone, p.radius = 0.15f, p.coneAngle = 0.2f, p.speedMin = 1.5f, p.speedMax = 2.5f;
          p.lifeMin = 1.5f, p.lifeMax = 2.5f, p.sizeMin = 0.25f, p.sizeMax = 0.4f, p.drag = 0.8f, p.turbulence = 1.5f;
          p.texture = "smoke", p.flipCols = 2, p.flipRows = 2, p.flipFps = -1, p.lit = true, p.colorA = vec3(0.9f), p.colorB = vec3(1);
          p.rotationSpeed = 0.5f, p.softness = 0.5f;
          p.sizeCurve = scalarCurve({{0, 0.5f}, {1, 3.5f}});
          p.alphaCurve = scalarCurve({{0, 0}, {0.1f, 0.4f}, {1, 0}});
        }}},
  };
  return v;
}

std::vector<std::string> vfxPresetNames() {
  std::vector<std::string> n;
  for (auto& p : presets()) n.push_back(p.name);
  return n;
}
static const Preset* findPreset(const std::string& name) {
  for (auto& p : presets())
    if (name == p.name) return &p;
  std::string alt = name;
  std::replace(alt.begin(), alt.end(), '_', ' ');
  for (auto& p : presets())
    if (alt == p.name) return &p;
  return nullptr;
}
bool vfxApplyPreset(ParticleEmitter& pe, const std::string& name, int part) {
  const Preset* p = findPreset(name);
  if (!p || part < 0 || part >= (int)p->parts.size()) return false;
  p->parts[part](pe);
  if (p->oneShot) pe.autoDestroy = true;
  pe.curveVersion++;
  pe.restart();
  return true;
}
json presetJson(const std::string& name) {
  const Preset* p = findPreset(name);
  if (!p) return nullptr;
  json j{{"name", p->name}, {"help", p->help}, {"oneShot", p->oneShot}, {"parts", json::array()}};
  for (size_t i = 0; i < p->parts.size(); i++) {
    ParticleEmitter pe;
    p->parts[i](pe);
    j["parts"].push_back(emitterToJson(pe));
  }
  return j;
}

u32 vfxSpawn(const std::string& name, dvec3 worldPos, u32 parent) {
  const Preset* p = findPreset(name);
  if (!p) return 0;
  Scene& sc = engine().scene;
  u32 frame = parent ? parent : sc.planetAt(worldPos);
  WorldXf fx = sc.world(frame);
  dvec3 up = vfxUpAt(sc, worldPos, frame);
  dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 x = glm::normalize(glm::cross(up, ref)), z = glm::cross(x, up);
  dquat rotW = glm::quat_cast(dmat3(x, up, z));
  Entity* root = sc.create(std::string("FX ") + p->name, frame);
  root->pos = fx.toLocal(worldPos);
  root->rot = glm::normalize(glm::inverse(fx.rot) * rotW);
  for (size_t i = 0; i < p->parts.size(); i++) {
    Entity* e = p->parts.size() == 1 ? root : sc.create(strf("%s %d", p->name, (int)i), root->id);
    auto* pe = sc.add<ParticleEmitter>(e);
    p->parts[i](*pe);
    if (p->oneShot) pe->autoDestroy = true;
    pe->curveVersion++;
    pe->restart();
  }
  return root->id;
}

void vfxBurst(u32 id, int count) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(id);
  if (!e) return;
  if (auto* pe = e->get<ParticleEmitter>()) pe->spawnAcc += count;   // (spawnAcc is drained whole next frame)
  for (u32 k : e->children) vfxBurst(k, count);
}

// ---- mesh surface points --------------------------------------------------------------------------------------------
static const PState::MeshPts* meshPoints(const ModelRef& m) {
  auto& s = P();
  if (!m || !m->ready() || !m->vbo || !m->ibo || !s.meshPts) return nullptr;
  auto& mp = s.meshes[m->path];
  if (mp.count && mp.version == m->version) return &mp;
  GLint vsz = 0, isz = 0;
  glGetNamedBufferParameteriv(m->vbo, GL_BUFFER_SIZE, &vsz);
  glGetNamedBufferParameteriv(m->ibo, GL_BUFFER_SIZE, &isz);
  std::vector<ModelVertex> verts(vsz / sizeof(ModelVertex));
  std::vector<u32> idx(isz / 4);
  if (verts.empty() || idx.empty()) return nullptr;
  glGetNamedBufferSubData(m->vbo, 0, verts.size() * sizeof(ModelVertex), verts.data());
  glGetNamedBufferSubData(m->ibo, 0, idx.size() * 4, idx.data());
  struct Tri { vec3 a, b, c; };
  std::vector<Tri> tris;
  std::vector<double> cdf;
  double acc = 0;
  for (int ni : m->drawNodes) {
    const ModelNode& n = m->nodes[ni];
    if (n.mesh < 0) continue;
    // a skinned mesh is placed by its joints (rest pose), not its node (glTF)
    bool skinned = n.skin >= 0 && n.skin < (int)m->skinOffset.size() && !m->restJoints.empty();
    for (auto& pr : m->meshes[n.mesh].prims)
      for (u32 i = 0; i + 2 < pr.indexCount; i += 3) {
        auto at = [&](u32 k) {
          u32 vi = idx[pr.firstIndex + i + k] + pr.baseVertex;
          if (vi >= verts.size()) return vec3(0);
          const ModelVertex& v = verts[vi];
          if (!skinned) return vec3(n.global * vec4(v.pos, 1));
          mat4 S(0);
          for (int j = 0; j < 4; j++) {
            size_t ji = (size_t)m->skinOffset[n.skin] + v.joints[j];
            if (ji < m->restJoints.size()) S += m->restJoints[ji] * (v.weights[j] / 65535.0f);
          }
          return vec3(S * vec4(v.pos, 1));
        };
        Tri t{at(0), at(1), at(2)};
        double area = 0.5 * glm::length(glm::cross(t.b - t.a, t.c - t.a));
        if (area <= 0) continue;
        acc += area;
        tris.push_back(t);
        cdf.push_back(acc);
      }
  }
  if (tris.empty()) return nullptr;
  if (s.meshUsed + MESH_PTS_PER > MESH_PTS_CAP) {   // pool full: start over (meshes still in use re-sample)
    s.meshes.clear();
    s.meshUsed = 0;
  }
  auto& mq = s.meshes[m->path];
  std::vector<vec4> pts(MESH_PTS_PER * 2);
  Rng rng(hashString(m->path));
  for (u32 i = 0; i < MESH_PTS_PER; i++) {
    double r = rng.uniform() * acc;
    size_t k = std::lower_bound(cdf.begin(), cdf.end(), r) - cdf.begin();
    const Tri& t = tris[std::min(k, tris.size() - 1)];
    float u = (float)rng.uniform(), v = (float)rng.uniform();
    if (u + v > 1) u = 1 - u, v = 1 - v;
    vec3 p = t.a + (t.b - t.a) * u + (t.c - t.a) * v;
    vec3 nrm = glm::normalize(glm::cross(t.b - t.a, t.c - t.a));
    pts[i * 2] = vec4(p, 1);
    pts[i * 2 + 1] = vec4(nrm, 0);
  }
  glNamedBufferSubData(s.meshPts, (GLintptr)s.meshUsed * 32, pts.size() * sizeof(vec4), pts.data());
  mq.offset = s.meshUsed;
  mq.count = MESH_PTS_PER;
  mq.version = m->version;
  s.meshUsed += MESH_PTS_PER;
  return &mq;
}

// ---- slots ------------------------------------------------------------------------------------------------------------
static int allocSlot(u32 entity) {
  auto& s = P();
  for (int i = 0; i < MAX_SLOTS; i++)
    if (!s.slots[i].used) {
      s.slots[i] = SlotState{};
      s.slots[i].used = true;
      s.slots[i].entity = entity;
      s.highSlot = std::max(s.highSlot, i + 1);
      return i;
    }
  return -1;
}

static mat4 toMat4(const dquat& r, dvec3 t, vec3 scale = vec3(1)) {
  mat4 m = glm::scale(mat4(mat3(glm::mat3_cast(r))), scale);
  m[3] = vec4(vec3(t), 1);
  return m;
}

// fill the slot's GPU parameters from the emitter (everything but toWorld, which is set at upload)
static void fillSlot(int slot, SlotState& st, const ParticleEmitter& pe, const Scene& sc, const Entity& e, const WorldXf& ex, double dt) {
  GpuSlot& g = st.g;
  WorldXf fx = sc.world(st.frame);
  dquat rinv = glm::inverse(st.rotW);
  vec3 scale = e.scale;
  if (st.local) g.spawnXf = glm::scale(mat4(1), scale);
  else g.spawnXf = toMat4(glm::inverse(fx.rot) * ex.rot, glm::inverse(fx.rot) * (ex.pos - fx.pos) - st.anchor, scale);
  g.spawnPrev = st.havePrev ? st.spawnPrev : g.spawnXf;
  vec3 emitVel = dt > 0 && !st.local ? (vec3(g.spawnXf[3]) - vec3(g.spawnPrev[3])) / (float)dt : vec3(0);
  st.spawnPrev = g.spawnXf;
  st.havePrev = true;
  g.shape = vec4((float)(int)pe.shape, pe.radius, pe.coneAngle, pe.fromSurface ? 1.f : 0.f);
  g.box = vec4(pe.boxSize, 0);
  g.speed = vec4(pe.speedMin, pe.speedMax, std::clamp(pe.spread, 0.0f, 1.0f), 0);
  if (pe.shape == EmitShape::Mesh) {
    ModelRef m;
    if (!pe.mesh.empty()) m = assets().model(pe.mesh);
    else if (auto* mr = e.get<MeshRenderer>()) m = mr->ref;
    if (const PState::MeshPts* mp = meshPoints(m)) g.box.w = (float)mp->offset, g.speed.w = (float)mp->count;
  }
  g.emitVel = vec4(emitVel * pe.inheritVelocity, pe.sizeMin);
  g.life = vec4(pe.lifeMin, std::max(pe.lifeMax, pe.lifeMin), std::max(pe.sizeMax, pe.sizeMin), pe.randomRotation ? 1.f : 0.f);
  g.rot = vec4(pe.rotationSpeed, pe.blend == ParticleBlend::Alpha ? 1.f : 0.f, pe.lit ? 1.f : 0.f, pe.intensity);
  // gravity: a planet pulls toward its centre; elsewhere the World's gravity
  g.grav = vec4(0);
  g.gravC = vec4(0, 0, 0, pe.drag);
  const Entity* fe = sc.get(st.frame);
  Body* body = fe ? fe->get<Body>() : nullptr;
  if (pe.gravityScale != 0) {
    if (body) {
      dvec3 c = st.local ? glm::inverse(ex.rot) * (fx.pos - ex.pos) : -st.anchor;
      g.grav.w = (float)(body->mu * pe.gravityScale);
      g.gravC = vec4(vec3(c), pe.drag);
    } else {
      dvec3 gw(0, -9.81, 0);
      for (auto& [id, we] : sc.entities())
        if (World* w = we->get<World>()) { gw = dvec3(w->gravity); break; }
      g.grav = vec4(vec3(rinv * gw) * pe.gravityScale, 0);
    }
  }
  dvec3 wind = vfxWindAt(ex.pos);
  g.wind = vec4(vec3(rinv * wind) * pe.windInfluence, pe.turbulence);
  g.noise = vec4(1.0f / std::max(pe.turbulenceScale, 0.01f) / 8.0f, pe.collide ? 1.f : 0.f, pe.bounce, std::clamp(pe.friction, 0.0f, 1.0f));
  int cols = std::max(pe.flipCols, 1), rows = std::max(pe.flipRows, 1);
  int tc = 1, tr = 1;
  int layer = vfxTextureLayer(pe.texture, &tc, &tr);
  if (layer < 0) layer = vfxTextureLayer("soft");
  if (pe.flipCols <= 1 && pe.flipRows <= 1 && (tc > 1 || tr > 1)) cols = tc, rows = tr;   // built-in sheets know their grid
  g.collide = vec4(std::clamp(pe.collideKill, 0.0f, 1.0f), pe.softness, pe.stretch, (float)(int)pe.facing);
  g.colA = vec4(pe.colorA, (float)slot);
  g.colB = vec4(pe.colorB, (float)std::max(layer, 0));
  g.flip = vec4((float)cols, (float)rows, pe.flipFps, st.local ? 1.f : 0.f);
  g.env = vec4(pe.windInfluence, 0, 0, 0);
  st.maxLife = std::max(pe.lifeMax, pe.lifeMin);
  // the sub-emitter: a child entity of that name (else any entity), its slot
  g.sub = vec4(0);
  if (!pe.subEmitter.empty() && pe.subCount > 0) {
    const Entity* t = nullptr;
    for (u32 k : e.children)
      if (const Entity* c = sc.get(k); c && c->name == pe.subEmitter) t = c;
    if (!t) t = sc.find(pe.subEmitter);
    const ParticleEmitter* tp = t && t != &e ? t->get<ParticleEmitter>() : nullptr;
    if (tp && tp->slot >= 0) {
      float mask = pe.subTrigger == SubTrigger::Death ? 1.f : pe.subTrigger == SubTrigger::Collision ? 2.f : 3.f;
      g.sub = vec4((float)(tp->slot + 1), (float)std::min(pe.subCount, 256), mask, std::clamp(pe.subInherit, 0.0f, 2.0f));
    }
  }
  if (pe.collide) P().anyCollide = true;
}

// ---- CPU per frame: emitters -> spawn records -------------------------------------------------------------------------
void particlesUpdate(double dt) {
  auto& s = P();
  auto& g = vfxG();
  Engine& en = engine();
  Scene& sc = en.scene;
  bool run = !sc.paused && !en.paused && !g.paused && (en.playing() || en.mode == Mode::Game || g.simulateInEditor);
  double sdt = run ? std::min(dt, 0.1) : 0.0;
  s.dt = sdt;
  s.simTime += sdt;
  s.records.clear();
  s.total = 0;
  s.emitters = 0;
  s.anyCollide = false;
  std::vector<u32> destroy;
  auto add = [&](int slot, u32 n, bool burst) {
    if (!n) return;
    s.records.push_back(glm::uvec4((u32)slot, n, s.total, burst ? 1u : 0u));
    s.total += n;
  };
  for (auto& [id, e] : sc.entities()) {
    ParticleEmitter* pe = e->get<ParticleEmitter>();
    if (!pe) continue;
    s.emitters++;
    if (pe->sizeCurve.keys.empty() && pe->colorCurve.keys.empty() && pe->alphaCurve.keys.empty()) defaultCurves(*pe);
    WorldXf ex = sc.world(e.get());
    bool local = pe->space == ParticleSpace::Local;
    u32 frame = vfxFrameOf(sc, id);
    if (frame == id) frame = vfxFrameOf(sc, e->parent);
    WorldXf fx = sc.world(frame);
    // a world-space emitter that wandered far from its slot's origin (float precision) gets a fresh slot
    if (pe->slot >= 0) {
      SlotState& st = s.slots[pe->slot];
      bool stale = !st.used || st.entity != id || st.local != local || (!local && st.frame != frame) ||
                   (!local && glm::length(fx.toLocal(ex.pos) - st.anchor) > 4000.0);
      if (stale) {
        if (st.used && st.entity == id) st.entity = 0, st.freeAt = s.simTime + st.maxLife + 0.5;
        pe->slot = -1;
      }
    }
    if (pe->slot < 0) {
      pe->slot = allocSlot(id);
      if (pe->slot < 0) continue;
      SlotState& st = s.slots[pe->slot];
      st.local = local;
      st.frame = frame;
      st.anchor = local ? dvec3(0) : fx.toLocal(ex.pos);
      pe->lastPos = ex.pos;
    }
    SlotState& st = s.slots[pe->slot];
    if (local) st.originW = ex.pos, st.rotW = ex.rot;
    else st.originW = fx.toWorld(st.anchor), st.rotW = fx.rot;
    if (!e->enabled) continue;
    fillSlot(pe->slot, st, *pe, sc, *e, ex, sdt);
    // emission
    double moved = glm::distance(ex.pos, pe->lastPos);
    pe->lastPos = ex.pos;
    if (sdt <= 0) continue;
    int manual = (int)pe->spawnAcc >= 1 && pe->rate <= 0 && pe->ratePerMeter <= 0 ? (int)pe->spawnAcc : 0;
    if (manual) {   // vfxBurst on an emitter with no rate: everything at once
      add(pe->slot, (u32)manual, true);
      pe->spawnAcc = 0;
    }
    if (pe->finished) {
      if (pe->autoDestroy && s.simTime - pe->finishedAt > st.maxLife + 0.3) destroy.push_back(id);
      continue;
    }
    if (!pe->playing) continue;
    if (!pe->started) {
      pe->started = true;
      pe->time = 0;
      pe->nextBurst = pe->burstInterval > 0 ? pe->burstInterval : 1e30;
      if (pe->burstCount > 0) add(pe->slot, (u32)pe->burstCount, true);
    }
    pe->time += sdt;
    if (pe->burstCount > 0 && pe->time >= pe->nextBurst) {
      add(pe->slot, (u32)pe->burstCount, true);
      pe->nextBurst += std::max(pe->burstInterval, 0.01f);
    }
    double avgLife = std::max(0.05, 0.5 * (pe->lifeMin + pe->lifeMax));
    double rate = std::min((double)pe->rate, pe->maxParticles / avgLife);
    pe->spawnAcc += rate * sdt + std::min(moved, 50.0) * pe->ratePerMeter;
    u32 n = (u32)std::min(pe->spawnAcc, 200000.0);
    pe->spawnAcc -= n;
    add(pe->slot, n, false);
    if (pe->duration > 0 && pe->time >= pe->duration) {
      if (pe->loop) pe->restart(), pe->started = true, pe->nextBurst = pe->burstInterval > 0 ? pe->burstInterval : 1e30;
      else pe->finished = true, pe->finishedAt = s.simTime;
    }
  }
  // retired slots follow their planet until their last particle is gone
  for (int i = 0; i < s.highSlot; i++) {
    SlotState& st = s.slots[i];
    if (!st.used || st.entity) continue;
    if (s.simTime > st.freeAt) { st.used = false; continue; }
    if (!st.local && (st.frame == 0 || sc.get(st.frame))) {
      WorldXf fx = sc.world(st.frame);
      st.originW = fx.toWorld(st.anchor), st.rotW = fx.rot;
    }
  }
  while (s.highSlot > 0 && !s.slots[s.highSlot - 1].used) s.highSlot--;
  // one-shot effects that are done: the entity goes (and its "FX" parent when that was all it held)
  for (u32 id : destroy) {
    Entity* e = sc.get(id);
    if (!e) continue;
    u32 par = e->parent;
    sc.destroy(id);
    Entity* pe = sc.get(par);
    if (pe && pe->children.empty() && pe->comps.empty() && pe->name.rfind("FX ", 0) == 0) sc.destroy(par);
  }
}

// ---- GPU ----------------------------------------------------------------------------------------------------------------
static void resetPool() {
  auto& s = P();
  std::vector<u32> dead(P_CAP);
  for (u32 i = 0; i < P_CAP; i++) dead[i] = P_CAP - 1 - i;
  glNamedBufferSubData(s.dead, 0, dead.size() * 4, dead.data());
  GpuCounters c{};
  c.dead = (i32)P_CAP;
  glNamedBufferSubData(s.counters, 0, sizeof c, &c);
}

static bool ensureGpu() {
  auto& s = P();
  if (s.gpu) return true;
  auto buf = [](GLuint& b, size_t bytes, GLbitfield fl = 0) {
    glCreateBuffers(1, &b);
    glNamedBufferStorage(b, bytes, nullptr, fl);
  };
  buf(s.particles, (size_t)P_CAP * 48);
  buf(s.alive[0], (size_t)P_CAP * 4);
  buf(s.alive[1], (size_t)P_CAP * 4);
  buf(s.dead, (size_t)P_CAP * 4, GL_DYNAMIC_STORAGE_BIT);
  buf(s.counters, sizeof(GpuCounters), GL_DYNAMIC_STORAGE_BIT);
  buf(s.slotBuf, sizeof(GpuSlot) * MAX_SLOTS, GL_DYNAMIC_STORAGE_BIT);
  buf(s.drawList, (size_t)P_CAP * 4);
  buf(s.keys, (size_t)P_CAP * 4);
  buf(s.buckets, NBUCKETS * 4, GL_DYNAMIC_STORAGE_BIT);
  buf(s.light, (size_t)P_CAP * 16);
  buf(s.meshPts, (size_t)MESH_PTS_CAP * 32, GL_DYNAMIC_STORAGE_BIT);
  buf(s.subBuf, (size_t)SUB_CAP * 32);
  GLbitfield rf = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
  buf(s.readBuf, sizeof(GpuCounters), rf | GL_CLIENT_STORAGE_BIT);
  s.readPtr = glMapNamedBufferRange(s.readBuf, 0, sizeof(GpuCounters), rf);
  glCreateTextures(GL_TEXTURE_2D, 1, &s.curves);
  glTextureStorage2D(s.curves, 1, GL_RGBA16F, CURVE_W, MAX_SLOTS * 2);
  glTextureParameteri(s.curves, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(s.curves, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(s.curves, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(s.curves, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  resetPool();
  s.gpu = true;
  KLOG("vfx: particle pool %u (%.0f MB)", P_CAP, P_CAP * (48.0 + 4 * 5 + 16) / 1048576.0);
  return true;
}

static void bakeCurves(int slot, const ParticleEmitter& pe) {
  auto& s = P();
  std::vector<glm::u16vec4> px(CURVE_W * 2);
  auto h = [](float v) { return (u16)glm::packHalf1x16(v); };
  for (int i = 0; i < CURVE_W; i++) {
    float t = i / float(CURVE_W - 1);
    vec4 c = pe.colorCurve.eval(t);
    float a = pe.alphaCurve.eval(t).x, sz = pe.sizeCurve.eval(t).x;
    px[i] = glm::u16vec4(h(c.x), h(c.y), h(c.z), h(a));
    px[CURVE_W + i] = glm::u16vec4(h(sz), h(0), h(0), h(1));
  }
  glTextureSubImage2D(s.curves, 0, 0, slot * 2, CURVE_W, 2, GL_RGBA, GL_HALF_FLOAT, px.data());
}

void particlesClearAll() { P().clearRequested = true; }
bool particlesAny() { return P().highSlot > 0 || P().total > 0; }

// Off-screen collisions: the ground round the camera (terrain, scatter, props, grids) drawn from above into a depth
// map, 128 m across, when particles collide and the camera has moved 8 m or half a second has passed. Particles off
// screen (or hidden behind something nearer) bounce off it instead of the view's depth buffer.
static bool hmapMatrices(const FrameCtx& f, mat4& VP, vec3& upW) {
  auto& s = P();
  const Scene& sc = engine().scene;
  if (!s.hmapValid || (s.hmapFrame && !sc.get(s.hmapFrame))) return false;
  WorldXf fx = sc.world(s.hmapFrame);
  vec3 eye = vec3(fx.toWorld(s.hmapEyeL) - f.cam->pos);
  upW = vec3(fx.rot * s.hmapUpL);
  vec3 fwd = vec3(fx.rot * glm::cross(s.hmapRightL, s.hmapUpL));
  mat4 V = glm::lookAt(eye, eye - upW, fwd);
  mat4 Pm = glm::ortho(-(float)HMAP_HALF, (float)HMAP_HALF, -(float)HMAP_HALF, (float)HMAP_HALF, 0.0f, (float)HMAP_RANGE);
  VP = Pm * V;
  return true;
}
static void heightMap(Renderer::Impl& I, FrameCtx& f) {
  auto& s = P();
  if (!s.anyCollide) return;
  const Scene& sc = engine().scene;
  u32 frame = sc.planetAt(f.cam->pos);
  WorldXf fx = sc.world(frame);
  dvec3 camL = fx.toLocal(f.cam->pos);
  dvec3 upL = glm::inverse(fx.rot) * vfxUpAt(sc, f.cam->pos, frame);
  double now = nowSeconds();
  bool stale = !s.hmapValid || s.hmapFrame != frame || glm::distance(camL, s.hmapEyeL - s.hmapUpL * HMAP_ABOVE) > 8.0 ||
               now - s.hmapTime > 0.5 || glm::dot(upL, s.hmapUpL) < 0.9995;
  if (!stale) return;
  if (!s.hmap) {
    glCreateTextures(GL_TEXTURE_2D, 1, &s.hmap);
    glTextureStorage2D(s.hmap, 1, GL_DEPTH_COMPONENT32F, HMAP_RES, HMAP_RES);
    glTextureParameteri(s.hmap, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(s.hmap, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(s.hmap, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(s.hmap, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateFramebuffers(1, &s.hmapFbo);
    glNamedFramebufferTexture(s.hmapFbo, GL_DEPTH_ATTACHMENT, s.hmap, 0);
    glNamedFramebufferDrawBuffer(s.hmapFbo, GL_NONE);
  }
  dvec3 ref = std::abs(upL.x) < 0.9 ? dvec3(1, 0, 0) : dvec3(0, 0, 1);
  s.hmapRightL = glm::normalize(ref - upL * glm::dot(ref, upL));
  s.hmapUpL = upL;
  s.hmapEyeL = camL + upL * HMAP_ABOVE;
  s.hmapFrame = frame;
  s.hmapTime = now;
  s.hmapValid = true;
  mat4 VP;
  vec3 upW;
  hmapMatrices(f, VP, upW);
  vec3 eyeW = vec3(fx.toWorld(s.hmapEyeL) - f.cam->pos);
  vec3 rW = vec3(fx.rot * s.hmapRightL), fW = glm::cross(rW, upW);
  auto keep = [&](vec3 c, float r) {
    vec3 d = c - eyeW;
    float down = -glm::dot(d, upW);
    return std::abs(glm::dot(d, rW)) < HMAP_HALF + r && std::abs(glm::dot(d, fW)) < HMAP_HALF + r && down > -r && down < HMAP_RANGE + r;
  };
  glBindFramebuffer(GL_FRAMEBUFFER, s.hmapFbo);
  glViewport(0, 0, HMAP_RES, HMAP_RES);
  float one = 1.0f;
  glClearNamedFramebufferfv(s.hmapFbo, GL_DEPTH, 0, &one);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LESS);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  RenderStats dummy;
  if (I.voxelShadow.prog) {
    glUseProgram(I.voxelShadow.prog);
    drawTerrainShadows(I, f, VP, dummy, keep);
    worldShadows(I, f, VP, keep);
    voxelDrawGridShadows(I, f, dummy, VP, keep);
  }
}

void particlesSimulate(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  auto& s = P();
  auto& g = vfxG();
  if (s.highSlot == 0 && s.total == 0 && !s.clearRequested) return;
  ensureGpu();
  if (s.clearRequested) {
    resetPool();
    s.clearRequested = false;
  }
  Shader* emit = vfxShader("vfx_particles_sim", "EMIT");
  Shader* kick = vfxShader("vfx_particles_sim", "KICK");
  Shader* sim = vfxShader("vfx_particles_sim", "SIM");
  Shader* fin = vfxShader("vfx_particles_sim", "FINISH");
  Shader* subKick = vfxShader("vfx_particles_sim", "SUBKICK");
  Shader* subEmit = vfxShader("vfx_particles_sim", "SUBEMIT");
  if (!emit->prog || !kick->prog || !sim->prog || !fin->prog) return;
  heightMap(I, f);
  vfxRestoreSceneState(f);
  // slots: transforms relative to this camera; curves baked where they changed
  s.refOrigin = f.cam->pos;
  Scene& sc = engine().scene;
  std::vector<GpuSlot> up(std::max(s.highSlot, 1));
  for (int i = 0; i < s.highSlot; i++) {
    SlotState& st = s.slots[i];
    if (!st.used) continue;
    st.g.toWorld = toMat4(st.rotW, st.originW - s.refOrigin);
    up[i] = st.g;
    if (st.entity) {
      Entity* e = sc.get(st.entity);
      ParticleEmitter* pe = e ? e->get<ParticleEmitter>() : nullptr;
      if (pe && st.curveVersion != pe->curveVersion) {
        bakeCurves(i, *pe);
        st.curveVersion = pe->curveVersion;
      }
    }
  }
  glNamedBufferSubData(s.slotBuf, 0, up.size() * sizeof(GpuSlot), up.data());
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, s.particles);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, s.alive[s.cur]);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, s.alive[s.cur ^ 1]);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, s.dead);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, s.counters);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, s.slotBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 20, s.meshPts);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 28, s.subBuf);
  float tm = (float)std::fmod(s.simTime, 1000.0);
  if (s.total > 0) {
    size_t bytes = s.records.size() * sizeof(glm::uvec4);
    if (bytes > s.spawnCap) {
      if (s.spawn) glDeleteBuffers(1, &s.spawn);
      s.spawnCap = std::max<size_t>(bytes * 2, 4096);
      glCreateBuffers(1, &s.spawn);
      glNamedBufferStorage(s.spawn, s.spawnCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(s.spawn, 0, bytes, s.records.data());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 16, s.spawn);
    glUseProgram(emit->prog);
    emit->set("uDt", (float)s.dt);
    glProgramUniform1ui(emit->prog, emit->loc("uTotal"), s.total);
    glProgramUniform1ui(emit->prog, emit->loc("uSeed"), (u32)(engine().frame * 2654435761u));
    emit->set("uRecords", (int)s.records.size());
    glDispatchCompute((s.total + 255) / 256, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }
  glUseProgram(kick->prog);
  glDispatchCompute(1, 1, 1);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
  glUseProgram(sim->prog);
  env::bindWind(*sim, *f.cam);   // each particle drifts in the environment's wind where it is (environment.h)
  sim->set("uDt", (float)s.dt);
  sim->set("uTime", tm);
  sim->set("uViewProj", f.VP);
  sim->set("uCamRot", mat3(glm::mat3_cast(f.cam->rot)));
  float th = std::tan(f.cam->fovY * 0.5f);
  sim->set("uTan", vec2(th * f.aspect, th));
  sim->set("uScreenPx", vec2(f.vt->size));
  sim->set("uNear", f.cam->nearZ);
  mat4 hVP(1);
  vec3 hUp(0, 1, 0);
  bool hm = s.anyCollide && hmapMatrices(f, hVP, hUp);
  sim->set("uHmapOn", hm ? 1 : 0);
  sim->set("uHmapVP", hVP);
  sim->set("uHmapUp", hUp);
  sim->set("uHmapRange", (float)HMAP_RANGE);
  glProgramUniform1ui(sim->prog, sim->loc("uSubCap"), SUB_CAP);
  glBindTextureUnit(0, g.curlTex);
  glBindTextureUnit(1, v.depthCopy);
  glBindTextureUnit(2, hm ? s.hmap : v.depthCopy);
  glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, s.counters);
  glDispatchComputeIndirect(offsetof(GpuCounters, simArgs));
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  // sub-emitters: the events SIM recorded become particles of their target slots (all on the GPU, no read-back)
  if (subKick->prog && subEmit->prog) {
    glUseProgram(subKick->prog);
    glProgramUniform1ui(subKick->prog, subKick->loc("uSubCap"), SUB_CAP);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    glUseProgram(subEmit->prog);
    subEmit->set("uDt", (float)s.dt);
    glProgramUniform1ui(subEmit->prog, subEmit->loc("uSeed"), (u32)(engine().frame * 2246822519u + 7u));
    glProgramUniform1ui(subEmit->prog, subEmit->loc("uSubCap"), SUB_CAP);
    glDispatchComputeIndirect(offsetof(GpuCounters, subArgs));
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }
  glUseProgram(fin->prog);
  glDispatchCompute(1, 1, 1);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
  s.cur ^= 1;   // the survivors' list is current now
}

// the counters for the stats, read a few frames late from a copy (never waits; a fence every 8th frame)
void particlesReadback() {
  auto& s = P();
  if (!s.gpu || engine().frame % 8) return;
  if (s.readPtr) {
    GLint status = GL_UNSIGNALED;
    if (s.fence) glGetSynciv(s.fence, GL_SYNC_STATUS, 1, nullptr, &status);
    if (s.fence && status == GL_SIGNALED) {
      memcpy(&s.last, s.readPtr, sizeof(GpuCounters));
      glDeleteSync(s.fence);
      s.fence = nullptr;
    }
    if (!s.fence) {
      glCopyNamedBufferSubData(s.counters, s.readBuf, 0, 0, sizeof(GpuCounters));
      s.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
  }
}

void particlesDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  auto& s = P();
  auto& g = vfxG();
  if (!s.gpu || s.highSlot == 0) return;
  Shader* keys = vfxShader("vfx_particles_sim", "KEYS");
  Shader* pre = vfxShader("vfx_particles_sim", "PREFIX");
  Shader* sca = vfxShader("vfx_particles_sim", "SCATTER");
  Shader* draw = vfxShader("vfx_particles");
  if (!keys->prog || !pre->prog || !sca->prog || !draw->prog) return;
  vec3 camOff = vec3(f.cam->pos - s.refOrigin);
  float th = std::tan(f.cam->fovY * 0.5f);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, s.particles);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, s.alive[s.cur]);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, s.counters);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, s.slotBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 17, s.drawList);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 18, s.buckets);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 19, s.light);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 21, s.keys);
  u32 zero = 0;
  glClearNamedBufferData(s.buckets, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, s.counters);
  glUseProgram(keys->prog);
  keys->set("uViewProj", f.VP);
  keys->set("uCamOffset", camOff);
  keys->set("uTan", vec2(th * f.aspect, th));
  keys->set("uScreenPx", vec2(f.vt->size));
  vfxSetLightUniforms(*keys, f);
  glDispatchComputeIndirect(offsetof(GpuCounters, viewArgs));
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  glUseProgram(pre->prog);
  glDispatchCompute(1, 1, 1);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  glUseProgram(sca->prog);
  glDispatchComputeIndirect(offsetof(GpuCounters, viewArgs));
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
  // motion vectors first (TAA): where particles cover their pixels, their own motion into the velocity target
  Shader* velS = vfxShader("vfx_particles", "VELOCITY");
  GLuint velTex = lightingVelocityTex(f);
  if (g.particleMotion && f.motion && velTex && velS->prog) {
    GLuint& vf = s.velFbo[f.vt];
    if (!vf) glCreateFramebuffers(1, &vf);
    glNamedFramebufferTexture(vf, GL_COLOR_ATTACHMENT0, velTex, 0);
    glNamedFramebufferTexture(vf, GL_DEPTH_ATTACHMENT, f.vt->depth, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, vf);
    glViewport(0, 0, f.vt->size.x, f.vt->size.y);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glUseProgram(velS->prog);
    velS->set("uViewProj", f.VP);
    velS->set("uCamOffset", camOff);
    velS->set("uCamRight", vec3(f.cam->right()));
    velS->set("uCamUp", vec3(f.cam->up()));
    velS->set("uPlanetCenter", f.planetCenter);
    velS->set("uNear", f.cam->nearZ);
    velS->set("uCurveRows", (float)(MAX_SLOTS * 2));
    velS->set("uDt", (float)s.dt);
    glBindTextureUnit(0, g.texArray);
    glBindTextureUnit(1, v.depthCopy);
    glBindTextureUnit(2, s.curves);
    glBindVertexArray(I.emptyVao);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, s.counters);
    glDrawArraysIndirect(GL_TRIANGLES, (const void*)offsetof(GpuCounters, drawArgs));
  }
  // the draw: depth-tested against the scene, no depth writes, premultiplied blending
  glBindFramebuffer(GL_FRAMEBUFFER, v.particleFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_FALSE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(draw->prog);
  draw->set("uViewProj", f.VP);
  draw->set("uCamOffset", camOff);
  draw->set("uCamRight", vec3(f.cam->right()));
  draw->set("uCamUp", vec3(f.cam->up()));
  draw->set("uPlanetCenter", f.planetCenter);
  draw->set("uNear", f.cam->nearZ);
  draw->set("uCurveRows", (float)(MAX_SLOTS * 2));
  draw->set("uInvScreen", 1.0f / vec2(f.vt->size));
  skySetEffectUniforms(*draw, f);   // aerial perspective: far smoke fades into the haze (render_sky.cpp)
  // clouds in front of a particle hide it; the weather's haze and the sea lie over particles as over the scene
  bool media = g.particleMedia;
  bool clouds = media && v.histValid && cloudsActive(f) && v.cloudHist[v.hist];
  draw->set("uCloudsOn", clouds ? 1 : 0);
  draw->set("uHaze", media ? cloudsHaze(f) : vec4(0));
  draw->set("uHazeSky", 1100.0f);
  draw->set("uWaterOn", media && waterParamsBound() ? 1 : 0);
  glBindTextureUnit(0, g.texArray);
  glBindTextureUnit(1, v.depthCopy);
  glBindTextureUnit(2, s.curves);
  if (clouds) {
    glBindTextureUnit(3, v.cloudHist[v.hist]);
    glBindTextureUnit(4, v.cloudHistD[v.hist]);
  }
  glBindVertexArray(I.emptyVao);
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, s.counters);
  glDrawArraysIndirect(GL_TRIANGLES, (const void*)offsetof(GpuCounters, drawArgs));
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
}

ParticleStats particlesStats() {
  auto& s = P();
  ParticleStats st;
  st.alive = (int)s.last.alive;
  st.capacity = (int)P_CAP;
  st.emitters = s.emitters;
  for (int i = 0; i < s.highSlot; i++) st.slots += s.slots[i].used;
  st.spawnedLastFrame = (int)s.last.emitted;
  st.collisions = s.last.collisions;   // (counted on the GPU since the pool was reset)
  st.subMade = s.last.subMade;
  return st;
}

void particlesShutdown() {
  auto& s = P();
  if (s.gpu) {
    if (s.fence) glDeleteSync(s.fence);
    if (s.readPtr) glUnmapNamedBuffer(s.readBuf);
    GLuint b[] = {s.particles, s.alive[0], s.alive[1], s.dead, s.counters, s.slotBuf, s.spawn, s.drawList, s.buckets, s.light, s.meshPts, s.keys, s.readBuf, s.subBuf};
    glDeleteBuffers((GLsizei)(sizeof b / sizeof b[0]), b);
    glDeleteTextures(1, &s.curves);
    if (s.hmap) glDeleteTextures(1, &s.hmap);
    if (s.hmapFbo) glDeleteFramebuffers(1, &s.hmapFbo);
    for (auto& [vt, fb] : s.velFbo) glDeleteFramebuffers(1, &fb);
  }
  s = PState{};
}

// ---- registration ---------------------------------------------------------------------------------------------------
void particlesRegister() {
  registerCommand("vfx.opt", "vfx.opt [media|motion 0|1]: particles under clouds/haze/water (media), particle motion vectors for TAA (motion); both off by default", [](auto& a) {
    auto& g = vfxG();
    if (a.size() >= 3) {
      bool on = a[2] == "1" || a[2] == "on" || a[2] == "true";
      if (a[1] == "media") g.particleMedia = on;
      else if (a[1] == "motion") g.particleMotion = on;
      else return json{{"error", "vfx.opt media|motion 0|1"}};
    }
    return json{{"media", g.particleMedia}, {"motion", g.particleMotion}};
  });
  ComponentType t{"ParticleEmitter", "Effects",
                  "GPU particles: shapes, rate/bursts, curves over life, gravity (planets too), wind, turbulence, collisions, flipbooks. "
                  "The Particles panel edits the curves and applies presets.",
                  {}, [] { auto p = std::make_unique<ParticleEmitter>(); defaultCurves(*p); return p; }};
  using PE = ParticleEmitter;
  auto G = [](Field f, const char* grp) { return inGroup(std::move(f), grp); };
  t.fields = {
      G(KFIELD(PE, playing, FieldType::Bool), "Emission"),
      G(KFIELD(PE, rate, FieldType::Float, 0, 2000, "particles per second"), "Emission"),
      G(KFIELD(PE, ratePerMeter, FieldType::Float, 0, 100, "extra particles per metre the emitter moves"), "Emission"),
      G(KFIELD(PE, burstCount, FieldType::Int, 0, 5000, "particles at once at the start (and every burst interval)"), "Emission"),
      G(KFIELD(PE, burstInterval, FieldType::Float, 0, 10, "seconds between bursts (0 = once)"), "Emission"),
      G(KFIELD(PE, duration, FieldType::Float, 0, 60, "seconds (0 = forever)"), "Emission"),
      G(KFIELD(PE, loop, FieldType::Bool), "Emission"),
      G(KFIELD(PE, autoDestroy, FieldType::Bool, 0, 0, "delete the entity once finished and its particles are gone"), "Emission"),
      G(KFIELD(PE, maxParticles, FieldType::Int, 1, 1000000), "Emission"),
      G(enumField(KFIELD(PE, shape, FieldType::Enum), {"Point", "Sphere", "Hemisphere", "Cone", "Box", "Circle", "Mesh"}), "Shape"),
      G(KFIELD(PE, radius, FieldType::Float, 0, 20), "Shape"),
      G(KFIELD(PE, coneAngle, FieldType::Float, 0, 3.14f, "cone half angle (radians)"), "Shape"),
      G(KFIELD(PE, boxSize, FieldType::Vec3, 0, 0, "box half extents (m)"), "Shape"),
      G(KFIELD(PE, fromSurface, FieldType::Bool), "Shape"),
      G(KFIELD(PE, mesh, FieldType::String, 0, 0, "Mesh shape: glTF path (empty = this entity's MeshRenderer)"), "Shape"),
      G(KFIELD(PE, speedMin, FieldType::Float, 0, 100), "Motion"),
      G(KFIELD(PE, speedMax, FieldType::Float, 0, 100), "Motion"),
      G(KFIELD(PE, spread, FieldType::Float, 0, 1, "0 along the shape .. 1 any direction"), "Motion"),
      G(KFIELD(PE, inheritVelocity, FieldType::Float, 0, 1), "Motion"),
      G(KFIELD(PE, gravityScale, FieldType::Float, -2, 2, "1 falls like a stone; negative rises (hot gas)"), "Motion"),
      G(KFIELD(PE, drag, FieldType::Float, 0, 10, "1/s, pulls toward the wind's speed"), "Motion"),
      G(KFIELD(PE, windInfluence, FieldType::Float, 0, 2), "Motion"),
      G(KFIELD(PE, turbulence, FieldType::Float, 0, 20, "curl-noise acceleration (m/s^2)"), "Motion"),
      G(KFIELD(PE, turbulenceScale, FieldType::Float, 0.05f, 20, "swirl size (m)"), "Motion"),
      G(enumField(KFIELD(PE, space, FieldType::Enum), {"World", "Local"}), "Motion"),
      G(KFIELD(PE, collide, FieldType::Bool, 0, 0, "bounce off what the camera sees (depth buffer) and, off screen, the ground round the camera"), "Collision"),
      G(KFIELD(PE, bounce, FieldType::Float, 0, 1), "Collision"),
      G(KFIELD(PE, friction, FieldType::Float, 0, 1), "Collision"),
      G(KFIELD(PE, collideKill, FieldType::Float, 0, 1, "share of its life lost per hit (1 = dies)"), "Collision"),
      G(KFIELD(PE, subEmitter, FieldType::String, 0, 0, "name of a child emitter whose particles each event makes (empty: none)"), "Sub-emitter"),
      G(enumField(KFIELD(PE, subTrigger, FieldType::Enum), {"Death", "Collision", "Both"}), "Sub-emitter"),
      G(KFIELD(PE, subCount, FieldType::Int, 1, 256, "particles per event"), "Sub-emitter"),
      G(KFIELD(PE, subInherit, FieldType::Float, 0, 2, "share of the parent particle's velocity"), "Sub-emitter"),
      G(KFIELD(PE, lifeMin, FieldType::Float, 0.01f, 30), "Look"),
      G(KFIELD(PE, lifeMax, FieldType::Float, 0.01f, 30), "Look"),
      G(KFIELD(PE, sizeMin, FieldType::Float, 0.001f, 20), "Look"),
      G(KFIELD(PE, sizeMax, FieldType::Float, 0.001f, 20), "Look"),
      G(KFIELD(PE, rotationSpeed, FieldType::Float, 0, 20, "radians/s (random sign)"), "Look"),
      G(KFIELD(PE, randomRotation, FieldType::Bool), "Look"),
      G(KFIELD(PE, colorA, FieldType::Color), "Look"),
      G(KFIELD(PE, colorB, FieldType::Color), "Look"),
      G(KFIELD(PE, intensity, FieldType::Float, 0, 50, "HDR multiplier (glows and blooms above 1)"), "Look"),
      G(enumField(KFIELD(PE, blend, FieldType::Enum), {"Additive", "Alpha"}), "Look"),
      G(KFIELD(PE, lit, FieldType::Bool, 0, 0, "sun, sky, shadows and lights (smoke, dust); off = emissive"), "Look"),
      G(enumField(KFIELD(PE, facing, FieldType::Enum), {"Camera", "Velocity", "Flat"}), "Look"),
      G(KFIELD(PE, stretch, FieldType::Float, 0, 1, "Velocity facing: extra length per m/s"), "Look"),
      G(KFIELD(PE, softness, FieldType::Float, 0, 5, "fade into surfaces over this many metres"), "Look"),
      G(KFIELD(PE, texture, FieldType::String, 0, 0, "built-in (soft smoke fire spark star ring splash snow debris flare) or an image path"), "Look"),
      G(KFIELD(PE, flipCols, FieldType::Int, 1, 16), "Look"),
      G(KFIELD(PE, flipRows, FieldType::Int, 1, 16), "Look"),
      G(KFIELD(PE, flipFps, FieldType::Float, -1, 60, ">0 frames/s, 0 once over its life, <0 a random frame"), "Look"),
  };
  registerComponentType(t);
}

}  // namespace kosmos
