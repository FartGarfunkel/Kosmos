// terrain_material.glsl: what the ground is made of at a pixel (the TERRAIN variant of voxel.glsl). Included in the
// fragment stage after voxel.glsl's material tables (matColor, matColor2, matParams, uPalette, uBlocks).
// The triangle's materials arrive as palette-slot weights: each vertex is one-hot in its slot, so the interpolated
// weights are exactly the old geometry shader's barycentric blend, without a geometry shader (and with one material
// evaluated where the triangle has one, which is nearly everywhere).
// Two looks:
//  - procedural colours (uTerrainMat 0): the original look, its noise read from a small 3D lattice texture (one
//    fetch per octave instead of eight hashes);
//  - textured triplanar (uTerrainMat 1): texture arrays made on the GPU (terrain_texgen.glsl) or loaded from
//    data/textures/terrain, projected along the terrain frame's axes with sharpened weights; anti-tiling by a slowly
//    varying offset (two fetches blended where it changes), a second, larger scale blended in with distance (after
//    Terrain3D's dual scaling) and macro colour variation (after Terrain3D's macro_variation.glsl); materials and
//    layers meet by height (the bumps of one poke through the other, as in DokuQuest's land.glsl boundary blend).
//    Normals: whiteout blend per projection. Planet palettes tint the layers.
#ifndef KOSMOS_TERRAIN_MATERIAL
#define KOSMOS_TERRAIN_MATERIAL

layout(binding = 20) uniform sampler2DArray uTerrainAlbedo;   // rgb colour (mean about 0.5), a height
layout(binding = 21) uniform sampler2DArray uTerrainNormal;   // rg normal xy (0.5 = flat), b roughness, a cavity
layout(binding = 22) uniform sampler3D uNoise3;               // 64^3 random lattice (R8, repeat)
uniform int uTerrainMat;          // 0 procedural colours, 1 textured
uniform vec4 uTerrainTex;         // x texture scale, y macro variation, z anti-tiling, w normal strength
uniform float uLayerSize[8];      // metres per texture repeat, per layer

// layers of the texture arrays
const int L_GRASS = 0, L_SOIL = 1, L_ROCK = 2, L_SAND = 3, L_SNOW = 4, L_ORE = 5, L_GENERIC = 6, L_DEEPROCK = 7;

// smooth value noise from the lattice texture: one fetch (the filter does the trilinear blend of smoothed weights)
float tnoise(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return texture(uNoise3, (i + f + 0.5) * (1.0 / 64.0)).r;
}
float tfbm(vec3 p) {
  float s = 0.0, a = 0.5;
  for (int i = 0; i < 3; i++) { s += a * tnoise(p); p = p * 2.03 + 7.1; a *= 0.5; }
  return s / 0.875;
}

// ---- the original procedural colours (voxel.glsl materialColor, texture noise) ----------------------------------------
vec3 procColor(uint m, vec3 lp, float slope) {
  vec4 p = matParams[m];
  float n = tfbm(lp / max(p.x, 0.05));
  float n2 = tnoise(lp * 3.1 / max(p.x, 0.05));
  vec3 c;
  if (p.z > 0.5) {
    vec3 rock = uPalette[2] * (0.8 + 0.4 * n);
    if (uBlocks != 0) {
      if (m == 1u) c = slope > 0.7 ? uPalette[0] * (0.8 + 0.4 * n) : uPalette[1] * (0.85 + 0.3 * n2);
      else if (m == 3u) c = uPalette[3] * (0.9 + 0.2 * n2);
      else if (m == 4u) c = slope > 0.7 ? uPalette[4] : uPalette[1] * (0.85 + 0.3 * n2);
      else if (m == 5u) c = rock * 0.6;
      else c = rock;
    } else if (m == 1u) {
      float g = smoothstep(0.78, 0.9, slope + (n - 0.5) * 0.12);
      c = mix(uPalette[1] * (0.85 + 0.3 * n2), uPalette[0] * (0.8 + 0.4 * n), g);
      c = mix(rock, c, smoothstep(0.5, 0.68, slope));
    } else if (m == 3u) {
      c = mix(rock, uPalette[3] * (0.9 + 0.2 * n2), smoothstep(0.45, 0.62, slope));
    } else if (m == 4u) {
      c = mix(rock, uPalette[4] * (0.94 + 0.06 * n), smoothstep(0.55, 0.75, slope));
    } else if (m == 5u) {
      c = rock * 0.6;
    } else c = rock;
  } else {
    c = mix(matColor[m].rgb, matColor2[m].rgb, smoothstep(0.3, 0.7, n)) * (0.9 + 0.2 * n2);
  }
  return c;
}

