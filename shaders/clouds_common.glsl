// clouds_common.glsl: the cloud layer's shape, shared by the raymarch (clouds_march.glsl) and the ground's cloud
// shadows (vfx_surface.glsl). Uniforms are set by engine/vfx_clouds.cpp (cloudsSetUniforms).
// The layer is a spherical shell: round planets use their own radius; a flat world uses its sky's virtual
// Earth-sized planet, so the clouds curve down to the horizon. Heights are computed from the camera's height and the
// ray (never from |p - centre| with a 6,360 km centre), which keeps floats exact enough on the big virtual planet.
// The density follows DokuQuest's clouds_vol.glsl (the owner's): billow noise thinned by coverage, a flat-ish base
// and a rounded top that climbs with the coverage, wisps eating the edges.
#ifndef CLOUDS_COMMON
#define CLOUDS_COMMON
uniform vec3 uCUp;          // "up" at the camera
uniform float uCR;          // the sphere's radius (planet surface / the flat world's virtual planet)
uniform float uCH0;         // the camera's height above it
uniform vec4 uCLayer;       // x base altitude, y top altitude, z 1/thickness, w coverage
uniform vec4 uCShape;       // x density, y detail, z 1/scale (shape noise), w 1 on a flat world
uniform mat3 uCRot;         // camera-relative -> noise space (the planet's frame, turned by the wind)
uniform vec3 uCOrigin;      // the camera in noise space (wrapped on flat worlds)
uniform vec4 uCStorm;       // x storm darkness, y coverage boost (world-wide weather), z lightning, w march limit (m)
uniform vec4 uCZone[8];     // weather zones (authored + the simulated systems, environment.h): xyz centre (camera-relative), w radius
uniform vec4 uCZoneB[8];    // x falloff, y coverage boost (negative: clears, a high), z storm
uniform int uCZones;
layout(binding = 5) uniform sampler3D uCloudShape;
layout(binding = 6) uniform sampler3D uCloudDetail;

float remapC(float v, float a, float b) { return clamp((v - a) / max(b - a, 1e-4), 0.0, 1.0); }

// height above the sphere of a camera-relative point
float cHeight(vec3 p) {
  float R0 = uCR + uCH0;
  float n = 2.0 * R0 * dot(p, uCUp) + dot(p, p);
  return uCH0 + n / (sqrt(max(R0 * R0 + n, 0.0)) + R0);
}
// the ray from the camera against the sphere at altitude a: both distances (none: x > y)
vec2 cShell(vec3 rd, float a) {
  float R0 = uCR + uCH0;
  float b = R0 * dot(rd, uCUp);
  float c = (uCH0 - a) * (2.0 * uCR + uCH0 + a);
  float disc = b * b - c;
  if (disc < 0.0) return vec2(1e30, -1e30);
  float q = -(b + (b >= 0.0 ? 1.0 : -1.0) * sqrt(disc));
  if (abs(q) < 1e-6) return vec2(0.0, 0.0);
  float t1 = q, t2 = c / q;
  return vec2(min(t1, t2), max(t1, t2));
}
vec3 cNoisePos(vec3 p, float h) {
  vec3 q = uCRot * p + uCOrigin;
  if (uCShape.w > 0.5) q.y = h;
  return q;
}
float cCoverage(vec3 p, vec3 q, out float storm) {
  float boost = uCStorm.y, clear = 0.0;
  storm = uCStorm.x;
  for (int i = 0; i < uCZones; i++) {
    float d = length(p - uCZone[i].xyz);
    float w = 1.0 - smoothstep(uCZone[i].w, uCZone[i].w + uCZoneB[i].x, d);
    boost = max(boost, uCZoneB[i].y * w);
    clear = max(clear, -uCZoneB[i].y * w);
    storm = max(storm, uCZoneB[i].z * w);
  }
  float wn = texture(uCloudShape, q * uCShape.z * 0.125 + vec3(0.37, 0.11, 0.73)).r;   // big weather systems
  float cov = clamp(uCLayer.w + (wn - 0.45) * 0.6 * (1.0 - uCLayer.w) * (1.0 - boost), 0.0, 1.0);
  return clamp(cov + boost * (1.0 - cov), 0.0, 1.0) * (1.0 - clamp(clear, 0.0, 1.0));
}
// extinction per metre at a camera-relative point; h01: where in the layer (0 base .. 1 top)
float cDensity(vec3 p, bool detail, out float h01, out float storm) {
  float h = cHeight(p);
  h01 = (h - uCLayer.x) * uCLayer.z;
  storm = 0.0;
  if (h01 <= 0.0 || h01 >= 1.0) return 0.0;
  vec3 q = cNoisePos(p, h);
  float cov = cCoverage(p, q, storm);
  if (cov < 0.01) return 0.0;
  float top = mix(0.42, 1.0, clamp(cov * 1.2 - 0.15 + storm * 0.3, 0.0, 1.0));
  float prof = smoothstep(0.0, 0.08, h01) * (1.0 - smoothstep(top * 0.55, top, h01));
  vec4 n = texture(uCloudShape, q * uCShape.z);
  float base = remapC(n.r, -(1.0 - (n.g * 0.625 + n.b * 0.25 + n.a * 0.125)) * 0.5, 1.0);
  float shape = remapC(base * prof, 1.0 - min(1.0, cov * 1.45 + 0.1), 1.0);
  if (shape <= 0.0) return 0.0;
  if (detail) {
    vec3 dn = texture(uCloudDetail, q * uCShape.z * 7.0).rgb;
    float d = dn.r * 0.625 + dn.g * 0.25 + dn.b * 0.125;
    shape = remapC(shape, d * mix(0.42, 0.18, h01) * uCShape.y * 2.0, 1.0);
  }
  return sqrt(shape) * mix(1.0, 1.4, storm) * uCShape.x * 12.0 * uCLayer.z;
}
// light left after crossing the layer toward the sun from a point (cheap: three samples), for cloud shadows
float cShadow(vec3 p, vec3 L) {
  float thick = 1.0 / uCLayer.z;
  float h0 = cHeight(p);
  float mu = max(dot(L, normalize(p + uCUp * (uCR + uCH0))), 0.05);   // the sun's height at that point
  float od = 0.0;
  for (int i = 0; i < 3; i++) {
    float a = mix(uCLayer.x, uCLayer.y, (float(i) + 0.5) / 3.0);
    float s = max(a - h0, 0.0) / mu;
    float hh, st;
    od += cDensity(p + L * s, false, hh, st) * thick / 3.0 / mu;
  }
  return exp(-od * 0.6);
}
#endif
