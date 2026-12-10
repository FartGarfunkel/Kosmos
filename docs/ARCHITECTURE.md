# Kosmos architecture

How the engine is built and why. Decisions are backed by `RESEARCH.md` (section numbers in brackets).
Update this file when a design decision changes.

## 1. Programs and modules
- `kosmos` (one executable) + `libkosmos_engine.so` (everything engine) + `libkosmos_game.so` (gameplay, hot-swapped).
- The program opens the **editor**. `--game` runs the game alone (the editor's "Run in window" starts this as a second
  process on the current scene; a released build runs the same). The player-facing **launcher** (news, updater,
  servers) is a separate program for the released game, built later (`ROADMAP.md`).
- ImGui, SDL2, Jolt, glad are linked into the engine library once (ImGui whole-archive); the game module uses the
  engine's copies through `engine/kosmos.h`. A second static ImGui inside the game module would have no context.

## 1b. Projects: one engine, many games
- `projects/<name>/`: `project.json` (name, template, startScene), `game/*.cpp` -> `libgame_<name>.so` (one CMake target
  per project, found by globbing), `scenes/`, `prefabs/`, `assets/`, `data/` (overrides of the engine's `data/`
  files such as `input.json` and `materials.json`). The engine edits one project at a time. Opening another one
  restarts the editor with `--project` (no session carry-over).
- Templates: **flat** (an endless voxel world with sea, sky and a day cycle: driving, RPG, survival, MMO regions),
  **space** (a generated star system), **empty** (a ground and a box). New project code starts from a template
  `game.cpp`. A project plays at once through the engine's built-in **Character** behaviour; its own behaviour named
  "Player" replaces that.
- Prefabs: an entity subtree as JSON (`saveSubtree` / `instantiate` with fresh ids), linked by `PrefabLink`. The
  Assets panel drags prefabs and models into the viewport, where they land where the mouse points, upright on the
  ground.
- Input: named actions (`data/input.json` + project override) bound to keys, mouse, pad buttons and axes. The
  editor's Input panel edits them.

## 2. Live editing (person and AI together) [13]
| Change | What happens |
|---|---|
| Inspector / console / live API edit | applied to the running scene at once (reflection); undo = scene snapshots |
| `shaders/*.glsl` saved | recompiled next frame; on error the old program keeps running, errors in the Render panel |
| `data/materials.json` saved | reloaded, re-uploaded |
| `game/*.cpp` rebuilt (F7, `game.build`, or ninja) | module copied, swapped: game components saved through reflection, module unloaded (its commands, behaviours, HUD, component types dropped), new one loaded, components re-created. Scene, play state, physics untouched |
| `engine/*` rebuilt | each open editor writes `session.json` (edit-mode scene, camera, selection), exits cleanly and `execv`s the new build with `--resume` (~1-2 s) |
- Live API: HTTP on 127.0.0.1 only (7878; the next free port if taken). Requests queue to the main thread and run
  between frames through the same command registry as the console. Answers can wait frames (`_deferFrames`:
  screenshots, `wait`, injected input). Agent commands are logged at level `Agent` and shown in the editor.
- Play (F5) runs behaviours + physics inside the viewport and restores the scene on Stop (in-place load: terrain
  keeps its chunks, only changed edits rebuild). Run in window (F6) is a separate process.

## 3. Coordinates and scale [10]
- Galaxy: stars in 10-light-year cells addressed by 64-bit ids (3 x 20-bit cell + 4-bit index); any star regenerates
  from its id. Star system: doubles in metres, origin at the star. Planet frame: origin at the planet centre, rotating
  with it; terrain, physics and the player live there. GPU: camera-relative floats.
- Reversed-Z, infinite far plane, 32-bit float depth: centimetres to astronomical distances in one depth buffer.
- Scale (`SpaceScale`): real mechanics, play-sized numbers. 1 AU = 600 km; a 1 AU orbit round a 1 solar-mass star
  takes 4 h; rocky planets 0.9-3.5 km radius; surface gravity ~9.81 m/s2 (mu = g r^2, so planets are very dense);
  days 20-90 min; a star's radius keeps its real ratio to the AU (the sun looks the right size in the sky).
  These are the dials toward realism.

## 4. Orbits [10]
- Planets and moons are on rails: Kepler elements (a, e, i, node, periapsis, M0) solved per frame from the sim clock
  (Newton on Kepler's equation). Exact at any time; time warp is free. Spin = period + axial tilt (moons tidally locked).
- Next: ships integrate gravity numerically when thrusting (patched conics + sphere of influence, `sphereOfInfluence()`),
  switch to rails when coasting.

## 5. Terrain: smooth voxel planets [2][3][8]
- **Field**: one signed distance (`d < 0` solid, metres) + one material per sample. Generator (`PlanetGen`): continents
  (FBm), ridged mountains masked inland, hills, all on the sphere's direction; a 3D warp of the lookup point gives
  cliffs, overhangs and arches; spaghetti caves where two noise sheets cross; ore veins; materials by depth, altitude,
  sea level, snow line. Fine detail noise only near the surface.
- **Fast fill**: the smooth part is evaluated on a lattice every 4 samples and interpolated; the lattice stores only the
  terrain's *offset from the sphere* and each sample adds its exact sphere distance back (interpolating |p| itself
  made facets and terraces at coarse LOD). Caves are carved only where a tunnel really is, and skipped at levels with
  voxels over 1.5 m (an un-carved cave estimate flattens the field and coarse meshes turn to stairs).
