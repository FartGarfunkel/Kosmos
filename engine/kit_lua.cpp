// kit_lua.cpp: the gameplay kits in Luau. Components are already reachable through reflection (e:get("Health.current"),
// e:set("Inventory.size", 30)); these libraries add the operations, and kit events reach scripts:
//   function Guard:hurt(attacker, args) end      -- the entity's own script: method named like the event
//   events.on("died", function(entity, killer, args) end)
// Libraries (positions are world vec3; inventory slots are 0-based, like the UI and the console):
//   health.damage(e, amount[, {type, source, zone, knockback, point, dir, pierce, ignoreArmour}]) -> dealt
//     .heal(e, n) .kill(e[, source]) .revive(e[, fraction]) .get(e) -> {current, max, dead, armour}
//     .explode(pos[, {radius, damage, impulse, dig, source, type}]) -> hurt  .hitscan(origin, dir[, max[, ignore]]) -> hit
//   items.give(e, id[, n]) .take(e, idOrTag[, n]) .count(e, idOrTag) .list(e) .def(id) .use(e, slot) .equip(e, slot)
//     .unequip(e, slotName) .drop(e, slot[, n]) -> pickup .spawn(id, n, pos) -> pickup .move(from, i, to, j[, n])
//     .craft(e, recipe[, times]) -> ok, why  .canCraft(e, recipe) -> ok, missing  .recipes([station]) .open(container[, player])
//   stats.get(e, stat[, default]) .base(e, stat, v) .mod(e, stat, "add"|"pct"|"set", v[, secs[, source]]) .unmod(e, source)
//     .explain(e, stat) .effect(e, id[, secs[, level[, source]]]) .clear(e[, id]) .effectTime(e, id)
//   dice.roll(expr[, stream]) -> total, rolls, text  .d20([modifier[, advantage]]) .seed([n])
//   ai.action(name, fn(entity, ports, first, dt) -> "running"|"success"|"failure"|bool[, {portNames}])
//     .condition(name, fn(entity, ports) -> bool[, {portNames}]) .get(e, key) .set(e, key, v) .target(e) .noise(pos, r[, source[, kind]])
//     .canSee(a, b) .hostile(a, b) .faction(e)
//   water.at(pos) -> {inWater, depth, surface, up, flow, density, volume}
//   interact.target([player]) -> entity  .use(user, target) -> ok, why
//   kit.send(name, entity[, other[, args]]) .floatText(pos, text[, colour vec3[, seconds]])
#include "kit_internal.h"
#include "script_internal.h"

