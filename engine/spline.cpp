// spline.cpp: the Spline component (world.h): curves of control points that extrude roads, rivers, railways, paths and
// walls, repeat props along themselves and shape the terrain under them; the shared corridor shaper and profile
// extrusion (world_internal.h); the spline viewport tool, Splines panel and spline.* commands.
//
// Curves are baked to even arc-length samples (like Godot's Curve3D). "Up" is the terrain's up (roads stay level
// across, tilt = banking) or a parallel-transport frame for free 3D curves. Meshes are built in pieces of ~120 m, each
// with its own double-precision origin (culling, precision). Terrain conforming is live (a PolylineShaper on the
// terrain: drag a point and the ground follows, nothing is logged) or baked into the edit log (spline.bake).
#include <SDL.h>
#include <imgui.h>

#include <ImGuizmo.h>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <unordered_set>

#include "app.h"
#include "assets.h"
#include "physics_components.h"
#include "world_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

// ---- the corridor shaper --------------------------------------------------------------------------------------------
u64 PolylineShaper::cellKey(i64 x, i64 y, i64 z) const {
  return hashCombine(hashCombine(u64(x) * 0x9E3779B97F4A7C15ULL, u64(y)), u64(z));
}

void PolylineShaper::build() {
  grid_.clear();
  lo = dvec3(1e300), hi = dvec3(-1e300);
  double reach = 1;
  for (auto& p : pts) reach = std::max(reach, (double)(p.half + p.fall));
  cell_ = std::max(16.0, reach * 2);
  size_t n = pts.size();
  if (n < 2) return;
  size_t segs = closed ? n : n - 1;
  for (size_t i = 0; i < segs; i++) {
    const Pt& a = pts[i];
    const Pt& b = pts[(i + 1) % n];
    double r = std::max(a.half + a.fall, b.half + b.fall);
    dvec3 mn = glm::min(a.q, b.q) - r, mx = glm::max(a.q, b.q) + r;
    for (const Pt* p : {&a, &b}) {   // the bounds of the ground it makes
      dvec3 up = plane ? dvec3(0, 1, 0) : glm::normalize(p->q);
      dvec3 g = plane ? dvec3(p->q.x, p->h, p->q.z) : p->q + up * p->h;
      lo = glm::min(lo, g - dvec3(r, plane ? (double)p->depth : r, r));
      hi = glm::max(hi, g + dvec3(r, plane ? 0.0 : r, r));
    }
    i64 x0 = (i64)std::floor(mn.x / cell_), x1 = (i64)std::floor(mx.x / cell_);
    i64 z0 = (i64)std::floor(mn.z / cell_), z1 = (i64)std::floor(mx.z / cell_);
    i64 y0 = plane ? 0 : (i64)std::floor(mn.y / cell_), y1 = plane ? 0 : (i64)std::floor(mx.y / cell_);
    for (i64 z = z0; z <= z1; z++)
      for (i64 y = y0; y <= y1; y++)
        for (i64 x = x0; x <= x1; x++) grid_[cellKey(x, y, z)].push_back((u32)i);
  }
}

bool PolylineShaper::sample(dvec3 q, float& height, float& w) const {
  if (pts.size() < 2) return false;
  i64 cx = (i64)std::floor(q.x / cell_), cz = (i64)std::floor(q.z / cell_), cy = plane ? 0 : (i64)std::floor(q.y / cell_);
  auto it = grid_.find(cellKey(cx, cy, cz));
  if (it == grid_.end()) return false;
  size_t n = pts.size();
  float bestW = 0, bestH = 0;
  double bestR = 1e300;
  for (u32 i : it->second) {
    const Pt& a = pts[i];
    const Pt& b = pts[(i + 1) % n];
    dvec3 ab = b.q - a.q, aq = q - a.q;
    if (plane) ab.y = aq.y = 0;
    double L2 = glm::dot(ab, ab);
    double t = L2 > 1e-12 ? std::clamp(glm::dot(aq, ab) / L2, 0.0, 1.0) : 0.0;
    double r = glm::length(aq - ab * t);
    float half = glm::mix(a.half, b.half, (float)t), fall = std::max(0.01f, glm::mix(a.fall, b.fall, (float)t));
    if (r > half + fall) continue;
    float wt = r <= half ? 1.0f : 1.0f - glm::smoothstep(0.0f, 1.0f, float((r - half) / fall));
    double h = glm::mix(a.h, b.h, t);
    float depth = glm::mix(a.depth, b.depth, (float)t);
    if (depth > 0 && r < half) h -= depth * (1.0 - sq(r / half));
    if (wt > bestW + 1e-4f || (wt >= bestW - 1e-4f && r < bestR)) bestW = wt, bestH = (float)h, bestR = r;
  }
  if (bestW <= 0) return false;
  height = bestH;
  w = bestW;
  return true;
}

bool PolylineShaper::touches(dvec3 a, dvec3 b) const {
  if (!TerrainShaper::touches(a, b)) return false;
  double m = 1;
  i64 x0 = (i64)std::floor((a.x - m) / cell_), x1 = (i64)std::floor((b.x + m) / cell_);
  i64 z0 = (i64)std::floor((a.z - m) / cell_), z1 = (i64)std::floor((b.z + m) / cell_);
  i64 y0 = plane ? 0 : (i64)std::floor((a.y - maxDelta - m) / cell_), y1 = plane ? 0 : (i64)std::floor((b.y + maxDelta + m) / cell_);
  for (i64 z = z0; z <= z1; z++)
    for (i64 y = y0; y <= y1; y++)
      for (i64 x = x0; x <= x1; x++)
        if (grid_.count(cellKey(x, y, z))) return true;
  return false;
}

// ---- extrusion ------------------------------------------------------------------------------------------------------
void addBox(WMesh& m, const mat4& xf, vec3 h, vec4 color, u8 mat) {
  mat3 nm = mat3(xf);
  for (int f = 0; f < 6; f++) {
    int a = f >> 1;
    float s = (f & 1) ? -1.f : 1.f;
    int b = (a + 1) % 3, c = (a + 2) % 3;
    vec3 n(0);
    n[a] = s;
    u32 i0 = m.base();
    for (int q = 0; q < 4; q++) {
      vec3 p;
      p[a] = s * h[a];
      p[b] = ((q == 1 || q == 2) ? 1.f : -1.f) * h[b];
      p[c] = (q >= 2 ? 1.f : -1.f) * h[c];
      m.add(vec3(xf * vec4(p, 1)), glm::normalize(nm * n), vec2(p[b], p[c]), color, mat);
    }
    if (s > 0) m.quad(i0, i0 + 1, i0 + 2, i0 + 3);
    else m.quad(i0, i0 + 3, i0 + 2, i0 + 1);
  }
}

RibbonSample ribbonAt(const std::vector<RibbonSample>& s, double d) {
  if (s.empty()) return {};
  if (d <= s.front().dist) return s.front();
  if (d >= s.back().dist) return s.back();
  size_t i = std::upper_bound(s.begin(), s.end(), d, [](double v, const RibbonSample& r) { return v < r.dist; }) - s.begin();
  const RibbonSample &a = s[i - 1], &b = s[i];
  double t = (d - a.dist) / std::max(1e-9, b.dist - a.dist);
  RibbonSample r;
  r.pos = glm::mix(a.pos, b.pos, t);
  r.tangent = glm::normalize(glm::mix(a.tangent, b.tangent, t));
  r.up = glm::normalize(glm::mix(a.up, b.up, t));
  r.right = glm::normalize(glm::cross(r.tangent, r.up));
  r.dist = d;
  r.width = glm::mix(a.width, b.width, (float)t);
  return r;
}

