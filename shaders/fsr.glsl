// fsr.glsl: AMD FidelityFX Super Resolution 1 (engine/render_taa.cpp), on the tonemapped (perceptual) image:
//   EASU  edge-adaptive spatial upsampling from the render resolution to the view's (render scale / dynamic resolution)
//   RCAS  robust contrast-adaptive sharpening (after TAA, and after EASU)
// Ported from AMD FidelityFX FSR1 ffx_fsr1.h (FsrEasuCon, FsrEasuF, FsrEasuTapF, FsrEasuSetF, FsrRcasF), as shipped
// in Filament filament/src/materials/fsr/ (MIT, Copyright (c) 2021 Advanced Micro Devices, Inc.). Changes: plain GLSL
// 4.5 floats (no ffx_a.h portability layer), exact reciprocals instead of the bit-trick approximations, fragment
// shaders over a full-screen triangle.
#ifdef VERTEX
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
layout(binding = 0) uniform sampler2D uSrc;
layout(location = 0) out vec4 outColor;

#ifdef EASU
uniform vec4 uCon0, uCon1, uCon2, uCon3;   // FsrEasuCon

void easuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c) {
  vec2 v = vec2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x);
  v *= len;
  float d2 = min(v.x * v.x + v.y * v.y, clp);
  // lanczos2 approximation: (25/16 (2/5 x^2 - 1)^2 - (25/16 - 1)) (lob x^2 - 1)^2
  float wB = 2.0 / 5.0 * d2 - 1.0, wA = lob * d2 - 1.0;
  wB *= wB;
  wA *= wA;
  wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);
  float w = wB * wA;
  aC += c * w;
  aW += w;
}
void easuSet(inout vec2 dir, inout float len, vec2 pp, int corner, float lA, float lB, float lC, float lD, float lE) {
  float w = corner == 0 ? (1.0 - pp.x) * (1.0 - pp.y) : corner == 1 ? pp.x * (1.0 - pp.y) : corner == 2 ? (1.0 - pp.x) * pp.y : pp.x * pp.y;
  float dc = lD - lC, cb = lC - lB;
  float lenX = max(abs(dc), abs(cb));
  lenX = lenX > 0.0 ? 1.0 / lenX : 0.0;
  float dirX = lD - lB;
  dir.x += dirX * w;
  lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
  len += lenX * lenX * w;
  float ec = lE - lC, ca = lC - lA;
  float lenY = max(abs(ec), abs(ca));
  lenY = lenY > 0.0 ? 1.0 / lenY : 0.0;
  float dirY = lE - lA;
  dir.y += dirY * w;
  lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
  len += lenY * lenY * w;
}

