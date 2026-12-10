// editor_problems.cpp: the Problems panel, and the Restore prompt after a crash (crash.h has the handler).
// Problems are gathered from:
//  - the log: compiler output of the game module (file:line:col), shader compile logs, Luau errors (file:line), JSON
//    parse errors (line, column), models and textures that failed, unknown components, and behaviours that threw
//    (crash.h switches them off);
//  - a scan of the scene, once a second: Script behaviours that do not exist, and files that fields name but are
//    missing.
// Clicking a problem opens its file at the line in the Code panel, or selects its entity. Commands: problems,
// problems.clear, crash.restore, crash.test.
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <csignal>
#include <ctime>
#include <filesystem>

#include "crash.h"
#include "editor_internal.h"
#include "materials.h"

namespace kosmos {

namespace {
struct Problem {
  int severity = 2;          // 0 note, 1 warning, 2 error
  std::string source;        // build, shader, lua, json, asset, scene, behaviour, log
  std::string file;          // absolute path (empty: none)
  int line = 0, col = 0;
  std::string message;
  u32 entity = 0;
  double time = 0;
  int count = 1;
  std::string key;           // the same problem again only counts up
};
std::vector<Problem> g_logProblems;     // from the log (kept until cleared or fixed)
std::vector<Problem> g_scanProblems;    // from the scene scan (rebuilt every scan)
u64 g_logId = 0;
double g_lastScan = -10;
std::string g_lastShaderLog;
bool g_filter[3] = {true, true, true};
std::string g_search;
int g_sourceFilter = 0;                 // 0 all
const char* kSources[] = {"all", "build", "shader", "lua", "json", "asset", "scene", "behaviour", "log"};
json g_crash;                           // a crash session waiting for an answer
bool g_crashAsk = false;

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '\r')) s.pop_back();
  size_t a = s.find_first_not_of(' ');
  return a == std::string::npos ? "" : s.substr(a);
}
std::string resolvePath(const std::string& f) {   // a path from a message -> an existing absolute file (else as given)
  if (f.empty()) return f;
  if (isAbsPath(f) && fileExists(f)) return f;   // (platform)
  for (std::string c : {paths::projectFile(f), paths::root() + "/" + f, paths::data(f), paths::shader(f), paths::exeDir() + "/../" + f})
    if (fileExists(c)) {
      std::error_code ec;
      std::string w = std::filesystem::weakly_canonical(c, ec).string();
      return ec ? c : w;
    }
  return f;
}
// "<path>:<line>[:<col>][:] rest" anywhere in s (the path has an extension and no spaces)
bool parseFileLine(const std::string& s, std::string& file, int& line, int& col, std::string& rest) {
  for (size_t i = 0; i + 2 < s.size(); i++) {
    if (s[i] != ':' || !std::isdigit((unsigned char)s[i + 1])) continue;
    size_t b = i;
    while (b > 0 && s[b - 1] != ' ' && s[b - 1] != '\'' && s[b - 1] != '"' && s[b - 1] != '(') b--;
    std::string f = s.substr(b, i - b);
    if (f.find('.') == std::string::npos || f.size() < 3) continue;
    size_t j = i + 1;
    int ln = 0;
    while (j < s.size() && std::isdigit((unsigned char)s[j])) ln = ln * 10 + (s[j++] - '0');
    int cl = 0;
    if (j + 1 < s.size() && s[j] == ':' && std::isdigit((unsigned char)s[j + 1])) {
      j++;
      while (j < s.size() && std::isdigit((unsigned char)s[j])) cl = cl * 10 + (s[j++] - '0');
    }
    if (j < s.size() && s[j] == ':') j++;
    file = f;
    line = ln;
    col = cl;
    rest = trim(s.substr(j));
    return true;
  }
  return false;
}
void add(std::vector<Problem>& list, Problem p) {
  if (p.key.empty()) p.key = p.source + "|" + p.file + "|" + std::to_string(p.line) + "|" + p.message;
  p.time = engine().time;
  for (auto& q : list)
    if (q.key == p.key) {
      q.count++;
      q.time = p.time;
      return;
    }
  list.push_back(std::move(p));
  if (list.size() > 400) list.erase(list.begin());
}
void dropSource(const std::string& src) {
  std::erase_if(g_logProblems, [&](const Problem& p) { return p.source == src; });
}