- **Octree LOD**: root covers the planet; each node is a 32^3-cell chunk; level L voxel = 0.25 m * 2^L. A node splits
  when the camera is closer than `lodDistance` (4) node sizes. Each node first estimates the ground under it (height
  function + margin): clearly-air and clearly-rock nodes are never generated (underground nodes only near the viewer, for
  caves). A parent stays drawn until all its children are ready (no holes during refinement or merging).
- **Meshing**: naive surface nets (vertex = mean of edge crossings; normals = trilinear central-difference gradient, so
  same-size neighbours match exactly). Quads are owned by edges starting inside the chunk. **Skirts** hang off the open
  border straight toward the planet centre (3 voxels), drawn double-sided in a second draw and shaded as the ground
  they hang from (a peeking skirt looks like the land, not a dark wall). Transvoxel stays the upgrade path [8].
- **Materials in the shader**: a geometry stage hands each pixel the triangle's 3 materials + barycentrics; soil, rock,
  sand, snow blend smoothly; ores use sharpened weights (hard edges: a vein never bleeds into the land round it).
  Grass/soil/rock follow slope; planet palettes tint soil/rock/sand/snow.
- **Edits**: `SdfEdit` (dig, add, flatten, paint, smooth-ish; sphere/cube/cylinder; smooth min/max) kept as an ordered,
  copy-on-write log shared with worker jobs; applied during generation at every LOD; touched chunks rebuild, the finest
  first. Saves are seed + edits; network sync will send edits. (Notch's JordGlob also saves seed + deltas [1].)
- **Threads**: chunk generation + meshing (+ Jolt mesh shapes for LOD0) on the job pool; results uploaded on the main
  thread within a 6 ms budget.

## 5b. Terrain shapes and styles
- **Shape Sphere** (a planet, origin at its centre) or **Plane** (an endless flat world, y up). On a plane, the
  octree roots are a ring of 2 km+ tiles laid round the viewer: endless in x and z, and keys cover about ±2000 km at
  LOD0 (floating origin later).
- Gravity: a planet's Body pulls toward its centre. Otherwise the `World` component's gravity applies.
- Flat skies and seas reuse the planet code. The sea is a plane at sea level. The sky uses a virtual Earth-sized
  planet under the terrain: the atmosphere code is float-safe there because it runs relative to the camera. This
  gives sunsets, night and haze. A `DayCycle` walks a sun across the sky.
- **Style Smooth** (surface nets) or **Blocks** (cubes of the cell size, per-corner AO, grass tops and soil sides).
  The generator, edits, LOD and colliders are shared, so a block world is a setting, not a separate engine (for
  Minecraft-likes and Ace of Spades-likes).

## 6. Building [4][5][6][7]
- `Grid` entities hold a sparse `VoxelGrid` (16^3 chunks of material ids) with any voxel size 2.5 cm .. 2 m, meshed as
  greedy cubes or smooth (surface nets over voxel centres). Static grids collide as meshes; dynamic grids are compounds
  of greedy boxes (they fall and tumble). Grids are children of a planet (or of nothing, in space).
- Planned: chiselled cells (Vintage Story-style sub-voxels) for very fine detail without huge grids; shapes (slopes).

## 7. Physics [14]
- Jolt, double precision, one world = the active frame (the player's planet). Gravity is ours: radial, inverse square,
  applied per body in a step listener. Characters are `CharacterVirtual` capsules whose up follows gravity
  (walk all round a planet), with an inner body so props collide with players.
- Terrain colliders: LOD0 chunk meshes (exactly what is drawn) within 14 m of each character/awake body, built on worker
  threads, swapped with `SetShape` when edited (nearby bodies woken).
- Planned: per-planet worlds or frame switching when leaving a planet; buoyancy (`ApplyBuoyancyImpulse`) for water.

## 8. Rendering
- GL 4.5 DSA. Per view: HDR target -> geometry -> post pass (stars + galaxy band, sun, gas giants, analytic oceans with
  waves/fresnel/shore foam, single-scattering atmospheres from the ground and from space, ACES, dither) -> RGBA8.
- Views are offscreen: the editor shows one in a panel; the game blits one per local player (split-screen layout:
  side by side if wide, else stacked; quads for 3-4).
- Next: shadows (cascaded), clouds (port DokuQuest's volumetric clouds), bloom/auto-exposure (port DokuQuest post),
  texture arrays for materials, multi-draw indirect for chunks.

## 9. Scene, components, reflection
- Entities: id, name, parent, local double transform, components. Component fields described once (`KFIELD`), so the
  inspector, JSON save/load, undo snapshots, play/stop restore and `ent.get/ent.set` need no per-component code.
- `Scene::load` updates in place (same ids keep their component objects; `onEdited` only when a field changed), which
  makes undo and Stop cheap.
- Built-in components: Body, Terrain, Atmosphere, Star, Grid, RigidBody, Script, SpawnPoint. Behaviours (game code)
  attach through `Script` by name, with JSON props.

## 9b. Rendering v2 (merged 2026-12-09)
- Models: glTF 2.0 via cgltf (meshes, metallic-roughness materials, alpha modes, skins, animations), textures with
  mipmaps and anisotropy, async parse on jobs and upload on the main thread, hot reload in place.
- PBR forward+: GGX, normal/occlusion/emissive maps; point/spot lights culled into a 16x9x24 cluster grid by a compute
  shader (hundreds of lights). The terrain shader receives the same lights and shadows.
- Shadows: 4 cascaded sun maps, texel-snapped in the frame of the planet or flat land under the camera (no shimmer as
  it turns); spot-light shadow maps (up to 8). Models, grids, props and terrain all cast.
- Post: bloom chain, GPU histogram eye adaptation, ACES, FXAA. Instanced draws per (model, node) with per-instance
  culling (10k skinned foxes: 7 ms per frame). GPU skinning with cross-fades.

## 9c. Audio (merged 2026-12-09)
- miniaudio device; the game thread sends commands over a lock-free queue and the callback only mixes. 128 voices,
  6 buses, reverb send, ducking, limiter. Files decode on jobs into a cache; music and files over 8 MB stream.
- 3D: listener = the active camera; distance falloff, panning, air absorption, doppler. Sounds placed on a planet stay
  in the planet's frame.
- The owner's synth (DokuQuest DSP kit, 714 recipe sounds, 17 ambience beds) and composer (41 instruments, 78 styles,
  moods with crossfading decks). Components: AudioSource, AmbienceBed, MusicZone, AudioListener. The editor is quiet
  unless preview is on.

## 9d. Physics features (merged 2026-12-09)
- Vehicles on Jolt's VehicleConstraint (wheeled 1-8 axles, motorcycle, tracked) with per-vehicle gravity override, so
  they drive round planets; cylinder-cast wheels.
- Joints (fixed, point, hinge, slider, distance, cone; limits, springs, motors, break force).
- Layers (Static, Dynamic, Character, Vehicle, Trigger, Debris) with a mask table. Sensors. Contact events (Begin, End,
  Hit, TriggerEnter/Exit, JointBreak) delivered on the main thread to `Behaviour::contact`. Queries (multi-ray, sphere
  and box casts, overlaps).
- Buoyancy on planet oceans and flat seas, by each body's density.

## 9e. Networking (merged 2026-12-09)
- ENet with 3 channels: world (reliable), events (reliable), move (unreliable sequenced). Binary messages (varints).
  The scene goes as compressed msgpack on join.
- Server-authoritative replication:
  - 30 Hz transform snapshots, delta against the client's last ack, filtered by interest radius.
  - 10 Hz reflected field patches; spawn/destroy messages.
  - Terrain and voxel edits are ordered by the server.
  - Remote entities interpolate with the DokuQuest algorithm.
- Movement is client-authoritative for now, with a server speed check. Prediction and lag compensation come with the
  shooter.
- Dedicated server `--server`: no window or GL, fixed tick, stdin console. The path to MMO scale is in
  RESEARCH.md §22 and the net report in LOG.md.

## 9f. Navigation (merged 2026-12-09)
- Recast/Detour 1.6 (+DetourCrowd). Tiles are built on jobs from the terrain's LOD0 surface (meshed on demand and
  cached, independent of what the renderer has loaded), static Grids and static/kinematic bodies.
- Tiles exist only where needed: round agents, along their way to targets, and in pinned areas. Unused tiles are
  dropped after 10 s; edits rebuild only the tiles they touch. Water deeper than wading depth is not walkable.
- Frames: a flat world is one region re-anchored every few km; a planet uses 300 m tangent regions whose "up" is the
  radial at their centre, and agents leaving a region are handed to one ahead of them.
- NavAgent (Idle, MoveTo, Follow, Wander, Patrol) steered by the crowd; agents are kinematic children of the terrain.
  C++ API in `nav.h` (navFindPath, navRaycast, navRandomPoint...), events Arrived/PatrolPoint/Unreachable.
- Limits: long trips across a planet can fail (no paths across regions); one agent size per world; no jump/ladder
  links; agents don't push or get pushed by physics bodies.

## 9g. Save games (2026-12-09)
- A save is the running game: `Scene::save()` of the play scene (terrain edit logs, grids, every component, script
  props), plus runtime state the scene file doesn't hold: dynamic body and vehicle velocities, which entity each local
  player drives, play time, and `saves::addHook` sections from game code and engine systems.
- File: `save.ksav` = "KSAV", version, size, deflated msgpack. Written on a job: temp file, then rename, keeping the
  previous file as `.bak` (the loader falls back to it). `meta.json` for fast listing; `thumb.png` is player 1's view
  shrunk to 320 px.
- Loading (`Engine::loadPlayState`) starts Play if needed, so Stop still returns to the edited scene. It resets the
  physics world (`resetPlayWorld`, shared with Stop), replaces the scene, reassigns local players
  (`assignPlayers`) and restores velocities once the bodies exist. Not while other players are connected.
- project.json `"saves"`: `autosaveMinutes` (5), `autosaveSlots` (3, rotating `autosave-N`), `autosaveInEditor`,
  `quickKeys` (actions `quick_save` F5 / `quick_load` F9).

## 9h. Scripting (merged 2026-12-09)
- Luau 0.749 (MIT, Common/Ast/Bytecode/Compiler/VM), built with double-precision vectors. Chosen over Lua 5.4 + sol2
  for its sandbox, interrupt-based budgets, speed and types. Bindings are generic through reflection, so new
  components are reachable from scripts with no new code.
- Each script returns a table of callbacks (start, update, lateUpdate, contact, stop, reload, custom messages).
  `self.props` lives in `Script::props`, so it is saved, survives hot reload and Stop/Play, and is replicated.
- Safety:
  - read-only globals, per-script environments, no io, a limited os;
  - files only inside the project;
  - a budget per call (2M steps or 250 ms; a runaway script is switched off until it is edited);
  - a 1 GB memory cap.
- Cost: about 0.4-0.7 µs per scripted entity per frame (1000 entities: 0.4-0.6 ms).

## 9i. Game UI (merged 2026-12-09)
- RmlUi 6.3 (HTML/CSS-like documents, flexbox, data models, spatial navigation) with FreeType. One RmlUi context per
  surface: each local player's view, and each world-space panel (rendered to a texture on a quad, clickable with the
  crosshair or mouse).
