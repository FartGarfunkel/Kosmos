// water_surface.glsl: water surfaces drawn into the scene after the opaque pass (engine/render_water.cpp), with the
// water material of water_common.glsl. They write colour (the refracted scene behind them is already composited in),
// depth and motion vectors; post.glsl then hazes them like any surface. Variants:
//   (none)  the near-field sea: nested square rings round the camera on the sea's lattice (finest 64 x 64 cells in the
//           middle, each ring twice as coarse; vertices morph onto the coarser lattice near a ring's edge, CDLOD), bent
//           onto the planet's sphere, displaced by the FFT waves up to wSea.w metres
//   BOX     the top of a WaterVolume (pools, lakes): a still surface with the small cascades' ripples
//   RIVER   a spline river's water ribbon: normal maps flowing along the river at its speed
//   FIELD   a heightfield of water (a height texture over a box, e.g. a shallow-water simulation): renderWaterHeightfield
// Seen from below (the camera under the surface), every variant shows Snell's window and total internal reflection.
#include "common.glsl"
#include "lighting.glsl"
#include "atmosphere.glsl"
#include "water_common.glsl"

uniform mat4 uViewProj;
uniform float uTime;
#if defined(RIVER)
uniform vec3 uOrigin;        // the batch frame's origin (camera-relative)
uniform mat3 uRot;
uniform vec4 uRiver;         // x flow speed (m/s), y width (m), z uv tiling (m per v), w strength
uniform vec4 uWaterCol;      // rgb colour, w clarity
#elif defined(BOX) || defined(FIELD)
uniform vec3 uBoxC;          // camera-relative centre of the surface
uniform mat3 uBoxRot;        // its rotation (columns: x, up, z)
uniform vec4 uBoxHalf;       // xy half size (x, z), z ripple strength, w FIELD: height range (m)
uniform vec4 uWaterCol;
uniform vec3 uFlow;          // current (box-local x/z, m/s)
#ifdef FIELD
layout(binding = 29) uniform sampler2D uField;   // r: water height (m over the box's base), g: depth (0: dry)
uniform ivec2 uFieldRes;
#endif
#else
uniform vec4 uLevel;         // xy the ring's centre (lattice m), z cell size (m), w 1 = morph at its edge
uniform int uGridN;          // cells per ring side
#endif

#ifdef VERTEX
#if defined(RIVER)
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 4) in uvec2 aMatWind;   // x: the world material (7 = water; posts and fences in the same mesh are not)
#endif
out VS {
  vec3 P;          // camera-relative, displaced
  vec3 up;         // the still surface's up (world)
  vec3 q;          // xy lattice / local coordinates (m), z distance fade of the normals
  vec3 lp;         // planets: planet-local point (normal maps); others: unused
  float crest;
  vec4 curClip, prevClip;
} vo;

