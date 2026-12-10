// app.cpp: the Engine: start-up, the main loop, game mode, play/stop, run-in-window, session restart, the game module,
// engine commands.
#include "app.h"
#include "character.h"   // (polishA)
#include "mods.h"
#include "store.h"   // (parity2)
#include "streaming.h"
#include "worldstore.h"
#include "anim.h"
#include "audio.h"
#include "crash.h"
#include "net.h"
#include "physics_components.h"
#include "tween.h"
#include "cursor.h"
#include "http.h"
#include "text.h"
#include "graphics.h"
#include "nav.h"
#include "options.h"
#include "environment.h"
#include "savegame.h"
#include "script.h"
#include "twod.h"
#include "ui.h"
#include "vfx.h"
#include "world.h"
#include "worldgen.h"
#include "voxel_grid.h"
#include "kits.h"
#include "softbody.h"
#include "vehicle_damage.h"
#include "life.h"

#include <SDL.h>
#include <glad/gl.h>
#include <imgui.h>
#include <imgui_internal.h>   // (polishC) debugPauseLoop: is a frame being built
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl2.h>

#include <algorithm>
#include <filesystem>
#include <thread>

namespace kosmos {

struct Engine::Impl {
  Module game;
  KosmosGameUnloadFn unload = nullptr;
  std::vector<std::pair<int, HudFn>> huds;
  std::vector<std::pair<int, std::function<void(double)>>> updates;
  std::vector<std::pair<int, std::function<void()>>> shutdowns;
  std::vector<std::pair<int, std::function<void()>>> inputHooks;
  std::vector<std::pair<int, std::function<void(ViewTarget&, const Camera&, LocalPlayer*)>>> viewHooks;
  std::unordered_map<u32, Character*> chars;
  json playSnapshot;
  Mode playReturn = Mode::Editor;
  double lastModuleCheck = 0;
  struct Shot { std::string path; int view; };
  std::vector<Shot> shots;
  bool gameMenu = false;
  int child = -1;             // the game running in its own window (pid)
  i64 engineMTime = 0, exeMTime = 0;
  double engineChangedAt = 0;
  struct Inject { int kind; int code; int frames; vec2 delta; };   // kind 0 key, 1 mouse button, 2 look
  std::vector<Inject> inject;   // input pressed by tests and agents (input.* commands)
  FileWatcher watcher;
  std::string imguiIni;
};

static const int GAME_MODULE = 1;

Engine& engine() {
  static Engine e;
  return e;
}

// ---- start-up -------------------------------------------------------------------------------------------------------
static std::string argValue(int argc, char** argv, const char* name, const char* def = "") {
  for (int i = 1; i + 1 < argc; i++)
    if (!strcmp(argv[i], name)) return argv[i + 1];
  return def;
}
static bool argFlag(int argc, char** argv, const char* name) {
  for (int i = 1; i < argc; i++)
    if (!strcmp(argv[i], name)) return true;
  return false;
}

static void loadFonts(Engine& e) {
  ImGuiIO& io = ImGui::GetIO();
  float scale = settings().value("uiScale", 1.0f);
  ImFontConfig cfg;
  cfg.OversampleH = 2;
  std::string ui = paths::asset("fonts/Roboto-Medium.ttf"), mono = paths::asset("fonts/NotoSansMono-Medium.ttf");
  e.uiFont = fileExists(ui) ? io.Fonts->AddFontFromFileTTF(ui.c_str(), 16.0f * scale, &cfg) : io.Fonts->AddFontDefault();
  e.monoFont = fileExists(mono) ? io.Fonts->AddFontFromFileTTF(mono.c_str(), 15.0f * scale, &cfg) : e.uiFont;
  e.bigFont = fileExists(ui) ? io.Fonts->AddFontFromFileTTF(ui.c_str(), 44.0f * scale, &cfg) : e.uiFont;
}

bool Engine::init(int argc, char** argv) {
  impl = new Impl();
  for (int i = 0; i < argc; i++) args.push_back(argv[i]);
  paths::init(argc ? argv[0] : nullptr, argValue(argc, argv, "--userdir"));
  crash::install(argc, argv);   // crash.h: a report, the editor's session, and the editor starts again
  // the project: --project, else the last one opened, else the first in projects/
  std::string proj = resolveProject(argValue(argc, argv, "--project"));
  if (proj.empty()) proj = resolveProject(settings().value("lastProject", std::string()));
  if (proj.empty()) {
    auto all = listProjects();
    if (!all.empty()) proj = paths::root() + "/projects/" + all[0];
  }
  if (!proj.empty()) {
    paths::setProject(proj);
    loadJson(paths::projectFile("project.json"), project);
    settings()["lastProject"] = projectKey(proj);   // (polishC) external projects: their path
  }
  mods::startup(argc, argv);   // (polishC) player mods: before any project data loads (mods.cpp)
  KLOG("Kosmos %s | project %s | root %s | user %s", KOSMOS_VERSION, proj.empty() ? "(none)" : paths::projectName().c_str(),
       paths::root().c_str(), paths::user().c_str());
  if (argFlag(argc, argv, "--export")) {   // (platform) kosmos --project P --export DIR [--target linux|windows] [--no-pack] [--no-strip]
    ExportOptions o;
    o.out = argValue(argc, argv, "--export");
    if (o.out.starts_with("--")) o.out.clear();
    o.target = argValue(argc, argv, "--target", "host");
    o.pack = !argFlag(argc, argv, "--no-pack");
    o.strip = !argFlag(argc, argv, "--no-strip");
    std::string err;
    bool ok = exportProject(o, err);
    if (!ok) KERR("export failed: %s", err.c_str());
    fflush(stdout);
    std::_Exit(ok ? 0 : 1);   // (nothing else started: no window, workers or live API)
  }
  smokeFrames = atoi(argValue(argc, argv, "--smoke-frames", "0").c_str());
  smokeShot = argValue(argc, argv, "--smoke-shot");
  int hw = (int)std::thread::hardware_concurrency();
  jobs().start(std::max(2, hw - 3));

  server = argFlag(argc, argv, "--server");
  if (!server) {   // (a dedicated server has no window, GPU or UI)
    std::string size = argValue(argc, argv, "--size", "1600x900");
    int w = 1600, h = 900;
    sscanf(size.c_str(), "%dx%d", &w, &h);
    if (!window.open("Kosmos", w, h, argFlag(argc, argv, "--hidden"))) return false;
    window.setVsync(settings().value("vsync", true));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // the editor layout is per project (layouts/<project>.ini; the first time, a copy of the old shared imgui.ini)
    impl->imguiIni = paths::userFile("layouts/" + (paths::project().empty() ? std::string("default") : paths::projectName()) + ".ini");
    if (std::string old; !fileExists(impl->imguiIni) && readFile(paths::userFile("imgui.ini"), old)) writeFile(impl->imguiIni, old);
    else if (!fileExists(impl->imguiIni)) writeFile(impl->imguiIni, "");
    io.IniFilename = impl->imguiIni.c_str();
    loadFonts(*this);
    applyTheme();
    ImGui_ImplSDL2_InitForOpenGL(window.sdl(), window.glContext());
    ImGui_ImplOpenGL3_Init("#version 450 core");
  }

  materials().load();
  impl->watcher.watch(paths::data("materials.json"), [] { materials().load(); });
  actions().load();
  impl->watcher.watch(paths::data("input.json"), [] { actions().load(); });
  if (!paths::project().empty()) impl->watcher.watch(paths::projectFile("data/input.json"), [] { actions().load(); });
  if (!server && !renderer().init()) KERR("renderer: some shaders failed (see the console); fix and save, they hot-reload");
  physics().init();
  registerBuiltinComponents();
  registerBuiltinBehaviours();
  registerEnvironment();             // environment.h: env::windAt / temperatureAt / weatherAt shared by every system
  registerVehicleBehaviours(this);   // vehicles.cpp: "Car" and "Checkpoint" behaviours, vehicle.* commands, the car HUD
  registerSaveGames();               // savegame.h: save slots, autosave, quick save/load, save.* commands, Saves panel
  if (server) os::setEnv("KOSMOS_AUDIO", "off");   // a dedicated server plays no sound
  registerAudioComponents();   // audio.h: the device and mixer, audio components, audio.* commands, the Audio panel
  registerNetComponents();     // net.h: sessions, replication, the Network panel
  registerPhysicsComponents();
  registerTweens();               // tween.h (parity1): tween::to / Luau tween.* / tween.* commands
  cursor::registerCursors();      // cursor.h (parity1): custom mouse cursors, cursor.* commands
  http::registerHttp();           // http.h (parity1): async HTTP client, http.* commands
  text::registerText();           // text.h (parity1): lang.* (plurals, CSV/PO, missing strings), ime.* commands
  registerGraphicsComponents();   // MeshRenderer, Light, Animator, model./light./anim. commands, Rendering panel
  registerSceneCamera();          // polishC: the Camera component (scene_camera.cpp)
  registerReflectionProbe();      // polishB: the ReflectionProbe component (render_probes.cpp)
  registerVfx();                  // vfx.h: particles, weather, clouds, decals; vfx.* commands; Particles + Weather panels
  registerLighting();             // render.h: Look component (grade, fog), quality presets + first-run benchmark, Lighting panel
  registerNavComponents();
  registerScripting();            // script.h: Luau scripts ("lua:<path>" behaviours), lua/script.* commands, Scripts panel
  registerTwoD();                 // twod.h: sprites, tilemaps, 2D camera/lights/physics (Box2D), platformer, 2D editor
  registerUi();                   // ui.h: game UI (RmlUi documents: HUD, menus, world-space panels), UIDocument, ui.*, UI panel
  registerWorldBuilding();        // world.h: Scatter, Spline, RoadGenerator, floating origin, terrain.heightmap
  registerWorldgen();             // worldgen.h: biomes, strata, ores, caverns, structures, choppable trees
  registerAnimation();            // anim.h: anim graphs (state machines, blend spaces, events, root motion), IK, ragdolls, Animation panel
  registerVoxelTools();   // voxel_grid.h: voxel.* commands, the Voxels panel, destruction and debris each frame
  registerKits();                 // kits.h: interaction, health/damage, items/crafting, stats/effects/dice, water, AI (after scripting and UI)
  registerCharacters();           // (polishA) character.h: modular characters, sockets, the customiser (after the animation system)
  registerSoftBodies();           // softbody.h: SoftBody component (cloth, ropes, jelly, volumes), softbody.* commands
  registerVehicleDamage();        // vehicle_damage.h: dents, node-beam bodies, parts and slots, repair; vehicle.damage/crash/parts/repair, Vehicle panel
  registerLife();                 // life.h: procedural flora and creatures, Fauna spawning, the Life panel (after kits and animation)
  registerTerrainPersistCommands();   // terrain_bake.cpp: terrain.bake, terrain.upgrade, terrain.bench
  registerWorldStore();               // worldstore.h: continuous world saves, player records, world.* commands
  registerStreaming();                // streaming.h: stream anchors, readiness holds, additive loads, stream.* commands
  store::registerStore();             // store.h (parity2): achievements, stats, leaderboards, cloud saves, presence, lobbies; store.*
  registerCommands();
  autoRestart = settings().value("autoRestart", true);
  impl->engineMTime = fileMTime(paths::exeDir() + "/" + sharedLibName("kosmos_engine"));
  impl->exeMTime = fileMTime(paths::exeDir() + "/" + os::exeName("kosmos"));

  // a scene to start with: a restarted session, --scene, --system, the editor's last scene, else the home system
  bool resumed = argFlag(argc, argv, "--resume") && resumeSession();
  std::string sys = argValue(argc, argv, "--system"), scenePath = argValue(argc, argv, "--scene");
  if (!resumed && !scenePath.empty()) loadScene(scenePath);
  if (!resumed && !sys.empty()) {
    StarInfo s;
    if (galaxy.star(std::stoull(sys), s)) newSystem(s);
  }
  if (!scene.entities().size()) {   // the project's last scene, its start scene, else a world from its template
    // (the game alone always starts on the project's start scene; the editor reopens what you last saved)
    std::string last = argFlag(argc, argv, "--game") ? std::string() : settings().value("lastScene:" + paths::projectName(), std::string());
    std::string start = project.value("startScene", std::string());
    if (!(!last.empty() && loadScene(last)) && !(!start.empty() && loadScene(paths::projectFile(start)))) {
      std::string tmpl = project.value("template", std::string("space"));
      if (tmpl == "flat") buildFlatWorld(scene, hashString(paths::projectName()));
      else if (tmpl == "empty") buildEmptyWorld(scene);
      else newSystem(galaxy.homeStar());
    }
  }
  editorInit();
  Module::cleanStaleCopies();   // module copies from programs that crashed or were killed
  loadGameModule();
  release = argFlag(argc, argv, "--release");
  if (release) autoRestart = false;
  if (!release && !argFlag(argc, argv, "--no-live")) liveStart(atoi(argValue(argc, argv, "--live-port", server ? "7870" : "7878").c_str()));

  spawnPlanet = (u32)atoi(argValue(argc, argv, "--focus", "0").c_str());
  if (server) return true;
  if (argFlag(argc, argv, "--game")) {   // the game alone (Run in window, or an exported game)
    std::string wn = argValue(argc, argv, "--world");
    if (!wn.empty()) newWorld(wn, std::stoull(argValue(argc, argv, "--seed", "0")));
    else {
      setMode(Mode::Game);
      play();
      input.setRelativeMouse(true);
    }
  } else setMode(Mode::Editor);
  if (argFlag(argc, argv, "--play") && !playing()) play();
  return true;
}

void Engine::shutdown() {
  // a watchdog: shutting down must never hang (a test instance once stayed alive for hours after "quit"). A restart's
  // execv and a normal exit both end the process (and this thread) long before it fires.
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(15));
    KERR("shutdown took over 15 s: exiting anyway");
    std::_Exit(3);
  }).detach();
  double t0 = nowSeconds();
  if (playing()) stop();
  for (auto& [m, fn] : impl->shutdowns) fn();
  liveStop();
  if (impl->unload) impl->unload(this);
  editorShutdown();
  scene.clear();
  if (!server) {
    for (auto& p : players) p.view.destroy();
    editorView.destroy();
  }
  physics().shutdown();
  jobs().stop();
  if (!server) {
    renderer().shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    window.close();
  }
  saveSettings();
  KLOG("shutdown: %.0f ms", (nowSeconds() - t0) * 1000.0);   // (platform: tools/run_tests.sh checks a quit is quick)
}

