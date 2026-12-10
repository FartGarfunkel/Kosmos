# Player mods

Players can add mods to a finished (exported) game: new items, changed data, scripts, components, pictures, sounds and
UI. Mods are add-ons for players: the game's developer doesn't need to do anything to allow them.

## For players

1. Put the mod (a folder, or a `.kmod` / `.zip` file) into the game's `mods` folder in your user folder, for example
   `~/.local/share/Sandbox/mods/` on Linux.
2. Start the game and open **Mods** on the title screen.
3. Switch mods **On** or **Off**, and move them **up** or **down**. Mods lower in the list load later and win where
   two change the same thing.
4. Press **Apply**. The world starts again with your mods.

Red text says why a mod can't load: it's made for another game or version, it needs another mod, or it conflicts
with one. Yellow text says two mods replace the same file. A mod whose scripts slow the game down too much is stopped,
and a notice says so.

In multiplayer, the server and every player need the same mods (except purely cosmetic ones). If you're missing one,
the join screen tells you which mod and version to install.

## For modders

Make a mod with the editor: **Project > Export Mod > New mod** (or `kctl mod.new mymod`) creates
`projects/<game>/mods/mymod/`. **Project > Export Mod > Pack mymod** makes `exports/mods/mymod-<version>.kmod` to
share. `projects/sandbox/mods/moonboots/` is a complete example.

```
mymod/
  mod.json        the manifest (below)
  thumb.png       the picture on the Mods page
  autoload/*.lua  scripts that run while the game plays
  components/*.lua  Luau components (see Add-ons): Add component > Mod: name
  scripts/*.lua   behaviours for the mod's prefabs ("lua:mods/mymod/scripts/x.lua")
  data/**.json    merged into the game's data
  ui/, assets/, prefabs/, ...  replace the game's file at the same path, or add new ones
```

```json
{
  "id": "mymod", "name": "My mod", "version": "1.0.0", "author": "me", "description": "What it changes",
  "thumbnail": "thumb.png",
  "game": "sandbox", "gameVersion": ">=1.0", "kosmos": ">=0.1",
  "requires": ["otherlib@^2"], "conflicts": ["rivalmod"],
  "network": "required",
  "permissions": []
}
```

- **Versions** can be `>=1.2`, `<2`, `^1.2` (same major version), `~1.2` (same minor version), `1.2` (any 1.2.x),
  or `*`.
- **network**: `required` (the default) means server and players must all have the mod. Use `client` for cosmetic
  mods that don't change the game.
- **Data**: a mod's `data/items/demo.json` is merged into the game's file of the same name. Objects merge key by key,
  so you only write what changes. Lists of `{"id": ...}` entries merge entry by entry; `{"id": "x", "_remove": true}`
  removes one, and `null` removes a key. New files are added. This works for items, recipes, effects, stats,
  factions, settings and translations (`data/lang/en.json`).
- **Your own files** are always at `mods/<id>/...` (for example a UIDocument path `mods/mymod/ui/panel.rml`).

## What mod scripts can't do

Mod scripts run in a sandbox:

- `files.read` sees only the mod's own folder.
- `files.write` writes only the mod's save data: `files.write("save/progress.json", ...)`, kept in
  `<user folder>/modsave/<id>/`.
- No engine commands (`run`), no processes, no way to replace the game's scripts.
- No network, unless the game allows it (project.json `"mods": {"allowHttp": true}`) and the mod asks for it
  (`"permissions": ["http"]`).
- A CPU budget per mod: by default 4 ms a frame for all its scripts together (project.json `"mods": {"cpuMs": 4}`).
  Over it for 2 seconds, its scripts stop.

A game can turn mods off entirely with project.json `"mods": {"enabled": false}`.

## Stores

Kosmos doesn't talk to any store. A store integration can add its downloaded ("subscribed") items with
`mods::addFolder(dir, "Workshop")` or `kctl mods.folder <dir> Workshop`. They show on the Mods page with that label.

Commands: `mods.list`, `mods.enable <id> [off]`, `mods.order <id> up|down|n`, `mods.apply`, `mods.install <file>`,
`mods.folder <dir>`, `mod.new <id>`, `mod.export <id> [dir]`. The game takes `--no-mods`, `--mods` (mods in other runs,
for testing) and `--mod-dir <dir>`.
