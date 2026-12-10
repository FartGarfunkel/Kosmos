// kit_ai.cpp: perception for AI (kits.h §6). Each Perception looks a few times a second (staggered): actors within its
// sight range and view cone (always within 2 m), with line-of-sight rays against the physics world, remembered for
// `memory` seconds after they are lost; noises (ai::noise: gunshots, explosions, footsteps) are heard within
// hearing + the noise's radius. Factions (data/ai/factions.json + the project's) say who is hostile to whom (the
// Perception's hostileTo adds more). DokuQuest's creatures had the same pieces by hand (hiddenFrom, aggro, panic): a
// target's "visibility" stat (Stats) scales how far it can be seen (invisibility, stealth).
#include <set>

#include "kit_internal.h"
#include "nav.h"
#include "physics_components.h"

namespace kosmos {
using namespace kiti;

namespace {
struct Noise { dvec3 pos; float radius; u32 source; std::string kind; double time; };
std::vector<Noise>& noises() { static std::vector<Noise> v; return v; }
json& factionTable() { static json j = json::object(); return j; }
i64 g_stamp = 0;
double g_clock = 0;   // perception clock (game time while playing)
double g_ms = 0, g_msAvg = 0;
int g_looks = 0;

void loadFactions() {
  std::vector<std::string> files = {paths::data("ai/factions.json")};
  if (!paths::project().empty()) files.push_back(paths::projectFile("data/ai/factions.json"));
  g_stamp = filesStamp(files);
  factionTable() = json::object();
  for (auto& f : files) {
    json j;
    if (!fileExists(f) || !loadJson(f, j)) continue;
    const json& t = j.contains("factions") ? j["factions"] : j;
    if (!t.is_object()) continue;
    for (auto& [a, rel] : t.items())
      if (rel.is_object())
        for (auto& [b, r] : rel.items()) factionTable()[a][b] = r;
  }
}
std::vector<std::string> words(const std::string& s) {
  std::vector<std::string> v;
  std::string cur;
  for (char c : s + " ") {
    if (c == ' ' || c == ',' || c == ';') {
      if (!cur.empty()) v.push_back(cur);
      cur.clear();
    } else cur += c;
  }
  return v;
}
dvec3 eyeOf(Scene& sc, Entity& e, const Perception* p) {
  ActorShape s;
  if (!kit::actorShape(sc, e, s)) return sc.world(&e).pos;
  double h = p ? std::min((double)p->eyeHeight, (double)s.height * 0.95) : s.height * 0.9;
  return s.base + s.up * h;
}
bool lineClear(Scene& sc, dvec3 a, dvec3 b, u32 self, u32 target) {
  if (!physics().ready()) return true;
  WorldXf fx = frameXf(sc);
  dvec3 fa = fx.toLocal(a), d = fx.toLocal(b) - fa;
  double len = glm::length(d);
  if (len < 1e-3) return true;
  std::vector<RayHit> hits;
  physics().raycastAll(fa, vec3(d / len), len, hits);
  for (auto& h : hits) {
    u32 u = (u32)h.user;
    if (u == self) continue;
    if (u == target) return true;
    if (h.dist < len - 0.2) return false;
  }
  return true;
}
}  // namespace

const Perception::Known* Perception::find(u32 e) const {
  for (auto& k : known)
    if (k.entity == e) return &k;
  return nullptr;
}

namespace ai {
Relation relation(const std::string& a, const std::string& b) {
  if (a.empty() || b.empty()) return Relation::Neutral;
  if (a == b) return Relation::Friendly;
  auto look = [](const std::string& x, const std::string& y, std::string& out) {
    const json& t = factionTable();
    if (t.contains(x) && t[x].contains(y) && t[x][y].is_string()) return out = t[x][y].get<std::string>(), true;
    if (t.contains(x) && t[x].contains("*") && t[x]["*"].is_string()) return out = t[x]["*"].get<std::string>(), true;
    return false;
  };
  std::string r;
  if (!look(a, b, r) && !look(b, a, r)) return Relation::Neutral;
  return r == "hostile" || r == "enemy" ? Relation::Hostile : r == "friendly" || r == "ally" ? Relation::Friendly : Relation::Neutral;
}
std::string factionOf(Scene& sc, u32 e) {
  Entity* x = sc.get(e);
  if (!x) return "";
  if (Perception* p = x->get<Perception>()) return p->faction;
  if (kit::localPlayerOf(e) >= 0) return "player";
  if (Script* s = x->get<Script>(); s && (s->behaviour == "Character" || s->behaviour == "Player")) return "player";
  return "";
}
bool hostile(Scene& sc, u32 a, u32 b) {
  if (a == b) return false;
  Entity* x = sc.get(a);
  Perception* p = x ? x->get<Perception>() : nullptr;
  std::string fb = factionOf(sc, b);
  if (p && !fb.empty())
    for (auto& w : words(p->hostileTo))
      if (w == fb) return true;
  if (Entity* y = p && !p->hostileTags.empty() ? sc.get(b) : nullptr)   // (parity1) tags
    for (auto& w : words(p->hostileTags))
      if (y->hasTag(w)) return true;
  return relation(factionOf(sc, a), fb) == Relation::Hostile;
}
bool canSee(Scene& sc, u32 viewer, u32 target) {
  Entity* v = sc.get(viewer);
  Entity* t = sc.get(target);
  if (!v || !t || viewer == target) return false;
  Perception* p = v->get<Perception>();
  float sight = p ? p->sight : 25.0f, fov = p ? p->fov : 120.0f;
  sight *= std::max(0.0f, statOr(sc, viewer, "sightRange", 1.0f));
  sight *= std::max(0.0f, statOr(sc, target, "visibility", 1.0f));
  dvec3 eye = eyeOf(sc, *v, p);
  ActorShape ts;
  if (!kit::actorShape(sc, *t, ts)) return false;
  dvec3 chest = ts.base + ts.up * (double)(ts.height * 0.6f), head = ts.base + ts.up * (double)(ts.height * 0.92f);
  double dist = glm::distance(eye, chest);
  if (dist > sight) return false;
  if (dist > 2.0) {   // (closer than 2 m it is felt all round)
    dvec3 fwd = sc.world(v).rot * dvec3(0, 0, -1), up = upAt(sc, eye);
    dvec3 to = chest - eye;
    dvec3 fh = fwd - up * glm::dot(fwd, up), th = to - up * glm::dot(to, up);
    if (glm::length(fh) > 1e-6 && glm::length(th) > 1e-6) {
      double ang = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(fh), glm::normalize(th)), -1.0, 1.0)));
      if (ang > fov * 0.5) return false;
    }
  }
  return lineClear(sc, eye, chest, viewer, target) || lineClear(sc, eye, head, viewer, target);
}
void noise(Scene& sc, dvec3 w, float radius, u32 source, const std::string& kind) {
  (void)sc;
  auto& v = noises();
  if (v.size() > 256) v.erase(v.begin());
  v.push_back({w, radius, source, kind, g_clock});
}
}  // namespace ai

