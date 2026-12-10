// water_common.glsl: the water material, shared by every water surface (shaders/water_surface.glsl: the near-field sea
// mesh, WaterVolume tops, rivers, heightfields) and by post.glsl (the analytic sea further out, underwater fog), so the
// mesh hands over to the analytic sea with the same normals and the same light. engine/render_water.cpp fills the
// WaterParams block and binds the textures. Include after common.glsl, atmosphere.glsl and skylight.glsl.
//
// Waves: three FFT cascades (water_fft.glsl): displacement (unit 24; previous frame's: unit 28) and normal/foam (unit 25)
// arrays. Flat seas map them on the frame's x/z; planet seas use three planar projections of the planet-frame position
// blended by the normal (the CPU's waterSurfaceAt does the same, water_sim.cpp).
// Light: Fresnel (Schlick, from below the exact dielectric with total internal reflection), the sky light's cubemap
// and screen-space reflections, the sun through the air as a GGX glint, Beer-Lambert absorption with in-scattered
// light, a subsurface glow through crests (after GodotOceanWaves water.gdshader, MIT, Copyright (c) 2024 Ethan Truong:
// the Atlas GDC 2019 lighting), foam from folding waves and shorelines, caustics (DokuQuest's caustic net, the owner's
// own), rain rings.
#ifndef KOSMOS_WATER_COMMON
#define KOSMOS_WATER_COMMON

layout(std140, binding = 8) uniform WaterParams {
  vec4 wTile;          // xyz tile length per cascade (m), w 1 = the FFT maps are valid
  vec4 wOff[3];        // flat seas: xy each cascade's uv at the lattice anchor (fmod of its frame position, doubles)
  vec4 wSea;           // x mode (0 no FFT sea, 1 flat plane, 2 sphere), y sea radius (sphere) / level, z near-field half extent (m, 0 none), w waves fade out by (m)
  vec4 wCenter;        // flat: the lattice anchor on the sea (camera-relative); sphere: the planet's centre. w time (s)
  vec4 wRot0, wRot1, wRot2;   // sphere: the planet's rotation (local -> world columns); flat: x, up, z of the sea's frame
  vec4 wTanO;          // sphere near field: the tangent plane's anchor (camera-relative point on the sea)
  vec4 wTanU, wTanV;   // the near-field lattice axes (world): flat: frame x and z; sphere: the tangent plane's
  vec4 wNear;          // xy the outermost level's centre (lattice m), z its half extent, w the camera's height over still water
  vec4 wColor;         // rgb the sea's colour (light scattered back from the depths), w clarity (x absorption length)
  vec4 wAbsorb;        // rgb absorption per metre, w foam amount
  vec4 wWind;          // xy wind on the lattice (m/s), z rain intensity, w the camera's depth under the waves (m; < 0 above)
  vec4 wCam;           // xy the camera on the lattice (m), z the near plane distance, w flags (1 refraction, 2 SSR, 4 caustics, 8 underwater, 16 rain)
  vec4 wBoxRot0, wBoxRot1, wBoxRot2;   // the WaterVolume holding the camera: rotation columns, w half extents x, y, z
  vec4 wBoxC;          // its centre (camera-relative), w 1 = the camera is in it
  vec4 wBoxColor;      // rgb its colour, w clarity
};
layout(binding = 24) uniform sampler2DArray wDisp;     // per cascade: displacement u, height, displacement v
layout(binding = 25) uniform sampler2DArray wNorm;     // per cascade: height gradient (u, v), Jacobian, foam
layout(binding = 26) uniform sampler2D wSceneColor;    // the opaque scene before water (refraction, reflections)
layout(binding = 27) uniform sampler2D wSceneDepth;    // its depth (reversed-Z: near / view distance)
layout(binding = 28) uniform sampler2DArray wDispPrev; // last frame's displacement (motion vectors)

bool waterFlag(int f) { return (int(wCam.w + 0.5) & f) != 0; }

