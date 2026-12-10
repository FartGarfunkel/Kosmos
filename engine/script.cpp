// script.cpp: Luau scripting. The VM (one lua_State, sandboxed), script files (compile, run, hot reload, require), the
// "lua:<path>" behaviours and their per-entity instances, budgets (an interrupt counts loop back-edges and calls; a
// runaway call is stopped and its script switched off), errors with file:line, timers, coroutines (spawn/wait),
// events, the lua/script.* commands and the Scripts panel. The API scripts see is in script_api.cpp. See script.h.
//
// Why Luau (not Lua 5.4 + sol2): sandboxing is built in (read-only globals and libraries, an environment per script,
// no io, no bytecode loading), an interrupt callback makes per-call budgets cheap, the interpreter is faster than
// Lua 5.4's, it has gradual types and a language server (luau-lsp) for editors, native double vectors with operators,
// and it is what RESEARCH.md recommended. The bindings are generic (reflection), so sol2's templates would add compile
// time and nothing else (sol2 does not support Luau anyway).
#include <imgui.h>
#include <luacode.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <chrono>

#include "physics_components.h"
#include "addons.h"
#include "mods.h"
#include "vgraph.h"
#include "script_internal.h"

namespace kosmos {
namespace lua {

static VM g_vm;
VM& vm() { return g_vm; }
lua_State* L() { return g_vm.L; }

static const char* kCallbackNames[CB_COUNT] = {"start", "update", "lateUpdate", "stop", "contact", "reload"};

// ---- atoms: names bindings switch on without string compares ---------------------------------------------------------
static const char* kAtomNames[] = {
#define KOSMOS_ATOM_NAME(n) #n,
    KOSMOS_LUA_ATOMS(KOSMOS_ATOM_NAME)
#undef KOSMOS_ATOM_NAME
};
int16_t atomOf(const char* s, size_t len) {
  static const std::unordered_map<std::string_view, int16_t> map = [] {
    std::unordered_map<std::string_view, int16_t> m;
    for (int i = 0; i < A_COUNT; i++) m[kAtomNames[i]] = (int16_t)i;
    return m;
  }();
  auto it = map.find(std::string_view(s, len));
  return it == map.end() ? -1 : it->second;
}
static int16_t userAtom(lua_State*, const char* s, size_t l) { return atomOf(s, l); }

// ---- allocator (a cap on all script memory) and the budget interrupt -------------------------------------------------
static void* allocFn(void* ud, void* ptr, size_t osize, size_t nsize) {
  VM& V = *static_cast<VM*>(ud);
  if (nsize == 0) {
    free(ptr);
    V.bytes -= osize;
    return nullptr;
  }
  if (nsize > osize && V.bytes + (nsize - osize) > V.limit) return nullptr;   // a memory error in the script
  void* p = realloc(ptr, nsize);
  if (p) V.bytes += nsize - osize;
  return p;
}

static void onInterrupt(lua_State* L, int gc) {
  if (gc >= 0) return;   // a GC step, not a safepoint in code
  VM& V = g_vm;
  if (V.depth == 0) return;
  if (--V.budgetLeft > 0 && ((V.budgetLeft & 1023) != 0 || nowSeconds() < V.deadline)) return;
  if (!V.overBudget) {
    V.overBudget = true;
    if (V.currentFile) V.currentFile->disabled = true;   // the code that was running when it ran out
  }
  // past the budget every safepoint raises again, so a script cannot pcall its way round it
  lua_Debug ar;
  std::string where;
  if (lua_getinfo(L, 0, "sl", &ar) && ar.currentline > 0) where = strf("%s:%d: ", ar.short_src, ar.currentline);
  std::string msg = where + strf("ran over its budget (%lld steps or %.0f ms in one call): an endless loop?", (long long)V.budget, V.budgetSeconds * 1000);
  lua_pushlstring(L, msg.data(), msg.size());
  lua_error(L);
}

// ---- errors ---------------------------------------------------------------------------------------------------------
static int errorHandler(lua_State* L) {   // message + a short Luau stack
  std::string msg = lua_isstring(L, 1) ? lua_tostring(L, 1) : strf("(error object: %s)", luaL_typename(L, 1));
  dbg::onError(L, msg);   // (polishC) the debugger: break on errors (script_debug.cpp)
  lua_Debug ar;
  int shown = 0;
  for (int level = 1; level < 12 && shown < 4; level++) {
    if (!lua_getinfo(L, level, "sln", &ar)) break;
    if (ar.currentline <= 0) continue;   // C functions
    msg += strf("\n    at %s:%d%s%s", ar.short_src, ar.currentline, ar.name ? " in " : "", ar.name ? ar.name : "");
    shown++;
  }
  lua_pushlstring(L, msg.data(), msg.size());
  return 1;
}

void reportError(ScriptFile* f, const std::string& msg) {
  VM& V = g_vm;
  std::string first = msg.substr(0, msg.find('\n'));
  double now = nowSeconds();
  if (f) {
    f->error = first;
    f->errors++;
    if (f->lastPrinted == first && now - f->errorTime < 5) return;   // the same error every frame: once in 5 s
    f->lastPrinted = first;
    f->errorTime = now;
  }
  KERR("[lua] %s", msg.c_str());
  V.errorLog.push_back(strf("%.1f  %s", engine().time, first.c_str()));
  while (V.errorLog.size() > 60) V.errorLog.pop_front();
}

// Call the function under its arguments (stack: fn, args...) with the budget, the owner and the file's memory category.
bool call(lua_State* L, int nargs, int nresults, ScriptFile* file, u32 owner, const char* what) {
  VM& V = g_vm;
  if (file && file->disabled) {
    lua_pop(L, nargs + 1);
    return false;
  }
  int base = lua_gettop(L) - nargs;   // the function
  lua_getref(L, V.errHandler);
  lua_insert(L, base);
  bool outer = V.depth == 0;
  if (outer) {
    bool load = what && strcmp(what, "load") == 0;
    V.budgetLeft = V.budget * (load ? 10 : 1);
    V.deadline = nowSeconds() + V.budgetSeconds * (load ? 10 : 1);
    V.overBudget = false;
  }
  u32 prevOwner = V.current;
  ScriptFile* prevFile = V.currentFile;
  V.current = owner;
  V.currentFile = file;
  lua_setmemcat(L, file ? file->memcat : 0);
  V.depth++;
  auto t0 = std::chrono::steady_clock::now();
  int st = lua_pcall(L, nargs, nresults, base);
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  V.depth--;
  V.current = prevOwner;
  V.currentFile = prevFile;
  lua_setmemcat(L, prevFile ? prevFile->memcat : 0);
  if (file && V.depth == 0) file->msFrame += ms, file->calls++;
  if (V.depth == 0) V.msFrame += ms;
  lua_remove(L, base);   // the handler (results sit above it)
  if (st != LUA_OK) {
    std::string msg = lua_isstring(L, -1) ? lua_tostring(L, -1) : "(error)";
    lua_pop(L, 1);
    if (file && file->disabled) msg += "\n    the script is switched off until it is edited or reloaded (script.reload)";
    V.lastError = msg;
    reportError(file, msg);
    return false;
  }
  return true;
}

// ---- files ----------------------------------------------------------------------------------------------------------
std::string projectRel(const std::string& path) {
  std::string p = path;
  const std::string& proj = paths::project();
  if (!proj.empty() && p.size() > proj.size() + 1 && p.compare(0, proj.size(), proj) == 0 && p[proj.size()] == '/') p = p.substr(proj.size() + 1);
  while (p.starts_with("./")) p = p.substr(2);
  return p;
}
static std::string absPath(const std::string& rel) {
  if (isAbsPath(rel)) return rel;   // (platform)
  std::string p = paths::projectFile(rel);
  if (fileExists(p)) return p;
  std::string r = paths::root() + "/" + rel;   // engine-provided scripts (data/scripts/...)
  return fileExists(r) ? r : p;
}
static std::string readHelp(const std::string& abs) {
  std::string src, help;
  if (!readFile(abs, src)) return "";
  size_t pos = 0;
  while (pos < src.size()) {
    size_t nl = src.find('\n', pos);
    std::string line = src.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? src.size() : nl + 1;
    if (line.starts_with("--!")) continue;   // --!strict and other directives
    if (!line.starts_with("--")) break;
    std::string t = line.substr(2);
    while (!t.empty() && t[0] == ' ') t.erase(0, 1);
    help += (help.empty() ? "" : " ") + t;
    if (help.size() > 240) break;
  }
  return help.empty() ? "Luau script " + projectRel(abs) : help;
}
static ScriptFile* getFile(const std::string& path) {
  VM& V = g_vm;
  std::string key = projectRel(path);
  auto it = V.files.find(key);
  if (it != V.files.end()) return it->second.get();
  auto f = std::make_unique<ScriptFile>();
  f->path = key;
  f->abs = absPath(key);
  f->memcat = V.nextMemcat < LUA_MEMORY_CATEGORIES ? V.nextMemcat++ : 0;
  ScriptFile* r = f.get();
  V.files[key] = std::move(f);
  return r;
}

static std::string compileSource(const std::string& src, bool debug = false) {
  lua_CompileOptions o = {};
  o.optimizationLevel = debug ? 0 : 1;   // keeps line numbers and names exact (2 inlines); (polishC) 0 for a file with
                                         // breakpoints: 1 folds constant locals away (no line to stop on, no local to show)
  o.debugLevel = 2;          // (polishC) + local names: the script debugger shows locals (script_debug.cpp)
  o.vectorCtor = "vec3";     // vec3(x, y, z) is the builtin vector constructor (folded and fast-pathed)
  o.vectorType = "vec3";
  o.vectorPrecision = 1;     // double components, like every transform in Kosmos
  // libraries with live fields (scene.time, engine.dt): no import caching for them (Luau resolves a.b once at load)
  static const char* const mutableGlobals[] = {"scene", "engine", nullptr};
  o.mutableGlobals = mutableGlobals;
  size_t n = 0;
  char* bc = luau_compile(src.data(), src.size(), &o, &n);
  std::string r(bc, n);
  free(bc);
  return r;
}

static void unref(int& r) {
  if (r != LUA_NOREF) lua_unref(g_vm.L, r);
  r = LUA_NOREF;
}

// compile + run the chunk; on success its result replaces the old one (instances switch to the new functions)
static bool compileAndRun(ScriptFile& f, std::string* err) {
  VM& V = g_vm;
  lua_State* L = V.L;
  std::string src;
  f.abs = absPath(f.path);
  f.mtime = fileMTime(f.abs);
  if (!readFile(f.abs, src)) {
    f.error = "cannot read " + f.abs;
    if (err) *err = f.error;
    reportError(&f, f.error);
    return false;
  }
  f.debugBuild = dbg::debugBuild(f.path);
  std::string bc = compileSource(src, f.debugBuild);
  lua_State* T = lua_newthread(L);   // its own environment: globals it sets stay its own
  luaL_sandboxthread(T);
  lua_setmemcat(T, f.memcat);
  std::string chunk = "@" + f.path;
  if (luau_load(T, chunk.c_str(), bc.data(), bc.size(), 0) != 0) {
    std::string m = lua_isstring(T, -1) ? lua_tostring(T, -1) : "load failed";
    lua_pop(L, 1);   // the thread
    if (err) *err = m;
    reportError(&f, m);
    return false;
  }
  dbg::onLoad(T, f);   // (polishC) the file's breakpoints into its new code (script_debug.cpp)
  lua_xmove(T, L, 1);   // L: thread, fn
  lua_remove(L, -2);
  std::vector<std::string> oldReq = std::move(f.deps);
  f.deps.clear();
  bool wasDisabled = f.disabled;
  f.disabled = false;
  if (!call(L, 0, 1, &f, 0, "load")) {
    f.deps = std::move(oldReq);
    f.disabled = wasDisabled && f.loaded;
    if (err) *err = f.error;
    return false;
  }
  if (!f.isModule && !lua_istable(L, -1)) {
    lua_pop(L, 1);
    f.error = f.path + ": a behaviour script must return a table of callbacks (return MyScript)";
    if (err) *err = f.error;
    reportError(&f, f.error);
    return false;
  }
  unref(f.ref);
  f.ref = lua_ref(L, -1);
  if (!f.isModule) {
    if (f.mt == LUA_NOREF) {
      lua_newtable(L);
      f.mt = lua_ref(L, -1);
      lua_pop(L, 1);
    }
    lua_getref(L, f.mt);
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
    for (int i = 0; i < CB_COUNT; i++) {
      unref(f.fn[i]);
      lua_getfield(L, -1, kCallbackNames[i]);
      if (lua_isfunction(L, -1)) f.fn[i] = lua_ref(L, -1);
      lua_pop(L, 1);
    }
  }
  lua_pop(L, 1);
  f.loaded = true;
  f.error.clear();
  f.help = readHelp(f.abs);
  return true;
}

// loaded and current (a file that failed is retried only when it changes on disk: the hot-reload poll)
static bool ensureLoaded(ScriptFile* f, std::string* err = nullptr) {
  if (f->loaded) return true;
  if (f->failed) {
    if (err) *err = f->error;
    return false;
  }
  f->failed = !compileAndRun(*f, err);
  return !f->failed;
}

ScriptFile* loadFile(const std::string& path, bool isModule, std::string* err) {
  ScriptFile* f = getFile(path);
  if (isModule && !f->loaded) f->isModule = true;
  ensureLoaded(f, err);
  return f;
}

int requireModule(lua_State* L) {
  std::string name = luaL_checkstring(L, 1);
  if (name.empty() || name[0] == '/' || isAbsPath(name) || name.find("..") != std::string::npos) luaL_error(L, "require: '%s' must be a path inside the project", name.c_str());
  std::string path = name.ends_with(".lua") || name.ends_with(".luau") ? name : name + ".lua";
  if (std::string mod = mods::modOfCaller(L); !mod.empty() && path.find('/') == std::string::npos &&
      fileExists(paths::projectFile("mods/" + mod + "/scripts/" + path)))   // (polishC) a mod's own module first
    path = "mods/" + mod + "/scripts/" + path;
  if (path.find('/') == std::string::npos) path = "scripts/" + path;
  ScriptFile* f = getFile(path);
  VM& V = g_vm;
  if (V.currentFile && V.currentFile != f) {
    auto& rq = V.currentFile->deps;
    if (std::find(rq.begin(), rq.end(), f->path) == rq.end()) rq.push_back(f->path);
  }
  if (!f->loaded) {
    f->isModule = true;
    static std::vector<ScriptFile*> loading;
    if (std::find(loading.begin(), loading.end(), f) != loading.end()) luaL_error(L, "require: '%s' requires itself (a cycle)", path.c_str());
    loading.push_back(f);
    std::string err;
    bool ok = ensureLoaded(f, &err);
    loading.pop_back();
    if (!ok) luaL_error(L, "require '%s' failed: %s", path.c_str(), err.c_str());
  }
  lua_getref(L, f->ref);
  return 1;
}

// ---- instances (one per entity with a "lua:" Script) ---------------------------------------------------------------
Instance* instanceOf(u32 entity) {
  auto it = g_vm.instances.find(entity);
  return it == g_vm.instances.end() ? nullptr : &it->second;
}

static void runCallback(u32 entity, Callback cb, int nargs) {   // args on the stack
  VM& V = g_vm;
  Instance* in = instanceOf(entity);
  ScriptFile* f = in ? in->file : nullptr;
  if (!f || !f->loaded || f->disabled || f->fn[cb] == LUA_NOREF) {
    lua_pop(V.L, nargs);
    return;
  }
  lua_getref(V.L, f->fn[cb]);
  lua_getref(V.L, in->self);
  if (nargs) {   // fn, self under the args
    lua_insert(V.L, -(nargs + 2));
    lua_insert(V.L, -(nargs + 2));
  }
  call(V.L, nargs + 1, 0, f, entity, kCallbackNames[cb]);
}

bool callMethod(u32 entity, const char* method, int nargs, int nresults) {
  lua_State* L = g_vm.L;
  Instance* in = instanceOf(entity);
  if (!in || !in->file->loaded || in->file->disabled) {
    lua_pop(L, nargs);
    return false;
  }
  lua_getref(L, in->self);
  lua_getfield(L, -1, method);   // through the class (__index)
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 2 + nargs);
    return false;
  }
  lua_insert(L, -(nargs + 2));   // fn, args..., self
  lua_insert(L, -(nargs + 1));   // fn, self, args...
  return call(L, nargs + 1, nresults, in->file, entity, method);
}

