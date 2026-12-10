// ui_demo.cpp: how game code drives the game UI (engine/ui.h). The documents are in ../ui/ (hud.rml, terminal.rml...),
// placed by the UIDocument components of scenes/ui_demo.json. Registered from kosmos_game_load (game.cpp).
//  - ui::setVar feeds the data model the documents bind to (here: stamina drains while running, comes back at rest)
//  - ui::onEvent hears actions from documents (buttons' onclick="...", emit(...)) and data-model edits ("var:<name>")
// Everything registered here is dropped when the module hot-reloads, like commands and behaviours.
#include "kosmos.h"

using namespace kosmos;

void registerUiDemo(Engine* en) {
  // stamina: a per-player value; each local player's HUD shows its own
  en->addUpdateHook([en](double dt) {
    static double stamina[8] = {64, 100, 100, 100, 100, 100, 100, 100};
    if (!en->playing() || en->paused) return;
    for (auto& lp : en->players) {
      if (lp.index >= 8) continue;
      bool moving = std::abs(actions().axis("move_back", "move_forward", en->input, lp.pad)) + std::abs(actions().axis("move_left", "move_right", en->input, lp.pad)) > 0.1f;
      bool running = (lp.pad >= 0 || en->gameInput) && moving && actions().down("run", en->input, lp.pad);
      double& st = stamina[lp.index];
      int before = (int)st;
      st = std::clamp(st + (running ? -18.0 : 9.0) * dt, 0.0, 100.0);
      if ((int)st != before) ui::setVar("hud.stamina", (int)st, lp.index);   // the HUD's bar is bound to it
    }
  });
  // the terminal's beacon button (data-event-click="emit('set', 'terminal.beacon', ...)") changes the model; react here
  ui::onEvent("var:terminal", [](const ui::Event& e) {
    KLOG("terminal: beacon %s, %d ping(s)", e.value.value("beacon", false) ? "on" : "off", e.value.value("clicks", 0));
  });
  ui::onEvent("var:profile", [](const ui::Event& e) { KLOG("player name: %s", e.value.value("name", std::string()).c_str()); });
}
