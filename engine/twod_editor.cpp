// twod_editor.cpp: the editor's 2D mode. The viewport camera goes orthographic looking down -Z; the middle or right
// mouse button pans, the wheel zooms at the mouse, WASD/arrows pan. Tools (viewport menu, Tile Palette panel, keys):
//   V select / drag sprites and other 2D entities (Ctrl snaps to the pixel grid, or to cells for tilemaps)
//   B paint tiles (Ctrl+paint erases), E erase, G flood fill, I pick (eyedropper)
// Panels: "Tile Palette" (tilemap, brush, tools) and "Tileset" (atlas with grid, tile list: name, solid, autotile
// frames, light, friction; save; new tileset from a PNG). editor.cpp calls editor2DCamera / editor2DTools /
// editor2DMenu only while the viewport is in 2D mode.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <stb_image.h>

#include <algorithm>

#include "app.h"
#include "editor_internal.h"
#include "twod.h"

namespace kosmos {

namespace {

enum class Tool2D : int { Select, Paint, Erase, Fill, Pick };
const char* kTool2DNames[] = {"Select", "Paint", "Erase", "Fill", "Pick"};

struct Ed2D {
  bool on = false;
  bool checkedStart = false;
  Tool2D tool = Tool2D::Select;
  u16 brush = 1;
  u32 tilemap = 0;
  vec2 vpMin{0}, vpSize{1};
  bool hovered = false;
  bool dragging = false, dragMoved = false;
  dvec2 dragOffset{0};
  vec2 dragStartMouse{0};
  bool painting = false;
  ivec2 lastCell{0};
  bool panning = false;
  int ptDrag = -1;                  // a polygon point being dragged (Collider2D / LightOccluder2D outline)
  bool ptMoved = false;
  bool grid = true, colliders = true;
  float height = 16;
  // tileset panel
  int selTile = -1;
  int variant = 0;
  std::string openPath;
  std::string newPng = "assets/tiles.png";
  int newTileSize = 16;
};
Ed2D& D() {
  static Ed2D d;
  return d;
}

dvec2 mouseWorld(const Camera& c) {
  Ed2D& d = D();
  ImVec2 m = ImGui::GetMousePos();
  vec2 uv = (vec2(m.x, m.y) - d.vpMin) / glm::max(d.vpSize, vec2(1));
  double h = c.orthoHeight, w = h * d.vpSize.x / std::max(1.0f, d.vpSize.y);
  return dvec2(c.pos.x + (uv.x - 0.5) * w, c.pos.y - (uv.y - 0.5) * h);
}

Tilemap* activeTilemap() {
  Scene& sc = engine().scene;
  Ed2D& d = D();
  if (Entity* e = sc.get(editorSelection()); e && e->get<Tilemap>()) {
    d.tilemap = e->id;
    return e->get<Tilemap>();
  }
  if (Entity* e = sc.get(d.tilemap); e && e->get<Tilemap>()) return e->get<Tilemap>();
  Tilemap* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (Tilemap* t = e->get<Tilemap>(); t && (!best || (t->collision && !best->collision) || (t->collision == best->collision && id < best->entity->id))) best = t;
  if (best) d.tilemap = best->entity->id;
  return best;
}

// the first time a panel shows and the layout has no place for it, dock it with a neighbour (Tools, Assets)
void dockOnce(const char* self, const char* with) {
  static std::unordered_map<std::string, bool> done;
  if (done[self]) return;
  done[self] = true;
  ImGuiWindow* me = ImGui::GetCurrentWindow();
  ImGuiWindow* t = ImGui::FindWindowByName(with);
  if (me && !me->DockId && t && t->DockId) ImGui::DockBuilderDockWindow(self, t->DockId);
}

void persist() {
  Ed2D& d = D();
  settings()["editor2D:" + paths::projectName()] = d.on;
  settings()["editor2DHeight:" + paths::projectName()] = d.height;
}

// sort rank of a sprite for picking (the one drawn last wins)
struct Rank {
  int layer, order;
  float y, z;
  u32 id;
  bool operator<(const Rank& o) const {
    if (layer != o.layer) return layer < o.layer;
    if (order != o.order) return order < o.order;
    if (y != o.y) return y < o.y;
    if (z != o.z) return z < o.z;
    return id < o.id;
  }
};

u32 pick(dvec2 m) {
  Scene& sc = engine().scene;
  u32 best = 0;
  Rank br{INT32_MIN, INT32_MIN, 0, 0, 0};
  bool found = false;
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (Sprite* s = e->get<Sprite>()) {
      dvec3 c;
      vec3 ax, ay;
      if (s->parallax == 1.0f && spriteQuad(sc, *e, *s, c, ax, ay)) {
        dvec2 d = m - dvec2(c);
        double u = glm::dot(d, dvec2(ax)) / std::max(1e-9, (double)glm::dot(vec2(ax), vec2(ax)));
        double v = glm::dot(d, dvec2(ay)) / std::max(1e-9, (double)glm::dot(vec2(ay), vec2(ay)));
        if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
          WorldXf xf = sc.world(e.get());
          Rank r{s->layer, s->order, s->ySort ? -(float)xf.pos.y : 0.f, (float)xf.pos.z, id};
          if (!found || br < r) br = r, best = id, found = true;
        }
      }
    }
  }
  if (found) return best;
  // lights, cameras, bodies: near their origin
  double bestD = 0.5;
  for (auto& [id, e] : sc.entities()) {
    if (!e->get<Light2D>() && !e->get<Camera2D>() && !e->get<Collider2D>() && !e->get<Body2D>()) continue;
    double dd = glm::distance(dvec2(sc.world(e.get()).pos), m);
    if (dd < bestD) bestD = dd, best = id;
  }
  if (best) return best;
  // a tilemap with a tile under the mouse
  for (auto& [id, e] : sc.entities())
    if (Tilemap* t = e->get<Tilemap>(); t && e->enabled) {
      ivec2 c = t->cellAt(sc, dvec3(m, 0));
      if (t->get(c.x, c.y)) return id;
    }
  return 0;
}