namespace {

struct Strip {   // part of a cross-section: points (x across, y up) in order, normal = (-dy, dx); one material
  std::vector<vec2> p;
  std::vector<float> u;
  u8 mat = WMAT_COLOR;
  vec4 color{1};
  bool sharp = false;   // every edge its own flat face (rails, walls)
};

std::vector<Strip> crossSection(const ProfileSpec& P, float wScale) {
  std::vector<Strip> out;
  float w = P.width * wScale * 0.5f, s = P.shoulder, t = std::max(0.05f, P.thickness);
  auto strip = [&](std::initializer_list<vec2> pts, u8 mat, vec4 col, std::initializer_list<float> us = {}, bool sharp = false) {
    Strip st;
    st.p = pts;
    st.u = us.size() ? std::vector<float>(us) : std::vector<float>(st.p.size(), 0.0f);
    st.mat = mat;
    st.color = col;
    if (!sharp) {
      out.push_back(st);
      return;
    }
    for (size_t i = 0; i + 1 < st.p.size(); i++) {   // flat faces: one two-point strip per edge
      Strip e = st;
      e.p = {st.p[i], st.p[i + 1]};
      e.u = {st.u[i], st.u[i + 1]};
      out.push_back(e);
    }
  };
  vec4 white(1);
  switch (P.profile) {
    case SplineProfile::None: break;
    case SplineProfile::Road:
    case SplineProfile::DirtRoad:
    case SplineProfile::Path: {
      bool paved = P.profile == SplineProfile::Road;
      u8 top = paved ? WMAT_ASPHALT : WMAT_DIRT, side = paved ? WMAT_GRAVEL : WMAT_DIRT;
      vec4 tc = paved ? vec4(1, 1, 1, std::clamp(P.lanes, 0, 8) / 255.0f) : white;
      float crown = paved ? 0.05f : 0.08f;
      strip({{-w, 0}, {0, crown}, {w, 0}}, top, tc, {0, 0.5f, 1});
      if (s > 0) {
        strip({{w, 0}, {w + s, -0.06f}}, side, white);
        strip({{-w - s, -0.06f}, {-w, 0}}, side, white);
      }
      strip({{w + s, -0.06f}, {w + s + t * 0.8f, -t}}, side, white);
      strip({{-w - s - t * 0.8f, -t}, {-w - s, -0.06f}}, side, white);
      break;
    }
    case SplineProfile::River: strip({{-w, 0}, {w, 0}}, WMAT_WATER, white, {0, 1}); break;
    case SplineProfile::Rail: {
      strip({{-1.75f, -0.45f}, {-1.3f, 0}, {1.3f, 0}, {1.75f, -0.45f}}, WMAT_GRAVEL, white, {}, true);
      for (float x : {-0.7175f, 0.7175f}) {   // standard gauge, rails on the sleepers
        float a = x - 0.036f, b = x + 0.036f, y0 = 0.15f, y1 = 0.31f;
        strip({{a, y0}, {a, y1}, {b, y1}, {b, y0}}, WMAT_METAL, white, {}, true);
      }
      break;
    }
    case SplineProfile::Wall: {
      float h = std::max(0.3f, P.thickness * 3.0f), a = std::max(0.1f, w);
      strip({{-a, -0.4f}, {-a * 0.85f, h}, {a * 0.85f, h}, {a, -0.4f}}, WMAT_CONCRETE, white, {}, true);
      break;
    }
  }
  return out;
}

}  // namespace

void extrudeProfile(const std::vector<RibbonSample>& s, size_t first, size_t last, const ProfileSpec& P, dvec3 origin, WMesh& out) {
  if (last <= first || last >= s.size()) return;
  std::vector<Strip> base = crossSection(P, 1);
  for (size_t k = 0; k < base.size(); k++) {
    u32 rowStart = out.base();
    size_t np = base[k].p.size();
    for (size_t i = first; i <= last; i++) {
      const RibbonSample& r = s[i];
      std::vector<Strip> cs = r.width == 1.0f ? base : crossSection(P, r.width);
      const Strip& st = cs[k];
      vec3 R = vec3(r.right), U = vec3(r.up);
      vec3 o = vec3(r.pos - origin);
      float v = float(r.dist / std::max(0.01f, P.uvTiling));
      for (size_t j = 0; j < np; j++) {
        vec2 a = st.p[j];
        // smooth normal from the neighbouring cross-section edges
        vec2 d = j + 1 < np ? st.p[j + 1] - st.p[j] : st.p[j] - st.p[j - 1];
        if (j > 0 && j + 1 < np) d = st.p[j + 1] - st.p[j - 1];
        vec2 n2 = glm::normalize(vec2(-d.y, d.x));
        out.add(o + R * a.x + U * a.y, R * n2.x + U * n2.y, vec2(st.u[j], v), st.color, st.mat);
      }
    }
    for (size_t i = 0; i + 1 <= last - first; i++)
      for (size_t j = 0; j + 1 < np; j++) {
        u32 a = rowStart + u32(i * np + j), b = a + 1, c = a + u32(np) + 1, d = a + u32(np);
        out.quad(a, b, c, d);
      }
  }
}

