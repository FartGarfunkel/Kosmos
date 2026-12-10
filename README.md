# Kosmos

A game engine with a live editor, and the space-sandbox game being built in it. The game has:
- smooth voxel planets you can see from orbit and walk on, with no cubes and no loading screens
- Astroneer-style terrain tools
- cube building from 2.5 cm to 1 m voxels
- Jolt physics
- real orbits and an endless galaxy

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
