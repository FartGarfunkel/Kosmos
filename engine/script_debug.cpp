// script_debug.cpp: the Luau script debugger (MUST #22). Breakpoints (per file and line; per project, kept in the user's
// folder), stepping
// (over, into, out), pause, break on errors; while a script is held the whole world stands still and the editor shows
// the debugger: where it stopped, the call stack, each frame's locals and upvalues (tables open a few levels deep), the
// source with the current line and the breakpoints. Built on Luau's own debug API (lua_breakpoint, the debugbreak
// callback, lua_getinfo / lua_getlocal / lua_getupvalue). A step is temporary breakpoints on the lines it can reach
// (Luau's single-step mode only starts when the interpreter is entered again, not from inside a breakpoint).
// The pause is a small loop of its own (Engine::debugPauseLoop): window events, the debugger's ImGui, the live API and
// screenshots go on; commands that could run scripts are refused until it continues (setCommandGate).
// Commands: debug.break <file> <line> [off], debug.breaks [clear], debug.state, debug.continue, debug.step
// [over|into|out], debug.pause, debug.frame <n>, debug.onerror [on|off]. Panel: "Debugger" (set breakpoints in the
// source view's gutter; F9 in the Code panel toggles one at the cursor's line).
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "editor_internal.h"
#include "script_internal.h"
#include "vgraph.h"

namespace kosmos {
int codeCursorLine(std::string& path);   // editor_assets.cpp: the Code panel's active file and cursor line (0: none)
}

