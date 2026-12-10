# Kosmos work log (project memory)

Newest first. One entry per work session: what changed, what was measured, what is open. Agents: read the top entry
before starting, add yours when done.

## 2026-12-09 (night): engine, not game
Owner: the work is the ENGINE, not their game; the space project had started to look like a tech demo. From now on
game projects only hold small test scenes, and every feature is general engine capability.
- The car controller moved from the example project into the engine (`engine/vehicles.cpp`), so any project can
  drive vehicles with no code.
- New neutral test project `projects/sandbox` (flat world).
- `docs/ROADMAP.md` now opens with a capability matrix: engine features against every game type the owner plans.
- Navigation merged (ARCHITECTURE §9f). In Sandbox, 10 NPCs sent to one point all arrived. Update hooks now run
  before drawing, so debug lines drawn from hooks are visible.
- Seven agents started on the matrix gaps, each in its own worktree:
  - game UI (RmlUi)
  - scripting (Lua/Luau)
  - VFX: particles, weather, clouds, decals
  - animation v2: state machines, IK, ragdolls
  - world building: scatter, splines/roads, floating origin, heightmaps
  - 2D toolkit (Box2D)
  - editor productivity: multi-select, snapping, profiler, command palette

## 2026-12-11 (13): published on GitHub; assets organised
- Owner bought heyheythere's PSX bundle. The lead unpacked the 61 engine-neutral packs into
  `Project-Kosmos/source-packs/<theme>/` (index README + packs.json) and moved the 157 zips into
  `Project-Kosmos/downloads/`.
- The Unsorted free packs were copied in as `13-other-creators-different-style`, with licences noted.
- GI follow-up bugs fixed: deep caves mesh (octree shell depth), no haze underground, blur warm-up.
- Pre-publish audit:
  - commit identity is always "Kosmos dev"; no personal data, keys or bought assets;
  - sample model and font licences are present; the largest file is 9.6 MB.
- Published to https://github.com/FartGarfunkel/Kosmos (public, all rights reserved): a new README with screenshots,
  LICENSE, and CI on manual trigger. GitHub's initial commit was merged in, with no force push.

## 2026-12-11 (12): real-time GI and the asset-pack workflow merged
- MUST #32 real-time GI (polishB):
  - voxel cascades plus software-traced probes; High costs +0.5-1.1 ms;
  - caves go dark and colour bleeds (screenshots in ~/.cache/kosmos-polishB/gi_shots/).
- Group K (polishA), built for the owner's itch.io packs (heyheythere PSX + Stylized low-poly):
  - pack import, pixel-art filtering, LDR skies;
  - PS1/flat/toon looks;
  - `import.restyle`, so the low-poly kits match the PSX ones;
  - modular characters with a customiser.
  - Also a fix: `Scene::create` could reuse a live id (it deleted a joining player).
- After the merges, all passed: run_tests full (0 failures), 97 portable shader variants, both projects with GI + every
  retro look (0 GL errors).
- All 33 MUST items are done except #33 (Vulkan/Android/web/Mac: after Saturday's reset, by the owner's choice).

## 2026-12-11 (11): the last MUST batch merged (text/HTTPS, rendering)
- parity1b:
  - #19 text and language: plurals/select, CSV/PO, HarfBuzz + SheenBidi shaping in RmlUi, bundled Japanese/Arabic
    fallback fonts, IME, rtl;
  - #26 HTTPS (Mbed TLS, system CAs).
- polishB:
  - #7 LODs, Hi-Z occlusion culling and impostors (4,000 lanterns: 3,211 → 726 drawn);
  - #8 render targets and mirrors; #10 point/spot shadow atlas; #12 BC7/BC5/BC4 (91 → 23 MB);
  - #14 probes + HDRI; #20 DoF + motion blur;
  - plus the three render bugs.
- Lead: the ui_test baseline now expects the language row to start with Arabic. One options run had a typing blip
  under load; its rerun was clean.
- After the merges:
  - run_tests full passes with 0 failures;
  - 88 shader variants portable (relaxed rules), 40/40 shaders compile;
  - kosmos and sandbox2d Play with 0 problems and 0 GL errors.
- MUST status: every item of group I is done except #32 real-time GI (XL, not started) and #33 phases 1-7 (the
  Vulkan backend; plan in docs/audit/G_backend_plan.md).

