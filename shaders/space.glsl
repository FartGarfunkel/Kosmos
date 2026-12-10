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
//   RINGS     a planet's rings (the Rings component), after post.glsl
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

#if defined(GLOBE) || defined(RINGS)
// the rings' bands (DokuQuest planet.glsl ringBand, the owner's own): many fine ones, a faint inner run, the bright broad
// one, a dark gap, the outer run. ring: inner, outer edge (in planet radii), opacity, seed
float ringBand(vec4 ring, float r) {
  float t = (r - ring.x) / max(0.01, ring.y - ring.x);
  if (t < 0.0 || t > 1.0) return 0.0;
  float a = t < 0.22 ? 0.35 : t < 0.6 ? 0.95 : t < 0.67 ? 0.07 : 0.72;
  float s = ring.w * 0.37;
  float fine = 0.75 + 0.25 * sin(t * 211.0 + s) * sin(t * 57.0 + 1.3 + s * 2.0) + 0.12 * sin(t * 517.0 + s * 3.0);
  a *= clamp(fine, 0.0, 1.2) * smoothstep(0.0, 0.03, t) * smoothstep(1.0, 0.96, t);
  return a * ring.z;
}
float ignNoise(vec2 fc, int frame) { return fract(52.9829189 * fract(dot(fc, vec2(0.06711056, 0.00583715))) + float(frame & 15) * 0.618034); }
#endif

#ifdef GLOBE
// a far planet as a painted globe (render_space.cpp): the ray against its sphere, its picture by longitude and latitude
// in its own turning frame (painted from its terrain generator: the same seas, coasts, mountains and snow), lit by the
// sun with a glint off its seas; it writes its true depth, so post.glsl's air and haze lie over it like over terrain.
// Dithered by uAlpha while the real terrain takes over (TAA smooths the dither). Shading after DokuQuest planet.glsl
// (globeShade, globeGround: the owner's own): a soft terminator where air carries the light round, its cloud shell
// (painted once, drifting at the clouds' wind) with the clouds' shadows on the ground, the rings' shadow band across
// it, and a thin bright rim of air (post.glsl's analytic atmosphere is sub-pixel on a globe a few dozen pixels across).
in vec2 vUV;
layout(binding = 0) uniform sampler2D uPaint;    // rgb ground, a = sea
layout(binding = 1) uniform sampler2D uCloudTex; // r cloud density (0..1), a coverage-independent noise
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
uniform float uCover;     // cloud coverage 0..1 (0: no shell)
uniform float uCloudSpin; // radians the clouds have drifted round the axis
uniform vec4 uRing;       // inner, outer (planet radii), opacity (0: none), seed
uniform vec3 uRingCol;
uniform vec4 uAir;        // rgb the air's colour, a thickness (0: no air)
uniform int uVelOnly;     // 1: only the motion vectors (an analytic gas giant: post.glsl draws it)
uniform int uMotion;      // 1: write motion vectors (location 1)
uniform mat4 uPrevXf;     // this planet: camera-relative now -> last frame's camera-relative (render_taa.cpp)
uniform mat4 uVPnoJ, uPrevVP;
layout(location = 1) out vec4 outVelocity;
void main() {
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 rdv = normalize(vec3(ndc * uTan, -1.0));
  vec3 rd = uCamRot * rdv;
  float b = dot(-uC, rd), c = dot(uC, uC) - uR * uR, h = b * b - c;
  if (h < 0.0) discard;
  float t = -b - sqrt(h);
  if (t <= 0.0) discard;
  if (uVelOnly == 0 && ignNoise(gl_FragCoord.xy, uFrame) > uAlpha) discard;
  vec4 cc = uVPnoJ * vec4(rd * t, 1.0), pc = uPrevVP * (uPrevXf * vec4(rd * t, 1.0));
  outVelocity = uMotion != 0 ? vec4((pc.xy / max(pc.w, 1e-6) - cc.xy / max(cc.w, 1e-6)) * 0.5, 0.0, 0.0) : vec4(4096.0, 4096.0, 0.0, 0.0);
  if (uVelOnly != 0) {
    outColor = vec4(0.0);
    gl_FragDepth = uNear / (t * -rdv.z);
    return;
  }
  vec3 n = normalize(rd * t - uC);
  vec3 lp = transpose(uRot) * n;
  vec3 Ll = transpose(uRot) * uL;
  vec2 uv = vec2(fract(atan(lp.z, lp.x) / 6.2831853), 0.5 - asin(clamp(lp.y, -1.0, 1.0)) / 3.14159265);
  vec4 tex = texture(uPaint, uv);
  float ndl = dot(n, uL);
  // clouds: the shell's density here, and the cloud a little toward the sun from here (its shadow)
  float cl = 0.0, sh = 0.0;
  if (uCover > 0.0) {
    float thr = 1.0 - uCover;
    vec2 cuv = vec2(fract(uv.x + uCloudSpin / 6.2831853), uv.y);
    cl = smoothstep(thr, thr + 0.22, texture(uCloudTex, cuv).r);
    vec3 ps = normalize(lp + Ll * 0.02);
    vec2 suv = vec2(fract(atan(ps.z, ps.x) / 6.2831853 + uCloudSpin / 6.2831853), 0.5 - asin(clamp(ps.y, -1.0, 1.0)) / 3.14159265);
    sh = smoothstep(thr, thr + 0.22, textureLod(uCloudTex, suv, 1.0).r);
  }
  // the rings between this point and the sun: a band of shadow across the lit side
  float ringShade = 1.0;
  if (uRing.z > 0.0 && abs(Ll.y) > 1e-3) {
    float tr = -lp.y / Ll.y;
    if (tr > 0.0) ringShade = 1.0 - 0.85 * ringBand(uRing, length((lp + Ll * tr).xz));
  }
  float soft = uAir.a > 0.0 ? 0.12 : 0.04;
  float diff = smoothstep(-soft, soft, ndl) * (0.3 + 0.7 * max(ndl, 0.0)) * ringShade;
  vec3 ground = tex.rgb * (uSunRad * diff * (1.0 - sh * 0.55) + uSunRad * 0.004);
  vec3 hv = normalize(uL - rd);
  ground += uSunRad * tex.a * pow(max(dot(n, hv), 0.0), 80.0) * 0.6 * smoothstep(0.0, 0.2, ndl) * (1.0 - cl);
  float cdiff = smoothstep(-0.2, 0.35, ndl) * (0.45 + 0.55 * max(ndl, 0.0)) * ringShade;
  vec3 col = mix(ground, vec3(0.96, 0.97, 1.0) * (uSunRad * cdiff + uSunRad * 0.003), cl);
  // the air along the rim: thickest at grazing view angles, warm on the terminator, faint on the night side
  if (uAir.a > 0.0) {
    float mu = max(dot(n, -rd), 0.0);
    float path = (1.0 - mu) * (1.0 - mu);
    float lit = smoothstep(-0.35, 0.3, ndl);
    float dusk = clamp(1.0 - abs(ndl + 0.05) * 3.2, 0.0, 1.0);
    vec3 air = mix(uAir.rgb, uAir.rgb * vec3(1.0, 0.6, 0.35) * 1.6, dusk * 0.6);
    col = col * (1.0 - path * 0.35 * uAir.a) + air * uSunRad * path * lit * (0.45 + 0.8 * uAir.a);
  }
  outColor = vec4(col, 1.0);
  gl_FragDepth = uNear / (t * -rdv.z);   // reversed-Z, infinite far
}
#endif