namespace kosmos::lua::dbg {

namespace {
struct Break {
  std::string file;   // the script path as scripts name it ("scripts/door.lua")
  int line = 0;       // as asked
  bool enabled = true;
  int actual = 0;     // where Luau put it (the nearest line with code), 0: not in loaded code (yet)
  u64 hits = 0;
};
enum class Step { None, Into, Over, Out, Pause };
struct Frame {
  std::string file, func, what;
  int line = 0;
  json locals = json::array(), upvalues = json::array();   // [{name, value}]
};
struct D {
  std::vector<Break> breaks;
  bool loaded = false;           // the project's saved breakpoints read
  std::string project;
  bool breakOnError = false;
  // stepping (after a pause): on which thread, from which line / depth. Luau's single-step mode only starts when the
  // interpreter is entered again, so a step is temporary breakpoints on every line of the files it can reach next
  Step step = Step::None;
  lua_State* stepL = nullptr;
  int stepDepth = 0, stepLine = 0;
  std::vector<std::string> tempFiles;   // files with temporary (step) breakpoints
  // the pause
  bool paused = false, resume = false;
  std::string reason;            // "breakpoint", "step", "pause", "error: ..."
  std::vector<Frame> frames;     // Lua frames, innermost first
  int sel = 0;                   // the frame shown
  double pausedAt = 0;
  u64 pauses = 0;
  bool stopAfter = false;        // "Stop" pressed: stop playing once the script has run on
  std::unordered_map<std::string, std::vector<std::string>> sources;   // file -> lines (the source view)
  std::string viewFile;          // the Debugger panel's source view when not paused
  bool warnedUi = false;
};
D& G() {
  static D d;
  return d;
}

std::string fileOfSource(const char* src) {   // "@scripts/door.lua" -> "scripts/door.lua"
  std::string s = src ? src : "";
  if (!s.empty() && (s[0] == '@' || s[0] == '=')) s = s.substr(1);
  return s;
}

// ---- breakpoints: per project, kept in the user's folder (not in the project's files) --------------------------------
std::string savePath() { return paths::userFile("debugger/" + paths::projectName() + ".json"); }
void loadBreaks() {
  D& d = G();
  if (d.loaded && d.project == paths::project()) return;
  d.loaded = true;
  d.project = paths::project();
  d.breaks.clear();
  json j;
  if (!paths::project().empty() && loadJson(savePath(), j) && j.is_object()) {
    d.breakOnError = j.value("breakOnError", false);
    for (auto& b : j.value("breakpoints", json::array()))
      if (b.is_object()) d.breaks.push_back({b.value("file", std::string()), b.value("line", 0), b.value("enabled", true)});
  }
}
void saveBreaks() {
  D& d = G();
  if (paths::project().empty()) return;
  json a = json::array();
  for (auto& b : d.breaks) a.push_back({{"file", b.file}, {"line", b.line}, {"enabled", b.enabled}});
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(savePath()).parent_path(), ec);
  saveJson(savePath(), json{{"breakpoints", a}, {"breakOnError", d.breakOnError}});
}
// (re)apply one file's breakpoints to its loaded chunk (the function on L's stack at idx)
void applyFile(lua_State* L, int idx, const std::string& file, bool clearFirst) {
  D& d = G();
  for (auto& b : d.breaks) {
    if (b.file != file) continue;
    if (clearFirst && b.actual > 0) lua_breakpoint(L, idx, b.actual, 0);
    b.actual = 0;
    if (b.enabled) b.actual = std::max(0, lua_breakpoint(L, idx, b.line, 1));
  }
}
void reapply(const std::string& file) {   // after a change: the file's loaded chunk, if it is loaded
  VM& V = vm();
  auto it = V.files.find(file);
  if (it == V.files.end() || it->second->chunk == LUA_NOREF) return;
  lua_State* L = V.L;
  lua_getref(L, it->second->chunk);
  // clear every line the file could have, then set the enabled ones
  std::vector<int> lines;
  for (auto& b : G().breaks)
    if (b.file == file) lines.push_back(b.actual ? b.actual : b.line);
  for (int l : lines) lua_breakpoint(L, -1, l, 0);
  applyFile(L, -1, file, false);
  lua_pop(L, 1);
}
void clearLine(const std::string& file, int line) {   // a removed breakpoint: off in the loaded code
  VM& V = vm();
  auto it = V.files.find(file);
  if (it == V.files.end() || it->second->chunk == LUA_NOREF) return;
  lua_getref(V.L, it->second->chunk);
  lua_breakpoint(V.L, -1, line, 0);
  lua_pop(V.L, 1);
}
bool toggle(const std::string& file, int line, int on = -1) {   // on: 1 set, 0 remove, -1 flip; returns whether it is set now
  loadBreaks();
  D& d = G();
  auto it = std::find_if(d.breaks.begin(), d.breaks.end(), [&](auto& b) { return b.file == file && (b.line == line || b.actual == line); });
  bool want = on < 0 ? it == d.breaks.end() : on == 1;
  if (it != d.breaks.end() && !want) {
    int l = it->actual ? it->actual : it->line;
    d.breaks.erase(it);
    clearLine(file, l);
  } else if (it == d.breaks.end() && want) d.breaks.push_back({file, line, true});
  reapply(file);
  saveBreaks();
  // its first breakpoint: compiled again without optimisation (constant locals and their lines come back); the
  // instances keep their state through the reload (not while it is held: then it applies as it is)
  VM& V = vm();
  if (auto f = V.files.find(file); want && f != V.files.end() && f->second->loaded && !f->second->debugBuild && !d.paused) script::reload(file);
  return want;
}

// ---- values: JSON for the panel and debug.state ----------------------------------------------------------------------
json valueJson(lua_State* L, int idx, int depth) {
  idx = lua_absindex(L, idx);
  switch (lua_type(L, idx)) {
    case LUA_TNIL: return nullptr;
    case LUA_TBOOLEAN: return (bool)lua_toboolean(L, idx);
    case LUA_TNUMBER: return lua_tonumber(L, idx);
    case LUA_TSTRING: {
      size_t n = 0;
      const char* s = lua_tolstring(L, idx, &n);
      std::string v(s, std::min<size_t>(n, 300));
      return n > 300 ? json(v + "...") : json(v);
    }
    case LUA_TTABLE: {
      if (depth <= 0) return json("{...}");
      json o = json::object();
      int count = 0;
      lua_pushnil(L);
      while (lua_next(L, idx)) {
        if (count++ >= 40) {
          lua_pop(L, 2);
          o["..."] = "(more)";
          break;
        }
        std::string k;
        if (lua_type(L, -2) == LUA_TSTRING) k = lua_tostring(L, -2);
        else if (lua_type(L, -2) == LUA_TNUMBER) k = strf("[%g]", lua_tonumber(L, -2));
        else k = strf("[%s]", luaL_typename(L, -2));
        o[k] = valueJson(L, -1, depth - 1);
        lua_pop(L, 1);
      }
      return o;
    }
    case LUA_TFUNCTION: {
      lua_Debug ar;
      lua_pushvalue(L, idx);
      std::string s = "function";
      if (lua_getinfo(L, -1, "sn", &ar)) s = strf("function %s (%s:%d)", ar.name ? ar.name : "", ar.short_src, ar.linedefined);
      lua_pop(L, 1);
      return s;
    }
    default: {   // vectors, userdata (Entity, quat...): their own text
      size_t n = 0;
      const char* s = luaL_tolstring(L, idx, &n);
      std::string v = s ? std::string(s, n) : luaL_typename(L, idx);
      lua_pop(L, 1);
      return v;
    }
  }
}

void snapshot(lua_State* L) {
  D& d = G();
  d.frames.clear();
  lua_Debug ar;
  for (int level = 0; level < 32 && lua_getinfo(L, level, "sln", &ar); level++) {
    if (ar.currentline <= 0) continue;   // C functions (the error handler, the API)
    Frame f;
    f.file = fileOfSource(ar.source);
    f.line = ar.currentline;
    f.func = ar.name ? ar.name : (ar.what && !strcmp(ar.what, "main") ? "(file)" : "(function)");
    f.what = ar.what ? ar.what : "";
    for (int n = 1; n < 200; n++) {
      const char* name = lua_getlocal(L, level, n);
      if (!name) break;
      if (name[0] != '(') f.locals.push_back({{"name", name}, {"value", valueJson(L, -1, 3)}});
      lua_pop(L, 1);
    }
    if (lua_getinfo(L, level, "f", &ar)) {   // pushes the function: its upvalues
      for (int n = 1; n < 100; n++) {
        const char* name = lua_getupvalue(L, -1, n);
        if (!name) break;
        if (name[0]) f.upvalues.push_back({{"name", name}, {"value", valueJson(L, -1, 2)}});
        lua_pop(L, 1);
      }
      lua_pop(L, 1);
    }
    d.frames.push_back(std::move(f));
  }
  d.sel = 0;
}

json stateJson() {
  D& d = G();
  json j{{"paused", d.paused}, {"pauses", d.pauses}, {"breakOnError", d.breakOnError}};
  json bs = json::array();
  for (auto& b : d.breaks) bs.push_back({{"file", b.file}, {"line", b.line}, {"actual", b.actual}, {"enabled", b.enabled}, {"hits", b.hits}});
  j["breakpoints"] = bs;
  if (d.paused) {
    j["reason"] = d.reason;
    json st = json::array();
    for (auto& f : d.frames) st.push_back({{"file", f.file}, {"line", f.line}, {"function", f.func}});
    j["stack"] = st;
    if (!d.frames.empty()) {
      const Frame& f = d.frames[std::clamp(d.sel, 0, (int)d.frames.size() - 1)];
      j["file"] = d.frames[0].file;
      j["line"] = d.frames[0].line;
      if (int n = vgraph::nodeAtLine(d.frames[0].file, d.frames[0].line))   // a visual script: which node
        j["vgraphNode"] = {{"id", n}, {"title", vgraph::nodeTitle(d.frames[0].file, n)}};
      j["frame"] = d.sel;
      json loc = json::object(), up = json::object();
      for (auto& l : f.locals) loc[l["name"].get<std::string>()] = l["value"];
      for (auto& u : f.upvalues) up[u["name"].get<std::string>()] = u["value"];
      j["locals"] = loc;
      j["upvalues"] = up;
    }
  }
  return j;
}

const std::vector<std::string>& sourceOf(const std::string& file) {
  D& d = G();
  auto it = d.sources.find(file);
  if (it != d.sources.end()) return it->second;
  std::vector<std::string> lines;
  std::string text, abs = paths::projectFile(file);
  if (!readFile(abs, text)) readFile(paths::root() + "/" + file, text);
  size_t p = 0;
  while (p <= text.size()) {
    size_t e = text.find('\n', p);
    if (e == std::string::npos) e = text.size();
    lines.push_back(text.substr(p, e - p));
    p = e + 1;
  }
  return d.sources[file] = lines;
}

// ---- the UI: values, the source view with its gutter, the paused window --------------------------------------------
void valueTree(const std::string& name, const json& v) {
  if (v.is_object()) {
    bool open = ImGui::TreeNodeEx(name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth, "%s  {%d}", name.c_str(), (int)v.size());
    if (open) {
      for (auto& [k, x] : v.items()) valueTree(k, x);
      ImGui::TreePop();
    }
    return;
  }
  std::string s = v.is_string() ? "\"" + v.get<std::string>() + "\"" : v.is_null() ? "nil" : v.dump();
  if (v.is_string() && (s.rfind("\"function", 0) == 0 || s == "\"{...}\"")) s = v.get<std::string>();
  ImGui::TreeNodeEx(name.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth, "%s = %s", name.c_str(), s.c_str());
}

void sourceView(const std::string& file, int current, float height) {
  const auto& lines = sourceOf(file);
  D& d = G();
  ImGui::BeginChild(("src_" + file).c_str(), ImVec2(-1, height), ImGuiChildFlags_Borders);
  ImGui::PushFont(engine().monoFont);
  float lh = ImGui::GetTextLineHeightWithSpacing();
  static std::string lastScrolled;
  static int lastLine = -1;
  if (current > 0 && (lastScrolled != file || lastLine != current)) {
    ImGui::SetScrollY(std::max(0.0f, (current - 8) * lh));
    lastScrolled = file, lastLine = current;
  }
  ImGuiListClipper clip;
  clip.Begin((int)lines.size(), lh);
  while (clip.Step())
    for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
      int ln = i + 1;
      bool bp = false, on = false;
      for (auto& b : d.breaks)
        if (b.file == file && (b.actual ? b.actual : b.line) == ln) bp = true, on = b.enabled;
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImDrawList* dl = ImGui::GetWindowDrawList();
      if (ln == current) dl->AddRectFilled(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + lh), IM_COL32(120, 100, 20, 140));
      ImGui::PushID(ln);
      if (ImGui::InvisibleButton("gutter", ImVec2(18, lh))) toggle(file, ln);   // click the gutter: a breakpoint
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Line %d: click to %s a breakpoint", ln, bp ? "remove" : "set");
      ImGui::PopID();
      if (bp) dl->AddCircleFilled(ImVec2(p.x + 9, p.y + lh * 0.5f), lh * 0.3f, on ? IM_COL32(230, 60, 50, 255) : IM_COL32(140, 90, 90, 200));
      if (ln == current) dl->AddTriangleFilled(ImVec2(p.x + 3, p.y + 3), ImVec2(p.x + 3, p.y + lh - 3), ImVec2(p.x + 15, p.y + lh * 0.5f), IM_COL32(255, 210, 60, 255));
      ImGui::SameLine();
      ImGui::TextDisabled("%4d", ln);
      ImGui::SameLine();
      ImGui::TextUnformatted(lines[i].c_str());
    }
  ImGui::PopFont();
  ImGui::EndChild();
}

