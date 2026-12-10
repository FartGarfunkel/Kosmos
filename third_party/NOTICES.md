# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/savegame.cpp` (backup, importBackup) | DokuQuest `src/ui/worlds.cpp` (backupWorldFolder, importWorldZip) | owner's own | the owner |
| shaders/sprite.glsl (`lightNormalCompute`, normal-map unpack rotated by the item's axes) | Godot `drivers/gles3/shaders/canvas.glsl` (`light_normal_compute`, normal-map handling in the fragment stage) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `engine/scatter.cpp` (`LinearFalloffRange`, the noise filter with falloff, `snapToGround`'s first solid-to-air crossing search) | godot_voxel `terrain/instancing/voxel_instance_generator.cpp` (`LinearFalloffRange`, noise filter, `snap_surface_points_from_generator_sdf`) | MIT | (c) 2016-2024 Marc Gilleron |
| `engine/spline.cpp` (`Spline::bake`: parallel-transport up vectors, closed-curve twist spread) | Godot `scene/resources/curve.cpp` (`Curve3D::_bake`, step 2) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `shaders/vfx_particles_sim.glsl` (SIM: depth-buffer collision, normal from three depth texels) | Wicked Engine `WickedEngine/shaders/emittedparticle_simulateCS.hlsl` (DEPTHCOLLISIONS) | MIT | (c) Turánszki János |
| `shaders/vfx_particle_common.glsl`, `engine/vfx_particles.cpp` (the dead list / ping-pong alive lists / counters feeding indirect dispatches scheme) | Wicked Engine `WickedEngine/shaders/emittedparticle_*` (kickoff, emit, simulate, finish) | MIT | (c) Turánszki János |
| `shaders/vfx_weather.glsl` (snow turbulence: drops circle their path by sin/cos of time) | Torque3D `Engine/source/T3D/fx/precipitation.cpp` (turbulence) | MIT | (c) 2012 GarageGames, LLC |
| `shaders/clouds_*.glsl`, `engine/vfx_clouds.cpp` (cloud density profile, noise recipe, lighting, composite) | DokuQuest `assets/shaders/clouds_vol.glsl`, `clouds_comp.glsl`, `src/render/clouds_volume.cpp` | owner's own | the owner |