## 2026-12-11 (10): platform follow-ups merged
- The dedicated server quits at once (0.15 s). The cause was a console thread holding stdin's lock.
- Quit timing is now in run_tests. The last geometry shader is gone, and a SPIR-V portability check covers all 80
  shader variants (80 pass relaxed rules, 5 strict).
- `docs/audit/G_backend_plan.md` sets the route: Vulkan through Diligent as the one backend for Windows, Linux, Deck,
  Android and Apple; GL as the desktop fallback; WebGPU later.
- Lead fix: run_tests started the options script while the previous engine was still freeing the port.
- After the merge: run_tests full passes with 0 failures.

## 2026-12-11 (9): polish D bugs merged
- Fixed bugs:
  - props are held at Play start until their ground is ready (21/60 sank without it, 0 with);
  - the host can load a save during a session, and clients get the world again (8/8).
- Also merged: voxel edits as operations (a 0.9 m carve costs 40 bytes; big carves no longer drop changes past
  65,536 voxels), `Grid.support`, RmlUi floating text, item icons from models.
- After the merge: test_net_saveload, test_voxel_ops, test_kits_net and test_props_ground all pass;
  run_tests --quick passes.

## 2026-12-11 (8): store, manual, asset import, video and mods merged
- MUST items done:
  - #24 store API (local backend; Steam compiled only), #31 manual (24 pages);
  - #6 FBX/OBJ/glTF import + asset IDs, #25 video;
  - #30 player mods.
- Lead fixes:
  - duplicate Luau declarations;
  - Steam libraries in exports;
  - run_tests' quit check matched any command line naming the port (the engine itself exits in 0.3-0.4 s);
  - options_test assumed button positions on the title, which gained Mods and Achievements.
- After the merges: run_tests full passes with 0 failures.
- Budget: the owner's weekly usage is nearly spent. From here only MUST items and bugs continue; finished agents stay
  idle.

## 2026-12-11 (7): dialogue, quests, combat and weapons merged
- MUST #16 and #27 merged (polishD).
- Lead fix: a crash when a dialogue choice started a quest, found by running the agent's test on main.
  - Cause: `filesStamp` returned a raw 64-bit hash as a signed number, negative for about half of all install paths.
  - Effect: quests and dialogue read a negative stamp as "not loaded", reloaded on every lookup, and freed the
    definitions a loop was reading. The agent's worktree path happened to hash positive.
- After the fix: test_dialogue 22/22 on three of four runs (one run under heavy load had timing failures, with no crash),
  test_combat 24/24, run_tests --quick passes.

## 2026-12-11 (6): Windows, prefabs, materials, 2D, debugger and add-ons merged
- MUST items done:
  - #2 live prefabs, #13 custom material shaders, #18 2D polygons/one-way/shadows, #22 Luau debugger, #23 add-ons
    (polishC; each has its own test script in tools/);
  - #3 Windows (MinGW, tested under Wine), #5 release exports (Linux and Windows, stripped, data.pak),
    #15 tools/run_tests.sh and a CI workflow (platform);
  - the quit hang is fixed.
- Lead fixes:
  - `isAbsPath` in the new path checks and in two safety guards (save slots, `require`);
  - Luau definitions for tween/http/cursor;
  - the feel baseline recorded jetpack lifts as jumps, so I re-baselined it.
- After the merges: run_tests.sh full and quick passed with 0 failures; polishC's five scripts pass on main (the
  material test failed once under load and passed on its rerun).

## 2026-12-11 (5): quick wins and flight 2 merged
- MUST items done: #1 colliders from models, tweens (part of #4), #9 tags, #17 navigation (jump/drop/ladder links,
  agent sizes, doors that reroute, grid A*), and most of #29 (cursors, sound variations, camera options).
- Section E fixes:
  - falls from 3 m no longer hurt;
  - auto-crawl, and ledge hang and climb;
  - smooth remote players with footsteps;
  - network driving: vehicle ownership goes back to the server when you get out;
  - a client can pilot a ship;
  - a deployable ramp, and landing waits for the ground's colliders (streaming holds).
- Lead fix: the jetpack was on for every character in every project. Holding jump in the air flew, and coyote time
  stretched to 0.32 s. It is now opt-in per project; the space template and the kosmos project turn it on.
- After the merges, all passed:
  - the three projects play with 0 problems; feel 13/13;
  - ui_test, options_test (0 failures), test_kits_net (0 failures);
  - the kosmos player has its jetpack and the sandbox player doesn't.

