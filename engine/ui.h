// ui.h: the game UI (what players see: HUDs, menus, inventories, dialogue, in-world screens). The editor keeps ImGui.
//
// Documents are RmlUi files: .rml (HTML-like) styled by .rcss (CSS-like), with data bindings, animations, transitions,
// gradients, filters. They live in projects/<p>/ui/ (the engine's data/ui/ is the fallback, with the default theme
// data/ui/theme.rcss) and hot-reload when saved (documents, style sheets, images, language files).
//
// Where they show:
//  - Screen space: every local player has its own UI drawn into its own view (split-screen, the editor's play
//    viewport, game mode, Run in window), scaled to the view (settings: gameUiScale, uiScaleMode "screen"|"dpi").
//  - World space: a UIDocument with worldSpace on draws its document onto a quad at its entity (screens, computers,
//    signs), depth-tested against the scene; the crosshair (or the free mouse) points and clicks at it.
//
// In a document:
//  - <body data-model="game"> binds to the data model every surface shares. Game code fills it with ui::setVar
//    ("player.health", 72); RmlUi bindings read it: {{ player.health }}, data-for="item : inventory",
//    data-style-width="player.health + '%'", data-value="settings.volume" (two-way: changes come back as events
//    "var:<name>"). Built in: ui.player, ui.gamepad (the last input was a pad), ui.lang, ui.languages, ui.scale.
//  - Localization: [[key]] in text is looked up in data/lang/<code>.json and projects/<p>/data/lang/<code>.json
//    (project wins, English is the fallback); in bindings {{ 'key' | tr }}.
//  - Actions: on<event>="..." attributes (onclick, onchange, onsubmit, onback...) hold actions separated by ';'.
//    Built in: close [doc], open <doc>, toggle <doc>, back, resume, quit, lang <code>, set <var> <json>,
//    cmd <console command>, uiscale [value]. Every action also goes to ui::onEvent(action) handlers (game code,
//    scripts later). In bindings: data-event-click="emit('buy', item.id)".
//  - Body attributes: capture="true" (takes the player's input: shows the cursor, the game stops reacting; menus),
//    pause="true" (pauses the game while open), onback="..." (what Back / Escape / pad B does; default: close).
//  - Gamepad: elements with `nav: auto` (the theme gives it to buttons) are walked with the D-pad / left stick;
//    confirm (A / Enter) clicks, back (B / Escape) runs onback, Y sends "reset" (ui_reset), LB/RB "prev"/"next".
//    Bindings: ui_up/down/left/right/confirm/back/next/prev/reset in data/input.json. A on a text field opens the
//    on-screen keyboard (ui_imgui.cpp). onmenu="..." on the body: what Start / Escape ("menu") does while it is open.
//  - Button prompts: <glyph action="jump"/> (key cap or pad button in the pad's own labels, follows the device in use).
//  - C++ screens: <body controller="name"> hands the document to engine code (options, padsetup, calibrate, title,
//    pause, load, multiplayer, credits: ui_options.cpp, ui_shell.cpp). "@ui/x" links the project's ui/x, else data/ui/x.
//  - Player settings (options.h) apply live; access.textScale scales every document's text (theme sizes are em).
#pragma once
#include "scene.h"

