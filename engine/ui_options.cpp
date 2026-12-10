// ui_options.cpp: player settings (options.h): the schema (data/settings_schema.json + the project's), values in the
// user's settings.json, appliers (graphics preset, window, audio buses, input, language, accessibility), and the C++
// side of the Options screen (data/ui/shell/options.rml, controller="options"): pages, search, rows, left/right to
// change, per-row reset, press-to-bind with clash warnings, the controller setup wizard (padsetup.rml) and stick
// calibration (calibrate.rml). Capture, clash and wizard flows after DokuQuest's src/ui/options.cpp (the owner's own).
#include <SDL.h>
#include <glad/gl.h>

#include <algorithm>
#include <filesystem>

#include "audio.h"
#include "options.h"
#include "ui_internal.h"

namespace kosmos {
namespace uii {

// ---- the schema ---------------------------------------------------------------------------------------------------
struct OptState {
  json schema = json::object();
  std::unordered_map<std::string, size_t> index;   // id -> settings[] position
  std::vector<std::pair<std::string, i64>> files;  // watched schema files
  double nextPoll = 0;
  bool applied = false, dirty = false;
  double saveAt = 0;
  struct Change { std::string id; std::function<void(const json&)> fn; u64 epoch; };
  std::vector<Change> handlers;
  bool inPreset = false;
};
static OptState& O() {
  static OptState o;
  return o;
}

static std::string trS(const json& j) {   // a label/tip: a language key or plain text
  if (!j.is_string()) return "";
  return ui::tr(j.get<std::string>());
}

static void loadSchema() {
  OptState& o = O();
  json pages = json::array(), list = json::array();
  std::set<std::string> removed;
  o.files.clear();
  for (const std::string& f : {paths::data("settings_schema.json"), paths::project().empty() ? std::string() : paths::projectFile("data/settings_schema.json")}) {
    if (f.empty()) continue;
    o.files.push_back({f, fileMTime(f)});
    json j;
    if (!fileExists(f) || !loadJson(f, j) || !j.is_object()) continue;
    for (auto& p : j.value("pages", json::array())) {
      bool dup = false;
      for (auto& q : pages) dup |= q.value("id", "") == p.value("id", "");
      if (!dup) pages.push_back(p);
    }
    for (auto& r : j.value("remove", json::array()))
      if (r.is_string()) removed.insert(r.get<std::string>());
    for (auto& s : j.value("settings", json::array())) {
      if (!s.is_object() || !s.contains("id")) continue;
      bool replaced = false;
      for (auto& x : list)
        if (x["id"] == s["id"]) x = s, replaced = true;
      if (!replaced) list.push_back(s);
    }
  }
  json kept = json::array();
  for (auto& s : list)
    if (!removed.count(s["id"].get<std::string>())) kept.push_back(s);
  o.schema = {{"pages", pages}, {"settings", kept}};
  o.index.clear();
  for (size_t i = 0; i < kept.size(); i++) o.index[kept[i]["id"].get<std::string>()] = i;
  KLOG("options: %d settings on %d pages", (int)kept.size(), (int)pages.size());
}

static json* settingsPath(const std::string& key, bool create) {
  json* cur = &settings();
  size_t a = 0;
  for (;;) {
    size_t d = key.find('.', a);
    std::string part = key.substr(a, d == std::string::npos ? std::string::npos : d - a);
    if (!cur->is_object()) {
      if (!create) return nullptr;
      *cur = json::object();
    }
    auto it = cur->find(part);
    if (it == cur->end()) {
      if (!create) return nullptr;
      cur = &(*cur)[part];
    } else cur = &*it;
    if (d == std::string::npos) return cur;
    a = d + 1;
  }
}
static void eraseSettingsPath(const std::string& key) {   // (erased, not null: settings().value(k, def) throws on null)
  size_t dot = key.rfind('.');
  json* parent = dot == std::string::npos ? &settings() : settingsPath(key.substr(0, dot), false);
  if (parent && parent->is_object()) parent->erase(dot == std::string::npos ? key : key.substr(dot + 1));
}
static std::string keyOf(const json& s) { return s.value("key", s.value("id", std::string())); }

// ---- graphics: presets and the GPU guess ------------------------------------------------------------------------------
// The GPU table is DokuQuest's launcher/options.cpp suggestForGpu (the owner's own), mapped to Kosmos's presets.
static std::string guessPreset(std::string& why) {
  const char* rn = (const char*)glGetString(GL_RENDERER);
  const char* vn = (const char*)glGetString(GL_VENDOR);
  std::string r = std::string(rn ? rn : "") + " " + (vn ? vn : "");
  std::transform(r.begin(), r.end(), r.begin(), ::tolower);
  auto has = [&](const char* s) { return r.find(s) != std::string::npos; };
  auto numAfter = [&](const char* key) -> int {
    size_t p = r.find(key);
    if (p == std::string::npos) return -1;
    p += strlen(key);
    while (p < r.size() && !std::isdigit((unsigned char)r[p])) {
      if (std::isalpha((unsigned char)r[p])) return -1;
      p++;
    }
    return p < r.size() ? atoi(r.c_str() + p) : -1;
  };
  if (has("llvmpipe") || has("softpipe") || has("swiftshader") || has("software") || has("swrast")) return why = "software drawing", "low";
  if (has("mali") || has("adreno") || has("powervr") || has("videocore") || has("v3d") || has("panfrost")) return why = "a small ARM graphics chip", "low";
  if (has("intel")) {
    if (has("arc")) return why = "Intel Arc", "high";
    if (has("iris xe") || has("xe graphics")) return why = "Intel Iris Xe", "medium";
    return why = "Intel graphics in the processor", "low";
  }
  if (has("nvidia") || has("geforce") || has("quadro")) {
    int rtx = numAfter("rtx"), gtx = numAfter("gtx");
    if (rtx >= 3000) return why = "a recent NVIDIA RTX", "ultra";
    if (rtx > 0) return why = "an NVIDIA RTX", "high";
    if (gtx >= 1000) return why = "an NVIDIA GTX", gtx >= 1060 && gtx < 1600 ? "high" : "medium";
    if (gtx > 0) return why = "an older NVIDIA GTX", "medium";
    return why = "an NVIDIA card", "medium";
  }
  if (has("amd") || has("radeon") || has("ati ")) {
    int rx = numAfter("rx");
    if (rx >= 6000) return why = "a recent AMD Radeon RX", rx >= 6700 ? "ultra" : "high";
    if (rx >= 5000 || has("vega 56") || has("vega 64")) return why = "an AMD Radeon RX", "high";
    if (rx >= 400) return why = "an AMD Radeon RX 400/500", "medium";
    return why = "AMD graphics", "low";
  }
  if (has("apple")) return why = "Apple graphics", "medium";
  return why = "unknown graphics", "medium";
}

struct Preset { const char* name; float scale; const char* shadows; bool bloom, fxaa; };
static const Preset kPresets[] = {{"low", 0.75f, "low", false, true}, {"medium", 1.0f, "medium", true, true},
                                  {"high", 1.0f, "high", true, true}, {"ultra", 1.0f, "ultra", true, true}};

static void applyGraphics() {
  RenderSettings& rs = engine().rs;
  std::string sh = options::get("graphics.shadows").get<std::string>();
  rs.shadows = sh != "off";
  rs.shadowRes = sh == "low" ? 1024 : sh == "medium" ? 1536 : sh == "ultra" ? 4096 : 2048;
  rs.shadowDistance = sh == "low" ? 60.f : sh == "medium" ? 100.f : sh == "ultra" ? 250.f : 150.f;
  rs.terrainShadowCascades = sh == "low" ? 1 : sh == "medium" ? 2 : 4;
  rs.bloom = options::get("graphics.bloom").get<bool>();
  rs.fxaa = options::get("graphics.fxaa").get<bool>();
}
static void applyWindow() {
  Engine& en = engine();
  if (en.headless || !en.window.sdl()) return;
  bool fs = options::get("graphics.window") == "fullscreen";
  if (fs != en.window.fullscreen()) en.window.setFullscreen(fs);
}

static void writeValue(const json& s, const json& v) {
  json* p = settingsPath(keyOf(s), true);
  if (p) *p = v;
  O().dirty = true;
  O().saveAt = nowSeconds() + 0.6;
}

static void writeId(const std::string& id, const json& v) {
  if (const json* s = options::find(id)) writeValue(*s, v);
}

// a setting's default; for settings the graphics preset sets, the preset's value (unless it is Custom)
static json presetDefault(const json& s) {
  json def = s.value("default", json());
  if (!s.value("preset", false)) return def;
  json pj = options::get("graphics.preset");
  std::string p = pj.is_string() ? pj.get<std::string>() : "custom";
  if (p == "auto") {
    std::string why;
    p = guessPreset(why);
  }
  std::string id = s.value("id", "");
  for (auto& pr : kPresets)
    if (p == pr.name) {
      if (id == "graphics.resolutionScale") return pr.scale;
      if (id == "graphics.shadows") return pr.shadows;
      if (id == "graphics.bloom") return pr.bloom;
      if (id == "graphics.fxaa") return pr.fxaa;
    }
  return def;
}

static void applyPreset(const std::string& name) {
  std::string p = name;
  if (p == "auto") {
    std::string why;
    p = guessPreset(why);
  }
  for (auto& pr : kPresets)
    if (p == pr.name) {
      O().inPreset = true;
      options::set("graphics.resolutionScale", pr.scale);
      options::set("graphics.shadows", pr.shadows);
      options::set("graphics.bloom", pr.bloom);
      options::set("graphics.fxaa", pr.fxaa);
      O().inPreset = false;
    }
}

static int busOf(const std::string& id) {   // "audio.volume.music" -> the bus
  std::string b = id.substr(id.rfind('.') + 1);
  for (int i = 0; i < (int)AudioBus::Count; i++)
    if (b == audioBusName((AudioBus)i)) return i;
  return -1;
}

static void apply(const std::string& id, const json& v, bool startup) {
  Engine& en = engine();
  if (const json* s = options::find(id); s && s->contains("uiVar") && (*s)["uiVar"].is_string())   // a setting that drives the UI model
    ui::setVar((*s)["uiVar"].get<std::string>(), v, -1);
  if (id == "language") {
    if (v.is_string() && v.get<std::string>() != ui::language()) S().pending.push_back({"lang", v.get<std::string>()});
  } else if (id == "graphics.preset") {
    if (!startup && v.is_string() && v != "custom") applyPreset(v.get<std::string>());
  } else if (id.rfind("graphics.", 0) == 0) {
    if (id == "graphics.window") {
      if (!startup || en.mode == Mode::Game) applyWindow();
    } else if (!startup || en.mode == Mode::Game) applyGraphics();   // (the editor keeps its own render settings)
  } else if (id == "vsync") {
    if (!en.headless && en.window.sdl()) en.window.setVsync(v.is_boolean() && v.get<bool>());
  } else if (id.rfind("audio.volume.", 0) == 0) {
    int b = busOf(id);
    if (b >= 0 && v.is_number()) audio::setBusVolume((AudioBus)b, v.get<float>());
  } else if (id == "mouseSensitivity" || id.rfind("input.", 0) == 0) {
    en.input.loadConfig();
  } else if (id == "access.textScale") {
    setTextScale(v.is_number() ? v.get<float>() : 1.0f);
  } else if (id == "playerName") {
    std::string n = v.is_string() ? v.get<std::string>() : "Player";
    std::erase(n, '"');
    if (!n.empty()) runCommand("net.name \"" + n + "\"");
  }
}

static bool validate(const json& s, const json& in, json& out) {
  std::string t = s.value("type", "");
  if (t == "bool") {
    if (in.is_boolean()) out = in;
    else if (in.is_number()) out = in.get<double>() != 0;
    else if (in.is_string()) out = in == "true" || in == "1" || in == "on";
    else return false;
    return true;
  }
  if (t == "range") {
    double v;
    if (in.is_number()) v = in.get<double>();
    else if (in.is_string()) v = atof(in.get<std::string>().c_str());
    else return false;
    double lo = s.value("min", 0.0), hi = s.value("max", 1.0), st = s.value("step", 0.0);
    v = std::clamp(v, lo, hi);
    if (st > 0) v = std::clamp(lo + std::round((v - lo) / st) * st, lo, hi);
    if (s.value("format", "") == "int") out = (int64_t)std::llround(v);
    else out = std::round(v * 10000) / 10000;
    return true;
  }
  if (t == "choice") {
    if (s.value("choices", json()) == "languages") {
      auto l = ui::languages();
      if (in.is_string() && std::find(l.begin(), l.end(), in.get<std::string>()) != l.end()) return out = in, true;
      return false;
    }
    for (auto& c : s.value("choices", json::array())) {
      json cv = c.is_object() ? c.value("value", json()) : c;
      if (cv == in || (cv.is_number() && in.is_number() && std::abs(cv.get<double>() - in.get<double>()) < 1e-6) ||
          (cv.is_number() && in.is_string() && std::abs(cv.get<double>() - atof(in.get<std::string>().c_str())) < 1e-6)) {
        out = cv;
        return true;
      }
    }
    return false;
  }
  if (t == "text") {
    std::string v = in.is_string() ? in.get<std::string>() : in.dump();
    size_t n = s.value("maxLength", 64);
    if (v.size() > n) v.resize(n);
    out = v;
    return true;
  }
  return false;
}

// ---- module-tagged change handlers (dropped with the game module, like ui::onEvent's) ---------------------------------
struct OptSentinel {
  u64 epoch;
  ~OptSentinel() {
    u64 ep = epoch;
    std::erase_if(O().handlers, [ep](auto& h) { return h.epoch == ep; });
  }
};
static std::weak_ptr<OptSentinel> g_optSentinel;
static u64 g_optEpoch = 0;
static u64 optEpoch() {
  if (currentModule() == 0) return 0;
  if (auto s = g_optSentinel.lock()) return s->epoch;
  auto s = std::make_shared<OptSentinel>();
  s->epoch = ++g_optEpoch;
  g_optSentinel = s;
  engine().addUpdateHook([s](double) {});
  return s->epoch;
}

static void refreshScreens();

}  // namespace uii

// ---- the options:: API ------------------------------------------------------------------------------------------------
namespace options {
using namespace uii;

const json& schema() {
  if (O().schema.empty()) loadSchema();
  return O().schema;
}
const json* find(const std::string& id) {
  schema();
  auto it = O().index.find(id);
  return it == O().index.end() ? nullptr : &O().schema["settings"][it->second];
}
json get(const std::string& id) {
  const json* s = find(id);
  if (!s) {
    json* p = settingsPath(id, false);
    return p ? *p : json();
  }
  json* p = settingsPath(keyOf(*s), false);
  json def = s->value("default", json());
  if (!p || p->is_null()) return def;
  json out;
  return validate(*s, *p, out) ? out : def;
}
bool set(const std::string& id, const json& value) {
  const json* s = find(id);
  if (!s) return false;
  json v;
  if (!validate(*s, value, v)) return false;
  json before = get(id);
  writeValue(*s, v);
  apply(id, v, false);
  if (s->value("preset", false) && !O().inPreset && before != v) writeId("graphics.preset", "custom");
  if (before != v) {
    std::vector<std::function<void(const json&)>> fns;
    for (auto& h : O().handlers)
      if (h.id == id || h.id == "*") fns.push_back(h.fn);
    for (auto& fn : fns) fn(v);
  }
  refreshScreens();
  return true;
}
bool isDefault(const std::string& id) {
  const json* s = find(id);
  return !s || get(id) == presetDefault(*s);
}

// ---- split-screen players' own values (settings "localPlayers"/"<n>"/<key>) ------------------------------------------
bool perPlayer(const std::string& id) {
  const json* s = find(id);
  return s && s->value("player", false);
}
static std::string playerKey(const json& s, int player) { return "localPlayers." + std::to_string(player + 1) + "." + keyOf(s); }
json get(const std::string& id, int player) {
  if (player <= 0 || !perPlayer(id)) return get(id);
  const json* s = find(id);
  json* p = settingsPath(playerKey(*s, player), false);
  json def = s->value("default", json());   // (their own default, not player 1's choice)
  json out;
  return p && !p->is_null() && validate(*s, *p, out) ? out : def;
}
bool set(const std::string& id, const json& value, int player) {
  if (player <= 0) return set(id, value);
  if (!perPlayer(id)) return false;
  const json* s = find(id);
  json v;
  if (!validate(*s, value, v)) return false;
  if (json* p = settingsPath(playerKey(*s, player), true)) *p = v;
  O().dirty = true;
  O().saveAt = nowSeconds() + 0.6;
  if (id.rfind("input.", 0) == 0) engine().input.loadConfig();
  refreshScreens();
  return true;
}
void reset(const std::string& id, int player) {
  if (player <= 0) return reset(id);
  if (id == "all" || id == "*") {
    for (auto& s : schema()["settings"])
      if (s.value("player", false)) eraseSettingsPath(playerKey(s, player));
    for (auto& a : actions().names())
      if (actions().mode(a, player) != actions().info(a).mode) actions().setMode(a, "", player);
    O().dirty = true;
    O().saveAt = nowSeconds();
    engine().input.loadConfig();
    refreshScreens();
    return;
  }
  if (!perPlayer(id)) return;
  eraseSettingsPath(playerKey(*find(id), player));
  O().dirty = true;
  O().saveAt = nowSeconds() + 0.6;
  if (id.rfind("input.", 0) == 0) engine().input.loadConfig();
  refreshScreens();
}
bool isDefault(const std::string& id, int player) {
  if (player <= 0 || !perPlayer(id)) return isDefault(id);
  return get(id, player) == find(id)->value("default", json());
}
void reset(const std::string& id) {
  if (id == "all" || id == "*") {
    for (auto& s : schema()["settings"]) {
      std::string t = s.value("type", "");
      if (t == "command" || t == "bindings" || t == "modes") continue;
      eraseSettingsPath(keyOf(s));
    }
    for (auto& a : actions().names())
      if (actions().mode(a) != actions().info(a).mode) actions().setMode(a, "");
    O().dirty = true;
    O().saveAt = nowSeconds();
    applyAll();
    applyPreset(get("graphics.preset").get<std::string>());
    apply("language", get("language"), false);
    refreshScreens();
    return;
  }
  const json* s = find(id);
  if (!s) return;
  bool member = s->value("preset", false) && get("graphics.preset") != "custom";
  if (member) O().inPreset = true;
  set(id, presetDefault(*s));
  O().inPreset = false;
}
void onChange(const std::string& id, std::function<void(const json&)> fn) { O().handlers.push_back({id, std::move(fn), optEpoch()}); }
void reload() {
  loadSchema();
  refreshScreens();
}
void applyAll() {
  bool game = engine().mode == Mode::Game;
  for (auto& s : schema()["settings"]) {
    std::string id = s.value("id", "");
    if (id == "language" || id == "playerName") continue;   // (already applied by their owners at start-up)
    std::string t = s.value("type", "");
    if (t == "command" || t == "bindings" || t == "modes") continue;
    apply(id, get(id), true);
  }
  std::string p = get("graphics.preset").get<std::string>();
  if (p == "auto") {   // follow the GPU: the preset's values, without applying them in the editor
    std::string why, g = guessPreset(why);
    for (auto& pr : kPresets)
      if (g == pr.name) {
        writeId("graphics.resolutionScale", pr.scale);
        writeId("graphics.shadows", pr.shadows);
        writeId("graphics.bloom", pr.bloom);
        writeId("graphics.fxaa", pr.fxaa);
        KLOG("options: graphics Auto = %s (%s)", pr.name, why.c_str());
      }
  }
  if (game) {
    applyGraphics();
    applyWindow();
  }
}
float resolutionScale() {
  json v = get("graphics.resolutionScale");
  return v.is_number() ? std::clamp(v.get<float>(), 0.25f, 1.0f) : 1.0f;
}
std::string gpuPreset(std::string* why) {
  std::string w;
  std::string p = guessPreset(w);
  if (why) *why = w;
  return p;
}

}  // namespace options

namespace uii {

// ---- the Options screen ------------------------------------------------------------------------------------------------
struct Screen {
  bool open = false;
  std::string page = "general", search;
  std::string confirm;          // a command row pressed once (reset all): press again within 3 s
  double confirmAt = 0;
  int focusFrames = 0;          // focus the first row a frame from now (rows are made by the next layout)
  std::string focusId;          // ... or this element
};
static Screen g_scr[8];

struct Capture {
  bool on = false;
  int player = 0, frames = 0;
  std::string action;
  bool pad = false;
  double t0 = 0;
  bool editor = false;   // started by the editor's Input panel (no Options screen to close)
};
static Capture g_cap;

static std::string safeKey(const std::string& s) {
  std::string o = s;
  for (char& c : o)
    if (!std::isalnum((unsigned char)c)) c = '_';
  return o;
}
static std::string actionLabel(const std::string& a) {
  // the language's "action.<name>", unless the game gave the action a label of its own (not the engine's English one)
  std::string k = "action." + a, t = ui::tr(k);
  const ActionInfo& i = actions().info(a);
  auto en = S().fallback.find(k);
  bool ownLabel = !i.label.empty() && (en == S().fallback.end() || en->second != i.label);
  if (t != k && !ownLabel) return t;
  if (!i.label.empty()) return ui::tr(i.label);
  std::string o = a;
  std::replace(o.begin(), o.end(), '_', ' ');
  if (!o.empty()) o[0] = (char)std::toupper((unsigned char)o[0]);
  return o;
}
static bool isPadBind(const std::string& b) { return b.rfind("pad:", 0) == 0 || b.rfind("axis:", 0) == 0; }

static std::string fmtValue(const json& s, const json& v) {
  std::string t = s.value("type", ""), f = s.value("format", "");
  if (t == "bool") return ui::tr(v.is_boolean() && v.get<bool>() ? "ui.on" : "ui.off");
  if (t == "range") {
    double x = v.is_number() ? v.get<double>() : 0;
    if (f == "percent") return strf("%d%%", (int)std::lround(x * 100));
    if (f == "deg") return strf("%d°", (int)std::lround(x));
    if (f == "x") return strf("%.2f×", x);
    if (f == "int") return strf("%lld", (long long)std::llround(x));
    return strf("%.2f", x);
  }
  if (t == "choice") {
    if (s.value("choices", json()) == "languages") {
      json j;
      std::string code = v.is_string() ? v.get<std::string>() : "en";
      if (loadJson(paths::data("lang/" + code + ".json"), j) || loadJson(paths::projectFile("data/lang/" + code + ".json"), j)) return j.value("_name", code);
      return code;
    }
    for (auto& c : s.value("choices", json::array())) {
      json cv = c.is_object() ? c.value("value", json()) : c;
      if (cv == v || (cv.is_number() && v.is_number() && std::abs(cv.get<double>() - v.get<double>()) < 1e-6)) {
        std::string l = c.is_object() ? trS(c.value("label", json(cv.dump()))) : (cv.is_string() ? cv.get<std::string>() : cv.dump());
        if (s.value("id", "") == "graphics.preset" && cv == "auto") {
          std::string why, p = options::gpuPreset(&why);
          l += " (" + ui::tr("opt." + p) + ")";
        }
        return l;
      }
    }
    return v.is_string() ? v.get<std::string>() : v.dump();
  }
  if (t == "text") return v.is_string() ? v.get<std::string>() : "";
  if (t == "command") return "";
  return "";
}

static json bindRow(const std::string& a, int player) {
  PadStyle st = engine().input.padStyle(player < (int)engine().players.size() ? engine().players[player].pad : -1);
  std::string kb, pad, kbClash, padClash, kbRml, padRml;
  for (auto& b : actions().bound(a, player)) {
    std::string l = bindingLabel(b, st);
    std::string& dst = isPadBind(b) ? pad : kb;
    dst += (dst.empty() ? "" : " / ") + l;
    std::string& rml = isPadBind(b) ? padRml : kbRml;
    rml += (rml.empty() ? "" : " ") + bindRml(b, st);
    auto cl = actions().clashes(a, b, player);
    std::string& cd = isPadBind(b) ? padClash : kbClash;
    for (auto& c : cl) cd += (cd.empty() ? "" : ", ") + actionLabel(c);
  }
  bool listening = g_cap.on && g_cap.player == player && g_cap.action == a;
  json r = {{"type", "bind"}, {"id", "bind:" + a}, {"key", safeKey("bind_" + a)}, {"label", actionLabel(a)},
            {"kb", listening && !g_cap.pad ? "…" : kb.empty() ? "—" : kb}, {"pad", listening && g_cap.pad ? "…" : pad.empty() ? "—" : pad},
            {"kbRml", listening && !g_cap.pad ? "<span class=\"listen\">…</span>" : kbRml.empty() ? "<span class=\"none\">—</span>" : kbRml},
            {"padRml", listening && g_cap.pad ? "<span class=\"listen\">…</span>" : padRml.empty() ? "<span class=\"none\">—</span>" : padRml},
            {"kbClash", !kbClash.empty()}, {"padClash", !padClash.empty()}, {"isdef", !actions().customised(a, player)},
            {"listenKb", listening && !g_cap.pad}, {"listenPad", listening && g_cap.pad}, {"value", ""}, {"pct", 0}};
  std::string tip = ui::tr("opt.bind_tip");
  if (!kbClash.empty()) tip = ui::tr("opt.clash", json{{"what", kb}, {"with", kbClash}});
  if (!padClash.empty()) tip = ui::tr("opt.clash", json{{"what", pad}, {"with", padClash}});
  r["tip"] = tip;
  return r;
}

// what split-screen players 2-4 see: their own settings, their pad's bindings and modes, pad tools (shared ones are
// player 1's: graphics, sound, language, mouse, network)
static bool rowForPlayer(const json& s, int player) {
  if (player <= 0) return true;
  std::string t = s.value("type", ""), run = s.value("run", "");
  if (t == "bindings" || t == "modes") return true;
  if (t == "command") return run == "calibrate" || run == "padsetup" || run == "resetbinds" || run == "resetall";
  return s.value("player", false);
}
static void addSettingRows(const json& s, int player, json& rows, const std::string& search, bool& any) {
  std::string t = s.value("type", ""), id = s.value("id", "");
  if (!rowForPlayer(s, player)) return;
  auto match = [&](const std::string& text) {
    if (search.empty()) return true;
    std::string a = text, b = search;
    std::transform(a.begin(), a.end(), a.begin(), ::tolower);
    std::transform(b.begin(), b.end(), b.begin(), ::tolower);
    return a.find(b) != std::string::npos;
  };
  if (t == "bindings") {   // grouped by category, in the order categories first appear in input.json
    std::vector<std::string> cats;
    for (auto& a : actions().names())
      if (actions().info(a).rebind && std::find(cats.begin(), cats.end(), actions().info(a).category) == cats.end()) cats.push_back(actions().info(a).category);
    rows.push_back({{"type", "colhead"}, {"key", "colhead"}, {"label", ""}});
    for (auto& cat : cats) {
      bool head = false;
      for (auto& a : actions().names()) {
        const ActionInfo& i = actions().info(a);
        if (!i.rebind || i.category != cat) continue;
        if (!match(actionLabel(a)) && !match(a)) continue;
        if (!head && search.empty()) {   // the category's name: lang "category.<name lower case>", else as input.json says
          std::string ck = "category." + cat;
          std::transform(ck.begin(), ck.end(), ck.begin(), ::tolower);
          std::replace(ck.begin(), ck.end(), ' ', '_');
          std::string ct = ui::tr(ck);
          rows.push_back({{"type", "header"}, {"label", ct != ck ? ct : ui::tr(cat)}, {"key", safeKey("h_" + cat)}});
        }
        head = true;
        rows.push_back(bindRow(a, player));
        any = true;
      }
    }
    return;
  }
  if (t == "modes") {
    for (auto& a : actions().names()) {
      const ActionInfo& i = actions().info(a);
      if (!i.toggleable) continue;
      std::string label = ui::tr("opt.toggle_of", json{{"action", actionLabel(a)}});
      if (!match(label)) continue;
      bool tog = actions().mode(a, player) == "toggle";
      rows.push_back({{"type", "bool"}, {"id", "mode:" + a}, {"key", safeKey("mode_" + a)}, {"label", label}, {"value", ui::tr(tog ? "ui.on" : "ui.off")},
                      {"pct", 0}, {"isdef", actions().mode(a, player) == i.mode}, {"tip", ui::tr("opt.modes_tip")}});
      any = true;
    }
    return;
  }
  std::string label = trS(s.value("label", json(id))), tip = trS(s.value("tip", json("")));
  if (!match(label) && !match(tip) && !match(id)) return;
  json v = options::get(id, player);
  json r = {{"type", t}, {"id", id}, {"key", safeKey(id)}, {"label", label}, {"tip", tip}, {"value", fmtValue(s, v)}, {"isdef", options::isDefault(id, player)}, {"pct", 0}};
  if (t == "command") r["isdef"] = true;
  if (t == "range" && v.is_number()) {
    double lo = s.value("min", 0.0), hi = s.value("max", 1.0);
    r["pct"] = hi > lo ? (int)std::lround((v.get<double>() - lo) / (hi - lo) * 100) : 0;
  }
  if (s.value("apply", "live") == "restart") r["tip"] = tip + " " + ui::tr("opt.restart");
  Screen& sc = g_scr[std::clamp(player, 0, 7)];
  if (t == "command" && sc.confirm == id && nowSeconds() - sc.confirmAt < 3) r["value"] = ui::tr("opt.again");
  rows.push_back(r);
  any = true;
}

static json buildModel(int player) {
  Screen& sc = g_scr[std::clamp(player, 0, 7)];
  const json& sch = options::schema();
  auto pageShown = [&](const std::string& pid) {   // (players 2-4: only pages with something of theirs)
    for (auto& s : sch["settings"])
      if (s.value("page", "") == pid && rowForPlayer(s, player)) return true;
    return false;
  };
  if (!pageShown(sc.page))
    for (auto& p : sch["pages"])
      if (pageShown(p.value("id", ""))) {
        sc.page = p.value("id", "");
        break;
      }
  json pages = json::array();
  for (auto& p : sch["pages"])
    if (pageShown(p.value("id", "")))
      pages.push_back({{"id", p.value("id", "")}, {"label", trS(p.value("label", p.value("id", json(""))))}, {"current", p.value("id", "") == sc.page && sc.search.empty()}});
  json rows = json::array();
  if (!sc.search.empty()) {
    for (auto& p : sch["pages"]) {
      json part = json::array();
      bool any = false;
      for (auto& s : sch["settings"])
        if (s.value("page", "") == p.value("id", "")) addSettingRows(s, player, part, sc.search, any);
      if (!any) continue;
      rows.push_back({{"type", "header"}, {"label", trS(p.value("label", json("")))}, {"key", safeKey("hp_" + p.value("id", std::string()))}});
      for (auto& r : part) rows.push_back(r);
    }
  } else {
    std::string group;
    for (auto& s : sch["settings"]) {
      if (s.value("page", "") != sc.page) continue;
      std::string g = s.value("group", "");
      if (g != group && !g.empty()) rows.push_back({{"type", "header"}, {"label", trS(json(g))}, {"key", safeKey("g_" + g)}});
      group = g;
      bool any = false;
      addSettingRows(s, player, rows, "", any);
    }
  }
  {   // a heading with nothing under it (split-screen players see only their own settings) goes
    json kept = json::array();
    for (size_t i = 0; i < rows.size(); i++) {
      bool head = rows[i].value("type", "") == "header";
      bool next = i + 1 < rows.size() && rows[i + 1].value("type", "") != "header";
      if (!head || next) kept.push_back(rows[i]);
    }
    rows = kept;
  }
  for (auto& r : rows)   // every row has every field (bindings read them)
    for (const char* f : {"value", "tip", "kb", "pad", "id", "kbRml", "padRml"})
      if (!r.contains(f)) r[f] = "";
  for (auto& r : rows)
    if (!r.contains("pct")) r["pct"] = 0;
  for (auto& r : rows)
    for (const char* f : {"isdef", "kbClash", "padClash", "listenKb", "listenPad"})
      if (!r.contains(f)) r[f] = f == std::string("isdef");
  std::string capText;
  if (g_cap.on && g_cap.player == player)
    capText = ui::tr(g_cap.pad ? "opt.press_button" : "opt.press_key", json{{"action", actionLabel(g_cap.action)}});
  json m = {{"pages", pages}, {"page", sc.page}, {"search", sc.search}, {"rows", rows}, {"capturing", g_cap.on && g_cap.player == player},
            {"capText", capText}, {"empty", rows.empty()}, {"who", player > 0 ? ui::tr("opt.player_n", json{{"n", player + 1}}) : std::string()}};
  json prevTip = ui::getVar("opt.tip", player);
  m["tip"] = prevTip.is_string() ? prevTip : json("");
  return m;
}

static void refreshScreen(int player) {
  if (player < 0 || player > 7 || !g_scr[player].open) return;
  ui::setVar("opt", buildModel(player), player);
}
static void refreshScreens() {
  for (int p = 0; p < 8; p++) refreshScreen(p);
}

static const json* rowSetting(const std::string& id) { return options::find(id); }

static void step(int player, const std::string& id, int dir) {   // left/right on a row
  uiSound("change");
  if (id.rfind("mode:", 0) == 0) {
    std::string a = id.substr(5);
    actions().setMode(a, actions().mode(a, player) == "toggle" ? "" : "toggle", player);
    refreshScreen(player);
    return;
  }
  const json* s = rowSetting(id);
  if (!s) return;
  std::string t = s->value("type", "");
  json v = options::get(id, player);
  if (t == "bool") options::set(id, !(v.is_boolean() && v.get<bool>()), player);
  else if (t == "range") {
    double st = s->value("step", 0.0);
    if (st <= 0) st = (s->value("max", 1.0) - s->value("min", 0.0)) / 20;
    options::set(id, (v.is_number() ? v.get<double>() : 0) + st * dir, player);
  } else if (t == "choice") {
    std::vector<json> vals;
    if (s->value("choices", json()) == "languages")
      for (auto& l : ui::languages()) vals.push_back(l);
    else
      for (auto& c : s->value("choices", json::array())) vals.push_back(c.is_object() ? c.value("value", json()) : c);
    if (vals.empty()) return;
    int cur = 0;
    for (int i = 0; i < (int)vals.size(); i++)
      if (vals[i] == v || (vals[i].is_number() && v.is_number() && std::abs(vals[i].get<double>() - v.get<double>()) < 1e-6)) cur = i;
    int n = (int)vals.size();
    if (id == "graphics.preset" && dir > 0 && vals[(cur + 1) % n] == "custom") cur = (cur + 1) % n;   // Custom: by changing one
    if (id == "graphics.preset" && dir < 0 && vals[(cur - 1 + n) % n] == "custom") cur = (cur - 1 + n) % n;
    options::set(id, vals[(cur + dir + n) % n], player);
  }
}

static void startCapture(int player, const std::string& action, bool pad) {
  g_cap = {true, player, 0, action, pad, nowSeconds()};
  refreshScreen(player);
}
static void endCapture() {
  int p = g_cap.player;
  g_cap.on = false;
  refreshScreen(p);
}

static void runCommandRow(int player, const std::string& id) {
  const json* s = rowSetting(id);
  if (!s) return;
  std::string run = s->value("run", "");
  Screen& sc = g_scr[std::clamp(player, 0, 7)];
  if (run == "resetall" || run == "resetbinds") {   // press twice
    if (sc.confirm != id || nowSeconds() - sc.confirmAt > 3) {
      sc.confirm = id;
      sc.confirmAt = nowSeconds();
      refreshScreen(player);
      return;
    }
    sc.confirm.clear();
    if (run == "resetall") options::reset("all", player);
    else actions().resetBindings("", player);
    refreshScreen(player);
    return;
  }
  if (run == "calibrate") ui::open("ui/shell/calibrate.rml", player);
  else if (run == "padsetup") ui::open("ui/shell/padsetup.rml", player);
  else if (!run.empty()) S().pending.push_back({"cmd", run});
}

static void activate(int player, const std::string& id, Rml::Element* row) {
  if (id.rfind("mode:", 0) == 0) return step(player, id, 1);
  const json* s = rowSetting(id);
  if (!s) return;
  std::string t = s->value("type", "");
  if (t == "bool" || t == "choice") step(player, id, 1);
  else if (t == "command") runCommandRow(player, id);
  else if (t == "text" && row) {
    if (Rml::Element* in = row->QuerySelector("input")) {
      in->Focus(true);
      if (S().lastInputPad) oskOpenRml(player);
    }
  }
}

static void resetRow(int player, const std::string& id) {
  if (id.rfind("bind:", 0) == 0) actions().resetBindings(id.substr(5), player);
  else if (id.rfind("mode:", 0) == 0) actions().setMode(id.substr(5), "", player);
  else if (const json* s = rowSetting(id); s && s->value("type", "") != "command") options::reset(id, player);
  refreshScreen(player);
}

static void setPage(int player, int dir, const std::string& to = "") {
  Screen& sc = g_scr[std::clamp(player, 0, 7)];
  const json& pages = options::schema()["pages"];
  if (pages.empty()) return;
  int cur = 0;
  for (int i = 0; i < (int)pages.size(); i++)
    if (pages[i].value("id", "") == sc.page) cur = i;
  int n = (int)pages.size();
  if (to.empty() && dir != 0)
    for (int k = 1; k <= n; k++) {   // the next page this player has rows on
      const json& pg = pages[((cur + dir * k) % n + n) % n];
      bool shown = false;
      for (auto& s : options::schema()["settings"]) shown |= s.value("page", "") == pg.value("id", "") && rowForPlayer(s, player);
      if (shown) {
        sc.page = pg.value("id", sc.page);
        break;
      }
    }
  else sc.page = to.empty() ? pages[(cur + dir + n) % n].value("id", sc.page) : to;
  sc.search.clear();
  sc.focusFrames = 2;
  sc.focusId = "tab_" + sc.page;
  ui::setVar("opt.tip", "", player);
  refreshScreen(player);
}

// which row (and cell) an element belongs to: ids opt_<key>, bkb_<key>, bpad_<key>, tab_<page>
static Rml::Element* rowOf(Rml::Element* e, std::string& rowId, std::string& part) {
  for (; e; e = e->GetParentNode()) {
    const std::string& id = e->GetId();
    if (part.empty()) {
      if (e->IsClassSet("dec")) part = "dec";
      else if (e->IsClassSet("inc")) part = "inc";
      else if (e->IsClassSet("reset")) part = "reset";
    }
    if (id.rfind("bkb_", 0) == 0 || id.rfind("bpad_", 0) == 0) {
      if (part.empty()) part = id[1] == 'k' ? "kb" : "pad";
      rowId = e->GetAttribute<Rml::String>("optid", "");
      if (rowId.empty()) continue;
      return e;
    }
    if (id.rfind("opt_", 0) == 0 || id.rfind("tab_", 0) == 0) {
      rowId = id.rfind("tab_", 0) == 0 ? id : e->GetAttribute<Rml::String>("optid", "");
      return e;
    }
  }
  return nullptr;
}

class FnListener : public Rml::EventListener {
 public:
  explicit FnListener(std::function<void(Rml::Event&)> f) : fn_(std::move(f)) {}
  void ProcessEvent(Rml::Event& e) override { fn_(e); }
  void OnDetach(Rml::Element*) override { delete this; }
 private:
  std::function<void(Rml::Event&)> fn_;
};
static void listen(Rml::Element* el, Rml::EventId id, bool capture, std::function<void(Rml::Event&)> fn) {
  el->AddEventListener(id, new FnListener(std::move(fn)), capture);
}
static void listen(Rml::Element* el, const std::string& type, std::function<void(Rml::Event&)> fn) {
  el->AddEventListener(type, new FnListener(std::move(fn)), false);
}

static void attachOptions(Doc* d) {
  Rml::Element* el = d->el;
  auto pl = [d] { return std::max(0, docPlayer(d)); };
  listen(el, Rml::EventId::Click, false, [pl](Rml::Event& e) {
    std::string id, part;
    Rml::Element* row = rowOf(e.GetTargetElement(), id, part);
    if (!row || id.empty()) return;
    int p = pl();
    if (id.rfind("tab_", 0) == 0) return setPage(p, 0, id.substr(4));
    if (part == "dec" || part == "inc") step(p, id, part == "inc" ? 1 : -1);
    else if (part == "reset") resetRow(p, id);
    else if ((part == "kb" || part == "pad") && id.rfind("bind:", 0) == 0) startCapture(p, id.substr(5), part == "pad");
    else activate(p, id, row);
    e.StopPropagation();
  });
  listen(el, Rml::EventId::Keydown, true, [pl, el](Rml::Event& e) {
    using namespace Rml::Input;
    int k = e.GetParameter<int>("key_identifier", 0);
    std::string id, part;
    Rml::Element* t = e.GetTargetElement();
    // RmlUi keeps spatial navigation inside a scroll container: bridge the header (search, tabs) and the row list
    if (t && (k == KI_DOWN || k == KI_UP)) {
      Rml::ElementList rows;
      el->QuerySelectorAll(rows, ".opt-row, .bind-cell");
      std::erase_if(rows, [](Rml::Element* r) { return !r->IsVisible(true); });
      bool header = t->GetId() == "opt_search" || t->GetId().rfind("tab_", 0) == 0;
      Rml::Element* to = nullptr;
      if (header && k == KI_DOWN && t->GetId() != "opt_search" && !rows.empty()) to = rows[0];
      else if (header && k == KI_DOWN) to = el->GetElementById("tab_" + g_scr[std::clamp(pl(), 0, 7)].page);
      else if (header && k == KI_UP && t->GetId() != "opt_search") to = el->GetElementById("opt_search");
      else if (!header && k == KI_UP && !rows.empty()) {
        float top = rows[0]->GetAbsoluteTop() + 2;   // a row (or a binding cell) on the first line: up goes to the tabs
        if (t->GetAbsoluteTop() <= top) to = el->GetElementById("tab_" + g_scr[std::clamp(pl(), 0, 7)].page);
      }
      if (to) {
        to->Focus(true);
        to->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
        e.StopPropagation();
        return;
      }
    }
    if (t && (t->GetTagName() == "input" || t->GetTagName() == "textarea")) return;   // typing
    Rml::Element* row = rowOf(t, id, part);
    if (!row || id.empty() || id.rfind("tab_", 0) == 0) return;
    int p = pl();
    bool bind = id.rfind("bind:", 0) == 0;
    if ((k == KI_LEFT || k == KI_RIGHT) && !bind) {
      const json* s = rowSetting(id);
      std::string ty = s ? s->value("type", "") : id.rfind("mode:", 0) == 0 ? "bool" : "";
      if (ty == "range" || ty == "choice" || ty == "bool") {
        step(p, id, k == KI_RIGHT ? 1 : -1);
        e.StopPropagation();
      }
    } else if (k == KI_DELETE || k == KI_BACK) {
      resetRow(p, id);
      e.StopPropagation();
    }
  });
  listen(el, Rml::EventId::Focus, true, [pl](Rml::Event& e) {
    std::string id, part;
    Rml::Element* row = rowOf(e.GetTargetElement(), id, part);
    std::string tip = row ? row->GetAttribute<Rml::String>("opttip", "") : "";
    if (ui::getVar("opt.tip", pl()) != tip) ui::setVar("opt.tip", tip, pl());
    if (Rml::Element* t = e.GetTargetElement()) t->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
  });
  listen(el, "reset", [pl](Rml::Event& e) {   // pad Y (ui_reset)
    std::string id, part;
    if (rowOf(e.GetTargetElement(), id, part) && !id.empty() && id.rfind("tab_", 0) != 0) resetRow(pl(), id);
  });
  listen(el, "next", [pl](Rml::Event&) { setPage(pl(), 1); });
  listen(el, "prev", [pl](Rml::Event&) { setPage(pl(), -1); });
}

// ---- press-to-bind ----------------------------------------------------------------------------------------------------
bool bindCaptureActive() { return g_cap.on; }
void bindCaptureStart(int player, const std::string& action, bool pad) {
  startCapture(player, action, pad);
  g_cap.editor = true;
}
std::string bindCaptureAction(bool* pad) {
  if (pad) *pad = g_cap.pad;
  return g_cap.on ? g_cap.action : "";
}

static void finishBind(const std::string& bind, bool clear) {
  std::vector<std::string> keep;
  int pl = g_cap.editor ? 0 : g_cap.player;   // (split-screen players rebind their own pad)
  for (auto& b : actions().bound(g_cap.action, pl))
    if (isPadBind(b) != g_cap.pad) keep.push_back(b);   // the other device's bindings stay
  if (!clear) keep.push_back(bind);
  actions().rebind(g_cap.action, keep, pl);
  KLOG("options: %s -> %s%s", g_cap.action.c_str(), clear ? "(cleared)" : bind.c_str(), pl ? strf(" (player %d)", pl + 1).c_str() : "");
  auto cl = clear ? std::vector<std::string>() : actions().clashes(g_cap.action, bind, pl);
  uiSound(cl.empty() ? "confirm" : "deny");
  if (!cl.empty()) ui::notify(ui::tr("opt.clash", json{{"what", bindingLabel(bind, engine().input.padStyle())}, {"with", actionLabel(cl[0])}}), 3, g_cap.player);
  endCapture();
}

void bindCaptureFrame(const bool* key, const bool* keyPrev, const bool* mouse, const bool* mousePrev, const Input& in) {
  if (!g_cap.on) return;
  if (++g_cap.frames < 3) return;   // the press that started it
  Engine& en = engine();
  if (nowSeconds() - g_cap.t0 > 10) return endCapture();   // nothing came: give up
  bool kbOwner = g_cap.player == kbmPlayer();
  if (kbOwner)
    for (int k = 1; k < 512; k++) {
      if (!key[k] || keyPrev[k]) continue;
      if (k == SDL_SCANCODE_ESCAPE) return endCapture();
      if (k == SDL_SCANCODE_BACKSPACE || k == SDL_SCANCODE_DELETE) return finishBind("", true);
      if (g_cap.pad) continue;
      const char* n = SDL_GetScancodeName((SDL_Scancode)k);
      if (n && *n) return finishBind(std::string("key:") + n, false);
    }
  if (kbOwner && !g_cap.pad)
    for (int b = 1; b < 8; b++)
      if (mouse[b] && !mousePrev[b]) {
        static const char* names[] = {"", "left", "middle", "right", "x1", "x2", "", ""};
        if (*names[b]) return finishBind(std::string("mouse:") + names[b], false);
      }
  if (!g_cap.pad) return;
  int own = g_cap.player < (int)en.players.size() ? en.players[g_cap.player].pad : -1;
  for (int i = 0; i < (int)in.pads.size(); i++) {
    bool mine = own >= 0 ? i == own : (i == in.sharedPad || (in.sharedPad < 0 && !(in.claimedPads >> i & 1)));
    if (!mine) continue;
    const Gamepad& p = in.pads[i];
    for (int b = 0; b < 15; b++)
      if (p.btn[b] && !p.prev[b] && b != PAD_START && b != PAD_GUIDE) return finishBind(std::string("pad:") + padButtonName(b), false);
    static const char* ax[] = {"LX", "LY", "RX", "RY"};
    for (int a = 0; a < 4; a++) {
      float v = p.axis[a], pv = p.axisPrev[a];
      if (std::abs(v) > 0.7f && std::abs(pv) <= 0.7f) return finishBind(std::string("axis:") + ax[a] + (v > 0 ? "+" : "-"), false);
    }
    for (int a = PAD_LT; a <= PAD_RT; a++)
      if (p.axis[a] > 0.6f && p.axisPrev[a] <= 0.6f) return finishBind(a == PAD_LT ? "axis:LT" : "axis:RT", false);
  }
}

bool optionsBack(int player) {
  if (g_cap.on && g_cap.player == player) {
    endCapture();
    return true;
  }
  return false;
}

// ---- the controller setup wizard (DokuQuest's PadSetupScreen; writes an SDL mapping) ---------------------------------
struct WizStep { const char* sdl; char kind; const char* what; const char* hint; };
static const WizStep kSteps[] = {
    {"a", 'b', "wiz.bottom", "wiz.bottom_h"}, {"b", 'b', "wiz.right", "wiz.right_h"}, {"x", 'b', "wiz.left", "wiz.left_h"},
    {"y", 'b', "wiz.top", "wiz.top_h"}, {"leftshoulder", 'b', "wiz.lb", "wiz.lb_h"}, {"rightshoulder", 'b', "wiz.rb", "wiz.rb_h"},
    {"lefttrigger", 'b', "wiz.lt", "wiz.lt_h"}, {"righttrigger", 'b', "wiz.rt", "wiz.rt_h"}, {"back", 'b', "wiz.back", "wiz.back_h"},
    {"start", 'b', "wiz.start", "wiz.start_h"}, {"leftstick", 'b', "wiz.ls", "wiz.ls_h"}, {"rightstick", 'b', "wiz.rs", "wiz.rs_h"},
    {"dpup", 'b', "wiz.up", ""}, {"dpdown", 'b', "wiz.down", ""}, {"dpleft", 'b', "wiz.dleft", ""}, {"dpright", 'b', "wiz.dright", ""},
    {"leftx", 'a', "wiz.lx", "wiz.push"}, {"lefty", 'a', "wiz.ly", "wiz.push"}, {"rightx", 'a', "wiz.rx", "wiz.push"}, {"righty", 'a', "wiz.ry", "wiz.push"}};
static const int kStepCount = (int)(sizeof kSteps / sizeof kSteps[0]);

struct RawSnap { std::vector<u8> b; std::vector<float> a; std::vector<u8> h; };
struct Wizard {
  bool on = false;
  int player = 0, step = 0;
  SDL_JoystickID id = -1;
  std::string name, guid;
  RawSnap base, rest;
  bool waitRelease = false;
  double idle = 0;
  std::vector<std::string> map;
  std::string result;
};
static Wizard g_wiz;

static SDL_Joystick* joystickById(SDL_JoystickID id) { return SDL_JoystickFromInstanceID(id); }
static RawSnap snap(SDL_Joystick* j) {
  RawSnap s;
  for (int i = 0; i < SDL_JoystickNumButtons(j); i++) s.b.push_back(SDL_JoystickGetButton(j, i));
  for (int i = 0; i < SDL_JoystickNumAxes(j); i++) s.a.push_back(SDL_JoystickGetAxis(j, i) / 32767.0f);
  for (int i = 0; i < SDL_JoystickNumHats(j); i++) s.h.push_back(SDL_JoystickGetHat(j, i));
  return s;
}
static void wizModel() {
  json m = {{"step", std::min(g_wiz.step + 1, kStepCount)}, {"total", kStepCount}, {"pct", std::min(g_wiz.step, kStepCount) * 100 / kStepCount}, {"pad", g_wiz.name}, {"result", g_wiz.result}};
  if (g_wiz.id < 0) m["what"] = ui::tr("wiz.choose"), m["hint"] = ui::tr("wiz.choose_h");
  else if (g_wiz.step < kStepCount) {
    m["what"] = ui::tr(kSteps[g_wiz.step].kind == 'a' ? "wiz.move" : "wiz.press", json{{"what", ui::tr(kSteps[g_wiz.step].what)}});
    m["hint"] = *kSteps[g_wiz.step].hint ? ui::tr(kSteps[g_wiz.step].hint) : "";
  } else m["what"] = ui::tr("wiz.done"), m["hint"] = g_wiz.result;
  ui::setVar("padsetup", m, g_wiz.player);
}
static void wizStart(int player) {
  g_wiz = Wizard();
  g_wiz.on = true;
  g_wiz.player = player;
  g_wiz.map.assign(kStepCount, "");
  engine().input.setupActive = true;
  wizModel();
}
static void wizStop() {
  g_wiz.on = false;
  engine().input.setupActive = false;
}
static void wizFinish() {
  std::replace(g_wiz.name.begin(), g_wiz.name.end(), ',', ' ');
  std::string line = g_wiz.guid + "," + g_wiz.name + ",";
  int n = 0;
  for (int i = 0; i < kStepCount; i++)
    if (!g_wiz.map[i].empty()) line += std::string(kSteps[i].sdl) + ":" + g_wiz.map[i] + ",", n++;
#if defined(_WIN32)
  line += "platform:Windows,";
#elif defined(__APPLE__)
  line += "platform:Mac OS X,";
#else
  line += "platform:Linux,";
#endif
  if (n == 0) {
    g_wiz.result = ui::tr("wiz.nothing");
    g_wiz.step = kStepCount;
    wizModel();
    wizStop();
    return;
  }
  int r = SDL_GameControllerAddMapping(line.c_str());
  std::string f = paths::userFile("gamecontrollerdb.txt"), old, out;
  readFile(f, old);
  for (size_t a = 0; a < old.size();) {   // the old line for this pad goes
    size_t e = old.find('\n', a);
    std::string l = old.substr(a, e == std::string::npos ? std::string::npos : e - a);
    if (!l.empty() && l.rfind(g_wiz.guid + ",", 0) != 0) out += l + "\n";
    if (e == std::string::npos) break;
    a = e + 1;
  }
  out += line + "\n";
  writeFile(f, out);
  KLOG("options: controller set up: %s (%s)", line.c_str(), r < 0 ? SDL_GetError() : r == 1 ? "new" : "updated");
  g_wiz.result = r < 0 ? std::string(SDL_GetError()) : ui::tr("wiz.saved", json{{"n", n}});
  g_wiz.step = kStepCount;
  wizModel();
  ui::notify(ui::tr("wiz.saved_toast", json{{"name", g_wiz.name}}), 3, g_wiz.player);
  wizStop();
}
static void wizNext() {
  g_wiz.step++;
  g_wiz.waitRelease = true;
  g_wiz.idle = 0;
  if (g_wiz.step >= kStepCount) wizFinish();
  else wizModel();
}
static bool wizUsed(const std::string& v) {
  for (auto& m : g_wiz.map)
    if (m == v) return true;
  return false;
}
static void wizFrame(double dt) {
  if (!g_wiz.on) return;
  Input& in = engine().input;
  in.setupActive = true;
  if (g_wiz.id < 0) {   // the first joystick that presses a button is the one we set up
    std::vector<SDL_JoystickID> ids;
    for (auto& p : in.pads)
      if (p.js) ids.push_back(SDL_JoystickInstanceID(p.js));
    for (auto& r : in.unknownPads) ids.push_back(r.instanceId);
    for (SDL_JoystickID id : ids) {
      SDL_Joystick* j = joystickById(id);
      if (!j) continue;
      RawSnap s = snap(j);
      bool any = false;
      for (u8 b : s.b) any |= b != 0;
      if (!any) continue;
      g_wiz.id = id;
      g_wiz.name = SDL_JoystickName(j) ? SDL_JoystickName(j) : "Controller";
      char g[64] = {};
      SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(j), g, sizeof g);
      g_wiz.guid = g;
      g_wiz.rest = s;
      g_wiz.waitRelease = true;
      wizModel();
      break;
    }
    return;
  }
  SDL_Joystick* j = joystickById(g_wiz.id);
  if (!j) {   // unplugged
    g_wiz.result = ui::tr("wiz.lost");
    g_wiz.step = kStepCount;
    wizModel();
    wizStop();
    return;
  }
  RawSnap s = snap(j);
  if (g_wiz.waitRelease) {   // everything let go first: buttons up, sticks and triggers back where they rest
    bool rel = true;
    for (u8 b : s.b) rel &= b == 0;
    for (size_t i = 0; i < s.a.size(); i++) rel &= std::abs(s.a[i] - (i < g_wiz.rest.a.size() ? g_wiz.rest.a[i] : 0.f)) < 0.3f;
    for (u8 h : s.h) rel &= h == 0;
    if (rel) g_wiz.waitRelease = false, g_wiz.base = s;
    return;
  }
  if ((g_wiz.idle += dt) > 12) return wizNext();   // nothing happened: skip it
  const WizStep& st = kSteps[g_wiz.step];
  auto take = [&](const std::string& v) {
    g_wiz.map[g_wiz.step] = v;
    wizNext();
  };
  if (st.kind == 'b') {
    for (size_t i = 0; i < s.b.size(); i++)
      if (s.b[i] && !(i < g_wiz.base.b.size() && g_wiz.base.b[i]) && !wizUsed("b" + std::to_string(i))) return take("b" + std::to_string(i));
    for (size_t i = 0; i < s.h.size(); i++)
      if (s.h[i] && (i >= g_wiz.base.h.size() || !g_wiz.base.h[i])) return take("h" + std::to_string(i) + "." + std::to_string((int)s.h[i]));
    for (size_t i = 0; i < s.a.size(); i++) {
      float b0 = i < g_wiz.base.a.size() ? g_wiz.base.a[i] : 0.f, d = s.a[i] - b0;
      if (std::abs(d) > 0.6f) return take(std::abs(b0) > 0.5f ? (b0 > 0 ? "a" + std::to_string(i) + "~" : "a" + std::to_string(i)) : (d > 0 ? "+a" : "-a") + std::to_string(i));
    }
  } else {
    for (size_t i = 0; i < s.a.size(); i++) {
      float b0 = i < g_wiz.base.a.size() ? g_wiz.base.a[i] : 0.f, d = s.a[i] - b0;
      if (std::abs(d) > 0.7f && std::abs(b0) < 0.3f) return take("a" + std::to_string(i) + (d > 0 ? "" : "~"));
    }
  }
}

// ---- stick calibration ------------------------------------------------------------------------------------------------
struct Calib {
  bool on = false;
  int player = 0, pad = -1, phase = 0;   // 0 let go, 1 sampling, 2 done
  double t = 0;
  vec4 sum{0};
  int n = 0;
  float maxDev = 0;
};
static Calib g_cal;

static void calibFrame(double dt) {
  if (!g_cal.on) return;
  Input& in = engine().input;
  if (g_cal.pad < 0 || g_cal.pad >= (int)in.pads.size() || !in.pads[g_cal.pad].connected()) {
    int own = g_cal.player < (int)engine().players.size() ? engine().players[g_cal.player].pad : -1;
    g_cal.pad = own >= 0 ? own : in.sharedPad >= 0 ? in.sharedPad : in.lastPad;
  }
  json m = {{"phase", g_cal.phase}, {"pad", ""}, {"lx", 50}, {"ly", 50}, {"rx", 50}, {"ry", 50}, {"dz", 0}, {"text", ""}};
  if (g_cal.pad < 0 || g_cal.pad >= (int)in.pads.size() || !in.pads[g_cal.pad].connected()) {
    m["text"] = ui::tr("cal.nopad");
    ui::setVar("calib", m, g_cal.player);
    return;
  }
  const Gamepad& p = in.pads[g_cal.pad];
  vec4 raw(p.raw[PAD_LX], p.raw[PAD_LY], p.raw[PAD_RX], p.raw[PAD_RY]);
  g_cal.t += dt;
  if (g_cal.phase == 0 && g_cal.t > 1.0) g_cal.phase = 1, g_cal.t = 0, g_cal.sum = vec4(0), g_cal.n = 0, g_cal.maxDev = 0;
  if (g_cal.phase == 1) {
    g_cal.sum += raw;
    g_cal.n++;
    if (g_cal.t > 1.2 && g_cal.n > 0) {
      vec4 c = g_cal.sum / (float)g_cal.n;
      in.calibrate(g_cal.pad, c);
      g_cal.maxDev = std::max(glm::length(vec2(c.x, c.y)), glm::length(vec2(c.z, c.w)));
      g_cal.phase = 2;
    }
  }
  m["pad"] = p.name;
  m["lx"] = 50 + raw.x * 50, m["ly"] = 50 + raw.y * 50, m["rx"] = 50 + raw.z * 50, m["ry"] = 50 + raw.w * 50;
  m["dz"] = (int)std::lround(in.cfgOf(g_cal.pad).stickDeadzone * 100);
  m["text"] = g_cal.phase == 0 ? ui::tr("cal.letgo") : g_cal.phase == 1 ? ui::tr("cal.sampling")
                                                                         : ui::tr("cal.done", json{{"off", strf("%.3f", g_cal.maxDev)}});
  ui::setVar("calib", m, g_cal.player);
}

// ---- per frame --------------------------------------------------------------------------------------------------------
void optionsFrame() {
  OptState& o = O();
  Engine& en = engine();
  double now = nowSeconds();
  // which local player each pad belongs to: its stick, button and rumble settings and its bindings follow them
  for (int& w : en.input.padOwner) w = 0;
  for (auto& lp : en.players)
    if (lp.pad >= 0 && lp.pad < 16) en.input.padOwner[lp.pad] = lp.index;
  if (!o.applied) {   // the first frame: the mode is known, the window is open
    o.applied = true;
    options::schema();
    options::applyAll();
  }
  if (now > o.nextPoll) {   // schema files hot-reload
    o.nextPoll = now + 0.5;
    bool changed = false;
    for (auto& [f, m] : o.files) {
      i64 t = fileMTime(f);
      if (t != m) m = t, changed = true;
    }
    if (changed) options::reload();
  }
  if (o.dirty && now >= o.saveAt) {
    o.dirty = false;
    saveSettings();
  }
  wizFrame(en.input.dt);
  calibFrame(en.input.dt);
  if (g_cap.on && !g_cap.editor) {   // the screen closed or the player left while listening
    Surface* s = surfaceOfPlayer(g_cap.player);
    bool open = false;
    for (auto& d : S().docs) open |= d->surf == s && d->visible && d->controller == "options";
    if (!open) g_cap.on = false;
  }
  for (int p = 0; p < 8; p++) {   // focus after a page change, once the new rows exist
    Screen& sc = g_scr[p];
    if (!sc.open || sc.focusFrames <= 0 || --sc.focusFrames > 0) continue;
    for (auto& d : S().docs)
      if (d->visible && d->controller == "options" && docPlayer(d.get()) == p && d->el) {
        Rml::Element* f = sc.focusId.empty() ? nullptr : d->el->GetElementById(sc.focusId);
        if (!f) {   // the first visible row (rows of other types are there too, hidden by data-if)
          Rml::ElementList rows;
          d->el->QuerySelectorAll(rows, ".opt-row, .bind-cell");
          for (Rml::Element* r : rows)
            if (r->IsVisible(true)) {
              f = r;
              break;
            }
        }
        if (f) f->Focus(true), f->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
        else focusFirstOf(d.get());
      }
  }
}

// ---- commands -----------------------------------------------------------------------------------------------------
static json fail(const std::string& m) { return json{{"error", m}}; }

static void registerOptionCommands() {
  registerCommand("options.list", "options.list [page]: player settings (Options screen) with their values", [](auto& a) {
    json out = json::array();
    for (auto& s : options::schema()["settings"]) {
      if (a.size() > 1 && s.value("page", "") != a[1]) continue;
      std::string id = s.value("id", "");
      out.push_back({{"id", id}, {"page", s.value("page", "")}, {"type", s.value("type", "")}, {"value", options::get(id)}, {"default", s.value("default", json())}});
    }
    return out;
  });
  registerCommand("options.get", "options.get <id> [player]: a player setting (player 1-3: a split-screen player's own)", [](auto& a) {
    if (a.size() < 2) return fail("options.get <id> [player]");
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    json r{{a[1], options::get(a[1], p)}, {"default", options::isDefault(a[1], p)}};
    if (p > 0) r["perPlayer"] = options::perPlayer(a[1]);   // (only when asked: callers read the first non-default key)
    return r;
  });
  registerCommand("options.set", "options.set <id> <json> [player]: change a player setting (applies live, saved; player 1-3: split-screen "
                                 "players' own settings)",
                  [](auto& a) {
    if (a.size() < 3) return fail("options.set <id> <json> [player]");
    int p = a.size() > 3 ? std::stoi(a[3]) : 0;
    json v = json::parse(a[2], nullptr, false);
    if (!options::set(a[1], v.is_discarded() ? json(a[2]) : v, p))
      return fail(p > 0 && options::find(a[1]) && !options::perPlayer(a[1]) ? "a shared setting: player 1 changes it" : "unknown setting or invalid value (options.list)");
    return json{{a[1], options::get(a[1], p)}, {"player", p}, {"_deferFrames", 2}};
  });
  registerCommand("options.reset", "options.reset <id|all> [player]: back to the default", [](auto& a) {
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    options::reset(a.size() > 1 ? a[1] : "all", p);
    return json{{"reset", a.size() > 1 ? a[1] : "all"}, {"player", p}, {"_deferFrames", 2}};
  });
  registerCommand("options.open", "options.open [page] [player]: the Options screen", [](auto& a) {
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    if (a.size() > 1) g_scr[std::clamp(p, 0, 7)].page = a[1];
    int h = ui::open("ui/shell/options.rml", p);
    return h ? json{{"opened", "ui/shell/options.rml"}, {"_deferFrames", 3}} : fail("could not open the options screen (is the game playing?)");
  });
  registerCommand("input.bind", "input.bind <action> <binding,...>|reset [player]: the player's own bindings (saved in settings)", [](auto& a) {
    if (a.size() < 3) return fail("input.bind <action> key:X,pad:A | reset [player]");
    int pl = a.size() > 3 ? std::stoi(a[3]) : 0;
    if (a[2] == "reset") actions().resetBindings(a[1] == "all" ? "" : a[1], pl);
    else {
      std::vector<std::string> list;
      for (size_t p = 0; p <= a[2].size();) {
        size_t e = a[2].find(',', p);
        std::string b = a[2].substr(p, e == std::string::npos ? std::string::npos : e - p);
        if (!b.empty()) list.push_back(b);
        if (e == std::string::npos) break;
        p = e + 1;
      }
      actions().rebind(a[1], list, pl);
    }
    json cl = json::object();
    for (auto& b : actions().bound(a[1], pl)) cl[b] = actions().clashes(a[1], b, pl);
    refreshScreens();
    return json{{"action", a[1]}, {"player", pl}, {"bound", actions().bound(a[1], pl)}, {"clashes", cl}};
  });
  registerCommand("input.mode", "input.mode <action> [press|toggle|double|long|default] [player]: how an action reacts (the player's choice)", [](auto& a) {
    if (a.size() < 2) return fail("input.mode <action> [mode] [player]");
    int pl = a.size() > 3 ? std::stoi(a[3]) : 0;
    if (a.size() > 2) actions().setMode(a[1], a[2] == "default" ? "" : a[2], pl);
    refreshScreens();
    return json{{"action", a[1]}, {"player", pl}, {"mode", actions().mode(a[1], pl)}};
  });
  registerCommand("input.sets", "input.sets <pad|-1|-2> [set ...]: action sets that are on for a pad (-2 everyone; none = all)", [](auto& a) {
    if (a.size() < 2) return fail("input.sets <pad> [set ...]");
    actions().setActiveSets(std::stoi(a[1]), std::vector<std::string>(a.begin() + 2, a.end()));
    return json{{"pad", std::stoi(a[1])}, {"sets", std::vector<std::string>(a.begin() + 2, a.end())}};
  });
  registerCommand("input.pads", "connected gamepads: name, labels, used, calibration, sticks; unknown joysticks", [](auto&) {
    Input& in = engine().input;
    json pads = json::array();
    for (size_t i = 0; i < in.pads.size(); i++) {
      const Gamepad& p = in.pads[i];
      pads.push_back({{"slot", (int)i}, {"name", p.name}, {"connected", p.connected()}, {"labels", padStyleName(p.style)}, {"used", p.used}, {"guid", p.guid},
                      {"centre", {p.centre.x, p.centre.y, p.centre.z, p.centre.w}}, {"axis", std::vector<float>(p.axis, p.axis + PAD_AXES)},
                      {"raw", std::vector<float>(p.raw, p.raw + PAD_AXES)}, {"drifted", {p.drifted[0], p.drifted[1]}}});
    }
    json unk = json::array();
    for (auto& r : in.unknownPads) unk.push_back({{"name", r.name}, {"guid", r.guid}});
    return json{{"pads", pads}, {"unknown", unk}, {"sharedPad", in.sharedPad}, {"lastPad", in.lastPad}, {"lastWasPad", in.lastWasPad},
                {"labels", padStyleName(in.padStyle())}, {"setupActive", in.setupActive}};
  });
}

}  // namespace uii

