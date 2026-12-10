// platform.cpp: SDL2 window + GL 4.5 context, input, file watcher, module loader. See platform.h.
#include "platform.h"

#include <SDL.h>
#include <glad/gl.h>

#include <cstring>
#include <filesystem>
#include <cerrno>
#include <csignal>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace kosmos {

static void GLAPIENTRY glDebugCb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar* msg, const void*) {
  if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
  if (source == GL_DEBUG_SOURCE_SHADER_COMPILER) return;   // (the renderer reports those itself, at the file and line: render.cpp)
  if (type == GL_DEBUG_TYPE_ERROR) KERR("GL error %u: %s", id, msg);
  else if (severity == GL_DEBUG_SEVERITY_HIGH) KWARN("GL: %s", msg);
}

static void loadControllerMappings() {   // SDL's community database (data/) + the setup wizard's (user folder)
  for (const std::string& f : {paths::data("gamecontrollerdb.txt"), paths::userFile("gamecontrollerdb.txt")}) {
    if (!fileExists(f)) continue;
    int n = SDL_GameControllerAddMappingsFromFile(f.c_str());
    if (n < 0) KWARN("input: %s: %s", f.c_str(), SDL_GetError());
    else KLOG("input: %d controller mappings from %s", n, f.c_str());
  }
}

bool Window::open(const char* title, int w, int h, bool hidden) {
  SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");   // A = the bottom button on every pad (labels: PadStyle)
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) != 0) {
    KERR("SDL_Init: %s", SDL_GetError());
    return false;
  }
  loadControllerMappings();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);   // we render into our own float depth buffers
  SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);
#ifndef NDEBUG
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#endif
  Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (hidden ? SDL_WINDOW_HIDDEN : 0);
  win_ = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags);
  if (!win_) {
    KERR("SDL_CreateWindow: %s", SDL_GetError());
    return false;
  }
  const char* drv = SDL_GetCurrentVideoDriver();
  const char* asked = getenv("SDL_VIDEODRIVER");
  KLOG("video driver: %s", drv ? drv : "?");
  if (drv && (!strcmp(drv, "offscreen") || !strcmp(drv, "dummy")) && !(asked && *asked)) {
    // a build without X11/Wayland support would run forever with no window: say so and stop
    KERR("no window system available (SDL video driver '%s'): this build has no X11/Wayland support. "
         "Install the X11/Wayland -devel packages, delete build/ and rebuild (see README.md).", drv);
    return false;
  }
  ctx_ = SDL_GL_CreateContext(win_);
  if (!ctx_) {
    KERR("OpenGL 4.5 core context: %s", SDL_GetError());
    return false;
  }
  SDL_GL_MakeCurrent(win_, ctx_);
  if (!gladLoadGL((GLADloadfunc)SDL_GL_GetProcAddress)) {
    KERR("glad could not load OpenGL");
    return false;
  }
  KLOG("OpenGL %s | %s | %s", glGetString(GL_VERSION), glGetString(GL_RENDERER), glGetString(GL_VENDOR));
  if (GLAD_GL_KHR_debug) {
    glEnable(GL_DEBUG_OUTPUT);
    glDebugMessageCallback(glDebugCb, nullptr);
    // (platform) notifications (shader stats...) are dropped anyway: not generated at all (Wine logs every callback)
    glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DEBUG_SEVERITY_NOTIFICATION, 0, nullptr, GL_FALSE);
  }
  setVsync(true);
  return true;
}

