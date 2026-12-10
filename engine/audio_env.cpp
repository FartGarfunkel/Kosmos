// audio_env.cpp: acoustics. What the listener hears round them and what stands between them and a sound.
//   * Enclosure: 16 rays from the listener (up, a ring above, a ring level, the ground) on a budget of a few a frame,
//     against the physics world (terrain colliders, grids, bodies) and, past the colliders, the terrain's own field.
//     Open sky vs a cave vs a room comes from how many escape and how far the others go; the distances are also the
//     early reflections (a tap per wall, 2d/343 s late, panned where the wall is).
//   * ReverbZone (box/sphere, preset, blend distance, priority) overrides the estimate where the listener is in one.
//   * Underwater (kit::waterAt at the listener, or a zone): the world (sfx, ambience, voices, reverb) heard through a
//     low-pass that darkens with depth.
//   * Occlusion: per spatial voice, a ray from the listener toward the source on a shared budget; blocked: a ray back
//     gives the wall's thickness (quieter, duller), and probes beside the source look for an opening (a door, a cave
//     mouth) the sound could come round, which muffles it less.
#include <imgui.h>

#include <algorithm>
#include <cmath>

#include "app.h"
#include "audio_internal.h"
#include "kits.h"
#include "physics.h"
#include "planet.h"
#include "render.h"

