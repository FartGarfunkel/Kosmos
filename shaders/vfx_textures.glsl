// vfx_textures.glsl: the built-in particle and decal textures, drawn once at start into the shared texture array
// (engine/vfx_render.cpp), and the tiling curl-noise volume particles swirl in. Variant CURL builds the curl volume.
// All original, procedural: soft dots, smoke puffs, an animated flame flipbook, sparks, stars, rings, splashes,
// snowflakes, debris, scorch marks, blood, paint, dirt, cracks, bullet holes.
#include "common.glsl"

#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

float hash12(vec2 p) { return hash13(vec3(p, 17.31)); }
float n2(vec2 p) { return vnoise(vec3(p, 0.5)); }
float fbm2(vec2 p, int oct) {
  float s = 0.0, a = 0.5, n = 0.0;
  for (int i = 0; i < oct; i++) { s += a * n2(p); n += a; p = p * 2.03 + 7.1; a *= 0.5; }
  return s / n;
}

#ifdef CURL
// a periodic potential (3 value noises on a 8-cell lattice that wraps), curl by central differences
layout(rgba16f, binding = 0) uniform writeonly image3D uOut;
float pnoise(vec3 p, float period, float seed) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float v[8];
  for (int k = 0; k < 8; k++) {
    vec3 c = mod(i + vec3(k & 1, (k >> 1) & 1, (k >> 2) & 1), period);
    v[k] = hash13(c + seed * 13.7);
  }
  return mix(mix(mix(v[0], v[1], f.x), mix(v[2], v[3], f.x), f.y), mix(mix(v[4], v[5], f.x), mix(v[6], v[7], f.x), f.y), f.z);
}
vec3 potential(vec3 p) {
  vec3 r = vec3(0.0);
  float a = 1.0, per = 8.0;
  vec3 q = p * 8.0;
  for (int o = 0; o < 2; o++) {
    r += a * vec3(pnoise(q, per, 1.0), pnoise(q, per, 2.0), pnoise(q, per, 3.0));
    q *= 2.0; per *= 2.0; a *= 0.45;
  }
  return r;
}
void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID.xy, gl_WorkGroupID.z);
  if (any(greaterThanEqual(id, ivec3(64)))) return;
  vec3 p = (vec3(id) + 0.5) / 64.0;
  float e = 1.0 / 64.0;
  vec3 dx = potential(p + vec3(e, 0, 0)) - potential(p - vec3(e, 0, 0));
  vec3 dy = potential(p + vec3(0, e, 0)) - potential(p - vec3(0, e, 0));
  vec3 dz = potential(p + vec3(0, 0, e)) - potential(p - vec3(0, 0, e));
  vec3 curl = vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * e) / 12.0;
  imageStore(uOut, id, vec4(curl, 0.0));
}
#else

layout(rgba8, binding = 0) uniform writeonly image2DArray uOut;
uniform int uKind;
uniform int uLayer;
uniform int uSize;

// one cell of a cols x rows sheet: local uv (0..1, y up) and the cell index
vec2 cellUV(vec2 uv, int cols, int rows, out int cell) {
  vec2 g = uv * vec2(cols, rows);
  ivec2 c = ivec2(min(floor(g), vec2(cols - 1, rows - 1)));
  cell = (rows - 1 - c.y) * cols + c.x;   // row 0 at the top (reading order)
  return fract(g);
}

vec4 softDot(vec2 p) { float r2 = dot(p, p); return vec4(1.0, 1.0, 1.0, exp(-r2 * 4.5) * smoothstep(1.0, 0.85, sqrt(r2))); }

vec4 smokePuff(vec2 p, float v) {
  float r = length(p);
  float n = fbm2(p * 2.6 + v * 11.3, 5);
  float n2v = fbm2(p * 6.0 - v * 5.1, 4);
  float a = smoothstep(1.0, 0.25, r + (n - 0.5) * 0.75) * (0.55 + 0.45 * n2v);
  float shade = 0.72 + 0.28 * clamp(0.5 + 0.6 * dot(p, vec2(-0.5, 0.7)) + (n2v - 0.5) * 0.6, 0.0, 1.0);
  return vec4(vec3(shade), a * a * 1.15);
}