void drawCollider(const Scene& sc, const Entity& e, const Collider2D& c, vec4 col) {
  WorldXf xf = sc.world(&e);
  double a = std::atan2(2.0 * (xf.rot.w * xf.rot.z + xf.rot.x * xf.rot.y), 1.0 - 2.0 * (xf.rot.y * xf.rot.y + xf.rot.z * xf.rot.z));
  dvec3 ctr = xf.toWorld(dvec3(c.offset));
  vec2 k = glm::abs(vec2(e.scale.x, e.scale.y));
  auto circle = [&](dvec3 p, double r) {
    for (int i = 0; i < 20; i++) {
      double t0 = TAU * i / 20, t1 = TAU * (i + 1) / 20;
      line2D(p + dvec3(std::cos(t0) * r, std::sin(t0) * r, 0), p + dvec3(std::cos(t1) * r, std::sin(t1) * r, 0), col);
    }
  };
  if (c.shape == Shape2D::Polygon) {   // the outline, and the convex parts physics will use (faint)
    std::vector<dvec2> o = colliderOutline(sc, e, c);
    for (size_t i = 0; i < o.size(); i++) line2D(dvec3(o[i], 0), dvec3(o[(i + 1) % o.size()], 0), col);
    if (o.size() >= 3 && !polygonSimple(std::vector<vec2>(c.points.begin(), c.points.end())))
      for (size_t i = 0; i < o.size(); i++) line2D(dvec3(o[i], 0), dvec3(o[(i + 1) % o.size()], 0), vec4(1, 0.3f, 0.2f, 1));   // crossing edges: red
    std::vector<vec2> loc;
    for (auto& p : o) loc.push_back(vec2(p - o[0]));
    auto parts = convexParts(loc);
    if (parts.size() > 1)
      for (auto& part : parts)
        for (size_t i = 0; i < part.size(); i++)
          line2D(dvec3(o[0] + dvec2(part[i]), 0), dvec3(o[0] + dvec2(part[(i + 1) % part.size()]), 0), col * vec4(1, 1, 1, 0.3f));
  } else if (c.shape == Shape2D::Box) rect2D(ctr, vec2(c.size) * k, a, col);
  else if (c.shape == Shape2D::Circle) circle(ctr, c.size.x * k.x);
  else {
    dvec3 up = xf.rot * dvec3(0, c.size.y * k.y, 0), side = xf.rot * dvec3(c.size.x * k.x, 0, 0);
    circle(ctr + up, c.size.x * k.x);
    circle(ctr - up, c.size.x * k.x);
    line2D(ctr + up + side, ctr - up + side, col);
    line2D(ctr + up - side, ctr - up - side, col);
  }
}

void overlays(const Camera& cam) {
  Ed2D& d = D();
  Scene& sc = engine().scene;
  double h = cam.orthoHeight, w = h * d.vpSize.x / std::max(1.0f, d.vpSize.y);
  // grid (cells of the active tilemap, else metres), faint, only when cells are big enough to see
  if (d.grid) {
    Tilemap* tm = activeTilemap();
    double cs = tm ? tm->cellSize : 1.0;
    dvec3 o = tm ? sc.world(tm->entity).pos : dvec3(0);
    if (h / cs < 90) {
      double x0 = std::floor((cam.pos.x - w * 0.5 - o.x) / cs) * cs + o.x, y0 = std::floor((cam.pos.y - h * 0.5 - o.y) / cs) * cs + o.y;
      vec4 c(1, 1, 1, 0.07f);
      for (double x = x0; x < cam.pos.x + w * 0.5; x += cs) line2D(dvec3(x, cam.pos.y - h, 0), dvec3(x, cam.pos.y + h, 0), c);
      for (double y = y0; y < cam.pos.y + h * 0.5; y += cs) line2D(dvec3(cam.pos.x - w, y, 0), dvec3(cam.pos.x + w, y, 0), c);
    }
    line2D(dvec3(cam.pos.x - w, 0, 0), dvec3(cam.pos.x + w, 0, 0), vec4(0.9f, 0.3f, 0.3f, 0.35f));   // the axes
    line2D(dvec3(0, cam.pos.y - h, 0), dvec3(0, cam.pos.y + h, 0), vec4(0.3f, 0.9f, 0.3f, 0.35f));
  }
  if (d.colliders)
    for (auto& [id, e] : sc.entities()) {
      if (Collider2D* c = e->get<Collider2D>(); c && e->enabled) {
        drawCollider(sc, *e, *c, c->sensor ? vec4(0.3f, 0.8f, 1, 0.6f) : c->oneWay ? vec4(1, 0.85f, 0.3f, 0.7f) : vec4(0.4f, 1, 0.5f, 0.6f));
        if (c->oneWay) {   // its top: a small arrow up from the middle
          WorldXf w = sc.world(e.get());
          dvec3 m = w.toWorld(dvec3(c->offset)), up = w.rot * dvec3(0, 0.4, 0), sd = w.rot * dvec3(0.12, 0, 0);
          line2D(m, m + up, vec4(1, 0.85f, 0.3f, 0.9f));
          line2D(m + up, m + up * 0.6 + sd, vec4(1, 0.85f, 0.3f, 0.9f));
          line2D(m + up, m + up * 0.6 - sd, vec4(1, 0.85f, 0.3f, 0.9f));
        }
      }
      if (LightOccluder2D* o = e->get<LightOccluder2D>(); o && e->enabled && !o->useCollider) {   // its own outline: dark violet
        bool closed = true;
        std::vector<dvec2> p = occluderOutline(sc, *e, *o, closed);
        for (size_t i = 0; i + (closed ? 0 : 1) < p.size() && p.size() > 1; i++) line2D(dvec3(p[i], 0), dvec3(p[(i + 1) % p.size()], 0), vec4(0.7f, 0.45f, 1, 0.8f));
      }
    }
  // the selection
  Entity* e = sc.get(editorSelection());
  if (!e) return;
  WorldXf xf = sc.world(e);
  vec4 sel(1, 0.7f, 0.2f, 1);
  bool drew = false;
  if (Sprite* s = e->get<Sprite>()) {
    dvec3 c;
    vec3 ax, ay;
    if (spriteQuad(sc, *e, *s, c, ax, ay)) {
      dvec3 p[4] = {c, c + dvec3(ax), c + dvec3(ax + ay), c + dvec3(ay)};
      for (int i = 0; i < 4; i++) line2D(p[i], p[(i + 1) % 4], sel);
      drew = true;
    }
  }
  if (Tilemap* t = e->get<Tilemap>()) {
    ivec2 mn, mx;
    if (t->bounds(mn, mx)) {
      dvec3 a = t->cellCenter(sc, mn) - dvec3(t->cellSize * 0.5), b = t->cellCenter(sc, mx) + dvec3(t->cellSize * 0.5);
      rect2D((a + b) * 0.5, vec2(b - a) * 0.5f, 0, sel * vec4(1, 1, 1, 0.6f));
      drew = true;
    }
  }
  if (Light2D* l = e->get<Light2D>(); l && l->type == Light2DType::Point) {
    for (int i = 0; i < 32; i++) {
      double t0 = TAU * i / 32, t1 = TAU * (i + 1) / 32;
      line2D(xf.pos + dvec3(std::cos(t0), std::sin(t0), 0) * (double)l->radius, xf.pos + dvec3(std::cos(t1), std::sin(t1), 0) * (double)l->radius, vec4(l->color, 0.8f));
    }
  }
  if (Camera2D* c = e->get<Camera2D>()) {
    float ch = c->size / std::max(c->zoom, 0.01f);
    rect2D(xf.pos, vec2(ch * 16.f / 9.f * 0.5f, ch * 0.5f), 0, vec4(0.6f, 0.8f, 1, 0.8f));
    if (c->limits) rect2D(dvec3((c->minX + c->maxX) * 0.5, (c->minY + c->maxY) * 0.5, 0), vec2(c->maxX - c->minX, c->maxY - c->minY) * 0.5f, 0, vec4(0.6f, 0.8f, 1, 0.35f));
  }
  if (!drew) {
    line2D(xf.pos - dvec3(0.3, 0, 0), xf.pos + dvec3(0.3, 0, 0), sel);
    line2D(xf.pos - dvec3(0, 0.3, 0), xf.pos + dvec3(0, 0.3, 0), sel);
  }
}

