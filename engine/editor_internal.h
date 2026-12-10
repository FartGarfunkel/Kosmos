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
#pragma once
#include <imgui.h>

#include <deque>

#include "app.h"

namespace kosmos {

enum class Tool : int { Select, Move, Rotate, Scale, Terrain, Build };
inline const char* kToolNames[] = {"Select", "Move", "Rotate", "Scale", "Terrain", "Build"};
constexpr int kToolCount = 6;

struct UndoStep {
  std::string what;
  json scene;
  std::vector<u32> selection;
  u64 version = 0;            // the scene version this snapshot is (unsaved-changes tracking)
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
       showProfiler = false, showProjectSettings = false;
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
  int batchDepth = 0;
  bool batchPushed = false;
  std::string batchName;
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
void editorSaveState();                     // panel flags, gizmo/snap options, bookmarks -> settings

// editor_panels.cpp
void panelHierarchy();
void panelInspector();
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
void openAsset(const std::string& path);    // scenes open a tab, prefabs/models are placed, the rest opens as text
const char* assetKind(const std::string& file);
void thumbnailsUpdate();                    // render queued thumbnails (start of the editor frame)
void thumbnailsShutdown();
bool thumbnailRender(const std::string& assetPath, const std::string& pngOut, int size);   // now (tests / commands)
std::vector<std::string> projectAssets(); // every spawnable/openable file of the project (palette)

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

// editor_profiler.cpp
void panelProfiler();
void registerProfilerCommands();

std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>>& editorViewportTools();   // editor.cpp
}  // namespace kosmos
