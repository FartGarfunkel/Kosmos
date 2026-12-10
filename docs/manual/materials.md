# Materials and custom shaders

Every model already has a material: the one in its glTF file. Per model in the scene, the **MeshRenderer** can change
it without any files (Inspector, group *Material override*: tint, metallic, roughness, extra glow). That stays the
quick way.

A **material asset** goes further: it is a file you share between models, with its **own surface shader**, a short
GLSL function that decides colour, roughness, metalness, glow, normal and transparency per pixel. The engine does the
rest (vertices, skinning, shadows, lights, sky light, motion vectors, TAA).

## Make one

1. Select an entity with a MeshRenderer.
2. In the Inspector, under MeshRenderer, click **New material...**, pick a name and a template:
   - `basic`: tint, roughness, metallic and a rim glow, a starting point
   - `dissolve`: the model burns away through noise, with a glowing edge
   - `stripes`: moving stripes in world space and a pulsing glow
3. **Create** writes `materials/<name>.material.json` and `materials/<name>.surface.glsl` in your project, and the
   MeshRenderer's `material` field now points at it.

To use the material on other models, drop the `.material.json` from the Assets panel on their `material` field, or
pick it with `...`.

From a terminal or an agent: `kctl material.new Lava dissolve <entity>`.

## The parameters

The shader's `uniform`s are the material's parameters. The Inspector shows a control for each one, under the
MeshRenderer. Changes show at once and are saved to the `.material.json` when you let go of the control. Ctrl+Z
undoes them, including the file change. The round arrow puts a value back to the shader's default.

The comment after a uniform decides its control:

```glsl
uniform float speed = 2.0;              // [0, 10] how fast it pulses       -> a slider from 0 to 10, with a tooltip
uniform vec3 edge = vec3(1, 0.4, 0.1);  // colour: the glow at the edge     -> a colour picker
uniform bool animate = false;           //                                  -> a checkbox
uniform sampler2D noise;                // texture: data/textures/noise.png -> a texture slot (default file)
uniform sampler2D mask;                 // texture linear                   -> a data texture (not colour)
```

Types: `float`, `int`, `bool`, `vec2`, `vec3`, `vec4`, `sampler2D`. The value after `=` is the default.

## The surface function

```glsl
void surface(inout Surface s, SurfaceIn i) {
  s.albedo *= tint;
  s.emission += edge * (0.5 + 0.5 * sin(i.time * speed));
}
```

When it runs, `s` already holds what the model's own material and the MeshRenderer's overrides give. Change what you
want:

| `s.` | meaning |
|---|---|
| `albedo` (vec3) | base colour, linear |
| `alpha` (float) | opacity. Below the material's `alphaClip`, the pixel is cut. With `"blend": true` it is see-through |
| `normal` (vec3) | shading normal, world orientation |
| `roughness`, `metallic` (float) | 0..1 |
| `emission` (vec3) | glow, linear HDR (above 1 blooms) |
| `ao` (float) | ambient occlusion |
| `unlit` (bool) | true: the colour is the albedo, no lighting |

| `i.` | meaning |
|---|---|
| `uv` | the mesh's texture coordinates |
| `worldPos` | world position (coarse far from the origin: prefer `localPos` or `cameraRel` there) |
| `localPos` | position in the model's own space (moves with it) |
| `cameraRel` | world position minus the camera's |
| `normal` | geometric normal |
| `view` | unit vector toward the camera |
| `tint` | the MeshRenderer's tint |
| `fragCoord` | pixel position on screen |
| `time` | seconds |

You can write helper functions above `surface`, and use `discard`.

## The material file

```json
{
  "shader": "lava.surface.glsl",
  "params": {"speed": 3.5, "edge": [1, 0.3, 0.05]},
  "alphaClip": 0.5,
  "blend": false
}
```

- `shader`: next to the material file, or relative to the project. Leave it out to keep the standard look.
- `params`: values for the uniforms. A missing one uses the shader's default.
- `alphaClip`: pixels with `s.alpha` below it are cut (0: none).
- `blend`: draw in the see-through pass, sorted back to front.

## Editing the shader

**Edit shader** (Inspector) opens it in the Code panel. Every save recompiles it, and so does a save from any other
editor. A compile error goes to the **Problems** panel at its line in your `.surface.glsl`. Click it to jump there.
The last version that compiled keeps drawing until the error is fixed. A model whose shader never compiled draws with
the standard material.

`kctl material.info <material or entity>` gives the compile state, the error and every parameter.
`kctl material.set <material> <param> <value>` changes one value, for example `kctl material.set Lava speed 4`.

## Limits

- Shadows use the standard shape. A surface function's cut-outs (alpha) don't cut the shadow.
- The function runs per pixel only. Vertex movement (wind, waves) is not part of it yet.
- One program per shader file. Materials sharing a file share the program, each with its own values.
