// script_tools.cpp: Luau scripts that belong to no entity.
//  - Autoload scripts (like Godot's autoloads): the files project.json "autoload" lists (["scripts/rules.lua"]) and every
//    scripts/autoload/*.lua. While playing each has one instance: start() before anything asks for it, update(dt) and
//    lateUpdate(dt) every frame (dt 0 while paused), stop() when play stops. Timers, events, require and props (the file's
//    defaults) work as for entity scripts; self.entity is nil. Other scripts reach one with autoload("rules") (its file
//    name), which also starts it if it has not started yet (so an entity's start() may use it).
//  - Editor tool scripts: tools/*.lua (the project's) and data/tools/*.lua (the engine's). They run while editing, not in
//    play: Tools > Scripts lists them by their `name` (else the file name) with their leading comment as the tip. Choosing
//    one calls its run(); a tool with update(dt) keeps running (checked in the menu) until chosen again. What a tool does to
//    the scene is one undo step (editor.undo(label, fn) makes more). They see the whole API plus `editor`:
//    editor.selection() editor.select(e | {e...} | nil) editor.toast(text[, "info"|"ok"|"warning"|"error"])
//    editor.camera() -> position, rotation   editor.undo(label, fn)   editor.editing
//  - Commands: script.autoloads, script.tools, script.tool <name|file> [stop].
#include <imgui.h>

#include <algorithm>
#include <filesystem>

#include "addons.h"
#include "mods.h"
#include "editor_internal.h"
#include "script_internal.h"

