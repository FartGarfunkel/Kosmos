// kit_core.cpp: what every gameplay kit shares (kits.h): events to C++ / behaviours / Luau, module-tagged registries,
// actor shapes, local players (project "kits.player" components), input defaults, floating text, dice with seeded
// streams, data-file helpers, the one per-frame hook that runs the kits in order, kits.* / roll commands and the
// "Gameplay" editor panel.
#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <set>

#include "anim.h"
#include "graphics.h"
#include "kit_internal.h"
#include "mods.h"
#include "nav.h"
#include "savegame.h"
#include "ui.h"

namespace kosmos {

namespace kiti {
void luaSend(Scene& sc, const kit::Event& ev);   // kit_lua.cpp

// ---- small helpers ---------------------------------------------------------------------------------------------------
std::map<std::string, float> parsePairs(const std::string& s) {
  std::map<std::string, float> out;
  std::string cur;
  auto flush = [&] {
    size_t c = cur.find_first_of(":=");
    if (c != std::string::npos && c > 0) out[cur.substr(0, c)] = (float)num(cur.substr(c + 1), 0);
    else if (!cur.empty()) out[cur] = 1;
    cur.clear();
  };
  for (char ch : s) {
    if (ch == ' ' || ch == ',' || ch == ';' || ch == '\t' || ch == '\n') flush();
    else cur += ch;
  }
  flush();
  return out;
}
std::string formatPairs(const std::map<std::string, float>& m) {
  std::string s;
  for (auto& [k, v] : m) s += (s.empty() ? "" : " ") + k + ":" + strf("%g", v);
  return s;
}

// ---- module epochs (game-module registrations die with the module, see ui.cpp's ModuleSentinel) ---------------------
static std::vector<std::function<void(u64)>>& dropFns() {
  static std::vector<std::function<void(u64)>> v;
  return v;
}
struct Sentinel {
  u64 epoch = 0;
  ~Sentinel() {
    for (auto& f : dropFns()) f(epoch);
  }
};
static std::weak_ptr<Sentinel> g_sentinel;
static u64 g_epoch = 0;
u64 moduleEpoch() {
  if (currentModule() == 0) return 0;
  if (auto s = g_sentinel.lock()) return s->epoch;
  auto s = std::make_shared<Sentinel>();
  s->epoch = ++g_epoch;
  g_sentinel = s;
  engine().addUpdateHook([s](double) {});   // tagged with the game module: dropped (and s with it) when it unloads
  return s->epoch;
}
void onEpochDrop(std::function<void(u64)> fn) { dropFns().push_back(std::move(fn)); }

// ---- frames and players -----------------------------------------------------------------------------------------------
WorldXf frameXf(const Scene& sc) { return sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{}; }
dvec3 upAt(const Scene& sc, dvec3 w) {
  WorldXf fx = frameXf(sc);
  if (Entity* f = sc.get(sc.activeFrame))
    if (Terrain* t = f->get<Terrain>(); t && t->rt) return fx.rot * t->rt->upAt(fx.toLocal(w));
  dvec3 g = physics().ready() ? physics().gravityAt(fx.toLocal(w)) : dvec3(0, -9.81, 0);
  return glm::length(g) > 1e-6 ? -glm::normalize(fx.rot * g) : fx.rot * dvec3(0, 1, 0);
}
bool playing() { return engine().playing() && !engine().paused; }
bool kbmFor(int pad) { return pad < 0 && engine().gameInput; }
std::vector<PlayerView> localPlayers() {
  std::vector<PlayerView> v;
  Engine& en = engine();
  for (auto& lp : en.players) {
    if (!lp.entity || !en.scene.get(lp.entity)) continue;
    PlayerView pv;
    pv.index = lp.index;
    pv.pad = lp.pad;
    pv.entity = lp.entity;
    pv.eye = lp.cam.pos;
    pv.fwd = lp.cam.forward();
    v.push_back(pv);
  }
  return v;
}
std::string bindingLabel(const std::string& action, bool pad) {
  json& b = actions().bindings();
  if (!b.contains(action) || !b[action].is_array()) return action;
  for (auto& x : b[action]) {
    if (!x.is_string()) continue;
    std::string s = x.get<std::string>();
    size_t c = s.find(':');
    if (c == std::string::npos) continue;
    std::string kind = s.substr(0, c), name = s.substr(c + 1);
    if (pad && (kind == "pad" || kind == "axis")) {
      if (name == "Up" || name == "Down" || name == "Left" || name == "Right") return "D-pad " + name;
      if (!name.empty() && (name.back() == '+' || name.back() == '-')) name.pop_back();
      return name;
    }
    if (!pad && kind == "key") return name;
    if (!pad && kind == "mouse") return name == "left" ? "LMB" : name == "right" ? "RMB" : "MMB";
  }
  return action;
}

Frame& frameLists(Scene& sc) {
  static Frame f;
  if (f.frame == engine().frame) return f;
  f.frame = engine().frame;
  f.actors.clear();
  std::set<u32> local;
  for (auto& lp : engine().players)
    if (lp.entity) local.insert(lp.entity);
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (e->get<Health>() || local.count(id) || (e->get<NavAgent>() && e->get<Perception>())) f.actors.push_back(id);
  }
  std::sort(f.actors.begin(), f.actors.end());
  return f;
}

// ---- data files ---------------------------------------------------------------------------------------------------------
std::vector<std::string> dataFiles(const std::string& dir) {
  std::vector<std::string> out;
  for (const std::string& d : {paths::data(dir), paths::project().empty() ? std::string() : paths::projectFile("data/" + dir)}) {
    if (d.empty()) continue;
    std::vector<std::string> fs;
    for (auto& f : listDir(d))
      if (f.size() > 5 && f.substr(f.size() - 5) == ".json") fs.push_back(d + "/" + f);
    std::sort(fs.begin(), fs.end());
    out.insert(out.end(), fs.begin(), fs.end());
  }
  mods::extendDataFiles(dir, out);   // (polishC) player mods' data: merged into these, and their own files
  return out;
}
i64 filesStamp(const std::vector<std::string>& files) {
  u64 h = files.size();
  for (auto& f : files) h = hashCombine(h, hashCombine(hashString(f), (u64)fileMTime(f)));
  // never negative: callers keep -1 for "not loaded yet". A raw 64-bit hash was negative for about half of all install
  // paths, and then quests/dialogue reloaded on every lookup, freeing the definitions a loop was reading (crash)
  return (i64)(h >> 1);
}
std::string resolveData(const std::string& rel) {
  if (!paths::project().empty()) {
    std::string p = paths::projectFile(rel);
    if (fileExists(p)) return p;
    p = paths::projectFile("data/" + rel);
    if (fileExists(p)) return p;
  }
  std::string d = paths::data(rel);
  return fileExists(d) ? d : std::string();
}

}  // namespace kiti

