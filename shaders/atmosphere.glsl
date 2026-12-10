// atmosphere.glsl: the LUT atmosphere of the planet nearest the camera (engine/render_sky.cpp), shared by the LUT
// builders (sky_lut.glsl), the sky/haze pass (post.glsl), the sky light capture, clouds and particles.
// Units: "sky units", one hundredth of the atmosphere's thickness (engine sets aRadii.z = metres per unit), so every
// planet, from a 2 km rock to the flat world's 6,360 km virtual Earth, has an Earth-like 100-unit-thick shell and the
// same well-conditioned numbers. Positions are relative to the planet's centre in world axes (camera-relative frame).
// Light: the sun's illuminance is the post pass's "colour x intensity" (sky units of radiance), so the sky matches the
// analytic model still used for far planets (post.glsl atmosphere()) and the clouds.
//
// Ported from Wicked Engine WickedEngine/shaders/skyAtmosphere.hlsli (MIT, Copyright (c) Turanszki Janos), itself
// based on Sebastien Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique" (EGSR 2020)
// and https://github.com/sebh/UnrealEngineSkyAtmosphere (MIT). Changes: GLSL 4.5, one parameter block (std140,
// binding 3), Kosmos's density model (scale heights 20% / 6% of the shell, optical depth set by the Atmosphere
// component), Kosmos's camera-relative frames; shadow and cloud-shadow terms dropped.
#ifndef KOSMOS_ATMOSPHERE
#define KOSMOS_ATMOSPHERE
#include "common.glsl"

layout(std140, binding = 3) uniform AtmoParams {
  vec4 aRadii;      // x bottom radius, y top radius (sky units), z metres per unit, w 1 when a LUT atmosphere is active
  vec4 aRayleigh;   // rgb Rayleigh scattering per unit at the ground, w -1 / scale height
  vec4 aMie;        // rgb Mie scattering, w -1 / scale height
  vec4 aMieExt;     // rgb Mie extinction, w phase g
  vec4 aOzone;      // rgb ozone absorption (a tent 10..40 % up the shell), w unused
  vec4 aGround;     // rgb ground albedo (multiple scattering bounce), w aerial perspective range (units)
  vec4 aSun;        // rgb sun illuminance (post units), w cos(sun angular radius)
  vec4 aSunDir;     // xyz toward the sun, w sun disc on (1) / off (0)
  vec4 aCam;        // xyz camera relative to the centre (units), w camera view height (units, clamped above ground)
  vec4 aTan;        // xy tan(fov/2) * (aspect, 1), zw jitter (ndc) of the main view
  mat4 aCamRot;     // columns: camera right, up, back (world); [3].x = 1 inside the atmosphere
};

const vec2 TRANSMITTANCE_RES = vec2(256.0, 64.0);
const vec2 MULTISCAT_RES = vec2(32.0, 32.0);
const vec2 SKYVIEW_RES = vec2(192.0, 108.0);
const float AP_SLICES = 32.0;
const float PLANET_OFFSET = 0.01;   // 1/10000 of the shell: float safety above the ground

layout(binding = 14) uniform sampler2D tTransmittance;
layout(binding = 11) uniform sampler2D tMultiScat;
layout(binding = 15) uniform sampler2D tSkyView;
layout(binding = 13) uniform sampler3D tAerial;

float fromUnitToSubUvs(float u, float res) { return (u + 0.5 / res) * (res / (res + 1.0)); }
float fromSubUvsToUnit(float u, float res) { return (u - 0.5 / res) * (res / (res - 1.0)); }