void addRepeats(const std::vector<RibbonSample>& s, const ProfileSpec& P, double from, double to, dvec3 origin, WMesh& out,
                std::vector<WInstance>* inst) {
  if (s.size() < 2) return;
  const vec4 wood(1), metal(1);
  auto frameAt = [&](const RibbonSample& r, float side, float x) {   // a prop's frame at the road edge
    vec3 R = vec3(r.right) * side, U = vec3(0), T = vec3(r.tangent) * side;
    U = glm::normalize(vec3(r.up) - vec3(r.tangent) * glm::dot(vec3(r.up), vec3(r.tangent)));
    // props stand plumb: up is the ground's up, not the road's slope
    mat4 m(1);
    m[0] = vec4(R, 0);
    m[1] = vec4(U, 0);
    m[2] = vec4(-T, 0);
    m[3] = vec4(vec3(r.pos - origin) + R * x, 1);
    return m;
  };
  // rail sleepers
  if (P.profile == SplineProfile::Rail) {
    for (double d = std::ceil(from / 0.62) * 0.62; d < to; d += 0.62) {
      RibbonSample r = ribbonAt(s, d);
      addBox(out, frameAt(r, 1, 0) * glm::translate(mat4(1), vec3(0, 0.075f, 0)), vec3(1.3f, 0.075f, 0.12f), wood, WMAT_WOOD);
    }
  }
  if (P.repeat == SplineRepeat::None || P.spacing <= 0.05f) return;
  float spacing = P.repeat == SplineRepeat::GuardRail ? std::min(P.spacing, 4.0f) : P.spacing;
  int sides = P.both ? 2 : 1;
  for (int sd = 0; sd < sides; sd++) {
    float side = sd == 0 ? 1.0f : -1.0f;
    for (double d = std::ceil(from / spacing) * spacing; d < to; d += spacing) {
      RibbonSample r = ribbonAt(s, d);
      float edge = P.width * r.width * 0.5f + P.shoulder + P.offset;
      mat4 F = frameAt(r, side, edge);
      switch (P.repeat) {
        case SplineRepeat::Posts: addBox(out, F * glm::translate(mat4(1), vec3(0, 0.45f, 0)), vec3(0.06f, 0.6f, 0.06f), wood, WMAT_WOOD); break;
        case SplineRepeat::Fence: {
          addBox(out, F * glm::translate(mat4(1), vec3(0, 0.45f, 0)), vec3(0.06f, 0.65f, 0.06f), wood, WMAT_WOOD);
          RibbonSample n = ribbonAt(s, d + spacing);
          mat4 G = frameAt(n, side, P.width * n.width * 0.5f + P.shoulder + P.offset);
          vec3 a = vec3(F[3]), b = vec3(G[3]);
          vec3 dir = b - a;
          float len = glm::length(dir);
          if (len < 0.01f) break;
          vec3 fw = dir / len, up = vec3(F[1]), rt = glm::normalize(glm::cross(fw, up));
          up = glm::cross(rt, fw);
          for (float h : {0.45f, 0.85f}) {
            mat4 m(1);
            m[0] = vec4(rt, 0), m[1] = vec4(up, 0), m[2] = vec4(-fw, 0), m[3] = vec4((a + b) * 0.5f + up * h, 1);
            addBox(out, m, vec3(0.025f, 0.05f, len * 0.5f), wood, WMAT_WOOD);
          }
          break;
        }
        case SplineRepeat::PowerPoles: {
          float H = 9.0f;
          // pole, crossarm, insulators
          {
            mat4 m = F * glm::translate(mat4(1), vec3(0, H * 0.5f - 1.0f, 0));
            addBox(out, m, vec3(0.12f, H * 0.5f, 0.12f), wood, WMAT_WOOD);
            addBox(out, F * glm::translate(mat4(1), vec3(0, H - 1.5f, 0)), vec3(1.1f, 0.07f, 0.07f), wood, WMAT_WOOD);
          }
          RibbonSample n = ribbonAt(s, d + spacing);
          mat4 G = frameAt(n, side, P.width * n.width * 0.5f + P.shoulder + P.offset);
          for (float x : {-0.95f, 0.0f, 0.95f}) {
            vec3 ins = vec3(F * vec4(x, H - 1.32f, 0, 1)), next = vec3(G * vec4(x, H - 1.32f, 0, 1));
            addBox(out, F * glm::translate(mat4(1), vec3(x, H - 1.4f, 0)), vec3(0.04f, 0.1f, 0.04f), vec4(0.8f, 0.85f, 0.9f, 1), WMAT_CONCRETE);
            if (d + spacing > s.back().dist + 0.01) continue;   // no wire past the end
            // a sagging wire (catenary-ish parabola) in 6 pieces
            const int K = 6;
            vec3 prev = ins;
            for (int k = 1; k <= K; k++) {
              float t = float(k) / K;
              vec3 p = glm::mix(ins, next, t) - vec3(F[1]) * (4.0f * 0.55f * t * (1 - t));
              vec3 dir = p - prev;
              float len = glm::length(dir);
              if (len > 1e-3f) {
                vec3 fw = dir / len, up = std::abs(fw.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0), rt = glm::normalize(glm::cross(fw, up));
                up = glm::cross(rt, fw);
                mat4 m(1);
                m[0] = vec4(rt, 0), m[1] = vec4(up, 0), m[2] = vec4(-fw, 0), m[3] = vec4((p + prev) * 0.5f, 1);
                addBox(out, m, vec3(0.012f, 0.012f, len * 0.5f), vec4(0.15f, 0.15f, 0.15f, 1), WMAT_COLOR);
              }
              prev = p;
            }
          }
          break;
        }
        case SplineRepeat::GuardRail: {
          addBox(out, F * glm::translate(mat4(1), vec3(0, 0.3f, 0)), vec3(0.05f, 0.45f, 0.05f), metal, WMAT_METAL);
          RibbonSample n = ribbonAt(s, d + spacing);
          mat4 G = frameAt(n, side, P.width * n.width * 0.5f + P.shoulder + P.offset);
          vec3 a = vec3(F * vec4(-0.08f, 0.6f, 0, 1)), b = vec3(G * vec4(-0.08f, 0.6f, 0, 1));
          vec3 dir = b - a;
          float len = glm::length(dir);
          if (len < 0.01f || d + spacing > s.back().dist + 0.01) break;
          vec3 fw = dir / len, up = vec3(F[1]), rt = glm::normalize(glm::cross(fw, up));
          up = glm::cross(rt, fw);
          mat4 m(1);
          m[0] = vec4(rt, 0), m[1] = vec4(up, 0), m[2] = vec4(-fw, 0), m[3] = vec4((a + b) * 0.5f, 1);
          addBox(out, m, vec3(0.02f, 0.16f, len * 0.5f + 0.02f), metal, WMAT_METAL);
          break;
        }
        case SplineRepeat::Model:
          if (inst) {
            WInstance wi;
            quat q = glm::quat_cast(mat3(F));
            wi.posScale = vec4(vec3(F[3]), 1);
            wi.rot = vec4(q.x, q.y, q.z, q.w);
            wi.tint = vec4(1, 1, 1, 0);
            inst->push_back(wi);
          }
          break;
        default: break;
      }
    }
  }
}

// ---- curve math -----------------------------------------------------------------------------------------------------
int Spline::segments() const {
  int n = (int)points.size();
  if (n < 2) return 0;
  return closed ? n : n - 1;
}

dvec3 Spline::evaluate(int seg, double t) const {
  int n = (int)points.size();
  if (n == 0) return dvec3(0);
  if (n == 1) return points[0].pos;
  auto P = [&](int i) -> dvec3 {
    if (closed) return points[((i % n) + n) % n].pos;
    if (i < 0) return points[0].pos * 2.0 - points[1].pos;
    if (i >= n) return points[n - 1].pos * 2.0 - points[n - 2].pos;
    return points[i].pos;
  };
  dvec3 p0 = P(seg - 1), p1 = P(seg), p2 = P(seg + 1), p3 = P(seg + 2);
  switch (type) {
    case SplineType::Linear: return glm::mix(p1, p2, t);
    case SplineType::Bezier: {
      auto H = [&](int i, dvec3 prev, dvec3 next) {
        const SplinePoint& sp = points[((i % n) + n) % n];
        return glm::length(sp.handle) > 1e-9 ? sp.handle : (next - prev) / 6.0;   // automatic: Catmull-Rom's tangent
      };
      dvec3 h1 = H(seg, p0, p2), h2 = H(seg + 1, p1, p3);
      dvec3 b0 = p1, b1 = p1 + h1, b2 = p2 - h2, b3 = p2;
      double u = 1 - t;
      return b0 * (u * u * u) + b1 * (3 * u * u * t) + b2 * (3 * u * t * t) + b3 * (t * t * t);
    }
    case SplineType::CatmullRom:
    default: {   // centripetal Catmull-Rom (Barry-Goldman): no cusps or self-intersections inside a segment
      auto knot = [](dvec3 a, dvec3 b) { return std::max(1e-6, std::sqrt(glm::length(b - a))); };
      double t0 = 0, t1 = t0 + knot(p0, p1), t2 = t1 + knot(p1, p2), t3 = t2 + knot(p2, p3);
      double tt = glm::mix(t1, t2, t);
      dvec3 a1 = p0 * ((t1 - tt) / (t1 - t0)) + p1 * ((tt - t0) / (t1 - t0));
      dvec3 a2 = p1 * ((t2 - tt) / (t2 - t1)) + p2 * ((tt - t1) / (t2 - t1));
      dvec3 a3 = p2 * ((t3 - tt) / (t3 - t2)) + p3 * ((tt - t2) / (t3 - t2));
      dvec3 b1 = a1 * ((t2 - tt) / (t2 - t0)) + a2 * ((tt - t0) / (t2 - t0));
      dvec3 b2 = a2 * ((t3 - tt) / (t3 - t1)) + a3 * ((tt - t1) / (t3 - t1));
      return b1 * ((t2 - tt) / (t2 - t1)) + b2 * ((tt - t1) / (t2 - t1));
    }
  }
}