namespace kosmos {
namespace aud {

namespace {

struct Preset { const char* name; float wet, roomSize, damp, predelayMs, hpf, er; bool underwater; };
const Preset kPresets[] = {
    {"outdoors", 0.08f, 0.15f, 0.70f, 8, 0.10f, 0.30f, false},
    {"forest", 0.22f, 0.45f, 0.75f, 14, 0.10f, 0.40f, false},
    {"cave", 0.62f, 0.92f, 0.25f, 28, 0.02f, 0.85f, false},
    {"hall", 0.50f, 0.86f, 0.40f, 35, 0.05f, 0.60f, false},
    {"room", 0.28f, 0.30f, 0.60f, 6, 0.08f, 0.70f, false},
    {"vehicle", 0.10f, 0.12f, 0.85f, 2, 0.15f, 0.50f, false},
    {"underwater", 0.45f, 0.70f, 0.90f, 10, 0.00f, 0.30f, true},
};
constexpr int NPRESET = sizeof(kPresets) / sizeof(kPresets[0]);
int presetOf(const std::string& n) {
  for (int i = 0; i < NPRESET; i++) if (n == kPresets[i].name) return i;
  return -1;
}

constexpr int NRAY = 16;   // 0 up, 1..6 a ring 40 degrees up, 7..14 level, 15 down
struct Probe {
  dvec3 dir[NRAY];         // in the up frame (x, up = y, z)
  float dist[NRAY];        // metres to the hit, < 0 none within MAXD
  bool rock[NRAY] = {};    // the terrain (not a grid or a body)
  dvec3 worldDir[NRAY];    // the last cast's world direction
  int next = 0;
  bool init = false;
};
constexpr double MAXD = 60;

struct ZoneVote { float weight = 0; int priority = -1000000; Preset p{}; bool any = false; std::string name; };

struct EnvState {
  Probe probe;
  std::vector<u32> terrains;   // entities with a Terrain (refreshed each second)
  double terrainsAt = -100;
  ZoneVote zone;               // this frame's winning zone (ReverbZone::update)
  ZoneVote zoneNow;            // the last frame's (what update used)
  std::string override_;
  double overrideUntil = 0;
  AudioEnvironment now;
  int physBudget = 0, terrainBudget = 0, occBudget = 0;
  int raysCast = 0, terrainRays = 0;
  double rayMs = 0;
  bool drawRays = false;
  dvec3 lastOrigin{0}, lastUp{0, 1, 0};
  float smoothSky = 1, smoothEnc = 0;
};
EnvState E;

void initProbe(Probe& p) {
  p.dir[0] = dvec3(0, 1, 0);
  for (int i = 0; i < 6; i++) {
    double a = i * PI / 3, el = 40 * PI / 180;
    p.dir[1 + i] = dvec3(std::cos(a) * std::cos(el), std::sin(el), std::sin(a) * std::cos(el));
  }
  for (int i = 0; i < 8; i++) {
    double a = i * PI / 4 + PI / 8;
    p.dir[7 + i] = dvec3(std::cos(a), 0, std::sin(a));
  }
  p.dir[15] = dvec3(0, -1, 0);
  for (float& d : p.dist) d = -1;
  p.init = true;
}

// the "up" at a world point: the planet's radial, or the flat world's y
dvec3 upAt(dvec3 w) {
  const Scene& sc = engine().scene;
  if (u32 pl = sc.planetAt(w)) {
    dvec3 d = w - sc.world(pl).pos;
    if (glm::length2(d) > 1) return glm::normalize(d);
  }
  if (sc.activeFrame && sc.get(sc.activeFrame)) return glm::normalize(sc.world(sc.activeFrame).rot * dvec3(0, 1, 0));
  return dvec3(0, 1, 0);
}

void refreshTerrains() {
  if (A->now - E.terrainsAt < 1) return;
  E.terrainsAt = A->now;
  E.terrains.clear();
  for (auto& [id, e] : engine().scene.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->rt) E.terrains.push_back(id);
}

// a ray in world space: the physics world (when playing), else / beyond it the terrain's field. terrain: a terrain hit
bool castRay(dvec3 o, dvec3 d, double maxD, double& dist, bool* terrain, bool allowTerrain) {
  Scene& sc = engine().scene;
  const double t0 = nowSeconds();
  bool hit = false;
  if (sc.playing && physics().ready() && sc.activeFrame && sc.get(sc.activeFrame) && E.physBudget > 0) {
    E.physBudget--;
    E.raysCast++;
    WorldXf fx = sc.world(sc.activeFrame);
    RayHit h;
    QueryFilter f;
    f.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);
    if (physics().raycast(fx.toLocal(o), vec3(glm::inverse(fx.rot) * d), maxD, h, f)) {
      dist = h.dist;
      if (terrain) *terrain = h.user == 0 || h.user == sc.activeFrame;
      hit = true;
    }
  }
  if (!hit && allowTerrain && E.terrainBudget > 0) {
    refreshTerrains();
    for (u32 id : E.terrains) {
      Entity* e = sc.get(id);
      Terrain* t = e ? e->get<Terrain>() : nullptr;
      if (!t || !t->rt) continue;
      WorldXf xf = sc.world(e);
      if (t->p.shape == TerrainShape::Sphere && glm::length(xf.pos - o) - (t->p.radius + t->p.maxHeight) > maxD) continue;
      E.terrainBudget--;
      E.terrainRays++;
      dvec3 h;
      if (t->rt->raycast(xf.toLocal(o), glm::inverse(xf.rot) * d, maxD, h)) {
        double dd = glm::distance(xf.toWorld(h), o);
        if (dd < maxD) { dist = dd; hit = true; if (terrain) *terrain = true; }
      }
      break;
    }
  }
  E.rayMs += (nowSeconds() - t0) * 1000;
  return hit;
}

float smooth(float a, float b, float x) { float t = std::clamp((x - a) / (b - a), 0.f, 1.f); return t * t * (3 - 2 * t); }

void lerpPreset(Preset& a, const Preset& b, float t) {
  a.wet += (b.wet - a.wet) * t; a.roomSize += (b.roomSize - a.roomSize) * t; a.damp += (b.damp - a.damp) * t;
  a.predelayMs += (b.predelayMs - a.predelayMs) * t; a.hpf += (b.hpf - a.hpf) * t; a.er += (b.er - a.er) * t;
}

}  // namespace

// ---- the listener's surroundings, every frame ------------------------------------------------------------------------------
void envUpdate(double dt) {
  Scene& sc = engine().scene;
  Probe& P = E.probe;
  if (!P.init) initProbe(P);
  E.physBudget = 40;
  E.terrainBudget = 4;
  E.occBudget = 24;
  E.raysCast = E.terrainRays = 0;
  E.rayMs = 0;
  E.zoneNow = E.zone;
  E.zone = ZoneVote();
  const dvec3 o = A->lpos, up = upAt(o);
  // the up frame: a fixed tangent basis round "up"
  dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 tx = glm::normalize(glm::cross(ref, up)), tz = glm::cross(tx, up);
  if (glm::length(o - E.lastOrigin) > 25) for (float& d : P.dist) d = -1;   // a jump: start over
  E.lastOrigin = o;
  E.lastUp = up;
  const bool live = sc.playing || audio::previewInEditor();
  for (int k = 0; k < (live ? 4 : 0); k++) {   // four rays a frame: the whole set in four frames (none while just editing)
    int i = P.next;
    P.next = (P.next + 1) % NRAY;
    dvec3 d = tx * P.dir[i].x + up * P.dir[i].y + tz * P.dir[i].z;
    P.worldDir[i] = d;
    double dist = 0;
    bool rock = false;
    if (castRay(o + d * 0.3, d, MAXD, dist, &rock, true)) { P.dist[i] = (float)(dist + 0.3); P.rock[i] = rock; }
    else P.dist[i] = -1;
  }
  // what the rays say
  float skyOpen = 0, skyW = 0, horizOpen = 0, sumD = 0, rockN = 0, hits = 0, rockH = 0;
  for (int i = 0; i < 15; i++) {
    const float w = i == 0 ? 3.f : i <= 6 ? 1.f : 0.f;
    if (w > 0) { skyW += w; if (P.dist[i] < 0) skyOpen += w; }
    if (i >= 7 && P.dist[i] < 0) horizOpen += 1;
    if (i >= 7 && P.dist[i] >= 0 && P.rock[i]) rockH += 1;
    if (P.dist[i] >= 0) { sumD += P.dist[i]; hits++; if (P.rock[i]) rockN++; }
  }
  const float sky = skyOpen / skyW, hz = horizOpen / 8, meanD = hits > 0 ? sumD / hits : (float)MAXD;
  const float enc = std::clamp(1 - (0.65f * sky + 0.35f * hz), 0.f, 1.f);
  const float k = 1 - std::exp(-(float)dt / 0.4f);
  E.smoothSky += (sky - E.smoothSky) * k;
  E.smoothEnc += (enc - E.smoothEnc) * k;
  // the estimate: open ground (more echo with walls round: a canyon, a forest), else by size: a room, a hall, a cave
  Preset est = kPresets[0];
  std::string estName = "outdoors";
  const float hitH = 1 - hz;
  if (E.smoothEnc < 0.5f && hitH > 0.4f) {   // open above, things round: trees and walls (a forest), or hills and rock
    lerpPreset(est, kPresets[1], smooth(0.4f, 0.9f, hitH));
    estName = rockH > (8 - horizOpen) * 0.5f ? "outdoors" : "forest";
  }
  if (E.smoothEnc > 0.3f) {
    int encl = meanD < 1.8f ? 5 : meanD < 5 ? 4 : meanD < 14 ? 3 : 2;   // a cab or cockpit, a room, a hall, a cave
    if (rockN > hits * 0.6f && meanD >= 3) encl = 2;  // rock all round: a cave, whatever its size
    Preset in = kPresets[encl];
    if (encl != 5) in.roomSize = encl == 2 ? std::clamp(0.5f + meanD / 18.f, 0.5f, 0.95f) : std::clamp(0.35f + meanD / 25.f, 0.35f, 0.95f);   // rock rings longer
    in.predelayMs = std::clamp(meanD / 343.f * 1000.f, 3.f, 60.f);
    lerpPreset(est, in, smooth(0.3f, 0.8f, E.smoothEnc));
    if (E.smoothEnc > 0.55f) estName = kPresets[encl].name;
  }
  // zones and the override win over the estimate as far as they reach
  Preset fin = est;
  std::string zoneName;
  bool underwater = false;
  if (E.zoneNow.any && E.zoneNow.weight > 0) {
    lerpPreset(fin, E.zoneNow.p, std::min(1.f, E.zoneNow.weight));
    zoneName = E.zoneNow.name;
    underwater = E.zoneNow.p.underwater && E.zoneNow.weight > 0.5f;
  }
  if (!E.override_.empty() && (E.overrideUntil <= 0 || A->now < E.overrideUntil)) {
    int pi = presetOf(E.override_);
    if (pi >= 0) { fin = kPresets[pi]; zoneName = E.override_; underwater = kPresets[pi].underwater; }
  } else if (!E.override_.empty()) E.override_.clear();
  float depth = 0;
  if (live || A->mode != DevMode::Device) {
    WaterQuery w = kit::waterAt(sc, o);
    if (w.inWater && w.depth > 0.05) { underwater = true; depth = (float)w.depth; }
  }
  if (underwater) { fin = kPresets[presetOf("underwater")]; if (zoneName.empty()) zoneName = "underwater"; }
  // to the mixer
  EnvParams& ep = A->mx->envIn.write();
  ep = EnvParams();
  ep.wet = fin.wet;
  ep.roomSize = fin.roomSize;
  ep.damp = fin.damp;
  ep.predelayMs = fin.predelayMs;
  ep.hpf = fin.hpf;
  ep.worldLp = underwater ? std::clamp(1100.f - depth * 40.f, 350.f, 1100.f) : 0.f;
  // early reflections: a tap per wall the rays found (the ground too), panned where it is from the listener's ears
  const dquat inv = glm::inverse(A->lrot);
  int taps = 0;
  for (int i = 0; i < NRAY && taps < MAX_TAPS; i++) {
    if (P.dist[i] < 0 || P.dist[i] > 45 || i == 0) continue;
    if (i >= 1 && i <= 6 && (i % 2)) continue;   // half of the upper ring is enough
    const float d = std::max(0.6f, P.dist[i]);
    float g = fin.er * 0.55f / (1.f + d / 3.f) * (P.rock[i] ? 1.f : 0.8f);
    if (i == 15) g *= 0.5f;   // the ground under the feet
    const vec3 loc = vec3(inv * P.worldDir[i]);
    const float x = std::clamp(loc.x, -1.f, 1.f);
    ep.tapDelay[taps] = 2 * d / 343.f;
    ep.tapL[taps] = g * std::sqrt(0.5f * (1 - x));
    ep.tapR[taps] = g * std::sqrt(0.5f * (1 + x));
    taps++;
  }
  ep.taps = taps;
  A->mx->envIn.publish();
  AudioEnvironment& out = E.now;
  out.enclosure = E.smoothEnc;
  out.sky = E.smoothSky;
  out.meanDistance = meanD;
  out.ceiling = P.dist[0];
  out.ceilingRock = P.rock[0];
  out.wet = fin.wet;
  out.roomSize = fin.roomSize;
  out.damp = fin.damp;
  out.predelayMs = fin.predelayMs;
  out.underwater = underwater;
  out.zone = zoneName;
  out.estimate = estName;
  if (E.drawRays)
    for (int i = 0; i < NRAY; i++) {
      double d = P.dist[i] < 0 ? 4.0 : P.dist[i];
      renderer().line(o + up * -0.3, o + up * -0.3 + P.worldDir[i] * d, P.dist[i] < 0 ? vec4(0.3f, 0.8f, 1, 1) : P.rock[i] ? vec4(1, 0.5f, 0.2f, 1) : vec4(1, 1, 0.3f, 1));
    }
}

// ---- occlusion of one voice (place() in audio.cpp) ------------------------------------------------------------------------
void envOcclusion(Live& l, double dt) {
  const double d = l.distance;
  if (d < 1.0) { l.occT = 0; }
  else if (A->now >= l.occNext && E.occBudget > 0) {
    E.occBudget--;
    l.occNext = A->now + (d < 25 ? 0.1 : d < 80 ? 0.2 : 0.4) + 0.03 * (l.handle % 5);   // staggered
    const dvec3 o = A->lpos, s = l.p.pos, dir = (s - o) / d;
    double hit = 0;
    const double reach = d - 0.6;   // stop short of the source (its own body)
    if (!castRay(o, dir, reach, hit, nullptr, d > 12)) l.occT = 0;
    else {
      double back = 0;   // the wall's thickness: a ray back from the source
      const bool hb = castRay(s, -dir, reach, back, nullptr, false);
      const double thick = hb ? std::max(0.1, d - hit - back) : 1.0;
      float occ = std::clamp(0.55f + (float)thick / 3.f * 0.45f, 0.55f, 1.f);
      // an opening beside the line? probes round the source, one direction per update, remembered for a second
      dvec3 up = E.lastUp, side = glm::cross(dir, up);
      if (glm::length2(side) < 1e-6) side = glm::cross(dir, dvec3(1, 0, 0));
      side = glm::normalize(side);
      static const double offs[6][2] = {{1.5, 0}, {-1.5, 0}, {0, 1.5}, {3, 0}, {-3, 0}, {0, 3}};
      const int k = (int)(l.occNext * 97) % 6;
      const dvec3 q = s + side * offs[k][0] + up * offs[k][1];
      double h1 = 0, h2 = 0;
      const double dq = glm::length(q - o), ds = glm::length(s - q);
      if (dq > 0.5 && !castRay(o, (q - o) / dq, dq, h1, nullptr, false) && !castRay(q, (s - q) / std::max(0.01, ds), std::max(0.0, ds - 0.4), h2, nullptr, false)) {
        l.occOpenUntil = A->now + 1.0;
        l.occOpen = std::abs(offs[k][0]) + offs[k][1] > 2 ? 0.45f : 0.32f;
      }
      if (A->now < l.occOpenUntil) occ = std::min(occ, l.occOpen);
      l.occT = occ;
    }
  }
  l.occ += (l.occT - l.occ) * std::min(1.f, (float)dt * 7);
  l.occLp = 20000.f * std::pow(0.035f, l.occ);   // 700 Hz behind thick rock
}

// a preset's parameters with the early reflections of a typical space round it (walls metres away; 0 open ground)
bool envPreset(const std::string& name, EnvParams& p, float walls) {
  int i = presetOf(name);
  if (i < 0) return false;
  const Preset& x = kPresets[i];
  p = EnvParams();
  p.wet = x.wet; p.roomSize = x.roomSize; p.damp = x.damp; p.predelayMs = x.predelayMs; p.hpf = x.hpf;
  p.worldLp = x.underwater ? 900.f : 0.f;
  int k = 0;
  p.tapDelay[k] = 2 * 1.6f / 343; p.tapL[k] = p.tapR[k] = x.er * 0.55f / (1 + 1.6f / 3) * 0.5f; k++;   // the ground
  if (walls > 0)
    for (int j = 0; j < 8; j++) {
      float d = walls * (0.7f + 0.08f * j), g = x.er * 0.55f / (1 + d / 3), pan = std::sin(j * 0.785f + 0.4f);
      p.tapDelay[k] = 2 * d / 343; p.tapL[k] = g * std::sqrt(0.5f * (1 - pan)); p.tapR[k] = g * std::sqrt(0.5f * (1 + pan)); k++;
    }
  p.taps = k;
  return true;
}

void envDrawPanel() {
  const AudioEnvironment& e = E.now;
  ImGui::Text("%s%s%s", e.estimate.c_str(), e.zone.empty() ? "" : "  zone: ", e.zone.c_str());
  ImGui::TextDisabled("enclosure %.2f  sky %.2f  walls %.1f m  wet %.2f  room %.2f  predelay %.0f ms%s", e.enclosure, e.sky, e.meanDistance, e.wet,
                      e.roomSize, e.predelayMs, e.underwater ? "  UNDERWATER" : "");
  ImGui::TextDisabled("rays this frame %d (terrain %d) %.2f ms", E.raysCast, E.terrainRays, E.rayMs);
  ImGui::Checkbox("draw the rays", &E.drawRays);
  static int ov = 0;
  ImGui::SetNextItemWidth(120);
  ImGui::Combo("##ov", &ov, [](void*, int i) { return i == 0 ? "(estimate)" : kPresets[i - 1].name; }, nullptr, NPRESET + 1);
  ImGui::SameLine();
  if (ImGui::Button("Force")) audio::environmentOverride(ov == 0 ? "" : kPresets[ov - 1].name);
}

}  // namespace aud

