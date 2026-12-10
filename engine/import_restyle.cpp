// import_restyle.cpp: (polishA) make one asset pack look like another: `import.restyle <source> --match <reference>
// [--out <dest>]`, Assets > Restyle Pack... (the Packs panel). Made for low-poly "Stylized" kits next to PS1-style packs:
// the originals are never touched; restyled copies, their prefabs and previews are written to the output folder
// (default <project>/assets/packs/<source>_restyled, prefabs in prefabs/packs/<source>_restyled).
//  1. The reference (a folder of the PSX packs' pictures and models) is measured:
//     - palettes: median cut over all its pictures (restyle.json paletteSize colours), and per material class
//       (wood, metal, concrete, rock, fabric, plastic, foliage: guessed from file names, else from colour);
//     - picture size (the median), texel density (texture pixels per metre on its models, from UV and surface areas),
//       grain (how far pixels stray from their neighbourhood: the noise PS1 textures carry) and a grain picture per
//       class (the reference pictures high-passed: 0.5 = no change).
//  2. Each source model (FBX/GLB/glTF/OBJ) is restyled one of two ways (restyle.json "mode": auto|keep|bake):
//     (a) keep: textured models (palette atlases) keep their geometry and UVs; each picture is redrawn with the
//         reference palette (ordered dither, the reference size at most) and named in the copy's .import.json. Flat
//         material colours become the nearest palette colour. A grain material (polishC's surface shaders:
//         materials/restyle/grain.surface.glsl, triplanar in the model's space, nearest texels) per material class
//         adds the reference's grain at its texel density.
//     (b) bake: static models with flat colours (material or vertex colours) get box-projected UVs (faces of one
//         colour and plane share a chart; charts packed in one picture) and their colour + the class grain are
//         baked into a low-resolution picture at the reference texel density, quantised to the palette with
//         ordered dither; written as glTF. Optional decimation to a triangle budget (meshoptimizer) first.
//     Scale is normalised (a power of ten when the kits' typical sizes differ by more than 3x; restyle.json "scale").
//  3. The output is imported like a pack (import_pack.cpp): prefabs, colliders, preset ps1 (nearest, exact colours).
//  4. Previews: for each model, original | restyled | a reference model of similar size, rendered under the PS1 look,
//     side by side in <out>/preview/<model>.png and all of them in <out>/preview/sheet.png.
// Tunables in <out>/restyle.json (written with the defaults the first time; edit and run again): paletteSize,
// paletteStrength, grainStrength, resolution ("auto" or px), texelDensity ("auto" or px/m), triangleBudget (0 off),
// mode, scale ("auto" or a factor), dither, previews.
#include <cgltf.h>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <meshoptimizer.h>
#include <stb_image.h>
#include <stb_image_write.h>
#include <ufbx.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <numeric>
#include <thread>

#include "assets.h"
#include "editor_internal.h"
#include "render_retro.h"

namespace fs = std::filesystem;