// one log line -> a problem (or none)
void harvest(const LogLine& l) {
  const std::string& t = l.text;
  if (t.rfind("building the game module", 0) == 0) {   // a new build: its old messages go
    dropSource("build");
    return;
  }
  if (t.rfind("build OK", 0) == 0) {
    std::erase_if(g_logProblems, [](const Problem& p) { return p.source == "build" && p.severity == 2; });
    return;
  }
  if (t.rfind("shaders: ", 0) == 0 || t.find(" reloaded") != std::string::npos) return;
  Problem p;
  p.severity = l.level == LogLevel::Error ? 2 : l.level == LogLevel::Warn ? 1 : 0;
  std::string file, rest;
  int line = 0, col = 0;
  if (t.rfind("build: ", 0) == 0) {
    std::string m = t.substr(7);
    p.source = "build";
    if (parseFileLine(m, file, line, col, rest)) {
      p.file = resolvePath(file);
      p.line = line;
      p.col = col;
      for (const char* tag : {"fatal error: ", "error: ", "warning: "})
        if (rest.rfind(tag, 0) == 0) rest = rest.substr(strlen(tag));
      p.message = rest;
    } else p.message = m;
    add(g_logProblems, p);
    return;
  }
  if (t.rfind("[lua] types ok: ", 0) == 0) {   // (polishC) a script checked clean: its old type warnings go
    std::string f = resolvePath(trim(t.substr(16)));
    std::erase_if(g_logProblems, [&](const Problem& q) { return q.source == "lua" && q.file == f && q.message.rfind("type: ", 0) == 0; });
    return;
  }
  if (t.rfind("[lua] ", 0) == 0 && l.level == LogLevel::Info) return;   // (notes: autoloads started, types ok...)
  if (t.rfind("[lua] ", 0) == 0) {
    std::string first = t.substr(6, t.find('\n') == std::string::npos ? std::string::npos : t.find('\n') - 6);
    p.source = "lua";
    p.severity = first.find(": type: ") != std::string::npos ? 1 : 2;   // type errors: warnings (the script still runs)
    if (parseFileLine(first, file, line, col, rest) && (file.ends_with(".lua") || file.ends_with(".luau"))) {
      p.file = resolvePath(file);
      p.line = line;
      p.message = rest;
    } else p.message = first;
    add(g_logProblems, p);
    return;
  }
  if (t.rfind("JSON ", 0) == 0) {   // core.cpp loadJson: "JSON <path>: ... parse error at line N, column M: ..."
    size_t c = t.find(": ", 5);
    p.source = "json";
    p.severity = 2;
    p.file = c == std::string::npos ? "" : t.substr(5, c - 5);
    size_t at = t.find("line ");
    if (at != std::string::npos) {
      p.line = atoi(t.c_str() + at + 5);
      size_t cc = t.find("column ", at);
      if (cc != std::string::npos) p.col = atoi(t.c_str() + cc + 7);
    }
    size_t m = t.find(": ", t.find("column") == std::string::npos ? c + 2 : t.find("column"));
    p.message = m == std::string::npos ? t : t.substr(m + 2);
    add(g_logProblems, p);
    return;
  }
  if (t.rfind("shader ", 0) == 0) return;   // (the shader log is read whole, below)
  if (t.rfind("model ", 0) == 0 || t.rfind("texture ", 0) == 0) {
    p.source = "asset";
    size_t c = t.find(": ", 6);
    std::string f = t.substr(t.find(' ') + 1, c == std::string::npos ? std::string::npos : c - t.find(' ') - 1);
    p.file = resolvePath(f);
    p.message = t;
    add(g_logProblems, p);
    return;
  }
  if (t.rfind("scene: unknown component", 0) == 0) {
    p.source = "scene";
    p.severity = 1;
    p.message = t.substr(7) + " (is the game module that defines it built and loaded?)";
    add(g_logProblems, p);
    return;
  }
  if (t.rfind("behaviour '", 0) == 0 && t.find(" threw: ") != std::string::npos) return;   // crash::failures() lists them
  if (l.level == LogLevel::Error) {
    p.source = "log";
    p.message = t.size() > 400 ? t.substr(0, 400) + "..." : t;
    if (parseFileLine(t, file, line, col, rest) && fileExists(resolvePath(file))) p.file = resolvePath(file), p.line = line, p.col = col;
    add(g_logProblems, p);
  }
}

