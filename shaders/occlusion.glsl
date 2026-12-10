// occlusion.glsl: the farthest depth of every 8 x 8 pixel tile of a view's opaque depth (engine/render_occlusion.cpp).
// Reversed-Z: the smallest value is the farthest surface, so a thing whose nearest point is farther than a tile's
// farthest surface (every pixel of the tile is in front of it) is hidden there. Sky pixels (0) make a tile see through.
#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uDepth;
layout(r32f, binding = 0) uniform writeonly image2D uOut;
uniform ivec2 uSize;   // the depth's size in pixels
void main() {
  ivec2 t = ivec2(gl_GlobalInvocationID.xy);
  ivec2 o = t * 8;
  if (o.x >= uSize.x || o.y >= uSize.y) return;
  float m = 1.0;
  for (int y = 0; y < 8; y++)
    for (int x = 0; x < 8; x++) m = min(m, texelFetch(uDepth, min(o + ivec2(x, y), uSize - 1), 0).r);
  imageStore(uOut, t, vec4(m));
}
#endif
