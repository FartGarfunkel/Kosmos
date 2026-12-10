// assets.cpp: texture and model cache (glTF 2.0 through cgltf, images through stb_image). See assets.h.
// Threads: parsing, decoding and vertex building run on worker jobs and only fill private build structs; GL objects
// are made, and Model/Texture fields written, on the main thread (jobs().runOnMain), so the renderer never sees a
// half-loaded asset and never needs a lock.
#include "assets.h"
#include "assets_texcomp.h"

#include <glad/gl.h>

#include <algorithm>
#include <filesystem>   // (polishA)
#include <glm/gtx/matrix_decompose.hpp>

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#include <stb_image.h>

#include <meshoptimizer.h>

namespace fs = std::filesystem;   // (polishA)

namespace kosmos {

static std::atomic<bool> gGlAlive{true};
bool assetsGlAlive() { return gGlAlive.load(); }
// a GL context with its functions loaded: not on a dedicated server (no window, no GPU). Without one, models still
// load everything the CPU uses (nodes, skins, clips, bounds) so animation graphs, events and root motion run there;
// buffers and textures are simply not made.
static bool haveGL() { return gGlAlive.load() && glad_glCreateBuffers != nullptr; }

Texture::~Texture() {
  if (id && haveGL()) glDeleteTextures(1, &id);
}
Model::~Model() {
  if (haveGL()) {
    if (morphBuf) glDeleteBuffers(1, &morphBuf);
    if (vbo) glDeleteBuffers(1, &vbo);
    if (ibo) glDeleteBuffers(1, &ibo);
  }
}
int Model::morphIndex(const std::string& name) const {
  for (size_t i = 0; i < morphNames.size(); i++)
    if (morphNames[i] == name) return (int)i;
  if (!name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    int i = std::stoi(name);
    return i < morphCount ? i : -1;
  }
  return -1;
}
int Model::clipIndex(const std::string& name) const {
  if (clips.empty()) return -1;
  if (name.empty()) return 0;
  for (size_t i = 0; i < clips.size(); i++)
    if (clips[i].name == name) return (int)i;
  // a number picks by index (handy from the console)
  if (!name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    int i = std::stoi(name);
    if (i >= 0 && i < (int)clips.size()) return i;
  }
  return -1;
}

// ---- the cache ------------------------------------------------------------------------------------------------------
struct Assets::Impl {
  mutable std::mutex mu;
  std::unordered_map<std::string, TextureRef> textures;   // key: path + "|s" or "|l"
  std::unordered_map<std::string, ModelRef> models;
  std::unordered_map<Model*, bool> reloading;              // main thread only
  std::unordered_map<Texture*, i64> texMTime;              // main thread only
  double nextPoll = 0;
};
Assets& assets() {
  static Assets a;
  return a;
}
Assets::Impl* Assets::impl_access() {
  if (!impl_) impl_ = new Impl();
  return impl_;
}

std::string Assets::resolve(const std::string& p) const {
  if (p.empty() || p[0] == '/' || (p.size() > 1 && p[1] == ':')) return p;
  if (!paths::project().empty()) {   // (polishC) a project's file: through projectFile, which player mods may overlay
    std::string pre = "projects/" + paths::projectName() + "/";
    if (p.rfind(pre, 0) == 0) return paths::projectFile(p.substr(pre.size()));
    if (p.rfind("mods/", 0) == 0) return paths::projectFile(p);
    // (polishA) a project-relative path ("assets/x.glb") not found under the engine's root: the project's file (a
    // project kept outside the engine folder, a path typed or set by a script)
    std::string r = paths::root() + "/" + p;
    if (!fileExists(r) && fileExists(paths::projectFile(p))) return paths::projectFile(p);
    return r;
  }
  return paths::root() + "/" + p;
}

// ---- textures -------------------------------------------------------------------------------------------------------
struct Image {
  int w = 0, h = 0;
  std::vector<u8> px;   // RGBA8
  std::shared_ptr<CompressedImage> comp;   // or block-compressed levels (assets_texcomp.cpp)
  int wrapS = GL_REPEAT, wrapT = GL_REPEAT;
  std::string error;
};

static std::shared_ptr<Image> decodeImage(const u8* bytes, size_t n, const std::string& what) {
  auto img = std::make_shared<Image>();
  int w, h, c;
  stbi_uc* px = stbi_load_from_memory(bytes, (int)n, &w, &h, &c, 4);
  if (!px) {
    img->error = what + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "cannot decode");
    return img;
  }
  img->w = w, img->h = h;
  img->px.assign(px, px + (size_t)w * h * 4);
  stbi_image_free(px);
  return img;
}

static void uploadTexture(Texture& t, const Image& img, float aniso) {
  if (!gGlAlive) return;
  if (!img.error.empty() || img.w <= 0) {
    KERR("texture %s", img.error.c_str());
    t.state = AssetState::Failed;
    return;
  }
  if (!haveGL()) {   // a server: the size is all anyone asks
    t.size = ivec2(img.w, img.h);
    t.state = AssetState::Ready;
    return;
  }
  GLuint id;
  glCreateTextures(GL_TEXTURE_2D, 1, &id);
  int levels = 1 + (int)std::floor(std::log2((float)std::max(img.w, img.h)));
  size_t bytes = (size_t)img.w * img.h * 4 * 4 / 3;
  if (img.comp) {   // block-compressed, its own levels
    const CompressedImage& c = *img.comp;
    levels = (int)c.levels.size();
    glTextureStorage2D(id, levels, c.format, c.w, c.h);
    bytes = 0;
    for (int l = 0; l < levels; l++) {
      int lw = std::max(1, c.w >> l), lh = std::max(1, c.h >> l);
      glCompressedTextureSubImage2D(id, l, 0, 0, lw, lh, c.format, (GLsizei)c.levels[l].size(), c.levels[l].data());
      bytes += c.levels[l].size();
    }
  } else {
    glTextureStorage2D(id, levels, t.srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, img.w, img.h);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTextureSubImage2D(id, 0, 0, 0, img.w, img.h, GL_RGBA, GL_UNSIGNED_BYTE, img.px.data());
    glGenerateTextureMipmap(id);
  }
  glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(id, GL_TEXTURE_WRAP_S, img.wrapS);
  glTextureParameteri(id, GL_TEXTURE_WRAP_T, img.wrapT);
  glTextureParameterf(id, GL_TEXTURE_MAX_ANISOTROPY, aniso);
  if (t.id) glDeleteTextures(1, &t.id);   // hot reload: same handle, new pixels
  t.id = id;
  t.size = ivec2(img.w, img.h);
  t.bytes = bytes;
  t.state = AssetState::Ready;
}

// decode on a worker, upload on the main thread. Model textures (Texture::kind) are block-compressed: from the cache
// when it has them; else the picture shows as decoded at once and is swapped for its compressed version when that is
// encoded (on the same worker; assets_texcomp.cpp)
static void loadTextureAsync(TextureRef t, std::string file, std::shared_ptr<std::vector<u8>> bytes, int wrapS, int wrapT) {
  jobs().submit([t, file, bytes, wrapS, wrapT] {
    std::string data;
    const u8* src = nullptr;
    size_t n = 0;
    if (bytes) src = bytes->data(), n = bytes->size();
    else if (readFile(file, data)) src = (const u8*)data.data(), n = data.size();
    std::shared_ptr<Image> img;
    if (!src) {
      img = std::make_shared<Image>();
      img->error = file + ": cannot read";
      jobs().runOnMain([t, img] { uploadTexture(*t, *img, assets().anisotropy); });
      return;
    }
    TexKind kind = (TexKind)t->kind;
    bool compress = kind != TexKind::Plain && assets().compressTextures && haveGL();
    u64 key = compress ? texCompressKey(src, n, kind, t->srgb) : 0;
    if (compress) {
      auto c = std::make_shared<CompressedImage>();
      if (texCacheLoad(key, *c)) {
        img = std::make_shared<Image>();
        img->w = c->w, img->h = c->h, img->comp = c;
        img->wrapS = wrapS, img->wrapT = wrapT;
        jobs().runOnMain([t, img] { uploadTexture(*t, *img, assets().anisotropy); });
        return;
      }
    }
    img = decodeImage(src, n, bytes ? t->path : file);
    img->wrapS = wrapS, img->wrapT = wrapT;
    jobs().runOnMain([t, img] { uploadTexture(*t, *img, assets().anisotropy); });
    if (!compress || !img->error.empty()) return;
    auto c = std::make_shared<CompressedImage>();
    double t0 = nowSeconds();
    if (!texCompress(img->px.data(), img->w, img->h, kind, t->srgb, key, *c)) return;
    static const char* kName[] = {"", "BC7", "BC5", "BC4"};
    KLOG("texture %s: %s %dx%d encoded in %.2f s (cached)", t->path.c_str(), kName[(int)kind], img->w, img->h, nowSeconds() - t0);
    auto ci = std::make_shared<Image>();
    ci->w = c->w, ci->h = c->h, ci->comp = c;
    ci->wrapS = wrapS, ci->wrapT = wrapT;
    jobs().runOnMain([t, ci] { uploadTexture(*t, *ci, assets().anisotropy); });
  }, 1);
}

