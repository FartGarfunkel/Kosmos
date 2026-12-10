// editor_import.cpp: files from the computer into the project.
//  - Drop files (or folders) from the file manager onto the editor window. SDL_DROPFILE is caught by an event watch,
//    as in DokuQuest ui/file_pick.cpp (the owner's code). They are copied into the project:
//      models -> assets/models          textures -> assets/textures    sounds -> assets/audio
//      .vox -> assets/voxels            .lua -> scripts                .rml/.rcss -> ui
//      .prefab.json -> prefabs          .animgraph.json -> anim         anything else -> assets
//    A .gltf brings the .bin and textures it names. A file with the same name asks: Replace, Keep both, or Skip.
//  - A model or prefab dropped on the viewport is also placed where it was dropped, upright on the ground.
//  - File > Import... opens the system file chooser (kdialog or zenity, off the main thread), and the same import runs.
//  - The Assets panel then shows the folder, so the new file's thumbnail renders.
//  - Models come in at a sensible size: a glTF's bounds (metres, by the format's rule) far too big or too small for
//    anything a scene holds mean the exporter used other units (centimetres: a 1.8 m person as 180 m). The import
//    picks a power-of-ten factor that brings it into range and keeps it next to the model in <model>.import.json
//    ({"scale": 0.01, "auto": true, "size": [x, y, z]}); every placement of the model uses it (the entity's scale).
//    `import.scale <model> <factor|auto>` changes it.
//  - Commands for agents and tests:
//      import <file...> [place]   (place: where the camera looks)
//      window.drop <file> [x y]   (a real SDL drop event)
#include <SDL.h>
#include <cgltf.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <mutex>

#include "editor_internal.h"
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>   // (platform) File > Import's Open dialog
#endif

namespace fs = std::filesystem;

namespace kosmos {

namespace {
struct Drop {
  std::string path;
  ImVec2 at{-1, -1};   // window pixels where it was dropped (-1: unknown)
};
std::mutex g_mu;
std::deque<Drop> g_drops;               // from the event watch (any thread)
ImVec2 g_dropOverride{-1, -1};          // window.drop: where its next drop lands
std::deque<Drop> g_pending;             // to import, one at a time (one may be asking)
bool g_asking = false;
Drop g_ask;
std::string g_askDst;
struct Pick {
  std::atomic<bool> done{false};
  std::vector<std::string> files;
  std::string err;
};
std::shared_ptr<Pick> g_pick;

int SDLCALL dropWatch(void*, SDL_Event* e) {
  if (e->type != SDL_DROPFILE || !e->drop.file) return 1;
  Drop d;
  d.path = e->drop.file;
  if (g_dropOverride.x >= 0) d.at = g_dropOverride;
  else if (SDL_Window* w = engine().window.sdl()) {   // where the pointer is now (a drop carries no position in SDL2)
    int gx = 0, gy = 0, wx = 0, wy = 0;
    SDL_GetGlobalMouseState(&gx, &gy);
    SDL_GetWindowPosition(w, &wx, &wy);
    d.at = ImVec2((float)(gx - wx), (float)(gy - wy));
  }
  std::lock_guard lk(g_mu);
  g_drops.push_back(d);
  return 1;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), ::tolower);
  return s;
}
// where a file of this kind goes in the project
std::string folderFor(const std::string& file) {
  std::string f = lower(file);
  auto ends = [&](std::initializer_list<const char*> x) {
    for (auto e : x)
      if (f.ends_with(e)) return true;
    return false;
  };
  if (ends({".prefab.json"})) return "prefabs";
  if (ends({".animgraph.json"})) return "anim";
  if (ends({".glb", ".gltf", ".fbx", ".obj"})) return "assets/models";
  if (ends({".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ktx2", ".bmp"})) return "assets/textures";
  if (ends({".ogg", ".wav", ".mp3", ".flac"})) return "assets/audio";
  if (ends({".vox"})) return "assets/voxels";
  if (ends({".lua", ".luau"})) return "scripts";
  if (ends({".rml", ".rcss"})) return "ui";
  if (ends({".ttf", ".otf"})) return "assets/fonts";
  return "assets";
}
bool sameFile(const std::string& a, const std::string& b) {
  std::string x, y;
  return readFile(a, x) && readFile(b, y) && x == y;
}
std::string freeName(const std::string& dst) {   // name_2.ext, name_3.ext...
  fs::path p(dst);
  std::string stem = p.stem().string(), ext = p.extension().string();
  if (std::string s = p.filename().string(); s.ends_with(".prefab.json")) stem = s.substr(0, s.size() - 12), ext = ".prefab.json";
  for (int i = 2;; i++) {
    std::string c = (p.parent_path() / (stem + "_" + std::to_string(i) + ext)).string();
    if (!fileExists(c)) return c;
  }
}

