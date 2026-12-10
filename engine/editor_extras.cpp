// editor_extras.cpp: toasts, the command palette (Ctrl+P), the clipboard (copy/cut/paste/duplicate/delete), and the
// editor commands that let an agent see and drive the editor like a person does:
//   selection, ent.find, batch (+ POST /batch on the live API), editor.state, editor.panel, editor.tool, editor.gizmo,
//   editor.toast, editor.palette, editor.thumbnail, edit.*, scene.tabs/open/new/switch/close/saveall/recent,
//   cam.bookmark, cam.frame, project.settings.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"
#include "graphics.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

// ---- toasts ---------------------------------------------------------------------------------------------------------
void toast(const std::string& text, int kind) {
  double now = nowSeconds();
  for (auto& t : E.toasts)
    if (t.text == text && now - t.born < t.life) {   // the same news again: refresh it, no pile
      t.born = now;
      return;
    }
  E.toasts.push_back({text, kind, now, kind == 3 ? 7.0 : 3.5});
  while (E.toasts.size() > 6) E.toasts.pop_front();
}
void editorToast(const std::string& text, int kind) { toast(text, std::clamp(kind, 0, 3)); }

void toastsPollLog() {   // errors, and the build finishing, become toasts
  for (auto& l : logSince(E.toastLogId, 300)) {
    E.toastLogId = l.id;
    if (l.level == LogLevel::Error) toast(l.text.size() > 220 ? l.text.substr(0, 220) + "..." : l.text, 3);
    else if (l.text.rfind("build OK", 0) == 0) toast("Build OK: the game module swaps in", 1);
    else if (l.text.rfind("game module hot-reloaded", 0) == 0) toast("Game module reloaded", 1);
    else if (l.text.rfind("building the game module", 0) == 0) toast("Building the game module...", 0);
  }
}

void toastsDraw() {
  double now = nowSeconds();
  std::erase_if(E.toasts, [&](const Toast& t) { return now - t.born > t.life; });
  ImGuiViewport* vp = ImGui::GetMainViewport();
  float y = vp->WorkPos.y + vp->WorkSize.y - 14;
  static const ImVec4 colors[] = {ImVec4(0.45f, 0.65f, 1, 1), ImVec4(0.4f, 0.9f, 0.5f, 1), ImVec4(1, 0.78f, 0.3f, 1), ImVec4(1, 0.42f, 0.38f, 1)};
  for (int i = (int)E.toasts.size() - 1; i >= 0; i--) {
    Toast& t = E.toasts[i];
    float age = (float)(now - t.born), alpha = std::clamp(std::min(age / 0.15f, (float)(t.life - age) / 0.6f), 0.0f, 1.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 14, y), ImGuiCond_Always, ImVec2(1, 1));
    ImGui::SetNextWindowBgAlpha(0.94f * alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(alpha, 0.01f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::PushStyleColor(ImGuiCol_Border, colors[t.kind]);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin(strf("##toast%d", i).c_str(), nullptr, fl)) {
      static const char* tags[] = {"i", "ok", "!", "x"};
      ImGui::TextColored(colors[t.kind], "%s", tags[t.kind]);
      ImGui::SameLine();
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 380);
      ImGui::TextUnformatted(t.text.c_str());
      ImGui::PopTextWrapPos();
      if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0)) t.life = 0;   // click: dismiss
      y -= ImGui::GetWindowHeight() + 6;
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
  }
}

// ---- fuzzy matching: every pattern character in order; runs, word starts and an early first hit score higher ------
int fuzzyScore(const std::string& pattern, const std::string& text) {
  if (pattern.empty()) return 0;
  int score = 0, run = 0;
  size_t ti = 0, first = std::string::npos;
  for (char pc : pattern) {
    if (pc == ' ') continue;
    char lp = (char)std::tolower((unsigned char)pc);
    bool found = false;
    for (; ti < text.size(); ti++) {
      char tc = text[ti];
      if ((char)std::tolower((unsigned char)tc) != lp) {
        run = 0;
        continue;
      }
      if (first == std::string::npos) first = ti;
      bool wordStart = ti == 0 || std::strchr(" ._/-:#", text[ti - 1]) || (std::isupper((unsigned char)tc) && std::islower((unsigned char)text[ti - 1]));
      score += 10 + (wordStart ? 25 : 0) + run * 15 + (tc == pc ? 2 : 0);
      run++;
      ti++;
      found = true;
      break;
    }
    if (!found) return -1;
  }
  score -= (int)std::min<size_t>(first, 40);    // matches near the start
  score -= (int)std::min<size_t>(text.size(), 80) / 8;   // shorter names
  return std::max(score, 1);
}

// ---- the clipboard: selected subtrees as JSON (with their world placement), prefab links kept -----------------------
static json makeClip() {
  Scene& sc = engine().scene;
  json items = json::array();
  for (u32 r : selectionRoots()) {
    Entity* e = sc.get(r);
    json sub = sc.saveSubtree(r);
    WorldXf w = sc.world(e);
    Entity* p = sc.get(e->parent);
    sub["parentId"] = e->parent;
    sub["parentName"] = p ? p->name : "";
    sub["worldPos"] = {w.pos.x, w.pos.y, w.pos.z};
    sub["worldRot"] = {w.rot.w, w.rot.x, w.rot.y, w.rot.z};
    items.push_back(sub);
  }
  return json{{"format", "kosmos.clipboard/1"}, {"project", paths::projectName()}, {"items", items}};
}
static dvec3 lookPoint(u32& hitId) {
  Engine& en = engine();
  dvec3 hit, n;
  hitId = 0;
  if (en.raycastWorld(en.editorCam.pos, en.editorCam.forward(), 200, hit, n, hitId)) return hit;
  return en.editorCam.pos + en.editorCam.forward() * 6.0;
}
static std::vector<u32> pasteClip(const json& clip, const char* undoName) {
  Engine& en = engine();
  Scene& sc = en.scene;
  std::vector<u32> made;
  if (!clip.is_object() || !clip.contains("items") || en.playing()) return made;
  editorPushUndo(undoName);
  u32 hitId = 0;
  dvec3 look = lookPoint(hitId);
  for (auto& it : clip["items"]) {
    u32 parent = it.value("parentId", 0u);
    Entity* pe = sc.get(parent);
    bool samePlace = (parent == 0 && it.value("parentName", "").empty()) || (pe && pe->name == it.value("parentName", ""));
    dvec3 wp = it.contains("worldPos") ? dvec3(it["worldPos"][0].get<double>(), it["worldPos"][1].get<double>(), it["worldPos"][2].get<double>()) : look;
    dquat wr(1, 0, 0, 0);
    if (it.contains("worldRot")) wr = dquat(it["worldRot"][0].get<double>(), it["worldRot"][1].get<double>(), it["worldRot"][2].get<double>(), it["worldRot"][3].get<double>());
    if (!samePlace) {   // from another scene: in front of the camera, in the frame of the ground there
      parent = hitId && sc.get(hitId) && sc.get(hitId)->get<Terrain>() ? hitId : en.focusPlanet();
      wp = look;
    }
    WorldXf pw = parent ? sc.world(parent) : WorldXf{};
    u32 id = sc.instantiate(it, parent, pw.toLocal(wp));
    if (Entity* e = sc.get(id)) e->rot = glm::normalize(glm::inverse(pw.rot) * wr);
    if (id) made.push_back(id);
  }
  selectSet(made);
  return made;
}

