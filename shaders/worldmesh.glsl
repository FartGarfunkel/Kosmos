// worldmesh.glsl: world-building batches (engine/world_render.h): scatter (grass, trees, rocks, glTF props) and spline
// meshes (roads, rivers, rails, fences). Instances come from an SSBO in a double-precision frame handed over as a
// camera-relative origin + rotation. Variants: MODEL (glTF vertex layout, base colour texture, alpha mask) and SHADOW
// (depth only, same wind and fading so shadows sway with their casters). Lit like the terrain (voxel.glsl).
#include "common.glsl"
#include "lighting.glsl"
#include "env_wind.glsl"

uniform mat4 uViewProj;
uniform vec3 uOrigin;        // the batch frame's origin, camera-relative
uniform mat3 uRot;           // the batch frame's rotation
uniform mat4 uNode;          // MODEL: the node's rest transform
uniform vec2 uFade;          // metres: instances thin out from x, gone at y
uniform vec4 uWind;          // xyz world direction, w strength (the layer's response to the wind)
uniform vec4 uWind2;         // x time, y speed, z gust, w models: full-sway height (m; 0 = 6)
uniform vec4 uWindMean;      // the environment's mean wind at the batch (xyz m/s world, w gustiness); w < 0: legacy wind
uniform vec3 uUp;            // world up at the batch
uniform vec3 uPhaseOrigin;   // the frame's position modulo a few km
uniform float uDepthPull;    // fraction of the distance to pull toward the eye (roads over the ground)
uniform int uSingle;         // no instance buffer: one instance at the origin
uniform int uHideWater;      // 1: water vertices collapse (the water pass draws them: water_surface.glsl RIVER)

struct Inst {
  vec4 posScale;   // frame position, scale
  vec4 rot;        // quaternion
  vec4 tint;       // rgb tint, a = random 0..1
};
layout(std430, binding = 10) readonly buffer InstBuf { Inst inst[]; };

