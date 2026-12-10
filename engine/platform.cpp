// platform.cpp: SDL2 window + GL 4.5 context, input, file watcher, module loader. See platform.h.
#include "platform.h"

#include <SDL.h>
#include <glad/gl.h>

#include <cstring>
#include <filesystem>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#define getpid _getpid
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace kosmos {

static void GLAPIENTRY glDebugCb(GLenum, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar* msg, const void*) {
  if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
  if (type == GL_DEBUG_TYPE_ERROR) KERR("GL error %u: %s", id, msg);
  else if (severity == GL_DEBUG_SEVERITY_HIGH) KWARN("GL: %s", msg);
}

bool Window::open(const char* title, int w, int h, bool hidden) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) != 0) {
    KERR("SDL_Init: %s", SDL_GetError());
    return false;
  }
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
void Gamepad::rumble(float low, float high, int ms) {
  if (gc) SDL_GameControllerRumble(gc, (Uint16)(saturate(low) * 65535), (Uint16)(saturate(high) * 65535), ms);
}

void Input::setRelativeMouse(bool on) {
  if (on == relative_) return;
  relative_ = on;
  SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
}

static float deadZone(float x, float y, float& ox, float& oy) {   // radial dead zone 0.17, rescaled to 0..1
  float m = std::sqrt(x * x + y * y);
  const float dz = 0.17f;
  if (m < dz) { ox = oy = 0; return 0; }
  float s = std::min(1.0f, (m - dz) / (1 - dz)) / m;
  ox = x * s;
  oy = y * s;
  return m;
}

