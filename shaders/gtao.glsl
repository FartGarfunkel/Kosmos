// gtao.glsl: ambient occlusion and contact shadows on the opaque image (engine/render_ao.cpp). Compute variants:
//   DEPTH      half-resolution linear view depth (from the reversed-Z depth: view z = near / depth)
//   GTAO       ground-truth AO at half resolution: horizon search on a few screen-space slices per pixel (rotated per
//              pixel and per frame; TAA averages them), visibility = cosine-weighted arc integral, + the bent normal
//   COMPOSITE  full resolution, in place on the scene colour: a depth-aware upsample of AO and bent normal, then the
//              sky light each surface wrote (lighting.glsl outIndirect) is taken away where it is occluded, scaled by
//              how much of the sky the bent normal still sees; and contact shadows: a short ray toward the sun through
//              the depth buffer removes the sun's share (outIndirect.a) where a small thing blocks it
// GTAO ported from Filament filament/src/materials/ssao/gtaoImpl.fs (groundTruthAmbientOcclusion, integrateArcCosWeight,
// spatial noise, horizon update with thickness heuristic) (Apache-2.0, Copyright (C) 2025 The Android Open Source
// Project), after Jimenez et al. 2016 and XeGTAO. Modified: GLSL 4.5 compute, Kosmos reversed-Z/infinite-far depth,
// normals from depth, temporal rotation, no depth mips.
#include "common.glsl"
#include "skylight.glsl"

#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
uniform ivec2 uSize;          // this pass's target
uniform ivec2 uFull;          // the view
uniform vec2 uTan;            // tan(fov/2) * (aspect, 1)
uniform float uNear;
uniform vec2 uJitter;         // TAA jitter (ndc): the depth buffer was drawn with it

const float HALF_PI = 1.57079632679;
float acosFast(float x) {   // (Filament's fast acos)
  float y = abs(x);
  float p = -0.1565827 * y + 1.570796;
  p *= sqrt(1.0 - y);
  return x >= 0.0 ? p : PI - p;
}
// view-space position of a pixel uv at view depth z (x right, y up, -z forward)
vec3 viewPos(vec2 uv, float z) { return vec3((uv * 2.0 - 1.0 - uJitter) * uTan * z, -z); }

#ifdef DEPTH
layout(binding = 0) uniform sampler2D uDepth;
layout(r32f, binding = 0) uniform writeonly image2D uOut;
void main() {
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, uSize))) return;
  // one of the four full-resolution depths, in a checkerboard (no averaging across edges)
  ivec2 q = min(p * 2 + ivec2(p.y & 1, p.x & 1), uFull - 1);
  float d = texelFetch(uDepth, q, 0).r;
  imageStore(uOut, p, vec4(d > 0.0 ? uNear / d : 1e6));
}
#endif

#ifdef GTAO
layout(binding = 0) uniform sampler2D uZ;     // half-resolution view depth
layout(rgba8, binding = 0) uniform writeonly image2D uOut;   // rgb bent normal (world, *0.5+0.5), a visibility
uniform mat3 uCamRot;
uniform float uRadius;        // metres
uniform float uProjScale;     // pixels (this target) per metre at 1 m
uniform float uSlices, uSteps;
uniform int uFrame;
uniform float uIntensity;

vec3 posAt(vec2 uv) { return viewPos(uv, textureLod(uZ, uv, 0.0).r); }

