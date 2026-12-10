# Exporting: giving your game to people

## Make a build
**Project > Export (standalone build)** (Console: `project.export [folder]`). Kosmos writes a folder,
`dist/<project>/` in the Kosmos folder unless you name another, holding:
- the program and the engine, and your game's compiled code (if it has any);
- the engine's data, shaders and assets, and your project (scenes, scripts, models, sounds, UI), without its C++
  sources;
- `play.sh`, which starts the game;
- `licenses/`: the licence of every library inside (keep it with the game: the licences ask for that).

Zip the folder and share it. Players unzip it and run `play.sh`.

## What players see
The exported game starts on its **title screen** (Continue, New game, Load, Multiplayer, Options, Credits, Quit), in
its own window with no editor. Its saves and settings go in the player's own folder
(`~/.local/share/<Your Game Name>/`), not the editor's.

Before exporting:
- Set the game's *Name* and *Start scene* in **Project > Project settings...**, and give it a version in
  `project.json` (`"version": "1.0"`). The version shows on the title screen and is stored in each save, so later
  versions can read old saves.
- Credits: add `"credits": ["Made by ...", "Music by ..."]` to `project.json`, or a `CREDITS.md` file in the project.
  The Credits screen lists them above the engine's and the libraries'.
- Try the game the way players get it: **F6** (Run in window) runs it in its own window; the exported folder's
  `play.sh` runs it exactly as players will.

## Platforms
Exports are for Linux today, built on the computer that exports. Windows builds are being worked on; macOS needs a
new graphics backend and comes later. A build with the Steam store includes the Steam library by itself (see
[Achievements, leaderboards and stores](achievements-and-stores.md)); uploading to Steam is done with Valve's own
tools.

## Dedicated servers
The same folder runs a server with no window: `./kosmos --server --project projects/<name>`. See
[Networking](networking.md).