// self.props -> Script::props (JSON)
static void syncInstance(const Instance& in, Script& s) {
  lua_State* L = g_vm.L;
  lua_getref(L, in.self);
  lua_getfield(L, -1, "props");
  if (lua_istable(L, -1)) s.props = toJson(L, -1);
  lua_pop(L, 2);
}
static void syncPropsHook(const Script& s) {
  if (!s.entity || !g_vm.L) return;
  Instance* in = instanceOf(s.entity->id);
  if (in && s.behaviour.size() > 4 && in->file->path == std::string_view(s.behaviour).substr(4)) syncInstance(*in, const_cast<Script&>(s));
}

// the instance's props: a copy of the class defaults with the saved JSON over them (defaults guide types: vec3, quat)
static void pushProps(ScriptFile* f, const json& saved) {
  lua_State* L = g_vm.L;
  lua_newtable(L);
  int props = lua_gettop(L);
  lua_getref(L, f->ref);
  lua_getfield(L, -1, "props");
  int defs = lua_gettop(L);
  if (lua_istable(L, defs)) {   // deep copy through JSON keeps tables per instance (vectors/quats keep their types)
    json d = toJson(L, defs);
    for (auto& [k, v] : d.items()) {
      lua_getfield(L, defs, k.c_str());
      pushJson(L, v, lua_gettop(L));
      lua_setfield(L, props, k.c_str());
      lua_pop(L, 1);
    }
  }
  if (saved.is_object())
    for (auto& [k, v] : saved.items()) {
      int guide = 0;
      if (lua_istable(L, defs)) {
        lua_getfield(L, defs, k.c_str());
        guide = lua_isnil(L, -1) ? 0 : lua_gettop(L);
      }
      pushJson(L, v, guide);
      lua_setfield(L, props, k.c_str());
      if (lua_istable(L, defs)) lua_pop(L, 1);
    }
  lua_settop(L, props);
}

