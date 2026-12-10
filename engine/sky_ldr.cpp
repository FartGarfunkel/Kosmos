// sky_ldr.cpp: (polishA) LDR skyboxes for the Look's sky picture (polishB's HDRI sky, render_sky.cpp): asset packs
// ship their skies as 6-face cubemaps of PNG/JPG, which become one equirectangular picture here (on the loading
// worker), so the background and the sky light work exactly as for an .hdr. Equirectangular PNG/JPG panoramas need
// nothing from here: stb_image reads them as linear floats like an .hdr.
// A cubemap is any of:
//  - a folder holding the six faces, or one face's file (its five siblings are found by name):
//      px nx py ny pz nz | posx negx ... | right left top bottom front back | right left up down front back |
//      rt lf up dn ft bk   (as a whole name or after _ - . or a space: "Sky_Front.png", "night-ft.jpg")
//    in OpenGL's cubemap order and orientation (+X right, -X left, +Y top, -Y bottom, +Z front, -Z back), the
//    convention of three.js, LearnOpenGL and most downloadable sets; Look.hdriRotation turns the result round "up";
//  - one picture laid out as a horizontal cross (4 x 3 squares), a vertical cross (3 x 4, -Z upside down at the
//    bottom) or a strip of six squares (6 x 1 or 1 x 6, faces in the order above).
// The picture's colours are sRGB (decoded to linear like stb_image does with LDR files, gamma 2.2).
#include <stb_image.h>

#include <cmath>
#include <filesystem>
#include <map>

#include "core.h"

namespace fs = std::filesystem;

