// audio_game.cpp: sound driven by the game, so a world sounds right with no sound code of its own.
//   * Feel events (feelEvent in physics_components): footsteps, jumps, landings, impacts, skids, splashes; a recipe by
//     the surface (ice has its own), louder and brighter with speed, never the same take twice running, a little pitch
//     and level variation each time.
//   * Vehicles: every Vehicle being driven or moving gets a live engine (rpm, load, throttle from its telemetry; size and
//     cylinders from its mass and kind) and tyres (rolling and sliding by the surface under its wheels); hovercraft and
//     flyers get a thruster; the listener moving fast hears the air rush past.
//   * The weather (env::windAt / env::weatherAt, so it matches what is on screen): wind that gusts and howls when it is
//     strong (sheltered indoors), rain on the ground or drumming on a roof, thunder a distance's delay after each
//     lightning flash (vfxLastLightning), from a direction, duller the further.
//   * The place: a bed by what is underfoot and where (grass, sand, snow, a cave, space), birds by day and crickets at
//     night outdoors, drips in caves.
//   * Voices: babble with captions (audio::say, the AI kit's Say node), dialogue lines (a voice file or babble),
//     creature calls; speech ducks the music and the ambience (the mixer's voice-bus sidechain).
//   * AdaptiveMusic: exploration music for the place, combat music on the bar when hostiles near the player have it as
//     their target, intensity layers by how many and by the player's health, stingers.
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <deque>

#include "app.h"
#include "audio_internal.h"
#include "environment.h"
#include "kits.h"
#include "physics.h"
#include "physics_components.h"
#include "ui.h"
#include "vfx.h"

namespace kosmos {
namespace aud {
namespace {

struct GameAudio {
  Rng rng{0xa0d10u};
  double lastFlash = -10;
  struct Thunder { double at; dvec3 pos; float dist; };
  std::vector<Thunder> thunder;
  double tBird = 3, tCricket = 2, tDrip = 3, tCreak = 40, tFrog = 6;
  std::unordered_map<u32, dvec3> lastPos;   // hover/flyer speeds
  std::unordered_map<u32, double> lastSkid;
  // what the panel shows
  float wind = 0, rain = 0, rush = 0, sunElev = 1, temperature = 15;
  bool air = true, day = true;
  std::string ground, bed, weather;
  int vehicles = 0;
  std::deque<std::string> feelLog;
};
GameAudio G;

json& cfg() {
  json& s = settings()["audio"];
  if (!s.is_object()) s = json::object();
  if (!s["auto"].is_object()) s["auto"] = json::object();
  return s["auto"];
}
bool on(const char* k) { return cfg().value(k, true); }
bool sceneLive() { return engine().scene.playing || audio::previewInEditor(); }

float frand(float a, float b) { return a + (b - a) * (float)G.rng.uniform(); }

// a place round the listener: a random direction on the ground plane, `d` metres out, `h` up
dvec3 around(dvec3 up, float dmin, float dmax, float hmin, float hmax) {
  dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 tx = glm::normalize(glm::cross(ref, up)), tz = glm::cross(tx, up);
  double a = G.rng.uniform() * 2 * PI;
  return A->lpos + (tx * std::cos(a) + tz * std::sin(a)) * (double)frand(dmin, dmax) + up * (double)frand(hmin, hmax);
}
dvec3 upAtL() {
  const Scene& sc = engine().scene;
  if (u32 pl = sc.planetAt(A->lpos)) { dvec3 d = A->lpos - sc.world(pl).pos; if (glm::length2(d) > 1) return glm::normalize(d); }
  return dvec3(0, 1, 0);
}

// the sun's height over the listener's horizon (-1..1): a flat world's DayCycle, else the star in the sky
float sunElevation() {
  const Scene& sc = engine().scene;
  for (auto& [id, e] : sc.entities()) {
    if (DayCycle* dc = e->get<DayCycle>()) return (float)std::sin(2 * PI * (dc->now(sc) - 0.25));
  }
  dvec3 up = upAtL();
  for (auto& [id, e] : sc.entities())
    if (e->get<Star>()) return (float)glm::dot(up, glm::normalize(sc.world(e.get()).pos - A->lpos));
  return 1;
}
// air to carry sound: a flat world, or a planet with an atmosphere
bool hasAir() {
  const Scene& sc = engine().scene;
  if (u32 pl = sc.planetAt(A->lpos)) { const Entity* e = sc.get(pl); return e && e->get<Atmosphere>(); }
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) return true;
  return false;
}

// ---- feel sounds ---------------------------------------------------------------------------------------------------------
std::string recipeFor(const std::string& tag, const std::string& name, const char* kind) {
  if (name == "ice") return std::string("synth:ice.") + kind;
  return "synth:" + tag + "." + kind;
}

}  // namespace
}  // namespace aud

