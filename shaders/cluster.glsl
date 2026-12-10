// cluster.glsl: clustered light culling (compute). The view is cut into 16 x 9 screen tiles x 24 depth slices
// (exponential in view depth, CL_NEAR..CL_FAR, the last slice runs to infinity). One invocation per cluster tests
// every point/spot light's sphere against the cluster's view-space box and writes the survivors to a shared index list;
// lit shaders then loop over only their pixel's cluster. Lights are loaded in groups of 64 through shared memory.
#include "common.glsl"
#include "lighting.glsl"

#ifdef COMPUTE
layout(local_size_x = 64) in;
uniform mat4 uView;      // camera-relative world -> view (rotation only)
uniform vec2 uTan;       // tan(fov/2) * aspect, tan(fov/2)
uniform int uFirst;      // first point/spot light (directional lights come before)
uniform int uCount;      // all lights
uniform int uMaxPer;
uniform int uCapacity;
layout(std430, binding = 2) writeonly buffer ClusterOut { uvec2 clusterOut[]; };
layout(std430, binding = 3) writeonly buffer IndexOut { uint indexOut[]; };
layout(std430, binding = 6) buffer Counter { uint counter; };

shared vec4 sLight[64];  // view-space centre, range
const int MAXL = 96;

void main() {
  int X = uClusterDims.x, Y = uClusterDims.y, Z = uClusterDims.z;
  int ci = int(gl_GlobalInvocationID.x);
  bool valid = ci < X * Y * Z;
  int cx = ci % X, cy = (ci / X) % Y, cz = ci / (X * Y);
  float n = uClusterParams.x, lr = uClusterParams.y;
  bool ortho = uMisc.w == 1;   // orthographic (2D): linear slices over [n, n + lr], uTan holds the half extents
  float d0 = ortho ? n + lr * float(cz) / float(Z) : n * exp(lr * float(cz) / float(Z));
  float d1 = ortho ? n + lr * float(cz + 1) / float(Z) : cz == Z - 1 ? 1e7 : n * exp(lr * float(cz + 1) / float(Z));
  vec2 t0 = (vec2(cx, cy) / vec2(X, Y)) * 2.0 - 1.0, t1 = (vec2(cx + 1, cy + 1) / vec2(X, Y)) * 2.0 - 1.0;
  // the box round the cluster's 8 corners (view space looks down -z)
  vec3 lo = vec3(1e30), hi = vec3(-1e30);
  for (int k = 0; k < 8; k++) {
    float d = (k & 4) != 0 ? d1 : d0;
    vec2 t = vec2((k & 1) != 0 ? t1.x : t0.x, (k & 2) != 0 ? t1.y : t0.y);
    vec3 p = ortho ? vec3(t * uTan, -d) : vec3(t * uTan * d, -d);
    lo = min(lo, p);
    hi = max(hi, p);
  }
  uint found[MAXL];
  int count = 0;
  for (int base = uFirst; base < uCount; base += 64) {
    int li = base + int(gl_LocalInvocationID.x);
    if (li < uCount) {
      vec4 pr = lights[li].posRange;
      sLight[gl_LocalInvocationID.x] = vec4((uView * vec4(pr.xyz, 1.0)).xyz, pr.w);
    }
    barrier();
    int m = min(64, uCount - base);
    for (int j = 0; j < m && valid; j++) {
      vec4 s = sLight[j];
      vec3 q = clamp(s.xyz, lo, hi);
      vec3 dd = q - s.xyz;
      if (dot(dd, dd) <= s.w * s.w && count < min(uMaxPer, MAXL)) found[count++] = uint(base + j);
    }
    barrier();
  }
  if (!valid) return;
  uint off = atomicAdd(counter, uint(count));
  if (off + uint(count) > uint(uCapacity)) count = max(0, uCapacity - int(off));
  for (int k = 0; k < count; k++) indexOut[off + uint(k)] = found[k];
  clusterOut[ci] = uvec2(off, uint(count));
}
#endif
