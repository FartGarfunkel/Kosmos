// env_probe.glsl: the GPU's answer to env::windAt at a list of camera-relative points (engine/env_wind.cpp
// env.gpucheck): the same wind field foliage and particles use (env_wind.glsl), read back to compare with the CPU.
#include "env_wind.glsl"

#ifdef COMPUTE
layout(local_size_x = 64) in;
layout(std430, binding = 3) readonly buffer ProbeIn { vec4 pts[]; };
layout(std430, binding = 4) writeonly buffer ProbeOut { vec4 res[]; };
uniform int uCount;
void main() {
  uint i = gl_GlobalInvocationID.x;
  if (i >= uint(uCount)) return;
  vec3 rel = pts[i].xyz;
  res[i] = vec4(envWind(rel), envWindMean(rel).w);
}
#endif
