// sprite.glsl: the 2D pass (engine/twod_render.cpp). Sprites are instanced quads; tilemap chunks (TILE) are instanced
// cells read from a chunk buffer; overlay lines (LINES) are editor/debug lines drawn on top. Positions are
// camera-relative world metres. Colours: sRGB textures are sampled linear, lit by 2D lights in linear space, written
// back as sRGB (the view's final image: no exposure or tonemap on 2D art).
#include "common.glsl"

uniform mat4 uViewProj;

#ifdef VERTEX
#ifdef LINES
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
out vec4 vColor;
void main() {
  vColor = aColor;
  gl_Position = uViewProj * vec4(aPos, 1.0);
}
#else
out vec2 vLocal;           // 0..repeat across the quad
out vec3 vPos;             // camera-relative world position
flat out vec4 vRect;       // uv of the frame: origin, size (negative size = flipped)
flat out vec4 vColor;      // linear tint, alpha
flat out vec4 vParams;     // lit, emissive, repeat x, repeat y
flat out vec4 vAxes;       // world directions of the quad's x and y (normal maps)
#ifdef TILE
layout(location = 0) in uvec2 aTile;   // x: cell x | cell y << 8 | flags << 16, y: atlas cell
uniform vec3 uOrigin;      // camera-relative corner of the chunk's cell (0, 0)
uniform vec3 uCellX, uCellY;   // world vectors of one cell
uniform int uColumns;
uniform vec2 uTileUV;      // one atlas cell in uv
uniform vec4 uTint;
uniform float uLit;
void main() {
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  vec2 cell = vec2(float(aTile.x & 255u), float((aTile.x >> 8) & 255u));
  uint flags = aTile.x >> 16;
  vec3 p = uOrigin + uCellX * (cell.x + corner.x) + uCellY * (cell.y + corner.y);
  int f = int(aTile.y);
  vec2 cuv = vec2(f % uColumns, f / uColumns) * uTileUV;
  vRect = vec4(cuv.x, cuv.y + uTileUV.y, uTileUV.x, -uTileUV.y);   // image rows go down, the cell goes up
  vLocal = corner;
  vPos = p;
  vColor = uTint;
  vParams = vec4(uLit, (flags & 1u) != 0u ? 0.7 : 0.0, 1.0, 1.0);
  vAxes = vec4(normalize(uCellX.xy), normalize(uCellY.xy));
  gl_Position = uViewProj * vec4(p, 1.0);
}
#else
layout(location = 0) in vec3 aOrigin;  // camera-relative bottom-left corner
layout(location = 1) in vec3 aAxisX;   // the quad's edges (world)
layout(location = 2) in vec3 aAxisY;
layout(location = 3) in vec4 aUV;      // frame origin + size in uv (flips are negative sizes)
layout(location = 4) in vec4 aColor;
layout(location = 5) in vec4 aParams;
void main() {
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  vec3 p = aOrigin + aAxisX * corner.x + aAxisY * corner.y;
  vLocal = corner * aParams.zw;
  vPos = p;
  vRect = aUV;
  vColor = aColor;
  vParams = aParams;
  vAxes = vec4(normalize(aAxisX.xy + vec2(1e-9, 0.0)), normalize(aAxisY.xy + vec2(0.0, 1e-9)));
  gl_Position = uViewProj * vec4(p, 1.0);
}
#endif
#endif
#endif

#ifdef FRAGMENT
layout(location = 0) out vec4 outColor;
#ifdef LINES
in vec4 vColor;
void main() { outColor = vColor; }
#else
in vec2 vLocal;
in vec3 vPos;
flat in vec4 vRect;
flat in vec4 vColor;
flat in vec4 vParams;
flat in vec4 vAxes;
layout(binding = 0) uniform sampler2D uTex;
layout(binding = 1) uniform sampler2D uNormal;
uniform int uHasNormal;
const int MAX_LIGHTS = 128;
layout(std140, binding = 5) uniform Lights2D {
  vec4 uLPos[MAX_LIGHTS];  // xy camera-relative, z height, w radius
  vec4 uLCol[MAX_LIGHTS];  // rgb (x intensity), w falloff exponent
  vec4 uAmbient;           // rgb, w light count
  vec4 uDirDir;            // xy travel direction, z height, w on
  vec4 uDirCol;            // rgb
  vec4 uLShadow[MAX_LIGHTS];   // x shadow map row (-1: none), y softness, z strength (twod_shadow.cpp)
  vec4 uShadowInfo;        // x rows, y 1 / width
};
layout(binding = 2) uniform sampler2D uShadow2D;   // polar: x the angle around the light, a row per light; nearest occluder (m)

