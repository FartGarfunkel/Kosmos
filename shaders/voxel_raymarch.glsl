// voxel_raymarch.glsl: building grids drawn by GPU ray marching instead of meshes (dense grids of small voxels).
// The grid's box is rasterised; each pixel walks its ray through a 4-level hierarchy: 32^3 regions (empty space is
// skipped 32 voxels at a time), 8^3 bricks (uniform bricks are solid cubes), 2^3 cells of each brick (an occupancy mip)
// and the voxels. Far away it stops at the level whose cells are about a pixel (the mips are "any voxel solid", so thin
// walls never vanish). The hit writes depth, so the sky, fog, atmosphere, shadows of other things and every post effect
// treat it like meshed geometry. Shading matches voxel.glsl's grids (+ per-corner ambient occlusion from neighbours).
// Variants: (none) camera outside the box, front faces, conservative depth; INSIDE: camera inside, back faces;
// SHADOW: depth only, any projection (the ray of each shadow-map texel is unprojected), for sun cascades and spots.
#include "common.glsl"
#ifndef SHADOW
#include "lighting.glsl"
#endif

layout(std140, binding = 0) uniform Materials {
  vec4 matColor[64];
  vec4 matColor2[64];
  vec4 matParams[64];
};
layout(std140, binding = 7) uniform GridPalette { vec4 gridPal[256]; };
layout(std430, binding = 10) readonly buffer BrickPool { uint pool[]; };     // 128 words (512 voxels) per brick
layout(std430, binding = 11) readonly buffer BrickInfo { uvec4 binfo[]; };   // xy: 2^3-cell occupancy, z: main material
layout(binding = 18) uniform usampler3D uBrickMap;     // 0 empty, 0x80000000|m uniform, else brick slot + 1
layout(binding = 19) uniform usampler3D uRegionMap;   // 32^3 regions: any brick

uniform mat4 uViewProj;      // camera-relative world -> clip (shadow: the light's)
uniform mat4 uInvViewProj;
uniform mat4 uModel;         // grid-local metres -> camera-relative world
uniform mat4 uInvModel;
uniform vec3 uBoxMin, uBoxMax;   // drawn box, grid voxel units
uniform ivec3 uVolOrigin;        // voxel coordinates of the brick map's corner
uniform ivec3 uVolDims;          // brick map size (bricks)
uniform float uVoxel;
uniform vec2 uViewport;
uniform float uPixelAngle;       // radians per pixel (perspective footprint)
uniform float uOrthoTexel;       // > 0: orthographic footprint in metres (sun cascades)
uniform float uLodBias;
uniform int uOrtho;              // shadow pass with an orthographic light: casters behind the near plane count
uniform float uDepthBias;
#ifndef SHADOW
uniform vec3 uPlanetCenter;
uniform vec3 uSunDir;
uniform vec3 uSunColor;
uniform vec3 uSkyColor;
uniform float uAmbient;
uniform vec3 uPalette[5];
uniform int uDebugView;
uniform int uUsePalette;
uniform float uSelected;
uniform int uAO;
#endif

#ifdef VERTEX
layout(location = 0) in vec3 aPos;   // the renderer's unit box: -1..1
void main() {
  vec3 local = mix(uBoxMin, uBoxMax, aPos * 0.5 + 0.5) * uVoxel;
  gl_Position = uViewProj * (uModel * vec4(local, 1.0));
}
#endif

#ifdef FRAGMENT
#if !defined(SHADOW) && !defined(INSIDE)
layout(depth_less) out float gl_FragDepth;   // the hit is never in front of the box face (reversed-Z: smaller)
#endif
#ifndef SHADOW
layout(location = 0) out vec4 outColor;
layout(location = 2) out vec4 outIndirect;   // the sky light share, for the AO pass (lighting.glsl, render_ao.cpp)
#endif

uint brickEntry(ivec3 c) { return texelFetch(uBrickMap, c >> 3, 0).r; }
uint voxelIn(uint e, ivec3 c) {   // c: volume-relative voxel inside the brick of entry e
  if (e == 0u) return 0u;
  if ((e & 0x80000000u) != 0u) return e & 255u;
  ivec3 l = c & 7;
  int i = (l.z * 8 + l.y) * 8 + l.x;
  return (pool[int(e - 1u) * 128 + (i >> 2)] >> uint((i & 3) * 8)) & 255u;
}
uint voxelAt(ivec3 c) {
  if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, uVolDims * 8))) return 0u;
  return voxelIn(brickEntry(c), c);
}

