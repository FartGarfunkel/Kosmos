// addons.cpp: project add-ons (addons.h): the folder scan, enabling per project, the Add-ons panel, the template and
// the addon.* commands. What an enabled add-on brings is picked up where each kind lives: its scripts by the Script
// behaviour list and the resolver (script.cpp), components by script_components.cpp, tools and autoloads by
// script_tools.cpp, files by the Assets panel (editor_assets.cpp). Ideas after Godot's plugins (a folder + a manifest,
// enabled per project); the code is Kosmos's own.
#include "addons.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"

namespace kosmos::addons {

namespace {
namespace fs = std::filesystem;
struct State {
  std::vector<Addon> list;
  std::string project, signature;
  double nextScan = 0;
  u64 version = 1;
  std::string newId;
};
State& S() {
  static State s;
  return s;
}

std::vector<std::string> enabledIds() {
  std::vector<std::string> r;
  if (auto a = engine().project.find("addons"); a != engine().project.end() && a->is_array())
    for (auto& x : *a)
      if (x.is_string()) r.push_back(x.get<std::string>());
  return r;
}

// every file under addons/, with its time: a change rescans
std::string signature() {
  std::string sig;
  std::error_code ec;
  std::string base = paths::projectFile("addons");
  if (paths::project().empty() || !fs::is_directory(base, ec)) return sig;
  for (auto it = fs::recursive_directory_iterator(base, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (it->is_regular_file(ec)) sig += it->path().string() + ":" + std::to_string(fileMTime(it->path().string())) + ";";
  }
  for (auto& id : enabledIds()) sig += "+" + id;
  return sig;
}

void scan() {
  State& s = S();
  s.list.clear();
  std::error_code ec;
  std::string base = paths::projectFile("addons");
  if (paths::project().empty() || !fs::is_directory(base, ec)) return;
  auto on = enabledIds();
  std::vector<fs::path> dirs;
  for (auto& d : fs::directory_iterator(base, ec))
    if (d.is_directory(ec) && d.path().filename().string()[0] != '.') dirs.push_back(d.path());
  std::sort(dirs.begin(), dirs.end());
  for (auto& d : dirs) {
    Addon a;
    a.id = d.filename().string();
    a.dir = d.string();
    a.rel = "addons/" + a.id;
    json m;
    std::string mf = a.dir + "/addon.json";
    if (!fileExists(mf)) a.error = "no addon.json";
    else if (!loadJson(mf, m) || !m.is_object()) a.error = "addon.json does not read (JSON object expected)";
    if (!m.is_object()) m = json::object();
    a.name = m.value("name", a.id);
    a.version = m.value("version", std::string());
    a.author = m.value("author", std::string());
    a.description = m.value("description", std::string());
    a.enabled = std::find(on.begin(), on.end(), a.id) != on.end();
    auto files = [&](const char* sub, std::vector<std::string>& out, bool lua) {
      std::string root = a.dir + "/" + sub;
      if (!fs::is_directory(root, ec)) return;
      for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec || !it->is_regular_file(ec)) continue;
        std::string f = it->path().string();
        if (lua && !(f.ends_with(".lua") || f.ends_with(".luau"))) continue;
        out.push_back(a.rel + "/" + fs::relative(it->path(), a.dir, ec).generic_string());
      }
      std::sort(out.begin(), out.end());
    };
    files("scripts", a.scripts, true);
    files("components", a.components, true);
    files("tools", a.tools, true);
    files("autoload", a.autoloads, true);
    files("assets", a.assets, false);
    for (auto& x : m.value("autoload", json::array()))
      if (x.is_string()) a.autoloads.push_back(a.rel + "/" + x.get<std::string>());
    s.list.push_back(std::move(a));
  }
}

void refresh(bool force = false) {
  State& s = S();
  double t = nowSeconds();
  if (!force && s.project == paths::project() && t < s.nextScan) return;
  s.nextScan = t + 1.0;
  std::string sig = signature();
  if (!force && s.project == paths::project() && sig == s.signature) return;
  s.project = paths::project();
  s.signature = sig;
  scan();
  s.version++;
}

std::string titleOf(const std::string& id) {   // "health-bars" -> "HealthBars"
  std::string r;
  bool up = true;
  for (char c : id) {
    if (!isalnum((unsigned char)c)) {
      up = true;
      continue;
    }
    r += up ? (char)toupper((unsigned char)c) : c;
    up = false;
  }
  return r.empty() ? "Addon" : r;
}
}  // namespace