#ifdef RINGS
// a planet's rings (the Rings component, render_space.cpp): the ray against the ring plane (the planet's equator),
// banded by radius, lit by the sun on whichever face shows (thin ice and dust scatter forward too), with the planet's
// shadow across them. Drawn after post.glsl into the HDR image: blended over what is behind, hidden by the planet
// itself (analytic sphere: globes and gas giants have no depth there) and by anything nearer in the depth buffer.
in vec2 vUV;
layout(binding = 1) uniform sampler2D uDepth;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
uniform vec3 uC;          // planet centre, camera-relative
uniform float uR;         // planet radius
uniform vec3 uN;          // the ring plane's normal (the planet's axis, world)
uniform vec3 uL;          // toward the sun
uniform vec3 uSunRad;
uniform vec4 uRing;       // inner, outer (planet radii), opacity, seed
uniform vec3 uRingCol, uRingCol2;
uniform int uFrame;
void main() {
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 rdv = normalize(vec3(ndc * uTan, -1.0));
  vec3 rd = uCamRot * rdv;
  float dn = dot(rd, uN);
  if (abs(dn) < 1e-6) discard;
  float t = dot(uC, uN) / dn;
  if (t <= 0.0) discard;
  vec3 p = rd * t - uC;
  float r = length(p) / uR;
  float a = ringBand(uRing, r);
  if (a < 0.003) discard;
  // the planet in front of this point of the ring
  float b = dot(-uC, rd), c = dot(uC, uC) - uR * uR, h = b * b - c;
  if (h > 0.0 && -b - sqrt(h) > 0.0 && -b - sqrt(h) < t) discard;
  // anything nearer in the scene (terrain, models, a globe's depth)
  float dScene = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
  float dRing = uNear / (t * -rdv.z);
  if (dScene > dRing) discard;
  // the planet's shadow: the way to the sun from this point passes through it
  vec3 q = p;
  float bs = dot(q, uL), cs = dot(q, q) - uR * uR, hs = bs * bs - cs;
  float lit = (hs > 0.0 && -bs - sqrt(hs) > 0.0) ? 0.04 : 1.0;
  float side = abs(dot(uN, uL));
  float tt = clamp((r - uRing.x) / max(uRing.y - uRing.x, 0.01), 0.0, 1.0);
  vec3 albedo = mix(uRingCol2, uRingCol, smoothstep(0.15, 0.6, tt) * (0.85 + 0.15 * sin(tt * 93.0 + uRing.w)));
  float fwd = pow(max(dot(rd, uL), 0.0), 6.0) * 0.8;   // the sun behind them: they glow
  vec3 col = albedo * uSunRad * lit * (0.25 + 0.75 * side + fwd);
  outColor = vec4(col * a, a);   // premultiplied over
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
