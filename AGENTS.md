# Kosmos: map and rules for AI agents (and people)

> **Start here:** `docs/HANDOFF.md` (state, how the engine connects, what is in flight, next steps).

Kosmos is a game engine with a live editor and the space-sandbox game built in it: smooth voxel planets (no cubes)
you can see from orbit and walk on, Astroneer-style terrain tools, optional cube building (2.5 cm .. 1 m voxels),
Jolt physics, real Kepler orbits, an endless procedural galaxy. The owner and agents build it **together, live**: the
owner keeps the editor open and sees every change an agent makes. Read `docs/README.md` for the documents.
`CLAUDE.md` is a link to this file.

## Layout (few files, each one subsystem; keep every file under ~1500 lines; split by feature only when needed)
| Path | What |
|---|---|
| `engine/core.*` | types (glm), logging (ring buffer the console shows), paths, files, JSON, RNG/hash, job system, command registry, settings |
| `engine/platform.*` | SDL2 window + GL 4.5 context, input (keys, mouse, gamepads, rumble), file watcher, hot-reload module loader |
| `engine/voxel.*` | materials (`data/materials.json`), surface-nets mesher (+LOD skirts), greedy cube mesher, `VoxelGrid` building grids, `SdfEdit` brushes |
| `engine/planet.*` | `PlanetParams`, `PlanetGen` (SDF generator), `PlanetTerrain` (octree LOD, worker jobs, edit log, colliders, raycast) |
| `engine/space.*` | Kepler `Orbit`, `Spin`, `Galaxy` (stars from 64-bit ids), star-system generation |
| `engine/physics.*` | Jolt behind a small API (no Jolt types outside physics.cpp): bodies, shapes, planet gravity, characters, vehicles, joints, layers, sensors/contact events, queries, buoyancy, debug draw |
| `engine/physics_components.*` | Vehicle and Joint components, post-step glue (vehicle/joint creation, events to behaviours), Physics panel, `physics.*` commands |
| `engine/render.*`, `render_impl.h` | GL renderer core: camera-relative doubles, reversed-Z infinite depth, terrain/grid drawing, debug lines, the sky/ocean/atmosphere post pass, screenshots |
| `engine/render_pbr.cpp` | models (PBR forward+, clustered point/spot lights), cascaded sun shadows, spot shadows, terrain shadows, instancing, skinning |
| `engine/render_post.cpp` | bloom, eye adaptation, ACES tonemap, FXAA |
| `engine/assets.*` | asset cache: glTF models (cgltf: meshes, PBR materials, skins, animations), textures (stb), async loading, hot reload |
| `engine/graphics.*` | MeshRenderer, Light, Animator components, `model.*`/`light.*`/`anim.*` commands, Rendering panel |
| `engine/audio.*`, `audio_scene.cpp` | audio engine (miniaudio): voices, buses, 3D, streaming, music director; AudioSource/AmbienceBed/MusicZone/AudioListener, `audio.*`, Audio panel |
| `engine/synth.*`, `music.*` | the owner's procedural synth (DSP kit, 714 sounds, ambience beds) and composer (41 instruments, 78 styles), from DokuQuest |
| `engine/net*.cpp`, `net.h`, `net_internal.h` | multiplayer: ENet transport, handshake, replication (snapshots, field patches, edits), interpolation, LAN/UPnP, dedicated server (`--server`), `net.*`, Network panel |
| `engine/commands.cpp` | the engine's console/live API commands |
| `engine/script.h`, `script*.cpp`, `script_internal.h` | Luau scripting: `lua:<path>` behaviours, sandbox and budgets, hot reload keeping `self`, reflection-driven API (entities, components, input, physics, audio, terrain, timers, events), `lua`/`script.*` commands, Scripts panel. The API reference is at the top of `script.h` |
| `engine/ui.h`, `ui*.cpp`, `ui_internal.h` | game UI (RmlUi + FreeType): UIDocument (screen or world-space), `ui::open/setVar/onEvent/tr`, data models, gamepad navigation, per-player UI in split-screen, localisation (`data/lang`, `projects/<p>/data/lang`), hot reload, `ui.*`, UI panel. Documents live in `projects/<p>/ui/` |
| `engine/twod.h`, `twod*.cpp` | 2D: Sprite, SpriteAnimator (Aseprite atlases), Tilemap (autotiling, digging), Camera2D, Light2D, Body2D/Collider2D/Joint2D (Box2D v3), Platformer2D, TileDigger2D, editor 2D mode, the `2d` template |
| `engine/world.h`, `scatter.cpp`, `spline.cpp`, `road.cpp`, `origin.cpp`, `heightmap.cpp`, `render_world.cpp` | world building: Scatter (grass, trees, rocks, models; wind, colliders), Spline (roads, rivers, rails, walls, fences; terrain shaping), RoadGenerator (endless road), floating origin, heightmap terrain; `scatter.*`, `spline.*`, `road.*`, `world.*` |
| `engine/anim.h`, `anim_graph.cpp`, `anim_ik.cpp`, `anim_ragdoll.cpp`, `anim_editor.cpp` | animation v2: `*.animgraph.json` (state machines, 1D/2D blend spaces, layers with masks, events, root motion), FootIK, LookAt, IKTarget, Ragdoll (Jolt), `anim.*`, Animation panel |
| `engine/editor_*.cpp`, `editor_internal.h`, `profiler.cpp` | the editor in parts: `editor.cpp` (selection, undo, menus, layout), `_panels`, `_viewport` (camera, picking, gizmos, viewport tools), `_assets` (thumbnails), `_scenes` (tabs, autosave, Project Settings), `_extras` (palette, toasts, clipboard, `window.*` input commands), `_profiler`; `KPROFILE` scopes |
| `engine/vfx.h`, `vfx_*.cpp`, `shaders/vfx_*.glsl`, `clouds_*.glsl` | VFX: ParticleEmitter (1M GPU particles, presets), Weather (rain/snow/storm/dust, roof map, wet ground, lightning), Clouds (volumetric, DokuQuest port), Decal (+ `vfxSpawnDecal`), Trail; `vfx.*`, Particles and Weather & Clouds panels |
| `engine/net_predict.cpp`, `net_scope.cpp`, `net_lagcomp.cpp`, `net_rpc.cpp`, `net_connect.cpp`, `net_players.cpp`, `net_panel.cpp` | netcode v2: command tick + prediction (NetMover), Torque-style scoping and budgets, lag compensation, RPCs, the DokuQuest connection kit (UPnP, TCP relay, firewall help), identity and player records, the Network panel |
| `engine/voxel_grid.h`, `voxel_grid.cpp`, `voxel_runtime.cpp`, `voxel_destruct.cpp`, `voxel_render.cpp`, `voxel_dc.cpp`, `voxel_tools.cpp` | voxels v2: packed chunked grids, dirty re-meshing, compound physics, destruction (`voxelExplode`, splits), ray-marched bricks (`shaders/voxel_raymarch.glsl`), dual-contouring Sharp style, KVX1 binary (`vbin`), `.vox`/glTF import, `voxel.*`, Voxels panel |
| `engine/kits.h`, `kit_*.cpp` | gameplay kits: Interactable, Health (damage pipeline, `explode`, `hitscan`), items/Inventory/Equipment/crafting (`data/items`, `data/recipes`), Stats/effects/dice, WaterVolume + `kit::waterAt`, Perception + Brain (BehaviorTree.CPP, `projects/<p>/ai/*.xml`); events `kit::send/on` to C++ and Luau; Gameplay panel; demo `projects/sandbox/scenes/kits.json` |
| `engine/options.h`, `ui_options.cpp`, `ui_shell.cpp`, `ui_imgui.cpp`, `data/settings_schema.json`, `data/ui/shell/` | player layer: settings schema (graphics/controls/audio/language/accessibility/network; projects add their own), the Options screen with press-to-bind rebinding and the controller wizard, the default game shell (title, load, pause, multiplayer, credits; override in `projects/<p>/ui/shell/`), ImGui pad navigation, on-screen keyboard, `<glyph action=..>` button prompts, colour-blind filters, captions |
| `engine/render_sky.cpp`, `render_taa.cpp`, `render_ao.cpp`, `render_space.cpp`, `render_look.cpp`, `shaders/skylight.glsl`, `atmosphere.glsl`, `taa.glsl`, `gtao.glsl`, `space.glsl` | lighting v3: sky light (cubemap + SH9), LUT atmosphere + aerial perspective, TAA/FSR1/dynamic resolution, GTAO + contact shadows, galaxy stars/nebula/planet globes, AgX + `Look` grade/fog, sun rays/flare, `render.quality` presets, `render.passes`, Lighting panel. Texture units 12-15 are the sky light's and the atmosphere's |
| `engine/physics_character.cpp`, `physics_vehicle.cpp`, `camera_rig.*`, `vehicle_kinds.cpp`, `vehicle_net.cpp`, `feel_tests.cpp` | feel: drawn poses interpolated, DokuQuest movement (coyote, buffer, stances, ladders, swimming, platforms) in the predicted step, CameraRig (first person, shoulder, orbit, chase, cockpit, shake/bob/FOV kick), physics surfaces (`data/materials.json`), hovercraft/flyer/trailer, network driving; `feel.test`, `camera.*`, `vehicle.*` |
| `engine/render_terrain.*`, `render_terrain_tex.cpp`, `render_shadow_cache.cpp`, `shaders/terrain_*.glsl`, `lod_fade.glsl` | terrain rendering v3: arena + multi-draw, horizon culling, textured triplanar terrain (`data/textures/terrain/`), LOD cross-fades (`LodFade`), shadow caching; `terrain.gfx`, `terrain.stats`. Texture units 20-22, SSBO 23 |
| `engine/crash.*`, `editor_problems.cpp`, `editor_undo.cpp`, `editor_fields.cpp`, `editor_create.cpp`, `editor_help.cpp`, `editor_import.cpp`, `editor_tools.cpp`, `editor_input.cpp`, `tool_behaviours.cpp` | editor ease of use: crash reports + restore, Problems panel, entity-scoped undo tagged human/agent (History, `/events`), typed behaviour props (`PropSpec`) and pickers, Create menu (`data/create`) + genre templates (`data/templates`), Help + live reference (`docs/manual`), drag-and-drop import, terrain brush panel, press-to-bind Input panel, TerrainTool/BuildTool behaviours |
| `engine/environment.*` | the shared environment: `env::windAt/windMeanAt/temperatureAt/humidityAt/weatherAt/addWindSource`. Everything that reacts to wind or weather (foliage, particles, cloth, hair, water, clouds, flight, audio) asks here, never its own setting |
| `engine/water.h`, `water_sim.cpp`, `render_water.*`, `shaders/water_*.glsl` | water: FFT ocean near field (3 cascades, GodotOceanWaves port) handing over to the analytic sea, reflections/refraction/caustics/foam, `waterSurfaceAt` (buoyancy and `kit::waterAt` follow the waves), pool and river surfaces, underwater, rain rings, `waterField*` heightfield API; `water.*`. UBO 8, texture units 24-29 |
| `engine/life_*.cpp`, `life.h`, `data/life/`, `data/ai/life_*.xml` | procedural life: flora species `form:seed` (Scatter kind Flora, climate palettes, glow), creatures `life:creature/<seed>/<plan>` (generated skeleton, skinned body, baked gait clips, springs/lean/look), temperament behaviour trees, Fauna spawning; `life.*`, Life panel |
| `engine/audio_env.cpp`, `audio_fx.cpp`, `audio_game.cpp`, `audio_gen.cpp` | audio v2: enclosure rays + early reflections + ReverbZone + underwater, occlusion, Godot effects per bus/voice (`data/audio/buses.json`), interactive music (beat/bar sync, intensity layers, stingers, AdaptiveMusic), synthesised engines/tyres/wind/rain/thrusters, surface footsteps, ambience, creature calls, `audio::say/line` with captions; `audio.test` offline scenarios |
| `engine/terrain_edits.*`, `terrain_bake.cpp` | terrain edit log at scale: 32-byte records in copy-on-write segments, a spatial index, baking old edits into per-chunk quantised SDF + material; `terrain.bench/bake/info/upgrade` |
| `engine/worldstore.*`, `streaming.*` | persistence and streaming: world folders (region files, journal, entity cells, `players::` records, IO thread), save slots as snapshots; StreamingManager (sources, budgets, readiness holds instead of loading screens, additive loads); `world.*`, `stream.*` |
| `engine/environment.*`, `env_wind.cpp`, `env_climate.cpp`, `env_accum.cpp`, `env_internal.h` | the physical environment: one wind field (prevailing, weather systems, zones, terrain shelter, gusts, `addWindSource`; GPU copy `shaders/env_wind.glsl`, texture unit 30), deterministic weather simulation (`Climate`, seasons from orbits, fronts/lows/cells, forecast, Weather panel), snow/wetness/ice maps and grip; `env.*` commands. Everything that reacts to wind or weather calls `env::` |
| `engine/anim_spring.cpp` | SpringBones + SpringCollider (Godot port): hair, tails, capes, ears in the wind field |
| `engine/fluid_water.cpp` | flowing water: spline rivers (current, drift), waterfalls, shallow-water sandbox fluid (`fluid.*`) answering `kit::waterAt` |
| `engine/softbody.*`, `physics_softbody.cpp` | soft bodies on Jolt: cloth, flags, ropes, rope bridges, jelly, rubber, glTF meshes; pins, attach, wind drag/lift from `env::`; `softbody.*` |
| `engine/vehicle_damage.*`, `vehicle_parts.cpp`, `vehicle_nodebeam.cpp`, `vehicle_editor.cpp`, `vehicle_internal.h` | vehicle damage (mesh dents by impact energy and footprint, or a node-beam lattice), 28 part slots with effects, fluids, repair and swapping through the kits, saved and synced; Vehicle panel; `vehicle.crash/parts/repair/swap/...` |
| `engine/flight*.cpp`, `flight.h`, `data/flight/*.json` | flight: seamless frames (`frames::switchTo`, planet ↔ space ↔ star with velocity carried exactly), ships (handlings as data, assist/Newtonian, atmosphere and wind, gear, pulse drive, cockpit/chase cameras, HUD), walk-in interiors as separate physics worlds with gravity plates (`flight_realm.cpp`), jetpack, zero-G dampers, mag boots, network flight; `ship.*`, `frame.*`, `realm.*`, `suit.*` |
| `engine/net_admin.cpp`, `net_bots.cpp` | admin kit (permission levels by identity, chat `/` commands, bans by identity/name/address, token-protected `net.rcon`); bot clients for load tests (`net.bots`) |
| `engine/timeline.*`, `timeline_editor.cpp` | timelines/cutscenes: keys on any reflected property (bezier/linear/constant), clip, audio, event, camera-cut and activation tracks, Director component (bindings by slot, skippable via the `skip_cutscene` action in the "cutscene" set: games that switch action sets must include it), Timeline panel with record mode and curve editor; `timeline.*` and Luau `timeline` |
| `engine/physics_shapes.cpp`, `tween.*`, `cursor.*`, `http.*`, `script_extras.cpp` | colliders from models (Mesh, Convex hulls, Cylinder; `continuous` for fast bodies), tweens (`tween::to`, Luau `tween.to/sequence`), custom cursors, HTTP client (`http::get/post`, Luau `http`; no TLS yet); entity tags live in scene.h (`scene.findTagged`, Hierarchy `#tag`) |
| `engine/kit_dialogue.cpp`, `kit_quest.cpp`, `kit_dialogue_editor.cpp`, `kit_combat.cpp`, `kit_weapons.cpp` | dialogue graphs (`data/dialogue/`, conditions, actions, dialogue box, visual-novel scenes), quests (`data/quests/`, objectives, log on J, markers, journal, saved), melee combat (moves, combos, stamina, block/parry/dodge, posture), weapons (`data/items/weapons.json`: hitscan/projectile, magazines, reload, fire modes; lag-compensated on the server), BT nodes Melee/Shoot; all server-decided |
| `engine/store*.cpp`, `store.h` | store-neutral platform services: achievements (`data/achievements.json`, toast, Achievements page), stats, leaderboards, cloud saves, presence, lobbies/invites; local backend, Steam backend only with `-DKOSMOS_STEAMWORKS_SDK` |
| `engine/mods.*` | player mods: `<userdir>/mods/` folders or `.kmod`, Mods page (order, conflicts), data merge + file overlay (`setProjectOverlay`), sandboxed Luau with a CPU budget, server mod check, Project > Export Mod; only active in game builds (`--game`, exports, `--server`, `--mods`) |
| `engine/import_fbx.cpp`, `asset_ids.cpp`, `video.*` | FBX (ufbx), OBJ+MTL, glTF extensions, `<model>.import.json` + Import panel, stable asset IDs (`"$assets"` in scenes, Rename keeps references); video (pl_mpeg MPEG-1: VideoPlayer component, `<video>` UI element) |
| `engine/text.*`, `third_party/harfbuzz`, `sheenbidi`, `mbedtls` | text: ICU-lite messages (plural/select/number) in `ui::tr` and RML, `lang.*` CSV/PO tools, HarfBuzz + SheenBidi font engine for RmlUi, fallback fonts (assets/fonts, system fonts), IME; HTTPS for `http::` via Mbed TLS |
| `engine/render_gi.cpp`, `shaders/gi*.glsl` | real-time GI: six planet-locked voxel cascades (voxelised terrain, grids, models; no geometry shaders), software-traced DDGI-style probes with visibility, multi-bounce; replaces the sky light where it knows better (caves/rooms go dark); `render.gi`, Lighting panel, presets Medium/High |
| `engine/import_pack.cpp`, `import_restyle.cpp`, `sky_ldr.cpp`, `render_retro.*`, `character.*` | asset packs (`import.pack`: prefabs, colliders, LODs, `ps1` preset), `import.restyle <src> --match <ref>` (low-poly kits restyled to match PSX packs), LDR skies (panoramas, cubemaps, crosses), retro looks (`render.retro ps1|lowpoly|flat|toon`, RetroLook component), modular characters (CharacterLook: parts on one skeleton, tints, shapes, sockets, customiser screen) |
| `engine/worldgen*.cpp`, `worldgen.h`, `tree.cpp`, `data/biomes.json` | biome world generation (generator 2): biomes from climate, biome ground/shape/scatter (game prefabs, wind sway), strata + ore veins by planet `tier`, caverns + cave biomes, structures (surface ruins, underground crypts), tree felling (scatter trees promoted near players, physics topple, logs); `biome.*`, `worldgen.*`, `tree.chop`; Luau `terrain.materialAt`, `world.biomeAt` |
| `engine/savegame.*` | save games: slots (`user()/saves/<project>/<slot>/`), thumbnails, autosave, quick save/load, hooks for game data, `save.*`, Saves panel |
| `engine/vehicles.cpp` | built-in "Car" (drive any Vehicle: enter/exit, chase camera, HUD) and "Checkpoint" behaviours, `vehicle.*` |
| `engine/nav.h`, `nav.cpp`, `navmesh.h`, `agents.cpp` | navigation: Recast/Detour tiled navmesh built at runtime round agents (flat worlds; tangent regions on planets), NavAgent crowds, path/ray queries, `nav.*`, Navigation panel |
| `engine/scene.*` | entities, components, reflection (`KFIELD`), save/load (in-place, used by undo and play/stop), built-in components |
| `engine/app.*` | the `Engine`: main loop, editor/game modes, play/stop, run-in-window, session restart, game-module loading, engine commands |
| `engine/live.cpp` | the live API: HTTP on 127.0.0.1 (commands, screenshots, log) |
| `engine/net*.{h,cpp}` | multiplayer (ENet): sessions, commands, Network panel and the protocol notes (`net.cpp`), replication (`net_repl.cpp`), interpolation/LAN/UPnP (`net_util.cpp`), dedicated server loop (`net_server.cpp`) |
| `engine/kosmos.h` | the one header game code includes |
| `engine/main.cpp` | `main()` (+ re-exec for session restarts) |
| `engine/project.cpp` | projects: list/open/create, template worlds (flat, space, empty), the new-project game code template |
| `engine/controllers.cpp` | built-in behaviours: "Character" (walk/run/jump, first/third person, pad) so new projects play with no code |
| `projects/<name>/` | **a game**: `project.json`, `game/*.cpp` (its module, `libgame_<name>.so`, hot-swapped), `scenes/`, `prefabs/`, `assets/`, `data/` (overrides: `input.json`, `materials.json`) |
| `projects/kosmos/` | the space voxel sandbox (Player behaviour, multitool, builder, HUD, `player.*` commands) |
| `shaders/*.glsl` | one file per program, all stages inside (`#ifdef VERTEX/GEOMETRY/FRAGMENT`), `#include "common.glsl"`; hot-reload on save |
| `assets/fonts/` | Roboto (Apache-2.0), Noto Sans Mono (OFL) |
| `tools/kctl` | live API client (python3, stdlib) · `tools/headless.sh` runs the engine offscreen |
| `third_party/` | vendored: SDL2, Dear ImGui (docking) + ImGuizmo, glad, Jolt, ENet, miniupnpc, Recast/Detour, miniz, miniaudio (+stb_vorbis), cgltf, Luau, Box2D v3, RmlUi + FreeType, glm, nlohmann json, stb, FastNoiseLite (`third_party/VERSIONS.md`) |
| `data/` | engine defaults: `materials.json`, `input.json`, `audio/` (synth recipes, music styles), `samples/` (glTF test models, attributed) |
| `docs/` | VISION, ARCHITECTURE, ROADMAP, LOG (memory), RESEARCH, REUSE |

