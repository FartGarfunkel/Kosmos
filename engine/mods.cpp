// mods.cpp: player mods (mods.h). The scan (folders and .kmod/.zip packages), manifests and compatibility (game,
// versions, requires, conflicts), the player's choices (<user>/mods.json: enabled, load order), the file overlay that
// puts the active mods' files in front of the project's (paths::setProjectOverlay), JSON data merged in load order,
// the Luau sandbox rules for mod code, the CPU budget per mod, the multiplayer check, the shell's Mods page and the
// editor's Export Mod. Ideas after Factorio's and Minetest's mod managers (a folder or zip + a manifest, load order,
// dependencies); the code is Kosmos's own.
#include "mods.h"

#include <imgui.h>
#include <miniz.h>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <set>

#include "assets.h"
#include "editor_internal.h"
#include "script.h"
#include "script_internal.h"
#include "ui.h"
#include "ui_internal.h"   // (the Mods screen is a C++ controller like the shell's other screens)

namespace kosmos::mods {

namespace {
namespace fs = std::filesystem;

struct State {
  bool on = false;
  std::vector<Mod> mods;                                    // load order
  std::vector<std::pair<std::string, std::string>> folders; // (dir, origin): the user's mods/ first
  std::unordered_map<std::string, std::string> overlay;     // project-relative path -> a mod's file
  std::unordered_map<std::string, std::vector<std::string>> patches;   // "data/...json" -> the mods' files, in order
  std::mutex mergeMu;
  std::unordered_map<std::string, std::pair<std::string, std::string>> merged;   // rel -> (stamp, file)
  bool dirty = false;                                       // choices changed since the last apply
  std::unordered_map<std::string, double> overSince;        // CPU watch: since when a mod is over its budget
};
State& S() {
  static State s;
  return s;
}

json settingsOf() {   // the game's project.json "mods"
  json m = engine().project.value("mods", json::object());
  return m.is_object() ? m : json::object();
}

// ---- versions: "1.2.3" against ">=1.2", "<2", "^1.2", "~1.2", "1.2" (that prefix), "*" ---------------------------------
std::vector<int> nums(const std::string& v) {
  std::vector<int> r;
  int cur = -1;
  for (char c : v) {
    if (isdigit((unsigned char)c)) cur = (cur < 0 ? 0 : cur * 10) + (c - '0');
    else if (c == '.') r.push_back(std::max(cur, 0)), cur = -1;
    else break;   // "-dev", "+build"
  }
  r.push_back(std::max(cur, 0));
  return r;
}
int cmp(const std::vector<int>& a, const std::vector<int>& b) {
  for (size_t i = 0; i < std::max(a.size(), b.size()); i++) {
    int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}
bool satisfies(const std::string& version, const std::string& constraint) {
  std::vector<int> v = nums(version);
  size_t p = 0;
  while (p < constraint.size()) {
    size_t e = constraint.find(' ', p);
    std::string c = constraint.substr(p, e == std::string::npos ? std::string::npos : e - p);
    p = e == std::string::npos ? constraint.size() : e + 1;
    if (c.empty() || c == "*") continue;
    std::string op;
    while (!c.empty() && strchr("<>=^~", c[0])) op += c[0], c = c.substr(1);
    std::vector<int> w = nums(c);
    int k = cmp(v, w);
    bool ok = op == ">=" ? k >= 0 : op == ">" ? k > 0 : op == "<=" ? k <= 0 : op == "<" ? k < 0
              : op == "^"  ? k >= 0 && v[0] == w[0]
              : op == "~"  ? k >= 0 && v[0] == w[0] && (v.size() > 1 ? v[1] : 0) == (w.size() > 1 ? w[1] : 0)
                           : [&] {   // "1.2": that version or any 1.2.x
                               size_t n = std::count(c.begin(), c.end(), '.') + 1;
                               for (size_t i = 0; i < n; i++)
                                 if ((i < v.size() ? v[i] : 0) != (i < w.size() ? w[i] : 0)) return false;
                               return true;
                             }();
    if (!ok) return false;
  }
  return true;
}

std::string cleanId(std::string s) {
  std::string r;
  for (char c : s) r += isalnum((unsigned char)c) || c == '_' || c == '-' ? (char)tolower((unsigned char)c) : '-';
  return r;
}

// a package (.kmod / .zip): unpacked once into <user>/mods/.unpacked/<name>-<stamp>/
std::string unpack(const fs::path& pkg) {
  std::error_code ec;
  std::string stamp = strf("%llx-%llx", (unsigned long long)fs::file_size(pkg, ec), (unsigned long long)fileMTime(pkg.string()));
  fs::path dir = fs::path(paths::userFile("mods/.unpacked")) / (pkg.stem().string() + "-" + stamp);
  auto modFolder = [&]() -> std::string {   // the package's folder, or the mod's folder in it (moonboots/mod.json)
    if (fs::exists(dir / "mod.json", ec)) return dir.string();
    for (auto& d : fs::directory_iterator(dir, ec))
      if (d.is_directory(ec) && fs::exists(d.path() / "mod.json", ec)) return d.path().string();
    return dir.string();
  };
  if (fs::exists(dir / ".complete", ec)) return modFolder();
  mz_zip_archive z{};
  if (!mz_zip_reader_init_file(&z, pkg.string().c_str(), 0)) return "";
  bool ok = true;
  int n = (int)mz_zip_reader_get_num_files(&z);
  for (int i = 0; i < n && ok; i++) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
    std::string name = st.m_filename;
    if (name.find("..") != std::string::npos || name.starts_with("/") || isAbsPath(name)) continue;   // (never outside)
    fs::path to = dir / fs::path(name);
    fs::create_directories(to.parent_path(), ec);
    ok = mz_zip_reader_extract_to_file(&z, i, to.string().c_str(), 0);
  }
  mz_zip_reader_end(&z);
  if (!ok) return "";
  writeFile((dir / ".complete").string(), stamp);
  return modFolder();
}

void readManifest(Mod& m) {
  json j;
  if (!loadJson(m.dir + "/mod.json", j) || !j.is_object()) {
    m.problems.push_back("its mod.json does not read");
    j = json::object();
  }
  m.id = cleanId(j.value("id", fs::path(m.dir).filename().string()));
  m.name = j.value("name", m.id);
  m.version = j.value("version", std::string("0"));
  m.author = j.value("author", std::string());
  m.description = j.value("description", std::string());
  std::string th = j.value("thumbnail", std::string("thumb.png"));
  m.thumb = !th.empty() && th.find("..") == std::string::npos && fileExists(m.dir + "/" + th) ? m.dir + "/" + th : "";
  m.game = j.value("game", std::string());
  m.gameVersion = j.value("gameVersion", std::string());
  m.kosmos = j.value("kosmos", std::string());
  m.network = j.value("network", std::string("required"));
  auto strs = [&](const char* k, std::vector<std::string>& out) {
    for (auto& x : j.value(k, json::array()))
      if (x.is_string()) out.push_back(x.get<std::string>());
  };
  strs("requires", m.needs);
  strs("conflicts", m.conflicts);
  strs("permissions", m.permissions);
}

json loadChoices() {
  json c;
  if (!loadJson(paths::userFile("mods.json"), c) || !c.is_object()) c = json::object();
  return c;
}
void saveChoices() {
  json order = json::array(), on = json::array();
  for (auto& m : S().mods) {
    order.push_back(m.id);
    if (m.enabled) on.push_back(m.id);
  }
  saveJson(paths::userFile("mods.json"), json{{"order", order}, {"enabled", on}});
}

// every installed mod (folders, then packages), in the player's load order, checked
void scan() {
  State& s = S();
  std::vector<Mod> found;
  std::set<std::string> ids;
  std::error_code ec;
  for (auto& [dir, origin] : s.folders) {
    if (!fs::is_directory(dir, ec)) continue;
    std::vector<fs::path> entries;
    for (auto& e : fs::directory_iterator(dir, ec)) entries.push_back(e.path());
    std::sort(entries.begin(), entries.end());
    for (auto& e : entries) {
      std::string name = e.filename().string();
      if (name.empty() || name[0] == '.') continue;
      std::string modDir;
      if (fs::is_directory(e, ec) && fs::exists(e / "mod.json", ec)) modDir = e.string();
      else if (fs::is_regular_file(e, ec) && (name.ends_with(".kmod") || name.ends_with(".zip"))) modDir = unpack(e);
      if (modDir.empty()) continue;
      Mod m;
      m.dir = modDir;
      m.origin = origin;
      readManifest(m);
      if (ids.count(m.id)) continue;   // (the same mod twice: the first folder's)
      ids.insert(m.id);
      found.push_back(std::move(m));
    }
  }
  json c = loadChoices();
  std::vector<std::string> order, enabled;
  for (auto& x : c.value("order", json::array()))
    if (x.is_string()) order.push_back(x.get<std::string>());
  for (auto& x : c.value("enabled", json::array()))
    if (x.is_string()) enabled.push_back(x.get<std::string>());
  auto rank = [&](const Mod& m) {
    auto it = std::find(order.begin(), order.end(), m.id);
    return it == order.end() ? (size_t)1e6 : (size_t)(it - order.begin());
  };
  std::stable_sort(found.begin(), found.end(), [&](const Mod& a, const Mod& b) { return rank(a) < rank(b); });
  for (auto& m : found) m.enabled = std::find(enabled.begin(), enabled.end(), m.id) != enabled.end();
  // the stops of mods that ran over their budget stay for this run
  for (auto& m : found)
    for (auto& old : s.mods)
      if (old.id == m.id) m.stopped = old.stopped;
  s.mods = std::move(found);
}

// which mods load: compatible, needs met (loaded before them), no conflicts with one loading earlier
void resolve() {
  State& s = S();
  std::string game = paths::projectName(), gameVersion = engine().project.value("version", std::string("0"));
  for (auto& m : s.mods) {
    m.problems.erase(std::remove_if(m.problems.begin(), m.problems.end(), [](auto& p) { return p.rfind("its mod.json", 0) != 0; }), m.problems.end());
    m.warnings.clear();
    m.active = false;
    if (!m.game.empty() && cleanId(m.game) != cleanId(game)) m.problems.push_back("made for " + m.game + ", not " + game);
    if (!m.gameVersion.empty() && !satisfies(gameVersion, m.gameVersion)) m.problems.push_back("needs game version " + m.gameVersion + " (this is " + gameVersion + ")");
    if (!m.kosmos.empty() && !satisfies(KOSMOS_VERSION, m.kosmos)) m.problems.push_back("needs Kosmos " + m.kosmos + " (this is " KOSMOS_VERSION ")");
  }
  for (size_t i = 0; i < s.mods.size(); i++) {
    Mod& m = s.mods[i];
    if (!m.enabled || !m.problems.empty() || !m.stopped.empty()) continue;
    bool ok = true;
    for (auto& r : m.needs) {
      std::string id = r.substr(0, r.find('@')), want = r.find('@') == std::string::npos ? "" : r.substr(r.find('@') + 1);
      const Mod* d = nullptr;
      for (size_t k = 0; k < i; k++)
        if (s.mods[k].id == id && s.mods[k].active) d = &s.mods[k];
      if (!d) {
        bool later = false;
        for (size_t k = i + 1; k < s.mods.size(); k++) later |= s.mods[k].id == id && s.mods[k].enabled;
        m.problems.push_back(later ? "needs " + id + " loaded before it (move it up)" : "needs the mod " + r + " (enable or install it)");
        ok = false;
      } else if (!want.empty() && !satisfies(d->version, want)) {
        m.problems.push_back("needs " + id + " " + want + " (installed: " + d->version + ")");
        ok = false;
      }
    }
    for (size_t k = 0; k < i && ok; k++) {
      const Mod& o = s.mods[k];
      if (!o.active) continue;
      bool clash = std::find(m.conflicts.begin(), m.conflicts.end(), o.id) != m.conflicts.end() ||
                   std::find(o.conflicts.begin(), o.conflicts.end(), m.id) != o.conflicts.end();
      if (clash) {
        m.problems.push_back("conflicts with " + o.name + " (switch one off)");
        ok = false;
      }
    }
    m.active = ok;
  }
}

bool scriptFile(const std::string& rel) {
  return rel.ends_with(".lua") || rel.ends_with(".luau") || rel.ends_with(".so") || rel.ends_with(".dll") || rel.ends_with(".dylib");
}

// the overlay: every active mod's files at their project-relative paths (later mods win), data JSON as patches
void buildOverlay() {
  State& s = S();
  s.overlay.clear();
  s.patches.clear();
  std::unordered_map<std::string, std::string> owner;
  std::error_code ec;
  for (auto& m : s.mods) {
    if (!m.active) continue;
    for (auto it = fs::recursive_directory_iterator(m.dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec || !it->is_regular_file(ec)) continue;
      std::string rel = fs::relative(it->path(), m.dir, ec).generic_string();
      if (rel == "mod.json" || rel.rfind(".", 0) == 0 || (!m.thumb.empty() && m.dir + "/" + rel == m.thumb)) continue;
      if (scriptFile(rel) || rel == "project.json" || rel.rfind("game/", 0) == 0) continue;   // code runs as the mod (mods/<id>/...)
      if (rel.rfind("autoload/", 0) == 0 || rel.rfind("components/", 0) == 0) continue;
      if (rel.rfind("data/", 0) == 0 && rel.ends_with(".json")) {
        s.patches[rel].push_back(it->path().string());
        continue;
      }
      if (auto o = owner.find(rel); o != owner.end() && o->second != m.id) {
        for (auto& x : s.mods)
          if (x.id == o->second) x.warnings.push_back(rel + " is replaced by " + m.name + " too (it loads later and wins)");
        m.warnings.push_back(rel + " also comes from " + o->second + " (this one wins: it loads later)");
      }
      owner[rel] = m.id;
      s.overlay[rel] = it->path().string();
    }
  }
  std::lock_guard lk(s.mergeMu);
  s.merged.clear();
}

// ---- data: the game's JSON with every active mod's patch merged, in load order ---------------------------------------
void mergeInto(json& base, const json& patch) {
  if (base.is_object() && patch.is_object()) {
    for (auto& [k, v] : patch.items()) {
      if (v.is_null()) base.erase(k);
      else if (base.contains(k)) mergeInto(base[k], v);
      else base[k] = v;
    }
    return;
  }
  auto byId = [](const json& a) {
    if (!a.is_array() || a.empty()) return false;
    for (auto& x : a)
      if (!x.is_object() || !x.contains("id")) return false;
    return true;
  };
  if (base.is_array() && patch.is_array() && byId(patch) && (base.empty() || byId(base))) {
    for (auto& p : patch) {
      auto it = std::find_if(base.begin(), base.end(), [&](const json& b) { return b["id"] == p["id"]; });
      if (p.value("_remove", false)) {
        if (it != base.end()) base.erase(it);
      } else if (it != base.end()) mergeInto(*it, p);
      else base.push_back(p);
    }
    return;
  }
  base = patch;
}
std::string baseOf(const std::string& rel) {   // the game's own file for a data path (the project's, else the engine's)
  std::string p = paths::project() + "/" + rel;   // (not projectFile: that is what is being overlaid)
  if (fileExists(p)) return p;
  std::string d = paths::data(rel.substr(5));
  return fileExists(d) ? d : "";
}
std::string mergedData(const std::string& rel) {
  State& s = S();
  auto pit = s.patches.find(rel);
  if (pit == s.patches.end()) return "";
  std::string base = baseOf(rel);
  std::string stamp = base + ":" + std::to_string(fileMTime(base));
  for (auto& f : pit->second) stamp += ";" + f + ":" + std::to_string(fileMTime(f));
  std::lock_guard lk(s.mergeMu);
  auto& cached = s.merged[rel];
  if (cached.first == stamp && fileExists(cached.second)) return cached.second;
  json j = json::object();
  if (!base.empty() && !loadJson(base, j)) j = json::object();
  for (auto& f : pit->second) {
    json p;
    if (loadJson(f, p)) mergeInto(j, p);
    else KWARN("mods: %s does not read (skipped)", f.c_str());
  }
  std::string out = paths::userFile("mods/.merged/" + rel);
  std::error_code ec;
  fs::create_directories(fs::path(out).parent_path(), ec);
  saveJson(out, j);
  cached = {stamp, out};
  return out;
}

std::string overlayFor(std::string_view relv) {
  State& s = S();
  std::string rel(relv);
  if (rel.rfind("mods/", 0) == 0) {   // a mod's own files (its scripts, documents...): active mods only
    size_t e = rel.find('/', 5);
    std::string id = rel.substr(5, e == std::string::npos ? std::string::npos : e - 5);
    for (auto& m : s.mods)
      if (m.id == id && m.active) return e == std::string::npos ? m.dir : m.dir + rel.substr(e);
    return "";
  }
  if (auto it = s.overlay.find(rel); it != s.overlay.end()) return it->second;
  if (rel.rfind("data/", 0) == 0 && rel.ends_with(".json") && s.patches.count(rel)) return mergedData(rel);
  return "";
}

void activate() {
  scan();
  resolve();
  buildOverlay();
  S().dirty = false;
  int n = 0;
  for (auto& m : S().mods) n += m.active;
  KLOG("mods: %d installed, %d active%s", (int)S().mods.size(), n, n ? strf(" (%s)", [&] {
                                                                       std::string r;
                                                                       for (auto& m : S().mods)
                                                                         if (m.active) r += (r.empty() ? "" : ", ") + m.id + " " + m.version;
                                                                       return r;
                                                                     }().c_str()).c_str()
                                                                   : "");
}

// ---- the Mods page (data/ui/shell/mods.rml, controller "mods") --------------------------------------------------------
json pageModel() {
  State& s = S();
  json list = json::array();
  for (size_t i = 0; i < s.mods.size(); i++) {
    const Mod& m = s.mods[i];
    std::string state = !m.enabled ? "off" : m.active ? "on" : "problem";
    std::string notes;
    for (auto& p : m.problems) notes += (notes.empty() ? "" : " · ") + p;
    if (!m.stopped.empty()) notes += (notes.empty() ? "" : " · ") + m.stopped;
    std::string warn;
    for (auto& w : m.warnings) warn += (warn.empty() ? "" : " · ") + w;
    list.push_back({{"id", m.id}, {"name", m.name}, {"version", m.version}, {"author", m.author}, {"desc", m.description},
                    {"thumb", m.thumb}, {"enabled", m.enabled}, {"state", state}, {"notes", notes}, {"warn", warn},
                    {"first", i == 0}, {"last", i + 1 == s.mods.size()}, {"n", (int)i + 1},
                    {"origin", m.origin == "user" ? "" : m.origin}});
  }
  return json{{"list", list}, {"empty", list.empty()}, {"dirty", s.dirty}, {"folder", paths::userFile("mods")},
              {"allowed", settingsOf().value("enabled", true)}};
}
void refreshPage() { ui::setVar("mods", pageModel(), -1); }

void move(const std::string& id, int to) {   // to: the new index
  auto& v = S().mods;
  auto it = std::find_if(v.begin(), v.end(), [&](auto& m) { return m.id == id; });
  if (it == v.end()) return;
  Mod m = *it;
  v.erase(it);
  to = std::clamp(to, 0, (int)v.size());
  v.insert(v.begin() + to, m);
}
int indexOf(const std::string& id) {
  auto& v = S().mods;
  for (size_t i = 0; i < v.size(); i++)
    if (v[i].id == id) return (int)i;
  return -1;
}

// the choices, written; what would load with them (shown at once; the game takes them on Apply)
void choicesChanged() {
  State& s = S();
  saveChoices();
  // the problems the new choices would have, shown now; what runs stays as it is until Apply
  std::unordered_map<std::string, bool> act;
  for (auto& m : s.mods) act[m.id] = m.active;
  resolve();
  for (auto& m : s.mods) {
    bool would = m.active;
    m.active = act[m.id];
    if (m.enabled && !would && m.problems.empty()) m.problems.push_back("waits for its needs");
  }
  s.dirty = true;
  refreshPage();
}

void apply() {
  saveChoices();
  activate();
  lua::syncLuauComponents();   // the mods' component types before anything (their autoloads) uses them
  assets().reload();   // replaced textures, models, sounds come back from their new files
  script::reload();    // (mod scripts that went away stop; changed ones load again)
  ui::setLanguage(ui::language());   // string tables with the mods' (data/lang merged), every document again
  refreshPage();
}

void pageEvent(const ui::Event& ev) {
  if (ev.args.empty()) return;
  const std::string& a = ev.args[0];
  std::string id = ev.args.size() > 1 ? ev.args[1] : "";
  State& s = S();
  if (a == "toggle") {
    for (auto& m : s.mods)
      if (m.id == id) m.enabled = !m.enabled;
    choicesChanged();
  } else if (a == "up" || a == "down") {
    int i = indexOf(id);
    if (i >= 0) move(id, i + (a == "up" ? -1 : 1));
    choicesChanged();
  } else if (a == "apply") {
    apply();
    runCommand("shell.title");   // the world starts again with them
    ui::notify(ui::tr("mods.applied"), 3, -1);
  } else if (a == "rescan") {
    scan();
    resolve();
    s.dirty = true;
    refreshPage();
  }
}

// ---- packaging (the editor): projects/<p>/mods/<id>/ -> <id>-<version>.kmod ---------------------------------------------
bool exportMod(const std::string& id, std::string outDir, std::string& out, std::string& err) {
  std::string src = paths::project() + "/mods/" + id;
  Mod m;
  m.dir = src;
  if (!fileExists(src + "/mod.json")) return err = "no projects/" + paths::projectName() + "/mods/" + id + "/mod.json", false;
  readManifest(m);
  if (!m.problems.empty()) return err = m.problems[0], false;
  if (outDir.empty()) outDir = paths::project() + "/exports/mods";
  std::error_code ec;
  fs::create_directories(outDir, ec);
  out = outDir + "/" + m.id + "-" + m.version + ".kmod";
  fs::remove(out, ec);
  mz_zip_archive z{};
  if (!mz_zip_writer_init_file(&z, out.c_str(), 0)) return err = "cannot write " + out, false;
  bool ok = true;
  int n = 0;
  for (auto it = fs::recursive_directory_iterator(src, ec); it != fs::recursive_directory_iterator() && ok; it.increment(ec)) {
    if (ec || !it->is_regular_file(ec)) continue;
    std::string rel = fs::relative(it->path(), src, ec).generic_string();
    if (rel.rfind(".", 0) == 0 || rel.ends_with(".so") || rel.ends_with(".dll")) continue;
    std::string name = m.id + "/" + rel;
    ok = mz_zip_writer_add_file(&z, name.c_str(), it->path().string().c_str(), nullptr, 0, MZ_DEFAULT_LEVEL);
    n++;
  }
  ok = ok && mz_zip_writer_finalize_archive(&z);
  mz_zip_writer_end(&z);
  if (!ok) return err = "packing failed", false;
  KLOG("mod %s %s packed: %s (%d files)", m.id.c_str(), m.version.c_str(), out.c_str(), n);
  return true;
}
bool newMod(const std::string& idIn, std::string& err) {
  std::string id = cleanId(idIn);
  std::string dir = paths::project() + "/mods/" + id;
  if (id.empty() || paths::project().empty()) return err = "a mod needs a name and an open project", false;
  if (fileExists(dir + "/mod.json")) return err = "mods/" + id + " exists already", false;
  std::error_code ec;
  for (const char* sub : {"autoload", "components", "data/items", "ui", "assets"}) fs::create_directories(dir + "/" + sub, ec);
  bool ok = saveJson(dir + "/mod.json", json{{"id", id}, {"name", id}, {"version", "0.1.0"}, {"author", ""}, {"description", "What this mod changes."},
                                             {"game", paths::projectName()}, {"gameVersion", "*"}, {"kosmos", ">=0.1"}, {"requires", json::array()},
                                             {"conflicts", json::array()}, {"network", "required"}, {"permissions", json::array()}});
  ok &= writeFile(dir + "/autoload/" + id + ".lua", strf("-- %s: runs while the game plays (a mod's autoload, in the mod sandbox)\n"
                                                         "local Mod = {}\n\nfunction Mod:start()\n  print(\"%s is on\")\nend\n\nreturn Mod\n",
                                                         id.c_str(), id.c_str()));
  if (!ok) err = "could not write " + dir;
  return ok;
}

// ---- the CPU budget: a mod's scripts together, smoothed ms per frame -------------------------------------------------------
void cpuWatch(double) {
  State& s = S();
  if (!s.on || !engine().playing()) return;
  double budget = settingsOf().value("cpuMs", 4.0);
  lua::VM& V = lua::vm();
  for (auto& m : s.mods) {
    if (!m.active || !m.stopped.empty()) continue;
    double ms = 0;
    std::string pre = "mods/" + m.id + "/";
    for (auto& [k, f] : V.files)
      if (k.rfind(pre, 0) == 0) ms += f->msAvg;
    double now = nowSeconds();
    if (ms <= budget) {
      s.overSince.erase(m.id);
      continue;
    }
    auto [it, fresh] = s.overSince.try_emplace(m.id, now);
    if (now - it->second < 2.0) continue;
    m.stopped = strf("stopped: its scripts used %.1f ms a frame (this game allows %.1f)", ms, budget);
    for (auto& [k, f] : V.files)
      if (k.rfind(pre, 0) == 0) f->disabled = true;
    KWARN("mods: %s %s", m.name.c_str(), m.stopped.c_str());
    ui::notify(ui::tr("mods.stopped", json{{"name", m.name}}), 5, -1);
  }
}
}  // namespace

// ---- the API ----------------------------------------------------------------------------------------------------------
void startup(int argc, char** argv) {
  State& s = S();
  auto has = [&](const char* f) {
    for (int i = 1; i < argc; i++)
      if (!strcmp(argv[i], f)) return true;
    return false;
  };
  s.on = (has("--game") || has("--server") || has("--mods")) && !has("--no-mods") && settingsOf().value("enabled", true) && !paths::project().empty();
  s.folders.insert(s.folders.begin(), {paths::userFile("mods"), "user"});
  std::error_code ec;
  fs::create_directories(paths::userFile("mods"), ec);
  for (int i = 1; i + 1 < argc; i++)   // --mod-dir <dir>: more mods (tests, a store's subscribed items)
    if (!strcmp(argv[i], "--mod-dir")) s.folders.push_back({argv[i + 1], "folder"});
  if (!s.on) return;
  activate();
  paths::setProjectOverlay(overlayFor);
}

bool on() { return S().on; }
const std::vector<Mod>& list() { return S().mods; }
const Mod* find(const std::string& id) {
  for (auto& m : S().mods)
    if (m.id == id) return &m;
  return nullptr;
}

std::vector<std::string> files(const char* kind) {
  std::vector<std::string> r;
  if (!S().on) return r;
  std::error_code ec;
  for (auto& m : S().mods) {
    if (!m.active || !m.stopped.empty()) continue;
    std::string d = m.dir + "/" + kind;
    if (!fs::is_directory(d, ec)) continue;
    std::vector<std::string> v;
    for (auto& f : fs::directory_iterator(d, ec)) {
      std::string n = f.path().filename().string();
      if (n.ends_with(".lua") || n.ends_with(".luau")) v.push_back("mods/" + m.id + "/" + kind + "/" + n);
    }
    std::sort(v.begin(), v.end());
    r.insert(r.end(), v.begin(), v.end());
  }
  return r;
}

void extendDataFiles(const std::string& dir, std::vector<std::string>& out) {
  State& s = S();
  if (!s.on || s.patches.empty()) return;
  std::string pre = "data/" + dir + "/";
  std::set<std::string> names;
  for (auto& f : out) names.insert(fs::path(f).filename().string());
  // the game's files a mod patches: the merged copy instead (the project's; the engine's when the project has none)
  for (auto& f : out) {
    std::string n = fs::path(f).filename().string(), rel = pre + n;
    if (!s.patches.count(rel)) continue;
    bool projects = f.rfind(paths::project() + "/", 0) == 0;
    if (projects || !fileExists(paths::project() + "/" + rel)) f = mergedData(rel);
  }
  // files only mods have
  for (auto& [rel, srcs] : s.patches)
    if (rel.rfind(pre, 0) == 0 && rel.find('/', pre.size()) == std::string::npos && !names.count(rel.substr(pre.size()))) out.push_back(mergedData(rel));
}

std::string modOfCaller(lua_State* L) {
  lua_Debug ar;
  for (int level = 1; level < 4 && lua_getinfo(L, level, "s", &ar); level++) {
    if (!ar.source || ar.source[0] == '=' || ar.source[0] == '[') continue;   // C functions in between
    std::string src = ar.source[0] == '@' ? ar.source + 1 : ar.source;
    if (src.rfind("mods/", 0) != 0) return "";
    return src.substr(5, src.find('/', 5) - 5);
  }
  return "";
}

std::string modFilePath(lua_State* L, const std::string& mod, const std::string& p, bool write) {
  const Mod* m = find(mod);
  if (!m) luaL_error(L, "files: unknown mod '%s'", mod.c_str());
  if (p.rfind("save/", 0) == 0) {   // its save data
    std::string f = paths::userFile("modsave/" + mod + "/" + p.substr(5));
    std::error_code ec;
    if (write) fs::create_directories(fs::path(f).parent_path(), ec);
    return f;
  }
  if (write) luaL_error(L, "files: a mod writes only its save data (save/...), not '%s'", p.c_str());
  return m->dir + "/" + p;   // its own folder, read-only
}

bool httpAllowed(const std::string& mod) {
  const Mod* m = find(mod);
  return m && settingsOf().value("allowHttp", false) && std::find(m->permissions.begin(), m->permissions.end(), "http") != m->permissions.end();
}

json netList() {
  json a = json::array();
  if (!S().on) return a;
  for (auto& m : S().mods)
    if (m.active && m.network != "client") a.push_back({{"id", m.id}, {"version", m.version}, {"name", m.name}});
  return a;
}

std::string checkPeer(const std::string& theirsText) {
  json theirs = json::parse(theirsText.empty() ? "[]" : theirsText, nullptr, false);
  if (!theirs.is_array()) theirs = json::array();
  json mine = netList();
  std::vector<std::string> missing, extra, wrong;
  for (auto& m : mine) {
    std::string mid = m.value("id", "");
    auto it = std::find_if(theirs.begin(), theirs.end(), [&](const json& t) { return t.value("id", "") == mid; });
    if (it == theirs.end()) missing.push_back(m.value("name", "") + " " + m.value("version", "") + " (" + m.value("id", "") + ")");
    else if (it->value("version", "") != m.value("version", ""))
      wrong.push_back(m.value("name", "") + ": the server has " + m.value("version", "") + ", you have " + it->value("version", ""));
  }
  for (auto& t : theirs)
    if (std::none_of(mine.begin(), mine.end(), [&](const json& m) { return m.value("id", "") == t.value("id", ""); }))
      extra.push_back(t.value("name", t.value("id", "")) + " " + t.value("version", ""));
  auto join = [](const std::vector<std::string>& v) {
    std::string r;
    for (auto& x : v) r += (r.empty() ? "" : ", ") + x;
    return r;
  };
  std::string why;
  if (!missing.empty()) why += "This server uses mods you don't have: " + join(missing) + ". Install and enable them on the Mods page. ";
  if (!wrong.empty()) why += "Different mod versions: " + join(wrong) + ". ";
  if (!extra.empty()) why += "You have mods this server doesn't use: " + join(extra) + ". Switch them off on the Mods page to join. ";
  if (!why.empty()) why.pop_back();
  return why;
}

void addFolder(const std::string& dir, const std::string& origin) {
  auto& f = S().folders;
  if (std::none_of(f.begin(), f.end(), [&](auto& x) { return x.first == dir; })) f.push_back({dir, origin});
  if (S().on) {
    scan();
    resolve();
    S().dirty = true;
  }
}

void registerMods() {
  engine().addUpdateHook(cpuWatch);
  ui::onEvent("mods", pageEvent);
  uii::registerController("mods", {nullptr, [](uii::Doc*) { refreshPage(); }, nullptr});
  registerCommand("mods.list", "mods.list: installed player mods in load order: enabled, active, problems, warnings", [](auto&) {
    json r = json::array();
    for (auto& m : S().mods)
      r.push_back({{"id", m.id}, {"name", m.name}, {"version", m.version}, {"enabled", m.enabled}, {"active", m.active}, {"problems", m.problems},
                   {"warnings", m.warnings}, {"stopped", m.stopped}, {"dir", m.dir}, {"origin", m.origin}, {"network", m.network}});
    return json{{"on", S().on}, {"folder", paths::userFile("mods")}, {"dirty", S().dirty}, {"mods", r}};
  });
  registerCommand("mods.enable", "mods.enable <id> [off]: switch a mod on or off (the Mods page's toggle; mods.apply to use it)", [](auto& a) {
    if (a.size() < 2 || !find(a[1])) return json{{"error", "mods.enable <id> [off] (mods.list)"}};
    for (auto& m : S().mods)
      if (m.id == a[1]) m.enabled = !(a.size() > 2 && a[2] == "off");
    choicesChanged();
    return json{{"id", a[1]}, {"enabled", find(a[1])->enabled}, {"problems", find(a[1])->problems}};
  });
  registerCommand("mods.order", "mods.order <id> <up|down|index>: the load order (later mods win)", [](auto& a) {
    if (a.size() < 3 || indexOf(a[1]) < 0) return json{{"error", "mods.order <id> <up|down|index>"}};
    int i = indexOf(a[1]);
    move(a[1], a[2] == "up" ? i - 1 : a[2] == "down" ? i + 1 : std::atoi(a[2].c_str()));
    choicesChanged();
    json o = json::array();
    for (auto& m : S().mods) o.push_back(m.id);
    return json{{"order", o}};
  });
  registerCommand("mods.apply", "mods.apply [notitle]: load the chosen mods now (data, files, scripts) and start the world again", [](auto& a) {
    if (!S().on) return json{{"error", "mods are off in this run (the game: --game, an exported build, or --mods)"}};
    apply();
    if (!(a.size() > 1 && a[1] == "notitle")) runCommand("shell.title");
    json act = json::array();
    for (auto& m : S().mods)
      if (m.active) act.push_back(m.id);
    return json{{"active", act}, {"_deferFrames", 6}};
  });
  registerCommand("mods.install", "mods.install <.kmod|.zip|folder>: copy a mod into the player's mods folder", [](auto& a) {
    if (a.size() < 2 || !fileExists(a[1])) return json{{"error", "mods.install <file|folder>"}};
    std::error_code ec;
    fs::path src(a[1]), to = fs::path(paths::userFile("mods")) / src.filename();
    fs::copy(src, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) return json{{"error", ec.message()}};
    scan();
    resolve();
    S().dirty = true;
    refreshPage();
    return json{{"installed", to.string()}};
  });
  registerCommand("mods.folder", "mods.folder <dir> [label]: another folder of mods (a store's subscribed items)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "mods.folder <dir> [label]"}};
    addFolder(a[1], a.size() > 2 ? a[2] : "folder");
    return json{{"folders", S().folders.size()}};
  });
  registerCommand("mod.new", "mod.new <id>: a new mod in the project's mods/<id>/ (manifest, an autoload, folders); Project > Export Mod packs it", [](auto& a) {
    std::string err;
    if (a.size() < 2 || !newMod(a[1], err)) return json{{"error", a.size() < 2 ? "mod.new <id>" : err}};
    return json{{"created", "mods/" + cleanId(a[1])}};
  });
  registerCommand("mod.export", "mod.export <id> [out dir]: pack the project's mods/<id>/ into <id>-<version>.kmod (default: exports/mods/)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "mod.export <id> [out dir]"}};
    std::string out, err;
    if (!exportMod(a[1], a.size() > 2 ? a[2] : "", out, err)) return json{{"error", err}};
    return json{{"file", out}};
  });
}

