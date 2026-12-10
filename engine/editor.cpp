// editor.cpp: the live editor's core: state, selection (multi-select, the active entity last), undo with grouped
// steps and unsaved-changes versions, menus, shortcuts, the dock layout and the frame. The panels live in editor_*.cpp
// (see editor_internal.h). Everything edits the running scene directly (no compile, no reload): change a planet's
// mountains and its chunks rebuild while you look at them. Play runs the game in the viewport; Stop restores the
// scene. The same scene is reachable from the console and the live API (commands), so a person and an AI agent can
// work on it at the same time.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"
#include "mods.h"
#include "prefabs.h"
#include "script.h"

namespace kosmos {

EditorState E;
const float kGridSizes[6] = {0.025f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
const char* kGridNames[6] = {"2.5 cm", "5 cm", "10 cm", "25 cm", "50 cm", "1 m"};

// ---- selection ------------------------------------------------------------------------------------------------------
u32& editorSelection() { return E.selected; }
std::vector<u32> editorSelectionList() {
  syncSelection();
  return E.selection;
}
void editorSelect(const std::vector<u32>& ids) { selectSet(ids); }

bool isSelected(u32 id) { return id && std::find(E.selection.begin(), E.selection.end(), id) != E.selection.end(); }
static void setActive() {
  E.selected = E.selection.empty() ? 0 : E.selection.back();
  E.lastActive = E.selected;
}
void selectOnly(u32 id) {
  E.selection.clear();
  if (id && engine().scene.get(id)) E.selection.push_back(id);
  setActive();
}
void selectToggle(u32 id) {
  if (!id) return;
  auto it = std::find(E.selection.begin(), E.selection.end(), id);
  if (it != E.selection.end()) E.selection.erase(it);
  else if (engine().scene.get(id)) E.selection.push_back(id);
  setActive();
}
void selectAdd(u32 id) {
  if (!id || !engine().scene.get(id)) return;
  std::erase(E.selection, id);
  E.selection.push_back(id);   // the newest is the active one
  setActive();
}
void selectSet(const std::vector<u32>& ids) {
  E.selection.clear();
  for (u32 id : ids)
    if (engine().scene.get(id) && !isSelected(id)) E.selection.push_back(id);
  setActive();
}
// someone else changed editorSelection() (a command, the game, a spawn): follow it; drop entities that are gone
void syncSelection() {
  Scene& sc = engine().scene;
  if (E.selected != E.lastActive) {
    if (isSelected(E.selected)) {
      std::erase(E.selection, E.selected);
      E.selection.push_back(E.selected);
    } else {
      E.selection.clear();
      if (E.selected) E.selection.push_back(E.selected);
    }
  }
  std::erase_if(E.selection, [&](u32 id) { return !sc.get(id); });
  setActive();
}
std::vector<u32> selectionRoots() {
  syncSelection();   // (a command may have set editorSelection() a moment ago)
  Scene& sc = engine().scene;
  std::vector<u32> r;
  for (u32 id : E.selection) {
    bool under = false;
    for (Entity* p = sc.get(id) ? sc.get(sc.get(id)->parent) : nullptr; p && !under; p = sc.get(p->parent)) under = isSelected(p->id);
    if (!under && sc.get(id)) r.push_back(id);
  }
  return r;
}

const char* entityIcon(const Entity& e) {
  if (const PrefabLink* l = e.get<PrefabLink>(); l && !l->path.empty()) return "P ";   // a prefab instance (prefab_live.cpp)
  return e.get<Star>() ? "* " : e.get<Terrain>() ? "o " : e.get<Body>() ? "O " : e.get<Grid>() ? "# " : e.get<Script>() ? "@ " : e.get<RigidBody>() ? "[] " : "- ";
}

// ---- panels added by other subsystems (audio mixer, network, navigation...) without touching the editor -------------
std::vector<ExtPanel>& extPanels() {
  static std::vector<ExtPanel> v;
  return v;
}
// Subsystem panels start closed (View opens one, docked as a tab in its group's place): open by default, the twenty or
// so of them squeezed into the right dock as unreadable tabs. Layouts saved before that (no "editorPanelsV") had every
// one marked open by that default; they are read as closed once, the person's built-in panels as they were.
static constexpr int kPanelsVersion = 2;
static json& savedPanels() {
  static json j = [] {
    json s = settings().value("editorPanels:" + paths::projectName(), json::object());
    if (s.is_object() && s.value("editorPanelsV", 0) < kPanelsVersion) {
      json kept = json::object();
      for (const char* n : {"Hierarchy", "Inspector", "Tools", "Universe", "Console", "Stats", "Render", "Files", "Assets", "Code", "Profiler",
                            "Project Settings", "Problems", "History", "Getting Started", "Help"})
        if (s.contains(n)) kept[n] = s[n];
      s = kept;
    }
    return s;
  }();
  return j;
}
// the View menu's groups (a panel can name its own when it is added)
const char* panelCategory(const std::string& name) {
  static const std::pair<const char*, const char*> known[] = {
      {"Hierarchy", "Scene"},       {"Inspector", "Scene"},      {"Tools", "Scene"},          {"Universe", "Scene"},
      {"Assets", "Content"},        {"Files", "Content"},        {"Code", "Content"},         {"Scripts", "Content"},
      {"Render", "Rendering"},      {"Rendering", "Rendering"},  {"Particles", "Rendering"},  {"VFX", "Rendering"},
      {"Physics", "Simulation"},    {"Navigation", "Simulation"}, {"Animation", "Simulation"}, {"Voxels", "Simulation"},
      {"Audio", "Audio"},           {"Network", "Online"},       {"Input", "Game"},           {"Saves", "Game"},
      {"UI", "Game"},               {"Console", "Diagnostics"},  {"Stats", "Diagnostics"},    {"Profiler", "Diagnostics"},
      {"Tile Palette", "2D"},        {"Tileset", "2D"},           {"Project Settings", "Project"}, {"Problems", "Diagnostics"},
      {"History", "Scene"},         {"Getting Started", "Help"},  {"Help", "Help"}};
  for (auto& p : extPanels())
    if (p.name == name && !p.category.empty()) return p.category.c_str();
  for (auto& [n, c] : known)
    if (name == n) return c;
  return "Other";
}
// viewport tools added by subsystems (spline points...): they get the viewport first and say whether they used it
std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>>& editorViewportTools() {
  static std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>> v;
  return v;
}
void editorAddViewportTool(std::function<bool(const ViewportInfo&)> fn) { editorViewportTools().push_back({currentModule(), std::move(fn)}); }
void editorAddPanel(const std::string& name, std::function<void()> draw, const std::string& category) {
  auto& v = extPanels();
  std::erase_if(v, [&](auto& p) { return p.name == name; });
  bool open = savedPanels().is_object() ? savedPanels().value(name, false) : false;   // (closed until View opens it)
  v.push_back({name, std::move(draw), open, currentModule(), category});
}
void editorDropModulePanels(int module) {
  std::erase_if(extPanels(), [&](auto& p) { return p.module == module; });
  std::erase_if(editorViewportTools(), [&](auto& t) { return t.first == module; });
}

static const std::pair<const char*, bool EditorState::*> kPanels[] = {
    {"Hierarchy", &EditorState::showHierarchy}, {"Inspector", &EditorState::showInspector}, {"Tools", &EditorState::showTools},
    {"Universe", &EditorState::showUniverse},   {"Console", &EditorState::showConsole},     {"Stats", &EditorState::showStats},
    {"Render", &EditorState::showRender},       {"Files", &EditorState::showFiles},         {"Assets", &EditorState::showAssets},
    {"Code", &EditorState::showCode},           {"Profiler", &EditorState::showProfiler},   {"Project Settings", &EditorState::showProjectSettings},
    {"Problems", &EditorState::showProblems}, {"History", &EditorState::showHistory}, {"Getting Started", &EditorState::showGettingStarted},
    {"Help", &EditorState::showHelp}};
bool* panelFlag(const std::string& name) {
  for (auto& [n, m] : kPanels)
    if (name == n) return &(E.*m);
  for (auto& p : extPanels())
    if (p.name == name) return &p.open;
  return nullptr;
}
std::vector<std::string> panelNames() {
  std::vector<std::string> r;
  for (auto& [n, m] : kPanels) r.push_back(n);
  for (auto& p : extPanels()) r.push_back(p.name);
  return r;
}

void applyTheme() {
  ImGuiStyle& s = ImGui::GetStyle();
  ImGui::StyleColorsDark();
  s.WindowRounding = 6;
  s.FrameRounding = 4;
  s.GrabRounding = 4;
  s.TabRounding = 4;
  s.ScrollbarRounding = 6;
  s.WindowPadding = ImVec2(10, 8);
  s.FramePadding = ImVec2(8, 4);
  s.ItemSpacing = ImVec2(8, 5);
  s.WindowBorderSize = 0;
  ImVec4* c = s.Colors;
  ImVec4 bg(0.075f, 0.085f, 0.11f, 1), panel(0.10f, 0.115f, 0.145f, 1), accent(0.30f, 0.62f, 0.95f, 1), accentDim(0.20f, 0.42f, 0.70f, 1);
  c[ImGuiCol_WindowBg] = bg;
  c[ImGuiCol_ChildBg] = bg;
  c[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.10f, 0.13f, 0.98f);
  c[ImGuiCol_MenuBarBg] = panel;
  c[ImGuiCol_TitleBg] = panel;
  c[ImGuiCol_TitleBgActive] = ImVec4(0.13f, 0.16f, 0.21f, 1);
  c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.20f, 1);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.18f, 0.21f, 0.27f, 1);
  c[ImGuiCol_FrameBgActive] = ImVec4(0.21f, 0.25f, 0.32f, 1);
  c[ImGuiCol_Button] = ImVec4(0.17f, 0.20f, 0.26f, 1);
  c[ImGuiCol_ButtonHovered] = accentDim;
  c[ImGuiCol_ButtonActive] = accent;
  c[ImGuiCol_Header] = ImVec4(0.17f, 0.21f, 0.28f, 1);
  c[ImGuiCol_HeaderHovered] = accentDim;
  c[ImGuiCol_HeaderActive] = accent;
  c[ImGuiCol_Tab] = panel;
  c[ImGuiCol_TabHovered] = accentDim;
  c[ImGuiCol_TabSelected] = ImVec4(0.16f, 0.22f, 0.32f, 1);
  c[ImGuiCol_TabDimmed] = panel;
  c[ImGuiCol_TabDimmedSelected] = ImVec4(0.13f, 0.16f, 0.22f, 1);
  c[ImGuiCol_DockingPreview] = accent;
  c[ImGuiCol_CheckMark] = accent;
  c[ImGuiCol_SliderGrab] = accentDim;
  c[ImGuiCol_SliderGrabActive] = accent;
  c[ImGuiCol_Separator] = ImVec4(0.2f, 0.23f, 0.29f, 1);
  c[ImGuiCol_TextSelectedBg] = ImVec4(0.3f, 0.5f, 0.8f, 0.4f);
}