// ---- LUT parameterisations (Bruneton 2017 for transmittance; Hillaire 2020 for the sky view) ----------------------
void uvToTransmittanceParams(out float viewHeight, out float viewZenithCos, vec2 uv) {
  float Rb = aRadii.x, Rt = aRadii.y;
  float H = sqrt(Rt * Rt - Rb * Rb);
  float rho = H * uv.y;
  viewHeight = sqrt(rho * rho + Rb * Rb);
  float dmin = Rt - viewHeight, dmax = rho + H;
  float d = dmin + uv.x * (dmax - dmin);
  viewZenithCos = d == 0.0 ? 1.0 : (H * H - rho * rho - d * d) / (2.0 * viewHeight * d);
  viewZenithCos = clamp(viewZenithCos, -1.0, 1.0);
}
vec2 transmittanceParamsToUv(float viewHeight, float viewZenithCos) {
  float Rb = aRadii.x, Rt = aRadii.y;
  float H = sqrt(max(0.0, Rt * Rt - Rb * Rb));
  float rho = sqrt(max(0.0, viewHeight * viewHeight - Rb * Rb));
  float disc = viewHeight * viewHeight * (viewZenithCos * viewZenithCos - 1.0) + Rt * Rt;
  float d = max(0.0, -viewHeight * viewZenithCos + sqrt(max(disc, 0.0)));
  float dmin = Rt - viewHeight, dmax = rho + H;
  return vec2((d - dmin) / max(dmax - dmin, 1e-6), rho / H);
}
void uvToSkyViewParams(out float viewZenithCos, out float lightViewCos, float viewHeight, vec2 uv) {
  uv = vec2(fromSubUvsToUnit(uv.x, SKYVIEW_RES.x), fromSubUvsToUnit(uv.y, SKYVIEW_RES.y));
  float vHorizon = sqrt(max(viewHeight * viewHeight - aRadii.x * aRadii.x, 0.0));
  float cosBeta = vHorizon / viewHeight;
  float beta = acos(clamp(cosBeta, -1.0, 1.0));
  float zenithHorizon = PI - beta;
  if (uv.y < 0.5) {
    float c = 1.0 - 2.0 * uv.y;
    c *= c;
    viewZenithCos = cos(zenithHorizon * (1.0 - c));
  } else {
    float c = uv.y * 2.0 - 1.0;
    c *= c;
    viewZenithCos = cos(zenithHorizon + beta * c);
  }
  float c = uv.x * uv.x;
  lightViewCos = -(c * 2.0 - 1.0);
}
vec2 skyViewParamsToUv(bool hitsGround, float viewZenithCos, float lightViewCos, float viewHeight) {
  float vHorizon = sqrt(max(viewHeight * viewHeight - aRadii.x * aRadii.x, 0.0));
  float cosBeta = vHorizon / viewHeight;
  float beta = acos(clamp(cosBeta, -1.0, 1.0));
  float zenithHorizon = PI - beta;
  vec2 uv;
  if (!hitsGround) {
    float c = acos(clamp(viewZenithCos, -1.0, 1.0)) / zenithHorizon;
    c = 1.0 - sqrt(abs(1.0 - c));
    uv.y = c * 0.5;
  } else {
    float c = (acos(clamp(viewZenithCos, -1.0, 1.0)) - zenithHorizon) / beta;
    uv.y = sqrt(abs(c)) * 0.5 + 0.5;
  }
  uv.x = sqrt(clamp(-lightViewCos * 0.5 + 0.5, 0.0, 1.0));
  return vec2(fromUnitToSubUvs(uv.x, SKYVIEW_RES.x), fromUnitToSubUvs(uv.y, SKYVIEW_RES.y));
}

// ---- the medium ---------------------------------------------------------------------------------------------------
struct Medium {
  vec3 scattering, extinction, scatMie, scatRay;
};
Medium sampleMedium(vec3 p) {
  float h = max(length(p) - aRadii.x, 0.0);
  float dRay = exp(aRayleigh.w * h), dMie = exp(aMie.w * h);
  float hf = h / max(aRadii.y - aRadii.x, 1e-3) * 100.0;   // height in hundredths of the shell (Earth: km)
  float dOzo = clamp(hf < 25.0 ? hf / 15.0 - 2.0 / 3.0 : 8.0 / 3.0 - hf / 15.0, 0.0, 1.0);
  Medium m;
  m.scatMie = dMie * aMie.rgb;
  m.scatRay = dRay * aRayleigh.rgb;
  m.scattering = m.scatMie + m.scatRay;
  m.extinction = dMie * aMieExt.rgb + m.scatRay + dOzo * aOzone.rgb;
  return m;
}