using namespace aud;

namespace audio {

void feelSound(const std::string& kind, dvec3 pos, float speed, int surf, bool quiet, u32 entity) {
  if (!A || !on("feel")) return;
  const std::string tag = surfaceSound(surf), name = surf >= 0 ? surface(surf).name : tag;
  PlayParams p;
  p.spatial = true;
  p.pos = pos;
  p.minDistance = 1.5f;
  p.maxDistance = 45;
  p.reverb = 0.2f;
  auto vary = [&](float vol, float pitch) {   // a little different every time
    p.volume = vol * frand(0.84f, 1.0f);
    p.pitch = pitch * frand(0.95f, 1.05f);
  };
  std::string clip;
  if (kind == "step") {
    const float run = std::clamp((speed - 2.5f) / 3.5f, 0.f, 1.f);   // walking 1.4 m/s .. running 6
    vary(quiet ? 0.22f : 0.42f + 0.3f * run, 1.f + 0.06f * run);
    clip = recipeFor(tag, name, "step");
  } else if (kind == "jump") {
    vary(0.3f, 1.05f);
    clip = recipeFor(tag, name, "step");
  } else if (kind == "land" || kind == "impact") {
    vary(std::min(1.0f, 0.35f + speed * 0.07f), std::clamp(1.1f - speed * 0.02f, 0.75f, 1.1f));
    clip = recipeFor(tag, name, kind == "land" ? "step" : "place");
    if (speed > 4) {   // a heavier body to it
      PlayParams q = p;
      q.volume = std::min(1.f, (speed - 4) * 0.1f);
      play(recipeFor(tag, name, "place"), q);
    }
    if (speed > 6) { PlayParams q = p; q.volume = std::min(1.0f, (speed - 6) * 0.12f); play("synth:thud", q); }
  } else if (kind == "skid") {
    Entity* e = engine().scene.get(entity);
    if (e && e->get<Vehicle>() && on("vehicles")) return;   // its tyres are live already
    vary(std::min(1.f, 0.3f + speed * 0.04f), 1);
    clip = recipeFor(tag, name, "dig");
  } else if (kind == "splash") {
    vary(std::min(1.0f, 0.3f + speed * 0.1f), 1);
    clip = speed > 5 ? "synth:splash" : "synth:splash_small";
  } else return;
  play(clip, p);
  G.feelLog.push_back(strf("%s %s %.1f m/s", kind.c_str(), name.c_str(), speed));
  if (G.feelLog.size() > 6) G.feelLog.pop_front();
}

// ---- voices -------------------------------------------------------------------------------------------------------------------
VoiceProfile voiceFor(u32 entity) {
  Rng r(hashCombine(0x70ce, entity));
  VoiceProfile v;
  v.pitch = (float)r.range(95, 260);
  v.formant = (float)r.range(0.85, 1.2) * (v.pitch > 180 ? 1.08f : 0.95f);
  v.triangle = r.chance(0.5);
  v.seed = (int)(r.next() % 1000);
  return v;
}
static float sayCaption(const std::string& text, const std::string& speaker, u32 entity) {
  const float secs = std::max(2.0f, (float)text.size() / 26.f + 1.2f);
  if (entity) {   // only when it is near enough to hear
    const Scene& sc = engine().scene;
    if (const Entity* e = sc.get(entity); e && glm::length(sc.world(e).pos - A->lpos) > 30) return secs;
  }
  ui::caption(text, speaker, secs);
  return secs;
}
int say(const std::string& text, u32 entity, const std::string& speaker, const VoiceProfile& v, float volume) {
  if (!A || text.empty()) return 0;
  PlayParams p;
  p.bus = AudioBus::Voice;
  p.volume = volume;
  p.reverb = 0.12f;
  if (entity && engine().scene.get(entity)) {
    p.spatial = true;
    p.entity = entity;
    p.minDistance = 2.5f;
    p.maxDistance = 40;
  }
  std::string clip = strf("babble:v%.1f,%.3f,%d,%d:", v.pitch, v.formant, v.triangle ? 1 : 0, v.seed) + text;
  int h = play(clip, p);
  sayCaption(text, speaker, entity);
  return h;
}
int line(const std::string& clip, const std::string& caption, const std::string& speaker, u32 entity, float volume) {
  if (!A) return 0;
  if (resolvePath(clip).empty()) return say(caption.empty() ? clip : caption, entity, speaker, entity ? voiceFor(entity) : VoiceProfile(), volume);
  PlayParams p;
  p.bus = AudioBus::Voice;
  p.volume = volume;
  p.reverb = 0.1f;
  if (entity && engine().scene.get(entity)) {
    p.spatial = true;
    p.entity = entity;
    p.minDistance = 3;
    p.maxDistance = 50;
  }
  int h = play(clip, p);
  if (!caption.empty()) sayCaption(caption, speaker, entity);
  return h;
}
int creature(u32 entity, const std::string& species, const std::string& kind, float size, const VoiceProfile* vp) {
  if (!A) return 0;
  PlayParams p;
  p.spatial = entity != 0;
  p.entity = entity;
  p.minDistance = 2 + size;
  p.maxDistance = 40 + 30 * size;
  p.reverb = 0.2f;
  p.pitch = std::clamp(1.f / std::pow(std::max(0.1f, size), 0.35f), 0.5f, 2.f);
  // a synth voice of the species (vx.wolf, wolf_angry, wolf_hurt, wolf_death, wolf_howl) when there is one
  if (!species.empty() && !vp) {
    std::string k = kind == "idle" ? "" : kind == "call" ? "_howl" : "_" + kind;
    snd::SynthInfo si;
    for (const std::string& n : {species + k, species}) if (snd::synthInfo(n, si)) return play("synth:" + n, p);
  }
  VoiceProfile v = vp ? *vp : voiceFor(entity ? entity : (u32)hashString(species));
  if (!vp) { v.pitch = std::clamp(v.pitch * 1.3f / std::pow(std::max(0.1f, size), 0.6f), 40.f, 2500.f); v.formant = std::clamp(1.1f / std::pow(std::max(0.1f, size), 0.4f), 0.4f, 3.f); }
  p.pitch = 1;
  return play(strf("synth:creature:%s:%.1f:%.3f:%.2f:%.2f:%d", kind.c_str(), v.pitch, v.formant, v.rough, v.breath, v.seed), p);
}

}  // namespace audio

