// taa.glsl: temporal anti-aliasing resolve (engine/render_taa.cpp), on the HDR image after the sky, clouds and
// particles. Each frame is drawn with a sub-pixel jitter (Halton 2,3); the history is reprojected with motion vectors,
// clipped to the current neighbourhood's colour variance and blended in at ~1/16.
// Motion: models write their own (last frame's instance and joint matrices); everything else is assumed still in the
// frame of the planet (or flat world) under the camera: its position from the depth (reversed-Z: view z = near/depth),
// carried through the planet's turn and orbit to last frame's camera (uReproj). The sky reprojects as directions.
// Ported from Godot servers/rendering/renderer_rd/shaders/effects/taa_resolve.glsl (MIT; Copyright (c) 2016-2022 Panos
// Karabelas; Godot Engine contributors), itself from Spartan Engine's TAA. Changes: OpenGL 4.5 compute without the
// shared-memory tile, Kosmos motion (above), variance clipping in YCoCg, sky-aware disocclusion.
#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uColor;        // this frame (HDR, jittered)
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 2) uniform sampler2D uVelocity;     // models' own motion; >= 1000: none written
layout(binding = 3) uniform sampler2D uHistory;      // last frame's result
layout(binding = 4) uniform sampler2D uPrevMotion;   // last frame's motion (disocclusion)
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rg16f, binding = 1) uniform writeonly image2D uMotionOut;

uniform ivec2 uSize;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform float uNear;
uniform vec2 uJitter;      // this frame's jitter (ndc)
uniform mat4 uReproj;      // camera-relative now -> last frame's clip (un-jittered), through the planet's frame
uniform mat4 uPrevSky;     // the same for directions (the sky)
uniform int uValid;        // a usable history exists
uniform float uFeedback;   // weight of the new frame when nothing moves (1/16)

const float FLT_EPS = 1e-6;

vec3 rgb2ycocg(vec3 c) { return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }
vec3 ycocg2rgb(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
vec3 reinhard(vec3 c) { return c / (1.0 + max(c.r, max(c.g, c.b))); }
vec3 reinhardInv(vec3 c) { return c / max(1.0 - max(c.r, max(c.g, c.b)), 1e-4); }
vec3 loadColor(ivec2 p) { return reinhard(max(texelFetch(uColor, clamp(p, ivec2(0), uSize - 1), 0).rgb, vec3(0.0))); }

// the uv motion (last frame - now, un-jittered) of the surface seen at pixel p
vec2 motionAt(ivec2 p) {
  vec2 v = texelFetch(uVelocity, p, 0).rg;
  if (v.x < 1000.0) return v;
  float d = texelFetch(uDepth, p, 0).r;
  vec2 uv = (vec2(p) + 0.5) / vec2(uSize);
  vec2 ndc = uv * 2.0 - 1.0 - uJitter;   // where the surface really is (the jitter moved it)
  vec3 rdv = vec3(ndc * uTan, -1.0);
  vec4 clip = d > 0.0 ? uReproj * vec4(uCamRot * (rdv * (uNear / d)), 1.0) : uPrevSky * vec4(uCamRot * normalize(rdv), 0.0);
  if (clip.w <= FLT_EPS) return vec2(0.0);
  return (clip.xy / clip.w - ndc) * 0.5;
}

// Catmull-Rom history fetch (9 bilinear taps; sharp under motion)
// Source: https://gist.github.com/TheRealMJP/c83b8c0f46b63f3a88a5986f4fa982b1 (MIT, via Godot)
vec3 sampleHistory(vec2 uv) {
  vec2 res = vec2(uSize);
  vec2 sp = uv * res;
  vec2 t1 = floor(sp - 0.5) + 0.5;
  vec2 f = sp - t1;
  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);
  vec2 w12 = w1 + w2;
  vec2 t0 = (t1 - 1.0) / res, t3 = (t1 + 2.0) / res, t12 = (t1 + w2 / w12) / res;
  vec3 r = vec3(0.0);
  r += textureLod(uHistory, vec2(t0.x, t0.y), 0.0).rgb * w0.x * w0.y;
  r += textureLod(uHistory, vec2(t12.x, t0.y), 0.0).rgb * w12.x * w0.y;
  r += textureLod(uHistory, vec2(t3.x, t0.y), 0.0).rgb * w3.x * w0.y;
  r += textureLod(uHistory, vec2(t0.x, t12.y), 0.0).rgb * w0.x * w12.y;
  r += textureLod(uHistory, vec2(t12.x, t12.y), 0.0).rgb * w12.x * w12.y;
  r += textureLod(uHistory, vec2(t3.x, t12.y), 0.0).rgb * w3.x * w12.y;
  r += textureLod(uHistory, vec2(t0.x, t3.y), 0.0).rgb * w0.x * w3.y;
  r += textureLod(uHistory, vec2(t12.x, t3.y), 0.0).rgb * w12.x * w3.y;
  r += textureLod(uHistory, vec2(t3.x, t3.y), 0.0).rgb * w3.x * w3.y;
  return max(r, vec3(0.0));
}

