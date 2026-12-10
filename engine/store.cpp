// store.cpp (parity2): the store-neutral core (store.h): definitions (projects/<p>/data/achievements.json), the local
// state file, the "local" backend, leaderboards of this computer, cloud save sync (slots <-> a backend's files),
// presence, invites and lobbies for the netcode's join flow, and the store.* commands. The game UI side (toast,
// Achievements page, editor panel) is store_ui.cpp; the Luau library store_lua.cpp; Steam store_steam.cpp.
#include "store.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <set>
#include <filesystem>
#include <memory>

#include <SDL.h>

#include "app.h"
#include "net.h"
#include "savegame.h"
#include "ui.h"

namespace kosmos::net {
std::string localAddress();   // net_connect.cpp (net_internal.h): this machine on the home network
}

namespace kosmos::store {
namespace fs = std::filesystem;

void uiUnlocked(const Achievement& a);                       // store_ui.cpp: the toast
void uiProgress(const Achievement& a, double cur, double max);
void uiChanged();                                            // the Achievements page / title button follow
void registerStoreUi();

namespace {

// ---- the local backend: everything this computer can do by itself ---------------------------------------------------
class LocalBackend : public Backend {
 public:
  std::string dir;   // cloud folder
  const char* name() const override { return "local"; }
  bool cloudAvailable() override { return !dir.empty(); }
  bool cloudList(std::map<std::string, std::pair<i64, size_t>>& out) override {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return true;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      std::string rel = fs::relative(it->path(), dir, ec).generic_string();
      out[rel] = {fileMTime(it->path().string()), (size_t)it->file_size(ec)};
    }
    return true;
  }
  bool cloudRead(const std::string& n, std::string& data) override { return readFile(dir + "/" + n, data); }
  bool cloudWrite(const std::string& n, const std::string& data) override {
    std::string p = dir + "/" + n, tmp = p + ".part";
    if (!writeFile(tmp, data)) return false;
    std::error_code ec;
    fs::rename(tmp, p, ec);
    return !ec;
  }
  bool cloudRemove(const std::string& n) override {
    std::error_code ec;
    fs::remove(dir + "/" + n, ec);
    fs::path parent = fs::path(dir + "/" + n).parent_path();   // empty slot folders go too
    while (!ec && parent.string().size() > dir.size() && fs::is_empty(parent, ec)) {
      fs::remove(parent, ec);
      parent = parent.parent_path();
    }
    return true;
  }
};

struct BoardDef { bool ascending = false; std::string display = "number"; };

struct State {
  std::vector<Achievement> ach;
  std::map<std::string, Stat> stats;
  std::vector<std::string> statOrder;
  std::map<std::string, BoardDef> boards;
  json data = json::object();   // local.json
  bool dirty = false;
  double saveAt = 0;
  i64 defsMTime = -1;
  double defsCheck = 0;
  LocalBackend local;
  std::unique_ptr<Backend> platform;   // steam (or nothing)
  std::string platformWhy;
  std::map<std::string, std::string> pres;
  JoinFn join;
  int joinModule = 0;
  bool wasBusy = false;
  double nextCloud = 0, nextPresence = 0, nextIcons = 0;
  std::string connectShown;
  bool started = false;
};
State& St() {
  static State s;
  return s;
}
Backend& B() { return St().platform ? *St().platform : (Backend&)St().local; }

std::string stateFile() { return paths::userFile("store/" + paths::projectName() + "/local.json"); }

void markDirty() {
  if (!St().dirty) St().saveAt = nowSeconds() + 1.0;
  St().dirty = true;
}
void flush() {
  if (!St().dirty) return;
  St().dirty = false;
  json& d = St().data;
  json ach = json::object(), st = json::object();
  for (auto& a : St().ach)
    if (a.unlocked || a.progress > 0) ach[a.id] = {{"unlocked", a.unlocked}, {"at", a.unlockedAt}, {"progress", a.progress}};
  json old = d.value("achievements", json::object());
  for (auto& [k, v] : old.items())   // keep ones the definitions dropped for now
    if (!ach.contains(k)) ach[k] = v;
  for (auto& [n, s] : St().stats) st[n] = s.value;
  d["achievements"] = ach;
  d["stats"] = st;
  if (!saveJson(stateFile(), d)) KERR("store: could not write %s", stateFile().c_str());
}

std::string trText(const std::string& s) { return !s.empty() && s[0] == '#' ? ui::tr(s.substr(1)) : s; }
std::string absPath(const std::string& rel) {
  if (rel.empty() || isAbsPath(rel)) return rel;   // (platform)
  std::string p = paths::projectFile(rel);
  return fileExists(p) ? p : paths::root() + "/" + rel;
}

Achievement* find(const std::string& id) {
  for (auto& a : St().ach)
    if (a.id == id || a.platformId == id) return &a;
  return nullptr;
}

void loadDefs() {
  State& s = St();
  json defs = json::object();
  std::string file = paths::project().empty() ? "" : paths::projectFile("data/achievements.json");
  s.defsMTime = file.empty() ? 0 : fileMTime(file);
  if (!file.empty() && fileExists(file) && !loadJson(file, defs)) KERR("store: %s is not valid JSON", file.c_str());
  json saved = s.data.value("achievements", json::object()), savedStats = s.data.value("stats", json::object());
  s.ach.clear();
  s.statOrder.clear();
  std::map<std::string, Stat> stats;
  for (auto& d : defs.value("stats", json::array())) {
    Stat st;
    st.name = d.value("name", "");
    if (st.name.empty()) continue;
    st.platformId = d.value("steam", st.name);
    st.isFloat = d.value("type", "int") == "float";
    st.value = savedStats.value(st.name, d.value("default", 0.0));
    stats[st.name] = st;
    s.statOrder.push_back(st.name);
  }
  for (auto& [n, v] : savedStats.items())   // stats a game made up as it went (setStat on an undefined name)
    if (!stats.count(n) && v.is_number()) stats[n] = Stat{n, n, !v.is_number_integer(), v.get<double>()};
  s.stats = std::move(stats);
  for (auto& d : defs.value("achievements", json::array())) {
    Achievement a;
    a.id = d.value("id", "");
    if (a.id.empty()) continue;
    a.name = trText(d.value("name", a.id));
    a.description = trText(d.value("description", ""));
    a.icon = absPath(d.value("icon", ""));
    if (!a.icon.empty() && !fileExists(a.icon)) {
      KWARN("store: achievement '%s': no icon file %s", a.id.c_str(), a.icon.c_str());
      a.icon.clear();
    }
    a.hidden = d.value("hidden", false);
    a.stat = d.value("stat", "");
    a.goal = d.value("goal", 0.0);
    a.platformId = d.value("steam", a.id);
    json sv = saved.value(a.id, json::object());
    a.unlocked = sv.value("unlocked", false);
    a.unlockedAt = sv.value("at", (i64)0);
    a.progress = sv.value("progress", 0.0);
    if (!a.stat.empty() && s.stats.count(a.stat)) a.progress = s.stats[a.stat].value;
    s.ach.push_back(a);
  }
  s.boards.clear();
  for (auto& d : defs.value("leaderboards", json::array())) {
    BoardDef b;
    b.ascending = d.value("sort", "descending") == "ascending";
    b.display = d.value("display", "number");
    s.boards[d.value("name", "")] = b;
  }
  KLOG("store: %d achievements, %d stats, %d leaderboards (%s)", (int)s.ach.size(), (int)s.stats.size(), (int)s.boards.size(),
       file.empty() || !fileExists(file) ? "no data/achievements.json" : "data/achievements.json");
  uiChanged();
}

void doUnlock(Achievement& a, bool notify) {
  a.unlocked = true;
  a.unlockedAt = (i64)time(nullptr);
  if (a.goal > 0) a.progress = std::max(a.progress, a.goal);
  if (a.icon.find("/store/") != std::string::npos) a.icon.clear();   // a platform icon: the unlocked one is fetched
  markDirty();
  B().unlocked(a);
  B().commit();
  KLOG("store: achievement unlocked: %s (%s)", a.id.c_str(), a.name.c_str());
  if (notify) uiUnlocked(a);
  uiChanged();
}

// leaderboards of this computer: [{user, score, at}] per board, best per name
Scores localScores(const std::string& board, Range r, int count) {
  Scores out;
  out.ok = true;
  out.board = board;
  bool asc = St().boards.count(board) && St().boards[board].ascending;
  json list = St().data.value("boards", json::object()).value(board, json::array());
  std::vector<ScoreEntry> all;
  std::string me = userName();
  for (auto& e : list) all.push_back({0, e.value("score", (i64)0), e.value("user", ""), e.value("user", ""), e.value("user", "") == me});
  std::stable_sort(all.begin(), all.end(), [asc](auto& a, auto& b) { return asc ? a.score < b.score : a.score > b.score; });
  for (size_t i = 0; i < all.size(); i++) all[i].rank = (int)i + 1;
  count = std::max(1, count);
  size_t from = 0;
  if (r == Range::AroundMe)
    for (size_t i = 0; i < all.size(); i++)
      if (all[i].me) from = i > (size_t)count / 2 ? i - count / 2 : 0;
  for (size_t i = from; i < all.size() && (int)out.entries.size() < count; i++) out.entries.push_back(all[i]);
  return out;
}
void localSubmit(const std::string& board, i64 score) {
  bool asc = St().boards.count(board) && St().boards[board].ascending;
  json& boards = St().data["boards"];
  if (!boards.is_object()) boards = json::object();
  json& list = boards[board];
  if (!list.is_array()) list = json::array();
  std::string me = userName();
  for (auto& e : list)
    if (e.value("user", "") == me) {
      i64 old = e.value("score", (i64)0);
      if (asc ? score < old : score > old) e["score"] = score, e["at"] = (i64)time(nullptr);
      markDirty();
      return;
    }
  list.push_back({{"user", me}, {"score", score}, {"at", (i64)time(nullptr)}});
  markDirty();
}

// ---- cloud saves ------------------------------------------------------------------------------------------------------
Backend* cloudBackend() {
  if (St().platform && St().platform->cloudAvailable()) return St().platform.get();
  return St().local.cloudAvailable() ? &St().local : nullptr;
}
std::map<std::string, std::string> slotFiles(const std::string& slot) {   // rel path -> absolute
  std::map<std::string, std::string> out;
  std::error_code ec;
  std::string d = saves::slotDir(slot);
  for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string rel = fs::relative(it->path(), d, ec).generic_string();
    if (rel.ends_with(".bak") || rel.ends_with(".tmp") || rel.ends_with(".part")) continue;
    out[rel] = it->path().string();
  }
  return out;
}
#ifdef KOSMOS_STEAMWORKS
const bool kSteamBuilt = true;
#else
const bool kSteamBuilt = false;
#endif
const size_t kCloudFileMax = 100u << 20;   // Steam's per-file limit; bigger files stay on this computer

}  // namespace