std::string clipboardCopy(bool cut) {
  syncSelection();
  if (E.selection.empty()) return "";
  json clip = makeClip();
  std::string text = clip.dump();
  ImGui::SetClipboardText(text.c_str());
  E.clipboard = text;
  int n = (int)clip["items"].size();
  if (cut && !engine().playing()) {
    editorPushUndo("cut");
    for (u32 r : selectionRoots()) engine().scene.destroy(r);
    selectOnly(0);
  }
  toast(strf("%s %d entit%s", cut ? "Cut" : "Copied", n, n == 1 ? "y" : "ies"), 0);
  return text;
}

std::vector<u32> clipboardPaste(const std::string& given) {
  std::string text = given;
  if (text.empty()) {
    const char* s = ImGui::GetClipboardText();
    text = s ? s : "";
    if (text.empty() || (text[0] != '{' && !fileExists(text))) text = E.clipboard;   // no system clipboard (headless)
  }
  while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
  if (text.empty()) return {};
  if (text[0] != '{') {   // a path to a prefab or model: place it where the camera looks
    if (fileExists(text) && (text.ends_with(".prefab.json") || assetIsModelFile(text))) {   // (polishA: + FBX, OBJ)
      u32 hitId = 0;
      dvec3 at = lookPoint(hitId);
      u32 id = spawnAsset(text, at, hitId);
      return id ? std::vector<u32>{id} : std::vector<u32>{};
    }
    return {};
  }
  json clip;
  try {
    clip = json::parse(text);
  } catch (...) {
    return {};
  }
  if (clip.value("format", "") != "kosmos.clipboard/1") return {};
  auto made = pasteClip(clip, "paste");
  if (!made.empty()) toast(strf("Pasted %d", (int)made.size()), 0);
  return made;
}

std::vector<u32> duplicateSelection() {
  syncSelection();
  if (E.selection.empty() || engine().playing()) return {};
  auto made = pasteClip(makeClip(), "duplicate");
  if (!made.empty()) toast(strf("Duplicated %d", (int)made.size()), 0);
  return made;
}

int deleteSelection() {
  syncSelection();
  if (E.selection.empty() || engine().playing()) return 0;
  auto roots = selectionRoots();
  editorPushUndo(roots.size() > 1 ? "delete entities" : "delete");
  for (u32 r : roots) engine().scene.destroy(r);
  selectOnly(0);
  return (int)roots.size();
}

// ---- the command palette ---------------------------------------------------------------------------------------------
struct PItem {
  std::string label, detail, keys;
  int kind = 0;   // 0 editor action, 1 command, 2 entity, 3 asset, 4 run a typed command line
  std::function<void()> run;
  int score = 0;
};

static std::vector<PItem> editorActions() {
  Engine& en = engine();
  std::vector<PItem> v;
  auto add = [&](std::string l, std::string k, std::function<void()> f) { v.push_back({std::move(l), "", std::move(k), 0, std::move(f)}); };
  add("Save scene", "Ctrl+S", [] { saveActiveScene(); });
  add("Save all scenes", "Ctrl+Shift+S", [] { saveAllScenes(); });
  add("New scene: flat world", "Ctrl+N", [] { newSceneTab("flat"); });
  add("New scene: empty", "", [] { newSceneTab("empty"); });
  add("New scene: star system", "", [] { newSceneTab("space"); });
  add("Close scene", "Ctrl+W", [] { closeSceneTab(E.activeTab, false); });
  add("Undo", "Ctrl+Z", [] { editorUndo(); });
  add("Redo", "Ctrl+Y", [] { editorRedo(); });
  add("Copy", "Ctrl+C", [] { clipboardCopy(false); });
  add("Cut", "Ctrl+X", [] { clipboardCopy(true); });
  add("Paste", "Ctrl+V", [] { clipboardPaste(""); });
  add("Duplicate", "Ctrl+D", [] { duplicateSelection(); });
  add("Delete selection", "Del", [] { deleteSelection(); });
  add("Rename", "F2", [] { startRename(E.selected); });
  add("Select all", "Ctrl+A", [] { runCommand("selection all"); });
  add("Deselect", "Esc", [] { selectOnly(0); });
  add("Frame selection", "F", [] { frameSelection(); });
  add("Drop selection to the surface", "End", [] { dropToSurface(selectionRoots()); });
  static const char* tk[] = {"Q", "W", "E", "R", "T", "B"};
  for (int i = 0; i < kToolCount; i++) add(std::string("Tool: ") + kToolNames[i], tk[i], [i] { E.tool = (Tool)i; });
  add("Toggle snapping", "G", [] { E.snap = !E.snap; });
  add("Toggle grid", "Shift+G", [] { E.showGrid = !E.showGrid; });
  add("Toggle local / global gizmo axes", "X", [] { E.gizmoLocal = !E.gizmoLocal; });
  add("Toggle pivot: centre / each entity", "P", [] { E.pivotIndividual = !E.pivotIndividual; });
  add("Toggle surface snap", "", [] { E.surfaceSnap = !E.surfaceSnap; });
  add(en.playing() ? "Stop" : "Play", en.playing() ? "Shift+F5" : "F5", [] { engine().playing() ? engine().stop() : engine().play(); });
  add("Run in window", "F6", [] { engine().runGameWindow(); });
  add("Build game code", "F7", [] { engine().buildGame(); });
  add("Reload game module", "", [] { engine().reloadGameModule(); });
  add("Restart engine (keeps the session)", "", [] { engine().requestRestart("from the palette"); });
  add("Reset layout", "", [] { resetLayout(); });
  add("Profiler: start capture", "", [] { runCommand("profile.start"); });
  add("Profiler: stop and save capture", "", [] { runCommand("profile.dump"); });
  add("Project settings", "", [] { E.showProjectSettings = true; ImGui::SetWindowFocus("Project Settings"); });
  add("Screenshot of the view", "", [] { runCommand("screenshot"); });
  for (auto& n : panelNames())
    if (bool* f = panelFlag(n)) add((*f ? "Hide panel: " : "Show panel: ") + n, "", [f, n] {
        *f = !*f;
        if (*f) ImGui::SetWindowFocus(n.c_str());
      });
  for (int i = 0; i < 9; i++) {
    add(strf("Camera bookmark %d: store", i + 1), strf("Ctrl+%d", i + 1), [i] { bookmarkStore(i); });
    if (E.bookmarks[i].set) add(strf("Camera bookmark %d: go", i + 1), strf("%d", i + 1), [i] { bookmarkRecall(i); });
  }
  for (auto& r : settings().value("recentScenes:" + paths::projectName(), json::array()))
    if (r.is_string()) {
      std::string p = r.get<std::string>();
      add("Open recent scene: " + p.substr(p.find_last_of('/') + 1), "", [p] { openSceneTab(p); });
    }
  return v;
}