// how deep in Lua code L is (Lua frames only: the hooks' own frames differ between a break and a step)
int luaDepth(lua_State* L) {
  lua_Debug ar;
  int n = 0;
  for (int level = 0; level < 200 && lua_getinfo(L, level, "l", &ar); level++)
    if (ar.currentline > 0) n++;
  return n;
}

void resumeWith(Step s) {
  D& d = G();
  d.step = s;
  d.resume = true;
}

bool pausedUi() {   // one frame of the paused window; false: run on
  D& d = G();
  Engine& en = engine();
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->Pos);
  ImGui::SetNextWindowSize(vp->Size);
  ImGui::Begin("Script debugger##paused", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
  const Frame* top = d.frames.empty() ? nullptr : &d.frames[0];
  ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Paused (%s)", d.reason.c_str());
  ImGui::SameLine();
  if (top) ImGui::Text("at %s:%d in %s", top->file.c_str(), top->line, top->func.c_str());
  if (top)
    if (int n = vgraph::nodeAtLine(top->file, top->line)) {   // a visual script's generated Luau: the node it is at
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.55f, 0.82f, 1, 1), "  visual script node: %s (#%d)", vgraph::nodeTitle(top->file, n).c_str(), n);
    }
  bool shift = ImGui::GetIO().KeyShift;
  if (ImGui::Button("Continue (F5)") || ImGui::IsKeyPressed(ImGuiKey_F5)) resumeWith(Step::None);
  ImGui::SameLine();
  if (ImGui::Button("Step over (F10)") || ImGui::IsKeyPressed(ImGuiKey_F10)) resumeWith(Step::Over);
  ImGui::SameLine();
  if (ImGui::Button("Step into (F11)") || (ImGui::IsKeyPressed(ImGuiKey_F11) && !shift)) resumeWith(Step::Into);
  ImGui::SameLine();
  if (ImGui::Button("Step out (Shift+F11)") || (ImGui::IsKeyPressed(ImGuiKey_F11) && shift)) resumeWith(Step::Out);
  ImGui::SameLine();
  if (en.playing() && ImGui::Button("Stop playing")) {
    d.stopAfter = true;
    resumeWith(Step::None);
  }
  ImGui::SameLine();
  ImGui::TextDisabled("  The game is paused while a script is held here.");
  ImGui::Separator();
  float left = std::max(320.0f, vp->Size.x * 0.34f);
  ImGui::BeginChild("left", ImVec2(left, 0));
  ImGui::SeparatorText("Call stack");
  for (int i = 0; i < (int)d.frames.size(); i++) {
    auto& f = d.frames[i];
    if (ImGui::Selectable(strf("%s  %s:%d##%d", f.func.c_str(), f.file.c_str(), f.line, i).c_str(), d.sel == i)) d.sel = i;
  }
  if (!d.frames.empty()) {
    const Frame& f = d.frames[std::clamp(d.sel, 0, (int)d.frames.size() - 1)];
    ImGui::SeparatorText("Locals");
    if (f.locals.empty()) ImGui::TextDisabled("(none)");
    for (auto& l : f.locals) valueTree(l["name"].get<std::string>(), l["value"]);
    if (!f.upvalues.empty()) {
      ImGui::SeparatorText("Upvalues");
      for (auto& u : f.upvalues) valueTree(u["name"].get<std::string>(), u["value"]);
    }
  }
  // the world as it was when it stopped
  const ViewTarget& vt = en.playing() && !en.players.empty() ? en.players[0].view : en.editorView;
  if (vt.outTex && vt.size.x > 0) {
    ImGui::SeparatorText("The view");
    float w = ImGui::GetContentRegionAvail().x, h = w * vt.size.y / (float)vt.size.x;
    ImGui::Image((ImTextureID)(intptr_t)vt.outTex, ImVec2(w, h), ImVec2(0, 1), ImVec2(1, 0));
  }
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("right", ImVec2(0, 0));
  if (!d.frames.empty()) {
    const Frame& f = d.frames[std::clamp(d.sel, 0, (int)d.frames.size() - 1)];
    ImGui::Text("%s", f.file.c_str());
    sourceView(f.file, f.line, -1);
  }
  ImGui::EndChild();
  ImGui::End();
  return !d.resume;
}