bool boardAscending(const std::string& board) {   // (store_steam.cpp: how a new platform board sorts)
  auto it = St().boards.find(board);
  return it != St().boards.end() && it->second.ascending;
}

// ---- API ------------------------------------------------------------------------------------------------------------
bool unlock(const std::string& id) {
  Achievement* a = find(id);
  if (!a) {
    KWARN("store: no achievement '%s' in data/achievements.json", id.c_str());
    return false;
  }
  if (!a->unlocked) doUnlock(*a, true);
  return true;
}
bool lock(const std::string& id) {
  Achievement* a = find(id);
  if (!a) return false;
  a->unlocked = false;
  a->unlockedAt = 0;
  a->progress = a->stat.empty() ? 0 : stat(a->stat);
  if (a->icon.find("/store/") != std::string::npos) a->icon.clear();
  markDirty();
  B().locked(*a);
  B().commit();
  uiChanged();
  return true;
}
void progress(const std::string& id, double cur, double max) {
  Achievement* a = find(id);
  if (!a || a->unlocked) return;
  if (max <= 0) max = a->goal;
  a->progress = cur;
  markDirty();
  if (max > 0 && cur >= max) {
    doUnlock(*a, true);
    return;
  }
  B().progress(*a, cur, max);
  uiProgress(*a, cur, max);
  uiChanged();
}
bool isUnlocked(const std::string& id) {
  Achievement* a = find(id);
  return a && a->unlocked;
}
std::vector<Achievement> achievements() { return St().ach; }
void resetAll() {
  for (auto& a : St().ach)
    if (a.unlocked) lock(a.id);
  for (auto& [n, s] : St().stats) {
    s.value = 0;
    B().stat(s);
  }
  for (auto& a : St().ach) a.progress = 0;
  St().data["boards"] = json::object();
  B().commit();
  markDirty();
  uiChanged();
}

