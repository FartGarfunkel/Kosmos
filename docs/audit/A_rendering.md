# Audit A: Rendering (Kosmos vs DokuQuest vs reference engines)

Read-only audit, 2026-12-09. Nothing was edited, built or run.

**Path prefixes**
- `K/` = `~/Documents/AI Projects/DokuQuest-Space/Kosmos`
- `DQ/` = `…/DokuQuest-Smooth`
- `R/` = `~/.cache/kosmos-ref`

**Effort:** S ≈ 1 agent-day, M ≈ 2–4 days, L ≈ a week or more.
**Impact:** L = looks, P = performance, H = fewer hitches (seamless play).

## 0. Kosmos's renderer today

The frame, `K/engine/render.cpp:346-582`:
1. `pbrPrepare` (`render_pbr.cpp:137`): finds the sun, culls lights into a 16×9×24 cluster grid on the GPU, and collects model instances.
2. `pbrShadows` (`:429`): draws 4 sun cascades (2048²) and up to 8 spot-light maps (1024²), all of them every frame.
3. Geometry, into an RGBA16F target with a D32F reversed-Z depth buffer:
   - terrain chunks with `voxel.glsl` (a geometry-shader stage; one VBO/IBO per chunk; 1–2 draws per chunk);
   - grids and props with the same shader (one draw per entity);
   - glTF models, instanced, with `pbr.glsl`.
4. Debug lines.
5. `post.glsl`, full screen: stars, sun, gas giants, the analytic ocean, single-scattering atmospheres.
6. `render_post.cpp`: bloom, a GPU histogram for eye adaptation, ACES, FXAA.

**Strong and worth keeping:**
- Camera-relative doubles; reversed-Z with an infinite far plane and float depth.
- Cascades snapped to whole texels in the planet's frame (`computeCascades`, `render_pbr.cpp:333`).
- Height-correlated GGX (`lighting.glsl:36-60`).
- A physically based bloom chain (`bloom.glsl`).
- A GPU histogram with no readback stall (`exposure.glsl`, `render_post.cpp:146-161`).
- Shader hot reload that keeps the old program running when a compile fails (`render.cpp:84-145`).
- Async glTF and image decoding (`assets.cpp:119,568`).
- A 6 ms upload budget for chunks (`planet.cpp:550`).

**What's missing:**
- Lighting: IBL, AO, GI, point-light shadows.
- Anti-aliasing: TAA and upscaling.
- Volumetrics: fog and light shafts.
- Ground: textured terrain (it is procedural colour only), water refraction and reflections.
- Performance: no GPU-driven or batched terrain path, and no horizon or occlusion culling.
- Settings: no LOD fades and no quality presets ("render settings are not saved", `K/docs/LOG.md:101`).

## 1. Best-of table

