// voxel_tools.cpp: building grids in the world (see voxel_grid.h): ray casts and sphere edits in world space, the
// per-frame voxel hook (destruction splits, debris lifetime), test structures, the voxel.* commands and the Voxels
// editor panel.
#include <imgui.h>

#include <algorithm>

#include "app.h"
#include "net.h"
#include "render_impl.h"
#include "voxel_grid.h"

namespace kosmos {

// ---- world-space queries and edits ----------------------------------------------------------------------------------
static bool gridBoundsSphere(const Grid& g, vec3& c, float& r) {
  if (g.grid.count() == 0) return false;
  ivec3 mn, mx;
  g.grid.bounds(mn, mx);
  vec3 lo = vec3(mn) * g.grid.voxel, hi = vec3(mx + 1) * g.grid.voxel;
  c = (lo + hi) * 0.5f;
  r = glm::length(hi - lo) * 0.5f;
  return true;
}

bool voxelRaycast(const Scene& s, dvec3 o, dvec3 dir, double maxDist, VoxelHit& hit, u32 ignore) {
  double best = maxDist;
  bool any = false;
  dir = glm::normalize(dir);
  std::vector<u32> ids;
  for (auto& [id, e] : s.entities())
    if (e->enabled && id != ignore && e->get<Grid>()) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (u32 id : ids) {
    const Entity* e = s.get(id);
    const Grid* g = e->get<Grid>();
    vec3 c;
    float r;
    if (!gridBoundsSphere(*g, c, r)) continue;
    WorldXf xf = s.world(e);
    dvec3 lo = xf.toLocal(o), ld = glm::inverse(xf.rot) * dir;
    // bounding sphere first
    dvec3 oc = lo - dvec3(c);
    double b = glm::dot(oc, ld), cc = glm::dot(oc, oc) - double(r) * r, h = b * b - cc;
    if (h < 0 || -b - std::sqrt(h) > best) continue;
    ivec3 v, before;
    float d;
    if (!g->grid.raycast(vec3(lo), vec3(ld), (float)best, v, before, &d) || d >= best) continue;
    best = d;
    hit.entity = id;
    hit.voxel = v;
    hit.before = before;
    hit.dist = d;
    hit.pos = o + dir * (double)d;
    hit.normal = vec3(xf.rot * dvec3(glm::clamp(before - v, ivec3(-1), ivec3(1))));
    hit.material = g->grid.get(v);
    any = true;
  }
  return any;
}

int voxelSphere(Scene& s, dvec3 wc, float radius, u8 material) {
  int n = 0;
  for (auto& [id, e] : s.entities()) {
    Grid* g = e->get<Grid>();
    if (!g || !e->enabled) continue;
    WorldXf xf = s.world(e.get());
    vec3 lc = vec3(xf.toLocal(wc));
    if (material == 0) {
      vec3 c;
      float r;
      if (!gridBoundsSphere(*g, c, r) || glm::distance(lc, c) > r + radius) continue;
    }
    u64 rev = g->grid.revision();
    g->grid.fillSphere(lc / g->grid.voxel, radius / g->grid.voxel, material);
    n += g->grid.revision() != rev;
  }
  return n;
}

int voxelExplode(Scene& s, dvec3 wc, float radius, float blast) {
  // grids it touches remember it: the pieces their next split cuts loose fly away from it
  for (auto& [id, e] : s.entities())
    if (Grid* g = e->get<Grid>(); g && g->rt) {
      vec3 c;
      float r;
      if (!gridBoundsSphere(*g, c, r) || glm::distance(vec3(s.world(e.get()).toLocal(wc)), c) > r + radius) continue;
      g->rt->blastCenter = wc;
      g->rt->blast = blast;
    }
  int n = voxelSphere(s, wc, radius, 0);
  // and pushes what already moves (frame space: the physics world is the active frame)
  if (physics().ready() && s.playing) {
    WorldXf fxf = s.world(s.activeFrame);
    dvec3 lc = fxf.toLocal(wc);
    std::vector<RayHit> hits;
    QueryFilter qf;
    qf.layers = layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Debris);
    physics().overlapSphere(lc, radius * 3.0f, hits, qf);
    for (auto& h : hits) {
      dvec3 bp, d;
      dquat br;
      if (!physics().transform(h.body, bp, br)) continue;
      d = bp - lc;
      double dist = std::max(glm::length(d), 0.1);
      float speed = blast / float(1.0 + dist / radius);
      physics().addImpulse(h.body, vec3(d / dist) * speed * physics().mass(h.body));
    }
  }
  return n;
}

// ---- per frame ------------------------------------------------------------------------------------------------------
static SplitResult gLastSplit;
static void voxelFrame(double) {
  Scene& s = engine().scene;
  if (!s.playing) return;
  bool client = net::inSession() && net::role() == NetRole::Client;
  std::vector<u32> ids, dead;
  for (auto& [id, e] : s.entities())
    if (e->get<Grid>()) ids.push_back(id);
  std::sort(ids.begin(), ids.end());   // deterministic order
  for (u32 id : ids) {
    Entity* e = s.get(id);
    Grid* g = e ? e->get<Grid>() : nullptr;
    if (!g) continue;
    if (g->lifetime > 0 && g->rt && g->rt->age > g->lifetime && !client) {
      dead.push_back(id);
      continue;
    }
    if (!g->destructible) continue;
    auto removed = g->grid.takeRemoved();
    if (removed.empty() || client) continue;
    SplitResult r = voxelSplit(s, *e, *g, splitSeeds(g->grid, removed));
    if (g->rt) g->rt->blast = 0;   // an explosion's push is for the pieces of this edit only
    if (r.islands) {
      gLastSplit = r;
      KLOG("voxel: '%s' split: %d pieces, %d debris, %d dropped, %d voxels moved (%d searched, %.2f ms)", e->name.c_str(), r.pieces, r.debris,
           r.dropped, r.moved, r.visited, r.ms);
    }
  }
  for (u32 id : dead) s.destroy(id);
}

