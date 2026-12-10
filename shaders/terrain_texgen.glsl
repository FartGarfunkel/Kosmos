// terrain_texgen.glsl: paints the terrain's material layers into two texture arrays (render_terrain_tex.cpp), once at
// start and again when this file is saved (hot reload) or the size changes. Every pattern tiles (periodic noise).
//   albedo: rgb colour around 0.5 (the shader doubles it and multiplies by the planet palette), a = height 0..1
//   normal: rg normal xy (0.5 = flat), b roughness (0.5 = the material's own), a cavity (1 open .. 0 in a crevice)
// Layers: 0 grass, 1 soil, 2 rock, 3 sand, 4 snow, 5 ore, 6 generic, 7 deep rock (terrain_material.glsl L_*).
// Original patterns (no external textures); PNGs in data/textures/terrain replace a layer (render_terrain_tex.cpp).
#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform writeonly image2DArray uAlbedo;
layout(binding = 1, rgba8) uniform writeonly image2DArray uNormal;
uniform int uRes;
uniform int uSkip;   // bitmask of layers loaded from files (left alone)

float hash12(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}
vec2 hash22(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.xx + p3.yz) * p3.zy);
}
// gradient noise on a lattice that wraps every `P` cells (-1..1)
float pnoise(vec2 p, vec2 P, float seed) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  float r = 0.0;
  vec2 c[4] = vec2[4](vec2(0, 0), vec2(1, 0), vec2(0, 1), vec2(1, 1));
  float v[4];
  for (int k = 0; k < 4; k++) {
    vec2 g = hash22(mod(i + c[k], P) + seed * 17.13) * 2.0 - 1.0;
    v[k] = dot(normalize(g + 1e-4), f - c[k]);
  }
  r = mix(mix(v[0], v[1], u.x), mix(v[2], v[3], u.x), u.y);
  return r * 1.4;
}
// fractal sum; frequency doubles per octave, so every octave still tiles over [0,1)
float pfbm(vec2 uv, float freq, int oct, float gain, float seed) {
  float s = 0.0, a = 0.5, n = 0.0;
  for (int o = 0; o < 8; o++) {
    if (o >= oct) break;
    s += a * pnoise(uv * freq, vec2(freq), seed + float(o) * 3.7);
    n += a;
    freq *= 2.0;
    a *= gain;
  }
  return s / n;   // about -1..1
}
float pridge(vec2 uv, float freq, int oct, float seed) {
  float s = 0.0, a = 0.5, n = 0.0;
  for (int o = 0; o < 8; o++) {
    if (o >= oct) break;
    float r = 1.0 - abs(pnoise(uv * freq, vec2(freq), seed + float(o) * 5.1));
    s += a * r * r;
    n += a;
    freq *= 2.0;
    a *= 0.5;
  }
  return s / n;   // 0..1
}
// periodic cells: x = distance to the nearest feature, y = to the second, z = the nearest cell's random id
vec3 pvoronoi(vec2 uv, float freq, float seed) {
  vec2 p = uv * freq, i = floor(p), f = fract(p);
  float d1 = 8.0, d2 = 8.0, id = 0.0;
  for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
      vec2 c = vec2(x, y);
      vec2 cell = mod(i + c, vec2(freq));
      vec2 o = hash22(cell + seed * 31.7);
      float d = length(c + o - f);
      if (d < d1) { d2 = d1; d1 = d; id = hash12(cell + seed * 7.1); }
      else if (d < d2) d2 = d;
    }
  return vec3(d1, d2, id);
}

