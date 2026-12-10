# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/savegame.cpp` (backup, importBackup) | DokuQuest `src/ui/worlds.cpp` (backupWorldFolder, importWorldZip) | owner's own | the owner |
| shaders/sprite.glsl (`lightNormalCompute`, normal-map unpack rotated by the item's axes) | Godot `drivers/gles3/shaders/canvas.glsl` (`light_normal_compute`, normal-map handling in the fragment stage) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `engine/net_scope.cpp` (`updatePriority`) | Torque3D `Engine/source/T3D/gameBase/gameBase.cpp` (`GameBase::getUpdatePriority`) | MIT | Copyright (c) 2012 GarageGames, LLC |
| `engine/net_predict.cpp` (`latchButtons`: trigger presses kept for the next move) | Torque3D `Engine/source/T3D/gameBase/moveList.cpp` (`MoveList::getNextMove`) | MIT | Copyright (c) 2012 GarageGames, LLC |
| `engine/net_connect.cpp` (router mapping, TCP relay, adapters/VPN, firewall, intercepts), `engine/net.cpp` (patient join, TCP race, port fallback, hello checks), `engine/net_players.cpp` | DokuQuest `src/net/portmap.cpp`, `tcp_relay.cpp`, `lan.cpp`, `client.cpp`, `server_host.cpp`, `src/launcher/server_dash.cpp` | owner's own | the owner |
| `engine/scatter.cpp` (`LinearFalloffRange`, the noise filter with falloff, `snapToGround`'s first solid-to-air crossing search) | godot_voxel `terrain/instancing/voxel_instance_generator.cpp` (`LinearFalloffRange`, noise filter, `snap_surface_points_from_generator_sdf`) | MIT | (c) 2016-2024 Marc Gilleron |
| `engine/spline.cpp` (`Spline::bake`: parallel-transport up vectors, closed-curve twist spread) | Godot `scene/resources/curve.cpp` (`Curve3D::_bake`, step 2) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `engine/anim_ik.cpp` (`twoBoneIK`: bend the mid joint about its hinge, swing the root onto the target, reference-pose hinge for straight chains) | Esoterica `Code/Engine/Animation/IK/TwoBoneIK.cpp` (`TwoBoneSolver::Solve`) | MIT | (c) 2022-2026 Bobby Anguelov and Kirill Bazhenov |
| `shaders/vfx_particles_sim.glsl` (SIM: depth-buffer collision, normal from three depth texels) | Wicked Engine `WickedEngine/shaders/emittedparticle_simulateCS.hlsl` (DEPTHCOLLISIONS) | MIT | (c) Turánszki János |
| `shaders/vfx_particle_common.glsl`, `engine/vfx_particles.cpp` (the dead list / ping-pong alive lists / counters feeding indirect dispatches scheme) | Wicked Engine `WickedEngine/shaders/emittedparticle_*` (kickoff, emit, simulate, finish) | MIT | (c) Turánszki János |
| `shaders/vfx_weather.glsl` (snow turbulence: drops circle their path by sin/cos of time) | Torque3D `Engine/source/T3D/fx/precipitation.cpp` (turbulence) | MIT | (c) 2012 GarageGames, LLC |
| `shaders/clouds_*.glsl`, `engine/vfx_clouds.cpp` (cloud density profile, noise recipe, lighting, composite) | DokuQuest `assets/shaders/clouds_vol.glsl`, `clouds_comp.glsl`, `src/render/clouds_volume.cpp` | owner's own | the owner |
| `engine/voxel_dc.cpp` (QEF / Jacobi SVD solver) | BinaryMeshFitting, `BinaryMeshFitting/qef_simd.h` (itself Nick Gildea's public-domain qef_simd), rewritten as scalar C++ | MIT | Copyright (c) 2018 John ("Lin20") |
| `engine/kit_items.cpp` (ItemStack, items::add/remove/move/transfer/sort) | DokuQuest `src/core/itemstack.h`, `src/sim/inventory.cpp` (addToSlots, removeFrom, canMergeStacks), `src/sim/inv_ops.cpp` (slotClick, quickMove, sortGroup) | owner's own | the owner |
| `engine/kit_health.cpp` (damage pipeline, explode) | DokuQuest `src/sim/combat.cpp` (armour 3.2%/point, at most 80%; hurt handlers; knockback), `src/sim/creature_rig.cpp` (creatureBodyHit zone multipliers), `src/sim/explosion.cpp` (explode) | owner's own | the owner |
| `engine/kit_health.cpp` (`rayCapsule`) | Inigo Quilez, "Ray-capsule intersection" (iquilezles.org/articles/intersectors) | MIT | (c) Inigo Quilez |
| `engine/kit_stats.cpp` (StatLine sources, effect stacking) | DokuQuest `src/sim/gear_stats.h` (StatLine/StatSource), `src/sim/balance.h` (clamp table), `src/sim/effects.cpp` (giveEffect: a stronger running effect is kept; poison ticks) | owner's own | the owner |
| `engine/kit_crafting.cpp` (tags, matchGrid) | DokuQuest `src/sim/crafting.cpp` (tagMatch, matchGrid), `src/sim/inventory.cpp` (Bags counting) | owner's own | the owner |
| `engine/kit_ai.cpp` (perception) | DokuQuest `src/sim/effects.cpp` (hiddenFrom: invisibility narrows who notices) and creature aggro/panic ideas | owner's own | the owner |