void paintLine(Tilemap& tm, ivec2 a, ivec2 b, u16 id) {   // Bresenham: a fast stroke leaves no gaps
  ivec2 dlt = glm::abs(b - a), s(a.x < b.x ? 1 : -1, a.y < b.y ? 1 : -1);
  int err = dlt.x - dlt.y;
  for (int guard = 0; guard < 4096; guard++) {
    tm.set(a.x, a.y, id);
    if (a == b) break;
    int e2 = 2 * err;
    if (e2 > -dlt.y) err -= dlt.y, a.x += s.x;
    if (e2 < dlt.x) err += dlt.x, a.y += s.y;
  }
}

// a texture for ImGui (sRGB views would show too dark in the UI): the same file loaded as plain RGBA8
u32 uiTexture(const std::string& path) {
  if (path.empty()) return 0;
  TextureRef t = assets().texture(path, false);
  return t && t->state.load() == AssetState::Ready ? t->id : 0;
}

void tileIcon(const Tileset& ts, const TileDef& td, float size, bool selected) {
  u32 tex = uiTexture(ts.image);
  int frame = td.autotile != Autotile::None && !td.frames.empty() ? td.frames[0] : td.frame;
  if (!tex || !ts.tex) {
    ImGui::Button(td.name.c_str(), ImVec2(size, size));
    return;
  }
  vec2 tsz = vec2(ts.tex->size);
  int cols = std::max(1, (int)tsz.x / ts.tileSize.x);
  vec2 a = vec2(frame % cols, frame / cols) * vec2(ts.tileSize) / tsz, b = a + vec2(ts.tileSize) / tsz;
  ImGui::PushStyleColor(ImGuiCol_Button, selected ? ImVec4(0.3f, 0.6f, 0.95f, 1) : ImVec4(0.17f, 0.2f, 0.26f, 1));
  ImGui::ImageButton(("##t" + std::to_string(td.id)).c_str(), (ImTextureID)(intptr_t)tex, ImVec2(size, size), ImVec2(a.x, a.y), ImVec2(b.x, b.y));
  ImGui::PopStyleColor();
}

