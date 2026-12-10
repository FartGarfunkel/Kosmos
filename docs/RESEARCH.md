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

**[Part 2: what a full engine needs](#part-2-what-a-full-engine-needs-researched-2026-12-09)**

16. [Feature matrix: what a full engine has](#16-feature-matrix-what-a-full-engine-has)
17. [Permissive C/C++ libraries per subsystem](#17-permissive-cc-libraries-per-subsystem)
18. [Rendering on OpenGL 4.6 and when to move to Vulkan](#18-rendering-on-opengl-46-and-when-to-move-to-vulkan)
19. [Driving games and car physics](#19-driving-games-and-car-physics)
20. [2D in a 3D engine (Starbound-style)](#20-2d-in-a-3d-engine-starbound-style)
21. [Voxel FPS: Ace of Spades and BattleSpades](#21-voxel-fps-ace-of-spades-and-battlespades)
22. [MMO architecture (RuneScape/WoW-style)](#22-mmo-architecture-runescapewow-style)
23. [RPG and D&D systems](#23-rpg-and-dd-systems)
24. [Large open worlds: streaming, placement, saves](#24-large-open-worlds-streaming-placement-saves)
25. [AI-agent-friendly editors and the Kosmos live API](#25-ai-agent-friendly-editors-and-the-kosmos-live-api)
26. [Engine performance architecture](#26-engine-performance-architecture)
27. [Engine build plan (from Part 2)](#27-engine-build-plan-from-part-2)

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

---

# Part 2: what a full engine needs (researched 2026-12-09)

*Part 2 asks what Kosmos needs to become a general engine for the owner's game list: a voxel space sandbox (Part 1), endless-road driving games, a voxel shooter ("BattleSpades"), a D&D-style RPG and a RuneScape/WoW-style online world. Library and engine versions are the latest releases on 2026-12-09 (GitHub release tags unless noted otherwise). The conventions of Part 1 still apply: **(unverified)** marks anything without a primary or near-primary source, and **(community)** marks fan wikis.*

---

## 16. Feature matrix: what a full engine has

### Facts
**Versions compared:**
- Godot 4.7.2 (4.8 reached RC1 on 27 Nov 2026).
- Unity 6.3 LTS (6000.3; later 6.x tech-stream releases exist).
- Unreal Engine 5.7 (Nov 2025) and 5.8 (2026, the first-party MCP plugin).
- Bevy 0.20.1 (0.20 shipped 8 Oct 2026), Flax 1.13, O3DE 2610.0, Stride 4.4.3, Defold 1.14.1.

**Notable recent changes:**
- **Godot.**
  - 4.6 made **Jolt the default 3D physics engine** for new projects and brought back IK.
  - 4.7 added AreaLight3D, HDR output and a VirtualJoystick, plus the Vulkan plumbing for ray tracing (not yet a user feature).
- **Unity 6.3.** URP and HDRP now share one Render Graph compiler. Shader Graph can make terrain shaders. xAtlas lightmap packing, and the OpenCL GPU lightmapper is the default. New 2D physics APIs. 3D can be rendered "as 2D" with 2D lights.
- **Unreal 5.7.**
  - **PCG** is production-ready; Nanite Foliage is experimental. It uses "Nanite Voxels" for distant canopies with no authored LODs.
  - MegaLights went to Beta. Custom HLODs. In-editor AI assistant.
  - 5.8 embeds an **MCP server** (§25).
- **Bevy 0.20.** Solari real-time path tracer plus DLSS, BSN scene syntax, mesh shaders, WESL shaders. Still **no editor**: a remote inspector is "next".

Legend: ✓ built in · P official package or plugin · C community add-on only · – none · † unverified.

| Subsystem | Godot 4.7 | Unity 6.3 | Unreal 5.7/5.8 | Bevy 0.20 | Flax 1.13 | O3DE 26.10 | Stride 4.4 | Defold 1.14 |
|---|---|---|---|---|---|---|---|---|
| Import pipeline + cache | ✓ glTF, FBX (ufbx), .blend | ✓ AssetDatabase, postprocessors | ✓ Interchange (FBX, glTF, USD), cook | ✓ asset server/processor | ✓ async streaming | ✓ Asset Processor | ✓ | ✓ glTF |
| Scenes + prefabs | ✓ scenes are prefabs, inheritance | ✓ nested prefabs + variants | ✓ Blueprints, Level Instances | ✓ BSN (new) | ✓ nested prefabs | ✓ prefabs | ✓ prefabs | ✓ collections |
| Skeletal anim, blend trees, state machines | ✓ AnimationTree | ✓ Mecanim | ✓ AnimBP, motion matching | ✓ anim graph (no SM editor†) | ✓ Anim Graph | ✓ EMotionFX | ✓ (code-driven†) | basic† |
| IK + retargeting | ✓ IK (4.6), BoneMap retarget | ✓ Humanoid, Animation Rigging P | ✓ IK Rig, Retargeter, Control Rig | C | ✓ | ✓† | partial† | – |
| Particles / VFX | ✓ GPU + CPU | ✓ VFX Graph + Shuriken | ✓ Niagara | C (hanabi) | ✓ particle graphs | P† | ✓ | ✓ |
| Game UI | ✓ Control nodes | ✓ UI Toolkit, uGUI | ✓ UMG, CommonUI | ✓ bevy_ui, Feathers | ✓ | ✓ LyShine | ✓ | ✓ GUI editor |
| Audio | ✓ buses, effects | ✓ mixer | ✓ MetaSounds | basic | ✓ | P (Wwise, miniaudio gems) | ✓ | ✓ |
| 3D physics, vehicles, ragdoll, cloth | ✓ Jolt, VehicleBody3D, PhysicalBone3D, SoftBody3D | ✓ PhysX, WheelCollider, Cloth | ✓ Chaos (vehicles, destruction, cloth) | C (Avian, Rapier) | ✓ PhysX, cloth | ✓ PhysX 5 gem | ✓ Bepu† | ✓ Bullet (basic) |
| 2D physics | ✓ | ✓ Box2D-based | – | C | – | – | – | ✓ Box2D |
| Navmesh + AI | ✓ NavigationServer (Recast), avoidance; BT C | P AI Navigation, Behavior | ✓ Recast navmesh, BT, StateTree, EQS, Mass | C | ✓ navmesh, behaviour trees | P Recast gem | ✓ navmesh | – |
| Terrain | C (Terrain3D) | ✓ | ✓ Landscape | C | ✓ | P Terrain gem | C | – |
| Foliage / procedural placement | MultiMesh (manual) | ✓ trees/details | ✓ Foliage + PCG | – | ✓ foliage | ✓ Vegetation gems | – | – |
| Water | – | ✓ HDRP Water | ✓ Water plugin | C | –† | ✓†  | – | – |
| Sky, clouds, fog | ✓ physical sky, volumetric fog | ✓ HDRP clouds, fog | ✓ Sky Atmosphere, Volumetric Clouds | ✓ atmosphere, fog | ✓ fog, sky | ✓† | skybox | – |
| GI | ✓ SDFGI, VoxelGI, lightmaps | ✓ APV, lightmapper | ✓ Lumen, MegaLights, VSM | ✓ Solari (HW RT) | ✓ DDGI (software RT), GPU lightmaps | ✓† | ✓ light probes | – |
| Post, AA, upscaling | ✓ TAA, FSR 2.2, SSR/SSAO/SSIL | ✓ | ✓ TSR + vendor plugins | ✓ TAA, DLSS | ✓ | ✓ | ✓ | custom |
| Localization | ✓ CSV/PO | P Localization | ✓ Localization Dashboard | C | ✓ | † | – | – |
| Input actions | ✓ InputMap | P Input System | ✓ Enhanced Input | basic (C) | ✓ | ✓ | ✓ | ✓ |
| Save system | partial (Resources) | – | ✓ SaveGame | C | partial† | – | – | – |
| Scripting | GDScript, C#, GDExtension (visual removed in 4.0) | C#, Visual Scripting P | C++, Blueprints, Python (editor) | Rust only | C#, C++, Visual Scripting | C++, Lua, Script Canvas | C# | Lua + native ext. |
| Networking | ✓ high-level (ENet, WebRTC) | P Netcode for GO/Entities | ✓ replication, Iris, dedicated servers | C (lightyear) | ✓ replication | ✓ Multiplayer gem | – | sockets + C |
| Profiling | ✓ | ✓ Profiler, Frame Debugger | ✓ Unreal Insights | tracing/Tracy | ✓ | ✓ | ✓ | ✓ web profiler |
| 64-bit large worlds | ✓ double build | manual† | ✓ LWC | –† | ✓ | –† | – | – |
| World streaming / HLOD | manual | additive scenes† | ✓ World Partition, HLOD, Data Layers | – | ✓ level streaming | –† | – | collection proxies |
| AI-agent bridge (MCP) | C (many) | P Unity AI MCP (beta May 2026) | P Unreal MCP (5.8, exp.) | – (remote inspector planned) | – | – | – | – |
| Licence | MIT | proprietary | 5% royalty over $1M | MIT/Apache | 4% over $250k/quarter | Apache-2.0/MIT | MIT | Defold License† |

### Sources
- https://godotengine.org/releases/4.6/, https://godotengine.org/releases/4.7/, https://docs.godotengine.org/en/4.7/about/list_of_features.html, https://docs.godotengine.org/en/4.6/tutorials/physics/using_jolt_physics.html
- https://unity.com/releases/unity-6/support, https://docs.unity3d.com/6000.3/Documentation/Manual/WhatsNewUnity63.html, https://www.cgchannel.com/2025/12/unity-6-3-lts-is-out-see-5-key-features-for-cg-artists/
- https://www.unrealengine.com/news/unreal-engine-5-7-is-now-available, https://forums.unrealengine.com/t/unreal-engine-5-7-released/2673913, https://tomlooman.com/unreal-engine-5-7-performance-highlights/
- https://bevy.org/news/bevy-0-20/
- https://flaxengine.com/features/, https://flaxengine.com/licensing/
- https://github.com/o3de/o3de, https://github.com/stride3d/stride, https://defold.com/product/
- Release tags: github.com/{godotengine/godot, bevyengine/bevy, FlaxEngine/FlaxEngine, o3de/o3de, stride3d/stride, defold/defold}/releases

### Implications for Kosmos
**Kosmos already has** (see ARCHITECTURE.md):
- The in-process ImGui editor with reflection, undo and the live API.
- Hot reload of game C++, shaders and data.
- Jolt (double precision, planet characters), smooth voxel terrain with LOD and edits, building grids.
- Kepler orbits, analytic atmosphere and ocean, split-screen.
- miniaudio, and ENet to port from DokuQuest.

Everything below is missing. It is ranked by how many of the target games need it and by how much it costs to add late.

**Must (every target game needs these; build first):**
1. **Job system + profiler + allocators.** One worker pool shared by meshing, Jolt and Box2D; Tracy zones everywhere (§26).
2. **Asset pipeline.** GUID asset database, importers (glTF/FBX/PNG), a cooked GPU-format cache (KTX2/BCn), dependency tracking and hot reload (§17).
3. **Prefabs.** Nested prefabs with per-field overrides, plus versioned scene serialization. Every game, the RPG and the MMO most of all, is built out of prefabs.
4. **Renderer v2.** Clustered forward+, GPU-driven instancing, cascaded shadows, a PBR material system, TAA, GPU particles, decals (§18).
5. **Skeletal animation.** Skinning, blend trees, state machines, foot and look IK, retargeting. Humanoids, creatures and the MMO all need it.
6. **Game UI separate from the editor.** HUD, menus, inventory, dialogue boxes, nameplates; plus fonts and localization.
7. **Input actions with rebinding.** Port DokuQuest's input (REUSE.md) on top of action maps.
8. **Networking framework.** A replication layer (server authority, snapshots, prediction, interest management) on a transport. Co-op driving, BattleSpades and the MMO all depend on it (§21, §22).
9. **Save system.** Versioned, chunked, compressed; seed + deltas for generated worlds (Part 1 §15).
10. **Navigation + AI.** Recast/Detour navmesh with crowds, plus a behaviour tree or utility AI layer.
11. **Scripting for content and mods.** A sandboxed language (Luau) next to hot-reloaded C++.
12. **Audio upgrade.** Buses, a mixer, 3D spatialisation, streaming music; port the DokuQuest synth.

**Should (needed by two or more genre packs):**
13. **Heightfield terrain** with clipmap LOD for flat worlds (driving, RPG, MMO), next to the voxel planets.
14. **Procedural placement** (a PCG-style rule graph), foliage, grass, rocks, props.
15. **Weather and sky:** volumetric clouds and fog, snow and rain, day/night (driving, survival).
16. **Vehicles:** Jolt wheeled, tracked and motorcycle controllers, a part/damage system, trailers (§19).
17. **Ragdolls and cloth** (Jolt ragdoll and soft bodies).
18. **World streaming** cells with HLOD, for flat worlds and the MMO (§24).
19. **Dialogue and quest systems,** plus a data-table rules engine (§23).
20. **2D mode:** sprites, tilemaps, 2D lights, Box2D (§20).
21. **Dynamic GI** (probe-based, traced against the terrain SDF) and better water (FFT ocean, rivers).
22. **Node-graph editor widgets.** One graph UI shared by animation, PCG, dialogue and materials.
23. **Dedicated/headless server builds and packaging/export.**

**Later:**
24. Vulkan backend: hardware ray tracing, mesh shaders, async compute.
25. Virtual shadow maps and virtual texturing.
26. Visual scripting.
27. Cinematics sequencer and motion matching.
28. XR, consoles and a web build.

---

## 17. Permissive C/C++ libraries per subsystem

### Facts
All the libraries below are MIT, BSD, zlib, Apache-2.0 or public domain unless noted. The versions are the latest release tags on 2026-12-09.

| Subsystem | Library | Version | Licence | Integration | Notes |
|---|---|---|---|---|---|
| glTF | **fastgltf** | v1.0.2 | MIT | C++20 library (C++17 users stay on 0.9.x); SIMD parsing (simdjson) | Full glTF 2.0 + many extensions; can write accessors straight into mapped GPU buffers |
| glTF | cgltf | v1.15 | MIT | single-file C99 | Loader **and writer**; used by bgfx, Filament, raylib, gltfpack |
| FBX | **ufbx** | rolling | MIT or public domain | single .c/.h | Far smaller than assimp |
| Many formats | assimp | v6.0.6 | BSD-3 | large library | Use only for odd formats |
| Images | stb_image | rolling | public domain / MIT | single header | PNG/JPG/TGA/HDR |
| GPU texture container | KTX-Software (libktx) | v4.4.2 | Apache-2.0 | library + CLI | KTX2 with zstd supercompression |
| Universal textures | Basis Universal | v2.50 | Apache-2.0 | encoder + small transcoder | ETC1S, UASTC LDR/HDR, XUASTC; transcodes to BCn/ASTC/ETC; KTX2, .basis, .dds |
| BC7 encoder | bc7enc_rdo | rolling | MIT / public domain (bc7e.ispc is Apache-2.0) | sources + ISPC | High-quality BC7 with optional rate-distortion optimisation (RDO) for smaller compressed files |
| BCn toolkit | Compressonator | V4.6.0 | MIT† | SDK + CLI + GUI | BC1-7, BC6H HDR; heavy |
| Mesh processing | **meshoptimizer** | v1.3 | MIT | C/C++ | Cache/overdraw/fetch optimisation, simplifier, meshlets, vertex/index codecs, gltfpack, `clusterlod.h` (Nanite-style continuous LOD) |
| Tangents | MikkTSpace | 2011 | zlib-style | one .c | The tangent basis Blender/Substance/glTF assume |
| Skeletal animation | **ozz-animation** | 0.17.0 | MIT | C++17 runtime, offline tools | Sampling, blending, IK (two-bone, aim), glTF/FBX import tools |
| Anim compression | ACL | – | MIT | header-only | Used by the UE plugin |
| Navigation | **Recast/Detour** | v1.6.0 (May 2023; repo active 2026) | zlib | C++98 | Recast (build), Detour (query), DetourTileCache (streaming, obstacles), DetourCrowd (agents). Used by Unity, Unreal, Godot, O3DE |
| 2D physics | **Box2D** | v3.2.0 | MIT | C17 | Soft Step solver; multithreading + SIMD; continuous; **cross-platform determinism; snapshot/restore**; double precision for large worlds; character movers |
| 3D physics | Jolt | v5.7.0 | MIT | C++17 | Already used |
| VFX authoring | Effekseer | 1808 tag | MIT | runtime + editor app | Optional; otherwise use Kosmos's own GPU particles |
| Audio core | **miniaudio** | 0.11.26 | public domain or MIT-0 | single header | Already used |
| Spatial audio | **Steam Audio** ("phonon" C API) | 4.8.1 | Apache-2.0 | binary or source | HRTF, occlusion, reflections, pathing; Unity/UE/FMOD/Wwise integrations |
| Audio alt. | SoLoud | 2020-02-07 | zlib | sources | Stale (no release since 2020) |
| Transport | **ENet** | 1.3.18 | MIT | small C | Reliable/unreliable channels; no encryption. Ace of Spades used it |
| Transport | GameNetworkingSockets | v1.6.1 | BSD-3 | C++ (crypto + protobuf deps) | Encrypted; ack-vector reliability (DCCP/QUIC-style); messages larger than the MTU (fragmented); optional P2P/ICE (unverified for build flags) |
| Transport + auth | netcode / reliable / **yojimbo** | 1.5.0 / 1.4.6 / 1.16.1 | BSD-3 | C/C++ | Secure connect tokens, encrypted UDP, bitpacker. yojimbo assumes "100 players or less" and is single-threaded |
| Scripting | **Luau** | 0.749 | MIT | C++ | Gradually typed, sandboxed, fast Lua 5.1 derivative; Roblox, Alan Wake 2, Warframe, Farming Simulator 2025 |
| Scripting | Lua | 5.5 (released 22 Dec 2025) | MIT | C | 5.5 adds global declarations, compact arrays, incremental major GC |
| Scripting | LuaJIT | rolling (v2.1) | MIT | C | Lua 5.1 semantics; JIT not allowed on some platforms |
| Bindings | sol2 | v3.3.0 (2022) | MIT | header-only | Works, but no release in 4 years |
| Scripting | QuickJS-ng | v0.18.0 | MIT | C | Modern ECMAScript; DokuQuest mods used QuickJS (REUSE.md) |
| Scripting | AngelScript | 2.39.0 (2026-11-09) | zlib | C++ | Static, C++-like typing |
| Scripting | Wren | 0.4.0 (2021) | MIT | C | Dormant |
| Game UI | **RmlUi** | 6.3 | MIT | C++ | HTML/CSS-like documents, data bindings, animations, your own renderer; Lua plugin |
| Game UI | Nuklear | v4.13.4 | MIT / public domain | single header C | Immediate mode |
| Layout | Clay | v0.14 | zlib | single header C | Layout only, renderer-agnostic |
| Editor/debug UI | Dear ImGui | v1.93.1 | MIT | C++ | Already used; not for player-facing UI |
| Node graphs | imgui-node-editor | v0.9.4 | MIT | C++ | For animation, PCG and dialogue graphs |
| Profiler | **Tracy** | v0.15.0 | BSD-3 | client lib + viewer | CPU, GPU (OpenGL, Vulkan, ...), memory, locks, context switches, frame screenshots, Lua |
| Compression | **zstd** | v1.6.0 | BSD or GPLv2 (dual) | C | Saves, packs, network snapshots, KTX2 |
| Compression | **lz4** | v1.11.1 | BSD-2 (lib) | C | Hot paths (chunk cache) |
| ECS | **flecs** | v4.2.0 | MIT | C99 core + C++17 API | Archetype/SoA; relationships; hierarchies and prefabs; systems; works across DLLs; REST API + web explorer |
| ECS | EnTT | v4.0.0 | MIT | header-only C++ | Sparse sets; used in Minecraft (Bedrock) |
| Jobs | **enkiTS** | v1.12 | zlib | C/C++11 | Task sets, pinned tasks, priorities |
| Jobs | Taskflow | v4.1.0 | MIT | header-only C++ | Task graphs |
| Allocator | mimalloc | v3.7.2 | MIT | C | Drop-in malloc |
| Fonts | FreeType | 2.15.0† | FTL (BSD-style) or GPLv2 | C | Rasterising and hinting |
| Text shaping | HarfBuzz | 15.2.0 | MIT ("Old MIT") | C++ | Needed for Arabic, Indic and similar scripts |
| SDF fonts | msdfgen / msdf-atlas-gen | v1.13.1 / v1.4 | MIT | C++ | Crisp HUD text at any scale |
| Video | **pl_mpeg** | rolling | MIT | single header | MPEG-1 video + MP2 audio; simple cutscenes, in-world screens |
| Dialogue | **ink** + inkcpp | v1.2.1 / v0.1.12 | MIT / MIT | compiler C#; C++ runtime | Narrative scripting |
| Dialogue | Yarn Spinner | v3.3.0 | MIT (core) | C# compiler; Unity/Godot/Unreal runtimes | Its GDScript port uses the "Yarn Spinner Public License" |
| Behaviour trees | BehaviorTree.CPP | 4.11.0 | MIT | C++17, XML trees | Heavy; the Groot2 editor is separate |
| Proc gen | WaveFunctionCollapse | v1.00 | MIT | C# reference | Algorithm reference |
| Platform | SDL3 | 3.4.22 | zlib | C | Successor to SDL2 (Kosmos uses SDL2) |
| Localization | ICU4C | – | Unicode licence (permissive) | large C/C++ | Plurals, collation, bidi; big |

### Sources
- READMEs and licences: https://github.com/spnda/fastgltf, https://github.com/jkuhlmann/cgltf, https://github.com/ufbx/ufbx, https://github.com/KhronosGroup/KTX-Software, https://github.com/BinomialLLC/basis_universal, https://github.com/richgel999/bc7enc_rdo, https://github.com/GPUOpen-Tools/compressonator, https://github.com/zeux/meshoptimizer, https://github.com/mmikk/MikkTSpace, https://github.com/guillaumeblanc/ozz-animation, https://github.com/nfrechette/acl
- https://github.com/recastnavigation/recastnavigation, https://github.com/erincatto/box2d, https://github.com/jrouwe/JoltPhysics, https://github.com/effekseer/Effekseer
- https://github.com/mackron/miniaudio, https://github.com/ValveSoftware/steam-audio, https://github.com/jarikomppa/soloud
- https://github.com/lsalzman/enet, https://github.com/ValveSoftware/GameNetworkingSockets, https://github.com/mas-bandwidth/yojimbo, https://github.com/mas-bandwidth/netcode, https://github.com/mas-bandwidth/reliable
- https://github.com/luau-lang/luau, https://www.lua.org/versions.html, https://luajit.org/, https://github.com/ThePhD/sol2, https://github.com/quickjs-ng/quickjs, https://www.angelcode.com/angelscript/, https://github.com/wren-lang/wren
- https://github.com/mikke89/RmlUi, https://github.com/Immediate-Mode-UI/Nuklear, https://github.com/nicbarker/clay, https://github.com/ocornut/imgui, https://github.com/thedmd/imgui-node-editor
- https://github.com/wolfpld/tracy, https://github.com/meta/zstd (formerly facebook/zstd), https://github.com/lz4/lz4, https://github.com/SanderMertens/flecs, https://github.com/skypjack/entt, https://github.com/dougbinks/enkiTS, https://github.com/taskflow/taskflow, https://github.com/microsoft/mimalloc
- https://freetype.org/, https://github.com/harfbuzz/harfbuzz, https://github.com/Chlumsky/msdf-atlas-gen, https://github.com/phoboslab/pl_mpeg, https://github.com/inkle/ink, https://github.com/JBenda/inkcpp, https://github.com/YarnSpinnerTool/YarnSpinner, https://github.com/BehaviorTree/BehaviorTree.CPP, https://github.com/mxgmn/WaveFunctionCollapse, https://github.com/libsdl-org/SDL

### Implications for Kosmos
**Recommended picks:**
- **glTF:** fastgltf (Kosmos is already C++20), plus cgltf only for *writing* glTF (exporting edited meshes).
- **FBX:** ufbx. Avoid assimp in the runtime.
- **Textures:**
  - Desktop GL needs no transcoding. Cook BC7 (colour), BC5 (normals), BC4 (masks) and BC6H (HDR) with bc7enc_rdo/Compressonator into KTX2 with zstd supercompression.
  - Keep Basis/UASTC in reserve for a web or mobile target.
- **Meshes:** run meshoptimizer on every import (cache order, simplified LOD chain, meshlets for later GPU culling), and generate MikkTSpace tangents when the file has none.
- **Animation:** ozz-animation for sampling, blending and IK, with ACL as an optional codec. Write the blend trees and state machines yourself; ozz gives building blocks, not graphs.
- **Navigation:** Recast/Detour, including TileCache (streaming, dynamic obstacles) and DetourCrowd.
  - Recast assumes Y-up, so each planet region needs navmesh tiles built in a local tangent frame, linked by off-mesh connections. This is our inference, not a documented pattern **(unverified)**.
- **2D physics:** Box2D v3. Its `b2WorldDef` lets you plug in your own task system (`enqueueTask`/`finishTask`), so it shares the Kosmos worker pool.
- **Audio:** keep miniaudio and add Steam Audio for HRTF and occlusion. Skip SoLoud and OpenAL Soft (LGPL).
- **Networking:**
  - Keep ENet behind a `Transport` interface for LAN, co-op and BattleSpades.
  - For public servers and the MMO login flow, add netcode's connect tokens: they authenticate players and encrypt packets without a TLS stack.
  - GameNetworkingSockets only if Steam relay or P2P matters.
- **Scripting:** Luau for mods, quests, AI behaviours and MMO content: sandboxed, typed and fast. C++ hot reload stays for engine-level gameplay. QuickJS-ng only if DokuQuest's JS mods must be kept.
- **UI:** RmlUi for player UI (menus, HUD, inventory, dialogue), rendered with Kosmos's GL backend, with msdf-atlas-gen fonts. Add FreeType + HarfBuzz when non-Latin languages arrive. ImGui stays the editor.
- **Core services:**
  - Tracy (with GPU zones) and zstd/lz4 everywhere.
  - enkiTS as the scheduler, with Jolt's `JobSystemWithBarrier` implemented on top of it.
  - mimalloc.
- **ECS:** flecs if Kosmos adds an ECS for mass entities. Its REST explorer fits the AI-agent workflow (§25, §26).
- **Narrative:** ink via inkcpp for dialogue (§23). Video: pl_mpeg.
- **Platform:** move from SDL2 to SDL3 when convenient. SDL2 is in maintenance mode, and SDL3 is the line receiving features (pen, better gamepads, GPU API) **(unverified for SDL2's exact maintenance status)**.

---

## 18. Rendering on OpenGL 4.6 and when to move to Vulkan

### Facts
- **What GL 4.6 core gives a GPU-driven renderer:**
  - `glMultiDrawElementsIndirectCount` (ARB_indirect_parameters), so the GPU writes its own draw count.
  - `gl_DrawID`/`gl_BaseInstance` (ARB_shader_draw_parameters).
  - SPIR-V shaders (ARB_gl_spirv), SSBOs, compute, anisotropic filtering.
  - Mesa implements GL 4.6 on radeonsi, iris (Intel), zink, llvmpipe and others.
- **Extensions that are not universal** (Mesa `features.txt`, 2026):
  - `ARB_bindless_texture`: nvc0, radeonsi and zink only, **not iris** (Intel).
  - `ARB_sparse_texture`: radeonsi gfx9+ and zink.
  - `KHR_shader_subgroup`: radeonsi, zink, asahi and iris gen9+.
  - NVIDIA's proprietary driver has bindless and sparse.
- **Mesh shaders in GL:**
  - NVIDIA has `GL_NV_mesh_shader`.
  - Khronos published the cross-vendor **`GL_EXT_mesh_shader`** in 2025, led by AMD; Phoronix calls it the largest GL extension of the decade.
  - Mesa enabled it on zink in 25.3 (Nov 2025), and on radeonsi (RDNA2+) for Mesa 26.0.
  - NVIDIA's support for the EXT version is not confirmed **(unverified)**.
- **There is no ray-tracing extension for OpenGL** in the Khronos registry. Hardware RT needs Vulkan, DX12 or Metal.
- **Light culling.**
  - Clustered shading (Olsson, Billeter, Assarsson, HPG 2012) bins lights into view-frustum froxels, which works for both forward and deferred.
  - id Tech 6 (DOOM 2016) used clustered *forward*. Godot's "Forward+" and Bevy are also clustered forward.
  - Forward handles MSAA, transparency and many material models. Deferred is cheaper with huge light counts but needs a fat G-buffer.
- **GPU-driven pipelines** (Haar & Aaltonen, SIGGRAPH 2015, *Assassin's Creed Unity*): mesh clusters, then compute culling (frustum, Hi-Z occlusion, backface), then indirect draws.
  - meshoptimizer builds meshlets. Its `clusterlod.h` builds a Nanite-style cluster DAG for continuous LOD.
  - UE 5.7's Nanite Foliage uses voxels for distant foliage mass.
- **Shadows.**
  - Cascaded shadow maps (CSM) are the standard.
  - UE5 **virtual shadow maps** are 16k×16k virtual, split into 128×128 pages allocated on demand, with clipmaps for directional lights. They need page tables and sparse residency, which in GL means ARB_sparse_texture or a manual page atlas.
- **GI options:**
  - Baked lightmaps and probes: not suited to editable procedural worlds.
  - **DDGI** (Majercik et al., JCGT 2019): irradiance probes updated by ray tracing. Flax ships DDGI with *software* ray tracing against a global SDF; Godot ships SDFGI and VoxelGI.
  - Voxel cone tracing (Crassin 2011): leaky and costly.
  - Screen-space GI.
  - **Radiance cascades** (Sannikov, Grinding Gear Games): constant cost, noiseless in 2D.
    - Holographic RC: 1.85 ms at 512² on an RTX 3080 Laptop.
    - Path of Exile 2's screen-space version: about 3 ms on a GTX 1050.
    - 3D world-space RC is still research.
- **Anti-aliasing and upscaling.**
  - TAA (Karis, SIGGRAPH 2014) is the baseline.
  - AMD FidelityFX is MIT (SDK v2.4.0).
    - FSR 1 is two plain shaders (EASU + RCAS), trivial to port.
    - FSR 2's official backends are DX12/Vulkan, but a community OpenGL port exists (J. D. Montoya, 2023).
    - FSR 3/4 frame generation and the ML upscaler target DX12/Vulkan and recent AMD hardware **(unverified for GL)**.
  - DLSS has no supported OpenGL path **(unverified)**.
- **Atmosphere effects.**
  - Volumetric clouds: Schneider & Vos, "Real-time Volumetric Cloudscapes of Horizon Zero Dawn" (SIGGRAPH 2015, later "Nubis").
  - Volumetric fog: froxel grids (Wronski, SIGGRAPH 2014).
- **Water.**
  - FFT ocean: Tessendorf 2001; a Phillips/JONSWAP spectrum, with whitecaps from the Jacobian.
  - Gerstner waves: GPU Gems 1, ch. 1. Cheaper, analytic and easy to collide against.
- **Grass and foliage.**
  - Ghost of Tsushima (GDC 2021) generates every blade procedurally in compute shaders per tile, culls it, and draws it with two LODs (reportedly 15 and 7 vertices per blade, **(unverified)**).
  - Octahedral impostors (Ryan Brucks) replace distant trees with one quad.
- **Flat terrain LOD.**
  - Geometry clipmaps (Losasso & Hoppe 2004; GPU Gems 2 ch. 2).
  - CDLOD quadtree (Strugar 2009).
  - Both stream a heightmap and morph between LODs to avoid popping.

### Sources
- https://registry.khronos.org/OpenGL/index_gl.php, https://gitlab.freedesktop.org/mesa/mesa/-/raw/main/docs/features.txt, https://mesamatrix.net/
- https://www.phoronix.com/news/OpenGL-Mesh-Shader-Added, https://www.phoronix.com/news/RadeonSI-Mesh-Shaders-Mesa-26.0, https://docs.mesa3d.org/relnotes/25.3.0.html
- Olsson et al. 2012 "Clustered Deferred and Forward Shading" (HPG); Sousa & Geffroy, "The Devil is in the Details: idTech 666" (SIGGRAPH 2016)
- Haar & Aaltonen, "GPU-Driven Rendering Pipelines" (SIGGRAPH 2015); https://github.com/zeux/meshoptimizer (clusterlod.h)
- https://dev.epicgames.com/documentation/unreal-engine/virtual-shadow-maps-in-unreal-engine
- Majercik et al. 2019, JCGT 8(2); https://flaxengine.com/features/; https://github.com/Raikiri/RadianceCascadesPaper, https://arxiv.org/abs/2505.02041, https://radiance.wiki/
- https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, https://news.ycombinator.com/item?id=36317434 (FSR 2 OpenGL port)
- https://www.guerrilla-games.com/read/the-real-time-volumetric-cloudscapes-of-horizon-zero-dawn; Tessendorf 2001 "Simulating Ocean Water"
- https://archive.thedatadungeon.com/ghost_of_tsushima_2020/documents/gdc_2021/gdc_2021_procedural_grass_in_got.pdf
- Losasso & Hoppe 2004; Strugar 2009 "CDLOD"; https://www.unrealengine.com/news/unreal-engine-5-7-is-now-available (Nanite Foliage)

### Implications for Kosmos
- **Pipeline.** Clustered forward+ with a depth prepass that also writes a thin normal/roughness target (for SSAO, SSR and TAA velocity). Keep the existing post pass (atmosphere, ocean, stars) after opaque geometry. Forward suits voxel terrain's per-triangle material blending (ARCHITECTURE.md §5) and transparent water and glass.
- **GPU-driven from the start, the portable way.** Per-chunk and per-instance bounds go in SSBOs, a compute pass culls (frustum + Hi-Z) and writes draw commands, and `glMultiDrawElementsIndirectCount` draws them. This works on every GL 4.6 driver.
  - Make bindless textures optional, with a texture-array fallback, because Intel/Mesa lacks them.
  - Treat mesh shaders (`GL_EXT_mesh_shader`/NV) as an optional fast path.
- **Shadows.** 4 CSM cascades, the far ones updated every N frames. Use **SDF-traced shadows and AO for distant terrain**: Kosmos's terrain *is* an SDF, which is something Unreal and Unity build at great cost. Virtual shadow maps wait for Vulkan.
- **GI in two steps:**
  1. Sky light from the atmosphere model, SH probe grid, SSAO, and emissive materials.
  2. DDGI-style probes traced in software against the terrain SDF plus grid boxes (Flax's approach).
  - Radiance cascades for the 2D mode (§20).
- **Upscaling.** TAA first, FSR 1 next, then evaluate the FSR 2 GL port.
- **Volumetrics.** Port the DokuQuest clouds (REUSE.md) as a spherical shell with temporal reprojection, plus froxel fog.
- **Water.** Gerstner waves for gameplay and physics (buoyancy needs a cheap analytic height). Add an FFT detail layer on the sphere's tangent planes.
- **Foliage.** Compute-generated grass per terrain tile (Ghost of Tsushima style), instanced props through the same indirect path, and octahedral impostors baked at load.
- **Flat terrain** (driving, RPG, MMO): a CDLOD/clipmap heightfield renderer next to the voxel planets, behind a common `TerrainProvider` interface. The voxel system can still cut caves into a heightfield region.
- **Move to Vulkan when one of these becomes a requirement:**
  - Hardware ray tracing: no GL path exists.
  - Async compute, or multithreaded command recording.
  - DLSS, FSR 3+ or XeSS.
  - macOS (GL stops at 4.1), consoles, or reliable mesh shaders on NVIDIA.
  - To keep that cheap, put renderer calls behind a small RHI (command lists, handles, descriptor-ish bindings) now, and compile GLSL to SPIR-V so the same shaders feed both backends.

---

## 19. Driving games and car physics

### Facts
**Which "Arctic" game?**
- **Arctic Drive** is a real game: Pebbles Games and PlayTogether Studio, published by Bonus Stage Publishing, Steam Early Access on **25 Nov 2026**. This is almost certainly the one the owner means.
- Other candidates:
  - *Long Drive North* (Mindflair Games, EA 18 Nov 2025): an RV road trip, "endless route generation", 1–4 co-op.
  - *Pacific Drive* (Ironwood Studios, 2024): a run-based "Zone" with a garage hub, built in Unreal Engine 4 **(unverified)**.
- Arctic Drive's Steam system requirements are word-for-word identical to Drive Beyond Horizons'. A shared publisher pipeline or shared tech is possible but **(unverified)**.

**The Long Drive** (Genesz; Unity; Early Access since 25 Sep 2019):
- An "almost infinite random generated desert".
- A full tank lasts ~500 km; there are no invisible walls; mirrors can be adjusted or thrown away.
- The main **road runs west for exactly 5,000 km** with power poles on the right, then ends abruptly. The world is a **40,075 km square that loops** (Earth's circumference), seed-generated **(community)**.
- A beta generator adds intersections, roads in different directions, up to 6 lanes, and buildings inside or beside each other **(community)**.
- The wiki lists 14 engines with real specs, e.g. Plymouth Fury 5.7 L, 288 hp, 444 Nm; Trabant-class two-strokes.
- Car parts include wheels, mirrors, radio, radiator, tow hook, headlights and gauges.

**Drive Beyond Horizons** (Early Access 24 Mar 2025, 1–4 co-op):
- "Procedurally generated 3D open world sandbox driving game with heavy emphasis on vehicle customization".
- Collect parts, repair, paint; body kits and rims (the "Garage" update).
- "Attach your strangest roadside finds"; points of interest; enemies (zombies); events (UFO).

**Arctic Drive** (Steam page):
- "Your car is your shelter, your storage and your only way forward". 1–4 online co-op with voice chat.
- "Damage is fully simulated: the chassis bends, parts break off".
- **"Every item in the world is a real physical object"**: cargo weight raises fuel use, and a tight turn spills the load.
- Recycle scrap into materials and craft parts at workbenches. Trailers and RVs become mobile bases.
- Hunger, thirst and body temperature; blizzards, whiteouts and day/night.
- "Every run generates a new road"; scenario and sandbox modes. DirectX 11.

**Jolt vehicle support** (headers in v5.7):
- **`VehicleConstraint`** plus a controller:
  - `WheeledVehicleController`: engine with a normalised torque curve vs RPM and inertia; transmission (auto or manual, gear ratios default 2.66/1.78/1.3/1.0/0.74, reverse −2.90, clutch strength, shift RPMs); multiple differentials with a limited-slip ratio (default 1.4).
  - `TrackedVehicleController`: defaults modelled on the M1 Abrams. The docs advise ~10× lower mass to avoid heavy-vs-light solver problems.
  - `MotorcycleController`: a lean spring that works as a PID, max lean 45°, speed-limited steering. "still in development and may need a lot of tweaks/hacks".
- **Wheel ground tests:** `VehicleCollisionTesterRay`, `...CastSphere` or `...CastCylinder`.
- **Per-wheel settings:**
  - Suspension: min/max length, preload, and a spring set by frequency and damping (default 1.5 Hz, 0.5).
  - Steering axis, camber/toe vectors, and anti-roll bars.
  - Friction is a `LinearCurve` against longitudinal slip and against lateral slip angle. A `TireMaxImpulseCallback` lets you plug in your own tyre model.
- **Vehicle-wide settings:**
  - `mMaxPitchRollAngle` keeps the car upright.
  - **`OverrideGravity(Vec3)`** handles planet gravity. The vehicle has its own `mUp`/`mForward`.
- **Known issue:** driving over light rubble dips the body (iterative solver). Fixes: more velocity steps (`mNumVelocityStepsOverride`), heavier rubble, or wheels that ignore debris.

**Tyre models:**
- Jolt's controller follows Marco Monster's "Car Physics for Games" (cited in its headers).
- The industry reference is **Pacejka's Magic Formula**: `F = D·sin(C·atan(Bx − E·(Bx − atan(Bx))))` over slip ratio or slip angle. Combined slip is handled with a friction ellipse.
- Cheaper alternatives are the brush model or tabulated curves.

**Wheel approaches:**
- **Raycast/shapecast wheels:** Unity WheelCollider, Jolt, most arcade-to-sim games. A spring-damper per wheel plus slip-based friction. Stable and cheap.
- **Wheels as rigid bodies on joints:** better for crawlers and damage, but jittery at speed.
- **Soft-body node-beam** (BeamNG): realistic deformation at very high simulation rates **(unverified rates)**.

**Procedural roads:**
- Galin et al., "Procedural Generation of Roads" (Eurographics 2010): an anisotropic shortest path over terrain whose costs penalise slope, curvature, water and vegetation, then bridges and tunnels where cut or fill is too large.
- Real highway geometry joins straights and circular arcs with clothoid (Euler-spiral) transitions, under limits on grade and minimum radius for a design speed.

### Sources
- https://store.steampowered.com/app/4009490/Arctic_Drive/, https://store.steampowered.com/app/2625420/Drive_Beyond_Horizons/, https://store.steampowered.com/app/1017180/The_Long_Drive/, https://store.steampowered.com/app/3179350/, https://store.steampowered.com/app/1458140/Pacific_Drive/ (and the `api/appdetails` JSON for developer and dates)
- https://the-long-drive.fandom.com/wiki/The_Road, https://the-long-drive.fandom.com/wiki/World, https://the-long-drive.fandom.com/wiki/Engine, https://www.pcgamingwiki.com/wiki/The_Long_Drive (Unity)
- https://drivebeyondhorizons.wiki.gg/, https://drivebeyondhorizons.com/
- https://github.com/jrouwe/JoltPhysics/tree/master/Jolt/Physics/Vehicle (VehicleConstraint.h, WheeledVehicleController.h, TrackedVehicleController.h, MotorcycleController.h, VehicleCollisionTester.h, VehicleEngine.h, VehicleTransmission.h, VehicleAntiRollBar.h, Wheel.h)
- https://www.asawicki.info/Mirror/Car%20Physics%20for%20Games/Car%20Physics%20for%20Games.html; Pacejka, *Tire and Vehicle Dynamics* (3rd ed.)
- Galin, Peytavie, Maréchal, Guérin, "Procedural Generation of Roads", Computer Graphics Forum 29(2), 2010

### Implications for Kosmos
- **Vehicles are a module on Jolt; no custom physics.** `VehicleConstraint` + `WheeledVehicleController` with `VehicleCollisionTesterCastCylinder`:
  - Cast cylinders don't snag on voxel-terrain triangle edges the way rays do.
  - Call `OverrideGravity` every step from the SOI gravity (ARCHITECTURE.md §7), so cars drive round planets too.
  - Tracked vehicles (rovers, tanks) and motorcycles come from the same module.
- **A Pacejka-lite tyre in `TireMaxImpulseCallback`**, with per-surface friction from the voxel or road material: ice, snow, sand, asphalt. This matters most for Arctic Drive's "icy road kills your car".
- **Car = entity tree of parts:**
  - Engine, gearbox, wheels, doors, panels, radiator, battery, fuel tank, lights, seats, cargo racks.
  - Each part has mass, health, a wear/condition curve, attach points (snap sockets with bolt counts) and the stats it contributes.
  - The controller settings are *derived* from the installed parts every time a part changes: torque curve × engine condition, max brake torque, radiator → overheating.
  - Detached parts become ordinary physics props.
  - This one system covers The Long Drive (maintenance), Drive Beyond Horizons (customisation, weird attachments) and Arctic Drive (damage, crafting).
- **Damage.** Start with part detachment, plus per-panel vertex deformation from contact impulses (a "bend" mask in the vertex shader). Soft-body chassis is "later".
- **Physical cargo.** Cargo items are real Jolt bodies inside the car's moving frame. To keep 30+ items stable at speed, simulate them in the car's local frame, or sleep them and lock them to the floor until a large acceleration occurs. Weight feeds into fuel use.
- **Endless road generator:**
  - A deterministic chain of segments keyed by `(seed, segmentIndex)`: straights, clothoid transitions and arcs, with limits on grade (≤8–10%) and radius.
  - Generate ~2–5 km ahead and drop segments behind. Keep only *deltas* (moved props, looted POIs) for dropped segments, the same seed + delta model as the planets.
  - Terrain follows the road: a heightfield corridor is blended toward the road profile with a falloff, and bridges or cuts are placed where |terrain − road| is beyond a threshold (Galin et al.).
  - POIs (gas stations, cabins, garages) go into hashed slots along the arc length.
  - Ground the long distances in the existing floating-origin/planet-frame scheme: The Long Drive's 5,000 km road is far beyond float range.
- **Weather and survival** are game modules: temperature, wind and snow accumulation as a terrain material layer; whiteout fog; body heat tied to the vehicle's heater part.
- **Physics rate.** Run vehicles at a fixed step, with substeps if the tyres need them. Measure with Tracy before raising the global rate.

---

## 20. 2D in a 3D engine (Starbound-style)

### Facts
- **Godot** has a separate 2D engine:
  - CanvasItem rendering in pixel units.
  - `TileMapLayer` nodes with tile collision, navigation and *occlusion layers*.
  - `PointLight2D`/`DirectionalLight2D` with `LightOccluder2D` shadows, `CanvasModulate` for darkness, and normal maps on sprites.
  - Godot Physics 2D (Jolt is 3D only).
- **Unity** has a 2D renderer in URP (2D lights, sprite masks), Tilemap, and Box2D-based 2D physics. 6.3 can render 3D meshes "as 2D" with 2D lights. **Defold** is 2D-first: sprites, tile maps, Box2D, and particles in its editor.
- **Starbound** runs on a custom C++ engine with Lua scripting. OpenStarbound and xStarbound are community forks "derived from that source code". Planets are 2D tile worlds that wrap horizontally **(community)**.
- **Box2D v3.2** brings:
  - The Soft Step solver; multithreading through user task callbacks; SIMD.
  - Continuous collision; sensor events; character movers.
  - **Cross-platform determinism, recording/replay and snapshot/restore**, which suit rollback or lockstep netcode.
  - **Double-precision support for large worlds.**
- **Lighting.**
  - Radiance cascades give noiseless 2D global illumination at constant cost (§18).
  - Tile games often propagate light per tile with a flood fill, as Terraria-style games do **(community)**.

### Sources
- https://docs.godotengine.org/en/4.4/tutorials/2d/2d_lights_and_shadows.html, https://docs.godotengine.org/en/4.4/classes/class_tilemaplayer.html
- https://www.cgchannel.com/2025/12/unity-6-3-lts-is-out-see-5-key-features-for-cg-artists/, https://defold.com/product/
- https://github.com/OpenStarbound/OpenStarbound, https://github.com/xStarbound/xStarbound
- https://github.com/erincatto/box2d, https://box2d.org/documentation/
- https://mini.gmshaders.com/p/radiance-cascades, https://arxiv.org/abs/2505.02041

### Implications for Kosmos
- **Yes, do 2D, but as a mode of the 3D engine, not a second engine.** A 2D game in Kosmos is:
  - an orthographic camera and a sprite batcher (instanced quads through the same indirect path);
  - a **tile-chunk mesher**, which is just the voxel/grid chunk system with one layer;
  - a 2D light pass;
  - a Box2D world as a new physics-world type.
- Assets, input, audio, UI, networking, saves, the live API and the editor are shared unchanged.
- **A Starbound world is a 2D voxel world.**
  - 32×32-tile chunks, a foreground and a background layer, and seed + edit deltas: Part 1's data model.
  - Horizontal wrap = modular chunk X plus ghost copies at the seam.
  - Liquids reuse the bounded cellular simulation from Part 1 §9.
- **Lighting:**
  - First, per-tile light flood fill on the CPU or GPU (cheap and readable);
  - later, 2D radiance cascades for soft GI from emissive tiles.
- **Box2D integration:**
  - Tile collision as chain shapes rebuilt per edited chunk (like the Jolt per-chunk meshes).
  - Box2D's determinism and snapshot/restore make it the right base for fast-paced 2D multiplayer.
- **Planets.** Starbound "planets" in Kosmos's galaxy could be 2D surfaces generated from the same planet seed. That links the 3D space game and a 2D spin-off for free.

---

## 21. Voxel FPS: Ace of Spades and BattleSpades

### Facts
**VXL map format** (Sean Barrett's spec, 2011): a dump of Voxlap memory.
- Columns: **512 × 512 × 64**; z = 0 is the sky, z = 63 is water and always solid. Solid blocks at z = 62 are indestructible.
- Each column is a list of **spans**: air run → "top" coloured run → hidden solid run → "bottom" coloured run.
- Only *surface* voxels store colour (BGRA, where alpha is a shading byte). There is no header.
- Spawns are implicit: blue in x 0–256, green in x 384–512, both with y 128–384.

**Protocol 0.75:**
- Built on **ENet**, with the version number passed in `enet_host_connect`.
- The server sends the map as `Map Start` (size) followed by `Map Chunk` packets.
- The **client sends its own position and orientation** (13 bytes each). The server broadcasts `World Update` (24 bytes × 32 player slots).
- **Hit detection is client-side.** A `Hit Packet` names the victim and body part, and "the server should verify that this is possible". Clients were therefore trusted, and cheating followed.
- `Block Action` carries build, bullet/spade destroy and grenade operations as integer coordinates.
- A community extension raises the cap to 256 players.

**Falling blocks** (pyspades/piqueserver `check_node`): after a block is destroyed, the server flood-fills the 6-neighbour graph from each neighbour. Any region that never reaches z ≥ 62 is detached and falls (it is removed).

**Open clients:** OpenSpades and BetterSpades are both **GPL-3.0**: study them only, never copy code. BetterSpades lists ENet, libdeflate and a `libvxl` (MIT) among its dependencies.

**Netcode best practice** (Valve's "Latency Compensating Methods" and "Source Multiplayer Networking"):
- The server is authoritative at a fixed tick.
- Clients **predict** their own movement and **reconcile** with server snapshots.
- Remote players are **interpolated** about 100 ms in the past by default (`cl_interp 0.1`; CS:GO matchmaking servers run 64 tick).
- The server performs **lag compensation**: it rewinds hitboxes by the shooter's latency plus interpolation delay before tracing the shot.

### Sources
- https://silverspaceship.com/aosmap/aos_file_format.html
- https://github.com/piqueserver/aosprotocol (index.md, protocol075.md), https://github.com/piqueserver/piqueserver/blob/master/pyspades/vxl_c.cpp
- https://github.com/yvt/openspades, https://github.com/xtreme8000/BetterSpades
- https://developer.valvesoftware.com/wiki/Latency_Compensating_Methods_in_Client/Server_In-game_Protocol_Design_and_Optimization, https://developer.valvesoftware.com/wiki/Source_Multiplayer_Networking
- https://gafferongames.com/ (Glenn Fiedler's networking articles)

### Implications for Kosmos
- **BattleSpades is a "block world" genre pack on top of the existing building grids** (ARCHITECTURE.md §6): a `VoxelGrid` with 1 m cells, greedy-meshed rendering, and box-compound collision.
  - Add a VXL importer so the classic AoS map library loads directly (the format is documented and simple).
  - Store column spans or 16³-chunk palettes in memory. 512×512×64 is only 16.8 M cells.
- **Netcode: fix AoS's mistakes.**
  - The server owns movement and hits: client prediction with server reconciliation, and server-side lag compensation by rewinding hitbox history (keep ~1 s of history at the tick rate).
  - Run 60 Hz simulation and 30–60 Hz snapshots, delta-compressed against the last acked snapshot.
  - The DokuQuest interpolation algorithm (REUSE.md) covers remote players.
- **Block edits.**
  - The client predicts the edit locally and tags it with a sequence number. The server validates reach, ammo and blocks, then broadcasts the op; a rejected op rolls back.
  - Edits are the same "edit op" messages used for terrain (Part 1 §15).
- **Falling chunks.**
  - After each destroy, run a bounded BFS/union-find from the 6 neighbours to the indestructible floor, or to any anchored grid.
  - A detached component becomes a **dynamic grid** (Kosmos already builds box compounds for dynamic grids). It falls and tumbles in Jolt on the server; clients receive its rigid-body snapshots.
  - An AoS-faithful option is to just break small pieces into cosmetic debris.
  - Set a per-tick budget for the flood fill so a huge collapse doesn't stall the tick.
- **Transport.** ENet is fine (AoS proved it). Add netcode connect tokens if public servers need authentication.

---

## 22. MMO architecture (RuneScape/WoW-style)

### Facts
**Old School RuneScape: the tick model**
- One **game tick = 0.6 s** ("server cycle"). All server actions resolve on ticks: walking moves 1 tile per tick and running 2. Client-only UI runs at 20 ms.
- Measured ticks stretch to 0.616–0.618 s on the fullest worlds, and servers sometimes skip ticks.
- A members world holds **2,000 players** (free-to-play: 1,400). There are 260 members worlds and 53 free worlds, and worlds are isolated from each other.

**World of Warcraft, seen through open emulators** (AzerothCore/TrinityCore, GPL-2.0):
- Separate **auth** and **world** servers, with three databases: `auth`, `characters` and `world`.
- Each map is **64 × 64 grids of 533.33 yd**, each split into **8 × 8 cells** (66.7 yd). Grids load near players and unload after a delay.
- Defaults: `MapUpdateInterval = 10` ms, `Visibility.Distance.Continents = 100` yd (instances 170, battlegrounds 250), `PlayerLimit = 1000`.
- Retail WoW splits crowds with **sharding**, and in Classic with **layering**:
  - A layer is a full copy of the outdoor world with its own NPCs and resource nodes; players only see their own layer.
  - Layers are created when demand rises, and players move between them by grouping.

**Albion Online** (Sandbox Interactive; David Salz's talks and blog):
- Unity client, a C# server on Photon (UDP), Cassandra database.
- Chat moved from IRC to an in-house system "in a couple of days".
- The world is **1 × 1 km clusters** with loading screens between them. One cluster holds more than **300 players, 500 mobs and 10,000 interactive objects** (mostly choppable trees).
- **Interest management:**
  - A grid hash of **~10 × 10 m cells**.
  - Each player has an inner and an outer rectangle. Objects start being sent when they enter the inner one and stop when they leave the larger outer one, so the visible set doesn't flicker.
  - Cells fire entered/left events, and objects push their events to the subscribed interest areas.
  - Reasons given: bandwidth, **anti-cheat** ("any information that is sent to the client can and will be extracted"), and activating monsters only near players.

**EVE Online: Time Dilation.** When a solar-system node is overloaded, the server slows game time instead of lagging unpredictably. The servers run cooperative round-robin "tasklets".

**SpacetimeDB** (Clockwork Labs, v2.17):
- "A relational database that is also a server": logic runs as modules inside the DB, and clients subscribe to tables.
- BitCraft Online's whole backend (chat, items, terrain, positions) is one module.
- **Licence:** BSL 1.1. Production use is limited to one instance and no "Database Service" offering. It converts to AGPL-3.0 with a linking exception on 2031-12-07.

**Nakama** (Heroic Labs, v3.42.0, Apache-2.0): an open-source game backend in Go with accounts, authentication, chat, matchmaking, leaderboards, storage and an authoritative match runtime **(feature list from general knowledge; check docs before use)**.

### Sources
- https://oldschool.runescape.wiki/w/Game_tick, https://oldschool.runescape.wiki/w/Server **(community, but measured)**
- https://github.com/azerothcore/azerothcore-wotlk (`src/server/game/Grids/GridDefines.h`, `worldserver.conf.dist`), https://github.com/TrinityCore/TrinityCore (same file), https://www.azerothcore.org/wiki/
- https://warcraft.wiki.gg/wiki/Layering
- https://davidsalz.de/category/albion-online/, https://www.slideshare.net/slideshow/albion-online-software-architecture-of-an-mmo-talk-at-quo-vadis-2016-berlin/62724504
- https://www.eveonline.com/news/view/introducing-time-dilation-tidi
- https://github.com/clockworklabs/SpacetimeDB (LICENSE.txt), https://spacetimedb.com/docs/intro/faq, https://gdcvault.com/play/1035359/-Database-Oriented-Design-Why
- https://github.com/heroiclabs/nakama

### Implications for Kosmos
**Server shape (a RuneScape-scale MMO needs no exotic tech):**
- **Gateway/login service.** Accounts, sessions, and netcode-style connect tokens that name the zone server. Nakama can provide accounts, chat and social features if you'd rather not write them.
- **Zone servers.** Each owns one region (a WoW-style map, or an Albion-style cluster) or one instance. Each is a headless Kosmos build running the same simulation code as the client.
- **Persistence.** PostgreSQL (or MySQL, like AzerothCore) behind a write-behind cache:
  - Characters and items are saved on logout, periodically, and **transactionally on trades** (one DB transaction per trade, never two separate saves).
  - The world (generated) is seed + deltas, as on the planets.
- **Chat** is its own small service (Albion's lesson).
- **Tick model.** Choose per game:
  - A **D&D/RuneScape-style RPG can use a fixed 600 ms tick** for combat, skills and movement on a tile grid. That gives determinism, tiny bandwidth (send tile moves and actions, not transforms), and easy server validation. The client still animates at frame rate between ticks.
  - A WoW-style action MMO uses a 10–50 ms update with client-predicted movement.
- **Interest management** is a must-have engine feature and serves every networked game:
  - A uniform grid hash (10–30 m cells) with Albion's inner/outer hysteresis.
  - Per-client relevance sets, then snapshot deltas for relevant entities only.
  - Spawn and despawn messages; priority by distance and importance under a bandwidth budget.
- **Scaling path:**
  - One zone process per region at first.
  - Layering (world copies) when a region is crowded.
  - Instances for dungeons.
  - Time-dilation-style graceful slowdown under overload.
  - Target: a few hundred players per zone (Albion: 300 per 1 km²), thousands per world (OSRS: 2,000).
- **Licences.** Study AzerothCore/TrinityCore (GPL) for structure only. Do not build on SpacetimeDB unless its BSL limits are acceptable.
- **What the client engine needs:**
  - World streaming (§24).
  - **Hundreds of skinned characters on screen:** GPU skinning, animation update-rate LOD (far characters at 5–15 Hz), shared animation evaluation for identical NPCs, and impostors or vertex-animation textures beyond ~50 m.
  - Nameplates and chat UI (RmlUi), a hotbar, and server-driven UI.
  - A patcher/launcher (DokuQuest's updater, REUSE.md).

---

## 23. RPG and D&D systems

### Facts
- **D&D rules can be used legally.** Wizards of the Coast released **SRD 5.2** (the 2024 rules) under **CC-BY-4.0** on 22 Apr 2025; SRD 5.1 is CC-BY-4.0 too. You may use those rules with attribution. The "Dungeons & Dragons" trademark and non-SRD content are not included.
- **Baldur's Gate 3** (Larian's Divinity engine) uses two scripting languages, per Larian's official modding docs:
  - **Osiris** for story logic. It is rule- and database-based: goals, events, queries, calls, databases and rules, edited in the **Story Editor**.
  - **Anubis** for behaviours.
  - Larian's GDC 2024 talk covers the scaling of their cinematic dialogue pipeline.
  - Commonly quoted scale figures ("~174 hours of cinematics") are **(unverified)**.
- **Ink** (inkle, MIT):
  - Knots, stitches, diverts, choices, variables and functions. It compiles to JSON.
  - **inkcpp** (MIT) is a C++ runtime that runs the compiled story.
- **Yarn Spinner 3** (MIT core):
  - Nodes, lines with IDs for localisation, commands, and "smart variables" (computed expressions).
  - The official runtimes are C# for Unity, plus Godot and Unreal versions.
- **Combat modes.**
  - Turn-based (BG3).
  - Real-time-with-pause (Pillars of Eternity).
  - Pathfinder: Wrath of the Righteous lets players **toggle between RTwP and turn-based** on one ruleset.
- **Procedural dungeons:**
  - BSP room splitting; cellular-automata caves.
  - **WaveFunctionCollapse** (Gumin, MIT): tile/pattern constraint solving.
  - Cyclic generation (Joris Dormans, *Unexplored*) for lock-and-key loops.
- **Grids.** Red Blob Games' hex guide is the standard reference: axial/cube coordinates, distances, line drawing, ranges.

### Sources
- https://www.dndbeyond.com/srd, https://pages.roll20.net/dnd-srd
- https://docs.baldursgate3.game/Scripting:_Introduction_to_Osiris, https://docs.baldursgate3.game/index.php?title=Osiris:_Using_the_Story_Editor, https://mod.io/g/baldursgate3/r/introduction-to-osiris, https://www.youtube.com/watch?v=MdmY9Mt-vz8 (GDC 2024, Larian cinematics)
- https://github.com/inkle/ink, https://github.com/JBenda/inkcpp, https://github.com/YarnSpinnerTool/YarnSpinner, https://yarnspinner.dev/docs/
- https://github.com/mxgmn/WaveFunctionCollapse, https://www.redblobgames.com/grids/hexagons/
- Dormans, "Cyclic Generation", in *Procedural Generation in Game Design* (2017)

### Implications for Kosmos
- **The rules live in data.**
  - Tables (JSON/CSV in `data/rpg/`) for classes, species, spells, items, monsters and conditions, all taken from SRD 5.2 with the CC-BY attribution in the credits.
  - A **dice expression parser** (`2d6+3`, advantage = `2d20kh1`) with seeded, per-purpose RNG streams. Rolls must be replayable for multiplayer and logging.
- **One effect system** (modifiers with source, stacking rule, duration, trigger) covers spells, items, conditions and buffs: BG3's "statuses". Content authors (the agent included) can add a spell without writing C++.
- **Action resolution.**
  - Abilities are data plus small Luau scripts, resolved by one **action pipeline**: declare → validate → roll → apply → react.
  - Turn-based and RTwP are two *schedulers* feeding that pipeline (initiative order vs real-time with pause), so both modes share every rule, as in Pathfinder: WotR.
  - The MMO's 600 ms tick is a third scheduler.
- **Dialogue: ink via inkcpp.** Ink tags trigger engine commands (camera, animation, give item). Story state is saved with the game. Line IDs feed localisation.
  - The editor needs an ink file watcher (hot reload) and a node-graph preview built with imgui-node-editor.
- **Quests.**
  - Data-defined state machines (stages, objectives, conditions on global flags) plus a world-state blackboard. Dialogue, triggers and AI all read and write the blackboard: a small Osiris-like "rules on facts" layer.
  - Expose quest state through the live API so the agent can test and debug quests.
- **Maps.**
  - Square or hex grid overlays on any terrain, with A* on the grid and Recast for free movement.
  - Dungeon generator stack: BSP or room-graph layout → cyclic lock-and-key pass → WFC for room interiors. The output is a prefab-placement list, which keeps it editable in the editor.

---

## 24. Large open worlds: streaming, placement, saves

### Facts
- **Unreal World Partition** (official docs):
  - One persistent level split into streamable cells by a runtime grid. Cells load around **streaming sources** (the player by default).
  - Defaults: **cell size 128 m, loading range 256 m.** The "loose hierarchical grid" doubles the cell size at each level. An actor goes on the lowest level whose cell holds its bounds, in the cell containing its centre.
  - **One File Per Actor** (OFPA) for source control; **Data Layers** for conditional content; **HLOD layers** built per cell by a commandlet.
  - Pitfall: actors that reference other actors load together, and a persistent actor referencing a spatial one makes it always loaded.
- **Real configurations** (Epic's World Building Guide):
  - **Fortnite Chapter 6:** 2 × 2 km, ~100k actors, 128 m cells, 256 m loading range. HLOD0 is a merged mesh with destruction support (256 m cells, 512 m range); HLOD1 is a simplified mesh (512 m cells, 2,048 m range). 50+ runtime data layers. The server loads everything.
  - **City Sample (5.6):** 4 × 4 km, ~107k actors, 128 m cells and range, 2 HLOD layers.
- **Precision.** UE5 uses 64-bit Large World Coordinates; Flax and Godot (double builds) also offer 64-bit positions. Kosmos already solves this with planet frames and camera-relative floats (Part 1 §10).
- **Procedural placement:**
  - **Horizon Zero Dawn** (Guerrilla, GDC 2017) places vegetation and rocks **at run time on the GPU** around the player. Artists author placement-rule graphs over density and world-data maps.
  - **Ghost of Tsushima** generates grass blades per tile in compute (§18).
  - Unreal's **PCG** framework (production-ready in 5.7) does the same as an editor/runtime node graph, with GPU nodes, spline intersection/split operators and a Procedural Vegetation Editor.
- **Huge-world saves.** Minecraft's Anvil format groups 32 × 32 chunks into one region file **(community)**. Bethesda-style saves store only the "changed forms" against the master data **(unverified)**. Notch, NMS and Astroneer save seed + deltas (Part 1).

### Sources
- https://dev.epicgames.com/documentation/unreal-engine/world-partition-in-unreal-engine, https://dev.epicgames.com/documentation/en-us/unreal-engine/world-partition---hierarchical-level-of-detail-in-unreal-engine
- https://dev.epicgames.com/community/learning/knowledge-base/r6wl/unreal-engine-world-building-guide (Fortnite and City Sample numbers)
- https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn, https://gdcvault.com/play/1024700/GPU-Based-Run-Time-Procedural
- https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-in-unreal-engine
- https://minecraft.wiki/w/Region_file_format **(community)**

### Implications for Kosmos
- **One streaming system for both world types.** "Cells" are octree nodes on planets and grid cells (start at 128 m with a 256–512 m range) on flat worlds.
  - Streaming sources: local players, server-side players (each remote player is a source on the server), and "anchors" (Astroneer's terrain anchor; quest areas).
  - Every streamed object carries a **stable ID derived from (cell, generator, index)**, or a GUID if hand-placed, so deltas survive regeneration.
- **Authored content = OFPA-style files.** One JSON file per hand-placed prefab instance under `world/<cell>/`, in the scene format the live API already edits. Git diffs and merges stay clean, and the AI agent and the human never fight over one big file.
- **HLOD.** Bake per-cell merged meshes (meshoptimizer simplify + texture atlas) for built structures and hand-placed props. Distant vegetation uses impostors.
  - Voxel terrain already has its own LOD. The "server loads everything" pattern applies only to small maps; MMO zone servers load only the cells near players.
- **Procedural placement as data.**
  - A placement-rule graph: inputs are slope, altitude, biome masks, noise and distance-to-road/river; outputs are point sets of prefab or instance IDs with jitter.
  - Evaluate it per cell on worker threads now and in compute shaders later (HZD).
  - The same graph places NMS-style flora on planets (Part 1 §12), roadside POIs (§19) and RPG dungeon props (§23). Edit it in a node-graph panel and expose it over the live API.
- **Saves.** Region files of N × N cells. Each holds only dirty cells (edits, moved or looted objects, NPC state), compressed with zstd and versioned per generator (Part 1 §15). Write them asynchronously and incrementally, and never as one whole-world save.

---

## 25. AI-agent-friendly editors and the Kosmos live API

### Facts
- **Unreal MCP** (first-party, *Experimental* in **UE 5.8**; documented for 5.9):
  - Embeds an MCP server in the editor process at `http://127.0.0.1:8000/mcp`. It auto-starts, and the port is configurable. `-ModelContextProtocolPort=<port>` keeps parallel editors or agents apart. It is "not designed for remote use".
  - **Tools come from toolsets** registered in a Toolset Registry, written in Python (`unreal.ToolsetDefinition`) or C++ (`UToolsetDefinition`). Existing editor subsystems (Sequencer, PCG, Widget Blueprint) expose tagged functions directly.
  - Examples: SceneTools, ActorTools, MaterialInstanceTools, ObjectTools; spawning and editing actors, Blueprints, materials, MetaSounds, PCG, Niagara, Sequencer; Slate inspection, profiling, automation tests.
  - Import tools default to `bReplaceExisting=false` and `bSave=false`. `ExitEditor` restarts the editor, and clients reconnect.
  - **Resources** (read-only data by URI) are supported; Prompts are not.
  - **Tool-search mode** (on by default): `tools/list` returns only four meta-tools (`list_toolsets`, `describe_toolsets`, `describe_tools`, `call_tool`), which saves agent context. With it off, tools are listed as `<Toolset>.<Tool>`.
  - The in-editor "Unreal Assistant" panel can host Claude Code, Codex, Cursor, OpenCode or any Agent Client Protocol agent.
- **Unity AI** (open beta 4 May 2026, Unity 6.0+):
  - Ask, Agent and Plan modes; an **AI Gateway** for third-party models.
  - A **Unity MCP server**: "Create a scene, place a prefab, write a script, run play mode, capture a screenshot, all over MCP".
  - Community servers (e.g. CoplayDev, Part 1 §13) remain popular.
- **Blender.** **Blender Lab** (the Blender Foundation's experimental space) ships an official MCP server and extension (Blender 5.1+). It talks to a running Blender through the Python API. The community "blender-mcp" renamed itself "MCP for Blender" in Sep 2026 to avoid confusion.
- **Godot.** Many community MCP servers expose the scene tree, node properties, script writing, running, screenshots, input simulation and DAP debugging (Part 1 §13).
- **Bevy's** next step is a remote inspector. **flecs** already ships a REST API and web explorer (§17).

### Sources
- https://dev.epicgames.com/documentation/unreal-engine/unreal-mcp-in-unreal-editor?lang=en-US, https://www.vp-land.com/stories/unreal-engine-5-8-embeds-an-mcp-server-so-ai-agents-can-drive-the-editor, https://www.unrealengine.com/news/unreal-engine-innovation-heads-to-i-itsec-2026
- https://app.cinevva.com/news/2026-05-04-unity-ai-open-beta, https://discussions.unity.com/t/request-for-official-support-and-ecosystem-for-external-ai-tools/1704602?page=2
- https://www.blender.org/lab/mcp-server/, https://projects.blender.org/lab/blender_mcp, https://3dxdev.com/official-blender-mcp-vs-mcp-for-blender/
- https://bevy.org/news/bevy-0-20/, https://github.com/SanderMertens/flecs

### Implications for Kosmos
The live API (ARCHITECTURE.md §2) already matches the industry pattern: a local HTTP server in the editor process, commands through the same registry as the UI, deferred screenshots. Add these, in priority order:
1. **Speak MCP natively** (Streamable HTTP on `127.0.0.1:<port>/mcp`) next to the plain HTTP API, with a `--mcp-port` flag for parallel editors (Unreal's pattern). No external bridge process is then needed.
2. **Tool search.** Offer `list_toolsets` / `describe_tools` / `call_tool` meta-tools instead of listing hundreds of commands. Generate tool schemas automatically from the command registry and the `KFIELD` reflection, so every new component field is agent-editable with no extra code.
3. **Resources by URI.** `kosmos://scene/tree`, `kosmos://entity/{id}`, `kosmos://assets?type=prefab`, `kosmos://docs/{topic}`, `kosmos://log?since=<cursor>`, `kosmos://profiler/last`. Add subscriptions or long-polling so the agent sees the human's edits.
4. **Transactions.** `batch` = many edits → one undo step, atomic, with `dryRun`/`validate`. Return a scene diff from each call.
5. **Verification tools.**
   - Screenshot from any camera or view, plus multi-view tiles.
   - Injected input with deterministic replay.
   - `play.until(condition, timeout)` assertions.
   - Physics and nav debug overlays in screenshots.
   - `profiler.capture(frames)` returning the top Tracy zones as JSON.
6. **Content tools for the genre packs.**
   - Prefab create/instantiate/override.
   - Asset import with explicit `replace`/`save` flags, defaulting to off (Unreal's safe default).
   - Placement-graph and terrain edits.
   - Quest, dialogue and rules-table validation.
   - Navmesh build and query.
   - Vehicle part assembly.
7. **Safety and presence.**
   - Localhost only; per-agent identity in the log.
   - Show the agent's selection and cursor in the viewport.
   - Optional "agent works on a scene copy, the human merges" mode.
   - Rate limits on destructive tools.
   - `editor.restart` and `build` commands that reconnect cleanly (Kosmos's `--resume` already handles this).

---

## 26. Engine performance architecture

### Facts
- **Naughty Dog, fibers** (Gyrling, GDC 2015, *The Last of Us Remastered* on PS4):
  - **6 worker threads locked to cores** and **160 fibers** (128 with 64 KiB stacks, 32 with 512 KiB).
  - "Everything is a job". Jobs wait on **atomic counters**: a waiting job's fiber is parked, and the worker picks up another job.
  - Fibers migrate between threads and show up in debuggers and core dumps.
- **Data-oriented ECS.**
  - **Archetype ECS** (flecs, Unity DOTS, Unreal Mass, Bevy) stores components in contiguous per-archetype tables (SoA), giving fast iteration over millions of entities; adding or removing components moves rows between tables.
  - **Sparse-set ECS** (EnTT) makes adding and removing cheap, with slightly slower multi-component iteration.
  - flecs adds entity relationships, hierarchies, prefabs and queries in C99 with a C++17 API.
  - Godot keeps its node tree but recommends its low-level servers (RenderingServer, PhysicsServer) and MultiMesh for very large counts.
- **Libraries.**
  - enkiTS (zlib) has task sets, pinned tasks and priorities. Taskflow (MIT) does task graphs. Jolt exposes a `JobSystem` interface. Box2D v3 takes task callbacks.
  - mimalloc v3.7.2 is a drop-in fast allocator.
  - Tracy profiles CPU, GPU (OpenGL included), memory, locks and context switches, and attaches screenshots to frames.

### Sources
- https://media.gdcvault.com/gdc2015/presentations/Gyrling_Christian_Parallelizing_The_Naughty.pdf
- https://github.com/SanderMertens/flecs, https://ajmmertens.medium.com/building-an-ecs-2-archetypes-and-vectorization-fe21690805f9, https://github.com/skypjack/entt
- https://docs.godotengine.org/en/stable/tutorials/performance/using_servers.html
- https://github.com/dougbinks/enkiTS, https://github.com/taskflow/taskflow, https://github.com/jrouwe/JoltPhysics (JobSystem.h), https://github.com/microsoft/mimalloc, https://github.com/wolfpld/tracy
- Mike Acton, "Data-Oriented Design and C++" (CppCon 2014)

### Implications for Kosmos
- **One scheduler for everything.** enkiTS (or Kosmos's existing pool upgraded to work stealing) with priorities:
  1. Frame-critical (culling, animation, physics islands);
  2. Streaming (generation, meshing, collision cooking, decoding);
  3. Background (HLOD and impostor bakes, saves).
  - Jolt goes through a `JobSystemWithBarrier` adapter, and Box2D through `enqueueTask`/`finishTask`. Pinned tasks keep the GL thread and file I/O separate.
  - Skip fibers for now. They complicate debugging, hot reload and thread-local state, and Naughty Dog's gains were on a fixed 6-core console. Revisit if worker stalls on counters show up in Tracy.
- **A hybrid object model.**
  - Keep the reflected `Entity` + components for authored, editable objects (thousands): the inspector, undo and live API depend on it.
  - Add a **dense ECS layer (flecs)** for mass simulation: crowds, MMO NPC proxies, projectiles, cargo, debris, foliage instances, particles-as-entities.
  - Bridge the two with "this authored entity spawns N ECS rows", and send only aggregate state across the bridge.
- **Memory:**
  - Per-frame linear arenas (reset each frame) for transient data.
  - Pools for chunks and meshes; mimalloc globally.
  - A GPU memory budget with streaming priorities.
  - Track every allocation category in Tracy.
- **Data-oriented hot paths.**
  - Voxel fields, mesh buffers, animation poses (ozz is already SoA) and the net snapshot buffers live as flat arrays processed in batches, never as per-object virtual calls.
- **Measure first.**
  - Tracy zones in every system plus GL GPU zones, with frame budgets shown in the editor.
  - A CI perf run per scene that compares against the DokuQuest-style per-frame CSV bench (REUSE.md).

---

## 27. Engine build plan (from Part 2)

Each phase builds on the one before it. Within a phase, items are in build order. Each item names the chosen library, and "own" means write it ourselves.

**Phase A: foundations every game needs.** The next major milestone, alongside ROADMAP Phase 1.
1. **Scheduler and observability:** enkiTS + Jolt adapter, Tracy everywhere (GPU zones), mimalloc, memory categories.
2. **Asset pipeline:**
   - GUID asset DB, importers, cook cache, hot reload.
   - Import: fastgltf, ufbx, stb_image.
   - Cook: bc7enc_rdo/Compressonator into KTX2 with zstd.
   - Meshes: meshoptimizer, MikkTSpace.
3. **Prefabs and serialization:** nested prefabs with overrides; versioned scene/save formats compressed with zstd/lz4 (own, on the existing `KFIELD` reflection).
4. **Renderer v2:**
   - Clustered forward+, compute culling + MDI count, material system with texture arrays (bindless optional).
   - CSM with cached far cascades, SDF terrain shadows/AO.
   - TAA, then FSR 1. Port the DokuQuest post, clouds and fog.
   - GPU particles; decals. All own, behind a thin RHI. Shaders compiled through SPIR-V.
5. **Player UI and text:** RmlUi, msdf-atlas-gen; FreeType + HarfBuzz when localising; string tables with CLDR plural rules (own).
6. **Input actions:** port DokuQuest input, add rebinding and rumble. Migrate to SDL3 here if planned.
7. **Live API → MCP upgrade:** native MCP endpoint, tool search, resources, batch transactions, verification tools (§25).

**Phase B: characters, AI and content logic.**
1. **Animation:** ozz-animation (+ ACL). Own blend trees, state machines and a graph editor (imgui-node-editor). Foot and look IK; retargeting.
2. **Physics extras:** Jolt ragdolls and soft bodies (cloth), triggers, vehicles (§19). The planet `OverrideGravity` pattern everywhere.
3. **Navigation and AI:** Recast/Detour + TileCache + DetourCrowd (tangent-frame tiles on planets); own data-driven behaviour tree + utility AI (BehaviorTree.CPP only if XML trees are wanted).
4. **Scripting:** Luau, sandboxed, with bindings generated from the reflection registry.
5. **Audio v2:** port the DokuQuest synth and buses; miniaudio + Steam Audio (HRTF, occlusion).
6. **Networking framework:**
   - ENet behind a `Transport` interface, with netcode tokens for public servers.
   - Snapshot replication with delta compression, prediction and reconciliation, lag compensation.
   - Interest grid (Albion-style).

**Phase C: genre packs.** Each is a module plus sample scenes, and each lists its own deliverables.
- **C1 Driving:**
  - Heightfield terrain (CDLOD/clipmap renderer + Jolt HeightFieldShape tiles).
  - Spline road generator with terrain-corridor carving.
  - Car-part/damage system; Pacejka-lite tyre callback.
  - Weather (snow cover, blizzard, whiteout fog), survival stats, trailers, physical cargo.
- **C2 BattleSpades:**
  - Block-world grids with 1 m cells, a VXL importer, falling-chunk detection to dynamic grids.
  - Server-authoritative FPS netcode with lag compensation; weapons/tools module.
- **C3 2D:** sprite batcher, tile chunks (2D voxel world), Box2D v3 world type, 2D lights (flood fill → radiance cascades).
- **C4 RPG:**
  - SRD 5.2 rules tables, dice and effect system, action pipeline with turn-based/RTwP schedulers.
  - inkcpp dialogue; quests and world-state blackboard.
  - Grid/hex tactics; dungeon generator (BSP + cyclic + WFC).

**Phase D: open worlds and online.**
1. **World streaming:** cells, streaming sources, OFPA-style per-cell files, HLOD bakes, impostors.
2. **Placement graph:** CPU first, then compute; grass per tile; foliage; the road and POI layers.
3. **MMO stack:**
   - Headless zone servers; login/gateway (own, or Nakama, Apache-2.0); PostgreSQL write-behind persistence; chat service.
   - Layering and instances; optional 600 ms tick scheduler.
   - Crowd rendering: GPU skinning, animation LOD, impostors.
   - Patcher (DokuQuest updater).

**Phase E: later or as needed.**
- Vulkan backend (hardware RT, mesh shaders, async compute, DLSS/FSR 3+); DDGI with hardware RT; virtual shadow maps.
- Visual scripting on the shared node-graph UI; cinematics sequencer.
- Motion matching; soft-body vehicle damage; XR; web build (Basis/UASTC textures).

**Chosen library per subsystem (summary):**

| Subsystem | Choice | Fallback / later |
|---|---|---|
| Jobs | enkiTS (zlib) | own work-stealing pool |
| Profiling | Tracy (BSD-3) | – |
| Allocation | mimalloc (MIT) + own arenas | – |
| ECS (mass entities) | flecs (MIT) | EnTT (MIT) |
| glTF / FBX / images | fastgltf, ufbx, stb_image | cgltf (export), assimp (odd formats, tools only) |
| Textures | KTX2 + BCn via bc7enc_rdo / Compressonator | Basis Universal for web and mobile |
| Meshes | meshoptimizer + MikkTSpace | clusterlod.h when GPU-cluster LOD arrives |
| 3D physics | Jolt (MIT) | – |
| 2D physics | Box2D v3 (MIT) | – |
| Animation | ozz-animation + ACL (MIT) | own motion matching later |
| Navigation | Recast/Detour (zlib) | – |
| Audio | miniaudio + Steam Audio (Apache-2.0) | – |
| Networking | ENet + netcode tokens (BSD-3) | GameNetworkingSockets for Steam relay/P2P |
| Backend services | own login/chat + PostgreSQL | Nakama (Apache-2.0) |
| Scripting | Luau (MIT) | QuickJS-ng for legacy JS mods |
| Player UI | RmlUi (MIT) | Clay for simple layouts |
| Fonts / text | msdf-atlas-gen, FreeType, HarfBuzz | stb_truetype for tools |
| Dialogue | ink + inkcpp (MIT) | Yarn Spinner if writers prefer it |
| Video | pl_mpeg (MIT) | dav1d for AV1 later **(unverified licence/version check needed)** |
| Compression | zstd + lz4 | – |
| Platform | SDL2 now → SDL3 (zlib) | – |
| Editor graphs | imgui-node-editor (MIT) | imnodes |
| Rendering API | OpenGL 4.6 behind an RHI | Vulkan backend (Phase E) |

---

# Part 3: Open-source engine code we can reuse

## 28. Engine source reuse map (researched 2026-12-09)

**Facts**
- Sources surveyed: the GitHub "Game Engines" collection, bobeff/open-source-engines (≈60 engines), plus engines known
  to match Kosmos's needs. Licences were read from each repository's licence file, not from GitHub's label.
- Reference copies (shallow, sparse, NOT built or linked) live in `~/.cache/kosmos-ref/<name>`; `tools/fetch-refs.sh`
  recreates them. Paths below are relative to that folder.

### 28.1 Licence rules
| Licence | Engines | What we may do |
|---|---|---|
| MIT | Godot, godot_voxel, solar_system_demo, Lumix, Esoterica, Torque3D, Wicked, Ogre-next, three.js, Terrain3D, road generator, Scatter, GodotOceanWaves, XeGTAO, Urho3D/rbfx, Stride, s&box, Fyrox, Effekseer, imgui-node-editor, imnodes, BehaviorTree.CPP, SLikeNet, msdfgen, meshoptimizer, xatlas | Copy, port and modify. Keep the copyright line in the file header; add a row to `third_party/NOTICES.md` |
| Apache-2.0 | Filament, O3DE (Apache-2.0 or MIT), Babylon.js, The Forge, Hazel, Bevy, Nakama, Terasology | Same, plus mark changed files as modified and carry any NOTICE text |
| zlib / BSD | raylib, LÖVE, cute_framework (zlib); jMonkeyEngine, Tracy, GameNetworkingSockets, yojimbo (BSD-3) | Copy with the notice |
| LGPL / GPL / custom | Luanti (LGPL-2.1), Veloren (GPL-3), Spring, Serious Engine, Xash3D (GPL), Castle (LGPL), Defold (Defold Licence), Spartan (revenue licence since 2026), Flax (EULA), Unreal, Unity | **Ideas only.** Never copy code, shaders or data |

How to copy: put ported code in the Kosmos file it belongs to (or `third_party/<lib>` for whole libraries). Start the
copied part with `// Ported from <engine> <path> (<licence>, Copyright <holder>)`. HLSL/Vulkan GLSL must be adapted to
OpenGL 4.5 (descriptor sets become bindings, push constants become uniforms or UBOs).

### 28.2 What to take, by Kosmos subsystem
**Rendering** (we are on OpenGL 4.5; Godot's Vulkan shaders are GLSL 450 and port with small changes)
- Godot `servers/rendering/renderer_rd/shaders/`:
  - effects: `effects/ssao*.glsl` and `ssil*.glsl` (ambient occlusion and indirect light, from Intel ASSAO); `taa_resolve.glsl`;
    `smaa_*.glsl`; `screen_space_reflection*.glsl` (with Hi-Z); `screen_space_contact_shadows.glsl`; `bokeh_dof*.glsl`;
    `subsurface_scattering.glsl`; `fsr_upscale.glsl` and `fsr2/`; `motion_vectors.glsl`;
  - `environment/volumetric_fog*.glsl` (froxel fog, also lights fog volumes), `environment/sky.glsl`;
  - SDFGI and VoxelGI (`environment/sdfgi_*`, `voxel_gi*`) as a later reference for real-time global illumination;
  - `effects/tonemap.glsl` (AgX, Filmic, ACES), `cluster_*` (compare with our clustered lights), `particles.glsl`.
- Godot `drivers/gles3/shaders/` is its OpenGL 3.3 renderer: `scene.glsl`, `sky.glsl`, `canvas.glsl` (2D), `particles.glsl`
  are already OpenGL GLSL.
- Filament `shaders/src/` (Apache): the reference PBR (clear coat, sheen, anisotropy, cloth, subsurface), IBL
  prefiltering in `libs/ibl/`, and post-processing in `filament/src/materials/` (SAO, DoF, bloom, colour grading, TAA,
  fog). Filament has an OpenGL backend, so its GLSL runs on OpenGL.
- three.js `src/renderers/shaders/ShaderChunk/` (MIT): compact GLSL for KHR material extensions (transmission,
  iridescence, sheen, clear coat), used as a check when we add glTF material extensions.
- XeGTAO `Source/Rendering/Shaders/` (MIT, Intel): the best-quality ground-truth AO, HLSL → GLSL compute.
- Wicked `WickedEngine/shaders/` (MIT, HLSL):
  - sky and water: `skyAtmosphere_*` (Hillaire LUT atmosphere: better skies from the ground and from orbit than our
    analytic one); `ocean*` (FFT ocean);
  - GI and foliage: `ddgi_*` (probe GI); `impostor*` (far trees and rocks);
  - particles: `emittedparticle_*` (GPU particles incl. SPH fluid: water physics); `hairparticle*` (grass and fur);
  - surfaces and weather: `ssr_*`; weather, rain and lightning.
- GodotOceanWaves (MIT): FFT ocean in GLSL compute, ready for planet and flat-world seas.

**Voxels and terrain**: the closest match to our core
- godot_voxel (Zylann, MIT), smooth and blocky voxel terrain with LOD, the same problem as ours:
  - `edition/floating_chunks.cpp`: chunks cut loose by edits become rigid bodies (our missing "destruction" row);
  - `edition/mesh_sdf.cpp`: models stamped into terrain as SDF; `voxel_tool_lod_terrain.cpp`: edits on LOD terrain;
  - `generators/graph/`: a node-graph terrain generator, compiled to CPU and GPU (`voxel_graph_shader_generator.cpp`);
    `generate_block_gpu_task.cpp`: generation on the GPU;
  - `meshers/transvoxel/` (seam-free LOD), `meshers/blocky/` (Minecraft-style blocks with a model library);
  - `terrain/instancing/`: scatter on voxel terrain, removed where edited, colliders near players;
  - `streams/region` + `sqlite`: chunked world saves; `fixed_lod/voxel_terrain_multiplayer_synchronizer.cpp`: networked
    terrain; `voxel_a_star_grid_3d.cpp`: pathfinding on voxels.
- solar_system_demo (Zylann, MIT): planets with voxel terrain, orbits, a ship, an atmosphere shader. The same genre as the
  space sandbox: a reference for flight, landing and LOD while orbiting.
- Terrain3D (MIT): clipmap heightmap terrain with texture painting, holes and foliage, for big flat worlds.

**World building**
- Torque3D `Engine/source/environment/`:
  - `meshRoad.cpp`, `decalRoad.cpp` and `river.cpp`: spline roads and rivers with editors;
  - `timeOfDay.cpp`, `scatterSky.cpp`, `waterBlock.cpp`.
- Torque3D `forest/`: large-scale tree placement, wind, cell batching, collision.
- Torque3D `T3D/fx/groundCover.cpp`: grass near the camera.
- godot-road-generator (MIT): road networks with intersections, lanes and traffic following lanes (driving games).
- Scatter (MIT): rule-based placement (what, where, filters, spacing), a model for our Scatter component.
- Godot `scene/resources/curve.cpp` (Curve3D baking with tilt and up vectors) and `scene/3d/path_3d.cpp`.

**Animation**
- Godot `scene/animation/`:
  - `animation_node_state_machine.cpp` (transitions, travel, sub-machines);
  - `animation_blend_space_2d.cpp` (Delaunay triangles);
  - `animation_blend_tree.cpp`, `animation_mixer.cpp` (root motion, blend).
- Godot `scene/3d/` skeleton modifiers (added 2025-26):
  - IK: `two_bone_ik_3d`, `fabr_ik_3d`, `ccd_ik_3d`, `spline_ik_3d`, `jacobian_ik_3d`;
  - aim and follow-through: `look_at_modifier_3d`, `aim_modifier_3d`, `spring_bone_simulator_3d` (hair, tails, cloth);
  - `retarget_modifier_3d` (share animations between skeletons);
  - `physics/physical_bone_simulator_3d.cpp` (ragdolls).
- Esoterica `Code/Engine/Animation/` (MIT, a production-quality animation engine):
  - `Graph/`: the runtime graph, with state machines, parameterised blends and sync tracks;
  - root motion: `AnimationRootMotionWarp.cpp` (warping);
  - `IK/TwoBoneIK.cpp`, `Physics/Ragdoll/`;
  - `EngineTools/NodeGraph`, `Timeline`: ImGui graph and timeline editors we can port almost directly.

**Physics and characters**
- Godot `scene/3d/physics/`:
  - `character_body_3d.cpp` (`move_and_slide`: slopes, steps, platforms, snapping);
  - `spring_arm_3d.cpp` (camera boom that doesn't clip);
  - `physical_bone_3d.cpp`, `soft_body_3d.cpp`.
- Torque3D `T3D/vehicles/`: hover and flying vehicles (we only have wheeled and tracked).
- Godot `modules/navigation_3d/nav_link_3d.cpp`: off-mesh links (jumps, ladders, doors), our nav's missing piece.

**Networking** (BattleSpades, MMO)
- Torque3D `sim/netConnection.cpp`, `netGhost.cpp`, `T3D/gameBase/moveManager.cpp`, `moveList.cpp`, `tickCache.cpp`:
  the classic Tribes model (ghost scoping by priority, client move prediction and replay). This is exactly what the
  shooter needs.
- Godot `modules/multiplayer/`: spawner, synchronizer (per-property replication with visibility filters), RPCs. A clean
  model for "replicate this node and these fields".
- O3DE `Gems/Multiplayer` (Apache/MIT): network properties, rewind for lag compensation, input history. Not fetched
  (large); fetch with a sparse checkout when the netcode work starts.
- Libraries: GameNetworkingSockets (Valve, BSD-3: encrypted reliable UDP, P2P relay), yojimbo (BSD-3: connect tokens).
  Nakama (Apache-2.0): accounts, friends, chat, parties, matchmaking, leaderboards, storage, for the MMO's services.

**Audio**
- Godot `servers/audio/effects/`: reverb, chorus, compressor, limiter, EQ, filters, delay, distortion, phaser,
  pitch shift, stereo enhance, spectrum analyser. Small C++ DSP files that slot into our bus mixer.
- Godot `modules/interactive_music/`: interactive music (clip transitions on beats, playlists, synchronised stems),
  alongside the owner's composer.

**2D**
- Godot `scene/2d/tile_map_layer.cpp` + `scene/resources/2d/tile_set.cpp`: terrain autotiling (peering bits, match
  corners and sides), physics and navigation per tile. Godot `drivers/gles3/shaders/canvas.glsl`: 2D lights and
  shadows (`canvas_occlusion.glsl`, `canvas_sdf.glsl`).

**Editor and tools**
- Lumix `src/editor/` (MIT, an ImGui editor like ours):
  - `property_grid.cpp`, `asset_browser.cpp` (thumbnails), `asset_compiler.cpp` (import pipeline);
  - `prefab_system.cpp`, `spline_editor.cpp`, `profiler_ui.cpp`, `gizmo.cpp`.
- Lumix `src/animation/` and `src/renderer/editor/`: ImGui node editors for animation, particles and materials.
- imgui-node-editor / imnodes (MIT): node graph widgets for animation graphs, materials, behaviour trees and visual
  scripting.
- Godot `modules/visual_shader/`: a node-based material graph that generates shader code, the design for a Kosmos material
  graph.
- Godot `core/object/undo_redo.cpp`, `editor/` (inspector, animation track editor, tile editor), for UX ideas (Godot
  uses its own UI, so ideas only, not code).

**Gameplay and AI**
- BehaviorTree.CPP (MIT): behaviour trees with XML, blackboard, async nodes, ready to vendor for NPC AI.
- Godot `core/math/`: `a_star.cpp`, `a_star_grid_2d.cpp`, `delaunay_*`, `geometry_2d/3d`, `convex_hull`, `triangle_mesh`
  (BVH), `random_pcg`: tested maths we can lift.

**Not from engines, but found while surveying**
- Effekseer (MIT): a complete particle-effect editor and runtime with an OpenGL backend. It could be an optional
  "effect asset" format next to our own GPU particles.
- meshoptimizer and xatlas (MIT): mesh LOD/simplification and UV unwrapping for lightmaps. msdfgen (MIT): sharp text at
  any size, for world-space UI and 3D labels.

### 28.3 Voxel and isosurface techniques (the owner's links, 2026-12-09)
| Project | Licence | What it is | Use in Kosmos |
|---|---|---|---|
| Cubiquity (D. Williams, `cubiquity/src/library`) | public domain | Micro-voxel engine, successor of PolyVox. `storage.cpp`: Sparse Voxel DAG (a sub-cm voxelisation of a Quake level fits on a floppy). `voxelization.cpp`: meshes to voxels. `raytracing.cpp`: Laine–Karras efficient SVO ray casts. Instancing renderer with software occlusion culling; MagicaVoxel `.vox` export | Compressing 2.5 cm build grids in saves and over the network; importing models as voxels; fast voxel ray casts (bullets, picking); `.vox` import/export |
| BinaryMeshFitting (Lin20, `binarymeshfitting/BinaryMeshFitting`) | MIT | C++/OpenGL massive-LOD smooth voxel terrain. Dual marching cubes and manifold dual contouring on an octree, then dual/primal mesh optimisation (Ohtake–Belyaev, Nielson) with a QEF to keep sharp edges. LOD stitching, threads, quads | A "sharp" meshing mode: terrain and grids with crisp walls and edges next to smooth ground; smooth surfaces from block data |
| PushingVoxelsForward (Lin20) | MIT | SnapMC on a tetrahedral hierarchy, 18 LOD levels; ~40% fewer triangles than marching cubes in its benchmark | Triangle reduction reference |
| VoxelHex (successor of Shocovox, D. Tóth) | MIT / Apache-2.0 | Rust/WGPU sparse voxel brick tree: leaves hold voxel bricks, resolutions can mix; GPU ray tracing | Design for a brick-map ray-marched renderer for micro-voxel objects |
| Lepton (MountainLabs) | MIT | Rust/WGPU micro-voxel ray tracing with 64-ary ("contree") chunks | Same, a second design |
| Qubatron (milgra) | GPL-3: ideas only | Ray-traced micro-voxel FPS. Point clouds packed into a sparse octree on the GPU, ray-traced shadows, animated point clouds re-inserted each frame by a compute shader | Ideas for the shooter: animated and destructible micro-voxel objects |
| VoxyEnginePlus (KosmosisDire) | no licence: ideas only | C++/Vulkan (Daxa) voxel renderer | – |
| Lin20 `isosurface`, `ClosestPointContouringTable` | no licence: ideas only | Uniform and adaptive dual contouring, dual marching squares; closest-point contouring table | – |

MagicaVoxel itself (ephtracy) is a closed-source editor. Its page states "License: Free to use for any project", so
the owner may build models in it for any game; Kosmos must not bundle it. Kosmos reads and writes its `.vox` format
(voxel tools, drag-and-drop import into `assets/voxels`). The format spec and sample models
(github.com/ephtracy/voxel-model) are MIT.

Isosurface extraction, from the literature (the ScienceDirect topic page summarises the same papers):
- **Marching cubes** (Lorensen & Cline 1987) and marching tetrahedra: simple, many triangles, ambiguous cases.
- **Surface nets** (Gibson 1998), what Kosmos uses now: one vertex per cell, quads, smooth and cheap, but sharp edges
  come out rounded.
- **Dual contouring** (Ju, Losasso, Schaefer & Warren 2002): edge crossings plus normals ("Hermite data") solved per
  cell with a QEF, which keeps sharp features and allows octree simplification. Manifold DC (Schaefer, Ju & Warren
  2007) fixes non-manifold output. Occupancy-based DC (Hwang & Sung, SIGGRAPH Asia 2024) needs no gradients.
- **Dual marching cubes** (Nielson 2004; Schaefer & Warren 2004) and **cubical marching squares** (Ho et al. 2005):
  adaptive meshes that keep features.
- **Transvoxel** (Lengyel 2010): transition cells that join LOD levels without cracks; godot_voxel implements it.
  Kosmos hides cracks with skirts instead.
- **SnapMC** (Raman & Wenger 2008): snaps vertices to grid corners to drop slivers.

**Implications (voxels)**
1. Keep surface nets as the default. Add a dual-contouring mode with QEF vertices, using SDF gradients we already have,
   for sharp-edged building and carving. Port it from BinaryMeshFitting (MIT).
2. Micro-voxels (2.5 cm):
   - store them as bricks in a sparse tree (the VoxelHex design);
   - compress them with an SVDAG for saves and the network (Cubiquity);
   - draw dense objects by GPU ray marching of bricks instead of meshing them;
   - give them physics from merged boxes at a coarser level.
3. Destruction: when an edit leaves pieces unconnected, they fall as bodies (godot_voxel's `floating_chunks.cpp`).
4. Tools: meshes → voxels (Cubiquity `voxelization.cpp`) and MagicaVoxel `.vox` import/export.
5. Transvoxel replaces skirts only if skirts show artefacts.

**Implications for Kosmos**
1. Before building a subsystem, read the matching rows above. Port proven code instead of inventing it.
2. Biggest wins:
   - godot_voxel's floating chunks, graph generator, transvoxel and instancer (voxel core);
   - Esoterica and Godot animation (anim);
   - Torque3D's move prediction and ghosting (shooter netcode);
   - Wicked and Godot sky, ocean and GI shaders (looks).
3. Keep Kosmos's own architecture: port algorithms and shaders, not Godot's Object/Variant/Node framework.
4. Record every copied piece in `third_party/NOTICES.md` so exported games carry the notices.

---

# Part 4: Best-of audit and master plan

## 29. Kosmos vs DokuQuest vs the reference engines (audited 2026-12-09)
Five read-only audits compared, feature by feature, Kosmos's code, the owner's DokuQuest and the reference engines
(§28). Each report has a full best-of table with file paths, licence fit and effort:
- `docs/audit/A_rendering.md`
- `docs/audit/B_world.md`
- `docs/audit/C_simulation.md`
- `docs/audit/D_networking.md`
- `docs/audit/E_editor.md`

### 29.1 Verdict by area
| Area | Keep from Kosmos | DokuQuest is better at | Best outside source |
|---|---|---|---|
| Rendering | camera-relative doubles + reversed-Z, stable cascades, GGX, bloom, GPU eye adaptation, shader hot reload, async glTF | textured triplanar terrain without a geometry shader, a batched terrain arena + multi-draw, horizon culling, LOD fades, galaxy sky + nebula + planet impostors, water optics, sun rays, quality presets, photo mode | Wicked (LUT atmosphere, ocean, impostors), Filament (IBL, GTAO, TAA, FSR), Godot (TAA, volumetric fog, SSR), GodotOceanWaves |
| World & persistence | one SDF + material with exact colliders, orbit-to-ground LOD octree, Kepler orbits, 64-bit galaxy, save slots | continuous world folder (changed chunks in region files), genVersion, player records, stream anchors, seamless portals, a disciplined seed tree + data-driven planets | godot_voxel (region files, baking, instancer, multiplayer sync), solar_system_demo (frame switching) |
| Simulation | Jolt in double precision, joints, vehicles, planet gravity, navmesh crowds | movement feel, cameras, flight/jetpack/ships, combat and stats, items/inventory/crafting, creature life, wind and weather | Godot (move_and_slide, spring arm, IK), Esoterica (animation), Wicked (Jolt water), BehaviorTree.CPP |
| Networking | binary deltas, ack-based snapshots, reflection patches, ordered edits; prediction and lag compensation (in progress) | 28 connection tricks (UPnP TCP+UDP+IPv6, TCP relay, hairpin, MTU, VPN advice, patient joins...), admin, player records, split-screen menus, mods sandbox, launcher | Torque3D (ghosting, move prediction), Godot multiplayer, GameNetworkingSockets, Nakama (MMO services) |
| Editor & usability | live API + AI badge, hot-swapped game code, engine restart into the session, docking editor, reflection inspector | input layer, 9-page options + rebinding + pad wizard, on-screen keyboard, ImGui pad navigation, help book, crash handler, title/world/multiplayer screens, launcher, Mod Studio, scripted playtests, MCP bridge | Lumix (property grid, command undo, asset compiler, profiler), Esoterica (undo stack, node graph, timeline) |

### 29.2 Already fixed from the audits
- Characters standing on slopes slid downhill.
- A single player's gamepad was ignored; stick and trigger bindings repeated every frame; cars ignored actions; Start
  spawned player 2.
- Autosave froze the game: the thumbnail is now a GPU downscale with an async readback.
- The dedicated server lost its world on restart.
- Trigger zones ignored kinematic bodies.
- The netcode agent took the security holes, identity and session takeover, reconnect, chunked join, and all of
  DokuQuest's connection kit.

### 29.3 Master plan (waves of parallel agents; each wave owns separate files)
**Wave A: now, new files, no conflicts with the running agents**
- *Gameplay kits*, from C#6, #7, #9, #10, #13:
  - Interactable;
  - Health/Damage/explode;
  - Items, Inventory, Crafting, pickups;
  - Stats and modifiers;
  - Water volumes and swimming;
  - Perception plus BehaviorTree.CPP brains.
- *Release export*, from E#3:
  - NOTICES and licences copied into exports;
  - `--release` hides editor links and turns the live API off.

**Wave B: after vfx, world and voxel merge (they own render.cpp and planet.cpp)**
- *Terrain rendering v3*, from A#1, #2, #3, #7, #9, #12:
  - horizon culling and near-to-far sort;
  - terrain arena + multi-draw;
  - render-pass hooks;
  - DokuQuest textured triplanar terrain without the geometry shader;
  - shadow caching;
  - LOD dither fades.
- *Lighting and sky*, from A#4, #5, #6, #8, #11, #14:
  - sky IBL;
  - Wicked LUT atmosphere;
  - TAA + FSR1 and dynamic resolution;
  - GTAO;
  - the DokuQuest space sky and planet impostors;
  - AgX, grading and quality presets.
- *Persistence and streaming*, from B#1–#8 and #11:
  - edit-log index and binary record;
  - genVersion + "upgrade terrain";
  - an engine PlayerRecords API;
  - WorldStore with region files;
  - stable entity GUIDs + versioned migrations;
  - a StreamingManager with look-ahead and budgets;
  - slots as snapshots of the store.

**Wave C: after anim and netcode merge (they own physics, controllers and net)**
- *Feel*, from C#2, #3, #4, #5, #12:
  - interpolated drawn poses;
  - DokuQuest character movement feel;
  - a CameraRig used by Character and Car;
  - physics materials (grip, footsteps);
  - vehicle polish.
- *Multiplayer v3*, from D#6–#12 and #14:
  - split-screen menus per player;
  - admin kit;
  - IPv6 UDP;
  - per-field replication rules;
  - tolerant versions;
  - server browser;
  - NAT punch and public relay;
  - network tooling.

**Wave D: after the editor merges**
- *Usability*, from E#2 and #4–#11:
  - crash safety + Problems panel;
  - settings schema → options, rebinding and pad wizard;
  - controller everywhere: ImGui pad navigation, on-screen keyboard, button glyphs;
  - typed behaviour props;
  - entity-scoped undo tagged human or agent;
  - Help and Getting Started;
  - Create menu + genre templates;
  - drag-and-drop import;
  - MCP adapter + scripted playtests.

**Wave E: the big rocks**
- Engine and world:
  - mods on Luau (`.kpak`, budgets, consent);
  - the MMO path M0→M1 (persistence DB, gateway tokens, chat, 64-bit ids) then zones;
  - entity cells and frame switching for seamless space ↔ ground ↔ system;
  - data-driven planets from DokuQuest gen (seed tree, layer stacks, biomes, flora and creatures);
  - portals and interiors as streamed sub-levels.
- Gameplay:
  - flight and ships;
  - ship and vehicle interiors as sub-frame physics worlds;
  - procedural and secondary animation.
- Visuals:
  - FFT ocean near field;
  - volumetric fog;
  - GPU-driven culling.

**Principles kept throughout**
- No loading screens: everything streams with per-frame budgets and readiness holds.
- Full controller support.
- No hunger mechanic in survival kits.
- Port algorithms, not other engines' object frameworks.
- Every port is recorded in `third_party/NOTICES.md`.
