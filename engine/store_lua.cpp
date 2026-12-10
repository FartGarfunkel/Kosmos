// store_lua.cpp (parity2): the Luau `store` library (store.h).
//   store.unlock(id) -> bool, store.lock(id), store.progress(id, cur[, max]), store.unlocked(id) -> bool,
//   store.achievements() -> {{id, name, description, icon, hidden, unlocked, unlockedAt, progress, goal}},
//   store.stat(name) -> number, store.setStat(name, v), store.addStat(name, d), store.stats() -> {name = value},
//   store.submitScore(board, score[, fn]), store.scores(board[, {range = "global"|"around"|"friends", count = 10}], fn)
//     fn(res): res = {ok, board, error, entries = {{rank, score, user, me}}},
//   store.presence(key, value) ("" removes), store.user() -> name, store.friends() -> {{id, name, online, playing}},
//   store.invite([friendId]) -> bool, store.connect() -> "--join host:port" or "",
//   store.lobbies(fn) fn(ok, {{id, name, owner, members, max, locked}}, err),
//   store.createLobby({max = 8, public = true}[, fn]) fn(ok, lobby, err), store.joinLobby(id[, fn]),
//   store.backend() -> "local" | "steam", store.cloudSync() -> {up, down, removed, skipped, error}
// Callbacks run as their script (budget, errors) and are skipped once the script's instance is gone.
#include "script_internal.h"
#include "store.h"

