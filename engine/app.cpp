// app.cpp: the Engine: start-up, the main loop, game mode, play/stop, run-in-window, session restart, the game module,
// engine commands.
#include "app.h"
#include "audio.h"
#include "net.h"
#include "physics_components.h"
#include "graphics.h"

#include <SDL.h>
#include <glad/gl.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl2.h>

#include <algorithm>
#include <filesystem>
#ifndef _WIN32
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace kosmos {

struct Engine::Impl {
  Module game;
  KosmosGameUnloadFn unload = nullptr;
  std::vector<std::pair<int, HudFn>> huds;
  std::vector<std::pair<int, std::function<void(double)>>> updates;
  std::vector<std::pair<int, std::function<void()>>> shutdowns;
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
    settings()["lastProject"] = paths::projectName();
  }
  KLOG("Kosmos %s | project %s | root %s | user %s", KOSMOS_VERSION, proj.empty() ? "(none)" : paths::projectName().c_str(),
       paths::root().c_str(), paths::user().c_str());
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
    impl->imguiIni = paths::userFile("imgui.ini");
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
  if (server) setenv("KOSMOS_AUDIO", "off", 1);   // a dedicated server plays no sound
  registerAudioComponents();   // audio.h: the device and mixer, audio components, audio.* commands, the Audio panel
  registerNetComponents();     // net.h: sessions, replication, the Network panel
  registerPhysicsComponents();
  registerGraphicsComponents();   // MeshRenderer, Light, Animator, model./light./anim. commands, Rendering panel
  registerCommands();
  autoRestart = settings().value("autoRestart", true);
  impl->engineMTime = fileMTime(paths::exeDir() + "/" + sharedLibName("kosmos_engine"));
  impl->exeMTime = fileMTime(paths::exeDir() + "/kosmos");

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
  loadGameModule();
  if (!argFlag(argc, argv, "--no-live")) liveStart(atoi(argValue(argc, argv, "--live-port", server ? "7870" : "7878").c_str()));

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
}