static thread_local bool tl_plainTextures = false;   // (polishA) this model's import says "compress": false
static TextureRef textureWrap(Assets& A, Assets::Impl& I, const std::string& path, bool srgb, int wrapS, int wrapT,
                              TexKind kind = TexKind::Plain) {
  if (tl_plainTextures) kind = TexKind::Plain;
  std::string key = path + (srgb ? "|s" : "|l") + (kind != TexKind::Plain ? "|k" + std::to_string((int)kind) : "");
  std::lock_guard lk(I.mu);
  auto it = I.textures.find(key);
  if (it != I.textures.end()) return it->second;
  auto t = std::make_shared<Texture>();
  t->path = path;
  t->srgb = srgb;
  t->kind = (u8)kind;
  I.textures[key] = t;
  loadTextureAsync(t, A.resolve(path), nullptr, wrapS, wrapT);
  return t;
}
TextureRef Assets::texture(const std::string& path, bool srgb) { return textureWrap(*this, *impl_access(), path, srgb, GL_REPEAT, GL_REPEAT); }
TextureRef Assets::modelTexture(const std::string& path, bool srgb, u8 kind) {   // (polishA)
  return textureWrap(*this, *impl_access(), path, srgb, GL_REPEAT, GL_REPEAT, (TexKind)kind);
}
TextureRef Assets::embeddedTexture(const std::string& name, std::shared_ptr<std::vector<u8>> bytes, bool srgb, u8 kind) {   // (polishA)
  auto t = std::make_shared<Texture>();
  t->path = name;
  t->srgb = srgb;
  t->kind = tl_plainTextures ? (u8)TexKind::Plain : kind;
  loadTextureAsync(t, "", std::move(bytes), GL_REPEAT, GL_REPEAT);
  return t;
}

// ---- model building (worker thread) ---------------------------------------------------------------------------------
struct ModelBuild {
  std::vector<ModelVertex> verts;
  std::vector<u32> indices;
  std::vector<ModelMesh> meshes;
  std::vector<PbrMaterial> materials;
  std::vector<ModelNode> nodes;
  std::vector<int> drawNodes;
  std::vector<Skin> skins;
  std::vector<AnimClip> clips;
  std::vector<std::string> files;
  std::string error;
  std::vector<ModelImage> images;    // procedural models: pictures uploaded with the model
  std::vector<int> materialImage;
  std::vector<vec4> morphDeltas;     // blend shapes (Primitive::morphBase)
  json importSettings;               // <file>.import.json as applied
};

static u32 packSnorm4(vec4 v) {
  auto q = [](float f, float s, u32 mask) { return (u32)((int)std::round(std::clamp(f, -1.0f, 1.0f) * s) & mask); };
  return q(v.x, 511, 1023) | (q(v.y, 511, 1023) << 10) | (q(v.z, 511, 1023) << 20) | (q(v.w, 1, 3) << 30);
}
u32 packModelNormal(vec3 n) { return packSnorm4(vec4(n, 0)); }
u32 packModelTangent(vec4 t) { return packSnorm4(t); }

// procedural model providers by scheme ("life" for "life:creature/12")
static std::mutex gProvMu;
static std::unordered_map<std::string, ModelProvider>& providers() {
  static std::unordered_map<std::string, ModelProvider> p;
  return p;
}
void assetsAddModelProvider(const std::string& scheme, ModelProvider fn) {
  std::lock_guard lk(gProvMu);
  providers()[scheme] = std::move(fn);
}
static ModelProvider providerFor(const std::string& path) {
  size_t c = path.find(':');
  if (c == std::string::npos || c < 2) return nullptr;   // "C:/..." is a drive, not a scheme
  std::lock_guard lk(gProvMu);
  auto it = providers().find(path.substr(0, c));
  return it == providers().end() ? nullptr : it->second;
}
static void fromData(ModelData& d, ModelBuild& b);
static void buildProcedural(const ModelProvider& fn, const std::string& path, ModelBuild& b) {
  ModelData d;
  std::string err;
  if (!fn(path, d, err)) {
    b.error = err.empty() ? "no such procedural model" : err;
    return;
  }
  fromData(d, b);
}
static void fromData(ModelData& d, ModelBuild& b) {
  b.verts = std::move(d.verts);
  b.indices = std::move(d.indices);
  b.meshes = std::move(d.meshes);
  b.materials = std::move(d.materials);
  b.materialImage = std::move(d.materialImage);
  b.images = std::move(d.images);
  b.nodes = std::move(d.nodes);
  b.drawNodes = std::move(d.drawNodes);
  b.skins = std::move(d.skins);
  b.clips = std::move(d.clips);
  b.morphDeltas = std::move(d.morphDeltas);
  for (auto& n : b.nodes) n.children.clear();
  for (size_t i = 0; i < b.nodes.size(); i++)
    if (b.nodes[i].parent >= 0 && b.nodes[i].parent < (int)b.nodes.size()) b.nodes[b.nodes[i].parent].children.push_back((int)i);
}

static std::vector<float> unpack(const cgltf_accessor* a, int comps) {
  std::vector<float> out;
  if (!a) return out;
  size_t n = cgltf_num_components(a->type);
  std::vector<float> raw(a->count * n);
  cgltf_accessor_unpack_floats(a, raw.data(), raw.size());
  if ((int)n == comps) return raw;
  out.assign(a->count * comps, 0.0f);
  for (size_t i = 0; i < a->count; i++)
    for (int c = 0; c < comps && c < (int)n; c++) out[i * comps + c] = raw[i * n + c];
  return out;
}

static int wrapOf(int gltfWrap) {
  switch (gltfWrap) {
    case 33071: return GL_CLAMP_TO_EDGE;
    case 33648: return GL_MIRRORED_REPEAT;
    default: return GL_REPEAT;
  }
}

static bool base64Decode(const char* s, std::vector<u8>& out) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  u32 acc = 0;
  int bits = 0;
  for (; *s && *s != '='; s++) {
    int v = val(*s);
    if (v < 0) return false;
    acc = (acc << 6) | (u32)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back((u8)(acc >> bits));
    }
  }
  return true;
}

// tangents from UVs (per-triangle, accumulated, Gram-Schmidt): the MikkTSpace idea without its exact splitting rules
static void generateTangents(const std::vector<vec3>& P, const std::vector<vec3>& N, const std::vector<vec2>& UV,
                             const std::vector<u32>& idx, std::vector<vec4>& T) {
  size_t n = P.size();
  std::vector<vec3> t1(n, vec3(0)), t2(n, vec3(0));
  for (size_t i = 0; i + 2 < idx.size(); i += 3) {
    u32 a = idx[i], b = idx[i + 1], c = idx[i + 2];
    vec3 e1 = P[b] - P[a], e2 = P[c] - P[a];
    vec2 d1 = UV[b] - UV[a], d2 = UV[c] - UV[a];
    float det = d1.x * d2.y - d2.x * d1.y;
    if (std::abs(det) < 1e-12f) continue;
    float r = 1.0f / det;
    vec3 sdir = (e1 * d2.y - e2 * d1.y) * r, tdir = (e2 * d1.x - e1 * d2.x) * r;
    for (u32 v : {a, b, c}) t1[v] += sdir, t2[v] += tdir;
  }
  T.resize(n);
  for (size_t v = 0; v < n; v++) {
    vec3 nn = N[v];
    vec3 t = t1[v] - nn * glm::dot(nn, t1[v]);
    if (glm::length2(t) < 1e-12f) t = glm::cross(nn, std::abs(nn.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0));
    t = glm::normalize(t);
    T[v] = vec4(t, glm::dot(glm::cross(nn, t), t2[v]) < 0.0f ? -1.0f : 1.0f);
  }
}

