// fxaa.glsl: fast approximate anti-aliasing on the tonemapped image (luma in alpha). After Timothy Lottes' FXAA 3.11
// "quality" path: find the local edge direction from the 3x3 luma neighbourhood, walk along the edge both ways to its
// ends, and blend across it by how far the pixel sits from the nearer end; plus a sub-pixel blend for specks.
#ifdef VERTEX
out vec2 vUV;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  vUV = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT
in vec2 vUV;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uTex;
uniform vec2 uTexel;

float L(vec2 uv) { return textureLod(uTex, uv, 0.0).a; }

void main() {
  vec4 rgbM = textureLod(uTex, vUV, 0.0);
  float lM = rgbM.a;
  float lN = L(vUV + vec2(0, uTexel.y)), lS = L(vUV - vec2(0, uTexel.y));
  float lE = L(vUV + vec2(uTexel.x, 0)), lW = L(vUV - vec2(uTexel.x, 0));
  float lMax = max(lM, max(max(lN, lS), max(lE, lW))), lMin = min(lM, min(min(lN, lS), min(lE, lW)));
  float range = lMax - lMin;
  if (range < max(0.0312, lMax * 0.125)) { outColor = vec4(rgbM.rgb, 1.0); return; }
  float lNW = L(vUV + vec2(-uTexel.x, uTexel.y)), lNE = L(vUV + uTexel);
  float lSW = L(vUV - uTexel), lSE = L(vUV + vec2(uTexel.x, -uTexel.y));
  // sub-pixel aliasing amount
  float lAvg = (2.0 * (lN + lS + lE + lW) + lNW + lNE + lSW + lSE) / 12.0;
  float sub = clamp(abs(lAvg - lM) / range, 0.0, 1.0);
  sub = smoothstep(0.0, 1.0, sub);
  sub = sub * sub * 0.75;
  // edge orientation
  float edgeH = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) + abs(lSW + lSE - 2.0 * lS);
  float edgeV = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) + abs(lNE + lSE - 2.0 * lE);
  bool horz = edgeH >= edgeV;
  float l1 = horz ? lS : lW, l2 = horz ? lN : lE;
  float g1 = abs(l1 - lM), g2 = abs(l2 - lM);
  float step = horz ? uTexel.y : uTexel.x;
  float lLocal;
  float grad;
  if (g1 >= g2) { step = -step; lLocal = 0.5 * (l1 + lM); grad = g1; }
  else { lLocal = 0.5 * (l2 + lM); grad = g2; }
  vec2 uv = vUV;
  if (horz) uv.y += step * 0.5;
  else uv.x += step * 0.5;
  // walk both ways along the edge
  vec2 off = horz ? vec2(uTexel.x, 0) : vec2(0, uTexel.y);
  vec2 p1 = uv - off, p2 = uv + off;
  float e1 = L(p1) - lLocal, e2 = L(p2) - lLocal;
  float scaled = grad * 0.25;
  bool done1 = abs(e1) >= scaled, done2 = abs(e2) >= scaled;
  const float Q[10] = float[](1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0, 8.0, 8.0, 8.0);
  for (int i = 0; i < 10 && !(done1 && done2); i++) {
    if (!done1) { p1 -= off * Q[i]; e1 = L(p1) - lLocal; done1 = abs(e1) >= scaled; }
    if (!done2) { p2 += off * Q[i]; e2 = L(p2) - lLocal; done2 = abs(e2) >= scaled; }
  }
  float d1 = horz ? vUV.x - p1.x : vUV.y - p1.y;
  float d2 = horz ? p2.x - vUV.x : p2.y - vUV.y;
  bool near1 = d1 < d2;
  float dMin = min(d1, d2), len = d1 + d2;
  bool mSmaller = lM < lLocal;
  bool good = ((near1 ? e1 : e2) < 0.0) != mSmaller;
  float px = good ? 0.5 - dMin / len : 0.0;
  px = max(px, sub);
  vec2 fuv = vUV;
  if (horz) fuv.y += px * step;
  else fuv.x += px * step;
  outColor = vec4(textureLod(uTex, fuv, 0.0).rgb, 1.0);
}
#endif
