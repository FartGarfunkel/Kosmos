// vfx_surface.glsl: what the weather and the clouds do to surfaces already drawn (engine/vfx_weather.cpp), in one
// full-screen pass after opaque geometry: cloud shadows (the sun through the cloud layer), wet ground (darker, a sky
// sheen, puddles on flat ground) and snow cover (white on surfaces facing up), both only where the sky reaches (the
// roof map). Blend ONE, SRC_ALPHA: out.rgb is added, the scene is multiplied by out.a.
#include "common.glsl"
#include "lighting.glsl"
#include "vfx_light.glsl"
#include "clouds_common.glsl"
#include "env_accum.glsl"

#ifdef VERTEX
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
layout(location = 0) out vec4 outColor;
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 3) uniform sampler2D uOcc;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
uniform mat4 uOccVP;
uniform int uOccOn;
uniform float uWet;
uniform float uSnow;
uniform int uCloudShadow;
uniform mat3 uLocalRot;       // camera-relative -> the frame (noise that sticks to the ground)
uniform vec3 uLocalOrigin;    // the camera in the frame (wrapped)

void main() {
  float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
  if (d <= 0.0) discard;
  float z = uNear / d;
  vec2 ndc = gl_FragCoord.xy * uScreen.zw * 2.0 - 1.0;
  vec3 rel = uCamRot * vec3(ndc * uTan * z, -z);
  vec3 N = normalize(cross(dFdx(rel), dFdy(rel)));
  if (dot(N, rel) > 0.0) N = -N;
  vec3 up = normalize(rel - uPlanetCenter);
  float ndu = dot(N, up);
  vec3 add = vec3(0.0);
  float mul = 1.0, cloud = 1.0;
  if (uCloudShadow != 0) {
    vec3 L = uSunDirF.xyz;
    float sunUp = dot(up, L);
    if (sunUp > -0.1) cloud = mix(1.0, cShadow(rel, L), 0.8 * smoothstep(-0.1, 0.15, sunUp));
  }
  float exposed = 1.0;
  if (uOccOn != 0) {
    vec4 c = uOccVP * vec4(rel + up * 0.15, 1.0);
    vec2 uv = c.xy * 0.5 + 0.5;
    if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))))
      exposed = 1.0 - smoothstep(0.0006, 0.0016, c.z - texture(uOcc, uv).r);
  }
  vec3 lp = uLocalRot * rel + uLocalOrigin;
  // ground cover tracked round the view (environment: snow depth, wetness, puddles, tracks) where it is; else the
  // weather felt at the camera
  float wetA = uWet, snowA = uSnow, pud = 0.0;
  vec2 acc;
  float accF;
  if (uEnvAccOn != 0) wetA = max(uWet, uEnvAccFar.y), snowA = max(uSnow, uEnvAccFar.x);
  if (envAccum(rel, acc, accF)) {
    wetA = mix(wetA, min(acc.y, 1.0), accF);
    snowA = mix(snowA, smoothstep(0.002, 0.05, acc.x), accF);
    pud = smoothstep(1.0, 1.25, acc.y) * accF;
  }
  if (wetA > 0.0 && exposed > 0.0) {
    float w = wetA * exposed * (0.55 + 0.45 * smoothstep(-0.2, 0.6, ndu));
    float puddle = max(wetA * smoothstep(0.55, 0.72, fbm3(lp * 0.35)), pud) * exposed * smoothstep(0.9, 0.98, ndu);
    mul *= mix(1.0, 0.5, w) * (1.0 - 0.35 * puddle);
    vec3 V = normalize(-rel);
    float fres = 0.02 + 0.98 * pow(1.0 - max(dot(N, V), 0.0), 5.0);
    float sunUp = dot(up, uSunDirF.xyz);
    vec3 skyR = uSkyColor * uAmbient * 6.0 * (0.08 + 0.92 * smoothstep(-0.25, 0.2, sunUp)) * 1.3;
    add += skyR * fres * (w * 0.35 + puddle * 0.9);
  }
  if (snowA > 0.0 && exposed > 0.0) {
    float s = snowA * exposed * smoothstep(0.3, 0.7, ndu + (vnoise(lp * 1.7) - 0.5) * 0.35 + (snowA - 0.5) * 0.4);
    if (s > 0.0) {
      vec3 snowLit = surfaceLight(rel, N, vec3(0.88, 0.9, 0.95), 0.8, gl_FragCoord.xy);
      add = add * (1.0 - s) + snowLit * s;
      mul *= 1.0 - s;
    }
  }
  add *= cloud;
  mul *= cloud;
  if (mul > 0.999 && dot(add, add) < 1e-10) discard;
  outColor = vec4(add, mul);
}
#endif
