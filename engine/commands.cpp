// commands.cpp: the engine's console commands (also the live API's vocabulary: tools/kctl help lists them all).
// Subsystems register their own (audio.*, net.*, physics.*, model.*, nav.*) next to their code.
#include <SDL.h>

#include <algorithm>
#include <filesystem>

#include "app.h"
#include "audio.h"

namespace kosmos {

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
  registerCommand("quit", "close Kosmos", [](auto&) {
    engine().quit = true;
    engine().restartRequested = false;   // (an explicit quit wins over a restart for a rebuild asked the same frame)
    return json("bye");
  });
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
  registerCommand("project.new", "project.new <name> [flat|space|empty|2d]: make a new game project", [](auto& a) {
    if (a.size() < 2) return fail("project.new <name> [flat|space|empty|2d]");
    return json{{"created", createProject(a[1], a.size() > 2 ? a[2] : "flat")}};
  });
  registerCommand("project.export", "project.export [folder] [linux|windows] [nopack] [nostrip]: a standalone build of the open project "
                                    "(default dist/<project>[-windows]; windows from Linux needs the build-win/ cross build)", [](auto& a) {
    ExportOptions o;   // (platform) export.cpp
    for (size_t i = 1; i < a.size(); i++) {
      if (a[i] == "linux" || a[i] == "windows" || a[i] == "host") o.target = a[i];
      else if (a[i] == "nopack") o.pack = false;
      else if (a[i] == "nostrip") o.strip = false;
      else o.out = a[i];
    }
    std::string err;
    if (!exportProject(o, err)) return fail(err);
    bool win = o.target == "windows";
#ifdef _WIN32
    win = o.target != "linux";
#endif
    std::string out = o.out.empty() ? paths::root() + "/dist/" + paths::projectName() + (win ? "-windows" : "") : o.out;
    return json{{"exported", out}, {"run", out + (win ? "/play.bat" : "/play.sh")}, {"target", win ? "windows" : "linux"}, {"packed", o.pack}};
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
    engine().injectInput(0, (int)sc, n, vec2(0));
    return json{{"key", a[1]}, {"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("input.mouse", "input.mouse left|right [frames]: hold a mouse button (tests)", [](auto& a) {
    int b = a.size() > 1 && a[1] == "right" ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
    int n = a.size() > 2 ? std::stoi(a[2]) : 1;
    engine().injectInput(1, b, n, vec2(0));
    return json{{"button", b}, {"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("input.look", "input.look dx dy [frames]: mouse movement in pixels per frame (tests)", [](auto& a) {
    if (a.size() < 3) return fail("input.look dx dy [frames]");
    int n = a.size() > 3 ? std::stoi(a[3]) : 1;
    engine().injectInput(2, 0, n, vec2(std::stof(a[1]), std::stof(a[2])));
    return json{{"frames", n}, {"_deferFrames", n + 1}};
  });
  registerCommand("game.reload", "hot-reload the game module now", [](auto&) { engine().reloadGameModule(); return json(engine().gameModuleStatus); });
  registerCommand("render.shaderdump", "render.shaderdump <folder>: every shader variant's stage sources + manifest.json (tools/shadercheck: SPIR-V portability)", [](auto& a) {
    if (a.size() < 2) return fail("render.shaderdump <folder>");
    json l = renderer().dumpShaderSources(a[1]);
    return json{{"programs", l.size()}, {"folder", a[1]}};
  });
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
  registerCommand("ent.set", "ent.set <entity> <Component.field|Script.props.<key>|name|pos|rot|scale> <json value>", [](auto& a) {
    if (a.size() < 4) return fail("ent.set <entity> <Component.field> <value>");
    Entity* e = entArg(a[1]);
    if (!e) return fail("no such entity");
    Scene& sc = engine().scene;
    json v = parseValue(a[3]);
    editorPushUndo("set");
    if (a[2] == "name") { e->name = v.get<std::string>(); return json("ok"); }
    if (a[2] == "pos") { e->pos = dvec3(v[0].get<double>(), v[1].get<double>(), v[2].get<double>()); return json("ok"); }
    if (a[2] == "rot") { e->rot = glm::normalize(dquat(v[0].get<double>(), v[1].get<double>(), v[2].get<double>(), v[3].get<double>())); return json("ok"); }
    if (a[2] == "scale") { e->scale = v.is_number() ? vec3(v.get<float>()) : vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>()); return json("ok"); }
    auto dot = a[2].find('.');
    if (dot == std::string::npos) return fail("use Component.field");
    if (a[2].rfind("Script.props", 0) == 0) {   // a behaviour setting: Script.props.<key> <json>, or Script.props {...}
      Script* s = e->get<Script>();
      if (!s) return fail("no Script component");
      if (a[2] == "Script.props") {
        if (!v.is_object()) return fail("Script.props takes a JSON object");
        s->props = v;
      } else s->props[a[2].substr(13)] = v;
      return json{{"ok", true}, {"props", s->props}};
    }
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
  // (parity1) tags
  registerCommand("ent.tag", "ent.tag <entity> [tag...] [-tag...]: add tags (-tag removes one); no tags: list them", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    if (!e) return fail("ent.tag <entity> [tag...] [-tag...]");
    if (a.size() > 2) editorPushUndo("tags");
    for (size_t i = 2; i < a.size(); i++)
      if (a[i].size() > 1 && a[i][0] == '-') e->removeTag(a[i].substr(1));
      else e->addTag(a[i]);
    if (a.size() > 2) engine().scene.revision++;
    return json{{"id", e->id}, {"tags", e->tags}};
  });
  registerCommand("ent.tagged", "ent.tagged <tag>: the entities with that tag", [](auto& a) {
    if (a.size() < 2) return fail("ent.tagged <tag>");
    json r = json::array();
    for (u32 id : engine().scene.findTagged(a[1])) r.push_back({{"id", id}, {"name", engine().scene.get(id)->name}});
    return r;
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
  // (undo, redo, history, events: editor_undo.cpp)
  // camera
  registerCommand("cam.get", "the editor camera (world position, forward)", [](auto&) {
    Camera& c = engine().editorCam;
    dvec3 f = c.forward();
    return json{{"pos", {c.pos.x, c.pos.y, c.pos.z}}, {"forward", {f.x, f.y, f.z}}, {"rot", {c.rot.w, c.rot.x, c.rot.y, c.rot.z}}};
  });
  registerCommand("cam.set", "cam.set x y z [lookX lookY lookZ [upX upY upZ]]", [](auto& a) {
    if (a.size() < 4) return fail("cam.set x y z [lx ly lz [ux uy uz]]");
    Camera& c = engine().editorCam;
    c.pos = dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3]));
    dvec3 up = a.size() >= 10 ? glm::normalize(dvec3(std::stod(a[7]), std::stod(a[8]), std::stod(a[9]))) : dvec3(0, 1, 0);   // (polishB: up on a planet)
    if (a.size() >= 7) c.rot = glm::quatLookAt(glm::normalize(dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6])) - c.pos), up);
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