// ---- ReverbZone ------------------------------------------------------------------------------------------------------------
using namespace aud;

void ReverbZone::update(Scene& sc, double) {
  if (!A || !entity || !(sc.playing || audio::previewInEditor())) return;
  WorldXf xf = sc.world(entity);
  dvec3 l = xf.toLocal(A->lpos);
  double outside;
  if (shape == 1) outside = glm::length(l) - size.x;
  else {
    dvec3 q = glm::abs(l) - dvec3(size);
    outside = glm::length(glm::max(q, dvec3(0))) + std::min(0.0, std::max({q.x, q.y, q.z}));
  }
  float w = outside <= 0 ? 1.f : blend > 0 ? (float)std::clamp(1 - outside / blend, 0.0, 1.0) : 0.f;
  if (w <= 0) return;
  ZoneVote& z = E.zone;
  if (z.any && (priority < z.priority || (priority == z.priority && w <= z.weight))) return;
  Preset p = kPresets[std::min<int>(preset, NPRESET - 1)];
  if (wet >= 0) p.wet = wet;
  if (roomSize >= 0) p.roomSize = roomSize;
  if (damp >= 0) p.damp = damp;
  p.underwater = p.underwater || underwater;
  z = {w, priority, p, true, kPresets[std::min<int>(preset, NPRESET - 1)].name};
}
void ReverbZone::draw(const Scene& sc, const WorldXf& xf, FrameScene&) const {
  if (sc.playing || !entity || editorSelection() != entity->id) return;
  const vec4 col(0.35f, 0.75f, 1, 1);
  if (shape == 1) {
    for (dvec3 n : {dvec3(1, 0, 0), dvec3(0, 1, 0), dvec3(0, 0, 1)}) renderer().circle(xf.pos, xf.rot * n, size.x, col);
  } else renderer().box(xf.pos, xf.rot, size, col);
}

