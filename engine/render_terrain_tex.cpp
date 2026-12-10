// render_terrain_tex.cpp: the terrain's material textures and settings.
//  - Two texture arrays (8 layers: grass, soil, rock, sand, snow, ore, generic, deep rock), painted on the GPU by
//    shaders/terrain_texgen.glsl at start-up (a few milliseconds) and again when that file is saved or the size
//    changes. A layer can come from files instead: data/textures/terrain/<layer>_albedo.png (rgb + height in alpha)
//    and <layer>_normal.png (rg normal, b roughness, a cavity), at the array's size (the project's data/ first).
//  - A 64^3 random lattice (R8) the shaders turn into smooth value noise with one fetch (terrain_material.glsl).
//  - terrain.gfx (settings, saved in settings.json "terrainGfx") and terrain.stats commands.
#include <stb_image.h>

#include "streaming.h"
#include "render_impl.h"
#include "render_terrain.h"

namespace kosmos {

namespace {
constexpr int LAYERS = 8;
const char* kLayerNames[LAYERS] = {"grass", "soil", "rock", "sand", "snow", "ore", "generic", "deeprock"};
const float kLayerSize[LAYERS] = {2.0f, 2.5f, 6.0f, 3.0f, 5.0f, 2.0f, 2.0f, 6.0f};   // metres per repeat

struct Tex {
  GLuint albedo = 0, normal = 0, noise = 0;
  int res = 0;
  GLuint genProg = 0;   // the program that painted them (hot reload paints again)
  int fileMask = 0;
  double genMs = 0;
};
Tex& tex() {
  static Tex t;
  return t;
}

json gfxToJson() {
  const TerrainGfx& g = terrainGfx();
  return json{{"multiDraw", g.multiDraw}, {"horizonCull", g.horizonCull}, {"sortNearFirst", g.sortNearFirst}, {"lodFade", g.lodFade},
              {"material", g.material},   {"texScale", g.texScale},       {"macroVariation", g.macroVariation}, {"detile", g.detile},
              {"texRes", g.texRes},       {"shadowCache", g.shadowCache}, {"shadowFilter", g.shadowFilter},     {"uploadBudgetMs", g.uploadBudgetMs}};
}
void gfxFromJson(const json& j) {
  if (!j.is_object()) return;
  TerrainGfx& g = terrainGfx();
  g.multiDraw = j.value("multiDraw", g.multiDraw);
  g.horizonCull = j.value("horizonCull", g.horizonCull);
  g.sortNearFirst = j.value("sortNearFirst", g.sortNearFirst);
  g.lodFade = std::clamp(j.value("lodFade", g.lodFade), 0.0f, 3.0f);
  g.material = std::clamp(j.value("material", g.material), 0, 1);
  g.texScale = std::clamp(j.value("texScale", g.texScale), 0.1f, 10.0f);
  g.macroVariation = std::clamp(j.value("macroVariation", g.macroVariation), 0.0f, 1.0f);
  g.detile = std::clamp(j.value("detile", g.detile), 0.0f, 1.0f);
  g.texRes = std::clamp(j.value("texRes", g.texRes), 64, 2048);
  g.shadowCache = j.value("shadowCache", g.shadowCache);
  g.shadowFilter = std::clamp(j.value("shadowFilter", g.shadowFilter), 0, 1);
  g.uploadBudgetMs = std::clamp(j.value("uploadBudgetMs", g.uploadBudgetMs), 0.25f, 50.0f);
  streaming::budgets().terrainUploadMs = g.uploadBudgetMs;   // (one budget: the streaming manager's)
}

void makeNoise() {
  Tex& T = tex();
  std::vector<u8> v(64 * 64 * 64);
  u64 s = 0x9E3779B97F4A7C15ull;
  for (auto& b : v) {   // splitmix64
    s += 0x9E3779B97F4A7C15ull;
    u64 z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    b = u8((z ^ (z >> 31)) & 255);
  }
  glCreateTextures(GL_TEXTURE_3D, 1, &T.noise);
  glTextureStorage3D(T.noise, 7, GL_R8, 64, 64, 64);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTextureSubImage3D(T.noise, 0, 0, 0, 0, 64, 64, 64, GL_RED, GL_UNSIGNED_BYTE, v.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glGenerateTextureMipmap(T.noise);
  glTextureParameteri(T.noise, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTextureParameteri(T.noise, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(T.noise, w, GL_REPEAT);
}

// a layer from PNG files (both must exist and match the array size)
bool loadLayer(int layer, int res) {
  Tex& T = tex();
  auto find = [](const std::string& rel) {
    std::string p = paths::project().empty() ? std::string() : paths::projectFile("data/" + rel);
    if (!p.empty() && fileMTime(p) > 0) return p;
    p = paths::data(rel);
    return fileMTime(p) > 0 ? p : std::string();
  };
  std::string a = find(strf("textures/terrain/%s_albedo.png", kLayerNames[layer]));
  std::string n = find(strf("textures/terrain/%s_normal.png", kLayerNames[layer]));
  if (a.empty() || n.empty()) return false;
  int w, h, c, w2, h2, c2;
  stbi_uc* pa = stbi_load(a.c_str(), &w, &h, &c, 4);
  stbi_uc* pn = stbi_load(n.c_str(), &w2, &h2, &c2, 4);
  bool ok = pa && pn && w == res && h == res && w2 == res && h2 == res;
  if (ok) {
    glTextureSubImage3D(T.albedo, 0, 0, 0, layer, res, res, 1, GL_RGBA, GL_UNSIGNED_BYTE, pa);
    glTextureSubImage3D(T.normal, 0, 0, 0, layer, res, res, 1, GL_RGBA, GL_UNSIGNED_BYTE, pn);
    KLOG("terrain textures: layer %s from %s", kLayerNames[layer], a.c_str());
  } else if (pa || pn)
    KWARN("terrain textures: %s needs %s_albedo.png and _normal.png at %dx%d", kLayerNames[layer], kLayerNames[layer], res, res);
  if (pa) stbi_image_free(pa);
  if (pn) stbi_image_free(pn);
  return ok;
}

void generate(Renderer::Impl& I) {
  Tex& T = tex();
  int res = terrainGfx().texRes;
  Shader& G = I.terrainTexgen;
  if (!G.prog) return;
  double t0 = nowSeconds();
  if (res != T.res) {
    GLuint old[2] = {T.albedo, T.normal};
    glDeleteTextures(2, old);
    int levels = 1;
    while ((res >> levels) > 0) levels++;
    for (GLuint* t : {&T.albedo, &T.normal}) {
      glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, t);
      glTextureStorage3D(*t, levels, GL_RGBA8, res, res, LAYERS);
      glTextureParameteri(*t, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTextureParameteri(*t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTextureParameteri(*t, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTextureParameteri(*t, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTextureParameterf(*t, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);
    }
    T.res = res;
  }
  T.fileMask = 0;
  for (int l = 0; l < LAYERS; l++)
    if (loadLayer(l, res)) T.fileMask |= 1 << l;
  glUseProgram(G.prog);
  G.set("uRes", res);
  G.set("uSkip", T.fileMask);
  glBindImageTexture(0, T.albedo, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
  glBindImageTexture(1, T.normal, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
  glDispatchCompute((res + 7) / 8, (res + 7) / 8, LAYERS);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glGenerateTextureMipmap(T.albedo);
  glGenerateTextureMipmap(T.normal);
  T.genProg = G.prog;
  T.genMs = (nowSeconds() - t0) * 1000;
  KLOG("terrain textures: %d layers at %d px (%d from files), %.1f ms to submit", LAYERS, res, __builtin_popcount(T.fileMask), T.genMs);
}

json fail(const std::string& m) { return json{{"error", m}}; }
}  // namespace

void terrainTexInit(Renderer::Impl& I) {
  gfxFromJson(settings().value("terrainGfx", json()));
  makeNoise();
  generate(I);
  registerCommand("terrain.gfx",
                  "terrain.gfx [key value ...]: terrain rendering settings (multiDraw, horizonCull, sortNearFirst, lodFade s, "
                  "material 0 procedural|1 textured, texScale, macroVariation, detile, texRes, shadowCache, shadowFilter 0 PCF|1 Vogel, "
                  "uploadBudgetMs); saved",
                  [](auto& a) {
                    if (a.size() > 1) {
                      if ((a.size() - 1) % 2) return fail("pairs of key value");
                      json j = gfxToJson();
                      for (size_t i = 1; i + 1 < a.size(); i += 2) {
                        if (!j.contains(a[i])) return fail("unknown setting " + a[i]);
                        const std::string& v = a[i + 1];
                        if (j[a[i]].is_boolean()) j[a[i]] = v == "1" || v == "true" || v == "on";
                        else if (j[a[i]].is_number_integer()) j[a[i]] = std::stoi(v);
                        else j[a[i]] = std::stof(v);
                      }
                      gfxFromJson(j);
                      settings()["terrainGfx"] = gfxToJson();
                      saveSettings();
                    }
                    return gfxToJson();
                  });
  registerCommand("terrain.stats", "terrain rendering numbers for the last view (chunks, culling, draws, arena, CPU/GPU ms)",
                  [](auto&) { return terrainRenderStats(); });
}

void terrainTexShutdown(Renderer::Impl&) {
  Tex& T = tex();
  GLuint t[3] = {T.albedo, T.normal, T.noise};
  glDeleteTextures(3, t);
  T = Tex{};
}

void terrainBindMaterials(Renderer::Impl& I, Shader& s) {
  Tex& T = tex();
  const TerrainGfx& g = terrainGfx();
  if (I.terrainTexgen.prog && (I.terrainTexgen.prog != T.genProg || g.texRes != T.res)) generate(I), glUseProgram(s.prog);
  glBindTextureUnit(20, T.albedo);
  glBindTextureUnit(21, T.normal);
  glBindTextureUnit(22, T.noise);
  s.set("uTerrainMat", T.albedo ? g.material : 0);
  s.set("uTerrainTex", vec4(g.texScale, g.macroVariation, g.detile, 1.0f));
  glProgramUniform1fv(s.prog, s.loc("uLayerSize"), LAYERS, kLayerSize);
}

}  // namespace kosmos