namespace kosmos::lua {

namespace {
struct Auto {
  std::string path, name;
  u32 id = 0;
};
std::vector<Auto> g_autos;
bool g_autosLive = false;    // play is running and the list was made
struct Tool {
  std::string path, name, tip;
  u32 id = 0;
  bool running = false;      // update(dt) every frame while editing
};
std::vector<Tool> g_tools;
double g_toolsScan = -100;

std::string stem(const std::string& p) { return std::filesystem::path(p).stem().string(); }
std::string trimmed(std::string s) {
  s.erase(0, s.find_first_not_of(" \t\r"));
  s.erase(s.find_last_not_of(" \t\r") + 1);
  return s;
}

void listAutoloads() {
  g_autos.clear();
  std::vector<std::string> files;
  if (auto a = engine().project.find("autoload"); a != engine().project.end() && a->is_array())
    for (auto& f : *a)
      if (f.is_string()) files.push_back(f.get<std::string>());
  for (auto& f : listDir(paths::projectFile("scripts/autoload")))
    if (f.ends_with(".lua") || f.ends_with(".luau")) files.push_back("scripts/autoload/" + f);
  for (auto& f : addons::enabledFiles("autoload")) files.push_back(f);   // (polishC) enabled add-ons' (addons.cpp)
  for (auto& f : mods::files("autoload")) files.push_back(f);            // (polishC) active player mods' (mods.cpp)
  u32 n = 0;
  for (auto& f : files) {
    std::string p = projectRel(f);
    if (std::any_of(g_autos.begin(), g_autos.end(), [&](const Auto& x) { return x.path == p; })) continue;
    g_autos.push_back({p, stem(p), kAutoloadIds + n++});
  }
}

Auto* autoByName(const std::string& n) {
  for (auto& a : g_autos)
    if (a.name == n || a.path == n) return &a;
  return nullptr;
}

Instance* startAuto(Auto& a) {
  if (Instance* in = instanceOf(a.id)) return in;
  Instance* in = makeInstance(a.id, a.path, json::object(), true);
  if (in) KLOG("[lua] autoload %s started", a.name.c_str());
  return in;
}

void scanTools() {
  if (nowSeconds() - g_toolsScan < 2) return;
  g_toolsScan = nowSeconds();
  std::vector<std::pair<std::string, std::string>> files;   // (path as scripts name it, absolute)
  for (auto& f : listDir(paths::data("tools")))
    if (f.ends_with(".lua")) files.push_back({"data/tools/" + f, paths::data("tools/" + f)});
  if (!paths::project().empty())
    for (auto& f : listDir(paths::projectFile("tools")))
      if (f.ends_with(".lua") || f.ends_with(".luau")) files.push_back({"tools/" + f, paths::projectFile("tools/" + f)});
  for (auto& f : addons::enabledFiles("tools")) files.push_back({f, paths::projectFile(f)});   // (polishC) enabled add-ons' tools
  std::vector<Tool> now;
  u32 n = 0;
  for (auto& [rel, abs] : files) {
    Tool t;
    t.path = projectRel(rel);
    t.name = stem(rel);
    std::string src;
    if (readFile(abs, src)) {   // its first comment: the tip; `name = "..."` in it: the menu name
      if (src.rfind("--", 0) == 0) t.tip = trimmed(src.substr(2, src.find('\n') - 2));
      size_t k = src.find("name = \"");
      if (k != std::string::npos && k < 600) t.name = src.substr(k + 8, src.find('"', k + 8) - k - 8);
    }
    t.id = kToolIds + n++;
    for (auto& old : g_tools)
      if (old.path == t.path) t.running = old.running, t.id = old.id;
    now.push_back(t);
  }
  for (auto& old : g_tools)   // tools whose file went away
    if (std::none_of(now.begin(), now.end(), [&](const Tool& t) { return t.path == old.path; })) destroyInstance(old.id, false);
  g_tools = std::move(now);
}

Tool* toolByName(const std::string& n) {
  scanTools();
  for (auto& t : g_tools)
    if (t.name == n || t.path == n || stem(t.path) == n) return &t;
  return nullptr;
}

// run a tool's function (run, or update with dt) as one undo step
bool toolCall(Tool& t, Callback cb, const char* method, double dt) {
  Engine& en = engine();
  if (en.playing()) return false;
  Instance* in = makeInstance(t.id, t.path, json::object(), false);
  if (!in) return false;
  lua_State* L = vm().L;
  if (cb == CB_UPDATE) {
    lua_pushnumber(L, dt);
    instanceCallback(t.id, CB_UPDATE, 1);
    return true;
  }
  editorBeginUndoGroup(std::string("tool: ") + t.name);
  editorPushUndo(("tool: " + t.name).c_str());   // (the step opens now: script edits do not open one themselves)
  bool ok = callMethod(t.id, method, 0, 0);
  editorEndUndoGroup();
  return ok;
}

// ---- the editor table -------------------------------------------------------------------------------------------------
int ed_selection(lua_State* L) {
  auto ids = editorSelectionList();
  lua_createtable(L, (int)ids.size(), 0);
  int i = 1;
  for (u32 id : ids) {
    pushEntity(L, id);
    lua_rawseti(L, -2, i++);
  }
  return 1;
}
int ed_select(lua_State* L) {
  std::vector<u32> ids;
  if (lua_istable(L, 1)) {
    for (int i = 1;; i++) {
      lua_rawgeti(L, 1, i);
      if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        break;
      }
      if (u32 id = toEntityId(L, -1)) ids.push_back(id);
      lua_pop(L, 1);
    }
  } else if (u32 id = toEntityId(L, 1)) ids.push_back(id);
  editorSelect(ids);
  return 0;
}
int ed_toast(lua_State* L) {
  std::string kind = luaL_optstring(L, 2, "info");
  editorToast(luaL_checkstring(L, 1), kind == "ok" ? 1 : kind == "warning" ? 2 : kind == "error" ? 3 : 0);
  return 0;
}
int ed_camera(lua_State* L) {
  pushVec(L, engine().editorCam.pos);
  pushQuat(L, engine().editorCam.rot);
  return 2;
}
int ed_undo(lua_State* L) {   // editor.undo(label, fn): what fn changes is one undo step
  std::string label = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  editorBeginUndoGroup(label);
  editorPushUndo(label.c_str());
  lua_pushvalue(L, 2);
  int st = lua_pcall(L, 0, 0, 0);
  editorEndUndoGroup();
  if (st != LUA_OK) lua_error(L);
  return 0;
}
int ed_index(lua_State* L) {
  std::string k = luaL_checkstring(L, 2);
  if (k == "editing") {
    lua_pushboolean(L, engine().mode == Mode::Editor && !engine().playing());
    return 1;
  }
  return 0;
}
int l_autoload(lua_State* L) {   // autoload("rules") -> its instance table (started on demand while playing)
  std::string n = luaL_checkstring(L, 1);
  if (!engine().playing()) {
    lua_pushnil(L);
    return 1;
  }
  if (!g_autosLive) listAutoloads(), g_autosLive = true;
  Auto* a = autoByName(n);
  Instance* in = a ? startAuto(*a) : nullptr;
  if (in) lua_getref(L, in->self);
  else lua_pushnil(L);
  return 1;
}
}  // namespace

void registerToolGlobals(lua_State* L) {
  static const luaL_Reg ed[] = {{"selection", ed_selection}, {"select", ed_select}, {"toast", ed_toast}, {"camera", ed_camera}, {"undo", ed_undo},
                                {nullptr, nullptr}};
  luaL_register(L, "editor", ed);
  lua_newtable(L);   // editor.editing through __index
  lua_pushcfunction(L, ed_index, "editor.__index");
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_pop(L, 1);
  lua_pushcfunction(L, l_autoload, "autoload");
  lua_setglobal(L, "autoload");
}