| Feature | Kosmos today | DokuQuest | Best external source (`R/…`) | Licence / GL 4.5 fit | Recommendation | Eff. | Impact |
|---|---|---|---|---|---|---|---|
| PBR materials | GGX + Smith (height-correlated), Schlick, analytic envBRDF (`lighting.glsl:36-69`); glTF MR + normal/AO/emissive (`pbr.glsl`) | Block lighting, not PBR | `filament/shaders/src/surface_brdf.fs`, `surface_shading_model_standard.fs` (+`_cloth`, `_subsurface`); `threejs/…/ShaderChunk/{clearcoat,sheen,iridescence,transmission}_*` | Apache / MIT; GLSL, direct | **Keep.** Add Filament's multiscatter energy compensation and specular AO, then the KHR clear-coat/sheen/transmission extensions (three.js) for car paint, glass and cloth | S–M | L |
| IBL / reflections | None. Ambient = `uSkyColor` constant × hemisphere; specular "env" is a tinted constant (`pbr.glsl:141-148`) | Water SSR only (`DQ/assets/shaders/chunk.glsl:344-374`) | `filament/libs/ibl/src/CubemapIBL.cpp`, `CubemapSH.cpp`; GPU: `godot/…/effects/cube_to_octmap.glsl`, `octmap_filter.glsl`, `octmap_roughness.glsl`; SSR: `godot/…/effects/screen_space_reflection*.glsl` (Hi-Z) | Apache / MIT; Godot RD GLSL ports with small edits | **New.** Render `post.glsl`'s sky into a 64² cubemap when the sun moves more than about 1°; GPU-prefilter it (Godot octmap) + SH9 diffuse (Filament). Use it in `voxel.glsl` and `pbr.glsl`. Biggest single looks win | M | L |
| Sun shadows | 4 stable cascades, 3×3 bilinear PCF (`lighting.glsl:74-101`), normal offset; all cascades + terrain redrawn every frame | 1 map with Vogel disk + IGN rotation (`land.glsl:52-66`); **cached**: redrawn on cell change, sun move or 1.5 s (`DQ/src/render/world_fx.cpp:20-22`) | `godot/…/scene_forward_lights_inc.glsl:317-336` (rotated soft kernel); `filament/…/materials/evsm/` | MIT / Apache | **Keep CSM.** Add DQ-style caching and staggered far cascades (c2 every 2nd frame, c3 every 4th), Vogel + IGN filtering (it gets smoother once TAA exists), and cloud shadows (vfx) | S | P+L |
| Point/spot shadows | Spot only: 8 × 1024² nearest (`render_pbr.cpp:195-210`). No point lights | None (light propagation) | `godot/…/effects/cube_to_dp.glsl` (dual paraboloid), Godot shadow atlas; Wicked `shadowHF.hlsli` | MIT | **New.** One shadow atlas with per-light size chosen by screen coverage; point lights as cube or dual-paraboloid; cache static lights (redraw only when something moves inside the range) | M | L |
| Contact shadows | None | None | `godot/…/effects/screen_space_contact_shadows.glsl`; `wicked/…/screenspaceshadowCS.hlsl` | MIT; Godot is GLSL | Port Godot's, for characters and grass | S | L |
| AO | Mesher per-vertex AO only (blocks) | Half-resolution hemisphere SSAO, 12 taps + 4×4 blur (`DQ/assets/shaders/world_ao.glsl`) | `xegtao/Source/Rendering/Shaders/XeGTAO.hlsli` (854 lines); `filament/…/materials/ssao/gtaoImpl.fs` (224 lines, GLSL, bent normals) | MIT (Intel) HLSL→GLSL compute / Apache GLSL | **New: port Filament GTAO first** (already GLSL; normals from depth), XeGTAO later. Skip DQ's SSAO | M | L |
| GI | None | Room-light volume: 64³ around the camera, lamp pools plus daylight falling away indoors (`DQ/assets/shaders/common.glsl:191-226`) | `godot/…/effects/ssil*.glsl`; `wicked/…/ddgi_*.hlsl`, `surfel_*`; `godot/…/environment/sdfgi_*` | MIT; DDGI is HLSL compute | Step 1: IBL + AO + DQ's room-volume idea (sky occlusion for caves and ship interiors). Step 2: SSIL (Godot). Step 3: DDGI probes traced in software against the terrain SDF (RESEARCH §18) | M→L | L |
| Sky / atmosphere (ground + orbit) | Analytic single scattering, 12×4 samples per pixel per planet at full resolution, up to 8 planets (`post.glsl:79-122`). No multiple scattering (dusk too dark), no light shafts | Art-directed palettes (`DQ/assets/shaders/sky.glsl`): aurora (198-212), rainbow (228-237), storm bank (214-226), multiple suns (264-271), rings over the land (310-327), cloud deck, moon phases and eclipses | **`wicked/WickedEngine/shaders/skyAtmosphere.hlsli` (764 lines) + `skyAtmosphere_{transmittance,multiScatteredLuminance,skyView,skyLuminance,cameraVolume}LutCS.hlsl` + `aerialPerspectiveCS.hlsl`** (Hillaire 2020); `solar_system_demo/addons/zylann.atmosphere/shaders/*` | MIT; HLSL CS → GLSL 450 compute | **Port Wicked's LUT atmosphere** for the planet nearest the camera (cheaper and better than 12×4); keep the analytic one for distant planets. **Port DQ's sky extras** as layers on top | M | L+P |
| Space sky | 3 hash layers + fbm band computed per sky pixel (`post.glsl:52-73`); **not** the real galaxy | Nebula backdrop baked once per system, 4096×2048, in 12 strips, one a frame (`DQ/src/render/space_backdrop.cpp`, `space_bake.glsl`); real galaxy systems as points (`DQ/src/render/sky_bodies.cpp:231-276` GalaxyPoints); stars on cube faces sized to the pixel (`sky.glsl:108-139`) | – | Own code | **Port DQ.** Draw `Galaxy::starsNear()` (`K/engine/space.h:72`) as point sprites, so the star you see is the star you can fly to, and bake the backdrop | M | L+P |
| Planets from afar | Real octree chunks at coarse LOD, or the analytic gas giant in post | Painted globe impostors (1024×512 + cloud shell, made on a thread), shaded per pixel with air rim, rings and cloud shadows (`DQ/assets/shaders/planet.glsl` `globeShade`, `sky_body.glsl`, `sky_bodies.cpp`) | `solar_system_demo/…/planet_atmosphere_*` | Own code / MIT | **Port DQ globes** for planets below about 64 px across; cross-fade to terrain as the octree root becomes ready (no pop, no wait) | M | L+P+H |
| Clouds | None (vfx agent porting DQ) | Raymarched slab at ¼–½ resolution, Perlin-Worley 32³, weather map, HG dual-lobe + powder, **resolution adapted from GPU timers** (`DQ/src/render/clouds_volume.cpp:146-160`) | `wicked/…/volumetricCloud_{render,reproject,shadow_render,weathermap,shapenoise,detailnoise}CS.hlsl`; `solar_system_demo/…/planet_atmosphere_clouds_high.gdshader`, `cloud_funcs.gdshaderinc`, `clouds_shadow.gdshader` (**spherical shell seen from orbit**) | MIT | vfx: DQ for flat worlds. **Shell and orbit view: Zylann's**; temporal reprojection: Wicked `reprojectCS`. Clouds must sit *inside* the atmosphere (see §3) | (vfx) | L |
| Water / ocean | Analytic sphere/plane in post; value-noise normal; reflection = constant sky tint; depth fog; shore foam (`post.glsl:165-186`) | Refraction from a scene copy, SSR on the water, caustics (`chunk.glsl:110 causticNet`), foam lines, underwater warp (`post.glsl:93-96`) | **`ocean_waves/assets/shaders/compute/{spectrum_compute,spectrum_modulate,fft_butterfly,fft_compute,fft_unpack,transpose}.glsl` + `spatial/water.gdshader`, `sea_spray*.gdshader`**; `wicked/…/ocean*.hlsl`, `underwaterCS.hlsl` | MIT; GLSL compute (drop `set=`) | Keep the analytic sphere for far and orbit views (seamless). Near the camera: a tangent-plane grid with FFT cascades (GodotOceanWaves) + Gerstner for buoyancy; IBL reflection + SSR; refraction + caustics from DQ | M–L | L |
| Terrain shading | Procedural colour: `materialColor` ×3 per pixel, each with fbm3 + vnoise (`voxel.glsl:104-150`); materials blended via a **geometry shader** (`:54-90`) | **Textured triplanar** with contour-aware weights (`land.glsl:144`), steepness top/side (`:146`), height-aware boundary blend with a wobble (`:154-172`), frame blending (`:88-94`); **no GS** (`gl_VertexID%3`, `:36-38`) | `terrain3d/src/shaders/{auto_shader,dual_scaling,macro_variation,projection}.glsl`; `solar_system_demo/addons/zylann.voxel/shaders/triplanar.gdshaderinc`; `godot_voxel/meshers/transvoxel/transvoxel_materials_mixel4.h` | MIT; GLSL | **Merge.** Texture arrays (albedo+height, normal, ORM) with triplanar and DQ's blend rules, Terrain3D's dual scaling and macro variation against tiling, Mixel4 per-vertex material weights in place of the GS. Keep planet palettes as tints | M | L+P |
| Terrain LOD transitions / far detail | Parent stays until its children are ready (no holes), but **pops**; skirts | Far tiles fade in over 0.9 s with a dither (`DQ/src/render/distant.cpp:37,295-308`); tiles to 16,384 blocks | `solar_system_demo/addons/zylann.voxel/shaders/lod_fade.gdshaderinc`; `godot_voxel/shaders/detail_normalmap_shader.h` (normal maps baked for coarse chunks) | MIT | **Dither fade (DQ + Zylann).** Later: baked detail normals for far chunks (the SDF gives them) | S / M | L |
| Foliage | None (world agent: Scatter) | Procedural plant/tree meshes, wind sway codes (`DQ/assets/shaders/common.glsl:290-357`), grass fade 20–34 m | `wicked/…/hairparticle*.hlsl` (GPU grass), `impostor*.hlsl`; `solar_system_demo/props/grass/grass.gdshader`; `torque3d/Engine/source/T3D/fx/groundCover.cpp`, `forest/` | MIT | world agent; see §3 | (world) | L |
| Model LOD / impostors | One mesh per glTF, no LOD | Far-LOD tiles only | `wicked/…/captureImpostorPS.hlsl`, `impostorVS/PS.hlsl`, `impostor_prepareCS.hlsl`; meshoptimizer `simplify` (MIT, not fetched) | MIT | **New.** meshopt LOD chain at import + octahedral impostors for trees and rocks | M | P |
| Culling | CPU sphere-vs-5-plane frustum per chunk/instance (`render_impl.h:52-70`, `render.cpp:454`) | Front-to-back sort; **cave culling** flood fill (`DQ/src/render/world_renderer.cpp:352-…`); memory-budget radius | `lumix/src/renderer/culling_system.cpp` (threaded, double-precision "ShiftedFrustum"); `wicked/WickedEngine/wiRenderer.cpp:5951-5967` (occlusion queries); Hi-Z: `godot/…/effects/screen_space_reflection_hiz.glsl`, `wicked/…/ssr_depthHierarchyCS.hlsl` | MIT | **Add planet horizon culling now** (see §5 #2). Then GPU frustum + Hi-Z culling in compute (with MDI). DQ's cave walk only suits block grids | S → M | P |
| AA / upscaling | FXAA (`fxaa.glsl`) | None (pack TAA only) | `godot/…/effects/taa_resolve.glsl` (385 lines), `motion_vectors.glsl`; `filament/…/antiAliasing/taa/taa.mat`; `godot/…/effects/smaa_*.glsl`; FSR1: `filament/…/fsr/{ffx_fsr1.h,fsr_easu.mat,fsr_rcas.mat}`; FSR2: `godot/…/effects/fsr2/*`; SGSR: `filament/…/sgsr/` | MIT / Apache / BSD-3 (SGSR); all GLSL | **TAA** (needs motion vectors: previous camera-relative VP + previous per-instance matrix), then FSR1 + dynamic resolution, SMAA as the no-TAA option. FSR2 later | M | L+P |
| Tonemap / grading | ACES fit only (`common.glsl acesTonemap`) | Filmic shoulder + S-curve + warm/cool split + saturation (`post.glsl:143-150`), vignette, sharpening, photo filters, colour-blind filters | `godot/…/effects/tonemap.glsl:179` (AgX, Filmic, ACES); `filament/…/colorGrading/colorGrading.cpp` (3D LUT: white balance, channel mixer, shadows/midtones/highlights, curves) | MIT / Apache | Add AgX + a **32³ grading LUT** baked on the CPU (Filament) as per-world "looks"; DQ's grade becomes a preset | S–M | L |
| Bloom / exposure / flares | Good: Jimenez 13-tap chain + Karis, histogram 45–95 % centre-weighted | Thresholded bloom, **sun rays** (radial, 24–40 steps), **lens flare ghosts + star**, sharpening, 5 quality levels (`DQ/src/render/post_layer.cpp:3476-3478`) | `filament/…/flare/flare.mat`; `wicked/…/lensFlarePS.hlsl`; `solar_system_demo/addons/SIsilicon.vfx.lens flare/` | MIT / Apache | **Keep Kosmos's bloom and exposure.** Port DQ's sun rays, flare and sharpen as options; use physical exposure (EV100) before IBL/GI | S | L |
| DoF / motion blur | None | Photo-mode tilt and FOV only | `filament/…/materials/dof/*` (GL-friendly passes); `godot/…/effects/bokeh_dof*.glsl`; `wicked/…/motionblurCS*.hlsl` + tile-max | Apache / MIT | After TAA (shares the velocity buffer): motion blur for driving, DoF for photo mode and cutscenes | M | L |
| Fog / volumetrics / shafts | Aerial perspective from the atmosphere; nothing local, no shafts | Exponential height fog with mist (`DQ/src/render/height_fog.cpp`); fog fades to the exact sky colour (`common.glsl:262-288 fogSkyColour`); screen-space sun rays | `godot/…/environment/volumetric_fog.glsl` + `volumetric_fog_process.glsl` (froxels, light + shadow aware, fog volumes); `wicked/…/volumetricLight_*PS.hlsl`, `lightShaftsCS.hlsl`; `filament/…/fog/fog.mat` | MIT / Apache; Godot GLSL compute | S: height fog + DQ sky matching. M: Godot froxel fog (uses our clusters + CSM) for god rays in forests, caves and storms | S / M | L |
| Decals | None (vfx agent) | Overlay quads | `godot/…/decal_data_inc.glsl` + cluster code (clustered decals, forward-friendly); `wicked/…/paintdecal*.hlsl` | MIT | vfx: **clustered decals in the existing 16×9×24 grid** (no G-buffer needed) | (vfx) | L |
| Particles / weather | None (vfx agent) | CPU particles (`DQ/src/render/particles.cpp`); weather kinds table: rain, snow, dust, tumbleweed, fog sheets, ripples, splash, streaks, steam (`weather_sim.cpp:13-30`) | `godot/…/shaders/particles.glsl` (GLSL compute); `wicked/…/emittedparticle_*` (sort, depth collision, SPH) | MIT | vfx: Godot's compute layout + DQ's weather data; Wicked for SPH/sorting ideas | (vfx) | L |
| Text / UI | ImGui; RmlUi + FreeType in progress (ui agent) | Own UI | msdfgen (MIT, not fetched); `lumix/src/renderer/font.cpp`, `wicked/WickedEngine/wiFont.cpp` | MIT | MSDF for world-space labels and signs; thick-line shader for gizmos | S | L |
| Texture streaming / compression | stb decode → RGBA8 (sRGB) + `glGenerateTextureMipmap` **on the main thread**, whole image at once (`assets.cpp:92-116`). No compression, no budget | Tile atlas arrays | basis_universal / KTX-Software (Apache-2.0, not fetched); `wicked/…/virtualTexture*CS.hlsl`, `terrainVirtualTextureUpdateCS*.hlsl` | Apache / MIT | **KTX2 + BasisU → BC7/BC5/BC4**, pre-built mips, PBO-staged uploads with a byte budget per frame, small mips first | M | H+P |
| Shaders: hot reload / compile | Good hot reload; synchronous compile of all 12 programs; includes inlined **without `#line`** (errors point at the wrong lines, `render.cpp:64-81`) | GL 3.3/4.6 + Vulkan via glslang; Vulkan pipeline cache on disk (`DQ/src/render/vk_backend.cpp:265-283`) | `wicked/WickedEngine/wiShaderCompiler.cpp`; `lumix/src/renderer/shader.cpp` | – | `#line` per include; `GL_KHR_parallel_shader_compile`; program-binary cache keyed by source hash + driver; warm-up draws | S | H |
| GPU-driven / indirect | None: per-chunk buffers and draws; per-primitive texture binds | **Arena of 64 MB vertex pages + best-fit free list** (`world_renderer.cpp:229-303`); **glMultiDrawElementsIndirect** per page, origins as an instanced attribute (`:669-709`) | `lumix/src/renderer/draw_stream.cpp`; `wicked/…/meshlet_prepareCS.hlsl`, `visibility_*CS.hlsl` | Own / MIT | **Port DQ's arena + MDI now**; then compute culling → `glMultiDrawElementsIndirectCount` (GL 4.6) | M | P |
| Settings / scalability | `RenderSettings` (`render.h:111-139`): no presets, no render scale, not saved | Shader levels off → ultra; Legacy GL 3.3 vs Modern; adaptive cloud resolution | Godot project quality settings (ideas) | – | Presets Low → Ultra + Custom saved per user; render scale + dynamic resolution from GPU timers (generalise DQ's clouds `div`) | S–M | P |
| Photo mode / accessibility | Screenshots only | **Photo mode** (`DQ/src/client/photo_mode.h`, `ui/photo_mode.cpp`): free camera, time and season override, tilt, FOV, filters. **Colour-blind daltonising** (Machado 2009) + photo filters (`DQ/assets/shaders/colour_filter.glsl`) | – | Own code | **Port both** (S each); the filters go after the tonemap | S | L |
| Render extensibility | Agents edit `render.cpp` directly (vfx adds `vfxAfterOpaque`/`vfxAfterPost`; world and voxel edit `render.cpp` and `render.h`) | `registerRenderLayer` with an order and pass callbacks (`DQ/CLAUDE.md:95-97`) | – | – | **Add pass hooks** (opaque, after-opaque, transparent, sky/atmosphere, post-HDR, post-LDR), ordered, as in DQ: fewer merge conflicts, and games can add effects | S | – |

## 2. What DokuQuest does better than Kosmos (bring it over)

1. **Terrain draw path**: `DQ/src/render/world_renderer.cpp`.
   - Arena: `grow`/`alloc`/`release`/`addFree` (`:255-303`). 64 MB pages and a best-fit free list. It never copies or regrows a buffer; the comment there records a 10 s stall at 391 MB from regrowing.
   - `emitSections` (`:669-709`): one `glMultiDrawElementsIndirect` per page, with per-draw origins as an instanced attribute.
   - Visible sections sorted nearest first (`:645`).
   - Port to replace `Renderer::createMesh` and `drawMesh` (`K/engine/render.cpp:280-303,414-428`).
2. **Textured smooth-terrain shading**: `DQ/assets/shaders/land.glsl` (188 lines, written for the owner's own smooth terrain).
   - Triplanar from texture arrays, with weights bent toward the top projection so slopes don't show "ledges" (`:144`).
   - Steepness switches the top and side pictures (`:146`).
   - Three-material boundary blend: per-corner share weights, brightness ("height") bias and a wobble, sharpened (`:154-172`).
   - Frame blending stops tile edges reading as a grid (`:88-94`).
   - Rotation per far-world cell (`:113-118`).
   - Replaces `voxel.glsl`'s procedural `materialColor` with the textures `data/materials.json` will point at.
3. **LOD fade**: `DQ/src/render/distant.cpp`. New tiles dither in over `FADE_S = 0.9` s; a parent fades out per quarter as its children arrive (`:37,295-308`). Kosmos's octree pops.
4. **Space sky that matches the universe**:
   - Real galaxy points: `sky_bodies.cpp` GalaxyPoints, `:231-276`.
   - The nebula backdrop baked in strips: `space_backdrop.cpp`, `space_bake.glsl`. A 4096×2048 picture painted 1/12 per frame, cached for the last few systems, so a new system never hitches.
   - Stars on cube faces, sized to the pixel and crisp at any resolution: `sky.glsl:108-139`.
5. **Planet globe impostors**: `planet.glsl` (`globeShade`) and `sky_body.glsl`.
   - Each painted globe texture and cloud shell is made once per look, on a thread.
   - Shaded with: air rim, terminator warmth, ocean glint, cloud shadows, rings and their two shadows.
   - For distant planets and moons in Kosmos's systems (600 km per AU), where the octree is pointless.
6. **Sky features as layers on top of a physical atmosphere** (`sky.glsl`):
   - aurora (`:198-212`), rainbow (`:228-237`), storm bank on the horizon (`:214-226`);
   - multiple suns (`:264-271`), the planet's own rings seen from its surface (`:310-327`);
   - moon phases and eclipses (`:277-295`), cloud deck (`:141-151`).
7. **Post extras**: `DQ/assets/shaders/post.glsl`, driven by `post_layer.cpp` GradeLayer `:3439-3587`.
   - Screen-space sun rays (`:107-117`), lens flare ghosts and star (`:120-140`), sharpening (`:98-102`).
   - Film grade (`:143-150`), vignette, underwater warp (`:93-96`).
   - Quality tables per level (`:3476-3478`).
   - Keep Kosmos's HDR bloom and histogram; add these as options and presets.
8. **Water you can see into**: `chunk.glsl`.
   - Refraction from a copy of the solid scene, bent by the ripples (`:344`).
   - SSR on the ripples (`:354-374`).
   - Caustic net on underwater surfaces (`:110,323`).
   - Shoreline foam lines (`:378-384`).
   - Scene copy and depth: `world_fx.cpp:103-190`.
9. **Shadow caching**: `DQ/src/render/world_fx.cpp:20-22`. The map is redrawn only when the camera leaves a grid cell, the sun moves, or 1.5 s passes. Apply the same idea to Kosmos's far cascades and static spot lights.
10. **Adaptive cost by GPU timers**: `clouds_volume.cpp:146-160`. A pass measures itself and changes its resolution (div 2 to 4, with hysteresis, 90/240 frames). Generalise it into dynamic resolution for clouds, SSAO, fog and the main view.
11. **Height fog that meets the sky**: `height_fog.cpp`, plus `common.glsl:262-288` (`fogSkyColour`, `applyFog`). Far land fades into the exact sky colour behind it, with no fog band at sunset.
12. **Wind sway codes**: `common.glsl:290-357` (`waveOffset`). Plants, leaves, hanging things, cloth and grass tips; the world agent's scatter can use them.
13. **Room-light volume**: `common.glsl:191-226`. Cheap indoor lighting: lamp pools, and daylight that falls away inside. An approach for ship interiors, caves and houses before real GI.
14. **Photo mode and accessibility**:
    - Photo mode: `client/photo_mode.h`, `ui/photo_mode.cpp`, `render/colour_filter_layer.cpp`.
    - Colour-blind daltonising: `colour_filter.glsl` (Machado et al. 2009).
15. **GPU selection**: `DQ/src/render/gpu_select.cpp` lists the Vulkan devices through volk, so laptops can pick the discrete GPU (PRIME). Kosmos takes whatever SDL gives it.
16. **Ideas only, not copy**: `DQ/src/render/vk_backend.cpp` (5,099 lines) runs the game's GL calls on Vulkan through glslang. It shows volk runtime loading and a disk pipeline cache, but a GL→VK translation layer is the wrong base for Kosmos's future backend (RESEARCH §18 says: a small RHI).
17. **Not relevant**: `post_layer.cpp` is mostly a Minecraft shader-pack loader.

## 3. Work in flight: best source per area, and integration notes

**vfx** (worktree `vfx`: `vfx_clouds/decals/particles/weather.cpp`, `clouds_*.glsl`)
- Clouds:
  - DQ `clouds_vol.glsl` / `clouds_volume.cpp` suits flat worlds.
  - For a cloud shell seen from orbit and while descending, the best source is `R/solar_system_demo/addons/zylann.atmosphere/shaders/{planet_atmosphere_clouds_high.gdshader, include/cloud_funcs.gdshaderinc, clouds_shadow.gdshader}`.
  - Temporal reprojection: `R/wicked/…/volumetricCloud_reprojectCS.hlsl`.
- Decals: clustered, as in Godot (`decal_data_inc.glsl`).
- Particles: `godot/…/shaders/particles.glsl` (GLSL compute), plus DQ's `weather_sim.cpp` kinds table.
- **Integration concern:** vfx draws clouds in `vfxAfterPost`, i.e. *after* `post.glsl` has applied the atmosphere (its diff in `render.cpp`).
  - Clouds then get no aerial perspective, and the atmosphere doesn't see cloud transmittance.
  - Better: march clouds to a buffer of colour + transmittance + depth before the atmosphere pass, and composite inside `post.glsl` at the cloud's distance. With the LUT atmosphere, sample the aerial-perspective volume at that distance.

**world** (Scatter, Spline, floating origin; `render_world.cpp`)
- Grass: Ghost-of-Tsushima-style compute blades; `R/wicked/…/hairparticle*.hlsl` as reference; `R/solar_system_demo/props/grass/grass.gdshader`.
- Trees: `R/torque3d/Engine/source/forest/` cell batching; Wicked `impostor*` for the far field.
- Wind: DQ `common.glsl:290-357`.
- Placement: `R/scatter`, `R/godot_voxel/terrain/instancing/`.
- **Concern:** scatter must go through the same instanced, culled path as models and, later, MDI. If it adds its own draw loop, the shadow passes will multiply it again (see §5 #4).

**voxel** (sharp DC meshing, ray-marched bricks, `GridDraw` in `render.h`)
- Ray-marched bricks must write depth (`gl_FragDepth`, reversed-Z: `near / distance`) so post, AO and TAA work. They also need a shadow-pass variant.
- Sources:
  - `R/voxelhex` (brick tree, MIT/Apache);
  - `R/lepton` (MIT, a "contree");
  - `R/cubiquity` `raytracing.cpp` (public domain).
- Mixel4 material weights (`godot_voxel/…/transvoxel_materials_mixel4.h`) would let grids drop the GS too.

**twod** (Sprite, Tilemap, Light2D)
- 2D lights and shadows: `R/godot/drivers/gles3/shaders/canvas.glsl`, `canvas_occlusion.glsl`, `canvas_sdf.glsl` (already GL 3.3 GLSL).
- Later: radiance cascades for 2D GI (RESEARCH §18).

## 4. Seamless play, no loading screens: concerns and fixes

1. **Texture uploads stall the main thread.**
   - `uploadTexture` (`K/engine/assets.cpp:92-116`) runs as one `runOnMain` item: `glTextureStorage2D` + a full `glTextureSubImage2D` + `glGenerateTextureMipmap`.
   - `pumpMain`'s 4 ms budget (`K/engine/core.h:135`) only applies *between* items, so a single 4K texture can blow the frame.
   - Fixes:
     - Load KTX2/BasisU with pre-built mips and transcode on a worker.
     - Copy into a persistently mapped staging ring (PBO) on the worker; on the main thread, upload with `glTextureSubImage2D` from the PBO, one mip level per item, smallest mips first so the texture is usable at once.
     - Cap bytes per frame (e.g. 8 MB).
     - Leave `Texture::id` bound to a 1×1 fallback until the base mips land.
2. **Autosave hitch every 5 minutes.**
   - `savegame.cpp:442-447` asks for a full-resolution screenshot.
   - `Renderer::screenshot` (`render.cpp:624-635`) then calls `glGetTextureImage` (a full GPU sync) and `stbi_write_png` **on the main thread**. A job then decodes that PNG again to shrink it.
   - Fix:
     - Blit `outTex` down to 320 px on the GPU.
     - Read it back asynchronously (PBO + `glFenceSync`, polled next frame).
     - Write the PNG on a job.
     - The same path serves `kctl shot`.
3. **Chunk upload churn.**
   - Every chunk result calls `glCreateBuffers` ×2 and `glNamedBufferStorage` (`render.cpp:280-303`, `planet.cpp:529-530`).
   - Every edit destroys and recreates buffers (driver allocations, fragmentation).
   - Fix: the DQ arena (§2.1). Upload with `glNamedBufferSubData` into a free range, or better, from a persistent staging buffer.
4. **LOD pops.** Children replace a parent in one frame. Fix: a dithered cross-fade.
   - Keep the parent for about 0.4 s after its children are ready.
   - Pass a per-chunk `fade` (later, per-draw data in MDI).
   - `discard` when `ign(gl_FragCoord) > fade`, as in DQ `distant.cpp:295-308` and `solar_system_demo/…/lod_fade.gdshaderinc`.
5. **Fast travel outruns generation** (cars at 100+ km/h on flat worlds, ships diving from orbit).
   - Today `scene.lodViewers` are positions only (`K/engine/app.cpp:912-913`).
   - Fix: add viewer velocity and request nodes around `pos + vel·t` for t in [0.5, 2] s, sorting job priorities by time-to-reach rather than distance.
   - On planets, also predict the next LOD ring at the predicted altitude.
6. **First sight of a planet or system.**
   - Show DQ-style globe impostors (§2.5) at once.
   - Bake the backdrop in strips (§2.4).
   - The octree streams in under the impostor and cross-fades in, so there is never an empty or grey planet.
7. **Shader compile and driver warm-up.**
   - Today all programs compile synchronously at init (`Renderer::reloadShaders`). That's fine at 12 programs; it hitches once materials, variants, scatter, vfx and 2D add dozens.
   - Fixes:
     - Use `GL_KHR_parallel_shader_compile` (`glMaxShaderCompilerThreadsKHR`, poll `GL_COMPLETION_STATUS_KHR`).
     - Keep a `glGetProgramBinary` cache keyed by source hash + `GL_RENDERER` + driver version.
     - Do one warm-up draw per program and vertex format into a 1×1 FBO during the editor/game splash. GL drivers often patch shaders on first use with a new state.
     - Compile new variants in the background and draw with a fallback until they're ready.
8. **Hot paths that allocate per frame** (minor hitch sources):
   - `std::vector` in the line pass (`render.cpp:498`), `restBase` unordered_map (`render_pbr.cpp:251`), `std::function` per shadow chunk (`render_impl.h:170`).
   - Fix: keep these in `Impl` and `clear()` them.
9. **View resize** (`ViewTarget::resize`, `render.cpp:36-61`) deletes and recreates every target. That's fine in the editor; for dynamic resolution, allocate at the maximum size and render into a sub-viewport.
10. **Render settings not saved** (`LOG.md:101`). A restart into the session loses the look, so save them with the presets.

## 5. Performance review of Kosmos's renderer

Measured baseline in `K/docs/LOG.md:156-157` (before shadows and models): 150 m above ground = 840 fps, 1.28M triangles, 0.97 ms GPU, ~520 draws, 115 MB of terrain meshes.

| # | Where | Problem | Fix | Expected gain |
|---|---|---|---|---|
| 1 | `render.cpp:414-461`, `:280-303` | Every chunk:<br>- binds its own VBO/IBO (`glVertexArrayVertexBuffer` + `ElementBuffer`);<br>- sets 3 uniforms;<br>- issues 2 draws, toggling `GL_CULL_FACE` around the skirt draw.<br>~520 chunks ≈ 1,040 draws + 1,040 cull toggles per view, repeated in every shadow map | DQ arena + `glMultiDrawElementsIndirect`:<br>- all surfaces in one MDI with culling on, then all skirts in one with culling off;<br>- per-draw model/origin/level in an SSBO indexed by `gl_DrawID` (GL 4.6) or by `baseInstance` + an instanced attribute (DQ's trick, works on 4.3+) | Large CPU saving; 2–4 state changes instead of ~2k |
| 2 | `render.cpp:454` (frustum only) | **No horizon culling.**<br>- Rocky planets are 0.9–3.5 km in radius (ARCHITECTURE §3).<br>- At 2 m eye height on R = 2 km, the horizon is √(2Rh) ≈ 90 m away; with a conservative occluder at R − 50 m it is still ≈ 450 m.<br>- From orbit, about half the planet faces away. All of that is drawn and shaded | Per chunk, test its bounding sphere against the horizon cone of an occluder sphere (radius = the planet's lowest surface). Also apply it to shadow casters beyond the light's horizon | Large on planets: fewer draws, triangles and fragments |
| 3 | `voxel.glsl:54-90` | A geometry shader on every terrain, grid and prop triangle, only to pass 3 material ids + barycentrics | Mixel4-style per-vertex material weights from the mesher (`godot_voxel/…/transvoxel_materials_mixel4.h`): 4 × u8 ids + 4 × u8 weights. Pack the position into 3 × u16 to keep the vertex at 20 B. Use `GL_NV/AMD` barycentric extensions where they exist | GS-free vertex path; GS cost varies by vendor (measure; it is high on AMD/Intel) |
| 4 | `render_pbr.cpp:443-448`, `:477-492`; `render.cpp:586-617` | Shadows every frame:<br>- 4 cascades re-iterate **all** collected chunks (`mat3_cast` + matrix build per chunk per map);<br>- each of up to 8 spot maps does the same with a distance test;<br>- `buildBatches` runs 1 + 4 + 8 times, each with `stable_sort` and a copy of a 96 B `GpuInstance` per instance.<br>10k instances ⇒ up to ~12 MB of instance upload per view per frame | - Cache and stagger cascades (DQ `world_fx.cpp:20-22`; c0 every frame, c1 every 2nd, c2–c3 every 4th, or on sun move).<br>- Cache spot maps unless a caster in range moved.<br>- Bin chunks once into per-map lists.<br>- Upload instance data once; per pass, write index lists (later a compute cull pass writes the indirect args) | Large: about 2–4× less shadow CPU and GPU |
| 5 | `voxel.glsl:104-150` | Fragment cost: `materialColor` runs 3× per pixel, each with `fbm3` (3 × `vnoise` = 24 `hash13`) + `vnoise` (8 more): ~96 hashes, + a 9-tap PCF + cluster loop. **No front-to-back sort, no depth prepass**, so overdraw pays all of it | - Sort visible chunks near to far (cheap; DQ `world_renderer.cpp:645`).<br>- Replace noise with a tiling 3D noise texture (1–2 fetches) or the textured triplanar (§2.2).<br>- Branch to 1 material when all 3 ids match (DQ `land.glsl:155`) | Fragment time down sharply on dense views |
| 6 | `post.glsl:79-122`, `:52-73` | The atmosphere runs 12 view × 4 light samples with 4 `exp()` each, per pixel, per planet (up to 8), at full resolution. The starfield (3 hash layers + 2 fbm3) is computed per sky pixel. At 4K that is the most expensive full-screen pass | LUT atmosphere (Wicked): transmittance 256×64, multi-scatter 32², sky-view ~192×108, aerial perspective 32³, all updated when the sun or camera moves. Bake stars + backdrop into a cubemap or equirect (DQ). Skip planets whose screen bound is empty | Big at high resolution; better looks too |
| 7 | `render_pbr.cpp:530-564` | Per primitive: up to 5 `glBindTextureUnit` + 5 `glProgramUniform*`, with no sort by material. `glVertexArrayVertexBuffer` per batch | - Sort batches by (model, material).<br>- Materials in an SSBO indexed per draw.<br>- Textures in arrays per size class, or bindless where present (not on Intel/Mesa, RESEARCH §18).<br>- Then one MDI per vertex format | Medium CPU |
| 8 | `render_pbr.cpp:101-110` (`upload`) | `glInvalidateBufferData` + `glNamedBufferSubData` into the same buffers for every view. Split-screen and editor views reuse them in one frame, so the driver must rename or sync | Persistent, coherent mapped rings (3 frames × max views) with `glFenceSync` per frame; write straight into the mapped memory from jobs | Fewer driver copies and stalls |
| 9 | `render.cpp:472-491` | Props and grids: one draw + 8 uniform sets per entity, through the GS shader; `unitBox`/`unitSphere` crates are not instanced | Route props through the instanced model path (they share meshes) | Medium where there are many crates or rocks |
| 10 | `app.cpp:924-928` | Split-screen runs the whole pipeline per player: shadows, clusters, histogram, bloom, at full settings each | Per-view budget: shadow resolution and cascade count scale with view size. Share the sun cascades when cameras are within a few metres (co-op) | Keeps 2–4 player split-screen playable |
| 11 | `render_post.cpp:88-91,119-120` | Bloom changes `GL_TEXTURE_BASE/MAX_LEVEL` on the chain texture every pass (texture re-validation) | `glTextureView` per mip, created once at resize | Small |
| 12 | `render.cpp:447` and `:593` | `PlanetTerrain::collect` runs twice per view (main pass, then the shadow collection), hashing `drawSet_` into `chunks_` twice | Collect once into `FrameCtx` and reuse | Small CPU |
| 13 | `cluster.glsl` | `uint found[96]` per invocation (register or local-memory pressure); light lists rebuilt every frame even with no point lights | Skip the dispatch when `pointLights == 0`. Two-pass: count, then write. Or Godot's bitmask clustering (`R/godot/…/cluster_store.glsl`, `cluster_render.glsl`) | Small, but grows with hundreds of lights |
| 14 | `voxel.h:42-47` + `render.cpp:295` | Index buffers are 32-bit, though a surface-nets chunk has at most ~33³ + skirt vertices, under 65,536 | 16-bit indices when the count fits (smooth chunks); pack positions as u16 | ~25–40 % less terrain memory (115 MB baseline) and bandwidth |
| 15 | Debug lines `render.cpp:497-522` | New `std::vector` every frame; `glNamedBufferSubData` into a buffer the GPU may still read | Keep the vector; mapped ring | Small |

**Sync points checked.** No `glFinish`. Timer queries are read 4 renders late. The exposure value comes back through a fence and a persistent map. Those are all fine. The only full stalls are `Renderer::screenshot`/`glGetTextureImage` and the window `glReadPixels` (`app.cpp:946`); see §4.2.

## 6. Prioritised top 15 rendering work items for Kosmos

| # | Work | Port from | Effort | Why now |
|---|---|---|---|---|
| 1 | **Planet horizon culling** + near-to-far chunk sort + collect-once (§5 #2, #5, #12) | Own; DQ `world_renderer.cpp:645` | S | Cheapest large win on 1–3.5 km planets |
| 2 | **Terrain arena + MDI** (surfaces and skirts as two MDIs; per-draw data SSBO); 16-bit indices and packed positions | DQ `world_renderer.cpp:229-303,669-709` | M | Removes per-chunk buffers and draws; base for GPU culling, scatter and LOD fade |
| 3 | **Render pass hooks** (ordered layers: opaque, after-opaque, transparent, sky, post-HDR, post-LDR) | DQ `registerRenderLayer` (`DQ/CLAUDE.md:95-97`) | S | Three agents are editing `render.cpp` right now |
| 4 | **Sky IBL**: atmosphere → small cubemap on sun change → GPU prefilter + SH9; used by `voxel.glsl` and `pbr.glsl` | Filament `libs/ibl/src/CubemapIBL.cpp`, `CubemapSH.cpp`; Godot `effects/octmap_*.glsl` | M | Correct ambient and reflections on every planet colour, at dusk, in caves (with AO) |
| 5 | **LUT atmosphere** (transmittance, multi-scatter, sky-view, aerial-perspective volume) for the planet nearest the camera; analytic kept for far planets | Wicked `skyAtmosphere.hlsli` + `skyAtmosphere_*LutCS.hlsl`, `aerialPerspectiveCS.hlsl` | M | Better skies from ground and orbit, cheaper than 12×4 per pixel at 4K |
| 6 | **TAA + motion vectors** (camera-relative previous VP + previous instance and joint matrices), then **FSR1 + dynamic resolution** | Godot `effects/taa_resolve.glsl`, `motion_vectors.glsl`; Filament `antiAliasing/taa/taa.mat`, `fsr/*` | M | Fixes shimmer on voxel edges and foliage; enables soft shadows, cheap AO/clouds/fog accumulation, upscaling |
| 7 | **Textured triplanar terrain** with DQ's blend rules + Terrain3D anti-tiling; **drop the geometry shader** (Mixel4 weights) | DQ `land.glsl`; `R/terrain3d/src/shaders/{dual_scaling,macro_variation,auto_shader}.glsl`; `godot_voxel/…/transvoxel_materials_mixel4.h` | M | The largest visual gap against DQ; also removes the GS and the hash-heavy fragment |
| 8 | **GTAO** (+ bent normals into IBL) | Filament `materials/ssao/gtaoImpl.fs` (GLSL); XeGTAO later | M | Grounds everything: crevices, caves, under vehicles |
| 9 | **Shadow caching and staggering**, Vogel + IGN filtering, point-light shadows in an atlas, contact shadows | DQ `world_fx.cpp:20-22`; Godot `scene_forward_lights_inc.glsl:317-336`, `cube_to_dp.glsl`, `screen_space_contact_shadows.glsl` | M | Shadows are the costliest pass today; point shadows matter for torches, ships and RPG dungeons |
| 10 | **Seamless loading package**:<br>- KTX2/BasisU + PBO staged uploads with a per-frame budget;<br>- async thumbnail readback;<br>- `#line`, parallel compile, program-binary cache, warm-up;<br>- velocity-predicted LOD requests | basis_universal; own | M | "No loading screens" and no hitches (§4) |
| 11 | **Space sky**: real `Galaxy::starsNear` point sprites; baked nebula backdrop; planet globe impostors that cross-fade to terrain | DQ `sky_bodies.cpp`, `space_backdrop.cpp`, `space_bake.glsl`, `planet.glsl`, `sky_body.glsl`, `sky.glsl:108-139` | M | The space sandbox's core look; cheaper than the per-pixel hash and octree for far bodies |
| 12 | **LOD dither cross-fade** (terrain, then models and scatter), then baked detail normals for far chunks | DQ `distant.cpp:295-308`; `solar_system_demo/…/lod_fade.gdshaderinc`; `godot_voxel/shaders/detail_normalmap_shader.h` | S / M | No popping while flying or driving |
| 13 | **Ocean near field**: FFT cascades on a tangent-plane grid round the camera; IBL reflection + SSR; refraction + caustics + foam; analytic sphere kept far away | `R/ocean_waves/assets/shaders/compute/*.glsl`, `spatial/water.gdshader`; DQ `chunk.glsl:110,344-384`; Godot `screen_space_reflection*.glsl` | M–L | Seas are on every template; driving coasts, boats |
| 14 | **Post and look package**:<br>- AgX + 3D grading LUT (per-world looks);<br>- DQ sun rays, flare, sharpen, vignette;<br>- height fog matched to the sky;<br>- photo mode;<br>- colour-blind filters;<br>- quality presets Low → Ultra (saved) with GPU-timer-driven resolution | Godot `effects/tonemap.glsl:179`; Filament `colorGrading/colorGrading.cpp`; DQ `post.glsl`, `post_layer.cpp:3476-3478`, `height_fog.cpp`, `colour_filter.glsl`, `photo_mode.h`, `clouds_volume.cpp:146-160` | M | Polish the owner sees immediately; scalability for weak PCs |
| 15 | **Froxel volumetric fog / light shafts** (uses the clusters + CSM; fog volumes for caves, swamps, storms) | Godot `environment/volumetric_fog.glsl`, `volumetric_fog_process.glsl`; Wicked `volumetricLight_*PS.hlsl` | M | God rays through trees and clouds, atmosphere in caves and dungeons |

**Next after the 15:**
- GPU compute culling (frustum + Hi-Z) → `glMultiDrawElementsIndirectCount` for chunks, scatter and models.
- meshoptimizer LODs + octahedral impostors (Wicked `impostor*`).
- SSIL, then DDGI against the SDF.
- Motion blur and DoF (Filament `dof/`, Wicked `motionblurCS`).
- MSDF text.
- Multiscatter BRDF compensation and KHR material extensions.
- An RHI seam for Vulkan (RESEARCH §18).

## 7. Porting notes (licence and API)

**Godot `renderer_rd` GLSL** (MIT) is Vulkan GLSL 450:
- `layout(set = N, binding = M)` → `layout(binding = M)`.
- Push constants → a UBO or uniforms.
- `sampler` + `texture2D` pairs → `sampler2D`.
- Specialisation constants (`sc_*()`) → `#define`s through `Shader::defs`.
- Mind Godot's `#[compute]` / `#[vertex]` section headers and its `*_inc.glsl` includes.
- `drivers/gles3/shaders/*` is already GL 3.3 GLSL.

**Wicked** (MIT) is HLSL SM6 compute:
- Translate by hand: `RWTexture2D` → `image2D`, `groupshared` → `shared`, `[numthreads]` → `local_size`, `SampleLevel` → `textureLod`.
- Bindless indices (`descriptor_index`) → fixed bindings.
- Its `ShaderInterop_*.h` structs need std140/std430 padding checks.

**XeGTAO** (MIT, Intel) is HLSL. Its `XeGTAO.h` constants map 1:1 onto a UBO.

**Filament** (Apache-2.0) `.mat` files hold GLSL fragments inside a material DSL:
- Take the `fragment {}` bodies and the `.fs` includes; drop matc-specific getters.
- Mark changed files as modified and keep the NOTICE text.

**FSR1** (AMD, MIT) ships inside Filament `materials/fsr/` and Godot `effects/fsr_upscale.glsl`. **SGSR** (Qualcomm) is BSD-3 (`filament/…/sgsr/LICENSE.txt`).

**GodotOceanWaves** (MIT, © 2024 Ethan Truong): GLSL compute with `set=` bindings, a direct port. Its `water.gdshader` is Godot shading language; port the maths only.

**solar_system_demo / zylann.atmosphere / godot_voxel** (MIT, Zylann): `.gdshader` is Godot shading language; rewrite as GLSL (small).

**Bookkeeping:** every ported piece gets a `// Ported from <engine> <path> (<licence>, Copyright <holder>)` header and a row in `K/third_party/NOTICES.md` (`K/AGENTS.md:120-123`). DokuQuest code is the owner's own: no notice is needed, but note the origin in a comment for future readers.

**Watch:** reversed-Z, the infinite far plane and camera-relative positions.
- Every ported depth reconstruction must use `viewZ = near / depth` (see `post.glsl:210`), not a standard projection inverse.
- Every "world position" in a ported shader is camera-relative (or planet-frame for noise that sticks to the ground).