static std::vector<PItem> g_items;
static bool g_justOpened = false;

void openPalette(const std::string& prefill) {
  E.paletteOpen = true;
  E.paletteFocus = true;
  E.paletteQuery = prefill;
  E.paletteSel = 0;
  g_justOpened = true;
}

static void runCommandLine(const std::string& line) {
  json r = runCommand(line);
  std::string s = r.is_string() ? r.get<std::string>() : r.dump();
  KLOG("> %s -> %s", line.c_str(), s.substr(0, 300).c_str());
  if (r.is_object() && r.contains("error")) toast(line + ": " + r["error"].get<std::string>(), 3);
  else toast(line + "  ->  " + (s.size() > 120 ? s.substr(0, 120) + "..." : s), 1);
}

static void buildItems() {
  g_items.clear();
  std::string q = E.paletteQuery;
  int mode = 0;   // 0 everything, 1 commands (>), 2 entities (@), 3 assets (/)
  if (!q.empty() && (q[0] == '>' || q[0] == '@' || q[0] == '/')) {
    mode = q[0] == '>' ? 1 : q[0] == '@' ? 2 : 3;
    q.erase(0, 1);
    q.erase(0, q.find_first_not_of(' '));
  }
  if (mode == 1 && q.find(' ') != std::string::npos) {   // a command with arguments: run that line
    std::string line = q;
    PItem it{"Run: " + line, "Enter runs it (the answer shows as a toast and in the console)", "", 4, [line] { runCommandLine(line); }, 1000000};
    g_items.push_back(it);
  }
  auto consider = [&](PItem it, const std::string& key) {
    int s = q.empty() ? 1 : fuzzyScore(q, key);
    if (s < 0) return;
    it.score = s + (it.kind == 0 ? 6 : 0);   // editor actions first on a tie
    g_items.push_back(std::move(it));
  };
  if (mode == 0 || mode == 1) {
    if (mode == 0)
      for (auto& a : editorActions()) consider(a, a.label);
    for (auto& c : commands()) {
      PItem it{c.name, c.help, "", 1, nullptr};
      std::string name = c.name, help = c.help;
      bool args = help.find('<') != std::string::npos && help.find('<') < help.find(':');
      it.run = [name, args] {
        if (args) openPalette("> " + name + " ");   // asks for its arguments
        else runCommandLine(name);
      };
      consider(it, name);
    }
  }
  if (mode == 0 || mode == 2) {
    for (auto& [id, e] : engine().scene.entities()) {
      std::string comps;
      for (auto& c : e->comps) comps += std::string(comps.empty() ? "" : ", ") + c->typeName();
      u32 eid = id;
      consider(PItem{std::string(entityIcon(*e)) + e->name, strf("#%u  %s", id, comps.c_str()), "", 2, [eid] { selectOnly(eid); frameSelection(); }}, e->name);
    }
  }
  if (mode == 0 || mode == 3)
    for (auto& p : projectAssets()) {
      std::string rel = p.rfind(paths::project() + "/", 0) == 0 ? p.substr(paths::project().size() + 1) : p.substr(p.find("/data/") != std::string::npos ? p.find("/data/") + 1 : 0);
      std::string file = p.substr(p.find_last_of('/') + 1);
      int byName = q.empty() ? 1 : fuzzyScore(q, file), byPath = q.empty() ? 1 : fuzzyScore(q, rel);
      if (byName < 0 && byPath < 0) continue;
      PItem it{file, std::string(assetKind(p)) + "  " + rel, "", 3, [p] { openAsset(p); }};
      it.score = std::max(byName >= 0 ? byName + 15 : -1, byPath);   // the file's own name first, then its folder
      g_items.push_back(std::move(it));
    }
  std::stable_sort(g_items.begin(), g_items.end(), [](const PItem& a, const PItem& b) { return a.score > b.score; });
  if (g_items.size() > 60) g_items.resize(60);
}

void paletteDraw() {
  if (!E.paletteOpen) return;
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + 60), ImGuiCond_Always, ImVec2(0.5f, 0));
  ImGui::SetNextWindowSize(ImVec2(std::min(680.0f, vp->WorkSize.x - 40), 0));
  if (g_justOpened || E.paletteFocus) ImGui::SetNextWindowFocus();   // (then a click elsewhere closes it)
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.3f, 0.62f, 0.95f, 0.8f));
  bool open = ImGui::Begin("##palette", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                                    ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  if (open) {
    if (E.paletteFocus) {   // (re)opened, maybe with new text: the field must take the text again
      ImGui::ClearActiveID();
      ImGui::SetKeyboardFocusHere();
      E.paletteFocus = false;
    }
    ImGui::SetNextItemWidth(-1);
    bool changed = ImGui::InputTextWithHint("##q", "Search actions, commands (>), entities (@), assets (/)", &E.paletteQuery);
    if (changed || g_justOpened) {
      buildItems();
      E.paletteSel = 0;
    }
    int n = (int)g_items.size();
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) E.paletteSel = std::min(n - 1, E.paletteSel + 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) E.paletteSel = std::max(0, E.paletteSel - 1);
    bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    int run = -1;
    static const char* kinds[] = {"action", "command", "entity", "asset", "run"};
    static const ImVec4 kc[] = {ImVec4(0.45f, 0.75f, 1, 1), ImVec4(0.6f, 0.9f, 0.6f, 1), ImVec4(1, 0.8f, 0.45f, 1), ImVec4(0.85f, 0.65f, 1, 1), ImVec4(0.45f, 0.95f, 0.85f, 1)};
    ImGui::BeginChild("##res", ImVec2(0, std::min(14, std::max(n, 1)) * ImGui::GetTextLineHeightWithSpacing() * 1.25f + 8));
    for (int i = 0; i < n; i++) {
      PItem& it = g_items[i];
      ImGui::PushID(i);
      bool sel = i == E.paletteSel;
      if (ImGui::Selectable("##it", sel, 0, ImVec2(0, ImGui::GetTextLineHeight() * 1.15f))) run = i;
      if (sel && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
      if (sel && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow))) ImGui::SetScrollHereY();
      ImGui::SameLine(8);
      ImGui::TextColored(kc[it.kind], "%-7s", kinds[it.kind]);
      ImGui::SameLine(80);
      ImGui::TextUnformatted(it.label.c_str());
      if (!it.detail.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("  %s", it.detail.substr(0, 70).c_str());
      }
      if (!it.keys.empty()) {
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(it.keys.c_str()).x - 6);
        ImGui::TextDisabled("%s", it.keys.c_str());
      }
      ImGui::PopID();
    }
    if (!n) ImGui::TextDisabled("nothing matches");
    ImGui::EndChild();
    ImGui::TextDisabled("Up/Down choose, Enter runs, Esc closes  |  > commands  @ entities  / assets");
    if (enter && E.paletteSel < n) run = E.paletteSel;
    bool close = ImGui::IsKeyPressed(ImGuiKey_Escape) || (!g_justOpened && !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
    g_justOpened = false;
    if (run >= 0 && run < n) {
      auto fn = g_items[run].run;
      E.paletteOpen = false;   // (the action may open it again: a command asking for arguments)
      if (fn) fn();
    } else if (close) E.paletteOpen = false;
  }
  ImGui::End();
}

