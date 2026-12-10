// tonemap.glsl: the last HDR step: bloom mixed in, sun rays and a lens flare (light), exposure (manual x eye
// adaptation), the tonemapper (AgX or ACES), the world's colour grade (a 32^3 LUT, render_look.cpp), vignette, gamma,
// dither. Writes luma into alpha for FXAA (which runs next, on the gamma-encoded image, as it was designed for).
// Sun rays and the flare are DokuQuest's (assets/shaders/post.glsl, the owner's), made occlusion-aware: rays are the
// sky's light near the sun smeared toward it, the flare fades with how much of the sun's disc is in view.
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
layout(binding = 2) uniform sampler3D uGrade;   // the world's look, display-referred (render_look.cpp)
layout(binding = 3) uniform sampler2D uDepth;   // (sun rays, flare: where the sky is)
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
uniform int uTonemapper;      // 0 ACES fit, 1 AgX
uniform vec4 uAgx;            // allenwp curve: contrast, toe a, slope, w
uniform int uGradeOn;
uniform float uVignette;
uniform vec4 uSun;            // xy the sun on screen (uv), z 1 when it is in or near the view, w aspect
uniform vec3 uSunTint;        // the sun's colour as it reaches the eye
uniform float uRays;          // sun ray strength (0: off)
uniform float uFlare;         // lens flare strength (0: off)

// Ported from Godot servers/rendering/renderer_rd/shaders/effects/tonemap.glsl (tonemap_agx, allenwp_curve) (MIT,
// Copyright (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur): an approximation
// of Blender's AgX (EaryChow's AgX_LUT_Gen) with the allenwp tonemapping curve.
vec3 allenwpCurve(vec3 x) {
  const float crossover = 0.18;
  const float shoulderMax = 1.0 - crossover;
  vec3 s = x - crossover;
  vec3 slopeS = uAgx.z * s;
  s = slopeS * (1.0 + s / uAgx.w) / (1.0 + slopeS / shoulderMax);
  s += crossover;
  vec3 t = pow(x, vec3(uAgx.x));
  t = t / (t + uAgx.y);
  return mix(s, t, lessThan(x, vec3(crossover)));
}
vec3 tonemapAgx(vec3 c) {
  const mat3 inset = mat3(0.544814746488245, 0.140416948464053, 0.0888104196149096, 0.373787398372697, 0.754137554567394,
                          0.178871756420858, 0.0813978551390581, 0.105445496968552, 0.732317823964232);
  const mat3 outset = mat3(1.96488741169489, -0.299313364904742, -0.164352742528393, -0.855988495690215, 1.32639796461980,
                           -0.238183969428088, -0.108898916004672, -0.0270845997150571, 1.40253671195648);
  c = inset * max(c, vec3(0.0));
  c = allenwpCurve(c);
  c = min(vec3(1.0), c);
  c = max(outset * c, vec3(0.0));
  // a touch more colour than Blender's base look (like its "Punchy" look): AgX alone greys out daylight greens
  float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
  return clamp(mix(vec3(y), c, 1.25), 0.0, 1.0);
}
vec3 srgbEncode(vec3 c) { return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThan(c, vec3(0.0031308))); }

