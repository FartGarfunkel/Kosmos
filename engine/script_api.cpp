// script_api.cpp: the engine API Luau scripts see (script.h lists it). Built on the reflection registry: any component,
// built in or from a game module, is reachable as e:get("Type.field") / e:component("Type").field with no new
// bindings. Positions are world space doubles (vec3 is a double vector), except an Entity's position/rotation, which are
// local to its parent like everywhere in the engine. Physics runs in the active frame; the API converts.
#include <SDL.h>

#include <algorithm>

#include "audio.h"
#include "graphics.h"
#include "physics_components.h"
#include "script_internal.h"

namespace kosmos::lua {

// ---- small helpers ----------------------------------------------------------------------------------------------------
static Scene& S() { return engine().scene; }
static WorldXf frameXf() { return S().activeFrame ? S().world(S().activeFrame) : WorldXf{}; }
static dvec3 toFrame(dvec3 w) { return frameXf().toLocal(w); }
static dvec3 fromFrame(dvec3 f) { return frameXf().toWorld(f); }
static vec3 dirToFrame(dvec3 d) { return vec3(glm::inverse(frameXf().rot) * d); }
static dvec3 dirFromFrame(vec3 d) { return frameXf().rot * dvec3(d); }
static double optField(lua_State* L, int t, const char* k, double def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
static bool optBool(lua_State* L, int t, const char* k, bool def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  bool v = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
static std::string optStr(lua_State* L, int t, const char* k, const std::string& def) {
  if (!lua_istable(L, t)) return def;
  lua_getfield(L, t, k);
  std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : def;
  lua_pop(L, 1);
  return v;
}
static void setNum(lua_State* L, const char* k, double v) {
  lua_pushnumber(L, v);
  lua_setfield(L, -2, k);
}

// ---- vectors (Luau's native vector, double precision) ----------------------------------------------------------------
void pushVec(lua_State* L, dvec3 v) { lua_pushvector(L, v.x, v.y, v.z); }
bool toVec(lua_State* L, int idx, dvec3& out) {
  if (const double* v = lua_tovector(L, idx)) {
    out = dvec3(v[0], v[1], v[2]);
    return true;
  }
  if (!lua_istable(L, idx)) return false;
  idx = lua_absindex(L, idx);
  lua_rawgeti(L, idx, 1);
  if (lua_isnumber(L, -1)) {
    out.x = lua_tonumber(L, -1);
    lua_rawgeti(L, idx, 2);
    lua_rawgeti(L, idx, 3);
    out.y = lua_tonumber(L, -2);
    out.z = lua_tonumber(L, -1);
    lua_pop(L, 3);
    return true;
  }
  lua_pop(L, 1);
  out = dvec3(optField(L, idx, "x", 0), optField(L, idx, "y", 0), optField(L, idx, "z", 0));
  return true;
}
dvec3 checkVec(lua_State* L, int idx) {
  dvec3 v;
  if (!toVec(L, idx, v)) luaL_typeerror(L, idx, "vec3");
  return v;
}
static int v_length(lua_State* L) { lua_pushnumber(L, glm::length(checkVec(L, 1))); return 1; }
static int v_normalized(lua_State* L) {
  dvec3 v = checkVec(L, 1);
  double l = glm::length(v);
  pushVec(L, l > 0 ? v / l : dvec3(0));
  return 1;
}
static int v_dot(lua_State* L) { lua_pushnumber(L, glm::dot(checkVec(L, 1), checkVec(L, 2))); return 1; }
static int v_cross(lua_State* L) { pushVec(L, glm::cross(checkVec(L, 1), checkVec(L, 2))); return 1; }
static int v_distance(lua_State* L) { lua_pushnumber(L, glm::distance(checkVec(L, 1), checkVec(L, 2))); return 1; }
static int v_lerp(lua_State* L) { pushVec(L, glm::mix(checkVec(L, 1), checkVec(L, 2), luaL_checknumber(L, 3))); return 1; }

// ---- quaternions (userdata, doubles) -----------------------------------------------------------------------------------
bool isQuat(lua_State* L, int idx) { return lua_touserdatatagged(L, idx, TAG_QUAT) != nullptr; }
void pushQuat(lua_State* L, dquat q) {
  void* p = lua_newuserdatataggedwithmetatable(L, sizeof(dquat), TAG_QUAT);
  memcpy(p, &q, sizeof q);
}
dquat checkQuat(lua_State* L, int idx) {
  if (void* p = lua_touserdatatagged(L, idx, TAG_QUAT)) {
    dquat q;
    memcpy(&q, p, sizeof q);
    return q;
  }
  dvec3 e;
  if (toVec(L, idx, e)) return dquat(glm::radians(e));   // euler degrees
  luaL_typeerror(L, idx, "quat");
}
static int q_new(lua_State* L) {
  if (lua_gettop(L) == 0) pushQuat(L, dquat(1, 0, 0, 0));
  else pushQuat(L, glm::normalize(dquat(luaL_checknumber(L, 1), luaL_checknumber(L, 2), luaL_checknumber(L, 3), luaL_checknumber(L, 4))));
  return 1;
}
static int q_euler(lua_State* L) {   // quat.euler(x, y, z) or quat.euler(vec3): degrees
  dvec3 e = lua_isnumber(L, 1) ? dvec3(luaL_checknumber(L, 1), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0)) : checkVec(L, 1);
  pushQuat(L, dquat(glm::radians(e)));
  return 1;
}
static int q_axisAngle(lua_State* L) {
  dvec3 a = checkVec(L, 1);
  double l = glm::length(a);
  pushQuat(L, glm::angleAxis(glm::radians(luaL_checknumber(L, 2)), l > 0 ? a / l : dvec3(0, 1, 0)));
  return 1;
}
static dquat lookRot(dvec3 fwd, dvec3 up) {
  if (glm::length2(fwd) < 1e-18) return dquat(1, 0, 0, 0);
  fwd = glm::normalize(fwd);
  if (std::abs(glm::dot(fwd, glm::normalize(up))) > 0.9999) up = std::abs(fwd.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  return glm::quatLookAt(fwd, glm::normalize(up));
}
static int q_lookAt(lua_State* L) {
  dvec3 up(0, 1, 0);
  if (!lua_isnoneornil(L, 2)) up = checkVec(L, 2);
  pushQuat(L, lookRot(checkVec(L, 1), up));
  return 1;
}
static int q_fromTo(lua_State* L) {
  dvec3 a = glm::normalize(checkVec(L, 1)), b = glm::normalize(checkVec(L, 2));
  pushQuat(L, glm::rotation(a, b));
  return 1;
}
static int q_mul(lua_State* L) {
  dquat a = checkQuat(L, 1);
  if (isQuat(L, 2)) pushQuat(L, glm::normalize(a * checkQuat(L, 2)));
  else pushVec(L, a * checkVec(L, 2));
  return 1;
}
static int q_eq(lua_State* L) {
  dquat a = checkQuat(L, 1), b = checkQuat(L, 2);
  lua_pushboolean(L, a == b);
  return 1;
}
static int q_tostring(lua_State* L) {
  dquat q = checkQuat(L, 1);
  dvec3 e = glm::degrees(glm::eulerAngles(q));
  lua_pushfstring(L, "quat(euler %.2f, %.2f, %.2f)", e.x, e.y, e.z);
  return 1;
}
static int q_inverse(lua_State* L) { pushQuat(L, glm::inverse(checkQuat(L, 1))); return 1; }
static int q_slerp(lua_State* L) { pushQuat(L, glm::slerp(checkQuat(L, 1), checkQuat(L, 2), luaL_checknumber(L, 3))); return 1; }
static int q_toEuler(lua_State* L) { pushVec(L, glm::degrees(glm::eulerAngles(checkQuat(L, 1)))); return 1; }
static int q_index(lua_State* L) {
  dquat q = checkQuat(L, 1);
  int atom = -1;
  lua_tostringatom(L, 2, &atom);
  switch (atom) {
    case A_w: lua_pushnumber(L, q.w); return 1;
    case A_x: lua_pushnumber(L, q.x); return 1;
    case A_y: lua_pushnumber(L, q.y); return 1;
    case A_z: lua_pushnumber(L, q.z); return 1;
    case A_forward: pushVec(L, q * dvec3(0, 0, -1)); return 1;
    case A_right: pushVec(L, q * dvec3(1, 0, 0)); return 1;
    case A_up: pushVec(L, q * dvec3(0, 1, 0)); return 1;
    case A_inverse: lua_pushcfunction(L, q_inverse, "inverse"); return 1;
    case A_slerp: lua_pushcfunction(L, q_slerp, "slerp"); return 1;
    case A_euler: lua_pushcfunction(L, q_toEuler, "euler"); return 1;
    default: luaL_error(L, "quat has no '%s' (w x y z forward right up inverse slerp euler)", lua_tostring(L, 2));
  }
}

// ---- entities ---------------------------------------------------------------------------------------------------------
void pushEntity(lua_State* L, u32 id) {
  if (!id) {
    lua_pushnil(L);
    return;
  }
  *static_cast<u32*>(lua_newuserdatataggedwithmetatable(L, sizeof(u32), TAG_ENTITY)) = id;
}
u32 toEntityId(lua_State* L, int idx) {
  if (u32* p = static_cast<u32*>(lua_touserdatatagged(L, idx, TAG_ENTITY))) return *p;
  if (lua_type(L, idx) == LUA_TNUMBER) return (u32)lua_tonumber(L, idx);
  if (lua_type(L, idx) == LUA_TSTRING) {
    Entity* e = S().find(lua_tostring(L, idx));
    return e ? e->id : 0;
  }
  return 0;
}
Entity* checkEntity(lua_State* L, int idx) {
  u32* p = static_cast<u32*>(lua_touserdatatagged(L, idx, TAG_ENTITY));
  u32 id = p ? *p : toEntityId(L, idx);
  Entity* e = S().get(id);
  if (!e) {
    if (!id) luaL_error(L, "expected an entity, got %s", luaL_typename(L, idx));
    luaL_error(L, "entity %u no longer exists", id);
  }
  return e;
}

void queueDestroy(u32 id) {
  auto& q = vm().pendingDestroy;
  if (std::find(q.begin(), q.end(), id) == q.end()) q.push_back(id);
}
void flushDestroy() {
  VM& V = vm();
  if (V.pendingDestroy.empty()) return;
  std::vector<u32> q = std::move(V.pendingDestroy);
  V.pendingDestroy.clear();
  for (u32 id : q) {
    if (!S().get(id)) continue;
    std::vector<u32> sub{id};   // the subtree's script instances stop first
    for (size_t i = 0; i < sub.size(); i++)
      if (Entity* e = S().get(sub[i])) sub.insert(sub.end(), e->children.begin(), e->children.end());
    for (u32 k : sub)
      if (instanceOf(k)) destroyInstance(k, true);
    S().destroy(id);
  }
}

// "up" at a world point: away from a planet's centre, or the flat world's y
static dvec3 localUp(dvec3 w) {
  Entity* f = S().get(S().activeFrame);
  Terrain* t = f ? f->get<Terrain>() : nullptr;
  WorldXf fx = frameXf();
  if (t && t->p.shape == TerrainShape::Sphere && glm::length2(w - fx.pos) > 1) return glm::normalize(w - fx.pos);
  return fx.rot * dvec3(0, 1, 0);
}

// the body that moves with an entity: keep physics in step when a script moves it
static void syncBody(Entity* e) {
  if (!S().playing) return;
  if (Character* c = engine().character(e->id, false)) {
    c->setPosition(e->pos);
    return;
  }
  BodyId b = entityBody(e);
  if (b != NO_BODY && e->parent == S().activeFrame) physics().setTransform(b, e->pos, e->rot);
}
static vec3 bodyVelocity(Entity* e) {
  if (Character* c = engine().character(e->id, false)) return c->velocity();
  BodyId b = entityBody(e);
  return b == NO_BODY ? vec3(0) : physics().velocity(b);
}

// ---- reflection: components and fields -------------------------------------------------------------------------------
struct CompRef {
  u32 entity;
  u32 type;   // index into compNames()
};
static std::vector<std::string>& compNames() {
  static std::vector<std::string> v;
  return v;
}
static u32 compIndex(const std::string& name) {
  auto& v = compNames();
  for (u32 i = 0; i < v.size(); i++)
    if (v[i] == name) return i;
  v.push_back(name);
  return (u32)v.size() - 1;
}
static void pushComponent(lua_State* L, u32 entity, const std::string& type) {
  auto* r = static_cast<CompRef*>(lua_newuserdatataggedwithmetatable(L, sizeof(CompRef), TAG_COMPONENT));
  r->entity = entity;
  r->type = compIndex(type);
}
static const Field* findField(const ComponentType* t, const char* name) {
  if (!t) return nullptr;
  for (auto& f : t->fields)
    if (f.name == name) return &f;
  return nullptr;
}
static void pushField(lua_State* L, void* comp, const Field& f) {
  void* p = f.ptr(comp);
  switch (f.type) {
    case FieldType::Bool: lua_pushboolean(L, *(bool*)p); break;
    case FieldType::Int: lua_pushnumber(L, *(int*)p); break;
    case FieldType::Float: lua_pushnumber(L, *(float*)p); break;
    case FieldType::Double:
    case FieldType::Angle: lua_pushnumber(L, *(double*)p); break;
    case FieldType::U64: {
      u64 v = *(u64*)p;
      if (v < (1ull << 53)) lua_pushnumber(L, (double)v);
      else lua_pushstring(L, std::to_string(v).c_str());
      break;
    }
    case FieldType::Vec3:
    case FieldType::Color: pushVec(L, dvec3(*(vec3*)p)); break;
    case FieldType::DVec3: pushVec(L, *(dvec3*)p); break;
    case FieldType::String: lua_pushstring(L, ((std::string*)p)->c_str()); break;
    case FieldType::Enum: {
      u8 v = *(u8*)p;
      if (f.enumNames.empty()) lua_pushnumber(L, v);
      else lua_pushstring(L, f.enumNames[std::min<size_t>(v, f.enumNames.size() - 1)].c_str());
      break;
    }
  }
}
static void setField(lua_State* L, Component* c, const Field& f, int idx) {
  void* p = f.ptr(c);
  switch (f.type) {
    case FieldType::Bool: *(bool*)p = lua_isboolean(L, idx) ? lua_toboolean(L, idx) : luaL_checknumber(L, idx) != 0; break;
    case FieldType::Int: *(int*)p = (int)luaL_checknumber(L, idx); break;
    case FieldType::Float: *(float*)p = (float)luaL_checknumber(L, idx); break;
    case FieldType::Double:
    case FieldType::Angle: *(double*)p = luaL_checknumber(L, idx); break;
    case FieldType::U64: *(u64*)p = lua_type(L, idx) == LUA_TSTRING ? std::stoull(lua_tostring(L, idx)) : (u64)luaL_checknumber(L, idx); break;
    case FieldType::Vec3:
    case FieldType::Color: *(vec3*)p = vec3(checkVec(L, idx)); break;
    case FieldType::DVec3: *(dvec3*)p = checkVec(L, idx); break;
    case FieldType::String: *(std::string*)p = luaL_checkstring(L, idx); break;
    case FieldType::Enum:
      if (lua_type(L, idx) == LUA_TSTRING) {
        std::string s = lua_tostring(L, idx);
        auto it = std::find(f.enumNames.begin(), f.enumNames.end(), s);
        if (it == f.enumNames.end()) {
          std::string all;
          for (auto& n : f.enumNames) all += (all.empty() ? "" : " ") + n;
          luaL_error(L, "%s: '%s' is not one of: %s", f.name.c_str(), s.c_str(), all.c_str());
        }
        *(u8*)p = (u8)(it - f.enumNames.begin());
      } else *(u8*)p = (u8)luaL_checknumber(L, idx);
      break;
  }
  c->onEdited(S(), f);
}
static void pushAllFields(lua_State* L, Component* c) {
  lua_newtable(L);
  if (const ComponentType* t = componentType(c->typeName()))
    for (auto& f : t->fields) {
      pushField(L, c, f);
      lua_setfield(L, -2, f.name.c_str());
    }
}
// "Type.field" -> component and field (errors name what is missing)
static Component* splitPath(lua_State* L, Entity* e, const char* path, const Field** field) {
  std::string s(path);
  auto dot = s.find('.');
  std::string type = s.substr(0, dot);
  Component* c = e->get(type);
  if (!c) {
    *field = nullptr;
    return nullptr;
  }
  if (dot == std::string::npos) {
    *field = nullptr;
    return c;
  }
  std::string fname = s.substr(dot + 1);
  *field = findField(componentType(type), fname.c_str());
  if (!*field) luaL_error(L, "%s has no field '%s'", type.c_str(), fname.c_str());
  return c;
}

static int c_index(lua_State* L) {
  auto* r = static_cast<CompRef*>(lua_touserdatatagged(L, 1, TAG_COMPONENT));
  Entity* e = S().get(r->entity);
  const std::string& type = compNames()[r->type];
  const char* k = luaL_checkstring(L, 2);
  if (!strcmp(k, "entity")) { pushEntity(L, e ? r->entity : 0); return 1; }
  if (!strcmp(k, "type")) { lua_pushstring(L, type.c_str()); return 1; }
  Component* c = e ? e->get(type) : nullptr;
  if (!c) luaL_error(L, "the %s component is gone (entity %u)", type.c_str(), r->entity);
  if (!strcmp(k, "fields")) { pushAllFields(L, c); return 1; }
  const Field* f = findField(componentType(type), k);
  if (!f) luaL_error(L, "%s has no field '%s'", type.c_str(), k);
  pushField(L, c, *f);
  return 1;
}
static int c_newindex(lua_State* L) {
  auto* r = static_cast<CompRef*>(lua_touserdatatagged(L, 1, TAG_COMPONENT));
  Entity* e = S().get(r->entity);
  const std::string& type = compNames()[r->type];
  Component* c = e ? e->get(type) : nullptr;
  if (!c) luaL_error(L, "the %s component is gone (entity %u)", type.c_str(), r->entity);
  const char* k = luaL_checkstring(L, 2);
  const Field* f = findField(componentType(type), k);
  if (!f) luaL_error(L, "%s has no field '%s'", type.c_str(), k);
  setField(L, c, *f, 3);
  return 0;
}
static int c_tostring(lua_State* L) {
  auto* r = static_cast<CompRef*>(lua_touserdatatagged(L, 1, TAG_COMPONENT));
  lua_pushfstring(L, "%s(entity %u)", compNames()[r->type].c_str(), r->entity);
  return 1;
}

// ---- Entity: properties ---------------------------------------------------------------------------------------------
static void pushInstanceField(lua_State* L, Entity* e, const char* field) {
  if (Instance* in = instanceOf(e->id)) {
    lua_getref(L, in->self);
    if (field) {
      lua_getfield(L, -1, field);
      lua_remove(L, -2);
    }
    return;
  }
  Script* s = e->get<Script>();
  if (field && s) pushJson(L, s->props);   // not running: a copy of its saved props
  else lua_pushnil(L);
}
static int e_index(lua_State* L) {
  Entity* e = checkEntity(L, 1);
  int atom = -1;
  const char* k = lua_tostringatom(L, 2, &atom);
  Scene& sc = S();
  switch (atom) {
    case A_id: lua_pushnumber(L, e->id); return 1;
    case A_name: lua_pushstring(L, e->name.c_str()); return 1;
    case A_enabled: lua_pushboolean(L, e->enabled); return 1;
    case A_parent: pushEntity(L, e->parent); return 1;
    case A_children:
      lua_createtable(L, (int)e->children.size(), 0);
      for (size_t i = 0; i < e->children.size(); i++) {
        pushEntity(L, e->children[i]);
        lua_rawseti(L, -2, (int)i + 1);
      }
      return 1;
    case A_position: pushVec(L, e->pos); return 1;
    case A_rotation: pushQuat(L, e->rot); return 1;
    case A_scale: pushVec(L, dvec3(e->scale)); return 1;
    case A_worldPosition: pushVec(L, sc.world(e).pos); return 1;
    case A_worldRotation: pushQuat(L, sc.world(e).rot); return 1;
    case A_framePosition: pushVec(L, toFrame(sc.world(e).pos)); return 1;
    case A_forward: pushVec(L, sc.world(e).rot * dvec3(0, 0, -1)); return 1;
    case A_right: pushVec(L, sc.world(e).rot * dvec3(1, 0, 0)); return 1;
    case A_up: pushVec(L, sc.world(e).rot * dvec3(0, 1, 0)); return 1;
    case A_velocity: pushVec(L, dirFromFrame(bodyVelocity(e))); return 1;
    case A_angularVelocity: {
      BodyId b = entityBody(e);
      pushVec(L, b == NO_BODY ? dvec3(0) : dirFromFrame(physics().angularVelocity(b)));
      return 1;
    }
    case A_mass: {
      BodyId b = entityBody(e);
      lua_pushnumber(L, b == NO_BODY ? 0.0 : physics().mass(b));
      return 1;
    }
    case A_grounded: {
      Character* c = engine().character(e->id, false);
      lua_pushboolean(L, c && c->onGround());
      return 1;
    }
    case A_script: pushInstanceField(L, e, nullptr); return 1;
    case A_props: pushInstanceField(L, e, "props"); return 1;
    case A_behaviour: {
      Script* s = e->get<Script>();
      lua_pushstring(L, s ? s->behaviour.c_str() : "");
      return 1;
    }
    case A_valid: lua_pushboolean(L, true); return 1;
    case A_components:
      lua_createtable(L, (int)e->comps.size(), 0);
      for (size_t i = 0; i < e->comps.size(); i++) {
        lua_pushstring(L, e->comps[i]->typeName());
        lua_rawseti(L, -2, (int)i + 1);
      }
      return 1;
    default: break;
  }
  luaL_error(L, "Entity has no property '%s' (see script.h; components: e:get(\"Type.field\"))", k ? k : "?");
}
static int e_newindex(lua_State* L) {
  Entity* e = checkEntity(L, 1);
  int atom = -1;
  const char* k = lua_tostringatom(L, 2, &atom);
  Scene& sc = S();
  switch (atom) {
    case A_name: e->name = luaL_checkstring(L, 3); sc.revision++; return 0;
    case A_enabled: e->enabled = lua_toboolean(L, 3); return 0;
    case A_parent: {
      u32 p = lua_isnil(L, 3) ? 0 : toEntityId(L, 3);
      if (p && !sc.get(p)) luaL_error(L, "parent: no such entity");
      sc.setParent(e->id, p, true);
      return 0;
    }
    case A_position: e->pos = checkVec(L, 3); syncBody(e); return 0;
    case A_rotation: e->rot = glm::normalize(checkQuat(L, 3)); syncBody(e); return 0;
    case A_scale: {
      dvec3 v;
      if (lua_isnumber(L, 3)) v = dvec3(lua_tonumber(L, 3));
      else v = checkVec(L, 3);
      e->scale = vec3(v);
      return 0;
    }
    case A_worldPosition: {
      WorldXf px = e->parent ? sc.world(e->parent) : WorldXf{};
      e->pos = px.toLocal(checkVec(L, 3));
      syncBody(e);
      return 0;
    }
    case A_worldRotation: {
      WorldXf px = e->parent ? sc.world(e->parent) : WorldXf{};
      e->rot = glm::normalize(glm::inverse(px.rot) * checkQuat(L, 3));
      syncBody(e);
      return 0;
    }
    case A_velocity: {
      vec3 v = dirToFrame(checkVec(L, 3));
      if (Character* c = engine().character(e->id, false)) c->setVelocity(v);
      else if (BodyId b = entityBody(e); b != NO_BODY) physics().setVelocity(b, v);
      return 0;
    }
    default: break;
  }
  luaL_error(L, "Entity property '%s' cannot be set", k ? k : "?");
}

// ---- Entity: methods (e:method(...)) ----------------------------------------------------------------------------------
static Entity* findBelow(Entity* e, const std::string& name) {
  for (u32 k : e->children)
    if (Entity* c = S().get(k)) {
      if (c->name == name) return c;
      if (Entity* d = findBelow(c, name)) return d;
    }
  return nullptr;
}
static int playClip(lua_State* L, const std::string& clip, int opts, u32 entity, const dvec3* pos);
static void pushTelemetry(lua_State* L, const VehicleTelemetry& t) {
  lua_newtable(L);
  setNum(L, "speed", t.speed);
  setNum(L, "kmh", t.speed * 3.6);
  setNum(L, "rpm", t.rpm);
  setNum(L, "gear", t.gear);
  setNum(L, "wheelsOnGround", t.wheelsOnGround);
  setNum(L, "throttle", t.throttle);
  setNum(L, "steer", t.steer);
}
static int e_namecall(lua_State* L) {
  int atom = -1;
  const char* m = lua_namecallatom(L, &atom);
  if (atom == A_isValid) {
    u32* p = static_cast<u32*>(lua_touserdatatagged(L, 1, TAG_ENTITY));
    lua_pushboolean(L, p && S().get(*p));
    return 1;
  }
  Entity* e = checkEntity(L, 1);
  Scene& sc = S();
  switch (atom) {
    case A_get: {
      const Field* f;
      Component* c = splitPath(L, e, luaL_checkstring(L, 2), &f);
      if (!c) lua_pushnil(L);
      else if (f) pushField(L, c, *f);
      else pushAllFields(L, c);
      return 1;
    }
    case A_set: {
      const Field* f;
      Component* c = splitPath(L, e, luaL_checkstring(L, 2), &f);
      if (!c) luaL_error(L, "set: %s has no component %s", e->name.c_str(), lua_tostring(L, 2));
      if (f) setField(L, c, *f, 3);
      else {   // e:set("Light", {intensity = 5, color = vec3(1, 0, 0)})
        luaL_checktype(L, 3, LUA_TTABLE);
        const ComponentType* t = componentType(c->typeName());
        lua_pushnil(L);
        while (lua_next(L, 3)) {
          if (const Field* ff = lua_type(L, -2) == LUA_TSTRING ? findField(t, lua_tostring(L, -2)) : nullptr) setField(L, c, *ff, lua_gettop(L));
          lua_pop(L, 1);
        }
      }
      return 0;
    }
    case A_has: lua_pushboolean(L, e->get(luaL_checkstring(L, 2)) != nullptr); return 1;
    case A_add: {
      std::string type = luaL_checkstring(L, 2);
      if (!componentType(type)) luaL_error(L, "add: no component type '%s'", type.c_str());
      Component* c = e->get(type);
      if (!c) c = sc.addComponent(e, type);
      if (c && lua_istable(L, 3)) {
        const ComponentType* t = componentType(type);
        lua_pushnil(L);
        while (lua_next(L, 3)) {
          if (const Field* ff = lua_type(L, -2) == LUA_TSTRING ? findField(t, lua_tostring(L, -2)) : nullptr) setField(L, c, *ff, lua_gettop(L));
          lua_pop(L, 1);
        }
      }
      if (c) pushComponent(L, e->id, type);
      else lua_pushnil(L);
      return 1;
    }
    case A_remove: {
      if (Component* c = e->get(luaL_checkstring(L, 2))) {
        if (dynamic_cast<Script*>(c) && instanceOf(e->id)) luaL_error(L, "remove: a script cannot remove a running Script (destroy the entity, or set its behaviour)");
        sc.removeComponent(e, c);
      }
      return 0;
    }
    case A_component: {
      std::string type = luaL_checkstring(L, 2);
      if (e->get(type)) pushComponent(L, e->id, type);
      else lua_pushnil(L);
      return 1;
    }
    case A_destroy: queueDestroy(e->id); return 0;
    case A_find: pushEntity(L, [&] { Entity* c = findBelow(e, luaL_checkstring(L, 2)); return c ? c->id : 0u; }()); return 1;
    case A_child: {
      int i = luaL_checkinteger(L, 2);
      pushEntity(L, i >= 1 && i <= (int)e->children.size() ? e->children[i - 1] : 0);
      return 1;
    }
    case A_setParent: {
      u32 p = lua_isnoneornil(L, 2) ? 0 : toEntityId(L, 2);
      sc.setParent(e->id, p, lua_isnoneornil(L, 3) ? true : lua_toboolean(L, 3));
      return 0;
    }
    case A_impulse:
    case A_force: {
      BodyId b = entityBody(e);
      vec3 v = dirToFrame(checkVec(L, 2));
      if (b != NO_BODY) atom == A_impulse ? physics().addImpulse(b, v) : physics().addForce(b, v);
      else if (Character* c = engine().character(e->id, false); c && atom == A_impulse) c->setVelocity(c->velocity() + v / 80.0f);
      lua_pushboolean(L, b != NO_BODY);
      return 1;
    }
    case A_drive: {
      Vehicle* v = e->get<Vehicle>();
      if (!v) luaL_error(L, "drive: '%s' has no Vehicle", e->name.c_str());
      v->drive((float)luaL_optnumber(L, 2, 0), (float)luaL_optnumber(L, 3, 0), (float)luaL_optnumber(L, 4, 0), (float)luaL_optnumber(L, 5, 0));
      return 0;
    }
    case A_vehicle: {
      Vehicle* v = e->get<Vehicle>();
      if (!v) lua_pushnil(L);
      else pushTelemetry(L, v->telemetry);
      return 1;
    }
    case A_motor: {   // e:motor("off"|"velocity"|"position", target): hinge deg/s or deg, slider m/s or m
      Joint* j = e->get<Joint>();
      if (!j) luaL_error(L, "motor: '%s' has no Joint", e->name.c_str());
      std::string mode = luaL_checkstring(L, 2);
      j->motor = mode == "velocity" ? MotorMode::Velocity : mode == "position" ? MotorMode::Position : MotorMode::Off;
      j->motorTarget = (float)luaL_optnumber(L, 3, 0);
      if (lua_isnumber(L, 4)) j->motorMaxForce = (float)lua_tonumber(L, 4);
      bool angular = j->type == JointType::Hinge || j->type == JointType::Cone;
      if (j->id != NO_JOINT) physics().setJointMotor(j->id, j->motor, j->motorTarget * (angular ? glm::radians(1.0f) : 1.0f));
      return 0;
    }
    case A_jointValue: {
      Joint* j = e->get<Joint>();
      lua_pushnumber(L, j ? j->value() : 0.0);
      return 1;
    }
    case A_send: {   // other:send("open", ...): a method of its script (nil if it has none)
      const char* method = luaL_checkstring(L, 2);
      int nargs = lua_gettop(L) - 2;
      for (int i = 3; i <= nargs + 2; i++) lua_pushvalue(L, i);
      if (!callMethod(e->id, method, nargs, 1)) lua_pushnil(L);
      return 1;
    }
    case A_play: {
      dvec3 p = sc.world(e).pos;
      return playClip(L, luaL_checkstring(L, 2), 3, e->id, &p);
    }
    case A_lookAt: {
      dvec3 target = lua_touserdatatagged(L, 2, TAG_ENTITY) ? sc.world(checkEntity(L, 2)).pos : checkVec(L, 2);
      WorldXf w = sc.world(e);
      dvec3 up = lua_isnoneornil(L, 3) ? localUp(w.pos) : checkVec(L, 3);
      WorldXf px = e->parent ? sc.world(e->parent) : WorldXf{};
      e->rot = glm::normalize(glm::inverse(px.rot) * lookRot(target - w.pos, up));
      syncBody(e);
      return 0;
    }
    case A_translate: {   // e:translate(v): by v in the parent's frame; e:translate(v, true): along its own axes
      dvec3 v = checkVec(L, 2);
      e->pos += lua_toboolean(L, 3) ? e->rot * v : v;
      syncBody(e);
      return 0;
    }
    case A_rotate: {   // e:rotate(axis, degrees[, world]): round its own axis (or the parent's with world = true)
      dvec3 a = checkVec(L, 2);
      double l = glm::length(a);
      dquat q = glm::angleAxis(glm::radians(luaL_checknumber(L, 3)), l > 0 ? a / l : dvec3(0, 1, 0));
      e->rot = glm::normalize(lua_toboolean(L, 4) ? q * e->rot : e->rot * q);
      syncBody(e);
      return 0;
    }
    case A_toWorld: pushVec(L, sc.world(e).toWorld(checkVec(L, 2))); return 1;
    case A_toLocal: pushVec(L, sc.world(e).toLocal(checkVec(L, 2))); return 1;
    case A_distance: {
      dvec3 p = lua_touserdatatagged(L, 2, TAG_ENTITY) ? sc.world(checkEntity(L, 2)).pos : checkVec(L, 2);
      lua_pushnumber(L, glm::distance(sc.world(e).pos, p));
      return 1;
    }
    default: break;
  }
  luaL_error(L, "Entity has no method '%s'", m ? m : "?");
}
static int e_eq(lua_State* L) {
  lua_pushboolean(L, toEntityId(L, 1) == toEntityId(L, 2));
  return 1;
}
static int e_tostring(lua_State* L) {
  u32 id = toEntityId(L, 1);
  Entity* e = S().get(id);
  lua_pushfstring(L, "Entity(%u '%s')", id, e ? e->name.c_str() : "<gone>");
  return 1;
}

// ---- JSON <-> Luau ----------------------------------------------------------------------------------------------------
void pushJson(lua_State* L, const json& j, int guide) {
  luaL_checkstack(L, 4, "json");
  if (guide) guide = lua_absindex(L, guide);
  switch (j.type()) {
    case json::value_t::null:
    case json::value_t::discarded: lua_pushnil(L); return;
    case json::value_t::boolean: lua_pushboolean(L, j.get<bool>()); return;
    case json::value_t::number_integer:
    case json::value_t::number_unsigned:
    case json::value_t::number_float: lua_pushnumber(L, j.get<double>()); return;
    case json::value_t::string: lua_pushstring(L, j.get_ref<const std::string&>().c_str()); return;
    case json::value_t::binary: lua_pushnil(L); return;
    case json::value_t::array: {
      bool nums = std::all_of(j.begin(), j.end(), [](auto& v) { return v.is_number(); });
      if (guide && nums && j.size() == 3 && lua_isvector(L, guide)) {
        pushVec(L, dvec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>()));
        return;
      }
      if (guide && nums && j.size() == 4 && isQuat(L, guide)) {
        pushQuat(L, glm::normalize(dquat(j[0].get<double>(), j[1].get<double>(), j[2].get<double>(), j[3].get<double>())));
        return;
      }
      lua_createtable(L, (int)j.size(), 0);
      for (size_t i = 0; i < j.size(); i++) {
        int g = 0;
        if (guide && lua_istable(L, guide)) {
          lua_rawgeti(L, guide, (int)i + 1);
          g = lua_isnil(L, -1) ? 0 : lua_gettop(L);
        }
        pushJson(L, j[i], g);
        if (guide && lua_istable(L, guide)) lua_remove(L, -2);
        lua_rawseti(L, -2, (int)i + 1);
      }
      return;
    }
    case json::value_t::object: {
      lua_createtable(L, 0, (int)j.size());
      for (auto& [k, v] : j.items()) {
        int g = 0;
        if (guide && lua_istable(L, guide)) {
          lua_getfield(L, guide, k.c_str());
          g = lua_isnil(L, -1) ? 0 : lua_gettop(L);
        }
        pushJson(L, v, g);
        if (guide && lua_istable(L, guide)) lua_remove(L, -2);
        lua_setfield(L, -2, k.c_str());
      }
      return;
    }
  }
}
static bool skippable(lua_State* L, int idx) {
  int t = lua_type(L, idx);
  return t == LUA_TFUNCTION || t == LUA_TTHREAD || t == LUA_TLIGHTUSERDATA || t == LUA_TBUFFER;
}
json toJson(lua_State* L, int idx, int depth) {
  idx = lua_absindex(L, idx);
  switch (lua_type(L, idx)) {
    case LUA_TBOOLEAN: return (bool)lua_toboolean(L, idx);
    case LUA_TNUMBER: {
      double d = lua_tonumber(L, idx);
      if (!std::isfinite(d)) return nullptr;
      if (d == std::floor(d) && std::abs(d) < 9007199254740992.0) return (i64)d;
      return d;
    }
    case LUA_TSTRING: {
      size_t n = 0;
      const char* s = lua_tolstring(L, idx, &n);
      return std::string(s, n);
    }
    case LUA_TVECTOR: {
      const double* v = lua_tovector(L, idx);
      return json::array({v[0], v[1], v[2]});
    }
    case LUA_TUSERDATA: {
      if (isQuat(L, idx)) {
        dquat q = checkQuat(L, idx);
        return json::array({q.w, q.x, q.y, q.z});
      }
      if (lua_touserdatatagged(L, idx, TAG_ENTITY)) return toEntityId(L, idx);
      if (auto* r = static_cast<CompRef*>(lua_touserdatatagged(L, idx, TAG_COMPONENT))) return compNames()[r->type];
      return nullptr;
    }
    case LUA_TTABLE: {
      if (depth > 32) return nullptr;
      luaL_checkstack(L, 4, "json");
      int n = lua_objlen(L, idx), count = 0;
      bool onlyStrings = true;
      lua_pushnil(L);
      while (lua_next(L, idx)) {
        count++;
        if (lua_type(L, -2) != LUA_TSTRING) onlyStrings = false;
        lua_pop(L, 1);
      }
      if (count == 0) return json::object();
      if (n == count && n > 0) {
        json a = json::array();
        for (int i = 1; i <= n; i++) {
          lua_rawgeti(L, idx, i);
          a.push_back(skippable(L, -1) ? json() : toJson(L, -1, depth + 1));
          lua_pop(L, 1);
        }
        return a;
      }
      (void)onlyStrings;
      json o = json::object();
      lua_pushnil(L);
      while (lua_next(L, idx)) {
        if (!skippable(L, -1)) {
          std::string key;
          if (lua_type(L, -2) == LUA_TSTRING) key = lua_tostring(L, -2);
          else if (lua_type(L, -2) == LUA_TNUMBER) {
            double d = lua_tonumber(L, -2);
            key = d == std::floor(d) ? std::to_string((i64)d) : std::to_string(d);
          }
          if (!key.empty()) o[key] = toJson(L, -1, depth + 1);
        }
        lua_pop(L, 1);
      }
      return o;
    }
    default: return nullptr;
  }
}
static int l_jsonEncode(lua_State* L) {
  json j = toJson(L, 1);
  std::string s = j.dump(lua_toboolean(L, 2) ? 2 : -1);
  lua_pushlstring(L, s.data(), s.size());
  return 1;
}
static int l_jsonDecode(lua_State* L) {
  json j = json::parse(luaL_checkstring(L, 1), nullptr, false);
  if (j.is_discarded()) luaL_error(L, "json.decode: not valid JSON");
  pushJson(L, j);
  return 1;
}

// ---- contact events -----------------------------------------------------------------------------------------------------
void pushContact(lua_State* L, const ContactEvent& ev) {
  lua_createtable(L, 0, 8);
  lua_pushstring(L, contactKindName(ev.kind));
  lua_setfield(L, -2, "kind");
  pushEntity(L, ev.userB && S().get((u32)ev.userB) ? (u32)ev.userB : 0);
  lua_setfield(L, -2, "other");
  pushVec(L, fromFrame(ev.point));
  lua_setfield(L, -2, "point");
  pushVec(L, dirFromFrame(ev.normal));
  lua_setfield(L, -2, "normal");
  setNum(L, "speed", ev.speed);
  setNum(L, "impulse", ev.impulse);
}

// ---- scene ------------------------------------------------------------------------------------------------------------
static u32 defaultParent() { return S().activeFrame && S().get(S().activeFrame) ? S().activeFrame : 0; }
static u32 parentArg(lua_State* L, int idx) { return lua_isnoneornil(L, idx) ? defaultParent() : toEntityId(L, idx); }
static void noCreateWhileStopping(lua_State* L) {
  if (vm().stopping) luaL_error(L, "entities cannot be created while play stops");
}
static int s_find(lua_State* L) {
  Entity* e = S().find(luaL_checkstring(L, 1));
  pushEntity(L, e ? e->id : 0);
  return 1;
}
static int s_get(lua_State* L) {
  u32 id = toEntityId(L, 1);
  pushEntity(L, S().get(id) ? id : 0);
  return 1;
}
static int s_create(lua_State* L) {   // scene.create(name[, localPos[, parent]]): parent defaults to the active frame
  noCreateWhileStopping(L);
  u32 parent = parentArg(L, 3);
  Entity* e = S().create(luaL_optstring(L, 1, "Entity"), S().get(parent) ? parent : 0);
  if (!lua_isnoneornil(L, 2)) e->pos = checkVec(L, 2);
  pushEntity(L, e->id);
  return 1;
}
static std::string assetPath(const std::string& name) {
  for (std::string p : {name, "prefabs/" + name + ".prefab.json", "prefabs/" + name, "assets/" + name})
    if (fileExists(paths::projectFile(p))) return paths::projectFile(p);
  if (fileExists(paths::root() + "/" + name)) return paths::root() + "/" + name;
  return "";
}
static int s_spawn(lua_State* L) {   // scene.spawn(prefabOrModel, localPos[, parent[, rot]]) -> its root entity
  noCreateWhileStopping(L);
  std::string name = luaL_checkstring(L, 1);
  if (name.find("..") != std::string::npos) luaL_error(L, "spawn: '%s' must be inside the project", name.c_str());
  dvec3 pos = lua_isnoneornil(L, 2) ? dvec3(0) : checkVec(L, 2);
  u32 parent = parentArg(L, 3);
  std::string path = assetPath(name);
  if (path.empty()) luaL_error(L, "spawn: no prefab or model '%s'", name.c_str());
  u32 id = 0;
  if (path.ends_with(".json")) {
    json pf;
    if (!loadJson(path, pf)) luaL_error(L, "spawn: cannot read %s", path.c_str());
    id = S().instantiate(pf, parent, pos);
  } else if (path.ends_with(".gltf") || path.ends_with(".glb")) {
    std::string stem = path.substr(path.find_last_of('/') + 1);
    Entity* e = S().create(stem.substr(0, stem.find('.')), parent);
    e->pos = pos;
    auto* mr = S().add<MeshRenderer>(e);
    mr->model = fileExists(assets().resolve(name)) ? name : projectRel(path);
    mr->resolve();
    id = e->id;
  } else luaL_error(L, "spawn: '%s' is not a prefab (.prefab.json) or a model (.gltf/.glb)", name.c_str());
  if (Entity* e = S().get(id); e && !lua_isnoneornil(L, 4)) e->rot = checkQuat(L, 4);
  pushEntity(L, id);
  return 1;
}
static int s_destroy(lua_State* L) {
  queueDestroy(checkEntity(L, 1)->id);
  return 0;
}
static int s_all(lua_State* L) {   // scene.all([componentType]) -> entities, by id
  const char* type = luaL_optstring(L, 1, nullptr);
  std::vector<u32> ids;
  for (auto& [id, e] : S().entities())
    if (!type || e->get(type)) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  lua_createtable(L, (int)ids.size(), 0);
  for (size_t i = 0; i < ids.size(); i++) {
    pushEntity(L, ids[i]);
    lua_rawseti(L, -2, (int)i + 1);
  }
  return 1;
}
static void pushHit(lua_State* L, u32 entity, dvec3 pos, dvec3 normal, double dist) {
  lua_createtable(L, 0, 4);
  pushEntity(L, S().get(entity) ? entity : 0);
  lua_setfield(L, -2, "entity");
  pushVec(L, pos);
  lua_setfield(L, -2, "position");
  pushVec(L, normal);
  lua_setfield(L, -2, "normal");
  setNum(L, "distance", dist);
}
static int s_raycast(lua_State* L) {   // everything drawn (terrain, grids, models, props): world space
  dvec3 o = checkVec(L, 1), d = checkVec(L, 2);
  if (glm::length2(d) < 1e-18) luaL_error(L, "raycast: zero direction");
  d = glm::normalize(d);
  dvec3 hit, n;
  u32 id = 0;
  if (!engine().raycastWorld(o, d, luaL_optnumber(L, 3, 1000), hit, n, id)) lua_pushnil(L);
  else pushHit(L, id, hit, n, glm::distance(o, hit));
  return 1;
}
static int s_player(lua_State* L) {
  int i = luaL_optinteger(L, 1, 1) - 1;
  auto& ps = engine().players;
  pushEntity(L, i >= 0 && i < (int)ps.size() ? ps[i].entity : 0);
  return 1;
}
static int s_selected(lua_State* L) {
  pushEntity(L, S().get(editorSelection()) ? editorSelection() : 0);
  return 1;
}
static int s_frame(lua_State* L) {
  pushEntity(L, defaultParent());
  return 1;
}
static int s_index(lua_State* L) {   // scene.time, scene.name, scene.playing
  std::string k = luaL_checkstring(L, 2);
  if (k == "time") lua_pushnumber(L, S().time);
  else if (k == "name") lua_pushstring(L, S().name.c_str());
  else if (k == "path") lua_pushstring(L, projectRel(S().path).c_str());
  else if (k == "playing") lua_pushboolean(L, S().playing);
  else lua_pushnil(L);
  return 1;
}

// ---- input ------------------------------------------------------------------------------------------------------------
static int padOf(lua_State* L, int idx, bool& active) {
  Engine& en = engine();
  int p = luaL_optinteger(L, idx, 1) - 1;
  int pad = p >= 0 && p < (int)en.players.size() ? en.players[p].pad : -1;
  active = pad >= 0 || en.gameInput;   // like the built-in controllers: not while typing in the editor
  return pad;
}
static int i_value(lua_State* L) {
  bool on;
  int pad = padOf(L, 2, on);
  lua_pushnumber(L, on ? actions().value(luaL_checkstring(L, 1), engine().input, pad) : 0.0);
  return 1;
}
static int i_down(lua_State* L) {
  bool on;
  int pad = padOf(L, 2, on);
  lua_pushboolean(L, on && actions().down(luaL_checkstring(L, 1), engine().input, pad));
  return 1;
}
static int i_pressed(lua_State* L) {
  bool on;
  int pad = padOf(L, 2, on);
  lua_pushboolean(L, on && actions().pressed(luaL_checkstring(L, 1), engine().input, pad));
  return 1;
}
static int i_axis(lua_State* L) {
  bool on;
  int pad = padOf(L, 3, on);
  lua_pushnumber(L, on ? actions().axis(luaL_checkstring(L, 1), luaL_checkstring(L, 2), engine().input, pad) : 0.0);
  return 1;
}
static int scancode(lua_State* L, int idx) {
  static std::unordered_map<std::string, int> cache;
  std::string n = luaL_checkstring(L, idx);
  auto it = cache.find(n);
  if (it != cache.end()) return it->second;
  int sc = SDL_GetScancodeFromName(n.c_str());
  if (sc <= 0 || sc >= 512) luaL_error(L, "input: no key named '%s'", n.c_str());
  cache[n] = sc;
  return sc;
}
static int i_key(lua_State* L) {
  int sc = scancode(L, 1);
  lua_pushboolean(L, engine().gameInput && engine().input.down(sc));
  return 1;
}
static int i_keyPressed(lua_State* L) {
  int sc = scancode(L, 1);
  lua_pushboolean(L, engine().gameInput && engine().input.pressed(sc));
  return 1;
}
static int mouseButton(lua_State* L) {
  if (lua_isnumber(L, 1)) return std::clamp((int)lua_tonumber(L, 1), 1, 7);
  std::string b = luaL_optstring(L, 1, "left");
  return b == "right" ? 3 : b == "middle" ? 2 : 1;
}
static int i_mouse(lua_State* L) {
  lua_pushboolean(L, engine().gameInput && engine().input.mouseDown(mouseButton(L)));
  return 1;
}
static int i_mousePressed(lua_State* L) {
  lua_pushboolean(L, engine().gameInput && engine().input.mousePressed(mouseButton(L)));
  return 1;
}
static int i_mouseDelta(lua_State* L) {
  vec2 d = engine().gameInput ? engine().input.mouseDelta : vec2(0);
  pushVec(L, dvec3(d.x, d.y, 0));
  return 1;
}
static int i_enabled(lua_State* L) {
  bool on;
  padOf(L, 1, on);
  lua_pushboolean(L, on);
  return 1;
}

// ---- physics (world space in and out; the simulation runs in the active frame) -----------------------------------------
static QueryFilter filterArg(lua_State* L, int idx) {
  QueryFilter f;
  if (!lua_istable(L, idx)) return f;
  lua_getfield(L, idx, "ignore");
  if (!lua_isnil(L, -1))
    if (Entity* e = S().get(toEntityId(L, -1))) f.ignore = entityBody(e);
  lua_pop(L, 1);
  f.sensors = optBool(L, idx, "sensors", false);
  lua_getfield(L, idx, "layers");
  if (lua_istable(L, -1)) {
    f.layers = 0;
    for (int i = 1;; i++) {
      lua_rawgeti(L, -1, i);
      if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        break;
      }
      std::string n = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
      for (int l = 1; l < (int)PhysLayer::Count; l++)
        if (n == physLayerName((PhysLayer)l)) f.layers |= layerBit((PhysLayer)l);
      lua_pop(L, 1);
    }
  }
  lua_pop(L, 1);
  return f;
}
static void pushRayHit(lua_State* L, const RayHit& h) { pushHit(L, (u32)h.user, fromFrame(h.pos), dirFromFrame(h.normal), h.dist); }
static int p_raycast(lua_State* L) {   // physics.raycast(origin, dir, maxDist[, {ignore=, layers=, sensors=}])
  dvec3 o = checkVec(L, 1), d = checkVec(L, 2);
  if (glm::length2(d) < 1e-18) luaL_error(L, "raycast: zero direction");
  RayHit h;
  if (physics().raycast(toFrame(o), glm::normalize(dirToFrame(d)), luaL_optnumber(L, 3, 1000), h, filterArg(L, 4))) pushRayHit(L, h);
  else lua_pushnil(L);
  return 1;
}
static int p_raycastAll(lua_State* L) {
  dvec3 o = checkVec(L, 1), d = checkVec(L, 2);
  std::vector<RayHit> hits;
  physics().raycastAll(toFrame(o), glm::normalize(dirToFrame(d)), luaL_optnumber(L, 3, 1000), hits, filterArg(L, 4));
  lua_createtable(L, (int)hits.size(), 0);
  for (size_t i = 0; i < hits.size(); i++) {
    pushRayHit(L, hits[i]);
    lua_rawseti(L, -2, (int)i + 1);
  }
  return 1;
}
static int p_sphereCast(lua_State* L) {   // physics.sphereCast(origin, radius, dir, maxDist[, filter])
  dvec3 o = checkVec(L, 1), d = checkVec(L, 3);
  RayHit h;
  if (physics().sphereCast(toFrame(o), (float)luaL_checknumber(L, 2), glm::normalize(dirToFrame(d)), luaL_optnumber(L, 4, 100), h, filterArg(L, 5))) pushRayHit(L, h);
  else lua_pushnil(L);
  return 1;
}
static int pushOverlaps(lua_State* L, const std::vector<RayHit>& hits) {
  lua_createtable(L, (int)hits.size(), 0);
  int n = 0;
  for (auto& h : hits)
    if (h.user && S().get((u32)h.user)) {
      pushEntity(L, (u32)h.user);
      lua_rawseti(L, -2, ++n);
    }
  return 1;
}
static int p_overlapSphere(lua_State* L) {   // -> the entities whose bodies touch the sphere
  std::vector<RayHit> hits;
  physics().overlapSphere(toFrame(checkVec(L, 1)), (float)luaL_checknumber(L, 2), hits, filterArg(L, 3));
  return pushOverlaps(L, hits);
}
static int p_overlapBox(lua_State* L) {   // physics.overlapBox(center, halfExtents[, rot[, filter]])
  std::vector<RayHit> hits;
  dquat r = lua_isnoneornil(L, 3) ? dquat(1, 0, 0, 0) : checkQuat(L, 3);
  physics().overlapBox(toFrame(checkVec(L, 1)), glm::inverse(frameXf().rot) * r, vec3(checkVec(L, 2)), hits, filterArg(L, 4));
  return pushOverlaps(L, hits);
}
static int p_gravity(lua_State* L) {
  dvec3 p = lua_isnoneornil(L, 1) ? dvec3(0) : checkVec(L, 1);
  pushVec(L, dirFromFrame(vec3(physics().gravityAt(toFrame(p)))));
  return 1;
}
static int p_layers(lua_State* L) {   // physics.setLayersCollide("Debris", "Character", false)
  auto layer = [&](int i) {
    std::string n = luaL_checkstring(L, i);
    for (int l = 1; l < (int)PhysLayer::Count; l++)
      if (n == physLayerName((PhysLayer)l)) return (PhysLayer)l;
    luaL_error(L, "no physics layer '%s'", n.c_str());
  };
  physics().setLayersCollide(layer(1), layer(2), lua_toboolean(L, 3));
  return 0;
}
static int p_impulse(lua_State* L) {
  Entity* e = checkEntity(L, 1);
  BodyId b = entityBody(e);
  if (b != NO_BODY) physics().addImpulse(b, dirToFrame(checkVec(L, 2)));
  lua_pushboolean(L, b != NO_BODY);
  return 1;
}

// ---- audio --------------------------------------------------------------------------------------------------------------
static int playClip(lua_State* L, const std::string& clip, int opts, u32 entity, const dvec3* pos) {
  PlayParams p;
  p.volume = (float)optField(L, opts, "volume", 1);
  p.pitch = (float)optField(L, opts, "pitch", 1);
  p.bus = audioBusOf(optStr(L, opts, "bus", "sfx"));
  p.loop = optBool(L, opts, "loop", false);
  p.minDistance = (float)optField(L, opts, "minDistance", p.minDistance);
  p.maxDistance = (float)optField(L, opts, "maxDistance", p.maxDistance);
  p.rolloff = (float)optField(L, opts, "rolloff", p.rolloff);
  p.reverb = (float)optField(L, opts, "reverb", p.reverb);
  p.delay = (float)optField(L, opts, "delay", 0);
  p.fadeIn = (float)optField(L, opts, "fadeIn", 0);
  if (lua_istable(L, opts)) {
    lua_getfield(L, opts, "position");
    dvec3 v;
    if (toVec(L, -1, v)) p.spatial = true, p.pos = v;
    lua_pop(L, 1);
    lua_getfield(L, opts, "entity");
    if (u32 id = toEntityId(L, -1); id && S().get(id)) p.spatial = true, p.entity = id;
    lua_pop(L, 1);
  }
  if (entity) p.spatial = true, p.entity = entity;
  if (pos && !p.entity) p.spatial = true, p.pos = *pos;
  p.spatial = optBool(L, opts, "spatial", p.spatial);
  lua_pushinteger(L, audio::play(clip, p));
  return 1;
}
static int a_play(lua_State* L) { return playClip(L, luaL_checkstring(L, 1), 2, 0, nullptr); }
static int a_stop(lua_State* L) { audio::stop(luaL_checkinteger(L, 1), (float)luaL_optnumber(L, 2, 0.03)); return 0; }
static int a_stopAll(lua_State* L) { audio::stopAll((float)luaL_optnumber(L, 1, 0.1), lua_toboolean(L, 2)); return 0; }
static int a_playing(lua_State* L) { lua_pushboolean(L, audio::isPlaying(luaL_checkinteger(L, 1))); return 1; }
static int a_volume(lua_State* L) { audio::setVolume(luaL_checkinteger(L, 1), (float)luaL_checknumber(L, 2)); return 0; }
static int a_pitch(lua_State* L) { audio::setPitch(luaL_checkinteger(L, 1), (float)luaL_checknumber(L, 2)); return 0; }
static int a_music(lua_State* L) {
  if (lua_isnoneornil(L, 1)) {
    lua_pushstring(L, audio::musicNow().c_str());
    return 1;
  }
  audio::music(luaL_checkstring(L, 1), (u32)luaL_optnumber(L, 3, 0), (float)luaL_optnumber(L, 2, 3.5));
  return 0;
}
static int a_bed(lua_State* L) { audio::bed(luaL_checkstring(L, 1), (float)luaL_optnumber(L, 2, 1)); return 0; }
static int a_ui(lua_State* L) { lua_pushinteger(L, audio::playUi(luaL_checkstring(L, 1), (float)luaL_optnumber(L, 2, 1))); return 1; }

// ---- terrain ------------------------------------------------------------------------------------------------------------
static Entity* terrainAt(dvec3 w) {
  Scene& sc = S();
  if (Entity* f = sc.get(sc.activeFrame); f && f->get<Terrain>()) return f;
  Entity* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>()) {
      if (t->p.shape == TerrainShape::Plane) return e.get();
      if (glm::distance(sc.world(e.get()).pos, w) < t->p.radius + t->p.maxHeight * 2) best = e.get();
    }
  return best;
}
static int t_edit(lua_State* L, EditKind kind, int posIdx, int opts) {
  dvec3 w = checkVec(L, posIdx);
  Entity* e = terrainAt(w);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t || !t->rt) luaL_error(L, "terrain: no terrain at that position");
  WorldXf xf = S().world(e);
  SdfEdit ed;
  ed.kind = kind;
  ed.center = xf.toLocal(w);
  ed.radius = (float)luaL_optnumber(L, posIdx + 1, 1.5);
  ed.normal = vec3(t->rt->upAt(ed.center));
  if (lua_type(L, posIdx + 2) == LUA_TSTRING) ed.material = (u8)std::max(1, materials().find(lua_tostring(L, posIdx + 2)));
  std::string shape = optStr(L, opts, "shape", "sphere");
  ed.shape = shape == "cube" ? BrushShape::Cube : shape == "cylinder" ? BrushShape::Cylinder : BrushShape::Sphere;
  ed.strength = (float)optField(L, opts, "strength", 1);
  std::string mat = optStr(L, opts, "material", "");
  if (!mat.empty()) ed.material = (u8)std::max(1, materials().find(mat));
  t->rt->edit(ed);
  lua_pushinteger(L, t->rt->editCount());
  return 1;
}
static int t_dig(lua_State* L) { return t_edit(L, EditKind::Dig, 1, 4); }        // terrain.dig(pos, radius[, nil, opts])
static int t_add(lua_State* L) { return t_edit(L, EditKind::Add, 1, 4); }        // terrain.add(pos, radius[, material, opts])
static int t_flatten(lua_State* L) { return t_edit(L, EditKind::Flatten, 1, 4); }
static int t_paint(lua_State* L) { return t_edit(L, EditKind::Paint, 1, 4); }
static int t_smooth(lua_State* L) { return t_edit(L, EditKind::Smooth, 1, 4); }
static int t_ground(lua_State* L) {   // terrain.ground(pos) -> the ground point under (or over) pos, and the up there
  dvec3 w = checkVec(L, 1);
  Entity* e = terrainAt(w);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t || !t->rt) return 0;
  WorldXf xf = S().world(e);
  dvec3 g = t->rt->groundBelow(xf.toLocal(w));
  pushVec(L, xf.toWorld(g));
  pushVec(L, xf.rot * t->rt->upAt(g));
  return 2;
}
static int t_density(lua_State* L) {
  dvec3 w = checkVec(L, 1);
  Entity* e = terrainAt(w);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  lua_pushnumber(L, t && t->rt ? t->rt->density(S().world(e).toLocal(w)) : 1.0);
  return 1;
}

