// kit_quest.cpp: quests (kits.h §7). Definitions are JSON (data/quests/*.json + the project's); a player's progress is
// its QuestLog component (quests, flags, journal), changed only where the kit state is decided (offline: here; in a
// session: the server: kit_net.cpp), saved with the player and in its network record. Objectives: talk (a dialogue
// with the target ends), collect (items held), kill (the target dies by the player's hand), reach (near the target),
// use (the target interacted with), custom (quests::progress / a dialogue action). The quest log (ui/quests.rml, the
// "quests" action) and HUD markers over the tracked quest's targets are drawn on the player's own machine.
#include <imgui.h>

#include "kit_internal.h"
#include "net.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

namespace {
const char* DOC = "ui/quests.rml";
std::map<std::string, json>& defs() { static std::map<std::string, json> m; return m; }
i64 g_stamp = -1;
void load() {
  defs().clear();
  auto files = dataFiles("quests");
  for (auto& f : files) {
    json j;
    if (!loadJson(f, j)) continue;
    auto add = [&](json q) {
      if (!q.is_object() || !q.contains("id")) return;
      q["_file"] = f;
      defs()[q["id"].get<std::string>()] = q;
    };
    if (j.is_array())
      for (auto& q : j) add(q);
    else if (j.contains("quests") && j["quests"].is_array())
      for (auto& q : j["quests"]) add(q);
    else add(j);
  }
  g_stamp = filesStamp(files);
}
QuestLog* logOf(Scene& sc, u32 player, bool make) {
  Entity* e = sc.get(player);
  if (!e) return nullptr;
  QuestLog* q = e->get<QuestLog>();
  if (!q && make && authority(sc, player)) q = sc.add<QuestLog>(e);
  return q;
}
json* questOf(QuestLog* q, const std::string& id) {
  if (!q || !q->data.contains("quests") || !q->data["quests"].contains(id)) return nullptr;
  return &q->data["quests"][id];
}
const json& stageOf(const json& d, int s) {
  static const json none = json::object();
  return d.contains("stages") && s >= 0 && s < (int)d["stages"].size() ? d["stages"][(size_t)s] : none;
}
std::string objId(const json& o, size_t i) { return o.value("id", std::to_string(i)); }
void journal(QuestLog& q, const std::string& quest, const std::string& text) {
  if (text.empty()) return;
  if (!q.data.contains("journal") || !q.data["journal"].is_array()) q.data["journal"] = json::array();
  q.data["journal"].push_back(json{{"quest", quest}, {"text", text}, {"t", (double)std::time(nullptr)}});
  if (q.data["journal"].size() > 200) q.data["journal"].erase(q.data["journal"].begin());
}
// does this entity match an objective's target? ("Name" prefix, "#faction", "id:123")
bool matches(Scene& sc, u32 id, const std::string& target) {
  Entity* e = sc.get(id);
  if (!e || target.empty()) return false;
  if (target.rfind("id:", 0) == 0) return std::to_string(id) == target.substr(3);
  if (target[0] == '#') {
    if (Perception* p = e->get<Perception>()) return p->faction == target.substr(1);
    return false;
  }
  return e->name.rfind(target, 0) == 0 || kit::displayName(*e) == target;
}
Entity* findTarget(Scene& sc, const std::string& target, dvec3 near) {
  Entity* best = nullptr;
  double bd = 1e300;
  for (auto& [id, e] : sc.entities())
    if (matches(sc, id, target)) {
      double d = glm::distance(sc.world(e.get()).pos, near);
      if (Health* h = e->get<Health>(); h && h->dead) continue;
      if (d < bd) bd = d, best = e.get();
    }
  return best;
}
void finishStage(Scene& sc, u32 player, const std::string& id);
// a stage is done when every objective has its count: move on
void checkStage(Scene& sc, u32 player, const std::string& id) {
  QuestLog* q = logOf(sc, player, false);
  json* st = questOf(q, id);
  const json* d = quests::def(id);
  if (!st || !d || st->value("state", "") != "active") return;
  const json& stage = stageOf(*d, st->value("stage", 0));
  if (!stage.contains("objectives")) return;
  size_t i = 0;
  for (auto& o : stage["objectives"]) {
    if (o.value("optional", false)) {
      i++;
      continue;
    }
    int have = (*st)["counts"].value(objId(o, i), 0);
    if (have < o.value("n", 1)) return;
    i++;
  }
  finishStage(sc, player, id);
}
void count(Scene& sc, u32 player, const std::string& id, const std::string& obj, int n, bool absolute) {
  QuestLog* q = logOf(sc, player, false);
  json* st = questOf(q, id);
  if (!st || st->value("state", "") != "active") return;
  if (!st->contains("counts") || !(*st)["counts"].is_object()) (*st)["counts"] = json::object();
  int before = (*st)["counts"].value(obj, 0), now = absolute ? n : before + n;
  if (now == before) return;
  (*st)["counts"][obj] = now;
  q->rev++;
  kit::send(sc, "questObjective", player, 0, json{{"quest", id}, {"objective", obj}, {"n", now}});
  checkStage(sc, player, id);
}
// every active quest's objectives of a type, with the player's log: fn(questId, objective, objectiveId)
template <class F> void eachObjective(Scene& sc, u32 player, const char* type, F&& fn) {
  QuestLog* q = logOf(sc, player, false);
  if (!q || !q->data.contains("quests")) return;
  std::vector<std::string> ids;
  for (auto& [id, st] : q->data["quests"].items())
    if (st.value("state", "") == "active") ids.push_back(id);
  for (auto& id : ids) {
    const json* d = quests::def(id);
    json* st = questOf(q, id);
    if (!d || !st) continue;
    const json& stage = stageOf(*d, st->value("stage", 0));
    if (!stage.contains("objectives")) continue;
    size_t i = 0;
    for (auto& o : stage["objectives"]) {
      if (o.value("type", "") == type) fn(id, o, objId(o, i));
      i++;
    }
  }
}
void finishStage(Scene& sc, u32 player, const std::string& id) {
  QuestLog* q = logOf(sc, player, false);
  json* st = questOf(q, id);
  const json* d = quests::def(id);
  if (!st || !d) return;
  int s = st->value("stage", 0);
  const json& stage = stageOf(*d, s);
  int n = d->contains("stages") ? (int)(*d)["stages"].size() : 0;
  if (s + 1 >= n) {
    quests::complete(sc, player, id);
    if (stage.contains("do")) dialogue::run(sc, player, stage["do"]);
    return;
  }
  (*st)["stage"] = s + 1;
  (*st)["counts"] = json::object();
  journal(*q, id, stageOf(*d, s + 1).value("text", std::string()));
  q->rev++;
  kit::send(sc, "questStage", player, 0, json{{"quest", id}, {"stage", s + 1}, {"title", d->value("title", id)}});
  if (stage.contains("do")) dialogue::run(sc, player, stage["do"]);
  checkStage(sc, player, id);   // (collect objectives may be met already)
}

// ---- the player's machine: the quest log screen and markers -------------------------------------------------------------
std::string objText(const json& o) {
  if (o.contains("text")) return o["text"].get<std::string>();
  std::string t = o.value("type", "custom"), tg = o.value("target", std::string()), it = o.value("item", std::string());
  int n = o.value("n", 1);
  if (t == "collect") return strf("Collect %d %s", n, items::name(it).c_str());
  if (t == "kill") return n > 1 ? strf("Defeat %d %s", n, tg.c_str()) : "Defeat " + tg;
  if (t == "talk") return "Talk to " + tg;
  if (t == "reach") return "Go to " + tg;
  if (t == "use") return "Use " + tg;
  return o.value("id", std::string("Objective"));
}
json logJson(QuestLog* q) {
  json active = json::array(), done = json::array(), jr = json::array();
  if (q && q->data.contains("quests"))
    for (auto& [id, st] : q->data["quests"].items()) {
      const json* d = quests::def(id);
      std::string state = st.value("state", "");
      json e = {{"id", id}, {"title", d ? d->value("title", id) : id}, {"desc", d ? d->value("desc", "") : ""}, {"state", state},
                {"tracked", q->tracked == id}};
      if (state == "active" && d) {
        const json& stage = stageOf(*d, st.value("stage", 0));
        e["stage"] = stage.value("text", std::string());
        json objs = json::array();
        size_t i = 0;
        if (stage.contains("objectives"))
          for (auto& o : stage["objectives"]) {
            int have = st.contains("counts") ? st["counts"].value(objId(o, i), 0) : 0, need = o.value("n", 1);
            objs.push_back(json{{"text", objText(o)}, {"have", std::min(have, need)}, {"need", need}, {"done", have >= need}, {"many", need > 1}});
            i++;
          }
        e["objectives"] = objs;
        active.push_back(e);
      } else done.push_back(e);
    }
  if (q && q->data.contains("journal"))
    for (auto it = q->data["journal"].rbegin(); it != q->data["journal"].rend() && jr.size() < 40; ++it) jr.push_back(*it);
  return json{{"active", active}, {"done", done}, {"journal", jr}, {"empty", active.empty() && done.empty()}};
}
std::array<u64, 8> g_shownRev{};
void logUi(Scene& sc) {
  if (engine().server) return;
  for (auto& lp : engine().players) {
    if (lp.index < 0 || lp.index >= (int)g_shownRev.size()) continue;
    QuestLog* q = logOf(sc, lp.entity, false);
    u64 r = q ? q->rev + (u64)g_stamp : 0;
    if (r == g_shownRev[(size_t)lp.index]) continue;
    g_shownRev[(size_t)lp.index] = r;
    ui::setVar("quests", logJson(q), lp.index);
  }
}
// the tracked quest's targets: where the current stage's unfinished objectives point
struct Marker { dvec3 pos; std::string text; };
std::vector<Marker> markersFor(Scene& sc, u32 player) {
  std::vector<Marker> out;
  QuestLog* q = logOf(sc, player, false);
  Entity* pe = sc.get(player);
  if (!q || !pe || !q->data.contains("quests")) return out;
  std::string id = q->tracked;
  if (id.empty() || !questOf(q, id) || (*questOf(q, id)).value("state", "") != "active") {   // the newest active one
    id.clear();
    for (auto& [k, st] : q->data["quests"].items())
      if (st.value("state", "") == "active") id = k;
  }
  json* st = questOf(q, id);
  const json* d = quests::def(id);
  if (!st || !d) return out;
  const json& stage = stageOf(*d, st->value("stage", 0));
  if (!stage.contains("objectives")) return out;
  dvec3 me = kit::actorCenter(sc, *pe);
  size_t i = 0;
  for (auto& o : stage["objectives"]) {
    int have = st->contains("counts") ? (*st)["counts"].value(objId(o, i), 0) : 0;
    i++;
    std::string tg = o.value("target", std::string());
    if (tg.empty() || have >= o.value("n", 1)) continue;
    if (Entity* t = findTarget(sc, tg, me)) out.push_back({kit::actorCenter(sc, *t) + upAt(sc, me) * 1.4, objText(o)});
  }
  return out;
}
void drawMarkers(LocalPlayer& p, ivec4 r) {
  Scene& sc = engine().scene;
  if (!sc.playing || r.z <= 0 || r.w <= 0 || !settings().value("questMarkers", true)) return;
  auto ms = markersFor(sc, p.entity);
  if (ms.empty()) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  mat4 vp = p.cam.proj(r.z / (float)r.w) * p.cam.view();
  for (auto& m : ms) {
    vec4 c = vp * vec4(vec3(m.pos - p.cam.pos), 1);
    float dist = (float)glm::distance(m.pos, p.cam.pos);
    vec2 ndc = c.w > 0.01f ? vec2(c) / c.w : vec2(0, -1);
    bool behind = c.w <= 0.01f;
    if (behind) ndc = -ndc;
    ndc = glm::clamp(ndc, vec2(-0.92f), vec2(0.92f));   // off screen: kept at the edge
    ImVec2 at(r.x + (ndc.x * 0.5f + 0.5f) * r.z, r.y + (0.5f - ndc.y * 0.5f) * r.w);
    float s = 9;
    ImU32 col = IM_COL32(255, 205, 80, 235), sh = IM_COL32(0, 0, 0, 160);
    dl->AddQuadFilled(ImVec2(at.x, at.y - s - 1), ImVec2(at.x + s + 1, at.y), ImVec2(at.x, at.y + s + 1), ImVec2(at.x - s - 1, at.y), sh);
    dl->AddQuadFilled(ImVec2(at.x, at.y - s), ImVec2(at.x + s, at.y), ImVec2(at.x, at.y + s), ImVec2(at.x - s, at.y), col);
    std::string t = strf("%s  %.0f m", m.text.c_str(), dist);
    ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    dl->AddText(ImVec2(at.x - ts.x * 0.5f + 1, at.y + s + 4), sh, t.c_str());
    dl->AddText(ImVec2(at.x - ts.x * 0.5f, at.y + s + 3), col, t.c_str());
  }
}
}  // namespace