// step breakpoints: every line of these files' loaded code; cleared, the person's own come back
void setTemps(const std::vector<std::string>& files) {
  D& d = G();
  VM& V = vm();
  for (auto& file : files) {
    auto it = V.files.find(file);
    if (it == V.files.end() || it->second->chunk == LUA_NOREF) continue;
    int n = (int)sourceOf(file).size();
    lua_getref(V.L, it->second->chunk);
    for (int l = 1; l <= n; l++) lua_breakpoint(V.L, -1, l, 1);
    lua_pop(V.L, 1);
    d.tempFiles.push_back(file);
  }
}
void clearTemps() {
  D& d = G();
  VM& V = vm();
  for (auto& file : d.tempFiles) {
    auto it = V.files.find(file);
    if (it == V.files.end() || it->second->chunk == LUA_NOREF) continue;
    int n = (int)sourceOf(file).size();
    lua_getref(V.L, it->second->chunk);
    for (int l = 1; l <= n; l++) lua_breakpoint(V.L, -1, l, 0);
    applyFile(V.L, -1, file, false);
    lua_pop(V.L, 1);
  }
  d.tempFiles.clear();
}
bool userBreakAt(const std::string& file, int line) {
  for (auto& b : G().breaks)
    if (b.enabled && b.file == file && (b.actual ? b.actual : b.line) == line) return true;
  return false;
}

