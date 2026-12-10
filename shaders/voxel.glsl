// voxel.glsl: terrain chunks, building grids and props (one vertex format: VoxelVertex).
// Every pixel gets its triangle's three materials and its barycentric weights (grids and props pull their triangle's
// vertices in the vertex stage), so soil, rock and sand blend smoothly while ores keep a hard edge.
// Lit by the sun (with its cascaded shadows) and by the clustered point/spot lights (lighting.glsl).
// TERRAIN (+ LODFADE): planet and flat-world chunks from the arena (render_terrain.cpp): packed vertices, per-draw
// data in an SSBO (palette-slot weights instead, terrain_material.glsl); LODFADE dithers chunks
// in and out while the octree splits or merges (lod_fade.glsl).
#include "common.glsl"
#include "lighting.glsl"
#ifdef TERRAIN
#include "terrain_common.glsl"
#include "lod_fade.glsl"
#endif
#ifdef VOXELIZE
#include "gi_voxelize.glsl"   // (variant VOXELIZE: into the GI voxels instead of the screen, render_gi.cpp)
#endif

layout(std140, binding = 0) uniform Materials {
  vec4 matColor[64];    // rgb, a = roughness
  vec4 matColor2[64];   // rgb, a = emissive
  vec4 matParams[64];   // x = noise scale, y = ore, z = planet tint, w = hardness
};

layout(std140, binding = 7) uniform GridPalette { vec4 gridPal[256]; };   // grids with their own colours (.vox)

uniform mat4 uViewProj;
uniform mat4 uModel;          // rotation + camera-relative translation
uniform vec3 uLocalOrigin;    // chunk/grid origin in its body's local frame (for noise that sticks to the ground)
uniform vec3 uPlanetCenter;   // camera-relative (for "up")
uniform vec3 uSunDir;
uniform vec3 uSunColor;
uniform vec3 uSkyColor;
uniform float uAmbient;
uniform vec3 uPalette[5];     // grass, soil, rock, sand, snow
// Ground materials: the planet's own (ids 1-5, matParams.z 1) and biome grounds (worldgen: matParams.z = 1 + kind) paint
// alike. Returns the planet id the material behaves as (1 soil+grass, 2 rock, 3 sand, 4 snow, 5 deep rock) and the 5
// palette colours (grass, soil, rock, sand, snow) with a biome's own in place, shifted by how far the planet's palette
// is from the default one (alien worlds stay alien).
uint groundOf(uint m, out vec3 pal[5]) {
  for (int i = 0; i < 5; i++) pal[i] = uPalette[i];
  float z = matParams[m].z;
  if (z < 1.5) return m;
  uint g = uint(z + 0.5) - 1u;
  const vec3 D[5] = vec3[5](vec3(0.30, 0.42, 0.16), vec3(0.36, 0.26, 0.16), vec3(0.42, 0.40, 0.38), vec3(0.76, 0.68, 0.48), vec3(0.92, 0.94, 0.97));
  int top = g == 1u ? 0 : g == 3u ? 3 : g == 4u ? 4 : 2;
  pal[top] = clamp(matColor[m].rgb * clamp(uPalette[top] / D[top], vec3(0.3), vec3(3.0)), 0.0, 1.0);
  if (g == 1u) pal[1] = clamp(matColor2[m].rgb * clamp(uPalette[1] / D[1], vec3(0.3), vec3(3.0)), 0.0, 1.0);
  return g;
}

uniform int uDebugView;
uniform int uLevel;
uniform int uMode;            // 0 terrain, 1 grid / prop
uniform int uBlocks;          // terrain meshed as cubes: tops and sides keep their own material (grass top, soil sides)
uniform vec4 uTint;
uniform float uSelected;
uniform int uUsePalette;      // grid: voxel values index gridPal instead of the material table
#ifdef TERRAIN
uniform int uMotion;          // 1: write motion vectors (location 1)
uniform mat4 uPrevXf;         // this planet: camera-relative now -> last frame's camera-relative (render_taa.cpp)
#endif

