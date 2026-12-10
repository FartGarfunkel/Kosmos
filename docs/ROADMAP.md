# Kosmos roadmap

## Capability matrix (the engine must run every kind of game the owner plans)
Game types: **S** space voxel sandbox (NMS, Minecraft, TUG, Starbound, Uberdark, JordGlob) · **D** driving (The Long
Drive, Arctic Drive, Drive Beyond Horizons) · **F** voxel shooter (BattleSpades) · **R** RPG (D&D) · **M** online
world (RuneScape/WoW) · **2** 2D (Starbound). Status: ✅ done · 🔶 partial · ⬜ missing · 🔄 being built.

| Capability | Needed by | Status |
|---|---|---|
| Built-in controllers: walking Character, Car (any Vehicle) | all | ✅ |
| Editor: docking panels, inspector (reflection), gizmos, undo, play-in-editor, run-in-window, console | all | ✅ |
| Live collaboration: live API, game-code hot swap, engine restart into the session | all | ✅ + MCP server, change feed, agent-safe undo |
| Ease of use: crash restore, Problems, typed inspector, Create menu, genre templates, Help, drag-drop import | all | ✅ (auto-scaling imports ⬜, hold/toggle in the Input panel ⬜) |
| Editor productivity: multi-select, copy/paste, snapping/grid, scene tabs, thumbnails, material editor | all | ✅ |
| Projects, templates, prefabs, assets panel, export (Linux) | all | ✅ (nested prefab overrides ⬜, Windows ⬜) |
| Input actions, gamepads, split-screen views | all | ✅ rebinding, pad wizard, per-player menus, on-screen keyboard, glyphs |
| Player options + default game shell (title, load, pause, multiplayer, credits), accessibility | all | ✅ (per-player options ⬜, translations beyond English for shell ⬜) |
| Scripting language (no compile step) alongside C++ hot reload | all | ✅ Luau (editor tool scripts ⬜, type checking ⬜) |
| Game UI: HUD, menus, inventories, dialogue boxes, fonts, gamepad navigation | all | ✅ RmlUi (icons for button prompts ⬜, HarfBuzz ⬜) |
| Save games: slots, runtime state, autosave, quick save, thumbnails, game data hooks | all | ✅ (network sessions ⬜) |
| Profiler (CPU/GPU per system) | all | ✅ (renderer CPU breakdown ⬜) |
| Smooth voxel planets, flat endless worlds, block worlds, building grids, edits | S D F R M | ✅ |
| Foliage/scatter (grass, trees, rocks), splines (roads, rivers, rails) | S D R M | ✅ (junctions/bridges ⬜, Bezier handles ⬜) |
| Floating origin / huge distances (thousands of km) | D M S | ✅ flat worlds (3,058 km tested) |
| Rendering: PBR, lights, cascaded + spot shadows, bloom, exposure, FXAA, instancing | all | ✅ + sky light/IBL, LUT atmosphere, TAA/FSR1, GTAO, AgX, presets (point shadows ⬜, real-time GI ⬜, reflection probes ⬜) |
| Particles/VFX, weather, volumetric clouds, decals | all | ✅ (sub-emitters ⬜, fog on particles ⬜) |
| Skeletal animation + crossfade | all | ✅ |
| Animation state machines, blend spaces, IK, root motion, ragdolls | R M F S | ✅ (retargeting ⬜, powered ragdolls ⬜) |
| Physics: bodies, characters, vehicles, joints, triggers, queries, buoyancy | all | ✅ |
| Procedural flora and creatures (body plans, gaits, temperaments, deterministic spawning) | S R M | ✅ (true step planning ⬜, creature ragdolls ⬜) |
| Water: FFT ocean, wave-following buoyancy, pools/rivers, underwater | all | ✅ (river volumes ⬜, water settings panel ⬜) |
| One physical environment: shared wind field (foliage, particles, cloth, hair, water, clouds, flight, audio), weather simulation (climate, fronts, seasons), snow/wet accumulation, hair/fur spring bones, flowing water + shallow-water sandbox fluid | all | 🔄 (env API ✅) |
| Soft bodies (cloth, rope, volumes); vehicle damage (mesh dents or BeamNG-style node-beam), parts, repair, swapping, fluids | D S F | 🔄 |
| Destruction (blocks fall as bodies) | F S | ✅ grids (terrain islands ⬜, structural stress ⬜) |
| Micro-voxels (2.5 cm) at scale: chunked grids, ray-marched bricks, sharp (dual contouring) meshing, .vox import | S F | ✅ (edit operations over the network ⬜) |
| Navigation (navmesh, crowds) | R M S | ✅ flat worlds, 🔶 planets (long trips) |
| AI behaviour trees / state machines / perception | R M S F | ✅ (spatial index for perception ⬜) |
| Audio: 3D, buses, synth, procedural music, acoustics, occlusion, effects, interactive music, synthesised vehicles/weather | all | ✅ |
| Networking: sessions, replication, edits, dedicated server | all online | ✅ |
| Netcode for shooters: prediction, lag compensation, RPCs, scoping | F M | ✅ (vehicle prediction ⬜, IPv6 UDP ⬜) |
| MMO stack: zone servers, database, login, chat, interest-managed spawns | M | ⬜ |
| 2D: sprites, tilemaps, 2D physics, 2D lighting | 2 | ✅ (2D shadows ⬜, one-way platforms ⬜, networked tiles ⬜) |
| RPG kit: stats/dice (SRD 5.2), inventory, dialogue, quests | R M | 🔶 stats, effects, dice, items, crafting, health ✅; dialogue/quests ⬜ |