void Spline::bake(std::vector<SplineSample>& out, double step) const {
  out.clear();
  int segs = segments();
  if (segs == 0) {
    if (!points.empty()) out.push_back({points[0].pos, dvec3(0, 0, -1), dvec3(0, 1, 0), 0, points[0].width, points[0].tilt});
    return;
  }
  step = std::max(0.05, step);
  // 1. dense polyline (per segment, by its chord length) with arc length, width and tilt
  struct D { dvec3 p; double s; float w, tilt; };
  std::vector<D> dense;
  int n = (int)points.size();
  double s = 0;
  for (int i = 0; i < segs; i++) {
    const SplinePoint &A = points[i], &B = points[(i + 1) % n];
    double chord = glm::distance(A.pos, B.pos);
    int sub = std::clamp((int)std::ceil(chord / step * 4.0), 4, 4096);
    for (int k = i == 0 ? 0 : 1; k <= sub; k++) {
      double t = double(k) / sub;
      dvec3 p = evaluate(i, t);
      if (!dense.empty()) s += glm::distance(dense.back().p, p);
      dense.push_back({p, s, glm::mix(A.width, B.width, (float)t), glm::mix(A.tilt, B.tilt, (float)t)});
    }
  }
  // 2. even resampling
  double total = dense.back().s;
  int count = std::max(2, (int)std::ceil(total / step) + 1);
  size_t j = 0;
  for (int k = 0; k < count; k++) {
    double d = std::min(total, k * total / (count - 1));
    while (j + 2 < dense.size() && dense[j + 1].s < d) j++;
    const D &a = dense[j], &b = dense[std::min(j + 1, dense.size() - 1)];
    double t = (d - a.s) / std::max(1e-12, b.s - a.s);
    SplineSample ss;
    ss.pos = glm::mix(a.p, b.p, t);
    ss.dist = d;
    ss.width = glm::mix(a.w, b.w, (float)t);
    ss.tilt = glm::mix(a.tilt, b.tilt, (float)t);
    out.push_back(ss);
  }
  for (size_t k = 0; k < out.size(); k++) {
    dvec3 a = out[k == 0 ? 0 : k - 1].pos, b = out[std::min(k + 1, out.size() - 1)].pos;
    if (closed && (k == 0 || k + 1 == out.size())) a = out[out.size() - 2].pos, b = out[1].pos;
    out[k].tangent = glm::length(b - a) > 1e-9 ? glm::normalize(b - a) : dvec3(0, 0, -1);
  }
  // 3. up vectors: a parallel-transport frame.
  // Ported from Godot scene/resources/curve.cpp Curve3D::_bake (MIT, Copyright (c) 2014-present Godot Engine
  // contributors, (c) 2007-2014 Juan Linietsky, Ariel Manzur): Dougan's parallel transport frame, and for closed
  // curves the twist spread evenly so both ends meet.
  dvec3 f0 = out[0].tangent;
  dvec3 up = std::abs(glm::dot(f0, dvec3(0, 1, 0))) > 1.0 - 1e-6 ? dvec3(1, 0, 0) : dvec3(0, 1, 0);
  up = glm::normalize(up - f0 * glm::dot(up, f0));
  out[0].up = up;
  for (size_t k = 1; k < out.size(); k++) {
    dquat r = glm::rotation(out[k - 1].tangent, out[k].tangent);
    up = glm::normalize(r * up);
    up = glm::normalize(up - out[k].tangent * glm::dot(up, out[k].tangent));
    out[k].up = up;
  }
  if (closed && out.size() > 2) {
    dvec3 us = out.front().up, ue = out.back().up;
    double sign = glm::dot(glm::cross(ue, us), out.front().tangent) < 0 ? -1.0 : 1.0;
    double angle = sign * std::acos(std::clamp(glm::dot(ue, us), -1.0, 1.0));
    for (size_t k = 1; k < out.size(); k++) {
      double a = angle * double(k) / double(out.size() - 1);
      out[k].up = glm::angleAxis(a, out[k].tangent) * out[k].up;
    }
  }
}

// ---- runtime --------------------------------------------------------------------------------------------------------
struct SplineRt {
  struct Chunk {
    u32 mesh = 0, inst = 0, count = 0;
    dvec3 origin{0};
    vec3 center{0};
    float radius = 0;
    ShapePtr shape;
    BodyId body = NO_BODY;
  };
  bool dirty = true, shapeDirty = false;
  double shapeAt = 0;
  std::vector<RibbonSample> samples;   // frame-local
  std::vector<Chunk> chunks;
  u32 frame = 0;                       // the terrain entity (0: world space)
  WorldXf frameXf;
  dvec3 lastPos{1e300};
  dquat lastRot{1, 0, 0, 0};
  ModelRef model;
  u32 physGen = 0;
  int selected = -1;                   // editor: the selected point
  u64 shaperKey = 0;
  void freeChunks() {
    for (auto& c : chunks) {
      if (c.mesh) wrDestroyMesh(c.mesh);
      if (c.inst) wrDestroyInstances(c.inst);
      if (c.body != NO_BODY && physics().ready() && physics().generation() == physGen) physics().remove(c.body);
    }
    chunks.clear();
  }
};

static std::unordered_set<Spline*>& splines() {
  static std::unordered_set<Spline*> s;
  return s;
}

static Entity* terrainAbove(const Scene& sc, const Entity* e) {
  for (const Entity* p = e; p; p = sc.get(p->parent))
    if (p->get<Terrain>()) return const_cast<Entity*>(p);
  return nullptr;
}

Spline::Spline() = default;
Spline::~Spline() {
  splines().erase(this);
  if (rt) {
    if (!engine().server) rt->freeChunks();
    delete rt;
  }
}
void Spline::onAdd(Scene&) {
  if (!rt) rt = new SplineRt();
  splines().insert(this);
}
static void dropShaper(Scene& sc, Spline& s) {
  if (!s.rt || !s.rt->frame) return;
  if (Entity* t = sc.get(s.rt->frame))
    if (Terrain* ter = t->get<Terrain>(); ter && ter->rt) ter->rt->setShaper(s.rt->shaperKey, nullptr);
}
void Spline::onRemove(Scene& sc) {
  splines().erase(this);
  if (!rt) return;
  dropShaper(sc, *this);
  if (!engine().server) rt->freeChunks();
}
void Spline::onEdited(Scene&, const Field&) { changed(); }
void Spline::changed() {
  if (rt) rt->dirty = true;
}
void Spline::save(json& j) const {
  json a = json::array();
  for (auto& p : points) {
    json o = {{"p", {p.pos.x, p.pos.y, p.pos.z}}};
    if (glm::length(p.handle) > 0) o["h"] = {p.handle.x, p.handle.y, p.handle.z};
    if (p.width != 1) o["w"] = p.width;
    if (p.tilt != 0) o["t"] = p.tilt;
    a.push_back(o);
  }
  j["points"] = a;
}
void Spline::load(Scene&, const json& j) {
  if (!j.contains("points")) return;
  std::vector<SplinePoint> np;
  for (auto& o : j["points"]) {
    SplinePoint p;
    if (o.contains("p")) p.pos = dvec3(o["p"][0].get<double>(), o["p"][1].get<double>(), o["p"][2].get<double>());
    if (o.contains("h")) p.handle = dvec3(o["h"][0].get<double>(), o["h"][1].get<double>(), o["h"][2].get<double>());
    p.width = o.value("w", 1.0f);
    p.tilt = o.value("t", 0.0f);
    np.push_back(p);
  }
  bool same = np.size() == points.size();
  for (size_t i = 0; same && i < np.size(); i++)
    same = np[i].pos == points[i].pos && np[i].handle == points[i].handle && np[i].width == points[i].width && np[i].tilt == points[i].tilt;
  if (!same) {
    points = np;
    changed();
  }
}

static ProfileSpec specOf(const Spline& s) {
  ProfileSpec p;
  p.profile = s.profile;
  p.width = s.width;
  p.shoulder = s.profile == SplineProfile::River || s.profile == SplineProfile::Wall ? 0 : s.shoulder;
  p.thickness = s.thickness;
  p.uvTiling = s.uvTiling;
  p.lanes = s.lanes;
  p.repeat = s.repeat;
  p.spacing = s.repeatSpacing;
  p.offset = s.repeatOffset;
  p.both = s.repeatBothSides;
  return p;
}