static void dropOwned(u32 owner) {
  VM& V = g_vm;
  for (auto& t : V.timers)
    if (t.owner == owner && !t.dead) t.dead = true;
  for (auto& l : V.listeners)
    if (l.owner == owner) unref(l.fn);
  std::erase_if(V.listeners, [](auto& l) { return l.fn == LUA_NOREF; });
}

void destroyInstance(u32 id, bool callStop) {
  VM& V = g_vm;
  Instance* in = instanceOf(id);
  if (!in) return;
  if (callStop && in->started) runCallback(id, CB_STOP, 0);
  in = instanceOf(id);
  if (!in) return;
  Entity* e = engine().scene.get(id);
  if (Script* s = e ? e->get<Script>() : nullptr; s && s->behaviour.size() > 4 && in->file->path == std::string_view(s->behaviour).substr(4)) syncInstance(*in, *s);
  dropOwned(id);
  unref(in->self);
  V.instances.erase(id);
}

static Instance* ensureInstance(Entity& e, Script& s, const std::string& path) {
  VM& V = g_vm;
  if (Instance* in = instanceOf(e.id)) {
    if (in->file->path == path) return in->file->loaded ? in : nullptr;
    destroyInstance(e.id, true);   // the behaviour changed while playing
  }
  ScriptFile* f = getFile(path);
  if (!ensureLoaded(f) || f->disabled) return nullptr;
  lua_State* L = V.L;
  lua_newtable(L);
  pushEntity(L, e.id);
  lua_setfield(L, -2, "entity");
  pushProps(f, s.props);
  lua_setfield(L, -2, "props");
  lua_getref(L, f->mt);
  lua_setmetatable(L, -2);
  Instance in;
  in.entity = e.id;
  in.file = f;
  in.self = lua_ref(L, -1);
  lua_pop(L, 1);
  u32 id = e.id;
  V.instances[id] = in;
  instanceOf(id)->started = true;
  runCallback(id, CB_START, 0);
  if (Instance* now = instanceOf(id))   // the inspector shows every prop, defaults included
    if (Entity* ee = engine().scene.get(id))
      if (Script* ss = ee->get<Script>()) syncInstance(*now, *ss);
  return instanceOf(id);
}

// an instance with no entity (autoload and tool scripts): ids from kToolIds up
Instance* makeInstance(u32 id, const std::string& path, const json& props, bool start) {
  VM& V = g_vm;
  if (Instance* in = instanceOf(id)) return in;
  ScriptFile* f = getFile(path);
  if (!ensureLoaded(f) || f->disabled) return nullptr;
  lua_State* L = V.L;
  lua_newtable(L);
  pushProps(f, props);
  lua_setfield(L, -2, "props");
  lua_getref(L, f->mt);
  lua_setmetatable(L, -2);
  Instance in;
  in.entity = id;
  in.file = f;
  in.self = lua_ref(L, -1);
  lua_pop(L, 1);
  V.instances[id] = in;
  instanceOf(id)->started = true;
  if (start) runCallback(id, CB_START, 0);
  return instanceOf(id);
}
void instanceCallback(u32 id, Callback cb, int nargs) { runCallback(id, cb, nargs); }

// ---- the "lua:" behaviours (made on demand by findBehaviour; never freed, so pointers stay valid) --------------------
static std::unordered_map<std::string, std::unique_ptr<Behaviour>> g_behs;
static std::unordered_map<std::string, double> g_missing;   // names whose file is missing (re-checked each second)

