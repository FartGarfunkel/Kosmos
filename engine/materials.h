// materials.h: material assets with custom surface shaders (render_material.cpp, editor_materials.cpp).
// A material is a file, <name>.material.json:
//   {"shader": "materials/glow.surface.glsl",          // its surface function (GLSL), relative to the project
//    "params": {"speed": 2, "edge": [1, 0.4, 0.1]},     // values for the shader's uniforms (absent: the shader's default)
//    "alphaClip": 0, "blend": false}                     // cut below this alpha; draw in the see-through pass
// MeshRenderer.material names one; the model is then drawn with pbr.glsl + that function (one GL program per shader
// file, shared by the materials that use it). Without a material, MeshRenderer's own overrides (tint, metal/rough,
// glow) are the material editor, as before; they still apply under a custom shader (they fill Surface first).
// The surface file is GLSL: `uniform`s are the parameters the Inspector shows, e.g.
//   uniform float speed = 2.0;              // [0, 10] how fast it pulses
//   uniform vec3 edge = vec3(1, 0.4, 0.1);  // colour: the glow at the edge
//   uniform sampler2D noise;                // texture: data/textures/noise.png
//   void surface(inout Surface s, SurfaceIn i) { s.emission += edge * (0.5 + 0.5 * sin(i.time * speed)); }
// (Surface / SurfaceIn: shaders/pbr.glsl.) Saving the shader or the material file reloads it at once; compile errors
// go to the Problems panel at their file and line, and the last good program keeps drawing.
#pragma once
#include "core.h"

namespace kosmos {
struct Shader;
}

namespace kosmos::matassets {

struct Param {
  std::string name, type;      // float int bool vec2 vec3 vec4 sampler2D
  json def;                    // the shader's default (number, array, bool, texture path)
  float lo = 0, hi = 0;        // "[lo, hi]" in its comment: a slider
  bool color = false;          // "colour" / "color" in its comment
  bool linear = false;         // a texture: "linear" in its comment (data, not colour)
  std::string help;            // the rest of the comment
};
struct Info {
  std::string path;            // as given (engine-root or project relative)
  std::string abs, shader, shaderAbs;
  json values = json::object(); // the file's params
  float alphaClip = 0;
  bool blend = false;
  std::vector<Param> params;   // the shader's uniforms
  std::string error;           // reading the material, or compiling its shader (first lines)
  bool compiled = false;       // its program is ready (else the model draws with the standard material)
};

u32 handle(const std::string& path);         // 0: none ("" or not a material file); cheap, call every frame
const Info* info(u32 h);
std::string resolve(const std::string& path);   // an absolute path (engine root, then project)
bool setParam(u32 h, const std::string& name, const json& v, bool save = true);   // the value now, the file if save
bool save(u32 h);
bool create(const std::string& name, const std::string& templ, std::string& outPath);   // materials/<name>.material.json + .surface.glsl
std::vector<std::string> templates();
const std::string& log();                    // the compile logs of every material ("shader ..." lines; Problems reads it)

// renderer (render_pbr.cpp)
void poll();                                 // hot reload: material files and shader files changed on disk
Shader* program(u32 h);                      // its compiled program (null: draw with the standard one)
void bind(u32 h, Shader& s, unsigned whiteTex);   // its parameters and textures into s

}  // namespace kosmos::matassets
