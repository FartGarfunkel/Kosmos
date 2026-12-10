# Audit B: world, terrain, voxels, procgen, space, streaming, persistence, save games

Auditor B (read-only), 2026-12-09. Sources:
- **Kosmos** main at `cf2b6bf`: `engine/planet.*`, `voxel.*`, `space.*`, `scene.*`, `savegame.*`, `app.cpp`, `net_repl.cpp`, `net_server.cpp`, `project.cpp`, `projects/kosmos/game/game.cpp`.
- **DokuQuest-Smooth**:
  - world: `src/world/{world,region,chunk}.*`;
  - generation: `src/gen/{generator.h,planet_record.h,terrain_layers.h,scatter.h,tree_grow.h,far_life.h,galaxy.h}`;
  - sim and UI: `src/common/{seeds.h,fs.cpp}`, `src/sim/{level.*,seamless.h,portals.h}`, `src/net/server_host.cpp`, `src/client/{session,split}.cpp`, `src/ui/worlds.cpp`, `src/render/distant*.cpp`.
- **References** in `~/.cache/kosmos-ref`: godot_voxel, solar_system_demo, terrain3d, torque3d forest, cubiquity, godot core/io.
- **Worktrees** I only looked at (not audited): world (`6331097`: scatter, splines, shapers, origin.cpp, plane keys ±33,000 km); voxel (DC, voxel_grid); netcode.

Effort: S ≤ 1 agent-day · M 2–4 days · L 1–2 weeks. Impact ★ to ★★★. All costs below are estimates from reading the code, not
measurements, unless marked *measured*.

---------------------------------------------------------------------------------------------------------------------
## 0. Summary
1. **Kosmos's terrain core is the best of the three and should stay.** It has:
   - one SDF + material channel, with exactly-drawn colliders;
   - a whole-planet octree from orbit to 25 cm;
   - edits replayed at every LOD;
   - Kepler rails, double-precision frames and a 64-bit galaxy.
   DokuQuest's block+distance hybrid and its separate far-terrain renderer are what Kosmos already escaped.
2. **Kosmos's persistence will not scale, and it is split in two.**
   - Every save, Play press, editor undo (×40), Stop, and network join serialises the WHOLE scene to JSON on the main
     thread. That includes the full `SdfEdit` log as JSON objects (`scene.cpp:164`, `app.cpp:481`, `editor.cpp:89`,
     `net_repl.cpp:835`).
   - The edit log is copied on every edit (`planet.cpp:759`) and scanned linearly by every `density()`,
     `materialAt()`, `fillChunk()` and raycast (`planet.cpp:169`, `183`, `216`).
   - Digging adds an edit every 0.07 s (`game.cpp:183`), about 14/s. At 50k edits one aim raycast (~630 `density()`
     calls) does about 31M box tests, an estimated 30–60 ms.
   - There are two disconnected persistence paths: `worlds/<name>/scene.json` (pretty JSON, written on the main
     thread from the pause menu, `app.cpp:682`) and `saves/<project>/<slot>` (`savegame.cpp`).
   - **A dedicated server never saves its `--world`.** `net_server.cpp` has no save on quit. Its autosaves go to save
     slots that `--world` never reads, and `saves::load` refuses to run on a server (`savegame.cpp:471`).
3. **DokuQuest is better at the long-lived world**:
   - a continuous world folder with dirty-chunk region files;
   - player records by name;
   - a pinned `genVersion` (28 documented versions) with a terrain-upgrade button;
   - stream anchors with hysteresis and remote-player anchors;
   - seamless bands and portal windows;
   - a disciplined seed tree (`Purpose` salts);
   - data-driven terrain layers and planet records;
   - scatter rules with stable ids (only removals are stored).
4. **Recommended persistence design**, one WorldStore for both kinds of game (§5):
   - the edit log becomes a journal and wire format;
   - edits are baked per chunk (quantised SDF + material, with LOD mips) into region files, or SQLite on servers;
   - entities get 64-bit GUIDs and live in streamed cells;
   - players get records;
   - save slots become cheap hard-linked snapshots of the store.
5. **No loading screens** needs a StreamingManager (§6):
   - sources: players, remote players, anchors and look-ahead;
   - separate IO, CPU and GPU budgets;
   - time-sliced cell instantiation;
   - readiness gates instead of screens;
   - systems, interiors and saves loaded without `Scene::clear()`.

---------------------------------------------------------------------------------------------------------------------
## 1. Best-of table