namespace aud {
namespace {

// ---- vehicles -------------------------------------------------------------------------------------------------------------------
void vehicles(double dt) {
  Scene& sc = engine().scene;
  G.vehicles = 0;
  if (!sc.playing || !on("vehicles")) return;
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    const Script* s = e->get<Script>();
    const bool driven = s && s->props.is_object() && s->props.value("driver", 0u) != 0;
    PlayParams p;
    p.spatial = true;
    p.entity = id;
    p.minDistance = 3;
    p.maxDistance = 140;
    p.reverb = 0.15f;
    if (Vehicle* v = e->get<Vehicle>()) {
      const VehicleTelemetry& t = v->telemetry;
      if (!driven && std::abs(t.speed) < 0.3f && t.throttle < 0.05f) continue;
      G.vehicles++;
      EngineSound es;
      const float maxR = std::max(1000.f, v->d.maxRpm), minR = std::max(300.f, v->d.minRpm);
      es.rpm = std::max(t.rpm, minR * 0.95f);
      es.throttle = t.throttle;
      es.load = std::clamp(t.throttle * (1.1f - 0.4f * es.rpm / maxR) + (t.shifting ? -0.3f : 0.f), 0.f, 1.f);
      es.size = std::clamp(std::sqrt(v->d.mass / 1300.f), 0.5f, 2.5f);
      es.cylinders = v->d.type == VehicleType::Motorcycle ? 2 : v->d.mass > 3500 ? 6 : 4;
      es.kind = v->d.type == VehicleType::Tracked || v->d.mass > 6000 ? 1 : 0;
      PlayParams pe = p;
      pe.volume = 0.75f;
      audio::engineSound(strf("v%u", id), es, pe);
      // tyres: the mean speed over wheels on the ground, the hardest slide, the surface most wheels are on
      int n = 0, surf = -1;
      float slip = 0, load = 0;
      for (auto& w : t.wheels)
        if (w.contact) {
          n++;
          slip = std::max(slip, std::max(std::abs(w.slipLat) / 0.45f, std::abs(w.slipLong) / 0.6f) - 0.25f);
          if (surf < 0) surf = w.surface;
        }
      if (n > 0) {
        load = (float)n / std::max<size_t>(1, t.wheels.size());
        TyreSound ts;
        ts.speed = std::abs(t.speed);
        ts.slip = std::clamp(slip, 0.f, 1.f);
        ts.load = load * es.size;
        ts.surface = surfaceSound(surf);
        PlayParams pt = p;
        pt.volume = 0.8f;
        audio::tyreSound(strf("v%u", id), ts, pt);
      }
    } else if (HoverCraft* hc = e->get<HoverCraft>()) {
      if (!driven && std::abs(hc->in[0]) < 0.05f) continue;
      G.vehicles++;
      EngineSound es;
      es.kind = 3;
      es.rpm = 3000 + 9000 * std::abs(hc->in[0]);
      es.load = std::abs(hc->in[0]);
      es.size = std::sqrt(hc->mass / 900.f);
      PlayParams pe = p;
      pe.volume = 0.6f;
      audio::engineSound(strf("h%u", id), es, pe);
    } else if (Flyer* fl = e->get<Flyer>()) {
      const dvec3 pos = sc.world(e.get()).pos;
      auto it = G.lastPos.find(id);
      const float spd = it != G.lastPos.end() && dt > 0 ? (float)(glm::length(pos - it->second) / dt) : 0.f;
      G.lastPos[id] = pos;
      const float push = std::max({std::abs(fl->in[0]), std::abs(fl->in[2]), std::abs(fl->in[1]) * 0.5f});
      if (!driven && push < 0.05f && spd < 1) continue;
      G.vehicles++;
      PlayParams pt = p;
      pt.volume = 0.8f;
      pt.maxDistance = 250;
      audio::thrusterSound(strf("f%u", id), std::clamp(0.35f + 0.65f * push + 0.2f * spd / std::max(1.f, fl->maxSpeed), 0.f, 1.2f),
                           std::sqrt(fl->mass / 1200.f), pt);
    }
  }
}

// ---- weather, wind, the place --------------------------------------------------------------------------------------------------
void weather(double dt) {
  Scene& sc = engine().scene;
  const AudioEnvironment envNow = audio::environment();
  const bool live = sceneLive();
  G.air = hasAir();
  G.sunElev = sunElevation();
  G.day = G.sunElev > -0.05f;
  const dvec3 up = upAtL();
  const float shelter = std::clamp(envNow.enclosure * 1.1f, 0.f, 1.f);
  // the air rushing past the listener (relative to the wind)
  if (on("wind") && live && G.air && !envNow.underwater) {
    const dvec3 rel = A->lvel - env::windAt(A->lpos);
    G.rush = (float)glm::length(rel);
    if (G.rush > 7 && glm::length(A->lvel) > 7) {
      PlayParams p;
      p.bus = AudioBus::Ambience;
      p.volume = 0.55f * (1 - 0.7f * shelter);
      p.reverb = 0;
      audio::windSound("rush", G.rush, p);
    }
  }
  if (!live || !on("weather") || !G.air) { G.wind = G.rain = 0; G.weather = G.air ? "-" : "no air"; return; }
  // the weather's wind: gusts come with env::windAt; strong wind howls; walls and a roof shelter from it
  const dvec3 w = env::windAt(A->lpos);
  G.wind = (float)glm::length(w);
  if (G.wind > 1.5f && !envNow.underwater) {
    PlayParams p;
    p.bus = AudioBus::Ambience;
    p.volume = 0.7f * (1 - 0.85f * shelter);
    p.reverb = 0;
    audio::windSound("weather", G.wind, p);
  }
  float inten = 0;
  const WeatherType wt = env::weatherAt(A->lpos, &inten);
  G.weather = wt == WeatherType::Rain ? "rain" : wt == WeatherType::Storm ? "storm" : wt == WeatherType::Snow ? "snow" : wt == WeatherType::Dust ? "dust" : "clear";
  G.rain = (wt == WeatherType::Rain || wt == WeatherType::Storm) ? inten : 0.f;
  if (G.rain > 0.02f && !envNow.underwater) {
    // under a roof (something close overhead that isn't rock): it drums; in a cave: only from the mouth, faint
    const bool roof = envNow.ceiling > 0 && envNow.ceiling < 10 && !envNow.ceilingRock;
    PlayParams p;
    p.bus = AudioBus::Ambience;
    p.reverb = 0.05f;
    p.volume = roof ? 0.8f : 0.75f * (1 - 0.85f * shelter);
    audio::rainSound("weather", G.rain, roof ? 1.f : 0.f, p);
  }
  if (wt == WeatherType::Dust && inten > 0.1f) audio::bedAdd("dusty", inten * 0.6f);
  // thunder: a flash on screen, then the rumble after the distance's delay (343 m/s), from a direction
  const double flash = vfxLastLightning();
  dvec3 strikePos;
  double strikeT = -1;
  // (polish B: the bolt has a place, vfx_lightning.cpp: the thunder comes from where it struck, after the sound's travel
  // time; a flash whose bolt is not there yet waits a frame or two, then falls back to a random distance)
  bool haveStrike = vfxLastLightningStrike(strikePos, &strikeT) && strikeT >= flash - 1e-6;
  if (flash > G.lastFlash + 0.25 && flash > engine().time - 1.0 && (haveStrike || engine().time - flash > 0.1)) {
    G.lastFlash = flash;
    const float u = (float)G.rng.uniform();
    const float d = haveStrike ? (float)glm::distance(strikePos, A->lpos) : 350 + u * u * 5500;   // (random: mostly far)
    dvec3 pos = haveStrike ? strikePos + up * std::min(d * 0.25, 600.0) : around(up, d, d, d * 0.15f, d * 0.4f);   // (the rumble from up the bolt)
    G.thunder.push_back({engine().time + d / 343.0, pos, d});
    KLOG("audio: lightning at %.2f s: thunder from %.0f m in %.2f s%s", flash, d, d / 343.0, haveStrike ? " (the strike)" : "");
  } else if (!(flash > G.lastFlash + 0.25 && flash > engine().time - 1.0) && flash > G.lastFlash) {
    G.lastFlash = flash;   // (a flicker of the same flash, or an old one; a new one waiting for its bolt stays pending)
  }
  for (size_t i = 0; i < G.thunder.size();) {
    if (engine().time >= G.thunder[i].at) {
      PlayParams p;
      p.spatial = true;
      p.pos = G.thunder[i].pos;
      p.bus = AudioBus::Ambience;
      p.minDistance = 600;
      p.maxDistance = 40000;
      p.rolloff = 0.5f;
      p.reverb = 0.5f;
      p.doppler = 0;
      p.occlude = false;
      p.volume = 1;
      p.pitch = std::clamp(1.05f - G.thunder[i].dist / 12000.f, 0.6f, 1.05f);
      audio::play(G.thunder[i].dist < 1800 ? "synth:thunder" : "synth:thunder_far", p);
      KLOG("audio: thunder (%.0f m) at %.2f s", G.thunder[i].dist, engine().time);
      G.thunder.erase(G.thunder.begin() + i);
    } else i++;
  }
  (void)sc;
}

void place(double dt) {
  Scene& sc = engine().scene;
  const AudioEnvironment envNow = audio::environment();
  G.bed.clear();
  G.ground.clear();
  G.temperature = env::temperatureAt(A->lpos);
  if (!sceneLive() || !on("ambience")) return;
  const dvec3 up = upAtL();
  // what is underfoot (player 1's character)
  if (u32 pe = kit::playerEntity(0))
    if (Character* ch = engine().character(pe, false)) { int s = ch->groundSurface(); if (s >= 0) G.ground = surface(s).name; }
  const bool cave = envNow.enclosure > 0.6f && (envNow.estimate == "cave" || envNow.zone == "cave");
  const bool outdoors = envNow.enclosure < 0.45f && !envNow.underwater;
  // a bed for the place, unless the scene has its own (AmbienceBed) or code set one (audio::bed)
  if (A->bedFrame.empty() && A->bedPreset.empty()) {
    std::string b;
    float w = 0.3f;
    if (!G.air) { b = sc.planetAt(A->lpos) ? "airless" : "space"; w = 0.5f; }
    else if (cave) { b = "cave"; w = 0.8f; }
    else if (outdoors) {
      if (G.ground == "snow" || G.ground == "ice" || G.temperature < -2) b = "frozen";
      else if (G.ground == "sand") b = "dusty";
      else b = "lush";
      w = G.day ? 0.25f : 0.18f;
    }
    if (!b.empty()) { audio::bedAdd(b, w); G.bed = b; }
  }
  if (!G.air || envNow.underwater) return;
  const bool raining = G.rain > 0.3f;
  // birds by day outdoors (a few species per area), crickets on warm nights, frogs where it is damp, drips in caves
  G.tBird -= dt; G.tCricket -= dt; G.tDrip -= dt; G.tCreak -= dt; G.tFrog -= dt;
  if (G.tBird <= 0) {
    G.tBird = frand(1.5f, 6);
    if (outdoors && G.day && !raining && G.temperature > 0 && G.wind < 14) {
      const u64 cell = hashCombine((u64)std::floor(A->lpos.x / 200), hashCombine((u64)std::floor(A->lpos.y / 200), (u64)std::floor(A->lpos.z / 200)));
      PlayParams p;
      p.spatial = true;
      p.pos = around(up, 10, 35, 3, 12);
      p.bus = AudioBus::Ambience;
      p.volume = frand(0.25f, 0.5f);
      p.maxDistance = 90;
      p.minDistance = 4;
      p.reverb = 0.25f;
      audio::play(strf("synth:bird:%d", (int)((cell + G.rng.next() % 3) % 997)), p);
    }
  }
  if (G.tCricket <= 0) {
    G.tCricket = frand(0.5f, 1.8f);
    if (outdoors && !G.day && !raining && G.temperature > 8) {
      PlayParams p;
      p.spatial = true;
      p.pos = around(up, 4, 18, -0.5f, 0.2f);
      p.bus = AudioBus::Ambience;
      p.volume = frand(0.15f, 0.35f);
      p.maxDistance = 40;
      audio::play("synth:cricket", p);
    }
  }
  if (G.tFrog <= 0) {
    G.tFrog = frand(3, 9);
    if (outdoors && !G.day && env::humidityAt(A->lpos) > 0.7f && G.temperature > 6) {
      PlayParams p;
      p.spatial = true;
      p.pos = around(up, 8, 25, -0.5f, 0.2f);
      p.bus = AudioBus::Ambience;
      p.volume = frand(0.2f, 0.4f);
      audio::play("synth:frog", p);
    }
  }
  if (G.tDrip <= 0) {
    G.tDrip = frand(1.2f, 4.5f);
    if (cave) {
      PlayParams p;
      p.spatial = true;
      p.pos = around(up, 2, 12, -1, 4);
      p.bus = AudioBus::Ambience;
      p.volume = frand(0.2f, 0.5f);
      p.reverb = 0.6f;
      audio::play("synth:drip", p);
    }
  }
  if (G.tCreak <= 0) {
    G.tCreak = frand(25, 70);
    if (cave) {
      PlayParams p;
      p.spatial = true;
      p.pos = around(up, 15, 40, -5, 5);
      p.bus = AudioBus::Ambience;
      p.volume = 0.35f;
      p.reverb = 0.7f;
      audio::play("synth:cave_creak", p);
    }
  }
}

}  // namespace