// ---- wave maps --------------------------------------------------------------------------------------------------------
// planet seas: the projection weights of a planet-local normal (sharp, so most points read one projection)
vec3 waterTriWeights(vec3 n) {
  vec3 w = pow(abs(n), vec3(8.0));
  return w / max(w.x + w.y + w.z, 1e-6);
}
// the weights for blending the projections' waves (zero-mean heights and slopes): scaled so the sum of squares is 1.
// Two unrelated wave patterns averaged 50/50 lose 30% of their height (the blend zones read as calm, smeared bands
// along the planet's diagonals); weighted this way the waves keep their height everywhere (variance-preserving blend).
// water_sim.cpp triWeights does the same for physics.
vec3 waterTriWaveWeights(vec3 w) { return w * inversesqrt(max(dot(w, w), 1e-6)); }
// the lattice coordinates (m) of cascade-space projection k of planet-local point lp: x (y, z), y (z, x), z (x, y)
vec2 waterProj(vec3 lp, int k) { return k == 0 ? lp.yz : k == 1 ? lp.zx : lp.xy; }
mat2x3 waterProjAxes(int k) {   // the planet-local axes those coordinates run along
  return k == 0 ? mat2x3(vec3(0, 1, 0), vec3(0, 0, 1)) : k == 1 ? mat2x3(vec3(0, 0, 1), vec3(1, 0, 0)) : mat2x3(vec3(1, 0, 0), vec3(0, 1, 0));
}

// displacement (u, height, v) of the flat lattice point q (m), cascades from c0, at a mip for cell metres per vertex
vec3 waterDispFlat(sampler2DArray tex, vec2 q, float cell, int c0) {
  vec3 d = vec3(0.0);
  float n = float(textureSize(tex, 0).x);
  for (int c = c0; c < 3; c++) {
    float lod = max(log2(cell * n / wTile[c]), 0.0);
    d += textureLod(tex, vec3(wOff[c].xy + q / wTile[c], float(c)), lod).xyz;
  }
  return d;
}
// planets: the displacement of planet-local sea point lp (local axes: horizontal part + height along n)
vec3 waterDispSphere(sampler2DArray tex, vec3 lp, vec3 n, float cell) {
  vec3 w = waterTriWeights(n), wv = waterTriWaveWeights(w), d = vec3(0.0);
  float tn = float(textureSize(tex, 0).x);
  for (int k = 0; k < 3; k++) {
    if (w[k] < 0.01) continue;
    vec2 q = waterProj(lp, k);
    mat2x3 ax = waterProjAxes(k);
    vec3 s = vec3(0.0);
    for (int c = 0; c < 3; c++) {
      float lod = max(log2(cell * tn / wTile[c]), 0.0);
      s += textureLod(tex, vec3(q / wTile[c], float(c)), lod).xyz;
    }
    vec3 hor = ax[0] * s.x + ax[1] * s.z;
    d += (hor - n * dot(hor, n) + n * s.y) * wv[k];
  }
  return d;
}

// height gradient (u, v) and foam of the flat lattice point q; strength fades the normals with distance
vec3 waterGradFlat(vec2 q, float strength) {
  vec3 g = vec3(0.0);
  for (int c = 0; c < 3; c++) {
    vec4 s = texture(wNorm, vec3(wOff[c].xy + q / wTile[c], float(c)));
    g += vec3(s.xy * strength, s.w * (c == 2 ? 0.3 : 1.0));
  }
  return g;
}
// planets: the wave normal (planet-local) and foam at sea point lp with sphere normal n
vec4 waterNormalSphere(vec3 lp, vec3 n, float strength) {
  vec3 w = waterTriWeights(n), wv = waterTriWaveWeights(w), gt = vec3(0.0);
  float foam = 0.0;
  for (int k = 0; k < 3; k++) {
    if (w[k] < 0.01) continue;
    vec2 q = waterProj(lp, k);
    mat2x3 ax = waterProjAxes(k);
    vec3 g = vec3(0.0);
    for (int c = 0; c < 3; c++) {
      vec4 s = texture(wNorm, vec3(q / wTile[c], float(c)));
      g += vec3(s.xy * strength, s.w * (c == 2 ? 0.3 : 1.0));
    }
    vec3 gl = ax[0] * g.x + ax[1] * g.y;
    gt += (gl - n * dot(gl, n)) * wv[k];
    foam += g.z * w[k];
  }
  return vec4(normalize(n - gt), foam);
}
// planet-local <-> world for the sea's planet
mat3 waterPlanetRot() { return mat3(wRot0.xyz, wRot1.xyz, wRot2.xyz); }

