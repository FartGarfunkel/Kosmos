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
| ENet | 1.3.18 | MIT | multiplayer transport (`engine/net*.cpp`) |
| miniupnpc | 2.3.5 (tag miniupnpc_2_3_5, github.com/miniupnp/miniupnp; library sources only) | BSD-3-Clause | UPnP port mapping for hosts |
| miniz | 3.0.2 | MIT | compression (saves, net) |
| miniaudio | 0.11.21 | MIT-0 | audio device, WAV/MP3/FLAC decoders (`engine/audio.cpp`) |
| Recast/Detour (+DetourCrowd) | v1.6.0 (recastnavigation release) | zlib | navigation meshes, paths, crowd steering |
| Luau | 0.749 (github.com/luau-lang/luau, tag 0.749; Common, Ast, Bytecode, Compiler, VM only) | MIT (+ Lua 5.1 MIT, `lua_LICENSE.txt`) | scripting (`engine/script*.cpp`), built with double-precision vectors |
| Box2D | v3.2.0 (github.com/erincatto/box2d, `src/` + `include/` only) | MIT | 2D physics (`engine/twod_physics.cpp`) |
Fonts in assets/fonts: Roboto Medium (Apache-2.0, from ImGui), Noto Sans Mono Medium (SIL OFL, see OFL-NotoSansMono.txt).