// hold the script here (L, at its current line) until the person or an agent lets it go
void pauseHere(lua_State* L, const std::string& reason) {
  D& d = G();
  Engine& en = engine();
  if (d.paused || en.mode != Mode::Editor || !en.impl) return;
  ImGuiContext* g = ImGui::GetCurrentContext();
  if (!g || (g->WithinFrameScope && g->CurrentWindowStack.Size > 1)) {   // inside UI code: no frame can be ended here
    if (!d.warnedUi) KWARN("debugger: a breakpoint inside UI drawing code was skipped");
    d.warnedUi = true;
    return;
  }
  d.step = Step::None;
  snapshot(L);
  if (d.frames.empty()) return;
  if (reason == "breakpoint")
    for (auto& b : d.breaks)
      if (b.file == d.frames[0].file && (b.actual ? b.actual : b.line) == d.frames[0].line) b.hits++;
  d.paused = true;
  d.resume = false;
  d.reason = reason;
  d.pauses++;
  d.pausedAt = nowSeconds();
  KLOG("debugger: paused at %s:%d (%s)", d.frames[0].file.c_str(), d.frames[0].line, reason.c_str());
  setCommandGate([](const std::string& name) -> std::string {
    static const char* ok[] = {"help", "shot", "wait", "quit", "problems", "log", "ent.get", "ent.find", "editor.state", "script.list",
                               "script.errors", "stats", "twod.stats", "window.click", "window.key", "window.move", "window.text",
                               "vgraph.break", "vgraph.info", "vgraph.trace"};   // (visual scripts: breakpoints on nodes)
    if (name.rfind("debug.", 0) == 0) return "";
    for (const char* o : ok)
      if (name == o) return "";
    return "paused in the script debugger: debug.continue (or debug.step) first";
  });
  en.debugPauseLoop(pausedUi);
  setCommandGate(nullptr);
  d.paused = false;
  VM& V = vm();
  V.deadline += nowSeconds() - d.pausedAt;   // the time held here is not the script's
  d.sources.clear();
  if (d.step != Step::None) {   // temporary breakpoints where it can go next: over/out the files on the stack, into every file
    d.stepL = L;
    d.stepDepth = luaDepth(L);
    d.stepLine = d.frames.empty() ? 0 : d.frames[0].line;
    std::vector<std::string> files;
    if (d.step == Step::Into) {
      for (auto& [k, f] : V.files)
        if (f->chunk != LUA_NOREF) files.push_back(k);
    } else
      for (auto& f : d.frames)
        if (std::find(files.begin(), files.end(), f.file) == files.end()) files.push_back(f.file);
    setTemps(files);
  }
}

