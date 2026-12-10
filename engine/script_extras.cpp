// script_extras.cpp (parity1): Luau libraries added by parity1: `tween` (tween.h), `cursor` (cursor.h), `http` (http.h).
//   tween.to(e, "Light.intensity", 5, 1.2, "outQuad"[, opts]) -> id     (value: number, vec3, quat or euler vec3, bool, string)
//   tween.from(e, prop, startValue, secs[, ease[, opts]]) -> id           (from that value to the current one)
//   tween.sequence({ {e, prop, value, secs[, ease], with=true?, relative=true?}, 0.5 (a wait), function() end, ... }[, opts]) -> id
//   tween.cancel(id | e[, prop]) -> count, tween.active(id), tween.pause(id[, on]), tween.ease(name, t), tween.count()
//   opts: delay, loops (-1 forever), pingPong, relative, exclusive (default true), from, onComplete(), onLoop(), onUpdate(p)
// Callbacks run as their script (budget, errors) and are skipped once the script's instance is gone.
#include "mods.h"
#include "script_internal.h"
#include "cursor.h"
#include "http.h"
#include "tween.h"

namespace kosmos::lua {
namespace {

struct LuaFn {
  lua_State* L = nullptr;   // the VM it belongs to (a reset VM makes it stale)
  int ref = LUA_NOREF;
  u32 owner = 0;
  ScriptFile* file = nullptr;
  ~LuaFn() {
    if (ref != LUA_NOREF && vm().L == L) lua_unref(L, ref);
  }
};
std::shared_ptr<LuaFn> holdFn(lua_State* L, int idx) {
  auto h = std::make_shared<LuaFn>();
  h->L = vm().L;
  h->ref = lua_ref(L, idx);
  h->owner = vm().current;
  h->file = vm().currentFile;
  return h;
}
bool pushHeld(const LuaFn& h) {
  VM& V = vm();
  if (V.L != h.L || (h.owner && !instanceOf(h.owner)) || (h.file && h.file->disabled)) return false;
  lua_getref(V.L, h.ref);
  return true;
}
std::function<void()> wrap0(lua_State* L, int idx) {
  auto h = holdFn(L, idx);
  return [h] {
    if (pushHeld(*h)) call(vm().L, 0, 0, h->file, h->owner, "tween");
  };
}
std::function<void(float)> wrap1(lua_State* L, int idx) {
  auto h = holdFn(L, idx);
  return [h](float p) {
    if (!pushHeld(*h)) return;
    lua_pushnumber(vm().L, p);
    call(vm().L, 1, 0, h->file, h->owner, "tween");
  };
}

tween::Value toValue(lua_State* L, int idx) {
  if (lua_isnumber(L, idx)) return tween::Value((double)lua_tonumber(L, idx));
  if (isQuat(L, idx)) return tween::Value(checkQuat(L, idx));
  dvec3 v;
  if (toVec(L, idx, v)) return tween::Value(v);
  tween::Value r;
  r.kind = tween::Value::Json;
  r.j = toJson(L, idx);
  return r;
}

// opts table at idx (or none)
tween::Options toOptions(lua_State* L, int idx) {
  tween::Options o;
  if (!lua_istable(L, idx)) return o;
  idx = lua_absindex(L, idx);
  o.delay = (float)optField(L, idx, "delay", 0);
  o.loops = (int)optField(L, idx, "loops", 0);
  o.pingPong = optBool(L, idx, "pingPong", optBool(L, idx, "yoyo", false));
  o.relative = optBool(L, idx, "relative", false);
  o.exclusive = optBool(L, idx, "exclusive", true);
  lua_getfield(L, idx, "from");
  if (!lua_isnil(L, -1)) o.from = toValue(L, -1);
  lua_pop(L, 1);
  lua_getfield(L, idx, "onComplete");
  if (lua_isfunction(L, -1)) o.onComplete = wrap0(L, -1);
  lua_pop(L, 1);
  lua_getfield(L, idx, "onLoop");
  if (lua_isfunction(L, -1)) o.onLoop = wrap0(L, -1);
  lua_pop(L, 1);
  lua_getfield(L, idx, "onUpdate");
  if (lua_isfunction(L, -1)) o.onUpdate = wrap1(L, -1);
  lua_pop(L, 1);
  return o;
}

void checkProp(lua_State* L, u32 id, const std::string& prop) {
  tween::Value cur;
  if (!tween::getProp(S(), id, prop, cur)) luaL_error(L, "tween: no property '%s' on entity %d", prop.c_str(), (int)id);
}

int l_to(lua_State* L) {
  Entity* e = checkEntity(L, 1);
  std::string prop = luaL_checkstring(L, 2);
  checkProp(L, e->id, prop);
  tween::Value v = toValue(L, 3);
  double secs = luaL_checknumber(L, 4);
  std::string ease = luaL_optstring(L, 5, "inOutQuad");
  tween::Options o = toOptions(L, 6);
  lua_pushinteger(L, (int)tween::to(e->id, prop, v, (float)secs, ease, std::move(o)));
  return 1;
}
int l_from(lua_State* L) {
  Entity* e = checkEntity(L, 1);
  std::string prop = luaL_checkstring(L, 2);
  checkProp(L, e->id, prop);
  tween::Value v = toValue(L, 3);
  double secs = luaL_checknumber(L, 4);
  std::string ease = luaL_optstring(L, 5, "inOutQuad");
  lua_pushinteger(L, (int)tween::from(e->id, prop, v, (float)secs, ease, toOptions(L, 6)));
  return 1;
}
int l_sequence(lua_State* L) {
  luaL_checktype(L, 1, LUA_TTABLE);
  std::vector<tween::Step> steps;
  int n = lua_objlen(L, 1);
  for (int i = 1; i <= n; i++) {
    lua_rawgeti(L, 1, i);
    int t = lua_gettop(L);
    if (lua_isnumber(L, t)) steps.push_back(tween::wait((float)lua_tonumber(L, t)));
    else if (lua_isfunction(L, t)) steps.push_back(tween::call(wrap0(L, t)));
    else if (lua_istable(L, t)) {
      lua_rawgeti(L, t, 1);
      u32 id = toEntityId(L, -1);
      lua_rawgeti(L, t, 2);
      std::string prop = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
      lua_rawgeti(L, t, 4);
      double secs = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : 0;
      lua_rawgeti(L, t, 5);
      std::string ease = lua_isstring(L, -1) ? lua_tostring(L, -1) : "inOutQuad";
      lua_pop(L, 4);
      if (!S().get(id)) luaL_error(L, "tween.sequence: step %d has no entity", i);
      checkProp(L, id, prop);
      lua_rawgeti(L, t, 3);
      tween::Step s = tween::step(id, prop, toValue(L, -1), (float)secs, ease, optBool(L, t, "with", false));
      lua_pop(L, 1);
      s.relative = optBool(L, t, "relative", false);
      lua_getfield(L, t, "from");
      if (!lua_isnil(L, -1)) s.from = toValue(L, -1);
      lua_pop(L, 1);
      steps.push_back(std::move(s));
    } else luaL_error(L, "tween.sequence: step %d is not a {entity, prop, value, seconds} table, a wait or a function", i);
    lua_settop(L, t - 1);
  }
  tween::Options o = toOptions(L, 2);
  o.exclusive = false;
  lua_pushinteger(L, (int)tween::sequence(std::move(steps), std::move(o)));
  return 1;
}
int l_cancel(lua_State* L) {
  if (lua_isnumber(L, 1)) {
    lua_pushinteger(L, tween::cancel((tween::Id)lua_tointeger(L, 1)) ? 1 : 0);
    return 1;
  }
  u32 id = toEntityId(L, 1);
  lua_pushinteger(L, id ? tween::cancelEntity(id, luaL_optstring(L, 2, "")) : 0);
  return 1;
}
int l_active(lua_State* L) {
  lua_pushboolean(L, tween::active((tween::Id)luaL_checkinteger(L, 1)));
  return 1;
}
int l_pause(lua_State* L) {
  tween::pause((tween::Id)luaL_checkinteger(L, 1), lua_isnoneornil(L, 2) ? true : lua_toboolean(L, 2));
  return 0;
}
int l_ease(lua_State* L) {
  lua_pushnumber(L, tween::ease(luaL_checkstring(L, 1), (float)luaL_checknumber(L, 2)));
  return 1;
}
int l_count(lua_State* L) {
  lua_pushinteger(L, tween::count());
  return 1;
}
}  // namespace

static int c_set(lua_State* L) {
  lua_pushboolean(L, cursor::set(luaL_optstring(L, 1, ""), ivec2((int)luaL_optinteger(L, 2, 0), (int)luaL_optinteger(L, 3, 0))));
  return 1;
}
static int c_define(lua_State* L) {
  lua_pushboolean(L, cursor::define(luaL_checkstring(L, 1), luaL_checkstring(L, 2), ivec2((int)luaL_optinteger(L, 3, 0), (int)luaL_optinteger(L, 4, 0))));
  return 1;
}

// ---- http -----------------------------------------------------------------------------------------------------------
static void pushResponse(lua_State* L, const http::Response& r) {
  lua_createtable(L, 0, 7);
  setNum(L, "status", r.status);
  setNum(L, "seconds", r.seconds);
  lua_pushboolean(L, r.ok());
  lua_setfield(L, -2, "ok");
  lua_pushlstring(L, r.body.data(), r.body.size());
  lua_setfield(L, -2, "body");
  lua_pushstring(L, r.error.c_str());
  lua_setfield(L, -2, "error");
  lua_createtable(L, 0, (int)r.headers.size());
  for (auto& [k, v] : r.headers) {
    std::string lk = k;
    for (auto& c : lk) c = (char)tolower(c);   // lower-case names: res.headers["content-type"]
    lua_pushstring(L, v.c_str());
    lua_setfield(L, -2, lk.c_str());
  }
  lua_setfield(L, -2, "headers");
  // res.json(): the body decoded (nil + error if it is not JSON)
  lua_pushlstring(L, r.body.data(), r.body.size());
  lua_pushcclosure(L, [](lua_State* L) -> int {
    size_t n = 0;
    const char* b = lua_tolstring(L, lua_upvalueindex(1), &n);
    try {
      pushJson(L, json::parse(std::string(b, n)));
      return 1;
    } catch (const std::exception& e) {
      lua_pushnil(L);
      lua_pushstring(L, e.what());
      return 2;
    }
  }, "json", 1);
  lua_setfield(L, -2, "json");
}
// the callback at idx (or none): runs as its script, skipped once that script's instance is gone
static http::Callback httpCallback(lua_State* L, int idx) {
  if (!lua_isfunction(L, idx)) return {};
  auto h = holdFn(L, idx);
  return [h](const http::Response& r) {
    if (!pushHeld(*h)) return;
    pushResponse(vm().L, r);
    call(vm().L, 1, 0, h->file, h->owner, "http");
  };
}
static void httpOptions(lua_State* L, int opts, http::Request& r) {
  if (!lua_istable(L, opts)) return;
  r.timeout = (float)optField(L, opts, "timeout", r.timeout);
  r.contentType = optStr(L, opts, "contentType", r.contentType);
  r.method = optStr(L, opts, "method", r.method);
  r.caFile = optStr(L, opts, "caFile", r.caFile);   // https: trust this PEM bundle (parity1b)
  lua_getfield(L, opts, "headers");
  if (lua_istable(L, -1)) {
    int t = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, t)) {
      if (lua_isstring(L, -2) && lua_isstring(L, -1)) r.headers.push_back({lua_tostring(L, -2), lua_tostring(L, -1)});
      lua_pop(L, 1);
    }
  }
  lua_pop(L, 1);
}
static std::string httpBody(lua_State* L, int idx, http::Request& r) {
  if (lua_istable(L, idx)) {   // a table goes as JSON
    if (r.contentType.empty()) r.contentType = "application/json";
    return toJson(L, idx).dump();
  }
  size_t n = 0;
  const char* b = lua_tolstring(L, idx, &n);
  return b ? std::string(b, n) : std::string();
}
static void modHttpGate(lua_State* L) {
  std::string mod = mods::modOfCaller(L);
  if (!mod.empty() && !mods::httpAllowed(mod))
    luaL_error(L, "http: mod '%s' may not use the network (the game's project.json \"mods\": {\"allowHttp\": true} and the mod's \"permissions\": [\"http\"])", mod.c_str());
}
static int h_get(lua_State* L) {   // http.get(url, fn[, opts])
  modHttpGate(L);   // (polishC) player mods: only if the game allows it and the mod asks for it
  http::Request r;
  r.url = luaL_checkstring(L, 1);
  httpOptions(L, 3, r);
  lua_pushinteger(L, (int)http::request(std::move(r), httpCallback(L, 2)));
  return 1;
}
static int h_post(lua_State* L) {   // http.post(url, body, fn[, opts])
  modHttpGate(L);   // (polishC) player mods: only if the game allows it and the mod asks for it
  http::Request r;
  r.method = "POST";
  r.url = luaL_checkstring(L, 1);
  httpOptions(L, 4, r);
  r.body = httpBody(L, 2, r);
  if (r.contentType.empty()) r.contentType = "text/plain";
  lua_pushinteger(L, (int)http::request(std::move(r), httpCallback(L, 3)));
  return 1;
}
static int h_request(lua_State* L) {   // http.request({method, url, body, headers, timeout, contentType}, fn)
  modHttpGate(L);   // (polishC) player mods: only if the game allows it and the mod asks for it
  luaL_checktype(L, 1, LUA_TTABLE);
  http::Request r;
  r.url = optStr(L, 1, "url", "");
  if (r.url.empty()) luaL_error(L, "http.request: no url");
  httpOptions(L, 1, r);
  lua_getfield(L, 1, "body");
  if (!lua_isnil(L, -1)) r.body = httpBody(L, lua_gettop(L), r);
  lua_pop(L, 1);
  lua_pushinteger(L, (int)http::request(std::move(r), httpCallback(L, 2)));
  return 1;
}
static int h_pending(lua_State* L) {
  lua_pushinteger(L, http::pending());
  return 1;
}

