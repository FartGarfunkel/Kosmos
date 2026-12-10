// twod_poly.cpp: 2D polygons for colliders and light occluders (twod.h). Convex parts of a concave outline: ear-clipping
// triangulation, then Hertel-Mehlhorn merging (drop diagonals while the merged piece stays convex and small enough for a
// Box2D polygon). Textbook algorithms, Kosmos's own code. Also the components' point lists (saved as [[x, y], ...]).
#include <algorithm>
#include <cmath>

#include "twod.h"

namespace kosmos {

namespace {
double cross(dvec2 a, dvec2 b) { return a.x * b.y - a.y * b.x; }
double area2(const std::vector<dvec2>& p) {
  double a = 0;
  for (size_t i = 0; i < p.size(); i++) a += cross(p[i], p[(i + 1) % p.size()]);
  return a;
}
// no near-duplicate neighbours, no straight-through points; counter-clockwise
std::vector<dvec2> clean(const std::vector<vec2>& in) {
  std::vector<dvec2> p;
  for (auto& v : in)
    if (p.empty() || glm::distance(p.back(), dvec2(v)) > 1e-4) p.push_back(dvec2(v));
  while (p.size() > 1 && glm::distance(p.front(), p.back()) <= 1e-4) p.pop_back();
  for (bool again = true; again && p.size() > 3;) {
    again = false;
    for (size_t i = 0; i < p.size() && p.size() > 3; i++) {
      dvec2 a = p[(i + p.size() - 1) % p.size()], b = p[i], c = p[(i + 1) % p.size()];
      if (std::abs(cross(b - a, c - b)) < 1e-9 * std::max(1.0, glm::length(b - a) * glm::length(c - b))) {
        p.erase(p.begin() + i);
        again = true;
        break;
      }
    }
  }
  if (p.size() >= 3 && area2(p) < 0) std::reverse(p.begin(), p.end());
  return p;
}
bool inTri(dvec2 p, dvec2 a, dvec2 b, dvec2 c) {
  return cross(b - a, p - a) >= -1e-12 && cross(c - b, p - b) >= -1e-12 && cross(a - c, p - c) >= -1e-12;
}
bool segCross(dvec2 a, dvec2 b, dvec2 c, dvec2 d) {   // proper crossing (touching ends do not count)
  double d1 = cross(b - a, c - a), d2 = cross(b - a, d - a), d3 = cross(d - c, a - c), d4 = cross(d - c, b - c);
  return ((d1 > 1e-12 && d2 < -1e-12) || (d1 < -1e-12 && d2 > 1e-12)) && ((d3 > 1e-12 && d4 < -1e-12) || (d3 < -1e-12 && d4 > 1e-12));
}
bool convex(const std::vector<int>& poly, const std::vector<dvec2>& p) {
  for (size_t i = 0; i < poly.size(); i++) {
    dvec2 a = p[poly[i]], b = p[poly[(i + 1) % poly.size()]], c = p[poly[(i + 2) % poly.size()]];
    if (cross(b - a, c - b) < -1e-10) return false;
  }
  return true;
}
}  // namespace

bool polygonSimple(const std::vector<vec2>& poly) {
  size_t n = poly.size();
  if (n < 3) return false;
  for (size_t i = 0; i < n; i++)
    for (size_t j = i + 1; j < n; j++) {
      if (j == i + 1 || (i == 0 && j == n - 1)) continue;   // neighbours share a point
      if (segCross(dvec2(poly[i]), dvec2(poly[(i + 1) % n]), dvec2(poly[j]), dvec2(poly[(j + 1) % n]))) return false;
    }
  return true;
}

std::vector<std::vector<vec2>> convexParts(const std::vector<vec2>& in, int maxVerts) {
  std::vector<std::vector<vec2>> out;
  std::vector<dvec2> p = clean(in);
  int n = (int)p.size();
  if (n < 3) return out;
  maxVerts = std::max(3, maxVerts);
  std::vector<int> all(n);
  for (int i = 0; i < n; i++) all[i] = i;
  std::vector<std::vector<int>> parts;
  if (n <= maxVerts && convex(all, p)) parts.push_back(all);
  else {
    // ear clipping
    std::vector<int> v = all;
    int guard = 0;
    while (v.size() > 3 && guard++ < 10000) {
      bool cut = false;
      for (size_t i = 0; i < v.size(); i++) {
        int a = v[(i + v.size() - 1) % v.size()], b = v[i], c = v[(i + 1) % v.size()];
        if (cross(p[b] - p[a], p[c] - p[b]) <= 1e-12) continue;   // reflex or flat: not an ear
        bool empty = true;
        for (int k : v)
          if (k != a && k != b && k != c && inTri(p[k], p[a], p[b], p[c])) {
            empty = false;
            break;
          }
        if (!empty) continue;
        parts.push_back({a, b, c});
        v.erase(v.begin() + i);
        cut = true;
        break;
      }
      if (!cut) break;   // (crossing edges: what is left is dropped)
    }
    if (v.size() == 3 && cross(p[v[1]] - p[v[0]], p[v[2]] - p[v[1]]) > 1e-12) parts.push_back(v);
    // Hertel-Mehlhorn: merge neighbours across a shared diagonal while convex and small enough
    for (bool merged = true; merged;) {
      merged = false;
      for (size_t i = 0; i < parts.size() && !merged; i++)
        for (size_t j = i + 1; j < parts.size() && !merged; j++) {
          auto& P = parts[i];
          auto& Q = parts[j];
          if ((int)(P.size() + Q.size()) - 2 > maxVerts) continue;
          for (size_t a = 0; a < P.size() && !merged; a++) {
            int u = P[a], w = P[(a + 1) % P.size()];
            for (size_t b = 0; b < Q.size(); b++) {
              if (Q[b] != w || Q[(b + 1) % Q.size()] != u) continue;
              std::vector<int> m;
              for (size_t k = 0; k < P.size(); k++) m.push_back(P[(a + 1 + k) % P.size()]);   // w .. u
              for (size_t k = 2; k < Q.size(); k++) m.push_back(Q[(b + k) % Q.size()]);      // after u .. before w
              if (convex(m, p)) {
                P = m;
                parts.erase(parts.begin() + j);
                merged = true;
              }
              break;
            }
          }
        }
    }
  }
  for (auto& part : parts) {
    std::vector<vec2> q;
    for (int k : part) q.push_back(vec2(p[k]));
    out.push_back(q);
  }
  return out;
}

std::vector<dvec2> colliderOutline(const Scene& sc, const Entity& e, const Collider2D& c) {
  WorldXf xf = sc.world(&e);
  vec2 k = glm::abs(vec2(e.scale.x, e.scale.y));
  std::vector<dvec2> o;
  auto at = [&](dvec2 local) { return dvec2(xf.toWorld(dvec3(dvec2(c.offset) + local, 0))); };
  switch (c.shape) {
    case Shape2D::Box: {
      dvec2 h = dvec2(c.size) * dvec2(k);
      for (dvec2 s : {dvec2(-1, -1), dvec2(1, -1), dvec2(1, 1), dvec2(-1, 1)}) o.push_back(at(h * s));
      break;
    }
    case Shape2D::Circle:
      for (int i = 0; i < 24; i++) o.push_back(at(dvec2(std::cos(TAU * i / 24), std::sin(TAU * i / 24)) * (double)(c.size.x * k.x)));
      break;
    case Shape2D::Capsule: {
      double r = c.size.x * k.x, hh = c.size.y * k.y;
      for (int i = 0; i <= 12; i++) o.push_back(at(dvec2(std::cos(PI * i / 12) * r, hh + std::sin(PI * i / 12) * r)));
      for (int i = 0; i <= 12; i++) o.push_back(at(dvec2(-std::cos(PI * i / 12) * r, -hh - std::sin(PI * i / 12) * r)));
      break;
    }
    case Shape2D::Polygon:
      for (auto& p : c.points) o.push_back(at(dvec2(p) * dvec2(e.scale.x, e.scale.y)));
      break;
  }
  return o;
}

std::vector<dvec2> occluderOutline(const Scene& sc, const Entity& e, const LightOccluder2D& oc, bool& closed) {
  closed = true;
  if (oc.useCollider) {
    const Collider2D* c = e.get<Collider2D>();
    return c ? colliderOutline(sc, e, *c) : std::vector<dvec2>{};
  }
  closed = oc.closed;
  WorldXf xf = sc.world(&e);
  std::vector<dvec2> o;
  for (auto& p : oc.points) o.push_back(dvec2(xf.toWorld(dvec3(dvec2(p) * dvec2(e.scale.x, e.scale.y), 0))));
  return o;
}

// ---- point lists in scene files: [[x, y], ...] -------------------------------------------------------------------------
namespace {
json savePoints(const std::vector<vec2>& ps) {
  json a = json::array();
  for (auto& p : ps) a.push_back({p.x, p.y});
  return a;
}
std::vector<vec2> loadPoints(const json& j) {
  std::vector<vec2> ps;
  if (j.is_array())
    for (auto& p : j)
      if (p.is_array() && p.size() >= 2 && p[0].is_number() && p[1].is_number()) ps.push_back(vec2(p[0].get<float>(), p[1].get<float>()));
  return ps;
}
}  // namespace

void Collider2D::save(json& j) const {
  if (!points.empty()) j["points"] = savePoints(points);
}
void Collider2D::load(Scene& sc, const json& j) {
  points = loadPoints(j.value("points", json()));
  onRemove(sc);   // (playing: the shape is made again)
}
void LightOccluder2D::save(json& j) const {
  if (!points.empty()) j["points"] = savePoints(points);
}
void LightOccluder2D::load(Scene&, const json& j) { points = loadPoints(j.value("points", json())); }
void LightOccluder2D::onEdited(Scene&, const Field& f) {
  if (f.name == "useCollider" && !useCollider && points.size() < 2) {   // a square to start from
    points = {vec2(-0.5f, -0.5f), vec2(0.5f, -0.5f), vec2(0.5f, 0.5f), vec2(-0.5f, 0.5f)};
    if (Collider2D* c = entity ? entity->get<Collider2D>() : nullptr; c && c->shape == Shape2D::Polygon && c->points.size() >= 3) points = c->points;
  }
}

}  // namespace kosmos