#if defined(VERTEX) && defined(TERRAIN)
layout(location = 0) in vec4 aPosQ;   // packed position (terrain_common.glsl)
layout(location = 1) in vec4 aNormal;
layout(location = 2) in uvec4 aMat;   // material, ao, flags, palette slot
layout(location = 3) in uint aDraw;   // row in the per-draw SSBO
out TV {
  vec3 worldRel;
  vec3 localPos;
  vec3 normal;
  float ao;
  vec4 w0, w1;          // palette slot weights: one-hot here, the triangle's blend after interpolation
  vec3 fl;              // x skirt, y sharp, z crease (interpolated flags: y = 1 when every corner is sharp)
  vec3 cell;            // chunk-local position in voxels (the LOD fade's octant)
  flat uvec2 pal;
  flat uvec2 oct;       // per-octant fade thresholds
  flat float fade;
  flat int level;
  vec4 curClip, prevClip;
} vo;
void main() {
  TerrainDraw d = tdraw[aDraw];
  vec3 p = terrainLocal(aPosQ, d.origin.w);
  vec3 w = uTerrainRot * p + d.origin.xyz;
  vo.worldRel = w;
  vo.localPos = d.local.xyz + p;
  vo.normal = normalize(uTerrainRot * aNormal.xyz);
  vo.ao = float(aMat.y) / 255.0;
  uint s = aMat.w;
  vo.w0 = vec4(s == 0u, s == 1u, s == 2u, s == 3u);
  vo.w1 = vec4(s == 4u, s == 5u, s == 6u, s == 7u);
  vo.fl = vec3((aMat.z & 1u) != 0u, (aMat.z & 2u) != 0u, (aMat.z & 4u) != 0u);
  vo.cell = aPosQ.xyz * (1.0 / 1024.0) - 4.0;
  vo.pal = d.pal.xy;
  vo.oct = d.pal.zw;
  vo.fade = d.fade.x;
  vo.level = int(d.local.w);
  gl_Position = uViewProj * vec4(w, 1.0);
  vo.curClip = uViewProjNoJitter * vec4(w, 1.0);
  vo.prevClip = uPrevViewProj * (uPrevXf * vec4(w, 1.0));
}
#elif defined(VERTEX)
// grids and props: vertex pulling. Drawn without indices (glDrawArrays / glMultiDrawArrays over the index range), so
// gl_VertexID is the position in the index buffer; each vertex reads its whole triangle (VoxelVertex: 5 words) and
// hands the pixel the three materials with barycentric weights, the skirt flag and the crease normal (what a geometry
// stage used to do: none is left, for portability to Vulkan/Metal/WebGPU-class APIs).
layout(std430, binding = 8) readonly buffer VoxVerts { uint vvert[]; };   // VoxelVertex: x y z, normal 2_10_10_10, mat/ao/flags/pad
layout(std430, binding = 9) readonly buffer VoxIdx { uint vidx[]; };
out GS {
  vec3 worldRel;
  vec3 localPos;
  vec3 normal;
  float ao;
  vec3 bary;
  flat uvec3 mats;
  flat uint skirt;
} vo;
vec3 snorm10(uint p) {   // GL_INT_2_10_10_10_REV normalized: max(c / 511, -1)
  ivec3 c = ivec3(int(p << 22u), int(p << 12u), int(p << 2u)) >> 22;
  return max(vec3(c) / 511.0, vec3(-1.0));
}
void main() {
  int corner = gl_VertexID % 3, base = gl_VertexID - corner;
  vec3 wr[3], nr[3];
  uint mat[3], flags[3];
  for (int k = 0; k < 3; k++) {
    uint o = vidx[base + k] * 5u;
    vec3 pos = vec3(uintBitsToFloat(vvert[o]), uintBitsToFloat(vvert[o + 1u]), uintBitsToFloat(vvert[o + 2u]));
    uint m = vvert[o + 4u];
    wr[k] = (uModel * vec4(pos, 1.0)).xyz;
    nr[k] = normalize(mat3(uModel) * snorm10(vvert[o + 3u]));
    mat[k] = m & 255u;
    flags[k] = (m >> 16) & 255u;
    if (k == corner) {
      vo.localPos = uLocalOrigin + pos;
      vo.ao = float((m >> 8) & 255u) / 255.0;
    }
  }
  // sharp (dual-contoured) triangles touching a crease vertex (an edge or corner the QEF found) are shaded flat, so the
  // edge looks as crisp as it is; on a flat face the flat normal is the face's own, so no seam shows
  vec3 n = nr[corner];
  if (((flags[0] & flags[1] & flags[2]) & 2u) != 0u && ((flags[0] | flags[1] | flags[2]) & 4u) != 0u) {
    vec3 fn = cross(wr[1] - wr[0], wr[2] - wr[0]);
    float fl = length(fn);
    if (fl > 1e-12) {
      fn /= fl;
      if (dot(fn, nr[0] + nr[1] + nr[2]) < 0.0) fn = -fn;
      n = fn;
    }
  }
  vo.worldRel = wr[corner];
  vo.normal = n;
  vo.bary = vec3(corner == 0, corner == 1, corner == 2);
  vo.mats = uvec3(mat[0], mat[1], mat[2]);
  vo.skirt = (flags[0] | flags[1] | flags[2]) & 1u;
  gl_Position = uViewProj * vec4(wr[corner], 1.0);
}
#endif