void panelPalette() {
  dockOnce("Tile Palette", "Tools");
  Ed2D& d = D();
  Scene& sc = engine().scene;
  if (!d.on) {
    ImGui::TextDisabled("The viewport is in 3D.");
    if (ImGui::Button("Switch the viewport to 2D")) setEditor2DMode(true);
    return;
  }
  for (int i = 0; i < 5; i++) {
    if (i) ImGui::SameLine();
    bool on = (int)d.tool == i;
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.3f, 0.6f, 0.95f, 1));
    if (ImGui::Button(kTool2DNames[i])) d.tool = (Tool2D)i;
    if (on) ImGui::PopStyleColor();
  }
  ImGui::TextDisabled("V select  B paint (Ctrl: erase)  E erase  G fill  I pick  |  pan: middle/right drag, zoom: wheel");
  Tilemap* tm = activeTilemap();
  std::string label = tm ? tm->entity->name + " (" + std::to_string(tm->tileCount()) + " tiles)" : "(no tilemap)";
  if (ImGui::BeginCombo("Tilemap", label.c_str())) {
    for (auto& [id, e] : sc.entities())
      if (e->get<Tilemap>() && ImGui::Selectable((e->name + "##" + std::to_string(id)).c_str(), tm && tm->entity->id == id)) {
        d.tilemap = id;
        editorSelection() = id;
      }
    ImGui::EndCombo();
  }
  if (ImGui::Button("New tilemap")) {
    editorPushUndo("new tilemap");
    Entity* e = sc.create("Tilemap");
    Tilemap* t = sc.add<Tilemap>(e);
    t->tileset = tm ? tm->tileset : std::string();
    t->resolve();
    editorSelection() = d.tilemap = e->id;
    tm = t;
  }
  if (tm) {
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
      editorPushUndo("clear tilemap");
      tm->clearAll();
    }
  }
  ImGui::Checkbox("Grid", &d.grid);
  ImGui::SameLine();
  ImGui::Checkbox("Colliders", &d.colliders);
  ImGui::SameLine();
  bool dbg = physics2d::debugDrawing();
  if (ImGui::Checkbox("Physics debug (play)", &dbg)) physics2d::debugDraw(dbg);
  if (ImGui::CollapsingHeader("2D stats")) {
    const Render2DStats& r = render2DStats();
    const Physics2DStats& p = physics2d::stats();
    ImGui::Text("sprites %d (drawn %d)  tiles drawn %d  chunks %d/%d", r.sprites, r.spritesDrawn, r.tilesDrawn, r.chunksDrawn, r.chunks);
    ImGui::Text("batches %d  lights %d (shadows %d, %d occluder edges)  CPU %.2f ms  GPU %.3f ms", r.batches, r.lights, r.shadowLights, r.occluderEdges, r.cpuMs, r.gpuMs);
    ImGui::Text("bodies %d (awake %d)  shapes %d  tile shapes %d  joints %d  step %.2f ms", p.bodies, p.awake, p.shapes, p.tileShapes, p.joints, p.stepMs);
  }
  if (!tm || !tm->ts) {
    ImGui::TextDisabled("Select a Tilemap with a tileset (Inspector: Tilemap.tileset).");
    return;
  }
  ImGui::Separator();
  const Tileset& ts = *tm->ts;
  const TileDef* cur = ts.tile(d.brush);
  ImGui::Text("Brush: %s (id %d)", cur ? cur->name.c_str() : "-", d.brush);
  float avail = ImGui::GetContentRegionAvail().x, size = 40;
  int perRow = std::max(1, (int)(avail / (size + 14)));
  int i = 0;
  for (auto& td : ts.tiles) {
    if (i++ % perRow) ImGui::SameLine();
    tileIcon(ts, td, size, td.id == d.brush);
    if (ImGui::IsItemClicked()) {
      d.brush = td.id;
      if (d.tool == Tool2D::Select || d.tool == Tool2D::Erase || d.tool == Tool2D::Pick) d.tool = Tool2D::Paint;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s (id %d)%s%s%s", td.name.c_str(), td.id, td.solid ? "\nsolid" : "", td.autotile == Autotile::Cardinal ? "\nautotile: 16" : td.autotile == Autotile::Blob ? "\nautotile: 47" : "",
                        td.light.r + td.light.g + td.light.b > 0 ? "\nglows" : "");
  }
}