// ---- batches: many commands, one undo step --------------------------------------------------------------------------
json editorBatch(const json& cmds, bool atomic, bool dryRun) {
  Engine& en = engine();
  if (!cmds.is_array()) return fail("batch: a JSON array of command lines");
  json before = (atomic || dryRun) && !en.playing() ? en.scene.save() : json();
  auto selBefore = E.selection;
  size_t undoBefore = E.undo.size();
  u64 versionBefore = E.version;
  std::string name = strf("batch (%d commands)", (int)cmds.size());
  json results = json::array();
  bool ok = true;
  editorBeginUndoGroup(name);
  for (auto& c : cmds) {
    std::string line = c.is_string() ? c.get<std::string>() : c.is_object() ? c.value("cmd", "") : "";
    json r;
    if (line.rfind("batch", 0) == 0) r = fail("no batches inside a batch");
    else r = runCommand(line);
    if (r.is_object()) r.erase("_deferFrames");
    bool err = r.is_object() && r.contains("error");
    results.push_back(json{{"cmd", line}, {"result", r}});
    if (err) {
      ok = false;
      if (atomic) break;
    }
  }
  editorEndUndoGroup();
  bool rollback = !before.is_null() && (dryRun || (!ok && atomic));
  if (rollback) {   // put everything back as it was (and forget the undo step this made)
    en.scene.load(before);
    selectSet(selBefore);
    if (E.undo.size() > undoBefore) E.undo.resize(undoBefore);
    E.version = versionBefore;
  }
  return json{{"ok", ok}, {"results", results}, {"rolledBack", rollback}, {"undoStep", !rollback && E.undo.size() > undoBefore ? name : ""}};
}

// ---- UI input for tests and demos: real SDL events, so ImGui and the engine's input see a person's mouse and keys ---
struct UiEv {
  u64 frame;
  SDL_Event ev;
};
static std::vector<UiEv> g_uiq;
static u64 g_uiEnd = 0;   // the frame the queued events are all out by
void uiInjectPump() {
  u64 f = engine().frame;
  for (size_t i = 0; i < g_uiq.size();)
    if (g_uiq[i].frame <= f) {
      SDL_PushEvent(&g_uiq[i].ev);
      g_uiq.erase(g_uiq.begin() + i);
    } else i++;
}
static u32 winId() { return engine().window.sdl() ? SDL_GetWindowID(engine().window.sdl()) : 0; }
static void qMouse(u64 at, u32 type, int x, int y, int button) {
  SDL_Event e{};
  e.type = type;
  if (type == SDL_MOUSEMOTION) {
    e.motion.windowID = winId();
    e.motion.x = x, e.motion.y = y;
  } else {
    e.button.windowID = winId();
    e.button.button = (u8)button;
    e.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
    e.button.clicks = 1;
    e.button.x = x, e.button.y = y;
  }
  g_uiq.push_back({at, e});
  g_uiEnd = std::max(g_uiEnd, at);
}
static void qKey(u64 at, SDL_Scancode sc, bool down, u16 mod) {
  SDL_Event e{};
  e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
  e.key.windowID = winId();
  e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
  e.key.keysym.scancode = sc;
  e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
  e.key.keysym.mod = mod;
  g_uiq.push_back({at, e});
  g_uiEnd = std::max(g_uiEnd, at);
}
// "ctrl+shift+d" -> modifier scancodes + the key
static bool parseCombo(const std::string& combo, std::vector<SDL_Scancode>& mods, SDL_Scancode& key, u16& modMask) {
  modMask = 0;
  size_t p = 0;
  std::string c = combo;
  while (true) {
    size_t plus = c.find('+', p);
    std::string part = c.substr(p, plus == std::string::npos ? std::string::npos : plus - p);
    std::string lo = part;
    std::transform(lo.begin(), lo.end(), lo.begin(), ::tolower);
    if (plus == std::string::npos || part.empty()) {
      key = SDL_GetScancodeFromName(part.c_str());
      if (key == SDL_SCANCODE_UNKNOWN && part.size() == 1) key = SDL_GetScancodeFromName(std::string(1, (char)std::toupper((unsigned char)part[0])).c_str());
      return key != SDL_SCANCODE_UNKNOWN;
    }
    if (lo == "ctrl") mods.push_back(SDL_SCANCODE_LCTRL), modMask |= KMOD_LCTRL;
    else if (lo == "shift") mods.push_back(SDL_SCANCODE_LSHIFT), modMask |= KMOD_LSHIFT;
    else if (lo == "alt") mods.push_back(SDL_SCANCODE_LALT), modMask |= KMOD_LALT;
    else return false;
    p = plus + 1;
  }
}
static int buttonOf(const std::string& b) { return b == "right" ? SDL_BUTTON_RIGHT : b == "middle" ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT; }
static json uiDone() { return json{{"ok", true}, {"_deferFrames", (int)(g_uiEnd - engine().frame) + 3}}; }

