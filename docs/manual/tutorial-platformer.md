# Make your first game: a 2D platformer

A side-on level of painted tiles, a hero who runs and jumps, lanterns that light the caves, and stars to collect.

## 1. Make the project
**Project > New project...**, a name (`my_platformer`), **2D platformer**, **Create and open**. The project comes
with placeholder art in `assets/` (a hero with run and jump animations, tiles, crates, a lantern, a sky with hills)
and a level to start from.

## 2. Play
**F5**. Run with **A / D** (or the left stick), hold **Shift** to run faster, jump with **Space** (pad **A**). Hold
the jump button longer to jump higher. The left mouse button digs tiles out of the ground and the right one puts
them back (the hero's *Digger*). **Shift+F5** stops.

## 3. Paint the level
1. Press the **2D** button on the viewport bar. The view looks straight at the level; the wheel zooms, the right or
   middle mouse button pans.
2. The **Tile Palette** panel opens. Pick a tile and paint with the left mouse button (**B**). **E** erases,
   **G** fills an area, **I** picks the tile under the mouse.
3. Ground tiles join up by themselves (autotiling): paint a rough shape and the edges and corners sort themselves out.
4. **V** goes back to selecting: click a crate or the lantern and drag it.

The **Tileset** panel says what each tile is: solid or not, how slippery, whether it glows.

## 4. Tune the jump
Select **Player**. Its **Script** behaviour is **Platformer2D**; its settings are:
- *speed* and *runMultiplier*: how fast it runs; *accel* and *airAccel*: how quickly it gets there.
- *jumpSpeed*: how high it jumps; *fallGravity*: how fast it comes down; *maxFall*.
- *coyoteTime*: a moment after running off an edge when a jump still works; *jumpBuffer*: a jump pressed just
  before landing still happens; *airJumps* 1 gives a double jump.

Change them while playing: the next jump uses them.

## 5. Stars to collect
1. Select the **Lantern** (it hangs on a chain in the cave), press **Ctrl+D** to copy it, and rename the copy
   `Star` (**F2**). Move it above a gap.
2. In the Inspector: remove its **Joint2D** (the small **x** on the component's header: the star needs no chain),
   set **Body2D** *type* to *Static*, and tick **Collider2D** *sensor* (it notices the player instead of blocking it).
3. In the Console type `script.new Pickup2D`, double-click `scripts/pickup2d.lua` in the Assets panel, and replace
   the text with:

```
-- Pickup2D: the player collects it (a sensor Collider2D); counts a stat and plays a chime.
local Pickup2D = { props = { stat = "stars" } }

function Pickup2D:contact(ev)
  if ev.kind ~= "TriggerEnter" or not ev.other then return end
  if ev.other.behaviour ~= "Platformer2D" then return end
  store.addStat(self.props.stat, 1)
  audio.play("synth:pickup_chime")
  self.entity:destroy()
end

return Pickup2D
```

4. **Ctrl+S**, then on the Star **Add component > Script** and pick `lua:scripts/pickup2d.lua`.
5. Copy the star round the level (**Ctrl+D**, drag). Play and collect them. `store.stat stars` in the Console says
   how many you have; [Achievements, leaderboards and stores](achievements-and-stores.md) shows how to give an
   achievement for 20 stars.

## 6. Light it
The level has an *Ambient Light* and a *Sun Light* (both **Light2D**). Lower the ambient's *intensity* and the
lantern and the hero's *Lamp* light the caves: their Light2D has *color*, *radius*, *intensity* and *flicker*.

## 7. Save and share
**Ctrl+S** saves the scene. **Project > Export (standalone build)** makes a folder to give away ([Exporting](exporting.md)).

## Where next
- [Animation and timelines](animation-and-timelines.md): the hero's clips come from an Aseprite export
  (`assets/hero.json`); a timeline can move a platform or play a short scene.
- [Input actions](input-actions.md): add a "dash" button.
- [Game UI](game-ui.md): a star counter on screen.