void main() {
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, uSize))) return;
  vec2 texel = 1.0 / vec2(uSize);
  vec2 uv = (vec2(p) + 0.5) * texel;
  float z = texelFetch(uZ, p, 0).r;
  if (z >= 1e5) {
    imageStore(uOut, p, vec4(0.5, 1.0, 0.5, 1.0));
    return;
  }
  vec3 origin = viewPos(uv, z);
  // the normal from the depth: on each axis the side that continues the surface (the smaller step)
  vec3 l = posAt(uv - vec2(texel.x, 0.0)), r = posAt(uv + vec2(texel.x, 0.0));
  vec3 b = posAt(uv - vec2(0.0, texel.y)), t = posAt(uv + vec2(0.0, texel.y));
  vec3 dx = abs(r.z - origin.z) < abs(origin.z - l.z) ? r - origin : origin - l;
  vec3 dy = abs(t.z - origin.z) < abs(origin.z - b.z) ? t - origin : origin - b;
  vec3 normal = normalize(cross(dx, dy));
  vec3 viewDir = normalize(-origin);
  if (dot(normal, viewDir) < 0.0) normal = -normal;
  float ssRadius = uRadius * uProjScale / z;   // pixels
  float invRadius2 = 1.0 / (uRadius * uRadius);
  // noise: Activision's 4x4 spatial patterns, turned a little every frame (TAA integrates them)
  float noiseDir = (1.0 / 16.0) * float((((p.x + p.y) & 3) << 2) + (p.x & 3));
  float noiseOff = 0.25 * float((p.y - p.x) & 3);
  noiseDir = fract(noiseDir + float(uFrame & 15) * 0.618034);
  noiseOff = fract(noiseOff + float((uFrame >> 2) & 3) * 0.25);
  float stepRadius = ssRadius / (uSteps + 1.0);
  float visibility = 0.0;
  vec3 bent = vec3(0.0);
  for (float i = 0.0; i < uSlices; i += 1.0) {
    float phi = (i + noiseDir) / uSlices * PI;
    vec2 omega = vec2(cos(phi), sin(phi));
    vec3 direction = vec3(omega, 0.0);
    vec3 ortho = normalize(direction - dot(direction, viewDir) * viewDir);
    vec3 axis = cross(ortho, viewDir);
    vec3 projN = normal - axis * dot(normal, axis);
    float signN = sign(dot(ortho, projN));
    float projLen = length(projN);
    float cosN = clamp(dot(projN, viewDir) / max(projLen, 1e-5), 0.0, 1.0);
    float n = signN * acosFast(cosN);
    float h0c = -1.0, h1c = -1.0;
    for (float j = 0.0; j < uSteps; j += 1.0) {
      vec2 off = max((j + noiseOff) * stepRadius, 1.0 + j) * omega * texel;
      vec3 d0 = posAt(uv + off) - origin, d1 = posAt(uv - off) - origin;
      float q0 = dot(d0, d0), q1 = dot(d1, d1);
      float s0 = dot(d0, viewDir) * inversesqrt(max(q0, 1e-8)), s1 = dot(d1, viewDir) * inversesqrt(max(q1, 1e-8));
      float f0 = clamp(q0 * invRadius2 * 2.0, 0.0, 1.0), f1 = clamp(q1 * invRadius2 * 2.0, 0.0, 1.0);
      // a higher horizon (faded with distance), or the thickness heuristic letting it sink back a little
      h0c = s0 > h0c ? mix(s0, h0c, f0) : mix(h0c, s0, 0.004);
      h1c = s1 > h1c ? mix(s1, h1c, f1) : mix(h1c, s1, 0.004);
    }
    float h0 = -acosFast(h1c), h1 = acosFast(h0c);
    h0 = n + clamp(h0 - n, -HALF_PI, HALF_PI);
    h1 = n + clamp(h1 - n, -HALF_PI, HALF_PI);
    float angle = 0.5 * (h0 + h1);
    bent += viewDir * cos(angle) - ortho * sin(angle);
    float arc0 = 0.25 * (-cos(2.0 * h0 - n) + cos(n) + 2.0 * h0 * sin(n));
    float arc1 = 0.25 * (-cos(2.0 * h1 - n) + cos(n) + 2.0 * h1 * sin(n));
    visibility += projLen * (arc0 + arc1);
  }
  float occ = 1.0 - clamp(visibility / uSlices, 0.0, 1.0);
  float vis = mix(1.0, 1.0 - occ, uIntensity);
  vec3 bw = uCamRot * normalize(bent + 1e-6);
  imageStore(uOut, p, vec4(bw * 0.5 + 0.5, vis));
}
#endif

#ifdef COMPOSITE
layout(binding = 0) uniform sampler2D uDepth;     // full resolution (reversed-Z)
layout(binding = 1) uniform sampler2D uZ;         // half-resolution view depth
layout(binding = 2) uniform sampler2D uAO;        // half resolution: bent normal + visibility
layout(binding = 3) uniform sampler2D uIndirect;  // sky light each surface added, a = the sun's share
layout(rgba16f, binding = 0) uniform image2D uColor;
uniform mat3 uCamRot;
uniform int uAoOn;            // 1 GTAO on
uniform int uContact;         // 1 contact shadows on
uniform vec3 uSunView;        // toward the sun, view space
uniform int uFrame;
uniform int uDebug;           // 3: show the AO