void main() {
  vec3 P, up, Pprev;
  vec2 q;
  float fade = 1.0, crest = 0.0;
  vo.lp = vec3(0.0);
#if defined(RIVER)
  P = uOrigin + uRot * aPos;
  up = normalize(uRot * aNormal.xyz);
  q = vec2((aUV.x - 0.5) * uRiver.y, aUV.y * uRiver.z);   // across, along (m)
  Pprev = P;
#elif defined(BOX) || defined(FIELD)
  int corner = gl_VertexID;
#ifdef FIELD
  int n = uFieldRes.x;
  ivec2 g = ivec2(corner % n, corner / n);
  vec2 f = vec2(g) / vec2(uFieldRes - 1);
  vec2 hl = (f * 2.0 - 1.0) * uBoxHalf.xy;
  vec2 hd = texelFetch(uField, g, 0).rg;
  float hgt = hd.x;
  crest = hd.y;   // (FIELD: the water's depth there; dry cells are cut out)
#else
  vec2 hl = vec2((corner & 1) != 0 ? 1.0 : -1.0, (corner & 2) != 0 ? 1.0 : -1.0) * uBoxHalf.xy;
  float hgt = 0.0;
#endif
  up = uBoxRot[1];
  P = uBoxC + uBoxRot[0] * hl.x + uBoxRot[2] * hl.y + up * hgt;
  q = hl;
  Pprev = P;
#else
  int N = uGridN;
  int i = gl_VertexID % (N + 1), j = gl_VertexID / (N + 1);
  float s = uLevel.z, halfExt = float(N) * 0.5 * s;
  vec2 pl = uLevel.xy + (vec2(i, j) - float(N) * 0.5) * s;
  // morph: near this ring's edge the odd vertices slide onto the even ones (the next ring's lattice: no cracks)
  vec2 dc = abs(pl - wCam.xy);
  float k = uLevel.w > 0.5 ? clamp((max(dc.x, dc.y) / halfExt - (0.7 - 2.0 / float(N))) / 0.3, 0.0, 1.0) : 0.0;
  pl -= vec2(i & 1, j & 1) * s * k;
  q = pl;
  float cell = s * (1.0 + k);   // (the wave maps' mip: at the edge the coarser ring's, so the two meet exactly)
  vec3 disp, dispPrev;
  if (wSea.x < 1.5) {   // flat sea
    up = wRot1.xyz;
    P = wCenter.xyz + wTanU.xyz * pl.x + wTanV.xyz * pl.y;
    fade = 1.0 - smoothstep(wSea.w * 0.55, wSea.w, length(P));
    disp = waterDispFlat(wDisp, pl, cell, 0);
    dispPrev = waterDispFlat(wDispPrev, pl, cell, 0);
    disp = wTanU.xyz * disp.x + up * disp.y + wTanV.xyz * disp.z;
    dispPrev = wTanU.xyz * dispPrev.x + up * dispPrev.y + wTanV.xyz * dispPrev.z;
  } else {              // planet sea: the tangent plane bent onto the sphere
    vec3 T = wTanO.xyz + wTanU.xyz * pl.x + wTanV.xyz * pl.y;
    up = normalize(T - wCenter.xyz);
    P = wCenter.xyz + up * wSea.y;
    fade = 1.0 - smoothstep(wSea.w * 0.55, wSea.w, length(P));
    mat3 R = waterPlanetRot();
    vec3 n = transpose(R) * up;
    vo.lp = n * wSea.y;
    disp = R * waterDispSphere(wDisp, vo.lp, n, cell);
    dispPrev = R * waterDispSphere(wDispPrev, vo.lp, n, cell);
  }
  if (wTile.w < 0.5) disp = dispPrev = vec3(0.0);
  crest = dot(disp, up) * fade;
  Pprev = P + dispPrev * fade;
  P += disp * fade;
#endif
  vo.P = P;
  vo.up = up;
  vo.q = vec3(q, fade);
  vo.crest = crest;
  vo.curClip = uViewProjNoJitter * vec4(P, 1.0);
  vo.prevClip = uJitter.z > 0.5 ? uPrevViewProj * vec4((uFrameReproj * vec4(Pprev, 1.0)).xyz, 1.0) : vo.curClip;
  gl_Position = uViewProj * vec4(P, 1.0);
#if defined(RIVER)
  if (aMatWind.x != 7u) gl_Position = vec4(0.0, 0.0, 2.0, 1.0);   // (not water: zero-area, clipped)
#endif
}
#endif

#ifdef FRAGMENT
in VS {
  vec3 P;
  vec3 up;
  vec3 q;
  vec3 lp;
  float crest;
  vec4 curClip, prevClip;
} fi;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outVelocity;

// the sun's radiance at the water (terrain units): through the LUT atmosphere when there is one, else the dusk curve
vec3 waterSun(vec3 P, vec3 up, vec3 L) {
  vec3 s = uSunRadiance.rgb;
  if (atmoActive()) {
    vec3 pu = atmoCameraTrue() + P / aRadii.z;
    return s * atmoTransmittanceTo(pu, L);
  }
  float sunUp = dot(up, L);
  return s * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * smoothstep(-0.12, 0.08, sunUp);
}

// a normal-map normal from the small cascades for local coordinates q (boxes, rivers, fields), tilted in (T, B)
vec3 localRipples(vec2 q, vec3 up, vec3 T, vec3 B, float strength, out float foam) {
  vec4 a = texture(wNorm, vec3(q / wTile.z, 2.0)), b = texture(wNorm, vec3(q / wTile.y * 2.3 + 0.37, 1.0));
  vec2 g = (a.xy + b.xy * 0.35) * strength;
  foam = 0.0;
  return normalize(up - T * g.x - B * g.y);
}