// ---- scene.tagged ---------------------------------------------------------------------------------------------------
static int s_tagged(lua_State* L) {   // scene.tagged(tag) -> entities with it, by id
  auto ids = S().findTagged(luaL_checkstring(L, 1));
  lua_createtable(L, (int)ids.size(), 0);
  for (size_t i = 0; i < ids.size(); i++) {
    pushEntity(L, ids[i]);
    lua_rawseti(L, -2, (int)i + 1);
  }
  return 1;
}

void registerExtraLibs(lua_State* L) {
  lua_getglobal(L, "scene");   // (registerApi made it; the sandbox locks it after this)
  if (lua_istable(L, -1)) {
    lua_pushcfunction(L, s_tagged, "tagged");
    lua_setfield(L, -2, "tagged");
  }
  lua_pop(L, 1);
  static const luaL_Reg web[] = {{"get", h_get}, {"post", h_post}, {"request", h_request}, {"pending", h_pending}, {nullptr, nullptr}};
  luaL_register(L, "http", web);
  lua_pop(L, 1);
  static const luaL_Reg cur[] = {{"set", c_set}, {"define", c_define}, {nullptr, nullptr}};
  luaL_register(L, "cursor", cur);
  lua_pop(L, 1);
  static const luaL_Reg lib[] = {{"to", l_to},         {"from", l_from}, {"sequence", l_sequence}, {"cancel", l_cancel}, {"active", l_active},
                                 {"pause", l_pause},   {"ease", l_ease}, {"count", l_count},       {nullptr, nullptr}};
  luaL_register(L, "tween", lib);
  lua_pop(L, 1);
}
}  // namespace kosmos::lua