void panelTileset() {
  dockOnce("Tileset", "Assets");
  Ed2D& d = D();
  Tilemap* tm = activeTilemap();
  if (d.openPath.empty() && tm) d.openPath = tm->tileset;
  ImGui::SetNextItemWidth(-90);
  ImGui::InputText("##tsPath", &d.openPath);
  ImGui::SameLine();
  if (ImGui::Button("Use map's") && tm) d.openPath = tm->tileset;
  TilesetRef tsr = d.openPath.empty() ? nullptr : tileset(d.openPath);
  if (ImGui::CollapsingHeader("New tileset from a PNG")) {
    ImGui::InputText("PNG", &d.newPng);
    ImGui::InputInt("Tile size (px)", &d.newTileSize);
    if (ImGui::Button("Create JSON (a tile per non-empty cell)")) {
      int w, h, c;
      std::string file = resolve2DPath(d.newPng);
      if (u8* px = stbi_load(file.c_str(), &w, &h, &c, 4)) {
        int ts = std::max(1, d.newTileSize), cols = w / ts, rows = h / ts;
        json tiles = json::array();
        int id = 1;
        for (int r = 0; r < rows; r++)
          for (int q = 0; q < cols; q++) {
            bool any = false;
            for (int y = 0; y < ts && !any; y++)
              for (int x = 0; x < ts && !any; x++) any = px[((r * ts + y) * w + q * ts + x) * 4 + 3] > 8;
            if (any) tiles.push_back({{"id", id++}, {"name", strf("tile %d", r * cols + q)}, {"frame", r * cols + q}, {"solid", true}});
          }
        stbi_image_free(px);
        std::string img = d.newPng.substr(d.newPng.find_last_of('/') + 1);
        std::string out = d.newPng.substr(0, d.newPng.rfind('.')) + ".tileset.json";
        saveJson(resolve2DPath(out).empty() ? out : (paths::project().empty() ? paths::root() : paths::project()) + "/" + out,
                 json{{"format", "kosmos.tileset/1"}, {"image", img}, {"tileSize", {ts, ts}}, {"tiles", tiles}});
        d.openPath = out;
        KLOG("tileset %s: %d tiles", out.c_str(), id - 1);
      } else KERR("cannot read %s", file.c_str());
    }
  }
  if (!tsr) {
    ImGui::TextDisabled("Open a tileset JSON (path relative to the project).");
    return;
  }
  Tileset& ts = *tsr;
  ImGui::Text("%s  |  %dx%d px tiles  |  %d tiles", ts.image.substr(ts.image.find_last_of('/') + 1).c_str(), ts.tileSize.x, ts.tileSize.y, (int)ts.tiles.size());
  bool changed = false;
  // the atlas: click a cell to give it to the selected tile (an autotile's selected variant)
  if (u32 tex = uiTexture(ts.image); tex && ts.tex && ts.tex->state.load() == AssetState::Ready) {
    vec2 tsz = vec2(ts.tex->size);
    float scale = std::max(1.0f, std::floor(std::min(ImGui::GetContentRegionAvail().x, 512.0f) / tsz.x));
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image((ImTextureID)(intptr_t)tex, ImVec2(tsz.x * scale, tsz.y * scale));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    int cols = std::max(1, (int)tsz.x / ts.tileSize.x), rows = std::max(1, (int)tsz.y / ts.tileSize.y);
    for (int x = 0; x <= cols; x++) dl->AddLine(ImVec2(p0.x + x * ts.tileSize.x * scale, p0.y), ImVec2(p0.x + x * ts.tileSize.x * scale, p0.y + tsz.y * scale), IM_COL32(255, 255, 255, 40));
    for (int y = 0; y <= rows; y++) dl->AddLine(ImVec2(p0.x, p0.y + y * ts.tileSize.y * scale), ImVec2(p0.x + tsz.x * scale, p0.y + y * ts.tileSize.y * scale), IM_COL32(255, 255, 255, 40));
    auto cellRect = [&](int f, ImU32 col) {
      ImVec2 a(p0.x + (f % cols) * ts.tileSize.x * scale, p0.y + (f / cols) * ts.tileSize.y * scale);
      dl->AddRect(a, ImVec2(a.x + ts.tileSize.x * scale, a.y + ts.tileSize.y * scale), col, 0, 0, 2);
    };
    TileDef* sel = d.selTile >= 0 && d.selTile < (int)ts.tiles.size() ? &ts.tiles[d.selTile] : nullptr;
    if (sel) {
      if (sel->autotile == Autotile::None) cellRect(sel->frame, IM_COL32(255, 180, 50, 255));
      else
        for (size_t k = 0; k < sel->frames.size(); k++) cellRect(sel->frames[k], (int)k == d.variant ? IM_COL32(255, 180, 50, 255) : IM_COL32(255, 180, 50, 90));
    }
    if (ImGui::IsItemHovered()) {
      ImVec2 m = ImGui::GetMousePos();
      int cx = (int)((m.x - p0.x) / (ts.tileSize.x * scale)), cy = (int)((m.y - p0.y) / (ts.tileSize.y * scale));
      int f = cy * cols + cx;
      ImGui::SetTooltip("cell %d", f);
      if (ImGui::IsMouseClicked(0) && sel) {
        if (sel->autotile == Autotile::None) sel->frame = f;
        else if (d.variant < (int)sel->frames.size()) sel->frames[d.variant] = f, d.variant = std::min(d.variant + 1, (int)sel->frames.size() - 1);
        changed = true;
      }
    }
  }
  // the tiles
  if (ImGui::BeginTable("tiles", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, 160))) {
    ImGui::TableSetupColumn("id", ImGuiTableColumnFlags_WidthFixed, 30);
    ImGui::TableSetupColumn("name");
    ImGui::TableSetupColumn("solid", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("auto", ImGuiTableColumnFlags_WidthFixed, 50);
    for (int i = 0; i < (int)ts.tiles.size(); i++) {
      TileDef& td = ts.tiles[i];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable((std::to_string(td.id) + "##sel").c_str(), d.selTile == i, ImGuiSelectableFlags_SpanAllColumns)) d.selTile = i, d.variant = 0;
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(td.name.c_str());
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(td.solid ? "yes" : "");
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(td.autotile == Autotile::Cardinal ? "16" : td.autotile == Autotile::Blob ? "47" : "");
    }
    ImGui::EndTable();
  }
  if (ImGui::Button("Add tile")) {
    TileDef td;
    u16 id = 1;
    for (auto& t : ts.tiles) id = std::max<u16>(id, t.id + 1);
    td.id = id;
    td.name = strf("tile %d", id);
    ts.tiles.push_back(td);
    d.selTile = (int)ts.tiles.size() - 1;
    changed = true;
  }
  ImGui::SameLine();
  if (ImGui::Button("Save tileset")) ts.save();
  if (d.selTile >= 0 && d.selTile < (int)ts.tiles.size()) {
    TileDef& td = ts.tiles[d.selTile];
    ImGui::Separator();
    changed |= ImGui::InputText("Name", &td.name);
    changed |= ImGui::Checkbox("Solid", &td.solid);
    ImGui::SameLine();
    changed |= ImGui::DragFloat("Friction", &td.friction, 0.01f, 0, 2);
    int at = (int)td.autotile;
    const char* modes[] = {"None", "Cardinal (16: N E S W)", "Blob (47: 8 neighbours)"};
    if (ImGui::Combo("Autotile", &at, modes, 3)) {
      td.autotile = (Autotile)at;
      size_t want = td.autotile == Autotile::Cardinal ? 16 : td.autotile == Autotile::Blob ? 47 : 0;
      td.frames.resize(want, td.frame);
      d.variant = 0;
      changed = true;
    }
    if (td.autotile == Autotile::None) changed |= ImGui::InputInt("Frame (atlas cell)", &td.frame);
    else {
      ImGui::SliderInt("Variant", &d.variant, 0, (int)td.frames.size() - 1);
      ImGui::SameLine();
      ImGui::TextDisabled(td.autotile == Autotile::Cardinal ? "mask: 1 N, 2 E, 4 S, 8 W" : "blob index (blobOrder)");
      ImGui::TextDisabled("Click atlas cells to fill the variants in order.");
      bool cs = td.connectSolid;
      if (ImGui::Checkbox("Joins any solid tile", &cs)) td.connectSolid = cs, changed = true;
    }
    vec3 lc(td.light);
    if (ImGui::ColorEdit3("Light", &lc.x)) td.light = vec4(lc, td.light.a), changed = true;
    float lr = td.light.a;
    if (ImGui::DragFloat("Light radius (tiles)", &lr, 0.1f, 0, 32)) td.light.a = lr, changed = true;
  }
  if (changed) ts.index();   // redraw and rebuild colliders with the new definitions (save writes the file)
}

}  // namespace

