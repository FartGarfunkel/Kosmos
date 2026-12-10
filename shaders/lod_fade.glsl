// lod_fade.glsl: dithered level-of-detail cross-fades (no popping). Any path can use it (terrain does; scatter and
// models can): give each version of a thing a presence p (0..1, rising as it comes in, falling as it goes) and draw
// the finer version where the pixel's noise is under its p, the coarser where the noise is at or over the finer one's
// p (and under its own). Along any chain of versions whose coarsest has p = 1 that covers every pixel exactly once.
// Two versions swapping (an impostor and its model, grass LODs): the coming one uses lodFadeDiscard(c, p, 0), the
// going one lodFadeDiscard(c, 1, p) with the same p.
// The noise is interleaved gradient noise (Jimenez 2014), the pattern DokuQuest's distant tiles fade with
// (DokuQuest-Smooth src/render/distant.cpp; idea also in Zylann's solar_system_demo lod_fade.gdshaderinc).
#ifndef KOSMOS_LOD_FADE
#define KOSMOS_LOD_FADE

float ignNoise(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

// true: drop this pixel: noise at or over `presence`, or under `finer` (the presence of what is drawn instead).
// presence 1 and finer 0 keep everything.
bool lodFadeDiscard(vec2 fragCoord, float fadeIn, float fadeOut) {
  float n = ignNoise(fragCoord);
  return n >= fadeIn || n < fadeOut;
}

#endif
