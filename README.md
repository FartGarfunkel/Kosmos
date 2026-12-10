# Kosmos

A custom C++ game engine with a live editor, built for huge worlds: smooth voxel planets you can fly to from orbit and
land on, a procedural galaxy, real orbits, weather, physics and multiplayer, with no loading screens. It is made to
run many kinds of games (space sandbox, driving, voxel shooter, RPG, online worlds, 2D), and AI agents can edit the
open editor live alongside you.

> **Status:** in active development. Linux and Windows. The art in the screenshots is test content and placeholders.
> **Licence:** all rights reserved for now (see [LICENSE](LICENSE)): the source is public to view, not to reuse.

| | |
|---|---|
| ![The editor](docs/screenshots/editor.jpg) The editor: hierarchy, inspector, live prefabs | ![A planet from space](docs/screenshots/planet-from-space.jpg) A planet from orbit, on a spacewalk |
| ![Vehicle damage](docs/screenshots/vehicle-damage.jpg) Soft-body style vehicle damage after a 60 km/h crash | ![Vehicle editor](docs/screenshots/vehicle-editor.jpg) The vehicle panel: parts, crumple zones, damage |
| ![GI in a cave](docs/screenshots/gi-cave.jpg) Real-time bounced light in a dug cave (off, on, indirect, probes) | ![GI in a room](docs/screenshots/gi-room.jpg) Colour bleeding and a moving sun |
| ![Ship hull](docs/screenshots/ship-hull-in-starlight.jpg) Standing on a ship's hull in space | ![Planet terrain](docs/screenshots/planet-terrain.jpg) Procedural planet terrain |

## Features

**Worlds**
- Smooth voxel planets (and flat endless worlds, cube worlds, 2.5 cm building grids), digging and building, caves,
  ores; a procedural galaxy where every star is a real system with orbiting planets and moons.
- Double-precision positions and a floating origin; streaming with readiness holds instead of loading screens;
  continuous world saves (region files, journal, edit baking).
- Seamless flight from the ground to orbit to another planet; ships you walk around inside while they fly; jetpack,
  zero-G and mag boots.
- One shared environment: wind field, simulated weather (fronts, storms, seasons), snow and ice, rivers, waterfalls,
  an FFT ocean and a shallow-water fluid.
- Procedural flora and creatures, spline roads and rivers, scatter.

**Rendering** (OpenGL 4.5; Vulkan planned)
- PBR, clustered forward+, cascaded and point/spot shadows, real-time global illumination (voxel cascades + probes),
  reflection probes, HDRI and LDR skies, atmosphere, volumetric clouds, TAA/FSR1, GTAO, depth of field, motion blur.
- Model LODs, impostors and occlusion culling; compressed textures; GPU particles with sub-emitters, decals,
  lightning; retro looks (PS1, flat, toon) and per-material custom shaders.

**Physics and simulation**
- Jolt physics: characters, vehicles (cars, trucks, tanks, hover, flyers), joints, ragdolls, buoyancy, colliders
  from models; soft bodies (cloth, flags, ropes, jelly); vehicle damage (mesh dents or a node-beam lattice) with
  28 parts to break, repair and swap; voxel destruction and structural collapse. Box2D for 2D.

**Animation, AI and gameplay**
- State machines, blend spaces, IK, root motion, retargeting, blend shapes, spring bones, ragdolls, a timeline
  editor for cutscenes.
- Navmesh with jump/ladder links and agent sizes, behaviour trees, perception.
- Gameplay kits: health, inventory, items, crafting, stats and dice, dialogue and quests, melee combat and weapons,
  modular characters with a customiser.

**Multiplayer**
- Client-server with prediction, lag compensation, interest management, server-owned gameplay state, dedicated
  servers, admin tools, NAT traversal, split-screen.

**Editor and tools**
- Docking editor: hierarchy, inspector, gizmos, undo, live prefabs (overrides, nesting, variants), play in editor,
  material and particle editors, animation and timeline panels, profiler, problems panel.
- Scripting: C++ game modules hot-reloaded while the editor runs, and Luau scripts with type checking and a
  debugger; add-ons and player mods.
- Import: glTF, FBX, OBJ, MagicaVoxel; whole asset packs in one step; video playback.
- Game UI (RmlUi) with a ready-made game shell: title, options, saves, achievements, mods, translations
  (incl. right-to-left and CJK), full controller support.
