// editor.cpp: the live editor. Dockable panels: Viewport, Hierarchy, Inspector, Tools, Universe, Files, Code, Console,
// Stats, Render. Everything edits the running scene directly (no compile, no reload): change a planet's mountains and its
// chunks rebuild while you look at them. Play runs the game in the viewport; Stop restores the scene.
// The same scene is reachable from the console and the live API (commands in app.cpp), so a person and an AI agent
// can work on it at the same time.
#include <SDL.h>
#include <glad/gl.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <ImGuizmo.h>

#include <algorithm>

#include "app.h"
#include "twod.h"
#include "ui.h"

namespace kosmos {

enum class Tool : int { Select, Move, Rotate, Terrain, Build };

struct EditorState {
  u32 selected = 0;
  Tool tool = Tool::Select;
  // camera: kept in the frame of the body it is near, so it rides along as planets orbit and spin
  u32 camFrame = 0;
  dvec3 camLocal{0};
  dquat camLocalRot{1, 0, 0, 0};
  float camSpeedMul = 1.0f;
  bool viewportHovered = false, viewportFocused = false, looking = false;
  ImVec2 vpMin{0, 0}, vpSize{0, 0};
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
  // panels
  bool showHierarchy = true, showInspector = true, showConsole = true, showStats = true, showTools = true, showUniverse = true,
       showRender = true, showDemo = false, showOrbits = true;
  std::string consoleInput;
  std::vector<std::string> history;
  int histPos = -1;
  std::vector<std::pair<std::string, int>> consoleLines;   // text, level
  u64 lastLogId = 0;
  bool autoScroll = true;
  char filter[64] = "";
  // undo
  std::vector<std::pair<std::string, json>> undo, redo;
  bool layoutDone = false;
  float galaxyRadius = 25;
  std::vector<StarInfo> nearStars;
  u64 nearFor = ~0ULL;
  int gizmoOp = 0;
  bool showFiles = true, showCode = true, showAssets = true;
  std::string assetDir;   // the folder the Assets panel shows
  struct Doc { std::string path, text, saved; };
  std::vector<Doc> docs;
  int activeDoc = -1;
};
static EditorState E;

static const float kGridSizes[] = {0.025f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
static const char* kGridNames[] = {"2.5 cm", "5 cm", "10 cm", "25 cm", "50 cm", "1 m"};

u32& editorSelection() { return E.selected; }

// panels added by other subsystems (audio mixer, network, profiler...) without touching this file
struct ExtPanel { std::string name; std::function<void()> draw; bool open = true; int module = 0; };
static std::vector<ExtPanel>& extPanels() {
  static std::vector<ExtPanel> v;
  return v;
}
static std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>>& vpTools() {
  static std::vector<std::pair<int, std::function<bool(const ViewportInfo&)>>> v;
  return v;
}
void editorAddViewportTool(std::function<bool(const ViewportInfo&)> fn) { vpTools().push_back({currentModule(), std::move(fn)}); }
void editorAddPanel(const std::string& name, std::function<void()> draw) {
  auto& v = extPanels();
  std::erase_if(v, [&](auto& p) { return p.name == name; });
  v.push_back({name, std::move(draw), true, currentModule()});
}
void editorDropModulePanels(int module) {
  std::erase_if(extPanels(), [&](auto& p) { return p.module == module; });
  std::erase_if(vpTools(), [&](auto& t) { return t.first == module; });
}

void editorPushUndo(const char* what) {
  if (engine().playing()) return;   // play mode has its own restore
  E.undo.push_back({what, engine().scene.save()});
  if (E.undo.size() > 40) E.undo.erase(E.undo.begin());
  E.redo.clear();
}
bool editorUndo() {
  if (E.undo.empty() || engine().playing()) return false;
  E.redo.push_back({E.undo.back().first, engine().scene.save()});
  engine().scene.load(E.undo.back().second);
  KLOG("undo: %s", E.undo.back().first.c_str());
  E.undo.pop_back();
  return true;
}
bool editorRedo() {
  if (E.redo.empty() || engine().playing()) return false;
  E.undo.push_back({E.redo.back().first, engine().scene.save()});
  engine().scene.load(E.redo.back().second);
  E.redo.pop_back();
  return true;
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

void editorInit() {
  editorAddPanel("Input", [] {   // action bindings: edit, then save into the project
    json& m = actions().bindings();
    ImGui::TextDisabled("key:<SDL key name>  mouse:left|right|middle  pad:A..Start/LB/RB/Up..  axis:LX+ LY- RX+ RY- LT RT");
    if (ImGui::BeginTable("acts", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
      for (auto& [name, list] : m.items()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(name.c_str());
        ImGui::TableNextColumn();
        std::string joined;
        for (auto& b : list) joined += (joined.empty() ? "" : ", ") + b.get<std::string>();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText(("##" + name).c_str(), &joined, ImGuiInputTextFlags_EnterReturnsTrue)) {
          json nl = json::array();
          size_t p = 0;
          while (p < joined.size()) {
            size_t e = joined.find(',', p);
            if (e == std::string::npos) e = joined.size();
            std::string b = joined.substr(p, e - p);
            b.erase(0, b.find_first_not_of(' '));
            b.erase(b.find_last_not_of(' ') + 1);
            if (!b.empty()) nl.push_back(b);
            p = e + 1;
          }
          list = nl;
        }
      }
      ImGui::EndTable();
    }
    if (ImGui::Button("Save to project")) actions().save();
    ImGui::SameLine();
    if (ImGui::Button("Reload")) actions().load();
  });
}
void editorShutdown() {}

// ---- camera ---------------------------------------------------------------------------------------------------------
static WorldXf frameXf(u32 f) { return f ? engine().scene.world(f) : WorldXf{}; }

static void syncCamToFrame() {   // world camera -> frame-local (after the user moved it)
  Engine& en = engine();
  u32 f = en.focusPlanet();
  if (f) {   // ride with a planet only while near it; a flat world's land is always the frame
    Entity* fe = en.scene.get(f);
    Body* b = fe ? fe->get<Body>() : nullptr;
    if (!fe || (b && glm::distance(en.scene.world(fe).pos, en.editorCam.pos) > b->radius * 6)) f = 0;
  }
  E.camFrame = f;
  WorldXf xf = frameXf(f);
  E.camLocal = xf.toLocal(en.editorCam.pos);
  E.camLocalRot = glm::inverse(xf.rot) * en.editorCam.rot;
}
static void camFromFrame() {
  Engine& en = engine();
  if (E.camFrame && !en.scene.get(E.camFrame)) E.camFrame = 0;
  WorldXf xf = frameXf(E.camFrame);
  en.editorCam.pos = xf.toWorld(E.camLocal);
  en.editorCam.rot = glm::normalize(xf.rot * E.camLocalRot);
}

static double altitudeOf(dvec3 p, dvec3* upOut = nullptr) {
  Engine& en = engine();
  double best = 1e300;
  for (auto& [id, e] : en.scene.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) {   // flat world: height over the land
      WorldXf xf = en.scene.world(e.get());
      dvec3 l = xf.toLocal(p);
      double alt = std::max(0.0, l.y - t->rt->groundBelow(l).y);
      if (l.y > t->p.maxHeight + 50) alt = l.y - t->p.maxHeight * 0.5;   // high above: skip the ground search
      if (alt < best) {
        best = alt;
        if (upOut) *upOut = xf.rot * dvec3(0, 1, 0);
      }
    } else if (Body* b = e->get<Body>()) {
      dvec3 c = en.scene.world(e.get()).pos;
      double alt = glm::distance(c, p) - b->radius;
      if (alt < best) {
        best = alt;
        if (upOut) *upOut = glm::normalize(p - c);
      }
    }
  return best;
}

static void flyCamera(double dt) {
  Engine& en = engine();
  Input& in = en.input;
  Camera& c = en.editorCam;
  if (editor2DMode()) return editor2DCamera(c, dt, E.viewportHovered);   // 2D: pan and zoom (twod_editor.cpp)
  if (!E.viewportHovered && !E.looking) return;
  bool rmb = in.mouseDown(SDL_BUTTON_RIGHT);
  if (rmb && !E.looking && E.viewportHovered) {
    E.looking = true;
    in.setRelativeMouse(true);
  } else if (!rmb && E.looking) {
    E.looking = false;
    in.setRelativeMouse(false);
  }
  dvec3 up(0, 1, 0);
  double alt = altitudeOf(c.pos, &up);
  if (alt > 1e7) up = dvec3(0, 1, 0);
  if (E.viewportHovered && !E.looking && in.wheel != 0) E.camSpeedMul = std::clamp(E.camSpeedMul * std::pow(1.2f, in.wheel), 0.01f, 100.0f);
  static dvec3 vel(0);
  if (!E.looking) {
    vel = dvec3(0);
    return;
  }
  if (in.wheel != 0) E.camSpeedMul = std::clamp(E.camSpeedMul * std::pow(1.2f, in.wheel), 0.01f, 100.0f);
  float sens = settings().value("mouseSensitivity", 0.12f) * 0.0174533f;
  vec2 md = glm::clamp(in.mouseDelta, vec2(-120), vec2(120));   // a warp-mode spike must not fling the view
  dvec3 fwd = c.forward();
  fwd = glm::angleAxis(-(double)md.x * sens, up) * fwd;
  dvec3 right = glm::normalize(glm::cross(fwd, up));
  dvec3 f2 = glm::angleAxis(-(double)md.y * sens, right) * fwd;
  if (std::abs(glm::dot(glm::normalize(f2), up)) < 0.995) fwd = f2;
  c.rot = glm::quatLookAt(glm::normalize(fwd), up);   // horizon stays level on any planet
  double speed = std::clamp(std::max(alt, 0.5) * 0.25, 3.0, 5e9) * E.camSpeedMul;   // a quarter of the altitude per second
  if (in.down(SDL_SCANCODE_LSHIFT)) speed *= 5;
  if (in.down(SDL_SCANCODE_LCTRL)) speed *= 0.2;
  dvec3 mv(0);
  if (in.down(SDL_SCANCODE_W)) mv += c.forward();
  if (in.down(SDL_SCANCODE_S)) mv -= c.forward();
  if (in.down(SDL_SCANCODE_D)) mv += c.right();
  if (in.down(SDL_SCANCODE_A)) mv -= c.right();
  if (in.down(SDL_SCANCODE_E) || in.down(SDL_SCANCODE_SPACE)) mv += up;
  if (in.down(SDL_SCANCODE_Q) || in.down(SDL_SCANCODE_C)) mv -= up;
  dvec3 want = glm::length(mv) > 0 ? glm::normalize(mv) * speed : dvec3(0);
  vel = glm::mix(vel, want, std::min(1.0, dt * 8.0));   // ease in and out (no jolts)
  c.pos += vel * dt;
}

static void focusOn(u32 id) {
  Engine& en = engine();
  Entity* e = en.scene.get(id);
  if (!e) return;
  WorldXf xf = en.scene.world(e);
  double r = 3;
  if (Body* b = e->get<Body>()) r = b->radius * 2.6;
  else if (Grid* g = e->get<Grid>()) {
    ivec3 mn, mx;
    g->grid.bounds(mn, mx);
    r = std::max(2.0, glm::length(vec3(mx - mn)) * g->grid.voxel * 1.5);
  }
  dvec3 back = -en.editorCam.forward();
  en.editorCam.pos = xf.pos + back * r;
  syncCamToFrame();
}

// ---- helpers --------------------------------------------------------------------------------------------------------
static bool editField(Component* c, const Field& f) {
  void* p = f.ptr(c);
  const char* n = f.name.c_str();
  bool ch = false;
  float spd = f.max > f.min ? (f.max - f.min) / 400.0f : 0.05f;
  switch (f.type) {
    case FieldType::Bool: ch = ImGui::Checkbox(n, (bool*)p); break;
    case FieldType::Int: ch = f.max > f.min ? ImGui::SliderInt(n, (int*)p, (int)f.min, (int)f.max) : ImGui::DragInt(n, (int*)p); break;
    case FieldType::Float: ch = f.max > f.min ? ImGui::SliderFloat(n, (float*)p, f.min, f.max) : ImGui::DragFloat(n, (float*)p, spd); break;
    case FieldType::Double: {
      double mn = f.min, mx = f.max;
      ch = f.max > f.min ? ImGui::SliderScalar(n, ImGuiDataType_Double, p, &mn, &mx, "%.4g", ImGuiSliderFlags_Logarithmic)
                         : ImGui::DragScalar(n, ImGuiDataType_Double, p, std::max(0.001, std::abs(*(double*)p) * 0.002), nullptr, nullptr, "%.6g");
      break;
    }
    case FieldType::Angle: {
      float deg = (float)glm::degrees(*(double*)p);
      ch = ImGui::SliderFloat(n, &deg, f.min, f.max, "%.2f deg");
      if (ch) *(double*)p = glm::radians((double)deg);
      break;
    }
    case FieldType::U64: {
      std::string s = std::to_string(*(u64*)p);
      if (ImGui::InputText(n, &s, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal)) {
        try { *(u64*)p = std::stoull(s); ch = true; } catch (...) {}
      }
      ImGui::SameLine();
      if (ImGui::SmallButton((std::string("dice##") + n).c_str())) { *(u64*)p = Rng((u64)(nowSeconds() * 1e6)).next() % 1000000000ULL; ch = true; }
      break;
    }
    case FieldType::Vec3: ch = ImGui::DragFloat3(n, (float*)p, spd); break;
    case FieldType::Color: ch = ImGui::ColorEdit3(n, (float*)p, ImGuiColorEditFlags_Float); break;
    case FieldType::DVec3: ch = ImGui::DragScalarN(n, ImGuiDataType_Double, p, 3, 0.05f); break;
    case FieldType::String: ch = ImGui::InputText(n, (std::string*)p, ImGuiInputTextFlags_EnterReturnsTrue); break;
    case FieldType::Enum: {
      u8& v = *(u8*)p;
      const char* cur = v < f.enumNames.size() ? f.enumNames[v].c_str() : "?";
      if (ImGui::BeginCombo(n, cur)) {
        for (size_t i = 0; i < f.enumNames.size(); i++)
          if (ImGui::Selectable(f.enumNames[i].c_str(), v == i)) { v = (u8)i; ch = true; }
        ImGui::EndCombo();
      }
      break;
    }
  }
  if (ImGui::IsItemActivated()) editorPushUndo(f.name.c_str());
  if (!f.tip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.tip.c_str());
  return ch;
}

// ---- panels ---------------------------------------------------------------------------------------------------------
static void hierarchyNode(u32 id) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(id);
  if (!e) return;
  ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
  if (e->children.empty()) fl |= ImGuiTreeNodeFlags_Leaf;
  if (E.selected == id) fl |= ImGuiTreeNodeFlags_Selected;
  const char* icon = e->get<Star>() ? "* " : e->get<Terrain>() ? "o " : e->get<Body>() ? "O " : e->get<Grid>() ? "# " : e->get<Script>() ? "@ " : e->get<RigidBody>() ? "[] " : "- ";
  bool open = ImGui::TreeNodeEx((void*)(uintptr_t)id, fl, "%s%s", icon, e->name.c_str());
  if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) E.selected = id;
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) focusOn(id);
  if (ImGui::BeginDragDropSource()) {
    ImGui::SetDragDropPayload("ENT", &id, sizeof id);
    ImGui::Text("%s", e->name.c_str());
    ImGui::EndDragDropSource();
  }
  if (ImGui::BeginDragDropTarget()) {
    if (auto* pl = ImGui::AcceptDragDropPayload("ENT")) {
      editorPushUndo("reparent");
      sc.setParent(*(u32*)pl->Data, id, true);
    }
    ImGui::EndDragDropTarget();
  }
  if (ImGui::BeginPopupContextItem()) {
    E.selected = id;
    if (ImGui::MenuItem("Focus (F)")) focusOn(id);
    if (ImGui::MenuItem("New child entity")) { editorPushUndo("create"); E.selected = sc.create("Entity", id)->id; }
    if (ImGui::MenuItem("Duplicate")) {
      editorPushUndo("duplicate");
      json j = entityToJson(*e);
      Entity* d = sc.create(e->name + " copy", e->parent);
      j["id"] = d->id;
      j["name"] = d->name;
      json full = sc.save();
      full["entities"].push_back(j);
      for (auto& x : full["entities"]) if (x["id"] == d->id) x = j;
      sc.load(full);
      E.selected = d->id;
    }
    if (ImGui::MenuItem("Save as prefab")) savePrefab(id, e->name);
    if (ImGui::MenuItem("Delete", "Del")) { editorPushUndo("delete"); sc.destroy(id); E.selected = 0; }
    ImGui::EndPopup();
  }
  if (open) {
    auto kids = e->children;
    for (u32 k : kids) hierarchyNode(k);
    ImGui::TreePop();
  }
}

