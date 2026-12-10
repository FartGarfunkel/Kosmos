// script.h: Luau scripting, so games can be written with no C++ compile step (C++ game modules stay the other way).
// Files: script.cpp (VM, sandbox, budgets, files, instances, hot reload, timers/coroutines/events, commands, panel),
// script_api.cpp (vec3/quat, Entity, components through reflection, JSON), script_libs.cpp (scene, input, physics,
// audio, terrain, files, json, engine, print/warn/run, engine events). Luau 0.749 in third_party/luau (MIT).
//
// Attach a script: a Script component whose behaviour is "lua:<path>" (project-relative, e.g. "lua:scripts/door.lua";
// `script.attach <entity> <path>`). The file returns a table; its functions are the lifecycle callbacks, called with
// the instance `self` ({entity = Entity, props = table, ...}) on the machine that simulates the entity:
//     local Door = { props = { openAngle = 100 } }          -- defaults for the per-entity props
//     function Door:start() end                             -- play starts (or the entity appears while playing)
//     function Door:update(dt) end                          -- every frame, before the physics step
//     function Door:lateUpdate(dt) end                      -- after the physics step (cameras)
//     function Door:contact(ev) end                         -- physics events: ev.kind ("Begin" "End" "Hit" "TriggerEnter"
//                                                           -- "TriggerExit" "JointBreak"), ev.other, ev.point, ev.normal,
//                                                           -- ev.speed, ev.impulse (world space)
//     function Door:stop() end                              -- play stops, or the entity/script goes away
//     function Door:reload() end                            -- after a hot reload (state is kept)
//     function Door:open(...) end                           -- custom events: other:send("open", ...)
//     return Door
// `self.props` is the persistent state: it lives in Script::props (JSON), so it is saved with the scene (also while
// playing), survives hot reloads, and every play starts from what the editor set. Declared defaults give saved values
// their type back (a vec3 or quat default keeps the saved [x,y,z] a vec3). Other fields of `self` survive hot reloads only.
//
// Hot reload: saving a .lua file reloads it while playing; instances keep `self` and switch to the new functions; scripts
// that require()d a changed module reload too. A file that no longer compiles keeps its old code running. Errors print
// file:line (+ a short stack) in the console and the "Scripts" panel, once per 5 s. A call that runs over its budget
// (`script.budget`: 2M loop iterations + calls, 250 ms) is stopped and its script switched off until it is edited.
// Sandbox: Luau's safe libraries only (no io; os = clock/date/time; no loadstring, no native modules), read-only globals
// and library tables, locked metatables, an environment per script, 1 GB memory cap; files.* reads the project and
// writes only inside it (not game/ code); run() refuses commands that write files elsewhere, start processes or quit.
//
// API (positions are world space, vec3 is double precision, except Entity.position/rotation: local to the parent):
//   vec3(x,y,z): + - * /, .x .y .z, :length() :normalized() :dot(v) :cross(v) :distance(v) :lerp(v,t); vector.* (Luau)
//   quat.identity .new(w,x,y,z) .euler(x,y,z | vec3 deg) .axisAngle(axis, deg) .lookAt(fwd[, up]) .fromTo(a, b);
//     q * q, q * v, q.w/x/y/z, q.forward/right/up, q:inverse() q:slerp(b, t) q:euler() (degrees)
//   Entity: id name enabled parent children position rotation scale worldPosition worldRotation framePosition forward right
//     up velocity angularVelocity mass grounded script props behaviour components; methods :get("Type.field" | "Type")
//     :set("Type.field", v | "Type", {fields}) :has(t) :add(t[, fields]) -> Component :remove(t) :component(t) :destroy()
//     (end of frame) :find(name) :child(i) :setParent(p[, keepWorld]) :impulse(v) :force(v) :drive(throttle, steer,
//     brake, handbrake) :vehicle() :motor("off"|"velocity"|"position", target[, maxForce]) :jointValue() :send(method, ...)
//     :play(clip[, opts]) :lookAt(point | entity[, up]) :translate(v[, ownAxes]) :rotate(axis, deg[, world]) :toWorld(p)
//     :toLocal(p) :distance(p | entity) :isValid(); tags (parity1): e.tags (a copy; settable) :hasTag(t) :addTag(t) :removeTag(t)
//   Component (e:component("Light")): .field read/write through reflection (onEdited runs), .entity .type .fields
//   scene.find(name) .get(id|name) .create(name[, localPos[, parent]]) .spawn(prefab|model[, localPos[, parent[, rot]]])
//     .destroy(e) .all([type]) .tagged(tag) .raycast(origin, dir[, max]) .player([i]) .selected() .frame(); scene.time .name .path .playing
//     (new entities go under the active frame unless a parent is given: what physics simulates)
//   input.down/pressed/value(action[, player]) .axis(neg, pos[, player]) .key(name) .keyPressed(name) .mouse([button])
//     .mousePressed([button]) .mouseDelta() .enabled([player])   (game input only: not while typing in the editor)
//   physics.raycast(o, dir[, max[, {ignore=, layers={...}, sensors=}]]) .raycastAll .sphereCast(o, r, dir[, max[, f]])
//     .overlapSphere(c, r[, f]) .overlapBox(c, half[, rot[, f]]) -> entities, .gravity([p]) .setLayersCollide(a, b, on)
//     .impulse(e, v)
//   audio.play(clip[, {volume pitch bus loop position entity spatial minDistance maxDistance rolloff reverb delay fadeIn
//     occlude fx pitchRandom volumeRandom}]) -> handle (clip: also {"a.wav", "b.wav"}, "a.wav|b.wav" or a .sounds.json:
//     a random one, never the same twice; parity1); .stop(h[, fade]) .stopAll() .playing(h) .volume(h, v) .pitch(h, p)
//     .music([mood[, fade[, seed[, "now"|"beat"|"bar"|"end"]]]]) .intensity([0..1]) .stinger(name[, "beat"|"bar"|"now"])
//     .bed(preset[, l]) .ui(clip[, vol]) .say(text[, entity[, speaker]]) .line(clip, caption[, speaker[, entity]])
//     .creature(entity, species[, kind[, size]]) .fx(bus, type[, {param=v}]) -> slot, .fxSet(bus, slot, param, v)
//     .fxClear(bus) .env() -> {estimate zone enclosure sky walls underwater}
//   terrain.dig/add/flatten/paint/smooth(pos, radius[, material[, {shape=, strength=, material=}]]) -> edit count,
//     .ground(pos) -> point, up; .density(pos) .materialAt(pos) -> name, isOre .biomeAt(pos) -> {name second blend
//     temperature humidity} | nil   (world.biomeAt / world.materialAt: the same; worldgen.h)
//   timer.after(s, fn) .every(s, fn) -> id, .cancel(id), .now(); spawn(fn, ...) runs a coroutine; wait(s) inside it
//   tween.to(e, "Light.intensity", 5, 1.2, "outQuad"[, {delay loops pingPong relative from onComplete onLoop onUpdate}])
//     -> id, .from .sequence({ {e, prop, value, secs[, ease], with=}, secs, fn, ... }[, opts]) .cancel(id | e[, prop])
//     .active(id) .pause(id[, on]) .ease(name, t) .count()   (parity1; tween.h)
//   http.get(url, fn[, {headers timeout}]) .post(url, body, fn[, {contentType headers timeout}]) .request({method url
//     body headers timeout}, fn) -> id; fn(res): res.status .ok .body .error .headers .seconds res.json()  (parity1; http.h)
//   cursor.set(image[, hx, hy]) .define(name, image[, hx, hy])   (parity1; cursor.h; RCSS `cursor: name;`)
//   store.unlock(id) .lock .progress(id, cur[, max]) .unlocked(id) .achievements() .stat(n) .setStat .addStat .stats()
//     .submitScore(board, score[, fn]) .scores(board[, {range count}], fn) .presence(k, v) .user() .friends() .invite([id])
//     .connect() .lobbies(fn) .createLobby([{max public}][, fn]) .joinLobby(id[, fn]) .backend() .cloudSync()  (parity2; store.h)
//   events.on(name, fn) -> id, .off(id), .emit(name, ...); engine events: "play" "stop" "sceneLoaded"(path, name)
//     "playerSpawned"(entity, index); listeners and timers made by an instance go away with it
//   require("name") (scripts/name.lua), json.encode(v[, pretty]) .decode(s), files.read/write/exists/list(projectPath),
//   run(command) -> its JSON, print/log/warn, engine.dt .time .frame .fps .playing .paused .mode .project .server
//   autoload(name) -> an autoload script's instance; editor.selection/select/toast/camera/undo/editing (tool scripts)
// Scripts without an entity (script_tools.cpp): autoloads (project.json "autoload", scripts/autoload/*.lua) run while
// playing; editor tool scripts (tools/*.lua) run from the Tools menu while editing. Types (script_types.cpp): the API as
// Luau definitions (data/luau/kosmos.d.luau + generated component classes); scripts are type-checked when saved.
// Commands: lua <code>, script.list, script.reload [path], script.errors, script.check [path], script.attach <e> <path>,
// script.new <Name>, script.props <e> [key json], script.send <e> <method> [args], script.emit <event> [args],
// script.budget [steps] [ms], script.bench [frames], script.types [path], script.defs, script.autoloads, script.tools,
// script.tool <name> [stop], script.newtool <Name>. Editor panel: "Scripts"; menu: Tools.
#pragma once
#include "app.h"

namespace kosmos {

void registerScripting();   // Engine::init: the VM, the "lua:" behaviours, commands, the Scripts panel

namespace script {
// run code in the console's environment; the results as JSON (err set on failure)
json run(const std::string& code, std::string* err = nullptr);
// an event for scripts (events.on(name, fn)); game C++ code may call this. args: a JSON array (or one value)
void emit(const std::string& event, const json& args = json::array());
// reload one script (project-relative path) or, with "", every script that is loaded
bool reload(const std::string& path = "");
json stats();               // what script.list prints
// a script's settings for the inspector: its `props` defaults in the order the file lists them, typed and described by
// an optional `propInfo` table:  MyScript.propInfo = { speed = { min = 0, max = 10, tip = "how fast" },
//                                                     target = { type = "entity" }, look = { type = "asset:model" } }
std::vector<PropSpec> declaredProps(const std::string& path);
void toolsMenu();           // the editor's Tools menu: tool scripts (tools/*.lua; script_tools.cpp)
}  // namespace script

}  // namespace kosmos