// the still sea's lattice coordinates of a camera-relative point on it (flat: frame x/z from the anchor; sphere: its
// central projection onto the near field's tangent plane). false: beyond the tangent plane's reach.
bool waterLattice(vec3 P, out vec2 q) {
  if (wSea.x < 1.5) {
    vec3 d = P - wCenter.xyz;
    q = vec2(dot(d, wTanU.xyz), dot(d, wTanV.xyz));
    return true;
  }
  vec3 n0 = normalize(wTanO.xyz - wCenter.xyz);
  vec3 r = P - wCenter.xyz;
  float k = dot(r, n0);
  if (k < 1e-3) return false;
  vec3 T = wCenter.xyz + r * (wSea.y / k) - wTanO.xyz;
  q = vec2(dot(T, wTanU.xyz), dot(T, wTanV.xyz));
  return true;
}
// inside the near-field mesh (the analytic sea in post.glsl leaves these points to it)
bool waterInNearField(vec3 P) {
  if (wSea.z <= 0.0) return false;
  vec2 q;
  if (!waterLattice(P, q)) return false;
  vec2 d = abs(q - wNear.xy);
  return max(d.x, d.y) < wSea.z * 0.995;
}

// the wave height (m over still water) under a camera-relative point of the FFT sea, found by stepping back along the
// horizontal displacement (the waterline seen from just under or over the surface)
float waterHeightAt(vec3 P) {
  if (wSea.x < 0.5 || wTile.w < 0.5) return 0.0;
  if (wSea.x < 1.5) {
    vec2 q;
    waterLattice(P, q);
    vec2 q0 = q;
    vec3 d = vec3(0.0);
    for (int it = 0; it < 3; it++) {
      d = waterDispFlat(wDisp, q0, 0.05, 0);
      q0 = q - d.xz;
    }
    return waterDispFlat(wDisp, q0, 0.05, 0).y;
  }
  mat3 R = waterPlanetRot();
  vec3 n = normalize(transpose(R) * (P - wCenter.xyz));
  vec3 lp = n * wSea.y, lp0 = lp;
  for (int it = 0; it < 3; it++) {
    vec3 d = waterDispSphere(wDisp, lp0, n, 0.05);
    lp0 = lp - (d - n * dot(d, n));
  }
  return dot(waterDispSphere(wDisp, lp0, n, 0.05), n);
}

// foam from the maps' soft coverage: broken into lace by fine noise that drifts with the water, sharp-edged like real
// whitecaps (the maps alone give blurry blots)
float waterFoamLace(float cover, vec2 q, float t) {
  if (cover <= 0.01) return 0.0;
  float n = vnoise(vec3(q * 2.3, t * 0.15)) * 0.65 + vnoise(vec3(q * 7.1, t * 0.3 + 3.0)) * 0.35;
  return smoothstep(0.38, 0.7, cover * 1.2 - (1.0 - n) * 0.55) * min(cover * 3.0, 1.0) * 0.85;
}