// an animated flame (one loop over the sheet): a soft teardrop whose sides are pushed about by noise rising through
// it; the noise crossfades between two phases so frame 63 runs back into frame 0
float flameShape(vec2 uv, float t) {
  float rise = 2.4;
  vec2 q = vec2(uv.x * 3.0, uv.y * 2.2);
  float n0 = fbm2(q - vec2(0.0, t * rise), 5), n1 = fbm2(q + vec2(5.3, 1.7) - vec2(0.0, (t - 1.0) * rise), 5);
  float n = mix(n0, n1, t);
  float m0 = fbm2(q * 2.3 - vec2(0.0, t * rise * 2.0), 4), m1 = fbm2(q * 2.3 + vec2(2.1, 7.7) - vec2(0.0, (t - 1.0) * rise * 2.0), 4);
  float m = mix(m0, m1, t);
  float y = uv.y;
  float x = uv.x - 0.5 + (n - 0.5) * 0.28 * y + (m - 0.5) * 0.08;
  float r = 0.3 * pow(max(1.0 - y, 0.0), 0.8) * sqrt(clamp(y * 6.0, 0.0, 1.0)) + 0.02;
  float body = clamp(1.0 - abs(x) / r, 0.0, 1.0);
  float lick = smoothstep(0.95, 0.45, y + (n - 0.5) * 0.7 + (m - 0.5) * 0.25);
  float f = body * lick * (0.55 + 0.65 * m);
  // nothing reaches the cell's border (no square edges, no bleeding into the next frame)
  f *= smoothstep(0.0, 0.1, uv.x) * smoothstep(1.0, 0.9, uv.x) * smoothstep(0.0, 0.06, uv.y) * smoothstep(1.0, 0.9, uv.y);
  return clamp(f, 0.0, 1.0);
}
vec4 fire(vec2 uv, int frame) {
  float t = float(frame) / 64.0;
  float f = flameShape(uv, t);
  vec3 hot = vec3(1.0, 0.9, 0.62), mid = vec3(1.0, 0.5, 0.1), cool = vec3(0.7, 0.13, 0.02);
  vec3 c = mix(cool, mid, smoothstep(0.05, 0.4, f));
  c = mix(c, hot, smoothstep(0.45, 0.9, f));
  return vec4(c, smoothstep(0.0, 0.55, f));
}

