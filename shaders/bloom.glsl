// bloom.glsl: physically based bloom (the downsample/upsample chain of Jimenez, "Next generation post processing in
// Call of Duty: Advanced Warfare"). Down: a 13-tap filter per level (the first level weights its 4 groups by
// 1/(1+luma), the Karis average, so a single blazing pixel cannot flicker). Up: a 3x3 tent added into the next
// bigger level. No threshold: everything blooms a little, brighter things more, like a real lens.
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
layout(binding = 0) uniform sampler2D uSrc;
uniform vec2 uSrcTexel;   // 1 / source size
uniform int uMode;        // 0 first downsample (Karis), 1 downsample, 2 upsample
uniform float uRadius;    // upsample tent radius, source texels

vec3 s(vec2 o) { return texture(uSrc, vUV + o * uSrcTexel).rgb; }
float karis(vec3 c) { return 1.0 / (1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722))); }

void main() {
  if (uMode == 2) {
    float r = uRadius;
    vec3 c = s(vec2(0)) * 4.0;
    c += (s(vec2(-r, 0)) + s(vec2(r, 0)) + s(vec2(0, -r)) + s(vec2(0, r))) * 2.0;
    c += s(vec2(-r, -r)) + s(vec2(r, -r)) + s(vec2(-r, r)) + s(vec2(r, r));
    outColor = vec4(c / 16.0, 1.0);
    return;
  }
  vec3 a = s(vec2(-2, 2)), b = s(vec2(0, 2)), c = s(vec2(2, 2));
  vec3 d = s(vec2(-2, 0)), e = s(vec2(0, 0)), f = s(vec2(2, 0));
  vec3 g = s(vec2(-2, -2)), h = s(vec2(0, -2)), i = s(vec2(2, -2));
  vec3 j = s(vec2(-1, 1)), k = s(vec2(1, 1)), l = s(vec2(-1, -1)), m = s(vec2(1, -1));
  vec3 col;
  if (uMode == 0) {   // 5 overlapping 2x2 groups, each weighted by its brightness (fireflies cannot dominate)
    vec3 g0 = (a + b + d + e) * 0.25, g1 = (b + c + e + f) * 0.25, g2 = (d + e + g + h) * 0.25, g3 = (e + f + h + i) * 0.25;
    vec3 g4 = (j + k + l + m) * 0.25;
    float w0 = karis(g0) * 0.125, w1 = karis(g1) * 0.125, w2 = karis(g2) * 0.125, w3 = karis(g3) * 0.125, w4 = karis(g4) * 0.5;
    col = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / (w0 + w1 + w2 + w3 + w4);
  } else {
    col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  }
  col = min(max(col, vec3(0.0)), vec3(60000.0));   // no NaN/inf from the scene ever reaches the chain
  outColor = vec4(col, 1.0);
}
#endif
