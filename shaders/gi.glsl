// gi.glsl: real-time global illumination, the lookup every lit shader does (engine/render_gi.cpp). Included by
// skylight.glsl. Irradiance probes in cascades round the camera (16^3 per cascade, cascade c spaced 2^c times the
// finest): each stores, octahedrally mapped, the light arriving from every direction (6x6 texels + a 1-texel border:
// irradiance, alpha = how much of it is sky) and the distances its rays travelled (mean, mean^2: visibility).
// A point is lit by the 8 probes round it in the finest cascade that holds it, weighted by trilinear position, by
// facing (probes behind the surface count little) and by Chebyshev visibility (a probe that cannot see the point, behind
// a wall, counts nothing), blended into the next cascade near the edge and into the sky light past the last.
// After "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields" (Majercik et al., JCGT 2019) and
// RTXGI's sampling (MIT); the probes are traced through a voxelised scene instead of hardware ray tracing.
#ifndef KOSMOS_GI
#define KOSMOS_GI

layout(std140, binding = 11) uniform GiData {
  mat4 uGiRot;          // columns: the GI frame's axes (camera-relative world)
  vec4 uGiParams;       // x cascades (0: off), y probes per axis, z intensity, w debug view
  vec4 uGiCorner[8];    // xyz cascade's min corner in GI-frame metres from the camera, w voxel size
  ivec4 uGiCell[8];     // xyz global probe cell of the corner
  vec4 uGiAtlas;        // x 1 / atlas width, y 1 / atlas height, z distance clamp factor, w bounce
};
layout(binding = 10) uniform sampler2D uGiIrr;     // irradiance atlas (rgb, a sky share; a < 0: probe inside a wall)
layout(binding = 23) uniform sampler2D uGiDepth;   // distance moments atlas

const int GI_VOX = 64;      // voxels per cascade axis
const int GI_PSTEP = 4;     // voxels per probe step

vec2 giOctEncode(vec3 n) {
  n /= abs(n.x) + abs(n.y) + abs(n.z);
  vec2 p = n.xy;
  if (n.z < 0.0) p = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
  return p;
}
vec3 giOctDecode(vec2 p) {
  vec3 n = vec3(p, 1.0 - abs(p.x) - abs(p.y));
  if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
  return normalize(n);
}
int giWrap(int v, int n) { return ((v % n) + n) % n; }
// a probe's 8x8 block in the atlases: column x + P z, row y + P cascade (toroidal: global cell modulo P)
ivec2 giBlock(ivec3 globalCell, int c) {
  int P = int(uGiParams.y);
  ivec3 s = ivec3(giWrap(globalCell.x, P), giWrap(globalCell.y, P), giWrap(globalCell.z, P));
  return ivec2(s.x + P * s.z, s.y + P * c) * 8;
}
vec2 giTexel(ivec2 block, vec3 dir) { return (vec2(block) + 1.0 + (giOctEncode(dir) * 0.5 + 0.5) * 6.0) * uGiAtlas.xy; }

// irradiance / PI (multiplies albedo, like skyIrradiance) at a camera-relative point facing n; vis = sky share.
// Returns false outside every cascade (the caller uses the sky light).
bool giCascadeSample(int c, vec3 g, vec3 n, vec3 v, out vec3 irr, out float vis) {
  float sp = uGiCorner[c].w * float(GI_PSTEP);
  vec3 q = (g - uGiCorner[c].xyz) / sp - 0.5;   // probe coordinates (probe i at i + 0.5 steps)
  ivec3 base = ivec3(floor(q));
  vec3 a = q - vec3(base);
  vec3 sum = vec3(0.0);
  float wsum = 0.0, vsum = 0.0;
  for (int k = 0; k < 8; k++) {
    ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
    ivec3 pi = clamp(base + o, ivec3(0), ivec3(int(uGiParams.y) - 1));
    vec3 pp = uGiCorner[c].xyz + (vec3(pi) + 0.5) * sp;   // the probe (GI frame)
    vec3 tri = mix(1.0 - a, a, vec3(o));
    float w = tri.x * tri.y * tri.z;
    vec3 toP = pp - g;
    float d = length(toP);
    vec3 dirP = d > 1e-4 ? toP / d : n;
    float face = (dot(dirP, n) + 1.0) * 0.5;
    w *= face * face + 0.2;
    ivec2 blk = giBlock(uGiCell[c].xyz + pi, c);
    vec4 E = textureLod(uGiIrr, giTexel(blk, n), 0.0);
    if (E.a < 0.0) continue;   // (inside a wall)
    vec2 m = textureLod(uGiDepth, giTexel(blk, -dirP), 0.0).rg;
    if (d > m.x) {   // Chebyshev: how likely the probe's rays reached this far
      float var = abs(m.y - m.x * m.x);
      float t = d - m.x;
      float ch = var / (var + t * t);
      w *= max(ch * ch * ch, 0.0);
    }
    w = max(w, 1e-6) * (w > 1e-6 ? 1.0 : 0.0);
    sum += E.rgb * w;
    vsum += E.a * w;
    wsum += w;
  }
  irr = wsum > 0.0 ? sum / wsum : vec3(0.0);
  vis = wsum > 0.0 ? vsum / wsum : 1.0;
  return wsum > 0.0;
}

float gGiVis = 1.0;   // the last lookup's sky share (sky reflections in caves: skySpecularAt)

bool giIrradiance(vec3 posRel, vec3 n, out vec3 irr) {
  irr = vec3(0.0);
  gGiVis = 1.0;
  int C = int(uGiParams.x);
  if (C <= 0) return false;
  bool inside = false;   // (in a cascade whose probes round it are all off: no light, not the sky)
  vec3 G = (transpose(mat3(uGiRot)) * posRel);
  vec3 gn = transpose(mat3(uGiRot)) * n;
  vec3 gv = normalize(-G);
  for (int c = 0; c < C; c++) {
    float s = uGiCorner[c].w, ext = s * float(GI_VOX);
    float sp = s * float(GI_PSTEP);
    // a little off the surface, toward the normal and the eye (no self-shadowing by its own voxels)
    vec3 g = G + gn * sp * 0.25 + gv * sp * 0.1;
    vec3 l = (g - uGiCorner[c].xyz) / ext;   // 0..1 in the cascade
    float edge = min(min(min(l.x, l.y), l.z), min(min(1.0 - l.x, 1.0 - l.y), 1.0 - l.z));
    if (edge < 0.55 / 16.0) continue;   // (outside its probes' span)
    inside = true;
    vec3 e0;
    float v0;
    if (!giCascadeSample(c, g, gn, gv, e0, v0)) continue;
    // the outer probe-and-a-half blends into the next cascade (or the sky light past the last)
    float b = smoothstep(0.55 / 16.0, 2.0 / 16.0, edge);
    if (b < 1.0) {
      vec3 e1 = skyIrradiance(n);
      float v1 = 1.0;
      if (c + 1 < C) {
        vec3 g1 = G + gn * sp * 0.5 + gv * sp * 0.2;
        if (!giCascadeSample(c + 1, g1, gn, gv, e1, v1)) e1 = skyIrradiance(n), v1 = 1.0;
      }
      e0 = mix(e1, e0, b);
      v0 = mix(v1, v0, b);
    }
    irr = e0 * uGiParams.z;
    gGiVis = v0;
    return true;
  }
  if (inside) gGiVis = 0.0;
  return inside;
}

#endif