void gameAudioUpdate(double dt) {
  vehicles(dt);
  weather(dt);
  place(dt);
}

json gameStatus() {
  json f = json::array();
  for (auto& s : G.feelLog) f.push_back(s);
  return json{{"weather", G.weather}, {"wind", G.wind}, {"rain", G.rain}, {"rush", G.rush}, {"air", G.air}, {"day", G.day}, {"sun", G.sunElev},
              {"temperature", G.temperature}, {"ground", G.ground}, {"bed", G.bed}, {"vehicles", G.vehicles}, {"thunderWaiting", (int)G.thunder.size()},
              {"feel", f}};
}

void gameDrawPanel() {
  for (const char* k : {"feel", "vehicles", "wind", "weather", "ambience"}) {
    bool v = on(k);
    if (ImGui::Checkbox(k, &v)) { cfg()[k] = v; saveSettings(); }
    ImGui::SameLine();
  }
  ImGui::NewLine();
  ImGui::TextDisabled("weather %s  wind %.1f m/s  rain %.2f  rush %.1f m/s  %s  sun %.2f  %.0f C", G.weather.c_str(), G.wind, G.rain, G.rush,
                      G.air ? "air" : "no air", G.sunElev, G.temperature);
  ImGui::TextDisabled("ground %s  bed %s  vehicles %d  thunder waiting %d", G.ground.empty() ? "-" : G.ground.c_str(), G.bed.empty() ? "-" : G.bed.c_str(),
                      G.vehicles, (int)G.thunder.size());
  for (auto& s : G.feelLog) ImGui::TextDisabled("  %s", s.c_str());
}

}  // namespace aud