| Feature | Kosmos today | DokuQuest | Best external (paths in `~/.cache/kosmos-ref`) | Compat. | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| **Terrain representation & meshing** | 1 SDF + 1 material (`planet.cpp:192-264`); surface nets + skirts, or Blocks style (`voxel.h:74-78`); lattice-interpolated fill | Block ids + i8 land distance per cell (`world/land.h`), "block wins". `landDualVertex` (QEF sharp features) is the one good piece | `binarymeshfitting` (manifold DC + QEF); `godot_voxel/meshers/transvoxel`; voxel worktree `voxel_dc.cpp` | Kosmos is the base; the DQ QEF snippet ports in | **KEEP** Kosmos. **MERGE** the voxel agent's DC as a "sharp" style; port `landDualVertex` only if DC stalls | M | ★★ |
| **LOD & seams** | Octree of 32³ nodes, split at 4 node sizes; parent drawn until all children are ready (`planet.cpp:421-465`); skirts; 6 ms upload budget; 240-frame eviction; no horizon culling or morphing | 2D quadtree of distant voxel tiles (2..512 blocks, out to 16,384), a separate renderer fed by summaries of real chunks (`render/distant.h`, `distant_build.cpp`) | `godot_voxel/terrain/variable_lod/voxel_lod_terrain_update_octree_streaming.cpp` and `..._clipbox_streaming.cpp` (clipbox streaming, transition masks) | Kosmos is the better model | **KEEP**. **IMPROVE**: horizon + frustum culling in `select()`, priority by time-to-reach, 0.3 s cross-fade on swap, transvoxel only if skirts show | M | ★★ |
| **Edit storage at scale** | Unbounded ordered `EditList` vector in the scene JSON. Copy-on-write copies the whole list per edit; O(E) scans per sample, raycast and chunk; ~150 B of JSON per edit | Only modified chunks, in region files: `DQR1` = 1024-entry offset table for 32×32 chunks, zlib per chunk, palette by block **key**, tagged trailing sections (`world/region.cpp`, `chunk.cpp:95-247`) | `godot_voxel/storage/voxel_data.cpp` (LOD0 edited blocks + half-res mips up the chain, l.318, 432); `streams/region/region_file.cpp` (512 B sectors, 3-byte index + 1-byte count); `streams/sqlite/` (table `blocks(loc INTEGER PK, vb BLOB, instances BLOB)`, write-behind cache); `cubiquity/src/library/storage.cpp` (SVDAG, for grids) | Edits stay the wire/undo format; baked chunks sit under them | **MERGE**: a spatial index now; bake per chunk with mips into region files / SQLite; the log keeps only the unbaked tail (§5.4) | L | ★★★ |
| **World streaming & async gen** | Terrain only: jobs by priority, budget = threads×6 − in flight, physics chunks first (prio −1, 14 m); all entities always loaded; nothing streamed from disk | `StreamAnchor{pos, radius, nearDims}`; keep radius+1, unload at radius+3; max in flight threads×4+4; unload 2 ms per frame, **saving dirty chunks as it goes**; host keeps remote players loaded (`LevelNet::streamAnchors`, `level.h:62`); render layers add anchors (`session.h`); populate after neighbours (`world.cpp:487`) | `godot_voxel/terrain/voxel_viewer.cpp` (viewers carry a network peer id); Godot `core/io/resource_loader.h:249` (`load_threaded_request`); UE World Partition (RESEARCH §24) | DQ's anchor model maps 1:1 onto Kosmos lodViewers/physicsViewers | **PORT** anchors and hysteresis into an engine StreamingManager; add entity cells (§6) | L | ★★★ |
| **Persistence model** | Snapshot slots: `save.ksav` = KSAV + deflated msgpack of `Scene::save()` + runtime + hooks. Separate `worlds/<n>/scene.json` from `saveWorld()`. Nothing incremental | Continuous folder: `level.json`, `entities.json`, `players/<name>.json`, `realm<N>/region/d<dim>/r.x.z.dqr`; autosave every 60 s; dirty chunks saved on unload (`level.cpp:360-368`, `world.cpp:500-612`) | Minecraft Anvil and Bethesda changed-forms (RESEARCH §24); godot_voxel streams | Different, but one store can serve both | **MERGE** into one WorldStore; slots become frozen snapshots of it (§5) | L | ★★★ |
| **Autosave, backups, versioning, migration** | Rotating autosave slots, temp+rename+`.bak` fallback, zip backup/import/rename (ported in `cf2b6bf`), `FILE_VERSION` 1, `gameVersion` passed to hooks. Missing: no fsync, no CRC, no generator version, no per-component migration; scene JSON built on the main thread | Autosave waits up to 15 s for moving bodies to settle (`level.cpp:351`); `genVersion` 3→28 with notes (`gen/generator.h:75-105`), old saves default to 3 (`level.cpp:70`); per-far-world land versions (`level.cpp:87-123,140`); "older terrain (Edit to upgrade)" (`ui/worlds.cpp:336-340,513-522`); backfill of missing data on old chunks (`world.cpp:417-420`); trailing sections old readers skip (`chunk.cpp:133-146`) | SQLite `meta(version…)` (`godot_voxel/streams/sqlite/connection.cpp:227`) | Direct | **PORT** genVersion + upgrade; **ADD** CRC32 (`mz_crc32`), fsync, TLV sections, `migrate(json&, from)` per component type | S–M | ★★★ |
| **Per-player records** | None. Players are scene entities; `Script::props` hold per-player state; slots store (local index → entity) only | `players/<name>.json`: loaded on join (`server_host.cpp:384`), saved on leave (`:463`) and in `saveAll` (`:500`); couch players by name (`split.cpp:131,160`); "traveller" carry-over with sanitising (`recordToKeep`, `:445`) | Nakama storage for MMO accounts (RESEARCH §28.2) | Direct (the netcode agent is adding names) | **PORT** as an engine `PlayerRecords` with hooks, keyed by account id with a name alias | S–M | ★★★ |
| **Procedural planets, biomes, caves, features** | One hard-coded `PlanetGen` (`planet.cpp:60-190`): continents, ridged mountains, hills, 3D warp, spaghetti caves, 4 ores, altitude/snow/sand materials; palette by star temperature (`space.cpp:rollPalette`). No biomes or structures | Data-driven layers (`gen/terrain_layers.h`: noise with terraces/erode/warp/patches, canyons, craters, 3D shapes, arches, blobs); planet records rolled from address, never saved (`gen/planet_record.h`); seed tree (`common/seeds.h`); `land_biomes`, `surface_rules`, `rock_layers`, `carvers`, jigsaw villages, `structures_*`; tables in `data/space/{planet_kinds,terrain_kinds,palettes,archetypes}.json` | `godot_voxel/generators/graph/` (node graph to CPU + GPU); world worktree shapers (roads and rivers in the generator) | DQ heights are band-local blocks: rewrite as SDF terms (2D layers become height, 3D layers become SDF primitives with `smin`/`smax`) | **ADAPT** DQ's layer stack, records and seed tree into `PlanetGen`; graph editor later | L | ★★★ |
| **Flora / creature generation** | None in main. World worktree: Scatter kinds on cube-sphere tiles, wind, colliders; **harvested instances are not persisted** | `gen/scatter.h` (everywhere/patches/grid rules, slope/height windows, LOD distances, **stable id per thing, only removals stored**); `gen/tree_grow.h` + `data/tree_species.json`; `gen/far_life.h` (roster by ecosystem, palettes, size classes, boss) | `godot_voxel/terrain/instancing/voxel_instancer.cpp` (`on_area_edited`, `remove_floating_instances`, `save_all_modified_blocks`); `streams/instance_data.h` (11-byte quantised instance); `torque3d/Engine/source/forest/forestDataFile.cpp`, `forestCell.cpp`; `terrain3d/src/terrain_3d_instancer.cpp` | Direct | **MERGE** the world agent's scatter with DQ rules/ids and godot_voxel per-tile removal persistence; port `tree_grow` to mesh output | M–L | ★★ |
| **Galaxy, star systems, orbits, floating origin, huge distances** | 10 ly cells, Poisson by density, spectral classes, 64-bit ids (3×20-bit cell + 4-bit index, `space.cpp:175`), Kepler rails + SOI, `SpaceScale`; planet frames + camera-relative GPU; plane keys ±2,000 km (main), ±33,000 km + Jolt origin rebasing (world worktree `origin.cpp`) | 50 ly cells, a **guaranteed** star per cell (every star within a base jump); realm allocator for **visited** stars (`gen/galaxy.h`); difficulty and story bands by distance to the core; circular orbits | `solar_system_demo/solar_system/solar_system.gd:136-160,334-366`: reference-body switch at 3.0 R in / 3.1 R out (hysteresis); its TODO: carry relative velocity | Kosmos is better | **KEEP**. **ADD** a visited-systems record, reachability guarantees, frame switching with velocity transfer | M | ★★ |
| **Seamless space ↔ ground** | One scene per system; terrain from orbit to surface; physics only in `activeFrame`. Changing system calls `generateSystem()` → `scene.clear()` (`space.cpp:142-143`); frame switching is planned (ROADMAP Ph. 3) | Planets are separate realms (a transition each); stacked bands pre-stream the neighbour band near edges (`world.cpp:528-532`); portals as true windows (`sim/portals.h`, `render/portal_view.cpp`: oblique near plane, carries camera, speed and look) | solar_system_demo (above) | Kosmos model + DQ portal/anchor ideas | **KEEP** the single scene; **ADD** SOI frame switching, system streaming, portal anchors | M–L | ★★★ |
| **Scene / prefab formats** | JSON `kosmos.scene/1`; u32 sequential ids (net: id ranges per peer, `net_repl.cpp:488`); in-place load; `kosmos.prefab/1` without nested overrides; grids as RLE JSON and edits as a JSON array inside the scene | `level.json` + binary chunk blobs; entity factories by type string; blocks by key (survives registry changes) | UE one-file-per-actor (RESEARCH §24); `lumix/src/editor/prefab_system.cpp`; Godot `.tscn` external resources by uid | Additive | **IMPROVE**: 64-bit GUIDs, binary sidecars for bulk data (edits, grids), per-cell files, nested prefab overrides, component versions | M | ★★ |
| **Building grids / micro-voxels** | `VoxelGrid` 16³ u8 chunks, one mesh per grid, RLE JSON in the scene (`voxel.h:102-132`) | Chunk palette + RLE sections (`chunk.cpp`) | `cubiquity/src/library/storage.cpp` (SVDAG), VoxelHex bricks (RESEARCH §28.3) | Voxel agent owns this | The voxel agent's compact storage, written as **binary blobs in the ChunkStore** (a grid is its own space key), not in scene JSON | (agent) | ★★ |
| **Scene transitions without loading screens** | Async glTF/texture parse + main-thread upload (`assets.h`), terrain never shows holes. But `Scene::load`, `loadScene`, `newSystem`, `loadPlayState` (`physics().clear()` + full replace) and net join (whole scene as msgpack) are synchronous and all-at-once | Seamless bands (`sim/seamless.h`), portal windows, anchors on the far side | Godot `ResourceLoader` threaded tasks; UE World Partition cells 128 m / 256 m range | Needs new engine code | **BUILD** StreamingManager + time-sliced instancing + readiness gates (§6) | L | ★★★ |

