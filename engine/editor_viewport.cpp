// editor_viewport.cpp: the Viewport panel and everything that happens in it.
//  - Camera: RMB + WASD flight that rides with the planet it is near; F frames the selection; Ctrl+1..9 store and
//    1..9 recall camera bookmarks (per scene, kept in the settings).
//  - Selection: click (Shift/Ctrl add or toggle), drag a box over empty space.
//  - Gizmos: move / rotate / scale of every selected entity at once. Axes are the entity's own (local) or its frame's
//    (global: the planet or flat world it stands on). Rotate and scale turn about the selection's centre or each
//    entity's own origin (pivot). Snapping in steps (G toggles, Ctrl flips it while dragging), a grid on the gizmo's
//    plane, surface snap (the selection follows the mouse over terrain and meshes, upright on the surface normal),
//    End drops the selection onto the ground below it.
//  - Terrain brushes and building grids (tools T and B), asset drops.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <algorithm>

#include "editor_internal.h"
#include "graphics.h"
#include "twod.h"
#include "ui.h"

namespace kosmos {

// ---- camera ---------------------------------------------------------------------------------------------------------
WorldXf frameXf(u32 f) { return f ? engine().scene.world(f) : WorldXf{}; }

void syncCamToFrame() {   // world camera -> frame-local (after the user moved it)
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
void camFromFrame() {
  Engine& en = engine();
  if (E.camFrame && !en.scene.get(E.camFrame)) E.camFrame = 0;
  WorldXf xf = frameXf(E.camFrame);
  en.editorCam.pos = xf.toWorld(E.camLocal);
  en.editorCam.rot = glm::normalize(xf.rot * E.camLocalRot);
}

double altitudeOf(dvec3 p, dvec3* upOut) {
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

// "up" where the entity stands: away from its planet's centre, else its flat world's y, else world y
static dvec3 upAt(u32 id, dvec3 worldPos) {
  Scene& sc = engine().scene;
  for (Entity* p = sc.get(id); p; p = sc.get(p->parent)) {
    if (Terrain* t = p->get<Terrain>()) {
      WorldXf xf = sc.world(p);
      return t->p.shape == TerrainShape::Plane ? xf.rot * dvec3(0, 1, 0) : glm::normalize(worldPos - xf.pos);
    }
    if (p->get<Body>()) return glm::normalize(worldPos - sc.world(p).pos);
  }
  dvec3 up(0, 1, 0);
  altitudeOf(worldPos, &up);
  return up;
}

void flyCamera(double dt) {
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
  if (alt > 1e200) alt = 20;   // no planet or land in the scene (altitudeOf has nothing): a walking-scale speed
  if (E.viewportHovered && !E.looking && in.wheel != 0 && !(E.tool == Tool::Terrain && ImGui::GetIO().KeyCtrl)) E.camSpeedMul = std::clamp(E.camSpeedMul * std::pow(1.2f, in.wheel), 0.01f, 100.0f);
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

// ---- bounds, framing ------------------------------------------------------------------------------------------------
bool entityBounds(u32 id, dvec3& center, double& radius) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(id);
  if (!e) return false;
  WorldXf xf = sc.world(e);
  center = xf.pos;
  radius = 0.5;
  if (Body* b = e->get<Body>()) {
    radius = b->radius * 1.05;
    return true;
  }
  if (Grid* g = e->get<Grid>(); g && g->grid.count()) {
    ivec3 mn, mx;
    g->grid.bounds(mn, mx);
    vec3 lo = vec3(mn) * g->grid.voxel, hi = vec3(mx + 1) * g->grid.voxel;
    center = xf.toWorld(dvec3((lo + hi) * 0.5f));
    radius = glm::length(hi - lo) * 0.5;
    return true;
  }
  if (MeshRenderer* mr = e->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready()) {
    vec3 lo = mr->ref->bmin * e->scale, hi = mr->ref->bmax * e->scale;
    center = xf.toWorld(dvec3((lo + hi) * 0.5f));
    radius = std::max(0.05, (double)glm::length(hi - lo) * 0.5);
    return true;
  }
  if (RigidBody* rb = e->get<RigidBody>()) {
    radius = rb->shape == PropShape::Box ? glm::length(rb->size) : std::max(rb->size.x, rb->size.y);
    return true;
  }
  if (Light* l = e->get<Light>()) {
    radius = l->type == LightType::Directional ? 2.0 : std::min(5.0, (double)l->range * 0.25);
    return true;
  }
  // a group: the union of its children
  bool any = false;
  dvec3 lo(1e300), hi(-1e300);
  for (u32 k : e->children) {
    dvec3 c;
    double r;
    if (!entityBounds(k, c, r)) continue;
    lo = glm::min(lo, c - r), hi = glm::max(hi, c + r);
    any = true;
  }
  if (any) {
    center = (lo + hi) * 0.5;
    radius = glm::length(hi - lo) * 0.5;
  }
  return any;
}

static void frameIds(const std::vector<u32>& ids) {
  Engine& en = engine();
  dvec3 lo(1e300), hi(-1e300);
  int n = 0;
  for (u32 id : ids) {
    dvec3 c;
    double r = 0.5;
    if (!engine().scene.get(id)) continue;
    entityBounds(id, c, r);
    lo = glm::min(lo, c - r), hi = glm::max(hi, c + r);
    n++;
  }
  if (!n) return;
  dvec3 c = (lo + hi) * 0.5;
  double r = std::max(0.3, glm::length(hi - lo) * 0.5);
  double dist = r / std::sin(en.editorCam.fovY * 0.5) * 1.15;
  en.editorCam.pos = c - en.editorCam.forward() * dist;
  syncCamToFrame();
}
void focusOn(u32 id) { frameIds({id}); }
void frameSelection() {
  syncSelection();
  frameIds(E.selection);
}

// ---- camera bookmarks (per scene) -----------------------------------------------------------------------------------
static std::string bookmarkKey() {
  Scene& sc = engine().scene;
  return "bookmarks:" + paths::projectName() + ":" + (sc.path.empty() ? sc.name : sc.path.substr(sc.path.find_last_of('/') + 1));
}
static std::string g_bookmarksFor;
static void bookmarksSync() {   // the scene changed: its own bookmarks
  std::string k = bookmarkKey();
  if (k == g_bookmarksFor) return;
  g_bookmarksFor = k;
  for (auto& b : E.bookmarks) b = Bookmark{};
  json arr = settings().value(k, json::array());
  for (auto& b : arr) {
    int i = b.value("slot", -1);
    if (i < 0 || i > 8 || !b.contains("local") || !b.contains("rot")) continue;
    Bookmark& m = E.bookmarks[i];
    m.set = true;
    m.frame = b.value("frame", 0u);
    auto& l = b["local"];
    auto& r = b["rot"];
    m.local = dvec3(l[0].get<double>(), l[1].get<double>(), l[2].get<double>());
    m.rot = dquat(r[0].get<double>(), r[1].get<double>(), r[2].get<double>(), r[3].get<double>());
  }
}
void bookmarkStore(int slot) {
  if (slot < 0 || slot > 8) return;
  bookmarksSync();
  syncCamToFrame();
  E.bookmarks[slot] = {true, E.camFrame, E.camLocal, E.camLocalRot};
  json arr = json::array();
  for (int i = 0; i < 9; i++)
    if (auto& m = E.bookmarks[i]; m.set)
      arr.push_back({{"slot", i}, {"frame", m.frame}, {"local", {m.local.x, m.local.y, m.local.z}}, {"rot", {m.rot.w, m.rot.x, m.rot.y, m.rot.z}}});
  settings()[bookmarkKey()] = arr;
  toast(strf("Camera bookmark %d stored", slot + 1), 1);
}
bool bookmarkRecall(int slot) {
  if (slot < 0 || slot > 8) return false;
  bookmarksSync();
  Bookmark& m = E.bookmarks[slot];
  if (!m.set) {
    toast(strf("No camera bookmark %d (Ctrl+%d stores one)", slot + 1, slot + 1), 2);
    return false;
  }
  E.camFrame = engine().scene.get(m.frame) ? m.frame : 0;
  E.camLocal = m.local;
  E.camLocalRot = m.rot;
  camFromFrame();
  return true;
}

// ---- picking --------------------------------------------------------------------------------------------------------
bool mouseRay(dvec3& o, dvec3& d) {
  ImVec2 m = ImGui::GetMousePos();
  vec2 uv((m.x - E.vpMin.x) / std::max(1.0f, E.vpSize.x), (m.y - E.vpMin.y) / std::max(1.0f, E.vpSize.y));
  if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) return false;
  return engine().pickRay(engine().editorCam, vec2(uv.x * 2 - 1, 1 - uv.y * 2), o, d);
}
static mat4 gizmoProj() {
  float aspect = E.vpSize.x / std::max(1.0f, E.vpSize.y);
  return glm::perspective(engine().editorCam.fovY, aspect, 0.05f, 1e7f);
}
bool toScreen(dvec3 world, ImVec2& out) {
  Camera& c = engine().editorCam;
  vec4 clip = gizmoProj() * c.view() * vec4(vec3(world - c.pos), 1.0f);
  if (clip.w <= 1e-4f) return false;
  vec2 ndc = vec2(clip) / clip.w;
  out = ImVec2(E.vpMin.x + (ndc.x * 0.5f + 0.5f) * E.vpSize.x, E.vpMin.y + (0.5f - ndc.y * 0.5f) * E.vpSize.y);
  return true;
}
static bool isWorldThing(const Entity& e) { return e.get<Terrain>() || e.get<Body>() || e.get<Star>() || e.get<World>(); }
static bool underSelection(u32 id) {   // the entity or one of its ancestors is selected
  Scene& sc = engine().scene;
  for (Entity* p = sc.get(id); p; p = sc.get(p->parent))
    if (isSelected(p->id)) return true;
  return false;
}

static void boxSelect(ImVec2 a, ImVec2 b, bool add, bool toggle) {
  ImVec2 lo(std::min(a.x, b.x), std::min(a.y, b.y)), hi(std::max(a.x, b.x), std::max(a.y, b.y));
  std::vector<u32> hits;
  for (auto& [id, e] : engine().scene.entities()) {
    if (isWorldThing(*e)) continue;
    dvec3 c;
    double r;
    entityBounds(id, c, r);
    ImVec2 s;
    if (toScreen(c, s) && s.x >= lo.x && s.x <= hi.x && s.y >= lo.y && s.y <= hi.y) hits.push_back(id);
  }
  std::sort(hits.begin(), hits.end());
  if (toggle)
    for (u32 id : hits) selectToggle(id);
  else if (add)
    for (u32 id : hits) selectAdd(id);
  else selectSet(hits);
}

// ---- tools in the view: brush, build, select ------------------------------------------------------------------------
static void viewportTools() {
  Engine& en = engine();
  Scene& sc = en.scene;
  Input& in = en.input;
  ImGuiIO& io = ImGui::GetIO();
  bool selectTool = E.tool == Tool::Select || E.tool == Tool::Move || E.tool == Tool::Rotate || E.tool == Tool::Scale;
  if (E.boxSelecting) {   // dragging a box (continues outside the view)
    ImVec2 m = ImGui::GetMousePos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(E.boxStart, m, IM_COL32(80, 150, 255, 40));
    dl->AddRect(E.boxStart, m, IM_COL32(110, 170, 255, 220));
    if (!ImGui::IsMouseDown(0)) {
      E.boxSelecting = false;
      if (std::abs(m.x - E.boxStart.x) > 4 || std::abs(m.y - E.boxStart.y) > 4) boxSelect(E.boxStart, m, io.KeyShift, io.KeyCtrl);
    }
    return;
  }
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
    static const vec4 cols[] = {vec4(1, 0.4f, 0.2f, 1), vec4(0.3f, 1, 0.4f, 1), vec4(0.3f, 0.7f, 1, 1), vec4(0.8f, 0.6f, 1, 1), vec4(1, 0.9f, 0.3f, 1)};
    vec4 col = cols[std::clamp(E.brushKind, 0, 4)];
    renderer().circle(hit, n, E.brushRadius, col);
    renderer().circle(hit, n, E.brushRadius * 0.5, col * vec4(1, 1, 1, 0.5f));
    brushHotkeys();   // [ ] and Ctrl+wheel size, 1..5 kind, Alt+click picks the material
    if (ImGui::GetIO().KeyAlt && in.mousePressed(SDL_BUTTON_LEFT)) {   // the eyedropper
      E.brushMaterial = std::max(1, (int)t->rt->gen().materialAt(local, nullptr));
      toast("Material: " + materials()[E.brushMaterial].name, 0);
      return;
    }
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
      static const EditKind kinds[] = {EditKind::Dig, EditKind::Add, EditKind::Flatten, EditKind::Smooth, EditKind::Paint};
      ed.kind = kinds[std::clamp(E.brushKind, 0, 4)];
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
      selectOnly(ge->id);
    }
    return;
  }
  if (entityPickActive()) {   // an inspector field's eyedropper: the next click picks its entity
    ImGui::SetTooltip("Click the entity for the field (Esc cancels)");
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) entityPickDone(0);
    else if (ImGui::IsMouseClicked(0)) entityPickDone(any ? id : 0);
    return;
  }
  if (!selectTool) return;
  // select: a click picks (Shift adds, Ctrl toggles); a drag from empty space (or with Shift/Ctrl) draws a box
  static ImVec2 pressAt;
  static bool pressed = false;
  if (ImGui::IsMouseClicked(0)) {
    pressAt = ImGui::GetMousePos();
    pressed = true;
  }
  if (pressed && ImGui::IsMouseDown(0)) {
    ImVec2 m = ImGui::GetMousePos();
    if (std::abs(m.x - pressAt.x) > 5 || std::abs(m.y - pressAt.y) > 5) {
      E.boxSelecting = true;
      E.boxStart = pressAt;
      pressed = false;
    }
  }
  if (pressed && ImGui::IsMouseReleased(0)) {
    pressed = false;
    u32 pick = any ? id : 0;
    if (io.KeyCtrl) selectToggle(pick);
    else if (io.KeyShift) selectAdd(pick);
    else selectOnly(pick);
  }
}

