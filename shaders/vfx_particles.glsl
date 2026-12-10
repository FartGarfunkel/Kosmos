// vfx_particles.glsl: draws every particle in one indirect draw (engine/vfx_particles.cpp): six vertices per particle,
// read from the sorted draw list (far to near). Premultiplied alpha: alpha-blended particles write their coverage,
// additive ones write 0 (blend ONE, ONE_MINUS_SRC_ALPHA does both in one pass). Curves (colour, alpha, size over
// life) come from a baked texture row per emitter; textures from the VFX texture array (flipbooks: cells of a layer).
// Soft particles fade where they meet the scene; lit ones were lit per particle in the KEYS pass.
// VELOCITY: the same quads into the TAA's velocity target (render_taa.cpp), where a particle covers its pixel well
// enough: their own motion (last frame's position from their velocity), so fast sparks and debris do not smear.
#include "common.glsl"
#include "lighting.glsl"   // FrameData (motion vectors: last frame's view-projection), the BRDF water_common.glsl uses
#ifdef VELOCITY
uniform float uDt;
#endif
#include "vfx_particle_common.glsl"
#include "atmosphere.glsl"   // aerial perspective (render_sky.cpp)
#include "skylight.glsl"
#include "water_common.glsl"  // the sea over / round particles (WaterParams, render_water.cpp)

uniform mat4 uViewProj;
uniform vec3 uCamOffset;     // this view's camera - the simulating camera
uniform vec3 uCamRight, uCamUp;
uniform vec3 uPlanetCenter;  // camera-relative ("up" for flat particles)
uniform float uNear;
uniform float uCurveRows;
uniform vec2 uInvScreen;
uniform int uApOn;           // 1: the LUT atmosphere's haze lies between the eye and each particle
uniform int uCloudsOn;       // 1: the cloud layer of this view (uCloud, uCloudD) hides particles behind it
uniform vec4 uHaze;          // the weather's haze: rgb lit colour, a density (1/m) (vfx_clouds.cpp)
uniform float uHazeSky;      // distance the sky counts as (m)
uniform int uWaterOn;        // 1: WaterParams is bound (the sea, the box the camera is in)
layout(binding = 0) uniform sampler2DArray uTex;
layout(binding = 1) uniform sampler2D uDepth;
layout(binding = 2) uniform sampler2D uCurves;
layout(binding = 3) uniform sampler2D uCloud;    // rgb the cloud's light, a what it lets through
layout(binding = 4) uniform sampler2D uCloudD;   // x distance to where the cloud starts

#ifdef VERTEX
layout(std430, binding = 17) readonly buffer DrawList { uint drawList[]; };
layout(std430, binding = 19) readonly buffer PLightBuf { vec4 plight[]; };
out vec4 vColor;
out vec3 vUV;
out float vViewZ;
out float vDist;
out vec3 vRel;
flat out float vSoft;
flat out float vAlphaBlend;
#ifdef VELOCITY
out vec4 vCurClip, vPrevClip;
#endif

const vec2 kCorner[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
  uint pi = drawList[gl_VertexID / 6];
  vec2 c = kCorner[gl_VertexID % 6];
  Particle P = particles[pi];
  Slot s = slots[P.info.x];
  float t = clamp(P.posAge.w / P.velLife.w, 0.0, 1.0);
  float u = (t * 63.0 + 0.5) / 64.0;
  float row = s.colA.w * 2.0;
  vec4 cc = textureLod(uCurves, vec2(u, (row + 0.5) / uCurveRows), 0.0);
  float sc = textureLod(uCurves, vec2(u, (row + 1.5) / uCurveRows), 0.0).r;
  float size = uintBitsToFloat(P.info.z) * sc;
  vec2 rr = unpackHalf2x16(P.info.w);
  vec3 wp = (s.toWorld * vec4(P.posAge.xyz, 1.0)).xyz - uCamOffset;
  vec3 vel = mat3(s.toWorld) * P.velLife.xyz;
  int facing = int(s.collide.w);
  vec3 ax, ay;
  float cr = cos(rr.x), sr = sin(rr.x);
  if (facing == 1 && dot(vel, vel) > 1e-6) {   // stretched along its motion as the camera sees it
    vec3 vd = normalize(wp);
    vec3 a = vel - vd * dot(vel, vd);
    float al = length(a);
    if (al < 1e-5) a = uCamUp, al = 1.0;
    a /= al;
    ax = normalize(cross(vd, a)) * size;
    ay = a * (size + length(vel) * s.collide.z);
  } else if (facing == 2) {                    // lying across "up" (ripples, ground rings)
    vec3 up = normalize(wp - uPlanetCenter);
    vec3 tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
    vec3 ty = cross(up, tx);
    ax = (tx * cr + ty * sr) * size;
    ay = (-tx * sr + ty * cr) * size;
    wp += up * 0.02;
  } else {                                      // facing the camera, turned by its rotation
    ax = (uCamRight * cr + uCamUp * sr) * size;
    ay = (-uCamRight * sr + uCamUp * cr) * size;
  }
  vec3 pos = wp + ax * c.x + ay * c.y;
  gl_Position = uViewProj * vec4(pos, 1.0);
#ifdef VELOCITY
  vec3 prevWp = (s.toWorld * vec4(P.posAge.xyz - P.velLife.xyz * min(uDt, P.posAge.w), 1.0)).xyz - uCamOffset;
  vec3 prevPos = prevWp + ax * c.x + ay * c.y;
  vCurClip = uViewProjNoJitter * vec4(pos, 1.0);
  vPrevClip = uPrevViewProj * vec4((uFrameReproj * vec4(prevPos, 1.0)).xyz, 1.0);
#endif
  vViewZ = gl_Position.w;
  vDist = length(pos);
  vRel = pos;
  // flipbook: fps > 0 plays at that speed, 0 once over its life, < 0 one random frame
  float cols = max(s.flip.x, 1.0), rows = max(s.flip.y, 1.0), frames = cols * rows;
  uint seed = P.info.y;
  float fr = s.flip.z > 0.0 ? floor(mod(P.posAge.w * s.flip.z + rnd(seed) * frames, frames))
           : s.flip.z < 0.0 ? floor(rnd(seed) * frames) : min(floor(t * frames), frames - 1.0);
  vec2 cell = vec2(mod(fr, cols), rows - 1.0 - floor(fr / cols));
  vec2 uv = (c * 0.5 + 0.5 + cell) / vec2(cols, rows);
  vUV = vec3(uv, s.colB.w);
  uint cs = P.info.y * 1664525u + 1013904223u;
  vec3 base = mix(s.colA.rgb, s.colB.rgb, rnd(cs));
  vec3 col = base * cc.rgb * s.rot.w;
  if (s.rot.z > 0.5) col *= plight[pi].rgb;
  vColor = vec4(col, cc.a);
  vSoft = s.collide.y;
  vAlphaBlend = s.rot.y;
}
#endif

