// space.glsl: the sky beyond the air (engine/render_space.cpp), drawn into the scene before post.glsl, only where
// nothing else is (depth 0); post.glsl's atmosphere then fades it by day. Variants:
//   BAKE      the system's nebula / galaxy backdrop, painted once per system into a cubemap, one face per frame (no
//             hitch): soft clouds and wisps in three colours with dark dust lanes, and the galaxy's band with its rift,
//             swelling toward the core. Ported from DokuQuest assets/shaders/space_bake.glsl and space_noise.glsl (the
//             owner's own), re-projected onto cube faces; the galaxy frame is the world frame (its disc is xz).
//   BACKDROP  that cubemap over the empty sky
//   STARS     the real stars round the system (Galaxy::starsNear): one point each where it really is, sized and lit by
//             its apparent brightness (the star you see is the star you can fly to)
//   GLOBE     a far planet as a painted globe impostor (below)
#ifdef VERTEX
#ifdef STARS
layout(std430, binding = 26) readonly buffer StarBuf { vec4 starData[]; };   // per star: (dir, brightness), (colour, 0)
uniform mat4 uViewProj;      // camera-relative world -> clip
uniform float uK;            // brightness scale (day/night handled by post.glsl's air)
uniform float uPxScale;      // point size scale (view height / 900)
out vec3 vCol;
void main() {
  vec4 a = starData[gl_VertexID * 2], b = starData[gl_VertexID * 2 + 1];
  gl_Position = uViewProj * vec4(a.xyz, 0.0);   // at infinity: depth 0 (the empty sky)
  float k = a.w * uK;
  gl_PointSize = clamp((1.6 + 1.6 * log2(1.0 + k * 2.0)) * uPxScale, 1.0, 9.0);
  vCol = b.rgb * k;
}
#else
out vec2 vUV;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  vUV = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif
#endif

#ifdef FRAGMENT
layout(location = 0) out vec4 outColor;

#ifdef STARS
in vec3 vCol;
void main() {
  vec2 q = gl_PointCoord * 2.0 - 1.0;
  float d2 = dot(q, q);
  float w = exp(-d2 * 3.5);
  if (w < 0.01) discard;
  outColor = vec4(vCol * w, 1.0);
}
#endif

#ifdef BACKDROP
in vec2 vUV;
layout(binding = 0) uniform samplerCube uSky;
layout(binding = 1) uniform sampler2D uDepth;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uK;
void main() {
  if (texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r > 0.0) discard;
  vec3 rd = uCamRot * normalize(vec3((vUV * 2.0 - 1.0) * uTan, -1.0));
  outColor = vec4(textureLod(uSky, rd, 0.0).rgb * uK, 1.0);
}
#endif

#ifdef GLOBE
// a far planet as a painted globe (render_space.cpp): the ray against its sphere, its picture by longitude and latitude
// in its own turning frame (painted from its terrain generator: the same seas, coasts, mountains and snow), lit by the
// sun with a glint off its seas; it writes its true depth, so post.glsl's air and haze lie over it like over terrain.
// Dithered by uAlpha while the real terrain takes over (TAA smooths the dither). Shading after DokuQuest planet.glsl.
in vec2 vUV;
layout(binding = 0) uniform sampler2D uPaint;   // rgb ground, a = sea
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
uniform vec3 uC;          // centre, camera-relative
uniform float uR;
uniform mat3 uRot;        // the planet's turn (local -> world)
uniform vec3 uSunRad;     // surface convention (a white wall facing the sun: 1)
uniform vec3 uL;          // toward the sun
uniform float uAlpha;
uniform int uFrame;
void main() {
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 rdv = normalize(vec3(ndc * uTan, -1.0));
  vec3 rd = uCamRot * rdv;
  float b = dot(-uC, rd), c = dot(uC, uC) - uR * uR, h = b * b - c;
  if (h < 0.0) discard;
  float t = -b - sqrt(h);
  if (t <= 0.0) discard;
  float n2 = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))) + float(uFrame & 15) * 0.618034);
  if (n2 > uAlpha) discard;
  vec3 n = normalize(rd * t - uC);
  vec3 lp = transpose(uRot) * n;
  vec2 uv = vec2(fract(atan(lp.z, lp.x) / 6.2831853), 0.5 - asin(clamp(lp.y, -1.0, 1.0)) / 3.14159265);
  vec4 tex = texture(uPaint, uv);
  float ndl = dot(n, uL);
  vec3 col = tex.rgb * (uSunRad * max(ndl, 0.0) + uSunRad * 0.004);
  vec3 hv = normalize(uL - rd);
  col += uSunRad * tex.a * pow(max(dot(n, hv), 0.0), 80.0) * 0.6 * smoothstep(0.0, 0.2, ndl);
  outColor = vec4(col, 1.0);
  gl_FragDepth = uNear / (t * -rdv.z);   // reversed-Z, infinite far
}
#endif

