// ui_world.glsl: a world-space UI panel (engine/ui_render.cpp). A quad at the panel's entity showing its document's
// texture (premultiplied alpha), drawn after the scene into the tonemapped view, depth-tested against the scene.
#ifdef VERTEX
uniform mat4 uMVP;     // camera-relative
uniform vec2 uHalf;    // half size in metres
out vec2 vUV;
void main() {
  vec2 c = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
  vUV = c * 0.5 + 0.5;   // the document's top edge is at +Y (texture row 1 = its first line)
  gl_Position = uMVP * vec4(c * uHalf, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
uniform sampler2D uTex;
uniform float uBrightness;
uniform float uHover;  // 1 while a player points at it
out vec4 oColor;
void main() {
  vec4 c = texture(uTex, vUV);
  c.rgb *= uBrightness;
  // a faint edge while pointed at, so players see the panel takes clicks
  vec2 e = min(vUV, 1.0 - vUV) / fwidth(vUV);
  float edge = uHover * (1.0 - smoothstep(0.0, 2.0, min(e.x, e.y)));
  oColor = c + vec4(vec3(0.35, 0.75, 1.0) * edge, edge) * (1.0 - c.a * 0.5);
}
#endif
