# Getting started

Kosmos is a game engine you use through its editor. You see your game world in the middle (the **Viewport**), the
things in it on the left (the **Hierarchy**), and the settings of what you selected on the right (the **Inspector**).
Everything you change happens at once: there is nothing to compile or reload.

## Your first five minutes
1. **Play.** Press **F5** (or the Play button above the view). You walk with **W A S D**, jump with **Space**, run
   with **Shift** and look with the mouse. A gamepad works too. **Esc** frees the mouse; **Shift+F5** stops.
2. **Stop and look around.** Hold the **right mouse button** in the view and use **W A S D** to fly; the mouse wheel
   changes the flying speed.
3. **Add something.** Use the **Create** menu, or **right-click the ground** in the view and pick from *Add here*.
   Try *Basic > Physics box*, then press Play and push it.
4. **Change it.** Click it to select it. The Inspector shows its settings: drag a number, tick a box, pick a colour.
   A small round arrow next to a value puts it back to the default.
5. **Move it.** Press **W** (move), **E** (rotate) or **R** (scale) and drag the arrows. **Ctrl+Z** undoes.
6. **Save.** **Ctrl+S** saves the scene into your project's `scenes/` folder.

> The **Getting Started** panel has a checklist for your project. Its boxes tick themselves as you go.

## Making a new game
**Project > New project...** shows the templates. Each one opens ready to play and has its own checklist:

| Template | What you get |
|---|---|
| Sandbox planet | A star system; players dig, shape and build on the planets |
| Driving: endless road | A flat world, a road that never ends, a car to drive |
| Voxel arena (shooter) | A block world, team spawn points, cover, a block-breaking tool |
| RPG village | Villagers walking about, a door, a sign, pickups, village music |
| Online multiplayer starter | Four spawn points and tools, ready to host and join |
| 2D platformer | A tilemap level, a player that runs and jumps |

The plain worlds (flat world, star system, empty stage, 2D level) are at the bottom of the list.

**Projects outside the engine folder.** A game can live anywhere: `kosmos --project /path/to/MyGame` opens it (a
folder with a `project.json`). The editor remembers it: **Project** lists it with "(external)", and the next start
opens it again. Its C++ code (`game/*.cpp`) builds like any project's (**F7**): the editor tells the build where the
project is. To build external projects from the command line too, list their folders when configuring:
`cmake -S . -B build -DKOSMOS_EXTRA_PROJECTS="/path/to/MyGame;/path/to/Other"`.

## Make your first game
Step-by-step tutorials, one for each kind of starter, from an empty project to a game you can give away:
- [A 3D walk-around](tutorial-walkaround.md): land, trees, things to push, a first script.
- [Driving](tutorial-driving.md): tune a car, shape the road, a lap timer with a leaderboard.
- [Space with ships](tutorial-space.md): walk on a planet, fly to orbit and to another planet.
- [A 2D platformer](tutorial-platformer.md): paint tiles, tune the jump, collect stars.
- [An RPG village](tutorial-rpg.md): chests, crafting, guards, a villager who talks.

## How each part works
[Scenes, entities and components](scenes-and-entities.md) · [Prefabs](prefabs.md) ·
[Scripting in Luau](scripting-luau.md) and [the Luau API list](luau-api.md) · [Input actions](input-actions.md) ·
[Game UI](game-ui.md) · [Audio](audio.md) · [Physics and vehicles](physics-and-vehicles.md) ·
[Animation and timelines](animation-and-timelines.md) · [AI and navigation](ai-and-navigation.md) ·
[Networking](networking.md) · [Saving games](saving-games.md) ·
[Achievements, leaderboards and stores](achievements-and-stores.md) · [Exporting](exporting.md)

## Where to go next
- [Editor basics](editor-basics.md): every panel and shortcut.
- [Making each game type](game-types.md): what to add for a sandbox, driving, shooter, RPG, online or 2D game.
- [Scripting in Luau](scripting-luau.md): make things happen with small scripts; no compiling.
- [Working with an AI agent](working-with-ai.md): you and an agent in the same scene.
- [When something goes wrong](troubleshooting.md): the Problems panel, and crash recovery.