// ---- AdaptiveMusic ---------------------------------------------------------------------------------------------------------------
namespace {
struct AdaptiveRt { double calmSince = -1, combatSince = -1, moodSince = 0; std::string mood, wanted; bool combat = false; float inten = 0; };
std::unordered_map<const AdaptiveMusic*, AdaptiveRt> g_adaptive;

std::string placeMood(const Scene& sc) {
  const AudioEnvironment e = audio::environment();
  if (e.underwater) return "underwater";
  const dvec3 lp = A->lpos;
  const u32 planet = sc.planetAt(lp);
  bool flat = false;
  for (auto& [id, en] : sc.entities()) if (Terrain* t = en->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) { flat = true; break; }
  if (!planet && !flat) return e.enclosure > 0.6f ? "ship" : "space";
  const bool cave = e.enclosure > 0.6f && e.estimate == "cave";
  std::string base = flat ? "surface" : "world";
  if (cave) return flat ? "cave" : "world:*:cave";
  float inten = 0;
  WeatherType wt = env::weatherAt(lp, &inten);
  if (inten > 0.35f) {
    if (wt == WeatherType::Rain || wt == WeatherType::Storm) return base + ":*:rain";
    if (wt == WeatherType::Snow) return base + ":*:snow";
    if (wt == WeatherType::Dust) return base + ":*:sand";
  }
  float elev = 1;
  for (auto& [id, en] : sc.entities())
    if (DayCycle* dc = en->get<DayCycle>()) { elev = (float)std::sin(2 * PI * (dc->now(sc) - 0.25)); break; }
  if (!flat && planet) {
    const Entity* pe = sc.get(planet);
    if (pe && !pe->get<Atmosphere>()) return "world:airless";
    return "world";
  }
  return elev < -0.05f ? "surface:plains:night" : "surface";
}
}  // namespace

