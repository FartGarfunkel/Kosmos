# Making each game type

Every template in **Project > New project** is a working start. Here is what to add next for each kind of game.

## Sandbox (planets, digging, building)
- **Player tools** (Create > Gameplay) let players dig, add, flatten, smooth and paint the land, and build with
  voxel blocks from 2.5 cm to 1 m. Select *Player Tools* to change the brush size, strength, reach and materials.
- Materials are listed in `data/materials.json` (copy it into your project's `data/` folder to change them).
- **Grids** made by the build tool can be made physical: select one and set *physicsMode* to *Dynamic*. It then
  falls and tumbles in Play.
- Space: the **Universe** panel shows the star system; time can run faster to watch orbits.

## Driving
- **Create > Vehicles** has a car, a truck, a motorbike and a tank. **F** (pad **Y**) gets in and out.
- A vehicle's **Vehicle** settings tune it: mass, engine torque, gears, grip, suspension.
- **Create > World > Endless road** builds a road ahead of the player for ever. A **Road** (spline) is a road you
  shape yourself: select it and drag its points.
- Trees and grass: **Create > World > Pine forest / Grass**. They are scattered by rules (slope, height, density).

## Shooter (voxel arena)
- **Spawn points** (Create > Gameplay) have a *team* number.
- The **TerrainTool** in *Dig* mode breaks blocks; the arena template uses it as a block blaster.
- Hosting: the **Network** panel (View > Online) or the console command `net.host`. Test with a second window
  (F6, Run in window) that joins `127.0.0.1`.
- Weapons, health and teams come as ready-made gameplay kits. Until then they are small scripts: see
  [Scripting in Luau](scripting-luau.md).

## Gameplay kits (any game)
Ready-made pieces for the things most games need, in **Create > Gameplay** and **Create > Characters**:
- **Chest with items**: players open it with **E** (pad **X**) and move items between it and their backpack.
- **Crafting stations** (workbench, forge): recipes from `data/recipes`, items from `data/items`. Add your own items
  in your project's `data/items` folder.
- **Item pickups**: coins, wood, bandages lying in the world.
- **Door (press E)**: an Interactable. Set *Needs* to an item (`key`) to lock it.
- **Guard (AI brain)**: sees and hears players, shouts, chases, hits, and runs away when hurt. Its behaviour tree is
  `data/ai/guard.xml`.
- **Water pool**: players swim; things float or sink by their weight.
Players get health and a backpack through the project's `kits` setting (the RPG and online templates have it). The
**Gameplay** panel shows what the kits hold.

## RPG
- **NPCs** (Create > Characters) walk on the navigation mesh. Their **NavAgent** mode is *Wander*, *Patrol* (points
  you list), *Follow* (an entity, or player 1) or *MoveTo*.
- **Pickups**, **doors** and **trigger zones** (Create > Gameplay) are scripts you can open and change.
- Signs and dialogue boxes are **UI documents** (Create > UI). They are `.rml` files, which look like web pages; save
  one and it changes at once.
- **Music zones** (Create > Audio) change the music where the player is.

## Online world
- Any project can be played online: one player hosts, the others join. Things you build and dig are sent to
  everyone.
- A **dedicated server** runs without a window: `kosmos --server --project <name>`.
- The online starter has four spawn points, so players do not appear on top of each other.

## 2D
- Press the **2D** button above the view. Paint tiles with the **Tile Palette**, place sprites, and add 2D lights.
- The player is a **Platformer2D**: its settings are run speed, jump height, coyote time and so on.
- Tiles can be dug and placed while playing (TileDigger2D).