using namespace kiti;

// ---- events ---------------------------------------------------------------------------------------------------------------
namespace kit {
namespace {
struct Handler { std::string name; EventFn fn; u64 epoch; };
struct BHandler { std::string behaviour, name; BehaviourEventFn fn; u64 epoch; };
std::vector<Handler>& handlers() { static std::vector<Handler> v; return v; }
std::vector<BHandler>& bhandlers() { static std::vector<BHandler> v; return v; }
int g_depth = 0;
}  // namespace

void on(const std::string& name, EventFn fn) { handlers().push_back({name, std::move(fn), moduleEpoch()}); }
void onBehaviour(const std::string& behaviour, const std::string& name, BehaviourEventFn fn) {
  bhandlers().push_back({behaviour, name, std::move(fn), moduleEpoch()});
}
void send(Scene& sc, const std::string& name, u32 entity, u32 other, const json& args) {
  if (g_depth > 16) {   // an event handler that sends the event that called it...
    KWARN("kits: event '%s' nested too deep (a handler loop?)", name.c_str());
    return;
  }
  g_depth++;
  Event ev{name, entity, other, args.is_object() ? args : json{{"value", args}}};
  std::vector<Handler> hs = handlers();   // (handlers may register more)
  for (auto& h : hs)
    if (h.name == name || h.name == "*") h.fn(sc, ev);
  if (Entity* e = sc.get(entity))
    if (Script* s = e->get<Script>()) {
      std::vector<BHandler> bs = bhandlers();
      for (auto& h : bs)
        if (h.name == name && h.behaviour == s->behaviour) {
          h.fn(sc, *e, *s, ev);
          if (!sc.get(entity)) break;
        }
    }
  luaSend(sc, ev);
  g_depth--;
  kiti::netForward(sc, ev);   // the server: events about a client's player also reach its machine (kit_net.cpp)
}

// ---- entities ---------------------------------------------------------------------------------------------------------------
Entity* entityArg(const std::string& s) {
  Engine& en = engine();
  if (s == "player" || s == "player1") return en.scene.get(playerEntity(0));
  if (s.rfind("player", 0) == 0 && s.size() > 6 && std::isdigit((unsigned char)s[6])) return en.scene.get(playerEntity(std::atoi(s.c_str() + 6) - 1));
  if (s == "selected") return en.scene.get(editorSelection());
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return en.scene.get((u32)std::stoul(s));
  return en.scene.find(s);
}
u32 playerEntity(int i) {
  Engine& en = engine();
  return i >= 0 && i < (int)en.players.size() ? en.players[i].entity : 0;
}
int localPlayerOf(u32 entity) {
  if (!entity) return -1;
  for (auto& lp : engine().players)
    if (lp.entity == entity) return lp.index;
  return -1;
}
std::string displayName(const Entity& e) { return e.name; }

bool actorShape(const Scene& sc, const Entity& e, ActorShape& out) {
  WorldXf xf = sc.world(&e);
  out.up = upAt(sc, xf.pos);
  if (NavAgent* na = e.get<NavAgent>()) {
    out.base = xf.pos;
    out.height = na->height;
    out.radius = na->radius;
    return true;
  }
  if (Character* ch = engine().character(e.id, false)) {
    out.height = ch->height;
    out.radius = ch->radius;
    WorldXf px = sc.world(e.parent);   // its own frame (a planet, space, or a ship's inside: flight.h), not the active one
    out.up = glm::normalize(px.rot * dvec3(ch->up()));
    out.base = px.toWorld(ch->position()) - out.up * (double)(ch->height * 0.5f);
    return true;
  }
  if (Script* s = e.get<Script>(); s && (s->behaviour == "Character" || s->behaviour == "Player")) {
    out.height = 1.8f;
    out.radius = 0.35f;
    out.base = xf.pos - out.up * 0.9;
    return true;
  }
  if (RigidBody* rb = e.get<RigidBody>()) {
    float r = rb->shape == PropShape::Box ? std::max({rb->size.x, rb->size.y, rb->size.z}) : rb->shape == PropShape::Sphere ? rb->size.x : rb->size.y + rb->size.x;
    out.radius = rb->shape == PropShape::Capsule ? rb->size.x : r;
    out.height = 2 * r;
    out.base = xf.pos - out.up * (double)r;
    return true;
  }
  if (e.get<Health>()) {
    out.base = xf.pos;
    out.height = 1.8f;
    out.radius = 0.4f;
    return true;
  }
  return false;
}
dvec3 actorCenter(const Scene& sc, const Entity& e) {
  ActorShape s;
  if (!actorShape(sc, e, s)) return sc.world(&e).pos;
  return s.base + s.up * (double)(s.height * 0.5f);
}

// ---- floating text -------------------------------------------------------------------------------------------------------------
namespace {
struct FloatT { dvec3 pos; std::string text; vec4 color; float t = 0, life = 1.2f, rise = 0.8f; dvec3 up{0, 1, 0}; };
std::vector<FloatT>& floats() { static std::vector<FloatT> v; return v; }
}  // namespace
void floatText(dvec3 pos, const std::string& text, vec4 color, float seconds, float rise) {
  if (engine().server) return;
  auto& v = floats();
  if (v.size() > 200) v.erase(v.begin());
  FloatT f;
  f.pos = pos;
  f.text = text;
  f.color = color;
  f.life = std::max(0.1f, seconds);
  f.rise = rise;
  f.up = upAt(engine().scene, pos);
  v.push_back(std::move(f));
}
}  // namespace kit

