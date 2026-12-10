// terrain_common.glsl: terrain chunks drawn from the arena (engine/render_terrain.cpp) with multi-draw indirect.
// Each draw's row in the per-draw SSBO arrives as an instanced attribute (baseInstance), so GL 4.5 is enough.
// Vertices are 16 bytes: position in 1/1024 voxel units offset by 4 voxels, normal, material/ao/flags/palette slot.
#ifndef KOSMOS_TERRAIN_COMMON
#define KOSMOS_TERRAIN_COMMON

struct TerrainDraw {
  vec4 origin;   // xyz camera-relative chunk origin (world axes), w voxel size (metres)
  vec4 local;    // xyz chunk origin in the terrain's frame (wrapped on flat worlds), w LOD level
  vec4 fade;     // x fade in (1 = solid), y fade out (0 = solid)
  uvec4 pal;     // x, y: the chunk's 8 palette material ids, one byte each
};
layout(std430, binding = 23) readonly buffer TerrainDraws { TerrainDraw tdraw[]; };
uniform mat3 uTerrainRot;   // terrain frame -> world axes

// chunk-local position (metres) of a packed vertex
vec3 terrainLocal(vec4 q, float voxel) { return (q.xyz * (1.0 / 1024.0) - 4.0) * voxel; }
uint terrainPaletteId(uvec2 pal, int slot) { return (pal[slot >> 2] >> (8u * uint(slot & 3))) & 255u; }

#endif
