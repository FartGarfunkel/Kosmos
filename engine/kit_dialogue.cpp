// kit_dialogue.cpp: dialogue with choices (kits.h §7). Graphs are JSON files (the format is in kits.h); the machine with
// authority (offline: this one; in a session: the server) walks them: it checks conditions (items, flags, stats, quest
// states, Luau/C++ checks), runs actions (give/take items, flags, quests, events, Luau/C++ actions) and decides what the
// player sees. The player's machine shows it: ui/dialogue.rml with a typewriter, the speaker, an optional portrait and
// background (visual novels), and the voice clip with captions (audio::line) or a spoken line (audio::say).
// Ideas from Yarn Spinner and ink (MIT): nodes, choices with conditions, commands as actions; the code is Kosmos's own.
#include "audio.h"
#include "kit_internal.h"
#include "net.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

namespace {
const char* DOC = "ui/dialogue.rml";
std::map<std::string, json>& graphs() { static std::map<std::string, json> m; return m; }
i64 g_stamp = -1;
struct Session {
  u32 npc = 0;
  std::string asset, node, bg;   // bg: the background stays until a node changes it ("none" clears it)
  std::vector<int> shown;     // the node's choices offered (indices into "choices"); -1 = Continue / End
  int steps = 0;
};
std::unordered_map<u32, Session>& sessions() { static std::unordered_map<u32, Session> m; return m; }
struct Named { std::string name; dialogue::CheckFn check; dialogue::ActionFn action; u64 epoch; };
std::vector<Named>& named() { static std::vector<Named> v; return v; }
// the player's machine: the box as shown (typewriter)
struct View {
  json v;
  size_t shownChars = 0, total = 0;
  double t = 0;
  bool open = false;
};
std::array<View, 8> g_view;

void load() {
  graphs().clear();
  auto files = dataFiles("dialogue");
  for (auto& f : files) {
    json j;
    if (!loadJson(f, j) || !j.is_object()) {
      KWARN("dialogue: %s is not a JSON object", f.c_str());
      continue;
    }
    std::string base = f.substr(f.find_last_of('/') + 1);
    base = base.substr(0, base.size() - 5);
    std::string id = j.value("id", base);
    j["_file"] = f;
    graphs()[id] = j;
    if (id != base) graphs()[base] = j;
  }
  g_stamp = filesStamp(files);
}
const json* graph(const std::string& id) {
  if (g_stamp < 0) load();
  auto it = graphs().find(id);
  return it == graphs().end() ? nullptr : &it->second;
}
QuestLog* logOf(Scene& sc, u32 player, bool make) {
  Entity* e = sc.get(player);
  if (!e) return nullptr;
  QuestLog* q = e->get<QuestLog>();
  if (!q && make && authority(sc, player)) q = sc.add<QuestLog>(e);
  return q;
}
std::string speakerName(Scene& sc, const json& g, const json& node, u32 npc, std::string* portrait, bool* say) {
  std::string sp = node.value("speaker", std::string());
  if (g.contains("speakers") && g["speakers"].contains(sp)) {
    const json& s = g["speakers"][sp];
    if (portrait) *portrait = s.value("portrait", std::string());
    if (say) *say = s.value("say", false);
    return s.value("name", sp);
  }
  if (sp.empty() || sp == "self") {
    Entity* n = sc.get(npc);
    if (n) {
      if (Dialogue* d = n->get<Dialogue>(); d && !d->speaker.empty()) return d->speaker;
      return kit::displayName(*n);
    }
  }
  return sp;
}

// ---- the player's machine: show what the authority decided ----------------------------------------------------------
void present(int lp, const json& v) {
  if (lp < 0 || lp >= (int)g_view.size() || engine().server) return;
  View& w = g_view[(size_t)lp];
  if (!v.value("open", false)) {
    w.open = false;
    ui::setVar("dialogue", json{{"open", false}}, lp);
    if (ui::isOpen(DOC, lp)) ui::close(DOC, lp);
    return;
  }
  w.v = v;
  w.v["text"] = ui::tr(v.value("text", std::string()));   // (a localisation key: typed out in the player's language)
  w.open = true;
  w.total = w.v["text"].get<std::string>().size();
  w.shownChars = 0;
  w.t = 0;
  json d = w.v;
  d["full"] = w.v["text"];
  d["text"] = "";
  d["typing"] = true;
  ui::setVar("dialogue", d, lp);
  if (!ui::isOpen(DOC, lp)) ui::open(DOC, lp);
  std::string clip = v.value("clip", std::string()), text = v.value("text", std::string()), who = v.value("speaker", std::string());
  u32 npc = v.value("npc", 0u);
  if (!clip.empty()) audio::line(clip, ui::tr(text), who, npc);
  else if (v.value("say", false)) audio::say(ui::tr(text), npc, who);
}
void typewriter(double dt) {
  for (size_t i = 0; i < g_view.size(); i++) {
    View& w = g_view[i];
    if (!w.open || w.shownChars >= w.total) continue;
    w.t += dt;
    size_t n = std::min(w.total, (size_t)(w.t * settings().value("dialogueCharsPerSecond", 45.0)));
    while (n < w.total && (w.v["text"].get_ref<const std::string&>()[n] & 0xC0) == 0x80) n++;   // (whole UTF-8 characters)
    if (n == w.shownChars) continue;
    w.shownChars = n;
    ui::setVar("dialogue.text", w.v["text"].get<std::string>().substr(0, n), (int)i);
    if (n >= w.total) ui::setVar("dialogue.typing", false, (int)i);
  }
}
void sendView(Scene& sc, u32 player, const json& v) {
  int lp = kit::localPlayerOf(player);
  if (lp >= 0) return present(lp, v);
  Entity* e = sc.get(player);
  NetObject* n = e ? e->get<NetObject>() : nullptr;
  if (n && n->owner > 0) net::rpc(n->owner, "dlg.show", json{{"player", player}, {"view", v}});
}

// ---- the authority: walking the graph ---------------------------------------------------------------------------------
void show(Scene& sc, u32 player) {
  auto it = sessions().find(player);
  if (it == sessions().end()) return;
  Session& s = it->second;
  const json* g = graph(s.asset);
  if (!g || !g->contains("nodes") || !(*g)["nodes"].contains(s.node)) {
    if (g) KWARN("dialogue: %s has no node '%s'", s.asset.c_str(), s.node.c_str());
    return dialogue::end(sc, player);
  }
  const json& node = (*g)["nodes"][s.node];
  json choices = json::array();
  s.shown.clear();
  if (node.contains("choices") && node["choices"].is_array())
    for (int i = 0; i < (int)node["choices"].size(); i++) {
      const json& c = node["choices"][(size_t)i];
      if (c.contains("if") && !dialogue::check(sc, player, c["if"], s.npc)) continue;
      s.shown.push_back(i);
      choices.push_back(json{{"text", c.value("text", std::string("..."))}, {"action", "dlg_choose"}, {"a1", (int)s.shown.size() - 1}, {"a2", ""}});
    }
  if (s.shown.empty()) {   // nothing to pick: Continue (to next) or End
    s.shown.push_back(-1);
    bool more = node.contains("next") && !node["next"].get<std::string>().empty();
    choices.push_back(json{{"text", more ? "dlg.continue" : "dlg.end"}, {"action", "dlg_choose"}, {"a1", 0}, {"a2", ""}});
  }
  if (node.contains("bg")) s.bg = node["bg"] == "none" ? "" : node.value("bg", std::string());
  std::string portrait;
  bool say = false;
  json v = {{"open", true}, {"speaker", speakerName(sc, *g, node, s.npc, &portrait, &say)}, {"portrait", portrait}, {"say", say},
            {"text", node.value("text", std::string())}, {"clip", node.value("clip", std::string())}, {"bg", s.bg},
            {"choices", choices}, {"npc", s.npc}, {"node", s.node}, {"asset", s.asset}};
  sendView(sc, player, v);
}
// enter a node: its actions, then show it (actions may move on: goto / end)
void enter(Scene& sc, u32 player, const std::string& node) {
  auto it = sessions().find(player);
  if (it == sessions().end()) return;
  if (++it->second.steps > 512) {   // (a graph that loops through nodes without a choice)
    KWARN("dialogue: %s loops without asking: ended", it->second.asset.c_str());
    return dialogue::end(sc, player);
  }
  if (node.empty() || node == "end") return dialogue::end(sc, player);
  it->second.node = node;
  const json* g = graph(it->second.asset);
  if (!g || !(*g).contains("nodes") || !(*g)["nodes"].contains(node)) return show(sc, player);
  const json& n = (*g)["nodes"][node];
  if (n.contains("do")) {
    std::string at = node;
    dialogue::run(sc, player, n["do"], it->second.npc);
    auto again = sessions().find(player);
    if (again == sessions().end() || again->second.node != at) return;   // (ended, or went elsewhere)
  }
  // a node whose condition fails passes straight on to its "else" (or next)
  if (n.contains("if") && !dialogue::check(sc, player, n["if"], it->second.npc)) return enter(sc, player, n.value("else", n.value("next", std::string())));
  show(sc, player);
}
}  // namespace

