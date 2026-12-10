// gi_trace.glsl: a ray through the GI voxels (engine/render_gi.cpp; gi_inject.glsl, gi_probe.glsl). Cascades are
// stacked along z in one texture (64 voxels each); 8^3 bricks mark where anything is, so empty air is crossed a brick at
// a time. A ray starts in the finest cascade that holds it and moves to coarser ones as it leaves them.
#ifndef KOSMOS_GI_TRACE
#define KOSMOS_GI_TRACE
layout(binding = 5) uniform sampler3D uGiRad;     // rgb radiance leaving the voxel, a coverage
layout(binding = 6) uniform sampler3D uGiBrick;   // r > 0: something in the brick
#ifndef GI_TRACE_COVERAGE
layout(binding = 7) uniform sampler3D uGiNormalHit;   // the voxels' normals (GI frame): a ray that meets a surface from
vec3 gGiHitN = vec3(0.0);                             // behind started inside something (probes switch off)
#endif

// g: GI-frame metres from the camera; d unit; returns the radiance of the first filled voxel (and its distance)
bool giTrace(vec3 g, vec3 d, float maxDist, out vec3 rad, out float t) {
  int C = int(uGiParams.x);
  int c = 0;
  t = 0.0;
  rad = vec3(0.0);
  vec3 dd = mix(d, vec3(1e-7), lessThan(abs(d), vec3(1e-7)));
  vec3 inv = 1.0 / dd, st = step(vec3(0.0), dd);
  for (int it = 0; it < 320; it++) {
    if (t > maxDist || c >= C) return false;
    float s = uGiCorner[c].w;
    vec3 v = (g + d * t - uGiCorner[c].xyz) / s;
    if (any(lessThan(v, vec3(0.0))) || any(greaterThanEqual(v, vec3(64.0)))) {
      c++;
      continue;
    }
    ivec3 vi = ivec3(v);
    ivec3 bi = vi >> 3;
    if (texelFetch(uGiBrick, ivec3(bi.x, bi.y, bi.z + 8 * c), 0).r == 0.0) {   // empty brick: to its far side
      vec3 te = (vec3(bi * 8) + st * 8.0 - v) * inv;
      t += (max(min(min(te.x, te.y), te.z), 0.0) + 0.01) * s;
      continue;
    }
#ifdef GI_TRACE_COVERAGE   // (light injection: only whether it is blocked, from this frame's voxels)
    if (texelFetch(uGiAlbedo, ivec3(vi.x, vi.y, vi.z + 64 * c), 0).a > 0.0) return true;
#else
    vec4 r = texelFetch(uGiRad, ivec3(vi.x, vi.y, vi.z + 64 * c), 0);
    if (r.a > 0.0) {
      rad = r.rgb;
      gGiHitN = texelFetch(uGiNormalHit, ivec3(vi.x, vi.y, vi.z + 64 * c), 0).xyz * 2.0 - 1.0;
      return true;
    }
#endif
    vec3 te = (vec3(vi) + st - v) * inv;   // to the next voxel
    t += (max(min(min(te.x, te.y), te.z), 0.0) + 0.01) * s;
  }
  return false;
}
#endif
