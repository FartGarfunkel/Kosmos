// ibl.glsl: the sky light's filters (engine/render_sky.cpp), run on the captured sky cubemap:
//   PREFILTER  one mip of the reflection cubemap: GGX importance sampling at that mip's roughness, each sample read
//              from the capture's mip matching its solid angle (filtered importance sampling, few samples, no noise)
//   SH         the capture projected onto 9 spherical harmonics, convolved with the cosine lobe: diffuse sky light
// After Filament libs/ibl/src/CubemapIBL.cpp (roughnessFilter: GGX importance sampling with mip-filtered samples,
// lod <-> roughness mapping) and libs/ibl/src/CubemapSH.cpp (cosine-lobe convolution, sinc window against ringing)
// (Apache-2.0, Copyright (C) 2015 The Android Open Source Project). Modified: rewritten as GLSL compute for OpenGL 4.5.
#ifdef COMPUTE
const float PI = 3.14159265359;

// a cubemap texel's direction (GL face order and orientation; st in -1..1, t down the face)
vec3 faceDir(int face, vec2 st) {
  float s = st.x, t = st.y;
  if (face == 0) return vec3(1.0, -t, -s);
  if (face == 1) return vec3(-1.0, -t, s);
  if (face == 2) return vec3(s, 1.0, t);
  if (face == 3) return vec3(s, -1.0, -t);
  if (face == 4) return vec3(s, -t, 1.0);
  return vec3(-s, -t, -1.0);
}

#ifdef PREFILTER
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, binding = 0) uniform writeonly imageCube uOut;
layout(binding = 0) uniform samplerCube uSrc;
uniform int uSize;         // this mip's size
uniform float uSrcSize;    // the capture's size (mip 0)
uniform float uRough;      // perceptual roughness of this mip
uniform int uSamples;

vec2 hammersley(uint i, uint n) {
  uint b = i;
  b = (b << 16u) | (b >> 16u);
  b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
  b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
  b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
  b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
  return vec2(float(i) / float(n), float(b) * 2.3283064365386963e-10);
}

void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID);
  if (id.x >= uSize || id.y >= uSize) return;
  vec2 st = (vec2(id.xy) + 0.5) / float(uSize) * 2.0 - 1.0;
  vec3 N = normalize(faceDir(id.z, st));
  float a = max(uRough * uRough, 1e-3), a2 = a * a;
  vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
  vec3 T = normalize(cross(up, N)), B = cross(N, T);
  float omegaP = 4.0 * PI / (6.0 * uSrcSize * uSrcSize);
  vec3 sum = vec3(0.0);
  float wsum = 0.0;
  uint n = uint(uSamples);
  for (uint i = 0u; i < n; i++) {
    vec2 u = hammersley(i, n);
    float phi = 2.0 * PI * u.x;
    float cosT = sqrt((1.0 - u.y) / (1.0 + (a2 - 1.0) * u.y));
    float sinT = sqrt(max(1.0 - cosT * cosT, 0.0));
    vec3 H = T * (sinT * cos(phi)) + B * (sinT * sin(phi)) + N * cosT;
    vec3 L = 2.0 * dot(N, H) * H - N;   // view = normal (the split-sum assumption)
    float NoL = dot(N, L);
    if (NoL <= 0.0) continue;
    float d = cosT * cosT * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * d * d);
    float pdf = D * 0.25;                // D * NoH / (4 VoH), VoH = NoH
    float omegaS = 1.0 / (float(n) * pdf);
    float lod = max(0.5 * log2(omegaS / omegaP) + 1.0, 0.0);
    sum += textureLod(uSrc, L, lod).rgb * NoL;
    wsum += NoL;
  }
  imageStore(uOut, id, vec4(sum / max(wsum, 1e-6), 1.0));
}
#endif

#ifdef SH
layout(local_size_x = 256) in;
layout(binding = 0) uniform samplerCube uSrc;
layout(std430, binding = 23) writeonly buffer SkyOut { vec4 shOut[9]; };
uniform int uSize;         // the mip that is integrated (texels per face side)
uniform float uLod;
uniform float uWindow;     // band 2 window (sinc^4)
shared vec3 acc[9][256];

void main() {
  uint t = gl_LocalInvocationID.x;
  vec3 c[9];
  for (int i = 0; i < 9; i++) c[i] = vec3(0.0);
  int per = uSize * uSize, total = 6 * per;
  for (int k = int(t); k < total; k += 256) {
    int face = k / per, rem = k - face * per;
    ivec2 xy = ivec2(rem % uSize, rem / uSize);
    vec2 st = (vec2(xy) + 0.5) / float(uSize) * 2.0 - 1.0;
    vec3 d = faceDir(face, st);
    float l2 = dot(d, d);
    d *= inversesqrt(l2);
    float dw = 4.0 / float(per) / (l2 * sqrt(l2));   // the texel's solid angle
    vec3 L = textureLod(uSrc, d, uLod).rgb * dw;
    c[0] += L * 0.282095;
    c[1] += L * 0.488603 * d.y;
    c[2] += L * 0.488603 * d.z;
    c[3] += L * 0.488603 * d.x;
    c[4] += L * 1.092548 * d.x * d.y;
    c[5] += L * 1.092548 * d.y * d.z;
    c[6] += L * 0.315392 * (3.0 * d.z * d.z - 1.0);
    c[7] += L * 1.092548 * d.x * d.z;
    c[8] += L * 0.546274 * (d.x * d.x - d.y * d.y);
  }
  for (int i = 0; i < 9; i++) acc[i][t] = c[i];
  barrier();
  for (uint s = 128u; s > 0u; s >>= 1u) {
    if (t < s)
      for (int i = 0; i < 9; i++) acc[i][t] += acc[i][t + s];
    barrier();
  }
  if (t == 0u) {
    // irradiance = sum A_l L_lm Y_lm with A = (PI, 2PI/3, PI/4); stored divided by PI (it multiplies albedo)
    shOut[0] = vec4(acc[0][0], 0.0);
    for (int i = 1; i < 4; i++) shOut[i] = vec4(acc[i][0] * (2.0 / 3.0), 0.0);
    for (int i = 4; i < 9; i++) shOut[i] = vec4(acc[i][0] * 0.25 * uWindow, 0.0);
  }
}
#endif
#endif