// copy one file (a .gltf with the files it names); returns the copy's path
std::string copyIn(const std::string& src, const std::string& dst) {
  std::error_code ec;
  fs::create_directories(fs::path(dst).parent_path(), ec);
  fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    toast("Could not copy " + src + ": " + ec.message(), 3);
    return "";
  }
  if (lower(src).ends_with(".gltf")) {   // its buffers and images, kept at the same relative places
    json g;
    if (loadJson(src, g)) {
      std::vector<std::string> uris;
      for (const char* k : {"buffers", "images"})
        for (auto& b : g.value(k, json::array()))
          if (b.contains("uri") && b["uri"].is_string() && b["uri"].get<std::string>().rfind("data:", 0) != 0) uris.push_back(b["uri"]);
      for (auto& u : uris) {
        fs::path from = fs::path(src).parent_path() / u, to = fs::path(dst).parent_path() / u;
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec) KWARN("import: %s names %s, which could not be copied (%s)", src.c_str(), u.c_str(), ec.message().c_str());
      }
    }
  }
  return dst;
}

bool overViewport(ImVec2 at) {
  return at.x >= E.vpMin.x && at.y >= E.vpMin.y && at.x < E.vpMin.x + E.vpSize.x && at.y < E.vpMin.y + E.vpSize.y;
}
}  // namespace

// ---- model units ---------------------------------------------------------------------------------------------------
// a glTF's size in metres: the POSITION accessors' min/max (required by the format) through the scene's node transforms
bool modelBounds(const std::string& abs, vec3& lo, vec3& hi) {
  cgltf_options opt{};
  cgltf_data* data = nullptr;
  if (cgltf_parse_file(&opt, abs.c_str(), &data) != cgltf_result_success) return false;
  lo = vec3(1e30f), hi = vec3(-1e30f);
  bool any = false;
  for (cgltf_size n = 0; n < data->nodes_count; n++) {
    const cgltf_node& node = data->nodes[n];
    if (!node.mesh) continue;
    float m[16];
    cgltf_node_transform_world(&node, m);
    mat4 w = glm::make_mat4(m);
    for (cgltf_size p = 0; p < node.mesh->primitives_count; p++)
      for (cgltf_size a = 0; a < node.mesh->primitives[p].attributes_count; a++) {
        const cgltf_attribute& at = node.mesh->primitives[p].attributes[a];
        if (at.type != cgltf_attribute_type_position || !at.data || !at.data->has_min || !at.data->has_max) continue;
        const float* mn = at.data->min;
        const float* mx = at.data->max;
        for (int c = 0; c < 8; c++) {
          vec3 v = vec3(w * vec4(c & 1 ? mx[0] : mn[0], c & 2 ? mx[1] : mn[1], c & 4 ? mx[2] : mn[2], 1));
          lo = glm::min(lo, v), hi = glm::max(hi, v);
          any = true;
        }
      }
  }
  cgltf_free(data);
  return any;
}

static std::string importFileOf(const std::string& abs) { return abs + ".import.json"; }

