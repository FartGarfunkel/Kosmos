// options.h: player settings for every Kosmos game, from a schema (data/settings_schema.json + the project's
// data/settings_schema.json): graphics quality preset (with the resolution scale, shadows, bloom, FXAA), window and
// vsync, field of view, mouse and stick sensitivity, invert, response curve, dead zone, button labels, rumble, audio
// bus volumes, language, interface and text scale, subtitles/captions, colour-blind filter, toggle-instead-of-hold,
// player name. Values live in the user's settings.json (each id is a dotted path into it); they apply live.
//
// The Options screen (data/ui/shell/options.rml, any project may override it in projects/<p>/ui/shell/) is generated
// from the schema: pages, search, per-row reset, and Controls with press-to-bind rebinding (keyboard/mouse and pad per
// action, clash warnings, reset), the controller setup wizard (maps a pad SDL doesn't know, or one with mixed-up
// buttons, into <user>/gamecontrollerdb.txt) and stick calibration. Gamepad: D-pad/stick move, left/right change a
// value, A selects, B back, Y resets the row, LB/RB change page.
//
// Commands: options.list [page], options.get <id>, options.set <id> <json>, options.reset <id|all>, options.open
// [page] [player], input.bind <action> <binding,...>|reset, input.mode <action> <press|toggle|double|long>, input.pads,
// input.sets <pad> [set...].
#pragma once
#include "core.h"

namespace kosmos {
namespace options {

const json& schema();                                   // the merged schema {"pages": [...], "settings": [...]}
const json* find(const std::string& id);                // one setting's schema entry
json get(const std::string& id);                        // its value (the default if the player never changed it)
bool set(const std::string& id, const json& value);     // clamped/validated, applied, saved; false if unknown/invalid
void reset(const std::string& id);                      // back to the default ("all": every setting)
bool isDefault(const std::string& id);
// game code: be told when a setting changes (registrations from the game module are dropped when it unloads)
void onChange(const std::string& id, std::function<void(const json& value)> fn);
void reload();                                          // re-read the schema files (they hot-reload by themselves)
void applyAll();                                        // push every setting to the engine (start-up, after reset)
float resolutionScale();                                // graphics.resolutionScale (game mode renders views this much smaller)
std::string gpuPreset(std::string* why = nullptr);      // the preset "auto" picks for this GPU (DokuQuest's table)

}  // namespace options

void registerOptions();   // ui.cpp calls it: schema, commands, the Options/wizard/calibration screen controllers

}  // namespace kosmos
