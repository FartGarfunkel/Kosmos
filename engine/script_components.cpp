// script_components.cpp: Luau components (MUST #23, add-ons' components/*.lua). A file declares a component type:
//     local Health = { component = "Health", help = "...", props = { hp = 100, regen = 1.5 }, propInfo = { ... } }
//     function Health:start() end   function Health:update(dt) end   function Health:stop() end
//     return Health
// The type is registered like a C++ one: its props are reflected fields (numbers, booleans, strings, vec3 / colours),
// so the Inspector edits them, scenes and prefabs save them, undo covers them and scripts read them (e:get("Health.hp")).
// While playing each component on an enabled entity runs as a script instance of its own (self.entity = its entity,
// self.props = the fields: what the script changes shows in the Inspector, what the Inspector changes reaches it).
// Types of every add-on are known (enabled or not), so a scene never loses their data; only enabled ones are offered
// in Add Component and run. Saving the file updates the type (fields come and go, values carried over by name).
#include <deque>

#include "addons.h"
#include "mods.h"
#include "script_internal.h"

namespace kosmos::lua {

namespace {
struct FieldSpec {
  std::string name;
  FieldType type = FieldType::Float;
  json def;
  float min = 0, max = 0;
  std::string tip, group, hint;
};
struct CompSpec {
  std::string name, path, addon, help, error;
  std::vector<FieldSpec> fields;
  bool enabled = false;
  i64 mtime = -1;
  bool registered = false;
  u32 index = 0;   // its place in g_specs (instance keys)
};
std::deque<CompSpec> g_specs;   // (stable addresses: components point at their spec for good)
u64 g_seen = 0;                 // addons::version() last synced
std::unordered_map<u64, u32> g_inst;   // (entity << 32 | spec index) -> its instance id
u32 g_nextId = kComponentIds;          // instance ids of components (entity ids stay below; tools/autoloads above)

struct Slot {
  bool b = false;
  int i = 0;
  float f = 0;
  vec3 v{0};
  std::string s;
};
json slotJson(const FieldSpec& f, const Slot& s) {
  switch (f.type) {
    case FieldType::Bool: return s.b;
    case FieldType::Int: return s.i;
    case FieldType::Vec3:
    case FieldType::Color: return json::array({s.v.x, s.v.y, s.v.z});
    case FieldType::String: return s.s;
    default: return s.f;
  }
}
void setSlot(const FieldSpec& f, Slot& s, const json& v) {
  switch (f.type) {
    case FieldType::Bool: s.b = v.is_boolean() ? v.get<bool>() : v.is_number() && v.get<double>() != 0; break;
    case FieldType::Int: s.i = v.is_number() ? v.get<int>() : 0; break;
    case FieldType::Vec3:
    case FieldType::Color:
      if (v.is_array() && v.size() >= 3) s.v = vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
      break;
    case FieldType::String: s.s = v.is_string() ? v.get<std::string>() : v.dump(); break;
    default: s.f = v.is_number() ? v.get<float>() : 0; break;
  }
}

struct LuauComponent : Component {
  CompSpec* spec;
  std::vector<Slot> slots;
  u64 edited = 1, pushed = 0;   // the Inspector (or an API) changed a field: pushed into the running instance
  explicit LuauComponent(CompSpec* s) : spec(s) {
    slots.resize(s->fields.size());
    for (size_t i = 0; i < s->fields.size(); i++) setSlot(s->fields[i], slots[i], s->fields[i].def);
  }
  const char* typeName() const override { return spec->name.c_str(); }
  void onEdited(Scene&, const Field&) override { edited++; }
  Slot& slot(size_t i) {
    if (slots.size() <= i) slots.resize(i + 1);
    return slots[i];
  }
  json props() const {
    json j = json::object();
    for (size_t i = 0; i < spec->fields.size() && i < slots.size(); i++) j[spec->fields[i].name] = slotJson(spec->fields[i], slots[i]);
    return j;
  }
  void setProps(const json& j) {
    for (size_t i = 0; i < spec->fields.size(); i++)
      if (j.is_object() && j.contains(spec->fields[i].name)) setSlot(spec->fields[i], slot(i), j[spec->fields[i].name]);
  }
};

void registerType(CompSpec& s) {
  ComponentType t{s.name, s.addon.rfind("mod ", 0) == 0 ? "Mod: " + s.addon.substr(4) : "Add-on: " + s.addon, s.help.empty() ? "A Luau component (" + s.path + ")" : s.help + "  (" + s.path + ")", {},
                  [sp = &s] { return std::make_unique<LuauComponent>(sp); }};
  for (size_t i = 0; i < s.fields.size(); i++) {
    Field f;
    f.name = s.fields[i].name;
    f.type = s.fields[i].type;
    f.min = s.fields[i].min;
    f.max = s.fields[i].max;
    f.tip = s.fields[i].tip;
    f.group = s.fields[i].group;
    f.hint = s.fields[i].hint;
    FieldType ft = f.type;
    f.ptr = [i, ft](void* o) -> void* {
      Slot& sl = static_cast<LuauComponent*>(static_cast<Component*>(o))->slot(i);
      switch (ft) {
        case FieldType::Bool: return &sl.b;
        case FieldType::Int: return &sl.i;
        case FieldType::Vec3:
        case FieldType::Color: return &sl.v;
        case FieldType::String: return &sl.s;
        default: return &sl.f;
      }
    };
    t.fields.push_back(f);
  }
  t.addable = s.enabled;
  registerComponentType(std::move(t));
  s.registered = true;
}

// read a component file: its name, help and fields (from props / propInfo, like a script's settings). false: the
// file changed but the scripts' own hot reload has not read it yet (its table is the old one): try again next time
bool readSpec(CompSpec& s) {
  i64 mt = fileMTime(paths::projectFile(s.path));
  std::string err;
  ScriptFile* f = loadFile(s.path, false, &err);
  if (f && f->ref != LUA_NOREF && f->mtime != mt) return false;
  s.mtime = mt;
  s.error.clear();
  if (!f || f->ref == LUA_NOREF) {
    s.error = err.empty() ? "does not load" : err;
    return true;
  }
  lua_State* L = vm().L;
  int top = lua_gettop(L);
  lua_getref(L, f->ref);
  std::string name = optStr(L, -1, "component", "");
  s.help = optStr(L, -1, "help", "");
  lua_settop(L, top);
  if (name.empty()) {   // the file's name: health_bar.lua -> HealthBar
    std::string st = s.path.substr(s.path.find_last_of('/') + 1);
    st = st.substr(0, st.find('.'));
    bool up = true;
    for (char c : st) {
      if (!isalnum((unsigned char)c)) {
        up = true;
        continue;
      }
      name += up ? (char)toupper((unsigned char)c) : c;
      up = false;
    }
  }
  if (const ComponentType* ct = componentType(name); ct && !s.registered && !ct->category.starts_with("Add-on: ") && !ct->category.starts_with("Mod: ")) {
    s.error = "'" + name + "' is a component Kosmos has already: give the file another `component` name";
    return true;
  }
  if (!s.name.empty() && s.name != name) s.registered = false;   // renamed: the old type stays for scenes that use it
  s.name = name;
  s.fields.clear();
  for (auto& p : script::declaredProps(s.path)) {
    FieldSpec fs;
    fs.name = p.name;
    fs.def = p.def;
    fs.min = p.min, fs.max = p.max, fs.tip = p.tip, fs.group = p.group;   // propInfo: a slider, a tooltip, a section
    if (p.type.rfind("asset:", 0) == 0 || p.type == "entityname") fs.hint = p.type;
    if (p.def.is_boolean()) fs.type = FieldType::Bool;
    else if (p.def.is_number()) fs.type = p.type == "int" ? FieldType::Int : FieldType::Float;
    else if (p.def.is_string()) fs.type = FieldType::String;
    else if (p.def.is_array() && p.def.size() == 3 && p.def[0].is_number()) fs.type = p.type == "color" ? FieldType::Color : FieldType::Vec3;
    else continue;   // (tables, entities: not fields)
    s.fields.push_back(fs);
  }
  return true;
}

// every add-on's component files: types made or brought up to date; existing components carry their values over
void sync(Scene& sc) {
  bool any = false;
  struct Source {   // add-ons' (enabled or not) and active player mods' components
    std::string name;
    bool enabled;
    std::vector<std::string> components;
    std::string id;
  };
  std::vector<Source> sources;
  for (auto& a : addons::list()) sources.push_back({a.name, a.enabled, a.components, a.id});
  for (auto& m : mods::list()) {
    std::vector<std::string> mine;
    for (auto& f : mods::files("components"))
      if (f.rfind("mods/" + m.id + "/", 0) == 0) mine.push_back(f);
    if (!mine.empty()) sources.push_back({"mod " + m.name, true, mine, m.id});
  }
  for (auto& a : sources)
    for (auto& path : a.components) {
      auto it = std::find_if(g_specs.begin(), g_specs.end(), [&](auto& s) { return s.path == path; });
      CompSpec* s = it == g_specs.end() ? &g_specs.emplace_back() : &*it;
      s->index = (u32)(s == &g_specs.back() && it == g_specs.end() ? g_specs.size() - 1 : s->index);
      bool fresh = s->path.empty();
      s->path = path;
      s->addon = a.name;
      bool changed = fresh || s->mtime != fileMTime(paths::projectFile(path)) || s->enabled != a.enabled;
      s->enabled = a.enabled;
      if (!changed) continue;
      std::vector<FieldSpec> old = s->fields;
      if ((fresh || s->mtime != fileMTime(paths::projectFile(path))) && !readSpec(*s)) continue;   // (the script reloads first)
      if (!s->error.empty()) {
        KWARN("%s: %s: %s", a.name.c_str(), path.c_str(), s->error.c_str());
        continue;
      }
      registerType(*s);
      any = true;
      // components made from the old field list: values by name into the new one
      for (auto& [id, e] : sc.entities())
        for (auto& c : e->comps)
          if (auto* lc = dynamic_cast<LuauComponent*>(c.get()); lc && lc->spec == s && !old.empty()) {
            json j = json::object();
            for (size_t i = 0; i < old.size() && i < lc->slots.size(); i++) j[old[i].name] = slotJson(old[i], lc->slots[i]);
            lc->slots.clear();
            lc->slots.resize(s->fields.size());
            for (size_t i = 0; i < s->fields.size(); i++) setSlot(s->fields[i], lc->slots[i], s->fields[i].def);
            lc->setProps(j);
            lc->edited++;
          }
    }
  for (auto& s : g_specs) {   // add-ons gone or switched off: not offered, not running (their data stays)
    bool present = false;
    for (auto& a : sources)
      for (auto& p : a.components) present |= p == s.path && a.enabled;
    if (!present && s.enabled) {
      s.enabled = false;
      if (s.registered) registerType(s);
      any = true;
    }
  }
  if (any) KLOG("Luau components: %d type%s from add-ons", (int)g_specs.size(), g_specs.size() == 1 ? "" : "s");
}

void stopAll() {
  for (auto& [k, id] : g_inst) destroyInstance(id, true);
  g_inst.clear();
}

void frame(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  static double nextCheck = 0;
  if (en.time >= nextCheck || addons::version() != g_seen) {   // (files saved: a second at most)
    nextCheck = en.time + 1.0;
    g_seen = addons::version();
    sync(sc);
  }
  if (!sc.playing) {
    if (!g_inst.empty()) stopAll();
    return;
  }
  lua_State* L = vm().L;
  if (!L) return;
  std::unordered_map<u64, bool> live;
  std::vector<std::pair<u32, LuauComponent*>> run;
  for (auto& [eid, e] : sc.entities()) {
    if (!e->enabled) continue;
    for (auto& c : e->comps) {
      auto* lc = dynamic_cast<LuauComponent*>(c.get());
      if (!lc || !lc->spec->enabled) continue;
      u64 key = (u64)eid << 32 | lc->spec->index;
      live[key] = true;
      run.push_back({eid, lc});
    }
  }
  for (auto it = g_inst.begin(); it != g_inst.end();) {   // components (or entities) gone: their stop()
    if (live.count(it->first)) {
      ++it;
      continue;
    }
    destroyInstance(it->second, true);
    it = g_inst.erase(it);
  }
  for (auto& [eid, lc] : run) {
    u64 key = (u64)eid << 32 | lc->spec->index;
    u32 id;
    auto it = g_inst.find(key);
    if (it == g_inst.end()) {   // a new instance: self = {entity, props}, then start()
      id = g_nextId++;
      if (g_nextId >= 0xFD000000u) g_nextId = kComponentIds;
      Instance* in = makeInstance(id, lc->spec->path, lc->props(), false);
      if (!in) continue;
      lua_getref(L, in->self);
      pushEntity(L, eid);
      lua_setfield(L, -2, "entity");
      lua_pop(L, 1);
      g_inst[key] = id;
      lc->pushed = lc->edited;
      instanceCallback(id, CB_START, 0);
    } else id = it->second;
    Instance* in = instanceOf(id);
    if (!in) continue;
    if (lc->pushed != lc->edited) {   // the Inspector changed a field: into self.props
      lua_getref(L, in->self);
      lua_getfield(L, -1, "props");
      if (lua_istable(L, -1))
        for (json pj = lc->props(); auto& [k, v] : pj.items()) {
          pushJson(L, v, 0);
          lua_setfield(L, -2, k.c_str());
        }
      lua_pop(L, 2);
      lc->pushed = lc->edited;
    }
    lua_pushnumber(L, en.paused ? 0.0 : dt);
    instanceCallback(id, CB_UPDATE, 1);
    if ((in = instanceOf(id))) {   // what the script changed: into the fields (the Inspector, e:get, saves while playing)
      lua_getref(L, in->self);
      lua_getfield(L, -1, "props");
      if (lua_istable(L, -1)) lc->setProps(toJson(L, -1));
      lua_pop(L, 2);
    }
  }
}
}  // namespace

void syncLuauComponents() { sync(engine().scene); }

void registerLuauComponents() {
  g_seen = addons::version();
  sync(engine().scene);   // now, before any scene loads (a type unknown at load would drop that component's data)
  engine().addUpdateHook(frame);
  registerCommand("addon.components", "addon.components: the Luau component types add-ons declare (name, file, fields, enabled, errors)", [](auto&) {
    sync(engine().scene);
    json r = json::array();
    for (auto& s : g_specs) {
      json fs = json::array();
      for (auto& f : s.fields) fs.push_back({{"name", f.name}, {"default", f.def}});
      r.push_back({{"component", s.name}, {"file", s.path}, {"addon", s.addon}, {"enabled", s.enabled}, {"fields", fs}, {"error", s.error}});
    }
    return r;
  });
}

}  // namespace kosmos::lua
