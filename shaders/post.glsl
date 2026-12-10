// post.glsl: everything drawn per pixel after the geometry: star field, the sun, gas giants, oceans (analytic spheres,
// seamless from orbit to the shore), atmospheric scattering (works from the ground and from space), then exposure +
// ACES tonemapping. Positions are camera-relative.
// The planet round the camera (uLutPlanet) uses the LUT atmosphere (atmosphere.glsl: multiple scattering, aerial
// perspective, render_sky.cpp); the others keep the analytic single-scattering model below (same density model).
// The sea with FFT waves (uWaterPlanet, render_water.cpp) is the near-field mesh close by (already in the scene); past it
// this pass draws the analytic sea with the same normal maps and material (water_common.glsl), and under its surface
// (per pixel: the wavy waterline) or in a WaterVolume the water's fog, absorption and caustics replace the air's.
// Variant CAPTURE: the sky light's cubemap faces (render_sky.cpp): no geometry and no sun disc; the planets' sunlit
// ground below the horizon (palette albedo) so the sky light has a bounce from the ground.
#include "common.glsl"
#include "atmosphere.glsl"
#include "skylight.glsl"
#include "lighting.glsl"
#include "water_common.glsl"

#ifdef VERTEX
out vec2 vUV;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  vUV = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uColor;
layout(binding = 1) uniform sampler2D uDepth;

uniform mat3 uCamRot;
uniform vec2 uTan;       // tan(fov/2) * aspect, tan(fov/2)
uniform float uNear;
uniform float uExposure;
uniform int uHdrOut;     // 1: write HDR and stop (bloom, exposure, tonemap and FXAA follow in tonemap.glsl/fxaa.glsl)
uniform int uStars;      // bit 1: procedural star dust, bit 2: its galaxy band (render_space.cpp draws the real sky)
uniform int uAtmos;
uniform float uTime;

uniform vec3 uSunPos;    // camera-relative
uniform float uSunRadius;
uniform vec3 uSunColor;  // colour * intensity

