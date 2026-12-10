// game.cpp: the game code of this project. Rebuild it (F7 in the editor) and the running editor swaps it in.
// Everything the engine offers is in kosmos.h. Behaviours attach to entities through a Script component (by name);
// per-entity state goes in Script::props (JSON: saved, and kept across hot reloads).
#include <SDL.h>

#include "kosmos.h"

using namespace kosmos;

namespace {

// An example behaviour: spins its entity. Add a Script component with behaviour "Spinner" to any entity.
void spinnerUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  double speed = s.props.value("degreesPerSecond", 45.0);
  e.rot = glm::normalize(glm::angleAxis(glm::radians(speed * dt), dvec3(0, 1, 0)) * e.rot);
}

}  // namespace

void registerUiDemo(Engine* en);   // ui_demo.cpp: game code driving the game UI
void registerKitsDemo(Engine* en);   // kits_demo.cpp: the gameplay kits (health, items, AI...) from game code

KOSMOS_GAME_EXPORT int kosmos_game_api() { return KOSMOS_GAME_API; }

KOSMOS_GAME_EXPORT void kosmos_game_load(Engine* en, bool reload) {
  // The player: the engine's built-in "Character" controller (walk, run, jump, first/third person, gamepad).
  // Replace it with your own behaviour named "Player" when the game needs more.
  registerBehaviour({"Spinner", "Turns its entity round its up axis.", nullptr, nullptr, spinnerUpdate});
  registerUiDemo(en);
  registerKitsDemo(en);
  KLOG("game module %s", reload ? "reloaded" : "loaded");
}

KOSMOS_GAME_EXPORT void kosmos_game_unload(Engine*) {}
