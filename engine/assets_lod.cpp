// assets_lod.cpp: automatic levels of detail for models. Every primitive of a model (glTF or procedural) gets up to
// three simplified index lists when it loads (on the loading worker): about 50 %, 25 % and 10 % of its triangles,
// each within a growing error budget (meshoptimizer's meshopt_simplify, MIT, Copyright (c) 2016-2026 Arseny
// Kapoulkine). They reuse the primitive's vertices: only indices are added, appended to the model's index buffer
// (Primitive::lodFirst / lodCount). A level that would not save at least a fifth of the triangles is left out.
// The lists are cached in user()/cache/lods/<key>.bin, keyed by the model's path, its files' times and its geometry,
// so a model simplifies once per change. The renderer picks a level per instance by its size on screen and cross-fades
// between levels (render_pbr.cpp).
#include <meshoptimizer.h>

#include <cstring>

#include "assets.h"

namespace kosmos {

namespace {
constexpr u32 kMagic = 0x31444f4cu;   // "LOD1"
constexpr float kRatio[MODEL_LODS] = {0.5f, 0.25f, 0.1f};
constexpr float kError[MODEL_LODS] = {0.01f, 0.03f, 0.08f};   // relative to the primitive's extent

u64 lodKey(const std::string& path, const std::vector<std::string>& files, const std::vector<ModelVertex>& verts,
           const std::vector<u32>& indices) {
  u64 h = 0x4c4f44ULL;
  for (char c : path) h = hashCombine(h, (u64)(unsigned char)c);
  for (auto& f : files) h = hashCombine(h, (u64)fileMTime(f));
  h = hashCombine(h, verts.size());
  h = hashCombine(h, indices.size());
  // a sample of the geometry (procedural models have no files: their content is the key)
  for (size_t i = 0; i < verts.size(); i += std::max<size_t>(1, verts.size() / 64)) {
    u32 b[3];
    memcpy(b, &verts[i].pos, 12);
    h = hashCombine(h, (u64)b[0] << 32 ^ b[1] ^ (u64)b[2] << 16);
  }
  return h;
}
}  // namespace

void modelBuildLods(const std::string& path, const std::vector<std::string>& files, const std::vector<ModelVertex>& verts,
                    std::vector<u32>& indices, std::vector<ModelMesh>& meshes) {
  if (verts.empty() || indices.empty()) return;
  u64 key = lodKey(path, files, verts, indices);
  std::string cache = paths::userFile("cache/lods/" + std::to_string(key) + ".bin");
  // the cached lists: per primitive (mesh order) and level, a count then the indices
  std::string blob;
  if (readFile(cache, blob) && blob.size() >= 8) {
    const u8* p = (const u8*)blob.data();
    const u8* end = p + blob.size();
    u32 magic, n;
    memcpy(&magic, p, 4), memcpy(&n, p + 4, 4);
    p += 8;
    size_t prims = 0;
    for (auto& m : meshes) prims += m.prims.size();
    if (magic == kMagic && n == prims) {
      std::vector<u32> out = indices;
      bool ok = true;
      for (auto& m : meshes)
        for (auto& pr : m.prims)
          for (int l = 0; l < MODEL_LODS && ok; l++) {
            if (p + 4 > end) { ok = false; break; }
            u32 c;
            memcpy(&c, p, 4);
            p += 4;
            if (p + (size_t)c * 4 > end) { ok = false; break; }
            pr.lodFirst[l] = (u32)out.size(), pr.lodCount[l] = c;
            size_t at = out.size();
            out.resize(at + c);
            if (c) memcpy(&out[at], p, (size_t)c * 4);
            p += (size_t)c * 4;
          }
      if (ok) {
        indices.swap(out);
        return;
      }
      for (auto& m : meshes)
        for (auto& pr : m.prims)
          for (int l = 0; l < MODEL_LODS; l++) pr.lodFirst[l] = pr.lodCount[l] = 0;
    }
  }
  std::string outBlob;
  auto put = [&](const void* d, size_t n) { outBlob.append((const char*)d, n); };
  u32 prims = 0;
  for (auto& m : meshes) prims += (u32)m.prims.size();
  put(&kMagic, 4);
  put(&prims, 4);
  std::vector<u32> src, dst;
  size_t baseSize = indices.size();
  for (auto& m : meshes)
    for (auto& pr : m.prims) {
      u32 n = pr.indexCount;
      bool fit = pr.firstIndex + (size_t)n <= baseSize && n >= 3 * 96 && pr.baseVertex >= 0;   // (small parts stay whole)
      u32 maxV = 0;
      if (fit) {
        src.assign(indices.begin() + pr.firstIndex, indices.begin() + pr.firstIndex + n);
        for (u32 i : src) maxV = std::max(maxV, i);
        fit = (size_t)pr.baseVertex + maxV < verts.size();
      }
      u32 prev = n;
      for (int l = 0; l < MODEL_LODS; l++) {
        u32 c = 0;
        if (fit) {
          dst.resize(n);
          size_t target = (size_t)(n / 3 * kRatio[l]) * 3;
          float err = 0;
          c = (u32)meshopt_simplify(dst.data(), src.data(), n, &verts[pr.baseVertex].pos.x, maxV + 1, sizeof(ModelVertex), target,
                                    kError[l], 0, &err);
          if (c < 3 || c > prev * 4 / 5) c = 0;   // (no real saving: this level is the previous one)
        }
        pr.lodFirst[l] = (u32)indices.size(), pr.lodCount[l] = c;
        indices.insert(indices.end(), dst.begin(), dst.begin() + c);
        put(&c, 4);
        if (c) put(dst.data(), (size_t)c * 4), prev = c;
      }
    }
  writeFile(cache, outBlob);
}

}  // namespace kosmos