static void registerUiCommands() {
  registerCommand("window.click", "window.click x y [left|right|middle] [double] [shift|ctrl]: click the window at x y (logical pixels, as in a --window shot)", [](auto& a) {
    if (a.size() < 3) return fail("window.click x y [button] [double] [shift|ctrl]");
    int x = std::stoi(a[1]), y = std::stoi(a[2]);
    int b = buttonOf(a.size() > 3 ? a[3] : "left");
    bool dbl = std::find(a.begin(), a.end(), "double") != a.end();
    SDL_Scancode mod = std::find(a.begin(), a.end(), "shift") != a.end() ? SDL_SCANCODE_LSHIFT
                       : std::find(a.begin(), a.end(), "ctrl") != a.end() ? SDL_SCANCODE_LCTRL : SDL_SCANCODE_UNKNOWN;
    u16 mm = mod == SDL_SCANCODE_LSHIFT ? KMOD_LSHIFT : mod == SDL_SCANCODE_LCTRL ? KMOD_LCTRL : 0;
    u64 f = engine().frame + 1;
    qMouse(f, SDL_MOUSEMOTION, x, y, 0);
    if (mod) qKey(f, mod, true, mm);
    qMouse(f + 2, SDL_MOUSEBUTTONDOWN, x, y, b);
    qMouse(f + 4, SDL_MOUSEBUTTONUP, x, y, b);
    if (dbl) qMouse(f + 5, SDL_MOUSEBUTTONDOWN, x, y, b), qMouse(f + 6, SDL_MOUSEBUTTONUP, x, y, b);
    if (mod) qKey(f + 8, mod, false, 0);
    return uiDone();
  });
  registerCommand("window.drag", "window.drag x1 y1 x2 y2 [frames] [left|right] [shift|ctrl]: press, move over frames, release", [](auto& a) {
    if (a.size() < 5) return fail("window.drag x1 y1 x2 y2 [frames] [button] [shift|ctrl]");
    int x1 = std::stoi(a[1]), y1 = std::stoi(a[2]), x2 = std::stoi(a[3]), y2 = std::stoi(a[4]);
    int n = a.size() > 5 && std::isdigit((unsigned char)a[5][0]) ? std::max(1, std::stoi(a[5])) : 12;
    int b = SDL_BUTTON_LEFT;
    SDL_Scancode mod = SDL_SCANCODE_UNKNOWN;
    for (size_t i = 5; i < a.size(); i++) {
      if (a[i] == "right" || a[i] == "middle") b = buttonOf(a[i]);
      if (a[i] == "shift") mod = SDL_SCANCODE_LSHIFT;
      if (a[i] == "ctrl") mod = SDL_SCANCODE_LCTRL;
    }
    u16 mm = mod == SDL_SCANCODE_LSHIFT ? KMOD_LSHIFT : mod == SDL_SCANCODE_LCTRL ? KMOD_LCTRL : 0;
    u64 f = engine().frame + 1;
    qMouse(f, SDL_MOUSEMOTION, x1, y1, 0);
    if (mod) qKey(f, mod, true, mm);
    qMouse(f + 2, SDL_MOUSEBUTTONDOWN, x1, y1, b);
    for (int i = 1; i <= n; i++) qMouse(f + 3 + i, SDL_MOUSEMOTION, x1 + (x2 - x1) * i / n, y1 + (y2 - y1) * i / n, 0);
    qMouse(f + 5 + n, SDL_MOUSEBUTTONUP, x2, y2, b);
    if (mod) qKey(f + 7 + n, mod, false, 0);
    return uiDone();
  });
  registerCommand("window.where", "window.where <entity...>: where entities are on the screen (window pixels; their bounds' centre)", [](auto& a) {
    json r = json::array();
    for (size_t i = 1; i < a.size(); i++) {
      Scene& sc = engine().scene;
      Entity* e = nullptr;
      if (std::all_of(a[i].begin(), a[i].end(), ::isdigit)) e = sc.get((u32)std::stoul(a[i]));
      else e = sc.find(a[i]);
      if (!e) continue;
      dvec3 c;
      double rad;
      entityBounds(e->id, c, rad);
      ImVec2 p;
      bool vis = toScreen(c, p) && p.x >= E.vpMin.x && p.y >= E.vpMin.y && p.x <= E.vpMin.x + E.vpSize.x && p.y <= E.vpMin.y + E.vpSize.y;
      ImVec2 o;
      bool ov = toScreen(sc.world(e).pos, o);
      r.push_back({{"id", e->id}, {"name", e->name}, {"x", (int)p.x}, {"y", (int)p.y}, {"inView", vis}, {"originX", ov ? (int)o.x : -1}, {"originY", ov ? (int)o.y : -1}});
    }
    return json{{"entities", r}, {"viewport", {E.vpMin.x, E.vpMin.y, E.vpSize.x, E.vpSize.y}}};
  });
  registerCommand("window.move", "window.move x y: move the mouse over the window", [](auto& a) {
    if (a.size() < 3) return fail("window.move x y");
    qMouse(engine().frame + 1, SDL_MOUSEMOTION, std::stoi(a[1]), std::stoi(a[2]), 0);
    return uiDone();
  });
  registerCommand("window.key", "window.key <combo> [hold frames]: press keys like a person (ctrl+d, shift+g, f2, delete, escape, return, 1)", [](auto& a) {
    if (a.size() < 2) return fail("window.key <combo>");
    std::vector<SDL_Scancode> mods;
    SDL_Scancode key;
    u16 mm;
    if (!parseCombo(a[1], mods, key, mm)) return fail("unknown key in " + a[1]);
    int hold = a.size() > 2 ? std::max(1, std::stoi(a[2])) : 2;
    u64 f = engine().frame + 1;
    for (auto m : mods) qKey(f, m, true, mm);
    qKey(f + 1, key, true, mm);
    qKey(f + 1 + hold, key, false, mm);
    for (auto m : mods) qKey(f + 2 + hold, m, false, 0);
    return uiDone();
  });
  registerCommand("window.type", "window.type <text>: type text into the focused field", [](auto& a) {
    if (a.size() < 2) return fail("window.type <text>");
    std::string t;
    for (size_t i = 1; i < a.size(); i++) t += (i > 1 ? " " : "") + a[i];
    u64 f = engine().frame + 1;
    for (size_t i = 0; i < t.size(); i += 16) {
      SDL_Event e{};
      e.type = SDL_TEXTINPUT;
      e.text.windowID = winId();
      std::string part = t.substr(i, 16);
      memcpy(e.text.text, part.c_str(), part.size() + 1);
      g_uiq.push_back({f + i / 16, e});
      g_uiEnd = std::max(g_uiEnd, f + i / 16);
    }
    return uiDone();
  });
}

// ---- commands -------------------------------------------------------------------------------------------------------
static Entity* entArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  if (s == "selected" || s == "sel") return sc.get(E.selected);
  return sc.find(s);
}
static json selectionJson() {
  Scene& sc = engine().scene;
  json ids = json::array(), names = json::array();
  for (u32 id : E.selection) {
    ids.push_back(id);
    names.push_back(sc.get(id) ? sc.get(id)->name : "?");
  }
  return json{{"active", E.selected}, {"ids", ids}, {"names", names}};
}
static json entitySummary(const Entity& e) {
  json c = json::array();
  for (auto& k : e.comps) c.push_back(k->typeName());
  WorldXf w = engine().scene.world(&e);
  return json{{"id", e.id}, {"name", e.name}, {"parent", e.parent}, {"components", c}, {"worldPos", {w.pos.x, w.pos.y, w.pos.z}}};
}
static std::string joinWords(const std::vector<std::string>& a, size_t from, size_t to) {   // quoted again where needed
  std::string s;
  for (size_t i = from; i < to && i < a.size(); i++) s += (s.empty() ? "" : " ") + (a[i].find(' ') != std::string::npos || a[i].empty() ? "\"" + a[i] + "\"" : a[i]);
  return s;
}
static bool isOn(const std::string& v) { return v == "on" || v == "1" || v == "true" || v == "yes"; }