// how far either side the ground is flattened, and the river channel
static void corridor(const Spline& s, float wScale, float& half, float& depth, double& lift) {
  float w = s.width * wScale * 0.5f;
  depth = 0;
  lift = 0;
  switch (s.profile) {
    case SplineProfile::River:
      half = w;
      depth = std::max(0.2f, s.depth) + 0.3f;
      lift = 0.3;   // banks a little above the water
      break;
    case SplineProfile::Rail: half = 1.9f + s.shoulder; break;
    case SplineProfile::Wall: half = w + 0.6f; break;
    default: half = w + s.shoulder + 0.4f; break;
  }
}

static void rebuild(Scene& sc, Spline& s) {
  SplineRt& R = *s.rt;
  R.dirty = false;
  Entity* e = s.entity;
  Entity* te = terrainAbove(sc, e);
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (R.frame && (!te || te->id != R.frame)) dropShaper(sc, s);   // moved to another terrain
  R.frame = te ? te->id : 0;
  R.frameXf = te ? sc.world(te) : WorldXf{};
  R.shaperKey = hashCombine(0x5711e5ULL, e->id);
  WorldXf ex = sc.world(e);
  auto toFrame = [&](dvec3 p) { return R.frameXf.toLocal(ex.toWorld(p)); };
  dquat rotToFrame = glm::inverse(R.frameXf.rot) * ex.rot;
  std::vector<SplineSample> b;
  s.bake(b, std::max(0.25f, s.resolution));
  s.length = b.empty() ? 0.0f : (float)b.back().dist;
  R.samples.clear();
  for (auto& x : b) {
    RibbonSample r;
    r.pos = toFrame(x.pos);
    r.tangent = glm::normalize(rotToFrame * x.tangent);
    r.dist = x.dist;
    r.width = x.width;
    dvec3 up = rotToFrame * x.up;
    if (s.upMode == SplineUp::Terrain) up = ter ? ter->rt->upAt(r.pos) : dvec3(0, 1, 0);
    if (s.drape && ter) r.pos = ter->rt->groundBelow(r.pos);
    r.pos += up * (double)s.heightOffset;
    r.right = glm::cross(r.tangent, up);
    if (glm::length(r.right) < 1e-9) r.right = glm::cross(r.tangent, dvec3(1, 0, 0));
    r.right = glm::normalize(r.right);
    r.up = glm::normalize(glm::cross(r.right, r.tangent));
    if (x.tilt != 0) {   // banking
      dquat q = glm::angleAxis(glm::radians((double)x.tilt), r.tangent);
      r.right = q * r.right;
      r.up = q * r.up;
    }
    R.samples.push_back(r);
  }
  // meshes, in pieces of ~120 m
  if (!engine().server) {
    R.freeChunks();
    ProfileSpec spec = specOf(s);
    bool model = s.repeat == SplineRepeat::Model;
    if (model) {
      if (s.repeatModel.empty()) R.model.reset();
      else if (!R.model || R.model->path != s.repeatModel) R.model = assets().model(s.repeatModel);
    }
    size_t n = R.samples.size();
    size_t per = std::max<size_t>(8, (size_t)std::ceil(120.0 / std::max(0.25f, s.resolution)));
    for (size_t i0 = 0; n >= 2 && i0 + 1 < n; i0 += per) {
      size_t i1 = std::min(n - 1, i0 + per);
      SplineRt::Chunk c;
      c.origin = R.samples[i0].pos;
      WMesh m;
      extrudeProfile(R.samples, i0, i1, spec, c.origin, m);
      std::vector<WInstance> inst;
      double to = i1 == n - 1 ? R.samples[i1].dist + 1e-3 : R.samples[i1].dist;
      addRepeats(R.samples, spec, R.samples[i0].dist, to, c.origin, m, model ? &inst : nullptr);
      if (!m.empty()) {
        c.mesh = wrCreateMesh(m);
        c.center = (m.bmin + m.bmax) * 0.5f;
        c.radius = glm::length(m.bmax - m.bmin) * 0.5f + 1;
        if (s.collide) {
          MeshData md;   // the same triangles as a physics mesh
          for (auto& v : m.v) md.verts.push_back({v.pos.x, v.pos.y, v.pos.z, v.normal, 1, 255, 0, 0});
          md.indices = m.i;
          md.solidIndexCount = (u32)m.i.size();
          md.bmin = m.bmin, md.bmax = m.bmax;
          c.shape = makeMeshShape(md);
        }
      }
      if (!inst.empty()) {
        c.inst = wrCreateInstances(inst.data(), inst.size());
        c.count = (u32)inst.size();
        if (!c.mesh) {
          vec3 mn(1e30f), mx(-1e30f);
          for (auto& w : inst) mn = glm::min(mn, vec3(w.posScale)), mx = glm::max(mx, vec3(w.posScale));
          c.center = (mn + mx) * 0.5f;
          c.radius = glm::length(mx - mn) * 0.5f + 10;
        }
      }
      R.chunks.push_back(c);
    }
  }
  R.shapeDirty = true;
}

static void applyShaper(Scene& sc, Spline& s) {
  SplineRt& R = *s.rt;
  R.shapeDirty = false;
  Entity* te = sc.get(R.frame);
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter || !ter->rt) return;
  if (s.conform != SplineConform::Shape || s.drape || s.profile == SplineProfile::None || R.samples.size() < 2) {
    ter->rt->setShaper(R.shaperKey, nullptr);
    return;
  }
  auto sh = std::make_shared<PolylineShaper>();
  const PlanetGen& gen = ter->rt->gen();
  sh->plane = gen.flat();
  sh->closed = false;
  double R0 = ter->rt->params().radius;
  float maxDelta = 0;
  size_t stride = std::max<size_t>(1, (size_t)std::round(4.0 / std::max(0.25f, s.resolution)));   // a point every ~4 m
  for (size_t i = 0; i < R.samples.size(); i += stride) {
    const RibbonSample& r = R.samples[std::min(i, R.samples.size() - 1)];
    PolylineShaper::Pt p;
    dvec3 ground = r.pos - r.up * (double)s.heightOffset;
    p.q = sh->plane ? dvec3(ground.x, 0, ground.z) : glm::normalize(ground) * R0;
    double lift;
    corridor(s, r.width, p.half, p.depth, lift);
    p.h = gen.altitude(ground) + lift;
    p.fall = std::max(1.0f, s.falloff);
    sh->pts.push_back(p);
    double hg = sh->plane ? gen.heightAt(p.q) : gen.height(glm::normalize(p.q));
    maxDelta = std::max(maxDelta, (float)std::abs(p.h - hg) + p.depth);
    if (i + stride >= R.samples.size() && i != R.samples.size() - 1) i = R.samples.size() - 1 - stride;   // keep the end point
  }
  sh->maxDelta = maxDelta + gen.params().warp * 22.0f + gen.params().detailHeight * 2 + 2;
  sh->build();
  ter->rt->setShaper(R.shaperKey, sh);
}

void Spline::update(Scene& sc, double) {
  if (!rt) onAdd(sc);
  if (!entity) return;
  SplineRt& R = *rt;
  WorldXf ex = sc.world(entity);
  Entity* te = terrainAbove(sc, entity);
  WorldXf fx = te ? sc.world(te) : WorldXf{};
  // moved relative to its terrain (gizmo, code): rebuild
  dvec3 relPos = fx.toLocal(ex.pos);
  dquat relRot = glm::inverse(fx.rot) * ex.rot;
  if (glm::distance(relPos, R.lastPos) > 1e-6 || std::abs(glm::dot(relRot, R.lastRot)) < 1 - 1e-12) R.dirty = true;
  R.lastPos = relPos, R.lastRot = relRot;
  R.frameXf = fx;
  if (R.dirty) rebuild(sc, *this);
  double now = nowSeconds();
  if (R.shapeDirty && now - R.shapeAt > 0.25 && !ImGuizmo::IsUsingAny()) {   // not every frame of a drag
    R.shapeAt = now;
    applyShaper(sc, *this);
  }
  // colliders (play mode, in the active frame)
  if (R.physGen != physics().generation()) {
    for (auto& c : R.chunks) c.body = NO_BODY;
    R.physGen = physics().generation();
  }
  bool phys = collide && sc.playing && physics().ready() && R.frame && sc.activeFrame == R.frame;
  for (auto& c : R.chunks) {
    if (phys && c.shape && c.body == NO_BODY) {
      BodyDesc d;
      d.shape = c.shape;
      d.pos = c.origin;
      d.motion = Motion::Static;
      d.friction = 0.9f;
      d.user = entity->id;
      c.body = physics().add(d);
    } else if (!phys && c.body != NO_BODY) {
      if (physics().ready()) physics().remove(c.body);
      c.body = NO_BODY;
    }
  }
}