namespace quests {
const json* def(const std::string& id) {
  if (g_stamp < 0) load();
  auto it = defs().find(id);
  return it == defs().end() ? nullptr : &it->second;
}
std::vector<std::string> all() {
  if (g_stamp < 0) load();
  std::vector<std::string> v;
  for (auto& [k, d] : defs()) v.push_back(k);
  return v;
}
std::string state(Scene& sc, u32 player, const std::string& id) {
  json* st = questOf(logOf(sc, player, false), id);
  return st ? st->value("state", std::string("none")) : "none";
}
int stage(Scene& sc, u32 player, const std::string& id) {
  json* st = questOf(logOf(sc, player, false), id);
  return st ? st->value("stage", 0) : -1;
}
bool start(Scene& sc, u32 player, const std::string& id) {
  const json* d = def(id);
  if (!d) {
    KWARN("quests: no quest '%s' (data/quests)", id.c_str());
    return false;
  }
  if (routeOp(sc, player, json{{"op", "quest"}, {"what", "start"}, {"id", id}})) return true;
  QuestLog* q = logOf(sc, player, true);
  if (!q) return false;
  std::string was = state(sc, player, id);
  if (was == "active" || (was == "done" && !d->value("repeatable", false))) return false;
  q->data["quests"][id] = json{{"state", "active"}, {"stage", 0}, {"counts", json::object()}, {"t", (double)std::time(nullptr)}};
  if (q->tracked.empty()) q->tracked = id;
  journal(*q, id, stageOf(*d, 0).value("text", d->value("desc", std::string())));
  q->rev++;
  kit::send(sc, "questStarted", player, 0, json{{"quest", id}, {"title", d->value("title", id)}});
  checkStage(sc, player, id);
  return true;
}
bool progress(Scene& sc, u32 player, const std::string& id, const std::string& obj, int n) {
  if (routeOp(sc, player, json{{"op", "quest"}, {"what", "progress"}, {"id", id}, {"objective", obj}, {"n", n}})) return true;
  if (state(sc, player, id) != "active") return false;
  count(sc, player, id, obj, n, false);
  return true;
}
bool advance(Scene& sc, u32 player, const std::string& id) {
  if (routeOp(sc, player, json{{"op", "quest"}, {"what", "advance"}, {"id", id}})) return true;
  if (state(sc, player, id) != "active") return false;
  finishStage(sc, player, id);
  return true;
}
bool complete(Scene& sc, u32 player, const std::string& id) {
  if (routeOp(sc, player, json{{"op", "quest"}, {"what", "complete"}, {"id", id}})) return true;
  QuestLog* q = logOf(sc, player, true);
  const json* d = def(id);
  if (!q || !d) return false;
  json* st = questOf(q, id);
  if (st && st->value("state", "") == "done") return false;
  if (!st) q->data["quests"][id] = json::object(), st = questOf(q, id);
  (*st)["state"] = "done";
  (*st)["counts"] = json::object();
  journal(*q, id, d->value("doneText", strf("Done: %s", d->value("title", id).c_str())));
  if (q->tracked == id) q->tracked.clear();
  q->rev++;
  if (d->contains("rewards")) dialogue::run(sc, player, (*d)["rewards"]);
  kit::send(sc, "questCompleted", player, 0, json{{"quest", id}, {"title", d->value("title", id)}});
  return true;
}
bool fail(Scene& sc, u32 player, const std::string& id) {
  if (routeOp(sc, player, json{{"op", "quest"}, {"what", "fail"}, {"id", id}})) return true;
  QuestLog* q = logOf(sc, player, false);
  json* st = questOf(q, id);
  if (!st || st->value("state", "") != "active") return false;
  (*st)["state"] = "failed";
  if (q->tracked == id) q->tracked.clear();
  q->rev++;
  kit::send(sc, "questFailed", player, 0, json{{"quest", id}});
  return true;
}
void openLog(int lp) {
  if (engine().server) return;
  g_shownRev[(size_t)std::clamp(lp, 0, 7)] = 0;
  logUi(engine().scene);
  ui::toggle(DOC, lp);
}
}  // namespace quests

