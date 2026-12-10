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
void registerDialogue();                                // kit_dialogue.cpp
void registerQuests();                                  // kit_quest.cpp
void registerDialogueEditor();                          // kit_dialogue_editor.cpp: the Dialogue & Quests panel
void dialogueFrame(Scene& sc, double dt);
void registerCombat();                                  // kit_combat.cpp
void registerWeapons();                                 // kit_weapons.cpp
void combatFrame(Scene& sc, double dt);
void weaponsFrame(Scene& sc, double dt);
void combatOp(Scene& sc, u32 entity, const json& op);   // a client's press, on the server
// kit_melee.cpp (polishD): the blade's sweep, shields, dismemberment, tool actions
struct MeleeSwing {                                     // a running move as the blade sweep sees it
  const char* name = "";
  float hitFrom = 0, hitTo = 0, damage = 0, impact = 1, pierce = 0;
  float arc = 0, arcLen = 1;                            // the arc fallback: degrees across, reach from the shoulder (m)
  int strikes = 1;
  bool leftHand = false;
  float cut = 0;                                        // how much of the damage cuts (limbs): sword 1, mace 0
  float weight = 1;                                     // kg-ish: knocks loose things harder
  std::string socket = "mainhand hand_r right_hand hand"; // the hand socket(s) the weapon hangs on
  vec3 edgeA{0, 0.12f, 0}, edgeB{0, 0.95f, 0};          // the edge in the socket's frame (hilt end, tip)
  float edgeRadius = 0.03f;
};
void registerMelee();
void meleeFrame(Scene& sc, double dt);
void meleeSweep(Scene& sc, Entity& e, Combatant& c, const MeleeSwing& mv, float t0, float t1);
std::string meleeToolPick(Scene& sc, Entity& e, Combatant& c);   // a press: "chop"/"mine"... from the aim ("" = a swing)
void meleeToolStrike(Scene& sc, Entity& e, Combatant& c, const MeleeSwing& mv);
void combatStagger(Scene& sc, Entity& e, Combatant& c, float secs, const char* why);   // kit_combat.cpp
bool shieldRay(Scene& sc, u32 ignore, dvec3 o, dvec3 d, double maxDist, double& dist, u32& owner, dvec3& normal);
void shieldTakesShot(Scene& sc, u32 owner, u32 shooter, float dmg, dvec3 at, dvec3 normal);
void weaponOp(Scene& sc, u32 entity, const json& op, int from);
void questFrame(Scene& sc, double dt);
// network sessions (kit_net.cpp): the server decides every entity's kit state (Health, Inventory, Equipment, Stats),
// a client's own players too (anti-cheat); clients ask it with "kits.op" and get its values back as field patches.
// Simulation (AI brains, perception, pickups' bodies) stays with the entity's owner (ownsHere).
bool ownsHere(Scene& sc, u32 entity);                   // simulated here (offline: always)
bool authority(Scene& sc, u32 entity);                  // its kit state is decided here (offline and server: always)
bool routeOp(Scene& sc, u32 target, const json& op);    // true: a client sent it to the server (the caller stops there)
bool toServer(const json& op);                          // true: a client sent a server-only op to the server
json damageOp(const DamageInfo& d);
void applyOp(Scene& sc, const json& op, int from);      // run an op here (from: the asking client, 0 = this machine)
bool invOp(Scene& sc, u32 entity, json op);             // an inventory op on `entity`: here, or asked of the server
void netForward(Scene& sc, const kit::Event& ev);       // server: an event about a client's player goes to its machine too
// what a player sees and hears of a kit change (damage numbers, hurt sounds): here, and on the server to every client
void fx(Scene& sc, dvec3 worldPos, const std::string& text, vec4 color, const std::string& sound, float volume, float rise = 0.8f);
void pushRemote(Scene& sc, Entity& e, dvec3 worldDv);   // server: a client's player was pushed: its machine moves it
void applyComponentJson(Scene& sc, Entity& e, const std::string& type, const json& cj, bool replace);   // kit_core.cpp
json componentJson(const Component& c);                 // fields + extra data
void applyPlayerTemplate(Scene& sc, Entity& e);         // project.json kits.player onto a player (missing components only)
u32 dropNow(Scene& sc, u32 entity, int slot, int n, dvec3 worldDir);   // kit_items.cpp: items::drop here (-> the pickup)
// kit::interact with `slack` metres past the range (kit_interact.cpp)
bool interactWith(Scene& sc, u32 user, u32 target, bool force, double slack, std::string* why);
void interactFrame(Scene& sc, double dt);
void healthFrame(Scene& sc, double dt);
void itemsFrame(Scene& sc, double dt);
void waterFrame(Scene& sc, double dt);
void perceptionFrame(Scene& sc, double dt);
void brainsFrame(Scene& sc, double dt);
void itemsUi(Scene& sc);
void iconsFrame();                                      // kit_items.cpp: item icons rendered from models, one a frame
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
