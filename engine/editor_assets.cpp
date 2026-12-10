// editor_assets.cpp: the Assets panel (folders, thumbnails, drag into the viewport), Files (a tree of the project and
// the engine) and the Code editor, plus spawning assets into the world.
// Thumbnails: models and prefabs are rendered offscreen through the real renderer (a lone 3/4 view, a sun with
// shadows and a fill light) into a small view, copied into a texture of their own and written to
// <user>/thumbs/<hash of path + modification time>.png, so the next session loads them from disk. Images preview as
// themselves. One thumbnail renders per frame; models that are still loading are retried.
#include <glad/gl.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <stb_image.h>
#include <stb_image_write.h>

#include "addons.h"
#include "editor_internal.h"
#include "prefabs.h"
#include "graphics.h"
#include "twod.h"

namespace kosmos {

// an asset path as the asset cache wants it: relative to the engine root when inside it, else absolute
static std::string assetRef(const std::string& abs) {
  const std::string& r = paths::root();
  return abs.rfind(r + "/", 0) == 0 ? abs.substr(r.size() + 1) : abs;
}
static std::string absPath(const std::string& p) {
  if (p.empty() || isAbsPath(p)) return p;   // (platform)
  if (fileExists(paths::projectFile(p))) return paths::projectFile(p);
  return paths::root() + "/" + p;
}
static bool isModel(const std::string& f) { return assetIsModelFile(f); }   // (polishA: + .fbx .obj)
static bool isPrefab(const std::string& f) { return f.ends_with(".prefab.json"); }
static bool isImage(const std::string& f) { return f.ends_with(".png") || f.ends_with(".jpg") || f.ends_with(".jpeg") || f.ends_with(".tga"); }

const char* assetKind(const std::string& f) {
  if (isPrefab(f)) return "PREFAB";
  if (isModel(f)) return "MODEL";
  if (isImage(f) || f.ends_with(".ktx2")) return "IMAGE";
  if (f.ends_with(".wav") || f.ends_with(".ogg") || f.ends_with(".mp3") || f.ends_with(".flac")) return "SOUND";
  if (f.ends_with(".json")) return "DATA";
  if (f.ends_with(".glsl")) return "SHADER";
  if (f.ends_with(".cpp") || f.ends_with(".h")) return "CODE";
  if (f.ends_with(".lua") || f.ends_with(".luau")) return "SCRIPT";   // double-click: the code editor; saving hot-reloads it
  return "FILE";
}

// ---- spawning -------------------------------------------------------------------------------------------------------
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
  if (isPrefab(path)) {
    u32 id = prefabs::instantiate(sc, path, frame, local);   // a live instance (prefab_live.cpp)
    if (Entity* e = sc.get(id)) {
      if (frame) {   // stand it upright on the ground it was dropped on
        if (Terrain* t = sc.get(frame)->get<Terrain>()) {
          dvec3 up = t->rt->upAt(local);
          e->rot = glm::normalize(glm::rotation(e->rot * dvec3(0, 1, 0), up) * e->rot);
        }
      }
    }
    selectOnly(id);
    return id;
  }
  if (isModel(path)) {
    Entity* e = sc.create(name, frame);
    e->pos = local;
    if (frame)
      if (Terrain* t = sc.get(frame)->get<Terrain>()) e->rot = glm::rotation(dvec3(0, 1, 0), t->rt->upAt(local));
    // the asset cache resolves model paths from the engine root (projects/<p>/assets/... for a project's own)
    if (Component* c = sc.addComponent(e, "MeshRenderer")) setFieldByName(c, "model", assetRef(path));
    else KWARN("MeshRenderer is not in this build");
    if (float s = modelAutoScale(path); s != 1.0f) e->scale = vec3(s);   // made in other units (editor_import.cpp)
    selectOnly(e->id);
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
  if (ok) {
    KLOG("prefab saved: %s", f.c_str());
    if (!sc.playing) {   // the entities become its instance (an instance of another prefab: this is now its variant)
      editorPushUndo("save as prefab");
      prefabs::linkAsInstance(sc, id, f);
    }
  }
  return ok;
}

// ---- thumbnails -----------------------------------------------------------------------------------------------------
struct Thumb {
  u32 tex = 0;
  bool flipY = false;          // rendered here (GL rows bottom-up) vs loaded from the PNG cache
  int state = 0;               // 0 queued, 1 ready, 2 failed
  double firstTry = 0, nextTry = 0;
  i64 mtime = 0;
  TextureRef image;            // image files preview as themselves
};
static std::unordered_map<std::string, Thumb> g_thumbs;
static std::deque<std::string> g_queue;
static ViewTarget g_view;
constexpr int kThumbSize = 160;

static std::string cacheFile(const std::string& abs, i64 mtime) {
  return paths::userFile(strf("thumbs/%016llx.png", (unsigned long long)hashString(abs + "|" + std::to_string(mtime) + "|v1")));
}
static u32 makeTex(int w, int h, const void* rgba) {
  GLuint t = 0;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, GL_RGBA8, w, h);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_SWIZZLE_A, GL_ONE);
  if (rgba) glTextureSubImage2D(t, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  return t;
}
static bool writePng(u32 tex, int w, int h, const std::string& path) {
  std::vector<u8> px((size_t)w * h * 4), flip(px.size());
  glGetTextureImage(tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
  for (int y = 0; y < h; y++) memcpy(&flip[(size_t)y * w * 4], &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
  for (size_t i = 3; i < flip.size(); i += 4) flip[i] = 255;
  writeFile(path, "");   // makes the folder
  return stbi_write_png(path.c_str(), w, h, 4, flip.data(), w * 4) != 0;
}

// the world bounds of what a (temporary) scene draws
static void sceneBounds(Scene& sc, dvec3& lo, dvec3& hi) {
  for (auto& [id, e] : sc.entities()) {
    WorldXf xf = sc.world(e.get());
    vec3 a(0), b(0);
    bool has = false;
    if (MeshRenderer* mr = e->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready()) a = mr->ref->bmin * e->scale, b = mr->ref->bmax * e->scale, has = true;
    else if (Grid* g = e->get<Grid>(); g && g->grid.count()) {
      ivec3 mn, mx;
      g->grid.bounds(mn, mx);
      a = vec3(mn) * g->grid.voxel, b = vec3(mx + 1) * g->grid.voxel, has = true;
    } else if (RigidBody* rb = e->get<RigidBody>()) a = -rb->size, b = rb->size, has = true;
    if (!has) continue;
    for (int k = 0; k < 8; k++) {
      dvec3 p = xf.toWorld(dvec3(k & 1 ? b.x : a.x, k & 2 ? b.y : a.y, k & 4 ? b.z : a.z));
      lo = glm::min(lo, p), hi = glm::max(hi, p);
    }
  }
}

// render one asset into g_view: 1 done, 0 not ready yet (model loading), -1 cannot
static int renderThumb(const std::string& abs, int size) {
  const dvec3 P(0, 3.0e9, 0);   // far from anything the editor draws debug lines at
  FrameScene fs;
  dvec3 lo(1e300), hi(-1e300);
  Scene tmp;
  ModelRef keep;
  if (isModel(abs)) {
    keep = assets().model(assetRef(abs));
    if (keep->state == AssetState::Loading) return 0;
    if (!keep->ready()) return -1;
    ModelDraw d;
    d.model = keep.get();
    d.pos = P;
    fs.models.push_back(d);
    lo = P + dvec3(keep->bmin), hi = P + dvec3(keep->bmax);
  } else if (isPrefab(abs)) {
    json pf;
    if (!loadJson(abs, pf) || !pf.contains("entities")) return -1;
    for (auto& je : pf["entities"]) {   // only what draws (no terrain, sound, physics, scripts)
      if (!je.contains("components")) continue;
      json keepC = json::object();
      for (auto& [k, v] : je["components"].items())
        if (k == "MeshRenderer" || k == "Light" || k == "Grid" || k == "RigidBody") keepC[k] = v;
      je["components"] = keepC;
    }
    u32 root = tmp.instantiate(pf, 0, P);
    if (Entity* r = tmp.get(root)) r->rot = dquat(1, 0, 0, 0);
    bool loading = false;
    for (auto& [id, e] : tmp.entities()) {
      if (Grid* g = e->get<Grid>()) g->update(tmp, 0);
      if (MeshRenderer* mr = e->get<MeshRenderer>()) {
        mr->resolve();
        if (mr->ref && mr->ref->state == AssetState::Loading) loading = true;
      }
    }
    if (loading) {
      tmp.clear();
      return 0;
    }
    tmp.buildFrame(fs);
    fs.planets.clear();
    fs.stars.clear();
    sceneBounds(tmp, lo, hi);
    if (lo.x > hi.x) lo = P - 0.5, hi = P + 0.5;
  } else return -1;
  // a sun with shadows over the left shoulder and a soft fill from the camera's side
  LightDraw sun;
  sun.type = LightType::Directional;
  sun.dir = glm::normalize(vec3(-0.45f, -1.0f, -0.55f));
  sun.color = vec3(1.0f, 0.96f, 0.9f) * 1.1f;
  sun.castShadows = true;
  sun.pos = P;
  LightDraw fill = sun;
  fill.dir = glm::normalize(vec3(-0.6f, -0.2f, -1.0f));
  fill.color = vec3(0.5f, 0.55f, 0.65f);
  fill.castShadows = false;
  fs.lights.insert(fs.lights.begin(), {sun, fill});
  dvec3 c = (lo + hi) * 0.5;
  double r = std::max(0.02, glm::length(hi - lo) * 0.5);
  Camera cam;
  cam.fovY = glm::radians(30.0f);
  cam.nearZ = (float)std::max(0.002, r * 0.02);
  cam.pos = c + glm::normalize(dvec3(0.75, 0.55, 1.0)) * (r / std::sin(cam.fovY * 0.5) * 1.05);
  cam.rot = glm::quatLookAt(glm::normalize(c - cam.pos), dvec3(0, 1, 0));
  RenderSettings rs;
  rs.bloom = false;
  rs.autoExposure = false;
  rs.atmosphere = false;
  rs.stars = false;
  rs.ambient = 0.4f;
  rs.shadowDistance = (float)std::max(2.0, r * 6);
  g_view.resize(ivec2(size));
  RenderStats saved = renderer().stats;   // the panels show the editor view's numbers, not ours
  renderer().render(g_view, cam, fs, rs);
  renderer().stats = saved;
  tmp.clear();
  return 1;
}

bool thumbnailRender(const std::string& asset, const std::string& pngOut, int size) {
  std::string abs = absPath(asset);
  if (!fileExists(abs)) return false;
  if (renderThumb(abs, std::clamp(size, 32, 1024)) != 1) return false;
  u32 t = makeTex(g_view.size.x, g_view.size.y, nullptr);
  glCopyImageSubData(g_view.outTex, GL_TEXTURE_2D, 0, 0, 0, 0, t, GL_TEXTURE_2D, 0, 0, 0, 0, g_view.size.x, g_view.size.y, 1);
  bool ok = writePng(t, g_view.size.x, g_view.size.y, pngOut);
  glDeleteTextures(1, &t);
  return ok;
}

static Thumb* thumbFor(const std::string& abs) {
  i64 mt = fileMTime(abs);
  auto it = g_thumbs.find(abs);
  if (it != g_thumbs.end() && it->second.mtime == mt) return &it->second;
  if (it != g_thumbs.end() && it->second.tex) glDeleteTextures(1, &it->second.tex);   // the file changed
  Thumb& t = g_thumbs[abs];
  t = Thumb{};
  t.mtime = mt;
  if (isImage(abs)) {
    t.image = assets().texture(assetRef(abs), false);
    return &t;
  }
  std::string cf = cacheFile(abs, mt);
  int w, h, n;
  if (stbi_uc* px = fileExists(cf) ? stbi_load(cf.c_str(), &w, &h, &n, 4) : nullptr) {
    t.tex = makeTex(w, h, px);
    stbi_image_free(px);
    t.state = 1;
    return &t;
  }
  g_queue.push_back(abs);
  return &t;
}

u32 assetThumbnail(const std::string& abs, bool& flipY) {
  flipY = false;
  if (!(isModel(abs) || isPrefab(abs) || isImage(abs)) || !fileExists(abs)) return 0;
  Thumb* t = thumbFor(abs);
  if (t->image && t->image->id) return t->image->id;
  flipY = t->flipY;
  return t->tex;
}

void thumbnailsUpdate() {
  double now = nowSeconds();
  for (size_t tries = 0; tries < g_queue.size() && tries < 8; tries++) {
    std::string abs = g_queue.front();
    g_queue.pop_front();
    auto it = g_thumbs.find(abs);
    if (it == g_thumbs.end() || it->second.state != 0) continue;
    Thumb& t = it->second;
    if (now < t.nextTry) {
      g_queue.push_back(abs);
      continue;
    }
    if (t.firstTry == 0) t.firstTry = now;
    int r = renderThumb(abs, kThumbSize);
    if (r == 0) {   // still loading: later (give up after 30 s)
      t.nextTry = now + 0.25;
      if (now - t.firstTry < 30) g_queue.push_back(abs);
      else t.state = 2;
      continue;
    }
    if (r < 0) {
      t.state = 2;
      continue;
    }
    t.tex = makeTex(kThumbSize, kThumbSize, nullptr);
    glCopyImageSubData(g_view.outTex, GL_TEXTURE_2D, 0, 0, 0, 0, t.tex, GL_TEXTURE_2D, 0, 0, 0, 0, kThumbSize, kThumbSize, 1);
    t.flipY = true;
    t.state = 1;
    writePng(t.tex, kThumbSize, kThumbSize, cacheFile(abs, t.mtime));
    break;   // one render per frame
  }
}
void thumbnailsShutdown() {
  for (auto& [p, t] : g_thumbs)
    if (t.tex) glDeleteTextures(1, &t.tex);
  g_thumbs.clear();
  g_queue.clear();
  g_view.destroy();
}
static void forgetThumb(const std::string& abs) {
  auto it = g_thumbs.find(abs);
  if (it == g_thumbs.end()) return;
  if (it->second.tex) glDeleteTextures(1, &it->second.tex);
  std::error_code ec;
  std::filesystem::remove(cacheFile(abs, it->second.mtime), ec);
  g_thumbs.erase(it);
}

// ---- the project's files for the command palette ---------------------------------------------------------------------
std::vector<std::string> projectAssets() {
  static std::vector<std::string> cache;
  static double at = -100;
  if (nowSeconds() - at < 3) return cache;
  at = nowSeconds();
  cache.clear();
  std::error_code ec;
  auto walk = [&](const std::string& dir) {
    if (!fileExists(dir)) return;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); it != std::filesystem::recursive_directory_iterator() && cache.size() < 4000;
         it.increment(ec)) {
      if (ec) break;
      std::string name = it->path().filename().string();
      if (!name.empty() && name[0] == '.') {   // hidden files and folders (.git, .cache...) stay out
        if (it->is_directory()) it.disable_recursion_pending();
        continue;
      }
      if (it->is_regular_file()) cache.push_back(it->path().string());
    }
  };
  if (!paths::project().empty())
    for (auto d : {"scenes", "prefabs", "assets", "scripts", "data", "game"}) walk(paths::projectFile(d));
  for (auto& a : addons::list())   // (polishC) enabled add-ons' files: their scripts become behaviours, assets pickable
    if (a.enabled) walk(a.dir);
  walk(paths::data("samples"));
  return cache;
}

