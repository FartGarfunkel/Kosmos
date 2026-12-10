// assets_texcomp.h: block-compressed model textures (assets_texcomp.cpp): BC7 colour, BC5 normal maps, BC4 one channel,
// with mip levels, cached on disk by content.
#pragma once
#include <vector>

#include "core.h"

namespace kosmos {

enum class TexKind : u8 { Plain, Color, Normal, Single };   // Plain: RGBA8 as loaded (UI, sprites, effects...)
struct CompressedImage {
  u32 format = 0;                       // GL internal format
  int w = 0, h = 0;
  std::vector<std::vector<u8>> levels;  // level 0 first, down to 1 x 1
};
u32 texKindFormat(TexKind kind, bool srgb);
u64 texCompressKey(const u8* fileBytes, size_t n, TexKind kind, bool srgb);   // (the encoded file's bytes)
bool texCacheLoad(u64 key, CompressedImage& out);
// encode RGBA8 pixels (+ mip levels) and save under key; worker threads
bool texCompress(const u8* rgba, int w, int h, TexKind kind, bool srgb, u64 key, CompressedImage& out);

}  // namespace kosmos
