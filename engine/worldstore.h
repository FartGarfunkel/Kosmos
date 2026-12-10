// worldstore.h: worlds that save continuously and incrementally (docs/audit/B_world.md §5, items 2, 4, 5, 11).
// A world store is a folder (user()/worlds/<name>/, a dedicated server's --world):
//   world.json                 kosmos.world/1: name, times, versions, its terrains' baked sequence
//   scene.kscn                 the always-loaded scene ("KSCN", CRC32, deflated msgpack): every entity, terrains by
//                              reference (their live edit tail), runtime state (velocities, players), saves:: hook data
//   players/<key>.json         player records (players:: below), one file each
//   grids/<guid>.kvx           voxel grids ("KGRD", CRC32, KVX1), rewritten only when the grid changed
//   cells/<frame>/c.X.Y.Z.kcel streamed entities (the Streamed component) by place, loaded round stream sources
//   terrain/<guid>/r.X.Y.Z.kreg  region files of baked chunks (8^3 level-0 chunks a region; coarser levels by their
//                              corner): "KREG", a table (key, offset, length, CRC32, time, level, chunk), then blobs.
//                              Whole files, replaced atomically, never changed in place (so snapshots are hard links)
//   terrain/<guid>/meta.json   the baked layer's sequence and lineage (written after its region files)
//   terrain/<guid>/journal.kedl  append-only live edits since the last bake ([type][seq][32 B][CRC32]), fsync'd every
//                              second: a crash loses at most about a second of digging
// Every write runs on one IO thread: temp file, fsync, rename, fsync of the folder. The main thread only captures:
// edits as they happen (32 bytes each), the scene in slices of at most ~1.5 ms a frame, players when they change.
// Baked chunks reach the terrain lazily: the region tables are read when a terrain is attached (stubs), a region's
// chunks when the terrain first wants one of them (PlanetTerrain::onMissing -> the IO thread -> addBaked).
// Save slots in a world are snapshots of this folder (hard links + a copy of the journal): see savegame.cpp.
#pragma once
#include <functional>
#include <string>

#include "core.h"

namespace kosmos {

class Scene;
class Entity;
struct Terrain;

namespace world {
struct Options {
  double autosaveSeconds = 60;    // incremental saves (project.json "world": {"autosaveSeconds": 60, ...})
  double sliceMs = 1.5;           // the scene capture's main-thread time per frame
  bool bake = true;               // terrains bake old edits (PlanetTerrain::bake)
  int bakeMinEdits = 128;
  double bakeKeepSeconds = 8;
  // entity cells: entities with a Streamed component live in cells/<frame>/c.X.Y.Z.kcel by where they are (cells of
  // cellSize metres in their planet's or flat land's frame), are made when a stream source comes within loadRadius and
  // are saved and removed past unloadRadius
  double cellSize = 128, cellLoadRadius = 192, cellUnloadRadius = 320;
};
Options& options();
// mount a world folder (made if missing; an old worlds/<name>/scene.json is read once and becomes a store). It does not
// touch the scene: load() plays what it holds, attach() makes the scene now being played its content.
bool open(const std::string& dir, std::string* err = nullptr);
bool isOpen();
const std::string& dir();
std::string name();
bool hasScene();                  // the folder holds a saved scene (else it is new)
bool load(Scene& sc);             // the stored scene, in place (terrains attached, their baked ground as stubs)
void attach(Scene& sc);           // terrains (journal, baking, stubs) and players of this scene belong to the store now
void close(bool save = true);     // save everything and wait for the disk (quit, server stop)
// save the world: the scene is captured in slices over the next frames (no hitch), the rest on the IO thread. wait =
// capture now and wait for the disk (quit, SIGTERM). done (main thread) runs once it is on disk.
void save(bool wait, std::function<void(bool ok)> done = nullptr);
bool saving();
// the folder as it is on disk once the pending writes are in, as hard links (the journal copied) under `to`
void snapshot(const std::string& to, std::function<void(bool ok)> done);
// put a snapshot back as this world (the live folder's files replaced) and reload it into the scene
bool restore(const std::string& from, Scene& sc);
json status();                    // for world.status and the Saves panel
void update(double dt);           // per frame (engine update hook)
void flushIo();                   // wait for the IO thread (tests, quit)
}  // namespace world

// Player records (DokuQuest players/<name>.json): what a world keeps of each player, keyed by identity (an account id or
// a lower-case name). The network (net_players.cpp) fills them on leave/drop/autosave and hands them back on join;
// split-screen and single player can use them too. In a world store they are players/<key>.json; otherwise one file
// per scene in user()/netplayers/.
namespace players {
std::string keyFor(const std::string& nameOrId);   // lower-case, file-safe
json get(const std::string& key);                  // null if none
void set(const std::string& key, const json& record);   // written on the next save
void erase(const std::string& key);
std::vector<std::string> keys();
json all();
void replaceAll(const json& records);              // (a save slot's records)
void load(const std::string& file);                // the no-store file (merged: records already here stay)
void save();                                       // write dirty records now (store) or the no-store file
// game data in a record: write(entity, record) when it is captured, read(entity, record) when it is applied. Hooks
// from a game module are dropped with it.
using WriteFn = std::function<void(const Entity&, json& record)>;
using ReadFn = std::function<void(Entity&, const json& record)>;
void addHook(const std::string& name, WriteFn write, ReadFn read);
void runWriteHooks(const Entity& e, json& rec);
void runReadHooks(Entity& e, const json& rec);
}  // namespace players

void registerWorldStore();   // update hook, shutdown flush, world.* and players.* commands
void playersDropModuleHooks(int module);

}  // namespace kosmos
