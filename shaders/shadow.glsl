// shadow.glsl: depth only, for the sun's shadow cascades: terrain chunks, building grids and props (VoxelVertex).
// Models have their own variant (pbr.glsl, SHADOW). Depth clamp is on while this runs (casters between the cascade box
// and the sun are flattened onto the box's near face instead of being clipped away).
uniform mat4 uLightVP;
uniform mat4 uModel;   // rotation (+ scale) + camera-relative translation

#ifdef VERTEX
layout(location = 0) in vec3 aPos;
void main() { gl_Position = uLightVP * (uModel * vec4(aPos, 1.0)); }
#endif

#ifdef FRAGMENT
void main() {}
#endif