namespace kosmos {

json importPackFolder(const std::string& folder, const std::string& preset, const std::string& prefabsName);   // import_pack.cpp
std::vector<u8> base64Decode(const std::string& s);                                                          // terrain_edits.cpp

namespace {

// ---- pictures ---------------------------------------------------------------------------------------------------------
struct Pic {
  int w = 0, h = 0;
  std::vector<vec3> px;   // sRGB 0..1
  vec3 at(int x, int y) const { return px[(size_t)((y % h + h) % h) * w + (x % w + w) % w]; }
};
bool picFromBytes(const u8* b, size_t n, Pic& p) {
  int c;
  u8* d = stbi_load_from_memory(b, (int)n, &p.w, &p.h, &c, 3);
  if (!d) return false;
  p.px.resize((size_t)p.w * p.h);
  for (size_t i = 0; i < p.px.size(); i++) p.px[i] = vec3(d[i * 3], d[i * 3 + 1], d[i * 3 + 2]) / 255.0f;
  stbi_image_free(d);
  return true;
}
bool picLoad(const std::string& f, Pic& p) {
  std::string b;
  return readFile(f, b) && picFromBytes((const u8*)b.data(), b.size(), p);
}
bool picSave(const std::string& f, const Pic& p) {
  std::vector<u8> d((size_t)p.w * p.h * 3);
  for (size_t i = 0; i < p.px.size(); i++)
    for (int k = 0; k < 3; k++) d[i * 3 + k] = (u8)std::lround(std::clamp(p.px[i][k], 0.0f, 1.0f) * 255);
  std::error_code ec;
  fs::create_directories(fs::path(f).parent_path(), ec);
  return stbi_write_png(f.c_str(), p.w, p.h, 3, d.data(), p.w * 3) != 0;
}
Pic shrinkTo(const Pic& p, int maxSide) {   // box filter by a whole factor
  int f = 1;
  while (std::max(p.w, p.h) / (f * 2) >= maxSide && std::max(p.w, p.h) / f > maxSide) f *= 2;
  while (std::max(p.w, p.h) / f > maxSide) f++;
  if (f <= 1) return p;
  Pic o;
  o.w = std::max(1, p.w / f), o.h = std::max(1, p.h / f);
  o.px.assign((size_t)o.w * o.h, vec3(0));
  for (int y = 0; y < o.h; y++)
    for (int x = 0; x < o.w; x++) {
      vec3 s(0);
      for (int j = 0; j < f; j++)
        for (int i = 0; i < f; i++) s += p.at(x * f + i, y * f + j);
      o.px[(size_t)y * o.w + x] = s / float(f * f);
    }
  return o;
}
float luma(vec3 c) { return glm::dot(c, vec3(0.2126f, 0.7152f, 0.0722f)); }

// ---- palettes ---------------------------------------------------------------------------------------------------------
std::vector<vec3> medianCut(std::vector<vec3> px, int n) {
  if (px.empty()) return {};
  struct Box {
    size_t a, b;
  };
  std::vector<Box> boxes{{0, px.size()}};
  auto range = [&](const Box& bx, int& axis) {
    vec3 lo(1e9f), hi(-1e9f);
    for (size_t i = bx.a; i < bx.b; i++) lo = glm::min(lo, px[i]), hi = glm::max(hi, px[i]);
    vec3 r = hi - lo;
    axis = r.x >= r.y && r.x >= r.z ? 0 : r.y >= r.z ? 1 : 2;
    return r[axis];
  };
  while ((int)boxes.size() < n) {
    int best = -1, axis = 0;
    float br = 0;
    for (size_t i = 0; i < boxes.size(); i++) {
      int ax;
      float r = range(boxes[i], ax);
      if (boxes[i].b - boxes[i].a > 1 && r > br) br = r, best = (int)i, axis = ax;
    }
    if (best < 0 || br < 1e-4f) break;
    Box bx = boxes[best];
    size_t mid = bx.a + (bx.b - bx.a) / 2;
    std::nth_element(px.begin() + (long)bx.a, px.begin() + (long)mid, px.begin() + (long)bx.b, [axis](const vec3& p, const vec3& q) { return p[axis] < q[axis]; });
    boxes[best] = {bx.a, mid};
    boxes.push_back({mid, bx.b});
  }
  std::vector<vec3> out;
  for (auto& bx : boxes) {
    vec3 s(0);
    for (size_t i = bx.a; i < bx.b; i++) s += px[i];
    out.push_back(s / float(bx.b - bx.a));
  }
  return out;
}
vec3 nearest(const std::vector<vec3>& pal, vec3 c) {
  vec3 best = c;
  float bd = 1e9f;
  for (auto& p : pal) {
    vec3 d = (p - c) * vec3(0.30f, 0.59f, 0.11f) * 3.0f;   // (luma-weighted distance)
    float e = glm::dot(d, d) + 0.25f * glm::dot(p - c, p - c);
    if (e < bd) bd = e, best = p;
  }
  return best;
}
float bayer4(int x, int y) {
  static const float m[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
  return (m[(y & 3) * 4 + (x & 3)] + 0.5f) / 16.0f - 0.5f;
}
vec3 quantise(const std::vector<vec3>& pal, vec3 c, int x, int y, float dither, float strength, float spread) {
  if (pal.empty()) return c;
  vec3 q = nearest(pal, glm::clamp(c + vec3(bayer4(x, y) * spread * dither), vec3(0), vec3(1)));
  return glm::mix(c, q, std::clamp(strength, 0.0f, 1.0f));
}

// a colour the reference has nothing near (a green for a pack of browns): its hue is kept, at the reference's typical
// saturation and brightness, in three shades (so the dither has steps), and added to the palette for this model
vec3 hsv(vec3 c) {
  float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b}), d = mx - mn, h = 0;
  if (d > 1e-5f) {
    if (mx == c.r) h = std::fmod((c.g - c.b) / d, 6.0f);
    else if (mx == c.g) h = (c.b - c.r) / d + 2;
    else h = (c.r - c.g) / d + 4;
    h /= 6;
    if (h < 0) h += 1;
  }
  return vec3(h, mx > 0 ? d / mx : 0, mx);
}
vec3 rgbOf(vec3 v) {
  float h = v.x * 6, s = v.y, x = v.z, c = x * s, m = x - c, k = c * (1 - std::abs(std::fmod(h, 2.0f) - 1));
  vec3 r = h < 1 ? vec3(c, k, 0) : h < 2 ? vec3(k, c, 0) : h < 3 ? vec3(0, c, k) : h < 4 ? vec3(0, k, c) : h < 5 ? vec3(k, 0, c) : vec3(c, 0, k);
  return r + m;
}
float perceptual(vec3 a, vec3 b) {
  vec3 d = (a - b) * vec3(0.30f, 0.59f, 0.11f) * 3.0f;
  return std::sqrt(glm::dot(d, d) + 0.25f * glm::dot(a - b, a - b));
}
std::vector<vec3> paletteFor(const std::vector<vec3>& base, const std::vector<vec3>& colours, bool keepHues) {
  if (!keepHues || base.empty()) return base;
  std::vector<float> ss, vs;
  for (auto& c : base) {
    vec3 h = hsv(c);
    ss.push_back(h.y), vs.push_back(h.z);
  }
  std::sort(ss.begin(), ss.end()), std::sort(vs.begin(), vs.end());
  float sMed = ss[ss.size() / 2], vMed = vs[vs.size() / 2];
  std::vector<vec3> out = base;
  for (auto& c : colours) {
    float best = 1e9f;
    for (auto& p : out) best = std::min(best, perceptual(p, c));
    vec3 h = hsv(c);
    if (best < 0.16f || h.y < 0.2f) continue;   // (near enough, or a grey: the reference's greys and browns serve)
    float s = glm::mix(h.y, sMed, 0.5f), v = glm::mix(h.z, vMed, 0.5f);
    for (float dv : {-0.14f, 0.0f, 0.12f}) out.push_back(rgbOf(vec3(h.x, s, std::clamp(v + dv, 0.05f, 1.0f))));
  }
  return out;
}

// ---- material classes -------------------------------------------------------------------------------------------------
std::string classOf(const std::string& names, vec3 colour) {
  std::string l;
  for (char c : names) l += (char)std::tolower((unsigned char)c);
  static const std::vector<std::pair<const char*, std::vector<const char*>>> kw = {
      {"foliage", {"leaf", "leaves", "grass", "bush", "plant", "foliage", "fern", "hedge", "pine", "tree_top", "canopy"}},
      {"wood", {"wood", "plank", "log", "crate", "barrel", "bark", "trunk", "table", "chair", "fence", "door", "branch", "timber"}},
      {"metal", {"metal", "iron", "steel", "pipe", "gun", "rail", "rust", "chrome", "copper", "tin", "can"}},
      {"rock", {"rock", "stone", "cliff", "boulder", "pebble", "gravel", "cave"}},
      {"concrete", {"concrete", "cement", "wall", "floor", "brick", "tile", "plaster", "asphalt", "road", "pavement", "house", "building"}},
      {"fabric", {"cloth", "fabric", "curtain", "carpet", "sofa", "bed", "flag", "rug", "tent", "pillow", "shirt"}},
      {"plastic", {"plastic", "bin", "toy", "bottle", "bucket", "cone", "sign"}}};
  for (auto& [cls, words] : kw)
    for (auto w : words)
      if (l.find(w) != std::string::npos) return cls;
  // by colour: hue / saturation / value
  float mx = std::max({colour.r, colour.g, colour.b}), mn = std::min({colour.r, colour.g, colour.b}), d = mx - mn;
  float s = mx > 0 ? d / mx : 0, h = 0;
  if (d > 1e-4f) {
    if (mx == colour.r) h = 60 * std::fmod((colour.g - colour.b) / d, 6.0f);
    else if (mx == colour.g) h = 60 * ((colour.b - colour.r) / d + 2);
    else h = 60 * ((colour.r - colour.g) / d + 4);
    if (h < 0) h += 360;
  }
  if (s > 0.25f && h > 70 && h < 170) return "foliage";
  if (s > 0.25f && h >= 15 && h <= 50 && mx < 0.8f) return "wood";
  if (s < 0.15f) return mx < 0.45f ? "rock" : "concrete";
  return "plastic";
}

// ---- the reference --------------------------------------------------------------------------------------------------
struct Reference {
  std::vector<vec3> palette;
  std::map<std::string, std::vector<vec3>> classPalette;
  std::map<std::string, Pic> grain;   // per class (and "all")
  std::map<std::string, float> grainAmp;
  int resolution = 64;
  float density = 64;                 // px per metre
  bool densityMeasured = false;
  float medianSize = 1;               // metres (models' largest extent)
  std::vector<std::pair<std::string, float>> models;   // absolute path, extent
  std::vector<std::pair<std::string, float>> texturedModels;
  int pictures = 0;
  std::vector<std::string> notes;
};

bool isModelFile(const std::string& f) { return assetIsModelFile(f); }
bool isPicFile(const std::string& f) {
  std::string l = f;
  for (auto& c : l) c = (char)std::tolower((unsigned char)c);
  return l.ends_with(".png") || l.ends_with(".jpg") || l.ends_with(".jpeg") || l.ends_with(".tga") || l.ends_with(".bmp");
}
std::vector<std::string> filesIn(const std::string& dir, bool (*want)(const std::string&)) {
  std::vector<std::string> out;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (ec) break;
    std::string n = it->path().filename().string();
    if (it->is_directory(ec) && (n == ".godot" || n == "Library" || n == ".git" || n.ends_with("_restyled"))) {
      it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec) && want(it->path().string())) out.push_back(it->path().string());
  }
  std::sort(out.begin(), out.end());
  return out;
}