// ---- sessions: restart into the same state ---------------------------------------------------------------------------
// a whole ELF file: the section header table (written last by the linker) fits inside the file
static i64 fileSize(const std::string& path) {
  std::error_code ec;
  auto n = std::filesystem::file_size(path, ec);
  return ec ? 0 : (i64)n;
}
static bool binaryComplete(const std::string& path) {
#ifdef _WIN32
  // (platform) a whole PE file: its last section's data fits inside the file
  FILE* f = os::fopenUtf8(path, "rb");
  if (!f) return false;
  unsigned char h[4096] = {};
  size_t n = fread(h, 1, sizeof h, f);
  fclose(f);
  if (n < 0x40 || h[0] != 'M' || h[1] != 'Z') return false;
  u32 pe = 0;
  memcpy(&pe, h + 0x3C, 4);
  if (pe + 24 > n || memcmp(h + pe, "PE\0\0", 4)) return false;
  u16 nsec = 0, optSize = 0;
  memcpy(&nsec, h + pe + 6, 2);
  memcpy(&optSize, h + pe + 20, 2);
  u64 end = 0;
  for (u32 i = 0, at = pe + 24 + optSize; i < nsec && at + 40 <= n; i++, at += 40) {
    u32 size = 0, ptr = 0;
    memcpy(&size, h + at + 16, 4);
    memcpy(&ptr, h + at + 20, 4);
    end = std::max<u64>(end, (u64)ptr + size);
  }
  return end > 0 && (i64)end <= fileSize(path);
#else
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  unsigned char h[64] = {};
  size_t n = fread(h, 1, sizeof h, f);
  fclose(f);
  if (n < 64 || h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 2) return false;   // 64-bit ELF
  u64 shoff = 0;
  u16 shentsize = 0, shnum = 0;
  memcpy(&shoff, h + 0x28, 8);
  memcpy(&shentsize, h + 0x3A, 2);
  memcpy(&shnum, h + 0x3C, 2);
  return shoff > 0 && (i64)(shoff + (u64)shentsize * shnum) <= fileSize(path);
#endif
}