---------------------------------------------------------------------------------------------------------------------
## 2. Kosmos problems found (exact places)
1. **Edit log hot paths are O(E).**
   - `PlanetTerrain::edit` copies the whole vector for copy-on-write (`planet.cpp:759`). At 50k edits × 56 B that is
     2.8 MB per edit, about 40 MB/s while digging.
   - `PlanetGen::density` (`:169`) and `materialAt` (`:183`) test every edit. They are called by `raycast` (≤ 600
     steps + 20 bisections + 6 normal samples), `surfaceRadius`, `groundBelow`, the per-frame "inside the ground"
     safety net (`app.cpp:597`) and the aim raycast every frame (`game.cpp:178`).
   - `fillChunk` (`:216`) does a box test on every edit per chunk.
   - `editsFromJson` compares edits by building two JSON objects each (`:804`). It runs on Stop, undo and load.
2. **Whole-scene JSON everywhere.**
   - `Scene::save()` runs at every Play (`app.cpp:481`), every undo push (40 kept, `editor.cpp:89`), every slot save
     (`savegame.cpp:423`, main thread), `saveWorld` (`app.cpp:664`, pretty JSON, synchronous) and net restore
     (`net_repl.cpp:835`).
   - The Terrain component writes its entire edit log into that JSON (`scene.cpp:164`).
   - Net join sends the scene, and so the log, to every client.
