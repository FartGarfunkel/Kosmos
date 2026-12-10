// editor_create.cpp: ready-made objects, genre templates, and the Getting Started checklist.
//  - Create items are JSON files: data/create/*.json (the engine's) and projects/<p>/create/*.json (a project's own,
//    which win by name). An item:
//      {"name", "category", "description", "order",
//       "entities": [...],      // like a prefab: the first is the root; "parent" is another entry's "id"
//       "lift": 0.5,            // metres above the ground where it lands
//       "place": "surface"|"air"|"origin"|"view" (view: at the editor camera, facing its way),
//       "command": "..."}       // instead of entities: a command that makes it (e.g. scatter.add grass)
//    `create.capture <entity> <file>` writes the selected subtree as an item.
//  - Where items appear:
//      * the Create menu: placed where the camera looks;
//      * a quick right-click in the viewport: placed at that spot;
//      * the Hierarchy's "+ Create" button, and its right-click menus: placed in front of the camera, or as a child.
//    Agents use `create <item> [x y z]` and `create.list`.
//  - Project templates are data/templates/*.json:
//      {"key", "name", "description", "base": flat|space|empty|2d, "terrain": {fields}, "items": [{"item", "at": [x, z]}],
//       "checklist": [...], "project": {extra project.json keys}}
//    createProject (project.cpp) calls applyProjectTemplate. The new project opens ready to Play, with its checklist
//    in Getting Started.
//  - Getting Started is a checklist from project.json "checklist": [{"text", "done": condition}]. A condition ticks by
//    itself: playing, saved, selected, moved, created, script, built, help, driving, dug, built-voxel. Without one,
//    you tick it by hand. The ticks are kept per project in the settings.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"

