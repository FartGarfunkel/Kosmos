// platform.h: the window and OpenGL context (SDL2), input (keyboard, mouse, up to 8 gamepads), the file watcher that
// drives hot reload, and the game-module loader (a shared library reloaded while the editor runs).
#pragma once
#include "core.h"

struct SDL_Window;
union SDL_Event;
typedef struct _SDL_GameController SDL_GameController;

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

// Gamepad buttons use SDL's GameController layout (A B X Y Back Guide Start LS RS LB RB Up Down Left Right ...).
enum PadButton { PAD_A, PAD_B, PAD_X, PAD_Y, PAD_BACK, PAD_GUIDE, PAD_START, PAD_LS, PAD_RS, PAD_LB, PAD_RB,
                 PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_BUTTONS = 21 };
enum PadAxis { PAD_LX, PAD_LY, PAD_RX, PAD_RY, PAD_LT, PAD_RT, PAD_AXES };

struct Gamepad {
  int instanceId = -1;
  SDL_GameController* gc = nullptr;
  std::string name;
  float axis[PAD_AXES] = {};       // sticks -1..1 with a radial dead zone; triggers 0..1
  float axisPrev[PAD_AXES] = {};   // last frame's (so a stick or trigger binding is "pressed" once, not every frame)
  bool btn[PAD_BUTTONS] = {}, prev[PAD_BUTTONS] = {};
  bool pressed(int b) const { return btn[b] && !prev[b]; }
  vec2 stick(int which) const { return which ? vec2(axis[PAD_RX], axis[PAD_RY]) : vec2(axis[PAD_LX], axis[PAD_LY]); }
  void rumble(float low, float high, int ms);
};

struct Input {
  bool key[512] = {}, keyPrev[512] = {};
  bool mouse[8] = {}, mousePrev[8] = {};
  vec2 mousePos{0}, mouseDelta{0};
  float wheel = 0;
  bool quit = false;
  bool uiWantsKeyboard = false, uiWantsMouse = false;   // set from ImGui each frame
  std::string text;                                     // text typed this frame
  std::vector<Gamepad> pads;
  // Who reads which gamepad: player 1 (pad -1) has the keyboard, the mouse and its own pad (sharedPad: the first pad
  // nobody else claimed that was touched); split-screen players 2+ claim theirs (claimedPads, set by the engine).
  u32 claimedPads = 0;
  int sharedPad = -1;

  bool down(int scancode) const { return key[scancode]; }
  bool pressed(int scancode) const { return key[scancode] && !keyPrev[scancode]; }
  bool released(int scancode) const { return !key[scancode] && keyPrev[scancode]; }
  bool mouseDown(int b) const { return mouse[b]; }
  bool mousePressed(int b) const { return mouse[b] && !mousePrev[b]; }
  bool mouseReleased(int b) const { return !mouse[b] && mousePrev[b]; }
  void setRelativeMouse(bool on);
  bool relativeMouse() const { return relative_; }
  void beginFrame();                                    // copies this frame's state to prev
  void handle(const SDL_Event& e);
 private:
  bool relative_ = false;
};

// Named actions bound to keys, mouse buttons and gamepad buttons/axes, from data/input.json (engine defaults) and
// projects/<p>/data/input.json (the game's, overriding by action). Bindings: "key:W", "key:Left Shift", "mouse:left",
// "mouse:right", "pad:A" (A B X Y Back Start LS RS LB RB Up Down Left Right), "axis:LX+" "axis:LY-" "axis:RT" ...
// pad = -1 reads keyboard and mouse plus player 1's gamepad (Input::sharedPad), 0.. reads that gamepad.
// kbm = false leaves out the keyboard and mouse (gameplay passes Engine::gameInput, so the player doesn't walk while
// you type in the editor, but a gamepad still plays).
class Actions {
 public:
  void load();
  float value(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const;   // 0..1
  bool down(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const { return value(action, in, pad, kbm) > 0.5f; }
  bool pressed(const std::string& action, const Input& in, int pad = -1, bool kbm = true) const;
  float axis(const std::string& neg, const std::string& pos, const Input& in, int pad = -1, bool kbm = true) const {
    return value(pos, in, pad, kbm) - value(neg, in, pad, kbm);
  }
  json& bindings() { return map_; }   // {"action": ["key:W", "axis:LY-"], ...}
  bool save();                        // into the project's data/input.json
  std::string projectFile = "data/input.json";   // the project's bindings, relative to it (Project Settings)
 private:
  json map_ = json::object();
  float one(const std::string& b, const Input& in, int pad, bool prev, bool kbm = true) const;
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
  const std::string& path() const { return path_; }
  int generation() const { return gen_; }
 private:
  void* handle_ = nullptr;
  std::string path_, loadedCopy_;
  i64 mtime_ = 0;
  int gen_ = 0;
};

std::string sharedLibName(const std::string& base);   // "kosmos_game" -> "libkosmos_game.so" / "kosmos_game.dll"

}  // namespace kosmos
