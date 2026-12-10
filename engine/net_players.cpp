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
#include "worldstore.h"

namespace kosmos::net {

// The records themselves live in the engine's players:: store (worldstore.h: players/<key>.json in a world store,
// else user()/netplayers/<scene>.json); this file decides what goes in them and when.
static Scene& sc() { return engine().scene; }
static double g_savedAt = 0;
constexpr double KEEP_SECONDS = 60;

static std::string lower(std::string s) { return players::keyFor(s); }

void addPlayerRecordHook(const std::string& name, PlayerSaveFn save, PlayerLoadFn load) {
  players::addHook(name, std::move(save), std::move(load));   // (dropped with its module)
}
json playerRecords() { return players::all(); }
void setPlayerRecords(const json& all) { players::replaceAll(all); }
json playerRecord(const std::string& name) { return players::get(lower(name)); }

static std::string recordsFile() {
  std::string n = sc().name.empty() ? "world" : sc().name;
  for (auto& c : n)
    if (!isalnum((unsigned char)c) && c != '-' && c != '_') c = '_';
  return paths::userFile("netplayers/" + n + ".json");
}
void loadPlayerRecords() {
  players::load(recordsFile());   // (merged: records a loaded save brought stay; a world store has its own)
  g_savedAt = nowSeconds();
  if (!players::keys().empty()) KLOG("net: %d player record(s) for this world", (int)players::keys().size());
}

static int localOf(const Entity& e) { return e.get<Script>() ? std::clamp(e.get<Script>()->props.value("local", 0), 0, 3) : 0; }
std::string recordKeyFor(const Peer& p, int local) {
  if (p.recordKey.empty()) return "";
  // ("name+2": '+' never comes out of keyFor, so no player's own name can take it)
  return local <= 0 ? p.recordKey : p.recordKey + "+" + std::to_string(local + 1);
}
static std::string keptKey(const std::string& idHash, int local) { return local <= 0 ? idHash : idHash + "#" + std::to_string(local + 1); }

// what the server keeps of a player now (split-screen players 2-4 of a machine: records of their own)
static void capture(const Peer& p, Entity& e) {
  int local = localOf(e);
  std::string key = recordKeyFor(p, local);
  if (key.empty()) return;
  json r = players::get(key);
  if (!r.is_object()) r = json::object();
  r["name"] = local ? strf("%s (%d)", p.name.c_str(), local + 1) : p.name;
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
  players::runWriteHooks(e, r);
  players::set(key, r);
}
static void captureAll(const Peer& p) {
  for (auto& [id, e] : sc().entities())
    if (auto* n = e->get<NetObject>(); n && n->owner == p.id && isPlayerEntity(*e)) capture(p, *e);
}
void savePlayerRecords() {
  if (!isServer()) return;
  for (auto& p : S().peers)
    if (p.state == 2) captureAll(p);
  players::save();
  g_savedAt = nowSeconds();
}

// HELLO: is this name theirs? (and did they drop a moment ago: their entity is waiting)
std::string claimRecord(Peer& p) {
  State& st = S();
  std::string key = lower(p.name);
  json have = players::get(key);
  if (have.is_object()) {
    std::string id = have.value("id", "");
    if (!id.empty() && id != p.idHash)
      return "The name " + p.name + " belongs to another player on this server: pick another name (Network panel: Your name)";
  }
  p.recordKey = key;
  if (!have.is_object()) players::set(key, {{"name", p.name}, {"id", p.idHash}, {"seen", (double)std::time(nullptr)}});
  p.resumes.clear();
  for (int k = 0; k < 4; k++) {   // its players kept from a drop: those its machine has again come back to it
    auto it = st.kept.find(keptKey(p.idHash, k));
    if (it == st.kept.end() || k >= p.locals) continue;
    if (sc().get(it->second.entity)) p.resumes.push_back({k, it->second.entity});
    st.kept.erase(it);
  }
  return "";
}
json recordForLocal(const Peer& p, int local) {
  std::string key = recordKeyFor(p, local);
  return key.empty() ? json() : players::get(key);
}
json recordFor(const Peer& p) {
  json all = json::object();
  for (int k = 0; k < 4; k++)
    if (json r = recordForLocal(p, k); r.is_object()) {
      r.erase("id");   // (identity hashes stay on the server)
      all[std::to_string(k)] = r;
    }
  return all;
}

// a player's machine left: its record is written; a drop (not a goodbye) keeps the player in the world a while
bool keepOrDropPlayer(const Peer& p, Entity& e, bool keep) {
  capture(p, e);
  if (!keep || p.idHash.empty()) return false;
  State& st = S();
  int local = localOf(e);
  st.kept[keptKey(p.idHash, local)] = {e.id, nowSeconds() + KEEP_SECONDS, local ? strf("%s (%d)", p.name.c_str(), local + 1) : p.name};
  if (auto* n = e.get<NetObject>()) n->owner = 0;   // nobody's while it waits: it stands still
  e.enabled = false;
  if (Character* c = engine().character(e.id, false)) c->manual = true;   // (no gravity, no physics: frozen)
  KLOG("net: %s dropped: their player %u waits %.0f s for them to come back", p.name.c_str(), e.id, KEEP_SECONDS);
  return true;
}

// WELCOME: resumed players' entities go back to their machine
void resumePlayer(Peer& p) {
  for (auto& [local, id] : p.resumes) {
    Entity* e = sc().get(id);
    if (!e) continue;
    if (auto* n = e->get<NetObject>()) n->owner = p.id;
    e->enabled = true;
    if (Character* c = engine().character(e->id, false)) c->manual = false;
    predictForget(e->id);
    ghostMade(p, e->id, true);   // (it has no copy: spawned to it, and it takes it as its own player)
    playerArrived(p, *e, true);
    KLOG("net: %s has their player %d back (%u)", p.name.c_str(), local + 1, e->id);
  }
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
  players::runReadHooks(e, r);
  KLOG("net: our player record is back (%s)", r.value("name", std::string("?")).c_str());
}

void registerPlayerCommands() {
  registerCommand("net.regions", "net.regions: baked terrain regions asked for, sent and received (join streaming)", [](auto&) { return regionStats(); });
  registerCommand("net.players", "net.players [save]: the server's player records (save: write them now)", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "save") savePlayerRecords();
    json r = players::all();
    for (auto& [k, v] : r.items())
      if (v.is_object()) v.erase("id");   // (identity hashes stay on the server)
    json kept = json::array();
    for (auto& [id, k] : S().kept) kept.push_back({{"name", k.name}, {"entity", k.entity}, {"secondsLeft", k.until - nowSeconds()}});
    return json{{"records", r}, {"waiting", kept}, {"store", world::isOpen() ? world::dir() + "/players" : recordsFile()}};
  });
}

}  // namespace kosmos::net