3. **Two disconnected persistence paths.**
   - `worlds/<name>/scene.json` (`newWorld`/`saveWorld`/`--world`, `app.cpp:637-685`) and `saves/<project>/<slot>`.
     The pause menu "Save" writes the first; F5 and autosave write the second.
   - **The dedicated server** loads `--world` (`net_server.cpp:26`) but never writes it. Its autosaves (allowed on
     servers, `savegame.cpp:254`) cannot be loaded there (`savegame.cpp:471`). **A server restart loses everything
     since the last manual `scene.save`.**
4. **No generator versioning.** Changing `PlanetGen` (noise, salts, caves) silently changes the ground under every old
   save's edits. DQ learned this the hard way: 28 versions.
5. **Ids are not stable.** Entity ids are u32 counters, and net ids are partitioned by peer in the session
   (`net_repl.cpp:488`). They are fine for a session snapshot but unusable for streamed cells, MMO persistence or
   merging authored content.
6. **Authored and played edits are one log.** Each save slot duplicates the project's authored terrain edits, and an
   editor-side change to the authored terrain cannot reach existing saves.
7. **Durability.**
   - `writeFile` does temp+rename but no `fsync`, and there is no checksum.
   - `meta.json` is written after the rename, and not atomically with it.
   - Slots are fine for now. World-scale stores need fsync'd journals.
8. **Persistence for scatter and destruction is missing.** World worktree scatter: harvested trees and rocks come back
   on reload. Voxel worktree: will floating chunks and debris persist? Both need the cell/chunk store (§5).

## 3. What DokuQuest does better (exact files)
- **Continuous, incremental world save.**
  - `src/sim/level.cpp:360-368`: `Level::save` writes `level.json` (atomic), `entities.json` and each realm's dirty
    chunks.
  - `src/world/world.cpp:500-506`: unloading saves a chunk if `modified && dirty`.
  - `:564-570`: unloads are capped at 2 ms per frame, because a burst once held a frame for 150–220 ms (*measured
    there*).
  - `:605-612`: `saveDirty`, with the region flush on a job.
- **Region files storing only changed chunks.**
  - `src/world/region.cpp`: `DQR1`, 32×32 chunks per file, a 1024×(offset, length) table, the whole region rewritten
    atomically. That pairs well with hard-link snapshots (§5.7).
  - `src/world/chunk.cpp:95-153`: `encodeChunk` stores the palette by block **key string** (ids can be renumbered),
    a JSON head (block entities, attachments, objects), RLE planes, and tagged trailing sections ('C' climate, 'D'
    land distances) that "old readers stop before"; zlib level 6.
  - `decodeChunk` (`:155-247`) is defensive and has version fields per section (`atv`, `prv`, `pl.v`).
- **Generator version pinning.**
  - `src/gen/generator.h:75-105`: `genVersion` 28, every bump documented.
  - `src/sim/level.h:23`, `level.cpp:70`: a missing value reads as 3, so old saves keep their land.
  - `level.cpp:87-123`, `farLandFor` (`:140`): far worlds visited before a generator change keep their old land.
  - `src/ui/worlds.cpp:336-340, 513-522`: "older terrain (Edit to upgrade)" upgrades only newly generated ground.
  - `world.cpp:417-420`: data missing from old chunks is backfilled from the generator once.
- **Player records by name.**
  - `level.cpp:274-278`: `players/<name>.json`.
  - `net/server_host.cpp:384` (load on join; a player left on the sea floor is moved to spawn), `:445-457`
    (`recordToKeep`, traveller sanitising), `:463` (save on leave), `:500` (`saveAll`).
  - `client/split.cpp:131,160`: split-screen players by name.
- **Streaming anchors.**
  - `src/world/world.h:17-21` `StreamAnchor{pos, radius, nearDims}`; `world.cpp:515-571` `World::stream`
    (hysteresis, in-flight cap, priority by distance², +64 for a neighbouring band).
  - `level.h:62`: `LevelNet::streamAnchors`, so the host keeps remote players' areas loaded.
  - `client/session.h`: `RenderLayer::streamAnchors`, so any system (portals) can add anchors.
  - `world.h:149`: a client keeps the server's chunk records in its own `RegionStore`, a cache.
- **No-loading-screen transitions.**
  - `sim/seamless.h` + `world.cpp:528-532`: the neighbouring band is prepared within 64 blocks of an edge.
  - `sim/portals.h:13-17` + `render/portal_view.cpp`: a portal is a window. An oblique near-plane render shows the
    far side, and the camera, walker and speed carry through.
- **Procedural generation discipline.**
  - `src/common/seeds.h`: fixed `Purpose` salts ("never renumber one"). A `SeedStream` is for things made once;
    `posHash` is for scattered things, independent of order and thread.
  - `gen/planet_record.h`: a record is rolled from the address, never saved; override files make hand-made worlds;
    each roll has its own seed, so changing one table leaves the others unchanged.
  - `gen/terrain_layers.h`, `gen/scatter.h` (stable ids, only removals stored), `gen/tree_grow.h`, `gen/far_life.h`.
  - `world.cpp:487`: features crossing chunk borders are placed after the neighbours exist.
- **Galaxy gameplay layer.**
  - `gen/galaxy.h`: one guaranteed star per 50 ly cell, so the jump graph is connected.
  - The save keeps only the **visited** stars and their realm allocation; difficulty and story bands by distance to
    the core.
- **Distant view includes builds.** `render/distant*.cpp` summarises real and stored chunks (`lod_far.bin`), so a
  castle is seen from 10 km away. Kosmos terrain edits already show at every LOD, but **Grids have no far
  representation** (HLOD is needed).
- **Autosave etiquette.** It waits until bodies stop moving, at most 15 s more (`level.cpp:351`). Adopt this for
  world mode; slots don't need it, because Kosmos stores velocities.

