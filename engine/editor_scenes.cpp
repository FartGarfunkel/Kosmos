// editor_scenes.cpp: several open scenes (tabs at the top of the Viewport), the unsaved-changes marker, saving,
// recent scenes and projects, autosave backups, and the Project Settings panel.
//  - One Scene object is live; an inactive tab keeps its scene as JSON (plus its undo history, selection and camera)
//    and is loaded in place when it is switched to. A tab opened from the list of open scenes is read from disk the
//    first time it is shown.
//  - Unsaved changes: every undo step makes a new scene version; saving remembers the saved one (undoing back to it
//    is "saved" again).
//  - Autosave: a dirty scene is copied to <user>/autosave/<project>/<scene>.json every couple of minutes (settings
//    "autosaveSeconds", 0 = off); File > Recover autosave backup opens one. The real file is only written by Save.
//  - The open tabs (and their unsaved changes) survive an engine restart; their paths are reopened next session.
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"

namespace kosmos {

static int g_nextUid = 1;
static SceneTab& cur() { return E.tabs[E.activeTab]; }
static bool tabDirty(int i) { return i == E.activeTab ? sceneDirty() : E.tabs[i].version != E.tabs[i].savedVersion; }
bool sceneDirty() { return E.version != E.savedVersion; }
static void freshVersion() {
  E.version = E.nextVersion++;
  E.savedVersion = E.version;
}
static std::string fileStem(const std::string& p) {
  std::string s = p.substr(p.find_last_of('/') + 1);
  return s.substr(0, s.find('.'));
}

void noteRecentScene(const std::string& path) {
  if (path.empty() || path.find("/autosave/") != std::string::npos || path.rfind(paths::user(), 0) == 0) return;
  std::string key = "recentScenes:" + paths::projectName();
  json r = settings().value(key, json::array());
  json out = json::array({path});
  for (auto& p : r)
    if (p.is_string() && p.get<std::string>() != path && out.size() < 12) out.push_back(p);
  settings()[key] = out;
}

// ---- tabs -----------------------------------------------------------------------------------------------------------
static void stashActive(bool keepScene) {   // the live scene and its editor state -> its tab
  if (E.tabs.empty()) return;
  undoFinalize();
  Scene& sc = engine().scene;
  SceneTab& t = cur();
  t.path = sc.path;
  t.name = sc.name;
  if (keepScene) {   // (a tab kept in memory: baked terrain by reference)
    SaveScope mem(SaveFor::Memory);
    t.snapshot = sc.save();
  }
  t.undo = std::move(E.undo);
  t.redo = std::move(E.redo);
  E.undo.clear();
  E.redo.clear();
  t.version = E.version;
  t.savedVersion = E.savedVersion;
  t.selection = E.selection;
  syncCamToFrame();
  t.camSet = true;
  t.camFrame = E.camFrame;
  t.camLocal = E.camLocal;
  t.camLocalRot = E.camLocalRot;
}
static bool activate(SceneTab& t) {   // the tab's scene becomes the live one
  Engine& en = engine();
  if (en.playing()) en.stop();
  if (!t.snapshot.is_null()) {
    en.scene.clear();
    en.scene.load(t.snapshot);
    en.scene.path = t.path;
    t.snapshot = json();
  } else if (!t.path.empty()) {
    if (!en.loadScene(t.path)) return false;
  }
  E.undo = std::move(t.undo);
  E.redo = std::move(t.redo);
  t.undo.clear();
  t.redo.clear();
  if (t.version == 0) freshVersion();
  else E.version = t.version, E.savedVersion = t.savedVersion;
  selectSet(t.selection);
  if (t.camSet) {
    E.camFrame = t.camFrame;
    E.camLocal = t.camLocal;
    E.camLocalRot = t.camLocalRot;
    camFromFrame();
  }
  return true;
}

bool switchSceneTab(int i) {
  if (i < 0 || i >= (int)E.tabs.size() || i == E.activeTab) return i == E.activeTab;
  int prev = E.activeTab;
  stashActive(true);
  E.activeTab = i;
  if (!activate(cur())) {   // the file is gone: back to where we were
    toast("Could not open " + cur().path, 3);
    E.tabs.erase(E.tabs.begin() + i);
    E.activeTab = prev > i ? prev - 1 : prev;
    activate(cur());
    return false;
  }
  E.selectTab = E.activeTab;
  noteRecentScene(engine().scene.path);
  return true;
}

bool openSceneTab(const std::string& pathIn) {
  std::error_code ec;
  std::string path = std::filesystem::weakly_canonical(pathIn, ec).string();
  if (ec || path.empty()) path = pathIn;
  if (!fileExists(path)) {
    toast("No such scene: " + pathIn, 3);
    return false;
  }
  for (int i = 0; i < (int)E.tabs.size(); i++)
    if (E.tabs[i].path == path) return switchSceneTab(i);
  if (E.tabs.empty()) return engine().loadScene(path);
  int prev = E.activeTab;
  stashActive(true);
  SceneTab t;
  t.uid = g_nextUid++;
  t.path = path;
  t.name = fileStem(path);
  E.tabs.push_back(std::move(t));
  E.activeTab = (int)E.tabs.size() - 1;
  if (!activate(cur())) {
    E.tabs.pop_back();
    E.activeTab = prev;
    activate(cur());
    toast("Could not load " + path, 3);
    return false;
  }
  freshVersion();
  E.selectTab = E.activeTab;
  noteRecentScene(path);
  return true;
}

void newSceneTab(const std::string& tmpl) {
  Engine& en = engine();
  if (en.playing()) en.stop();
  stashActive(true);
  SceneTab t;
  t.uid = g_nextUid++;
  E.tabs.push_back(std::move(t));
  E.activeTab = (int)E.tabs.size() - 1;
  Scene& sc = en.scene;
  selectOnly(0);
  if (tmpl == "space") en.newSystem(en.galaxy.homeStar());
  else if (tmpl == "random") runCommand("scene.system random");
  else if (tmpl == "empty") {
    buildEmptyWorld(sc);
    en.editorCam.pos = dvec3(6, 4, 9);   // looking at the origin, level
    en.editorCam.rot = glm::quatLookAt(glm::normalize(dvec3(0, 0.5, 0) - en.editorCam.pos), dvec3(0, 1, 0));
  } else {
    buildFlatWorld(sc, (u64)(nowSeconds() * 1000) % 100000 + 1);
    for (auto& [id, e] : sc.entities())   // the camera over the new land
      if (e->get<Terrain>()) {
        runCommand(strf("cam.goto %u 25", id));
        break;
      }
  }
  // a name no other tab has
  std::string base = tmpl == "empty" ? "Empty scene" : tmpl == "flat" ? "Flat world" : sc.name;
  std::string nm = base;
  for (int k = 2;; k++) {
    bool clash = false;
    for (int i = 0; i < (int)E.tabs.size(); i++)
      if (i != E.activeTab && E.tabs[i].name == nm) clash = true;
    if (!clash && !fileExists(paths::projectFile("scenes/" + nm + ".json"))) break;
    nm = base + " " + std::to_string(k);
  }
  sc.name = nm;
  sc.path.clear();
  cur().name = nm;
  cur().path.clear();
  E.undo.clear();
  E.redo.clear();
  freshVersion();
  E.selectTab = E.activeTab;
}

bool closeSceneTab(int i, bool force) {
  if (i < 0 || i >= (int)E.tabs.size()) return false;
  if (!force && tabDirty(i)) {
    E.closePrompt = i;
    return false;
  }
  if (E.tabs.size() == 1) {   // the last one: a fresh scene takes its place
    newSceneTab(engine().project.value("template", std::string("flat")) == "empty" ? "empty" : "flat");
    E.tabs.erase(E.tabs.begin());
    E.activeTab = 0;
    E.selectTab = 0;
    return true;
  }
  if (i == E.activeTab) {
    int next = i + 1 < (int)E.tabs.size() ? i + 1 : i - 1;
    stashActive(false);
    E.activeTab = next;
    activate(cur());
    noteRecentScene(engine().scene.path);
  }
  E.tabs.erase(E.tabs.begin() + i);
  if (E.activeTab > i) E.activeTab--;
  E.selectTab = E.activeTab;
  return true;
}

// ---- saving ---------------------------------------------------------------------------------------------------------
static std::string defaultPath(const std::string& name) { return paths::projectFile("scenes/" + name + ".json"); }

bool saveActiveScene(const std::string& pathOverride) {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (en.playing()) {
    toast("Stop playing to save the scene (Play changes are put back on Stop)", 2);
    return false;
  }
  std::string p = pathOverride;
  if (p.empty()) p = sc.path;
  if (p.empty() || p.rfind(paths::user(), 0) == 0) p = defaultPath(sc.name);   // never into a backup or the user folder
  if (!en.saveScene(p)) {
    toast("Could not save " + p, 3);
    return false;
  }
  E.savedVersion = E.version;
  if (!E.tabs.empty()) {
    cur().path = sc.path;
    cur().name = sc.name;
  }
  noteRecentScene(sc.path);
  std::error_code ec;   // the backup is not needed any more
  std::filesystem::remove(paths::userFile("autosave/" + paths::projectName() + "/" + sc.name + ".json"), ec);
  toast("Saved " + p.substr(p.find_last_of('/') + 1), 1);
  return true;
}

bool saveAllScenes() {
  bool ok = true;
  for (int i = 0; i < (int)E.tabs.size(); i++) {
    if (!tabDirty(i) && !(i == E.activeTab && engine().scene.path.empty())) continue;
    if (i == E.activeTab) {
      ok &= saveActiveScene();
      continue;
    }
    SceneTab& t = E.tabs[i];
    if (t.snapshot.is_null()) continue;   // never loaded: nothing changed
    std::string p = t.path.empty() || t.path.rfind(paths::user(), 0) == 0 ? defaultPath(t.name) : t.path;
    if (saveJson(p, t.snapshot)) {
      t.path = p;
      t.savedVersion = t.version;
      noteRecentScene(p);
    } else ok = false;
  }
  if (ok) toast("Saved all scenes", 1);
  return ok;
}

// ---- the tab bar (top of the Viewport) ------------------------------------------------------------------------------
void sceneTabBar() {
  if (E.tabs.empty()) return;
  int wantSwitch = -1, wantClose = -1;
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 3));
  if (ImGui::BeginTabBar("##scenes", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_TabListPopupButton)) {
    for (int i = 0; i < (int)E.tabs.size(); i++) {
      SceneTab& t = E.tabs[i];
      bool open = true;
      std::string label = (t.name.empty() ? std::string("Untitled") : t.name) + "###scene" + std::to_string(t.uid);
      ImGuiTabItemFlags fl = (tabDirty(i) ? ImGuiTabItemFlags_UnsavedDocument : 0) | (E.selectTab == i ? ImGuiTabItemFlags_SetSelected : 0);
      if (ImGui::BeginTabItem(label.c_str(), &open, fl)) {
        if (i != E.activeTab && E.selectTab < 0) wantSwitch = i;
        ImGui::EndTabItem();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s%s", t.path.empty() ? "(not saved yet)" : t.path.c_str(), tabDirty(i) ? "\nunsaved changes" : "");
      if (!open) wantClose = i;
    }
    if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) ImGui::OpenPopup("newscene");
    if (ImGui::BeginPopup("newscene")) {
      if (ImGui::MenuItem("Flat world")) newSceneTab("flat");
      if (ImGui::MenuItem("Empty (ground and a box)")) newSceneTab("empty");
      if (ImGui::MenuItem("Star system (home)")) newSceneTab("space");
      ImGui::Separator();
      for (auto& f : listDir(paths::projectFile("scenes")))
        if (f.ends_with(".json") && ImGui::MenuItem(("Open " + f).c_str())) openSceneTab(paths::projectFile("scenes/" + f));
      ImGui::EndPopup();
    }
    ImGui::EndTabBar();
  }
  ImGui::PopStyleVar();
  E.selectTab = -1;
  if (wantSwitch >= 0) switchSceneTab(wantSwitch);
  if (wantClose >= 0) closeSceneTab(wantClose, false);
}