- Engine hooks it added:
  - `addInputHook`: the UI takes input before the editor, the game or behaviours;
  - `addViewHook`: draws into a view after rendering.
- Two marked patches to RmlUi: the GL3 renderer draws into the bound framebuffer, and the box-shadow cache is kept per
  renderer.
- Localisation from `data/lang/<code>.json` and the project's own, switched live. Screen UI scales with view height.

## 9j. 2D (merged 2026-12-09)
- Sprites and tilemaps are drawn in a 2D pass after post-processing, depth-tested against the 3D image, so 2D and 3D
  layer both ways. Sprites are sorted and batched; each 32x32 tilemap chunk is one draw.
- 2D lights with normal maps (maths from Godot canvas.glsl, MIT). Glowing tiles are lights.
- Box2D v3.2 at 60 Hz, interpolated. Solid tiles become merged boxes per chunk, rebuilt when edited. Contact events
  reach `Behaviour::contact` like the 3D ones.
- 100k tiles + 10k animated sprites: 2D CPU 2-3 ms, 2D GPU ~0.05 ms.

## 9k. Input and players (2026-12-09)
- Player 1 has the keyboard, the mouse and the first unclaimed gamepad touched. Split-screen players 2-4 claim their
  pads by pressing Start.
- `Actions::value/pressed(action, in, pad, kbm)`: gameplay passes `kbm = gameInput`, so typing in the editor doesn't
  move the player, but a gamepad still plays (in editor Play too, without capturing the mouse).