static void buildPrimitive(const cgltf_primitive& cp, ModelBuild& b, Primitive& out) {
  const cgltf_accessor *aP = nullptr, *aN = nullptr, *aT = nullptr, *aUV = nullptr, *aJ = nullptr, *aW = nullptr, *aC = nullptr;
  for (size_t i = 0; i < cp.attributes_count; i++) {
    const cgltf_attribute& at = cp.attributes[i];
    if (at.type == cgltf_attribute_type_position) aP = at.data;
    else if (at.type == cgltf_attribute_type_normal) aN = at.data;
    else if (at.type == cgltf_attribute_type_tangent) aT = at.data;
    else if (at.type == cgltf_attribute_type_texcoord && at.index == 0) aUV = at.data;
    else if (at.type == cgltf_attribute_type_joints && at.index == 0) aJ = at.data;
    else if (at.type == cgltf_attribute_type_weights && at.index == 0) aW = at.data;
    else if (at.type == cgltf_attribute_type_color && at.index == 0) aC = at.data;   // (polishA) vertex colours
  }
  if (!aP) return;
  size_t n = aP->count;
  std::vector<vec3> P(n), N(n, vec3(0));
  std::vector<vec2> UV(n, vec2(0));
  std::vector<vec4> T;
  auto fp = unpack(aP, 3);
  memcpy(P.data(), fp.data(), n * sizeof(vec3));
  if (aUV && aUV->count == n) {
    auto f = unpack(aUV, 2);
    memcpy(UV.data(), f.data(), n * sizeof(vec2));
  }
  std::vector<u32> idx;
  if (cp.indices) {
    idx.resize(cp.indices->count);
    cgltf_accessor_unpack_indices(cp.indices, idx.data(), 4, idx.size());
  } else {
    idx.resize(n);
    for (size_t i = 0; i < n; i++) idx[i] = (u32)i;
  }
  idx.resize(idx.size() / 3 * 3);
  for (u32& i : idx) i = std::min<u32>(i, (u32)n - 1);
  if (aN && aN->count == n) {
    auto f = unpack(aN, 3);
    memcpy(N.data(), f.data(), n * sizeof(vec3));
  } else {   // no normals: area-weighted smooth normals
    for (size_t i = 0; i < idx.size(); i += 3) {
      vec3 fn = glm::cross(P[idx[i + 1]] - P[idx[i]], P[idx[i + 2]] - P[idx[i]]);
      for (int k = 0; k < 3; k++) N[idx[i + k]] += fn;
    }
  }
  for (auto& v : N) v = glm::length2(v) > 0 ? glm::normalize(v) : vec3(0, 1, 0);
  if (aT && aT->count == n) {
    auto f = unpack(aT, 4);
    T.resize(n);
    memcpy(T.data(), f.data(), n * sizeof(vec4));
  } else generateTangents(P, N, UV, idx, T);

  out.baseVertex = (i32)b.verts.size();
  out.firstIndex = (u32)b.indices.size();
  out.indexCount = (u32)idx.size();
  out.material = -1;
  out.skinned = aJ && aW && aJ->count == n && aW->count == n;
  std::vector<float> W, C;
  if (out.skinned) W = unpack(aW, 4);
  bool rgb = aC && cgltf_num_components(aC->type) == 3;
  if (aC && aC->count == n) C = unpack(aC, 4);
  out.bmin = vec3(1e30f), out.bmax = vec3(-1e30f);
  for (size_t i = 0; i < n; i++) {
    ModelVertex v{};
    v.pos = P[i];
    v.normal = packSnorm4(vec4(N[i], 0));
    v.tangent = packSnorm4(T[i]);
    v.uv = UV[i];
    if (out.skinned) {
      cgltf_uint j[4] = {0, 0, 0, 0};
      cgltf_accessor_read_uint(aJ, i, j, 4);
      vec4 w(W[i * 4], W[i * 4 + 1], W[i * 4 + 2], W[i * 4 + 3]);
      float s = w.x + w.y + w.z + w.w;
      w = s > 0 ? w / s : vec4(1, 0, 0, 0);
      for (int k = 0; k < 4; k++) {
        v.joints[k] = (u16)j[k];
        v.weights[k] = (u16)std::round(std::clamp(w[k], 0.0f, 1.0f) * 65535.0f);
      }
    }
    if (!C.empty()) v.color = glm::packUnorm4x8(glm::clamp(vec4(C[i * 4], C[i * 4 + 1], C[i * 4 + 2], rgb ? 1.0f : C[i * 4 + 3]), vec4(0), vec4(1)));
    out.bmin = glm::min(out.bmin, P[i]);
    out.bmax = glm::max(out.bmax, P[i]);
    b.verts.push_back(v);
  }
  b.indices.insert(b.indices.end(), idx.begin(), idx.end());
  // (polishA) blend shapes: each target's position, normal and tangent deltas, per vertex (Primitive::morphBase)
  if (cp.targets_count > 0) {
    out.morphBase = (int)b.morphDeltas.size();
    out.morphTargets = (int)cp.targets_count;
    out.morphVerts = (u32)n;
    b.morphDeltas.resize(b.morphDeltas.size() + cp.targets_count * n * 3, vec4(0));
    for (size_t k = 0; k < cp.targets_count; k++) {
      const cgltf_morph_target& mt = cp.targets[k];
      for (size_t a = 0; a < mt.attributes_count; a++) {
        const cgltf_attribute& at = mt.attributes[a];
        int slot = at.type == cgltf_attribute_type_position ? 0 : at.type == cgltf_attribute_type_normal ? 1 : at.type == cgltf_attribute_type_tangent ? 2 : -1;
        if (slot < 0 || !at.data || at.data->count != n) continue;
        auto f = unpack(at.data, 3);
        for (size_t i = 0; i < n; i++) {
          vec3 d(f[i * 3], f[i * 3 + 1], f[i * 3 + 2]);
          b.morphDeltas[out.morphBase + (k * n + i) * 3 + slot] = vec4(d, 0);
          if (slot == 0) out.bmin = glm::min(out.bmin, P[i] + d), out.bmax = glm::max(out.bmax, P[i] + d);
        }
      }
    }
  }
}

