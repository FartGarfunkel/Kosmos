// net_players.cpp: who the players are and what the server keeps of them. Main thread only.
//  - Identity: each install has a random key (net_connect.cpp identityKey); a server keeps its hash in the player's
//    record the first time a name is used (trust on first use). The same identity coming back takes over its old
//    session; another identity cannot take a name that has a record (DokuQuest: same name from the same computer).
//  - Records (DokuQuest keeps each player's body and bags on the server): when a player leaves, drops, or every 30 s,
//    the server writes where they are, their Script props and whatever game hooks add, keyed by name, into
//    user()/netplayers/<world>.json. When they come back the record goes with the welcome; their machine spawns them
//    there and game hooks restore the rest.
//  - Reconnect: a player whose connection dropped (not one who left) stays in the world for 60 s, still and
//    unowned; if the same identity joins again in that time it gets that very entity back.
#include <enet/enet.h>

#include <fstream>

#include "net_internal.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }
static json g_records = json::object();   // lower-case name -> record
static std::string g_file;
static double g_savedAt = 0;
struct RecordHook {
  std::string name;
  PlayerSaveFn save;
  PlayerLoadFn load;
  int module = 0;
  std::weak_ptr<int> alive;
};
static std::vector<RecordHook> g_hooks;
constexpr double KEEP_SECONDS = 60;

