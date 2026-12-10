# Vendored libraries (all in the tree; nothing is fetched at build time)
| Library | Version | Licence | Used for |
|---|---|---|---|
| SDL2 | 2.30.9 (from DokuQuest) | zlib | window, GL context, input, gamepads |
| Dear ImGui | v1.91.9b-docking | MIT | editor UI, HUD |
| ImGuizmo | master, 2026-12-09 | MIT | move/rotate gizmos |
| glad | 2.0.8, GL 4.6 core (from DokuQuest) | MIT / Apache-2.0 | OpenGL loader |
| Jolt Physics | v5.3.0 (double precision) | MIT | physics |
| FastNoiseLite | master, 2026-12-09 | MIT | terrain noise |
| GLM | 1.0.1 | MIT | maths |
| nlohmann/json | 3.11.3 | MIT | JSON everywhere |
| stb (image, image_write, truetype, perlin, vorbis) | master | MIT / public domain | PNG screenshots, texture decoding |
| stb_vorbis | 1.22 (from DokuQuest) | MIT / public domain | Ogg Vorbis decoding (compiled into miniaudio, `miniaudio/miniaudio_impl.c`) |
| cgltf | 1.15 | MIT | glTF 2.0 model loading (engine/assets.cpp) |
| ufbx | 0.24.0 (github.com/ufbx/ufbx, master 2026-12-10; ufbx.c + ufbx.h) | MIT or public domain (Unlicense) | FBX import (`engine/import_fbx.cpp`) |
| pl_mpeg | master 2026-12-10 (github.com/phoboslab/pl_mpeg, single header) | MIT | MPEG-1 video + MP2 audio playback (`engine/video.cpp`) |
| ENet | 1.3.18 | MIT | multiplayer transport (`engine/net*.cpp`) |
| miniupnpc | 2.3.5 (tag miniupnpc_2_3_5, github.com/miniupnp/miniupnp; library sources only) | BSD-3-Clause | UPnP port mapping for hosts |
| miniz | 3.0.2 | MIT | compression (saves, net) |
| meshoptimizer | master c7d40a1 (2026-12-08; github.com/zeux/meshoptimizer, `src/` only) | MIT | model LOD generation: `meshopt_simplify` (`engine/assets_lod.cpp`) |
| bc7enc | master f66c2e4 (2022-07-03; github.com/richgel999/bc7enc: `bc7enc.c/.h`, `rgbcx.h`, `rgbcx_table4.h`, LICENSE; `rgbcx.cpp` is ours) | MIT (or Unlicense) | model textures block-compressed: BC7, BC5, BC4 (`engine/assets_texcomp.cpp`) |
| tinyexr | v1.0.9 (5fcb4dc, 2024-07-24; github.com/syoyo/tinyexr: `tinyexr.h`; `tinyexr.cc` is ours; uses our miniz) | BSD-3-Clause (+ OpenEXR parts BSD, ILM) | .exr HDRI skies (`engine/render_sky.cpp`) |
| miniaudio | 0.11.21 | MIT-0 | audio device, WAV/MP3/FLAC decoders (`engine/audio.cpp`) |
| Recast/Detour (+DetourCrowd) | v1.6.0 (recastnavigation release) | zlib | navigation meshes, paths, crowd steering |
| Luau | 0.749 (github.com/luau-lang/luau, tag 0.749; Common, Ast, Bytecode, Compiler, VM; Analysis + Config for type checking, library `luau_analysis`) | MIT (+ Lua 5.1 MIT, `lua_LICENSE.txt`) | scripting (`engine/script*.cpp`), built with double-precision vectors |
| Box2D | v3.2.0 (github.com/erincatto/box2d, `src/` + `include/` only) | MIT | 2D physics (`engine/twod_physics.cpp`) |
| RmlUi | 6.3 (github.com/mikke89/RmlUi tag 6.3; Include/, Source/Core, Source/Debugger, Backends/RmlUi_Renderer_GL3.*) | MIT (the debugger embeds the font Courier Prime Code, SIL OFL 1.1) | game UI: .rml/.rcss documents, data bindings (`engine/ui*.cpp`). **Patched** (grep "Kosmos patch"): `RmlUi_Renderer_GL3` EndFrame composites into the framebuffer bound at BeginFrame instead of 0, so the UI draws into views and textures; the box-shadow cache (`GeometryBoxShadow.h`, `BoxShadowHash.h`, `BoxShadowCache.cpp`) is keyed by render manager too, since Kosmos gives every context its own renderer (shared cached geometry drew white panels in split-screen) |
| FreeType | 2.15.0 (download.savannah.gnu.org; CMakeLists.txt, include/, src/ without src/tools, builds/{cmake,unix,windows,wince,mac} essentials) | FreeType License (FTL, BSD-style; chosen over GPLv2) | font rasterising for RmlUi; zlib/bzip2/png/harfbuzz/brotli off |
| BehaviorTree.CPP | 4.11.1 (github.com/BehaviorTree/BehaviorTree.CPP tag 4.11.1; `include/`, `src/` without the Groot2/ZeroMQ, SQLite, flatbuffers and minitrace loggers and without `manual_node` (ncurses); `3rdparty/tinyxml2` (zlib) and `3rdparty/minicoro` (MIT-0 / public domain)) | MIT | AI brains: behaviour trees in XML (`engine/kit_brain.cpp`). Uses Kosmos's nlohmann json (`BTCPP_SYSTEM_JSON`). **Patched** (grep "Kosmos patch"): `BehaviorTreeFactory::unregisterBuilder` may remove builtin nodes, so Kosmos replaces Sleep/Delay/Timeout (a timer thread each, wall clock) with game-clock versions |
| cpp-httplib | v0.70.0 (github.com/yhirose/cpp-httplib, `httplib.h` + `LICENSE` only) | MIT | HTTP client for game code (`engine/http.cpp`); built without TLS (no OpenSSL/mbedTLS vendored): http:// only |
| glslang | 16.7.0 (github.com/KhronosGroup/glslang tag 16.7.0; `glslang/` without HLSL, `SPIRV/` without the C interface, LICENSE.txt + LICENSES/) | BSD-3-Clause / BSD-2-Clause / MIT / Apache-2.0 (the Bison-generated parser has the Bison exception; LICENSE.txt) | **build tool only, never in the engine or an export**: `tools/shadercheck.cpp` (`kosmos_shadercheck`) compiles every shader variant to SPIR-V for Vulkan (portability check in `tools/run_tests.sh` and CI) |
Fonts in assets/fonts: Roboto Medium (Apache-2.0, from ImGui), Noto Sans Mono Medium (SIL OFL, see OFL-NotoSansMono.txt).
| cpp-httplib | v0.70.0 (github.com/yhirose/cpp-httplib, `httplib.h` + `LICENSE` only) | MIT | HTTP(S) client for game code (`engine/http.cpp`); TLS through Mbed TLS (below) |
| HarfBuzz | 15.2.0 (github.com/harfbuzz/harfbuzz release tarball; `src/` without `wasm/`, built amalgamated from `harfbuzz.cc` with FreeType) | MIT ("Old MIT", COPYING) | text shaping for the game UI (complex scripts, right-to-left), via rmlui_harfbuzz |
| SheenBidi | 3.1.0 (github.com/Tehreer/SheenBidi tag v3.1.0; `Headers/`, `Source/`, built as one unit) | Apache-2.0 (LICENSE, NOTICE) | the Unicode bidirectional algorithm: lines mixing right-to-left and left-to-right text (`engine/text.cpp`) |
| rmlui_harfbuzz | RmlUi 6.3 `Samples/basic/harfbuzz/src` (without main.cpp) | MIT (LICENSE.txt) | RmlUi's HarfBuzz font engine (shaping, fallback faces, per-script direction); Kosmos subclasses it in `engine/text.cpp` (bidi and face runs). **Patched** (grep "Kosmos patch"): `FontFaceHandleHarfBuzz::GetFreeTypeFace` |
| Mbed TLS | 3.6.8 LTS (github.com/Mbed-TLS/mbedtls release tarball; `include/`, `library/`) | Apache-2.0 (LICENSE) | HTTPS for `engine/http.cpp` (cpp-httplib's Mbed TLS backend). `kosmos_mbedtls_config.h` (MBEDTLS_USER_CONFIG_FILE) adds the pthread threading layer |
Fonts in assets/fonts: Roboto Medium (Apache-2.0, from ImGui), Noto Sans Mono Medium (SIL OFL, see OFL-NotoSansMono.txt), fallback faces Noto Sans JP Medium cut to kana + JIS level-1 kanji (fontTools subset) and Noto Sans Arabic Medium (SIL OFL, see OFL-NotoSansJP-NotoSansArabic.txt).