void menuRecent() {
  if (!ImGui::BeginMenu("Open recent")) return;
  json r = settings().value("recentScenes:" + paths::projectName(), json::array());
  if (r.empty()) ImGui::TextDisabled("(none yet)");
  for (auto& p : r) {
    if (!p.is_string()) continue;
    std::string s = p.get<std::string>();
    bool ok = fileExists(s);
    if (ImGui::MenuItem(fileStem(s).c_str(), nullptr, false, ok)) openSceneTab(s);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.c_str());
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Clear the list")) settings()["recentScenes:" + paths::projectName()] = json::array();
  ImGui::EndMenu();
}

// ---- per frame: tabs follow the engine, autosave, the close prompt --------------------------------------------------
int writeBackups() {   // every scene with unsaved changes -> <user>/autosave/<project>/<scene>.json
  Engine& en = engine();
  E.lastAutosave = nowSeconds();
  std::string dir = paths::userFile("autosave/" + paths::projectName() + "/");
  int n = 0;
  for (int i = 0; i < (int)E.tabs.size(); i++) {
    if (!tabDirty(i)) continue;
    if (i == E.activeTab) n += saveJson(dir + en.scene.name + ".json", en.scene.save());
    else if (!E.tabs[i].snapshot.is_null()) n += saveJson(dir + E.tabs[i].name + ".json", E.tabs[i].snapshot);
  }
  if (n) toast(strf("Autosaved a backup of %d scene%s", n, n > 1 ? "s" : ""), 0);
  return n;
}
static void autosave() {
  double every = settings().value("autosaveSeconds", 120.0);
  if (every <= 0 || engine().playing() || nowSeconds() - E.lastAutosave < every) return;
  writeBackups();
}