static void parseModel(const std::string& key, const std::string& file, ModelBuild& b) {
  cgltf_options opt{};
  cgltf_data* data = nullptr;
  b.files.push_back(file);
  if (cgltf_parse_file(&opt, file.c_str(), &data) != cgltf_result_success) {
    b.error = "cannot parse " + file;
    return;
  }
  std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> guard(data, cgltf_free);
  if (cgltf_load_buffers(&opt, data, file.c_str()) != cgltf_result_success) {
    b.error = "cannot load buffers of " + file;
    return;
  }
  for (size_t i = 0; i < data->buffer_views_count; i++)   // (polishA) EXT_meshopt_compression: decoded into the view's data
    if (cgltf_buffer_view& bv = data->buffer_views[i]; bv.has_meshopt_compression) {
      const cgltf_meshopt_compression& mc = bv.meshopt_compression;
      if (!mc.buffer || !mc.buffer->data) {
        b.error = "meshopt: compressed buffer missing";
        return;
      }
      const u8* src = (const u8*)mc.buffer->data + mc.offset;
      void* dst = malloc(mc.count * mc.stride);
      int rc = -1;
      if (mc.mode == cgltf_meshopt_compression_mode_attributes) rc = meshopt_decodeVertexBuffer(dst, mc.count, mc.stride, src, mc.size);
      else if (mc.mode == cgltf_meshopt_compression_mode_triangles) rc = meshopt_decodeIndexBuffer(dst, mc.count, mc.stride, src, mc.size);
      else if (mc.mode == cgltf_meshopt_compression_mode_indices) rc = meshopt_decodeIndexSequence(dst, mc.count, mc.stride, src, mc.size);
      if (rc == 0) {
        if (mc.filter == cgltf_meshopt_compression_filter_octahedral) meshopt_decodeFilterOct(dst, mc.count, mc.stride);
        else if (mc.filter == cgltf_meshopt_compression_filter_quaternion) meshopt_decodeFilterQuat(dst, mc.count, mc.stride);
        else if (mc.filter == cgltf_meshopt_compression_filter_exponential) meshopt_decodeFilterExp(dst, mc.count, mc.stride);
      }
      if (rc != 0) {
        free(dst);
        b.error = "meshopt: a buffer view does not decode";
        return;
      }
      bv.data = dst;   // (cgltf_free frees it)
    }
  std::string dir = file.substr(0, file.find_last_of('/') + 1);
  for (size_t i = 0; i < data->buffers_count; i++)
    if (data->buffers[i].uri && strncmp(data->buffers[i].uri, "data:", 5) != 0) {
      std::string u = data->buffers[i].uri;
      cgltf_decode_uri(u.data());
      b.files.push_back(dir + u.c_str());
    }

  // images -> textures: external files go through the shared cache, embedded ones decode in their own jobs
  std::unordered_map<std::string, TextureRef> made;
  auto texRef = [&](const cgltf_texture_view& tv, bool srgb, TexKind kind) -> TextureRef {
    if (!tv.texture || !tv.texture->image) return nullptr;
    const cgltf_image* im = tv.texture->image;
    int ws = GL_REPEAT, wt = GL_REPEAT;
    if (tv.texture->sampler) ws = wrapOf(tv.texture->sampler->wrap_s), wt = wrapOf(tv.texture->sampler->wrap_t);
    size_t ii = cgltf_image_index(data, im);
    if (im->uri && strncmp(im->uri, "data:", 5) != 0) {
      std::string u = im->uri;
      cgltf_decode_uri(u.data());
      std::string abs = dir + u.c_str();
      std::string rel = abs.rfind(paths::root() + "/", 0) == 0 ? abs.substr(paths::root().size() + 1) : abs;
      return textureWrap(assets(), *assets().impl_access(), rel, srgb, ws, wt, kind);
    }
    std::string mk = std::to_string(ii) + (srgb ? "s" : "l") + std::to_string((int)kind);
    if (auto it = made.find(mk); it != made.end()) return it->second;
    auto bytes = std::make_shared<std::vector<u8>>();
    if (im->buffer_view && im->buffer_view->buffer->data) {
      const u8* p = (const u8*)im->buffer_view->buffer->data + im->buffer_view->offset;
      bytes->assign(p, p + im->buffer_view->size);
    } else if (im->uri) {
      const char* comma = strchr(im->uri, ',');
      if (!comma || !base64Decode(comma + 1, *bytes)) return nullptr;
    } else return nullptr;
    auto t = std::make_shared<Texture>();
    t->path = key + "#image" + std::to_string(ii);
    t->srgb = srgb;
    t->kind = tl_plainTextures ? (u8)TexKind::Plain : (u8)kind;
    loadTextureAsync(t, "", bytes, ws, wt);
    made[mk] = t;
    return t;
  };

  for (size_t i = 0; i < data->materials_count; i++) {
    const cgltf_material& cm = data->materials[i];
    PbrMaterial m;
    m.name = cm.name ? cm.name : "material " + std::to_string(i);
    if (cm.has_pbr_metallic_roughness) {
      auto& pm = cm.pbr_metallic_roughness;
      m.baseColor = glm::make_vec4(pm.base_color_factor);
      m.metallic = pm.metallic_factor;
      m.roughness = pm.roughness_factor;
      m.baseTex = texRef(pm.base_color_texture, true, TexKind::Color);   // (block-compressed: assets_texcomp.cpp)
      m.mrTex = texRef(pm.metallic_roughness_texture, false, TexKind::Color);
    }
    m.normalTex = texRef(cm.normal_texture, false, TexKind::Normal);
    m.normalScale = cm.normal_texture.texture ? cm.normal_texture.scale : 1.0f;
    m.occlusionTex = texRef(cm.occlusion_texture, false, TexKind::Single);
    m.occlusionStrength = cm.occlusion_texture.texture ? cm.occlusion_texture.scale : 1.0f;
    m.emissiveTex = texRef(cm.emissive_texture, true, TexKind::Color);
    m.emissive = glm::make_vec3(cm.emissive_factor) * (cm.has_emissive_strength ? cm.emissive_strength.emissive_strength : 1.0f);
    m.alpha = cm.alpha_mode == cgltf_alpha_mode_mask ? AlphaMode::Mask : cm.alpha_mode == cgltf_alpha_mode_blend ? AlphaMode::Blend : AlphaMode::Opaque;
    m.alphaCutoff = cm.alpha_cutoff;
    m.doubleSided = cm.double_sided;
    m.unlit = cm.unlit;
    // (polishA) KHR_texture_transform (the base colour texture's, for every map), and what the other material
    // extensions mean for this PBR: transmission -> see-through (alpha blend), clearcoat -> a glossier top
    const cgltf_texture_view* tv = cm.has_pbr_metallic_roughness ? &cm.pbr_metallic_roughness.base_color_texture : nullptr;
    if (tv && tv->has_transform) {
      m.uvOffset = vec2(tv->transform.offset[0], tv->transform.offset[1]);
      m.uvScale = vec2(tv->transform.scale[0], tv->transform.scale[1]);
      m.uvRotation = tv->transform.rotation;
    }
    if (cm.has_transmission && cm.transmission.transmission_factor > 0.01f) {
      m.alpha = AlphaMode::Blend;
      m.baseColor.a *= 1.0f - 0.85f * std::clamp(cm.transmission.transmission_factor, 0.0f, 1.0f);
    }
    if (cm.has_clearcoat && cm.clearcoat.clearcoat_factor > 0)
      m.roughness = glm::mix(m.roughness, cm.clearcoat.clearcoat_roughness_factor, 0.5f * std::clamp(cm.clearcoat.clearcoat_factor, 0.0f, 1.0f));
    b.materials.push_back(std::move(m));
  }

  for (size_t i = 0; i < data->meshes_count; i++) {
    const cgltf_mesh& cm = data->meshes[i];
    ModelMesh mm;
    mm.name = cm.name ? cm.name : "";
    for (size_t p = 0; p < cm.primitives_count; p++) {
      const cgltf_primitive& cp = cm.primitives[p];
      if (cp.has_draco_mesh_compression) {
        b.error = "Draco mesh compression is not supported";
        return;
      }
      if (cp.type != cgltf_primitive_type_triangles) continue;   // points/lines/strips: not drawn
      Primitive pr;
      buildPrimitive(cp, b, pr);
      if (!pr.indexCount) continue;
      pr.material = cp.material ? (int)cgltf_material_index(data, cp.material) : -1;
      mm.morphCount = std::max(mm.morphCount, pr.morphTargets);
      mm.prims.push_back(pr);
    }
    if (mm.morphCount > 0) {   // (blend shapes) the mesh's weights go after the meshes before it
      int off = 0;
      for (auto& o : b.meshes) off += o.morphCount;
      mm.morphOffset = off;
      for (auto& pr : mm.prims) pr.morphOffset = off;
      mm.morphDefault.assign(mm.morphCount, 0.0f);
      for (size_t w = 0; w < cm.weights_count && w < (size_t)mm.morphCount; w++) mm.morphDefault[w] = cm.weights[w];
      for (int k = 0; k < mm.morphCount; k++)
        mm.morphNames.push_back(k < (int)cm.target_names_count && cm.target_names[k] ? cm.target_names[k] : (mm.name.empty() ? "mesh" : mm.name) + " " + std::to_string(k));
    }
    b.meshes.push_back(std::move(mm));
  }

  b.nodes.resize(data->nodes_count);
  for (size_t i = 0; i < data->nodes_count; i++) {
    const cgltf_node& cn = data->nodes[i];
    ModelNode& n = b.nodes[i];
    n.name = cn.name ? cn.name : "";
    n.parent = cn.parent ? (int)cgltf_node_index(data, cn.parent) : -1;
    for (size_t c = 0; c < cn.children_count; c++) n.children.push_back((int)cgltf_node_index(data, cn.children[c]));
    n.mesh = cn.mesh ? (int)cgltf_mesh_index(data, cn.mesh) : -1;
    n.skin = cn.skin ? (int)cgltf_skin_index(data, cn.skin) : -1;
    if (cn.has_matrix) {
      mat4 M = glm::make_mat4(cn.matrix);
      vec3 skew;
      vec4 persp;
      glm::decompose(M, n.s, n.r, n.t, skew, persp);
    } else {
      if (cn.has_translation) n.t = glm::make_vec3(cn.translation);
      if (cn.has_rotation) n.r = glm::normalize(quat(cn.rotation[3], cn.rotation[0], cn.rotation[1], cn.rotation[2]));
      if (cn.has_scale) n.s = glm::make_vec3(cn.scale);
    }
  }
  // the scene's nodes (default scene, else the first, else every root) are the ones drawn
  std::vector<int> roots;
  const cgltf_scene* sc = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
  if (sc) for (size_t i = 0; i < sc->nodes_count; i++) roots.push_back((int)cgltf_node_index(data, sc->nodes[i]));
  else for (size_t i = 0; i < b.nodes.size(); i++) if (b.nodes[i].parent < 0) roots.push_back((int)i);
  std::vector<int> stack = roots;
  while (!stack.empty()) {
    int i = stack.back();
    stack.pop_back();
    if (b.nodes[i].mesh >= 0) b.drawNodes.push_back(i);
    for (int c : b.nodes[i].children) stack.push_back(c);
  }
  std::sort(b.drawNodes.begin(), b.drawNodes.end());

  for (size_t i = 0; i < data->skins_count; i++) {
    const cgltf_skin& cs = data->skins[i];
    Skin s;
    s.name = cs.name ? cs.name : "";
    for (size_t j = 0; j < cs.joints_count; j++) s.joints.push_back((int)cgltf_node_index(data, cs.joints[j]));
    s.inverseBind.assign(s.joints.size(), mat4(1));
    if (cs.inverse_bind_matrices) {
      auto f = unpack(cs.inverse_bind_matrices, 16);
      for (size_t j = 0; j < s.joints.size() && (j + 1) * 16 <= f.size(); j++) s.inverseBind[j] = glm::make_mat4(&f[j * 16]);
    }
    b.skins.push_back(std::move(s));
  }

  for (size_t i = 0; i < data->animations_count; i++) {
    const cgltf_animation& ca = data->animations[i];
    AnimClip clip;
    clip.name = ca.name && *ca.name ? ca.name : "clip " + std::to_string(i);
    for (size_t c = 0; c < ca.channels_count; c++) {
      const cgltf_animation_channel& ch = ca.channels[c];
      if (!ch.target_node || !ch.sampler) continue;
      AnimChannel ac;
      ac.node = (int)cgltf_node_index(data, ch.target_node);
      if (ch.target_path == cgltf_animation_path_type_translation) ac.path = AnimPath::Translation;
      else if (ch.target_path == cgltf_animation_path_type_rotation) ac.path = AnimPath::Rotation;
      else if (ch.target_path == cgltf_animation_path_type_scale) ac.path = AnimPath::Scale;
      else if (ch.target_path == cgltf_animation_path_type_weights) {   // (blend shapes) one channel per target weight
        const cgltf_mesh* tm = ch.target_node->mesh;
        if (!tm) continue;
        const ModelMesh& mm = b.meshes[cgltf_mesh_index(data, tm)];
        int T = mm.morphCount;
        if (T <= 0) continue;
        AnimChannel wc;
        wc.node = (int)cgltf_node_index(data, ch.target_node);
        wc.path = AnimPath::Weights;
        wc.interp = ch.sampler->interpolation == cgltf_interpolation_type_step ? Interp::Step
                    : ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? Interp::Cubic : Interp::Linear;
        wc.times = unpack(ch.sampler->input, 1);
        auto v = unpack(ch.sampler->output, 1);
        size_t per = wc.interp == Interp::Cubic ? 3 : 1, keys = wc.times.size();
        if (keys == 0 || v.size() < keys * per * T) continue;
        for (int k = 0; k < T; k++) {   // glTF lays out [key][(in, value, out)][target]
          AnimChannel c = wc;
          c.sub = mm.morphOffset + k;
          for (size_t i = 0; i < keys; i++)
            for (size_t q = 0; q < per; q++) c.values.push_back(vec4(v[(i * per + q) * T + k], 0, 0, 0));
          clip.duration = std::max(clip.duration, c.times.back());
          clip.channels.push_back(std::move(c));
        }
        continue;
      } else continue;
      ac.interp = ch.sampler->interpolation == cgltf_interpolation_type_step ? Interp::Step
                  : ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? Interp::Cubic : Interp::Linear;
      ac.times = unpack(ch.sampler->input, 1);
      int comps = ac.path == AnimPath::Rotation ? 4 : 3;
      auto v = unpack(ch.sampler->output, comps);
      ac.values.resize(v.size() / comps);
      for (size_t k = 0; k < ac.values.size(); k++)
        ac.values[k] = vec4(v[k * comps], v[k * comps + 1], v[k * comps + 2], comps == 4 ? v[k * comps + 3] : 0.0f);
      size_t need = ac.times.size() * (ac.interp == Interp::Cubic ? 3 : 1);
      if (ac.times.empty() || ac.values.size() < need) continue;
      clip.duration = std::max(clip.duration, ac.times.back());
      clip.channels.push_back(std::move(ac));
    }
    b.clips.push_back(std::move(clip));
  }
}

