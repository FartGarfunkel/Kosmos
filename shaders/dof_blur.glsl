// dof_blur.glsl: motion blur and depth of field (engine/render_dof.cpp), compute, on the HDR image after TAA and before
// bloom and exposure. Both read the view's colour and write a copy that replaces it.
//   MOTION  each pixel averages the image along its own motion (TAA's per-pixel motion: models' own, the camera's for
//           the rest), scaled by the shutter (0.5 = half the frame), at most uMaxPx long; 12 jittered taps
//   DOF     a thin lens: the circle of confusion of a point at depth z when focused at S is f^2 / (N (S - f)) * |1 - S/z|
//           on the sensor (f focal length from the FOV on a 24 mm tall sensor, N the f-stop), in pixels here. A single
//           gather pass in a growing golden-angle spiral (Dennis Gustafsson's "Bokeh depth of field in a single pass"
//           idea): a sample adds to the pixel when its own circle reaches it; what lies behind the pixel spreads no
//           further than the pixel's own circle (sharp things in front stay sharp)
#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uColor;
layout(binding = 1) uniform sampler2D uDepth;      // reversed-Z, infinite far: view z = uNear / depth
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform ivec2 uSize;
uniform float uNear;

float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }   // interleaved gradient noise

#ifdef MOTION
layout(binding = 2) uniform sampler2D uMotion;     // uv: last frame - now
uniform float uShutter;
uniform float uMaxPx;
void main() {
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, uSize))) return;
  vec3 c0 = texelFetch(uColor, p, 0).rgb;
  vec2 m = -texelFetch(uMotion, p, 0).rg * uShutter;   // (now - last frame) x shutter, uv
  float len = length(m * vec2(uSize));
  if (len < 0.5) {
    imageStore(uOut, p, vec4(c0, 1.0));
    return;
  }
  if (len > uMaxPx) m *= uMaxPx / len;
  vec2 uv = (vec2(p) + 0.5) / vec2(uSize);
  float d0 = texelFetch(uDepth, p, 0).r;
  const int N = 12;
  float j = ign(vec2(p));
  vec3 acc = c0;
  float wsum = 1.0;
  for (int i = 0; i < N; i++) {
    float t = (float(i) + j) / float(N) - 0.5;
    vec2 s = uv + m * t;
    // a still thing in front of the pixel does not smear over it
    float ds = textureLod(uDepth, s, 0.0).r;
    float ms = length(textureLod(uMotion, s, 0.0).rg * uShutter * vec2(uSize));
    float w = ds > d0 * 1.02 ? clamp(ms / max(len, 1e-3), 0.0, 1.0) : 1.0;
    acc += textureLod(uColor, s, 0.0).rgb * w;
    wsum += w;
  }
  imageStore(uOut, p, vec4(acc / wsum, 1.0));
}
#endif

#ifdef DOF
uniform float uFocus;      // metres (< 0: focus on what the middle of the view sees)
uniform float uLensK;      // f^2 / (N * sensor height) * image height (/ (S - f): pixels of CoC per (1 - S/z))
uniform float uFocal;      // metres
uniform float uMaxCoc;     // pixels
float viewZ(float d) { return d > 0.0 ? uNear / d : 1e6; }
float focusDist() {
  if (uFocus > 0.0) return uFocus;
  float z = 1e6;   // auto: the nearest of five points round the middle
  for (int i = 0; i < 5; i++) {
    vec2 o = i == 0 ? vec2(0.0) : vec2(i == 1 ? 1.0 : i == 2 ? -1.0 : 0.0, i == 3 ? 1.0 : i == 4 ? -1.0 : 0.0) * 0.03;
    z = min(z, viewZ(textureLod(uDepth, vec2(0.5) + o, 0.0).r));
  }
  return clamp(z, 0.3, 1e4);
}
float cocOf(float z, float S) {   // signed pixels: < 0 in front of the focus
  float k = uLensK / max(S - uFocal, 1e-3);
  return clamp(k * (1.0 - S / z), -uMaxCoc, uMaxCoc);
}
void main() {
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, uSize))) return;
  float S = focusDist();
  vec2 uv = (vec2(p) + 0.5) / vec2(uSize), px = 1.0 / vec2(uSize);
  float z0 = viewZ(texelFetch(uDepth, p, 0).r);
  float c0 = abs(cocOf(z0, S));
  vec3 col = texelFetch(uColor, p, 0).rgb;
  float tot = 1.0;
  const float GOLDEN = 2.39996323;
  float ang = ign(vec2(p)) * 6.2831853;
  for (float r = 0.75; r < uMaxCoc; r += 1.25 / r * 2.0) {
    vec2 s = uv + vec2(cos(ang), sin(ang)) * px * r;
    ang += GOLDEN;
    vec3 sc = textureLod(uColor, s, 0.0).rgb;
    float zs = viewZ(textureLod(uDepth, s, 0.0).r);
    float cs = abs(cocOf(zs, S));
    if (zs > z0) cs = min(cs, c0 * 2.0);   // (behind the pixel: no further than the pixel's own blur)
    float m = smoothstep(r - 0.5, r + 0.5, cs);
    col += mix(col / tot, sc, m);
    tot += 1.0;
  }
  imageStore(uOut, p, vec4(col / tot, 1.0));
}
#endif
#endif