float rayleighPhase(float c) { return 3.0 / (16.0 * PI) * (1.0 + c * c); }
float cornetteShanks(float g, float c) {   // Mie
  float k = 3.0 / (8.0 * PI) * (1.0 - g * g) / (2.0 + g * g);
  return k * (1.0 + c * c) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
}

// (near, far) along the ray against a sphere at the origin; (-1, -1) when missed
vec2 atmoSphere(vec3 ro, vec3 rd, float r) {
  float b = dot(ro, rd), c = dot(ro, ro) - r * r, h = b * b - c;
  if (h < 0.0) return vec2(-1.0);
  h = sqrt(h);
  return vec2(-b - h, -b + h);
}
float atmoNearest(vec3 ro, vec3 rd, float r) {
  vec2 s = atmoSphere(ro, rd, r);
  if (s.x < 0.0 && s.y < 0.0) return -1.0;
  if (s.x < 0.0) return max(0.0, s.y);
  if (s.y < 0.0) return max(0.0, s.x);
  return max(0.0, min(s.x, s.y));
}
bool moveToTop(inout vec3 p, vec3 rd) {
  float h = length(p);
  if (h > aRadii.y) {
    float t = atmoNearest(p, rd, aRadii.y);
    if (t < 0.0) return false;
    p = p + rd * t - (p / h) * PLANET_OFFSET;
  }
  return true;
}

vec3 lutTransmittance(float h, float sunZenithCos) {
  return textureLod(tTransmittance, transmittanceParamsToUv(h, sunZenithCos), 0.0).rgb;
}
// a point at or under the ground sphere (basins and sea floors below the reference radius, a point right on it) lifted
// onto it: the sun and the air there are the ground's
vec3 liftToGround(vec3 p) {
  float l = length(p), g = aRadii.x + PLANET_OFFSET;
  return l < g ? p * (g / max(l, 1e-6)) : p;
}
// light left after crossing the air from p (units, from the centre) toward d; 0 when the planet is in the way
vec3 atmoTransmittanceTo(vec3 p, vec3 d) {
  p = liftToGround(p);
  vec2 g = atmoSphere(p, d, aRadii.x);
  if (g.x > 0.0 || g.y > 0.0) return vec3(0.0);
  float h = length(p);
  return lutTransmittance(max(h, aRadii.x + PLANET_OFFSET), dot(d, p / h));
}
vec3 lutMultiScat(vec3 p, float sunZenithCos) {
  vec2 uv = clamp(vec2(sunZenithCos * 0.5 + 0.5, (length(p) - aRadii.x) / (aRadii.y - aRadii.x)), 0.0, 1.0);
  uv = vec2(fromUnitToSubUvs(uv.x, MULTISCAT_RES.x), fromUnitToSubUvs(uv.y, MULTISCAT_RES.y));
  return textureLod(tMultiScat, uv, 0.0).rgb;
}

struct ScatterResult {
  vec3 L;              // light scattered toward the eye
  vec3 transmittance;  // what is left of the light behind
  vec3 multiScatAs1;   // (multiple-scattering LUT build)
};