// ---- gizmo: move / rotate / scale every selected entity -------------------------------------------------------------
struct Orig { u32 id; WorldXf w; vec3 scale; };
static std::vector<Orig> g_orig;
static dvec3 g_pivot0{0};
static dquat g_axes0{1, 0, 0, 0};
static mat4 g_gizmo{1};
static bool g_wasUsing = false;

static std::vector<u32> movable() {
  Scene& sc = engine().scene;
  std::vector<u32> r;
  for (u32 id : selectionRoots()) {
    Entity* e = sc.get(id);
    if (Body* b = e->get<Body>(); b && b->onRails && sc.get(e->parent)) continue;   // moved by its orbit
    if (e->get<Terrain>()) continue;   // the ground itself (a flat world's land is everything's frame): the inspector moves it
    r.push_back(id);
  }
  return r;
}
// the gizmo's axes: the active entity's own, or the frame it lives in (its parent's)
static dquat gizmoAxes(u32 active) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(active);
  if (!e) return dquat(1, 0, 0, 0);
  if (E.gizmoLocal) return sc.world(e).rot;
  return e->parent ? sc.world(e->parent).rot : dquat(1, 0, 0, 0);
}
static void setWorld(Entity* e, dvec3 wp, dquat wr) {
  Scene& sc = engine().scene;
  WorldXf pw = e->parent ? sc.world(e->parent) : WorldXf{};
  if (e->get<Body>() && sc.get(e->parent) && sc.get(e->parent)->get<Body>()) e->pos = wp - pw.pos;   // inertial orbit frame
  else e->pos = pw.toLocal(wp);
  e->rot = glm::normalize(glm::inverse(pw.rot) * wr);
}