// ---- test structures (engine test content: walls, a tower, a 20 x 20 x 5 m building) --------------------------------
static u8 mat(const char* name, u8 def = 2) {
  int m = materials().find(name);
  return m > 0 ? (u8)m : def;
}
static void buildTest(VoxelGrid& g, const std::string& kind, float voxel) {
  auto m = [&](float metres) { return (int)std::lround(metres / voxel); };   // metres -> voxels
  u8 brick = mat("brick"), concrete = mat("concrete"), wood = mat("wood"), metal = mat("dark_metal"), glow = mat("glow");
  if (kind == "wall") {   // 6 x 3 m, 30 cm thick, a door and a window
    g.fillBox({0, 0, 0}, {m(6) - 1, m(3) - 1, m(0.3f) - 1}, brick);
    g.fillBox({m(1), 0, 0}, {m(2) - 1, m(2.1f) - 1, m(0.3f) - 1}, 0);
    g.fillBox({m(3.5f), m(1), 0}, {m(4.7f) - 1, m(2) - 1, m(0.3f) - 1}, 0);
    g.fillBox({0, 0, 0}, {m(6) - 1, m(0.2f) - 1, m(0.3f) - 1}, concrete);
    return;
  }
  if (kind == "shapes") {   // a block with a bevel, a carved sphere, a hole and a ramp: rounded vs sharp edges
    int w = m(2), h = m(1.5f);
    g.fillBox({0, 0, 0}, {w - 1, h - 1, w - 1}, concrete);
    for (int z = 0; z < w; z++)   // a 45 degree bevel along one top edge
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
          if (x + y > w + h / 2 - 1) g.set({x, y, z}, 0);
    g.fillSphere(vec3(0, (float)h, 0), (float)m(0.8f), 0);                          // a scoop off a corner
    for (int y = 0; y < h; y++)                                                        // a round hole through
      for (int z = 0; z < w; z++)
        for (int x = 0; x < w; x++)
          if (glm::length(vec2(x + 0.5f - w * 0.35f, z + 0.5f - w * 0.65f)) < m(0.25f)) g.set({x, y, z}, 0);
    for (int s = 0; s < m(1.2f); s++)                                                  // a ramp beside it
      g.fillBox({w + m(0.2f), 0, s}, {w + m(0.9f), std::max(0, (s * h) / m(1.6f)), s}, brick);
    return;
  }
  if (kind == "tower") {   // 1.6 x 1.6 m, 8 m tall, hollow, a cap
    int w = m(1.6f), h = m(8), t = m(0.25f);
    g.fillBox({0, 0, 0}, {w - 1, h - 1, w - 1}, brick);
    g.fillBox({t, m(0.3f), t}, {w - 1 - t, h - 1 - t, w - 1 - t}, 0);
    g.fillBox({0, 0, 0}, {w - 1, m(0.3f) - 1, w - 1}, concrete);
    g.fillBox({-m(0.1f), h, -m(0.1f)}, {w - 1 + m(0.1f), h + m(0.3f), w - 1 + m(0.1f)}, concrete);
    for (int k = 1; k < 4; k++) g.fillBox({w / 2 - m(0.15f), k * m(2), -1}, {w / 2 + m(0.15f), k * m(2) + m(0.4f), t + 1}, 0);   // windows
    return;
  }
  // "structure": 20 x 20 m, 5 m high. Outer walls 30 cm, inner walls every 5 m (20 cm) with doors, a floor slab, an
  // upper floor with a stair hole, windows, columns and four corner towers.
  int W = m(20), H = m(5), T = m(0.3f), t = m(0.2f), F = m(0.2f);
  g.fillBox({0, 0, 0}, {W - 1, F - 1, W - 1}, concrete);   // ground slab
  g.fillBox({0, 0, 0}, {W - 1, H - 1, T - 1}, brick);      // outer walls
  g.fillBox({0, 0, W - T}, {W - 1, H - 1, W - 1}, brick);
  g.fillBox({0, 0, 0}, {T - 1, H - 1, W - 1}, brick);
  g.fillBox({W - T, 0, 0}, {W - 1, H - 1, W - 1}, brick);
  for (int k = 1; k < 4; k++) {   // inner walls
    int p = k * m(5);
    g.fillBox({p - t / 2, F, T}, {p + t / 2, H - 1, W - T - 1}, brick);
    g.fillBox({T, F, p - t / 2}, {W - T - 1, H - 1, p + t / 2}, brick);
  }
  for (int a = 0; a < 4; a++)   // doors through the inner walls
    for (int k = 1; k < 4; k++) {
      int p = k * m(5), q = a * m(5) + m(2.5f);
      g.fillBox({p - t, F, q - m(0.5f)}, {p + t, F + m(2.1f), q + m(0.5f)}, 0);
      g.fillBox({q - m(0.5f), F, p - t}, {q + m(0.5f), F + m(2.1f), p + t}, 0);
    }
  int U = m(2.6f);   // upper floor
  g.fillBox({T, U, T}, {W - T - 1, U + F - 1, W - T - 1}, wood);
  g.fillBox({m(7), U, m(7)}, {m(8.5f), U + F, m(10)}, 0);   // stair hole
  for (int s = 0; s < m(2.4f) / m(0.2f); s++)                // stairs
    g.fillBox({m(7), F + s * m(0.2f), m(10) - (s + 1) * m(0.25f)}, {m(8.5f), F + (s + 1) * m(0.2f), m(10) - s * m(0.25f)}, concrete);
  for (int k = 0; k < 8; k++) {   // windows, both floors, all four walls
    int q = m(1.25f) + k * m(2.5f);
    for (int fl = 0; fl < 2; fl++) {
      int y0 = F + m(0.9f) + fl * U, y1 = y0 + m(1.1f);
      g.fillBox({q - m(0.45f), y0, -1}, {q + m(0.45f), y1, T}, 0);
      g.fillBox({q - m(0.45f), y0, W - T - 1}, {q + m(0.45f), y1, W}, 0);
      g.fillBox({-1, y0, q - m(0.45f)}, {T, y1, q + m(0.45f)}, 0);
      g.fillBox({W - T - 1, y0, q - m(0.45f)}, {W, y1, q + m(0.45f)}, 0);
    }
  }
  g.fillBox({m(9.5f), F, -1}, {m(10.5f), F + m(2.3f), T}, 0);   // the front door
  for (int a = 0; a < 2; a++)   // corner towers, round-ish, to 7 m
    for (int b = 0; b < 2; b++) {
      vec3 c(a ? W - m(0.6f) : m(0.6f), 0, b ? W - m(0.6f) : m(0.6f));
      for (int y = 0; y < m(7); y += 8) {
        int y1 = std::min(m(7) - 1, y + 7);
        for (int z = (int)c.z - m(1.2f); z <= (int)c.z + m(1.2f); z++)
          for (int x = (int)c.x - m(1.2f); x <= (int)c.x + m(1.2f); x++) {
            float d = glm::length(vec2(x + 0.5f - c.x, z + 0.5f - c.z)) * voxel;
            if (d > 1.2f) continue;
            g.fillBox({x, y, z}, {x, y1, z}, d < 0.95f && y > F ? 0 : (d > 1.1f && y1 > m(6.6f) ? metal : brick));
          }
      }
    }
  for (int k = 1; k < 4; k++)   // lamps
    g.fillBox({k * m(5) - m(0.1f), H - m(0.25f), m(2.5f)}, {k * m(5) + m(0.1f), H - m(0.15f), m(2.7f)}, glow);
  g.compact();
}