// the sky's light near the sun, smeared out from it across the screen (geometry in the way leaves dark shafts)
vec3 sunRays(vec2 uv) {
  const int STEPS = 28;
  vec2 d = (uv - uSun.xy) / float(STEPS) * 0.9;
  vec2 p = uv;
  float decay = 1.0, total = 0.0;
  vec3 r = vec3(0.0);
  float jit = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
  p -= d * jit;
  for (int i = 0; i < STEPS; i++) {
    p -= d;
    vec2 q = clamp(p, vec2(0.001), vec2(0.999));
    float sky = textureLod(uDepth, q, 0.0).r <= 0.0 ? 1.0 : 0.0;
    vec2 s = (q - uSun.xy) * vec2(uSun.w, 1.0);
    float nearSun = exp(-dot(s, s) * 18.0);
    r += textureLod(uHdr, q, 0.0).rgb * sky * nearSun * decay;
    total += decay;
    decay *= 0.95;
  }
  return r / total;
}
// how much of the sun's disc can be seen (the sky's share round it)
float sunVisible() {
  float v = 0.0;
  for (int i = 0; i < 8; i++) {
    float a = float(i) * 0.785398;
    vec2 q = uSun.xy + vec2(cos(a) / uSun.w, sin(a)) * 0.006;
    v += textureLod(uDepth, clamp(q, vec2(0.0), vec2(1.0)), 0.0).r <= 0.0 ? 1.0 : 0.0;
  }
  float edge = smoothstep(0.0, 0.05, min(min(uSun.x, 1.0 - uSun.x), min(uSun.y, 1.0 - uSun.y)));
  return v / 8.0 * edge;
}
// DokuQuest's flare: ghosts strung along the line from the sun through the middle, and a star on the sun
vec3 lensFlare(vec2 uv, float vis) {
  vec2 axis = vec2(0.5) - uSun.xy;
  vec3 fl = vec3(0.0);
  const float POS[5] = float[5](0.42, 0.7, 1.15, 1.45, 1.85);
  const float RAD[5] = float[5](0.035, 0.07, 0.025, 0.11, 0.05);
  for (int i = 0; i < 5; i++) {
    vec2 q = uv - (uSun.xy + axis * POS[i]);
    q.x *= uSun.w;
    float r = length(q) / RAD[i];
    float disc = smoothstep(1.0, 0.75, r) * (0.55 + 0.45 * smoothstep(0.4, 1.0, r));   // brighter at the rim
    vec3 col = i == 0 ? vec3(1.0, 0.75, 0.45) : i == 1 ? vec3(0.45, 0.8, 1.0) : i == 2 ? vec3(1.0, 0.55, 0.85) : i == 3 ? vec3(0.5, 1.0, 0.6) : vec3(0.8, 0.7, 1.0);
    fl += col * disc * 0.06;
  }
  vec2 s = uv - uSun.xy;
  s.x *= uSun.w;
  float sd = length(s), ang = atan(s.y, s.x);
  fl += uSunTint * pow(max(0.0, 1.0 - sd / 0.22), 3.0) * (0.35 + 0.65 * pow(abs(cos(ang * 3.0)), 24.0)) * 0.35;
  return fl * vis;
}

void main() {
  vec3 col = texture(uHdr, vUV).rgb;
  if (uBloomOn != 0) col = mix(col, textureLod(uBloom, vUV, 0.0).rgb, uBloomStrength);
  float expo = uExposure * (uAuto != 0 ? exposure : 1.0);
  bool sunNear = uSun.z > 0.5;
  if (sunNear && uRays > 0.0) col += sunRays(vUV) * uRays;
  col *= expo;
  if (uTonemapper == 1) col = srgbEncode(tonemapAgx(col));
  else col = pow(acesTonemap(col), vec3(1.0 / 2.2));
  if (sunNear && uFlare > 0.0) col += lensFlare(vUV, sunVisible()) * uFlare;   // (on the lens: after the tonemap)
  if (uGradeOn != 0) col = textureLod(uGrade, clamp(col, 0.0, 1.0) * (31.0 / 32.0) + 0.5 / 32.0, 0.0).rgb;
  if (uVignette > 0.0) {
    vec2 q = vUV - 0.5;
    col *= 1.0 - uVignette * smoothstep(0.25, 0.85, dot(q, q) * 2.2);
  }
  col += (hash13(vec3(gl_FragCoord.xy, 0.0)) - 0.5) / 255.0;   // dither (no banding in the sky); (polishB) the same each frame: after TAA a changing one is only flicker (the retro colour reduction blew it up into steps)
  outColor = vec4(col, dot(col, vec3(0.299, 0.587, 0.114)));
}
#endif
