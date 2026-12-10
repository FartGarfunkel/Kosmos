// tool_behaviours.cpp: sandbox tools built into the engine, so a project lets its players dig and build with no code.
// Ported from the space game's multitool and builder (projects/kosmos/game/game.cpp).
//   "TerrainTool" shapes the terrain where its player looks: dig, add, flatten, smooth or paint.
//   "BuildTool" places and removes voxels on building grids. A click on bare ground starts a new grid there.
// Put one on any entity; the templates add a "Player Tools" entity. A tool acts for local player `local`, from that
// player's camera. With both tools, 1 and 2 (or the pad's LB/RB) switch between them.
// Controls:
//   use (left mouse / RT): apply
//   alt_use (right mouse / LT): the opposite (add / remove)
//   R or pad Y: the next mode
//   mouse wheel or d-pad up/down: the size
//   [ ] or d-pad left/right: the material
// A HUD shows the tool, mode, size and material.
#include <SDL.h>
#include <imgui.h>

#include <glm/gtx/quaternion.hpp>

#include <algorithm>

#include "app.h"

namespace kosmos {

namespace {
const char* kModes[] = {"Dig", "Add", "Flatten", "Smooth", "Paint"};
const EditKind kKinds[] = {EditKind::Dig, EditKind::Add, EditKind::Flatten, EditKind::Smooth, EditKind::Paint};
const float kVoxel[] = {0.025f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
const char* kVoxelNames[] = {"2.5 cm", "5 cm", "10 cm", "25 cm", "50 cm", "1 m"};
int g_slot[4] = {1, 1, 1, 1};        // the tool slot each local player has in hand
int g_count[4] = {0, 0, 0, 0};       // how many tools each player has (this frame)
u64 g_countFrame = ~0ull;

struct Ctl {                         // this frame's tool input of one local player
  bool use = false, usePressed = false, alt = false, altPressed = false, mode = false;
  int size = 0, mat = 0, slot = 0;
};
Ctl readCtl(int local) {
  Ctl c;
  Engine& en = engine();
  if (local >= (int)en.players.size() || en.paused) return c;
  LocalPlayer& lp = en.players[local];
  Input& in = en.input;
  Actions& A = actions();
  bool kbm = en.gameInput && lp.pad < 0;
  c.use = A.down("use", in, lp.pad, kbm);
  c.usePressed = A.pressed("use", in, lp.pad, kbm);
  c.alt = A.down("alt_use", in, lp.pad, kbm);
  c.altPressed = A.pressed("alt_use", in, lp.pad, kbm);
  if (A.pressed("next_tool", in, lp.pad, kbm)) c.slot = 1;
  if (A.pressed("prev_tool", in, lp.pad, kbm)) c.slot = -1;
  if (kbm) {
    c.mode = in.pressed(SDL_SCANCODE_R);
    c.size = in.wheel > 0 ? 1 : in.wheel < 0 ? -1 : 0;
    c.mat = in.pressed(SDL_SCANCODE_RIGHTBRACKET) ? 1 : in.pressed(SDL_SCANCODE_LEFTBRACKET) ? -1 : 0;
    if (in.pressed(SDL_SCANCODE_1)) c.slot = 100 + 1;
    if (in.pressed(SDL_SCANCODE_2)) c.slot = 100 + 2;
  }
  int pi = lp.pad >= 0 ? lp.pad : in.sharedPad;
  if (pi >= 0 && pi < (int)in.pads.size()) {
    Gamepad& p = in.pads[pi];
    c.mode |= p.pressed(PAD_Y);
    if (p.pressed(PAD_UP)) c.size = 1;
    if (p.pressed(PAD_DOWN)) c.size = -1;
    if (p.pressed(PAD_RIGHT)) c.mat = 1;
    if (p.pressed(PAD_LEFT)) c.mat = -1;
  }
  return c;
}
void rumble(int local, float lo, float hi, int ms) {
  Engine& en = engine();
  if (local >= (int)en.players.size()) return;
  int pi = en.players[local].pad >= 0 ? en.players[local].pad : en.input.sharedPad;
  if (pi >= 0 && pi < (int)en.input.pads.size()) en.input.pads[pi].rumble(lo, hi, ms);
}
void countTools(Scene& sc) {   // once a frame: tools per player, and the slot switch
  Engine& en = engine();
  if (g_countFrame == en.frame) return;
  g_countFrame = en.frame;
  for (int& n : g_count) n = 0;
  for (auto& [id, e] : sc.entities())
    if (Script* s = e->get<Script>(); s && (s->behaviour == "TerrainTool" || s->behaviour == "BuildTool"))
      g_count[std::clamp(s->props.value("local", 0), 0, 3)]++;
  for (int l = 0; l < 4 && l < (int)en.players.size(); l++) {
    if (g_count[l] < 2) continue;
    Ctl c = readCtl(l);
    if (c.slot >= 100) g_slot[l] = c.slot - 100;
    else if (c.slot) g_slot[l] = (g_slot[l] - 1 + c.slot + 2) % 2 + 1;
  }
}
bool active(Script& s) {
  int l = std::clamp(s.props.value("local", 0), 0, 3);
  return g_count[l] < 2 || s.props.value("slot", s.behaviour == "BuildTool" ? 2 : 1) == g_slot[l];
}
int material(const json& props, const char* key, const char* def) {
  std::string m = props.value(key, std::string(def));
  int i = materials().find(m);
  return i > 0 ? i : std::max(1, materials().find(def));
}
void cycleMaterial(Script& s, const char* key, int d) {
  int n = materials().count();
  if (n < 2) return;
  int i = (material(s.props, key, "soil") - 1 + d + (n - 1)) % (n - 1) + 1;
  s.props[key] = materials()[i].name;
}
// what player `local` looks at, within reach
bool aim(int local, double reach, dvec3& hit, dvec3& n, u32& id) {
  Engine& en = engine();
  if (local >= (int)en.players.size()) return false;
  Camera& cam = en.players[local].cam;
  u32 self = en.players[local].entity;
  return en.raycastWorld(cam.pos, cam.forward(), reach, hit, n, id, [self](u32 e) { return e == self; });
}

// ---- TerrainTool ----------------------------------------------------------------------------------------------------
void terrainUpdate(Scene& sc, Entity&, Script& s, double dt) {
  countTools(sc);
  if (dt <= 0 || !active(s)) return;
  int local = s.props.value("local", 0);
  Ctl c = readCtl(local);
  int mode = std::clamp(s.props.value("mode", 0), 0, 4);
  if (c.mode) s.props["mode"] = mode = (mode + 1) % 5;
  double r = std::clamp(s.props.value("radius", 1.5) * (c.size > 0 ? 1.15 : c.size < 0 ? 1 / 1.15 : 1.0), 0.25, 12.0);
  s.props["radius"] = r;
  if (c.mat) cycleMaterial(s, "material", c.mat);
  dvec3 hit, n;
  u32 id = 0;
  if (!aim(local, s.props.value("reach", 12.0), hit, n, id)) return;
  Entity* te = sc.get(id);
  Terrain* t = te ? te->get<Terrain>() : nullptr;
  if (!t) return;
  WorldXf xf = sc.world(te);
  dvec3 local3 = xf.toLocal(hit);
  static const vec4 cols[] = {vec4(1, 0.4f, 0.2f, 1), vec4(0.3f, 1, 0.4f, 1), vec4(0.3f, 0.7f, 1, 1), vec4(0.8f, 0.6f, 1, 1), vec4(1, 0.9f, 0.3f, 1)};
  renderer().circle(hit, n, r, cols[mode]);
  if (!c.use && !c.alt) {
    s.props.erase("flat");
    return;
  }
  double now = engine().time;
  if (now - s.props.value("last", 0.0) < s.props.value("rate", 0.07)) return;
  s.props["last"] = now;
  SdfEdit ed;
  ed.radius = (float)r;
  ed.strength = (float)s.props.value("strength", 1.0);
  ed.center = local3;
  ed.normal = vec3(t->rt->upAt(local3));
  ed.author = (u32)s.entity->id;
  int m = c.alt && mode == 0 ? 1 : c.alt && mode == 1 ? 0 : mode;   // the other button: the opposite (dig <-> add)
  ed.kind = kKinds[m];
  if (m == 1 || m == 4) ed.material = (u8)material(s.props, "material", "soil");
  if (m == 2) {   // flatten to where the stroke started
    if (!s.props.contains("flat")) s.props["flat"] = {local3.x, local3.y, local3.z};
    dvec3 fp(s.props["flat"][0].get<double>(), s.props["flat"][1].get<double>(), s.props["flat"][2].get<double>());
    dvec3 up = t->rt->upAt(fp);
    ed.normal = vec3(up);
    ed.center = local3 - up * glm::dot(local3 - fp, up);
    ed.strength = (float)std::min(1.0, s.props.value("strength", 1.0) * 0.6);
  }
  if (m == 1) ed.center = local3 + t->rt->upAt(local3) * (r * 0.3);
  t->rt->edit(ed);
  s.props["uses"] = s.props.value("uses", 0) + 1;
  rumble(local, 0.15f, 0.3f, 60);
}

// ---- BuildTool ------------------------------------------------------------------------------------------------------
void buildUpdate(Scene& sc, Entity&, Script& s, double dt) {
  countTools(sc);
  if (dt <= 0 || !active(s)) return;
  int local = s.props.value("local", 0);
  Ctl c = readCtl(local);
  int vi = std::clamp(s.props.value("voxel", 3), 0, 5);
  if (c.size) s.props["voxel"] = vi = std::clamp(vi + c.size, 0, 5);
  if (c.mat) cycleMaterial(s, "material", c.mat);
  if (c.mode) s.props["smooth"] = !s.props.value("smooth", false);
  dvec3 hit, n;
  u32 id = 0;
  if (!aim(local, s.props.value("reach", 10.0), hit, n, id)) return;
  Entity* he = sc.get(id);
  if (!he) return;
  renderer().circle(hit, n, kVoxel[vi] * 0.7, vec4(1, 0.8f, 0.2f, 1), 16);
  if (!c.usePressed && !c.altPressed) return;
  int mat = material(s.props, "material", "concrete");
  Engine& en = engine();
  WorldXf hx = sc.world(he);
  if (Grid* g = he->get<Grid>()) {
    ivec3 cell, before;
    Camera& cam = en.players[local].cam;
    if (g->grid.raycast(vec3(hx.toLocal(cam.pos)), vec3(glm::inverse(hx.rot) * cam.forward()), 12.0f, cell, before)) {
      if (c.altPressed) g->grid.set(cell, 0);
      else g->grid.set(before, (u8)mat);
      s.props["uses"] = s.props.value("uses", 0) + 1;
      rumble(local, 0.1f, 0.2f, 40);
    }
  } else if (Terrain* t = he->get<Terrain>(); t && c.usePressed) {   // a new grid on the ground, square to the player
    dvec3 l = hx.toLocal(hit), up = t->rt->upAt(l);
    Entity* ge = sc.create("Build", he->id);
    Grid* g = sc.add<Grid>(ge);
    g->voxelSize = kVoxel[vi];
    g->grid.voxel = g->voxelSize;
    g->style = s.props.value("smooth", false) ? 1 : 0;
    g->grid.style = (GridStyle)g->style;
    ge->pos = l - up * (double)(g->voxelSize * 0.5f);
    dvec3 f = glm::inverse(hx.rot) * en.players[local].cam.forward();
    f = f - up * glm::dot(f, up);
    if (glm::length(f) < 1e-3) f = glm::cross(up, dvec3(1, 0, 0));
    ge->rot = glm::quatLookAt(glm::normalize(f), up);
    g->grid.set({0, 0, 0}, (u8)mat);
    s.props["uses"] = s.props.value("uses", 0) + 1;
  }
}

// ---- the HUD: the tool in hand ----------------------------------------------------------------------------------------
void toolHud(LocalPlayer& lp, ivec4 r) {
  Engine& en = engine();
  if (!en.playing()) return;
  Script* tool = nullptr;
  for (auto& [id, e] : en.scene.entities())
    if (Script* s = e->get<Script>(); s && (s->behaviour == "TerrainTool" || s->behaviour == "BuildTool") && s->props.value("local", 0) == lp.index &&
                                      active(*s))
      tool = s;
  if (!tool || !tool->props.value("hud", true)) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImVec2 c(r.x + r.z * 0.5f, r.y + r.w * 0.5f);
  ImU32 white = IM_COL32(235, 240, 255, 220), dim = IM_COL32(18, 22, 30, 170), accent = IM_COL32(90, 170, 255, 255);
  dl->AddCircle(c, 4, white, 16, 2);
  std::string line;
  if (tool->behaviour == "TerrainTool") {
    int m = std::clamp(tool->props.value("mode", 0), 0, 4);
    line = strf("%s   size %.1f m", kModes[m], tool->props.value("radius", 1.5));
    if (m == 1 || m == 4) line += "   " + tool->props.value("material", std::string("soil"));
  } else {
    int v = std::clamp(tool->props.value("voxel", 3), 0, 5);
    line = strf("Build   %s %s   %s", kVoxelNames[v], tool->props.value("smooth", false) ? "smooth" : "cubes", tool->props.value("material", std::string("concrete")).c_str());
  }
  std::string hint = tool->behaviour == "TerrainTool" ? "LMB/RT use   RMB/LT opposite   R/Y mode   wheel/d-pad size   [ ]/d-pad material"
                                                      : "LMB/RT place   RMB/LT remove   R/Y cubes/smooth   wheel/d-pad size   [ ]/d-pad material";
  if (g_count[std::clamp(lp.index, 0, 3)] > 1) hint += "   1 2 / LB RB tools";
  ImVec2 ts = ImGui::CalcTextSize(line.c_str()), hs = ImGui::CalcTextSize(hint.c_str());
  float y = r.y + r.w - 70;
  dl->AddRectFilled(ImVec2(c.x - ts.x * 0.5f - 12, y - 4), ImVec2(c.x + ts.x * 0.5f + 12, y + ts.y + 4), dim, 6);
  dl->AddRect(ImVec2(c.x - ts.x * 0.5f - 12, y - 4), ImVec2(c.x + ts.x * 0.5f + 12, y + ts.y + 4), accent, 6);
  dl->AddText(ImVec2(c.x - ts.x * 0.5f, y), white, line.c_str());
  dl->AddText(ImVec2(c.x - hs.x * 0.5f, y + 28), IM_COL32(200, 210, 230, 170), hint.c_str());
}
}  // namespace

void registerToolBehaviours() {
  Behaviour t{"TerrainTool", "Player tool: dig, add, flatten, smooth or paint the terrain where the player looks (LMB/RT, RMB/LT the opposite, R/Y mode, "
                             "wheel/d-pad size, [ ]/d-pad material).",
              nullptr, nullptr, terrainUpdate};
  t.props = {propSpec("local", 0, "which local player uses it (0 = player 1)", 0, 3),
             propSpec("mode", 0, "0 dig, 1 add, 2 flatten, 3 smooth, 4 paint (R / pad Y cycles while playing)", 0, 4),
             propSpec("radius", 1.5, "brush size (m)", 0.25f, 12),
             propSpec("strength", 1.0, "how strong each stroke is", 0.05f, 1),
             propSpec("material", "soil", "what Add and Paint put down (a name from materials.json)"),
             propSpec("reach", 12.0, "how far away it works (m)", 2, 60),
             propSpec("rate", 0.07, "seconds between strokes while held", 0.02f, 0.5f),
             propSpec("slot", 1, "with several tools: the number key that picks it", 1, 2),
             propSpec("hud", true, "show the tool's line at the bottom of the screen")};
  registerBehaviour(t);
  Behaviour b{"BuildTool", "Player tool: place voxels on building grids (LMB/RT), remove them (RMB/LT); on bare ground it starts a new grid. "
                           "Wheel/d-pad: voxel size, [ ]/d-pad: material, R/Y: cubes or smooth.",
              nullptr, nullptr, buildUpdate};
  b.props = {propSpec("local", 0, "which local player uses it (0 = player 1)", 0, 3),
             propSpec("voxel", 3, "voxel size of new grids: 0 = 2.5 cm, 1 = 5 cm, 2 = 10 cm, 3 = 25 cm, 4 = 50 cm, 5 = 1 m", 0, 5),
             propSpec("material", "concrete", "a name from materials.json"),
             propSpec("smooth", false, "new grids are smooth instead of cubes"),
             propSpec("reach", 10.0, "how far away it works (m)", 2, 40),
             propSpec("slot", 2, "with several tools: the number key that picks it", 1, 2),
             propSpec("hud", true, "show the tool's line at the bottom of the screen")};
  registerBehaviour(b);
  engine().addHud(toolHud);
}

}  // namespace kosmos