double stat(const std::string& name) {
  auto it = St().stats.find(name);
  return it == St().stats.end() ? 0 : it->second.value;
}
void setStat(const std::string& name, double value) {
  auto [it, isNew] = St().stats.try_emplace(name, Stat{name, name, false, 0});
  Stat& s = it->second;
  if (isNew) s.isFloat = value != std::floor(value);
  if (!s.isFloat) value = std::floor(value);
  if (!isNew && s.value == value) return;
  s.value = value;
  markDirty();
  B().stat(s);
  bool changed = false;
  for (auto& a : St().ach)
    if (a.stat == name && !a.unlocked) {
      a.progress = value;
      changed = true;
      if (a.goal > 0 && value >= a.goal) doUnlock(a, true);
    }
  B().commit();
  if (changed) uiChanged();
}
void addStat(const std::string& name, double delta) { setStat(name, stat(name) + delta); }
std::vector<Stat> stats() {
  std::vector<Stat> out;
  for (auto& n : St().statOrder)
    if (St().stats.count(n)) out.push_back(St().stats[n]);
  for (auto& [n, s] : St().stats)
    if (std::find(St().statOrder.begin(), St().statOrder.end(), n) == St().statOrder.end()) out.push_back(s);
  return out;
}

void submitScore(const std::string& board, i64 score, ScoresFn fn) {
  localSubmit(board, score);
  if (St().platform && St().platform->submitScore(board, score, true, fn)) return;
  if (fn) fn(localScores(board, Range::AroundMe, 10));
}
void fetchScores(const std::string& board, Range r, int count, ScoresFn fn) {
  if (!fn) return;
  if (St().platform && St().platform->fetchScores(board, r, count, fn)) return;
  fn(localScores(board, r, count));
}

