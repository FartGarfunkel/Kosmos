// lighting.glsl: what every lit surface shares (terrain, grids, props, models): the per-view FrameData block, the sun's
// cascaded shadow map, clustered point/spot lights and the Cook-Torrance GGX BRDF. Include after common.glsl.
// Light units follow the terrain's convention: a surface of albedo A facing a light of radiance E gets A * E (the
// BRDF is multiplied by PI), so a sunlit white wall is about 1.0 before exposure.
#ifndef KOSMOS_LIGHTING
#define KOSMOS_LIGHTING
#include "skylight.glsl"   // the sky light: skyIrradiance(n), skySpecular(r, rough) (render_sky.cpp)

// Extra outputs of opaque lit shaders drawn into the view (render_taa.cpp, render_ao.cpp); declare the ones you write:
//   layout(location = 1) out vec4 outVelocity;   rg: uv motion to last frame (only shaders that know their motion)
//   layout(location = 2) out vec4 outIndirect;   rgb: the sky light added to outColor, a: the sun's share of outColor
// Pixels that never write them get the camera's motion (planet frame) and no ambient occlusion.
float lumaOf(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec4 indirectOut(vec3 ambient, vec3 sunLight, vec3 total) { return vec4(ambient, clamp(lumaOf(sunLight) / max(lumaOf(total), 1e-5), 0.0, 1.0)); }

layout(std140, binding = 1) uniform FrameData {
  mat4 uShadowVP[4];      // camera-relative world -> cascade clip space
  vec4 uCascadeSplits;    // view depth where each cascade ends
  vec4 uCascadeTexel;     // world size of one shadow texel per cascade
  vec4 uCamFwd;           // xyz camera forward, w near
  vec4 uSunDirF;          // xyz toward the sun (from the camera), w 1 = shadows on
  vec4 uSunRadiance;      // rgb (0 without a sun)
  vec4 uClusterParams;    // x cluster near, y log(far/near), z bias scale, w shadow distance
  ivec4 uClusterDims;     // x, y, z, w = directional light count
  ivec4 uMisc;            // x debug view, y shadow resolution, z light count, w 1 = orthographic camera (clusters)
  vec4 uScreen;           // w, h, 1/w, 1/h
  vec4 uShadowParams;     // x PCF radius (texels), y 1/res, z fade start, w filter (0 3x3 PCF, 1 Vogel disk)
  mat4 uPrevViewProj;     // motion vectors (render_taa.cpp): previous camera-relative world -> previous clip
  mat4 uViewProjNoJitter; // this frame's, without the TAA jitter
  mat4 uFrameReproj;      // camera-relative now -> last frame's camera-relative, for things still on the ground
  vec4 uJitter;           // xy jitter (ndc), z 1 = write motion vectors, w scene seconds since last frame
};
// motion to last frame in uv (prev - now), from both un-jittered clip positions
vec2 motionUv(vec4 curClip, vec4 prevClip) {
  return (prevClip.xy / max(prevClip.w, 1e-6) - curClip.xy / max(curClip.w, 1e-6)) * 0.5;
}

struct Light {
  vec4 posRange;          // camera-relative position, range
  vec4 colorType;         // rgb colour * intensity, w type: 0 directional, 1 point, 2 spot
  vec4 dirCos;            // direction the light shines, cos(outer cone)
  vec4 extra;             // x cos(inner cone), y first shadow tile (-1 none; a point light has six), z texel size per metre
};
layout(std430, binding = 1) readonly buffer LightBuf { Light lights[]; };
layout(std430, binding = 2) readonly buffer ClusterBuf { uvec2 clusters[]; };   // (first index, count)
layout(std430, binding = 3) readonly buffer IndexBuf { uint lightIndex[]; };
layout(binding = 8) uniform sampler2DArrayShadow uShadowMap;
// point/spot light shadows: tiles of one depth atlas (render_pbr.cpp); a point light's six follow each other (+x -x +y -y
// +z -z), a spot light has one
struct ShadowTile {
  mat4 vp;                // camera-relative world -> the tile's clip space
  vec4 rect;              // xy corner, z size (atlas uv), w one texel
};
layout(std140, binding = 9) uniform ShadowTiles { ShadowTile shadowTiles[192]; };   // (a uniform block: compute shaders
                                                                                     // that light things are at their SSBO limit)
layout(binding = 9) uniform sampler2DShadow uLightShadowAtlas;

// ---- BRDF -----------------------------------------------------------------------------------------------------------
float D_GGX(float NoH, float a) {
  float a2 = a * a;
  float f = (NoH * a2 - NoH) * NoH + 1.0;
  return a2 / (PI * f * f + 1e-7);
}
float V_SmithGGX(float NoV, float NoL, float a) {   // height-correlated visibility (includes 1/(4 NoL NoV))
  float a2 = a * a;
  float gv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
  float gl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-5);
}
vec3 F_Schlick(vec3 f0, float VoH) { return f0 + (1.0 - f0) * pow(1.0 - VoH, 5.0); }

