// app.h: the Engine object: one window, one main loop. Kosmos is an engine first: it opens into the editor.
//   Editor: the live editor (editor.cpp). Play runs the game inside the viewport (Stop restores the scene); Run starts
//           the game in its own window (a second process, like an exported game). Engine code rebuilt while it is
//           open -> it saves its session and restarts into the same state; game code rebuilt -> hot-swapped in place.
//   Game:   the game alone, full-window, local players in split-screen views (`kosmos --game`; what an export runs).
// The game module (game/*.cpp -> libkosmos_game.so) is loaded at start and hot-reloaded whenever it is rebuilt; it
// programs against this header (through kosmos.h) and registers behaviours, commands, tools and HUD drawing.
#pragma once
#include "platform.h"
#include "scene.h"

struct ImFont;

namespace kosmos {

enum class Mode : u8 { Editor, Game };

struct LocalPlayer {      // one local player: a camera, a view and an input source (split-screen ready)
  int index = 0;
  int pad = -1;           // gamepad slot, -1 = keyboard and mouse
  u32 entity = 0;
  Camera cam;
  ViewTarget view;
  ivec4 rect{0};          // where its view goes on the window (x, y from bottom-left, w, h)
};

using HudFn = std::function<void(LocalPlayer&, ivec4 rectTopLeft)>;   // draw with ImGui's foreground list

class Engine {
 public:
  Window window;
  Input input;
  Scene scene;
  Galaxy galaxy;
  RenderSettings rs;
  Mode mode = Mode::Editor;
  bool quit = false;
  bool headless = false;
  bool server = false;              // dedicated server (--server): no window, GPU or UI; runServer() drives tick()
  bool release = false;             // a shipped game (--release, set by exported play.sh): no live API, no editor links
  double dt = 0, fps = 0, frameMs = 0, time = 0;
  double fixedDt = 0;               // tests (time.fixed): every frame advances this much, whatever the real time
  u64 frame = 0;
  std::string worldName;            // the save the game plays (user()/worlds/<name>/scene.json)
  ImFont* uiFont = nullptr, *monoFont = nullptr, *bigFont = nullptr;

  // cameras and views
  Camera editorCam;
  ViewTarget editorView;
  std::vector<LocalPlayer> players;
  LocalPlayer& addLocalPlayer(int pad);
  void layoutPlayers(ivec2 area);

  // modes and play
  void setMode(Mode m);
  void play();                     // start play mode (scripts + physics), spawning a player if the scene has none
  void stop();                     // back to the scene as it was when play started
  void resetPlayWorld();           // in play: stop behaviours, drop physics bodies and characters (before a reload)
  bool loadPlayState(const json& sceneJson);   // play this saved state (save games): Stop still restores the edit
  void assignPlayers();            // each local player takes its Player/Character entity ("local" prop), or spawns
  bool playing() const { return scene.playing; }
  bool paused = false;
  bool gameInput = false;          // the game may read keyboard/mouse this frame (not typing in UI, not paused)
  void updatePlay(double dt);      // behaviours + physics (called by game mode and the editor's play mode)
  void drawHud(LocalPlayer& p, ivec4 rectTopLeft);
  u32 spawnPlayer(int local);      // a Player entity on spawnPlanet (else the planet in view), on land, in daylight
  u32 spawnPlanet = 0;
  Character* character(u32 entity, bool create = true);   // engine-owned, survives game-module reloads
  void setCharacter(u32 entity, Character* c);   // swap in another (moved into a ship's world: flight.h); the old one goes
  std::function<Physics*(const Entity&)> characterWorld;  // where new characters are made (null / nullptr: physics())
  std::function<bool(const Entity&)> simulates;   // multiplayer: false = another machine runs its behaviours (net.cpp)

  // projects: one game at a time (projects/<name>/); switching restarts into the other project
  json project;                    // its project.json
  void openProject(const std::string& nameOrDir);
  std::string moduleFile() const;  // build/bin/libgame_<project>.so

  // scenes and worlds
  void newSystem(const StarInfo& star);
  void newWorld(const std::string& name, u64 seed);
  bool saveScene(const std::string& path);
  bool loadScene(const std::string& path);
  bool saveWorld();