float viewZ(ivec2 q) {
  float d = texelFetch(uDepth, clamp(q, ivec2(0), uFull - 1), 0).r;
  return d > 0.0 ? uNear / d : 1e6;
}
vec3 posFull(ivec2 q) { return viewPos((vec2(q) + 0.5) / vec2(uFull), viewZ(q)); }

// a few steps toward the sun through the depth buffer: 1 lit, 0 blocked by something small and near
float contactShadow(vec3 P, float z, ivec2 px) {
  const int STEPS = 12;
  float len = clamp(z * 0.02, 0.12, 0.5);
  float jit = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))) + float(uFrame & 7) * 0.125);
  vec3 stepV = uSunView * (len / float(STEPS));
  vec3 Q = P + stepV * (jit + 0.5) + uSunView * z * 0.002;
  float shadow = 0.0;
  for (int i = 0; i < STEPS; i++) {
    float qz = -Q.z;
    if (qz <= uNear) break;
    vec2 ndc = Q.xy / qz / uTan + uJitter;
    vec2 uv = ndc * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
    float sz = viewZ(ivec2(uv * vec2(uFull)));
    float dz = qz - sz;
    float thick = 0.05 + qz * 0.01;
    if (dz > qz * 0.002 && dz < thick) {
      shadow = 1.0 - float(i) / float(STEPS);   // (softer the farther along the ray)
      break;
    }
    Q += stepV;
  }
  return 1.0 - shadow * (1.0 - smoothstep(30.0, 60.0, z));
}

void main() {
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, uFull))) return;
  float d = texelFetch(uDepth, p, 0).r;
  if (d <= 0.0) return;   // the sky
  vec4 ind = texelFetch(uIndirect, p, 0);
  if (ind.a <= 0.0 && dot(ind.rgb, ind.rgb) <= 0.0 && uDebug != 3) return;   // (nothing wrote light we can occlude)
  vec4 c = imageLoad(uColor, p);
  float z = uNear / d;
  vec2 uv = (vec2(p) + 0.5) / vec2(uFull);
  if (uAoOn != 0) {
    // depth-aware 3x3 upsample (and blur) of the half-resolution AO
    ivec2 hs = textureSize(uZ, 0);
    vec2 hp = uv * vec2(hs) - 0.5;
    ivec2 h0 = ivec2(floor(hp));
    vec4 sum = vec4(0.0);
    float wsum = 0.0;
    for (int y = -1; y <= 2; y++)
      for (int x = -1; x <= 2; x++) {
        ivec2 q = clamp(h0 + ivec2(x, y), ivec2(0), hs - 1);
        float hz = texelFetch(uZ, q, 0).r;
        vec2 dd = vec2(q) - hp;
        float w = exp(-dot(dd, dd) * 0.5) * exp(-abs(hz - z) / (z * 0.03 + 0.02) * 4.0);
        sum += texelFetch(uAO, q, 0) * w;
        wsum += w;
      }
    vec4 ao = wsum > 1e-5 ? sum / wsum : vec4(0.5, 1.0, 0.5, 1.0);
    float vis = ao.a;
    // how much sky the bent normal sees against the surface normal's view (directional occlusion)
    vec3 P = viewPos(uv, z);
    vec3 l = posFull(p - ivec2(1, 0)), r = posFull(p + ivec2(1, 0)), b = posFull(p - ivec2(0, 1)), t = posFull(p + ivec2(0, 1));
    vec3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
    vec3 dy = abs(t.z - P.z) < abs(P.z - b.z) ? t - P : P - b;
    vec3 Nv = normalize(cross(dx, dy));
    if (dot(Nv, -P) < 0.0) Nv = -Nv;
    vec3 N = uCamRot * Nv;
    vec3 bent = normalize(ao.rgb * 2.0 - 1.0);
    vec3 eN = shEval(N), eB = shEval(bent);
    vec3 ratio = clamp(eB / max(eN, vec3(1e-4)), vec3(0.3), vec3(1.3));
    vec3 keep = vis * mix(vec3(1.0), ratio, 0.6);
    c.rgb = max(c.rgb - ind.rgb * (1.0 - keep), vec3(0.0));
    if (uDebug == 3) c.rgb = vec3(vis);
  }
  if (uContact != 0 && ind.a > 0.02 && uDebug != 3) {
    vec3 P = viewPos(uv, z);
    float s = contactShadow(P, z, p);
    c.rgb *= 1.0 - ind.a * (1.0 - s);
  }
  imageStore(uColor, p, c);
}
#endif
#endif
