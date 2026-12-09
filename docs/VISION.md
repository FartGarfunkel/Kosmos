# Kosmos vision (the owner's goals)

Kosmos continues the idea behind DokuQuest, rebuilt on a new engine because the old one (a block game with smooth
terrain bolted on) could not give the result the owner wants (`REUSE.md` explains why). This file records what the
owner asked for, in their terms. Change it only when the owner changes direction.

## The engine
- A real game engine with a graphical, live editor, in the spirit of Godot, Unity, Unreal or WizardGenie. It is not a
  game with a main menu: it opens into the editor.
- The owner and an AI agent work in it **together, live**. With the editor open, the owner sees the agent's edits to the
  game and to the engine as they happen.
- From the editor you can run the game, inside the viewport or in its own window.
- A launcher comes later, for the released game: news, an updater, servers.

## The worlds
- Seamless smooth terrain with no cubes and no loading screens: planets like Astroneer and No Man's Sky, and Notch's new
  planet project "JordGlob" (`RESEARCH.md` §1).
- Real solar systems with real orbits, and an endless galaxy. True random generation of planets, creatures, flora and
  everything else.
- Tiny voxels down to 2.5 cm. Minecraft-like voxels and cube building are an option for players who want them, for
  houses and the like (Nerd Kingdom's TUG, Aaron Bishop's Lords of Uberdark).
- Real physics, including water physics.

## Playing
- Mining with multitools that dig, fill, flatten and smooth, upgradable like Astroneer's. Also pickaxes like Lords of
  Uberdark and Rising World: levelled up, enchanted, with gems set in them.
- Everything is physical. What you see is what you collide with. Dropped items fall and stay where they land.
- Placement is seamless and smooth, with free rotation (Astroneer). Torches and similar items go on smooth terrain and
  meshes (TUG, Uberdark, Rising World). No locking to a cube grid unless you are building on a grid.
- Ores must not blend their colour into the land around them.
- Network multiplayer and local split-screen co-op. Working code for both exists in DokuQuest and is to be ported.
- Queued from DokuQuest, to come back later:
  - Ships built from rooms on a grid.
  - Space stations: services, trade, missions.
  - Ship computers and floppy disks.
  - A multitool with tech upgrades.

## Ways of working
- Stay organised: few files, a clear layout, docs kept current. This makes the project easy for the owner and for
  agents, whose context is limited.
- Research the references, and record it in `RESEARCH.md`.
- Reuse DokuQuest code where it helps, never where it would limit Kosmos.
- Standing rules carried over from DokuQuest (confirm with the owner):
  - Full controller support in every menu.
  - No hunger mechanic.