// Whitecaps (polish B): a breaking crest is a solid white band with a ragged edge where the surface folds (`fresh`:
// how far the big cascades' Jacobian dropped under the fold threshold), and the foam it leaves (`cover`, the maps'
// decaying foam) trails downwind as long streaks with bubbly holes, thinning as it ages. `wind`: the wind's direction
// on these lattice coordinates (unit, or 0 for none).
float waterWhitecap(float cover, float fresh, vec2 q, vec2 wind, float t) {
  if (cover <= 0.01 && fresh <= 0.01) return 0.0;
  vec2 wd = dot(wind, wind) > 1e-4 ? normalize(wind) : vec2(1.0, 0.0);
  vec2 a = vec2(dot(q, wd), dot(q, vec2(-wd.y, wd.x)));   // along the wind, across it
  float streak = vnoise(vec3(a.x * 0.45, a.y * 3.2, t * 0.08));                       // long downwind streaks
  float lace = vnoise(vec3(q * 6.3, t * 0.35 + 3.0)) * 0.6 + vnoise(vec3(q * 15.0, t * 0.5)) * 0.4;   // bubbles
  float trail = smoothstep(0.45, 0.85, cover * 1.35 - (1.0 - streak) * 0.65 - (1.0 - lace) * 0.45) * min(cover * 3.0, 1.0) * 0.7;
  float crest = smoothstep(0.3, 0.75, fresh * 1.4 - (1.0 - lace) * 0.85) * 0.85;
  return max(trail, crest);
}
// how much the big cascades fold at a flat lattice point / a planet projection's point (0 none .. 1 breaking hard)
float waterFoldFlatSphere(vec2 q) {
  float j = min(texture(wNorm, vec3(q / wTile[0], 0.0)).z, texture(wNorm, vec3(q / wTile[1], 1.0)).z);
  return clamp((0.55 - j) * 1.6, 0.0, 1.0);
}
float waterFoldFlat(vec2 q) {
  float j = min(texture(wNorm, vec3(wOff[0].xy + q / wTile[0], 0.0)).z, texture(wNorm, vec3(wOff[1].xy + q / wTile[1], 1.0)).z);
  return clamp((0.55 - j) * 1.6, 0.0, 1.0);
}
// planets: the whitecap at sea point lp (sphere normal n), every projection with its own lattice, blended by weight (one
// projection's lace never ends at a seam where another starts)
float waterWhitecapSphere(float cover, vec3 lp, vec3 n, vec2 wind, float t) {
  vec3 w = waterTriWeights(n);
  float f = 0.0;
  for (int k = 0; k < 3; k++) {
    if (w[k] < 0.01) continue;
    vec2 q = waterProj(lp, k);
    f += waterWhitecap(cover, waterFoldFlatSphere(q) * min(wAbsorb.w, 1.5), q, wind, t) * w[k];
  }
  return f;
}

// ---- rain rings: drops on a 0.6 m grid, each a ring spreading and fading over 0.9 s (normal tilt, xy) ----------------
vec2 waterRainRings(vec2 q, float t, float amount) {
  if (amount <= 0.0) return vec2(0.0);
  vec2 g = vec2(0.0);
  const float CELL = 0.6;
  vec2 c0 = floor(q / CELL);
  for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
      vec2 c = c0 + vec2(x, y);
      vec3 h = hash33(vec3(c, 7.1));
      if (h.z > amount * 1.2) continue;   // lighter rain: fewer cells have drops
      float period = 0.9 + h.z * 0.6;
      float age = fract(t / period + h.x) * period;
      vec2 ctr = (c + 0.2 + 0.6 * h.xy) * CELL;
      vec2 d = q - ctr;
      float r = length(d), R = age * 0.45;
      float ring = sin(clamp((r - R) * 45.0, -9.42, 9.42)) * (1.0 - smoothstep(0.0, 0.9, age)) * (1.0 - smoothstep(0.0, 0.1, abs(r - R)));
      g += d / max(r, 1e-3) * ring;
    }
  return g * 0.8;
}

