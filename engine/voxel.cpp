// voxel.cpp: materials, the surface-nets mesher, the greedy cube mesher, building grids, brushes. See voxel.h.
#include "voxel.h"

#include <algorithm>
#include <cstring>

namespace kosmos {

// ---- materials ------------------------------------------------------------------------------------------------------
static vec3 jv3(const json& j, vec3 def) {
  if (!j.is_array() || j.size() < 3) return def;
  return vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}

void Materials::load() {
  json j;
  std::vector<Material> l;
  if (loadJson(paths::data("materials.json"), j) && j.contains("materials")) {
    for (auto& e : j["materials"]) {
      l.push_back(fromJson(e));
      if ((int)l.size() >= MAX) break;
    }
  }
  if (l.size() < 6) {   // the generator relies on these ids
    KWARN("data/materials.json missing or short: using built-in defaults");
    const char* names[] = {"air", "soil", "rock", "sand", "snow", "deeprock"};
    l.resize(std::max<size_t>(l.size(), 6));
    for (int i = 0; i < 6; i++) if (l[i].name.empty() || l[i].name == "?") l[i].name = names[i];
  }
  for (auto& r : runtime_) {   // (worldgen) biome materials stay
    bool known = false;
    for (auto& m : l) if (m.name == r.name) { m = r; known = true; }
    if (!known && (int)l.size() < MAX) l.push_back(r);
  }
  list_ = std::move(l);
  version_++;
  KLOG("materials: %d loaded", (int)list_.size());
}
Material Materials::fromJson(const json& e) {
  Material m;
  m.name = e.value("name", "?");
  m.color = jv3(e.value("color", json()), m.color);
  m.color2 = jv3(e.value("color2", json()), m.color * 0.8f);
  m.roughness = e.value("roughness", 0.9f);
  m.hardness = e.value("hardness", 1.0f);
  m.emissive = e.value("emissive", 0.0f);
  m.noiseScale = e.value("noiseScale", 1.0f);
  m.ore = e.value("ore", false);
  m.planetTint = e.value("planetTint", false);
  std::string g = e.value("ground", std::string());
  m.ground = g == "grass" || g == "soil" ? 1 : g == "rock" ? 2 : g == "sand" ? 3 : g == "snow" ? 4 : g == "deeprock" ? 5 : 0;
  return m;
}
int Materials::define(const Material& m) {
  bool rtKnown = false;
  for (auto& r : runtime_) if (r.name == m.name) r = m, rtKnown = true;
  if (!rtKnown) runtime_.push_back(m);
  for (int i = 0; i < (int)list_.size(); i++)
    if (list_[i].name == m.name) {
      list_[i] = m;
      version_++;
      return i;
    }
  if ((int)list_.size() >= MAX) {
    KWARN("materials: table full (%d), '%s' not added", MAX, m.name.c_str());
    return 0;
  }
  list_.push_back(m);
  version_++;
  return (int)list_.size() - 1;
}
int Materials::find(const std::string& name) const {
  for (int i = 0; i < (int)list_.size(); i++)
    if (list_[i].name == name) return i;
  return 0;
}
Materials& materials() {
  static Materials m;
  return m;
}

u32 packNormal(vec3 n) {
  auto q = [](float f) { return (u32)((int)std::round(std::clamp(f, -1.0f, 1.0f) * 511.0f) & 1023); };
  return q(n.x) | (q(n.y) << 10) | (q(n.z) << 20);
}
vec3 unpackNormal(u32 p) {
  auto s = [](u32 v) { int i = (int)(v & 1023); if (i >= 512) i -= 1024; return i / 511.0f; };
  return vec3(s(p), s(p >> 10), s(p >> 20));
}

// ---- surface nets ---------------------------------------------------------------------------------------------------
static const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

static inline float sampleTri(const VoxelSamples& s, vec3 p) {   // trilinear in sample space, clamped to the grid
  p = glm::clamp(p, vec3(-SPAD), vec3(CHUNK + 1 - 0.001f));
  ivec3 i = ivec3(glm::floor(p));
  vec3 f = p - vec3(i);
  float c000 = s.at(i.x, i.y, i.z), c100 = s.at(i.x + 1, i.y, i.z), c010 = s.at(i.x, i.y + 1, i.z), c110 = s.at(i.x + 1, i.y + 1, i.z);
  float c001 = s.at(i.x, i.y, i.z + 1), c101 = s.at(i.x + 1, i.y, i.z + 1), c011 = s.at(i.x, i.y + 1, i.z + 1), c111 = s.at(i.x + 1, i.y + 1, i.z + 1);
  float x00 = glm::mix(c000, c100, f.x), x10 = glm::mix(c010, c110, f.x), x01 = glm::mix(c001, c101, f.x), x11 = glm::mix(c011, c111, f.x);
  return glm::mix(glm::mix(x00, x10, f.y), glm::mix(x01, x11, f.y), f.z);
}

void meshSurfaceNets(const VoxelSamples& s, float voxel, bool skirts, MeshData& out, vec3 skirtDown, bool sharp) {
  out.clear();
  constexpr int NC = CHUNK + 1;   // cells -1 .. CHUNK-1
  thread_local std::vector<int> cellVert;
  cellVert.assign(NC * NC * NC, -1);
  auto cidx = [](int x, int y, int z) { return ((z + 1) * NC + (y + 1)) * NC + (x + 1); };

  // 1. one vertex per cell the surface passes through: the mean of its edge crossings
  for (int z = -1; z < CHUNK; z++)
    for (int y = -1; y < CHUNK; y++)
      for (int x = -1; x < CHUNK; x++) {
        float c[8];
        int mask = 0;
        for (int i = 0; i < 8; i++) {
          c[i] = s.at(x + (i & 1), y + ((i >> 1) & 1), z + ((i >> 2) & 1));
          mask |= (c[i] < 0) << i;
        }
        if (mask == 0 || mask == 255) continue;
        vec3 sum(0);
        int n = 0;
        for (auto& e : kEdges) {
          int a = e[0], b = e[1];
          if (((mask >> a) & 1) == ((mask >> b) & 1)) continue;
          float t = c[a] / (c[a] - c[b]);
          vec3 pa((a & 1), (a >> 1) & 1, (a >> 2) & 1), pb((b & 1), (b >> 1) & 1, (b >> 2) & 1);
          sum += pa + t * (pb - pa);
          n++;
        }
        vec3 f = sum / float(n);
        // normal: central-difference gradient at the 8 corners, trilinear at the vertex (matches across chunks)
        vec3 g[8];
        for (int i = 0; i < 8; i++) {
          int cx = x + (i & 1), cy = y + ((i >> 1) & 1), cz = z + ((i >> 2) & 1);
          g[i] = vec3(s.at(cx + 1, cy, cz) - s.at(cx - 1, cy, cz), s.at(cx, cy + 1, cz) - s.at(cx, cy - 1, cz),
                      s.at(cx, cy, cz + 1) - s.at(cx, cy, cz - 1));
        }
        int rank = 1;
        if (sharp) f = qefCellVertex(c, g, f, &rank);   // dual contouring: the vertex that best fits the crossings' planes
        vec3 gx0 = glm::mix(g[0], g[1], f.x), gx1 = glm::mix(g[2], g[3], f.x), gx2 = glm::mix(g[4], g[5], f.x), gx3 = glm::mix(g[6], g[7], f.x);
        vec3 grad = glm::mix(glm::mix(gx0, gx1, f.y), glm::mix(gx2, gx3, f.y), f.z);
        float gl = glm::length(grad);
        vec3 nrm = gl > 1e-8f ? grad / gl : vec3(0, 1, 0);
        // material: the most solid corner's
        int best = 0;
        for (int i = 1; i < 8; i++) if (c[i] < c[best]) best = i;
        u8 mat = s.m[VoxelSamples::idx(x + (best & 1), y + ((best >> 1) & 1), z + ((best >> 2) & 1))];
        // ambient occlusion from the field itself: how open is the space just outside the surface
        vec3 sp = vec3(x, y, z) + f;
        float o1 = sampleTri(s, sp + nrm * 1.0f) / (1.0f * voxel);
        float o2 = sampleTri(s, sp + nrm * 3.0f) / (3.0f * voxel);
        float ao = saturate(0.35f + 0.35f * saturate(o1) + 0.3f * saturate(o2));
        VoxelVertex v;
        vec3 pos = sp * voxel;
        v.x = pos.x; v.y = pos.y; v.z = pos.z;
        v.normal = packNormal(nrm);
        v.mat = mat;
        v.ao = (u8)(ao * 255);
        v.flags = sharp ? (rank >= 2 ? 6 : 2) : 0;   // 2 dual-contoured, 4 on a crease (edge or corner)
        v.pad = 0;
        cellVert[cidx(x, y, z)] = (int)out.verts.size();
        out.verts.push_back(v);
        out.bmin = glm::min(out.bmin, pos);
        out.bmax = glm::max(out.bmax, pos);
      }
  if (out.verts.empty()) return;

  // 2. one quad per sign-changing edge that starts inside the chunk, joining the 4 cells around the edge
  auto vpos = [&](int i) { return vec3(out.verts[i].x, out.verts[i].y, out.verts[i].z); };
  for (int a = 0; a < 3; a++) {
    int b = (a + 1) % 3, c = (a + 2) % 3;
    ivec3 ea(0), eb(0), ec(0);
    ea[a] = 1; eb[b] = 1; ec[c] = 1;
    for (int z = 0; z < CHUNK; z++)
      for (int y = 0; y < CHUNK; y++)
        for (int x = 0; x < CHUNK; x++) {
          ivec3 p(x, y, z);
          float d0 = s.at(x, y, z);
          ivec3 q = p + ea;
          float d1 = s.at(q.x, q.y, q.z);
          if ((d0 < 0) == (d1 < 0)) continue;
          ivec3 p00 = p - eb - ec, p10 = p - ec, p11 = p, p01 = p - eb;
          int v00 = cellVert[cidx(p00.x, p00.y, p00.z)], v10 = cellVert[cidx(p10.x, p10.y, p10.z)];
          int v11 = cellVert[cidx(p11.x, p11.y, p11.z)], v01 = cellVert[cidx(p01.x, p01.y, p01.z)];
          if (v00 < 0 || v10 < 0 || v11 < 0 || v01 < 0) continue;
          if (d0 >= 0) std::swap(v10, v01);   // surface faces -a: reverse the winding
          // split along the shorter diagonal (fewer slivers); sharp: along the crease (the split whose triangles
          // agree best with their corners' normals)
          bool firstSplit = glm::distance2(vpos(v00), vpos(v11)) <= glm::distance2(vpos(v10), vpos(v01));
          if (sharp) {
            auto fit = [&](int i0, int i1, int i2) {
              vec3 tn = glm::cross(vpos(i1) - vpos(i0), vpos(i2) - vpos(i0));
              float l = glm::length(tn);
              if (l < 1e-12f) return 0.0f;
              tn /= l;
              return glm::dot(tn, unpackNormal(out.verts[i0].normal)) + glm::dot(tn, unpackNormal(out.verts[i1].normal)) +
                     glm::dot(tn, unpackNormal(out.verts[i2].normal));
            };
            float sa = fit(v00, v10, v11) + fit(v00, v11, v01), sb = fit(v00, v10, v01) + fit(v10, v11, v01);
            if (std::abs(sa - sb) > 0.05f) firstSplit = sa > sb;
          }
          if (firstSplit) {
            out.indices.insert(out.indices.end(), {(u32)v00, (u32)v10, (u32)v11, (u32)v00, (u32)v11, (u32)v01});
          } else {
            out.indices.insert(out.indices.end(), {(u32)v00, (u32)v10, (u32)v01, (u32)v10, (u32)v11, (u32)v01});
          }
        }
  }
  out.solidIndexCount = (u32)out.indices.size();
  if (skirts) addSkirts(out, voxel, skirtDown);
}

// skirts: edges used by one triangle are the mesh's open border (the chunk's sides); hang a wall off them, into the
// ground, drawn from both sides. Against a same-size neighbour it stays hidden inside the land.
void addSkirts(MeshData& out, float voxel, vec3 skirtDown) {
  if (!out.indices.empty()) {
    std::unordered_map<u64, int> edgeUse;
    edgeUse.reserve(out.indices.size());
    auto ek = [](u32 a, u32 b) { return a < b ? (u64(a) << 32 | b) : (u64(b) << 32 | a); };
    for (size_t t = 0; t < out.solidIndexCount; t += 3)
      for (int k = 0; k < 3; k++) edgeUse[ek(out.indices[t + k], out.indices[t + (k + 1) % 3])]++;
    std::unordered_map<u32, u32> skirtOf;
    float len = voxel * 3.0f;
    bool down = glm::length(skirtDown) > 0.5f;
    auto skirtVert = [&](u32 i) {
      auto it = skirtOf.find(i);
      if (it != skirtOf.end()) return it->second;
      VoxelVertex v = out.verts[i];
      vec3 n = down ? -skirtDown : unpackNormal(v.normal);   // on steep ground -normal is sideways: hang straight down
      v.x -= n.x * len; v.y -= n.y * len; v.z -= n.z * len;
      v.flags = 1;
      u32 ni = (u32)out.verts.size();
      out.verts.push_back(v);
      skirtOf[i] = ni;
      return ni;
    };
    for (auto& [k, n] : edgeUse) {
      if (n != 1) continue;
      u32 a = u32(k >> 32), b = u32(k & 0xffffffff);
      u32 sa = skirtVert(a), sb = skirtVert(b);
      out.indices.insert(out.indices.end(), {a, b, sb, a, sb, sa, a, sb, b, a, sa, sb});
    }
  }
}

// ---- block meshing ---------------------------------------------------------------------------------------------------
void meshBlocks(const VoxelSamples& s, float voxel, MeshData& out) {
  out.clear();
  auto solid = [&](int x, int y, int z) { return s.at(x, y, z) < 0; };
  for (int dir = 0; dir < 6; dir++) {
    int a = dir >> 1, sgn = (dir & 1) ? -1 : 1;
    int b = (a + 1) % 3, c = (a + 2) % 3;
    ivec3 ea(0), eb(0), ec(0);
    ea[a] = sgn;
    eb[b] = 1;
    ec[c] = 1;
    vec3 n(0);
    n[a] = (float)sgn;
    u32 pn = packNormal(n);
    for (int z = 0; z < CHUNK; z++)
      for (int y = 0; y < CHUNK; y++)
        for (int x = 0; x < CHUNK; x++) {
          ivec3 p(x, y, z);
          if (!solid(x, y, z)) continue;
          ivec3 q = p + ea;
          if (solid(q.x, q.y, q.z)) continue;
          u8 mat = s.m[VoxelSamples::idx(x, y, z)];
          // the face's 4 corners (b,c) in {-,+}; ambient occlusion from the 3 cells touching each corner on the air side
          vec3 centre = vec3(p) + vec3(ea) * 0.5f;
          u32 base = (u32)out.verts.size();
          float aoC[4];
          for (int k = 0; k < 4; k++) {
            int sb = (k == 1 || k == 2) ? 1 : -1, sc = (k >= 2) ? 1 : -1;
            ivec3 s1 = q + eb * sb, s2 = q + ec * sc, cr = q + eb * sb + ec * sc;
            int o1 = solid(s1.x, s1.y, s1.z), o2 = solid(s2.x, s2.y, s2.z), o3 = solid(cr.x, cr.y, cr.z);
            int occ = (o1 && o2) ? 3 : o1 + o2 + o3;
            aoC[k] = 1.0f - occ * 0.22f;
            vec3 pos = (centre + vec3(eb) * (0.5f * sb) + vec3(ec) * (0.5f * sc)) * voxel;
            out.verts.push_back({pos.x, pos.y, pos.z, pn, mat, (u8)(aoC[k] * 255), 0, 0});
            out.bmin = glm::min(out.bmin, pos);
            out.bmax = glm::max(out.bmax, pos);
          }
          // flip the quad's diagonal toward the darker corners (no AO "bow tie")
          bool flip = aoC[0] + aoC[2] < aoC[1] + aoC[3];
          u32 i0 = base, i1 = base + 1, i2 = base + 2, i3 = base + 3;
          bool ccw = sgn > 0;
          if (!flip) {
            if (ccw) out.indices.insert(out.indices.end(), {i0, i1, i2, i0, i2, i3});
            else out.indices.insert(out.indices.end(), {i0, i2, i1, i0, i3, i2});
          } else {
            if (ccw) out.indices.insert(out.indices.end(), {i1, i2, i3, i1, i3, i0});
            else out.indices.insert(out.indices.end(), {i1, i3, i2, i1, i0, i3});
          }
        }
  }
  out.solidIndexCount = (u32)out.indices.size();
}

void meshSamples(const VoxelSamples& s, float voxel, MeshStyle style, bool skirts, MeshData& out, vec3 skirtDown) {
  if (style == MeshStyle::Blocks) meshBlocks(s, voxel, out);
  else meshSurfaceNets(s, voxel, skirts, out, skirtDown, style == MeshStyle::Sharp);
}

// ---- edits ----------------------------------------------------------------------------------------------------------
static float brushSdf(const SdfEdit& e, vec3 p) {
  switch (e.shape) {
    case BrushShape::Cube: {
      vec3 q = glm::abs(p) - vec3(e.radius);
      return glm::length(glm::max(q, vec3(0))) + std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
    }
    case BrushShape::Cylinder: {
      float h = glm::dot(p, e.normal);
      float l = glm::length(p - e.normal * h);
      vec2 d = glm::abs(vec2(l, h)) - vec2(e.radius, e.radius);
      return std::min(std::max(d.x, d.y), 0.0f) + glm::length(glm::max(d, vec2(0)));
    }
    default: return glm::length(p) - e.radius;
  }
}

void SdfEdit::apply(vec3 p, float& d, u8& m, float voxel) const {
  float k = std::max(voxel * 1.5f, radius * 0.15f);
  switch (kind) {
    case EditKind::Add: {
      float s = brushSdf(*this, p);
      if (s < d && s < voxel) m = material;
      d = smin(d, s, k);
      break;
    }
    case EditKind::Dig: {
      float s = brushSdf(*this, p);
      d = smax(d, -s, k);
      break;
    }
    case EditKind::Flatten:
    case EditKind::Smooth: {
      float h = glm::dot(p, normal);
      float l = glm::length(p - normal * h);
      if (l > radius || std::abs(h) > radius * 1.2f) return;
      float w = (1.0f - glm::smoothstep(radius * 0.55f, radius, l)) * (1.0f - glm::smoothstep(radius * 0.8f, radius * 1.2f, std::abs(h)));
      w *= kind == EditKind::Smooth ? strength * 0.35f : strength;
      float nd = glm::mix(d, h, w);
      if (nd < 0 && d >= 0) m = material;   // filled-in ground takes the brush's material
      d = nd;
      break;
    }
    case EditKind::Paint: {
      float s = brushSdf(*this, p);
      if (s < 0 && d < voxel * 2.0f) m = material;
      break;
    }
  }
}

json SdfEdit::toJson() const {
  return json{{"k", (int)kind}, {"s", (int)shape}, {"m", material}, {"r", radius}, {"st", strength},
              {"c", {center.x, center.y, center.z}}, {"n", {normal.x, normal.y, normal.z}}, {"a", author}};
}
SdfEdit SdfEdit::fromJson(const json& j) {
  SdfEdit e;
  e.kind = (EditKind)j.value("k", 1);
  e.shape = (BrushShape)j.value("s", 0);
  e.material = j.value("m", 1);
  e.radius = j.value("r", 1.5f);
  e.strength = j.value("st", 1.0f);
  if (j.contains("c")) e.center = dvec3(j["c"][0].get<double>(), j["c"][1].get<double>(), j["c"][2].get<double>());
  if (j.contains("n")) e.normal = vec3(j["n"][0].get<float>(), j["n"][1].get<float>(), j["n"][2].get<float>());
  e.author = j.value("a", 0u);
  return e;
}

}  // namespace kosmos