void Input::beginFrame() {
  memcpy(keyPrev, key, sizeof key);
  memcpy(mousePrev, mouse, sizeof mouse);
  mouseDelta = vec2(0);
  wheel = 0;
  text.clear();
  for (auto& p : pads) {
    memcpy(p.prev, p.btn, sizeof p.btn);
    memcpy(p.axisPrev, p.axis, sizeof p.axis);
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX && b < PAD_BUTTONS; b++)
      p.btn[b] = SDL_GameControllerGetButton(p.gc, (SDL_GameControllerButton)b);
    auto ax = [&](SDL_GameControllerAxis a) { return SDL_GameControllerGetAxis(p.gc, a) / 32767.0f; };
    deadZone(ax(SDL_CONTROLLER_AXIS_LEFTX), ax(SDL_CONTROLLER_AXIS_LEFTY), p.axis[PAD_LX], p.axis[PAD_LY]);
    deadZone(ax(SDL_CONTROLLER_AXIS_RIGHTX), ax(SDL_CONTROLLER_AXIS_RIGHTY), p.axis[PAD_RX], p.axis[PAD_RY]);
    p.axis[PAD_LT] = std::max(0.0f, ax(SDL_CONTROLLER_AXIS_TRIGGERLEFT));
    p.axis[PAD_RT] = std::max(0.0f, ax(SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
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

void Input::handle(const SDL_Event& e) {
  switch (e.type) {
    case SDL_QUIT: quit = true; break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
      if (e.key.keysym.scancode < 512) key[e.key.keysym.scancode] = e.type == SDL_KEYDOWN;
      break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
      if (e.button.button < 8) mouse[e.button.button] = e.type == SDL_MOUSEBUTTONDOWN;
      break;
    case SDL_MOUSEMOTION:
      mousePos = vec2(e.motion.x, e.motion.y);
      mouseDelta += vec2(e.motion.xrel, e.motion.yrel);
      break;
    case SDL_MOUSEWHEEL: wheel += e.wheel.preciseY; break;
    case SDL_TEXTINPUT: text += e.text.text; break;
    case SDL_CONTROLLERDEVICEADDED: {
      SDL_GameController* gc = SDL_GameControllerOpen(e.cdevice.which);
      if (!gc) break;
      Gamepad p;
      p.gc = gc;
      p.instanceId = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
      p.name = SDL_GameControllerName(gc) ? SDL_GameControllerName(gc) : "pad";
      pads.push_back(p);
      KLOG("gamepad connected: %s", p.name.c_str());
      break;
    }
    case SDL_CONTROLLERDEVICEREMOVED:
      for (size_t i = 0; i < pads.size(); i++)
        if (pads[i].instanceId == e.cdevice.which) {
          KLOG("gamepad removed: %s", pads[i].name.c_str());
          SDL_GameControllerClose(pads[i].gc);
          pads.erase(pads.begin() + i);
          break;
        }
      break;
    case SDL_WINDOWEVENT:
      if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {   // keys held while alt-tabbing must not stick
        memset(key, 0, sizeof key);
        memset(mouse, 0, sizeof mouse);
      }
      break;
  }
}

// ---- actions ------------------------------------------------------------------------------------------------------
Actions& actions() {
  static Actions a;
  return a;
}
void Actions::load() {
  map_ = json::object();
  for (std::string f : {paths::data("input.json"), paths::projectFile("data/input.json")}) {
    json j;
    if (!paths::project().empty() || f == paths::data("input.json"))
      if (loadJson(f, j) && j.contains("actions"))
        for (auto& [k, v] : j["actions"].items()) map_[k] = v;
  }
  KLOG("input: %d actions", (int)map_.size());
}
bool Actions::save() { return saveJson(paths::projectFile("data/input.json"), json{{"actions", map_}}); }

static int padButtonByName(const std::string& n) {
  static const char* names[] = {"A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB", "Up", "Down", "Left", "Right"};
  for (int i = 0; i < 15; i++)
    if (n == names[i]) return i;
  return -1;
}

float Actions::one(const std::string& b, const Input& in, int pad, bool prev, bool kbm) const {
  auto colon = b.find(':');
  if (colon == std::string::npos) return 0;
  std::string kind = b.substr(0, colon), name = b.substr(colon + 1);
  if (pad < 0 && kind != "key" && kind != "mouse") {   // player 1's pad, or before it has one, any unclaimed pad
    if (in.sharedPad >= 0 && in.sharedPad < (int)in.pads.size()) return one(b, in, in.sharedPad, prev);
    float v = 0;
    for (int i = 0; i < (int)in.pads.size(); i++)
      if (!(in.claimedPads >> i & 1)) v = std::max(v, one(b, in, i, prev));
    return v;
  }
  if (pad < 0) {
    if (!kbm) return 0;
    if (kind == "key") {
      SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
      return sc != SDL_SCANCODE_UNKNOWN && (prev ? in.keyPrev[sc] : in.key[sc]) ? 1.f : 0.f;
    }
    if (kind == "mouse") {
      int mb = name == "right" ? SDL_BUTTON_RIGHT : name == "middle" ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT;
      return (prev ? in.mousePrev[mb] : in.mouse[mb]) ? 1.f : 0.f;
    }
    return 0;
  }
  if (pad >= (int)in.pads.size()) return 0;
  const Gamepad& p = in.pads[pad];
  if (kind == "pad") {
    int i = padButtonByName(name);
    return i >= 0 && (prev ? p.prev[i] : p.btn[i]) ? 1.f : 0.f;
  }
  if (kind == "axis") {   // "LX+", "LY-", "LT", "RT"
    static const char* ax[] = {"LX", "LY", "RX", "RY", "LT", "RT"};
    for (int i = 0; i < 6; i++)
      if (name.rfind(ax[i], 0) == 0) {
        float v = prev ? p.axisPrev[i] : p.axis[i];
        if (name.size() > 2 && name[2] == '-') v = -v;
        return std::max(0.f, v);
      }
  }
  return 0;
}
float Actions::value(const std::string& action, const Input& in, int pad, bool kbm) const {
  auto it = map_.find(action);
  if (it == map_.end()) return 0;
  float v = 0;
  for (auto& b : *it) v = std::max(v, one(b.get<std::string>(), in, pad, false, kbm));
  return v;
}
bool Actions::pressed(const std::string& action, const Input& in, int pad, bool kbm) const {
  auto it = map_.find(action);
  if (it == map_.end()) return false;
  bool now = false, before = false;
  for (auto& b : *it) {
    now |= one(b.get<std::string>(), in, pad, false, kbm) > 0.5f;
    before |= one(b.get<std::string>(), in, pad, true, kbm) > 0.5f;
  }
  return now && !before;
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
  loadedCopy_ = (dir / (src.stem().string() + "." + std::to_string(gen_) + "." + std::to_string(getpid()) + src.extension().string())).string();
  fs::copy_file(src, loadedCopy_, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    KERR("module copy failed: %s", ec.message().c_str());
    return false;
  }
#ifdef _WIN32
  handle_ = (void*)LoadLibraryA(loadedCopy_.c_str());
  if (!handle_) KERR("LoadLibrary %s failed", loadedCopy_.c_str());
#else
  handle_ = dlopen(loadedCopy_.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle_) KERR("dlopen: %s", dlerror());
#endif
  return handle_ != nullptr;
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
