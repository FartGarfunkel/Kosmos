// project.cpp: game projects. The engine edits one project at a time: projects/<name>/ holds project.json, game/
// (C++ game code, built to libgame_<name>.so and hot-swapped), scenes/, assets/, data/. New projects start from a
// template world: a flat open world (driving, RPG, survival), a space system (planets, orbits) or an empty stage.
#include <algorithm>
#include <cctype>
#include <filesystem>

#include "app.h"
#include "twod.h"

namespace fs = std::filesystem;

namespace kosmos {

std::vector<std::string> listProjects() {
  std::vector<std::string> r;
  for (auto& d : listDir(paths::root() + "/projects", true))
    if (fileExists(paths::root() + "/projects/" + d + "/project.json")) r.push_back(d);
  return r;
}

// a project folder from a name or a path; empty if it is not a project
std::string resolveProject(const std::string& p) {
  if (p.empty()) return "";
  if (fileExists(p + "/project.json")) return p;
  std::string inRoot = paths::root() + "/projects/" + p;
  if (fileExists(inRoot + "/project.json")) return inRoot;
  return "";
}

// ---- template worlds --------------------------------------------------------------------------------------------------
// A flat world is a Terrain with shape Plane on an entity at the origin: the same smooth voxel terrain as planets
// (dig, build, caves, LOD), endless in x and z. A World component gives gravity; a Sun entity with Star + DayCycle
// lights it and walks the sky.
void buildFlatWorld(Scene& sc, u64 seed) {
  sc.clear();
  sc.name = "Flat world";
  Entity* world = sc.create("World");
  sc.add<World>(world);
  Entity* land = sc.create("Land");
  Terrain* t = sc.add<Terrain>(land);
  t->p.shape = TerrainShape::Plane;
  t->p.seed = seed ? seed : 1234;
  t->p.radius = 2500;   // feature scale on a plane
  t->p.continentHeight = 25;
  t->p.mountainHeight = 120;
  t->p.mountainFreq = 0.8f;
  t->p.hillHeight = 10;
  t->p.maxHeight = 220;
  t->p.ocean = true;
  t->p.seaLevel = -8;
  t->p.snowLine = 150;
  t->onEdited(sc, Field{});
  Atmosphere* a = sc.add<Atmosphere>(land);
  a->height = 60000;
  a->density = 1.0f;
  a->mie = 0.5f;
  Entity* sun = sc.create("Sun");
  sc.add<Star>(sun);
  sc.add<DayCycle>(sun);
  Entity* sp = sc.create("Spawn", land->id);
  sc.add<SpawnPoint>(sp);
  sp->pos = dvec3(0, 0, 0);   // dropped onto the ground at play
  sc.activeFrame = land->id;
}

void buildEmptyWorld(Scene& sc) {
  sc.clear();
  sc.name = "Empty";
  Entity* world = sc.create("World");
  sc.add<World>(world);
  Entity* sun = sc.create("Sun");
  sc.add<Star>(sun);
  sc.add<DayCycle>(sun);
  Entity* ground = sc.create("Ground");
  RigidBody* rb = sc.add<RigidBody>(ground);
  rb->motion = Motion::Static;
  rb->size = vec3(50, 0.5f, 50);
  rb->color = vec3(0.35f, 0.4f, 0.35f);
  ground->pos = dvec3(0, -0.5, 0);
  Entity* box = sc.create("Box");
  sc.add<RigidBody>(box)->size = vec3(0.5f);
  box->pos = dvec3(0, 3, -4);
  Entity* sp = sc.create("Spawn");
  sc.add<SpawnPoint>(sp);
  sp->pos = dvec3(0, 1, 0);
}

static const char* kGameTemplate = R"(// game.cpp: the game code of this project. Rebuild it (F7 in the editor) and the running editor swaps it in.
// Everything the engine offers is in kosmos.h. Behaviours attach to entities through a Script component (by name);
// per-entity state goes in Script::props (JSON: saved, and kept across hot reloads).
#include <SDL.h>

#include "kosmos.h"

using namespace kosmos;

namespace {

// An example behaviour: spins its entity. Add a Script component with behaviour "Spinner" to any entity.
void spinnerUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  double speed = s.props.value("degreesPerSecond", 45.0);
  e.rot = glm::normalize(glm::angleAxis(glm::radians(speed * dt), dvec3(0, 1, 0)) * e.rot);
}

}  // namespace

