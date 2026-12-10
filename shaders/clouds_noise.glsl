// clouds_noise.glsl: the tiling 3D noise volumes the volumetric clouds are cut from (engine/vfx_clouds.cpp), built
// once on the GPU. Same recipe as DokuQuest's clouds_volume.cpp (the owner's), at a higher resolution:
//   SHAPE  128^3: R big billows (value noise under inverted cell noise, "Perlin-Worley"), G/B/A cell-noise octaves
//   DETAIL  32^3: R/G/B finer cell-noise octaves that eat the edges into wisps
#include "common.glsl"

#ifdef COMPUTE
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rgba8, binding = 0) uniform writeonly image3D uOut;
uniform int uSize;

float hf(uvec3 c, uint seed) {
  uint h = c.x * 73856093u ^ c.y * 19349663u ^ c.z * 83492791u ^ seed * 2654435761u;
  h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
  return float(h & 0xFFFFFFu) / 16777215.0;
}
// cell noise repeating every `cells` cells over the unit cube: distance to the nearest point (one per cell)
float worley(vec3 p, int cells, uint seed) {
  vec3 q = p * float(cells);
  ivec3 i = ivec3(floor(q));
  float best = 9.0;
  for (int dz = -1; dz <= 1; dz++)
    for (int dy = -1; dy <= 1; dy++)
      for (int dx = -1; dx <= 1; dx++) {
        ivec3 c = i + ivec3(dx, dy, dz);
        uvec3 w = uvec3((c % cells + cells) % cells);
        vec3 o = vec3(hf(w, seed), hf(w, seed * 747796405u + 1u), hf(w, seed * 2891336453u + 7u));
        vec3 d = vec3(c) + o - q;
        best = min(best, dot(d, d));
      }
  return min(1.0, sqrt(best));
}
// value noise repeating every `cells` lattice steps
float pvalue(vec3 p, int cells, uint seed) {
  vec3 q = p * float(cells);
  ivec3 i = ivec3(floor(q));
  vec3 f = fract(q);
  f = f * f * (3.0 - 2.0 * f);
  float v[8];
  for (int k = 0; k < 8; k++) {
    ivec3 c = i + ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
    v[k] = hf(uvec3((c % cells + cells) % cells), seed);
  }
  return mix(mix(mix(v[0], v[1], f.x), mix(v[2], v[3], f.x), f.y), mix(mix(v[4], v[5], f.x), mix(v[6], v[7], f.x), f.y), f.z);
}
float wfbm(vec3 p, int cells, uint seed) {
  return 1.0 - (0.6 * worley(p, cells, seed) + 0.28 * worley(p, cells * 2, seed + 1u) + 0.12 * worley(p, cells * 4, seed + 2u));
}

void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID);
  if (any(greaterThanEqual(id, ivec3(uSize)))) return;
  vec3 p = (vec3(id) + 0.5) / float(uSize);
#ifdef SHAPE
  float val = 0.5 * pvalue(p, 4, 11u) + 0.28 * pvalue(p, 8, 12u) + 0.14 * pvalue(p, 16, 13u) + 0.08 * pvalue(p, 32, 14u);
  float cell = wfbm(p, 3, 21u);
  float base = clamp((val - 0.5) * 1.3 + cell * 0.95 - 0.12, 0.0, 1.0);
  vec4 c = vec4(base, wfbm(p, 6, 31u), wfbm(p, 12, 41u), wfbm(p, 24, 51u));
#else
  vec4 c = vec4(wfbm(p, 4, 61u), wfbm(p, 8, 71u), wfbm(p, 16, 81u), 1.0);
#endif
  imageStore(uOut, id, clamp(c, 0.0, 1.0));
}
#endif
