// cursor.cpp (parity1): custom mouse cursors (see cursor.h). SDL colour cursors made from images (stb_image).
#include "cursor.h"

#include <SDL.h>
#include <imgui.h>
#include <stb_image.h>

#include "app.h"

namespace kosmos::cursor {
namespace {
struct Cur {
  std::string image;
  ivec2 hotspot{0};
  SDL_Cursor* sdl = nullptr;
  bool failed = false;
};
struct State {
  std::unordered_map<std::string, Cur> byKey;          // "image|x|y" -> the SDL cursor (made once)
  std::unordered_map<std::string, std::string> names;  // defined name -> key
  std::unordered_map<std::string, SDL_Cursor*> system; // standard names
  std::string global;                                  // key of the game's cursor ("" = system arrow)
  std::string ui;                                      // what RmlUi asked for
  SDL_Cursor* applied = nullptr;                       // what we set last (nullptr: we are not in charge)
};
State& st() {
  static State s;
  return s;
}

std::string findImage(const std::string& p) {
  if (p.empty()) return "";
  if (isAbsPath(p)) return fileExists(p) ? p : "";   // (platform)
  std::vector<std::string> tries;
  if (!paths::project().empty()) tries = {paths::projectFile(p), paths::projectFile("assets/" + p)};
  tries.push_back(paths::data(p));
  tries.push_back(paths::root() + "/" + p);
  for (auto& t : tries)
    if (fileExists(t)) return t;
  return "";
}

std::string keyOf(const std::string& image, ivec2 hs) { return strf("%s|%d|%d", image.c_str(), hs.x, hs.y); }

// make (once) the SDL cursor for an image; null if it does not load (or there is no video: dedicated server)
SDL_Cursor* make(const std::string& image, ivec2 hs, std::string* err = nullptr) {
  State& S = st();
  std::string k = keyOf(image, hs);
  Cur& c = S.byKey[k];
  if (c.sdl || c.failed) return c.sdl;
  c.image = image, c.hotspot = hs;
  std::string file = findImage(image);
  int w = 0, h = 0, n = 0;
  u8* px = file.empty() ? nullptr : stbi_load(file.c_str(), &w, &h, &n, 4);
  if (!px) {
    c.failed = true;
    if (err) *err = file.empty() ? "no image " + image : "cannot read " + file;
    KWARN("cursor: %s", file.empty() ? ("no image " + image).c_str() : ("cannot read " + file).c_str());
    return nullptr;
  }
  SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px, w, h, 32, w * 4, SDL_PIXELFORMAT_RGBA32);
  if (s) {
    c.sdl = SDL_CreateColorCursor(s, std::clamp(hs.x, 0, w - 1), std::clamp(hs.y, 0, h - 1));
    SDL_FreeSurface(s);
  }
  stbi_image_free(px);
  if (!c.sdl) {
    c.failed = true;
    if (err) *err = std::string("SDL: ") + SDL_GetError();
  }
  return c.sdl;
}

SDL_Cursor* systemCursor(const std::string& name) {
  static const std::pair<const char*, SDL_SystemCursor> kinds[] = {
      {"default", SDL_SYSTEM_CURSOR_ARROW},     {"arrow", SDL_SYSTEM_CURSOR_ARROW},      {"pointer", SDL_SYSTEM_CURSOR_HAND},
      {"hand", SDL_SYSTEM_CURSOR_HAND},         {"text", SDL_SYSTEM_CURSOR_IBEAM},       {"move", SDL_SYSTEM_CURSOR_SIZEALL},
      {"crosshair", SDL_SYSTEM_CURSOR_CROSSHAIR}, {"wait", SDL_SYSTEM_CURSOR_WAIT},      {"progress", SDL_SYSTEM_CURSOR_WAITARROW},
      {"not-allowed", SDL_SYSTEM_CURSOR_NO},    {"ew-resize", SDL_SYSTEM_CURSOR_SIZEWE}, {"ns-resize", SDL_SYSTEM_CURSOR_SIZENS},
      {"nesw-resize", SDL_SYSTEM_CURSOR_SIZENESW}, {"nwse-resize", SDL_SYSTEM_CURSOR_SIZENWSE}};
  State& S = st();
  if (auto it = S.system.find(name); it != S.system.end()) return it->second;
  for (auto& [n, k] : kinds)
    if (name == n) return S.system[name] = SDL_CreateSystemCursor(k);
  return nullptr;
}

// a cursor named by RmlUi / a command: defined name, standard name, or "image [hx hy]"
SDL_Cursor* resolve(const std::string& spec) {
  std::string s = spec;
  while (!s.empty() && (s.front() == '"' || s.front() == '\'' || s.front() == ' ')) s.erase(0, 1);
  while (!s.empty() && (s.back() == '"' || s.back() == '\'' || s.back() == ' ')) s.pop_back();
  if (s.empty() || s == "auto") return nullptr;
  State& S = st();
  if (auto it = S.names.find(s); it != S.names.end()) {
    auto c = S.byKey.find(it->second);
    return c != S.byKey.end() ? c->second.sdl : nullptr;
  }
  if (SDL_Cursor* c = systemCursor(s)) return c;
  auto w = splitWords(s);
  if (w.empty() || w[0].find('.') == std::string::npos) return nullptr;
  ivec2 hs(0);
  if (w.size() >= 3) hs = ivec2(std::atoi(w[1].c_str()), std::atoi(w[2].c_str()));
  return make(w[0], hs);
}

// every frame: the cursor the game wants, while the game has the mouse
void frame() {
  State& S = st();
  Engine& en = engine();
  bool inGame = en.mode == Mode::Game && !en.input.relativeMouse() && !(ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse);
  if (!inGame) {
    if (S.applied) SDL_SetCursor(SDL_GetDefaultCursor());   // hand it back (ImGui sets its own on change)
    S.applied = nullptr;
    return;
  }
  SDL_Cursor* want = resolve(S.ui);
  if (!want && !S.global.empty()) {
    auto it = S.byKey.find(S.global);
    want = it != S.byKey.end() ? it->second.sdl : nullptr;
  }
  if (!want) want = SDL_GetDefaultCursor();
  if (want != SDL_GetCursor()) SDL_SetCursor(want);
  S.applied = want;
}
}  // namespace

