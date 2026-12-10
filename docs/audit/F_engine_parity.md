# Audit F: Is Kosmos a full game engine yet?

Read-only audit, 2026-12-10, main at `6927d93` (soft bodies and vehicle damage re-checked after the `vdamage` merge, `09cd478`). Nothing was built or run. Every Kosmos status was checked in the code
(`engine/`, `shaders/`, `data/`, `tools/`, `projects/`), not only in the docs. Paths are relative to the Kosmos folder.

**Checklist sources.** Godot 4.7 "List of features"; Wicked Engine `features.txt` and README; Diligent Engine README;
the Unity 6.3 manual's sections; Unreal Engine 5's feature areas (MetaHuman left out). Out-of-the-box features of
other engines are folded into the same rows, grouped by capability (from general knowledge, not fetched): CryEngine,
O3DE, Stride, Flax, Unigine, Defold, Cocos Creator, PlayCanvas, Armory3D/UPBGE, Torque3D, Panda3D, Urho3D/RBFX,
Castle Engine, G3D; GameMaker, Construct, GDevelop, RPG Maker, Ren'Py, AGS, Solarus, Pixel Game Maker MV,
PICO-8/TIC-80, GB Studio, bitsy, Twine, M.U.G.E.N/Ikemen, OpenBOR; Luanti, Sauerbraten/Tesseract, Veloren, Voxlap,
Atomontage, Teardown; Raylib, SDL, SFML, MonoGame, LÖVE, Bevy, libGDX, Phaser, Three.js, Babylon.js, Heaps,
Ebitengine, DragonRuby; id Tech, Source 2, Frostbite, RE Engine, Decima, Creation Engine, RAGE.

**Columns**
- Go/Un/UE/Wi = Godot, Unity, Unreal, Wicked: ✅ built in · 🔶 limited · ⬜ none · 🔌 official package or common add-on · – not applicable.
- Kosmos: ✅ present and working · 🔶 partial · ⬜ missing · 🔄 being built by a running agent (not counted as missing).
- Who needs it: the owner's games **S** space voxel sandbox · **D** driving · **F** voxel FPS · **R** D&D RPG ·
  **M** MMO/online · **2** 2D; **O** other people's ideas (visual novels, point-and-click, fighting, platformers,
  RTS, puzzle, mobile...); **All**.
- Verdict for anything not ✅: **MUST** (a general engine is expected to have it) · **SHOULD** (valuable, after the
  musts) · **SKIP** (not worth building; the reason and what covers the need are given).
- "Gap X" = already in `docs/ROADMAP.md` Known gaps, group X. "Matrix" = the ROADMAP capability matrix. Running
  agents: polish A–D (Known gaps A–D), `flight` (jetpack, ships, seamless frames; being merged as this was written).
- Sizes, one agent: **S** ≈ 1 day · **M** ≈ 2–5 days · **L** ≈ 1–3 weeks · **XL** ≈ a month or more.

---

## (a) Verdict

**Not yet.** Kosmos is a strong engine for the owner's own games (voxel planets and flat worlds, survival, driving,
co-op and online, RPG systems, 2D platformers), and in several areas it is ahead of every engine on the list (live AI
collaboration, planets at real scale, voxel destruction, procedural life, weather and wind, procedural audio, a
ready-made player shell, saves, netcode). It is not yet a general-purpose engine that other people's ideas would fit
into. Everyday basics are missing: colliders from imported models, live prefabs, Windows (and every platform except
Linux), tweens, keyframe animation and a cutscene timeline, model LODs, point-light shadows, blend shapes, FBX/OBJ and
compressed textures, packed release builds, extra cameras rendering to textures, dialogue, and a test suite with CI.
None is a research problem; most are M-sized and reuse MIT/BSD/Apache code. Across 23 groups (289 rows):
**136 ✅, 37 🔶, 116 ⬜**. Of the 153 rows not done: **68 MUST, 74 SHOULD, 11 SKIP**. The 68 MUST rows group into
33 work items (section c); without the two XL items (GI, a new graphics backend) they come to roughly 4–6 agent-months.

---

## (b) Capability tables

### 1. Platforms and export
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Linux editor and game | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | The only platform built (`CMakeLists.txt`) |
| Headless dedicated server | ✅ | ✅ | ✅ | ⬜ | ✅ | M F | — | `kosmos --server`, no GPU (`net_server.cpp`) |
| Windows | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Restart (`execv`, `app.cpp:224`), run-in-window, crash handler, world store use POSIX. Never built |
| macOS | ✅ | ✅ | ✅ | ✅ | ⬜ | O | MUST | Apple stops at GL 4.1 (no compute): needs the backend in section (e) |
| Web browser (Cocos, PlayCanvas, Phaser, Three.js, Babylon, Raylib, libGDX, Bevy, Defold) | 🔶 | ✅ | ⬜ | ⬜ | ⬜ | O | SHOULD | Needs WebGPU; WebGL2 has no compute (section e) |
| Android / iOS (Defold, Cocos, libGDX) | ✅ | ✅ | ✅ | 🔶 | ⬜ | O | SHOULD | Needs Vulkan/GLES/Metal and touch |
| Consoles | 🔌 | ✅ | ✅ | ✅ | ⬜ | O | SKIP | For now: devkits and NDAs needed. Stay portable (section e) |
| Steam Deck | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Should run as a Linux build; never tested (S) |
| Release build (packed, stripped, compressed; `--export` flag; tiny exports like Defold) | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | `project.export` (`project.cpp:158-211`) copies loose files: all of `data/`, GLSL and Luau source, PNGs. No pack file, no stripping, export only via the live API |
| Store/installer packaging (AppImage, Flatpak, Steam depot) | 🔶 | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | |
| Graphics backend beyond OpenGL 4.5 | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Blocks macOS, mobile, web, consoles. Section (e) |