// the editor's Project menu: Export Mod (editor.cpp calls it inside its Project menu)
void editorMenu() {
  if (!ImGui::BeginMenu("Export Mod")) return;
  std::error_code ec;
  std::string dir = paths::project() + "/mods";
  bool any = false;
  if (fs::is_directory(dir, ec))
    for (auto& d : fs::directory_iterator(dir, ec)) {
      if (!fs::exists(d.path() / "mod.json", ec)) continue;
      any = true;
      std::string id = d.path().filename().string();
      if (ImGui::MenuItem(("Pack " + id).c_str())) {
        std::string out, err;
        if (exportMod(id, "", out, err)) toast("Mod packed: " + out, 1);
        else toast("Export Mod: " + err, 3);
      }
    }
  if (!any) ImGui::TextDisabled("No mods in this project yet (mods/<id>/mod.json)");
  ImGui::Separator();
  static char name[64] = "mymod";
  ImGui::SetNextItemWidth(140);
  ImGui::InputText("##newmod", name, sizeof name);
  ImGui::SameLine();
  if (ImGui::Button("New mod")) {
    std::string err;
    if (newMod(name, err)) toast("Made mods/" + cleanId(name) + ": test it with the game's Mods page", 1);
    else toast(err, 3);
  }
  ImGui::EndMenu();
}

}  // namespace kosmos::mods