// ---- files (project-relative; writes stay inside the project and never touch its native code) ---------------------------
static std::string safePath(lua_State* L, int idx, bool write) {
  std::string p = luaL_checkstring(L, idx);
  if (p.empty() || p[0] == '/' || p[0] == '~' || p.find('\\') != std::string::npos || p.find("..") != std::string::npos || p.find(':') != std::string::npos)
    luaL_error(L, "files: '%s' must be a relative path inside the project", p.c_str());
  if (write && (p.starts_with("game/") || p == "project.json")) luaL_error(L, "files: scripts cannot write '%s'", p.c_str());
  return paths::projectFile(p);
}
static int f_read(lua_State* L) {
  std::string s;
  if (readFile(safePath(L, 1, false), s)) lua_pushlstring(L, s.data(), s.size());
  else lua_pushnil(L);
  return 1;
}
static int f_write(lua_State* L) {
  std::string path = safePath(L, 1, true);
  size_t n = 0;
  const char* s = luaL_checklstring(L, 2, &n);
  if (n > (64u << 20)) luaL_error(L, "files.write: over 64 MB");
  lua_pushboolean(L, writeFile(path, std::string_view(s, n)));
  return 1;
}
static int f_exists(lua_State* L) {
  lua_pushboolean(L, fileExists(safePath(L, 1, false)));
  return 1;
}
static int f_list(lua_State* L) {
  auto v = listDir(safePath(L, 1, false));
  lua_createtable(L, (int)v.size(), 0);
  for (size_t i = 0; i < v.size(); i++) {
    lua_pushstring(L, v[i].c_str());
    lua_rawseti(L, -2, (int)i + 1);
  }
  return 1;
}