// a model's triangles with node transforms (static meshes; skinned ones in bind pose)
struct Tri {
  vec3 p[3];
  vec2 uv[3];
  vec4 col[3];
  int material = -1;
};
std::vector<Tri> trianglesOf(const ModelData& d, bool& skinned) {
  std::vector<Tri> out;
  std::vector<mat4> g(d.nodes.size(), mat4(1));
  for (size_t i = 0; i < d.nodes.size(); i++) {
    const ModelNode& n = d.nodes[i];
    mat4 l = glm::translate(mat4(1), n.t) * glm::mat4_cast(n.r) * glm::scale(mat4(1), n.s);
    g[i] = n.parent >= 0 && n.parent < (int)i ? g[n.parent] * l : l;
  }
  skinned = false;
  for (size_t ni = 0; ni < d.nodes.size(); ni++) {
    const ModelNode& n = d.nodes[ni];
    if (n.mesh < 0 || n.mesh >= (int)d.meshes.size()) continue;
    bool sk = n.skin >= 0;
    for (auto& pr : d.meshes[n.mesh].prims) {
      sk |= pr.skinned;
      skinned |= sk;
      for (u32 k = 0; k + 2 < pr.indexCount; k += 3) {
        Tri t;
        t.material = pr.material;
        for (int j = 0; j < 3; j++) {
          const ModelVertex& v = d.verts[(size_t)pr.baseVertex + d.indices[pr.firstIndex + k + j]];
          t.p[j] = sk ? v.pos : vec3(g[ni] * vec4(v.pos, 1));
          t.uv[j] = v.uv;
          t.col[j] = glm::unpackUnorm4x8(v.color);
        }
        out.push_back(t);
      }
    }
  }
  return out;
}
float extentOf(const std::vector<Tri>& tris) {
  vec3 lo(1e30f), hi(-1e30f);
  for (auto& t : tris)
    for (auto& p : t.p) lo = glm::min(lo, p), hi = glm::max(hi, p);
  return hi.x >= lo.x ? std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}) : 0.0f;
}

// a material's base picture: a file, or the bytes inside a glTF/GLB or FBX
bool materialPicture(const std::string& file, const ModelData& d, size_t mi, Pic& out) {
  const PbrMaterial& m = d.materials[mi];
  if (m.baseTex && m.baseTex->path.find('#') == std::string::npos) {
    std::string f = assets().resolve(m.baseTex->path);
    if (fileExists(f)) return picLoad(f, out);
  }
  std::string l = file;
  for (auto& c : l) c = (char)std::tolower((unsigned char)c);
  if (l.ends_with(".glb") || l.ends_with(".gltf")) {
    cgltf_options opt{};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&opt, file.c_str(), &data) != cgltf_result_success) return false;
    bool ok = false;
    if (cgltf_load_buffers(&opt, data, file.c_str()) == cgltf_result_success && mi < data->materials_count) {
      const cgltf_texture* t = data->materials[mi].pbr_metallic_roughness.base_color_texture.texture;
      const cgltf_image* im = t ? t->image : nullptr;
      if (im && im->buffer_view && im->buffer_view->buffer->data)
        ok = picFromBytes((const u8*)im->buffer_view->buffer->data + im->buffer_view->offset, im->buffer_view->size, out);
      else if (im && im->uri) {
        std::string u = im->uri;
        if (u.rfind("data:", 0) == 0) {
          size_t comma = u.find(',');
          std::vector<u8> b = comma != std::string::npos ? base64Decode(u.substr(comma + 1)) : std::vector<u8>();
          if (!b.empty()) ok = picFromBytes(b.data(), b.size(), out);
        } else {
          cgltf_decode_uri(u.data());
          ok = picLoad((fs::path(file).parent_path() / u.c_str()).string(), out);
        }
      }
    }
    cgltf_free(data);
    return ok;
  }
  if (l.ends_with(".fbx")) {
    ufbx_load_opts o{};
    ufbx_error err;
    ufbx_scene* sc = ufbx_load_file(file.c_str(), &o, &err);
    if (!sc) return false;
    bool ok = false;
    if (mi < sc->materials.count)
      if (const ufbx_texture* t = sc->materials.data[mi]->pbr.base_color.texture; t && t->content.size)
        ok = picFromBytes((const u8*)t->content.data, t->content.size, out);
    ufbx_free_scene(sc);
    return ok;
  }
  return false;
}

Reference measure(const std::string& dir, int paletteSize) {
  Reference R;
  std::vector<vec3> all;
  std::map<std::string, std::vector<vec3>> byClass;
  std::map<std::string, std::vector<std::pair<Pic, float>>> grainsByClass;   // (high-passed picture, amplitude)
  std::vector<int> sizes;
  for (auto& f : filesIn(dir, isPicFile)) {
    Pic p;
    if (!picLoad(f, p) || p.w < 4 || p.h < 4) continue;
    R.pictures++;
    sizes.push_back(std::max(p.w, p.h));
    vec3 mean(0);
    for (auto& c : p.px) mean += c;
    mean /= float(p.px.size());
    std::string cls = classOf(fs::path(f).stem().string(), mean);
    size_t step = std::max<size_t>(1, p.px.size() / 4096);
    for (size_t i = 0; i < p.px.size(); i += step) all.push_back(p.px[i]), byClass[cls].push_back(p.px[i]);
    // grain: luminance minus its 3x3 mean
    Pic hp;
    hp.w = p.w, hp.h = p.h;
    hp.px.resize(p.px.size());
    double amp = 0, lum = 0;
    for (int y = 0; y < p.h; y++)
      for (int x = 0; x < p.w; x++) {
        float c = luma(p.at(x, y)), s = 0;
        for (int j = -1; j <= 1; j++)
          for (int i = -1; i <= 1; i++) s += luma(p.at(x + i, y + j));
        float d = c - s / 9.0f;
        hp.px[(size_t)y * p.w + x] = vec3(d);
        amp += std::abs(d), lum += c;
      }
    float a = (float)(amp / std::max(lum, 1e-6));   // relative to the brightness
    grainsByClass[cls].push_back({hp, a});
    grainsByClass["all"].push_back({hp, a});
  }
  if (!sizes.empty()) {
    std::sort(sizes.begin(), sizes.end());
    R.resolution = sizes[sizes.size() / 2];
  }
  R.palette = medianCut(all, paletteSize);
  for (auto& [cls, px] : byClass) R.classPalette[cls] = medianCut(px, std::max(8, paletteSize / 2));
  for (auto& [cls, list] : grainsByClass) {   // the class's most typical picture, normalised to 0.5 +- grain
    std::vector<float> amps;
    for (auto& [p, a] : list) amps.push_back(a);
    std::sort(amps.begin(), amps.end());
    float med = amps[amps.size() / 2];
    const Pic* pick = &list[0].first;
    float bd = 1e9f;
    for (auto& [p, a] : list)
      if (std::abs(a - med) < bd) bd = std::abs(a - med), pick = &p;
    Pic g = *pick;
    float mabs = 0;
    for (auto& c : g.px) mabs += std::abs(c.x);
    mabs = std::max(mabs / float(g.px.size()), 1e-4f);
    for (auto& c : g.px) c = vec3(std::clamp(0.5f + c.x / mabs * 0.12f, 0.0f, 1.0f));   // (0.12: the mean step from 0.5)
    R.grain[cls] = g;
    R.grainAmp[cls] = med;
  }
  // models: size and texel density
  std::vector<float> dens, ext;
  for (auto& f : filesIn(dir, isModelFile)) {
    ModelData d;
    std::string err;
    if (!assetsBuildModelData(f, d, err)) continue;
    bool sk;
    std::vector<Tri> tris = trianglesOf(d, sk);
    float e = extentOf(tris);
    if (e <= 0) continue;
    R.models.push_back({f, e});
    ext.push_back(e);
    // density: per textured material, sqrt(texture px^2 covered / m^2)
    std::map<int, ivec2> texSize;
    for (size_t mi = 0; mi < d.materials.size(); mi++) {
      Pic p;
      if (materialPicture(f, d, mi, p)) texSize[(int)mi] = ivec2(p.w, p.h);
    }
    if (!texSize.empty()) R.texturedModels.push_back({f, e});   // (previews compare with these: they show their pictures)
    double px2 = 0, m2 = 0;
    for (auto& t : tris) {
      auto it = texSize.find(t.material);
      if (it == texSize.end()) continue;
      float a3 = glm::length(glm::cross(t.p[1] - t.p[0], t.p[2] - t.p[0])) * 0.5f;
      vec2 u1 = t.uv[1] - t.uv[0], u2 = t.uv[2] - t.uv[0];
      float a2 = std::abs(u1.x * u2.y - u1.y * u2.x) * 0.5f * (float)it->second.x * (float)it->second.y;
      px2 += a2, m2 += a3;
    }
    if (m2 > 1e-6 && px2 > 0) dens.push_back((float)std::sqrt(px2 / m2));
  }
  if (!ext.empty()) {
    std::sort(ext.begin(), ext.end());
    R.medianSize = ext[ext.size() / 2];
  }
  if (!dens.empty()) {
    std::sort(dens.begin(), dens.end());
    R.density = dens[dens.size() / 2], R.densityMeasured = true;
  } else R.notes.push_back("no textured models in the reference: texel density assumed 64 px/m");
  return R;
}