void main() {
#ifdef FIELD
  if (fi.crest < 0.003) discard;
#endif
  vec3 P = fi.P;
  float dist = length(P);
  vec3 rd = P / dist;
  vec3 up = normalize(fi.up);
  bool below = dot(rd, up) > 0.0;   // the camera looks at the surface from under it
#if !defined(RIVER) && !defined(BOX) && !defined(FIELD)
  below = wWind.w > 0.0;   // (the sea: whether the camera is under the waves where it is, not the still level)
#endif
  vec3 L = uSunDirF.xyz;
  vec3 waterCol = wColor.rgb, absorb = wAbsorb.rgb;
  float clarity = wColor.w;
  vec3 N;
  float foam = 0.0, rough = 0.05;
  vec2 rq = fi.q.xy;   // horizontal coordinates for caustics and rain (m)
#if defined(RIVER) || defined(BOX) || defined(FIELD)
  waterCol = uWaterCol.rgb;
  clarity = uWaterCol.w;
  absorb = waterAbsorbOf(waterCol, clarity);
#endif
#if defined(RIVER)
  // the river's own frame from screen derivatives: T along the flow, B across
  vec3 dp1 = dFdx(P), dp2 = dFdy(P);
  vec2 dq1 = dFdx(fi.q.xy), dq2 = dFdy(fi.q.xy);
  vec3 dp2p = cross(dp2, up), dp1p = cross(up, dp1);
  vec3 Bx = dp2p * dq1.x + dp1p * dq2.x, Ty = dp2p * dq1.y + dp1p * dq2.y;   // d/d(across), d/d(along)
  float inv = inversesqrt(max(max(dot(Bx, Bx), dot(Ty, Ty)), 1e-12));
  vec3 Tf = Ty * inv, Bf = Bx * inv;
  // flow map in two phases half a cycle apart, so the stretch never shows
  float cycle = 1.6, ph0 = fract(uTime / cycle), ph1 = fract(uTime / cycle + 0.5);
  vec2 flow = vec2(0.0, uRiver.x * cycle);
  float f0, f1;
  vec3 n0 = localRipples(fi.q.xy - flow * ph0, up, Bf, Tf, uRiver.w, f0);
  vec3 n1 = localRipples(fi.q.xy - flow * ph1 + vec2(0.37, 0.61), up, Bf, Tf, uRiver.w, f1);
  float wgt = abs(1.0 - 2.0 * ph0);
  N = normalize(mix(n1, n0, wgt));
  // fast water froths a little along the flow
  foam = smoothstep(0.75, 1.0, vnoise(vec3(fi.q.x * 1.3, (fi.q.y - uTime * uRiver.x) * 0.5, uTime * 0.2))) * clamp(uRiver.x * 0.12, 0.0, 0.4);
  rough = 0.06;
#elif defined(BOX) || defined(FIELD)
  vec3 Tb = normalize(uBoxRot[0]), Bb = normalize(uBoxRot[2]);
  vec2 qf = fi.q.xy - uFlow.xz * uTime;
  N = localRipples(qf, up, Tb, Bb, uBoxHalf.z, foam);
#ifdef FIELD
  vec3 fn = normalize(cross(dFdx(P), dFdy(P)));   // the heightfield's own slope, ripples on top
  if (dot(fn, up) < 0.0) fn = -fn;
  N = normalize(fn + (N - up));
#endif
#else
  // the near-field sea: the FFT normal maps (fading to the still surface far off, where the analytic sea takes over)
  float strength = mix(0.35, 1.0, exp(-dist * 0.004));
  if (wTile.w < 0.5) {
    N = up;
  } else if (wSea.x < 1.5) {
    vec3 g = waterGradFlat(fi.q.xy, strength);
    N = normalize(up - wTanU.xyz * g.x - wTanV.xyz * g.y);
    foam = waterWhitecap(g.z * wAbsorb.w, waterFoldFlat(fi.q.xy) * min(wAbsorb.w, 1.5), fi.q.xy, wWind.xy, uTime);
  } else {
    mat3 R = waterPlanetRot();
    vec3 n = normalize(fi.lp);
    vec4 ns = waterNormalSphere(fi.lp, n, strength);
    N = R * ns.xyz;
    foam = waterWhitecapSphere(ns.w * wAbsorb.w, fi.lp, n, wWind.xy, uTime);
    rq = waterProj(fi.lp, int(dot(waterTriWeights(n), vec3(0, 1, 2)) + 0.5));
  }
  foam *= exp(-dist * 0.004);
  rough = 0.045 + min(dist * 0.0002, 0.08);   // far: the waves under a pixel roughen the glint
#endif
  // rain rings
  if (waterFlag(16) && wWind.z > 0.0) {
    vec3 Tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), Bx2 = cross(up, Tx);
    vec2 rr = waterRainRings(rq, uTime, wWind.z) * exp(-dist * 0.04);
    rough = mix(rough, 0.12, wWind.z * 0.5);   // (a rained-on surface blurs the reflections)
    N = normalize(N - Tx * rr.x - Bx2 * rr.y);
  }

  // the scene behind / under the surface
  vec2 suv = gl_FragCoord.xy * uScreen.zw;
  float near = uCamFwd.w;
  float viewZ = dot(P, uCamFwd.xyz);
  vec3 sunRad = waterSun(P, up, L);
  int cascade;
  float shadow = sunShadow(P, up, max(dot(up, L), 0.2), cascade);
  vec3 depthsCol = waterDepthsColor(waterCol, sunRad, L, up);
  WaterSurf s;
  s.P = P;
  s.N = N;
  s.up = up;
  s.foam = foam;
  s.crest = fi.crest;
  s.rough = rough;
  vec3 col;

  if (!below) {
    // refraction: the scene under the surface, bent by the waves (the tilt of the normal moved on screen); what is in
    // front of the water is never taken
    vec3 tilt = N - up * dot(N, up);
    vec4 c0 = uViewProjNoJitter * vec4(P, 1.0), c1 = uViewProjNoJitter * vec4(P - tilt * 0.6, 1.0);
    vec2 ruv = suv + clamp((c1.xy / c1.w - c0.xy / c0.w) * 0.5, vec2(-0.05), vec2(0.05));
    float bd = textureLod(wSceneDepth, ruv, 0.0).r;
    float bz = bd > 0.0 ? near / bd : 1e9;
    if (bz < viewZ) {   // (that pixel is in front of the water: no bend)
      ruv = suv;
      bd = textureLod(wSceneDepth, ruv, 0.0).r;
      bz = bd > 0.0 ? near / bd : 1e9;
    }
    float thick = max(bz - viewZ, 0.0) * dist / max(viewZ, 1e-4);   // along the view ray
    vec3 behind = textureLod(wSceneColor, ruv, 0.0).rgb;
    float vdepth = thick * max(-dot(rd, up), 0.05);                // straight down to what lies under
    if (bd > 0.0) {   // sunlight netted by the waves on the ground under the water
      vec3 d = rd * (bz * dist / max(viewZ, 1e-4)) - P;   // surface -> the ground under it
      vec3 Tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), Bx = cross(up, Tx);
      float cz = waterCaustics(rq + vec2(dot(d, Tx), dot(d, Bx)), vdepth, uTime);
      behind *= 1.0 + cz * 1.3 * shadow * max(dot(up, L), 0.0);
    }
    if (!waterFlag(1)) thick = 1e4;
    vec3 under = waterAbsorb(behind, thick, vdepth, absorb, depthsCol);
    // shallow edges: foam lapping on the shore, and the water thinning to nothing (no hard line on the beach)
    float shore = exp(-vdepth * 7.0) * (bd > 0.0 ? 1.0 : 0.0);
    float lap = smoothstep(0.45, 0.85, shore + 0.3 * sin(uTime * 1.3 + dot(rq, vec2(0.8, 0.6)) * 1.7) + 0.45 * vnoise(vec3(rq * 2.5, uTime * 0.3)) - 0.35);
    s.foam = clamp(s.foam + lap * shore * 0.85, 0.0, 1.0);
    // reflections: the sky light's cubemap, and the scene where the reflected ray finds it on screen
    vec3 r = reflect(rd, N);
    vec3 refl = waterSkyReflection(r, up, rough);
    float sw;
    vec3 ssr = waterSSR(P, r, uViewProjNoJitter, near, sw);
    refl = mix(refl, ssr, sw);
    col = waterShadeAbove(s, rd, under, refl, sunRad * shadow, L, waterCol);
    col = mix(col, behind, smoothstep(0.08, 0.0, vdepth) * (bd > 0.0 ? 1.0 : 0.0));
  } else {
    // from below: Snell's window shows the sky (or whatever is above, on screen), outside it the depths
    vec3 nv = -N;
    vec3 t = refract(rd, nv, 1.333);
    vec3 through = vec3(0.0);
    if (dot(t, t) > 0.0) {
      t = normalize(t);
      through = waterSkyReflection(t, up, 0.02);
      float sw;
      vec3 above = waterSSR(P, t, uViewProjNoJitter, near, sw);
      through = mix(through, above, sw);
    }
    // outside the window the surface mirrors what is under it (a pool's walls and floor; the open sea's depths)
    float rw;
    vec3 mirrored = waterSSR(P, reflect(rd, nv), uViewProjNoJitter, near, rw);
    vec3 depthsSeen = depthsCol;
#if defined(BOX) || defined(FIELD) || defined(RIVER)
    depthsSeen *= 4.0;   // (shallow water: what it mirrors is a sunlit floor and walls, not the dark of the deep sea)
#endif
    depthsSeen = mix(depthsSeen, mirrored, rw);
    col = waterShadeBelow(s, rd, through, depthsSeen, sunRad * shadow, L);
  }
  outColor = vec4(col, 1.0);
  outVelocity = vec4(motionUv(fi.curClip, fi.prevClip), 0.0, 1.0);
}
#endif