static void gizmo() {
  Engine& en = engine();
  Scene& sc = en.scene;
  bool op3 = E.tool == Tool::Move || E.tool == Tool::Rotate || E.tool == Tool::Scale;
  if (!op3 || en.playing()) return;
  std::vector<u32> ids = movable();
  if (ids.empty()) return;
  u32 active = std::find(ids.begin(), ids.end(), E.selected) != ids.end() ? E.selected : ids.back();
  Camera& c = en.editorCam;
  ImGuizmo::OPERATION op = E.tool == Tool::Move ? ImGuizmo::TRANSLATE : E.tool == Tool::Rotate ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
  bool using_ = ImGuizmo::IsUsing();
  if (!using_ || !g_wasUsing) {   // not dragging: (re)build the gizmo on the selection, remember where everything is
    g_orig.clear();
    dvec3 sum(0);
    for (u32 id : ids) {
      Entity* e = sc.get(id);
      g_orig.push_back({id, sc.world(e), e->scale});
      sum += g_orig.back().w.pos;
    }
    g_pivot0 = (E.pivotIndividual || ids.size() == 1) ? sc.world(active).pos : sum / (double)ids.size();
    g_axes0 = gizmoAxes(active);
    g_gizmo = glm::translate(mat4(1), vec3(g_pivot0 - c.pos)) * mat4(glm::mat3_cast(quat(g_axes0)));
  }
  mat4 view = c.view(), proj = gizmoProj();
  ImGuizmo::SetOrthographic(false);
  ImGuizmo::SetDrawlist();
  ImGuizmo::SetRect(E.vpMin.x, E.vpMin.y, E.vpSize.x, E.vpSize.y);
  bool snapOn = E.snap != ImGui::GetIO().KeyCtrl;   // Ctrl flips snapping while dragging
  float snap[3] = {E.snapMove, E.snapMove, E.snapMove};
  if (op == ImGuizmo::ROTATE) snap[0] = E.snapRotate;
  if (op == ImGuizmo::SCALE) snap[0] = E.snapScale;
  bool moved = ImGuizmo::Manipulate(&view[0][0], &proj[0][0], op, ImGuizmo::LOCAL, &g_gizmo[0][0], nullptr, snapOn ? snap : nullptr);
  using_ = ImGuizmo::IsUsing();
  if (using_ && !g_wasUsing) editorPushUndo(op == ImGuizmo::TRANSLATE ? "move" : op == ImGuizmo::ROTATE ? "rotate" : "scale");
  g_wasUsing = using_;
  if (!moved || !using_) return;
  // the whole drag as one transform of the start state (no drift): translation, rotation, per-axis scale
  dvec3 pivot = c.pos + dvec3(vec3(g_gizmo[3]));
  dvec3 T = pivot - g_pivot0;
  mat3 m3(g_gizmo);
  vec3 S(glm::length(m3[0]), glm::length(m3[1]), glm::length(m3[2]));
  dquat Rnow = dquat(glm::quat_cast(mat3(m3[0] / std::max(S.x, 1e-6f), m3[1] / std::max(S.y, 1e-6f), m3[2] / std::max(S.z, 1e-6f))));
  dquat R = glm::normalize(Rnow * glm::inverse(g_axes0));
  if (op == ImGuizmo::TRANSLATE) R = dquat(1, 0, 0, 0), S = vec3(1);
  if (op != ImGuizmo::SCALE) S = vec3(1);
  if (op == ImGuizmo::ROTATE && snapOn) {   // whole steps exactly (the gizmo's float matrix drifts a little per frame)
    if (R.w < 0) R = -R;
    dvec3 ax(R.x, R.y, R.z);
    double len = glm::length(ax), step = glm::radians((double)E.snapRotate);
    if (len > 1e-9 && step > 0) R = glm::angleAxis(std::round(2.0 * std::atan2(len, R.w) / step) * step, ax / len);
  }
  if (op == ImGuizmo::SCALE && snapOn && E.snapScale > 0)
    for (int i = 0; i < 3; i++) S[i] = std::max(E.snapScale, std::round(S[i] / E.snapScale) * E.snapScale);
  if (E.surfaceSnap && op == ImGuizmo::TRANSLATE) {   // follow the mouse over the surfaces under it
    dvec3 o, d, hit, n;
    u32 hid = 0;
    if (mouseRay(o, d) && en.raycastWorld(o, d, 1e7, hit, n, hid, [](u32 id) { return underSelection(id); })) {
      T = hit - g_pivot0;
      if (E.alignToNormal) {
        dvec3 up0 = g_orig.size() ? g_orig.back().w.rot * dvec3(0, 1, 0) : dvec3(0, 1, 0);
        for (auto& o2 : g_orig)
          if (o2.id == active) up0 = o2.w.rot * dvec3(0, 1, 0);
        R = glm::rotation(glm::normalize(up0), glm::normalize(n));
      }
      g_gizmo[3] = vec4(vec3(hit - c.pos), 1);
    }
  }
  dmat3 Ax = glm::mat3_cast(g_axes0), AxT = glm::transpose(Ax);
  dmat3 Sg = Ax * dmat3(glm::scale(glm::dmat4(1), dvec3(S))) * AxT;   // the scale along the gizmo's axes, in world
  for (auto& o2 : g_orig) {
    Entity* e = sc.get(o2.id);
    if (!e) continue;
    dvec3 base = E.pivotIndividual ? o2.w.pos : g_pivot0;
    dvec3 off = o2.w.pos - base;
    dvec3 wp = base + R * (Sg * off) + T;
    dquat wr = glm::normalize(R * o2.w.rot);
    setWorld(e, wp, wr);
    if (op == ImGuizmo::SCALE) {   // the entity's own axes stretched by the gizmo's scale
      dmat3 er = glm::mat3_cast(o2.w.rot);
      vec3 k;
      for (int i = 0; i < 3; i++) k[i] = (float)glm::length(Sg * er[i]);
      e->scale = glm::max(o2.scale * k, vec3(1e-4f));
    }
  }
}