// main thread: swap a finished build into the model (same handle: every user sees the new version)
static void finishModel(Model& m, ModelBuild& b) {
  if (!gGlAlive) return;
  if (!b.error.empty()) {
    m.error = b.error;
    KERR("model %s: %s", m.path.c_str(), b.error.c_str());
    if (m.state != AssetState::Ready) m.state = AssetState::Failed;   // a failed reload keeps the old version
    return;
  }
  bool gl = haveGL();
  if (gl && m.vbo) glDeleteBuffers(1, &m.vbo);
  if (gl && m.ibo) glDeleteBuffers(1, &m.ibo);
  m.vbo = m.ibo = 0;
  if (gl && !b.verts.empty()) {
    glCreateBuffers(1, &m.vbo);
    glNamedBufferStorage(m.vbo, b.verts.size() * sizeof(ModelVertex), b.verts.data(), 0);
    glCreateBuffers(1, &m.ibo);
    glNamedBufferStorage(m.ibo, b.indices.size() * 4, b.indices.data(), 0);
  }
  m.gpuBytes = b.verts.size() * sizeof(ModelVertex) + b.indices.size() * 4;
  m.vertexCount = (u32)b.verts.size();
  m.triangleCount = (u32)(b.indices.size() / 3);
  m.meshes = std::move(b.meshes);
  m.triangleCount = 0;   // (the full level: the index buffer also holds the simplified ones, assets_lod.cpp)
  for (auto& me : m.meshes)
    for (auto& pr : me.prims) m.triangleCount += pr.indexCount / 3;
  m.materials = std::move(b.materials);
  for (size_t i = 0; i < b.images.size(); i++) {   // procedural pictures: uploaded now, given to their materials
    const ModelImage& mi = b.images[i];
    if (mi.w <= 0 || mi.h <= 0 || mi.rgba.size() < (size_t)mi.w * mi.h * 4) continue;
    auto t = std::make_shared<Texture>();
    t->path = m.path + "#image" + std::to_string(i);
    t->srgb = mi.srgb;
    Image img;
    img.w = mi.w, img.h = mi.h, img.px = mi.rgba;
    img.wrapS = img.wrapT = mi.clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    uploadTexture(*t, img, assets().anisotropy);
    for (size_t k = 0; k < b.materialImage.size() && k < m.materials.size(); k++)
      if (b.materialImage[k] == (int)i) m.materials[k].baseTex = t;
  }
  if (gl && m.morphBuf) glDeleteBuffers(1, &m.morphBuf);
  m.morphBuf = 0;
  if (gl && !b.morphDeltas.empty()) {   // (blend shapes) the deltas, read by pbr.glsl
    glCreateBuffers(1, &m.morphBuf);
    glNamedBufferStorage(m.morphBuf, b.morphDeltas.size() * sizeof(vec4), b.morphDeltas.data(), 0);
    m.gpuBytes += b.morphDeltas.size() * sizeof(vec4);
  }
  m.morphCount = 0, m.morphDefault.clear(), m.morphNames.clear();
  for (auto& mm : m.meshes)
    if (mm.morphCount > 0) {
      m.morphCount = std::max(m.morphCount, mm.morphOffset + mm.morphCount);
      m.morphDefault.resize(m.morphCount, 0.0f), m.morphNames.resize(m.morphCount);
      for (int k = 0; k < mm.morphCount; k++) m.morphDefault[mm.morphOffset + k] = mm.morphDefault[k], m.morphNames[mm.morphOffset + k] = mm.morphNames[k];
    }
  m.nodes = std::move(b.nodes);
  m.drawNodes = std::move(b.drawNodes);
  m.skins = std::move(b.skins);
  m.clips = std::move(b.clips);
  m.files = std::move(b.files);
  m.importSettings = std::move(b.importSettings);
  if (!m.path.empty() && m.path.find(':') == std::string::npos) m.files.push_back(assets().resolve(m.path) + ".import.json");   // (settings edited: reimport)
  m.mtimes.clear();
  for (auto& f : m.files) m.mtimes.push_back(fileMTime(f));
  m.skinOffset.clear();
  m.jointCount = 0;
  for (auto& s : m.skins) {
    m.skinOffset.push_back(m.jointCount);
    m.jointCount += (int)s.joints.size();
  }
  Pose p;
  restPose(m, p);
  std::vector<mat4> globals;
  poseMatrices(m, p, globals, m.restJoints);
  for (size_t i = 0; i < m.nodes.size(); i++) m.nodes[i].global = globals[i];
  // bounds in the rest pose; skinned meshes get room to move
  m.bmin = vec3(1e30f), m.bmax = vec3(-1e30f);
  m.skinned = false;
  for (int ni : m.drawNodes) {
    const ModelNode& n = m.nodes[ni];
    for (auto& pr : m.meshes[n.mesh].prims) {
      bool sk = pr.skinned && n.skin >= 0;
      m.skinned |= sk;
      for (int c = 0; c < 8; c++) {
        vec3 p((c & 1) ? pr.bmax.x : pr.bmin.x, (c & 2) ? pr.bmax.y : pr.bmin.y, (c & 4) ? pr.bmax.z : pr.bmin.z);
        vec3 w = sk ? p : vec3(n.global * vec4(p, 1));
        m.bmin = glm::min(m.bmin, w);
        m.bmax = glm::max(m.bmax, w);
      }
    }
  }
  if (m.bmin.x > m.bmax.x) m.bmin = m.bmax = vec3(0);
  // per joint: the bounds of the vertices it moves most, in its bind-pose frame
  for (auto& s : m.skins) {
    s.boundsMin.assign(s.joints.size(), vec3(1e30f));
    s.boundsMax.assign(s.joints.size(), vec3(-1e30f));
    s.boundsCount.assign(s.joints.size(), 0);
  }
  for (int ni : m.drawNodes) {
    const ModelNode& n = m.nodes[ni];
    if (n.skin < 0 || n.skin >= (int)m.skins.size()) continue;
    Skin& sk = m.skins[n.skin];
    for (auto& pr : m.meshes[n.mesh].prims) {
      if (!pr.skinned) continue;
      for (u32 k = pr.firstIndex; k < pr.firstIndex + pr.indexCount && k < b.indices.size(); k++) {
        size_t vi = (size_t)(pr.baseVertex + (i64)b.indices[k]);
        if (vi >= b.verts.size()) continue;
        const ModelVertex& v = b.verts[vi];
        int best = 0;
        for (int q = 1; q < 4; q++)
          if (v.weights[q] > v.weights[best]) best = q;
        int j = v.joints[best];
        if (j >= (int)sk.joints.size()) continue;
        vec3 lp = vec3(sk.inverseBind[j] * vec4(v.pos, 1));
        sk.boundsMin[j] = glm::min(sk.boundsMin[j], lp);
        sk.boundsMax[j] = glm::max(sk.boundsMax[j], lp);
        sk.boundsCount[j]++;
      }
    }
  }
  if (m.skinned || !m.clips.empty()) {
    vec3 pad = (m.bmax - m.bmin) * 0.25f;
    m.bmin -= pad, m.bmax += pad;
  }
  m.error.clear();
  m.version++;
  m.state = AssetState::Ready;
  KLOG("model %s: %u verts, %u tris, %d materials, %d nodes, %d skins, %d clips", m.path.c_str(), m.vertexCount,
       m.triangleCount, (int)m.materials.size(), (int)m.nodes.size(), (int)m.skins.size(), (int)m.clips.size());
}

