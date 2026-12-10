// vehicle_damage.cpp: VehicleDamage (vehicle_damage.h): the deformable body of a vehicle and its dents.
// Sections: helpers (packing dents for saves and the network), the procedural body (shell, cabin, panels per slot),
// the copied glTF body, building and zones, offsets -> vertices, dents and impacts (from the physics' Hit events, on
// the machine that decides: offline or the server), stats / collision boxes / heat map, saving, drawing (the copy
// replaces the MeshRenderer's draw; Vehicle::draw asks vehicleDamageDrawMask), the frame hook and the commands.
#include "vehicle_internal.h"

#include <glad/gl.h>
#include <miniz.h>

#include <algorithm>
#include <sstream>

#include "graphics.h"
#include "net.h"
#include "vehicles.h"

namespace kosmos {

// ---- helpers ------------------------------------------------------------------------------------------------------------
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static std::string b64(const std::vector<u8>& d) {
  std::string s;
  for (size_t i = 0; i < d.size(); i += 3) {
    u32 v = u32(d[i]) << 16 | (i + 1 < d.size() ? u32(d[i + 1]) << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    s += B64[(v >> 18) & 63], s += B64[(v >> 12) & 63];
    s += i + 1 < d.size() ? B64[(v >> 6) & 63] : '=';
    s += i + 2 < d.size() ? B64[v & 63] : '=';
  }
  return s;
}
static std::vector<u8> unb64(const std::string& s) {
  int8_t T[256];
  memset(T, -1, sizeof T);
  for (int i = 0; i < 64; i++) T[(u8)B64[i]] = (int8_t)i;
  std::vector<u8> d;
  u32 v = 0;
  int bits = 0;
  for (char c : s) {
    int x = T[(u8)c];
    if (x < 0) continue;
    v = v << 6 | (u32)x, bits += 6;
    if (bits >= 8) bits -= 8, d.push_back(u8(v >> bits));
  }
  return d;
}
std::string packBlob(const std::vector<u8>& raw) {   // deflate + base64, raw size first
  if (raw.empty()) return "";
  mz_ulong n = mz_compressBound((mz_ulong)raw.size());
  std::vector<u8> out(4 + n);
  u32 sz = (u32)raw.size();
  memcpy(out.data(), &sz, 4);
  if (mz_compress2(out.data() + 4, &n, raw.data(), (mz_ulong)raw.size(), 6) != MZ_OK) return "";
  out.resize(4 + n);
  return b64(out);
}
std::vector<u8> unpackBlob(const std::string& s) {
  std::vector<u8> in = unb64(s), raw;
  if (in.size() < 4) return raw;
  u32 sz;
  memcpy(&sz, in.data(), 4);
  if (sz > (64u << 20)) return raw;
  raw.resize(sz);
  mz_ulong n = sz;
  if (mz_uncompress(raw.data(), &n, in.data() + 4, (mz_ulong)in.size() - 4) != MZ_OK || n != sz) raw.clear();
  return raw;
}
static void putVar(std::vector<u8>& b, u32 v) {
  while (v >= 128) b.push_back(u8(v | 128)), v >>= 7;
  b.push_back(u8(v));
}
static u32 getVar(const std::vector<u8>& b, size_t& i) {
  u32 v = 0;
  for (int s = 0; i < b.size() && s < 35; s += 7) {
    u8 c = b[i++];
    v |= u32(c & 127) << s;
    if (!(c & 128)) break;
  }
  return v;
}

// smooth value noise (-1..1): crumples a few tens of centimetres across
static float smoothNoise(vec3 p, u64 salt) {
  ivec3 i = ivec3(glm::floor(p));
  vec3 f = p - vec3(i);
  f = f * f * (3.0f - 2.0f * f);
  auto L = [&](int x, int y, int z) {
    u64 h = hash64(hashCombine(hashCombine((u64)(u32)(i.x + x), (u64)(u32)(i.y + y)), hashCombine((u64)(u32)(i.z + z), salt)));
    return (float)(h & 0xffff) / 32767.5f - 1.0f;
  };
  float x00 = glm::mix(L(0, 0, 0), L(1, 0, 0), f.x), x10 = glm::mix(L(0, 1, 0), L(1, 1, 0), f.x);
  float x01 = glm::mix(L(0, 0, 1), L(1, 0, 1), f.x), x11 = glm::mix(L(0, 1, 1), L(1, 1, 1), f.x);
  return glm::mix(glm::mix(x00, x10, f.y), glm::mix(x01, x11, f.y), f.z);
}

const char* partKindName(PartKind k) {
  static const char* n[] = {"Body", "Engine", "Gearbox", "Radiator", "Battery", "FuelTank", "Wheel", "Suspension", "Door", "Hood", "Trunk", "Bumper", "Light", "Window", "Seat", "Other"};
  return (int)k < 16 ? n[(int)k] : "Other";
}
PartKind partKindFrom(const std::string& s) {
  for (int i = 0; i < 16; i++)
    if (strcasecmp(partKindName((PartKind)i), s.c_str()) == 0) return (PartKind)i;
  if (s == "fuel_tank" || s == "tank") return PartKind::FuelTank;
  return PartKind::Other;
}
static bool isPanel(PartKind k) {
  return k == PartKind::Door || k == PartKind::Hood || k == PartKind::Trunk || k == PartKind::Bumper || k == PartKind::Light || k == PartKind::Window;
}

static std::vector<CrumpleZone> defaultZones() {
  return {{"roof", vec3(-9, 1.15f, -9), vec3(9, 9, 9), 1.5f, 0.22f},
          {"front", vec3(-9, -9, -9), vec3(9, 9, -0.42f), 1.0f, 0.55f},
          {"rear", vec3(-9, -9, 0.55f), vec3(9, 9, 9), 1.1f, 0.45f},
          {"cabin", vec3(-9, -9, -0.42f), vec3(9, 9, 0.55f), 2.2f, 0.16f}};
}
static json zonesJson(const std::vector<CrumpleZone>& zs) {
  json a = json::array();
  for (auto& z : zs) a.push_back({{"name", z.name}, {"min", {z.min.x, z.min.y, z.min.z}}, {"max", {z.max.x, z.max.y, z.max.z}}, {"stiffness", z.stiffness}, {"limit", z.limit}});
  return a;
}
static std::vector<CrumpleZone> zonesFrom(const json& a) {
  std::vector<CrumpleZone> zs;
  if (!a.is_array()) return zs;
  for (auto& j : a) {
    CrumpleZone z;
    z.name = j.value("name", "zone");
    if (j.contains("min") && j["min"].size() == 3) z.min = vec3(j["min"][0], j["min"][1], j["min"][2]);
    if (j.contains("max") && j["max"].size() == 3) z.max = vec3(j["max"][0], j["max"][1], j["max"][2]);
    z.stiffness = j.value("stiffness", 1.0f);
    z.limit = j.value("limit", 0.3f);
    zs.push_back(z);
  }
  return zs;
}
static const CrumpleZone* zoneAt(const VehicleDamage& d, vec3 n) {
  for (auto& z : d.zones)
    if (glm::all(glm::greaterThanEqual(n, z.min)) && glm::all(glm::lessThanEqual(n, z.max))) return &z;
  return nullptr;
}

// ---- shared ---------------------------------------------------------------------------------------------------------------
VehicleDamage* damageOf(Entity& e) { return e.get<VehicleDamage>(); }
Vehicle* vehicleOf(Entity& e) { return e.get<Vehicle>(); }
bool authority() { return net::role() != NetRole::Client; }
WorldXf frameXfOf(const Scene& sc) { return sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{}; }
bool vehiclePose(Entity& e, dvec3& pos, dquat& rot) {
  Vehicle* v = vehicleOf(e);
  if (v && v->alive() && physics().transform(v->body, pos, rot)) return true;
  pos = e.pos, rot = e.rot;
  return false;
}
Entity* vehicleArg(Scene& sc, const std::vector<std::string>& a, size_t i) {
  if (i < a.size()) {
    Entity* e = kit::entityArg(a[i]);
    if (e && e->get<Vehicle>()) return e;
  }
  Engine& en = engine();
  Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
  Entity* best = nullptr;
  double bd = 1e18;
  for (auto& [id, e] : sc.entities()) {
    Vehicle* v = e->get<Vehicle>();
    if (!v) continue;
    Script* s = e->get<Script>();
    if (pe && s && s->props.value("driver", 0u) == pe->id) return e.get();
    double d = pe ? glm::distance(e->pos, pe->pos) : (double)id;
    if (d < bd) bd = d, best = e.get();
  }
  return best;
}
int slotIndex(VehicleDamageRt& r, const std::string& slot) {
  for (size_t i = 0; i < r.slots.size(); i++)
    if (r.slots[i] == slot) return (int)i;
  return -1;
}
VehiclePart* vehicleSlot(Entity& v, const std::string& slot) {
  Scene& sc = engine().scene;
  for (u32 c : v.children)
    if (Entity* ce = sc.get(c))
      if (VehiclePart* p = ce->get<VehiclePart>(); p && p->slot == slot) return p;
  return nullptr;
}
std::vector<VehiclePart*> vehicleParts(Entity& v) {
  Scene& sc = engine().scene;
  std::vector<VehiclePart*> out;
  for (u32 c : v.children)
    if (Entity* ce = sc.get(c))
      if (VehiclePart* p = ce->get<VehiclePart>()) out.push_back(p);
  return out;
}

// ---- the procedural body --------------------------------------------------------------------------------------------------
namespace {
enum Mat { M_PAINT, M_DARK, M_GLASS, M_PLASTIC, M_HEAD, M_TAIL, M_BROKEN, M_METAL, M_COUNT };

struct ProcBuild {
  VehicleDamageRt& r;
  std::map<std::pair<int, int>, std::vector<u32>> lists;   // (tag, material) -> triangles
  std::function<int(vec3)> matAt;                          // the shell: dark where panels cover it
  explicit ProcBuild(VehicleDamageRt& rt) : r(rt) {}
  // a bilinear patch, subdivided to `cell`, counter-clockwise seen from outside (normal = (p10-p00) x (p01-p00))
  void patch(vec3 p00, vec3 p10, vec3 p01, vec3 p11, float cell, int mat, int tag) {
    int nu = std::clamp((int)std::ceil(glm::distance(p00, p10) / cell), 1, 64), nv = std::clamp((int)std::ceil(glm::distance(p00, p01) / cell), 1, 64);
    vec3 n = glm::cross(p10 - p00, p01 - p00);
    n = glm::length(n) > 1e-9f ? glm::normalize(n) : vec3(0, 1, 0);
    u32 base = (u32)r.verts.size();
    for (int j = 0; j <= nv; j++)
      for (int i = 0; i <= nu; i++) {
        float u = i / (float)nu, v = j / (float)nv;
        vec3 p = glm::mix(glm::mix(p00, p10, u), glm::mix(p01, p11, u), v);
        ModelVertex mv{};
        mv.pos = p;
        mv.normal = packSnorm10(n);
        vec3 t = glm::normalize(p10 - p00);
        mv.tangent = packSnorm10(t, 1);
        mv.uv = vec2(u, v);
        r.verts.push_back(mv);
        r.tag.push_back(tag);
      }
    for (int j = 0; j < nv; j++)
      for (int i = 0; i < nu; i++) {
        u32 a = base + j * (nu + 1) + i, b = a + 1, c = a + nu + 1, d = c + 1;
        int m = mat;
        if (matAt) {
          vec3 ctr = (r.verts[a].pos + r.verts[d].pos) * 0.5f;
          m = matAt(ctr) >= 0 ? matAt(ctr) : mat;
        }
        auto& L = lists[{tag, m}];
        L.insert(L.end(), {a, b, d, a, d, c});
      }
  }
  void box(vec3 c, quat q, vec3 h, float cell, int mat, int tag) {
    static const int U[3][2] = {{1, 2}, {2, 0}, {0, 1}};   // for +axis a: (u, v) with u x v = +a
    for (int a = 0; a < 3; a++)
      for (int s = -1; s <= 1; s += 2) {
        int ua = s > 0 ? U[a][0] : U[a][1], va = s > 0 ? U[a][1] : U[a][0];
        vec3 n(0), u(0), v(0);
        n[a] = (float)s, u[ua] = 1, v[va] = 1;
        vec3 p00 = n * h[a] - u * h[ua] - v * h[va];
        vec3 p10 = p00 + u * 2.0f * h[ua], p01 = p00 + v * 2.0f * h[va], p11 = p10 + v * 2.0f * h[va];
        patch(c + q * p00, c + q * p10, c + q * p01, c + q * p11, cell, mat, tag);
      }
  }
  void finish() {
    DynMesh& m = r.dyn;
    m.verts = r.verts;
    m.idx.clear(), m.prims.clear();
    for (auto& [k, L] : lists) {
      DynMesh::Prim p;
      p.first = (u32)m.idx.size(), p.count = (u32)L.size(), p.material = k.second, p.tag = k.first;
      m.idx.insert(m.idx.end(), L.begin(), L.end());
      m.prims.push_back(p);
    }
    r.tris = m.idx;
  }
};

}  // namespace

// the cabin of a car or truck: a frustum on top of the chassis box (also used by vehicle_parts.cpp for window slots)
CabinShape cabinShape(const Vehicle& v) {
  CabinShape c;
  const VehicleDesc& d = v.d;
  vec3 hs = d.halfSize;
  if (d.type != VehicleType::Wheeled || v.trailer) return c;
  c.on = true;
  c.y0 = hs.y;
  c.y1 = hs.y + std::max(0.3f, hs.y * 1.35f);
  c.xb = hs.x * 0.86f, c.xt = hs.x * 0.76f;
  c.zb = vec2(-0.36f, 0.56f) * hs.z, c.zt = vec2(-0.16f, 0.42f) * hs.z;
  return c;
}
// the frustum's corners: [0..3] bottom (fl, fr, rl, rr), [4..7] top
static void cabinCorners(const CabinShape& c, vec3 out[8]) {
  out[0] = vec3(-c.xb, c.y0, c.zb.x), out[1] = vec3(c.xb, c.y0, c.zb.x), out[2] = vec3(-c.xb, c.y0, c.zb.y), out[3] = vec3(c.xb, c.y0, c.zb.y);
  out[4] = vec3(-c.xt, c.y1, c.zt.x), out[5] = vec3(c.xt, c.y1, c.zt.x), out[6] = vec3(-c.xt, c.y1, c.zt.y), out[7] = vec3(c.xt, c.y1, c.zt.y);
}

static int panelMaterial(const VehiclePart& p) {
  switch (p.kind) {
    case PartKind::Bumper: return M_PLASTIC;
    case PartKind::Window: return M_GLASS;
    case PartKind::Light: return (p.slot.size() >= 2 && p.slot[p.slot.size() - 2] == 'r') || p.slot == "light_r" ? M_TAIL : M_HEAD;   // light_rl, light_rr, light_r
    default: return M_PAINT;
  }
}

static void buildProcedural(Scene& sc, Entity& e, VehicleDamage& d, VehicleDamageRt& r) {
  Vehicle* v = vehicleOf(e);
  vec3 hs = v ? v->d.halfSize : vec3(0.9f, 0.35f, 2.1f);
  r.half = hs;
  vec3 paint = d.paint != vec3(0) ? d.paint : v ? v->color : vec3(0.7f, 0.1f, 0.1f);
  ProcBuild b(r);
  // panels: thin boxes at their slots (slot space = the slot entity's pose in the vehicle)
  struct PanelBox { quat q; vec3 c, h; int tag; };
  std::vector<PanelBox> covers;
  for (auto* p : vehicleParts(e)) {
    if (!isPanel(p->kind) || !p->entity) continue;
    int tag = (int)r.slots.size();
    r.slots.push_back(p->slot);
    quat q = quat(p->entity->rot);
    vec3 c = vec3(p->entity->pos);
    int mat = panelMaterial(*p);
    float cell = p->kind == PartKind::Light ? 0.5f : 0.09f;
    b.box(c, q, p->size, cell, mat, tag);
    if (p->kind == PartKind::Hood || p->kind == PartKind::Trunk || p->kind == PartKind::Door) covers.push_back({q, c, p->size + vec3(0.03f), tag});
  }
  // the shell: the chassis box, dark (an engine bay, a door opening) where a panel covers it
  b.matAt = [&](vec3 x) {
    for (auto& cv : covers) {
      vec3 l = glm::inverse(cv.q) * (x - cv.c);
      if (std::abs(l.x) <= cv.h.x + 0.04f && std::abs(l.y) <= cv.h.y + 0.06f && std::abs(l.z) <= cv.h.z + 0.04f) return (int)M_DARK;
    }
    return -1;
  };
  b.box(vec3(0), quat(1, 0, 0, 0), hs, 0.1f, M_PAINT, -1);
  b.matAt = nullptr;
  // the cabin (cars, trucks): roof in paint, the rest dark (the windows are glass panels just outside it)
  CabinShape cab = v ? cabinShape(*v) : CabinShape{};
  r.cabin = cab.on;
  if (cab.on) {
    vec3 k[8];
    cabinCorners(cab, k);
    b.patch(k[6], k[7], k[4], k[5], 0.1f, M_PAINT, -1);    // roof (+y)
    b.patch(k[1], k[0], k[5], k[4], 0.1f, M_DARK, -1);     // front (-z)
    b.patch(k[2], k[3], k[6], k[7], 0.1f, M_DARK, -1);     // back (+z)
    b.patch(k[0], k[2], k[4], k[6], 0.1f, M_DARK, -1);     // left (-x)
    b.patch(k[3], k[1], k[7], k[5], 0.1f, M_DARK, -1);     // right (+x)
    r.cabinCenter = vec3(0, (cab.y0 + cab.y1) * 0.5f, (cab.zb.x + cab.zb.y) * 0.5f);
    r.cabinHalf = vec3(cab.xb, (cab.y1 - cab.y0) * 0.5f, (cab.zb.y - cab.zb.x) * 0.5f);
  }
  if (v && v->d.type == VehicleType::Tracked) {   // a turret and a barrel
    b.box(vec3(0, hs.y * 1.55f, hs.z * 0.1f), quat(1, 0, 0, 0), vec3(hs.x * 0.55f, hs.y * 0.55f, hs.z * 0.38f), 0.12f, M_PAINT, -1);
    b.box(vec3(0, hs.y * 1.55f, -hs.z * 0.75f), quat(1, 0, 0, 0), vec3(0.09f, 0.09f, hs.z * 0.55f), 0.15f, M_METAL, -1);
  }
  b.finish();
  // materials
  auto& M = r.dyn.mats;
  M.assign(M_COUNT, PbrMaterial{});
  M[M_PAINT] = makeMaterial(paint, 0.55f, 0.32f);
  M[M_DARK] = makeMaterial(vec3(0.035f), 0.2f, 0.85f);
  M[M_GLASS] = makeMaterial(vec3(0.08f, 0.1f, 0.12f), 0.1f, 0.05f);
  M[M_PLASTIC] = makeMaterial(vec3(0.05f), 0, 0.6f);
  M[M_HEAD] = makeMaterial(vec3(0.95f, 0.95f, 0.88f), 0.1f, 0.15f, vec3(0.4f, 0.4f, 0.35f));
  M[M_TAIL] = makeMaterial(vec3(0.7f, 0.03f, 0.03f), 0.1f, 0.2f, vec3(0.3f, 0.0f, 0.0f));
  M[M_BROKEN] = makeMaterial(vec3(0.12f), 0.3f, 0.7f);
  M[M_METAL] = makeMaterial(vec3(0.25f), 0.8f, 0.4f);
  r.gltf = false;
  (void)sc;
}

// ---- the copied glTF body -----------------------------------------------------------------------------------------------
static bool buildGltf(Scene&, Entity& e, VehicleDamage&, VehicleDamageRt& r, const Model& src) {
  if (!src.ready() || !src.vbo || src.skinned || !assetsGlAlive() || engine().server) return false;
  r.verts.resize(src.vertexCount);
  std::vector<u32> ib(src.triangleCount * 3);
  glGetNamedBufferSubData(src.vbo, 0, r.verts.size() * sizeof(ModelVertex), r.verts.data());
  glGetNamedBufferSubData(src.ibo, 0, ib.size() * 4, ib.data());
  auto m = std::make_shared<Model>();
  m->path = src.path;
  m->meshes = src.meshes;
  m->materials = src.materials;
  m->nodes = src.nodes;
  m->drawNodes = src.drawNodes;
  m->bmin = src.bmin - vec3(0.3f), m->bmax = src.bmax + vec3(0.3f);
  m->vertexCount = src.vertexCount, m->triangleCount = src.triangleCount;
  glCreateBuffers(1, &m->vbo);
  glNamedBufferStorage(m->vbo, r.verts.size() * sizeof(ModelVertex), r.verts.data(), GL_DYNAMIC_STORAGE_BIT);
  glCreateBuffers(1, &m->ibo);
  glNamedBufferStorage(m->ibo, ib.size() * 4, ib.data(), 0);
  m->state = AssetState::Ready;
  size_t n = r.verts.size();
  r.nodeOf.assign(n, -1);
  r.rest.assign(n, vec3(0));
  r.meshRest.assign(n, vec3(0));
  r.toMesh.assign(n, mat3(1));
  r.tag.assign(n, -1);
  r.tris.clear();
  vec3 sc = e.scale;
  // slots by node name: a node whose name holds a panel slot's name ("Hood", "door_l", "slot_light_fl") is that panel
  r.nodeTag.assign(src.nodes.size(), -1);
  for (auto* p : vehicleParts(e)) {
    if (!isPanel(p->kind)) continue;
    int tag = (int)r.slots.size();
    r.slots.push_back(p->slot);
    std::string want = p->slot;
    std::transform(want.begin(), want.end(), want.begin(), ::tolower);
    for (size_t ni = 0; ni < src.nodes.size(); ni++) {
      std::string nm = src.nodes[ni].name;
      std::transform(nm.begin(), nm.end(), nm.begin(), ::tolower);
      if (r.nodeTag[ni] < 0 && nm.find(want) != std::string::npos) r.nodeTag[ni] = tag;
    }
  }
  for (int ni : src.drawNodes) {
    const ModelNode& nd = src.nodes[ni];
    if (nd.mesh < 0) continue;
    mat4 G = glm::scale(mat4(1), sc) * nd.global;
    mat3 inv = glm::inverse(mat3(G));
    for (const Primitive& p : src.meshes[nd.mesh].prims)
      for (u32 k = 0; k + 2 < p.indexCount; k += 3) {
        for (int t = 0; t < 3; t++) {
          u32 vi = (u32)(p.baseVertex + (i32)ib[p.firstIndex + k + t]);
          if (vi >= n) continue;
          r.tris.push_back(vi);
          if (r.nodeOf[vi] >= 0) continue;
          r.nodeOf[vi] = ni;
          r.meshRest[vi] = r.verts[vi].pos;
          r.rest[vi] = vec3(G * vec4(r.verts[vi].pos, 1));
          r.toMesh[vi] = inv;
          r.tag[vi] = r.nodeTag[ni];
        }
      }
  }
  if (r.tris.size() % 3) r.tris.resize(r.tris.size() / 3 * 3);
  r.model = m;
  r.source = &src;
  r.sourceVersion = src.version;
  r.gltf = true;
  vec3 mn(1e30f), mx(-1e30f);
  for (auto& p : r.rest) mn = glm::min(mn, p), mx = glm::max(mx, p);
  r.half = glm::max(glm::abs(mn), glm::abs(mx));
  if (Vehicle* v = vehicleOf(e)) r.half = v->d.halfSize;
  return true;
}

// ---- building ---------------------------------------------------------------------------------------------------------------
static std::string bodyKey(Entity& e, VehicleDamage& d) {
  std::ostringstream k;
  Vehicle* v = vehicleOf(e);
  MeshRenderer* mr = e.get<MeshRenderer>();
  if (mr && !mr->model.empty()) k << "gltf:" << mr->model << "@" << (mr->ref ? mr->ref->version : 0) << " " << e.scale.x;
  else if (v) k << "proc:" << (int)v->d.type << " " << v->d.halfSize.x << " " << v->d.halfSize.y << " " << v->d.halfSize.z << " " << v->trailer << " " << v->color.x
               << v->color.y << v->color.z << " " << d.paint.x << d.paint.y << d.paint.z;
  for (auto* p : vehicleParts(e))
    if (isPanel(p->kind) && p->entity)
      k << "|" << p->slot << (int)p->kind << " " << p->entity->pos.x << " " << p->entity->pos.y << " " << p->entity->pos.z << " " << p->entity->rot.w << p->entity->rot.x
        << " " << p->size.x << p->size.y << p->size.z;
  return k.str();
}

static void applyBlob(VehicleDamageRt& r, const std::string& blob);

void bodyEnsure(Scene& sc, Entity& e, VehicleDamage& d) {
  if (!d.rt) d.rt = std::make_shared<VehicleDamageRt>();
  VehicleDamageRt& r = *d.rt;
  std::string key = bodyKey(e, d);
  MeshRenderer* mr = e.get<MeshRenderer>();
  bool wantGltf = mr && !mr->model.empty();
  if (wantGltf && (!mr->ref || !mr->ref->ready())) return;   // (waits for the model)
  if (key == r.builtFrom && (r.model || engine().server)) return;
  std::string keepBlob = r.blob;
  std::vector<float> savedRest = r.savedRest;
  std::vector<u8> savedState = r.savedState;
  nodeBeamRemove(r);
  VehicleDamageRt fresh;
  fresh.blob = keepBlob;
  fresh.pendingBlob = r.pendingBlob.empty() ? keepBlob : r.pendingBlob;
  fresh.savedRest = savedRest, fresh.savedState = savedState;
  r = std::move(fresh);
  r.builtFrom = key;
  if (wantGltf) {
    if (!buildGltf(sc, e, d, r, *mr->ref)) return;
  } else {
    buildProcedural(sc, e, d, r);
    for (size_t i = 0; i < r.verts.size(); i++) r.rest.push_back(r.verts[i].pos);
    r.meshRest = r.rest;
    r.toMesh.assign(r.rest.size(), mat3(1));
    if (r.dyn.create()) r.model = r.dyn.model;
  }
  r.restNormals.resize(r.verts.size());
  for (size_t i = 0; i < r.verts.size(); i++) r.restNormals[i] = r.verts[i].normal;
  {   // the normal of each place (vertices of several faces at one corner share it, so dents never open seams)
    std::unordered_map<u64, vec3> sum;
    auto key = [](vec3 p) {
      ivec3 q = ivec3(glm::round(p * 500.0f));
      return hashCombine(hashCombine((u64)(u32)q.x, (u64)(u32)q.y), (u64)(u32)q.z);
    };
    for (size_t i = 0; i < r.rest.size(); i++) sum[key(r.rest[i])] += unpackSnorm10(r.restNormals[i]);
    r.weldN.resize(r.rest.size());
    for (size_t i = 0; i < r.rest.size(); i++) {
      vec3 n = sum[key(r.rest[i])];
      r.weldN[i] = glm::length(n) > 1e-4f ? glm::normalize(n) : vec3(0);
    }
  }
  r.off.assign(r.rest.size(), vec3(0));
  // crumple zone per vertex
  if (d.zones.empty()) d.zones = defaultZones();
  r.limit.resize(r.rest.size()), r.stiff.resize(r.rest.size());
  vec3 h = glm::max(r.half, vec3(0.05f));
  for (size_t i = 0; i < r.rest.size(); i++) {
    const CrumpleZone* z = zoneAt(d, r.rest[i] / h);
    r.limit[i] = z ? z->limit : 0.3f;
    r.stiff[i] = z ? z->stiffness : 1.0f;
  }
  r.heatDirty = true;
  if (!r.pendingBlob.empty()) applyBlob(r, r.pendingBlob);
  r.pendingBlob.clear();
  bodyApplyOffsets(r);
  dentsChanged(e, d);
  r.blobDirty = false;
}

void bodyApplyOffsets(VehicleDamageRt& r) {
  size_t n = std::min(r.rest.size(), r.verts.size());
  std::vector<vec3> cur(n);
  for (size_t i = 0; i < n; i++) {
    cur[i] = r.rest[i] + r.off[i];
    r.verts[i].pos = r.meshRest[i] + r.toMesh[i] * r.off[i];
  }
  if (!r.gltf) {
    r.dyn.verts = r.verts;
    r.dyn.deformNormals(r.rest, cur, r.restNormals);
    for (size_t i = 0; i < n; i++) r.verts[i].normal = r.dyn.verts[i].normal;
    r.dyn.upload();
  } else if (r.model && r.model->vbo) {
    DynMesh tmp;   // (normals the same way, over the absolute triangles)
    tmp.verts = r.verts;
    tmp.idx = r.tris;
    tmp.deformNormals(r.rest, cur, r.restNormals);
    for (size_t i = 0; i < n; i++) r.verts[i].normal = tmp.verts[i].normal;
    glNamedBufferSubData(r.model->vbo, 0, r.verts.size() * sizeof(ModelVertex), r.verts.data());
  }
  r.heatDirty = true;
}

void bodyHideSlot(VehicleDamageRt& r, int tag, bool hidden) {
  if (tag < 0) return;
  if (!r.gltf) {
    bool changed = false;
    for (auto& p : r.dyn.prims)
      if (p.tag == tag && p.visible == hidden) p.visible = !hidden, changed = true;
    if (changed) r.dyn.syncPrims();
    return;
  }
  if (!r.model || !r.source) return;
  std::vector<int> dn;
  for (int ni : r.source->drawNodes) {
    int t = ni < (int)r.nodeTag.size() ? r.nodeTag[ni] : -1;
    bool hide = t == tag ? hidden : std::find(r.model->drawNodes.begin(), r.model->drawNodes.end(), ni) == r.model->drawNodes.end();
    if (!hide) dn.push_back(ni);
  }
  r.model->drawNodes = dn;
}

float meanDent(const VehicleDamageRt& r, int tag, vec3 c, vec3 h) {
  double s = 0;
  int n = 0;
  for (size_t i = 0; i < r.off.size(); i++) {
    if (tag != -2 && r.tag[i] != tag) continue;
    if (h.x >= 0 && glm::any(glm::greaterThan(glm::abs(r.rest[i] - c), h))) continue;
    s += glm::length(r.off[i]), n++;
  }
  return n ? (float)(s / n) : 0.0f;
}

// ---- dents ------------------------------------------------------------------------------------------------------------------
// everything in front of the struck plane (s < depth along dir) inside the footprint is pushed to the plane (things
// that stood out keep a little of their lead: a bumper stays on the outside); past the footprint it fades over
// `spread`; panels running along the blow (a hood, the wings) buckle out of their plane; a vertex's crumple zone caps
// how far it can go; smooth noise crumples it
struct DentResult {
  float maxPush = 0;
  std::vector<int> crushed;   // vertices pushed more than a centimetre
};
static DentResult dent(VehicleDamageRt& r, const VehicleDamage& d, vec3 p, vec3 dir, float depth, vec2 fmin, vec2 fmax, float spread) {
  DentResult out;
  dir = glm::normalize(dir);
  vec3 u = glm::normalize(glm::abs(dir.y) < 0.9f ? glm::cross(dir, vec3(0, 1, 0)) : glm::cross(dir, vec3(1, 0, 0)));
  vec3 v = glm::cross(dir, u);
  spread = std::max(spread, 0.02f);
  u64 salt = (u64)(std::abs(p.x) * 1000 + std::abs(p.z) * 7000);
  float behind = 2.5f * depth;   // the panels behind the crushed part fold over this length
  for (size_t i = 0; i < r.rest.size(); i++) {
    vec3 c = r.rest[i] + r.off[i];
    vec3 rel = c - p;
    float s = glm::dot(rel, dir);
    float keep = 0.4f * std::max(0.0f, -glm::dot(r.rest[i] - p, dir));
    float x = s - (depth - keep);   // < 0: in front of the crushed plane
    if (x >= behind) continue;
    float lu = glm::dot(rel, u), lv = glm::dot(rel, v);
    float ou = std::max({fmin.x - lu, lu - fmax.x, 0.0f}), ov = std::max({fmin.y - lv, lv - fmax.y, 0.0f});
    float outside = std::sqrt(ou * ou + ov * ov);
    if (outside >= spread) continue;
    float w = 1.0f - glm::smoothstep(0.0f, spread, outside);
    float room = r.limit[i] - glm::length(r.off[i]);
    if (room <= 0) continue;
    vec3 q = r.rest[i] * 4.0f;   // (crumples ~25 cm across)
    float fade = x < 0 ? 1.0f : 1.0f - x / std::max(behind, 1e-4f);
    float push = (std::max(0.0f, -x) * (1.0f + d.wrinkle * 0.6f * smoothNoise(q, salt)) + 0.15f * depth * fade) * w;
    // a panel along the blow folds outward (a hood, the wings); one across it is flattened and ripples a little
    vec3 n = i < r.weldN.size() ? r.weldN[i] : vec3(0);   // (one normal per place: the faces of a corner move together)
    float along = 1.0f - std::abs(glm::dot(n, dir));
    float buckle = depth * fade * w * d.wrinkle * (0.3f + 1.0f * along) * (0.5f + 0.5f * smoothNoise(q * 1.7f + vec3(17), salt + 1));
    if (push <= 0 && buckle <= 0) continue;
    push = std::min(push, room);
    r.off[i] += dir * push + n * buckle;
    float l = glm::length(r.off[i]);
    if (l > r.limit[i]) r.off[i] *= r.limit[i] / l;
    out.maxPush = std::max(out.maxPush, push);
    if (-x * w > 0.01f) out.crushed.push_back((int)i);   // (really crushed: in front of the plane, not just folding behind it)
  }
  return out;
}

float vehicleDent(Entity& e, vec3 point, vec3 dir, float depth, vec2 footprint, float spread) {
  VehicleDamage* d = damageOf(e);
  if (!d || !d->rt || d->rt->rest.empty() || glm::length(dir) < 1e-6f) return 0;
  DentResult r = dent(*d->rt, *d, point, dir, depth, -footprint, footprint, spread < 0 ? d->spread : spread);
  if (r.maxPush > 0) bodyApplyOffsets(*d->rt), dentsChanged(e, *d);
  return r.maxPush;
}

void vehicleImpact(Entity& e, dvec3 fp, vec3 fdir, float speed, float impulse, BodyId other) {
  VehicleDamage* d = damageOf(e);
  Vehicle* v = vehicleOf(e);
  if (!d || !d->enabled || !v) return;
  Scene& sc = engine().scene;
  if (!d->rt || d->rt->rest.empty()) bodyEnsure(sc, e, *d);
  if (!d->rt || d->rt->rest.empty()) return;
  VehicleDamageRt& r = *d->rt;
  dvec3 bp;
  dquat bq;
  vehiclePose(e, bp, bq);
  dquat iq = glm::inverse(bq);
  vec3 p = vec3(iq * (fp - bp));
  vec3 dir = glm::normalize(vec3(iq * dvec3(fdir)));
  float mass = v->d.mass;
  // energy taken by the crash: 1/2 m_eff v^2 with m_eff = J / ((1 + e) v)
  float energy = 0.5f * impulse * speed / 1.15f;
  // the struck area: the other body's bounds across the blow (a wall: all of the front; a pole: a strip)
  vec3 u = glm::normalize(glm::abs(dir.y) < 0.9f ? glm::cross(dir, vec3(0, 1, 0)) : glm::cross(dir, vec3(1, 0, 0)));
  vec3 w = glm::cross(dir, u);
  vec2 bmin(1e9f), bmax(-1e9f);   // the car's own extent across the blow, from the contact point
  for (auto& x : r.rest) {
    vec3 rel = x - p;
    vec2 q(glm::dot(rel, u), glm::dot(rel, w));
    bmin = glm::min(bmin, q), bmax = glm::max(bmax, q);
  }
  vec2 fmin = bmin, fmax = bmax;
  dvec3 omn, omx;
  if (other != NO_BODY && bodyBounds(other, omn, omx)) {
    vec2 a(1e9f), b(-1e9f);
    for (int c = 0; c < 8; c++) {
      dvec3 k((c & 1) ? omx.x : omn.x, (c & 2) ? omx.y : omn.y, (c & 4) ? omx.z : omn.z);
      vec3 rel = vec3(iq * (k - bp)) - p;
      vec2 q(glm::dot(rel, u), glm::dot(rel, w));
      a = glm::min(a, q), b = glm::max(b, q);
    }
    fmin = glm::max(a, bmin), fmax = glm::min(b, bmax);
    if (fmin.x > fmax.x) fmin.x = fmax.x = 0;
    if (fmin.y > fmax.y) fmin.y = fmax.y = 0;
  }
  float area = std::max(0.01f, (fmax.x - fmin.x + 2 * d->spread * 0.5f) * (fmax.y - fmin.y + 2 * d->spread * 0.5f));
  float face = std::max(0.05f, (bmax.x - bmin.x) * (bmax.y - bmin.y));
  float frac = std::clamp(area / face, 0.06f, 1.0f);
  const CrumpleZone* z = zoneAt(*d, p / glm::max(r.half, vec3(0.05f)));
  float k = std::max(0.05f, d->stiffness) * 1e6f * (z ? z->stiffness : 1.0f) * frac;
  float depth = d->deformScale * std::sqrt(2.0f * std::max(0.0f, energy - d->minImpact) / k);
  depth = std::min(depth, 1.2f);
  json report = {{"speed", speed}, {"kmh", speed * 3.6f}, {"impulse", impulse}, {"energy", energy}, {"depth", depth}, {"zone", z ? z->name : "-"},
                 {"point", {p.x, p.y, p.z}}, {"dir", {dir.x, dir.y, dir.z}}, {"footprint", {fmax.x - fmin.x, fmax.y - fmin.y}}, {"mass", mass}};
  DentResult dr;
  if (depth > 0.002f && d->mode == DamageMode::Mesh) {
    dr = dent(r, *d, p, dir, depth, fmin, fmax, d->spread);
    if (dr.maxPush > 0) bodyApplyOffsets(r);
  }
  report["dent"] = dr.maxPush;
  report["crushedVertices"] = (int)dr.crushed.size();
  d->impacts++;
  d->energy += energy;
  if (d->partsDamage && impulse > 1500) partsImpact(sc, e, *d, p, dir, impulse, speed, dr.crushed, report);
  dentsChanged(e, *d);
  r.lastImpact = report;
  r.lastImpactFrame = engine().frame;
  r.impactLog.push_back(report);
  if (r.impactLog.size() > 8) r.impactLog.erase(r.impactLog.begin());
  WorldXf fx = frameXfOf(sc);
  dvec3 wp = fx.toWorld(fp);
  kit::send(sc, "vehicleImpact", e.id, 0, json{{"pos", {wp.x, wp.y, wp.z}}, {"speed", speed}, {"impulse", impulse}, {"energy", energy}, {"depth", dr.maxPush},
                                               {"parts", report.value("parts", json::array())}});
  KLOG("vehicle %s: impact %.1f km/h, %.0f N s, %.0f kJ -> dent %.0f mm (%s)", e.name.c_str(), speed * 3.6f, impulse, energy / 1000, dr.maxPush * 1000,
       z ? z->name.c_str() : "-");
}

void vehicleHammer(Entity& e, vec3 point, float radius, float amount) {
  VehicleDamage* d = damageOf(e);
  if (!d || !d->rt) return;
  VehicleDamageRt& r = *d->rt;
  amount = std::clamp(amount, 0.0f, 1.0f);
  for (size_t i = 0; i < r.off.size(); i++) {
    float w = 1;
    if (radius > 0) {
      float dd = glm::distance(r.rest[i], point);
      if (dd > radius) continue;
      w = 1 - glm::smoothstep(radius * 0.5f, radius, dd);
    }
    r.off[i] *= 1.0f - amount * w;
    if (glm::length(r.off[i]) < 0.0015f) r.off[i] = vec3(0);
  }
  if (d->mode == DamageMode::NodeBeam) nodeBeamRepair(e, *d, point, radius, amount);
  bodyApplyOffsets(r);
  dentsChanged(e, *d);
}

// ---- after the dents changed: stats, the body slot's condition, saving, collision, heat map -----------------------------------
static void encodeBlob(VehicleDamageRt& r) {
  std::vector<u8> b;
  putVar(b, (u32)r.off.size());
  u32 last = 0;
  for (size_t i = 0; i < r.off.size(); i++) {
    ivec3 q = ivec3(glm::round(r.off[i] * 1000.0f));
    if (q == ivec3(0)) continue;
    putVar(b, (u32)i - last);
    last = (u32)i;
    for (int k = 0; k < 3; k++) {
      i16 x = (i16)std::clamp(q[k], -32000, 32000);
      b.push_back(u8(x & 255)), b.push_back(u8((x >> 8) & 255));
    }
  }
  r.blob = b.size() <= 2 ? std::string() : packBlob(b);
}
static void applyBlob(VehicleDamageRt& r, const std::string& blob) {
  std::fill(r.off.begin(), r.off.end(), vec3(0));
  if (blob.empty()) return;
  std::vector<u8> b = unpackBlob(blob);
  size_t i = 0;
  u32 n = getVar(b, i);
  if (n != r.off.size()) {
    KWARN("vehicle damage: saved dents are for a body of %u vertices, this one has %zu (left out)", n, r.off.size());
    return;
  }
  u32 at = 0;
  while (i < b.size()) {
    at += getVar(b, i);
    if (i + 6 > b.size() || at >= n) break;
    vec3 o;
    for (int k = 0; k < 3; k++) o[k] = (i16)(b[i + 2 * k] | (b[i + 2 * k + 1] << 8)) / 1000.0f;
    i += 6;
    r.off[at] = o;
  }
}

void dentsChanged(Entity& e, VehicleDamage& d) {
  if (!d.rt) return;
  VehicleDamageRt& r = *d.rt;
  float mx = 0;
  for (auto& o : r.off) mx = std::max(mx, glm::length(o));
  d.maxDent = mx;
  r.blobDirty = true;
  r.heatDirty = true;
  // the body slot: how straight the shell is
  if (VehiclePart* body = vehicleSlot(e, "body")) {
    float mean = meanDent(r, -1);
    body->condition = std::clamp(100.0f - mean * 1500.0f - mx * 60.0f, 0.0f, 100.0f);
  }
  // the chassis collision: the box (and cabin box) pulled in where the faces are crushed
  r.boxes.clear();
  vec3 h = r.half;
  vec3 lo = -h, hi = h;
  if (d.updateCollision && d.mode == DamageMode::Mesh) {
    for (int a = 0; a < 3; a++)
      for (int s = -1; s <= 1; s += 2) {
        double sum = 0;
        int n = 0;
        for (size_t i = 0; i < r.rest.size(); i++) {
          if (r.tag[i] != -1 || std::abs(r.rest[i][a] - s * h[a]) > 0.02f || r.rest[i].y > h.y + 0.02f) continue;
          sum += -s * r.off[i][a], n++;
        }
        float in = n ? (float)std::max(0.0, sum / n) * 0.9f : 0.0f;
        in = std::min(in, h[a] * 0.45f);
        if (s < 0) lo[a] += in;
        else hi[a] -= in;
      }
  }
  r.boxes.push_back({(lo + hi) * 0.5f, (hi - lo) * 0.5f});
  if (r.cabin) {
    vec3 cc = r.cabinCenter, ch = r.cabinHalf;
    if (d.updateCollision && d.mode == DamageMode::Mesh) {
      float roof = 0;
      int n = 0;
      for (size_t i = 0; i < r.rest.size(); i++)
        if (r.tag[i] == -1 && r.rest[i].y > cc.y + ch.y - 0.02f) roof += std::max(0.0f, -r.off[i].y), n++;
      float in = n ? std::min(roof / n * 0.9f, ch.y * 0.8f) : 0.0f;
      cc.y -= in * 0.5f, ch.y -= in * 0.5f;
    }
    r.boxes.push_back({cc, ch * vec3(0.98f, 1, 0.98f)});
  }
  r.boxesOn = NO_BODY;   // (applied by the frame hook on the live chassis)
}

// ---- heat map ---------------------------------------------------------------------------------------------------------------
static void buildHeat(VehicleDamageRt& r) {
  r.heatDirty = false;
  DynMesh& m = r.heat;
  size_t n = r.rest.size();
  m.verts.resize(n);
  std::vector<vec3> cur(n);
  for (size_t i = 0; i < n; i++) cur[i] = r.rest[i] + r.off[i];
  static const vec3 band[5] = {{0.15f, 0.75f, 0.25f}, {0.7f, 0.85f, 0.1f}, {1.0f, 0.65f, 0.05f}, {1.0f, 0.3f, 0.05f}, {0.9f, 0.05f, 0.05f}};
  std::vector<std::vector<u32>> L(5);
  for (size_t t = 0; t + 2 < r.tris.size(); t += 3) {
    float dd = 0;
    for (int k = 0; k < 3; k++) dd = std::max(dd, glm::length(r.off[r.tris[t + k]]));
    int b = dd < 0.005f ? 0 : dd < 0.03f ? 1 : dd < 0.08f ? 2 : dd < 0.18f ? 3 : 4;
    L[b].insert(L[b].end(), {r.tris[t], r.tris[t + 1], r.tris[t + 2]});
  }
  bool rebuild = !m.model || m.idx.size() != r.tris.size();
  m.idx.clear(), m.prims.clear();
  for (int b = 0; b < 5; b++) {
    DynMesh::Prim p;
    p.first = (u32)m.idx.size(), p.count = (u32)L[b].size(), p.material = b;
    m.idx.insert(m.idx.end(), L[b].begin(), L[b].end());
    m.prims.push_back(p);
  }
  if (m.mats.empty())
    for (int b = 0; b < 5; b++) {
      PbrMaterial pm = makeMaterial(band[b], 0, 0.7f, band[b] * 0.6f);
      pm.unlit = true;
      m.mats.push_back(pm);
    }
  for (size_t i = 0; i < n; i++) m.verts[i].uv = vec2(0);
  m.setPositions(cur, true);
  if (rebuild || !m.ready()) m.create();
  else {
    glNamedBufferSubData(m.model->ibo, 0, m.idx.size() * 4, m.idx.data());
    m.syncPrims();
    m.upload();
  }
}

// ---- saving -----------------------------------------------------------------------------------------------------------------
void VehicleDamage::save(json& j) const {
  j["zones"] = zonesJson(zones);
  if (rt) {
    if (rt->blobDirty) encodeBlob(*rt), rt->blobDirty = false;
    if (!rt->blob.empty()) j["dents"] = rt->blob;
  }
  nodeBeamSave(*this, j);
}
void VehicleDamage::load(Scene&, const json& j) {
  if (j.contains("zones")) {
    auto zs = zonesFrom(j["zones"]);
    if (!zs.empty()) zones = zs;
  }
  if (!rt) rt = std::make_shared<VehicleDamageRt>();
  std::string blob = j.value("dents", std::string());
  if (rt->blobDirty) encodeBlob(*rt), rt->blobDirty = false;
  if (blob != rt->blob) {
    rt->blob = blob;
    if (rt->rest.empty()) rt->pendingBlob = blob.empty() ? std::string() : blob;
    else {
      applyBlob(*rt, blob);
      bodyApplyOffsets(*rt);
      if (entity) dentsChanged(*entity, *this);
      rt->blobDirty = false;
    }
  }
  nodeBeamLoad(*this, j);
}
void VehicleDamage::onRemove(Scene&) {
  if (rt) nodeBeamRemove(*rt);
  rt.reset();
}
void VehicleDamage::onEdited(Scene&, const Field& f) {
  if (!rt) return;
  if (f.name == "mode" || f.name.rfind("beam", 0) == 0 || f.name == "shellMass" || f.name == "coupling") nodeBeamRemove(*rt);
  if (f.name == "paint") rt->builtFrom.clear();
  if (f.name == "updateCollision" && entity) dentsChanged(*entity, *this);
}

// ---- drawing ----------------------------------------------------------------------------------------------------------------
u32 vehicleDamageDrawMask(const Entity& ec) {
  Entity& e = const_cast<Entity&>(ec);
  VehicleDamage* d = damageOf(e);
  u32 m = 0;
  if (d && d->rt && d->rt->model && !d->rt->gltf) m |= 1;
  if (d)
    for (auto* p : vehicleParts(e))
      if (p->kind == PartKind::Wheel && p->wheel >= 0 && p->wheel < 30 && (p->item.empty() || !p->attached)) m |= 1u << (p->wheel + 1);
  return m;
}
bool vehicleDamageDrawsBody(const Entity& e) { return vehicleDamageDrawMask(e) & 1; }

static void drawBodies(const Scene& csc, FrameScene& fs) {
  Scene& sc = const_cast<Scene&>(csc);
  for (auto& [id, eu] : sc.entities()) {
    Entity& e = *eu;
    VehicleDamage* d = e.enabled ? damageOf(e) : nullptr;
    if (!d || !d->rt || !d->rt->model) continue;
    VehicleDamageRt& r = *d->rt;
    if (d->heatmap && r.heatDirty) buildHeat(r);
    const Model* draw = d->heatmap && r.heat.ready() ? r.heat.model.get() : r.model.get();
    if (r.gltf) {   // swap the MeshRenderer's draw for the dented copy
      for (auto& md : fs.models)
        if (md.entity == id && md.model == r.source) {
          if (d->heatmap && r.heat.ready()) md.model = r.heat.model.get(), md.scale = vec3(1);
          else md.model = r.model.get();
        }
      continue;
    }
    WorldXf xf = sc.world(&e);
    ModelDraw md;
    md.model = draw;
    md.pos = xf.pos;
    md.rot = xf.rot;
    md.entity = id;
    fs.models.push_back(md);
  }
  partsDraw(csc, fs);
}

// ---- the frame ----------------------------------------------------------------------------------------------------------------
namespace {
struct CrashTest {
  u32 vehicle = 0, obstacle = 0;
  vec3 dir{0};
  float speed = 0;
  double until = 0;
  bool hit = false;
};
std::vector<CrashTest> g_crash;
int g_stepHook = 0;
u32 g_stepGen = 0;

// before every physics step: crash-test sleds hold their speed and roll free until they hit
void crashStep(float) {
  Scene& sc = engine().scene;
  for (auto& c : g_crash) {
    Entity* e = sc.get(c.vehicle);
    Vehicle* v = e ? vehicleOf(*e) : nullptr;
    if (!v || !v->alive() || c.hit || engine().time > c.until) continue;
    physics().setVehicleInput(v->body, 0, 0, 0, 0);
    vec3 vel = physics().velocity(v->body);
    vec3 along = c.dir * glm::dot(vel, c.dir);
    physics().setVelocity(v->body, vel - along + c.dir * c.speed);
  }
}

void frameHook(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  Physics& P = physics();
  if (P.ready() && (g_stepGen != P.generation() || !g_stepHook)) {
    if (g_stepHook) P.removeStepHook(g_stepHook);
    g_stepHook = P.addStepHook(crashStep);
    g_stepGen = P.generation();
  }
  // actions: headlights (engine default L / pad D-pad right)
  if (actions().defaults("vehicle_lights").empty()) actions().bindings()["vehicle_lights"] = json::array({"key:L", "pad:Right"});
  std::vector<u32> ids;
  for (auto& [id, e] : sc.entities())
    if (e->get<VehicleDamage>()) ids.push_back(id);
  for (u32 id : ids) {
    Entity* e = sc.get(id);
    VehicleDamage* d = e ? damageOf(*e) : nullptr;
    if (!d) continue;
    bodyEnsure(sc, *e, *d);
    if (!d->rt) continue;
    VehicleDamageRt& r = *d->rt;
    // the driver toggles the lights
    if (Script* s = e->get<Script>()) {
      int local = localIndexOf(s->props.value("driver", 0u));
      if (local >= 0 && dt > 0 && actions().pressed("vehicle_lights", en.input, en.players[local].pad, en.gameInput)) {
        d->lights = !d->lights;
        if (net::role() == NetRole::Client) net::rpc(0, "vehicle.lights", json{{"car", id}, {"on", d->lights}});
      }
    }
    Vehicle* v = vehicleOf(*e);
    if (d->mode == DamageMode::NodeBeam) nodeBeamFrame(sc, *e, *d, dt);
    else if (r.shell != NO_BODY) nodeBeamRemove(r);
    // the chassis collision boxes on the live body
    if (v && v->alive() && r.boxesOn != v->body && !r.boxes.empty() && d->mode == DamageMode::Mesh) {
      if (vehicleSetChassisBoxes(v->body, r.boxes)) r.boxesOn = v->body;
    }
  }
  // impacts (the machine that decides; clients get the dents with the component)
  if (sc.playing && dt > 0 && authority()) {
    for (const ContactEvent& ev : P.events()) {
      if (ev.kind != ContactKind::Hit) continue;
      for (int side = 0; side < 2; side++) {
        u64 user = side ? ev.userB : ev.userA;
        BodyId mine = side ? ev.bodyB : ev.bodyA, other = side ? ev.bodyA : ev.bodyB;
        Entity* e = user ? sc.get((u32)user) : nullptr;
        Vehicle* v = e ? vehicleOf(*e) : nullptr;
        VehicleDamage* d = e ? damageOf(*e) : nullptr;
        if (!v || !d || !d->enabled || v->body != mine) continue;
        vec3 into = side ? ev.normal : -ev.normal;   // (the normal points from A to B)
        for (auto& c : g_crash)   // (the obstacle ends the run, not a bump on the way)
          if (c.vehicle == e->id && P.userOf(other) == c.obstacle) c.hit = true;
        vehicleImpact(*e, ev.point, into, ev.speed, ev.impulse, other);
      }
    }
  }
  std::erase_if(g_crash, [&](auto& c) { return en.time > c.until + 5 || !sc.get(c.vehicle); });
  partsFrame(sc, dt);
}

json fail(const std::string& m) { return json{{"error", m}}; }

}  // namespace

json damageJson(Entity& e) {
  VehicleDamage* d = damageOf(e);
  json j = {{"id", e.id}, {"name", e.name}};
  if (!d) return j.update(json{{"damage", false}}), j;
  j["mode"] = d->mode == DamageMode::Mesh ? "Mesh" : "NodeBeam";
  j["maxDentM"] = d->maxDent;
  j["energyKJ"] = d->energy / 1000;
  j["impacts"] = d->impacts;
  if (d->rt) {
    VehicleDamageRt& r = *d->rt;
    j["vertices"] = r.rest.size();
    j["meanDentMm"] = meanDent(r) * 1000;
    j["body"] = r.gltf ? "glTF copy" : "procedural";
    int dented = 0;
    for (auto& o : r.off) dented += glm::length(o) > 0.005f;
    j["dentedVertices"] = dented;
    json zs = json::object();   // the deepest dent in each crumple zone
    vec3 h = glm::max(r.half, vec3(0.05f));
    for (size_t i = 0; i < r.rest.size(); i++) {
      const CrumpleZone* z = zoneAt(*d, r.rest[i] / h);
      std::string n = z ? z->name : "-";
      zs[n] = std::max(zs.value(n, 0.0f), glm::length(r.off[i]));
    }
    j["zonesMaxM"] = zs;
    json boxes = json::array();
    for (auto& [c, hh] : r.boxes) boxes.push_back({{"center", {c.x, c.y, c.z}}, {"half", {hh.x, hh.y, hh.z}}});
    j["collision"] = boxes;
    if (!r.lastImpact.is_null()) j["lastImpact"] = r.lastImpact;
    json strongest;   // the hardest of the recent impacts (a crash test's, not the bump after it)
    for (auto& im : r.impactLog)
      if (strongest.is_null() || im.value("impulse", 0.0) > strongest.value("impulse", 0.0)) strongest = im;
    if (!strongest.is_null()) j["hardestImpact"] = strongest;
    j["impactCount"] = r.impactLog.size();
    j["blobBytes"] = r.blob.size();
  }
  if (d->mode == DamageMode::NodeBeam) j["nodeBeam"] = nodeBeamInfo(e, *d);
  json parts = json::array();
  for (auto* p : vehicleParts(e))
    if (p->condition < 99.9f || (p->item.empty() && p->kind != PartKind::Body))
      parts.push_back({{"slot", p->slot}, {"item", p->item}, {"condition", std::round(p->condition * 10) / 10}});
  j["damagedParts"] = parts;
  return j;
}

void vehicleRepairAll(Entity& e) {
  vehicleHammer(e, vec3(0), -1, 1);
  VehicleDamage* d = damageOf(e);
  if (d) d->maxDent = 0;
}

// ---- spawning ---------------------------------------------------------------------------------------------------------------
void vehicleDamageOnSpawn(Scene& sc, Entity& e, const std::string& kind) {
  if (!engine().project.value("vehicleDamage", true)) return;
  if (kind == "hover" || kind == "flyer") return;
  if (!e.get<VehicleDamage>()) sc.add<VehicleDamage>(&e);
  vehicleSetupParts(sc, e, kind);
}

void registerVehicleDamage() {
  {
    ComponentType t{"VehicleDamage", "Physics",
                    "Where the vehicle is hit is what deforms and breaks: dents (Mesh) or a soft-body node-beam shell (NodeBeam), crumple zones, parts damage. "
                    "The body is the MeshRenderer's model (copied) or a procedural one.",
                    {}, [] { return std::make_unique<VehicleDamage>(); }};
    t.fields = {
        enumField(KFIELD(VehicleDamage, mode, FieldType::Enum), {"Mesh", "NodeBeam"}),
        KFIELD(VehicleDamage, enabled, FieldType::Bool),
        KFIELD(VehicleDamage, stiffness, FieldType::Float, 0.1f, 100, "crush stiffness (MN/m): higher = smaller dents"),
        KFIELD(VehicleDamage, deformScale, FieldType::Float, 0, 5, "dents x this"),
        KFIELD(VehicleDamage, minImpact, FieldType::Float, 0, 100000, "J: knocks under this leave nothing"),
        KFIELD(VehicleDamage, spread, FieldType::Float, 0.02f, 2, "m: how far past the struck area a dent fades"),
        KFIELD(VehicleDamage, wrinkle, FieldType::Float, 0, 1, "crumple noise"),
        KFIELD(VehicleDamage, updateCollision, FieldType::Bool, 0, 0, "the chassis box shrinks where crushed"),
        KFIELD(VehicleDamage, partsDamage, FieldType::Bool, 0, 0, "impacts damage nearby parts and tear panels off"),
        KFIELD(VehicleDamage, simulate, FieldType::Bool, 0, 0, "fluids, temperatures and wear run"),
        KFIELD(VehicleDamage, heatmap, FieldType::Bool, 0, 0, "draw deformation colours"),
        KFIELD(VehicleDamage, lights, FieldType::Bool, 0, 0, "headlights on (vehicle_lights: L / pad D-pad right)"),
        KFIELD(VehicleDamage, paint, FieldType::Color, 0, 0, "procedural body colour (black: the Vehicle's colour)"),
        inGroup(KFIELD(VehicleDamage, beamRes, FieldType::Int, 2, 10, "lattice nodes across the width"), "Node-beam"),
        inGroup(KFIELD(VehicleDamage, beamYield, FieldType::Float, 0.001f, 0.5f, "strain where beams bend for good"), "Node-beam"),
        inGroup(KFIELD(VehicleDamage, beamBreak, FieldType::Float, 0.01f, 2, "strain where beams break"), "Node-beam"),
        inGroup(KFIELD(VehicleDamage, shellMass, FieldType::Float, 10, 5000, "kg of the soft shell"), "Node-beam"),
        inGroup(KFIELD(VehicleDamage, coupling, FieldType::Float, 0.05f, 1, "how hard the shell holds the core"), "Node-beam"),
        inGroup(KFIELD(VehicleDamage, maxDent, FieldType::Float, 0, 0, "deepest dent (m, read-only)"), "Stats"),
        inGroup(KFIELD(VehicleDamage, energy, FieldType::Float, 0, 0, "J absorbed (read-only)"), "Stats"),
        inGroup(KFIELD(VehicleDamage, impacts, FieldType::Int, 0, 0, "read-only"), "Stats"),
    };
    registerComponentType(t);
  }
  registerVehicleParts();
  addFrameModels(drawBodies);
  engine().addUpdateHook(frameHook);
  RpcOptions any;
  any.from = RpcFrom::AnyPeer;
  any.perSecond = 10;
  net::rpcRegister("vehicle.lights", [](const NetCall& c) {
    Entity* e = engine().scene.get(c.args.value("car", 0u));
    VehicleDamage* d = e ? damageOf(*e) : nullptr;
    if (d) d->lights = c.args.value("on", false);
  }, any);

  registerCommand("vehicle.damage", "vehicle.damage [entity] [impact x y z dx dy dz depth [w h]]: the vehicle's damage (dents per zone, last impact, damaged parts); or dent it by hand (vehicle space)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    if (!e) return fail("no vehicle");
    size_t i = a.size() > 1 && kit::entityArg(a[1]) == e ? 2 : 1;
    if (i < a.size() && a[i] == "impact") {
      if (a.size() < i + 8) return fail("vehicle.damage [entity] impact x y z dx dy dz depth [w h]");
      if (!damageOf(*e)) sc.add<VehicleDamage>(e), bodyEnsure(sc, *e, *damageOf(*e));
      vec3 p(std::stof(a[i + 1]), std::stof(a[i + 2]), std::stof(a[i + 3])), dir(std::stof(a[i + 4]), std::stof(a[i + 5]), std::stof(a[i + 6]));
      vec2 fp = a.size() > i + 9 ? vec2(std::stof(a[i + 8]), std::stof(a[i + 9])) : vec2(0.2f);
      float pushed = vehicleDent(*e, p, dir, std::stof(a[i + 7]), fp);
      json j = damageJson(*e);
      j["pushed"] = pushed;
      return j;
    }
    return damageJson(*e);
  });
  registerCommand("vehicle.crash", "vehicle.crash <km/h> [wall|pole] [entity] [force]: crash test (needs level ground ahead): a wall (or pole) 8 m ahead, the vehicle driven into it at that speed", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    if (!sc.playing) return fail("play first");
    float kmh = a.size() > 1 ? std::stof(a[1]) : 50;
    std::string what = a.size() > 2 && (a[2] == "pole" || a[2] == "wall") ? a[2] : "wall";
    Entity* e = vehicleArg(sc, a, a.size() > 2 && (a[2] == "pole" || a[2] == "wall") ? 3 : 2);
    Vehicle* v = e ? vehicleOf(*e) : nullptr;
    if (!v || !v->alive()) return fail("no live vehicle");
    Entity* fe = sc.get(e->parent);
    Terrain* t = fe ? fe->get<Terrain>() : nullptr;
    dvec3 pos;
    dquat rot;
    vehiclePose(*e, pos, rot);
    dvec3 up = t ? t->rt->upAt(pos) : dvec3(0, 1, 0);
    dvec3 fwd = rot * dvec3(0, 0, -1);
    fwd = glm::normalize(fwd - up * glm::dot(fwd, up));
    double dist = v->d.halfSize.z + 8.0;
    dvec3 at = pos + fwd * dist;
    dvec3 g = t ? t->rt->groundBelow(at) : at - up * 0.5;
    if (t) {   // a crash test needs a level run-up: over a hump the car hits the ground (and the parts) before the wall
      double lo = 1e9, hi = -1e9;
      for (double k = 0; k <= dist; k += 1.0) {
        double h = glm::dot(t->rt->groundBelow(pos + fwd * k), up);
        lo = std::min(lo, h), hi = std::max(hi, h);
      }
      if (hi - lo > 0.6 && !(a.size() > 4 && a[4] == "force"))
        return fail(strf("the ground ahead rises and falls %.1f m: turn to level ground (or add 'force')", hi - lo));
    }
    std::string name = what == "pole" ? "Crash pole" : "Crash wall";
    Entity* w = sc.find(name);
    if (!w) w = sc.create(name, e->parent);
    RigidBody* rb = w->get<RigidBody>() ? w->get<RigidBody>() : sc.add<RigidBody>(w);
    rb->motion = Motion::Static;
    rb->restitution = 0.2f;
    rb->friction = 0.6f;
    if (what == "pole") rb->shape = PropShape::Capsule, rb->size = vec3(0.15f, 1.6f, 0), rb->color = vec3(0.55f, 0.55f, 0.6f);
    else rb->shape = PropShape::Box, rb->size = vec3(3.0f, 1.6f, 0.5f), rb->color = vec3(0.6f, 0.58f, 0.55f);
    w->pos = g + up * 1.2 + fwd * (what == "pole" ? 0.0 : 0.5);
    w->rot = glm::quatLookAt(fwd, up);
    rb->onRemove(sc);   // (re-made where it now is)
    CrashTest c;
    c.vehicle = e->id;
    c.obstacle = w->id;
    c.dir = vec3(fwd);
    c.speed = kmh / 3.6f;
    c.until = en.time + dist / std::max(1.0f, c.speed) + 1.5;
    std::erase_if(g_crash, [&](auto& x) { return x.vehicle == e->id; });
    g_crash.push_back(c);
    physics().setVelocity(v->body, vec3(fwd) * c.speed);
    physics().setAngularVelocity(v->body, vec3(0));
    return json{{"vehicle", e->id}, {"obstacle", w->id}, {"kind", what}, {"kmh", kmh}, {"distanceM", dist - v->d.halfSize.z}, {"etaS", (dist - v->d.halfSize.z) / c.speed}};
  });
  registerCommand("vehicle.push", "vehicle.push <km/h> [entity]: tests: set the vehicle rolling forward at that speed", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 2);
    Vehicle* v = e ? vehicleOf(*e) : nullptr;
    if (!v || !v->alive() || a.size() < 2) return fail("vehicle.push <km/h> [entity]");
    dvec3 p;
    dquat q;
    vehiclePose(*e, p, q);
    physics().setVelocity(v->body, vec3(q * dvec3(0, 0, -1)) * (std::stof(a[1]) / 3.6f));
    return json{{"vehicle", e->id}, {"kmh", std::stof(a[1])}};
  });
  registerCommand("vehicle.heatmap", "vehicle.heatmap [on|off] [entity]: draw the body's deformation as colours (green .. red)", [](auto& a) {
    Scene& sc = engine().scene;
    bool on = a.size() < 2 || a[1] == "on" || a[1] == "1";
    int n = 0;
    Entity* only = a.size() > 2 ? vehicleArg(sc, a, 2) : nullptr;
    for (auto& [id, e] : sc.entities())
      if (VehicleDamage* d = e->get<VehicleDamage>(); d && (!only || only == e.get())) d->heatmap = on, n++;
    return json{{"heatmap", on}, {"vehicles", n}};
  });
  registerCommand("vehicle.nodebeam", "vehicle.nodebeam [on|off] [entity]: the high-fidelity soft-body shell (node-beam) on a vehicle, and its stats", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 2);
    if (!e) return fail("no vehicle");
    VehicleDamage* d = damageOf(*e) ? damageOf(*e) : sc.add<VehicleDamage>(e);
    if (a.size() > 1 && (a[1] == "on" || a[1] == "off")) {
      DamageMode m = a[1] == "on" ? DamageMode::NodeBeam : DamageMode::Mesh;
      if (m != d->mode) {
        d->mode = m;
        if (d->rt) nodeBeamRemove(*d->rt);
      }
    }
    return nodeBeamInfo(*e, *d);
  });
  editorAddPanel("Vehicle", vehiclePanel);
}

}  // namespace kosmos
