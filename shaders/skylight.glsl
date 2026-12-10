// skylight.glsl: light from the sky for every lit surface (engine/render_sky.cpp). The sky round the camera (the
// atmosphere, the sun-lit ground below the horizon, stars, other planets) is captured into a small cubemap when the sun
// or the camera moves; it is prefiltered for GGX reflections (one roughness per mip) and projected onto 9 spherical
// harmonics for diffuse light. With the sky light off, the engine writes the old hemisphere ambient into the same SH,
// so shaders have one path.
// Units: the cubemap holds radiance as drawn on screen, so a white card under an overcast sky matches the sky, and a
// mirror shows the sky as it is; sky light is scaled by the Ambient setting (uSkyParams.y).
// Bindings: uniform block 2 (SkyLight), texture unit 12 (uSkySpec).
// The roughness -> mip mapping (lod = levels * r * (2 - r)) and specularHorizon() follow Filament
// shaders/src/surface_light_indirect.fs (Apache-2.0, Copyright (C) 2016 The Android Open Source Project; modified:
// rewritten for Kosmos's sky light); specularAO() is Lagarde & de Rousiers' approximation (Moving Frostbite to PBR).
#ifndef KOSMOS_SKYLIGHT
#define KOSMOS_SKYLIGHT

layout(std140, binding = 2) uniform SkyLight {
  vec4 uSH[9];          // irradiance / PI (multiplies albedo), real SH9: 00, 1-1, 10, 11, 2-2, 2-1, 20, 21, 22
  vec4 uSkyParams;      // x specular mip count - 1, y sky light scale, z 1 = specular cubemap valid, w night floor
  vec4 uSkyFloor;       // rgb night floor (starlight), w 1 = screen-space AO is applied afterwards (render_ao.cpp)
};
layout(binding = 12) uniform samplerCube uSkySpec;

vec3 shEval(vec3 n) {
  vec3 r = uSH[0].rgb * 0.282095;
  r += (uSH[1].rgb * n.y + uSH[2].rgb * n.z + uSH[3].rgb * n.x) * 0.488603;
  r += (uSH[4].rgb * (n.x * n.y) + uSH[5].rgb * (n.y * n.z) + uSH[7].rgb * (n.x * n.z)) * 1.092548;
  r += uSH[6].rgb * (0.315392 * (3.0 * n.z * n.z - 1.0));
  r += uSH[8].rgb * (0.546274 * (n.x * n.x - n.y * n.y));
  return max(r, vec3(0.0));
}
// diffuse sky light reaching a surface facing n (multiply by albedo)
vec3 skyIrradiance(vec3 n) { return shEval(n) * uSkyParams.y + uSkyFloor.rgb; }
// the sky's average light (round particles, fog)
vec3 skyAverage() { return uSH[0].rgb * 0.282095 * uSkyParams.y + uSkyFloor.rgb; }
// the sky reflected toward r by a surface of perceptual roughness rough (Filament's lod mapping: r * (2 - r))
vec3 skySpecular(vec3 r, float rough) {
  if (uSkyParams.z < 0.5) return shEval(r) * uSkyParams.y + uSkyFloor.rgb;
  float lod = uSkyParams.x * rough * (2.0 - rough);
  return textureLod(uSkySpec, r, lod).rgb * uSkyParams.y + uSkyFloor.rgb;
}
// global illumination (engine/render_gi.cpp): probes traced through the voxelised world
#include "gi.glsl"
vec3 gGiIrr = vec3(0.0);   // (debug view 10: the indirect light alone)
// the light reaching a surface from everything round it (multiplies albedo): bounced light from the GI probes where
// they reach (the sky included, so caves are dark), else the sky light
vec3 skyIrradianceAt(vec3 posRel, vec3 n) {
  vec3 e;
  if (giIrradiance(posRel, n, e)) e += uSkyFloor.rgb * gGiVis;
  else e = skyIrradiance(n);
  gGiIrr = e;
  return e;
}

// reflection probes (engine/render_probes.cpp): boxes with their own prefiltered cubemaps, smallest first; a pixel in a
// box takes its reflections from it (box-projected: the ray traced to the box's wall, then looked up from the capture
// point), fading out over the probe's blend distance inside its walls; what is left comes from the sky light
struct ReflProbe {
  vec4 center;    // camera-relative box centre, w blend (m)
  vec4 halfExt;   // xyz half size, w slot
  vec4 ax, ay, az;   // box axes; ax.w 1 = box projection
  vec4 origin;    // camera-relative capture point, w intensity
};
layout(std140, binding = 10) uniform ReflProbes { vec4 uProbeHead; ReflProbe reflProbes[16]; };   // x count, y mips - 1
layout(binding = 17) uniform samplerCubeArray uProbeCubes;
vec3 skySpecularAt(vec3 posRel, vec3 r, float rough) {
  vec3 sky = skySpecular(r, rough) * gGiVis;   // (the GI's sky share where the pixel is: no bright sky in a cave)
  int n = int(uProbeHead.x);
  if (n == 0) return sky;
  float lod = uProbeHead.y * rough * (2.0 - rough);
  vec3 acc = vec3(0.0);
  float wsum = 0.0;
  for (int i = 0; i < n && wsum < 0.999; i++) {
    ReflProbe p = reflProbes[i];
    mat3 B = mat3(p.ax.xyz, p.ay.xyz, p.az.xyz);
    vec3 l = (posRel - p.center.xyz) * B;   // (the box's frame: transpose(B) * v)
    vec3 d = p.halfExt.xyz - abs(l);
    float m = min(min(d.x, d.y), d.z);
    if (m <= 0.0) continue;
    float w = clamp(m / p.center.w, 0.0, 1.0);
    vec3 dir = r;
    if (p.ax.w > 0.5) {
      vec3 rl = r * B;
      rl = mix(rl, vec3(1e-6), lessThan(abs(rl), vec3(1e-6)));
      vec3 tf = max((p.halfExt.xyz - l) / rl, (-p.halfExt.xyz - l) / rl);
      float t = min(min(tf.x, tf.y), tf.z);
      dir = posRel + r * t - p.origin.xyz;
    }
    vec3 c = textureLod(uProbeCubes, vec4(dir, p.halfExt.w), lod).rgb * p.origin.w;
    float ww = w * (1.0 - wsum);
    acc += c * ww;
    wsum += ww;
  }
  return acc + sky * (1.0 - wsum);
}
// reflections that would come from under the surface are hidden by it (Filament's horizon occlusion)
float specularHorizon(vec3 r, vec3 ng) {
  float h = min(1.0 + dot(r, ng), 1.0);
  return h * h;
}
// Lagarde's specular occlusion from ambient occlusion
float specularAO(float NoV, float ao, float rough) {
  return clamp(pow(NoV + ao, exp2(-16.0 * rough - 1.0)) - 1.0 + ao, 0.0, 1.0);
}
#endif
