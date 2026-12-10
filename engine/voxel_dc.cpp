// voxel_dc.cpp: dual contouring's vertex placement (Ju, Losasso, Schaefer & Warren 2002). The surface-nets mesher
// (voxel.cpp) puts one vertex per cell at the mean of the cell's edge crossings, which rounds every edge and corner.
// Dual contouring places it where the planes through those crossings (with the field's normals there: "Hermite data")
// meet best, in the least-squares sense: the minimiser of a quadric error function (QEF). Flat walls stay flat, carved
// corners and road edges stay sharp, and smooth ground stays smooth (its planes agree with the mean anyway).
// The solve is the classic one: A^T A accumulated from the normals, solved relative to the mass point with a truncated
// pseudo-inverse from a Jacobi SVD, so under-constrained directions (a flat wall has one plane) keep the mass point.
#include "voxel.h"

namespace kosmos {

// Ported from BinaryMeshFitting BinaryMeshFitting/qef_simd.h (MIT, Copyright (c) 2018 John "Lin20"; the QEF/SVD
// solver in it is Nick Gildea's public-domain qef_simd). Rewritten as scalar C++ (the original uses MSVC SSE unions).
namespace {
constexpr int SVD_SWEEPS = 5;
constexpr float PINV_THRESHOLD = 0.1f;   // relative to unit normals: drops directions fewer than ~0.1 planes pin down

void givensCoeffsSym(float app, float apq, float aqq, float& c, float& s) {
  if (apq == 0.0f) {
    c = 1.0f, s = 0.0f;
    return;
  }
  float tau = (aqq - app) / (2.0f * apq);
  float stt = std::sqrt(1.0f + tau * tau);
  float tn = 1.0f / (tau >= 0.0f ? tau + stt : tau - stt);
  c = 1.0f / std::sqrt(1.0f + tn * tn);
  s = tn * c;
}
void rotateXY(float& x, float& y, float c, float s) {
  float u = x, v = y;
  x = c * u - s * v;
  y = s * u + c * v;
}
void rotateQXY(float& x, float& y, float a, float c, float s) {
  float cc = c * c, ss = s * s, mx = 2.0f * c * s * a, u = x, v = y;
  x = cc * u - mx + ss * v;
  y = ss * u + mx + cc * v;
}
// one Jacobi rotation zeroing vtav[a][b] (upper triangle storage), accumulated into v
void svdRotate(float vtav[3][3], float v[3][3], int a, int b) {
  if (vtav[a][b] == 0.0f) return;
  float c, s;
  givensCoeffsSym(vtav[a][a], vtav[a][b], vtav[b][b], c, s);
  rotateQXY(vtav[a][a], vtav[b][b], vtav[a][b], c, s);
  rotateXY(vtav[0][3 - b], vtav[1 - a][2], c, s);
  vtav[a][b] = 0.0f;
  for (int r = 0; r < 3; r++) rotateXY(v[r][a], v[r][b], c, s);
}
float pinvDiag(float x) {
  if (std::abs(x) < PINV_THRESHOLD || std::abs(1.0f / x) < PINV_THRESHOLD) return 0.0f;
  return 1.0f / x;
}

struct Qef {
  float ata[3][3] = {};   // symmetric, upper triangle used
  vec3 atb{0}, pointSum{0};
  int n = 0;
  void add(vec3 p, vec3 nrm) {
    ata[0][0] += nrm.x * nrm.x, ata[0][1] += nrm.x * nrm.y, ata[0][2] += nrm.x * nrm.z;
    ata[1][1] += nrm.y * nrm.y, ata[1][2] += nrm.y * nrm.z, ata[2][2] += nrm.z * nrm.z;
    atb += nrm * glm::dot(nrm, p);
    pointSum += p;
    n++;
  }
  vec3 mulAta(vec3 x) const {
    return vec3(ata[0][0] * x.x + ata[0][1] * x.y + ata[0][2] * x.z, ata[0][1] * x.x + ata[1][1] * x.y + ata[1][2] * x.z,
                ata[0][2] * x.x + ata[1][2] * x.y + ata[2][2] * x.z);
  }
  vec3 solve() const {
    vec3 mass = pointSum / float(std::max(n, 1));
    vec3 b = atb - mulAta(mass);
    float vtav[3][3], v[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    memcpy(vtav, ata, sizeof vtav);
    for (int i = 0; i < SVD_SWEEPS; i++) {
      svdRotate(vtav, v, 0, 1);
      svdRotate(vtav, v, 0, 2);
      svdRotate(vtav, v, 1, 2);
    }
    float d[3] = {pinvDiag(vtav[0][0]), pinvDiag(vtav[1][1]), pinvDiag(vtav[2][2])};
    // x = V diag(d) V^T b
    vec3 x(0);
    for (int r = 0; r < 3; r++)
      for (int c = 0; c < 3; c++) {
        float m = 0;
        for (int k = 0; k < 3; k++) m += v[r][k] * d[k] * v[c][k];
        x[r] += m * b[c];
      }
    return x + mass;
  }
};
}  // namespace

vec3 qefCellVertex(const float c[8], const vec3 g[8], vec3 massPoint) {
  static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  Qef q;
  for (auto& e : edges) {
    int a = e[0], b = e[1];
    if ((c[a] < 0) == (c[b] < 0)) continue;
    float t = c[a] / (c[a] - c[b]);
    vec3 pa((a & 1), (a >> 1) & 1, (a >> 2) & 1), pb((b & 1), (b >> 1) & 1, (b >> 2) & 1);
    vec3 nrm = glm::mix(g[a], g[b], t);
    float l = glm::length(nrm);
    if (l < 1e-8f) continue;
    q.add(pa + t * (pb - pa), nrm / l);
  }
  if (q.n < 2) return massPoint;
  vec3 x = q.solve();
  if (!std::isfinite(x.x) || !std::isfinite(x.y) || !std::isfinite(x.z)) return massPoint;
  // a vertex far outside its cell folds the mesh: keep it in the cell (corners of the cell are fine: sharp corners)
  if (glm::any(glm::lessThan(x, vec3(-0.5f))) || glm::any(glm::greaterThan(x, vec3(1.5f)))) return massPoint;
  return glm::clamp(x, vec3(0.0f), vec3(1.0f));
}

}  // namespace kosmos
