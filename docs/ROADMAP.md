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
| One physical environment: shared wind field (foliage, particles, cloth, hair, water, clouds, flight, audio), weather simulation (climate, fronts, seasons), snow/wet accumulation, hair/fur spring bones, flowing water + shallow-water sandbox fluid | all | ✅ (ground cover not networked/saved ⬜) |
| Soft bodies (cloth, rope, volumes); vehicle damage (mesh dents or BeamNG-style node-beam), parts, repair, swapping, fluids | D S F | ✅ (see Known gaps H) |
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

## Known gaps: every one must be fixed (owner, 2026-12-10: "things that are rough will have to be fixed")
Collected from every agent's report. Tick when fixed AND verified. Groups match the polish agents' file ownership.

**A. Life, animation, AI** (`life_*`, `anim_*`, `assets`, `agents.cpp`, `kit_ai/brain/perception`)
- [~] Creature feet slip when blending walk/run or turning on the spot: true step planning (planted feet locked until lift)
- [x] Serpent bodies follow the ground along their length
- [~] Flyers and swimmers avoid obstacles (not only the ground)
- [x] Killed creatures go ragdoll (test with generated skeletons); death clip as fallback
- [ ] A herd appeared tipped over once in Play (find and fix)
- [x] Brain option to not add a NavAgent (flyers/swimmers); NavAgent "arrived" log flood
- [x] Untamed spawned creatures not written into saves; killed list pruned
- [x] Animation on a dedicated server (no GPU): skeletons and clips load CPU-side so graphs, events and root motion run
- [x] Anim graph triggers reliable over the network
- [x] Root motion Apply follows the ground; the Character consumes root-motion Velocity
- [x] Look-at axis configurable (not only +Z); ragdoll total-mass setting; partial/powered ragdolls for hit reactions
- [x] Animation retargeting between skeletons
- [x] Perception: spatial index + budget cap; hearing from footsteps, gunshots and explosions automatically
- [ ] Late joiners and bandwidth with many creatures tested

**B. Rendering, lighting, water, VFX, terrain** (`render*`, shaders, `vfx_*`, `water_*`)
- [x] Planet fly-over frame spikes (LOD selection traversal up to ~14 ms): select only when the camera moved enough, child pointers
- [ ] Grass/rock borders seen from orbit follow coarse triangles (per-pixel material on far chunks)
- [x] Point-light shadows (atlas); GPU culling (frustum + Hi-Z) (occlusion not yet on scatter instances)
- [ ] Local reflection probes; clouds in the sky light; sky light must not light caves (sky visibility/occlusion)
- [~] Motion vectors for particles and far planets
- [x] Planet globes: rings, cloud shell, air rim
- [ ] Dynamic resolution and the first-run GPU benchmark verified under real load
- [x] UI and colour filter correct at render scale < 1; `kctl shot` in editor Play returns the play view
- [~] Water: river volumes (swim/float in rivers), settings saved + a Water panel, planet-sea cascade blending, ring jump at 1.5 km, whitecap shape
- [~] Particles: fog/haze under clouds and below the sea surface, hidden behind clouds; GPU sub-emitters; off-screen collisions
- [~] Decals: a "receive decals" mask (not on characters); normal-mapped decals
- [x] Lightning bolt geometry with a position (audio thunder uses it)
- [x] glTexStorage2D with a zero size (GL error seen in Problems)
- [x] VFX shaders compile on first use and are not in the startup "N/N shaders compiled" count (a broken particle shader went unnoticed): compile them at startup or in a check
- [x] Decals are invisible on snow-covered ground (the snow pass draws after decals)