// the walk. ro/rd in volume-relative voxel units. Returns the hit distance (voxel units) or -1.
float march(vec3 ro, vec3 rd, float t, float tEnd, int axis0, out ivec3 hitCell, out int axis, out uint mat, out int hitLevel) {
  vec3 inv = vec3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e30, abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e30, abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e30);
  vec3 dirStep = step(vec3(0.0), rd);
  ivec3 vmax = uVolDims * 8;
  int lvl = 3;
  axis = axis0;
  mat = 0u;
  hitLevel = 0;
  hitCell = ivec3(0);
  for (int i = 0; i < 640; i++) {
    if (t > tEnd) return -1.0;
    ivec3 c = ivec3(floor(ro + rd * (t + 1e-3)));
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, vmax))) return -1.0;
    int sh = lvl == 3 ? 5 : lvl == 2 ? 3 : lvl == 1 ? 1 : 0;
    bool occ;
    uint e = 0u;
    if (lvl == 3) occ = texelFetch(uRegionMap, c >> 5, 0).r != 0u;
    else {
      e = brickEntry(c);
      if (lvl == 2) occ = e != 0u;
      else if ((e & 0x80000000u) != 0u) occ = true;
      else if (lvl == 1) {
        uvec4 inf = binfo[int(e - 1u)];
        ivec3 q = (c >> 1) & 3;
        int bit = q.z * 16 + q.y * 4 + q.x;
        occ = (((bit < 32 ? inf.x : inf.y) >> uint(bit & 31)) & 1u) != 0u;
      } else {
        mat = voxelIn(e, c);
        occ = mat != 0u;
      }
    }
    if (occ) {
      bool uniformBrick = lvl <= 2 && (e & 0x80000000u) != 0u;
      // far away: stop where the next level's cells would be smaller than this pixel
      float finer = lvl == 3 ? 8.0 : lvl == 2 ? 2.0 : 1.0;
      float foot = uOrthoTexel > 0.0 ? uOrthoTexel : t * uVoxel * uPixelAngle;
      bool lodStop = lvl <= 2 && finer * uVoxel < foot * uLodBias;
      if (lvl == 0 || uniformBrick || lodStop) {
        if (uniformBrick) mat = e & 255u;
        else if (lvl > 0) mat = binfo[int(e - 1u)].z & 255u;
        hitCell = c;
        hitLevel = uniformBrick ? 0 : lvl;
        return t;
      }
      lvl--;
      continue;
    }
    // leave this cell, then climb while the parent cell changed too
    vec3 cmin = vec3((c >> sh) << sh);
    vec3 tb = (cmin + dirStep * float(1 << sh) - ro) * inv;
    float tn = min(min(tb.x, tb.y), tb.z);
    axis = tn == tb.x ? 0 : (tn == tb.y ? 1 : 2);
    t = max(tn, t + 1e-4);
    ivec3 c2 = ivec3(floor(ro + rd * (t + 1e-3)));
    for (int k = 0; k < 3 && lvl < 3; k++) {
      int psh = lvl == 2 ? 5 : lvl == 1 ? 3 : 1;
      if (all(equal(c2 >> psh, c >> psh))) break;
      lvl++;
    }
  }
  return -1.0;
}

#ifndef SHADOW
float solid(ivec3 c) { return voxelAt(c) != 0u ? 1.0 : 0.0; }
float cornerAO(float s1, float s2, float d) { return 1.0 - ((s1 > 0.5 && s2 > 0.5) ? 3.0 : s1 + s2 + d) * 0.22; }
float faceAO(ivec3 cell, int ax, ivec3 n, vec3 hp) {   // like the block mesher's per-corner AO, interpolated
  ivec3 a = cell + n;
  int bx = (ax + 1) % 3, cx = (ax + 2) % 3;
  ivec3 eb = ivec3(0), ec = ivec3(0);
  eb[bx] = 1;
  ec[cx] = 1;
  float b0 = solid(a - eb), b1 = solid(a + eb), c0 = solid(a - ec), c1 = solid(a + ec);
  float a00 = cornerAO(b0, c0, solid(a - eb - ec)), a10 = cornerAO(b1, c0, solid(a + eb - ec));
  float a01 = cornerAO(b0, c1, solid(a - eb + ec)), a11 = cornerAO(b1, c1, solid(a + eb + ec));
  vec2 uv = clamp(vec2(hp[bx] - float(cell[bx]), hp[cx] - float(cell[cx])), 0.0, 1.0);
  return mix(mix(a00, a10, uv.x), mix(a01, a11, uv.x), uv.y);
}
vec3 gridAlbedo(uint m, vec3 lp, float slope) {
  if (uUsePalette != 0) return gridPal[m].rgb;
  vec4 p = matParams[m];
  float n = fbm3(lp / max(p.x, 0.05));
  float n2 = vnoise(lp * 3.1 / max(p.x, 0.05));
  if (p.z > 0.5) {   // planet palette (blocks look: grass on top only)
    vec3 rock = uPalette[2] * (0.8 + 0.4 * n);
    if (m == 1u) return slope > 0.7 ? uPalette[0] * (0.8 + 0.4 * n) : uPalette[1] * (0.85 + 0.3 * n2);
    if (m == 3u) return uPalette[3] * (0.9 + 0.2 * n2);
    if (m == 4u) return slope > 0.7 ? uPalette[4] : uPalette[1] * (0.85 + 0.3 * n2);
    if (m == 5u) return rock * 0.6;
    return rock;
  }
  return mix(matColor[m].rgb, matColor2[m].rgb, smoothstep(0.3, 0.7, n)) * (0.9 + 0.2 * n2);
}
#endif