bool cloudEnabled() { return St().data.value("cloud", json::object()).value("on", false) && cloudBackend(); }
void setCloud(bool on) {
  St().data["cloud"]["on"] = on;
  markDirty();
  if (on) St().nextCloud = 0;
}

json cloudSync() {
  Backend* cb = cloudBackend();
  if (!cb) return {{"error", "no cloud here (store.cloud dir <folder>, or a platform with cloud saves)"}};
  if (saves::busy()) return {{"error", "a save is being written; try again in a moment"}};
  if (paths::project().empty()) return {{"error", "no project"}};
  int up = 0, down = 0, removed = 0, skipped = 0;
  std::map<std::string, std::pair<i64, size_t>> remote;
  if (!cb->cloudList(remote)) return {{"error", "the cloud did not answer"}};
  std::map<std::string, std::vector<std::string>> rSlots;   // slot -> files (rel)
  for (auto& [n, v] : remote)
    if (n.rfind("saves/", 0) == 0) {
      size_t a = n.find('/', 6);
      if (a != std::string::npos) rSlots[n.substr(6, a - 6)].push_back(n.substr(a + 1));
    }
  std::map<std::string, i64> lTime, rTime;
  for (auto& s : saves::list()) lTime[s.slot] = s.unixTime;
  for (auto& [slot, files] : rSlots) {
    std::string m;
    json meta;
    if (cb->cloudRead("saves/" + slot + "/meta.json", m)) try {
        meta = json::parse(m);
      } catch (...) {}
    rTime[slot] = meta.is_object() ? meta.value("unixTime", (i64)0) : 0;
  }
  json& synced = St().data["cloud"]["synced"];
  if (!synced.is_object()) synced = json::object();
  auto upload = [&](const std::string& slot) {
    auto files = slotFiles(slot);
    for (auto& f : rSlots[slot])
      if (!files.count(f)) cb->cloudRemove("saves/" + slot + "/" + f);
    std::string metaData;
    for (auto& [rel, abs] : files) {
      std::string d;
      if (!readFile(abs, d)) continue;
      if (d.size() > kCloudFileMax) {
        KWARN("store: cloud: %s/%s is %.0f MB, over the %d MB a cloud file may be: kept on this computer only", slot.c_str(), rel.c_str(),
              d.size() / 1048576.0, (int)(kCloudFileMax >> 20));
        skipped++;
        continue;
      }
      if (rel == "meta.json") metaData = std::move(d);   // last: a half-done upload still looks older than this computer's
      else cb->cloudWrite("saves/" + slot + "/" + rel, d);
    }
    if (!metaData.empty()) cb->cloudWrite("saves/" + slot + "/meta.json", metaData);
    up++;
  };
  auto download = [&](const std::string& slot) {
    std::string dir = saves::slotDir(slot), tmp = dir + ".cloud-part";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    for (auto& f : rSlots[slot]) {
      std::string d;
      if (!cb->cloudRead("saves/" + slot + "/" + f, d) || !writeFile(tmp + "/" + f, d)) {
        KERR("store: cloud: could not fetch %s/%s", slot.c_str(), f.c_str());
        fs::remove_all(tmp, ec);
        skipped++;
        return;
      }
    }
    fs::remove_all(dir, ec);
    fs::rename(tmp, dir, ec);
    down++;
  };
  std::set<std::string> all;
  for (auto& [k, v] : lTime) all.insert(k);
  for (auto& [k, v] : rTime) all.insert(k);
  for (auto& slot : all) {
    bool hasL = lTime.count(slot), hasR = rTime.count(slot);
    i64 L = hasL ? lTime[slot] : -1, R = hasR ? rTime[slot] : -1, S = synced.value(slot, (i64)-1);
    if (hasL && hasR) {
      if (L > R) upload(slot);
      else if (R > L) download(slot);
      synced[slot] = std::max(L, R);
    } else if (hasL) {
      if (S >= 0 && S == L) {   // it was in the cloud and went: deleted on another computer
        saves::remove(slot);
        synced.erase(slot);
        removed++;
      } else upload(slot), synced[slot] = L;
    } else {
      if (S >= 0 && S == R) {   // deleted here since the last sync
        for (auto& f : rSlots[slot]) cb->cloudRemove("saves/" + slot + "/" + f);
        synced.erase(slot);
        removed++;
      } else download(slot), synced[slot] = R;
    }
  }
  markDirty();
  json r = {{"up", up}, {"down", down}, {"removed", removed}, {"skipped", skipped}, {"backend", cb->name()}};
  if (up || down || removed) KLOG("store: cloud sync (%s): %d up, %d down, %d removed", cb->name(), up, down, removed);
  return r;
}

