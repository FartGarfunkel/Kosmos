// store.h (parity2): store and platform services behind one store-neutral API. Games call store::*; a backend does
// the platform's part. Achievements, stats, leaderboards, cloud saves, rich presence, friends, invites and lobbies.
//
// Backends
//  - "local" (always there): achievements and stats in user()/store/<project>/local.json, a toast in the game UI when
//    one unlocks, the shell's Achievements page (data/ui/shell/achievements.rml), leaderboards of this computer,
//    cloud saves mirrored to a folder (store.cloud dir <path>: a Dropbox/Syncthing folder; default user()/cloud/<project>),
//    lobbies = LAN games (net::lanGames / host / join), invites = a connect string on the clipboard.
//  - "steam" (store_steam.cpp): built only when CMake gets -DKOSMOS_STEAMWORKS_SDK=<path of the Steamworks SDK> (the
//    SDK is proprietary: it is never vendored). It uses the SDK's flat C API. Steam runs on top of the local store:
//    every unlock and stat is kept locally too (the Achievements page works the same), and Steam gets each change.
//    Chosen by project.json "store": {"backend": "steam", "steam": {"appId": 480}} or `--store steam`; when Steam
//    can't start (no client running, no SDK in this build) the game goes on with "local" and says why in the log.
//
// Definitions: projects/<p>/data/achievements.json (hot-reloaded), for example
//   {"achievements": [{"id": "first_kill", "name": "First blood", "description": "Defeat an enemy",
//                      "icon": "assets/ui/ach/first_kill.png", "hidden": false, "stat": "kills", "goal": 1,
//                      "steam": "ACH_FIRST_KILL"}],
//    "stats": [{"name": "kills", "type": "int", "steam": "stat_kills"}],
//    "leaderboards": [{"name": "fastest_lap", "sort": "ascending", "display": "time"}]}
//   "name"/"description" starting with '#' are localisation keys (ui::tr). An achievement with "stat" and "goal" unlocks
//   by itself when the stat reaches the goal and shows its progress. "steam" names the platform's id (default: the same).
//
// C++:  store::unlock("first_kill"); store::addStat("kills", 1); store::submitScore("fastest_lap", 8312);
//       store::fetchScores("fastest_lap", store::Range::Global, 10, [](const store::Scores& s) { ... });
//       store::setPresence("status", "Racing on Ridge Road"); store::onJoinRequest([](const std::string& connect) {...});
// Luau: store.unlock(id), store.progress(id, cur, max), store.unlocked(id), store.achievements(), store.stat(name),
//       store.setStat(name, v), store.addStat(name, d), store.submitScore(board, score[, fn]),
//       store.scores(board, {range = "global"|"around"|"friends", count = 10}, fn), store.presence(key, value),
//       store.friends(), store.invite(friendId), store.lobbies(fn), store.createLobby({max = 8, public = true}[, fn]),
//       store.joinLobby(id), store.backend(), store.cloudSync()
// Commands: store.info, store.list, store.unlock <id>, store.lock <id> (testing), store.reset, store.stat <name> [value],
//           store.scores <board>, store.submit <board> <score>, store.presence <key> <value>, store.friends,
//           store.lobbies, store.invite [friend], store.cloud [on|off|sync|dir <path>|status].
// Netcode: a platform join request (an invite accepted, "Join game" on a friend) calls the join handler; the default
// one runs net::join with the address in the connect string ("--join host:port", also what a game launched by an
// invite finds on its command line). While hosting, rich presence "connect" is that string so friends can join.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core.h"

