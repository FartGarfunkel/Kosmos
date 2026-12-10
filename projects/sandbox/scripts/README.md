# Sandbox scripts (Luau)

Examples of the engine's scripting (`engine/script.h` has the whole API). Open `scenes/scripting.json` and press Play:
boxes from the spawner fall into the green trigger zone, which opens the door; the bar spins, the blue platform
patrols, and walking into a lantern picks it up.

| Script | Shows |
|---|---|
| `spinner.lua` | the smallest behaviour: `update(dt)`, props, `Entity:rotate` |
| `door.lua` | a hinge `Joint` driven by `Entity:motor`; custom events `open`/`close`; sounds; state that survives saves |
| `trigger_zone.lua` | `contact(ev)` on a sensor (TriggerEnter/Exit), calling another entity's script with `send` |
| `patrol.lua` | waypoints in props (vec3 lists), moving a kinematic body, `require("util")` |
| `spawner.lua` | `timer.every`, creating entities with components (`e:add("RigidBody", {...})`), `destroy` |
| `pickup.lua` | a trigger that plays a sound (`audio.play`), tells everyone (`events.emit("pickup", ...)`), removes itself |
| `util.lua` | a module (`require`); editing it hot-reloads the scripts that use it |

Attach a script: `script.attach <entity> scripts/door.lua` (or a Script component with behaviour `lua:scripts/door.lua`).
Try things live in the console: `lua scene.find("Door"):send("open")`, `lua selected.props`, `script.list`.
