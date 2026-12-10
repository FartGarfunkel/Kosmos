// water_fft.glsl: the ocean's wave cascades on the GPU (engine/render_water.cpp). One JONSWAP spectrum (wind speed,
// fetch, swell) is split into 3 cascades by wavelength: each cascade is a square tile of its own size and holds only its
// band of wave numbers [kmin, kmax), so the sum of the cascades is the whole sea with nothing counted twice. Per frame:
// the spectrum is moved in time (MODULATE), inverse-FFT'd along rows, transposed, FFT'd along rows again (FFT,
// TRANSPOSE) and unpacked (UNPACK) into a displacement map (rgb: along u, height, along v) and a normal map (rg: height
// gradient, b: Jacobian, a: foam that builds where waves fold and fades with time). The CPU (water_sim.cpp) runs the
// same maths on the two big cascades for buoyancy, so boats ride the waves you see.
// Variants: SPECTRUM, MODULATE, BUTTERFLY, FFT, TRANSPOSE, UNPACK; SIZE128 / SIZE512 (else 256).
//
// Ported from GodotOceanWaves assets/shaders/compute/spectrum_compute.glsl, spectrum_modulate.glsl, fft_butterfly.glsl,
// fft_compute.glsl, transpose.glsl, fft_unpack.glsl (MIT, Copyright (c) 2024 Ethan Truong); after Tessendorf,
// "Simulating Ocean Water" and Horvath, "Empirical Directional Wave Spectra for Computer Graphics". Changes: GL 4.5
// (bindings without sets, uniforms instead of push constants), every cascade in one dispatch, band-limited cascades,
// the dispersion quantised to a repeat period (time stays small enough for floats), choppiness, a Jacobian channel.
#ifdef COMPUTE
#if defined(SIZE128)
#define MAP_SIZE 128u
#elif defined(SIZE512)
#define MAP_SIZE 512u
#else
#define MAP_SIZE 256u
#endif
#define NUM_SPECTRA 4u
#define G 9.81
#define WPI 3.141592653589793

uniform vec4 uCascade[4];   // x tile length (m), y k min, z k max (rad/m), w choppiness
uniform vec4 uSpec;         // x JONSWAP alpha, y peak angular frequency, z wind speed (m/s), w wind angle (rad, from +u toward +v)
uniform vec4 uSpec2;        // x depth (m), y swell, z detail, w spread
uniform ivec2 uSeed;
uniform float uTime;        // seconds, wrapped to the repeat period
uniform float uOmega0;      // 2 pi / repeat period: every wave's angular frequency is a multiple of it
uniform vec4 uFoam;         // x whitecap (Jacobian below which foam grows), y grow, z decay (this frame)

vec2 mulc(vec2 a, vec2 b) { return vec2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }
vec2 conjc(vec2 a) { return vec2(a.x, -a.y); }
vec2 expc(float x) { return vec2(cos(x), sin(x)); }

// data[cascade][layer 0..7][row][col]: layers 0-3 the input of an FFT pass, 4-7 its output
#define FFT_INDEX(c, layer, row, col) ((((c) * 8u + (layer)) * MAP_SIZE + (row)) * MAP_SIZE + (col))

#if defined(SPECTRUM)
layout(local_size_x = 16, local_size_y = 16) in;
layout(rgba32f, binding = 0) uniform writeonly image2DArray uSpectrum;