### 2. Editor and workflow
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Scene tree, reflection inspector, gizmos, snapping, multi-select, copy/paste | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `scene.h:25-45`, `editor_panels.cpp`, `editor_viewport.cpp:8,747` |
| Undo/redo, safe with people and agents together | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `editor_undo.cpp:1-14` |
| Play in editor, run in window, pause, time scale | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `commands.cpp:81,176` |
| Scene tabs, asset browser with thumbnails, drag-and-drop import | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `editor_extras.cpp:669,929`, `editor_import.cpp` |
| Code editor, IDE support, console, command palette | ✅ | 🔶 | ✅ | 🔶 | ✅ | All | — | 463 commands; `compile_commands.json` |
| Problems list, crash recovery | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | All | — | `editor_problems.cpp`, `crash.h` |
| Terrain and voxel sculpting, building tools (CryEngine, Torque3D, Unigine) | 🔌 | ✅ | ✅ | ✅ | ✅ | S D F | — | Terrain brushes, BuildTool, Voxels panel |
| Particle editor | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `vfx_editor.cpp:1` |
| Animation state-machine editor | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `anim_editor.cpp:1-3` |
| Tile/room painting (GameMaker rooms, RPG Maker maps) | ✅ | ✅ | 🔶 | ⬜ | ✅ | 2 | — | Tile Palette, Tileset panels (`twod_editor.cpp`) |
| Change a running game from outside | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | All | — | Live API (`live.cpp`), `kctl`, `/events` |
| AI agents editing alongside a person | ⬜ | 🔶 | ⬜ | ⬜ | ✅ | All | — | `tools/kosmos-mcp`, agent-tagged undo |
| Project manager, genre templates, Create menu | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `project.cpp`; 6 templates; 43 Create items |
| Material editor | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Only per-instance tint/metal/rough/glow (`graphics.cpp:559-566`); no material assets or texture slots |
| Editor tool scripts and add-on panels | ✅ | ✅ | ✅ | ⬜ | 🔶 | All | MUST | C++ `editorAddPanel` only (`app.h:176-179`); no script tools (Gap C) |
| Step one frame while paused | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | S |
| Spline editing with Bezier handles | ✅ | ✅ | ✅ | ✅ | 🔶 | D S | SHOULD | No handles (Matrix) |
| Visual shader graph | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | After custom shaders (g6) |
| Visual logic: event sheets, logic nodes, visual state machines (Construct, GDevelop, GameMaker DnD, Flowgraph, Script Canvas, Flax, Armory, Decima, Pixel Game Maker MV, Blueprints) | ⬜ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | XL. Luau + BT XML cover logic today; an event-sheet layer over kit events is the cheapest form |
| UI layout designer (Stride, Cocos, UMG) | ✅ | ✅ | ✅ | ⬜ | 🔶 | All | SHOULD | `.rml` text with live preview and RmlUi debugger (`ui_editor.cpp:140`) |
| Viewport comforts: several viewports, measure tool, vertex snap | ✅ | 🔶 | ✅ | ⬜ | ⬜ | All | SHOULD | Surface snap only |
| Editor in other languages | ✅ | ✅ | ✅ | ✅ | ⬜ | O | SHOULD | |
| Level blockout tools (CSG, ProBuilder, Hammer, O3DE white box, Torque interiors) | ✅ | ✅ | ✅ | ⬜ | 🔶 | F O | SHOULD | Voxel building grids and primitives cover blockout; no CSG |
| Hand-painting foliage (Flax, CryEngine, Unreal) | 🔌 | ✅ | ✅ | 🔶 | ⬜ | S D R | SHOULD | Scatter is procedural only |
| Several people editing one map live (Sauerbraten, Tesseract) | ⬜ | 🔌 | 🔶 | ⬜ | 🔶 | S O | SHOULD | Terrain/voxel edits are networked in play; the editor is one person + agents |
| Data table editor (RPG Maker database, Creation Engine) | 🔌 | 🔌 | ✅ | ⬜ | 🔶 | R M | SHOULD | Items, recipes, stats are JSON with hot reload; no table UI |
| Pixel-art sprite editor (GameMaker, PICO-8, TIC-80) | ⬜ | 🔶 | ⬜ | ⬜ | ⬜ | 2 | SKIP | Aseprite/LibreSprite + the existing importer cover it |
| Browser-hosted editor (PlayCanvas) | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | O | SKIP | The live API + MCP already allow remote work |
| Editing inside Blender (Armory3D, UPBGE) | 🔌 | ⬜ | ⬜ | ⬜ | ⬜ | O | SKIP | Blender glTF export + reimport on save covers it |

### 3. Asset pipeline
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Images PNG/JPG/TGA/BMP with mipmaps | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | stb (`assets.cpp:81`) |
| Audio WAV/OGG/MP3/FLAC, fonts TTF/OTF | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `audio.cpp:620`, FreeType |
| Voxel .vox, Aseprite sheets, 16-bit heightmaps | 🔶 | 🔌 | 🔌 | ⬜ | ✅ | S F 2 | — | `voxel_io.cpp`, `twod.h`, `heightmap.cpp` |
| Hot reload, loading on worker threads | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | ARCHITECTURE 9b |
| glTF 2.0 complete | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Missing blend shapes (`assets.cpp:524`), Draco (`:451`), meshopt (`:376`), KHR material extensions, glTF lights/cameras |
| FBX | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Importer files `.fbx` under models (`editor_import.cpp:78`), but nothing loads it |
| OBJ | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Same: accepted, can't be opened (S) |
| GPU-compressed textures (BCn, KTX2, Basis) | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | All RGBA8: 4–8× the VRAM; `.ktx2` accepted by the importer, no loader |
| Per-asset import settings (scale, axis, collider, LOD, compression) | ✅ | ✅ | ✅ | 🔶 | ⬜ | All | MUST | Auto-scaling: Gap C |
| Stable asset IDs (move/rename keeps links) | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | Components store paths (`graphics.cpp:559`) |
| Float HDR/EXR images | ✅ | ✅ | ✅ | ✅ | ⬜ | All | SHOULD | Loaded as 8-bit only |
| Tiled / LDtk maps | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | 2 | SHOULD | |
| Find unused assets, dependencies | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | |
| Texture streaming | ⬜ | ✅ | ✅ | ✅ | ⬜ | S M | SHOULD | Whole textures load at once |
| Opening .blend files directly | ✅ | ✅ | 🔌 | ⬜ | ⬜ | O | SKIP | glTF export from Blender + hot reload covers it |

