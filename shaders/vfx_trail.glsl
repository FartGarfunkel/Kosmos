// vfx_trail.glsl: ribbons behind moving entities (engine/vfx_trails.cpp): a camera-facing strip through the points the
// entity left behind, narrowing and fading with age. The texture's profile across the strip (sampled down its middle
// column) gives the ribbon its soft or hard edges. Premultiplied: additive trails write alpha 0.
#include "common.glsl"

uniform mat4 uViewProj;
uniform float uLayer;
uniform float uAlphaBlend;
uniform float uNear;
layout(binding = 0) uniform sampler2DArray uTex;
layout(binding = 1) uniform sampler2D uDepth;

#ifdef VERTEX
layout(location = 0) in vec3 aPos;     // camera-relative
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
out vec2 vUV;
out vec4 vColor;
out float vZ;
void main() {
  vUV = aUV;
  vColor = aColor;
  gl_Position = uViewProj * vec4(aPos, 1.0);
  vZ = gl_Position.w;
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
in vec4 vColor;
in float vZ;
layout(location = 0) out vec4 outColor;
void main() {
  float prof = texture(uTex, vec3(0.5, vUV.y, uLayer)).a;
  float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
  float sceneZ = d > 0.0 ? uNear / d : 1e30;
  float a = vColor.a * prof * clamp((sceneZ - vZ) / 0.15, 0.0, 1.0);
  if (a < 0.002) discard;
  outColor = vec4(vColor.rgb * a, uAlphaBlend > 0.5 ? a : 0.0);
}
#endif
