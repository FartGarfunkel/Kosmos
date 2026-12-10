// kit_internal.h: what the gameplay kit files share (kit_*.cpp). Not for other engine files: they use kits.h.
#pragma once
#include "kits.h"

namespace kosmos::kiti {

inline json fail(const std::string& m) { return json{{"error", m}}; }
inline json vecJson(dvec3 v) { return json::array({v.x, v.y, v.z}); }
inline json vecJson(vec3 v) { return json::array({v.x, v.y, v.z}); }
inline double num(const std::string& s, double def = 0) {
  char* end = nullptr;
  double v = std::strtod(s.c_str(), &end);
  return end && end != s.c_str() ? v : def;
}
inline std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
// "a:1 b:2.5 c:-1" -> {a:1, b:2.5, c:-1} (also commas and '=')
std::map<std::string, float> parsePairs(const std::string& s);
std::string formatPairs(const std::map<std::string, float>& m);

// game-module registrations: an epoch per loaded module (0 = the engine); a registry drops its entries of an epoch
// when that module unloads (like the game UI's handlers)
u64 moduleEpoch();
void onEpochDrop(std::function<void(u64 epoch)> fn);

// the physics frame (the active planet / flat land): world <-> frame-local
WorldXf frameXf(const Scene& sc);
inline dvec3 toFrame(const Scene& sc, dvec3 w) { return frameXf(sc).toLocal(w); }
inline dvec3 fromFrame(const Scene& sc, dvec3 f) { return frameXf(sc).toWorld(f); }
dvec3 upAt(const Scene& sc, dvec3 worldPos);           // gravity "up" (terrain up, else -World gravity)
bool playing();                                        // the game runs this frame (play, not paused)

// local players: entity, view
struct PlayerView { int index = 0, pad = -1; u32 entity = 0; dvec3 eye{0}; dvec3 fwd{0, 0, -1}; };
std::vector<PlayerView> localPlayers();
bool kbmFor(int pad);                                  // may this player read keyboard and mouse now
std::string bindingLabel(const std::string& action, bool pad);   // "E", "X", "Left Mouse"

// lists the frame hook builds once per frame (entities with these components)
struct Frame {
  std::vector<u32> actors;                             // Health, or local players, or NavAgents with Perception
  u64 frame = ~0ull;
};
Frame& frameLists(Scene& sc);

// per-kit pieces (each kit file)
void registerInteract();
void registerHealth();
void registerItems();
void registerCrafting();
void registerStats();
void registerWater();
void registerPerception();
void registerBrains();
void registerKitLua();
void registerKitNet();                                  // kit_net.cpp: the "kits.op" RPC
// network sessions: changes are made by the machine that owns the entity (kit_net.cpp)
bool ownsHere(Scene& sc, u32 entity);                   // offline: always
bool routeOp(Scene& sc, u32 target, const json& op);    // true: sent to the owner (the caller stops there)
bool toServer(const json& op);                          // true: a client sent a server-only op to the server
json damageOp(const DamageInfo& d);
void interactFrame(Scene& sc, double dt);
void healthFrame(Scene& sc, double dt);
void itemsFrame(Scene& sc, double dt);
void waterFrame(Scene& sc, double dt);
void perceptionFrame(Scene& sc, double dt);
void brainsFrame(Scene& sc, double dt);
void itemsUi(Scene& sc);
void itemsReloadIfChanged();
void loadRecipes();                                     // kit_crafting.cpp
void recipesReloadIfChanged();
json craftingJson(Scene& sc, u32 crafter, const std::string& station);   // the crafting screen's data
void statsReloadIfChanged();
void brainsReloadIfChanged();
void factionsReloadIfChanged();
// what other kits use
double perceptionClock();                               // kit_ai.cpp: the clock Perception::Known times are on
json perceptionStats();
float statOr(Scene& sc, u32 entity, const std::string& stat, float def);   // Stats value, or def without a Stats
bool hasStat(Scene& sc, u32 entity, const std::string& stat);
void equipmentStats(Scene& sc, Entity& e);              // re-apply worn items' stat modifiers
void spawnPointFor(Scene& sc, Entity& e, dvec3& localPos);   // where a dead player comes back
json inventoryJson(const Inventory& inv, int selected = -1);
// data files: engine data/<dir>/*.json then projects/<p>/data/<dir>/*.json (later ids replace earlier ones)
std::vector<std::string> dataFiles(const std::string& dir);
i64 filesStamp(const std::vector<std::string>& files);  // changes when any file changes / appears / goes
std::string resolveData(const std::string& rel);        // project file if it exists, else engine data/<rel>

}  // namespace kosmos::kiti