void Window::close() {
  if (ctx_) SDL_GL_DeleteContext(ctx_);
  if (win_) SDL_DestroyWindow(win_);
  ctx_ = nullptr;
  win_ = nullptr;
  SDL_Quit();
}
void Window::swap() { SDL_GL_SwapWindow(win_); }
ivec2 Window::size() const {
  int w = 0, h = 0;
  SDL_GL_GetDrawableSize(win_, &w, &h);
  return {w, h};
}
void Window::setTitle(const std::string& t) { SDL_SetWindowTitle(win_, t.c_str()); }
void Window::setVsync(bool on) {
  if (on && SDL_GL_SetSwapInterval(-1) == 0) return;   // adaptive if the driver has it
  SDL_GL_SetSwapInterval(on ? 1 : 0);
}
void Window::setFullscreen(bool on) {
  fullscreen_ = on;
  SDL_SetWindowFullscreen(win_, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

// ---- input ----------------------------------------------------------------------------------------------------------
// Pads after DokuQuest's input layer (the owner's own): a pad drives nothing until it is used, worn sticks resting
// off-centre are let go, the face buttons can swap (Nintendo-style), labels follow the pad's make. Per-action dead
// zones after Godot (MIT, see Actions::one). Mappings: SDL's community database (data/gamecontrollerdb.txt).
static float g_rumbleScale = 1;

void Gamepad::rumble(float low, float high, int ms) {
  float k = g_rumbleScale * rumbleScale;
  if (gc && k > 0) SDL_GameControllerRumble(gc, (Uint16)(saturate(low * k) * 65535), (Uint16)(saturate(high * k) * 65535), ms);
}

static const char* kPadNames[] = {"A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB", "Up", "Down", "Left", "Right"};
const char* padButtonName(int b) { return b >= 0 && b < 15 ? kPadNames[b] : ""; }
int padButtonByName(const std::string& n) {
  for (int i = 0; i < 15; i++)
    if (n == kPadNames[i]) return i;
  return -1;
}
const char* padStyleName(PadStyle s) { return s == PadStyle::PlayStation ? "playstation" : s == PadStyle::Nintendo ? "nintendo" : "xbox"; }
PadStyle padStyleByName(const std::string& n) {
  return n == "playstation" || n == "ps" ? PadStyle::PlayStation : n == "nintendo" || n == "switch" ? PadStyle::Nintendo : PadStyle::Xbox;
}
std::string padButtonLabel(int b, PadStyle s) {
  static const char* xbox[] = {"A", "B", "X", "Y", "View", "Xbox", "Menu", "LS", "RS", "LB", "RB", "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right"};
  static const char* ps[] = {"Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1", "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right"};
  static const char* nin[] = {"B", "A", "Y", "X", "-", "Home", "+", "LS", "RS", "L", "R", "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right"};   // by position
  if (b < 0 || b >= 15) return "?";
  return s == PadStyle::PlayStation ? ps[b] : s == PadStyle::Nintendo ? nin[b] : xbox[b];
}
std::string bindingLabel(const std::string& bind, PadStyle s) {
  size_t c = bind.find(':');
  if (c == std::string::npos) return bind;
  std::string kind = bind.substr(0, c), name = bind.substr(c + 1);
  if (kind == "key") return name;
  if (kind == "mouse") return name == "left" ? "Left click" : name == "right" ? "Right click" : name == "middle" ? "Middle click" : "Mouse " + name;
  if (kind == "pad") return padButtonLabel(padButtonByName(name), s);
  if (kind == "axis") {
    if (name == "LT" || name == "RT") {
      bool l = name == "LT";
      return s == PadStyle::PlayStation ? (l ? "L2" : "R2") : s == PadStyle::Nintendo ? (l ? "ZL" : "ZR") : name;
    }
    if (name.size() < 3) return name;
    std::string stick = name[0] == 'L' ? "Left stick" : "Right stick";
    bool x = name[1] == 'X', plus = name[2] == '+';
    return stick + (x ? (plus ? " right" : " left") : (plus ? " down" : " up"));
  }
  return bind;
}

void Input::setRelativeMouse(bool on) {
  if (on == relative_) return;
  relative_ = on;
  SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
}

static void readInputConfig(json s, InputConfig& c) {
  if (!s.is_object()) s = json::object();
  InputConfig d;
  c.stickDeadzone = std::clamp(s.value("deadzone", d.stickDeadzone), 0.0f, 0.6f);
  c.triggerDeadzone = std::clamp(s.value("triggerDeadzone", d.triggerDeadzone), 0.0f, 0.5f);
  c.swapFaceButtons = s.value("swapFaceButtons", d.swapFaceButtons);
  c.labels = s.value("labels", d.labels);
  c.rumble = std::clamp(s.value("rumble", d.rumble), 0.0f, 1.0f);
  c.driftGuard = s.value("driftGuard", d.driftGuard);
  c.padLookSpeed = std::clamp(s.value("padLookSpeed", d.padLookSpeed), 0.1f, 5.0f);
  c.lookCurve = std::clamp(s.value("lookCurve", d.lookCurve), 1.0f, 3.0f);
  c.invertMouseY = s.value("invertMouseY", d.invertMouseY);
  c.invertPadY = s.value("invertPadY", d.invertPadY);
}

void Input::loadConfig() {
  json s = settings().value("input", json::object());
  if (!s.is_object()) s = json::object();
  InputConfig d;
  readInputConfig(s, cfg);
  cfg.mouseSensitivity = std::clamp(settings().value("mouseSensitivity", d.mouseSensitivity), 0.005f, 2.0f);
  json lp = settings().value("localPlayers", json::object());   // split-screen players 2-4: their own, else the defaults
  for (int i = 1; i < 4; i++) {
    json o = lp.is_object() ? lp.value(std::to_string(i + 1), json::object()) : json::object();
    readInputConfig(o.is_object() ? o.value("input", json::object()) : json::object(), playerCfg[i]);
  }
  g_rumbleScale = 1;   // (each pad scales by its player's setting: Gamepad::rumbleScale)
  json cal = s.value("calibration", json::object());
  for (auto& p : pads) {
    p.centre = vec4(0);
    if (cal.is_object() && cal.contains(p.guid) && cal[p.guid].is_array() && cal[p.guid].size() == 4)
      for (int i = 0; i < 4; i++) p.centre[i] = cal[p.guid][i].get<float>();
  }
}

void Input::calibrate(int pad, vec4 centre) {
  if (pad < 0 || pad >= (int)pads.size() || pads[pad].guid.empty()) return;
  json& s = settings()["input"];
  if (!s.is_object()) s = json::object();
  auto r = [](float v) { return std::round(v * 1000) / 1000; };
  s["calibration"][pads[pad].guid] = {r(centre.x), r(centre.y), r(centre.z), r(centre.w)};
  saveSettings();
  loadConfig();
  KLOG("input: %s calibrated (rest %.3f %.3f / %.3f %.3f)", pads[pad].name.c_str(), centre.x, centre.y, centre.z, centre.w);
}

PadStyle Input::padStyle(int pad) const {
  const InputConfig& c = pad >= 0 ? cfgOf(pad) : cfg;
  if (c.labels != "auto" && !c.labels.empty()) return padStyleByName(c.labels);
  if (pad < 0) pad = sharedPad >= 0 ? sharedPad : lastPad;
  return pad >= 0 && pad < (int)pads.size() ? pads[pad].style : PadStyle::Xbox;
}

void Input::releaseAll() {
  memset(key, 0, sizeof key);
  memset(mouse, 0, sizeof mouse);
}

void Input::readPad(Gamepad& p, const InputConfig& c) {   // c: the preferences of the player the pad belongs to
  p.rumbleScale = c.rumble;
  memcpy(p.prev, p.btn, sizeof p.btn);
  memcpy(p.axisPrev, p.axis, sizeof p.axis);
  if (!p.gc) {   // disconnected: everything let go
    memset(p.btn, 0, sizeof p.btn);
    memset(p.axis, 0, sizeof p.axis);
    return;
  }
  bool b[PAD_BUTTONS] = {};
  for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX && i < PAD_BUTTONS; i++) b[i] = SDL_GameControllerGetButton(p.gc, (SDL_GameControllerButton)i);
  for (int a = 0; a < PAD_AXES; a++) p.raw[a] = SDL_GameControllerGetAxis(p.gc, (SDL_GameControllerAxis)a) / 32767.0f;
  if (c.swapFaceButtons) std::swap(b[PAD_A], b[PAD_B]), std::swap(b[PAD_X], b[PAD_Y]);
  // sticks: calibrated centre, drift guard, radial dead zone rescaled to 0..1
  float dz = c.stickDeadzone;
  auto stick = [&](int k, vec2 r) {
    r -= vec2(p.centre[k * 2], p.centre[k * 2 + 1]);
    float m = glm::length(r);
    if (c.driftGuard) {
      if (m >= dz && m < 0.32f && glm::length(r - p.driftLast[k]) < 0.015f) {
        if ((p.driftT[k] += (float)dt) > 2.0f && !p.drifted[k]) {
          p.driftAt[k] = r;
          p.drifted[k] = true;
          KLOG("input: %s %s stick rests off-centre (%.2f): treated as let go there", p.name.c_str(), k ? "right" : "left", m);
        }
      } else p.driftT[k] = 0;
      if (m < dz) p.drifted[k] = false;
      p.driftLast[k] = r;
      if (p.drifted[k] && glm::length(r - p.driftAt[k]) < dz) return vec2(0);
    }
    if (m < dz || m <= 0) return vec2(0);
    return r * (std::min(1.0f, (m - dz) / std::max(1e-3f, 1 - dz)) / m);
  };
  vec2 l = stick(0, vec2(p.raw[PAD_LX], p.raw[PAD_LY])), r = stick(1, vec2(p.raw[PAD_RX], p.raw[PAD_RY]));
  float ax[PAD_AXES] = {l.x, l.y, r.x, r.y, 0, 0};
  for (int t = PAD_LT; t <= PAD_RT; t++) ax[t] = std::clamp((p.raw[t] - c.triggerDeadzone) / std::max(1e-3f, 1 - c.triggerDeadzone), 0.0f, 1.0f);
  if (!p.used) {   // a pad drives nothing until someone presses a button or pushes a stick well over
    bool go = false;
    for (int i = 0; i < PAD_BUTTONS; i++) go |= b[i];
    go |= glm::length(l) > 0.6f || glm::length(r) > 0.6f || ax[PAD_LT] > 0.6f || ax[PAD_RT] > 0.6f;
    if (!go) return;
    p.used = true;
    KLOG("input: %s in use", p.name.c_str());
  }
  memcpy(p.btn, b, sizeof b);
  memcpy(p.axis, ax, sizeof ax);
  if (setupActive) {   // the setup wizard reads the raw joystick; nothing else may react
    memset(p.btn, 0, sizeof p.btn);
    memset(p.axis, 0, sizeof p.axis);
  }
}

void Input::beginFrame() {
  memcpy(keyPrev, key, sizeof key);
  memcpy(mousePrev, mouse, sizeof mouse);
  mouseDelta = vec2(0);
  wheel = 0;
  text.clear();
  imeEdits.clear();   // (parity1)
  frame++;
  double now = nowSeconds();
  dt = lastBegin_ > 0 ? std::min(0.25, now - lastBegin_) : 0.016;
  lastBegin_ = now;
  for (int i = 0; i < (int)pads.size(); i++) {
    Gamepad& p = pads[i];
    readPad(p, cfgOf(i));
    bool any = false;
    for (int b = 0; b < PAD_BUTTONS; b++) any |= p.pressed(b);
    if (any || glm::length(p.stick(0)) > 0.3f || glm::length(p.stick(1)) > 0.3f) lastPad = i, lastWasPad = true;
  }
  // player 1's pad: kept once chosen; before that, the first unclaimed pad that is touched
  if (sharedPad >= (int)pads.size() || (sharedPad >= 0 && (claimedPads >> sharedPad & 1))) sharedPad = -1;
  if (sharedPad < 0)
    for (int i = 0; i < (int)pads.size(); i++) {
      if (claimedPads >> i & 1) continue;
      bool any = false;
      for (int b = 0; b < PAD_BUTTONS; b++) any |= pads[i].btn[b];
      for (int a = 0; a < PAD_AXES; a++) any |= std::abs(pads[i].axis[a]) > 0.3f;
      if (any) {
        sharedPad = i;
        KLOG("input: gamepad %d (%s) is player 1's", i, pads[i].name.c_str());
        break;
      }
    }
}

static std::string guidOf(SDL_Joystick* js) {
  char g[64] = {};
  SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(js), g, sizeof g);
  return g;
}