// G snapping, Shift+G grid, X global/local, P pivot
void gizmoKeys() {
  Input& in = engine().input;
  bool shift = in.down(SDL_SCANCODE_LSHIFT) || in.down(SDL_SCANCODE_RSHIFT);
  if (in.pressed(SDL_SCANCODE_G)) {
    if (shift) E.showGrid = !E.showGrid;
    else {
      E.snap = !E.snap;
      toast(E.snap ? strf("Snapping on (%.2f m, %.0f deg, %.2f)", E.snapMove, E.snapRotate, E.snapScale) : "Snapping off");
    }
  }
  if (in.pressed(SDL_SCANCODE_X)) E.gizmoLocal = !E.gizmoLocal;
  if (in.pressed(SDL_SCANCODE_P)) E.pivotIndividual = !E.pivotIndividual;
}

// ---- dropping onto the ground ---------------------------------------------------------------------------------------
int dropToSurface(const std::vector<u32>& ids) {
  Engine& en = engine();
  Scene& sc = en.scene;
  if (ids.empty() || en.playing()) return 0;
  editorPushUndo("drop to surface");
  int n = 0;
  for (u32 id : ids) {
    Entity* e = sc.get(id);
    if (!e || isWorldThing(*e)) continue;
    WorldXf w = sc.world(e);
    dvec3 up = upAt(e->parent, w.pos);
    double bottom = 0;   // from the origin down to the lowest point (along the entity's up)
    if (MeshRenderer* mr = e->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready()) bottom = -mr->ref->bmin.y * e->scale.y;
    else if (RigidBody* rb = e->get<RigidBody>()) bottom = rb->shape == PropShape::Box ? rb->size.y : rb->shape == PropShape::Sphere ? rb->size.x : rb->size.y + rb->size.x;
    dvec3 hit, nrm;
    u32 hid = 0;
    auto skip = [id](u32 x) {
      for (Entity* p = engine().scene.get(x); p; p = engine().scene.get(p->parent))
        if (p->id == id) return true;
      return false;
    };
    if (!en.raycastWorld(w.pos + up * 0.25, -up, 5000, hit, nrm, hid, skip)) continue;
    dvec3 newUp = E.alignToNormal ? glm::normalize(nrm) : up;
    dquat wr = E.alignToNormal ? glm::normalize(glm::rotation(glm::normalize(w.rot * dvec3(0, 1, 0)), newUp) * w.rot) : w.rot;
    setWorld(e, hit + newUp * bottom, wr);
    n++;
  }
  if (n) toast(strf("Dropped %d onto the surface", n), 1);
  return n;
}