The old game (`../DokuQuest-Smooth/`) is the owner's own work and **all of it may be used**. Treat its folder as
read-only (copy from it, don't edit it), and see `docs/REUSE.md` for what fits Kosmos and what would tie it back to
the block world.

## Build and run
```
cmake -S . -B build -G Ninja            # RelWithDebInfo by default
ninja -C build                          # build/bin/kosmos, libkosmos_engine.so, libkosmos_game.so
build/bin/kosmos                        # opens the editor on the last project (else projects/kosmos)
build/bin/kosmos --project <name|dir>   # open a given project
build/bin/kosmos --game                 # the game alone (what "Run in window" / a released build runs)
```
12 threads, so plain `ninja` is fine. Shaders and data are read from the source tree (edits hot-reload).

## The live workflow (how agents work with the owner)
- The owner's editor listens on **127.0.0.1:7878**. Talk to it with `tools/kctl <command>` (e.g. `tools/kctl help`,
  `tools/kctl ent.list`, `tools/kctl shot out.png --window`). Everything an agent sends shows in the owner's console
  as `AI > ...` and in the viewport's AI badge. Don't run destructive commands (scene.load, ent.delete, terrain.clear)
  on the owner's session without being asked; `undo` exists.
- What reloads how:
  - `shaders/*.glsl`, `data/materials.json`, `data/input.json` (and the project's `data/` copies): save the file -> live.
  - `projects/<p>/game/*.cpp`: `ninja -C build game_<p>` (or `tools/kctl game.build`, or F7 in the editor) ->
    hot-swapped in place, scene and play state kept. A brand-new project needs `cmake -S . -B build` once (F7 does it).
  - `engine/*`: `ninja -C build` -> every open editor **restarts itself into the same session** (scene incl. unsaved
    edits, camera, selection) about 1.5 s after the build settles. Tell the owner when you are about to do this.
- Your own test instance: `tools/headless.sh <userdir> --live-port 7900` then `KOSMOS_PORT=7900 tools/kctl ...`.
  Never use the owner's user folder (`~/.local/share/Kosmos`) for tests; use a scratch `--userdir`.
- Checking your work: `kctl wait-ready`, `kctl shot file.png [--window]` and look at it; `kctl stats`; `kctl log`.
- Gameplay tests: `play` (or `mode game` + `play`), then `input.key W 120`, `input.mouse left 30`, `input.look dx dy n`,
  `player.look yaw pitch`, `player.tool n`, `player.info`. `run` starts a game window (its API is on 7880).
  Headless runs at ~400 fps, so 120 frames is ~0.3 s. `input.*` answers after its frames have passed.
- Subsystem commands: `model.spawn <path> [scale]`, `light.spawn`, `anim.play`; `vehicle.spawn car|truck|bike|tank`,
  `vehicle.enter`, `vehicle.info`; `physics.debug`, `physics.ray`; `audio.play synth:<name>`, `audio.music <mood>`;
  `net.host [port] [noupnp]`, `net.join <addr>`, `net.status`, `net.sim <lag> <jitter> <loss>`; a dedicated server is
  `kosmos --server` (live API on 7870). **`net.host` asks the real home router to forward ports**: tests must run
  through `tools/headless.sh` (it sets KOSMOS_NO_UPNP=1) or pass `noupnp`;
  `nav.spawn <n>` (test NPCs where the view looks; not in water), `nav.goto`, `nav.debug on`, `nav.stats`.
- Scripts: `projects/<p>/scripts/*.lua` (examples in projects/sandbox/scripts). `script.attach <ent> <path>`, `lua <code>`
  (REPL in the running scene), `script.list`, `script.errors`, `script.bench`.
- Saves: `save.game [slot] [title]`, `save.load <slot>`, `save.list`, `save.info <slot>`, `save.autosave [min] [slots] [editor]`.
  Game code adds its own sections with `saves::addHook(key, write, read)`.
- Input: player 1 = keyboard, mouse and the first gamepad touched (`Input::sharedPad`); Start on another pad adds a
  split-screen player. Gameplay reads `actions()` with `kbm = engine().gameInput`, so pads play even when the editor
  has the keyboard. `input.vpad add|<n> <button>|<n> axis <A> <v>` is a virtual gamepad for tests.
- UI regression tests: `tools/ui_test.sh <outdir> <port>`, `tools/options_test.sh <outdir> <live-port> <net-port>`.
- Player options from code: `options::get/set/onChange`; commands `options.list/get/set/reset/open`, `shell.open <screen>`.
- Editor for agents: `ent.find <words> [c:Comp]`, `selection get|set|add`, `batch [atomic] [dry] cmd ; cmd` (one undo step),
  `editor.state`, `scene.tabs/open/switch`, `profile.start/stop/dump`. Raw window input for tests: `window.click x y`,
  `window.key ctrl+d`, `window.type text` (`ui.*` is the game UI: `ui.open`, `ui.click <id>`, `ui.type`).
- Editor shortcuts: Q/W/E/R select/move/rotate/scale, G snap, X local/global, F frame, End drop, F2 rename, Ctrl+P palette,
  Ctrl+1..9 store camera bookmark, 1..9 recall.
- Agents: `tools/kosmos-mcp` is an MCP server over the live API (tools from `help`, screenshots, batch, events;
  `--name` tags your edits in History). `GET /events?since=N&wait=S` is a change feed. `undo`/`redo [mine|agent]`,
  `history`. Scripted playtests: `test.run <file>`.
- Test runs (tools/headless.sh) set KOSMOS_STRICT_PORT: if the live port is taken the run stops (exit 4) instead of
  moving to the next port. Quit every instance you start; check `ps` for leftovers.
- Update hooks (`engine().addUpdateHook`) run once per frame after the world moved and before it is drawn.

## Projects, worlds, prefabs, input
- One engine, many games: `project.list`, `project.open <name>` (restarts the editor into it), `project.new <name>
  flat|space|empty`. Editor: Project menu. Scenes save into the open project (`scene.save`).
- Worlds: a Terrain is a planet (shape Sphere, with a Body for orbit/gravity) or an endless flat world (shape Plane,
  gravity from the `World` component, a sun with `DayCycle`). `world.flat [seed]` makes one. Same tools and LOD.
- Prefabs: `prefab.save <entity> [name]`, `prefab.spawn <name|path> [x y z]`; Assets panel drag-and-drop.
- Input: named actions in `data/input.json` (+ project override); code reads `actions().value/down/pressed(name, input, pad)`.

## Design facts to keep straight
- Density: `d < 0` solid, `d > 0` air, metres. ONE SDF + ONE material channel; the meshed triangles are what is drawn
  AND collided with (the old game's two-sources-of-truth bug: `docs/REUSE.md`).
- Planet frame: origin at the planet centre, rotating with it. Terrain, physics and anything on a planet live there.
  World frame = star system, doubles. GPU gets camera-relative floats. A Body orbiting a Body is placed in its parent's
  inertial frame (moons don't spin with planets); everything else inherits the parent's rotation.
- Terrain edits are an ordered log (`SdfEdit`), applied during chunk generation at every LOD: saves are seed + edits,
  and edits are tiny network messages.
- Chunk = 32^3 cells; LOD0 cell = `PlanetParams::voxel` (0.25 m); octree node level L has cells 0.25 * 2^L m.
- Reflection: describe fields once with `KFIELD`; the inspector, saving, undo, play/stop restore and `ent.get/ent.set`
  all use it. Game-defined components are re-created through it on hot reload.
- Registrations made by the game module (commands, behaviours, component types, HUD) are dropped on unload: never
  keep pointers into the module elsewhere. Engine-owned state the game needs across reloads (characters) lives in the
  engine (`Engine::character`). Per-player state goes in `Script::props` (JSON).

## Rules
- Read only what the task needs; targeted edits; don't reprint files you didn't write. A build error that survives two
  fixes: stop and report it.
- Few, large-ish files; no file over ~1500 lines; no new folders without a reason. New engine `.cpp` files need no CMake
  edit (glob), but prefer adding to the subsystem's file.
- After a work session add a dated entry to `docs/LOG.md` (what changed, what you measured, what's open) and tick
  `docs/ROADMAP.md`. Big decisions go in `docs/ARCHITECTURE.md`.
- New material agents add is original. Genre mechanics are fine; no copying another game's names, art, data or look.
  (DokuQuest's material is the owner's own and is free to use.)
- Reusing open-source engine code is encouraged (docs/RESEARCH.md §28; reference copies in `~/.cache/kosmos-ref`,
  fetched by `tools/fetch-refs.sh`): MIT/BSD/zlib/Apache only, keep the copyright line in a
  `// Ported from ...` header and add a row to `third_party/NOTICES.md`. GPL/LGPL/custom-licence code (Luanti, Veloren,
  Defold, Spartan, Unreal...) is ideas only.
- Never push, tag or release without the owner's OK. Commit locally with clear messages.
- Owner's rules (from DokuQuest; confirm if unsure): full controller support everywhere; no hunger mechanic.
- Portability (Windows builds with MinGW-w64; Wine tests): check absolute paths with `isAbsPath()`, never
  `p[0] == '/'`; use `os::` (core.h) for processes, environment and shell. `thread_local` must not cross module
  boundaries (the C++ runtime is static per module on Windows).
- Regression suite: `tools/run_tests.sh <outdir> <port> [--quick] [--wine]` (baselines in tests/). It includes quit
  timing (editor < 2 s, dedicated server) and a shader portability check (every variant compiled to SPIR-V by
  `kosmos_shadercheck`): new shaders must stay portable. No geometry shaders. Backend plan: docs/audit/G_backend_plan.md. Windows:
  `cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake && ninja -C build-win`; run with
  `tools/wine.sh` in your own WINEPREFIX. Exports: `kosmos --project P --export DIR [--target linux|windows]`.
- The jetpack/zero-G suit is opt-in per project: `data/flight/suit.json` "jetpack": {"wear": true} in the project
  (a project's file only lists what it changes). The space template and projects/kosmos wear it.
- Kits are server-owned on client players: client scripts can't give, heal or apply effects unless the game allows it
  (`kit::allowClientOps`). Network protocol is version 4.
- The engine is published at https://github.com/FartGarfunkel/Kosmos (public, all rights reserved: LICENSE). `git push`
  only when the owner says so; never force-push. Before a push: no bought assets, no personal data, no keys.
- Bought asset packs (heyheythere PSX packs in `../Project-Kosmos/assets/`, later the Stylized kits) are licensed for
  use in games but NOT redistributable: never copy their files (models, textures, scripts) into this repo, engine
  templates, sample projects or example mods. They belong to the game, Project-Kosmos (`../Project-Kosmos/`). Test
  engine features with your own stand-ins.
- Owner's rule (2026-12-10): work in order. The MUST items of docs/ROADMAP.md Known gaps group I go in, in rank
  order, before less important gaps (SHOULD items, polish). A bug that breaks an existing feature is fixed at once.
- Owner's rule (2026-12-10): "things that are rough will have to be fixed". A known gap is a bug: fix it before
  reporting, or add it to docs/ROADMAP.md "Known gaps" with the exact reason. Every report ends with a status
  table of its gaps.