namespace kiti {
// Floating text (damage numbers, "Halt!") is drawn by the game UI: ui/floats.rml (engine default in data/ui; a project's
// file wins) bound to "floats" [{text, x, y (% of the view), size (dp), color, alpha}], one document per local player,
// so it is styled, localised and scaled like the rest of the game's UI. Without RmlUi (a document that would not
// open) the old ImGui drawing stays as a fallback.
static const char* FLOATS_DOC = "ui/floats.rml";
static void drawFloatsImGui(LocalPlayer& p, ivec4 r) {

  auto& v = kit::floats();
  if (v.empty() || r.z <= 0 || r.w <= 0) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImFont* font = engine().bigFont ? engine().bigFont : ImGui::GetFont();
  mat4 vp = p.cam.proj(r.z / (float)r.w) * p.cam.view();
  for (auto& f : v) {
    float k = f.t / f.life;
    dvec3 w = f.pos + f.up * (double)(f.rise * k);
    vec4 c = vp * vec4(vec3(w - p.cam.pos), 1);
    if (c.w <= 0.01f) continue;
    vec2 ndc = vec2(c) / c.w;
    if (std::abs(ndc.x) > 1.1f || std::abs(ndc.y) > 1.1f) continue;
    float dist = (float)glm::distance(w, p.cam.pos);
    float size = std::clamp(34.0f * 6.0f / std::max(dist, 1.0f), 14.0f, 34.0f) * (r.w / 900.0f + 0.3f);
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, f.text.c_str());
    ImVec2 at(r.x + (ndc.x * 0.5f + 0.5f) * r.z - ts.x * 0.5f, r.y + (0.5f - ndc.y * 0.5f) * r.w - ts.y * 0.5f);
    float a = k < 0.7f ? 1.0f : 1.0f - (k - 0.7f) / 0.3f;
    ImU32 shadow = IM_COL32(0, 0, 0, (int)(170 * a * f.color.a));
    ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(f.color.r, f.color.g, f.color.b, f.color.a * a));
    dl->AddText(font, size, ImVec2(at.x + 2, at.y + 2), shadow, f.text.c_str());
    dl->AddText(font, size, at, col, f.text.c_str());
  }
}

