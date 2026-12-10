# Audit F: Is Kosmos a full game engine yet? (feature parity with Godot, Unity, Unreal, Wicked)

Read-only audit, 2026-12-10, main at `6927d93`. Nothing was built or run. Every Kosmos status was checked in the code
(`engine/`, `shaders/`, `data/`, `tools/`, `projects/`), not only in the docs. Paths are relative to the Kosmos folder.

**Where the checklist comes from**
- Godot 4.7 "List of features" (docs.godotengine.org/en/stable/about/list_of_features.html).
- Wicked Engine `features.txt` and README (github.com/turanszkij/WickedEngine).
- Unity 6.3 manual sections (graphics, physics, animation/Timeline, audio, UI, input, navigation, multiplayer,
  scripting, editor, assets, build/platforms, localization, profiling, testing, packages, services).
- Unreal Engine 5 feature areas (Sequencer, Niagara, Lumen/Nanite, Blueprints, World Partition, Chaos, Online
  Subsystem). MetaHuman is left out.

**Symbols**
- Other engines: ✅ built in · 🔶 limited · ⬜ not there · 🔌 official package/plugin or a common add-on.
- Kosmos: ✅ present and working · 🔶 partial (what's missing is said) · ⬜ missing · 🔄 being built now by a running
  agent (not counted as missing).
- "Known gap X" = already listed in `docs/ROADMAP.md` "Known gaps", group X. "Matrix" = the ROADMAP capability matrix.
- Running agents: **polish A–D** (Known gaps A–D, branches have no commits yet), **flight** (jetpack, ships, seamless
  planet/space frames: branch `flight`), **vdamage** (soft bodies, cloth, ropes, vehicle damage: branch `vdamage`).

**Sizes** (one agent working): S ≈ 1 day · M ≈ 2–5 days · L ≈ 1–3 weeks · XL ≈ a month or more.

---

## (a) Verdict

**Not yet.** Kosmos is not yet a general-purpose engine on the level of Godot, Unity or Unreal. It is, however, a
strong engine for the owner's own kinds of games (voxel planets and flat worlds, survival/sandbox, driving, co-op
and online, RPG systems, 2D platformers), and in several areas it is already ahead of all four (live AI
collaboration, planets at real scale, voxel destruction, procedural life, weather and wind, procedural audio, a
ready-made player shell, saves and netcode). What holds it back is a set of everyday basics that users of other
engines take for granted. The biggest ones: imported models can't get proper colliders, prefabs are copies that
don't update, it builds only for Linux, there is no keyframe animation of properties, no tweens and no cutscene
timeline, models have no levels of detail, point lights cast no shadows, blend shapes (facial animation) aren't
loaded, FBX/OBJ and compressed textures aren't supported, a release build is a loose copy of source files, and there
is no second camera rendering into a texture (minimaps, mirrors, security screens). None of these is a research
problem. Most are M-sized jobs that reuse MIT/BSD code. The 20 most important come to roughly 10–14 agent-weeks.
Across the 23 groups below: **172 ✅, 52 🔶, 109 ⬜, 2 🔄** (335 capability rows).

---

## (b) Capability tables

### 1. Platforms and export

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Linux: editor and game | ✅ | ✅ | ✅ | ✅ | ✅ | The only platform built and tested (`CMakeLists.txt`, X11/Wayland check) |
| Windows | ✅ | ✅ | ✅ | ✅ | ⬜ | CMake has WIN32 branches, but restart (`execv`, `app.cpp:224`), run-in-window, the crash handler and the world store use POSIX calls. Never built. ROADMAP "Later" |
| macOS | ✅ | ✅ | ✅ | ✅ | ⬜ | Apple stops at OpenGL 4.1, so it needs a Vulkan (MoltenVK) or Metal renderer |
| Web browser | 🔶 | ✅ | ⬜ | ⬜ | ⬜ | Would need a WebGL2/WebGPU renderer |
| Android / iOS | ✅ | ✅ | ✅ | 🔶 | ⬜ | Would need GLES or Vulkan, and touch input |
| Consoles | 🔌 | ✅ | ✅ | ✅ | ⬜ | |
| Steam Deck | ✅ | ✅ | ✅ | ✅ | 🔶 | Should run as a Linux build with pad support. Never tested |
| Headless dedicated server | ✅ | ✅ | ✅ | ⬜ | ✅ | `kosmos --server`: no window or GPU, fixed tick (`net_server.cpp`, ARCHITECTURE 9e) |
| Export a playable build from the editor | ✅ | ✅ | ✅ | 🔶 | 🔶 | `project.export` (`commands.cpp:56`, `project.cpp:158-211`): copies the program, the engine and game libraries, `data/`, `shaders/`, `assets/`, the project folder and licences, and writes `play.sh`. Linux only |
| Packed, cooked release data | ✅ | ✅ | ✅ | ✅ | ⬜ | Files ship loose: scene JSON, Luau source, GLSL source, PNGs, all of `data/` (incl. samples). No pack file, no compression, no stripping of unused or editor-only files |
| Export from the command line (CI) | ✅ | ✅ | ✅ | 🔶 | 🔶 | Only through the live API on a running instance (`kctl project.export`). No `--export` flag (the flags are in `app.cpp`) |
| Store/installer packaging (AppImage, Flatpak, Steam depot) | 🔶 | ✅ | ✅ | ⬜ | ⬜ | |

### 2. Editor and workflow

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Scene tree and inspector | ✅ | ✅ | ✅ | ✅ | ✅ | Inspector built from reflection (`scene.h:25-45`, `editor_panels.cpp`), typed widgets, search, reset |
| Move/rotate/scale gizmos, snapping | ✅ | ✅ | ✅ | ✅ | ✅ | Grid snap, local/global, surface snap (`editor_viewport.cpp:8,747`) |
| Undo/redo | ✅ | ✅ | ✅ | ✅ | ✅ | Per-entity steps tagged person/agent, selective undo with merge (`editor_undo.cpp:1-14`) |
| Play inside the editor, run in a window | ✅ | ✅ | ✅ | ✅ | ✅ | F5/F6; scene restored on Stop (ARCHITECTURE §2) |
| Pause, time scale | ✅ | ✅ | ✅ | ✅ | ✅ | `pause` (`commands.cpp:81`), `time.scale` (`commands.cpp:176`) |
| Step one frame while paused | ✅ | ✅ | ✅ | ⬜ | ⬜ | No frame-advance command |
| Several scenes open (tabs) | ✅ | ✅ | ✅ | ⬜ | ✅ | `scene.tabs/open/switch` (`editor_extras.cpp:669`) |
| Asset browser with thumbnails | ✅ | ✅ | ✅ | 🔶 | ✅ | Assets panel, offscreen thumbnails (`editor_extras.cpp:929`), drag into the viewport |
| Drag-and-drop import | ✅ | ✅ | ✅ | ✅ | ✅ | `editor_import.cpp` (but see FBX/OBJ in group 3) |
| Code editor; external IDE support | ✅ | 🔶 | 🔶 | ⬜ | ✅ | Files + Code panel; `compile_commands.json` for IDEs (`CMakeLists.txt:7`) |
| Console, command palette | ✅ | 🔶 | ✅ | ✅ | ✅ | 463 registered commands; Ctrl+P palette |
| Problems list, crash recovery | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | Problems panel (`editor_problems.cpp`), crash report + restore (`crash.h`) |
| Terrain sculpt and paint | ✅ (plugin in 4) | ✅ | ✅ | ✅ | ✅ | Voxel brushes on planets and flat worlds, Terrain panel (`editor_tools.cpp`) |
| Spline/path editing | ✅ | ✅ | ✅ | ✅ | 🔶 | Splines for roads, rivers, rails (`spline.cpp`). No Bezier handles (Matrix) |
| Particle editor | ✅ | ✅ | ✅ | ✅ | ✅ | Particles panel with curves and presets (`vfx_editor.cpp:1`) |
| Animation state-machine editor | ✅ | ✅ | ✅ | ⬜ | ✅ | Animation panel: graph, states, transitions, layers, event markers (`anim_editor.cpp:1-3`) |
| Tilemap painting | ✅ | ✅ | 🔶 | ⬜ | ✅ | Tile Palette and Tileset panels (`twod_editor.cpp`) |
| Material editor | ✅ | ✅ | ✅ | ✅ | 🔶 | Only per-instance tint, metallic, roughness and glow on top of the model's own (`graphics.cpp:559-566`). Can't create a material, change its textures or save it as an asset |
| Visual shader / material graph | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Visual scripting | ⬜ | ✅ | ✅ | ⬜ | ⬜ | Godot removed it in version 4 |
| UI layout designer | ✅ | ✅ | ✅ | ⬜ | 🔶 | `.rml` text files with a live, clickable preview and the RmlUi debugger (`ui_editor.cpp:1-3,140`). No drag-and-drop layout |
| Cutscene/timeline editor | ✅ | ✅ | ✅ | ⬜ | ⬜ | See group 8 |
| General curve editor | ✅ | ✅ | ✅ | ⬜ | 🔶 | Curve fields and particle curves (`scene.h:247`). No curves for animating properties |
| Editor extensions | ✅ | ✅ | ✅ | ⬜ | 🔶 | C++ only: `editorAddPanel`, a viewport tool hook (`app.h:176-179`). No script tool panels (Known gap C) |
| Measure tool, vertex snapping | ✅ | ✅ | ✅ | ⬜ | ⬜ | Surface snap only |
| Several viewports (top/side/front) | ✅ | 🔶 | ✅ | ⬜ | ⬜ | One 3D viewport |
| Editor in other languages | ✅ | ✅ | ✅ | ✅ | ⬜ | |
| Change a running game from outside | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | Live API (`live.cpp`), `kctl`, change feed `/events` |
| AI agents editing alongside a person | ⬜ | 🔶 | ⬜ | ⬜ | ✅ | MCP server (`tools/kosmos-mcp`), agent-tagged undo, AI badge |
| Project manager and genre templates | ✅ | ✅ | ✅ | ⬜ | ✅ | `project.list/new/open` (`project.cpp`); 6 genre templates with checklists (`data/templates`); 43 Create-menu items (`data/create`) |

