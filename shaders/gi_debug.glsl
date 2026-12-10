// gi_debug.glsl: the GI probes as little spheres, each lit by its own irradiance (engine/render_gi.cpp,
// render.gi debug probes). Instanced quads facing the camera; the two finest cascades. Probes switched off show red.
#include "common.glsl"
#include "lighting.glsl"
uniform mat4 uViewProj;
uniform int uCount;
#ifdef VERTEX
out vec2 vQ;
flat out ivec3 vCell;
flat out int vC;
out vec3 vCenter;
void main() {
  int P = int(uGiParams.y), n = P * P * P;
  int c = min(gl_InstanceID / n, uCount - 1), i = gl_InstanceID % n;
  ivec3 pi = ivec3(i % P, (i / P) % P, i / (P * P));
  float sp = uGiCorner[c].w * float(GI_PSTEP);
  vec3 g = uGiCorner[c].xyz + (vec3(pi) + 0.5) * sp;
  vec3 p = mat3(uGiRot) * g;
  vec2 q = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
  vec3 toCam = normalize(-p);
  vec3 rx = normalize(cross(abs(toCam.y) < 0.99 ? vec3(0, 1, 0) : vec3(1, 0, 0), toCam)), ry = cross(toCam, rx);
  float r = sp * 0.1;
  vQ = q;
  vCell = uGiCell[c].xyz + pi;
  vC = c;
  vCenter = p;
  gl_Position = uViewProj * vec4(p + (rx * q.x + ry * q.y) * r, 1.0);
}
#endif
#ifdef FRAGMENT
in vec2 vQ;
flat in ivec3 vCell;
flat in int vC;
in vec3 vCenter;
layout(location = 0) out vec4 outColor;
void main() {
  float d2 = dot(vQ, vQ);
  if (d2 > 1.0) discard;
  vec3 toCam = normalize(-vCenter);
  vec3 rx = normalize(cross(abs(toCam.y) < 0.99 ? vec3(0, 1, 0) : vec3(1, 0, 0), toCam)), ry = cross(toCam, rx);
  vec3 n = rx * vQ.x + ry * vQ.y + toCam * sqrt(1.0 - d2);   // world
  vec3 gn = transpose(mat3(uGiRot)) * n;
  vec4 E = textureLod(uGiIrr, giTexel(giBlock(vCell, vC), gn), 0.0);
  outColor = vec4(E.a < 0.0 ? vec3(1.0, 0.0, 0.0) : E.rgb, 1.0);
}
#endif