// height 0..1 of a layer at uv
float layerHeight(int L, vec2 uv) {
  if (L == 0) {   // grass: tufts (bright tops, dark gaps) in clumps, no direction to it
    float clump = pfbm(uv, 5.0, 4, 0.5, 1.0) * 0.5 + 0.5;
    vec3 t = pvoronoi(uv, 28.0, 2.0);
    float tuft = smoothstep(0.75, 0.05, t.x) * (0.6 + 0.4 * t.z);
    float fine = 1.0 - abs(pnoise(uv * 96.0, vec2(96.0), 3.0));
    return clamp(clump * 0.35 + tuft * 0.4 + fine * fine * 0.25, 0.0, 1.0);
  }
  if (L == 1) {   // soil: crumbly earth, clods and a few small stones
    vec2 w = uv + vec2(pfbm(uv, 4.0, 3, 0.5, 30.0), pfbm(uv, 4.0, 3, 0.5, 31.0)) * 0.03;
    float b = pfbm(w, 6.0, 6, 0.55, 4.0) * 0.5 + 0.5;
    float crumb = pnoise(uv * 64.0, vec2(64.0), 6.0) * 0.5 + 0.5;
    vec3 v = pvoronoi(w, 14.0, 5.0);
    float stone = v.z > 0.86 ? smoothstep(0.38, 0.18, v.x) : 0.0;
    return clamp(b * 0.72 + crumb * 0.16 + stone * 0.3, 0.0, 1.0);
  }
  if (L == 2 || L == 7 || L == 5) {   // rock (deep rock: layered, darker; ore: rock under the veins)
    float seed = L == 7 ? 13.0 : 7.0;
    vec2 w = uv + vec2(pfbm(uv, 3.0, 4, 0.5, seed + 3.0), pfbm(uv, 3.0, 4, 0.5, seed + 4.0)) * 0.06;
    float r = pridge(w, 4.0, 6, seed);
    vec3 v = pvoronoi(w, 5.0, seed + 1.0);
    float crack = smoothstep(0.0, 0.05, v.y - v.x);
    float strata = L == 7 ? sin((uv.y + pfbm(uv, 2.0, 3, 0.5, seed + 2.0) * 0.08) * 6.2831853 * 9.0) * 0.5 + 0.5 : 0.5;
    float h = r * 0.75 + v.z * 0.1 + strata * (L == 7 ? 0.2 : 0.0) + pnoise(uv * 48.0, vec2(48.0), seed + 5.0) * 0.06;
    return clamp(h * mix(0.75, 1.0, crack), 0.0, 1.0);   // cracks only a hint (no crazy paving)
  }
  if (L == 3) {   // sand: wind ripples over soft dunes
    float warp = pfbm(uv, 3.0, 3, 0.5, 9.0);
    float rip = sin((uv.x + uv.y * 0.25 + warp * 0.06) * 6.2831853 * 14.0) * 0.5 + 0.5;
    float d = pfbm(uv, 2.0, 3, 0.5, 10.0) * 0.5 + 0.5;
    float grain = hash12(floor(uv * float(uRes)));
    return clamp(d * 0.5 + rip * 0.4 + grain * 0.1, 0.0, 1.0);
  }
  if (L == 4) {   // snow: soft drifts
    float d = pfbm(uv, 3.0, 5, 0.45, 11.0) * 0.5 + 0.5;
    return clamp(d * 0.9 + pnoise(uv * 48.0, vec2(48.0), 12.0) * 0.05 + 0.05, 0.0, 1.0);
  }
  // generic: fine, even grain
  return clamp(pfbm(uv, 16.0, 4, 0.5, 14.0) * 0.25 + 0.5, 0.0, 1.0);
}

