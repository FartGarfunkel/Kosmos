// mods.h: player mods (mods.cpp; MUST #30). Players install mods into a game (exported or not) by dropping a folder or
// a packaged .kmod/.zip into <user folder>/mods/; the game shell's Mods page lists them (enable, load order,
// description, thumbnail, problems and conflicts). Built on the add-on layout (addons.h), at the player's end:
//   mods/<id>/mod.json   {"id", "name", "version", "author", "description", "thumbnail": "thumb.png",
//                         "game": "sandbox", "gameVersion": ">=1.0", "kosmos": ">=0.1",
//                         "requires": ["other", "lib@^2"], "conflicts": ["x"], "network": "required" | "client",
//                         "permissions": ["http"]}
//   autoload/*.lua       run while playing (mod sandbox, below); components/*.lua: Luau component types (add-ons')
//   scripts/*.lua        behaviours its prefabs/scenes use ("lua:mods/<id>/scripts/x.lua")
//   data/**.json         merged into the game's data (items, recipes, effects, stats, factions, settings, lang...):
//                        objects key by key, lists of {"id": ...} entry by entry ({"id": "x", "_remove": true} drops one),
//                        in load order
//   anything else        (assets/, ui/, prefabs/, scenes/...) replaces the game's file at the same path, or adds one
// Its own files are always reachable as "mods/<id>/...". Scripts can never be replaced (a mod's code runs as the mod).
// The sandbox for a mod's Luau: files.* reads only its own folder and reads/writes only its save data (save/...
// -> <user>/modsave/<id>/), no run() of engine commands, http only if the game allows it (project.json
// "mods": {"allowHttp": true}) and the mod asks for it, and a CPU budget per mod (project.json "mods": {"cpuMs": 4}:
// over it for 2 s, its scripts stop). The game's own "mods": {"enabled": false} turns mod support off.
// Multiplayer: mods that change the game ("network": "required", the default) must match between server and client;
// a client missing one (or with one the server lacks) is told which. Store-neutral: addFolder() takes more folders of
// mods (a store's subscribed items). Mods are active in the game itself (--game, exported builds, --server; --mods
// forces them on); the editor works on the project as it is. Commands: mods.list, mods.enable <id> [off],
// mods.order <id> <up|down|n>, mods.apply, mods.install <file|folder>, mods.folder <dir>, mod.new <id>, mod.export <id>.
#pragma once
#include "core.h"

struct lua_State;

namespace kosmos::mods {

struct Mod {
  std::string id, dir, origin;          // origin: "user", or the label of an added folder
  std::string name, version, author, description, thumb;
  std::string game, gameVersion, kosmos, network = "required";
  std::vector<std::string> needs, conflicts, permissions;   // needs: the manifest's "requires"
  bool enabled = false;                 // the player switched it on
  bool active = false;                  // and it loads (compatible, its needs met): what the game uses now
  std::vector<std::string> problems;    // why it cannot load
  std::vector<std::string> warnings;    // files another mod also replaces (load order decides)
  std::string stopped;                  // its scripts were stopped (over the CPU budget)
};

void startup(int argc, char** argv);    // Engine::init, before any project data loads: scan, activate, the file overlay
bool on();                              // mods are part of this run
const std::vector<Mod>& list();         // every installed mod, in load order
const Mod* find(const std::string& id);
std::vector<std::string> files(const char* kind);   // the active mods' "autoload" / "components" (as "mods/<id>/...")
void extendDataFiles(const std::string& dir, std::vector<std::string>& files);   // kits' data/<dir>/*.json lists
std::string modOfCaller(lua_State* L);  // the mod whose code called this API function ("" for the game's own)
std::string modFilePath(lua_State* L, const std::string& mod, const std::string& path, bool write);   // files.* (errors out)
bool httpAllowed(const std::string& mod);
json netList();                         // for the join handshake: the mods that must match ([{id, version}])
std::string checkPeer(const std::string& theirs);   // the server: "" or why this client cannot join
void addFolder(const std::string& dir, const std::string& origin);   // more mods (a store's subscribed items)
void registerMods();                    // commands, the Mods page, the CPU watch
void editorMenu();                      // the editor's Project > Export Mod (pack a project's mods/<id>/, New mod)

}  // namespace kosmos::mods