void setPresence(const std::string& key, const std::string& value) {
  if (value.empty()) St().pres.erase(key);
  else St().pres[key] = value;
  B().presence(key, value);
}
void clearPresence() {
  St().pres.clear();
  St().connectShown.clear();
  B().clearPresence();
}
std::map<std::string, std::string> presence() { return St().pres; }
std::string userName() {
  std::string n = St().platform ? St().platform->userName() : "";
  return n.empty() ? settings().value("playerName", std::string("Player")) : n;
}
std::vector<Friend> friends() {
  std::vector<Friend> out;
  B().friends(out);
  return out;
}
std::string connectString() {
  if (net::role() != NetRole::Host) return "";
  json st = net::status();
  std::string addr = engine().project.value("store", json::object()).value("address", std::string());
  if (addr.empty()) addr = St().data.value("address", std::string());
  if (addr.empty()) addr = net::localAddress();
  if (addr.empty()) addr = "127.0.0.1";
  return "--join " + addr + ":" + std::to_string(st.value("port", (int)NET_DEFAULT_PORT));
}
bool invite(const std::string& friendId) {
  std::string c = connectString();
  if (c.empty()) {
    KWARN("store: invite: host a game first (net.host or the Multiplayer screen)");
    return false;
  }
  if (friendId.empty()) {
    if (B().inviteDialog()) return true;
    SDL_SetClipboardText(c.substr(7).c_str());   // local: the address on the clipboard, to send any way you like
    ui::notify(ui::tr("store.invite_copied", json{{"addr", c.substr(7)}}), 4, 0);
    return true;
  }
  return B().invite(friendId, c);
}
void lobbies(LobbiesFn fn) {
  if (St().platform && St().platform->lobbies(fn)) return;
  std::vector<Lobby> out;   // local: the games heard on the LAN
  for (auto& g : net::lanGames()) {
    Lobby l;
    l.id = g.address + ":" + std::to_string(g.port);
    l.name = g.name;
    l.owner = g.host;
    l.connect = "--join " + l.id;
    l.members = g.players;
    l.max = g.maxPlayers;
    l.locked = g.password;
    out.push_back(l);
  }
  if (fn) fn(true, out, "");
}
void createLobby(int max, bool isPublic, LobbyFn fn) {
  if (net::role() == NetRole::Client) {
    if (fn) fn(false, {}, "in someone else's game");
    return;
  }
  if (net::role() == NetRole::Off) {   // a lobby is a hosted game everyone can find (local: on the LAN)
    HostOptions o;
    o.maxPlayers = std::max(2, max);
    o.lan = isPublic;
    o.upnp = false;
    if (!net::host(o)) {
      if (fn) fn(false, {}, net::status().value("lastError", std::string("could not host")));
      return;
    }
  }
  if (St().platform && St().platform->createLobby(max, isPublic, fn)) return;
  Lobby l;
  l.connect = connectString();
  l.id = l.connect.size() > 7 ? l.connect.substr(7) : "";
  l.name = engine().project.value("name", paths::projectName());
  l.owner = userName();
  l.members = (int)net::players().size();
  l.max = max;
  if (fn) fn(true, l, "");
}
void joinLobby(const std::string& id, LobbyFn fn) {
  if (St().platform && St().platform->joinLobby(id, fn)) return;
  Lobby l;
  l.id = id;
  l.connect = "--join " + id;
  requestJoin(l.connect);
  if (fn) fn(net::role() == NetRole::Client, l, net::role() == NetRole::Client ? "" : net::status().value("lastError", std::string("could not join")));
}
void onJoinRequest(JoinFn fn) {
  St().join = std::move(fn);
  St().joinModule = currentModule();
}
void requestJoin(const std::string& connect) {
  std::string addr = connect;
  size_t j = addr.find("--join");
  if (j != std::string::npos) addr = addr.substr(j + 6);
  else if (addr.rfind("+connect", 0) == 0) addr = addr.substr(8);
  addr.erase(0, addr.find_first_not_of(" \t"));
  addr.erase(addr.find_last_not_of(" \t\r\n") + 1);
  KLOG("store: join request: '%s'", connect.c_str());
  if (St().join) {
    St().join(connect);
    return;
  }
  if (addr.empty()) return;
  if (net::role() != NetRole::Off) net::leave("joining a friend");
  JoinOptions o;
  o.address = addr;
  ui::notify(ui::tr("store.joining", json{{"addr", addr}}), 3, -1);
  net::join(o);
}
std::string backendName() { return B().name(); }
void dropModuleCallbacks() {
  if (St().joinModule) St().join = nullptr, St().joinModule = 0;
}