static u32 terrainEntity(const Scene& s) {
  u32 best = 0;
  for (auto& [id, e] : s.entities())
    if (e->get<Terrain>() && (!best || id < best)) best = id;
  return best;
}
static const Camera& viewCam() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty()) return en.players[0].cam;
  return en.editorCam;
}
// a new grid entity standing on the ground at a terrain-local point (or where the view looks)
static Entity* placeGrid(Scene& s, const std::string& name, const dvec3* localAt) {
  u32 tid = terrainEntity(s);
  Entity* te = s.get(tid);
  Terrain* tr = te ? te->get<Terrain>() : nullptr;
  WorldXf txf = te ? s.world(te) : WorldXf{};
  dvec3 p(0);
  if (localAt) p = *localAt;
  else {
    const Camera& cam = viewCam();
    dvec3 hit, n;
    u32 ent;
    dvec3 f = cam.forward();
    if (engine().raycastWorld(cam.pos, f, 400.0, hit, n, ent)) p = txf.toLocal(hit);
    else p = txf.toLocal(cam.pos + f * 20.0);
  }
  dvec3 up(0, 1, 0);
  if (tr) {
    p = tr->rt->groundBelow(p);
    up = tr->rt->upAt(p);
  }
  Entity* e = s.create(name, tid);
  e->pos = p;
  e->rot = glm::rotation(dvec3(0, 1, 0), up);
  return e;
}

static Entity* entityArg(const std::vector<std::string>& a, size_t i) {
  Scene& s = engine().scene;
  if (a.size() <= i) return s.get(editorSelection());
  Entity* e = s.find(a[i]);
  if (!e) e = s.get((u32)atoi(a[i].c_str()));
  return e;
}
static json gridStats(Entity& e, Grid& g, bool measure) {
  json j{{"entity", e.id}, {"name", e.name}, {"voxels", g.grid.count()}, {"voxelSize", g.grid.voxel}, {"chunks16", g.grid.chunkCount()},
         {"memoryMB", g.grid.memoryBytes() / 1048576.0}, {"style", (int)g.grid.style}};
  if (g.rt) {
    j["meshChunks"] = (int)g.rt->chunks.size();
    j["triangles"] = g.rt->tris;
    j["drawChunks"] = voxelGpuChunkCount(g.rt->gpu);
    j["rayMarch"] = g.rt->rayMarch;
    j["gpuBrickMB"] = voxelGpuBytes(g.rt->gpu) / 1048576.0;
    j["pendingJobs"] = g.rt->pending;
    j["lastBatchChunks"] = g.rt->lastBatch;
    j["lastBatchMs"] = g.rt->lastBatchMs;
    j["lastChunkJobMs"] = g.rt->lastMeshMs;
    j["lastSplitMs"] = g.rt->lastSplitMs;
    j["body"] = g.body != NO_BODY;
    j["physicsParts"] = g.rt->shapeKind == 0 ? "none" : g.rt->shapeKind == 1 ? "boxes" : "triangles";
    {
      std::lock_guard lk(g.rt->shared->mu);
      j["compoundMs"] = g.rt->shared->compoundMs;
    }
  }
  if (measure) {
    double t0 = nowSeconds();
    auto bin = g.grid.toBinary();
    j["binaryBytes"] = bin.size();
    j["binaryMs"] = (nowSeconds() - t0) * 1000;
  }
  return j;
}