// ---- writing a static glTF (bake mode) --------------------------------------------------------------------------------
bool writeGltf(const std::string& path, const std::vector<vec3>& P, const std::vector<vec3>& N, const std::vector<vec2>& UV, const std::vector<u32>& I,
               const std::string& picture, const std::string& name) {
  std::string bin;
  auto put = [&](const void* p, size_t n) {
    size_t o = bin.size();
    bin.append((const char*)p, n);
    while (bin.size() % 4) bin.push_back(0);
    return o;
  };
  size_t oP = put(P.data(), P.size() * 12), oN = put(N.data(), N.size() * 12), oU = put(UV.data(), UV.size() * 8), oI = put(I.data(), I.size() * 4);
  vec3 lo(1e30f), hi(-1e30f);
  for (auto& p : P) lo = glm::min(lo, p), hi = glm::max(hi, p);
  std::string binName = fs::path(path).stem().string() + ".bin";
  json g{{"asset", {{"version", "2.0"}, {"generator", "Kosmos import.restyle"}}},
         {"scene", 0},
         {"scenes", json::array({json{{"nodes", {0}}}})},
         {"nodes", json::array({json{{"name", name}, {"mesh", 0}}})},
         {"meshes", json::array({json{{"primitives", json::array({json{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}}}, {"indices", 3}, {"material", 0}}})}}})},
         {"materials", json::array({json{{"name", "restyled"},
                                         {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}, {"metallicFactor", 0}, {"roughnessFactor", 0.9}}}}})},
         {"textures", json::array({json{{"source", 0}, {"sampler", 0}}})},
         {"samplers", json::array({json{{"magFilter", 9728}, {"minFilter", 9984}}})},
         {"images", json::array({json{{"uri", picture}}})},
         {"buffers", json::array({json{{"byteLength", bin.size()}, {"uri", binName}}})},
         {"bufferViews", json::array({json{{"buffer", 0}, {"byteOffset", oP}, {"byteLength", P.size() * 12}, {"target", 34962}},
                                      json{{"buffer", 0}, {"byteOffset", oN}, {"byteLength", N.size() * 12}, {"target", 34962}},
                                      json{{"buffer", 0}, {"byteOffset", oU}, {"byteLength", UV.size() * 8}, {"target", 34962}},
                                      json{{"buffer", 0}, {"byteOffset", oI}, {"byteLength", I.size() * 4}, {"target", 34963}}})},
         {"accessors", json::array({json{{"bufferView", 0}, {"componentType", 5126}, {"count", P.size()}, {"type", "VEC3"}, {"min", {lo.x, lo.y, lo.z}}, {"max", {hi.x, hi.y, hi.z}}},
                                    json{{"bufferView", 1}, {"componentType", 5126}, {"count", N.size()}, {"type", "VEC3"}},
                                    json{{"bufferView", 2}, {"componentType", 5126}, {"count", UV.size()}, {"type", "VEC2"}},
                                    json{{"bufferView", 3}, {"componentType", 5125}, {"count", I.size()}, {"type", "SCALAR"}}})}};
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  return writeFile((fs::path(path).parent_path() / binName).string(), bin) && writeFile(path, g.dump(1));
}

// ---- the tool ---------------------------------------------------------------------------------------------------------
struct Cfg {
  int paletteSize = 32;
  float paletteStrength = 1, grainStrength = 1, dither = 1;
  std::string resolution = "auto", texelDensity = "auto", mode = "auto", scale = "auto";
  int triangleBudget = 0, previews = 8;
  bool keepHues = true;   // a hue the reference lacks gets its own shades (else: the nearest reference colour, whatever its hue)
  json toJson() const {
    return json{{"paletteSize", paletteSize}, {"paletteStrength", paletteStrength}, {"grainStrength", grainStrength}, {"dither", dither},
                {"resolution", resolution},   {"texelDensity", texelDensity},       {"mode", mode},                   {"scale", scale},
                {"triangleBudget", triangleBudget}, {"previews", previews}, {"keepHues", keepHues},
                {"_help", "paletteSize: colours (16-64); paletteStrength / grainStrength 0..1+; resolution / texelDensity: auto or a number (px, px per m); "
                          "mode: auto|keep|bake; scale: auto or a factor; triangleBudget: 0 off; previews: how many models get a side-by-side picture; "
                          "keepHues: a hue the reference lacks keeps its own shades"}};
  }
  void from(const json& j) {
    auto str = [&](const char* k, std::string& v) {
      if (j.contains(k)) v = j[k].is_string() ? j[k].get<std::string>() : j[k].dump();
    };
    paletteSize = std::clamp(j.value("paletteSize", paletteSize), 2, 256);
    paletteStrength = j.value("paletteStrength", paletteStrength);
    grainStrength = j.value("grainStrength", grainStrength);
    dither = j.value("dither", dither);
    triangleBudget = std::max(0, j.value("triangleBudget", triangleBudget));
    previews = std::max(0, j.value("previews", previews));
    keepHues = j.value("keepHues", keepHues);
    str("resolution", resolution), str("texelDensity", texelDensity), str("mode", mode), str("scale", scale);
  }
};