namespace audio {
AudioEnvironment environment() { return A ? E.now : AudioEnvironment(); }
void environmentOverride(const std::string& preset, float seconds) {
  if (!A) return;
  if (!preset.empty() && presetOf(preset) < 0) { KWARN("audio: no acoustics preset '%s'", preset.c_str()); return; }
  E.override_ = preset;
  E.overrideUntil = seconds > 0 ? A->now + seconds : 0;
}
}  // namespace audio

namespace aud {
void registerAudioEnv() {
  static const std::vector<std::string> presets = [] { std::vector<std::string> v; for (auto& p : kPresets) v.push_back(p.name); return v; }();
  ComponentType t{"ReverbZone", "Audio", "Acoustics inside a box or sphere: a preset (cave, hall, room, vehicle, underwater...), blended in at its edge.", {},
                  [] { return std::make_unique<ReverbZone>(); }};
  t.fields = {enumField(KFIELD(ReverbZone, preset, FieldType::Enum), presets),
              enumField(KFIELD(ReverbZone, shape, FieldType::Enum), {"Box", "Sphere"}),
              KFIELD(ReverbZone, size, FieldType::Vec3, 0.1f, 1000, "half extents (box) / radius in x (sphere), metres"),
              KFIELD(ReverbZone, blend, FieldType::Float, 0, 50, "metres outside it over which it fades"),
              KFIELD(ReverbZone, priority, FieldType::Int),
              inGroup(KFIELD(ReverbZone, wet, FieldType::Float, -1, 1, "reverb level (-1: the preset's)"), "Override"),
              inGroup(KFIELD(ReverbZone, roomSize, FieldType::Float, -1, 1, "(-1: the preset's)"), "Override"),
              inGroup(KFIELD(ReverbZone, damp, FieldType::Float, -1, 1, "high damping (-1: the preset's)"), "Override"),
              inGroup(KFIELD(ReverbZone, underwater, FieldType::Bool, 0, 0, "the world low-passed inside"), "Override")};
  registerComponentType(t);
  registerCommand("audio.env", "audio.env [override <preset> [seconds] | clear | rays on|off]: the listener's acoustics (enclosure from rays, zones, underwater)",
                  [](const std::vector<std::string>& a) -> json {
    if (a.size() >= 3 && a[1] == "override") {
      if (presetOf(a[2]) < 0) return json{{"error", "presets: outdoors forest cave hall room vehicle underwater"}};
      audio::environmentOverride(a[2], a.size() >= 4 ? std::strtof(a[3].c_str(), nullptr) : 0.f);
    } else if (a.size() >= 2 && a[1] == "clear") audio::environmentOverride("");
    else if (a.size() >= 3 && a[1] == "rays") E.drawRays = a[2] == "on" || a[2] == "1";
    const AudioEnvironment e = audio::environment();
    json rays = json::array();
    for (int i = 0; i < NRAY; i++) rays.push_back(E.probe.dist[i]);
    return json{{"estimate", e.estimate}, {"zone", e.zone}, {"enclosure", e.enclosure}, {"sky", e.sky}, {"meanDistance", e.meanDistance},
                {"wet", e.wet}, {"roomSize", e.roomSize}, {"damp", e.damp}, {"predelayMs", e.predelayMs}, {"underwater", e.underwater},
                {"rays", rays}, {"raysThisFrame", E.raysCast}, {"terrainRays", E.terrainRays}, {"rayMs", E.rayMs}};
  });
}
}  // namespace aud
}  // namespace kosmos
