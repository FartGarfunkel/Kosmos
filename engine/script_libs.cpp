// script_libs.cpp: the library tables scripts see besides values and entities (script_api.cpp): scene, input, physics,
// audio, terrain, files, json, engine, print/warn/run, and the engine events (play, stop, sceneLoaded, playerSpawned).
// World space in and out; physics converts to and from the active frame. See script.h for the list.
#include <SDL.h>

#include <algorithm>

#include "audio.h"
#include "graphics.h"
#include "physics_components.h"
#include "mods.h"
#include "script_internal.h"
#include "worldgen.h"

namespace kosmos::lua {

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
  } else if (assetIsModelFile(path)) {   // (polishA: glTF, FBX, OBJ)
    std::string stem = path.substr(path.find_last_of('/') + 1);
    Entity* e = S().create(stem.substr(0, stem.find('.')), parent);
    e->pos = pos;
    auto* mr = S().add<MeshRenderer>(e);
    // (polishA) the form prefabs and the editor store: root-relative inside the engine's folder, else absolute (a
    // project-relative path was looked for under the engine's root: a project kept elsewhere never loaded the model)
    const std::string& root = paths::root();
    mr->model = path.rfind(root + "/", 0) == 0 ? path.substr(root.size() + 1) : path;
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
// (polishC) an ignored entity: its body, its character capsule and its children's bodies (a tool held in a hand socket)
static void ignoreEntity(QueryFilter& f, const Entity* e, int depth = 0) {
  if (!e || depth > 8) return;
  if (BodyId b = entityBody(e); b != NO_BODY) f.ignoreMore.push_back(b);
  if (Character* ch = engine().character(e->id, false)) f.ignoreMore.push_back(ch->bodyId());
  for (u32 c : e->children) ignoreEntity(f, S().get(c), depth + 1);
}
static QueryFilter filterArg(lua_State* L, int idx) {
  QueryFilter f;
  if (!lua_istable(L, idx)) return f;
  // ignore = an entity or a list of entities; ignoreSelf = true: the calling script's entity (polishC)
  lua_getfield(L, idx, "ignore");
  if (lua_istable(L, -1) && !S().get(toEntityId(L, -1))) {
    for (int i = 1;; i++) {
      lua_rawgeti(L, -1, i);
      bool end = lua_isnil(L, -1);
      if (!end) ignoreEntity(f, S().get(toEntityId(L, -1)));
      lua_pop(L, 1);
      if (end) break;
    }
  } else if (!lua_isnil(L, -1))
    ignoreEntity(f, S().get(toEntityId(L, -1)));
  lua_pop(L, 1);
  if (optBool(L, idx, "ignoreSelf", false))
    if (lua::Instance* in = lua::instanceOf(lua::vm().current)) ignoreEntity(f, S().get(in->entity));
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
int playClip(lua_State* L, const std::string& clip, int opts, u32 entity, const dvec3* pos) {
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
  p.occlude = optBool(L, opts, "occlude", true);
  p.fx = optStr(L, opts, "fx", "");
  p.pitchRandom = (float)optField(L, opts, "pitchRandom", 0);     // (parity1) variations (audio.h)
  p.volumeRandom = (float)optField(L, opts, "volumeRandom", 0);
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
static int a_play(lua_State* L) {
  if (lua_istable(L, 1)) {   // (parity1) {"a.wav", "b.wav"}: one of them at random, never the last one twice
    std::string list;
    for (int i = 1, n = lua_objlen(L, 1); i <= n; i++) {
      lua_rawgeti(L, 1, i);
      if (lua_isstring(L, -1)) list += (list.empty() ? "" : "|") + std::string(lua_tostring(L, -1));
      lua_pop(L, 1);
    }
    return playClip(L, list, 2, 0, nullptr);
  }
  return playClip(L, luaL_checkstring(L, 1), 2, 0, nullptr);
}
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
  const std::string sy = luaL_optstring(L, 4, "now");
  audio::music(luaL_checkstring(L, 1), (u32)luaL_optnumber(L, 3, 0), (float)luaL_optnumber(L, 2, 3.5),
               sy == "beat" ? MusicSync::Beat : sy == "bar" ? MusicSync::Bar : sy == "end" ? MusicSync::End : MusicSync::Now);
  return 0;
}
static int a_intensity(lua_State* L) {   // audio v2: intensity layers, stingers, voices, effects, acoustics
  if (!lua_isnoneornil(L, 1)) audio::musicIntensity((float)luaL_checknumber(L, 1));
  lua_pushnumber(L, audio::musicIntensity());
  return 1;
}
static int a_stinger(lua_State* L) {
  const std::string sy = luaL_optstring(L, 2, "beat");
  audio::musicStinger(luaL_checkstring(L, 1), sy == "now" ? MusicSync::Now : sy == "bar" ? MusicSync::Bar : MusicSync::Beat);
  return 0;
}
static int a_say(lua_State* L) {
  u32 e = lua_isnoneornil(L, 2) ? 0 : toEntityId(L, 2);
  lua_pushinteger(L, audio::say(luaL_checkstring(L, 1), e, luaL_optstring(L, 3, ""), e ? audio::voiceFor(e) : VoiceProfile()));
  return 1;
}
static int a_line(lua_State* L) {
  lua_pushinteger(L, audio::line(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), luaL_optstring(L, 3, ""), lua_isnoneornil(L, 4) ? 0 : toEntityId(L, 4)));
  return 1;
}
static int a_creature(lua_State* L) {
  lua_pushinteger(L, audio::creature(toEntityId(L, 1), luaL_optstring(L, 2, ""), luaL_optstring(L, 3, "idle"), (float)luaL_optnumber(L, 4, 1)));
  return 1;
}
static int a_fx(lua_State* L) {   // audio.fx(bus, type[, {param = value}]) -> slot
  json params = json::object();
  if (lua_istable(L, 3)) {
    lua_pushnil(L);
    while (lua_next(L, 3)) {
      if (lua_type(L, -2) == LUA_TSTRING && lua_isnumber(L, -1)) params[lua_tostring(L, -2)] = lua_tonumber(L, -1);
      lua_pop(L, 1);
    }
  }
  lua_pushinteger(L, audio::busFxAdd(audioBusOf(luaL_checkstring(L, 1)), luaL_checkstring(L, 2), params));
  return 1;
}
static int a_fxSet(lua_State* L) {
  lua_pushboolean(L, audio::busFxSet(audioBusOf(luaL_checkstring(L, 1)), (int)luaL_checkinteger(L, 2), luaL_checkstring(L, 3), (float)luaL_checknumber(L, 4)));
  return 1;
}
static int a_fxClear(lua_State* L) { audio::busFxClear(audioBusOf(luaL_checkstring(L, 1))); return 0; }
static int a_env(lua_State* L) {
  AudioEnvironment e = audio::environment();
  lua_createtable(L, 0, 6);
  lua_pushstring(L, e.estimate.c_str()); lua_setfield(L, -2, "estimate");
  lua_pushstring(L, e.zone.c_str()); lua_setfield(L, -2, "zone");
  lua_pushnumber(L, e.enclosure); lua_setfield(L, -2, "enclosure");
  lua_pushnumber(L, e.sky); lua_setfield(L, -2, "sky");
  lua_pushnumber(L, e.meanDistance); lua_setfield(L, -2, "walls");
  lua_pushboolean(L, e.underwater); lua_setfield(L, -2, "underwater");
  return 1;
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
// (worldgen) terrain.materialAt(pos) -> name, isOre; terrain.biomeAt / world.biomeAt(pos) -> {name, second, blend,
// temperature, humidity} or nil
static int t_materialAt(lua_State* L) {
  dvec3 w = checkVec(L, 1);
  Entity* e = terrainAt(w);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t || !t->rt) return lua_pushnil(L), 1;
  u8 m = t->rt->materialAt(S().world(e).toLocal(w));
  lua_pushstring(L, materials()[m].name.c_str());
  lua_pushboolean(L, materials()[m].ore);
  return 2;
}
static int t_biomeAt(lua_State* L) {
  dvec3 w = checkVec(L, 1);
  Entity* e = terrainAt(w);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!t || !t->rt) return lua_pushnil(L), 1;
  json j = worldgenBiomeJson(t->rt->gen(), S().world(e).toLocal(w));
  if (j.is_null()) return lua_pushnil(L), 1;
  pushJson(L, j);
  return 1;
}