// the renderer's compile log: "shader <name> (STAGE):\n<driver lines>" (Mesa "0:LINE(COL): error: ..", NVIDIA "0(LINE) : error ..")
void readShaderLog() {
  const std::string log = renderer().shaderLog() + matassets::log();   // (+ material assets' surface shaders)
  if (log == g_lastShaderLog) return;
  g_lastShaderLog = log;
  dropSource("shader");
  std::string shader, line;
  size_t p = 0;
  while (p <= log.size()) {
    size_t e = log.find('\n', p);
    if (e == std::string::npos) e = log.size();
    line = log.substr(p, e - p);
    p = e + 1;
    if (line.rfind("shader ", 0) == 0) {
      shader = line.substr(7, line.find_first_of(" :(", 7) - 7);
      if (line.find("cannot read") != std::string::npos) add(g_logProblems, Problem{2, "shader", resolvePath("shaders/" + shader + ".glsl"), 0, 0, line, 0, 0, 1, ""});
      continue;
    }
    if (trim(line).empty() || shader.empty()) continue;
    Problem q;
    q.source = "shader";
    q.severity = line.find("warning") != std::string::npos ? 1 : 2;
    q.file = resolvePath("shaders/" + shader + ".glsl");
    // the renderer maps the driver's lines to files (#line through includes): "shaders/common.glsl:12:5: error: .."
    size_t g = line.find(".glsl:");
    int ln = 0, col = 0, off = 0;
    if (g != std::string::npos && sscanf(line.c_str() + g + 6, "%d:%d: %n", &ln, &col, &off) >= 2) {
      q.file = resolvePath(line.substr(0, g + 5));
      q.line = ln;
      q.col = col;
      q.message = trim(line.substr(g + 6 + off));
      if (line.substr(0, g + 5).find("/" + shader + ".glsl") == std::string::npos) q.message += "  (compiling " + shader + ")";
    } else {
      size_t a = line.find("0:"), b = line.find("0(");
      if (a == 0 || b == 0) q.line = atoi(line.c_str() + 2);
      q.message = trim(line);
    }
    add(g_logProblems, q);
    if (p >= log.size()) break;
  }
}

bool looksLikeFile(const std::string& v) {
  if (v.empty() || v.size() > 300 || v.find(':') != std::string::npos || v.find(' ') != std::string::npos) return false;
  static const char* exts[] = {".glb", ".gltf", ".png", ".jpg", ".jpeg", ".ogg", ".wav", ".mp3", ".flac", ".lua", ".luau", ".rml",
                               ".vox", ".animgraph.json", ".prefab.json", ".tileset.json", ".ttf", ".hdr", ".ktx2"};
  for (auto x : exts)
    if (v.ends_with(x)) return true;
  return false;
}
bool fileFound(const std::string& v) {
  if (isAbsPath(v)) return fileExists(v);   // (platform)
  return fileExists(paths::projectFile(v)) || fileExists(paths::root() + "/" + v) || fileExists(paths::data(v)) || fileExists(paths::asset(v));
}

