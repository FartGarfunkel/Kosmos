// vfx_blit.glsl: copies an image file's texture into a layer of the VFX texture array (engine/vfx_render.cpp),
// turning its sRGB-encoded colour into linear light as it goes.
#ifdef VERTEX
out vec2 vUV;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  vUV = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif
#ifdef FRAGMENT
in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uSrc;
void main() {
  vec4 c = texture(uSrc, vec2(vUV.x, 1.0 - vUV.y));   // images load top row first
  outColor = vec4(pow(c.rgb, vec3(2.2)), c.a);
}
#endif