## 2026-12-11 (4): timelines and blend shapes merged
- Merged MUST #4 (timeline / cutscene editor) and #11 (blend shapes).
- Lead fixes:
  - `skip_cutscene` moved to a "cutscene" set (in "always" it showed as a clash on Jump and Pause);
  - `input.bind`, reset and `setMode` threw on a fresh profile when set back to the default.
- After the merge, options_test (0 failures) and ui_test pass.

## 2026-12-11 (3): polish B merged
- Merged:
  - planet fly-over: frames over 16.7 ms went from 4.5-7.7% to 1.1-2.1%, and the worst frame from 39 ms to 24-31 ms;
  - water: a Water panel, no ring jump, wave blending, better whitecaps;
  - globes with clouds, an air rim and rings; lightning with strike points; a decal mask; sub-emitters;
  - off-screen particle collisions; colour filter at a render scale below 1; `kctl shot` in editor Play.
- Off by default: particle fog/haze/under-sea (`vfx.opt media 1`), particle motion vectors (`vfx.opt motion 1`),
  bump-mapped decals (`Decal.bump`).
- The wind texture moved to unit 30, because it collided with water's 24.
- After the merge, all passed: 34/34 shaders, 0 problems and 0 GL errors in both projects, env.gpucheck (0.12 m/s),
  feel 9/9, ui_test.

## 2026-12-11 (2): polish A merged
- Merged: creature ragdoll deaths (5 body plans), serpents on the ground (joints 7-11 cm over it), flyer avoidance,
  animation on dedicated servers, graph triggers over the network (30/30), root motion on bumps (±1.4 cm),
  retargeting (Godot port), and the perception budget with hearing.
- Partly done: foot slide when turning (0.134 → 0.059 m/s). Still open: swimmers, the tipped herd, many-creature joins.
- After the merge: Play in sandbox and kosmos (0 problems, no GL errors), feel.test and ui_test all pass.

## 2026-12-11 (1): polish C, polish D and the vehicle damage fixes merged
- polishC: Camera component, auto-scaled imports, input modes, exact shader error lines, per-player options, de/fr/es,
  UI sounds, lit world panels, Luau type checking + luau-lsp definitions, editor tool and autoload scripts.
- polishD: server-owned kits (anti-cheat), the flat-world join spot, split-screen records, lag compensation through
  moving parents, admin kit, bots, NAT rebinding, LAN switch; protocol 4.
- vdamage: part damage follows local crush depth (a head-on crash damages the front), network part removal, the
  Vehicle panel, the rope bridge.
- Lead fixes:
  - suit roll keys moved to their own action set (they clashed with interact on E);
  - options_test made robust under load: waits for the save thumbnail, and holds the stick before calibration and
    reads only when done.
- After the merges, all of these passed:
  - ui_test and options_test (3/3);
  - Play in the sandbox, sandbox2d and kosmos projects (0 problems);
  - feel.test; a 60 km/h crash (front only);
  - test_kits_net (0 failures).

## 2026-12-10 (7): flight merged; feature-parity audit
- Merged flight (§9ad). Soft bodies and tyre grip now use their physics world's own floating origin.
- Regression pass after the merge (all passed):
  - feel.test; a car crash; the soft-body demo;
  - editor Play/Stop twice in the sandbox; Play plus a shuttle in the kosmos project;
  - no errors, no crash dirs.
- Audit F: 289 capabilities checked against Godot, Unity, Unreal, Wicked and the other engines the owner listed:
  - totals: 136 done, 37 partial, 116 missing; 68 MUST, 74 SHOULD, 11 SKIP;
  - the MUST list is Known gaps group I;
  - platform path: Windows on GL 4.5 first, then Diligent Engine as the single backend.