const std::vector<Addon>& list() {
  refresh();
  return S().list;
}
const Addon* find(const std::string& id) {
  for (auto& a : list())
    if (a.id == id) return &a;
  return nullptr;
}
bool enabled(const std::string& id) {
  const Addon* a = find(id);
  return a && a->enabled;
}
bool allowed(const std::string& rel) {
  if (rel.rfind("addons/", 0) != 0) return true;
  std::string id = rel.substr(7, rel.find('/', 7) - 7);
  return enabled(id);
}
std::vector<std::string> enabledFiles(const char* kind) {
  std::vector<std::string> r;
  for (auto& a : list()) {
    if (!a.enabled) continue;
    const auto& v = !strcmp(kind, "scripts") ? a.scripts : !strcmp(kind, "components") ? a.components : !strcmp(kind, "tools") ? a.tools
                    : !strcmp(kind, "autoload") ? a.autoloads : a.assets;
    r.insert(r.end(), v.begin(), v.end());
  }
  return r;
}
std::vector<std::string> allFiles(const char* kind) {
  std::vector<std::string> r;
  for (auto& a : list()) {
    const auto& v = !strcmp(kind, "components") ? a.components : !strcmp(kind, "scripts") ? a.scripts : !strcmp(kind, "tools") ? a.tools
                    : !strcmp(kind, "autoload") ? a.autoloads : a.assets;
    r.insert(r.end(), v.begin(), v.end());
  }
  return r;
}
u64 version() {
  refresh();
  return S().version;
}

bool setEnabled(const std::string& id, bool on, std::string* err) {
  refresh(true);
  if (!find(id)) {
    if (err) *err = "no add-on '" + id + "' in addons/";
    return false;
  }
  // only the "addons" key of project.json changes (other unsaved Project Settings edits stay unsaved)
  json pj;
  std::string pf = paths::projectFile("project.json");
  if (!loadJson(pf, pj) || !pj.is_object()) pj = json::object();
  std::vector<std::string> ids = enabledIds();
  std::erase(ids, id);
  if (on) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  pj["addons"] = ids;
  engine().project["addons"] = ids;
  if (!saveJson(pf, pj)) {
    if (err) *err = "cannot write project.json";
    return false;
  }
  refresh(true);
  KLOG("add-on %s %s", id.c_str(), on ? "enabled" : "disabled");
  return true;
}

bool create(const std::string& idIn, std::string& err) {
  std::string id;
  for (char c : idIn) id += isalnum((unsigned char)c) || c == '_' || c == '-' ? (char)tolower((unsigned char)c) : '-';
  if (id.empty() || paths::project().empty()) {
    err = "an add-on needs a name and an open project";
    return false;
  }
  std::string dir = paths::projectFile("addons/" + id);
  if (fileExists(dir + "/addon.json")) {
    err = "addons/" + id + " exists already";
    return false;
  }
  std::string T = titleOf(id);
  std::error_code ec;
  for (const char* sub : {"scripts", "components", "tools", "assets"}) fs::create_directories(dir + "/" + sub, ec);
  bool ok = saveJson(dir + "/addon.json", json{{"name", T}, {"version", "0.1.0"}, {"author", ""},
                                               {"description", "What this add-on does. It brings the " + T + " component, a spin behaviour and a tool."},
                                               {"autoload", json::array()}});
  ok &= writeFile(dir + "/components/" + id + ".lua",
                  strf("-- %s: moves its entity up and down while playing. An add-on component: the file declares a component\n"
                       "-- type (Add Component > Add-on: %s); its props are the fields the Inspector shows and scenes save.\n"
                       "local %s = {\n"
                       "  component = \"%s\",\n"
                       "  help = \"Moves its entity up and down while playing\",\n"
                       "  props = { height = 0.5, speed = 1.0, active = true },\n"
                       "  propInfo = {\n"
                       "    height = { min = 0, max = 5, tip = \"metres up and down\" },\n"
                       "    speed = { min = 0, max = 10, tip = \"cycles per second\" },\n"
                       "  },\n"
                       "}\n\n"
                       "function %s:start()\n"
                       "  self.base = self.entity.position\n"
                       "  self.t = 0\n"
                       "end\n\n"
                       "function %s:update(dt)\n"
                       "  if not self.props.active then return end\n"
                       "  self.t += dt\n"
                       "  self.entity.position = self.base + vec3(0, math.sin(self.t * self.props.speed * 2 * math.pi) * self.props.height, 0)\n"
                       "end\n\n"
                       "return %s\n",
                       T.c_str(), T.c_str(), T.c_str(), T.c_str(), T.c_str(), T.c_str(), T.c_str()));
  ok &= writeFile(dir + "/scripts/" + id + "_spin.lua",
                  strf("-- %s spin: a behaviour this add-on brings (Script > Behaviour). Turns its entity round its up axis.\n"
                       "local Spin = { props = { degreesPerSecond = 90 } }\n\n"
                       "function Spin:update(dt)\n"
                       "  self.entity:rotate(vec3(0, 1, 0), self.props.degreesPerSecond * dt)\n"
                       "end\n\n"
                       "return Spin\n",
                       T.c_str()));
  ok &= writeFile(dir + "/tools/" + id + "_tool.lua",
                  strf("-- Gives the selected entities a %s component (one undo step).\n"
                       "local Tool = { name = \"Add %s to the selection\" }\n\n"
                       "function Tool:run()\n"
                       "  local n = 0\n"
                       "  for _, e in editor.selection() do\n"
                       "    if not e:has(\"%s\") then e:add(\"%s\"); n += 1 end\n"
                       "  end\n"
                       "  editor.toast(\"%s added to \" .. n .. \" entities\", \"ok\")\n"
                       "end\n\n"
                       "return Tool\n",
                       T.c_str(), T.c_str(), T.c_str(), T.c_str(), T.c_str()));
  ok &= writeFile(dir + "/assets/README.md", "Put this add-on's models, textures, sounds and prefabs here: the Assets panel shows them while it is enabled.\n");
  if (!ok) err = "could not write addons/" + id;
  refresh(true);
  return ok;
}

