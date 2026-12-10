# Saving games

Two different things are saved in Kosmos:
- **Scenes** are what *you* build in the editor (**Ctrl+S**, see [Scenes, entities and components](scenes-and-entities.md)).
- **Save games** are where a *player* got to: the world as it is while playing, with everything moved, dug, built,
  picked up or broken, the players, and the time played.

## What players get
Every game has save slots with no work from you:
- **Pause menu > Save**: a new slot or over an old one; each has a picture, a title, the date and the time played.
- **Pause menu > Load**, and **Continue** / **Load** on the title screen. Press Y on a pad (or the delete key) twice
  to delete a slot.
- **Quick save** with **F5** and **quick load** with **F9** in a running game (not in the editor, where F5 is Play).
- **Autosave**: every few minutes into rotating slots. `save.autosave 5 3` saves every 5 minutes into 3 slots
  (0 minutes turns it off); it is kept in `project.json`.

In the editor: the **Saves** panel (**View > Game > Saves**) lists the slots with their pictures, and saves and loads while you
play. `save.game [slot] [title]`, `save.load <slot>`, `save.list` do the same from the Console. Loading starts Play
if needed; **Stop** still brings back the scene as you built it.

## What is in a save
Everything in the scene: every entity and its settings, the terrain's edits, building grids, the speed of things
that are moving, which entity each player controls, and each script's `props`. So a script that keeps its state in
`self.props` (a door's `open = true`, a chest's contents) is saved and loaded with no extra code.

Game C++ code can add its own sections: `saves::addHook("quests", write, read)` (the read side gets the game version
that wrote it, so old saves can be upgraded).

## Where saves go
In the player's user folder: `saves/<project>/<slot>/` (`save.ksav`, `meta.json`, `thumb.png`). Writing is safe: a
save is written to a new file first and the previous one is kept as a backup. `save.backup <slot>` makes a `.zip`
of a save, and `save.import` brings one back as a new slot.

**Cloud saves** copy the slots to Steam Cloud or a shared folder and back: see
[Achievements, leaderboards and stores](achievements-and-stores.md).

## Big worlds
For huge or endless worlds that change a lot (servers that run for weeks), a **world store** saves continuously in
small pieces instead of all at once: `world.open <name>`, `world.save`, `world.status`. Save slots then become instant
snapshots of it.

## In a network game
The host's (or the server's) game is the one saved. Clients can't save the shared world, and a save can't be loaded
while others are connected; load first, then host.

See also: [Scripting in Luau](scripting-luau.md) (`props`), [Networking](networking.md).