// a BREAK: the person's breakpoint, or a step's temporary one (which stops only where the step should end)
void onBreak(lua_State* L, lua_Debug*) {
  D& d = G();
  if (d.paused) return;
  lua_Debug ar;
  int line = 0;
  std::string file;
  for (int level = 0; level < 8 && lua_getinfo(L, level, "sl", &ar); level++)
    if (ar.currentline > 0) {
      line = ar.currentline;
      file = fileOfSource(ar.source);
      break;
    }
  bool user = userBreakAt(file, line);
  if (d.step == Step::None) {
    if (user) pauseHere(L, "breakpoint");
    return;
  }
  int depth = luaDepth(L);
  bool sameThread = L == d.stepL;
  bool stop = user;
  switch (d.step) {
    case Step::Pause: stop = true; break;
    case Step::Into: stop = stop || !sameThread || line != d.stepLine || depth != d.stepDepth; break;
    case Step::Over: stop = stop || !sameThread || depth < d.stepDepth || (depth == d.stepDepth && line != d.stepLine); break;
    case Step::Out: stop = stop || !sameThread || depth < d.stepDepth; break;
    default: break;
  }
  if (!stop) return;
  Step was = d.step;
  clearTemps();
  pauseHere(L, user ? "breakpoint" : was == Step::Pause ? "pause" : "step");
}
}  // namespace

