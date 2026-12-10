// vfx_decal.glsl: projected box decals (engine/vfx_decals.cpp), instanced. Each decal is a box; its back faces are
// drawn (so it works with the camera inside it) and every pixel reconstructs the scene point from the depth copy,
// keeps it if it lies in the box, and paints the texture projected along the box's -Y. Surfaces turned away from
// the projection fade out. Modes: lit (albedo, lit like the terrain), multiply (soot, dirt), emissive (glowing).
#include "common.glsl"
#include "lighting.glsl"
#include "vfx_light.glsl"

struct DecalGpu {
  mat4 boxToRel;    // unit box [-1,1]^3 -> camera-relative world
  mat4 relToBox;    // camera-relative world -> box
  vec4 color;       // rgb, a = opacity (fades included)
  vec4 params;      // x texture layer, y cos(angle fade), z mode, w emissive
  vec4 uvRect;      // atlas cell: x0, y0, width, height
  vec4 up;          // xyz the box's +Y (camera-relative orientation)
  vec4 normal;      // x normal map layer (-1: relief from the texture's alpha), y strength (0: flat)
};
layout(std430, binding = 22) readonly buffer DecalBuf { DecalGpu decals[]; };
uniform mat4 uViewProj;
uniform int uBase;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
layout(binding = 0) uniform sampler2DArray uTex;
layout(binding = 1) uniform sampler2D uDepth;

#ifdef VERTEX
flat out int vIndex;
void main() {
  // 36 corners of a cube from the vertex id: 6 faces x 2 triangles
  const ivec3 F[6] = ivec3[](ivec3(0, 1, 2), ivec3(0, 1, 2), ivec3(1, 2, 0), ivec3(1, 2, 0), ivec3(2, 0, 1), ivec3(2, 0, 1));
  const vec2 Q[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
  int face = gl_VertexID / 6, k = gl_VertexID % 6;
  float s = (face & 1) == 0 ? 1.0 : -1.0;
  vec2 q = Q[k];
  if (s < 0.0) q.x = -q.x;   // keep the winding outward on both faces of an axis
  vec3 p;
  p[F[face].x] = s;
  p[F[face].y] = q.x;
  p[F[face].z] = q.y;
  vIndex = uBase + gl_InstanceID;
  gl_Position = uViewProj * (decals[vIndex].boxToRel * vec4(p, 1.0));
}
#endif

#ifdef FRAGMENT
flat in int vIndex;
layout(location = 0) out vec4 outColor;
void main() {
  DecalGpu D = decals[vIndex];
  float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
  if (d <= 0.0) discard;
  float z = uNear / d;
  vec2 ndc = gl_FragCoord.xy * uScreen.zw * 2.0 - 1.0;
  vec3 rel = uCamRot * vec3(ndc * uTan * z, -z);
  vec3 b = (D.relToBox * vec4(rel, 1.0)).xyz;
  if (any(greaterThan(abs(b), vec3(1.0)))) discard;
  vec3 N = normalize(cross(dFdx(rel), dFdy(rel)));
  if (dot(N, rel) > 0.0) N = -N;
  float facing = dot(N, D.up.xyz);
  float fade = smoothstep(D.params.y, D.params.y + 0.15, facing) * (1.0 - smoothstep(0.75, 1.0, abs(b.y)));
  vec2 uv = vec2(b.x, -b.z) * 0.5 + 0.5;
  uv = D.uvRect.xy + uv * D.uvRect.zw;
  vec4 tex = texture(uTex, vec3(uv, D.params.x));
  float a = tex.a * D.color.a * fade;
  if (a < 0.003) discard;
  vec3 albedo = tex.rgb * D.color.rgb;
  int mode = int(D.params.z);
  if (mode == 1) outColor = vec4(mix(vec3(1.0), albedo, a), 1.0);                  // blend: DST_COLOR, ZERO
  else if (mode == 2) outColor = vec4(albedo * D.params.w * a, 0.0);               // added
  else {
    // relief: the surface's tangents along the box's x and -z (the texture's u and v), the normal bent by a normal map
    // or by the slope of the texture's alpha (a bullet hole's rim, a crack's edges, the lumps of mud)
    if (D.normal.y > 0.0) {
      vec3 bx = normalize(D.boxToRel[0].xyz), bz = normalize(D.boxToRel[2].xyz);
      vec3 T = normalize(bx - N * dot(bx, N) + vec3(1e-6)), B = normalize(-bz + N * dot(bz, N) + vec3(1e-6));
      vec3 n;
      if (D.normal.x >= 0.0) {
        vec2 nt = texture(uTex, vec3(uv, D.normal.x)).rg * 2.0 - 1.0;
        n = normalize(T * nt.x * D.normal.y + B * nt.y * D.normal.y + N * sqrt(max(1.0 - dot(nt, nt), 0.0)));
      } else {
        vec2 e = D.uvRect.zw / 256.0;
        float hx = texture(uTex, vec3(uv + vec2(e.x, 0.0), D.params.x)).a - texture(uTex, vec3(uv - vec2(e.x, 0.0), D.params.x)).a;
        float hy = texture(uTex, vec3(uv + vec2(0.0, e.y), D.params.x)).a - texture(uTex, vec3(uv - vec2(0.0, e.y), D.params.x)).a;
        n = normalize(N - (T * hx + B * hy) * D.normal.y * 1.5);
      }
      if (dot(n, N) > 0.05) N = n;
    }
    vec3 lit = surfaceLight(rel, N, albedo, 0.6, gl_FragCoord.xy) + albedo * D.params.w;
    outColor = vec4(lit * a, a);                                                   // premultiplied over
  }
}
#endif