static void registerSceneCommands() {
  registerCommand("scene.save", "scene.save [path]: save the scene (the editor's unsaved marker clears)", [](auto& a) {
    Engine& en = engine();
    std::string p = a.size() > 1 ? a[1] : "";
    if (en.mode == Mode::Editor && !en.playing() && !E.tabs.empty()) {
      bool ok = saveActiveScene(p);
      return json{{"saved", ok}, {"path", en.scene.path}};
    }
    if (p.empty()) p = en.scene.path.empty() ? paths::projectFile("scenes/" + en.scene.name + ".json") : en.scene.path;
    return json{{"saved", en.saveScene(p)}, {"path", p}};
  });
  registerCommand("scene.tabs", "the open scenes (tabs): index, name, path, unsaved, active", [](auto&) {
    json r = json::array();
    for (int i = 0; i < (int)E.tabs.size(); i++) {
      bool act = i == E.activeTab;
      r.push_back({{"index", i}, {"name", act ? engine().scene.name : E.tabs[i].name}, {"path", act ? engine().scene.path : E.tabs[i].path},
                   {"dirty", act ? sceneDirty() : E.tabs[i].version != E.tabs[i].savedVersion}, {"active", act}});
    }
    return r;
  });
  registerCommand("scene.open", "scene.open <path|name>: open a scene in a new tab (or switch to it)", [](auto& a) {
    if (a.size() < 2) return fail("scene.open <path|name>");
    std::string p = a[1];
    for (std::string c : {p, paths::projectFile(p), paths::projectFile("scenes/" + p), paths::projectFile("scenes/" + p + ".json")})
      if (fileExists(c) && !std::filesystem::is_directory(c)) {
        bool ok = E.tabs.empty() ? engine().loadScene(c) : openSceneTab(c);
        return json{{"opened", ok}, {"tab", E.activeTab}};
      }
    return fail("no such scene: " + p);
  });
  registerCommand("scene.new", "scene.new [flat|empty|space|random]: a new scene in a new tab", [](auto& a) {
    newSceneTab(a.size() > 1 ? a[1] : "flat");
    return json{{"tab", E.activeTab}, {"name", engine().scene.name}};
  });
  registerCommand("scene.switch", "scene.switch <index|name>: show another open scene", [](auto& a) {
    if (a.size() < 2) return fail("scene.switch <index|name>");
    int idx = -1;
    if (std::all_of(a[1].begin(), a[1].end(), ::isdigit)) idx = std::stoi(a[1]);
    else
      for (int i = 0; i < (int)E.tabs.size(); i++)
        if ((i == E.activeTab ? engine().scene.name : E.tabs[i].name) == a[1]) idx = i;
    if (idx < 0 || idx >= (int)E.tabs.size()) return fail("no such tab");
    return json{{"switched", switchSceneTab(idx)}, {"tab", E.activeTab}};
  });
  registerCommand("scene.close", "scene.close [index] [force|ask]: close a tab (unsaved: refuses unless force; ask shows the person the save prompt)", [](auto& a) {
    int idx = a.size() > 1 && std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? std::stoi(a[1]) : E.activeTab;
    bool force = std::find(a.begin(), a.end(), "force") != a.end();
    if (idx < 0 || idx >= (int)E.tabs.size()) return fail("no such tab");
    bool dirty = idx == E.activeTab ? sceneDirty() : E.tabs[idx].version != E.tabs[idx].savedVersion;
    if (dirty && std::find(a.begin(), a.end(), "ask") != a.end()) {
      closeSceneTab(idx, false);
      return json{{"asking", true}, {"_deferFrames", 2}};
    }
    if (dirty && !force) return fail("unsaved changes: scene.save first, or scene.close " + std::to_string(idx) + " force");
    return json{{"closed", closeSceneTab(idx, true)}, {"tabs", E.tabs.size()}};
  });
  registerCommand("scene.saveall", "save every open scene that has changes", [](auto&) { return json{{"saved", saveAllScenes()}}; });
  registerCommand("editor.autosave", "editor.autosave [seconds|now]: how often unsaved scenes are backed up (0 off), or back them up now", [](auto& a) {
    if (a.size() > 1 && a[1] == "now") return json{{"backups", writeBackups()}, {"folder", paths::userFile("autosave/" + paths::projectName())}};
    if (a.size() > 1) settings()["autosaveSeconds"] = std::max(0.0, std::stod(a[1]));
    return json{{"autosaveSeconds", settings().value("autosaveSeconds", 120.0)}};
  });
  registerCommand("scene.recent", "recently opened scenes of this project", [](auto&) {
    return json{{"scenes", settings().value("recentScenes:" + paths::projectName(), json::array())},
                {"projects", settings().value("recentProjects", json::array())}};
  });
}