Status: `[x]` done · `[~]` started · `[ ]` to do. Keep items short; details go in ARCHITECTURE (design) or LOG (history).

## Phase 0: engine and editor foundation (2026-12-09)
- [x] Project layout, vendored dependencies, CMake (engine lib + hot-swapped game module + one program)
- [x] Core: logging, paths, JSON, job system, commands, settings
- [x] Window/GL 4.5, input (keyboard, mouse, gamepads + rumble), file watcher, module loader
- [x] Smooth voxel planets: SDF generator, octree LOD, threaded meshing, skirts, edits log, raycast
- [x] Materials (data/materials.json), ore hard edges, planet palettes
- [x] Building grids 2.5 cm .. 1 m (cubes / smooth), static and dynamic physics
- [x] Kepler orbits, spin, galaxy with real star classes, star-system generation
- [x] Jolt physics: radial gravity, characters that walk round planets, terrain colliders from the drawn mesh
- [x] Renderer: camera-relative doubles, reversed-Z, sky/sun/stars, analytic oceans, atmospheres, tonemap, screenshots
- [x] Scene: entities, components, reflection, save/load in place, undo
- [x] Editor: dockable panels, hierarchy, inspector, gizmos, terrain brushes, build tool, universe browser, console,
      stats, render settings, files + code editor, play in viewport, run in window
- [x] Live collaboration: live API + kctl, AI activity in the editor, game-code hot swap, engine rebuild -> restart
      into the same session, input injection for tests
- [x] Game module: player (walk, sprint, jump, jetpack), multitool dig/add/flatten/paint, builder, hands, crates, HUD

