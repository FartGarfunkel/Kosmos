// pbr.glsl: glTF models, instanced. Metallic-roughness PBR (Cook-Torrance GGX) with normal, occlusion and emissive
// maps; the sun (with cascaded shadows) + clustered point/spot lights + a sky ambient that matches the terrain's.
// Skinned meshes blend up to 4 joint matrices per vertex (joint palette in an SSBO, one slice per instance).
// Variant SHADOW: depth only (alpha-tested materials still cut their holes).
#include "common.glsl"
#include "lighting.glsl"
#include "lod_fade.glsl"
#ifdef VOXELIZE
#include "gi_voxelize.glsl"   // (variant VOXELIZE: into the GI voxels instead of the screen, render_gi.cpp)
#endif
#include "retro.glsl"   // (polishA) retro looks: vertex snapping, flat / toon shading (render_retro.cpp)

struct Instance {
  mat4 model;     // camera-relative
  vec4 tint;
  uvec4 info;     // x joint base (0xffffffff: not skinned), y flags (1 selected, 2 metal/rough override, 4 extra emission),
                  // z metallic + roughness (half2x16), w emission (rgb / max, alpha: log2(max) as (a * 16 - 8))
  uvec4 info2;    // x LOD cross-fade (render_pbr.cpp): presence | the finer level's << 8 (0: not fading)
};
layout(std430, binding = 4) readonly buffer InstanceBuf { Instance inst[]; };
layout(std430, binding = 5) readonly buffer JointBuf { mat4 joints[]; };
// last frame's model matrices (relative to last frame's camera) and joint palettes, parallel to the two above:
// motion vectors for TAA (render_pbr.cpp / render_taa.cpp)
layout(std430, binding = 24) readonly buffer PrevInstanceBuf { mat4 prevModel[]; };
layout(std430, binding = 25) readonly buffer PrevJointBuf { mat4 prevJoints[]; };

// (polishA) blend shapes: a model's morph target deltas (per primitive: base + (target * vertices + vertex) * 3 +
// 0 position, 1 normal, 2 tangent) and this frame's weights (instance info.y bit 8, weights from info.y >> 8)
layout(std430, binding = 30) readonly buffer MorphDeltaBuf { vec4 morphDelta[]; };
layout(std430, binding = 31) readonly buffer MorphWeightBuf { float morphWeight[]; };
uniform vec4 uUvXf;         // (polishA) KHR_texture_transform: offset xy, scale - 1 in zw (all zero: none)
uniform float uUvRot;       // radians
uniform ivec4 uMorph;       // targets (0: none), delta base, vertices, the primitive's base vertex
uniform int uMorphOffset;   // the mesh's first weight in the model's list

uniform mat4 uViewProj;
uniform int uInstanceBase;
uniform vec4 uBaseColor;
uniform vec4 uMaterial;     // metallic, roughness, occlusion strength, normal scale
uniform vec4 uEmissive;     // rgb, a = alpha cutoff
uniform ivec4 uTexFlags;    // has base, metal-rough, normal, occlusion texture
uniform ivec4 uFlags;       // x has emissive texture, y alpha mode (0 opaque, 1 mask, 2 blend), z unlit, w double sided
uniform int uAlphaMode;     // SHADOW variant
uniform vec3 uPlanetCenter; // camera-relative ("up" and day/night)
uniform vec3 uSkyColor;
uniform float uAmbient;

layout(binding = 0) uniform sampler2D tBase;
layout(binding = 1) uniform sampler2D tMetalRough;
layout(binding = 2) uniform sampler2D tNormal;
layout(binding = 3) uniform sampler2D tOcclusion;
layout(binding = 4) uniform sampler2D tEmissive;