std::string rootRel(const std::string& abs) {
  std::string r = paths::root() + "/";
  return abs.rfind(r, 0) == 0 ? abs.substr(r.size()) : abs;
}
std::string projRel(const std::string& abs) {
  std::string r = paths::projectFile("");
  if (!r.empty() && r.back() != '/') r += '/';
  return abs.rfind(r, 0) == 0 ? abs.substr(r.size()) : abs;
}
std::string safeName(const std::string& s) {
  std::string o;
  for (char c : s) o += std::isalnum((unsigned char)c) || c == '-' ? c : '_';
  return o;
}

const char* kGrainShader = R"(// grain.surface.glsl: written by import.restyle (engine/import_restyle.cpp). A PS1-style detail texture measured from the
// reference pack, laid on the model from its own space (each face takes the axis it faces most), nearest texels.
uniform sampler2D grain;        // texture linear: the grain (0.5 = no change)
uniform float strength = 0.15;  // [0, 1] how much it darkens and lightens
uniform float density = 64.0;   // [4, 512] grain texels per metre
void surface(inout Surface s, SurfaceIn i) {
  vec3 p = i.localPos;
  vec3 a = abs(cross(dFdx(p), dFdy(p)));
  vec2 q = a.x > a.y && a.x > a.z ? p.zy : (a.y > a.z ? p.xz : p.xy);
  ivec2 sz = textureSize(grain, 0);
  ivec2 t = ivec2(mod(floor(q * density), vec2(sz)));
  float g = texelFetch(grain, t, 0).r;
  s.albedo *= max(1.0 + (g - 0.5) * 2.0 * strength, 0.0);
}
)";

struct ModelResult {
  std::string src, out, mode, cls, why;
  int pictures = 0, colours = 0, trisIn = 0, trisOut = 0;
  float extent = 0;
  std::string error;
};