void Input::openController(int index) {
  SDL_JoystickID iid = SDL_JoystickGetDeviceInstanceID(index);
  for (auto& p : pads)
    if (p.gc && p.instanceId == iid) return;   // already open
  SDL_GameController* gc = SDL_GameControllerOpen(index);
  if (!gc) return;
  Gamepad p;
  p.gc = gc;
  p.js = SDL_GameControllerGetJoystick(gc);
  p.instanceId = SDL_JoystickInstanceID(p.js);
  p.name = SDL_GameControllerName(gc) ? SDL_GameControllerName(gc) : "Controller";
  p.guid = guidOf(p.js);
  switch (SDL_GameControllerGetType(gc)) {
    case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5: p.style = PadStyle::PlayStation; break;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: p.style = PadStyle::Nintendo; break;
    default: p.style = PadStyle::Xbox;
  }
  // a pad that was set up by hand stops being "unknown"
  std::erase_if(unknownPads, [&](RawJoystick& r) {
    if (r.instanceId != p.instanceId) return false;
    SDL_JoystickClose(r.js);
    return true;
  });
  // the slot of a disconnected pad (the same model first): split-screen players keep their pad index
  int slot = -1;
  for (int i = 0; i < (int)pads.size(); i++)
    if (!pads[i].gc && (slot < 0 || (pads[i].guid == p.guid && pads[slot].guid != p.guid))) slot = i;
  if (slot >= 0) pads[slot] = p;
  else pads.push_back(p), slot = (int)pads.size() - 1;
  notices.push_back({'+', slot, p.name});
  KLOG("gamepad connected: %s (%s labels, slot %d)", p.name.c_str(), padStyleName(p.style), slot);
  loadConfig();   // its calibration
}

