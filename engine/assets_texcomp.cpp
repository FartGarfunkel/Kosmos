// assets_texcomp.cpp: block-compressed textures for models (assets.cpp). A glTF material's pictures are compressed once,
// on a worker, with a full mip chain made on the CPU:
//   colour (base colour, emissive; also metallic-roughness)  BC7   1 byte/pixel   sRGB or linear as the slot wants
//   normal maps                                               BC5   1 byte/pixel   x, y kept; z rebuilt in pbr.glsl
//   occlusion (red only)                                      BC4   0.5 byte/pixel
// against 4 bytes/pixel for RGBA8. Mip levels are averaged in linear light (sRGB pictures), normals are renormalised.
// Results are cached in user()/cache/tex/<key>.bin, keyed by the picture's bytes, the kind and the encoder version, so
// a texture is encoded the first time a model with it is opened and read straight from disk afterwards.
// Encoders: bc7enc and rgbcx by Rich Geldreich (third_party/bc7enc, MIT).
#include <bc7enc.h>
#include <rgbcx.h>

#include <glad/gl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

#include "assets_texcomp.h"
#include "core.h"

namespace kosmos {

namespace {
constexpr u32 kMagic = 0x4b545843;   // "CXTK"
constexpr u32 kVersion = 1;
std::once_flag gInit;
void initEncoders() {
  std::call_once(gInit, [] {
    bc7enc_compress_block_init();
    rgbcx::init();
  });
}

float gToLin[256];
std::once_flag gLutInit;
inline float srgbToLin(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
inline u8 linToSrgb8(float l) {
  l = std::clamp(l, 0.0f, 1.0f);
  float c = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
  return (u8)std::lround(c * 255.0f);
}

// the next level down (each texel the average of up to 2x2 above it)
std::vector<u8> downsample(const std::vector<u8>& src, int w, int h, int nw, int nh, TexKind kind, bool srgb) {
  std::vector<u8> dst((size_t)nw * nh * 4);
  for (int y = 0; y < nh; y++)
    for (int x = 0; x < nw; x++) {
      int x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1), y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
      const u8* p[4] = {&src[((size_t)y0 * w + x0) * 4], &src[((size_t)y0 * w + x1) * 4], &src[((size_t)y1 * w + x0) * 4],
                        &src[((size_t)y1 * w + x1) * 4]};
      u8* o = &dst[((size_t)y * nw + x) * 4];
      if (kind == TexKind::Normal) {
        float v[3] = {0, 0, 0};
        for (auto* q : p)
          for (int c = 0; c < 3; c++) v[c] += q[c] / 127.5f - 1.0f;
        float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l < 1e-6f) v[0] = v[1] = 0, v[2] = 1, l = 1;
        for (int c = 0; c < 3; c++) o[c] = (u8)std::lround(std::clamp((v[c] / l + 1.0f) * 127.5f, 0.0f, 255.0f));
        o[3] = 255;
        continue;
      }
      for (int c = 0; c < 4; c++) {
        if (srgb && c < 3) {
          float s = 0;
          for (auto* q : p) s += gToLin[q[c]];
          o[c] = linToSrgb8(s * 0.25f);
        } else o[c] = (u8)((p[0][c] + p[1][c] + p[2][c] + p[3][c] + 2) / 4);
      }
    }
  return dst;
}

void encodeLevel(const std::vector<u8>& px, int w, int h, TexKind kind, bool srgb, std::vector<u8>& out) {
  int bw = (w + 3) / 4, bh = (h + 3) / 4;
  size_t bsize = kind == TexKind::Single ? 8 : 16;
  out.resize((size_t)bw * bh * bsize);
  bc7enc_compress_block_params bp;
  bc7enc_compress_block_params_init(&bp);
  if (!srgb) bc7enc_compress_block_params_init_linear_weights(&bp);
  u8 block[64];
  for (int by = 0; by < bh; by++)
    for (int bx = 0; bx < bw; bx++) {
      for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {   // (edge texels repeat past the picture)
          const u8* s = &px[((size_t)std::min(by * 4 + y, h - 1) * w + std::min(bx * 4 + x, w - 1)) * 4];
          memcpy(&block[(y * 4 + x) * 4], s, 4);
        }
      u8* dst = &out[((size_t)by * bw + bx) * bsize];
      if (kind == TexKind::Single) rgbcx::encode_bc4(dst, block, 4);
      else if (kind == TexKind::Normal) rgbcx::encode_bc5(dst, block, 0, 1, 4);
      else bc7enc_compress_block(dst, block, &bp);
    }
}

u64 bytesHash(const u8* p, size_t n) {
  u64 h = hash64(n ^ 0x7e57c0de);
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    u64 v;
    memcpy(&v, p + i, 8);
    h = hashCombine(h, v);
  }
  u64 tail = 0;
  memcpy(&tail, p + i, n - i);
  return hashCombine(h, tail);
}
}  // namespace

