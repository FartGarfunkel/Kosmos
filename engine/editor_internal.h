// editor_internal.h: what the editor's files share (not for game code; app.h has the public editor API).
//   editor.cpp           state, selection, undo/batches, menus, shortcuts, layout, the frame
//   editor_panels.cpp    Hierarchy (multi-select, rename), Inspector (multi-edit, material overrides), Tools,
//                        Universe, Console, Stats, Render
//   editor_viewport.cpp  camera (fly, frame, bookmarks), picking, box select, gizmos (move/rotate/scale, global/local,
//                        pivot, snapping, surface snap), grid, overlays, the Viewport panel
//   editor_assets.cpp    Assets panel (thumbnails rendered offscreen and cached), Files, Code editor, spawning assets
//   editor_scenes.cpp    scene tabs, recent scenes/projects, unsaved marker, autosave backups, Project Settings
//   editor_extras.cpp    command palette, toasts, clipboard (copy/paste/duplicate), editor commands for agents
//   editor_profiler.cpp  the Profiler panel and profile.* commands
//   editor_problems.cpp  the Problems panel (build, shader, Luau, JSON, missing files...), the Restore prompt after a crash
#pragma once
#include <imgui.h>

#include <deque>

#include "app.h"

namespace kosmos {

enum class Tool : int { Select, Move, Rotate, Scale, Terrain, Build };
inline const char* kToolNames[] = {"Select", "Move", "Rotate", "Scale", "Terrain", "Build"};
constexpr int kToolCount = 6;

// an undo step (editor_undo.cpp): only the entities it touched, before and after, and who made it
struct UndoEntity {
  u32 id = 0;
  json before, after;         // null before: the step made it; null after: the step deleted it
};
struct UndoStep {
  std::string what;
  int author = 0;             // 0 the person at the editor, 1 an AI agent (live API)
  std::string who;            // the agent's name if it gave one
  double time = 0;            // engine time when it was made
  u64 seq = 0;                // its number (history, `undo <n>`)
  std::vector<UndoEntity> ents;
  json headBefore, headAfter; // scene-level settings when they changed (name, star, active frame)
  std::vector<u32> selection; // before the change
  u64 versionBefore = 0, versionAfter = 0;   // unsaved-changes tracking
  json files = json::array();       // files the step wrote (a prefab apply): [{path, before, after}] (undo writes them back)
};

struct Bookmark {
  bool set = false;
  u32 frame = 0;              // the body/terrain the camera rode with
  dvec3 local{0};
  dquat rot{1, 0, 0, 0};
};

struct SceneTab {
  int uid = 0;                // the tab's identity in the tab bar
  std::string path, name;
  json snapshot;              // an inactive tab's scene (null: load `path` when it is activated)
  std::vector<UndoStep> undo, redo;
  u64 version = 0, savedVersion = 0;
  std::vector<u32> selection;
  bool camSet = false;
  u32 camFrame = 0;
  dvec3 camLocal{0};
  dquat camLocalRot{1, 0, 0, 0};
};

struct Toast {
  std::string text;
  int kind = 0;               // 0 info, 1 ok, 2 warning, 3 error
  double born = 0, life = 3.5;
};

struct EditorState {
  // selection: `selected` is the active entity (editorSelection() hands out a reference to it); `selection` holds
  // every selected entity in click order, the active one last
  u32 selected = 0;
  std::vector<u32> selection;
  u32 lastActive = 0;
  Tool tool = Tool::Select;
  // camera: kept in the frame of the body it is near, so it rides along as planets orbit and spin
  u32 camFrame = 0;
  dvec3 camLocal{0};
  dquat camLocalRot{1, 0, 0, 0};
  float camSpeedMul = 1.0f;
  bool viewportHovered = false, viewportFocused = false, looking = false;
  ImVec2 vpMin{0, 0}, vpSize{0, 0};
  Bookmark bookmarks[9];
  // brush
  int brushKind = 0;   // dig add flatten paint
  float brushRadius = 2.5f, brushStrength = 1.0f;
  int brushMaterial = 1;
  int brushShape = 0;
  double lastBrush = 0;
  bool stroking = false;
  dvec3 flattenPoint{0};
  vec3 flattenNormal{0, 1, 0};
  // build
  int gridVoxelIdx = 3;
  int buildMaterial = 0;
  int gridStyle = 0;
  // gizmo
  bool gizmoLocal = false;        // axes: the entity's own (local) or its frame's (global: the planet / flat world)
  bool pivotIndividual = false;   // rotate/scale each entity about itself, else about the selection's centre
  bool snap = false;
  float snapMove = 0.5f, snapRotate = 15.0f, snapScale = 0.1f;
  bool showGrid = true;
  bool surfaceSnap = false, alignToNormal = true;
  bool boxSelecting = false;
  ImVec2 boxStart{0, 0};
  // panels
  bool showHierarchy = true, showInspector = true, showConsole = true, showStats = true, showTools = true, showUniverse = true,
       showRender = true, showDemo = false, showOrbits = true, showFiles = true, showCode = true, showAssets = true,
       showProfiler = false, showProjectSettings = false, showProblems = true, showHistory = false, showGettingStarted = false, showHelp = false;
  std::string consoleInput;
  std::vector<std::string> history;
  int histPos = -1;
  std::vector<std::pair<std::string, int>> consoleLines;   // text, level
  u64 lastLogId = 0;
  bool autoScroll = true;
  char filter[64] = "";
  // undo and unsaved changes
  std::vector<UndoStep> undo, redo;
  u64 version = 0, savedVersion = 0, nextVersion = 1;
  u64 undoSeq = 0;
  bool layoutDone = false;
  // rename (F2)
  u32 renaming = 0;
  std::string renameBuf;
  bool renameFocus = false;
  // universe
  float galaxyRadius = 25;
  std::vector<StarInfo> nearStars;
  u64 nearFor = ~0ULL;
  // assets, files, code
  std::string assetDir;
  struct Doc { std::string path, text, saved; };
  std::vector<Doc> docs;
  int activeDoc = -1;
  // scenes
  std::vector<SceneTab> tabs;
  int activeTab = 0;
  int selectTab = -1;             // make this tab the selected one in the tab bar (next draw)
  int closePrompt = -1;           // a tab with unsaved changes asked to close
  bool quitPrompt = false;
  double lastAutosave = 0;
  // extras
  std::deque<Toast> toasts;
  u64 toastLogId = 0;
  bool paletteOpen = false, paletteFocus = false;
  std::string paletteQuery;
  int paletteSel = 0;
  std::string clipboard;          // fallback when the system clipboard is not available
};
extern EditorState E;

extern const float kGridSizes[6];
extern const char* kGridNames[6];

// editor.cpp
void markChanged();                         // the scene changed outside the undo system (new version)
bool isSelected(u32 id);
void selectOnly(u32 id);                    // 0 = clear
void selectToggle(u32 id);
void selectAdd(u32 id);
void selectSet(const std::vector<u32>& ids);
std::vector<u32> selectionRoots();          // selected entities none of whose ancestors are selected
void syncSelection();
const char* entityIcon(const Entity& e);
struct ExtPanel { std::string name; std::function<void()> draw; bool open = true; int module = 0; std::string category; };
const char* panelCategory(const std::string& name);   // the View menu's group for a panel
std::vector<ExtPanel>& extPanels();
bool* panelFlag(const std::string& name);   // a built-in or added panel's open flag (null: none)
std::vector<std::string> panelNames();
void resetLayout();
void dockFirstTime(const char* name, const char* nextTo);   // before Begin: a panel newer than the saved layout docks
void editorSaveState();                     // panel flags, gizmo/snap options, bookmarks -> settings

// editor_panels.cpp
void panelHierarchy();
void panelInspector();
struct MeshRenderer;
void materialInspector(Scene& sc, Entity* e, MeshRenderer* mr);   // editor_materials.cpp: a MeshRenderer's material asset
void registerMaterialCommands();
void panelTools();
void panelUniverse();
void panelConsole();
void panelStats();
void panelRender();
void startRename(u32 id);

// editor_viewport.cpp
WorldXf frameXf(u32 f);
void syncCamToFrame();
void camFromFrame();
double altitudeOf(dvec3 p, dvec3* upOut = nullptr);
void flyCamera(double dt);
void focusOn(u32 id);
void frameSelection();                      // F: fit the selected entities in view
bool entityBounds(u32 id, dvec3& center, double& radius);   // world bounding sphere (false: a point)
bool mouseRay(dvec3& o, dvec3& d);
bool toScreen(dvec3 world, ImVec2& out);   // a world point -> window pixels in the viewport (false: behind the camera)
void panelViewport();
void drawOverlays();
void bookmarkStore(int slot);
bool bookmarkRecall(int slot);
int dropToSurface(const std::vector<u32>& ids);   // drop onto the ground below (align to its normal if set)
void gizmoKeys();

// editor_assets.cpp
void panelAssets();
void panelFiles();
void panelCode();
void openDoc(const std::string& path);
void openDocAt(const std::string& path, int line, int col = 0);   // the cursor on that line (Problems panel)
void openAsset(const std::string& path);    // scenes open a tab, prefabs/models are placed, the rest opens as text
const char* assetKind(const std::string& file);
void thumbnailsUpdate();                    // render queued thumbnails (start of the editor frame)
void thumbnailsShutdown();
bool thumbnailRender(const std::string& assetPath, const std::string& pngOut, int size);   // now (tests / commands)
std::vector<std::string> projectAssets(); // every spawnable/openable file of the project (palette)
u32 assetThumbnail(const std::string& abs, bool& flipY);   // a model's/prefab's/image's thumbnail texture (0: not yet)

// editor_scenes.cpp
void scenesInit();
void scenesFrame();                         // dirty tracking, external loads, autosave, prompts
void scenesShutdown();
void sceneTabBar();                         // drawn at the top of the Viewport
bool sceneDirty();
bool openSceneTab(const std::string& path);
void newSceneTab(const std::string& tmpl);  // "flat", "empty", "space"
bool switchSceneTab(int index);
bool closeSceneTab(int index, bool force);
bool saveActiveScene(const std::string& pathOverride = "");
bool saveAllScenes();
int writeBackups();                         // autosave now: the backups of every unsaved scene
void menuRecent();
void panelProjectSettings();
void projectSettingsApply();                // project.json -> physics rate, input file, render defaults
bool projectSettingsSave();                 // engine().project -> project.json, then apply
json renderSettingsToJson(const RenderSettings& rs);
void renderSettingsFromJson(RenderSettings& rs, const json& j);
void noteRecentScene(const std::string& path);
json scenesSessionJson();                   // the open tabs (unsaved ones with their scene): restarts, crash sessions
void editorRestoreSession(const json& j);    // Engine::sessionJson + "tabs" -> the live scene and the tabs

// editor_extras.cpp
void toast(const std::string& text, int kind = 0);
void toastsPollLog();
void toastsDraw();
void paletteDraw();
void openPalette(const std::string& prefill = "");
std::string clipboardCopy(bool cut);        // JSON of the selected subtrees (also on the system clipboard)
std::vector<u32> clipboardPaste(const std::string& text);
std::vector<u32> duplicateSelection();
int deleteSelection();
void registerEditorCommands();
void uiInjectPump();                        // ui.* commands: their SDL events, on their frames
int fuzzyScore(const std::string& pattern, const std::string& text);   // -1: no match

// editor_fields.cpp (the inspector's widgets)
bool editField(Component* c, const Field& f);                      // one reflected field (pickers by its hint)
std::string fieldHint(const char* comp, const Field& f);           // Field::hint, else the built-in table
const json& fieldDefaults(const std::string& componentType);      // a fresh component's values (reset to default)
bool resetButton(const char* id, const char* tip);                 // the small round arrow after a changed value
bool assetPicker(const char* label, std::string& value, const std::string& kinds);
bool entityPicker(const char* label, u32& id, bool byName, std::string* name);
bool entityPickActive();                    // the eyedropper waits for a click in the viewport
void entityPickDone(u32 id);                // that click (0: cancelled)
bool editJsonValue(const char* label, json& v, const PropSpec* spec);   // a behaviour setting
bool curveEditor(const char* label, json& pts, float ymin, float ymax);
std::vector<PropSpec> behaviourProps(const std::string& behaviour);    // C++ Behaviour::props or a Luau script's
void scriptSection(Entity* e, Script* s, bool multi, const std::string& filter);
bool assetKindMatch(const std::string& file, const std::string& kinds);   // "model,prefab"...
std::string assetRefPath(const std::string& abs);  // as fields store files: engine-root-relative when inside it
std::vector<std::string> assetFilesOf(const std::string& kinds);

// editor_create.cpp (Create menu, templates, Getting Started)
u32 createItem(const std::string& key);                                 // where the camera looks
u32 createItemAt(const std::string& key, dvec3 world, u32 hitEntity, u32 parent);   // parent: as its child
void createMenuItems(const dvec3* at, u32 hit, u32 parent);            // the items by category, as menus
void createViewportMenu();                  // a quick right-click in the viewport: "Add here"
void registerCreateCommands();
void panelGettingStarted();
void noteHelpOpened();
void applyStartCamera(bool firstRun);       // a template project's first open (or a new user's first start): the camera
std::vector<json> projectTemplates();

// editor_import.cpp (files from the computer: drops, File > Import...)
void importInit();
void importFrame();
void importDialog();
void importFiles(const std::vector<std::string>& files, bool placeThem);
float modelAutoScale(const std::string& abs, std::string* why = nullptr);   // a model's placement scale (units fix-up)
bool modelBounds(const std::string& abs, vec3& lo, vec3& hi);              // a glTF's bounds (m), from its accessors

// test_script.cpp
void registerTestScript();                  // test.run / test.status / test.stop (scripted playtests)

// editor_tools.cpp (the terrain brush: panel, hotkeys, gamepad)
void terrainBrushPanel();
void brushHotkeys();
void padBrushFrame();

// editor_input.cpp
void registerInputPanel();                  // the Input panel (press-to-bind, clash warnings)
void inputPanelFrame();                     // start of the frame: a listening slot takes the keys first

// editor_help.cpp
void panelHelp();
void helpMenu();                            // the Help menu in the menu bar
void helpOpen(const std::string& what);     // a manual page, "reference", or "ref:<search>"
void registerHelpCommands();
json helpReference(const std::string& query);

// editor_undo.cpp
void undoFinalize();                        // close the open step now (before tab switches, undo, agent commands)
void undoFrameEnd();                        // end of the editor frame: the person's step closes when nothing is held
void undoWatchFrame();                      // selection, scene, play changes -> the change feed
bool editorUndoBy(int author);              // -1 anyone's last step, 0 the person's, 1 the agents'
bool editorRedoBy(int author);
bool canUndo();
bool canRedo();
std::string undoLabel(bool redo);           // what Ctrl+Z / Ctrl+Y would do ("AI: set Box...")
void panelHistory();
void registerUndoCommands();                // undo, redo, history, events
void editorSetAuthor(int author, const std::string& who = "");   // live.cpp: 1 while an agent's command runs
int editorAuthor();
void editorEvent(const json& ev);           // add to the change feed
json eventsSince(u64 since, size_t max = 500);
u64 eventsLast();

// editor_problems.cpp
void problemsInit();                        // commands, the crash session writer, a pending Restore prompt
void problemsFrame();                       // read the log, scan the scene, the Restore prompt
void panelProblems();
void problemsBadge();                       // "2 errors" in the Viewport's menu bar
int problemCount(int severity);             // 2 errors, 1 warnings, 0 notes

// scene_camera.cpp (the Camera component's editor side)
void cameraEditorOverlays();                // frustums of the scene's cameras
void cameraPreviewRender(const FrameScene& fs);   // the selected Camera's view, after the editor view
void cameraPreviewDraw(ImVec2 vpMin, ImVec2 vpSize);   // ...shown in the Viewport's corner

// editor_profiler.cpp
void panelProfiler();
void registerProfilerCommands();

std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>>& editorViewportTools();   // editor.cpp
}  // namespace kosmos