// (https://www.shadertoy.com/view/Xt3cDn) the same integer hash runs on the CPU (water_sim.cpp)
vec2 hash2(uvec2 x) {
  uint h32 = x.y + 374761393u + x.x * 3266489917u;
  h32 = 2246822519u * (h32 ^ (h32 >> 15));
  h32 = 3266489917u * (h32 ^ (h32 >> 13));
  uint n = h32 ^ (h32 >> 16);
  uvec2 rz = uvec2(n, n * 48271u);
  return vec2((rz >> 1) & uvec2(0x7FFFFFFFu)) / float(0x7FFFFFFF);
}
vec2 gaussian(vec2 x) {   // Box-Muller
  float r = sqrt(-2.0 * log(max(x.x, 1e-7)));
  float th = 2.0 * WPI * x.y;
  return vec2(r * cos(th), r * sin(th));
}
vec2 dispersion(float k) {   // angular frequency and its derivative (finite depth)
  float a = min(k * uSpec2.x, 20.0);
  float b = tanh(a);
  float w = sqrt(G * k * b);
  return vec2(w, 0.5 * G * (b + a * (1.0 - b * b)) / max(w, 1e-6));
}
float lhNorm(float s) {
  float a = sqrt(s);
  return s < 0.4 ? (0.5 / WPI) + s * (0.220636 + s * (-0.109 + s * 0.090)) : inversesqrt(WPI) * (a * 0.5 + (1.0 / a) * 0.0625);
}
float hasselmann(float w, float wp, float U, float theta) {
  float p = w / wp;
  float s = w <= wp ? 6.97 * pow(abs(p), 4.06) : 9.77 * pow(abs(p), -2.33 - 1.45 * (U * wp / G - 1.17));
  float sxi = 16.0 * tanh(wp / w) * uSpec2.y * uSpec2.y;
  return lhNorm(s + sxi) * pow(abs(cos((theta - uSpec.w) * 0.5)), 2.0 * (s + sxi));
}
float tma(float w, float wp, float alpha) {
  float sigma = w <= wp ? 0.07 : 0.09;
  float r = exp(-(w - wp) * (w - wp) / (2.0 * sigma * sigma * wp * wp));
  float jonswap = (alpha * G * G) / pow(w, 5.0) * exp(-1.25 * pow(wp / w, 4.0)) * pow(3.3, r);
  float wh = min(w * sqrt(uSpec2.x / G), 2.0);
  float kd = wh <= 1.0 ? 0.5 * wh * wh : 1.0 - 0.5 * (2.0 - wh) * (2.0 - wh);
  return jonswap * kd;
}
vec2 amplitude(ivec2 id, uint c) {
  float L = uCascade[c].x;
  float dk = 2.0 * WPI / L;
  vec2 kv = vec2(id - ivec2(MAP_SIZE / 2u)) * dk;
  float k = length(kv) + 1e-6;
  if (k < uCascade[c].y || k >= uCascade[c].z) return vec2(0.0);   // another cascade's band
  float theta = atan(kv.x, kv.y);
  vec2 d = dispersion(k);
  float wnorm = d.y / k * dk * dk;
  float s = tma(d.x, uSpec.y, uSpec.x);
  float dir = mix(0.5 / WPI, hasselmann(d.x, uSpec.y, uSpec.z, theta), 1.0 - uSpec2.w) * exp(-(1.0 - uSpec2.z) * (1.0 - uSpec2.z) * k * k);
  ivec2 idc = id - ivec2(MAP_SIZE / 2u);   // (centred: the same waves at any map size, and on the CPU)
  uvec2 h = uvec2(idc + uSeed + ivec2(int(c) * 7919, int(c) * 104729));
  return gaussian(hash2(h)) * sqrt(max(2.0 * s * dir * wnorm, 0.0));
}
void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID);
  if (any(greaterThanEqual(id.xy, ivec2(MAP_SIZE)))) return;
  ivec2 id1 = ivec2((ivec2(MAP_SIZE) - id.xy) % ivec2(MAP_SIZE));
  imageStore(uSpectrum, id, vec4(amplitude(id.xy, uint(id.z)), conjc(amplitude(id1, uint(id.z)))));
}