### 4. Scene system
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Entities, hierarchy, components, enable/disable | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `scene.h:77-95` |
| One field description drives inspector, save, undo, network, scripts | 🔶 | 🔶 | ✅ | 🔶 | ✅ | All | — | `KFIELD` |
| JSON scenes, binary saves, versions, migrations, GUIDs | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `scene.cpp:719`, ARCHITECTURE 9aa |
| Prefabs: save, spawn, drag in | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `commands.cpp:269`, `scene.cpp:854` |
| Messages and events between objects (Defold message passing, Godot signals) | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `entity:send`, `events.on/emit`, `kit::send` (`kits.h:19`) |
| Streaming and additive loads without loading screens | ✅ | ✅ | ✅ | 🔶 | ✅ | S D M | — | `streaming.cpp:255` |
| Huge worlds, doubles, floating origin (Unigine) | 🔶 | 🔶 | ✅ | ⬜ | ✅ | S D M | — | 3,058 km tested (Matrix) |
| Save games built in | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | All | — | `savegame.cpp:712` |
| Scene look (sky, fog, grading, day cycle) | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `Look`, `World`, `DayCycle` |
| Live prefabs: edits reach every copy; overrides, nested, variants | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | `PrefabLink` only stores a path (`scene.cpp:438`); spawning copies JSON (`:854-859`) |
| Entity tags and groups | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Entity = name, parent, components, enabled (`scene.h:77-88`). S |
| Camera component | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | `CameraRig`, `Camera2D` only (Gap C) |
| Wiring events in the inspector (Source 2 entity I/O, UnityEvents, signal connections) | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | Every interaction needs a script today |
| Far proxies for streamed cells (HLOD) | 🔶 | 🔶 | ✅ | ⬜ | ⬜ | S M | SHOULD | |