### 3. Asset pipeline

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| glTF 2.0 / GLB models | ✅ | ✅ | ✅ | ✅ | 🔶 | cgltf (`assets.cpp:365`): meshes, PBR, skins, animations, unlit. Missing: blend shapes (`assets.cpp:524`), Draco (`:451`) and meshopt (`:376`) files refused, KHR material extensions (clear coat, transmission, sheen...), glTF lights and cameras |
| FBX | ✅ | ✅ | ✅ | ✅ | ⬜ | The importer files `.fbx` under `assets/models` (`editor_import.cpp:78`), but nothing can load it |
| OBJ | ✅ | ✅ | ✅ | ✅ | ⬜ | Same as FBX: accepted, then can't be opened |
| Blender files directly | ✅ | ✅ | 🔌 | ⬜ | ⬜ | |
| PNG/JPG/TGA/BMP images | ✅ | ✅ | ✅ | ✅ | ✅ | stb_image (`assets.cpp:81`), mipmaps, anisotropy |
| HDR/EXR images (float) | ✅ | ✅ | ✅ | ✅ | ⬜ | Decoded as 8-bit only (`stbi_load`), although the importer accepts `.hdr` (`editor_import.cpp:79`) |
| GPU-compressed textures (BCn, KTX2, Basis) | ✅ | ✅ | ✅ | ✅ | ⬜ | Every texture is uncompressed RGBA8: 4–8× the video memory. `.ktx2` is accepted by the importer but has no loader |
| Audio WAV/OGG/MP3/FLAC | ✅ | ✅ | ✅ | ✅ | ✅ | `audio.cpp:620`; long files stream |
| Fonts TTF/OTF | ✅ | ✅ | ✅ | ✅ | ✅ | FreeType through RmlUi |
| Voxel models (.vox) | 🔌 | 🔌 | 🔌 | ⬜ | ✅ | Import and export (`voxel_io.cpp`, `voxel.import` `voxel_tools.cpp:725`). MATL/layers: Known gap D |
| Sprite sheets (Aseprite) | ✅ | ✅ | 🔶 | ⬜ | ✅ | `twod.h` |
| Heightmaps (16-bit PNG/RAW) | ✅ | ✅ | ✅ | ✅ | ✅ | `heightmap.cpp` |
| Tiled / LDtk maps | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | |
| Hot reload on save | ✅ | ✅ | ✅ | ✅ | ✅ | Models, textures, shaders, data, scripts, UI |
| Loading on worker threads | ✅ | ✅ | ✅ | ✅ | ✅ | Parse on jobs, upload on the main thread (ARCHITECTURE 9b) |
| Per-asset import settings (scale, axis, collision, LOD, compression) | ✅ | ✅ | ✅ | 🔶 | ⬜ | None. Auto-scaling of imported models is Known gap C |
| Automatic LOD generation | ✅ | ✅ | ✅ | ✅ | ⬜ | No mesh simplifier in the code |
| Collider generation from meshes | ✅ | ✅ | ✅ | ✅ | ⬜ | See group 9 |
| Tangent generation | ✅ | ✅ | ✅ | ✅ | ✅ | `assets.cpp:256` (MikkTSpace idea, not its exact splitting) |
| Stable asset IDs (move/rename keeps links) | ✅ | ✅ | ✅ | ⬜ | ⬜ | Components store file paths (`graphics.cpp:559`). Entities have GUIDs, assets don't |
| Find unused assets, dependencies | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Texture streaming | ⬜ | ✅ | ✅ | ✅ | ⬜ | Whole textures load at once |

### 4. Scene system

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Entities, hierarchy, components, enable/disable | ✅ | ✅ | ✅ | ✅ | ✅ | `scene.h:77-95` |
| One field description drives inspector, save, undo, network, scripts | 🔶 | 🔶 | ✅ | 🔶 | ✅ | `KFIELD` reflection (`scene.h:25-45`) |
| Text scenes (diff-friendly) and binary data | ✅ | ✅ | 🔶 | 🔶 | ✅ | JSON scenes (`scene.cpp:719`); msgpack for saves and the network (`worldstore.h:4`) |
| Format versions and migrations, stable IDs | ✅ | ✅ | ✅ | ✅ | ✅ | `kosmos.scene/2`, GUIDs, per-component versions (ARCHITECTURE 9aa) |
| Prefabs: save, spawn, drag in | ✅ | ✅ | ✅ | 🔶 | ✅ | `prefab.save/spawn` (`commands.cpp:269`), `scene.cpp:854` |
| Live prefabs (edit once, every copy updates) | ✅ | ✅ | ✅ | ⬜ | ⬜ | `PrefabLink` only records the file path (`scene.cpp:438-439`). Spawning copies the JSON with fresh ids (`scene.cpp:854-859`). Nothing re-applies a changed prefab |
| Per-instance overrides, apply/revert, nested prefabs, variants | ✅ | ✅ | ✅ | ⬜ | ⬜ | Matrix: "nested prefab overrides ⬜" |
| Events between objects (signals) | ✅ | ✅ | ✅ | ✅ | ✅ | `entity:send`, `events.on/emit` (`script.h`), `kit::send/on` (`kits.h:19`), contact, animation and UI events. No wiring of events in the inspector (minor) |
| Tags / groups on entities | ✅ | ✅ | ✅ | ✅ | ⬜ | An entity has a name, parent, components and `enabled` only (`scene.h:77-88`). Physics layers exist, tags don't |
| Additive loading, streaming without loading screens | ✅ | ✅ | ✅ | 🔶 | ✅ | StreamingManager with readiness holds (`streaming.cpp:255`, ARCHITECTURE 9aa) |
| Huge worlds (doubles, floating origin) | 🔶 | 🔶 | ✅ | ⬜ | ✅ | Camera-relative doubles; 3,058 km tested (Matrix) |
| World cells streamed in and out | 🔶 | 🔶 | ✅ | ⬜ | ✅ | `Streamed` entity cells in the world store. No HLOD (far proxies of cells) |
| Save games built in | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | Slots, autosave, quick save, thumbnails, hooks (`savegame.cpp:712`) |
| Camera as a scene object | ✅ | ✅ | ✅ | ✅ | 🔶 | `CameraRig` (`camera_rig.h:19`) and `Camera2D` exist. No plain Camera component (Known gap C) |
| Scene-wide look (sky, fog, grading) | ✅ | ✅ | ✅ | ✅ | ✅ | `Look`, `World`, `DayCycle`, `Atmosphere` components |

