# Code ported from other engines
Code copied or translated from other open-source engines (not vendored as a library). Every ported piece carries a
`// Ported from <engine> <path> (<licence>, Copyright <holder>)` line above it in the Kosmos file.

| Kosmos file | From | Licence | Copyright |
|---|---|---|---|
| shaders/sprite.glsl (`lightNormalCompute`, normal-map unpack rotated by the item's axes) | Godot `drivers/gles3/shaders/canvas.glsl` (`light_normal_compute`, normal-map handling in the fragment stage) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