void Dialogue::onAdd(Scene& sc) {
  if (entity && !entity->get<Interactable>()) {
    Interactable* it = sc.add<Interactable>(entity);
    if (it) it->prompt = "Talk", it->range = 3.0f;
  }
}

namespace dialogue {
std::vector<std::string> assets() {
  if (g_stamp < 0) load();
  std::vector<std::string> v;
  for (auto& [k, j] : graphs())
    if (j.value("id", k) == k || !j.contains("id")) v.push_back(k);
  return v;
}
void onCondition(const std::string& name, CheckFn fn) { named().push_back({name, std::move(fn), nullptr, moduleEpoch()}); }
void onAction(const std::string& name, ActionFn fn) { named().push_back({name, nullptr, std::move(fn), moduleEpoch()}); }
bool active(u32 player) { return sessions().count(player) > 0; }

json flag(Scene& sc, u32 player, const std::string& name) {
  QuestLog* q = logOf(sc, player, false);
  if (!q || !q->data.contains("flags") || !q->data["flags"].contains(name)) return nullptr;
  return q->data["flags"][name];
}
void setFlag(Scene& sc, u32 player, const std::string& name, const json& v) {
  if (routeOp(sc, player, json{{"op", "flag"}, {"name", name}, {"value", v}})) return;
  QuestLog* q = logOf(sc, player, true);
  if (!q) return;
  if (v.is_null()) q->data["flags"].erase(name);
  else q->data["flags"][name] = v;
  q->rev++;
}

bool check(Scene& sc, u32 player, const json& c, u32 npc) {
  if (c.is_array()) {
    for (auto& x : c)
      if (!check(sc, player, x, npc)) return false;
    return true;
  }
  if (!c.is_object()) return true;
  auto truthy = [](const json& v) { return !v.is_null() && v != false && v != 0 && v != ""; };
  if (c.contains("item")) {
    if (items::count(sc, player, c["item"].get<std::string>()) < c.value("n", 1)) return false;
  }
  if (c.contains("noItem") && items::count(sc, player, c["noItem"].get<std::string>()) > 0) return false;
  if (c.contains("flag")) {
    json v = flag(sc, player, c["flag"].get<std::string>());
    if (c.contains("is") ? v != c["is"] : !truthy(v)) return false;
  }
  if (c.contains("notFlag") && truthy(flag(sc, player, c["notFlag"].get<std::string>()))) return false;
  if (c.contains("stat")) {
    float v = stats::get(sc, player, c["stat"].get<std::string>());
    if (c.contains("min") && v < c["min"].get<float>()) return false;
    if (c.contains("max") && v > c["max"].get<float>()) return false;
  }
  if (c.contains("quest")) {
    std::string id = c["quest"].get<std::string>();
    if (c.contains("state") && quests::state(sc, player, id) != c["state"].get<std::string>()) return false;
    if (c.contains("stage") && quests::stage(sc, player, id) < c["stage"].get<int>()) return false;
  }
  for (const char* k : {"lua", "check"})
    if (c.contains(k)) {
      std::string n = c[k].get<std::string>();
      bool found = false;
      std::vector<Named> ns = named();
      for (auto& x : ns)
        if (x.check && x.name == n) {
          found = true;
          if (!x.check(sc, player, npc, c)) return false;
        }
      if (!found) KWARN("dialogue: no condition '%s' (dialogue.condition in Luau, dialogue::onCondition in C++)", n.c_str());
    }
  if (c.contains("not") && check(sc, player, c["not"], npc)) return false;
  if (c.contains("any")) {
    bool any = false;
    for (auto& x : c["any"]) any |= check(sc, player, x, npc);
    if (!any) return false;
  }
  return true;
}

void run(Scene& sc, u32 player, const json& acts, u32 npc) {
  if (!acts.is_array()) {
    if (acts.is_object()) run(sc, player, json::array({acts}), npc);
    return;
  }
  for (auto& a : acts) {
    if (!a.is_object()) continue;
    if (a.contains("if") && !check(sc, player, a["if"], npc)) continue;
    if (a.contains("give")) items::give(sc, player, a["give"].get<std::string>(), a.value("n", 1));
    if (a.contains("take")) items::take(sc, player, a["take"].get<std::string>(), a.value("n", 1));
    if (a.contains("set")) setFlag(sc, player, a["set"].get<std::string>(), a.value("value", json(true)));
    if (a.contains("heal")) kit::heal(sc, player, a["heal"].get<float>(), npc);
    if (a.contains("quest")) {
      std::string q = a["quest"].get<std::string>();
      if (a.value("start", false)) quests::start(sc, player, q);
      if (a.contains("objective")) quests::progress(sc, player, q, a["objective"].get<std::string>(), a.value("n", 1));
      if (a.value("advance", false)) quests::advance(sc, player, q);
      if (a.value("complete", false)) quests::complete(sc, player, q);
      if (a.value("fail", false)) quests::fail(sc, player, q);
    }
    if (a.contains("event")) kit::send(sc, a["event"].get<std::string>(), npc ? npc : player, player, a.value("args", json::object()));
    for (const char* k : {"lua", "call"})
      if (a.contains(k)) {
        std::string n = a[k].get<std::string>();
        bool found = false;
        std::vector<Named> ns = named();
        for (auto& x : ns)
          if (x.action && x.name == n) found = true, x.action(sc, player, npc, a);
        if (!found) KWARN("dialogue: no action '%s' (dialogue.action in Luau, dialogue::onAction in C++)", n.c_str());
      }
    if (a.contains("goto")) {
      if (sessions().count(player)) enter(sc, player, a["goto"].get<std::string>());
      return;
    }
    if (a.value("end", false)) {
      end(sc, player);
      return;
    }
  }
}

bool start(Scene& sc, u32 player, const std::string& asset, u32 npc, const std::string& node) {
  const json* g = graph(asset);
  if (!g) {
    KWARN("dialogue: no dialogue '%s' (data/dialogue)", asset.c_str());
    return false;
  }
  if (!authority(sc, player)) {   // a client: the server starts it (and checks the player may)
    net::rpc(0, "dlg.start", json{{"player", player}, {"asset", asset}, {"npc", npc}, {"node", node}});
    return true;
  }
  Session s;
  s.npc = npc;
  s.asset = asset;
  sessions()[player] = s;
  kit::send(sc, "dialogueStart", player, npc, json{{"dialogue", asset}});
  enter(sc, player, node.empty() ? g->value("start", std::string("start")) : node);
  return true;
}
bool choose(Scene& sc, u32 player, int i) {
  if (!authority(sc, player)) {
    net::rpc(0, "dlg.choose", json{{"player", player}, {"choice", i}});
    return true;
  }
  auto it = sessions().find(player);
  if (it == sessions().end() || i < 0 || i >= (int)it->second.shown.size()) return false;
  Session s = it->second;
  const json* g = graph(s.asset);
  if (!g) return false;
  const json& node = (*g)["nodes"][s.node];
  int ci = s.shown[(size_t)i];
  std::string next = node.value("next", std::string());
  if (ci >= 0) {
    const json& c = node["choices"][(size_t)ci];
    kit::send(sc, "dialogueChoice", player, s.npc, json{{"dialogue", s.asset}, {"node", s.node}, {"choice", ci}, {"text", c.value("text", std::string())}});
    if (c.contains("do")) {
      run(sc, player, c["do"], s.npc);
      auto again = sessions().find(player);
      if (again == sessions().end() || again->second.node != s.node) return true;
    }
    next = c.value("next", next);
  }
  enter(sc, player, next);
  return true;
}
void end(Scene& sc, u32 player) {
  if (!authority(sc, player)) {
    net::rpc(0, "dlg.choose", json{{"player", player}, {"choice", -1}});
    return;
  }
  auto it = sessions().find(player);
  if (it == sessions().end()) return;
  Session s = it->second;
  sessions().erase(it);
  sendView(sc, player, json{{"open", false}});
  kit::send(sc, "dialogueEnd", player, s.npc, json{{"dialogue", s.asset}, {"node", s.node}});   // (quests: talk objectives)
}
}  // namespace dialogue