// ---- the Assets panel -----------------------------------------------------------------------------------------------
void openAsset(const std::string& path) {
  Engine& en = engine();
  std::string f = path.substr(path.find_last_of('/') + 1);
  if (isPrefab(f) || isModel(f)) spawnAsset(path, en.editorCam.pos + en.editorCam.forward() * 6.0, 0);
  else if (f.ends_with(".json") && path.find("/scenes/") != std::string::npos) openSceneTab(path);
  else openDoc(path);
}

void panelAssets() {
  if (!E.showAssets) return;
  if (ImGui::Begin("Assets", &E.showAssets)) {
    if (E.assetDir.empty() || !fileExists(E.assetDir)) E.assetDir = paths::project();
    static float cell = 88;
    static std::string filter;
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
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    ImGui::InputTextWithHint("##afilter", "filter", &filter);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::SliderFloat("##cell", &cell, 56, 192, "size %.0f");
    ImGui::TextDisabled("%s", E.assetDir.c_str());
    ImGui::BeginChild("grid");
    if (E.assetDir != paths::project() && ImGui::Selectable(".. (up)")) E.assetDir = E.assetDir.substr(0, E.assetDir.find_last_of('/'));
    int cols = std::max(1, (int)(ImGui::GetContentRegionAvail().x / (cell + 10)));
    int n = 0;
    for (auto& d : listDir(E.assetDir, true)) {
      if (d[0] == '.' || (!filter.empty() && fuzzyScore(filter, d) < 0)) continue;
      if (n++ % cols) ImGui::SameLine();
      if (ImGui::Button((d + "/").c_str(), ImVec2(cell, cell * 0.6f))) E.assetDir += "/" + d;
    }
    for (auto& f : listDir(E.assetDir)) {
      if (f[0] == '.' || (!filter.empty() && fuzzyScore(filter, f) < 0)) continue;
      if (n++ % cols) ImGui::SameLine();
      std::string path = E.assetDir + "/" + f;
      ImGui::PushID(path.c_str());
      ImGui::BeginGroup();
      u32 tex = 0;
      bool flip = false;
      if (isModel(f) || isPrefab(f) || isImage(f)) {
        Thumb* t = thumbFor(path);
        if (t->image && t->image->id) tex = t->image->id;
        else if (t->tex) tex = t->tex, flip = t->flipY;
      }
      if (tex) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));
        ImGui::ImageButton("##thumb", (ImTextureID)(intptr_t)tex, ImVec2(cell - 4, cell - 4), flip ? ImVec2(0, 1) : ImVec2(0, 0), flip ? ImVec2(1, 0) : ImVec2(1, 1));
        ImGui::PopStyleVar();
      } else {
        const char* k = assetKind(f);
        auto it = g_thumbs.find(path);
        bool pending = it != g_thumbs.end() && it->second.state == 0 && !isImage(f);
        ImGui::Button(pending ? "..." : k, ImVec2(cell, cell));
        if (pending && ImGui::IsItemHovered()) ImGui::SetTooltip("rendering a thumbnail");
      }
      if (ImGui::BeginDragDropSource()) {   // drag into the viewport to place it
        ImGui::SetDragDropPayload("ASSET", path.c_str(), path.size() + 1);
        if (tex) ImGui::Image((ImTextureID)(intptr_t)tex, ImVec2(64, 64), flip ? ImVec2(0, 1) : ImVec2(0, 0), flip ? ImVec2(1, 0) : ImVec2(1, 1));
        ImGui::Text("%s", f.c_str());
        ImGui::EndDragDropSource();
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) openAsset(path);
      if (ImGui::IsItemHovered() && !ImGui::IsMouseDown(0)) ImGui::SetTooltip("%s\n%s  |  double-click: %s", path.c_str(), assetKind(f),
                                                                                isPrefab(f) || isModel(f) ? "place in front of the camera" : "open");
      if (ImGui::BeginPopupContextItem("ctx")) {
        if ((isPrefab(f) || isModel(f)) && ImGui::MenuItem("Place in front of the camera")) openAsset(path);
        if (ImGui::MenuItem("Open as text")) openDoc(path);
        if (ImGui::MenuItem("Copy path (Ctrl+V in the viewport places it)")) {
          ImGui::SetClipboardText(path.c_str());
          E.clipboard = path;
        }
        if ((isPrefab(f) || isModel(f)) && ImGui::MenuItem("Render the thumbnail again")) forgetThumb(path);
        // (polishA) rename / move: the file and its settings; the scene's references follow (and scenes saved before
        // find it by its id)
        static std::string renameTo;
        if (ImGui::IsWindowAppearing()) renameTo = f;
        ImGui::SetNextItemWidth(220);
        ImGui::InputText("##rename", &renameTo);
        ImGui::SameLine();
        if (ImGui::Button("Rename") && !renameTo.empty() && renameTo != f) {
          std::string err;
          if (assetRename(path, renameTo, &err)) editorToast("Renamed " + f + " to " + renameTo, 1), ImGui::CloseCurrentPopup();
          else editorToast(err, 3);
        }
        if (isModel(f) && ImGui::MenuItem("Import settings...")) runCommand("editor.panel Import on"), runCommand("import.panel " + path);
        ImGui::EndPopup();
      }
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cell);
      ImGui::TextUnformatted(f.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndGroup();
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

// ---- files and the code editor --------------------------------------------------------------------------------------
// The project's editable text: data (JSON), shaders, game code, docs. Saving a shader or data file hot-reloads it;
// saving game code and pressing Build (F7) rebuilds the game module, which swaps in while everything keeps running.
void openDoc(const std::string& path) {
  for (int i = 0; i < (int)E.docs.size(); i++)
    if (E.docs[i].path == path) {
      E.activeDoc = i;
      std::string now;   // changed on disk (an agent, a build): show the new text unless there are edits here
      if (E.docs[i].text == E.docs[i].saved && readFile(path, now) && now != E.docs[i].saved) E.docs[i].text = E.docs[i].saved = now;
      E.showCode = true;
      ImGui::SetWindowFocus("Code");
      return;
    }
  EditorState::Doc d;
  d.path = path;
  if (!readFile(path, d.text)) { KERR("cannot open %s", path.c_str()); return; }
  d.saved = d.text;
  E.docs.push_back(d);
  E.activeDoc = (int)E.docs.size() - 1;
  E.showCode = true;
  ImGui::SetWindowFocus("Code");
}
// open at a line (Problems panel): the cursor goes there and the line is selected
static std::string g_gotoPath;
static int g_gotoLine = 0, g_gotoFrames = 0;
void openDocAt(const std::string& path, int line, int col) {
  openDoc(path);
  g_gotoPath = line > 0 ? path : "";
  g_gotoLine = line;
  g_gotoFrames = 30;   // (it gives up if the text box never becomes active)
  (void)col;
}
static std::string g_cursorPath;   // (polishC) the Code panel's file and cursor line, for F9 breakpoints (script_debug.cpp)
static int g_cursorLine = 0, g_cursorFrame = 0;
int codeCursorLine(std::string& path) {
  if ((int)ImGui::GetFrameCount() - g_cursorFrame > 2) return 0;   // the text box is not being edited
  path = g_cursorPath;
  return g_cursorLine;
}
static int gotoCallback(ImGuiInputTextCallbackData* d) {
  if (d->EventFlag == ImGuiInputTextFlags_CallbackAlways && E.activeDoc != -1) {   // where the cursor is (F9)
    int line = 1;
    for (int i = 0; i < d->CursorPos && i < d->BufTextLen; i++)
      if (d->Buf[i] == '\n') line++;
    g_cursorLine = line;
    g_cursorFrame = ImGui::GetFrameCount();
    if (d->UserData) g_cursorPath = *(const std::string*)d->UserData;
  }
  if (g_gotoPath.empty() || d->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
  int line = 1, pos = 0;
  while (line < g_gotoLine && pos < d->BufTextLen)
    if (d->Buf[pos++] == '\n') line++;
  int end = pos;
  while (end < d->BufTextLen && d->Buf[end] != '\n') end++;
  d->CursorPos = end;
  d->SelectionStart = pos;
  d->SelectionEnd = end;
  g_gotoPath.clear();
  return 0;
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
      if (f.ends_with(".json") && dir.ends_with("/scenes")) openSceneTab(path);
      else openDoc(path);
    }
  }
  ImGui::TreePop();
}