// ---- overlays: orbits, selection, grid ------------------------------------------------------------------------------
static void drawGrid() {
  Engine& en = engine();
  Scene& sc = en.scene;
  bool op3 = E.tool == Tool::Move || E.tool == Tool::Rotate || E.tool == Tool::Scale;
  if (!E.showGrid || en.playing() || E.tool == Tool::Terrain || editor2DMode()) return;
  dvec3 origin;
  dquat axes;
  std::vector<u32> ids = op3 ? movable() : std::vector<u32>{};
  if (!ids.empty()) {   // the gizmo's plane, through the pivot
    u32 active = std::find(ids.begin(), ids.end(), E.selected) != ids.end() ? E.selected : ids.back();
    dvec3 sum(0);
    for (u32 id : ids) sum += sc.world(id).pos;
    origin = (E.pivotIndividual || ids.size() == 1) ? sc.world(active).pos : sum / (double)ids.size();
    if (ImGuizmo::IsUsing()) origin = g_pivot0;
    axes = gizmoAxes(active);
  } else {   // the ground at the centre of the view, its frame's axes laid flat on it
    dvec3 hit, n;
    u32 hid;
    if (!en.raycastWorld(en.editorCam.pos, en.editorCam.forward(), 2000, hit, n, hid)) return;
    origin = hit;
    dvec3 up = upAt(hid, hit);
    if (std::abs(glm::dot(en.editorCam.forward(), up)) < 0.3) return;   // seen edge-on it is only a line on the horizon
    Entity* he = sc.get(hid);
    dquat fr = he ? sc.world(he).rot : dquat(1, 0, 0, 0);
    dvec3 x = fr * dvec3(1, 0, 0);
    x = x - up * glm::dot(x, up);
    if (glm::length2(x) < 1e-8) x = glm::cross(up, dvec3(0, 0, 1));
    x = glm::normalize(x);
    axes = glm::quat_cast(dmat3(x, up, glm::cross(x, up)));
  }
  double dist = glm::distance(en.editorCam.pos, origin);
  double s = E.snap ? E.snapMove : std::pow(10.0, std::floor(std::log10(std::max(dist, 1.0) * 0.08)));
  while (s * 40 < dist * 0.25) s *= 10;   // never a carpet of lines
  int N = 20;
  dvec3 X = axes * dvec3(1, 0, 0), Z = axes * dvec3(0, 0, 1);
  // lines on whole multiples of the step in the frame's coordinates (they stay put while things move)
  dvec3 l = glm::inverse(axes) * origin;
  double ox = std::floor(l.x / s) * s, oz = std::floor(l.z / s) * s;
  dvec3 base = axes * dvec3(ox, l.y, oz);
  for (int i = -N; i <= N; i++) {
    long long gi = (long long)std::llround(ox / s) + i, gk = (long long)std::llround(oz / s) + i;
    float a = 0.35f * (1.0f - std::abs(i) / (float)(N + 1));
    vec4 cx = gi % 10 == 0 ? vec4(0.75f, 0.85f, 1, a * 1.6f) : vec4(0.6f, 0.7f, 0.9f, a);
    vec4 cz = gk % 10 == 0 ? vec4(0.75f, 0.85f, 1, a * 1.6f) : vec4(0.6f, 0.7f, 0.9f, a);
    renderer().line(base + X * (i * s) - Z * (N * s), base + X * (i * s) + Z * (N * s), cx);
    renderer().line(base + Z * (i * s) - X * (N * s), base + Z * (i * s) + X * (N * s), cz);
  }
}