KOSMOS_GAME_EXPORT int kosmos_game_api() { return KOSMOS_GAME_API; }

KOSMOS_GAME_EXPORT void kosmos_game_load(Engine* en, bool reload) {
  // The player: the engine's built-in "Character" controller (walk, run, jump, first/third person, gamepad).
  // Replace it with your own behaviour named "Player" when the game needs more.
  registerBehaviour({"Spinner", "Turns its entity round its up axis.", nullptr, nullptr, spinnerUpdate});
  KLOG("game module %s", reload ? "reloaded" : "loaded");
}

KOSMOS_GAME_EXPORT void kosmos_game_unload(Engine*) {}
)";

bool createProject(const std::string& name, const std::string& tmplIn) {
  json kit = (tmplIn == "flat" || tmplIn == "space" || tmplIn == "empty" || tmplIn == "2d") ? json() : projectTemplate(tmplIn);
  if (tmplIn != "flat" && tmplIn != "space" && tmplIn != "empty" && tmplIn != "2d" && kit.is_null()) {
    KERR("no project template '%s' (template.list)", tmplIn.c_str());
    return false;
  }
  std::string tmpl = kit.is_null() ? tmplIn : kit.value("base", std::string("flat"));   // a genre template builds on a base world
  std::string dirName;
  for (char c : name) dirName += std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
  if (dirName.empty()) return false;
  std::string dir = paths::root() + "/projects/" + dirName;
  if (fileExists(dir)) {
    KERR("project %s already exists", dir.c_str());
    return false;
  }
  json pj = {{"name", name}, {"template", tmpl}, {"startScene", "scenes/main.json"},
             {"description", tmpl == "space" ? "A star system with smooth voxel planets." : tmpl == "flat" ? "An endless smooth voxel world."
                             : tmpl == "2d" ? "A 2D platformer level: sprites, tilemaps, 2D lights and physics." : "An empty stage."}};
  writeFile(dir + "/game/game.cpp", kGameTemplate);
  writeFile(dir + "/assets/.keep", "");
  Scene sc;
  if (tmpl == "space") {
    generateSystem(sc, engine().galaxy.homeStar());
    writeFile(dir + "/data/flight/suit.json", "{\n  \"jetpack\": {\"wear\": true}\n}\n");   // space games fly (controllers.cpp)
  }
  else if (tmpl == "flat") buildFlatWorld(sc, kit.is_null() ? hashString(name) : kit.value("seed", hashString(name)));
  else if (tmpl == "2d") build2DWorld(sc, dir);   // twod_template.cpp: placeholder art + a level
  else buildEmptyWorld(sc);
  if (!kit.is_null()) applyProjectTemplate(kit, sc, pj);   // editor_create.cpp: its objects, settings, checklist
  for (const char* k : {"checklist:", "startCameraDone:", "lastScene:", "openScenes:"}) settings().erase(k + dirName);   // (an old project of that name)
  sc.name = name;
  saveJson(dir + "/project.json", pj);
  saveJson(dir + "/scenes/main.json", sc.save());
  sc.clear();
  KLOG("project created: %s (%s). Its game code builds on the next build (F7).", dir.c_str(), tmpl.c_str());
  return true;
}

