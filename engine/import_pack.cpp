// import_pack.cpp: (polishA) a whole asset pack folder into the project in one step (Assets > Import Pack..., the
// "Packs" panel; `import.pack <folder> [dest] [preset=auto|standard|ps1] [collider=auto|convex|mesh|box|none] [dynamic]`).
//  - Walks the folder: models (.fbx .glb .gltf .obj) and pictures (.png .jpg .jpeg .tga .bmp) with what they need
//    (.mtl .bin) are copied to <project>/assets/packs/<pack>/ (or dest), keeping the folders. Godot and Unity project
//    folders inside a pack: their models are picked up; their own files (.tscn .tres .unity .meta .import, .godot/,
//    Library/...) are left out. A file already there with the same bytes is not copied again.
//  - Materials whose picture is missing (an FBX/MTL naming the artist's own disk, a texture-less export, a pack that
//    keeps all pictures in one Textures/ folder) are matched to the pack's pictures by name: the picture the file
//    names, else the material's name, else the model's; case, prefixes (T_, M_, MAT_, tex_) and suffixes (_d _diffuse
//    _albedo _basecolor _col _color ...; _n _normal _nrm for normal maps; _e _emissive for glow) do not matter. The
//    matches go into the model's .import.json ("materials": {name: {base, normal, emissive}}; assets.cpp applies them).
//  - Preset: "ps1" (nearest filtering, uncompressed: exact 16-colour palettes) when most of the pack's pictures are
//    128 px or smaller (auto), else "standard".
//  - One prefab per model in prefabs/packs/<pack>/<folders>/<model>.prefab.json: a MeshRenderer and, unless it is a
//    skinned character, a static RigidBody: Convex for props, Mesh for architecture (a name like wall/floor/stairs/
//    roof/building/modular..., or anything bigger than 3 m). The model's .import.json "collision" (Import panel), or
//    collider= on the command, overrides the guess; "dynamic" makes props fall and roll.
//  - Re-importing: the prefab keeps its edits (a prefab changed since it was made is left as it is; one that was not is
//    made again), and so do the models' import settings (only what is not set yet is added).
//  - Each model is then loaded, which makes its levels of detail and its block-compressed textures (polishB's
//    assets_lod.cpp / assets_texcomp.cpp, cached), and its prefab's thumbnail is queued for the Assets panel.
//  - A summary: models, pictures, prefabs made / remade / kept, colliders by kind, matched and unmatched materials,
//    files left out by type. Also written to <dest>/import_report.json.
#include <imgui.h>
#include <imgui_stdlib.h>
#include <stb_image.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include "editor_internal.h"
#include "graphics.h"

namespace fs = std::filesystem;