// ---- the Voxels panel -----------------------------------------------------------------------------------------------
static char gImportPath[512] = "", gExportPath[512] = "";
static float gImportVoxel = 0.05f;
static bool gImportSolid = true, gImportMaterials = false;
static std::string gPanelMsg;
static json gPanelStats;
static double gStatsAt = 0;

static bool gPanelFront = false;
static void voxelPanel() {
  if (gPanelFront) {   // voxel.panel: float it in view
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 520, vp->WorkPos.y + 60), ImGuiCond_Always);
    ImGui::SetWindowSize(ImVec2(500, 600), ImGuiCond_Always);
    ImGui::SetWindowFocus();
    gPanelFront = false;
  }
  Engine& en = engine();
  Scene& s = en.scene;
  Entity* e = s.get(editorSelection());
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (ImGui::CollapsingHeader("Selected grid", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!g) ImGui::TextDisabled("select an entity with a Grid");
    else {
      if (nowSeconds() - gStatsAt > 0.5) gPanelStats = gridStats(*e, *g, false), gStatsAt = nowSeconds();
      ImGui::Text("%s: %d voxels of %.3f m", e->name.c_str(), g->grid.count(), g->grid.voxel);
      ImGui::Text("memory %.2f MB in %d chunks, %d mesh chunks, %d triangles", gPanelStats.value("memoryMB", 0.0), g->grid.chunkCount(),
                  gPanelStats.value("meshChunks", 0), gPanelStats.value("triangles", 0));
      ImGui::Text("GPU bricks %.2f MB, jobs %d, last batch %d chunks in %.1f ms", gPanelStats.value("gpuBrickMB", 0.0), gPanelStats.value("pendingJobs", 0),
                  gPanelStats.value("lastBatchChunks", 0), gPanelStats.value("lastBatchMs", 0.0));
      const char* rm[] = {"Auto", "Mesh", "RayMarch"};
      int r = g->renderMode;
      if (ImGui::Combo("Render", &r, rm, 3)) editorPushUndo("grid render"), g->renderMode = (u8)r;
      const char* st[] = {"Cubes", "Smooth", "Sharp"};
      int sv = g->style;
      if (ImGui::Combo("Style", &sv, st, 3)) editorPushUndo("grid style"), g->style = (u8)sv;
      ImGui::Checkbox("Destructible", &g->destructible);
      const char* an[] = {"None", "Base", "Terrain"};
      int a = g->anchor;
      if (ImGui::Combo("Anchor", &a, an, 3)) g->anchor = (u8)a;
      ImGui::SliderInt("Max pieces", &g->maxPieces, 1, 64);
      ImGui::SliderInt("Debris below (voxels)", &g->debrisVoxels, 0, 5000);
      ImGui::InputText("Export .vox", gExportPath, sizeof gExportPath);
      if (ImGui::Button("Export")) {
        std::string err;
        gPanelMsg = voxExport(g->grid, gExportPath, err) ? std::string("exported ") + gExportPath : err;
      }
      ImGui::SameLine();
      if (ImGui::Button("Binary size")) gPanelStats = gridStats(*e, *g, true), gPanelMsg = strf("%zu bytes", (size_t)gPanelStats.value("binaryBytes", 0));
    }
  }
  if (ImGui::CollapsingHeader("Import", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::InputText("File (.vox .glb .gltf)", gImportPath, sizeof gImportPath);
    ImGui::DragFloat("Voxel size (glTF)", &gImportVoxel, 0.001f, 0.01f, 1.0f, "%.3f m");
    ImGui::Checkbox("Solid inside", &gImportSolid);
    ImGui::SameLine();
    ImGui::Checkbox(".vox colours to materials", &gImportMaterials);
    if (ImGui::Button("Import where the view looks")) {
      json r = runCommand(strf("voxel.import \"%s\" %g %d %d", gImportPath, gImportVoxel, gImportSolid ? 1 : 0, gImportMaterials ? 1 : 0));
      gPanelMsg = r.dump();
    }
  }
  if (ImGui::CollapsingHeader("Test structures")) {
    for (const char* k : {"wall", "tower", "structure", "shapes"}) {
      if (ImGui::Button(k)) editorPushUndo("voxel test"), gPanelMsg = runCommand(std::string("voxel.test ") + k).dump();
      ImGui::SameLine();
    }
    ImGui::NewLine();
  }
  if (!gPanelMsg.empty()) ImGui::TextWrapped("%s", gPanelMsg.c_str());
  json rs = voxelRenderStats();
  ImGui::TextDisabled("drawn: %d grid chunks (%d culled), %d ray-marched grids, %d shadow chunks", rs.value("gridChunksDrawn", 0),
                      rs.value("gridChunksCulled", 0), rs.value("rayMarchedGrids", 0), rs.value("gridShadowChunks", 0));
  if (gLastSplit.islands)
    ImGui::TextDisabled("last split: %d pieces, %d debris, %d voxels, %.2f ms", gLastSplit.pieces, gLastSplit.debris, gLastSplit.moved, gLastSplit.ms);
}