// ---- caustics: sunlight focused by the waves on what lies under them (0..1, DokuQuest's caustic net) ------------------
float waterCausticNet(vec2 p, float t) {
  float a = sin(p.x * 2.1 + t * 1.3 + sin(p.y * 1.7 + t * 0.9) * 1.6);
  float b = sin(p.y * 2.3 - t * 1.1 + sin(p.x * 1.9 - t * 0.7) * 1.6);
  float c = sin((p.x + p.y) * 1.5 + t * 0.8 + sin(p.x * 0.8 - p.y * 1.2 + t) * 1.2);
  return pow(1.0 - abs((a + b + c) / 3.0), 7.0);
}
// q: the point's horizontal coordinates (m), depth under the surface (m)
float waterCaustics(vec2 q, float depth, float t) {
  if (!waterFlag(4) || depth <= 0.0) return 0.0;
  vec2 p = q * 1.1;
  float net = waterCausticNet(p, t * 0.85) * 0.7 + waterCausticNet(p * 1.9 + 3.7, t * 1.2) * 0.3;
  return net * smoothstep(0.0, 0.4, depth) * exp(-depth * 0.08);
}

// ---- light -------------------------------------------------------------------------------------------------------------
// what water does to light that crosses `dist` metres of it: behind * T + the depths' own colour * (1 - T). down: how
// deep the thing behind lies under the surface (the sunlight that lit it crossed that much water on the way down)
vec3 waterAbsorb(vec3 behind, float dist, float down, vec3 absorb, vec3 depthsColor) {
  vec3 T = exp(-absorb * max(dist, 0.0));
  return behind * T * exp(-absorb * max(down, 0.0)) + depthsColor * (1.0 - T);
}
// light lost per metre for water of tint col: everything scatters (clear sea: ~15 m visibility), red and green are
// absorbed by how little of them the tint has
vec3 waterAbsorbOf(vec3 col, float clarity) {
  return (vec3(0.06) + 0.45 * (1.0 - col / max(max(col.r, col.g), max(col.b, 1e-3)))) / max(clarity, 0.05);
}
// the colour of deep water lit by the sun (radiance at the surface, terrain units) and the sky above it
vec3 waterDepthsColor(vec3 col, vec3 sunRad, vec3 sunDir, vec3 up) {
  // (open water sends back about 1 % of the light in blue; its tint, a little greyed)
  col = mix(col, vec3(dot(col, vec3(0.3, 0.55, 0.15))), 0.3);
  return col * (sunRad * max(dot(up, sunDir), 0.0) * 0.5 + skyIrradiance(up)) * 0.12;
}
float waterFresnel(float NoV) { return 0.02 + 0.98 * pow(1.0 - clamp(NoV, 0.0, 1.0), 5.0); }
// from below: the exact dielectric Fresnel for water -> air (1 past the critical angle: total internal reflection)
float waterFresnelBelow(float cosI) {
  const float eta = 1.333;
  float sinT2 = eta * eta * (1.0 - cosI * cosI);
  if (sinT2 >= 1.0) return 1.0;
  float cosT = sqrt(1.0 - sinT2);
  float rs = (eta * cosI - cosT) / (eta * cosI + cosT), rp = (cosI - eta * cosT) / (cosI + eta * cosT);
  return 0.5 * (rs * rs + rp * rp);
}

struct WaterSurf {
  vec3 P;        // camera-relative point
  vec3 N;        // wave normal (world)
  vec3 up;       // the still surface's up
  float foam;    // 0..1
  float crest;   // wave height over still water (m), for the glow through crests
  float rough;   // GGX roughness of the glint
};

// the sky (and sun-lit haze) reflected toward r, never from under the surface
vec3 waterSkyReflection(vec3 r, vec3 up, float rough) {
  r = normalize(r + up * max(0.02 - dot(r, up), 0.0));
  if (uSkyParams.z < 0.5) return skySpecular(r, rough);
  return textureLod(uSkySpec, r, uSkyParams.x * rough * (2.0 - rough)).rgb;
}

