// heightmap.cpp: 16-bit height images for flat terrains (PlanetParams::heightmap). See planet.h (Heightmap).
// Formats: PNG (16-bit grey is best; 8-bit and colour images are read as their first channel), RAW/R16 (little-endian
// unsigned 16-bit, square, or name_<w>x<h>.raw). Paths: absolute, else the open project's folder, else the engine
// root. Decoded images are cached by path and file time, so new generators (every terrain setting change) share one.
#include <stb_image.h>

#include <algorithm>
#include <regex>

#include "planet.h"

namespace kosmos {

double Heightmap::sample(double x, double y, bool tile) const {
  if (w <= 0 || h <= 0) return 0;
  auto at = [&](i64 i, i64 j) -> double {
    if (tile) {
      i = ((i % w) + w) % w;
      j = ((j % h) + h) % h;
    } else {
      i = std::clamp<i64>(i, 0, w - 1);
      j = std::clamp<i64>(j, 0, h - 1);
    }
    return px[(size_t)j * w + (size_t)i] / 65535.0;
  };
  double fx = std::floor(x), fy = std::floor(y);
  i64 i = (i64)fx, j = (i64)fy;
  double tx = x - fx, ty = y - fy;
  double a = at(i, j) + (at(i + 1, j) - at(i, j)) * tx;
  double b = at(i, j + 1) + (at(i + 1, j + 1) - at(i, j + 1)) * tx;
  return a + (b - a) * ty;
}

static std::string resolveHeightmap(const std::string& p) {
  if (p.empty()) return p;
  if (isAbsPath(p)) return p;   // (platform)
  if (!paths::project().empty() && fileExists(paths::projectFile(p))) return paths::projectFile(p);
  return paths::root() + "/" + p;
}

std::shared_ptr<const Heightmap> loadHeightmap(const std::string& path, std::string* err) {
  static std::mutex mu;
  static std::unordered_map<std::string, std::pair<i64, std::shared_ptr<const Heightmap>>> cache;
  std::string file = resolveHeightmap(path);
  i64 mt = fileMTime(file);
  if (!mt) {
    if (err) *err = "heightmap not found: " + file;
    return nullptr;
  }
  std::lock_guard lk(mu);
  auto it = cache.find(file);
  if (it != cache.end() && it->second.first == mt) return it->second.second;
  std::string bytes;
  if (!readFile(file, bytes)) {
    if (err) *err = "cannot read " + file;
    return nullptr;
  }
  auto hm = std::make_shared<Heightmap>();
  std::string lower = file;
  std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
  bool raw = lower.ends_with(".raw") || lower.ends_with(".r16");
  if (raw) {
    size_t n = bytes.size() / 2;
    std::smatch m;
    static const std::regex dims("_(\\d+)x(\\d+)\\.(raw|r16)$");
    if (std::regex_search(lower, m, dims)) hm->w = std::stoi(m[1]), hm->h = std::stoi(m[2]);
    else hm->w = hm->h = (int)std::lround(std::sqrt((double)n));
    if ((size_t)hm->w * hm->h != n || n == 0) {
      if (err) *err = strf("%s: %zu samples is not %dx%d (name it name_<w>x<h>.raw)", file.c_str(), n, hm->w, hm->h);
      return nullptr;
    }
    hm->px.resize(n);
    for (size_t i = 0; i < n; i++) hm->px[i] = u16((u8)bytes[i * 2] | ((u8)bytes[i * 2 + 1] << 8));
  } else {
    int w = 0, h = 0, ch = 0;
    u16* d = stbi_load_16_from_memory((const stbi_uc*)bytes.data(), (int)bytes.size(), &w, &h, &ch, 1);
    if (!d) {
      if (err) *err = file + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "cannot decode");
      return nullptr;
    }
    hm->w = w, hm->h = h;
    hm->px.assign(d, d + (size_t)w * h);
    stbi_image_free(d);
  }
  KLOG("heightmap %s: %dx%d", file.c_str(), hm->w, hm->h);
  cache[file] = {mt, hm};
  return hm;
}

}  // namespace kosmos