// ---- drawing --------------------------------------------------------------------------------------------------------
static void splineSource(const Camera& cam, std::vector<WBatch>& out) {
  for (Spline* s : splines()) {
    if (!s->rt || !s->entity || !s->entity->enabled) continue;
    SplineRt& R = *s->rt;
    for (auto& c : R.chunks) {
      dvec3 w = R.frameXf.toWorld(c.origin);
      if (glm::distance(cam.pos, w + R.frameXf.rot * dvec3(c.center)) - c.radius > 6000) continue;
      WBatch b;
      b.origin = w;
      b.rot = R.frameXf.rot;
      b.center = c.center;
      b.radius = c.radius;
      b.shadows = s->castShadows;
      b.depthPull = s->profile == SplineProfile::River ? 0.0008f : 0.0015f;
      if (s->profile == SplineProfile::River) {   // the water ribbon goes to the water pass (render_water.cpp)
        b.water = true;
        b.waterFlow = s->flowSpeed;
        b.waterWidth = s->width;
        b.waterTiling = std::max(0.01f, s->uvTiling);
      }
      b.entity = s->entity->id;
      dvec3 po = c.origin;
      for (int i = 0; i < 3; i++) po[i] -= std::floor(po[i] / 4096.0) * 4096.0;
      b.phaseOrigin = vec3(po);
      if (c.mesh) {
        b.mesh = c.mesh;
        out.push_back(b);
      }
      if (c.inst && R.model && R.model->ready()) {
        WBatch m = b;
        m.mesh = 0;
        m.model = R.model.get();
        m.instances = c.inst;
        m.water = false;
        m.count = c.count;
        m.depthPull = 0;
        out.push_back(m);
      }
    }
  }
}

// ---- baking into terrain edits ----------------------------------------------------------------------------------------
int splineBakeEdits(Scene& sc, Entity& e) {
  Spline* s = e.get<Spline>();
  if (!s || !s->rt) return -1;
  if (s->rt->dirty) rebuild(sc, *s);
  Entity* te = sc.get(s->rt->frame);
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter || !ter->rt || s->rt->samples.size() < 2) return -1;
  PlanetTerrain& pt = *ter->rt;
  int n = 0;
  float half, depth;
  double lift;
  corridor(*s, 1, half, depth, lift);
  double step = std::max(0.75, half * 0.6);
  double total = s->rt->samples.back().dist;
  for (double d = 0; d <= total + 1e-6; d += step) {
    RibbonSample r = ribbonAt(s->rt->samples, d);
    corridor(*s, r.width, half, depth, lift);
    dvec3 up = pt.upAt(r.pos);
    dvec3 g = r.pos - up * (double)s->heightOffset + up * lift - up * (double)depth;
    double surface = glm::dot(pt.groundBelow(g) - g, up);   // > 0: terrain above the road (cut), < 0: below (fill)
    float rad = half;
    SdfEdit cut;
    cut.kind = EditKind::Dig;
    cut.shape = BrushShape::Cylinder;
    cut.radius = rad;
    cut.normal = vec3(up);
    for (double k = 0; k * 2 * rad < surface + 0.5; k++) {   // cylinders stacked up through the hill
      cut.center = g + up * (rad + 2 * rad * k);
      pt.edit(cut), n++;
    }
    SdfEdit fill = cut;
    fill.kind = EditKind::Add;
    fill.material = MAT_SOIL;
    for (double k = 0; k * 2 * rad < -surface + 0.5; k++) {   // and down to the ground under an embankment
      fill.center = g - up * (rad + 2 * rad * k);
      pt.edit(fill), n++;
    }
    SdfEdit flat;
    flat.kind = EditKind::Flatten;
    flat.shape = BrushShape::Sphere;
    flat.radius = rad + s->falloff * 0.5f;
    flat.strength = 1;
    flat.normal = vec3(up);
    flat.center = g;
    flat.material = MAT_SOIL;
    pt.edit(flat), n++;
  }
  s->conform = SplineConform::None;   // the ground is in the edit log now
  s->changed();
  return n;
}

// ---- editor: viewport tool and panel --------------------------------------------------------------------------------
static Spline* selectedSpline(Entity** out = nullptr) {
  Entity* e = engine().scene.get(editorSelection());
  Spline* s = e ? e->get<Spline>() : nullptr;
  if (out) *out = e;
  return s;
}

static bool splineTool(const ViewportInfo& vi) {
  Engine& en = engine();
  Scene& sc = en.scene;
  Entity* e = nullptr;
  Spline* s = selectedSpline(&e);
  if (!s || !s->rt || !vi.cam) return false;
  SplineRt& R = *s->rt;
  WorldXf ex = sc.world(e);
  const Camera& cam = *vi.cam;
  // the curve and its points
  std::vector<dvec3> line;
  for (auto& r : R.samples) line.push_back(R.frameXf.toWorld(r.pos));
  renderer().polyline(line, vec4(1, 0.75f, 0.2f, 1), false);
  mat4 VP = vi.proj * vi.view;
  auto toScreen = [&](dvec3 w, vec2& out) {
    vec4 c = VP * vec4(vec3(w - cam.pos), 1);
    if (c.w <= 0.01f) return false;
    vec2 ndc = vec2(c) / c.w;
    out = vi.min + vec2((ndc.x * 0.5f + 0.5f) * vi.size.x, (0.5f - ndc.y * 0.5f) * vi.size.y);
    return true;
  };
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 mouse = ImGui::GetMousePos();
  int hover = -1;
  float best = 12;
  for (size_t i = 0; i < s->points.size(); i++) {
    dvec3 w = ex.toWorld(s->points[i].pos);
    vec2 p;
    if (!toScreen(w, p)) continue;
    bool sel = (int)i == R.selected;
    dl->AddCircleFilled(ImVec2(p.x, p.y), sel ? 7.0f : 5.0f, sel ? IM_COL32(255, 200, 60, 255) : IM_COL32(255, 255, 255, 220));
    dl->AddCircle(ImVec2(p.x, p.y), sel ? 7.0f : 5.0f, IM_COL32(0, 0, 0, 200));
    float d = glm::distance(p, vec2(mouse.x, mouse.y));
    if (d < best) best = d, hover = (int)i;
  }
  bool used = false;
  Input& in = en.input;
  // the selected point's gizmo
  if (R.selected >= 0 && R.selected < (int)s->points.size()) {
    dvec3 w = ex.toWorld(s->points[R.selected].pos);
    mat4 model = glm::translate(mat4(1), vec3(w - cam.pos));
    mat4 view = vi.view, proj = vi.proj;
    ImGuizmo::PushID(0x5911);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(vi.min.x, vi.min.y, vi.size.x, vi.size.y);
    static bool was = false;
    if (ImGuizmo::Manipulate(&view[0][0], &proj[0][0], ImGuizmo::TRANSLATE, ImGuizmo::WORLD, &model[0][0])) {
      if (!was) editorPushUndo("spline point");
      s->points[R.selected].pos = ex.toLocal(cam.pos + dvec3(vec3(model[3])));
      s->changed();
    }
    was = ImGuizmo::IsUsing();
    used |= ImGuizmo::IsOver() || ImGuizmo::IsUsing();
    ImGuizmo::PopID();
  }
  if (!vi.hovered || used) return used;
  if (hover >= 0 && in.mousePressed(SDL_BUTTON_LEFT)) {
    R.selected = hover;
    return true;
  }
  // shift+click on the ground: a new point after the selected one (or at the end)
  if (in.mousePressed(SDL_BUTTON_LEFT) && (in.down(SDL_SCANCODE_LSHIFT) || in.down(SDL_SCANCODE_RSHIFT))) {
    vec2 uv((mouse.x - vi.min.x) / std::max(1.0f, vi.size.x), (mouse.y - vi.min.y) / std::max(1.0f, vi.size.y));
    dvec3 o, d, hit, nrm;
    u32 id = 0;
    if (en.pickRay(cam, vec2(uv.x * 2 - 1, 1 - uv.y * 2), o, d) && en.raycastWorld(o, d, 1e6, hit, nrm, id)) {
      editorPushUndo("spline point");
      SplinePoint p;
      p.pos = ex.toLocal(hit);
      int at = R.selected >= 0 ? R.selected + 1 : (int)s->points.size();
      s->points.insert(s->points.begin() + at, p);
      R.selected = at;
      s->changed();
      return true;
    }
  }
  if (R.selected >= 0 && R.selected < (int)s->points.size() && in.pressed(SDL_SCANCODE_DELETE) && !ImGui::GetIO().WantTextInput) {
    editorPushUndo("spline point");
    s->points.erase(s->points.begin() + R.selected);
    R.selected = std::min(R.selected, (int)s->points.size() - 1);
    s->changed();
  }
  return used;
}

