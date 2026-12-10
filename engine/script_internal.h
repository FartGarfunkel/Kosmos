// script_internal.h: shared by script.cpp (the Luau VM, script files, instances, hot reload, budgets, commands, panel)
// and script_api.cpp (the engine API scripts see). Not part of the public engine API: see script.h.
#pragma once
#include <lua.h>
#include <lualib.h>

#include <deque>

#include "script.h"

namespace kosmos::lua {

// userdata tags (lua_newuserdatataggedwithmetatable)
enum Tag : int { TAG_ENTITY = 1, TAG_COMPONENT = 2, TAG_QUAT = 3 };

// atoms: names the bindings switch on (lua_tostringatom / lua_namecallatom); one list for every userdata type
#define KOSMOS_LUA_ATOMS(X)                                                                                              \
  X(id) X(name) X(enabled) X(parent) X(children) X(position) X(rotation) X(scale) X(worldPosition) X(worldRotation)    \
  X(forward) X(right) X(up) X(velocity) X(angularVelocity) X(mass) X(script) X(props) X(valid) X(components)          \
  X(get) X(set) X(has) X(add) X(remove) X(component) X(destroy) X(find) X(child) X(setParent) X(impulse) X(force)     \
  X(drive) X(motor) X(jointValue) X(vehicle) X(send) X(play) X(lookAt) X(translate) X(rotate) X(toWorld) X(toLocal)    \
  X(distance) X(entity) X(type) X(fields) X(w) X(x) X(y) X(z) X(inverse) X(slerp) X(euler) X(behaviour) X(isValid)    \
  X(framePosition) X(grounded) X(tags) X(hasTag) X(addTag) X(removeTag) /* (parity1) tags */
enum Atom : int16_t {
#define KOSMOS_ATOM_ENUM(n) A_##n,
  KOSMOS_LUA_ATOMS(KOSMOS_ATOM_ENUM)
#undef KOSMOS_ATOM_ENUM
  A_COUNT
};
int16_t atomOf(const char* s, size_t len);   // -1: not one of ours

// ---- script files and instances ---------------------------------------------------------------------------------
enum Callback { CB_START, CB_UPDATE, CB_LATE, CB_STOP, CB_CONTACT, CB_RELOAD, CB_COUNT };
struct ScriptFile {
  std::string path;            // as written in the behaviour ("scripts/door.lua"), project-relative when inside it
  std::string abs;             // absolute file path
  std::string help;            // its leading comment
  i64 mtime = 0;
  bool loaded = false;         // compiled and ran (ref is its result)
  bool failed = false;         // the last compile/run failed (retried when the file changes)
  bool isModule = false;       // loaded by require() (not attached to entities)
  int ref = LUA_NOREF;         // what the chunk returned (a behaviour's class table)
  int mt = LUA_NOREF;          // instances' metatable {__index = class}
  int fn[CB_COUNT];            // cached callbacks (registry refs, LUA_NOREF = none)
  int memcat = 0;              // Luau memory category (bytes per script)
  bool disabled = false;       // ran over its budget: off until edited or reloaded
  std::string error;           // last error (file:line: message)
  int errors = 0;
  double errorTime = -100;     // when it was last printed (rate limit)
  std::string lastPrinted;
  std::vector<std::string> deps;   // modules it required (reloaded with them)
  double msFrame = 0, msAvg = 0;       // callback time this frame / smoothed
  u64 calls = 0;
  int chunk = LUA_NOREF;       // (polishC) its compiled chunk: breakpoints are set in it (script_debug.cpp)
  bool debugBuild = false;     // compiled for the debugger (no optimisation: every line and local is there)
  ScriptFile() { for (int& f : fn) f = LUA_NOREF; }
};
struct Instance {
  u32 entity = 0;
  ScriptFile* file = nullptr;
  int self = LUA_NOREF;        // the instance table: {entity=, props=, ...} with file->mt
  bool started = false;
};
struct Timer {
  int id = 0;
  u32 owner = 0;               // instance entity (0: global / console)
  double due = 0, every = 0;   // seconds on the script clock; every > 0 repeats
  int fn = LUA_NOREF;          // a function or a coroutine thread (co = true)
  ScriptFile* file = nullptr;  // whose code it runs (budget, errors, time)
  bool co = false;
  bool dead = false;
};
struct Listener {
  std::string event;
  u32 owner = 0;
  int fn = LUA_NOREF;
  int id = 0;
};

struct VM {
  lua_State* L = nullptr;
  std::unordered_map<std::string, std::unique_ptr<ScriptFile>> files;   // by path
  std::unordered_map<u32, Instance> instances;                          // by entity id
  std::vector<Timer> timers;
  std::vector<Listener> listeners;
  std::vector<u32> pendingDestroy;
  int nextTimer = 1, nextListener = 1;
  double clock = 0;            // script clock (seconds): advances with the game (paused: stops)
  int errHandler = LUA_NOREF;
  int repl = LUA_NOREF;        // the console's thread (its globals persist between `lua` commands)
  // budget: interrupts (loop back-edges and calls) per top-level call, and a wall-clock cap
  i64 budget = 2'000'000;
  double budgetSeconds = 0.25;
  i64 budgetLeft = 0;
  double deadline = 0;
  bool overBudget = false;
  int depth = 0;               // nested calls into Lua (callbacks calling the API calling scripts)
  u32 current = 0;             // the instance whose code runs (0: none / console)
  ScriptFile* currentFile = nullptr;
  bool stopping = false;       // inside stop callbacks (no entity creation)
  bool reloadQueued = false;
  std::string reloadWhat;
  size_t bytes = 0, limit = size_t(1) << 30;   // allocator: total and cap
  int nextMemcat = 1;
  double msFrame = 0, msAvg = 0;   // all script time this frame / smoothed
  std::deque<std::string> errorLog;   // recent errors (Scripts panel, script.errors)
  std::string lastError;              // the last failed call's message
};
VM& vm();
lua_State* L();

// instances without an entity (script_tools.cpp): ids above every entity id (network peers use k << 24, k < 64)
constexpr u32 kToolIds = 0xFE000000u, kAutoloadIds = 0xFF000000u;
constexpr u32 kComponentIds = 0xF0000000u;   // (polishC) Luau components' instances (script_components.cpp): their own entity
inline bool entityless(u32 id) { return id >= kComponentIds; }
Instance* makeInstance(u32 id, const std::string& path, const json& props, bool start);   // self = {props}; start() if asked
void instanceCallback(u32 id, Callback cb, int nargs);   // args on the stack (popped)
void autoloadFrame(double dt);      // script_tools.cpp: autoloads while playing, active tools while editing
void autoloadsStop();               // play stopped: their stop()
void registerToolCommands();
void registerToolGlobals(lua_State* L);   // editor.*, autoload() (before the sandbox locks the globals)
json typeCheck(const std::string& path, bool log);   // script_types.cpp
void registerTypeCommands();
std::vector<std::string> projectScripts();

// calls (script.cpp): push the function then its args; returns false on error (logged, file->error set)
bool call(lua_State* L, int nargs, int nresults, ScriptFile* file, u32 owner, const char* what);
void reportError(ScriptFile* f, const std::string& msg);
Instance* instanceOf(u32 entity);
bool callMethod(u32 entity, const char* method, int nargs, int nresults);   // args on the stack; pops them
std::string projectRel(const std::string& path);   // "scripts/x.lua" for files inside the project
ScriptFile* loadFile(const std::string& path, bool isModule, std::string* err = nullptr);
void queueDestroy(u32 entity);
void destroyInstance(u32 entity, bool callStop);   // its stop() (if asked), props synced, timers/listeners dropped
int requireModule(lua_State* L);   // require("name")

// values (script_api.cpp)
void pushVec(lua_State* L, dvec3 v);
dvec3 checkVec(lua_State* L, int idx);                 // a vector, or a table {x, y, z} / {1, 2, 3}
bool toVec(lua_State* L, int idx, dvec3& out);
void pushQuat(lua_State* L, dquat q);
dquat checkQuat(lua_State* L, int idx);                // a quat, or a vector of euler degrees
bool isQuat(lua_State* L, int idx);
void pushEntity(lua_State* L, u32 id);                 // nil for 0
u32 toEntityId(lua_State* L, int idx);                 // an Entity, an id or a name (0 if none)
Entity* checkEntity(lua_State* L, int idx);            // errors if it is gone
void pushJson(lua_State* L, const json& j, int guide = 0);   // guide: a default value (vectors and quats keep their type)
json toJson(lua_State* L, int idx, int depth = 0);
void registerApi(lua_State* L);                        // the globals scripts see (script_api.cpp)
void registerLibs(lua_State* L);                       // scene, input, physics, audio, terrain, files, json, engine (script_libs.cpp)
int playClip(lua_State* L, const std::string& clip, int opts, u32 entity, const dvec3* pos);   // audio.play / Entity:play
dquat lookRot(dvec3 forward, dvec3 up);

// small helpers for the bindings: the scene, the physics frame (the API speaks world space), option tables
inline Scene& S() { return engine().scene; }
inline WorldXf frameXf() { return S().activeFrame ? S().world(S().activeFrame) : WorldXf{}; }
inline dvec3 toFrame(dvec3 w) { return frameXf().toLocal(w); }
inline dvec3 fromFrame(dvec3 f) { return frameXf().toWorld(f); }
inline vec3 dirToFrame(dvec3 d) { return vec3(glm::inverse(frameXf().rot) * d); }
inline dvec3 dirFromFrame(vec3 d) { return frameXf().rot * dvec3(d); }
inline double optField(lua_State* L, int t, const char* k, double def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
inline bool optBool(lua_State* L, int t, const char* k, bool def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  bool v = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
inline std::string optStr(lua_State* L, int t, const char* k, const std::string& def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
inline void setNum(lua_State* L, const char* k, double v) {
  lua_pushnumber(L, v);
  lua_setfield(L, -2, k);
}

void pushContact(lua_State* L, const ContactEvent& ev);
void flushDestroy();
void registerUiLib(lua_State* L);   // (polishC) the Luau ui library (lua_ui.cpp)
void uiFrame();                     // (polishC) per frame: ui.on listeners on new documents, queued UI events to Luau
void apiFrame();                                       // per frame: engine events (play, stop, sceneLoaded, playerSpawned)
void registerLuauComponents();                         // (polishC) add-ons' Luau components (script_components.cpp)
void syncLuauComponents();                             // (polishC) their types now (player mods applied)
void registerStoreLib(lua_State* L);                   // (parity2) store.* achievements, stats, leaderboards (store_lua.cpp)
void registerExtraLibs(lua_State* L);                  // (parity1) tween, cursor, http, scene.tagged (script_extras.cpp)

}  // namespace kosmos::lua

namespace kosmos::lua::dbg {   // (polishC) the script debugger (script_debug.cpp)
void init(lua_State* L);                       // its VM callbacks, commands and panel
void onLoad(lua_State* T, ScriptFile& f);      // a file's chunk (on T's top) was just loaded: its breakpoints
bool paused();                                 // holding a script at a breakpoint
void onError(lua_State* L, const std::string& msg);   // the error handler: break there (if asked)
bool debugBuild(const std::string& file);      // compile it unoptimised (the editor, and it has breakpoints)
}  // namespace kosmos::lua::dbg
