// sounds.cpp: the game's sounds, a small example of the engine's audio API (engine/audio.h). Everything is read from
// the players' state each frame (playerUpdate in game.cpp is untouched): footsteps by the ground's material, a thud on
// landing, the jetpack's held roar (with its ignition and its sputter when the fuel runs out), the multitool's beam
// while it works and the ground it digs. Held sounds (audio::hold) fade out by themselves when no longer asked for, so
// a hot reload or a Stop never leaves one hanging.
#include "kosmos.h"

using namespace kosmos;

namespace {

// the terrain's materials (data/materials.json) -> the synth's surface recipes (<surface>.step / .dig in sfx.json)
const char* surfaceOf(const std::string& m) {
  if (m == "soil") return "dirt";
  if (m == "sand") return "sand";
  if (m == "snow") return "snow";
  if (m == "metal" || m == "dark_metal") return "metal";
  if (m == "wood") return "wood";
  if (m == "crystal" || m == "glass_blue" || m == "glow") return "glass";
  return "stone";   // rock, deeprock, ores, concrete, brick
}
std::string surfaceAt(const Entity* planet, dvec3 local) {
  const Terrain* t = planet ? planet->get<Terrain>() : nullptr;
  if (!t || !t->rt) return "stone";
  return surfaceOf(materials()[t->rt->gen().materialAt(local, nullptr)].name);
}

struct PlayerSound { double stride = 0, fuel = 1, lastDig = 0; bool ground = true, jetting = false, working = false; float fall = 0; };
std::unordered_map<u32, PlayerSound> g_state;   // per player entity (rebuilt after a hot reload)

void update(double dt) {
  Engine& en = engine();
  if (!en.playing() || en.paused || dt <= 0) return;
  for (auto& lp : en.players) {
    Entity* e = en.scene.get(lp.entity);
    Script* s = e ? e->get<Script>() : nullptr;
    Character* ch = e ? en.character(e->id, false) : nullptr;
    Entity* planet = e ? en.scene.get(e->parent) : nullptr;
    if (!s || !ch || !planet) continue;
    PlayerSound& ps = g_state[e->id];
    WorldXf pxf = en.scene.world(planet);
    dvec3 up = dvec3(ch->up()), feetL = ch->position() - up * (ch->height * 0.5 + 0.05);
    dvec3 feet = pxf.toWorld(feetL);
    vec3 v = ch->velocity();
    float upV = glm::dot(v, ch->up()), flat = glm::length(v - ch->up() * upV);

    // footsteps: one a stride (longer when running), by the ground under the feet; landing hard: a thud
    if (ch->onGround()) {
      if (!ps.ground && ps.fall > 6) {   // (a drop of about 2 m or more)
        audio::playAt("synth:" + surfaceAt(planet, feetL) + ".step", feet, std::min(1.f, ps.fall / 8));
        audio::playAt("synth:thud", feet, std::min(0.8f, ps.fall / 12));
        ps.stride = 0;
      }
      ps.stride += flat * dt;
      if (flat > 0.5f && ps.stride > (flat > 6 ? 1.9 : 1.4)) {
        ps.stride = 0;
        audio::playAt("synth:" + surfaceAt(planet, feetL) + ".step", feet, 0.55f);
      }
      ps.fall = 0;
    } else ps.fall = std::max(ps.fall, -upV);
    ps.ground = ch->onGround();

    // the jetpack: fuel going down = burning (game.cpp spends it only while thrusting)
    double fuel = s->props.value("jet", 1.0);
    bool jet = fuel < ps.fuel - 1e-7;
    if (jet) {
      if (!ps.jetting) audio::playAt("synth:jetpack_ignite", feet, 0.8f);
      PlayParams p;
      p.spatial = true;
      p.entity = e->id;
      p.minDistance = 3;
      p.volume = 0.7f;
      p.pitch = 0.9f + 0.2f * (float)fuel;
      audio::hold(strf("jet%u", e->id), "synth:jetpack", p);
    }
    if (ps.fuel > 0.01 && fuel <= 0.01) audio::playAt("synth:jetpack_sputter", feet, 0.8f);
    ps.jetting = jet;
    ps.fuel = fuel;

    // the multitool: its beam while it works (lastUse is stamped on every edit; held on a moment through the pauses
    // when the player drops into the hole it dug), the dig of the ground it bites
    int tool = s->props.value("tool", 0);
    bool working = tool <= 2 && en.time - s->props.value("lastUse", -10.0) < (ps.working ? 0.6 : 0.2);
    dvec3 hand = lp.cam.pos + lp.cam.forward() * 0.6 - lp.cam.up() * 0.3;
    if (working != ps.working) audio::playAt(working ? "synth:multitool_on" : "synth:multitool_off", hand, 0.6f);
    ps.working = working;
    if (working) {
      PlayParams p;
      p.spatial = true;
      p.pos = hand;
      p.minDistance = 2;
      p.volume = 0.6f;
      audio::hold(strf("tool%u", e->id), "synth:multitool", p);
      const json& aim = s->props["aim"];
      if (tool == 0 && aim.is_object() && en.time - ps.lastDig > 0.16) {
        ps.lastDig = en.time;
        dvec3 at = lp.cam.pos + lp.cam.forward() * aim.value("dist", 2.0);
        audio::playAt("synth:" + std::string(surfaceAt(planet, pxf.toLocal(at))) + ".dig", at, 0.7f);
      }
    }
  }
}

}  // namespace

// called from kosmos_game_load (game.cpp)
void registerGameSounds(Engine* en) {
  g_state.clear();
  en->addUpdateHook(update);
  audio::preload("synth:jetpack", true);
  audio::preload("synth:multitool", true);
  for (const char* s : {"synth:jetpack_ignite", "synth:jetpack_sputter", "synth:multitool_on", "synth:multitool_off"}) audio::preload(s);
}