### 5. Scripting

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Native code with hot reload that keeps state | 🔶 | 🔶 | ✅ | ⬜ | ✅ | A game module per project, swapped in place; engine rebuild restarts into the session (ARCHITECTURE §2) |
| Scripting language with no compile step | ✅ | ✅ | ✅ | ✅ | ✅ | Luau (`script.h`): hot reload keeping `self`, sandbox, budgets, coroutines, timers |
| Script access to engine systems | ✅ | ✅ | ✅ | ✅ | ✅ | Scene, every component through reflection, input, physics, audio, terrain, files, JSON, kits (`script_libs.cpp:614-638`, `kit_lua.cpp:453-465`). UI, navigation and saves go through components or `run("command")` |
| Type checking and autocomplete | ✅ | ✅ | ✅ | ⬜ | ⬜ | No Luau analysis linked; no definitions file (Known gap C) |
| Script debugger (breakpoints, step, watch) | ✅ | ✅ | ✅ | ⬜ | ⬜ | Errors print file:line and a short stack only |
| Scripts that run in the editor (tools) | ✅ | ✅ | ✅ | ⬜ | ⬜ | Known gap C |
| Global scripts not tied to an entity | ✅ | ✅ | ✅ | ✅ | 🔶 | `events.on` works from any script, but an "autoload" script needs an entity (Known gap C) |
| Visual scripting | ⬜ | ✅ | ✅ | ⬜ | ⬜ | |
| Script cost measurement | ✅ | ✅ | ✅ | ⬜ | ✅ | `script.bench`, per-call budgets |

### 6. Rendering

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| PBR materials (metal/rough, normal, AO, emissive) | ✅ | ✅ | ✅ | ✅ | ✅ | `pbr.glsl`, ARCHITECTURE 9b |
| Advanced materials (clear coat, sheen, glass refraction, subsurface, anisotropy) | ✅ | ✅ | ✅ | ✅ | ⬜ | Only the water refracts |
| Many lights (clustered forward+) | ✅ | ✅ | ✅ | ✅ | ✅ | 16×9×24 clusters on the GPU (`render_pbr.cpp:234`) |
| Sun with cascaded shadows | ✅ | ✅ | ✅ | ✅ | ✅ | 4 cascades, texel-snapped, cached for terrain (`render_pbr.cpp:365`) |
| Spot-light shadows | ✅ | ✅ | ✅ | ✅ | ✅ | The 8 nearest (`graphics.cpp:578`) |
| Point-light shadows | ✅ | ✅ | ✅ | ✅ | ⬜ | "point: not yet" (`graphics.cpp:578`). Known gap B |
| Area lights | ✅ | 🔶 | ✅ | ⬜ | ⬜ | Light types: Directional, Point, Spot (`graphics.cpp:572`) |
| Soft and contact shadows | ✅ | ✅ | ✅ | ✅ | ✅ | Vogel PCF; contact shadows (`render.h:167`) |
| Physically based sky and atmosphere | ✅ | ✅ | ✅ | ✅ | ✅ | Hillaire LUT atmosphere, from the ground and from orbit (`render.h:157`) |
| HDRI panorama sky | ✅ | ✅ | ✅ | ✅ | ⬜ | Sky is procedural only |
| Ambient light and reflections from the sky (IBL) | ✅ | ✅ | ✅ | ✅ | ✅ | Captured sky cube + SH9 (`render.h:155`, `render_sky.cpp`) |
| Local reflection probes | ✅ | ✅ | ✅ | ✅ | ⬜ | Known gap B |
| Screen-space reflections | ✅ | ✅ | ✅ | ✅ | 🔶 | Water only (`water.h:30`) |
| Planar reflections, mirrors | 🔶 | 🔶 | ✅ | ✅ | ⬜ | |
| Real-time global illumination (bounce light) | ✅ | ✅ | ✅ | ✅ | ⬜ | Only AO and sky light. Caves still get sky light (Known gap B). Matrix: "real-time GI ⬜" |
| Baked lightmaps | ✅ | ✅ | ✅ | ✅ | ⬜ | |
| Ambient occlusion | ✅ | ✅ | ✅ | ✅ | ✅ | GTAO at half resolution (`render_ao.cpp`, `render.h:163`) |
| Height and distance fog | ✅ | ✅ | ✅ | ✅ | ✅ | `Look` height fog (`render_look.cpp:364`), aerial perspective |
| Volumetric fog, light shafts from any light, fog volumes | ✅ | 🔶 | ✅ | ✅ | 🔶 | Sun rays only, in screen space (`render.h:170`) |
| Volumetric clouds | 🔌 | 🔶 | ✅ | ✅ | ✅ | Planet shell and flat layer, cloud shadows (`vfx_clouds.cpp`) |
| Bloom, auto exposure, ACES/AgX, colour grading LUT, vignette, lens flare | ✅ | ✅ | ✅ | ✅ | ✅ | `render.h:145-175` |
| Depth of field | ✅ | ✅ | ✅ | ✅ | ⬜ | |
| Motion blur | ⬜ | ✅ | ✅ | ✅ | ⬜ | Rain streaks only |
| Chromatic aberration, film grain, lens dirt | 🔶 | ✅ | ✅ | ✅ | ⬜ | |
| TAA and FXAA | ✅ | ✅ | ✅ | ✅ | ✅ | `render_taa.cpp:57` |
| MSAA | ✅ | ✅ | ✅ | ✅ | ⬜ | Minor: TAA covers it |
| Upscaling and dynamic resolution | ✅ | ✅ | ✅ | ✅ | ✅ | FSR1 + GPU-time-driven resolution (`render.h:160-162`). FSR2/DLSS ⬜ |
| HDR display output | ✅ | ✅ | ✅ | ✅ | ⬜ | |
| Decals | ✅ | ✅ | ✅ | ✅ | ✅ | `Decal` (`vfx_decals.cpp:196`). No normal-mapped decals, no "receive decals" mask (Known gap B) |
| GPU particles | ✅ | ✅ | ✅ | ✅ | ✅ | 1M particles, curves, depth collisions, trails (`vfx.h`). Sub-emitters ⬜ (Known gap B) |
| Instancing | ✅ | ✅ | ✅ | ✅ | ✅ | Per (model, node) batches; 10k skinned foxes in 7 ms (ARCHITECTURE 9b) |
| Model levels of detail (LOD) and impostors | ✅ | ✅ | ✅ | ✅ | ⬜ | glTF models draw at full detail at any distance. Only procedural trees/rocks have a near/far mesh (`world.h:41`). Terrain has its own octree LOD |
| Frustum culling | ✅ | ✅ | ✅ | ✅ | ✅ | `render_pbr.cpp:255-276` |
| Occlusion culling | ✅ | ✅ | ✅ | ✅ | 🔶 | Terrain horizon culling only. GPU Hi-Z: Known gap B |
| Extra cameras rendering to a texture (minimap, security screen, portal, picture-in-picture) | ✅ | ✅ | ✅ | ✅ | ⬜ | Only world-space UI panels render to textures |
| Split-screen | ✅ | ✅ | ✅ | ⬜ | ✅ | Up to 4 local players (ARCHITECTURE §8) |
| Orthographic 3D camera | ✅ | ✅ | ✅ | ✅ | ✅ | `render.h:24` |
| Custom shader per material | ✅ | ✅ | ✅ | ✅ | ⬜ | Models always use `pbr.glsl`. A game can only edit the engine's shared shaders |
| Shader hot reload with errors | ✅ | ✅ | ✅ | ✅ | ✅ | Old program keeps running on error. Exact lines through includes: Known gap C |
| Transparency | ✅ | ✅ | ✅ | ✅ | ✅ | Sorted per instance (`render_pbr.cpp:599-620`) |
| Toon / outline styles | ✅ | 🔌 | 🔶 | ✅ | ⬜ | Minor |
| Debug views (normals, albedo, AO, LOD, light count, cascades), wireframe | ✅ | ✅ | ✅ | ✅ | ✅ | `render.h:126-129`, `render.view` (`commands.cpp:132`) |
| Terrain at scale | 🔌 | ✅ | ✅ | ✅ | ✅ | Voxel planets, flat worlds, caves, textured triplanar (ARCHITECTURE 9v) |
| Ocean and water | 🔌 | 🔶 | ✅ | ✅ | ✅ | FFT ocean, buoyancy that follows waves, rivers, underwater (ARCHITECTURE 9x) |
| Foliage with wind | 🔌 | ✅ | ✅ | ✅ | ✅ | Scatter layers + shared wind field |
| VR / AR (OpenXR) | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Ray/path tracing | ⬜ | ✅ | ✅ | ✅ | ⬜ | Not a basic |
| Graphics API | ✅ | ✅ | ✅ | ✅ | 🔶 | OpenGL 4.5 only. Fine on Linux and Windows; blocks macOS, consoles, mobile. Vulkan is ROADMAP phase E |