#ifdef VERTEX
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aNormal;
layout(location = 2) in vec4 aTangent;
layout(location = 3) in vec2 aUV;
layout(location = 4) in uvec4 aJoints;
layout(location = 5) in vec4 aWeights;
layout(location = 6) in vec4 aColor;   // (polishA) vertex colour
out VS {
  vec3 worldRel;
  vec3 normal;
  vec4 tangent;
#ifdef RETRO
  noperspective vec2 uv;   // (polishA) affine texture mapping (render_retro.cpp)
#else
  vec2 uv;
#endif
  vec4 color;
  flat vec4 tint;
  flat uint flags;
  flat uvec2 mat;
  vec4 curClip, prevClip;   // un-jittered, for motion vectors
#ifdef CUSTOM_SURFACE
  vec3 localPos;            // the model's own space (a material's surface function)
#endif
} vo;
void main() {
  Instance I = inst[uInstanceBase + gl_InstanceID];
  vec4 p = vec4(aPos, 1.0), pp = p;
  vec3 n = aNormal.xyz, t = aTangent.xyz;
  if (uMorph.x > 0 && (I.info.y & 8u) != 0u) {   // (polishA) blend shapes, before skinning (glTF)
    int v = gl_VertexID - uMorph.w;
    uint wb = (I.info.y >> 8) + uint(uMorphOffset);
    for (int k = 0; k < uMorph.x; k++) {
      float wk = morphWeight[wb + uint(k)];
      if (wk == 0.0) continue;
      int i = uMorph.y + (k * uMorph.z + v) * 3;
      p.xyz += wk * morphDelta[i].xyz;
      n += wk * morphDelta[i + 1].xyz;
      t += wk * morphDelta[i + 2].xyz;
    }
    pp = p;
  }
  if (I.info.x != 0xffffffffu) {
    uint b = I.info.x;
    mat4 S = aWeights.x * joints[b + aJoints.x] + aWeights.y * joints[b + aJoints.y] + aWeights.z * joints[b + aJoints.z] +
             aWeights.w * joints[b + aJoints.w];
    p = S * p;
    n = mat3(S) * n;
    t = mat3(S) * t;
#ifndef SHADOW
    if (uJitter.z > 0.5) {
      mat4 Sp = aWeights.x * prevJoints[b + aJoints.x] + aWeights.y * prevJoints[b + aJoints.y] +
                aWeights.z * prevJoints[b + aJoints.z] + aWeights.w * prevJoints[b + aJoints.w];
      pp = Sp * pp;
    }
#endif
  }
  vec4 w = I.model * p;
  // normal matrix of rotation * scale: divide each column by its squared length (no inverse per vertex)
  mat3 nm = mat3(I.model);
  nm[0] /= max(dot(nm[0], nm[0]), 1e-12);
  nm[1] /= max(dot(nm[1], nm[1]), 1e-12);
  nm[2] /= max(dot(nm[2], nm[2]), 1e-12);
  vo.worldRel = w.xyz;
  vo.normal = nm * n;
  vo.tangent = vec4(mat3(I.model) * t, aTangent.w < 0.0 ? -1.0 : 1.0);
  vec2 uvs = aUV * (uUvXf.zw + 1.0);
  float cr = cos(uUvRot), sr = sin(uUvRot);
  vo.uv = vec2(cr * uvs.x + sr * uvs.y, -sr * uvs.x + cr * uvs.y) + uUvXf.xy;   // (KHR_texture_transform's rotation sense)
  vo.color = aColor;
  vo.tint = I.tint;
  vo.flags = (I.info.y & 0xffu) | (I.info2.x << 8);   // (the fragment's flags: low bits + the LOD fade; morph bits stay here)
  vo.mat = I.info.zw;
#ifdef CUSTOM_SURFACE
  vo.localPos = p.xyz;
#endif
  gl_Position = uViewProj * w;
#ifndef SHADOW
  gl_Position = retroSnap(gl_Position);   // (polishA) retro looks
#endif
#ifndef SHADOW
  vo.curClip = uViewProjNoJitter * w;
  vo.prevClip = uJitter.z > 0.5 ? uPrevViewProj * (prevModel[uInstanceBase + gl_InstanceID] * pp) : vo.curClip;
#endif
}
#endif

#ifdef FRAGMENT
in VS {
  vec3 worldRel;
  vec3 normal;
  vec4 tangent;
#ifdef RETRO
  noperspective vec2 uv;   // (polishA) affine texture mapping (render_retro.cpp)
#else
  vec2 uv;
#endif
  vec4 color;
  flat vec4 tint;
  flat uint flags;
  flat uvec2 mat;
  vec4 curClip, prevClip;
#ifdef CUSTOM_SURFACE
  vec3 localPos;
#endif
} fi;

#ifdef SHADOW
void main() {
  if (uAlphaMode == 1 && uBaseColor.a * texture(tBase, fi.uv).a < uEmissive.a) discard;
}
#else
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outVelocity;   // lighting.glsl (render_taa.cpp)
layout(location = 2) out vec4 outIndirect;   // lighting.glsl (render_ao.cpp)