// ---- editor options that persist (per project): panels, gizmo and snapping (bookmarks: per scene, viewport) -------
static std::string stateKey() { return "editor:" + paths::projectName(); }
static void loadState() {
  json& j = savedPanels();
  if (j.is_object())
    for (auto& [n, m] : kPanels)
      if (j.contains(n)) E.*m = j.value(n, E.*m);
  json s = settings().value(stateKey(), json::object());
  E.gizmoLocal = s.value("gizmoLocal", E.gizmoLocal);
  E.pivotIndividual = s.value("pivotIndividual", E.pivotIndividual);
  E.snap = s.value("snap", E.snap);
  E.snapMove = s.value("snapMove", E.snapMove);
  E.snapRotate = s.value("snapRotate", E.snapRotate);
  E.snapScale = s.value("snapScale", E.snapScale);
  E.showGrid = s.value("showGrid", E.showGrid);
  E.surfaceSnap = s.value("surfaceSnap", E.surfaceSnap);
  E.alignToNormal = s.value("alignToNormal", E.alignToNormal);
  E.camSpeedMul = s.value("camSpeed", E.camSpeedMul);
  // the render settings as this machine's editor last had them (project.json's "render" stays the shipped defaults)
  if (json r = settings().value("render:" + paths::projectName(), json()); r.is_object()) renderSettingsFromJson(engine().rs, r);
}
void editorSaveState() {
  json p = json::object();
  for (auto& [n, m] : kPanels) p[n] = E.*m;
  for (auto& x : extPanels()) p[x.name] = x.open;
  p["editorPanelsV"] = kPanelsVersion;
  settings()["editorPanels:" + paths::projectName()] = p;
  json s;
  s["gizmoLocal"] = E.gizmoLocal;
  s["pivotIndividual"] = E.pivotIndividual;
  s["snap"] = E.snap;
  s["snapMove"] = E.snapMove;
  s["snapRotate"] = E.snapRotate;
  s["snapScale"] = E.snapScale;
  s["showGrid"] = E.showGrid;
  s["surfaceSnap"] = E.surfaceSnap;
  s["alignToNormal"] = E.alignToNormal;
  s["camSpeed"] = E.camSpeedMul;
  settings()[stateKey()] = s;
  settings()["render:" + paths::projectName()] = renderSettingsToJson(engine().rs);
}