void autoloadFrame(double dt) {
  Engine& en = engine();
  VM& V = vm();
  if (!V.L) return;
  if (en.playing()) {
    if (!g_autosLive) listAutoloads(), g_autosLive = true;
    for (auto& a : g_autos) startAuto(a);
    double step = en.paused ? 0.0 : dt;
    for (auto& a : g_autos) {
      if (!instanceOf(a.id)) continue;
      lua_pushnumber(V.L, step);
      instanceCallback(a.id, CB_UPDATE, 1);
      lua_pushnumber(V.L, step);
      instanceCallback(a.id, CB_LATE, 1);
    }
  } else if (g_autosLive) autoloadsStop();
  // tools that keep running while editing
  if (en.mode == Mode::Editor && !en.playing())
    for (auto& t : g_tools)
      if (t.running && !toolCall(t, CB_UPDATE, "update", dt)) t.running = false;
}

void autoloadsStop() {
  for (auto& a : g_autos)
    if (instanceOf(a.id)) destroyInstance(a.id, true);
  g_autos.clear();
  g_autosLive = false;
}

void registerToolCommands() {
  registerCommand("script.autoloads", "the autoload scripts (project.json \"autoload\", scripts/autoload/*.lua): running while playing", [](auto&) {
    if (!g_autosLive) listAutoloads();
    json r = json::array();
    for (auto& a : g_autos) r.push_back({{"name", a.name}, {"path", a.path}, {"running", instanceOf(a.id) != nullptr}});
    return r;
  });
  registerCommand("script.tools", "editor tool scripts (tools/*.lua, data/tools/*.lua): Tools > Scripts", [](auto&) {
    g_toolsScan = -100;
    scanTools();
    json r = json::array();
    for (auto& t : g_tools) r.push_back({{"name", t.name}, {"path", t.path}, {"running", t.running}, {"tip", t.tip}});
    return r;
  });
  registerCommand("script.newtool", "script.newtool <Name>: a new editor tool script (tools/<name>.lua) from the template, opened in the Code panel", [](auto& a) {
    std::string n = a.size() > 1 ? a[1] : "MyTool";
    std::string file = n;
    std::transform(file.begin(), file.end(), file.begin(), ::tolower);
    std::string abs = paths::projectFile("tools/" + file + ".lua");
    if (!fileExists(abs)) {
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::path(abs).parent_path(), ec);
      writeFile(abs, strf("-- %s: what this tool does (shown as its tip in Tools).\n"
                          "local Tool = { name = \"%s\" }\n\n"
                          "-- chosen in Tools: everything it changes in the scene is one undo step\n"
                          "function Tool:run()\n"
                          "  for _, e in editor.selection() do\n"
                          "    e.position = e.position + vec3(0, 1, 0)\n"
                          "  end\n"
                          "  editor.toast(\"%s: moved \" .. #editor.selection() .. \" up\", \"ok\")\n"
                          "end\n\n"
                          "-- optional: function Tool:update(dt) end  (keeps running while editing until chosen again)\n"
                          "return Tool\n",
                          n.c_str(), n.c_str(), n.c_str()));
    }
    g_toolsScan = -100;
    if (engine().mode == Mode::Editor) openDoc(abs);
    return json{{"file", "tools/" + file + ".lua"}};
  });
  registerCommand("script.tool", "script.tool <name|file> [stop]: run an editor tool script (one undo step); one with update(dt) keeps running", [](auto& a) {
    if (a.size() < 2) return json{{"error", "script.tool <name> [stop]"}};
    Tool* t = toolByName(a[1]);
    if (!t) return json{{"error", "no tool " + a[1] + " (script.tools)"}};
    if (engine().playing()) return json{{"error", "tools run while editing (stop playing first)"}};
    if (a.size() > 2 && a[2] == "stop") {
      t->running = false;
      return json{{"tool", t->name}, {"running", false}};
    }
    bool ok = toolCall(*t, CB_START, "run", 0);
    Instance* in = instanceOf(t->id);
    bool hasUpdate = in && in->file->fn[CB_UPDATE] != LUA_NOREF;
    if (hasUpdate) t->running = !t->running;
    return json{{"tool", t->name}, {"ran", ok}, {"running", t->running}, {"error", in && !in->file->error.empty() ? in->file->error : ""}};
  });
}

}  // namespace kosmos::lua

namespace kosmos::script {
// Tools > Scripts in the editor's menu bar
void toolsMenu() {
  using namespace lua;
  scanTools();
  if (!ImGui::BeginMenu("Tools")) return;
  if (g_tools.empty()) ImGui::TextDisabled("No tool scripts: put .lua files in tools/ (each returns {name=, run=function(self) end})");
  bool playing = engine().playing();
  for (auto& t : g_tools) {
    if (ImGui::MenuItem(t.name.c_str(), nullptr, t.running, !playing)) runCommand("script.tool " + t.path);
    if (ImGui::IsItemHovered() && !t.tip.empty()) ImGui::SetTooltip("%s\n(%s)", t.tip.c_str(), t.path.c_str());
  }
  ImGui::Separator();
  if (ImGui::MenuItem("New tool script...")) runCommand("script.newtool MyTool");
  ImGui::EndMenu();
}
}  // namespace kosmos::script
