// env_accum.glsl: ground cover round the view (engine/env_accum.cpp; env::bindAccum sets these): snow depth (m) and
// wetness (0..1, above 1 in hollows: puddles) in a 96 m map of 0.5 m cells. Texture unit 25.
#ifndef ENV_ACCUM
#define ENV_ACCUM
layout(binding = 25) uniform sampler2D uEnvAccTex;
uniform int uEnvAccOn;
uniform mat3 uEnvAccToMap;   // camera-relative -> map axes (east, north, up)
uniform vec3 uEnvAccMin;     // the map's corner in those axes, camera-relative
uniform vec2 uEnvAccInv;     // 1 / the map's size (m)
uniform vec2 uEnvAccFar;     // beyond the map: x snow cover 0..1, y wetness (the map's average)

// x snow depth (m), y wetness; fade 0..1 toward the map's edge (blend with the camera's weather there)
bool envAccum(vec3 rel, out vec2 v, out float fade) {
  v = vec2(0.0);
  fade = 0.0;
  if (uEnvAccOn == 0) return false;
  vec2 uv = (uEnvAccToMap * rel - uEnvAccMin).xy * uEnvAccInv;
  float e = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
  if (e <= 0.0) return false;
  v = texture(uEnvAccTex, uv).xy;
  fade = smoothstep(0.0, 0.1, e);
  return true;
}
#endif
