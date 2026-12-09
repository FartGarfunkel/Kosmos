// tonemap.glsl: the last HDR step: bloom mixed in, exposure (manual x eye adaptation), ACES, gamma, dither.
// Writes luma into alpha for FXAA (which runs next, on the gamma-encoded image, as it was designed for).
#include "common.glsl"

#ifdef VERTEX
out vec2 vUV;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  vUV = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uHdr;
layout(binding = 1) uniform sampler2D uBloom;
layout(std430, binding = 7) readonly buffer Exposure {
  uint hist[64];
  float exposure;
  float avgLum;
  float pad0, pad1;
};
uniform float uExposure;      // manual (or compensation on top of the automatic one)
uniform int uAuto;
uniform int uBloomOn;
uniform float uBloomStrength;
uniform float uTime;

void main() {
  vec3 col = texture(uHdr, vUV).rgb;
  if (uBloomOn != 0) col = mix(col, textureLod(uBloom, vUV, 0.0).rgb, uBloomStrength);
  col *= uExposure * (uAuto != 0 ? exposure : 1.0);
  col = acesTonemap(col);
  col = pow(col, vec3(1.0 / 2.2));
  col += (hash13(vec3(gl_FragCoord.xy, uTime)) - 0.5) / 255.0;   // dither (no banding in the sky)
  outColor = vec4(col, dot(col, vec3(0.299, 0.587, 0.114)));
}
#endif