#ifdef FRAGMENT
#ifdef TERRAIN
in TV {
  vec3 worldRel;
  vec3 localPos;
  vec3 normal;
  float ao;
  vec4 w0, w1;
  vec3 fl;
  vec3 cell;
  flat uvec2 pal;
  flat uvec2 oct;
  flat float fade;
  flat int level;
  vec4 curClip, prevClip;
} fi;
#include "terrain_material.glsl"
layout(location = 1) out vec4 outVelocity;   // (masked unless TAA wants motion: render.cpp)
#else
in GS {
  vec3 worldRel;
  vec3 localPos;
  vec3 normal;
  float ao;
  vec3 bary;
  flat uvec3 mats;
  flat uint skirt;
} fi;
#endif
layout(location = 0) out vec4 outColor;
layout(location = 2) out vec4 outIndirect;   // lighting.glsl (render_ao.cpp)

vec3 materialColor(uint m, vec3 lp, float slope) {
  vec4 p = matParams[m];
  float n = fbm3(lp / max(p.x, 0.05));
  float n2 = vnoise(lp * 3.1 / max(p.x, 0.05));
  vec3 c;
  if (p.z > 0.5) {   // planet palette (or a biome ground)
    vec3 P[5];
    uint gm = groundOf(m, P);
    vec3 rock = P[2] * (0.8 + 0.4 * n);
    if (uBlocks != 0) {    // blocks: grass only on top faces, no rock on steep sides
      if (gm == 1u) c = slope > 0.7 ? P[0] * (0.8 + 0.4 * n) : P[1] * (0.85 + 0.3 * n2);
      else if (gm == 3u) c = P[3] * (0.9 + 0.2 * n2);
      else if (gm == 4u) c = slope > 0.7 ? P[4] : P[1] * (0.85 + 0.3 * n2);
      else if (gm == 5u) c = rock * 0.6;
      else c = rock;
    } else if (gm == 1u) {  // soil: grass on gentle slopes
      float g = smoothstep(0.78, 0.9, slope + (n - 0.5) * 0.12);
      c = mix(P[1] * (0.85 + 0.3 * n2), P[0] * (0.8 + 0.4 * n), g);
      c = mix(rock, c, smoothstep(0.5, 0.68, slope));
    } else if (gm == 3u) {  // sand
      c = mix(rock, P[3] * (0.9 + 0.2 * n2), smoothstep(0.45, 0.62, slope));
    } else if (gm == 4u) {  // snow sticks to flat ground
      c = mix(rock, P[4] * (0.94 + 0.06 * n), smoothstep(0.55, 0.75, slope));
    } else if (gm == 5u) {  // deep rock
      c = rock * 0.6;
    } else c = rock;
  } else {
    c = mix(matColor[m].rgb, matColor2[m].rgb, smoothstep(0.3, 0.7, n)) * (0.9 + 0.2 * n2);
  }
  return c;
}

