// kit_stats.cpp: stats, modifiers and status effects (kits.h §4), after DokuQuest's gear_stats (every number lists
// its sources: StatLine), balance.h (a clamp table: data/stats.json) and effects.cpp (timed effects with levels; a
// stronger running effect is kept). Effects are data (data/effects/*.json + the project's): stacking rules, ticks of
// damage or healing through the health kit, and modifiers that scale with level and stacks. No hunger, by design.
#include <algorithm>

#include "audio.h"
#include "kit_internal.h"

namespace kosmos {
using namespace kiti;

namespace {
std::vector<EffectDef>& effectDefs() { static std::vector<EffectDef> v; return v; }
std::map<std::string, stats::StatInfo>& statInfo() { static std::map<std::string, stats::StatInfo> m; return m; }
i64 g_stamp = 0;

ModOp opOf(const std::string& s) { return s == "pct" || s == "percent" || s == "%" ? ModOp::Percent : s == "set" || s == "override" ? ModOp::Override : ModOp::Add; }
const char* opName(ModOp o) { return o == ModOp::Percent ? "pct" : o == ModOp::Override ? "set" : "add"; }

std::vector<Modifier> parseMods(const json& j) {   // {"speed": {"pct": -0.3}, "armour": 2} or [{"stat", "op", "value"}]
  std::vector<Modifier> out;
  auto one = [&](const std::string& stat, const json& v) {
    if (v.is_number()) {
      Modifier m;
      m.stat = stat;
      m.value = v.get<float>();
      out.push_back(m);
    } else if (v.is_object())
      for (auto& [k, x] : v.items())
        if (x.is_number()) {
          Modifier m;
          m.stat = stat;
          m.op = opOf(k);
          m.value = x.get<float>();
          out.push_back(m);
        }
  };
  if (j.is_object())
    for (auto& [k, v] : j.items()) one(k, v);
  else if (j.is_array())
    for (auto& x : j)
      if (x.is_object() && x.contains("stat")) {
        Modifier m;
        m.stat = x["stat"].get<std::string>();
        m.op = opOf(x.value("op", std::string("add")));
        m.value = x.value("value", 0.0f);
        out.push_back(m);
      }
  return out;
}

void loadData() {
  auto files = dataFiles("effects");
  std::string sf = paths::data("stats.json"), pf = paths::project().empty() ? std::string() : paths::projectFile("data/stats.json");
  std::vector<std::string> all = files;
  all.push_back(sf);
  if (!pf.empty()) all.push_back(pf);
  g_stamp = filesStamp(all);
  effectDefs().clear();
  for (auto& f : files) {
    json j;
    if (!loadJson(f, j)) {
      KWARN("effects: could not read %s", f.c_str());
      continue;
    }
    const json& list = j.is_object() && j.contains("effects") ? j["effects"] : j;
    auto put = [&](const std::string& id, const json& v) {
      if (id.empty() || !v.is_object()) return;
      EffectDef d;
      d.id = id;
      d.name = v.value("name", id);
      d.desc = v.value("desc", std::string());
      d.bad = v.value("bad", false);
      d.stack = v.value("stack", d.stack);
      d.maxStacks = std::max(1, v.value("maxStacks", 1));
      d.duration = v.value("duration", 10.0f);
      d.tick = v.value("tick", 0.0f);
      d.damage = v.value("damage", 0.0f);
      d.heal = v.value("heal", 0.0f);
      d.damageType = v.value("damageType", d.damageType);
      d.lethal = v.value("lethal", true);
      if (v.contains("mods")) d.mods = parseMods(v["mods"]);
      if (v.contains("data") && v["data"].is_object()) d.data = v["data"];
      auto it = std::find_if(effectDefs().begin(), effectDefs().end(), [&](auto& x) { return x.id == id; });
      if (it != effectDefs().end()) *it = std::move(d);
      else effectDefs().push_back(std::move(d));
    };
    if (list.is_array())
      for (auto& v : list) put(v.value("id", std::string()), v);
    else if (list.is_object())
      for (auto& [k, v] : list.items()) put(v.value("id", k), v);
  }
  statInfo().clear();
  for (auto& f : {sf, pf}) {
    json j;
    if (f.empty() || !fileExists(f) || !loadJson(f, j)) continue;
    const json& s = j.contains("stats") ? j["stats"] : j;
    if (!s.is_object()) continue;
    for (auto& [k, v] : s.items()) {
      if (!v.is_object()) continue;
      stats::StatInfo i;
      i.name = v.value("name", k);
      i.unit = v.value("unit", std::string());
      i.min = v.value("min", -1e30f);
      i.max = v.value("max", 1e30f);
      statInfo()[k] = i;
    }
  }
}

Stats* statsOf(Scene& sc, u32 e, bool create) {
  Entity* x = sc.get(e);
  if (!x) return nullptr;
  Stats* s = x->get<Stats>();
  if (!s && create) s = sc.add<Stats>(x);
  return s;
}
// the effect's modifiers, scaled by level and stacks, as "effect:<id>" modifiers on the Stats
void applyEffectMods(Stats& st, const EffectDef& d, const ActiveEffect& a) {
  std::string src = "effect:" + d.id;
  std::erase_if(st.mods, [&](const Modifier& m) { return m.source == src; });
  float k = (float)(a.level + 1) * (float)a.stacks;
  for (auto m : d.mods) {
    if (m.op != ModOp::Override) m.value *= k;
    m.source = src;
    m.secs = -1;
    st.mods.push_back(m);
  }
  st.rev++;
}
}  // namespace

// ---- Stats ---------------------------------------------------------------------------------------------------------------------
float Stats::baseOf(const std::string& stat, float def) const {
  if (baseParsed_ != base) baseParsed_ = base, baseMap_ = parsePairs(base);
  auto it = baseMap_.find(stat);
  return it == baseMap_.end() ? def : it->second;
}
void Stats::setBase(const std::string& stat, float v) {
  auto m = parsePairs(base);
  m[stat] = v;
  base = formatPairs(m);
  rev++;
}
bool Stats::has(const std::string& stat) const {
  if (baseParsed_ != base) baseParsed_ = base, baseMap_ = parsePairs(base);
  if (baseMap_.count(stat)) return true;
  for (auto& m : mods)
    if (m.stat == stat) return true;
  return false;
}
float Stats::value(const std::string& stat, float def) const {
  float b = baseOf(stat, def), add = 0, pct = 0, ov = 0;
  bool over = false;
  for (auto& m : mods) {
    if (m.stat != stat) continue;
    if (m.op == ModOp::Add) add += m.value;
    else if (m.op == ModOp::Percent) pct += m.value;
    else over = true, ov = m.value;   // the last override wins
  }
  float v = over ? ov : (b + add) * (1 + pct);
  if (const stats::StatInfo* i = stats::info(stat)) v = std::clamp(v, i->min, i->max);
  return v;
}
StatLine Stats::explain(const std::string& stat) const {
  StatLine l;
  l.stat = stat;
  const stats::StatInfo* i = stats::info(stat);
  l.name = i ? i->name : stat;
  l.unit = i ? i->unit : "";
  l.base = baseOf(stat, 0);
  l.sources.push_back({"base", l.base, ModOp::Add, -1});
  float add = 0, pct = 0, ov = 0;
  bool over = false;
  for (auto& m : mods) {
    if (m.stat != stat) continue;
    l.sources.push_back({m.source.empty() ? "(unnamed)" : m.source, m.value, m.op, m.secs});
    if (m.op == ModOp::Add) add += m.value;
    else if (m.op == ModOp::Percent) pct += m.value;
    else over = true, ov = m.value;
  }
  float raw = over ? ov : (l.base + add) * (1 + pct);
  l.total = value(stat, 0);
  l.clamped = raw != l.total;
  return l;
}
std::vector<std::string> Stats::names() const {
  std::vector<std::string> v;
  for (auto& [k, x] : parsePairs(base)) v.push_back(k);
  for (auto& m : mods)
    if (std::find(v.begin(), v.end(), m.stat) == v.end()) v.push_back(m.stat);
  return v;
}
void Stats::save(json& j) const {
  json m = json::array(), e = json::array();
  for (auto& x : mods) m.push_back(json{{"stat", x.stat}, {"op", opName(x.op)}, {"value", x.value}, {"source", x.source}, {"secs", x.secs}});
  for (auto& x : effects) e.push_back(json{{"id", x.id}, {"secs", x.secs}, {"level", x.level}, {"stacks", x.stacks}, {"source", x.source}, {"tickT", x.tickT}});
  j["mods"] = m;
  j["effects"] = e;
}
void Stats::load(Scene&, const json& j) {
  mods.clear();
  effects.clear();
  if (j.contains("mods") && j["mods"].is_array())
    for (auto& x : j["mods"]) {
      Modifier m;
      m.stat = x.value("stat", std::string());
      m.op = opOf(x.value("op", std::string("add")));
      m.value = x.value("value", 0.0f);
      m.source = x.value("source", std::string());
      m.secs = x.value("secs", -1.0f);
      if (!m.stat.empty()) mods.push_back(m);
    }
  if (j.contains("effects") && j["effects"].is_array())
    for (auto& x : j["effects"]) {
      ActiveEffect a;
      a.id = x.value("id", std::string());
      a.secs = x.value("secs", 0.0f);
      a.level = x.value("level", 0);
      a.stacks = std::max(1, x.value("stacks", 1));
      a.source = x.value("source", 0u);
      a.tickT = x.value("tickT", 0.0f);
      if (!a.id.empty()) effects.push_back(a);
    }
  rev++;
}

// ---- the API ---------------------------------------------------------------------------------------------------------------------
namespace stats {
const StatInfo* info(const std::string& stat) {
  auto it = statInfo().find(stat);
  return it == statInfo().end() ? nullptr : &it->second;
}
float get(Scene& sc, u32 e, const std::string& stat, float def) { return statOr(sc, e, stat, def); }
void addModifier(Scene& sc, u32 e, const Modifier& m) {
  if (m.stat.empty()) return;
  if (routeOp(sc, e, json{{"op", "mod"}, {"stat", m.stat}, {"kind", (int)m.op}, {"value", m.value}, {"source", m.source}, {"secs", m.secs}})) return;
  Stats* s = statsOf(sc, e, true);
  if (!s) return;
  std::erase_if(s->mods, [&](const Modifier& x) { return x.stat == m.stat && x.source == m.source && !m.source.empty(); });
  s->mods.push_back(m);
  s->rev++;
}
int removeModifiers(Scene& sc, u32 e, const std::string& source, const std::string& stat) {
  Stats* s = statsOf(sc, e, false);
  if (!s) return 0;
  if (routeOp(sc, e, json{{"op", "unmod"}, {"source", source}, {"stat", stat}})) return 0;
  size_t n = s->mods.size();
  std::erase_if(s->mods, [&](const Modifier& x) { return x.source == source && (stat.empty() || x.stat == stat); });
  if (n != s->mods.size()) s->rev++;
  return (int)(n - s->mods.size());
}
const EffectDef* effect(const std::string& id) {
  for (auto& d : effectDefs())
    if (d.id == id) return &d;
  return nullptr;
}
const std::vector<EffectDef>& effects() { return effectDefs(); }

bool applyEffect(Scene& sc, u32 target, const std::string& id, float secs, int level, u32 source) {
  const EffectDef* d = effect(id);
  if (!d) {
    KWARN("effects: no effect '%s' (data/effects)", id.c_str());
    return false;
  }
  if (routeOp(sc, target, json{{"op", "effect"}, {"id", id}, {"secs", secs}, {"level", level}, {"source", source}})) return true;
  Entity* e = sc.get(target);
  if (!e) return false;
  if (Health* h = e->get<Health>(); h && h->dead) return false;
  Stats* s = statsOf(sc, target, true);
  if (secs == 0) secs = d->duration;
  level = std::max(0, level);
  auto it = std::find_if(s->effects.begin(), s->effects.end(), [&](auto& a) { return a.id == id; });
  if (it == s->effects.end()) {
    ActiveEffect a;
    a.id = id;
    a.secs = secs;
    a.level = level;
    a.source = source;
    s->effects.push_back(a);
    applyEffectMods(*s, *d, s->effects.back());
    kit::send(sc, "effectStart", target, source, json{{"effect", id}, {"secs", secs}, {"level", level}, {"bad", d->bad}});
    return true;
  }
  ActiveEffect& a = *it;
  auto longer = [](float x, float y) { return x < 0 || y < 0 ? -1.0f : std::max(x, y); };
  if (d->stack == "ignore") return false;
  if (d->stack == "replace") a.secs = secs, a.level = level, a.stacks = 1;
  else if (d->stack == "extend") a.secs = a.secs < 0 || secs < 0 ? -1.0f : a.secs + secs, a.level = std::max(a.level, level);
  else if (d->stack == "stack") a.stacks = std::min(d->maxStacks, a.stacks + 1), a.secs = longer(a.secs, secs), a.level = std::max(a.level, level);
  else {   // refresh: a stronger running effect is kept (DokuQuest giveEffect)
    if (a.level > level && a.secs > secs && secs >= 0) return false;
    a.secs = a.level > level ? a.secs : longer(a.secs, secs);
    a.level = std::max(a.level, level);
  }
  a.source = source ? source : a.source;
  applyEffectMods(*s, *d, a);
  return true;
}
int clearEffect(Scene& sc, u32 target, const std::string& id) {
  Stats* s = statsOf(sc, target, false);
  if (!s) return 0;
  if (routeOp(sc, target, json{{"op", "clearEffect"}, {"id", id}})) return 0;
  std::vector<std::string> gone;
  for (auto& a : s->effects)
    if (id.empty() || a.id == id) gone.push_back(a.id);
  for (auto& g : gone) {
    std::erase_if(s->effects, [&](auto& a) { return a.id == g; });
    std::erase_if(s->mods, [&](const Modifier& m) { return m.source == "effect:" + g; });
    kit::send(sc, "effectEnd", target, 0, json{{"effect", g}, {"cleared", true}});
  }
  if (!gone.empty()) s->rev++;
  return (int)gone.size();
}
float effectTime(Scene& sc, u32 target, const std::string& id) {
  Stats* s = statsOf(sc, target, false);
  if (!s) return 0;
  for (auto& a : s->effects)
    if (a.id == id) return a.secs < 0 ? 1e9f : a.secs;
  return 0;
}

void update(Scene& sc, double dt) {
  if (dt <= 0) return;
  struct Tick { u32 e; std::string id; float dmg, heal; std::string type; bool lethal; u32 src; };
  std::vector<Tick> ticks;
  std::vector<std::pair<u32, std::string>> ended;
  for (auto& [id, e] : sc.entities()) {
    Stats* s = e->get<Stats>();
    if (!s || !e->enabled || !authority(sc, id)) continue;   // (the server runs clients' players' effects too)
    bool dead = e->get<Health>() && e->get<Health>()->dead;
    size_t n = s->mods.size();
    for (auto& m : s->mods)   // timed modifiers count down (secs -1 = until removed)
      if (m.secs >= 0 && (m.secs -= (float)dt) < 0) m.secs = -2;
    std::erase_if(s->mods, [](const Modifier& m) { return m.secs == -2; });
    if (n != s->mods.size()) s->rev++;
    for (auto& a : s->effects) {
      const EffectDef* d = effect(a.id);
      bool expired = !d || dead;   // (death clears effects)
      if (a.secs >= 0 && (a.secs -= (float)dt) < 0) expired = true;
      if (expired) {
        ended.push_back({id, a.id});
        continue;
      }
      if (d->tick > 0 && (d->damage > 0 || d->heal > 0)) {
        a.tickT += (float)dt;
        while (a.tickT >= d->tick) {
          a.tickT -= d->tick;
          float k = (float)(a.level + 1) * (float)a.stacks;
          ticks.push_back({id, a.id, d->damage * k, d->heal * k, d->damageType, d->lethal, a.source});
        }
      }
    }
  }
  for (auto& [e, fx] : ended) {   // (clearEffect sends effectEnd)
    Stats* s = statsOf(sc, e, false);
    if (!s) continue;
    std::erase_if(s->effects, [&](auto& a) { return a.id == fx; });
    std::erase_if(s->mods, [&](const Modifier& m) { return m.source == "effect:" + fx; });
    s->rev++;
    kit::send(sc, "effectEnd", e, 0, json{{"effect", fx}});
  }
  for (auto& t : ticks) {
    if (t.heal > 0) kit::heal(sc, t.e, t.heal, t.src);
    if (t.dmg > 0) {
      Entity* e = sc.get(t.e);
      Health* h = e ? e->get<Health>() : nullptr;
      if (!h || h->dead) continue;
      DamageInfo d;
      d.amount = t.lethal ? t.dmg : std::min(t.dmg, h->current - 1);
      d.type = t.type;
      d.source = t.src;
      d.ignoreArmour = d.ignoreInvuln = true;
      if (d.amount > 0) kit::damage(sc, t.e, d);
    }
  }
}
}  // namespace stats

namespace kiti {
float statOr(Scene& sc, u32 e, const std::string& stat, float def) {
  Entity* x = sc.get(e);
  Stats* s = x ? x->get<Stats>() : nullptr;
  return s && s->has(stat) ? s->value(stat, def) : def;
}
bool hasStat(Scene& sc, u32 e, const std::string& stat) {
  Entity* x = sc.get(e);
  Stats* s = x ? x->get<Stats>() : nullptr;
  return s && s->has(stat);
}
void statsReloadIfChanged() {
  std::vector<std::string> all = dataFiles("effects");
  all.push_back(paths::data("stats.json"));
  if (!paths::project().empty()) all.push_back(paths::projectFile("data/stats.json"));
  if (filesStamp(all) != g_stamp) loadData();
}

void registerStats() {
  ComponentType t{"Stats", "Gameplay", "Named numbers (base values + modifiers with sources and durations) and timed status effects (data/effects).", {}, [] { return std::make_unique<Stats>(); }};
  t.fields = {KFIELD(Stats, base, FieldType::String, 0, 0, "strength:10 speed:4.2 maxHealth:120 armour:2 ...")};
  registerComponentType(t);
  loadData();
  auto statsArg = [](const std::string& s, Entity*& e) -> Stats* {
    e = kit::entityArg(s);
    return e ? e->get<Stats>() : nullptr;
  };
  registerCommand("stats.get", "stats.get [entity] [stat]: every stat (or one, with its sources)", [=](auto& a) {
    Entity* e = nullptr;
    Stats* s = statsArg(a.size() > 1 ? a[1] : "player", e);
    if (!s) return fail("no Stats on that entity");
    if (a.size() > 2) {
      StatLine l = s->explain(a[2]);
      json src = json::array();
      for (auto& x : l.sources) src.push_back(json{{"what", x.what}, {"value", x.value}, {"op", opName(x.op)}, {"secs", x.secs}});
      return json{{"stat", l.stat}, {"total", l.total}, {"base", l.base}, {"clamped", l.clamped}, {"sources", src}};
    }
    json r = json::object();
    for (auto& n : s->names()) r[n] = s->value(n);
    json fx = json::array();
    for (auto& x : s->effects) fx.push_back(json{{"id", x.id}, {"secs", x.secs}, {"level", x.level}, {"stacks", x.stacks}});
    return json{{"stats", r}, {"effects", fx}, {"mods", s->mods.size()}};
  });
  registerCommand("stats.base", "stats.base <entity> <stat> <value>", [](auto& a) {
    if (a.size() < 4) return fail("stats.base <entity> <stat> <value>");
    Entity* e = kit::entityArg(a[1]);
    Stats* s = e ? statsOf(engine().scene, e->id, true) : nullptr;
    if (!s) return fail("no such entity");
    s->setBase(a[2], (float)num(a[3]));
    return json{{a[2], s->value(a[2])}};
  });
  registerCommand("stats.mod", "stats.mod <entity> <stat> <add|pct|set> <value> [secs] [source]: add a modifier", [](auto& a) {
    if (a.size() < 5) return fail("stats.mod <entity> <stat> <add|pct|set> <value> [secs] [source]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    Modifier m;
    m.stat = a[2];
    m.op = opOf(a[3]);
    m.value = (float)num(a[4]);
    m.secs = a.size() > 5 ? (float)num(a[5], -1) : -1.0f;
    m.source = a.size() > 6 ? a[6] : "console";
    stats::addModifier(engine().scene, e->id, m);
    return json{{a[2], stats::get(engine().scene, e->id, a[2])}};
  });
  registerCommand("stats.unmod", "stats.unmod <entity> <source> [stat]: remove modifiers from a source", [](auto& a) {
    if (a.size() < 3) return fail("stats.unmod <entity> <source> [stat]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    return json{{"removed", stats::removeModifiers(engine().scene, e->id, a[2], a.size() > 3 ? a[3] : "")}};
  });
  registerCommand("effect.add", "effect.add <entity> <effect> [secs] [level]: a status effect (data/effects)", [](auto& a) {
    if (a.size() < 3) return fail("effect.add <entity> <effect> [secs] [level]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    bool ok = stats::applyEffect(engine().scene, e->id, a[2], a.size() > 3 ? (float)num(a[3]) : 0.0f, a.size() > 4 ? (int)num(a[4]) : 0);
    return json{{"applied", ok}, {"secs", stats::effectTime(engine().scene, e->id, a[2])}};
  });
  registerCommand("effect.clear", "effect.clear <entity> [effect]", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!e) return fail("no such entity");
    return json{{"cleared", stats::clearEffect(engine().scene, e->id, a.size() > 2 ? a[2] : "")}};
  });
  registerCommand("effects.list", "effects.list: the status effects defined in data/effects", [](auto&) {
    json r = json::array();
    for (auto& d : stats::effects())
      r.push_back(json{{"id", d.id}, {"name", d.name}, {"bad", d.bad}, {"stack", d.stack}, {"duration", d.duration}, {"tick", d.tick}, {"damage", d.damage}, {"heal", d.heal}});
    return r;
  });
}
}  // namespace kiti

}  // namespace kosmos
