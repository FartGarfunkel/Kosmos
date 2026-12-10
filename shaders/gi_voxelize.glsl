// gi_voxelize.glsl: the VOXELIZE variants of voxel.glsl and pbr.glsl (engine/render_gi.cpp) write the surface they
// shade into one GI cascade's voxels instead of the screen: drawn three times with orthographic views down x, y and z
// (no geometry stage: each triangle shows in at least one of them), at twice the voxel resolution, without attachments.
// Albedo + coverage, normal, emission; the last writer wins.
#ifndef KOSMOS_GI_VOXELIZE
#define KOSMOS_GI_VOXELIZE
layout(rgba8, binding = 0) uniform writeonly image3D uGiAlbedoOut;
layout(rgba8, binding = 1) uniform writeonly image3D uGiNormalOut;
layout(rgba16f, binding = 2) uniform writeonly image3D uGiEmitOut;
uniform mat4 uGiToVoxel;   // camera-relative position -> the cascade's voxel coordinates
uniform int uGiLayer;      // the cascade's first z slice (cascades are stacked along z)
void giVoxelWrite(vec3 posRel, vec3 albedo, vec3 emission, vec3 n) {
  vec3 v = (uGiToVoxel * vec4(posRel, 1.0)).xyz;
  ivec3 c = ivec3(floor(v));
  if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(64)))) return;
  c.z += uGiLayer;
  imageStore(uGiAlbedoOut, c, vec4(clamp(albedo, 0.0, 1.0), 1.0));
  imageStore(uGiNormalOut, c, vec4(normalize(mat3(uGiToVoxel) * n) * 0.5 + 0.5, 1.0));
  imageStore(uGiEmitOut, c, vec4(min(emission, vec3(1000.0)), 1.0));
}
#endif
