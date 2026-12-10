// env_wind.glsl: the environment's wind for shaders (engine/environment.h env::bindWind sets these after glUseProgram).
// The same field as env::windAt on the CPU: a 3D texture of the mean wind round the view (prevailing + weather systems +
// zones + terrain shelter + height profile, refreshed 4x a second), plus gusts and flutter from the same value noise
// (engine/environment.cpp envNoise / gustNoise), plus local sources (blasts, downwash). Positions are camera-relative.
//   vec3 envWind(vec3 rel)       the wind now (m/s, world axes)
//   vec3 envWindPrev(vec3 rel)   the wind dtBack seconds ago (motion vectors)
//   vec4 envWindMean(vec3 rel)   xyz the mean wind, w gustiness 0..1
// uEnvOn: 0 no air here (space), 1 the camera's mean only, 2 the 3D box. Texture unit 30 (24-29 are water's).
#ifndef ENV_WIND
#define ENV_WIND
layout(binding = 30) uniform sampler3D uEnvTex;
uniform int uEnvOn;
uniform mat3 uEnvToBox;       // camera-relative world -> box axes (east, up, north)
uniform vec3 uEnvBoxMin;      // the box corner in those axes, camera-relative
uniform vec3 uEnvBoxInv;      // 1 / the box's size (m)
uniform mat3 uEnvFromBox;     // texel (east, north, up) -> world
uniform vec4 uEnvFar;         // outside the box: the mean wind at the camera, w gustiness
uniform vec3 uEnvUp;          // up at the camera
uniform mat3 uEnvNoiseRot;    // camera-relative world -> the noise frame (which moves with the wind)
uniform vec3 uEnvNoise1, uEnvNoise2;          // the camera in gust / flutter lattice units (now)
uniform vec3 uEnvNoisePrev1, uEnvNoisePrev2;  // ... dtBack ago
uniform int uEnvSrcN;
uniform vec4 uEnvSrc[8];      // local sources: xyz camera-relative centre, w radius
uniform vec4 uEnvSrcV[8];     // xyz direction (0: outward), w speed now (m/s)

float envLattice(ivec3 c) {
  uint h = uint(c.x & 1023) * 73856093u ^ uint(c.y & 1023) * 19349663u ^ uint(c.z & 1023) * 83492791u;
  uint st = h * 747796405u + 2891336453u;
  uint wd = ((st >> ((st >> 28u) + 4u)) ^ st) * 277803737u;
  h = (wd >> 22u) ^ wd;
  return float(h >> 8) * (2.0 / 16777216.0) - 1.0;
}
float envNoise(vec3 x) {
  vec3 fl = floor(x), f = x - fl;
  vec3 u = f * f * (3.0 - 2.0 * f);
  ivec3 i = ivec3(fl);
  float a = envLattice(i), b = envLattice(i + ivec3(1, 0, 0)), c = envLattice(i + ivec3(0, 1, 0)), d = envLattice(i + ivec3(1, 1, 0));
  float e = envLattice(i + ivec3(0, 0, 1)), g = envLattice(i + ivec3(1, 0, 1)), h = envLattice(i + ivec3(0, 1, 1)), k = envLattice(i + ivec3(1, 1, 1));
  return mix(mix(mix(a, b, u.x), mix(c, d, u.x), u.y), mix(mix(e, g, u.x), mix(h, k, u.x), u.y), u.z);
}

// the box's mean at a point; false outside it (m = the camera's mean)
bool envBoxMean(vec3 rel, out vec4 m) {
  m = uEnvFar;
  if (uEnvOn != 2) return false;
  vec3 b = (uEnvToBox * rel - uEnvBoxMin) * uEnvBoxInv;
  float e = min(min(b.x, 1.0 - b.x), min(b.z, 1.0 - b.z));
  if (e <= 0.0) return false;
  vec4 t = texture(uEnvTex, b);
  m = mix(uEnvFar, vec4(uEnvFromBox * t.xyz, t.w), smoothstep(0.0, 0.06, e));
  return true;
}
vec4 envWindMean(vec3 rel) {
  vec4 m;
  envBoxMean(rel, m);
  return uEnvOn == 0 ? vec4(0.0) : m;
}

vec3 envGustWith(vec3 rel, vec3 m, float G, vec3 o1, vec3 o2) {
  float sp = length(m);
  if (sp < 1e-4 || G <= 0.0) return vec3(0.0);
  vec3 r = uEnvNoiseRot * rel;
  vec3 q1 = o1 + r * (1.0 / 60.0), q2 = o2 + r * (1.0 / 9.0);
  float n1 = envNoise(q1), n2 = envNoise(q1 + vec3(37.1, 11.3, 5.7)), n3 = envNoise(q2);
  float n4 = envNoise(q2 + vec3(13.7, 3.1, 29.3)), n5 = envNoise(q2 + vec3(7.3, 41.9, 17.1));
  vec3 side = cross(uEnvUp, m);
  float sl = length(side);
  side = sl > 1e-6 ? side / sl : vec3(0.0);
  vec3 g = m * max(-0.9, G * 1.1 * n1) + side * (G * 0.45 * n2) * sp;
  g += (side * n4 + uEnvUp * n5 * 0.5 + m / sp * n3) * (G * 0.22) * sp;
  return g;
}
vec3 envGust(vec3 rel, vec4 m) { return envGustWith(rel, m.xyz, m.w, uEnvNoise1, uEnvNoise2); }
vec3 envGustPrev(vec3 rel, vec4 m) { return envGustWith(rel, m.xyz, m.w, uEnvNoisePrev1, uEnvNoisePrev2); }

vec3 envSources(vec3 rel) {
  vec3 w = vec3(0.0);
  for (int i = 0; i < uEnvSrcN; i++) {
    vec3 d = rel - uEnvSrc[i].xyz;
    float r = length(d);
    if (r > uEnvSrc[i].w) continue;
    vec3 dir = dot(uEnvSrcV[i].xyz, uEnvSrcV[i].xyz) > 1e-6 ? uEnvSrcV[i].xyz : (r > 1e-4 ? d / r : vec3(0.0));
    w += dir * uEnvSrcV[i].w * (1.0 - r / uEnvSrc[i].w);
  }
  return w;
}

vec3 envWind(vec3 rel) {
  if (uEnvOn == 0) return vec3(0.0);
  vec4 m = envWindMean(rel);
  return m.xyz + envGust(rel, m) + envSources(rel);
}
vec3 envWindPrev(vec3 rel) {
  if (uEnvOn == 0) return vec3(0.0);
  vec4 m = envWindMean(rel);
  return m.xyz + envGustPrev(rel, m) + envSources(rel);
}
#endif