  // the game module
  void loadGameModule();
  void reloadGameModule();
  std::string gameModuleStatus;
  void addHud(HudFn fn);           // tagged with the current module (dropped on reload)
  // per-frame hooks for subsystems (audio, network...) and the game module: called after the scene updates, in every
  // mode. Shutdown hooks run before the engine tears down. Both are dropped with their module.
  void addUpdateHook(std::function<void(double dt)> fn);
  void addShutdownHook(std::function<void()> fn);
  void runUpdateHooks(double dt);  // called once per frame after the scene updated and before it is drawn
  // input hooks run right after the frame's input is read, before the editor, the game or behaviours look at it: a
  // subsystem that takes input (the game UI) consumes it there so gameplay does not react too. View hooks draw into a
  // view after the renderer and before it is shown (world-space UI, the game UI); player is null for the editor camera.
  void addInputHook(std::function<void()> fn);
  void addViewHook(std::function<void(ViewTarget& view, const Camera& cam, LocalPlayer* player)> fn);
  void drawViewHooks(ViewTarget& view, const Camera& cam, LocalPlayer* player);

  // focus helpers
  u32 focusPlanet() const;         // the planet the editor camera is nearest
  bool pickRay(const Camera& cam, vec2 ndc, dvec3& origin, dvec3& dir) const;
  bool raycastWorld(dvec3 origin, dvec3 dir, double maxDist, dvec3& hit, dvec3& normal, u32& entity,
                    const std::function<bool(u32)>& skip = nullptr) const;   // skip(id): ignore that entity

  // live collaboration: what an agent (live API) did last, shown in the editor
  std::string agentLast;
  double agentTime = -100;
  // restart into the same session (engine code changed): scene, camera, selection survive
  bool restartRequested = false;
  bool autoRestart = true;
  void requestRestart(const std::string& why);
  json sessionJson();               // the edit-mode scene, camera, selection (restarts, crash reports)
  // run the game in its own window (a child process on the current scene)
  bool runGameWindow();
  bool gameWindowRunning();
  void stopGameWindow();
  // build the game module from inside the editor (then it hot-swaps)
  void buildGame();
  std::atomic<int> building{0};   // 0 idle, 1 building

  int run(int argc, char** argv);
  void tick(double dt);            // one step without input or drawing (the dedicated server's loop)
  std::vector<std::string> args;
  // test hooks
  int smokeFrames = 0;
  std::string smokeShot;
  std::string lastScreenshot;
  bool requestScreenshot(const std::string& path, int view = -1);   // taken at the end of this frame
  void injectInput(int kind, int code, int frames, vec2 delta);     // tests/agents: 0 key, 1 mouse button, 2 look
  // (polishC) the script debugger holds a script at a breakpoint (script_debug.cpp): the world stands still while window
  // events, drawUi (its ImGui), the live API and screenshots go on, until drawUi returns false or the window closes
  void debugPauseLoop(const std::function<bool()>& drawUi);