// ---- commands -------------------------------------------------------------------------------------------------------
static json cmdTest(const std::vector<std::string>& a) {
  std::string kind = a.size() > 1 ? a[1] : "structure";
  float voxel = a.size() > 2 ? (float)atof(a[2].c_str()) : 0.025f;
  if (voxel < 0.02f || voxel > 2) return {{"error", "voxel size 0.02 .. 2"}};
  if (kind != "wall" && kind != "tower" && kind != "structure" && kind != "shapes") return {{"error", "voxel.test wall|tower|structure|shapes [voxel] [x z]"}};
  Scene& s = engine().scene;
  dvec3 at;
  bool has = a.size() > 4;
  if (has) at = dvec3(atof(a[3].c_str()), 0, atof(a[4].c_str()));
  Entity* e = placeGrid(s, "Test " + kind, has ? &at : nullptr);
  Grid* g = s.add<Grid>(e);
  g->voxelSize = voxel;
  g->grid.voxel = voxel;
  g->destructible = true;
  g->anchor = (u8)GridAnchor::Base;
  g->anchorLayers = 1;
  double t0 = nowSeconds();
  buildTest(g->grid, kind, voxel);
  double ms = (nowSeconds() - t0) * 1000;
  editorSelection() = e->id;
  return {{"entity", e->id}, {"voxels", g->grid.count()}, {"buildMs", ms}, {"memoryMB", g->grid.memoryBytes() / 1048576.0}};
}

static json cmdCarve(const std::vector<std::string>& a) {
  // voxel.carve <x y z> <radius> [material] | voxel.carve look <radius> [material]   (world space; 0 = carve)
  Scene& s = engine().scene;
  dvec3 c;
  size_t i = 1;
  if (a.size() > 1 && a[1] == "look") {
    const Camera& cam = viewCam();
    VoxelHit h;
    if (!voxelRaycast(s, cam.pos, cam.forward(), 1000, h)) return {{"error", "the view does not look at a grid"}};
    c = h.pos;
    i = 2;
  } else if (a.size() > 4) {
    c = dvec3(atof(a[1].c_str()), atof(a[2].c_str()), atof(a[3].c_str()));
    i = 4;
  } else return {{"error", "voxel.carve x y z radius [material] | voxel.carve look radius [material]"}};
  float r = a.size() > i ? (float)atof(a[i].c_str()) : 0.5f;
  u8 m = a.size() > i + 1 ? (u8)atoi(a[i + 1].c_str()) : 0;
  float blast = a.size() > i + 2 ? (float)atof(a[i + 2].c_str()) : 0.0f;
  double t0 = nowSeconds();
  int n = m == 0 && blast > 0 ? voxelExplode(s, c, r, blast) : voxelSphere(s, c, r, m);
  return {{"grids", n}, {"at", {c.x, c.y, c.z}}, {"ms", (nowSeconds() - t0) * 1000}};
}

static json cmdBox(const std::vector<std::string>& a) {
  // voxel.box <entity> x0 y0 z0 x1 y1 z1 [material]   (grid voxel coordinates, inclusive; 0 = carve)
  Entity* e = entityArg(a, 1);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g || a.size() < 8) return {{"error", "voxel.box <entity> x0 y0 z0 x1 y1 z1 [material]"}};
  ivec3 p0(atoi(a[2].c_str()), atoi(a[3].c_str()), atoi(a[4].c_str())), p1(atoi(a[5].c_str()), atoi(a[6].c_str()), atoi(a[7].c_str()));
  u8 m = a.size() > 8 ? (u8)atoi(a[8].c_str()) : 0;
  double t0 = nowSeconds();
  g->grid.fillBox(p0, p1, m);
  return {{"voxels", g->grid.count()}, {"ms", (nowSeconds() - t0) * 1000}};
}

static json cmdSlab(const std::vector<std::string>& a) {
  // voxel.slab <entity> nx ny nz d thickness : clears voxels within thickness/2 of the plane n.p = d (grid metres)
  Entity* e = entityArg(a, 1);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g || a.size() < 7) return {{"error", "voxel.slab <entity> nx ny nz d thickness (grid-local metres)"}};
  vec3 n = glm::normalize(vec3(atof(a[2].c_str()), atof(a[3].c_str()), atof(a[4].c_str())));
  float d = (float)atof(a[5].c_str()), th = (float)atof(a[6].c_str()) * 0.5f;
  ivec3 mn, mx;
  g->grid.bounds(mn, mx);
  double t0 = nowSeconds();
  float vx = g->grid.voxel;
  VoxelAccess acc(g->grid);
  std::vector<ivec3> cut;
  for (int z = mn.z; z <= mx.z; z++)
    for (int y = mn.y; y <= mx.y; y++)
      for (int x = mn.x; x <= mx.x; x++) {
        float s = glm::dot(n, (vec3(x, y, z) + 0.5f) * vx) - d;
        if (std::abs(s) <= th && acc.get({x, y, z})) cut.push_back({x, y, z});
      }
  for (ivec3 p : cut) g->grid.set(p, 0);
  return {{"removed", cut.size()}, {"ms", (nowSeconds() - t0) * 1000}};
}

static json cmdRay(const std::vector<std::string>& a) {
  Scene& s = engine().scene;
  dvec3 o, d;
  if (a.size() >= 7) o = dvec3(atof(a[1].c_str()), atof(a[2].c_str()), atof(a[3].c_str())), d = dvec3(atof(a[4].c_str()), atof(a[5].c_str()), atof(a[6].c_str()));
  else o = viewCam().pos, d = viewCam().forward();
  VoxelHit h;
  int iters = 1000;
  double t0 = nowSeconds();
  bool any = false;
  for (int i = 0; i < iters; i++) any = voxelRaycast(s, o, d, 2000, h);
  double us = (nowSeconds() - t0) * 1e6 / iters;
  if (!any) return {{"hit", false}, {"usPerRay", us}};
  return {{"hit", true},         {"entity", h.entity}, {"voxel", {h.voxel.x, h.voxel.y, h.voxel.z}}, {"pos", {h.pos.x, h.pos.y, h.pos.z}},
          {"normal", {h.normal.x, h.normal.y, h.normal.z}}, {"dist", h.dist}, {"material", h.material}, {"usPerRay", us}};
}

