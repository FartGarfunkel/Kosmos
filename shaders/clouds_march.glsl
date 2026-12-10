// clouds_march.glsl: the volumetric cloud layer, marched per pixel at a fraction of the view's size
// (engine/vfx_clouds.cpp). Ported from DokuQuest's clouds_vol.glsl (the owner's): Beer-Lambert through the layer, a
// few steps toward the sun per sample, dual-lobe Henyey-Greenstein phase (silver lining toward the sun), "powder"
// darkening of thin edges, a multiple-scattering floor, ambient from the sky by height, storm colouring, lightning.
// New here: a spherical shell (planets) / curved layer (flat worlds), sunlight reddened by the atmosphere on its way
// in (and cut by the planet's shadow at dusk), the atmosphere's haze in front of the cloud, and a jitter that changes
// every frame (the temporal pass, clouds_resolve.glsl, averages it away).
// Out: rgb = light toward the camera (already through the haze), a = what is left of the background;
//      depth = (first cloud distance, light-weighted mean distance).
#include "common.glsl"
#include "clouds_common.glsl"
#include "atmosphere.glsl"   // the LUT atmosphere round the camera (render_sky.cpp): haze and sunlight, when uApOn
#include "skylight.glsl"     // the sky light's harmonics: ambient light on the clouds

#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOutCol;
layout(rg32f, binding = 1) uniform writeonly image2D uOutDepth;
layout(binding = 2) uniform sampler2D uDepth;   // the scene (reversed-Z)

uniform ivec2 uSize;        // this target
uniform ivec2 uFull;        // the view
uniform int uDiv;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
uniform int uFrame;
uniform float uSteps;
uniform float uGround;      // altitude the ground/sea stops rays at (beyond the drawn terrain)
uniform vec3 uSunDir;       // toward the sun
uniform vec3 uSunRad;       // sun radiance on surfaces (terrain convention)
uniform vec3 uSunColor;     // sun colour x intensity (post.glsl's atmosphere convention)
uniform vec3 uAmb;          // sky ambient (terrain convention, before the day factor)
uniform vec3 uTint;
uniform int uAtmoOn;
uniform vec3 uAtmoC;        // atmosphere: centre (camera-relative), radius, top radius, density
uniform vec3 uAtmoR;        // x R, y Ra, z density
uniform vec4 uRayleigh;     // rgb, mie
uniform int uApOn;          // 1: the LUT atmosphere's aerial perspective and transmittance replace the analytic ones