#ifdef FRAGMENT
in vec4 vColor;
in vec3 vUV;
in float vViewZ;
in float vDist;
in vec3 vRel;
flat in float vSoft;
flat in float vAlphaBlend;
layout(location = 0) out vec4 outColor;
#ifdef VELOCITY
in vec4 vCurClip, vPrevClip;
void main() {
  float a = vColor.a * texture(uTex, vUV).a;
  if (vSoft > 0.0) {
    float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
    float sceneZ = d > 0.0 ? uNear / d : 1e30;
    a *= clamp((sceneZ - vViewZ) / vSoft, 0.0, 1.0);
  }
  if (a < 0.35 || vViewZ < 0.2) discard;   // (where it covers the pixel well: its motion, else the scene's behind it)
  outColor = vec4(motionUv(vCurClip, vPrevClip), 0.0, 0.0);
}
#else
void main() {
  vec4 tex = texture(uTex, vUV);
  float a = vColor.a * tex.a;
  if (vSoft > 0.0) {
    float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
    float sceneZ = d > 0.0 ? uNear / d : 1e30;
    a *= clamp((sceneZ - vViewZ) / vSoft, 0.0, 1.0);
  }
  a *= smoothstep(0.05, 0.35, vViewZ);   // no big blob right in the lens
  if (a < 0.002) discard;
  vec3 rgb = vColor.rgb * tex.rgb * a;
  vec2 suv = gl_FragCoord.xy * uInvScreen;
  if (uApOn != 0) {   // seen through the air: dimmed, and (blended ones) covered by the haze's own light
    vec4 ap = aerialPerspective(suv, vDist);
    rgb = rgb * (1.0 - ap.a) + (vAlphaBlend > 0.5 ? ap.rgb * a : vec3(0.0));
  }
  // water between the eye and the particle: the camera under the sea or in a pool (underwater fog), or a particle
  // under the sea's surface seen from above (the far sea is drawn by post.glsl: not in the depth buffer)
  if (uWaterOn != 0) {
    vec3 rd = vec3(0.0);
    float path = 0.0;
    vec3 absorb = wAbsorb.rgb, wcol = wColor.rgb;
    if (wBoxC.w > 0.5) {   // in a WaterVolume
      path = vDist;
      absorb = waterAbsorbOf(wBoxColor.rgb, wBoxColor.w);
      wcol = wBoxColor.rgb;
    } else if (wSea.x > 0.5 && wWind.w > 0.0) path = vDist;   // under the sea's waves
    else if (wSea.x > 0.5) {   // above it: the part of the ray past the still surface
      float tSea = 1e30;
      if (wSea.x < 1.5) {
        float dn = dot(normalize(vRel), wRot1.xyz);
        if (dn < -1e-5) tSea = wNear.w / -dn;
      } else {
        vec3 rdir = normalize(vRel), oc = -wCenter.xyz;
        float b = dot(oc, rdir), c = dot(oc, oc) - wSea.y * wSea.y, h = b * b - c;
        if (h > 0.0 && -b - sqrt(h) > 0.0) tSea = -b - sqrt(h);
      }
      path = max(vDist - tSea, 0.0);
    }
    if (path > 0.0) {
      vec3 T = exp(-absorb * path);
      vec3 depths = wcol * skyIrradiance(normalize(vRel - uPlanetCenter)) * 0.12;
      rgb = rgb * T + (vAlphaBlend > 0.5 ? depths * (1.0 - T) * a : vec3(0.0));
      float tm = dot(T, vec3(0.3333));
      a *= mix(tm, 1.0, 0.25);
    }
  }
  // the weather's haze (rain, snow, dust) and the cloud layer in front: as clouds_comp.glsl does to the scene
  float near = vDist;
  if (uCloudsOn != 0) {
    vec4 c = texture(uCloud, suv);
    vec2 cd = texture(uCloudD, suv).rg;
    if (c.a < 0.999 && cd.x > 0.0 && vDist > cd.x) {
      rgb *= c.a;
      a *= c.a;
      near = min(near, cd.y);
    }
  }
  if (uHaze.a > 0.0) {
    float h = 1.0 - exp(-min(near, uHazeSky) * uHaze.a);
    rgb = rgb * (1.0 - h) + (vAlphaBlend > 0.5 ? uHaze.rgb * h * a : vec3(0.0));
  }
  if (a < 0.002) discard;
  outColor = vec4(rgb, vAlphaBlend > 0.5 ? a : 0.0);
}
#endif
#endif
