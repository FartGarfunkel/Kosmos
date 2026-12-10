// savegame.h: save games for any project. A save is the running game's scene (terrain edits, grids, every entity
// and component, script props), runtime state the scene file doesn't hold (body velocities, which entity each local
// player controls, play time), and data that game code and engine systems add through hooks.
//
// Files: user()/saves/<project>/<slot>/save.ksav (deflated msgpack), meta.json (for fast listing), thumb.png.
// Writing happens on a job thread and is atomic (temp file + rename, the previous save kept as save.ksav.bak).
// Commands: save.game [slot] [title], save.load <slot>, save.list, save.delete <slot>, save.info <slot>,
//           save.autosave [minutes] [slots], save.quick, save.quickload, save.rename <slot> <title>,
//           save.backup <slot>, save.import <zip>. Input actions quick_save / quick_load.
// Panel: "Saves" (list with thumbnails, save, load, delete, autosave settings).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "core.h"

namespace kosmos {

struct SaveSlotInfo {
  std::string slot;          // folder name: "quick", "autosave-1", "slot-3", or any name the game picks
  std::string title;         // shown to players ("Before the boss")
  std::string scene;         // the scene's name when saved
  std::string savedAt;       // local time, "2026-12-09 18:40"
  i64 unixTime = 0;
  double playSeconds = 0;    // total play time of this playthrough
  std::string thumb;         // absolute path of thumb.png ("" if none)
  std::string gameVersion;   // project.json "version" when saved
  bool autosave = false;
  size_t bytes = 0;
};

namespace saves {
// Save the game being played (in Play, Game mode or on a server). Returns false if nothing is playing.
// The scene is captured now; compression and writing run on a job. A thumbnail is taken from player 1's view.
bool save(const std::string& slot, const std::string& title = "");
// Load a save: starts Play if needed (Stop still returns to the edited scene), replaces the world, restores players,
// velocities and hook data. Not while other players are connected (a network session's world belongs to all of
// them); hosts can load before others join.
bool load(const std::string& slot);
bool remove(const std::string& slot);
bool exists(const std::string& slot);
std::vector<SaveSlotInfo> list();              // newest first
std::string slotDir(const std::string& slot);  // user()/saves/<project>/<slot>
bool rename(const std::string& slot, const std::string& title);   // the title players see
// Backups (from DokuQuest's world backups): a save as one .zip in user()/backups/<project>/, and back in as a new slot
bool backup(const std::string& slot, std::string& zipOut, std::string& err);
bool importBackup(const std::string& zip, std::string& slotOut, std::string& err);
std::vector<std::string> backups();            // .zip files in the backups folder, newest first
double playTime();                             // seconds played in this playthrough (carried by saves)
bool busy();                                   // a save is being written

// Extra state for saves: `key` names a section of the save. `write` returns its JSON when saving; `read` gets it back
// on load (with the game version that wrote it, for migrations). Registered from game modules too (dropped on reload).
using SaveWriteFn = std::function<json()>;
using SaveReadFn = std::function<void(const json& data, const std::string& gameVersion)>;
void addHook(const std::string& key, SaveWriteFn write, SaveReadFn read);
void removeHook(const std::string& key);
void dropModuleHooks(int module);   // the engine calls this when a game module unloads

// World stores (worldstore.h) keep the same runtime state and hook sections as slots. When a world store is open, a
// slot is a snapshot of it (user()/saves/<project>/<slot>/world/: hard links, so a big world saves in milliseconds) and
// loading one puts it back as the world; otherwise slots are save.ksav as before.
json captureRuntime();                                  // velocities, which entity each local player drives, time scale
void restoreRuntime(const json& runtime, double playSeconds);
json captureHooks();                                    // every addHook section
void restoreHooks(const json& data, const std::string& gameVersion);
}  // namespace saves

void registerSaveGames();   // components, commands, panel, autosave and quick save/load

}  // namespace kosmos