vec4 spark(vec2 p) {   // along y: a thin bright line with soft ends (velocity-stretched quads)
  float a = exp(-p.x * p.x * 40.0) * smoothstep(1.0, 0.5, abs(p.y));
  float core = exp(-p.x * p.x * 300.0) * smoothstep(0.9, 0.2, abs(p.y));
  return vec4(vec3(1.0), clamp(a * 0.7 + core, 0.0, 1.0));
}
vec4 star(vec2 p) {
  float r = length(p);
  float rays = exp(-abs(p.x) * 26.0) * exp(-abs(p.y) * 2.6) + exp(-abs(p.y) * 26.0) * exp(-abs(p.x) * 2.6);
  vec2 d = vec2(p.x + p.y, p.x - p.y) * 0.7071;
  rays += 0.4 * (exp(-abs(d.x) * 30.0) * exp(-abs(d.y) * 5.0) + exp(-abs(d.y) * 30.0) * exp(-abs(d.x) * 5.0));
  float a = max(exp(-r * r * 14.0), rays) * smoothstep(1.0, 0.8, r);
  return vec4(vec3(1.0), clamp(a, 0.0, 1.0));
}
vec4 ring(vec2 p) {
  float r = length(p);
  float a = exp(-pow((r - 0.72) / 0.09, 2.0)) + 0.25 * exp(-pow((r - 0.55) / 0.05, 2.0));
  return vec4(vec3(1.0), clamp(a, 0.0, 1.0) * smoothstep(1.0, 0.92, r));
}
// a crown splash seen from the side, 16 frames: drops thrown up and out, a flat sheet at the foot
vec4 splash(vec2 uv, int frame) {
  float t = (float(frame) + 0.5) / 16.0;
  vec2 p = vec2(uv.x * 2.0 - 1.0, uv.y);
  float a = 0.0;
  for (int i = 0; i < 9; i++) {
    float h = hash12(vec2(float(i), 3.1));
    float side = (float(i) / 8.0) * 2.0 - 1.0;
    float sx = side * (0.15 + 0.75 * t) * (0.8 + 0.3 * h);
    float sy = 0.04 + 3.2 * t * (1.0 - t) * (0.45 + 0.55 * hash12(vec2(float(i), 7.7))) * (1.0 - abs(side) * 0.5);
    float rad = mix(0.07, 0.03, t) * (0.7 + 0.6 * h);
    a = max(a, smoothstep(rad, rad * 0.4, length(p - vec2(sx, sy))));
  }
  float sheet = smoothstep(0.08, 0.0, p.y) * smoothstep(0.25 + 0.7 * t, 0.1 + 0.5 * t, abs(p.x)) * (1.0 - t);
  a = max(a, sheet) * (1.0 - smoothstep(0.7, 1.0, t));
  return vec4(vec3(1.0), a);
}
vec4 snowflake(vec2 p) {
  float r = length(p), ang = atan(p.y, p.x);
  float arms = pow(abs(cos(ang * 3.0)), 24.0) * smoothstep(0.85, 0.2, r);
  float a = max(exp(-r * r * 9.0), arms * 0.8);
  return vec4(vec3(1.0), clamp(a, 0.0, 1.0) * smoothstep(1.0, 0.9, r));
}
vec4 debris(vec2 p, float v) {
  float ang = atan(p.y, p.x), r = length(p);
  float edge = 0.55 + 0.25 * fbm2(vec2(cos(ang), sin(ang)) * 1.7 + v * 9.1, 3) - 0.1 * step(0.5, fract(ang * 0.954 + v));
  float a = smoothstep(edge + 0.02, edge - 0.02, r);
  float shade = 0.55 + 0.45 * clamp(0.5 + dot(p, vec2(-0.6, 0.8)) * 0.9 + (fbm2(p * 7.0 + v, 3) - 0.5), 0.0, 1.0);
  return vec4(vec3(shade), a);
}
vec4 flare(vec2 p) {
  float r2 = dot(p, p);
  return vec4(vec3(1.0), clamp(exp(-r2 * 40.0) + 0.35 * exp(-r2 * 4.0), 0.0, 1.0) * smoothstep(1.0, 0.85, sqrt(r2)));
}
// ---- decals (seen from above; colour baked in, tinted by the decal's colour)
vec4 scorch(vec2 p) {
  float r = length(p);
  float n = fbm2(p * 3.0, 5), n2v = fbm2(p * 11.0 + 3.0, 4);
  float a = smoothstep(0.95, 0.25, r + (n - 0.5) * 0.6);
  vec3 c = mix(vec3(0.02, 0.018, 0.015), vec3(0.12, 0.08, 0.05), smoothstep(0.2, 0.9, r + (n2v - 0.5) * 0.4));
  return vec4(c, a * (0.75 + 0.25 * n2v));
}
vec4 blood(vec2 p, float v) {
  float a = 0.0;
  a = max(a, smoothstep(0.42, 0.36, length(p * vec2(1.0, 1.2)) + (fbm2(p * 3.0 + v * 7.0, 4) - 0.5) * 0.35));
  for (int i = 0; i < 14; i++) {
    vec2 h = vec2(hash12(vec2(float(i), v * 31.0)), hash12(vec2(float(i) + 0.5, v * 17.0)));
    float ang = h.x * 6.283, dist = 0.35 + 0.5 * h.y;
    vec2 c = vec2(cos(ang), sin(ang)) * dist;
    float rad = 0.015 + 0.06 * (1.0 - h.y) * hash12(h * 9.0);
    a = max(a, smoothstep(rad, rad * 0.6, length(p - c)));
  }
  vec3 col = mix(vec3(0.32, 0.01, 0.01), vec3(0.18, 0.0, 0.0), fbm2(p * 6.0 + v, 3));
  return vec4(col, a);
}
vec4 paint(vec2 p, float v) {
  float ang = atan(p.y, p.x), r = length(p);
  float lobes = 0.45 + 0.12 * sin(ang * 5.0 + v * 6.0) + 0.1 * (fbm2(vec2(cos(ang), sin(ang)) * 2.0 + v * 5.0, 3) - 0.5);
  float a = smoothstep(lobes + 0.015, lobes - 0.015, r);
  for (int i = 0; i < 8; i++) {
    float h = hash12(vec2(float(i), v * 13.0));
    float an = h * 6.283, d = 0.55 + 0.35 * hash12(vec2(h, 2.0));
    float rad = 0.02 + 0.04 * hash12(vec2(h, 5.0));
    a = max(a, smoothstep(rad + 0.01, rad - 0.01, length(p - vec2(cos(an), sin(an)) * d)));
  }
  return vec4(vec3(0.92), a);
}
vec4 dirt(vec2 p) {
  float r = length(p);
  float n = fbm2(p * 2.2, 5), d = fbm2(p * 14.0, 4);
  float a = smoothstep(0.95, 0.3, r + (n - 0.5) * 0.7) * (0.6 + 0.4 * d);
  vec3 c = mix(vec3(0.16, 0.11, 0.06), vec3(0.3, 0.22, 0.13), d);
  return vec4(c, a);
}
vec4 crack(vec2 p) {
  float r = length(p), ang = atan(p.y, p.x);
  float a = 0.0;
  for (int i = 0; i < 9; i++) {
    float h = hash12(vec2(float(i), 1.3));
    float an = h * 6.283 + (fbm2(vec2(r * 4.0, float(i)), 3) - 0.5) * 0.6 * r;
    float da = abs(mod(ang - an + 3.14159, 6.28318) - 3.14159) * r;
    float len = 0.45 + 0.5 * hash12(vec2(float(i), 8.0));
    float w = mix(0.022, 0.003, r / len);
    a = max(a, smoothstep(w, w * 0.3, da) * step(r, len));
  }
  a = max(a, smoothstep(0.12, 0.08, r));
  a = max(a, 0.35 * smoothstep(0.22, 0.1, r));
  return vec4(vec3(0.05, 0.045, 0.04), clamp(a, 0.0, 1.0));
}
vec4 bulletHole(vec2 p) {
  float r = length(p);
  float hole = smoothstep(0.17, 0.13, r);
  float ring = smoothstep(0.55, 0.15, r + (fbm2(p * 5.0, 3) - 0.5) * 0.25) * 0.55;
  vec3 c = mix(vec3(0.14, 0.12, 0.1), vec3(0.01), hole);
  return vec4(c, max(hole, ring));
}

