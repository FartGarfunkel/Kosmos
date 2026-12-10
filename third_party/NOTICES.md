# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/savegame.cpp` (backup, importBackup) | DokuQuest `src/ui/worlds.cpp` (backupWorldFolder, importWorldZip) | owner's own | the owner |
| shaders/sprite.glsl (`lightNormalCompute`, normal-map unpack rotated by the item's axes) | Godot `drivers/gles3/shaders/canvas.glsl` (`light_normal_compute`, normal-map handling in the fragment stage) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `engine/kit_items.cpp` (ItemStack, items::add/remove/move/transfer/sort) | DokuQuest `src/core/itemstack.h`, `src/sim/inventory.cpp` (addToSlots, removeFrom, canMergeStacks), `src/sim/inv_ops.cpp` (slotClick, quickMove, sortGroup) | owner's own | the owner |
| `engine/kit_health.cpp` (damage pipeline, explode) | DokuQuest `src/sim/combat.cpp` (armour 3.2%/point, at most 80%; hurt handlers; knockback), `src/sim/creature_rig.cpp` (creatureBodyHit zone multipliers), `src/sim/explosion.cpp` (explode) | owner's own | the owner |
| `engine/kit_health.cpp` (`rayCapsule`) | Inigo Quilez, "Ray-capsule intersection" (iquilezles.org/articles/intersectors) | MIT | (c) Inigo Quilez |
| `engine/kit_stats.cpp` (StatLine sources, effect stacking) | DokuQuest `src/sim/gear_stats.h` (StatLine/StatSource), `src/sim/balance.h` (clamp table), `src/sim/effects.cpp` (giveEffect: a stronger running effect is kept; poison ticks) | owner's own | the owner |
| `engine/kit_crafting.cpp` (tags, matchGrid) | DokuQuest `src/sim/crafting.cpp` (tagMatch, matchGrid), `src/sim/inventory.cpp` (Bags counting) | owner's own | the owner |
| `engine/kit_ai.cpp` (perception) | DokuQuest `src/sim/effects.cpp` (hiddenFrom: invisibility narrows who notices) and creature aggro/panic ideas | owner's own | the owner |