void registerOptions() {
  using namespace uii;
  options::schema();
  registerOptionCommands();
  if (engine().server) return;
  engine().input.loadConfig();
  // split-screen players' own field of view: their camera (the rig's, set every frame from player 1's setting) widened
  // or narrowed by the difference, after the rigs and before drawing. Not on a scene Camera or an orthographic view.
  engine().addUpdateHook([](double) {
    static float lastSet[8] = {};
    Engine& en = engine();
    for (auto& lp : en.players) {
      if (lp.index <= 0 || lp.index > 7) continue;
      float& last = lastSet[lp.index];
      if (lp.cam.ortho || sceneCameraActive(lp.index) || (last != 0 && lp.cam.fovY == last)) continue;   // (nobody set it again)
      json pf = options::get("fov", lp.index), gf = options::get("fov");
      if (!pf.is_number() || !gf.is_number() || pf == gf) continue;
      lp.cam.fovY = glm::radians(std::clamp(glm::degrees(lp.cam.fovY) + pf.get<float>() - gf.get<float>(), 10.0f, 150.0f));
      last = lp.cam.fovY;
    }
  });
  registerController("options", {attachOptions,
                                 [](Doc* d) {
                                   int p = std::clamp(docPlayer(d), 0, 7);
                                   g_scr[p].open = true;
                                   g_scr[p].confirm.clear();
                                   g_scr[p].focusFrames = 2;   // the first row, once laid out
                                   g_scr[p].focusId.clear();
                                   ui::setVar("opt", buildModel(p), p);
                                 },
                                 [](Doc* d) { g_scr[std::clamp(docPlayer(d), 0, 7)].open = false; }});
  registerController("padsetup", {nullptr, [](Doc* d) { wizStart(std::max(0, docPlayer(d))); }, [](Doc*) { wizStop(); }});
  registerController("calibrate", {nullptr,
                                   [](Doc* d) {
                                     g_cal = Calib();
                                     g_cal.on = true;
                                     g_cal.player = std::max(0, docPlayer(d));
                                     calibFrame(0);
                                   },
                                   [](Doc*) { g_cal.on = false; }});
  ui::onEvent("opt", [](const ui::Event& e) {   // from documents: opt page <id> | opt search <text> | opt set <id> <json>
    int p = std::max(0, e.player);
    if (e.args.empty()) return;
    if (e.args[0] == "page" && e.args.size() > 1) setPage(p, 0, e.args[1]);
    else if (e.args[0] == "next") setPage(p, 1);
    else if (e.args[0] == "prev") setPage(p, -1);
    else if (e.args[0] == "set" && e.args.size() > 2) {
      json v = json::parse(e.args[2], nullptr, false);
      options::set(e.args[1], v.is_discarded() ? json(e.args[2]) : v);
    }
  });
  ui::onEvent("var:opt", [](const ui::Event& e) {   // two-way bindings: the search box, text rows
    int p = std::clamp(e.player, 0, 7);
    if (!e.value.is_object()) return;
    std::string search = e.value.value("search", std::string());
    if (search != g_scr[p].search) {
      g_scr[p].search = search;
      refreshScreen(p);
      return;
    }
    for (auto& r : e.value.value("rows", json::array()))
      if (r.value("type", "") == "text") {
        std::string id = r.value("id", "");
        json v = r.value("value", json(""));
        if (!id.empty() && v != options::get(id)) options::set(id, v);
      }
  });
  ui::onEvent("padsetup", [](const ui::Event& e) {
    if (e.args.empty()) return;
    if (e.args[0] == "skip" && g_wiz.on) wizNext();
    else if (e.args[0] == "cancel" || e.args[0] == "close") ui::close("ui/shell/padsetup.rml", std::max(0, e.player));
  });
  ui::onEvent("calibrate", [](const ui::Event& e) {
    if (!e.args.empty() && e.args[0] == "again") g_cal.phase = 0, g_cal.t = 0;
  });
}

}  // namespace kosmos