// the scale a model is placed with: its import settings, else worked out now (and written down). 1: as it is.
float modelAutoScale(const std::string& abs, std::string* why) {
  std::string f = lower(abs);
  if (!(f.ends_with(".glb") || f.ends_with(".gltf"))) return 1;
  json j;
  if (loadJson(importFileOf(abs), j) && j.is_object() && j.contains("scale")) return j.value("scale", 1.0f);
  static std::unordered_map<std::string, i64> asIs;   // models already measured as fine (no settings file written)
  if (auto it = asIs.find(abs); it != asIs.end() && it->second == fileMTime(abs)) return 1;
  asIs[abs] = fileMTime(abs);
  vec3 lo, hi;
  if (!modelBounds(abs, lo, hi)) return 1;
  vec3 size = hi - lo;
  float big = std::max(size.x, std::max(size.y, size.z));
  // props a scene holds are 2 cm .. 100 m (bigger: a level, made in pieces); beyond that, other units (cm, mm, an exporter's 0.01)
  float s = 1;
  if (big > 100.0f) s = 0.01f;   // too big: centimetres first (the usual culprit), then millimetres and smaller
  while (big * s > 100.0f && s > 1e-4f) s *= 0.1f;
  while (big > 0 && big * s < 0.02f && s < 1e4f) s *= 10.0f;
  s = std::round(std::log10(s)) == 0 ? 1.0f : std::pow(10.0f, std::round(std::log10(s)));
  if (s == 1.0f) return 1;
  std::string unit = s == 0.01f ? "centimetres?" : s == 0.001f ? "millimetres?" : s > 1 ? "far too small" : "other units";
  std::string w = strf("%.3g m across (%s): placed at x%g", big, unit.c_str(), s);
  if (why) *why = w;
  saveJson(importFileOf(abs), json{{"scale", s}, {"auto", true}, {"size", {size.x, size.y, size.z}}, {"note", w}});
  KLOG("import: %s is %s", abs.c_str(), w.c_str());
  return s;
}

