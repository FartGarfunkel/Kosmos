// platform.h: the window and OpenGL context (SDL2), input (keyboard, mouse, up to 8 gamepads), the file watcher that
// drives hot reload, and the game-module loader (a shared library reloaded while the editor runs).
#pragma once
#include <map>

#include "core.h"

struct SDL_Window;
union SDL_Event;
typedef struct _SDL_GameController SDL_GameController;
typedef struct _SDL_Joystick SDL_Joystick;

namespace kosmos {

class Window {
 public:
  bool open(const char* title, int w, int h, bool hidden = false);
  void close();
  void swap();
  ivec2 size() const;          // drawable pixels
  void setTitle(const std::string& t);
  void setVsync(bool on);
  void setFullscreen(bool on);
  bool fullscreen() const { return fullscreen_; }
  SDL_Window* sdl() const { return win_; }
  void* glContext() const { return ctx_; }
 private:
  SDL_Window* win_ = nullptr;
  void* ctx_ = nullptr;
  bool fullscreen_ = false;
};

// Gamepad buttons use SDL's GameController layout (A B X Y Back Guide Start LS RS LB RB Up Down Left Right ...),
// by position: A is always the bottom face button (SDL is told not to swap Nintendo pads by their labels), so a
// binding means the same place on every pad. The labels players see come from PadStyle (glyphs, Controls page).
enum PadButton { PAD_A, PAD_B, PAD_X, PAD_Y, PAD_BACK, PAD_GUIDE, PAD_START, PAD_LS, PAD_RS, PAD_LB, PAD_RB,
                 PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_BUTTONS = 21 };
enum PadAxis { PAD_LX, PAD_LY, PAD_RX, PAD_RY, PAD_LT, PAD_RT, PAD_AXES };
enum class PadStyle : u8 { Xbox, PlayStation, Nintendo };   // what is printed on the buttons
const char* padStyleName(PadStyle s);                       // "xbox", "playstation", "nintendo"
PadStyle padStyleByName(const std::string& n);
const char* padButtonName(int b);                           // the binding name: "A", "LB", "Up" ("" if none)
int padButtonByName(const std::string& n);                  // -1 if unknown
std::string padButtonLabel(int b, PadStyle s);              // what the button says: "A" / "Cross" / "B" (Nintendo south)...
std::string bindingLabel(const std::string& bind, PadStyle s);   // "key:Left Shift" -> "Left Shift", "axis:LT" -> "LT"/"L2"/"ZL"

struct Gamepad {
  int instanceId = -1;
  SDL_GameController* gc = nullptr;   // null: disconnected (the slot stays, so players keep their pad index)
  SDL_Joystick* js = nullptr;         // its joystick (raw buttons and axes for the setup wizard)
  std::string name, guid;
  PadStyle style = PadStyle::Xbox;    // from SDL's controller type
  float axis[PAD_AXES] = {};       // sticks -1..1 after calibration, drift guard and the radial dead zone; triggers 0..1
  float axisPrev[PAD_AXES] = {};   // last frame's (so a stick or trigger binding is "pressed" once, not every frame)
  float raw[PAD_AXES] = {};        // as the pad reports them (calibration screen)
  bool btn[PAD_BUTTONS] = {}, prev[PAD_BUTTONS] = {};
  bool used = false;               // touched since it was connected: a pad drives nothing before (wheels, pads resting off-centre)
  vec4 centre{0};                  // calibration: where the sticks rest (LX LY RX RY), per pad model (settings input.calibration)
  vec2 driftAt[2]{}, driftLast[2]{};   // drift guard (DokuQuest): a worn stick resting off-centre for 2 s counts as let go there
  float driftT[2] = {};
  bool drifted[2] = {};
  bool connected() const { return gc != nullptr; }
  bool pressed(int b) const { return btn[b] && !prev[b]; }
  vec2 stick(int which) const { return which ? vec2(axis[PAD_RX], axis[PAD_RY]) : vec2(axis[PAD_LX], axis[PAD_LY]); }
  void rumble(float low, float high, int ms);   // scaled by the player's rumble setting (0 = off)
  float rumbleScale = 1;           // that setting (its player's: Input::cfgOf)
};

// A joystick SDL's controller database doesn't know: the setup wizard maps it, then it is a Gamepad.
struct RawJoystick {
  int instanceId = -1;
  SDL_Joystick* js = nullptr;
  std::string name, guid;
};

// Player input preferences (settings "input" + "mouseSensitivity"), read by Input and Actions. Input::loadConfig().
// Split-screen players 2-4 have their own (settings "localPlayers"/"<n>"/"input"): the pad they play with follows them.
struct InputConfig {
  float stickDeadzone = 0.17f;     // radial, rescaled to 0..1 past it
  float triggerDeadzone = 0.04f;
  bool swapFaceButtons = false;    // A<->B, X<->Y (confirm on the right, the Nintendo way)
  std::string labels = "auto";     // auto (from the pad) | xbox | playstation | nintendo
  float rumble = 1;                // 0 off .. 1 full
  bool driftGuard = true;
  float mouseSensitivity = 0.12f;  // degrees per pixel
  float padLookSpeed = 1;          // x 2.6 rad/s with the stick all the way
  float lookCurve = 1.5f;          // stick response for looking (1 linear, 2 quadratic: finer aim near the centre)
  bool invertMouseY = false, invertPadY = false;
};

struct Input {
  bool key[512] = {}, keyPrev[512] = {};
  bool mouse[8] = {}, mousePrev[8] = {};
  vec2 mousePos{0}, mouseDelta{0};
  float wheel = 0;
  bool quit = false;
  bool uiWantsKeyboard = false, uiWantsMouse = false;   // set from ImGui each frame
  std::string text;                                     // text typed this frame
  struct ImeEdit {                                      // (parity1) IME composition updates this frame (SDL_TEXTEDITING)
    std::string text;                                   //   the text being composed ("" = composition ended)
    int start = 0, length = 0;                          //   its selected part (code points)
  };
  std::vector<ImeEdit> imeEdits;
  std::vector<Gamepad> pads;
  std::vector<RawJoystick> unknownPads;                 // connected, not in the controller database (set them up)
  // Who reads which gamepad: player 1 (pad -1) has the keyboard, the mouse and its own pad (sharedPad: the first pad
  // nobody else claimed that was touched); split-screen players 2+ claim theirs (claimedPads, set by the engine).
  u32 claimedPads = 0;
  int sharedPad = -1;
  u64 frame = 0;                   // counts beginFrame calls (actions' toggle/double-tap state is kept per frame)
  double dt = 0;
  InputConfig cfg;                 // player 1's (keyboard, mouse and their pad)
  InputConfig playerCfg[4];        // split-screen players' own, by local player index ([0] is unused: cfg)
  int padOwner[16] = {};           // the local player each pad belongs to (0: player 1 or nobody); kept by the options layer
  int playerOfPad(int pad) const { return pad >= 0 && pad < 16 ? padOwner[pad] : 0; }
  const InputConfig& cfgOf(int pad) const { int p = playerOfPad(pad); return p > 0 && p < 4 ? playerCfg[p] : cfg; }
  int lastPad = -1;                // the pad that did something last
  bool lastWasPad = false;         // the last input came from a pad (prompts show pad glyphs)
  bool setupActive = false;        // the controller setup wizard runs: pads drive nothing, the wizard reads raw values
  struct Notice { char kind; int pad; std::string name; };   // '+' connected, '-' removed, '?' unknown (needs setting up)
  std::vector<Notice> notices;     // hot-plug messages for the UI (it takes them)

