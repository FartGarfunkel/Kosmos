# Sample models

Test content for the renderer and the asset pipeline (glTF 2.0). Taken unchanged from the Khronos Group's
[glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) repository (`Models/<name>`), each with the
`LICENSE.md` and `metadata.json` that came with it. Only CC0 / CC-BY material is kept here.

| Folder | What it tests | Licence | Attribution |
|---|---|---|---|
| `Fox/` (`Fox.gltf` + `Fox.bin` + `Texture.png`) | skinning, 3 animation clips (Survey, Walk, Run), an external texture file (texture hot reload) | model CC0-1.0; rigging, animation and glTF conversion CC-BY-4.0 | Model: PixelMannen (CC0). Rigging and animation: @tomkranis on Sketchfab (CC-BY 4.0). glTF conversion: @AsoboStudio and @scurest (CC-BY 4.0). |
| `Lantern/` (`Lantern.glb`) | PBR metallic-roughness, normal and emissive maps, node hierarchy, embedded images | CC0-1.0 | Microsoft (sbtron); Frank Galligan. |
| `BoxAnimated/` (`BoxAnimated.glb`) | node (non-skinned) animation: translation + rotation | CC-BY-4.0 | Cesium. |

CC-BY 4.0: https://creativecommons.org/licenses/by/4.0/ · CC0 1.0: https://creativecommons.org/publicdomain/zero/1.0/

Try them in the editor console (or `tools/kctl`):

```
model.spawn data/samples/Fox/Fox.gltf 0.01          # a 1.5 m fox where the camera looks (it gets an Animator)
anim.play selected Run                              # cross-fades into the Run clip
model.spawn data/samples/Lantern/Lantern.glb 0.08   # a 2 m lantern post
model.stress data/samples/Fox/Fox.gltf 1000 2 0.01  # 1000 instanced foxes
light.stress 300 25                                 # 300 coloured point lights
```
