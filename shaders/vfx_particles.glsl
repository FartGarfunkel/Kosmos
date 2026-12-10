// vfx_particles.glsl: draws every particle in one indirect draw (engine/vfx_particles.cpp): six vertices per particle,
// read from the sorted draw list (far to near). Premultiplied alpha: alpha-blended particles write their coverage,
// additive ones write 0 (blend ONE, ONE_MINUS_SRC_ALPHA does both in one pass). Curves (colour, alpha, size over
// life) come from a baked texture row per emitter; textures from the VFX texture array (flipbooks: cells of a layer).
// Soft particles fade where they meet the scene; lit ones were lit per particle in the KEYS pass.
#include "common.glsl"
#include "vfx_particle_common.glsl"
#include "atmosphere.glsl"   // aerial perspective (render_sky.cpp)

uniform mat4 uViewProj;
uniform vec3 uCamOffset;     // this view's camera - the simulating camera
uniform vec3 uCamRight, uCamUp;
uniform vec3 uPlanetCenter;  // camera-relative ("up" for flat particles)
uniform float uNear;
uniform float uCurveRows;
uniform vec2 uInvScreen;
uniform int uApOn;           // 1: the LUT atmosphere's haze lies between the eye and each particle
layout(binding = 0) uniform sampler2DArray uTex;
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 2) uniform sampler2D uCurves;

#ifdef VERTEX
layout(std430, binding = 17) readonly buffer DrawList { uint drawList[]; };
layout(std430, binding = 19) readonly buffer PLightBuf { vec4 plight[]; };
out vec4 vColor;
out vec3 vUV;
out float vViewZ;
out float vDist;
flat out float vSoft;
flat out float vAlphaBlend;

const vec2 kCorner[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
  uint pi = drawList[gl_VertexID / 6];
  vec2 c = kCorner[gl_VertexID % 6];
  Particle P = particles[pi];
  Slot s = slots[P.info.x];
  float t = clamp(P.posAge.w / P.velLife.w, 0.0, 1.0);
  float u = (t * 63.0 + 0.5) / 64.0;
  float row = s.colA.w * 2.0;
  vec4 cc = textureLod(uCurves, vec2(u, (row + 0.5) / uCurveRows), 0.0);
  float sc = textureLod(uCurves, vec2(u, (row + 1.5) / uCurveRows), 0.0).r;
  float size = uintBitsToFloat(P.info.z) * sc;
  vec2 rr = unpackHalf2x16(P.info.w);
  vec3 wp = (s.toWorld * vec4(P.posAge.xyz, 1.0)).xyz - uCamOffset;
  vec3 vel = mat3(s.toWorld) * P.velLife.xyz;
  int facing = int(s.collide.w);
  vec3 ax, ay;
  float cr = cos(rr.x), sr = sin(rr.x);
  if (facing == 1 && dot(vel, vel) > 1e-6) {   // stretched along its motion as the camera sees it
    vec3 vd = normalize(wp);
    vec3 a = vel - vd * dot(vel, vd);
    float al = length(a);
    if (al < 1e-5) a = uCamUp, al = 1.0;
    a /= al;
    ax = normalize(cross(vd, a)) * size;
    ay = a * (size + length(vel) * s.collide.z);
  } else if (facing == 2) {                    // lying across "up" (ripples, ground rings)
    vec3 up = normalize(wp - uPlanetCenter);
    vec3 tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
    vec3 ty = cross(up, tx);
    ax = (tx * cr + ty * sr) * size;
    ay = (-tx * sr + ty * cr) * size;
    wp += up * 0.02;
  } else {                                      // facing the camera, turned by its rotation
    ax = (uCamRight * cr + uCamUp * sr) * size;
    ay = (-uCamRight * sr + uCamUp * cr) * size;
  }
  vec3 pos = wp + ax * c.x + ay * c.y;
  gl_Position = uViewProj * vec4(pos, 1.0);
  vViewZ = gl_Position.w;
  vDist = length(pos);
  // flipbook: fps > 0 plays at that speed, 0 once over its life, < 0 one random frame
  float cols = max(s.flip.x, 1.0), rows = max(s.flip.y, 1.0), frames = cols * rows;
  uint seed = P.info.y;
  float fr = s.flip.z > 0.0 ? floor(mod(P.posAge.w * s.flip.z + rnd(seed) * frames, frames))
           : s.flip.z < 0.0 ? floor(rnd(seed) * frames) : min(floor(t * frames), frames - 1.0);
  vec2 cell = vec2(mod(fr, cols), rows - 1.0 - floor(fr / cols));
  vec2 uv = (c * 0.5 + 0.5 + cell) / vec2(cols, rows);
  vUV = vec3(uv, s.colB.w);
  uint cs = P.info.y * 1664525u + 1013904223u;
  vec3 base = mix(s.colA.rgb, s.colB.rgb, rnd(cs));
  vec3 col = base * cc.rgb * s.rot.w;
  if (s.rot.z > 0.5) col *= plight[pi].rgb;
  vColor = vec4(col, cc.a);
  vSoft = s.collide.y;
  vAlphaBlend = s.rot.y;
}
#endif

#ifdef FRAGMENT
in vec4 vColor;
in vec3 vUV;
in float vViewZ;
in float vDist;
flat in float vSoft;
flat in float vAlphaBlend;
layout(location = 0) out vec4 outColor;
void main() {
  vec4 tex = texture(uTex, vUV);
  float a = vColor.a * tex.a;
  if (vSoft > 0.0) {
    float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
    float sceneZ = d > 0.0 ? uNear / d : 1e30;
    a *= clamp((sceneZ - vViewZ) / vSoft, 0.0, 1.0);
  }
  a *= smoothstep(0.05, 0.35, vViewZ);   // no big blob right in the lens
  if (a < 0.002) discard;
  vec3 rgb = vColor.rgb * tex.rgb * a;
  if (uApOn != 0) {   // seen through the air: dimmed, and (blended ones) covered by the haze's own light
    vec4 ap = aerialPerspective(gl_FragCoord.xy * uInvScreen, vDist);
    rgb = rgb * (1.0 - ap.a) + (vAlphaBlend > 0.5 ? ap.rgb * a : vec3(0.0));
  }
  outColor = vec4(rgb, vAlphaBlend > 0.5 ? a : 0.0);
}
#endif