static void panelHierarchy() {
  if (!E.showHierarchy) return;
  if (ImGui::Begin("Hierarchy", &E.showHierarchy)) {
    Scene& sc = engine().scene;
    ImGui::TextDisabled("%s  (%d)", sc.name.c_str(), (int)sc.entities().size());
    if (ImGui::Button("+ Entity")) { editorPushUndo("create"); E.selected = sc.create("Entity")->id; }
    ImGui::SameLine();
    if (ImGui::Button("+ Crate")) {
      editorPushUndo("crate");
      u32 planet = engine().focusPlanet();
      Entity* e = sc.create("Crate", planet);
      WorldXf xf = sc.world(planet);
      e->pos = xf.toLocal(engine().editorCam.pos + engine().editorCam.forward() * 4.0);
      sc.add<RigidBody>(e);
      E.selected = e->id;
    }
    ImGui::Separator();
    for (u32 r : sc.roots()) hierarchyNode(r);
    ImGui::Dummy(ImGui::GetContentRegionAvail());
    if (ImGui::BeginDragDropTarget()) {
      if (auto* pl = ImGui::AcceptDragDropPayload("ENT")) { editorPushUndo("reparent"); sc.setParent(*(u32*)pl->Data, 0, true); }
      ImGui::EndDragDropTarget();
    }
  }
  ImGui::End();
}

