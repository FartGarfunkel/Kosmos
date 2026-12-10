// gi_probe.glsl: one GI cascade's probes take a new look round (engine/render_gi.cpp). A workgroup per probe: each
// thread casts one ray (spherical Fibonacci directions, turned at random every update) through the voxels; a ray that
// leaves every cascade sees the sky light's cubemap. Then each of the probe's 8x8 irradiance texels (6x6 + border, the
// border repeating the octahedral neighbours so bilinear filtering wraps) averages the rays by cosine, and each
// distance texel averages their distances and squares by a sharp lobe (visibility); both blend into the history.
// A probe in a filled voxel is switched off (alpha -1). The probe grid is toroidal: a probe that now stands for another
// world cell (the cascade moved) starts its history again.
// After DDGI (Majercik et al. 2019) and RTXGI's probe blending (MIT, Copyright (c) 2019-2023 NVIDIA Corporation);
// rewritten for OpenGL compute and voxel ray marching.
#include "common.glsl"
#include "lighting.glsl"
#include "gi_trace.glsl"

#ifdef COMPUTE
layout(local_size_x = 64) in;
layout(rgba16f, binding = 0) uniform image2D uIrrImg;
layout(rg16f, binding = 1) uniform image2D uDepthImg;
layout(rgba32i, binding = 2) uniform iimage2D uStateImg;   // per probe: the world cell it holds, updates so far
uniform int uCascade;
uniform int uRays;
uniform mat3 uRayRot;
uniform float uHysteresis;
uniform float uMaxDist;

shared vec3 sRad[64];
shared vec3 sDir[64];
shared float sDist[64];
shared int sBack;
shared bool sOff;
shared bool sFresh;

vec3 fibDir(int i, int n) {
  float k = (float(i) + 0.5) / float(n);
  float phi = float(i) * 2.39996323;
  float z = 1.0 - 2.0 * k, r = sqrt(max(1.0 - z * z, 0.0));
  return vec3(r * cos(phi), r * sin(phi), z);
}
// which interior texel a border texel repeats (DDGI's border layout for 6x6 + 1)
ivec2 borderSrc(ivec2 t) {
  if ((t.x == 0 || t.x == 7) && (t.y == 0 || t.y == 7)) return ivec2(t.x == 0 ? 6 : 1, t.y == 0 ? 6 : 1);
  if (t.y == 0) return ivec2(7 - t.x, 1);
  if (t.y == 7) return ivec2(7 - t.x, 6);
  if (t.x == 0) return ivec2(1, 7 - t.y);
  if (t.x == 7) return ivec2(6, 7 - t.y);
  return t;
}

void main() {
  int c = uCascade;
  int P = int(uGiParams.y);
  ivec3 pi = ivec3(gl_WorkGroupID);
  ivec3 cell = uGiCell[c].xyz + pi;
  ivec2 blk = giBlock(cell, c);
  ivec2 stTex = blk / 8;
  uint tid = gl_LocalInvocationIndex;
  float s = uGiCorner[c].w, sp = s * float(GI_PSTEP);
  vec3 g = uGiCorner[c].xyz + (vec3(pi) + 0.5) * sp;
  if (tid == 0u) {
    ivec4 st = imageLoad(uStateImg, stTex);
    sFresh = st.xyz != cell || st.w <= 0;
    imageStore(uStateImg, stTex, ivec4(cell, sFresh ? 1 : min(st.w + 1, 1000)));
    // a probe inside something (its own voxel filled) is off
    vec3 v = (g - uGiCorner[c].xyz) / s;
    sOff = texelFetch(uGiRad, ivec3(ivec3(v) + ivec3(0, 0, 64 * c)), 0).a > 0.0;
    sBack = 0;
  }
  barrier();
  if (int(tid) < uRays && !sOff) {
    vec3 d = normalize(uRayRot * fibDir(int(tid), uRays));
    vec3 rad;
    float t;
    if (!giTrace(g, d, 1e5, rad, t)) {
      vec3 wd = mat3(uGiRot) * d;
      rad = uSkyParams.z > 0.5 ? textureLod(uSkySpec, wd, 2.0).rgb * uSkyParams.y : skyIrradiance(wd);
      t = uMaxDist * 2.0;
      sDist[tid] = -1.0;   // (sky)
    } else {
      sDist[tid] = t;
      if (dot(gGiHitN, d) > 0.1) {   // the back of a surface: this probe is inside something
        atomicAdd(sBack, 1);
        rad = vec3(0.0);
      }
    }
    float lum = dot(rad, vec3(0.2126, 0.7152, 0.0722));
    sRad[tid] = lum > 64.0 ? rad * (64.0 / lum) : rad;   // (no fireflies)
    sDir[tid] = d;
    if (sDist[tid] >= 0.0) sDist[tid] = min(t, uMaxDist);
  }
  barrier();
  if (sBack * 4 > uRays) {   // (DDGI: a quarter of its rays met back faces: inside a wall, the ground, a rock)
    imageStore(uIrrImg, blk + ivec2(int(tid) & 7, int(tid) >> 3), vec4(0.0, 0.0, 0.0, -1.0));
    imageStore(uDepthImg, blk + ivec2(int(tid) & 7, int(tid) >> 3), vec4(0.0));
    return;
  }
  ivec2 tx = ivec2(int(tid) & 7, int(tid) >> 3);
  ivec2 src = borderSrc(tx);
  vec3 tdir = giOctDecode((vec2(src - 1) + 0.5) / 6.0 * 2.0 - 1.0);
  ivec2 at = blk + tx;
  if (sOff) {
    imageStore(uIrrImg, at, vec4(0.0, 0.0, 0.0, -1.0));
    imageStore(uDepthImg, at, vec4(0.0));
    return;
  }
  vec3 irr = vec3(0.0);
  float wI = 0.0, sky = 0.0, m1 = 0.0, m2 = 0.0, wD = 0.0;
  for (int r = 0; r < uRays; r++) {
    float cs = dot(tdir, sDir[r]);
    if (cs <= 0.0) continue;
    irr += sRad[r] * cs;
    wI += cs;
    if (sDist[r] < 0.0) sky += cs;
    float dist = sDist[r] < 0.0 ? uMaxDist : sDist[r];
    float wd = pow(cs, 30.0);
    m1 += dist * wd;
    m2 += dist * dist * wd;
    wD += wd;
  }
  vec4 newI = vec4(wI > 0.0 ? irr / wI : vec3(0.0), wI > 0.0 ? sky / wI : 1.0);
  vec2 newD = wD > 0.0 ? vec2(m1, m2) / wD : vec2(uMaxDist, uMaxDist * uMaxDist);
  float h = sFresh ? 0.0 : uHysteresis;
  vec4 oldI = imageLoad(uIrrImg, at);
  vec2 oldD = imageLoad(uDepthImg, at).rg;
  if (oldI.a < 0.0) h = 0.0;   // (was off)
  // big changes come through faster (lights switched on, a wall dug away)
  float ch = length(newI.rgb - oldI.rgb) / max(max(length(oldI.rgb), length(newI.rgb)), 1e-3);
  if (ch > 0.5) h *= 0.75;
  // (polishB) small differences are the random rays' noise, not the light changing: they blend in slowly, so a still
  // scene's indirect light holds still (each update's wobble showed as flicker under the PS1 colour reduction)
  else if (ch < 0.1 && h > 0.0) h = max(h, 0.985);
  imageStore(uIrrImg, at, mix(newI, oldI, h));
  imageStore(uDepthImg, at, vec4(mix(newD, oldD, h), 0.0, 0.0));
}
#endif