void Input::handle(const SDL_Event& e) {
  switch (e.type) {
    case SDL_QUIT: quit = true; break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
      if (e.key.keysym.scancode < 512) key[e.key.keysym.scancode] = e.type == SDL_KEYDOWN;
      if (e.type == SDL_KEYDOWN) lastWasPad = false;
      break;
    case SDL_TEXTEDITING:   // (parity1) an IME composition (ui_text.cpp shows it in the focused RmlUi field)
      imeEdits.push_back({e.edit.text, e.edit.start, e.edit.length});
      break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
      if (e.button.button < 8) mouse[e.button.button] = e.type == SDL_MOUSEBUTTONDOWN;
      if (e.type == SDL_MOUSEBUTTONDOWN) lastWasPad = false;
      break;
    case SDL_MOUSEMOTION:
      mousePos = vec2(e.motion.x, e.motion.y);
      mouseDelta += vec2(e.motion.xrel, e.motion.yrel);
      if (std::abs(e.motion.xrel) + std::abs(e.motion.yrel) >= 3) lastWasPad = false;
      break;
    case SDL_MOUSEWHEEL: wheel += e.wheel.preciseY; break;
    case SDL_TEXTINPUT: text += e.text.text; break;
    case SDL_CONTROLLERDEVICEADDED: openController(e.cdevice.which); break;
    case SDL_CONTROLLERDEVICEREMOVED:
      for (size_t i = 0; i < pads.size(); i++)
        if (pads[i].gc && pads[i].instanceId == e.cdevice.which) {
          KLOG("gamepad removed: %s (slot %d)", pads[i].name.c_str(), (int)i);
          notices.push_back({'-', (int)i, pads[i].name});
          SDL_GameControllerClose(pads[i].gc);
          pads[i].gc = nullptr;
          pads[i].js = nullptr;
          pads[i].used = false;
          if (sharedPad == (int)i) sharedPad = -1;
          break;
        }
      while (!pads.empty() && !pads.back().gc && !(claimedPads >> (pads.size() - 1) & 1)) pads.pop_back();   // trailing free slots
      break;
    case SDL_JOYDEVICEADDED:
      if (!SDL_IsGameController(e.jdevice.which)) {   // not in the database: open it raw for the setup wizard
        SDL_Joystick* js = SDL_JoystickOpen(e.jdevice.which);
        if (!js) break;
        RawJoystick r{SDL_JoystickInstanceID(js), js, SDL_JoystickName(js) ? SDL_JoystickName(js) : "Joystick", guidOf(js)};
        KLOG("input: %s is not in the controller database (guid %s): set it up in Options > Controls", r.name.c_str(), r.guid.c_str());
        notices.push_back({'?', -1, r.name});
        unknownPads.push_back(r);
      }
      break;
    case SDL_JOYDEVICEREMOVED:
      std::erase_if(unknownPads, [&](RawJoystick& r) {
        if (r.instanceId != e.jdevice.which) return false;
        SDL_JoystickClose(r.js);
        return true;
      });
      break;
    case SDL_WINDOWEVENT:
      if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) releaseAll();   // keys held while alt-tabbing must not stick
      break;
  }
}

// ---- actions ------------------------------------------------------------------------------------------------------
Actions& actions() {
  static Actions a;
  return a;
}

