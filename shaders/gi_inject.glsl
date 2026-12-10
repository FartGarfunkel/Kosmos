// gi_inject.glsl: the light leaving every voxel of one GI cascade (engine/render_gi.cpp), after it was voxelised:
//   albedo x (sun x its shadow + point/spot lights + last frame's probe irradiance x bounce) + emission
// The sun's shadow: the view's cascaded shadow map where it reaches, and a ray through the voxels toward the sun
// (caves, far cascades); point and spot lights cast theirs through the voxels too. Probe irradiance fed back here makes
// the bounces add up over frames (multiple bounces). Also marks the 8^3 bricks that hold anything.
// Variant BRICKS: only marks the bricks (first, so the injection's rays see them all).
#include "common.glsl"
#include "lighting.glsl"

#ifdef COMPUTE
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(binding = 0) uniform sampler3D uGiAlbedo;
layout(binding = 1) uniform sampler3D uGiNormal;
layout(binding = 2) uniform sampler3D uGiEmit;
uniform int uCascade;
#ifdef BRICKS
layout(r8, binding = 1) uniform writeonly image3D uBrickOut;
void main() {
  ivec3 v = ivec3(gl_GlobalInvocationID);
  if (texelFetch(uGiAlbedo, ivec3(v.x, v.y, v.z + 64 * uCascade), 0).a > 0.0)
    imageStore(uBrickOut, ivec3(v.x >> 3, v.y >> 3, (v.z >> 3) + 8 * uCascade), vec4(1.0));
}
#else
#define GI_TRACE_COVERAGE
#include "gi_trace.glsl"
layout(rgba16f, binding = 0) uniform writeonly image3D uRadOut;
layout(std430, binding = 12) readonly buffer GiLights { Light giLights[]; };
uniform int uLightCount;
uniform vec3 uPlanetCenter;   // camera-relative ("up")

void main() {
  ivec3 v = ivec3(gl_GlobalInvocationID);
  int c = uCascade;
  ivec3 tv = ivec3(v.x, v.y, v.z + 64 * c);
  vec4 a = texelFetch(uGiAlbedo, tv, 0);
  if (a.a == 0.0) {
    imageStore(uRadOut, tv, vec4(0.0));
    return;
  }
  float s = uGiCorner[c].w;
  mat3 R = mat3(uGiRot);
  vec3 ng = normalize(texelFetch(uGiNormal, tv, 0).xyz * 2.0 - 1.0);   // (GI frame)
  vec3 g = uGiCorner[c].xyz + (vec3(v) + 0.5) * s;   // GI frame, camera-relative
  vec3 p = R * g, n = R * ng;   // world axes, camera-relative
  vec3 albedo = a.rgb;
  vec3 light = vec3(0.0);

  // the sun
  vec3 L = uSunDirF.xyz;
  vec3 up = normalize(p - uPlanetCenter);
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  float ndl = max(dot(n, L), 0.0);
  if (ndl > 0.0 && day > 0.0) {
    vec3 sunCol = uSunRadiance.rgb * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
    int cascade;
    float sh = uSunDirF.w > 0.5 ? sunShadow(p + n * s * 0.5, n, ndl, cascade) : 1.0;
    if (sh > 0.01) {
      vec3 hr;
      float ht;
      if (giTrace(g + ng * s * 1.5, transpose(R) * L, 1e5, hr, ht)) sh = 0.0;
    }
    light += sunCol * ndl * sh;
  }
  // point and spot lights round the cascade (shadowed through the voxels)
  for (int i = 0; i < uLightCount; i++) {
    Light l = giLights[i];
    vec3 dv = l.posRange.xyz - p;
    float d = length(dv);
    if (d >= l.posRange.w) continue;
    vec3 Ll = dv / max(d, 1e-4);
    float att = lightFalloff(d, l.posRange.w) * max(dot(n, Ll), 0.0);
    if (l.colorType.w > 1.5) att *= smoothstep(l.dirCos.w, l.extra.x, dot(-Ll, l.dirCos.xyz));
    if (att <= 0.0) continue;
    vec3 hr;
    float ht;
    if (giTrace(g + ng * s * 1.5, transpose(R) * Ll, max(d - s * 2.0, 0.0), hr, ht)) continue;
    light += l.colorType.rgb * att;
  }
  // last frame's indirect light (more bounces each frame)
  vec3 e;
  if (uGiAtlas.w > 0.0 && giIrradiance(p, n, e)) light += e / max(uGiParams.z, 1e-3) * uGiAtlas.w;
  vec3 rad = albedo * light + texelFetch(uGiEmit, tv, 0).rgb;
  imageStore(uRadOut, tv, vec4(min(rad, vec3(500.0)), 1.0));
}
#endif
#endif