namespace kosmos {

// A document on screen (shown while playing) or on a quad in the world.
struct UIDocument : Component {
  static constexpr const char* TYPE = "UIDocument";
  const char* typeName() const override { return TYPE; }
  std::string path = "ui/hud.rml";   // project-relative .rml (falls back to the engine's data/ folder)
  bool visible = true;                // screen: shown while playing; a toggleAction flips it
  int order = 0;                      // higher draws on top
  bool worldSpace = false;            // on a quad at this entity, facing its +Z (in-world screens, signs)
  vec2 size{1.6f, 0.9f};              // world space: metres (times the entity's scale)
  float pixelsPerMetre = 600;         // world space: texture resolution
  int player = -1;                    // screen space: which local player (-1 every player)
  std::string toggleAction;           // input action that shows/hides it ("menu" for a pause menu, "inventory")
  bool interactive = true;            // world space: the crosshair / mouse can point and click
  float interactDistance = 5;         // world space: metres
  float emissive = 0;                 // world space: 0 lit by the scene (sun and its shadows, sky, lamps) like a printed
                                      // sign; 1 glows by itself like a screen (night or day); in between: a backlit sign
  void onRemove(Scene&) override;
};

namespace ui {

struct Event {
  std::string action;               // the action word (onclick="buy sword" -> "buy"), emit()'s first argument, "var:<name>"
  std::vector<std::string> args;    // the words after it
  std::string type;                 // the RmlUi event: click, change, submit, back... ("var" for data model changes)
  std::string doc;                  // the document's path
  std::string element;              // the element's id
  json value;                       // the element's value (inputs, sliders, selects), or the variable's new value
  int player = 0;                   // local player (-1: a world-space panel)
};
using EventFn = std::function<void(const Event&)>;

// Open a screen-space document for a local player (-1: every player, also those who join later). Opening an open
// document shows it again on top. Returns a handle (0 if it failed to load; see the log / the UI panel).
int open(const std::string& doc, int player = 0);
void close(const std::string& doc, int player = -1);   // "" or "*": every screen document opened by code
bool isOpen(const std::string& doc, int player = 0);
void toggle(const std::string& doc, int player = 0);
void reload();                                         // every document (saving a file does this by itself)

// The data model: dotted paths into JSON ("hud.health", "inventory" = an array of objects). player -1: everyone.
void setVar(const std::string& path, const json& value, int player = -1);
json getVar(const std::string& path, int player = 0);

// Actions from documents ("*" receives all). Registrations from the game module are dropped when it reloads.
void onEvent(const std::string& action, EventFn fn);
void emit(const Event& e);   // run an action as if a document sent it (built-ins included)

// Localization: string tables data/lang/<code>.json (+ the project's), {name} placeholders filled from args.
std::string tr(const std::string& key, const json& args = json::object());
void setLanguage(const std::string& code);   // saved in settings ("language"); documents reload
const std::string& language();
std::vector<std::string> languages();

bool capturing(int player = 0);   // a document that takes input (a menu) is open for this local player

// ---- the default game shell (engine-provided, data/ui/shell/; a project overrides any file in projects/<p>/ui/shell/)
// Title (Continue = the latest save, New game, Load with thumbnails, Multiplayer: host / join / LAN with progress,
// Options, Credits from third_party/VERSIONS.md + NOTICES.md + the project's credits, Quit) and the pause menu
// (Resume, Save, Load, Options, Leave for split-screen players 2-4, Quit to title). Exported games (--release) and
// `--game --title` start at the title; Escape / Start opens the pause menu in game mode (pads also in editor Play).
// project.json "shell": {"title": false} skips the title; {"pause": "ui/my_pause.rml"} uses another pause menu.
// Screens: "title" "pause" "options" "load" "save" "multiplayer" "credits". Commands: shell.open, shell.title.
int openShell(const std::string& screen, int player = 0);
// Captions / subtitles at the bottom of every player's view (unless the player turned subtitles off), with the speaker.
void caption(const std::string& text, const std::string& speaker = "", float seconds = 4, int player = -1);
// A short message at the top right (controller connected, saved...).
void notify(const std::string& text, float seconds = 3, int player = -1);
// Button prompts: the binding of an action as players see it, for the device they use (pad labels follow the pad's
// make or the player's choice: Xbox, PlayStation, Nintendo). In documents: <glyph action="jump"/> (an icon or key
// cap, kept up to date), or <span data-rml="'jump' | glyph"></span>. glyphText is plain text ("A", "Space").
std::string glyphText(const std::string& action, int player = 0);
std::string glyphMarkup(const std::string& action, int player = 0);
// the same for ImGui HUDs (Engine::addHud): draws the button at x, y (top-left, ImGui coordinates), returns its width
float drawGlyph(struct ImDrawList* dl, float x, float y, float height, const std::string& action, int player = 0);

}  // namespace ui

void registerUi();   // app.cpp: RmlUi, the UIDocument component, ui.* commands, the "UI" editor panel
struct LocalPlayer;
namespace ui {
// app.cpp (engine side): a game-mode view rendered smaller (resolution scale) gets its UI on the window, crisp
void drawScaledUi(LocalPlayer& p, ivec4 rectBottomLeft);
// app.cpp: gamepads for ImGui menus and modals (one feeder, DokuQuest's feedNav) and the on-screen keyboard for ImGui
// text fields: imguiPadInput between the backend's NewFrame and ImGui::NewFrame, imguiOverlay before ImGui::Render
void imguiPadInput(bool gameMenu);   // gameMenu: the ImGui fallback pause menu is open
void imguiOverlay();
bool imguiPadWanted();   // ImGui takes the pad this frame (the editor's own UI, an ImGui menu or modal)
}  // namespace ui

}  // namespace kosmos
