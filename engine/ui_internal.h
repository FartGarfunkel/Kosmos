// ui_internal.h: what the game UI's files share (ui.cpp: RmlUi, documents, data model, localization, actions;
// ui_input.cpp: input routing, navigation and consumption; ui_render.cpp: drawing into views and world panels;
// ui_editor.cpp: the component, commands and the UI panel). Not for other engine files: they use ui.h.
#pragma once
#include <RmlUi/Core.h>
#include <RmlUi_Renderer_GL3.h>

#include <map>
#include <set>

#include "app.h"
#include "ui.h"

namespace kosmos::uii {

// RmlUi's OpenGL 3 renderer (third_party/rmlui/Backends) with images loaded through stb (PNG, JPG, TGA...).
class GlRenderer : public RenderInterface_GL3 {
 public:
  Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override;
  void ReleaseTexture(Rml::TextureHandle texture) override;   // (polishA) a video's texture stays (video.h)
};

enum class SurfaceKind : u8 { Player, World, Preview };

// One RmlUi context with its own renderer and its own copy of the data model: a local player's screen, a world-space
// panel (one per UIDocument with worldSpace), or the editor's preview.
struct Surface {
  SurfaceKind kind = SurfaceKind::Player;
  int player = 0;                       // Player: local player index
  u32 entity = 0;                       // World: the UIDocument's entity
  std::string name;
  Rml::Context* ctx = nullptr;
  std::unique_ptr<GlRenderer> gl;
  Rml::DataModelConstructor model;
  Rml::DataModelHandle handle;
  std::map<std::string, json> vars;     // the data model (std::map: element addresses stay put)
  std::map<std::string, json> seen;     // last values pushed from C++ (two-way bindings are diffed against it)
  ivec2 size{0};
  float dp = 1;
  u64 updatedFrame = ~0ull, drawnFrame = ~0ull;
  // offscreen target (world panels, the editor preview)
  u32 fbo = 0, tex = 0;
  ivec2 texSize{0};
  // world panels: placement this frame (world doubles) and pointer state
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  vec2 sizeM{1};
  bool interactive = true;
  float interactDistance = 5;
  bool hovered = false;
  bool mouseDown = false;
  bool alive = true;
  // world panels' light (ui_render.cpp): how much of a screen it is, and the sun and lamps on it (worked out ~8x a second)
  float emissive = 0;
  vec3 sunLight{0}, localLight{0};
  double lightAt = -1;
};

struct Doc {
  int id = 0;
  std::string path;                     // as opened (project-relative)
  Surface* surf = nullptr;
  Rml::ElementDocument* el = nullptr;
  bool visible = false;
  int order = 0;
  u32 entity = 0;                       // the UIDocument that owns it (0: opened by code or a command)
  bool want = false, compVisible = false;   // component docs: shown for this player / the component's `visible` last seen
  bool everyPlayer = false;             // opened for player -1
  bool capture = false, pause = false;  // <body capture="true" pause="true">
  bool dead = false;                    // closed: freed at the start of the next frame (it may be mid-event now)
  std::string error;                    // load errors (RmlUi warnings while it loaded)
  u64 raised = 0;                       // stacking: when it was last shown
  Rml::ObserverPtr<Rml::Element> savedFocus;   // focus to give back when a menu above it closes
  std::string controller;               // <body controller="...">
  std::string restoreFocus;             // after a reload (a language switch): the element (id) that had the focus
  int restoreFrames = 0;                // ...kept on it for these frames (controllers pick a first row meanwhile)
};

// a screen written in C++ (<body controller="name">): the options screen, setup wizard, calibration, shell screens
struct Controller {
  std::function<void(Doc*)> attach;     // the document (re)loaded: add listeners
  std::function<void(Doc*)> show;       // it is about to show: fill its model (focus goes to the first control after)
  std::function<void(Doc*)> hide;
};

struct Handler {
  std::string action;
  ui::EventFn fn;
  int module = 0;
  u64 epoch = 0;   // game-module handlers die with their module (see ui.cpp: ModuleSentinel)
};

struct State {
  bool ready = false;                   // RmlUi initialised (not on a dedicated server)
  std::vector<std::unique_ptr<Surface>> surfaces;
  std::vector<std::unique_ptr<Doc>> docs;
  bool reloading = false;                  // ui::reload() is showing documents again (no open/close sounds)
  int nextDocId = 1;
  u64 raiseCounter = 1;
  std::set<std::string> everyPlayerDocs;   // ui::open(doc, -1): also for players who join later
  std::map<std::string, json> globals;     // the data model as code set it (player -1)
  std::vector<Handler> handlers;
  // localization
  std::string lang = "en";
  std::unordered_map<std::string, std::string> strings, fallback;
  // hot reload
  std::unordered_map<std::string, i64> watched;   // every file RmlUi opened + language files -> mtime
  double nextPoll = 0;
  bool reloadQueued = false, texturesQueued = false;
  Doc* loading = nullptr;               // RmlUi messages while a document loads are that document's errors
  // input and play state
  bool wasPlaying = false;
  bool pausedByUi = false;
  bool releasedMouse = false;           // a menu freed the captured mouse; capture it again when the menus close
  bool lastInputPad = false;
  std::vector<std::array<bool, 32>> padLatch;   // pad buttons held when a menu took them (released before the game sees them)
  bool debugger = false;
  std::string previewPath;              // the editor panel's preview document
  bool focusPanel = false;              // bring the UI panel to the front (ui.preview)
  double cpuMs = 0, cpuAccum = 0;       // CPU time of the game UI per frame (input, layout, drawing), smoothed
  u64 cpuFrame = 0;
  std::vector<std::pair<std::string, std::string>> pending;   // deferred actions (reload, language) for the next frame
  std::map<std::string, Controller> controllers;
  float textScale = 1;                  // accessibility: documents' base font size (body) times this
};
State& S();

struct CpuTimer {   // adds a scope's time to the game UI's per-frame CPU cost (ui.list, the UI panel)
  double t0 = nowSeconds();
  ~CpuTimer() {
    State& s = S();
    if (s.cpuFrame != engine().frame) {
      s.cpuMs = s.cpuMs * 0.9 + s.cpuAccum * 0.1;
      s.cpuAccum = 0;
      s.cpuFrame = engine().frame;
    }
    s.cpuAccum += (nowSeconds() - t0) * 1000.0;
  }
};

// ui.cpp
Surface* playerSurface(int player, bool create);
Surface* createSurface(SurfaceKind kind, const std::string& name, ivec2 size);
void destroySurface(Surface* s);
Doc* loadDoc(Surface* s, const std::string& path, u32 entity);
void showDoc(Doc* d, bool show);
void setWanted(Doc* d, bool show);      // a component's document for one player (toggles, close): per player in split-screen
void closeDoc(Doc* d);
Doc* topCapturing(Surface* s);          // the visible capturing document on top, if any
bool surfaceCaptures(Surface* s);
void back(Doc* d);                      // Back / Escape / pad B on this document
void runActions(const std::string& actions, Rml::Element* el, Rml::Event* ev, Doc* d);
Doc* docOf(Rml::Element* el);
void applyVar(Surface* s, const std::string& root);   // bind (if new) and mark dirty
void syncComponents();                  // UIDocument components -> documents and world panels
void pollHotReload();
void runPending();
void updateBuiltinVars(Surface* s);
bool takeModelWrites();                 // a two-way binding changed the model since the last call
float dpRatio(ivec2 viewSize);
std::vector<std::string> listDocuments(); // .rml files in the project's ui/ and the engine's data/ui/
void showDebugger(Rml::Context* ctx, bool on);

// ui_input.cpp
void inputHook();                       // engine input hook: routes input to surfaces and consumes what they used
void navAction(int player, const std::string& what);   // "up" "down" "left" "right" "confirm" "back" "next" "prev"
int kbmPlayer();

// ui_render.cpp
void viewHook(ViewTarget& vt, const Camera& cam, LocalPlayer* p);
void renderSurface(Surface* s, u32 fbo, ivec2 size);   // into a framebuffer (or the surface's own texture if fbo = 0)
void renderOffscreen(Surface* s, ivec2 size);          // update + draw into s->tex (world panels, preview)
void releaseRenderResources();
void releaseSurfaceGl(Surface* s);                      // its offscreen texture
bool worldRay(const Camera& cam, ivec2 viewSize, vec2 pixel, dvec3& o, dvec3& d);
Surface* pickWorld(dvec3 o, dvec3 d, double maxDist, vec2& px, double& dist);

// ui_editor.cpp
void registerUiEditor();                // component type, commands, the "UI" panel

// ---- screens written in C++ (<body controller="name">): options, setup wizard, calibration, the shell's screens ----
void registerController(const std::string& name, Controller c);
extern std::function<void(Doc*)> docLoadedHook;   // (polishC) a document (re)loaded, before it shows (lua_ui.cpp)
int docPlayer(const Doc* d);            // the local player of a screen document (-1: a world panel)
Surface* surfaceOfPlayer(int player);   // playerSurface(player, false)
void focusFirstOf(Doc* d);              // keyboard/pad focus on the document's first control ([autofocus] first)
void setTextScale(float k);             // accessibility: every document's base font size (theme sizes are em)

// ui_options.cpp: press-to-bind. While it listens it gets the raw input first (ui_input.cpp) and everything is held
// back from the menus and the game.
bool bindCaptureActive();
void bindCaptureStart(int player, const std::string& action, bool pad);   // the editor's Input panel listens the same way
std::string bindCaptureAction(bool* pad = nullptr);                       // the action listening now ("": none)
void bindCaptureFrame(const bool* key, const bool* keyPrev, const bool* mouse, const bool* mousePrev, const Input& in);
// ui_sounds.cpp: move/confirm/change/open/close/back/type/deny sounds (data/ui/sounds.json, sound-<kind> attributes)
void uiSound(const std::string& kind, Rml::Element* el = nullptr);
void uiSoundsQuiet(double seconds);     // no focus sounds for a moment (a menu picking its first control, a reload)
void attachUiSounds(Surface* s);
void registerUiSounds();
void optionsFrame();                    // per frame: wizard / calibration / capture timers, refreshed rows
bool optionsBack(int player);           // Back on the options screen while something listens: cancels it (true)

// ui_shell.cpp: the default game shell (title, pause, load/save, multiplayer, credits), captions and notices,
// glyphs, quit-to-title; the game-mode menu (Escape / Start) and split-screen leave
void registerShell();
void shellFrame();                      // per frame (input hook): notices, captions, pending flows, title at start-up
std::string glyphRml(const std::string& action, int player, bool pad);   // markup for an action's button / key
std::string bindRml(const std::string& bind, PadStyle style);           // markup for one binding ("pad:A", "key:E")
void registerGlyphs();                  // <glyph action="jump"/> and {{ 'jump' | glyph }} ( data-rml )

// ui_imgui.cpp: the on-screen keyboard (pads type into RmlUi and ImGui text fields)
bool oskIsOpen(int player);             // open over this player's RmlUi text field
void oskOpenRml(int player);            // open for the focused text field of the player's UI
void oskClose(int player);
void oskPad(int player, const Gamepad& pad, double dt);   // this frame's pad (raw edges: btn vs prev)

// ui_render.cpp: the colour-blind filter on each player's view (accessibility), and the player UI when the view is
// rendered at a lower resolution (drawn crisp on the window instead)
void colourFilterHook(ViewTarget& vt, const Camera& cam, LocalPlayer* p);

}  // namespace kosmos::uii