static void panelInspector() {
  if (!E.showInspector) return;
  if (ImGui::Begin("Inspector", &E.showInspector)) {
    Scene& sc = engine().scene;
    Entity* e = sc.get(E.selected);
    if (!e) {
      ImGui::TextDisabled("Nothing selected. Click something in the viewport or the hierarchy.");
      ImGui::End();
      return;
    }
    ImGui::PushID((int)e->id);
    ImGui::Checkbox("##en", &e->enabled);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-60);
    if (ImGui::InputText("##name", &e->name)) sc.revision++;
    ImGui::SameLine();
    ImGui::TextDisabled("#%u", e->id);
    if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::DragScalarN("Position", ImGuiDataType_Double, &e->pos.x, 3, 0.05f, nullptr, nullptr, "%.3f");
      if (ImGui::IsItemActivated()) editorPushUndo("move");
      vec3 eul = glm::degrees(glm::eulerAngles(quat(e->rot)));
      if (ImGui::DragFloat3("Rotation", &eul.x, 0.5f)) e->rot = dquat(glm::radians(eul));
      if (ImGui::IsItemActivated()) editorPushUndo("rotate");
      ImGui::DragFloat3("Scale", &e->scale.x, 0.01f);
      WorldXf w = sc.world(e);
      ImGui::TextDisabled("world %.1f %.1f %.1f  |  parent #%u", w.pos.x, w.pos.y, w.pos.z, e->parent);
    }
    Component* removeMe = nullptr;
    for (auto& c : e->comps) {
      const ComponentType* t = componentType(c->typeName());
      ImGui::PushID(c.get());
      bool open = ImGui::CollapsingHeader(c->typeName(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
      ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10);
      if (ImGui::SmallButton("x")) removeMe = c.get();
      if (open && t) {
        if (!t->help.empty()) ImGui::TextDisabled("%s", t->help.c_str());
        std::string group;
        bool groupOpen = true;
        for (auto& f : t->fields) {
          if (f.group != group) {
            if (!group.empty() && groupOpen) ImGui::TreePop();
            group = f.group;
            groupOpen = group.empty() || ImGui::TreeNodeEx(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
          }
          if (!groupOpen) continue;
          if (editField(c.get(), f)) c->onEdited(sc, f);
        }
        if (!group.empty() && groupOpen) ImGui::TreePop();
        // live readouts
        if (Body* b = dynamic_cast<Body*>(c.get())) {
          Entity* par = sc.get(e->parent);
          Body* pb = par ? par->get<Body>() : nullptr;
          ImGui::TextDisabled("surface gravity %.2f m/s2", b->surfaceGravity());
          if (pb) ImGui::TextDisabled("orbit period %.1f min | SOI %s", b->orbit.period(pb->mu) / 60, fmtDistance(sphereOfInfluence(b->orbit.a, b->mu, pb->mu)).c_str());
        }
        if (Terrain* tr = dynamic_cast<Terrain*>(c.get())) {
          auto& s = tr->rt->stats();
          ImGui::TextDisabled("chunks %d drawn %d queued %d | %.1fM tris | %s | gen %.1f ms", s.chunks, s.drawn, s.queued, s.triangles / 1e6,
                              fmtBytes((double)s.gpuBytes).c_str(), s.lastGenMs);
          ImGui::TextDisabled("edits %d | colliders %d", s.edits, s.colliders);
          if (ImGui::Button("Regenerate")) tr->rt->setParams(tr->p);
          ImGui::SameLine();
          if (ImGui::Button("Undo last edit")) tr->rt->undoEdit();
          ImGui::SameLine();
          if (ImGui::Button("Clear edits")) { editorPushUndo("clear edits"); tr->rt->clearEdits(); }
        }
        if (Grid* g = dynamic_cast<Grid*>(c.get())) {
          ImGui::TextDisabled("%d voxels", g->grid.count());
          if (ImGui::Button("Clear")) { editorPushUndo("clear grid"); g->grid = VoxelGrid(); g->grid.voxel = g->voxelSize; }
          ImGui::SameLine();
          if (ImGui::Button("Test cube 8^3")) { editorPushUndo("cube"); g->grid.fillBox({0, 0, 0}, {7, 7, 7}, (u8)std::max(1, materials().find("concrete"))); }
        }
        if (Script* s = dynamic_cast<Script*>(c.get())) {
          const Behaviour* b = findBehaviour(s->behaviour);
          ImGui::TextDisabled("%s", b ? b->help.c_str() : "(no such behaviour in the game module)");
          std::string pj = s->props.dump(1);
          ImGui::InputTextMultiline("props", &pj, ImVec2(-1, 90), ImGuiInputTextFlags_ReadOnly);
        }
      }
      ImGui::PopID();
    }
    if (removeMe) { editorPushUndo("remove component"); sc.removeComponent(e, removeMe); }
    ImGui::Separator();
    if (ImGui::BeginCombo("##add", "Add component...")) {
      for (auto& t : componentTypes())
        if (t.addable && !e->get(t.name) && ImGui::Selectable((t.name + "   (" + t.category + ")").c_str())) {
          editorPushUndo("add component");
          sc.addComponent(e, t.name);
        }
      ImGui::EndCombo();
    }
    ImGui::PopID();
  }
  ImGui::End();
}