// A standalone build of the open project: the program, the engine and the project's module, the engine's data,
// shaders and assets, and the project itself, plus play.sh (runs `kosmos --game`). The editor is in the same program
// (dev builds can still open it with --editor); a stripped runtime-only build comes later.
bool exportProject(const std::string& outDir, std::string& err) {
  std::error_code ec;
  std::string proj = paths::projectName();
  if (proj.empty()) {
    err = "no project open";
    return false;
  }
  fs::create_directories(outDir, ec);
  for (std::string f : {std::string("kosmos"), sharedLibName("kosmos_engine"), sharedLibName("game_" + proj)}) {
    fs::copy_file(paths::exeDir() + "/" + f, outDir + "/" + f, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      err = "copy " + f + ": " + ec.message();
      return false;
    }
  }
  for (const char* f : {"libsteam_api.so", "steam_api64.dll", "libsteam_api.dylib"})   // (parity2) a build with the Steam store
    if (fileExists(paths::exeDir() + "/" + f)) fs::copy_file(paths::exeDir() + "/" + f, outDir + "/" + f, fs::copy_options::overwrite_existing, ec);
  for (auto d : {"data", "shaders", "assets"}) {
    fs::remove_all(outDir + "/" + d, ec);
    fs::copy(paths::root() + "/" + d, outDir + "/" + d, fs::copy_options::recursive, ec);
  }
  std::string pd = outDir + "/projects/" + proj;
  fs::remove_all(pd, ec);
  fs::create_directories(pd, ec);
  for (auto& e : fs::directory_iterator(paths::project(), ec))
    if (e.path().filename() != "game") fs::copy(e.path(), pd + "/" + e.path().filename().string(), fs::copy_options::recursive, ec);
  // licences: the notices for code ported into Kosmos, the vendored libraries' list and each library's licence file
  std::string lic = outDir + "/licenses";
  fs::remove_all(lic, ec);
  fs::create_directories(lic, ec);
  for (auto f : {"NOTICES.md", "VERSIONS.md"}) fs::copy_file(paths::root() + "/third_party/" + f, lic + "/" + f, fs::copy_options::overwrite_existing, ec);
  int licFiles = 0;
  for (auto& lib : fs::directory_iterator(paths::root() + "/third_party", ec)) {
    if (!lib.is_directory()) continue;
    for (std::string sub : {"", "/docs"})
      for (auto& f : fs::directory_iterator(lib.path().string() + sub, ec)) {
        std::string n = f.path().filename().string(), low = n;
        for (auto& c : low) c = (char)std::tolower((unsigned char)c);
        bool isLic = low.find("license") != std::string::npos || low.find("licence") != std::string::npos ||
                     low.rfind("copying", 0) == 0 || low.rfind("notice", 0) == 0 || low == "ftl.txt";
        if (!f.is_regular_file() || !isLic) continue;
        fs::create_directories(lic + "/" + lib.path().filename().string(), ec);
        fs::copy_file(f.path(), lic + "/" + lib.path().filename().string() + "/" + n, fs::copy_options::overwrite_existing, ec);
        licFiles++;
      }
  }
  // the game keeps its saves and settings in its own folder, not the editor's
  std::string slug;
  for (char c : engine().project.value("name", proj)) slug += std::isalnum((unsigned char)c) ? c : '-';
  std::string sh = "#!/bin/sh\n# " + engine().project.value("name", proj) + " (built with Kosmos " KOSMOS_VERSION "; licences in licenses/)\n"
                   "cd \"$(dirname \"$0\")\" && exec ./kosmos --game --release --project projects/" + proj +
                   " --userdir \"${XDG_DATA_HOME:-$HOME/.local/share}/" + slug + "\" \"$@\"\n";
  writeFile(outDir + "/play.sh", sh);
  fs::permissions(outDir + "/play.sh", fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
  KLOG("exported %s to %s (run play.sh; %d licence files in licenses/)", proj.c_str(), outDir.c_str(), licFiles);
  return true;
}

}  // namespace kosmos
