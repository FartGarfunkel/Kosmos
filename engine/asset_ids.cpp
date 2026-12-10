// asset_ids.cpp: per-asset settings and stable ids (assets.h), and the Import panel.
//  - <file>.import.json beside an asset: its guid (made the first time a scene saved with a reference to it) and, for
//    models, how they come in (scale, up axis, normals, tangents, which animations, LOD and collision hints). The model
//    loaders read it (assets.cpp, import_fbx.cpp); Reimport loads the model again with it.
//  - Scenes keep each asset path a component holds plus its id ("$assets": {"model": "<guid>"}). Loading a reference
//    whose file is gone looks the id up among the project's .import.json files and takes the path it has now.
//  - assetRename moves the file and its settings (a .gltf keeps its .bin and images where they are: they are found
//    relative to it, so a rename in the same folder is safe; moving to another folder moves a .gltf's buffers too) and
//    points every component of the open scene that referenced it at the new path.
// Commands: asset.guid, asset.find, asset.rename, import.settings, import.reimport. Editor: Assets panel "Rename",
// the "Import" panel (settings of the selected entity's model, or any path).
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>
#include <mutex>

#include "editor_internal.h"
#include "graphics.h"

namespace fs = std::filesystem;

namespace kosmos {

static std::string lowerS(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool assetIsModelFile(const std::string& path) {
  std::string f = lowerS(path);
  return f.ends_with(".gltf") || f.ends_with(".glb") || f.ends_with(".fbx") || f.ends_with(".obj");
}

namespace {
std::mutex g_mu;
std::string absOf(const std::string& p) {
  size_t colon = p.find(':');
  if (p.empty() || (colon != std::string::npos && colon >= 2)) return "";   // procedural (life:, retarget:)
  std::string a = assets().resolve(p);
  if (fileExists(a) || paths::project().empty()) return a;
  std::string b = paths::projectFile(p);
  return fileExists(b) ? b : a;
}
bool inProject(const std::string& abs) { return !paths::project().empty() && abs.rfind(paths::project() + "/", 0) == 0; }
std::string settingsFile(const std::string& abs) { return abs + ".import.json"; }

// id -> project-relative path, from a scan of the project's .import.json files (redone when an id is not found)
std::unordered_map<std::string, std::string> g_byId;
double g_scanned = -1;
void scan() {
  g_byId.clear();
  g_scanned = nowSeconds();
  if (paths::project().empty()) return;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(paths::project(), fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (ec) break;
    std::string f = it->path().string();
    if (!f.ends_with(".import.json")) continue;
    json j;
    if (!loadJson(f, j) || !j.is_object() || !j.contains("guid")) continue;
    g_byId[j["guid"].get<std::string>()] = f.substr(paths::project().size() + 1, f.size() - paths::project().size() - 1 - strlen(".import.json"));
  }
}
// the same style of path as `like` (engine-root relative "projects/<p>/..." or project-relative)
std::string styled(const std::string& projectRel, const std::string& like) {
  std::string rootRel = paths::project().rfind(paths::root() + "/", 0) == 0 ? paths::project().substr(paths::root().size() + 1) + "/" + projectRel : projectRel;
  return like.rfind("projects/", 0) == 0 ? rootRel : projectRel;
}
}  // namespace

json assetImportSettings(const std::string& path) {
  json j;
  std::string a = absOf(path);
  if (a.empty() || !loadJson(settingsFile(a), j) || !j.is_object()) return json::object();
  return j;
}
bool assetSaveImportSettings(const std::string& path, const json& settings) {
  std::string a = absOf(path);
  if (a.empty() || !fileExists(a)) return false;
  json j = assetImportSettings(path);
  for (auto& [k, v] : settings.items())
    if (k != "guid") j[k] = v;
  return saveJson(settingsFile(a), j);
}
std::string assetGuid(const std::string& path, bool make) {
  std::string a = absOf(path);
  if (a.empty() || !inProject(a) || !fileExists(a)) return "";
  std::lock_guard lk(g_mu);
  json j;
  if (loadJson(settingsFile(a), j) && j.is_object() && j.contains("guid") && j["guid"].is_string()) return j["guid"].get<std::string>();
  if (!make) return "";
  if (!j.is_object()) j = json::object();
  std::string id = strf("%016llx", (unsigned long long)newGuid());
  j["guid"] = id;
  if (!saveJson(settingsFile(a), j)) return "";
  g_byId[id] = a.substr(paths::project().size() + 1);
  return id;
}
std::string assetPathOfGuid(const std::string& guid) {
  std::lock_guard lk(g_mu);
  auto it = g_byId.find(guid);
  if (it != g_byId.end() && fileExists(paths::projectFile(it->second))) return it->second;
  if (nowSeconds() - g_scanned > 1.0 || g_scanned < 0) scan();
  it = g_byId.find(guid);
  return it != g_byId.end() ? it->second : "";
}

static std::vector<std::pair<Component*, const Field*>> assetFieldsOf(Entity& e) {
  std::vector<std::pair<Component*, const Field*>> out;
  for (auto& c : e.comps)
    if (const ComponentType* t = componentType(c->typeName()))
      for (auto& f : t->fields)
        if (f.type == FieldType::String && fieldHint(c->typeName(), f).rfind("asset:", 0) == 0) out.push_back({c.get(), &f});
  return out;
}

bool assetRename(const std::string& from, const std::string& to, std::string* err) {
  auto fail = [&](const std::string& m) { return err ? (*err = m, false) : false; };
  std::string a = absOf(from);
  if (a.empty() || !fileExists(a)) return fail("no such file: " + from);
  if (to.empty()) return fail("no new name");
  std::string b = to.find('/') == std::string::npos ? (fs::path(a).parent_path() / to).string()   // just a new name: same folder
                  : isAbsPath(to) /* (platform) */   ? to
                  : to.rfind("projects/", 0) == 0  ? assets().resolve(to)
                                                   : paths::projectFile(to);
  if (fileExists(b)) return fail("already exists: " + b);
  std::string id = assetGuid(from, true);   // (so loads of scenes saved before still find it)
  std::error_code ec;
  fs::create_directories(fs::path(b).parent_path(), ec);
  // a .gltf moved to another folder takes the buffers and images it names (relative paths)
  std::vector<std::pair<std::string, std::string>> extra;
  if (lowerS(a).ends_with(".gltf") && fs::path(a).parent_path() != fs::path(b).parent_path()) {
    json g;
    if (loadJson(a, g))
      for (const char* k : {"buffers", "images"})
        for (auto& x : g.value(k, json::array()))
          if (x.contains("uri") && x["uri"].is_string() && x["uri"].get<std::string>().rfind("data:", 0) != 0) {
            std::string u = x["uri"].get<std::string>();
            extra.push_back({(fs::path(a).parent_path() / u).string(), (fs::path(b).parent_path() / u).string()});
          }
  }
  fs::rename(a, b, ec);
  if (ec) return fail("cannot move: " + ec.message());
  if (fileExists(settingsFile(a))) fs::rename(settingsFile(a), settingsFile(b), ec);
  for (auto& [x, y] : extra)
    if (fileExists(x)) fs::create_directories(fs::path(y).parent_path(), ec), fs::rename(x, y, ec);
  {
    std::lock_guard lk(g_mu);
    if (!id.empty() && inProject(b)) g_byId[id] = b.substr(paths::project().size() + 1);
  }
  // the open scene follows: every asset field naming the old file now names the new one (same path style)
  int moved = 0;
  Scene& sc = engine().scene;
  for (auto& [eid, e] : sc.entities())
    for (auto& [c, f] : assetFieldsOf(*e)) {
      std::string& v = *(std::string*)f->ptr(c);
      if (v.empty() || absOf(v) != a) continue;
      v = inProject(b) ? styled(b.substr(paths::project().size() + 1), v) : b;
      c->onEdited(sc, *f);
      if (MeshRenderer* mr = dynamic_cast<MeshRenderer*>(c)) mr->resolve();
      moved++;
    }
  KLOG("asset: %s -> %s (%d references in the scene follow)", from.c_str(), b.c_str(), moved);
  return true;
}

// ---- the Import panel ---------------------------------------------------------------------------------------------------
namespace {
std::string g_importPath;
json g_edit;
void importPanel() {
  Scene& sc = engine().scene;
  static u32 lastSel = 0;
  if (editorSelection() != lastSel) {   // a newly selected entity's model
    lastSel = editorSelection();
    if (Entity* e = sc.get(lastSel))
      if (MeshRenderer* mr = e->get<MeshRenderer>(); mr && assetIsModelFile(mr->model)) g_importPath = mr->model, g_edit = json();
  }
  ImGui::SetNextItemWidth(-90);
  if (ImGui::InputTextWithHint("##path", "model path (or select an entity with a model)", &g_importPath)) g_edit = json();
  if (g_importPath.empty() || !assetIsModelFile(g_importPath)) {
    ImGui::TextDisabled("a .gltf, .glb, .fbx or .obj file");
    return;
  }
  if (g_edit.is_null()) g_edit = assetImportSettings(g_importPath);
  json& j = g_edit;
  ImGui::TextDisabled("id %s", j.value("guid", std::string("(made when a scene saves a reference)")).c_str());
  float scale = j.value("scale", 1.0f);
  if (ImGui::DragFloat("scale (placement)", &scale, 0.01f, 1e-4f, 1e4f, "%.4g")) j["scale"] = scale;
  auto combo = [&](const char* label, const char* key, std::initializer_list<const char*> opts, const char* def) {
    std::string cur = j.value(key, std::string(def));
    if (ImGui::BeginCombo(label, cur.c_str())) {
      for (const char* o : opts)
        if (ImGui::Selectable(o, cur == o)) j[key] = o;
      ImGui::EndCombo();
    }
  };
  combo("up axis", "up", {"auto", "Y", "Z", "X"}, "auto");
  combo("normals", "normals", {"file", "smooth"}, "file");
  combo("tangents", "tangents", {"file", "generate"}, "file");
  combo("collision", "collision", {"auto", "none", "box", "convex", "mesh"}, "auto");
  ImGui::SetItemTooltip("the collider import.pack puts on its prefab (auto: convex for props, mesh for architecture)");
  combo("preset", "preset", {"standard", "ps1"}, "standard");
  ImGui::SetItemTooltip("ps1: pixel art, textures sampled nearest (crisp texels) and kept uncompressed (exact colours)");
  combo("texture filter", "filter", {"linear", "nearest"}, "linear");
  bool comp = j.value("compress", true);
  if (ImGui::Checkbox("compress textures", &comp)) j["compress"] = comp;
  std::string anims;
  for (auto& a : j.value("animations", json::array())) anims += (anims.empty() ? "" : ", ") + a.get<std::string>();
  if (ImGui::InputTextWithHint("animations", "all (or names, comma separated)", &anims)) {
    json arr = json::array();
    std::string cur;
    for (char c : anims + ",") {
      if (c == ',') {
        while (!cur.empty() && cur.back() == ' ') cur.pop_back();
        size_t i = cur.find_first_not_of(' ');
        if (i != std::string::npos) arr.push_back(cur.substr(i));
        cur.clear();
      } else cur += c;
    }
    j["animations"] = arr;
  }
  if (ModelRef m = assets().model(g_importPath); m && m->ready()) {
    std::string clips;
    for (auto& c : m->clips) clips += (clips.empty() ? "" : ", ") + c.name;
    ImGui::TextWrapped("loaded: %u vertices, %u triangles, %d nodes, %zu clips (%s), %d blend shapes", m->vertexCount, m->triangleCount, (int)m->nodes.size(), m->clips.size(),
                       clips.c_str(), m->morphCount);
  }
  ImGui::TextDisabled("LOD: set by the renderer's LOD settings (\"lod\" in the file)");
  if (ImGui::Button("Apply and reimport")) {
    assetSaveImportSettings(g_importPath, j);
    assets().reload(g_importPath);
    editorToast("Reimported " + g_importPath, 1);
  }
}
}  // namespace

void registerImportPack();   // import_pack.cpp
void registerAssetIds() {
  registerImportPack();
  // scenes: asset paths with their ids; a moved file found again
  AssetRefHooks::save = [](const Component& c, json& cj) {
    json ids = json::object();
    if (const ComponentType* t = componentType(c.typeName()))
      for (auto& f : t->fields) {
        if (f.type != FieldType::String || fieldHint(c.typeName(), f).rfind("asset:", 0) != 0) continue;
        const std::string& v = *(const std::string*)f.ptr((void*)&c);
        if (v.empty()) continue;
        std::string id = assetGuid(v, true);
        if (!id.empty()) ids[f.name] = id;
      }
    if (!ids.empty()) cj["$assets"] = ids;
  };
  AssetRefHooks::fix = [](const std::string&, json& cj) {
    for (auto& [field, id] : cj["$assets"].items()) {
      if (!cj.contains(field) || !cj[field].is_string() || !id.is_string()) continue;
      std::string p = cj[field].get<std::string>();
      if (p.empty() || fileExists(absOf(p))) continue;
      std::string now = assetPathOfGuid(id.get<std::string>());
      if (now.empty()) continue;
      cj[field] = styled(now, p);
      KLOG("asset: %s moved to %s (found by its id)", p.c_str(), cj[field].get<std::string>().c_str());
    }
  };
  registerCommand("asset.guid", "asset.guid <path>: the asset's stable id (made and written beside it if it has none)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "asset.guid <path>"}};
    return json{{"path", a[1]}, {"guid", assetGuid(a[1], true)}};
  });
  registerCommand("asset.find", "asset.find <guid>: where the asset with that id is now (project-relative)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "asset.find <guid>"}};
    return json{{"guid", a[1]}, {"path", assetPathOfGuid(a[1])}};
  });
  registerCommand("asset.rename", "asset.rename <path> <new name or path>: move a file with its settings; the open scene's references follow", [](auto& a) {
    if (a.size() < 3) return json{{"error", "asset.rename <path> <new name|path>"}};
    std::string err;
    if (!assetRename(a[1], a[2], &err)) return json{{"error", err}};
    return json{{"renamed", a[1]}, {"to", a[2]}};
  });
  registerCommand("import.settings", "import.settings <model> [key value ...]: a model's import settings (scale, up auto|Y|Z|X, normals file|smooth, tangents "
                  "file|generate, animations a,b, collision auto|none|box|convex|mesh, preset standard|ps1, filter linear|nearest, compress true|false, "
                  "materials {name: {filter, base, normal, emissive}}); changing them reimports", [](auto& a) {
    if (a.size() < 2) return json{{"error", "import.settings <model> [key value ...]"}};
    if (a.size() >= 4) {
      json s = json::object();
      for (size_t i = 2; i + 1 < a.size(); i += 2) {
        if (a[i] == "animations") {
          json arr = json::array();
          std::string cur;
          for (char c : a[i + 1] + ",")
            if (c == ',') {
              if (!cur.empty()) arr.push_back(cur);
              cur.clear();
            } else cur += c;
          s[a[i]] = arr;
          continue;
        }
        json v = json::parse(a[i + 1], nullptr, false);
        s[a[i]] = v.is_discarded() ? json(a[i + 1]) : v;
      }
      if (!assetSaveImportSettings(a[1], s)) return json{{"error", "no such model " + a[1]}};
      assets().reload(a[1]);
    }
    return assetImportSettings(a[1]);
  });
  registerCommand("import.reimport", "import.reimport <model>: load it again with its import settings", [](auto& a) {
    if (a.size() < 2) return json{{"error", "import.reimport <model>"}};
    assets().reload(a[1]);
    return json{{"reimporting", a[1]}};
  });
  registerCommand("import.panel", "import.panel <model>: the Import panel on a model's settings", [](auto& a) {
    if (a.size() > 1) g_importPath = a[1], g_edit = json();
    return json{{"model", g_importPath}};
  });
  editorAddPanel("Import", importPanel, "Content");
}

}  // namespace kosmos