// the floats as the game UI shows them to one local player (false: no UI document: the ImGui fallback draws)
static bool floatsUi(LocalPlayer& p, ivec4 r) {
  static std::array<int, 8> state{};   // 0 not tried, 1 open, -1 could not open
  static std::array<size_t, 8> shown{};
  if (p.index < 0 || p.index >= 8 || r.z <= 0 || r.w <= 0) return false;
  int& st = state[(size_t)p.index];
  auto& v = kit::floats();
  if (st < 0) return false;
  if (st == 0) {
    if (v.empty()) return true;
    st = ui::open(FLOATS_DOC, p.index) >= 0 && ui::isOpen(FLOATS_DOC, p.index) ? 1 : -1;
    if (st < 0) KWARN("kits: %s did not open: floating text drawn with ImGui", FLOATS_DOC);
    if (st < 0) return false;
  }
  if (!ui::isOpen(FLOATS_DOC, p.index)) ui::open(FLOATS_DOC, p.index);   // (closed by a "close all": back)
  if (v.empty() && shown[(size_t)p.index] == 0) return true;
  mat4 vp = p.cam.proj(r.z / (float)r.w) * p.cam.view();
  json a = json::array();
  for (auto& f : v) {
    float k = f.t / f.life;
    dvec3 w = f.pos + f.up * (double)(f.rise * k);
    vec4 c = vp * vec4(vec3(w - p.cam.pos), 1);
    if (c.w <= 0.01f) continue;
    vec2 ndc = vec2(c) / c.w;
    if (std::abs(ndc.x) > 1.1f || std::abs(ndc.y) > 1.1f) continue;
    float dist = (float)glm::distance(w, p.cam.pos);
    float alpha = (k < 0.7f ? 1.0f : 1.0f - (k - 0.7f) / 0.3f) * f.color.a;
    a.push_back(json{{"text", f.text}, {"x", (ndc.x * 0.5f + 0.5f) * 100.0f}, {"y", (0.5f - ndc.y * 0.5f) * 100.0f},
                     {"size", std::clamp(34.0f * 6.0f / std::max(dist, 1.0f), 14.0f, 34.0f)},
                     {"color", strf("rgba(%d,%d,%d,%d)", (int)(f.color.r * 255), (int)(f.color.g * 255), (int)(f.color.b * 255), (int)(alpha * 255))}});
  }
  shown[(size_t)p.index] = a.size();
  ui::setVar("floats", a, p.index);
  return true;
}

// ---- players: components from project.json "kits": {"player": {"Health": {...}, ...}} ------------------------------------------------
void applyComponentJson(Scene& sc, Entity& e, const std::string& type, const json& cj, bool replace) {
  const ComponentType* t = componentType(type);
  if (!t) {
    KWARN("kits: unknown component '%s'", type.c_str());
    return;
  }
  Component* c = e.get(type);
  if (c && !replace) return;   // (a loaded save already has it, with its own values)
  if (!c) c = sc.addComponent(&e, type);
  if (!c) return;
  for (auto& f : t->fields)
    if (cj.contains(f.name)) fieldSet(c, f, cj[f.name]);
  c->load(sc, cj);
  c->onEdited(sc, t->fields.empty() ? Field{} : t->fields[0]);
}
json componentJson(const Component& c) {
  json j = json::object();
  if (const ComponentType* t = componentType(c.typeName()))
    for (auto& f : t->fields) j[f.name] = fieldGet(const_cast<Component*>(&c), f);
  c.save(j);
  return j;
}
void applyPlayerTemplate(Scene& sc, Entity& e) {
  const json& pj = engine().project;
  if (!pj.contains("kits") || !pj["kits"].contains("player") || !pj["kits"]["player"].is_object()) return;
  for (auto& [type, cj] : pj["kits"]["player"].items()) applyComponentJson(sc, e, type, cj, false);
}
static std::set<u32> g_setUp;   // players given the template this play (cleared at stop: ids come back next play)
static void setupPlayers(Scene& sc) {
  auto& done = g_setUp;
  for (auto& lp : engine().players) {
    Entity* e = sc.get(lp.entity);
    if (!e || done.count(e->id)) continue;
    done.insert(e->id);
    applyPlayerTemplate(sc, *e);   // (a client's: the server's own template and record replace these: kit_net.cpp)
  }
  if (done.size() > 4096) done.clear();
}

// engine defaults for the kits' actions (a project's data/input.json may bind them otherwise)
static void ensureActions() {
  json& b = actions().bindings();
  if (!b.contains("interact")) b["interact"] = json::array({"key:E", "pad:X"});
  if (!b.contains("inventory")) b["inventory"] = json::array({"key:I", "key:Tab", "pad:Up"});
}

// ---- dice ---------------------------------------------------------------------------------------------------------------------
static u64 g_diceSeed = 0x6b6f736d6f73ull;
static std::map<std::string, Rng>& streams() {
  static std::map<std::string, Rng> m;
  return m;
}
}  // namespace kiti

std::string DiceRoll::text() const {
  if (!ok()) return expr + ": " + error;
  std::string r = expr + " = [";
  for (size_t i = 0; i < rolls.size(); i++) r += (i ? ", " : "") + std::to_string(rolls[i]);
  r += "]";
  if (kept.size() != rolls.size()) {
    r += " kept [";
    for (size_t i = 0; i < kept.size(); i++) r += (i ? ", " : "") + std::to_string(kept[i]);
    r += "]";
  }
  return r + " = " + std::to_string(total) + (crit ? " (critical)" : fumble ? " (fumble)" : "");
}

