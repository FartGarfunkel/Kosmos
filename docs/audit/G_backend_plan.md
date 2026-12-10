# Audit G: the graphics backend plan (MUST #33): Diligent Engine for the renderer, and Android

Written 2026-12-10 by the platform agent. Scope: what our OpenGL 4.5 renderer uses, what each of it becomes in
Diligent Engine (Apache-2.0) on each backend, what has no equivalent on GLES 3 / WebGL2 / WebGPU, a phased order
with sizes, and whether Android arm64 can build today. Phase 1 groundwork is done (geometry shaders gone,
`tools/shadercheck.cpp` in `run_tests.sh` and CI); the renderer itself is not ported yet (polishB is editing it).

Sizes: **S** ≤ 1 agent-day, **M** 2–4, **L** 5–10, **XL** > 10.

## 1. What we have (measured on this branch)

| | |
|---|---|
| GL call sites | 1,785 in 36 files (`ui_render` 156, `vfx_particles` 145, `render` 120, `render_water` 116, `render_pbr` 112, `render_space` 104, `twod_render` 86, `render_sky` 85, `vfx_render` 79, `voxel_render` 76, `render_post` 70, ...) |
| of which DSA (`glCreate*`, `glNamed*`, `glTexture*`, `glVertexArray*`) | 595: OpenGL 4.5 only; GLES and WebGL2 have none of them |
| plain uniforms set from C++ (`Shader::set`, `glProgramUniform*`) | ~400 call sites; every one becomes a constant-buffer field |
| shader files / program objects | 52 GLSL files (7,600 lines; 39 programs, the rest included), 83 `Shader` objects; `render.shaderdump` lists every variant compiled in a session |
| compute passes | 11 files dispatch compute (sky LUTs, GTAO, TAA/FSR, terrain textures, FFT ocean, particles, clouds, wind, exposure, culling) |
| geometry shaders | **none** (the last one, `voxel.glsl`'s grid/prop stage, became vertex pulling on 2026-12-10) |

`tools/run_tests.sh` now dumps every compiled variant and runs `build/bin/kosmos_shadercheck` (glslang 16.7.0,
vendored as a build tool). Result on the sandbox editor session (Linux and Windows/Wine identical):

| Check (80 program variants: all 39 program files, every define set the engine's code names, every material variant compiled in the session) | Result |
|---|---|
| SPIR-V for Vulkan with relaxed rules (glslang assigns bindings/locations, gathers plain uniforms into one block) | **80 / 80 compile** (2.0 MB of SPIR-V). Nothing GL-only is left that a SPIR-V path cannot carry |
| Strict Vulkan GLSL | 5 / 80 clean (the 4 sky LUTs, the curl-noise bake). The rest need, per variant: plain uniforms moved into blocks (63), `layout(location)` on stage in/outs (14), `gl_VertexID` → `gl_VertexIndex` (2: the FSR fullscreen triangle; more are hidden behind earlier errors: 43 `gl_VertexID` uses in all), a sampler `binding` (1: colour_filter). Counts are lower bounds: a stage stops at its first fatal error |
| Most resources one stage of one program uses | 9 sampled textures (fragment; post/tonemap), 6 (compute); 2 storage images (compute); storage buffers 6 (vertex, pbr), 5 (fragment, ray-marched voxels), 10 (compute, particle sort); 5 uniform blocks |
| Over WebGPU's default limits (16 textures, 4 storage textures, 8 storage buffers, 12 uniform buffers per stage) | **1**: `vfx_particles_sim:KEYS` (10 storage buffers): merge buffers or ask for `maxStorageBuffersPerShaderStage` 10 (most adapters give it) |
| Over GLES 3.1's guaranteed minimums (no SSBOs/images outside compute, 4 in compute) | 28 variant stages: every lit shader reads the clustered-light SSBOs in the fragment stage, pbr reads instance/joint SSBOs in the vertex stage, terrain reads its per-draw rows, voxel grids pull vertices, particles (7–10 in compute). → on GLES only devices that expose more than the minimum (many current GPUs do; it must be checked per device), so Android goes Vulkan |

## 2. Feature map: our GL use, Diligent's equivalent, per backend

Backends: **Vk** Vulkan (Linux, Windows, Steam Deck, Android, Apple via MoltenVK) · **D12** Direct3D 12 · **GL**
Diligent's OpenGL 4.1+/GLES 3.0+ backend · **WGPU** WebGPU (browser; native Windows through Dawn). ✅ native,
🔶 with a fallback or an optional feature, ⬜ none.

| Our GL use (where) | Diligent | Vk | D12 | GL 4.x | GLES 3.1/3.2 | WebGL2 | WGPU | Notes / fallback |
|---|---|---|---|---|---|---|---|---|
| Compute shaders (11 passes) | `IPipelineState` compute, `DispatchCompute` | ✅ | ✅ | ✅ 4.3 | ✅ 3.1 | ⬜ | ✅ | WebGL2: none at all → CPU or fragment-shader fallbacks (particles, FFT ocean, sky LUTs baked once) |
| `DispatchComputeIndirect` (particles) | `DispatchComputeIndirect` | ✅ | ✅ | ✅ | ✅ | ⬜ | ✅ | |
| SSBOs (clusters, terrain draws, particles, voxel pulling) | structured / RW buffers (`BUFFER_MODE_STRUCTURED`) | ✅ | ✅ | ✅ 4.3 | 🔶 | ⬜ | 🔶 | GLES 3.1 guarantees SSBOs only in compute (vertex/fragment minimum 0; Adreno/Mali/Apple give some). WGPU: 8 per stage by default, vertex stage read-only |
| Image load/store (`glBindImageTexture`, 7 files) | UAV texture views | ✅ | ✅ | ✅ | 🔶 | ⬜ | 🔶 | GLES: compute only by minimum; WGPU: 4 storage textures per stage, read-write only for r32 formats → ping-pong pairs (clouds, AO, TAA) |
| Multi-draw indirect (terrain arena, `glMultiDrawElementsIndirect`, commands written by the CPU) | `DrawIndexedIndirect` with a draw count; `MultiDrawIndexed` | ✅ | ✅ (ExecuteIndirect) | ✅ | 🔶 | 🔶 | 🔶 | GLES/WGPU: one indirect draw per chunk, or direct draws (the commands are on the CPU already). WebGL2: `WEBGL_multi_draw` (non-indirect) |
| Per-draw row via `baseInstance` (terrain `aDraw`) | `FirstInstanceLocation` / instance-rate buffer | ✅ | ✅ | ✅ 4.2 | 🔶 ext | ⬜ | 🔶 | WGPU indirect needs the optional `indirect-first-instance`; direct draws have it. GLES needs `EXT_base_instance`. Alternative: the row from `gl_DrawID`, or a root/push constant per draw |
| Vertex pulling (`gl_VertexID` + SSBO, voxel grids/props) | `SV_VertexID` + structured buffer | ✅ | ✅ | ✅ | 🔶 | ⬜ | ✅ | Needs vertex-stage storage buffers (see SSBOs). Fallback: expand the triangle's materials into the vertex buffer on the CPU (+40% vertex memory for grids) |
| Reversed-Z, `glClipControl(LOWER_LEFT, ZERO_TO_ONE)`, D32F | native [0,1] depth | ✅ | ✅ | ✅ (ARB_clip_control) | 🔶 `EXT_clip_control` | ⬜ | ✅ | WebGL2 / most GLES: [-1,1] depth halves the precision gain; camera-relative doubles + D32F still keep planets usable; far scenes use the existing log-depth sky pass |
| GPU timers (`GL_TIME_ELAPSED`, `glQueryCounter`) | `IQuery` timestamp / duration | ✅ | ✅ | ✅ | 🔶 `EXT_disjoint_timer_query` | 🔶 | 🔶 `timestamp-query` | Profiler only: report "n/a" where missing |
| Persistent coherent mapping (exposure read-back, particle counters) | `USAGE_STAGING` + `CPU_ACCESS_READ`, read a frame later | ✅ | ✅ | ✅ 4.4 | ⬜ | ⬜ | ⬜ (`mapAsync`) | Both are tiny GPU→CPU read-backs: a ring of 3 staging buffers, read when the fence passes (no stall) |
| Fences (`glFenceSync`) | `IFence` | ✅ | ✅ | ✅ | ✅ | ✅ | 🔶 | |
| `glCopyImageSubData` (6 files) | `CopyTexture` | ✅ | ✅ | ✅ | ✅ 3.2 | 🔶 blit | ✅ | |
| `glBlitNamedFramebuffer` (scaling, resolve) | none with scaling → a fullscreen draw; `ResolveTextureSubresource` | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | We already have the fullscreen pass (post) |
| Texture views (`glTextureView`) | `ITextureView` everywhere | — | — | — | — | — | — | We use none today; Diligent makes every binding a view |
| 2D arrays, 3D, cubemaps, R11G11B10F, RGBA16F, RGBA32F | `TEXTURE_DESC` | ✅ | ✅ | ✅ | ✅ | 🔶 | 🔶 | WebGL2: float render targets need `EXT_color_buffer_float`; WGPU: rg11b10 render target needs `rg11b10ufloat-renderable` |
| Fixed texture units up to 31 (sky 12-15, terrain 20-22, water 24-29, wind 30) | shader resource bindings (SRBs), static/mutable/dynamic variables by name | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | Unit *numbers* go away (bindings by name); the most one stage samples is 9 (shadercheck), under every limit |
| Default-block uniforms (~400 sets) | constant buffers only | — | — | — | — | — | — | Phase 1: one std140 block per pass (the GL renderer keeps working meanwhile) |
| Per-attachment colour masks (`glColorMaski`) | `RenderTargetBlendDesc` + `IndependentBlendEnable` | ✅ | ✅ | ✅ | ✅ 3.2 | 🔶 | ✅ | |
| Wireframe (`glPolygonMode`) | `FILL_MODE_WIREFRAME` | ✅ | ✅ | ✅ | ⬜ | ⬜ | ⬜ | Debug only: a barycentric-edge shader where missing |
| Geometry shaders | — | — | — | — | — | — | — | None left (Metal and WebGPU have none) |
| Bindless-style arena (terrain: one big vertex buffer, per-draw SSBO rows) | one buffer + structured buffer; Diligent bindless = `SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC` + descriptor arrays | ✅ | ✅ | ✅ | 🔶 | ⬜ | 🔶 | The arena itself is portable (it is one buffer); only the per-draw row needs the base-instance fallback above |
| Screenshots / thumbnails (`glGetTextureImage`, `glReadPixels`) | `CopyTexture` to a staging texture + `MapTextureSubresource` | ✅ | ✅ | ✅ | ✅ | ✅ | 🔶 async | |
| ImGui (`imgui_impl_opengl3`), RmlUi GL3 renderer | DiligentTools `ImGuiImplDiligent`; an RmlUi `RenderInterface` on the RHI (M) | | | | | | | |

Shading language: Diligent compiles HLSL everywhere (to SPIR-V/GLSL/MSL/WGSL). GLSL is accepted on Vk and GL only.
Keep GLSL through phase 4 and add D3D12 last: either port the 52 files to HLSL (L–XL, mechanical) or translate
SPIR-V to HLSL offline with SPIRV-Cross (Apache-2.0) in the build. WGPU takes SPIR-V → WGSL through Tint (Diligent
does it), which is why the strict-Vulkan shadercheck list matters.

Two cautions from Diligent's own build notes: (1) MinGW is "limited, not recommended": our Windows build is MinGW
cross; Vulkan through MinGW should work, D3D11/12 will not → keep Windows on Vulkan, or move the Windows build to
clang-cl/MSVC when D3D12 is wanted (M). (2) Diligent lowers GCC release builds to -O1 (a GCC miscompile they saw);
build Diligent's targets with clang, or check the GCC 16 result with their unit tests first (S).
Metal is commercial-only in Diligent: Apple goes Vulkan → MoltenVK (Apache-2.0).

## 3. What has no equivalent on GLES 3 / WebGL2 / WebGPU (the hard list)

| Feature | GLES 3.1/3.2 (Android GL) | WebGL2 | WebGPU | What we do |
|---|---|---|---|---|
| Compute (11 passes) | ✅ | ⬜ | ✅ | WebGL2 is not a target for the 3D renderer; the 2D template could be |
| SSBO / images outside compute | 🔶 (minimum 0) | ⬜ | 🔶 limits | Vulkan on Android instead of GLES; WGPU: fit the limits (list from shadercheck) |
| Multi-draw indirect | ⬜ | ⬜ | ⬜ (optional) | Direct or per-chunk indirect draws; the CPU builds the commands already |
| Clip control (reversed-Z [0,1]) | 🔶 | ⬜ | ✅ | |
| Persistent mapping | ⬜ | ⬜ | ⬜ | Staging ring + fence |
| Timer queries | 🔶 | 🔶 | 🔶 | Profiler shows n/a |
| > 8 storage buffers in one stage (particle sort: 10) | 🔶 | ⬜ | 🔶 (limit can be raised) | Merge two of the sort's buffers |
| Read-write storage images (rgba16f) | ✅ | ⬜ | ⬜ | Ping-pong |
| 1M GPU particles, FFT ocean, volumetric clouds | perf | — | ✅ perf | Quality presets per platform (`render.quality`) |

Conclusion: **Vulkan is the one backend that reaches Windows, Linux, Steam Deck, Android and Apple (MoltenVK) with every
feature we use.** GL stays as Diligent's fallback backend on desktops. WebGPU is reachable with the listed
fallbacks. WebGL2 and GLES-only Android devices are out of scope for the 3D renderer.

## 4. Phased order

| Phase | What | Size | Done when |
|---|---|---|---|
| 0 | Groundwork: no geometry shaders; `render.shaderdump` + `kosmos_shadercheck` in `run_tests.sh` and CI; portability rules for new shader code | S | **done 2026-12-10** |
| 1 | Shader hygiene on GL (no behaviour change, pass by pass): plain uniforms → one std140 block per pass (~400 sets; 63 variants), explicit `location` on stage in/outs (14) and `binding` on samplers, `gl_VertexIndex` spelled portably (2), the particle sort under 8 storage buffers, storage images ping-ponged where WGPU needs it. Shadercheck "strict" goes from 5/80 to 80/80 | L | `kosmos_shadercheck` passes strict Vulkan for every variant |
| 2 | A thin RHI (`engine/rhi.h`, ~600 lines): Buffer, Texture (+views), Sampler, GraphicsPipeline / ComputePipeline (state as data), BindGroup, CommandList (draw, drawIndexed, drawIndexedIndirect with count fallback, dispatch(+indirect), copy, clear), Query (timestamp), Fence, async read-back. First implementation: our GL 4.5 (the existing DSA calls move behind it) | M | Renderer runs on RHI-GL, pixels identical (screenshots), `run_tests.sh` green |
| 3 | Pass by pass onto the RHI, easiest first: post chain (tonemap, bloom, FXAA, exposure) → sky/atmosphere LUTs → PBR models + cascaded/spot shadows → terrain arena → voxel grids → water (FFT) → particles → clouds/weather/decals/trails/lightning → TAA/FSR/AO → space → 2D → ImGui (DiligentTools backend) → RmlUi renderer | XL (≈ 1,800 call sites; ~25 files, M each for the big ones) | No `gl*` call outside `rhi_gl.cpp` |
| 4 | RHI-Diligent: Diligent Core vendored (Apache-2.0; Core + Tools' ImGui only; built with clang or checked under GCC), Vulkan backend on Linux/Windows/Steam Deck; SDL2 gives the native window handle (`SDL_Vulkan_*` or SysWM) | L | Editor and game on Vulkan, both backends switchable (`--gfx vk|gl`) |
| 5 | Android: Vulkan backend + the platform work in §5 | L | APK runs the sandbox |
| 6 | WebGPU (Emscripten + Diligent WGPU; WebGL2 only for 2D projects) | XL | Browser build of a sample project |
| 7 | D3D12 (optional): HLSL via SPIRV-Cross in the build, or a hand port; needs a clang-cl/MSVC Windows build | L | `--gfx d3d12` |

Phase 1 can start now without touching polishB's render code paths (one pass at a time, each a separate commit).
Phase 2 should wait until polishB's renderer work is merged.

## 5. Android arm64 feasibility (checked from the source; no NDK installed)

Needs on a build machine: Android NDK r27+ (clang, C++20), SDK platform 34+ with build-tools, JDK 17, Gradle (SDL2's
`android-project` template), an arm64-v8a device or emulator with Vulkan 1.1 (most from 2019 on). None is on this
machine; CI could get them from `android-actions/setup-android`.

| Part | State | Work |
|---|---|---|
| SDL2 (vendored 2.30.9) | ✅ Android backend + `SDLActivity` Java glue in `third_party/SDL2/android-project` | The program becomes `libmain.so` (SDL_main) loaded by `SDLActivity`; APK packaging (S–M) |
| Renderer (GL 4.5 core + glad, DSA) | ⬜ **blocker**: Android has GLES 3.2 at most, no DSA, no MDI, no clip control | Through phase 4 (Vulkan) — a GLES port of the current renderer would be larger than the RHI route |
| Jolt | ✅ arm64/NEON | `third_party/CMakeLists.txt` turns on SSE4/AVX2/F16C/FMA/LZCNT unconditionally: guard them for x86 (S) |
| `-Wa,-muse-unaligned-vector-move` | MinGW only | — |
| ENet, miniupnpc, cpp-httplib, miniz | ✅ (Bionic has `getifaddrs` from API 24) | INTERNET permission |
| miniaudio | ✅ AAudio / OpenSL ES | — |
| Luau, Box2D (NEON), Recast/Detour, BehaviorTree.CPP, RmlUi + FreeType, ImGui, glm, json | ✅ portable C/C++ | Touch input for ImGui/RmlUi and the on-screen keyboard (M) |
| Files: `paths::init` (`/proc/self/exe`, walking up for `data/`) | ⬜ | Root = app internal storage (`SDL_AndroidGetInternalStoragePath`); `data.pak` (export.cpp) ships as an APK asset and is unpacked there on the first start (copy through `SDL_RWFromFile`, then the existing `mountPack`) (S) |
| Process model: `execv` restart, `posix_spawn` game window, `popen` (in-editor build, firewall), hot-reloading game modules | ⬜ on Android | Off on Android (exported games only); game module linked in or loaded once from the APK's lib folder (S) |
| Crash handler: `execinfo.h` `backtrace()` | ⬜ before API 33 | `_Unwind_Backtrace` walk (S); no relaunch |
| Live API on 127.0.0.1 | ✅ | dev builds only |
| Performance | — | `render.quality` mobile preset: particle caps, ocean cascades, clouds off (M) |

**Verdict:** everything except the renderer builds for Android arm64 with small, known changes (≈ M in total). The
renderer is the blocker, and the Diligent Vulkan path (phases 2–5) removes it; no separate GLES port.