// ---- log, run, engine ---------------------------------------------------------------------------------------------------
static std::string joinArgs(lua_State* L) {
  std::string s;
  for (int i = 1; i <= lua_gettop(L); i++) {
    size_t n = 0;
    const char* t = luaL_tolstring(L, i, &n);
    s += (i > 1 ? " " : "") + std::string(t, n);
    lua_pop(L, 1);
  }
  return s;
}
static std::string who() {
  VM& V = vm();
  if (V.currentFile) return V.currentFile->path.substr(V.currentFile->path.find_last_of('/') + 1);
  return "console";
}
static int l_print(lua_State* L) {
  KLOG("[%s] %s", who().c_str(), joinArgs(L).c_str());
  return 0;
}
static int l_warn(lua_State* L) {
  KWARN("[%s] %s", who().c_str(), joinArgs(L).c_str());
  return 0;
}
// commands that could leave the sandbox (write files anywhere, start processes, quit): not from scripts
static bool commandAllowed(const std::string& name) {
  static const char* deny[] = {"quit", "run", "game.build", "restart", "project.open", "project.new", "project.export", "shot", "screenshot",
                               "scene.save", "scene.load", "prefab.save", "audio.capture", "audio.wav", "world.save", "net.server", "lua", "script.new"};
  for (auto* d : deny)
    if (name == d) return false;
  return true;
}
static int l_run(lua_State* L) {   // run("physics.debug on") -> the command's JSON as a value
  std::string line = luaL_checkstring(L, 1);
  auto w = splitWords(line);
  if (w.empty()) luaL_error(L, "run: empty command");
  if (!commandAllowed(w[0])) luaL_error(L, "run: '%s' is not available to scripts", w[0].c_str());
  json r = runCommand(line);
  pushJson(L, r);
  return 1;
}
static int eng_index(lua_State* L) {   // engine.dt, engine.time ...
  Engine& en = engine();
  std::string k = luaL_checkstring(L, 2);
  if (k == "dt") lua_pushnumber(L, en.dt);
  else if (k == "time") lua_pushnumber(L, en.time);
  else if (k == "frame") lua_pushnumber(L, (double)en.frame);
  else if (k == "fps") lua_pushnumber(L, en.fps);
  else if (k == "playing") lua_pushboolean(L, en.playing());
  else if (k == "paused") lua_pushboolean(L, en.paused);
  else if (k == "mode") lua_pushstring(L, en.mode == Mode::Editor ? "editor" : "game");
  else if (k == "project") lua_pushstring(L, paths::projectName().c_str());
  else if (k == "server") lua_pushboolean(L, en.server);
  else lua_pushnil(L);
  return 1;
}