### 5. Scripting
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Native code hot-swapped with state kept | 🔶 | 🔶 | ✅ | ⬜ | ✅ | All | — | Game module per project (ARCHITECTURE §2) |
| Script language, no compile step, hot reload (LÖVE, Defold, Luanti) | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | Luau (`script.h`) with sandbox and budgets |
| Script access to engine systems | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | Reflection reaches every component; kits (`kit_lua.cpp:453-465`) |
| Script cost measurement | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `script.bench` |
| Type checking, autocomplete | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | Gap C |
| Script debugger (breakpoints, step, watch) | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | Errors with file:line only |
| Global (autoload) scripts | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Need an entity today (Gap C). S |
| More languages (C#, Python, GDScript, Papyrus) | ✅ | ✅ | ⬜ | ⬜ | ⬜ | O | SKIP | Luau + C++ cover it; each language doubles the API work |

### 6. Rendering
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| PBR materials | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `pbr.glsl` |
| Many lights (clustered forward+) | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_pbr.cpp:234` |
| Shadows: sun cascades, spot lights, soft, contact | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_pbr.cpp:365`, `graphics.cpp:578`, `render.h:167` |
| Physical sky/atmosphere and sky IBL | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | LUT atmosphere, sky cube + SH9 (`render.h:155-157`) |
| Ambient occlusion | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | GTAO (`render_ao.cpp`) |
| Height and distance fog | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_look.cpp:364` |
| Volumetric clouds | 🔌 | 🔶 | ✅ | ✅ | ✅ | S D | — | `vfx_clouds.cpp` |
| Bloom, auto exposure, ACES/AgX, grading LUT, vignette, flare, sun rays | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render.h:145-175` |
| TAA, FXAA, FSR1, dynamic resolution | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_taa.cpp:57` |
| Decals | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `vfx_decals.cpp:196`; normal maps: Gap B |
| GPU particles and trails | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | 1M particles (`vfx.h`); sub-emitters: Gap B |
| Instancing, frustum culling | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_pbr.cpp:255-276` |
| Split-screen, orthographic cameras | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render.h:24` |
| Shader hot reload | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | Exact lines through includes: Gap C |
| Sorted transparency | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_pbr.cpp:599-620` |
| Debug views, wireframe | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render.h:126` |
| Voxel terrain at planet scale | 🔌 | ✅ | ✅ | ✅ | ✅ | S D F | — | ARCHITECTURE 9v |
| FFT ocean, rivers, underwater | 🔌 | 🔶 | ✅ | ✅ | ✅ | S D | — | ARCHITECTURE 9x |
| Foliage in wind, procedural placement (Decima) | 🔌 | ✅ | ✅ | ✅ | ✅ | S D R | — | Scatter + wind field |
| Point-light shadows | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | "point: not yet" (`graphics.cpp:578`); Gap B |
| HDRI panorama sky | ✅ | ✅ | ✅ | ✅ | ⬜ | O | MUST | S |
| Local reflection probes | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Gap B |
| Real-time GI (Lumen, SDFGI, CryEngine SVOGI, DDGI) | ✅ | ✅ | ✅ | ✅ | ⬜ | S F O | MUST | Only AO + sky light; caves lit by sky (Gap B) |
| Depth of field | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Cutscenes, photo mode |
| Motion blur | ⬜ | ✅ | ✅ | ✅ | ⬜ | D O | MUST | Driving games rely on it |
| Model LODs, impostors, automatic LOD generation | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Models draw at full detail; only procedural flora has 2 levels (`world.h:41`) |
| Occlusion culling (Luanti, all engines) | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Terrain horizon culling only; Hi-Z: Gap B |
| Extra cameras into textures (minimap, mirror, portal, security screen) | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Only world-space UI renders to textures |
| Custom shader per material | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Models always use `pbr.glsl` |
| Advanced materials: clear coat, glass, sheen, subsurface skin (RE Engine), parallax mapping | ✅ | ✅ | ✅ | ✅ | ⬜ | D R O | SHOULD | Only water refracts |
| Area lights | ✅ | 🔶 | ✅ | ⬜ | ⬜ | O | SHOULD | Directional/Point/Spot (`graphics.cpp:572`) |
| Screen-space reflections everywhere | ✅ | ✅ | ✅ | ✅ | 🔶 | All | SHOULD | Water only (`water.h:30`) |
| Planar reflections | 🔶 | 🔶 | ✅ | ✅ | ⬜ | O | SHOULD | Comes with render-to-texture |
| Volumetric fog, shafts from any light, fog volumes | ✅ | 🔶 | ✅ | ✅ | 🔶 | All | SHOULD | Screen-space sun rays only (`render.h:170`) |
| Chromatic aberration, film grain, lens dirt | 🔶 | ✅ | ✅ | ✅ | ⬜ | O | SHOULD | S |
| HDR display output | ✅ | ✅ | ✅ | ✅ | ⬜ | All | SHOULD | After the new backend |
| Toon and outline styles | ✅ | 🔌 | 🔶 | ✅ | ⬜ | O | SHOULD | Comes with custom shaders. S |
| VR / AR (OpenXR) | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | XL; Diligent has an OpenXR option |
| Baked lightmaps | ✅ | ✅ | ✅ | ✅ | ⬜ | O | SKIP | Edited voxel worlds can't keep baked light; real-time GI covers built levels |
| MSAA | ✅ | ✅ | ✅ | ✅ | ⬜ | All | SKIP | TAA/FXAA cover it; revisit only for VR |
| Hardware ray/path tracing (G3D, Wicked, UE) | ⬜ | ✅ | ✅ | ✅ | ⬜ | O | SKIP | Needs the new backend and RT GPUs; probe GI covers the look |

### 7. 2D
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Sprites, layers, y-sort, parallax | ✅ | ✅ | 🔶 | 🔶 | ✅ | 2 O | — | `twod.cpp:711-727` |
| Flipbook animation (Aseprite) | ✅ | ✅ | ✅ | 🔶 | ✅ | 2 O | — | `SpriteAnimator` |
| Tilemaps: autotiling, dig/place, collision | ✅ | ✅ | 🔶 | ⬜ | ✅ | 2 O | — | `twod.h:13-15` |
| 2D camera: follow, limits, pixel-perfect | ✅ | ✅ | 🔶 | ⬜ | ✅ | 2 O | — | `twod.cpp:752-760` |
| 2D lights with normal maps | ✅ | ✅ | ⬜ | ⬜ | ✅ | 2 O | — | `twod.cpp:766` |
| 2D physics (Box2D v3) | ✅ | ✅ | 🔶 | ⬜ | ✅ | 2 O | — | `twod_physics.cpp:135` |
| Platformer controller (Construct, GDevelop preset) | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | 2 O | — | `Platformer2D` |
| 2D shadows | ✅ | ✅ | ⬜ | ⬜ | ⬜ | 2 O | MUST | Gap C |
| Polygon and edge-chain colliders | ✅ | ✅ | 🔶 | ⬜ | ⬜ | 2 O | MUST | Box/Circle/Capsule only (`twod.cpp:784`) |
| One-way platforms | ✅ | ✅ | 🔶 | ⬜ | ⬜ | 2 O | MUST | Gap C. S |
| 2D bones, Spine/DragonBones loader (Castle Engine) | ✅ | ✅ | ⬜ | ⬜ | ⬜ | 2 O | SHOULD | |
| Lines and filled polygons | ✅ | ✅ | ⬜ | ✅ | ⬜ | 2 O | SHOULD | S |
| 2D particles | ✅ | ✅ | 🔶 | ⬜ | 🔶 | 2 O | SHOULD | 3D particles only; layering with the 2D pass not checked |
| Networked tile edits | 🔶 | 🔶 | ⬜ | ⬜ | ⬜ | 2 | SHOULD | Gap C |
| More preset behaviours: top-down, 8-direction, bullet, drag (Construct, GDevelop) | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | 2 O | SHOULD | S each |
| Fantasy-console limits, tiny-game modes (PICO-8, TIC-80, bitsy) | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | O | SKIP | A project setting (resolution, palette) covers the look |
| Game Boy ROM export (GB Studio) | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | O | SKIP | A different target entirely; GB Studio itself is the right tool |

### 8. Animation
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Skeletal animation, GPU skinning, crossfade | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `assets.cpp:512-530` |
| State machines, blend spaces, layers, masks | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `anim_graph.cpp:1` |
| Animation events, root motion | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | Ground following: Gap A |
| IK: two-bone, foot, look-at, targets | ✅ | 🔌 | ✅ | ✅ | ✅ | All | — | `anim_internal.h:184` |
| Ragdolls | ✅ | 🔶 | ✅ | ✅ | ✅ | All | — | `anim_ragdoll.cpp` |
| Spring bones | ✅ | 🔌 | ✅ | ✅ | ✅ | All | — | `anim_spring.cpp` |
| Procedural gaits for generated creatures | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | S R | — | ARCHITECTURE 9y |
| Tweens from code | ✅ | 🔌 | ✅ | ⬜ | ⬜ | All | MUST | Luau has timers/coroutines only. S |
| Keyframes on any property + curve editor (doors, lifts, lights, UI) | ✅ | ✅ | ✅ | 🔶 | ⬜ | All | MUST | Clips drive bones only |
| Cutscene timeline (Unity Timeline, Sequencer, RE Engine, GameMaker sequences, RAGE missions) | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | The panel's timeline shows clips + event markers only (`anim_editor.cpp:2`) |
| Blend shapes; facial animation and lip-sync later (Source 2) | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | `assets.cpp:524` |
| Retargeting | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | Gap A |
| Animation on a dedicated server | ✅ | ✅ | ✅ | ⬜ | ⬜ | F M | MUST | Gap A (polish A) |
| Powered ragdolls (RAGE Euphoria) | 🔶 | 🔌 | ✅ | ⬜ | ⬜ | F R O | SHOULD | Gap A |
| Hitboxes and frame data per animation frame (M.U.G.E.N, Ikemen) | ⬜ | 🔌 | 🔌 | ⬜ | ⬜ | O | SHOULD | Health kit has hit zones, not per-frame boxes |

### 9. Physics
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Rigid bodies (static, kinematic, dynamic) | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | Jolt (`scene.cpp:411-418`) |
| Terrain and voxel colliders | ✅ | ✅ | ✅ | ✅ | ✅ | S D F | — | ARCHITECTURE §7 |
| Character controller | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `physics_character.cpp` |
| Vehicles: wheeled, bikes, tracked, hover, VTOL (Torque3D) | 🔶 | 🔌 | ✅ | ✅ | ✅ | D S | — | `physics_vehicle.cpp`, `vehicle_kinds.cpp` |
| Joints with motors, limits, breaking | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `physics.h:9-10` |
| Triggers, contact events, layers, queries | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `physics.h`, `physics_components.cpp:786` |
| Surface materials | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `data/materials.json` |
| Smooth drawing between steps | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `physics.h:331-333` |
| Voxel destruction (Teardown, Atomontage, Voxlap, Veloren) | ⬜ | 🔌 | ✅ | ⬜ | ✅ | S F | — | `voxel_destruct.cpp` |
| Buoyancy, explosion impulses | 🔶 | 🔌 | ✅ | ⬜ | ✅ | All | — | `health.explode` (`kit_lua.cpp:8`) |
| Physics debug drawing | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `physics.debug` |
| Mesh and convex colliders for imported models | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | `makeMeshShape` only for terrain, grids, splines (`planet.cpp:700`, `voxel_runtime.cpp:108`, `spline.cpp:673`) |
| Primitive shapes | ✅ | ✅ | ✅ | ✅ | 🔶 | All | MUST | Box/Sphere/Capsule only (`scene.cpp:411`); no cylinder or child compounds. S |
| Continuous collision on any body | ✅ | ✅ | ✅ | ✅ | 🔶 | F O | MUST | Ragdoll limbs only (`physics.cpp:953`). S |
| Soft bodies, cloth, ropes | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | Merged during this audit (`softbody.h`, `physics_softbody.cpp`); open items: Gap H |
| Vehicle damage, parts, repair | ⬜ | ⬜ | ✅ | ⬜ | ✅ | D | — | Merged during this audit (`vehicle_damage.h`); open items: Gap H |
| Mesh fracture (Chaos, Frostbite) | ⬜ | 🔌 | ✅ | ⬜ | ⬜ | F O | SHOULD | |
| Structural collapse of loose pieces (Teardown) | ⬜ | ⬜ | 🔶 | ⬜ | 🔶 | S F | SHOULD | Gap D |

### 10. Audio
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| 2D/3D sound, doppler, streaming | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | ARCHITECTURE 9c |
| Buses, effects, ducking, limiter | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `audio_fx.cpp` |
| Room acoustics, occlusion, reverb zones | 🔶 | 🔌 | ✅ | 🔶 | ✅ | All | — | `audio_env.cpp` |
| Interactive music | 🔶 | 🔌 | ✅ | ⬜ | ✅ | All | — | AdaptiveMusic |
| Procedural sound and music | 🔶 | 🔶 | ✅ | ⬜ | ✅ | All | — | Synth + composer |
| Record the mix | ✅ | 🔶 | ✅ | ⬜ | ✅ | All | — | `audio_scene.cpp:263` |
| Random variations, pitch, no repeats | ✅ | 🔌 | ✅ | ⬜ | 🔶 | All | MUST | Footsteps only; `audio.play` takes one clip. S |
| HRTF / binaural | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | F O | SHOULD | |
| Surround 5.1/7.1 | ✅ | ✅ | ✅ | ✅ | ⬜ | All | SHOULD | Stereo device (`audio.cpp:1043`). S |
| Microphone, voice chat | ✅ | ✅ | ✅ | ⬜ | ⬜ | M F | SHOULD | |
| Sound-effect and music editor (PICO-8/TIC-80 tracker, sfxr) | ⬜ | ⬜ | 🔶 | ⬜ | 🔶 | 2 O | SHOULD | Synth recipes are JSON; no visual editor |

### 11. UI
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| UI toolkit with data binding | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | RmlUi (`ui.cpp:484`) |
| Fonts, rich text | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | FreeType |
| Gamepad navigation, on-screen keyboard, glyphs | ✅ | 🔶 | 🔶 | ⬜ | ✅ | All | — | `ui_shell.cpp` |
| World-space UI | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `ui_editor.cpp:394` |
| Per-player UI in split-screen | 🔶 | 🔶 | ✅ | ⬜ | ✅ | All | — | |
| Ready-made title/load/pause/options/credits (RPG Maker menus) | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | All | — | `data/ui/shell` |
| Transitions and animations | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | RmlUi feature (not tested here) |
| Resolution scaling | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | |
| ImGui for debug tools | 🔶 | 🔶 | ✅ | ✅ | ✅ | All | — | |
| Complex scripts and right-to-left | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | MUST | No HarfBuzz (Gap C) |
| Automatic UI sounds | 🔶 | 🔶 | ✅ | ⬜ | 🔶 | All | SHOULD | `audio.ui(clip)` from code (Gap C). S |

### 12. Input
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Actions for keys, mouse, pads | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `data/input.json` |
| Rebinding by players | 🔶 | ✅ | ✅ | ⬜ | ✅ | All | — | ARCHITECTURE 9s |
| Gamepads, rumble, labels, setup wizard | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `platform.cpp:117` |
| Dead zones, curves, hold/toggle/double-tap | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | Panel UI: Gap C |
| Split-screen players | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | ARCHITECTURE 9k |
| Mouse capture | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `platform.cpp:161` |
| Text input | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `platform.cpp:354` |
| Virtual input for tests | 🔶 | ✅ | ✅ | ⬜ | ✅ | All | — | `input.vpad` |
| Custom mouse cursors | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | S |
| IME for Chinese/Japanese/Korean | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | MUST | No `SDL_TEXTEDITING`. S |
| Touch (all frameworks) | ✅ | ✅ | ✅ | ✅ | ⬜ | O | SHOULD | MUST with mobile/web. S |
| Gyro, pad LEDs | ✅ | ✅ | 🔶 | ✅ | ⬜ | O | SHOULD | S |
| Steering wheels with force feedback | 🔶 | ✅ | ✅ | ⬜ | 🔶 | D | SHOULD | Wizard maps joysticks (`platform.h:68`); no FFB |

### 13. Navigation, AI and game systems
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Navmesh at runtime, rebuilt on edits | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `nav.cpp` |
| Crowds | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `agents.cpp:85` |
| Path, ray, random-point queries | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `nav.h` |
| Behaviour trees | 🔌 | 🔌 | ✅ | ⬜ | ✅ | All | — | `kit_brain.cpp:31` |
| Perception | ⬜ | ⬜ | ✅ | ⬜ | ✅ | All | — | Spatial index: Gap A |
| Health, items, crafting, stats, dice, interaction | 🔌 | 🔌 | 🔶 | ⬜ | ✅ | All | — | `kit_*.cpp` |
| Jump, ladder, door links | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | ARCHITECTURE 9f |
| Several agent sizes | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | ARCHITECTURE 9f |
| Moving obstacles | ✅ | ✅ | ✅ | ⬜ | 🔶 | All | MUST | Static/kinematic bodies baked; no push |
| 2D navigation, grid A* (Construct/GDevelop pathfinding, Godot AStar) | ✅ | 🔌 | 🔶 | ⬜ | ⬜ | 2 O | MUST | |
| Dialogue with choices, quests (Ren'Py, AGS, RPG Maker, Creation Engine, Twine graph; Ren'Py rollback later) | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | R M O | MUST | Matrix |
| Combat and weapons kit (melee timing, guns, ammo) | 🔌 | 🔌 | 🔶 | ⬜ | ⬜ | F R O | MUST | Gap D |
| Navigation across planets | – | – | – | – | 🔶 | S | SHOULD | Long trips fail (ARCHITECTURE 9f) |
| Navmesh on big building grids | – | – | – | – | ⬜ | S F | SHOULD | Gap D |
| Turn-based combat framework (RPG Maker, D&D) | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | R O | SHOULD | Dice and stats exist |
| Point-and-click kit: hotspots, walkable areas, verbs (AGS) | 🔌 | 🔌 | ⬜ | ⬜ | 🔶 | O | SHOULD | Interactable + Inventory exist |
| More genre templates (top-down, VN, fighting, brawler like OpenBOR, puzzle, RTS) | 🔶 | ✅ | ✅ | ⬜ | 🔶 | O | SHOULD | 6 templates (`data/templates`) |

### 14. Networking
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Replication | ✅ | ✅ | ✅ | ⬜ | ✅ | M F | — | `net_repl.cpp` |
| RPCs | ✅ | ✅ | ✅ | ⬜ | ✅ | M F | — | `net_rpc.cpp` |
| Prediction, lag compensation | ⬜ | 🔶 | ✅ | ⬜ | ✅ | F M | — | `net_predict.cpp`, `net_lagcomp.cpp` |
| Scoping and budgets (Frostbite-scale) | 🔶 | 🔶 | ✅ | ⬜ | ✅ | M | — | `net_scope.cpp` |
| Dedicated server | ✅ | ✅ | ✅ | ⬜ | ✅ | M F | — | |
| LAN, UPnP, relay, firewall help | 🔶 | 🔶 | 🔶 | ⬜ | ✅ | M | — | `net_connect.cpp` |
| Live co-op world editing (Sauerbraten) | ⬜ | ⬜ | ⬜ | ⬜ | ✅ | S F | — | Terrain/voxel edits ordered by the server |
| HTTP(S) from game code | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | Only a `curl` call (`net_connect.cpp:955`). S |
| Admin: kick, ban, permissions | 🔶 | 🔶 | ✅ | ⬜ | 🔶 | M F | MUST | Gap D |
| Server authority over health/inventory | – | – | ✅ | ⬜ | 🔶 | M F | MUST | Gap D |
| WebSockets, WebRTC | ✅ | 🔌 | ✅ | ⬜ | ⬜ | O | SHOULD | Needed for web |
| Internet server list, lobbies, matchmaking | 🔌 | ✅ | ✅ | ⬜ | ⬜ | M O | SHOULD | LAN and direct address only |
| MMO stack | ⬜ | 🔶 | 🔶 | ⬜ | ⬜ | M | SHOULD | Matrix (ROADMAP phase D) |
| Per-message network stats | ✅ | ✅ | ✅ | ⬜ | 🔶 | M | SHOULD | Gap D |
| Deterministic lockstep or rollback (id Tech; fighting, RTS) | 🔌 | 🔌 | 🔶 | ⬜ | ⬜ | O | SHOULD | |

### 15. Localisation
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| String tables, `tr()`, live switch | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `ui::tr`, `data/lang` |
| Shipped translations | ✅ | ✅ | ✅ | 🔶 | 🔶 | All | MUST | `en` 255 lines, `de/fr/es` 9 lines (Gap C) |
| Plurals, gender, context | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | MUST | `tr` fills `{name}` only. S |
| CJK fonts and fallback | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | MUST | Roboto + Noto Sans Mono only. S |
| PO/CSV for translators | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | |
| Pseudo-localisation | ✅ | ✅ | ✅ | ⬜ | ⬜ | O | SHOULD | S |

### 16. Accessibility
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Remap everything, full controller, on-screen keyboard | 🔶 | ✅ | ✅ | ⬜ | ✅ | All | — | ARCHITECTURE 9s |
| Captions with speaker, size, background | 🔶 | ⬜ | 🔶 | ⬜ | ✅ | All | — | `data/settings_schema.json` |
| Colour-blind filters, text size | ⬜ | ⬜ | ✅ | ⬜ | ✅ | All | — | |
| Hold → toggle | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | |
| Camera shake, bob, FOV kick off | – | – | – | – | 🔶 | All | MUST | Not on the Options screen (Gap E). S |
| Screen reader | ✅ | 🔶 | 🔶 | ⬜ | ⬜ | O | SHOULD | |
| Text-to-speech | ✅ | ⬜ | 🔶 | ⬜ | ⬜ | O | SHOULD | |
| High contrast, reduced motion | ⬜ | ⬜ | 🔶 | ⬜ | ⬜ | O | SHOULD | S |

### 17. Profiling and debugging
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| CPU profiler | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `core.h:172`, `editor_profiler.cpp:198` |
| GPU time per pass | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `render_look.cpp:370` |
| Debug drawing and render views | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `physics.debug`, `nav.debug`, `render.view` |
| Log, console, crash reports | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `crash.h:4` |
| Graphics driver errors shown | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `platform.cpp:80` |
| UI debugger | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `ui_editor.cpp:140` |
| Tracy | ✅ | 🔶 | ✅ | ⬜ | 🔶 | All | SHOULD | Chrome trace only |
| Renderer CPU breakdown | ✅ | ✅ | ✅ | ✅ | ⬜ | All | SHOULD | Matrix |
| Frame debugger | 🔶 | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | RenderDoc attaches from outside |
| Memory profiler | 🔶 | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | |

### 18. Testing
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| Scripted playtests | 🔌 | 🔌 | ✅ | ⬜ | ✅ | All | — | `test.run` (`test_script.cpp:201`) |
| Built-in scenario tests | ⬜ | ⬜ | 🔶 | ⬜ | ✅ | All | — | `feel.test`, `audio.test`, `voxel.selftest`... |
| Benchmarks | 🔶 | 🔶 | ✅ | ⬜ | ✅ | All | — | `*.bench` |
| Headless runs, smoke flags | ✅ | ✅ | ✅ | ⬜ | ✅ | All | — | `tools/headless.sh` |
| UI regression scripts | 🔌 | 🔶 | ✅ | ⬜ | ✅ | All | — | `tools/ui_test.sh` |
| Unit tests | 🔌 | ✅ | ✅ | 🔶 | ⬜ | All | MUST | No framework; CMake has no tests |
| Saved regression suite | 🔌 | ✅ | ✅ | 🔶 | ⬜ | All | MUST | No test files in the repo |
| Test runner in the editor | 🔌 | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | |

### 19–23. Services, video, mods, docs, CI
| Capability | Go | Un | UE | Wi | Kosmos | Who | Verdict | Evidence / what's missing |
|---|---|---|---|---|---|---|---|---|
| 19 Steam: achievements, stats, cloud, overlay, lobbies (store-neutral API) | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | All | MUST | Nothing in the code |
| 19 Epic Online Services, GOG | 🔌 | 🔌 | ✅ | ⬜ | ⬜ | All | SHOULD | |
| 19 Cloud saves outside Steam | 🔌 | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | Zip backup only (`savegame.cpp:768`) |
| 20 Video playback | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | No decoder |
| 20 Record gameplay video | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | Screenshots and `audio.capture` only |
| 21 Native code per game | 🔶 | 🔶 | ✅ | ⬜ | ✅ | All | — | `projects/<p>/game` |
| 21 Add-on system (drop-in components, panels, tools) | ✅ | ✅ | ✅ | ⬜ | 🔶 | All | MUST | Only via a project's module |
| 21 Player mods, sandboxed (Luanti Lua API) | ✅ | 🔶 | ✅ | 🔶 | ⬜ | S O | MUST | ROADMAP "Later" |
| 21 Package manager / asset library | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | |
| 21 DLC packs | ✅ | ✅ | ✅ | ⬜ | ⬜ | All | SHOULD | Comes with pack files |
| 21 Steam Workshop, mod.io | 🔌 | 🔌 | 🔌 | ⬜ | ⬜ | S O | SHOULD | |
| 22 Built-in help, live reference, Luau reference | ✅ | ✅ | ✅ | 🔶 | ✅ | All | — | `editor_help.cpp`, `script.h` |
| 22 Example projects | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | 3 projects, demo scenes |
| 22 Troubleshooting guide | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | `docs/manual/troubleshooting.md` |
| 22 Template checklists | – | – | – | – | ✅ | All | — | `data/templates` |
| 22 User manual | ✅ | ✅ | ✅ | 🔶 | 🔶 | All | MUST | 6 pages, 282 lines |
| 22 Step-by-step tutorials | ✅ | ✅ | ✅ | ⬜ | 🔶 | All | MUST | Template checklists only |
| 22 C++ API documentation | ✅ | ✅ | ✅ | ✅ | 🔶 | All | SHOULD | Header comments |
| 23 One-command build | ✅ | ✅ | ✅ | ✅ | ✅ | All | — | CMake + Ninja |
| 23 CI on every commit | ✅ | ✅ | ✅ | ✅ | ⬜ | All | MUST | No CI configuration |
| 23 Release builds for several platforms | ✅ | ✅ | ✅ | 🔶 | ⬜ | All | MUST | With Windows |
| 23 Launcher / updater | ⬜ | 🔶 | 🔶 | ⬜ | ⬜ | All | SHOULD | ROADMAP "Later" |

---

## Engine or game content?
| Thing | Kind | Kosmos |
|---|---|---|
| Which ores and rocks a planet has; items, recipes, stats, music styles | Content (data) | Data files ✅ |
| Letting a game define strata, ore veins, cave kinds, core and mantle, biomes | **Engine** | 🔶 One generator with parameters; Gap **G** (data-driven generator, dig to the core, space scale) |
| Dialogue, quests, combat and weapons | Engine kits | ⬜ (rows in group 13) |
| Ships, jetpack, seamless planet/space travel | Engine | 🔄 `flight`; star-to-star travel: Gap E |

---

## (c) MUST list, ranked (68 rows in 33 work items)

Ranked by how much each one stops ordinary games. Reuse only MIT/BSD/zlib/Apache code; GPL is ideas only.

1. **Colliders from models**: mesh and convex colliders, cylinder and compound shapes, continuous collision switch.
   **M.** Jolt `MeshShape`/`ConvexHullShape`/`LinearCast` (MIT, vendored); V-HACD (BSD-3) or CoACD (MIT).
2. **Live prefabs**: edits reach every copy; overrides with apply/revert; nested; variants. **L.** Ideas: Godot
   scene instancing (MIT), Lumix prefabs (MIT, `~/.cache/kosmos-ref/lumix`).
3. **Windows**, and release builds for several platforms. **L.** SDL2 (zlib), reproc (MIT); MinGW or clang-cl cross
   builds from Linux.
4. **Tweens, property keyframes with a curve editor, a cutscene timeline.** **S** (tweens) + **L**. tweeny (MIT);
   Godot AnimationPlayer design (MIT).
5. **Real release builds**: pack, strip, compress, `--export`; check on a Steam Deck. **M.** miniz (MIT, vendored)
   or PhysFS (zlib).
6. **Asset formats and settings**: FBX, OBJ, full glTF (Draco, meshopt, KHR materials), import settings, stable
   asset IDs. **M+M.** ufbx (MIT), tinyobjloader (MIT), meshoptimizer (MIT), Draco decoder (Apache-2.0).
7. **Model LODs, impostors and occlusion culling.** **M+M.** meshoptimizer `simplify` (MIT); Wicked impostors and
   occlusion (MIT). Hi-Z: Gap B.
8. **Camera component and render-to-texture** (minimaps, mirrors, portals, screens). **M.** Each view is already
   offscreen. Camera: Gap C.
9. **Entity tags/groups and autoload scripts.** **S.** Own code.
10. **Point-light shadows.** **M.** Godot shadow atlas, Wicked `shadowHF.hlsli` (MIT). Gap B.
11. **Blend shapes.** **M.** cgltf parses targets (MIT); Wicked morph code (MIT).
12. **Compressed textures.** **M.** KTX-Software, basis_universal (Apache-2.0), bc7enc_rdo (MIT/public domain).
13. **Material editor and custom shaders per material.** **L.** Godot shader-include design (MIT, ideas).
14. **Reflection probes and HDRI skies.** **M.** Godot probes (MIT), Filament IBL (Apache-2.0), stb float images.
15. **Unit tests, a saved regression suite, CI.** **M.** doctest (MIT); keep `test.run` files in `tests/`.
16. **Dialogue with choices and quests** (VN, adventure, RPG). **L.** Ideas: ink (MIT) runtime format, Yarn Spinner
    (MIT).
17. **Navigation**: jump/ladder/door links, agent sizes, moving obstacles, 2D nav and grid A*. **M–L.** Recast/Detour
    (zlib, vendored): off-mesh connections, `dtTileCache`.
18. **2D basics**: polygon/chain colliders, one-way platforms, 2D shadows. **M.** Box2D v3 (MIT, vendored); Godot 2D
    shadows (MIT). Gap C.
19. **Text and language**: translations, plurals, CJK fonts, IME, HarfBuzz + right-to-left. **M.** HarfBuzz (MIT),
    SheenBidi (Apache-2.0), Noto CJK (OFL), SDL2 IME events. Gap C.
20. **Depth of field and motion blur.** **M.** Godot/Wicked post (MIT), Filament DOF (Apache-2.0).
21. **Retargeting.** **M.** Godot and Wicked retargeting (MIT). Gap A.
22. **Luau type checking and a script debugger.** **M.** Luau Analysis and debug API (MIT), luau-lsp (MIT). Gap C.
23. **Add-on system and editor tool scripts.** **M.** Own design on the module loader.
24. **Steam behind a store-neutral API.** **M.** Steamworks SDK (free, not open source: link, don't copy).
25. **Video playback.** **M.** pl_mpeg (MIT); dav1d (BSD-2) + libwebm (BSD-3) for AV1.
26. **Online basics**: HTTP client, server authority, admin tools. **S + M.** cpp-httplib (MIT). Gap D.
27. **Combat and weapons kit.** **L.** DokuQuest attack_moves (owner's own). Gap D.
28. **Animation on dedicated servers.** **M.** Gap A (polish A).
29. **Small fixes**: custom cursors, sound variations, camera-shake options. **S.** SDL2, miniaudio. Gap E.
30. **Player mods** (folders/zips, sandboxed Luau, load order). **L.** PhysFS (zlib).
31. **Manual and tutorials.** **M.** Own writing.
32. **Real-time GI.** **XL.** Wicked DDGI (MIT), Godot SDFGI/SSIL (MIT).
33. **New graphics backend, then macOS.** **XL.** Section (e).

SHOULD items (74) are in the tables; the most useful after the musts: web and Android export, visual logic (event
sheets), UI designer, advanced materials, volumetric fog, powered ragdolls, turn-based and point-and-click kits,
more templates, touch, HRTF, voice chat, rollback netcode, internet lobbies, memory profiler.
SKIP (11): consoles for now, pixel-art editor, browser editor, Blender-embedded editing, .blend import, more script
languages, lightmaps, MSAA, hardware ray tracing, fantasy-console limits, Game Boy export (reasons in the tables).

---

## (e) Platforms and graphics backend

**What the renderer needs.** 14 compute shaders (GPU particles, FFT ocean, light clusters, GTAO, TAA, sky LUTs,
clouds, exposure, wind probes), SSBOs (terrain arena data at binding 23), multi-draw indirect (terrain, voxels),
reversed-Z with 0..1 depth (`glClipControl`, `render.cpp:221`), texture units up to 29, timer queries for the
profiler, and one geometry stage still in `voxel.glsl` (Metal and WebGPU have none). The GL code is about 1,575
calls in 34 files, plus the RmlUi and ImGui GL renderers.

| Path | Licence | Windows | Apple | Android | Web | Consoles | Fit and effort |
|---|---|---|---|---|---|---|---|
| Keep GL 4.5 (+ GLES 3.2, WebGL2) | – | ✅ GL 4.5 | ⬜ GL 4.1, no compute | 🔶 GLES 3.2 has compute; MDI only by extension | ⬜ WebGL2: no compute, no SSBO | ⬜ | Windows: platform code only (M–L). Web needs CPU fallbacks for particles, ocean, clusters (XL, lower quality) |
| Diligent Engine | Apache-2.0 | ✅ D3D12/Vulkan | 🔶 via MoltenVK (its Metal backend is commercial) | ✅ Vulkan/GLES | ✅ WebGPU + WebGL2 | ⬜ none public | Compute, SSBOs, indirect, queries, bindless, OpenXR option; takes GLSL through glslang. XL port |
| bgfx | BSD-2 | ✅ | ✅ Metal | ✅ | ✅ WebGL2 | 🔶 private, for licensed devs | Own shader dialect: rewrite ~47 shaders; opinionated submit model. XL |
| SDL3 GPU | zlib | ✅ D3D12/Vulkan | ✅ Metal | ✅ Vulkan | ⬜ | 🔶 SDL's private ports | Small and modern; no GL fallback; GPU timestamp queries not known to exist; needs SDL2 → SDL3. XL |
| NVRHI | MIT | ✅ | 🔶 MoltenVK | ⬜ | ⬜ | ⬜ | Desktop only. XL |
| Wicked RHI | MIT | ✅ D3D12/Vulkan | ✅ Metal | ⬜ | ⬜ | 🔶 private | HLSL via DXC; tied to Wicked's code. XL |
| Own Vulkan + MoltenVK | Apache-2.0 (MoltenVK) | ✅ | 🔶 MoltenVK | ✅ | ⬜ | ⬜ | Most control, most work. XL+ |

**Recommendation.** First make Windows work on the existing GL 4.5 renderer (platform code only) and keep the code
portable: no new raw GL calls outside the render files, remove the last geometry shader, and compile every shader
to SPIR-V in CI as a check (glslang, BSD-3). Then move to **Diligent Engine** as the one backend layer: it is the only
permissive option that reaches Windows, Linux, Android, Apple (through MoltenVK) and the web (WebGPU, with WebGL2 as a
low preset) from one API and accepts our GLSL. Keep GL 4.5 running until Diligent matches it. Consoles: stay portable
and add a private backend under NDA once a devkit exists (bgfx or SDL3 GPU would be the alternative then).

---

## (d) Where Kosmos is already ahead
- **Working with AI agents**: live API on every instance, MCP server, change feed, agent-tagged undo, restart into the
  same session after an engine rebuild.
- **C++ hot swap with state kept** inside Play.
- **Worlds at real scale**: smooth voxel planets seen from orbit, endless flat worlds (3,058 km), Kepler orbits, a
  galaxy (Unigine-class doubles, plus planets).
- **Voxels**: 2.5 cm micro-voxels by the million, sharp dual contouring, grids that break into falling pieces
  (Teardown/Atomontage territory).
- **Procedural life**: generated trees and creatures with skeletons, gaits and temperaments.
- **One physical environment**: one wind field for everything, deterministic weather with seasons, snow and wet grip.
- **Audio**: synth, composer, synthesised engines and weather, automatic room acoustics, adaptive music.
- **A finished player layer**: title/load/pause/options/multiplayer/credits, rebinding, pad wizard, split-screen
  menus, captions.
- **Saves and streaming** with no loading screens; **multiplayer** with prediction, lag compensation, UPnP and relay.
- **Gameplay kits**: health, items, crafting, stats, dice, AI brains with perception.

## What this audit could not settle
- Nothing was run, by instruction: ✅ means the code is there and LOG/docs report it tested.
- Exported builds on other machines or a Steam Deck; 3D particles in a 2D scene; RmlUi transitions with the patched
  renderer; speed of model-heavy scenes without LODs.
- Unity, Unreal and the extra engines are from their manuals' section lists and general knowledge, not checked one by
  one; Wicked is from `features.txt` (unlisted features are marked ⬜). SDL3 GPU's lack of timestamp queries and
  console availability for each RHI should be checked before choosing.