// "Temporal Reprojection Anti-Aliasing" (Playdead): pull the history toward the box's centre until it is inside
vec3 clipAabb(vec3 mn, vec3 mx, vec3 p, vec3 q) {
  vec3 c = 0.5 * (mx + mn), e = 0.5 * (mx - mn) + 1e-5;
  vec3 v = q - c;
  vec3 a = abs(v / e);
  float m = max(a.x, max(a.y, a.z));
  return m > 1.0 ? c + v / m : q;
}

void main() {
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(px, uSize))) return;
  vec2 uv = (vec2(px) + 0.5) / vec2(uSize);
  // the 3x3 neighbourhood: colour moments (YCoCg, tonemapped) and the nearest surface (its motion: edges of moving
  // things carry their own motion, not the background's)
  vec3 m1 = vec3(0.0), m2 = vec3(0.0), cur = vec3(0.0);
  float best = -1.0;
  ivec2 bestP = px;
  for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
      ivec2 q = px + ivec2(x, y);
      vec3 c = rgb2ycocg(loadColor(q));
      if (x == 0 && y == 0) cur = c;
      m1 += c;
      m2 += c * c;
      float d = texelFetch(uDepth, clamp(q, ivec2(0), uSize - 1), 0).r;   // reversed-Z: larger is nearer
      if (d > best) best = d, bestP = clamp(q, ivec2(0), uSize - 1);
    }
  vec2 mv = motionAt(bestP);
  vec2 huv = uv + mv;
  imageStore(uMotionOut, px, vec4(mv, 0.0, 0.0));
  vec3 outC = cur;
  float w = 1.0;
  if (uValid != 0 && all(greaterThanEqual(huv, vec2(0.0))) && all(lessThanEqual(huv, vec2(1.0)))) {
    vec3 hist = rgb2ycocg(reinhard(sampleHistory(huv)));
    // variance clipping: a tight box when moving (no trails), a looser one when still (no flicker)
    vec3 mu = m1 / 9.0, sigma = sqrt(abs(m2 / 9.0 - mu * mu));
    float speed = length(mv * vec2(uSize));
    float gamma = mix(1.25, 0.9, clamp(speed / 4.0, 0.0, 1.0));
    hist = clipAabb(mu - gamma * sigma, mu + gamma * sigma, mu, hist);
    // disocclusion: what was here last frame moved differently (it was something else)
    vec2 pm = textureLod(uPrevMotion, huv, 0.0).rg;
    float disocc = clamp((length((pm - mv) * vec2(uSize)) - 0.5) * 0.25, 0.0, 1.0);
    // flicker: a pixel that jumps in brightness against its (clipped) history takes less of it (Godot's anti-flicker)
    float lc = cur.x, lh = hist.x;
    float k = 1.0 - abs(lc - lh) / max(lc, max(lh, 0.2));
    w = uFeedback * mix(0.5, 1.0, k * k);
    w = clamp(w + disocc + clamp(speed / 64.0, 0.0, 0.25), 0.0, 1.0);
    outC = mix(hist, cur, w);
  }
  imageStore(uOut, px, vec4(reinhardInv(max(ycocg2rgb(outC), vec3(0.0))), 1.0));
}
#endif