static json cmdBench(const std::vector<std::string>& a) {
  // voxel.bench <entity> [edits] [radius m]: sphere carves at random surface points; edit time on the main thread
  Entity* e = entityArg(a, 1);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g) return {{"error", "voxel.bench <entity> [edits] [radius]"}};
  int n = a.size() > 2 ? atoi(a[2].c_str()) : 20;
  float r = a.size() > 3 ? (float)atof(a[3].c_str()) : 0.3f;
  ivec3 mn, mx;
  g->grid.tightBounds(mn, mx);
  Rng rng(1234);
  double edit = 0, remesh = 0;
  int done = 0;
  float vx = g->grid.voxel;
  std::vector<u8> block(SN * SN * SN);
  MeshData md;
  auto samples = std::make_unique<VoxelSamples>();
  std::vector<ivec3> all;
  for (int i = 0; i < n * 20 && done < n; i++) {
    ivec3 p(rng.irange(mn.x, mx.x), rng.irange(mn.y, mx.y), rng.irange(mn.z, mx.z));
    if (!g->grid.get(p)) continue;
    double t0 = nowSeconds();
    g->grid.fillSphere(vec3(p) + 0.5f, r / vx, 0);
    edit += nowSeconds() - t0;
    // what the jobs do for this edit, timed here on one thread
    std::vector<ivec3> dirty;
    g->grid.takeDirty(dirty);
    double t1 = nowSeconds();
    for (ivec3 mc : dirty) {
      g->grid.extract(mc * VoxelGrid::MC - SPAD, ivec3(SN), block.data());
      md.clear();
      meshGridCubes(block.data(), vx, vec3(mc * VoxelGrid::MC) * vx, md);
    }
    remesh += nowSeconds() - t1;
    all.insert(all.end(), dirty.begin(), dirty.end());
    done++;
  }
  for (ivec3 mc : all) g->grid.touchMeshChunk(mc);   // the runtime re-meshes them for real
  return {{"edits", done},
          {"radius", r},
          {"editMsAvg", done ? edit * 1000 / done : 0},
          {"remeshMsAvgOneThread", done ? remesh * 1000 / done : 0},
          {"voxels", g->grid.count()},
          {"memoryMB", g->grid.memoryBytes() / 1048576.0}};
}

static json cmdImport(const std::vector<std::string>& a) {
  if (a.size() < 2) return {{"error", "voxel.import <file.vox|.glb|.gltf> [voxelSize] [solid 0/1] [voxColoursToMaterials 0/1]"}};
  std::string path = a[1];
  if (!fileExists(path) && fileExists(paths::projectFile(path))) path = paths::projectFile(path);
  float vs = a.size() > 2 ? (float)atof(a[2].c_str()) : 0.05f;
  bool solid = a.size() > 3 ? atoi(a[3].c_str()) != 0 : true;
  bool toMats = a.size() > 4 ? atoi(a[4].c_str()) != 0 : false;
  std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : "";
  for (auto& c : ext) c = (char)tolower(c);
  VoxelGrid tmp;
  std::string err;
  double t0 = nowSeconds();
  bool ok = ext == ".vox" ? voxImport(path, tmp, toMats, err) : voxelizeModel(path, vs, solid, tmp, err);
  if (!ok) return {{"error", err}};
  if (ext == ".vox") tmp.voxel = vs;
  Scene& s = engine().scene;
  std::string base = path.substr(path.find_last_of('/') + 1);
  Entity* e = placeGrid(s, base, nullptr);
  Grid* g = s.add<Grid>(e);
  ivec3 mn, mx;
  tmp.tightBounds(mn, mx);
  g->grid.voxel = g->voxelSize = tmp.voxel;
  g->grid.palette = tmp.palette;
  // stand it on its lowest voxel, centred
  ivec3 off(-(mn.x + mx.x) / 2, -mn.y, -(mn.z + mx.z) / 2);
  std::vector<u8> scratch(4096);
  for (ivec3 c : tmp.chunkCoords()) {
    u8 uni;
    const u8* v = tmp.chunkData(c, uni, scratch.data());
    for (int i = 0; i < 4096; i++) {
      u8 m = v ? v[i] : uni;
      if (m) g->grid.set(c * 16 + ivec3(i & 15, (i >> 4) & 15, i >> 8) + off, m);
    }
  }
  g->grid.compact();
  g->physicsMode = GridPhysics::Static;
  editorSelection() = e->id;
  return {{"entity", e->id}, {"voxels", g->grid.count()}, {"ms", (nowSeconds() - t0) * 1000}, {"size", {mx.x - mn.x + 1, mx.y - mn.y + 1, mx.z - mn.z + 1}}};
}

static json cmdExport(const std::vector<std::string>& a) {
  Entity* e = entityArg(a, 1);
  Grid* g = e ? e->get<Grid>() : nullptr;
  if (!g || a.size() < 3) return {{"error", "voxel.export <entity> <file.vox>"}};
  std::string err;
  if (!voxExport(g->grid, a[2], err)) return {{"error", err}};
  return {{"ok", a[2]}, {"voxels", g->grid.count()}};
}

static json cmdStats(const std::vector<std::string>& a) {
  Scene& s = engine().scene;
  if (a.size() > 1) {
    Entity* e = entityArg(a, 1);
    Grid* g = e ? e->get<Grid>() : nullptr;
    if (!g) return {{"error", "no such grid"}};
    return gridStats(*e, *g, true);
  }
  json all = json::array();
  for (auto& [id, e] : s.entities())
    if (Grid* g = e->get<Grid>()) all.push_back(gridStats(*e, *g, false));
  json r{{"grids", all}, {"render", voxelRenderStats()}};
  RenderStats& rs = renderer().stats;
  r["gpu"] = {{"shadowMs", rs.shadowMs}, {"opaqueMs", rs.opaqueMs}, {"postMs", rs.postMs}, {"cpuMs", rs.cpuMs}, {"drawCalls", rs.drawCalls}, {"triangles", rs.triangles}};
  if (gLastSplit.islands)
    r["lastSplit"] = {{"pieces", gLastSplit.pieces}, {"debris", gLastSplit.debris}, {"dropped", gLastSplit.dropped}, {"moved", gLastSplit.moved},
                      {"visited", gLastSplit.visited}, {"ms", gLastSplit.ms}};
  return r;
}

