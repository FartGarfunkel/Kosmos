// softbody.cpp: DynMesh (models with changing vertices) and the SoftBody component (softbody.h): the rest shapes of
// cloth, flags, ropes, rope bridges, jelly blobs, rubber cubes and glTF meshes; their bodies in play (pins, two-way
// attachments, wind from env::windAt every frame), their drawing (the simulated vertices, normals recomputed; ropes as
// tubes), softbody.* commands and the demo (a flag on a pole, a rope bridge with crates, a jelly blob).
#include "softbody.h"

#include <glad/gl.h>

#include <algorithm>
#include <map>
#include <sstream>

#include "app.h"
#include "environment.h"
#include "graphics.h"
#include "kits.h"
#include "physics_components.h"

namespace kosmos {

// ---- DynMesh -----------------------------------------------------------------------------------------------------------
u32 packSnorm10(vec3 n, float w) {
  auto q = [](float f) { return (u32)((int)std::round(std::clamp(f, -1.0f, 1.0f) * 511.0f) & 1023); };
  u32 wb = w > 0.5f ? 1u : w < -0.5f ? 3u : 0u;
  return q(n.x) | (q(n.y) << 10) | (q(n.z) << 20) | (wb << 30);
}
vec3 unpackSnorm10(u32 p) {
  auto s = [](u32 v) { int i = (int)(v & 1023); if (i >= 512) i -= 1024; return i / 511.0f; };
  return vec3(s(p), s(p >> 10), s(p >> 20));
}
PbrMaterial makeMaterial(vec3 color, float metallic, float roughness, vec3 emissive, bool doubleSided) {
  PbrMaterial m;
  m.baseColor = vec4(color, 1);
  m.metallic = metallic;
  m.roughness = roughness;
  m.emissive = emissive;
  m.doubleSided = doubleSided;
  return m;
}
static vec3 anyPerp(vec3 n) {
  vec3 a = std::abs(n.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0);
  vec3 t = glm::cross(a, n);
  float l = glm::length(t);
  return l > 1e-6f ? t / l : vec3(1, 0, 0);
}
bool DynMesh::create() {
  destroy();
  if (engine().server || !assetsGlAlive() || verts.empty() || idx.empty()) return false;
  auto m = std::make_shared<Model>();
  m->path = "dynmesh";
  glCreateBuffers(1, &m->vbo);
  glNamedBufferStorage(m->vbo, verts.size() * sizeof(ModelVertex), verts.data(), GL_DYNAMIC_STORAGE_BIT);
  glCreateBuffers(1, &m->ibo);
  glNamedBufferStorage(m->ibo, idx.size() * 4, idx.data(), GL_DYNAMIC_STORAGE_BIT);
  m->vertexCount = (u32)verts.size();
  m->triangleCount = (u32)(idx.size() / 3);
  m->gpuBytes = verts.size() * sizeof(ModelVertex) + idx.size() * 4;
  ModelNode n;
  n.name = "dynmesh";
  n.mesh = 0;
  m->nodes = {n};
  m->drawNodes = {0};
  m->meshes.resize(1);
  m->meshes[0].name = "dynmesh";
  model = m;
  syncPrims();
  upload();
  m->state = AssetState::Ready;
  return true;
}
void DynMesh::destroy() { model.reset(); }
void DynMesh::upload() {
  if (!ready()) return;
  vec3 mn(1e30f), mx(-1e30f);
  for (auto& v : verts) mn = glm::min(mn, v.pos), mx = glm::max(mx, v.pos);
  if (verts.empty()) mn = mx = vec3(0);
  mn -= vec3(0.05f), mx += vec3(0.05f);
  model->bmin = mn, model->bmax = mx;
  for (auto& p : model->meshes[0].prims) p.bmin = mn, p.bmax = mx;
  if (model->vertexCount != verts.size()) {   // a new size: new buffers
    glDeleteBuffers(1, &model->vbo);
    glCreateBuffers(1, &model->vbo);
    glNamedBufferStorage(model->vbo, verts.size() * sizeof(ModelVertex), verts.data(), GL_DYNAMIC_STORAGE_BIT);
    model->vertexCount = (u32)verts.size();
    return;
  }
  glNamedBufferSubData(model->vbo, 0, verts.size() * sizeof(ModelVertex), verts.data());
}
void DynMesh::syncPrims() {
  if (!model) return;
  model->materials = mats;
  auto& ps = model->meshes[0].prims;
  ps.clear();
  for (auto& p : prims) {
    Primitive q;
    q.firstIndex = p.first;
    q.indexCount = p.visible ? p.count : 0;
    q.material = p.material;
    q.bmin = model->bmin, q.bmax = model->bmax;
    ps.push_back(q);
  }
}
void DynMesh::setPositions(const std::vector<vec3>& p, bool normals) {
  size_t n = std::min(p.size(), verts.size());
  for (size_t i = 0; i < n; i++) verts[i].pos = p[i];
  if (!normals) return;
  std::vector<vec3> acc(verts.size(), vec3(0));
  for (size_t i = 0; i + 2 < idx.size(); i += 3) {
    u32 a = idx[i], b = idx[i + 1], c = idx[i + 2];
    if (a >= n || b >= n || c >= n) continue;
    vec3 f = glm::cross(verts[b].pos - verts[a].pos, verts[c].pos - verts[a].pos);
    acc[a] += f, acc[b] += f, acc[c] += f;
  }
  for (size_t i = 0; i < n; i++) {
    float l = glm::length(acc[i]);
    vec3 nn = l > 1e-12f ? acc[i] / l : vec3(0, 1, 0);
    verts[i].normal = packSnorm10(nn);
    verts[i].tangent = packSnorm10(anyPerp(nn), 1);
  }
}
void DynMesh::deformNormals(const std::vector<vec3>& rest, const std::vector<vec3>& cur, const std::vector<u32>& restNormals) {
  size_t n = std::min({rest.size(), cur.size(), verts.size(), restNormals.size()});
  std::vector<vec3> ar(n, vec3(0)), ac(n, vec3(0));
  for (size_t i = 0; i + 2 < idx.size(); i += 3) {
    u32 a = idx[i], b = idx[i + 1], c = idx[i + 2];
    if (a >= n || b >= n || c >= n) continue;
    vec3 fr = glm::cross(rest[b] - rest[a], rest[c] - rest[a]), fc = glm::cross(cur[b] - cur[a], cur[c] - cur[a]);
    ar[a] += fr, ar[b] += fr, ar[c] += fr;
    ac[a] += fc, ac[b] += fc, ac[c] += fc;
  }
  for (size_t i = 0; i < n; i++) {
    vec3 n0 = unpackSnorm10(restNormals[i]);
    float lr = glm::length(ar[i]), lc = glm::length(ac[i]);
    vec3 nn = n0;
    if (lr > 1e-12f && lc > 1e-12f) {
      nn = n0 + ac[i] / lc - ar[i] / lr;
      float l = glm::length(nn);
      nn = l > 1e-6f ? nn / l : ac[i] / lc;
    }
    verts[i].normal = packSnorm10(nn);
  }
}

// ---- the SoftBody component ------------------------------------------------------------------------------------------
struct SoftBodyRt {
  std::vector<vec3> rest;          // particles, entity space
  std::vector<float> invMass;
  std::vector<u32> tris, edges, tets;
  std::vector<int> pinned;         // particle indices
  std::vector<dvec3> pinLocal;     // their places in the space of what they follow (attachTo, or this entity)
  bool tube = false;               // ropes: drawn as a tube round the particles
  DynMesh mesh;
  std::vector<vec2> uv;
  std::vector<dvec3> overrideTargets;   // softBodyPinTargets (this frame)
  u64 overrideFrame = 0;
  u32 followed = 0;                // the entity the pins follow
  BodyId attachedBody = NO_BODY;   // twoWay: springs to this body
  std::string builtFrom;           // a key of the settings the rest shape was made from
  bool fallback = false;           // Mesh kind whose model was not loaded yet: a sphere for now
  bool simulatedShown = false;     // the mesh shows the simulation (the rest shape comes back after Stop)
  dvec3 center{0};                 // frame space, last frame
};

namespace {

constexpr int TUBE_SIDES = 8;

std::string shapeKey(const SoftBody& s) {
  return strf("%d|%.4f %.4f %.4f|%d|%d|%s|%s|%.4f", (int)s.kind, s.size.x, s.size.y, s.size.z, s.resolution, (int)s.pin, s.pins.c_str(), s.model.c_str(),
              s.thickness);
}

// a grid of particles (cloth, flags, bridge decks): nx x ny, row-major; faces wound toward +Z (cloth) or +Y (decks)
void gridMesh(SoftBodyRt& r, int nx, int ny, const std::function<vec3(float, float)>& at, bool flipWinding) {
  for (int y = 0; y < ny; y++)
    for (int x = 0; x < nx; x++) {
      float u = nx > 1 ? x / float(nx - 1) : 0.0f, v = ny > 1 ? y / float(ny - 1) : 0.0f;
      r.rest.push_back(at(u, v));
      r.uv.push_back(vec2(u, v));
    }
  for (int y = 0; y + 1 < ny; y++)
    for (int x = 0; x + 1 < nx; x++) {
      u32 a = y * nx + x, b = a + 1, c = a + nx, d = c + 1;
      if (flipWinding) r.tris.insert(r.tris.end(), {a, b, d, a, d, c});
      else r.tris.insert(r.tris.end(), {a, d, b, a, c, d});
    }
}

void icosphere(SoftBodyRt& r, float radius, int subdiv) {
  const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
  std::vector<vec3> v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
  std::vector<u32> f = {0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                        3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
  for (auto& p : v) p = glm::normalize(p);
  for (int s = 0; s < subdiv; s++) {
    std::map<std::pair<u32, u32>, u32> mid;
    auto m = [&](u32 a, u32 b) {
      auto k = std::minmax(a, b);
      auto it = mid.find(k);
      if (it != mid.end()) return it->second;
      v.push_back(glm::normalize(v[a] + v[b]));
      return mid[k] = (u32)v.size() - 1;
    };
    std::vector<u32> nf;
    for (size_t i = 0; i < f.size(); i += 3) {
      u32 a = f[i], b = f[i + 1], c = f[i + 2], ab = m(a, b), bc = m(b, c), ca = m(c, a);
      nf.insert(nf.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
    }
    f = nf;
  }
  for (auto& p : v) {
    r.rest.push_back(p * radius);
    r.uv.push_back(vec2(0.5f + std::atan2(p.z, p.x) / (float)TAU, 0.5f - std::asin(std::clamp(p.y, -1.0f, 1.0f)) / (float)PI));
  }
  r.tris = f;
}

// a lattice cube with tetrahedra inside (Jolt's sCreateCube layout) and its six faces outside
void latticeCube(SoftBodyRt& r, float edge, int n) {
  n = std::clamp(n, 2, 10);
  float sp = edge / (n - 1);
  auto id = [n](int x, int y, int z) { return (u32)(x + y * n + z * n * n); };
  for (int z = 0; z < n; z++)
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++) r.rest.push_back(vec3(x, y, z) * sp - vec3(edge * 0.5f)), r.uv.push_back(vec2(x, y) / float(n - 1));
  for (int z = 0; z < n; z++)
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++) {
        if (x + 1 < n) r.edges.insert(r.edges.end(), {id(x, y, z), id(x + 1, y, z)});
        if (y + 1 < n) r.edges.insert(r.edges.end(), {id(x, y, z), id(x, y + 1, z)});
        if (z + 1 < n) r.edges.insert(r.edges.end(), {id(x, y, z), id(x, y, z + 1)});
      }
  static const int T[6][4][3] = {{{0, 0, 0}, {0, 1, 1}, {0, 0, 1}, {1, 1, 1}}, {{0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {1, 1, 1}},
                                 {{0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}}, {{0, 0, 0}, {1, 0, 1}, {1, 0, 0}, {1, 1, 1}},
                                 {{0, 0, 0}, {1, 1, 0}, {0, 1, 0}, {1, 1, 1}}, {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}}};
  for (int z = 0; z + 1 < n; z++)
    for (int y = 0; y + 1 < n; y++)
      for (int x = 0; x + 1 < n; x++)
        for (auto& t : T)
          for (int k = 0; k < 4; k++) r.tets.push_back(id(x + t[k][0], y + t[k][1], z + t[k][2]));
  // faces, counter-clockwise from outside
  auto quad = [&](u32 a, u32 b, u32 c, u32 d) { r.tris.insert(r.tris.end(), {a, b, c, a, c, d}); };
  for (int i = 0; i + 1 < n; i++)
    for (int j = 0; j + 1 < n; j++) {
      int e = n - 1;
      quad(id(i, j, 0), id(i, j + 1, 0), id(i + 1, j + 1, 0), id(i + 1, j, 0));   // -z
      quad(id(i, j, e), id(i + 1, j, e), id(i + 1, j + 1, e), id(i, j + 1, e));   // +z
      quad(id(i, 0, j), id(i + 1, 0, j), id(i + 1, 0, j + 1), id(i, 0, j + 1));   // -y
      quad(id(i, e, j), id(i, e, j + 1), id(i + 1, e, j + 1), id(i + 1, e, j));   // +y
      quad(id(0, i, j), id(0, i, j + 1), id(0, i + 1, j + 1), id(0, i + 1, j));   // -x
      quad(id(e, i, j), id(e, i + 1, j), id(e, i + 1, j + 1), id(e, i, j + 1));   // +x
    }
}

// a glTF's first mesh, welded by position (the physics particles); uvs from the first vertex at each place
bool modelMesh(SoftBodyRt& r, const std::string& path) {
  ModelRef m = assets().model(path);
  if (!m || !m->ready() || !m->vbo || m->meshes.empty() || m->drawNodes.empty() || !assetsGlAlive()) return false;
  const ModelNode& node = m->nodes[m->drawNodes[0]];
  if (node.mesh < 0 || m->meshes[node.mesh].prims.empty()) return false;
  std::vector<ModelVertex> vb(m->vertexCount);
  std::vector<u32> ib(m->triangleCount * 3);
  glGetNamedBufferSubData(m->vbo, 0, vb.size() * sizeof(ModelVertex), vb.data());
  glGetNamedBufferSubData(m->ibo, 0, ib.size() * 4, ib.data());
  std::map<std::tuple<int, int, int>, u32> weld;
  for (const Primitive& p : m->meshes[node.mesh].prims)
    for (u32 i = 0; i + 2 < p.indexCount; i += 3) {
      u32 t[3];
      for (int k = 0; k < 3; k++) {
        const ModelVertex& v = vb[p.baseVertex + ib[p.firstIndex + i + k]];
        vec3 pos = vec3(node.global * vec4(v.pos, 1));
        auto key = std::make_tuple((int)std::lround(pos.x * 1000), (int)std::lround(pos.y * 1000), (int)std::lround(pos.z * 1000));
        auto it = weld.find(key);
        if (it == weld.end()) {
          it = weld.emplace(key, (u32)r.rest.size()).first;
          r.rest.push_back(pos);
          r.uv.push_back(v.uv);
        }
        t[k] = it->second;
      }
      if (t[0] != t[1] && t[1] != t[2] && t[0] != t[2]) r.tris.insert(r.tris.end(), {t[0], t[1], t[2]});
      if (r.rest.size() > 6000) return true;   // (a soft body is not a whole city)
    }
  return !r.rest.empty();
}

void choosePins(const SoftBody& s, SoftBodyRt& r, int nx, int ny) {
  auto add = [&](int i) {
    if (i >= 0 && i < (int)r.rest.size() && std::find(r.pinned.begin(), r.pinned.end(), i) == r.pinned.end()) r.pinned.push_back(i);
  };
  int n = (int)r.rest.size();
  switch (s.pin) {
    case SoftPin::None: break;
    case SoftPin::TopEdge:
      if (nx > 0) for (int x = 0; x < nx; x++) add(x);   // row 0 is the top
      break;
    case SoftPin::PoleEdge:
      if (nx > 0) for (int y = 0; y < ny; y++) add(y * nx);   // column 0 is the pole side
      break;
    case SoftPin::TopCorners:
      if (nx > 0) add(0), add(nx - 1);
      break;
    case SoftPin::Ends:
      if (s.kind == SoftKind::Bridge && nx > 0)
        for (int x = 0; x < nx; x++) add(x), add((ny - 1) * nx + x);
      else add(0), add(n - 1);
      break;
    case SoftPin::First: add(0); break;
    case SoftPin::Custom: {
      std::stringstream ss(s.pins);
      int i;
      while (ss >> i) add(i);
      break;
    }
  }
}

// the rest shape (entity space) for the settings
void buildRest(SoftBody& s, SoftBodyRt& r) {
  r = SoftBodyRt{};
  r.builtFrom = shapeKey(s);
  int res = std::clamp(s.resolution, 2, 64);
  int nx = 0, ny = 0;
  switch (s.kind) {
    case SoftKind::Cloth: {   // hangs below the entity: x across, y down
      float w = std::max(0.05f, s.size.x), h = std::max(0.05f, s.size.y);
      nx = w >= h ? res : std::max(2, (int)std::round(res * w / h));
      ny = h >= w ? res : std::max(2, (int)std::round(res * h / w));
      gridMesh(r, nx, ny, [&](float u, float v) { return vec3((u - 0.5f) * w, -v * h, 0); }, false);
      break;
    }
    case SoftKind::Flag: {    // from the pole (the entity) along +x, top edge at the entity
      float w = std::max(0.05f, s.size.x), h = std::max(0.05f, s.size.y);
      nx = w >= h ? res : std::max(2, (int)std::round(res * w / h));
      ny = h >= w ? res : std::max(2, (int)std::round(res * h / w));
      gridMesh(r, nx, ny, [&](float u, float v) { return vec3(u * w, -v * h, 0); }, false);
      break;
    }
    case SoftKind::Bridge: {  // a deck along +x (length size.x, width size.z) at the entity's height
      float L = std::max(0.2f, s.size.x), W = std::max(0.2f, s.size.z > 0 ? s.size.z : 1.2f);
      nx = std::clamp((int)std::round(res * W / L) + 1, 2, 12);   // (rigid bodies collide with the particles only: keep them close)
      ny = res;
      gridMesh(r, nx, ny, [&](float u, float v) { return vec3(v * L, 0, (u - 0.5f) * W); }, true);
      break;
    }
    case SoftKind::Rope: {    // along +x from the entity
      float L = std::max(0.1f, s.size.x);
      for (int i = 0; i < res; i++) r.rest.push_back(vec3(L * i / (res - 1), 0, 0)), r.uv.push_back(vec2(0, i / float(res - 1)));
      for (int i = 0; i + 1 < res; i++) r.edges.insert(r.edges.end(), {(u32)i, (u32)i + 1});
      for (int i = 0; i + 2 < res; i++) r.edges.insert(r.edges.end(), {(u32)i, (u32)i + 2});   // a little bending stiffness
      r.tube = true;
      break;
    }
    case SoftKind::Jelly: icosphere(r, std::max(0.05f, s.size.x), res >= 24 ? 3 : 2); break;
    case SoftKind::Cube: latticeCube(r, std::max(0.05f, s.size.x), std::min(res, 8)); break;
    case SoftKind::Mesh:
      if (!modelMesh(r, s.model)) icosphere(r, 0.5f, 2), r.fallback = true;
      break;
  }
  r.invMass.assign(r.rest.size(), r.rest.empty() ? 1.0f : (float)r.rest.size() / std::max(0.01f, s.mass));
  choosePins(s, r, nx, ny);
  for (int i : r.pinned) r.invMass[i] = 0;
  // what is drawn
  DynMesh& m = r.mesh;
  m.verts.clear(), m.idx.clear(), m.prims.clear(), m.mats.clear();
  bool cloth = s.kind == SoftKind::Cloth || s.kind == SoftKind::Flag || s.kind == SoftKind::Bridge;
  PbrMaterial mat = makeMaterial(s.color, 0, s.roughness, vec3(0), cloth);
  if (!s.texture.empty()) mat.baseTex = assets().texture(s.texture, true);
  m.mats.push_back(mat);
  if (r.tube) {
    size_t n = r.rest.size();
    m.verts.resize(n * TUBE_SIDES);
    for (size_t i = 0; i < n; i++)
      for (int k = 0; k < TUBE_SIDES; k++) m.verts[i * TUBE_SIDES + k].uv = vec2(k / float(TUBE_SIDES), r.uv[i].y * 8);
    for (u32 i = 0; i + 1 < n; i++)
      for (u32 k = 0; k < TUBE_SIDES; k++) {
        u32 a = i * TUBE_SIDES + k, b = i * TUBE_SIDES + (k + 1) % TUBE_SIDES, c = a + TUBE_SIDES, d = b + TUBE_SIDES;
        m.idx.insert(m.idx.end(), {a, b, d, a, d, c});
      }
  } else {
    m.verts.resize(r.rest.size());
    for (size_t i = 0; i < r.rest.size(); i++) m.verts[i].uv = r.uv[i];
    m.idx = r.tris;
  }
  DynMesh::Prim p;
  p.first = 0, p.count = (u32)m.idx.size(), p.material = 0;
  m.prims.push_back(p);
}

// positions (entity space) -> the drawn mesh
void shapeMesh(SoftBodyRt& r, const std::vector<vec3>& p, float radius) {
  if (!r.tube) {
    r.mesh.setPositions(p, true);
    return;
  }
  size_t n = p.size();
  std::vector<vec3> out(n * TUBE_SIDES);
  std::vector<vec3> nrm(out.size());
  vec3 prevN(0, 1, 0);
  for (size_t i = 0; i < n; i++) {
    vec3 t = i + 1 < n ? p[i + 1] - p[i == 0 ? 0 : i - 1] : p[i] - p[i - 1];
    float tl = glm::length(t);
    t = tl > 1e-6f ? t / tl : vec3(1, 0, 0);
    vec3 nn = prevN - t * glm::dot(prevN, t);   // parallel transport: no twisting
    if (glm::length(nn) < 1e-4f) nn = anyPerp(t);
    nn = glm::normalize(nn);
    prevN = nn;
    vec3 b = glm::cross(t, nn);
    for (int k = 0; k < TUBE_SIDES; k++) {
      float a = (float)TAU * k / TUBE_SIDES;
      vec3 d = nn * std::cos(a) + b * std::sin(a);
      out[i * TUBE_SIDES + k] = p[i] + d * radius;
      nrm[i * TUBE_SIDES + k] = d;
    }
  }
  for (size_t i = 0; i < out.size() && i < r.mesh.verts.size(); i++) {
    r.mesh.verts[i].pos = out[i];
    r.mesh.verts[i].normal = packSnorm10(nrm[i]);
    r.mesh.verts[i].tangent = packSnorm10(anyPerp(nrm[i]), 1);
  }
}

bool underFrame(const Scene& sc, const Entity* e) {
  for (const Entity* x = e ? sc.get(e->parent) : nullptr; x; x = sc.get(x->parent))
    if (x->id == sc.activeFrame) return true;
  return false;
}
WorldXf frameOf(const Scene& sc) { return sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{}; }

std::unordered_map<u32, bool>& debugOn() {
  static std::unordered_map<u32, bool> m;
  return m;
}
bool g_debugAll = false;

json fail(const std::string& m) { return json{{"error", m}}; }

}  // namespace

void SoftBody::onRemove(Scene&) {
  if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
  body = NO_BODY;
  rt.reset();
}
void SoftBody::onEdited(Scene& s, const Field&) {
  if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
  body = NO_BODY;
  if (rt) rt->builtFrom.clear();   // rest shape and mesh again
  (void)s;
}

void softBodyPinTargets(Entity& e, const std::vector<dvec3>& world) {
  SoftBody* s = e.get<SoftBody>();
  if (!s || !s->rt) return;
  s->rt->overrideTargets = world;
  s->rt->overrideFrame = engine().frame;
}

void SoftBody::update(Scene& sc, double dt) {
  if (!entity) return;
  Entity& e = *entity;
  if (!rt) rt = std::make_shared<SoftBodyRt>();
  SoftBodyRt& r = *rt;
  if (r.builtFrom != shapeKey(*this) || (r.fallback && !model.empty() && assets().model(model)->ready())) {
    if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
    body = NO_BODY;
    buildRest(*this, r);
    if (r.mesh.idx.empty()) return;
    shapeMesh(r, r.rest, thickness);
    r.mesh.create();
  }
  if (!r.mesh.model && !r.mesh.idx.empty()) r.mesh.create();
  Physics& P = physics();
  u32 g = P.generation();
  if (gen != g) body = NO_BODY, gen = g;
  if (body != NO_BODY && !P.exists(body)) body = NO_BODY;
  WorldXf fx = frameOf(sc), ex = sc.world(&e);
  dvec3 eFrame = fx.toLocal(ex.pos);
  dquat eRotF = glm::normalize(glm::inverse(fx.rot) * ex.rot);
  Entity* follow = attachTo ? sc.get((u32)attachTo) : nullptr;
  WorldXf fwx = follow ? sc.world(follow) : ex;
  bool live = sc.playing && P.ready() && e.enabled && underFrame(sc, &e);
  if (!live) {   // the editor (or not in the physics world): the rest shape
    if (body != NO_BODY) P.remove(body), body = NO_BODY;
    if (r.simulatedShown) shapeMesh(r, r.rest, thickness), r.mesh.upload(), r.simulatedShown = false;
    return;
  }
  if (body == NO_BODY) {
    SoftBodyDesc d;
    d.verts = r.rest;
    d.invMass = r.invMass;
    d.tris = r.tris;
    d.edges = r.edges;
    d.tets = r.tets;
    d.compliance = compliance;
    d.shearCompliance = shearCompliance;
    d.bendCompliance = bendCompliance;
    d.dihedralBend = kind == SoftKind::Cloth || kind == SoftKind::Flag || kind == SoftKind::Bridge;
    d.pressure = pressure > 0 ? pressure : kind == SoftKind::Jelly ? 2500.0f * std::max(0.05f, size.x) : 0.0f;
    d.iterations = iterations;
    d.linearDamping = damping;
    d.friction = friction;
    d.gravityScale = gravityScale;
    d.vertexRadius = r.tube ? thickness : std::min(thickness, 0.05f);
    d.drag = drag, d.lift = lift;
    if (kind == SoftKind::Rope) d.edgeCompliance.assign(r.edges.size() / 2, compliance), d.drag = drag * 0.3f;
    if (kind == SoftKind::Jelly || kind == SoftKind::Cube) d.drag = 0, d.lift = 0;
    d.pos = eFrame;
    d.rot = eRotF;
    d.user = e.id;
    body = softBodyAdd(d);
    gen = g;
    r.pinLocal.clear();
    r.followed = follow ? follow->id : e.id;
    r.attachedBody = NO_BODY;
    BodyId fb = follow ? entityBody(follow) : NO_BODY;
    for (int i : r.pinned) r.pinLocal.push_back(fwx.toLocal(ex.toWorld(dvec3(r.rest[i]))));
    if (body != NO_BODY && twoWay && fb != NO_BODY) {   // springs to the followed body instead of pins
      dvec3 bp;
      dquat bq;
      P.transform(fb, bp, bq);
      for (size_t k = 0; k < r.pinned.size(); k++) {
        dvec3 pf = fx.toLocal(ex.toWorld(dvec3(r.rest[r.pinned[k]])));
        softBodyUnpin(body, r.pinned[k], (float)r.rest.size() / std::max(0.01f, mass));
        softBodyAttach(body, r.pinned[k], fb, vec3(glm::inverse(bq) * (pf - bp)), 0.5f);
      }
      r.attachedBody = fb;
    }
  }
  if (body == NO_BODY) return;
  // pins follow their entity (or this frame's targets from softBodyPinTargets)
  if (r.attachedBody == NO_BODY) {
    bool over = r.overrideFrame == engine().frame && r.overrideTargets.size() >= r.pinned.size();
    for (size_t k = 0; k < r.pinned.size(); k++) {
      dvec3 w = over ? r.overrideTargets[k] : fwx.toWorld(r.pinLocal[k]);
      softBodyPin(body, r.pinned[k], fx.toLocal(w));
    }
  }
  // wind round it (env::windAt is world space)
  dvec3 wc = fx.toWorld(r.center);
  vec3 wind = vec3(glm::inverse(fx.rot) * env::windAt(wc)) * windScale;
  softBodySetWind(body, wind);
  (void)dt;
}

// after the physics step (an update hook): terrain colliders round soft bodies; free bodies carry their entity
static void afterStep(double) {
  Scene& sc = engine().scene;
  if (!sc.playing) return;
  for (auto& [id, e] : sc.entities()) {
    SoftBody* s = e->get<SoftBody>();
    if (!s || !s->rt || s->body == NO_BODY || s->gen != physics().generation()) continue;
    SoftBodyInfo info;
    if (!softBodyInfo(s->body, info)) continue;
    s->rt->center = info.center;
    sc.physicsViewers.push_back({sc.activeFrame, info.center});
    if (s->rt->pinned.empty() && s->rt->attachedBody == NO_BODY && e->parent == sc.activeFrame && glm::distance(info.center, e->pos) > 0.005)
      e->pos = info.center;
  }
}

// ---- drawing ------------------------------------------------------------------------------------------------------------
static void drawSoftBodies(const Scene& sc, FrameScene& fs) {
  WorldXf fx = frameOf(sc);
  for (auto& [id, e] : sc.entities()) {
    SoftBody* s = e->get<SoftBody>();
    if (!s || !e->enabled || !s->rt || !s->rt->mesh.ready()) continue;
    SoftBodyRt& r = *s->rt;
    WorldXf ex = sc.world(e.get());
    if (s->body != NO_BODY && s->gen == physics().generation()) {
      std::vector<vec3> local;
      if (softBodyLocal(s->body, fx.toLocal(ex.pos), glm::normalize(glm::inverse(fx.rot) * ex.rot), local, true)) {
        shapeMesh(r, local, s->thickness);
        r.mesh.upload();
        r.simulatedShown = true;
      }
      if (g_debugAll || debugOn()[id]) softBodyDebugDraw(s->body, [&](dvec3 a, dvec3 b, vec4 c) { renderer().line(fx.toWorld(a), fx.toWorld(b), c); });
    }
    ModelDraw d;
    d.model = r.mesh.model.get();
    d.pos = ex.pos;
    d.rot = ex.rot;
    d.scale = vec3(1);
    d.castShadows = s->castShadows;
    d.entity = id;
    fs.models.push_back(d);
  }
}

// ---- demo ---------------------------------------------------------------------------------------------------------------
static bool demoPlace(dvec3& pos, dvec3& fwd, dvec3& right, dvec3& up, u32& frame) {
  Engine& en = engine();
  Scene& sc = en.scene;
  frame = en.focusPlanet();
  Entity* p = sc.get(frame);
  Terrain* t = p ? p->get<Terrain>() : nullptr;
  if (!t || !t->rt) return false;
  WorldXf xf = sc.world(p);
  const Camera& cam = en.playing() && !en.players.empty() ? en.players[0].cam : en.editorCam;
  dvec3 o = xf.toLocal(cam.pos), d = glm::inverse(xf.rot) * cam.forward();
  up = t->rt->upAt(o);
  fwd = d - up * glm::dot(d, up);
  fwd = glm::length(fwd) > 1e-6 ? glm::normalize(fwd) : dvec3(1, 0, 0);
  right = glm::cross(fwd, up);
  pos = t->rt->groundBelow(o + fwd * 9.0);
  return true;
}
static Entity* spawnKind(Scene& sc, u32 frame, const std::string& kind, dvec3 pos, dquat rot) {
  Entity* e = sc.create(kind == "flag" ? "Flag" : kind == "rope" ? "Rope" : kind == "bridge" ? "Rope bridge" : kind == "jelly" ? "Jelly" : kind == "cube" ? "Rubber cube" : "Cloth", frame);
  e->pos = pos;
  e->rot = rot;
  SoftBody* s = sc.add<SoftBody>(e);
  if (kind == "flag") {
    s->kind = SoftKind::Flag, s->size = vec3(1.8f, 1.1f, 0), s->resolution = 18, s->mass = 0.6f, s->pin = SoftPin::PoleEdge;
    s->color = vec3(0.1f, 0.35f, 0.8f), s->drag = 1.4f, s->lift = 0.2f, s->bendCompliance = 2.0f;
  } else if (kind == "rope") {
    s->kind = SoftKind::Rope, s->size = vec3(4, 0, 0), s->resolution = 24, s->mass = 2, s->pin = SoftPin::First;
    s->compliance = 0, s->color = vec3(0.6f, 0.48f, 0.3f), s->thickness = 0.03f;
  } else if (kind == "bridge") {
    s->kind = SoftKind::Bridge, s->size = vec3(10, 0, 2.0f), s->resolution = 40, s->mass = 120, s->pin = SoftPin::Ends;
    s->compliance = 0, s->shearCompliance = 0, s->bendCompliance = 0.00002f, s->color = vec3(0.5f, 0.36f, 0.22f), s->drag = 0.4f, s->lift = 0;
    s->iterations = 12, s->thickness = 0.05f, s->friction = 0.9f;
  } else if (kind == "jelly") {
    s->kind = SoftKind::Jelly, s->size = vec3(0.6f, 0, 0), s->resolution = 16, s->mass = 8, s->pin = SoftPin::None;
    s->compliance = 0.0005f, s->shearCompliance = 0.0005f, s->bendCompliance = -1, s->color = vec3(0.3f, 0.85f, 0.35f), s->roughness = 0.25f;
    s->drag = 0, s->lift = 0, s->thickness = 0.03f;
  } else if (kind == "cube") {
    s->kind = SoftKind::Cube, s->size = vec3(0.8f, 0, 0), s->resolution = 5, s->mass = 20, s->pin = SoftPin::None, s->compliance = 0.0002f;
    s->color = vec3(0.85f, 0.5f, 0.15f), s->drag = 0, s->lift = 0;
  } else {
    s->kind = SoftKind::Cloth, s->pin = SoftPin::TopCorners;
  }
  return e;
}
static json demo() {
  Engine& en = engine();
  Scene& sc = en.scene;
  dvec3 pos, fwd, right, up;
  u32 frame;
  if (!demoPlace(pos, fwd, right, up, frame)) return fail("no terrain in view");
  json made = json::array();
  dquat face = glm::quatLookAt(fwd, up);   // -Z along fwd
  // a flag on a pole, to the left
  dvec3 poleAt = pos - right * 6.0;
  Entity* pole = sc.create("Flag pole", frame);
  pole->pos = poleAt + up * 2.5;
  pole->rot = face;
  RigidBody* prb = sc.add<RigidBody>(pole);
  prb->motion = Motion::Static, prb->size = vec3(0.05f, 2.5f, 0.05f), prb->color = vec3(0.75f);
  // +x of the cloth along `right`, its face toward the camera
  dquat deckRot = glm::quat_cast(dmat3(right, up, glm::cross(right, up)));
  Entity* flag = spawnKind(sc, frame, "flag", poleAt + up * 4.9 + right * 0.06, deckRot);
  made.push_back(pole->id), made.push_back(flag->id);
  // a rope bridge between two pairs of posts, ahead
  dvec3 a = pos + fwd * 2.0 - right * 1.0, b = a + right * 10.0;
  for (dvec3 p : {a, b})
    for (double side : {-1.1, 1.1}) {
      Entity* post = sc.create("Bridge post", frame);
      post->pos = p + fwd * side + up * 1.0;
      post->rot = face;
      RigidBody* rb = sc.add<RigidBody>(post);
      rb->motion = Motion::Static, rb->size = vec3(0.12f, 1.0f, 0.12f), rb->color = vec3(0.35f, 0.25f, 0.15f);
      made.push_back(post->id);
    }
  Entity* deck = spawnKind(sc, frame, "bridge", a + up * 1.2, deckRot);
  made.push_back(deck->id);
  for (double side : {-1.05, 1.05}) {
    Entity* rail = spawnKind(sc, frame, "rope", a + fwd * side + up * 1.95, deckRot);
    SoftBody* rs = rail->get<SoftBody>();
    rs->size = vec3(10, 0, 0), rs->pin = SoftPin::Ends, rs->resolution = 30, rs->mass = 4;
    made.push_back(rail->id);
  }
  for (int i = 0; i < 3; i++) {   // crates dropped onto the deck
    Entity* c = sc.create("Crate", frame);
    c->pos = a + right * (3.5 + i * 1.5) + up * 1.7;
    c->rot = face;
    RigidBody* rb = sc.add<RigidBody>(c);
    rb->size = vec3(0.3f), rb->density = 150, rb->friction = 0.9f, rb->color = vec3(0.6f, 0.45f, 0.25f);
    made.push_back(c->id);
  }
  // a jelly blob and a rubber cube, to the right
  Entity* jelly = spawnKind(sc, frame, "jelly", pos + right * 7.0 + up * 2.5, face);
  Entity* cube = spawnKind(sc, frame, "cube", pos + right * 9.0 + fwd * 2.0 + up * 3.5, face);
  made.push_back(jelly->id), made.push_back(cube->id);
  return json{{"made", made}, {"flag", flag->id}, {"bridge", deck->id}, {"jelly", jelly->id}, {"cube", cube->id}};
}

void registerSoftBodies() {
  ComponentType t{"SoftBody", "Physics",
                  "A soft body (Jolt): cloth, flag, rope, rope bridge, jelly (pressure), rubber cube (volume) or a glTF mesh. Pins follow the "
                  "entity (or attachTo); the wind (env::windAt) pushes cloth and flags.",
                  {}, [] { return std::make_unique<SoftBody>(); }};
  t.fields = {
      enumField(KFIELD(SoftBody, kind, FieldType::Enum), {"Cloth", "Flag", "Rope", "Bridge", "Jelly", "Cube", "Mesh"}),
      KFIELD(SoftBody, size, FieldType::Vec3, 0, 50, "cloth/flag: width, height; rope/bridge: length (bridge z: width); jelly: radius; cube: edge"),
      KFIELD(SoftBody, resolution, FieldType::Int, 2, 64, "particles along the longest side"),
      KFIELD(SoftBody, mass, FieldType::Float, 0.01f, 5000, "kg"),
      inGroup(KFIELD(SoftBody, compliance, FieldType::Float, 0, 0.1f, "stretch give (m/N, 0 = stiff)"), "Material"),
      inGroup(KFIELD(SoftBody, shearCompliance, FieldType::Float, 0, 0.1f, "shear give"), "Material"),
      inGroup(KFIELD(SoftBody, bendCompliance, FieldType::Float, -1, 1, "bend give (< 0: folds freely)"), "Material"),
      inGroup(KFIELD(SoftBody, pressure, FieldType::Float, 0, 100000, "gas pressure n*R*T (jelly, balloons; 0 = jelly default)"), "Material"),
      inGroup(KFIELD(SoftBody, iterations, FieldType::Int, 1, 40, "solver iterations per step"), "Material"),
      inGroup(KFIELD(SoftBody, damping, FieldType::Float, 0, 5, "linear damping (1/s)"), "Material"),
      inGroup(KFIELD(SoftBody, friction, FieldType::Float, 0, 2), "Material"),
      inGroup(KFIELD(SoftBody, thickness, FieldType::Float, 0.002f, 0.5f, "particle radius; rope radius"), "Material"),
      inGroup(KFIELD(SoftBody, gravityScale, FieldType::Float, -2, 4), "Material"),
      inGroup(KFIELD(SoftBody, drag, FieldType::Float, 0, 5, "wind pressure drag per face (cloth ~1.2)"), "Wind"),
      inGroup(KFIELD(SoftBody, lift, FieldType::Float, 0, 2, "wind along the face (flags stream)"), "Wind"),
      inGroup(KFIELD(SoftBody, windScale, FieldType::Float, 0, 5, "multiplies env::windAt"), "Wind"),
      inGroup(enumField(KFIELD(SoftBody, pin, FieldType::Enum), {"None", "TopEdge", "PoleEdge", "TopCorners", "Ends", "First", "Custom"}), "Pins"),
      inGroup(KFIELD(SoftBody, pins, FieldType::String, 0, 0, "Custom: particle indices \"0 5 10\""), "Pins"),
      inGroup(entityField(KFIELD(SoftBody, attachTo, FieldType::Int, 0, 0, "the pins follow this entity (0 = this one)")), "Pins"),
      inGroup(KFIELD(SoftBody, twoWay, FieldType::Bool, 0, 0, "springs: attachTo's body feels the pull"), "Pins"),
      inGroup(assetField(KFIELD(SoftBody, model, FieldType::String, 0, 0, "Mesh kind: a glTF (its first mesh)"), "model"), "Look"),
      inGroup(KFIELD(SoftBody, color, FieldType::Color), "Look"),
      inGroup(assetField(KFIELD(SoftBody, texture, FieldType::String, 0, 0, "base colour texture (flags)"), "texture"), "Look"),
      inGroup(KFIELD(SoftBody, roughness, FieldType::Float, 0, 1), "Look"),
      inGroup(KFIELD(SoftBody, castShadows, FieldType::Bool), "Look"),
  };
  registerComponentType(t);
  addFrameModels(drawSoftBodies);
  engine().addUpdateHook(afterStep);

  registerCommand("softbody.spawn", "softbody.spawn cloth|flag|rope|bridge|jelly|cube [x y z]: a soft body in front of the camera (active frame metres)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    std::string kind = a.size() > 1 ? a[1] : "cloth";
    dvec3 pos, fwd, right, up;
    u32 frame;
    if (!demoPlace(pos, fwd, right, up, frame)) return fail("no terrain in view");
    if (a.size() > 4) pos = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
    else pos += up * (kind == "rope" || kind == "cloth" ? 4.0 : kind == "flag" ? 3.0 : 2.0);
    Entity* e = spawnKind(sc, frame, kind, pos, glm::quatLookAt(fwd, up));
    return json{{"id", e->id}, {"name", e->name}, {"pos", {pos.x, pos.y, pos.z}}};
  });
  registerCommand("softbody.demo", "softbody.demo: a flag on a pole, a rope bridge with crates dropped on it, a jelly blob and a rubber cube in front of the camera", [](auto&) {
    return demo();
  });
  registerCommand("softbody.info", "softbody.info [entity]: every soft body (or one): particles, edges, pinned, yielded/broken edges, volume, centre", [](auto& a) {
    Scene& sc = engine().scene;
    json r = json::array();
    for (auto& [id, e] : sc.entities()) {
      SoftBody* s = e->get<SoftBody>();
      if (!s || (a.size() > 1 && e.get() != kit::entityArg(a[1]))) continue;
      json j = {{"id", id}, {"name", e->name}, {"alive", s->body != NO_BODY && s->gen == physics().generation()}};
      SoftBodyInfo i;
      if (softBodyInfo(s->body, i))
        j.update(json{{"verts", i.verts}, {"faces", i.faces}, {"edges", i.edges}, {"tets", i.tets}, {"pinned", i.pinned}, {"yielded", i.yielded},
                      {"broken", i.broken}, {"maxStrain", i.maxStrain}, {"volume", i.volume}, {"active", i.active}, {"center", {i.center.x, i.center.y, i.center.z}}});
      r.push_back(j);
    }
    return json{{"softBodies", r}, {"count", softBodyCount()}};
  });
  registerCommand("softbody.bench", "softbody.bench <entity> [steps]: the soft body's solver cost on one thread (ms per physics step)", [](auto& a) {
    Entity* e = a.size() > 1 ? kit::entityArg(a[1]) : nullptr;
    SoftBody* s = e ? e->get<SoftBody>() : nullptr;
    BodyId b = s ? s->body : NO_BODY;
    if (b == NO_BODY) return fail("softbody.bench <entity with a live SoftBody> [steps]");
    int n = a.size() > 2 ? std::stoi(a[2]) : 200;
    return json{{"msPerStep", softBodyBench(b, n)}, {"steps", n}, {"verts", softBodyVertexCount(b)}};
  });
  registerCommand("softbody.debug", "softbody.debug [on|off] [entity]: draw soft-body edges (green: fine, blue: stretched, yellow-red: bent for good)", [](auto& a) {
    bool on = a.size() < 2 || a[1] == "on" || a[1] == "1";
    if (a.size() > 2) {
      if (Entity* e = kit::entityArg(a[2])) debugOn()[e->id] = on;
    } else g_debugAll = on;
    return json{{"debug", on}};
  });
}

}  // namespace kosmos