#ifdef CUSTOM_SURFACE
// A material's surface function (render_material.cpp, docs/manual/materials.md): the material's .surface.glsl file is
// included here and its `void surface(inout Surface s, SurfaceIn i)` runs after the model's own material (textures,
// factors, overrides) has filled `s`, before lighting. Its `uniform`s are the material's parameters (Inspector).
uniform float uTime;       // seconds (wraps every 24 h)
uniform vec3 uCamPos;      // the camera's world position (float: coarse far from the origin)
uniform float uAlphaClip;  // the material's alphaClip: fragments with alpha below it are cut
struct Surface {
  vec3 albedo;      // base colour (linear)
  float alpha;      // opacity (blended materials; cut below the material's alphaClip)
  vec3 normal;      // shading normal, world orientation, unit length
  float roughness;  // 0 mirror .. 1 matte
  float metallic;   // 0 dielectric .. 1 metal
  vec3 emission;    // light it gives off (linear HDR, added after lighting)
  float ao;         // ambient occlusion 0..1
  bool unlit;       // true: the colour is albedo as it is, no lighting
};
struct SurfaceIn {
  vec2 uv;          // the mesh's first UV set
  vec3 worldPos;    // world position
  vec3 localPos;    // position in the model's own space (skinned: after skinning)
  vec3 cameraRel;   // world position minus the camera's (precise at any distance)
  vec3 normal;      // geometric normal (world orientation, faces the camera on double-sided meshes)
  vec3 view;        // unit vector from the surface toward the camera
  vec4 tint;        // the MeshRenderer's tint
  vec2 fragCoord;   // pixel position on the screen
  float time;       // = uTime
};
#include "@surface"
#endif