// ---- textured triplanar -----------------------------------------------------------------------------------------------
struct Tri {
  vec3 bw;              // projection weights (sharpened, sum 1)
  vec3 sgn;             // which way the surface faces along each axis
  vec3 p;               // terrain-frame position (metres)
  vec3 dpx, dpy;        // its screen derivatives (mip selection, taken before any branch)
  vec3 nl;              // terrain-frame normal
  float dist;           // from the camera
};

// one texture of one layer, one projection: two copies offset by a slow noise, blended where it changes cell (no
// visible repeat), and a second, larger scale mixed in with distance
vec4 texTiled(sampler2DArray t, vec2 uv, vec2 dx, vec2 dy, float layer, float detile, float farW, out float blend) {
  vec4 a;
  blend = 0.0;
  if (detile > 0.0) {
    float k = tnoise(vec3(uv * 0.13, layer * 5.3)) * 7.0;
    float ia = floor(k), f = fract(k);
    vec2 oa = fract(sin(vec2(3.1, 7.7) * ia) * 43.7), ob = fract(sin(vec2(3.1, 7.7) * (ia + 1.0)) * 43.7);
    blend = smoothstep(0.35, 0.65, f) * detile;
    a = textureGrad(t, vec3(uv + oa, layer), dx, dy);
    if (blend > 0.001) a = mix(a, textureGrad(t, vec3(uv + ob, layer), dx, dy), blend);
  } else a = textureGrad(t, vec3(uv, layer), dx, dy);
  if (farW > 0.001) {
    const float FAR = 0.27;
    vec4 b = textureGrad(t, vec3(uv * FAR + 0.31, layer), dx * FAR, dy * FAR);
    a = mix(a, b, farW * 0.6);
  }
  return a;
}

// a layer at this pixel: albedo (rgb) + height (a), and the terrain-frame normal it bends the surface to
vec4 texLayer(int layer, Tri T, inout vec3 nOut, out float rough, out float cavity) {
  float size = uLayerSize[layer] * uTerrainTex.x;
  vec3 p = T.p / size, dx = T.dpx / size, dy = T.dpy / size;
  float lf = float(layer);
  float farW = smoothstep(size * 6.0, size * 30.0, T.dist);
  float det = uTerrainTex.z;
  vec4 alb = vec4(0.0), nrm = vec4(0.0);
  vec3 nsum = vec3(0.0);
  float bl;
  float ns = uTerrainTex.w * (1.0 - smoothstep(size * 25.0, size * 80.0, T.dist));
  if (T.bw.x > 0.0) {
    vec2 uv = vec2(p.z * T.sgn.x, p.y), ddx = vec2(dx.z * T.sgn.x, dx.y), ddy = vec2(dy.z * T.sgn.x, dy.y);
    alb += texTiled(uTerrainAlbedo, uv, ddx, ddy, lf, det, farW, bl) * T.bw.x;
    vec4 n = texTiled(uTerrainNormal, uv, ddx, ddy, lf, det, farW, bl);
    nrm += n * T.bw.x;
    vec2 t = (n.xy * 2.0 - 1.0) * ns;
    t.x *= T.sgn.x;
    nsum += vec3(T.nl.x, t.y + T.nl.y, t.x + T.nl.z) * T.bw.x;
  }
  if (T.bw.y > 0.0) {
    vec2 uv = vec2(p.x * T.sgn.y, p.z), ddx = vec2(dx.x * T.sgn.y, dx.z), ddy = vec2(dy.x * T.sgn.y, dy.z);
    alb += texTiled(uTerrainAlbedo, uv, ddx, ddy, lf, det, farW, bl) * T.bw.y;
    vec4 n = texTiled(uTerrainNormal, uv, ddx, ddy, lf, det, farW, bl);
    nrm += n * T.bw.y;
    vec2 t = (n.xy * 2.0 - 1.0) * ns;
    t.x *= T.sgn.y;
    nsum += vec3(t.x + T.nl.x, T.nl.y, t.y + T.nl.z) * T.bw.y;
  }
  if (T.bw.z > 0.0) {
    vec2 uv = vec2(-p.x * T.sgn.z, p.y), ddx = vec2(-dx.x * T.sgn.z, dx.y), ddy = vec2(-dy.x * T.sgn.z, dy.y);
    alb += texTiled(uTerrainAlbedo, uv, ddx, ddy, lf, det, farW, bl) * T.bw.z;
    vec4 n = texTiled(uTerrainNormal, uv, ddx, ddy, lf, det, farW, bl);
    nrm += n * T.bw.z;
    vec2 t = (n.xy * 2.0 - 1.0) * ns;
    t.x *= -T.sgn.z;
    nsum += vec3(t.x + T.nl.x, t.y + T.nl.y, T.nl.z) * T.bw.z;
  }
  nOut = nsum;
  rough = nrm.b;
  cavity = nrm.a;
  return alb;
}