## 4. Where Kosmos is better (keep, don't regress)
- One SDF + material channel; collider = drawn mesh; Blocks as a style, not a second engine.
- Edits are applied during generation at every LOD: digs show from orbit with no summaries, and edits are tiny on the
  wire.
- Parent-until-children-ready LOD: no holes.
- Kepler rails, SOI, planet frames in doubles; real spectral galaxy with 64-bit ids; reversed-Z infinite depth.
- Slots: thumbnails, job-thread compression, `.bak` fallback, hooks with `gameVersion`, play/stop in place, zip
  backups.
- `TerrainField` snapshot (generator + edits) meshable from any thread (nav, scatter).

---------------------------------------------------------------------------------------------------------------------
## 5. Recommended persistence architecture
### 5.1 Principles
1. **One store, two products.**
   - **World mode** (sandbox, MMO, The Long Drive, survival) is continuous and incremental, with a server-side
     authority.
   - **Slot mode** (story RPG, shooter campaign) is frozen snapshots *of that same store*. `project.json`
     `"persistence": "slots" | "world" | "both"`.
2. **Store only what differs from regenerable data.**
   - Regenerable: seed + params + `genVersion`, procedural shapers (roads from splines), scatter.
   - Stored: changed chunks, changed cells, removed instance ids, player records, global sections.
3. **Layers:**
   - generator (+ shapers);
   - authored terrain bake (project, `scenes/<s>/terrain/`);
   - playthrough bake (store);
   - live edit tail (journal).
   Edits are applied over the layer below.
4. **Never serialise the world on the main thread.**
   - Dirty units are encoded on jobs from immutable snapshots: chunk blobs are already copy-on-write; entity cells
     are encoded from `entityToJson` copies taken in a ≤ 1 ms main-thread slice.
   - IO happens on a dedicated IO thread.
5. **Everything is keyed by stable 64-bit ids**: terrain GUID, chunk node key, cell key, entity GUID, player account
   id.

### 5.2 On-disk layout (world mode; `user()/worlds/<project>/<world>/`, a server's `--world`)
```
world.json              WorldInfo: name, format "kosmos.world/1", engine/game versions, created/lastPlayed/playSeconds,
                        seed, rules, mode, spawn, nextGuid, terrains{guid: {genVersion, paramsHash}}, galaxy{visited,...}
persistent.kscn         the always-loaded layer in the scene format: stars, planets (Body+Terrain params), World,
                        DayCycle, managers. Small. (msgpack + CRC; JSON in editor builds for diffing)
globals/<key>.bin       saves::addHook sections (quests, economy, portal links), each atomically replaced
players/<accountId>.json  PlayerRecords (+ name index players/_names.json)
terrain/<guid>/journal.kedl   append-only binary SdfEdit records since the last bake: [u32 len][u32 crc][edit],
                              fsync every 1 s (or per N edits) -> at most about 1 s of edits lost in a crash
terrain/<guid>/r.<x>.<y>.<z>.kreg   region = 8x8x8 LOD0 chunks (64 m cube at 0.25 m voxels); slots hold baked chunks
                                    + their mips (§5.4); whole-file atomic rewrite (DQ DQR1 style) or sectors
cells/<frameGuid>/r.<i>.<j>.kreg    streamed-entity cells (128 m flat, cube-sphere tile on planets: reuse the world
                                    agent's scatter tile keys), msgpack of entityToJson + removed instance ids
grids/<guid>.kgrd       big voxel grids (the voxel agent's compact/SVDAG chunks), same blob container
```
- **Blob container** (all `.kreg` and `.kgrd` files):
  - `KREG`, version, a table of (key → offset, length, crc32, unixTime, version);
  - TLV blobs inside: `u8 tag, u32 len` sections; unknown tags are skipped. This is DQ's trailing-section rule made
    explicit.
  - Compression: deflate via miniz now; zstd later if profiling asks for it.
- **Backends behind one `ChunkStore` interface:**
  - `RegionFileStore` (single player and LAN: portable, zippable, hard-linkable);
  - `SqliteStore` (dedicated and MMO servers): port the schema and write-behind cache from
    `godot_voxel/streams/sqlite/voxel_stream_sqlite.cpp` + `connection.cpp`, with WAL and a transaction per flush.
    Backups use the SQLite online backup API. SQLite is public domain; vendor the amalgamation.

### 5.3 What `savegame.*` becomes
- `saves::save(slot)`:
  - in slot-only projects, today's `save.ksav` stays as it is (small worlds, 1.6 KB sandbox saves);
  - in world mode it does `world::flush()`, then **snapshots** the world dir into `saves/<project>/<slot>/` (§5.7),
    then `meta.json` and `thumb.png`.
- `saves::load(slot)`: restore (copy or link back), then the in-place `Scene::load` of `persistent.kscn`, then cells
  stream in.
- Hooks:
  - keep `addHook` (globals);
  - add `addPlayerHook(key, write(PlayerRecord&), read)` and `addCellHook` for game data that belongs to places
    (farms, NPC schedules).
- `Terrain::save`:
  - with a store open, write `{"store": guid, "baked": n, "tail": m}` instead of the full array;
  - still read old arrays (migration: bake them on first load).
- One code path for "Save world" (pause menu), autosave, quick save and server autosave:
  - the server writes its `--world` store every `autosaveSeconds` (60 s, as in DQ) and on `quit` and SIGTERM;
  - slots on a server are explicit backups.

### 5.4 SdfEdit log evolution
1. **Now (S):**
   - `EditList` becomes segments of 256 edits (`vector<shared_ptr<const Segment>>`): appending copies one segment and
     the pointer table, about O(E/256).
   - Add a spatial hash of LOD0 regions (64 m) → edit indices. Edits with reach > 32 m go to a short "big" list.
   - `density`, `materialAt` and `fillChunk` query the hash: O(edits nearby).
   - Compare edits by value (`memcmp` of a packed record), not by JSON.
