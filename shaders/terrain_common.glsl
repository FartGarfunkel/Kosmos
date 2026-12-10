// terrain_common.glsl: terrain chunks drawn from the arena (engine/render_terrain.cpp) with multi-draw indirect.
// Each draw's row in the per-draw SSBO arrives as an instanced attribute (baseInstance), so GL 4.5 is enough.
// Vertices are 16 bytes: position in 1/1024 voxel units offset by 4 voxels, normal, material/ao/flags/palette slot.
#ifndef KOSMOS_TERRAIN_COMMON
#define KOSMOS_TERRAIN_COMMON

struct TerrainDraw {
  vec4 origin;   // xyz camera-relative chunk origin (world axes), w voxel size (metres)
  vec4 local;    // xyz chunk origin in the terrain's frame (wrapped on flat worlds), w LOD level
  vec4 fade;     // x presence (fade in: 1 = solid)
  uvec4 pal;     // x, y: the chunk's 8 palette material ids, one byte each; z, w: per octant, the presence of the
                 // finer chunks drawn inside it (bytes, /255): this one draws only where the dither is at or over it
};
layout(std430, binding = 23) readonly buffer TerrainDraws { TerrainDraw tdraw[]; };
uniform mat3 uTerrainRot;   // terrain frame -> world axes

// chunk-local position (metres) of a packed vertex
vec3 terrainLocal(vec4 q, float voxel) { return (q.xyz * (1.0 / 1024.0) - 4.0) * voxel; }
uint terrainPaletteId(uvec2 pal, int slot) { return (pal[slot >> 2] >> (8u * uint(slot & 3))) & 255u; }
// the fade-out threshold of the octant holding chunk-local voxel position v (0..32 per axis)
float terrainOctFade(uvec2 oct, vec3 v) {
  int o = int(v.x >= 16.0) | int(v.y >= 16.0) << 1 | int(v.z >= 16.0) << 2;
  return float((oct[o >> 2] >> (8u * uint(o & 3))) & 255u) / 255.0;
}

#endif