static const Behaviour* resolveBehaviour(const std::string& name) {
  if (name.size() < 5 || name.compare(0, 4, "lua:") != 0) return nullptr;
  if (auto it = g_behs.find(name); it != g_behs.end()) return it->second.get();
  double now = nowSeconds();
  if (auto m = g_missing.find(name); m != g_missing.end() && now - m->second < 1.0) return nullptr;
  std::string path = projectRel(name.substr(4));
  if (!addons::allowed(path)) return nullptr;   // (polishC) a script of a disabled add-on does not run
  std::string abs = absPath(path);
  if (!fileExists(abs)) {
    g_missing[name] = now;
    return nullptr;
  }
  g_missing.erase(name);
  auto b = std::make_unique<Behaviour>();
  b->name = name;
  b->help = readHelp(abs);
  b->start = [path](Scene&, Entity& e, Script& s) { ensureInstance(e, s, path); };
  b->update = [path](Scene&, Entity& e, Script& s, double dt) {
    if (!ensureInstance(e, s, path)) return;
    lua_pushnumber(g_vm.L, dt);
    runCallback(e.id, CB_UPDATE, 1);
  };
  b->lateUpdate = [path](Scene&, Entity& e, Script&, double dt) {
    Instance* in = instanceOf(e.id);
    if (!in || in->file->path != path || in->file->fn[CB_LATE] == LUA_NOREF) return;
    lua_pushnumber(g_vm.L, dt);
    runCallback(e.id, CB_LATE, 1);
  };
  b->contact = [path](Scene&, Entity& e, Script&, const ContactEvent& ev) {
    Instance* in = instanceOf(e.id);
    if (!in || in->file->path != path || in->file->fn[CB_CONTACT] == LUA_NOREF) return;
    pushContact(g_vm.L, ev);
    runCallback(e.id, CB_CONTACT, 1);
  };
  b->stop = [](Scene&, Entity& e, Script&) {
    g_vm.stopping = true;   // (the engine is walking its entity map: no creating entities now)
    destroyInstance(e.id, true);
    g_vm.stopping = false;
  };
  const Behaviour* r = b.get();
  g_behs[name] = std::move(b);
  return r;
}

// ---- reload ---------------------------------------------------------------------------------------------------------
static bool reloadFile(ScriptFile* f, std::vector<std::string>& done) {
  VM& V = g_vm;
  if (std::find(done.begin(), done.end(), f->path) != done.end()) return true;
  done.push_back(f->path);
  bool had = f->loaded;
  f->loaded = false;
  std::string err;
  f->failed = !compileAndRun(*f, &err);
  if (f->failed) {
    f->loaded = had && f->ref != LUA_NOREF;   // the old code keeps running
    return false;
  }
  int kept = 0;
  lua_State* L = V.L;
  for (auto& [id, in] : V.instances) {
    if (in.file != f) continue;
    kept++;
    // new default props appear; existing values stay
    lua_getref(L, in.self);
    lua_getfield(L, -1, "props");
    int props = lua_gettop(L);
    lua_getref(L, f->ref);
    lua_getfield(L, -1, "props");
    if (lua_istable(L, -1) && lua_istable(L, props)) {
      json d = toJson(L, -1);
      for (auto& [k, v] : d.items()) {
        lua_getfield(L, props, k.c_str());
        bool missing = lua_isnil(L, -1);
        lua_pop(L, 1);
        if (!missing) continue;
        pushJson(L, v);
        lua_setfield(L, props, k.c_str());
      }
    }
    lua_settop(L, props - 2);
  }
  std::vector<u32> ids;
  for (auto& [id, in] : V.instances)
    if (in.file == f) ids.push_back(id);
  for (u32 id : ids) runCallback(id, CB_RELOAD, 0);
  KLOG("[lua] reloaded %s%s", f->path.c_str(), kept ? strf(" (%d instance%s state)", kept, kept == 1 ? " kept its" : "s kept their").c_str() : "");
  if (f->abs.rfind(paths::project() + "/", 0) == 0 && engine().mode == Mode::Editor) typeCheck(f->path, true);   // types (script_types.cpp)
  // scripts that required it hold the old module: reload them too
  std::vector<ScriptFile*> deps;
  for (auto& [p, g] : V.files)
    if (std::find(g->deps.begin(), g->deps.end(), f->path) != g->deps.end()) deps.push_back(g.get());
  for (ScriptFile* g : deps) reloadFile(g, done);
  return true;
}

}  // namespace lua

// ---- public ---------------------------------------------------------------------------------------------------------
namespace script {
using namespace lua;

bool reload(const std::string& path) {
  VM& V = vm();
  if (!V.L) return false;
  if (V.depth > 0) {   // called from inside a script: later, outside any callback
    V.reloadQueued = true;
    V.reloadWhat = path;
    return true;
  }
  std::vector<std::string> done;
  bool ok = true;
  if (path.empty()) {
    std::vector<ScriptFile*> all;
    for (auto& [p, f] : V.files)
      if (f->loaded || !f->error.empty() || f->disabled) all.push_back(f.get());
    for (ScriptFile* f : all) ok &= reloadFile(f, done);
  } else {
    ScriptFile* f = getFile(path);
    ok = reloadFile(f, done);
  }
  return ok;
}

json run(const std::string& code, std::string* err) {
  VM& V = vm();
  lua_State* L = V.L;
  if (!L) return nullptr;
  lua_getref(L, V.repl);
  lua_State* T = lua_tothread(L, -1);
  lua_pop(L, 1);
  // the console's handy globals
  pushEntity(T, editorSelection());
  lua_setglobal(T, "selected");
  pushEntity(T, engine().players.empty() ? 0 : engine().players[0].entity);
  lua_setglobal(T, "player");
  std::string bc = compileSource("return " + code);   // an expression first, like the Lua REPL
  if (!bc.empty() && bc[0] == 0) bc = compileSource(code);
  if (luau_load(T, "=console", bc.data(), bc.size(), 0) != 0) {
    std::string m = lua_tostring(T, -1);
    lua_pop(T, 1);
    if (err) *err = m;
    return json{{"error", m}};
  }
  lua_xmove(T, L, 1);
  int top = lua_gettop(L) - 1;
  if (!call(L, 0, LUA_MULTRET, nullptr, 0, "console")) {
    std::string m = V.lastError;
    if (err) *err = m;
    return json{{"error", m}};
  }
  int n = lua_gettop(L) - top;
  json r;
  if (n == 1) r = toJson(L, -1);
  else if (n > 1) {
    r = json::array();
    for (int i = top + 1; i <= lua_gettop(L); i++) r.push_back(toJson(L, i));
  }
  lua_settop(L, top);
  return r;
}

void emit(const std::string& event, const json& args) {
  VM& V = vm();
  if (!V.L) return;
  json a = args.is_array() ? args : json::array({args});
  std::vector<int> ids;
  for (auto& l : V.listeners)
    if (l.event == event) ids.push_back(l.id);
  for (int id : ids) {
    auto it = std::find_if(V.listeners.begin(), V.listeners.end(), [&](auto& l) { return l.id == id && l.fn != LUA_NOREF; });
    if (it == V.listeners.end()) continue;
    Instance* in = instanceOf(it->owner);
    lua_getref(V.L, it->fn);
    for (auto& v : a) pushJson(V.L, v);
    call(V.L, (int)a.size(), 0, in ? in->file : nullptr, it->owner, event.c_str());
  }
}

json stats() {
  VM& V = vm();
  json files = json::array();
  std::vector<ScriptFile*> fs;
  for (auto& [p, f] : V.files) fs.push_back(f.get());
  std::sort(fs.begin(), fs.end(), [](auto* a, auto* b) { return a->path < b->path; });
  for (ScriptFile* f : fs) {
    int n = 0;
    for (auto& [id, in] : V.instances) n += in.file == f;
    std::string status = f->disabled ? "disabled" : !f->error.empty() ? "error" : f->loaded ? "ok" : "not loaded";
    files.push_back({{"path", f->path}, {"module", f->isModule}, {"instances", n}, {"ms", f->msAvg}, {"calls", f->calls},
                     {"kb", V.L ? lua_totalbytes(V.L, f->memcat) / 1024.0 : 0.0}, {"status", status}, {"error", f->error}});
  }
  return json{{"scripts", files}, {"instances", V.instances.size()}, {"msPerFrame", V.msAvg}, {"memoryKB", V.bytes / 1024.0},
              {"timers", V.timers.size()}, {"listeners", V.listeners.size()}, {"budget", V.budget}, {"budgetMs", V.budgetSeconds * 1000}};
}
// ---- declared settings (the inspector) ------------------------------------------------------------------------------
std::vector<PropSpec> declaredProps(const std::string& pathIn) {
  std::vector<PropSpec> r;
  VM& V = g_vm;
  if (!V.L) return r;
  ScriptFile* f = getFile(projectRel(pathIn));
  if (!ensureLoaded(f) || f->isModule || f->ref == LUA_NOREF) return r;
  lua_State* L = V.L;
  int top = lua_gettop(L);
  lua_getref(L, f->ref);
  lua_getfield(L, -1, "props");
  json defs = lua_istable(L, -1) ? toJson(L, -1) : json::object();
  lua_pop(L, 1);
  lua_getfield(L, -1, "propInfo");
  json info = lua_istable(L, -1) ? toJson(L, -1) : json::object();
  lua_settop(L, top);
  if (!defs.is_object()) return r;
  std::string src;   // the order the file lists them in
  readFile(f->abs, src);
  size_t at = src.find("props");
  auto pos = [&](const std::string& k) {
    for (size_t p = src.find(k, at == std::string::npos ? 0 : at); p != std::string::npos; p = src.find(k, p + 1)) {
      size_t e = src.find_first_not_of(" \t", p + k.size());
      bool word = (p == 0 || !(std::isalnum((unsigned char)src[p - 1]) || src[p - 1] == '_'));
      if (word && e != std::string::npos && src[e] == '=') return p;
    }
    return std::string::npos;
  };
  for (auto& [k, v] : defs.items()) {
    PropSpec p = propSpec(k, v);
    if (info.is_object() && info.contains(k) && info[k].is_object()) {
      const json& i = info[k];
      p.min = i.value("min", 0.0f);
      p.max = i.value("max", 0.0f);
      p.tip = i.value("tip", std::string());
      p.type = i.value("type", std::string());
      p.group = i.value("group", std::string());
      if (i.contains("options") && i["options"].is_array())
        for (auto& o : i["options"]) p.options.push_back(o.is_string() ? o.get<std::string>() : o.dump());
      if (!p.options.empty() && p.type.empty()) p.type = "enum";
    }
    r.push_back(std::move(p));
  }
  std::stable_sort(r.begin(), r.end(), [&](const PropSpec& a, const PropSpec& b) { return pos(a.name) < pos(b.name); });
  return r;
}

}  // namespace script