  bool down(int scancode) const { return key[scancode]; }
  bool pressed(int scancode) const { return key[scancode] && !keyPrev[scancode]; }
  bool released(int scancode) const { return !key[scancode] && keyPrev[scancode]; }
  bool mouseDown(int b) const { return mouse[b]; }
  bool mousePressed(int b) const { return mouse[b] && !mousePrev[b]; }
  bool mouseReleased(int b) const { return !mouse[b] && mousePrev[b]; }
  void setRelativeMouse(bool on);
  bool relativeMouse() const { return relative_; }
  void beginFrame();                                    // copies this frame's state to prev, reads the pads
  void handle(const SDL_Event& e);
  void loadConfig();                                    // settings -> cfg (the options screen calls it after changes)
  PadStyle padStyle(int pad = -1) const;                // labels for a pad (-1: player 1's pad, else the last used)
  void calibrate(int pad, vec4 centre);                 // stick rest positions for this pad model (saved in settings)
  void releaseAll();                                    // everything let go (focus lost, a menu took over)
 private:
  bool relative_ = false;
  double lastBegin_ = 0;
  void readPad(Gamepad& p, const InputConfig& c);
  void openController(int deviceIndex);
};

// Per-action options (input.json "options": {"run": {"label": "Run", "category": "Movement", "mode": "press", ...}}).
struct ActionInfo {
  std::string label, category = "Other";
  std::string set = "gameplay";   // action set: gameplay, vehicle, menu (always on), always, or any name a game uses
  float deadzone = 0;             // axis bindings: 0 below it, rescaled to 0..1 above (Godot's per-action dead zone)
  float curve = 1;                // axis bindings: response exponent (1 linear, 2 quadratic)
  std::string mode = "press";     // press | toggle (press on, press off) | double (double-tap) | long (held holdTime)
  float holdTime = 0.45f;
  bool rebind = true;             // listed on the Controls page
  bool toggleable = false;        // Accessibility offers "toggle instead of hold" for it
};

// Named actions bound to keys, mouse buttons and gamepad buttons/axes, from data/input.json (engine defaults) and
// projects/<p>/data/input.json (the game's, overriding by action), then the player's own rebinding (settings). Bindings:
// "key:W", "key:Left Shift", "mouse:left|right|middle|x1|x2", "pad:A" (A B X Y Back Guide Start LS RS LB RB Up Down
// Left Right), "axis:LX+" "axis:LY-" "axis:RT" ...
// pad = -1 reads keyboard and mouse plus player 1's gamepad (Input::sharedPad), 0.. reads that gamepad.
// kbm = false leaves out the keyboard and mouse (gameplay passes Engine::gameInput, so the player doesn't walk while
// you type in the editor, but a gamepad still plays).
// Action sets: a game switches what a player's input means (on foot / in a vehicle) with setActiveSets; actions in
// sets that are off read 0. "menu" and "always" are never off. By default every set is on.
class Actions {
 public:
  void load();
  float value(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const;   // 0..1
  bool down(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const { return value(action, in, pad, kbm) > 0.5f; }
  bool pressed(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const;
  bool released(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const;
  float axis(const std::string& neg, const std::string& pos, const Input& in, int pad = -1, bool kbm = true) const {
    return value(pos, in, pad, kbm) - value(neg, in, pad, kbm);
  }
  // looking round, radians this frame (x yaw right, y pitch down): look_* actions with the player's stick speed,
  // response curve and invert, plus the mouse (pad -1 with kbm) with its sensitivity and invert
  vec2 look(const Input& in, int pad, bool kbm, float dt) const;
  json& bindings() { dirty_ = true; return map_; }   // engine + project: {"action": ["key:W", "axis:LY-"], ...} (editor)
  const json& options() const { return opts_; }   // engine + project: {"action": {"mode": "toggle", "holdTime": 0.5, ...}}
  json& editOptions() { dirty_ = true; modeState_.clear(); return opts_; }   // (the editor's Input panel)
  bool save();                        // into the project's data/input.json: bindings, and options that differ from the engine's
  std::string projectFile = "data/input.json";   // the project's bindings, relative to it (Project Settings)

  // what players see and change (Options > Controls)
  const ActionInfo& info(const std::string& action) const;
  std::vector<std::string> names() const;                                 // every action, in the files' order
  // player: the local player (0 = player 1; split-screen players 2-4 rebind their own pad: settings "localPlayers")
  std::vector<std::string> bound(const std::string& action, int player = 0) const;   // effective: the player's, else the game's
  std::vector<std::string> defaults(const std::string& action) const;     // the game's (engine + project)
  bool customised(const std::string& action, int player = 0) const;       // the player rebound it
  void rebind(const std::string& action, const std::vector<std::string>& binds, int player = 0);   // saved in settings
  void resetBindings(const std::string& action = "", int player = 0);     // "": every action
  std::string mode(const std::string& action, int player = 0) const;      // the player's choice, else the file's
  void setMode(const std::string& action, const std::string& mode, int player = 0);   // "" = back to the file's
  std::vector<std::string> clashes(const std::string& action, const std::string& bind, int player = 0) const;   // others in an overlapping set
  // action sets
  void setActiveSets(int pad, const std::vector<std::string>& sets);      // pad -2: everyone; {} = every set
  bool setActive(const std::string& set, int pad) const;
  struct Bind { u8 kind = 0; i16 code = 0; i8 sign = 0; };   // a parsed binding: kind 1 key, 2 mouse, 3 pad button, 4 axis
 private:
  struct Compiled { std::vector<Bind> binds; ActionInfo info; std::string mode; };
  json map_ = json::object(), opts_ = json::object();
  std::vector<std::string> order_;
  mutable std::unordered_map<std::string, Compiled> comp_[4];   // per local player (their own bindings and modes)
  mutable bool dirty_ = true;
  std::map<int, std::vector<std::string>> sets_;
  struct ModeState { u64 frame = ~0ull; float value = 0, prevValue = 0; bool latched = false, active = false; double lastTap = -10, downAt = 0; };
  mutable std::map<std::pair<std::string, int>, ModeState> modeState_;
  void compile() const;
  const Compiled* find(const std::string& action, int player = 0) const;
  float rawValue(const Compiled& c, const Input& in, int pad, bool prev, bool kbm) const;
  float one(const Bind& b, const Compiled& c, const Input& in, int pad, bool prev, bool kbm) const;
  const ModeState* modeValue(const std::string& action, const Compiled& c, const Input& in, int pad, bool kbm) const;
};
Actions& actions();

// Polls file modification times (cheap: a handful of files, every 0.25 s) and calls back on change.
class FileWatcher {
 public:
  void watch(const std::string& path, std::function<void()> onChange);
  void watchDir(const std::string& dir, const std::string& ext, std::function<void(const std::string&)> onChange);
  void poll();
 private:
  struct W { std::string path; i64 mtime; std::function<void()> cb; };
  struct D { std::string dir, ext; std::unordered_map<std::string, i64> seen; std::function<void(const std::string&)> cb; };
  std::vector<W> files_;
  std::vector<D> dirs_;
  double next_ = 0;
};

// A hot-reloadable shared library. load() copies the file to a numbered temp name first, so the build can overwrite the
// original while the copy is in use, and dlopen never hands back the cached old image.
class Module {
 public:
  bool load(const std::string& path);
  void unload();
  void* symbol(const char* name) const;
  bool loaded() const { return handle_ != nullptr; }
  bool changedOnDisk() const;   // the original file is newer than what we loaded and is stable (not mid-write)
  // a load of this file failed (e.g. built for a newer engine): don't try the same file again until it changes
  bool failedBefore(const std::string& path) const { return failedMTime_ && failedMTime_ == fileMTime(path) && path == failedPath_; }
  static void cleanStaleCopies();   // copies in user()/hot left by processes that are gone (crashes, kills)
  const std::string& path() const { return path_; }
  int generation() const { return gen_; }
 private:
  void* handle_ = nullptr;
  std::string path_, loadedCopy_, failedPath_;
  i64 mtime_ = 0, failedMTime_ = 0;
  int gen_ = 0;
};

std::string sharedLibName(const std::string& base);   // "kosmos_game" -> "libkosmos_game.so" / "kosmos_game.dll"

}  // namespace kosmos
