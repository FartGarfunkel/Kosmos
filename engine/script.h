// script.h: Luau scripting, so games can be written with no C++ compile step (C++ game modules stay the other way).
//
// Attach a script: a Script component whose behaviour is "lua:<path>" (project-relative, e.g. "lua:scripts/door.lua";
// `script.attach <entity> <path>`). The file returns a table; its functions are the lifecycle callbacks, called with
// the instance `self` ({entity = Entity, props = table, ...}):
//     local Door = { props = { openAngle = 100 } }          -- defaults for the per-entity props
//     function Door:start() end                             -- play starts (or the entity appears)
//     function Door:update(dt) end                          -- every frame, before the physics step
//     function Door:lateUpdate(dt) end                      -- after the physics step (cameras)
//     function Door:contact(ev) end                         -- physics events: ev.kind, ev.other, ev.point ...
//     function Door:stop() end                              -- play stops, or the entity/script goes away
//     function Door:reload() end                            -- after a hot reload (state is kept)
//     function Door:open(...) end                           -- custom events: other:send("open", ...)
//     return Door
// `self.props` is the persistent state: it lives in Script::props (JSON), so it is saved with the scene, survives hot
// reloads, and starts every play from what the editor set. Other fields of `self` survive hot reloads only.
//
// Hot reload: saving a .lua file reloads it while playing; instances keep `self` and switch to the new functions.
// Errors print file:line in the console and the "Scripts" panel. A call that runs over its instruction budget (an
// endless loop) is stopped and its script switched off until it is edited (`script.budget`).
// Sandbox: Luau's safe libraries (no io, os only has clock/date/time, no loadstring/require of native code), read-only
// globals, each script in its own environment; files.* reads the project and writes only inside it (not code).
// API (all positions in world space except Entity.position/rotation, which are local to the parent):
//   vec3(x,y,z) (+ - * /, .x .y .z, :length() :normalized() :dot() :cross() :distance() :lerp()), vector.*,
//   quat.euler/axisAngle/lookAt/fromTo/identity (q * q, q * v, :inverse() :slerp() :euler()),
//   Entity (id name enabled parent children position rotation scale worldPosition worldRotation forward right up
//     velocity angularVelocity mass script props; :get/set("Comp.field") :has :add :remove :component :destroy :find
//     :setParent :impulse :force :drive :motor :jointValue :vehicle :send :play :lookAt :translate :rotate),
//   scene.*, input.*, physics.*, audio.*, terrain.*, timer.*, spawn/wait (coroutines), events.*, json.*, files.*,
//   run(cmd), log/warn/print, engine.*. Every component is reachable through reflection: e:get("Light.intensity").
// Commands: lua <code>, script.list, script.reload [path], script.errors, script.attach, script.new, script.props,
// script.budget, script.check. Editor panel: "Scripts".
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
}  // namespace script

}  // namespace kosmos
