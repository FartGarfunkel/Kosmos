# Kosmos: Technical Research Notes

*Research compiled 2026-12-09 for the Kosmos space-sandbox game and engine (C++20, SDL2, OpenGL 4.5, Dear ImGui editor, Jolt Physics).*

## How to use this file

Each numbered section covers one reference game or technology and has three parts:

- **Facts**: what the game or tech actually does, with concrete numbers wherever a primary or near-primary source gives them.
- **Sources**: URLs, with the primary ones (developer talks, dev blogs, official docs, source code) listed first.
- **Implications for Kosmos**: concrete recommendations.

Anything I could not confirm from a reliable source is marked **(unverified)**. Numbers taken from datamining or community analysis are marked **(datamined)** or **(community)**. The final section ranks the engine decisions this research supports. Read that first if you only want conclusions.

## Table of contents

1. [Notch's recent projects and "JordGlob"](#1-notch-markus-persson-recent-projects-and-jordglob)
2. [Astroneer terrain](#2-astroneer-terrain)
3. [No Man's Sky: terrain, creatures, universe](#3-no-mans-sky-terrain-creatures-universe)
4. [Lords of Uberdark (Aaron Bishop)](#4-lords-of-uberdark-aaron-bishop)
5. [TUG (Nerd Kingdom, Eternus engine)](#5-tug-nerd-kingdom-eternus-engine)
6. [Rising World](#6-rising-world)
7. [Space/Medieval Engineers, Dual Universe, Seed of Andromeda, Vintage Story](#7-spacemedieval-engineers-dual-universe-seed-of-andromeda-vintage-story)
8. [Meshing algorithms and LOD](#8-meshing-algorithms-and-lod)
9. [Water simulation](#9-water-simulation)
10. [Real orbits and large-world precision](#10-real-orbits-and-large-world-precision)
11. [Infinite procedural galaxy](#11-infinite-procedural-galaxy)
12. [Procedural creatures and flora](#12-procedural-creatures-and-flora)
13. [Live/hot-reload editors, WizardGenie, AI-controllable editors (MCP)](#13-livehot-reload-editors-wizardgenie-ai-controllable-editors-mcp)
14. [Jolt Physics for voxel planets](#14-jolt-physics-for-voxel-planets)
15. [Summary: decisions this research supports](#15-summary-decisions-this-research-supports)

---

## 1. Notch (Markus Persson): recent projects and "JordGlob"

### Facts

**JordGlob exists.** It is the working title of Notch's new planet game, which he first showed on X on **3 December 2026**. Everything below comes from his own posts, read through the fxtwitter mirror of each status.

- **Name.** "Jordglob" is Swedish for "globe". On 4 Dec 2026 Notch confirmed it is "the current project name" ("I guess the debug menu mentions it") and said: "We'll come up with a name. Maybe." The project was first called "Klot" (Swedish for "ball"). He also jokes that he keeps calling it "Jordgubb" (strawberry).
- **Timeline.** Work started "just before thanksgiving" (26 Nov 2026). Notch said "I think we had the entire planet in the first day", and that everything shown so far took about a week and a half. The first video is 2:10 long at 3440×1440 and ends with a flight from space down to the surface.
- **Scope.** It is "a fully modifiable planet". "We're aiming at just the one planet for now. Almost all the gameplay will probably happen on the surface, so the flying to space parts are more a scale flex." He later added: "one planet seems like aiming low now".
- **Built with AI.** Notch prompted Claude to "roleplay as flow state me". He first asked for "programmer art", then for jungles that look "at least as nice as a far cry game". An artist is due to join later.
- **Engine "Kubb" (20 Nov 2026).** Notch asked Claude "to reimplement it from scratch, stating everything my old engine could do". The engine already imports `.vox` files. He named it Kubb: "The tech will be used for Levers and Chests and [unnamed project]". Whether JordGlob runs on Kubb is likely but not stated outright **(unverified)**.
- **Kubb technical details, as posted:**
  - "I'm nesting sparse voxel octtrees at 240 fps in native res. in javascript." The engine runs in a browser.
  - "16 billion animated mobs ... The trick is the same as palette cycling, and it works natively in an indirect SVO ... say 'swaying trees' instead and it's O(1) ... Any node, at any scale, at any rotation. It bottoms out at the unit level for aesthetic reasons, but you can make a one-node sierpinski pyramid by having a node have itself as three of the children." In other words, the voxel octree lets nodes share or point back to other nodes (a DAG of instanced sub-trees), and animation works by swapping pointers.
  - Mobs "are a bit bound to exist on grids size 2^n".
  - Notch says he wrote the original renderer by hand ("I've got git records"), and Claude then rewrote it.
- **Save format.** "The game is saved as seed + change deltas".
- **Water decision (3–5 Dec 2026).** "Major issue for the planet game is water. Even removing a bucket of water from the ocean should, in theory, lower the global ocean level, and people WILL try to drain it on day one." With seed+delta saves, that would create "a ridiculously abstract change delta ... or HUGE save files". He followed with "Expect infinite water again". On 5 Dec: "actual water simulation is WAY too griefable, so I won't be going with that tech". The small stream near spawn "uses a more reliable method for redirecting water". His global-ocean-drain video was pre-rendered, not live engine footage.
- **Smooth or cubes?** The owner calls JordGlob "smooth terrain with no cubes", but **no text source confirms smooth (non-cubic) terrain**. Notch's own hint points the other way: "I told claude to pretend that I [now] think cubes are (obviously) the perfect shape". His recent tech is sparse voxel octrees of unit cells. Treat "JordGlob is smooth" as **(unverified)**. Check the video before you copy any specific look.
- **Levers and Chests.** A "turn-based old school roguelike, presented in the format of an old school first person party-based dungeon crawler", made by his studio Bitshift Entertainment (teased 2024, chosen over "Minecraft 2" in January 2025). In December 2026 he said he wants to make it "as much as I can by hand, JUST to prove that I could", in a ".kkrieger angle where it's all just one single tiny file". On 26 Nov he mentioned an idea for a single ~1 MB HTML file.

### Sources
- https://x.com/notch/status/2128413092195553422 (first JordGlob video)
- https://x.com/notch/status/2128726825648218436 (name confirmed)
- https://x.com/notch/status/2128499957191839989 (one planet, surface gameplay)
- https://x.com/notch/status/2128387610951430471 ("entire planet in the first day")
- https://x.com/notch/status/2123893577873010869 and https://x.com/notch/status/2123894766509400198 (Kubb engine)
- https://x.com/notch/status/2123970391357919632 (SVOs at 240 fps in JS)
- https://x.com/notch/status/2125614580600869023 (indirect SVO, 16 billion animated mobs)
- https://x.com/notch/status/2128505233127161994, https://x.com/notch/status/2128506190950793453, https://x.com/notch/status/2129273879885681006, https://x.com/notch/status/2129296103392911579 (water and save deltas)
- https://x.com/notch/status/2129223001941905863 (original name "Klot")
- https://x.com/notch/status/2129249086368874818 (Levers and Chests made by hand)
- Secondary: https://nowosci.ai/en/article/notch-jordglob-voxel-planet-built-with-claude, https://jordglob.pl/ (fan site), https://vgtimes.com/gaming-news/176766-minecraft-creator-shows-off-early-prototype-of-a-sandbox-game-set-on-a-spherical-planet.html, https://gamesradar.com/games/minecraft/notch-cancels-the-minecraft-2-he-announced-days-prior-because-spiritual-successors-are-always-kinda-sad-nostalgia-dumps

### Implications for Kosmos
- **Save as seed + edit deltas.** Notch, Astroneer and No Man's Sky all converge on this (see §2 and §3). Store *edit operations* or *dirty voxel chunks*, never generated data.
- **Don't let global water be drained.** Notch hit exactly the problem Kosmos would hit. Make oceans an implicit, infinite sea level and simulate only local, bounded water (§9).
- **Use a sparse voxel octree / DAG with shared sub-trees for blocky building content.** That is micro-voxel houses and props, not the smooth terrain. Shared sub-trees make repeated structures and animated variants almost free (Notch's trick).
- **AI pair-programming is a viable way to build an engine fast.** Notch got a whole planet working in a day with an AI agent. Kosmos's plan for an AI-editable live editor (§13) fits this workflow.

---

## 2. Astroneer terrain

### Facts
- **Engine and team.** Unreal Engine 4 with a strict server-client model. Co-founder Brendan Wilson came from Halo/343 Industries.
- **Data and meshing.** Wilson (GDC stream, 2019): each voxel stores a signed density; "if it's negative ... open air, if it's positive ... solid ground. Where that crossover happens ... is where the surface is going to be". The voxels are polygonised with **marching cubes**, and the same pass generates collision.
- **Editing.** "When you're deforming, you're just modifying the voxel data ... subtracting or adding from that density, and then rerun the polygonization for that chunk." Only the chunk you are standing on is rebuilt.
- **Two terrain systems.**
  - The Early Access version (2016) could only produce a surface plus one cave layer, and updating it broke saves.
  - The 1.0 version generates "all the way down to the core". The team can "add and change the algorithms that define the planet landscape without actually breaking peoples' save games".
- **Spherical gravity was painful.** "The fact that gravity is typically −1 on the Y or Z axis is hard-coded everywhere ... becomes a big pain."
- **Hard-coded performance anchors** (datamined, game version 1.44):
  - Each planet is one voxel volume of radius 288,000 units (2.88 km at 1 unit = 1 cm).
  - Level of detail comes from an **octree 8 levels deep**.
  - There are **9 LOD distance thresholds** (Sylva: 768k, 384k, 192k, 96k, 48k, 24k, 20k, 16k, 7k units).
  - A full-detail sphere of 3,000 units (30 m) surrounds each player.
  - A "Terrain Anchor" item pins full detail around itself.
- **Planet sizes.** Most planets share one size. The moons Desolo and Novus are half the diameter (community wiki). Players report walking around a planet in roughly 10–20 minutes **(community)**. The actual voxel cell size has never been published **(unverified)**.
- **Terrain Tool modes:**
  - **Excavate**: soil goes into canisters, or is burned off if they are full.
  - **Elevate**: spends stored soil.
  - **Flatten**: "take a sample of the target terrain's grade, specifically of the triangle the middle dot points at ... replicating that grade over the desired area".
- **Terrain Tool data** (datamined):
  - Strength is capped at 50 and brush size at 3,000.
  - Wide Mod: size +60%, intensity −40%. Narrow Mod: size −60%, intensity +150%. Boost Mod: intensity +50%.
  - Alignment Mod flattens relative to the gravity direction.
  - Inhibitor Mod collects resources and paints terrain without deforming it.
  - Drill Mods 1–3 unlock hardness tiers 1–3.
  - The "Leveling Block" creates terrain snapped to the voxel grid.
  - Base platforms auto-flatten the ground under them (radius 650 to 4,000 units).
- **Soil is a resource.** This came from "Experimental Test 002: Terrain As A Resource" (Aug 2017): raising terrain costs stored soil, while digging costs no power.
- **The "true flat" quirk.** Perfectly flat surfaces only appear at angles aligned to the voxel grid's cube faces, or at 45° to them. Wilson said they improved flattening at all angles, but it is still not perfect.
- **Multiplayer cost.** The host "has to generate and maintain collision information for every player, while processing all of the terrain deformations". The Early Access cap was 4 players, and collision exists only near players.

### Sources
- https://gamedeveloper.com/design/what-i-astroneer-i-s-devs-learned-while-leaving-early-access (Wilson, primary)
- https://gameindustrylibrary.com/documents/gdc-plays-astroneer-with-system-era-s-brendan-wilson (full GDC stream transcript; video https://www.youtube.com/watch?v=POMq4bO2RaI)
- https://blog.astroneer.space/p/day-1-multiplayer-and-beyond (networking, primary)
- https://blog.astroneer.space/p/going-faster (marching cubes optimisation, streaming)
- https://teemo.dev/game-design/astroneer/systems/terrain-and-digging (datamined numbers)
- https://astroneer.fandom.com/wiki/Terrain_Tool, https://astroneer.gamepedia.com/Planet

### Implications for Kosmos
- **Copy the edit model.** The tool changes a density field; only dirty chunks are re-meshed, and collision is rebuilt. Make this incremental and asynchronous from day one.
- **Express the terrain tool as SDF brushes:**
  - dig = subtract a sphere;
  - add = union with a sphere, paid for in soil;
  - flatten = blend toward a plane SDF sampled from the hit triangle's normal ("align" mode uses the gravity up vector instead);
  - smooth = low-pass filter the density.
- **Keep the Astroneer conventions.** Soil is a resource, brush size and intensity mods trade off against each other, and hardness tiers gate deeper rock.
- **Never hard-code "up".** Every system takes a gravity/up vector from day one (character, vehicles, particles, AI, camera).
- **Generate collision only near players and active dynamic bodies.** Astroneer's 30 m full-detail sphere is a good starting radius. Budget host CPU per player for multiplayer.
- **Version the generator.** Saves keep edit deltas against a *versioned* generator, so improving terrain generation doesn't break saves (Astroneer's second system was built for exactly this).

---

## 3. No Man's Sky: terrain, creatures, universe

### Facts (GDC 2017, "Continuous World Generation in No Man's Sky", Innes McKendrick)
- **Engine.** Custom C++, shipped on PC and PS4. On PS4 some generation jobs run as **compute shaders**.
- **Planet geometry.**
  - They first generated on a flat infinite plane and wrapped it onto a sphere in a shader. This caused pinching, "swimming" coordinates and points that could not be shared between players. Cartographic projections were too costly to invert.
  - The final design **simulates on the sphere** but **stores voxels on a cube**. The sphere→cube mapping normalises the direction and picks the face by the largest absolute axis.
  - The hairy-ball theorem means no continuous tangents on a sphere. They work around it with triplanar mapping and locally propagated tangents.
- **Voxel band.**
  - Voxel data covers only **~128 m of height**, because distortion grows with distance from the sphere surface.
  - Big relief comes from a per-column **elevation offset of ~600 m–1 km** added to the radius in the transform (one noise sample per transform, cached).
- **Regions:**
  - Nearest-LOD voxels are **1 m³**.
  - Regions are **32×32×32 m** but are polygonised as **~36³** with overlap, so precision seams don't show cracks.
  - A voxel is ~**6 bytes**: 2 bytes density, two material IDs, and a 2-byte blend between them.
  - Voxel data stays uncompressed in RAM for fast edits and height tests.
- **LOD.**
  - **6 LODs**, each twice the size of the previous one. Lower LODs also thin out data, more vertically than horizontally.
  - Regions live in an **octree**; there is one octree per solar system, swapped between planets.
  - Distant planets use cheap "voxel spheres two voxels high", meshed as 6 cube faces.
- **Generation pipeline, per region, as jobs:** generate → polygonise → spherify → physics mesh → nav mesh → populate (plants, creatures, buildings).
  - Priority is visual: low LOD fills in first, then whatever is in front of the camera.
  - The main thread only syncs buffers and physics.
- **Top-down seed chain.** Solar-system seed → system descriptor → planet descriptor → terrain generator.
  - Each intermediate descriptor can be written out (as XML) for debugging and regression tests.
  - Generation is **data-local and stateless**: a voxel cannot know its neighbours, so erosion is modelled as an end state, not a process.
- **Terrain functions.**
  - A 2D pass handles elevation and feature masks (mountains, plains, rivers).
  - A 3D noise pass adds turbulence and domain warping. Density is reduced with height to kill floating islands.
  - Perlin "worms" are subtracted to make caves.
  - **Offset grids** place resources and buildings. They allow "nearest building from any point" queries, even from space.
  - Sean Murray's companion talk covers "Uber Noise": layered Perlin, billow and ridged noise with slope/altitude erosion and domain warp.
- **Meshing:**
  - They switched **from marching cubes to dual contouring** to keep sharp corners, clamping vertices that fall outside their cell ("mass points").
  - A separate cubic (Minecraft-style) mesher draws resource deposits at near LODs.
  - A flat-plane mesher draws water. McKendrick expects to move water to an implicit shader.
- **Shading.**
  - Two normals per vertex: a smooth one for texturing and a face one for lighting, giving the low-poly look. Both are octahedron-encoded.
  - Two materials plus a blend value per vertex, with **triplanar texturing** across the whole planet.
  - Texture height atlases are used at 2 scales that swap continuously as you approach.
- **Population.**
  - Noise-threshold placement plus offset grids; larger objects are placed on lower LODs.
  - Objects re-snap to the ground when finer LODs arrive, and fade from impostor to model.
  - Creatures have pre-computed paths and are spawned only when the player is near.
  - Objects fade in by dithering.
  - An automated "smoke test" captures performance on fixed planets every build.

### Facts (creatures and universe)
- **Creatures** are assembled from artist-made parts with probability weights, recorded in scene/descriptor files. Parts also carry multiple procedural textures and palettes.
- Templates share skeletons: "horse" and "deer" share one, as do "shark" and "dolphin" (community reverse-engineering).
- **Universe size.** "18 quintillion planets" is 2^64 ≈ 1.8×10^19, the space of a **64-bit seed**. The game has 255 galaxies. A 12-glyph portal address encodes 48 bits (planet index, system index, region XYZ) within a galaxy **(community)**.

### Sources
- https://gameindustrylibrary.com/documents/continuous-world-generation-in-no-man-s-sky (full transcript); video https://youtube.com/watch?v=sCRzxEEcO2Y; GDC Vault https://gdcvault.com/play/1024265
- Sean Murray, "Building Worlds in No Man's Sky Using Math(s)": https://youtube.com/watch?v=C9RyEiEzMiU
- https://gamedeveloper.com/programming/what-the-code-of-i-no-man-s-sky-i-says-about-procedural-generation (reverse-engineering summary)
- https://nomanssky-archive.fandom.com/wiki/Procedural_generation (shared skeleton templates, community)
- https://nomanssky.fandom.com/wiki/Galaxy (seeds, galaxies, community)

### Implications for Kosmos
- **Planet layout.** Use a **cube-sphere**: six faces, each with an octree/quadtree of chunks. Run gameplay in true 3D sphere space and use cube space only for storage.
- **Shell storage.** Store voxels only in a shell around the surface, with a 2D elevation offset in the mapping. This keeps 3D voxel storage bounded while allowing kilometre-scale relief. Allow deeper "deep voxel" columns only where edited or where caves are generated.
- **Starting parameters:** 1 m voxels at LOD0, 32³ chunks meshed with a 1–2 voxel apron, 6+ LODs, about 4–6 bytes per voxel (density + 2 materials + blend).
- **Generator style.** Keep it a stateless function of (seed, position). Emit debug descriptors per stage, and build a smoke-test harness early.
- **Separate meshers for separate jobs:**
  - a smooth/dual mesher for terrain;
  - a block mesher for ore indicators and built blocks;
  - an implicit shader for ocean surfaces.
- **Load order.** Prioritise jobs as low-LOD first, then the view frustum, and spawn creatures only near players.

---

## 4. Lords of Uberdark (Aaron Bishop)

### Facts
- **Funding.** Kickstarter ran 5 Jul – 7 Aug 2011 and raised **$22,853 from 1,547 backers** (goal $20,000). The pitch: "a 3D voxel-based mining and building game with smooth geometry and cartoon-style graphics", "much like Infiniminer". Notch's tweet helped it go viral.
- **Earlier engines** (Bishop interview, 2011): "The first had everything constructed entirely of cubes — but allowed for non-axis-aligned blocks… you could construct an arch, block by block — or knock a building down and watch every piece fly." He dropped it as too processor-intensive, especially for multiplayer.
- **The shipped engine** offered "ray-traced lighting, crossfaded textures, and a really nice water effect", and was chosen partly because it "does allow for nice fluid flows" (water/lava flow was planned).
- **Tools.**
  - The original build tool was a **sphere** brush (smooth terrain). Alpha 36 added a **block-shaped build mode** alongside it.
  - There is a **pickaxe** for mining and an axe; you can raise walls and stamp whole prefab bases into terrain.
- **Status.** Alpha 0.53 was sold on the official site. Development and the YouTube channel stopped updating about 8 years ago (community). Planned features included airships, cannons and NPC "Dorfs" with chores and tower-defence-style fortifications.
- **Not confirmed.** I found **no** source for "tiny voxels" or for ship building grids in Lords of Uberdark. Airships were only *planned* **(unverified)**.
- **Aaron Bishop's earlier work.** SoulFu, an open-source action roguelike. Its engine "couldn't handle" digging or random terrain, which motivated the voxel engine.

### Sources
- https://kickstarter.com/projects/901026204/lords-of-uberdark-3d-voxel-based-mining-building-g
- https://nerd-age.com/lords-of-uberdark-interview (Bishop interview)
- https://nerd-age.com/lords-of-uberdark-alpha-36-zombie-edition (block build mode, pickaxe)
- http://www.lordsofuberdark.com/ (alpha 0.53)
- https://www.rockpapershotgun.com/organic-minecraft-lords-of-uberdark, https://reddit.com/r/IndieGaming/comments/18forx1/what_happened_to_lords_of_uberdark

### Implications for Kosmos
- **Offer both build brushes.** The "sphere brush vs block brush" switch is a cheap, proven way to give one smooth-voxel system both organic and blocky building. Kosmos can offer brush shapes (sphere, box, cylinder, wedge) on the same SDF terrain, separate from the real block grids.
- **The pickaxe is a small discrete subtractive brush with an impact feel.** Give it a fixed volume per hit, hardness checks and debris particles. It complements the continuous Astroneer-style tool.
- **Heed Bishop's lesson.** A fully physical "every block is a rigid body" world is too costly, especially networked. Keep built structures as one rigid body per connected grid (Space Engineers style, §7), and only break off pieces when connectivity changes.

---

## 5. TUG (Nerd Kingdom, Eternus engine)

### Facts
- **Representation.** TUG stores voxels as a **signed distance field**, positive outside and negative inside ("Dev Blog #44: Voxelize This", 2015).
  - Adding a shape takes the **min** of the two fields.
  - Removing one negates the shape and takes the **max**. Any shape with a distance function can be added or removed.
- **Mesher.** A surface-nets-style dual method:
  1. Find the voxel edges with sign changes.
  2. Interpolate the crossing points.
  3. Place one vertex per cell at the **average of its edge intersections**.
  4. Connect the 4 cells around each sign-changing edge into 2 triangles.

  They explicitly chose this over "Dual Contouring with QEFs" for speed. Their 2013 tech video talked about dual contouring as the quality target.
- **Engine.** In-house "Eternus" engine with its own rigid-body physics for interactive objects (dev blog #27).
- **Building complaint.** Reviewers found precise building awkward because "TUG uses voxels with contours as opposed to fixed unit sizes". Exactly how placed blocks coexisted with terrain (separate grid vs SDF shapes) is not documented in what I found **(unverified)**. The blog implies blocks were also SDF shapes in the same field.

### Sources
- https://nerdkingdomofficial.tumblr.com/post/119558446658/dev-blog-44-voxelize-this (primary)
- https://engadget.com/2013-05-18-tug-tech-video-shows-off-in-house-engine.html
- https://www.tumblr.com/nerdkingdomofficial/107546578378/dev-blog-27-stop-lag-the-leading-cause-to-nerd
- https://pcgamer.com/tug-review-early-access

### Implications for Kosmos
- **SDF + min/max CSG is the simplest correct edit model,** and it is what Astroneer-style tools need.
- **Surface nets (vertex = average of edge crossings) is a good first mesher:** fast, few triangles, and upgradeable to DC (QEF) later without changing the data.
- **TUG's lesson.** Contoured voxels make precise building frustrating. Kosmos should give buildings their own **exact grid representation** (§7), not SDF shapes in the terrain field.

---

## 6. Rising World

### Facts
- **Developer and engines.** JIW-Games (developer "red51"). The game moved from a Java engine to **Unity** (the "new version", 2021+).
- **Construction elements.** In the Unity version "there is no longer a distinction between blocks and construction elements. Instead every block can now be freely rotated and resized".
  - Update 0.2 (Apr 2021) shipped 27 shapes (block, slope, rounded block, cone, …) and 198 textures.
  - It added modular snapping, an independently editable upper surface ("surface offset/scale" for tapers) and a texture-scale control.
  - Building grid sizes go down to **0.0625 and 0.03125**.
  - A 1×1×1 block is ~0.5 m (forum, community).
- **Data format** (from the developer's blueprint spec):
  - Each construction element stores position (3 floats), rotation quaternion (4 floats), size (3 floats), shape type ID, texture, colours, surface offset/scale (6 floats), thickness, texture scale and flags.
  - red51: a block "consumes roughly 100 bytes, but if it was a mesh, it would be between 2 and 8 KB".
  - Terrain is a 3D array of 16-bit values: **8 bits of density/"strength" (0–100, used for smoothing)** plus **8 bits of terrain material ID** (0 = air).
- **Mining.** The pickaxe digs terrain (dirt, stone) and breaks placed blocks. Update 0.9.4 added visible cracks on terrain and construction elements while digging, and texture streaming for construction elements.
- **Terrain voxel size and structural physics** are not documented in what I found **(unverified)**.

### Sources
- https://forum.rising-world.net/thread/11276-update-0-2-building-update (primary changelog)
- https://forum.rising-world.net/thread/11808-blueprints-format-unity (developer's data spec)
- https://forum.rising-world.net/thread/13038-design-utility (100 bytes vs 2–8 KB)
- https://forum.rising-world.net/thread/15720-update-0-9-4-third-person-view-smarter-npcs-sharks-dolphins-and-more
- https://forum.rising-world.net/thread/15489-help-with-building (0.5 m block, community)

### Implications for Kosmos
- **Treat "free-size" construction elements as a second building mode.** They give architectural freedom (beams, planks, tapered roofs) that pure voxels can't. Store them as ~100-byte parametric primitives (shape ID + transform + size + material + taper) and generate meshes at load. This complements the micro-voxel grid.
- **A 16-bit terrain voxel (8-bit density + 8-bit material) is a proven compact layout.** It matches NMS's ~6 bytes only if multi-material blending is dropped.
- **Pickaxe feedback.** Show crack decals at the hit point (damage accumulates per voxel or element), then remove material.

---

## 7. Space/Medieval Engineers, Dual Universe, Seed of Andromeda, Vintage Story

### Facts
- **Space Engineers (VRAGE), from the public source `MyVoxelConstants.cs`:**
  - `VOXEL_SIZE_IN_METRES = 1`.
  - Content is a byte 0–255 with the iso level at 127, so the surface sits where content crosses 127.
  - Data cells are 8³ voxels and geometry cells are 8³ voxels.
  - At most 5 triangles per cube, i.e. **marching cubes** (some early tech demos claimed dual contouring; community).
  - Storage is a voxel octree whose LOD0 is written and higher LODs are derived (ModAPI `IMyStorage`). Files are `.vx2`.
- **SE planets:**
  - In SE1 the surface comes from a **cube-mapped planetary heightmap** plus voxel edits, so it is 2.5D.
  - The SE2 dev diary (Aug 2025, VRAGE3): voxel size is 1 m; the heightmap has 1 px per 8 voxels, plus a detail heightmap for an effective 1 m. SE2 adds separate small "voxel storages" for overhangs and boulders and subtracts caves, which makes the surface "fully 3D".
  - SE2 material transitions now span several voxels, guided by a height mask.
- **Blocks and gravity in SE:**
  - Large grid **2.5 m**, small grid **0.5 m**. Ships and stations are grids: rigid bodies made of blocks.
  - Planet gravity is constant out to the "hill max" radius, then falls off as **(r_max/r)^7**, cutting off at 0.05 g.
  - Combined with the vanilla 100 m/s speed cap, real orbits are effectively impossible.
- **Medieval Engineers:** small blocks **0.25 m**, large blocks **2.5 m**. The planet version (v0.3, Oct 2016) has a **10 km radius** planet with multiple map layers.
- **Dual Universe (Novaquark, Unigine-based):**
  - "**25 cm precision voxel technology** to modify the environment or construct buildings/ships", "64-bit planetary engine", and "unlimited LOD" for planet-sized constructs.
  - A voxel stores **material + vertex position** (a Hermite-style field, dual-contouring-like). Each vertex can be moved up to 1.5 voxels in either direction, quantised to 84 positions per voxel width (Vertex Precision Tool wiki).
  - Players build ships out of the same voxels as the terrain.
- **Seed of Andromeda:** round *cubic*-voxel planets built from a cube-to-sphere mapping, with voxel size and "up" varying across the faces (open source; technical video and reddit write-up).
- **Vintage Story:** the chisel subdivides one block into a **16×16×16** micro-voxel grid (1/16 of a block) for decorative shapes ("microblocks").

### Sources
- https://raw.githubusercontent.com/KeenSoftwareHouse/SpaceEngineers/master/Sources/VRage/Voxels/MyVoxelConstants.cs (primary, source code)
- https://keensoftwarehouse.github.io/SpaceEngineersModAPI/api/VRage.ModAPI.IMyStorage.html
- https://2.spaceengineersgame.com/mareks-dev-diary-august-21-2025 (SE2 voxels, primary)
- https://spaceengineerswiki.com/Planet, https://spaceengineers.wiki.gg/wiki/Modding/Reference/Tools/SEUT/Planet_Editor (gravity falloff)
- https://medievalengineers.com/features, https://en.wikipedia.org/wiki/Medieval_Engineers
- https://en.wikipedia.org/wiki/Dual_Universe, http://dualthegame.com/press, https://dualuniverse.fandom.com/wiki/Vertex_Precision_Tool, https://mmorpg.com/news/dual-universe-dives-deep-into-voxelmancy-with-a-peek-at-the-upcoming-vertex-precision-tool-vpt-2000124232
- https://www.reddit.com/r/gamedev/comments/303smv/technical_explanation_of_new_round_voxel_planet/, https://www.youtube.com/watch?v=bJr4QlDxEME (Seed of Andromeda)
- https://wiki.vintagestory.at/Chisel/en

### Implications for Kosmos
- **Keep terrain and buildings as two systems.** Every successful game here separates *terrain voxels* (density, ~1 m) from *construction grids* (exact cells, their own transform, rigid body). Kosmos should do the same:
  - **Terrain**: SDF voxels, 1 m at LOD0. A 0.5 m "fine" tier near players is optional.
  - **Grids**: entities with their own transform (anchored to a planet, or dynamic as a ship or vehicle). Default cell **0.25 m** (Medieval Engineers small block). A "large" cell of 2.5 m suits quick building.
- **Reach 2.5 cm with chiseling, not a global grid.**
  - Let any 0.25 m grid cell be "chiseled" into a **10×10×10** micro-grid, giving **2.5 cm voxels** (Vintage Story's idea, at 1/10 instead of 1/16).
  - A 1-bit occupancy plus one material is 1,000 bits ≈ **125 bytes per chiseled cell**. Add a small palette for multi-material cells.
  - A global 2.5 cm grid would cost 64,000 voxels/m³ (≈64 KB/m³ at 1 byte each). That is only feasible sparse, inside build grids, which is exactly what chiseling gives you.
- **Use realistic inverse-square gravity, not SE's r^-7.** Kosmos wants real orbits (§10).
- **Dual Universe-style "vertex offset" voxels are a possible extension** for smooth hull shapes on grids. Keep it optional.

---

## 8. Meshing algorithms and LOD

### Facts
- **Marching cubes (MC)** (Lorensen & Cline 1987):
  - 256 cases per cell; vertices lie on cell edges.
  - It cannot represent sharp features inside a cell. NMS left MC because it "is really bad for creating corners".
  - It has ambiguous cases, though Lengyel's modified tables fix the holes.
  - Used by Astroneer and Space Engineers.
- **Transvoxel** (Eric Lengyel, PhD dissertation 2010):
  - An MC variant with **transition cells** that stitch a full-resolution chunk to a half-resolution neighbour without cracks.
  - It is the standard answer to "MC + LOD seams".
  - Zylann's Godot Voxel Tools uses it in production. Its extras include vertex-shader smoothing of the stitch steps, LOD cross-fading by dithered discard, and **normal-map "detail rendering"** for distant chunks so they look detailed without extra polygons.
- **Surface nets** (Gibson 1998; "naive surface nets" in 0fps):
  - One vertex per cell, at the mean of its edge crossings, joined across sign-changing edges.
  - 0fps benchmarks: MC generated nearly **2× as many primitives** as surface nets. Marching tetrahedra was slowest, with "an order of magnitude more triangles".
  - Output looks MC-like but is smoother, with fewer vertices. TUG used it.
- **Dual contouring (DC)** (Ju, Losasso, Schaefer, Warren, SIGGRAPH 2002):
  - Uses **Hermite data**: edge intersection points plus surface normals.
  - Each cell vertex minimises a **QEF** (quadratic error function), which preserves sharp edges and corners. Supports adaptive octree simplification.
  - Problems: non-manifold output, self-intersections, and vertices escaping their cell (fixed with clamping or a mass-point bias, as NMS did).
  - Used by NMS. Dual Universe's vertex-per-voxel data is DC-like.
- **Manifold DC** (Schaefer, Ju, Warren 2007) fixes non-manifold output. **Dual Marching Cubes** (Nielson 2004; Schaefer & Warren 2004) is a related adaptive variant.
- **Chunked DC with LOD seams** (Nick Gildea's blog):
  - Each chunk owns an octree.
  - Seam meshes are built afterwards from the boundary nodes of neighbouring chunks, which may sit at different LODs.
  - LOD comes from octree simplification, and there is an OpenCL GPU version.
  - A follow-up post fixes a seam bug, showing seams are the hard part.
- **Easier seam alternatives:**
  - NMS overlaps chunks (meshing 36³ for a 32³ region) so precision cracks are hidden.
  - Skirts: downward-extruded edge strips.
  - Zylann's "Clipbox" streaming loads LOD blocks in concentric boxes, clipmap-like, and **supports multiple viewers**. Its octree streaming supports only one.
- **SDF storage tips** (Zylann):
  - Clamp distances so edits stay local, and so uniform chunks collapse to a single value.
  - Quantise to 8- or 16-bit fixed point: 16-bit gives a ±500 range with a ~0.015 step; 8-bit gives ±10 with ~0.078. Use 16-bit when LOD is used, so gradients survive downsampling.
  - Material formats: "single" (8-bit index) or "mixel4" (4 indices + 4 weights at 4 bits each), packed into vertex attributes for shader blending.

### Sources
- https://transvoxel.org/ and https://transvoxel.org/Lengyel-VoxelTerrain.pdf (Lengyel dissertation)
- https://0fps.net/2012/07/12/smooth-voxel-terrain-part-2/ (MC vs MT vs surface nets)
- https://ngildea.blogspot.com/2014/09/dual-contouring-chunked-terrain.html, https://ngildea.blogspot.com/2015/07/fixing-seams-bug.html, https://ngildea.blogspot.com/2015/06/dual-contouring-with-opencl.html
- https://www.boristhebrave.com/2018/04/15/dual-contouring-tutorial/ (DC tutorial, QEF)
- Ju et al. 2002 "Dual Contouring of Hermite Data": https://www.cs.rice.edu/~jwarren/papers/dualcontour.pdf; Schaefer/Ju/Warren 2007 "Manifold Dual Contouring" (IEEE TVCG)
- https://voxel-tools.readthedocs.io/en/latest/smooth_terrain/ (Transvoxel, SDF quantisation, LOD streaming, detail normal maps)
- https://bonsairobo.medium.com/smooth-voxel-mapping-a-technical-deep-dive-on-real-time-surface-nets-and-texturing-ef06d0f8ca14

### Implications for Kosmos

How the candidate meshers compare on Kosmos's needs:

| Need | MC / Transvoxel | Surface Nets | Dual Contouring |
|---|---|---|---|
| Smooth terrain | good | very good | good |
| Sharp edges (flatten tool, cut faces) | poor | poor | **good** (QEF) |
| Multi-material per vertex | easy | **easiest** (one vertex per cell) | easiest |
| LOD seams | **solved** (transition cells) | manual (overlap/stitch) | manual (Gildea seams) |
| Edit speed | fast | **fastest** | slower (QEF solve) |
| Data needed | density | density | density + normals (from gradient) |

**Recommendation.**
1. Use a **dual mesher with one vertex per cell**: surface nets first, with an optional per-cell QEF solve ("DC-lite"). Enable the QEF only where neighbouring voxels have a "hard" material flag (cut rock, flattened pads), and clamp vertices to their cell.
2. Handle seams with an **NMS-style overlap/apron** at first. Move to stitched seams once the LOD octree is stable.
3. If seams become a time sink, fall back to **Transvoxel**, which is the only option with a published, crack-free LOD scheme.
4. Build grids and chiseled micro-voxels use **greedy meshing** (exact cubes), not smooth meshers.
5. Run meshing in worker-thread jobs. OpenGL 4.5 compute shaders are a later optimisation (NMS did generation in compute on PS4).

---

## 9. Water simulation

### Facts
- **Cellular-automaton water** (Minecraft-like): discrete fill levels per cell, flowing down first, then sideways. It is cheap and stable, but block-shaped. Minecraft source blocks are infinite, which avoids "draining" exploits.
- **Height-field shallow water / virtual-pipe model** (Mei, Decaudin, Hu, "Fast Hydraulic Erosion Simulation and Visualization on GPU", Pacific Graphics 2007):
  - Each grid column exchanges water with its 4 neighbours through virtual pipes driven by hydrostatic pressure differences.
  - The update is fully parallel and runs well on a GPU, and the same velocity field drives erosion and deposition.
  - Limitation: a 2D height field per column means no overhangs or waterfalls inside one column.
- **SPH** (particles) and **FLIP/PIC** (hybrid particle-grid; Zhu & Bridson 2005) give real splashes. They cost thousands to millions of particles per local volume, so they suit local effects only. No shipping planet game uses them at planet scale.
- **Teardown.** The world is volumetric voxels, "except for water surfaces and the power lines". Water is a **map-wide water plane** with refraction, not simulated voxels.
- **No Man's Sky.** Oceans are a flat water polygon at sea level on the elevated sphere. A separate polygoniser runs across the planet, and they planned to go fully implicit (shader-only).
- **Astroneer** has no liquid water bodies **(community, unverified)**.
- **Notch's JordGlob** tried true water, called it "WAY too griefable", and conflicted with seed+delta saves. He fell back to "infinite water" and a "reliable" redirect method for streams (§1).
- **Lords of Uberdark** planned water and lava flows in its smooth voxel engine (§4).

### Sources
- https://inria.hal.science/inria-00402079/PDF/FastErosion_PG07.pdf (Mei et al. 2007, primary)
- https://gamedeveloper.com/design/how-beautiful-voxels-laid-the-way-for-i-teardown-s-i-heist-y-framework, https://acko.net/blog/teardown-frame-teardown
- NMS GDC transcript (§3); Notch posts (§1)
- Müller et al. 2003 "Particle-Based Fluid Simulation for Interactive Applications" (SPH); Zhu & Bridson 2005 "Animating Sand as a Fluid" (FLIP)

### Implications for Kosmos
- **Oceans and lakes.** Give each planet one implicit **sea-level sphere** (radius R_sea), plus optional procedurally placed lake planes. Render them in a shader. These are **infinite reservoirs**: buckets never lower them, so saves stay small and there are no drain exploits.
- **Player-made water.** Run a **local simulation bubble** (e.g. 64–128 m around each player) with a voxel CA or a per-chunk virtual-pipe height field.
  - Water touching sea level or a spring snaps to "infinite" behaviour.
  - Settled cells sleep. Only cells that differ from the procedural baseline are saved, as deltas.
- **Buoyancy.** Use Jolt's `BodyInterface::ApplyBuoyancyImpulse(body, surfacePos, surfaceNormal, buoyancy, linearDrag, angularDrag, fluidVelocity, gravity, dt)` against the implicit surface. It takes a gravity vector, so it works with spherical gravity.
- **Effects.** Particles or FLIP are for local VFX only (splashes, waterfalls), never for state.

---

## 10. Real orbits and large-world precision

### Facts
- **Keplerian orbits "on rails".**
  - A body's state is six orbital elements (a, e, i, Ω, ω, M₀ at epoch). Position at any time comes from solving Kepler's equation M = E − e·sin E (Newton iteration).
  - This is analytic and deterministic, costs nothing during time warp, and is trivially network-synchronised (send epoch + elements).
- **Patched conics** (Kerbal Space Program): only one body pulls on a craft at a time, chosen by its **sphere of influence** (r_SOI ≈ a·(m/M)^(2/5)). Trajectories are conics patched together at SOI boundaries. There are no Lagrange points or n-body effects. The mod "Principia" adds full n-body.
- **KSP precision fixes:**
  - **Floating origin**: the world shifts so the active vessel stays near the origin.
  - **Krakensbane**: above a velocity threshold (~750 m/s per community), the reference frame moves with the vessel. This fixed the "Deep Space Kraken", where "KSP prior to 0.17 would move the ship in space, instead of moving space around the ship."
  - Patch 1.1.3 notes mention lowering the floating-origin/Krakensbane thresholds and "use doubles when recomputing velocity".
- **KSP scale.** Kerbin's radius is **600 km** (Earth's is 6,371 km, so about 1/10.6) with ~1 g surface gravity, which implies ~10× Earth density. The whole system is scaled down so gameplay distances are manageable.
- **Star Citizen** converted its CryEngine/Lumberyard-derived engine to **64-bit (double) world positions** around 2015–2016 (Sean Tracy interview).
- **Outer Wilds** keeps the player at the origin and moves the solar system around them **(community-reported)**.
- **Space Engineers** uses r^-7 gravity and a 100 m/s cap, which makes stable orbits impossible (§7). This is a cautionary example.
- **Jolt big worlds** (official docs):
  - Floats are fine "within roughly 5 km from the origin".
  - `JPH_DOUBLE_PRECISION` stores positions in doubles, "accurate even at thousands of kilometers", and runs only **5–10% slower** because doubles are used sparingly.
  - Velocities and rotations stay float, and the broad phase is float: at 10,000 km from the origin its resolution is ~1 m, so performance drops but correctness does not.
  - For space sims Jolt recommends **several PhysicsSystems**. "A planet exists in its own PhysicsSystem where it is static. Rotation of the planet around its axis or around its sun is not modeled in Jolt but applied as an additional matrix transform when rendering". Bodies are moved between systems at boundaries. X4: Foundations used Jolt this way.
- **Double precision in numbers.** A double has a 53-bit mantissa. At 1 AU (1.5×10^11 m) the step is ~30 µm; at 1 light-year (9.5×10^15 m) it is ~2 m. Doubles are therefore fine *within* a star system but not for galaxy-wide coordinates.

### Sources
- https://wiki.kerbalspaceprogram.com/wiki/Terminology, https://wiki.kerbalspaceprogram.com/wiki/Kerbin, https://wiki.kerbalspaceprogram.com/wiki/Deep_Space_Kraken, https://wiki.kerbalspaceprogram.com/wiki/API:Krakensbane, https://kspmoddinglibs.github.io/KSPDocsSite/class_krakensbane.html
- https://forum.kerbalspaceprogram.com/topic/124639-what-are-patched-conics/
- https://gamersnexus.net/gg/2622-star-citizen-sean-tracy-64bit-engine-tech-edge-blending
- https://github.com/jrouwe/JoltPhysics/blob/master/Docs/Architecture.md ("Big Worlds", "Space Simulations")
- https://en.wikipedia.org/wiki/Floating_origin

### Implications for Kosmos
- **Hierarchical coordinates:**
  1. **Galaxy**: `int64` sector coordinates plus star ID.
  2. **Star system frame**: `double`, origin at the barycentre or star. Planets and moons move on **Kepler rails**.
  3. **Planet frame**: `double`, co-rotating with the planet, so terrain and buildings are static.
  4. **Render and physics locals**: `float`, camera-relative, rebased every few km.
- **Physics layout.** Build Jolt with **`JPH_DOUBLE_PRECISION`**. Give **one PhysicsSystem per loaded planet** (planet frame, static terrain) and one per "space bubble" around ships away from planets. Hand bodies over at an atmosphere or altitude boundary.
- **Ship trajectories:**
  - Coasting ships go **on rails** (patched conics) once they are out of physics range and not thrusting.
  - Thrusting or nearby ships use **numerical integration** (semi-implicit Euler at the physics rate, with gravity from the current SOI body).
  - A pure n-body integrator is only needed for ships, never for planets.
- **Time warp.** Only allowed when every relevant craft is on rails. In multiplayer, the server decides (all players must agree, or ships get split into subspaces).
- **Scale.** Real-size Earth-class voxel planets are infeasible to store and edit. Use KSP-style **scaled planets**: radius 1–20 km for small/editable worlds, up to ~100–600 km for showpiece planets with coarser editable areas. Raise density so surface gravity stays ~0.3–1.5 g. Orbital mechanics stay real; only radii and masses are game-tuned.

---

## 11. Infinite procedural galaxy

### Facts
- **Elite Dangerous (Stellar Forge):**
  - A **1:1 Milky Way** with ~**400 billion** star systems, seeded with real catalogue stars (~160,000 according to David Braben) and filled procedurally by simulating star and system formation.
  - System names come from position: a sector name, then a "boxel" (sub-cube) code whose size letter encodes the mass class (community guides).
- **SpaceEngine** (Vladimir Romanyuk, dev blog 2010):
  - Each galaxy is a **10-level octree**. "Nodes of level 0 contain the brightest stars, level 1 weaker stars, …, level 9 dim red dwarfs."
  - Density follows "a typical luminosity function", plus galaxy structure (spiral arms, disk, bulge, halo, exponential falloff). Blue giants concentrate in the arms.
  - Nodes are generated and deleted on demand. "A unique seed is assigned to [each star], so the same stars are always created at the same places." A star's "name" is galaxy index + tree level + node number + star index.
  - Low-level nodes repeat, but top-level nodes are unique, so repeated "constellations" are invisible.
  - About 300k stars render in ~100 VBOs. Flying faster than generation can keep up leaves "empty blocks", so the cheat reduces recursion depth at high speed.
- **No Man's Sky:** 64-bit seeds and a top-down seed chain (system → planet → terrain), with debug descriptors at each stage (§3).
- **Main-sequence frequencies** (solar neighbourhood, Harvard/MK classes):

  | Class | O | B | A | F | G | K | M |
  |---|---|---|---|---|---|---|---|
  | Share | 0.00003% | 0.13% | 0.6% | 3.0% | 7.6% | 12.1% | 76.45% |

  Giants and white dwarfs must be added separately. About 93% of stars are main sequence (astronomy.SE table). The source table is LeDrew 2001 via Wikipedia's stellar classification article.

### Sources
- https://spaceengine.org/news/blog100201 (primary, octree star generation)
- https://www.space.com/31366-elite-dangerous-stellar-forge-interview.html, http://polygon.com/2014/12/4/7333709/elite-dangerous-milky-way-stellar-forge-human-cruelty, https://forums.frontier.co.uk/threads/marxs-guide-to-boxels-subsectors.618286
- https://wikipedia.org/wiki/Stellar_classification, https://astronomy.stackexchange.com/questions/53888/what-are-probabilities-of-finding-a-star-with-the-specific-stellar-type

### Implications for Kosmos
- **Galaxy structure.** A SpaceEngine-style **luminosity-layered octree** per galaxy: bright stars in coarse nodes, dim stars in fine nodes. Node seed = `hash64(galaxySeed, level, nodeX, nodeY, nodeZ)`, using an integer hash such as SplitMix64, PCG or xxHash. Draw spectral classes from the MK table, weighted by galactic density (arms, disk, bulge).
- **Determinism rules:**
  - Integer hashing for all IDs and choices.
  - **Separate RNG streams per purpose** (orbits, terrain, life, names), so adding a feature doesn't reshuffle existing worlds.
  - Avoid float-dependent branching in generators that must match across machines (server and clients).
  - Version every generator.
- **IDs.** A system ID like `{galaxy, level, node, index}` doubles as the save key and the network address, so no global database is needed.
- **Debugging.** Emit per-stage descriptors (JSON) like NMS, so the editor and the AI agent can inspect and diff generated systems.

---

## 12. Procedural creatures and flora

### Facts
- **No Man's Sky creatures.** Built from artist-made parts with selection probabilities and per-part texture/palette variants. Templates share skeletons (horse/deer, shark/dolphin). Movement comes from pre-planned creature routes, and creatures are instantiated only near the player (§3).
- **Spore** (Hecker et al., "Real-time Motion Retargeting to Highly Varied User-Created Morphologies", SIGGRAPH 2008):
  - Animators author motions once, on generic body-part semantics.
  - At runtime the system retargets them to arbitrary player-made bodies (varying leg counts and lengths, spines) using IK, solving per frame.
- **Rain World:** fully procedural, physics-driven animation of creatures made of connected point masses, with IK limbs. GDC 2016 talk by Joar Jakobsson and James Primate. The exact talk title, "The Rain World Animation Process", is from memory **(unverified)**.
- **Plants:**
  - **L-systems** (Lindenmayer; Prusinkiewicz & Lindenmayer, *The Algorithmic Beauty of Plants*, 1990, free online) give compact grammar-based branching.
  - **Space colonization** (Runions, Lane, Prusinkiewicz, Eurographics NPH 2007) grows branches toward a cloud of attraction points. It produces natural crowns that fill a chosen envelope shape.
- **NMS flora placement** recurses down scales (tree → bush → small plants → pebbles) for natural density (Innes, quoting Kate Compton).

### Sources
- https://chrishecker.com/Real-time_motion_retargeting_to_highly_varied_user-created_morphologies, https://chrishecker.com/images/c/cb/Sporeanim-siggraph08.pdf
- https://algorithmicbotany.org/papers/colonization.egwnp2007.large.pdf (space colonization), http://algorithmicbotany.org/papers/#abop (ABOP)
- https://nomanssky-archive.fandom.com/wiki/Procedural_generation, NMS GDC transcript (§3)

### Implications for Kosmos
- **Creatures** use **archetype skeletons** (biped, quadruped, hexapod, serpent, flyer, swimmer):
  - Socketed **part libraries** (heads, torsos, limbs, tails) with per-planet palettes, driven by the species seed.
  - Size scales with planet gravity.
- **Animation** is a **procedural gait** (phase-offset legs, step triggers) plus **2-bone IK foot placement** using Jolt raycasts along the local up vector. Authored clips are retargeted Spore-style later.
- **Flora:** space colonization or an L-system, generated per species at planet load and cached as meshes plus impostors. Scatter them with NMS-style noise thresholds and offset grids, recursively from large to small.
- **Simulation scope:** like NMS, simulate creatures only in active bubbles. Far ones exist only as deterministic spawn points.

---

## 13. Live/hot-reload editors, WizardGenie, AI-controllable editors (MCP)

### Facts
- **Godot.**
  - The editor is itself a Godot application, built from the engine's own UI nodes. Tools and plugins are ordinary scripts (`@tool` makes a script run in the editor).
  - Scenes and scripts hot-reload while a game is running.
- **Unity.** Play Mode runs the game inside the editor. "Enter Play Mode Options" can skip the domain reload and scene reload to start faster, at the cost of static-state bugs.
- **Unreal.** **Live Coding** patches C++ in a running editor or game. It is built on Molecular Matters' **Live++**, which is also licensable for custom engines.
- **Handmade Hero** (day 21+):
  - The platform layer loads the game code DLL and reloads it when the file changes.
  - All game state lives in memory owned by the platform layer, so it survives reloads.
  - Later episodes add looped input record and playback for live tweaking.
- **cr.h** (fungos/cr):
  - A single-header C/C++ hot-reload library tested on Linux, macOS and Windows.
  - A host calls `cr_plugin_update` each frame. The guest exports one `cr_main`.
  - It includes **crash protection with rollback** to the previous good version, and static-state transfer.
- **Tooling.** Tracy (frame profiler) and Dear ImGui (docking branch, plus ImGuizmo for transform gizmos) are the usual base for a custom-engine editor.
- **WizardGenie** (part of the **Sorceress** suite; desktop app and browser):
  - Described as "the AI-native game engine at the heart of Sorceress — describe the game you want, and WizardGenie writes, runs, and iterates on it in real time."
  - A chat coding agent works with Claude, GPT, Gemini and DeepSeek, or with local Ollama/LM Studio models.
  - Live game preview with runtime error reporting and **editor scene interaction**.
  - Checkpoints and project memory for rollback.
  - **MCP servers and skills panels**, so external tools can be connected.
  - **Roblox Studio and Unreal Editor integrations**, where the AI connects to the live scene, inspects errors and uses editor tools.
  - Voxel builder, world/biome generation from prompts, procedural trees via Blender, and a "Procedural Walk" tool.
- **MCP servers for editors:**
  - **Godot**: many open-source servers. Common tools launch the editor or project, capture debug output, read the live scene tree, set node properties, evaluate expressions, simulate input, **take screenshots**, hot-reload scripts, run DAP breakpoints and parse scene files. Some have 160–300+ tools.
  - **Unity** (CoplayDev "MCP for Unity"): `manage_scene` (get/load/save/query), `manage_gameobject`, `read_console`, and `manage_camera` (screenshots, multiview), plus a CLI that sends raw tool calls.
  - **Blender** ("BlenderMCP" add-on by ahujasid): the README names `get_scene_info` and `execute_blender_code` (runs Python inside Blender). Object-info and viewport-screenshot tools are commonly cited but not in the README **(unverified)**.
  - The common pattern: **an in-editor plugin opens a local socket; an MCP server (stdio) translates tool calls into editor commands; screenshots return as images so the agent can check its own changes.**

### Sources
- https://docs.godotengine.org/en/4.3/tutorials/plugins/running_code_in_the_editor.html, https://stride3d.net/blog/open-worlds-intro-to-foss-game-engines (editor runs on Godot)
- https://docs.unity3d.com/Manual/ConfigurableEnterPlayMode.html
- https://liveplusplus.tech/ (Live++), https://dev.epicgames.com/documentation/en-us/unreal-engine/using-live-coding-to-recompile-unreal-engine-applications-at-runtime
- https://yakvi.github.io/handmade-hero-notes/html/day21.html
- https://github.com/fungos/cr, https://polymonster.co.uk/blog/live-reloading
- https://github.com/wolfpld/tracy, https://github.com/ocornut/imgui, https://github.com/CedricGuillemet/ImGuizmo
- https://sorceress.games/wizard-genie, https://sorceress.games/wiki/wizard-genie
- https://github.com/CoplayDev/unity-mcp, https://coplaydev.github.io/unity-mcp/reference/tools
- https://github.com/Vollkorn-Games/godot-mcp, https://github.com/Fulviuus/godot-mcp, https://github.com/fernforestgames/mcp-server-godot-editor
- https://github.com/ahujasid/blender-mcp

### Implications for Kosmos
- **Editor = game.** Run the ImGui editor in the same process as the game (Godot-style). "Play" snapshots the world (seed + deltas + entity state), runs it, and restores on stop.
- **Hot reload, two tiers:**
  1. **Data and shaders**: a file watcher reloads assets, generator parameters (JSON) and GLSL instantly.
  2. **Gameplay C++**: a `kosmos_game` shared library reloaded cr.h-style. All persistent state lives in engine-owned arenas or ECS storage, and the reload rolls back if it crashes.
- **One command bus for human and AI.** Every edit (spawn, delete, set property, voxel brush, generator tweak, camera move) is a serialisable command with undo/redo. ImGui panels and the AI agent issue the *same* commands, so both see each other's changes live. Show the agent's selection and cursor in the viewport.
- **Built-in MCP server** (localhost only):
  - Tools: `scene.query`, `entity.get/set`, `entity.spawn/delete`, `voxel.brush`, `gen.set_param/reseed`, `camera.set`, `viewport.screenshot` (glReadPixels → PNG), `log.read`, `sim.play/pause/step`, `undo/redo`, `profiler.snapshot` (Tracy zones).
  - Return structured JSON plus images. This mirrors the Godot and Unity MCP designs and WizardGenie's "live scene" integration.

---

## 14. Jolt Physics for voxel planets

### Facts
- **Shapes** (official architecture doc):
  - **MeshShape** for triangle soups, mostly static.
  - **HeightFieldShape**: NxN heights, static only, Y-up, so a non-Y up axis needs a RotatedTranslatedShape.
  - **StaticCompoundShape**: built once, tree-organised.
  - **MutableCompoundShape**: changeable at runtime, list-organised, slower to query.
  - **Custom shapes** derive from `Shape` and register collision functions ("quite a bit of work").
- **Runtime terrain edits** (jrouwe, Discussion #1067):
  - "The MeshShape really wasn't made to be updated at run time". Its creation "was always meant to be an offline process". Even so, v5.x made `MeshShape` creation ~25% faster with ~1000× fewer allocations, so building on worker threads is viable.
  - He suggests dividing terrain into a grid of tiles, each its own shape, rebuilt when edited. `StaticCompoundShape`s "are fairly cheap to create at run-time". Use `MutableCompoundShape` if tiles change very often. Choose the tile size by profiling.
- **Body management.**
  - Batch-add with `AddBodiesPrepare` (callable from a background thread) and `AddBodiesFinalize`. Adding many bodies one by one degrades the broad phase.
  - Removing a body does **not** wake its neighbours. Call `ActivateBodiesInAABox` after an edit.
- **Characters.**
  - `CharacterVirtual` is not a rigid body. It does collision queries in its own `Update`, and supports stair stepping, ground sticking, and an optional inner rigid body (`mInnerBodyShape`) for sensors.
  - The official **CharacterPlanetTest** sample computes `up = normalize(position)` each frame, calls `SetUp(up)`, and applies its own gravity (`-up * g`) with the global gravity factor at 0.
  - Vehicles and characters need their up axis set explicitly.
- **Units and limits.**
  - SI units. Dynamic objects should be **0.1–10 m** in size and move at 0–500 m/s. Static objects can be up to **2,000 m**.
  - Floats are accurate to about 5 km from the origin; `JPH_DOUBLE_PRECISION` extends that to thousands of km at 5–10% cost.
  - Space-sim advice: use multiple `PhysicsSystem`s and keep planets static in their own system (§10).
- **Determinism.** Deterministic given the same API call order and binary. `CROSS_PLATFORM_DETERMINISTIC` (~8% slower) makes it consistent across compilers, OSes and CPU architectures. Broad-phase queries are not deterministic.
- **Mesh collisions.** Mesh-vs-mesh and mesh-vs-heightfield are unsupported for dynamic meshes, and dynamic meshes are "fairly expensive". Meshes have no inside, so objects can get stuck inside them; use `LinearCast` motion quality for fast bodies.

### Sources
- https://github.com/jrouwe/JoltPhysics/blob/master/Docs/Architecture.md (primary)
- https://github.com/jrouwe/JoltPhysics/discussions/1067 (runtime terrain, maintainer answer)
- https://github.com/jrouwe/JoltPhysics/blob/master/Samples/Tests/Character/CharacterPlanetTest.cpp, https://github.com/jrouwe/JoltPhysics/commit/83a431bf7e4fa3de523f556f4445933ddfd09489
- https://github.com/jrouwe/JoltPhysics/blob/master/Docs/ReleaseNotes.md (MeshShape creation speedups, double precision)
- https://github.com/jrouwe/JoltPhysics/discussions/523 (heightfield streaming), https://github.com/jrouwe/JoltPhysics/discussions/446 (voxel world integration)

### Implications for Kosmos
- **Terrain collision:**
  - One **static MeshShape per terrain chunk** (e.g. 16–32 m, well under the 2,000 m static limit), built from the LOD0 render mesh, or a slightly decimated copy, on a worker thread.
  - Swap it in with `SetShape`, or by remove/add batching, then call `ActivateBodiesInAABox(chunkBounds)`.
  - Only build collision within ~32–64 m of players and active dynamic bodies (Astroneer).
  - HeightFieldShape is unsuitable: it can't do caves or overhangs, and a sphere needs per-face rotation.
- **Build grids:**
  - Run greedy box decomposition and put the result in a `StaticCompoundShape` of `BoxShape`s per grid region, or a `MutableCompoundShape` while actively building.
  - Dynamic ships are compound bodies with mass computed from their cells.
  - Chiseled micro-cells contribute their greedy boxes, with tiny features skipped below a threshold (e.g. under 5 cm).
- **Planet gravity:** set global gravity to 0. Apply per-body gravity toward the current SOI body in a `PhysicsStepListener`. Characters use the CharacterPlanetTest pattern (`SetUp` every frame).
- **Build flags:** `JPH_DOUBLE_PRECISION` from day one, one `PhysicsSystem` per planet frame plus space bubbles, and `CROSS_PLATFORM_DETERMINISTIC` only if lockstep or replays are needed. Server-authoritative networking doesn't need it.

---

## 15. Summary: decisions this research supports

Ranked by how foundational each decision is (change cost if done late) and how strongly the evidence supports it:

1. **Hierarchical coordinates + Jolt double precision.**
   - Coordinates: int64 galaxy sector → double star-system frame (Kepler rails) → double co-rotating planet frame → float camera/physics locals.
   - Physics: `JPH_DOUBLE_PRECISION`, one `PhysicsSystem` per loaded planet, separate space bubbles. *(Jolt docs, KSP Krakensbane, Star Citizen 64-bit)*
2. **No hard-coded "up" anywhere.** Gravity and up are per-object inputs (character, camera, vehicles, AI, particles, tools). *(Astroneer's regret; Jolt CharacterPlanetTest)*
3. **Persistence = seed + versioned generators + edit deltas.**
   - Never save generated data.
   - Per-purpose RNG streams and generator versions keep old saves valid.
   - Deltas are also the network replication unit: send brush operations, not voxels. *(Notch, Astroneer, NMS)*
4. **Terrain as a quantised SDF on a cube-sphere.**
   - 16-bit density plus a material index (optionally 2 materials + blend), 1 m voxels at LOD0.
   - Data lives in a surface shell, with a 2D elevation offset for large relief.
   - 32³ chunks with an apron; uniform chunks collapse to one value. *(NMS, Zylann, TUG, Rising World)*
5. **Smooth mesher: dual (surface nets → optional QEF/DC on "hard" materials).**
   - Octree/clipbox LOD per cube face with 6+ levels, multi-viewer aware (needed for split-screen).
   - Seams via overlap first, then stitching. Transvoxel is the fallback if seams cost too much.
   - Meshing runs as background jobs, with compute shaders later. *(NMS, TUG, 0fps, Gildea, Lengyel, Zylann)*
6. **Building is a separate, exact system.**
   - Grid entities with their own transform: 0.25 m cells, plus a 2.5 m "large" option.
   - **Chiseling to 10³ micro-voxels = 2.5 cm** stored as sparse 125-byte bitmask cells, with an SVO/DAG for instancing.
   - Rising-World-style parametric "free-size elements" come later.
   - Greedy-meshed rendering and box-compound collision. *(SE/ME, Vintage Story, Rising World, Notch's SVO)*
7. **Tools are SDF brushes.**
   - Multitool: dig / add (costs soil) / flatten (hit-normal or gravity plane) / smooth / paint, with size and intensity mods.
   - Pickaxe: a discrete hit-volume brush with hardness tiers and crack feedback.
   - Brush shapes: sphere and block. *(Astroneer, Lords of Uberdark, Rising World)*
8. **Physics integration.**
   - Async per-chunk static MeshShapes, only near players and dynamic bodies, with `ActivateBodiesInAABox` after edits.
   - CharacterVirtual with a per-frame `SetUp`.
   - Gravity applied per body from the SOI body. *(Jolt maintainer guidance)*
9. **Water.** Implicit infinite sea level and lakes; a local CA or virtual-pipe simulation in player bubbles with infinite sources; deltas-only persistence; FLIP/SPH for VFX only. *(Notch's water decision, NMS, Teardown, Mei et al.)*
10. **Orbits.** Kepler rails + patched conics for planets and coasting craft; numerical integration only for thrusting or nearby ships; time warp only when all craft are on rails and the server agrees; **scaled planet radii** (≈1–20 km editable worlds, larger showpieces) with real inverse-square gravity. *(KSP, contrast with SE's r^-7)*
11. **Galaxy.** SpaceEngine-style luminosity-layered octree; integer-hash seeds per node; MK spectral frequencies; deterministic `{galaxy, level, node, index}` IDs; per-stage debug descriptors. *(SpaceEngine, NMS, Elite)*
12. **Procedural life.** Archetype skeletons + part libraries + procedural gait with IK on Jolt raycasts; flora by space colonization / L-systems baked at planet load; simulate only near players. *(NMS, Spore, Rain World, Runions et al.)*
13. **Editor.**
    - In-process ImGui editor with Play-snapshot.
    - **A single undoable command bus shared by the human UI and an embedded localhost MCP server**: scene query, property set, voxel brush, generator tweak, screenshot, logs, sim control.
    - cr.h-style hot reload for gameplay code and file-watch reload for data and shaders.
    - Tracy for profiling. *(Godot, Handmade Hero, cr.h, Unity/Godot/Blender MCP, WizardGenie)*
14. **Clarify the owner's references.** JordGlob is real (Notch, Dec 2026), but "smooth, no cubes" is **unverified**; his tech is an SVO voxel engine. Lords of Uberdark's "small voxels and ship grids" are **unverified** (airships were only planned). Use Astroneer, NMS and Dual Universe as the confirmed smooth-planet references.
