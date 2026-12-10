// vfx_weather.glsl: rain, snow and dust round the camera, and rain splashes (engine/vfx_weather.cpp). No buffers:
// every drop comes from its vertex id. Drops sit in a box round the camera, fixed in the planet's frame (they do not
// follow the camera, it walks through them), wrapping at the box's faces; they fall along "down" plus the wind.
// A top-down depth map of the scene round the camera (the roof map) hides drops under roofs and in caves, and tells
// splashes where the rain lands (roofs, ground, the sea).
#include "common.glsl"

uniform int uMode;            // 0 rain, 1 snow, 2 dust, 3 splashes
uniform mat4 uViewProj;
uniform mat3 uFrameRot;       // frame-local -> world (rotation)
uniform vec3 uCamWrap;        // the camera in the frame, wrapped by the box
uniform vec3 uDown;           // frame-local
uniform vec3 uWind;           // frame-local, m/s
uniform float uBox;
uniform float uTime;
uniform float uSpeed;         // fall speed (m/s)
uniform float uSize;
uniform float uPixel;         // metres per pixel at 1 m
uniform vec3 uLight;          // what lights a drop
uniform float uAlpha;
uniform mat4 uOccVP;          // camera-relative -> roof map clip
uniform mat4 uOccInv;         // roof map clip -> camera-relative
uniform int uOccOn;
uniform vec2 uSea;            // x sea height above the camera (along up), y 1 = there is a sea
uniform float uLayer;         // texture layer (snow flake, splash sheet)
uniform float uSplashR;       // splashes: radius round the camera
layout(binding = 0) uniform sampler2DArray uTex;
layout(binding = 3) uniform sampler2D uOcc;

