// exposure.glsl: eye adaptation (compute). HISTOGRAM: a 64-bin histogram of log2 luminance over every 2nd pixel of
// the HDR image (bin 0 collects black: empty space must not drag the exposure up). Metering is centre-weighted and
// pixels with no geometry (space, sky) count a quarter: from orbit the planet sets the exposure, not the dim galaxy
// band round it, while a bright sky still darkens the view a little. AVERAGE: one group averages the
// bins between the 45th and 95th percentile (dark corners and the sun's disc both ignored), turns that into the
// exposure that maps it to the key value, and eases toward it over time (in log space, like an eye).
// Inside an atmosphere the sky counts fully (uSkyWeight: a bright sunset sky keeps the backlit land dark, as a camera
// would), and adaptation is partial (uAdaptK < 1): dusk and night stay darker than noon.
#include "common.glsl"

#ifdef COMPUTE
layout(std430, binding = 7) buffer Exposure {
  uint hist[64];
  float exposure;
  float avgLum;
  float pad0, pad1;
};
const float MIN_LOG = -12.0, LOG_RANGE = 20.0;

#ifdef HISTOGRAM
layout(local_size_x = 16, local_size_y = 16) in;
layout(binding = 0) uniform sampler2D uSrc;
layout(binding = 1) uniform sampler2D uDepth;
uniform ivec2 uSize;     // the source's size
uniform float uSkyWeight;   // weight of pixels with no geometry (0.25 in space, 1 under a sky)
shared uint sBins[64];
void main() {
  uint li = gl_LocalInvocationIndex;
  if (li < 64u) sBins[li] = 0u;
  barrier();
  ivec2 p = ivec2(gl_GlobalInvocationID.xy) * 2;
  if (p.x < uSize.x && p.y < uSize.y) {
    vec3 c = texelFetch(uSrc, p, 0).rgb;
    float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
    uint bin = 0u;
    if (lum > exp2(MIN_LOG)) bin = 1u + uint(clamp((log2(lum) - MIN_LOG) / LOG_RANGE * 63.0, 0.0, 62.0));
    vec2 uv = (vec2(p) + 0.5) / vec2(uSize);
    float centre = 1.0 - smoothstep(0.15, 0.7, length((uv - 0.5) * vec2(float(uSize.x) / float(uSize.y), 1.0)));
    float geo = texelFetch(uDepth, p, 0).r > 0.0 ? 1.0 : uSkyWeight;
    atomicAdd(sBins[bin], uint(geo * mix(4.0, 16.0, centre) + 0.5));
  }
  barrier();
  if (li < 64u) atomicAdd(hist[li], sBins[li]);
}
#endif

#ifdef AVERAGE
layout(local_size_x = 64) in;
uniform float uKey;
uniform float uMinExp, uMaxExp;
uniform float uAdapt;    // 0..1 of the way to the target this frame
uniform float uAdaptK;   // how much of the brightness difference to the key is made up (1: all of it)
shared uint sCount[64];
void main() {
  uint i = gl_LocalInvocationIndex;
  sCount[i] = hist[i];
  hist[i] = 0u;          // ready for the next frame
  barrier();
  if (i != 0u) return;
  float total = 0.0;
  for (int b = 1; b < 64; b++) total += float(sCount[b]);
  float cur = exposure > 0.0 ? exposure : 1.0;
  if (total < 1.0) { exposure = cur; return; }
  float lo = total * 0.45, hi = total * 0.95, acc = 0.0, sum = 0.0, w = 0.0;
  for (int b = 1; b < 64; b++) {
    float c = float(sCount[b]);
    float a0 = max(acc, lo), a1 = min(acc + c, hi);
    acc += c;
    if (a1 > a0) {
      sum += (MIN_LOG + (float(b - 1) + 0.5) / 63.0 * LOG_RANGE) * (a1 - a0);
      w += a1 - a0;
    }
  }
  float avgLog = w > 0.0 ? sum / w : 0.0;
  avgLum = exp2(avgLog);
  float target = clamp(pow(uKey / avgLum, uAdaptK), uMinExp, uMaxExp);
  exposure = exp2(mix(log2(cur), log2(target), clamp(uAdapt, 0.0, 1.0)));
}
#endif
#endif