namespace kosmos::lua {
namespace {

struct Held {
  lua_State* L = nullptr;
  int ref = LUA_NOREF;
  u32 owner = 0;
  ScriptFile* file = nullptr;
  ~Held() {
    if (ref != LUA_NOREF && vm().L == L) lua_unref(L, ref);
  }
};
std::shared_ptr<Held> hold(lua_State* L, int idx) {
  if (!lua_isfunction(L, idx)) return nullptr;
  auto h = std::make_shared<Held>();
  h->L = vm().L;
  h->ref = lua_ref(L, idx);
  h->owner = vm().current;
  h->file = vm().currentFile;
  return h;
}
bool push(const Held& h) {
  VM& V = vm();
  if (V.L != h.L || (h.owner && !instanceOf(h.owner)) || (h.file && h.file->disabled)) return false;
  lua_getref(V.L, h.ref);
  return true;
}

void pushScores(lua_State* L, const store::Scores& s) {
  lua_createtable(L, 0, 4);
  lua_pushboolean(L, s.ok);
  lua_setfield(L, -2, "ok");
  lua_pushstring(L, s.board.c_str());
  lua_setfield(L, -2, "board");
  lua_pushstring(L, s.error.c_str());
  lua_setfield(L, -2, "error");
  lua_createtable(L, (int)s.entries.size(), 0);
  for (size_t i = 0; i < s.entries.size(); i++) {
    auto& e = s.entries[i];
    lua_createtable(L, 0, 4);
    setNum(L, "rank", e.rank);
    setNum(L, "score", (double)e.score);
    lua_pushstring(L, e.user.c_str());
    lua_setfield(L, -2, "user");
    lua_pushboolean(L, e.me);
    lua_setfield(L, -2, "me");
    lua_rawseti(L, -2, (int)i + 1);
  }
  lua_setfield(L, -2, "entries");
}
store::ScoresFn scoresFn(lua_State* L, int idx) {
  auto h = hold(L, idx);
  if (!h) return {};
  return [h](const store::Scores& s) {
    if (!push(*h)) return;
    pushScores(vm().L, s);
    call(vm().L, 1, 0, h->file, h->owner, "store");
  };
}
json lobbyJson(const store::Lobby& l) {
  return {{"id", l.id}, {"name", l.name}, {"owner", l.owner}, {"members", l.members}, {"max", l.max}, {"locked", l.locked}, {"connect", l.connect}};
}
store::LobbyFn lobbyFn(lua_State* L, int idx) {
  auto h = hold(L, idx);
  if (!h) return {};
  return [h](bool ok, const store::Lobby& l, const std::string& err) {
    if (!push(*h)) return;
    lua_pushboolean(vm().L, ok);
    pushJson(vm().L, lobbyJson(l));
    lua_pushstring(vm().L, err.c_str());
    call(vm().L, 3, 0, h->file, h->owner, "store");
  };
}

int s_unlock(lua_State* L) {
  lua_pushboolean(L, store::unlock(luaL_checkstring(L, 1)));
  return 1;
}
int s_lock(lua_State* L) {
  lua_pushboolean(L, store::lock(luaL_checkstring(L, 1)));
  return 1;
}
int s_progress(lua_State* L) {
  store::progress(luaL_checkstring(L, 1), luaL_checknumber(L, 2), luaL_optnumber(L, 3, 0));
  return 0;
}
int s_unlocked(lua_State* L) {
  lua_pushboolean(L, store::isUnlocked(luaL_checkstring(L, 1)));
  return 1;
}
int s_achievements(lua_State* L) {
  json a = json::array();
  for (auto& x : store::achievements())
    a.push_back({{"id", x.id}, {"name", x.name}, {"description", x.description}, {"icon", x.icon}, {"hidden", x.hidden}, {"unlocked", x.unlocked},
                 {"unlockedAt", x.unlockedAt}, {"progress", x.progress}, {"goal", x.goal}});
  pushJson(L, a);
  return 1;
}
int s_stat(lua_State* L) {
  lua_pushnumber(L, store::stat(luaL_checkstring(L, 1)));
  return 1;
}
int s_setStat(lua_State* L) {
  store::setStat(luaL_checkstring(L, 1), luaL_checknumber(L, 2));
  return 0;
}
int s_addStat(lua_State* L) {
  store::addStat(luaL_checkstring(L, 1), luaL_optnumber(L, 2, 1));
  return 0;
}
int s_stats(lua_State* L) {
  json o = json::object();
  for (auto& s : store::stats()) o[s.name] = s.value;
  pushJson(L, o);
  return 1;
}
int s_submit(lua_State* L) {
  store::submitScore(luaL_checkstring(L, 1), (i64)luaL_checknumber(L, 2), scoresFn(L, 3));
  return 0;
}
int s_scores(lua_State* L) {
  std::string board = luaL_checkstring(L, 1);
  int fnAt = lua_isfunction(L, 2) ? 2 : 3;
  std::string range = lua_istable(L, 2) ? optStr(L, 2, "range", "global") : "global";
  int count = lua_istable(L, 2) ? (int)optField(L, 2, "count", 10) : 10;
  if (!lua_isfunction(L, fnAt)) luaL_error(L, "store.scores(board[, opts], fn): no function");
  store::Range r = range == "around" ? store::Range::AroundMe : range == "friends" ? store::Range::Friends : store::Range::Global;
  store::fetchScores(board, r, count, scoresFn(L, fnAt));
  return 0;
}
int s_presence(lua_State* L) {
  store::setPresence(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""));
  return 0;
}
int s_user(lua_State* L) {
  lua_pushstring(L, store::userName().c_str());
  return 1;
}
int s_friends(lua_State* L) {
  json a = json::array();
  for (auto& f : store::friends()) a.push_back({{"id", f.id}, {"name", f.name}, {"online", f.online}, {"playing", f.playing}});
  pushJson(L, a);
  return 1;
}
int s_invite(lua_State* L) {
  lua_pushboolean(L, store::invite(luaL_optstring(L, 1, "")));
  return 1;
}
int s_connect(lua_State* L) {
  lua_pushstring(L, store::connectString().c_str());
  return 1;
}
int s_lobbies(lua_State* L) {
  auto h = hold(L, 1);
  if (!h) luaL_error(L, "store.lobbies(fn): no function");
  store::lobbies([h](bool ok, const std::vector<store::Lobby>& ls, const std::string& err) {
    if (!push(*h)) return;
    json a = json::array();
    for (auto& l : ls) a.push_back(lobbyJson(l));
    lua_pushboolean(vm().L, ok);
    pushJson(vm().L, a);
    lua_pushstring(vm().L, err.c_str());
    call(vm().L, 3, 0, h->file, h->owner, "store");
  });
  return 0;
}
int s_createLobby(lua_State* L) {
  int max = lua_istable(L, 1) ? (int)optField(L, 1, "max", 8) : 8;
  bool pub = lua_istable(L, 1) ? optBool(L, 1, "public", true) : true;
  store::createLobby(max, pub, lobbyFn(L, lua_isfunction(L, 1) ? 1 : 2));
  return 0;
}
int s_joinLobby(lua_State* L) {
  store::joinLobby(luaL_checkstring(L, 1), lobbyFn(L, 2));
  return 0;
}
int s_backend(lua_State* L) {
  lua_pushstring(L, store::backendName().c_str());
  return 1;
}
int s_cloudSync(lua_State* L) {
  pushJson(L, store::cloudSync());
  return 1;
}
}  // namespace

void registerStoreLib(lua_State* L) {
  static const luaL_Reg lib[] = {{"unlock", s_unlock},       {"lock", s_lock},           {"progress", s_progress},     {"unlocked", s_unlocked},
                                 {"achievements", s_achievements}, {"stat", s_stat},     {"setStat", s_setStat},       {"addStat", s_addStat},
                                 {"stats", s_stats},         {"submitScore", s_submit},  {"scores", s_scores},         {"presence", s_presence},
                                 {"user", s_user},           {"friends", s_friends},     {"invite", s_invite},         {"connect", s_connect},
                                 {"lobbies", s_lobbies},     {"createLobby", s_createLobby}, {"joinLobby", s_joinLobby}, {"backend", s_backend},
                                 {"cloudSync", s_cloudSync}, {nullptr, nullptr}};
  luaL_register(L, "store", lib);
  lua_pop(L, 1);
}
}  // namespace kosmos::lua