namespace kosmos {
using namespace kiti;
using namespace kosmos::lua;

namespace kiti {
void luaSend(Scene& sc, const kit::Event& ev) {
  (void)sc;
  lua_State* L = lua::L();
  if (!L) return;
  if (ev.entity && instanceOf(ev.entity)) {
    pushEntity(L, ev.other);
    pushJson(L, ev.args);
    callMethod(ev.entity, ev.name.c_str(), 2, 0);
  }
  VM& V = vm();
  std::vector<int> ids;
  for (auto& l : V.listeners)
    if (l.event == ev.name) ids.push_back(l.id);
  for (int id : ids) {
    auto it = std::find_if(V.listeners.begin(), V.listeners.end(), [&](auto& l) { return l.id == id && l.fn != LUA_NOREF; });
    if (it == V.listeners.end()) continue;
    Instance* in = instanceOf(it->owner);
    u32 owner = it->owner;
    lua_getref(L, it->fn);
    pushEntity(L, ev.entity);
    pushEntity(L, ev.other);
    pushJson(L, ev.args);
    call(L, 3, 0, in ? in->file : nullptr, owner, ev.name.c_str());
  }
}
}  // namespace kiti

namespace {
Scene& SC() { return engine().scene; }
u32 ent(lua_State* L, int i) {
  u32 id = toEntityId(L, i);
  if (!id) luaL_error(L, "expected an entity (Entity, id or name)");
  return id;
}
int pushOk(lua_State* L, bool ok, const std::string& why = "") {
  lua_pushboolean(L, ok);
  if (ok || why.empty()) return 1;
  lua_pushstring(L, why.c_str());
  return 2;
}

// ---- health -------------------------------------------------------------------------------------------------------------------
int h_damage(lua_State* L) {
  u32 t = ent(L, 1);
  DamageInfo d;
  d.amount = (float)luaL_checknumber(L, 2);
  if (lua_istable(L, 3)) {
    d.type = optStr(L, 3, "type", d.type);
    d.zone = optStr(L, 3, "zone", "");
    d.knockback = (float)optField(L, 3, "knockback", 0);
    d.pierce = (float)optField(L, 3, "pierce", 0);
    d.ignoreArmour = optBool(L, 3, "ignoreArmour", false);
    d.ignoreInvuln = optBool(L, 3, "ignoreInvuln", false);
    lua_getfield(L, 3, "source");
    if (!lua_isnil(L, -1)) d.source = toEntityId(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 3, "point");
    dvec3 v;
    if (toVec(L, -1, v)) d.point = v, d.hasPoint = true;
    lua_pop(L, 1);
    lua_getfield(L, 3, "dir");
    if (toVec(L, -1, v)) d.dir = vec3(v);
    lua_pop(L, 1);
  } else if (lua_isstring(L, 3)) d.type = lua_tostring(L, 3);
  lua_pushnumber(L, kit::damage(SC(), t, d));
  return 1;
}
int h_heal(lua_State* L) {
  lua_pushnumber(L, kit::heal(SC(), ent(L, 1), (float)luaL_checknumber(L, 2), toEntityId(L, 3)));
  return 1;
}
int h_kill(lua_State* L) {
  kit::kill(SC(), ent(L, 1), toEntityId(L, 2));
  return 0;
}
int h_revive(lua_State* L) {
  kit::revive(SC(), ent(L, 1), (float)luaL_optnumber(L, 2, 1));
  return 0;
}
int h_get(lua_State* L) {
  Entity* e = SC().get(ent(L, 1));
  Health* h = e ? e->get<Health>() : nullptr;
  if (!h) return 0;
  pushJson(L, json{{"current", h->current}, {"max", h->max}, {"dead", h->dead}, {"armour", h->armour + statOr(SC(), e->id, "armour", 0)}, {"fraction", h->fraction()}});
  return 1;
}
int h_explode(lua_State* L) {
  dvec3 p = checkVec(L, 1);
  ExplodeOpts o;
  if (lua_istable(L, 2)) {
    o.radius = (float)optField(L, 2, "radius", o.radius);
    o.damage = (float)optField(L, 2, "damage", o.damage);
    o.impulse = (float)optField(L, 2, "impulse", o.impulse);
    o.dig = (float)optField(L, 2, "dig", 0);
    o.type = optStr(L, 2, "type", o.type);
    o.sound = optBool(L, 2, "sound", true);
    o.selfDamage = optBool(L, 2, "selfDamage", false);
    lua_getfield(L, 2, "source");
    if (!lua_isnil(L, -1)) o.source = toEntityId(L, -1);
    lua_pop(L, 1);
  }
  lua_pushinteger(L, kit::explode(SC(), p, o));
  return 1;
}
int h_hitscan(lua_State* L) {
  ActorHit h;
  if (!kit::hitscan(SC(), checkVec(L, 1), checkVec(L, 2), luaL_optnumber(L, 3, 100), h, toEntityId(L, 4))) return 0;
  lua_newtable(L);
  pushEntity(L, h.entity);
  lua_setfield(L, -2, "entity");
  pushVec(L, h.point);
  lua_setfield(L, -2, "point");
  pushVec(L, h.normal);
  lua_setfield(L, -2, "normal");
  setNum(L, "dist", h.dist);
  lua_pushstring(L, h.zone.c_str());
  lua_setfield(L, -2, "zone");
  lua_pushboolean(L, h.actor);
  lua_setfield(L, -2, "actor");
  return 1;
}

// ---- items ----------------------------------------------------------------------------------------------------------------------
int i_give(lua_State* L) {
  lua_pushinteger(L, items::give(SC(), ent(L, 1), luaL_checkstring(L, 2), (int)luaL_optinteger(L, 3, 1)));
  return 1;
}
int i_take(lua_State* L) {
  lua_pushinteger(L, items::take(SC(), ent(L, 1), luaL_checkstring(L, 2), (int)luaL_optinteger(L, 3, 1)));
  return 1;
}
int i_count(lua_State* L) {
  lua_pushinteger(L, items::count(SC(), ent(L, 1), luaL_optstring(L, 2, "")));
  return 1;
}
int i_list(lua_State* L) {
  Entity* e = SC().get(ent(L, 1));
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  json a = json::array();
  if (inv)
    for (int i = 0; i < (int)inv->slots.size(); i++)
      if (!inv->slots[i].empty()) a.push_back(json{{"slot", i}, {"id", inv->slots[i].id}, {"n", inv->slots[i].n}, {"wear", inv->slots[i].wear}});
  pushJson(L, a);
  return 1;
}
int i_def(lua_State* L) {
  const ItemDef* d = items::def(luaL_checkstring(L, 1));
  if (!d) return 0;
  pushJson(L, json{{"id", d->id}, {"name", d->name}, {"desc", d->desc}, {"stack", d->maxStack}, {"weight", d->weight}, {"tags", d->tags}, {"equip", d->equip},
                   {"stats", d->stats}, {"use", d->use}, {"color", d->color}, {"rarity", d->rarity}, {"data", d->data},
                   {"model", d->model}, {"icon", d->icon}, {"file", d->file}});   // (polishC) the model / icon for held items, UIs
  return 1;
}
int i_use(lua_State* L) { return pushOk(L, items::use(SC(), ent(L, 1), (int)luaL_checkinteger(L, 2))); }
int i_equip(lua_State* L) { return pushOk(L, items::equip(SC(), ent(L, 1), (int)luaL_checkinteger(L, 2))); }
int i_unequip(lua_State* L) { return pushOk(L, items::unequip(SC(), ent(L, 1), luaL_checkstring(L, 2))); }
int i_drop(lua_State* L) {
  pushEntity(L, items::drop(SC(), ent(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_optinteger(L, 3, -1)));
  return 1;
}
int i_spawn(lua_State* L) {
  pushEntity(L, items::spawnPickup(SC(), ItemStack(luaL_checkstring(L, 1), (int)luaL_optinteger(L, 2, 1)), checkVec(L, 3)));
  return 1;
}
int i_move(lua_State* L) {
  Entity* a = SC().get(ent(L, 1));
  Entity* b = SC().get(ent(L, 3));
  Inventory* ia = a ? a->get<Inventory>() : nullptr;
  Inventory* ib = b ? b->get<Inventory>() : nullptr;
  return pushOk(L, ia && ib && items::move(*ia, (int)luaL_checkinteger(L, 2), *ib, (int)luaL_checkinteger(L, 4), (int)luaL_optinteger(L, 5, -1)));
}
int i_craft(lua_State* L) {
  std::string why;
  bool ok = crafting::craft(SC(), ent(L, 1), luaL_checkstring(L, 2), (int)luaL_optinteger(L, 3, 1), &why);
  return pushOk(L, ok, why);
}
int i_canCraft(lua_State* L) {
  const Recipe* r = crafting::recipe(luaL_checkstring(L, 2));
  if (!r) return pushOk(L, false, "no such recipe");
  std::map<std::string, int> miss;
  bool ok = crafting::canCraft(SC(), ent(L, 1), *r, &miss);
  lua_pushboolean(L, ok);
  pushJson(L, json(miss));
  return 2;
}
int i_recipes(lua_State* L) {
  std::string st = luaL_optstring(L, 1, "*");
  json a = json::array();
  for (auto& r : crafting::all()) {
    if (st != "*" && r.station != st) continue;
    json ins = json::object(), outs = json::object();
    for (auto& i : r.inputs) ins[i.item] = i.n;
    for (auto& o : r.outputs) outs[o.id] = o.n;
    a.push_back(json{{"id", r.id}, {"name", r.name}, {"inputs", ins}, {"outputs", outs}, {"station", r.station}, {"time", r.time}});
  }
  pushJson(L, a);
  return 1;
}
int i_open(lua_State* L) {
  items::openContainer((int)luaL_optinteger(L, 2, 0), ent(L, 1));
  return 0;
}

// ---- stats --------------------------------------------------------------------------------------------------------------------
int s_get(lua_State* L) {
  lua_pushnumber(L, stats::get(SC(), ent(L, 1), luaL_checkstring(L, 2), (float)luaL_optnumber(L, 3, 0)));
  return 1;
}
int s_base(lua_State* L) {
  u32 e = ent(L, 1);
  Entity* x = SC().get(e);
  Stats* s = x->get<Stats>();
  if (!s) s = SC().add<Stats>(x);
  s->setBase(luaL_checkstring(L, 2), (float)luaL_checknumber(L, 3));
  return 0;
}
int s_mod(lua_State* L) {
  Modifier m;
  m.stat = luaL_checkstring(L, 2);
  std::string op = luaL_checkstring(L, 3);
  m.op = op == "pct" ? ModOp::Percent : op == "set" ? ModOp::Override : ModOp::Add;
  m.value = (float)luaL_checknumber(L, 4);
  m.secs = (float)luaL_optnumber(L, 5, -1);
  m.source = luaL_optstring(L, 6, "script");
  stats::addModifier(SC(), ent(L, 1), m);
  return 0;
}
int s_unmod(lua_State* L) {
  lua_pushinteger(L, stats::removeModifiers(SC(), ent(L, 1), luaL_checkstring(L, 2), luaL_optstring(L, 3, "")));
  return 1;
}
int s_explain(lua_State* L) {
  Entity* e = SC().get(ent(L, 1));
  Stats* s = e ? e->get<Stats>() : nullptr;
  if (!s) return 0;
  StatLine l = s->explain(luaL_checkstring(L, 2));
  json src = json::array();
  for (auto& x : l.sources) src.push_back(json{{"what", x.what}, {"value", x.value}, {"op", x.op == ModOp::Percent ? "pct" : x.op == ModOp::Override ? "set" : "add"}, {"secs", x.secs}});
  pushJson(L, json{{"total", l.total}, {"base", l.base}, {"clamped", l.clamped}, {"sources", src}});
  return 1;
}
int s_effect(lua_State* L) {
  return pushOk(L, stats::applyEffect(SC(), ent(L, 1), luaL_checkstring(L, 2), (float)luaL_optnumber(L, 3, 0), (int)luaL_optinteger(L, 4, 0), toEntityId(L, 5)));
}
int s_clear(lua_State* L) {
  lua_pushinteger(L, stats::clearEffect(SC(), ent(L, 1), luaL_optstring(L, 2, "")));
  return 1;
}
int s_effectTime(lua_State* L) {
  lua_pushnumber(L, stats::effectTime(SC(), ent(L, 1), luaL_checkstring(L, 2)));
  return 1;
}

// ---- dice ----------------------------------------------------------------------------------------------------------------------
int d_roll(lua_State* L) {
  DiceRoll r = dice::roll(luaL_checkstring(L, 1), std::string(luaL_optstring(L, 2, "dice")));
  if (!r.ok()) luaL_error(L, "dice.roll: %s", r.error.c_str());
  lua_pushinteger(L, r.total);
  pushJson(L, json(r.rolls));
  lua_pushstring(L, r.text().c_str());
  return 3;
}
int d_d20(lua_State* L) {
  lua_pushinteger(L, dice::d20((int)luaL_optinteger(L, 1, 0), (int)luaL_optinteger(L, 2, 0), luaL_optstring(L, 3, "dice")));
  return 1;
}
int d_seed(lua_State* L) {
  if (lua_isnumber(L, 1)) dice::seed((u64)lua_tonumber(L, 1));
  lua_pushnumber(L, (double)dice::seed());
  return 1;
}

// ---- ai --------------------------------------------------------------------------------------------------------------------------
std::unordered_map<std::string, int>& nodeRefs() { static std::unordered_map<std::string, int> m; return m; }
std::vector<std::string> portNames(lua_State* L, int idx) {
  std::vector<std::string> v;
  if (!lua_istable(L, idx)) return v;
  for (int i = 1;; i++) {
    lua_rawgeti(L, idx, i);
    if (!lua_isstring(L, -1)) {
      lua_pop(L, 1);
      break;
    }
    v.push_back(lua_tostring(L, -1));
    lua_pop(L, 1);
  }
  return v;
}
int a_node(lua_State* L, bool condition) {
  std::string name = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  std::vector<std::string> ports = portNames(L, 3);
  lua_pushvalue(L, 2);
  int ref = lua_ref(L, -1);
  lua_pop(L, 1);
  auto& refs = nodeRefs();
  if (refs.count(name)) lua_unref(L, refs[name]);
  refs[name] = ref;
  ScriptFile* file = vm().currentFile;
  auto callFn = [ref, ports, file, name](ai::NodeCtx& c, bool withState) -> json {
    lua_State* S = lua::L();
    if (!S) return nullptr;
    int top = lua_gettop(S);
    lua_getref(S, ref);
    pushEntity(S, c.self.id);
    json p = json::object();
    for (auto& n : ports) p[n] = c.port(n, "");
    pushJson(S, p);
    int nargs = 2;
    if (withState) {
      lua_pushboolean(S, c.first);
      lua_pushnumber(S, c.dt);
      nargs = 4;
    }
    json r;
    if (call(S, nargs, 1, file, c.self.id, name.c_str())) {
      if (lua_isstring(S, -1)) r = std::string(lua_tostring(S, -1));
      else if (lua_isboolean(S, -1)) r = (bool)lua_toboolean(S, -1);
      else r = "success";
    } else r = "failure";
    lua_settop(S, top);
    return r;
  };
  if (condition)
    ai::registerCondition(name, [callFn](ai::NodeCtx& c) {
      json r = callFn(c, false);
      return r.is_boolean() ? r.get<bool>() : r == "success";
    }, ports);
  else
    ai::registerAction(name, [callFn](ai::NodeCtx& c) {
      json r = callFn(c, true);
      if (r.is_boolean()) return r.get<bool>() ? ai::Status::Success : ai::Status::Failure;
      std::string s = r.is_string() ? r.get<std::string>() : "success";
      return s == "running" ? ai::Status::Running : s == "failure" ? ai::Status::Failure : ai::Status::Success;
    }, ports);
  return 0;
}
int a_action(lua_State* L) { return a_node(L, false); }
int a_condition(lua_State* L) { return a_node(L, true); }
int a_get(lua_State* L) {
  pushJson(L, ai::get(SC(), ent(L, 1), luaL_checkstring(L, 2)));
  return 1;
}
int a_set(lua_State* L) {
  ai::set(SC(), ent(L, 1), luaL_checkstring(L, 2), toJson(L, 3));
  return 0;
}
int a_target(lua_State* L) {
  Entity* e = SC().get(ent(L, 1));
  Perception* p = e ? e->get<Perception>() : nullptr;
  pushEntity(L, p ? p->target : 0);
  return 1;
}
int a_noise(lua_State* L) {
  ai::noise(SC(), checkVec(L, 1), (float)luaL_optnumber(L, 2, 10), toEntityId(L, 3), luaL_optstring(L, 4, "noise"));
  return 0;
}
int a_canSee(lua_State* L) {
  lua_pushboolean(L, ai::canSee(SC(), ent(L, 1), ent(L, 2)));
  return 1;
}
int a_hostile(lua_State* L) {
  lua_pushboolean(L, ai::hostile(SC(), ent(L, 1), ent(L, 2)));
  return 1;
}
int a_faction(lua_State* L) {
  lua_pushstring(L, ai::factionOf(SC(), ent(L, 1)).c_str());
  return 1;
}

// ---- water, interact, kit ---------------------------------------------------------------------------------------------------------
int w_at(lua_State* L) {
  WaterQuery q = kit::waterAt(SC(), checkVec(L, 1));
  lua_newtable(L);
  lua_pushboolean(L, q.inWater);
  lua_setfield(L, -2, "inWater");
  setNum(L, "depth", q.depth);
  pushVec(L, q.surface);
  lua_setfield(L, -2, "surface");
  pushVec(L, q.up);
  lua_setfield(L, -2, "up");
  pushVec(L, dvec3(q.flow));
  lua_setfield(L, -2, "flow");
  setNum(L, "density", q.density);
  pushEntity(L, q.volume);
  lua_setfield(L, -2, "volume");
  return 1;
}
int x_target(lua_State* L) {
  pushEntity(L, kit::interactTarget((int)luaL_optinteger(L, 1, 0)));
  return 1;
}
int x_use(lua_State* L) {
  std::string why;
  bool ok = kit::interact(SC(), ent(L, 1), ent(L, 2), false, &why);
  return pushOk(L, ok, why);
}
int k_send(lua_State* L) {
  kit::send(SC(), luaL_checkstring(L, 1), toEntityId(L, 2), toEntityId(L, 3), lua_isnoneornil(L, 4) ? json::object() : toJson(L, 4));
  return 0;
}
int k_float(lua_State* L) {
  dvec3 c(1);
  toVec(L, 3, c);
  kit::floatText(checkVec(L, 1), luaL_checkstring(L, 2), vec4(vec3(c), 1), (float)luaL_optnumber(L, 4, 1.5));
  return 0;
}
// ---- dialogue and quests: dialogue.start(asset, player?, node?, npc?) dialogue.choose(n, player?) dialogue.flag(player,
// name [, value]) dialogue.action(name, fn(player, npc, args)) dialogue.condition(name, fn(player, npc, args) -> bool);
// quests.start/progress/advance/complete/fail(player, id [, objective, n]) quests.state(player, id) quests.stage(..)
int dlg_named(lua_State* L, bool condition) {
  std::string name = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  lua_pushvalue(L, 2);
  int ref = lua_ref(L, -1);
  lua_pop(L, 1);
  ScriptFile* file = vm().currentFile;
  auto callFn = [ref, file, name](u32 player, u32 npc, const json& a) -> bool {
    lua_State* S = lua::L();
    if (!S) return false;
    int top = lua_gettop(S);
    lua_getref(S, ref);
    pushEntity(S, player);
    pushEntity(S, npc);
    pushJson(S, a);
    bool r = call(S, 3, 1, file, npc ? npc : player, name.c_str()) && lua_toboolean(S, -1);
    lua_settop(S, top);
    return r;
  };
  if (condition) dialogue::onCondition(name, [callFn](Scene&, u32 p, u32 n, const json& c) { return callFn(p, n, c); });
  else dialogue::onAction(name, [callFn](Scene&, u32 p, u32 n, const json& a) { callFn(p, n, a); });
  return 0;
}
int dl_action(lua_State* L) { return dlg_named(L, false); }
int dl_condition(lua_State* L) { return dlg_named(L, true); }
u32 playerArg(lua_State* L, int i) { return lua_isnoneornil(L, i) ? kit::playerEntity(0) : ent(L, i); }
int dl_start(lua_State* L) {
  lua_pushboolean(L, dialogue::start(SC(), playerArg(L, 2), luaL_checkstring(L, 1), lua_isnoneornil(L, 4) ? 0 : ent(L, 4), luaL_optstring(L, 3, "")));
  return 1;
}
int dl_choose(lua_State* L) {
  lua_pushboolean(L, dialogue::choose(SC(), playerArg(L, 2), (int)luaL_checkinteger(L, 1)));
  return 1;
}
int dl_flag(lua_State* L) {
  u32 p = ent(L, 1);
  std::string n = luaL_checkstring(L, 2);
  if (lua_gettop(L) >= 3) dialogue::setFlag(SC(), p, n, toJson(L, 3));
  pushJson(L, dialogue::flag(SC(), p, n));
  return 1;
}
int q_start(lua_State* L) { return pushOk(L, quests::start(SC(), ent(L, 1), luaL_checkstring(L, 2))); }
int q_progress(lua_State* L) { return pushOk(L, quests::progress(SC(), ent(L, 1), luaL_checkstring(L, 2), luaL_checkstring(L, 3), (int)luaL_optinteger(L, 4, 1))); }
int q_advance(lua_State* L) { return pushOk(L, quests::advance(SC(), ent(L, 1), luaL_checkstring(L, 2))); }
int q_complete(lua_State* L) { return pushOk(L, quests::complete(SC(), ent(L, 1), luaL_checkstring(L, 2))); }
int q_fail(lua_State* L) { return pushOk(L, quests::fail(SC(), ent(L, 1), luaL_checkstring(L, 2))); }
int q_state(lua_State* L) {
  lua_pushstring(L, quests::state(SC(), ent(L, 1), luaL_checkstring(L, 2)).c_str());
  return 1;
}
int q_stage(lua_State* L) {
  lua_pushinteger(L, quests::stage(SC(), ent(L, 1), luaL_checkstring(L, 2)));
  return 1;
}
// combat.attack(e) combat.block(e, on) combat.dodge(e [, dir]) combat.stamina(e); weapons.fire(e [, target | pos])
// weapons.reload(e) weapons.mode(e) weapons.state(e) -> {armed, mag, magSize, reserve, reloading, mode, item}
int c_attack(lua_State* L) { return pushOk(L, combat::attack(SC(), ent(L, 1))); }
int c_block(lua_State* L) {
  combat::block(SC(), ent(L, 1), lua_isnoneornil(L, 2) || lua_toboolean(L, 2));
  return 0;
}
int c_dodge(lua_State* L) {
  dvec3 d(0);
  toVec(L, 2, d);
  return pushOk(L, combat::dodge(SC(), ent(L, 1), d));
}
int c_stamina(lua_State* L) {
  lua_pushnumber(L, combat::stamina(SC(), ent(L, 1)));
  return 1;
}
int w_fire(lua_State* L) {
  u32 e = ent(L, 1);
  Entity* me = SC().get(e);
  if (!me) return pushOk(L, false);
  dvec3 o = kit::actorCenter(SC(), *me) + kiti::upAt(SC(), kit::actorCenter(SC(), *me)) * 0.6, d(0);
  if (lua_isnumber(L, 2) || lua_isuserdata(L, 2)) {
    if (Entity* t = SC().get(toEntityId(L, 2))) d = kit::actorCenter(SC(), *t) - o;
  } else if (!lua_isnoneornil(L, 2)) {
    dvec3 p(0);
    toVec(L, 2, p);
    d = p - o;
  }
  return pushOk(L, weapons::trigger(SC(), e, true, true, glm::length(d) > 0 ? o : dvec3(0), d));
}
int w_reload(lua_State* L) { return pushOk(L, weapons::reload(SC(), ent(L, 1))); }
int w_mode(lua_State* L) {
  weapons::nextMode(SC(), ent(L, 1));
  lua_pushstring(L, weapons::state(SC(), ent(L, 1)).mode.c_str());
  return 1;
}
int w_state(lua_State* L) {
  WeaponState w = weapons::state(SC(), ent(L, 1));
  pushJson(L, json{{"armed", w.armed}, {"mag", w.mag}, {"magSize", w.magSize}, {"reserve", w.reserve}, {"reloading", w.reloading}, {"mode", w.mode}, {"item", w.item}});
  return 1;
}
}  // namespace

namespace kiti {
void registerKitLua() {
  lua_State* L = lua::L();
  if (!L) {
    KWARN("kits: no Luau VM (scripting not registered first?): kit libraries are not available to scripts");
    return;
  }
  // the globals are read-only once the VM is sandboxed (script.cpp): open them for our libraries, then lock again
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  lua_setreadonly(L, -1, false);
  lua_pop(L, 1);
  auto lib = [&](const char* name, const luaL_Reg* fns) {
    luaL_register(L, name, fns);
    lua_setreadonly(L, -1, true);
    lua_pop(L, 1);
  };
  static const luaL_Reg health[] = {{"damage", h_damage}, {"heal", h_heal}, {"kill", h_kill}, {"revive", h_revive}, {"get", h_get},
                                    {"explode", h_explode}, {"hitscan", h_hitscan}, {nullptr, nullptr}};
  static const luaL_Reg itemsL[] = {{"give", i_give}, {"take", i_take}, {"count", i_count}, {"list", i_list}, {"def", i_def}, {"use", i_use},
                                    {"equip", i_equip}, {"unequip", i_unequip}, {"drop", i_drop}, {"spawn", i_spawn}, {"move", i_move},
                                    {"craft", i_craft}, {"canCraft", i_canCraft}, {"recipes", i_recipes}, {"open", i_open}, {nullptr, nullptr}};
  static const luaL_Reg statsL[] = {{"get", s_get}, {"base", s_base}, {"mod", s_mod}, {"unmod", s_unmod}, {"explain", s_explain},
                                    {"effect", s_effect}, {"clear", s_clear}, {"effectTime", s_effectTime}, {nullptr, nullptr}};
  static const luaL_Reg diceL[] = {{"roll", d_roll}, {"d20", d_d20}, {"seed", d_seed}, {nullptr, nullptr}};
  static const luaL_Reg aiL[] = {{"action", a_action}, {"condition", a_condition}, {"get", a_get}, {"set", a_set}, {"target", a_target},
                                 {"noise", a_noise}, {"canSee", a_canSee}, {"hostile", a_hostile}, {"faction", a_faction}, {nullptr, nullptr}};
  static const luaL_Reg waterL[] = {{"at", w_at}, {nullptr, nullptr}};
  static const luaL_Reg interactL[] = {{"target", x_target}, {"use", x_use}, {nullptr, nullptr}};
  static const luaL_Reg kitL[] = {{"send", k_send}, {"floatText", k_float}, {nullptr, nullptr}};
  lib("health", health);
  lib("items", itemsL);
  lib("stats", statsL);
  lib("dice", diceL);
  lib("ai", aiL);
  lib("water", waterL);
  lib("interact", interactL);
  lib("kit", kitL);
  static const luaL_Reg dialogueL[] = {{"start", dl_start}, {"choose", dl_choose}, {"flag", dl_flag}, {"action", dl_action}, {"condition", dl_condition}, {nullptr, nullptr}};
  static const luaL_Reg questsL[] = {{"start", q_start}, {"progress", q_progress}, {"advance", q_advance}, {"complete", q_complete}, {"fail", q_fail},
                                     {"state", q_state}, {"stage", q_stage}, {nullptr, nullptr}};
  static const luaL_Reg combatL[] = {{"attack", c_attack}, {"block", c_block}, {"dodge", c_dodge}, {"stamina", c_stamina}, {nullptr, nullptr}};
  static const luaL_Reg weaponsL[] = {{"fire", w_fire}, {"reload", w_reload}, {"mode", w_mode}, {"state", w_state}, {nullptr, nullptr}};
  lib("combat", combatL);
  lib("weapons", weaponsL);
  lib("dialogue", dialogueL);
  lib("quests", questsL);
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  lua_setreadonly(L, -1, true);
  lua_pop(L, 1);
}
}  // namespace kiti

}  // namespace kosmos
