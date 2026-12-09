// lines.glsl: debug lines and gizmos (camera-relative positions).
uniform mat4 uViewProj;

#ifdef VERTEX
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
out vec4 vColor;
void main() {
  vColor = aColor;
  gl_Position = uViewProj * vec4(aPos, 1.0);
}
#endif

#ifdef FRAGMENT
in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() { outColor = vec4(vColor.rgb * 2.0, vColor.a); }
#endif
