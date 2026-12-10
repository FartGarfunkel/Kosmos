// sky_lut.glsl: builds the LUT atmosphere's tables (engine/render_sky.cpp), one variant per table:
//   TRANSMITTANCE  256x64   light left along a ray from a height at an angle (when the atmosphere changes)
//   MULTISCAT      32x32    light scattered many times, as a function of sun angle and height (when it changes)
//   SKYVIEW        192x108  the sky seen from the camera's height, by view angle and sun azimuth (every frame)
//   AERIAL         32^3     haze between the camera and each froxel of the view: light added, 1 - transmittance
// Ported from Wicked Engine WickedEngine/shaders/skyAtmosphere_transmittanceLutCS.hlsl,
// skyAtmosphere_multiScatteredLuminanceLutCS.hlsl, skyAtmosphere_skyViewLutCS.hlsl,
// skyAtmosphere_cameraVolumeLutCS.hlsl (MIT, Copyright (c) Turanszki Janos); after Hillaire 2020. Changes: GLSL 4.5,
// Kosmos camera frames (camera-relative world axes, rays from the view's rotation and tangents), no shadow terms.
#include "atmosphere.glsl"

#ifdef COMPUTE
#if defined(MULTISCAT)
layout(local_size_x = 1, local_size_y = 1, local_size_z = 64) in;
#elif defined(AERIAL)
layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;
#else
layout(local_size_x = 8, local_size_y = 8) in;
#endif

#ifdef AERIAL
layout(rgba16f, binding = 0) uniform writeonly image3D uOut3;
#else
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
#endif

#ifdef MULTISCAT
shared vec3 msAs1[64];
shared vec3 msL[64];
#endif

void main() {
#if defined(TRANSMITTANCE)
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(px, ivec2(TRANSMITTANCE_RES)))) return;
  vec2 uv = (vec2(px) + 0.5) / TRANSMITTANCE_RES;
  float h, vz;
  uvToTransmittanceParams(h, vz, uv);
  vec3 p = vec3(0.0, 0.0, h), d = vec3(0.0, sqrt(max(1.0 - vz * vz, 0.0)), vz);
  ScatterResult s = integrateScattering(p, d, d, vec3(1.0), 1e9, 40.0, false, false, false, false, false);
  imageStore(uOut, px, vec4(s.transmittance, 1.0));

#elif defined(MULTISCAT)
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  uint k = gl_LocalInvocationID.z;
  vec2 uv = (vec2(px) + 0.5) / MULTISCAT_RES;
  uv = vec2(fromSubUvsToUnit(uv.x, MULTISCAT_RES.x), fromSubUvsToUnit(uv.y, MULTISCAT_RES.y));
  float sunCos = uv.x * 2.0 - 1.0;
  vec3 sunDir = vec3(0.0, sqrt(clamp(1.0 - sunCos * sunCos, 0.0, 1.0)), sunCos);
  float h = aRadii.x + clamp(uv.y + PLANET_OFFSET, 0.0, 1.0) * (aRadii.y - aRadii.x - PLANET_OFFSET);
  vec3 p = vec3(0.0, 0.0, h);
  // 64 directions over the sphere (8 x 8), integrated and summed in shared memory
  float i = 0.5 + float(k / 8u), j = 0.5 + float(k % 8u);
  float theta = 2.0 * PI * i / 8.0, phi = PI * j / 8.0;
  vec3 d = vec3(cos(theta) * sin(phi), sin(theta) * sin(phi), cos(phi));
  ScatterResult s = integrateScattering(p, d, sunDir, vec3(1.0), 1e9, 20.0, false, false, false, true, true);
  const float sphereSolidAngle = 4.0 * PI;
  msAs1[k] = s.multiScatAs1 * sphereSolidAngle / 64.0;
  msL[k] = s.L * sphereSolidAngle / 64.0;
  barrier();
  for (uint w = 32u; w > 0u; w >>= 1u) {
    if (k < w) {
      msAs1[k] += msAs1[k + w];
      msL[k] += msL[k + w];
    }
    barrier();
  }
  if (k != 0u) return;
  const float isotropic = 1.0 / sphereSolidAngle;
  vec3 r = msAs1[0] * isotropic;                       // f_ms (Hillaire eq. 7)
  vec3 L = msL[0] * isotropic * (1.0 / (1.0 - min(r, vec3(0.99))));   // geometric series of all orders (eq. 10)
  imageStore(uOut, px, vec4(L, 1.0));

#elif defined(SKYVIEW)
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(px, ivec2(SKYVIEW_RES)))) return;
  vec2 uv = (vec2(px) + 0.5) / SKYVIEW_RES;
  vec3 cam = atmoCamera();
  float h = length(cam);
  float vz, lv;
  uvToSkyViewParams(vz, lv, h, uv);
  vec3 up = cam / h;
  float sunZenithCos = dot(up, aSunDir.xyz);
  vec3 sunDir = normalize(vec3(sqrt(max(1.0 - sunZenithCos * sunZenithCos, 0.0)), 0.0, sunZenithCos));
  vec3 p = vec3(0.0, 0.0, h);
  float vs = sqrt(max(1.0 - vz * vz, 0.0));
  vec3 d = vec3(vs * lv, vs * sqrt(max(1.0 - lv * lv, 0.0)), vz);
  if (!moveToTop(p, d)) {
    imageStore(uOut, px, vec4(0.0, 0.0, 0.0, 1.0));
    return;
  }
  ScatterResult s = integrateScattering(p, d, sunDir, aSun.rgb, 1e9, 30.0, true, true, true, true, false);
  imageStore(uOut, px, vec4(s.L, 1.0));

#elif defined(AERIAL)
  ivec3 px = ivec3(gl_GlobalInvocationID.xyz);
  if (any(greaterThanEqual(px, ivec3(32)))) return;
  vec2 uv = (vec2(px.xy) + 0.5) / 32.0;
  vec3 rdv = normalize(vec3((uv * 2.0 - 1.0) * aTan.xy, -1.0));
  vec3 rd = mat3(aCamRot) * rdv;
  vec3 cam = atmoCamera();
  float slice = (float(px.z) + 0.5) / AP_SLICES;
  slice *= slice;
  float tMax = slice * aGround.w;
  vec3 p = cam;
  vec3 end = p + rd * tMax;
  if (length(end) <= aRadii.x + PLANET_OFFSET) {   // under the ground: lift onto it (no dark froxels near the surface)
    end = normalize(end) * (aRadii.x + PLANET_OFFSET + 0.001);
    rd = normalize(end - p);
    tMax = length(end - p);
  }
  float tLimit = tMax;
  if (length(p) >= aRadii.y) {
    vec3 prev = p;
    if (!moveToTop(p, rd)) {
      imageStore(uOut3, px, vec4(0.0, 0.0, 0.0, 0.0));
      return;
    }
    float toAtmo = length(prev - p);
    if (tLimit < toAtmo) {
      imageStore(uOut3, px, vec4(0.0, 0.0, 0.0, 0.0));
      return;
    }
    tLimit = max(0.0, tLimit - toAtmo);
  }
  ScatterResult s = integrateScattering(p, rd, aSunDir.xyz, aSun.rgb, tLimit, max(1.0, float(px.z + 1) * 2.0), false, true, true, true, false);
  float T = dot(s.transmittance, vec3(1.0 / 3.0));
  imageStore(uOut3, px, vec4(s.L, 1.0 - T));
#endif
}
#endif