void AdaptiveMusic::onRemove(Scene&) { g_adaptive.erase(this); }
void AdaptiveMusic::update(Scene& sc, double) {
  if (!sc.playing) { g_adaptive.erase(this); intensity = 0; state.clear(); return; }   // each play starts afresh
  if (!A || !entity || !entity->enabled) return;
  AdaptiveRt& R = g_adaptive[this];
  const double now = engine().time;
  const u32 player = kit::playerEntity(0);
  const Entity* pe = sc.get(player);
  const dvec3 pp = pe ? sc.world(pe).pos : A->lpos;
  // hostiles near the player that have it as their target (Perception), and those that know of it
  int hunting = 0, aware = 0;
  for (auto& [id, e] : sc.entities()) {
    const Perception* p = e->get<Perception>();
    if (!p || !e->enabled || id == player) continue;
    if (const Health* h = e->get<Health>(); h && h->dead) continue;
    const double d = glm::length(sc.world(e.get()).pos - pp);
    if (p->target == player && d < combatRadius) hunting++;
    else if (const auto* k = p->find(player); k && k->hostile && d < combatRadius * 1.5) aware++;
  }
  float hp = 1;
  if (pe) if (const Health* h = pe->get<Health>(); h && h->max > 0) hp = std::clamp(h->current / h->max, 0.f, 1.f);
  const bool fight = hunting > 0;
  if (fight) { R.calmSince = -1; if (!R.combat) { R.combat = true; R.combatSince = now; if (!combat.empty()) { audio::music(combat, 0, 2, (MusicSync)std::min<u8>(sync, 3)); R.mood = combat; } if (stingers) audio::musicStinger("combat", MusicSync::Beat); } }
  else if (R.combat) {
    if (R.calmSince < 0) R.calmSince = now;
    if (now - R.calmSince > calmDelay) {
      R.combat = false;
      if (stingers && now - R.combatSince > 5) audio::musicStinger(hp > 0 ? "victory" : "defeat", MusicSync::Bar);
      R.mood.clear();   // back to exploring (below)
    }
  }
  float want = R.combat ? std::min(1.f, 0.65f + 0.1f * std::min(3, hunting) + (hp < 0.35f ? 0.2f : 0.f)) : aware > 0 ? 0.35f : hp < 0.3f ? 0.25f : 0.f;
  R.inten += (want - R.inten) * 0.05f;
  if (std::abs(R.inten - audio::musicIntensity()) > 0.02f) audio::musicIntensity(R.inten);
  intensity = R.inten;
  state = R.combat ? "combat" : aware > 0 || hp < 0.3f ? "danger" : "explore";
  if (!R.combat) {   // the place's music, changed on the bar once the place has stayed different for a while
    std::string z = aud::zoneMood();
    std::string m = !z.empty() ? z : explore == "auto" || explore.empty() ? placeMood(sc) : explore;
    if (m != R.wanted) { R.wanted = m; R.moodSince = now; }
    if (m != R.mood && (R.mood.empty() || now - R.moodSince > 6)) {
      R.mood = m;
      if (audio::musicNow() != m) audio::music(m, 0, 4, (MusicSync)std::min<u8>(sync, 3));
    }
  }
}