- A live HTTP API and MCP server, so AI agents can drive the open editor while you watch.

## Build
```
cmake -S . -B build -G Ninja
ninja -C build
```
Everything is vendored in `third_party/`, so a clean checkout fetches nothing. It needs CMake 3.24+, a C++20
compiler, and OpenGL 4.5.

It also needs the window-system and OpenGL headers. Without them the bundled SDL builds with no window support; the
build stops and says so. On openSUSE:
```
sudo zypper in Mesa-libGL-devel libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel \
  libXfixes-devel wayland-devel wayland-protocols-devel libxkbcommon-devel libdecor-devel Mesa-libEGL-devel libglvnd-devel
```

### Windows
Cross-built from Linux with MinGW-w64 (posix threads; openSUSE: `mingw64-cross-gcc-c++`), into `build-win/`:
```
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake
ninja -C build-win          # build-win/bin: kosmos.exe, kosmos_engine.dll, game_<project>.dll, libwinpthread-1.dll
tools/wine.sh /tmp/kwin --project sandbox --live-port 8013   # under Wine, hidden, like tools/headless.sh
```

### Standalone builds (export)
`kosmos --project <name> --export <folder> [--target linux|windows] [--no-pack] [--no-strip]`, the `project.export`
command, or Project > Export. The folder has the program and libraries (stripped), `data.pak` (data, shaders, assets
and the project in one file, unpacked into the player's folder on the first start), `licenses/`, and `play.sh` or
`play.bat`. A Windows export from Linux takes its binaries from `build-win/bin`.

### Tests
`tools/run_tests.sh [outdir] [port] [--quick] [--wine]` runs the self-tests headless (voxel, scripts, movement feel,
audio, wind and water GPU checks, the UI scripts) and exits non-zero on a failure. CI: `.github/workflows/build.yml`.

## Run
`build/bin/kosmos` opens the editor. `build/bin/kosmos --game` runs the game on its own.

### Editor
| Action | How |
|---|---|
| Fly the camera | Right mouse held, then WASD, Q/E down/up. The wheel sets the speed; Shift goes faster, Ctrl slower. |
| Pick a tool | 1 Select · 2 Move · 3 Rotate · 4 Terrain brush · 5 Build. |
| Focus the selection | F |
| Undo, redo, save | Ctrl+Z, Ctrl+Y, Ctrl+S |
| Play or stop in the viewport | F5 (Shift+F5 stops) |
| Run the game in its own window | F6 |
| Build the game code | F7. The new code swaps in live. |
| Use the multitool | Left mouse |

Panels:
- **Hierarchy**
- **Inspector**: changes apply live
- **Tools**: brush and build settings
- **Universe**: bodies, time warp, nearby stars (double-click one to go there)
- **Files** and **Code**: edit shaders, data and game code inside the editor
- **Console**: type `help`
- **Stats**
- **Render**: debug views

### Game
| Action | Keyboard and mouse | Gamepad |
|---|---|---|
| Move | WASD | left stick |
| Sprint | Shift | |
| Jump, jetpack (hold in the air) | Space | A |
| Pick a tool | 1-5, or Q/E | |
| Use the tool | left mouse | RT |
| Second action (add soil, remove a voxel) | right mouse | LT |
| Brush or voxel size | mouse wheel | |
| Paint material | [ and ] | |
| Drop a crate | G | Y |
| Make a build physical | P | X |
| Pause | Esc | |

A second gamepad joins split-screen by pressing Start.

## Working with an AI agent, live
Keep the editor open. An agent drives it through the live API on `127.0.0.1:7878` with `tools/kctl`. You see:
- every command it runs in the console, as `AI > …`
- an AI badge in the viewport

Changes reach your open editor in three ways:
- Shader and data edits appear instantly.
- Rebuilt game code is swapped in while the editor runs.
- Rebuilt engine code makes the editor restart itself into the same session, in about 1-2 seconds.

See [AGENTS.md](AGENTS.md) and [docs/](docs/README.md).

## Licence
All rights reserved (see [LICENSE](LICENSE)). The third-party libraries in `third_party/` keep their own licences
(listed in [third_party/VERSIONS.md](third_party/VERSIONS.md) and [third_party/NOTICES.md](third_party/NOTICES.md)).