// ---- frame, start, commands ---------------------------------------------------------------------------------------
static void frame() {
  State& s = St();
  double now = nowSeconds();
  if (s.platform) s.platform->frame();
  if (now > s.defsCheck) {   // definitions hot-reload
    s.defsCheck = now + 1.0;
    std::string f = paths::project().empty() ? "" : paths::projectFile("data/achievements.json");
    if (!f.empty() && fileMTime(f) != s.defsMTime) {
      flush();
      loadDefs();
    }
  }
  if (s.dirty && now > s.saveAt) flush();
  if (s.platform && now > s.nextIcons) {   // icons the platform has and the definitions don't (they download in a while)
    s.nextIcons = now + 5;
    bool changed = false;
    for (auto& a : s.ach)
      if (a.icon.empty()) {
        std::string p = s.platform->achievementIcon(a);
        if (!p.empty() && p != a.icon) a.icon = p, changed = true;
      }
    if (changed) uiChanged();
  }
  if (now > s.nextPresence) {   // while hosting, friends see how to join
    s.nextPresence = now + 1.0;
    std::string c = connectString();
    if (c != s.connectShown) {
      s.connectShown = c;
      setPresence("connect", c);
    }
  }
  bool busy = saves::busy();
  if (cloudEnabled() && !busy && (s.wasBusy || now > s.nextCloud)) {   // after each save, and every minute
    s.nextCloud = now + 60;
    cloudSync();
  }
  s.wasBusy = busy;
}

static json achJson(const Achievement& a) {
  return {{"id", a.id}, {"name", a.name}, {"description", a.description}, {"icon", a.icon}, {"hidden", a.hidden}, {"unlocked", a.unlocked},
          {"unlockedAt", a.unlockedAt}, {"progress", a.progress}, {"goal", a.goal}, {"stat", a.stat}};
}
static json scoresJson(const Scores& s) {
  json e = json::array();
  for (auto& x : s.entries) e.push_back({{"rank", x.rank}, {"score", x.score}, {"user", x.user}, {"me", x.me}});
  return {{"ok", s.ok}, {"board", s.board}, {"entries", e}, {"error", s.error}};
}