// ---- the API editor.cpp calls ---------------------------------------------------------------------------------------
bool editor2DMode() { return D().on; }

void setEditor2DMode(bool on) {
  Ed2D& d = D();
  Camera& c = engine().editorCam;
  if (on && !c.ortho) {
    c.ortho = true;
    c.orthoHeight = d.height;
    c.rot = dquat(1, 0, 0, 0);
    c.pos.z = 20;
  } else if (!on && c.ortho) {
    d.height = c.orthoHeight;
    c.ortho = false;
    c.rot = dquat(1, 0, 0, 0);
    c.pos.z = c.orthoHeight * 0.9 / std::tan(c.fovY * 0.5);
  }
  d.on = on;
  if (on && engine().mode == Mode::Editor)   // the 2D tools' panel comes with the 2D view (subsystem panels start closed)
    if (bool* f = panelFlag("Tile Palette")) *f = true;
  persist();
}

void editor2DMenu() {
  Ed2D& d = D();
  ImGui::Separator();
  if (ImGui::MenuItem("2D", nullptr, d.on)) setEditor2DMode(!d.on);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("2D view: orthographic, pan (middle/right drag), zoom (wheel); 2D tools");
  if (!d.on || engine().playing()) return;
  for (int i = 0; i < 5; i++)
    if (ImGui::MenuItem(kTool2DNames[i], nullptr, (int)d.tool == i)) d.tool = (Tool2D)i;
}

void editor2DCamera(Camera& cam, double dt, bool hovered) {
  Ed2D& d = D();
  if (!cam.ortho) cam.ortho = true, cam.rot = dquat(1, 0, 0, 0), cam.orthoHeight = d.height;
  Input& in = engine().input;
  ImGuiIO& io = ImGui::GetIO();
  double pxToWorld = cam.orthoHeight / std::max(1.0f, d.vpSize.y);
  if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) d.panning = true;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) d.panning = false;
  if (d.panning) cam.pos += dvec3(-io.MouseDelta.x * pxToWorld, io.MouseDelta.y * pxToWorld, 0);
  if (hovered && io.MouseWheel != 0) {   // zoom about the point under the mouse
    dvec2 before = mouseWorld(cam);
    cam.orthoHeight = std::clamp(cam.orthoHeight * std::pow(0.85f, io.MouseWheel), 0.25f, 4000.0f);
    dvec2 after = mouseWorld(cam);
    cam.pos += dvec3(before - after, 0);
    d.height = cam.orthoHeight;
  }
  if (hovered && !io.WantTextInput && !in.down(SDL_SCANCODE_LCTRL)) {
    dvec2 mv(0);
    if (in.down(SDL_SCANCODE_W) || in.down(SDL_SCANCODE_UP)) mv.y += 1;
    if (in.down(SDL_SCANCODE_S) || in.down(SDL_SCANCODE_DOWN)) mv.y -= 1;
    if (in.down(SDL_SCANCODE_D) || in.down(SDL_SCANCODE_RIGHT)) mv.x += 1;
    if (in.down(SDL_SCANCODE_A) || in.down(SDL_SCANCODE_LEFT)) mv.x -= 1;
    double sp = cam.orthoHeight * (in.down(SDL_SCANCODE_LSHIFT) ? 2.0 : 0.8);
    cam.pos += dvec3(mv * sp * dt, 0);
  }
}

dvec2 editor2DMouseWorld() { return mouseWorld(engine().editorCam); }

bool pointTool(Scene& sc, dvec2 m, bool click, bool down, bool ctrl);   // below