// Ported in idea from Godot's canvas.glsl light shadow lookup (MIT, Copyright (c) 2014-present Godot Engine
// contributors, (c) 2007-2014 Juan Linietsky, Ariel Manzur): the fragment's angle picks the texel, its distance is
// compared with the stored one, and neighbouring angles are filtered for a soft edge (PCF).
float shadow2D(int i, vec2 d) {
  vec4 sh = uLShadow[i];
  if (sh.x < 0.0) return 1.0;
  float dist = length(d);
  float u = atan(d.y, d.x) / 6.28318531 + 0.5;
  float v = (sh.x + 0.5) / uShadowInfo.x;
  float spread = uShadowInfo.y + sh.y * 0.012;     // in turns: about 4 degrees at softness 1
  float bias = 0.02 + dist * 0.004;
  float lit = 0.0;
  for (int k = -4; k <= 4; k++) {
    float occ = texture(uShadow2D, vec2(u + float(k) * spread * 0.25, v)).r;
    lit += smoothstep(-bias, bias, occ - dist);
  }
  return mix(1.0, lit / 9.0, sh.z);
}

vec3 toSrgb(vec3 c) {
  c = clamp(c, 0.0, 1.0);
  return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
}

// Ported from Godot drivers/gles3/shaders/canvas.glsl, light_normal_compute (diffuse part) and the normal-map
// unpacking/rotation by the item's axes (MIT, Copyright (c) 2014-present Godot Engine contributors, (c) 2007-2014
// Juan Linietsky, Ariel Manzur). Kosmos is y-up, so the map's green channel is not flipped.
vec3 lightNormalCompute(vec3 lightVec, vec3 normal, vec3 lightColor) {
  float cNdotL = max(0.0, dot(normal, lightVec));
  return lightColor * cNdotL;
}

void main() {
  // the frame's uv, kept half a texel inside it (no bleeding from atlas neighbours, with any filter)
  vec2 t = vec2(vParams.z > 1.0001 ? fract(vLocal.x) : vLocal.x, vParams.w > 1.0001 ? fract(vLocal.y) : vLocal.y);
  vec2 uv = vRect.xy + t * vRect.zw;
  vec2 ht = 0.5 / vec2(textureSize(uTex, 0));
  vec2 lo = min(vRect.xy, vRect.xy + vRect.zw) + ht, hi = max(vRect.xy, vRect.xy + vRect.zw) - ht;
  uv = clamp(uv, lo, hi);
  vec4 c = texture(uTex, uv);
  c.rgb *= vColor.rgb;
  c.a *= vColor.a;
  if (c.a < 0.004) discard;
  vec3 light = vec3(1.0);
  if (vParams.x > 0.5) {
    vec3 n = vec3(0.0, 0.0, 1.0);
    if (uHasNormal != 0) {
      vec3 m = texture(uNormal, uv).xyz * 2.0 - 1.0;
      m.x *= sign(vRect.z);        // a mirrored frame mirrors its normals
      m.y *= -sign(vRect.w);
      n = normalize(vec3(mat2(vAxes.xy, vAxes.zw) * m.xy, max(m.z, 0.05)));
    }
    light = uAmbient.rgb;
    int count = int(uAmbient.w);
    for (int i = 0; i < count; i++) {
      vec2 d = uLPos[i].xy - vPos.xy;
      float dist = length(d);
      float r = uLPos[i].w;
      if (dist >= r) continue;
      float att = pow(1.0 - dist / r, uLCol[i].w) * shadow2D(i, -d);
      vec3 l = normalize(vec3(d, uLPos[i].z));
      light += uHasNormal != 0 ? lightNormalCompute(l, n, uLCol[i].rgb * att) : uLCol[i].rgb * att;
    }
    if (uDirDir.w > 0.5) {
      vec3 l = normalize(vec3(-uDirDir.xy, uDirDir.z));
      light += uHasNormal != 0 ? lightNormalCompute(l, n, uDirCol.rgb) : uDirCol.rgb * max(l.z, 0.0);
    }
  }
  vec3 rgb = c.rgb * light + c.rgb * vParams.y;
  outColor = vec4(toSrgb(rgb), c.a);
}
#endif
#endif