namespace kosmos {

void restyleSection();   // import_restyle.cpp: the Packs panel's second section

namespace {

std::string lowerS(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool hasExt(const std::string& f, std::initializer_list<const char*> exts) {
  std::string l = lowerS(f);
  for (auto e : exts)
    if (l.ends_with(e)) return true;
  return false;
}
bool isModelF(const std::string& f) { return hasExt(f, {".fbx", ".glb", ".gltf", ".obj"}); }
bool isPicture(const std::string& f) { return hasExt(f, {".png", ".jpg", ".jpeg", ".tga", ".bmp"}); }
bool isSidecar(const std::string& f) { return hasExt(f, {".mtl", ".bin"}); }
bool skipDir(const std::string& name) {   // engine/editor folders of Godot and Unity projects, version control, macOS
  static const char* skip[] = {".godot", ".import", ".git", ".svn", "Library", "Temp", "Obj", "obj", "Logs", "ProjectSettings", "Packages",
                               "UserSettings", "__MACOSX", ".vs", ".idea"};
  for (auto s : skip)
    if (name == s) return true;
  return false;
}
std::string rootRel(const std::string& abs) {
  std::string r = paths::root() + "/";
  return abs.rfind(r, 0) == 0 ? abs.substr(r.size()) : abs;
}
bool sameBytes(const std::string& a, const std::string& b) {
  std::error_code ec;
  if (!fs::exists(b, ec) || fs::file_size(a, ec) != fs::file_size(b, ec)) return false;
  std::string x, y;
  return readFile(a, x) && readFile(b, y) && x == y;
}

// ---- picture names ----------------------------------------------------------------------------------------------------
enum class PicKind { Base, Normal, Emissive, Other };
struct PicName {
  std::string stem;   // normalised, prefixes and kind suffix taken off
  PicKind kind = PicKind::Base;
};
std::string normWord(const std::string& s) {   // "T_Wall-Albedo.PNG" -> "t_wall_albedo"
  std::string b = fs::path(s).stem().string(), o;
  for (char c : lowerS(b)) o += std::isalnum((unsigned char)c) ? c : '_';
  while (o.find("__") != std::string::npos) o.replace(o.find("__"), 2, "_");
  while (!o.empty() && o.back() == '_') o.pop_back();
  while (!o.empty() && o[0] == '_') o.erase(0, 1);
  return o;
}
PicName picName(const std::string& file) {
  std::string s = normWord(file);
  for (const char* p : {"tex_", "t_", "mat_", "mi_", "m_"})
    if (s.rfind(p, 0) == 0 && s.size() > strlen(p) + 1) {
      s = s.substr(strlen(p));
      break;
    }
  static const std::pair<const char*, PicKind> suf[] = {
      {"_base_color", PicKind::Base}, {"_basecolor", PicKind::Base}, {"_basecolour", PicKind::Base}, {"_albedo", PicKind::Base}, {"_diffuse", PicKind::Base},
      {"_colour", PicKind::Base},     {"_color", PicKind::Base},     {"_texture", PicKind::Base},    {"_diff", PicKind::Base},   {"_base", PicKind::Base},
      {"_alb", PicKind::Base},        {"_col", PicKind::Base},       {"_tex", PicKind::Base},        {"_d", PicKind::Base},      {"_c", PicKind::Base},
      {"_normalmap", PicKind::Normal}, {"_normal", PicKind::Normal}, {"_norm", PicKind::Normal},     {"_nrm", PicKind::Normal},  {"_nor", PicKind::Normal},
      {"_n", PicKind::Normal},        {"_emissive", PicKind::Emissive}, {"_emission", PicKind::Emissive}, {"_glow", PicKind::Emissive}, {"_e", PicKind::Emissive},
      {"_roughness", PicKind::Other}, {"_rough", PicKind::Other},    {"_metallic", PicKind::Other},  {"_metalness", PicKind::Other}, {"_ao", PicKind::Other},
      {"_occlusion", PicKind::Other}, {"_specular", PicKind::Other}, {"_spec", PicKind::Other},      {"_mask", PicKind::Other},  {"_height", PicKind::Other},
      {"_orm", PicKind::Other},       {"_r", PicKind::Other},        {"_m", PicKind::Other}};
  for (auto& [x, k] : suf)
    if (s.size() > strlen(x) + 1 && s.ends_with(x)) return {s.substr(0, s.size() - strlen(x)), k};
  return {s, PicKind::Base};
}
bool genericMaterial(const std::string& m) {
  std::string n = normWord(m);
  for (const char* g : {"material", "default", "defaultmaterial", "lambert1", "lambert2", "blinn1", "phong1", "none", "mat", "standard", "material_001",
                        "default_material", "initialshadinggroup", "no_name"})
    if (n == g) return true;
  return n.rfind("material_", 0) == 0;
}

// ---- the plan (worker) ------------------------------------------------------------------------------------------------
struct PackModel {
  std::string src, dst;        // absolute
  std::string rel;             // inside the pack
  std::string ref;             // root-relative (MeshRenderer.model)
  std::string prefab;          // absolute
  std::string collider = "none";
  std::string why;
  bool skinned = false, dynamic = false;
  std::string material;        // a material asset for its MeshRenderer (.import.json "material": import.restyle's grain)
  vec3 size{0};
  float scale = 1;
  json matched = json::object();
  std::vector<std::string> unmatched;
  std::string error;
};
struct PackPlan {
  std::string src, dst, name, preset;
  std::vector<PackModel> models;
  int pictures = 0, copied = 0, unchanged = 0;
  std::map<std::string, int> leftOut;   // by extension
  std::vector<std::string> notes;
  std::string error;
};
struct PackOptions {
  std::string src, dest;        // dest: project-relative ("" assets/packs/<name>)
  std::string preset = "auto";  // auto | standard | ps1
  std::string collider = "auto";
  bool dynamic = false;         // props: dynamic bodies
};

bool architectural(const std::string& relLower) {
  for (const char* w : {"wall", "floor", "stair", "step", "roof", "building", "house", "modular", "corridor", "room", "ceiling", "pillar", "column", "arch",
                        "bridge", "ground", "terrain", "fence", "door_frame", "doorway", "window_frame", "platform", "ramp", "tile", "architecture",
                        "structure", "ruin", "tower", "gate", "kit"})
    if (relLower.find(w) != std::string::npos) return true;
  return false;
}

PackPlan analyse(const PackOptions& o) {
  PackPlan P;
  std::error_code ec;
  P.src = fs::weakly_canonical(o.src, ec).string();
  while (P.src.size() > 1 && P.src.back() == '/') P.src.pop_back();
  if (!fs::is_directory(P.src, ec)) return P.error = "not a folder: " + o.src, P;
  if (paths::project().empty()) return P.error = "no project open", P;
  P.name = normWord(fs::path(P.src).filename().string());
  if (P.name.empty()) P.name = "pack";
  P.dst = paths::projectFile(o.dest.empty() ? "assets/packs/" + P.name : o.dest);
  // 1. the files
  std::vector<std::string> models, pics, sides;
  for (auto it = fs::recursive_directory_iterator(P.src, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (ec) break;
    std::string fn = it->path().filename().string();
    if (it->is_directory(ec)) {
      if (skipDir(fn)) {
        P.leftOut[fn + "/"]++;
        it.disable_recursion_pending();
      }
      continue;
    }
    std::string f = it->path().string();
    if (isModelF(f)) models.push_back(f);
    else if (isPicture(f)) pics.push_back(f);
    else if (isSidecar(f)) sides.push_back(f);
    else {
      std::string ext = lowerS(it->path().extension().string());
      P.leftOut[ext.empty() ? "(no extension)" : ext]++;
    }
  }
  if (models.empty()) return P.error = "no models (.fbx .glb .gltf .obj) in " + P.src, P;
  std::sort(models.begin(), models.end());
  // 2. copy (same folders)
  auto copy = [&](const std::string& f) {
    std::string rel = fs::relative(f, P.src, ec).string();
    std::string d = P.dst + "/" + rel;
    if (sameBytes(f, d)) {
      P.unchanged++;
      return d;
    }
    fs::create_directories(fs::path(d).parent_path(), ec);
    fs::copy_file(f, d, fs::copy_options::overwrite_existing, ec);
    if (ec) P.notes.push_back("cannot copy " + rel + ": " + ec.message());
    else P.copied++;
    return d;
  };
  for (auto& f : sides) copy(f);
  std::map<std::string, std::map<PicKind, std::string>> byStem;   // normalised stem -> kind -> copied picture
  std::map<std::string, std::string> byFull;                      // full normalised name -> copied picture
  std::vector<int> sizes;
  for (auto& f : pics) {
    std::string d = copy(f);
    P.pictures++;
    PicName pn = picName(f);
    byStem[pn.stem].emplace(pn.kind, d);
    byFull.emplace(normWord(f), d);
    int w = 0, h = 0, c = 0;
    if (stbi_info(d.c_str(), &w, &h, &c)) sizes.push_back(std::max(w, h));
  }
  // 3. the preset
  P.preset = o.preset;
  if (P.preset == "auto") {
    std::sort(sizes.begin(), sizes.end());
    P.preset = !sizes.empty() && sizes[sizes.size() / 2] <= 128 ? "ps1" : "standard";
    P.notes.push_back(sizes.empty() ? "no pictures: standard preset"
                                    : strf("pictures: median %d px -> preset %s", sizes[sizes.size() / 2], P.preset.c_str()));
  }
  // 4. each model
  for (auto& f : models) {
    PackModel M;
    M.src = f;
    M.rel = fs::relative(f, P.src, ec).string();
    M.dst = copy(f);
    M.ref = rootRel(M.dst);
    std::string relNoExt = (fs::path(M.rel).parent_path() / fs::path(M.rel).stem()).string();
    M.prefab = paths::projectFile("prefabs/packs/" + P.name + "/" + relNoExt + ".prefab.json");
    json s = assetImportSettings(M.ref);
    ModelData d;
    std::string err;
    if (!assetsBuildModelData(M.ref, d, err)) {
      M.error = err;
      P.models.push_back(std::move(M));
      continue;
    }
    // bounds: each primitive's box through its node's rest transform
    std::vector<mat4> g(d.nodes.size(), mat4(1));
    for (size_t i = 0; i < d.nodes.size(); i++) {   // (parents come first in our node lists; else a second pass fixes it)
      const ModelNode& n = d.nodes[i];
      mat4 l = glm::translate(mat4(1), n.t) * glm::mat4_cast(n.r) * glm::scale(mat4(1), n.s);
      g[i] = n.parent >= 0 && n.parent < (int)i ? g[n.parent] * l : l;
    }
    vec3 lo(1e30f), hi(-1e30f);
    for (size_t i = 0; i < d.nodes.size(); i++) {
      const ModelNode& n = d.nodes[i];
      if (n.mesh < 0 || n.mesh >= (int)d.meshes.size()) continue;
      if (n.skin >= 0) M.skinned = true;
      for (auto& pr : d.meshes[n.mesh].prims) {
        if (pr.skinned) M.skinned = true;
        for (int k = 0; k < 8; k++) {
          vec3 c((k & 1) ? pr.bmax.x : pr.bmin.x, (k & 2) ? pr.bmax.y : pr.bmin.y, (k & 4) ? pr.bmax.z : pr.bmin.z);
          vec3 w = (n.skin >= 0 || pr.skinned) ? c : vec3(g[i] * vec4(c, 1));
          lo = glm::min(lo, w), hi = glm::max(hi, w);
        }
      }
    }
    M.scale = s.value("scale", 1.0f);
    M.size = hi.x >= lo.x ? (hi - lo) * M.scale : vec3(0);
    // materials without a picture: by name
    std::string modelStem = picName(M.rel).stem;
    int texless = 0;
    for (size_t k = 0; k < d.materials.size(); k++) {
      const PbrMaterial& m = d.materials[k];
      bool embedded = k < d.materialImage.size() && d.materialImage[k] >= 0;
      bool has = embedded || (m.baseTex && (m.baseTex->path.find('#') != std::string::npos || fileExists(assets().resolve(m.baseTex->path))));
      if (!has) texless++;
    }
    for (size_t k = 0; k < d.materials.size(); k++) {
      const PbrMaterial& m = d.materials[k];
      bool embedded = k < d.materialImage.size() && d.materialImage[k] >= 0;
      bool has = embedded || (m.baseTex && (m.baseTex->path.find('#') != std::string::npos || fileExists(assets().resolve(m.baseTex->path))));
      if (has) {   // (matched by an earlier import: still reported)
        if (s.contains("materials") && s["materials"].is_object() && s["materials"].contains(m.name)) M.matched[m.name] = s["materials"][m.name];
        continue;
      }
      std::string hint = m.texHint;
      if (hint.empty() && m.baseTex) hint = m.baseTex->path;   // (a glTF uri that is not there)
      std::replace(hint.begin(), hint.end(), '\\', '/');
      std::vector<std::string> stems;
      std::string found;
      if (!hint.empty()) {
        if (auto it = byFull.find(normWord(hint)); it != byFull.end()) found = it->second;
        stems.push_back(picName(hint).stem);
      }
      stems.push_back(picName(m.name).stem);
      if (texless == 1 || genericMaterial(m.name)) stems.insert(stems.end() - 1, modelStem);   // (the model's picture before a generic name)
      stems.push_back(modelStem);   // last: low-poly kits share one picture (an atlas) per model
      const std::map<PicKind, std::string>* set = nullptr;
      for (auto& st : stems)
        if (auto it = byStem.find(st); it != byStem.end() && !st.empty()) {
          set = &it->second;
          break;
        }
      if (found.empty() && set && set->count(PicKind::Base)) found = set->at(PicKind::Base);
      if (found.empty()) {   // (no picture named and none found: a flat-colour material, as low-poly kits have)
        if (!hint.empty()) M.unmatched.push_back(m.name + " (names " + fs::path(hint).filename().string() + ")");
        continue;
      }
      json mj = json::object();
      std::string dir = fs::path(M.dst).parent_path().string();
      mj["base"] = fs::relative(found, dir, ec).string();
      if (set && set->count(PicKind::Normal) && !m.normalTex) mj["normal"] = fs::relative(set->at(PicKind::Normal), dir, ec).string();
      if (set && set->count(PicKind::Emissive) && !m.emissiveTex) mj["emissive"] = fs::relative(set->at(PicKind::Emissive), dir, ec).string();
      M.matched[m.name] = mj;
    }
    // collider
    std::string want = s.value("collision", std::string("auto"));
    if (want == "auto" && o.collider != "auto") want = o.collider;
    float ext = std::max({M.size.x, M.size.y, M.size.z});
    std::string rl = lowerS(M.rel);
    if (want != "auto") M.collider = want, M.why = "asked";
    else if (M.skinned) M.collider = "none", M.why = "skinned (a character: its own capsule or ragdoll)";
    else if (ext < 0.05f) M.collider = "none", M.why = "too small to collide";
    else if (architectural(rl)) M.collider = "mesh", M.why = "architecture by name";
    else if (ext > 3.0f) M.collider = "mesh", M.why = strf("big (%.1f m)", ext);
    else M.collider = "convex", M.why = strf("a prop (%.2f m)", ext);
    M.dynamic = o.dynamic && M.collider == "convex";
    M.material = s.value("material", std::string());
    // its settings: only what is not set yet
    json ns = s.is_object() ? s : json::object();
    if (!ns.contains("preset")) ns["preset"] = P.preset;
    if (!ns.contains("collision")) ns["collision"] = "auto";
    json mats = ns.contains("materials") && ns["materials"].is_object() ? ns["materials"] : json::object();
    for (auto& [k, v] : M.matched.items())
      if (!mats.contains(k)) mats[k] = v;
    if (!mats.empty()) ns["materials"] = mats;
    if (ns != s) assetSaveImportSettings(M.ref, ns);
    assetGuid(M.ref, true);
    P.models.push_back(std::move(M));
  }
  return P;
}

// ---- prefabs, loading, thumbnails (main thread) -----------------------------------------------------------------------
u64 hashJ(const json& ents) {   // a prefab's entities, without their (random) guids
  json c = ents;
  if (c.is_array())
    for (auto& e : c)
      if (e.is_object()) e.erase("guid");
  return hashString(c.dump());
}

json finish(PackPlan& P) {
  if (!P.error.empty()) return json{{"error", P.error}};
  int made = 0, remade = 0, kept = 0, same = 0, failed = 0;
  std::map<std::string, int> colliders;
  json models = json::array();
  int matched = 0;
  json unmatched = json::array();
  for (auto& M : P.models) {
    json mj{{"model", M.rel}};
    if (!M.error.empty()) {
      failed++;
      mj["error"] = M.error;
      models.push_back(mj);
      continue;
    }
    Scene tmp;
    Entity* e = tmp.create(fs::path(M.rel).stem().string());
    e->scale = vec3(M.scale);
    if (auto* mr = tmp.add<MeshRenderer>(e)) mr->model = M.ref, mr->material = M.material;
    if (M.collider != "none") {
      if (auto* rb = tmp.add<RigidBody>(e)) {
        rb->shape = M.collider == "mesh" ? PropShape::Mesh : M.collider == "box" ? PropShape::Box : PropShape::Convex;
        if (rb->shape == PropShape::Box) rb->size = glm::max(M.size * 0.5f / std::max(M.scale, 1e-6f), vec3(0.01f));
        rb->motion = M.dynamic ? Motion::Dynamic : Motion::Static;
      }
    }
    json pf = tmp.saveSubtree(e->id);
    json gen = pf["entities"];
    pf["import"] = json{{"pack", P.name}, {"source", M.rel}, {"generated", strf("%016llx", (unsigned long long)hashJ(gen))}};
    std::string state = "made";
    json old;
    if (fileExists(M.prefab) && loadJson(M.prefab, old)) {
      std::string was = old.contains("import") ? old["import"].value("generated", std::string()) : "";
      bool edited = !old.contains("entities") || was != strf("%016llx", (unsigned long long)hashJ(old["entities"]));
      if (edited) state = "kept (edited)";
      else state = hashJ(gen) == hashJ(old["entities"]) ? "unchanged" : "remade";
    }
    if (state == "remade" && old["entities"].size() == pf["entities"].size())   // (the same entities keep their guids)
      for (size_t k = 0; k < pf["entities"].size(); k++)
        if (old["entities"][k].contains("guid")) pf["entities"][k]["guid"] = old["entities"][k]["guid"];
    if (state == "made" || state == "remade") {
      std::error_code ec;
      fs::create_directories(fs::path(M.prefab).parent_path(), ec);
      if (!saveJson(M.prefab, pf)) state = "cannot write";
    }
    if (state == "made") made++;
    else if (state == "remade") remade++;
    else if (state == "unchanged") same++;
    else kept++;
    colliders[M.collider + (M.dynamic ? " (dynamic)" : "")]++;
    matched += (int)M.matched.size();
    for (auto& u : M.unmatched) unmatched.push_back(M.rel + ": " + u);
    assets().model(M.ref);   // loads: LODs and compressed textures are made (and cached) as it does
    bool flip;
    assetThumbnail(M.prefab, flip);   // queued for the Assets panel
    mj["prefab"] = rootRel(M.prefab);
    mj["prefabState"] = state;
    mj["collider"] = M.collider + (M.dynamic ? " dynamic" : "") + " (" + M.why + ")";
    mj["size"] = {M.size.x, M.size.y, M.size.z};
    if (!M.matched.empty()) mj["matched"] = M.matched;
    if (!M.unmatched.empty()) mj["unmatched"] = M.unmatched;
    models.push_back(mj);
  }
  json r{{"pack", P.name},
         {"from", P.src},
         {"to", rootRel(P.dst)},
         {"preset", P.preset},
         {"models", (int)P.models.size() - failed},
         {"failed", failed},
         {"pictures", P.pictures},
         {"filesCopied", P.copied},
         {"filesUnchanged", P.unchanged},
         {"prefabs", json{{"made", made}, {"remade", remade}, {"unchanged", same}, {"kept", kept}}},
         {"colliders", colliders},
         {"materialsMatched", matched},
         {"materialsUnmatched", unmatched},
         {"leftOut", P.leftOut},
         {"notes", P.notes},
         {"perModel", models}};
  saveJson(P.dst + "/import_report.json", r);
  KLOG("import.pack %s: %d models, %d pictures, prefabs %d made %d remade %d kept, %d materials matched, %d unmatched, %d failed", P.name.c_str(),
       (int)P.models.size() - failed, P.pictures, made, remade, kept, matched, (int)unmatched.size(), failed);
  return r;
}

json packStatus(const std::string& dest) {   // how far loading (LODs, compressed textures) has got
  std::string d = rootRel(dest.empty()                        ? paths::projectFile("assets/packs")
                          : dest[0] == '/' || dest.rfind("projects/", 0) == 0 ? (dest[0] == '/' ? dest : paths::root() + "/" + dest)
                                                                    : paths::projectFile(dest));
  int total = 0, ready = 0, loading = 0, failed = 0, withLods = 0, pics = 0, compressed = 0;
  std::set<const Texture*> seen;
  for (auto& m : assets().models()) {
    if (m->path.rfind(d, 0) != 0) continue;
    total++;
    if (m->state == AssetState::Loading) loading++;
    else if (m->state == AssetState::Failed) failed++;
    else ready++;
    bool lod = false;
    for (auto& me : m->meshes)
      for (auto& pr : me.prims) lod |= pr.lodCount[0] > 0;
    withLods += lod;
    for (auto& mt : m->materials)
      for (const TextureRef* t : {&mt.baseTex, &mt.normalTex, &mt.emissiveTex})
        if (*t && seen.insert(t->get()).second) pics++, compressed += (*t)->kind != 0 && (*t)->state == AssetState::Ready;
  }
  return json{{"under", d}, {"models", total}, {"ready", ready}, {"loading", loading}, {"failed", failed}, {"withLods", withLods},
              {"pictures", pics}, {"blockCompressed", compressed}};
}

// ---- the panel --------------------------------------------------------------------------------------------------------
struct Ui {
  PackOptions o;
  std::shared_ptr<PackPlan> plan;    // from the worker
  std::shared_ptr<std::atomic<bool>> busy = std::make_shared<std::atomic<bool>>(false);
  json report;
  std::string browseOut;
  std::shared_ptr<std::atomic<bool>> browsing = std::make_shared<std::atomic<bool>>(false);
};
Ui& ui() {
  static Ui u;
  return u;
}
std::mutex g_planMu;

void browse() {   // the system folder chooser (kdialog / zenity), off the main thread
  Ui& u = ui();
  if (u.browsing->exchange(true)) return;
  auto flag = u.browsing;
  std::thread([flag] {
    std::string out;
    for (const char* cmd : {"kdialog --getexistingdirectory ~ 2>/dev/null", "zenity --file-selection --directory 2>/dev/null"}) {
      FILE* p = popen(cmd, "r");
      if (!p) continue;
      char buf[4096];
      while (fgets(buf, sizeof buf, p)) out += buf;
      int rc = pclose(p);
      if (rc == 0 && !out.empty()) break;
      out.clear();
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    std::lock_guard lk(g_planMu);
    ui().browseOut = out;
    *flag = false;
  }).detach();
}

void startImport() {
  Ui& u = ui();
  if (u.busy->exchange(true)) return;
  PackOptions o = u.o;
  auto busy = u.busy;
  std::thread([o, busy] {
    auto p = std::make_shared<PackPlan>(analyse(o));
    std::lock_guard lk(g_planMu);
    ui().plan = p;
    (void)busy;
  }).detach();
}

void packsImport();
void packsPanel() {   // the import, then import_restyle.cpp's section
  packsImport();
  restyleSection();
}
void packsImport() {
  Ui& u = ui();
  {
    std::lock_guard lk(g_planMu);
    if (!u.browseOut.empty()) u.o.src = u.browseOut, u.browseOut.clear();
    if (u.plan) {   // the worker is done: prefabs and loading here
      u.report = finish(*u.plan);
      u.plan.reset();
      *u.busy = false;
      editorToast(u.report.contains("error") ? u.report.value("error", std::string()) : "Pack imported: " + u.report.value("pack", std::string()), u.report.contains("error") ? 3 : 1);
    }
  }
  ImGui::SeparatorText("Import a pack folder");
  ImGui::SetNextItemWidth(-90);
  ImGui::InputTextWithHint("##src", "the pack's folder (FBX / GLB / OBJ, pictures; Godot or Unity folders too)", &u.o.src);
  ImGui::SameLine();
  if (ImGui::Button(*u.browsing ? "..." : "Browse...")) browse();
  ImGui::SetNextItemWidth(-90);
  ImGui::InputTextWithHint("##dst", "into (default assets/packs/<pack>)", &u.o.dest);
  auto combo = [](const char* label, std::string& v, std::initializer_list<const char*> opts, const char* tip) {
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo(label, v.c_str())) {
      for (auto o : opts)
        if (ImGui::Selectable(o, v == o)) v = o;
      ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tip);
  };
  combo("preset", u.o.preset, {"auto", "standard", "ps1"}, "ps1: pixel art (nearest filtering, exact colours); auto: ps1 when most pictures are 128 px or less");
  combo("colliders", u.o.collider, {"auto", "convex", "mesh", "box", "none"}, "auto: convex for props, mesh for architecture and big pieces, none for characters");
  ImGui::Checkbox("props fall and roll (dynamic)", &u.o.dynamic);
  ImGui::BeginDisabled(*u.busy || u.o.src.empty());
  if (ImGui::Button(*u.busy ? "Importing..." : "Import", ImVec2(140, 0))) startImport();
  ImGui::EndDisabled();
  if (u.report.is_object() && !u.report.empty()) {
    ImGui::SeparatorText("Last import");
    if (u.report.contains("error")) {
      ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", u.report.value("error", std::string()).c_str());
      return;
    }
    json st = packStatus(u.report.value("to", std::string()));
    ImGui::Text("%s -> %s (preset %s)", u.report.value("pack", std::string()).c_str(), u.report.value("to", std::string()).c_str(),
                u.report.value("preset", std::string()).c_str());
    ImGui::Text("%d models, %d pictures; prefabs: %d made, %d remade, %d unchanged, %d kept (edited)", u.report.value("models", 0),
                u.report.value("pictures", 0), u.report["prefabs"].value("made", 0), u.report["prefabs"].value("remade", 0),
                u.report["prefabs"].value("unchanged", 0), u.report["prefabs"].value("kept", 0));
    std::string cs;
    for (auto& [k, v] : u.report["colliders"].items()) cs += (cs.empty() ? "" : ", ") + std::to_string(v.get<int>()) + " " + k;
    ImGui::Text("colliders: %s", cs.c_str());
    ImGui::Text("materials matched by name: %d, unmatched: %d", u.report.value("materialsMatched", 0), (int)u.report["materialsUnmatched"].size());
    ImGui::Text("loaded %d/%d, with LODs %d, compressed pictures %d/%d", st.value("ready", 0), st.value("models", 0), st.value("withLods", 0),
                st.value("blockCompressed", 0), st.value("pictures", 0));
    if (ImGui::TreeNode("details")) {
      for (auto& m : u.report["perModel"]) {
        ImGui::BulletText("%s: %s", m.value("model", std::string()).c_str(),
                          m.contains("error") ? m.value("error", std::string()).c_str() : (m.value("collider", std::string()) + ", prefab " + m.value("prefabState", std::string())).c_str());
      }
      for (auto& x : u.report["materialsUnmatched"]) ImGui::BulletText("no picture: %s", x.get<std::string>().c_str());
      ImGui::TreePop();
    }
  }
}

}  // namespace

// import_restyle.cpp's last step: its output folder (inside the project) imported in place
json importPackFolder(const std::string& folder, const std::string& preset, const std::string& prefabsName) {
  PackOptions o;
  o.src = folder;
  std::error_code ec;
  o.dest = fs::relative(folder, paths::projectFile(""), ec).string();
  o.preset = preset;
  PackPlan p = analyse(o);
  if (!prefabsName.empty()) {   // (the prefabs' folder: the restyled pack's own name)
    for (auto& m : p.models) {
      std::string rel = (fs::path(m.rel).parent_path() / fs::path(m.rel).stem()).string();
      m.prefab = paths::projectFile("prefabs/packs/" + prefabsName + "/" + rel + ".prefab.json");
    }
    p.name = prefabsName;
  }
  return finish(p);
}

// the Assets menu (editor.cpp's menu bar)
void assetsMenu() {
  if (ImGui::MenuItem("Import Pack...")) runCommand("editor.panel Packs on");
  if (ImGui::MenuItem("Restyle Pack...")) runCommand("editor.panel Packs on");   // (the panel's second section)
}

void registerImportRestyle();   // import_restyle.cpp
void registerImportPack() {
  registerImportRestyle();
  editorAddPanel("Packs", packsPanel, "Content");
  registerCommand("import.pack",
                  "import.pack <folder> [dest] [preset=auto|standard|ps1] [collider=auto|convex|mesh|box|none] [dynamic]: a whole asset pack: models "
                  "and pictures copied (folders kept), a prefab per model with a collider, materials matched to pictures by name, LODs and "
                  "compressed textures as they load, thumbnails; re-importing keeps edited prefabs",
                  [](auto& a) {
                    if (a.size() < 2) return json{{"error", "import.pack <folder> [dest] [preset=...] [collider=...] [dynamic]"}};
                    PackOptions o;
                    o.src = a[1];
                    for (size_t i = 2; i < a.size(); i++) {
                      if (a[i].rfind("preset=", 0) == 0) o.preset = a[i].substr(7);
                      else if (a[i].rfind("collider=", 0) == 0) o.collider = a[i].substr(9);
                      else if (a[i] == "dynamic") o.dynamic = true;
                      else o.dest = a[i];
                    }
                    PackPlan p = analyse(o);
                    json r = finish(p);
                    ui().report = r;
                    return r;
                  });
  registerCommand("import.pack.status", "import.pack.status [dest]: the pack's models loaded, with LODs, and its compressed pictures", [](auto& a) {
    return packStatus(a.size() > 1 ? a[1] : "");
  });
}

}  // namespace kosmos