static void splinePanel() {
  Entity* e = nullptr;
  Spline* s = selectedSpline(&e);
  if (!s) {
    ImGui::TextWrapped("Select an entity with a Spline (or make one: spline.new road|river|rail|path|wall).");
    if (ImGui::Button("New road")) runCommand("spline.new road");
    ImGui::SameLine();
    if (ImGui::Button("New river")) runCommand("spline.new river");
    ImGui::SameLine();
    if (ImGui::Button("New railway")) runCommand("spline.new rail");
    return;
  }
  ImGui::Text("%s: %d points, %.1f m", e->name.c_str(), (int)s->points.size(), s->length);
  ImGui::TextDisabled("Click a point to select it, drag its gizmo; Shift+click the ground adds a point; Del removes it.");
  int& sel = s->rt->selected;
  if (ImGui::BeginTable("pts", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 200))) {
    for (int i = 0; i < (int)s->points.size(); i++) {
      SplinePoint& p = s->points[i];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(strf("%d", i).c_str(), sel == i)) sel = i;
      ImGui::TableNextColumn();
      double v[3] = {p.pos.x, p.pos.y, p.pos.z};
      ImGui::SetNextItemWidth(-1);
      if (ImGui::DragScalarN(strf("##p%d", i).c_str(), ImGuiDataType_Double, v, 3, 0.1f)) p.pos = dvec3(v[0], v[1], v[2]), s->changed();
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(60);
      if (ImGui::DragFloat(strf("w##%d", i).c_str(), &p.width, 0.01f, 0.1f, 5)) s->changed();
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(60);
      if (ImGui::DragFloat(strf("tilt##%d", i).c_str(), &p.tilt, 0.2f, -45, 45)) s->changed();
    }
    ImGui::EndTable();
  }
  if (ImGui::Button("Snap points to ground")) runCommand(strf("spline.snap %u", e->id));
  ImGui::SameLine();
  if (ImGui::Button("Reverse")) {
    editorPushUndo("spline reverse");
    std::reverse(s->points.begin(), s->points.end());
    s->changed();
  }
  ImGui::SameLine();
  if (ImGui::Button("Bake into terrain edits")) runCommand(strf("spline.bake %u", e->id));
  ImGui::TextDisabled("Bake writes flatten/cut/fill edits into the terrain's edit log (saved, networked) and turns live shaping off.");
}