void registerEditorCommands() {
  registerSceneCommands();
  registerUndoCommands();
  registerTestScript();
  registerUiCommands();
  registerCommand("selection", "selection [get|set|add|remove|toggle|clear|all|roots] [entity...]: the editor's multi-selection (the last is active)", [](auto& a) {
    syncSelection();
    std::string op = a.size() > 1 ? a[1] : "get";
    std::vector<u32> ids;
    for (size_t i = 2; i < a.size(); i++)
      if (Entity* e = entArg(a[i])) ids.push_back(e->id);
      else return fail("no such entity: " + a[i]);
    if (op == "set") selectSet(ids);
    else if (op == "add") for (u32 id : ids) selectAdd(id);
    else if (op == "remove") for (u32 id : ids) { if (isSelected(id)) selectToggle(id); }
    else if (op == "toggle") for (u32 id : ids) selectToggle(id);
    else if (op == "clear") selectOnly(0);
    else if (op == "all") {
      std::vector<u32> all;
      for (auto& [id, e] : engine().scene.entities())
        if (!e->get<Terrain>() && !e->get<Body>() && !e->get<Star>() && !e->get<World>()) all.push_back(id);
      std::sort(all.begin(), all.end());
      selectSet(all);
    } else if (op == "roots") selectSet(selectionRoots());
    else if (op != "get") return fail("selection get|set|add|remove|toggle|clear|all|roots [entity...]");
    return selectionJson();
  });
  registerCommand("ent.find", "ent.find <words> [c:Component] [under:entity] [limit:N]: entities by fuzzy name, component, ancestor", [](auto& a) {
    Scene& sc = engine().scene;
    std::string text;
    std::vector<std::string> comps;
    u32 under = 0;
    size_t limit = 50;
    for (size_t i = 1; i < a.size(); i++) {
      const std::string& w = a[i];
      if (w.rfind("c:", 0) == 0 || w.rfind("has:", 0) == 0) comps.push_back(w.substr(w.find(':') + 1));
      else if (w.rfind("under:", 0) == 0) {
        Entity* u = entArg(w.substr(6));
        if (!u) return fail("no such entity: " + w.substr(6));
        under = u->id;
      } else if (w.rfind("limit:", 0) == 0) limit = std::max(1, std::atoi(w.c_str() + 6));
      else text += (text.empty() ? "" : " ") + w;
    }
    std::vector<std::pair<int, u32>> hits;
    for (auto& [id, e] : sc.entities()) {
      bool ok = true;
      for (auto& c : comps) {   // a component whose type name contains the word (any case)
        bool has = false;
        for (auto& k : e->comps) {
          std::string t = k->typeName(), w = c;
          for (auto* s : {&t, &w}) std::transform(s->begin(), s->end(), s->begin(), ::tolower);
          has |= t.find(w) != std::string::npos;
        }
        ok &= has;
      }
      if (ok && under) {
        bool in = false;
        for (Entity* p = sc.get(e->parent); p && !in; p = sc.get(p->parent)) in = p->id == under;
        ok = in;
      }
      if (!ok) continue;
      int s = text.empty() ? 1 : std::max(fuzzyScore(text, e->name), text == std::to_string(id) ? 1000 : -1);
      if (s >= 0) hits.push_back({s, id});
    }
    std::sort(hits.begin(), hits.end(), [](auto& x, auto& y) { return x.first != y.first ? x.first > y.first : x.second < y.second; });
    json r = json::array();
    for (size_t i = 0; i < hits.size() && i < limit; i++) {
      json j = entitySummary(*sc.get(hits[i].second));
      j["score"] = hits[i].first;
      r.push_back(j);
    }
    return json{{"count", hits.size()}, {"entities", r}};
  });
  registerCommand("batch", "batch [atomic] [dry] <cmd> ; <cmd> ; ...: run commands as ONE undo step (atomic: all or nothing; dry: run, "
                           "report, put back). Also POST /batch with a JSON array, or batch @file.json",
                  [](auto& a) {
    bool atomic = false, dry = false;
    size_t i = 1;
    for (; i < a.size(); i++) {
      if (a[i] == "atomic") atomic = true;
      else if (a[i] == "dry") dry = true;
      else break;
    }
    json cmds = json::array();
    if (i < a.size() && a[i].size() > 1 && a[i][0] == '@') {
      if (!loadJson(a[i].substr(1), cmds)) return fail("cannot read " + a[i].substr(1));
      if (cmds.is_object()) {
        atomic |= cmds.value("atomic", false);
        dry |= cmds.value("dryRun", false);
        cmds = cmds.value("commands", json::array());
      }
    } else {
      size_t from = i;
      for (; i <= a.size(); i++)
        if (i == a.size() || a[i] == ";") {
          if (i > from) cmds.push_back(joinWords(a, from, i));
          from = i + 1;
        }
    }
    if (cmds.empty()) return fail("batch <cmd> ; <cmd> ...");
    return editorBatch(cmds, atomic, dry);
  });
  registerCommand("editor.state", "what the editor shows: scene and tabs, selection, camera, tool and gizmo, panels, undo, toasts", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    syncSelection();
    json panels = json::object();
    for (auto& n : panelNames())
      if (bool* f = panelFlag(n)) panels[n] = *f;
    json tabs = runCommand("scene.tabs");
    Camera& c = en.editorCam;
    dvec3 f = c.forward();
    json undo = json::array(), redo = json::array();
    for (size_t i = E.undo.size() > 10 ? E.undo.size() - 10 : 0; i < E.undo.size(); i++) undo.push_back((E.undo[i].author ? "AI: " : "") + E.undo[i].what);
    for (auto& r : E.redo) redo.push_back((r.author ? "AI: " : "") + r.what);
    json bm = json::array();
    for (int i = 0; i < 9; i++)
      if (E.bookmarks[i].set) bm.push_back(i + 1);
    json toasts = json::array();
    for (auto& t : E.toasts) toasts.push_back({{"text", t.text}, {"kind", t.kind}});
    ImGuiWindow* nav = ImGui::GetCurrentContext() ? ImGui::GetCurrentContext()->NavWindow : nullptr;
    return json{{"project", paths::projectName()},
                {"mode", en.mode == Mode::Editor ? "editor" : "game"},
                {"playing", en.playing()},
                {"paused", en.paused},
                {"scene", {{"name", sc.name}, {"path", sc.path}, {"dirty", sceneDirty()}, {"entities", sc.entities().size()}}},
                {"tabs", tabs},
                {"selection", selectionJson()},
                {"camera", {{"pos", {c.pos.x, c.pos.y, c.pos.z}}, {"forward", {f.x, f.y, f.z}}, {"rot", {c.rot.w, c.rot.x, c.rot.y, c.rot.z}},
                            {"frame", E.camFrame}, {"speed", E.camSpeedMul}, {"fovDeg", glm::degrees(c.fovY)}}},
                {"tool", kToolNames[(int)E.tool]},
                {"gizmo", {{"space", E.gizmoLocal ? "local" : "global"}, {"pivot", E.pivotIndividual ? "each" : "center"}, {"snap", E.snap},
                           {"snapMove", E.snapMove}, {"snapRotate", E.snapRotate}, {"snapScale", E.snapScale}, {"grid", E.showGrid},
                           {"surfaceSnap", E.surfaceSnap}, {"alignToNormal", E.alignToNormal}}},
                {"panels", panels},
                {"focusedWindow", nav ? nav->Name : ""},
                {"viewport", {{"hovered", E.viewportHovered}, {"size", {E.vpSize.x, E.vpSize.y}}}},
                {"undo", undo},
                {"redo", redo},
                {"bookmarks", bm},
                {"toasts", toasts},
                {"palette", {{"open", E.paletteOpen}, {"query", E.paletteQuery}}},
                {"profiler", {{"capturing", profiler::capturing()}, {"frameMs", en.frameMs}}}};
  });
  registerCommand("editor.panel", "editor.panel [name] [on|off|toggle]: show or hide a panel (no args: all of them)", [](auto& a) {
    if (a.size() < 2) {
      json r = json::object();
      for (auto& n : panelNames()) r[n] = *panelFlag(n);
      return r;
    }
    std::string name = a[1];
    bool* f = panelFlag(name);
    if (!f)   // forgiving: "project settings", "profiler"
      for (auto& n : panelNames())
        if (!f && fuzzyScore(name, n) >= 0 && n.size() <= name.size() + 3) f = panelFlag(n), name = n;
    if (!f) return fail("no panel " + a[1]);
    std::string v = a.size() > 2 ? a[2] : "toggle";
    *f = v == "toggle" ? !*f : isOn(v);
    if (*f) ImGui::SetWindowFocus(name.c_str());
    return json{{name, *f}};
  });
  registerCommand("editor.tool", "editor.tool select|move|rotate|scale|terrain|build", [](auto& a) {
    if (a.size() > 1)
      for (int i = 0; i < kToolCount; i++)
        if (fuzzyScore(a[1], kToolNames[i]) >= 0 && strlen(kToolNames[i]) <= a[1].size() + 1) E.tool = (Tool)i;
    return json(kToolNames[(int)E.tool]);
  });
  registerCommand("editor.gizmo", "editor.gizmo [local|global] [center|each] [snap on|off] [move m] [rotate deg] [scale x] [grid on|off] [surface on|off] [align on|off]",
                  [](auto& a) {
    for (size_t i = 1; i < a.size(); i++) {
      const std::string& k = a[i];
      std::string v = i + 1 < a.size() ? a[i + 1] : "";
      if (k == "local") E.gizmoLocal = true;
      else if (k == "global" || k == "world") E.gizmoLocal = false;
      else if (k == "center" || k == "centre") E.pivotIndividual = false;
      else if (k == "each" || k == "individual") E.pivotIndividual = true;
      else if (k == "snap") E.snap = isOn(v), i++;
      else if (k == "move") E.snapMove = std::max(0.001f, std::stof(v)), i++;
      else if (k == "rotate") E.snapRotate = std::max(0.1f, std::stof(v)), i++;
      else if (k == "scale") E.snapScale = std::max(0.001f, std::stof(v)), i++;
      else if (k == "grid") E.showGrid = isOn(v), i++;
      else if (k == "surface") E.surfaceSnap = isOn(v), i++;
      else if (k == "align") E.alignToNormal = isOn(v), i++;
      else return fail("unknown gizmo option " + k);
    }
    return runCommand("editor.state")["gizmo"];
  });
  registerCommand("editor.toast", "editor.toast <text> [info|ok|warn|error]: a notification in the corner", [](auto& a) {
    if (a.size() < 2) return fail("editor.toast <text> [kind]");
    std::string k = a.size() > 2 ? a[2] : "info";
    toast(a[1], k == "ok" ? 1 : k == "warn" ? 2 : k == "error" ? 3 : 0);
    return json("ok");
  });
  registerCommand("editor.palette", "editor.palette [query|close]: open the command palette (Ctrl+P), e.g. to show a person", [](auto& a) {
    if (a.size() > 1 && a[1] == "close") {
      E.paletteOpen = false;
      return json("closed");
    }
    std::string q;
    for (size_t i = 1; i < a.size(); i++) q += (i > 1 ? " " : "") + a[i];
    openPalette(q);
    return json{{"open", true}, {"query", E.paletteQuery}, {"_deferFrames", 2}};
  });
  registerCommand("editor.thumbnail", "editor.thumbnail <asset> [out.png] [size]: render a model's or prefab's thumbnail now", [](auto& a) {
    if (a.size() < 2) return fail("editor.thumbnail <asset> [out.png] [size]");
    std::string out = a.size() > 2 ? a[2] : paths::userFile("thumbs/last.png");
    int size = a.size() > 3 ? std::stoi(a[3]) : 256;
    if (!thumbnailRender(a[1], out, size)) return fail("not rendered (no such model/prefab, or its model is still loading: try again)");
    return json{{"path", out}};
  });
  registerCommand("editor.assets", "editor.assets [folder]: show the Assets panel on a folder (project-relative, absolute, or 'samples')", [](auto& a) {
    if (a.size() > 1) {
      std::string d = a[1].rfind("samples", 0) == 0 ? paths::data(a[1]) : a[1];
      if (!fileExists(d)) d = paths::projectFile(a[1]);
      if (!fileExists(d)) return fail("no such folder " + a[1]);
      E.assetDir = d;
    }
    E.showAssets = true;
    ImGui::SetWindowFocus("Assets");
    return json{{"folder", E.assetDir}, {"_deferFrames", 2}};
  });
  registerCommand("editor.layout", "editor.layout reset: the default panel layout", [](auto& a) {
    if (a.size() > 1 && a[1] == "reset") resetLayout();
    return json("ok");
  });
  // editing the selection
  registerCommand("edit.copy", "copy the selection (JSON on the clipboard)", [](auto&) { return json{{"bytes", clipboardCopy(false).size()}}; });
  registerCommand("edit.cut", "cut the selection", [](auto&) { return json{{"bytes", clipboardCopy(true).size()}}; });
  registerCommand("edit.paste", "edit.paste [json|path]: paste (the clipboard, or the given clipboard JSON / prefab or model path)", [](auto& a) {
    auto made = clipboardPaste(a.size() > 1 ? joinWords(a, 1, a.size()) : "");
    return json{{"pasted", made}};
  });
  registerCommand("edit.duplicate", "duplicate the selection (one undo step)", [](auto&) { return json{{"made", duplicateSelection()}}; });
  registerCommand("edit.delete", "delete the selection (one undo step)", [](auto&) { return json{{"deleted", deleteSelection()}}; });
  registerCommand("edit.rename", "edit.rename <entity> [new name]: rename (one undo step); without a name the editor's inline rename opens (F2)", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("edit.rename <entity> [new name]");
    if (a.size() < 3) {
      selectOnly(e->id);
      startRename(e->id);
      return json{{"renaming", e->id}};
    }
    editorPushUndo("rename");
    e->name.clear();
    for (size_t i = 2; i < a.size(); i++) e->name += (i > 2 ? " " : "") + a[i];
    engine().scene.revision++;
    return json{{"id", e->id}, {"name", e->name}};
  });
  registerCommand("edit.drop", "edit.drop [entity...]: drop the selection (or the entities) onto the ground below, aligned to it if 'align' is on", [](auto& a) {
    std::vector<u32> ids;
    for (size_t i = 1; i < a.size(); i++)
      if (Entity* e = entArg(a[i])) ids.push_back(e->id);
    if (ids.empty()) ids = selectionRoots();
    return json{{"dropped", dropToSurface(ids)}};
  });
  registerCommand("cam.bookmark", "cam.bookmark store|go <1-9>: editor camera bookmarks (Ctrl+1..9 / 1..9)", [](auto& a) {
    if (a.size() < 3) return fail("cam.bookmark store|go <1-9>");
    int n = std::stoi(a[2]) - 1;
    if (a[1] == "store" || a[1] == "set") bookmarkStore(n);
    else if (!bookmarkRecall(n)) return fail("no bookmark " + a[2]);
    return runCommand("cam.get");
  });
  registerCommand("cam.frame", "cam.frame [entity...]: fit the selection (or the entities) in the editor view", [](auto& a) {
    if (a.size() > 1) {
      std::vector<u32> ids;
      for (size_t i = 1; i < a.size(); i++)
        if (Entity* e = entArg(a[i])) ids.push_back(e->id);
      selectSet(ids);
    }
    frameSelection();
    return runCommand("cam.get");
  });
  registerCommand("project.settings", "project.settings [key [json value]] | render save|apply: read or change project.json (saved at once)", [](auto& a) {
    json& p = engine().project;
    if (a.size() < 2) return p;
    if (a[1] == "render" && a.size() > 2) {
      if (a[2] == "save") p["render"] = renderSettingsToJson(engine().rs);
      else if (a[2] == "apply") {
        if (p.contains("render")) renderSettingsFromJson(engine().rs, p["render"]);
        return json{{"applied", p.contains("render")}};
      } else return fail("project.settings render save|apply");
      return json{{"saved", projectSettingsSave()}, {"render", p["render"]}};
    }
    if (a.size() < 3) return p.contains(a[1]) ? p[a[1]] : json();
    json v;
    try {
      v = json::parse(joinWords(a, 2, a.size()));
    } catch (...) {
      v = joinWords(a, 2, a.size());
    }
    if (v.is_null()) p.erase(a[1]);
    else p[a[1]] = v;
    return json{{"saved", projectSettingsSave()}, {a[1], v}};
  });
}

}  // namespace kosmos