// (polishA) FBX and OBJ (import_fbx.cpp), and a model's import settings (<file>.import.json, assets.h)
bool importUfbx(const std::string& file, ModelData& out, std::vector<std::string>& files, std::string& err);
static bool ufbxFile(const std::string& f) {
  std::string l = f;
  for (auto& c : l) c = (char)std::tolower((unsigned char)c);
  return l.ends_with(".fbx") || l.ends_with(".obj");
}
// normals (smooth: from the triangles) and tangents again, per primitive (its vertices are its own range)
static void regenerate(ModelBuild& b, bool normals, bool tangents) {
  for (auto& mm : b.meshes)
    for (auto& pr : mm.prims) {
      u32 lo = ~0u, hi = 0;
      for (u32 k = 0; k < pr.indexCount; k++) lo = std::min(lo, b.indices[pr.firstIndex + k]), hi = std::max(hi, b.indices[pr.firstIndex + k]);
      if (lo > hi) continue;
      size_t n = hi + 1;
      std::vector<vec3> P(n), N(n, vec3(0));
      std::vector<vec2> UV(n);
      std::vector<vec4> T;
      std::vector<u32> idx(b.indices.begin() + pr.firstIndex, b.indices.begin() + pr.firstIndex + pr.indexCount);
      for (size_t i = 0; i < n; i++) {
        const ModelVertex& v = b.verts[pr.baseVertex + i];
        P[i] = v.pos, UV[i] = v.uv;
        auto sx = [&](int sh) { int x = (int)((v.normal >> sh) & 1023u); return std::max(-1.0f, (float)(x >= 512 ? x - 1024 : x) / 511.0f); };
        N[i] = vec3(sx(0), sx(10), sx(20));   // (packSnorm4's 10:10:10:2 layout)
      }
      if (normals) {
        std::fill(N.begin(), N.end(), vec3(0));
        for (size_t i = 0; i + 2 < idx.size(); i += 3) {
          vec3 fn = glm::cross(P[idx[i + 1]] - P[idx[i]], P[idx[i + 2]] - P[idx[i]]);
          for (int k = 0; k < 3; k++) N[idx[i + k]] += fn;
        }
        for (auto& v : N) v = glm::length2(v) > 0 ? glm::normalize(v) : vec3(0, 1, 0);
      }
      if (tangents || normals) generateTangents(P, N, UV, idx, T);
      for (size_t i = 0; i < n; i++) {
        ModelVertex& v = b.verts[pr.baseVertex + i];
        if (normals) v.normal = packSnorm4(vec4(N[i], 0));
        if (!T.empty()) v.tangent = packSnorm4(T[i]);
      }
    }
}
static void applyImportSettings(const std::string& path, ModelBuild& b, bool fromUfbx) {
  json j = assetImportSettings(path);
  b.importSettings = j;
  std::string up = j.value("up", std::string("auto"));
  if (up == "Z" || up == "X") {   // the file's up axis to +Y: a turn of every root node
    quat q = up == "Z" ? glm::angleAxis(glm::radians(-90.0f), vec3(1, 0, 0)) : glm::angleAxis(glm::radians(90.0f), vec3(0, 0, 1));
    for (auto& n : b.nodes)
      if (n.parent < 0) n.t = q * n.t, n.r = glm::normalize(q * n.r);
    for (auto& c : b.clips)   // (animated roots turn the same way)
      for (auto& ch : c.channels)
        if (ch.node >= 0 && ch.node < (int)b.nodes.size() && b.nodes[ch.node].parent < 0)
          for (auto& v : ch.values) {
            if (ch.path == AnimPath::Translation) v = vec4(q * vec3(v), 0);
            else if (ch.path == AnimPath::Rotation) {
              quat r = glm::normalize(q * quat(v.w, v.x, v.y, v.z));
              v = vec4(r.x, r.y, r.z, r.w);
            }
          }
  }
  bool smooth = j.value("normals", std::string("file")) == "smooth";
  bool tangents = fromUfbx || j.value("tangents", std::string("file")) == "generate";
  if (smooth || tangents) regenerate(b, smooth, tangents);
  // (polishA) pixel art: "preset": "ps1" or "filter": "nearest" for every material; "materials": {name: {...}} for one:
  // "filter", and pictures for it ("base", "normal", "emissive": paths beside the model, set by import.pack's matching)
  bool nearestAll = j.value("filter", std::string()) == "nearest" || j.value("preset", std::string()) == "ps1";
  std::string dir = fs::path(assets().resolve(path)).parent_path().string();
  auto rel = [&](const std::string& f) {
    std::string a = f.empty() || f[0] == '/' ? f : dir + "/" + f;
    return a.rfind(paths::root() + "/", 0) == 0 ? a.substr(paths::root().size() + 1) : a;
  };
  for (auto& m : b.materials) {
    m.nearest = nearestAll;
    if (!j.contains("materials") || !j["materials"].is_object() || !j["materials"].contains(m.name)) continue;
    const json& mj = j["materials"][m.name];
    if (!mj.is_object()) continue;
    if (mj.contains("filter")) m.nearest = mj.value("filter", std::string()) == "nearest";
    if (mj.contains("color") && mj["color"].is_array() && mj["color"].size() >= 3)   // (import.restyle: a palette colour, sRGB)
      for (int c = 0; c < 3; c++) {
        float v = mj["color"][c].get<float>();
        m.baseColor[c] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
      }
    if (mj.contains("base") && mj["base"].is_string()) {
      m.baseTex = assets().modelTexture(rel(mj["base"]), true, (u8)TexKind::Color);
      if (glm::length2(vec3(m.baseColor)) < 1e-6f) m.baseColor = vec4(vec3(1), m.baseColor.a);
      for (size_t k = 0; k < b.materialImage.size(); k++)   // (a matched file replaces an embedded picture)
        if (&b.materials[k] == &m) b.materialImage[k] = -1;
    }
    if (mj.contains("normal") && mj["normal"].is_string()) m.normalTex = assets().modelTexture(rel(mj["normal"]), false, (u8)TexKind::Normal);
    if (mj.contains("emissive") && mj["emissive"].is_string()) {
      m.emissiveTex = assets().modelTexture(rel(mj["emissive"]), true, (u8)TexKind::Color);
      if (glm::length2(m.emissive) < 1e-6f) m.emissive = vec3(1);
    }
  }
  if (j.contains("animations") && j["animations"].is_array() && !j["animations"].empty()) {   // only the clips asked for
    std::vector<std::string> keep;
    for (auto& a : j["animations"])
      if (a.is_string()) keep.push_back(a.get<std::string>());
    std::erase_if(b.clips, [&](const AnimClip& c) { return std::find(keep.begin(), keep.end(), c.name) == keep.end(); });
  }
}
// any model: a provider's, an FBX/OBJ through ufbx, else glTF; then its import settings
static void buildModel(const std::string& key, const std::string& file, ModelBuild& b) {
  {   // (polishA) pixel art keeps its exact colours: no block compression
    json s = assetImportSettings(key);
    tl_plainTextures = s.value("compress", true) == false || s.value("preset", std::string()) == "ps1";
  }
  struct Reset { ~Reset() { tl_plainTextures = false; } } reset;
  if (ModelProvider prov = providerFor(key)) {
    buildProcedural(prov, key, b);
    return;
  }
  if (ufbxFile(file)) {
    ModelData d;
    std::string err;
    if (!importUfbx(file, d, b.files, err)) {
      b.error = err;
      return;
    }
    std::vector<std::string> files = std::move(b.files);
    fromData(d, b);
    b.files = std::move(files);
  } else parseModel(key, file, b);
  if (b.error.empty()) applyImportSettings(key, b, ufbxFile(file));
}