// Integrate single (+ approximated multiple) scattering along a ray from p (units, from the centre) toward rd, up to
// the atmosphere's exit, the ground, or tLimit. sunIllum = 1 for transfer functions. LUT_BUILD skips the LUT reads it
// is computing.
ScatterResult integrateScattering(vec3 p, vec3 rd, vec3 sunDir, vec3 sunIllum, float tLimit, float sampleCount,
                                  bool variableSamples, bool mieRayPhase, bool useMultiScat, bool useTransLut, bool ground) {
  ScatterResult r;
  r.L = vec3(0.0);
  r.transmittance = vec3(1.0);
  r.multiScatAs1 = vec3(0.0);
  if (length(p) <= aRadii.x) return r;
  float tBottom = atmoNearest(p, rd, aRadii.x), tTop = atmoNearest(p, rd, aRadii.y), tMax = 0.0;
  if (tBottom < 0.0) {
    if (tTop < 0.0) return r;
    tMax = tTop;
  } else tMax = tTop > 0.0 ? min(tTop, tBottom) : tBottom;
  tMax = min(tMax, tLimit);
  float count = sampleCount, countFloor = sampleCount, tMaxFloor = tMax;
  if (variableSamples) {
    count = mix(4.0, sampleCount, clamp(tMax * 0.01, 0.0, 1.0));
    countFloor = floor(count);
    tMaxFloor = tMax * countFloor / count;
  }
  float cosTheta = dot(sunDir, rd);
  float miePhase = cornetteShanks(aMieExt.w, cosTheta);
  float rayPhase = rayleighPhase(cosTheta);
  const float uniformPhase = 1.0 / (4.0 * PI);
  vec3 L = vec3(0.0), throughput = vec3(1.0), od = vec3(0.0);
  float t = 0.0, dt = tMax / count;
  for (float s = 0.0; s < count; s += 1.0) {
    if (variableSamples) {
      float t0 = s / countFloor, t1 = (s + 1.0) / countFloor;
      t0 = t0 * t0;
      t1 = t1 * t1;
      t0 = tMaxFloor * t0;
      t1 = t1 > 1.0 ? tMax : tMaxFloor * t1;
      t = t0 + (t1 - t0) * 0.3;
      dt = t1 - t0;
    } else {
      float nt = tMax * (s + 0.3) / count;
      dt = nt - t;
      t = nt;
    }
    vec3 P = p + rd * t;
    float h = length(P);
    Medium m = sampleMedium(P);
    vec3 sampleOd = m.extinction * dt;
    vec3 sampleT = exp(-sampleOd);
    od += sampleOd;
    vec3 up = P / h;
    float sunZenithCos = dot(sunDir, up);
    vec3 toSun = useTransLut ? lutTransmittance(h, sunZenithCos) : vec3(1.0);
    vec3 phaseScat = mieRayPhase ? m.scatMie * miePhase + m.scatRay * rayPhase : m.scattering * uniformPhase;
    float tEarth = atmoNearest(P, sunDir, aRadii.x - PLANET_OFFSET);   // the planet's shadow
    float earthShadow = tEarth >= 0.0 ? 0.0 : 1.0;
    vec3 ms = useMultiScat ? lutMultiScat(P, sunZenithCos) : vec3(0.0);
    vec3 S = sunIllum * (earthShadow * toSun * phaseScat + ms * m.scattering);
    vec3 ext = max(m.extinction, vec3(1e-7));
    r.multiScatAs1 += throughput * (m.scattering - m.scattering * sampleT) / ext;
    L += throughput * (S - S * sampleT) / ext;   // analytic integration over the step (Frostbite)
    throughput *= sampleT;
  }
  if (ground && tMax == tBottom && tBottom > 0.0) {   // light bounced off the ground (multiple scattering LUT)
    vec3 P = p + rd * tBottom;
    float h = length(P);
    vec3 up = P / h;
    float sunZenithCos = dot(sunDir, up);
    vec3 toSun = useTransLut ? lutTransmittance(h, sunZenithCos) : vec3(1.0);
    L += sunIllum * toSun * throughput * clamp(sunZenithCos, 0.0, 1.0) * aGround.rgb / PI;
  }
  r.L = L;
  r.transmittance = throughput;
  return r;
}