vec3 layerColor(int L, vec2 uv, float h, out float rough) {
  rough = 0.5;
  float n = pfbm(uv, 4.0, 3, 0.5, 20.0 + float(L)) * 0.5 + 0.5;
  if (L == 0) {   // greener and drier patches; dark between the tufts, light at their tips
    vec3 a = vec3(0.46, 0.53, 0.42), b = vec3(0.56, 0.51, 0.40);
    rough = 0.6;
    return mix(a, b, smoothstep(0.3, 0.7, n)) * mix(0.55, 1.3, h);
  }
  if (L == 1) {
    vec2 w = uv + vec2(pfbm(uv, 4.0, 3, 0.5, 30.0), pfbm(uv, 4.0, 3, 0.5, 31.0)) * 0.03;
    vec3 v = pvoronoi(w, 14.0, 5.0);
    bool stone = v.z > 0.86 && v.x < 0.3;
    rough = stone ? 0.45 : 0.62;
    vec3 c = mix(vec3(0.48, 0.5, 0.51), vec3(0.53, 0.49, 0.46), n) * mix(0.7, 1.2, h);
    return stone ? mix(c, vec3(0.52, 0.52, 0.5) * (0.85 + 0.3 * v.z), 0.5) : c;
  }
  if (L == 2 || L == 7) {
    rough = mix(0.4, 0.6, h);
    float n2 = pfbm(uv, 9.0, 3, 0.5, 40.0) * 0.5 + 0.5;
    vec3 c = mix(vec3(0.47, 0.49, 0.5), vec3(0.54, 0.5, 0.46), n) * mix(0.92, 1.08, n2);
    return c * mix(0.7, 1.18, h);
  }
  if (L == 5) {   // ore: bright veins and nuggets in dark rock (the shader colours by brightness)
    vec3 v = pvoronoi(uv, 10.0, 21.0);
    float vein = smoothstep(0.08, 0.0, abs(pfbm(uv, 3.0, 4, 0.5, 22.0))) + (v.z > 0.7 ? smoothstep(0.3, 0.1, v.x) : 0.0);
    rough = mix(0.6, 0.25, clamp(vein, 0.0, 1.0));
    return vec3(mix(0.28 + 0.12 * h, 0.85, clamp(vein, 0.0, 1.0)));
  }
  if (L == 3) {
    rough = 0.65;
    float grain = hash12(floor(uv * float(uRes)) + 3.0);
    return mix(vec3(0.5, 0.5, 0.49), vec3(0.53, 0.5, 0.46), n) * mix(0.85, 1.1, h) * (0.92 + 0.16 * grain);
  }
  if (L == 4) {   // snow: white, a little blue in the hollows; smooth and a touch glossy
    rough = 0.3;
    return mix(vec3(0.45, 0.48, 0.53), vec3(0.51, 0.51, 0.51), smoothstep(0.2, 0.7, h));
  }
  return vec3(0.5) * mix(0.9, 1.1, h) * mix(0.95, 1.05, n);
}

void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID);
  if (id.x >= uRes || id.y >= uRes || ((uSkip >> id.z) & 1) != 0) return;
  int L = id.z;
  float e = 1.0 / float(uRes);
  vec2 uv = (vec2(id.xy) + 0.5) * e;
  float h = layerHeight(L, uv);
  float hx = layerHeight(L, uv + vec2(e, 0.0)) - layerHeight(L, uv - vec2(e, 0.0));
  float hy = layerHeight(L, uv + vec2(0.0, e)) - layerHeight(L, uv - vec2(0.0, e));
  // relief: how deep the pattern is, in texels of height per unit (steeper for rock, gentle for snow)
  float relief[8] = float[8](10.0, 9.0, 16.0, 6.0, 4.0, 14.0, 3.0, 16.0);
  vec3 n = normalize(vec3(-hx * relief[L], -hy * relief[L], 1.0) * vec3(float(uRes) / 512.0, float(uRes) / 512.0, 1.0));
  float rough;
  vec3 col = layerColor(L, uv, h, rough);
  float low = layerHeight(L, uv + vec2(3.0 * e, 0.0)) + layerHeight(L, uv - vec2(3.0 * e, 0.0)) +
              layerHeight(L, uv + vec2(0.0, 3.0 * e)) + layerHeight(L, uv - vec2(0.0, 3.0 * e));
  float cavity = clamp(1.0 - (low * 0.25 - h) * 4.0, 0.0, 1.0);
  imageStore(uAlbedo, id, vec4(clamp(col, 0.0, 1.0), h));
  imageStore(uNormal, id, vec4(n.xy * 0.5 + 0.5, rough, cavity));
}
#endif