void main() {
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (px.x >= uSize || px.y >= uSize) return;
  vec2 uv = (vec2(px) + 0.5) / float(uSize);
  vec2 p = uv * 2.0 - 1.0;
  int cell = 0;
  vec4 c = vec4(0.0);
  if (uKind == 0) c = softDot(p);
  else if (uKind == 1) { vec2 q = cellUV(uv, 2, 2, cell) * 2.0 - 1.0; c = smokePuff(q * 1.05, float(cell) + 0.3); }
  else if (uKind == 2) { vec2 q = cellUV(uv, 8, 8, cell); c = fire(q, cell); }
  else if (uKind == 3) c = spark(p);
  else if (uKind == 4) c = star(p);
  else if (uKind == 5) c = ring(p);
  else if (uKind == 6) { vec2 q = cellUV(uv, 4, 4, cell); c = splash(q, cell); }
  else if (uKind == 7) c = snowflake(p);
  else if (uKind == 8) { vec2 q = cellUV(uv, 2, 2, cell) * 2.0 - 1.0; c = debris(q, float(cell) * 0.37 + 0.1); }
  else if (uKind == 9) c = flare(p);
  else if (uKind == 10) c = scorch(p);
  else if (uKind == 11) { vec2 q = cellUV(uv, 2, 2, cell) * 2.0 - 1.0; c = blood(q, float(cell) + 1.0); }
  else if (uKind == 12) { vec2 q = cellUV(uv, 2, 2, cell) * 2.0 - 1.0; c = paint(q, float(cell) + 1.0); }
  else if (uKind == 13) c = dirt(p);
  else if (uKind == 14) c = crack(p);
  else if (uKind == 15) c = bulletHole(p);
  imageStore(uOut, ivec3(px, uLayer), clamp(c, 0.0, 1.0));
}
#endif
#endif