### 7. 2D

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Sprites, sorting layers, y-sort, parallax | ✅ | ✅ | 🔶 | 🔶 | ✅ | `twod.cpp:711-727` |
| Flipbook animation | ✅ | ✅ | ✅ | 🔶 | ✅ | `SpriteAnimator` with Aseprite atlases |
| Tilemaps (autotiling, dig/place, collision) | ✅ | ✅ | 🔶 | ⬜ | ✅ | `twod.h:13-15` |
| 2D camera (follow, limits, pixel-perfect) | ✅ | ✅ | 🔶 | ⬜ | ✅ | `twod.cpp:752-760` |
| 2D lights with normal maps | ✅ | ✅ | ⬜ | ⬜ | ✅ | `twod.cpp:766` |
| 2D shadows | ✅ | ✅ | ⬜ | ⬜ | ⬜ | Known gap C |
| 2D physics (bodies, joints, sensors) | ✅ | ✅ | 🔶 | ⬜ | ✅ | Box2D v3 (`twod_physics.cpp:135`) |
| Polygon and edge-chain colliders | ✅ | ✅ | 🔶 | ⬜ | ⬜ | Collider2D: Box, Circle, Capsule only (`twod.cpp:784`) |
| One-way platforms | ✅ | ✅ | 🔶 | ⬜ | ⬜ | Known gap C |
| Platformer controller | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | `Platformer2D`: coyote time, jump buffer, variable jump |
| 2D skeletal animation (bones on sprites) | ✅ | ✅ | ⬜ | ⬜ | ⬜ | |
| Lines and filled polygons | ✅ | ✅ | ⬜ | ✅ | ⬜ | Minor |
| 2D particles | ✅ | ✅ | 🔶 | ⬜ | 🔶 | Only the 3D particle system; not checked how it layers with the 2D pass |
| 2D navigation | ✅ | 🔌 | ⬜ | ⬜ | ⬜ | |
| Networked tile edits | 🔶 | 🔶 | ⬜ | ⬜ | ⬜ | Known gap C |

### 8. Animation

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Skeletal animation, GPU skinning, crossfade | ✅ | ✅ | ✅ | ✅ | ✅ | `assets.cpp:512-530`, ARCHITECTURE 9b |
| State machines, 1D/2D blend spaces, layers with masks, additive | ✅ | ✅ | ✅ | 🔶 | ✅ | `*.animgraph.json` (`anim_graph.cpp:1`, ARCHITECTURE 9m) |
| Animation events | ✅ | ✅ | ✅ | ⬜ | ✅ | To C++ and Luau |
| Root motion | ✅ | ✅ | ✅ | ✅ | ✅ | Apply or Velocity. Following the ground: Known gap A |
| IK (two-bone, foot, look-at, targets) | ✅ | 🔌 | ✅ | ✅ | ✅ | `anim_internal.h:184`, `anim_ik.cpp` |
| Ragdolls | ✅ | 🔶 | ✅ | ✅ | ✅ | Built from the skin, blend back (`anim_ragdoll.cpp`) |
| Powered/partial ragdolls (hit reactions) | 🔶 | 🔌 | ✅ | ⬜ | ⬜ | Known gap A |
| Spring bones (hair, tails, capes) | ✅ | 🔌 | ✅ | ✅ | ✅ | `anim_spring.cpp` (Godot port), in the wind |
| Retargeting between skeletons | ✅ | ✅ | ✅ | ✅ | ⬜ | Known gap A |
| Blend shapes / morph targets (faces, lip-sync, body sliders) | ✅ | ✅ | ✅ | ✅ | ⬜ | "morph target weights: not supported" (`assets.cpp:524`); target meshes aren't read either |
| Keyframe animation of any property (doors, lifts, lights, materials, UI) | ✅ | ✅ | ✅ | 🔶 | ⬜ | Clips drive bones only (translation, rotation, scale) |
| Tweens from code ("move this there over 0.5 s") | ✅ | 🔌 | ✅ | ⬜ | ⬜ | Luau has timers and coroutines only (`script.h`) |
| Cutscene timeline / sequencer (cameras, clips, audio, events on tracks) | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Animation curve editor | ✅ | ✅ | ✅ | ⬜ | ⬜ | The Animation panel's timeline shows clips and event markers only (`anim_editor.cpp:2`) |
| Animation on a dedicated server (no GPU) | ✅ | ✅ | ✅ | ⬜ | ⬜ | Known gap A |
| Procedural walking for generated creatures | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | Gait generator, springs, lean, look (ARCHITECTURE 9y) |

### 9. Physics

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Rigid bodies (static, kinematic, dynamic) | ✅ | ✅ | ✅ | ✅ | ✅ | Jolt (`scene.cpp:411-418`, `physics.h`) |
| Primitive shapes | ✅ | ✅ | ✅ | ✅ | 🔶 | RigidBody: Box, Sphere, Capsule only (`scene.cpp:411`). No cylinder, no compound built from child shapes |
| Mesh and convex colliders for imported models | ✅ | ✅ | ✅ | ✅ | ⬜ | `makeMeshShape` is used only by terrain, voxel grids and splines (`planet.cpp:700`, `voxel_runtime.cpp:108`, `spline.cpp:673`). A glTF building, rock or car body can only get a box, sphere or capsule. No convex hull |
| Terrain and voxel colliders | ✅ | ✅ | ✅ | ✅ | ✅ | LOD0 chunk meshes = what is drawn (ARCHITECTURE §7) |
| Character controller | ✅ | ✅ | ✅ | ✅ | ✅ | Coyote time, crouch/crawl, ladders, swimming, moving platforms, walks round planets (`physics_character.cpp`) |
| Vehicles | 🔶 | 🔌 | ✅ | ✅ | ✅ | Wheeled, bikes, tracked, hovercraft, VTOL, trailers, network driving (`physics_vehicle.cpp`, `vehicle_kinds.cpp`) |
| Joints (motors, limits, breakable) | ✅ | ✅ | ✅ | ✅ | ✅ | Fixed, point, hinge, slider, distance, cone (`physics.h:9-10`) |
| Triggers and contact events | ✅ | ✅ | ✅ | ✅ | ✅ | Begin/End/Hit/TriggerEnter/Exit/JointBreak to C++ and Luau |
| Layers and collision masks | ✅ | ✅ | ✅ | ✅ | ✅ | `physics.h` |
| Queries (rays, shape casts, overlaps) | ✅ | ✅ | ✅ | ✅ | ✅ | `physics.ray` (`physics_components.cpp:786`), Luau `physics.*` |
| Surface materials (friction, grip, sounds) | ✅ | ✅ | ✅ | ✅ | ✅ | Per voxel material from `data/materials.json` |
| Smooth drawing between physics steps | ✅ | ✅ | ✅ | ⬜ | ✅ | `physics.h:331-333` |
| Continuous collision for fast objects | ✅ | ✅ | ✅ | ✅ | 🔶 | Only ragdoll limbs (`physics.cpp:953`). No switch on RigidBody (bullets, fast balls) |
| Ragdolls | ✅ | ✅ | ✅ | ✅ | ✅ | See group 8 |
| Soft bodies, cloth, ropes | ✅ | ✅ | ✅ | ✅ | 🔄 | Branch `vdamage` (commit `1c459c7`) |
| Vehicle damage, deformation | ⬜ | ⬜ | ✅ | ⬜ | 🔄 | Branch `vdamage` (commit `8d9adaa`) |
| Destruction | ⬜ | 🔌 | ✅ | ⬜ | ✅ | Voxel grids split into falling pieces (`voxel_destruct.cpp`). Fracturing ordinary meshes ⬜ |
| Buoyancy, explosions pushing bodies | 🔶 | 🔌 | ✅ | ⬜ | ✅ | Water volumes and waves; `health.explode` with impulse (`kit_lua.cpp:8`) |
| Physics debug drawing | ✅ | ✅ | ✅ | ✅ | ✅ | `physics.debug` |