#define MAXP 8
uniform int uPlanetCount;
uniform int uLutPlanet;          // index of the planet with the LUT atmosphere (-1: none)
uniform int uWaterPlanet;        // index of the planet / flat world whose sea has the FFT waves (-1: none)
uniform vec4 uPlanet[MAXP];      // xyz centre (camera-relative), w surface radius; flat worlds: xyz = the terrain's origin, w = 0
uniform vec4 uPlanetB[MAXP];     // x atmosphere radius (flat: height; 0 = none), y sea radius (flat: sea level), z 0 rocky / 1 gas giant / 2 flat, w density
uniform vec4 uRayleigh[MAXP];    // rgb scattering colour, a mie
uniform vec4 uWater[MAXP];       // rgb water colour, a = 1 if there is an ocean
uniform vec4 uGround[MAXP];      // rgb ground albedo (the sky light's bounce), a = 1 if it has terrain
uniform mat3 uPlanetRot[MAXP];
uniform vec4 uFog;               // height fog (render_look.cpp): x density/m at its base, y 1/falloff, z camera height over the base, w on
uniform vec3 uFogUp;
uniform float uUnderground;      // 0 in the open .. 1 the camera is metres under the ground (render_sky.cpp)
// an HDRI sky (render_sky.cpp, the world's Look): 0 none, 1 the sky light only, 2 the background too
uniform int uHdri;
uniform mat3 uHdriRot;           // its frame (columns: x, up, z; camera-relative world axes)
uniform vec2 uHdriParams;        // x intensity, y the mip the sky light's capture reads
layout(binding = 16) uniform sampler2D uHdriTex;
vec3 hdriAt(vec3 rd, float lod) {
  vec3 d = transpose(uHdriRot) * rd;
  vec2 uv = vec2(atan(d.x, -d.z) * (0.5 / 3.14159265) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
  return textureLod(uHdriTex, uv, lod).rgb * uHdriParams.x;
}

vec2 raySphere(vec3 ro, vec3 rd, vec3 c, float r) {   // (near, far); near > far when missed
  vec3 oc = ro - c;
  float b = dot(oc, rd);
  float cc = dot(oc, oc) - r * r;
  float h = b * b - cc;
  if (h < 0.0) return vec2(1e30, -1e30);
  h = sqrt(h);
  return vec2(-b - h, -b + h);
}

vec3 starField(vec3 rd) {
  vec3 col = vec3(0.0);
  for (int layer = 0; layer < 3; layer++) {
    float scale = 120.0 * pow(2.2, float(layer));
    vec3 p = rd * scale;
    vec3 cell = floor(p);
    vec3 h = hash33(cell + float(layer) * 17.0);
    if (h.x > 0.92) {
      vec3 sp = cell + 0.25 + 0.5 * hash33(cell * 1.7 + 3.0);
      float d = length(p - sp);
      float b = smoothstep(0.09 + 0.05 * h.y, 0.0, d) * pow(h.z, 6.0) * (3.0 / float(layer + 1));
      vec3 tint = mix(vec3(1.0, 0.75, 0.55), vec3(0.65, 0.8, 1.0), h.y);
      col += tint * b;
    }
  }
  if ((uStars & 2) == 0) return col * 0.5;   // (the baked backdrop and real stars carry the rest)
  // the galaxy's band
  vec3 gn = normalize(vec3(0.15, 1.0, 0.35));
  float band = exp(-pow(dot(rd, gn) / 0.22, 2.0));
  float neb = fbm3(rd * 6.0) * fbm3(rd * 17.0 + 4.0);
  col += vec3(0.5, 0.45, 0.6) * band * (0.02 + 0.12 * neb);
  return col;
}

// flat worlds keep their sky on a virtual Earth-sized planet under the terrain (sunsets, night and haze for free)
const float FLAT_R = 6360000.0;

// single-scattering atmosphere along [t0, t1] of the ray, round the sphere (C, R) with top Ra
void atmosphere(int i, vec3 C, float R, float Ra, vec3 ro, vec3 rd, float tMax, inout vec3 col) {
  vec2 ta = raySphere(ro, rd, C, Ra);
  if (ta.x > ta.y || ta.y < 0.0) return;
  float t0 = max(ta.x, 0.0), t1 = min(ta.y, tMax);
  if (t1 <= t0) return;
  float thick = Ra - R;
  float Hr = thick * 0.2, Hm = thick * 0.06;
  float dens = uPlanetB[i].w;
  vec3 betaR = uRayleigh[i].rgb * 0.2 * dens / Hr;
  float betaM = 0.03 * uRayleigh[i].a * dens / Hm;
  vec3 sunDir = normalize(uSunPos - C);
  float mu = dot(rd, normalize(uSunPos - (ro + rd * t0)));
  float phaseR = 3.0 / (16.0 * PI) * (1.0 + mu * mu);
  float g = 0.76;
  float phaseM = 3.0 / (8.0 * PI) * ((1.0 - g * g) * (1.0 + mu * mu)) / ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
  const int N = 12, M = 4;
  float dt = (t1 - t0) / float(N);
  vec3 sumR = vec3(0.0), sumM = vec3(0.0);
  float odR = 0.0, odM = 0.0;
  for (int s = 0; s < N; s++) {
    vec3 p = ro + rd * (t0 + dt * (float(s) + 0.5));
    float h = max(length(p - C) - R, 0.0);
    float dr = exp(-h / Hr) * dt, dm = exp(-h / Hm) * dt;
    odR += dr;
    odM += dm;
    // light: optical depth toward the sun (blocked by the planet)
    vec2 tl = raySphere(p, sunDir, C, Ra);
    vec2 tg = raySphere(p, sunDir, C, R * 0.998);
    if (tg.x < tg.y && tg.x > 0.0) continue;
    float ldt = tl.y / float(M), lR = 0.0, lM = 0.0;
    for (int k = 0; k < M; k++) {
      float hh = max(length(p + sunDir * ldt * (float(k) + 0.5) - C) - R, 0.0);
      lR += exp(-hh / Hr) * ldt;
      lM += exp(-hh / Hm) * ldt;
    }
    vec3 tau = betaR * (odR + lR) + betaM * 1.1 * (odM + lM);
    vec3 att = exp(-tau);
    sumR += dr * att;
    sumM += dm * att;
  }
  vec3 inscatter = uSunColor * (sumR * betaR * phaseR + sumM * betaM * phaseM);
  vec3 trans = exp(-(betaR * odR + betaM * 1.1 * odM));
  if (tMax > 1e29) trans *= pow(clamp(1.0 - dot(inscatter, vec3(0.2126, 0.7152, 0.0722)) * 10.0, 0.0, 1.0), 2.0);   // (stars drown by day)
  col = col * trans + inscatter;
}

// sunlight reaching a point of the planet (surface convention: a white wall facing the sun is 1.0): reddened and cut
// by the LUT atmosphere's air when it is that planet, else by the old dusk curve
vec3 sunAt(int i, vec3 p, vec3 up, vec3 sunDir) {
  if (i == uLutPlanet && atmoActive()) {
    vec3 pu = atmoCameraTrue() + p / aRadii.z;
    return uSunColor * 0.05 * atmoTransmittanceTo(pu, sunDir);
  }
  float sunUp = dot(up, sunDir);
  return uSunColor * 0.05 * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * smoothstep(-0.12, 0.08, sunUp);
}
bool skyLightHere(int i) { return i == uPlanetCount - 1 && uSkyParams.z > 0.5; }   // the nearest planet: the captured sky is its sky

void shadeWater(int i, vec3 p, vec3 up, vec3 lp, vec3 rd, float tHit, vec3 sunDir, inout float sceneT, inout vec3 col);

void oceanWaves(int i, vec3 rd, inout float sceneT, inout vec3 col);

void ocean(int i, vec3 ro, vec3 rd, inout float sceneT, inout vec3 col) {
  if (i == uWaterPlanet && wSea.x > 0.5) {
    oceanWaves(i, rd, sceneT, col);
    return;
  }
  vec3 wc = uWater[i].rgb;
  if (uPlanetB[i].z > 1.5) {   // flat world: the sea is a plane at sea level
    if (uWater[i].a < 0.5) return;
    vec3 up = uPlanetRot[i] * vec3(0, 1, 0);
    vec3 O = uPlanet[i].xyz;
    float camH = dot(ro - O, up) - uPlanetB[i].y;
    vec3 sunDir = normalize(uSunPos);
    if (camH < 0.0) {   // underwater
      float day = smoothstep(-0.2, 0.2, dot(up, sunDir));
      col = mix(col, wc * (0.3 + 2.0 * day) * uSunColor * 0.08, 1.0 - exp(-min(sceneT, 4000.0) * 0.09));
      return;
    }
    float dn = dot(rd, up);
    if (dn > -1e-6) return;
    float t = camH / -dn;
    if (t > sceneT) return;
    vec3 p = ro + rd * t;
    shadeWater(i, p, up, transpose(uPlanetRot[i]) * (p - O), rd, t, sunDir, sceneT, col);
    return;
  }
  float Rs = uPlanetB[i].y;
  if (Rs <= 0.0) return;
  vec3 C = uPlanet[i].xyz;
  vec2 t = raySphere(ro, rd, C, Rs);
  bool inside = length(ro - C) < Rs;
  vec3 sunDir = normalize(uSunPos - C);
  if (inside) {   // underwater: fog toward the deep colour
    float d = min(sceneT, max(t.y, 0.0));
    float day = smoothstep(-0.2, 0.2, dot(normalize(ro - C), sunDir));
    col = mix(col, wc * (0.3 + 2.0 * day) * uSunColor * 0.08, 1.0 - exp(-d * 0.09));
    return;
  }
  if (t.x > t.y || t.x < 0.0 || t.x > sceneT) return;
  vec3 p = ro + rd * t.x;
  // waves: noise gradient in the planet's own frame (they stay put as it turns)
  shadeWater(i, p, normalize(p - C), transpose(uPlanetRot[i]) * (p - C), rd, t.x, sunDir, sceneT, col);
}

void shadeWater(int i, vec3 p, vec3 up, vec3 lp, vec3 rd, float tHit, vec3 sunDir, inout float sceneT, inout vec3 col) {
  vec3 wc = uWater[i].rgb;
  vec3 n = up;
  float e = 0.15;
  vec3 q = lp * 0.35 + vec3(uTime * 0.25, 0.0, uTime * 0.18);
  float h0 = vnoise(q), hx = vnoise(q + vec3(e, 0, 0)), hz = vnoise(q + vec3(0, 0, e));
  vec3 wn = uPlanetRot[i] * vec3(h0 - hx, 0.0, h0 - hz) * 0.9;
  wn *= 1.0 / (1.0 + tHit * 0.0025);   // far waves are smaller than a pixel: flatten them (no sparkle)
  n = normalize(n + wn - up * dot(wn, up));
  float depth = sceneT - tHit;
  float day = smoothstep(-0.15, 0.15, dot(up, sunDir));
  vec3 lit = uSunColor * 0.05 * (0.15 + 0.85 * day);
  vec3 skyRefl = (uRayleigh[i].rgb * 0.45 + vec3(0.12)) * lit * 1.3 + vec3(0.01) * day;   // a darker, deeper sea
  vec3 sunHere = uSunColor * day;
  if (skyLightHere(i)) {   // lit by the real sky: the captured sky light, the sun through the air
    vec3 s = sunAt(i, p, up, sunDir);
    lit = s * max(dot(up, sunDir), 0.0) + skyIrradiance(up);
    vec3 r = reflect(rd, n);
    r = normalize(r + up * max(0.02 - dot(r, up), 0.0));   // (waves never reflect the ground under the sea)
    skyRefl = textureLod(uSkySpec, r, 0.6).rgb;
    sunHere = s * 20.0;
  }
  vec3 deep = wc * lit * 2.2;
  vec3 under = mix(col, deep, 1.0 - exp(-depth * 0.12));
  under = mix(under, deep, 0.35 * (1.0 - exp(-depth * 0.02)));
  float fres = 0.02 + 0.98 * pow(1.0 - max(dot(-rd, n), 0.0), 5.0);
  float spec = pow(max(dot(reflect(rd, n), sunDir), 0.0), 600.0) * day;
  col = mix(under, skyRefl, fres) + sunHere * spec * 0.6;
  // shoreline foam
  col += vec3(0.9) * lit * 6.0 * smoothstep(0.6, 0.0, depth) * (0.5 + 0.5 * vnoise(lp * 2.0 + uTime));
  sceneT = tHit;
}

// the sea with FFT waves, past the near-field mesh: the still plane / sphere with the waves' normals and foam (fading
// with distance), the same light as the mesh (water_common.glsl)
void oceanWaves(int i, vec3 rd, inout float sceneT, inout vec3 col) {
  if (wWind.w > 0.0) return;   // (under the waves: the mesh round the camera and the underwater fog do it)
  float camH = max(wNear.w, 0.02);   // (in a trough under the still level: the far sea as from just above it)
  vec3 up, P;
  float t;
  if (wSea.x < 1.5) {
    up = wRot1.xyz;
    float dn = dot(rd, up);
    if (dn > -1e-6) return;
    t = camH / -dn;
  } else {
    vec2 h = raySphere(vec3(0.0), rd, wCenter.xyz, wSea.y);
    if (h.x > h.y || h.y < 0.0) return;
    t = h.x > 0.0 ? h.x : h.y;   // (from a trough under the still sphere: where the ray comes out of it)
    up = normalize(rd * t - wCenter.xyz);
  }
  if (t > sceneT) return;
  P = rd * t;
  if (waterInNearField(P)) return;   // the mesh is there
  float strength = mix(0.35, 1.0, exp(-t * 0.004));
  vec3 N = up;
  float foam = 0.0;
  vec2 q = vec2(0.0);
  if (wTile.w > 0.5) {
    if (wSea.x < 1.5) {
      waterLattice(P, q);
      vec3 g = waterGradFlat(q, strength);
      N = normalize(up - wTanU.xyz * g.x - wTanV.xyz * g.y);
      foam = waterWhitecap(g.z * wAbsorb.w, waterFoldFlat(q) * min(wAbsorb.w, 1.5), q, wWind.xy, uTime) * exp(-t * 0.004);
    } else {
      mat3 R = waterPlanetRot();
      vec3 lp = transpose(R) * (P - wCenter.xyz);
      vec3 n = normalize(lp);
      vec4 ns = waterNormalSphere(lp, n, strength);
      N = R * ns.xyz;
      foam = waterWhitecapSphere(ns.w * wAbsorb.w, lp, n, wWind.xy, uTime) * exp(-t * 0.004);
    }
  }
  vec3 sunDir = normalize(uSunPos - P);
  vec3 sun = sunAt(i, P, up, sunDir);
  float rough = 0.045 + min(t * 0.0002, 0.08);
  WaterSurf s;
  s.P = P;
  s.N = N;
  s.up = up;
  s.foam = foam;
  s.crest = 0.0;
  s.rough = rough;
  vec3 depths = waterDepthsColor(wColor.rgb, sun, sunDir, up);
  float thick = sceneT > 1e29 ? 1e4 : sceneT - t;
  if (!waterFlag(1)) thick = 1e4;
  vec3 under = waterAbsorb(col, thick, thick * max(-dot(rd, up), 0.0), wAbsorb.rgb, depths);
  vec3 refl = waterSkyReflection(reflect(rd, N), up, rough);
  col = waterShadeAbove(s, rd, under, refl, sun, sunDir, wColor.rgb);
  sceneT = t;
}

void gasGiant(int i, vec3 ro, vec3 rd, inout float sceneT, inout vec3 col) {
  vec3 C = uPlanet[i].xyz;
  vec2 t = raySphere(ro, rd, C, uPlanet[i].w);
  if (t.x > t.y || t.x < 0.0 || t.x > sceneT) return;
  vec3 p = ro + rd * t.x;
  vec3 n = normalize(p - C);
  vec3 lp = transpose(uPlanetRot[i]) * n;
  float lat = lp.y;
  float bands = sin(lat * 22.0 + fbm3(lp * 4.0) * 3.0) * 0.5 + 0.5;
  vec3 base = uRayleigh[i].rgb;
  vec3 c = mix(base, base.zyx * 0.8 + 0.2, bands * 0.6) * (0.75 + 0.5 * fbm3(lp * 9.0 + vec3(uTime * 0.01, 0, 0)));
  float ndl = max(dot(n, normalize(uSunPos - C)), 0.0);
  col = c * uSunColor * 0.05 * (ndl + 0.02);
  sceneT = t.x;
}

#ifdef CAPTURE
// the sky light's view of a planet's solid ground: a sphere at its radius (flat worlds: the plane of the terrain),
// coloured by its palette, lit by the sun through the air and by the last capture's sky light
void captureGround(int i, vec3 ro, vec3 rd, inout float sceneT, inout vec3 col) {
  if (uGround[i].a < 0.5) return;
  float t = -1.0;
  vec3 up;
  bool isFlat = uPlanetB[i].z > 1.5;
  if (isFlat) {
    up = uPlanetRot[i] * vec3(0, 1, 0);
    float camH = dot(ro - uPlanet[i].xyz, up), dn = dot(rd, up);
    if (dn < -1e-4 && camH > 0.0) t = camH / -dn;
    else if (camH <= 0.0 && dn < 0.0) t = 0.5;   // (below the plane: the ground is right here)
  } else {
    // (a camera in a basin below the planet's radius sees a horizon a little below it, not ground all round)
    float Rg = min(uPlanet[i].w, length(ro - uPlanet[i].xyz) - 2.0);
    vec2 s = raySphere(ro, rd, uPlanet[i].xyz, Rg);
    if (s.x < s.y && s.y > 0.0) t = max(s.x, 0.5);
  }
  if (t <= 0.0 || t > sceneT) return;
  vec3 p = ro + rd * t;
  vec3 n = isFlat ? up : normalize(p - uPlanet[i].xyz);
  vec3 L = normalize(uSunPos - p);
  vec3 sun = sunAt(i, p, n, L) * max(dot(n, L), 0.0);
  col = uGround[i].rgb * (sun + skyIrradiance(n));
  sceneT = t;
}
#endif

void main() {
  vec2 ndc = vUV * 2.0 - 1.0;
  vec3 rdv = normalize(vec3(ndc.x * uTan.x, ndc.y * uTan.y, -1.0));
  vec3 rd = uCamRot * rdv;
#ifdef CAPTURE
  float depth = 0.0;
  vec3 col = vec3(0.0);
#else
  float depth = texture(uDepth, vUV).r;
  vec3 col = texture(uColor, vUV).rgb;
#endif
  float sceneT = depth > 0.0 ? (uNear / depth) / (-rdv.z) : 1e30;
  vec3 ro = vec3(0.0);
#ifdef CAPTURE
  bool hdriSky = uHdri >= 1;
#else
  bool hdriSky = uHdri == 2;
#endif

  if (depth <= 0.0 && !hdriSky) {   // nothing drawn here: space (the real stars and backdrop are already in uColor)
    col += uStars != 0 ? starField(rd) : vec3(0.0);
#ifndef CAPTURE   // (the sun lights surfaces directly: not part of the sky light)
    vec2 ts = raySphere(ro, rd, uSunPos, uSunRadius);
    if (ts.x < ts.y && ts.x > 0.0) { col = uSunColor * 6.0; sceneT = ts.x; }
    float sd = max(dot(rd, normalize(uSunPos)), 0.0);
    col += uSunColor * (pow(sd, 2000.0) * 2.0 + pow(sd, 60.0) * 0.02);
#endif
  }
#ifndef CAPTURE
  // under water (the FFT sea's waves, or the WaterVolume the camera is in): decided per pixel at the near plane, so the
  // waterline across the view follows the waves; the water's fog replaces the air's
  if (waterFlag(8) && (wWind.w > -4.0 || wBoxC.w > 0.5)) {
    vec3 Pn = rd * (wCam.z / max(-rdv.z, 1e-3));
    bool under = false, box = false;
    float surfH = 0.0, pixH = 0.0;
    vec3 up = vec3(0.0, 1.0, 0.0);
    if (uWaterPlanet >= 0 && wSea.x > 0.5 && wWind.w > -4.0) {
      if (wSea.x < 1.5) {
        up = wRot1.xyz;
        pixH = dot(Pn - wCenter.xyz, up);
      } else {
        up = normalize(Pn - wCenter.xyz);
        pixH = length(Pn - wCenter.xyz) - wSea.y;
      }
      surfH = waterHeightAt(Pn);
      under = pixH < surfH;
    }
    if (!under && wBoxC.w > 0.5) {
      mat3 BR = mat3(wBoxRot0.xyz, wBoxRot1.xyz, wBoxRot2.xyz);
      vec3 halfExt = vec3(wBoxRot0.w, wBoxRot1.w, wBoxRot2.w);
      vec3 l = transpose(BR) * (Pn - wBoxC.xyz);
      if (all(lessThan(abs(l), halfExt))) {
        under = box = true;
        up = BR[1];
        pixH = l.y;
        surfH = halfExt.y;
      }
    }
    if (under) {
      // the view wavers (DokuQuest's warp), then the scene through that much water
      vec2 uv2 = vUV + vec2(sin(vUV.y * 23.0 + uTime * 2.3) + 0.5 * sin(vUV.y * 41.0 - uTime * 3.1),
                            cos(vUV.x * 19.0 + uTime * 1.9) + 0.5 * cos(vUV.x * 37.0 + uTime * 2.7)) * 0.0018;
      uv2 = clamp(uv2, vec2(0.001), vec2(0.999));
      float d2 = texture(uDepth, uv2).r;
      vec3 c2 = texture(uColor, uv2).rgb;
      float t2 = d2 > 0.0 ? (uNear / d2) / (-rdv.z) : 1e30;
      float dist = min(t2, 3000.0);
      vec3 wcol = box ? wBoxColor.rgb : wColor.rgb;
      float clar = box ? wBoxColor.w : wColor.w;
      vec3 absorb = box ? waterAbsorbOf(wcol, clar) : wAbsorb.rgb;
      if (box) {   // a box's water ends at its sides
        mat3 BR = mat3(wBoxRot0.xyz, wBoxRot1.xyz, wBoxRot2.xyz);
        vec3 halfExt = vec3(wBoxRot0.w, wBoxRot1.w, wBoxRot2.w);
        vec3 lo = transpose(BR) * (-wBoxC.xyz), ld = transpose(BR) * rd;
        vec3 tA = (-halfExt - lo) / ld, tB = (halfExt - lo) / ld;
        vec3 tFar = max(tA, tB);
        dist = min(dist, min(min(tFar.x, tFar.y), tFar.z));
      }
      vec3 sunDir = normalize(uSunPos);
      float camDepth = max(surfH - pixH, 0.0);
      vec3 sunTop = uSunColor * 0.05 * smoothstep(-0.12, 0.08, dot(up, sunDir));
      if (atmoActive()) sunTop = uSunColor * 0.05 * atmoTransmittanceTo(atmoCameraTrue(), sunDir);
      // the light down here: sun and sky through the water above
      vec3 down = exp(-absorb * camDepth);
      vec3 depths = waterDepthsColor(wcol, sunTop * down, sunDir, up) * mix(vec3(1.0), down, 0.5);
      // sunlight netted on what lies under the waves
      if (t2 < 1e29) {
        vec3 Pg = rd * t2;
        float gd = camDepth + dot(-Pg, up);   // its depth under the surface
        vec3 Tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), Bx = cross(up, Tx);
        float cz = waterCaustics(vec2(dot(Pg, Tx), dot(Pg, Bx)) + wCam.xy, gd, uTime);
        c2 *= 1.0 + cz * 1.3 * max(dot(up, sunDir), 0.0);
      }
      float gDown = t2 < 1e29 ? max(camDepth + dot(-rd * t2, up), 0.0) : 0.0;
      col = waterAbsorb(c2, dist, gDown, absorb, depths);
      // a light glow toward the sun, scattered by the water
      col += depths * 0.6 * pow(max(dot(rd, sunDir), 0.0), 6.0);
      // the meniscus: a dark, blurred line where the waterline crosses the lens
      col *= 1.0 - 0.45 * (1.0 - smoothstep(0.0, 0.025, abs(surfH - pixH)));
#ifndef CAPTURE
      if (uHdrOut != 0) { outColor = vec4(col, 1.0); return; }
#endif
      col *= uExposure;
      col = acesTonemap(col);
      outColor = vec4(pow(col, vec3(1.0 / 2.2)), 1.0);
      return;
    }
  }
#endif
#ifndef CAPTURE
  // (polishB) air that sees no sky - caves, closed rooms - holds no sunlit haze: the GI's sky share at the surface
  // (render_gi.cpp) fades the atmosphere's in-scattering and the height fog out where it is (near) zero
  float giAir = 1.0;
  if (depth > 0.0 && uGiParams.x > 0.0) {
    vec3 ge;
    if (giIrradiance(rd * sceneT, -rd, ge)) giAir = smoothstep(0.02, 0.25, gGiVis);
  }
  if (depth > 0.0) giAir = min(giAir, 1.0 - uUnderground);   // (without the GI too: the camera is under the ground)
#endif
  // planets were sorted far to near on the CPU
  for (int i = 0; i < uPlanetCount; i++) {
    bool isFlat = uPlanetB[i].z > 1.5;   // ("flat" is a GLSL keyword)
    if (!isFlat && uPlanetB[i].z > 0.5) gasGiant(i, ro, rd, sceneT, col);
#ifdef CAPTURE
    if (uPlanetB[i].z < 0.5 || isFlat) captureGround(i, ro, rd, sceneT, col);
#else
    ocean(i, ro, rd, sceneT, col);
#endif
    if (uAtmos == 0 || uPlanetB[i].x <= 0.0 || (hdriSky && sceneT >= 1e29)) continue;
    if (i == uLutPlanet && atmoActive()) {
#ifdef CAPTURE
      atmosphereApply(rd, sceneT, vUV, false, col);
#else
      vec3 c0 = col;
      atmosphereApply(rd, sceneT, vUV, true, col);
      col = mix(c0, col, giAir);
#endif
    } else if (isFlat) {
      vec3 up = uPlanetRot[i] * vec3(0, 1, 0);
      vec3 C = uPlanet[i].xyz - up * FLAT_R;
#ifndef CAPTURE
      vec3 c0 = col;
#endif
      atmosphere(i, C, FLAT_R, FLAT_R + uPlanetB[i].x, ro, rd, min(sceneT, 2.0e6), col);
#ifndef CAPTURE
      col = mix(c0, col, giAir);
#endif
    } else {
#ifndef CAPTURE
      vec3 c0 = col;
#endif
      atmosphere(i, uPlanet[i].xyz, uPlanet[i].w, uPlanetB[i].x, ro, rd, sceneT, col);
#ifndef CAPTURE
      col = mix(c0, col, giAir);
#endif
    }
  }
  if (hdriSky && sceneT >= 1e29) {   // the HDRI where nothing else is
#ifdef CAPTURE
    col = hdriAt(rd, uHdriParams.y);
#else
    col = hdriAt(rd, 0.0);
#endif
  }
#ifndef CAPTURE
  // height fog: thick in the valleys, thinning upward, coloured by the sky right behind what it hides (so far land
  // fades into the horizon's exact colour, at noon and at sunset)
  if (uFog.w > 0.5) {
    float dy = dot(rd, uFogUp);
    float t = min(sceneT, 2.0e5);
    float k = uFog.y, h0 = uFog.z;
    float od = abs(dy) > 1e-4 ? uFog.x * exp(-h0 * k) * (1.0 - exp(-t * dy * k)) / (dy * k) : uFog.x * exp(-h0 * k) * t;
    float amt = (1.0 - exp(-max(od, 0.0))) * giAir;
    vec3 hr = normalize(rd - uFogUp * dy + uFogUp * 0.035);
    vec3 fogCol = uLutPlanet >= 0 && atmoActive() ? skyViewLuminance(hr) : skyAverage();
    col = mix(col, fogCol, amt);
  }
#endif
#ifdef CAPTURE
  outColor = vec4(min(col, vec3(64.0)), 1.0);
#else
  if (uHdrOut != 0) { outColor = vec4(col, 1.0); return; }
  col *= uExposure;
  col = acesTonemap(col);
  col = pow(col, vec3(1.0 / 2.2));
  col += (hash13(vec3(gl_FragCoord.xy, 0.0)) - 0.5) / 255.0;   // dither (no banding in the sky); (polishB) the same each frame: after TAA a changing one is only flicker (the retro colour reduction blew it up into steps)
  outColor = vec4(col, 1.0);
#endif
}
#endif