vec3 qrot(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

#ifdef VERTEX
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aNormal;
#ifdef MODEL
layout(location = 3) in vec2 aUV;
#else
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec4 aColor;
layout(location = 4) in uvec2 aMatWind;
#endif
out VS {
  vec3 worldRel;
  vec3 normal;
  vec2 uv;
  vec4 color;
  vec3 local;        // frame-local position + phase origin (procedural texture coordinates)
  flat uint mat;
  flat vec4 tint;
  vec4 curClip, prevClip;   // un-jittered, for motion vectors (TAA)
} vo;

// wind: the environment's field (env_wind.glsl) at the instance: tips lean with the wind's speed along the ground, sway a
// little round that and flutter; the field's gusts roll through as waves. Every vertex of an instance samples at its
// foot (+ a little up), so a plant bends as one. Legacy (no field): a travelling wave plus gusts along uWind.
vec3 windOffset(Inst I, vec3 p, float wind, float s, float time, vec3 footRel, bool prev) {
  vec3 gp = uPhaseOrigin + I.posScale.xyz;
  float t = time * uWind2.y;
  if (uEnvOn != 0 && uWindMean.w >= 0.0) {
    vec3 at = footRel + uUp * (0.6 + I.posScale.w);
    vec4 m;
    if (!envBoxMean(at, m)) m = uWindMean;
    vec3 wv = m.xyz + (prev ? envGustPrev(at, m) : envGust(at, m)) + envSources(at);
    vec3 h = wv - uUp * dot(wv, uUp);
    float sp = length(h);
    vec3 dir = sp > 1e-4 ? h / sp : vec3(0.0);
    float wave = dot(gp, transpose(uRot) * dir) * 0.18;
    float bend = 2.2 * (1.0 - exp(-sp / 9.0)) * (0.82 + 0.18 * sin(t * (0.6 + sp * 0.08) + wave + I.tint.a * 6.2831));
    float flutter = sin(t * 3.1 + I.tint.a * 40.0 + p.y * 2.0) * 0.15 * clamp(sp / 5.0, 0.15, 1.5);
    vec3 side = normalize(cross(uUp, dir) + 1e-5);
    vec3 d = (dir * bend + side * flutter) * uWind.w * wind * I.posScale.w * 0.35 * s;
    return d - uUp * dot(d, d) * 0.4;
  }
  float wave = dot(gp, transpose(uRot) * uWind.xyz) * 0.18;   // gusts roll across the ground (frame-local)
  float gust = 0.6 + uWind2.z * (0.5 + 0.5 * sin(t * 0.37 + wave * 0.31)) * sin(t * 0.21 + wave * 0.13 + 1.7);
  float sway = (sin(t + wave + I.tint.a * 6.2831) * 0.6 + 0.4) * gust;
  float flutter = sin(t * 3.1 + I.tint.a * 40.0 + p.y * 2.0) * 0.15;
  vec3 side = normalize(cross(uUp, uWind.xyz) + 1e-5);
  vec3 d = (uWind.xyz * sway + side * flutter) * uWind.w * wind * I.posScale.w * 0.35 * s;
  return d - uUp * dot(d, d) * 0.4;
}

void main() {
  Inst I = uSingle != 0 ? Inst(vec4(0, 0, 0, 1), vec4(0, 0, 0, 1), vec4(1, 1, 1, 0.5)) : inst[gl_InstanceID];
  vec3 p = aPos, n = aNormal.xyz;
  float wind = 0.0;
#ifdef MODEL
  p = (uNode * vec4(p, 1.0)).xyz;
  n = mat3(uNode) * n;
  // glTF props sway by height above their base (trees: the crown more than the trunk); uWind2.w: the height (model
  // metres) that sways fully (worldgen layers: grass 0.5 m, trees 6 m; 0 = 6)
  wind = clamp(p.y / (uWind2.w > 0.0 ? uWind2.w : 6.0), 0.0, 1.0);
  wind *= wind;
  vo.color = vec4(1.0);
  vo.mat = 0u;
#else
  wind = float(aMatWind.y) / 255.0;
  vo.color = aColor;
  vo.mat = aMatWind.x;
#endif
  vec3 lp = I.posScale.xyz + qrot(I.rot, p * I.posScale.w);   // frame-local
  vec3 baseRel = uOrigin + uRot * I.posScale.xyz;              // the instance's foot, camera-relative
  vec3 w = uOrigin + uRot * lp;
  // distance: instances thin out by their random value and shrink into their foot (no popping)
  float keep = 1.0 - smoothstep(uFade.x, uFade.y, length(baseRel));
  float s = clamp((keep - I.tint.a * 0.98) / 0.12, 0.0, 1.0);
  w = baseRel + (w - baseRel) * s;
  vec3 wPrev = w;
  if (uWind.w > 0.0 && wind > 0.0) {
    w += windOffset(I, p, wind, s, uWind2.x, baseRel, false);
#ifndef SHADOW
    if (uJitter.z > 0.5) wPrev += windOffset(I, p, wind, s, uWind2.x - uJitter.w, baseRel, true);
#endif
  }
  w *= 1.0 - uDepthPull;
#ifndef SHADOW
  // last frame: the same point (it stands still on the ground's frame) as last frame's camera saw it
  vo.curClip = uViewProjNoJitter * vec4(w, 1.0);
  vo.prevClip = uJitter.z > 0.5 ? uPrevViewProj * vec4((uFrameReproj * vec4(wPrev, 1.0)).xyz * (1.0 - uDepthPull), 1.0) : vo.curClip;
#endif
  vo.worldRel = w;
  vo.normal = normalize(uRot * qrot(I.rot, n));
  vo.uv = aUV;
  vo.local = uPhaseOrigin + lp;
  vo.tint = I.tint;
  gl_Position = uViewProj * vec4(w, 1.0);
#ifndef MODEL
  if (uHideWater != 0 && aMatWind.x == 7u) gl_Position = vec4(0.0, 0.0, 2.0, 1.0);   // (M_WATER: zero-area, clipped)
#endif
}
#endif

#ifdef FRAGMENT
in VS {
  vec3 worldRel;
  vec3 normal;
  vec2 uv;
  vec4 color;
  vec3 local;
  flat uint mat;
  flat vec4 tint;
  vec4 curClip, prevClip;
} fi;

#ifdef SHADOW
#ifdef MODEL
layout(binding = 0) uniform sampler2D uBaseTex;
uniform vec4 uBaseColor;
uniform float uAlphaCutoff;
#endif
void main() {
#ifdef MODEL
  if (uAlphaCutoff >= 0.0 && texture(uBaseTex, fi.uv).a * uBaseColor.a < uAlphaCutoff) discard;
#endif
}
#else

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outVelocity;   // lighting.glsl (render_taa.cpp)
layout(location = 2) out vec4 outIndirect;   // lighting.glsl (render_ao.cpp)
uniform vec3 uPlanetCenter;   // camera-relative (for "up")
uniform vec3 uSkyColor;
uniform vec3 uSunColor;       // terrain convention (colour * intensity * 0.05)
uniform vec3 uSunDirW;        // toward the sun
uniform float uAmbient;
uniform float uSelected;
#ifdef MODEL
layout(binding = 0) uniform sampler2D uBaseTex;
uniform vec4 uBaseColor;
uniform float uAlphaCutoff;
uniform float uRoughness;
#endif

const uint M_COLOR = 0u, M_FOLIAGE = 1u, M_BARK = 2u, M_ROCK = 3u, M_ASPHALT = 4u, M_DIRT = 5u, M_GRAVEL = 6u, M_WATER = 7u,
           M_METAL = 8u, M_WOOD = 9u, M_CONCRETE = 10u, M_GLOW = 11u;

// procedural surfaces; rough = roughness, metal = metalness, N may be perturbed (water)
vec3 surface(uint m, vec3 base, vec3 lp, vec2 uv, inout vec3 N, out float rough, out float metal) {
  rough = 0.85;
  metal = 0.0;
  if (m == M_ASPHALT) {
    float n = fbm3(lp * 1.7), n2 = vnoise(lp * 9.0);
    vec3 c = vec3(0.075, 0.078, 0.085) * (0.8 + 0.4 * n) * (0.9 + 0.2 * n2);
    c = mix(c, vec3(0.11, 0.105, 0.10), smoothstep(0.55, 0.8, fbm3(lp * 0.25)) * 0.6);   // worn, patched
    float lanes = floor(fi.color.a * 255.0 + 0.5);
    if (lanes > 0.0) {
      float u = uv.x, aa = max(fwidth(u) * 1.2, 1e-4);
      // a band [a, b] with soft edges aa wide (smoothstep needs edge0 < edge1)
      #define BAND(x, a, b) (smoothstep((a) - aa, (a), (x)) * (1.0 - smoothstep((b), (b) + aa, (x))))
      float edge = BAND(u, 0.012, 0.035) + BAND(u, 0.965, 0.988);
      float dash = 0.0;
      for (float k = 1.0; k < 8.0; k += 1.0) {
        if (k >= lanes) break;
        float line = BAND(u, k / lanes - 0.011, k / lanes + 0.011);
        dash = max(dash, line * step(fract(uv.y / 12.0), 0.45));
      }
      float paint = clamp(edge + dash, 0.0, 1.0) * (0.75 + 0.25 * n2);
      c = mix(c, vec3(0.78, 0.76, 0.70), paint);
    }
    rough = 0.9;
    return c;
  }
  if (m == M_DIRT) {
    float n = fbm3(lp * 1.3), n2 = vnoise(lp * 7.0);
    vec3 c = mix(vec3(0.30, 0.22, 0.14), vec3(0.42, 0.33, 0.22), n) * (0.85 + 0.3 * n2);
    float rut = (1.0 - smoothstep(0.0, 0.08, abs(uv.x - 0.3))) + (1.0 - smoothstep(0.0, 0.08, abs(uv.x - 0.7)));
    return c * (1.0 - 0.25 * rut);
  }
  if (m == M_GRAVEL) {
    float n = vnoise(lp * 14.0), n2 = fbm3(lp * 2.0);
    return mix(vec3(0.33, 0.31, 0.29), vec3(0.52, 0.49, 0.45), n) * (0.85 + 0.3 * n2);
  }
  if (m == M_WATER) {
    float t = uWind2.x;
    vec2 q = vec2(uv.x * 6.0, uv.y * 0.35 - t * 0.6);
    vec3 a = vec3(q.x, q.y, t * 0.2);
    float h0 = vnoise(a), hx = vnoise(a + vec3(0.2, 0, 0)), hz = vnoise(a + vec3(0, 0.2, 0));
    vec3 T = normalize(cross(N, vec3(0.0, 0.0, 1.0)) + 1e-4), B = cross(N, T);
    N = normalize(N + (T * (h0 - hx) + B * (h0 - hz)) * 0.6);
    rough = 0.08;
    return vec3(0.02, 0.07, 0.08);
  }
  if (m == M_METAL) {
    rough = 0.35;
    metal = 1.0;
    return base * vec3(0.62, 0.62, 0.64);
  }
  if (m == M_WOOD) {
    float g = vnoise(vec3(lp.x * 0.6, lp.y * 14.0, lp.z * 0.6));
    return base * vec3(0.42, 0.30, 0.19) * (0.8 + 0.35 * g);
  }
  if (m == M_CONCRETE) return base * vec3(0.55, 0.54, 0.52) * (0.9 + 0.15 * fbm3(lp * 3.0));
  if (m == M_BARK) return base * (0.8 + 0.35 * vnoise(vec3(lp.x * 9.0, lp.y * 2.0, lp.z * 9.0)));
  if (m == M_ROCK) {
    float n = fbm3(lp * 2.3), n2 = vnoise(lp * 11.0);
    return base * (0.75 + 0.35 * n) * (0.92 + 0.16 * n2);
  }
  return base;
}

void main() {
  vec3 N = normalize(fi.normal);
  if (!gl_FrontFacing) N = -N;
  vec3 up = normalize(fi.worldRel - uPlanetCenter);
  uint m = fi.mat;
  vec3 base = fi.color.rgb * fi.tint.rgb;
#ifdef MODEL
  vec4 tex = texture(uBaseTex, fi.uv) * uBaseColor;
  if (uAlphaCutoff >= 0.0 && tex.a < uAlphaCutoff) discard;
  base = tex.rgb * fi.tint.rgb;
#endif
  float rough, metal;
  vec3 albedo = surface(m, base, fi.local, fi.uv, N, rough, metal);
#ifdef MODEL
  rough = uRoughness;
#endif
  bool foliage = m == M_FOLIAGE;
  if (foliage) N = normalize(mix(N, up, 0.45));   // soft, grassy shading (blades are thin)

  vec3 L = normalize(uSunDirW);
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunColor * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float ndl = max(dot(N, L), 0.0);
  int cascade = -1;
  float sh = day > 0.0 ? sunShadow(fi.worldRel, N, max(ndl, 0.2), cascade) : 1.0;
  float ao = foliage ? mix(0.55, 1.0, clamp(fi.color.a, 0.0, 1.0)) : 1.0;   // grass: darker at the root
  vec3 V = normalize(-fi.worldRel);
  vec3 R = reflect(-V, N);
  float NoV = max(dot(N, V), 1e-4);
  vec3 col, sunLight, ambient;
  if (metal > 0.5 || m == M_WATER) {   // shiny: GGX for the sun, the sky light's reflection
    vec3 f0 = m == M_WATER ? vec3(0.02) : albedo;
    sunLight = brdf(N, V, L, m == M_WATER ? albedo : albedo * 0.2, f0, rough, metal) * sunCol * sh;
    ambient = (m == M_WATER ? albedo : albedo * (1.0 - metal)) * skyIrradianceAt(fi.worldRel, N);
    ambient += skySpecularAt(fi.worldRel, R, rough) * envBRDF(f0, rough, NoV) * specularHorizon(R, normalize(fi.normal));
    col = sunLight + ambient;
  } else {
    sunLight = albedo * sunCol * ndl * sh * ao;
    if (foliage)   // light through blades and leaves
      sunLight += albedo * sunCol * sh * max(dot(-normalize(fi.normal), L), 0.0) * 0.35 * vec3(0.9, 1.0, 0.6);
    ambient = albedo * skyIrradianceAt(fi.worldRel, N) * ao;
    if (!foliage) ambient += skySpecularAt(fi.worldRel, R, max(rough, 0.3)) * envBRDF(vec3(0.04), max(rough, 0.3), NoV) * specularHorizon(R, N) * ao;
    col = sunLight + ambient;
  }
  int nLights;
  col += localLights(gl_FragCoord.xy, fi.worldRel, N, V, albedo, vec3(0.04), max(rough, 0.3), metal, nLights) * ao;
  if (m == M_GLOW) col += albedo * (0.6 + 2.4 * (1.0 - day)) * (0.85 + 0.15 * sin(uWind2.x * 1.7 + dot(fi.local, vec3(0.7))));   // alien light, brighter at night
  outIndirect = indirectOut(ambient, sunLight, col);
  outVelocity = vec4(motionUv(fi.curClip, fi.prevClip), 0.0, 1.0);
  int dv = uMisc.x;
  if (dv == 1) col = N * 0.5 + 0.5;
  else if (dv == 6) col = albedo;
  else if (dv == 9) col = cascadeColor(cascade) * (0.25 + 0.75 * sh) * (0.4 + 0.6 * ndl);
  else if (dv == 10) col = gGiIrr;   // (the indirect light alone: render_gi.cpp)
  else if (dv == 11) col = vec3(gGiVis);   // (its sky share)
  if (uSelected > 0.5) col += vec3(1.0, 0.6, 0.1) * 0.04 * (0.5 + 0.5 * sin(uWind2.x * 4.0));   // selected: a soft pulse
  outColor = vec4(col, 1.0);
}
#endif
#endif