static void registerCommands() {
  registerCommand("store.info", "store backend, account, counts, cloud and presence", [](auto&) {
    int n = 0;
    for (auto& a : St().ach) n += a.unlocked;
    Backend* cb = cloudBackend();
    return json{{"backend", backendName()},       {"user", userName()},
                {"achievements", St().ach.size()}, {"unlocked", n},
                {"stats", St().stats.size()},       {"cloud", {{"on", cloudEnabled()}, {"where", cb ? cb->name() : "none"}, {"dir", St().local.dir}}},
                {"presence", presence()},           {"connect", connectString()},
                {"platformProblem", St().platformWhy}, {"steamBuilt", kSteamBuilt}};
  });
  registerCommand("store.list", "achievements and stats", [](auto&) {
    json a = json::array(), s = json::object();
    for (auto& x : St().ach) a.push_back(achJson(x));
    for (auto& x : stats()) s[x.name] = x.value;
    return json{{"achievements", a}, {"stats", s}};
  });
  registerCommand("store.unlock", "store.unlock <id>: unlock an achievement (shows the toast)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.unlock <id>"}};
    return unlock(a[1]) ? json{{"unlocked", a[1]}, {"_deferFrames", 2}} : json{{"error", "no achievement '" + a[1] + "' (store.list)"}};
  });
  registerCommand("store.lock", "store.lock <id>: take an achievement back (testing)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.lock <id>"}};
    return lock(a[1]) ? json{{"locked", a[1]}} : json{{"error", "no achievement '" + a[1] + "'"}};
  });
  registerCommand("store.progress", "store.progress <id> <cur> [max]: achievement progress (unlocks at max)", [](auto& a) {
    if (a.size() < 3) return json{{"error", "store.progress <id> <cur> [max]"}};
    progress(a[1], atof(a[2].c_str()), a.size() > 3 ? atof(a[3].c_str()) : 0);
    return json{{"id", a[1]}, {"unlocked", isUnlocked(a[1])}, {"_deferFrames", 2}};
  });
  registerCommand("store.reset", "every achievement, stat and local leaderboard back to the start (testing)", [](auto&) {
    resetAll();
    return json{{"reset", true}};
  });
  registerCommand("store.stat", "store.stat <name> [value | +delta]: read or set a stat", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.stat <name> [value|+delta]"}};
    if (a.size() > 2) {
      if (a[2][0] == '+') addStat(a[1], atof(a[2].c_str() + 1));
      else setStat(a[1], atof(a[2].c_str()));
    }
    return json{{"name", a[1]}, {"value", stat(a[1])}, {"_deferFrames", 2}};
  });
  registerCommand("store.submit", "store.submit <board> <score>: post a score (keeps the best)", [](auto& a) {
    if (a.size() < 3) return json{{"error", "store.submit <board> <score>"}};
    submitScore(a[1], std::stoll(a[2]));
    return scoresJson(localScores(a[1], Range::AroundMe, 10));
  });
  registerCommand("store.scores", "store.scores <board> [global|around|friends] [count]: a leaderboard (local: this computer)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.scores <board> [global|around|friends] [count]"}};
    Range r = a.size() > 2 && a[2] == "around" ? Range::AroundMe : a.size() > 2 && a[2] == "friends" ? Range::Friends : Range::Global;
    if (St().platform) {   // asynchronous on a platform: the answer goes to the log
      fetchScores(a[1], r, a.size() > 3 ? std::stoi(a[3]) : 10, [](const Scores& s) { KLOG("store.scores: %s", scoresJson(s).dump().c_str()); });
      return json{{"pending", true}, {"note", "the answer goes to the log"}};
    }
    return scoresJson(localScores(a[1], r, a.size() > 3 ? std::stoi(a[3]) : 10));
  });
  registerCommand("store.presence", "store.presence [<key> <value>]: rich presence (empty value removes; none lists)", [](auto& a) {
    if (a.size() > 2) setPresence(a[1], a[2]);
    else if (a.size() == 2) setPresence(a[1], "");
    return json{{"presence", presence()}};
  });
  registerCommand("store.friends", "friends on the platform (local: none)", [](auto&) {
    json f = json::array();
    for (auto& x : friends()) f.push_back({{"id", x.id}, {"name", x.name}, {"online", x.online}, {"playing", x.playing}});
    return json{{"friends", f}, {"backend", backendName()}};
  });
  registerCommand("store.invite", "store.invite [friend id]: invite to the game you host (none: the platform's window; local: address to clipboard)", [](auto& a) {
    bool ok = invite(a.size() > 1 ? a[1] : "");
    return ok ? json{{"invited", a.size() > 1 ? a[1] : "dialog"}, {"connect", connectString()}} : json{{"error", "host a game first"}};
  });
  registerCommand("store.lobbies", "lobbies you can join (local: games on the LAN)", [](auto&) {
    json out = json::array();
    bool sync = !St().platform;
    lobbies([&out, sync](bool ok, const std::vector<Lobby>& ls, const std::string&) {
      json o = json::array();
      for (auto& l : ls) o.push_back({{"id", l.id}, {"name", l.name}, {"owner", l.owner}, {"members", l.members}, {"max", l.max}, {"locked", l.locked}});
      if (sync) out = o;
      else KLOG("store.lobbies: %s", o.dump().c_str());
    });
    return sync ? json{{"lobbies", out}} : json{{"pending", true}};
  });
  registerCommand("store.lobby", "store.lobby create [max] [private] | join <id> | leave", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.lobby create [max] [private] | join <id> | leave"}};
    json r;
    if (a[1] == "create") {
      createLobby(a.size() > 2 ? std::stoi(a[2]) : 8, !(a.size() > 3 && a[3] == "private"), [&r](bool ok, const Lobby& l, const std::string& e) {
        r = ok ? json{{"lobby", l.id}, {"connect", l.connect}} : json{{"error", e}};
      });
    } else if (a[1] == "join" && a.size() > 2) {
      joinLobby(a[2], [&r](bool ok, const Lobby& l, const std::string& e) { r = ok ? json{{"joining", l.id}} : json{{"error", e}}; });
    } else if (a[1] == "leave") {
      B().leaveLobby();
      r = {{"left", true}};
    }
    return r.is_null() ? json{{"pending", true}} : r;
  });
  registerCommand("store.join", "store.join <connect string>: what a platform join request does (\"--join host:port\")", [](auto& a) {
    if (a.size() < 2) return json{{"error", "store.join <connect>"}};
    std::string c;
    for (size_t i = 1; i < a.size(); i++) c += (i > 1 ? " " : "") + a[i];
    requestJoin(c);
    return json{{"join", c}, {"_deferFrames", 2}};
  });
  registerCommand("store.cloud", "store.cloud [on|off|sync|status|dir <folder>]: cloud saves (local: a folder; steam: Steam Cloud)", [](auto& a) {
    std::string op = a.size() > 1 ? a[1] : "status";
    if (op == "on" || op == "off") setCloud(op == "on");
    else if (op == "dir" && a.size() > 2) {
      St().local.dir = a[2];
      St().data["cloud"]["dir"] = a[2];
      markDirty();
    } else if (op == "sync") return cloudSync();
    Backend* cb = cloudBackend();
    return json{{"on", cloudEnabled()}, {"where", cb ? cb->name() : "none"}, {"dir", St().local.dir}, {"synced", St().data["cloud"].value("synced", json::object())}};
  });
}

