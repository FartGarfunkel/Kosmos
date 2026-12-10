// shadow.glsl: depth only, for the sun's shadow cascades: terrain chunks, building grids and props (VoxelVertex).
// Models have their own variant (pbr.glsl, SHADOW). Depth clamp is on while this runs (casters between the cascade box
// and the sun are flattened onto the box's near face instead of being clipped away).
// TERRAIN: chunks from the terrain arena, multi-drawn (terrain_common.glsl, render_terrain.cpp).
uniform mat4 uLightVP;
uniform mat4 uModel;   // rotation (+ scale) + camera-relative translation

#ifdef TERRAIN
#include "terrain_common.glsl"
#endif

#ifdef VERTEX
#ifdef TERRAIN
layout(location = 0) in vec4 aPosQ;
layout(location = 3) in uint aDraw;
void main() {
  TerrainDraw d = tdraw[aDraw];
  gl_Position = uLightVP * vec4(uTerrainRot * terrainLocal(aPosQ, d.origin.w) + d.origin.xyz, 1.0);
}
#else
layout(location = 0) in vec3 aPos;
void main() { gl_Position = uLightVP * (uModel * vec4(aPos, 1.0)); }
#endif
#endif

#ifdef FRAGMENT
void main() {}
#endif