// radiance-weighted reflection of one light; diffuse is albedo * NoL (PI folded in)
vec3 brdf(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 f0, float rough, float metal) {
  float NoL = max(dot(N, L), 0.0);
  if (NoL <= 0.0) return vec3(0.0);
  vec3 H = normalize(V + L);
  float NoV = max(dot(N, V), 1e-4), NoH = max(dot(N, H), 0.0), VoH = max(dot(V, H), 0.0);
  float a = max(rough * rough, 0.002);
  vec3 F = F_Schlick(f0, VoH);
  vec3 spec = D_GGX(NoH, a) * V_SmithGGX(NoV, NoL, a) * F;
  vec3 kd = (1.0 - F) * (1.0 - metal);
  return (kd * albedo + PI * spec) * NoL;
}
// split-sum environment BRDF, analytic fit (Karis, "Physically based shading on mobile")
vec3 envBRDF(vec3 f0, float rough, float NoV) {
  const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
  const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
  vec4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
  vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
  return f0 * AB.x + AB.y;
}

// ---- sun shadows ----------------------------------------------------------------------------------------------------
// The first cascade whose box holds the point (boxes are spheres round frustum slices, so this picks the sharpest).
// Normal offset (scaled by the cascade's texel size and the grazing angle) + a small depth bias keep acne away.
float sunShadow(vec3 posRel, vec3 N, float NoL, out int cascade) {
  cascade = -1;
  if (uSunDirF.w < 0.5) return 1.0;
  float viewDepth = dot(posRel, uCamFwd.xyz);
  if (viewDepth > uClusterParams.w) return 1.0;
  float bias = uClusterParams.z;
  vec3 sc;
  for (int c = 0; c < 4; c++) {
    float slope = clamp(1.0 - NoL, 0.0, 1.0);
    vec3 p = posRel + N * uCascadeTexel[c] * (0.6 + 1.8 * slope) * bias;
    vec4 s = uShadowVP[c] * vec4(p, 1.0);
    if (all(lessThan(abs(s.xy), vec2(0.97))) && s.z < 1.0) {
      cascade = c;
      sc = vec3(s.xy * 0.5 + 0.5, s.z - uShadowParams.y * 0.5 * bias);
      break;
    }
  }
  if (cascade < 0) return 1.0;
  float r = uShadowParams.x * uShadowParams.y;
  float sum = 0.0, sh;
  if (uShadowParams.w > 0.5) {
    // 12 bilinear taps on a Vogel (golden angle) disk, turned per pixel by interleaved gradient noise: smooth
    // penumbrae without the 3x3 grid's blocky steps (as DokuQuest's land.glsl; a temporal filter smooths the noise)
#ifdef FRAGMENT
    float a = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
#else
    float a = 0.0;
#endif
    mat2 rot = mat2(cos(a), sin(a), -sin(a), cos(a));
    for (int i = 0; i < 12; i++) {
      float th = float(i) * 2.39996323;
      vec2 o = rot * (vec2(cos(th), sin(th)) * sqrt((float(i) + 0.5) / 12.0) * 1.7);
      sum += texture(uShadowMap, vec4(sc.xy + o * r, float(cascade), sc.z));
    }
    sh = sum / 12.0;
  } else {
    // 3x3 bilinear PCF (16 texels): soft enough, no noise
    for (int y = -1; y <= 1; y++)
      for (int x = -1; x <= 1; x++) sum += texture(uShadowMap, vec4(sc.xy + vec2(x, y) * r, float(cascade), sc.z));
    sh = sum / 9.0;
  }
  // fade out toward the end of the shadow distance (no hard line where shadows stop)
  float fade = smoothstep(uShadowParams.z, uClusterParams.w, viewDepth);
  return mix(sh, 1.0, fade);
}

// ---- clustered lights -----------------------------------------------------------------------------------------------
uvec2 clusterAt(vec2 fragCoord, vec3 posRel) {
  int z;
  if (uMisc.w == 1) {   // orthographic (2D): linear slices from uClusterParams.x over uClusterParams.y metres
    z = int((dot(posRel, uCamFwd.xyz) - uClusterParams.x) / uClusterParams.y * float(uClusterDims.z));
  } else {
    float d = max(dot(posRel, uCamFwd.xyz), uClusterParams.x);
    z = int(log(d / uClusterParams.x) / uClusterParams.y * float(uClusterDims.z));
  }
  z = clamp(z, 0, uClusterDims.z - 1);
  ivec2 t = clamp(ivec2(fragCoord * vec2(uClusterDims.xy) * uScreen.zw), ivec2(0), uClusterDims.xy - 1);
  return clusters[(z * uClusterDims.y + t.y) * uClusterDims.x + t.x];
}