u32 texKindFormat(TexKind kind, bool srgb) {
  switch (kind) {
    case TexKind::Normal: return GL_COMPRESSED_RG_RGTC2;
    case TexKind::Single: return GL_COMPRESSED_RED_RGTC1;
    default: return srgb ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
  }
}

u64 texCompressKey(const u8* fileBytes, size_t n, TexKind kind, bool srgb) {
  return hashCombine(hashCombine(bytesHash(fileBytes, n), (u64)kind << 8 | (srgb ? 1 : 0)), kVersion);
}

static std::string cachePath(u64 key) { return paths::userFile("cache/tex/" + std::to_string(key) + ".bin"); }

bool texCacheLoad(u64 key, CompressedImage& out) {
  std::string blob;
  if (!readFile(cachePath(key), blob) || blob.size() < 24) return false;
  const u8* p = (const u8*)blob.data();
  const u8* end = p + blob.size();
  u32 hd[6];
  memcpy(hd, p, 24);
  p += 24;
  if (hd[0] != kMagic || hd[1] != kVersion || hd[3] == 0 || hd[4] == 0 || hd[5] == 0 || hd[5] > 16) return false;
  out.format = hd[2], out.w = (int)hd[3], out.h = (int)hd[4];
  out.levels.assign(hd[5], {});
  for (auto& l : out.levels) {
    if (p + 4 > end) return false;
    u32 n;
    memcpy(&n, p, 4);
    p += 4;
    if (p + n > end) return false;
    l.assign(p, p + n);
    p += n;
  }
  return true;
}

static void texCacheSave(u64 key, const CompressedImage& c) {
  std::string blob;
  u32 hd[6] = {kMagic, kVersion, c.format, (u32)c.w, (u32)c.h, (u32)c.levels.size()};
  blob.append((const char*)hd, 24);
  for (auto& l : c.levels) {
    u32 n = (u32)l.size();
    blob.append((const char*)&n, 4);
    blob.append((const char*)l.data(), l.size());
  }
  writeFile(cachePath(key), blob);
}

bool texCompress(const u8* rgba, int w, int h, TexKind kind, bool srgb, u64 key, CompressedImage& out) {
  if (kind == TexKind::Plain || w <= 0 || h <= 0) return false;
  initEncoders();
  std::call_once(gLutInit, [] {
    for (int i = 0; i < 256; i++) gToLin[i] = srgbToLin(i / 255.0f);
  });
  out.format = texKindFormat(kind, srgb);
  out.w = w, out.h = h;
  out.levels.clear();
  std::vector<u8> cur(rgba, rgba + (size_t)w * h * 4);
  int lw = w, lh = h;
  for (;;) {
    out.levels.emplace_back();
    encodeLevel(cur, lw, lh, kind, srgb && kind == TexKind::Color, out.levels.back());
    if (lw == 1 && lh == 1) break;
    int nw = std::max(1, lw / 2), nh = std::max(1, lh / 2);
    cur = downsample(cur, lw, lh, nw, nh, kind, srgb && kind == TexKind::Color);
    lw = nw, lh = nh;
  }
  texCacheSave(key, out);
  return true;
}

}  // namespace kosmos