// ---- engine events ------------------------------------------------------------------------------------------------------
void apiFrame() {
  Engine& en = engine();
  static bool first = true, wasPlaying = false;
  static std::string scenePath;
  static std::vector<u32> players;
  if (first) {
    first = false;
    wasPlaying = en.playing();
    scenePath = en.scene.path + "|" + en.scene.name;
  }
  if (en.playing() != wasPlaying) {
    wasPlaying = en.playing();
    script::emit(wasPlaying ? "play" : "stop");
  }
  // a load changes the scene's path or name and its structure (Scene::load bumps revision); a save-as only the path
  static u64 revision = 0;
  std::string sp = en.scene.path + "|" + en.scene.name;
  if (sp != scenePath) {
    scenePath = sp;
    if (en.scene.revision != revision) script::emit("sceneLoaded", json::array({projectRel(en.scene.path), en.scene.name}));
  }
  revision = en.scene.revision;
  players.resize(en.players.size(), 0);
  for (size_t i = 0; i < en.players.size(); i++)
    if (en.players[i].entity != players[i]) {
      players[i] = en.players[i].entity;
      if (players[i]) script::emit("playerSpawned", json::array({players[i], (int)i + 1}));
    }
}

// ---- registration -------------------------------------------------------------------------------------------------------
static void lib(lua_State* L, const char* name, const luaL_Reg* fns, lua_CFunction index = nullptr) {
  luaL_register(L, name, fns);
  if (index) {
    lua_newtable(L);
    lua_pushcfunction(L, index, name);
    lua_setfield(L, -2, "__index");
    lua_setreadonly(L, -1, true);
    lua_setmetatable(L, -2);
  }
  lua_pop(L, 1);
}
static void userdataMeta(lua_State* L, int tag, const char* name, std::initializer_list<std::pair<const char*, lua_CFunction>> fns) {
  lua_newtable(L);
  for (auto& [k, f] : fns) {
    lua_pushcfunction(L, f, k);
    lua_setfield(L, -2, k);
  }
  lua_pushstring(L, name);
  lua_setfield(L, -2, "__type");
  lua_pushstring(L, "locked");
  lua_setfield(L, -2, "__metatable");   // getmetatable() cannot reach (or change) the API
  lua_setreadonly(L, -1, true);
  lua_setuserdatametatable(L, tag);
}