void registerAddons() {
  registerCommand("addon.list", "addon.list: the project's add-ons (addons/<id>/addon.json): enabled, what each brings", [](auto&) {
    json r = json::array();
    for (auto& a : list())
      r.push_back({{"id", a.id}, {"name", a.name}, {"version", a.version}, {"enabled", a.enabled}, {"error", a.error}, {"scripts", a.scripts},
                   {"components", a.components}, {"tools", a.tools}, {"autoload", a.autoloads}, {"assets", a.assets.size()}});
    return r;
  });
  registerCommand("addon.info", "addon.info <id>: one add-on's manifest and contents", [](auto& a) {
    const Addon* x = a.size() > 1 ? find(a[1]) : nullptr;
    if (!x) return json{{"error", "no such add-on (addon.list)"}};
    json m;
    loadJson(x->dir + "/addon.json", m);
    return json{{"id", x->id}, {"dir", x->rel}, {"enabled", x->enabled}, {"manifest", m}, {"scripts", x->scripts}, {"components", x->components},
                {"tools", x->tools}, {"autoload", x->autoloads}, {"assets", x->assets}};
  });
  registerCommand("addon.enable", "addon.enable <id> [off]: switch an add-on on (or off) for this project (project.json \"addons\")", [](auto& a) {
    if (a.size() < 2) return json{{"error", "addon.enable <id> [off]"}};
    std::string err;
    bool on = !(a.size() > 2 && (a[2] == "off" || a[2] == "0"));
    if (!setEnabled(a[1], on, &err)) return json{{"error", err}};
    return json{{"id", a[1]}, {"enabled", on}, {"_deferFrames", 3}};
  });
  registerCommand("addon.new", "addon.new <id>: a new add-on in addons/<id> (manifest, a Luau component, a behaviour, a tool); then addon.enable", [](auto& a) {
    if (a.size() < 2) return json{{"error", "addon.new <id>"}};
    std::string err;
    if (!create(a[1], err)) return json{{"error", err}};
    return json{{"created", "addons/" + a[1]}};
  });
  editorAddPanel(
      "Add-ons",
      [] {
        State& s = S();
        const auto& all = list();
        ImGui::TextDisabled("addons/<name>/ in the project: addon.json + scripts/ components/ tools/ autoload/ assets/");
        ImGui::SetNextItemWidth(180);
        ImGui::InputTextWithHint("##newid", "new add-on name", &s.newId);
        ImGui::SameLine();
        ImGui::BeginDisabled(s.newId.empty());
        if (ImGui::Button("New add-on")) {
          std::string err;
          if (create(s.newId, err)) {
            toast("Add-on addons/" + s.newId + " made: enable it below", 1);
            s.newId.clear();
          } else toast(err, 3);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Rescan")) refresh(true);
        ImGui::Separator();
        if (all.empty()) ImGui::TextDisabled("This project has no add-ons yet.");
        for (auto& a : all) {
          ImGui::PushID(a.id.c_str());
          bool on = a.enabled;
          if (ImGui::Checkbox("##on", &on)) {
            std::string err;
            if (!setEnabled(a.id, on, &err)) toast(err, 3);
            ImGui::PopID();
            break;   // (the list was rebuilt)
          }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip(on ? "Enabled for this project: click to switch it off" : "Off: click to enable it for this project");
          ImGui::SameLine();
          ImGui::Text("%s", a.name.c_str());
          ImGui::SameLine();
          ImGui::TextDisabled("%s%s%s", a.version.c_str(), a.author.empty() ? "" : "  by ", a.author.c_str());
          ImGui::Indent(ImGui::GetFrameHeight() + 8);
          if (!a.description.empty()) ImGui::TextWrapped("%s", a.description.c_str());
          if (!a.error.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", a.error.c_str());
          ImGui::TextDisabled("%d component%s, %d script%s, %d tool%s, %d autoload%s, %d asset%s  (%s)", (int)a.components.size(),
                              a.components.size() == 1 ? "" : "s", (int)a.scripts.size(), a.scripts.size() == 1 ? "" : "s", (int)a.tools.size(),
                              a.tools.size() == 1 ? "" : "s", (int)a.autoloads.size(), a.autoloads.size() == 1 ? "" : "s", (int)a.assets.size(),
                              a.assets.size() == 1 ? "" : "s", a.rel.c_str());
          if (ImGui::SmallButton("Manifest")) openDoc(a.dir + "/addon.json");
          for (auto& c : a.components) {
            ImGui::SameLine();
            if (ImGui::SmallButton(c.substr(c.find_last_of('/') + 1).c_str())) openDoc(paths::projectFile(c));
          }
          ImGui::Unindent(ImGui::GetFrameHeight() + 8);
          ImGui::Separator();
          ImGui::PopID();
        }
      },
      "Project");
}

}  // namespace kosmos::addons