// a restart may run the new build: the engine library and the program are linked completely and quiet for a moment
bool engineBinariesReady() {
  std::string lib = paths::exeDir() + "/" + sharedLibName("kosmos_engine"), exe = paths::exeDir() + "/" + os::exeName("kosmos");
  i64 a = fileMTime(lib), b = fileMTime(exe);
  if (!binaryComplete(lib) || !binaryComplete(exe)) return false;
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  return fileMTime(lib) == a && fileMTime(exe) == b && binaryComplete(lib) && binaryComplete(exe);
}

json Engine::sessionJson() {
  json j;
  j["scene"] = playing() ? impl->playSnapshot : scene.save();
  j["path"] = scene.path;
  j["cam"] = {{"pos", {editorCam.pos.x, editorCam.pos.y, editorCam.pos.z}}, {"rot", {editorCam.rot.w, editorCam.rot.x, editorCam.rot.y, editorCam.rot.z}}};
  j["selected"] = editorSelection();
  j["timeScale"] = scene.timeScale;
  return j;
}

void Engine::requestRestart(const std::string& why) {
  saveJson(paths::userFile("session.json"), sessionJson());
  KLOG("restarting (%s): session saved, back in a moment", why.c_str());
  restartRequested = true;
  quit = true;
}

bool Engine::resumeSession() {
  json j;
  std::string f = paths::userFile("session.json");
  if (!loadJson(f, j) || !j.contains("scene")) return false;
  scene.clear();
  scene.load(j["scene"]);
  scene.path = j.value("path", "");
  scene.timeScale = j.value("timeScale", 1.0);
  if (j.contains("cam")) {
    auto& p = j["cam"]["pos"];
    auto& r = j["cam"]["rot"];
    editorCam.pos = dvec3(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
    editorCam.rot = dquat(r[0].get<double>(), r[1].get<double>(), r[2].get<double>(), r[3].get<double>());
  }
  editorSelection() = j.value("selected", 0u);
  std::error_code ec;
  std::filesystem::remove(f, ec);
  KLOG("session resumed: %s (%d entities)", scene.name.c_str(), (int)scene.entities().size());
  return true;
}

// ---- run the game in its own window ---------------------------------------------------------------------------------
bool Engine::gameWindowRunning() {   // (platform) os::spawn / processExited / terminate: Linux and Windows
  if (impl->child <= 0) return false;
  if (os::processExited(impl->child)) {
    KLOG("game window closed");
    impl->child = -1;
    return false;
  }
  return true;
}
void Engine::stopGameWindow() {
  if (impl->child > 0) os::terminate(impl->child);
}
bool Engine::runGameWindow() {
  if (gameWindowRunning()) stopGameWindow();
  std::string path = paths::userFile("run/scene.json");
  saveJson(path, playing() ? impl->playSnapshot : scene.save());
  std::string exe = paths::exeDir() + "/" + os::exeName("kosmos");
  long pid = os::spawn(exe, {"--game", "--project", paths::project(), "--scene", path, "--userdir", paths::user(), "--live-port", "7880",
                             "--focus", std::to_string(focusPlanet())});
  if (pid < 0) {
    KERR("could not start the game window");
    return false;
  }
  impl->child = pid;
  KLOG("game running in its own window (pid %ld, live API 7880+)", pid);
  return true;
}

// ---- build the game module from the editor --------------------------------------------------------------------------
void Engine::buildGame() {
  if (building.exchange(1)) {
    KWARN("a build is already running");
    return;
  }
  std::string dir = paths::exeDir() + "/..";
  if (!fileExists(dir + "/CMakeCache.txt")) {
    KERR("no build folder next to the program (%s): build from a source checkout", dir.c_str());
    building = 0;
    return;
  }
  if (isExternalProject(paths::project())) {   // (polishC) an external project: CMake is told where it is (CMakeLists.txt)
    std::string list, have, me = projectKey(paths::project());
    readFile(dir + "/kosmos_projects.txt", have);
    bool listed = false;
    for (size_t a = 0; a < have.size();) {
      size_t b = have.find('\n', a);
      if (b == std::string::npos) b = have.size();
      listed |= have.substr(a, b - a) == me;
      a = b + 1;
    }
    if (!listed) writeFile(dir + "/kosmos_projects.txt", have + (have.empty() || have.back() == '\n' ? "" : "\n") + me + "\n");
  }
  std::thread([this, dir] {
    KLOG("building the game module...");
    // re-configure first: a new project's module target only exists after cmake has seen its folder
#ifdef _WIN32
    const char* then = " & ";   // (platform) one after the other whatever the first did: cmd's "&", sh's ";"
#else
    const char* then = "; ";
#endif
    std::string cmd = "cmake -S " + os::shellQuote(paths::root()) + " -B " + os::shellQuote(dir) + " > " + os::nullDevice() + " 2>&1" + then +
                      "cmake --build " + os::shellQuote(dir) + " --target game_" + paths::projectName() + " 2>&1";
    FILE* f = os::popenRead(cmd);   // (platform)
    bool errors = false;
    if (f) {
      char line[2048];
      while (fgets(line, sizeof line, f)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        // compiler and linker messages (file:line:col: error: ...), not every line that mentions "error"
        bool err = l.find(": error:") != std::string::npos || l.find(": fatal error:") != std::string::npos || l.rfind("FAILED:", 0) == 0 ||
                   l.find("undefined reference") != std::string::npos;
        errors |= err;
        if (err || l.find(": warning:") != std::string::npos) logMsg(err ? LogLevel::Error : LogLevel::Warn, "build: %s", l.c_str());
      }
      int rc = os::pcloseRead(f);
      if (rc == 0) KLOG("build OK: the game module swaps in a moment");
      else KERR("build failed (%d)%s", rc, errors ? ": see the errors above" : "");
    }
    building = 0;
  }).detach();
}

int Engine::run(int argc, char** argv) {
  if (!init(argc, argv)) {   // (no window, no GL...): stop the workers and say why in the log
    KERR("Kosmos could not start (see the messages above)");
    liveStop();
    jobs().stop();
    return 1;
  }
  if (server) {   // net_server.cpp: fixed tick, console on stdin
    int rc = runServer();
    shutdown();
#ifdef _WIN32
    os::exitNow(rc);   // (platform) all saved; the console reader's pending ReadFile kept ExitProcess from ending
#endif
    return rc;
  }
  double last = nowSeconds();
  while (!quit) {
    double t = nowSeconds();
    dt = fixedDt > 0 ? fixedDt : std::min(t - last, 0.1);
    last = t;
    time += dt;
    frameOnce();
    profiler::frameMark();
    frameMs = (nowSeconds() - t) * 1000.0;
    fps = fps * 0.95 + (dt > 0 ? 1.0 / dt : 0) * 0.05;
    frame++;
  }
  stopGameWindow();
  shutdown();
  return restartRequested ? 100 : 0;
}

// ---- modes ----------------------------------------------------------------------------------------------------------
void Engine::setMode(Mode m) {
  if (m != Mode::Game && mode == Mode::Game && playing()) stop();
  mode = m;
  input.setRelativeMouse(false);
  impl->gameMenu = false;
  static const char* names[] = {"Editor", "Game"};
  window.setTitle(std::string("Kosmos - ") + names[(int)m] + " - " + scene.name);
  KLOG("mode: %s", names[(int)m]);
}

LocalPlayer& Engine::addLocalPlayer(int pad) {
  LocalPlayer p;
  p.index = (int)players.size();
  p.pad = pad;
  players.push_back(p);
  return players.back();
}

void Engine::layoutPlayers(ivec2 a) {
  int n = (int)players.size();
  for (int i = 0; i < n; i++) {
    ivec4 r(0, 0, a.x, a.y);
    if (n == 2) {
      if (a.x > a.y * 1.2) r = ivec4(i * a.x / 2, 0, a.x / 2, a.y);   // side by side
      else r = ivec4(0, (1 - i) * a.y / 2, a.x, a.y / 2);             // stacked
    } else if (n >= 3) {
      int col = i % 2, row = i / 2;
      int w = (n == 3 && i == 2) ? a.x : a.x / 2;
      r = ivec4(col * a.x / 2, (1 - row) * a.y / 2, w, a.y / 2);
    }
    players[i].rect = r;
  }
}

u32 Engine::focusPlanet() const {
  u32 best = 0;
  double bd = 1e300;
  for (auto& [id, e] : scene.entities()) {
    Terrain* t = e->get<Terrain>();
    if (t && t->p.shape == TerrainShape::Plane) return id;   // a flat world: its land is the frame
    Body* b = e->get<Body>();
    if (!b || !t) continue;
    double d = glm::distance(scene.world(e.get()).pos, editorCam.pos) / b->radius;
    if (d < bd) bd = d, best = id;
  }
  return best;
}

Character* Engine::character(u32 entity, bool create) {
  auto it = impl->chars.find(entity);
  if (it != impl->chars.end()) return it->second;
  if (!create || !physics().ready()) return nullptr;
  Entity* e = scene.get(entity);
  if (!e) return nullptr;
  Physics* w = characterWorld ? characterWorld(*e) : nullptr;   // inside a ship: its own world (flight.h)
  Character* c = (w ? *w : physics()).createCharacter(e->pos, 1.8f, 0.35f, entity);
  impl->chars[entity] = c;
  return c;
}
void Engine::setCharacter(u32 entity, Character* c) {
  auto it = impl->chars.find(entity);
  if (it != impl->chars.end() && it->second != c) physics().destroyCharacter(it->second);   // (any world: it knows its own)
  if (c) impl->chars[entity] = c;
  else if (it != impl->chars.end()) impl->chars.erase(it);
}

u32 Engine::spawnPlayer(int local) {
  u32 planet = 0;
  dvec3 pos{0};
  for (auto& [id, e] : scene.entities())
    if (e->get<SpawnPoint>()) {
      planet = e->parent && scene.get(e->parent) && scene.get(e->parent)->get<Terrain>() ? e->parent : scene.bodyOf(id);
      pos = e->pos;
      if (Entity* pe = scene.get(planet))   // stand on the ground under the spawn point
        if (Terrain* t = pe->get<Terrain>()) {
          dvec3 g = t->rt->groundBelow(pos);
          if (glm::length(g - pos) < 400 || t->p.shape == TerrainShape::Plane) pos = g + t->rt->upAt(g) * 1.2;
        }
      break;
    }
  if (!planet) {
    planet = spawnPlanet && scene.get(spawnPlanet) && scene.get(spawnPlanet)->get<Terrain>() ? spawnPlanet : focusPlanet();
    Entity* pe = scene.get(planet);
    Terrain* t = pe ? pe->get<Terrain>() : nullptr;
    if (!t) return 0;
    WorldXf xf = scene.world(pe);
    if (t->p.shape == TerrainShape::Plane) {   // a flat world: near the origin, on land
      dvec3 best(0);
      for (int i = 0; i < 64; i++) {
        dvec3 g = t->rt->groundBelow(dvec3(std::cos(i * 2.4) * i * 40.0, 0, std::sin(i * 2.4) * i * 40.0));
        best = g;
        if (!t->p.ocean || g.y > t->p.seaLevel + 1.0) break;
      }
      pos = best + dvec3(0, 1.2, 0);
    } else {
    dvec3 toSun(0, 1, 0);
    for (auto& [id, e] : scene.entities())
      if (e->get<Star>()) toSun = glm::normalize(xf.toLocal(scene.world(e.get()).pos));
    // in daylight, on land: try directions spiralling out from under the sun
    double sea = t->p.ocean ? t->p.radius + t->p.seaLevel + 1.5 : -1;
    dvec3 a = glm::normalize(glm::cross(toSun, dvec3(0.3, 1, 0.2))), b = glm::cross(toSun, a);
    dvec3 best = toSun;
    double bestR = 0;
    for (int i = 0; i < 160; i++) {
      double ang = i * 2.39996, rad = std::sqrt(i / 160.0) * 1.1;
      dvec3 dir = glm::normalize(toSun + (a * std::cos(ang) + b * std::sin(ang)) * rad);
      double r = t->rt->surfaceRadius(dir);
      if (r > sea) {
        best = dir;
        bestR = r;
        break;
      }
      if (r > bestR) best = dir, bestR = r;
    }
    pos = best * (bestR + 1.2);
    }
  }
  Entity* p = scene.create(local ? strf("Player %d", local + 1) : "Player", planet);
  p->pos = pos;
  Script* s = scene.add<Script>(p);
  s->behaviour = findBehaviour("Player") ? "Player" : "Character";   // the game's own player, else the built-in one
  s->props["local"] = local;
  scene.activeFrame = planet;
  KLOG("spawned %s on %s at %.0f m from the centre", p->name.c_str(), scene.get(planet)->name.c_str(), glm::length(pos));
  return p->id;
}

// the frame physics runs in for an entity: its planet, or the flat land it stands on (flat worlds have no Body)
static u32 physicsFrameOf(const Scene& sc, u32 id) {
  for (const Entity* e = sc.get(id); e; e = sc.get(e->parent))
    if (e->get<Body>() || e->get<Terrain>() || e->get<SpaceFrame>()) return e->id;
  return 0;
}

void Engine::play() {
  if (playing()) return;
  {
    SaveScope mem(SaveFor::Memory);   // (big immutable data, baked terrain, stays in memory by reference)
    impl->playSnapshot = scene.save();
  }
  impl->playReturn = mode;
  resetPlayWorld();   // (not just physics().clear(): game mode steps the world while stopped, and the characters and
                      // body ids made then would dangle: a crash in characterUpdate, props stuck at the origin)
  scene.playing = true;
  paused = false;
  if (players.empty()) addLocalPlayer(-1);
  u32 pl = 0;
  for (auto& [id, e] : scene.entities())
    if (auto* s = e->get<Script>(); s && (s->behaviour == "Player" || s->behaviour == "Character") && s->props.value("local", 0) == 0) pl = id;
  if (!pl) pl = spawnPlayer(0);
  else if (u32 f = physicsFrameOf(scene, pl)) scene.activeFrame = f;
  players[0].entity = pl;
  if (pl) streaming::hold(pl, "spawn");
  if (!findBehaviour("Player")) KLOG("play: the built-in Character is the player (a 'Player' behaviour in the game code replaces it)");
  KLOG("play");
}

void Engine::resetPlayWorld() {
  for (auto& [id, e] : scene.entities())
    if (auto* s = e->get<Script>(); s && s->started) {
      if (auto* b = findBehaviour(s->behaviour); b && b->stop) b->stop(scene, *e, *s);
      s->started = false;   // (the restore below keeps component objects: the next play must start them again)
    }
  for (auto& [id, e] : scene.entities()) {
    if (auto* t = e->get<Terrain>()) t->rt->dropColliders();
    if (auto* g = e->get<Grid>(); g && g->body != NO_BODY) { physics().remove(g->body); g->body = NO_BODY; }
    if (auto* r = e->get<RigidBody>(); r && r->body != NO_BODY) { physics().remove(r->body); r->body = NO_BODY; }
  }
  impl->chars.clear();
  physics().clear();
}

void Engine::assignPlayers() {
  for (auto& p : players) {
    p.entity = 0;
    for (auto& [id, e] : scene.entities())
      if (auto* s = e->get<Script>(); s && (s->behaviour == "Player" || s->behaviour == "Character") && s->props.value("local", 0) == p.index) p.entity = id;
    if (!p.entity) p.entity = spawnPlayer(p.index);
  }
  if (!players.empty() && players[0].entity)
    if (u32 f = physicsFrameOf(scene, players[0].entity)) scene.activeFrame = f;
  for (auto& p : players)   // a loaded game: nobody falls before the ground under them is in (no loading screen)
    if (p.entity) streaming::hold(p.entity, "load");
}

bool Engine::loadPlayState(const json& sj) {
  if (!sj.is_object() || !sj.contains("entities")) return false;
  if (!playing()) play();   // keeps the edited scene for Stop
  resetPlayWorld();
  scene.clear();
  scene.load(sj);
  scene.playing = true;
  if (players.empty()) addLocalPlayer(-1);
  assignPlayers();
  return true;
}

void Engine::stop() {
  if (!playing()) return;
  if (world::isOpen()) world::close(true);   // a world being played is saved as it was (Stop restores the edited scene)
  resetPlayWorld();
  scene.playing = false;
  scene.load(impl->playSnapshot);
  for (auto& p : players) p.entity = 0;
  input.setRelativeMouse(false);
  KLOG("stop: scene restored");
}

void Engine::updatePlay(double dtp) {
  double step = paused ? 0.0 : dtp;
  Entity* frameE = scene.get(scene.activeFrame);
  Body* fb = frameE ? frameE->get<Body>() : nullptr;
  if (Entity* pe = !fb && frameE && frameE->get<SpaceFrame>() ? scene.get(frameE->parent) : nullptr) fb = pe->get<Body>();   // space: its body pulls
  dvec3 g(0);   // where no planet pulls: the World component's gravity, else the project's default (Project Settings)
  if (auto pg = project.find("gravity"); pg != project.end() && pg->is_array() && pg->size() == 3)
    g = dvec3((*pg)[0].get<double>(), (*pg)[1].get<double>(), (*pg)[2].get<double>());
  for (auto& [id, e] : scene.entities())
    if (World* w = e->get<World>()) g = dvec3(w->gravity);
  physics().gravityAt = [fb, g](dvec3 p) { return fb ? fb->gravityAt(p) : g; };   // planets pull to their centre
  // bodies for props and grids in the active frame
  for (auto& [id, e] : scene.entities()) {
    RigidBody* rb = e->get<RigidBody>();
    if (!rb || rb->body != NO_BODY || e->parent != scene.activeFrame) continue;
    BodyDesc d = rigidBodyDesc(*e, *rb);   // (parity1) shapes from models, continuous collision
    if (d.shape) rb->body = physics().add(d);   // (no shape yet: its model is still loading)
  }
  // behaviours (game module)
  std::vector<u32> ids;
  for (auto& [id, e] : scene.entities())
    if (e->get<Script>()) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (u32 id : ids) {
    KPROFILE("behaviours");
    Entity* e = scene.get(id);
    if (!e || !e->enabled || (simulates && !simulates(*e))) continue;
    Script* s = e->get<Script>();
    const Behaviour* b = findBehaviour(s->behaviour);
    if (!b) continue;
    if (!s->started) {
      s->started = true;
      if (b->start) b->start(scene, *e, *s);
    }
    if (b->update) b->update(scene, *e, *s, step);
  }
  KPROFILE_BEGIN(profPhys, "physics step");
  if (step > 0) physics().step((float)step);
  KPROFILE_END(profPhys);
  // bodies back to entities; physics viewers (terrain colliders follow them)
  scene.physicsViewers.clear();
  Terrain* frameT = frameE ? frameE->get<Terrain>() : nullptr;
  std::erase_if(impl->chars, [this](auto& kv) {   // characters whose entity is gone (deleted, a player who left)
    if (scene.get(kv.first)) return false;
    physics().destroyCharacter(kv.second);
    return true;
  });
  for (auto& [id, c] : impl->chars) {
    Entity* ce = scene.get(id);
    bool here = ce && ce->parent == scene.activeFrame && c->world() == &physics();   // (inside a ship: its own world)
    if (here && streaming::pinCharacter(id, *c)) {   // held until the ground under it is loaded (streaming.h)
      ce->pos = c->position();
      scene.physicsViewers.push_back({scene.activeFrame, c->position()});
      continue;
    }
    // safety net: a character more than half a metre inside solid ground (it tunnelled, or the ground's colliders
    // were not built yet while it fell fast) is lifted back onto the surface instead of falling to the core. Not on
    // ground whose baked chunks are still on their way (the generator there is not the real ground).
    if (here && frameT && frameT->rt->groundKnown(c->position()) && frameT->rt->density(c->position()) < -0.5f) {
      dvec3 g = frameT->rt->groundBelow(c->position());
      c->setPosition(g + frameT->rt->upAt(g) * (double)(c->height * 0.5f + 0.1f));
      c->setVelocity(vec3(0));
      KWARN("character %u was inside the ground: put back on the surface", id);
    }
    if (ce && !c->manual) ce->pos = c->drawPosition();   // between steps: no judder at any refresh rate
    if (here) scene.physicsViewers.push_back({scene.activeFrame, c->position()});
  }
  for (auto& [id, e] : scene.entities()) {
    BodyId b = NO_BODY;
    if (auto* rb = e->get<RigidBody>(); rb && rb->motion == Motion::Dynamic) b = rb->body;
    if (auto* g = e->get<Grid>(); g && g->physicsMode == GridPhysics::Dynamic) b = g->body;
    if (b == NO_BODY) continue;
    physics().drawTransform(b, e->pos, e->rot);   // interpolated between the last two steps
    if (physics().isActive(b)) scene.physicsViewers.push_back({scene.activeFrame, e->pos});
  }
  KPROFILE("physics after step");
  physicsAfterStep(scene, step);   // vehicles, joints, contact events, lateUpdate, water, debug draw
}

// ---- scenes and worlds ----------------------------------------------------------------------------------------------
void Engine::newSystem(const StarInfo& star) {
  if (playing()) stop();
  u32 home = generateSystem(scene, star);
  scene.path.clear();
  if (Entity* h = scene.get(home)) {   // editor camera: above the home planet, on its day side
    scene.update(0);
    WorldXf xf = scene.world(h);
    Body* b = h->get<Body>();
    dvec3 toSun(1, 0, 0);
    for (auto& [id, e] : scene.entities())
      if (e->get<Star>()) toSun = glm::normalize(scene.world(e.get()).pos - xf.pos);
    dvec3 side = glm::normalize(glm::cross(toSun, dvec3(0, 1, 0)));
    editorCam.pos = xf.pos + glm::normalize(toSun + side * 0.8) * b->radius * 3.2;
    editorCam.rot = glm::quatLookAt(glm::normalize(xf.pos - editorCam.pos), dvec3(0, 1, 0));
  }
  editorSelection() = home;
  window.setTitle("Kosmos - " + scene.name);
}

void Engine::newWorld(const std::string& name, u64 seed) {
  worldName = name.empty() ? "New World" : name;
  // a world store (worldstore.h): it saves itself as it is played; an old worlds/<name>/scene.json is read once
  std::string dir = paths::userFile("worlds/" + worldName);
  bool stored = world::open(dir);
  if (stored && world::hasScene() && seed == 0) {
    players.clear();
    addLocalPlayer(-1);
    setMode(Mode::Game);
    if (!world::load(scene)) KERR("world %s did not load", worldName.c_str());
    scene.path.clear();
    input.setRelativeMouse(true);
    return;
  } else {
    StarInfo s = galaxy.homeStar();
    if (seed) {   // another star: the seed picks a G/K star somewhere in the disc
      Rng r(seed);
      for (int tries = 0; tries < 50; tries++) {
        double ang = r.range(0, TAU), rad = r.range(8000, 40000);
        auto near = galaxy.starsNear(dvec3(std::cos(ang) * rad, 0, std::sin(ang) * rad), 60, 4000);
        auto it = std::find_if(near.begin(), near.end(), [](auto& st) { return st.cls == StarClass::G || st.cls == StarClass::K; });
        if (it != near.end()) { s = *it; break; }
      }
    }
    newSystem(s);
    scene.path.clear();
  }
  players.clear();
  addLocalPlayer(-1);
  setMode(Mode::Game);
  play();
  if (stored) {
    world::attach(scene);
    world::save(false);
  }
  input.setRelativeMouse(true);
}

bool Engine::saveScene(const std::string& path) {
  bool ok = saveJson(path, scene.save());   // while playing this is the live state (a game world save)
  if (ok) {
    scene.path = path;
    if (mode == Mode::Editor) settings()["lastScene:" + paths::projectName()] = path;
    KLOG("saved %s", path.c_str());
  } else KERR("could not save %s", path.c_str());
  return ok;
}
bool Engine::loadScene(const std::string& path) {
  json j;
  if (!loadJson(path, j)) return false;
  if (playing()) stop();
  scene.clear();
  scene.load(j);
  scene.path = path;
  KLOG("loaded %s (%d entities)", path.c_str(), (int)scene.entities().size());
  return true;
}
bool Engine::saveWorld() {
  if (world::isOpen()) {   // incremental, off the main thread (it saves itself every minute anyway)
    world::save(false);
    return true;
  }
  if (worldName.empty()) return false;
  return saveScene(paths::userFile("worlds/" + worldName + "/scene.json"));
}

// ---- game module ----------------------------------------------------------------------------------------------------
std::string Engine::moduleFile() const { return paths::exeDir() + "/" + sharedLibName("game_" + paths::projectName()); }

void Engine::openProject(const std::string& nameOrDir) {
  std::string dir = resolveProject(nameOrDir);
  if (dir.empty()) {
    KERR("no project '%s'", nameOrDir.c_str());
    return;
  }
  if (playing()) stop();
  settings()["lastProject"] = projectKey(dir);   // (polishC) external projects: their path
  saveSettings();
  std::vector<std::string> a;   // restart with --project (no session: a different project's scene must not carry over)
  for (size_t i = 0; i < args.size(); i++) {
    if (args[i] == "--project" || args[i] == "--scene" || args[i] == "--system") { i++; continue; }
    if (args[i] == "--resume") continue;
    a.push_back(args[i]);
  }
  a.push_back("--project");
  a.push_back(dir);
  args = a;
  KLOG("opening project %s", dir.c_str());
  restartRequested = true;
  quit = true;
}

void Engine::loadGameModule() {
  std::string path = moduleFile();
  if (!fileExists(path)) {
    gameModuleStatus = "not built yet (F7 builds it)";
    KWARN("game module %s not built yet: press F7 (Game > Build game code)", path.c_str());
    return;
  }
  if (impl->game.failedBefore(path)) return;   // (the same file failed already: wait for a rebuild)
  if (!impl->game.load(path)) {
    gameModuleStatus = "not loaded: " + path;
    return;
  }
  auto api = (KosmosGameApiFn)impl->game.symbol("kosmos_game_api");
  auto load = (KosmosGameLoadFn)impl->game.symbol("kosmos_game_load");
  impl->unload = (KosmosGameUnloadFn)impl->game.symbol("kosmos_game_unload");
  if (!api || !load || api() != KOSMOS_GAME_API) {
    gameModuleStatus = "incompatible game module";
    KERR("game module: missing entry points or API %d != %d", api ? api() : -1, KOSMOS_GAME_API);
    impl->game.unload();
    impl->unload = nullptr;
    return;
  }
  setCurrentModule(GAME_MODULE);
  crash::guarded("load", [&] { load(this, impl->game.generation() > 1); });
  setCurrentModule(0);
  gameModuleStatus = strf("loaded (generation %d)", impl->game.generation());
  KLOG("game module %s", gameModuleStatus.c_str());
}

void Engine::reloadGameModule() {
  // components the module defined: save them through reflection, drop them, re-create them after the reload
  std::vector<std::tuple<u32, std::string, json>> saved;
  for (auto& [id, e] : scene.entities())
    for (size_t i = 0; i < e->comps.size();) {
      const ComponentType* t = componentType(e->comps[i]->typeName());
      if (t && t->module == GAME_MODULE) {
        json cj;
        for (auto& f : t->fields) cj[f.name] = fieldGet(e->comps[i].get(), f);
        e->comps[i]->save(cj);
        saved.push_back({id, t->name, cj});
        e->comps[i]->onRemove(scene);
        e->comps.erase(e->comps.begin() + i);
      } else i++;
    }
  if (impl->unload) crash::guarded("unload", [&] { impl->unload(this); });
  dropModuleCommands(GAME_MODULE);
  dropModuleBehaviours(GAME_MODULE);
  dropModuleComponentTypes(GAME_MODULE);
  std::erase_if(impl->huds, [](auto& h) { return h.first == GAME_MODULE; });
  std::erase_if(impl->updates, [](auto& h) { return h.first == GAME_MODULE; });
  std::erase_if(impl->shutdowns, [](auto& h) { return h.first == GAME_MODULE; });
  saves::dropModuleHooks(GAME_MODULE);
  store::dropModuleCallbacks();   // (parity2) a join handler set by the game
  playersDropModuleHooks(GAME_MODULE);
  std::erase_if(impl->inputHooks, [](auto& h) { return h.first == GAME_MODULE; });
  std::erase_if(impl->viewHooks, [](auto& h) { return h.first == GAME_MODULE; });
  editorDropModulePanels(GAME_MODULE);
  impl->game.unload();
  impl->unload = nullptr;
  loadGameModule();
  for (auto& [id, type, cj] : saved)
    if (Entity* e = scene.get(id))
      if (Component* c = scene.addComponent(e, type)) {
        for (auto& f : componentType(type)->fields)
          if (cj.contains(f.name)) fieldSet(c, f, cj[f.name]);
        c->load(scene, cj);
      }
  KLOG("game module hot-reloaded (%d component(s) carried over)", (int)saved.size());
}

// (the game module's callbacks run guarded: a throw is reported and that callback switched off, the editor keeps going)
void Engine::addHud(HudFn fn) { impl->huds.push_back({currentModule(), currentModule() ? crash::guardFn<LocalPlayer&, ivec4>("HUD", std::move(fn)) : std::move(fn)}); }
void Engine::addUpdateHook(std::function<void(double)> fn) {
  impl->updates.push_back({currentModule(), currentModule() ? crash::guardFn<double>("update hook", std::move(fn)) : std::move(fn)});
}
void Engine::addShutdownHook(std::function<void()> fn) { impl->shutdowns.push_back({currentModule(), std::move(fn)}); }
void Engine::runUpdateHooks(double dtFrame) {
  for (auto& [m, fn] : impl->updates) fn(dtFrame);
}
void Engine::addInputHook(std::function<void()> fn) { impl->inputHooks.push_back({currentModule(), std::move(fn)}); }
void Engine::addViewHook(std::function<void(ViewTarget&, const Camera&, LocalPlayer*)> fn) { impl->viewHooks.push_back({currentModule(), std::move(fn)}); }
void Engine::drawViewHooks(ViewTarget& v, const Camera& cam, LocalPlayer* p) {
  for (auto& [m, fn] : impl->viewHooks) fn(v, cam, p);
}
void Engine::drawHud(LocalPlayer& p, ivec4 r) {
  for (auto& [m, fn] : impl->huds) fn(p, r);
}

void Engine::injectInput(int kind, int code, int frames, vec2 delta) { impl->inject.push_back({kind, code, frames, delta}); }

bool Engine::requestScreenshot(const std::string& path, int view) {
  impl->shots.push_back({path, view});
  return true;
}

// ---- picking --------------------------------------------------------------------------------------------------------
bool Engine::pickRay(const Camera& cam, vec2 ndc, dvec3& origin, dvec3& dir) const {
  float th = std::tan(cam.fovY * 0.5f);
  float aspect = 1.0f;
  if (mode == Mode::Editor && editorView.size.y > 0) aspect = editorView.size.x / float(editorView.size.y);
  else if (!players.empty() && players[0].view.size.y > 0) aspect = players[0].view.size.x / float(players[0].view.size.y);
  dvec3 d(ndc.x * th * aspect, ndc.y * th, -1.0);
  if (cam.ortho) {   // parallel rays from the point under the mouse
    origin = cam.pos + cam.rot * dvec3(ndc.x * cam.orthoHeight * 0.5 * aspect, ndc.y * cam.orthoHeight * 0.5, 0);
    dir = cam.forward();
    return true;
  }
  origin = cam.pos;
  dir = glm::normalize(cam.rot * glm::normalize(d));
  return true;
}

bool Engine::raycastWorld(dvec3 o, dvec3 dir, double maxDist, dvec3& hit, dvec3& normal, u32& entity, const std::function<bool(u32)>& skip) const {
  double best = maxDist;
  bool any = false;
  for (auto& [id, e] : scene.entities()) {
    if (skip && skip(id)) continue;
    WorldXf xf = scene.world(e.get());
    if (Terrain* t = e->get<Terrain>()) {
      double r = t->p.radius + t->p.maxHeight;
      double dc = glm::length(xf.pos - o);
      if (dc - r > best) continue;
      dvec3 h, n;
      if (t->rt->raycast(xf.toLocal(o), glm::inverse(xf.rot) * dir, best, h, &n)) {
        double d = glm::distance(xf.toWorld(h), o);
        if (d < best) best = d, hit = xf.toWorld(h), normal = xf.rot * n, entity = id, any = true;
      }
    }
    if (Grid* g = e->get<Grid>()) {
      ivec3 c, before;
      dvec3 lo = xf.toLocal(o);
      dvec3 ld = glm::inverse(xf.rot) * dir;
      if (g->grid.raycast(vec3(lo), vec3(ld), (float)best, c, before)) {
        dvec3 h = (dvec3(c) + 0.5) * (double)g->grid.voxel;
        double d = glm::distance(xf.toWorld(h), o);
        if (d < best) best = d, hit = xf.toWorld(h), normal = xf.rot * glm::normalize(dvec3(before - c)), entity = id, any = true;
      }
    }
    if (raycastModel(*e, xf, o, dir, best, hit, normal)) entity = id, any = true;   // MeshRenderer bounds
    if (RigidBody* rb = e->get<RigidBody>()) {   // bounding sphere
      double r = glm::length(rb->size);
      dvec3 oc = o - xf.pos;
      double b = glm::dot(oc, dir), c = glm::dot(oc, oc) - r * r, h = b * b - c;
      if (h >= 0) {
        double t = -b - std::sqrt(h);
        if (t > 0 && t < best) best = t, hit = o + dir * t, normal = glm::normalize(hit - xf.pos), entity = id, any = true;
      }
    }
  }
  return any;
}

// ---- the frame ------------------------------------------------------------------------------------------------------
void Engine::frameOnce() {
  KPROFILE_BEGIN(profInput, "input");
  input.beginFrame();
  SDL_Event ev;
  while (SDL_PollEvent(&ev)) {
    ImGui_ImplSDL2_ProcessEvent(&ev);
    input.handle(ev);
  }
  if (input.quit) {   // the window's close button: the editor asks about unsaved scenes first
    input.quit = false;
    if (mode != Mode::Editor || editorConfirmQuit()) quit = true;
  }
  for (auto& in : impl->inject) {   // injected input holds for its frames, then lets go
    bool on = in.frames > 0;
    if (in.kind == 0) input.key[in.code] = on;
    else if (in.kind == 1) input.mouse[in.code] = on;
    else if (on) input.mouseDelta += in.delta;
    in.frames--;
  }
  std::erase_if(impl->inject, [](auto& in) { return in.frames < -1; });
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ui::imguiPadInput(impl->gameMenu);   // pads reach ImGui menus from one place only (ui_imgui.cpp)
  ImGui::NewFrame();
  input.uiWantsKeyboard = ImGui::GetIO().WantCaptureKeyboard;
  input.uiWantsMouse = ImGui::GetIO().WantCaptureMouse;
  for (auto& [m, fn] : impl->inputHooks) fn();   // the game UI takes its input first (ui.cpp)
  KPROFILE_END(profInput);

  KPROFILE_BEGIN(profReload, "hot reload checks");
  impl->watcher.poll();
  renderer().pollShaderChanges();
  if (time - impl->lastModuleCheck > 0.5) {   // the game module was rebuilt: swap it in, live
    impl->lastModuleCheck = time;
    if (impl->game.loaded() && impl->game.changedOnDisk() && !building) reloadGameModule();
    else if (!impl->game.loaded() && !building && fileExists(moduleFile())) loadGameModule();   // first build of a new project
    // the engine itself was rebuilt: restart into this session once the build has settled (all outputs quiet 1.5 s)
    if (mode == Mode::Editor && autoRestart) {
      std::string ef = paths::exeDir() + "/" + sharedLibName("kosmos_engine"), xf = paths::exeDir() + "/" + os::exeName("kosmos");
      i64 e = fileMTime(ef), x = fileMTime(xf);
      if ((e && e != impl->engineMTime) || (x && x != impl->exeMTime)) {
        if (impl->engineChangedAt == 0) KLOG("engine rebuilt: restarting when the build settles");
        // settled = no output changed (time or size) for 1.5 s, and both files are whole programs (the linker may
        // still be writing on a busy machine: restarting into a half-written library crashed with "invalid ELF header")
        static i64 lastE = 0, lastX = 0, lastG = 0, lastSize = 0;
        i64 g = fileMTime(moduleFile()), size = fileSize(ef) + fileSize(xf);
        if (e != lastE || x != lastX || g != lastG || size != lastSize) impl->engineChangedAt = time;
        lastE = e, lastX = x, lastG = g, lastSize = size;
        if (time - impl->engineChangedAt > 1.5 && binaryComplete(ef) && binaryComplete(xf)) requestRestart("engine rebuilt");
      }
    }
  }
  KPROFILE_END(profReload);
  jobs().pumpMain();
  KPROFILE_BEGIN(profLive, "live API");
  livePump();
  KPROFILE_END(profLive);
  if (input.pressed(SDL_SCANCODE_F11)) window.setFullscreen(!window.fullscreen());

  ivec2 ws = window.size();
  input.claimedPads = 0;   // pads of split-screen players 2+ (player 1 shares keyboard, mouse and its own pad)
  for (auto& p : players)
    if (p.pad >= 0 && p.pad < 32) input.claimedPads |= 1u << p.pad;
  if (mode == Mode::Editor) {
    editorFrame();
  } else {
    // Escape / Start open the game shell's pause menu (the UI takes them first: ui_input.cpp); what reaches here: Start on
    // an unclaimed pad adds a split-screen player, and without the shell (no RmlUi, a missing document) the ImGui menu
    bool menu = input.pressed(SDL_SCANCODE_ESCAPE);
    for (int i = 0; i < (int)input.pads.size(); i++) {
      if (!input.pads[i].pressed(PAD_START)) continue;
      bool claimed = input.claimedPads >> i & 1;
      if (claimed || input.sharedPad < 0 || input.sharedPad == i || impl->gameMenu) menu = true;
      else if (players.size() >= 4 || ui::capturing(0)) continue;   // (no joining while the title or a menu is up)
      else {
        LocalPlayer& lp = addLocalPlayer(i);
        lp.entity = spawnPlayer(lp.index);
        input.claimedPads |= 1u << i;
        KLOG("player %d joined (pad %d)", lp.index + 1, i);
      }
    }
    if (menu) {
      impl->gameMenu = !impl->gameMenu;
      paused = impl->gameMenu;
      input.setRelativeMouse(!impl->gameMenu);
    }
    gameInput = !impl->gameMenu && !input.uiWantsKeyboard;
    scene.lodViewers.clear();
    for (auto& p : players) scene.lodViewers.push_back(p.cam.pos);
    KPROFILE_BEGIN(profScene, "scene update");
    scene.update(paused ? 0 : dt);
    KPROFILE_END(profScene);
    KPROFILE_BEGIN(profPlay, "play");
    updatePlay(dt);
    KPROFILE_END(profPlay);
    KPROFILE_BEGIN(profHooks, "update hooks");
    runUpdateHooks(dt);   // after the world moved, before it is drawn (debug lines from hooks show this frame)
    KPROFILE_END(profHooks);
    KPROFILE("render");
    layoutPlayers(ws);
    FrameScene fs;
    scene.buildFrame(fs);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ws.x, ws.y);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    sceneCamerasRenderTargets(fs);   // (render-to-texture cameras first: monitors, minimaps; scene_camera.cpp)
    float scale = options::resolutionScale();   // Options > Graphics: views drawn smaller, blitted up; the UI stays crisp
    for (auto& p : players) {
      p.view.resize(glm::max(ivec2(vec2(p.rect.z, p.rect.w) * scale + 0.5f), ivec2(16)));
      renderer().render(p.view, p.cam, fs, rs);
      drawViewHooks(p.view, p.cam, &p);   // world-space and player UI (ui.cpp)
      renderer().blitToScreen(p.view, ws, p.rect);
      ui::drawScaledUi(p, p.rect);
    }
    drawGameUi();
  }

  // UI on top
  KPROFILE_BEGIN(profUi, "UI draw");
  ui::imguiOverlay();   // the pad's first highlight in ImGui menus, on-screen keyboards
  ImGui::Render();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, ws.x, ws.y);
  if (mode == Mode::Editor) {
    glClearColor(0.06f, 0.07f, 0.09f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  KPROFILE_END(profUi);

  takeShots(ws);   // screenshots asked for this frame
  KPROFILE_BEGIN(profSwap, "present (vsync)");
  window.swap();
  KPROFILE_END(profSwap);
  renderer().endFrame();
  const RenderStats& rst = renderer().stats;   // GPU stage times (timer queries, a few frames old)
  profiler::gpu("shadows + light culling", rst.shadowMs);
  profiler::gpu("scene", rst.opaqueMs);
  profiler::gpu("post", rst.postMs);

  if (smokeFrames > 0 && (int)frame == smokeFrames) {
    if (!smokeShot.empty()) requestScreenshot(smokeShot, -2);
  }
  if (smokeFrames > 0 && (int)frame >= smokeFrames + 1) quit = true;
}

// the screenshots asked for this frame (the whole window, or a view)
void Engine::takeShots(ivec2 ws) {
  for (auto& s : impl->shots) {
    if (s.view == -2) {   // the whole window, UI included
      std::vector<u8> px((size_t)ws.x * ws.y * 4), flip(px.size());
      glReadPixels(0, 0, ws.x, ws.y, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
      for (int y = 0; y < ws.y; y++) memcpy(&flip[(size_t)y * ws.x * 4], &px[(size_t)(ws.y - 1 - y) * ws.x * 4], (size_t)ws.x * 4);
      ViewTarget tmp;   // reuse the PNG writer through a temporary texture
      tmp.resize(ws);
      glTextureSubImage2D(tmp.outTex, 0, 0, 0, ws.x, ws.y, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
      renderer().screenshot(tmp, s.path);
      tmp.destroy();
    } else {
      const ViewTarget* vt = &editorView;
      // (editor Play draws the play view into players[0].view, not editorView: a default shot is the play view too)
      if (mode == Mode::Game || (mode == Mode::Editor && playing())) {
        int i = std::clamp(s.view < 0 ? 0 : s.view, 0, std::max(0, (int)players.size() - 1));
        if (!players.empty()) vt = &players[i].view;
      }
      if (s.path.size() > 6 && s.path.compare(s.path.size() - 6, 6, ".depth") == 0) {
        // (polishB, flicker measurements) the view's depth as distance along the view axis: "KDEP", w, h, floats, top row
        // first like the PNGs (reversed-Z: z = near / depth; 0 = nothing drawn -> 1e9)
        ivec2 sz = vt->size;
        std::vector<float> d((size_t)sz.x * sz.y);
        glGetTextureImage(vt->depth, 0, GL_DEPTH_COMPONENT, GL_FLOAT, (GLsizei)(d.size() * 4), d.data());
        float nearZ = vt == &editorView || players.empty() ? editorCam.nearZ : players[std::clamp(s.view < 0 ? 0 : s.view, 0, (int)players.size() - 1)].cam.nearZ;
        std::string out = "KDEP";
        i32 wh[2] = {sz.x, sz.y};
        out.append((const char*)wh, 8);
        for (int y = sz.y - 1; y >= 0; y--)
          for (int x = 0; x < sz.x; x++) {
            float v = d[(size_t)y * sz.x + x];
            float z = v > 0 ? nearZ / v : 1e9f;
            out.append((const char*)&z, 4);
          }
        writeFile(s.path, out);
      } else renderer().screenshot(*vt, s.path);
    }
    lastScreenshot = s.path;
  }
  impl->shots.clear();
}

// (polishC) a script stopped at a breakpoint (script_debug.cpp): the frame being built is dropped, and until drawUi lets
// go the window shows the debugger (its ImGui), the live API answers (debug.* commands; others are gated) and
// screenshots are taken. Afterwards a new ImGui frame starts, so the interrupted frame's code carries on.
void Engine::debugPauseLoop(const std::function<bool()>& drawUi) {
  ImGuiContext* g = ImGui::GetCurrentContext();
  bool inFrame = g && g->WithinFrameScope;
  if (inFrame) ImGui::EndFrame();
  for (bool go = true; go && !quit;) {
    input.beginFrame();
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      ImGui_ImplSDL2_ProcessEvent(&ev);
      input.handle(ev);
    }
    if (input.quit) {   // the window's close button: the script runs on, then the engine quits
      input.quit = false;
      quit = true;
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    go = drawUi();
    livePump();
    ivec2 ws = window.size();
    ImGui::Render();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ws.x, ws.y);
    glClearColor(0.06f, 0.07f, 0.09f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    takeShots(ws);
    window.swap();
    SDL_Delay(8);   // (no vsync offscreen: no busy loop)
  }
  if (inFrame) {
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
  }
}

// one step of the world without input or drawing: the dedicated server calls this at its fixed tick
void Engine::tick(double dtp) {
  dt = dtp;
  impl->watcher.poll();
  if (time - impl->lastModuleCheck > 0.5) {   // the game module was rebuilt: swap it in
    impl->lastModuleCheck = time;
    if (impl->game.loaded() && impl->game.changedOnDisk() && !building) reloadGameModule();
  }
  jobs().pumpMain();
  livePump();
  scene.update(paused ? 0 : dtp);
  if (playing()) updatePlay(dtp);
  for (auto& [m, fn] : impl->updates) fn(dtp);
  profiler::frameMark();   // the dedicated server's ticks are its frames (profile.* commands)
}

// ---- game UI (HUD + pause menu) -------------------------------------------------------------------------------------
void Engine::drawGameUi() {
  ivec2 ws = window.size();
  float sx = ImGui::GetIO().DisplaySize.x / std::max(1, ws.x), sy = ImGui::GetIO().DisplaySize.y / std::max(1, ws.y);
  for (auto& p : players) {
    // rect in ImGui coordinates (top-left origin, logical pixels)
    ivec4 r((int)(p.rect.x * sx), (int)((ws.y - p.rect.y - p.rect.w) * sy), (int)(p.rect.z * sx), (int)(p.rect.w * sy));
    drawHud(p, r);
  }
  if (!impl->gameMenu) return;
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), 0, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(340, 0));
  ImGui::Begin("Paused", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
  if (ImGui::Button("Resume", ImVec2(-1, 40))) {
    impl->gameMenu = false;
    paused = false;
    input.setRelativeMouse(true);
  }
  if (ImGui::Button("Save", ImVec2(-1, 40))) saveWorld();
  if (!release && ImGui::Button("Open in editor", ImVec2(-1, 40))) {
    impl->gameMenu = false;
    paused = false;
    mode = Mode::Editor;
    input.setRelativeMouse(false);
  }
  if (ImGui::Button("Quit", ImVec2(-1, 40))) {
    saveWorld();
    quit = true;
  }
  ImGui::End();
}

}  // namespace kosmos
