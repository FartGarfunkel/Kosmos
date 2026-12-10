// voxel_io.cpp: grids in and out (see voxel_grid.h).
//  - MagicaVoxel .vox (format 150/200): every model, placed by the scene graph (nTRN translations and rotations, nGRP,
//    nSHP); the 256-colour palette goes to the grid's palette (exact colours) or to the nearest materials. Export
//    writes models of at most 256^3 with a scene graph that puts them back together. MagicaVoxel is z-up; Kosmos is
//    y-up: (x, y, z)_vox = (x, -z, y)_kosmos.
//  - glTF/GLB -> voxels: triangles from every mesh node (world transforms), surface voxels by triangle/box overlap
//    (separating axes), colours from the base colour factor and texture at each voxel, the inside filled by sweeping
//    "outside" in from the borders (no recursion, no queue), colours quantised to a 255-colour palette.
#include <cgltf.h>
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <glm/gtc/matrix_integer.hpp>

#include "voxel_grid.h"

namespace kosmos {

// ---- .vox -----------------------------------------------------------------------------------------------------------
namespace {
struct VoxReader {
  const u8* p;
  const u8* e;
  bool ok = true;
  i32 i32_() {
    if (e - p < 4) return ok = false, 0;
    i32 v;
    memcpy(&v, p, 4);
    p += 4;
    return v;
  }
  std::string str() {
    i32 n = i32_();
    if (n < 0 || e - p < n) return ok = false, std::string();
    std::string s((const char*)p, n);
    p += n;
    return s;
  }
  std::unordered_map<std::string, std::string> dict() {
    std::unordered_map<std::string, std::string> d;
    i32 n = i32_();
    for (i32 i = 0; i < n && ok && i < 4096; i++) {
      std::string k = str();
      d[k] = str();
    }
    return d;
  }
};
struct VoxModel {
  ivec3 size{0};
  std::vector<std::array<u8, 4>> voxels;   // x y z colour index
};
struct VoxNode {
  int kind = 0;   // 1 transform, 2 group, 3 shape
  std::vector<int> children;
  ivec3 t{0};
  u8 r = 0x04;    // identity rotation
  int model = -1;
};
// MagicaVoxel rotation byte -> a 3x3 signed permutation (rows)
glm::imat3x3 voxRotation(u8 r) {
  int i0 = r & 3, i1 = (r >> 2) & 3, i2 = 3 - i0 - i1;
  glm::imat3x3 m(0);
  m[i0][0] = (r & 16) ? -1 : 1;   // glm: m[col][row]
  m[i1][1] = (r & 32) ? -1 : 1;
  m[i2][2] = (r & 64) ? -1 : 1;
  return m;
}
ivec3 voxToKosmos(ivec3 v) { return ivec3(v.x, v.z, -v.y - 1); }
ivec3 kosmosToVox(ivec3 k) { return ivec3(k.x, -k.z - 1, k.y); }
}  // namespace

bool voxImport(const std::string& path, VoxelGrid& out, bool toMaterials, std::string& err) {
  std::string data;
  if (!readFile(path, data)) return err = "cannot read " + path, false;
  VoxReader r{(const u8*)data.data(), (const u8*)data.data() + data.size()};
  if (data.size() < 8 || memcmp(data.data(), "VOX ", 4) != 0) return err = "not a .vox file", false;
  r.p += 8;
  std::vector<VoxModel> models;
  std::unordered_map<int, VoxNode> nodes;
  u32 rgba[256];
  bool hasPal = false;
  // chunks are flat inside MAIN: walk them all
  while (r.ok && r.e - r.p >= 12) {
    char id[5] = {0};
    memcpy(id, r.p, 4);
    r.p += 4;
    i32 content = r.i32_(), children = r.i32_();
    if (content < 0 || children < 0 || r.e - r.p < content) break;
    const u8* next = r.p + content;
    std::string cid(id);
    if (cid == "MAIN") next = r.p + content;   // descend: children follow
    else if (cid == "SIZE") {
      VoxModel m;
      m.size.x = r.i32_(), m.size.y = r.i32_(), m.size.z = r.i32_();
      models.push_back(m);
    } else if (cid == "XYZI" && !models.empty()) {
      i32 n = r.i32_();
      if (n < 0 || r.e - r.p < (ptrdiff_t)n * 4) return err = "bad XYZI", false;
      auto& v = models.back().voxels;
      v.resize(n);
      memcpy(v.data(), r.p, (size_t)n * 4);
    } else if (cid == "RGBA") {
      if (content >= 1024) memcpy(rgba, r.p, 1024), hasPal = true;
    } else if (cid == "nTRN") {
      VoxNode nd;
      nd.kind = 1;
      int id_ = r.i32_();
      r.dict();
      nd.children.push_back(r.i32_());
      r.i32_();   // reserved
      r.i32_();   // layer
      int frames = r.i32_();
      for (int f = 0; f < frames && r.ok; f++) {
        auto d = r.dict();
        if (f) continue;
        if (d.count("_t")) sscanf(d["_t"].c_str(), "%d %d %d", &nd.t.x, &nd.t.y, &nd.t.z);
        if (d.count("_r")) nd.r = (u8)atoi(d["_r"].c_str());
      }
      nodes[id_] = nd;
    } else if (cid == "nGRP") {
      VoxNode nd;
      nd.kind = 2;
      int id_ = r.i32_();
      r.dict();
      int n = r.i32_();
      for (int i = 0; i < n && r.ok; i++) nd.children.push_back(r.i32_());
      nodes[id_] = nd;
    } else if (cid == "nSHP") {
      VoxNode nd;
      nd.kind = 3;
      int id_ = r.i32_();
      r.dict();
      int n = r.i32_();
      if (n > 0) nd.model = r.i32_();
      nodes[id_] = nd;
    }
    r.p = next;
    (void)children;
  }
  if (models.empty()) return err = "no models in " + path, false;
  if (!hasPal)   // no palette chunk: a plain colour ramp (files without one are rare)
    for (int i = 0; i < 256; i++) rgba[i] = 0xff000000u | u32(i) << 16 | u32(255 - i) << 8 | u32((i * 37) & 255);
  out.clear();
  out.palette.clear();
  // colour index -> voxel value
  u8 valueOf[256];
  for (int c = 0; c < 256; c++) valueOf[c] = (u8)c;
  if (toMaterials) {
    auto& M = materials();
    for (int c = 1; c < 256; c++) {
      u32 col = rgba[c - 1];
      vec3 cc = vec3(col & 255, (col >> 8) & 255, (col >> 16) & 255) / 255.0f;
      float best = 1e9f;
      int bm = 1;
      for (int m = 1; m < M.count(); m++) {
        if (M[m].planetTint) continue;
        float d = glm::distance2(glm::pow(cc, vec3(2.2f)), M[m].color);
        if (d < best) best = d, bm = m;
      }
      valueOf[c] = (u8)bm;
    }
  } else {
    out.palette.assign(256, 0xff808080u);
    for (int c = 1; c < 256; c++) out.palette[c] = rgba[c - 1];
  }
  auto place = [&](const VoxModel& m, ivec3 t, const glm::imat3x3& R) {
    ivec3 half = m.size / 2;
    for (auto& v : m.voxels) {
      ivec3 p = t + R * (ivec3(v[0], v[1], v[2]) - half);
      out.set(voxToKosmos(p), valueOf[v[3]]);
    }
  };
  if (nodes.count(0)) {   // the scene graph
    std::function<void(int, ivec3, glm::imat3x3, int)> walk = [&](int id, ivec3 t, glm::imat3x3 R, int depth) {
      auto it = nodes.find(id);
      if (it == nodes.end() || depth > 64) return;
      const VoxNode& n = it->second;
      if (n.kind == 1) {
        glm::imat3x3 r2 = R * voxRotation(n.r);
        for (int c : n.children) walk(c, t + R * n.t, r2, depth + 1);
      } else if (n.kind == 2)
        for (int c : n.children) walk(c, t, R, depth + 1);
      else if (n.kind == 3 && n.model >= 0 && n.model < (int)models.size())
        place(models[n.model], t, R);
    };
    walk(0, ivec3(0), glm::imat3x3(1), 0);
  } else
    for (auto& m : models) place(m, m.size / 2, glm::imat3x3(1));
  out.compact();
  if (out.count() == 0) return err = "the .vox file holds no voxels", false;
  return true;
}

bool voxExport(const VoxelGrid& g, const std::string& path, std::string& err) {
  if (g.count() == 0) return err = "empty grid", false;
  ivec3 kmn, kmx;
  g.tightBounds(kmn, kmx);
  ivec3 a = kosmosToVox(kmn), b = kosmosToVox(kmx);
  ivec3 vmn = glm::min(a, b), vmx = glm::max(a, b);
  // palette: the grid's colours, else the materials' colours (sRGB bytes)
  u32 rgba[256];
  for (int c = 1; c < 256; c++) {
    if (!g.palette.empty()) rgba[c - 1] = c < (int)g.palette.size() ? g.palette[c] : 0xff808080u;
    else {
      vec3 col = glm::pow(glm::clamp(materials()[c].color, vec3(0), vec3(1)), vec3(1 / 2.2f)) * 255.0f;
      rgba[c - 1] = 0xff000000u | u32(col.z) << 16 | u32(col.y) << 8 | u32(col.x);
    }
  }
  rgba[255] = 0;
  std::string body;   // MAIN's children
  auto put32 = [](std::string& s, i32 v) { s.append((const char*)&v, 4); };
  auto chunk = [&](std::string& s, const char* id, const std::string& content) {
    s.append(id, 4);
    put32(s, (i32)content.size());
    put32(s, 0);
    s += content;
  };
  auto putStr = [&](std::string& s, const std::string& v) {
    put32(s, (i32)v.size());
    s += v;
  };
  std::vector<std::pair<ivec3, ivec3>> tiles;   // origin, size (vox coordinates)
  VoxelAccess acc(g);
  for (int z = vmn.z; z <= vmx.z; z += 256)
    for (int y = vmn.y; y <= vmx.y; y += 256)
      for (int x = vmn.x; x <= vmx.x; x += 256) {
        ivec3 o(x, y, z), sz = glm::min(ivec3(256), vmx - o + 1);
        std::string xyzi;
        i32 n = 0;
        put32(xyzi, 0);
        for (int k = 0; k < sz.z; k++)
          for (int j = 0; j < sz.y; j++)
            for (int i = 0; i < sz.x; i++) {
              u8 m = acc.get(voxToKosmos(o + ivec3(i, j, k)));
              if (!m) continue;
              u8 v[4] = {(u8)i, (u8)j, (u8)k, m};
              xyzi.append((const char*)v, 4);
              n++;
            }
        if (!n) continue;
        memcpy(xyzi.data(), &n, 4);
        std::string size;
        put32(size, sz.x), put32(size, sz.y), put32(size, sz.z);
        chunk(body, "SIZE", size);
        chunk(body, "XYZI", xyzi);
        tiles.push_back({o, sz});
      }
  // scene graph: transform 0 -> group 1 -> (transform, shape) per model
  {
    std::string c;
    put32(c, 0), put32(c, 0), put32(c, 1), put32(c, -1), put32(c, -1), put32(c, 1), put32(c, 0);
    chunk(body, "nTRN", c);
    std::string gr;
    put32(gr, 1), put32(gr, 0), put32(gr, (i32)tiles.size());
    for (size_t k = 0; k < tiles.size(); k++) put32(gr, 2 + 2 * (i32)k);
    chunk(body, "nGRP", gr);
    for (size_t k = 0; k < tiles.size(); k++) {
      ivec3 t = tiles[k].first + tiles[k].second / 2;
      std::string tr;
      put32(tr, 2 + 2 * (i32)k), put32(tr, 0), put32(tr, 3 + 2 * (i32)k), put32(tr, -1), put32(tr, 0), put32(tr, 1);
      put32(tr, 1);
      putStr(tr, "_t");
      putStr(tr, strf("%d %d %d", t.x, t.y, t.z));
      chunk(body, "nTRN", tr);
      std::string sh;
      put32(sh, 3 + 2 * (i32)k), put32(sh, 0), put32(sh, 1), put32(sh, (i32)k), put32(sh, 0);
      chunk(body, "nSHP", sh);
    }
  }
  chunk(body, "RGBA", std::string((const char*)rgba, 1024));
  std::string file = "VOX ";
  put32(file, 150);
  file += "MAIN";
  put32(file, 0);
  put32(file, (i32)body.size());
  file += body;
  if (!writeFile(path, file)) return err = "cannot write " + path, false;
  return true;
}

// ---- glTF -> voxels -------------------------------------------------------------------------------------------------
namespace {
// triangle / axis-aligned box overlap by separating axes (box centre c, half size h)
bool triBox(vec3 c, vec3 h, vec3 a, vec3 b, vec3 d) {
  vec3 v0 = a - c, v1 = b - c, v2 = d - c;
  vec3 e[3] = {v1 - v0, v2 - v1, v0 - v2};
  for (int i = 0; i < 3; i++) {   // box faces
    float mn = std::min({v0[i], v1[i], v2[i]}), mx = std::max({v0[i], v1[i], v2[i]});
    if (mn > h[i] || mx < -h[i]) return false;
  }
  vec3 n = glm::cross(e[0], e[1]);   // triangle plane
  float r = h.x * std::abs(n.x) + h.y * std::abs(n.y) + h.z * std::abs(n.z);
  if (std::abs(glm::dot(n, v0)) > r) return false;
  for (int i = 0; i < 3; i++)   // edge x axis
    for (int k = 0; k < 3; k++) {
      vec3 ax(0);
      ax[(k + 1) % 3] = -e[i][(k + 2) % 3];
      ax[(k + 2) % 3] = e[i][(k + 1) % 3];
      float p0 = glm::dot(ax, v0), p1 = glm::dot(ax, v1), p2 = glm::dot(ax, v2);
      float rr = h.x * std::abs(ax.x) + h.y * std::abs(ax.y) + h.z * std::abs(ax.z);
      if (std::min({p0, p1, p2}) > rr || std::max({p0, p1, p2}) < -rr) return false;
    }
  return true;
}
vec3 baryOf(vec3 p, vec3 a, vec3 b, vec3 c) {   // of p's projection, clamped into the triangle
  vec3 v0 = b - a, v1 = c - a, v2 = p - a;
  float d00 = glm::dot(v0, v0), d01 = glm::dot(v0, v1), d11 = glm::dot(v1, v1), d20 = glm::dot(v2, v0), d21 = glm::dot(v2, v1);
  float den = d00 * d11 - d01 * d01;
  if (std::abs(den) < 1e-20f) return vec3(1, 0, 0);
  float v = (d11 * d20 - d01 * d21) / den, w = (d00 * d21 - d01 * d20) / den;
  vec3 r(1 - v - w, v, w);
  r = glm::max(r, vec3(0));
  return r / std::max(r.x + r.y + r.z, 1e-6f);
}
struct Image {
  int w = 0, h = 0;
  std::vector<u8> px;   // RGBA
  u32 at(vec2 uv) const {
    if (!w) return 0xffffffffu;
    int x = ((int)std::floor(uv.x * w) % w + w) % w, y = ((int)std::floor(uv.y * h) % h + h) % h;
    u32 v;
    memcpy(&v, &px[((size_t)y * w + x) * 4], 4);
    return v;
  }
};
struct Tri {
  vec3 p[3];
  vec2 uv[3];
  int mat;
};
}  // namespace

bool voxelizeModel(const std::string& path, float voxel, bool solid, VoxelGrid& out, std::string& err) {
  if (voxel < 0.005f) return err = "voxel size too small", false;
  cgltf_options opt{};
  cgltf_data* data = nullptr;
  if (cgltf_parse_file(&opt, path.c_str(), &data) != cgltf_result_success) return err = "cannot parse " + path, false;
  std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> hold(data, cgltf_free);
  if (cgltf_load_buffers(&opt, data, path.c_str()) != cgltf_result_success) return err = "cannot load the buffers of " + path, false;
  std::string dir = path.substr(0, path.find_last_of('/') + 1);
  // materials: base colour factor (as sRGB bytes) + texture
  struct Mat {
    vec4 factor{1};
    int image = -1;
  };
  std::vector<Mat> mats(data->materials_count + 1);
  std::vector<Image> images(data->images_count);
  auto loadImage = [&](size_t i) {
    Image& im = images[i];
    if (im.w) return;
    cgltf_image& ci = data->images[i];
    int n = 0;
    u8* px = nullptr;
    if (ci.buffer_view && ci.buffer_view->buffer->data)
      px = stbi_load_from_memory((const u8*)ci.buffer_view->buffer->data + ci.buffer_view->offset, (int)ci.buffer_view->size, &im.w, &im.h, &n, 4);
    else if (ci.uri && strncmp(ci.uri, "data:", 5) != 0) {
      std::string f = dir + ci.uri;
      cgltf_decode_uri(f.data() + dir.size());
      f = f.c_str();
      px = stbi_load(f.c_str(), &im.w, &im.h, &n, 4);
    }
    if (px) {
      im.px.assign(px, px + (size_t)im.w * im.h * 4);
      stbi_image_free(px);
    } else im.w = im.h = 0;
  };
  for (size_t i = 0; i < data->materials_count; i++) {
    cgltf_material& m = data->materials[i];
    if (!m.has_pbr_metallic_roughness) continue;
    auto& p = m.pbr_metallic_roughness;
    mats[i].factor = vec4(p.base_color_factor[0], p.base_color_factor[1], p.base_color_factor[2], p.base_color_factor[3]);
    if (p.base_color_texture.texture && p.base_color_texture.texture->image) {
      mats[i].image = (int)(p.base_color_texture.texture->image - data->images);
      loadImage(mats[i].image);
    }
  }
  // triangles in model space (node transforms applied)
  std::vector<Tri> tris;
  vec3 mn(1e30f), mx(-1e30f);
  for (size_t ni = 0; ni < data->nodes_count; ni++) {
    cgltf_node& node = data->nodes[ni];
    if (!node.mesh) continue;
    mat4 W;
    cgltf_node_transform_world(&node, &W[0][0]);
    for (size_t pi = 0; pi < node.mesh->primitives_count; pi++) {
      cgltf_primitive& pr = node.mesh->primitives[pi];
      if (pr.type != cgltf_primitive_type_triangles) continue;
      cgltf_accessor *pos = nullptr, *uv = nullptr;
      for (size_t a = 0; a < pr.attributes_count; a++) {
        if (pr.attributes[a].type == cgltf_attribute_type_position) pos = pr.attributes[a].data;
        if (pr.attributes[a].type == cgltf_attribute_type_texcoord && pr.attributes[a].index == 0) uv = pr.attributes[a].data;
      }
      if (!pos) continue;
      int mi = pr.material ? (int)(pr.material - data->materials) : (int)data->materials_count;
      size_t nIdx = pr.indices ? pr.indices->count : pos->count;
      for (size_t k = 0; k + 2 < nIdx; k += 3) {
        Tri t;
        t.mat = mi;
        for (int c = 0; c < 3; c++) {
          size_t vi = pr.indices ? cgltf_accessor_read_index(pr.indices, k + c) : k + c;
          float p[3] = {0, 0, 0}, q[2] = {0, 0};
          cgltf_accessor_read_float(pos, vi, p, 3);
          if (uv) cgltf_accessor_read_float(uv, vi, q, 2);
          t.p[c] = vec3(W * vec4(p[0], p[1], p[2], 1));
          t.uv[c] = vec2(q[0], q[1]);
          mn = glm::min(mn, t.p[c]), mx = glm::max(mx, t.p[c]);
        }
        tris.push_back(t);
      }
    }
  }
  if (tris.empty()) return err = "no triangles in " + path, false;
  ivec3 dims = ivec3(glm::ceil((mx - mn) / voxel)) + 3;   // one empty voxel round it
  double cells = double(dims.x) * dims.y * dims.z;
  if (cells > 1.5e9) return err = strf("too many voxels (%.0f M): use a bigger voxel size", cells / 1e6), false;
  vec3 origin = mn - voxel;   // voxel (0,0,0)'s corner
  size_t N = (size_t)dims.x * dims.y * dims.z;
  auto idx = [&](int x, int y, int z) { return ((size_t)z * dims.y + y) * dims.x + x; };
  std::vector<u64> surf((N + 63) / 64, 0);
  std::unordered_map<size_t, u32> colour;   // surface voxel -> sRGB colour
  auto bit = [](std::vector<u64>& b, size_t i) { return (b[i >> 6] >> (i & 63)) & 1; };
  auto setBit = [](std::vector<u64>& b, size_t i) { b[i >> 6] |= 1ull << (i & 63); };
  vec3 h(voxel * 0.5f);
  for (auto& t : tris) {
    vec3 tmn = glm::min(t.p[0], glm::min(t.p[1], t.p[2])), tmx = glm::max(t.p[0], glm::max(t.p[1], t.p[2]));
    ivec3 a = glm::clamp(ivec3(glm::floor((tmn - origin) / voxel)), ivec3(0), dims - 1);
    ivec3 b = glm::clamp(ivec3(glm::floor((tmx - origin) / voxel)), ivec3(0), dims - 1);
    const Mat& m = mats[std::min<size_t>(t.mat, mats.size() - 1)];
    for (int z = a.z; z <= b.z; z++)
      for (int y = a.y; y <= b.y; y++)
        for (int x = a.x; x <= b.x; x++) {
          vec3 c = origin + (vec3(x, y, z) + 0.5f) * voxel;
          if (!triBox(c, h, t.p[0], t.p[1], t.p[2])) continue;
          size_t i = idx(x, y, z);
          setBit(surf, i);
          if (colour.count(i)) continue;
          vec3 w = baryOf(c, t.p[0], t.p[1], t.p[2]);
          vec4 f = m.factor;
          vec3 col = glm::pow(glm::clamp(vec3(f), vec3(0), vec3(1)), vec3(1 / 2.2f));
          if (m.image >= 0) {
            u32 px = images[m.image].at(t.uv[0] * w.x + t.uv[1] * w.y + t.uv[2] * w.z);
            col *= vec3(px & 255, (px >> 8) & 255, (px >> 16) & 255) / 255.0f;
          }
          ivec3 cb = ivec3(glm::clamp(col, vec3(0), vec3(1)) * 255.0f + 0.5f);
          colour[i] = 0xff000000u | u32(cb.z) << 16 | u32(cb.y) << 8 | u32(cb.x);
        }
  }
  // outside: sweep "outside" in from the border through non-surface cells until nothing changes
  std::vector<u64> outside;
  if (solid) {
    outside.assign(surf.size(), 0);
    for (int z = 0; z < dims.z; z++)
      for (int y = 0; y < dims.y; y++)
        for (int x = 0; x < dims.x; x++)
          if ((x == 0 || y == 0 || z == 0 || x == dims.x - 1 || y == dims.y - 1 || z == dims.z - 1) && !bit(surf, idx(x, y, z))) setBit(outside, idx(x, y, z));
    for (int round = 0; round < 64; round++) {
      bool changed = false;
      for (int ax = 0; ax < 3; ax++) {
        int b1 = (ax + 1) % 3, b2 = (ax + 2) % 3;
        for (int j = 0; j < dims[b2]; j++)
          for (int i = 0; i < dims[b1]; i++)
            for (int dirn = 0; dirn < 2; dirn++) {
              bool run = false;
              for (int s = 0; s < dims[ax]; s++) {
                ivec3 p;
                p[ax] = dirn ? dims[ax] - 1 - s : s;
                p[b1] = i, p[b2] = j;
                size_t q = idx(p.x, p.y, p.z);
                if (bit(surf, q)) {
                  run = false;
                  continue;
                }
                if (bit(outside, q)) run = true;
                else if (run) setBit(outside, q), changed = true;
              }
            }
      }
      if (!changed) break;
    }
  }
  // palette: the 255 most common colours (5 bits per channel), every voxel to the nearest
  std::unordered_map<u32, int> count;
  auto q5 = [](u32 c) { return ((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10); };
  for (auto& [i, c] : colour) count[q5(c)]++;
  std::vector<std::pair<int, u32>> top;
  for (auto& [k, n] : count) top.push_back({n, k});
  std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
  if (top.size() > 255) top.resize(255);
  out.clear();
  out.voxel = voxel;
  out.palette.assign(256, 0xff808080u);
  std::vector<vec3> pal;
  for (size_t k = 0; k < top.size(); k++) {
    u32 b = top[k].second;
    ivec3 c((b & 31) * 8 + 4, ((b >> 5) & 31) * 8 + 4, ((b >> 10) & 31) * 8 + 4);
    out.palette[k + 1] = 0xff000000u | u32(c.z) << 16 | u32(c.y) << 8 | u32(c.x);
    pal.push_back(vec3(c));
  }
  std::unordered_map<u32, u8> nearest;
  auto valueOf = [&](u32 c) -> u8 {
    u32 k = q5(c);
    auto it = nearest.find(k);
    if (it != nearest.end()) return it->second;
    vec3 v(c & 255, (c >> 8) & 255, (c >> 16) & 255);
    int best = 0;
    for (size_t j = 1; j < pal.size(); j++)
      if (glm::distance2(v, pal[j]) < glm::distance2(v, pal[best])) best = (int)j;
    return nearest[k] = (u8)(best + 1);
  };
  const u8 inner = 1;   // the inside takes the most common colour
  for (int z = 0; z < dims.z; z++)
    for (int y = 0; y < dims.y; y++)
      for (int x = 0; x < dims.x; x++) {
        size_t i = idx(x, y, z);
        if (bit(surf, i)) out.set({x, y, z}, valueOf(colour.count(i) ? colour[i] : 0xff808080u));
        else if (solid && !bit(outside, i)) out.set({x, y, z}, inner);
      }
  out.compact();
  if (out.count() == 0) return err = "nothing voxelised", false;
  return true;
}

}  // namespace kosmos