namespace {
// put an imported model or prefab where it was dropped (or where the camera looks)
u32 place(const std::string& abs, ImVec2 at) {
  Engine& en = engine();
  if (en.playing()) return 0;
  std::string f = lower(abs);
  if (!(f.ends_with(".glb") || f.ends_with(".gltf") || f.ends_with(".prefab.json") || f.ends_with(".vox"))) return 0;
  dvec3 o = en.editorCam.pos, d = en.editorCam.forward(), hit, n;
  if (at.x >= 0 && E.vpSize.x > 0) {
    vec2 uv((at.x - E.vpMin.x) / E.vpSize.x, (at.y - E.vpMin.y) / E.vpSize.y);
    en.pickRay(en.editorCam, vec2(uv.x * 2 - 1, 1 - uv.y * 2), o, d);
  }
  u32 id = 0;
  if (!en.raycastWorld(o, d, 1e5, hit, n, id)) hit = o + d * 8.0;
  return spawnAsset(abs, hit, id);
}

void finish(const std::string& dst, const Drop& d, bool placeIt) {
  if (dst.empty()) return;
  std::string rel = dst.rfind(paths::project() + "/", 0) == 0 ? dst.substr(paths::project().size() + 1) : dst;
  std::string why;
  if (float s = modelAutoScale(dst, &why); s != 1.0f) toast(fs::path(dst).filename().string() + ": " + why, 0);
  u32 made = placeIt ? place(dst, d.at) : 0;
  bool flip;
  assetThumbnail(dst, flip);   // (queues its thumbnail)
  E.assetDir = fs::path(dst).parent_path().string();
  E.showAssets = true;
  toast(made ? "Imported and placed " + rel : "Imported " + rel, 1);
  editorEvent(json{{"kind", "imported"}, {"file", rel}, {"placed", made}});
}

// one file or folder from the queue (a clash asks first)
void importOne(const Drop& d) {
  std::error_code ec;
  if (paths::project().empty()) {
    toast("Open a project first: imports go into its folder", 2);
    return;
  }
  if (fs::is_directory(d.path, ec)) {   // a folder: everything in it, keeping its sub-folders
    std::string base = fs::path(d.path).filename().string();
    int n = 0;
    for (auto it = fs::recursive_directory_iterator(d.path, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec || !it->is_regular_file()) continue;
      std::string rel = fs::relative(it->path(), d.path, ec).string();
      std::string dst = paths::projectFile(folderFor(rel) + "/" + base + "/" + rel);
      if (!fileExists(dst) || !sameFile(it->path().string(), dst)) n += !copyIn(it->path().string(), dst).empty();
    }
    E.assetDir = paths::projectFile("assets");
    E.showAssets = true;
    toast(strf("Imported the folder %s (%d files)", base.c_str(), n), 1);
    return;
  }
  if (!fileExists(d.path)) {
    toast("Not found: " + d.path, 3);
    return;
  }
  std::string name = fs::path(d.path).filename().string();
  std::string dst = paths::projectFile(folderFor(name) + "/" + name);
  bool placeIt = overViewport(d.at);
  if (fs::equivalent(d.path, dst, ec)) {   // it is already that file: just place it
    finish(dst, d, placeIt);
    return;
  }
  if (fileExists(dst) && !sameFile(d.path, dst)) {   // the same name, other contents: ask
    g_ask = d;
    g_askDst = dst;
    g_asking = true;
    return;
  }
  finish(fileExists(dst) ? dst : copyIn(d.path, dst), d, placeIt);
}

void askPrompt() {
  if (g_asking && !ImGui::IsPopupOpen("Import: a file with that name exists")) ImGui::OpenPopup("Import: a file with that name exists");
  if (!ImGui::BeginPopupModal("Import: a file with that name exists", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  std::string rel = g_askDst.substr(paths::project().size() + 1);
  ImGui::Text("The project already has %s, and it is different.", rel.c_str());
  ImGui::TextDisabled("new: %s", g_ask.path.c_str());
  bool place = overViewport(g_ask.at);
  if (ImGui::Button("Replace it", ImVec2(130, 0))) {
    finish(copyIn(g_ask.path, g_askDst), g_ask, place);
    g_asking = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Keep both", ImVec2(130, 0))) {
    finish(copyIn(g_ask.path, freeName(g_askDst)), g_ask, place);
    g_asking = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Skip", ImVec2(90, 0))) {
    g_asking = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

#ifndef _WIN32
std::string sq(const std::string& s) {   // a shell word in single quotes
  std::string o = "'";
  for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return o + "'";
}
bool run(const std::string& cmd, std::string& out) {
  FILE* f = popen(cmd.c_str(), "r");
  if (!f) return false;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  return pclose(f) == 0;
}
bool have(const char* tool) {
  std::string o;
  return run(std::string("command -v ") + tool + " 2>/dev/null", o) && !o.empty();
}
#endif
}  // namespace

void importFiles(const std::vector<std::string>& files, bool placeThem) {
  for (auto& f : files) {
    Drop d;
    d.path = f;
    if (placeThem) d.at = ImVec2(E.vpMin.x + E.vpSize.x * 0.5f, E.vpMin.y + E.vpSize.y * 0.5f);
    g_pending.push_back(d);
  }
}

void importDialog() {   // File > Import...: the system chooser on a thread
#ifndef _WIN32
  if (g_pick && !g_pick->done) return;
  auto p = std::make_shared<Pick>();
  g_pick = p;
  std::string start = getenv("HOME") ? getenv("HOME") : ".";
  std::thread([p, start] {
    std::string out;
    bool ok = false;
    const char* filter = "*.glb *.gltf *.png *.jpg *.jpeg *.tga *.hdr *.ogg *.wav *.mp3 *.flac *.vox *.lua *.rml *.json";
    if (have("kdialog"))
      ok = run("kdialog --title 'Import into the project' --multiple --separate-output --getopenfilename " + sq(start) + " " +
                   sq(std::string(filter) + "|Models, pictures, sounds, scripts") + " 2>/dev/null",
               out);
    else if (have("zenity"))
      ok = run("zenity --file-selection --multiple --separator='\n' --title='Import into the project' --file-filter=" +
                   sq(std::string("Game files | ") + filter) + " --file-filter='All files | *' 2>/dev/null",
               out);
    else p->err = "No file chooser found (install kdialog or zenity). Drag the files onto the window instead.";
    if (ok) {
      size_t a = 0;
      while (a < out.size()) {
        size_t e = out.find('\n', a);
        if (e == std::string::npos) e = out.size();
        std::string f = out.substr(a, e - a);
        if (!f.empty()) p->files.push_back(f);
        a = e + 1;
      }
    }
    p->done = true;
  }).detach();
#else
  // (platform) Windows: the system's Open dialog (comdlg32) on a thread; several files at once
  if (g_pick && !g_pick->done) return;
  auto p = std::make_shared<Pick>();
  g_pick = p;
  std::thread([p] {
    std::wstring buf(65536, L'\0');
    OPENFILENAMEW of{};
    of.lStructSize = sizeof of;
    of.lpstrFilter = L"Models, pictures, sounds, scripts\0*.glb;*.gltf;*.png;*.jpg;*.jpeg;*.tga;*.hdr;*.ogg;*.wav;*.mp3;*.flac;*.vox;*.lua;*.rml;*.json\0All files\0*.*\0";
    of.lpstrFile = buf.data();
    of.nMaxFile = (DWORD)buf.size();
    of.lpstrTitle = L"Import into the project";
    of.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&of)) {   // one file: its path; several: the folder, then each name (NUL-separated)
      std::vector<std::wstring> parts;
      for (const wchar_t* q = buf.c_str(); *q; q += wcslen(q) + 1) parts.push_back(q);
      auto u8 = [](const std::filesystem::path& w) { return w.string(); };
      if (parts.size() == 1) p->files.push_back(u8(parts[0]));
      else
        for (size_t i = 1; i < parts.size(); i++) p->files.push_back(u8(std::filesystem::path(parts[0]) / parts[i]));
    }
    p->done = true;
  }).detach();
#endif
}

void importFrame() {
  {
    std::lock_guard lk(g_mu);
    while (!g_drops.empty()) {
      g_pending.push_back(g_drops.front());
      g_drops.pop_front();
    }
  }
  if (g_pick && g_pick->done) {
    if (!g_pick->err.empty()) toast(g_pick->err, 2);
    importFiles(g_pick->files, false);
    g_pick.reset();
  }
  while (!g_asking && !g_pending.empty()) {
    Drop d = g_pending.front();
    g_pending.pop_front();
    importOne(d);
  }
  askPrompt();
  if (!g_pending.empty() || g_asking) return;
  // a drag from the file manager hovering the window: say what will happen (SDL2 tells only at the drop)
}

void importInit() {
  SDL_AddEventWatch(dropWatch, nullptr);
  SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
  registerCommand("import", "import <file...> [place]: copy files into the project (models to assets/models, textures, sounds, scripts, UI...); "
                            "place: put a model or prefab where the camera looks",
                  [](auto& a) {
    std::vector<std::string> files;
    bool pl = false;
    for (size_t i = 1; i < a.size(); i++) {
      if (a[i] == "place") pl = true;
      else files.push_back(a[i]);
    }
    if (files.empty()) return json{{"error", "import <file...> [place]"}};
    json to = json::array();
    for (auto& f : files) to.push_back(paths::projectFile(folderFor(fs::path(f).filename().string()) + "/" + fs::path(f).filename().string()));
    importFiles(files, pl);
    return json{{"importing", files}, {"to", to}, {"_deferFrames", 3}};
  });
  registerCommand("import.scale", "import.scale <model> [factor|auto]: the scale a model is placed with (its .import.json); auto works it out from "
                                  "its size; no factor: what it is now",
                  [](auto& a) {
    if (a.size() < 2) return json{{"error", "import.scale <model> [factor|auto]"}};
    std::string abs = isAbsPath(a[1]) ? a[1] :   /* (platform) */ fileExists(paths::projectFile(a[1])) ? paths::projectFile(a[1]) : paths::root() + "/" + a[1];
    if (!fileExists(abs)) return json{{"error", "no file " + a[1]}};
    std::error_code ec;
    if (a.size() > 2 && a[2] == "auto") fs::remove(importFileOf(abs), ec);
    else if (a.size() > 2) saveJson(importFileOf(abs), json{{"scale", std::stof(a[2])}, {"auto", false}});
    std::string why;
    float s = modelAutoScale(abs, &why);
    vec3 lo(0), hi(0);
    modelBounds(abs, lo, hi);
    return json{{"model", a[1]}, {"scale", s}, {"size", {hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}}, {"why", why}};
  });
  registerCommand("window.drop", "window.drop <file> [x y]: drop a file on the window like a file manager does (x y: window pixels; default the "
                                 "viewport's centre)",
                  [](auto& a) {
    if (a.size() < 2) return json{{"error", "window.drop <file> [x y]"}};
    g_dropOverride = a.size() > 3 ? ImVec2(std::stof(a[2]), std::stof(a[3])) : ImVec2(E.vpMin.x + E.vpSize.x * 0.5f, E.vpMin.y + E.vpSize.y * 0.5f);
    SDL_Event e{};
    e.type = SDL_DROPFILE;
    e.drop.file = SDL_strdup(a[1].c_str());
    e.drop.windowID = engine().window.sdl() ? SDL_GetWindowID(engine().window.sdl()) : 0;
    SDL_PushEvent(&e);
    g_dropOverride = ImVec2(-1, -1);
    return json{{"dropped", a[1]}, {"_deferFrames", 4}};
  });
}

}  // namespace kosmos
