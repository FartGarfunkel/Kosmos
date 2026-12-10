// lod_fade.glsl: dithered level-of-detail cross-fades (no popping). Any path can use it (terrain does; scatter and
// models can): a thing appearing is drawn where the pixel's noise is under its fade-in, a thing leaving where the
// noise is at or over its fade-out. Started together with the same value, the two are exact complements, pixel by pixel.
// The noise is interleaved gradient noise (Jimenez 2014), the pattern DokuQuest's distant tiles fade with
// (DokuQuest-Smooth src/render/distant.cpp; idea also in Zylann's solar_system_demo lod_fade.gdshaderinc).
#ifndef KOSMOS_LOD_FADE
#define KOSMOS_LOD_FADE

float ignNoise(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

// true: drop this pixel. fadeIn 1 and fadeOut 0 keep everything.
bool lodFadeDiscard(vec2 fragCoord, float fadeIn, float fadeOut) {
  float n = ignNoise(fragCoord);
  return n >= fadeIn || n < fadeOut;
}

#endif