void editor2DTools(vec2 vpMin, vec2 vpSize, bool hovered) {
  Ed2D& d = D();
  Engine& en = engine();
  Scene& sc = en.scene;
  Input& in = en.input;
  d.vpMin = vpMin, d.vpSize = vpSize, d.hovered = hovered;
  const Camera& cam = en.editorCam;
  overlays(cam);
  ImGuiIO& io = ImGui::GetIO();
  if (hovered && !io.WantTextInput) {
    if (in.pressed(SDL_SCANCODE_V)) d.tool = Tool2D::Select;
    if (in.pressed(SDL_SCANCODE_B)) d.tool = Tool2D::Paint;
    if (in.pressed(SDL_SCANCODE_E)) d.tool = Tool2D::Erase;
    if (in.pressed(SDL_SCANCODE_G)) d.tool = Tool2D::Fill;
    if (in.pressed(SDL_SCANCODE_I)) d.tool = Tool2D::Pick;
  }
  dvec2 m = mouseWorld(cam);
  bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left), click = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  bool ctrl = in.down(SDL_SCANCODE_LCTRL) || in.down(SDL_SCANCODE_RCTRL);
  if (d.tool == Tool2D::Select && pointTool(sc, m, click, down, ctrl)) return;   // a polygon's points
  if (d.tool == Tool2D::Select) {
    if (click) {
      u32 id = pick(m);
      editorSelection() = id;
      d.dragging = id != 0;
      d.dragMoved = false;
      d.dragStartMouse = vec2(ImGui::GetMousePos().x, ImGui::GetMousePos().y);
      if (Entity* e = sc.get(id)) d.dragOffset = dvec2(sc.world(e).pos) - m;
    }
    if (d.dragging && down) {
      Entity* e = sc.get(editorSelection());
      vec2 mp(ImGui::GetMousePos().x, ImGui::GetMousePos().y);
      if (e && (d.dragMoved || glm::distance(mp, d.dragStartMouse) > 3)) {
        if (!d.dragMoved) editorPushUndo("move (2D)");
        d.dragMoved = true;
        dvec2 want = m + d.dragOffset;
        if (ctrl) {   // snap: tilemaps to whole cells, sprites to their texel grid, the rest to 1/16 m
          double g = 1.0 / 16;
          if (Tilemap* t = e->get<Tilemap>()) g = t->cellSize;
          else if (Sprite* s = e->get<Sprite>()) g = 1.0 / std::max(1.0f, s->pixelsPerUnit);
          want = glm::round(want / g) * g;
        }
        WorldXf w = sc.world(e);
        WorldXf par = e->parent ? sc.world(e->parent) : WorldXf{};
        e->pos = par.toLocal(dvec3(want, w.pos.z));
      }
    }
    if (!down) d.dragging = false;
    return;
  }
  // tile tools
  Tilemap* tm = activeTilemap();
  if (!tm) return;
  ivec2 cell = tm->cellAt(sc, dvec3(m, 0));
  if (hovered) {
    vec4 col = d.tool == Tool2D::Erase ? vec4(1, 0.35f, 0.3f, 1) : d.tool == Tool2D::Fill ? vec4(0.4f, 0.8f, 1, 1) : d.tool == Tool2D::Pick ? vec4(1, 1, 0.4f, 1) : vec4(1);
    rect2D(tm->cellCenter(sc, cell), vec2(tm->cellSize * 0.5f), 0, col);
  }
  if (d.tool == Tool2D::Paint || d.tool == Tool2D::Erase) {
    u16 id = d.tool == Tool2D::Erase || (ctrl && d.tool == Tool2D::Paint) ? 0 : d.brush;   // Ctrl+paint erases too
    if (click) {
      editorPushUndo(id ? "paint tiles" : "erase tiles");
      d.painting = true;
      d.lastCell = cell;
      tm->set(cell.x, cell.y, id);
    } else if (d.painting && down && cell != d.lastCell) {
      paintLine(*tm, d.lastCell, cell, id);
      d.lastCell = cell;
    }
    if (!down) d.painting = false;
  } else if (d.tool == Tool2D::Fill && click) {
    editorPushUndo("fill tiles");
    int n = tm->fill(cell.x, cell.y, d.brush);
    KLOG("filled %d tiles", n);
  } else if (d.tool == Tool2D::Pick && click) {
    if (u16 id = tm->get(cell.x, cell.y)) {
      d.brush = id;
      d.tool = Tool2D::Paint;
    }
  }
}

// the selection's editable outline: a polygon Collider2D, or a LightOccluder2D with its own points. Drag a point to move
// it, click the + between two to add one there, Ctrl+click a point to remove it (3 stay). Returns true while it has the
// mouse (the Select tool does not pick or move then).
bool pointTool(Scene& sc, dvec2 m, bool click, bool down, bool ctrl) {
  Ed2D& d = D();
  Entity* e = sc.get(editorSelection());
  if (!e) return d.ptDrag = -1, false;
  Collider2D* c = e->get<Collider2D>();
  LightOccluder2D* oc = e->get<LightOccluder2D>();
  std::vector<vec2>* pts = nullptr;
  dvec2 off(0);
  if (c && c->shape == Shape2D::Polygon) pts = &c->points, off = dvec2(c->offset);
  else if (oc && !oc->useCollider) pts = &oc->points;
  if (!pts || pts->empty()) return d.ptDrag = -1, false;
  WorldXf xf = sc.world(e);
  dvec2 k(e->scale.x, e->scale.y);
  for (int i = 0; i < 2; i++)
    if (std::abs(k[i]) < 1e-6) k[i] = 1e-6;
  auto toW = [&](vec2 p) { return dvec2(xf.toWorld(dvec3(off + dvec2(p) * k, 0))); };
  auto toL = [&](dvec2 w) { return vec2((dvec2(xf.toLocal(dvec3(w, 0))) - off) / k); };
  double px = engine().editorCam.orthoHeight / std::max(1.0f, d.vpSize.y), hs = 4 * px, grab = 7 * px;
  int n = (int)pts->size();
  bool loop = !(oc && !oc->useCollider && !oc->closed && pts == &oc->points);
  int hitPt = -1, hitMid = -1;
  for (int i = 0; i < n; i++) {
    dvec2 w = toW((*pts)[i]);
    rect2D(dvec3(w, 0), vec2((float)hs), 0, i == d.ptDrag ? vec4(1, 0.8f, 0.2f, 1) : vec4(1, 1, 1, 0.9f));
    if (glm::distance(w, m) < grab && hitPt < 0) hitPt = i;
    if (i + 1 < n || loop) {
      dvec2 mid = (w + toW((*pts)[(i + 1) % n])) * 0.5;
      line2D(dvec3(mid - dvec2(hs * 0.7, 0), 0), dvec3(mid + dvec2(hs * 0.7, 0), 0), vec4(0.6f, 1, 0.6f, 0.8f));
      line2D(dvec3(mid - dvec2(0, hs * 0.7), 0), dvec3(mid + dvec2(0, hs * 0.7), 0), vec4(0.6f, 1, 0.6f, 0.8f));
      if (glm::distance(mid, m) < grab && hitMid < 0) hitMid = i;
    }
  }
  auto changed = [&] {
    if (c && pts == &c->points) c->onRemove(sc);   // (playing: the shape is made again)
  };
  if (click) {
    if (hitPt >= 0 && ctrl) {
      if (n > 3) {
        editorPushUndo("remove point");
        pts->erase(pts->begin() + hitPt);
        changed();
      }
      return true;
    }
    if (hitPt >= 0) {
      d.ptDrag = hitPt, d.ptMoved = false;
      return true;
    }
    if (hitMid >= 0) {
      editorPushUndo("add point");
      pts->insert(pts->begin() + hitMid + 1, toL(m));
      d.ptDrag = hitMid + 1, d.ptMoved = true;
      changed();
      return true;
    }
  }
  if (d.ptDrag >= 0 && d.ptDrag < (int)pts->size()) {
    if (!down) {
      d.ptDrag = -1;
      return false;
    }
    vec2 want = toL(m);
    if (ctrl) want = glm::round(want * 16.0f) / 16.0f;   // snap to 1/16
    if (want != (*pts)[d.ptDrag]) {
      if (!d.ptMoved) editorPushUndo("move point");
      d.ptMoved = true;
      (*pts)[d.ptDrag] = want;
      changed();
    }
    return true;
  }
  d.ptDrag = -1;
  return false;
}