namespace kiti {
void dialogueFrame(Scene& sc, double dt) {
  static i64 nextCheck = 0;
  if ((i64)engine().time > nextCheck) {
    nextCheck = (i64)engine().time + 1;
    if (g_stamp >= 0 && filesStamp(dataFiles("dialogue")) != g_stamp) load();
  }
  typewriter(dt);
  static bool wasPlaying = false;
  if (sc.playing && !wasPlaying && authority(sc, 0)) {   // play began: autoStart dialogues for player 1 (visual novels)
    for (auto& [id, e] : sc.entities())
      if (Dialogue* d = e->get<Dialogue>(); d && d->autoStart && e->enabled && kit::playerEntity(0))
        dialogue::start(sc, kit::playerEntity(0), d->asset, id, d->start);
  }
  if (!sc.playing && wasPlaying) {
    sessions().clear();
    for (size_t i = 0; i < g_view.size(); i++)
      if (g_view[i].open) present((int)i, json{{"open", false}});
  }
  wasPlaying = sc.playing;
  for (auto it = sessions().begin(); it != sessions().end();) {   // players gone, or walked away from the NPC
    Entity* p = sc.get(it->first);
    Entity* n = it->second.npc ? sc.get(it->second.npc) : nullptr;
    bool far = n && p && !n->get<Dialogue>()->autoStart && glm::distance(kit::actorCenter(sc, *p), kit::actorCenter(sc, *n)) > 8.0;
    if (!p || (it->second.npc && !n) || far) {
      u32 pl = it->first;
      ++it;
      dialogue::end(sc, pl);
    } else ++it;
  }
}

void registerDialogue() {
  {
    ComponentType t{"Dialogue", "Gameplay", "Talk to it: a dialogue graph (data/dialogue/*.json) with choices, conditions and actions.", {},
                    [] { return std::make_unique<Dialogue>(); }};
    t.fields = {KFIELD(Dialogue, asset, FieldType::String, 0, 0, "dialogue id (data/dialogue)"), KFIELD(Dialogue, start, FieldType::String, 0, 0, "node to begin at"),
                KFIELD(Dialogue, speaker, FieldType::String, 0, 0, "its name in the box"),
                KFIELD(Dialogue, autoStart, FieldType::Bool, 0, 0, "begin for player 1 when play starts")};
    registerComponentType(t);
  }
  {
    ComponentType t{"QuestLog", "Gameplay", "A player's quests, flags and journal (kept by the server; saved with the player).", {},
                    [] { return std::make_unique<QuestLog>(); }};
    t.fields = {KFIELD(QuestLog, tracked, FieldType::String, 0, 0, "the quest whose markers show")};
    registerComponentType(t);
  }
  onEpochDrop([](u64 ep) { std::erase_if(named(), [ep](auto& n) { return n.epoch == ep; }); });
  kit::on("interact", [](Scene& sc, const kit::Event& ev) {   // talking to an NPC (on the authority: the server)
    Entity* n = sc.get(ev.entity);
    Dialogue* d = n ? n->get<Dialogue>() : nullptr;
    if (!d || d->asset.empty() || !ev.other || !authority(sc, ev.other)) return;
    if (Health* h = n->get<Health>(); h && h->dead) return;
    dialogue::start(sc, ev.other, d->asset, ev.entity, d->start);
  });
  // the box's actions: a choice (or, while the line still types, the rest of the line at once)
  ui::onEvent("dlg_choose", [](const ui::Event& e) {
    int lp = std::max(0, e.player);
    if (lp < (int)g_view.size() && g_view[(size_t)lp].open && g_view[(size_t)lp].shownChars < g_view[(size_t)lp].total) {
      View& w = g_view[(size_t)lp];
      w.shownChars = w.total;
      ui::setVar("dialogue.text", w.v["text"], lp);
      ui::setVar("dialogue.typing", false, lp);
      return;
    }
    dialogue::choose(engine().scene, kit::playerEntity(lp), e.args.empty() ? 0 : (int)num(e.args[0], 0));
  });
  ui::onEvent("dlg_end", [](const ui::Event& e) { dialogue::end(engine().scene, kit::playerEntity(std::max(0, e.player))); });
  // network: the server walks dialogues; clients show them and ask
  RpcOptions any;
  any.from = RpcFrom::AnyPeer;
  any.perSecond = 20;
  auto own = [](const NetCall& c, u32 player) {   // a client acts only for its own player
    Entity* e = engine().scene.get(player);
    NetObject* n = e ? e->get<NetObject>() : nullptr;
    return c.from == 0 || (n && n->owner == c.from);
  };
  net::rpcRegister("dlg.choose", [own](const NetCall& c) {
    if (net::role() == NetRole::Client) return;
    u32 p = c.args.value("player", 0u);
    if (!own(c, p)) return;
    int i = c.args.value("choice", 0);
    if (i < 0) dialogue::end(engine().scene, p);
    else dialogue::choose(engine().scene, p, i);
  }, any);
  net::rpcRegister("dlg.start", [own](const NetCall& c) {   // a client's own start (dialogue.start from its script): the server checks
    if (net::role() == NetRole::Client) return;
    u32 p = c.args.value("player", 0u), npc = c.args.value("npc", 0u);
    Scene& sc = engine().scene;
    if (!own(c, p)) return;
    if (npc) {   // talking to someone: it must be near and have that dialogue
      Entity *n = sc.get(npc), *pe = sc.get(p);
      Dialogue* d = n ? n->get<Dialogue>() : nullptr;
      if (!d || !pe || d->asset != c.args.value("asset", std::string()) || glm::distance(kit::actorCenter(sc, *pe), kit::actorCenter(sc, *n)) > 6) return;
    } else if (!kit::clientLimits().clientDialogues) return;   // (a dialogue with nobody: only if the game allows it)
    dialogue::start(sc, p, c.args.value("asset", std::string()), npc, c.args.value("node", std::string()));
  }, any);
  net::rpcRegister("dlg.show", [](const NetCall& c) {
    int lp = kit::localPlayerOf(c.args.value("player", 0u));
    if (lp >= 0) present(lp, c.args.value("view", json::object()));
  });

  registerCommand("dialogue.start", "dialogue.start <asset> [player] [node] [npc]: begin a dialogue for a local player (default player 1)", [](auto& a) {
    if (a.size() < 2) return fail("dialogue.start <asset> [player] [node] [npc]");
    Scene& sc = engine().scene;
    u32 p = kit::playerEntity(a.size() > 2 ? (int)num(a[2]) : 0);
    Entity* npc = a.size() > 4 ? kit::entityArg(a[4]) : nullptr;
    if (!p) return fail("no such player (play first)");
    return json{{"started", dialogue::start(sc, p, a[1], npc ? npc->id : 0, a.size() > 3 ? a[3] : "")}};
  });
  registerCommand("dialogue.choose", "dialogue.choose <n> [player]: pick choice n (0-based) as a local player", [](auto& a) {
    if (a.size() < 2) return fail("dialogue.choose <n> [player]");
    int lp = a.size() > 2 ? (int)num(a[2]) : 0;
    if (lp < (int)g_view.size()) g_view[(size_t)lp].shownChars = g_view[(size_t)lp].total;
    return json{{"ok", dialogue::choose(engine().scene, kit::playerEntity(lp), (int)num(a[1]))}};
  });
  registerCommand("dialogue.view", "dialogue.view [player]: what the dialogue box shows a local player", [](auto& a) {
    int lp = a.size() > 1 ? (int)num(a[1]) : 0;
    if (lp < 0 || lp >= (int)g_view.size()) return fail("no such player");
    json v = g_view[(size_t)lp].v;
    v["open"] = g_view[(size_t)lp].open;
    v["typed"] = g_view[(size_t)lp].shownChars;
    return v;
  });
  registerCommand("dialogue.list", "dialogue.list: the dialogue assets", [](auto&) { return json(dialogue::assets()); });
  registerCommand("flag", "flag <player> <name> [json value | null]: a player's dialogue/quest flag", [](auto& a) -> json {
    if (a.size() < 3) return fail("flag <player> <name> [value]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    if (a.size() > 3) {
      json v = json::parse(a[3], nullptr, false);
      dialogue::setFlag(engine().scene, e->id, a[2], v.is_discarded() ? json(a[3]) : v);
    }
    return dialogue::flag(engine().scene, e->id, a[2]);
  });
}
}  // namespace kiti

}  // namespace kosmos