static json& userInput() {   // settings "input" (player bindings per project, modes, pad options)
  json& s = settings()["input"];
  if (!s.is_object()) s = json::object();
  return s;
}
static std::string projectKey() { return paths::project().empty() ? std::string("_") : paths::projectName(); }
// where a local player's own bindings and modes live: player 1 in "input", players 2-4 in "localPlayers"/"<n>"
static json& playerInput(int player) {
  if (player <= 0 || player > 3) return userInput();
  json& lp = settings()["localPlayers"];
  if (!lp.is_object()) lp = json::object();
  json& p = lp[std::to_string(player + 1)];
  if (!p.is_object()) p = json::object();
  return p;
}
static json playerInputView(int player) {   // (read only: nothing is created)
  if (player <= 0 || player > 3) return settings().value("input", json::object());
  json lp = settings().value("localPlayers", json::object());
  json p = lp.is_object() ? lp.value(std::to_string(player + 1), json::object()) : json::object();
  return p.is_object() ? p : json::object();
}

void Actions::load() {
  map_ = json::object();
  opts_ = json::object();
  order_.clear();
  for (std::string f : {paths::data("input.json"), paths::projectFile(projectFile)}) {
    json j;
    if (!paths::project().empty() || f == paths::data("input.json"))
      if (loadJson(f, j)) {
        std::string text;   // the actions in the file's order (json objects sort their keys): the Controls page lists them so
        if (readFile(f, text)) {
          nlohmann::ordered_json o = nlohmann::ordered_json::parse(text, nullptr, false, true);
          if (!o.is_discarded() && o.contains("actions") && o["actions"].is_object())
            for (auto& [k, v] : o["actions"].items())
              if (std::find(order_.begin(), order_.end(), k) == order_.end()) order_.push_back(k);
        }
        if (j.contains("actions") && j["actions"].is_object())
          for (auto& [k, v] : j["actions"].items()) {
            if (std::find(order_.begin(), order_.end(), k) == order_.end()) order_.push_back(k);
            if (v.is_object()) {   // {"bind": [...], options...}: the options go with the others
              map_[k] = v.value("bind", json::array());
              for (auto& [ok, ov] : v.items())
                if (ok != "bind") opts_[k][ok] = ov;
            } else map_[k] = v;
          }
        if (j.contains("options") && j["options"].is_object())
          for (auto& [k, v] : j["options"].items())
            if (v.is_object())
              for (auto& [ok, ov] : v.items()) opts_[k][ok] = ov;
      }
  }
  dirty_ = true;
  modeState_.clear();
  KLOG("input: %d actions", (int)map_.size());
}

bool Actions::save() {
  json j;
  std::string f = paths::projectFile(projectFile);
  if (!loadJson(f, j) || !j.is_object()) j = json::object();
  j["actions"] = map_;
  // options (mode, hold time, dead zone... edited in the Input panel): the project keeps what differs from the engine's
  json eng, engOpts = json::object();
  if (loadJson(paths::data("input.json"), eng) && eng.is_object()) {
    if (eng.contains("options") && eng["options"].is_object()) engOpts = eng["options"];
    if (eng.contains("actions") && eng["actions"].is_object())
      for (auto& [k, v] : eng["actions"].items())
        if (v.is_object())
          for (auto& [ok, ov] : v.items())
            if (ok != "bind") engOpts[k][ok] = ov;
  }
  json po = json::object();
  for (auto& [k, v] : opts_.items())
    if (v.is_object())
      for (auto& [ok, ov] : v.items())
        if (!(engOpts.contains(k) && engOpts[k].is_object() && engOpts[k].contains(ok) && engOpts[k][ok] == ov)) po[k][ok] = ov;
  if (!po.empty()) j["options"] = po;
  else j.erase("options");
  return saveJson(f, j);
}

static Actions::Bind parseBind(const std::string& b, bool& ok);

void Actions::compile() const {
  for (int pl = 0; pl < 4; pl++) {
  comp_[pl].clear();
  json pin = playerInputView(pl);
  json user = pin.value("bindings", json::object());
  user = user.is_object() ? user.value(projectKey(), json::object()) : json::object();
  json modes = pin.value("modes", json::object());
  for (auto& [name, list] : map_.items()) {
    Compiled c;
    json o = opts_.value(name, json::object());
    ActionInfo& i = c.info;
    i.label = o.value("label", std::string());
    i.category = o.value("category", std::string("Other"));
    i.set = o.value("set", std::string(name.rfind("ui_", 0) == 0 ? "menu" : "gameplay"));
    i.deadzone = std::clamp(o.value("deadzone", 0.0f), 0.0f, 0.95f);
    i.curve = std::clamp(o.value("curve", 1.0f), 0.2f, 5.0f);
    i.mode = o.value("mode", std::string("press"));
    i.holdTime = o.value("holdTime", 0.45f);
    i.rebind = o.value("rebind", name.rfind("ui_", 0) != 0);
    i.toggleable = o.value("toggleable", false);
    c.mode = modes.is_object() && modes.contains(name) && modes[name].is_string() ? modes[name].get<std::string>() : i.mode;
    const json& src = user.is_object() && user.contains(name) && user[name].is_array() ? user[name] : list;
    if (src.is_array())
      for (auto& b : src)
        if (b.is_string()) {
          bool ok = false;
          Bind bb = parseBind(b.get<std::string>(), ok);
          if (ok) c.binds.push_back(bb);
        }
    comp_[pl][name] = std::move(c);
  }
  }
  dirty_ = false;
}

const Actions::Compiled* Actions::find(const std::string& action, int player) const {
  if (dirty_) compile();
  auto& m = comp_[player > 0 && player < 4 ? player : 0];
  auto it = m.find(action);
  return it == m.end() ? nullptr : &it->second;
}