// the surface seen from above: rd the view ray, under the light coming up through it (refracted scene, already
// absorbed), refl what it mirrors (sky + screen-space reflections), sunRad the sun's radiance there (shadowed)
vec3 waterShadeAbove(WaterSurf s, vec3 rd, vec3 under, vec3 refl, vec3 sunRad, vec3 sunDir, vec3 waterCol) {
  vec3 V = -rd;
  float NoV = max(dot(s.N, V), 1e-4);
  float F = waterFresnel(NoV);
  vec3 col = mix(under, refl, F);
  // the sun's glint (GGX; a low roughness gives a field of sparkles on the small waves)
  float NoL = dot(s.N, sunDir);
  if (NoL > 0.0) {
    vec3 H = normalize(V + sunDir);
    float a = max(s.rough * s.rough, 0.0016);
    float spec = D_GGX(max(dot(s.N, H), 0.0), a) * V_SmithGGX(NoV, NoL, a) * waterFresnel(max(dot(V, H), 0.0));
    col += sunRad * spec * NoL * PI;
  }
  // light through the crests toward the eye (backlit waves glow), and a little straight back from the body
  float sss = max(s.crest + 1.5, 0.0) * pow(max(dot(sunDir, rd), 0.0), 4.0) * pow(0.5 - 0.5 * dot(sunDir, s.N), 3.0);
  col += waterCol * vec3(0.9, 1.15, 0.85) * sunRad * (sss * 1.2 + 0.06 * NoV * NoV) * (1.0 - F);
  // foam: a rough white layer lit by the sun and the sky
  vec3 fn = normalize(mix(s.up, s.N, 0.7));   // (foam lies on the wave: lit by its slope, not flat white)
  vec3 foamCol = vec3(0.86, 0.9, 0.92) * (sunRad * max(dot(fn, sunDir), 0.0) * 0.9 + skyIrradiance(fn));
  return mix(col, foamCol, clamp(s.foam, 0.0, 1.0));
}

// the surface seen from below: through it (Snell's window) the sky or what is over the water, outside the window the
// depths mirrored (total internal reflection)
vec3 waterShadeBelow(WaterSurf s, vec3 rd, vec3 through, vec3 depths, vec3 sunRad, vec3 sunDir) {
  vec3 n = -s.N;   // facing the eye
  float cosI = max(dot(-rd, n), 0.0);
  float F = waterFresnelBelow(cosI);
  vec3 col = mix(through, depths, F);
  // the sun seen through the surface: a bright, rippling disc in the window
  vec3 t = refract(rd, n, 1.333);
  if (dot(t, t) > 0.0) col += sunRad * pow(max(dot(normalize(t), sunDir), 0.0), 900.0) * 40.0 * (1.0 - F);
  return mix(col, depths * 1.4 + vec3(0.02), clamp(s.foam, 0.0, 1.0) * 0.5);
}

// screen-space reflection: march the reflected ray over the opaque scene's depth (camera-relative), w = confidence
vec3 waterSSR(vec3 P, vec3 r, mat4 viewProj, float near, out float w) {
  w = 0.0;
  if (!waterFlag(2)) return vec3(0.0);
  float dist = length(P);
  float stepL = 0.25 + dist * 0.015;
  vec3 p = P + r * (0.05 + dist * 0.002);
  for (int i = 0; i < 28; i++) {
    p += r * stepL;
    stepL *= 1.13;
    vec4 c = viewProj * vec4(p, 1.0);
    if (c.w <= near) break;
    vec2 uv = c.xy / c.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
    float d = textureLod(wSceneDepth, uv, 0.0).r;
    if (d <= 0.0) continue;   // sky: keep going (the cubemap has it)
    float sceneZ = near / d;
    if (c.w > sceneZ && c.w - sceneZ < stepL * 1.8 + 0.25) {
      vec2 e = min(uv, 1.0 - uv);
      w = smoothstep(0.0, 0.08, min(e.x, e.y)) * (1.0 - float(i) / 28.0);
      return textureLod(wSceneColor, uv, 0.0).rgb;
    }
  }
  return vec3(0.0);
}

#endif