  struct Impl;
  Impl* impl = nullptr;
 private:
  bool init(int argc, char** argv);
  void shutdown();
  void frameOnce();
  void takeShots(ivec2 ws);   // the screenshots asked for this frame (frameOnce, debugPauseLoop)
  void drawGameUi();
  bool resumeSession();
  void registerCommands();
};
Engine& engine();
bool engineBinariesReady();   // the engine library and program are fully linked and not changing (restarts wait for it)

// projects (project.cpp)
std::vector<std::string> listProjects();
std::string resolveProject(const std::string& nameOrDir);
std::string projectKey(const std::string& dir);   // (polishC) how settings remember it: a name in projects/, else the path
bool isExternalProject(const std::string& dir);   // (polishC) outside the engine's projects/ folder
bool createProject(const std::string& name, const std::string& tmpl);   // tmpl: "flat", "space", "empty", "2d", or data/templates/<key>.json
json projectTemplate(const std::string& key);                           // editor_create.cpp: data/templates/<key>.json (null: none)
void applyProjectTemplate(const json& tmpl, Scene& sc, json& projectJson);   // its items, settings and checklist
void buildFlatWorld(Scene& sc, u64 seed);
void buildEmptyWorld(Scene& sc);
bool exportProject(const std::string& outDir, std::string& err);   // a standalone folder with play.sh (export.cpp)
struct ExportOptions {   // (platform) export.cpp
  std::string out;              // folder (default dist/<project>[-windows])
  std::string target = "host";  // "linux", "windows" (from Linux: the build-win/ cross build), "host"
  bool pack = true;             // data, shaders, assets, project in one data.pak (unpacked on first start)
  bool strip = true;            // strip the program and libraries
  std::string binDir;           // the target's built binaries (default: this program's folder, or build-win/bin)
};
bool exportProject(const ExportOptions& o, std::string& err);
// built-in behaviours (controllers.cpp): "Character" (walk/run/jump, first or third person, keyboard or pad)
void registerBuiltinBehaviours();
// the built-in Character's parts, for a game's own player that should move like it (walk, jetpack, zero-G, mag boots)
void characterControl(Scene& sc, Entity& e, Script& s, double dt);   // input, facing, one step (offline) (update)
void characterCamera(Scene& sc, Entity& e, Script& s, double dt);    // camera, footsteps, landings (lateUpdate)
void registerCharacterMover(const std::string& behaviour);            // predicted online like the Character
void registerToolBehaviours();   // tool_behaviours.cpp: "TerrainTool" (dig/add/flatten/smooth/paint), "BuildTool" (voxel grids)
void registerSceneCamera();
void registerReflectionProbe();    // render_probes.cpp
struct FrameScene;
void sceneCamerasRenderTargets(const FrameScene& fs);   // scene_camera.cpp: Cameras with a target draw into rt:<name>      // scene_camera.cpp: the "Camera" component (a view placed in the scene), cam.through/align
bool sceneCameraActive(int player);   // while playing: that local player sees through a scene Camera
class Engine;
void registerVehicleBehaviours(Engine* en);   // vehicles.cpp: "Car" (drive any Vehicle), "Checkpoint" (trigger example)

// game module ABI (projects/<name>/game/*.cpp implement these)
#define KOSMOS_GAME_API 1
extern "C" {
typedef int (*KosmosGameApiFn)();
typedef void (*KosmosGameLoadFn)(Engine*, bool reload);
typedef void (*KosmosGameUnloadFn)(Engine*);
}

// the editor (editor.cpp)
void editorInit();
void editorFrame();      // draws the whole editor UI and renders its viewport
void editorShutdown();
u32& editorSelection();
// a dockable editor panel from any subsystem or the game module (View menu lists it); dropped with its module
// category: the View menu's group ("Rendering", "Simulation", "Audio", "Online", "Game", "Content", "Diagnostics"...;
// empty: known panels' own, else "Other"). A panel the layout has never seen opens docked as a tab, never floating.
void editorAddPanel(const std::string& name, std::function<void()> draw, const std::string& category = "");
void editorDropModulePanels(int module);
// a viewport tool from any subsystem (spline points, volumes...): runs inside the editor viewport in edit mode, after
// the selection gizmo and before the editor's own picking/brushes; return true when it used the mouse this frame
struct ViewportInfo {
  vec2 min{0}, size{0};      // screen rectangle (ImGui coordinates)
  const Camera* cam = nullptr;
  mat4 view{1}, proj{1};     // camera-relative view and a standard GL projection (what ImGuizmo wants)
  bool hovered = false;
};
void editorAddViewportTool(std::function<bool(const ViewportInfo&)> fn);
u32 spawnAsset(const std::string& path, dvec3 world, u32 hitEntity);   // prefab or model at a world point
bool savePrefab(u32 entity, const std::string& name);                   // projects/<p>/prefabs/<name>.prefab.json
void editorPushUndo(const char* what);   // snapshot the scene before a change
bool editorUndo();
bool editorRedo();
void applyTheme();
// multi-selection: editorSelection() is the active entity (the last one selected); these see and set all of them
std::vector<u32> editorSelectionList();
void editorSelect(const std::vector<u32>& ids);           // the last becomes the active entity
void editorBeginUndoGroup(const std::string& what);       // every change until the matching End is one undo step
void editorEndUndoGroup();
json editorBatch(const json& commands, bool atomic, bool dryRun);   // command lines as one undo step (live API /batch)
void editorToast(const std::string& text, int kind = 0);  // a notification: 0 info, 1 ok, 2 warning, 3 error
bool editorConfirmQuit();                                 // false: unsaved scenes, the editor asks first
// the live API server (live.cpp): HTTP on 127.0.0.1 for tools and AI agents (tools/kctl)
bool liveStart(int port);
void livePump();         // main thread, once per frame
void liveStop();
int livePort();

}  // namespace kosmos
