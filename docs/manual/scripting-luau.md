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