- Stick and trigger bindings have last-frame values, so they count as "pressed" once.

## 9l. World building (merged 2026-12-09)
- Scatter: layers per terrain. Placement is deterministic per tile on jobs, using godot_voxel's filter maths;
  nothing grows where the terrain was edited.
- Static per-tile instance buffers, per-view batches with frustum culling and distance thinning, wind in the vertex
  shader. Small things skip shadow cascades where they'd be under a few texels.
- Splines (centripetal Catmull-Rom, Bezier, linear) extrude road/river/rail/wall profiles and repeat posts, fences
  and poles. They shape the terrain live through TerrainShapers (inside the generator, never logged) or bake into
  SdfEdits.
- RoadGenerator: an endless road built ahead of the player (3,000 km of centre line in 216 ms).
- Floating origin for flat worlds: Jolt positions are offset by a rebasing origin; plane node keys reach about
  ±33,000 km.
- Terrain LOD is requested ~2.5 s ahead of fast viewers. Heightmaps (16-bit PNG/RAW) blend into flat terrain.

## 9m. Animation v2 (merged 2026-12-09)
- Graph assets (JSON, hot reload):
  - parameters, which can fill themselves from the entity's motion, so NavAgents animate with no code;
  - layers with bone masks (override or additive);
  - states with a clip or a 1D/2D blend space; clips in a space share one phase;
  - transitions with conditions, exit time, cross-fade, interruption and Any-State;
  - events (C++, Luau) and root motion (Apply or Velocity).
- IK after physics: two-bone (from Esoterica, MIT), FootIK with physics rays or the terrain, LookAt, IKTarget.
- Ragdolls: Jolt Ragdoll built from the skin, with capsules fitted to the skinned vertices and joint limits taken from
  the clips' range of motion. They start from the pose on screen and blend back.
- ~5 µs per character (graph); 1000 foxes ≈ 2 ms per frame in parallel; FootIK +15–40 µs.

## 9n. Editor v2 (merged 2026-12-09)
- Split into `editor_*.cpp`.
- Selection and transforms: multi-select and multi-edit, clipboard as JSON (prefab-aware), move/rotate/scale gizmos
  with snapping and surface snap.
- Scenes and assets: scene tabs with save prompts and autosave backups, offscreen-rendered thumbnails, per-instance
  material overrides.
- Tools: a CPU/GPU profiler (`KPROFILE`, Chrome trace export), a command palette, toasts, camera bookmarks, and a
  Project Settings panel.
- Layout: panels dock (never float over the viewport), grouped by category in View.
- For agents: `batch` (one undo step, atomic or dry), `selection`, `ent.find`, `editor.state`, and `window.*` for real
  input events.

## 9o. Netcode v2 and the connection kit (merged 2026-12-09)
- Movement:
  - a fixed command tick (60 Hz) with redundant commands;
  - server-authoritative movement by default, with client prediction and replay (NetMover per behaviour; the built-in
    Character has one).
- Delivery:
  - Torque-style scoping (distance with hysteresis, owner, always-relevant, ownerOnly);
  - one per-client byte budget shared by spawns, patches and transforms, sent by priority (2000 entities: 16-256 KB/s
    per client, server tick ~1.4 ms);
  - lag compensation from ~1.2 s of history.
- Calls: RPCs keyed by name (server-only by default), and entity events through `Behaviour::netEvent`.
- DokuQuest connection kit:
  - UPnP on by default: TCP+UDP forwards, IPv6 pinholes, renewal and removal, CGNAT advice;
  - a TCP relay fallback that is raced against UDP;
  - patient joins (15/25/300 s) and plain failure messages;
  - hairpin, MTU 1200, port fallback, VPN advice;
  - firewalld/netsh help;
  - password, MOTD and max players.
- Identity:
  - a per-install key; player records by name, tied to it;
  - a 60 s reconnect grace with session takeover.
- Security:
  - clients patch and destroy only what they own;
  - whitelisted client spawns with caps;
  - voxel edits checked for reach and rate;
  - a 1 MB inflate cap, chat and flood limits, numbered patches.