#ifdef VERTEX
out vec2 vUV;
out vec4 vColor;
flat out int vTex;
const vec2 kC[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

vec4 h4(uint i) {
  uint a = i * 747796405u + 2891336453u;
  a = ((a >> ((a >> 28u) + 4u)) ^ a) * 277803737u;
  uint b = a * 1664525u + 1013904223u, c = b * 1664525u + 1013904223u, d = c * 1664525u + 1013904223u;
  return vec4(a >> 8, b >> 8, c >> 8, d >> 8) / 16777216.0;
}
// under a roof, in a cave, under the ground: the roof map has something above this point
bool covered(vec3 rel) {
  if (uOccOn == 0) return false;
  vec4 c = uOccVP * vec4(rel, 1.0);
  vec2 uv = c.xy * 0.5 + 0.5;
  if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return false;
  return c.z > texture(uOcc, uv).r + 0.0008;
}

void main() {
  uint id = uint(gl_VertexID / 6);
  vec2 c = kC[gl_VertexID % 6];
  vec4 h = h4(id);
  vTex = 0;
  vUV = c * 0.5 + 0.5;
  vec3 pos;
  vColor = vec4(0.0);
  if (uMode == 3) {   // a splash: born at a random spot round the camera, where the rain lands, plays and goes
    const float LIFE = 0.32;
    float tt = uTime / LIFE + h.x;
    float cycle = floor(tt), age = fract(tt);
    vec4 r = h4(id * 7919u + uint(cycle) * 104729u);
    vec3 up = -uDown;
    vec3 tx = normalize(cross(up, abs(up.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), ty = cross(up, tx);
    float rad = uSplashR * sqrt(r.x), ang = r.y * 6.2831853;
    vec3 off = uFrameRot * ((tx * cos(ang) + ty * sin(ang)) * rad);
    // the first surface from above, read from the roof map
    vec4 oc = uOccVP * vec4(off, 1.0);
    vec2 uv = oc.xy * 0.5 + 0.5;
    if (uOccOn == 0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) { gl_Position = vec4(2, 2, 2, 1); return; }
    float d = texture(uOcc, uv).r;
    if (d >= 0.9999) { gl_Position = vec4(2, 2, 2, 1); return; }
    vec4 w = uOccInv * vec4(oc.xy, d, 1.0);
    vec3 ground = w.xyz / w.w;
    vec3 upW = uFrameRot * up;
    float gh = dot(ground, upW);
    if (uSea.y > 0.5 && uSea.x > gh) ground += upW * (uSea.x - gh);   // over water: on the sea
    vec3 right = normalize(cross(upW, normalize(ground) + vec3(1e-4)));
    float s = uSize * (0.8 + 0.4 * r.z);
    pos = ground + upW * s * 0.85 + (right * c.x + upW * c.y) * s;
    float frame = min(floor(age * 16.0), 15.0);
    vUV = (vec2(mod(frame, 4.0), 3.0 - floor(frame / 4.0)) + vUV) / 4.0;
    vTex = 1;
    vColor = vec4(uLight, uAlpha * (1.0 - smoothstep(0.6, 1.0, rad / uSplashR)));
    gl_Position = uViewProj * vec4(pos, 1.0);
    return;
  }
  float speed = uSpeed * (0.85 + 0.3 * h.w);
  vec3 vel = uDown * speed + uWind * (uMode == 0 ? 1.0 : 1.0);
  vec3 p = h.xyz * uBox + vel * uTime - uCamWrap;   // drops move WITH their velocity (it was minus: rain rose)
  if (uMode == 1) {   // snow spirals as it falls
    // Ported from Torque3D Engine/source/T3D/fx/precipitation.cpp (turbulence) (MIT, Copyright (c) 2012 GarageGames, LLC):
    // the drop's drawn position circles its path by sin/cos of time, radius maxTurbulence.
    float tt = uTime * (0.6 + 0.8 * h.w) + h.x * 40.0;
    vec3 tx = normalize(cross(uDown, abs(uDown.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), ty = cross(uDown, tx);
    p += (tx * sin(tt) + ty * cos(tt)) * 0.35;
  }
  p = mod(p + uBox * 0.5, uBox) - uBox * 0.5;
  vec3 pw = uFrameRot * p;
  vec3 vw = uFrameRot * vel;
  float dist = length(pw);
  float edge = max(max(abs(p.x), abs(p.y)), abs(p.z)) / (uBox * 0.5);
  float a = uAlpha * (1.0 - smoothstep(0.7, 1.0, edge)) * smoothstep(0.25, 1.2, dist);
  if (covered(pw)) a = 0.0;
  if (a <= 0.0) { gl_Position = vec4(2, 2, 2, 1); return; }
  float px = uPixel * dist;
  if (uMode == 0) {   // a streak along its motion as the camera sees it (motion blur)
    vec3 vd = pw / max(dist, 1e-4);
    vec3 ax = vw - vd * dot(vw, vd);
    float al = length(ax);
    ax = al > 1e-4 ? ax / al : vec3(0, 1, 0);
    float wdt = max(uSize, px * 0.9);
    a *= uSize / wdt;
    vec3 side = normalize(cross(vd, ax));
    float len = max(al * 0.03, wdt * 2.0);
    pos = pw + side * c.x * wdt + ax * c.y * len;
  } else {            // a flake / mote facing the camera
    vec3 vd = pw / max(dist, 1e-4);
    vec3 r = normalize(cross(vd, abs(vd.y) < 0.95 ? vec3(0, 1, 0) : vec3(1, 0, 0))), u = cross(r, vd);
    float s = uSize * (0.7 + 0.6 * h.z);
    float ss = max(s, px * 0.8);
    a *= (s * s) / (ss * ss);
    pos = pw + (r * c.x + u * c.y) * ss;
    vTex = 1;
  }
  vColor = vec4(uLight, a);
  gl_Position = uViewProj * vec4(pos, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
in vec4 vColor;
flat in int vTex;
layout(location = 0) out vec4 outColor;
void main() {
  float a = vColor.a;
  if (vTex == 1) a *= texture(uTex, vec3(vUV, uLayer)).a;
  else {   // rain: a thin bright line, soft at the ends
    vec2 q = vUV * 2.0 - 1.0;
    a *= (1.0 - q.x * q.x) * smoothstep(1.0, 0.4, abs(q.y));
  }
  if (a < 0.002) discard;
  outColor = vec4(vColor.rgb * a, a * 0.6);
}
#endif