#elif defined(MODULATE)
layout(local_size_x = 16, local_size_y = 16) in;
layout(rgba32f, binding = 0) uniform readonly image2DArray uSpectrum;
layout(std430, binding = 0) buffer FFTBuf { vec2 data[]; };
void main() {
  uvec3 id = gl_GlobalInvocationID;
  uint c = id.z;
  vec2 kv = (vec2(id.xy) - float(MAP_SIZE / 2u)) * 2.0 * WPI / uCascade[c].x;
  float k = length(kv) + 1e-6;
  vec2 ku = kv / k;
  vec4 h0 = imageLoad(uSpectrum, ivec3(id));   // xy h0(k), zw conj(h0(-k))
  float w = sqrt(G * k * tanh(min(k * uSpec2.x, 20.0)));
  w = floor(w / uOmega0 + 0.5) * uOmega0;      // a whole number of turns per repeat period
  vec2 m = expc(w * uTime);
  vec2 h = mulc(h0.xy, m) + mulc(h0.zw, conjc(m));
  vec2 hi = vec2(-h.y, h.x);
  float chop = uCascade[c].w;
  // (the transposed FFT swaps the axes: u pairs with k.y, v with k.x)
  vec2 hx = hi * ku.y * chop, hy = h, hz = hi * ku.x * chop;
  vec2 dhy_dx = hi * kv.y, dhy_dz = hi * kv.x;
  vec2 dhx_dx = -h * kv.y * ku.y * chop, dhz_dz = -h * kv.x * ku.x * chop, dhz_dx = -h * kv.y * ku.x * chop;
  data[FFT_INDEX(c, 0u, id.y, id.x)] = vec2(hx.x - hy.y, hx.y + hy.x);
  data[FFT_INDEX(c, 1u, id.y, id.x)] = vec2(hz.x - dhy_dx.y, hz.y + dhy_dx.x);
  data[FFT_INDEX(c, 2u, id.y, id.x)] = vec2(dhy_dz.x - dhx_dx.y, dhy_dz.y + dhx_dx.x);
  data[FFT_INDEX(c, 3u, id.y, id.x)] = vec2(dhz_dz.x - dhz_dx.y, dhz_dz.y + dhz_dx.x);
}

#elif defined(BUTTERFLY)
layout(local_size_x = 64) in;
layout(std430, binding = 1) buffer Butterfly { vec4 butterfly[]; };   // log2(N) x N: read indices, twiddle
void main() {
  uint col = gl_GlobalInvocationID.x, stage = gl_GlobalInvocationID.y;
  if (col >= MAP_SIZE / 2u) return;
  uint stride = 1u << stage, mid = MAP_SIZE >> (stage + 1u);
  uint i = col >> stage, j = col % stride;
  vec2 tw = expc(WPI / float(stride) * float(j));
  uint r0 = stride * i + j, r1 = stride * (i + mid) + j;
  uint w0 = stride * (2u * i) + j, w1 = stride * (2u * i + 1u) + j;
  vec2 ri = vec2(uintBitsToFloat(r0), uintBitsToFloat(r1));
  butterfly[stage * MAP_SIZE + w0] = vec4(ri, tw);
  butterfly[stage * MAP_SIZE + w1] = vec4(ri, -tw);
}

#elif defined(FFT)
// one row per work group (Stockham, decimation in time): layers 0-3 -> 4-7; z = cascade * 4 + spectrum
layout(local_size_x = MAP_SIZE) in;
layout(std430, binding = 0) buffer FFTBuf { vec2 data[]; };
layout(std430, binding = 1) readonly buffer Butterfly { vec4 butterfly[]; };
shared vec2 rowShared[2u * MAP_SIZE];
void main() {
  uint col = gl_LocalInvocationID.x, row = gl_WorkGroupID.y;
  uint c = gl_WorkGroupID.z / NUM_SPECTRA, s = gl_WorkGroupID.z % NUM_SPECTRA;
  uint stages = findMSB(MAP_SIZE);
  rowShared[col] = data[FFT_INDEX(c, s, row, col)];
  for (uint st = 0u; st < stages; st++) {
    barrier();
    uint rd = st % 2u, wr = (st + 1u) % 2u;
    vec4 b = butterfly[st * MAP_SIZE + col];
    uvec2 ri = floatBitsToUint(b.xy);
    vec2 up = rowShared[rd * MAP_SIZE + ri.x], lo = rowShared[rd * MAP_SIZE + ri.y];
    rowShared[wr * MAP_SIZE + col] = up + mulc(lo, b.zw);
  }
  barrier();
  data[FFT_INDEX(c, NUM_SPECTRA + s, row, col)] = rowShared[(stages % 2u) * MAP_SIZE + col];
}