static void panelTools() {
  if (!E.showTools) return;
  if (ImGui::Begin("Tools", &E.showTools)) {
    const char* tools[] = {"Select", "Move", "Rotate", "Terrain", "Build"};
    for (int i = 0; i < 5; i++) {
      if (i) ImGui::SameLine();
      bool on = (int)E.tool == i;
      if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
      if (ImGui::Button(tools[i])) E.tool = (Tool)i;
      if (on) ImGui::PopStyleColor();
    }
    ImGui::TextDisabled("keys: 1-5 tools, F focus, Del delete, Ctrl+Z/Y undo/redo, RMB+WASD fly");
    ImGui::Separator();
    if (E.tool == Tool::Terrain) {
      const char* kinds[] = {"Dig", "Add", "Flatten", "Paint"};
      ImGui::Combo("Brush", &E.brushKind, kinds, 4);
      const char* shapes[] = {"Sphere", "Cube", "Cylinder"};
      ImGui::Combo("Shape", &E.brushShape, shapes, 3);
      ImGui::SliderFloat("Radius", &E.brushRadius, 0.25f, 40.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
      ImGui::SliderFloat("Strength", &E.brushStrength, 0.05f, 1.0f);
      if (ImGui::BeginCombo("Material", materials()[E.brushMaterial].name.c_str())) {
        for (int i = 1; i < materials().count(); i++)
          if (ImGui::Selectable(materials()[i].name.c_str(), E.brushMaterial == i)) E.brushMaterial = i;
        ImGui::EndCombo();
      }
      ImGui::TextWrapped("Left mouse in the viewport: apply. Hold to keep digging. Flatten levels to where the stroke started.");
    } else if (E.tool == Tool::Build) {
      ImGui::Combo("Voxel size", &E.gridVoxelIdx, kGridNames, 6);
      const char* styles[] = {"Cubes", "Smooth"};
      ImGui::Combo("New grid style", &E.gridStyle, styles, 2);
      int cur = E.buildMaterial ? E.buildMaterial : materials().find("concrete");
      if (ImGui::BeginCombo("Material", materials()[cur].name.c_str())) {
        for (int i = 1; i < materials().count(); i++)
          if (ImGui::Selectable(materials()[i].name.c_str(), cur == i)) E.buildMaterial = i;
        ImGui::EndCombo();
      }
      ImGui::TextWrapped("Click terrain: start a new grid there. Click a grid: add a voxel. Shift+click: remove. Grids can be Static or Dynamic (falls, tumbles) in Play.");
    } else {
      ImGui::TextWrapped("Click to select. Move/Rotate show a gizmo on the selection (bodies on orbital rails are moved by their orbit).");
    }
  }
  ImGui::End();
}

static void panelUniverse() {
  if (!E.showUniverse) return;
  if (ImGui::Begin("Universe", &E.showUniverse)) {
    Engine& en = engine();
    Scene& sc = en.scene;
    StarInfo cur;
    bool have = en.galaxy.star(sc.starId, cur);
    if (have) {
      ImGui::Text("%s", cur.name.c_str());
      ImGui::TextDisabled("%s star, %.0f K, %.2f Msun, %.3f Lsun", starClassName(cur.cls), cur.temperature, cur.mass, cur.luminosity);
      ImGui::TextDisabled("galactic %.0f, %.0f, %.0f ly", cur.posLy.x, cur.posLy.y, cur.posLy.z);
    }
    ImGui::Separator();
    double t = sc.time;
    ImGui::Text("Time %.0f s  (day %.2f)", t, t / 3600.0);
    float ts = (float)sc.timeScale;
    if (ImGui::SliderFloat("Time scale", &ts, 0.0f, 10000.0f, "%.1fx", ImGuiSliderFlags_Logarithmic)) sc.timeScale = ts;
    if (ImGui::Button("Pause time")) sc.timeScale = 0;
    ImGui::SameLine();
    if (ImGui::Button("1x")) sc.timeScale = 1;
    ImGui::SameLine();
    if (ImGui::Button("100x")) sc.timeScale = 100;
    ImGui::SameLine();
    if (ImGui::Button("10000x")) sc.timeScale = 10000;
    ImGui::Checkbox("Show orbits", &E.showOrbits);
    ImGui::Separator();
    if (ImGui::BeginTable("bodies", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      for (auto& [id, e] : sc.entities()) {
        Body* b = e->get<Body>();
        if (!b) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable((e->name + "##" + std::to_string(id)).c_str(), E.selected == id, ImGuiSelectableFlags_SpanAllColumns)) E.selected = id;
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) focusOn(id);
        ImGui::TableNextColumn();
        static const char* kinds[] = {"star", "planet", "moon", "gas giant", "asteroid"};
        ImGui::TextDisabled("%s", kinds[(int)b->kind]);
        ImGui::TableNextColumn();
        ImGui::TextDisabled("r %s", fmtDistance(b->radius).c_str());
      }
      ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::Text("Galaxy");
    ImGui::SliderFloat("Radius (ly)", &E.galaxyRadius, 5, 80);
    u64 key = sc.starId ^ (u64)(E.galaxyRadius * 10);
    if (key != E.nearFor) {
      E.nearStars = en.galaxy.starsNear(have ? cur.posLy : en.galaxy.homeStar().posLy, E.galaxyRadius, 60);
      E.nearFor = key;
    }
    if (ImGui::Button("Random star system")) runCommand("scene.system random");
    ImGui::SameLine();
    if (ImGui::Button("Home system")) runCommand("scene.system home");
    ImGui::BeginChild("stars", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (auto& s : E.nearStars) {
      ImGui::PushID((int)(s.id & 0x7fffffff));
      vec3 col = s.color;
      ImGui::TextColored(ImVec4(col.x, col.y, col.z, 1), "*");
      ImGui::SameLine();
      bool here = s.id == sc.starId;
      if (ImGui::Selectable(strf("%-14s %-11s %5.1f ly%s", s.name.c_str(), starClassName(s.cls), have ? glm::distance(s.posLy, cur.posLy) : 0.0, here ? "  (here)" : "").c_str(), here,
                            ImGuiSelectableFlags_AllowDoubleClick) &&
          ImGui::IsMouseDoubleClicked(0) && !here) {
        en.newSystem(s);
        E.nearFor = ~0ULL;
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Double-click: go there (generates the system)");
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

static void panelConsole() {
  if (!E.showConsole) return;
  for (auto& l : logSince(E.lastLogId, 4000)) {
    if (l.level == LogLevel::Agent) E.consoleLines.push_back({strf("[%7.2f] AI > %s", l.time, l.text.c_str()), 4});
    else E.consoleLines.push_back({strf("[%7.2f] %s", l.time, l.text.c_str()), (int)l.level});
    E.lastLogId = l.id;
  }
  if (E.consoleLines.size() > 3000) E.consoleLines.erase(E.consoleLines.begin(), E.consoleLines.begin() + 500);
  if (ImGui::Begin("Console", &E.showConsole)) {
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##filter", "filter", E.filter, sizeof E.filter);
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) E.consoleLines.clear();
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &E.autoScroll);
    float inputH = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("log", ImVec2(0, -inputH), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushFont(engine().monoFont);
    for (auto& [t, lvl] : E.consoleLines) {
      if (E.filter[0] && t.find(E.filter) == std::string::npos) continue;
      ImVec4 c = lvl == 3 ? ImVec4(1, 0.45f, 0.4f, 1) : lvl == 2 ? ImVec4(1, 0.8f, 0.35f, 1) : lvl == 4 ? ImVec4(0.45f, 0.95f, 0.85f, 1)
               : lvl == 5 ? ImVec4(0.6f, 0.85f, 1, 1) : ImVec4(0.82f, 0.85f, 0.9f, 1);
      ImGui::TextColored(c, "%s", t.c_str());
    }
    if (E.autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
    ImGui::PopFont();
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    bool enter = ImGui::InputTextWithHint("##cmd", "command (help lists them)", &E.consoleInput,
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory,
                                          [](ImGuiInputTextCallbackData* d) {
                                            if (E.history.empty()) return 0;
                                            if (d->EventKey == ImGuiKey_UpArrow) E.histPos = E.histPos < 0 ? (int)E.history.size() - 1 : std::max(0, E.histPos - 1);
                                            else if (d->EventKey == ImGuiKey_DownArrow) E.histPos = E.histPos < 0 ? -1 : std::min((int)E.history.size() - 1, E.histPos + 1);
                                            if (E.histPos >= 0) {
                                              d->DeleteChars(0, d->BufTextLen);
                                              d->InsertChars(0, E.history[E.histPos].c_str());
                                            }
                                            return 0;
                                          });
    if (enter && !E.consoleInput.empty()) {
      E.consoleLines.push_back({"> " + E.consoleInput, 5});
      json r = runCommand(E.consoleInput);
      std::string s = r.is_string() ? r.get<std::string>() : r.dump(2);
      E.consoleLines.push_back({s, r.contains("error") ? 3 : 1});
      E.history.push_back(E.consoleInput);
      E.histPos = -1;
      E.consoleInput.clear();
      ImGui::SetKeyboardFocusHere(-1);
    }
  }
  ImGui::End();
}

static void panelStats() {
  if (!E.showStats) return;
  if (ImGui::Begin("Stats", &E.showStats)) {
    Engine& en = engine();
    auto& rs = renderer().stats;
    ImGui::Text("%.0f fps  %.2f ms  |  GPU %.2f ms", en.fps, en.frameMs, rs.gpuMs);
    ImGui::Text("draws %d  |  %.2fM tris  |  chunks %d (culled %d)", rs.drawCalls, rs.triangles / 1e6, rs.chunksDrawn, rs.chunksCulled);
    ImGui::Text("GPU meshes %s  |  jobs queued %d", fmtBytes((double)renderer().meshBytes()).c_str(), jobs().queued());
    ImGui::Text("physics bodies %d (active %d)", physics().bodyCount(), physics().activeCount());
    double alt = altitudeOf(en.editorCam.pos);
    ImGui::Text("camera altitude %s  |  speed x%.2f", fmtDistance(alt).c_str(), E.camSpeedMul);
    ImGui::Separator();
    ImGui::Text("Game module: %s", en.gameModuleStatus.c_str());
    if (ImGui::Button("Reload game module")) en.reloadGameModule();
    ImGui::SameLine();
    ImGui::TextDisabled("(auto when rebuilt)");
    if (ImGui::Checkbox("Restart into this session when the engine is rebuilt", &en.autoRestart)) settings()["autoRestart"] = en.autoRestart;
    ImGui::Text("Live API: http://127.0.0.1:%d   (tools/kctl)", livePort());
    if (en.time - en.agentTime < 30) ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.85f, 1), "AI agent: %s (%.0f s ago)", en.agentLast.c_str(), en.time - en.agentTime);
  }
  ImGui::End();
}

static void panelRender() {
  if (!E.showRender) return;
  if (ImGui::Begin("Render", &E.showRender)) {
    RenderSettings& rs = engine().rs;
    const char* views[] = {"Lit", "Normals", "LOD levels", "Ambient occlusion", "Materials", "Faces (green front, red back, blue skirt)"};
    ImGui::Combo("View", &rs.debugView, views, 6);
    ImGui::Checkbox("Wireframe", &rs.wireframe);
    ImGui::SameLine();
    ImGui::Checkbox("LOD skirts", &rs.skirts);
    ImGui::Checkbox("Atmosphere", &rs.atmosphere);
    ImGui::SameLine();
    ImGui::Checkbox("Stars", &rs.stars);
    ImGui::SameLine();
    ImGui::Checkbox("Chunk bounds", &rs.showChunkBounds);
    ImGui::SliderFloat("Exposure", &rs.exposure, 0.1f, 5.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Ambient", &rs.ambient, 0.0f, 0.5f);
    float fov = glm::degrees(engine().editorCam.fovY);
    if (ImGui::SliderFloat("Editor FOV", &fov, 30, 110)) engine().editorCam.fovY = glm::radians(fov);
    if (ImGui::Button("Reload shaders")) renderer().reloadShaders();
    ImGui::SameLine();
    if (ImGui::Button("Reload materials")) materials().load();
    if (!renderer().shaderLog().empty()) {
      ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Shader errors:");
      ImGui::PushFont(engine().monoFont);
      ImGui::TextWrapped("%s", renderer().shaderLog().c_str());
      ImGui::PopFont();
    }
  }
  ImGui::End();
}

// ---- viewport: picking, brushes, building, gizmo --------------------------------------------------------------------
static bool mouseRay(dvec3& o, dvec3& d) {
  ImVec2 m = ImGui::GetMousePos();
  vec2 uv((m.x - E.vpMin.x) / std::max(1.0f, E.vpSize.x), (m.y - E.vpMin.y) / std::max(1.0f, E.vpSize.y));
  if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) return false;
  return engine().pickRay(engine().editorCam, vec2(uv.x * 2 - 1, 1 - uv.y * 2), o, d);
}

static void viewportTools() {
  Engine& en = engine();
  Scene& sc = en.scene;
  Input& in = en.input;
  if (!E.viewportHovered || E.looking || ImGuizmo::IsOver() || ImGuizmo::IsUsing()) {
    if (!in.mouseDown(SDL_BUTTON_LEFT)) E.stroking = false;
    return;
  }
  dvec3 o, d, hit, n;
  u32 id = 0;
  if (!mouseRay(o, d)) return;
  bool any = en.raycastWorld(o, d, 1e9, hit, n, id);
  Entity* he = sc.get(id);
  if (E.tool == Tool::Terrain) {
    if (!any || !he || !he->get<Terrain>()) return;
    Terrain* t = he->get<Terrain>();
    WorldXf xf = sc.world(he);
    dvec3 local = xf.toLocal(hit);
    vec4 col = E.brushKind == 0 ? vec4(1, 0.4f, 0.2f, 1) : E.brushKind == 1 ? vec4(0.3f, 1, 0.4f, 1) : E.brushKind == 2 ? vec4(0.3f, 0.7f, 1, 1) : vec4(1, 0.9f, 0.3f, 1);
    renderer().circle(hit, n, E.brushRadius, col);
    renderer().circle(hit, n, E.brushRadius * 0.5, col * vec4(1, 1, 1, 0.5f));
    if (in.mousePressed(SDL_BUTTON_LEFT)) {
      editorPushUndo("terrain brush");
      E.stroking = true;
      E.flattenPoint = local;
      E.flattenNormal = vec3(t->rt->upAt(local));
      E.lastBrush = 0;
    }
    if (E.stroking && in.mouseDown(SDL_BUTTON_LEFT) && en.time - E.lastBrush > 0.07) {
      E.lastBrush = en.time;
      SdfEdit ed;
      static const EditKind kinds[] = {EditKind::Dig, EditKind::Add, EditKind::Flatten, EditKind::Paint};
      ed.kind = kinds[std::clamp(E.brushKind, 0, 3)];
      ed.shape = (BrushShape)E.brushShape;
      ed.radius = E.brushRadius;
      ed.strength = E.brushStrength;
      ed.material = (u8)E.brushMaterial;
      ed.normal = E.brushKind == 2 ? E.flattenNormal : vec3(t->rt->upAt(local));
      ed.center = local;
      if (E.brushKind == 2) ed.center = local - dvec3(E.flattenNormal) * glm::dot(local - E.flattenPoint, dvec3(E.flattenNormal));
      t->rt->edit(ed);
    }
    if (!in.mouseDown(SDL_BUTTON_LEFT)) E.stroking = false;
    return;
  }
  if (E.tool == Tool::Build) {
    if (!any || !he) return;
    renderer().circle(hit, n, 0.2, vec4(1, 0.8f, 0.2f, 1), 16);
    if (!in.mousePressed(SDL_BUTTON_LEFT)) return;
    bool remove = in.down(SDL_SCANCODE_LSHIFT);
    int mat = E.buildMaterial ? E.buildMaterial : std::max(1, materials().find("concrete"));
    if (Grid* g = he->get<Grid>()) {
      WorldXf xf = sc.world(he);
      ivec3 c, before;
      if (g->grid.raycast(vec3(xf.toLocal(o)), vec3(glm::inverse(xf.rot) * d), 1e6f, c, before)) {
        editorPushUndo(remove ? "remove voxel" : "place voxel");
        if (remove) g->grid.set(c, 0);
        else g->grid.set(before, (u8)mat);
      }
    } else if (he->get<Terrain>() && !remove) {
      editorPushUndo("new grid");
      WorldXf xf = sc.world(he);
      dvec3 local = xf.toLocal(hit);
      dvec3 up = he->get<Terrain>()->rt->upAt(local);
      Entity* ge = sc.create("Grid", he->id);
      Grid* g = sc.add<Grid>(ge);
      g->voxelSize = kGridSizes[E.gridVoxelIdx];
      g->grid.voxel = g->voxelSize;
      g->style = (u8)E.gridStyle;
      g->grid.style = (GridStyle)E.gridStyle;
      ge->pos = local;
      dvec3 fwdL = glm::inverse(xf.rot) * en.editorCam.forward();
      fwdL = glm::normalize(fwdL - up * glm::dot(fwdL, up));
      ge->rot = glm::quatLookAt(fwdL, up);
      g->grid.set({0, 0, 0}, (u8)mat);
      E.selected = ge->id;
    }
    return;
  }
  // select
  if (in.mousePressed(SDL_BUTTON_LEFT) && !ImGuizmo::IsOver()) {
    E.selected = any ? id : 0;
    if (any && he && he->get<Terrain>() && (E.tool == Tool::Move || E.tool == Tool::Rotate)) E.selected = id;
  }
}

static void gizmo() {
  Engine& en = engine();
  Scene& sc = en.scene;
  Entity* e = sc.get(E.selected);
  if (!e || (E.tool != Tool::Move && E.tool != Tool::Rotate) || en.playing()) return;
  if (Body* b = e->get<Body>(); b && b->onRails && sc.get(e->parent)) return;
  Camera& c = en.editorCam;
  WorldXf w = sc.world(e);
  float aspect = E.vpSize.x / std::max(1.0f, E.vpSize.y);
  mat4 view = c.view();
  mat4 proj = glm::perspective(c.fovY, aspect, 0.05f, 1e7f);
  mat4 model = glm::translate(mat4(1), vec3(w.pos - c.pos)) * mat4(glm::mat3_cast(quat(w.rot)));
  ImGuizmo::SetOrthographic(false);
  ImGuizmo::SetDrawlist();
  ImGuizmo::SetRect(E.vpMin.x, E.vpMin.y, E.vpSize.x, E.vpSize.y);
  ImGuizmo::OPERATION op = E.tool == Tool::Move ? ImGuizmo::TRANSLATE : ImGuizmo::ROTATE;
  static bool wasUsing = false;
  if (ImGuizmo::Manipulate(&view[0][0], &proj[0][0], op, ImGuizmo::LOCAL, &model[0][0])) {
    if (!wasUsing) editorPushUndo("gizmo");
    dvec3 wp = c.pos + dvec3(vec3(model[3]));
    dquat wr = dquat(glm::quat_cast(mat3(model)));
    WorldXf pw = e->parent ? sc.world(e->parent) : WorldXf{};
    e->pos = pw.toLocal(wp);
    e->rot = glm::normalize(glm::inverse(pw.rot) * wr);
  }
  wasUsing = ImGuizmo::IsUsing();
}

static void drawOverlays() {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (E.showOrbits)
    for (auto& [id, e] : sc.entities()) {
      Body* b = e->get<Body>();
      Entity* par = sc.get(e->parent);
      Body* pb = par ? par->get<Body>() : nullptr;
      if (!b || !pb) continue;
      std::vector<dvec3> pts;
      b->orbit.points(pb->mu, 128, pts);
      dvec3 pc = sc.world(par).pos;
      for (auto& p : pts) p += pc;
      bool sel = id == E.selected;
      renderer().polyline(pts, sel ? vec4(1, 0.7f, 0.2f, 0.9f) : vec4(0.4f, 0.6f, 1.0f, 0.35f), true);
    }
  if (Entity* e = sc.get(E.selected)) {
    WorldXf w = sc.world(e);
    if (Body* b = e->get<Body>()) renderer().circle(w.pos, en.editorCam.pos - w.pos, b->radius * 1.08, vec4(1, 0.7f, 0.2f, 0.8f), 96);
    else if (!e->get<Grid>()) renderer().box(w.pos, w.rot, vec3(0.6f), vec4(1, 0.7f, 0.2f, 0.9f));
    else {
      Grid* g = e->get<Grid>();
      ivec3 mn, mx;
      g->grid.bounds(mn, mx);
      if (g->grid.count()) {
        vec3 lo = vec3(mn) * g->grid.voxel, hi = vec3(mx + 1) * g->grid.voxel;
        renderer().box(w.toWorld(dvec3((lo + hi) * 0.5f)), w.rot, (hi - lo) * 0.5f, vec4(1, 0.7f, 0.2f, 0.6f));
      }
    }
  }
}

static void openDoc(const std::string& path);

// ---- assets: prefabs, models, scenes; spawning them into the world ------------------------------------------------------
static bool setFieldByName(Component* c, const std::string& want, const json& v) {
  const ComponentType* t = componentType(c->typeName());
  if (!t) return false;
  for (auto& f : t->fields)
    if (f.name == want || (f.type == FieldType::String && f.name.find(want) != std::string::npos)) return fieldSet(c, f, v);
  return false;
}

// where to put something dropped at a world point: the terrain/planet under it (its local frame), else the world
static u32 frameFor(u32 hitEntity, dvec3 world, dvec3& local) {
  Scene& sc = engine().scene;
  u32 f = 0;
  if (Entity* he = sc.get(hitEntity); he && he->get<Terrain>()) f = he->id;
  else if (u32 fp = engine().focusPlanet()) f = fp;
  local = f ? sc.world(f).toLocal(world) : world;
  return f;
}

u32 spawnAsset(const std::string& path, dvec3 world, u32 hitEntity) {
  if (u32 id = spawnAsset2D(path, world)) return id;   // images, sprite atlases, tilesets (twod.cpp)
  Scene& sc = engine().scene;
  dvec3 local;
  u32 frame = frameFor(hitEntity, world, local);
  std::string rel = path.rfind(paths::project() + "/", 0) == 0 ? path.substr(paths::project().size() + 1) : path;
  std::string name = rel.substr(rel.find_last_of('/') + 1);
  name = name.substr(0, name.find('.'));
  editorPushUndo("spawn asset");
  if (path.ends_with(".prefab.json")) {
    json pf;
    if (!loadJson(path, pf)) return 0;
    u32 id = sc.instantiate(pf, frame, local);
    if (Entity* e = sc.get(id)) {
      if (frame) {   // stand it upright on the ground it was dropped on
        if (Terrain* t = sc.get(frame)->get<Terrain>()) {
          dvec3 up = t->rt->upAt(local);
          e->rot = glm::normalize(glm::rotation(e->rot * dvec3(0, 1, 0), up) * e->rot);
        }
      }
      if (Component* c = sc.addComponent(e, "PrefabLink")) setFieldByName(c, "path", rel);
    }
    E.selected = id;
    return id;
  }
  if (path.ends_with(".gltf") || path.ends_with(".glb")) {
    Entity* e = sc.create(name, frame);
    e->pos = local;
    if (Component* c = sc.addComponent(e, "MeshRenderer")) setFieldByName(c, "model", rel);
    else KWARN("MeshRenderer is not in this build yet (the renderer branch adds it)");
    E.selected = e->id;
    return e->id;
  }
  return 0;
}

bool savePrefab(u32 id, const std::string& name) {
  Scene& sc = engine().scene;
  if (!sc.get(id)) return false;
  json pf = sc.saveSubtree(id);
  std::string f = paths::projectFile("prefabs/" + name + ".prefab.json");
  bool ok = saveJson(f, pf);
  if (ok) KLOG("prefab saved: %s", f.c_str());
  return ok;
}

static const char* assetKind(const std::string& f) {
  if (f.ends_with(".prefab.json")) return "PREFAB";
  if (f.ends_with(".gltf") || f.ends_with(".glb")) return "MODEL";
  if (f.ends_with(".png") || f.ends_with(".jpg") || f.ends_with(".tga") || f.ends_with(".ktx2")) return "IMAGE";
  if (f.ends_with(".wav") || f.ends_with(".ogg") || f.ends_with(".mp3") || f.ends_with(".flac")) return "SOUND";
  if (f.ends_with(".json")) return "DATA";
  if (f.ends_with(".glsl")) return "SHADER";
  if (f.ends_with(".cpp") || f.ends_with(".h")) return "CODE";
  if (f.ends_with(".lua") || f.ends_with(".luau")) return "SCRIPT";   // double-click: the code editor; saving hot-reloads it
  return "FILE";
}

static void panelAssets() {
  if (!E.showAssets) return;
  if (ImGui::Begin("Assets", &E.showAssets)) {
    if (E.assetDir.empty() || !fileExists(E.assetDir)) E.assetDir = paths::project();
    // breadcrumbs: project, its folders, the engine's sample content
    if (ImGui::SmallButton(paths::projectName().c_str())) E.assetDir = paths::project();
    for (auto d : {"assets", "prefabs", "scenes", "scripts", "data"}) {
      ImGui::SameLine();
      if (fileExists(paths::projectFile(d)) && ImGui::SmallButton(d)) E.assetDir = paths::projectFile(d);
    }
    if (fileExists(paths::data("samples"))) {
      ImGui::SameLine();
      if (ImGui::SmallButton("engine samples")) E.assetDir = paths::data("samples");
    }
    ImGui::TextDisabled("%s", E.assetDir.c_str());
    if (E.assetDir != paths::project() && ImGui::Selectable(".. (up)")) E.assetDir = E.assetDir.substr(0, E.assetDir.find_last_of('/'));
    float cell = 96;
    int cols = std::max(1, (int)(ImGui::GetContentRegionAvail().x / (cell + 8)));
    int n = 0;
    for (auto& d : listDir(E.assetDir, true)) {
      if (d[0] == '.') continue;
      if (n++ % cols) ImGui::SameLine();
      if (ImGui::Button((d + "/").c_str(), ImVec2(cell, 56))) E.assetDir += "/" + d;
    }
    for (auto& f : listDir(E.assetDir)) {
      if (f[0] == '.') continue;
      if (n++ % cols) ImGui::SameLine();
      std::string path = E.assetDir + "/" + f;
      ImGui::PushID(path.c_str());
      ImGui::BeginGroup();
      ImGui::Button(assetKind(f), ImVec2(cell, 40));
      if (ImGui::BeginDragDropSource()) {   // drag into the viewport to place it
        ImGui::SetDragDropPayload("ASSET", path.c_str(), path.size() + 1);
        ImGui::Text("%s", f.c_str());
        ImGui::EndDragDropSource();
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
        Engine& en = engine();
        if (f.ends_with(".prefab.json") || f.ends_with(".gltf") || f.ends_with(".glb"))
          spawnAsset(path, en.editorCam.pos + en.editorCam.forward() * 6.0, 0);
        else if (f.ends_with(".json") && E.assetDir.ends_with("/scenes")) en.loadScene(path);
        else openDoc(path);
      }
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cell);
      ImGui::TextUnformatted(f.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndGroup();
      ImGui::PopID();
    }
  }
  ImGui::End();
}

// ---- files and the code editor --------------------------------------------------------------------------------------
// The project's editable text: data (JSON), shaders, game code, docs. Saving a shader or data file hot-reloads it;
// saving game code and pressing Build (F7) rebuilds the game module, which swaps in while everything keeps running.
static void openDoc(const std::string& path) {
  for (int i = 0; i < (int)E.docs.size(); i++)
    if (E.docs[i].path == path) { E.activeDoc = i; return; }
  EditorState::Doc d;
  d.path = path;
  if (!readFile(path, d.text)) { KERR("cannot open %s", path.c_str()); return; }
  d.saved = d.text;
  E.docs.push_back(d);
  E.activeDoc = (int)E.docs.size() - 1;
  E.showCode = true;
  ImGui::SetWindowFocus("Code");
}
static void saveDoc(EditorState::Doc& d) {
  if (writeFile(d.path, d.text)) {
    d.saved = d.text;
    KLOG("saved %s", d.path.c_str());
    if (d.path.ends_with(".json") && d.path.find("materials") != std::string::npos) materials().load();
  } else KERR("could not save %s", d.path.c_str());
}

static void fileTree(const std::string& dir, const std::string& label) {
  if (!ImGui::TreeNodeEx(label.c_str(), label.rfind("project", 0) == 0 || label == "game" || label == "scenes" ? ImGuiTreeNodeFlags_DefaultOpen : 0)) return;
  for (auto& d : listDir(dir, true)) fileTree(dir + "/" + d, d);
  for (auto& f : listDir(dir)) {
    ImGui::TreeNodeEx(f.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
      std::string path = dir + "/" + f;
      if (f.ends_with(".json") && dir.ends_with("/scenes")) engine().loadScene(path);
      else openDoc(path);
    }
  }
  ImGui::TreePop();
}

static void panelFiles() {
  if (!E.showFiles) return;
  if (ImGui::Begin("Files", &E.showFiles)) {
    ImGui::TextDisabled("double-click: open (scenes load)");
    if (!paths::project().empty()) fileTree(paths::project(), "project: " + paths::projectName());
    if (ImGui::TreeNode("engine")) {
      for (auto d : {"data", "shaders", "engine", "docs"})
        if (fileExists(paths::root() + "/" + d)) fileTree(paths::root() + "/" + d, d);
      ImGui::TreePop();
    }
  }
  ImGui::End();
}

static void panelCode() {
  if (!E.showCode || E.docs.empty()) return;
  if (ImGui::Begin("Code", &E.showCode)) {
    Engine& en = engine();
    if (ImGui::BeginTabBar("docs", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll)) {
      for (int i = 0; i < (int)E.docs.size(); i++) {
        auto& d = E.docs[i];
        bool open = true;
        std::string name = d.path.substr(d.path.find_last_of('/') + 1) + (d.text != d.saved ? " *" : "") + "###" + d.path;
        if (ImGui::BeginTabItem(name.c_str(), &open, i == E.activeDoc ? ImGuiTabItemFlags_SetSelected : 0)) {
          if (E.activeDoc == i) E.activeDoc = -2;   // selected once, then the user's clicks rule
          bool isGame = d.path.find("/game/") != std::string::npos && d.path.rfind(paths::project(), 0) == 0, isEngine = d.path.find("/engine/") != std::string::npos;
          if (ImGui::Button("Save (Ctrl+S)")) saveDoc(d);
          ImGui::SameLine();
          if (ImGui::Button("Revert")) d.text = d.saved;
          if (isGame) {
            ImGui::SameLine();
            ImGui::BeginDisabled(en.building);
            if (ImGui::Button("Save + build game (F7)")) { saveDoc(d); en.buildGame(); }
            ImGui::EndDisabled();
          }
          ImGui::SameLine();
          ImGui::TextDisabled(isGame ? "game code: build swaps it in live" : isEngine ? "engine code: rebuild, the editor restarts into this session"
                                                                              : "saved files hot-reload");
          ImGui::PushFont(en.monoFont);
          ImGui::InputTextMultiline("##text", &d.text, ImGui::GetContentRegionAvail(), ImGuiInputTextFlags_AllowTabInput);
          if (ImGui::IsItemFocused() && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) saveDoc(d);
          ImGui::PopFont();
          ImGui::EndTabItem();
        }
        if (!open) {
          E.docs.erase(E.docs.begin() + i);
          i--;
        }
      }
      ImGui::EndTabBar();
    }
  }
  ImGui::End();
}

static void panelViewport() {
  Engine& en = engine();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_MenuBar);
  ImGui::PopStyleVar();
  if (ImGui::BeginMenuBar()) {
    if (!en.playing()) {
      if (ImGui::Button(" Play ")) en.play();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play here, in the viewport (F5). Stop puts the scene back.");
    } else {
      if (ImGui::Button(" Stop ")) en.stop();
      ImGui::SameLine();
      if (ImGui::Button(en.paused ? " Resume " : " Pause ")) en.paused = !en.paused;
    }
    bool running = en.gameWindowRunning();
    if (ImGui::Button(running ? " Restart window " : " Run in window ")) en.runGameWindow();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Run the game in its own window, like the released game (F6)");
    if (running && ImGui::Button(" Close window ")) en.stopGameWindow();
    ImGui::Separator();
    const char* tools[] = {"Select", "Move", "Rotate", "Terrain", "Build"};
    for (int i = 0; i < 5; i++) {
      bool on = (int)E.tool == i;
      if (ImGui::MenuItem(tools[i], nullptr, on)) E.tool = (Tool)i;
    }
    editor2DMenu();   // the 2D toggle and 2D tools
    ImGui::Separator();
    ImGui::SetNextItemWidth(110);
    const char* views[] = {"Lit", "Normals", "LOD", "AO", "Materials"};
    ImGui::Combo("##view", &en.rs.debugView, views, 5);
    ImGui::TextDisabled(" %.0f fps", en.fps);
    if (en.time - en.agentTime < 6) {   // an AI agent is working on this scene right now
      float pulse = 0.6f + 0.4f * std::sin((float)en.time * 6);
      ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.85f, pulse), "  AI: %s", en.agentLast.substr(0, 48).c_str());
    }
    if (en.building) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "  building game...");
    if (en.playing()) ImGui::TextColored(ImVec4(0.4f, 1, 0.5f, 1), en.input.relativeMouse() ? "  PLAYING (Esc frees the mouse)" : "  PLAYING (click the view to control)");
    ImGui::EndMenuBar();
  }
  ImVec2 avail = ImGui::GetContentRegionAvail();
  E.vpMin = ImGui::GetCursorScreenPos();
  E.vpSize = avail;
  float fbScale = ImGui::GetIO().DisplayFramebufferScale.x;
  ivec2 px((int)(avail.x * fbScale), (int)(avail.y * fbScale));
  ViewTarget* vt = &en.editorView;
  if (en.playing() && !en.players.empty()) {
    vt = &en.players[0].view;
    en.players[0].rect = ivec4(0, 0, px.x, px.y);
  }
  vt->resize(px);
  ImGui::Image((ImTextureID)(intptr_t)vt->outTex, avail, ImVec2(0, 1), ImVec2(1, 0));
  E.viewportHovered = ImGui::IsItemHovered();
  E.viewportFocused = ImGui::IsWindowFocused();
  if (ImGui::BeginDragDropTarget()) {   // an asset dropped on the world lands where the mouse points
    if (auto* pl = ImGui::AcceptDragDropPayload("ASSET")) {
      dvec3 o, d, hit, n;
      u32 id = 0;
      if (mouseRay(o, d)) {
        if (!en.raycastWorld(o, d, 1e6, hit, n, id)) hit = o + d * 6.0;
        spawnAsset((const char*)pl->Data, hit, id);
      }
    }
    ImGui::EndDragDropTarget();
  }
  if (en.playing()) {
    if (E.viewportHovered && ImGui::IsMouseClicked(0) && !en.input.relativeMouse() && !ui::capturing(0)) en.input.setRelativeMouse(true);   // (not while a game menu has the cursor)
    if (en.input.relativeMouse() && en.input.pressed(SDL_SCANCODE_ESCAPE)) en.input.setRelativeMouse(false);
    en.gameInput = en.input.relativeMouse() && !en.paused;
    if (!en.players.empty()) en.drawHud(en.players[0], ivec4((int)E.vpMin.x, (int)E.vpMin.y, (int)avail.x, (int)avail.y));
  } else {
    en.gameInput = false;
    if (editor2DMode()) editor2DTools(vec2(E.vpMin.x, E.vpMin.y), vec2(avail.x, avail.y), E.viewportHovered);
    else {
      gizmo();
      ViewportInfo vi{vec2(E.vpMin.x, E.vpMin.y), vec2(E.vpSize.x, E.vpSize.y), &en.editorCam, en.editorCam.view(),
                      glm::perspective(en.editorCam.fovY, E.vpSize.x / std::max(1.0f, E.vpSize.y), 0.05f, 1e7f), E.viewportHovered};
      bool used = false;
      for (auto& [m, t] : vpTools()) used |= t(vi);   // subsystem tools (spline points...)
      if (!used) viewportTools();
    }
  }
  ImGui::End();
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
  ImGui::DockBuilderDockWindow("Render", rightBottom);
  ImGui::DockBuilderDockWindow("Stats", rightBottom);
  ImGui::DockBuilderDockWindow("Console", bottom);
  ImGui::DockBuilderDockWindow("Assets", bottom);
  ImGui::DockBuilderFinish(dock);
}

