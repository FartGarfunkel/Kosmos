# Kosmos handoff (2026-12-11, before the owner's weekly usage ran out)

Read this first, then `AGENTS.md` (code map and rules), then `docs/ROADMAP.md` (every open item, grouped) and
`docs/LOG.md` (what happened, newest first). `docs/ARCHITECTURE.md` explains each subsystem (§ per system);
`docs/manual/` is the user manual (also in the editor: Help > Manual).

## 1. What exists

| Thing | Where | Notes |
|---|---|---|
| Engine (this repo) | `DokuQuest-Space/Kosmos/` | C++20, CMake + Ninja, everything vendored in `third_party/`. Published: https://github.com/FartGarfunkel/Kosmos (public, **all rights reserved**, see LICENSE) |
| Owner's game | `DokuQuest-Space/Project-Kosmos/game/` | A Kosmos project OUTSIDE the engine repo (licensed assets). Own local git repo, **never push it**. Run: `build/bin/kosmos --project "<that path>"` |
| Bought assets | `Project-Kosmos/source-packs/` (unpacked, `README.md` index, `packs.json`), `Project-Kosmos/downloads/` (original zips) | heyheythere PSX packs + free packs. Use in the game only; never copy into the engine repo. Import a pack's `glb/` folder only: `import.pack "<pack>/glb" assets/<name> preset=ps1` |
| DokuQuest (owner's previous game, the SPEC/baseline for the game: match its features and feel, and go further where Kosmos's physics, IK, ragdolls and lighting allow) | `DokuQuest-Space/DokuQuest-Smooth/` (read-only); its netcode reference `~/.cache/kosmos-ref/dokuquest-a42` | Port its behaviour faithfully (menus, creator, in-world crafting "cinematics", camera, tree felling, worldgen, mob animation) |
| Reference engines | `~/.cache/kosmos-ref/` (`tools/fetch-refs.sh`) | Copy only MIT/BSD/zlib/Apache code, with `// Ported from` + a `third_party/NOTICES.md` row |

## 2. How the engine fits together (one paragraph per layer; details in ARCHITECTURE)
- **Program**: one `kosmos` executable + `libkosmos_engine.so` + a hot-swapped game module `libgame_<project>.so`
  (projects inside `projects/` only, for now). `engine/app.cpp` registers every subsystem and runs the loop
  (input → scripts/behaviours → physics fixed steps → animation → streaming → render → UI). Editor = ImGui over the
  same engine; Play runs the game in the viewport; `--game` runs it alone; `--server` headless.
- **Scene**: entities with reflected components (`scene.h`, `KFIELD`); the inspector, saving, undo, networking,
  Luau and visual scripts all go through reflection. Prefabs are live (`prefab_live.cpp`). Worlds save as folders
  (`worldstore.*`); terrain edits are a log baked into chunk SDFs (`terrain_edits.*`, `terrain_bake.cpp`).
- **Worlds**: `planet.*` (SDF voxel planets/flat worlds, octree LOD, `PlanetGen` = density + materials + caves +
  ores), `space.*` (galaxy + star systems), `origin.cpp` (floating origin), `streaming.*` (holds instead of loading
  screens), `flight_*.cpp` (seamless frames, ships, interiors), `scatter.cpp` + `life_*.cpp` (foliage, creatures),
  `environment.*` + `env_*.cpp` (ONE wind/weather/snow field: every system that reacts to wind calls `env::`).
- **Rendering**: `render*.cpp` + `shaders/` (GL 4.5, forward+ clustered PBR, shadows incl. point/spot atlas, GI
  (`render_gi.cpp`), probes, sky/atmosphere, water, VFX, retro looks). Texture units are allocated (AGENTS.md).
  Every shader must pass `kosmos_shadercheck` (SPIR-V portability; no geometry shaders). Vulkan plan:
  `docs/audit/G_backend_plan.md`.
