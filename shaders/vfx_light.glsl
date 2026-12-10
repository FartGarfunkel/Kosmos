// vfx_light.glsl: light a surface the way the terrain does (voxel.glsl): the sun (fading at dusk, red near the
// horizon, cascaded shadows), sky ambient by slope, and the clustered point/spot lights. For decals and snow cover,
// which paint over surfaces already lit in the opaque pass. Include after common.glsl and lighting.glsl.
#ifndef VFX_LIGHT
#define VFX_LIGHT
uniform vec3 uPlanetCenter;   // camera-relative ("up")
uniform vec3 uSkyColor;
uniform float uAmbient;

vec3 surfaceLight(vec3 posRel, vec3 N, vec3 albedo, float rough, vec2 fragCoord) {
  vec3 up = normalize(posRel - uPlanetCenter);
  float slope = dot(N, up);
  vec3 L = uSunDirF.xyz;
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunRadiance.rgb * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float ndl = max(dot(N, L), 0.0);
  int cascade = -1;
  float sh = ndl > 0.0 && day > 0.0 ? sunShadow(posRel, N, ndl, cascade) : 1.0;
  vec3 sky = uSkyColor * (0.55 + 0.45 * slope) * (0.08 + 0.92 * smoothstep(-0.25, 0.2, sunUp));
  vec3 col = albedo * (sunCol * ndl * sh + sky * uAmbient * 6.0 + vec3(0.015));
  int n;
  col += localLights(fragCoord, posRel, N, normalize(-posRel), albedo, vec3(0.04), max(rough, 0.3), 0.0, n);
  return col;
}
#endif
