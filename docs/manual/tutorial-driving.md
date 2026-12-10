# Make your first game: driving

A car on an endless road, tuned the way you like, with a lap gate that times you and keeps your best times on a
leaderboard.

## 1. Make the project
**Project > New project...**, a name (`my_drive`), the **Driving: endless road** template, **Create and open**.
You get a flat world, a road that is built ahead of you for ever, a car at the start, and a checklist in the
**Getting Started** panel that ticks itself as you go.

## 2. Drive
1. **F5** (Play). Walk to the car and press **F** (pad **Y**) to get in.
2. **W / S** (or the triggers RT / LT) speed up and brake, **A / D** (or the left stick) steer, **Space** (pad **B**)
   is the handbrake, **R** puts the car back on its wheels. **F** gets out again.
3. **Shift+F5** stops. The car is back where it was.

## 3. Tune the car
Select **Car** in the Hierarchy. Its **Vehicle** component has the settings, in groups:
- *Engine*: `maxTorque` (pulling power), `gears`, `drive` (rear, front or all wheels).
- *Tyres*: `grip` (try 0.6 for ice, 2 for a race car), `maxSteerDeg`, `brakeTorque`.
- *Suspension*: `suspFrequency` (stiffness), `suspDamping`, `antiRoll`.
- `mass` and `comOffset` (a lower centre of mass rolls less).

Change a value while playing and drive again: it applies at once. Other vehicles are in **Create > Vehicles**
(truck, motorbike, tank).

## 4. Change the road
Select **Endless road**. *straightness*, *minRadius* (the tightest curve) and *keepHeading* change how it winds;
*width* and *lanes* change how it looks. Add trees beside it with **Create > World > Pine forest**.

## 5. A lap gate with a leaderboard
1. **Create > Gameplay > Trigger zone**. Put it across the road in front of the car (**W** to move, **R** to scale
   it wider than the road).
2. In the Console type `script.new LapGate`, then double-click `scripts/lapgate.lua` in the Assets panel and replace
   its text with:

```
-- LapGate: the time between two passes through this trigger zone, and a leaderboard of the best ones.
local LapGate = { props = { board = "fastest_lap" } }

function LapGate:contact(ev)
  if ev.kind ~= "TriggerEnter" or not ev.other then return end
  local now = scene.time
  if self.startedAt and now - self.startedAt > 5 then
    local ms = math.floor((now - self.startedAt) * 1000)
    store.submitScore(self.props.board, ms)
    run(string.format('ui.notify "Lap: %.2f s"', ms / 1000))
  end
  self.startedAt = now
end

return LapGate
```

3. **Ctrl+S**. Select the trigger zone, and in its **Script** component pick `lua:scripts/lapgate.lua` as the
   *Behaviour* (it was *Checkpoint*).
4. Make the board sort the smallest time first: create `data/achievements.json` in the project with
   `{"leaderboards": [{"name": "fastest_lap", "sort": "ascending"}]}`.
5. Play: drive through the gate, turn round, drive through again. The lap time shows at the top right.
   `store.scores fastest_lap` in the Console lists the best times.

> On Steam the same `store.submitScore` call posts to the Steam leaderboard. See
> [Achievements, leaderboards and stores](achievements-and-stores.md).

## 6. Save and share
**Ctrl+S** saves the scene. **F6** runs it in its own window; **Project > Export (standalone build)** makes a folder
to give away ([Exporting](exporting.md)).

## Where next
- [Physics and vehicles](physics-and-vehicles.md): damage, parts, trailers, hovercraft.
- [Audio](audio.md): engine sounds are made live from the car's speed and revs; add music zones.
- [Networking](networking.md): race with friends.