#elif defined(TRANSPOSE)
// layers 4-7 -> 0-3, transposed (32 x 32 tiles); z = cascade * 4 + spectrum
layout(local_size_x = 32, local_size_y = 32) in;
layout(std430, binding = 0) buffer FFTBuf { vec2 data[]; };
shared vec2 tile[32][33];
void main() {
  uvec2 blk = gl_WorkGroupID.xy, lid = gl_LocalInvocationID.xy;
  uint c = gl_WorkGroupID.z / NUM_SPECTRA, s = gl_WorkGroupID.z % NUM_SPECTRA;
  uvec2 id = gl_GlobalInvocationID.xy;
  tile[lid.y][lid.x] = data[FFT_INDEX(c, NUM_SPECTRA + s, id.y, id.x)];
  barrier();
  id = blk.yx * 32u + lid.xy;
  data[FFT_INDEX(c, s, id.y, id.x)] = tile[lid.x][lid.y];
}

#elif defined(MIPS)
// one mip level of both maps from the level above (2 x 2 box), every cascade at once (cheaper than the driver's mipmap
// generation, which blits layer by layer)
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2DArray uSrcDisp;
layout(binding = 1) uniform sampler2DArray uSrcNorm;
layout(rgba16f, binding = 0) uniform writeonly image2DArray uDstDisp;
layout(rgba16f, binding = 1) uniform writeonly image2DArray uDstNorm;
uniform int uSrcLevel;
void main() {
  ivec3 id = ivec3(gl_GlobalInvocationID);
  if (any(greaterThanEqual(id.xy, imageSize(uDstDisp).xy))) return;
  ivec2 s = id.xy * 2;
  vec4 d = vec4(0.0), n = vec4(0.0);
  for (int k = 0; k < 4; k++) {
    ivec3 p = ivec3(s + ivec2(k & 1, k >> 1), id.z);
    d += texelFetch(uSrcDisp, p, uSrcLevel);
    n += texelFetch(uSrcNorm, p, uSrcLevel);
  }
  imageStore(uDstDisp, id, d * 0.25);
  imageStore(uDstNorm, id, n * 0.25);
}

#elif defined(UNPACK)
layout(local_size_x = 16, local_size_y = 16, local_size_z = 2) in;
layout(rgba16f, binding = 0) uniform writeonly image2DArray uDisp;
layout(rgba16f, binding = 1) uniform image2DArray uNorm;
layout(std430, binding = 0) readonly buffer FFTBuf { vec2 data[]; };
void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  uint c = gl_WorkGroupID.z;
  ivec3 id = ivec3(p, c);
  float sgn = ((p.x ^ p.y) & 1u) == 0u ? 1.0 : -1.0;   // ifftshift
  vec2 l0 = data[FFT_INDEX(c, 4u, p.y, p.x)] * sgn, l1 = data[FFT_INDEX(c, 5u, p.y, p.x)] * sgn;
  vec2 l2 = data[FFT_INDEX(c, 6u, p.y, p.x)] * sgn, l3 = data[FFT_INDEX(c, 7u, p.y, p.x)] * sgn;
  if (gl_LocalInvocationID.z == 0u) {
    imageStore(uDisp, id, vec4(l0.x, l0.y, l1.x, 0.0));
  } else {
    float dhy_dx = l1.y, dhy_dz = l2.x, dhx_dx = l2.y, dhz_dz = l3.x, dhz_dx = l3.y;
    float jac = (1.0 + dhx_dx) * (1.0 + dhz_dz) - dhz_dx * dhz_dx;
    float foam = imageLoad(uNorm, id).a * uFoam.z + max(uFoam.x - jac, 0.0) * uFoam.y;
    vec2 grad = vec2(dhy_dx, dhy_dz) / (1.0 + abs(vec2(dhx_dx, dhz_dz)));
    imageStore(uNorm, id, vec4(grad, jac, clamp(foam, 0.0, 1.0)));
  }
}
#endif
#endif