void drawOverlays() {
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
      renderer().polyline(pts, isSelected(id) ? vec4(1, 0.7f, 0.2f, 0.9f) : vec4(0.4f, 0.6f, 1.0f, 0.35f), true);
    }
  for (u32 id : E.selection) {
    Entity* e = sc.get(id);
    if (!e) continue;
    bool active = id == E.selected;
    vec4 col = active ? vec4(1, 0.7f, 0.2f, 0.9f) : vec4(1, 0.85f, 0.45f, 0.55f);
    WorldXf w = sc.world(e);
    if (Body* b = e->get<Body>()) renderer().circle(w.pos, en.editorCam.pos - w.pos, b->radius * 1.08, col, 96);
    else if (Grid* g = e->get<Grid>()) {
      ivec3 mn, mx;
      g->grid.bounds(mn, mx);
      if (g->grid.count()) {
        vec3 lo = vec3(mn) * g->grid.voxel, hi = vec3(mx + 1) * g->grid.voxel;
        renderer().box(w.toWorld(dvec3((lo + hi) * 0.5f)), w.rot, (hi - lo) * 0.5f, col);
      }
    } else if (MeshRenderer* mr = e->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready()) {
      vec3 lo = mr->ref->bmin * e->scale, hi = mr->ref->bmax * e->scale;
      renderer().box(w.toWorld(dvec3((lo + hi) * 0.5f)), w.rot, (hi - lo) * 0.5f, col);
    } else if (!e->get<Terrain>()) renderer().box(w.pos, w.rot, vec3(0.6f), col);
  }
  drawGrid();
}

