// retro_post.glsl: (polishA) the retro look's screen pass (engine/render_retro.cpp), after the tonemap and before the
// 2D/UI passes: the picture point-sampled at a low resolution (one sample per big pixel, no smoothing, as if it had
// been drawn at that size), distance fog toward a colour, the colour depth reduced with a 4x4 ordered (Bayer)
// dither. Drawn into a low-resolution target that is then blown up with nearest filtering.
#ifdef VERTEX
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
layout(binding = 0) uniform sampler2D uSrc;     // tonemapped picture (the view's size)
layout(binding = 1) uniform sampler2D uDepth;   // the 3D render's depth (reversed-Z: view z = near / depth)
layout(location = 0) out vec4 outColor;

uniform vec2 uLow;        // this target's size
uniform vec4 uFog;        // x start, y end (metres), z strength (0 off), w near plane
uniform vec3 uFogColor;   // sRGB
uniform vec2 uColor;      // x levels per channel (0: full depth), y dither strength

float bayer4(ivec2 p) {
  const float m[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
  return (m[(p.y & 3) * 4 + (p.x & 3)] + 0.5) / 16.0 - 0.5;
}

void main() {
  vec2 uv = gl_FragCoord.xy / uLow;   // the big pixel's centre
  vec3 c = texelFetch(uSrc, ivec2(uv * vec2(textureSize(uSrc, 0))), 0).rgb;
  if (uFog.z > 0.0) {
    float d = texelFetch(uDepth, ivec2(uv * vec2(textureSize(uDepth, 0))), 0).r;
    float z = d > 0.0 ? uFog.w / d : 1e9;   // (nothing drawn: the sky, as fogged as the far end)
    float k = clamp((z - uFog.x) / max(uFog.y - uFog.x, 1e-3), 0.0, 1.0) * uFog.z;
    c = mix(c, uFogColor, k);
  }
  if (uColor.x >= 2.0) {
    float n = uColor.x - 1.0;
    c = floor(c * n + 0.5 + bayer4(ivec2(gl_FragCoord.xy)) * uColor.y) / n;
  }
  outColor = vec4(clamp(c, 0.0, 1.0), 1.0);
}
#endif