static bool g_editorActive = false;   // false in the game alone and the dedicated server

void editorInit() {
  registerInputPanel();     // editor_input.cpp: the game's bindings, press-to-bind with clash warnings
  projectSettingsApply();   // physics rate, input file, render defaults (the game alone uses them too)
  registerEditorCommands();
  registerProfilerCommands();
  registerCreateCommands();
  registerHelpCommands();
  prefabs::registerPrefabs();
  registerMaterialCommands();   // material.* (editor_materials.cpp)   // live prefabs: prefab.* commands, instances follow their files (prefab_live.cpp)
  auto& args = engine().args;
  if (engine().server || std::find(args.begin(), args.end(), "--game") != args.end()) return;   // the game alone: no editor
  g_editorActive = true;
  loadState();
  scenesInit();
  problemsInit();
  importInit();
  // first time on this machine, or a project made from a template: the checklist opens
  bool firstRun = !settings().value("welcomeShown", false);
  E.showGettingStarted = engine().project.value("showGettingStarted", false) || firstRun;
  settings()["welcomeShown"] = true;
  applyStartCamera(firstRun);   // (once per project and machine)
  E.toastLogId = logLastId();
}
void editorShutdown() {
  if (!g_editorActive) return;
  editorSaveState();
  scenesShutdown();
  thumbnailsShutdown();
}