void main() {
  // LOD cross-fade (render_pbr.cpp): flags bits 8-15 presence, 16-23 the finer level's (0 and 0: not fading)
  uint fa = (fi.flags >> 8) & 255u, fb = (fi.flags >> 16) & 255u;
#ifndef VOXELIZE
  if ((fa | fb) != 0u && lodFadeDiscard(gl_FragCoord.xy, float(fa) / 255.0, float(fb) / 255.0)) discard;
#endif
  vec4 base = uBaseColor * fi.tint * fi.color;
  if (uTexFlags.x != 0) base *= texture(tBase, fi.uv);
  if (uFlags.y == 1 && base.a < uEmissive.a) discard;
  float metal = uMaterial.x, rough = uMaterial.y;
  if ((fi.flags & 2u) != 0u) {   // the instance overrides the material's factors
    vec2 mr = unpackHalf2x16(fi.mat.x);
    metal = mr.x;
    rough = mr.y;
  }
  if (uTexFlags.y != 0) {
    vec4 mr = texture(tMetalRough, fi.uv);   // glTF: roughness in G, metallic in B
    rough *= mr.g;
    metal *= mr.b;
  }
  rough = clamp(rough, 0.03, 1.0);
  metal = clamp(metal, 0.0, 1.0);
  float ao = 1.0;
  if (uTexFlags.w != 0) ao = mix(1.0, texture(tOcclusion, fi.uv).r, uMaterial.z);
  vec3 emissive = uEmissive.rgb;
  if (uFlags.x != 0) emissive *= texture(tEmissive, fi.uv).rgb;
  if ((fi.flags & 4u) != 0u) {
    vec4 e = unpackUnorm4x8(fi.mat.y);
    emissive += e.rgb * exp2(e.a * 16.0 - 8.0);
  }

  vec3 Ng = normalize(fi.normal);
  if (!gl_FrontFacing) Ng = -Ng;   // double-sided materials light their back face as a front face
#ifdef VOXELIZE
  giVoxelWrite(fi.worldRel, base.rgb * (1.0 - metal * 0.7), emissive, gl_FrontFacing ? Ng : -Ng);   // (metals: little diffuse bounce; the surface's own normal)
  return;
#endif
  vec3 N = Ng;
  if (uTexFlags.z != 0) {
    vec3 T = fi.tangent.xyz - Ng * dot(Ng, fi.tangent.xyz);
    if (dot(T, T) > 1e-10) {
      T = normalize(T);
      vec3 B = cross(Ng, T) * fi.tangent.w;
      vec2 txy = texture(tNormal, fi.uv).xy * 2.0 - 1.0;   // (z rebuilt: normal maps may be two-channel BC5)
      vec3 tn = vec3(txy, sqrt(max(1.0 - dot(txy, txy), 0.0)));
      tn.xy *= uMaterial.w;
      N = normalize(mat3(T, B, Ng) * tn);
    }
  }
  retroNormal(N, Ng, fi.worldRel);   // (polishA) flat shading
  bool unlit = uFlags.z != 0;
#ifdef CUSTOM_SURFACE
  {
    Surface s = Surface(base.rgb, base.a, N, rough, metal, emissive, ao, unlit);
    SurfaceIn si = SurfaceIn(fi.uv, fi.worldRel + uCamPos, fi.localPos, fi.worldRel, Ng, normalize(-fi.worldRel), fi.tint, gl_FragCoord.xy, uTime);
    surface(s, si);
    if (s.alpha < uAlphaClip) discard;
    base = vec4(max(s.albedo, vec3(0.0)), clamp(s.alpha, 0.0, 1.0));
    N = dot(s.normal, s.normal) > 1e-12 ? normalize(s.normal) : Ng;
    rough = clamp(s.roughness, 0.03, 1.0);
    metal = clamp(s.metallic, 0.0, 1.0);
    emissive = max(s.emission, vec3(0.0));
    ao = clamp(s.ao, 0.0, 1.0);
    unlit = s.unlit;
  }
#endif
  vec3 albedo = base.rgb;
  vec3 V = normalize(-fi.worldRel);
  vec3 f0 = mix(vec3(0.04), albedo, metal);
  vec3 dif = albedo * (1.0 - metal);
  vec3 up = normalize(fi.worldRel - uPlanetCenter);

  // the sun: fades at dusk and reddens near the horizon, like the terrain; shadowed
  vec3 L = uSunDirF.xyz;
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunRadiance.rgb * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  float NoL = dot(Ng, L);
  int cascade = -1;
  float sh = NoL > 0.0 && day > 0.0 ? sunShadow(fi.worldRel, Ng, NoL, cascade) : (NoL > 0.0 ? 1.0 : 0.0);
  vec3 col = brdf(N, V, L, albedo, f0, rough, metal) * sunCol * sh;
  vec3 sunLight = col;

  // the sky light (skylight.glsl): diffuse from its harmonics, reflections from its prefiltered cubemap
  float NoV = max(dot(N, V), 1e-4);
  vec3 R = reflect(-V, N);
  vec3 ambient = dif * skyIrradianceAt(fi.worldRel, N) * ao;
  ambient += skySpecularAt(fi.worldRel, R, rough) * envBRDF(f0, rough, NoV) * specularAO(NoV, ao, rough) * specularHorizon(R, Ng);
  col += ambient;

  int count;
  col += localLights(gl_FragCoord.xy, fi.worldRel, N, V, albedo, f0, rough, metal, count);
  col += emissive;
  col = retroToon(col, albedo, emissive);   // (polishA) toon shading
  if (unlit) col = albedo;   // unlit

  int dv = uMisc.x;
  if (dv == 1) col = N * 0.5 + 0.5;
  else if (dv == 3) col = vec3(ao);
  else if (dv == 6) col = albedo;
  else if (dv == 7) col = vec3(metal, rough, 0.0);
  else if (dv == 8) col = heatColor(float(clusterLightCount(gl_FragCoord.xy, fi.worldRel)) / 32.0) * (0.3 + 0.7 * max(dot(N, V), 0.0));
  else if (dv == 9) col = cascadeColor(cascade) * (0.25 + 0.75 * sh) * (0.4 + 0.6 * max(NoL, 0.0));
  else if (dv == 10) col = gGiIrr;   // (the indirect light alone: render_gi.cpp)
  else if (dv == 11) col = vec3(gGiVis);   // (its sky share)
  if ((fi.flags & 1u) != 0u) col = mix(col, vec3(1.0, 0.6, 0.1), 0.25);
  outColor = vec4(col, base.a);
  outIndirect = indirectOut(dv == 0 && !unlit ? ambient : vec3(0.0), sunLight, col);
  if (dv >= 10) outIndirect = vec4(0.0);   // (the AO pass leaves the GI debug views alone)
  outVelocity = vec4(motionUv(fi.curClip, fi.prevClip), 0.0, 1.0);
}
#endif
#endif