- The world downloads in 32 KB pieces with progress; replicated entities arrive by scope, nearest first.
- Checked line by line against the owner's known-good DokuQuest v1.0.0-alpha.42 (`docs/audit/D2_net_vs_alpha42.md`;
  its portmap, TCP relay and LAN code are byte-identical to what was ported). Fixed after that review:
  - Reconnect: a real drop (ENet code 0) now keeps the player 60 s; a goodbye is never 0 (`BYE_NORMAL` = 4004).
  - Version and full-server refusals say why.
  - An unknown host name fails at once.
  - TCP races UDP from the start, as alpha.42 does, and the TCP attempt gets its own 15 s.
  - "Unreliable" channels really are unreliable, and fragment at 1172 B.
  - Stopping hosting never waits for the router (only exit does).
  - Joins, leaves, drops and refusals go to the connection log; the connection log has a mutex.
  - The joiner gets a VPN hint.
  - The firewall commands also open the LAN discovery port.
  - Windows firewall button, run on a worker.
  - "Find my internet address" (api.ipify.org, only on click).
  - A client's goodbye no longer drops its queued data.
- Test runs set KOSMOS_NO_UPNP so they never touch the real router (one early test did forward a port on the
  owner's router; it was removed, and a later read-only check of the router showed no forwards left).

## 9p. VFX (merged 2026-12-09)
- Particles: 1M GPU particles in compute; dead/alive lists and indirect dispatches (scheme from Wicked, MIT).
  - Sorting: a per-view 4096-bucket distance sort, then one draw.
  - Simulation: depth-buffer collisions, curl noise, planet or World gravity, planet-frame particles.
  - Authoring: curves baked into a texture, 11 presets, 16 procedural textures.
- Weather zones (rain, snow, storm, dust) round the camera:
  - a roof map keeps rain out from under roofs;
  - wet ground and snow cover are screen-space; lightning; shared wind (`vfxWindAt`).
- Clouds (DokuQuest port):
  - a spherical shell on planets, a layer on the flat world's virtual planet;
  - half-resolution march with temporal reprojection in the planet frame;
  - atmosphere haze applied by distance; cloud shadows.
- Decals (entity or a 2048 ring for gameplay) and trails.
- Costs: 1M particles 1.3 ms GPU; clouds 0.1-0.5 ms.

## 9q. Voxels v2 (merged 2026-12-09)
- Storage:
  - 16³ chunks, either uniform, packed (1/2/4-bit palette indices) or dense while being edited; repacked 2 s after the
    last edit;
  - KVX1 binary (local palettes + deflate) as `vbin` in scenes, saves and the network; the old `voxels` JSON still
    loads.
- Meshing and physics:
  - 32³ mesh chunks re-meshed on jobs only where dirty, drawn from one buffer with a merged multi-draw;
  - physics as a compound of per-chunk box/triangle parts swapped in on a job.
- Destruction:
  - deterministic connectivity searches from the removed voxels' neighbours toward anchors (Base, Terrain or None);
  - pieces become dynamic Grids; tiny ones become debris;
  - clients cut the same pieces from the spawn message.
- Micro-voxels: ray-marched bricks (8³ bricks, a region map, a 4-level DDA). They write reversed-Z depth, are lit
  like terrain, and have a shadow variant. Auto mode applies at ≤5 cm voxels and ≥2M voxels.
- Sharp style:
  - terrain: dual contouring with a QEF (from BinaryMeshFitting, MIT);
  - grids: a face-normal mesher;
  - crease triangles are flat-shaded.
- 20×20×5 m at 2.5 cm (25M voxels): 7.9 MB RAM, 75 KB on disk; an edit shows the next frame.
- Grid physics bodies exist only for grids that are direct children of the active frame.

## 9r. Gameplay kits (merged 2026-12-09)
- Everything the kits do is an event (`kit::send`) delivered to C++ (`kit::on`, `onBehaviour`), to the entity's Luau
  script as a method, and to Luau listeners.
- Interaction: the best target per local player by look or proximity, a prompt document that shows the bound
  key or pad button, press or hold.
- Health: a damage pipeline (invulnerability → hooks → attacker → resistances → armour → hit zone → knockback)
  from DokuQuest `combat.cpp`; `explode`, `hitscan`, floating numbers. Death with a Ragdoll present goes limp (the
  anim kit join); a revive blends back.
- Items from JSON (hot reload); Inventory/Equipment/pickups/containers; recipes, including shaped patterns and timed
  crafts. Ported from DokuQuest itemstack/inventory/inv_ops/crafting; bound to the game UI.
- Stats with sourced modifiers; status effects as data (no hunger); seeded dice (`4d6kh3`, `1d20adv`).
- Water volumes: buoyancy and drag for bodies; characters float and dive (the controller hook comes with "feel").
- AI: Perception (sight cone with line of sight, hearing, memory, factions) and Brains on BehaviorTree.CPP 4.11.1.
  - Game-time Delay/Sleep (patched), a shared tick budget.
  - Kosmos nodes (MoveTo through NavAgent, Attack, Flee, PlayAnim / SetAnimParam for anim graphs, Say...).
  - Luau nodes.
- Multiplayer: changes run on the entity's owner, and other machines ask through the `kits.op` RPC. A client is
  still authoritative over its own player's health and inventory (to tighten later).

## 9s. Player layer: options, controllers, game shell (merged 2026-12-09)
- Input v2 (platform.*), keeping the Actions API:
  - per-action dead zones (Godot's rule), curves and modes (toggle, double-tap, long-press); action sets;
  - `Actions::look()` with sensitivity, invert and curve;
  - pads: positional face buttons with Xbox/PlayStation/Nintendo labels, a drift guard, calibration, the
    SDL_GameControllerDB mappings plus the wizard's; pads drive nothing until touched; slots stay through
    unplugging.
- A settings schema (engine + per project) drives the Options screen: pages, search, live apply and reset, and
  press-to-bind (keyboard/mouse and pad separately) with clash warnings. Values are kept in `settings.json`;
  rebinding is per project.
- Controller everywhere:
  - one pad feeder for ImGui menus;
  - an on-screen keyboard for RmlUi and ImGui text;
  - glyph prompts drawn by code;
  - a pause menu per split-screen player, and players 2-4 can leave.
- Game shell (RmlUi, overridable per project): title (Continue, New, Load with thumbnails, Multiplayer, Options,
  Credits from VERSIONS/NOTICES), pause, multiplayer (host, join, LAN, progress). `--release` starts at the title.
- Accessibility: colour-blind filters (a view hook), text size, captions, toggle instead of hold.

## 9t. Lighting v3 (merged 2026-12-09)
- Sky light:
  - the sky (atmosphere, sunlit ground below the horizon, stars, planets) is captured into a 128² cube when the sun
    or camera moves;
  - a GGX-prefiltered mip chain gives reflections and SH9 gives diffuse light (Filament);
  - used by models, terrain, foliage, grids (meshed and ray-marched), particles, clouds and the sea.
  Opaque shaders also write their sky-light share to an extra target, so AO darkens only sky light.
- Atmosphere: Hillaire LUT atmosphere (Wicked port) for the planet round the camera and the flat world's virtual
  planet. The aerial-perspective volume hazes terrain, sea, particles and clouds; far planets stay analytic with the
  same density model.
- Image quality:
  - TAA (16-sample jitter; motion vectors from previous instance/joint matrices, foliage wind and the planet frame)
    + RCAS sharpening;
  - FSR1 upscaling with an optional GPU-time-driven dynamic resolution;
  - FXAA when TAA is off.
- GTAO at half resolution (Filament) + contact shadows.
- Space: the 3,000 brightest real Galaxy stars within 160 ly as points, a nebula/galaxy backdrop baked one face per
  frame, and painted planet globes that cross-fade to terrain at 40-80 px (DokuQuest).
- Look:
  - AgX by default (ACES as an option);
  - a `Look` component with a 32³ grade LUT and height fog that fades into the sky;
  - sun rays, lens flare, vignette;
  - Low/Medium/High/Ultra presets picked by a GPU benchmark on first run;
  - exposure metering counts the sky.
- ~3 ms GPU for a full flat-world frame with foliage, clouds, grids and models (High).
- Possible seam where the aerial-perspective volume hands over to per-pixel marching on dense-atmosphere planets:
  seen once, not reproduced.

## 9u. Feel: motion, cameras, surfaces, vehicles (merged 2026-12-09)
- Drawn poses are interpolated between physics steps: camera jerk at 144 Hz went from 9.05 to 0.077 m/s RMS.
- DokuQuest movement on Jolt's capsule:
  - acceleration, coyote 0.13 s, jump buffer 0.14 s, jump by height, early release;
  - crouch/crawl with shape swap and ceiling checks, edge guard;
  - ladders, swimming via `kit::waterAt`, platform carry;
  - Stats speed and jump, a landed event for fall damage.
  It runs only in fixed steps from the command, so the netcode replays it exactly (0 replays at 150 ms).
- CameraRig: first person, shoulder, orbit with a sphere-cast arm (Godot), chase with lag and speed curves, cockpit.
  Shake, FOV kick, bob and landing dip are player settings.
- Physics surfaces per voxel material (friction, restitution, tyre grip, foot traction, speed, sound tag) on terrain
  triangles; feel events (footsteps, landings, impacts, skids).
- Vehicles:
  - wheel casts ignore characters and debris; flip upright; trailer hitch;
  - hovercraft (Torque3D) and a VTOL flyer;
  - network driving: the server owns the car, the client predicts and blends (mm-level errors at 150 ms).
- Gravity falls linearly to zero inside planets; Coriolis applies to bodies over 40 m/s.

## 9v. Terrain rendering v3 (merged 2026-12-09)
- Visible chunks are collected once per view (shared by the shadow cascades), with horizon culling against the
  planet's core and near-to-far sorting.
- Arena: 64 MB pages with free lists; 16-byte packed vertices and 16-bit indices, packed on workers. One
  multi-draw-indirect per planet and page, with per-chunk data in an SSBO. Draw calls per view went from ~1,500 to 2-6.
- No geometry shader. A TERRAIN variant of voxel.glsl blends up to 8 materials:
  - textured triplanar layers (GPU-painted or `data/textures/terrain/`), with anti-tiling, dual scaling, macro
    variation and height blends;
  - or the procedural look, now from a 3D noise texture.
- LOD cross-fades: per-node presence plus per-octant values, with the coarsest node always present.
- Shadow caching: cascade boxes tied to the planet frame, terrain depth kept until it must change, staggered
  updates; a 12-tap Vogel + IGN filter.
- Upload budget shared by all planets (3 ms per frame); per-frame whole-octree loops removed.
- Flying at 300 m/s, frames over 16.7 ms: flat world 76% → 1.4%; planet 91% → 15-33% (LOD selection spikes left).

## 9w. Editor ease of use (merged 2026-12-09)
- Crash safety:
  - a fatal signal or uncaught exception writes `<user>/crash/` (what ran, backtrace, last log), saves the session
    and restarts the editor (no loop within 30 s), which offers Restore;
  - behaviours, game-module calls, HUDs and hooks are guarded, so a throwing behaviour is switched off for that
    entity until the next Play.
- Problems panel: build errors, shaders, Luau, JSON, missing assets, unknown components. Clicking opens the Code
  panel at the line.
- Undo: per-entity before/after JSON steps tagged human or agent (live API commands and batches are agent steps).
  Ctrl+Z undoes your own last step, with a per-field 3-way merge that keeps others' later edits. History panel,
  `/events` long-poll feed.
- Inspector:
  - behaviour props are declared (`PropSpec`; Luau `propInfo`);
  - Asset, Entity, List, Colour, Curve and Enum widgets with pickers and drops;
  - reset to default, search, "?" to the reference.
- Content:
  - Create menu: 43 items from `data/create` (incl. the kit items), also on right-click in the viewport;
  - six genre templates with self-ticking checklists;
  - TerrainTool/BuildTool are built-in behaviours; kit items and recipes are engine defaults.
- Help viewer for `docs/manual/*.md`, and a live reference built from components, fields, behaviours, commands,
  actions and the Luau API.
- Import by drag-and-drop or File > Import (a .gltf brings its .bin and textures), with name-clash prompts.
- Agents: `tools/kosmos-mcp` (an MCP server: 389 tools from `help`, screenshots, resources) and `test.run`
  playtests (DokuQuest test_script).

## 9x. Water (merged 2026-12-10)
- Horizon haze seam fixed: a camera below the planet's reference radius (valleys, basins) used to stop haze rays at
  the ground sphere. Haze toward geometry is now marched from the true camera position.
- Ocean:
  - three FFT cascades (233/60/15 m, one wind-driven spectrum from `env::windMeanAt`; GodotOceanWaves, MIT) with
    choppy crests and foam, 0.07 ms;
  - camera-centred rings bent onto planets, handing over to the analytic sea in post.glsl with the same material;
  - reflections (sky cubemap + SSR), refraction with absorption, glints, subsurface glow, shoreline foam, caustics,
    TAA motion vectors.
- Physics follows the waves: the CPU runs the two big cascades (9 mm RMS from the GPU); `waterSurfaceAt`, buoyancy
  and `kit::waterAt` use them.
- Pools (WaterVolume tops) and spline rivers (flow along the spline, `Spline.flowSpeed`). Underwater fog, caustics,
  Snell's window. Rain rings from `env::weatherAt`.
- `waterField*` draws any heightfield with the water material (for the envsim shallow-water simulation).
- ~0.24 ms GPU per view.

## 9y. Procedural life (merged 2026-12-10)
- Flora: species `form:seed` in 12 forms (tree, conifer, palm, bush, cactus, succulent, alien, grass, flower, fern,
  mushroom, crystal).
  - Trees are grown as in DokuQuest's tree_grow. Near and far LODs carry wind weights; a glow material brightens at
    night.
  - A planet climate (warmth, wetness, alienness, life) comes from terrain, atmosphere and gravity; local biomes from
    latitude, altitude and a seeded moisture field. The palette picks forms and species niches.
  - Drawn through Scatter's instanced path (kind Flora).
- Creatures: model paths `life:creature/<seed>/<plan>` built by code through an asset-provider hook, so they're
  ordinary models to MeshRenderer, Animator, FootIK, prefabs, saves and the network.
  - Six body plans; a generated skeleton and skinned lofted body with patterns.
  - A gait generator bakes walk/run (1 m/s per playback speed) and other clips; a shared anim graph fills speed and
    turn from motion.
  - A pose hook (after the graph, before IK) adds springs, lean and look.
- Behaviour: five temperament trees (passive, skittish, herd, territorial, predator) on Perception, Brain, Health
  and NavAgent with new nodes.
  - Herds keep formation; flyers circle; swimmers stay in water.
  - Rest at night or in storms; activity follows temperature.
- Fauna: deterministic spawn cells (world seed + cell + biome + medium) filled round players, server only. Only
  kills and tames persist.
- 100 creatures: ~2 ms CPU per frame across systems, 0.95 ms GPU.

## 9z. Audio v2 (merged 2026-12-10)
- Acoustics: 16 rays round the listener (4 per frame) estimate outdoors, forest, room, hall, cave or vehicle.
  - Early reflection taps per wall feed Godot's Freeverb.
  - ReverbZone components override; underwater low-passes by depth.
- Occlusion: listener→source rays on a shared budget, wall thickness from a return ray (up to −15 dB, cutoff down to
  700 Hz), and side probes for doorways.
- Effects ported from Godot (MIT), chained per bus or per sound: reverb, EQ, filters, compressor, limiter, delay,
  chorus, phaser, distortion. The pitch shift is our own.
- Interactive music:
  - beat/bar/end-synced changes; intensity layers (drive, combat) in every composed piece; stingers in key;
  - AdaptiveMusic picks exploration music by place and switches to combat from Perception targets.
- Synthesised: engines (firing pulses and resonances), tyres by surface, wind, rain (open or on a roof), thrusters;
  footsteps per surface with no repeats; ambience by ground, time and weather; thunder after lightning at 343 m/s;
  creature calls, birdsong, babble.
- `audio::say/line` show captions and duck music. 64 voices + effects ≈ 4-5% of one core.

## 9aa. Persistence and streaming (merged 2026-12-10)
- Edit log:
  - each edit is a 32-byte quantised record (1/1024 m centres, f16 radius), bit-identical for saves and peers;
  - copy-on-write segments of 256 and a 64-shard spatial index, so density/material/fill/raycasts see only nearby
    edits (50k edits: aim ray 950 → 17 µs).
- Baking: edits older than 8 s, once at least 128 are ready, are baked on jobs into per-chunk 8-bit SDF + material at
  every LOD. A chunk applies only live edits newer than its bake.
- Scene format `kosmos.scene/2`:
  - entity GUIDs (64-bit, stable; old scenes get derived ones);
  - per-component versions and migrations;
  - Terrain `genVersion` (old worlds keep their generator; `terrain.upgrade` re-pins after baking every edit).
- WorldStore, a folder:
  - `world.json`, `scene.kscn`, `players/`, per-terrain region files of baked chunks + an append-only journal,
    `grids/<guid>.kvx`, entity cells `cells/<frame>/c.X.Y.Z.kcel` for `Streamed` entities;
  - writes on an IO thread (temp, fsync, rename); the main thread captures in ≤1.5 ms slices;
  - regions load lazily; save slots are hard-link snapshots; dedicated servers use it (autosave, SIGTERM).
- StreamingManager:
  - sources: players, StreamAnchor, look-ahead;
  - per-frame budgets: terrain upload (3 ms shared with terrain rendering), instantiation, capture;
  - readiness holds instead of loading screens (spawn, load, join, teleport); additive scene loads.
- Network join (protocol 3): the join scene lists baked chunk keys, clients request regions as needed, and edits go as
  records.
- 30-minute endurance: ≤0.94 ms CPU per frame for persistence; reload matched exactly.

## 9ab. The physical environment (merged 2026-12-10)
- One snapshot per frame (worlds, climate, weather systems, zones, sources, terrain maps): every `env::` query reads
  it, safe from any thread, ~3 µs each.
- Wind = prevailing (trade winds/westerlies by latitude, or `Climate.windHeading`) + weather systems + authored zones +
  height profile + terrain shelter/crest/valley maps (96² × 6 m round viewers) + gusts advected downwind + sources. A
  32×12×32 GPU texture round each view (`env_wind.glsl`) matches the CPU within ~3% (`env.gpucheck`).
- Users: foliage per instance, particles per particle, rain/snow streaks, clouds aloft, SpringBones, audio, physics
  grip; cloth, flight and water should call it too.
- Weather: a pure function of seed + weather clock (scene time + `Climate.timeOffset`), so every machine agrees with
  no networking. Seasons from axial tilt and orbit; fronts, lows, thunder cells, highs. Weather panel: forecast,
  time-lapse, skip.
- Ground cover: snow and wetness maps (192² × 0.5 m) round viewers, puddles, drifting, tracks, still water freezing;
  `Physics::groundGrip` → `env::gripAt` for tyres and feet.
- SpringBones: after animation and IK, fixed 60 Hz, chains by bone names, collisions, wind.
- Water that moves: spline rivers (`Spline.flowSpeed`), waterfalls with spray, a 128² shallow-water sim (pour, pools,
  fills pits, rain) drawn through `waterFieldSet`.

## 9ac. Soft bodies and vehicle damage (merged 2026-12-10)
- SoftBody component (Jolt soft bodies): cloth, flag, rope, rope bridge, jelly, rubber cube, glTF mesh; pinned
  vertices, attach to entities (optionally two-way), breaking beams, wind drag and lift per face from `env::`.
- Vehicle damage, two levels:
  - mesh dents (default): an impact pushes the body in by energy, zone stiffness and the other body's footprint
    (wall vs pole); panels behind buckle; dents saved (~6 KB) and sent to late joiners;
  - node-beam: a lattice (~180 nodes, ~1,450 beams) around the rigid chassis that bends and breaks (~0.1 ms/step).
- Parts: 28 slots (engine, gearbox, radiator, battery, tank, wheels, suspension, panels, lights, windows, seats) with
  effects (power, stalls, overheating, pulling, grip, lost wheels, dark lights) and fluids. Repair and swapping use
  the kits' hold-to-interact; the item in hand picks the job; torn-off panels become loose bodies.
- `"vehicleDamage": false` in project.json turns it off.

## 9ad. Flight, ships and seamless frames (merged 2026-12-10)
- Frames: a ship switches between a planet's rotating frame and inertial space frames (round the planet, round the
  star) at the atmosphere and sphere-of-influence edges, with hysteresis. Nearby movers switch with it; velocity is
  carried exactly (4e-15 m/s). `frames::switchTo`, `frames::onSwitch`.
- Ships: DokuQuest's six handlings as data (`data/flight/ships.json`); reticle/stick/keys; assist (hold velocity,
  level in air) or Newtonian; drag and lift from the atmosphere and `env::windAt`; gear as ground-probe springs; a
  pulse drive (~20 km/s; Jolt's 500 m/s cap lifted for ships); downwash wind source; audio v2 thrusters.
- Interiors: each walk-in ship (voxel grid hull) has its own physics world (`Physics::Impl::origin` per world) with
  gravity plates; walking in and out is continuous. Code that converts Jolt positions must use its world's
  `Impl::toD/toR`.
- Personal flight: jetpack (tank, refill), zero-G thrust and dampers, mag boots on hulls.
- Network: the pilot simulates the ship, others follow its replicated pose (client-authoritative); passengers stay
  in step.

## 10. Planned subsystems
- **Split-screen**: `LocalPlayer` per player (view, camera, input source), join with Start; per-view ImGui later.
- **Water**: the ocean stays an analytic sphere (infinite source, like JordGlob); a local height-field/cellular
  simulation near players for dug-out pools and rivers [9].
- **Creatures and flora**: part-tree recombination + palettes (ideas from DokuQuest), procedural gait/IK [12].