namespace kosmos::store {

struct Achievement {
  std::string id, name, description;   // name/description already translated
  std::string icon;                     // absolute path ("" if none), for <img src>
  std::string stat, platformId;         // the stat it follows ("" if none); the id on the platform
  bool hidden = false;                  // shown as "???" until unlocked
  bool unlocked = false;
  i64 unlockedAt = 0;                   // unix time
  double progress = 0, goal = 0;        // goal 0: no progress bar
};
struct Stat {
  std::string name, platformId;
  bool isFloat = false;
  double value = 0;
};
enum class Range { Global, AroundMe, Friends };
struct ScoreEntry {
  int rank = 0;
  i64 score = 0;
  std::string user, userId;
  bool me = false;
};
struct Scores {
  bool ok = false;
  std::string board, error;
  std::vector<ScoreEntry> entries;
};
struct Friend {
  std::string id, name;
  bool online = false, playing = false;   // playing: this game
};
struct Lobby {
  std::string id, name, owner, connect;   // connect: "--join host:port" (local: the address of the LAN game)
  int members = 0, max = 0;
  bool locked = false;
};
using ScoresFn = std::function<void(const Scores&)>;
using LobbiesFn = std::function<void(bool ok, const std::vector<Lobby>&, const std::string& error)>;
using LobbyFn = std::function<void(bool ok, const Lobby&, const std::string& error)>;
using JoinFn = std::function<void(const std::string& connect)>;

// The platform side. The core (store.cpp) keeps the state, files, toasts and UI; a backend mirrors changes to its
// platform and answers what only it knows. Everything a backend leaves out falls back to the local behaviour.
class Backend {
 public:
  virtual ~Backend() = default;
  virtual const char* name() const = 0;
  virtual bool start(std::string& why) { return true; }   // false: not available (why says so)
  virtual void stop() {}
  virtual void frame() {}                                   // callbacks, async results
  // achievements and stats: pushed by the core; pull() merges the platform's unlocks in at start
  virtual void unlocked(const Achievement& a) {}
  virtual void locked(const Achievement& a) {}
  virtual void progress(const Achievement& a, double cur, double max) {}
  virtual void stat(const Stat& s) {}
  virtual void commit() {}                                  // a batch of changes is done (Steam: StoreStats)
  virtual void pull(std::map<std::string, bool>& unlockedById) {}
  virtual std::string achievementIcon(const Achievement& a) { return ""; }   // platform icon as a PNG path, "" none
  // leaderboards: return false to let the local board answer
  virtual bool submitScore(const std::string& board, i64 score, bool keepBest, ScoresFn fn) { return false; }
  virtual bool fetchScores(const std::string& board, Range r, int count, ScoresFn fn) { return false; }
  // cloud files ("saves/<slot>/<file>"): names -> (unix time, bytes)
  virtual bool cloudAvailable() { return false; }
  virtual bool cloudList(std::map<std::string, std::pair<i64, size_t>>& out) { return false; }
  virtual bool cloudRead(const std::string& name, std::string& data) { return false; }
  virtual bool cloudWrite(const std::string& name, const std::string& data) { return false; }
  virtual bool cloudRemove(const std::string& name) { return false; }
  // people
  virtual void presence(const std::string& key, const std::string& value) {}
  virtual void clearPresence() {}
  virtual std::string userName() { return ""; }
  virtual bool friends(std::vector<Friend>& out) { return false; }
  virtual bool invite(const std::string& friendId, const std::string& connect) { return false; }
  virtual bool inviteDialog() { return false; }             // the platform's own invite window
  virtual bool lobbies(LobbiesFn fn) { return false; }
  virtual bool createLobby(int max, bool isPublic, LobbyFn fn) { return false; }
  virtual bool joinLobby(const std::string& id, LobbyFn fn) { return false; }
  virtual void leaveLobby() {}
};

// ---- achievements ----------------------------------------------------------------------------------------------------
bool unlock(const std::string& id);                     // false: no such achievement (already unlocked: true, no toast)
bool lock(const std::string& id);                       // testing: take it back
void progress(const std::string& id, double cur, double max = 0);   // a progress notice (max 0: the definition's goal)
bool isUnlocked(const std::string& id);
std::vector<Achievement> achievements();                // in definition order
void resetAll();                                        // every achievement and stat back to the start (testing)
// ---- stats -----------------------------------------------------------------------------------------------------------
double stat(const std::string& name);
void setStat(const std::string& name, double value);   // achievements following it unlock at their goal
void addStat(const std::string& name, double delta);
std::vector<Stat> stats();
// ---- leaderboards ----------------------------------------------------------------------------------------------------
void submitScore(const std::string& board, i64 score, ScoresFn fn = {});   // keeps the best (the board's sort order)
void fetchScores(const std::string& board, Range r, int count, ScoresFn fn);
// ---- cloud saves -----------------------------------------------------------------------------------------------------
bool cloudEnabled();
void setCloud(bool on);
json cloudSync();                                       // now: {up, down, removed, skipped, error}
// ---- people, presence, invites, lobbies -------------------------------------------------------------------------------
void setPresence(const std::string& key, const std::string& value);   // "" value: remove the key
void clearPresence();
std::map<std::string, std::string> presence();
std::string userName();                                 // the platform account's name (local: the player name)
std::vector<Friend> friends();
std::string connectString();                            // "--join host:port" while hosting, else ""
bool invite(const std::string& friendId = "");          // "" : the platform's invite window (local: clipboard)
void lobbies(LobbiesFn fn);
void createLobby(int max, bool isPublic, LobbyFn fn = {});
void joinLobby(const std::string& id, LobbyFn fn = {});
void onJoinRequest(JoinFn fn);                          // replaces the default (net::join with the connect string)
void requestJoin(const std::string& connect);           // backends call this when the platform asks to join
// ---- backend ---------------------------------------------------------------------------------------------------------
std::string backendName();
Backend* steamBackend();                                // a new Steam backend (caller owns it); nullptr without the SDK
void registerStore();                                   // Engine::init after the UI: definitions, backend, commands
void dropModuleCallbacks();                             // a game module unloads: its join handler goes
}  // namespace kosmos::store