namespace lua {

// ---- timers, coroutines, events (the scheduling half; script_api.cpp has the rest of the API) -----------------------
static int resumeCo(lua_State* co, int nargs, u32 owner, ScriptFile* file) {   // returns the status
  VM& V = g_vm;
  bool outer = V.depth == 0;
  if (outer) {
    V.budgetLeft = V.budget;
    V.deadline = nowSeconds() + V.budgetSeconds;
    V.overBudget = false;
  }
  u32 po = V.current;
  ScriptFile* pf = V.currentFile;
  V.current = owner;
  V.currentFile = file;
  V.depth++;
  auto t0 = std::chrono::steady_clock::now();
  int st = lua_resume(co, nullptr, nargs);
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  V.depth--;
  V.current = po;
  V.currentFile = pf;
  if (V.depth == 0) V.msFrame += ms;
  if (file && V.depth == 0) file->msFrame += ms;
  if (st != LUA_OK && st != LUA_YIELD) {
    std::string msg = lua_isstring(co, -1) ? lua_tostring(co, -1) : "(error)";
    lua_Debug ar;
    if (lua_getinfo(co, 0, "sl", &ar) && ar.currentline > 0 && msg.find(':') == std::string::npos) msg = strf("%s:%d: ", ar.short_src, ar.currentline) + msg;
    reportError(file, msg);
  }
  return st;
}

static int l_spawn(lua_State* L) {   // spawn(fn, ...): runs fn as a coroutine now; wait(s) inside pauses it
  luaL_checktype(L, 1, LUA_TFUNCTION);
  int nargs = lua_gettop(L) - 1;
  lua_State* co = lua_newthread(L);
  lua_insert(L, 1);   // thread, fn, args
  lua_xmove(L, co, nargs + 1);
  VM& V = g_vm;
  resumeCo(co, nargs, V.current, V.currentFile);
  return 1;   // the thread
}
static int l_wait(lua_State* L) {   // wait(seconds) inside spawn()
  if (!lua_isyieldable(L)) luaL_error(L, "wait() pauses a coroutine: use it inside spawn(function() ... end)");
  VM& V = g_vm;
  double s = luaL_optnumber(L, 1, 0);
  Timer t;
  t.id = V.nextTimer++;
  t.owner = V.current;
  t.file = V.currentFile;
  t.due = V.clock + std::max(0.0, s);
  t.co = true;
  lua_pushthread(L);
  t.fn = lua_ref(L, -1);
  lua_pop(L, 1);
  V.timers.push_back(t);
  return lua_yield(L, 0);
}
static int addTimer(lua_State* L, bool repeat) {
  VM& V = g_vm;
  double s = luaL_checknumber(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  Timer t;
  t.id = V.nextTimer++;
  t.owner = V.current;
  t.file = V.currentFile;
  t.every = repeat ? std::max(0.001, s) : 0;
  t.due = V.clock + std::max(0.0, s);
  t.fn = lua_ref(L, 2);
  V.timers.push_back(t);
  lua_pushinteger(L, t.id);
  return 1;
}
static int l_after(lua_State* L) { return addTimer(L, false); }
static int l_every(lua_State* L) { return addTimer(L, true); }
static int l_cancel(lua_State* L) {
  int id = luaL_checkinteger(L, 1);
  for (auto& t : g_vm.timers)
    if (t.id == id) t.dead = true;
  return 0;
}
static int l_now(lua_State* L) {
  lua_pushnumber(L, g_vm.clock);
  return 1;
}
static int l_on(lua_State* L) {   // events.on(name, fn) -> id (dropped when its instance stops)
  VM& V = g_vm;
  Listener l;
  l.event = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  l.owner = V.current;
  l.fn = lua_ref(L, 2);
  l.id = V.nextListener++;
  V.listeners.push_back(l);
  lua_pushinteger(L, l.id);
  return 1;
}
static int l_off(lua_State* L) {
  int id = luaL_checkinteger(L, 1);
  for (auto& l : g_vm.listeners)
    if (l.id == id) unref(l.fn);
  std::erase_if(g_vm.listeners, [](auto& l) { return l.fn == LUA_NOREF; });
  return 0;
}
static int l_emit(lua_State* L) {   // events.emit(name, ...): every listener, now
  VM& V = g_vm;
  std::string ev = luaL_checkstring(L, 1);
  int nargs = lua_gettop(L) - 1;
  std::vector<int> ids;
  for (auto& l : V.listeners)
    if (l.event == ev) ids.push_back(l.id);
  int called = 0;
  for (int id : ids) {
    auto it = std::find_if(V.listeners.begin(), V.listeners.end(), [&](auto& l) { return l.id == id && l.fn != LUA_NOREF; });
    if (it == V.listeners.end()) continue;
    Instance* in = instanceOf(it->owner);
    u32 owner = it->owner;
    lua_getref(L, it->fn);
    for (int i = 2; i <= nargs + 1; i++) lua_pushvalue(L, i);
    call(L, nargs, 0, in ? in->file : nullptr, owner, ev.c_str());
    called++;
  }
  lua_pushinteger(L, called);
  return 1;
}

static void runTimers() {
  VM& V = g_vm;
  lua_State* L = V.L;
  size_t n = V.timers.size();
  for (size_t i = 0; i < n && i < V.timers.size(); i++) {
    if (V.timers[i].dead || V.clock < V.timers[i].due) continue;
    Timer t = V.timers[i];
    if (t.owner && !instanceOf(t.owner)) {   // its instance went away
      V.timers[i].dead = true;
      continue;
    }
    if (t.co) {
      V.timers[i].dead = true;
      lua_getref(L, t.fn);
      lua_State* co = lua_tothread(L, -1);
      lua_pop(L, 1);
      if (co && lua_status(co) == LUA_YIELD && !(t.file && t.file->disabled)) resumeCo(co, 0, t.owner, t.file);
      continue;
    }
    if (t.every > 0) V.timers[i].due = V.clock + t.every;
    else V.timers[i].dead = true;
    lua_getref(L, t.fn);
    call(L, 0, 0, t.file, t.owner, "timer");
  }
  for (auto& t : V.timers)
    if (t.dead) unref(t.fn);
  std::erase_if(V.timers, [](auto& t) { return t.dead; });
}

// ---- per frame --------------------------------------------------------------------------------------------------------
static void frame(double dt) {
  VM& V = g_vm;
  Engine& en = engine();
  if (!en.paused) V.clock += dt;
  runTimers();
  flushDestroy();
  // instances whose entity or script went away (deleted in the editor, behaviour changed, play stopped)
  static u64 n = 0;
  if (++n % 8 == 0 || !en.playing()) {
    std::vector<std::pair<u32, bool>> gone;
    for (auto& [id, in] : V.instances) {
      if (entityless(id)) continue;   // (autoloads and tools: script_tools.cpp keeps them)
      Entity* e = en.scene.get(id);
      Script* s = e ? e->get<Script>() : nullptr;
      bool ok = s && en.playing() && s->behaviour.size() > 4 && in.file->path == std::string_view(s->behaviour).substr(4);
      if (!ok) gone.push_back({id, e != nullptr});
    }
    for (auto [id, exists] : gone) destroyInstance(id, exists);
  }
  // hot reload: script files changed on disk
  static double nextPoll = 0;
  double now = nowSeconds();
  if (now >= nextPoll) {
    nextPoll = now + 0.25;
    std::vector<ScriptFile*> changed;
    for (auto& [p, f] : V.files) {
      if (!f->loaded && f->error.empty()) continue;   // never asked for
      i64 m = fileMTime(f->abs);
      if (m && m != f->mtime) changed.push_back(f.get());
    }
    std::vector<std::string> done;
    for (ScriptFile* f : changed) reloadFile(f, done);
    // the editor's selection: keep its Script props live in the inspector
    if (Instance* in = instanceOf(editorSelection()))
      if (Entity* e = en.scene.get(in->entity))
        if (Script* s = e->get<Script>()) syncPropsHook(*s);
  }
  if (V.reloadQueued) {
    V.reloadQueued = false;
    script::reload(V.reloadWhat);
  }
  apiFrame();
  uiFrame();   // (polishC) UI events to ui.on handlers (lua_ui.cpp)
  autoloadFrame(dt);   // entity-less scripts: autoloads while playing, active tools while editing (script_tools.cpp)
  // timing
  V.msAvg = V.msAvg * 0.9 + V.msFrame * 0.1;
  V.msFrame = 0;
  for (auto& [p, f] : V.files) {
    f->msAvg = f->msAvg * 0.9 + f->msFrame * 0.1;
    f->msFrame = 0;
  }
}

// ---- the Scripts panel ------------------------------------------------------------------------------------------------
static void panel() {
  VM& V = g_vm;
  Engine& en = engine();
  ImGui::Text("%d script instance%s | %.3f ms/frame | %s Luau memory", (int)V.instances.size(), V.instances.size() == 1 ? "" : "s", V.msAvg,
              fmtBytes((double)V.bytes).c_str());
  int b = (int)std::min<i64>(V.budget, 2000000000);
  ImGui::SetNextItemWidth(140);
  if (ImGui::InputInt("budget (steps per call)", &b, 100000, 1000000)) V.budget = std::max(1000, b);
  ImGui::SameLine();
  if (ImGui::Button("Reload all")) script::reload("");
  if (ImGui::BeginTable("scripts", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("script", ImGuiTableColumnFlags_WidthStretch, 3);
    ImGui::TableSetupColumn("inst", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 56);
    ImGui::TableSetupColumn("KB", ImGuiTableColumnFlags_WidthFixed, 56);
    ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthStretch, 4);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableHeadersRow();
    std::vector<ScriptFile*> fs;
    for (auto& [p, f] : V.files) fs.push_back(f.get());
    std::sort(fs.begin(), fs.end(), [](auto* a, auto* c) { return a->path < c->path; });
    for (ScriptFile* f : fs) {
      ImGui::PushID(f->path.c_str());
      int n = 0;
      for (auto& [id, in] : V.instances) n += in.file == f;
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(f->path.c_str());
      if (ImGui::IsItemHovered() && !f->help.empty()) ImGui::SetTooltip("%s", f->help.c_str());
      ImGui::TableNextColumn();
      ImGui::Text("%d", n);
      ImGui::TableNextColumn();
      ImGui::Text("%.3f", f->msAvg);
      ImGui::TableNextColumn();
      ImGui::Text("%.0f", lua_totalbytes(V.L, f->memcat) / 1024.0);
      ImGui::TableNextColumn();
      if (f->disabled) ImGui::TextColored(ImVec4(1, 0.45f, 0.3f, 1), "OFF: %s", f->error.c_str());
      else if (!f->error.empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "%s", f->error.c_str());
      else ImGui::TextDisabled(f->isModule ? "module" : f->loaded ? "ok" : "not loaded");
      if (ImGui::IsItemHovered() && !f->error.empty()) ImGui::SetTooltip("%s", f->error.c_str());
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("Reload")) script::reload(f->path);
      if (!f->isModule) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Attach") && en.scene.get(editorSelection())) runCommand("script.attach " + std::to_string(editorSelection()) + " " + f->path);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("add it to the selected entity");
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  // the selected entity's script and props
  if (Entity* e = en.scene.get(editorSelection()))
    if (Script* s = e->get<Script>(); s && s->behaviour.starts_with("lua:")) {
      ImGui::SeparatorText(("Selected: " + e->name).c_str());
      ImGui::TextDisabled("%s %s", s->behaviour.c_str(), instanceOf(e->id) ? "(running)" : "");
      static std::string text;
      static u32 shownFor = 0;
      static bool editing = false;
      if (shownFor != e->id || !editing) text = s->props.dump(2), shownFor = e->id;
      ImGui::InputTextMultiline("##props", &text, ImVec2(-1, 120));
      editing = ImGui::IsItemActive() || (editing && ImGui::IsItemFocused());
      if (ImGui::Button("Apply props")) {
        json j = json::parse(text, nullptr, false);
        if (j.is_object()) {
          if (!en.playing()) editorPushUndo("script props");
          s->props = j;
          if (Instance* in = instanceOf(e->id)) {   // into the running instance too
            lua_getref(V.L, in->self);
            pushProps(in->file, j);
            lua_setfield(V.L, -2, "props");
            lua_pop(V.L, 1);
          }
          editing = false;
        } else KWARN("props: not a JSON object");
      }
      ImGui::SameLine();
      if (ImGui::Button("Fill defaults")) runCommand("script.attach " + std::to_string(e->id) + " " + s->behaviour.substr(4));
    }
  // errors and the console
  if (!V.errorLog.empty() && ImGui::CollapsingHeader("Errors", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::BeginChild("errs", ImVec2(0, 90), true);
    for (auto it = V.errorLog.rbegin(); it != V.errorLog.rend(); ++it) ImGui::TextColored(ImVec4(1, 0.55f, 0.4f, 1), "%s", it->c_str());
    ImGui::EndChild();
    if (ImGui::SmallButton("Clear")) V.errorLog.clear();
  }
  static std::string line, out;
  ImGui::SetNextItemWidth(-60);
  bool go = ImGui::InputTextWithHint("##lua", "Luau: scene.find('Door'):send('open')", &line, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  if ((ImGui::Button("Run") || go) && !line.empty()) {
    std::string err;
    json r = script::run(line, &err);
    out = "> " + line + "\n" + (err.empty() ? r.dump() : "error: " + err);
    ImGui::SetKeyboardFocusHere(-1);
  }
  if (!out.empty()) ImGui::TextWrapped("%s", out.c_str());
}

// ---- commands ---------------------------------------------------------------------------------------------------------
static Entity* entArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  if (s == "selected" || s == "sel") return sc.get(editorSelection());
  return sc.find(s);
}
static json fail(const std::string& m) { return json{{"error", m}}; }

static const char* kTemplate = R"(-- %s: what this script does (this first comment is its help in the editor).
local %s = {
  props = { speed = 1 },   -- per-entity settings and state: saved with the scene, kept across hot reloads
}

function %s:start()
end

function %s:update(dt)
end

return %s
)";

static void registerCommands() {
  registerCommand("lua", "lua <code>: run Luau in the running scene (globals persist; `selected`, `player`). One pair of "
                         "double quotes round all of the code is removed (kctl adds them)", [](auto& a) {
    const std::string& line = commandLine();
    std::string code = line.size() > 4 ? line.substr(line.find("lua") + 4) : "";
    while (!code.empty() && (code.back() == ' ' || code.back() == '\n' || code.back() == '\r')) code.pop_back();
    if (code.size() >= 2 && code.front() == '"' && code.back() == '"') code = code.substr(1, code.size() - 2);
    if (code.empty() && a.size() > 1)
      for (size_t i = 1; i < a.size(); i++) code += (i > 1 ? " " : "") + a[i];
    if (code.empty()) return fail("lua <code>");
    if (!engine().playing()) editorPushUndo("lua");
    std::string err;
    json r = script::run(code, &err);
    return err.empty() ? r : fail(err);
  });
  registerCommand("script.list", "the loaded scripts: instances, ms per frame, memory, status, errors", [](auto&) { return script::stats(); });
  registerCommand("script.reload", "script.reload [path]: reload one script, or all of them", [](auto& a) {
    bool ok = script::reload(a.size() > 1 ? a[1] : "");
    json r = script::stats();
    r["ok"] = ok;
    return r;
  });
  registerCommand("script.errors", "recent script errors", [](auto&) {
    json r = json::array();
    for (auto& e : vm().errorLog) r.push_back(e);
    return r;
  });
  registerCommand("script.check", "script.check [path]: compile scripts (default: every .lua in scripts/) and report syntax errors", [](auto& a) {
    std::vector<std::string> files;
    if (a.size() > 1) files.push_back(a[1]);
    else
      for (auto& f : listDir(paths::projectFile("scripts")))
        if (f.ends_with(".lua") || f.ends_with(".luau")) files.push_back("scripts/" + f);
    json r = json::object();
    for (auto& f : files) {
      std::string src;
      if (!readFile(absPath(f), src)) { r[f] = "cannot read"; continue; }
      std::string bc = compileSource(src);
      r[f] = !bc.empty() && bc[0] == 0 ? json(f + bc.substr(1)) : json("ok");
      if (r[f] == "ok")   // and its types against the engine's API (script_types.cpp)
        if (json t = typeCheck(projectRel(f), true); !t.empty()) r["_types"][f] = t;
    }
    return r;
  });
  registerCommand("script.attach", "script.attach <entity> <path>: run a script on an entity (adds a Script, fills default props)", [](auto& a) {
    Entity* e = a.size() > 2 ? entArg(a[1]) : nullptr;
    if (!e) return fail("script.attach <entity> <scripts/x.lua>");
    std::string path = projectRel(a[2]);
    if (!fileExists(absPath(path))) return fail("no such file: " + path);
    Scene& sc = engine().scene;
    if (!engine().playing()) editorPushUndo("attach script");
    Script* s = e->get<Script>();
    if (!s) s = sc.add<Script>(e);
    if (s->behaviour != "lua:" + path && instanceOf(e->id)) destroyInstance(e->id, true);
    s->behaviour = "lua:" + path;
    s->started = false;
    std::string err;
    ScriptFile* f = loadFile(path, false, &err);
    if (f->loaded) {   // the defaults the editor can then change
      lua_State* L = vm().L;
      lua_getref(L, f->ref);
      lua_getfield(L, -1, "props");
      if (lua_istable(L, -1)) {
        json d = toJson(L, -1);
        if (!s->props.is_object()) s->props = json::object();
        for (auto& [k, v] : d.items())
          if (!s->props.contains(k)) s->props[k] = v;
      }
      lua_pop(L, 2);
    }
    return json{{"entity", e->id}, {"behaviour", s->behaviour}, {"props", s->props}, {"error", err}};
  });
  registerCommand("script.new", "script.new <Name>: a new script from the template (scripts/<name>.lua)", [](auto& a) {
    if (a.size() < 2) return fail("script.new <Name>");
    std::string name = a[1];
    std::string file = "scripts/" + name + ".lua";
    for (auto& c : file) c = (char)std::tolower((unsigned char)c);
    std::string abs = paths::projectFile(file);
    if (fileExists(abs)) return fail(file + " exists");
    const char* n = name.c_str();
    writeFile(abs, strf(kTemplate, n, n, n, n, n));
    return json{{"created", file}};
  });
  registerCommand("script.props", "script.props <entity> [key <json>]: a running script's props (or set one)", [](auto& a) {
    Entity* e = a.size() > 1 ? entArg(a[1]) : nullptr;
    Script* s = e ? e->get<Script>() : nullptr;
    if (!s) return fail("no Script on that entity");
    Instance* in = instanceOf(e->id);
    if (a.size() > 3) {
      json v = json::parse(a[3], nullptr, false);
      if (v.is_discarded()) v = a[3];
      if (in) {
        lua_State* L = vm().L;
        lua_getref(L, in->self);
        lua_getfield(L, -1, "props");
        lua_getfield(L, -1, a[2].c_str());
        int guide = lua_isnil(L, -1) ? 0 : lua_gettop(L);
        pushJson(L, v, guide);
        lua_setfield(L, -3, a[2].c_str());
        lua_pop(L, 3);
        syncInstance(*in, *s);
      } else s->props[a[2]] = v;
    } else if (in) syncInstance(*in, *s);
    return json{{"running", in != nullptr}, {"props", s->props}};
  });
  registerCommand("script.send", "script.send <entity> <method> [json args...]: call a method of an entity's script", [](auto& a) {
    Entity* e = a.size() > 2 ? entArg(a[1]) : nullptr;
    if (!e) return fail("script.send <entity> <method> [args]");
    lua_State* L = vm().L;
    int top = lua_gettop(L);
    for (size_t i = 3; i < a.size(); i++) {
      json v = json::parse(a[i], nullptr, false);
      pushJson(L, v.is_discarded() ? json(a[i]) : v);
    }
    bool ok = callMethod(e->id, a[2].c_str(), (int)a.size() - 3, 1);
    json r = ok ? toJson(L, -1) : json();
    lua_settop(L, top);
    return json{{"called", ok}, {"result", r}};
  });
  registerCommand("script.emit", "script.emit <event> [json args...]: an event for scripts (events.on)", [](auto& a) {
    if (a.size() < 2) return fail("script.emit <event> [args]");
    json args = json::array();
    for (size_t i = 2; i < a.size(); i++) {
      json v = json::parse(a[i], nullptr, false);
      args.push_back(v.is_discarded() ? json(a[i]) : v);
    }
    script::emit(a[1], args);
    return json("ok");
  });
  registerCommand("script.bench", "script.bench [frames]: time the behaviour dispatch of every Script entity as play runs it "
                                  "(update + lateUpdate, engine side included), min/median ms per frame", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    if (!en.playing()) return fail("play first");
    int frames = a.size() > 1 ? std::max(1, std::stoi(a[1])) : 200;
    std::vector<double> ms;
    int scripted = 0, lua = 0;
    double luaMs = 0;
    for (int f = 0; f < frames; f++) {
      VM& V = vm();
      double before = V.msFrame;
      auto t0 = std::chrono::steady_clock::now();
      std::vector<u32> ids;   // what Engine::updatePlay and physicsAfterStep do for behaviours, minus physics
      for (auto& [id, e] : sc.entities())
        if (e->get<Script>()) ids.push_back(id);
      std::sort(ids.begin(), ids.end());
      for (u32 id : ids) {
        Entity* e = sc.get(id);
        if (!e || !e->enabled || (en.simulates && !en.simulates(*e))) continue;
        Script* s = e->get<Script>();
        const Behaviour* b = findBehaviour(s->behaviour);
        if (!b) continue;
        if (!s->started) {
          s->started = true;
          if (b->start) b->start(sc, *e, *s);
        }
        if (b->update) b->update(sc, *e, *s, 1.0 / 60);
      }
      for (u32 id : ids) {
        Entity* e = sc.get(id);
        Script* s = e && e->enabled ? e->get<Script>() : nullptr;
        const Behaviour* b = s && s->started ? findBehaviour(s->behaviour) : nullptr;
        if (b && b->lateUpdate) b->lateUpdate(sc, *e, *s, 1.0 / 60);
      }
      ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      luaMs += V.msFrame - before;
      scripted = (int)ids.size();
    }
    for (auto& [id, in] : vm().instances) lua += in.file != nullptr;
    vm().msFrame = 0;
    std::sort(ms.begin(), ms.end());
    double med = ms[ms.size() / 2];
    return json{{"frames", frames}, {"scriptEntities", scripted}, {"luaInstances", lua}, {"minMs", ms.front()}, {"medianMs", med},
                {"luaMsPerFrame", luaMs / frames}, {"usPerEntity", scripted ? med * 1000 / scripted : 0.0}};
  });
  registerCommand("script.budget", "script.budget [steps] [ms]: the per-call budget (loop iterations + calls; wall-clock cap)", [](auto& a) {
    VM& V = vm();
    if (a.size() > 1) V.budget = std::max<i64>(1000, std::stoll(a[1]));
    if (a.size() > 2) V.budgetSeconds = std::max(0.001, std::stod(a[2]) / 1000);
    return json{{"steps", V.budget}, {"ms", V.budgetSeconds * 1000}};
  });
}

}  // namespace lua

// ---- registration ---------------------------------------------------------------------------------------------------
void registerScripting() {
  using namespace lua;
  VM& V = vm();
  V.L = lua_newstate(allocFn, &V);
  lua_State* L = V.L;
  lua_callbacks(L)->useratom = userAtom;   // before any string exists
  lua_callbacks(L)->interrupt = onInterrupt;
  dbg::init(L);   // (polishC) the script debugger's callbacks, commands and panel (script_debug.cpp)
  luaL_openlibs(L);   // base, coroutine, table, os (clock/date/time only), string, math, debug (info/traceback), utf8, bit32, buffer, vector
  lua_pushcfunction(L, errorHandler, "errorHandler");
  V.errHandler = lua_ref(L, -1);
  lua_pop(L, 1);
  static const luaL_Reg core[] = {{"spawn", l_spawn}, {"wait", l_wait}, {"require", requireModule}, {nullptr, nullptr}};
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  luaL_register(L, nullptr, core);
  lua_pop(L, 1);
  static const luaL_Reg timer[] = {{"after", l_after}, {"every", l_every}, {"cancel", l_cancel}, {"now", l_now}, {nullptr, nullptr}};
  luaL_register(L, "timer", timer);
  lua_pop(L, 1);
  static const luaL_Reg events[] = {{"on", l_on}, {"off", l_off}, {"emit", l_emit}, {nullptr, nullptr}};
  luaL_register(L, "events", events);
  lua_pop(L, 1);
  registerApi(L);
  registerToolGlobals(L);   // editor.*, autoload() (script_tools.cpp)
  registerExtraLibs(L);   // (parity1) tween, cursor, http; scene.tagged (script_extras.cpp)
  registerStoreLib(L);    // (parity2) store.* (store_lua.cpp)
  vgraph::registerLua(L); // (polishC) vgraph.trace (vgraph_editor.cpp)
  registerUiLib(L);       // (polishC) ui.set/get/on/emit... (lua_ui.cpp)
  luaL_sandbox(L);   // every library and the globals read-only from here on
  lua_State* T = lua_newthread(L);   // the console's environment
  luaL_sandboxthread(T);
  V.repl = lua_ref(L, -1);
  lua_pop(L, 1);

  setBehaviourResolver(resolveBehaviour);
  Script::syncProps = syncPropsHook;
  registerCommands();
  registerToolCommands();   // script.autoloads, script.tools, script.tool (script_tools.cpp)
  registerTypeCommands();   // script.defs, script.types (script_types.cpp)
  engine().addUpdateHook(frame);
  engine().addShutdownHook([] {
    VM& V = vm();
    if (!V.L) return;
    std::vector<u32> ids;
    for (auto& [id, in] : V.instances) ids.push_back(id);
    for (u32 id : ids) destroyInstance(id, false);
    Script::syncProps = nullptr;
    setBehaviourResolver(nullptr);
    lua_close(V.L);
    V.L = nullptr;
    V.files.clear();
    V.timers.clear();
    V.listeners.clear();
  });
  editorAddPanel("Scripts", panel);
  addons::registerAddons();    // (polishC) project add-ons: addon.* commands, the Add-ons panel (addons.cpp)
  registerLuauComponents();    // (polishC) their Luau components (script_components.cpp)
  mods::registerMods();        // (polishC) player mods: commands, the Mods page, the CPU watch (mods.cpp)
  vgraph::registerVGraph();    // (polishC) visual scripting: the panel, vgraph.* commands, templates (vgraph_*.cpp)
}

}  // namespace kosmos