// The haze in front of something the camera sees: from p (units, from the centre) along rd for tLimit units. The
// straight path is never cut where it dips under the ground sphere: the terrain the atmosphere is defined over lies
// above AND below that sphere (basins, sea floors and valleys under the reference radius, and the camera standing in
// one), and cutting the path there left everything below the camera's horizontal without haze, a hard horizontal
// line against the hazed land above it. Samples under the sphere use the air and the sunlight of the ground above them.
ScatterResult integrateHaze(vec3 p, vec3 rd, float tLimit, float sampleCount, bool variableSamples) {
  ScatterResult r;
  r.L = vec3(0.0);
  r.transmittance = vec3(1.0);
  r.multiScatAs1 = vec3(0.0);
  float tTop = atmoNearest(p, rd, aRadii.y);
  float tMax = min(tTop < 0.0 ? 0.0 : tTop, tLimit);
  if (tMax <= 0.0) return r;
  float count = sampleCount, countFloor = sampleCount, tMaxFloor = tMax;
  if (variableSamples) {
    count = mix(4.0, sampleCount, clamp(tMax * 0.01, 0.0, 1.0));
    countFloor = floor(count);
    tMaxFloor = tMax * countFloor / count;
  }
  vec3 sunDir = aSunDir.xyz;
  float cosTheta = dot(sunDir, rd);
  float miePhase = cornetteShanks(aMieExt.w, cosTheta), rayPhase = rayleighPhase(cosTheta);
  vec3 L = vec3(0.0), throughput = vec3(1.0);
  float t = 0.0, dt = tMax / count;
  for (float s = 0.0; s < count; s += 1.0) {
    if (variableSamples) {
      float t0 = s / countFloor, t1 = (s + 1.0) / countFloor;
      t0 = tMaxFloor * t0 * t0;
      t1 = t1 > 1.0 ? tMax : tMaxFloor * t1 * t1;
      t = t0 + (t1 - t0) * 0.3;
      dt = t1 - t0;
    } else {
      float nt = tMax * (s + 0.3) / count;
      dt = nt - t;
      t = nt;
    }
    vec3 P = liftToGround(p + rd * t);
    float h = length(P);
    Medium m = sampleMedium(P);
    vec3 sampleT = exp(-m.extinction * dt);
    float sunZenithCos = dot(sunDir, P / h);
    float earthShadow = atmoNearest(P, sunDir, aRadii.x - PLANET_OFFSET) >= 0.0 ? 0.0 : 1.0;
    vec3 S = aSun.rgb * (earthShadow * lutTransmittance(h, sunZenithCos) * (m.scatMie * miePhase + m.scatRay * rayPhase) +
                         lutMultiScat(P, sunZenithCos) * m.scattering);
    vec3 ext = max(m.extinction, vec3(1e-7));
    L += throughput * (S - S * sampleT) / ext;
    throughput *= sampleT;
  }
  r.L = L;
  r.transmittance = throughput;
  return r;
}

// ---- lookups for the passes that draw the world ----------------------------------------------------------------------
// the camera as the LUTs see it (units, from the centre; snapped just above the ground when below it)
vec3 atmoCamera() { return aCam.xyz * (aCam.w / max(length(aCam.xyz), 1e-6)); }
// where the camera really is (units, from the centre): it may stand below the ground sphere. Haze and points the
// camera sees are measured from here.
vec3 atmoCameraTrue() { return aCam.xyz; }

// the sky's light toward world direction rd, from the camera (inside or near the atmosphere): the sky-view LUT
vec3 skyViewLuminance(vec3 rd) {
  vec3 cam = atmoCamera();
  float h = length(cam);
  vec3 up = cam / h;
  float viewZenithCos = dot(rd, up);
  // the sun's azimuth relative to the view's, round the local up
  vec3 sd = aSunDir.xyz;
  vec3 sh = sd - up * dot(sd, up), vh = rd - up * dot(rd, up);
  float ls = length(sh), lv = length(vh);
  float lightViewCos = (ls > 1e-5 && lv > 1e-5) ? dot(sh / ls, vh / lv) : 1.0;
  bool hitsGround = atmoSphere(cam, rd, aRadii.x).x > 0.0 || h < aRadii.x;
  vec2 uv = skyViewParamsToUv(hitsGround, viewZenithCos, lightViewCos, h);
  return textureLod(tSkyView, uv, 0.0).rgb;
}