json restyle(const std::string& srcIn, const std::string& refIn, const std::string& outIn, std::vector<ModelResult>& results, Reference& R, Cfg& C,
             std::string& outAbs, std::string& prefabsName) {
  std::error_code ec;
  std::string src = fs::weakly_canonical(srcIn, ec).string(), ref = fs::weakly_canonical(refIn, ec).string();
  while (src.size() > 1 && src.back() == '/') src.pop_back();
  if (!fs::is_directory(src, ec)) return json{{"error", "not a folder: " + srcIn}};
  if (!fs::is_directory(ref, ec)) return json{{"error", "not a folder (the reference): " + refIn}};
  if (paths::project().empty()) return json{{"error", "no project open"}};
  std::string name = safeName(fs::path(src).filename().string());
  prefabsName = name + "_restyled";
  outAbs = outIn.empty() ? paths::projectFile("assets/packs/" + prefabsName) : (outIn[0] == '/' ? outIn : paths::projectFile(outIn));
  if (outAbs.rfind(src + "/", 0) == 0 || outAbs == src) return json{{"error", "the output must not be inside the source (originals are never touched)"}};
  fs::create_directories(outAbs, ec);
  // tunables
  std::string cfgFile = outAbs + "/restyle.json";
  json cj;
  if (loadJson(cfgFile, cj)) C.from(cj);
  saveJson(cfgFile, C.toJson());
  // 1. the reference
  R = measure(ref, C.paletteSize);
  if (R.palette.empty()) return json{{"error", "no pictures in the reference " + ref}};
  int res = C.resolution == "auto" ? R.resolution : std::max(8, std::atoi(C.resolution.c_str()));
  float density = C.texelDensity == "auto" ? R.density : std::max(1.0f, (float)std::atof(C.texelDensity.c_str()));
  float spread = 0.5f / std::cbrt((float)std::max<size_t>(2, R.palette.size()));   // (one palette step, roughly)
  // grain pictures + their materials (one per class)
  std::string grainDir = outAbs + "/_grain";
  std::string shaderRel = "materials/restyle/grain.surface.glsl";
  writeFile(paths::projectFile(shaderRel), kGrainShader);
  auto materialFor = [&](const std::string& cls) -> std::string {
    std::string c = R.grain.count(cls) ? cls : "all";
    std::string pic = grainDir + "/" + c + ".png";
    if (!fileExists(pic)) picSave(pic, R.grain[c]);
    std::string mat = "materials/restyle/" + prefabsName + "/" + cls + ".material.json";
    float amp = std::clamp(R.grainAmp[c] * 3.0f * C.grainStrength, 0.0f, 1.0f);
    saveJson(paths::projectFile(mat), json{{"shader", shaderRel}, {"params", {{"grain", projRel(pic)}, {"strength", amp}, {"density", density}}}});
    return mat;
  };
  // 2. scale: the kits' typical sizes
  std::vector<std::string> models = filesIn(src, isModelFile);
  if (models.empty()) return json{{"error", "no models (.fbx .glb .gltf .obj) in " + src}};
  std::vector<float> ext;
  std::vector<ModelData> datas(models.size());
  std::vector<std::vector<Tri>> tris(models.size());
  std::vector<bool> skinned(models.size()), ok(models.size());
  for (size_t i = 0; i < models.size(); i++) {
    std::string err;
    ok[i] = assetsBuildModelData(models[i], datas[i], err);
    ModelResult r;
    r.src = models[i];
    if (!ok[i]) r.error = err;
    else {
      bool sk;
      tris[i] = trianglesOf(datas[i], sk);
      skinned[i] = sk;
      r.extent = extentOf(tris[i]);
      if (r.extent > 0) ext.push_back(r.extent);
    }
    results.push_back(r);
  }
  float scale = 1;
  if (C.scale != "auto") scale = std::max(1e-4f, (float)std::atof(C.scale.c_str()));
  else if (!ext.empty() && !R.models.empty()) {
    std::sort(ext.begin(), ext.end());
    float ratio = R.medianSize / ext[ext.size() / 2];
    if (ratio > 3 || ratio < 1.0f / 3) scale = std::pow(10.0f, std::round(std::log10(ratio)));
  }
  // 3. each model
  for (size_t i = 0; i < models.size(); i++) {
    ModelResult& r = results[i];
    if (!ok[i]) continue;
    const ModelData& d = datas[i];
    std::string rel = fs::relative(models[i], src, ec).string();
    std::string stem = fs::path(rel).stem().string();
    std::string outDir = (fs::path(outAbs) / fs::path(rel).parent_path()).string();
    fs::create_directories(outDir, ec);
    r.trisIn = (int)tris[i].size();
    // its class: names, then the average colour
    std::string names = stem;
    vec3 avg(0);
    float wsum = 0;
    for (auto& m : d.materials) names += " " + m.name;
    for (auto& t : tris[i]) {
      vec4 mc = t.material >= 0 && t.material < (int)d.materials.size() ? d.materials[t.material].baseColor : vec4(1);
      vec3 c = vec3(mc) * vec3(t.col[0]);
      float a = glm::length(glm::cross(t.p[1] - t.p[0], t.p[2] - t.p[0]));
      avg += c * a, wsum += a;
    }
    avg = wsum > 0 ? glm::pow(avg / wsum, vec3(1 / 2.2f)) : vec3(0.5f);
    r.cls = classOf(names, avg);
    std::vector<vec3> pal = R.classPalette.count(r.cls) && R.classPalette[r.cls].size() >= 4 ? R.classPalette[r.cls] : R.palette;
    // which way
    bool textured = false;
    std::vector<Pic> pics(d.materials.size());
    std::vector<bool> hasPic(d.materials.size(), false);
    for (size_t mi = 0; mi < d.materials.size(); mi++) hasPic[mi] = materialPicture(models[i], d, mi, pics[mi]), textured |= hasPic[mi];
    std::string mode = C.mode;
    if (mode == "auto") mode = textured ? "keep" : "bake";
    if (mode == "bake" && skinned[i]) mode = "keep", r.why = "skinned: kept (bake needs a static mesh)";
    r.mode = mode;
    json settings = json::object();
    settings["preset"] = "ps1";
    if (scale != 1) settings["scale"] = scale;
    if (mode == "keep") {
      // the model as it is (and what it needs beside it), its pictures redrawn, flat colours to the palette
      std::string dst = (fs::path(outDir) / fs::path(rel).filename()).string();
      fs::copy_file(models[i], dst, fs::copy_options::overwrite_existing, ec);
      for (auto& e : fs::directory_iterator(fs::path(models[i]).parent_path(), ec)) {   // (.bin .mtl and pictures it may name)
        std::string ext2 = e.path().extension().string();
        for (auto& c : ext2) c = (char)std::tolower((unsigned char)c);
        if (ext2 == ".bin" || ext2 == ".mtl" || isPicFile(e.path().string())) {
          std::string to = (fs::path(outDir) / e.path().filename()).string();
          if (!fileExists(to)) fs::copy_file(e.path(), to, fs::copy_options::overwrite_existing, ec);
        }
      }
      json mats = json::object();
      for (size_t mi = 0; mi < d.materials.size(); mi++) {
        const PbrMaterial& m = d.materials[mi];
        if (hasPic[mi]) {
          Pic p = shrinkTo(pics[mi], res);
          std::vector<vec3> own = medianCut(p.px, 16);   // (its main colours: hues the reference lacks keep their shades)
          std::vector<vec3> ppal = paletteFor(R.palette, own, C.keepHues);
          for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) p.px[(size_t)y * p.w + x] = quantise(ppal, p.px[(size_t)y * p.w + x], x, y, C.dither, C.paletteStrength, spread);
          std::string pf = stem + "__" + safeName(m.name) + "_restyled.png";
          picSave((fs::path(outDir) / pf).string(), p);
          mats[m.name] = json{{"base", pf}};
          r.pictures++;
        } else {
          vec3 lin = vec3(m.baseColor);
          vec3 s = glm::pow(glm::clamp(lin, vec3(0), vec3(1)), vec3(1 / 2.2f));
          vec3 q = glm::mix(s, nearest(paletteFor(pal, {s}, C.keepHues), s), std::clamp(C.paletteStrength, 0.0f, 1.0f));
          mats[m.name] = json{{"color", {q.r, q.g, q.b}}};
          r.colours++;
        }
      }
      if (!mats.empty()) settings["materials"] = mats;
      settings["material"] = materialFor(r.cls);
      r.out = dst;
      r.trisOut = r.trisIn;
    } else {
      // bake: one colour per triangle, optional decimation, charts of one colour and plane, packed, baked with grain
      std::vector<Tri> T = tris[i];
      std::vector<vec3> tcol(T.size());
      for (size_t k = 0; k < T.size(); k++) {
        vec4 mc = T[k].material >= 0 && T[k].material < (int)d.materials.size() ? d.materials[T[k].material].baseColor : vec4(1);
        vec3 c = vec3(mc) * vec3((T[k].col[0] + T[k].col[1] + T[k].col[2]) / 3.0f);
        tcol[k] = glm::pow(glm::clamp(c, vec3(0), vec3(1)), vec3(1 / 2.2f));
      }
      {   // hues the reference lacks keep their shades
        std::vector<vec3> distinct;
        for (auto& c : tcol)
          if (std::none_of(distinct.begin(), distinct.end(), [&](const vec3& d) { return glm::length(d - c) < 1e-3f; })) distinct.push_back(c);
        pal = paletteFor(pal, distinct, C.keepHues);
      }
      // weld positions
      std::map<std::tuple<i64, i64, i64>, u32> weld;
      std::vector<vec3> wp;
      std::vector<std::array<u32, 3>> wi(T.size());
      for (size_t k = 0; k < T.size(); k++)
        for (int j = 0; j < 3; j++) {
          vec3 p = T[k].p[j];
          auto key = std::make_tuple((i64)std::llround(p.x * 1e4), (i64)std::llround(p.y * 1e4), (i64)std::llround(p.z * 1e4));
          auto it = weld.find(key);
          if (it == weld.end()) it = weld.emplace(key, (u32)wp.size()).first, wp.push_back(p);
          wi[k][j] = it->second;
        }
      if (C.triangleBudget > 0 && (int)T.size() > C.triangleBudget) {   // per colour, each to its share of the budget
        std::map<u32, std::vector<u32>> byCol;
        auto colKey = [](vec3 c) { return glm::packUnorm4x8(vec4(c, 1)); };
        for (size_t k = 0; k < T.size(); k++) byCol[colKey(tcol[k])].insert(byCol[colKey(tcol[k])].end(), wi[k].begin(), wi[k].end());
        std::vector<std::array<u32, 3>> ni;
        std::vector<vec3> nc;
        for (auto& [ck, idx] : byCol) {
          size_t target = std::max<size_t>(3, idx.size() * (size_t)C.triangleBudget / T.size() / 3 * 3);
          std::vector<u32> outI(idx.size());
          size_t n = meshopt_simplify(outI.data(), idx.data(), idx.size(), &wp[0].x, wp.size(), sizeof(vec3), target, 0.05f, meshopt_SimplifyLockBorder, nullptr);
          vec3 c = glm::unpackUnorm4x8(ck);
          for (size_t q = 0; q + 2 < n; q += 3) ni.push_back({outI[q], outI[q + 1], outI[q + 2]}), nc.push_back(c);
        }
        wi = ni, tcol = nc;
      }
      size_t nt = wi.size();
      std::vector<vec3> tn(nt);
      for (size_t k = 0; k < nt; k++) {
        vec3 n = glm::cross(wp[wi[k][1]] - wp[wi[k][0]], wp[wi[k][2]] - wp[wi[k][0]]);
        tn[k] = glm::length(n) > 1e-12f ? glm::normalize(n) : vec3(0, 1, 0);
      }
      // charts: union of neighbours (a shared edge) with the same colour and plane
      std::vector<u32> parent(nt);
      std::iota(parent.begin(), parent.end(), 0u);
      std::function<u32(u32)> find = [&](u32 x) { return parent[x] == x ? x : parent[x] = find(parent[x]); };
      std::map<std::pair<u32, u32>, u32> edges;
      for (u32 k = 0; k < nt; k++)
        for (int j = 0; j < 3; j++) {
          u32 a = wi[k][j], b = wi[k][(j + 1) % 3];
          auto e = std::make_pair(std::min(a, b), std::max(a, b));
          auto it = edges.find(e);
          if (it == edges.end()) edges[e] = k;
          else if (glm::dot(tn[k], tn[it->second]) > 0.999f && glm::length(tcol[k] - tcol[it->second]) < 1e-3f) parent[find(k)] = find(it->second);
        }
      struct Chart {
        std::vector<u32> tris;
        vec3 n, t, b, col;
        vec2 lo{1e30f}, hi{-1e30f};
        ivec2 size{0}, at{0};
      };
      std::map<u32, Chart> charts;
      for (u32 k = 0; k < nt; k++) charts[find(k)].tris.push_back(k);
      std::vector<Chart*> list;
      for (auto& [id, c] : charts) {
        c.n = tn[c.tris[0]], c.col = tcol[c.tris[0]];
        c.t = glm::normalize(glm::cross(c.n, std::abs(c.n.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0)));
        c.b = glm::cross(c.n, c.t);
        for (u32 k : c.tris)
          for (int j = 0; j < 3; j++) {
            vec2 q(glm::dot(wp[wi[k][j]], c.t), glm::dot(wp[wi[k][j]], c.b));
            c.lo = glm::min(c.lo, q), c.hi = glm::max(c.hi, q);
          }
        list.push_back(&c);
      }
      // pack (shelves), the density lowered until it fits in 8x the reference size (one picture per model)
      float dens = density * scale;   // (texels per metre of the placed, scaled model)
      int maxSide = std::max(256, res * 8), W = 0, H = 0;
      for (int tries = 0; tries < 12; tries++) {
        long area = 0;
        int widest = 0;
        for (auto* c : list) {
          c->size = ivec2(glm::ceil((c->hi - c->lo) * dens)) + 2;
          c->size = glm::max(c->size, ivec2(3));
          area += (long)c->size.x * c->size.y, widest = std::max(widest, c->size.x);
        }
        W = 16;
        while (W < widest || (long)W * W < area * 13 / 10) W *= 2;
        std::sort(list.begin(), list.end(), [](Chart* a, Chart* b) { return a->size.y > b->size.y; });
        int x = 0, y = 0, row = 0;
        for (auto* c : list) {
          if (x + c->size.x > W) x = 0, y += row, row = 0;
          c->at = ivec2(x, y);
          x += c->size.x, row = std::max(row, c->size.y);
        }
        H = 16;
        while (H < y + row) H *= 2;
        if (W <= maxSide && H <= maxSide) break;
        dens *= 0.75f;
      }
      // bake: colour x grain, quantised with the ordered dither (texels in chart space line up with the grain's)
      const Pic& gp = R.grain.count(r.cls) ? R.grain[r.cls] : R.grain["all"];
      float amp = std::clamp((R.grainAmp.count(r.cls) ? R.grainAmp[r.cls] : R.grainAmp["all"]) * 3.0f * C.grainStrength, 0.0f, 1.0f);
      Pic out;
      out.w = W, out.h = H;
      out.px.assign((size_t)W * H, vec3(0.5f));
      for (auto* c : list) {
        ivec2 o = ivec2(glm::floor(c->lo * dens));
        for (int y = 0; y < c->size.y; y++)
          for (int x = 0; x < c->size.x; x++) {
            float g = gp.w ? gp.at(o.x + x, o.y + y).x : 0.5f;
            vec3 col = c->col * std::max(1.0f + (g - 0.5f) * 2.0f * amp, 0.0f);
            int px = c->at.x + x, py = c->at.y + y;
            out.px[(size_t)py * W + px] = quantise(pal, col, px, py, C.dither, C.paletteStrength, spread);
          }
      }
      // the mesh: a vertex per chart corner use, uv in the chart's rectangle
      std::vector<vec3> P, N;
      std::vector<vec2> UV;
      std::vector<u32> I;
      for (auto* c : list)
        for (u32 k : c->tris)
          for (int j = 0; j < 3; j++) {
            vec3 p = wp[wi[k][j]];
            vec2 q(glm::dot(p, c->t), glm::dot(p, c->b));
            vec2 t = vec2(c->at) + 1.0f + (q - c->lo) * dens;
            I.push_back((u32)P.size());
            P.push_back(p), N.push_back(c->n), UV.push_back(t / vec2(W, H));
          }
      std::string pf = stem + "_restyled.png";
      picSave((fs::path(outDir) / pf).string(), out);
      std::string dst = (fs::path(outDir) / (stem + ".gltf")).string();
      if (!writeGltf(dst, P, N, UV, I, pf, stem)) r.error = "cannot write " + dst;
      r.out = dst;
      r.pictures = 1;
      r.trisOut = (int)nt;
      if (dens < density * scale * 0.99f) r.why = strf("texel density lowered to %.0f px/m to fit %dx%d", dens, W, H);
    }
    std::string ref = rootRel(r.out);
    json old = assetImportSettings(ref);
    for (auto& [k, v] : settings.items()) old[k] = v;
    assetSaveImportSettings(ref, old);
  }
  json per = json::array();
  int made = 0;
  for (auto& r : results) {
    json j{{"model", fs::relative(r.src, src, ec).string()}};
    if (!r.error.empty()) j["error"] = r.error;
    else {
      made++;
      j["mode"] = r.mode, j["class"] = r.cls, j["out"] = projRel(r.out), j["triangles"] = {r.trisIn, r.trisOut};
      if (r.pictures) j["pictures"] = r.pictures;
      if (r.colours) j["colours"] = r.colours;
      if (!r.why.empty()) j["note"] = r.why;
    }
    per.push_back(j);
  }
  json pal = json::array();
  for (auto& c : R.palette) pal.push_back(strf("#%02x%02x%02x", (int)std::lround(c.r * 255), (int)std::lround(c.g * 255), (int)std::lround(c.b * 255)));
  json grains = json::object();
  for (auto& [k, v] : R.grainAmp) grains[k] = v;
  return json{{"source", src},
              {"reference", ref},
              {"out", projRel(outAbs)},
              {"models", made},
              {"measured", {{"pictures", R.pictures}, {"palette", pal}, {"resolution", R.resolution}, {"texelDensity", R.density},
                            {"densityMeasured", R.densityMeasured}, {"grain", grains}, {"medianModelSize", R.medianSize}, {"notes", R.notes}}},
              {"used", {{"resolution", res}, {"texelDensity", density}, {"scale", scale}, {"config", projRel(cfgFile)}}},
              {"perModel", per}};
}