void scenesFrame() {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (E.tabs.empty()) return;
  SceneTab& t = cur();
  if (!en.playing()) {   // the scene was loaded, saved or replaced by someone else (a command, an agent)
    if (sc.path != t.path) {
      if (!sc.path.empty()) E.savedVersion = E.version;   // a file was just loaded or written
      t.path = sc.path;
      noteRecentScene(sc.path);
    }
    t.name = sc.name;
  }
  if (E.lastAutosave == 0) E.lastAutosave = nowSeconds();
  autosave();
  static std::string title;
  std::string want = "Kosmos - " + sc.name + (sceneDirty() ? " *" : "") + " - " + en.project.value("name", paths::projectName());
  if (want != title) {
    en.window.setTitle(want);
    title = want;
  }
  if (E.closePrompt >= 0) {
    ImGui::OpenPopup("Unsaved changes##close");
    E.quitPrompt = false;
  }
  static int asking = -1;
  if (E.closePrompt >= 0) asking = E.closePrompt, E.closePrompt = -1;
  if (ImGui::BeginPopupModal("Unsaved changes##close", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (asking < 0 || asking >= (int)E.tabs.size()) ImGui::CloseCurrentPopup();
    else {
      ImGui::Text("Save the changes to \"%s\" before closing it?", E.tabs[asking].name.c_str());
      if (ImGui::Button("Save", ImVec2(110, 0))) {
        if (switchSceneTab(asking) && saveActiveScene()) closeSceneTab(E.activeTab, true);
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Don't save", ImVec2(110, 0))) {
        closeSceneTab(asking, true);
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

// ---- start and end of a session -------------------------------------------------------------------------------------
// the tabs of a saved session (restart or crash): `live` is the scene loaded now (the active tab)
static void tabsFromSession(const json& st, const SceneTab& live) {
  int active = st.value("active", 0);
  json tabs = st.value("tabs", json::array());
  bool placed = false;
  for (int i = 0; i < (int)tabs.size(); i++) {
    const json& j = tabs[i];
    if (i == active) {
      if (j.value("dirty", false)) E.savedVersion = 0;
      E.tabs.push_back(live);
      placed = true;
      continue;
    }
    SceneTab t;
    t.uid = g_nextUid++;
    t.path = j.value("path", "");
    t.name = j.value("name", "Untitled");
    if (j.contains("scene")) t.snapshot = j["scene"];
    t.version = E.nextVersion++;
    t.savedVersion = j.value("dirty", false) ? 0 : t.version;
    if (t.snapshot.is_null() && !fileExists(t.path)) continue;
    E.tabs.push_back(std::move(t));
  }
  if (!placed) E.tabs.insert(E.tabs.begin(), live);
  E.activeTab = 0;
  for (int i = 0; i < (int)E.tabs.size(); i++)
    if (E.tabs[i].uid == live.uid) E.activeTab = i;
  if (st.contains("selection") && st["selection"].is_array()) selectSet(st["selection"].get<std::vector<u32>>());
}

json scenesSessionJson() {   // every tab: path, name, unsaved; the unsaved inactive ones with their scene
  Engine& en = engine();
  json st;
  st["project"] = paths::projectName();
  st["active"] = E.activeTab;
  json tabs = json::array();
  for (int i = 0; i < (int)E.tabs.size(); i++) {
    SceneTab& t = E.tabs[i];
    json j{{"path", i == E.activeTab ? en.scene.path : t.path}, {"name", i == E.activeTab ? en.scene.name : t.name}, {"dirty", tabDirty(i)}};
    if (i != E.activeTab && !t.snapshot.is_null() && tabDirty(i)) j["scene"] = t.snapshot;
    tabs.push_back(j);
  }
  st["tabs"] = tabs;
  st["selection"] = E.selection;
  return st;
}

// a saved session (Engine::sessionJson + "tabs": scenesSessionJson) becomes the editor's state: after a crash
void editorRestoreSession(const json& j) {
  Engine& en = engine();
  if (en.playing()) en.stop();
  en.scene.clear();
  en.scene.load(j["scene"]);
  en.scene.path = j.value("path", "");
  en.scene.timeScale = j.value("timeScale", 1.0);
  if (j.contains("cam")) {
    auto& p = j["cam"]["pos"];
    auto& r = j["cam"]["rot"];
    en.editorCam.pos = dvec3(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
    en.editorCam.rot = dquat(r[0].get<double>(), r[1].get<double>(), r[2].get<double>(), r[3].get<double>());
  }
  E.tabs.clear();
  E.undo.clear();
  E.redo.clear();
  SceneTab live;
  live.uid = g_nextUid++;
  live.path = en.scene.path;
  live.name = en.scene.name;
  freshVersion();
  json st = j.value("tabs", json::object());
  if (!st.contains("tabs")) st["tabs"] = json::array({{{"path", live.path}, {"name", live.name}, {"dirty", j.value("dirty", true)}}});
  tabsFromSession(st, live);
  if (j.contains("selection") && j["selection"].is_array()) selectSet(j["selection"].get<std::vector<u32>>());
  E.selectTab = E.activeTab;
}

void scenesInit() {
  Engine& en = engine();
  E.tabs.clear();
  // recent projects: this one first
  json rp = settings().value("recentProjects", json::array());
  std::string me = projectKey(paths::project());   // (polishC) external projects by their path
  json out = json::array({me});
  for (auto& p : rp)
    if (p.is_string() && p.get<std::string>() != me && p.get<std::string>() != paths::projectName() && !resolveProject(p.get<std::string>()).empty() && out.size() < 8)
      out.push_back(p);
  settings()["recentProjects"] = out;

  SceneTab live;
  live.uid = g_nextUid++;
  live.path = en.scene.path;
  live.name = en.scene.name;
  freshVersion();
  // after an engine restart: every tab as it was, unsaved changes included
  json st;
  std::string sf = paths::userFile("session_tabs.json");
  auto& a = en.args;
  bool resumed = std::find(a.begin(), a.end(), "--resume") != a.end() && loadJson(sf, st) && st.value("project", "") == paths::projectName();
  std::error_code ec;
  std::filesystem::remove(sf, ec);
  if (resumed && st.contains("tabs")) {
    tabsFromSession(st, live);
  } else {   // the scenes that were open last time (read from disk when first shown)
    json open = settings().value("openScenes:" + paths::projectName(), json::array());
    bool placed = false;
    for (auto& p : open) {
      if (!p.is_string()) continue;
      std::string path = p.get<std::string>();
      if (path == live.path && !placed) {
        E.tabs.push_back(live);
        placed = true;
        continue;
      }
      if (!fileExists(path)) continue;
      SceneTab t;
      t.uid = g_nextUid++;
      t.path = path;
      t.name = fileStem(path);
      E.tabs.push_back(std::move(t));
    }
    if (!placed) E.tabs.insert(E.tabs.begin(), live);
    for (int i = 0; i < (int)E.tabs.size(); i++)
      if (E.tabs[i].uid == live.uid) E.activeTab = i;
  }
  E.selectTab = E.activeTab;
  noteRecentScene(en.scene.path);
}

void scenesShutdown() {
  Engine& en = engine();
  if (E.tabs.empty()) return;
  json open = json::array();
  for (int i = 0; i < (int)E.tabs.size(); i++) {
    std::string p = i == E.activeTab ? en.scene.path : E.tabs[i].path;
    if (!p.empty() && p.rfind(paths::user(), 0) != 0) open.push_back(p);
  }
  settings()["openScenes:" + paths::projectName()] = open;
  // restarting into this session (engine rebuilt): keep the other tabs, unsaved changes and all
  if (en.restartRequested && fileExists(paths::userFile("session.json"))) saveJson(paths::userFile("session_tabs.json"), scenesSessionJson());
}

// ---- project settings -----------------------------------------------------------------------------------------------
struct RsOpt { const char* name; char kind; size_t off; };
#define RS(n, k) RsOpt{#n, k, offsetof(RenderSettings, n)}
static const RsOpt kRs[] = {RS(skirts, 'b'), RS(atmosphere, 'b'), RS(stars, 'b'), RS(exposure, 'f'), RS(ambient, 'f'), RS(shadows, 'b'),
                            RS(shadowRes, 'i'), RS(shadowDistance, 'f'), RS(cascadeSplit, 'f'), RS(shadowBias, 'f'), RS(shadowSoftness, 'f'),
                            RS(terrainShadowCascades, 'i'), RS(bloom, 'b'), RS(bloomStrength, 'f'), RS(bloomRadius, 'f'), RS(autoExposure, 'b'),
                            RS(exposureKey, 'f'), RS(exposureMinEV, 'f'), RS(exposureMaxEV, 'f'), RS(adaptSpeed, 'f'), RS(fxaa, 'b'),
                            // lighting, sky, anti-aliasing, look (render_lighting.h)
                            RS(quality, 'i'), RS(skyLight, 'b'), RS(skyLightRes, 'i'), RS(lutAtmosphere, 'b'), RS(taa, 'b'),
                            RS(taaSharpness, 'f'), RS(renderScale, 'f'), RS(dynamicResolution, 'b'), RS(gpuBudgetMs, 'f'), RS(ao, 'b'),
                            RS(aoRadius, 'f'), RS(aoStrength, 'f'), RS(aoQuality, 'i'), RS(contactShadows, 'b'), RS(tonemapper, 'i'),
                            RS(agxContrast, 'f'), RS(sunRays, 'b'), RS(sunRaysStrength, 'f'), RS(lensFlare, 'b'), RS(vignette, 'f'),
                            RS(grading, 'b'), RS(heightFog, 'b'), RS(galaxyStars, 'b'), RS(nebula, 'b'), RS(globes, 'b')};
#undef RS
json renderSettingsToJson(const RenderSettings& rs) {   // the look (debug views and wireframe stay out)
  json j = json::object();
  const char* base = (const char*)&rs;
  for (auto& o : kRs) {
    const void* p = base + o.off;
    j[o.name] = o.kind == 'b' ? json(*(const bool*)p) : o.kind == 'i' ? json(*(const int*)p) : json(*(const float*)p);
  }
  return j;
}
void renderSettingsFromJson(RenderSettings& rs, const json& j) {
  if (!j.is_object()) return;
  char* base = (char*)&rs;
  for (auto& o : kRs) {
    auto it = j.find(o.name);
    if (it == j.end() || !it->is_primitive()) continue;
    void* p = base + o.off;
    if (o.kind == 'b') *(bool*)p = it->is_boolean() ? it->get<bool>() : it->get<double>() != 0;
    else if (o.kind == 'i') *(int*)p = (int)it->get<double>();
    else *(float*)p = (float)it->get<double>();
  }
}

void projectSettingsApply() {
  Engine& en = engine();
  json& p = en.project;
  physics().stepRate = (float)std::clamp(p.value("physicsRate", 60.0), 10.0, 1000.0);
  std::string input = p.value("inputFile", std::string("data/input.json"));
  if (input != actions().projectFile) {
    actions().projectFile = input;
    actions().load();
  }
  if (p.contains("render")) renderSettingsFromJson(en.rs, p["render"]);
}

static json g_projOnDisk;   // project.json as last read or written (the panel's unsaved marker)
static std::string g_projOnDiskFor;
bool projectSettingsSave() {
  bool ok = saveJson(paths::projectFile("project.json"), engine().project);
  if (ok) {
    g_projOnDisk = engine().project;
    g_projOnDiskFor = paths::project();
    projectSettingsApply();
    toast("Project settings saved (project.json)", 1);
  } else toast("Could not write project.json", 3);
  return ok;
}

void panelProjectSettings() {
  if (!E.showProjectSettings) return;
  if (ImGui::Begin("Project Settings", &E.showProjectSettings)) {
    Engine& en = engine();
    json& p = en.project;
    if (g_projOnDiskFor != paths::project()) {
      loadJson(paths::projectFile("project.json"), g_projOnDisk);
      g_projOnDiskFor = paths::project();
    }
    bool dirty = g_projOnDisk != p;
    ImGui::TextDisabled("projects/%s/project.json%s", paths::projectName().c_str(), dirty ? "  (unsaved)" : "");
    std::string name = p.value("name", paths::projectName()), desc = p.value("description", std::string());
    if (ImGui::InputText("Name", &name)) p["name"] = name;
    if (ImGui::InputTextMultiline("Description", &desc, ImVec2(-1, 48))) p["description"] = desc;
    ImGui::TextDisabled("template: %s", p.value("template", std::string("?")).c_str());
    std::string start = p.value("startScene", std::string());
    if (ImGui::BeginCombo("Start scene", start.empty() ? "(none: from the template)" : start.c_str())) {
      for (auto& f : listDir(paths::projectFile("scenes")))
        if (f.ends_with(".json") && ImGui::Selectable(f.c_str(), start == "scenes/" + f)) p["startScene"] = "scenes/" + f;
      ImGui::EndCombo();
    }
    ImGui::SeparatorText("Physics");
    bool hasG = p.contains("gravity");
    vec3 g(0, -9.81f, 0);
    if (hasG && p["gravity"].is_array() && p["gravity"].size() == 3) g = vec3(p["gravity"][0].get<float>(), p["gravity"][1].get<float>(), p["gravity"][2].get<float>());
    if (ImGui::Checkbox("Default gravity", &hasG)) {
      if (hasG) p["gravity"] = {g.x, g.y, g.z};
      else p.erase("gravity");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("where no planet pulls and the scene has no World component (off: none)");
    if (hasG) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-1);
      if (ImGui::DragFloat3("##g", &g.x, 0.05f)) p["gravity"] = {g.x, g.y, g.z};
    }
    int rate = (int)p.value("physicsRate", 60.0);
    if (ImGui::SliderInt("Physics rate (Hz)", &rate, 30, 240)) p["physicsRate"] = rate;
    ImGui::SeparatorText("Input");
    std::string inp = p.value("inputFile", std::string("data/input.json"));
    if (ImGui::InputText("Bindings file", &inp)) p["inputFile"] = inp;
    ImGui::SameLine();
    if (ImGui::SmallButton("open")) openDoc(paths::projectFile(inp));
    ImGui::SeparatorText("Render defaults");
    if (p.contains("render")) ImGui::TextDisabled("%d settings saved with the project (the game uses them too)", (int)p["render"].size());
    else ImGui::TextDisabled("none: the engine's defaults");
    if (ImGui::Button("Use the current render settings")) p["render"] = renderSettingsToJson(en.rs);
    ImGui::SameLine();
    if (ImGui::Button("Apply to the view") && p.contains("render")) renderSettingsFromJson(en.rs, p["render"]);
    ImGui::SameLine();
    if (ImGui::Button("Clear") && p.contains("render")) p.erase("render");
    ImGui::SeparatorText("Editor (this machine)");
    float every = settings().value("autosaveSeconds", 120.0f);
    if (ImGui::SliderFloat("Autosave backup every", &every, 0, 600, every <= 0 ? "off" : "%.0f s")) settings()["autosaveSeconds"] = every;
    ImGui::Separator();
    ImGui::BeginDisabled(!dirty);
    if (ImGui::Button("Save", ImVec2(100, 0))) projectSettingsSave();
    ImGui::SameLine();
    if (ImGui::Button("Revert")) p = g_projOnDisk;
    ImGui::EndDisabled();
  }
  ImGui::End();
}

}  // namespace kosmos