// ---- layout ---------------------------------------------------------------------------------------------------------
// Panels added by subsystems go in as tabs: engine systems next to Stats/Render, content and game panels next to the
// Console. A panel the saved layout has never seen (a new subsystem, a game module's) docks there on first use.
static ImGuiID g_dockSide = 0, g_dockBottom = 0;
static ImGuiID dockOf(const char* window) {
  ImGuiWindow* w = ImGui::FindWindowByName(window);
  return w && w->DockId ? w->DockId : 0;
}
static ImGuiID extDockFor(const std::string& name) {
  std::string c = panelCategory(name);
  bool side = c == "Rendering" || c == "Simulation" || c == "Audio" || c == "Online" || c == "Diagnostics" || c == "2D";
  if (!g_dockSide) g_dockSide = dockOf("Stats") ? dockOf("Stats") : dockOf("Render");
  if (!g_dockBottom) g_dockBottom = dockOf("Console") ? dockOf("Console") : dockOf("Assets");
  ImGuiID id = side ? g_dockSide : g_dockBottom;
  return id ? id : (side ? g_dockBottom : g_dockSide);
}
// a built-in panel newer than the saved layout: docked as a tab next to `nextTo` the first time, never floating
void dockFirstTime(const char* name, const char* nextTo) {
  ImGuiID d = dockOf(nextTo);
  if (!d) d = extDockFor(name);
  if (d) ImGui::SetNextWindowDockID(d, ImGuiCond_FirstUseEver);
}

static void defaultLayout(ImGuiID dock) {
  ImGui::DockBuilderRemoveNode(dock);
  ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dock, ImGui::GetMainViewport()->WorkSize);
  ImGuiID left, right, bottom, center = dock, leftBottom, rightBottom;
  ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.19f, &left, &center);
  ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.27f, &right, &center);
  ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.27f, &bottom, &center);
  ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.45f, &leftBottom, &left);
  ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.3f, &rightBottom, &right);
  ImGui::DockBuilderDockWindow("Viewport", center);
  ImGui::DockBuilderDockWindow("Code", center);
  ImGui::DockBuilderDockWindow("Hierarchy", left);
  ImGui::DockBuilderDockWindow("Files", left);
  ImGui::DockBuilderDockWindow("Tools", leftBottom);
  ImGui::DockBuilderDockWindow("Universe", leftBottom);
  ImGui::DockBuilderDockWindow("Inspector", right);
  ImGui::DockBuilderDockWindow("Project Settings", right);
  ImGui::DockBuilderDockWindow("History", rightBottom);
  ImGui::DockBuilderDockWindow("Getting Started", right);
  ImGui::DockBuilderDockWindow("Render", rightBottom);
  ImGui::DockBuilderDockWindow("Stats", rightBottom);
  ImGui::DockBuilderDockWindow("Console", bottom);
  ImGui::DockBuilderDockWindow("Assets", bottom);
  ImGui::DockBuilderDockWindow("Profiler", bottom);
  ImGui::DockBuilderDockWindow("Problems", bottom);
  ImGui::DockBuilderDockWindow("Help", bottom);
  g_dockSide = rightBottom;
  g_dockBottom = bottom;
  for (auto& p : extPanels()) ImGui::DockBuilderDockWindow(p.name.c_str(), extDockFor(p.name));   // subsystems' panels: tabs
  ImGui::DockBuilderFinish(dock);
}
static bool g_forceLayout = false;
void resetLayout() {
  E.layoutDone = false;
  g_forceLayout = true;
}

