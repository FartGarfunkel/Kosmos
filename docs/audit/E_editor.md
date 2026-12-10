# Audit E: editor, workflow, ease of use, game UI, input, audio, launcher, export

Read-only audit, 2026-12-09. Path prefixes:
- **K** = `Kosmos/` (main checkout)
- **DQ** = `DokuQuest-Smooth/`
- **R** = `~/.cache/kosmos-ref/`
- **WT:x** = `~/.cache/kosmos-worktrees/x`, an agent branch still in progress

Effort: **S** about 1 agent-day, **M** 2-4 days, **L** a week or more.
Licences follow RESEARCH §28.1: Lumix, Esoterica, Godot, Terrain3D and godot_voxel are MIT. DokuQuest is the owner's own code.

## 0. Headline findings
1. **Controller play is broken for a solo player** (this breaks the owner's first rule).
   - Player 1 is always keyboard and mouse (`K engine/app.cpp:494`, `addLocalPlayer(-1)`).
   - `Actions::one` ignores every gamepad when `pad < 0` (`K engine/platform.cpp:210-220`).
   - The "Start joins" loop runs only in Game mode (`K app.cpp:902-910`).
   - Results:
     - In the editor's Play, a gamepad does nothing for gameplay.
     - In a released game, pressing Start on a pad adds player 2 in split-screen next to an idle keyboard player.
     - The pause toggle only checks `players[0].pad` (`app.cpp:896`), so **no controller can open the pause menu**.
2. **Bug: `Actions::pressed()` on axis bindings fires every frame while the axis is held.**
   - Cause: axes have no previous value (`K platform.cpp:227`, `kind == "axis" && !prev`).
   - Affected actions: `use` (RT), `alt_use` (LT), `throttle` and `brake` as presses.
3. **Exported games are not release-ready.**
   - The pause menu has an "Open in editor" button (`K app.cpp:1008`).
   - The live API is on (no `--no-live` in `play.sh`).
   - `exportProject` (`K engine/project.cpp:147-177`) copies neither `third_party/NOTICES.md` nor any licence texts. That is a compliance gap for MIT/BSD/zlib code.
   - There is no title, load or options menu: the pause menu has 4 ImGui buttons (`app.cpp:989-1019`).
4. **There is no crash safety.**
   - `engine/` has no signal handler.
   - A crash in the hot-swapped game module (likely while an agent edits it live) kills the owner's editor and loses unsaved edits.
   - Restart-into-session (`requestRestart`) already exists, but only rebuilds use it.
5. **Undo takes whole-scene JSON snapshots** (`K editor.cpp:87-107`, unchanged in WT:editor's `UndoStep`). With a person and an agent editing at the same time, the person's Ctrl+Z also reverts the agent's edits made during that step.
6. **Blockers for non-programmers:**
   - Behaviour props are shown as read-only JSON (`K editor.cpp:503-504`). WT:script adds a raw JSON box with an Apply button.
   - `Behaviour` (`K engine/scene.h:211`) has no props schema: Character's tunables are hidden `s.props.value("x", default)` keys.
   - Asset fields are free text (`AudioSource.clip = "synth:<name>"`, `MeshRenderer.model`).
   - There is no Create menu, no Help menu, and no OS drag-and-drop import.
   - Templates are flat, space and empty only.
   - The sandbox tools (multitool, builder, HUD) exist only in `projects/kosmos` game code.
7. **DokuQuest already has the polished player-facing layer that Kosmos lacks.**
   - What it has:
     - a 9-page options screen with search and per-row reset;
     - capture-style rebinding with clash detection, and a controller setup wizard;
     - an on-screen keyboard (OSK) and hard-won fixes for ImGui gamepad navigation;
     - a help book, captions, colour-blind filters, a HUD editor and photo mode;
     - a launcher with news, updater, options with a GPU-based preset and a server dashboard;
     - the Mod Studio (data forms, Sound, Music and Texture studios), scripted playtests and an MCP bridge.
   - It is ImGui on SDL2 like Kosmos (ImGui 1.91.5 vs 1.91.9b, the nav APIs it uses exist in both), so the **logic ports cleanly**.
   - Re-skin the **look**: DokuQuest's "classic" dirt and grey-button look echoes another game, which AGENTS.md rules out.
8. **Best external sources:**
   - Lumix: property grid, prefab system, command undo, code editor, profiler UI, action/shortcut registry.
   - Esoterica: UndoStack, NodeGraph, Timeline.
   - Godot: `gamecontrollerdb.txt`, per-action dead zones, action-map editor UX, `editor_help`, `run_instances`, audio effects, interactive music.
   - Terrain3D and godot_voxel: terrain brush tools.

## 1. Best-of table

### 1a. Editor core
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Panels / layout | Docking; `editorAddPanel` for subsystems; WT:editor splits the editor into 7 files and adds Project Settings | n/a (full-screen screens) | Godot `editor/settings/editor_layouts_dialog.cpp` (named layouts: idea) | ✅ | Named layouts (Build, Terrain, Code, Audio) and a "Simple" layout for beginners that hides Universe, Stats and Render | S | Med |
| Inspector / property grid | 11 `FieldType`s (`K scene.h:23`): no asset, entity, list, curve or gradient fields; no default/reset; no search | `ui/paged.h` rows have a reset button when not default, a tooltip per row and a Search page | R `lumix/src/editor/property_grid.cpp` (`entityInput` :505, resource picker :364, arrays :433); R `esoterica/Code/EngineTools/PropertyGrid/*`; Godot `editor/inspector/editor_resource_picker.cpp` | ✅ (KFIELD extends) | Add `FieldType::Asset(kind)` with a thumbnail picker and drop target, plus `Entity` (pick in viewport), `List`, `Curve`, `Gradient`. Add a `def` per field with a reset arrow, and an inspector filter box | M | **High** |
| Behaviour props | Read-only JSON in main; JSON text + Apply in WT:script | – | Godot `@export` hints (idea) | ✅ | `Behaviour::props = vector<PropSpec{name,type,def,min,max,tip,group}>`, drawn by the same `editField`. Lua `props = {}` defaults infer types (optional `range`/`tip` annotations) | S-M | **Very high** |
| Gizmos / snapping / multi-select | Main: ImGuizmo move/rotate. WT:editor: scale, local/global, pivot, snapping, surface snap, box select | – | R `lumix/src/editor/gizmo.cpp` | ✅ | WT:editor covers this. Add gamepad: right stick nudges, LB/RB switch the tool | S | Med |
| Undo / redo | 40 whole-scene snapshots, shared by person and agent | – | R `lumix/src/editor/world_editor.cpp` (`IEditorCommand` with execute/undo/**merge**, Begin/EndGroup :521-546); R `esoterica/Code/EngineTools/Core/UndoStack.{h,cpp}` (compound actions); Godot `editor_undo_redo_manager.cpp` (history per scene) | ✅ | Steps that store only the touched entities' JSON before/after, plus an `author` (human or agent) and a `group`. Undo touches only those entities. Keep snapshots for the terrain edit log. Edit menu shows "Undo: AI set Box.pos" | M | **High** (collab safety) |
| Play in editor | Play, Pause, Stop restore, Run in window (one child) | – | Godot `editor/run/run_instances_dialog.cpp`, `game_view_plugin.cpp` | ✅ | Add frame step, "Play from camera", "Run 2-4 instances (host + clients)", and a gamepad for P1 (see Input) | S-M | High |
| Command palette / shortcuts | WT:editor: palette (Ctrl+P), hard-coded keys | – | R `lumix/src/editor/action.h` (Action registry: group, label, icon, shortcut) + `settings.cpp:22` (shortcut editor); Godot `editor_command_palette.cpp` | ✅ | One Action registry feeds menus, palette, rebindable shortcuts, toolbar and the live API (`editor.action <name>`) | M | Med |
| Create menu | "+ Entity", "+ Crate" only | – | Godot/Unity "Add node/GameObject" (idea); Lumix `property_grid.cpp:810` add-component tree with filter | ✅ | Create > Cube, Sphere, Capsule, Plane, Light, Camera, Sound, Trigger, Spawn, Water, Vehicle (car/truck/bike), NPC (NavAgent), UI document, Grid. Each is a prefab in `data/create/` so templates can add more | S | **High** |
| Code editor | `InputTextMultiline`: no highlighting, no line numbers, no find, no jump to error | Same (`launcher/engine_tools.cpp`, `modstudio.cpp:106`) | R `lumix/src/editor/utils.h:143` `CodeEditor` (tokenizers for C++/Lua/HLSL, multi-cursor, `underlineTokens`, breakpoints) | ✅ (ImGui) | Port the Lumix CodeEditor into the Code panel. Problems panel → open at line. Lua breakpoints later | M | Med-High |

### 1b. Content tools
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Projects / templates | flat, space, empty (+2d in WT:twod); New project modal; per-project game module | `ui/worlds.cpp`: rename, delete with confirmation, backup to zip, import backup | Godot `editor/project_manager/*` (list, tags, quick settings) | ✅ | Project browser at start-up (thumbnails, recent, rename, duplicate, back up to zip) and a template gallery with genre templates (§4) | M | **High** |
| Asset import | glTF loaded in place; Assets panel; WT:editor thumbnails; no OS drop, no import settings | `ui/file_pick.{h,cpp}` (SDL_DROPFILE; zenity/kdialog off-thread; pad-driven chooser `ui/file_browser.*`) | R `lumix/src/editor/asset_compiler.cpp` (`.meta`, plugins, dependencies); R `esoterica/Code/EngineTools/Import/*` | ✅ | Drop files on the window → copy into `project/assets/` (ask before replacing), thumbnail, optional prefab. Import… button via DQ file_pick. `.meta` settings (scale, up axis, collider) later with fastgltf/ufbx (§27 A2) | S → M | **High** |
| Prefabs | save, spawn, `PrefabLink`; no nesting, overrides, apply or revert | – | R `lumix/src/editor/prefab_system.cpp` (instantiate, break, save, clone) | ✅ | Nested prefabs with overrides (§27 A3). Inspector shows overridden fields in bold with "Revert"; "Apply to prefab" | M-L | Med-High |
| Terrain brushes | Dig, Add, Flatten, Paint × sphere, cube, cylinder. Smooth exists (`K voxel.h:81`) but is missing from the UI (`K editor.cpp:538`, still in WT:editor) | `world/land_sculpt.*` stroke formulas (REUSE) | R `terrain3d/src/terrain_3d_editor.{h,cpp}` (tools × operations, brush alpha, strength); R `godot_voxel/edition/voxel_tool*.cpp`, `mesh_sdf.cpp` (stamp a mesh as SDF) | ✅ (SdfEdit) | Show Smooth. `[`/`]` and Ctrl+wheel change the radius. Falloff, a material eyedropper, stamps (mesh SDF), a swatch palette, pad control (triggers dig/add) | S-M | **High** (sandbox) |
| Build tool | One voxel per click; Shift removes | – | MagicaVoxel-style box, line, face-extrude, mirror (ideas) | ✅ | Drag box fill/remove, face extrude, symmetry, pick material, copy/paste a region as a prefab grid | M | High |
| Data editing (no code) | `materials.json`, `input.json`, `sfx.json`, `music_styles.json` edited as text | `launcher/modstudio.cpp:198-270` data-pack forms (blocks, items, recipes) | – | ✅ | A JSON-schema form editor (`data/schemas/*.json`) for every data file, validated and with undo; agents use the same schema (`data.set`) | M | **High** |
| Debug / profiling | Stats panel; WT:editor `KPROFILE` + Profiler panel | `tools/bench` per-frame CSV | R `lumix/src/editor/profiler_ui.cpp` (timeline, memory, GPU blocks); Godot `editor_visual_profiler.cpp` (idea); Tracy (§27) | ✅ | Use WT:editor's panel now, Tracy next; add a play-mode Watch panel (pin entity fields) | M | Med |
| Problems / errors | Log lines only. `buildGame` greps "error" (`K app.cpp:302-317`); shader errors in Render panel | Mod Studio syntax check with line numbers (`modstudio.cpp:17-32`); crash handler `common/common.cpp:47-70` | R `lumix/src/editor/log_ui.cpp` (error notifications) | ✅ | A **Problems panel**: gcc `file:line:col`, GL logs, Lua, JSON parse errors, unknown behaviour, missing asset. Click opens the Code panel at the line. Badges on entities with problems | S-M | **Very high** |
| Crash recovery | None | `common/common.cpp:47-70` (signal + backtrace to log) | – | ✅ | Signal handler writes `session.json` + backtrace + "last behaviour/entity running"; next start offers Restore. Catch C++ exceptions per behaviour and disable it with a badge | S | **Very high** |

### 1c. Live AI collaboration
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Live API | HTTP `/cmd`, `/screenshot`, `/log`; deferred frames; input injection; AI badge; WT:editor adds `batch`, `/batch`, `editor.state`, `selection`, `ui.*` | `client/engine_bridge.cpp` (JSON lines); `launcher/mcp_server.cpp` (stdio MCP, 6 tools); `launcher/engine_tools.cpp` (finds Ollama, LM Studio, llama.cpp) | Unreal MCP pattern (RESEARCH §25) | ✅ | (1) `tools/kosmos-mcp`: stdio MCP in stdlib Python like kctl, tools generated from `help`, no rebuild needed. (2) `/events?since=` change feed (entity, field, author). (3) Show the agent's selection and cursor in the viewport. Native `/mcp` later | S → M | High |
| Scripted playtests | `input.*` commands, kctl | `client/test_script.cpp` (key, pad, padaxis, expect, shot, report; "TEST PASS/FAIL"); `imgui_hooks/nav_hooks.cpp` (which item the pad highlight is on); `ui/layout_check.*` (overlapping or clipped text) | – | ✅ | `test.run steps.json` on the live API: `expect ent.field`, `expect ui.focus`, `expect nav`, `ui.check` (layout). Agents can then prove controller navigation works | M | High |

### 1d. Player-facing layer
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Input actions | JSON bindings; radial dead zone; rumble. Has the P1 pad bug and the axis-`pressed` bug. No per-action dead zone, hold/tap, contexts or glyphs | `input/input.{h,cpp}`, `keynames.cpp`: InputSource merges keyboard + pads per player; pads drive only after deliberate use; drift detection; Nintendo swap; `padStyle()`; latched quick clicks; background-focus handling; toggle sneak/sprint | Godot `core/input/input_map.cpp` (per-action dead zone, built-in `ui_*` actions), `gamecontrollerdb.txt` (zlib, ~2k pads) | ✅ (REUSE says "nearly COPY", todo) | Port into `Actions`: `LocalPlayer` gets `kb + pads[]`; per-action `deadzone`, `hold`, `toggle`, `double`; action **sets** (onfoot, vehicle, menu); load gamecontrollerdb | M | **Very high** |
| Rebinding UI | Editor Input panel: type `key:W, axis:LY-` | `ui/options.cpp:72-92` (press-to-bind capture; Esc cancels, Backspace clears), `:374-424` (clash detection in red, reset per row, reset all) | Godot `editor/settings/event_listener_line_edit.cpp`, `action_map_editor.cpp` | ✅ | The same capture UI in the editor Input panel (ImGui) and in-game (RmlUi). Clash detection per action set | S-M | **High** |
| Controller setup | SDL's built-in database only | `ui/options.cpp:476-592` PadSetupScreen (press each button, saved per pad name) | gamecontrollerdb | ✅ | Port the wizard; save to user `padmaps.json`; used when SDL has no mapping | S | Med |
| Menu navigation by pad | ImGui `NavEnableGamepad` with default SDL backend feed (`K app.cpp:115`). The pad also drives editor panels while playing. WT:ui adds RmlUi spatial nav and per-player routing | `ui/theme.cpp:348-395` `feedNav` (one feeder; the double-feeder bug made ImGui's queue grow; repeat curve), `ui/ui_main.cpp:431-478` `padNavAfterScreens` (focus restore, first highlight), `ui/screen.h` `navKeep` | – | ✅ (ImGui APIs exist in 1.91.9b) | Port `feedNav` + `padNavAfterScreens` for every ImGui game menu and editor modal. Mute ImGui pad nav while the game owns the pad | S | High |
| On-screen keyboard | None | `ui/osk.{h,cpp}` (types through ImGui's queue into any box; 3 pages; full pad map) | – | ✅ ImGui; RmlUi needs a small adapter | Port for ImGui; for RmlUi, feed `ProcessTextInput` from the same layout | S-M | High (names, chat, server address) |
| Button prompts | None (text) | `padButtonName(k, layout)` per Xbox / PlayStation / Nintendo | – | ✅ | `ui.glyph(action)` → icon of the last-used device; RmlUi `{{glyph('jump')}}`; re-render on device change | S | High |
| Game shell (menus) | 4-button ImGui pause. WT:ui: `pause.rml`, `settings.rml` (language, scale), `inventory`/`dialogue` demos | `ui/title.cpp`, `worlds.cpp`, `multiplayer.cpp` (paged server browser, LAN, Joining…), `menus.cpp` (pause, How to play, What's new) | – | Logic ✅; look re-skin | Default RmlUi shell in `data/ui/shell/`: Title → Continue / Load (`saves::list` thumbnails) / New / Options / Multiplayer (host, LAN list, join with OSK) / Credits (from NOTICES) / Quit. Every template gets it; projects override per file | M | **Very high** |
| Settings / options | `settings.json` keys: uiScale, vsync, mouseSensitivity, fov, playerName | `ui/options.cpp` pages General, Player, Audio, Video, Controls, Accessibility, Packs, Language, Search; reset per row; `launcher/options.cpp:23-60` GPU → preset | – | ✅ | `data/settings_schema.json` (page, category, row, type, default, tip, apply = live/restart) → generated RmlUi options page and an editor "Game Settings" preview. Bus volumes, invert Y, pad sensitivity, FOV, render scale, FPS cap, pause/mute when unfocused | M | **High** |
| Accessibility | uiScale only | `ui/captions.cpp` (captions with direction), colour-blind filter (`colour_filter.glsl`, REUSE row), shake/tilt/bob toggles, text size and fonts, auto UI zoom (`common/ui_scale.h`), toggle sneak/sprint, `ui/hud_edit.cpp` (move HUD pieces by pad) | – | ✅ | One `Accessibility` settings block read by camera, post, audio and UI. `caption` field on AudioSource and synth recipes; colour-blind pass in `render_post.cpp` | M | High |
| Localisation | WT:ui: `data/lang/<code>.json` (engine + project), fallback, `ui.lang` | English only | RESEARCH §27 (CLDR plurals, HarfBuzz) | ✅ | Add: missing-keys report (`ui.lang.check`), pseudo-locale (long + accented) for layout tests, plurals, a CJK/Cyrillic fallback font (Noto) | S-M | Med |
| Photo mode | `screenshot` only | `client/photo_mode.h`, `ui/photo_mode.cpp` (free camera, time of day, fog, FOV, filter, pad) | – | ✅ | Engine photo mode reusing the editor fly camera + DayCycle + post settings; works by pad | S-M | Low-Med |
| Split-screen UI | Per-player views; per-player UI ⬜ (WT:ui adds per-player RmlUi surfaces) | `ui/profiles.{h,cpp}` (name and look per local player), `client/split.cpp` | – | ✅ | Per-player profile (name, sensitivity, invert, bindings) used by the shell's "Press Start to join" | S | Med |

### 1e. Audio
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Engine | miniaudio, 128 voices, 6 buses, reverb send, ducking, limiter, 3D, streaming; Audio panel (buses, music, beds, synth browser, voices) | `audio/ambience.cpp` (sound travels round corners, muffled behind rock: block-world flood, ideas only) | Godot `servers/audio/effects/*` (EQ, compressor, filter, delay, chorus, distortion, phaser, pitch shift, spectrum, record); Steam Audio (§27) | ✅ | Per-bus effect slots from Godot (low-pass for underwater/helmet, EQ, compressor). Occlusion by physics ray, then Steam Audio | M | Med |
| Synth / music authoring | Composer + 41 instruments + 78 styles + beds ported; editing recipes means editing JSON | `launcher/music_studio.cpp` + `audio/song.{h,cpp}` (piano roll, MIDI in/out, analyse a recording, write a piece to a mood); `launcher/sound_studio.cpp` (trim, fade, low-pass, normalise, import WAV/MP3/FLAC, override) | Godot `modules/interactive_music/audio_stream_interactive.cpp` (transitions on the beat), `audio_stream_playlist.cpp`, `audio_stream_synchronized.cpp` (stems) | ✅ (song.cpp sits on the same music.cpp that was ported) | (1) "Sound Designer" panel: recipe parameters with sliders and live preview, save to the project's `sfx.json`. (2) Port Music Studio as an editor panel. (3) MusicZone transition rules (on bar or beat, stingers) from Godot | M-L | Med (High for the owner's games) |

### 1f. Scripting, help and shipping
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Ease |
|---|---|---|---|---|---|---|---|
| Scripting / modding UX | C++ hot reload; WT:script Luau with Scripts panel, `script.new/check/errors`, 7 examples | `launcher/modstudio.cpp` (templates, syntax check, installed mods on/off), `modstudio_docs.cpp` (API pages), `mod/modloader.cpp` | Lumix `CodeEditor` (Lua tokenizer, breakpoints) | ✅ | "New script from template" gallery; generated API reference + Luau type definitions (autocomplete); mods = overlay folders (scripts, data, assets) with an enable list in the shell | M | High |
| Help / docs | Field tooltips, component help line, `help` command; `docs/` written for developers | `ui/help_book.cpp` (How to Play), `modstudio_docs.cpp`, `launcher/news.cpp` (tiny markup renderer), launcher tips | Godot `editor/doc/editor_help.cpp`, `editor_help_search.cpp` | ✅ | Help menu: Getting Started per template (checklist that ticks itself), searchable reference generated from `componentTypes()`, commands, behaviours and the Lua API, `docs/*.md` viewer, a "?" on every panel header | M | **Very high** |
| Export / packaging | Linux folder + `play.sh` (`K project.cpp:147`); full editor binary; no notices; no Windows | `launcher/updater.*` (GitHub releases, SHA-256, versions/, rollback), `process.*`, `dokuquest.rc` (icon) | Godot `editor/export/editor_export_preset.cpp`, `export_template_manager.cpp` | ✅ | `--release` (no editor, no live API, hides "Open in editor"); copy NOTICES + licences; strip `data/samples` and unused assets; `.tar.gz`/AppImage + `.desktop` + icon; version from `project.json`; Windows later | M | **High** |
| Player launcher | None (VISION: later) | `launcher/launcher_main.cpp`, `home.cpp`, `news.cpp`, `updater.cpp`, `options.cpp` (GPU preset), `server_tab.cpp` / `server_dash.cpp` / `server_views.cpp` (in-process dedicated server: players, map, console, settings, plugins) | – | Logic ✅; theme re-skin; depends on dq Settings | `kosmos-launcher` configured by `project.json` (`launcher: {news, updateRepo, logo}`). Port updater, news, process, GPU preset and server dashboard; the editor's Network panel can reuse the dashboard | L | Med (later) |

## 2. What DokuQuest does better than Kosmos (exact files)
All paths are under `DokuQuest-Smooth/src/`.

| Area | Files | What to take | What to leave |
|---|---|---|---|
| Input | `input/input.h` (InputSource, PadState drift, rest, oskMute, hush), `input/input.cpp`, `input/keynames.cpp` | kb + pad merge per local player, pads that only drive after deliberate use, worn-stick drift, Nintendo swap, padStyle, latched clicks, background pads, `releaseAll` on focus loss, toggle/double-tap latches | The fixed `Act` enum: keep Kosmos's named actions |
| Options and rebinding | `ui/options.cpp` (capture :72-92, Controls :350-426, pad wizard :476-592), `ui/paged.{h,cpp}` (pages, categories, rows, reset, search; pad: d-pad rows, left/right change, Y reset, LB/RB pages), `launcher/options.cpp:23-60` (GPU → preset) | Structure, capture flow, clash rules, reset/search UX, GPU heuristics | The classic look, block-game rows |
| ImGui gamepad glue | `ui/theme.cpp:348-395` (`feedNav`, repeat curve, manual gamepad mode), `ui/ui_main.cpp:282-300, 431-478` (`padNavAfterScreens`), `ui/screen.h` (navKeep) | Directly portable to Kosmos's ImGui pause and editor modals | – |
| Text entry by pad | `ui/osk.{h,cpp}`, `ui/file_browser.{h,cpp}`, `ui/file_pick.{h,cpp}` (also SDL_DROPFILE, zenity/kdialog) | Everything | Skin-specific preview |
| Help and onboarding | `ui/help_book.cpp`, `ui/book.{h,cpp}`, `ui/book_pages.*`, `ui/menus.cpp` (How to play, What's new), `launcher/news.cpp` | Bookmark-per-subject manual pages, What's new from a notes file | The parchment-book art |
| Accessibility | `ui/captions.cpp`, colour-blind filter (`assets/shaders/colour_filter.glsl`), `ui/hud_edit.cpp`, options Accessibility page | All | – |
| Player screens | `ui/title.cpp`, `ui/worlds.cpp`, `ui/multiplayer.cpp`, `ui/profiles.*`, `ui/photo_mode.cpp`, `client/photo_mode.h` | Flows and features for the RmlUi shell | Block-world settings |
| AI bridge and tools | `client/engine_bridge.cpp`, `launcher/mcp_server.cpp`, `launcher/engine_tools.cpp` (local LLM discovery, "take code into the editor to review") | MCP stdio pattern, local-model panel (optional) | Port 25590 protocol (Kosmos HTTP is richer) |
| Test tooling | `client/test_script.cpp`, `imgui_hooks/nav_hooks.{h,cpp}`, `ui/layout_check.{h,cpp}`, `tools/bench` | `test.run`, nav expectations, text-layout checks | – |
| Mod Studio | `launcher/modstudio.cpp` (templates, syntax check, data forms), `modstudio_docs.cpp`, `mod/modloader.cpp`, `launcher/sound_studio.cpp`, `music_studio.cpp`, `texture_studio.cpp`, `audio/song.*` | Data forms → JSON-schema forms; Sound/Music studios → editor panels; pixel painter for 2D sprites (WT:twod) | QuickJS (Kosmos chose Luau) |
| Launcher and shipping | `launcher/updater.{h,cpp}` (SHA-256, versions, rollback, hand-off), `process.*`, `home.cpp`, `server_*.cpp` | Updater + dashboard | The GitHub repo name, the dirt look |
| Robustness | `common/common.cpp:47-70` crash handler | Port now | – |
| Settings polish | `client/app.cpp` pause/mute on lost focus, low latency, FPS cap, render scale | Add to the settings schema | – |

REUSE.md lists input, OSK, launcher, updater, MCP and test harness as "todo". It does **not** list the options/paged kit, pad wizard, ImGui nav glue, help book, captions, HUD editor, photo mode, file browser, layout check, nav hooks, Mod Studio or the studios. Add those rows.

Where **Kosmos is already better**:
- the live HTTP API (deferred screenshots, input injection, agent badge);
- hot swap and restart-into-session;
- the reflection inspector and the docking editor;
- save games;
- Luau sandboxing (WT:script);
- RmlUi with localisation (WT:ui; DokuQuest is English-only).

## 3. Making a small game of each type in Kosmos today: friction review
"Today" means the main checkout, with worktree work noted. Each walk starts from Project > New project.

### 3.1 Sandbox (space or flat)
1. Choose "Space" or "Flat" → it plays at once with the built-in Character. ✅
2. Shape the world: Terrain tool with Dig, Add, Flatten and Paint.
   - Friction: Smooth is hidden.
   - Radius only changes through the slider (no hotkeys).
   - No eyedropper, falloff or stamps.
   - The editor camera can't be flown by pad.
3. Let the **player** dig and build: impossible without C++. The multitool and builder live in `projects/kosmos/game`; the new project's `game.cpp` has only `Spinner`.
4. Items, inventory, hotbar, pickups: none in the engine (WT:script `pickup.lua` is an example only).
5. Materials: hand-edit `data/materials.json` in the Code panel (no material editor, no form).
6. Ship it: `project.export` → a folder with an editor inside, no title or options menu, and a pad can't pause.

**Missing:**
- engine behaviours `TerrainTool` (dig/add/flatten/paint, props for radius and speed) and `BuildTool` (grid voxels), moved out of `projects/kosmos` the way Car was;
- `Inventory` + `Hotbar` components and a `Pickup` behaviour;
- a "Sandbox" template wiring them with the game shell;
- a materials form and the brush UX listed in §1.

### 3.2 Driving
1. Flat template → `vehicle.spawn car` (console only; no Create > Vehicle, no vehicle prefab in Assets).
2. Tuning: the Vehicle component fields (good tooltips), but no presets (sport, truck, offroad).
3. Track: no road tool in main (WT:world adds Spline + RoadGenerator). "Checkpoint" only counts enters; there is no lap, timer, ghost or race-state system.
4. Controller: in editor Play the pad does nothing (P1 bug). `throttle`/`brake` on triggers work as axes, but `pressed()` on triggers repeats. No steering-wheel or force-feedback support (SDL haptic).
5. HUD: the car HUD exists. No minimap, no speed in km/h vs mph setting.

**Missing:**
- Create > Vehicle prefabs (car, truck, bike, tank);
- a `RaceTrack` kit (ordered checkpoints, laps, timer, best lap saved through `saves::addHook`);
- a "Driving" template (flat world + road spline + track + car + race HUD in RmlUi);
- pad and wheel support for P1.

### 3.3 Voxel shooter (BattleSpades-like)
1. Flat template, Terrain style = Blocks ✅. Block destruction exists through brush edits; falling chunks come with WT:voxel.
2. Weapons, health, damage, respawn, teams, score: **nothing**. Everything must be written in C++ (or Lua from WT:script).
3. Crosshair, hit markers, kill feed: draw your own with ImGui foreground (`addHud`).
4. Netcode: host/join via console. Prediction and lag compensation are in WT:netcode.

**Missing:**
- `Health` component (damage events, death, respawn at SpawnPoint with team);
- `Weapon` behaviour (hitscan via `physics.ray` and voxel dig; projectile via RigidBody; ammo; recoil; rumble);
- `Team`/`Match` rules (score limit, timer);
- an "Arena shooter" template with a crosshair/scoreboard RmlUi HUD and the multiplayer shell.

### 3.4 RPG
1. Flat template → NavAgent NPCs (Wander, Patrol) ✅; animation graphs in WT:anim; a `dialogue.rml` demo in WT:ui.
2. Stats, dice, inventory, items, quests, dialogue trees, interaction prompts ("E / Ⓧ Talk"), NPC schedules, behaviour trees: none.
3. Authoring data means hand-written JSON (no forms).

**Missing:**
- an `Interactable` component (prompt text + action + glyph);
- `Stats`, `Inventory`, `ItemDef` data with schema forms;
- a `Dialogue` asset (ink via inkcpp per §27) with an RmlUi dialogue box;
- `Quest` data with a journal screen;
- an "RPG village" template.

### 3.5 Online world
1. Any template → Network panel or `net.host` / `net.join`; dedicated server `--server` ✅.
2. Players in a released game have no Host/Join/LAN screen, no name entry (no OSK for pads) and no chat UI (`net.say` is a command).
3. Testing needs a second window by hand. There is no "Run host + 2 clients", and saves don't cover network sessions.
4. Server administration is through stdin. There is no dashboard (DokuQuest has `server_dash.cpp`).

**Missing:**
- the shell's Multiplayer screen (LAN list from `net.lan`, join by address with OSK, player name, chat box);
- Run N instances in the editor;
- a server dashboard panel (players, kick, chat, console) reused by the launcher later;
- an "Online" template.

### 3.6 2D
- Main checkout: nothing.
- WT:twod brings Box2D v3, Sprite, Tilemap with autotiles, Camera2D, Light2D, Platformer2D, TileDigger2D, a 2D editor mode and a `2d` template.

**Likely missing** (check when it merges):
- Tiled (`.tmj`) and LDtk import;
- a tile palette painter that works with a pad;
- a sprite-sheet slicer;
- pixel-perfect camera and snap settings;
- top-down vs platformer template variants;
- a pixel painter (DokuQuest `texture_studio.cpp` is a ready ImGui pixel editor: pencil, fill, picker, mirror, undo, PNG in and out).

### 3.7 Friction common to all six
- No Create menu, no Help menu, and no Getting Started.
- Behaviour tunables are invisible. Asset fields need typed paths.
- Build errors are not clickable. The code editor has no highlighting.
- Any crash loses the session.
- Undo can eat an agent's work.
- No OS drag-and-drop import.
- Exported games lack the shell, options, rebinding, accessibility and notices.
- Controller: P1 has no pad, a pad can't pause, there is no OSK and there are no glyphs.

## 4. Notes for the worktrees now in progress
- **WT:editor** (large and good). Not yet there:
  - Create menu, Help menu;
  - typed behaviour props, asset and entity field types, per-field reset;
  - entity-scoped undo with author;
  - OS drag-and-drop import;
  - Problems panel and crash restore;
  - Lumix CodeEditor;
  - rebindable shortcuts (one Action registry for menus, palette and API);
  - gamepad fly camera;
  - the Smooth brush (`editor_panels.cpp:479`);
  - capture-style rebinding in the Input panel.
- **WT:ui** (RmlUi, pad nav, l10n). Not yet there:
  - OSK, button glyphs per pad style;
  - a Controls page with capture and clashes, and the pad setup wizard;
  - a settings schema covering audio, video and accessibility (`settings.rml` has language and scale only);
  - a shell (title, load slots, multiplayer, credits);
  - `ui.check` layout testing (DokuQuest `layout_check` idea) and a pseudo-locale.
  - One lesson from DokuQuest (`theme.cpp:357-362`): feed the pad to ImGui from **one** place only, or ImGui's input queue grows and menus "stop responding".
- **WT:script**:
  - typed props in the inspector (not raw JSON);
  - template gallery;
  - generated API docs and Luau definitions;
  - breakpoints (Lumix `CodeEditor::setBreakpoint`);
  - mod overlay folders.
- **WT:twod**: see §3.6.
- **WT:anim**: for graph and timeline UI, R `esoterica/Code/EngineTools/NodeGraph/*` (state-machine and flow graphs, comments) and `Timeline/*` (MIT, ImGui) are the closest drop-in. They need Esoterica's TypeSystem replaced with KFIELD.

## 5. Prioritised top 15 (with sources to port)

**1. Input v2 + the P1 controller fix (M).**
- Port DQ `input/input.{h,cpp}` ideas into `K engine/platform.{h,cpp}`.
- `LocalPlayer` gets `kb` + `pads[]`; player 1 = keyboard + the first pad used.
- Fix the axis `pressed()` bug (keep the previous axis values, with hysteresis).
- Add per-action dead zone, hold/toggle, action sets, and load Godot `core/input/gamecontrollerdb.txt`.
- Make Start/menu pause work for any player (`K app.cpp:896`), and add the join loop in editor Play.

**2. Crash safety + Problems panel (S-M).**
- DQ `common/common.cpp:47-70` → handler that writes `session.json` + backtrace + current behaviour; Restore on the next start.
- Per-behaviour exception guard.
- Problems panel parsing gcc, GL, Lua and JSON errors, with click-to-line.

**3. Game shell + release export (M).**
- Default RmlUi shell (title, continue/load with save thumbnails, options, multiplayer, credits, quit) from the flows of DQ `ui/title.cpp`, `worlds.cpp`, `multiplayer.cpp`, `menus.cpp`.
- `--release` hides "Open in editor" (`K app.cpp:1008`) and turns off the live API.
- Copy `third_party/NOTICES.md` and licences in `exportProject` (`K project.cpp:147`); add tar.gz/AppImage and an icon.

**4. Settings schema + options + rebinding + pad wizard (M).**
- DQ `ui/options.cpp` (capture :72-92, clashes :374-424, wizard :476-592) and the `ui/paged.h` structure → `data/settings_schema.json` → generated RmlUi page.
- The same capture UI in the editor Input panel.
- GPU preset from DQ `launcher/options.cpp:23-60`.

**5. Controller everywhere (S-M).**
- DQ `ui/theme.cpp:348-395` `feedNav` + `ui/ui_main.cpp:431-478` for ImGui menus and modals.
- DQ `ui/osk.*` for ImGui and RmlUi text.
- Glyph prompts (`padButtonName` per style).
- Editor gamepad camera and tool control; mute ImGui pad nav while the game owns the pad.

**6. Typed behaviour props + richer inspector (S-M).**
- `PropSpec` on `Behaviour` (`K scene.h:211`); Lua props inference.
- `FieldType::Asset`/`Entity`/`List`/`Curve`, ported from R `lumix/src/editor/property_grid.cpp` (:364, :433, :505).
- Per-field default with reset (DQ `ui/paged.h` reset idea); inspector filter.

**7. Entity-scoped undo with authorship (M).**
- R `lumix/src/editor/world_editor.cpp` (`IEditorCommand` + merge + groups) and R `esoterica/Code/EngineTools/Core/UndoStack.{h,cpp}`.
- Only touched entities are stored; each step is tagged human or agent; batches from WT:editor become one group.

**8. Help + Getting Started (M).**
- Help menu, a `docs/*.md` viewer (start from DQ `launcher/news.cpp`'s mini-markup renderer).
- Searchable reference generated from component types, fields, commands, behaviours and Lua API (Godot `editor/doc/editor_help_search.cpp` for UX).
- Self-ticking checklists per template; DQ `ui/help_book.cpp` for an in-game "How to play".

**9. Create menu + genre templates/kits (M-L).**
- Create menu of prefabs in `data/create/`.
- Engine `TerrainTool`/`BuildTool`/`Inventory`/`Pickup`, from `projects/kosmos/game` (Sandbox).
- `RaceTrack` (Driving), `Health`/`Weapon`/`Team` (Shooter), `Interactable`/`Dialogue`/`Quest` (RPG), Multiplayer shell (Online).
- One template each.

**10. Drag-and-drop asset import (S, then M).**
- SDL_DROPFILE and Import… from DQ `ui/file_pick.{h,cpp}` → copy into `assets/`, thumbnail, prefab.
- Later, `.meta` import settings after R `lumix/src/editor/asset_compiler.cpp`.

**11. Agent tooling: MCP + playtests + change feed (M).**
- `tools/kosmos-mcp`, porting the DQ `launcher/mcp_server.cpp` pattern, with tools generated from `help`.
- `/events` change feed.
- `test.run` from DQ `client/test_script.cpp`, with `expect nav` (DQ `imgui_hooks/nav_hooks.cpp`) and `ui.check` (DQ `ui/layout_check.cpp`).

**12. Terrain and build tool UX (S-M).**
- Show Smooth; hotkeys; falloff; eyedropper; swatch palette; box/line/extrude build.
- Mesh stamps from R `godot_voxel/edition/mesh_sdf.cpp` and `voxel_tool_lod_terrain.cpp`.
- Brush model from R `terrain3d/src/terrain_3d_editor.cpp`.

**13. Code editor (M).** Port R `lumix/src/editor/utils.cpp` `CodeEditor` (C++/Lua/GLSL tokenizers, error underlines, multi-cursor) into the Code panel, linked to Problems.

**14. Accessibility pack (M).**
- DQ `ui/captions.cpp` (+ a `caption` field on AudioSource and recipes).
- Colour-blind pass (DQ `colour_filter.glsl` → `K render_post.cpp`).
- Shake, bob and tilt scale; text size; auto UI zoom (DQ `common/ui_scale.h`); hold/toggle per action.
- Later, a HUD layout editor (DQ `ui/hud_edit.cpp`).

**15. No-code data + audio authoring (M-L).**
- JSON-schema form editor for `data/*.json` (DQ `launcher/modstudio.cpp:198-270` idea).
- Sound Designer panel for synth recipes with live preview.
- Port DQ `audio/song.*` + `launcher/music_studio.cpp` (piano roll, MIDI) as an editor panel.
- Godot `servers/audio/effects/*` per-bus effects; `modules/interactive_music` beat-synced transitions for MusicZone.

**Next after the 15:**
- the `kosmos-launcher` (DQ updater, news, server dashboard);
- photo mode (DQ `ui/photo_mode.cpp`);
- Run N instances (Godot `editor/run/run_instances_dialog.cpp`);
- a project browser with backups;
- an Action registry with rebindable editor shortcuts (Lumix `action.h`, `settings.cpp:22`);
- nested prefab overrides (Lumix `prefab_system.cpp`);
- a profiler timeline (Lumix `profiler_ui.cpp`) / Tracy;
- named layouts.

## 6. Appendix: defects found (line references, main checkout)
- `engine/platform.cpp:227`: axis bindings return 0 for `prev`, so `Actions::pressed` repeats every frame on triggers and sticks.
- `engine/platform.cpp:210-220` + `app.cpp:494`: player 1 never reads gamepads, so solo pad play is impossible in editor Play.
- `engine/app.cpp:896`: pause opens only from `players[0]`'s pad (always -1), so a pad cannot pause; Start on an unjoined pad adds a split-screen player instead (`:902-910`).
- `engine/app.cpp:115` + default SDL ImGui backend: the pad also drives ImGui nav in editor panels during Play.
- `engine/app.cpp:1008`: "Open in editor" in released games. `app.cpp:167`: the live API is on unless `--no-live`.
- `engine/project.cpp:147-177`: export omits `third_party/NOTICES.md` and the licence texts.
- `engine/editor.cpp:538` (and WT:editor `editor_panels.cpp:479`): `EditKind::Smooth` is not offered.
- `engine/editor.cpp:503-504`: Script props are read-only in the inspector.
- `engine/controllers.cpp:45`: pad look is linear at a fixed 2.6 rad/s (no sensitivity, invert or response curve).
- `engine/editor.cpp:87-107`: whole-scene snapshot undo reverts concurrent agent edits.
- `engine/app.cpp:302-317`: the build log is grepped for "error" (false positives such as file names containing "error"); no structured `file:line`.