namespace aud {
void registerAudioGame() {
  ComponentType t{"AdaptiveMusic", "Audio", "Music from the game: the place's mood, combat on the bar when hostiles target the player, intensity layers, stingers.", {},
                  [] { return std::make_unique<AdaptiveMusic>(); }};
  t.fields = {KFIELD(AdaptiveMusic, explore, FieldType::String, 0, 0, "a mood or style; auto: by the place (planet, cave, night, weather)"),
              KFIELD(AdaptiveMusic, combat, FieldType::String, 0, 0, "the music while hostiles hunt the player"),
              KFIELD(AdaptiveMusic, combatRadius, FieldType::Float, 1, 500, "metres from the player"),
              KFIELD(AdaptiveMusic, calmDelay, FieldType::Float, 0, 60, "seconds without hostiles before it calms down"),
              enumField(KFIELD(AdaptiveMusic, sync, FieldType::Enum), {"Now", "Beat", "Bar", "End"}),
              KFIELD(AdaptiveMusic, stingers, FieldType::Bool),
              inGroup(KFIELD(AdaptiveMusic, intensity, FieldType::Float, 0, 1, "read-only"), "State"),
              inGroup(KFIELD(AdaptiveMusic, state, FieldType::String, 0, 0, "read-only"), "State")};
  registerComponentType(t);
  // the AI kit's Say node (and anything sending "say"): babble with a caption
  kit::on("say", [](Scene& sc, const kit::Event& ev) {
    if (!A || !on("voices")) return;
    std::string text = ev.args.value("text", "");
    const Entity* e = sc.get(ev.entity);
    audio::say(text, ev.entity, e ? kit::displayName(*e) : "", audio::voiceFor(ev.entity), 0.7f);
  });
  registerCommand("audio.say", "audio.say <text> [entity] [pitch]: babble a line with a caption (at an entity: 3D)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.say <text> [entity] [pitch]"}};
    u32 ent = 0;
    if (a.size() >= 3) if (Entity* e = kit::entityArg(a[2])) ent = e->id;
    VoiceProfile v = ent ? audio::voiceFor(ent) : VoiceProfile();
    if (a.size() >= 4) v.pitch = std::strtof(a[3].c_str(), nullptr);
    return json{{"handle", audio::say(a[1], ent, ent ? kit::displayName(*engine().scene.get(ent)) : "", v)}};
  });
  registerCommand("audio.creature", "audio.creature <species|-> [idle|call|angry|hurt|death] [size] [entity]: a creature's call", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.creature <species|-> [kind] [size] [entity]"}};
    u32 ent = 0;
    if (a.size() >= 5) if (Entity* e = kit::entityArg(a[4])) ent = e->id;
    int h = audio::creature(ent, a[1] == "-" ? "" : a[1], a.size() >= 3 ? a[2] : "idle", a.size() >= 4 ? std::strtof(a[3].c_str(), nullptr) : 1.f);
    return json{{"handle", h}};
  });
  registerCommand("audio.feel", "audio.feel <step|land|impact|jump|splash> <surface material> [speed] [x y z]: play a feel event's sound (tests)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 3) return json{{"error", "audio.feel <kind> <surface> [speed] [x y z]"}};
    dvec3 lp;
    dquat lr;
    audio::listener(lp, lr);
    dvec3 pos = lp + lr * dvec3(0, -1.6, 0);
    if (a.size() >= 7) pos = lp + lr * dvec3(std::strtod(a[4].c_str(), nullptr), std::strtod(a[5].c_str(), nullptr), std::strtod(a[6].c_str(), nullptr));
    audio::feelSound(a[1], pos, a.size() >= 4 ? std::strtof(a[3].c_str(), nullptr) : 1.4f, surfaceIndex(a[2]), false, 0);
    return "ok";
  });
}
}  // namespace aud
}  // namespace kosmos