bool assetsBuildModelData(const std::string& path, ModelData& out, std::string& err) {
  ModelBuild b;
  buildModel(path, assets().resolve(path), b);
  if (!b.error.empty()) return err = b.error, false;
  out.verts = std::move(b.verts);
  out.indices = std::move(b.indices);
  out.meshes = std::move(b.meshes);
  out.materials = std::move(b.materials);
  out.materialImage = std::move(b.materialImage);
  out.images = std::move(b.images);
  out.nodes = std::move(b.nodes);
  out.drawNodes = std::move(b.drawNodes);
  out.skins = std::move(b.skins);
  out.clips = std::move(b.clips);
  out.morphDeltas = std::move(b.morphDeltas);
  return true;
}

static void loadModelAsync(ModelRef m, std::string file) {
  jobs().submit([m, file] {
    double t0 = nowSeconds();
    auto b = std::make_shared<ModelBuild>();
    buildModel(m->path, file, *b);
    if (b->error.empty()) modelBuildLods(m->path, b->files, b->verts, b->indices, b->meshes);   // (polishB) LODs: assets_lod.cpp
    double ms = (nowSeconds() - t0) * 1000;
    jobs().runOnMain([m, b, ms] {
      finishModel(*m, *b);
      assets().impl_access()->reloading.erase(m.get());
      if (m->ready()) KLOG("model %s parsed in %.1f ms", m->path.c_str(), ms);
    });
  }, 1);
}

ModelRef Assets::model(const std::string& path) {
  Impl& I = *impl_access();
  std::lock_guard lk(I.mu);
  auto it = I.models.find(path);
  if (it != I.models.end()) return it->second;
  auto m = std::make_shared<Model>();
  m->path = path;
  I.models[path] = m;
  loadModelAsync(m, resolve(path));
  return m;
}

void Assets::reload(const std::string& path) {
  Impl& I = *impl_access();
  std::vector<ModelRef> ms;
  std::vector<TextureRef> ts;
  {
    std::lock_guard lk(I.mu);
    for (auto& [k, m] : I.models) if (path.empty() || k == path) ms.push_back(m);
    for (auto& [k, t] : I.textures) if (path.empty() || t->path == path) ts.push_back(t);
  }
  for (auto& m : ms)
    if (!I.reloading[m.get()]) {
      I.reloading[m.get()] = true;
      loadModelAsync(m, resolve(m->path));
    }
  for (auto& t : ts) {
    I.texMTime[t.get()] = fileMTime(resolve(t->path));
    loadTextureAsync(t, resolve(t->path), nullptr, GL_REPEAT, GL_REPEAT);
  }
}

