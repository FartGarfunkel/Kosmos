// retro.glsl: (polishA) the retro looks' part of the model shader (pbr.glsl includes it; engine/render_retro.cpp sets
// uRetro, and draws models with the RETRO variant of pbr.glsl, whose uv is interpolated without perspective: the
// affine texture warp of the PlayStation, textures swimming across big polygons).
//   uRetro.x  vertex snapping: positions land on a grid of this many lines (0: off)   y  the grid's columns
//   uRetro.z  shading: 0 smooth, 1 flat (one normal per face), 2 toon (light in steps), 3 flat + toon
//   uRetro.w  toon: steps per doubling of light (1: hard bands)
uniform vec4 uRetro;

#ifdef VERTEX
// clip-space position snapped to the low-resolution pixel grid (vertices jitter as they move: the PS1's integer maths).
// (polishB) Snapped without TAA's sub-pixel jitter, which is added back after: snapping the jittered position made
// vertices near a grid line hop every frame with the camera still (edges and thin things flickered)
vec4 retroSnap(vec4 clip) {
  if (uRetro.x <= 0.0 || clip.w <= 0.0) return clip;
  vec2 half_ = vec2(uRetro.y, uRetro.x) * 0.5;
  vec2 j = uJitter.xy;
  vec2 ndc = clip.xy / clip.w - j;
  ndc = (floor(ndc * half_) + 0.5) / half_ + j;
  return vec4(ndc * clip.w, clip.zw);
}
#endif

#ifdef FRAGMENT
// flat shading: the face's own normal from the position's screen derivatives, toward the camera
void retroNormal(inout vec3 N, inout vec3 Ng, vec3 worldRel) {
  if (uRetro.z != 1.0 && uRetro.z != 3.0) return;
  vec3 n = cross(dFdx(worldRel), dFdy(worldRel));
  if (dot(n, n) < 1e-20) return;
  n = normalize(n);
  if (dot(n, -worldRel) < 0.0) n = -n;
  N = n;
  Ng = n;
}
// toon: the light falling on the surface (lit colour / albedo) in steps, its hue kept
vec3 retroToon(vec3 col, vec3 albedo, vec3 emissive) {
  if (uRetro.z < 2.0) return col;
  vec3 lit = max(col - emissive, vec3(0.0));
  const vec3 W = vec3(0.2126, 0.7152, 0.0722);
  float a = max(dot(albedo, W), 1e-3);
  float l = dot(lit, W) / a;   // how much light (1: lit as by white light of 1)
  if (l <= 1e-4) return emissive;
  float k = max(uRetro.w, 0.25);
  float q = exp2(floor(log2(l) * k + 0.5) / k);
  return lit * (q / l) + emissive;
}
#endif