void registerApi(lua_State* L) {
  // vectors: vec3(x, y, z) (the compiler's builtin), methods on every vector
  lua_pushcfunction(L, [](lua_State* L) -> int { pushVec(L, dvec3(luaL_optnumber(L, 1, 0), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0))); return 1; }, "vec3");
  lua_setglobal(L, "vec3");
  pushVec(L, dvec3(0));
  lua_newtable(L);
  static const luaL_Reg vmethods[] = {{"length", v_length}, {"normalized", v_normalized}, {"dot", v_dot}, {"cross", v_cross},
                                      {"distance", v_distance}, {"lerp", v_lerp}, {nullptr, nullptr}};
  lua_newtable(L);
  luaL_register(L, nullptr, vmethods);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_pop(L, 1);

  userdataMeta(L, TAG_QUAT, "quat", {{"__index", q_index}, {"__mul", q_mul}, {"__eq", q_eq}, {"__tostring", q_tostring}});
  userdataMeta(L, TAG_ENTITY, "Entity", {{"__index", e_index}, {"__newindex", e_newindex}, {"__namecall", e_namecall}, {"__eq", e_eq}, {"__tostring", e_tostring}});
  userdataMeta(L, TAG_COMPONENT, "Component", {{"__index", c_index}, {"__newindex", c_newindex}, {"__tostring", c_tostring}});

  static const luaL_Reg quatLib[] = {{"new", q_new}, {"euler", q_euler}, {"axisAngle", q_axisAngle}, {"lookAt", q_lookAt}, {"fromTo", q_fromTo}, {nullptr, nullptr}};
  luaL_register(L, "quat", quatLib);
  pushQuat(L, dquat(1, 0, 0, 0));
  lua_setfield(L, -2, "identity");
  lua_pop(L, 1);

  static const luaL_Reg sceneLib[] = {{"find", s_find}, {"get", s_get}, {"create", s_create}, {"spawn", s_spawn}, {"destroy", s_destroy}, {"all", s_all},
                                      {"raycast", s_raycast}, {"player", s_player}, {"selected", s_selected}, {"frame", s_frame}, {nullptr, nullptr}};
  lib(L, "scene", sceneLib, s_index);
  static const luaL_Reg inputLib[] = {{"value", i_value}, {"down", i_down}, {"pressed", i_pressed}, {"axis", i_axis}, {"key", i_key}, {"keyPressed", i_keyPressed},
                                      {"mouse", i_mouse}, {"mousePressed", i_mousePressed}, {"mouseDelta", i_mouseDelta}, {"enabled", i_enabled}, {nullptr, nullptr}};
  lib(L, "input", inputLib);
  static const luaL_Reg physLib[] = {{"raycast", p_raycast}, {"raycastAll", p_raycastAll}, {"sphereCast", p_sphereCast}, {"overlapSphere", p_overlapSphere},
                                     {"overlapBox", p_overlapBox}, {"gravity", p_gravity}, {"setLayersCollide", p_layers}, {"impulse", p_impulse}, {nullptr, nullptr}};
  lib(L, "physics", physLib);
  static const luaL_Reg audioLib[] = {{"play", a_play}, {"stop", a_stop}, {"stopAll", a_stopAll}, {"playing", a_playing}, {"volume", a_volume},
                                      {"pitch", a_pitch}, {"music", a_music}, {"bed", a_bed}, {"ui", a_ui}, {nullptr, nullptr}};
  lib(L, "audio", audioLib);
  static const luaL_Reg terrainLib[] = {{"dig", t_dig}, {"add", t_add}, {"flatten", t_flatten}, {"paint", t_paint}, {"smooth", t_smooth},
                                        {"ground", t_ground}, {"density", t_density}, {nullptr, nullptr}};
  lib(L, "terrain", terrainLib);
  static const luaL_Reg filesLib[] = {{"read", f_read}, {"write", f_write}, {"exists", f_exists}, {"list", f_list}, {nullptr, nullptr}};
  lib(L, "files", filesLib);
  static const luaL_Reg jsonLib[] = {{"encode", l_jsonEncode}, {"decode", l_jsonDecode}, {nullptr, nullptr}};
  lib(L, "json", jsonLib);
  static const luaL_Reg engineLib[] = {{nullptr, nullptr}};
  lib(L, "engine", engineLib, eng_index);
  static const luaL_Reg globals[] = {{"print", l_print}, {"log", l_print}, {"warn", l_warn}, {"run", l_run}, {nullptr, nullptr}};
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  luaL_register(L, nullptr, globals);
  lua_pop(L, 1);
}

}  // namespace kosmos::lua