// ---- the Viewport panel ---------------------------------------------------------------------------------------------
static bool toggleButton(const char* label, bool on, const char* tip) {
  if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
  bool r = ImGui::SmallButton(label);
  if (on) ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
  return r;
}

static void viewportToolbar() {
  Engine& en = engine();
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
  static const char* keys[] = {"Q", "W", "E", "R", "T", "B"};
  for (int i = 0; i < kToolCount; i++) {
    if (ImGui::MenuItem(kToolNames[i], nullptr, (int)E.tool == i)) E.tool = (Tool)i;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s (%s)", kToolNames[i], keys[i]);
  }
  editor2DMenu();   // the 2D toggle and 2D tools
  ImGui::Separator();
  if (!editor2DMode()) {   // 3D gizmo options (2D has its own tools)
    if (toggleButton(E.gizmoLocal ? "Local" : "Global", E.gizmoLocal, "Gizmo axes (X): the entity's own (Local) or its planet's / world's (Global)"))
      E.gizmoLocal = !E.gizmoLocal;
    if (toggleButton(E.pivotIndividual ? "Pivot: each" : "Pivot: centre", E.pivotIndividual,
                     "Rotate and scale about the selection's centre or each entity's own origin (P)"))
      E.pivotIndividual = !E.pivotIndividual;
    if (toggleButton("Snap", E.snap, "Snapping (G); Ctrl while dragging flips it. Right-click: the steps")) E.snap = !E.snap;
    if (ImGui::BeginPopupContextItem("snapsteps")) {
      ImGui::SetNextItemWidth(120);
      ImGui::DragFloat("move (m)", &E.snapMove, 0.01f, 0.01f, 100.0f, "%.2f");
      ImGui::SetNextItemWidth(120);
      ImGui::DragFloat("rotate (deg)", &E.snapRotate, 0.5f, 1.0f, 90.0f, "%.0f");
      ImGui::SetNextItemWidth(120);
      ImGui::DragFloat("scale", &E.snapScale, 0.01f, 0.01f, 10.0f, "%.2f");
      for (float s : {0.1f, 0.25f, 0.5f, 1.0f, 2.0f}) {
        if (ImGui::SmallButton(strf("%g m", s).c_str())) E.snapMove = s;
        ImGui::SameLine();
      }
      ImGui::NewLine();
      ImGui::EndPopup();
    }
    if (toggleButton("Grid", E.showGrid, "The grid on the gizmo's plane (Shift+G)")) E.showGrid = !E.showGrid;
    if (toggleButton("Surface", E.surfaceSnap, "Surface snap: moving follows the mouse over terrain and meshes, upright on the surface "
                                                "(right-click: align to the normal)"))
      E.surfaceSnap = !E.surfaceSnap;
    if (ImGui::BeginPopupContextItem("surfopts")) {
      ImGui::Checkbox("Align to the surface normal", &E.alignToNormal);
      ImGui::EndPopup();
    }
    ImGui::Separator();
  }
  ImGui::SetNextItemWidth(90);
  const char* views[] = {"Lit", "Normals", "LOD", "AO", "Materials"};
  ImGui::Combo("##view", &en.rs.debugView, views, 5);
  ImGui::TextDisabled(" %.0f fps", en.fps);
  if (en.time - en.agentTime < 6) {   // an AI agent is working on this scene right now
    float pulse = 0.6f + 0.4f * std::sin((float)en.time * 6);
    ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.85f, pulse), "  AI: %s", en.agentLast.substr(0, 48).c_str());
  }
  if (en.building) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "  building game...");
  problemsBadge();
  if (en.playing()) ImGui::TextColored(ImVec4(0.4f, 1, 0.5f, 1), en.input.relativeMouse() ? "  PLAYING (Esc frees the mouse)" : "  PLAYING (click the view to control)");
}

