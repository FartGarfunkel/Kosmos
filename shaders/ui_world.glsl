// ui_world.glsl: a world-space UI panel (engine/ui_render.cpp). A quad at the panel's entity showing its document's
// texture (premultiplied alpha), drawn after the scene into the tonemapped view, depth-tested against the scene.
// Lit like a matte card (uEmissive 0): the document's colours are its albedo under the sun and lamps (worked out on the
// CPU: uLight) and the sky light (skylight.glsl's harmonics, as models get it), through the view's exposure and a
// filmic curve. uEmissive 1: a screen, shown as drawn whatever the light (the old look); in between a backlit sign.
#include "skylight.glsl"

#ifdef VERTEX
uniform mat4 uMVP;     // camera-relative
uniform vec2 uHalf;    // half size in metres
out vec2 vUV;
void main() {
  vec2 c = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
  vUV = c * 0.5 + 0.5;   // the document's top edge is at +Y (texture row 1 = its first line)
  gl_Position = uMVP * vec4(c * uHalf, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
uniform sampler2D uTex;
uniform float uBrightness;
uniform float uHover;     // 1 while a player points at it
uniform vec3 uNormal;     // the panel's facing (world)
uniform vec3 uLight;      // sun (shadowed, dusk-coloured, N.L) + lamps reaching it, the renderer's units
uniform float uEmissive;  // 0 lit .. 1 self-lit
uniform float uExposure;  // the view's exposure (manual, or compensation on the automatic one)
uniform int uAuto;
layout(std430, binding = 7) readonly buffer Exposure {
  uint hist[64];
  float exposure;
  float avgLum;
  float pad0, pad1;
};
out vec4 oColor;

vec3 filmic(vec3 x) {   // the ACES fit (Narkowicz): close enough to the scene's curve for a card
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
  vec4 c = texture(uTex, vUV);
  if (uEmissive < 0.999 && c.a > 0.001) {
    vec3 shown = c.rgb / c.a;                        // (premultiplied)
    vec3 albedo = pow(shown, vec3(2.2));
    vec3 E = uLight + skyIrradiance(uNormal);        // light arriving (PI folded in, like brdf() in lighting.glsl)
    float expo = uExposure * (uAuto != 0 ? exposure : 1.0);
    vec3 lit = pow(filmic(albedo * E * expo), vec3(1.0 / 2.2));
    c.rgb = mix(lit, shown, uEmissive) * c.a;
  }
  c.rgb *= uBrightness;
  // a faint edge while pointed at, so players see the panel takes clicks
  vec2 e = min(vUV, 1.0 - vUV) / fwidth(vUV);
  float edge = uHover * (1.0 - smoothstep(0.0, 2.0, min(e.x, e.y)));
  oColor = c + vec4(vec3(0.35, 0.75, 1.0) * edge, edge) * (1.0 - c.a * 0.5);
}
#endif