void scanScene() {
  g_scanProblems.clear();
  Scene& sc = engine().scene;
  for (auto& [id, e] : sc.entities()) {
    for (auto& c : e->comps) {
      if (Script* s = dynamic_cast<Script*>(c.get())) {
        if (s->behaviour.empty()) continue;
        if (!findBehaviour(s->behaviour)) {
          Problem p;
          p.severity = 1;
          p.source = "scene";
          p.entity = id;
          bool lua = s->behaviour.rfind("lua:", 0) == 0;
          if (lua) {
            p.message = strf("'%s': the script %s is missing", e->name.c_str(), s->behaviour.substr(4).c_str());
            p.source = "asset";
          } else
            p.message = strf("'%s' uses the behaviour '%s', which nothing registers (build the game code with F7, or pick another)",
                             e->name.c_str(), s->behaviour.c_str());
          add(g_scanProblems, p);
        }
        continue;
      }
      const ComponentType* t = componentType(c->typeName());
      if (!t) continue;
      for (auto& f : t->fields) {
        if (f.type != FieldType::String) continue;
        const std::string& v = *(const std::string*)f.ptr(c.get());
        if (!looksLikeFile(v) || fileFound(v)) continue;
        Problem p;
        p.severity = 1;
        p.source = "asset";
        p.entity = id;
        p.message = strf("'%s' %s.%s: file not found: %s", e->name.c_str(), c->typeName(), f.name.c_str(), v.c_str());
        add(g_scanProblems, p);
      }
    }
  }
  for (auto& f : crash::failures()) {
    Problem p;
    p.severity = 2;
    p.source = "behaviour";
    p.entity = f.entity;
    p.message = strf("behaviour '%s' threw in %s on '%s': %s. Switched off for this entity until the next Play.", f.behaviour.c_str(),
                     f.callback.c_str(), f.entityName.c_str(), f.message.c_str());
    add(g_scanProblems, p);
  }
}

std::vector<const Problem*> visible() {
  std::vector<const Problem*> v;
  for (auto* list : {&g_scanProblems, &g_logProblems})
    for (auto& p : *list) {
      if (!g_filter[std::clamp(p.severity, 0, 2)]) continue;
      if (g_sourceFilter > 0 && p.source != kSources[g_sourceFilter]) continue;
      if (!g_search.empty() && fuzzyScore(g_search, p.message + " " + p.file) < 0) continue;
      v.push_back(&p);
    }
  std::stable_sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->severity != b->severity ? a->severity > b->severity : a->time > b->time; });
  return v;
}

std::string relName(const std::string& f) {
  if (f.rfind(paths::project() + "/", 0) == 0 && !paths::project().empty()) return f.substr(paths::project().size() + 1);
  if (f.rfind(paths::root() + "/", 0) == 0) return f.substr(paths::root().size() + 1);
  return f;
}

void openProblem(const Problem& p) {
  if (!p.file.empty() && fileExists(p.file)) openDocAt(p.file, p.line, p.col);
  if (p.entity && engine().scene.get(p.entity)) {
    selectOnly(p.entity);
    if (p.file.empty()) frameSelection();
  }
}

// ---- crash sessions -------------------------------------------------------------------------------------------------
json crashSession() {   // (from the signal handler: best effort)
  json j = engine().sessionJson();
  j["project"] = paths::projectName();
  j["tabs"] = scenesSessionJson();
  j["selection"] = E.selection;
  bool dirty = sceneDirty();
  for (auto& t : j["tabs"].value("tabs", json::array())) dirty |= t.value("dirty", false);
  j["dirty"] = dirty;
  return j;
}
void retireCrashSession() {
  std::string d = crash::crashDir();
  std::error_code ec;
  std::filesystem::rename(d + "session.json", d + strf("session-%lld.json.old", (long long)time(nullptr)), ec);
  g_crash = json();
  g_crashAsk = false;
}
bool restoreCrash() {
  if (!g_crash.is_object() || !g_crash.contains("scene")) return false;
  if (g_crash.value("project", "") != paths::projectName()) {
    std::string p = g_crash.value("project", "");
    toast("That work was in the project " + p + ": opening it (the editor restarts and asks again)", 0);
    engine().openProject(p);
    return true;
  }
  editorRestoreSession(g_crash);
  toast("Restored the scenes as they were before the crash", 1);
  retireCrashSession();
  return true;
}

