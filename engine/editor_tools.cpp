// editor_tools.cpp: the terrain brush's UI (the Tools panel's Terrain page), its hotkeys and gamepad control.
//  - Five brushes as big buttons: Dig, Add, Flatten, Smooth, Paint. Smooth was in the engine (EditKind::Smooth) but not
//    offered. Shapes, size, strength, and the materials as colour swatches.
//  - Hotkeys with the view hovered: 1..5 brush, [ ] or Ctrl+wheel size, Alt+click picks the material under the mouse.
//  - Gamepad (tool T): aim with the view's centre.
//      * RT applies, LT does the opposite (dig <-> add);
//      * LB/RB change the brush;
//      * d-pad up/down the size, left/right the material;
//      * Y the shape.
//    The fly camera keeps the sticks.
// The brush model (tool x operation, size and strength) follows Terrain3D's editor (MIT); the code is Kosmos's own.
#include <SDL.h>
#include <imgui.h>

#include <algorithm>

#include "editor_internal.h"

namespace kosmos {

static const char* kKinds[] = {"Dig", "Add", "Flatten", "Smooth", "Paint"};
static const char* kKindTips[] = {"Remove ground (hold to keep digging)", "Put ground (soil, or the material) back", "Level to where the stroke started",
                                  "Even out bumps and sharp edges", "Change the material, not the shape"};
static const ImVec4 kKindCols[] = {ImVec4(0.85f, 0.35f, 0.2f, 1), ImVec4(0.25f, 0.75f, 0.35f, 1), ImVec4(0.25f, 0.55f, 0.85f, 1),
                                   ImVec4(0.6f, 0.45f, 0.85f, 1), ImVec4(0.85f, 0.75f, 0.25f, 1)};

void terrainBrushPanel() {
  float avail = ImGui::GetContentRegionAvail().x, sp = ImGui::GetStyle().ItemSpacing.x;
  int perRow = avail / 5 - sp < ImGui::CalcTextSize("Flatten").x + 12 ? 3 : 5;   // a narrow panel: two rows
  float w = (avail - (perRow - 1) * sp) / perRow;
  for (int i = 0; i < 5; i++) {
    if (i % perRow) ImGui::SameLine();
    bool on = E.brushKind == i;
    ImVec4 c = kKindCols[i];
    ImGui::PushStyleColor(ImGuiCol_Button, on ? c : ImVec4(c.x * 0.35f, c.y * 0.35f, c.z * 0.35f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(c.x * 0.7f, c.y * 0.7f, c.z * 0.7f, 1));
    if (ImGui::Button(kKinds[i], ImVec2(w, 34))) E.brushKind = i;
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s  (key %d)", kKindTips[i], i + 1);
  }
  const char* shapes[] = {"Sphere", "Cube", "Cylinder"};
  for (int i = 0; i < 3; i++) {
    if (i) ImGui::SameLine();
    if (ImGui::RadioButton(shapes[i], E.brushShape == i)) E.brushShape = i;
  }
  ImGui::SliderFloat("Size", &E.brushRadius, 0.25f, 40.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("[ ] or Ctrl+mouse wheel in the view; pad: d-pad up/down");
  ImGui::SliderFloat("Strength", &E.brushStrength, 0.05f, 1.0f);
  // materials as swatches (Add and Paint use it)
  ImGui::TextDisabled("Material: %s  (Alt+click the ground picks one)", materials()[E.brushMaterial].name.c_str());
  int n = materials().count();
  float sw = 26;
  int swRow = std::max(1, (int)(ImGui::GetContentRegionAvail().x / (sw + ImGui::GetStyle().ItemSpacing.x)));
  for (int i = 1; i < n; i++) {
    const Material& m = materials()[i];
    if ((i - 1) % swRow) ImGui::SameLine();
    ImGui::PushID(i);
    bool on = E.brushMaterial == i;
    if (on) ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2);
    if (ImGui::ColorButton("##m", ImVec4(m.color.r, m.color.g, m.color.b, 1), ImGuiColorEditFlags_NoTooltip | (on ? 0 : ImGuiColorEditFlags_NoBorder), ImVec2(sw, sw)))
      E.brushMaterial = i;
    if (on) ImGui::PopStyleVar();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s", m.name.c_str(), m.ore ? " (ore)" : "");
    ImGui::PopID();
  }
  ImGui::TextWrapped("Left mouse in the view applies it; hold to keep going. 1-5 pick the brush. Pad: aim with the view's centre, RT applies, "
                     "LT the opposite, LB/RB brush, d-pad size and material.");
}

void brushHotkeys() {   // the view is hovered, the terrain tool is on
  ImGuiIO& io = ImGui::GetIO();
  Input& in = engine().input;
  if (io.WantTextInput) return;
  for (int i = 0; i < 5; i++)
    if (in.pressed(SDL_SCANCODE_1 + i) && !io.KeyCtrl) E.brushKind = i;
  if (in.pressed(SDL_SCANCODE_RIGHTBRACKET)) E.brushRadius = std::min(40.0f, E.brushRadius * 1.2f);
  if (in.pressed(SDL_SCANCODE_LEFTBRACKET)) E.brushRadius = std::max(0.25f, E.brushRadius / 1.2f);
  if (io.KeyCtrl && in.wheel != 0) E.brushRadius = std::clamp(E.brushRadius * std::pow(1.15f, in.wheel), 0.25f, 40.0f);
}

// the gamepad brushes from the view's centre (the editor has no players: the pad touched last)
void padBrushFrame() {
  Engine& en = engine();
  Input& in = en.input;
  if (E.tool != Tool::Terrain || en.playing() || in.pads.empty()) return;
  int pi = in.sharedPad >= 0 && in.sharedPad < (int)in.pads.size() ? in.sharedPad : 0;
  Gamepad& p = in.pads[pi];
  if (p.pressed(PAD_RB)) E.brushKind = (E.brushKind + 1) % 5;
  if (p.pressed(PAD_LB)) E.brushKind = (E.brushKind + 4) % 5;
  if (p.pressed(PAD_UP)) E.brushRadius = std::min(40.0f, E.brushRadius * 1.25f);
  if (p.pressed(PAD_DOWN)) E.brushRadius = std::max(0.25f, E.brushRadius / 1.25f);
  int nm = materials().count();
  if (nm > 1 && p.pressed(PAD_RIGHT)) E.brushMaterial = E.brushMaterial % (nm - 1) + 1;
  if (nm > 1 && p.pressed(PAD_LEFT)) E.brushMaterial = (E.brushMaterial + nm - 3) % (nm - 1) + 1;
  if (p.pressed(PAD_Y)) E.brushShape = (E.brushShape + 1) % 3;
  bool rt = p.axis[PAD_RT] > 0.4f, lt = p.axis[PAD_LT] > 0.4f;
  static bool stroking = false;
  static double last = 0;
  static dvec3 flatPoint;
  static vec3 flatNormal;
  dvec3 o = en.editorCam.pos, d = en.editorCam.forward(), hit, n;
  u32 id = 0;
  if (!en.raycastWorld(o, d, 2000, hit, n, id)) {
    stroking = false;
    return;
  }
  Entity* te = en.scene.get(id);
  Terrain* t = te ? te->get<Terrain>() : nullptr;
  if (!t) return;
  static const vec4 cols[] = {vec4(1, 0.4f, 0.2f, 1), vec4(0.3f, 1, 0.4f, 1), vec4(0.3f, 0.7f, 1, 1), vec4(0.8f, 0.6f, 1, 1), vec4(1, 0.9f, 0.3f, 1)};
  if (in.lastWasPad) renderer().circle(hit, n, E.brushRadius, cols[E.brushKind]);   // (the mouse draws its own)
  if (!rt && !lt) {
    stroking = false;
    return;
  }
  WorldXf xf = en.scene.world(te);
  dvec3 local = xf.toLocal(hit);
  if (!stroking) {
    editorPushUndo("terrain brush (pad)");
    stroking = true;
    flatPoint = local;
    flatNormal = vec3(t->rt->upAt(local));
    last = 0;
  }
  if (en.time - last < 0.07) return;
  last = en.time;
  static const EditKind kinds[] = {EditKind::Dig, EditKind::Add, EditKind::Flatten, EditKind::Smooth, EditKind::Paint};
  int k = E.brushKind;
  if (lt && !rt) k = k == 0 ? 1 : k == 1 ? 0 : k;   // the opposite
  SdfEdit ed;
  ed.kind = kinds[k];
  ed.shape = (BrushShape)E.brushShape;
  ed.radius = E.brushRadius;
  ed.strength = E.brushStrength;
  ed.material = (u8)E.brushMaterial;
  ed.normal = k == 2 ? flatNormal : vec3(t->rt->upAt(local));
  ed.center = k == 2 ? local - dvec3(flatNormal) * glm::dot(local - flatPoint, dvec3(flatNormal)) : local;
  t->rt->edit(ed);
  p.rumble(0.1f, 0.2f, 50);
}

}  // namespace kosmos