namespace kosmos {

namespace {

struct Face {
  int w = 0, h = 0;
  std::vector<float> rgb;   // linear
  float rot = 0;            // (vertical cross: -Z is upside down)
};

std::string lowerS(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
const std::vector<std::vector<std::string>>& faceNames() {
  static const std::vector<std::vector<std::string>> n = {
      {"px", "nx", "py", "ny", "pz", "nz"},           {"posx", "negx", "posy", "negy", "posz", "negz"},
      {"right", "left", "top", "bottom", "front", "back"}, {"right", "left", "up", "down", "front", "back"},
      {"rt", "lf", "up", "dn", "ft", "bk"}};
  return n;
}
bool isPic(const std::string& f) {
  std::string l = lowerS(f);
  for (auto e : {".png", ".jpg", ".jpeg", ".tga", ".bmp"})
    if (l.ends_with(e)) return true;
  return false;
}
// "Sky_Front" -> ("sky_", "front"); "px" -> ("", "px")
bool splitFace(const std::string& stem, std::string& prefix, std::string& token) {
  std::string l = lowerS(stem);
  size_t p = l.find_last_of("_-. ");
  token = p == std::string::npos ? l : l.substr(p + 1);
  prefix = p == std::string::npos ? "" : l.substr(0, p + 1);
  for (auto& set : faceNames())
    for (auto& n : set)
      if (n == token) return true;
  return false;
}
// the six files of a set in a folder (prefix: only names starting with it)
bool findFaces(const std::string& dir, const std::string& prefix, std::string out[6]) {
  std::error_code ec;
  std::map<std::string, std::string> byToken;   // token -> file
  for (auto& e : fs::directory_iterator(dir, ec)) {
    if (!e.is_regular_file(ec) || !isPic(e.path().string())) continue;
    std::string pf, tk;
    if (!splitFace(e.path().stem().string(), pf, tk) || pf != prefix) continue;
    byToken[tk] = e.path().string();
  }
  for (auto& set : faceNames()) {
    bool all = true;
    for (int i = 0; i < 6 && all; i++) all = byToken.count(set[i]) > 0;
    if (!all) continue;
    for (int i = 0; i < 6; i++) out[i] = byToken[set[i]];
    return true;
  }
  return false;
}
bool loadLinear(const std::string& file, int& w, int& h, std::vector<float>& rgb, std::string& err) {
  int c = 0;
  stbi_uc* px = stbi_load(file.c_str(), &w, &h, &c, 3);
  if (!px) return err = file + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "cannot read"), false;
  float lut[256];
  for (int i = 0; i < 256; i++) lut[i] = std::pow(i / 255.0f, 2.2f);
  rgb.resize((size_t)w * h * 3);
  for (size_t i = 0; i < rgb.size(); i++) rgb[i] = lut[px[i]];
  stbi_image_free(px);
  return true;
}
Face cut(const std::vector<float>& img, int iw, int x0, int y0, int s, float rot) {
  Face f;
  f.w = f.h = s, f.rot = rot;
  f.rgb.resize((size_t)s * s * 3);
  for (int y = 0; y < s; y++)
    for (int x = 0; x < s; x++)
      for (int k = 0; k < 3; k++) f.rgb[((size_t)y * s + x) * 3 + k] = img[((size_t)(y0 + y) * iw + (x0 + x)) * 3 + k];
  return f;
}
vec3 sample(const Face& f, float s, float t) {   // s, t in [0, 1] (t down), bilinear, clamped
  if (f.rot != 0) s = 1 - s, t = 1 - t;
  float x = s * f.w - 0.5f, y = t * f.h - 0.5f;
  int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
  float fx = x - x0, fy = y - y0;
  auto at = [&](int xx, int yy) {
    xx = std::clamp(xx, 0, f.w - 1), yy = std::clamp(yy, 0, f.h - 1);
    const float* p = &f.rgb[((size_t)yy * f.w + xx) * 3];
    return vec3(p[0], p[1], p[2]);
  };
  return glm::mix(glm::mix(at(x0, y0), at(x0 + 1, y0), fx), glm::mix(at(x0, y0 + 1), at(x0 + 1, y0 + 1), fx), fy);
}
// a direction -> face and (s, t), OpenGL's cubemap rules
vec3 cubeAt(const Face faces[6], vec3 d) {
  vec3 a = glm::abs(d);
  int f;
  float sc, tc, ma;
  if (a.x >= a.y && a.x >= a.z) f = d.x > 0 ? 0 : 1, ma = a.x, sc = d.x > 0 ? -d.z : d.z, tc = -d.y;
  else if (a.y >= a.z) f = d.y > 0 ? 2 : 3, ma = a.y, sc = d.x, tc = d.y > 0 ? d.z : -d.z;
  else f = d.z > 0 ? 4 : 5, ma = a.z, sc = d.z > 0 ? d.x : -d.x, tc = -d.y;
  return sample(faces[f], 0.5f * (sc / ma + 1), 0.5f * (tc / ma + 1));
}

}  // namespace

// The sky picture at `file` as a cubemap, made equirectangular (rgba linear floats). false: not a cubemap (the
// caller reads it as a panorama), or err says what went wrong with one.
bool skyCubemapToEquirect(const std::string& file, int& W, int& H, std::vector<float>& rgba, std::string& err) {
  std::error_code ec;
  Face faces[6];
  std::string names[6];
  bool set = false;
  if (fs::is_directory(file, ec)) {
    if (!findFaces(file, "", names)) {   // (any prefix: the first complete set)
      std::map<std::string, int> prefixes;
      for (auto& e : fs::directory_iterator(file, ec)) {
        std::string pf, tk;
        if (isPic(e.path().string()) && splitFace(e.path().stem().string(), pf, tk)) prefixes[pf]++;
      }
      for (auto& [pf, n] : prefixes)
        if (n >= 6 && findFaces(file, pf, names)) break;
      if (names[0].empty()) return err = file + ": no six cubemap faces (px/nx/py/ny/pz/nz, right/left/top/bottom/front/back...)", true;
    }
    set = true;
  } else if (isPic(file)) {
    std::string pf, tk;
    if (splitFace(fs::path(file).stem().string(), pf, tk) && findFaces(fs::path(file).parent_path().string(), pf, names)) set = true;
  } else return false;
  if (set) {
    for (int i = 0; i < 6; i++)
      if (!loadLinear(names[i], faces[i].w, faces[i].h, faces[i].rgb, err)) return true;
  } else {   // one picture: a cross or a strip?
    int w = 0, h = 0, c = 0;
    if (!stbi_info(file.c_str(), &w, &h, &c) || w <= 0 || h <= 0) return false;
    enum { None, HCross, VCross, HStrip, VStrip } lay = None;
    if (w * 3 == h * 4) lay = HCross;
    else if (w * 4 == h * 3) lay = VCross;
    else if (w == h * 6) lay = HStrip;
    else if (h == w * 6) lay = VStrip;
    if (lay == None) return false;
    std::vector<float> img;
    if (!loadLinear(file, w, h, img, err)) return true;
    int s = lay == HCross ? w / 4 : lay == VCross ? w / 3 : lay == HStrip ? h : w;
    // cell (column, row) of +X -X +Y -Y +Z -Z
    static const int hc[6][2] = {{2, 1}, {0, 1}, {1, 0}, {1, 2}, {1, 1}, {3, 1}};
    static const int vc[6][2] = {{2, 1}, {0, 1}, {1, 0}, {1, 2}, {1, 1}, {1, 3}};
    for (int i = 0; i < 6; i++) {
      int cx = lay == HCross ? hc[i][0] : lay == VCross ? vc[i][0] : lay == HStrip ? i : 0;
      int cy = lay == HCross ? hc[i][1] : lay == VCross ? vc[i][1] : lay == VStrip ? i : 0;
      faces[i] = cut(img, w, cx * s, cy * s, s, lay == VCross && i == 5 ? 180.0f : 0.0f);
    }
  }
  int fw = faces[0].w;
  W = std::min(4096, std::max(64, fw * 4)), H = W / 2;
  rgba.assign((size_t)W * H * 4, 1.0f);
  const float PI = 3.14159265f;
  for (int j = 0; j < H; j++) {
    float theta = (j + 0.5f) / H * PI, st = std::sin(theta), ct = std::cos(theta);
    for (int i = 0; i < W; i++) {
      float phi = ((i + 0.5f) / W - 0.5f) * 2 * PI;   // (post.glsl hdriAt: u = atan(x, -z) / 2pi + 0.5, v = acos(y) / pi)
      vec3 c = cubeAt(faces, vec3(st * std::sin(phi), ct, -st * std::cos(phi)));
      float* o = &rgba[((size_t)j * W + i) * 4];
      o[0] = c.r, o[1] = c.g, o[2] = c.b;
    }
  }
  KLOG("sky %s: a cubemap of %d px faces, made %dx%d", file.c_str(), fw, W, H);
  return true;
}

}  // namespace kosmos