// the aerial perspective between the camera and a point dist metres away along the pixel at screen uv:
// rgb light added, a = 1 - transmittance (grey). Valid within aGround.w units of the camera (inside the atmosphere).
vec4 aerialPerspective(vec2 uv, float distMetres) {
  float d = distMetres / aRadii.z;
  float slice = sqrt(clamp(d / aGround.w, 0.0, 1.0)) * AP_SLICES;
  float weight = 1.0;
  if (slice < 0.5) {   // fade to nothing at the eye
    weight = clamp(slice * 2.0, 0.0, 1.0);
    slice = 0.5;
  }
  return weight * textureLod(tAerial, vec3(uv, slice / AP_SLICES), 0.0);
}
bool atmoActive() { return aRadii.w > 0.5; }
bool atmoCameraInside() { return aCamRot[3].x > 0.5; }

// ray marched from the camera along rd for tUnits sky units (from space: from where the ray enters the air). sky: the
// ray sees nothing (it ends at the ground sphere or leaves the air); else something tUnits away (integrateHaze)
vec3 atmoMarch(vec3 rd, float tUnits, float samples, out vec3 trans, bool sky) {
  vec3 p = sky ? atmoCamera() : atmoCameraTrue();
  float tl = tUnits;
  trans = vec3(1.0);
  if (length(p) >= aRadii.y) {
    vec3 p0 = p;
    if (!moveToTop(p, rd)) return vec3(0.0);
    tl -= length(p - p0);
    if (tl <= 0.0) return vec3(0.0);
  }
  ScatterResult s = sky ? integrateScattering(p, rd, aSunDir.xyz, aSun.rgb, tl, samples, true, true, true, true, false)
                        : integrateHaze(p, rd, tl, samples, true);
  trans = s.transmittance;
  return s.L;
}
vec3 atmoMarch(vec3 rd, float tUnits, float samples, out vec3 trans) { return atmoMarch(rd, tUnits, samples, trans, false); }

// the LUT atmosphere over what lies along a camera ray: col (sky, sun, sea or ground) seen through the air sceneT
// metres away (> 1e29: nothing, the sky). The sky comes from the sky-view table, the haze from the aerial-perspective
// volume; from space and past the volume's range it is ray marched with the tables. useAP false: views other than the
// camera's (the sky light's cube faces) always ray march.
void atmosphereApply(vec3 rd, float sceneT, vec2 uv, bool useAP, inout vec3 col) {
  bool sky = sceneT > 1e29;
  float t = sky ? 1e9 : sceneT / aRadii.z;
  vec3 tr;
  if (atmoCameraInside()) {
    if (sky) {   // (stars and the backdrop drown in a bright sky)
      vec3 cam = atmoCamera(), up = normalize(cam);
      vec3 L;
      // a camera on or under the ground sphere (a basin) looks under it only where no terrain is drawn: show the
      // horizon's haze there, not the near-black of the sphere's ground right under the eye
      if (length(atmoCameraTrue()) - aRadii.x < 2.0 && atmoSphere(cam, rd, aRadii.x).x > 0.0)
        L = skyViewLuminance(normalize(rd - up * dot(rd, up) + up * 0.01));
      else L = skyViewLuminance(rd);
      float drown = clamp(1.0 - dot(L, vec3(0.2126, 0.7152, 0.0722)) * 10.0, 0.0, 1.0);
      col = col * atmoTransmittanceTo(atmoCamera(), rd) * drown * drown + L;
      return;
    }
    float k = useAP ? t / aGround.w : 2.0;
    if (k < 1.0) {
      vec4 ap = aerialPerspective(uv, sceneT);
      vec3 c = col * (1.0 - ap.a) + ap.rgb;
      float edge = smoothstep(0.6, 1.0, k);   // (a wide handover: the two never meet at a visible line)
      if (edge <= 0.0) {
        col = c;
        return;
      }
      vec3 L = atmoMarch(rd, t, 20.0, tr, false);
      col = mix(c, col * tr + L, edge);
      return;
    }
  }
  vec3 L = atmoMarch(rd, t, 24.0, tr, sky);
  col = col * tr + L;
}

#endif