namespace dice {
Rng& stream(const std::string& name) {
  auto& m = streams();
  auto it = m.find(name);
  if (it == m.end()) it = m.emplace(name, Rng(hashCombine(g_diceSeed, hashString(name)))).first;
  return it->second;
}
void seed(u64 s) {
  g_diceSeed = s;
  streams().clear();
}
u64 seed() { return g_diceSeed; }

DiceRoll roll(const std::string& exprIn, Rng& rng) {
  DiceRoll out;
  out.expr = exprIn;
  std::string e;
  for (char c : exprIn)
    if (!std::isspace((unsigned char)c)) e += (char)std::tolower((unsigned char)c);
  if (e.empty()) {
    out.error = "empty expression";
    return out;
  }
  size_t i = 0;
  int d20s = 0, d20Kept = 0;
  auto readInt = [&](int& v) {
    size_t b = i;
    while (i < e.size() && std::isdigit((unsigned char)e[i])) i++;
    if (i == b) return false;
    v = std::atoi(e.substr(b, i - b).c_str());
    return true;
  };
  int sign = 1;
  bool first = true;
  while (i < e.size()) {
    if (!first) {
      if (e[i] == '+') sign = 1;
      else if (e[i] == '-') sign = -1;
      else {
        out.error = strf("unexpected '%c' at %d", e[i], (int)i);
        return out;
      }
      i++;
    } else if (e[i] == '-' || e[i] == '+') {
      sign = e[i] == '-' ? -1 : 1;
      i++;
    }
    first = false;
    int n = 1;
    bool hasN = readInt(n);
    if (i < e.size() && e[i] == 'd') {
      i++;
      int sides = 0;
      if (i < e.size() && e[i] == '%') sides = 100, i++;
      else if (!readInt(sides)) {
        out.error = "missing die size after 'd'";
        return out;
      }
      if (n < 1 || n > 1000 || sides < 1 || sides > 100000) {
        out.error = "dice out of range (1..1000 dice of 1..100000 sides)";
        return out;
      }
      int keepHi = -1, keepLo = -1;
      if (e.compare(i, 3, "adv") == 0) i += 3, n = std::max(n, 2), keepHi = 1;
      else if (e.compare(i, 3, "dis") == 0) i += 3, n = std::max(n, 2), keepLo = 1;
      else if (e.compare(i, 2, "kh") == 0 || e.compare(i, 2, "kl") == 0) {
        bool hi = e[i + 1] == 'h';
        i += 2;
        int k = 1;
        readInt(k);
        (hi ? keepHi : keepLo) = std::clamp(k, 0, n);
      } else if (i < e.size() && e[i] == 'k') {
        i++;
        int k = 1;
        readInt(k);
        keepHi = std::clamp(k, 0, n);
      }
      std::vector<int> rs;
      for (int k = 0; k < n; k++) rs.push_back(1 + (int)(rng.next() % (u64)sides));
      out.rolls.insert(out.rolls.end(), rs.begin(), rs.end());
      std::vector<int> kept = rs;
      if (keepHi >= 0 || keepLo >= 0) {
        std::sort(kept.begin(), kept.end(), [&](int a, int b) { return keepHi >= 0 ? a > b : a < b; });
        kept.resize(keepHi >= 0 ? keepHi : keepLo);
      }
      for (int v : kept) out.total += sign * v;
      out.kept.insert(out.kept.end(), kept.begin(), kept.end());
      if (sides == 20) {
        d20s++;
        if (kept.size() == 1) d20Kept = kept[0];
      }
    } else if (hasN) {
      out.total += sign * n;
    } else {
      out.error = strf("expected a number or dice at %d", (int)i);
      return out;
    }
  }
  if (d20s == 1 && d20Kept) out.crit = d20Kept == 20, out.fumble = d20Kept == 1;
  return out;
}
DiceRoll roll(const std::string& expr, const std::string& s) { return roll(expr, stream(s)); }
int d20(int modifier, int advantage, const std::string& s) {
  std::string ex = advantage > 0 ? "1d20adv" : advantage < 0 ? "1d20dis" : "1d20";
  return roll(ex, stream(s)).total + modifier;
}
}  // namespace dice