static Actions::Bind parseBind(const std::string& b, bool& ok) {
  Actions::Bind r;
  ok = false;
  size_t colon = b.find(':');
  if (colon == std::string::npos) return r;
  std::string kind = b.substr(0, colon), name = b.substr(colon + 1);
  if (kind == "key") {
    SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    if (sc == SDL_SCANCODE_UNKNOWN || sc >= 512) return r;
    r.kind = 1, r.code = (i16)sc;
  } else if (kind == "mouse") {
    r.kind = 2;
    r.code = name == "right" ? SDL_BUTTON_RIGHT : name == "middle" ? SDL_BUTTON_MIDDLE : name == "x1" ? SDL_BUTTON_X1 : name == "x2" ? SDL_BUTTON_X2 : SDL_BUTTON_LEFT;
  } else if (kind == "pad") {
    int i = padButtonByName(name);
    if (i < 0) return r;
    r.kind = 3, r.code = (i16)i;
  } else if (kind == "axis") {   // "LX+", "LY-", "LT", "RT"
    static const char* ax[] = {"LX", "LY", "RX", "RY", "LT", "RT"};
    int a = -1;
    for (int i = 0; i < 6; i++)
      if (name.rfind(ax[i], 0) == 0) a = i;
    if (a < 0) return r;
    r.kind = 4, r.code = (i16)a, r.sign = name.size() > 2 && name[2] == '-' ? -1 : 1;
  } else return r;
  ok = true;
  return r;
}

// one binding's value. Axis bindings use the action's dead zone like Godot's InputEventJoypadMotion::action_match
// (Ported from Godot Engine, core/input/input_event.cpp, MIT, (c) 2014-present Godot Engine contributors; (c) 2007-2014
// Juan Linietsky, Ariel Manzur): 0 below it, inverse_lerp(deadzone, 1, |v|) above; then the response curve.
float Actions::one(const Bind& b, const Compiled& c, const Input& in, int pad, bool prev, bool kbm) const {
  if (pad < 0 && b.kind >= 3) {   // player 1's pad, or before it has one, any unclaimed pad
    if (in.sharedPad >= 0 && in.sharedPad < (int)in.pads.size()) return one(b, c, in, in.sharedPad, prev, kbm);
    float v = 0;
    for (int i = 0; i < (int)in.pads.size(); i++)
      if (!(in.claimedPads >> i & 1)) v = std::max(v, one(b, c, in, i, prev, kbm));
    return v;
  }
  if (pad < 0) {
    if (!kbm) return 0;
    if (b.kind == 1) return (prev ? in.keyPrev[b.code] : in.key[b.code]) ? 1.f : 0.f;
    if (b.kind == 2) return (prev ? in.mousePrev[b.code] : in.mouse[b.code]) ? 1.f : 0.f;
    return 0;
  }
  if (pad >= (int)in.pads.size() || b.kind < 3) return 0;
  const Gamepad& p = in.pads[pad];
  if (b.kind == 3) return (prev ? p.prev[b.code] : p.btn[b.code]) ? 1.f : 0.f;
  float v = (prev ? p.axisPrev[b.code] : p.axis[b.code]) * (b.sign < 0 ? -1.f : 1.f);
  if (v <= 0) return 0;
  float dz = c.info.deadzone;
  if (dz > 0) {
    if (v < dz) return 0;
    v = std::clamp((v - dz) / (1 - dz), 0.0f, 1.0f);
  }
  if (c.info.curve != 1) v = std::pow(v, c.info.curve);
  return std::min(v, 1.0f);
}

float Actions::rawValue(const Compiled& c, const Input& in, int pad, bool prev, bool kbm) const {
  float v = 0;
  for (auto& b : c.binds) v = std::max(v, one(b, c, in, pad, prev, kbm));
  return v;
}

// toggle / double-tap / long-press: worked out once a frame per action and pad, from the bindings' own edges
const Actions::ModeState* Actions::modeValue(const std::string& action, const Compiled& c, const Input& in, int pad, bool kbm) const {
  ModeState& st = modeState_[{action, pad}];
  if (st.frame == in.frame) return &st;
  bool fresh = st.frame + 1 != in.frame;
  st.frame = in.frame;
  st.prevValue = fresh ? 0 : st.value;
  bool now = rawValue(c, in, pad, false, kbm) > 0.5f, before = rawValue(c, in, pad, true, kbm) > 0.5f;
  bool edge = now && !before;
  double t = nowSeconds();
  if (c.mode == "toggle") {
    if (edge) st.latched = !st.latched;
    st.value = st.latched ? 1.f : 0.f;
    if (fresh) st.prevValue = st.value * (edge ? 0.f : 1.f);
  } else if (c.mode == "double") {
    if (edge) {
      if (t - st.lastTap < 0.3) st.active = true, st.lastTap = -10;
      else st.lastTap = t;
    }
    if (!now) st.active = false;
    st.value = st.active ? 1.f : 0.f;
  } else {   // long
    if (edge || (fresh && now)) st.downAt = t;
    st.value = now && t - st.downAt >= c.info.holdTime ? 1.f : 0.f;
  }
  return &st;
}