namespace kosmos {

namespace {
struct Item {
  std::string key, name, category, description, file;
  int order = 100;
  json j;
};
std::vector<Item> g_items;
double g_itemsAt = -100;
const char* kCategoryOrder[] = {"Basic", "Lights", "Gameplay", "Characters", "Vehicles", "World", "Audio", "UI", "Building", "2D"};

void loadItems() {
  if (nowSeconds() - g_itemsAt < 2 && !g_items.empty()) return;
  g_itemsAt = nowSeconds();
  g_items.clear();
  auto scan = [](const std::string& dir) {
    for (auto& f : listDir(dir)) {
      if (!f.ends_with(".json")) continue;
      json j;
      if (!loadJson(dir + "/" + f, j) || !j.is_object()) continue;
      Item it;
      it.key = f.substr(0, f.size() - 5);
      it.name = j.value("name", it.key);
      it.category = j.value("category", std::string("Basic"));
      it.description = j.value("description", std::string());
      it.order = j.value("order", 100);
      it.file = dir + "/" + f;
      it.j = std::move(j);
      std::erase_if(g_items, [&](const Item& o) { return o.key == it.key; });   // (the project's own wins)
      g_items.push_back(std::move(it));
    }
  };
  scan(paths::data("create"));
  if (!paths::project().empty()) scan(paths::projectFile("create"));
  std::sort(g_items.begin(), g_items.end(), [](const Item& a, const Item& b) { return a.order != b.order ? a.order < b.order : a.name < b.name; });
}
const Item* findItem(const std::string& key) {
  loadItems();
  for (auto& it : g_items)
    if (it.key == key) return &it;
  std::string low = key;
  std::transform(low.begin(), low.end(), low.begin(), ::tolower);
  for (auto& it : g_items) {   // forgiving: the display name, any case
    std::string n = it.name;
    std::transform(n.begin(), n.end(), n.begin(), ::tolower);
    if (n == low) return &it;
  }
  return nullptr;
}
std::vector<std::string> categories() {
  loadItems();
  std::vector<std::string> r;
  for (auto c : kCategoryOrder) r.push_back(c);
  for (auto& it : g_items)
    if (std::find(r.begin(), r.end(), it.category) == r.end()) r.push_back(it.category);
  std::erase_if(r, [](const std::string& c) { return std::none_of(g_items.begin(), g_items.end(), [&](const Item& it) { return it.category == c; }); });
  return r;
}

// an item's entities as a prefab (ids made up where missing; entries without a parent hang under the root)
json itemPrefab(const json& item) {
  json es = item.value("entities", json::array());
  json out = json::array();
  u32 next = 1;
  for (auto& e : es)
    if (e.contains("id")) next = std::max(next, e["id"].get<u32>() + 1);
  u32 root = 0;
  for (size_t i = 0; i < es.size(); i++) {
    json e = es[i];
    if (!e.contains("id")) e["id"] = next++;
    if (i == 0) root = e["id"];
    else if (!e.contains("parent") || e["parent"].get<u32>() == 0) e["parent"] = root;
    if (!e.contains("components")) e["components"] = json::object();
    out.push_back(e);
  }
  return json{{"format", "kosmos.prefab/1"}, {"root", root}, {"entities", out}};
}
}  // namespace

// the ground under a frame-local point (flat worlds and planets), and "up" there
static bool groundAt(Scene& sc, u32 frame, dvec3 local, dvec3& ground, dvec3& up) {
  Entity* fe = sc.get(frame);
  Terrain* t = fe ? fe->get<Terrain>() : nullptr;
  if (!t || !t->rt) return false;
  ground = t->rt->groundBelow(local);
  up = t->rt->upAt(ground);
  return true;
}

// an item into a scene: its root at a frame-local point, upright on the ground there (+ lift)
u32 instantiateItem(Scene& sc, const json& item, u32 frame, dvec3 local, bool onGround) {
  json pf = itemPrefab(item);
  if (pf["entities"].empty()) return 0;
  dvec3 up(0, 1, 0), g = local;
  if (onGround && groundAt(sc, frame, local, g, up)) local = g;
  else if (Entity* fe = sc.get(frame); fe && fe->get<Terrain>() && fe->get<Terrain>()->rt) up = fe->get<Terrain>()->rt->upAt(local);
  local += up * item.value("lift", 0.0);
  if (item.value("snapPoints", false))   // spline points (root-local) onto the ground where they land
    if (json& sp = pf["entities"][0]["components"]; sp.contains("Spline") && sp["Spline"].contains("points")) {
      dquat r = glm::rotation(dvec3(0, 1, 0), up);
      for (auto& p : sp["Spline"]["points"]) {
        dvec3 v(p["p"][0].get<double>(), p["p"][1].get<double>(), p["p"][2].get<double>()), gg, uu;
        if (groundAt(sc, frame, local + r * v, gg, uu)) v = glm::inverse(r) * (gg - local);
        p["p"] = {v.x, v.y, v.z};
      }
    }
  u32 id = sc.instantiate(pf, frame, local);
  if (Entity* e = sc.get(id)) {
    dquat r(1, 0, 0, 0);
    if (pf["entities"][0].contains("rot")) {
      auto& q = pf["entities"][0]["rot"];
      r = dquat(q[0].get<double>(), q[1].get<double>(), q[2].get<double>(), q[3].get<double>());
    }
    e->rot = glm::normalize(glm::rotation(dvec3(0, 1, 0), up) * r);
  }
  return id;
}

// an item in the live scene at a world point (hit: the entity under it, a terrain or not)
u32 createItemAt(const std::string& key, dvec3 world, u32 hitEntity, u32 parentOverride) {
  const Item* it = findItem(key);
  Engine& en = engine();
  Scene& sc = en.scene;
  if (!it) {
    toast("No create item " + key, 3);
    return 0;
  }
  if (en.playing()) {
    toast("Stop playing to add things to the scene", 2);
    return 0;
  }
  std::string place = it->j.value("place", std::string("surface"));
  if (it->j.contains("command")) {   // made by a command: what it made is moved to the spot
    std::unordered_map<u32, bool> before;
    for (auto& [id, e] : sc.entities()) before[id] = true;
    editorPushUndo(("create " + it->name).c_str());
    json r = runCommand(it->j["command"].get<std::string>());
    if (r.is_object() && r.contains("error")) {
      toast(it->name + ": " + r["error"].get<std::string>(), 3);
      return 0;
    }
    u32 root = 0;
    for (auto& [id, e] : sc.entities())
      if (!before.count(id) && !before.count(e->parent) && (!sc.get(e->parent) || before.count(e->parent))) root = root ? root : id;
    if (Entity* e = sc.get(root); e && place != "none") {
      WorldXf pw = sc.world(e->parent);
      e->pos = pw.toLocal(world);
    }
    if (root) selectOnly(root);
    return root;
  }
  u32 frame = 0;
  if (parentOverride && sc.get(parentOverride)) frame = parentOverride;
  else if (Entity* he = sc.get(hitEntity); he && he->get<Terrain>()) frame = he->id;
  else frame = en.focusPlanet();
  if (place == "origin" && !parentOverride) frame = 0;
  WorldXf fx = frame ? sc.world(frame) : WorldXf{};
  dvec3 local = place == "origin" || place == "terrain" ? dvec3(0) : fx.toLocal(world);
  if (place == "view" && !parentOverride) local = fx.toLocal(en.editorCam.pos);   // a camera: where the editor's is
  editorPushUndo(("create " + it->name).c_str());
  u32 id = instantiateItem(sc, it->j, frame, local, place == "surface" && !parentOverride);
  if (parentOverride && sc.get(id)) sc.get(id)->pos = dvec3(0);   // a child: at its parent's origin
  if (Entity* e = sc.get(id); e && place == "view" && !parentOverride) e->rot = glm::normalize(glm::inverse(fx.rot) * en.editorCam.rot);   // ...looking its way
  if (id) {
    selectOnly(id);
    toast("Added " + it->name, 1);
  }
  return id;
}

static dvec3 lookAt(u32& hit) {   // where the editor camera looks (the ground within 300 m, else 8 m ahead)
  Engine& en = engine();
  dvec3 h, n;
  hit = 0;
  if (en.raycastWorld(en.editorCam.pos, en.editorCam.forward(), 300, h, n, hit)) return h;
  return en.editorCam.pos + en.editorCam.forward() * 8.0;
}
u32 createItem(const std::string& key) {
  u32 hit = 0;
  dvec3 p = lookAt(hit);
  return createItemAt(key, p, hit, 0);
}

// ---- menus --------------------------------------------------------------------------------------------------------
// the items by category; `at` (when given): where they go (a right-click spot), parent: as a child of it
void createMenuItems(const dvec3* at, u32 hit, u32 parent) {
  loadItems();
  if (g_items.empty()) ImGui::TextDisabled("(no items in data/create)");
  for (auto& c : categories()) {
    if (!ImGui::BeginMenu(c.c_str())) continue;
    for (auto& it : g_items) {
      if (it.category != c) continue;
      if (ImGui::MenuItem(it.name.c_str())) {
        if (at) createItemAt(it.key, *at, hit, parent);
        else if (parent) createItemAt(it.key, dvec3(0), 0, parent);
        else createItem(it.key);
      }
      if (ImGui::IsItemHovered() && !it.description.empty()) ImGui::SetTooltip("%s", it.description.c_str());
    }
    ImGui::EndMenu();
  }
}

// a quick right-click in the viewport (no look-around drag): "Create here" at that spot
void createViewportMenu() {
  Engine& en = engine();
  Input& in = en.input;
  static double pressT = -1;
  static vec2 moved(0);
  static ImVec2 hoverAt(0, 0), pressAt(0, 0);
  static dvec3 spot;
  static u32 spotHit = 0;
  // (a right press turns on the fly camera's mouse look in the same frame: aim at where the mouse last hovered)
  if (E.viewportHovered && !E.looking && !in.mouseDown(SDL_BUTTON_RIGHT)) hoverAt = ImGui::GetMousePos();
  if (in.mousePressed(SDL_BUTTON_RIGHT) && (E.viewportHovered || E.looking)) {
    pressT = en.time;
    moved = vec2(0);
    pressAt = hoverAt;
  }
  if (pressT >= 0 && in.mouseDown(SDL_BUTTON_RIGHT)) moved += glm::abs(in.mouseDelta);
  if (pressT >= 0 && !in.mouseDown(SDL_BUTTON_RIGHT)) {
    if (en.time - pressT < 0.35 && moved.x + moved.y < 6) {
      vec2 uv((pressAt.x - E.vpMin.x) / std::max(1.0f, E.vpSize.x), (pressAt.y - E.vpMin.y) / std::max(1.0f, E.vpSize.y));
      dvec3 o, d, h, n;
      spotHit = 0;
      if (en.pickRay(en.editorCam, vec2(uv.x * 2 - 1, 1 - uv.y * 2), o, d)) spot = en.raycastWorld(o, d, 1e6, h, n, spotHit) ? h : o + d * 8.0;
      ImGui::SetNextWindowPos(pressAt);
      ImGui::OpenPopup("viewport create");
    }
    pressT = -1;
  }
  if (ImGui::BeginPopup("viewport create")) {
    ImGui::TextDisabled("Add here");
    createMenuItems(&spot, spotHit, 0);
    ImGui::Separator();
    if (ImGui::MenuItem("Paste here", "Ctrl+V")) clipboardPaste("");
    if (!E.selection.empty() && ImGui::MenuItem("Move the selection here")) {
      editorPushUndo("move here");
      for (u32 id : selectionRoots())
        if (Entity* e = en.scene.get(id)) e->pos = en.scene.world(e->parent).toLocal(spot);
    }
    ImGui::EndPopup();
  }
}

// ---- templates ----------------------------------------------------------------------------------------------------
std::vector<json> projectTemplates() {
  std::vector<json> r;
  for (auto& f : listDir(paths::data("templates"))) {
    json j;
    if (f.ends_with(".json") && loadJson(paths::data("templates/" + f), j) && j.is_object()) {
      if (!j.contains("key")) j["key"] = f.substr(0, f.size() - 5);
      r.push_back(j);
    }
  }
  std::sort(r.begin(), r.end(), [](const json& a, const json& b) { return a.value("order", 100) < b.value("order", 100); });
  return r;
}
json projectTemplate(const std::string& key) {
  for (auto& t : projectTemplates())
    if (t.value("key", "") == key) return t;
  return json();
}

// a template's additions to a new project's scene (sc already holds its base world) and project.json
void applyProjectTemplate(const json& t, Scene& sc, json& pj) {
  u32 land = 0;
  for (auto& [id, e] : sc.entities())
    if (e->get<Terrain>()) land = land ? land : id;
  // a flat world's template builds round a land spot near the origin (the origin may be under the sea)
  dvec3 center(0);
  auto findLand = [&] {
    Terrain* tr = land ? sc.get(land)->get<Terrain>() : nullptr;
    if (!tr || !tr->rt || tr->p.shape != TerrainShape::Plane || !tr->p.ocean) return;
    for (int i = 0; i < 400; i++) {
      dvec3 q(std::cos(i * 2.4) * i * 20.0, 0, std::sin(i * 2.4) * i * 20.0);
      bool ok = true;
      for (int k = 0; k < 9 && ok; k++) {   // the spot and a ring 25 m round it: room to build
        dvec3 o = k ? q + dvec3(std::cos(k * 0.785) * 25.0, 0, std::sin(k * 0.785) * 25.0) : q;
        ok = tr->rt->gen().heightAt(o) > tr->p.seaLevel + 1.5;
      }
      if (ok) {
        center = q;
        return;
      }
    }
  };
  if (t.contains("terrain") && land)   // terrain settings (fields by name), then regenerate
    if (Terrain* tr = sc.get(land)->get<Terrain>()) {
      const ComponentType* ct = componentType("Terrain");
      for (auto& [k, v] : t["terrain"].items())
        for (auto& f : ct->fields)
          if (f.name == k) fieldSet(tr, f, v);
      tr->onEdited(sc, Field{});
    }
  findLand();
  for (auto& [id, e] : sc.entities())   // the player starts there
    if (e->get<SpawnPoint>() && e->parent == land && glm::length(e->pos) < 1) e->pos = center;
  for (auto& add : t.value("items", json::array())) {
    const Item* it = findItem(add.value("item", ""));
    if (!it) {
      KWARN("template %s: no create item %s", t.value("key", "").c_str(), add.value("item", "").c_str());
      continue;
    }
    if (it->j.contains("command")) continue;   // (commands act on the live scene: not here)
    json at = add.value("at", json::array({0, 0}));
    dvec3 p(at[0].get<double>(), 0, at.size() > 1 ? at[1].get<double>() : 0);
    if (at.size() > 2) p = dvec3(at[0].get<double>(), at[1].get<double>(), at[2].get<double>());
    p += center;
    std::string place = it->j.value("place", std::string("surface"));
    if (place == "terrain") p = dvec3(0);
    u32 id = instantiateItem(sc, it->j, place == "origin" ? 0 : land, p, place == "surface");
    if (Entity* e = sc.get(id)) {
      if (add.contains("name")) e->name = add["name"].get<std::string>();
      if (add.contains("yaw")) e->rot = glm::normalize(e->rot * glm::angleAxis(glm::radians(add["yaw"].get<double>()), dvec3(0, 1, 0)));
      if (add.contains("set"))   // "Component.field": value
        for (auto& [k, vIn] : add["set"].items()) {
          json v = vIn == "$center" ? json::array({center.x, center.y, center.z}) : vIn;   // "$center": the template's land spot
          auto dot = k.find('.');
          if (dot == std::string::npos) continue;
          if (k.rfind("Script.props.", 0) == 0) {
            if (Script* s = e->get<Script>()) s->props[k.substr(13)] = v;
            continue;
          }
          if (Component* c = e->get(k.substr(0, dot)))
            for (auto& f : componentType(c->typeName())->fields)
              if (f.name == k.substr(dot + 1)) fieldSet(c, f, v);
        }
    }
  }
  if (t.contains("project"))
    for (auto& [k, v] : t["project"].items()) pj[k] = v;
  if (pj.contains("startCamera")) pj["startCamera"]["center"] = {center.x, center.z};
  pj["kit"] = t.value("key", "");
  if (t.contains("checklist")) pj["checklist"] = t["checklist"];
  pj["showGettingStarted"] = true;
  if (t.contains("description")) pj["description"] = t["description"];
}

// ---- Getting Started --------------------------------------------------------------------------------------------------
static bool g_helpOpened = false;
void noteHelpOpened() { g_helpOpened = true; }
static bool conditionMet(const std::string& c) {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (c == "playing") return en.playing();
  if (c == "saved") return !sc.path.empty() && !sceneDirty() && std::any_of(E.undo.begin(), E.undo.end(), [](const UndoStep& s) { return s.author == 0; });
  if (c == "selected") return !E.selection.empty();
  if (c == "help") return g_helpOpened;
  if (c == "built") return en.gameModuleStatus.rfind("loaded", 0) == 0;
  auto stepWith = [&](const char* w) {
    for (auto& s : E.undo)
      if (s.author == 0 && s.what.find(w) != std::string::npos) return true;
    return false;
  };
  if (c == "moved") return stepWith("move") || stepWith("gizmo") || stepWith("rotate");
  if (c == "created") return stepWith("create") || stepWith("spawn") || stepWith("paste");
  if (c == "edited") return std::any_of(E.undo.begin(), E.undo.end(), [](const UndoStep& s) { return s.author == 0; });
  if (c == "terrain") return stepWith("terrain");
  if (c == "script") return stepWith("behaviour");
  bool any = false;
  for (auto& [id, e] : sc.entities()) {
    Script* s = e->get<Script>();
    if (!s) continue;
    if (c == "driving" && s->behaviour == "Car" && s->props.value("driver", 0u) != 0) any = true;
    if (c == "dug" && s->behaviour == "TerrainTool" && s->props.value("uses", 0) > 0) any = true;
    if (c == "voxel" && s->behaviour == "BuildTool" && s->props.value("uses", 0) > 0) any = true;
  }
  return any;
}

void panelGettingStarted() {
  if (!E.showGettingStarted) return;
  Engine& en = engine();
  static bool first = true;   // opened at start (new user, new project): in front of the Inspector
  if (first && en.frame > 2) {
    ImGui::SetNextWindowFocus();
    first = false;
  }
  dockFirstTime("Getting Started", "Inspector");
  if (ImGui::Begin("Getting Started", &E.showGettingStarted)) {
    json list = en.project.value("checklist", json::array());
    std::string key = "checklist:" + paths::projectName();
    json ticks = settings().value(key, json::object());
    ImGui::PushFont(en.bigFont);
    ImGui::SetWindowFontScale(0.5f);
    ImGui::TextUnformatted(en.project.value("name", paths::projectName()).c_str());
    ImGui::SetWindowFontScale(1);
    ImGui::PopFont();
    if (en.project.contains("description")) ImGui::TextWrapped("%s", en.project.value("description", std::string()).c_str());
    ImGui::Separator();
    if (list.empty()) {   // the default steps for any project
      list = json::array({{{"text", "Press Play (F5): walk with W A S D, jump with Space, look with the mouse. Esc frees the mouse, Shift+F5 stops."}, {"done", "playing"}},
                          {{"text", "Click something in the view or the Hierarchy to select it; change it in the Inspector."}, {"done", "selected"}},
                          {{"text", "Add something: the Create menu, or right-click the ground in the view."}, {"done", "created"}},
                          {{"text", "Move it: W, then drag an arrow. Ctrl+Z undoes."}, {"done", "moved"}},
                          {{"text", "Save the scene: Ctrl+S."}, {"done", "saved"}},
                          {{"text", "Read Help > Manual > Getting started."}, {"done", "help"}}});
    }
    int done = 0;
    for (size_t i = 0; i < list.size(); i++) {
      const json& s = list[i];
      std::string id = std::to_string(i);
      std::string cond = s.value("done", std::string());
      bool met = ticks.value(id, false) || (!cond.empty() && conditionMet(cond));
      if (met && !ticks.value(id, false) && !cond.empty()) {   // it stays ticked
        ticks[id] = true;
        settings()[key] = ticks;
      }
      ImGui::PushID((int)i);
      bool b = met;
      if (ImGui::Checkbox("##t", &b)) {
        ticks[id] = b;
        settings()[key] = ticks;
      }
      ImGui::SameLine();
      if (met) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.85f, 0.6f, 1));
      ImGui::TextWrapped("%s", s.value("text", std::string()).c_str());
      if (met) ImGui::PopStyleColor();
      if (s.contains("hint") && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.value("hint", std::string()).c_str());
      ImGui::PopID();
      done += met;
    }
    ImGui::Separator();
    ImGui::ProgressBar(list.empty() ? 1.0f : (float)done / (float)list.size(), ImVec2(-1, 0), strf("%d of %d", done, (int)list.size()).c_str());
    if (ImGui::Button("Open the manual")) runCommand("help.open getting-started");
    ImGui::SameLine();
    if (ImGui::Button("Start over")) settings()[key] = json::object();
    ImGui::SameLine();
    if (ImGui::Button("Done: hide")) {
      E.showGettingStarted = false;
      en.project["showGettingStarted"] = false;
      saveJson(paths::projectFile("project.json"), en.project);
    }
  }
  ImGui::End();
}