// ---- registration ---------------------------------------------------------------------------------------------------
static Entity* focusTerrainFor(Scene& sc) {
  Engine& en = engine();
  Entity* t = sc.get(en.focusPlanet());
  if (t && t->get<Terrain>()) return t;
  for (auto& [id, ent] : sc.entities())
    if (ent->get<Terrain>()) return ent.get();
  return nullptr;
}
static Entity* entityArg(Scene& sc, const std::vector<std::string>& a, size_t i) {
  if (a.size() <= i) return sc.get(editorSelection());
  const std::string& s = a[i];
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

void registerSplines() {
  ComponentType t;
  t.name = "Spline";
  t.category = "World";
  t.help = "A curve that makes a road, river, railway, path or wall, repeats props along itself and shapes the terrain";
  t.make = [] { return std::make_unique<Spline>(); };
  const char* G = "Profile", *C = "Terrain", *Rp = "Repeat";
  t.fields = {
      enumField(KFIELD(Spline, type, FieldType::Enum), {"Catmull-Rom", "Bezier", "Linear"}),
      KFIELD(Spline, closed, FieldType::Bool),
      enumField(KFIELD(Spline, upMode, FieldType::Enum), {"Terrain up", "Parallel transport"}),
      KFIELD(Spline, resolution, FieldType::Float, 0.25f, 20, "metres between baked samples"),
      inGroup(enumField(KFIELD(Spline, profile, FieldType::Enum), {"None", "Road", "Dirt road", "Path", "River", "Railway", "Wall"}), G),
      inGroup(KFIELD(Spline, width, FieldType::Float, 0.2f, 60, "metres (road: the paved part)"), G),
      inGroup(KFIELD(Spline, lanes, FieldType::Int, 0, 8, "lane markings"), G),
      inGroup(KFIELD(Spline, shoulder, FieldType::Float, 0, 10), G),
      inGroup(KFIELD(Spline, thickness, FieldType::Float, 0.05f, 10, "how far the sides reach down (wall: its height / 3)"), G),
      inGroup(KFIELD(Spline, uvTiling, FieldType::Float, 0.1f, 100, "metres per texture repeat along"), G),
      inGroup(KFIELD(Spline, heightOffset, FieldType::Float, -2, 2, "metres above the shaped ground"), G),
      inGroup(KFIELD(Spline, drape, FieldType::Bool, 0, 0, "follow the terrain's surface (no shaping)"), G),
      inGroup(KFIELD(Spline, castShadows, FieldType::Bool), G),
      inGroup(KFIELD(Spline, collide, FieldType::Bool, 0, 0, "a physics mesh (bridges)"), G),
      inGroup(enumField(KFIELD(Spline, conform, FieldType::Enum), {"None", "Shape the terrain (live)"}), C),
      inGroup(KFIELD(Spline, falloff, FieldType::Float, 0, 60, "metres of blend back into the terrain"), C),
      inGroup(KFIELD(Spline, depth, FieldType::Float, 0, 20, "river channel depth"), C),
      inGroup(KFIELD(Spline, flowSpeed, FieldType::Float, 0, 10, "river: how fast the water runs (m/s)"), C),
      inGroup(enumField(KFIELD(Spline, repeat, FieldType::Enum), {"None", "Posts", "Fence", "Power poles", "Guard rail", "Model"}), Rp),
      inGroup(KFIELD(Spline, repeatModel, FieldType::String, 0, 0, "glTF path"), Rp),
      inGroup(KFIELD(Spline, repeatSpacing, FieldType::Float, 0.5f, 200), Rp),
      inGroup(KFIELD(Spline, repeatOffset, FieldType::Float, -20, 20, "metres beyond the edge"), Rp),
      inGroup(KFIELD(Spline, repeatBothSides, FieldType::Bool), Rp),
      inGroup(KFIELD(Spline, length, FieldType::Float, 0, 0, "read-only"), "Stats"),
  };
  registerComponentType(t);
  wrAddSource(splineSource);
  editorAddViewportTool(splineTool);
  editorAddPanel("Splines", splinePanel);

  registerCommand("spline.new", "spline.new [road|dirt|path|river|rail|wall] [length m]: a spline on the terrain in view, from where the camera looks",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    std::string kind = a.size() > 1 ? a[1] : "road";
                    double len = a.size() > 2 ? std::stod(a[2]) : 120.0;
                    Entity* te = focusTerrainFor(sc);
                    if (!te) return fail("no terrain");
                    Terrain* ter = te->get<Terrain>();
                    WorldXf xf = sc.world(te);
                    dvec3 o = xf.toLocal(en.editorCam.pos), d = glm::inverse(xf.rot) * en.editorCam.forward(), hit;
                    if (!ter->rt->raycast(o, d, 5000, hit)) hit = ter->rt->groundBelow(o + d * 30.0);
                    dvec3 up = ter->rt->upAt(hit);
                    dvec3 fw = glm::normalize(d - up * glm::dot(d, up));
                    dvec3 rt = glm::normalize(glm::cross(fw, up));
                    editorPushUndo("spline.new");
                    Entity* e = sc.create(kind == "river" ? "River" : kind == "rail" ? "Railway" : kind == "wall" ? "Wall" : kind == "path" ? "Path" : "Road", te->id);
                    Spline* s = sc.add<Spline>(e);
                    if (kind == "river") s->profile = SplineProfile::River, s->width = 9, s->depth = 2.5f, s->falloff = 8, s->shoulder = 0;
                    else if (kind == "rail") s->profile = SplineProfile::Rail, s->shoulder = 0.5f, s->repeat = SplineRepeat::PowerPoles, s->repeatSpacing = 50, s->repeatOffset = 3;
                    else if (kind == "dirt") s->profile = SplineProfile::DirtRoad, s->width = 4, s->lanes = 0, s->repeat = SplineRepeat::Fence, s->repeatSpacing = 3, s->repeatOffset = 1.5f, s->repeatBothSides = true;
                    else if (kind == "path") s->profile = SplineProfile::Path, s->width = 1.6f, s->shoulder = 0.2f, s->thickness = 0.2f, s->falloff = 2;
                    else if (kind == "wall") s->profile = SplineProfile::Wall, s->width = 0.8f, s->thickness = 0.6f, s->conform = SplineConform::None;
                    else s->repeat = SplineRepeat::GuardRail, s->repeatSpacing = 4, s->repeatOffset = 0.3f;
                    // a gentle S along the ground ahead
                    int n = 5;
                    for (int i = 0; i < n; i++) {
                      double f = double(i) / (n - 1);
                      dvec3 p = hit + fw * (f * len) + rt * (std::sin(f * PI * 2) * len * 0.12);
                      SplinePoint sp;
                      sp.pos = ter->rt->groundBelow(p);
                      s->points.push_back(sp);
                    }
                    s->changed();
                    editorSelection() = e->id;
                    return json{{"id", e->id}, {"name", e->name}, {"points", n}};
                  });
  registerCommand("spline.add", "spline.add <entity> x y z: a point at the end (entity-local; snapped to the ground if y is 'g')", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = entityArg(sc, a, 1);
    Spline* s = e ? e->get<Spline>() : nullptr;
    if (!s || a.size() < 5) return fail("spline.add <entity> x y z");
    SplinePoint p;
    p.pos = dvec3(std::stod(a[2]), a[3] == "g" ? 0.0 : std::stod(a[3]), std::stod(a[4]));
    if (a[3] == "g")
      if (Entity* te = terrainAbove(sc, e)) p.pos.y = te->get<Terrain>()->rt->groundBelow(p.pos).y;
    s->points.push_back(p);
    s->changed();
    return json{{"points", s->points.size()}};
  });
  registerCommand("spline.snap", "spline.snap [entity]: put every point on the ground", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = entityArg(sc, a, 1);
    Spline* s = e ? e->get<Spline>() : nullptr;
    Entity* te = e ? terrainAbove(sc, e) : nullptr;
    if (!s || !te) return fail("spline.snap <entity on a terrain>");
    editorPushUndo("spline.snap");
    WorldXf ex = sc.world(e), tx = sc.world(te);
    for (auto& p : s->points) p.pos = ex.toLocal(tx.toWorld(te->get<Terrain>()->rt->groundBelow(tx.toLocal(ex.toWorld(p.pos)))));
    s->changed();
    return json{{"points", s->points.size()}};
  });
  registerCommand("spline.bake", "spline.bake [entity]: flatten/cut/fill the terrain along the spline as terrain edits (permanent)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = entityArg(sc, a, 1);
    if (!e || !e->get<Spline>()) return fail("spline.bake <entity with a Spline>");
    editorPushUndo("spline.bake");
    int n = splineBakeEdits(sc, *e);
    if (n < 0) return fail("the spline is not on a terrain");
    return json{{"edits", n}};
  });
  registerCommand("spline.goto", "spline.goto <entity> [metres]: the editor camera there, looking along the spline; playing: the player, or "
                                 "the car they drive, on it facing along it",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    Entity* e = entityArg(sc, a, 1);
                    Spline* s = e ? e->get<Spline>() : nullptr;
                    if (!s || !s->rt) return fail("spline.goto <entity> [metres]");
                    if (s->rt->dirty) rebuild(sc, *s);
                    if (s->rt->samples.size() < 2) return fail("the spline has no length");
                    RibbonSample r = ribbonAt(s->rt->samples, a.size() > 2 ? std::stod(a[2]) : 0.0);
                    WorldXf fx = s->rt->frameXf;
                    dvec3 up = r.up, fw = glm::normalize(r.tangent - up * glm::dot(r.tangent, up));
                    if (en.playing() && !en.players.empty()) {
                      u32 pl = en.players[0].entity;
                      for (auto& [id, ce] : sc.entities())
                        if (Script* sc2 = ce->get<Script>(); sc2 && sc2->behaviour == "Car" && pl && sc2->props.value("driver", 0u) == pl)
                          if (Vehicle* v = ce->get<Vehicle>()) {
                            dvec3 p = r.pos + up * (double)(v->d.suspMax + v->d.wheelRadius - v->d.wheelY + 0.3f);
                            dquat q = glm::quatLookAt(fw, up);
                            ce->pos = p, ce->rot = q;
                            if (v->body != NO_BODY) physics().setTransform(v->body, p, q), physics().setVelocity(v->body, vec3(0));
                            return json{{"car", id}, {"pos", {p.x, p.y, p.z}}};
                          }
                      if (Character* c = en.character(pl, false)) {
                        c->setPosition(r.pos + up * 1.2);
                        c->setVelocity(vec3(0));
                        if (Entity* pe = sc.get(pl)) pe->pos = r.pos + up * 1.2;
                        return json{{"player", pl}};
                      }
                    }
                    en.editorCam.pos = fx.toWorld(r.pos + up * 5.0 - fw * 14.0);
                    en.editorCam.rot = glm::quatLookAt(glm::normalize(fx.rot * (fw * 30.0 - up * 5.0)), fx.rot * up);
                    if (Entity* te = sc.get(s->rt->frame))
                      for (auto& [id, sp] : sc.entities())
                        if (sp->get<SpawnPoint>() && sp->parent == te->id) sp->pos = r.pos + fw * 4.0;   // play starts here
                    return json{{"pos", {r.pos.x, r.pos.y, r.pos.z}}};
                  });
  registerCommand("spline.list", "spline.list: splines with their length, points and pieces", [](auto&) {
    json out = json::array();
    for (Spline* s : splines())
      if (s->entity && s->rt)
        out.push_back({{"id", s->entity->id}, {"name", s->entity->name}, {"points", s->points.size()}, {"length", s->length},
                       {"samples", s->rt->samples.size()}, {"pieces", s->rt->chunks.size()}});
    return out;
  });
}

}  // namespace kosmos
