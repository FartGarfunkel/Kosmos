// clouds_comp.glsl: lays the (smaller, temporally smoothed) cloud layer over the full-size picture after post.glsl
// has drawn sky, sea and atmosphere (engine/vfx_clouds.cpp), and adds the weather's haze (rain, snow, dust storms).
// Blend ONE, SRC_ALPHA: the cloud's light is added, the scene behind dimmed by what the cloud leaves. A surface in
// front of the cloud keeps it hidden (per full-size pixel, from the depth buffer). Ported in spirit from DokuQuest's
// clouds_comp.glsl (the owner's), which did the same with a depth test.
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
layout(binding = 0) uniform sampler2D uCloud;
layout(binding = 1) uniform sampler2D uCloudD;
layout(binding = 2) uniform sampler2D uDepth;
uniform int uClouds;        // 0: haze only
uniform vec2 uTan;
uniform float uNear;
uniform vec4 uHaze;         // rgb colour (lit), a density (1/m)
uniform float uHazeSky;     // distance the sky counts as (m)

void main() {
  float d = texture(uDepth, vUV).r;
  vec3 rdv = vec3((vUV * 2.0 - 1.0) * uTan, -1.0);
  float sceneT = d > 0.0 ? uNear / d * length(rdv) : 1e30;
  vec3 C = vec3(0.0);
  float T = 1.0, near = sceneT;
  if (uClouds != 0) {
    vec4 c = texture(uCloud, vUV);
    vec2 cd = texture(uCloudD, vUV).rg;
    if (c.a < 0.999 && cd.x > 0.0 && sceneT > cd.x * 0.97) {
      C = c.rgb;
      T = c.a;
      near = min(near, cd.y);
    }
  }
  if (uHaze.a > 0.0) {
    float h = 1.0 - exp(-min(near, uHazeSky) * uHaze.a);
    C = C * (1.0 - h) + uHaze.rgb * h;
    T *= 1.0 - h;
  }
  if (T > 0.9995 && dot(C, C) < 1e-10) discard;
  outColor = vec4(C, T);
}
#endif