vec2 raySphere(vec3 ro, vec3 rd, vec3 c, float r) {
  vec3 oc = ro - c;
  float b = dot(oc, rd);
  float cc = dot(oc, oc) - r * r;
  float h = b * b - cc;
  if (h < 0.0) return vec2(1e30, -1e30);
  h = sqrt(h);
  return vec2(-b - h, -b + h);
}
// the atmosphere as post.glsl models it (same constants): sunlight left at a point, and the haze over a stretch
vec3 sunTransmit(vec3 p) {
  if (uApOn != 0) return atmoTransmittanceTo(atmoCamera() + p / aRadii.z, uSunDir);
  if (uAtmoOn == 0) return vec3(1.0);
  float R = uAtmoR.x, Ra = uAtmoR.y, thick = Ra - R;
  float Hr = thick * 0.2, Hm = thick * 0.06;
  vec3 betaR = uRayleigh.rgb * 0.2 * uAtmoR.z / Hr;
  float betaM = 0.03 * uRayleigh.a * uAtmoR.z / Hm;
  vec2 tl = raySphere(p, uSunDir, uAtmoC, Ra);
  float len = max(tl.y, 0.0), ldt = len / 6.0, odR = 0.0, odM = 0.0;
  for (int k = 0; k < 6; k++) {
    float hh = max(length(p + uSunDir * ldt * (float(k) + 0.5) - uAtmoC) - R, 0.0);
    odR += exp(-hh / Hr) * ldt;
    odM += exp(-hh / Hm) * ldt;
  }
  float h = max(length(p - uAtmoC) - R, 0.0);
  vec3 tau = betaR * odR + betaM * 1.1 * odM;
  vec3 tz = betaR * Hr * exp(-h / Hr) + betaM * 1.1 * Hm * exp(-h / Hm);   // sun overhead: no dimming at noon
  return min(exp(-(tau - tz)), vec3(1.0));
}
void haze(vec3 rd, float tMax, out vec3 ins, out vec3 trans) {
  ins = vec3(0.0);
  trans = vec3(1.0);
  if (uAtmoOn == 0) return;
  float R = uAtmoR.x, Ra = uAtmoR.y, thick = Ra - R;
  vec2 ta = raySphere(vec3(0.0), rd, uAtmoC, Ra);
  if (ta.x > ta.y || ta.y < 0.0) return;
  float t0 = max(ta.x, 0.0), t1 = min(ta.y, tMax);
  if (t1 <= t0) return;
  float Hr = thick * 0.2, Hm = thick * 0.06;
  vec3 betaR = uRayleigh.rgb * 0.2 * uAtmoR.z / Hr;
  float betaM = 0.03 * uRayleigh.a * uAtmoR.z / Hm;
  float mu = dot(rd, uSunDir);
  float phaseR = 3.0 / (16.0 * PI) * (1.0 + mu * mu);
  float g = 0.76;
  float phaseM = 3.0 / (8.0 * PI) * ((1.0 - g * g) * (1.0 + mu * mu)) / ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
  const int N = 8, M = 3;
  float dt = (t1 - t0) / float(N);
  vec3 sumR = vec3(0.0), sumM = vec3(0.0);
  float odR = 0.0, odM = 0.0;
  for (int s = 0; s < N; s++) {
    vec3 p = rd * (t0 + dt * (float(s) + 0.5));
    float h = max(length(p - uAtmoC) - R, 0.0);
    float dr = exp(-h / Hr) * dt, dm = exp(-h / Hm) * dt;
    odR += dr;
    odM += dm;
    vec2 tg = raySphere(p, uSunDir, uAtmoC, R * 0.998);
    if (tg.x < tg.y && tg.x > 0.0) continue;
    vec2 tl = raySphere(p, uSunDir, uAtmoC, Ra);
    float ldt = tl.y / float(M), lR = 0.0, lM = 0.0;
    for (int k = 0; k < M; k++) {
      float hh = max(length(p + uSunDir * ldt * (float(k) + 0.5) - uAtmoC) - R, 0.0);
      lR += exp(-hh / Hr) * ldt;
      lM += exp(-hh / Hm) * ldt;
    }
    vec3 att = exp(-(betaR * (odR + lR) + betaM * 1.1 * (odM + lM)));
    sumR += dr * att;
    sumM += dm * att;
  }
  ins = uSunColor * (sumR * betaR * phaseR + sumM * betaM * phaseM);
  trans = exp(-(betaR * odR + betaM * 1.1 * odM));
}

float hg(float c, float g) { float g2 = g * g; return (1.0 - g2) / (12.566 * pow(1.0 + g2 - 2.0 * g * c, 1.5)); }