// ---- previews (main thread, over frames: the models load first) -------------------------------------------------------
struct Preview {
  struct Row {
    std::string original, restyled, reference, out;
    bool done = false;
  };
  std::vector<Row> rows;
  std::string sheet;
  double started = 0;
  bool active = false;
  int made = 0;
};
Preview g_prev;
json g_last;

bool composeRow(const Preview::Row& r, int size) {
  std::string tmp = paths::userFile("cache/restyle_prev");
  std::string f[3] = {tmp + "_a.png", tmp + "_b.png", tmp + "_c.png"};
  std::string src[3] = {r.original, r.restyled, r.reference};
  for (int k = 0; k < 3; k++) {
    if (src[k].empty()) {
      f[k].clear();
      continue;
    }
    if (!thumbnailRender(src[k], f[k], size)) return false;
  }
  Pic row;
  row.w = size * 3, row.h = size;
  row.px.assign((size_t)row.w * row.h, vec3(0.1f));
  for (int k = 0; k < 3; k++) {
    Pic p;
    if (f[k].empty() || !picLoad(f[k], p)) continue;
    for (int y = 0; y < std::min(p.h, size); y++)
      for (int x = 0; x < std::min(p.w, size); x++) row.px[(size_t)y * row.w + k * size + x] = p.px[(size_t)y * p.w + x];
  }
  return picSave(r.out, row);
}
void previewFrame(double) {
  if (!g_prev.active) return;
  bool timeout = nowSeconds() - g_prev.started > 30;
  retroForce(96);   // (the PS1 look on the thumbnails: 96 lines for a 256 px picture)
  bool all = true;
  for (auto& r : g_prev.rows) {
    if (r.done) continue;
    if (composeRow(r, 256)) r.done = true, g_prev.made++;
    else all = false;
  }
  retroForce(-1);
  if (!all && !timeout) return;
  // the sheet: every row under each other
  Pic sheet;
  std::vector<Pic> rows;
  for (auto& r : g_prev.rows) {
    Pic p;
    if (r.done && picLoad(r.out, p)) rows.push_back(p);
  }
  if (!rows.empty()) {
    sheet.w = rows[0].w, sheet.h = 0;
    for (auto& p : rows) sheet.h += p.h;
    sheet.px.assign((size_t)sheet.w * sheet.h, vec3(0));
    int y0 = 0;
    for (auto& p : rows) {
      for (int y = 0; y < p.h; y++)
        for (int x = 0; x < std::min(p.w, sheet.w); x++) sheet.px[(size_t)(y0 + y) * sheet.w + x] = p.px[(size_t)y * p.w + x];
      y0 += p.h;
    }
    picSave(g_prev.sheet, sheet);
  }
  KLOG("import.restyle: %d/%d previews (original | restyled | reference, PS1 look) -> %s", g_prev.made, (int)g_prev.rows.size(), g_prev.sheet.c_str());
  g_prev.active = false;
  g_last["preview"] = json{{"made", g_prev.made}, {"of", (int)g_prev.rows.size()}, {"sheet", rootRel(g_prev.sheet)}};
}

