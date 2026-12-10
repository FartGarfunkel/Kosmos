# Scripting in Luau

Scripts make things happen: doors that open, pickups, moving platforms, scores, simple AI. They are written in
**Luau**, a small and safe language (the one Roblox uses). There is nothing to compile. Save the file and the
running game uses the new version at once.

## Give something a script
1. Select an entity. In the Inspector use **Add component > Script**.
2. In the Script's **Behaviour** list, pick a script from *Scripts (Luau)*, or a built-in behaviour.
3. Its settings appear under it, as sliders, boxes and pickers.

New scripts go in your project's `scripts/` folder (the console command `script.new Name` makes one from a template).
The engine also has `data/scripts/door.lua`, `pickup.lua` and `spinner.lua` to copy from.

## A script
```
-- Spinner: turns its entity round an axis.
local Spinner = {
  props = { speed = 90, axis = vec3(0, 1, 0) },
  propInfo = { speed = { min = -720, max = 720, tip = "degrees per second" } },
}

function Spinner:update(dt)
  self.entity:rotate(self.props.axis, self.props.speed * dt)
end

return Spinner
```
- `props` are the script's **settings**. They show in the Inspector, are saved with the scene, and survive edits.
- `propInfo` is optional. It gives a setting a range (`min`, `max`), a description (`tip`), a `group`, a list of
  `options`, or a `type`. Types: `"entity"`, `"asset:model"`, `"asset:audio"`, `"color"`, `"curve"`, `"list"`.
- The functions are called by the engine: `start`, `update(dt)`, `lateUpdate(dt)`, `contact(ev)` (bumps and trigger
  zones), `stop`, and any name of your own. Other scripts call yours with `other:send("open")`.

## Useful things scripts can do
- `self.entity.position`, `:rotate(axis, degrees)`, `:lookAt(point)`, `:impulse(v)` (push it), `:destroy()`.
- `scene.find("Door")`, `scene.spawn("prefabs/crate.prefab.json", position)`, `scene.player()`.
- `input.pressed("jump")`, `input.down("use")`: the same actions as the keyboard and gamepad settings.
- `physics.raycast(origin, direction)`, `audio.play("synth:door_open")`, `terrain.dig(position, radius)`.
- `timer.after(2, function() ... end)`, `events.on("doorOpened", function(door) ... end)`.

- `store.unlock("first_kill")`, `store.addStat("jumps", 1)`, `store.submitScore("fastest_lap", ms)`: achievements,
  stats and leaderboards ([Achievements, leaderboards and stores](achievements-and-stores.md)).

Every function is listed in [the Luau API list](luau-api.md) and in **Help > Reference > Luau scripting API**.

## Scripts without an entity
A script in `scripts/autoload/` runs by itself while the game plays, with no entity: good for game rules, scores and
achievements. The sandbox project's `scripts/autoload/achievements.lua` is one.

## Editor help while you type
`script.defs` in the Console writes the API's type definitions into your project (`types/kosmos.d.luau`) with
settings for VS Code's Luau extension (luau-lsp): it then completes names and checks types as you type. Scripts are
also checked when you save them; type warnings go to the Problems panel.

## When a script has an error
The error appears in the **Problems** panel with the file and line. Click it to open the script at that line. A
script that runs too long is stopped and switched off until you save it again, so a mistake cannot freeze the
editor.

## Debugging a script
Open **View > Debugger**.

1. Set a **breakpoint**: put the cursor on a line in the Code panel and press **F9**, or pick the script in the
   Debugger panel and click left of a line number. A red dot marks it.
2. Press **Play**. When the script reaches that line, the game stops and the debugger fills the window: where it
   stopped, the **call stack**, the **locals** of the selected call (click a table to open it), its upvalues, and the
   source with the current line.
3. **Continue** (F5) runs on. **Step over** (F10) goes to the next line, **Step into** (F11) follows a call into the
   function, **Step out** (Shift+F11) runs until the function returns. **Stop playing** ends the game.

**Break on errors** (in the Debugger panel) stops where a script error happens, before it is reported.
**Pause at the next line** stops at whatever script code runs next. Breakpoints work while editing too, for tool
scripts. They are kept per project and only affect the editor. Exported games ignore them.

A file with breakpoints runs without optimisation, so every line and local is there to stop on.

From a terminal or an agent: `kctl debug.break door 12`, `kctl debug.state` (where, the stack, locals),
`kctl debug.step over|into|out`, `kctl debug.continue`, `kctl debug.onerror on`. While a script is held, only
`debug.*` and read-only commands run.