void main() {
  // this pixel's ray, in grid voxel units
  vec2 ndc = gl_FragCoord.xy / uViewport * 2.0 - 1.0;
  vec3 roW, rdW;
#ifdef SHADOW
  vec4 a = uInvViewProj * vec4(ndc, 0.0, 1.0), b = uInvViewProj * vec4(ndc, 1.0, 1.0);
  roW = a.xyz / a.w;
  rdW = normalize(b.xyz / b.w - roW);
#else
  vec4 a = uInvViewProj * vec4(ndc, 1.0, 1.0);   // reversed-Z: 1 is the near plane
  roW = vec3(0.0);                                // the camera (positions are camera-relative)
  rdW = normalize(a.xyz / a.w);
#endif
  vec3 ro = (uInvModel * vec4(roW, 1.0)).xyz / uVoxel;
  vec3 rd = normalize(mat3(uInvModel) * rdW);
  // clip to the box
  vec3 inv = vec3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e30, abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e30, abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e30);
  vec3 t0 = (uBoxMin - ro) * inv, t1 = (uBoxMax - ro) * inv;
  vec3 tn = min(t0, t1), tf = max(t0, t1);
  float tEnter = max(max(tn.x, tn.y), tn.z), tExit = min(min(tf.x, tf.y), tf.z);
  int axis0 = tEnter == tn.x ? 0 : (tEnter == tn.y ? 1 : 2);
#ifdef SHADOW
  float tStart = uOrtho != 0 ? tEnter : max(tEnter, 0.0);
#else
  float tStart = max(tEnter, 0.0);
#endif
  if (tExit < tStart) discard;
  vec3 rov = ro - vec3(uVolOrigin);
  ivec3 cell;
  int axis, level;
  uint mat;
  float t = march(rov, rd, tStart, tExit, axis0, cell, axis, mat, level);
  if (t < 0.0) discard;
  vec3 hpVol = rov + rd * t;                 // volume voxel units
  vec3 hpLocal = (hpVol + vec3(uVolOrigin)) * uVoxel;
  vec3 worldRel = (uModel * vec4(hpLocal, 1.0)).xyz;
  vec4 clip = uViewProj * vec4(worldRel, 1.0);
#ifdef SHADOW
  gl_FragDepth = clamp(clip.z / clip.w + uDepthBias, 0.0, 1.0);
#else
  gl_FragDepth = clip.z / clip.w;
  ivec3 nI = ivec3(0);
  nI[axis] = rd[axis] > 0.0 ? -1 : 1;
  vec3 N = normalize(mat3(uModel) * vec3(nI));
  vec3 up = normalize(worldRel - uPlanetCenter);
  float slope = dot(N, up);
  vec3 albedo = gridAlbedo(mat, hpLocal, slope);
  float emissive = uUsePalette != 0 ? 0.0 : matColor2[mat].a;
  float ao = (uAO != 0 && level == 0) ? faceAO(cell, axis, nI, hpVol) : 1.0;
  // the same light as voxel.glsl: sun (+ cascades), sky ambient, ground bounce, clustered lights
  vec3 L = normalize(uSunDir);
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunColor * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float ndl = max(dot(N, L), 0.0);
  int cascade = -1;
  float sh = ndl > 0.0 && day > 0.0 ? sunShadow(worldRel, N, ndl, cascade) : 1.0;
  // sun + the sky light (as voxel.glsl: its lower half is the sunlit ground, the bounce), darkened by the voxel AO
  float aoK = mix(0.35, 1.0, ao);
  float rough = uUsePalette != 0 ? 0.8 : matColor[mat].a;
  float rr = clamp(max(rough, 0.3), 0.0, 1.0);
  vec3 V = normalize(-worldRel);
  vec3 sunLight = albedo * sunCol * ndl * sh * aoK;
  vec3 ambient = albedo * skyIrradianceAt(worldRel, N) * aoK;
  vec3 R = reflect(-V, N);
  ambient += skySpecularAt(worldRel, R, rr) * envBRDF(vec3(0.04), rr, max(dot(N, V), 1e-4)) * specularHorizon(R, N) * aoK;
  vec3 col = sunLight + ambient;
  col += albedo * emissive * 4.0;
  int nLights;
  col += localLights(gl_FragCoord.xy, worldRel, N, V, albedo, vec3(0.04), rr, 0.0, nLights) * mix(0.6, 1.0, ao);
  outIndirect = indirectOut(ambient, sunLight, col);
  if (uDebugView == 1) col = N * 0.5 + 0.5;
  else if (uDebugView == 2) col = hash33(vec3(float(level) * 7.0 + 40.0, 3.0, 1.0)) * (0.4 + 0.6 * ndl);
  else if (uDebugView == 3) col = vec3(ao);
  else if (uDebugView == 4) col = hash33(vec3(float(mat), 1.0, 2.0)) * (0.5 + 0.5 * ndl);
  else if (uDebugView == 6) col = albedo;
  else if (uDebugView == 9) col = cascadeColor(cascade) * (0.25 + 0.75 * sh) * (0.4 + 0.6 * ndl);
  if (uSelected > 0.5) col = mix(col, vec3(1.0, 0.6, 0.1), 0.25);
  outColor = vec4(col, 1.0);
#endif
}
#endif
