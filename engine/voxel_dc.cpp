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
  int rank = 0;
  vec3 solve() {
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
    // independent planes: singular values well above the noise of nearly parallel normals
    float smax = std::max({std::abs(vtav[0][0]), std::abs(vtav[1][1]), std::abs(vtav[2][2])});
    rank = 0;
    for (int k = 0; k < 3; k++) rank += std::abs(vtav[k][k]) > std::max(0.25f, 0.12f * smax);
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

vec3 qefSolve(const vec3* p, const vec3* n, int count, vec3 massPoint, int* rank) {
  Qef q;
  for (int i = 0; i < count; i++) q.add(p[i], n[i]);
  if (rank) *rank = 1;
  if (q.n < 2) return massPoint;
  vec3 x = q.solve();
  if (rank) *rank = q.rank;
  if (!std::isfinite(x.x) || !std::isfinite(x.y) || !std::isfinite(x.z)) return massPoint;
  if (glm::any(glm::lessThan(x, vec3(-0.5f))) || glm::any(glm::greaterThan(x, vec3(1.5f)))) return massPoint;
  return glm::clamp(x, vec3(0.0f), vec3(1.0f));
}

vec3 qefCellVertex(const float c[8], const vec3 g[8], vec3 massPoint, int* rank) {
  if (rank) *rank = 1;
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
  if (rank) *rank = q.rank;
  if (!std::isfinite(x.x) || !std::isfinite(x.y) || !std::isfinite(x.z)) return massPoint;
  // a vertex far outside its cell folds the mesh: keep it in the cell (corners of the cell are fine: sharp corners)
  if (glm::any(glm::lessThan(x, vec3(-0.5f))) || glm::any(glm::greaterThan(x, vec3(1.5f)))) return massPoint;
  return glm::clamp(x, vec3(0.0f), vec3(1.0f));
}

// ---- sharp building grids ------------------------------------------------------------------------------------------
// Dual contouring of voxel occupancy (cells between voxel centres, crossings half way). The normal at a crossing is the
// exposed face's own axis where the surface is flat round it (the 3x3 voxels in its plane are exposed the same way),
// else the gradient of a blurred occupancy (a staircase reads as the slope it stands for, a sphere as round). So boxes
// keep crisp edges and corners, 45-degree staircases become planes, carved spheres and cylinders stay round.
void meshGridSharp(const u8* block, float voxel, MeshData& out) {
  out.clear();
  thread_local std::unique_ptr<VoxelSamples> blur;
  if (!blur) blur = std::make_unique<VoxelSamples>();
  gridSamples(block, voxel, true, *blur);
  auto solid = [&](int x, int y, int z) {
    x = std::clamp(x, -SPAD, CHUNK + 1), y = std::clamp(y, -SPAD, CHUNK + 1), z = std::clamp(z, -SPAD, CHUNK + 1);
    return block[VoxelSamples::idx(x, y, z)] != 0;
  };
  auto gradAt = [&](ivec3 p) {   // of the blurred field (points from solid to air)
    auto d = [&](int x, int y, int z) {
      return blur->at(std::clamp(x, -SPAD, CHUNK + 1), std::clamp(y, -SPAD, CHUNK + 1), std::clamp(z, -SPAD, CHUNK + 1));
    };
    return vec3(d(p.x + 1, p.y, p.z) - d(p.x - 1, p.y, p.z), d(p.x, p.y + 1, p.z) - d(p.x, p.y - 1, p.z), d(p.x, p.y, p.z + 1) - d(p.x, p.y, p.z - 1));
  };
  // the normal at the crossing between solid voxel s and empty voxel s + dir (dir along axis a)
  auto crossNormal = [&](ivec3 s, int a, int sgn) {
    int b = (a + 1) % 3, c = (a + 2) % 3;
    ivec3 dir(0), eb(0), ec(0);
    dir[a] = sgn, eb[b] = 1, ec[c] = 1;
    bool flat = true;
    for (int v = -1; v <= 1 && flat; v++)
      for (int u = -1; u <= 1 && flat; u++) {
        if (!u && !v) continue;
        ivec3 q = s + eb * u + ec * v, qa = q + dir;
        flat = solid(q.x, q.y, q.z) && !solid(qa.x, qa.y, qa.z);
      }
    vec3 axisN = vec3(dir);
    if (flat) return axisN;
    vec3 g = gradAt(s) + gradAt(s + dir);
    float l = glm::length(g);
    if (l < 1e-6f) return axisN;
    g /= l;
    return glm::dot(g, axisN) > 0.2f ? g : axisN;
  };
  constexpr int NC = CHUNK + 1;
  thread_local std::vector<int> cellVert;
  cellVert.assign(NC * NC * NC, -1);
  auto cidx = [](int x, int y, int z) { return ((z + 1) * NC + (y + 1)) * NC + (x + 1); };
  static const int kE[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  for (int z = -1; z < CHUNK; z++)
    for (int y = -1; y < CHUNK; y++)
      for (int x = -1; x < CHUNK; x++) {
        bool cs[8];
        int mask = 0;
        for (int i = 0; i < 8; i++) {
          cs[i] = solid(x + (i & 1), y + ((i >> 1) & 1), z + ((i >> 2) & 1));
          mask |= cs[i] << i;
        }
        if (mask == 0 || mask == 255) continue;
        vec3 ps[12], ns[12], mass(0), nsum(0);
        int n = 0;
        u8 mat = 0;
        for (auto& e : kE) {
          int ia = e[0], ib = e[1];
          if (cs[ia] == cs[ib]) continue;
          vec3 pa((ia & 1), (ia >> 1) & 1, (ia >> 2) & 1), pb((ib & 1), (ib >> 1) & 1, (ib >> 2) & 1);
          int s0 = cs[ia] ? ia : ib, s1 = cs[ia] ? ib : ia;
          ivec3 sv = ivec3(x, y, z) + ivec3(s0 & 1, (s0 >> 1) & 1, (s0 >> 2) & 1);
          ivec3 ev = ivec3(x, y, z) + ivec3(s1 & 1, (s1 >> 1) & 1, (s1 >> 2) & 1);
          ivec3 dv = ev - sv;
          int a = dv.x ? 0 : dv.y ? 1 : 2;
          ps[n] = (pa + pb) * 0.5f;
          ns[n] = crossNormal(sv, a, dv[a]);
          mass += ps[n];
          nsum += ns[n];
          if (!mat) mat = block[VoxelSamples::idx(sv.x, sv.y, sv.z)];
          n++;
        }
        mass /= float(n);
        int rank = 1;
        vec3 f = qefSolve(ps, ns, n, mass, &rank);
        vec3 nrm = glm::length(nsum) > 1e-6f ? glm::normalize(nsum) : vec3(0, 1, 0);
        // ambient occlusion: how open the blurred field is just outside the vertex
        vec3 sp = vec3(x, y, z) + f;
        ivec3 o = glm::clamp(ivec3(glm::round(sp + nrm * 1.5f)), ivec3(-SPAD), ivec3(CHUNK + 1));
        float open = saturate(blur->at(o.x, o.y, o.z) / (0.5f * voxel));
        float ao = saturate(0.45f + 0.55f * open);
        VoxelVertex v;
        vec3 pos = sp * voxel;
        v.x = pos.x, v.y = pos.y, v.z = pos.z;
        v.normal = packNormal(nrm);
        v.mat = mat;
        v.ao = (u8)(ao * 255);
        v.flags = rank >= 2 ? 6 : 2;
        v.pad = 0;
        cellVert[cidx(x, y, z)] = (int)out.verts.size();
        out.verts.push_back(v);
        out.bmin = glm::min(out.bmin, pos);
        out.bmax = glm::max(out.bmax, pos);
      }
  if (out.verts.empty()) return;
  auto vpos = [&](int i) { return vec3(out.verts[i].x, out.verts[i].y, out.verts[i].z); };
  auto fit = [&](int i0, int i1, int i2) {
    vec3 tn = glm::cross(vpos(i1) - vpos(i0), vpos(i2) - vpos(i0));
    float l = glm::length(tn);
    if (l < 1e-12f) return 0.0f;
    tn /= l;
    return glm::dot(tn, unpackNormal(out.verts[i0].normal)) + glm::dot(tn, unpackNormal(out.verts[i1].normal)) +
           glm::dot(tn, unpackNormal(out.verts[i2].normal));
  };
  for (int a = 0; a < 3; a++) {
    int b = (a + 1) % 3, c = (a + 2) % 3;
    ivec3 ea(0), eb(0), ec(0);
    ea[a] = 1, eb[b] = 1, ec[c] = 1;
    for (int z = 0; z < CHUNK; z++)
      for (int y = 0; y < CHUNK; y++)
        for (int x = 0; x < CHUNK; x++) {
          ivec3 p(x, y, z), q = p + ea;
          bool s0 = solid(x, y, z), s1 = solid(q.x, q.y, q.z);
          if (s0 == s1) continue;
          ivec3 p00 = p - eb - ec, p10 = p - ec, p11 = p, p01 = p - eb;
          int v00 = cellVert[cidx(p00.x, p00.y, p00.z)], v10 = cellVert[cidx(p10.x, p10.y, p10.z)];
          int v11 = cellVert[cidx(p11.x, p11.y, p11.z)], v01 = cellVert[cidx(p01.x, p01.y, p01.z)];
          if (v00 < 0 || v10 < 0 || v11 < 0 || v01 < 0) continue;
          if (!s0) std::swap(v10, v01);
          float sa = fit(v00, v10, v11) + fit(v00, v11, v01), sb = fit(v00, v10, v01) + fit(v10, v11, v01);
          if (sa >= sb) out.indices.insert(out.indices.end(), {(u32)v00, (u32)v10, (u32)v11, (u32)v00, (u32)v11, (u32)v01});
          else out.indices.insert(out.indices.end(), {(u32)v00, (u32)v10, (u32)v01, (u32)v10, (u32)v11, (u32)v01});
        }
  }
  out.solidIndexCount = (u32)out.indices.size();
}

}  // namespace kosmos
