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
| `kit_door.lua` | the interaction kit: `function Door:interact(user, args)` on a locked door (its Interactable needs the key, hold 1 s) |
| `kits_example.lua` | the gameplay kits from Luau: behaviour-tree nodes (`ai.action`, `ai.condition`, used by `ai/taunter.xml`), kit events (`hurt`, `interact`, `events.on("died")`), `items`, `stats`, `dice` |

Attach a script: `script.attach <entity> scripts/door.lua` (or a Script component with behaviour `lua:scripts/door.lua`).
Try things live in the console: `lua scene.find("Door"):send("open")`, `lua selected.props`, `script.list`.

Gameplay kits demo: open `scenes/kits.json` and press Play (or `kits.demo` in any flat world). E / pad X interacts,
left mouse / RT swings, I / Tab / pad Y opens the inventory. Guards patrol, see you, chase, hit and flee when hurt.