// a point/spot light's shadow (perspective tiles of the atlas): normal offset grows with distance, as texels do. A point
// light picks the cube face its major axis points into; the 2x2 taps stay inside the tile.
float localShadow(Light l, vec3 posRel, vec3 N, float d) {
  int k = int(l.extra.y);
  vec3 L = (l.posRange.xyz - posRel) / max(d, 1e-4);
  float slope = clamp(1.0 - dot(N, L), 0.0, 1.0);
  vec3 p = posRel + N * (l.extra.z * d * (0.8 + 2.0 * slope) * uClusterParams.z);
  if (l.colorType.w < 1.5) {
    vec3 v = p - l.posRange.xyz, a = abs(v);
    k += a.x >= a.y && a.x >= a.z ? (v.x > 0.0 ? 0 : 1) : (a.y >= a.z ? (v.y > 0.0 ? 2 : 3) : (v.z > 0.0 ? 4 : 5));
  }
  ShadowTile t = shadowTiles[k];
  vec4 s = t.vp * vec4(p, 1.0);
  if (s.w <= 0.0) return 1.0;
  s.xyz /= s.w;
  if (any(greaterThan(abs(s.xy), vec2(1.0)))) return 1.0;
  vec2 uv = t.rect.xy + (s.xy * 0.5 + 0.5) * t.rect.z;
  float r = t.rect.w;
  vec2 lo = t.rect.xy + r, hi = t.rect.xy + t.rect.z - r;
  float sum = 0.0;
  for (int y = 0; y < 2; y++)
    for (int x = 0; x < 2; x++) sum += texture(uLightShadowAtlas, vec3(clamp(uv + (vec2(x, y) - 0.5) * r, lo, hi), s.z));
  return sum * 0.25;
}

float lightFalloff(float d, float range) {   // inverse square, windowed to reach 0 at the range (no popping)
  float x = d / range;
  float w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
  return w * w / (d * d + 0.01);
}

// every point/spot light of the pixel's cluster + the directional lights; count = lights that touched the pixel
vec3 localLights(vec2 fragCoord, vec3 posRel, vec3 N, vec3 V, vec3 albedo, vec3 f0, float rough, float metal, out int count) {
  vec3 sum = vec3(0.0);
  count = 0;
  for (int i = 0; i < uClusterDims.w; i++) {
    Light l = lights[i];
    sum += brdf(N, V, -l.dirCos.xyz, albedo, f0, rough, metal) * l.colorType.rgb;
  }
  uvec2 cl = clusterAt(fragCoord, posRel);
  for (uint k = 0u; k < cl.y; k++) {
    Light l = lights[lightIndex[cl.x + k]];
    vec3 dv = l.posRange.xyz - posRel;
    float d = length(dv);
    if (d >= l.posRange.w) continue;
    vec3 L = dv / max(d, 1e-4);
    float att = lightFalloff(d, l.posRange.w);
    if (l.colorType.w > 1.5) att *= smoothstep(l.dirCos.w, l.extra.x, dot(-L, l.dirCos.xyz));
    if (att <= 0.0) continue;
    if (l.extra.y >= 0.0 && dot(N, L) > 0.0) att *= localShadow(l, posRel, N, d);
    sum += brdf(N, V, L, albedo, f0, rough, metal) * l.colorType.rgb * att;
    count++;
  }
  return sum;
}
int clusterLightCount(vec2 fragCoord, vec3 posRel) { return int(clusterAt(fragCoord, posRel).y); }

// debug colours
vec3 heatColor(float t) {   // 0 blue .. 1 red
  t = clamp(t, 0.0, 1.0);
  return clamp(vec3(1.5 - abs(4.0 * t - 3.0), 1.5 - abs(4.0 * t - 2.0), 1.5 - abs(4.0 * t - 1.0)), 0.0, 1.0);
}
vec3 cascadeColor(int c) {
  if (c == 0) return vec3(1.0, 0.25, 0.25);
  if (c == 1) return vec3(0.25, 1.0, 0.25);
  if (c == 2) return vec3(0.3, 0.45, 1.0);
  if (c == 3) return vec3(1.0, 1.0, 0.25);
  return vec3(0.5);
}

#endif