// height blend: weights pushed toward whichever layer stands higher here (sum 1)
vec3 heightBlend(vec3 w, vec3 h, float depth) {
  vec3 s = w + h * 0.6 * step(vec3(0.001), w);
  float top = max(max(s.x, s.y), s.z) - depth;
  vec3 r = max(s - top, 0.0) * step(vec3(0.001), w);
  return r / max(r.x + r.y + r.z, 1e-5);
}

// one material, textured: up to three layers by slope (like the procedural look), blended by height
vec4 texMaterial(uint m, Tri T, float slope, vec3 lp, out vec3 nl, out float rough) {
  vec4 p = matParams[m];
  int L0 = L_GENERIC, L1 = -1, L2 = -1;
  vec3 w = vec3(1.0, 0.0, 0.0);
  vec3 t0 = vec3(1.0), t1 = vec3(1.0), t2 = vec3(1.0);
  if (p.z > 0.5) {   // planet palette
    if (uBlocks != 0) {
      if (m == 1u) { L0 = slope > 0.7 ? L_GRASS : L_SOIL; t0 = slope > 0.7 ? uPalette[0] : uPalette[1]; }
      else if (m == 3u) { L0 = L_SAND; t0 = uPalette[3]; }
      else if (m == 4u) { L0 = slope > 0.7 ? L_SNOW : L_SOIL; t0 = slope > 0.7 ? uPalette[4] : uPalette[1]; }
      else if (m == 5u) { L0 = L_DEEPROCK; t0 = uPalette[2] * 0.6; }
      else { L0 = L_ROCK; t0 = uPalette[2]; }
    } else {
      float n = tnoise(lp * 0.37);
      float soft = smoothstep(0.5, 0.68, slope);   // gentle enough for soil, sand, snow; rock below
      L1 = L_ROCK; t1 = uPalette[2];
      if (m == 1u) {   // soil: grass on the gentle slopes, earth on the steeper ones, rock on cliffs
        float g = smoothstep(0.78, 0.9, slope + (n - 0.5) * 0.16);
        L0 = L_GRASS; t0 = uPalette[0];
        L2 = L_SOIL; t2 = uPalette[1];
        w = vec3(soft * g, 1.0 - soft, soft * (1.0 - g));
      } else if (m == 3u) {
        L0 = L_SAND; t0 = uPalette[3];
        float s = smoothstep(0.45, 0.62, slope);
        w = vec3(s, 1.0 - s, 0.0);
      } else if (m == 4u) {
        L0 = L_SNOW; t0 = uPalette[4];
        float s = smoothstep(0.55, 0.75, slope);
        w = vec3(s, 1.0 - s, 0.0);
      } else if (m == 5u) {
        L0 = L_DEEPROCK; t0 = uPalette[2] * 0.6; L1 = -1;
      } else {
        L0 = L_ROCK; t0 = uPalette[2]; L1 = -1;
      }
    }
  } else if (p.y > 0.5) {   // ore: its own colours over the vein texture
    L0 = L_ORE;
    t0 = vec3(-1.0);   // (tinted below by brightness)
  }
  vec3 na = T.nl, nb = T.nl, nc = T.nl;
  float ra = 0.5, rb = 0.5, rc = 0.5, ca = 1.0, cb = 1.0, cc = 1.0;
  vec4 a = vec4(0.0), b = vec4(0.0), c = vec4(0.0);
  if (w.x > 0.001) a = texLayer(L0, T, na, ra, ca);
  if (L1 >= 0 && w.y > 0.001) b = texLayer(L1, T, nb, rb, cb);
  if (L2 >= 0 && w.z > 0.001) c = texLayer(L2, T, nc, rc, cc);
  if (t0.x < 0.0) {   // ore
    float lum = dot(a.rgb, vec3(0.333)) * 2.0;
    t0 = mix(matColor2[m].rgb, matColor[m].rgb, smoothstep(0.6, 1.3, lum)) * 2.0;
    a.rgb = vec3(lum * 0.5);
  } else if (L0 == L_GENERIC) {
    t0 = mix(matColor[m].rgb, matColor2[m].rgb, smoothstep(0.3, 0.7, tfbm(lp / max(p.x, 0.05))));
  }
  vec3 hw = heightBlend(w, vec3(a.a, b.a, c.a), 0.25);
  vec3 col = a.rgb * 2.0 * t0 * hw.x * mix(1.0, ca, 0.6) + b.rgb * 2.0 * t1 * hw.y * mix(1.0, cb, 0.6) +
             c.rgb * 2.0 * t2 * hw.z * mix(1.0, cc, 0.6);
  nl = na * hw.x + nb * hw.y + nc * hw.z;
  rough = ra * hw.x + rb * hw.y + rc * hw.z;
  return vec4(col, a.a * hw.x + b.a * hw.y + c.a * hw.z);
}