#ifdef BAKE
// ---- DokuQuest space_noise.glsl ----
uvec3 dqPcg3(uvec3 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  return v;
}
vec3 dqHash3(ivec3 c, uint seed) { return vec3(dqPcg3(uvec3(c) + uvec3(seed, seed * 7u, seed * 13u)) & uvec3(0xFFFFFFu)) / 16777215.0; }
float dqHash1(ivec3 c, uint seed) { return dqHash3(c, seed).x; }
float dqNoise(vec3 p, uint seed) {
  ivec3 i = ivec3(floor(p));
  vec3 f = fract(p);
  vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  float n[8];
  for (int k = 0; k < 8; k++) {
    ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
    vec3 g = dqHash3(i + o, seed) * 2.0 - 1.0;
    n[k] = dot(g, f - vec3(o));
  }
  float x0 = mix(n[0], n[1], u.x), x1 = mix(n[2], n[3], u.x), x2 = mix(n[4], n[5], u.x), x3 = mix(n[6], n[7], u.x);
  return mix(mix(x0, x1, u.y), mix(x2, x3, u.y), u.z) * 1.6;
}
float dqFbm(vec3 p, uint seed, int oct) {
  float s = 0.0, a = 0.5, n = 0.0;
  for (int k = 0; k < 8; k++) {
    if (k >= oct) break;
    s += dqNoise(p, seed + uint(k) * 101u) * a;
    n += a;
    p = p * 2.03 + vec3(1.7, 9.2, 3.1);
    a *= 0.5;
  }
  return s / n * 0.5 + 0.5;
}
float dqRidged(vec3 p, uint seed, int oct) {
  float s = 0.0, a = 0.5, n = 0.0, w = 1.0;
  for (int k = 0; k < 8; k++) {
    if (k >= oct) break;
    float r = 1.0 - abs(dqNoise(p, seed + uint(k) * 211u));
    r *= r;
    r *= w;
    w = clamp(r * 1.6, 0.0, 1.0);
    s += r * a;
    n += a;
    p = p * 2.11 + vec3(5.3, 1.1, 7.7);
    a *= 0.5;
  }
  return s / n;
}

// ---- DokuQuest space_bake.glsl, on a cube face ----
uniform int uFace;
uniform float uSize;
uniform vec3 uTop, uMid, uBottom;    // the three bands (system frame: y up)
uniform float uCentre;
uniform vec3 uNeb0, uNeb1, uNeb2;    // nebula colours: mid, bright, dusty
uniform float uFreq, uSparse, uWisp, uTendril, uBright, uFog, uTurb, uDistort;
uniform int uSeed;
uniform vec3 uBandN, uBandCol;       // the galaxy's band: its plane's normal and its light
uniform float uBand;
uniform vec3 uBlobs[4];              // where the nebulae gather
uniform float uBlobR[4];
uniform vec3 uCoreDir;               // the way to the galaxy's core

vec3 faceDir(int face, vec2 st) {
  float s = st.x, t = st.y;
  if (face == 0) return vec3(1.0, -t, -s);
  if (face == 1) return vec3(-1.0, -t, s);
  if (face == 2) return vec3(s, 1.0, t);
  if (face == 3) return vec3(s, -1.0, -t);
  if (face == 4) return vec3(s, -t, 1.0);
  return vec3(-s, -t, -1.0);
}