- **Physics**: Jolt (`physics*.cpp`, one world per ship interior: convert positions with that world's
  `Impl::toD/toR`), characters (`physics_character.cpp`: walk, swim, ladders, ledges, crawl, jetpack if the
  project's `data/flight/suit.json` says `"wear": true`), vehicles + damage (`vehicle*`), soft bodies, Box2D for 2D.
- **Animation**: `anim*.cpp` (graphs, IK, root motion, ragdolls, retargeting, blend shapes, spring bones),
  `timeline*.cpp` (cutscenes), `character.*` (modular characters + customiser).
- **Gameplay kits** (`kits.h`, `kit_*.cpp`): health, inventory, items, crafting, stats, interaction, AI (BT +
  perception), dialogue, quests, combat, weapons. Server-owned in multiplayer (`kit::allowClientOps` to relax).
- **Scripting**: Luau (`script*.cpp`, API in `data/luau/kosmos.d.luau`, debugger, type checking), visual scripts
  (`vgraph*` → compiled to Luau), add-ons and player mods (`mods.*`).
- **UI**: RmlUi (`ui*.cpp`, `data/ui/`), the game shell (title/options/saves/achievements/mods), HarfBuzz text,
  translations (`data/lang/`).
- **Net**: ENet client-server (`net_*.cpp`, protocol 4), prediction, lag compensation, admin, bots, DokuQuest
  connection kit (UPnP etc.). Tests always `noupnp`.
- **Platforms**: Linux native; Windows cross-build (`cmake/mingw-w64.cmake`, tested under Wine); exports
  (`kosmos --project P --export DIR --target linux|windows`).

## 3. How to work (rules that matter)
- Build: `cmake -S . -B build -G Ninja && ninja -C build`. Tests: `tools/run_tests.sh <out> <port> [--quick]`
  (must be 0 failures before merging; known flake: options_test "PedP", being fixed).
- Never use port 7878 or `~/.local/share/Kosmos` for tests: that is the owner's live editor. Agents get their own
  ports and `~/.cache/kosmos-<name>/` folders, and quit every instance they start.
- Parallel work: one git worktree per agent under `~/.cache/kosmos-worktrees/<name>`; the lead merges with
  `git -c merge.directoryRenames=true merge --no-ff <branch>`, builds, runs the tests, commits, updates docs
  (AGENTS row, ARCHITECTURE section, ROADMAP ticks, LOG entry).
- Owner's rules: work in order (MUST items, bugs first); rough edges are bugs; full controller support; no hunger;
  plain language in replies; never push or release without the owner's OK; packages from zypper.
- GitHub: `origin` = github.com/FartGarfunkel/Kosmos. Push only when the owner says so; never force-push; before a
  push check: no bought assets, no personal data (commits are "Kosmos dev <dev@kosmos.local>"), no keys. CI
  (`.github/workflows/build.yml`) is manual-only until it has passed once on GitHub.

## 4. In flight at handoff (branches/worktrees; resume or merge)
| Worktree / branch | Task | State at handoff |
|---|---|---|
| `worldgen` | MERGED 2026-12-11: biomes (generator 2), biome scatter with game prefabs + wind sway, strata and ore veins by planet tier, caverns + cave biomes, structures (ruins, crypts), tree felling; `terrain.materialAt`, `world.biomeAt`. Format: `engine/worldgen.h`, defaults `data/biomes.json`, games add `data/biomes/*.json`. Open: felled-tree save/reload and network untested, structures respawn (loot dupes), core layers, planet.cpp > 1500 lines | idle |
| `polishB` | RUNNING (urgent): Project-Kosmos unplayable: 10 fps CPU-bound, motion blur, camera bounce, pop-in, T-pose, heavy fog/rain, Problems noise. Earlier MERGED: flicker fixes (retro pass averaging, snap without TAA jitter + `RetroLook.snapStrength`, whole-pixel low-res scale, GI probe stability, static dither); still-camera flicker 5% -> 3.5% (rest is rain). Not yet tried: moving-camera shadow swimming | idle |
| `polishA` | MERGED 2026-12-11: CreatureMover (imported creatures walk with procedural legs; `crawl = true` walks walls/ceilings; `creature.go/stop/info/crawl`), FootIK on slopes, spawn by path in outside projects. Limits: crawler steering not navmesh; feet slip above 2.5x clip speed | idle |
| `polishC` | MERGED 2026-12-11: Luau `ui.set/get/on/off/emit`, `items.def`, raycast `ignore` lists + `ignoreSelf`, RigidBody edits rebuild bodies, external projects build C++ modules (`build/kosmos_projects.txt` or `-DKOSMOS_EXTRA_PROJECTS`), PedP and tween-height bugs fixed | idle |
| `polishD` | MERGED 2026-12-11: physical melee (weapon edge sweeps, body-part hits), shields (block/deflect/wear), dismemberment (`Dismember`), tool actions by target; see kits.h §8. test_melee 28/28 on main (the test fox now holds still). OPEN: test_combat lag-comp gun check flaky ~1/3 | idle |
| `platform`, `parity1b`, `parity2` | finished and merged; idle (resume for their areas) | idle |
Each worktree's own log/report is its last commit messages; unfinished work is on the branch, not in main.

## 5. Next, in order
1. Merge the four running branches above (tests, docs), restart the owner's editor on Project-Kosmos.
2. Project-Kosmos (game agent, LIVE in the owner's editor on port 7878 by owner's request; never quit/restart it):
   switch the home planet to the biome generator with the game's `data/biomes/*.json`; PSX jump/fall/land clips;
   ledge/crawl/ladders tuned; bench/furnace trigger buttons; spiders on walls; first-person body check; Options
   screen in DokuQuest's layout; the open items in the game's own `Project-Kosmos/game/HANDOFF.md`.
3. Engine: ROADMAP groups O, N, L, K leftovers, then #33 Vulkan backend (`docs/audit/G_backend_plan.md`), then the
   SHOULD list (`docs/audit/F_engine_parity.md`): live co-op editing, volumetric fog/SSR, genre kits.
4. When the owner says so: push to GitHub (README screenshots can be refreshed with real game art).
