// physics_shapes.cpp (parity1): colliders from models. Cylinder, triangle-mesh and convex-hull shapes (Jolt), an
// approximate convex decomposition, a model's triangles read from its glTF file (so dedicated servers have them too),
// and the RigidBody -> shape/BodyDesc glue every place that makes RigidBody bodies uses (app.cpp, flight_realm.cpp).
#include "physics_internal.h"
// (physics_internal.h first: Jolt)
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <cgltf.h>
#include <glad/gl.h>

#include <filesystem>
#include <numeric>

#include "assets.h"
#include "graphics.h"
#include "physics_components.h"

namespace kosmos {
using namespace JPH;

// ---- Jolt shapes ------------------------------------------------------------------------------------------------------
ShapePtr makeCylinderShape(float hh, float r) {
  hh = std::max(hh, 0.01f), r = std::max(r, 0.01f);
  auto p = std::make_shared<PhysShape>();
  p->s = new CylinderShape(hh, r, std::min(cDefaultConvexRadius, std::min(hh, r) * 0.5f));
  return p;
}

ShapePtr makeTriangleShape(const std::vector<vec3>& v, const std::vector<u32>& idx) {
  if (idx.size() < 3 || v.empty()) return nullptr;
  VertexList verts;
  verts.reserve(v.size());
  for (auto& p : v) verts.push_back(Float3(p.x, p.y, p.z));
  IndexedTriangleList tris;
  tris.reserve(idx.size() / 3);
  for (size_t i = 0; i + 2 < idx.size(); i += 3)
    if (idx[i] < v.size() && idx[i + 1] < v.size() && idx[i + 2] < v.size()) tris.push_back(IndexedTriangle(idx[i], idx[i + 1], idx[i + 2], 0));
  MeshShapeSettings s(std::move(verts), std::move(tris));
  s.Sanitize();   // drops degenerate and duplicate triangles
  if (s.mIndexedTriangles.empty()) return nullptr;
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = r.Get();
  return p;
}

static RefConst<Shape> hullOf(const std::vector<vec3>& pts) {
  if (pts.size() < 4) return nullptr;
  Array<Vec3> jp;
  jp.reserve(pts.size());
  for (auto& p : pts) jp.push_back(toJ(p));
  ConvexHullShapeSettings s(jp, cDefaultConvexRadius);
  auto r = s.Create();
  if (r.HasError()) return nullptr;   // flat, or too few distinct points
  return r.Get();
}

ShapePtr makeConvexHullShape(const std::vector<vec3>& pts) {
  auto h = hullOf(pts);
  if (!h) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = h;
  return p;
}

// Decomposition: own code, a small greedy cousin of V-HACD's plane search. Groups of triangles start as the mesh's
// connected pieces (welded by position). While there are fewer than maxHulls, every group's best cut is looked for:
// planes across each axis at 1/8 .. 7/8 of its box, triangles clipped at the plane, the cut that leaves the smallest
// sum of the two hulls' volumes. The group whose best cut saves the most volume is cut; it stops early when no cut
// saves 2% of a hull (a convex model stays one hull). Each group becomes one hull. Deterministic.
namespace {
struct Tri3 {
  vec3 p[3];
};
using Soup = std::vector<Tri3>;
// the triangle's parts on each side of the plane dot(n, x) = d (Sutherland-Hodgman, then fans)
void clipTri(const Tri3& t, int axis, float d, Soup& below, Soup& above) {
  float s[3];
  int nb = 0;
  for (int i = 0; i < 3; i++) s[i] = t.p[i][axis] - d, nb += s[i] <= 0;
  if (nb == 3) return below.push_back(t);
  if (nb == 0) return above.push_back(t);
  vec3 lo[4], hi[4];
  int nl = 0, nh = 0;
  for (int i = 0; i < 3; i++) {
    int j = (i + 1) % 3;
    const vec3 &a = t.p[i], &b = t.p[j];
    if (s[i] <= 0) lo[nl++] = a;
    else hi[nh++] = a;
    if ((s[i] <= 0) != (s[j] <= 0)) {
      vec3 x = a + (b - a) * (s[i] / (s[i] - s[j]));
      lo[nl++] = x, hi[nh++] = x;
    }
  }
  for (int k = 1; k + 1 < nl; k++) below.push_back({{lo[0], lo[k], lo[k + 1]}});
  for (int k = 1; k + 1 < nh; k++) above.push_back({{hi[0], hi[k], hi[k + 1]}});
}
// a hull's points: the soup's corners (at most `cap`, evenly picked, for scoring)
std::vector<vec3> soupPoints(const Soup& s, size_t cap) {
  std::vector<vec3> pts;
  pts.reserve(std::min(s.size() * 3, cap));
  size_t n = s.size() * 3, step = std::max<size_t>(1, n / std::max<size_t>(cap, 1));
  for (size_t i = 0; i < n; i += step) pts.push_back(s[i / 3].p[i % 3]);
  return pts;
}
float hullVolume(const Soup& s, size_t cap = 1500) {
  auto h = hullOf(soupPoints(s, cap));
  return h ? h->GetVolume() : 0.0f;
}
struct Group {
  Soup tris;
  float volume = 0;
  // its best cut (worked out once)
  bool searched = false;
  float gain = 0;
  int axis = 0;
  float at = 0;
};
void bestCut(Group& g) {
  g.searched = true;
  g.gain = 0;
  if (g.tris.size() < 2 || g.volume <= 0) return;
  vec3 mn(1e30f), mx(-1e30f);
  for (auto& t : g.tris)
    for (auto& p : t.p) mn = glm::min(mn, p), mx = glm::max(mx, p);
  for (int axis = 0; axis < 3; axis++) {
    float ext = mx[axis] - mn[axis];
    if (ext <= 1e-5f) continue;
    for (int k = 1; k < 8; k++) {
      float d = mn[axis] + ext * k / 8.0f;
      Soup a, b;
      for (auto& t : g.tris) clipTri(t, axis, d, a, b);
      if (a.empty() || b.empty()) continue;
      float gain = g.volume - hullVolume(a) - hullVolume(b);
      if (gain > g.gain) g.gain = gain, g.axis = axis, g.at = d;
    }
  }
}
}  // namespace

ShapePtr makeConvexHullsShape(const std::vector<vec3>& verts, const std::vector<u32>& idx, int maxHulls, int* hullCount) {
  if (hullCount) *hullCount = 0;
  size_t nt = idx.size() / 3;
  if (!nt || verts.empty()) return nullptr;
  maxHulls = std::clamp(maxHulls, 1, 64);
  if (maxHulls == 1) {
    auto p = makeConvexHullShape(verts);
    if (p && hullCount) *hullCount = 1;
    return p;
  }
  // weld positions (glTF splits vertices at UV/normal seams) so connectivity is real
  vec3 mn(1e30f), mx(-1e30f);
  for (auto& p : verts) mn = glm::min(mn, p), mx = glm::max(mx, p);
  float q = std::max(glm::length(mx - mn) * 1e-5f, 1e-6f);
  std::unordered_map<u64, u32> weld;
  std::vector<u32> wid(verts.size());
  for (size_t i = 0; i < verts.size(); i++) {
    ivec3 c = ivec3(glm::floor((verts[i] - mn) / q + 0.5f));
    u64 k = (u64)(c.x & 0x1fffff) | ((u64)(c.y & 0x1fffff) << 21) | ((u64)(c.z & 0x1fffff) << 42);
    wid[i] = weld.try_emplace(k, (u32)weld.size()).first->second;
  }
  std::vector<u32> parent(weld.size());
  std::iota(parent.begin(), parent.end(), 0u);
  auto find = [&](u32 a) {
    while (parent[a] != a) a = parent[a] = parent[parent[a]];
    return a;
  };
  for (size_t t = 0; t < nt; t++) {
    u32 a = find(wid[idx[t * 3]]), b = find(wid[idx[t * 3 + 1]]), c = find(wid[idx[t * 3 + 2]]);
    parent[b] = a, parent[find(c)] = find(a);
  }
  std::unordered_map<u32, size_t> compOf;
  std::vector<Group> gs;
  for (size_t t = 0; t < nt; t++) {
    u32 r = find(wid[idx[t * 3]]);
    auto [it, fresh] = compOf.try_emplace(r, gs.size());
    if (fresh) gs.emplace_back();
    gs[it->second].tris.push_back({{verts[idx[t * 3]], verts[idx[t * 3 + 1]], verts[idx[t * 3 + 2]]}});
  }
  if ((int)gs.size() > maxHulls) {   // more pieces than hulls: one group, cut by planes
    Group all;
    for (auto& g : gs) all.tris.insert(all.tris.end(), g.tris.begin(), g.tris.end());
    gs.assign(1, std::move(all));
  }
  for (auto& g : gs) g.volume = hullVolume(g.tris);
  while ((int)gs.size() < maxHulls) {
    int best = -1;
    for (int i = 0; i < (int)gs.size(); i++) {
      if (!gs[i].searched) bestCut(gs[i]);
      if (gs[i].gain > gs[i].volume * 0.02f && (best < 0 || gs[i].gain > gs[best].gain)) best = i;
    }
    if (best < 0) break;   // no cut is worth it
    Group a, b;
    for (auto& t : gs[best].tris) clipTri(t, gs[best].axis, gs[best].at, a.tris, b.tris);
    a.volume = hullVolume(a.tris), b.volume = hullVolume(b.tris);
    gs[best] = std::move(a);
    gs.push_back(std::move(b));
  }
  StaticCompoundShapeSettings cs;
  RefConst<Shape> only;
  int n = 0;
  for (auto& g : gs)
    if (auto h = hullOf(soupPoints(g.tris, 1u << 30))) cs.AddShape(Vec3::sZero(), Quat::sIdentity(), h), only = h, n++;
  if (hullCount) *hullCount = n;
  if (!n) return nullptr;
  auto p = std::make_shared<PhysShape>();
  if (n == 1) p->s = only;
  else {
    auto r = cs.Create();
    if (r.HasError()) return nullptr;
    p->s = r.Get();
  }
  return p;
}

// ---- a model's triangles ------------------------------------------------------------------------------------------------
static bool gltfTriangles(const std::string& file, std::vector<vec3>& verts, std::vector<u32>& idx, std::string& err) {
  cgltf_options opt{};
  cgltf_data* data = nullptr;
  if (cgltf_parse_file(&opt, file.c_str(), &data) != cgltf_result_success) return err = "cannot parse " + file, false;
  std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> hold(data, cgltf_free);
  if (cgltf_load_buffers(&opt, data, file.c_str()) != cgltf_result_success) return err = "cannot load the buffers of " + file, false;
  for (size_t ni = 0; ni < data->nodes_count; ni++) {
    cgltf_node& node = data->nodes[ni];
    if (!node.mesh) continue;
    mat4 W;
    cgltf_node_transform_world(&node, &W[0][0]);
    for (size_t pi = 0; pi < node.mesh->primitives_count; pi++) {
      cgltf_primitive& pr = node.mesh->primitives[pi];
      if (pr.type != cgltf_primitive_type_triangles) continue;
      cgltf_accessor* pos = nullptr;
      for (size_t a = 0; a < pr.attributes_count; a++)
        if (pr.attributes[a].type == cgltf_attribute_type_position) pos = pr.attributes[a].data;
      if (!pos) continue;
      u32 base = (u32)verts.size();
      for (size_t vi = 0; vi < pos->count; vi++) {
        float p[3] = {0, 0, 0};
        cgltf_accessor_read_float(pos, vi, p, 3);
        verts.push_back(vec3(W * vec4(p[0], p[1], p[2], 1)));
      }
      size_t nIdx = pr.indices ? pr.indices->count : pos->count;
      for (size_t k = 0; k + 2 < nIdx; k += 3)
        for (int c = 0; c < 3; c++) idx.push_back(base + (u32)(pr.indices ? cgltf_accessor_read_index(pr.indices, k + c) : k + c));
    }
  }
  if (idx.empty()) return err = "no triangles in " + file, false;
  return true;
}

// procedural models (no file): read the loaded model's GPU buffers (main thread, needs GL)
static bool gpuTriangles(const Model& m, std::vector<vec3>& verts, std::vector<u32>& idx) {
  if (!m.ready() || !m.vbo || !m.ibo || !assetsGlAlive()) return false;
  std::vector<ModelVertex> mv(m.vertexCount);
  std::vector<u32> ib(m.triangleCount * 3);
  glGetNamedBufferSubData(m.vbo, 0, mv.size() * sizeof(ModelVertex), mv.data());
  glGetNamedBufferSubData(m.ibo, 0, ib.size() * 4, ib.data());
  for (int ni : m.drawNodes) {
    const ModelNode& nd = m.nodes[ni];
    if (nd.mesh < 0) continue;
    for (const Primitive& p : m.meshes[nd.mesh].prims)
      for (u32 k = 0; k < p.indexCount; k++) {
        u32 vi = (u32)(p.baseVertex + (i32)ib[p.firstIndex + k]);
        if (vi >= mv.size()) continue;
        idx.push_back((u32)verts.size());
        verts.push_back(vec3(nd.global * vec4(mv[vi].pos, 1)));
      }
  }
  idx.resize(idx.size() / 3 * 3);
  return !idx.empty();
}

static i64 fileStamp(const std::string& f) {
  std::error_code ec;
  auto t = std::filesystem::last_write_time(f, ec);
  return ec ? -1 : (i64)t.time_since_epoch().count();
}

bool modelTriangles(const std::string& model, std::vector<vec3>& verts, std::vector<u32>& idx, std::string* err) {
  verts.clear(), idx.clear();
  std::string e;
  std::string file = assets().resolve(model);
  if (fileStamp(file) >= 0) {
    if (gltfTriangles(file, verts, idx, e)) return true;
  } else e = "no file " + file;
  verts.clear(), idx.clear();
  ModelRef m = assets().model(model);
  if (m && gpuTriangles(*m, verts, idx)) return true;
  if (err) *err = e;
  return false;
}

// ---- RigidBody --------------------------------------------------------------------------------------------------------
namespace {
struct ShapeCache {
  std::unordered_map<std::string, ShapePtr> shapes;   // null = failed (not retried until the file changes)
};
ShapeCache& shapeCache() {   // never destroyed: Jolt shapes must not be freed after Jolt shuts down at exit
  static ShapeCache* c = new ShapeCache;
  return *c;
}
}  // namespace

ShapePtr rigidBodyShape(const Entity& e, const RigidBody& rb, std::string* err) {
  switch (rb.shape) {
    case PropShape::Box: return makeBoxShape(glm::max(rb.size, vec3(0.005f)));
    case PropShape::Sphere: return makeSphereShape(std::max(rb.size.x, 0.005f));
    case PropShape::Capsule: return makeCapsuleShape(std::max(rb.size.y, 0.005f), std::max(rb.size.x, 0.005f));
    case PropShape::Cylinder: return makeCylinderShape(rb.size.y, rb.size.x);
    default: break;
  }
  MeshRenderer* mr = e.get<MeshRenderer>();
  if (!mr || mr->model.empty()) {
    if (err) *err = "Mesh/Convex shapes need a MeshRenderer with a model";
    return nullptr;
  }
  bool mesh = rb.shape == PropShape::Mesh && rb.motion != Motion::Dynamic;   // Jolt: dynamic bodies are convex
  int hulls = mesh ? 0 : std::clamp(rb.hulls, 1, 64);
  std::string file = assets().resolve(mr->model);
  i64 stamp = fileStamp(file);
  vec3 sc = e.scale;
  std::string key = strf("%s|%lld|%d|%.5f,%.5f,%.5f", mr->model.c_str(), (long long)stamp, hulls, sc.x, sc.y, sc.z);
  auto& C = shapeCache();
  if (auto it = C.shapes.find(key); it != C.shapes.end()) {
    if (!it->second && err) *err = "could not build a collider from " + mr->model;
    return it->second;
  }
  std::vector<vec3> verts;
  std::vector<u32> idx;
  std::string why;
  if (!modelTriangles(mr->model, verts, idx, &why)) {
    if (stamp < 0 && mr->ref && mr->ref->state.load() == AssetState::Loading) return nullptr;   // procedural: not built yet
    if (err) *err = why;
    KWARN("RigidBody on '%s': no collider from %s (%s)", e.name.c_str(), mr->model.c_str(), why.c_str());
    C.shapes[key] = nullptr;
    return nullptr;
  }
  for (auto& v : verts) v *= sc;
  if (sc.x * sc.y * sc.z < 0)   // mirrored: keep triangles facing out
    for (size_t i = 0; i + 2 < idx.size(); i += 3) std::swap(idx[i + 1], idx[i + 2]);
  int n = 0;
  ShapePtr s = mesh ? makeTriangleShape(verts, idx) : makeConvexHullsShape(verts, idx, hulls, &n);
  if (!s) KWARN("RigidBody on '%s': %s from %s failed", e.name.c_str(), mesh ? "mesh collider" : "convex hull", mr->model.c_str());
  else KLOG("collider for %s: %s, %zu triangles%s", mr->model.c_str(), mesh ? "mesh" : "convex", idx.size() / 3, mesh ? "" : strf(", %d hull(s)", n).c_str());
  if (C.shapes.size() > 512) C.shapes.clear();
  C.shapes[key] = s;
  if (!s && err) *err = "could not build a collider from " + mr->model;
  return s;
}

BodyDesc rigidBodyDesc(const Entity& e, const RigidBody& rb) {
  BodyDesc d;
  d.shape = rigidBodyShape(e, rb);
  if (!d.shape && (rb.shape == PropShape::Mesh || rb.shape == PropShape::Convex)) {
    MeshRenderer* mr = e.get<MeshRenderer>();
    bool waiting = mr && !mr->model.empty() && mr->ref && mr->ref->state.load() == AssetState::Loading && fileStamp(assets().resolve(mr->model)) < 0;
    if (!waiting) d.shape = makeBoxShape(glm::max(rb.size, vec3(0.005f)));   // nothing to build from: its box
  }
  d.pos = e.pos;
  d.rot = e.rot;
  d.motion = rb.motion;
  d.density = rb.density;
  d.friction = rb.friction;
  d.restitution = rb.restitution;
  d.layer = rb.layer;
  d.sensor = rb.isSensor;
  d.continuous = rb.continuous;
  d.user = e.id;
  return d;
}

}  // namespace kosmos