static void menuBar() {
  Engine& en = engine();
  if (!ImGui::BeginMainMenuBar()) return;
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem("New flat world")) runCommand("world.flat");
    if (ImGui::MenuItem("Home star system")) runCommand("scene.system home");
    if (ImGui::MenuItem("Random star system")) runCommand("scene.system random");
    if (ImGui::MenuItem("Save scene", "Ctrl+S")) runCommand("scene.save");
    if (ImGui::BeginMenu("Open scene")) {
      for (auto& f : listDir(paths::projectFile("scenes")))
        if (ImGui::MenuItem(f.c_str())) en.loadScene(paths::projectFile("scenes/" + f));
      ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Screenshot (view)")) runCommand("screenshot");
    if (ImGui::MenuItem("Restart engine (keeps the session)")) en.requestRestart("from the menu");
    if (ImGui::MenuItem("Quit")) en.quit = true;
    ImGui::EndMenu();
  }
  static char newName[64] = "My Game";
  static int newTmpl = 0;
  bool openNew = false;
  if (ImGui::BeginMenu("Project")) {
    ImGui::TextDisabled("Open: %s", en.project.value("name", paths::projectName()).c_str());
    ImGui::Separator();
    for (auto& p : listProjects()) {
      json pj;
      loadJson(paths::root() + "/projects/" + p + "/project.json", pj);
      bool cur = p == paths::projectName();
      if (ImGui::MenuItem((pj.value("name", p) + "##" + p).c_str(), cur ? "open" : nullptr, cur, !cur)) en.openProject(p);
      if (ImGui::IsItemHovered() && pj.contains("description")) ImGui::SetTooltip("%s", pj["description"].get<std::string>().c_str());
    }
    ImGui::Separator();
    if (ImGui::MenuItem("New project...")) openNew = true;
    if (ImGui::MenuItem("Export (standalone build)")) runCommand("project.export");
    ImGui::EndMenu();
  }
  if (openNew) ImGui::OpenPopup("New project");
  if (ImGui::BeginPopupModal("New project", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::InputText("Name", newName, sizeof newName);
    const char* tmpls[] = {"Flat world (driving, RPG, survival, open world)", "Space (star system, planets, orbits)", "Empty (a ground and a box)",
                           "2D (sprites, tilemaps, 2D physics, a platformer level)"};
    ImGui::Combo("Template", &newTmpl, tmpls, 4);
    ImGui::TextDisabled("Makes projects/<name>/ with game code, a scene and an assets folder.");
    if (ImGui::Button("Create and open", ImVec2(200, 0))) {
      static const char* keys[] = {"flat", "space", "empty", "2d"};
      std::string dir;
      for (char c : std::string(newName)) dir += std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : '_';
      if (createProject(newName, keys[newTmpl])) en.openProject(dir);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  if (ImGui::BeginMenu("Edit")) {
    if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !E.undo.empty())) editorUndo();
    if (ImGui::MenuItem("Redo", "Ctrl+Y", false, !E.redo.empty())) editorRedo();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    ImGui::MenuItem("Hierarchy", nullptr, &E.showHierarchy);
    ImGui::MenuItem("Inspector", nullptr, &E.showInspector);
    ImGui::MenuItem("Tools", nullptr, &E.showTools);
    ImGui::MenuItem("Universe", nullptr, &E.showUniverse);
    ImGui::MenuItem("Console", nullptr, &E.showConsole);
    ImGui::MenuItem("Stats", nullptr, &E.showStats);
    ImGui::MenuItem("Render", nullptr, &E.showRender);
    ImGui::MenuItem("Files", nullptr, &E.showFiles);
    ImGui::MenuItem("Assets", nullptr, &E.showAssets);
    ImGui::MenuItem("Code", nullptr, &E.showCode);
    for (auto& p : extPanels()) ImGui::MenuItem(p.name.c_str(), nullptr, &p.open);
    ImGui::MenuItem("ImGui demo", nullptr, &E.showDemo);
    if (ImGui::MenuItem("Reset layout")) E.layoutDone = false;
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
  ImGui::TextDisabled("   %s  |  %s  |  %s", en.project.value("name", paths::projectName()).c_str(), en.scene.name.c_str(),
                      en.scene.path.empty() ? "(unsaved)" : en.scene.path.c_str());
  ImGui::EndMainMenuBar();
}

static void shortcuts() {
  Engine& en = engine();
  Input& in = en.input;
  if (in.uiWantsKeyboard && !E.viewportHovered) return;
  if (E.looking || in.relativeMouse()) return;
  bool ctrl = in.down(SDL_SCANCODE_LCTRL) || in.down(SDL_SCANCODE_RCTRL);
  if (ctrl && in.pressed(SDL_SCANCODE_Z)) editorUndo();
  if (ctrl && in.pressed(SDL_SCANCODE_Y)) editorRedo();
  if (ctrl && in.pressed(SDL_SCANCODE_S)) runCommand("scene.save");
  if (in.pressed(SDL_SCANCODE_F6)) en.runGameWindow();
  if (in.pressed(SDL_SCANCODE_F7) && !en.building) en.buildGame();
  if (in.pressed(SDL_SCANCODE_F5)) {
    if (in.down(SDL_SCANCODE_LSHIFT)) en.stop();
    else en.play();
  }
  if (ImGui::GetIO().WantTextInput) return;
  for (int i = 0; i < 5; i++)
    if (in.pressed(SDL_SCANCODE_1 + i)) E.tool = (Tool)i;
  if (in.pressed(SDL_SCANCODE_F)) focusOn(E.selected);
  if (in.pressed(SDL_SCANCODE_DELETE) && E.selected && !en.playing()) {
    editorPushUndo("delete");
    en.scene.destroy(E.selected);
    E.selected = 0;
  }
}

void editorFrame() {
  Engine& en = engine();
  ImGuizmo::BeginFrame();
  menuBar();
  ImGuiID dock = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
  if (!E.layoutDone) {
    if (!fileExists(paths::userFile("imgui.ini")) || ImGui::DockBuilderGetNode(dock) == nullptr || ImGui::DockBuilderGetNode(dock)->IsLeafNode())
      defaultLayout(dock);
    E.layoutDone = true;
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

  panelHierarchy();
  panelInspector();
  panelTools();
  panelUniverse();
  panelConsole();
  panelStats();
  panelRender();
  panelFiles();
  panelAssets();
  for (auto& p : extPanels())
    if (p.open) {
      if (ImGui::Begin(p.name.c_str(), &p.open)) p.draw();
      ImGui::End();
    }
  if (E.showDemo) ImGui::ShowDemoWindow(&E.showDemo);
  panelViewport();
  panelCode();

  // simulate and render the viewport
  Scene& sc = en.scene;
  if (en.playing()) {
    sc.lodViewers.clear();
    for (auto& p : en.players) sc.lodViewers.push_back(p.cam.pos);
    if (sc.lodViewers.empty()) sc.lodViewers.push_back(en.editorCam.pos);
    sc.update(en.paused ? 0 : en.dt);
    en.updatePlay(en.dt);
  } else {
    sc.lodViewers = {en.editorCam.pos};
    sc.update(en.dt);
    camFromFrame();   // the planet just moved (it orbits at hundreds of m/s): ride along before drawing
    lastPos = en.editorCam.pos;
    lastRot = en.editorCam.rot;
  }
  en.runUpdateHooks(en.dt);   // subsystems (audio, net, nav...) after the world moved, before it is drawn
  drawOverlays();
  FrameScene fs;
  sc.buildFrame(fs);
  fs.selected = E.selected;
  if (en.playing() && !en.players.empty()) {
    renderer().render(en.players[0].view, en.players[0].cam, fs, en.rs);
    en.drawViewHooks(en.players[0].view, en.players[0].cam, &en.players[0]);   // world-space and player UI
  } else {
    renderer().render(en.editorView, en.editorCam, fs, en.rs);
    en.drawViewHooks(en.editorView, en.editorCam, nullptr);
  }
}

}  // namespace kosmos