// terrain edits with any brush shape (terrain.edit only makes spheres): the same SdfEdit the multitool sends
static json cmdTerrain(const std::vector<std::string>& a) {
  if (a.size() < 8) return {{"error", "voxel.terrain <terrain entity> dig|add|flatten sphere|cube|cylinder x y z radius [material]"}};
  Entity* e = entityArg(a, 1);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t) return {{"error", "no terrain"}};
  SdfEdit ed;
  ed.kind = a[2] == "add" ? EditKind::Add : a[2] == "flatten" ? EditKind::Flatten : EditKind::Dig;
  ed.shape = a[3] == "cube" ? BrushShape::Cube : a[3] == "cylinder" ? BrushShape::Cylinder : BrushShape::Sphere;
  ed.center = dvec3(atof(a[4].c_str()), atof(a[5].c_str()), atof(a[6].c_str()));
  ed.radius = (float)atof(a[7].c_str());
  ed.normal = vec3(t->rt->upAt(ed.center));
  if (a.size() > 8) ed.material = (u8)std::max(1, materials().find(a[8]));
  t->rt->edit(ed);
  return {{"edits", t->rt->editCount()}};
}

// a picture from any camera, also while playing (the viewport then shows the player's camera)
static json cmdShot(const std::vector<std::string>& a) {
  if (a.size() < 2) return {{"error", "voxel.shot <file.png> [eyeX eyeY eyeZ lookX lookY lookZ] [width height]"}};
  Engine& en = engine();
  Camera cam = en.editorCam;
  if (a.size() >= 8) {
    dvec3 eye(atof(a[2].c_str()), atof(a[3].c_str()), atof(a[4].c_str())), at(atof(a[5].c_str()), atof(a[6].c_str()), atof(a[7].c_str()));
    cam.pos = eye;
    cam.rot = glm::quatLookAt(glm::normalize(at - eye), dvec3(0, 1, 0));
  }
  ivec2 size(1280, 720);
  if (a.size() >= 10) size = glm::clamp(ivec2(atoi(a[8].c_str()), atoi(a[9].c_str())), ivec2(64), ivec2(4096));
  static ViewTarget vt;
  vt.resize(size);
  FrameScene fs;
  en.scene.buildFrame(fs);
  RenderSettings rs = en.rs;
  rs.autoExposure = false;   // a fresh view has not adapted: use what the main view settled on
  rs.exposure = en.rs.exposure * renderer().stats.exposure;
  RenderStats keep = renderer().stats;
  renderer().render(vt, cam, fs, rs);
  renderer().stats = keep;
  bool ok = renderer().screenshot(vt, a[1]);
  return ok ? json{{"ok", a[1]}} : json{{"error", "screenshot failed"}};
}

// storage round trips (binary, JSON), chunk-skipping ray casts against a plain DDA, on a random grid
static json cmdSelfTest(const std::vector<std::string>&) {
  Rng rng(77);
  VoxelGrid g;
  g.voxel = 0.05f;
  for (int k = 0; k < 40; k++) {
    ivec3 a(rng.irange(-90, 90), rng.irange(-40, 60), rng.irange(-90, 90));
    ivec3 b = a + ivec3(rng.irange(0, 40), rng.irange(0, 20), rng.irange(0, 40));
    g.fillBox(a, b, (u8)rng.irange(1, 12));
  }
  for (int k = 0; k < 20; k++) g.fillSphere(vec3(rng.irange(-80, 80), rng.irange(-30, 50), rng.irange(-80, 80)), (float)rng.irange(3, 18), (u8)rng.irange(0, 3));
  for (int k = 0; k < 5000; k++) g.set({rng.irange(-100, 100), rng.irange(-50, 70), rng.irange(-100, 100)}, (u8)rng.irange(0, 20));
  g.palette = {0, 0xff00ff00u, 0xff0000ffu};
  auto same = [&](const VoxelGrid& h) {
    if (h.count() != g.count() || h.palette != g.palette) return false;
    VoxelAccess a(g), b(h);
    for (ivec3 c : g.chunkCoords())
      for (int i = 0; i < 4096; i++) {
        ivec3 p = c * 16 + ivec3(i & 15, (i >> 4) & 15, i >> 8);
        if (a.get(p) != b.get(p)) return false;
      }
    return true;
  };
  json r;
  auto bin = g.toBinary();
  VoxelGrid h;
  r["binaryRoundTrip"] = h.fromBinary(bin.data(), bin.size()) && same(h);
  r["binaryBytes"] = bin.size();
  VoxelGrid k;
  k.fromJson(g.toJson());
  r["jsonRoundTrip"] = same(k);
  // packed chunks read the same, and edits through them unpack correctly
  size_t denseBytes = g.memoryBytes();
  g.compact();
  r["packedSame"] = same(h);
  r["memoryDenseKB"] = denseBytes / 1024;
  r["memoryPackedKB"] = g.memoryBytes() / 1024;
  bool editOk = true;
  for (int e = 0; e < 2000 && editOk; e++) {
    ivec3 p(rng.irange(-100, 100), rng.irange(-50, 70), rng.irange(-100, 100));
    u8 m = (u8)rng.irange(0, 20);
    g.set(p, m);
    h.set(p, m);
    editOk = g.get(p) == m;
  }
  g.packIdle(nowSeconds() + 10);
  r["editsThroughPacked"] = editOk && same(h);
  // ray casts: the chunk-skipping DDA must find what stepping voxel by voxel finds
  int agree = 0, rays = 300;
  for (int i = 0; i < rays; i++) {
    vec3 o(rng.range(-8, 8), rng.range(-4, 6), rng.range(-8, 8));
    vec3 d = glm::normalize(vec3(rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1)));
    ivec3 hit, before;
    bool a = g.raycast(o, d, 30, hit, before);
    ivec3 ref(0);
    bool b = false;
    for (float t = 0; t < 30 && !b; t += g.voxel * 0.02f) {
      ivec3 c = ivec3(glm::floor((o + d * t) / g.voxel));
      if (g.get(c)) b = true, ref = c;
    }
    bool ok = a == b && (!a || hit == ref);
    agree += ok;
    if (!ok && !r.contains("mismatch"))
      r["mismatch"] = {{"dda", a}, {"ddaHit", {hit.x, hit.y, hit.z}}, {"stepped", b}, {"steppedHit", {ref.x, ref.y, ref.z}}, {"origin", {o.x, o.y, o.z}}, {"dir", {d.x, d.y, d.z}}};
  }
  r["raycastAgree"] = strf("%d/%d", agree, rays);
  r["voxels"] = g.count();
  return r;
}