namespace kiti {
void questFrame(Scene& sc, double dt) {
  static double nextFile = 0, nextCheck = 0;
  Engine& en = engine();
  if (en.time > nextFile) {
    nextFile = en.time + 1;
    if (g_stamp >= 0 && filesStamp(dataFiles("quests")) != g_stamp) load();
  }
  for (auto& lp : en.players)   // the quest log key on the player's own machine
    if (sc.playing && actions().pressed("quests", en.input, lp.pad, lp.index == 0 && en.gameInput) && (!ui::capturing(lp.index) || ui::isOpen(DOC, lp.index)))
      quests::openLog(lp.index);
  logUi(sc);
  if (dt <= 0 || en.time < nextCheck) return;
  nextCheck = en.time + 0.25;   // collect and reach: looked at four times a second, where the kit state is decided
  for (auto& [pid, pe] : sc.entities()) {
    QuestLog* q = pe->get<QuestLog>();
    if (!q || !authority(sc, pid)) continue;
    u32 player = pid;
    eachObjective(sc, player, "collect", [&](const std::string& id, const json& o, const std::string& oid) {
      count(sc, player, id, oid, std::min(o.value("n", 1), items::count(sc, player, o.value("item", std::string()))), true);
    });
    eachObjective(sc, player, "reach", [&](const std::string& id, const json& o, const std::string& oid) {
      dvec3 me = kit::actorCenter(sc, *pe);
      Entity* t = findTarget(sc, o.value("target", std::string()), me);
      if (t && glm::distance(me, sc.world(t).pos) <= o.value("radius", 4.0)) count(sc, player, id, oid, o.value("n", 1), true);
    });
  }
}
void registerQuests() {
  json& b = actions().bindings();
  if (!b.contains("quests")) b["quests"] = json::array({"key:J", "pad:Right"});
  auto onTarget = [](const char* type, bool killer) {
    return [type, killer](Scene& sc, const kit::Event& ev) {
      u32 player = killer ? ev.other : ev.other;   // died: other = the killer; interact / dialogueEnd: other = the user
      if (std::string(type) == "talk") player = ev.entity;   // dialogueEnd: entity = the player, other = the NPC
      u32 target = std::string(type) == "talk" ? ev.other : ev.entity;
      if (!player || !authority(sc, player) || !sc.get(player) || !sc.get(player)->get<QuestLog>()) return;
      eachObjective(sc, player, type, [&](const std::string& id, const json& o, const std::string& oid) {
        if (matches(sc, target, o.value("target", std::string()))) count(sc, player, id, oid, 1, false);
      });
    };
  };
  kit::on("died", onTarget("kill", true));
  kit::on("interact", onTarget("use", false));
  kit::on("dialogueEnd", onTarget("talk", false));
  // a player hears of its quests on its own machine (the server's events reach a client's player: kit_net.cpp)
  for (const char* ev : {"questStarted", "questStage", "questCompleted", "questFailed"})
    kit::on(ev, [ev](Scene&, const kit::Event& e) {
      int lp = kit::localPlayerOf(e.entity);
      if (lp < 0) return;
      std::string title = e.args.value("title", e.args.value("quest", std::string()));
      std::string what = !strcmp(ev, "questStarted") ? "New quest: " : !strcmp(ev, "questCompleted") ? "Quest done: " : !strcmp(ev, "questFailed") ? "Quest failed: " : "Quest updated: ";
      ui::notify(what + title, 3.5f, lp);
    });
  engine().addHud([](LocalPlayer& p, ivec4 r) { drawMarkers(p, r); });
  ui::onEvent("quest_track", [](const ui::Event& e) {   // (the log's "track" button: the player's own choice, shown here)
    Scene& sc = engine().scene;
    if (QuestLog* q = logOf(sc, kit::playerEntity(std::max(0, e.player)), false); q && !e.args.empty()) q->tracked = e.args[0], q->rev++;
  });
  registerCommand("quest.start", "quest.start <player> <id>", [](auto& a) {
    Entity* e = a.size() > 2 ? kit::entityArg(a[1]) : nullptr;
    return e ? json{{"ok", quests::start(engine().scene, e->id, a[2])}} : fail("quest.start <player> <id>");
  });
  registerCommand("quest.progress", "quest.progress <player> <id> <objective> [n]: count a custom objective", [](auto& a) {
    Entity* e = a.size() > 3 ? kit::entityArg(a[1]) : nullptr;
    return e ? json{{"ok", quests::progress(engine().scene, e->id, a[2], a[3], a.size() > 4 ? (int)num(a[4], 1) : 1)}} : fail("quest.progress <player> <id> <objective> [n]");
  });
  registerCommand("quest.advance", "quest.advance <player> <id>: finish the current stage", [](auto& a) {
    Entity* e = a.size() > 2 ? kit::entityArg(a[1]) : nullptr;
    return e ? json{{"ok", quests::advance(engine().scene, e->id, a[2])}} : fail("quest.advance <player> <id>");
  });
  registerCommand("quest.complete", "quest.complete <player> <id>: done now (its rewards run)", [](auto& a) {
    Entity* e = a.size() > 2 ? kit::entityArg(a[1]) : nullptr;
    return e ? json{{"ok", quests::complete(engine().scene, e->id, a[2])}} : fail("quest.complete <player> <id>");
  });
  registerCommand("quest.fail", "quest.fail <player> <id>", [](auto& a) {
    Entity* e = a.size() > 2 ? kit::entityArg(a[1]) : nullptr;
    return e ? json{{"ok", quests::fail(engine().scene, e->id, a[2])}} : fail("quest.fail <player> <id>");
  });
  registerCommand("quest.log", "quest.log [player]: a player's quests, flags and journal", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    QuestLog* q = e ? e->get<QuestLog>() : nullptr;
    if (!q) return json{{"quests", json::object()}};
    json j = logJson(q);
    j["raw"] = q->data;
    j["markers"] = json::array();
    for (auto& m : markersFor(engine().scene, e->id)) j["markers"].push_back(json{{"text", m.text}, {"pos", vecJson(m.pos)}});
    return j;
  });
  registerCommand("quest.list", "quest.list: the quest definitions", [](auto&) {
    json r = json::array();
    for (auto& id : quests::all()) r.push_back(json{{"id", id}, {"title", quests::def(id)->value("title", id)}, {"stages", quests::def(id)->value("stages", json::array()).size()}});
    return r;
  });
  registerCommand("quest.open", "quest.open [player]: show/hide the quest log", [](auto& a) {
    quests::openLog(a.size() > 1 ? (int)num(a[1]) : 0);
    return json{{"ok", true}};
  });
}
}  // namespace kiti

}  // namespace kosmos