2. **Binary edit record (S):** 32 bytes:
   - kind/shape/material (3 B);
   - radius f16, strength u8;
   - centre as i32×3 at 1 mm relative to its region, plus the region key in the bucket;
   - normal octahedral 2×i16;
   - author u32;
   - seq u32.
   It serves the journal, the wire (`net_repl.cpp` TEDIT) and undo.
3. **Bake / compaction (L):**
   - **When:** a job takes an LOD0 chunk when it has ≥ 32 unbaked edits, or its newest edit is ≥ 10 s old and the
     area has been idle for 5 s, or on autosave.
   - **What it computes:** the final field over the chunk (the layer below + edits in order). It stores **absolute
     quantised SDF**: `i8 = clamp(round(d / voxel × 32), ±127)` (a ±4-voxel narrow band at 1/32-voxel precision),
     plus a `u8` material for the 32³ owned samples. Padding comes from neighbours (baked or generated).
   - **Size:** a dug chunk is about 3–8 KB deflated (64 KB raw).
   - **Mips:** level L+1 decimates level L (`godot_voxel/storage/voxel_data.cpp` mips), stored in the same region
     under level-tagged keys. `fillChunk` at level L reads the mip and replays only the unbaked tail edits whose
     `reach ≥ 0.5 × voxel(L)`. Smaller edits cannot change a coarse sample.
   - **Retiring edits:** an edit leaves the journal when every chunk it touches is baked. Bake one region per job, so
     multi-chunk edits retire together.
   - **History:** optionally append retired edits to `history.kedl` (time-lapses, audits, MMO rollback).
4. **Generator changes:** baked data is absolute and the generator version is pinned per terrain (`genVersion` in
   `PlanetParams`; `PlanetGen` branches on it). "Upgrade terrain" (DQ `worlds.cpp:513`) bumps the version, which
   affects only never-baked chunks. Baked borders keep the old ground, which is what DQ does too.
5. **Undo:**
   - In play, undo works inside the unbaked tail.
   - In the editor, authored terrain is never auto-baked into the store. It stays a JSON-lines log in the project
     (diffable in git) with a bake cache in `user()/cache/terrain/<hash>`.

### 5.5 Entities: GUIDs and cells
- Add `u64 guid` to `Entity`: saved, while the u32 runtime handle stays.
  - Hand-placed: random 64-bit.
  - Procedural: `hash(cellKey, generatorId, index)`, DQ `posHash` style (`seeds.h`). Scatter removals store only the
    guid (DQ `scatter.h`).
- `Streamed` flag (default for props, dropped items, NPCs, built grids under a size, and similar):
  - the entity lives in the cell holding its position, in its frame;
  - cells load around stream sources and unload with a dirty save (DQ `unloadChunk`).
  - **Persistent** entities (planets, players, quest managers) stay in `persistent.kscn`.
- References across cells go by guid and resolve lazily, avoiding the UE "reference loads the cell" pitfall from
  RESEARCH §24.
- Authored content: `projects/<p>/scenes/<s>/cells/<cell>.json`. One file per cell keeps git diffs small; it is the
  same entity JSON.

### 5.6 Player records (engine `players.*`)
- `PlayerRecord`:
  - `accountId`, `name`;
  - frame guid + local position, rotation, velocity, the vehicle guid being driven;
  - the player entity subtree (scene format, so inventory components and `Script::props` round-trip);
  - `playerHooks` data, `lastSeen`, `playSeconds`.
- Load on join and on local-player assign (`assignPlayers`). Save on leave, on autosave, on death and on travel.
- Rules:
  - `keepPlayersByName` for LAN; account ids for MMO;
  - optional DQ "traveller" mode: bring a sanitised character between worlds (`server_host.cpp:445`).
- Records are server-only. Clients never write the world store; a client cache of server chunks, keyed by server id,
  is fine (DQ `world.h:149`).

### 5.7 Slots as frozen snapshots
- Region, cell and global files are never modified in place: each write makes a new file and renames it.
- A snapshot is therefore a directory of **hard links** (`fs::create_hard_link`; NTFS supports them too) to the
  current files, plus a copy of the journal tail. That is O(files) links and no data copied.
- Loading copies (or links) the snapshot back into a scratch "live" world and plays it. Autosave rotation is
  unchanged.
- A 500 MB world quick-saves in milliseconds.
- On SQLite servers, slots are `sqlite3_backup` copies, made rarely.

### 5.8 Durability, versioning, migration
- `writeFileAtomic`: write tmp → `fsync(tmp)` → rename → `fsync(dir)` (POSIX). The journal is fsync'd in batches.
- CRC32 per blob; the slot `.bak` fallback stays.
- Formats: `kosmos.world/1`, `kosmos.scene/2` (adds guids and cells).
- `ComponentType` gets `version` + `migrate(json&, int from)`, run by `loadEntity` before `fieldSet`.
- Hooks keep `gameVersion`; a `minReadable` field is added to `world.json`.
- Autosave is incremental:
  - world mode: every 60 s plus on travel and quit; it waits up to 15 s for bodies to settle (DQ);
  - slot mode: as today (velocities saved).

### 5.9 Network and huge-world compatibility
- Edits stay server-ordered messages; nothing changes on the wire except the binary edit record.
- **Join:** send `world.json` + `persistent.kscn` first, then stream by interest:
  - edited chunks (blob + per-chunk version) near the player;
  - cells near the player;
  - the journal tail for those regions.
  The client regenerates untouched land from the seed.
  - Sources: `voxel_terrain_multiplayer_synchronizer.cpp` (`send_block` per viewer peer, `send_area` on edit) and
    `voxel_viewer.cpp` (viewer ↔ peer). This replaces "the whole scene as msgpack".