void main() {
  vec2 st = gl_FragCoord.xy / uSize * 2.0 - 1.0;
  vec3 dg = normalize(faceDir(uFace, st));
  uint S = uint(uSeed);
  // the bands: top over the system's north (y), bottom under it, the middle pulled to the plane
  float s = dg.y, m = pow(1.0 - abs(s), uCentre);
  vec3 grad = (s > 0.0 ? mix(uTop, uMid, m) : mix(uBottom, uMid, m)) * 0.62;
  float gather = 0.0;
  for (int i = 0; i < 4; i++)
    if (uBlobR[i] > 0.0) gather = max(gather, 1.0 - smoothstep(uBlobR[i] * 0.25, uBlobR[i], acos(clamp(dot(dg, uBlobs[i]), -1.0, 1.0))));
  vec3 q = dg * uFreq + vec3(float(S & 255u), float((S >> 8) & 255u), float((S >> 16) & 255u)) * 0.37;
  vec3 w = vec3(dqFbm(q * 0.6, S + 11u, 4), dqFbm(q * 0.6 + 5.2, S + 23u, 4), dqFbm(q * 0.6 + 9.7, S + 37u, 4)) - 0.5;
  q += w * (uDistort * 6.0 + uTurb * 0.9);
  float thr = 0.47 + (uSparse - 0.62) * 0.36;
  float base = dqFbm(q * 0.42, S + 3u, 5) + gather * 0.16;
  float cover = smoothstep(thr, thr + 0.13, base);
  float halo = smoothstep(thr - 0.09, thr + 0.13, base);
  float soft = dqFbm(q * 0.85 + w * 0.8, S + 5u, 6);
  float wisp = dqRidged(q * 1.25 + w * 1.6, S + 7u, 5);
  float n = mix(soft, soft * 0.5 + wisp * 0.55, uWisp * 0.8);
  float dens = cover * smoothstep(0.36, 0.78, n);
  float heart = cover * smoothstep(0.58, 0.86, soft) * smoothstep(0.3, 0.9, cover);
  vec3 fl = normalize(w + vec3(1e-3));
  float ten = dqRidged(q * 1.6 - fl * dot(q, fl) * 1.4, S + 13u, 5);
  float tend = pow(ten, 4.0) * uTendril * 0.06 * halo;
  float hue = dqFbm(q * 0.6 + 3.3, S + 17u, 3);
  vec3 body = mix(uNeb0, uNeb2, smoothstep(0.4, 0.62, hue));
  vec3 col = mix(uNeb2 * 0.7, body, smoothstep(0.0, 0.5, dens));
  col = mix(col, uNeb1, smoothstep(0.45, 1.0, dens) * 0.7);
  vec3 neb = col * (dens * 0.2 + dens * dens * 0.12) * uBright;
  neb += mix(uNeb1, vec3(1.0), 0.25) * heart * heart * uBright * 0.22;
  neb += mix(body, uNeb1, 0.5) * tend * uBright * 0.5;
  vec3 kp = dg * 11.0 + 3.7;
  vec3 kcell = floor(kp);
  vec3 kr = dqHash3(ivec3(kcell), S + 71u);
  float kd = length(kp - kcell - (0.2 + 0.6 * kr));
  float knot = step(0.62, kr.x) * smoothstep(0.35, 0.8, dens) * (exp(-kd * kd * 90.0) * 1.4 + exp(-kd * 7.0) * 0.25);
  neb += mix(uNeb1, vec3(0.95, 0.97, 1.0), 0.6) * knot * uBright * 0.35;
  neb += mix(uNeb0, uNeb1, 0.3) * halo * soft * uFog * 0.22;
  float lane = dqRidged(q * 1.5 + w * 2.4, S + 41u, 5);
  float dust = smoothstep(0.6, 0.9, lane) * smoothstep(0.2, 0.7, cover) * 0.75;
  // the galaxy's band: a great ring round the sky, mottled with star clouds, a dark rift down its middle
  float b = dot(dg, uBandN);
  float core = exp(-pow(acos(clamp(dot(dg, uCoreDir), -1.0, 1.0)), 2.0) / 0.35);
  float bw = (0.11 + 0.04 * dqNoise(dg * 3.0, S + 53u)) * (1.0 + core * 1.6);
  float band = exp(-b * b / (bw * bw)) * uBand * (1.0 + core * 1.4);
  float mott = dqFbm(dg * 9.0, S + 59u, 5);
  float rift = smoothstep(0.012, 0.07, abs(b + 0.035 * dqNoise(dg * 5.0, S + 61u)));
  vec3 bandLight = uBandCol * band * (0.12 + 1.6 * mott * mott * mott) * mix(0.2, 1.0, rift);
  // countless faint stars of the band itself (sub-pixel ones: a grain)
  float grain = dqHash1(ivec3(floor(dg * 900.0)), S + 83u);
  bandLight += uBandCol * band * smoothstep(0.994, 1.0, grain) * 0.8 * mix(0.3, 1.0, rift);
  vec3 c = grad * (1.0 - dust * 0.55) + neb * (1.0 - dust * 0.8) + bandLight * (1.0 - dust * 0.7);
  outColor = vec4(max(c, vec3(0.0)), 1.0);
}
#endif
#endif