void main() {
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(px, uSize))) return;
  vec2 uv = (vec2(px) + 0.5) / vec2(uSize);
  vec3 rdv = vec3((uv * 2.0 - 1.0) * uTan, -1.0);
  float rlen = length(rdv);
  vec3 rd = uCamRot * (rdv / rlen);
  // the farthest scene point under this pixel's block (the full-size pass hides cloud behind nearer surfaces)
  float dmin = 1.0;
  for (int y = 0; y < uDiv; y += 2)
    for (int x = 0; x < uDiv; x += 2) {
      vec2 g = (vec2(px * uDiv + ivec2(x, y)) + 1.0) / vec2(uFull);
      vec4 d4 = textureGather(uDepth, g, 0);
      dmin = min(dmin, min(min(d4.x, d4.y), min(d4.z, d4.w)));
    }
  float sceneT = dmin > 0.0 ? uNear / dmin * rlen : 1e30;
  imageStore(uOutCol, px, vec4(0.0, 0.0, 0.0, 1.0));
  imageStore(uOutDepth, px, vec4(0.0));

  // where the ray is inside the layer
  float bot = uCLayer.x, top = uCLayer.y;
  vec2 bs = cShell(rd, bot), ts = cShell(rd, top);
  float t0, t1;
  if (uCH0 < bot) {
    if (bs.y <= 0.0) return;
    t0 = bs.y;
    t1 = ts.y;
  } else if (uCH0 > top) {
    if (ts.x > ts.y || ts.y <= 0.0) return;
    t0 = max(ts.x, 0.0);
    t1 = (bs.x < bs.y && bs.x > 0.0) ? bs.x : ts.y;
  } else {
    t0 = 0.0;
    t1 = (bs.x < bs.y && bs.x > 0.0) ? bs.x : ts.y;
  }
  vec2 gs = cShell(rd, uGround);
  float tGround = (gs.x < gs.y && gs.x > 0.0) ? gs.x : 1e30;
  t1 = min(t1, min(min(sceneT, tGround), t0 + uCStorm.w));
  if (t1 <= t0) return;

  float thick = top - bot;
  float steps = clamp((t1 - t0) / (thick / uSteps * 1.6), uSteps * 0.4, uSteps * 2.5);
  float dt = (t1 - t0) / steps;
  float jit = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))) + float(uFrame & 63) * 0.61803399);
  float t = t0 + dt * jit;
  // the light, once per pixel at the cloud: the sun reddened and dimmed by the air (and the planet's shadow)
  vec3 pe = rd * min(t0 + dt * 2.0, t1);
  vec3 upE = normalize(pe + uCUp * (uCR + uCH0));
  float sunUp = dot(upE, uSunDir);
  float hE = cHeight(pe);
  float dip = sqrt(max(1.0 - pow(uCR / (uCR + max(hE, 0.0)), 2.0), 0.0));   // how far below the horizon the sun still reaches
  float lit = smoothstep(-dip - 0.04, -dip + 0.06, sunUp);
  vec3 sunCol = uSunRad * sunTransmit(pe) * lit;
  float dayAmt = 0.08 + 0.92 * smoothstep(-0.25 - dip, 0.2, sunUp);
  vec3 ambTop = uAmb * dayAmt * 1.1 + sunCol * 0.06;
  vec3 ambBot = uAmb * dayAmt * 0.55 + sunCol * 0.03;
  if (uSkyParams.z > 0.5) {   // the captured sky light: the sky above them, the lit ground below
    ambTop = skyIrradiance(upE) * 1.1 + sunCol * 0.06;
    ambBot = mix(skyIrradiance(-upE), skyIrradiance(upE), 0.4) * 0.9 + sunCol * 0.03;
  }
  vec3 stormCol = vec3(0.30, 0.32, 0.36) * (uAmb * dayAmt * 0.8 + sunCol * 0.12);
  float c = dot(rd, uSunDir);
  float phase = mix(hg(c, 0.6), hg(c, -0.25), 0.35) * 6.0 + 0.35;
  vec3 L = uSunDir;
  vec3 col = vec3(0.0);
  float T = 1.0, dSum = 0.0, wSum = 0.0, tFront = 0.0;
  for (int i = 0; i < 160; i++) {
    if (float(i) >= steps * 1.05 || T < 0.02 || t > t1) break;
    vec3 p = rd * t;
    float h01, storm;
    float d = cDensity(p, false, h01, storm);
    if (d <= 0.0) { t += dt * 1.6; continue; }   // open sky between the heaps: longer strides
    d = cDensity(p, true, h01, storm);
    if (d > 0.0) {
      if (tFront == 0.0) tFront = t;
      // light toward the sun through the cloud above (five steps, growing)
      float od = 0.0, hh, ss, prev = 0.0;
      const float LS[5] = float[](0.03, 0.08, 0.16, 0.3, 0.55);
      for (int k = 0; k < 5; k++) {
        float s = LS[k] * thick;
        od += cDensity(p + L * s, false, hh, ss) * (s - prev);
        prev = s;
      }
      float Tl = max(exp(-od), 0.25 * exp(-od * 0.2));   // (the second term: light scattered many times)
      float powder = 1.0 - exp(-d * dt * 2.0);
      vec3 Ls = sunCol * Tl * phase * mix(0.55, 1.0, powder) + mix(ambBot, ambTop, h01);
      Ls = mix(Ls, stormCol * (0.6 + 0.5 * h01), storm * 0.75);
      Ls += uCStorm.z * vec3(0.92, 0.94, 1.0) * (0.5 + storm) * (1.0 - h01 * 0.5) * 1.5;
      float a = 1.0 - exp(-d * dt);
      col += T * a * Ls * uTint;
      dSum += t * T * a;
      wSum += T * a;
      T *= 1.0 - a;
    }
    t += dt;
  }
  if (wSum <= 0.0) return;
  float tm = dSum / wSum;
  vec3 ins, tr;
  if (uApOn != 0) {   // the LUT atmosphere: its aerial-perspective volume, ray marched past its range
    float k = tm / aRadii.z / aGround.w;
    if (k < 1.0) {
      vec4 ap = aerialPerspective(uv, tm);
      ins = ap.rgb;
      tr = vec3(1.0 - ap.a);
    } else ins = atmoMarch(rd, tm / aRadii.z, 12.0, tr);
  } else haze(rd, tm, ins, tr);
  col = col * tr + ins * (1.0 - T);
  // past the march limit the layer fades out (flat worlds: far toward the horizon)
  float far = smoothstep(uCStorm.w * 0.7, uCStorm.w, tm - t0);
  col *= 1.0 - far;
  T = mix(T, 1.0, far);
  imageStore(uOutCol, px, vec4(col, T));
  imageStore(uOutDepth, px, vec4(tFront, tm, 0.0, 0.0));
}
#endif
