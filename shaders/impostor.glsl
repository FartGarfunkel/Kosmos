// impostor.glsl: far models as octahedral impostors (engine/render_impostor.cpp). Ideas after Wicked Engine's
// impostors (MIT) and Ryan Brucks' octahedral impostors: a model is pictured once from 8 x 8 directions spread over the
// sphere (octahedral layout), each picture keeping colour + coverage and the normal; far away it is one camera-facing
// card that shows the picture taken from the direction nearest to where the camera looks from.
//   BAKE  the model, orthographic, into one cell of the atlas: base colour (texture x factor) + coverage, normal
//   (none) the cards, instanced: the cell for the view direction in the model's own frame, lit by the sun (its
//          shadow map) and the sky light, cut by coverage; LOD dither (lod_fade.glsl) while it swaps with the model
#include "common.glsl"
#include "lighting.glsl"
#include "lod_fade.glsl"

const float CELLS = 8.0;
// octahedral mapping of a unit direction to [-1, 1]^2 and back
vec2 octEncode(vec3 n) {
  n /= abs(n.x) + abs(n.y) + abs(n.z);
  vec2 p = n.y >= 0.0 ? n.xz : (1.0 - abs(n.zx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
  return p;
}
vec3 octDecode(vec2 p) {
  vec3 n = vec3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
  if (n.y < 0.0) n.xz = (1.0 - abs(n.zx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
  return normalize(n);
}

#ifdef BAKE
uniform mat4 uViewProj;      // model space -> this cell's clip
uniform mat4 uNode;          // node -> model
uniform vec4 uBaseColor;
uniform int uHasBase;
uniform float uCutoff;       // alpha mode mask: its cutoff (else 0)
layout(binding = 0) uniform sampler2D tBase;
#ifdef VERTEX
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aNormal;
layout(location = 3) in vec2 aUV;
out vec3 vN;
out vec2 vUV;
void main() {
  vN = mat3(uNode) * aNormal.xyz;
  vUV = aUV;
  gl_Position = uViewProj * (uNode * vec4(aPos, 1.0));
}
#endif
#ifdef FRAGMENT
in vec3 vN;
in vec2 vUV;
layout(location = 0) out vec4 outAlbedo;
layout(location = 1) out vec4 outNormal;
void main() {
  vec4 c = uBaseColor;
  if (uHasBase != 0) c *= texture(tBase, vUV);
  if (c.a < max(uCutoff, 0.02)) discard;
  vec3 n = normalize(vN);
  if (!gl_FrontFacing) n = -n;
  outAlbedo = vec4(c.rgb, 1.0);
  outNormal = vec4(n * 0.5 + 0.5, 1.0);
}
#endif
#else
struct Card {
  vec4 posSize;    // camera-relative centre of the model's bounds, radius (scaled)
  vec4 rot;        // the model's rotation (quaternion xyzw): model -> world
  vec4 fade;       // x presence (dither under), y finer one's (dither at or over); z tint brightness
};
layout(std430, binding = 27) readonly buffer CardBuf { Card cards[]; };
uniform mat4 uViewProj;
uniform vec3 uPlanetCenter;
layout(binding = 0) uniform sampler2D tAlbedo;
layout(binding = 1) uniform sampler2D tNormal;
vec3 qrot(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }
#ifdef VERTEX
out vec2 vUV;
out vec3 vRel;
flat out vec4 vQ;
flat out vec2 vFade;
void main() {
  Card c = cards[gl_InstanceID];
  vec2 corner = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
  vec3 toCam = normalize(-c.posSize.xyz);
  // the view direction in the model's frame -> its nearest cell; the card faces the camera, turned like that picture
  vec4 qi = vec4(-c.rot.xyz, c.rot.w);
  vec3 dl = qrot(qi, toCam);
  vec2 g = clamp(floor((octEncode(dl) * 0.5 + 0.5) * CELLS), 0.0, CELLS - 1.0);
  vec3 dc = octDecode((g + 0.5) / CELLS * 2.0 - 1.0);   // the cell's own direction (model frame)
  vec3 up0 = abs(dc.y) < 0.99 ? vec3(0, 1, 0) : vec3(0, 0, 1);
  vec3 rx = normalize(cross(up0, dc)), ry = cross(dc, rx);   // the bake camera's axes (model frame)
  vec3 wx = qrot(c.rot, rx), wy = qrot(c.rot, ry);
  vec3 p = c.posSize.xyz + (wx * corner.x + wy * corner.y) * c.posSize.w;
  vUV = (g + (corner * 0.5 + 0.5)) / CELLS;
  vRel = p;
  vQ = c.rot;
  vFade = c.fade.xy;
  gl_Position = uViewProj * vec4(p, 1.0);
}
#endif
#ifdef FRAGMENT
in vec2 vUV;
in vec3 vRel;
flat in vec4 vQ;
flat in vec2 vFade;
layout(location = 0) out vec4 outColor;
layout(location = 2) out vec4 outIndirect;
void main() {
  vec4 a = texture(tAlbedo, vUV);
  if (a.a < 0.5) discard;
  if ((vFade.x < 0.999 || vFade.y > 0.001) && lodFadeDiscard(gl_FragCoord.xy, vFade.x, vFade.y)) discard;
  vec3 N = normalize(qrot(vQ, texture(tNormal, vUV).xyz * 2.0 - 1.0));
  vec3 up = normalize(vRel - uPlanetCenter);
  vec3 L = uSunDirF.xyz;
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunRadiance.rgb * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float ndl = max(dot(N, L), 0.0);
  int cascade;
  float sh = ndl > 0.0 ? sunShadow(vRel, N, ndl, cascade) : 1.0;
  vec3 ambient = a.rgb * skyIrradianceAt(vRel, N);
  vec3 col = a.rgb * sunCol * ndl * sh + ambient;
  outColor = vec4(col, 1.0);
  outIndirect = indirectOut(ambient, col - ambient, col);
}
#endif
#endif