// tests: a real mouse press at a world point of the 2D viewport, optionally dragged to a second point, as SDL events
// (so ImGui and the engine's input both see it, exactly like a person's click)
struct ClickScript {
  int step = -1;
  vec2 a{0}, b{0};
  u8 button = SDL_BUTTON_LEFT;
};
ClickScript& clickScript() {
  static ClickScript c;
  return c;
}
vec2 worldToWindow(dvec2 w) {
  Ed2D& d = D();
  const Camera& c = engine().editorCam;
  double h = c.orthoHeight, wd = h * d.vpSize.x / std::max(1.0f, d.vpSize.y);
  return d.vpMin + vec2((float)((w.x - c.pos.x) / wd + 0.5), (float)(0.5 - (w.y - c.pos.y) / h)) * d.vpSize;
}
void pumpClick() {
  ClickScript& cs = clickScript();
  if (cs.step < 0) return;
  SDL_Window* win = engine().window.sdl();
  u32 wid = win ? SDL_GetWindowID(win) : 0;
  const int DRAG = 8;
  auto motion = [&](vec2 p, bool held) {
    SDL_Event e{};
    e.type = SDL_MOUSEMOTION;
    e.motion.windowID = wid;
    e.motion.x = (int)p.x, e.motion.y = (int)p.y;
    e.motion.state = held ? SDL_BUTTON(cs.button) : 0;
    SDL_PushEvent(&e);
  };
  auto press = [&](vec2 p, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.windowID = wid;
    e.button.button = cs.button;
    e.button.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.button.clicks = 1;
    e.button.x = (int)p.x, e.button.y = (int)p.y;
    SDL_PushEvent(&e);
  };
  if (cs.step == 0) motion(cs.a, false);
  else if (cs.step == 1) press(cs.a, true);
  else if (cs.step < 2 + DRAG) motion(glm::mix(cs.a, cs.b, (cs.step - 1) / (float)DRAG), true);
  else if (cs.step == 2 + DRAG) press(cs.b, false);
  cs.step = cs.step >= 2 + DRAG ? -1 : cs.step + 1;
}

void registerTwoDEditor() {
  engine().addUpdateHook([](double) { pumpClick(); });
  registerCommand("editor2d.click", "editor2d.click wx wy [wx2 wy2] [left|middle|right]: press at a world point of the 2D viewport, drag, release (tests)", [](auto& a) {
    if (a.size() < 3 || !editor2DMode()) return json{{"error", "editor2d.click wx wy [wx2 wy2] [button] (2D mode on)"}};
    ClickScript& cs = clickScript();
    cs.a = worldToWindow(dvec2(std::stod(a[1]), std::stod(a[2])));
    cs.b = a.size() > 4 && a[3] != "left" && a[3] != "right" && a[3] != "middle" ? worldToWindow(dvec2(std::stod(a[3]), std::stod(a[4]))) : cs.a;
    std::string btn = a.back();
    cs.button = btn == "right" ? SDL_BUTTON_RIGHT : btn == "middle" ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT;
    cs.step = 0;
    return json{{"window", {cs.a.x, cs.a.y}}, {"to", {cs.b.x, cs.b.y}}, {"_deferFrames", 14}};
  });
  editorAddPanel("Tile Palette", panelPalette);
  editorAddPanel("Tileset", panelTileset);
  engine().addUpdateHook([](double) {   // first frame: a 2D project (or one left in 2D) opens in 2D
    Ed2D& d = D();
    if (d.checkedStart || engine().mode != Mode::Editor) return;
    d.checkedStart = true;
    std::string p = paths::projectName();
    d.height = settings().value("editor2DHeight:" + p, 16.0f);
    bool want = settings().contains("editor2D:" + p) ? settings()["editor2D:" + p].get<bool>() : engine().project.value("template", "") == "2d";
    if (want) setEditor2DMode(true);
  });
  registerCommand("twod.show", "twod.show palette|tileset: bring a 2D editor panel to the front", [](auto& a) {
    std::string w = a.size() > 1 && a[1] == "tileset" ? "Tileset" : "Tile Palette";
    if (bool* f = panelFlag(w)) *f = true;
    ImGui::SetWindowFocus(w.c_str());
    return json(w);
  });
  registerCommand("tile2d.tool", "tile2d.tool select|paint|erase|fill|pick [brush id]: the editor's 2D tool", [](auto& a) {
    Ed2D& d = D();
    if (a.size() > 1)
      for (int i = 0; i < 5; i++) {
        std::string n = kTool2DNames[i];
        std::transform(n.begin(), n.end(), n.begin(), ::tolower);
        if (n == a[1]) d.tool = (Tool2D)i;
      }
    if (a.size() > 2) d.brush = (u16)std::stoi(a[2]);
    return json{{"tool", kTool2DNames[(int)d.tool]}, {"brush", d.brush}};
  });
}

}  // namespace kosmos
