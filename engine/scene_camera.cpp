// scene_camera.cpp: the Camera component, a view placed in the scene (Create > Basic > Camera).
//  - While playing, the active Camera with the highest priority is what a local player sees (player -1: everyone;
//    0..3: that split-screen player). It wins over the player's own rig (Character, CameraRig), so a level can have
//    fixed, security, cutscene or menu-backdrop cameras; switch them from code or Luau (e.Camera.active = true). Without
//    an active Camera nothing changes. A scene with no player at all (nothing to stand on) still has a view.
//  - lookAt: an entity the camera keeps turned towards (tracking shots); the camera's own "up" stays its parent's up.
//  - Orthographic cameras see orthoHeight metres top to bottom (3D seen flat; the 2D toolkit has its own Camera2D).
//  - Editor: every Camera draws its frustum; the selected one shows a live preview in the viewport's corner.
//    cam.through <entity> puts the editor camera on its view; cam.align <entity> moves it to the editor's view (undo).
#include <imgui.h>

#include <algorithm>

#include "editor_internal.h"

namespace kosmos {

struct ViewCamera : Component {
  static constexpr const char* TYPE = "Camera";
  const char* typeName() const override { return TYPE; }
  bool active = true;
  int priority = 0;            // the highest active one is used
  int player = -1;             // -1 every local player, else that player (0..3)
  float fov = 60;              // vertical field of view, degrees
  float nearClip = 0.05f;      // metres
  bool orthographic = false;
  float orthoHeight = 10;      // metres seen top to bottom (orthographic)
  int lookAt = 0;              // an entity to keep in the middle of the view (0: none)
  // render-to-texture (polish B, render_rtt.cpp): with a target name the camera is not a player's view; it draws into
  // the texture "rt:<target>" (MeshRenderer.texture, UI <img src="rt:...">): monitors, minimaps, mirrors, portals
  std::string target;
  int width = 512, height = 288;
  float rate = 30;             // pictures per second (0: every frame)
  bool mirror = false;         // left and right swapped (a mirror's picture)
  // lens (polishB, render_dof.cpp): depth of field when focusDistance != 0 (-1: the middle of the view), its f-stop,
  // motion blur scale
  float focusDistance = 0, fStop = 2.8f, motionBlur = 1;
};

static dquat viewRotation(const Scene& sc, const Entity& e, const WorldXf& w, const ViewCamera& c) {
  if (c.lookAt && c.lookAt != (int)e.id)
    if (const Entity* t = sc.get((u32)c.lookAt)) {
      dvec3 to = sc.world(t).pos - w.pos;
      if (glm::length(to) > 1e-4) {
        dvec3 up = sc.world(e.parent).rot * dvec3(0, 1, 0);
        dvec3 d = glm::normalize(to);
        if (std::abs(glm::dot(d, up)) > 0.999) up = w.rot * dvec3(0, 0, 1);
        return glm::quatLookAt(d, up);
      }
    }
  return w.rot;
}

// the Camera entity a local player sees through now (0: none)
static u32 cameraFor(const Scene& sc, int playerIndex) {
  u32 best = 0;
  int bestPri = 0;
  for (auto& [id, e] : sc.entities()) {
    const ViewCamera* c = e->get<ViewCamera>();
    if (!c || !c->active || !e->enabled || !c->target.empty() || (c->player >= 0 && c->player != playerIndex)) continue;
    if (!best || c->priority > bestPri || (c->priority == bestPri && id < best)) best = id, bestPri = c->priority;
  }
  return best;
}

static void applyTo(const Scene& sc, const Entity& e, const ViewCamera& c, Camera& cam) {
  WorldXf w = sc.world(&e);
  cam.pos = w.pos;
  cam.rot = viewRotation(sc, e, w, c);
  cam.fovY = glm::radians(std::clamp(c.fov, 5.0f, 160.0f));
  cam.nearZ = std::max(0.001f, c.nearClip);
  cam.ortho = c.orthographic;
  cam.orthoHeight = std::max(0.01f, c.orthoHeight);
  cam.focusDistance = c.focusDistance, cam.fStop = c.fStop, cam.motionBlur = c.motionBlur;
}

bool sceneCameraActive(int player) { return engine().playing() && cameraFor(engine().scene, player) != 0; }

// ---- editor: frustums, the preview of the selected camera ---------------------------------------------------------------
static ViewTarget g_preview;
static bool g_previewShown = false;

static void drawFrustum(const Scene& sc, const Entity& e, const ViewCamera& c, bool selected) {
  WorldXf w = sc.world(&e);
  dquat r = viewRotation(sc, e, w, c);
  vec4 col = selected ? vec4(1.0f, 0.85f, 0.3f, 1) : vec4(0.75f, 0.8f, 0.9f, 0.7f);
  double aspect = 16.0 / 9.0, d = selected ? 3.0 : 1.5;
  double hh = c.orthographic ? c.orthoHeight * 0.5 : std::tan(glm::radians((double)c.fov) * 0.5) * d, hw = hh * aspect;
  dvec3 o = w.pos;
  dvec3 corner[4], near[4];   // (perspective: the lines meet at the eye; orthographic: a box)
  for (int i = 0; i < 4; i++) {
    corner[i] = o + r * dvec3((i & 1 ? 1 : -1) * hw, (i & 2 ? 1 : -1) * hh, -d);
    near[i] = c.orthographic ? o + r * dvec3((i & 1 ? 1 : -1) * hw, (i & 2 ? 1 : -1) * hh, 0) : o;
  }
  Renderer& R = renderer();
  for (int i = 0; i < 4; i++) R.line(near[i], corner[i], col);
  R.line(corner[0], corner[1], col);
  R.line(corner[1], corner[3], col);
  R.line(corner[3], corner[2], col);
  R.line(corner[2], corner[0], col);
  R.line(corner[2] + r * dvec3(hw * 0.3, hh * 0.15, 0), corner[3] - r * dvec3(hw * 0.3, -hh * 0.15, 0), col);   // which way is up
  R.line(corner[2] + r * dvec3(hw * 0.3, hh * 0.15, 0), o + r * dvec3(0, hh * 1.45, -d), col);
  R.line(corner[3] - r * dvec3(hw * 0.3, -hh * 0.15, 0), o + r * dvec3(0, hh * 1.45, -d), col);
}

void cameraEditorOverlays() {
  Engine& en = engine();
  if (en.playing() || en.mode != Mode::Editor) return;
  for (auto& [id, e] : en.scene.entities())
    if (const ViewCamera* c = e->get<ViewCamera>(); c && e->enabled) drawFrustum(en.scene, *e, *c, isSelected(id));
}

// after the editor view: the selected Camera's view into a small target the Viewport panel shows in its corner
void cameraPreviewRender(const FrameScene& fs) {
  Engine& en = engine();
  g_previewShown = false;
  if (en.playing() || en.mode != Mode::Editor) return;
  Entity* e = en.scene.get(E.selected);
  const ViewCamera* c = e ? e->get<ViewCamera>() : nullptr;
  if (!c) return;
  ivec2 size(std::max(64, (int)(E.vpSize.x * 0.28f)), 0);
  size.y = std::max(36, size.x * 9 / 16);
  g_preview.resize(size);
  Camera cam = en.editorCam;
  applyTo(en.scene, *e, *c, cam);
  renderer().render(g_preview, cam, fs, en.rs);
  g_previewShown = true;
}

// in the Viewport panel (the last frame's preview: drawn before this frame renders)
void cameraPreviewDraw(ImVec2 vpMin, ImVec2 vpSize) {
  if (!g_previewShown || !g_preview.outTex) return;
  Engine& en = engine();
  Entity* e = en.scene.get(E.selected);
  if (!e || !e->get<ViewCamera>()) return;
  float w = vpSize.x * 0.28f, h = w * 9.0f / 16.0f;
  ImVec2 a(vpMin.x + vpSize.x - w - 10, vpMin.y + vpSize.y - h - 30), b(a.x + w, a.y + h);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(ImVec2(a.x - 2, a.y - 20), ImVec2(b.x + 2, b.y + 2), IM_COL32(15, 18, 24, 230), 4);
  dl->AddText(ImVec2(a.x + 4, a.y - 18), IM_COL32(230, 235, 245, 255), ("Camera: " + e->name).c_str());
  dl->AddImage((ImTextureID)(intptr_t)g_preview.outTex, a, b, ImVec2(0, 1), ImVec2(1, 0));
}

// every active Camera with a target draws into it when its rate says so (before the frame's views: Engine loop)
void sceneCamerasRenderTargets(const FrameScene& fs) {
  Engine& en = engine();
  if (!renderer().ready()) return;
  reflectionProbesUpdate(fs);   // (polishB: reflection probes' captures, render_probes.cpp)
  double now = nowSeconds();
  for (auto& [id, e] : en.scene.entities()) {
    const ViewCamera* c = e->get<ViewCamera>();
    if (!c || !c->active || !e->enabled || c->target.empty() || !renderTargetDue(c->target, c->rate, now)) continue;
    Camera cam = en.editorCam;
    applyTo(en.scene, *e, *c, cam);
    renderTargetRender(c->target, cam, ivec2(c->width, c->height), c->mirror, fs, en.rs);
  }
}

void registerSceneCamera() {
  ComponentType t{"Camera", "Rendering",
                  "A view placed in the scene. While playing, the active Camera with the highest priority is what players see "
                  "(instead of their own camera): fixed, security, cutscene and menu cameras. Selected in the editor: a live preview.",
                  {}, [] { return std::make_unique<ViewCamera>(); }};
  t.fields = {KFIELD(ViewCamera, active, FieldType::Bool, 0, 0, "used while playing (switch cameras by turning them on and off)"),
              KFIELD(ViewCamera, priority, FieldType::Int, -10, 10, "the highest active camera wins"),
              KFIELD(ViewCamera, player, FieldType::Int, -1, 3, "-1: every local player; 0..3: that split-screen player"),
              KFIELD(ViewCamera, fov, FieldType::Float, 5, 160, "vertical field of view (degrees)"),
              KFIELD(ViewCamera, nearClip, FieldType::Float, 0.001f, 10, "nearest distance drawn (m)"),
              KFIELD(ViewCamera, orthographic, FieldType::Bool, 0, 0, "parallel projection"),
              KFIELD(ViewCamera, orthoHeight, FieldType::Float, 0.1f, 10000, "orthographic: metres seen top to bottom"),
              entityField(KFIELD(ViewCamera, lookAt, FieldType::Int, 0, 0, "keep this entity in the middle of the view (0: none)")),
              inGroup(KFIELD(ViewCamera, target, FieldType::String, 0, 0, "draw into the texture rt:<target> instead of being a view (monitors, minimaps, mirrors)"), "Render to texture"),
              inGroup(KFIELD(ViewCamera, width, FieldType::Int, 16, 4096, "pixels"), "Render to texture"),
              inGroup(KFIELD(ViewCamera, height, FieldType::Int, 16, 4096, "pixels"), "Render to texture"),
              inGroup(KFIELD(ViewCamera, rate, FieldType::Float, 0, 120, "pictures per second (0: every frame)"), "Render to texture"),
              inGroup(KFIELD(ViewCamera, mirror, FieldType::Bool, 0, 0, "swap left and right (a mirror)"), "Render to texture"),
              inGroup(KFIELD(ViewCamera, focusDistance, FieldType::Float, -1, 10000, "depth of field: metres in focus (0: none, -1: whatever is in the middle)"), "Lens"),
              inGroup(KFIELD(ViewCamera, fStop, FieldType::Float, 0.5f, 32, "aperture: smaller = shallower focus"), "Lens"),
              inGroup(KFIELD(ViewCamera, motionBlur, FieldType::Float, 0, 4, "motion blur (x the render settings' shutter; 0: none)"), "Lens")};
  registerComponentType(t);

  engine().addUpdateHook([](double) {   // after the players' rigs (lateUpdate) and before drawing
    Engine& en = engine();
    if (!en.playing()) return;
    for (auto& lp : en.players)
      if (u32 id = cameraFor(en.scene, lp.index))
        if (const Entity* e = en.scene.get(id)) applyTo(en.scene, *e, *e->get<ViewCamera>(), lp.cam);
  });

  auto camArg = [](const std::vector<std::string>& a) -> Entity* {
    Scene& sc = engine().scene;
    Entity* e = nullptr;
    if (a.size() > 1) e = !a[1].empty() && std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1]);
    else e = sc.get(editorSelection());
    return e && e->get<ViewCamera>() ? e : nullptr;
  };
  registerCommand("cam.through", "cam.through [camera entity]: the editor camera looks through a Camera (default: the selected one)", [camArg](auto& a) {
    Entity* e = camArg(a);
    if (!e) return json{{"error", "no Camera entity (select one or name it)"}};
    Engine& en = engine();
    Camera c = en.editorCam;
    applyTo(en.scene, *e, *e->get<ViewCamera>(), c);
    en.editorCam.pos = c.pos;
    en.editorCam.rot = c.rot;
    return json{{"camera", e->name}, {"pos", {c.pos.x, c.pos.y, c.pos.z}}};
  });
  registerCommand("cam.align", "cam.align [camera entity]: move a Camera to the editor camera's view (undoable)", [camArg](auto& a) {
    Entity* e = camArg(a);
    if (!e) return json{{"error", "no Camera entity (select one or name it)"}};
    Engine& en = engine();
    editorPushUndo("align camera to view");
    WorldXf pw = en.scene.world(e->parent);
    e->pos = pw.toLocal(en.editorCam.pos);
    e->rot = glm::normalize(glm::inverse(pw.rot) * en.editorCam.rot);
    e->get<ViewCamera>()->lookAt = 0;
    return json{{"camera", e->name}, {"pos", {e->pos.x, e->pos.y, e->pos.z}}};
  });
  registerCommand("cam.active", "cam.active [player]: the Camera entity a local player sees through while playing (0: their own)", [](auto& a) {
    int p = a.size() > 1 ? std::stoi(a[1]) : 0;
    u32 id = cameraFor(engine().scene, p);
    Entity* e = engine().scene.get(id);
    return json{{"player", p}, {"camera", id}, {"name", e ? e->name : std::string()}};
  });
}

}  // namespace kosmos