// ---- files (project-relative; writes stay inside the project and never touch its native code) ---------------------------
static std::string safePath(lua_State* L, int idx, bool write) {
  std::string p = luaL_checkstring(L, idx);
  std::string mod = mods::modOfCaller(L);   // (polishC) a player mod's code: its own folder and save data only
  if (p.empty() || p[0] == '/' || p[0] == '~' || p.find('\\') != std::string::npos || p.find("..") != std::string::npos || p.find(':') != std::string::npos)
    luaL_error(L, mod.empty() ? "files: '%s' must be a relative path inside the project" : "files: '%s' is outside the mod: a mod reads only its own folder and save/", p.c_str());
  if (!mod.empty()) return mods::modFilePath(L, mod, p, write);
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
  if (!mods::modOfCaller(L).empty()) luaL_error(L, "run: mods cannot run engine commands (use the scripting API)");   // (polishC)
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

// ---- json -------------------------------------------------------------------------------------------------------------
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
void registerLibs(lua_State* L) {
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
                                      {"pitch", a_pitch}, {"music", a_music}, {"bed", a_bed}, {"ui", a_ui}, {"intensity", a_intensity},
                                      {"stinger", a_stinger}, {"say", a_say}, {"line", a_line}, {"creature", a_creature}, {"fx", a_fx},
                                      {"fxSet", a_fxSet}, {"fxClear", a_fxClear}, {"env", a_env}, {nullptr, nullptr}};
  lib(L, "audio", audioLib);
  static const luaL_Reg terrainLib[] = {{"dig", t_dig}, {"add", t_add}, {"flatten", t_flatten}, {"paint", t_paint}, {"smooth", t_smooth},
                                        {"ground", t_ground}, {"density", t_density}, {"materialAt", t_materialAt}, {"biomeAt", t_biomeAt}, {nullptr, nullptr}};
  lib(L, "terrain", terrainLib);
  static const luaL_Reg worldLib[] = {{"biomeAt", t_biomeAt}, {"materialAt", t_materialAt}, {nullptr, nullptr}};
  lib(L, "world", worldLib);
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