### 10. Audio

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| 2D and 3D sounds, falloff, doppler | ✅ | ✅ | ✅ | ✅ | ✅ | miniaudio, 128 voices (ARCHITECTURE 9c) |
| Buses, mixer, ducking, limiter | ✅ | ✅ | ✅ | 🔶 | ✅ | `data/audio/buses.json` |
| Effects per bus or sound | ✅ | ✅ | ✅ | 🔶 | ✅ | Reverb, EQ, filters, compressor, delay, chorus, phaser, distortion (`audio_fx.cpp`, Godot ports) |
| Streaming music | ✅ | ✅ | ✅ | ✅ | ✅ | Files over 8 MB stream |
| Reverb zones, automatic room sound, occlusion | 🔶 | 🔌 | ✅ | 🔶 | ✅ | Enclosure rays, early reflections, wall thickness (`audio_env.cpp`) |
| Interactive music (beat sync, layers, stingers) | 🔶 | 🔌 | ✅ | ⬜ | ✅ | AdaptiveMusic, intensity layers (ARCHITECTURE 9z) |
| Procedural sound | 🔶 | 🔶 | ✅ | ⬜ | ✅ | Synth with 714 recipe sounds, composer, engines/tyres/wind/rain synthesised |
| Random variations, random pitch, no repeats | ✅ | 🔌 | ✅ | ⬜ | 🔶 | Footsteps only (`audio_test.cpp:5`). `audio.play` takes one clip |
| HRTF / binaural 3D | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | Steam Audio was planned (ROADMAP phase 0b B) |
| Surround 5.1/7.1 output | ✅ | ✅ | ✅ | ✅ | ⬜ | The device is opened as stereo (`audio.cpp:1043`) |
| Microphone input, voice chat | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Text-to-speech | ✅ | ⬜ | 🔶 | ⬜ | ⬜ | |
| Record the mix | ✅ | 🔶 | ✅ | ⬜ | ✅ | `audio.capture` (`audio_scene.cpp:263`) |

### 11. UI

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Game UI toolkit (layout, styles, widgets) | ✅ | ✅ | ✅ | 🔶 | ✅ | RmlUi: HTML/CSS-like, flexbox (`ui.cpp:484`) |
| Data binding | 🔶 | ✅ | ✅ | ⬜ | ✅ | RmlUi data models, `ui::setVar` |
| Fonts, rich text | ✅ | ✅ | ✅ | ✅ | ✅ | FreeType; Roboto and Noto Sans Mono bundled. SDF fonts ⬜ (minor) |
| Complex scripts (Arabic, Hindi), right-to-left | ✅ | ✅ | ✅ | ⬜ | ⬜ | No HarfBuzz (Known gap C) |
| Gamepad navigation, on-screen keyboard, button glyphs | ✅ | 🔶 | 🔶 | ⬜ | ✅ | `ui_shell.cpp`, `options.h`. Glyphs are drawn by code (icons ⬜, Matrix) |
| World-space UI panels | ✅ | ✅ | ✅ | ⬜ | ✅ | `UIDocument.worldSpace` (`ui_editor.cpp:394`), clickable with crosshair |
| Per-player UI in split-screen | 🔶 | 🔶 | ✅ | ⬜ | ✅ | |
| Ready-made title, load, pause, options, multiplayer, credits screens | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | `data/ui/shell/*.rml`, overridable per project |
| UI animations and transitions | ✅ | ✅ | ✅ | ⬜ | ✅ | RmlUi transitions and keyframes (library feature; not tested here) |
| UI sounds (hover/click) | 🔶 | 🔶 | ✅ | ⬜ | 🔶 | `audio.ui(clip)` from code; nothing automatic (Known gap C) |
| Scales with resolution | ✅ | ✅ | ✅ | ✅ | ✅ | Scales with view height; player UI scale setting |
| Debug UI for tools (immediate mode) | 🔶 | 🔶 | ✅ | ✅ | ✅ | Dear ImGui is available to game code |

### 12. Input

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Named actions for keys, mouse, pads | ✅ | ✅ | ✅ | 🔶 | ✅ | `data/input.json` + project override |
| Rebinding by the player | 🔶 | ✅ | ✅ | ⬜ | ✅ | Press-to-bind, clash warnings, per project (ARCHITECTURE 9s) |
| Gamepads (up to 8), rumble, Xbox/PS/Nintendo labels | ✅ | ✅ | ✅ | ✅ | ✅ | `platform.cpp:117`; setup wizard for unknown pads |
| Dead zones, curves, hold/toggle/double-tap | ✅ | ✅ | ✅ | ⬜ | ✅ | In code; the Input panel lacks the mode UI (Known gap C) |
| Local multiplayer (split-screen players join with Start) | ✅ | ✅ | ✅ | ⬜ | ✅ | ARCHITECTURE 9k |
| Mouse capture | ✅ | ✅ | ✅ | ✅ | ✅ | `platform.cpp:161` |
| Custom mouse cursors | ✅ | ✅ | ✅ | ✅ | ⬜ | |
| Text input | ✅ | ✅ | ✅ | ✅ | ✅ | `SDL_TEXTINPUT` (`platform.cpp:354`) |
| IME for Chinese/Japanese/Korean typing | ✅ | ✅ | ✅ | ⬜ | ⬜ | No `SDL_TEXTEDITING` handling |
| Touch screens | ✅ | ✅ | ✅ | ✅ | ⬜ | No `SDL_FINGER` handling |
| Gyro/motion sensors, pad LEDs | ✅ | ✅ | 🔶 | ✅ | ⬜ | |
| Steering wheels, flight sticks | 🔶 | ✅ | ✅ | ⬜ | 🔶 | The pad wizard maps unknown joysticks (`platform.h:68`); no wheel force feedback |
| Virtual input for tests | 🔶 | ✅ | ✅ | ⬜ | ✅ | `input.*`, virtual gamepad `input.vpad` |

### 13. Navigation and AI

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Navmesh built at runtime, rebuilt on edits | ✅ | ✅ | ✅ | ⬜ | ✅ | Recast/Detour tiles on jobs (`nav.cpp`, ARCHITECTURE 9f) |
| Crowds with avoidance | ✅ | ✅ | ✅ | ⬜ | ✅ | DetourCrowd (`agents.cpp:85`) |
| Path, ray and random-point queries | ✅ | ✅ | ✅ | 🔶 | ✅ | `nav.h`, `nav.goto` (`agents.cpp:879`) |
| Navigation on planets | – | – | – | – | 🔶 | Long trips across regions can fail (ARCHITECTURE 9f "Limits") |
| Jump, ladder and door links | ✅ | ✅ | ✅ | ⬜ | ⬜ | "no jump/ladder links" (ARCHITECTURE 9f) |
| Several agent sizes | ✅ | ✅ | ✅ | ⬜ | ⬜ | "one agent size per world" (ARCHITECTURE 9f) |
| Moving obstacles | ✅ | ✅ | ✅ | ⬜ | 🔶 | Static/kinematic bodies are baked in; agents don't push or get pushed by bodies |
| Navmesh on big building grids | – | – | – | – | ⬜ | Known gap D |
| 2D navigation, grid A* | ✅ | 🔌 | 🔶 | ⬜ | ⬜ | |
| Behaviour trees | 🔌 | 🔌 | ✅ | ⬜ | ✅ | BehaviorTree.CPP brains with Kosmos and Luau nodes (`kit_brain.cpp:31`) |
| Perception (sight, hearing, memory, factions) | ⬜ | ⬜ | ✅ | ⬜ | ✅ | Spatial index and budget: Known gap A |
| Dialogue and quests | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | Matrix: RPG kit dialogue/quests ⬜ (no engine ships these built in, so not a parity gap) |