// ---- sessions: restart into the same state ---------------------------------------------------------------------------
void Engine::requestRestart(const std::string& why) {
  json j;
  j["scene"] = playing() ? impl->playSnapshot : scene.save();
  j["path"] = scene.path;
  j["cam"] = {{"pos", {editorCam.pos.x, editorCam.pos.y, editorCam.pos.z}}, {"rot", {editorCam.rot.w, editorCam.rot.x, editorCam.rot.y, editorCam.rot.z}}};
  j["selected"] = editorSelection();
  j["timeScale"] = scene.timeScale;
  saveJson(paths::userFile("session.json"), j);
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
bool Engine::gameWindowRunning() {
#ifndef _WIN32
  if (impl->child <= 0) return false;
  int st = 0;
  if (waitpid(impl->child, &st, WNOHANG) == impl->child) {
    KLOG("game window closed");
    impl->child = -1;
    return false;
  }
  return true;
#else
  return false;
#endif
}
void Engine::stopGameWindow() {
#ifndef _WIN32
  if (impl->child > 0) kill(impl->child, SIGTERM);
#endif
}
bool Engine::runGameWindow() {
#ifndef _WIN32
  if (gameWindowRunning()) stopGameWindow();
  std::string path = paths::userFile("run/scene.json");
  saveJson(path, playing() ? impl->playSnapshot : scene.save());
  std::string exe = paths::exeDir() + "/kosmos";
  std::vector<std::string> a = {exe, "--game", "--project", paths::project(), "--scene", path, "--userdir", paths::user(),
                                "--live-port", "7880", "--focus", std::to_string(focusPlanet())};
  std::vector<char*> av;
  for (auto& x : a) av.push_back(x.data());
  av.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawn(&pid, exe.c_str(), nullptr, nullptr, av.data(), environ) != 0) {
    KERR("could not start the game window");
    return false;
  }
  impl->child = pid;
  KLOG("game running in its own window (pid %d, live API 7880+)", (int)pid);
  return true;
#else
  KWARN("Run in window: not on Windows yet (use Play)");
  return false;
#endif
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
  std::thread([this, dir] {
    KLOG("building the game module...");
    // re-configure first: a new project's module target only exists after cmake has seen its folder
    std::string cmd = "cmake -S \"" + paths::root() + "\" -B \"" + dir + "\" > /dev/null 2>&1; cmake --build \"" + dir +
                      "\" --target game_" + paths::projectName() + " 2>&1";
    FILE* f = popen(cmd.c_str(), "r");
    bool errors = false;
    if (f) {
      char line[2048];
      while (fgets(line, sizeof line, f)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        bool err = l.find("error") != std::string::npos;
        errors |= err;
        if (err || l.find("warning") != std::string::npos) logMsg(err ? LogLevel::Error : LogLevel::Warn, "build: %s", l.c_str());
      }
      int rc = pclose(f);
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
    return rc;
  }
  double last = nowSeconds();
  while (!quit) {
    double t = nowSeconds();
    dt = std::min(t - last, 0.1);
    last = t;
    time += dt;
    frameOnce();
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
  Character* c = physics().createCharacter(e->pos, 1.8f, 0.35f, entity);
  impl->chars[entity] = c;
  return c;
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

void Engine::play() {
  if (playing()) return;
  impl->playSnapshot = scene.save();
  impl->playReturn = mode;
  physics().clear();
  scene.playing = true;
  paused = false;
  if (players.empty()) addLocalPlayer(-1);
  u32 pl = 0;
  for (auto& [id, e] : scene.entities())
    if (auto* s = e->get<Script>(); s && (s->behaviour == "Player" || s->behaviour == "Character") && s->props.value("local", 0) == 0) pl = id;
  if (!pl) pl = spawnPlayer(0);
  else scene.activeFrame = scene.bodyOf(pl);
  players[0].entity = pl;
  if (!findBehaviour("Player")) KWARN("play: no 'Player' behaviour (is the game module loaded? see Console)");
  KLOG("play");
}

void Engine::stop() {
  if (!playing()) return;
  for (auto& [id, e] : scene.entities())
    if (auto* s = e->get<Script>(); s && s->started)
      if (auto* b = findBehaviour(s->behaviour); b && b->stop) b->stop(scene, *e, *s);
  for (auto& [id, e] : scene.entities()) {
    if (auto* t = e->get<Terrain>()) t->rt->dropColliders();
    if (auto* g = e->get<Grid>(); g && g->body != NO_BODY) { physics().remove(g->body); g->body = NO_BODY; }
    if (auto* r = e->get<RigidBody>(); r && r->body != NO_BODY) { physics().remove(r->body); r->body = NO_BODY; }
  }
  impl->chars.clear();
  physics().clear();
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
  dvec3 g(0);
  for (auto& [id, e] : scene.entities())
    if (World* w = e->get<World>()) g = dvec3(w->gravity);
  physics().gravityAt = [fb, g](dvec3 p) { return fb ? fb->gravityAt(p) : g; };   // planets pull to their centre
  // bodies for props and grids in the active frame
  for (auto& [id, e] : scene.entities()) {
    RigidBody* rb = e->get<RigidBody>();
    if (!rb || rb->body != NO_BODY || e->parent != scene.activeFrame) continue;
    BodyDesc d;
    d.shape = rb->shape == PropShape::Box ? makeBoxShape(rb->size) : rb->shape == PropShape::Sphere ? makeSphereShape(rb->size.x) : makeCapsuleShape(rb->size.y, rb->size.x);
    d.pos = e->pos;
    d.rot = e->rot;
    d.motion = rb->motion;
    d.density = rb->density;
    d.friction = rb->friction;
    d.restitution = rb->restitution;
    d.layer = rb->layer;
    d.sensor = rb->isSensor;
    d.user = id;
    rb->body = physics().add(d);
  }
  // behaviours (game module)
  std::vector<u32> ids;
  for (auto& [id, e] : scene.entities())
    if (e->get<Script>()) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (u32 id : ids) {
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
  if (step > 0) physics().step((float)step);
  // bodies back to entities; physics viewers (terrain colliders follow them)
  scene.physicsViewers.clear();
  Terrain* frameT = frameE ? frameE->get<Terrain>() : nullptr;
  std::erase_if(impl->chars, [this](auto& kv) {   // characters whose entity is gone (deleted, a player who left)
    if (scene.get(kv.first)) return false;
    physics().destroyCharacter(kv.second);
    return true;
  });
  for (auto& [id, c] : impl->chars) {
    // safety net: a character more than half a metre inside solid ground (it tunnelled, or the ground's colliders
    // were not built yet while it fell fast) is lifted back onto the surface instead of falling to the core
    if (frameT && frameT->rt->density(c->position()) < -0.5f) {
      dvec3 g = frameT->rt->groundBelow(c->position());
      c->setPosition(g + frameT->rt->upAt(g) * (double)(c->height * 0.5f + 0.1f));
      c->setVelocity(vec3(0));
      KWARN("character %u was inside the ground: put back on the surface", id);
    }
    if (Entity* e = scene.get(id)) e->pos = c->position();
    scene.physicsViewers.push_back({scene.activeFrame, c->position()});
  }
  for (auto& [id, e] : scene.entities()) {
    BodyId b = NO_BODY;
    if (auto* rb = e->get<RigidBody>(); rb && rb->motion == Motion::Dynamic) b = rb->body;
    if (auto* g = e->get<Grid>(); g && g->physicsMode == GridPhysics::Dynamic) b = g->body;
    if (b == NO_BODY) continue;
    physics().transform(b, e->pos, e->rot);
    if (physics().isActive(b)) scene.physicsViewers.push_back({scene.activeFrame, e->pos});
  }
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
  std::string path = paths::userFile("worlds/" + worldName + "/scene.json");
  if (fileExists(path) && seed == 0) {
    loadScene(path);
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
    scene.path = path;
  }
  players.clear();
  addLocalPlayer(-1);
  setMode(Mode::Game);
  play();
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
  settings()["lastProject"] = std::filesystem::path(dir).filename().string();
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
  load(this, impl->game.generation() > 1);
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
  if (impl->unload) impl->unload(this);
  dropModuleCommands(GAME_MODULE);
  dropModuleBehaviours(GAME_MODULE);
  dropModuleComponentTypes(GAME_MODULE);
  std::erase_if(impl->huds, [](auto& h) { return h.first == GAME_MODULE; });
  std::erase_if(impl->updates, [](auto& h) { return h.first == GAME_MODULE; });
  std::erase_if(impl->shutdowns, [](auto& h) { return h.first == GAME_MODULE; });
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

void Engine::addHud(HudFn fn) { impl->huds.push_back({currentModule(), std::move(fn)}); }
void Engine::addUpdateHook(std::function<void(double)> fn) { impl->updates.push_back({currentModule(), std::move(fn)}); }
void Engine::addShutdownHook(std::function<void()> fn) { impl->shutdowns.push_back({currentModule(), std::move(fn)}); }
void Engine::drawHud(LocalPlayer& p, ivec4 r) {
  for (auto& [m, fn] : impl->huds) fn(p, r);
}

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
  origin = cam.pos;
  dir = glm::normalize(cam.rot * glm::normalize(d));
  return true;
}

bool Engine::raycastWorld(dvec3 o, dvec3 dir, double maxDist, dvec3& hit, dvec3& normal, u32& entity) const {
  double best = maxDist;
  bool any = false;
  for (auto& [id, e] : scene.entities()) {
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
  input.beginFrame();
  SDL_Event ev;
  while (SDL_PollEvent(&ev)) {
    ImGui_ImplSDL2_ProcessEvent(&ev);
    input.handle(ev);
  }
  if (input.quit) quit = true;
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
  ImGui::NewFrame();
  input.uiWantsKeyboard = ImGui::GetIO().WantCaptureKeyboard;
  input.uiWantsMouse = ImGui::GetIO().WantCaptureMouse;

  impl->watcher.poll();
  renderer().pollShaderChanges();
  if (time - impl->lastModuleCheck > 0.5) {   // the game module was rebuilt: swap it in, live
    impl->lastModuleCheck = time;
    if (impl->game.loaded() && impl->game.changedOnDisk() && !building) reloadGameModule();
    else if (!impl->game.loaded() && !building && fileExists(moduleFile())) loadGameModule();   // first build of a new project
    // the engine itself was rebuilt: restart into this session once the build has settled (all outputs quiet 1.5 s)
    if (mode == Mode::Editor && autoRestart) {
      i64 e = fileMTime(paths::exeDir() + "/" + sharedLibName("kosmos_engine")), x = fileMTime(paths::exeDir() + "/kosmos");
      if ((e && e != impl->engineMTime) || (x && x != impl->exeMTime)) {
        if (impl->engineChangedAt == 0) KLOG("engine rebuilt: restarting when the build settles");
        static i64 lastE = 0, lastX = 0, lastG = 0;
        i64 g = fileMTime(paths::exeDir() + "/" + sharedLibName("kosmos_game"));
        if (e != lastE || x != lastX || g != lastG) impl->engineChangedAt = time;
        lastE = e, lastX = x, lastG = g;
        if (time - impl->engineChangedAt > 1.5) requestRestart("engine rebuilt");
      }
    }
  }
  jobs().pumpMain();
  livePump();
  if (input.pressed(SDL_SCANCODE_F11)) window.setFullscreen(!window.fullscreen());

  ivec2 ws = window.size();
  if (mode == Mode::Editor) {
    editorFrame();
  } else {
    if (input.pressed(SDL_SCANCODE_ESCAPE) || (!players.empty() && players[0].pad >= 0 && players[0].pad < (int)input.pads.size() && input.pads[players[0].pad].pressed(PAD_START))) {
      impl->gameMenu = !impl->gameMenu;
      paused = impl->gameMenu;
      input.setRelativeMouse(!impl->gameMenu);
    }
    // join: Start on an unused pad adds a split-screen player
    for (int i = 0; i < (int)input.pads.size(); i++) {
      bool used = false;
      for (auto& p : players) used |= p.pad == i;
      if (!used && input.pads[i].pressed(PAD_START) && players.size() < 4) {
        LocalPlayer& lp = addLocalPlayer(i);
        lp.entity = spawnPlayer(lp.index);
        KLOG("player %d joined (pad %d)", lp.index + 1, i);
      }
    }
    gameInput = !impl->gameMenu && !input.uiWantsKeyboard;
    scene.lodViewers.clear();
    for (auto& p : players) scene.lodViewers.push_back(p.cam.pos);
    scene.update(paused ? 0 : dt);
    updatePlay(dt);
    layoutPlayers(ws);
    FrameScene fs;
    scene.buildFrame(fs);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ws.x, ws.y);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    for (auto& p : players) {
      p.view.resize(ivec2(p.rect.z, p.rect.w));
      renderer().render(p.view, p.cam, fs, rs);
      renderer().blitToScreen(p.view, ws, p.rect);
    }
    drawGameUi();
  }

  for (auto& [m, fn] : impl->updates) fn(dt);
  // UI on top
  ImGui::Render();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, ws.x, ws.y);
  if (mode == Mode::Editor) {
    glClearColor(0.06f, 0.07f, 0.09f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

  // screenshots asked for this frame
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
      if (mode == Mode::Game || (mode == Mode::Editor && playing() && s.view >= 0)) {
        int i = std::clamp(s.view < 0 ? 0 : s.view, 0, std::max(0, (int)players.size() - 1));
        if (!players.empty()) vt = &players[i].view;
      }
      renderer().screenshot(*vt, s.path);
    }
    lastScreenshot = s.path;
  }
  impl->shots.clear();
  window.swap();
  renderer().endFrame();

  if (smokeFrames > 0 && (int)frame == smokeFrames) {
    if (!smokeShot.empty()) requestScreenshot(smokeShot, -2);
  }
  if (smokeFrames > 0 && (int)frame >= smokeFrames + 1) quit = true;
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
  if (ImGui::Button("Open in editor", ImVec2(-1, 40))) {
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

// ---- engine commands (console, live API) ----------------------------------------------------------------------------
static Entity* entArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  if (s == "selected" || s == "sel") return sc.get(editorSelection());
  return sc.find(s);
}
static json parseValue(const std::string& s) {
  try {
    return json::parse(s);
  } catch (...) {
    return json(s);
  }
}
static json fail(const std::string& m) { return json{{"error", m}}; }

void Engine::registerCommands() {
  registerCommand("help", "list commands", [](auto&) {
    json r = json::object();
    for (auto& c : commands()) r[c.name] = c.help;
    return r;
  });
  registerCommand("version", "engine version", [](auto&) { return json(KOSMOS_VERSION); });
  registerCommand("quit", "close Kosmos", [](auto&) { engine().quit = true; return json("bye"); });
  registerCommand("mode", "mode editor|game: the editor, or the game full-window in this process", [](auto& a) {
    if (a.size() < 2) return json(engine().mode == Mode::Editor ? "editor" : "game");
    engine().setMode(a[1] == "game" ? Mode::Game : Mode::Editor);
    return json("ok");
  });
  registerCommand("project.list", "the game projects (projects/*)", [](auto&) {
    json r = json::array();
    for (auto& p : listProjects()) r.push_back(p);
    return json{{"open", paths::projectName()}, {"projects", r}};
  });
  registerCommand("project.open", "project.open <name>: switch to another game project (restarts the editor)", [](auto& a) {
    if (a.size() < 2) return fail("project.open <name>");
    engine().openProject(a[1]);
    return json("opening");
  });
  registerCommand("project.new", "project.new <name> [flat|space|empty]: make a new game project", [](auto& a) {
    if (a.size() < 2) return fail("project.new <name> [flat|space|empty]");
    return json{{"created", createProject(a[1], a.size() > 2 ? a[2] : "flat")}};
  });
  registerCommand("project.export", "project.export [folder]: a standalone build of the open project (default dist/<project>)", [](auto& a) {
    std::string out = a.size() > 1 ? a[1] : paths::root() + "/dist/" + paths::projectName();
    std::string err;
    bool ok = exportProject(out, err);
    return ok ? json{{"exported", out}, {"run", out + "/play.sh"}} : fail(err);
  });
  registerCommand("world.flat", "world.flat [seed]: replace the scene with an endless flat world", [](auto& a) {
    editorPushUndo("flat world");
    if (engine().playing()) engine().stop();
    buildFlatWorld(engine().scene, a.size() > 1 ? std::stoull(a[1]) : 0);
    return json("ok");
  });
  registerCommand("run", "run the game in its own window (a second process on the current scene)", [](auto&) {
    return json{{"started", engine().runGameWindow()}};
  });
  registerCommand("engine.restart", "restart the engine into the same session (after engine code changed)", [](auto&) {
    engine().requestRestart("asked for");
    return json("restarting");
  });
  registerCommand("game.build", "build the game module (it hot-swaps when the build finishes)", [](auto&) {
    engine().buildGame();
    return json("building (see the log)");
  });
  registerCommand("play", "start play mode", [](auto&) { engine().play(); return json("playing"); });
  registerCommand("stop", "stop play mode (restores the scene)", [](auto&) { engine().stop(); return json("stopped"); });
  registerCommand("pause", "pause/unpause the game", [](auto&) { engine().paused = !engine().paused; return json(engine().paused); });
  registerCommand("stats", "frame, render, terrain and physics numbers", [](auto&) {
    Engine& e = engine();
    json t = json::array();
    for (auto& [id, en] : e.scene.entities())
      if (auto* tr = en->get<Terrain>()) {
        auto& s = tr->rt->stats();
        t.push_back({{"planet", en->name}, {"chunks", s.chunks}, {"drawn", s.drawn}, {"queued", s.queued}, {"triangles", s.triangles},
                     {"gpuMB", s.gpuBytes / 1048576.0}, {"edits", s.edits}, {"colliders", s.colliders}, {"genMs", s.lastGenMs}});
      }
    return json{{"fps", e.fps}, {"frameMs", e.frameMs}, {"gpuMs", renderer().stats.gpuMs}, {"drawCalls", renderer().stats.drawCalls},
                {"triangles", renderer().stats.triangles}, {"meshMB", renderer().meshBytes() / 1048576.0}, {"jobsQueued", jobs().queued()},
                {"bodies", physics().bodyCount()}, {"activeBodies", physics().activeCount()}, {"terrain", t}, {"playing", e.playing()},
                {"simTime", e.scene.time}};
  });
  registerCommand("log", "log [n]: the last n log lines", [](auto& a) {
    size_t n = a.size() > 1 ? std::stoul(a[1]) : 40;
    json r = json::array();
    u64 last = logLastId();
    for (auto& l : logSince(last > n ? last - n : 0, n)) r.push_back(l.text);
    return r;
  });
  registerCommand("screenshot", "screenshot [path] [view|window]: PNG of the view (or the whole window with UI)", [](auto& a) {
    std::string p = a.size() > 1 && a[1] != "-" ? a[1] : paths::userFile(strf("screenshots/shot_%llu.png", (unsigned long long)engine().frame));
    int view = a.size() > 2 ? (a[2] == "window" ? -2 : std::stoi(a[2])) : -1;
    engine().requestScreenshot(p, view);
    return json{{"path", p}, {"_deferFrames", 1}};
  });
  registerCommand("wait", "wait n frames (live API)", [](auto& a) { return json{{"waited", a.size() > 1 ? std::stoi(a[1]) : 1}, {"_deferFrames", a.size() > 1 ? std::stoi(a[1]) : 1}}; });
  registerCommand("input.key", "input.key <SDL key name, e.g. W, Space, Left Shift> [frames]: hold a key (tests)", [](auto& a) {
    if (a.size() < 2) return fail("input.key <name> [frames]");
    SDL_Scancode sc = SDL_GetScancodeFromName(a[1].c_str());
    if (sc == SDL_SCANCODE_UNKNOWN) return fail("unknown key " + a[1]);
    int n = a.size() > 2 ? std::stoi(a[2]) : 1;
    engine().impl->inject.push_back({0, (int)sc, n, vec2(0)});
    return json{{"key", a[1]}, {"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("input.mouse", "input.mouse left|right [frames]: hold a mouse button (tests)", [](auto& a) {
    int b = a.size() > 1 && a[1] == "right" ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
    int n = a.size() > 2 ? std::stoi(a[2]) : 1;
    engine().impl->inject.push_back({1, b, n, vec2(0)});
    return json{{"button", b}, {"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("input.look", "input.look dx dy [frames]: mouse movement in pixels per frame (tests)", [](auto& a) {
    if (a.size() < 3) return fail("input.look dx dy [frames]");
    int n = a.size() > 3 ? std::stoi(a[3]) : 1;
    engine().impl->inject.push_back({2, 0, n, vec2(std::stof(a[1]), std::stof(a[2]))});
    return json{{"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("game.reload", "hot-reload the game module now", [](auto&) { engine().reloadGameModule(); return json(engine().gameModuleStatus); });
  registerCommand("render.reload", "recompile shaders", [](auto&) { renderer().reloadShaders(); return json(renderer().shaderLog().empty() ? "ok" : renderer().shaderLog()); });
  registerCommand("render.view", "render.view 0..5: lit, normals, LOD, AO, materials, faces", [](auto& a) { engine().rs.debugView = a.size() > 1 ? std::stoi(a[1]) : 0; return json(engine().rs.debugView); });
  registerCommand("render.wire", "toggle wireframe", [](auto&) { engine().rs.wireframe = !engine().rs.wireframe; return json(engine().rs.wireframe); });
  registerCommand("render.set", "render.set exposure|ambient|skirts|atmosphere|stars|bounds <value>", [](auto& a) {
    if (a.size() < 3) return fail("render.set <name> <value>");
    auto& rs = engine().rs;
    float v = std::stof(a[2]);
    if (a[1] == "exposure") rs.exposure = v;
    else if (a[1] == "ambient") rs.ambient = v;
    else if (a[1] == "skirts") rs.skirts = v != 0;
    else if (a[1] == "atmosphere") rs.atmosphere = v != 0;
    else if (a[1] == "stars") rs.stars = v != 0;
    else if (a[1] == "bounds") rs.showChunkBounds = v != 0;
    else return fail("unknown setting");
    return json("ok");
  });
  registerCommand("materials.reload", "reload data/materials.json", [](auto&) { materials().load(); return json(materials().count()); });
  // scenes
  registerCommand("scene.info", "name, path, entity count, time", [](auto&) {
    Scene& s = engine().scene;
    return json{{"name", s.name}, {"path", s.path}, {"entities", s.entities().size()}, {"time", s.time}, {"timeScale", s.timeScale},
                {"starId", std::to_string(s.starId)}, {"activeFrame", s.activeFrame}, {"playing", s.playing}};
  });
  registerCommand("scene.save", "scene.save [path]", [](auto& a) {
    std::string p = a.size() > 1 ? a[1] : (engine().scene.path.empty() ? paths::projectFile("scenes/" + engine().scene.name + ".json") : engine().scene.path);
    return json{{"saved", engine().saveScene(p)}, {"path", p}};
  });
  registerCommand("scene.load", "scene.load <path>", [](auto& a) {
    if (a.size() < 2) return fail("scene.load <path>");
    return json{{"loaded", engine().loadScene(a[1])}};
  });
  registerCommand("scene.system", "scene.system [starId|home|random]: generate a star system", [](auto& a) {
    Engine& e = engine();
    StarInfo s = e.galaxy.homeStar();
    if (a.size() > 1 && a[1] == "random") {
      Rng r((u64)(nowSeconds() * 1e6));
      double ang = r.range(0, TAU), rad = r.range(8000, 40000);
      auto near = e.galaxy.starsNear(dvec3(std::cos(ang) * rad, r.range(-100, 100), std::sin(ang) * rad), 40, 200);
      if (!near.empty()) s = near[r.next() % near.size()];
    } else if (a.size() > 1 && a[1] != "home") {
      if (!e.galaxy.star(std::stoull(a[1]), s)) return fail("no such star");
    }
    e.newSystem(s);
    return json{{"system", s.name}, {"class", starClassName(s.cls)}, {"starId", std::to_string(s.id)}};
  });
  registerCommand("time.scale", "time.scale <x>: simulation speed (orbits, days)", [](auto& a) {
    if (a.size() > 1) engine().scene.timeScale = std::stod(a[1]);
    return json(engine().scene.timeScale);
  });
  registerCommand("time.set", "time.set <seconds>", [](auto& a) {
    if (a.size() > 1) engine().scene.time = std::stod(a[1]);
    return json(engine().scene.time);
  });
  // entities
  registerCommand("ent.list", "all entities (id, name, parent, components)", [](auto&) {
    json r = json::array();
    std::vector<u32> ids;
    for (auto& [id, e] : engine().scene.entities()) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    for (u32 id : ids) {
      Entity* e = engine().scene.get(id);
      json c = json::array();
      for (auto& k : e->comps) c.push_back(k->typeName());
      r.push_back({{"id", id}, {"name", e->name}, {"parent", e->parent}, {"components", c}});
    }
    return r;
  });
  registerCommand("ent.get", "ent.get <id|name|selected> [Component[.field]]", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("no such entity");
    json j = entityToJson(*e);
    WorldXf w = engine().scene.world(e);
    j["worldPos"] = {w.pos.x, w.pos.y, w.pos.z};
    if (a.size() < 3) return j;
    auto dot = a[2].find('.');
    std::string comp = a[2].substr(0, dot);
    if (!j["components"].contains(comp)) return fail("no component " + comp);
    if (dot == std::string::npos) return j["components"][comp];
    std::string f = a[2].substr(dot + 1);
    if (!j["components"][comp].contains(f)) return fail("no field " + f);
    return j["components"][comp][f];
  });
  registerCommand("ent.set", "ent.set <entity> <Component.field|name|pos|rot> <json value>", [](auto& a) {
    if (a.size() < 4) return fail("ent.set <entity> <Component.field> <value>");
    Entity* e = entArg(a[1]);
    if (!e) return fail("no such entity");
    Scene& sc = engine().scene;
    json v = parseValue(a[3]);
    editorPushUndo("set");
    if (a[2] == "name") { e->name = v.get<std::string>(); return json("ok"); }
    if (a[2] == "pos") { e->pos = dvec3(v[0].get<double>(), v[1].get<double>(), v[2].get<double>()); return json("ok"); }
    if (a[2] == "rot") { e->rot = glm::normalize(dquat(v[0].get<double>(), v[1].get<double>(), v[2].get<double>(), v[3].get<double>())); return json("ok"); }
    auto dot = a[2].find('.');
    if (dot == std::string::npos) return fail("use Component.field");
    Component* c = e->get(a[2].substr(0, dot));
    if (!c) return fail("no such component");
    const ComponentType* t = componentType(c->typeName());
    std::string fname = a[2].substr(dot + 1);
    for (auto& f : t->fields)
      if (f.name == fname) {
        if (!fieldSet(c, f, v)) return fail("bad value for " + fname);
        c->onEdited(sc, f);
        return json{{"ok", true}, {"value", fieldGet(c, f)}};
      }
    return fail("no field " + fname);
  });
  registerCommand("ent.create", "ent.create <name> [parent] [Component...]", [](auto& a) {
    if (a.size() < 2) return fail("ent.create <name> [parent]");
    editorPushUndo("create");
    Entity* p = a.size() > 2 ? entArg(a[2]) : nullptr;
    Entity* e = engine().scene.create(a[1], p ? p->id : 0);
    for (size_t i = 3; i < a.size(); i++) engine().scene.addComponent(e, a[i]);
    editorSelection() = e->id;
    return json{{"id", e->id}};
  });
  registerCommand("ent.delete", "ent.delete <entity>", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("no such entity");
    editorPushUndo("delete");
    engine().scene.destroy(e->id);
    return json("deleted");
  });
  registerCommand("ent.add", "ent.add <entity> <Component>", [](auto& a) {
    Entity* e = a.size() > 2 ? entArg(a[1]) : nullptr;
    if (!e) return fail("ent.add <entity> <Component>");
    editorPushUndo("add component");
    return json{{"ok", engine().scene.addComponent(e, a[2]) != nullptr}};
  });
  registerCommand("prefab.save", "prefab.save <entity> [name]: save it (and its children) as a prefab", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("no such entity");
    return json{{"saved", savePrefab(e->id, a.size() > 2 ? a[2] : e->name)}};
  });
  registerCommand("prefab.spawn", "prefab.spawn <name or path> [x y z]: place a prefab or model (default: in front of the editor camera)", [](auto& a) {
    if (a.size() < 2) return fail("prefab.spawn <name|path> [x y z]");
    std::string p = a[1];
    if (!fileExists(p)) p = paths::projectFile("prefabs/" + a[1] + ".prefab.json");
    if (!fileExists(p)) p = paths::projectFile(a[1]);
    if (!fileExists(p)) return fail("no such prefab/model");
    Engine& en = engine();
    dvec3 at = a.size() > 4 ? dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])) : en.editorCam.pos + en.editorCam.forward() * 6.0;
    return json{{"id", spawnAsset(p, at, 0)}};
  });
  registerCommand("select", "select <entity>", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    editorSelection() = e ? e->id : 0;
    return json(editorSelection());
  });
  registerCommand("undo", "undo the last editor change", [](auto&) { return json(editorUndo()); });
  registerCommand("redo", "redo", [](auto&) { return json(editorRedo()); });
  // camera
  registerCommand("cam.get", "the editor camera (world position, forward)", [](auto&) {
    Camera& c = engine().editorCam;
    dvec3 f = c.forward();
    return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}, {"forward", {f.x, f.y, f.z}}, {"rot", {c.rot.w, c.rot.x, c.rot.y, c.rot.z}}};
  });
  registerCommand("cam.set", "cam.set x y z [lookX lookY lookZ]", [](auto& a) {
    if (a.size() < 4) return fail("cam.set x y z [lx ly lz]");
    Camera& c = engine().editorCam;
    c.pos = dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3]));
    if (a.size() >= 7) c.rot = glm::quatLookAt(glm::normalize(dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6])) - c.pos), dvec3(0, 1, 0));
    return json("ok");
  });
  registerCommand("cam.goto", "cam.goto <entity> [altitude m] [lat deg] [lon deg]: put the editor camera over a body, looking at its horizon", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("no such entity");
    Scene& sc = engine().scene;
    WorldXf xf = sc.world(e);
    Body* b = e->get<Body>();
    double alt = a.size() > 2 ? std::stod(a[2]) : (b ? b->radius * 2 : 20);
    dvec3 dirL;
    if (a.size() > 4) {
      double lat = glm::radians(std::stod(a[3])), lon = glm::radians(std::stod(a[4]));
      dirL = dvec3(std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon));
    } else {   // the day side, halfway to the terminator: low sun, long shadows
      dvec3 toSun(0, 1, 0);
      for (auto& [sid, se] : sc.entities())
        if (se->get<Star>()) toSun = glm::normalize(xf.toLocal(sc.world(se.get()).pos));
      dvec3 side = glm::normalize(glm::cross(toSun, std::abs(toSun.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0)));
      dirL = glm::normalize(toSun * std::cos(glm::radians(55.0)) + side * std::sin(glm::radians(55.0)));
    }
    double r = b ? b->radius : 0;
    if (Terrain* tf = e->get<Terrain>(); tf && tf->p.shape == TerrainShape::Plane) {   // flat world: over the origin
      dvec3 g = tf->rt->groundBelow(dvec3(0));
      Camera& c = engine().editorCam;
      c.pos = xf.toWorld(g + dvec3(0, alt, 0));
      c.rot = glm::quatLookAt(glm::normalize(xf.rot * dvec3(0, -std::min(1.0, alt / 400.0), -1)), xf.rot * dvec3(0, 1, 0));
      return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}, {"ground", g.y}};
    }
    if (Terrain* t = e->get<Terrain>(); t && alt < r) r = t->rt->surfaceRadius(dirL);
    else if (Terrain* t2 = e->get<Terrain>()) r = std::max(r, t2->rt->surfaceRadius(dirL));
    dvec3 upW = xf.rot * dirL;
    Camera& c = engine().editorCam;
    c.pos = xf.pos + upW * (r + alt);
    dvec3 east = glm::normalize(glm::cross(xf.rot * dvec3(0, 1, 0), upW));
    if (glm::length(east) < 0.1 || std::isnan(east.x)) east = glm::normalize(glm::cross(dvec3(1, 0, 0), upW));
    double tilt = alt > r * 0.5 ? 1.0 : (alt > 50 ? 0.35 : 0.12);
    dvec3 fwd = glm::normalize(glm::cross(upW, east) - upW * tilt);   // toward the horizon, tilted down
    if (alt > r * 0.5) fwd = glm::normalize(xf.pos - c.pos);
    c.rot = glm::quatLookAt(fwd, upW);
    return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}, {"ground", r}};
  });
  // terrain
  registerCommand("terrain.edit", "terrain.edit <planet> dig|add|flatten|paint x y z radius [material]: an edit in planet-local metres", [](auto& a) {
    if (a.size() < 7) return fail("terrain.edit <planet> <kind> x y z r [material]");
    Entity* e = entArg(a[1]);
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t) return fail("no terrain");
    SdfEdit ed;
    ed.kind = a[2] == "add" ? EditKind::Add : a[2] == "flatten" ? EditKind::Flatten : a[2] == "paint" ? EditKind::Paint : EditKind::Dig;
    ed.center = dvec3(std::stod(a[3]), std::stod(a[4]), std::stod(a[5]));
    ed.radius = std::stof(a[6]);
    ed.normal = vec3(t->rt->upAt(ed.center));
    if (a.size() > 7) ed.material = (u8)std::max(1, materials().find(a[7]));
    t->rt->edit(ed);
    return json{{"edits", t->rt->editCount()}};
  });
  registerCommand("terrain.brush", "terrain.brush dig|add|flatten|paint radius [material]: apply at the editor camera's centre", [](auto& a) {
    Engine& en = engine();
    dvec3 o, d, hit, n;
    u32 id = 0;
    en.pickRay(en.editorCam, vec2(0), o, d);
    if (!en.raycastWorld(o, d, 1e7, hit, n, id)) return fail("nothing under the crosshair");
    Entity* e = en.scene.get(id);
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t) return fail("not terrain");
    WorldXf xf = en.scene.world(e);
    SdfEdit ed;
    std::string k = a.size() > 1 ? a[1] : "dig";
    ed.kind = k == "add" ? EditKind::Add : k == "flatten" ? EditKind::Flatten : k == "paint" ? EditKind::Paint : EditKind::Dig;
    ed.center = xf.toLocal(hit);
    ed.radius = a.size() > 2 ? std::stof(a[2]) : 3.0f;
    ed.normal = vec3(t->rt->upAt(ed.center));
    if (a.size() > 3) ed.material = (u8)std::max(1, materials().find(a[3]));
    editorPushUndo("terrain");
    t->rt->edit(ed);
    return json{{"planet", e->name}, {"at", {ed.center.x, ed.center.y, ed.center.z}}, {"edits", t->rt->editCount()}};
  });
  registerCommand("terrain.clear", "terrain.clear <planet>: remove every edit", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    Terrain* t = e ? e->get<Terrain>() : nullptr;
    if (!t) return fail("no terrain");
    editorPushUndo("clear edits");
    t->rt->clearEdits();
    return json("cleared");
  });
  // galaxy
  registerCommand("galaxy.near", "galaxy.near [radius ly]: stars round the current system", [](auto& a) {
    Engine& e = engine();
    StarInfo cur;
    if (!e.galaxy.star(e.scene.starId, cur)) cur = e.galaxy.homeStar();
    double r = a.size() > 1 ? std::stod(a[1]) : 25;
    json out = json::array();
    for (auto& s : e.galaxy.starsNear(cur.posLy, r, 40))
      out.push_back({{"id", std::to_string(s.id)}, {"name", s.name}, {"class", starClassName(s.cls)}, {"ly", glm::distance(s.posLy, cur.posLy)}, {"K", s.temperature}});
    return out;
  });
}

}  // namespace kosmos