json runRestyle(const std::string& src, const std::string& ref, const std::string& out) {
  std::vector<ModelResult> results;
  Reference R;
  Cfg C;
  std::string outAbs, prefabsName;
  json r = restyle(src, ref, out, results, R, C, outAbs, prefabsName);
  if (r.contains("error")) return g_last = r;
  // the output as a pack: prefabs (with the grain materials), colliders, preset ps1
  json pack = importPackFolder(outAbs, "ps1", prefabsName);
  r["import"] = json{{"prefabs", pack.value("prefabs", json())}, {"colliders", pack.value("colliders", json())}, {"pictures", pack.value("pictures", 0)}};
  // previews
  g_prev = Preview{};
  g_prev.sheet = outAbs + "/preview/sheet.png";
  std::error_code ec;
  std::string prefabRoot = paths::projectFile("prefabs/packs/" + prefabsName);
  for (auto& m : results) {
    if (!m.error.empty() || (int)g_prev.rows.size() >= C.previews) continue;
    Preview::Row row;
    row.original = m.src;
    std::string rel = fs::relative(m.out, outAbs, ec).string();
    row.restyled = (fs::path(prefabRoot) / fs::path(rel).parent_path() / (fs::path(rel).stem().string() + ".prefab.json")).string();
    if (!fileExists(row.restyled)) row.restyled = m.out;
    float best = 1e9f;   // a reference model of about its size
    for (auto& [f, e] : R.texturedModels.empty() ? R.models : R.texturedModels)
      if (std::abs(std::log(std::max(e, 1e-3f) / std::max(m.extent * 1.0f, 1e-3f))) < best) best = std::abs(std::log(std::max(e, 1e-3f) / std::max(m.extent, 1e-3f))), row.reference = f;
    row.out = outAbs + "/preview/" + safeName(fs::path(m.src).stem().string()) + ".png";
    g_prev.rows.push_back(row);
  }
  g_prev.started = nowSeconds();
  g_prev.active = !g_prev.rows.empty();
  r["preview"] = json{{"pending", (int)g_prev.rows.size()}, {"sheet", rootRel(g_prev.sheet)}};
  KLOG("import.restyle %s -> %s: %d models (palette %d colours, %d px, %.0f px/m)", src.c_str(), outAbs.c_str(), r.value("models", 0), (int)R.palette.size(),
       r["used"].value("resolution", 0), r["used"].value("texelDensity", 0.0f));
  return g_last = r;
}

// ---- the Packs panel's section ----------------------------------------------------------------------------------------
struct RestyleUi {
  std::string src, ref, out;
  bool open = false;
};
RestyleUi g_ui;

}  // namespace

void restyleSection() {   // (import_pack.cpp's panel)
  ImGui::SeparatorText("Restyle a pack to match another");
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##rsrc", "the pack to restyle (e.g. a Stylized low-poly kit)", &g_ui.src);
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##rref", "to look like (a PSX pack's folder: its pictures and models)", &g_ui.ref);
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##rout", "into (default assets/packs/<pack>_restyled)", &g_ui.out);
  ImGui::BeginDisabled(g_ui.src.empty() || g_ui.ref.empty() || g_prev.active);
  if (ImGui::Button(g_prev.active ? "Rendering previews..." : "Restyle", ImVec2(180, 0))) {
    json r = runRestyle(g_ui.src, g_ui.ref, g_ui.out);
    editorToast(r.contains("error") ? r.value("error", std::string()) : "Restyled: " + r.value("out", std::string()), r.contains("error") ? 3 : 1);
  }
  ImGui::EndDisabled();
  if (g_last.is_object() && !g_last.empty() && !g_last.contains("error")) {
    ImGui::TextWrapped("%d models -> %s; palette %d colours, %d px, %.0f px/m; tune %s and restyle again", g_last.value("models", 0),
                       g_last.value("out", std::string()).c_str(), (int)g_last["measured"]["palette"].size(), g_last["used"].value("resolution", 0),
                       g_last["used"].value("texelDensity", 0.0f), g_last["used"].value("config", std::string()).c_str());
    if (g_last.contains("preview") && g_last["preview"].contains("sheet")) ImGui::TextWrapped("previews: %s", g_last["preview"].value("sheet", std::string()).c_str());
  } else if (g_last.contains("error"))
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", g_last.value("error", std::string()).c_str());
}

void registerImportRestyle() {
  engine().addUpdateHook(previewFrame);
  registerCommand("import.restyle",
                  "import.restyle <source folder> --match <reference folder> [--out <dest>]: restyled copies of a pack (palette, grain, texture size and "
                  "texel density measured from the reference), prefabs and side-by-side PS1-look previews; originals untouched; tunables in "
                  "<out>/restyle.json",
                  [](auto& a) {
                    std::string src, ref, out;
                    for (size_t i = 1; i < a.size(); i++) {
                      if ((a[i] == "--match" || a[i] == "match") && i + 1 < a.size()) ref = a[++i];
                      else if ((a[i] == "--out" || a[i] == "out") && i + 1 < a.size()) out = a[++i];
                      else if (src.empty()) src = a[i];
                    }
                    if (src.empty() || ref.empty()) return json{{"error", "import.restyle <source folder> --match <reference folder> [--out <dest>]"}};
                    return runRestyle(src, ref, out);
                  });
  registerCommand("import.restyle.status", "import.restyle.status: the last restyle's summary and its previews", [](auto&) {
    json j = g_last;
    if (g_prev.active) j["previewing"] = json{{"made", g_prev.made}, {"of", (int)g_prev.rows.size()}};
    return j;
  });
}

}  // namespace kosmos