void panelFiles() {
  if (!E.showFiles) return;
  if (ImGui::Begin("Files", &E.showFiles)) {
    ImGui::TextDisabled("double-click: open (scenes open in a tab)");
    if (!paths::project().empty()) fileTree(paths::project(), "project: " + paths::projectName());
    if (ImGui::TreeNode("engine")) {
      for (auto d : {"data", "shaders", "engine", "docs"})
        if (fileExists(paths::root() + "/" + d)) fileTree(paths::root() + "/" + d, d);
      ImGui::TreePop();
    }
  }
  ImGui::End();
}

void panelCode() {
  if (!E.showCode || E.docs.empty()) return;
  if (ImGui::Begin("Code", &E.showCode)) {
    Engine& en = engine();
    if (ImGui::BeginTabBar("docs", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll)) {
      for (int i = 0; i < (int)E.docs.size(); i++) {
        auto& d = E.docs[i];
        bool open = true;
        std::string name = d.path.substr(d.path.find_last_of('/') + 1) + "###" + d.path;
        ImGuiTabItemFlags fl = (i == E.activeDoc ? ImGuiTabItemFlags_SetSelected : 0) | (d.text != d.saved ? ImGuiTabItemFlags_UnsavedDocument : 0);
        if (ImGui::BeginTabItem(name.c_str(), &open, fl)) {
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
          bool jump = !g_gotoPath.empty() && g_gotoPath == d.path;
          if (jump) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "  line %d", g_gotoLine);
          }
          ImGui::PushFont(en.monoFont);
          if (jump)   // scroll the line into view now; the cursor and selection follow once the box is active
            ImGui::SetNextWindowScroll(ImVec2(0, std::max(0, g_gotoLine - 6) * ImGui::GetTextLineHeightWithSpacing()));
          ImGuiID textId = ImGui::GetID("##text");
          ImGui::InputTextMultiline("##text", &d.text, ImGui::GetContentRegionAvail(), ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackAlways,
                                    gotoCallback, (void*)&d.path);
          if (jump && !ImGui::IsItemActive()) {
            ImGui::ActivateItemByID(textId);
            if (--g_gotoFrames <= 0) g_gotoPath.clear();
          }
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

}  // namespace kosmos