void Assets::update() {
  Impl& I = *impl_access();
  double now = nowSeconds();
  if (now < I.nextPoll) return;
  I.nextPoll = now + 0.5;
  std::vector<ModelRef> ms;
  std::vector<TextureRef> ts;
  {
    std::lock_guard lk(I.mu);
    for (auto& [k, m] : I.models) ms.push_back(m);
    for (auto& [k, t] : I.textures) ts.push_back(t);
  }
  for (auto& m : ms) {
    if (m->state == AssetState::Loading || I.reloading[m.get()]) continue;
    if (!m->files.empty() && m->state == AssetState::Ready && !fileExists(m->files[0])) continue;   // (polishA) renamed or deleted: keep what is loaded
    bool changed = false;
    for (size_t i = 0; i < m->files.size() && i < m->mtimes.size(); i++) changed |= fileMTime(m->files[i]) != m->mtimes[i];
    if (m->state == AssetState::Failed && m->files.size() == 1 && m->mtimes.empty()) changed = fileMTime(m->files[0]) != 0;
    if (changed) {
      KLOG("model %s changed on disk: reloading", m->path.c_str());
      for (size_t i = 0; i < m->files.size() && i < m->mtimes.size(); i++) m->mtimes[i] = fileMTime(m->files[i]);
      I.reloading[m.get()] = true;
      loadModelAsync(m, resolve(m->path));
    }
  }
  for (auto& t : ts) {
    if (t->path.find('#') != std::string::npos || t->state == AssetState::Loading) continue;   // embedded: the model reloads it
    i64 mt = fileMTime(resolve(t->path));
    auto it = I.texMTime.find(t.get());
    if (it == I.texMTime.end()) { I.texMTime[t.get()] = mt; continue; }
    if (mt != it->second && mt != 0) {
      it->second = mt;
      KLOG("texture %s changed on disk: reloading", t->path.c_str());
      loadTextureAsync(t, resolve(t->path), nullptr, GL_REPEAT, GL_REPEAT);
    }
  }
}

void Assets::shutdown() {
  Impl& I = *impl_access();
  std::lock_guard lk(I.mu);
  for (auto& [k, t] : I.textures)
    if (t->id) { glDeleteTextures(1, &t->id); t->id = 0; }
  for (auto& [k, m] : I.models) {
    for (auto& mat : m->materials)
      for (TextureRef* tr : {&mat.baseTex, &mat.mrTex, &mat.normalTex, &mat.occlusionTex, &mat.emissiveTex})
        if (*tr && (*tr)->id) { glDeleteTextures(1, &(*tr)->id); (*tr)->id = 0; }
    if (m->vbo) glDeleteBuffers(1, &m->vbo);
    if (m->ibo) glDeleteBuffers(1, &m->ibo);
    if (m->morphBuf) glDeleteBuffers(1, &m->morphBuf);
    m->vbo = m->ibo = m->morphBuf = 0;
  }
  gGlAlive = false;
  I.textures.clear();
  I.models.clear();
  I.texMTime.clear();
  I.reloading.clear();
}

AssetStats Assets::stats() const {
  AssetStats s;
  if (!impl_) return s;
  std::lock_guard lk(impl_->mu);
  for (auto& [k, t] : impl_->textures) {
    s.textures++;
    s.gpuBytes += t->bytes;
    s.loading += t->state == AssetState::Loading;
    s.failed += t->state == AssetState::Failed;
  }
  for (auto& [k, m] : impl_->models) {
    s.models++;
    s.gpuBytes += m->gpuBytes;
    s.loading += m->state == AssetState::Loading;
    s.failed += m->state == AssetState::Failed;
    for (auto& mat : m->materials)   // embedded images are not in the texture map
      for (const TextureRef* tr : {&mat.baseTex, &mat.mrTex, &mat.normalTex, &mat.occlusionTex, &mat.emissiveTex})
        if (*tr && (*tr)->path.find('#') != std::string::npos) s.gpuBytes += (*tr)->bytes;
  }
  return s;
}
std::vector<ModelRef> Assets::models() const {
  std::vector<ModelRef> v;
  if (!impl_) return v;
  std::lock_guard lk(impl_->mu);
  for (auto& [k, m] : impl_->models) v.push_back(m);
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a->path < b->path; });
  return v;
}

// ---- animation ------------------------------------------------------------------------------------------------------
void restPose(const Model& m, Pose& p) {
  size_t n = m.nodes.size();
  p.t.resize(n), p.r.resize(n), p.s.resize(n);
  for (size_t i = 0; i < n; i++) p.t[i] = m.nodes[i].t, p.r[i] = m.nodes[i].r, p.s[i] = m.nodes[i].s;
  p.w = m.morphDefault;
}

static vec4 sampleChannel(const AnimChannel& c, float time) {
  const auto& T = c.times;
  bool cubic = c.interp == Interp::Cubic;
  auto val = [&](size_t k) { return cubic ? c.values[k * 3 + 1] : c.values[k]; };
  if (time <= T.front()) return val(0);
  if (time >= T.back()) return val(T.size() - 1);
  size_t k = (size_t)(std::upper_bound(T.begin(), T.end(), time) - T.begin()) - 1;
  float dt = T[k + 1] - T[k];
  float u = dt > 0 ? (time - T[k]) / dt : 0.0f;
  if (c.interp == Interp::Step) return val(k);
  if (cubic) {   // Hermite spline with the glTF tangent layout (in, value, out), tangents scaled by the key spacing
    float u2 = u * u, u3 = u2 * u;
    vec4 p0 = c.values[k * 3 + 1], m0 = c.values[k * 3 + 2] * dt;
    vec4 p1 = c.values[(k + 1) * 3 + 1], m1 = c.values[(k + 1) * 3] * dt;
    vec4 r = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
    if (c.path == AnimPath::Rotation) r = glm::normalize(r);
    return r;
  }
  vec4 a = val(k), b = val(k + 1);
  if (c.path == AnimPath::Rotation) {
    quat qa(a.w, a.x, a.y, a.z), qb(b.w, b.x, b.y, b.z);
    quat q = glm::slerp(qa, qb, u);   // glm::slerp takes the short way round
    return vec4(q.x, q.y, q.z, q.w);
  }
  return glm::mix(a, b, u);
}

void sampleClip(const AnimClip& c, float time, Pose& p) {
  for (auto& ch : c.channels) {
    if (ch.node < 0 || ch.node >= (int)p.t.size()) continue;
    vec4 v = sampleChannel(ch, time);
    if (ch.path == AnimPath::Weights) {
      if (ch.sub >= 0 && ch.sub < (int)p.w.size()) p.w[ch.sub] = v.x;
    } else if (ch.path == AnimPath::Translation) p.t[ch.node] = vec3(v);
    else if (ch.path == AnimPath::Scale) p.s[ch.node] = vec3(v);
    else p.r[ch.node] = glm::normalize(quat(v.w, v.x, v.y, v.z));
  }
}

void blendPose(Pose& a, const Pose& b, float w) {
  size_t n = std::min(a.t.size(), b.t.size());
  for (size_t i = 0; i < n; i++) {
    a.t[i] = glm::mix(a.t[i], b.t[i], w);
    a.s[i] = glm::mix(a.s[i], b.s[i], w);
    a.r[i] = glm::slerp(a.r[i], b.r[i], w);
  }
  for (size_t i = 0; i < a.w.size() && i < b.w.size(); i++) a.w[i] += (b.w[i] - a.w[i]) * w;
}

void poseMatrices(const Model& m, const Pose& p, std::vector<mat4>& nodes, std::vector<mat4>& joints) {
  size_t n = m.nodes.size();
  nodes.assign(n, mat4(1));
  std::vector<u8> done(n, 0);
  // parents first: walk up until a finished ancestor (node order in a file is not guaranteed to be parent-first)
  std::vector<int> chain;
  for (size_t i = 0; i < n; i++) {
    if (done[i]) continue;
    chain.clear();
    for (int c = (int)i; c >= 0 && !done[c]; c = m.nodes[c].parent) chain.push_back(c);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      int c = *it;
      mat4 local = glm::translate(mat4(1), p.t[c]) * glm::mat4_cast(p.r[c]) * glm::scale(mat4(1), p.s[c]);
      int par = m.nodes[c].parent;
      nodes[c] = par >= 0 ? nodes[par] * local : local;
      done[c] = 1;
    }
  }
  joints.resize(m.jointCount);
  for (size_t s = 0; s < m.skins.size(); s++) {
    const Skin& sk = m.skins[s];
    int off = s < m.skinOffset.size() ? m.skinOffset[s] : 0;
    for (size_t j = 0; j < sk.joints.size(); j++) joints[off + j] = nodes[sk.joints[j]] * sk.inverseBind[j];
  }
}

}  // namespace kosmos