### 14. Networking

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Replication (snapshots, field changes, spawn/destroy) | ✅ | ✅ | ✅ | ⬜ | ✅ | `net_repl.cpp`, ARCHITECTURE 9e |
| Remote calls (RPCs) | ✅ | ✅ | ✅ | ⬜ | ✅ | `net_rpc.cpp` |
| Client prediction, lag compensation | ⬜ | 🔶 | ✅ | ⬜ | ✅ | `net_predict.cpp`, `net_lagcomp.cpp` |
| Interest management, bandwidth budget | 🔶 | 🔶 | ✅ | ⬜ | ✅ | Torque-style scoping (`net_scope.cpp`) |
| Dedicated server | ✅ | ✅ | ✅ | ⬜ | ✅ | `--server` |
| LAN discovery, UPnP, relay fallback, firewall help | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | `net_connect.cpp`, `net.host` (`net.cpp:1113`) |
| HTTP(S) requests from game code | ✅ | ✅ | ✅ | ⬜ | ⬜ | Only a `curl` call to find the public address (`net_connect.cpp:955`) |
| WebSockets, WebRTC | ✅ | 🔌 | ✅ | ⬜ | ⬜ | |
| Voice chat | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | |
| Internet server list, lobbies, matchmaking | 🔌 | ✅ | ✅ | ⬜ | ⬜ | LAN list and direct address only |
| Steam / Epic networking | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | |
| MMO stack (zones, database, login) | ⬜ | 🔶 | 🔶 | ⬜ | ⬜ | Matrix |
| Admin tools (kick, ban, permissions) | 🔶 | 🔶 | ✅ | ⬜ | 🔶 | Password, max players, MOTD exist; ban/op lists: Known gap D |
| Server authority over health and inventory | – | – | ✅ | ⬜ | 🔶 | Clients still own their player's health/inventory (Known gap D) |
| Network statistics | ✅ | ✅ | ✅ | ⬜ | 🔶 | Network panel; per-message-type stats: Known gap D |

### 15. Localisation

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| String tables, `tr()`, live language switch | ✅ | ✅ | ✅ | 🔶 | ✅ | `ui::tr`, `data/lang`, per project |
| Shipped translations of engine/shell text | ✅ | ✅ | ✅ | 🔶 | 🔶 | `en.json` 255 lines; `de/fr/es.json` 9 lines each (Known gap C) |
| Plurals, gender, context | ✅ | ✅ | ✅ | ⬜ | ⬜ | `tr` only fills `{name}` tokens (`ui.cpp`) |
| Translator file formats (CSV, gettext PO) | ✅ | ✅ | ✅ | ⬜ | ⬜ | JSON only |
| Right-to-left and complex scripts | ✅ | ✅ | ✅ | ⬜ | ⬜ | Known gap C |
| Fonts for Chinese/Japanese/Korean, font fallback | ✅ | ✅ | ✅ | ⬜ | ⬜ | Only Roboto and Noto Sans Mono bundled |
| Pseudo-localisation for testing | ✅ | ✅ | ✅ | ⬜ | ⬜ | Minor |
| Editor in other languages | ✅ | ✅ | ✅ | ✅ | ⬜ | |

### 16. Accessibility

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Remap every control; full controller support | 🔶 | ✅ | ✅ | ⬜ | ✅ | Owner's rule, done (ARCHITECTURE 9s) |
| Subtitles/captions (speaker, size, background) | 🔶 | ⬜ | 🔶 | ⬜ | ✅ | `access.subtitles/captionSize/captionBackground` in `data/settings_schema.json` |
| Colour-blind filters, text size | ⬜ | ⬜ | ✅ | ⬜ | ✅ | `access.colourFilter/textScale` |
| Hold → toggle | ✅ | ✅ | ✅ | ⬜ | ✅ | `access.modes` |
| On-screen keyboard | ✅ | 🔶 | 🔶 | ⬜ | ✅ | |
| Turn off camera shake, bob, FOV kick | – | – | – | – | 🔶 | CameraRig has the settings; not on the Options screen (Known gap E) |
| Screen reader for menus | ✅ | 🔶 | 🔶 | ⬜ | ⬜ | |
| Text-to-speech | ✅ | ⬜ | 🔶 | ⬜ | ⬜ | |
| High contrast, reduced motion presets | ⬜ | ⬜ | 🔶 | ⬜ | ⬜ | Minor |

### 17. Profiling and debugging

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| CPU profiler per system, with history | ✅ | ✅ | ✅ | ✅ | ✅ | `KPROFILE` (`core.h:172`), Profiler panel, `profile.start` (`editor_profiler.cpp:198`) |
| GPU time per pass | ✅ | ✅ | ✅ | ✅ | ✅ | `render.passes` (`render_look.cpp:370`) |
| Trace export (Chrome/Perfetto), Tracy | ✅ | 🔶 | ✅ | ⬜ | 🔶 | Chrome trace yes; Tracy not added (ROADMAP phase 0b A) |
| Renderer CPU breakdown | ✅ | ✅ | ✅ | ✅ | ⬜ | Matrix |
| Debug drawing (lines, physics, navmesh) | ✅ | ✅ | ✅ | ✅ | ✅ | `physics.debug`, `nav.debug` |
| Render debug views | ✅ | ✅ | ✅ | ✅ | ✅ | See group 6 |
| Frame debugger (step through draw calls) | 🔶 | ✅ | ✅ | ⬜ | ⬜ | RenderDoc can attach from outside |
| Memory profiler (RAM and VRAM per system) | 🔶 | ✅ | ✅ | ⬜ | ⬜ | |
| Script debugger | ✅ | ✅ | ✅ | ⬜ | ⬜ | See group 5 |
| Log, console, crash reports with backtrace | ✅ | ✅ | ✅ | ✅ | ✅ | `crash.h:4`, restore offered on restart |
| Graphics driver errors shown | ✅ | ✅ | ✅ | ✅ | ✅ | GL debug output (`platform.cpp:80`) → Problems |
| UI debugger | ✅ | ✅ | ✅ | ⬜ | ✅ | `ui.debug` (`ui_editor.cpp:140`) |
| Inspect a running game remotely | ✅ | ✅ | ✅ | ⬜ | ✅ | Live API on every instance, incl. `--game` and `--server` |

### 18. Testing

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Scripted playtests driving the real game | 🔌 | 🔌 | ✅ | ⬜ | ✅ | `test.run` (`test_script.cpp:1,201`): keys, pad, mouse, expectations, screenshots |
| Built-in scenario tests | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | `feel.test`, `audio.test`, `voxel.selftest/test`, `water.check`, `env.gpucheck`, `crash.test` |
| Benchmarks | 🔶 | 🔶 | ✅ | ⬜ | ✅ | `terrain.bench`, `voxel.bench`, `twod.bench`, `script.bench`, `audio.bench` |
| Headless runs, smoke flags | ✅ | ✅ | ✅ | ⬜ | ✅ | `tools/headless.sh`, `--smoke-frames/--smoke-shot` |
| UI regression scripts | 🔌 | 🔶 | ✅ | ⬜ | ✅ | `tools/ui_test.sh`, `tools/options_test.sh` |
| Unit tests for code (C++/Luau) | 🔌 | ✅ | ✅ | 🔶 | ⬜ | No test framework; CMake defines no tests |
| A saved regression suite run on demand | 🔌 | ✅ | ✅ | 🔶 | ⬜ | No test files are kept in the repository; tests are run ad hoc by agents |
| Test runner in the editor | 🔌 | ✅ | ✅ | ⬜ | ⬜ | |

### 19. Platform services

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Steam (achievements, stats, overlay, rich presence, Workshop) | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | Nothing in the code |
| Epic Online Services, GOG Galaxy | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | |
| A store-neutral achievements/stats API | ⬜ | 🔶 | ✅ | ⬜ | ⬜ | |
| Cloud saves | 🔌 | ✅ | ✅ | ⬜ | ⬜ | Manual zip backup/import only (`save.import`, `savegame.cpp:768`) |

### 20. Video

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Video playback (intros, cutscenes, in-world screens) | ✅ | ✅ | ✅ | ✅ | ⬜ | No decoder in the code |
| Record gameplay to a video file | ✅ | ✅ | ✅ | ⬜ | ⬜ | Screenshots (`commands.cpp:103`) and `audio.capture` exist |

### 21. Modding, plugins, packages

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| Native code per game, hot-swapped | 🔶 | 🔶 | ✅ | ⬜ | ✅ | `projects/<p>/game/*.cpp` → `libgame_<p>.so` |
| Engine plugins / add-ons (drop in components, panels, tools) | ✅ | ✅ | ✅ | ⬜ | 🔶 | Only through a project's own game module |
| Package manager / asset library | ✅ | ✅ | ✅ | ⬜ | ⬜ | |
| Player mods (extra content and scripts, sandboxed) | ✅ | 🔶 | ✅ | 🔶 | ⬜ | ROADMAP "Later". The Luau sandbox is a good base |
| DLC / content packs | ✅ | ✅ | ✅ | ⬜ | ⬜ | No pack files (see group 1) |
| Steam Workshop / mod.io | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | |

### 22. Documentation and learning

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| User manual | ✅ | ✅ | ✅ | 🔶 | 🔶 | 6 pages, 282 lines (`docs/manual`) |
| Built-in help and API reference | ✅ | ✅ | ✅ | 🔶 | ✅ | Help viewer + live reference generated from components, commands, actions and the Luau API (`editor_help.cpp`) |
| Scripting reference | ✅ | ✅ | ✅ | ✅ | ✅ | Top of `script.h`, `docs/manual/scripting-luau.md` |
| C++ API documentation | ✅ | ✅ | ✅ | ✅ | 🔶 | Header comments only (`kosmos.h` and friends) |
| Step-by-step tutorials | ✅ | ✅ | ✅ | ⬜ | 🔶 | Genre templates with self-ticking checklists (`data/templates`); no written tutorials |
| Example projects and demo scenes | ✅ | ✅ | ✅ | ✅ | ✅ | `projects/kosmos`, `sandbox`, `sandbox2d`; `projects/sandbox/scenes/*.json`; 9 example scripts |
| Troubleshooting guide | ✅ | ✅ | ✅ | ✅ | ✅ | `docs/manual/troubleshooting.md` |

### 23. Build automation and CI

| Capability | Godot | Unity | Unreal | Wicked | Kosmos | Evidence / what's missing |
|---|---|---|---|---|---|---|
| One-command build | ✅ | ✅ | ✅ | ✅ | ✅ | CMake + Ninja; new engine files need no CMake edit |
| Continuous integration (build + tests on every commit) | ✅ | ✅ | ✅ | ✅ | ⬜ | No CI configuration in the repository |
| Release builds for several platforms from one machine | ✅ | ✅ | ✅ | 🔶 | ⬜ | |
| Launcher / updater for released games | ⬜ | 🔶 | 🔶 | ⬜ | ⬜ | ROADMAP "Later" |

---

## Engine or game content?

Only engine capabilities are counted above. Some things look like engine features but are really content, and the
other way round:

| Thing | Engine or content | Kosmos |
|---|---|---|
| Which ores, rocks, soils a planet has | Content (data) | `data/materials.json` is data-driven ✅ |
| Whether a game can define strata by depth, ore veins, cave kinds, core and mantle, biomes | **Engine** | 🔶 The generator is one fixed design with parameters (`PlanetParams`, `planet.cpp`); digging stops at a fixed floor. Data-driven generator, dig to the core, space scale per project: ROADMAP Known gaps **G** |
| Item list, recipes, stats, status effects | Content | Data files (`data/items`, `data/recipes`, `data/stats.json`) ✅ |
| An item/crafting/health/stats system | Engine (kit) | ✅ `kit_*.cpp` |
| Creature body plans, flora forms | Engine generator + content seeds | ✅ `life_*.cpp` |
| Music styles, synth recipes | Content | `data/audio` ✅ |
| Dialogue, quests | Engine kit (other engines leave it to plugins) | ⬜ Matrix |
| Combat moves, guns, ammo | Engine kit | ⬜ Known gap D (combat and weapons kit) |
| Ships, jetpack, seamless planet/space travel | Engine | 🔄 branch `flight` |
| Star-to-star travel without a load | Engine | ⬜ Known gaps E (added in `6927d93`) |
| Genre templates, example scenes | Content | ✅ 6 templates |

---

## (c) Missing basics, ranked

Ranked by how much each one stops an ordinary engine user from making an ordinary game. Each line: what it is,
size, what to reuse (MIT/BSD/zlib/Apache only; GPL is ideas only), and whether it is already on a list.

1. **Colliders from model meshes.** A static mesh collider for level geometry (buildings, rocks, bridges), convex
   hulls for moving props, a cylinder shape, compound shapes from child colliders, a "generate collider" button and
   an option on import. Today an imported building can only be a box. **M.** Reuse: Jolt already has
   `MeshShape`/`ConvexHullShape` (MIT, vendored); V-HACD (BSD-3) or CoACD (MIT) to split concave props into hulls.
   Not on any list.
2. **Live prefabs.** Editing a prefab updates every copy; per-copy overrides with apply/revert; prefabs inside
   prefabs; variants. Today a prefab is a one-time stamp. **L.** Reuse: ideas from Godot scene instancing (MIT) and
   Lumix's prefab system (MIT, in `~/.cache/kosmos-ref/lumix`). Matrix (nested overrides).
3. **Windows build and export.** Most players are on Windows. **L.** Reuse: SDL2 (zlib) already covers windows,
   input and threads; reproc (MIT) for starting processes; replace `execv` and POSIX file calls. ROADMAP "Later".
4. **Property animation, tweens and a cutscene timeline.** Animate any field (a door's angle, a light's colour, a UI
   panel) with keyframes and curves; `tween(entity, "position", target, 0.5)` from Luau and C++; a timeline with
   camera, clip, audio and event tracks for cutscenes. **S** for tweens, **L** for the timeline and its editor.
   Reuse: Godot AnimationPlayer/Tween design (MIT); tweeny (MIT) for easing. Not on any list.
5. **Model LODs and impostors.** Automatic simplified meshes per model, distance switching with the existing
   `LodFade`, billboard impostors for far copies. Without it, scenes full of models get slow. **M.** Reuse:
   meshoptimizer (MIT) `meshopt_simplify`; Wicked's impostor system (MIT). Not on any list.
6. **Point-light shadows.** Lamps, torches and fires light through walls today. **M.** Reuse: Godot's shadow atlas
   and cube/dual-paraboloid code (MIT), Wicked `shadowHF.hlsli` (MIT). Known gap B.
7. **Blend shapes (morph targets).** Faces, lip-sync, muscle and damage shapes, character sliders. **M.** Reuse:
   cgltf already parses targets (MIT); Wicked's morph code (MIT). Not on any list.
8. **The common model and image formats.** FBX and OBJ (the importer already accepts them and then can't open
   them), float HDR/EXR images, Draco/meshopt glTF. **M.** Reuse: ufbx (MIT or public domain), tinyobjloader (MIT),
   stb_image float path (public domain/MIT), tinyexr (BSD-3), meshoptimizer decoder (MIT). Not on any list.
9. **Compressed textures.** BCn/KTX2 cut video memory 4–8× and load faster. **M.** Reuse: KTX-Software (Apache-2.0),
   basis_universal (Apache-2.0), bc7enc_rdo (MIT/public domain). ROADMAP phase 0b A mentions KTX2.
10. **Real release builds.** Pack data into one archive, leave out editor-only and unused files, compress, add a
    `--export` flag for scripts and CI, keep shader binaries. **M.** Reuse: miniz zip (MIT, vendored) or PhysFS
    (zlib) as a virtual file system. Not on any list.
11. **A Camera component and render-to-texture.** Extra cameras that draw into a texture: minimaps, security
    screens, rear-view mirrors, portals, picture-in-picture, item previews. **M.** Reuse: the existing per-view
    render path (each view is already offscreen). Camera component: Known gap C.
12. **Entity tags and groups.** "Find every enemy", "everything in group doors". **S.** Own code. Not on any list.
13. **Local reflection probes.** Shiny floors and metal indoors reflect the outdoor sky today. **M.** Reuse: Godot
    reflection probes with box projection (MIT), Filament IBL prefilter (Apache-2.0). Known gap B.
14. **Stable asset IDs and import settings.** Moving or renaming a file keeps every reference; per-asset scale,
    axis, collider, LOD and compression settings. **M.** Reuse: Godot's `.import` + UID design (MIT, ideas).
    Auto-scaling: Known gap C.
15. **Unit tests, a saved regression suite and CI.** Today tests run ad hoc and nothing runs on every commit. **M.**
    Reuse: doctest (MIT); keep `test.run` JSON files under a `tests/` folder; a local CI runner (Forgejo/GitHub
    Actions). Not on any list.
16. **Animation retargeting.** Use one animation set on many skeletons. **M.** Reuse: Godot's retargeting
    (MIT), Wicked's humanoid retarget (MIT). Known gap A.
17. **Real-time bounce light (GI).** Caves, rooms and ship interiors look flat or too bright. **XL.** Reuse: Wicked
    DDGI (MIT), Godot SSIL and SDFGI (MIT). Matrix ("real-time GI ⬜"); cave sky occlusion is Known gap B.
18. **Localisation that ships.** Real translations, plurals, PO/CSV import and export, CJK fonts with fallback,
    HarfBuzz text shaping and right-to-left. **M.** Reuse: HarfBuzz (MIT), SheenBidi (Apache-2.0), Noto CJK fonts
    (OFL). Translations and HarfBuzz: Known gap C.