static std::string lower(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
static bool hookAlive(const RecordHook& h) { return h.module == 0 || !h.alive.expired(); }

void addPlayerRecordHook(const std::string& name, PlayerSaveFn save, PlayerLoadFn load) {
  std::erase_if(g_hooks, [&](const RecordHook& h) { return h.name == name; });
  RecordHook h{name, std::move(save), std::move(load), currentModule(), {}};
  if (h.module) {   // dropped with its module (its update hooks die with it, and this token)
    auto tok = std::make_shared<int>(0);
    h.alive = tok;
    engine().addUpdateHook([tok](double) {});
  }
  g_hooks.push_back(std::move(h));
}
json playerRecords() { return g_records; }
void setPlayerRecords(const json& all) { g_records = all.is_object() ? all : json::object(); }
json playerRecord(const std::string& name) { return g_records.value(lower(name), json()); }

static std::string recordsFile() {
  std::string n = sc().name.empty() ? "world" : sc().name;
  for (auto& c : n)
    if (!isalnum((unsigned char)c) && c != '-' && c != '_') c = '_';
  return paths::userFile("netplayers/" + n + ".json");
}
void loadPlayerRecords() {
  g_file = recordsFile();
  json j;   // (merged: records a loaded save brought stay)
  if (!g_records.is_object()) g_records = json::object();
  if (loadJson(g_file, j) && j.is_object())
    for (auto& [k, v] : j.items())
      if (!g_records.contains(k)) g_records[k] = v;
  g_savedAt = nowSeconds();
  if (!g_records.empty()) KLOG("net: %d player record(s) for this world (%s)", (int)g_records.size(), g_file.c_str());
}

// what the server keeps of a player now
static void capture(const Peer& p, Entity& e) {
  if (p.recordKey.empty()) return;
  json& r = g_records[p.recordKey];
  if (!r.is_object()) r = json::object();
  r["name"] = p.name;
  r["id"] = p.idHash;
  r["parent"] = e.parent;
  r["pos"] = {e.pos.x, e.pos.y, e.pos.z};
  r["rot"] = {e.rot.w, e.rot.x, e.rot.y, e.rot.z};
  if (auto* s = e.get<Script>()) {
    json props = s->props;
    props.erase("local");
    r["props"] = props;
  }
  r["seen"] = (double)std::time(nullptr);
  for (auto& h : g_hooks)
    if (hookAlive(h) && h.save) h.save(e, r);
}
static void captureAll(const Peer& p) {
  for (auto& [id, e] : sc().entities())
    if (auto* n = e->get<NetObject>(); n && n->owner == p.id && isPlayerEntity(*e) && e->get<Script>()->props.value("local", 0) == 0) capture(p, *e);
}
void savePlayerRecords() {
  if (!isServer()) return;
  for (auto& p : S().peers)
    if (p.state == 2) captureAll(p);
  if (g_file.empty()) g_file = recordsFile();
  if (!saveJson(g_file, g_records)) KWARN("net: could not save the player records (%s)", g_file.c_str());
  g_savedAt = nowSeconds();
}

// HELLO: is this name theirs? (and did they drop a moment ago: their entity is waiting)
std::string claimRecord(Peer& p) {
  State& st = S();
  std::string key = lower(p.name);
  if (g_records.contains(key) && g_records[key].is_object()) {
    std::string id = g_records[key].value("id", "");
    if (!id.empty() && id != p.idHash)
      return "The name " + p.name + " belongs to another player on this server: pick another name (Network panel: Your name)";
  }
  p.recordKey = key;
  if (!g_records.contains(key)) g_records[key] = {{"name", p.name}, {"id", p.idHash}, {"seen", (double)std::time(nullptr)}};
  auto it = st.kept.find(p.idHash);
  if (it != st.kept.end()) {
    if (sc().get(it->second.entity)) p.resume = it->second.entity;
    st.kept.erase(it);
  }
  return "";
}
json recordFor(const Peer& p) {
  if (p.recordKey.empty() || !g_records.contains(p.recordKey)) return json();
  return g_records[p.recordKey];
}

// a player's machine left: its record is written; a drop (not a goodbye) keeps the player in the world a while
bool keepOrDropPlayer(const Peer& p, Entity& e, bool keep) {
  if (e.get<Script>()->props.value("local", 0) == 0) capture(p, e);
  if (!keep || p.idHash.empty() || e.get<Script>()->props.value("local", 0) != 0) return false;
  State& st = S();
  st.kept[p.idHash] = {e.id, nowSeconds() + KEEP_SECONDS, p.name};
  if (auto* n = e.get<NetObject>()) n->owner = 0;   // nobody's while it waits: it stands still
  e.enabled = false;
  if (Character* c = engine().character(e.id, false)) c->manual = true;   // (no gravity, no physics: frozen)
  KLOG("net: %s dropped: their player waits %.0f s for them to come back", p.name.c_str(), KEEP_SECONDS);
  return true;
}

// WELCOME: a resumed player's entity goes back to its machine
void resumePlayer(Peer& p) {
  Entity* e = p.resume ? sc().get(p.resume) : nullptr;
  if (!e) {
    p.resume = 0;
    return;
  }
  if (auto* n = e->get<NetObject>()) n->owner = p.id;
  e->enabled = true;
  if (Character* c = engine().character(e->id, false)) c->manual = false;
  predictForget(e->id);
  ghostMade(p, e->id, true);   // (it has no copy: spawned to it, and it takes it as its own player)
  KLOG("net: %s has their player back (%u)", p.name.c_str(), e->id);
}

void playerRecordsFrame(double now) {
  State& st = S();
  for (auto it = st.kept.begin(); it != st.kept.end();) {   // nobody came back: the player goes
    if (now < it->second.until) {
      ++it;
      continue;
    }
    u32 id = it->second.entity;
    KLOG("net: %s did not come back: their player leaves", it->second.name.c_str());
    it = st.kept.erase(it);
    if (sc().get(id)) {
      sc().destroy(id);   // (the server tick sees it gone and tells whoever has it)
      st.playersDirty = true;
    }
  }
  if (now - g_savedAt > 30) savePlayerRecords();
}

// the player's own machine: put it where it was and give it back what it had
void applyRecordHere(Entity& e, const json& r) {
  if (!r.is_object()) return;
  Scene& s = sc();
  u32 parent = r.value("parent", 0u);
  if (r.contains("pos") && r["pos"].is_array() && r["pos"].size() == 3 && parent && s.get(parent)) {
    if (e.parent != parent) s.setParent(e.id, parent, false);
    e.pos = dvec3(r["pos"][0].get<double>(), r["pos"][1].get<double>(), r["pos"][2].get<double>());
    if (r.contains("rot") && r["rot"].is_array() && r["rot"].size() == 4)
      e.rot = glm::normalize(dquat(r["rot"][0].get<double>(), r["rot"][1].get<double>(), r["rot"][2].get<double>(), r["rot"][3].get<double>()));
    if (Character* c = engine().character(e.id, false)) c->setPosition(e.pos), c->setVelocity(vec3(0));
  }
  if (auto* sc2 = e.get<Script>(); sc2 && r.contains("props") && r["props"].is_object()) {
    int local = sc2->props.value("local", 0);
    for (auto& [k, v] : r["props"].items()) sc2->props[k] = v;
    sc2->props["local"] = local;
  }
  for (auto& h : g_hooks)
    if (hookAlive(h) && h.load) h.load(e, r);
  KLOG("net: our player record is back (%s)", r.value("name", std::string("?")).c_str());
}

void registerPlayerCommands() {
  registerCommand("net.players", "net.players [save]: the server's player records (save: write them now)", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "save") savePlayerRecords();
    json r = g_records;
    for (auto& [k, v] : r.items())
      if (v.is_object()) v.erase("id");   // (identity hashes stay on the server)
    json kept = json::array();
    for (auto& [id, k] : S().kept) kept.push_back({{"name", k.name}, {"entity", k.entity}, {"secondsLeft", k.until - nowSeconds()}});
    return json{{"records", r}, {"waiting", kept}, {"file", g_file}};
  });
}

}  // namespace kosmos::net