bool set(const std::string& image, ivec2 hotspot) {
  State& S = st();
  if (image.empty() || image == "default") {
    S.global.clear();
    return true;
  }
  if (!make(image, hotspot)) return false;
  S.global = keyOf(image, hotspot);
  return true;
}
bool define(const std::string& name, const std::string& image, ivec2 hotspot) {
  if (!make(image, hotspot)) return false;
  st().names[name] = keyOf(image, hotspot);
  return true;
}
void fromUi(const std::string& name) { st().ui = name; }
json info() {
  State& S = st();
  json names = json::object();
  for (auto& [n, k] : S.names) names[n] = k;
  auto cur = S.byKey.find(S.global);
  return {{"global", cur != S.byKey.end() ? json{{"image", cur->second.image}, {"hotspot", {cur->second.hotspot.x, cur->second.hotspot.y}}} : json("default")},
          {"ui", S.ui}, {"defined", names}, {"applied", S.applied != nullptr},
          {"current", S.applied && S.applied == (cur != S.byKey.end() ? cur->second.sdl : nullptr) ? "global" : S.applied ? "ui/system" : "editor"}};
}

void registerCursors() {
  engine().addUpdateHook([](double) { frame(); });
  registerCommand("cursor.set", "cursor.set <image|default> [hx hy]: the game's mouse cursor (image + hotspot pixel)", [](auto& a) -> json {
    if (a.size() < 2) return json{{"error", "cursor.set <image|default> [hx hy]"}};
    ivec2 hs = a.size() >= 4 ? ivec2(std::atoi(a[2].c_str()), std::atoi(a[3].c_str())) : ivec2(0);
    if (!set(a[1], hs)) return json{{"error", "could not make a cursor from " + a[1]}};
    return info();
  });
  registerCommand("cursor.define", "cursor.define <name> <image> [hx hy]: a named cursor for RCSS `cursor: <name>;`", [](auto& a) -> json {
    if (a.size() < 3) return json{{"error", "cursor.define <name> <image> [hx hy]"}};
    ivec2 hs = a.size() >= 5 ? ivec2(std::atoi(a[3].c_str()), std::atoi(a[4].c_str())) : ivec2(0);
    if (!define(a[1], a[2], hs)) return json{{"error", "could not make a cursor from " + a[2]}};
    return info();
  });
  registerCommand("cursor.info", "cursor.info: the cursor state", [](auto&) -> json { return info(); });
}
}  // namespace kosmos::cursor
