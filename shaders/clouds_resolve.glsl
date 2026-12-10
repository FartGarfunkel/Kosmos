// clouds_resolve.glsl: temporal accumulation of the cloud march (engine/vfx_clouds.cpp). Each pixel finds where its
// cloud was last frame (reprojected in the planet's frame, so a turning planet or a moving camera keeps the clouds
// still), blends 1 part new to ~9 parts history, and clamps the history to what the new frame's neighbourhood allows
// (no ghosts when clouds uncover the land). Directions with no cloud reproject as directions (infinitely far).
#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uRaw;        // this frame's march
layout(binding = 1) uniform sampler2D uRawD;
layout(binding = 2) uniform sampler2D uHist;       // last frame's result
layout(binding = 3) uniform sampler2D uHistD;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rg32f, binding = 1) uniform writeonly image2D uOutD;
uniform ivec2 uSize;
uniform mat3 uCamRot;
uniform vec2 uTan;
uniform mat4 uReproj;      // camera-relative now -> last frame's clip space
uniform int uValid;
uniform float uBlend;      // weight of the new frame

void main() {
  ivec2 px = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(px, uSize))) return;
  vec4 cur = texelFetch(uRaw, px, 0);
  vec2 curD = texelFetch(uRawD, px, 0).rg;
  vec4 mn = cur, mx = cur;
  vec2 dmn = curD, dmx = curD;
  for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
      if (x == 0 && y == 0) continue;
      ivec2 q = clamp(px + ivec2(x, y), ivec2(0), uSize - 1);
      vec4 s = texelFetch(uRaw, q, 0);
      vec2 sd = texelFetch(uRawD, q, 0).rg;
      mn = min(mn, s);
      mx = max(mx, s);
      dmn = min(dmn, sd);
      dmx = max(dmx, sd);
    }
  vec4 outC = cur;
  vec2 outD = curD;
  if (uValid != 0) {
    vec2 uv = (vec2(px) + 0.5) / vec2(uSize);
    vec3 rd = uCamRot * normalize(vec3((uv * 2.0 - 1.0) * uTan, -1.0));
    float t = curD.y > 0.0 ? curD.y : 0.0;
    vec4 clip = t > 0.0 ? uReproj * vec4(rd * t, 1.0) : uReproj * vec4(rd, 0.0);
    if (clip.w > 1e-6) {
      vec2 puv = clip.xy / clip.w * 0.5 + 0.5;
      if (all(greaterThanEqual(puv, vec2(0.0))) && all(lessThanEqual(puv, vec2(1.0)))) {
        vec4 h = texture(uHist, puv);
        vec2 hd = texture(uHistD, puv).rg;
        // widen the box a little: the march is noisy by design (jitter), the history is the smooth part
        vec4 ext = (mx - mn) * 0.25;
        h = clamp(h, mn - ext, mx + ext);
        hd = clamp(hd, dmn, dmx);
        outC = mix(h, cur, uBlend);
        outD = mix(hd, curD, uBlend);
        if (curD.x <= 0.0 || hd.x <= 0.0) outD.x = max(curD.x, hd.x);
      }
    }
  }
  imageStore(uOut, px, outC);
  imageStore(uOutD, px, vec4(outD, 0.0, 0.0));
}
#endif