## Phase 0b: a general engine (2026-12-09, owner: "full-featured engine to make anything")
- [x] Projects (one engine, many games), templates flat/space/empty, Project menu, per-project game modules
- [x] Endless flat worlds (plane terrain, World gravity, DayCycle sun, flat sea and sky), block-style terrain
- [x] Built-in Character controller, input actions + Input panel, prefabs + Assets panel (drag into the viewport)
- [x] Renderer: glTF models, PBR, lights, cascaded shadows, bloom/exposure/FXAA, skeletal animation (agent branch `renderer`)
- [x] Audio: 3D sound, buses, the owner's procedural synth and music ported (agent branch `audio`)
- [x] Physics: vehicles (Jolt), joints, triggers/events, queries, layers, buoyancy (agent branch `physics`)
- [x] Networking: ENet sessions, replication, interpolation, edits over the net, dedicated server (agent branch `net`)
- [x] Research Part 2: full-engine feature matrix, libraries, driving/MMO/RPG/voxel-FPS needs (docs/RESEARCH.md §16+)
- [x] Export: `project.export` / Project > Export makes a standalone folder with play.sh
- [~] Navigation: Recast/Detour tiled navmesh, NavAgent crowds (agent branch `nav`)
- [ ] Next, in the order RESEARCH.md §27 recommends:
  - A: Tracy profiler, mimalloc, fastgltf/ufbx/KTX2 asset import, nested prefabs, clustered forward+ with GPU culling
    and TAA, RmlUi player UI, an MCP endpoint on the live API (with tool search, resources, batch edits).
  - B: animation state machines and IK (ozz-animation), ragdolls and cloth, a scripting language (Luau), Steam Audio,
    interest management.
  - C: genre packs:
    - driving: spline roads, car parts and damage, cargo
    - BattleSpades: server-authoritative netcode, falling blocks as dynamic grids
    - 2D mode: Box2D v3
    - RPG: SRD 5.2 rule tables, ink-style dialogue, quests
  - D: world streaming with HLOD, procedural placement of vegetation and props, the MMO server stack (zone servers,
    database, login, chat).
  - E: Vulkan backend, virtual shadow maps, visual scripting.

## Phase 1: make the planet feel good (next)
- [ ] Owner playtest in the real window; tune controls, speeds, brush feel, LOD distance, colours
- [ ] Shadows (cascaded shadow maps) and better lighting (sky ambient from the atmosphere, specular)
- [ ] Port DokuQuest post (bloom, auto exposure) and volumetric clouds (spherical shell)
- [ ] Terrain: sharp features (QEF vertex from DokuQuest's `landDualVertex`) for cliffs and dug edges; smooth brush
      on baked data; check the dark patch seen on a fresh crater wall (chunk rebuild order)
- [ ] Performance: multi-draw indirect for chunks, frustum + horizon culling per node, memory budget, chunk cache
- [ ] Biomes (temperature/moisture), vegetation (instanced, physics-free grass; trees as meshes)
- [ ] Mining yields and inventory; pickaxe with levels; multitool upgrades (heat, charge from DokuQuest's multitool)
- [ ] Free placement of items with physics (dropped items, torches on any surface)

## Phase 2: multiplayer and co-op
- [ ] Port net transport (ENet, LAN discovery, UPnP, TCP relay) from DokuQuest
- [ ] Replication: server-authoritative entities, snapshot interpolation (DokuQuest `net_interp`), prediction,
      terrain edits as messages, grids as deltas
- [ ] Dedicated server (headless `kosmos --server`)
- [ ] Split-screen: per-player views exist; add per-player UI, join/leave, controller menus
- [ ] Audio: port DokuQuest's synth (dsp, music, song, ambience beds)

## Phase 3: space
- [ ] Ships (grid-built), flight model (DokuQuest's ship_flight ideas), thrust + numeric gravity, patched conics
- [ ] Leaving a planet: physics frame switching, atmosphere entry, landing
- [ ] Galaxy map, travel between systems, stations
- [ ] Gas giant rendering upgrades, rings, asteroid belts

## Phase 4: life and water
- [ ] Local water simulation (height field / cellular) near players, buoyancy
- [ ] Procedural creatures (part trees, palettes, procedural walking), flora (L-systems / space colonisation)

## Later
- [ ] The launcher for the released game (news, updater, servers; ideas from DokuQuest's launcher)
- [ ] Mods (QuickJS sandbox with time budgets, versioned native ABI; DokuQuest ideas)
- [ ] Windows build (spawn/run-in-window and restart use POSIX today)
- [ ] MCP server wrapping the live API (so any MCP client can drive the editor)
- [ ] Vulkan renderer (only if GL limits us)
