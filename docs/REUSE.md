# Reuse from DokuQuest-Smooth

Survey of the old game (`../DokuQuest-Smooth/`, ~284k lines, 1346 files) made on 2026-12-09 when Kosmos started.
What to port, what to keep as ideas only, and what to leave behind. Paths are relative to `../DokuQuest-Smooth/`.
Status column: update it when something is ported (and log it in `LOG.md`).

## Ownership
All of DokuQuest is the owner's own work, through several rewrites and many AI collaborators, as the owner confirmed on
2026-12-09. Everything in it may be used in Kosmos: code, data tables, sound and music profiles, models, art.
The verdicts below are about fit only: whether a piece would tie Kosmos to the old block world. They are not about
whether it may be used.
When porting data, rename keys to Kosmos's own scheme where the old names follow the block game's layout (for
example, the resource-pack style paths).

## Verdicts by area
| Area | Old files | Verdict | Status |
|---|---|---|---|
| Seeds / part trees | `src/common/seeds.h` (95), `part_tree.*` (412) | COPY: per-purpose salted seed tree, path-hashed variant picks (adding a variant never reshuffles others) | todo |
| Thread pool, fs, logging, crash handler | `src/common/threadpool.*`, `fs.*`, `common.cpp` | COPY ideas; Kosmos has its own in `engine/core.*` (crash handler still to port) | partly |
| Noise | `src/common/noise.*` | ADAPT hashes only; Kosmos uses FastNoiseLite | n/a |
| Net transport extras | `src/net/lan.*`, `portmap.*` (UPnP, IPv6 pinholes, CGNAT detect), `tcp_relay.*`, `line_socket.*` | COPY | todo |
| Net core | `src/net/protocol.*`, `server_host*`, `client*`, `server_sync.cpp` | IDEAS-ONLY (welded to the block world, client-authoritative movement) | - |
| Interpolation | `src/sim/net_interp.cpp` (178) + `NetClock` | ADAPT: adaptive delay = gap + mean lateness + 2.5σ (0.05-0.75 s), 0.35 s extrapolation then decay, teleport detect, 0.2 s correction blend | todo |
| Dedicated server loop | `src/server/server.*`, `tools/server_main.cpp` | ADAPT: own thread, fixed tick (5-step cap), command queue, 400-line log ring, `shared_ptr<const>` status view | todo |
| Split-screen | `src/client/split.cpp` (308), `session.h` | ADAPT the ideas: up to 4 locals, per-viewport ImGui context sharing the font atlas, InputSource routing, join with Start, side-by-side if W > 1.2 H. Do NOT copy the global-swapping (`selectLocal`) | todo |
| Input | `src/input/input.*`, `keynames.cpp`, `ui/osk.cpp` | ADAPT, nearly COPY: radial dead zone 0.17, worn-stick drift detection, pads only drive after deliberate use, pad remaps, Nintendo swap. Add rumble (old had none) | todo |
| Launcher extras | `src/launcher/updater.*` (GitHub releases, SHA-256, versions/pin/rollback), `process.*`, `mcp_server.cpp` | ADAPT/COPY | todo |
| Audio synth | `src/audio/dsp.*`, `music.*`, `song.*`, `bed.*` (ship hum, wind, helmet breathing, star hum), `babble`, `resynth.*`, `data/sounds.*`, `data/music.bin` | COPY (self-contained). ADAPT `audio.cpp` (3 threads: game, render worker, miniaudio mix via SPSC queue) without World occlusion. The sound/music profiles can come along (rename block-game keys) | todo |
| Space data tables | `data/space/*.json` (ship flight engines/classes, corvette rules and snaps, tech modules, terrain kinds, far life, planet kinds, archetypes, palettes) | ADAPT: good tuned numbers; re-key to Kosmos entities | todo |
| Ship models and interiors | `data/space/corvette/*`, station models, `assets/corvette_ref.cpp`, grid-ship code | ADAPT when ships come (Phase 3) | todo |
| Galaxy | `src/gen/galaxy.cpp` + `data/space/galaxy.json` | ADAPT: 50 ly cells, 1 guaranteed star + up to 3 by `0.18 + 0.42 arms + 0.35 core`, 2 log-spiral arms. Add spectral classes, mass, luminosity, 64-bit addresses | Kosmos has its own (space.cpp) |
| Orbits / ephemeris | `src/sim/system_model.*`, `celestial.*` | ADAPT ideas (axial tilt, eclipses via node cycle). Old orbits were circular: Kosmos uses Kepler | replaced |
| Cube-sphere math | `src/world/cube_sphere.*` (171) | COPY when needed (equal-angle cube sphere: dirOf, faceOf, edge remaps) | todo |
| Ship flight model | `src/sim/ship_flight.*` | ADAPT with our own numbers (world-free model: thrust, falloff, brakes, PID follow, air/space handover) | todo |
| Smooth terrain | `src/world/land.h` `landDualVertex` (~90 lines: surface nets with sharp features via 3x3 QEF + Jacobi), `src/world/land_sculpt.*` stroke formulas, slope blend in `assets/shaders/land.glsl` | ADAPT those pieces; DROP the rest | todo (sharp features) |
| Multitool | `src/sim/multitool.*` (heat, overheat lock, charge, battery swap, 5 modes, tech-module stats) | ADAPT the state machine | todo |
| Objects / placement / physics | `world/objects.*`, `placement.*`, `sim/physics.*` | DROP (Jolt replaces them) | - |
| Post | `assets/shaders/post.glsl` (bloom 13-tap down / tent up, log-lum auto exposure, sun rays, flare ghosts, filmic grade, vignette, dither), `colour_filter.glsl` | ADAPT to GL 4.5 / COPY | todo |
| Clouds | `assets/shaders/clouds_vol.glsl`, `render/clouds_volume.cpp`, `clouds_comp.glsl` | ADAPT (quarter/half-res march, dual-lobe HG, powder; add spherical shell + temporal reprojection) | todo |
| Planet impostor, nebula bake | `planet.glsl`, `sky_body.glsl`, `space_bake.glsl`, `space_noise.glsl`, `render/space_backdrop.cpp` | ADAPT | todo |
| Creatures | `sim/creature_rig.*`, `gen/far_life.cpp`, `data/parts/creature.json` | IDEAS-ONLY: part-tree recombination, palette ramps, size classes (HP 4/10/22/45/90), danger tiers, ecosystem rosters (grazer, hunter, flyer, swimmer, cave, drifter, rooted), secondary motion | - |
| Mods | `src/mod/*` (QuickJS per mod with time budget, versioned C ABI that only grows at the end) | ADAPT later | todo |
| Test harness, bench | `client/test_script.cpp`, `client/bench.*` (per-frame CSV: CPU per phase, GPU, latency) | ADAPT as a registry of ops on the live API; COPY bench | partly (live API) |

## Why the old smooth terrain failed (do not repeat)
1. Two sources of truth: block ids AND distances, "the block wins", so slopes snapped to block faces (stepped ledges).
2. The smooth height was clamped to ±0.49 of the top block; caves came from a coarser lattice.
3. Distances stored only near the surface; different estimators met at the boundary.
4. The seam blend moved blocks and re-read distances through them (whole-block terraces).
5. Physics walked on a blended field while the renderer drew triangles; a third function papered over the gap.
6. Per-vertex material votes made grass/dirt stripes.

Kosmos rule: **one SDF + one material channel; the mesher's exact triangles are drawn AND collided with.**

## Architecture traps seen in the old code
Float entity positions; planets forced onto a flat chunk grid; stringly-typed state (941 `data["..."]`, 388
`dynamic_cast`); transport welded to game (`protocol.h` includes `world.h`); client-authoritative movement with
mirror-diffing; split-screen by swapping globals; hidden statics; files over the size limit; three renderer paths;
time and orbits tied to a day counter with circular orbits.