## 2026-12-10 (6): soft bodies and vehicle damage merged; agents paused for budget
- Merged soft bodies and vehicle damage (§9ac).
- Fixed: a segfault in `vehicleTelemetry` when the ground under a car was edited (a stale wheel contact triangle).
- Polish A-D paused with WIP commits (owner's weekly usage at 82%). Lower-effort helpers (Opus 5.5 medium/high)
  are now allowed, with the lead reviewing their work.

## 2026-12-10 (5): the physical environment merged
- Merged the environment (§9ab): the wind field, weather simulation, snow/ice/wet ground and grip, SpringBones, rivers,
  waterfalls and a shallow-water fluid.
- While merging, env and fluid code moved from `editList()` to the edit sequence (`edits->last`), because baking now
  shortens the list.
- Checked: the CPU and GPU wind agree on main exactly as on the branch (0.13 m/s mean error); ui_test passes.
- Its gaps are group F of the Known gaps.

## 2026-12-10 (4): rough edges are bugs
- Owner: "things that are rough will have to be fixed". Every known gap from every report is now one checklist in
  ROADMAP ("Known gaps"), grouped by file ownership:
  - A: life, animation, AI;
  - B: rendering, water, VFX;
  - C: editor, UI, scripting, 2D;
  - D: networking, kits authority, voxels, persistence;
  - E: physics, vehicles, flight.
- Four polish agents (A-D) started. The flight agent got E after its flight work. A rule in AGENTS.md now makes
  gaps bugs for every agent.

## 2026-12-10 (3): audio v2 and persistence merged
- Merged audio v2 (§9z) and persistence and streaming (§9aa).
- Fixed while merging:
  - `Physics::buoyancy` woke a body inside its own write lock: a deadlock when something floated in a WaterVolume
    (found by the audio agent);
  - two upload budgets became one (streaming's, 3 ms);
  - undo/tab snapshots keep baked terrain by reference;
  - a joining client's player carrying kit components was refused by the netcode allow-list, so players never
    appeared for each other in kit projects. Added `net::playerSpawnable` (kits register theirs).
- Regression pass after the merge:
  - ui_test and options_test (0 failures) pass; feel.test passes;
  - a world-folder round trip across a restart matched (edits, density, GUID);
  - a two-instance join: both players visible.

## 2026-12-10 (2): procedural life merged
- Merged procedural flora and fauna (§9y). Checked after the merge:
  - `life.populate all 12` grew alien trees, bushes, flowers and grass on the flat world;
  - 19 creatures spawned and ran (herd, passive, predator, flyers, swimmers);
  - 33/33 shaders, no GL errors.

## 2026-12-10: water merged; the horizon seam was the camera below the reference sphere
- Merged water (§9x) with no conflicts. Checked: 33/33 shaders compiled; `water.check` CPU vs GPU waves 9 mm RMS;
  FFT 0.07 ms.
- The seam two agents saw came from cameras below the planet's base radius (basins), not from the aerial-perspective
  hand-off. Fixed and verified at three sun angles.

## 2026-12-09 (night, 15): one physical environment
- Owner: physics must apply to water, flags, cloth, hair and everything, with real weather and wind.
- Already covered or in progress: ocean waves and floating (water agent), cloth/flags/ropes (soft-body work),
  foliage sway, particles in wind, rain/snow.
- Missing:
  - one shared wind (foliage, particles and weather each had their own);
  - hair/fur physics;
  - a weather simulation;
  - snow accumulation;
  - flowing and pourable water.
- `engine/environment.h` (`env::windAt`, `windMeanAt`, `temperatureAt`, `humidityAt`, `weatherAt`, `addWindSource`) is
  on main. Its first version uses the Weather zones and the scatter wind.
- The "envsim" agent is building the real system behind it:
  - wind field with terrain shelter and a GPU wind texture;
  - deterministic weather simulation with seasons from orbits;
  - snow, wetness and ice;
  - SpringBones for hair, tails and capes (port of Godot's spring_bone_simulator_3d);
  - currents and a shallow-water sandbox fluid.
- Five running agents (vdamage, water, flight, audio2, life) were told to use `env::` for cloth wind, wave spectra,
  aerodynamics and downwash, ambience and plant sway.

## 2026-12-09 (night, 14): soft bodies and vehicle damage requested
- Owner: driving games (Arctic Drive, The Long Drive, Drive Beyond Horizons) need soft-body damage BeamNG-style
  (where you hit is what deforms), repair, and swapping parts. Engine support first; games later.
- A "vdamage" agent started, working in new files beside the flight agent's physics/vehicle files:
  - a soft-body core (Jolt SoftBody);
  - mesh-dent damage (default) and node-beam damage with plastic and breaking beams;
  - vehicle parts with condition, effects and fluids;
  - detach, carry, bolt on, repair, and swap variants;
  - saving and network replication; a Vehicle panel.
- MagicaVoxel: free to use for any project (its site). Use it as a tool; Kosmos imports and exports `.vox`.
  The lamp posts the owner saw are the CC0 Lantern glTF sample and the road generator's poles, not MagicaVoxel.

## 2026-12-09 (night, 13): editor ease of use merged; three new agents
- Merged editor ease of use (§9w) with no conflicts. Checked after the merge:
  - 33/33 shaders compiled; no problems listed;
  - the UI regression test passes.
- A UI test run "failed" because its instance took port 7901 (my previous instance still held 7900), so kctl drove
  the wrong instance, and the failed run's instance was left running. Test runs now set KOSMOS_STRICT_PORT and stop
  if their port is taken. Leftover instances were stopped.
- Started:
  - procedural flora and fauna ("life");
  - flight, ships and seamless frames ("flight");
  - water: FFT ocean, water surfaces, underwater, and the horizon haze seam ("water").
- Still running: persistence and streaming.

## 2026-12-09 (night, 12): feel and terrain rendering v3 merged; /tmp incident
- Merged feel (§9u) and terrain rendering v3 (§9v).
- Checked after merging:
  - `feel.test all` passes on the merged build;
  - a flat world with textured terrain: 33/33 shaders compiled, 26 terrain draws, 1.1 ms GPU per view (was ~3 ms);
  - meshed and ray-marched voxel grids look identical.
- **/tmp filled up** (24 GB tmpfs): a ui_test instance of mine never exited after `quit`. When main was rebuilt, it
  could no longer load the new game module and retried every frame, each time leaving a 4 MB copy in `hot/`: 4,540
  copies, 13 GB. Other agents' builds and screenshots failed for a while.
  - Fixed: a failed module load removes its copy and isn't retried until the file changes; stale copies are cleaned
    at startup; a 15 s shutdown watchdog.
  - The hang after "quit" itself wasn't reproduced.
- Two agents saw a horizontal haze cut-off at the horizon on planets (the aerial-perspective handover in main): to fix.

## 2026-12-09 (night, 11): lighting v3 merged
- Merged lighting v3 (§9t). Fixed while merging:
  - The voxel agent's ray-march shader predates the sky light: it now uses `skyIrradiance`/`skySpecular` and writes
    the AO's sky-light target.
  - Its brick maps were on texture units 12/13, the sky cubemap's and the aerial volume's: a GL error, and the
    models drawn after grids would have sampled a brick map as the sky. Moved to 18/19.
- Checked:
  - a flat world with clouds, trees, grass, a ray-marched tower and the fox (29/29 shaders, no GL errors, ~3 ms GPU);
  - a planet from 40 m and from orbit (stars, nebula, atmosphere glow).
- Visible change for the owner: AgX tonemapping and new exposure metering (`render.opt tonemapper 0` brings back ACES).

## 2026-12-09 (night, 10): options, controllers and the game shell merged
- Merged the player layer (§9s).
- Checked after the merge:
  - `tools/options_test.sh` passes all checks (title, controls, clashes, wizard, calibration, on-screen keyboard,
    load, credits, pause, colour filter, captions, text scale, glyph styles, toggle, player 2's pause and leave);
  - `tools/ui_test.sh` passes after one fix: the kits' inventory selected only on click, so the details now follow
    the D-pad focus.

## 2026-12-09 (night, 9): gameplay kits merged
- Merged the kits (§9r) with no conflicts. The demo scene runs after the merge (guards patrol and attack).
- Joins added by the lead:
  - death → ragdoll and revive → blend back (tested on the fox);
  - PlayAnim/SetAnimParam drive anim graphs;
  - the navmesh ignores bodies not standing in the world (props carried by guards made them jump about).
- The kits agent fixed an engine crash at Play start in game mode (`play()` now resets the play world).
- During the kits agent's testing, two early crashes showed "kosmos crashed" notifications on the owner's desktop.
- Hooks the kits need in controllers/vehicles/physics went to the "feel" agent:
  - swimming inside the predicted character step;
  - Stats speed and jump;
  - no input while dead; a landed event;
  - "Drive" through an Interactable;
  - `addImpulseAt`.
- Open: client-owned players are authoritative over their own health and inventory; water has no surface rendering.

## 2026-12-09 (night, 8): voxels v2 merged
- Merged voxels v2 (§9q) with no conflicts. Checked after the merge: `voxel.selftest` (round trips, 300/300 ray casts)
  and a 5 cm tower drawn with a shadow.
- Scenes now store grids as binary, so older engine builds can't read grids in new scenes.

## 2026-12-09 (night, 7): netcode checked against the owner's DokuQuest alpha.42
- The owner: their netcode is known to work in DokuQuest v1.0.0-alpha.42 / android-latest (before the space overhaul).
  Fetched that tag (`~/.cache/kosmos-ref/dokuquest-a42`).
  - Its connection code is byte-identical to the local copy we ported from; the join state machine differs only by a
    traveller field.
  - A line-by-line review of the Kosmos port against it found 3 bugs and several weaker spots
    (`docs/audit/D2_net_vs_alpha42.md`), all fixed the same night (ARCHITECTURE §9o).
- Tested after the fixes, with two instances:
  - an unknown host name failed in 0.1 s with a clear message;
  - TCP raced UDP from the start and UDP won;
  - after `kill -9` of the client, the host noticed in ~14 s ("dropped ... kept 60 s"), and the rejoin took its
    player back (same entity).
- Still open from the review:
  - ban/op lists (admin kit);
  - an announce-on-LAN switch;
  - NAT rebinding mid-session;
  - forwards left by a crashed dedicated server;
  - a game-facing join screen (the options agent is building the game shell).

## 2026-12-09 (night, 6): netcode v2 and VFX merged; router incident
- Merged netcode v2 with the DokuQuest connection kit (§9o) and VFX (§9p). Tested after merging:
  - a client joined over UDP and stayed in the world (2 players, ping 9-17 ms, its player record restored);
  - rain, clouds, grass and trees together.
- **Router incident:** UPnP is on by default, and the netcode agent's early test really asked the owner's router to
  forward port 27150 (TCP+UDP). The agent removed the forwards. A read-only query of the router (UPnP
  GetGenericPortMappingEntry) later showed no forwards left. Test runs now set KOSMOS_NO_UPNP (tools/headless.sh),
  and the running agents were told to use `noupnp`.
- The auto-restart can race the linker ("invalid ELF header"/"file too short"): seen by several agents. To fix.

## 2026-12-09 (night, 5): world building, editor v2, animation v2 merged
- Merged world building (§9l), the editor (§9n) and animation (§9m). Release exports carry their licences and
  `--release`.
- Merge fixes:
  - world building's viewport-tool hook was moved into the split editor (`editor_viewport.cpp`);
  - two agents both registered `ui.click`/`ui.type`, so the editor's raw input commands are now `window.*`;
  - two copies of the same flat-world "up" fix were merged into one helper.
- Checked after merging: the scatter on a flat world, the UI regression test (all steps), and a fox blending
  Walk/Run at 0.52/0.48 with a ragdoll.
- The machine runs 6-8 agents; load average 17-35 on 12 threads. One UI test run failed on timing under that load
  and passed when rerun.

## 2026-12-09 (night, 4): audits in, UI and 2D merged, fixes from the audits
- All five audits are in (`docs/audit/A_rendering.md` ... `E_editor.md`). RESEARCH §29 sums them up.
- Merged:
  - 2D toolkit (§9j);
  - game UI (§9i). Its regression test `tools/ui_test.sh` passes after the merge.
- Fixed from the audits:
  - Standing characters slid downhill (gravity along the slope while grounded).
  - A gamepad did nothing for a single player; triggers repeated every frame; cars ignored input actions; Start on a
    pad spawned player 2 (§9k).
  - Autosave froze the game (full-size screenshot read back and encoded on the main thread). Thumbnails are now a GPU
    downscale with an async readback and PNG encoding on a job.
  - A dedicated server never saved its `--world`. It now saves every 2 minutes and on shutdown.
- My first input change cut keyboard actions whenever the game didn't own the keyboard, which broke the UI's menu
  keys. Caught by the UI regression test; actions now take an explicit keyboard flag.

## 2026-12-09 (night, 3): DokuQuest netcode, best-of audit
- Owner: DokuQuest's netcode solved real connection problems and must be in the engine. Kosmos had only part of it:
  UPnP for UDP, off by default. Missing:
  - TCP and IPv6 router requests, and CGNAT advice;
  - the TCP relay fallback;
  - patient join timeouts with progress;
  - firewall help;
  - password, MOTD and max players;
  - player records kept by name.
  The netcode agent got all of it as its top priority.
- Saves: DokuQuest uses a world folder saved continuously, with only modified chunks in region files and a record per
  player. Kosmos has snapshot slots. Both belong in the engine; the audit (below) designs the persistence layer.
  Ported DokuQuest's zip backups and imports, plus renaming (`save.backup`, `save.import`, `save.rename`, and buttons
  in the Saves panel). Tested: back up, delete, import, then load.
- Merged Luau scripting (ARCHITECTURE §9h). Its agent also fixed a real bug: a second Play never restarted any
  behaviour, because `Script::started` stayed true. Tested the demo scene together with save/load and a second Play.
- Open: on a fresh user folder, subsystem panels (Input, Navigation) open as floating windows over the viewport.
- Five read-only auditors compare Kosmos, DokuQuest and the reference engines area by area: rendering, world and
  persistence, simulation, networking, and editor and usability. Their reports become RESEARCH §29 and the next work
  orders.

## 2026-12-09 (night, 2): open-source reuse, save games
- The owner asked for research on GitHub engine code (Godot is MIT). RESEARCH §28 maps reusable code by subsystem,
  with licences checked from each repository's licence file. Reference copies of 14 repositories are in
  `~/.cache/kosmos-ref` (`tools/fetch-refs.sh`), and ported code is recorded in `third_party/NOTICES.md`.
  - Not permissive, so ideas only: Spartan (a revenue licence since 2026), Defold, Luanti (LGPL), Veloren (GPL).
- Each running agent got the reference code for its area. An eighth agent started on netcode v2 (prediction, lag
  compensation, RPCs, Torque-style scoping).
- Save games (ARCHITECTURE §9g). Tested in Sandbox:
  - A car deleted after saving came back exactly on load. The player stood where they were saved.
  - Quick save on F5 worked. Autosaves rotated between their slots. Stop returned to the edited scene.
  - A full save was 1.6 KB.
- Bug found by the save test: Play (and loading a save) set the physics frame with `bodyOf()`, which finds nothing
  on a flat world, so a scene that already held a player got no ground colliders and the player fell forever. It now
  uses the planet or the terrain.
- Open: the Character sinks about 2 cm/s while standing (seen at play start too).
- The owner sent voxel links (Cubiquity, BinaryMeshFitting, VoxelHex/Shocovox, Lepton, Qubatron, VoxyEnginePlus,
  Lin20's isosurface work). RESEARCH §28.3 covers them; a ninth agent started on voxels v2:
  - chunked big grids;
  - destruction;
  - ray-marched micro-voxels;
  - dual-contouring "Sharp" style;
  - compact grid storage;
  - .vox import/export.

## 2026-12-09 (evening): toward a full engine
Owner: "a full-fledged game engine, versatile, no limits", for many games: the space sandbox, driving games (The Long
Drive, Arctic Drive, Drive Beyond Horizons), BattleSpades, a D&D RPG, a RuneScape/WoW-style world. The work was split
into git branches with parallel agents, each in its own worktree and build.

**Main**
- Projects (`projects/<name>`, per-project game modules, Project menu, templates flat/space/empty, export to a
  standalone folder).
- Endless flat worlds: plane terrain, World gravity, DayCycle, flat sea and sky through a virtual planet.
- Block-style terrain.
- Built-in Character controller.
- Input actions + Input panel.
- Prefabs + Assets panel (drag into the viewport).
- Camera fixes:
  - It rides its planet after the planet moves.
  - Flying is gentler (a quarter of the altitude per second, eased) with a 60° field of view; mouse spikes are clamped.
- Ground safety net for characters.
- Commands moved to `commands.cpp`.

**Merged branches:** audio, net, physics, renderer. Their numbers are in their ARCHITECTURE sections. Fixed while
merging:
- Vehicles and buoyancy assumed round planets; they now handle flat worlds too.
- The renderer's terrain shadows and cascade snapping now use the terrain's frame and flat-world "up".

**Research Part 2** (§16-27) gives the build order for what comes next (ROADMAP).

**Lessons**
- Headless tests hid a broken window build (SDL without X11/GL headers on the fresh OS). CMake and the program now
  refuse such builds.
- `flat` is a GLSL keyword.
- Ask agents to send the full report as their final message: one report got lost and had to be requested again.

**Open**
- Car HUD vs walking HUD while driving.
- Point-light shadows.
- Render settings are not saved.
- Movement prediction for the shooter.
- The sand/grass boundary shows a jagged edge on flat worlds.

## 2026-12-09 (later): first real window
- The owner's first launch (double-clicked in Dolphin) ran with no window. The OS had been reinstalled and had no
  X11/Wayland/GL development headers, so the vendored SDL2 built with only its offscreen and dummy drivers. All of my
  tests used offscreen rendering, which hid the problem.
- Fix: installed the `-devel` packages (the list is in README.md) and rebuilt clean. SDL now has X11, Wayland, OpenGL,
  GLX and EGL.
- Guards so it can't come back silently:
  - CMake stops if SDL lacks X11/Wayland or desktop GL (`-DKOSMOS_HEADLESS_ONLY=ON` overrides).
  - The program refuses to run on the offscreen driver unless `SDL_VIDEODRIVER` asked for it, and logs its driver.
- Launching it from a terminal-less double-click writes the log to `~/.local/share/Kosmos/kosmos.log` when it is
  started as `kosmos > that file`. A desktop shortcut was offered to the owner.

## 2026-12-09 (later): DokuQuest ownership
- The owner confirmed that all of DokuQuest is their own work (several rewrites, many AI collaborators), so everything
  in it may be used. `REUSE.md` was corrected: its earlier "do not import" list is gone, and the sound/music profiles,
  space data tables and ship models are listed as available.

## 2026-12-09: the engine and editor from scratch
**Done**
- Started Kosmos next to DokuQuest-Smooth (read-only reference). Two background surveys: the old code
  (`REUSE.md`) and the reference games and tech (`RESEARCH.md`).
- Built the engine and editor and the first game module; see ROADMAP Phase 0. About 8,700 lines in 26 code files
  (largest: app.cpp and editor.cpp at about 1,150 lines each). The project is 45 files, not counting build/ and
  third_party/.
- No git repository yet: no git identity is set on this PC. Ask the owner before committing.
- Owner direction mid-session:
  - Kosmos is an engine, not a game with a main menu. It opens into the editor.
  - The owner wants to see the agent's edits live.
  - The launcher is for after the game is released.
  - The launcher screen was removed, and the following were added:
    - Run in window (F6) and in-editor game builds (F7).
    - AI activity in the console and viewport.
    - Automatic restart into the same session when the engine is rebuilt.

**Bugs found and fixed while testing through the live API**
- Terraced, faceted planets at coarse levels of detail. Two causes:
  - The lattice interpolated |p| itself. Now it stores only the offset from the sphere.
  - The cave estimate flattened the field's depth everywhere. Now caves carve only near a real tunnel, and only at
    voxels of 1.5 m or less.
- Distant planets looked grey: their surface took the rock under it. The surface layer now thickens with voxel size.
- On its first frame the editor camera snapped into the star. Camera moves made outside the editor are now re-synced.
- Thousands of empty chunks. Each node now estimates where the ground is: 9,597 chunks became 7,022 at 150 m altitude.
- Dark dotted seams between detail levels. The cause was skirts seen from behind, plus back-face culling switched off
  for whole chunks. Now:
  - Surfaces are drawn culled and skirts in a second draw.
  - Skirts are shaded as the ground they hang from and hang toward the planet centre.
- In the run-in-window game the player spawned on the wrong planet. The editor now passes `--focus`.

**Measured (RX 6950 XT, offscreen, 1600x900 editor)**
| Situation | Numbers |
|---|---|
| Orbit view | ~3,700 fps, 0.25M triangles |
| 150 m above ground | 840 fps, 1.28M triangles, 0.97 ms GPU, ~520 draws, 115 MB terrain meshes |
| Chunk job | ~1.4-2.5 ms each |
| Teleport from 4 km to 150 m | ground fully loaded in 2.5 s |

**Verified**
- Every item below was driven through the live API:
  - The player spawns on land in daylight and walks.
  - Digging makes a smooth crater and collects soil, with 43 terrain colliders live.
  - Hot-swap of the game module.
  - Engine rebuild leads to an automatic restart into the same session, with the edited mountain height kept.
  - Run in window starts a separate game process with its own API on port 7880.

**Open**
- The owner should playtest in the real window and tune the feel.
- A dark patch was seen on one fresh crater wall. It is probably a neighbour chunk not yet rebuilt when the screenshot
  was taken; check it.
- The home planet "Ritymi" rolled without an atmosphere or ocean. Try other systems (Universe panel), or add an
  Atmosphere component in the inspector.
- No shadows yet. Terrain colours are saturated.
- Not started yet: networking, split-screen UI, audio, water, creatures.