void registerStore() {
  Engine& en = engine();
  State& s = St();
  if (!paths::project().empty()) loadJson(stateFile(), s.data);
  if (!s.data.is_object()) s.data = json::object();
  json cfg = en.project.value("store", json::object());
  s.local.dir = s.data.value("cloud", json::object()).value("dir", std::string());
  if (s.local.dir.empty()) s.local.dir = paths::userFile("cloud/" + paths::projectName());
  if (cfg.value("cloud", false) && !s.data.value("cloud", json::object()).contains("on")) s.data["cloud"]["on"] = true;   // the game's default
  loadDefs();
  std::string want = cfg.value("backend", std::string("local"));
  for (size_t i = 1; i + 1 < en.args.size(); i++)
    if (en.args[i] == "--store") want = en.args[i + 1];
  if (want == "steam" && !en.server) {
    Backend* b = steamBackend();
    if (!b) s.platformWhy = "this build has no Steamworks SDK (cmake -DKOSMOS_STEAMWORKS_SDK=<sdk folder>)";
    else if (b->start(s.platformWhy)) {
      s.platform.reset(b);
      std::map<std::string, bool> theirs;
      b->pull(theirs);
      for (auto& a : s.ach) {   // an unlock on either side counts on both
        auto it = theirs.find(a.platformId);
        if (it != theirs.end() && it->second && !a.unlocked) doUnlock(a, false);
        else if (a.unlocked && (it == theirs.end() || !it->second)) b->unlocked(a);
      }
      for (auto& [n, st] : s.stats) b->stat(st);
      b->commit();
    } else delete b;
    if (!s.platform) KWARN("store: Steam is not available (%s): using the local store", s.platformWhy.c_str());
  }
  KLOG("store: backend %s", backendName().c_str());
  registerCommands();
  registerStoreUi();
  en.addUpdateHook([](double) { frame(); });
  en.addShutdownHook([] {
    if (cloudEnabled()) cloudSync();
    flush();
    if (St().platform) {
      St().platform->stop();
      St().platform.reset();
    }
  });
  s.started = true;
}

}  // namespace kosmos::store