void crashPrompt() {
  if (g_crashAsk) {
    ImGui::OpenPopup("Kosmos stopped unexpectedly");
    g_crashAsk = false;
  }
  ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_Appearing);
  if (!ImGui::BeginPopupModal("Kosmos stopped unexpectedly", nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
  const json& c = g_crash;
  ImGui::TextWrapped("Kosmos crashed last time%s. Your work from that moment was saved and can be put back.",
                     crash::relaunched() ? " and was started again" : "");
  ImGui::Spacing();
  if (c.contains("crashedAt")) {
    time_t t = (time_t)c.value("crashedAt", 0LL);
    char buf[64];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", localtime(&t));
    ImGui::TextDisabled("When: %s", buf);
  }
  ImGui::TextDisabled("Why: %s", c.value("signal", std::string("?")).c_str());
  if (c.contains("exception")) ImGui::TextWrapped("Exception: %s", c.value("exception", std::string()).c_str());
  std::string run = c.value("running", std::string());
  ImGui::TextWrapped("Running: %s", run.empty() ? "engine code (not a behaviour, script or game-module call)" : run.c_str());
  ImGui::Separator();
  ImGui::Text("Scenes that will come back:");
  json tabs = c.contains("tabs") ? c["tabs"].value("tabs", json::array()) : json::array();
  if (tabs.empty()) ImGui::BulletText("%s%s", c["scene"].value("name", std::string("Untitled")).c_str(), c.value("dirty", false) ? "  (unsaved changes)" : "");
  for (auto& t : tabs) ImGui::BulletText("%s%s", t.value("name", std::string("Untitled")).c_str(), t.value("dirty", false) ? "  (unsaved changes)" : "");
  if (c.value("project", "") != paths::projectName()) ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "It was in the project %s.", c.value("project", "").c_str());
  ImGui::Spacing();
  if (ImGui::Button("Restore my work", ImVec2(170, 34))) {
    restoreCrash();
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Open the crash report", ImVec2(170, 34))) openDoc(c.value("report", std::string()));
  ImGui::SameLine();
  if (ImGui::Button("Start fresh", ImVec2(120, 34))) {
    retireCrashSession();
    ImGui::CloseCurrentPopup();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep what is open now. The saved session stays in %s", crash::crashDir().c_str());
  ImGui::EndPopup();
}
}  // namespace

// ---- the panel ------------------------------------------------------------------------------------------------------
int problemCount(int severity) {
  int n = 0;
  for (auto* list : {&g_scanProblems, &g_logProblems})
    for (auto& p : *list) n += p.severity == severity;
  return n;
}

void problemsBadge() {   // in the Viewport's menu bar: "2 errors" (click: the Problems panel)
  int e = problemCount(2), w = problemCount(1);
  if (!e && !w) return;
  ImGui::PushStyleColor(ImGuiCol_Text, e ? ImVec4(1, 0.45f, 0.4f, 1) : ImVec4(1, 0.8f, 0.35f, 1));
  std::string s = e ? strf(" %d error%s ", e, e > 1 ? "s" : "") : strf(" %d warning%s ", w, w > 1 ? "s" : "");
  if (ImGui::SmallButton(s.c_str())) {
    E.showProblems = true;
    ImGui::SetWindowFocus("Problems");
  }
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%d error(s), %d warning(s): click for the Problems panel", e, w);
}

void panelProblems() {
  if (!E.showProblems) return;
  dockFirstTime("Problems", "Console");
  if (ImGui::Begin("Problems", &E.showProblems)) {
    int counts[3] = {problemCount(0), problemCount(1), problemCount(2)};
    const char* names[3] = {"Notes", "Warnings", "Errors"};
    static const ImVec4 cols[3] = {ImVec4(0.6f, 0.75f, 1, 1), ImVec4(1, 0.8f, 0.35f, 1), ImVec4(1, 0.45f, 0.4f, 1)};
    for (int s = 2; s >= 0; s--) {
      ImGui::PushStyleColor(ImGuiCol_Text, cols[s]);
      ImGui::Checkbox(strf("%s (%d)##sev%d", names[s], counts[s], s).c_str(), &g_filter[s]);
      ImGui::PopStyleColor();
      ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("##src", &g_sourceFilter, kSources, IM_ARRAYSIZE(kSources));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##psearch", "search", &g_search);
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
      g_logProblems.clear();
      g_lastShaderLog.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Forget the messages from the log (the scene is checked again every second)");
    if (!crash::failures().empty()) {
      ImGui::SameLine();
      if (ImGui::Button("Switch behaviours on")) crash::clearFailures();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Behaviours that threw an exception are off for their entity: run them again");
    }
    ImGui::Separator();
    auto v = visible();
    if (v.empty()) ImGui::TextDisabled(counts[0] + counts[1] + counts[2] ? "Nothing matches the filter." : "No problems. Build errors, shader, script and file problems show here.");
    if (ImGui::BeginTable("problems", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 64);
      ImGui::TableSetupColumn("Problem", ImGuiTableColumnFlags_WidthStretch, 4);
      ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthStretch, 1.4f);
      int i = 0;
      for (const Problem* p : v) {
        ImGui::PushID(i++);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(cols[p->severity], "%s", p->source.c_str());
        ImGui::TableNextColumn();
        ImGui::PushTextWrapPos(0);
        bool click = ImGui::Selectable("##row", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                       ImVec2(0, ImGui::CalcTextSize(p->message.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y));
        ImGui::SameLine(0, 0);
        ImGui::TextUnformatted(p->message.c_str());
        ImGui::PopTextWrapPos();
        if (p->count > 1) {
          ImGui::SameLine();
          ImGui::TextDisabled("x%d", p->count);
        }
        ImGui::TableNextColumn();
        if (!p->file.empty()) {
          std::string w = relName(p->file) + (p->line ? strf(":%d", p->line) : "");
          ImGui::TextColored(ImVec4(0.55f, 0.8f, 1, 1), "%s", w.c_str());
        } else if (p->entity) {
          Entity* e = engine().scene.get(p->entity);
          ImGui::TextColored(ImVec4(1, 0.8f, 0.45f, 1), "%s #%u", e ? e->name.c_str() : "(gone)", p->entity);
        }
        if (click) openProblem(*p);
        if (ImGui::BeginPopupContextItem("pctx")) {
          if (ImGui::MenuItem("Copy the message")) ImGui::SetClipboardText(p->message.c_str());
          if (!p->file.empty() && ImGui::MenuItem("Open the file")) openDocAt(p->file, p->line, p->col);
          if (p->entity && ImGui::MenuItem("Select the entity")) selectOnly(p->entity);
          if (p->source == "behaviour" && ImGui::MenuItem("Switch the behaviour on again")) crash::clearFailures(p->entity);
          ImGui::EndPopup();
        }
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
  }
  ImGui::End();
}

// ---- per frame ------------------------------------------------------------------------------------------------------
void problemsFrame() {
  for (auto& l : logSince(g_logId, 600)) {
    g_logId = l.id;
    harvest(l);
  }
  if (engine().time - g_lastScan > 1.0) {
    g_lastScan = engine().time;
    readShaderLog();
    scanScene();
  }
  static bool wasPlaying = false;   // a new Play: behaviours that threw get another chance
  if (engine().playing() && !wasPlaying) crash::clearFailures();
  wasPlaying = engine().playing();
  crashPrompt();
}

json problemsJson() {
  json r = json::array();
  for (auto* list : {&g_scanProblems, &g_logProblems})
    for (auto& p : *list)
      r.push_back({{"severity", p.severity == 2 ? "error" : p.severity == 1 ? "warning" : "note"}, {"source", p.source}, {"message", p.message},
                   {"file", p.file}, {"line", p.line}, {"col", p.col}, {"entity", p.entity}, {"count", p.count}});
  return r;
}

void problemsInit() {
  g_logId = 0;   // the start-up log counts too (a shader that failed while loading)
  crash::setSessionWriter(crashSession);
  if (loadJson(crash::crashDir() + "session.json", g_crash) && g_crash.is_object() && g_crash.contains("scene")) g_crashAsk = true;
  else g_crash = json();
  registerCommand("problems", "problems [errors|warnings] [source]: what the Problems panel lists (build, shader, lua, json, asset, scene, behaviour, log)", [](auto& a) {
    json all = problemsJson(), r = json::array();
    std::string sev = a.size() > 1 ? a[1] : "", src = a.size() > 2 ? a[2] : "";
    if (sev != "errors" && sev != "warnings" && !sev.empty()) src = sev, sev = "";
    for (auto& p : all) {
      if (sev == "errors" && p["severity"] != "error") continue;
      if (sev == "warnings" && p["severity"] != "warning") continue;
      if (!src.empty() && p["source"] != src) continue;
      r.push_back(p);
    }
    return json{{"errors", problemCount(2)}, {"warnings", problemCount(1)}, {"problems", r}};
  });
  registerCommand("problems.clear", "problems.clear: forget the log's problems (the scene scan runs again by itself)", [](auto&) {
    g_logProblems.clear();
    g_lastShaderLog.clear();
    return json("cleared");
  });
  registerCommand("problems.open", "problems.open <n>: open problem n (as `problems` lists them) like a click in the panel", [](auto& a) {
    if (a.size() < 2) return json{{"error", "problems.open <n>"}};
    size_t n = std::stoul(a[1]), i = 0;
    for (auto* list : {&g_scanProblems, &g_logProblems})
      for (auto& p : *list)
        if (i++ == n) {
          openProblem(p);
          return json{{"opened", p.file.empty() ? json(p.entity) : json(p.file)}, {"line", p.line}, {"_deferFrames", 2}};
        }
    return json{{"error", "no such problem"}};
  });
  registerCommand("crash.restore", "crash.restore [yes|no|show]: answer the Restore prompt after a crash (yes: restore the saved scenes)", [](auto& a) {
    std::string v = a.size() > 1 ? a[1] : "show";
    if (!g_crash.is_object()) return json{{"pending", false}};
    if (v == "yes") return json{{"restored", restoreCrash()}};
    if (v == "no") {
      retireCrashSession();
      return json{{"restored", false}};
    }
    json c = g_crash;
    c.erase("scene");
    if (c.contains("tabs")) c["tabs"].erase("tabs");
    return json{{"pending", true}, {"session", c}};
  });
  registerCommand("crash.test", "crash.test segv|abort|throw|behaviour: crash on purpose (tests the crash report and Restore; behaviour: the selected entity's behaviour throws)",
                  [](auto& a) {
    std::string k = a.size() > 1 ? a[1] : "";
    if (k == "segv") {
      volatile int* p = nullptr;
      crash::Scope s("command", "crash.test segv");
      *p = 1;
    } else if (k == "abort") std::abort();
    else if (k == "throw") {
      std::thread([] { throw std::runtime_error("crash.test: an exception nobody catches"); }).join();
    } else if (k == "behaviour") {
      registerBehaviour({"Debug Throw", "Throws a C++ exception every update (crash.test: the guard switches it off).", nullptr, nullptr,
                         [](Scene&, Entity&, Script&, double) { throw std::runtime_error("Debug Throw: a test exception"); }});
      Entity* e = engine().scene.get(E.selected);
      if (!e) return json{{"error", "select an entity first"}};
      Script* s = e->get<Script>() ? e->get<Script>() : engine().scene.add<Script>(e);
      s->behaviour = "Debug Throw";
      return json{{"entity", e->id}, {"behaviour", s->behaviour}, {"note", "press Play: it throws, is switched off, the editor goes on"}};
    }
    return json{{"error", "crash.test segv|abort|throw|behaviour"}};
  });
}

}  // namespace kosmos