// the first time a template's project opens: the editor camera where the template says ("startCamera": {"from": [x,
// height above the ground, z], "at": [x, z]}), looking at what matters (the car, the village)
void applyStartCamera(bool firstRun) {
  Engine& en = engine();
  json sc = en.project.value("startCamera", json());
  std::string key = "startCameraDone:" + paths::projectName();
  if (settings().value(key, false)) return;
  if (!sc.is_object()) {   // no start camera: on a new user's very first start, show a planet (or the land), not deep space
    if (!firstRun) return;
    settings()[key] = true;
    for (auto& [id, e] : en.scene.entities())
      if (Terrain* t = e->get<Terrain>()) {
        runCommand(t->p.shape == TerrainShape::Plane ? strf("cam.goto %u 25", id) : strf("cam.goto %u", id));
        return;
      }
    return;
  }
  settings()[key] = true;
  u32 land = 0;
  for (auto& [id, e] : en.scene.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) land = id;
  Entity* le = en.scene.get(land);
  if (!le) return;
  Terrain* t = le->get<Terrain>();
  json f = sc.value("from", json::array({-10, 8, -10})), a = sc.value("at", json::array({0, 0})), c = sc.value("center", json::array({0, 0}));
  dvec3 ctr(c[0].get<double>(), 0, c[1].get<double>());
  dvec3 from = ctr + dvec3(f[0].get<double>(), 0, f[2].get<double>()), at = ctr + dvec3(a[0].get<double>(), 0, a[1].get<double>());
  from = t->rt->groundBelow(from) + dvec3(0, f[1].get<double>(), 0);
  at = t->rt->groundBelow(at) + dvec3(0, 1, 0);
  WorldXf xf = en.scene.world(le);
  en.editorCam.pos = xf.toWorld(from);
  en.editorCam.rot = glm::quatLookAt(glm::normalize(xf.rot * (at - from)), xf.rot * dvec3(0, 1, 0));
}