namespace kiti {
double perceptionClock() { return g_clock; }
void factionsReloadIfChanged() {
  std::vector<std::string> files = {paths::data("ai/factions.json")};
  if (!paths::project().empty()) files.push_back(paths::projectFile("data/ai/factions.json"));
  if (filesStamp(files) != g_stamp) loadFactions();
}

// actors in 16 m cells (world space), rebuilt every frame perception runs: a look asks only the cells in its range
struct ActorGrid {
  static constexpr double CELL = 16;
  std::unordered_map<u64, std::vector<u32>> cells;
  static u64 key(i64 x, i64 y, i64 z) { return hashCombine(hashCombine((u64)x, (u64)y), (u64)z); }
  void build(Scene& sc, const std::vector<u32>& actors) {
    for (auto& [k, v] : cells) v.clear();
    for (u32 c : actors)
      if (Entity* ce = sc.get(c)) {
        dvec3 p = sc.world(ce).pos / CELL;
        cells[key((i64)std::floor(p.x), (i64)std::floor(p.y), (i64)std::floor(p.z))].push_back(c);
      }
    if (cells.size() > 4096) std::erase_if(cells, [](auto& kv) { return kv.second.empty(); });
  }
  template <class Fn> void near(dvec3 at, double r, Fn fn) const {
    dvec3 lo = (at - r) / CELL, hi = (at + r) / CELL;
    for (i64 x = (i64)std::floor(lo.x); x <= (i64)std::floor(hi.x); x++)
      for (i64 y = (i64)std::floor(lo.y); y <= (i64)std::floor(hi.y); y++)
        for (i64 z = (i64)std::floor(lo.z); z <= (i64)std::floor(hi.z); z++)
          if (auto it = cells.find(key(x, y, z)); it != cells.end())
            for (u32 c : it->second) fn(c);
  }
};
ActorGrid g_grid;
double g_budgetMs = 1.5;   // ai.perception budget: looks per frame stop here (the rest look next frame, most overdue first)
int g_deferred = 0, g_scanned = 0;

void perceptionFrame(Scene& sc, double dt) {
  if (!sc.playing) {
    noises().clear();
    return;
  }
  if (dt <= 0) return;
  double t0 = nowSeconds();
  g_looks = 0;
  g_deferred = 0;
  g_scanned = 0;
  g_clock += dt;
  std::erase_if(noises(), [](const Noise& n) { return g_clock - n.time > 30; });
  const std::vector<u32>& actors = frameLists(sc).actors;
  // who looks this frame: the due ones, most overdue first, as long as the budget lasts
  std::vector<std::pair<double, u32>> due;
  for (auto& [id, e] : sc.entities()) {
    Perception* p = e->get<Perception>();
    if (!p || !e->enabled || !ownsHere(sc, id)) continue;
    if (Health* h = e->get<Health>(); h && h->dead) {
      p->known.clear();
      p->target = 0;
      continue;
    }
    if (g_clock >= p->nextTick) due.push_back({p->nextTick, id});
  }
  if (due.empty()) {
    g_ms = (nowSeconds() - t0) * 1000;
    g_msAvg = g_msAvg * 0.95 + g_ms * 0.05;
    return;
  }
  std::sort(due.begin(), due.end());
  g_grid.build(sc, actors);
  std::vector<u32> cand;
  for (size_t di = 0; di < due.size(); di++) {
    if (g_budgetMs > 0 && di > 0 && (nowSeconds() - t0) * 1000 > g_budgetMs) {
      g_deferred = (int)(due.size() - di);
      break;
    }
    u32 id = due[di].second;
    Entity* e = sc.get(id);
    Perception* p = e ? e->get<Perception>() : nullptr;
    if (!p) continue;
    g_looks++;
    double last = p->lastLook >= 0 ? p->lastLook : g_clock - 1.0;   // (noises since the last look; was: since this look fell due)
    p->lastLook = g_clock;
    p->nextTick = g_clock + 1.0 / std::max(0.2f, p->tickRate) * (0.85 + 0.3 * ((id * 2654435761u) % 1000) / 1000.0);
    dvec3 eye = eyeOf(sc, *e, p);
    cand.clear();
    g_grid.near(eye, p->sight * 1.5 + 3, [&](u32 c) { cand.push_back(c); });   // (beyond that the old loop skipped them too)
    g_scanned += (int)cand.size();
    for (u32 c : cand) {   // sight
      if (c == id) continue;
      Entity* ce = sc.get(c);
      if (!ce) continue;
      if (Health* h = ce->get<Health>(); h && h->dead) continue;
      if (glm::distance(sc.world(ce).pos, eye) > p->sight * 1.5 + 3) continue;
      bool hostile = ai::hostile(sc, id, c);
      if (!hostile && kit::localPlayerOf(c) < 0) continue;   // (it tracks enemies and players, not every neighbour)
      bool vis = ai::canSee(sc, id, c);
      Perception::Known* k = nullptr;
      for (auto& x : p->known)
        if (x.entity == c) k = &x;
      if (!vis && !k) continue;
      if (!k) {
        p->known.push_back({});
        k = &p->known.back();
        k->entity = c;
      }
      k->visible = vis;
      k->hostile = hostile;
      if (vis) {
        k->lastSeen = g_clock;
        k->lastPos = kit::actorCenter(sc, *ce);
      }
      k->dist = (float)glm::distance(eye, k->lastPos);
    }
    for (auto& n : noises()) {   // hearing (noises since the last look)
      if (n.time < last - 0.001 || n.source == id) continue;
      if (glm::distance(n.pos, eye) > p->hearing + n.radius) continue;
      Perception::Known* k = nullptr;
      for (auto& x : p->known)
        if (x.entity == n.source) k = &x;
      if (n.source && !k) {
        p->known.push_back({});
        k = &p->known.back();
        k->entity = n.source;
        k->hostile = ai::hostile(sc, id, n.source);
      }
      if (k) {
        k->lastHeard = g_clock;
        if (!k->visible) k->lastPos = n.pos;
      }
      kit::send(sc, "heard", id, n.source, json{{"kind", n.kind}, {"pos", vecJson(n.pos)}});
    }
    std::erase_if(p->known, [&](const Perception::Known& k) {
      return !sc.get(k.entity) || (g_clock - std::max(k.lastSeen, k.lastHeard) > p->memory);
    });
    // the target: the nearest hostile in sight, else the most recently seen or heard one
    u32 best = 0;
    double bd = 1e30;
    for (auto& k : p->known) {
      if (!k.hostile) continue;
      Entity* ke = sc.get(k.entity);
      if (Health* h = ke ? ke->get<Health>() : nullptr; h && h->dead) continue;
      double score = k.visible ? k.dist : 1000 + (g_clock - std::max(k.lastSeen, k.lastHeard));
      if (score < bd) bd = score, best = k.entity;
    }
    if (best != p->target) {
      u32 was = p->target;
      p->target = best;
      if (best) kit::send(sc, "spotted", id, best, json{{"visible", p->find(best) && p->find(best)->visible}});
      else kit::send(sc, "lost", id, was);
    }
  }
  g_ms = (nowSeconds() - t0) * 1000;
  g_msAvg = g_msAvg * 0.95 + g_ms * 0.05;
}
json perceptionStats() {
  return json{{"looksLastFrame", g_looks}, {"deferred", g_deferred}, {"candidates", g_scanned}, {"ms", g_ms}, {"msAvg", g_msAvg}, {"budgetMs", g_budgetMs},
              {"noises", noises().size()}};
}

void registerPerception() {
  ComponentType t{"Perception", "AI", "Sight (range, cone, line of sight), hearing, memory and a faction: what an NPC knows about others. Brains read it.", {}, [] { return std::make_unique<Perception>(); }};
  t.fields = {KFIELD(Perception, sight, FieldType::Float, 0, 500, "metres"), KFIELD(Perception, fov, FieldType::Float, 1, 360, "degrees (full cone)"),
              KFIELD(Perception, hearing, FieldType::Float, 0, 500, "metres"), KFIELD(Perception, memory, FieldType::Float, 0, 600, "seconds"),
              KFIELD(Perception, eyeHeight, FieldType::Float, 0, 20, "metres above the feet"), KFIELD(Perception, faction, FieldType::String),
              KFIELD(Perception, hostileTo, FieldType::String, 0, 0, "more hostile factions, space-separated"),
              KFIELD(Perception, hostileTags, FieldType::String, 0, 0, "entities with one of these tags (space-separated) are hostile too"), KFIELD(Perception, tickRate, FieldType::Float, 0.2f, 60, "looks per second")};
  registerComponentType(t);
  loadFactions();
  // hearing without code: footsteps, landings, jumps, impacts, skids and splashes (feel events), ranged hits (a
  // gunshot where the shooter stands, the hit where it lands) and explosions (kit::explode) are noises AI hears
  onFeelEvent([](const FeelEvent& ev) {
    Scene& sc = engine().scene;
    if (!sc.playing) return;
    float r = 0;
    if (ev.kind == "step") r = ev.quiet ? 2.5f : 4 + std::min(ev.speed, 8.0f) * 0.75f;
    else if (ev.kind == "land") r = 4 + std::min(ev.speed, 20.0f) * 1.2f;
    else if (ev.kind == "jump") r = 4;
    else if (ev.kind == "impact") r = 3 + std::min(ev.speed, 20.0f) * 1.5f;
    else if (ev.kind == "skid") r = 12;
    else if (ev.kind == "splash") r = 6 + std::min(ev.speed, 10.0f);
    if (r > 0) ai::noise(sc, ev.pos, r, ev.entity, ev.kind == "step" ? "footstep" : ev.kind);
  });
  kit::onDamage([](Scene& sc, Entity& target, DamageInfo& d) {
    if (!sc.playing || d.amount <= 0 || !d.source || d.cancel) return;
    Entity* src = sc.get(d.source);
    if (!src) return;
    dvec3 from = kit::actorCenter(sc, *src), at = d.hasPoint ? d.point : kit::actorCenter(sc, target);
    if (glm::distance(from, at) > 4.0) ai::noise(sc, from, 40, d.source, "gunshot");   // (a hit from afar: something was fired)
    ai::noise(sc, at, 8, d.source, "hit");
  });
  registerCommand("ai.noise", "ai.noise <x y z | player> [radius] [kind]: a noise AI can hear", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 w(0);
    size_t i = 2;
    u32 src = 0;
    if (a.size() >= 4 && a[1] != "player") w = dvec3(num(a[1]), num(a[2]), num(a[3])), i = 4;
    else if (Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player")) w = kit::actorCenter(sc, *e), src = e->id;
    else return fail("ai.noise <x y z | player> [radius] [kind]");
    ai::noise(sc, w, a.size() > i ? (float)num(a[i], 10) : 10.0f, src, a.size() > i + 1 ? a[i + 1] : "noise");
    return json{{"ok", true}};
  });
  registerCommand("ai.senses", "ai.senses [budget ms]: perception this frame (looks, deferred by the budget, candidates from the spatial index, noises); sets the per-frame budget", [](auto& a) {
    if (a.size() > 1) g_budgetMs = (float)std::max(0.0, num(a[1], g_budgetMs));
    return perceptionStats();
  });
  registerCommand("ai.sees", "ai.sees <viewer> <target>: can the viewer see the target now", [](auto& a) {
    Entity* v = kit::entityArg(a.size() > 1 ? a[1] : "");
    Entity* t = kit::entityArg(a.size() > 2 ? a[2] : "player");
    if (!v || !t) return fail("ai.sees <viewer> <target>");
    Scene& sc = engine().scene;
    return json{{"sees", ai::canSee(sc, v->id, t->id)}, {"hostile", ai::hostile(sc, v->id, t->id)}, {"distance", glm::distance(sc.world(v).pos, sc.world(t).pos)}};
  });
  registerCommand("ai.perception", "ai.perception <entity>: what it knows", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    Perception* p = e ? e->get<Perception>() : nullptr;
    if (!p) return fail("no Perception on that entity");
    json k = json::array();
    for (auto& x : p->known)
      k.push_back(json{{"entity", x.entity}, {"visible", x.visible}, {"hostile", x.hostile}, {"dist", x.dist}, {"seenAgo", g_clock - x.lastSeen}, {"heardAgo", g_clock - x.lastHeard}});
    return json{{"faction", p->faction}, {"target", p->target}, {"known", k}};
  });
  registerCommand("ai.factions", "ai.factions [a b]: the faction table, or how a sees b", [](auto& a) {
    if (a.size() > 2) {
      ai::Relation r = ai::relation(a[1], a[2]);
      return json(r == ai::Relation::Hostile ? "hostile" : r == ai::Relation::Friendly ? "friendly" : "neutral");
    }
    return factionTable();
  });
}
}  // namespace kiti

}  // namespace kosmos