**C. Editor, UI, options, scripting, 2D** (`editor_*`, `ui*`, `script*`, `twod*`, `project.cpp`, `projects/kosmos`)
- [x] A Camera component (create menu item); imported models auto-scaled; Input panel hold/toggle/double-tap modes
- [x] Shader errors at exact lines (#line directives through includes)
- [x] Undo of Body/DayCycle transforms; right dock with too many tabs (layout)
- [x] Stats panel shows garbage altitude in 2D
- [x] Options per split-screen player; Escape opens the pause menu in editor Play
- [ ] `projects/kosmos` example game on input actions, look settings and CameraRig/drawPosition
- [x] Game shell and engine strings translated (de, fr, es at least); language switch keeps focus
- [~] World-space UI panels lit; HarfBuzz text shaping (complex scripts, RTL); UI sounds
- [x] Luau: type checking + a luau-lsp definitions file; editor tool scripts and autoload (entity-less) scripts; joint zero angle
- [~] 2D: light occluders/shadows; one-way platforms; networked tile edits; tilemap mipmaps; ortho clustered lights; missing-scene fallback for 2D projects
- [x] The engine's hang after `quit` (seen once): find and fix
- [ ] A Camera/arena template with weapons (needs the combat kit in D)

**D. Networking, kits authority, voxels, persistence** (`net_*`, `kit_*` gameplay, `voxel_*`, `worldstore`, `terrain_*`)
- [x] Server-owned Health/Inventory/Stats/Equipment on client players (anti-cheat), clients request changes
- [x] Join spot on flat worlds (client spawned ~1.2 km from the host)
- [x] Player records and reconnect for split-screen players 2-4; lag compensation across frames
- [~] IPv6 UDP; per-message-type stats; bot clients for load tests; LAN announce switch; NAT rebinding; forwards left by a crashed dedicated server
- [x] Admin kit: ban/op lists, permissions, kick/ban by identity, token-protected remote console
- [x] Voxel edits replicated as operations (spheres/boxes), not per-voxel cells
- [~] Voxel structural support (pieces that are barely attached fall); terrain islands fall
- [ ] Sharp-style slivers; AO on meshed cube grids; ray-march precision past 8k voxels; spot-shadow LOD
- [ ] `.vox` materials (MATL) and layers; glTF voxelisation with vertex colours, texture transforms, data URIs
- [ ] Navmesh builds static grids per chunk (big grids)
- [x] Combat kit: melee move timing, stamina, parry (DokuQuest attack_moves) and a weapons kit (hitscan/projectile guns, ammo, reload) for shooter templates
- [x] Item icons rendered from models; floating text in RmlUi instead of ImGui
- [x] Props in a saved scene sink before terrain colliders exist at Play start
- [ ] World store: evict baked chunks from memory; two-level chunk map; sector-based region files; clients bake; region bandwidth budget; grids encoded off the main thread; SQLite backend for servers; client chunk cache
- [x] Loading saves during network sessions (host re-sends the world)

**E. Physics, vehicles, cameras, flight** (the "flight" agent's files: `physics*`, `vehicles*`, `camera_rig`, `controllers`)
- [x] Remote players drawn at raw positions on the host; footsteps for remote players
- [~] Network driving: rolled-over cars diverge; hovercraft/flyer/trailer over the network
- [x] Auto-crawl into low gaps; ledge hang and climb
- [x] Fall gravity ×1.35 vs Health fallSpeed default (falls from 3 m hurt)
- [x] `kit::waterAt` scans every entity per character per step (spatial index)
- [x] Per-voxel physics surfaces on building grids; a skid sound
- [x] Camera rig settings (bob, shake, FOV kick, landing dip) on the options screen
- [~] Flight leftovers: a client piloting (coded, untested); players in other frames freeze on the host; a lone spacewalker crossing a frame boundary online; a deployable ramp/door (a ladder stands in); landing checks only the slope and doesn't use streaming holds; interiors only for voxel-grid hulls; ships server-checked like cars
- [ ] Seamless travel between star systems: fly out of one system and into the next without `Scene::clear()` (system
      frames, sphere-of-influence hysteresis, velocity carried over; the neighbour system streams in, the old one out)

**F. Environment** (`environment.*`, `env_*.cpp`, `anim_spring.cpp`, `fluid_water.cpp`)
- [ ] Snow/wetness maps, tracks and poured water saved (WorldStore) and the same for every player (network)
- [ ] Snow grip identical in client prediction and on the server
- [ ] Poured water freezes; sea ice drawn on the sea
- [ ] Full overcast reads as a cloud deck, not one solid mass; fronts drawn as bands, not three round zones
- [ ] Waterfall spray outside play mode (editor)
- [ ] Terrain wind maps include terrain edits; forests shelter the wind
- [ ] SpringBones: automatic body colliders; fur/hair-card rendering that sways in the wind
- [ ] Planet temperature from the star's distance and luminosity (not a flat 14 °C base)
- [ ] Wind sources apply the frame they are added; `env.at` aboveGround includes edits
- [ ] Explosions push the air (`env::addWindSource` from the kits' explode)
- [ ] `env.gpucheck` says "warming up" until the wind texture is filled (a reading taken at startup looked like a 1.6 m/s error)

**G. Planets and galaxy for games** (`space.*`, `planet.cpp` generator side; after polish B merges)
- [ ] Space scale as a project setting (planet size range, AU in metres, year length, day length; real scale allowed)
- [ ] Data-driven planet generator: the game defines layers (strata by depth), its ores (depth range, vein shape,
      rarity, biome), cave kinds (tunnels, caverns, lava tubes), a core and mantle, biomes; the engine only runs them
      (DokuQuest's generator as the first preset)
- [ ] Digging reaches the planet's centre (no fixed 120 m floor), with the octree/LOD and colliders keeping up
- [ ] More than one galaxy (a seed per galaxy), and asteroid belts/rings as places

**H. Soft bodies and vehicle damage** (`softbody*`, `physics_softbody.cpp`, `vehicle_damage*`, `vehicle_parts.cpp`, `vehicle_nodebeam.cpp`, `vehicle_editor.cpp`)
- [x] A 60 km/h head-on `vehicle.crash` in the sandbox left rear wheels, rear suspension, trunk and doors at 0% (the agent's own test damaged only the front): find the extra hits and fix
- [x] A client removing/installing a part over the network (was blocked by the kit-player join bug, fixed on main)
- [x] The Vehicle panel opened and checked; a held part used up on the server for network clients
- [x] Crates slide off the rope bridge deck in `softbody.demo`
- [ ] glTF car bodies tested with a real model; dents on a dedicated server for glTF bodies
- [ ] Free soft bodies (jelly) synced over the network; sharper crumples in node-beam mode

**I. Engine feature parity** (from docs/audit/F_engine_parity.md: 68 MUST rows in 33 work items, ranked; sizes S-XL).
WORK ORDER (owner): these go in, in rank order, before groups A-H's less important items. Bugs in existing features first.
- [x] 1 Colliders from models: mesh, convex, cylinder, continuous collision (M)
- [x] 2 Live prefabs: overrides, nesting, variants (L)
- [x] 3 Windows build, then multi-platform builds (L)
- [x] 4 Tweens (S); keyframes on any property, curve editor, cutscene timeline (L)
- [x] 5 Real release builds: packed, stripped, `--export`, Steam Deck check (M)
- [x] 6 FBX, OBJ, full glTF, per-asset import settings, stable asset IDs (M+M)
- [x] 7 Model LODs, impostors, occlusion culling (M+M)
- [x] 8 Camera component and render-to-texture (M)
- [x] 9 Entity tags/groups; autoload scripts (S)
- [x] 10 Point-light shadows (M) · 11 Blend shapes (M) · 12 Compressed textures (M)
- [x] 13 Material editor with custom shaders per material (L) · 14 Reflection probes and HDRI skies (M) (baked probes not saved to disk yet)
- [x] 15 Unit tests, a saved regression suite, CI (M)
- [x] 16 Dialogue with choices, and quests (L)
- [x] 17 Navigation: jump/ladder links, agent sizes, moving obstacles, 2D nav and A* (M-L)
- [x] 18 2D: polygon colliders, one-way platforms, 2D shadows (M)
- [x] 19 Text: translations, plurals, CJK fonts, IME, right-to-left (M)
- [x] 20 Depth of field and motion blur (M) · 21 Retargeting (M) · 22 Luau type checking and a script debugger (M)
- [x] 23 Add-on system and editor tool scripts (M) · 24 Steam behind a store-neutral API (M) (Steam backend compiled, never run) · 25 Video playback (M) (MPEG-1)
- [x] 26 HTTP/HTTPS client, server authority, admin tools (S+M) (HTTPS on Windows untested) · 27 Combat and weapons kit (L) ✅ · 28 Animation on servers (M)
- [~] 29 Custom cursors, sound variations, camera-shake options (S) · 30 Player mods (L) · 31 Manual and tutorials (M)
- [x] 32 Real-time global illumination (XL)
- [~] 33 Graphics backend (XL). Phase 0 ✅: Windows on GL 4.5, no geometry shaders, SPIR-V portability check in run_tests/CI. Next per docs/audit/G_backend_plan.md: 1 shader cleanup on GL (uniform blocks, explicit locations), 2 a thin RHI on GL, 3 passes onto the RHI, 4 Diligent Vulkan, 5 Android, 6 WebGPU, 7 D3D12
(Several overlap polish lists A-D: those agents tick them there.)
Assignment plan (2026-12-10 night; each agent stabilises its written work first, then takes MUSTs in rank order):
- parity1: #1 colliders, #4 tweens, #9 tags, #29, #26 HTTP
- platform: #3 Windows (MinGW + Wine tests), #5 release builds, #15 tests/CI
- polishC: #2 live prefabs (overrides, nesting, variants), then #13 material editor, #22 script debugger, #23 add-ons
- polishB: #7 LODs/impostors/occlusion culling, #8 render-to-texture, #10 point shadows, #12 compressed textures, #14 probes/HDRI, #20 DoF/motion blur
- polishA: #4 timeline ✅, #11 blend shapes ✅, then #6 asset import (FBX via ufbx, OBJ, full glTF, import settings, asset IDs), #25 video playback
- polishD: #16 dialogue and quests, #27 combat/weapons kit
- flight2: #17 navigation (links, agent sizes, moving obstacles, 2D A*)
- later: #18-19, #24-25, #30-33

**J. Found while merging the MUST items (2026-12-11)**
- [ ] Manual: the prefabs page still says prefabs are copies (they are live now); the RPG tutorial should use the dialogue/quest kit
- [ ] A Create-menu entry for ships (`ship.spawn` only works in Play); a Luau `ui` library (docs use `run("ui.set ...")`)
- [ ] Mods are checked between server and client but not downloaded from the server; the store has no "subscribed items" folder API yet (mods::addFolder is ready)
- [ ] Draco-compressed glTF; Theora/stereo video; OBJ/FBX flat normals
- [x] #32 real-time GI (XL) done 2026-12-11

**K. Asset packs and art style (owner, 2026-12-11: heyheythere's PSX bundle and Stylized low-poly kits; FBX/GLB/OBJ, 64-128 px textures)**
- [x] Import a whole pack folder in one step: a prefab per model (colliders, LODs, materials), folders kept, thumbnails, re-import keeps edits
- [x] Pixel-art textures: nearest filtering / no blur per material or per import (64-128 px PS1 textures)
- [x] LDR skyboxes: 6-face cubemaps and panoramas from PNG/JPG (the packs' skies), not only HDR/EXR
- [x] A retro PS1 look (per project or camera): vertex snapping, affine texture warp, colour depth + dithering, low internal resolution with crisp upscale, distance fog; and a flat/toon option for the stylized kits
- [x] Modular characters: clothing/hair/parts skinned to one skeleton, colour tint masks, blend-shape sliders, sockets for held items and tool heads; a character customiser kit (the parts themselves are game content)
- [~] Retargeting the packs' humanoid animation library onto our characters (uses #21) verified with a real pack
- [ ] Read heyheythere's per-pack `props.json` (pieces, groups, sizes, animations, "what it does when used", demo layouts) in `import.pack`, so doors, keypads, levers and machines come in working (Interactable/tween/timeline), not as still models
- [ ] Projects outside the engine folder (the game lives in `DokuQuest-Space/Project-Kosmos/`, a sibling of Kosmos)
- Licence note (owner bought the PSX packs 2026-12-11; zips in `Project-Kosmos/assets/`, the `-assets.zip` of each pack is the one we use): use in any games, modified or not, no credit needed; NOT redistributable alone or in packs/templates/libraries, so never inside the engine repo, its templates, sample projects or example mods. Their Godot `psx_look` addon is a reference for tuning our PS1 look only (no code copied).
- [~] Restyle tool (`import.restyle <src> --match <ref>`): the Stylized low-poly kits made to match the PSX packs (palette from the PSX textures, dithering, PS1 grain by material class, 64-128 px, nearest filtering, optional decimation); originals untouched; side-by-side previews; then run over all 17 kits once downloaded and tune by eye

**L. Found with GI (2026-12-11)**
- [x] BUG: digging ~25 m down on a kosmos planet opened a huge natural cavern that did not mesh (no surface drawn)
- [x] BUG: with GI off (Low), the atmosphere's haze lights underground surfaces
- [x] BUG: motion blur's first dispatch costs 1-14 ms once (a hitch): warm it up
- [ ] GI: voxelise ray-marched voxel grids and foliage/rocks (they receive bounce light but add none); ship interiors on their own grid; an optional screen-space detail layer
- [ ] Restyle: skinned models keep their geometry (bake output is static glTF); verify with the real packs

**M. Publishing (owner, 2026-12-11): once the engine work is done, Kosmos goes on https://github.com/FartGarfunkel/Kosmos with a description and example screenshots. Ask the owner before pushing anything.**
- [x] Owner's choice: the engine's own licence and public/private (public, all rights reserved; MIT or similar maybe later)
- [x] Audit every file in the repo for redistribution: sample models/textures/fonts in projects/ and data/ (licences recorded), no bought pack files, no keys/tokens/personal paths, no large stray files in history
- [x] (pushed 2026-12-11) README for GitHub: what Kosmos is, features, screenshots (planets from orbit, ship interior, weather, vehicle damage, GI, PS1 look, editor with the timeline/visual scripting), build instructions (Linux, Windows cross-build), licences
- [ ] Run the CI workflow once on GitHub by hand (Actions > build > Run workflow), fix it, then turn push triggers back on
- [ ] Refresh the screenshots with real art once the game imports its packs (screenshots of bought assets are allowed)

**N. Found 2026-12-11 (visual scripting merge) and needed by Project-Kosmos**
- [x] BUG: options_test "PedP": one pad A press on the on-screen keyboard sometimes types twice (pre-existing; ui_input.cpp timing?)
- [x] BUG: a Static body moved by `tween.to` ends at a different height on a client than on the server
- [x] External projects build their C++ game module (CMake globs only projects/*); Project > Open lists them
- [ ] Snap building kit (Valheim/Enshrouded): sockets, ghost preview, structural support, costs/refunds, networked (Project-Kosmos builds a Luau version first)
- [ ] Radial selection wheel widget; full-body first person with seamless first/third person switching
- [ ] Item material variants (tool heads that look like their ore); ores per planet tier (with group G's data-driven generator)

**O. Engine gaps found by Project-Kosmos (2026-12-11)**
- [x] Luau: set UI data and receive UI button events directly (games use console commands today)
- [x] A model spawned by file path never loads (only prefab spawns work)
- [x] Luau: an item definition's model; raycast ignore list should skip the caller's own character capsule
- [x] A Static body switched to Dynamic at runtime doesn't start simulating
- [x] Surface-crawling movement + navigation (spiders on walls/ceilings: per-creature "down" from the surface, NavAgent on vertical/ceiling surfaces)
- [x] Procedural gaits/foot planting for imported creature models (today only generated creatures)
- [~] Flicker far from the planet centre: shadow cascade stability; PS1 vertex snap jitter option
- [ ] FLAKY: test_combat "lag compensation: the shot at what the client saw hits" fails ~1 in 3 (rewind 251 ms, walking host 4.4 m/s misses); check pristine main, find the rewind error