- **MMO:**
  - each zone server owns a set of regions in the ChunkStore (SQLite per zone; Postgres later);
  - player records are central;
  - cross-zone handoff = save the record, then load it on the next zone;
  - GUIDs keep ids unique across zones.

---------------------------------------------------------------------------------------------------------------------
## 6. No-loading-screens plan
### 6.1 Today

| Subsystem | What Kosmos does | Gap |
|---|---|---|
| Terrain | Async gen/mesh, 6 ms upload budget, holes never shown, colliders first within 14 m | No prediction for fast vehicles or ships (priority = distance/size, not time-to-reach); no disk cache; at 4 node sizes per level, a 300 m/s flight outruns LOD0 |
| Models, textures | cgltf/stb on jobs, upload on main within `pumpMain` 4 ms; a handle not ready simply doesn't draw | Whole texture uploaded in one call (a 4K RGBA8 with mips is ~85 MB, which hitches); no KTX2/BCn; no mip streaming, residency or eviction; no LOD meshes |
| Audio | Decode on jobs; files > 8 MB stream | OK |
| Entities and scenes | `Scene::load` all at once; `loadScene`, `newSystem` (`scene.clear()`), `loadPlayState` (`resetPlayWorld` → `physics().clear()`) | No cells, no partial loads, no time-slicing; travel between systems = full rebuild |
| Physics frames | One Jolt world = `activeFrame`; flat-world rebasing (world worktree) | Leaving a planet / SOI change not implemented; bodies would need re-creation (a hitch) |
| Net join | Whole scene msgpack in WELCOME (`net_repl.cpp:485`) | Large worlds stall the join; no interest streaming |
| Shaders | Compiled at startup and on hot reload | No `glProgramBinary` cache; first use of a variant can hitch |