void panelViewport() {
  Engine& en = engine();
  bookmarksSync();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_MenuBar);
  ImGui::PopStyleVar();
  if (ImGui::BeginMenuBar()) {
    viewportToolbar();
    ImGui::EndMenuBar();
  }
  sceneTabBar();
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
        u32 made = spawnAsset((const char*)pl->Data, hit, id);
        if (Entity* e = en.scene.get(made); e && E.alignToNormal && id && glm::length2(n) > 0.5) {   // upright on the surface
          WorldXf w = en.scene.world(e);
          setWorld(e, w.pos, glm::normalize(glm::rotation(glm::normalize(w.rot * dvec3(0, 1, 0)), glm::normalize(n)) * w.rot));
        }
      }
    }
    ImGui::EndDragDropTarget();
  }
  // corner readout: selection, snapping
  if (!en.playing()) {
    std::string s = strf("%s  |  %s%s", kToolNames[(int)E.tool], E.gizmoLocal ? "local" : "global", E.snap ? strf("  |  snap %.2f m %.0f deg", E.snapMove, E.snapRotate).c_str() : "");
    if (E.selection.size() > 1) s += strf("  |  %d selected", (int)E.selection.size());
    ImGui::GetWindowDrawList()->AddText(ImVec2(E.vpMin.x + 8, E.vpMin.y + avail.y - 22), IM_COL32(220, 225, 235, 170), s.c_str());
    cameraPreviewDraw(E.vpMin, avail);   // the selected Camera's view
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
      padBrushFrame();   // the terrain brush by gamepad (editor_tools.cpp)
      bool used = false;
      for (auto& [m, t] : editorViewportTools()) used |= t(vi);   // subsystem tools (spline points...)
      if (!used) viewportTools();
      createViewportMenu();   // a quick right-click: "Add here"
    }
  }
  ImGui::End();
}

}  // namespace kosmos
