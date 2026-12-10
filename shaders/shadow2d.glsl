// shadow2d.glsl: the 2D lights' polar shadow map (engine/twod_shadow.cpp). One row per shadowed light: x is the angle
// around it (-pi .. pi), the value the distance to the nearest occluder edge (MIN-blended). Each occluder edge (relative
// to the light) is drawn as the span of angles it covers (twice, so a span across -pi/pi wraps), and every texel works
// out exactly where its ray meets the edge. After Godot's canvas_occlusion.glsl (MIT, ideas).
const float PI = 3.14159265;

#ifdef VERTEX
layout(location = 0) in vec4 aSeg;   // the edge's ends (a.xy, b.xy), metres from the light
flat out vec4 vSeg;
uniform float uTexel;                // one texel in radians
void main() {
  vSeg = aSeg;
  int corner = gl_VertexID % 6, copy = gl_VertexID / 6;
  float ta = atan(aSeg.y, aSeg.x), tb = atan(aSeg.w, aSeg.z);
  float span = tb - ta;
  if (span > PI) span -= 2.0 * PI;
  else if (span < -PI) span += 2.0 * PI;
  float lo = min(ta, ta + span) - 1.5 * uTexel, hi = max(ta, ta + span) + 1.5 * uTexel;
  float shift = copy == 0 ? 0.0 : hi > PI ? -2.0 * PI : lo < -PI ? 2.0 * PI : 10.0;   // (10: off the map)
  const vec2 q[6] = vec2[](vec2(0, 0), vec2(1, 0), vec2(1, 1), vec2(0, 0), vec2(1, 1), vec2(0, 1));
  vec2 c = q[corner];
  gl_Position = vec4((mix(lo, hi, c.x) + shift) / PI, c.y * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
flat in vec4 vSeg;
uniform float uWidth;
layout(location = 0) out vec4 outDist;
void main() {
  float th = gl_FragCoord.x / uWidth * 2.0 * PI - PI;
  vec2 d = vec2(cos(th), sin(th));
  vec2 a = vSeg.xy, e = vSeg.zw - vSeg.xy;
  float den = d.x * e.y - d.y * e.x;
  float s = abs(den) > 1e-12 ? (a.x * d.y - a.y * d.x) / den : 0.0;   // where the ray meets the edge (0..1 on it)
  vec2 p = a + clamp(s, 0.0, 1.0) * e;
  if (dot(p, d) <= 0.0) discard;   // behind the light
  outDist = vec4(length(p), 0.0, 0.0, 1.0);
}
#endif