// The surface at this pixel: albedo, emission, roughness, and the shading normal (world axes).
// w0/w1: palette slot weights; pal: the chunk's palette; lp: terrain-frame position; Nw: geometric normal (world).
void terrainSurface(vec4 w0, vec4 w1, uvec2 pal, vec3 lp, vec3 Nw, vec3 up, float slope, vec3 worldRel,
                    out vec3 albedo, out float emissive, out float rough, out vec3 Nshade, out uint dominant) {
  float w[8] = float[8](w0.x, w0.y, w0.z, w0.w, w1.x, w1.y, w1.z, w1.w);
  uint ids[8];
  bool ore = false;
  float best = -1.0;
  dominant = 0u;
  for (int i = 0; i < 8; i++) {
    ids[i] = terrainPaletteId(pal, i);
    if (w[i] > 0.001 && matParams[ids[i]].y > 0.5) ore = true;
    if (w[i] > best) best = w[i], dominant = ids[i];
  }
  if (ore) for (int i = 0; i < 8; i++) w[i] = pow(w[i], 8.0);   // ores keep a hard edge
  float sum = 0.0;
  for (int i = 0; i < 8; i++) sum += w[i];
  albedo = vec3(0.0);
  emissive = 0.0;
  rough = 0.0;
  Nshade = Nw;
  if (uTerrainMat == 0) {
    for (int i = 0; i < 8; i++) {
      if (w[i] <= 0.001) continue;
      float k = w[i] / sum;
      uint m = ids[i];
      albedo += procColor(m, lp, slope) * k;
      emissive += matColor2[m].a * k;
      rough += matColor[m].a * k;
    }
    return;
  }
  Tri T;
  T.nl = transpose(uTerrainRot) * Nw;
  vec3 bw = max(abs(T.nl) - 0.3, 0.0);
  bw *= bw;
  bw /= max(bw.x + bw.y + bw.z, 1e-5);
  bw = max(bw - 0.04, 0.0);   // drop the faint projections (fewer fetches), then renormalise
  T.bw = bw / max(bw.x + bw.y + bw.z, 1e-5);
  T.sgn = vec3(T.nl.x < 0.0 ? -1.0 : 1.0, T.nl.y < 0.0 ? -1.0 : 1.0, T.nl.z < 0.0 ? -1.0 : 1.0);
  T.p = lp;
  T.dpx = dFdx(lp);
  T.dpy = dFdy(lp);
  T.dist = length(worldRel);
  // materials of the triangle, blended by their weights and their heights
  vec4 acc = vec4(0.0);
  vec3 nAcc = vec3(0.0);
  float wsum = 0.0;
  for (int i = 0; i < 8; i++) {
    if (w[i] <= 0.001) continue;
    uint m = ids[i];
    vec3 nl;
    float r;
    vec4 c = texMaterial(m, T, slope, lp, nl, r);
    float k = (w[i] / sum);
    k = ore ? k : k * (0.35 + c.a * 1.3);   // a material's bumps stand over its neighbour's hollows
    acc += vec4(c.rgb, 1.0) * k;
    nAcc += nl * k;
    emissive += matColor2[m].a * k;
    rough += matColor[m].a * mix(0.75, 1.25, r) * k;
    wsum += k;
  }
  albedo = acc.rgb / max(wsum, 1e-5);
  emissive /= max(wsum, 1e-5);
  rough /= max(wsum, 1e-5);
  // macro variation: two slow noises tint the land so no two hillsides match
  float mv = uTerrainTex.y;
  if (mv > 0.0) {
    float n1 = tnoise(lp * 0.021), n2 = tnoise(lp * 0.0067 + 17.0), n3 = tnoise(lp * 0.11 + 5.0);
    vec3 macro = mix(vec3(0.74, 0.8, 0.7), vec3(1.06), n1) * mix(vec3(1.1, 1.0, 0.86), vec3(0.9, 0.97, 1.06), n2) *
                 mix(0.88, 1.08, n3);
    albedo *= mix(vec3(1.0), macro, mv);
  }
  vec3 nl = nAcc / max(wsum, 1e-5);
  Nshade = normalize(uTerrainRot * nl);
  if (dot(Nshade, Nw) < 0.2) Nshade = Nw;
}

#endif