// ---- menus ----------------------------------------------------------------------------------------------------------
static void menuBar() {
  Engine& en = engine();
  if (!ImGui::BeginMainMenuBar()) return;
  static bool openSaveAs = false;
  if (ImGui::BeginMenu("File")) {
    if (ImGui::BeginMenu("New scene")) {
      if (ImGui::MenuItem("Flat world", "Ctrl+N")) newSceneTab("flat");
      if (ImGui::MenuItem("Empty (ground and a box)")) newSceneTab("empty");
      if (ImGui::MenuItem("Star system (home)")) newSceneTab("space");
      if (ImGui::MenuItem("Star system (random)")) newSceneTab("random");
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Open scene")) {
      for (auto& f : listDir(paths::projectFile("scenes")))
        if (f.ends_with(".json") && ImGui::MenuItem(f.c_str())) openSceneTab(paths::projectFile("scenes/" + f));
      ImGui::EndMenu();
    }
    menuRecent();
    ImGui::Separator();
    if (ImGui::MenuItem("Import...")) importDialog();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy models, pictures, sounds, scripts... into the project (or drag them onto the window)");
    ImGui::Separator();
    if (ImGui::MenuItem("Save scene", "Ctrl+S")) saveActiveScene();
    if (ImGui::MenuItem("Save scene as...")) openSaveAs = true;
    if (ImGui::MenuItem("Save all", "Ctrl+Shift+S")) saveAllScenes();
    if (ImGui::MenuItem("Close scene", "Ctrl+W")) closeSceneTab(E.activeTab, false);
    ImGui::Separator();
    if (ImGui::BeginMenu("Replace this scene with")) {
      if (ImGui::MenuItem("A new flat world")) runCommand("world.flat");
      if (ImGui::MenuItem("The home star system")) runCommand("scene.system home");
      if (ImGui::MenuItem("A random star system")) runCommand("scene.system random");
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Recover autosave backup")) {
      std::string dir = paths::userFile("autosave/" + paths::projectName());
      auto files = listDir(dir);
      if (files.empty()) ImGui::TextDisabled("(no backups)");
      for (auto& f : files)
        if (ImGui::MenuItem(f.c_str())) {
          if (openSceneTab(dir + "/" + f)) {
            en.scene.path.clear();   // a backup: saving asks for the real place (scenes/<name>.json)
            E.tabs[E.activeTab].path.clear();
            toast("Backup opened: save it to keep it", 0);
          }
        }
      ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Screenshot (view)")) runCommand("screenshot");
    if (ImGui::MenuItem("Restart engine (keeps the session)")) en.requestRestart("from the menu");
    if (ImGui::MenuItem("Quit")) {
      if (editorConfirmQuit()) en.quit = true;
    }
    ImGui::EndMenu();
  }
  static char newName[64] = "My Game";
  static int newTmpl = 0;
  bool openNew = false;
  if (ImGui::BeginMenu("Project")) {
    ImGui::TextDisabled("Open: %s", en.project.value("name", paths::projectName()).c_str());
    if (ImGui::MenuItem("Project settings...")) {
      E.showProjectSettings = true;
      ImGui::SetWindowFocus("Project Settings");
    }
    ImGui::Separator();
    json recent = settings().value("recentProjects", json::array());
    for (auto& p : listProjects()) {
      json pj;
      loadJson(paths::root() + "/projects/" + p + "/project.json", pj);
      bool cur = p == paths::projectName() && !isExternalProject(paths::project());   // (polishC) (an external one of the same folder name)
      if (ImGui::MenuItem((pj.value("name", p) + "##" + p).c_str(), cur ? "open" : nullptr, cur, !cur)) en.openProject(p);
      if (ImGui::IsItemHovered() && pj.contains("description")) ImGui::SetTooltip("%s", pj["description"].get<std::string>().c_str());
    }
    // (polishC) external projects (outside projects/): listed here too, by their name, with the folder
    for (auto& r : recent) {
      std::string p = r.is_string() ? r.get<std::string>() : "";
      if (!isAbsPath(p) || resolveProject(p).empty()) continue;
      json pj;
      loadJson(p + "/project.json", pj);
      bool cur = p == projectKey(paths::project());
      if (ImGui::MenuItem((pj.value("name", std::filesystem::path(p).filename().string()) + "  (external)##" + p).c_str(), cur ? "open" : nullptr, cur, !cur)) en.openProject(p);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", p.c_str());
    }
    if (recent.size() > 1 && ImGui::BeginMenu("Recent projects")) {
      for (auto& r : recent) {
        std::string p = r.get<std::string>();
        bool cur = p == projectKey(paths::project());
        json pj;
        if (isAbsPath(p)) loadJson(p + "/project.json", pj);
        std::string label = isAbsPath(p) ? pj.value("name", p) + "  (" + p + ")" : p;
        if (ImGui::MenuItem((label + "##r" + p).c_str(), cur ? "open" : nullptr, cur, !cur)) en.openProject(p);
      }
      ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("New project...")) openNew = true;
    mods::editorMenu();   // (polishC) Export Mod: pack the project's mods/<id>/ (mods.cpp)
    if (ImGui::BeginMenu("Export (standalone build)")) {   // (platform) export.cpp: dist/<project>[-windows]
      if (ImGui::MenuItem("Linux")) runCommand("project.export linux");
      if (ImGui::MenuItem("Windows")) runCommand("project.export windows");
      ImGui::EndMenu();
    }
    ImGui::EndMenu();
  }
  if (openNew) ImGui::OpenPopup("New project");
  ImGui::SetNextWindowSize(ImVec2(720, 430), ImGuiCond_Appearing);
  if (ImGui::BeginPopupModal("New project", nullptr)) {
    ImGui::InputText("Name", newName, sizeof newName);
    // the gallery: genre templates (data/templates: ready to play, with a checklist), then the plain base worlds
    struct T { std::string key, name, desc; };
    std::vector<T> list;
    for (auto& t : projectTemplates()) list.push_back({t.value("key", ""), t.value("name", ""), t.value("description", "")});
    list.push_back({"flat", "Plain flat world", "An endless smooth voxel world with sea, sky and a day cycle. Nothing else yet."});
    list.push_back({"space", "Plain star system", "A generated star system with smooth voxel planets you can land on."});
    list.push_back({"empty", "Empty stage", "A ground plane and a box: build from scratch."});
    list.push_back({"2d", "2D level", "Sprites, tilemaps, 2D lights and physics, a small platformer level."});
    newTmpl = std::clamp(newTmpl, 0, (int)list.size() - 1);
    ImGui::BeginChild("tmpls", ImVec2(260, -40), ImGuiChildFlags_Borders);
    for (int i = 0; i < (int)list.size(); i++) {
      if (i == (int)list.size() - 4) ImGui::SeparatorText("Plain worlds");
      if (ImGui::Selectable(list[i].name.c_str(), newTmpl == i)) newTmpl = i;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("tdesc", ImVec2(0, -40), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted(list[newTmpl].name.c_str());
    ImGui::Separator();
    ImGui::TextWrapped("%s", list[newTmpl].desc.c_str());
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Makes projects/<name>/ with a scene, an assets folder and game code. It opens ready to Play.");
    ImGui::PopStyleColor();
    ImGui::EndChild();
    if (ImGui::Button("Create and open", ImVec2(200, 0))) {
      std::string dir;
      for (char c : std::string(newName)) dir += std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
      if (createProject(newName, list[newTmpl].key)) en.openProject(dir);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  if (openSaveAs) {
    ImGui::OpenPopup("Save scene as");
    openSaveAs = false;
  }
  if (ImGui::BeginPopupModal("Save scene as", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::string nm;
    if (ImGui::IsWindowAppearing()) {
      nm = en.scene.name;
      ImGui::SetKeyboardFocusHere();
    }
    bool go = ImGui::InputText("Name", &nm, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::TextDisabled("projects/%s/scenes/%s.json", paths::projectName().c_str(), nm.c_str());
    if ((ImGui::Button("Save", ImVec2(120, 0)) || go) && !nm.empty()) {
      en.scene.name = nm;
      saveActiveScene(paths::projectFile("scenes/" + nm + ".json"));
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  if (ImGui::BeginMenu("Edit")) {
    std::string ul = undoLabel(false), rl = undoLabel(true);
    if (ImGui::MenuItem(ul.empty() ? "Undo" : ("Undo: " + ul).c_str(), "Ctrl+Z", false, canUndo())) editorUndo();
    if (ImGui::MenuItem(rl.empty() ? "Redo" : ("Redo: " + rl).c_str(), "Ctrl+Y", false, canRedo())) editorRedo();
    if (ImGui::MenuItem("History...", nullptr, &E.showHistory) && E.showHistory) ImGui::SetWindowFocus("History");
    ImGui::Separator();
    bool any = !E.selection.empty() && !en.playing();
    if (ImGui::MenuItem("Cut", "Ctrl+X", false, any)) clipboardCopy(true);
    if (ImGui::MenuItem("Copy", "Ctrl+C", false, !E.selection.empty())) clipboardCopy(false);
    if (ImGui::MenuItem("Paste", "Ctrl+V", false, !en.playing())) clipboardPaste("");
    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, any)) duplicateSelection();
    if (ImGui::MenuItem("Delete", "Del", false, any)) deleteSelection();
    if (ImGui::MenuItem("Rename", "F2", false, E.selected != 0)) startRename(E.selected);
    ImGui::Separator();
    if (ImGui::MenuItem("Select all", "Ctrl+A")) runCommand("selection all");
    if (ImGui::MenuItem("Deselect", "Esc")) selectOnly(0);
    if (ImGui::MenuItem("Frame selection", "F")) frameSelection();
    if (ImGui::MenuItem("Drop to surface", "End", false, any)) dropToSurface(selectionRoots());
    ImGui::Separator();
    if (ImGui::MenuItem("Command palette", "Ctrl+P")) openPalette();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Create")) {   // ready-made objects (data/create): where the camera looks
    createMenuItems(nullptr, 0, 0);
    ImGui::Separator();
    if (ImGui::MenuItem("Empty entity")) {
      editorPushUndo("create");
      selectOnly(en.scene.create("Entity")->id);
      startRename(E.selected);
    }
    ImGui::TextDisabled("Tip: right-click the ground in the view to add things there");
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Assets")) {   // (polishA) Import Pack..., Restyle Pack... (import_pack.cpp)
    void assetsMenu();
    assetsMenu();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    static const char* groups[] = {"Scene", "Content", "Rendering", "Simulation", "2D", "Audio", "Online", "Game", "Diagnostics", "Project", "Help", "Other"};
    std::vector<std::string> names = panelNames();
    for (const char* g : groups) {   // panels by group; a group with one panel is a plain item
      std::vector<std::string> in;
      for (auto& n : names)
        if (strcmp(panelCategory(n), g) == 0) in.push_back(n);
      if (in.empty()) continue;
      if (in.size() == 1) {
        ImGui::MenuItem(in[0].c_str(), nullptr, panelFlag(in[0]));
        continue;
      }
      if (ImGui::BeginMenu(g)) {
        for (auto& n : in) ImGui::MenuItem(n.c_str(), nullptr, panelFlag(n));
        ImGui::EndMenu();
      }
    }
    ImGui::Separator();
    ImGui::MenuItem("Grid", "Shift+G", &E.showGrid);
    ImGui::MenuItem("Snapping", "G", &E.snap);
    ImGui::MenuItem("Orbits", nullptr, &E.showOrbits);
    ImGui::MenuItem("ImGui demo", nullptr, &E.showDemo);
    if (ImGui::MenuItem("Reset layout")) resetLayout();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Game")) {
    if (ImGui::MenuItem("Play", "F5", false, !en.playing())) en.play();
    if (ImGui::MenuItem("Stop", "Shift+F5", false, en.playing())) en.stop();
    if (ImGui::MenuItem("Run in window", "F6")) en.runGameWindow();
    if (ImGui::MenuItem("Build game code", "F7", false, !en.building)) en.buildGame();
    if (ImGui::MenuItem("Reload game module")) en.reloadGameModule();
    ImGui::EndMenu();
  }
  script::toolsMenu();   // tool scripts (tools/*.lua)
  helpMenu();
  bool dirty = sceneDirty();
  ImGui::TextDisabled("   %s  |  %s%s  |  %s", en.project.value("name", paths::projectName()).c_str(), en.scene.name.c_str(), dirty ? " *" : "",
                      en.scene.path.empty() ? "(not saved yet)" : en.scene.path.c_str());
  ImGui::EndMainMenuBar();
}

// ---- keyboard shortcuts ---------------------------------------------------------------------------------------------
static void shortcuts() {
  Engine& en = engine();
  Input& in = en.input;
  ImGuiIO& io = ImGui::GetIO();
  if (E.looking || in.relativeMouse()) return;
  bool ctrl = in.down(SDL_SCANCODE_LCTRL) || in.down(SDL_SCANCODE_RCTRL);
  bool shift = in.down(SDL_SCANCODE_LSHIFT) || in.down(SDL_SCANCODE_RSHIFT);
  bool typing = io.WantTextInput;
  // anywhere (not while typing into a field)
  if (!typing) {
    if (ctrl && in.pressed(SDL_SCANCODE_Z)) shift ? editorRedo() : editorUndo();
    if (ctrl && in.pressed(SDL_SCANCODE_Y)) editorRedo();
    if (ctrl && in.pressed(SDL_SCANCODE_S)) shift ? saveAllScenes() : saveActiveScene();
    if (ctrl && in.pressed(SDL_SCANCODE_P)) openPalette();
    if (ctrl && in.pressed(SDL_SCANCODE_N)) newSceneTab("flat");
    if (ctrl && in.pressed(SDL_SCANCODE_W)) closeSceneTab(E.activeTab, false);
    if (ctrl && in.pressed(SDL_SCANCODE_TAB) && E.tabs.size() > 1)
      switchSceneTab((E.activeTab + (shift ? (int)E.tabs.size() - 1 : 1)) % (int)E.tabs.size());
  }
  if (in.pressed(SDL_SCANCODE_F6)) en.runGameWindow();
  if (in.pressed(SDL_SCANCODE_F7) && !en.building) en.buildGame();
  if (in.pressed(SDL_SCANCODE_F5)) {
    if (shift) en.stop();
    else en.play();
  }
  // scene editing keys: when the viewport or the hierarchy has the user's attention
  if (typing || en.playing()) return;
  bool sceneFocus = E.viewportHovered || E.viewportFocused || !io.WantCaptureKeyboard || !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow);
  if (ImGuiWindow* w = ImGui::GetCurrentContext()->NavWindow) sceneFocus |= strcmp(w->Name, "Hierarchy") == 0 || strcmp(w->Name, "Viewport") == 0;
  if (!sceneFocus) return;
  if (ctrl) {
    if (in.pressed(SDL_SCANCODE_C)) clipboardCopy(false);
    if (in.pressed(SDL_SCANCODE_X)) clipboardCopy(true);
    if (in.pressed(SDL_SCANCODE_V)) clipboardPaste("");
    if (in.pressed(SDL_SCANCODE_D)) duplicateSelection();
    if (in.pressed(SDL_SCANCODE_A)) runCommand("selection all");
    for (int i = 0; i < 9; i++)
      if (in.pressed(SDL_SCANCODE_1 + i)) bookmarkStore(i);
    return;
  }
  for (int i = 0; i < 9; i++)   // (with the terrain brush, 1..5 pick the brush instead)
    if (in.pressed(SDL_SCANCODE_1 + i) && !(E.tool == Tool::Terrain && i < 5)) bookmarkRecall(i);
  static const SDL_Scancode toolKeys[] = {SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, SDL_SCANCODE_T, SDL_SCANCODE_B};
  for (int i = 0; i < kToolCount; i++)
    if (in.pressed(toolKeys[i])) E.tool = (Tool)i;
  if (in.pressed(SDL_SCANCODE_F)) frameSelection();
  if (in.pressed(SDL_SCANCODE_F2) && E.selected) startRename(E.selected);
  if (in.pressed(SDL_SCANCODE_DELETE) && !E.selection.empty()) deleteSelection();
  if (in.pressed(SDL_SCANCODE_END) && !E.selection.empty()) dropToSurface(selectionRoots());
  if (in.pressed(SDL_SCANCODE_ESCAPE) && !E.boxSelecting) selectOnly(0);
  gizmoKeys();
}

// quitting with unsaved scenes asks first (File > Quit, the window's close button)
bool editorConfirmQuit() {
  bool dirty = sceneDirty();
  for (int i = 0; i < (int)E.tabs.size(); i++)
    if (i != E.activeTab && E.tabs[i].version != E.tabs[i].savedVersion) dirty = true;
  if (!dirty || engine().mode != Mode::Editor || engine().headless) return true;
  E.quitPrompt = true;
  return false;
}
static void quitPrompt() {
  if (E.quitPrompt) {
    ImGui::OpenPopup("Unsaved changes##quit");
    E.quitPrompt = false;
  }
  if (ImGui::BeginPopupModal("Unsaved changes##quit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Some scenes have unsaved changes.");
    for (int i = 0; i < (int)E.tabs.size(); i++) {
      bool d = i == E.activeTab ? sceneDirty() : E.tabs[i].version != E.tabs[i].savedVersion;
      if (d) ImGui::BulletText("%s", E.tabs[i].name.c_str());
    }
    if (ImGui::Button("Save all and quit", ImVec2(160, 0))) {
      if (saveAllScenes()) engine().quit = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Quit without saving", ImVec2(160, 0))) {
      engine().quit = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

// ---- the frame ------------------------------------------------------------------------------------------------------
void editorFrame() {
  Engine& en = engine();
  ImGuizmo::BeginFrame();
  uiInjectPump();
  inputPanelFrame();
  syncSelection();
  {
    KPROFILE("thumbnails");
    thumbnailsUpdate();
  }
  ImGuiID dock;
  {
    KPROFILE("editor UI");
    menuBar();
    dock = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
    if (!E.layoutDone) {
      const char* ini = ImGui::GetIO().IniFilename;
      if (g_forceLayout || !ini || !fileExists(ini) || ImGui::DockBuilderGetNode(dock) == nullptr || ImGui::DockBuilderGetNode(dock)->IsLeafNode())
        defaultLayout(dock);
      g_forceLayout = false;
      E.layoutDone = true;
    }
  }
  // camera rides with its body; the user moves it in world space. Moved by someone else since last frame (start-up,
  // a new system, cam.set from the API)? Take that position as it is.
  static bool camValid = false;
  static dvec3 lastPos{0};
  static dquat lastRot{1, 0, 0, 0};
  if (!camValid || en.editorCam.pos != lastPos || en.editorCam.rot != lastRot) syncCamToFrame();
  camFromFrame();
  if (!en.playing()) flyCamera(en.dt);
  syncCamToFrame();
  camValid = true;
  lastPos = en.editorCam.pos;
  lastRot = en.editorCam.rot;
  shortcuts();
  scenesFrame();

  {
    KPROFILE("editor UI");
    panelHierarchy();
    panelInspector();
    panelTools();
    panelUniverse();
    panelConsole();
    panelStats();
    panelRender();
    panelFiles();
    panelAssets();
    panelProfiler();
    panelProjectSettings();
    panelProblems();
    panelHistory();
    panelGettingStarted();
    panelHelp();
    for (auto& p : extPanels())
      if (p.open) {
        if (ImGuiID d = extDockFor(p.name)) ImGui::SetNextWindowDockID(d, ImGuiCond_FirstUseEver);   // never floating on the view
        if (ImGui::Begin(p.name.c_str(), &p.open)) p.draw();
        ImGui::End();
      }
    if (E.showDemo) ImGui::ShowDemoWindow(&E.showDemo);
    panelViewport();
    panelCode();
    paletteDraw();
    quitPrompt();
    toastsPollLog();
    toastsDraw();
    problemsFrame();
    importFrame();
  }
  undoFrameEnd();     // the person's step closes once nothing is held
  undoWatchFrame();   // selection / scene / play changes -> the change feed

  // simulate and render the viewport
  Scene& sc = en.scene;
  if (en.playing()) {
    sc.lodViewers.clear();
    for (auto& p : en.players) sc.lodViewers.push_back(p.cam.pos);
    if (sc.lodViewers.empty()) sc.lodViewers.push_back(en.editorCam.pos);
    {
      KPROFILE("scene update");
      sc.update(en.paused ? 0 : en.dt);
    }
    KPROFILE("play");
    en.updatePlay(en.dt);
  } else {
    sc.lodViewers = {en.editorCam.pos};
    {
      KPROFILE("scene update");
      sc.update(en.dt);
    }
    camFromFrame();   // the planet just moved (it orbits at hundreds of m/s): ride along before drawing
    lastPos = en.editorCam.pos;
    lastRot = en.editorCam.rot;
  }
  {
    KPROFILE("update hooks");
    en.runUpdateHooks(en.dt);   // subsystems (audio, net, nav...) after the world moved, before it is drawn
  }
  KPROFILE("render");
  {
    KPROFILE("overlays");
    drawOverlays();
    cameraEditorOverlays();
  }
  FrameScene fs;
  {
    KPROFILE("build frame");
    sc.buildFrame(fs);
  }
  fs.selected = E.selected;
  KPROFILE("renderer");
  sceneCamerasRenderTargets(fs);   // (render-to-texture cameras first: monitors, minimaps; scene_camera.cpp)
  if (en.playing() && !en.players.empty()) {
    renderer().render(en.players[0].view, en.players[0].cam, fs, en.rs);
    en.drawViewHooks(en.players[0].view, en.players[0].cam, &en.players[0]);   // world-space and player UI
  } else {
    renderer().render(en.editorView, en.editorCam, fs, en.rs);
    en.drawViewHooks(en.editorView, en.editorCam, nullptr);
    cameraPreviewRender(fs);   // a selected Camera entity's view (scene_camera.cpp)
  }
}

}  // namespace kosmos