void main() {
  vec2 ip = floor(gl_FragCoord.xy);
  vec2 pp = ip * uCon0.xy + uCon0.zw;
  vec2 fp = floor(pp);
  pp -= fp;
  vec2 p0 = fp * uCon1.xy + uCon1.zw;
  vec2 p1 = p0 + uCon2.xy, p2 = p0 + uCon2.zw, p3 = p0 + uCon3.xy;
  vec4 bczzR = textureGather(uSrc, p0, 0), bczzG = textureGather(uSrc, p0, 1), bczzB = textureGather(uSrc, p0, 2);
  vec4 ijfeR = textureGather(uSrc, p1, 0), ijfeG = textureGather(uSrc, p1, 1), ijfeB = textureGather(uSrc, p1, 2);
  vec4 klhgR = textureGather(uSrc, p2, 0), klhgG = textureGather(uSrc, p2, 1), klhgB = textureGather(uSrc, p2, 2);
  vec4 zzonR = textureGather(uSrc, p3, 0), zzonG = textureGather(uSrc, p3, 1), zzonB = textureGather(uSrc, p3, 2);
  vec4 bczzL = bczzB * 0.5 + (bczzR * 0.5 + bczzG);
  vec4 ijfeL = ijfeB * 0.5 + (ijfeR * 0.5 + ijfeG);
  vec4 klhgL = klhgB * 0.5 + (klhgR * 0.5 + klhgG);
  vec4 zzonL = zzonB * 0.5 + (zzonR * 0.5 + zzonG);
  float bL = bczzL.x, cL = bczzL.y, iL = ijfeL.x, jL = ijfeL.y, fL = ijfeL.z, eL = ijfeL.w;
  float kL = klhgL.x, lL = klhgL.y, hL = klhgL.z, gL = klhgL.w, oL = zzonL.z, nL = zzonL.w;
  vec2 dir = vec2(0.0);
  float len = 0.0;
  easuSet(dir, len, pp, 0, bL, eL, fL, gL, jL);
  easuSet(dir, len, pp, 1, cL, fL, gL, hL, kL);
  easuSet(dir, len, pp, 2, fL, iL, jL, kL, nL);
  easuSet(dir, len, pp, 3, gL, jL, kL, lL, oL);
  vec2 dir2 = dir * dir;
  float dirR = dir2.x + dir2.y;
  bool zro = dirR < 1.0 / 32768.0;
  dirR = zro ? 1.0 : inversesqrt(dirR);
  dir.x = zro ? 1.0 : dir.x;
  dir *= dirR;
  len = len * 0.5;
  len *= len;
  float stretch = (dir.x * dir.x + dir.y * dir.y) / max(max(abs(dir.x), abs(dir.y)), 1e-6);
  vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
  float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
  float clp = 1.0 / lob;
  vec3 f0 = vec3(ijfeR.z, ijfeG.z, ijfeB.z), g0 = vec3(klhgR.w, klhgG.w, klhgB.w), j0 = vec3(ijfeR.y, ijfeG.y, ijfeB.y), k0 = vec3(klhgR.x, klhgG.x, klhgB.x);
  vec3 min4 = min(min(f0, g0), min(j0, k0)), max4 = max(max(f0, g0), max(j0, k0));
  vec3 aC = vec3(0.0);
  float aW = 0.0;
  easuTap(aC, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, vec3(bczzR.x, bczzG.x, bczzB.x));   // b
  easuTap(aC, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, vec3(bczzR.y, bczzG.y, bczzB.y));   // c
  easuTap(aC, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, vec3(ijfeR.x, ijfeG.x, ijfeB.x));   // i
  easuTap(aC, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j0);                                  // j
  easuTap(aC, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f0);                                  // f
  easuTap(aC, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, vec3(ijfeR.w, ijfeG.w, ijfeB.w));   // e
  easuTap(aC, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k0);                                  // k
  easuTap(aC, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, vec3(klhgR.y, klhgG.y, klhgB.y));    // l
  easuTap(aC, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, vec3(klhgR.z, klhgG.z, klhgB.z));    // h
  easuTap(aC, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g0);                                  // g
  easuTap(aC, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, vec3(zzonR.z, zzonG.z, zzonB.z));    // o
  easuTap(aC, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, vec3(zzonR.w, zzonG.w, zzonB.w));    // n
  outColor = vec4(min(max4, max(min4, aC / aW)), 1.0);
}
#endif

#ifdef RCAS
uniform float uSharp;   // exp2(-stops): 1 the most
const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;
vec3 rcasLoad(ivec2 p) { return texelFetch(uSrc, clamp(p, ivec2(0), textureSize(uSrc, 0) - 1), 0).rgb; }
void main() {
  ivec2 sp = ivec2(gl_FragCoord.xy);
  vec3 b = rcasLoad(sp + ivec2(0, -1)), d = rcasLoad(sp + ivec2(-1, 0)), e = rcasLoad(sp);
  vec3 f = rcasLoad(sp + ivec2(1, 0)), h = rcasLoad(sp + ivec2(0, 1));
  float bL = b.b * 0.5 + (b.r * 0.5 + b.g), dL = d.b * 0.5 + (d.r * 0.5 + d.g), eL = e.b * 0.5 + (e.r * 0.5 + e.g);
  float fL = f.b * 0.5 + (f.r * 0.5 + f.g), hL = h.b * 0.5 + (h.r * 0.5 + h.g);
  // noise detection (denoise: grain is not sharpened)
  float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
  float rng = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
  nz = clamp(abs(nz) / max(rng, 1e-5), 0.0, 1.0);
  nz = -0.5 * nz + 1.0;
  vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));
  vec2 peakC = vec2(1.0, -4.0);
  vec3 hitMin = mn4 / max(4.0 * mx4, vec3(1e-5));
  vec3 hitMax = (peakC.x - mx4) / min(4.0 * mn4 + peakC.y, vec3(-1e-5));
  vec3 lobeRGB = max(-hitMin, hitMax);
  float lobe = max(-RCAS_LIMIT, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * uSharp;
  lobe *= nz;
  float rcpL = 1.0 / (4.0 * lobe + 1.0);
  outColor = vec4((lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL, 1.0);
}
#endif
#endif