float Actions::value(const std::string& action, const Input& in, int pad, bool kbm) const {
  const Compiled* c = find(action, in.playerOfPad(pad));
  if (!c || !setActive(c->info.set, pad)) return 0;
  if (c->mode == "press" || c->mode.empty()) return rawValue(*c, in, pad, false, kbm);
  return modeValue(action, *c, in, pad, kbm)->value;
}
bool Actions::pressed(const std::string& action, const Input& in, int pad, bool kbm) const {
  const Compiled* c = find(action, in.playerOfPad(pad));
  if (!c || !setActive(c->info.set, pad)) return false;
  if (c->mode == "press" || c->mode.empty()) return rawValue(*c, in, pad, false, kbm) > 0.5f && !(rawValue(*c, in, pad, true, kbm) > 0.5f);
  const ModeState* s = modeValue(action, *c, in, pad, kbm);
  return s->value > 0.5f && s->prevValue <= 0.5f;
}
bool Actions::released(const std::string& action, const Input& in, int pad, bool kbm) const {
  const Compiled* c = find(action, in.playerOfPad(pad));
  if (!c || !setActive(c->info.set, pad)) return false;
  if (c->mode == "press" || c->mode.empty()) return !(rawValue(*c, in, pad, false, kbm) > 0.5f) && rawValue(*c, in, pad, true, kbm) > 0.5f;
  const ModeState* s = modeValue(action, *c, in, pad, kbm);
  return s->value <= 0.5f && s->prevValue > 0.5f;
}

vec2 Actions::look(const Input& in, int pad, bool kbm, float dt) const {
  vec2 s(axis("look_left", "look_right", in, pad, kbm), axis("look_up", "look_down", in, pad, kbm));
  float m = glm::length(s);
  if (m > 1) s /= m, m = 1;
  const InputConfig& pc = pad >= 0 ? in.cfgOf(pad) : in.cfg;   // a split-screen player's own stick settings
  if (m > 0 && pc.lookCurve != 1) s *= std::pow(m, pc.lookCurve - 1);   // radial response curve
  vec2 r = s * dt * 2.6f * pc.padLookSpeed;
  if (pc.invertPadY) r.y = -r.y;
  if (pad < 0 && kbm) {
    vec2 md = glm::clamp(in.mouseDelta, vec2(-150), vec2(150)) * in.cfg.mouseSensitivity * 0.0174533f;
    if (in.cfg.invertMouseY) md.y = -md.y;
    r += md;
  }
  return r;
}

const ActionInfo& Actions::info(const std::string& action) const {
  static ActionInfo none;
  const Compiled* c = find(action);
  return c ? c->info : none;
}
std::vector<std::string> Actions::names() const {
  std::vector<std::string> out;
  for (auto& n : order_)
    if (map_.contains(n)) out.push_back(n);
  return out;
}
std::vector<std::string> Actions::defaults(const std::string& action) const {
  std::vector<std::string> out;
  auto it = map_.find(action);
  if (it != map_.end() && it->is_array())
    for (auto& b : *it)
      if (b.is_string()) out.push_back(b.get<std::string>());
  return out;
}
bool Actions::customised(const std::string& action, int player) const {
  json u = playerInputView(player).value("bindings", json::object());
  u = u.is_object() ? u.value(projectKey(), json::object()) : json::object();
  return u.is_object() && u.contains(action);
}
std::vector<std::string> Actions::bound(const std::string& action, int player) const {
  json u = playerInputView(player).value("bindings", json::object());
  u = u.is_object() ? u.value(projectKey(), json::object()) : json::object();
  if (!(u.is_object() && u.contains(action) && u[action].is_array())) return defaults(action);
  std::vector<std::string> out;
  for (auto& b : u[action])
    if (b.is_string()) out.push_back(b.get<std::string>());
  return out;
}
void Actions::rebind(const std::string& action, const std::vector<std::string>& binds, int player) {
  json& u = playerInput(player)["bindings"][projectKey()];
  if (binds == defaults(action)) {   // back to the default: drop the override (none yet on a fresh profile: u is null)
    if (u.is_object()) u.erase(action);
  } else
    u[action] = binds;
  saveSettings();
  dirty_ = true;
  modeState_.clear();
}
void Actions::resetBindings(const std::string& action, int player) {
  json& b = playerInput(player)["bindings"];
  if (!b.is_object()) {}   // (nothing rebound yet)
  else if (action.empty()) b.erase(projectKey());
  else if (b.contains(projectKey()) && b[projectKey()].is_object()) b[projectKey()].erase(action);
  saveSettings();
  dirty_ = true;
}
std::string Actions::mode(const std::string& action, int player) const {
  const Compiled* c = find(action, player);
  return c ? c->mode : "press";
}
void Actions::setMode(const std::string& action, const std::string& m, int player) {
  json& modes = playerInput(player)["modes"];
  if (m.empty() || m == info(action).mode) {
    if (modes.is_object()) modes.erase(action);   // (null on a fresh profile)
  } else
    modes[action] = m;
  saveSettings();
  dirty_ = true;
  modeState_.clear();
}
std::vector<std::string> Actions::clashes(const std::string& action, const std::string& bind, int player) const {
  std::vector<std::string> out;
  const ActionInfo& a = info(action);
  for (auto& n : names()) {
    if (n == action) continue;
    const ActionInfo& b = info(n);
    if (!b.rebind && b.set != "always") continue;
    bool overlap = a.set == b.set || a.set == "always" || b.set == "always";
    if (!overlap) continue;
    for (auto& x : bound(n, player))
      if (x == bind) {
        out.push_back(n);
        break;
      }
  }
  return out;
}
void Actions::setActiveSets(int pad, const std::vector<std::string>& sets) {
  if (pad == -2) sets_.clear();
  if (sets.empty()) sets_.erase(pad);
  else sets_[pad] = sets;
}
bool Actions::setActive(const std::string& set, int pad) const {
  if (set.empty() || set == "menu" || set == "always" || sets_.empty()) return true;
  auto it = sets_.find(pad);
  if (it == sets_.end()) it = sets_.find(-2);
  if (it == sets_.end()) return true;
  return std::find(it->second.begin(), it->second.end(), set) != it->second.end();
}