void registerVoxelTools() {
  registerCommand("voxel.selftest", "voxel.selftest: storage round trips and ray casts on a random grid", cmdSelfTest);
  registerCommand("voxel.terrain", "voxel.terrain <terrain> dig|add|flatten sphere|cube|cylinder x y z radius [material]: a shaped terrain edit", cmdTerrain);
  registerCommand("voxel.shot", "voxel.shot <file.png> [eye xyz look xyz] [w h]: render a camera (default the editor's) to a file, also in play", cmdShot);
  registerCommand("voxel.test", "voxel.test wall|tower|structure|shapes [voxel=0.025] [x z]: a destructible test grid on the ground (where the view looks)", cmdTest);
  registerCommand("voxel.carve", "voxel.carve x y z radius [material] [blast m/s] | voxel.carve look radius ...: a sphere in every grid it touches (0 = carve; blast: an explosion)", cmdCarve);
  registerCommand("voxel.box", "voxel.box <entity> x0 y0 z0 x1 y1 z1 [material]: fill/carve a box (grid voxels)", cmdBox);
  registerCommand("voxel.slab", "voxel.slab <entity> nx ny nz d thickness: cut along a plane (grid metres)", cmdSlab);
  registerCommand("voxel.ray", "voxel.ray [x y z dx dy dz]: voxel ray cast (default: the view); timing per ray", cmdRay);
  registerCommand("voxel.bench", "voxel.bench <entity> [edits] [radius]: random sphere carves, ms per edit", cmdBench);
  registerCommand("voxel.import", "voxel.import <file.vox|.glb|.gltf> [voxelSize] [solid] [voxToMaterials]: a new grid where the view looks", cmdImport);
  registerCommand("voxel.export", "voxel.export <entity> <file.vox>: MagicaVoxel export", cmdExport);
  registerCommand("voxel.stats", "voxel.stats [entity]: grids (voxels, memory, chunks, triangles, jobs, binary size), render and split stats", cmdStats);
  registerCommand("voxel.split", "voxel.split <entity>: run destruction now from every voxel of the grid's surface (play mode)", [](const std::vector<std::string>& a) -> json {
    Entity* e = entityArg(a, 1);
    Grid* g = e ? e->get<Grid>() : nullptr;
    if (!g) return {{"error", "voxel.split <entity>"}};
    std::vector<ivec3> seeds;   // the surface voxels (a solid voxel with an empty face), at most 60,000
    VoxelAccess acc(g->grid);
    static const ivec3 N6[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    std::vector<u8> tmp(4096);
    for (ivec3 c : g->grid.chunkCoords()) {
      u8 uni;
      const u8* v = g->grid.chunkData(c, uni, tmp.data());
      for (int i = 0; i < 4096 && seeds.size() < 60000; i++) {
        if (!(v ? v[i] : uni)) continue;
        ivec3 p = c * 16 + ivec3(i & 15, (i >> 4) & 15, i >> 8);
        for (auto& d : N6)
          if (!acc.get(p + d)) {
            seeds.push_back(p);
            break;
          }
      }
    }
    std::vector<u8> scratch(4096);
    for (ivec3 c : g->grid.chunkCoords()) {   // chunks whose centre is empty: any voxel of them
      u8 uni;
      const u8* v = g->grid.chunkData(c, uni, scratch.data());
      if (v)
        for (int i = 0; i < 4096; i++)
          if (v[i]) {
            seeds.push_back(c * 16 + ivec3(i & 15, (i >> 4) & 15, i >> 8));
            break;
          }
    }
    SplitResult r = voxelSplit(engine().scene, *e, *g, seeds);
    gLastSplit = r;
    return {{"islands", r.islands}, {"pieces", r.pieces}, {"debris", r.debris}, {"moved", r.moved}, {"visited", r.visited}, {"ms", r.ms}};
  });
  registerCommand("voxel.panel", "voxel.panel: bring the Voxels panel to the front (View menu opens it)", [](const std::vector<std::string>&) -> json {
    gPanelFront = true;
    return "ok";
  });
  editorAddPanel("Voxels", voxelPanel);
  engine().addUpdateHook(voxelFrame);
}

}  // namespace kosmos