bool paused() { return G().paused; }

bool debugBuild(const std::string& file) {
  if (engine().mode != Mode::Editor) return false;
  loadBreaks();
  for (auto& b : G().breaks)
    if (b.file == file) return true;
  return false;
}

void onLoad(lua_State* T, ScriptFile& f) {
  loadBreaks();
  VM& V = vm();
  if (f.chunk != LUA_NOREF) lua_unref(V.L, f.chunk);
  lua_pushvalue(T, -1);
  f.chunk = lua_ref(T, -1);
  lua_pop(T, 1);
  applyFile(T, -1, f.path, false);
  G().sources.erase(f.path);
}

// the error handler (script.cpp): break where the error was raised
void onError(lua_State* L, const std::string& msg) {
  D& d = G();
  if (!d.breakOnError || d.paused) return;
  pauseHere(L, "error: " + msg.substr(0, msg.find('\n')));
}

void init(lua_State* L) {
  lua_callbacks(L)->debugbreak = onBreak;
  G().tempFiles.clear();   // (a new VM: no step in flight)
  G().step = Step::None;
  static bool once = false;
  if (once) return;
  once = true;
  auto fileArg = [](std::string f) {   // a path as scripts name it
    if (f.rfind(paths::project() + "/", 0) == 0) f = f.substr(paths::project().size() + 1);
    if (f.find('/') == std::string::npos) f = "scripts/" + f + (f.ends_with(".lua") || f.ends_with(".luau") ? "" : ".lua");
    return f;
  };
  registerCommand("debug.break", "debug.break <file> <line> [off]: a breakpoint in a script (scripts/x.lua or x), or remove it", [fileArg](auto& a) {
    if (a.size() < 3) return json{{"error", "debug.break <file> <line> [off]"}};
    std::string f = fileArg(a[1]);
    bool on = toggle(f, std::atoi(a[2].c_str()), a.size() > 3 && a[3] == "off" ? 0 : 1);
    int actual = 0;
    for (auto& b : G().breaks)
      if (b.file == f && b.line == std::atoi(a[2].c_str())) actual = b.actual;
    return json{{"file", f}, {"line", std::atoi(a[2].c_str())}, {"set", on}, {"actual", actual}};
  });
  registerCommand("debug.breaks", "debug.breaks [clear]: the breakpoints (clear: remove them all)", [](auto& a) {
    loadBreaks();
    if (a.size() > 1 && a[1] == "clear") {
      auto bs = G().breaks;
      for (auto& b : bs) toggle(b.file, b.line, 0);
    }
    return stateJson()["breakpoints"];
  });
  registerCommand("debug.state", "debug.state: paused?, where, why, the call stack and the selected frame's locals / upvalues", [](auto&) {
    loadBreaks();
    return stateJson();
  });
  registerCommand("debug.continue", "debug.continue: let the held script run on", [](auto&) {
    if (!G().paused) return json{{"error", "not paused"}};
    resumeWith(Step::None);
    return json{{"continued", true}};
  });
  registerCommand("debug.step", "debug.step [over|into|out]: run to the next line (over: not into calls; out: back to the caller)", [](auto& a) {
    if (!G().paused) return json{{"error", "not paused"}};
    std::string k = a.size() > 1 ? a[1] : "over";
    resumeWith(k == "into" ? Step::Into : k == "out" ? Step::Out : Step::Over);
    return json{{"step", k}};
  });
  registerCommand("debug.pause", "debug.pause: stop at the next line of script that runs", [](auto&) {
    D& d = G();
    if (d.paused) return json{{"error", "already paused"}};
    clearTemps();
    d.step = Step::Pause;
    d.stepL = nullptr;
    std::vector<std::string> files;
    for (auto& [k, f] : vm().files)
      if (f->chunk != LUA_NOREF) files.push_back(k);
    setTemps(files);
    return json{{"pausing", true}, {"files", files.size()}};
  });
  registerCommand("debug.frame", "debug.frame <n>: show that call stack frame's locals (0: where it stopped)", [](auto& a) {
    D& d = G();
    if (!d.paused) return json{{"error", "not paused"}};
    d.sel = std::clamp(a.size() > 1 ? std::atoi(a[1].c_str()) : 0, 0, std::max(0, (int)d.frames.size() - 1));
    return stateJson();
  });
  registerCommand("debug.onerror", "debug.onerror [on|off]: stop where a script error is raised", [](auto& a) {
    loadBreaks();
    D& d = G();
    if (a.size() > 1) d.breakOnError = a[1] == "on" || a[1] == "1";
    saveBreaks();
    return json{{"breakOnError", d.breakOnError}};
  });
  // the panel: breakpoints, break on errors, a source view to set them in
  editorAddPanel(
      "Debugger",
      [] {
        loadBreaks();
        D& d = G();
        if (ImGui::Checkbox("Break on errors", &d.breakOnError)) saveBreaks();
        ImGui::SameLine();
        if (ImGui::SmallButton("Pause at the next line")) runCommand("debug.pause");
        ImGui::SameLine();
        ImGui::TextDisabled("F9 in the Code panel: a breakpoint at the cursor");
        ImGui::SeparatorText("Breakpoints");
        if (d.breaks.empty()) ImGui::TextDisabled("none: click a line number below, or F9 in the Code panel");
        for (size_t i = 0; i < d.breaks.size(); i++) {
          auto& b = d.breaks[i];
          ImGui::PushID((int)i);
          if (ImGui::Checkbox("##on", &b.enabled)) {
            reapply(b.file);
            saveBreaks();
          }
          ImGui::SameLine();
          if (ImGui::Selectable(strf("%s:%d%s", b.file.c_str(), b.line, b.actual && b.actual != b.line ? strf(" (line %d)", b.actual).c_str() : "").c_str(), d.viewFile == b.file, 0,
                                ImVec2(ImGui::GetContentRegionAvail().x - 70, 0)))
            d.viewFile = b.file;
          ImGui::SameLine();
          ImGui::TextDisabled("%llu hit%s", (unsigned long long)b.hits, b.hits == 1 ? "" : "s");
          ImGui::SameLine();
          bool del = ImGui::SmallButton("x");
          ImGui::PopID();
          if (del) {
            toggle(b.file, b.line, 0);
            break;
          }
        }
        ImGui::SeparatorText("Source");
        VM& V = vm();
        if (ImGui::BeginCombo("script", d.viewFile.empty() ? "(pick a script)" : d.viewFile.c_str())) {
          std::vector<std::string> names;
          for (auto& [k, f] : V.files) names.push_back(k);
          for (auto& f : listDir(paths::projectFile("scripts")))
            if ((f.ends_with(".lua") || f.ends_with(".luau")) && !V.files.count("scripts/" + f)) names.push_back("scripts/" + f);
          std::sort(names.begin(), names.end());
          for (auto& n : names)
            if (ImGui::Selectable(n.c_str(), n == d.viewFile)) {
              d.viewFile = n;
              d.sources.erase(n);
            }
          ImGui::EndCombo();
        }
        if (!d.viewFile.empty()) sourceView(d.viewFile, 0, -1);
      },
      "Content");
  // "Stop playing" from the paused window: once the script has run on (never from inside it)
  engine().addUpdateHook([](double) {
    D& d = G();
    if (d.stopAfter && !d.paused) {
      d.stopAfter = false;
      if (engine().playing()) engine().stop();
    }
  });
  // F9 in the Code panel: a breakpoint on the cursor's line of a script
  engine().addUpdateHook([](double) {
    if (engine().mode != Mode::Editor || !ImGui::GetCurrentContext() || !ImGui::IsKeyPressed(ImGuiKey_F9, false)) return;
    std::string path;
    int line = codeCursorLine(path);
    if (line <= 0 || !(path.ends_with(".lua") || path.ends_with(".luau"))) return;
    std::string f = path.rfind(paths::project() + "/", 0) == 0 ? path.substr(paths::project().size() + 1) : path;
    bool on = toggle(f, line);
    editorToast(strf("Breakpoint %s %s:%d", on ? "set at" : "removed from", f.c_str(), line), on ? 1 : 0);
  });
}

}  // namespace kosmos::lua::dbg