// ---- the Gameplay panel ------------------------------------------------------------------------------------------------------
namespace kiti {
static void panel() {
  Engine& en = engine();
  Scene& sc = en.scene;
  static char entBuf[64] = "player";
  ImGui::SetNextItemWidth(140);
  ImGui::InputText("Entity", entBuf, sizeof entBuf);
  ImGui::SameLine();
  if (ImGui::SmallButton("Selected")) snprintf(entBuf, sizeof entBuf, "%u", editorSelection());
  Entity* e = kit::entityArg(entBuf);
  if (!e) ImGui::TextDisabled("no such entity (player works while playing)");
  if (e && ImGui::CollapsingHeader("Health", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (Health* h = e->get<Health>()) {
      ImGui::ProgressBar(h->fraction(), ImVec2(-1, 0), strf("%.0f / %.0f%s", h->current, h->max, h->dead ? " (dead)" : "").c_str());
      if (ImGui::SmallButton("-10")) kit::damage(sc, e->id, 10, "physical");
      ImGui::SameLine();
      if (ImGui::SmallButton("+10")) kit::heal(sc, e->id, 10);
      ImGui::SameLine();
      if (ImGui::SmallButton("Kill")) kit::kill(sc, e->id);
      ImGui::SameLine();
      if (ImGui::SmallButton("Revive")) kit::revive(sc, e->id);
    } else if (ImGui::SmallButton("Add Health")) sc.add<Health>(e);
  }
  if (e && ImGui::CollapsingHeader("Stats and effects")) {
    if (Stats* st = e->get<Stats>()) {
      for (auto& s : st->names()) {
        StatLine l = st->explain(s);
        if (ImGui::TreeNode(s.c_str(), "%s = %g%s", s.c_str(), l.total, l.clamped ? " (clamped)" : "")) {
          for (auto& src : l.sources)
            ImGui::BulletText("%s%g%s  %s%s", src.op == ModOp::Add && src.value >= 0 ? "+" : "", src.op == ModOp::Percent ? src.value * 100 : src.value,
                              src.op == ModOp::Percent ? "%" : src.op == ModOp::Override ? " (set)" : "", src.what.c_str(), src.secs >= 0 ? strf(" (%.0fs)", src.secs).c_str() : "");
          ImGui::TreePop();
        }
      }
      for (auto& fx : st->effects) ImGui::BulletText("effect %s lv %d x%d  %.1fs", fx.id.c_str(), fx.level + 1, fx.stacks, fx.secs);
    } else if (ImGui::SmallButton("Add Stats")) sc.add<Stats>(e);
    static char fxBuf[32] = "regen";
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("##fx", fxBuf, sizeof fxBuf);
    ImGui::SameLine();
    if (ImGui::SmallButton("Apply effect")) stats::applyEffect(sc, e->id, fxBuf);
  }
  if (e && ImGui::CollapsingHeader("Inventory")) {
    if (Inventory* inv = e->get<Inventory>()) {
      ImGui::Text("%d slots, %.1f / %s kg", inv->size, inv->weight(), inv->maxWeight > 0 ? strf("%.0f", inv->maxWeight).c_str() : "-");
      for (int i = 0; i < (int)inv->slots.size(); i++) {
        auto& s = inv->slots[i];
        if (s.empty()) continue;
        ImGui::BulletText("%d: %s x%d%s", i, items::name(s.id).c_str(), s.n, s.wear > 0 ? strf(" (%.0f%% worn)", s.wear * 100).c_str() : "");
        ImGui::SameLine();
        ImGui::PushID(i);
        if (ImGui::SmallButton("use")) items::use(sc, e->id, i);
        ImGui::SameLine();
        if (ImGui::SmallButton("drop")) items::drop(sc, e->id, i);
        ImGui::PopID();
      }
      static char giveBuf[48] = "";
      ImGui::SetNextItemWidth(140);
      ImGui::InputText("##give", giveBuf, sizeof giveBuf);
      ImGui::SameLine();
      if (ImGui::SmallButton("Give")) items::give(sc, e->id, giveBuf, 1);
    } else if (ImGui::SmallButton("Add Inventory")) sc.add<Inventory>(e);
  }
  if (e && ImGui::CollapsingHeader("AI")) {
    if (Brain* b = e->get<Brain>()) {
      ImGui::Text("tree %s: %s  node %s", b->tree.c_str(), b->status.c_str(), b->node.c_str());
      ImGui::TextWrapped("%s", b->blackboard.dump().c_str());
    }
    if (Perception* p = e->get<Perception>()) {
      ImGui::Text("faction %s, target %u", p->faction.c_str(), p->target);
      for (auto& k : p->known) ImGui::BulletText("%u %s%s %.1f m", k.entity, k.visible ? "seen" : "remembered", k.hostile ? " hostile" : "", k.dist);
    }
  }
  if (ImGui::CollapsingHeader("Item database")) {
    static char filt[32] = "";
    ImGui::InputText("Filter", filt, sizeof filt);
    for (auto& d : items::all()) {
      if (filt[0] && d.id.find(filt) == std::string::npos && d.name.find(filt) == std::string::npos) continue;
      ImGui::BulletText("%s  %s  x%d  %.2f kg%s%s", d.id.c_str(), d.name.c_str(), d.maxStack, d.weight, d.equip.empty() ? "" : "  equip:", d.equip.c_str());
    }
    ImGui::Text("%d recipes", (int)crafting::all().size());
    if (ImGui::SmallButton("Reload items and recipes")) items::reload();
  }
  if (ImGui::CollapsingHeader("Dice")) {
    static char ex[48] = "2d6+3";
    static std::string last;
    ImGui::SetNextItemWidth(140);
    ImGui::InputText("##dice", ex, sizeof ex);
    ImGui::SameLine();
    if (ImGui::SmallButton("Roll")) last = dice::roll(ex).text();
    ImGui::TextWrapped("%s", last.c_str());
  }
  if (ImGui::CollapsingHeader("Brains")) {
    int n = 0;
    for (auto& [id, ent] : sc.entities())
      if (Brain* b = ent->get<Brain>()) {
        n++;
        ImGui::BulletText("%s: %s %s", ent->name.c_str(), b->status.c_str(), b->node.c_str());
      }
    ImGui::Text("%d brain(s), budget %.1f ms per frame", n, ai::budgetMs());
    if (ImGui::SmallButton("Reload trees")) ai::reloadTrees();
  }
}
}  // namespace kiti

// ---- registration and the frame -------------------------------------------------------------------------------------------
void registerKits() {
  using namespace kiti;
  registerInteract();
  registerHealth();
  registerItems();
  registerCrafting();
  registerStats();
  registerWater();
  registerPerception();
  registerBrains();
  registerDialogue();
  registerQuests();
  registerDialogueEditor();
  registerCombat();
  registerWeapons();
  registerKitLua();
  registerKitNet();
  // kits + animation: a Ragdoll on the actor (or on its model) takes over at death, pushed the way the blow went;
  // a revive blends back to the animation
  auto ragdollOf = [](Scene& sc, Entity& e) -> u32 {
    if (e.get<Ragdoll>()) return e.id;
    for (u32 ch : e.children)
      if (Entity* c = sc.get(ch); c && c->get<Ragdoll>()) return ch;
    return 0;
  };
  kit::onDeath([ragdollOf](Scene& sc, Entity& e, const DamageInfo& d) {
    if (u32 r = ragdollOf(sc, e)) animRagdoll(r, true, d.dir * std::max(2.0f, d.knockback));
  });
  kit::on("revived", [ragdollOf](Scene& sc, const kit::Event& ev) {
    if (Entity* e = sc.get(ev.entity))
      if (u32 r = ragdollOf(sc, *e); r && animRagdollActive(r)) animRagdoll(r, false);
  });
  // (polishA) hit reactions: a hurt actor whose Ragdoll has hitReactions gives way where it was struck for a moment
  // (animRagdollHit: a powered partial ragdoll; the controller keeps moving it). Only where it is simulated.
  kit::on("hurt", [ragdollOf](Scene& sc, const kit::Event& ev) {
    Entity* e = sc.get(ev.entity);
    if (!e || (engine().simulates && !engine().simulates(*e))) return;
    if (const Health* h = e->get<Health>(); h && (h->dead || h->current <= 0)) return;   // (death goes limp instead)
    u32 r = ragdollOf(sc, *e);
    Entity* re = sc.get(r);
    const Ragdoll* rc = re ? re->get<Ragdoll>() : nullptr;
    if (!rc || !rc->hitReactions) return;
    dvec3 c = kit::actorCenter(sc, *e);
    dvec3 at = c;
    if (auto pj = ev.args.find("point"); pj != ev.args.end() && pj->is_array() && pj->size() == 3) at = dvec3((*pj)[0].get<double>(), (*pj)[1].get<double>(), (*pj)[2].get<double>());
    Entity* src = sc.get(ev.other);
    dvec3 d = src ? at - kit::actorCenter(sc, *src) : at - c;
    if (glm::length(d) < 1e-4) d = sc.world(e).rot * dvec3(0, 0, 1);
    float amount = ev.args.value("amount", 10.0f), mx = std::max(1.0f, ev.args.value("max", 100.0f));
    float speed = std::clamp(1.5f + 12.0f * amount / mx, 1.5f, 6.0f);   // m/s given to the struck part
    animRagdollHit(r, at, vec3(glm::normalize(d)) * speed);
  });
  Engine& en = engine();
  en.addUpdateHook([](double dt) {
    Engine& E = engine();
    Scene& sc = E.scene;
    ensureActions();
    static double nextCheck = 0;
    if (E.time > nextCheck) {   // data files changed on disk: hot reload
      nextCheck = E.time + 1.0;
      itemsReloadIfChanged();
      statsReloadIfChanged();
      factionsReloadIfChanged();
      brainsReloadIfChanged();
    }
    auto& fl = kit::floats();
    for (auto& f : fl) f.t += (float)dt;
    std::erase_if(fl, [](auto& f) { return f.t >= f.life; });
    // (in a network session each machine simulates the entities it owns: kit_net.cpp)
    double step = E.paused || !sc.playing ? 0.0 : dt;
    if (sc.playing) setupPlayers(sc);
    else g_setUp.clear();
    stats::update(sc, step);
    healthFrame(sc, step);
    itemsFrame(sc, step);
    crafting::update(sc, step);
    interactFrame(sc, step);
    waterFrame(sc, step);
    perceptionFrame(sc, step);
    brainsFrame(sc, step);
    dialogueFrame(sc, dt);
    combatFrame(sc, step);
    weaponsFrame(sc, step);
    questFrame(sc, step);
    itemsUi(sc);
  });
  en.addHud([](LocalPlayer& p, ivec4 r) {
    if (!floatsUi(p, r)) drawFloatsImGui(p, r);
  });
  // dice streams travel with save games, so rolls replay the same after a load
  saves::addHook("kits.dice", [] {
    json st = json::object();
    for (auto& [k, r] : streams()) st[k] = std::to_string(r.s);
    return json{{"seed", std::to_string(g_diceSeed)}, {"streams", st}};
  }, [](const json& j, const std::string&) {
    g_diceSeed = std::stoull(j.value("seed", std::string("0")));
    streams().clear();
    if (j.contains("streams"))
      for (auto& [k, v] : j["streams"].items()) {
        Rng r(0);
        r.s = std::stoull(v.get<std::string>());
        streams().emplace(k, r);
      }
  });
  registerCommand("roll", "roll <dice> [stream]: roll dice (2d6+3, 1d20adv+5, 4d6kh3, d%) on a seeded stream (default dice)", [](auto& a) {
    if (a.size() < 2) return fail("roll <dice expression>");
    DiceRoll r = dice::roll(a[1], a.size() > 2 ? a[2] : std::string("dice"));
    if (!r.ok()) return fail(r.error);
    return json{{"total", r.total}, {"rolls", r.rolls}, {"kept", r.kept}, {"text", r.text()}, {"crit", r.crit}, {"fumble", r.fumble}};
  });
  registerCommand("dice.seed", "dice.seed [n]: the seed of every dice stream (reseeds them)", [](auto& a) {
    if (a.size() > 1) dice::seed(std::stoull(a[1]));
    return json(std::to_string(dice::seed()));
  });
  registerCommand("kits.status", "kits.status: what the gameplay kits hold (items, recipes, effects, brains, players)", [](auto&) {
    Scene& sc = engine().scene;
    int hp = 0, inv = 0, br = 0, per = 0, wv = 0, it = 0;
    for (auto& [id, e] : sc.entities()) {
      hp += e->get<Health>() != nullptr;
      inv += e->get<Inventory>() != nullptr;
      br += e->get<Brain>() != nullptr;
      per += e->get<Perception>() != nullptr;
      wv += e->get<WaterVolume>() != nullptr;
      it += e->get<Interactable>() != nullptr;
    }
    json pl = json::array();
    for (auto& lp : engine().players) {
      json p = {{"index", lp.index}, {"entity", lp.entity}, {"target", kit::interactTarget(lp.index)}};
      if (Entity* e = sc.get(lp.entity)) {
        if (Health* h = e->get<Health>()) p["health"] = h->current, p["dead"] = h->dead;
        if (Inventory* iv = e->get<Inventory>()) p["items"] = items::count(*iv, ""), p["weight"] = iv->weight();
      }
      pl.push_back(p);
    }
    return json{{"items", items::all().size()}, {"recipes", crafting::all().size()}, {"effects", stats::effects().size()},
                {"entities", {{"Health", hp}, {"Inventory", inv}, {"Brain", br}, {"Perception", per}, {"WaterVolume", wv}, {"Interactable", it}}},
                {"players", pl}};
  });
  // test helpers for agents and scripted playtests: stand a player near something, and look at it
  registerCommand("kits.goto", "kits.goto <entity> [distance] [player]: put a local player's character in front of an entity, facing it", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* t = kit::entityArg(a.size() > 1 ? a[1] : "");
    int p = a.size() > 3 ? (int)num(a[3]) : 0;
    Entity* pe = sc.get(kit::playerEntity(p));
    Character* ch = pe ? engine().character(pe->id, false) : nullptr;
    if (!t || !ch) return fail("kits.goto <entity> [distance] [player] (while playing)");
    double d = a.size() > 2 ? num(a[2], 2) : 2.0;
    dvec3 tw = kit::actorCenter(sc, *t), me = fromFrame(sc, ch->position()), up = upAt(sc, tw);
    dvec3 away = me - tw;
    away -= up * glm::dot(away, up);
    away = glm::length(away) > 1e-3 ? glm::normalize(away) : dvec3(0, 0, 1);
    dvec3 to = toFrame(sc, tw + away * d);
    if (Entity* f = sc.get(sc.activeFrame))
      if (Terrain* tr = f->get<Terrain>(); tr && tr->rt) to = tr->rt->groundBelow(to + dvec3(0, 3, 0)) + tr->rt->upAt(to) * (double)(ch->height * 0.5f + 0.05f);
    ch->setPosition(to);
    ch->setVelocity(vec3(0));
    pe->pos = to;
    return runCommand(strf("kits.face %u %d", t->id, p));
  });
  registerCommand("kits.face", "kits.face <entity | x y z> [player]: turn a local player (built-in Character) to look at it", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 w;
    int p = 0;
    if (a.size() >= 4) w = dvec3(num(a[1]), num(a[2]), num(a[3])), p = a.size() > 4 ? (int)num(a[4]) : 0;
    else if (Entity* t = kit::entityArg(a.size() > 1 ? a[1] : "")) {
      w = kit::actorCenter(sc, *t);
      if (Interactable* it = t->get<Interactable>()) w = sc.world(t).toWorld(dvec3(it->offset));
      p = a.size() > 2 ? (int)num(a[2]) : 0;
    } else return fail("kits.face <entity | x y z> [player]");
    Entity* pe = sc.get(kit::playerEntity(p));
    Script* s = pe ? pe->get<Script>() : nullptr;
    if (!s || p >= (int)engine().players.size()) return fail("no such player");
    WorldXf fx = frameXf(sc);
    dvec3 eye = engine().players[p].cam.pos;
    if (Character* ch = engine().character(pe->id, false))   // (the camera follows next frame: use the body)
      eye = fx.toWorld(ch->position() + dvec3(ch->up()) * (double)(ch->height * 0.5f - 0.12f));
    dvec3 d = glm::inverse(fx.rot) * (w - eye), up = glm::inverse(fx.rot) * upAt(sc, eye);
    dvec3 flat = d - up * glm::dot(d, up);
    if (glm::length(flat) < 1e-4) return fail("straight above or below");
    dquat q = glm::quatLookAt(glm::normalize(flat), up);
    double pitch = std::atan2(glm::dot(d, up), glm::length(flat));
    s->props["q"] = {q.w, q.x, q.y, q.z};
    s->props["pitch"] = pitch;
    return json{{"yaw", glm::degrees(std::atan2(-flat.x, -flat.z))}, {"pitch", glm::degrees(pitch)}};
  });
  editorAddPanel("Gameplay", panel);
  KLOG("kits: interaction, health, items (%d), crafting (%d), stats/effects (%d), water, AI", (int)items::all().size(), (int)crafting::all().size(),
       (int)stats::effects().size());
}

}  // namespace kosmos