### 6.2 StreamingManager (new `engine/streaming.*`)
- **Sources:**
  - local cameras and players (today's `lodViewers`/`physicsViewers`);
  - server-side remote players (DQ `LevelNet::streamAnchors`);
  - `StreamAnchor` components `{radius, priority, frames}` for quest areas, portal far sides, a ship's landing site,
    a car's road ahead;
  - **predicted sources**: `pos + vel × 3 s` and `pos + vel × 8 s` at reduced radius.
- **Requests:** `(kind, key, needBy)` with priority = estimated seconds until needed. Kinds: terrain node, baked chunk
  read, cell, model, texture mip, audio, nav tile.
- **Budgets:**
  - per frame at 60 fps: GPU upload ≤ 3 ms (shared, fair by kind), main-thread instantiation ≤ 1.5 ms, unload/save
    ≤ 1 ms (DQ: 2 ms);
  - per thread pool: IO on 1–2 dedicated threads, so disk waits never block generation workers; CPU on jobs;
  - memory: terrain chunk cache + texture pool with LRU and hysteresis (load at R, unload at R + 30 %, as DQ does
    with radius+1 / +3).
- **Readiness gates instead of screens:**
  - `streaming().ready(frame, pos, radius, level)`;
  - spawn, teleport and save load: keep the player kinematic (hold physics, a 0.3–1 s fade) until LOD0 colliders
    within 14 m and the nearest cell exist. Not a menu, just a held breath;
  - longer waits use diegetic covers chosen by the game: warp tunnel, landing burn, elevator, door, fade from sleep.
- **Time-sliced instantiation:** cell msgpack is parsed on a job; the main thread runs `loadEntity` in batches until
  the 1.5 ms budget is spent. Physics bodies are created lazily by `updatePlay` as today.

### 6.3 Per subsystem
1. **Terrain:**
   - prioritise by time-to-reach and horizon/frustum;
   - prefetch along velocity (a car at 40 m/s needs LOD0 120 m ahead; a ship at 1 km/s needs LOD3–4 rings ahead);
   - a disk cache of baked chunks makes revisits instant.
2. **Grids and builds:** per-cell HLOD meshes (meshoptimizer simplify) so bases are seen from kilometres away. This
   is DQ's `summarizeChunk` idea applied to grids.
3. **Scatter:** already tile-streamed in the world worktree; add persistent removals (§5.5); impostors for distant
   trees (Wicked `impostor*`, RESEARCH §28.2).
4. **Star systems:**
   - `generateSystem` builds into the live scene under a new system root at its galactic offset; no `clear()`;
   - the old system is unloaded after the SOI exit with hysteresis;
   - galaxy-scale travel uses a warp sequence of a few seconds as cover; terrain is lazy anyway.
5. **Physics frames:** switch at an SOI or 3 R boundary with hysteresis (solar_system_demo 3.0/3.1 R). Carry
   relative velocity (`Orbit::velocity` + spin). Move live bodies by transform instead of re-creating them where
   Jolt allows.
6. **Interiors, dungeons, RPG levels:**
   - authored sub-scenes become cell sets placed at a far offset or in their own frame;
   - doors and portals are `StreamAnchor`s on the far side, prefetched when within 30 m;
   - port DQ's portal window render (`render/portal_view.cpp`, oblique near plane).
7. **Assets:** KTX2/BasisU (RESEARCH §27 A), smallest mips first then upgrade, PBO uploads one mip per slice,
   residency by screen size, meshoptimizer LODs, a `glProgramBinary` cache.
8. **Save loading:**
   - world mode: same world → only the difference loads; the persistent layer loads in place, as Stop does;
   - slots: parse on a job, swap at a frame boundary; terrain chunks survive when the edit prefix matches (in place
     already).
9. **Net join:** persistent layer first, the spawn area next, the rest by interest (§5.9).

---------------------------------------------------------------------------------------------------------------------
## 7. Top-15 work list (in priority order)

| # | Work | Port / learn from | Effort | Why now |
|---|---|---|---|---|
| 1 | **Edit log**: segmented copy-on-write, spatial hash, value compare, 32-byte binary record (journal + wire) | Own code; `godot_voxel/modifiers/voxel_modifier_stack.cpp` (bounds per modifier) | S–M | Removes O(E) per raycast/edit/chunk today |
| 2 | **Server persistence fix**: the server autosaves its `--world` and saves on quit/SIGTERM; one save path for pause menu, autosave and server | DQ `level.cpp:347-368`, `server_host.cpp:500` | S | Data loss on restart today |
| 3 | **genVersion** in `PlanetParams` + "upgrade terrain" | DQ `gen/generator.h:75`, `level.cpp:70`, `ui/worlds.cpp:336,513` | S | Every generator tweak otherwise breaks old saves |
| 4 | **PlayerRecords** (account id + name alias, hooks, save on leave and autosave) | DQ `level.cpp:274-278`, `server_host.cpp:384/445/463/500`, `client/split.cpp:131,160` | S–M | Netcode agent is adding names; land it in the engine |
| 5 | **WorldStore + ChunkStore** (RegionFile backend, KREG TLV container, CRC, fsync, IO thread) | DQ `world/region.cpp`, `chunk.cpp:95-247`; `godot_voxel/streams/region/region_file.cpp` | M | Foundation for 6–11 |
| 6 | **Bake/compaction** of edits into quantised per-chunk SDF + material with mips; journal tail only | `godot_voxel/storage/voxel_data.cpp` (mips), `streams/voxel_block_serializer.cpp`, `compressed_data.cpp` | L | Unbounded edits, MMO planets |
| 7 | **Entity GUIDs** + `kosmos.scene/2` + per-component `migrate()` | DQ `common/seeds.h` (posHash ids); UE one-file-per-actor (RESEARCH §24) | M | Required by cells, net persistence, prefab overrides |
| 8 | **StreamingManager** (sources, predicted look-ahead, budgets, readiness gates) | DQ `world/world.cpp:515-571`, `world.h:17-21`, `level.h:62`; `godot_voxel/terrain/voxel_viewer.cpp`; Godot `core/io/resource_loader.*` | M | Core of no loading screens |
| 9 | **Entity cells** (streamed partition, cell files, dirty save on unload, authored cells in project) | DQ objects per chunk (`world/objects.h`, chunk "ob" section, `world.cpp:451-462`); UE World Partition | L | Huge worlds, MMO, RPG towns |
| 10 | **Scatter persistence + instancing data** (removed ids per tile, quantised 11-byte instances), with the world agent | DQ `gen/scatter.h`; `godot_voxel/terrain/instancing/voxel_instancer.cpp`, `streams/instance_data.h`; `torque3d/.../forest/forestDataFile.cpp` | S–M | Harvested trees respawn today |
| 11 | **Slots on the WorldStore** (hard-link snapshots), incremental autosave off the main thread, autosave on travel and quit | Own; DQ `level.cpp:351` (settle wait) | M | Story and sandbox saves from one system |
| 12 | **Net join streaming** (persistent layer, interest-based chunks, cells and journal tail; client chunk cache), with the netcode agent | `godot_voxel/terrain/fixed_lod/voxel_terrain_multiplayer_synchronizer.cpp`; DQ `world.h:149` | M | Whole-scene WELCOME doesn't scale |
| 13 | **Frame switching + system streaming** (SOI hysteresis, velocity carry, no `Scene::clear` between systems) | `solar_system_demo/solar_system/solar_system.gd:136-160,334-366`; RESEARCH §10 | M–L | Seamless space ↔ ground ↔ system |
| 14 | **Data-driven planets**: SDF terrain layer stacks, planet records, seed tree, biomes (temperature/moisture), surface rules | DQ `gen/terrain_layers.h`, `planet_record.h`, `common/seeds.h`, `land_biomes`, `surface_rules`, `data/space/*.json`; later `godot_voxel/generators/graph/` | L | Variety is NMS's core promise |
| 15 | **Portals/interiors as streamed sub-levels** + Grid HLOD + texture streaming (KTX2, mip-first, program binary cache) | DQ `sim/portals.h`, `render/portal_view.cpp`, `render/distant_build.cpp` (summaries); meshoptimizer | M–L | RPG/dungeon doors and distant bases without screens |

Next after these: flora/creature generation from DQ `gen/tree_grow.h`, `far_life.h` and `data/tree_species.json`
(mesh output); a visited-systems record and guaranteed-reach jump graph (DQ `gen/galaxy.h`); a SQLite backend for
dedicated servers (`godot_voxel/streams/sqlite/*`); Terrain3D-style heightmap regions for 1000-km driving maps
(`terrain3d/src/terrain_3d_data.cpp`, a 32×32 region map, only modified regions saved). The world agent already has a
heightmap base.

## 8. Notes for the running agents (avoid duplicate work)
- **world:**
  - shapers are not saved: correct, keep it so;
  - give scatter instances stable ids from tile key + index now (cheap), so #10 can store removals;
  - reuse the cube-sphere tile keys for entity cells (#9);
  - the floating origin must notify the StreamingManager on rebase.
- **voxel:**
  - write big-grid chunks as binary blobs through the future ChunkStore (a grid is its own space key), not as JSON in
    the scene;
  - floating-chunk debris should be `Streamed` entities with GUIDs;
  - the DC "sharp" style must take quantised baked SDF (§5.4) as well as generator samples.
- **netcode:**
  - player records by name: put them behind an engine `players::` API (§5.6), not inside `net_*`;
  - send edits as the 32-byte binary record;
  - plan WELCOME as persistent layer + streamed interest (§5.9);
  - entity GUIDs replace the per-peer id ranges in saved data.