// ---- commands -----------------------------------------------------------------------------------------------------
void registerCreateCommands() {
  registerCommand("create.list", "create.list [category]: the ready-made objects (data/create, the project's create/)", [](auto& a) {
    loadItems();
    json r = json::array();
    for (auto& it : g_items)
      if (a.size() < 2 || it.category == a[1]) r.push_back({{"item", it.key}, {"name", it.name}, {"category", it.category}, {"description", it.description}});
    return r;
  });
  registerCommand("create", "create <item> [x y z]: add a ready-made object (create.list): where the camera looks, or at a world point "
                            "(on the ground below it)",
                  [](auto& a) {
    if (a.size() < 2) return json{{"error", "create <item> [x y z] (create.list shows them)"}};
    u32 id = 0;
    if (a.size() >= 5) {
      dvec3 p(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])), h, n;
      u32 hit = 0;
      Engine& en = engine();
      if (en.raycastWorld(p + dvec3(0, 500, 0), dvec3(0, -1, 0), 2000, h, n, hit)) p = h;   // (flat worlds: the ground below)
      id = createItemAt(a[1], p, hit, 0);
    } else id = createItem(a[1]);
    if (!id) return json{{"error", "could not create " + a[1]}};
    Entity* e = engine().scene.get(id);
    return json{{"id", id}, {"name", e ? e->name : ""}};
  });
  registerCommand("create.capture", "create.capture <entity> <file name> [category] [title]: save an entity (and its children) as a create item "
                                    "in the project's create/ folder",
                  [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 3) return json{{"error", "create.capture <entity> <file> [category] [title]"}};
    Entity* e = std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1]);
    if (!e) return json{{"error", "no such entity"}};
    json pf = sc.saveSubtree(e->id);
    for (auto& x : pf["entities"]) {
      if (x["id"] == e->id) {
        x.erase("parent");
        x.erase("pos");
      }
    }
    json item{{"name", a.size() > 4 ? a[4] : e->name}, {"category", a.size() > 3 ? a[3] : "Basic"}, {"entities", pf["entities"]}};
    std::string f = paths::projectFile("create/" + a[2] + ".json");
    if (!saveJson(f, item)) return json{{"error", "cannot write " + f}};
    g_itemsAt = -100;
    return json{{"saved", f}};
  });
  registerCommand("template.list", "template.list: the project templates (Project > New project)", [](auto&) {
    json r = json::array();
    for (auto& t : projectTemplates()) r.push_back({{"key", t.value("key", "")}, {"name", t.value("name", "")}, {"description", t.value("description", "")}});
    return r;
  });
}

}  // namespace kosmos