void main() {
#ifdef TERRAIN
#ifdef LODFADE
  if (lodFadeDiscard(gl_FragCoord.xy, fi.fade, terrainOctFade(fi.oct, fi.cell))) discard;
#endif
  vec3 N = normalize(fi.normal);
  bool isSkirt = fi.fl.x > 0.0;
  // sharp (dual-contoured) triangles touching a crease vertex are shaded flat (the face's own normal)
  if (fi.fl.y > 0.999 && fi.fl.z > 0.0) {
    vec3 fn = cross(dFdx(fi.worldRel), dFdy(fi.worldRel));
    if (dot(fn, fn) > 1e-20) {
      fn = normalize(fn);
      N = dot(fn, N) < 0.0 ? -fn : fn;
    }
  }
  if (!gl_FrontFacing && !isSkirt) N = -N;
  vec3 up = normalize(fi.worldRel - uPlanetCenter);
  float slope = dot(N, up);
  vec3 lp = fi.localPos;
  vec3 albedo;
  float emissive, rough;
  uint matId;
  terrainSurface(fi.w0, fi.w1, fi.pal, lp, N, up, slope, fi.worldRel, albedo, emissive, rough, N, matId);
  int level = fi.level;
#else
  vec3 N = normalize(fi.normal);
  // a skirt (the short wall hung off a chunk's border to hide level-of-detail seams) is shaded as the ground it hangs
  // from, whichever side shows: where one peeks out it looks like the land beside it, not a dark wall
  if (!gl_FrontFacing && fi.skirt == 0u) N = -N;
  bool isSkirt = fi.skirt != 0u;
  vec3 up = normalize(fi.worldRel - uPlanetCenter);
  float slope = dot(N, up);
  vec3 lp = fi.localPos;

  // three materials, barycentric weights; sharpen when an ore takes part
  vec3 w = fi.bary;
  bool ore = matParams[fi.mats.x].y > 0.5 || matParams[fi.mats.y].y > 0.5 || matParams[fi.mats.z].y > 0.5;
  if (ore) { w = pow(w, vec3(8.0)); }
  w /= max(w.x + w.y + w.z, 1e-5);
  vec3 albedo;
  if (uMode == 1 && fi.mats.x == 0u) albedo = uTint.rgb;   // props: tinted
  else if (uUsePalette != 0) albedo = gridPal[fi.mats.x].rgb * w.x + gridPal[fi.mats.y].rgb * w.y + gridPal[fi.mats.z].rgb * w.z;
  else albedo = materialColor(fi.mats.x, lp, slope) * w.x + materialColor(fi.mats.y, lp, slope) * w.y + materialColor(fi.mats.z, lp, slope) * w.z;
  float emissive = uUsePalette != 0 ? 0.0 : matColor2[fi.mats.x].a * w.x + matColor2[fi.mats.y].a * w.y + matColor2[fi.mats.z].a * w.z;
  float rough = matColor[fi.mats.x].a * w.x + matColor[fi.mats.y].a * w.y + matColor[fi.mats.z].a * w.z;
  uint matId = fi.mats.x;
  int level = uLevel;
#endif

#ifdef VOXELIZE   // (the surface's own normal: not turned toward the voxelising view)
  giVoxelWrite(fi.worldRel, albedo, albedo * emissive * 4.0, !gl_FrontFacing && !isSkirt ? -N : N);
  return;
#endif
  // light: sun (fades at dusk, reddens near the horizon) + the sky light (its lower half is the sunlit ground: the
  // bounce), all darkened by the mesher's AO
  vec3 L = normalize(uSunDir);
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunColor * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float ndl = max(dot(N, L), 0.0);
  int cascade = -1;
  float sh = ndl > 0.0 && day > 0.0 ? sunShadow(fi.worldRel, N, ndl, cascade) : 1.0;
  float ao = fi.ao, aoK = mix(0.35, 1.0, ao);
  vec3 V = normalize(-fi.worldRel);
  vec3 sunLight = albedo * sunCol * ndl * sh * aoK;
  vec3 ambient = albedo * skyIrradianceAt(fi.worldRel, N) * aoK;
  vec3 R = reflect(-V, N);   // (the ground is a rough dielectric: a faint sheen of sky at grazing angles)
  float rr = clamp(max(rough, 0.3), 0.0, 1.0);
  ambient += skySpecularAt(fi.worldRel, R, rr) * envBRDF(vec3(0.04), rr, max(dot(N, V), 1e-4)) * specularHorizon(R, N) * aoK;
  vec3 col = sunLight + ambient;
  col += albedo * emissive * 4.0;
  // point and spot lights of this pixel's cluster
  int nLights;
  col += localLights(gl_FragCoord.xy, fi.worldRel, N, V, albedo, vec3(0.04), rr, 0.0, nLights) * mix(0.6, 1.0, ao);
  outIndirect = indirectOut(ambient, sunLight, col);

  if (uDebugView == 1) col = N * 0.5 + 0.5;
  else if (uDebugView == 2) col = hash33(vec3(float(level) * 7.0, 3.0, 1.0)) * (0.4 + 0.6 * ndl);
  else if (uDebugView == 3) col = vec3(ao);
  else if (uDebugView == 4) col = hash33(vec3(float(matId), 1.0, 2.0)) * (0.5 + 0.5 * ndl);
  else if (uDebugView == 5) col = gl_FrontFacing ? (isSkirt ? vec3(0, 0, 1) : vec3(0, 1, 0)) : vec3(1, 0, 0);
  else if (uDebugView == 6) col = albedo;
  else if (uDebugView == 7) col = vec3(0.0, rough, 0.0);
  else if (uDebugView == 8) col = heatColor(float(clusterLightCount(gl_FragCoord.xy, fi.worldRel)) / 32.0) * (0.3 + 0.7 * ndl);
  else if (uDebugView == 9) col = cascadeColor(cascade) * (0.25 + 0.75 * sh) * (0.4 + 0.6 * ndl);
  else if (uDebugView == 10) col = gGiIrr;
  else if (uDebugView == 11) col = vec3(gGiVis);
  if (uDebugView >= 10) outIndirect = vec4(0.0);   // (the AO pass leaves the GI debug views alone)
  if (uSelected > 0.5) col = mix(col, vec3(1.0, 0.6, 0.1), 0.25);
  outColor = vec4(col, 1.0);
#ifdef TERRAIN
  outVelocity = uMotion != 0 ? vec4(motionUv(fi.curClip, fi.prevClip), 0.0, 0.0) : vec4(4096.0, 4096.0, 0.0, 0.0);
#endif
}
#endif
