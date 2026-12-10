// vfx_lightning.glsl: lightning bolts (engine/vfx_lightning.cpp): camera-facing ribbons along the bolt's segments, a
// white-hot core (its width a share of the ribbon) inside a blue glow that falls off across the ribbon. Additive HDR, so
// the bolt blooms; depth-tested against the scene (no depth writes).
#include "common.glsl"

uniform mat4 uViewProj;

#ifdef VERTEX
layout(location = 0) in vec3 aPos;     // camera-relative
layout(location = 1) in vec2 aUV;      // x across the ribbon (-1..1)
layout(location = 2) in vec4 aColor;   // rgb colour * intensity, a the core's share of the half-width
out vec2 vUV;
out vec4 vColor;
void main() {
  vUV = aUV;
  vColor = aColor;
  gl_Position = uViewProj * vec4(aPos, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() {
  float x = abs(vUV.x);
  float core = 1.0 - smoothstep(vColor.a * 0.6, vColor.a * 1.4 + 0.02, x);
  float glow = exp(-x * x * 9.0) * 0.18 + exp(-x * 3.5) * 0.06;
  vec3 c = vColor.rgb * (core + glow * vec3(0.55, 0.7, 1.4));
  outColor = vec4(c, 0.0);
}
#endif