19. **Camera post effects.** Depth of field, motion blur, chromatic aberration, film grain, lens dirt. **M.** Reuse:
    Godot and Wicked post shaders (MIT), Filament DOF (Apache-2.0). Not on any list.
20. **Custom shaders per material, and a material editor.** A `shader` field on MeshRenderer with a small material
    include API, material assets with texture slots; later a node graph. **L.** Reuse: Godot's shader-include
    design (MIT, ideas); imgui-node-editor (MIT) for the graph. Not on any list.
21. **Volumetric fog and light shafts from any light; fog volumes.** **M.** Reuse: Godot `volumetric_fog` (MIT),
    Wicked volumetric lights (MIT). Not on any list.
22. **Script debugger and Luau types.** Breakpoints, stepping, watches; type checking and autocomplete. **M.**
    Reuse: Luau's debug API and Analysis library (MIT), luau-lsp (MIT). Types: Known gap C.
23. **Steam integration.** Achievements, stats, cloud saves, rich presence, overlay, lobbies; behind a
    store-neutral API. **M.** Reuse: the Steamworks SDK (free to use, not open source; link it, don't copy it).
    Not on any list.
24. **Video playback.** Intro movies, cutscenes, TV screens in the world. **M.** Reuse: pl_mpeg (MIT) for the
    simplest path; dav1d (BSD-2) + libwebm (BSD-3) for AV1. Not on any list.
25. **Navigation completeness.** Jump/ladder/door links, several agent sizes, moving obstacles, long trips on
    planets, 2D navigation. **M–L.** Reuse: Recast/Detour (zlib, vendored) off-mesh connections and `dtTileCache`.
    Big grids: Known gap D; planets: Matrix.
26. **2D completeness.** Polygon and edge-chain colliders, one-way platforms, 2D shadows, 2D skeletal animation.
    **M.** Reuse: Box2D v3 polygons/chains (MIT, vendored); Godot's 2D shadow code (MIT). One-way and shadows:
    Known gap C.
27. **Input completeness.** Touch, gyro, pad LEDs, IME for Asian languages, custom cursors. **S.** Reuse: SDL2
    (zlib) has all of these. Not on any list.
28. **Sound variations and spatial audio.** Random clip/pitch containers with no repeats, HRTF, 5.1/7.1 output,
    microphone input. **M.** Reuse: miniaudio (MIT, vendored) for channels and capture; Steam Audio (Apache-2.0)
    for HRTF. Steam Audio: ROADMAP phase 0b B.
29. **Model occlusion culling (GPU Hi-Z).** Fewer wasted draws in towns and interiors. **M.** Reuse: Wicked and
    Godot occlusion code (MIT). Known gap B.
30. **Mods and an add-on system.** Mount mod folders/zips, sandboxed Luau, versioned add-ons, later a package
    browser. **L.** Reuse: PhysFS (zlib). ROADMAP "Later".
31. **Memory profiler and frame capture.** RAM/VRAM per system; capture a frame from the editor. **M.** Reuse:
    Tracy (BSD-3, also on the ROADMAP), RenderDoc in-app API header (MIT). Renderer CPU breakdown: Matrix.
32. **Accessibility beyond the basics.** Screen reader for menus, text-to-speech, camera-shake/bob switches on the
    Options screen, reduced motion. **M.** Reuse: AccessKit (MIT/Apache-2.0); Flite (BSD-like) for speech.
    Camera settings: Known gap E.
33. **Online services.** HTTP client for game code, an internet server list, lobbies, matchmaking, WebSocket.
    **M.** Reuse: cpp-httplib (MIT), IXWebSocket (BSD-3). MMO stack: Matrix.
34. **Advanced materials.** Clear coat (car paint), glass that refracts, sheen (cloth), subsurface (skin, leaves).
    **M.** Reuse: three.js shader chunks (MIT), Filament (Apache-2.0). Not on any list.
35. **Tutorials and a fuller manual.** "Make a platformer in 30 minutes", "your first multiplayer game". **M.** Own
    writing. Not on any list.
36. **Editor comforts.** Frame step, several viewports, measure tool, vertex snap, Bezier spline handles, a
    drag-and-drop UI designer, editor languages. **S each.** Own code. Bezier handles: Matrix.
37. **Continuous collision on any body.** Fast bullets and balls don't tunnel. **S.** Jolt `LinearCast` motion
    quality (MIT, vendored). Not on any list.
38. **HDR display output.** **M**, better done with a Vulkan backend. Not on any list.
39. **Baked lightmaps.** Matter less for procedural worlds, more for hand-built interiors. **L.** Reuse: xatlas
    (MIT) for UVs; Wicked's GPU lightmap baker (MIT). Not on any list.
40. **Mesh fracture** for non-voxel props (glass, crates, walls). **M.** Own Voronoi cutting (ideas from Unreal
    Chaos; GPL/proprietary code is ideas only). Voxel structural support: Known gap D.
41. **Voice chat.** **M.** Reuse: Opus (BSD-3), miniaudio capture (MIT). Not on any list.
42. **More platforms.** macOS, mobile, web, consoles, VR (OpenXR). **XL each**; most need a Vulkan or Metal
    backend first (ROADMAP phase E). Reuse: OpenXR SDK (Apache-2.0), MoltenVK (Apache-2.0).
43. **Visual scripting.** **XL.** Unity and Unreal have it, Godot dropped it. Reuse: imgui-node-editor (MIT).
    ROADMAP phase E.

Being built now and therefore not counted: soft bodies, cloth and ropes; vehicle damage and parts (`vdamage`);
jetpack, ships and seamless planet/space frames (`flight`); the Known gaps A–D fixes (polish agents).

---

## (d) Where Kosmos is already ahead

- **Working with AI agents.** A live API on every instance, an MCP server, a change feed, agent-tagged selective
  undo, and an engine rebuild that restarts the editor into the same session. None of the four has this.
- **C++ that hot-swaps with state kept.** Game code rebuilds in place without leaving Play. Unreal's Live Coding is
  closest; Unity and Godot reload scripts, not native modules.
- **Worlds at real scale.** Smooth voxel planets you can see from orbit and dig into, endless flat worlds with
  floating origin (3,058 km tested), Kepler orbits and a generated galaxy. Other engines need large plugins for
  any of this.
- **Voxels.** 2.5 cm micro-voxels by the million, ray-marched bricks, sharp dual contouring, and grids that break
  into falling pieces.
- **Procedural life.** Generated trees and creatures with skeletons, gaits and temperaments, spawned
  deterministically.
- **One physical environment.** A single wind field used by foliage, particles, clouds, hair, audio and flight;
  a deterministic weather simulation with seasons and fronts; snow and wetness that change grip.
- **Audio.** A synthesiser and composer, synthesised engines and weather, automatic room acoustics and occlusion,
  and adaptive music, all built in.
- **A finished player layer.** Title, load, pause, options, multiplayer and credits screens; press-to-bind
  rebinding and a pad wizard; split-screen with per-player menus; captions and colour-blind filters. Godot and
  Unity ship none of this ready-made.
- **Save games and streaming.** Slots, autosave, quick save and thumbnails; world folders with region files; no
  loading screens. Godot and Unity have no built-in save system.
- **Multiplayer out of the box.** Prediction, lag compensation, scoping, a dedicated server, UPnP and a relay
  fallback with plain-language help. Godot and Unity need extra work or services for most of this.
- **Gameplay kits.** Health with a damage pipeline, items, inventory, crafting, stats and effects, dice, AI
  brains with perception, interaction prompts; usable from C++ and Luau.
- **Vehicles and movement feel.** Cars, bikes, tanks, hovercraft and VTOL that drive round planets; a character
  controller with coyote time, crouch, ladders, swimming and moving platforms.

---

## What this audit could not settle

- Nothing was run, by instruction. Every status comes from reading code; "✅" means the code is there and the
  docs/LOG report it tested, not that this audit re-tested it.
- Whether an exported build runs on another Linux machine or a Steam Deck.
- How the 3D particle system layers with the 2D pass in a 2D game.
- Whether RmlUi transitions and animations work with Kosmos's patched GL renderer (the library supports them).
- How fast model-heavy scenes run without LODs and occlusion culling (not measured).
- The Unity and Unreal columns come from their published manual sections and general knowledge, not
  feature-by-feature checks. The Wicked column comes from its `features.txt`; where Wicked doesn't list a feature it
  is marked ⬜, which may undercount it. "–" means the row doesn't apply to that engine.