// ---- file watcher ---------------------------------------------------------------------------------------------------
void FileWatcher::watch(const std::string& path, std::function<void()> cb) { files_.push_back({path, fileMTime(path), std::move(cb)}); }
void FileWatcher::watchDir(const std::string& dir, const std::string& ext, std::function<void(const std::string&)> cb) {
  D d{dir, ext, {}, std::move(cb)};
  for (auto& f : listDir(dir))
    if (f.ends_with(ext)) d.seen[f] = fileMTime(dir + "/" + f);
  dirs_.push_back(std::move(d));
}
void FileWatcher::poll() {
  double t = nowSeconds();
  if (t < next_) return;
  next_ = t + 0.25;
  for (auto& w : files_) {
    i64 m = fileMTime(w.path);
    if (m && m != w.mtime) {
      w.mtime = m;
      w.cb();
    }
  }
  for (auto& d : dirs_)
    for (auto& f : listDir(d.dir)) {
      if (!f.ends_with(d.ext)) continue;
      i64 m = fileMTime(d.dir + "/" + f);
      auto it = d.seen.find(f);
      if (it == d.seen.end() || it->second != m) {
        d.seen[f] = m;
        if (it != d.seen.end()) d.cb(d.dir + "/" + f);
      }
    }
}

// ---- module loader --------------------------------------------------------------------------------------------------
std::string sharedLibName(const std::string& base) {
#ifdef _WIN32
  return base + ".dll";
#elif defined(__APPLE__)
  return "lib" + base + ".dylib";
#else
  return "lib" + base + ".so";
#endif
}

bool Module::load(const std::string& path) {
  namespace fs = std::filesystem;
  path_ = path;
  mtime_ = fileMTime(path);
  if (!mtime_) {
    KERR("module %s not found", path.c_str());
    return false;
  }
  gen_++;
  std::error_code ec;
  fs::path dir = fs::path(paths::user()) / "hot";
  fs::create_directories(dir, ec);
  fs::path src(path);
  loadedCopy_ = (dir / (src.stem().string() + "." + std::to_string(gen_) + "." + std::to_string(os::pid()) + src.extension().string())).string();
  fs::copy_file(src, loadedCopy_, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    KERR("module copy failed: %s", ec.message().c_str());
    return false;
  }
#ifdef _WIN32
  // (platform) Windows locks a loaded DLL: the copy is what stays loaded, so the build can write the original again
  handle_ = (void*)LoadLibraryW(fs::path(loadedCopy_).wstring().c_str());
  if (!handle_) KERR("LoadLibrary %s failed (error %lu)", loadedCopy_.c_str(), (unsigned long)GetLastError());
#else
  handle_ = dlopen(loadedCopy_.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle_) KERR("dlopen: %s", dlerror());
#endif
  if (!handle_) {   // (a failed copy used to stay behind, and the next frame tried again: 4 MB a frame, 13 GB once)
    fs::remove(loadedCopy_, ec);
    failedPath_ = path;
    failedMTime_ = mtime_;
    KWARN("module %s did not load: it will be tried again when it is rebuilt", path.c_str());
  } else failedMTime_ = 0;
  return handle_ != nullptr;
}

void Module::cleanStaleCopies() {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path dir = fs::path(paths::user()) / "hot";
  int removed = 0;
  for (auto& e : fs::directory_iterator(dir, ec)) {
    // names are <stem>.<generation>.<pid><ext>: a copy whose process is gone can go
    std::string n = e.path().stem().string();
    size_t dot = n.rfind('.');
    long pid = dot == std::string::npos ? 0 : std::atol(n.c_str() + dot + 1);
    bool alive = os::processAlive(pid);   // (platform)
    if (pid > 0 && !alive) removed += fs::remove(e.path(), ec) ? 1 : 0;
  }
  if (removed) KLOG("hot: removed %d module copies left by closed programs", removed);
}

void Module::unload() {
  if (!handle_) return;
#ifdef _WIN32
  FreeLibrary((HMODULE)handle_);
#else
  dlclose(handle_);
#endif
  handle_ = nullptr;
  std::error_code ec;
  std::filesystem::remove(loadedCopy_, ec);
}

void* Module::symbol(const char* name) const {
  if (!handle_) return nullptr;
#ifdef _WIN32
  return (void*)GetProcAddress((HMODULE)handle_, name);
#else
  return dlsym(handle_, name);
#endif
}

bool Module::changedOnDisk() const {
  i64 m = fileMTime(path_);
  if (!m || m == mtime_) return false;
  // the linker may still be writing: only report once the file has been quiet for a moment
  static i64 lastSeen = 0;
  static double since = 0;
  if (m != lastSeen) {
    lastSeen = m;
    since = nowSeconds();
    return false;
  }
  return nowSeconds() - since > 0.4;
}

}  // namespace kosmos
