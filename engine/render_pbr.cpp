// render_pbr.cpp: glTF models (instanced PBR forward+), point/spot lights culled into clusters on the GPU, and the
// sun's cascaded shadow maps. See render.h for the frame order; shaders: pbr.glsl, lighting.glsl, cluster.glsl,
// shadow.glsl.
//
// Instancing: every (model, mesh node) pair is one batch; its instances (one per MeshRenderer that survived culling)
// sit in one SSBO, so a forest of 10,000 copies of one tree costs as many draw calls as one tree has primitives.
// Shadows: the cascade boxes are snapped to whole texels in the frame of the planet under the camera (on a turning
// planet the ground moves through world space every frame; snapping there would shimmer).
#include <algorithm>
#include <glm/gtc/packing.hpp>

#include "assets.h"
#include "materials.h"
#include "render_impl.h"
#include "render_retro.h"   // (polishA)
#include "render_terrain.h"
#include "render_lighting.h"

namespace kosmos {

struct GpuLight {   // std430, shaders/lighting.glsl
  vec4 posRange;    // camera-relative position, range
  vec4 colorType;   // colour * intensity, type (0 directional, 1 point, 2 spot)
  vec4 dirCos;      // direction the light shines, cos(outer cone)
  vec4 extra;       // x cos(inner cone), y first shadow tile (-1 none), z shadow texel size per metre of distance
};
struct GpuShadowTile {   // std430, shaders/lighting.glsl ShadowTile
  mat4 vp;
  vec4 rect;        // xy corner, z size (atlas uv), w one texel
};
struct GpuInstance {   // std430, shaders/pbr.glsl
  mat4 model;       // camera-relative
  vec4 tint;
  u32 jointBase, flags, matOverride, emissive;   // flags: 1 selected, 2 metal/rough override, 4 extra emission
  u32 lodFade = 0, pad0 = 0, pad1 = 0, pad2 = 0;  // (polishB) LOD cross-fade: presence | finer level's << 8 (0: none)
};
static_assert(sizeof(GpuInstance) == 112);

struct Renderer::Impl::Batch {
  const Model* model = nullptr;
  u32 material = 0;           // a material asset's surface shader (materials.h), 0: the standard one
  int node = 0;
  int lod = 0;                // 0 full detail, 1..MODEL_LODS the simplified index lists (assets_lod.cpp)
  u32 tex = 0;                // a texture shown instead of the base colour (ModelDraw::texOverride), its slot and glow
  int texSlot = -1;
  float texGlow = 0;
  bool noDecals = false;      // its instances take no decals (the decal mask in the stencil: render.cpp)
  u32 first = 0, count = 0;   // instance range in the instance buffer
  float dist = 0;             // nearest instance (transparent sorting)
  u32 screenTex = 0;          // (polishA) a video on its material(s) (ModelDraw::screenTex)
  int screenMat = -1;
  float screenGlow = 1;
};
struct Renderer::Impl::PbrState {
  std::vector<GpuLight> lights;
  std::vector<GpuInstance> inst;
  std::vector<mat4> joints;
  std::vector<Batch> main, shadow[SHADOW_CASCADES], ls[LS_MAX_LIGHTS];   // ls: point/spot shadow casters per light
  std::vector<Batch> gi;   // the models in the GI cascade voxelised this frame (render_gi.cpp)
  struct Item {   // one visible-or-shadowing MeshRenderer this frame
    const ModelDraw* d;
    mat4 M;                   // entity, camera-relative, scaled
    vec3 c;                   // bounding sphere (camera-relative)
    float r;
    u32 jointBase;            // into joints (0xffffffff: none)
    bool visible;
    int lod = 0;              // level of detail drawn (by size on screen)
    u8 fadeA = 255, fadeB = 0;   // LOD cross-fade: drawn where the dither noise is under A and at or over B (/255)
    bool primary = true;      // false: the level fading out (not drawn into shadow maps)
  };
  std::vector<Item> items;
  FrameUbo ubo{};
  // motion vectors (TAA): each instance's (entity, node) key, last frame's transforms and joint palettes per entity.
  // Entries shift "current -> previous" once per renderer frame, so split-screen views of one frame agree.
  std::vector<u64> instKey;               // parallel to inst (0: no entity, treated as still)
  std::vector<mat4> prevInst, prevJoints; // parallel to inst / joints
  struct PrevXf { u64 frame = 0; mat3 curRS{1}, prevRS{1}; dvec3 curT{0}, prevT{0}; };
  struct PrevPal { u64 frame = 0; std::vector<mat4> cur, prev; };
  std::unordered_map<u64, PrevXf> prevXf;
  std::unordered_map<u64, PrevPal> prevPal;
  u64 pruned = 0;
};

static GLuint makeTex1(u32 rgba) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, GL_RGBA8, 1, 1);
  glTextureSubImage2D(t, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &rgba);
  return t;
}

static GLuint g_morphWBuf = 0;   // (polishA) blend-shape weights (see morphBind below)
static size_t g_morphWCap = 0;
void pbrInit(Renderer::Impl& I) {
  I.pbrState = new Renderer::Impl::PbrState();
  GLuint& v = I.modelVao;
  glCreateVertexArrays(1, &v);
  auto attr = [&](int loc, int n, GLenum type, bool norm, int off, bool integer = false) {
    glEnableVertexArrayAttrib(v, loc);
    if (integer) glVertexArrayAttribIFormat(v, loc, n, type, off);
    else glVertexArrayAttribFormat(v, loc, n, type, norm, off);
    glVertexArrayAttribBinding(v, loc, 0);
  };
  attr(0, 3, GL_FLOAT, false, offsetof(ModelVertex, pos));
  attr(1, 4, GL_INT_2_10_10_10_REV, true, offsetof(ModelVertex, normal));
  attr(2, 4, GL_INT_2_10_10_10_REV, true, offsetof(ModelVertex, tangent));
  attr(3, 2, GL_FLOAT, false, offsetof(ModelVertex, uv));
  attr(4, 4, GL_UNSIGNED_SHORT, false, offsetof(ModelVertex, joints), true);
  attr(5, 4, GL_UNSIGNED_SHORT, true, offsetof(ModelVertex, weights));
  attr(6, 4, GL_UNSIGNED_BYTE, true, offsetof(ModelVertex, color));   // (polishA) vertex colour
  glCreateBuffers(1, &I.frameUbo);
  glNamedBufferStorage(I.frameUbo, sizeof(FrameUbo), nullptr, GL_DYNAMIC_STORAGE_BIT);
  glCreateBuffers(1, &I.clusterBuf);
  glNamedBufferStorage(I.clusterBuf, CL_COUNT * 8, nullptr, 0);
  glCreateBuffers(1, &I.indexBuf);
  glNamedBufferStorage(I.indexBuf, CL_INDEX_CAP * 4, nullptr, 0);
  glCreateBuffers(1, &I.counterBuf);
  glNamedBufferStorage(I.counterBuf, 16, nullptr, GL_DYNAMIC_STORAGE_BIT);
  I.whiteTex = makeTex1(0xffffffffu);
  I.normalTex = makeTex1(0xffff8080u);   // (0.5, 0.5, 1): flat
}

void pbrShutdown(Renderer::Impl& I) {
  GLuint bufs[] = {I.frameUbo, I.lightBuf, I.clusterBuf, I.indexBuf, I.counterBuf, I.instBuf, I.jointBuf, I.prevInstBuf, I.prevJointBuf};
  glDeleteBuffers(9, bufs);
  if (g_morphWBuf) glDeleteBuffers(1, &g_morphWBuf), g_morphWBuf = 0, g_morphWCap = 0;   // (polishA)
  GLuint tex[] = {I.shadowTex, I.whiteTex, I.normalTex, I.lsAtlas};
  glDeleteTextures(4, tex);
  glDeleteFramebuffers(SHADOW_CASCADES, I.shadowFbo);
  if (I.lsFbo) glDeleteFramebuffers(1, &I.lsFbo);
  if (I.lsTileBuf) glDeleteBuffers(1, &I.lsTileBuf);
  glDeleteVertexArrays(1, &I.modelVao);
  delete I.pbrState;
  I.pbrState = nullptr;
}

// grow-only dynamic buffer; orphaned before each upload so the GPU never waits on the previous view
// (polishA) blend shapes: this frame's weights (FrameScene::morphWeights), SSBO 31; a model's deltas are SSBO 30
static void upload(GLuint& buf, size_t& cap, const void* data, size_t bytes);
static void morphUniforms(Shader& P, const Model& m, const Primitive& pr) {   // per primitive: targets, deltas, vertices
  bool on = pr.morphTargets > 0 && m.morphBuf;
  P.set("uMorph", on ? ivec4(pr.morphTargets, pr.morphBase, (int)pr.morphVerts, pr.baseVertex) : ivec4(0));
  P.set("uMorphOffset", on ? pr.morphOffset : 0);
}
// (polishA) pixel art (PbrMaterial::nearest, or every model under the retro look): a sampler on the material units 0-4
// that takes the nearest texel up close (no bilinear smear) and still blends mipmap levels far away
bool g_pixelSamplerAll = false;   // (polishA) render_retro.cpp: the PS1 look's crisp textures
static void pixelSampler(bool on) {
  static GLuint s = 0;
  static bool bound = false;
  on = on || g_pixelSamplerAll;
  if (on == bound) return;
  if (on && !s) {
    glCreateSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, GL_REPEAT);
  }
  for (GLuint u = 0; u < 5; u++) glBindSampler(u, on ? s : 0);
  bound = on;
}
static void uvTransform(Shader& P, const PbrMaterial* mat) {   // (polishA) KHR_texture_transform
  P.set("uUvXf", mat ? vec4(mat->uvOffset, mat->uvScale - vec2(1)) : vec4(0));
  P.set("uUvRot", mat ? mat->uvRotation : 0.0f);
}
static void morphBind(const Model& m) {
  if (m.morphBuf) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 30, m.morphBuf);
  if (g_morphWBuf) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 31, g_morphWBuf);
}
static void upload(GLuint& buf, size_t& cap, const void* data, size_t bytes) {
  if (bytes == 0) bytes = 16, data = nullptr;
  if (bytes > cap) {
    if (buf) glDeleteBuffers(1, &buf);
    cap = std::max<size_t>(bytes * 3 / 2, 4096);
    glCreateBuffers(1, &buf);
    glNamedBufferData(buf, cap, nullptr, GL_STREAM_DRAW);
  } else glInvalidateBufferData(buf);
  if (data) glNamedBufferSubData(buf, 0, bytes, data);
}

// ---- levels of detail ------------------------------------------------------------------------------------------------
// Each instance draws the level its size on screen asks for (projected radius in pixels, with hysteresis), and when it
// changes the new level dithers in over the old one (lod_fade.glsl rule: the coming one where the noise is under its
// presence, the going one where it is at or over it). State per entity, advanced once per renderer frame.
namespace {
struct LodState { u8 cur = 0, prev = 0; float p = 1; u64 frame = 0; };
std::unordered_map<u64, LodState> gLod;
double gLodTime = 0;
u64 gLodFrame = 0, gLodPruned = 0;
float gLodStep = 1;
constexpr float kLodPx[MODEL_LODS] = {100.0f, 45.0f, 20.0f};   // projected radius (px) under which level 1, 2, 3 is drawn
constexpr float kLodFadeSeconds = 0.35f;

constexpr float kImpostorPx = 9.0f;   // under this projected radius (px), an impostor card (render_impostor.cpp)
constexpr int LOD_IMPOSTOR = MODEL_LODS + 1;
int lodFor(float px, int cur, float bias, bool impostor) {
  int l = 0;
  for (int i = 0; i < MODEL_LODS + 1; i++) {
    float edge = i < MODEL_LODS ? kLodPx[i] : (impostor ? kImpostorPx : 0.0f);
    float t = edge * bias * (i < cur ? 1.1f : 0.9f);   // (hysteresis: a level is left only clearly past its edge)
    if (px < t) l = i + 1;
  }
  return l;
}
// the index range of a primitive at a level (the nearest coarser-or-equal level that exists, else the full one)
inline void primRange(const Primitive& pr, int lod, u32& first, u32& count) {
  for (int l = std::min(lod, MODEL_LODS); l > 0; l--)
    if (pr.lodCount[l - 1]) {
      first = pr.lodFirst[l - 1], count = pr.lodCount[l - 1];
      return;
    }
  first = pr.firstIndex, count = pr.indexCount;
}
}  // namespace
json pbrLodStats();
json pbrLodStats() {
  int n[MODEL_LODS + 2] = {}, fading = 0;
  for (auto& [k, s] : gLod)
    if (s.frame + 2 >= gLodFrame) n[s.cur]++, fading += s.p < 1.0f;
  return json{{"lod0", n[0]}, {"lod1", n[1]}, {"lod2", n[2]}, {"lod3", n[3]}, {"impostor", n[4]}, {"fading", fading},
              {"impostors", impostorStats()}};
}

// ---- point/spot light shadows: one atlas ----------------------------------------------------------------------------
// The lights with castShadows in view are ranked by importance (radius on screen x sqrt(brightness)); the first
// lightShadowMax get tiles: a spot one (its cone), a point light six (cube faces, a little over 90 degrees so filter
// taps at a face's edge stay on it). A tile is as big as the light looks (spot ~ its diameter on screen, a face ~ its
// radius), a power of two from 128 to 1024 (faces 512), with hysteresis; when they don't fit the least important shrink
// first, then drop. Tiles are placed biggest first along a Morton curve (always aligned, no gaps), ordered by light so
// positions stay while the set does. A tile is redrawn only when its light moved, its place changed or a caster in
// range changed (animated ones always); the oldest kept light is refreshed every couple of seconds (terrain, voxel
// edits), one per frame.
namespace {
struct LsCache {
  u64 paramHash = 0, casterHash = 0;
  double drawn = 0;
  u64 frame = 0;
  int size = 0;          // last tile size (hysteresis)
};
std::unordered_map<u64, LsCache> gLs;
u64 gLsRefreshFrame = 0;
struct LsStats { int lights = 0, tiles = 0, drawn = 0, kept = 0; } gLsStats;
inline u32 mortonPart(u32 v) {   // the even bits of v, packed
  v &= 0x55555555u;
  v = (v | (v >> 1)) & 0x33333333u;
  v = (v | (v >> 2)) & 0x0f0f0f0fu;
  v = (v | (v >> 4)) & 0x00ff00ffu;
  v = (v | (v >> 8)) & 0x0000ffffu;
  return v;
}
u64 qhash(u64 h, dvec3 p, double q) {
  for (int i = 0; i < 3; i++) h = hashCombine(h, (u64)(i64)std::llround(p[i] * q));
  return h;
}
}  // namespace

struct LsCandidate {
  float importance;
  int light;        // index into S.lights
  const LightDraw* l;
  float px;         // radius on screen (pixels)
};
static void planLightShadows(Renderer::Impl& I, FrameCtx& f, std::vector<LsCandidate>& cand) {
  auto& S = *I.pbrState;
  const RenderSettings& rs = *f.rs;
  f.lsLights.clear();
  f.lsTiles.clear();
  int A = std::clamp(rs.lightShadowAtlas, 0, 8192) & ~(LS_MIN_TILE - 1);
  if (A < 512 || cand.empty()) return;
  std::sort(cand.begin(), cand.end(), [](auto& a, auto& b) { return a.importance > b.importance; });
  int n = std::min({(int)cand.size(), rs.lightShadowMax, LS_MAX_LIGHTS});
  std::vector<int> size(n);
  for (int i = 0; i < n; i++) {
    bool point = cand[i].l->type == LightType::Point;
    float want = cand[i].px * (point ? 1.0f : 2.0f);
    int maxT = std::min(point ? 512 : 1024, A / 4);
    int s = LS_MIN_TILE;
    while (s < maxT && s < want) s *= 2;
    u64 key = cand[i].l->entity;
    if (key) {   // hysteresis: keep the last size unless clearly past it
      auto it = gLs.find(key);
      if (it != gLs.end() && it->second.size && it->second.size != s && want > it->second.size * 0.7f && want < it->second.size * 1.4f &&
          it->second.size <= maxT)
        s = it->second.size;
    }
    size[i] = s;
  }
  auto units = [&](int i) { int u = size[i] / LS_MIN_TILE; return u * u * (cand[i].l->type == LightType::Point ? 6 : 1); };
  int cap = (A / LS_MIN_TILE) * (A / LS_MIN_TILE), total = 0;
  for (int i = 0; i < n; i++) total += units(i);
  while (total > cap && n > 0) {   // the least important shrink first, then drop out
    int i = n - 1;
    while (i >= 0 && size[i] <= LS_MIN_TILE) i--;
    if (i < 0) {
      total -= units(--n);
      continue;
    }
    total -= units(i);
    size[i] /= 2;
    total += units(i);
  }
  // tiles: biggest first along a Morton curve; within a size by light key, then face (stable places)
  struct T { int size, li, face; u64 key; };
  std::vector<T> order;
  for (int i = 0; i < n; i++) {
    int faces = cand[i].l->type == LightType::Point ? 6 : 1;
    for (int k = 0; k < faces; k++) order.push_back({size[i], i, k, cand[i].l->entity ? cand[i].l->entity : (u64)i});
  }
  std::sort(order.begin(), order.end(), [](const T& a, const T& b) {
    if (a.size != b.size) return a.size > b.size;
    if (a.key != b.key) return a.key < b.key;
    return a.face < b.face;
  });
  f.lsLights.resize(n);
  f.lsTiles.resize(order.size());
  int next = 0;
  for (int i = 0; i < n; i++) {
    f.lsLights[i].firstTile = next;
    next += cand[i].l->type == LightType::Point ? 6 : 1;
  }
  u32 off = 0;
  std::vector<ivec4> rect(order.size());
  for (auto& t : order) {
    u32 x = mortonPart(off), y = mortonPart(off >> 1);
    rect[f.lsLights[t.li].firstTile + t.face] = ivec4(x * LS_MIN_TILE, y * LS_MIN_TILE, t.size, t.size);
    off += (u32)((t.size / LS_MIN_TILE) * (t.size / LS_MIN_TILE));
  }
  std::vector<GpuShadowTile> gpu(order.size());
  static const vec3 kAxis[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  static const vec3 kUp[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};
  for (int i = 0; i < n; i++) {
    LightShadowLight& L = f.lsLights[i];
    const LightDraw& ld = *cand[i].l;
    GpuLight& g = S.lights[cand[i].light];
    L.light = cand[i].light;
    L.key = ld.entity;
    L.dynamic = ld.entity == 0;
    L.point = ld.type == LightType::Point;
    L.tiles = L.point ? 6 : 1;
    L.size = size[i];
    L.sphere = g.posRange;
    vec3 p = vec3(g.posRange), d = vec3(g.dirCos);
    float range = g.posRange.w, nearZ = std::max(0.05f, range * 0.002f);
    float fov = L.point ? 2.0f * std::atan(1.0f + 4.0f / size[i])
                        : std::min(2.0f * std::acos(std::clamp(g.dirCos.w, -1.0f, 1.0f)) * 1.05f, glm::radians(170.0f));
    u64 h = qhash(hashCombine(L.point, (u64)size[i]), ld.pos, 1000.0);
    h = qhash(h, dvec3(d), 1e4);
    h = hashCombine(h, (u64)std::llround(range * 1000.0f));
    h = hashCombine(h, (u64)std::llround(fov * 1e4f));
    for (int k = 0; k < L.tiles; k++) {
      LightShadowTile& t = f.lsTiles[L.firstTile + k];
      t.rect = rect[L.firstTile + k];
      h = hashCombine(h, (u64)t.rect.x << 32 | (u64)t.rect.y);
      vec3 ax = L.point ? kAxis[k] : d;
      vec3 up = L.point ? kUp[k] : (std::abs(d.y) < 0.99f ? vec3(0, 1, 0) : vec3(1, 0, 0));
      t.VP = glm::perspective(fov, 1.0f, nearZ, range) * glm::lookAt(p, p + ax, up);
      if (L.point) t.axis = ax, t.u = glm::normalize(glm::cross(ax, up)), t.v = glm::cross(t.u, ax);
      gpu[L.firstTile + k] = {t.VP, vec4(vec2(t.rect.x, t.rect.y) / float(A), float(t.rect.z) / A, 1.0f / A)};
    }
    L.paramHash = h;
    g.extra.y = (float)L.firstTile;
    g.extra.z = 2.0f * std::tan(fov * 0.5f) / size[i];
  }
  if (!I.lsTileBuf) {
    glCreateBuffers(1, &I.lsTileBuf);
    glNamedBufferStorage(I.lsTileBuf, LS_MAX_TILES * sizeof(GpuShadowTile), nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  if (!gpu.empty()) glNamedBufferSubData(I.lsTileBuf, 0, std::min<size_t>(gpu.size(), LS_MAX_TILES) * sizeof(GpuShadowTile), gpu.data());
}

json lightShadowStats();
json lightShadowStats() {
  return json{{"lights", gLsStats.lights}, {"tiles", gLsStats.tiles}, {"drawn", gLsStats.drawn}, {"kept", gLsStats.kept},
              {"cached", (int)gLs.size()}};
}

// ---- prepare: sun, lights, clusters, visible instances --------------------------------------------------------------
void pbrPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  auto& S = *I.pbrState;
  const Camera& cam = *f.cam;
  const FrameScene& sc = *f.sc;
  const RenderSettings& rs = *f.rs;

  // the sun: the brightest star, else the first directional light that casts shadows (scenes without a star)
  const LightDraw* dirSun = nullptr;
  if (!sc.stars.empty()) {
    f.sunStar = sc.stars[0];
    f.hasSun = true;
  } else
    for (auto& l : sc.lights)
      if (l.type == LightType::Directional && l.castShadows) {
        dirSun = &l;
        f.hasSun = true;
        vec3 toSun = -glm::normalize(l.dir);
        f.sunStar.center = cam.pos + dvec3(toSun) * 1.5e11;
        f.sunStar.radius = 1.5e11 * 0.0047;   // the sun's angular size seen from Earth
        float lum = std::max({l.color.x, l.color.y, l.color.z, 1e-6f});
        f.sunStar.color = l.color / lum;
        f.sunStar.intensity = lum * 20.0f;    // a directional light of intensity 1 = a standard star
        break;
      }
  if (f.hasSun) {
    f.sunPos = f.sunStar.center;
    f.sunDir = vec3(glm::normalize(f.sunPos - cam.pos));
    f.sunRadiance = f.sunStar.color * f.sunStar.intensity * 0.05f;
  }
  // the planet the camera is on (or nearest): its "up", sky colour, and the frame shadows are snapped in
  double best = 1e300;
  for (auto& pd : sc.planets) {
    double d = pd.flat ? 0.0 : glm::distance(pd.center, cam.pos) - pd.radius;   // a flat world is always "under" us
    if (d < best) best = d, f.near = &pd;
  }
  if (f.near) {   // "up" comes from this point: a flat world's is far below its terrain
    f.planetCenter = f.near->flat ? vec3(flatAnchor(*f.near, cam.pos) - f.near->terrainRot * dvec3(0, 1e7, 0) - cam.pos) : vec3(f.near->center - cam.pos);
    f.skyColor = (f.near->atmosphere ? f.near->rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f)) * (f.hasSun ? f.sunStar.intensity * 0.05f : 0.0f);
  } else f.skyColor = vec3(0.03f) * (f.hasSun ? f.sunStar.intensity * 0.05f : 0.0f);

  // lights: directional first (lit everywhere), then point/spot lights that touch the view (clustered)
  S.lights.clear();
  for (auto& l : sc.lights)
    if (l.type == LightType::Directional && &l != dirSun && (int)S.lights.size() < MAX_DIR_LIGHTS)
      S.lights.push_back({vec4(0), vec4(l.color, 0), vec4(glm::normalize(l.dir), -1), vec4(1)});
  f.dirLights = (int)S.lights.size();
  std::vector<LsCandidate> shadowed;   // point/spot lights that want shadows
  float pxPerRadL = f.vt->size.y / (2.0f * std::tan(cam.fovY * 0.5f));
  for (auto& l : sc.lights) {
    if (l.type == LightType::Directional) continue;
    st.lights++;
    vec3 p = vec3(l.pos - cam.pos);
    if (glm::length(p) - l.range > CL_FAR || !f.fr.sphere(p, l.range)) continue;
    bool spot = l.type == LightType::Spot;
    if (l.castShadows && rs.shadows && !cam.ortho) {
      float px = l.range / std::max(glm::length(p), 0.01f) * pxPerRadL;
      shadowed.push_back({px * std::sqrt(std::max({l.color.x, l.color.y, l.color.z, 0.01f})), (int)S.lights.size(), &l, px});
    }
    S.lights.push_back({vec4(p, l.range), vec4(l.color, spot ? 2 : 1), vec4(glm::normalize(l.dir), spot ? l.outerCos : -1.0f),
                        vec4(l.innerCos, -1, 0, 0)});
  }
  st.lights += f.dirLights;
  // the most important shadowed lights get atlas tiles
  planLightShadows(I, f, shadowed);
  st.spotShadows = (int)f.lsLights.size();
  st.shadowTiles = (int)f.lsTiles.size();
  f.pointLights = (int)S.lights.size() - f.dirLights;
  st.lightsVisible = (int)S.lights.size();
  upload(I.lightBuf, I.lightCap, S.lights.data(), S.lights.size() * sizeof(GpuLight));

  // per-view constants (cascades are filled in by pbrShadows)
  FrameUbo& u = S.ubo;
  u = FrameUbo{};
  u.camFwd = vec4(vec3(cam.forward()), cam.nearZ);
  u.sunDir = vec4(f.sunDir, 0);
  u.sunColor = vec4(f.sunRadiance, 0);
  u.clusterParams = vec4(CL_NEAR, std::log(CL_FAR / CL_NEAR), rs.shadowBias, rs.shadowDistance);
  u.clusterDims = ivec4(CL_X, CL_Y, CL_Z, f.dirLights);
  u.misc = ivec4(rs.debugView, rs.shadowRes, (int)S.lights.size(), 0);
  u.screen = vec4(f.vt->size, 1.0f / vec2(f.vt->size));
  // (polishC: orthographic views (2D) cut depth linearly over +-orthoDepth and size clusters by the view, not the FOV)
  if (cam.ortho) u.clusterParams.x = -cam.orthoDepth, u.clusterParams.y = 2.0f * cam.orthoDepth, u.misc.w = 1;

  // cluster culling on the GPU: one invocation per cluster tests every point/spot light
  if (I.cluster.prog) {
    u32 zero = 0;
    glClearNamedBufferSubData(I.counterBuf, GL_R32UI, 0, 4, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    Shader& C = I.cluster;
    glUseProgram(C.prog);
    float th = std::tan(cam.fovY * 0.5f);
    C.set("uView", f.V);
    C.set("uTan", cam.ortho ? vec2(cam.orthoHeight * 0.5f * f.aspect, cam.orthoHeight * 0.5f) : vec2(th * f.aspect, th));   // (ortho: half extents)
    C.set("uFirst", f.dirLights);
    C.set("uCount", (int)S.lights.size());
    C.set("uMaxPer", CL_MAX_PER);
    C.set("uCapacity", CL_INDEX_CAP);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, I.lightBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, I.clusterBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, I.indexBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, I.counterBuf);
    glDispatchCompute((CL_COUNT + 63) / 64, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }

  // model instances: entity matrices, bounds, view culling, joint palettes
  S.items.clear();
  S.joints.clear();
  S.prevJoints.clear();
  std::unordered_map<const Model*, u32> restBase;   // un-animated copies of a model share one rest-pose palette
  bool lodFrame = gLodFrame != I.frameNo;   // (LOD states advance once per renderer frame, whatever the views)
  if (lodFrame) {
    double now = nowSeconds();
    gLodStep = (float)(std::clamp(now - gLodTime, 0.0, 0.25) / kLodFadeSeconds);
    gLodTime = now;
    gLodFrame = I.frameNo;
    if (gLodFrame > gLodPruned + 600) {
      gLodPruned = gLodFrame;
      for (auto it = gLod.begin(); it != gLod.end();) it = it->second.frame + 120 < gLodFrame ? gLod.erase(it) : std::next(it);
    }
  }
  float pxPerRad = f.vt->size.y / (2.0f * std::tan(cam.fovY * 0.5f));
  size_t fadeItems = 0;
  impostorBegin();
  // an item at the impostor level: a card in this view (render_impostor.cpp), and the coarsest mesh for shadow maps only
  auto pushItem = [&](Renderer::Impl::PbrState::Item it, quat rot) {
    if (it.lod == LOD_IMPOSTOR) {
      if (it.visible) impostorAdd(it.d->model, it.c, it.r, rot, it.fadeA / 255.0f, it.fadeB / 255.0f);
      if (!it.primary) return;
      it.lod = MODEL_LODS, it.visible = false, it.fadeA = 255, it.fadeB = 0;
    }
    S.items.push_back(it);
  };
  for (auto& d : sc.models) {
    const Model* m = d.model;
    if (!m || !m->ready() || !m->vbo) continue;
    st.models++;
    Renderer::Impl::PbrState::Item it{};
    it.d = &d;
    it.M = glm::scale(mat4(mat3(glm::mat3_cast(d.rot))), d.scale);
    it.M[3] = vec4(vec3(d.pos - cam.pos), 1.0f);
    vec3 lc = (m->bmin + m->bmax) * 0.5f;
    it.c = vec3(it.M * vec4(lc, 1));
    it.r = glm::length(m->bmax - m->bmin) * 0.5f * std::max({std::abs(d.scale.x), std::abs(d.scale.y), std::abs(d.scale.z)});
    it.visible = f.fr.sphere(it.c, it.r) && !occlusionHidden(f, it.c, it.r);
    if (!it.visible && !(d.castShadows && rs.shadows && (f.hasSun || !f.lsLights.empty()))) {
      st.modelsCulled++;
      continue;
    }
    if (!it.visible) st.modelsCulled++;
    else st.modelsDrawn++;
    it.jointBase = 0xffffffffu;
    if (m->jointCount > 0) {
      auto rb = d.joints ? restBase.end() : restBase.find(m);
      if (rb != restBase.end()) it.jointBase = rb->second;
      else {
        it.jointBase = (u32)S.joints.size();
        const mat4* src = d.joints ? d.joints : m->restJoints.data();
        S.joints.insert(S.joints.end(), src, src + m->jointCount);
        if (!d.joints) restBase[m] = it.jointBase;
        // last frame's palette for motion vectors (animated and near enough for it to show; else the current one)
        const mat4* prev = src;
        if (d.joints && it.visible) f.movingModels = true;   // (animated: motion blur runs)
        if (d.joints && d.entity && it.visible && glm::length(it.c) < 80.0f) {
          auto& pp = S.prevPal[d.entity];
          size_t n = (size_t)m->jointCount;
          if (pp.frame != I.frameNo) {
            if (pp.frame + 1 == I.frameNo && pp.cur.size() == n) pp.prev.swap(pp.cur);
            else pp.prev.assign(src, src + n);
            pp.cur.assign(src, src + n);
            pp.frame = I.frameNo;
          }
          if (pp.prev.size() == n) prev = pp.prev.data();
        }
        S.prevJoints.insert(S.prevJoints.end(), prev, prev + m->jointCount);
      }
    }
    // level of detail: by the radius on screen; the entity's level changes with a cross-fade
    bool imp = rs.impostors && impostorAllowed(*m);
    quat rot = quat(d.rot);
    int target = rs.modelLods && !cam.ortho ? lodFor(it.r / std::max(glm::length(it.c), 1e-3f) * pxPerRad, 0, rs.lodBias, imp) : 0;
    if (target > 0 && m->vertexCount < 64) target = 0;
    it.lod = target;
    if (d.entity && rs.modelLods) {
      LodState& ls = gLod[hashCombine(d.entity, (u64)(uintptr_t)m)];
      if (ls.frame == 0) ls.cur = ls.prev = (u8)target, ls.p = 1;   // (first seen: no fade)
      else if (ls.frame != gLodFrame) {
        int t = lodFor(it.r / std::max(glm::length(it.c), 1e-3f) * pxPerRad, ls.cur, rs.lodBias, imp);
        if (t != ls.cur) ls.prev = ls.p >= 1.0f ? ls.cur : ls.prev, ls.cur = (u8)t, ls.p = 0;
        ls.p = std::min(1.0f, ls.p + gLodStep);
      }
      ls.frame = gLodFrame;
      it.lod = ls.cur;
      if (ls.p < 1.0f && ls.prev != ls.cur && it.visible) {
        u8 q = (u8)std::clamp((int)std::lround(ls.p * 255.0f), 1, 254);
        it.fadeA = q;
        pushItem(it, rot);   // the coming level
        it.lod = ls.prev, it.fadeA = 255, it.fadeB = q, it.primary = false;
        pushItem(it, rot);   // the going one
        fadeItems++;
        continue;
      }
    }
    pushItem(it, rot);
  }
  (void)fadeItems;
  probesPrepareView(I, f);   // reflection probes round this camera (render_probes.cpp)
}

// instances of every (model, node) for the items that pass `keep`, appended to S.inst as batches
template <class Keep>
static void buildBatches(Renderer::Impl::PbrState& S, std::vector<Renderer::Impl::Batch>& out, Keep keep, u64 selected) {
  out.clear();
  // group items by model (stable: the scene order decides nothing visible)
  std::vector<const Renderer::Impl::PbrState::Item*> v;
  for (auto& it : S.items)
    if (keep(it)) v.push_back(&it);
  // (and by the decal flag: one batch draws with one stencil value; and by material asset (polishC): one program each)
  // (and by the video on it, polishA: one batch binds one picture)
  std::stable_sort(v.begin(), v.end(), [](auto a, auto b) {
    if (a->d->model != b->d->model) return a->d->model < b->d->model;
    if (a->d->receiveDecals != b->d->receiveDecals) return a->d->receiveDecals > b->d->receiveDecals;
    if (a->d->material != b->d->material) return a->d->material < b->d->material;
    if (a->d->screenTex != b->d->screenTex) return a->d->screenTex < b->d->screenTex;
    if (a->d->texOverride != b->d->texOverride) return a->d->texOverride < b->d->texOverride;
    return a->lod < b->lod;
  });
  for (size_t a = 0; a < v.size();) {
    size_t b = a;
    const Model* m = v[a]->d->model;
    bool rd = v[a]->d->receiveDecals;
    int lod = std::min(v[a]->lod, MODEL_LODS);
    const ModelDraw& d0 = *v[a]->d;
    u32 mtl = d0.material;
    u32 scr = d0.screenTex;   // (polishA)
    while (b < v.size() && v[b]->d->model == m && v[b]->d->receiveDecals == rd && std::min(v[b]->lod, MODEL_LODS) == lod &&
           v[b]->d->material == mtl && v[b]->d->screenTex == scr && v[b]->d->texOverride == d0.texOverride &&
           v[b]->d->texSlot == d0.texSlot && v[b]->d->texGlow == d0.texGlow)
      b++;
    for (int ni : m->drawNodes) {
      const ModelNode& n = m->nodes[ni];
      Renderer::Impl::Batch bt;
      bt.model = m, bt.material = mtl, bt.node = ni, bt.first = (u32)S.inst.size();
      bt.noDecals = !rd;
      bt.lod = lod;
      bt.tex = d0.texOverride, bt.texSlot = d0.texSlot, bt.texGlow = d0.texGlow;
      bt.dist = 1e30f;
      bt.screenTex = scr, bt.screenMat = v[a]->d->screenMat, bt.screenGlow = v[a]->d->screenGlow;
      bool skinned = n.skin >= 0 && n.skin < (int)m->skinOffset.size();
      for (size_t k = a; k < b; k++) {
        const auto& it = *v[k];
        GpuInstance gi;
        // a skinned mesh ignores its node's transform (glTF): the joints place it
        if (skinned) gi.model = it.M;
        else gi.model = it.M * (it.d->nodes ? it.d->nodes[ni] : n.global);
        gi.tint = it.d->tint;
        gi.jointBase = skinned && it.jointBase != 0xffffffffu ? it.jointBase + (u32)m->skinOffset[n.skin] : 0xffffffffu;
        gi.flags = (it.d->entity && it.d->entity == selected) ? 1u : 0u;
        if (it.fadeA != 255 || it.fadeB != 0) gi.lodFade = u32(it.fadeA) | u32(it.fadeB) << 8;   // (LOD cross-fade dither: pbr.glsl)
        if (it.d->morphBase >= 0 && m->morphCount > 0) gi.flags |= 8u | ((u32)it.d->morphBase << 8);   // (polishA) blend shapes
        gi.matOverride = gi.emissive = 0;
        if (it.d->metalRough.x >= 0) {   // MeshRenderer material override: replaces the factors (textures still apply)
          gi.flags |= 2u;
          gi.matOverride = glm::packHalf2x16(glm::clamp(it.d->metalRough, vec2(0), vec2(1)));
        }
        if (float m = std::max({it.d->emissive.x, it.d->emissive.y, it.d->emissive.z}); m > 1e-4f) {   // rgb/max + log2 scale
          gi.flags |= 4u;
          float e = std::clamp((std::log2(m) + 8.0f) / 16.0f, 0.0f, 1.0f);
          gi.emissive = glm::packUnorm4x8(vec4(it.d->emissive / m, e));
        }
        S.inst.push_back(gi);
        S.instKey.push_back(it.d->entity ? hashCombine(it.d->entity, (u64)ni + 1) : 0);
        bt.dist = std::min(bt.dist, glm::length(it.c));
      }
      bt.count = (u32)S.inst.size() - bt.first;
      if (bt.count) out.push_back(bt);
    }
    a = b;
  }
}

bool shadowCaster(const FrameCtx& f, int c, vec3 p, float rad) {
  vec4 cc = f.cascadeCenter[c];
  vec3 d = p - vec3(cc);
  float x = glm::dot(d, f.lightX), y = glm::dot(d, f.lightY), z = glm::dot(d, f.lightZ);
  // z: toward the sun. Casters beyond the box's sunward face still count (depth clamp flattens them onto it)
  return std::abs(x) <= cc.w + rad && std::abs(y) <= cc.w + rad && z >= -cc.w - rad && z <= cc.w + rad + 2000.0f;
}

// ---- shadows --------------------------------------------------------------------------------------------------------
static void computeCascades(FrameCtx& f) {
  const Camera& cam = *f.cam;
  const RenderSettings& rs = *f.rs;
  int res = rs.shadowRes;
  // the frame the light basis and the texel snapping are anchored to: the planet under the camera, else the world
  dvec3 O(0);
  dquat Q(1, 0, 0, 0);
  u64 anchor = 0;
  if (f.near && f.near->flat) O = f.near->terrainPos, Q = f.near->terrainRot, anchor = f.near->entity * 2 + 1;
  else if (f.near && glm::distance(f.near->center, cam.pos) < f.near->radius * 3) O = f.near->center, Q = f.near->rot, anchor = f.near->entity * 2 + 2;
  dquat Qi = glm::inverse(Q);
  dvec3 lz = glm::normalize(Qi * dvec3(f.sunDir));
  dvec3 ref = std::abs(lz.y) < 0.99 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 lx = glm::normalize(glm::cross(ref, lz)), ly = glm::cross(lz, lx);
  f.lightX = vec3(Q * lx), f.lightY = vec3(Q * ly), f.lightZ = vec3(Q * lz);
  f.shadowO = O, f.shadowQ = Q, f.shadowAnchor = anchor;
  f.lightL[0] = lx, f.lightL[1] = ly, f.lightL[2] = lz;

  float n = cam.nearZ, far = std::max(rs.shadowDistance, n * 4);
  float th = std::tan(cam.fovY * 0.5f);
  float a = th * th * (1 + f.aspect * f.aspect);   // squared slope of the frustum's corner rays
  vec3 fwd = vec3(cam.forward());
  float prev = n;
  for (int c = 0; c < SHADOW_CASCADES; c++) {
    float t = float(c + 1) / SHADOW_CASCADES;
    float d1 = glm::mix(n + (far - n) * t, n * std::pow(far / n, t), rs.cascadeSplit), d0 = prev;
    prev = d1;
    // the smallest sphere round this slice of the view frustum: its size does not change as the camera turns
    float zc = std::min((d0 + d1) * 0.5f * (1 + a), d1);
    float r = std::sqrt(std::max(sq(d1 - zc) + a * d1 * d1, sq(zc - d0) + a * d0 * d0));
    r = std::ceil(r * 16.0f) / 16.0f;
    float texel = 2 * r / res;
    // snap the centre to whole texels in the anchored light space (no shimmer as the camera moves)
    dvec3 cw = cam.pos + dvec3(fwd * zc);
    dvec3 local = Qi * (cw - O);
    dvec3 ls(glm::dot(local, lx), glm::dot(local, ly), glm::dot(local, lz));
    ls.x = std::floor(ls.x / texel) * texel;
    ls.y = std::floor(ls.y / texel) * texel;
    vec3 cr = vec3(O + Q * (lx * ls.x + ly * ls.y + lz * ls.z) - cam.pos);
    vec3 eye = cr + f.lightZ * r;
    mat4 Lv(1);
    for (int i = 0; i < 3; i++) Lv[i][0] = f.lightX[i], Lv[i][1] = f.lightY[i], Lv[i][2] = f.lightZ[i];
    Lv[3] = vec4(-glm::dot(f.lightX, eye), -glm::dot(f.lightY, eye), -glm::dot(f.lightZ, eye), 1);
    f.shadowVP[c] = glm::ortho(-r, r, -r, r, 0.0f, 2 * r) * Lv;
    f.cascadeCenter[c] = vec4(cr, r);
    f.splits[c] = d1;
    f.texel[c] = texel;
    f.cascadeL[c] = lx * ls.x + ly * ls.y + lz * ls.z;
    f.cascadeR[c] = r;
  }
}

// every caster whose bounding sphere passes `keep` into the bound shadow map: terrain (optional), grids/props, models
template <class Keep>
static void drawCasters(Renderer::Impl& I, FrameCtx& f, RenderStats& st, const mat4& VP, bool terrain, Keep keep,
                        const std::vector<Renderer::Impl::Batch>& batches) {
  Shader& V = I.voxelShadow;
  glUseProgram(V.prog);
  if (terrain) drawTerrainShadows(I, f, VP, st, keep);
  V.set("uLightVP", VP);
  glBindVertexArray(I.vao);
  for (auto& md : f.sc->meshes) {
    if (!md.mesh || md.mesh >= I.meshes.size() || !I.meshes[md.mesh].live) continue;
    GpuMesh& g = I.meshes[md.mesh];
    mat4 M = glm::scale(mat4(mat3(glm::mat3_cast(md.rot))), md.scale);
    M[3] = vec4(vec3(md.pos - f.cam->pos), 1.0f);
    float r = glm::length(g.bmax - g.bmin) * 0.5f * std::max({md.scale.x, md.scale.y, md.scale.z});
    if (!keep(vec3(M * vec4((g.bmin + g.bmax) * 0.5f, 1)), r)) continue;
    V.set("uModel", M);
    glVertexArrayVertexBuffer(I.vao, 0, g.vbo, 0, sizeof(VoxelVertex));
    glVertexArrayElementBuffer(I.vao, g.ibo);
    glDrawElements(GL_TRIANGLES, g.solid, GL_UNSIGNED_INT, nullptr);
    st.shadowDraws++;
  }
  voxelDrawGridShadows(I, f, st, VP, keep);   // building grids (voxel_render.cpp)
  Shader& P = I.pbrShadow;
  glUseProgram(P.prog);
  P.set("uViewProj", VP);
  glBindVertexArray(I.modelVao);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, I.instBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, I.jointBuf);
  for (auto& b : batches) {
    const Model& m = *b.model;
    glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
    glVertexArrayElementBuffer(I.modelVao, m.ibo);
    P.set("uInstanceBase", (int)b.first);
    morphBind(m);
    for (auto& pr : m.meshes[m.nodes[b.node].mesh].prims) {
      const PbrMaterial* mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? &m.materials[pr.material] : nullptr;
      if (mat && mat->alpha == AlphaMode::Blend) continue;   // see-through things cast no shadow
      morphUniforms(P, m, pr);
      uvTransform(P, mat);
      bool mask = mat && mat->alpha == AlphaMode::Mask;
      P.set("uAlphaMode", mask ? 1 : 0);
      if (mask) {
        P.set("uBaseColor", mat->baseColor);
        P.set("uEmissive", vec4(0, 0, 0, mat->alphaCutoff));
        glBindTextureUnit(0, mat->baseTex && mat->baseTex->id ? mat->baseTex->id : I.whiteTex);
      }
      u32 first, count;
      primRange(pr, b.lod, first, count);
      glDrawElementsInstancedBaseVertex(GL_TRIANGLES, count, GL_UNSIGNED_INT, (void*)(uintptr_t)(first * 4), b.count, pr.baseVertex);
      st.shadowDraws++;
    }
  }
  worldShadows(I, f, VP, keep);   // scatter and spline casters (render_world.cpp)
}

void pbrShadows(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  auto& S = *I.pbrState;
  const RenderSettings& rs = *f.rs;
  bool progs = I.voxelShadow.prog && I.pbrShadow.prog;
  f.shadowsOn = rs.shadows && f.hasSun && progs;
  if (f.shadowsOn) computeCascades(f);
  // kept cascades: which to draw this frame, and their boxes (render_shadow_cache.cpp)
  int plan[SHADOW_CASCADES];
  ShadowTargets tg = shadowCacheBegin(I, f, plan);
  if (!progs) f.lsLights.clear(), f.lsTiles.clear();
  auto inLight = [&](int k) {   // casters inside a light's range
    return [&f, k](vec3 c, float r) { return glm::distance(c, vec3(f.lsLights[k].sphere)) < f.lsLights[k].sphere.w + r; };
  };
  // which light tiles to redraw: the light, its place or a caster in its range changed (render the casters' instances
  // only for those)
  if (I.lsAtlasSize != rs.lightShadowAtlas) gLs.clear();
  double now = nowSeconds();
  int refresh = -1;
  double oldest = now - 2.0;
  for (int k = 0; k < (int)f.lsLights.size(); k++) {
    LightShadowLight& L = f.lsLights[k];
    u64 h = 0x1234;
    vec3 lc = vec3(L.sphere);
    for (auto& it : S.items) {
      if (!it.primary || !it.d->castShadows || glm::distance(it.c, lc) >= L.sphere.w + it.r) continue;
      const ModelDraw& d = *it.d;
      if (d.joints || d.nodes) L.dynamic = true;
      h = hashCombine(h, d.entity ? d.entity : (u64)(uintptr_t)&d);
      h = hashCombine(h, (u64)(uintptr_t)d.model ^ ((u64)d.model->version << 40) ^ ((u64)std::min(it.lod, MODEL_LODS) << 56));
      h = qhash(h, d.pos, 1000.0);
      h = qhash(h, dvec3(d.rot.x, d.rot.y, d.rot.z) * (d.rot.w < 0 ? -1.0 : 1.0), 1e4);
      h = qhash(h, dvec3(d.scale), 1e4);
    }
    for (auto& md : f.sc->meshes) {   // voxel chunks and meshes in range
      if (!md.mesh || md.mesh >= I.meshes.size() || !I.meshes[md.mesh].live) continue;
      if (glm::distance(vec3(md.pos - f.cam->pos), lc) > L.sphere.w + 64.0f) continue;
      h = hashCombine(h, (u64)md.mesh << 32 | I.meshes[md.mesh].solid);
      h = qhash(h, md.pos, 1000.0);
    }
    u64 key = L.key ? L.key : hashCombine(0x15, (u64)k);
    LsCache& c = gLs[key];
    L.draw = !rs.lightShadowCache || L.dynamic || c.paramHash != L.paramHash || c.casterHash != h || c.frame == 0;
    if (!L.draw && c.drawn < oldest && gLsRefreshFrame != I.frameNo) oldest = c.drawn, refresh = k;
    c.paramHash = L.paramHash, c.casterHash = h, c.size = L.size, c.frame = I.frameNo;
  }
  if (refresh >= 0) f.lsLights[refresh].draw = true, gLsRefreshFrame = I.frameNo;
  gLsStats = {(int)f.lsLights.size(), (int)f.lsTiles.size(), 0, 0};
  for (auto& L : f.lsLights) {
    (L.draw ? gLsStats.drawn : gLsStats.kept) += L.tiles;
    if (L.draw) gLs[L.key ? L.key : hashCombine(0x15, (u64)(&L - f.lsLights.data()))].drawn = now;
  }
  st.shadowTilesDrawn = gLsStats.drawn;
  if (I.frameNo % 600 == 0)   // forget lights gone a while
    for (auto it = gLs.begin(); it != gLs.end();) it = it->second.frame + 600 < I.frameNo ? gLs.erase(it) : std::next(it);

  // instances for the view, then for each shadow map; one upload
  S.inst.clear();
  S.instKey.clear();
  buildBatches(S, S.main, [](auto& it) { return it.visible; }, f.sc->selected);
  for (int c = 0; c < SHADOW_CASCADES; c++) {
    if (!f.shadowsOn) { S.shadow[c].clear(); continue; }
    buildBatches(S, S.shadow[c], [&](auto& it) { return it.primary && it.d->castShadows && shadowCaster(f, c, it.c, it.r); }, 0);
  }
  vec4 giSphere;   // (GI: the cascade voxelised this frame, render_gi.cpp)
  if (giVoxelizeSphere(f, giSphere))
    buildBatches(S, S.gi, [&](auto& it) { return it.primary && glm::distance(it.c, vec3(giSphere)) < giSphere.w + it.r; }, 0);
  else S.gi.clear();
  for (int k = 0; k < (int)f.lsLights.size(); k++)
    if (f.lsLights[k].draw) buildBatches(S, S.ls[k], [&](auto& it) { return it.primary && it.d->castShadows && inLight(k)(it.c, it.r); }, 0);
  st.modelBatches = 0;
  upload(I.instBuf, I.instCap, S.inst.data(), S.inst.size() * sizeof(GpuInstance));
  upload(I.jointBuf, I.jointCap, S.joints.data(), S.joints.size() * sizeof(mat4));
  if (!f.sc->morphWeights.empty() || g_morphWBuf)   // (polishA) blend-shape weights (never empty: a 4-byte buffer stays bound)
    upload(g_morphWBuf, g_morphWCap, f.sc->morphWeights.empty() ? (const void*)"\0\0\0" : f.sc->morphWeights.data(), std::max<size_t>(4, f.sc->morphWeights.size() * sizeof(float)));
  // last frame's model matrices, relative to last frame's camera (motion vectors; render_taa.cpp)
  if (f.motion) {
    S.prevInst.resize(S.inst.size());
    dvec3 cam = f.cam->pos;
    for (size_t k = 0; k < S.inst.size(); k++) {
      const mat4& M = S.inst[k].model;
      u64 key = S.instKey[k];
      dvec3 T = cam + dvec3(vec3(M[3]));
      mat3 RS(M);
      if (key) {
        auto& e = S.prevXf[key];
        if (e.frame != I.frameNo) {
          if (e.frame + 1 == I.frameNo) e.prevRS = e.curRS, e.prevT = e.curT;
          else e.prevRS = RS, e.prevT = T;
          e.curRS = RS, e.curT = T, e.frame = I.frameNo;
        }
        RS = e.prevRS, T = e.prevT;
        if (!f.movingModels && (glm::distance2(e.prevT, e.curT) > 1e-8 || e.prevRS != e.curRS)) f.movingModels = true;
      }
      mat4 P(RS);
      P[3] = vec4(vec3(T - f.prevCamPos), 1.0f);
      S.prevInst[k] = P;
    }
    upload(I.prevInstBuf, I.prevInstCap, S.prevInst.data(), S.prevInst.size() * sizeof(mat4));
    upload(I.prevJointBuf, I.prevJointCap, S.prevJoints.data(), S.prevJoints.size() * sizeof(mat4));
    if (I.frameNo > S.pruned + 600) {   // forget entities gone for a while
      S.pruned = I.frameNo;
      for (auto it = S.prevXf.begin(); it != S.prevXf.end();) it = it->second.frame + 30 < I.frameNo ? S.prevXf.erase(it) : std::next(it);
      for (auto it = S.prevPal.begin(); it != S.prevPal.end();) it = it->second.frame + 30 < I.frameNo ? S.prevPal.erase(it) : std::next(it);
    }
  }

  FrameUbo& u = S.ubo;
  u.sunDir.w = f.shadowsOn ? 1.0f : 0.0f;
  if (f.shadowsOn) {
    for (int c = 0; c < SHADOW_CASCADES; c++) u.shadowVP[c] = f.shadowVP[c];
    u.cascadeSplits = f.splits;
    u.cascadeTexel = f.texel;
    u.shadowParams = vec4(rs.shadowSoftness, 1.0f / rs.shadowRes, rs.shadowDistance * 0.85f, (float)terrainGfx().shadowFilter);
  }
  u.prevViewProj = f.prevVP;
  u.viewProjNoJitter = f.VPnoJitter;
  u.frameReproj = f.frameReproj;
  u.jitter = vec4(f.jitter, f.motion ? 1.0f : 0.0f, f.frameDt);
  glNamedBufferSubData(I.frameUbo, 0, sizeof(FrameUbo), &u);
  if (!f.shadowsOn && !gLsStats.drawn) return;

  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LESS);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);    // terrain chunks are open sheets; thin props need both sides
  glDisable(GL_BLEND);
  glEnable(GL_POLYGON_OFFSET_FILL);
  glPolygonOffset(1.5f * rs.shadowBias, 2.0f * rs.shadowBias);
  float one = 1.0f;
  if (f.shadowsOn) {
    glViewport(0, 0, rs.shadowRes, rs.shadowRes);
    glEnable(GL_DEPTH_CLAMP);   // casters between the box and the sun are flattened onto its face, not lost
    for (int c = 0; c < SHADOW_CASCADES; c++) {
      if (!plan[c]) continue;   // kept from an earlier frame
      auto keep = [&](vec3 p, float r) { return shadowCaster(f, c, p, r); };
      bool terrain = c < rs.terrainShadowCascades;
      if (tg.cached && terrain) {   // terrain depth (kept) + the moving casters over a copy of it
        if (plan[c] == 2) {
          glBindFramebuffer(GL_FRAMEBUFFER, tg.staticFbo[c]);
          glClearNamedFramebufferfv(tg.staticFbo[c], GL_DEPTH, 0, &one);
          drawTerrainShadows(I, f, f.shadowVP[c], st, keep);
        }
        glCopyImageSubData(tg.staticTex, GL_TEXTURE_2D_ARRAY, 0, 0, 0, c, tg.finalTex, GL_TEXTURE_2D_ARRAY, 0, 0, 0, c, rs.shadowRes,
                           rs.shadowRes, 1);
        glBindFramebuffer(GL_FRAMEBUFFER, tg.finalFbo[c]);
        drawCasters(I, f, st, f.shadowVP[c], false, keep, S.shadow[c]);
      } else {
        glBindFramebuffer(GL_FRAMEBUFFER, tg.finalFbo[c]);
        glClearNamedFramebufferfv(tg.finalFbo[c], GL_DEPTH, 0, &one);
        drawCasters(I, f, st, f.shadowVP[c], terrain, keep, S.shadow[c]);
      }
    }
    glDisable(GL_DEPTH_CLAMP);
  }
  if (gLsStats.drawn) {   // point/spot light tiles that changed (scissored clears; the rest of the atlas stays)
    if (I.lsAtlasSize != rs.lightShadowAtlas || !I.lsAtlas) {
      if (I.lsAtlas) glDeleteTextures(1, &I.lsAtlas);
      if (!I.lsFbo) glCreateFramebuffers(1, &I.lsFbo);
      int A = std::clamp(rs.lightShadowAtlas, 512, 8192) & ~(LS_MIN_TILE - 1);
      glCreateTextures(GL_TEXTURE_2D, 1, &I.lsAtlas);
      glTextureStorage2D(I.lsAtlas, 1, GL_DEPTH_COMPONENT32F, A, A);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
      glTextureParameteri(I.lsAtlas, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
      glNamedFramebufferTexture(I.lsFbo, GL_DEPTH_ATTACHMENT, I.lsAtlas, 0);
      glNamedFramebufferDrawBuffer(I.lsFbo, GL_NONE);
      glClearNamedFramebufferfv(I.lsFbo, GL_DEPTH, 0, &one);
      I.lsAtlasSize = rs.lightShadowAtlas;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, I.lsFbo);
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < (int)f.lsLights.size(); k++) {
      const LightShadowLight& L = f.lsLights[k];
      if (!L.draw) continue;
      for (int t = 0; t < L.tiles; t++) {
        const LightShadowTile& T = f.lsTiles[L.firstTile + t];
        glViewport(T.rect.x, T.rect.y, T.rect.z, T.rect.w);
        glScissor(T.rect.x, T.rect.y, T.rect.z, T.rect.w);
        glClearNamedFramebufferfv(I.lsFbo, GL_DEPTH, 0, &one);
        vec3 lc = vec3(L.sphere);
        float range = L.sphere.w;
        auto keep = [&](vec3 c, float r) {   // in range, and (a cube face) inside its 90-degree pyramid
          vec3 v = c - lc;
          if (glm::length(v) >= range + r) return false;
          if (!L.point) return true;
          float z = glm::dot(v, T.axis) + r * 1.5f;
          return z >= std::abs(glm::dot(v, T.u)) && z >= std::abs(glm::dot(v, T.v));
        };
        drawCasters(I, f, st, T.VP, true, keep, S.ls[k]);
      }
    }
    glDisable(GL_SCISSOR_TEST);
  }
  glDisable(GL_POLYGON_OFFSET_FILL);
  glEnable(GL_CULL_FACE);
}

// the models of this frame's GI cascade into its voxels with pbr.glsl's VOXELIZE variant (render_gi.cpp): base colour
// (x texture, tint, a picture or video shown on it), emission; see-through materials are left out
void pbrVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& P, const mat4& VP) {
  auto& S = *I.pbrState;
  if (S.gi.empty() || !P.prog) return;
  glUseProgram(P.prog);
  P.set("uViewProj", VP);
  glBindVertexArray(I.modelVao);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, I.instBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, I.jointBuf);
  if (f.motion) {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 24, I.prevInstBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 25, I.prevJointBuf);
  }
  static const PbrMaterial defMat = [] { PbrMaterial d; d.metallic = 0; d.roughness = 0.6f; return d; }();
  for (auto& b : S.gi) {
    const Model& m = *b.model;
    glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
    glVertexArrayElementBuffer(I.modelVao, m.ibo);
    P.set("uInstanceBase", (int)b.first);
    morphBind(m);
    for (auto& pr : m.meshes[m.nodes[b.node].mesh].prims) {
      const PbrMaterial& mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? m.materials[pr.material] : defMat;
      if (mat.alpha == AlphaMode::Blend) continue;
      morphUniforms(P, m, pr);
      uvTransform(P, &mat);
      bool bt = mat.baseTex && mat.baseTex->id, et = mat.emissiveTex && mat.emissiveTex->id;
      glBindTextureUnit(0, bt ? mat.baseTex->id : I.whiteTex);
      glBindTextureUnit(4, et ? mat.emissiveTex->id : I.whiteTex);
      vec4 baseColor = mat.baseColor;
      vec3 emissive = et || glm::length2(mat.emissive) > 0 ? mat.emissive : vec3(0);
      int baseFlag = bt ? 1 : 0, emFlag = et ? 1 : 0;
      if (b.tex && (b.texSlot < 0 || b.texSlot == pr.material)) {
        glBindTextureUnit(0, b.tex), baseFlag = 1, baseColor = vec4(1);
        if (b.texGlow > 0) baseColor = vec4(0, 0, 0, 1), glBindTextureUnit(4, b.tex), emFlag = 1, emissive = vec3(b.texGlow);
      }
      if (b.screenTex && (b.screenMat < 0 || b.screenMat == pr.material)) {
        glBindTextureUnit(0, b.screenTex), baseFlag = 1, baseColor = b.screenGlow > 0 ? vec4(vec3(0.08f), 1) : vec4(1);
        glBindTextureUnit(4, b.screenTex), emFlag = 1, emissive = vec3(b.screenGlow);
      }
      P.set("uBaseColor", baseColor);
      P.set("uMaterial", vec4(mat.metallic, mat.roughness, mat.occlusionStrength, mat.normalScale));
      P.set("uEmissive", vec4(emissive, mat.alphaCutoff));
      P.set("uTexFlags", ivec4(baseFlag, 0, 0, 0));
      P.set("uFlags", ivec4(emFlag, (int)mat.alpha, mat.unlit ? 1 : 0, 1));
      u32 first, count;
      primRange(pr, b.lod, first, count);
      glDrawElementsInstancedBaseVertex(GL_TRIANGLES, count, GL_UNSIGNED_INT, (void*)(uintptr_t)(first * 4), b.count, pr.baseVertex);
    }
  }
}

void pbrBindFrame(Renderer::Impl& I) {
  skyBindLit();   // sky light: SH + reflection cubemap (render_sky.cpp)
  glBindBufferBase(GL_UNIFORM_BUFFER, 1, I.frameUbo);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, I.lightBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, I.clusterBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, I.indexBuf);
  glBindTextureUnit(8, I.shadowTex);
  probesBind();   // reflection probes (render_probes.cpp)
  giBind();       // global illumination: its probes (render_gi.cpp)
  glBindTextureUnit(9, I.lsAtlas);
  if (I.lsTileBuf) glBindBufferBase(GL_UNIFORM_BUFFER, 9, I.lsTileBuf);
}

// ---- models ---------------------------------------------------------------------------------------------------------
void pbrDrawModels(Renderer::Impl& I, FrameCtx& f, RenderStats& st, bool transparent) {
  auto& S = *I.pbrState;
  if (S.main.empty() || !I.pbr.prog) return;
  matassets::poll();   // material assets: files changed on disk (render_material.cpp)
  Shader* Pp = retroModelProgram(I, f);   // (polishA) &I.pbr, or its RETRO variant (affine textures; render_retro.cpp)
  Shader* stdProg = Pp;
  glUseProgram(Pp->prog);
  glBindVertexArray(I.modelVao);
  pbrBindFrame(I);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, I.instBuf);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, I.jointBuf);
  if (f.motion) {   // (motion vectors: last frame's matrices)
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 24, I.prevInstBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 25, I.prevJointBuf);
  }
  auto common = [&](Shader& P) {
    P.set("uViewProj", f.VP);
    P.set("uPlanetCenter", f.planetCenter);
    P.set("uSkyColor", f.skyColor);
    P.set("uAmbient", f.rs->ambient);
    retroUniforms(P, f);   // (polishA) retro looks
  };
  common(*Pp);
  std::vector<const Renderer::Impl::Batch*> order;
  for (auto& b : S.main) order.push_back(&b);
  if (transparent) {
    std::sort(order.begin(), order.end(), [](auto a, auto b) { return a->dist > b->dist; });
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
  }
  bool culling = true;
  for (auto* b : order) {
    const Model& m = *b->model;
    bool bound = false;
    // a material asset: its own program (pbr.glsl + its surface function) and parameters; "blend" draws it see-through
    Shader* custom = b->material ? matassets::program(b->material) : nullptr;
    const matassets::Info* mi = b->material ? matassets::info(b->material) : nullptr;
    bool forceBlend = mi && mi->blend;
    for (auto& pr : m.meshes[m.nodes[b->node].mesh].prims) {
      static const PbrMaterial defMat = [] { PbrMaterial d; d.metallic = 0; d.roughness = 0.6f; return d; }();
      const PbrMaterial& mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? m.materials[pr.material] : defMat;
      if ((mat.alpha == AlphaMode::Blend || forceBlend) != transparent) continue;
      if (!bound) {
        Shader* want = custom ? custom : stdProg;
        if (want != Pp) {
          Pp = want;
          glUseProgram(Pp->prog);
          if (custom) {
            common(*custom);
            custom->set("uTime", (float)std::fmod(f.sc->time, 86400.0));
            custom->set("uCamPos", vec3(f.cam->pos));
          }
        }
        if (custom) matassets::bind(b->material, *custom, I.whiteTex);
        glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
        glVertexArrayElementBuffer(I.modelVao, m.ibo);
        Pp->set("uInstanceBase", (int)b->first);
        morphBind(m);
        bound = true;
        st.modelBatches++;
        if (!transparent) glStencilFunc(GL_ALWAYS, b->noDecals ? 1 : 0, 1);   // the decal mask (render.cpp)
      }
      morphUniforms(*Pp, m, pr);   // (polishC: the program in use, the material's own or the standard one)
      uvTransform(*Pp, &mat);      // (polishA)
      auto tex = [&](int unit, const TextureRef& t, GLuint fallback) {
        bool ok = t && t->id;
        glBindTextureUnit(unit, ok ? t->id : fallback);
        return ok ? 1 : 0;
      };
      ivec4 flags(tex(0, mat.baseTex, I.whiteTex), tex(1, mat.mrTex, I.whiteTex), tex(2, mat.normalTex, I.normalTex), tex(3, mat.occlusionTex, I.whiteTex));
      int emTex = tex(4, mat.emissiveTex, I.whiteTex);
      vec4 baseColor = mat.baseColor;
      vec3 emissive = emTex || glm::length2(mat.emissive) > 0 ? mat.emissive : vec3(0);
      if (b->tex && (b->texSlot < 0 || b->texSlot == pr.material)) {   // a texture shown instead (a picture, a render target)
        glBindTextureUnit(0, b->tex);
        flags.x = 1;
        baseColor = vec4(1);
        if (b->texGlow > 0) {   // a screen: its own light only (not lit as well)
          baseColor = vec4(0, 0, 0, 1);
          glBindTextureUnit(4, b->tex);
          emTex = 1;
          emissive = vec3(b->texGlow);
        }
      }
      if (b->screenTex && (b->screenMat < 0 || b->screenMat == pr.material)) {   // (polishA) a video screen (video.h)
        // (a glowing screen is mostly its own light: a dark base keeps the scene's light from washing it out)
        glBindTextureUnit(0, b->screenTex), flags.x = 1, baseColor = b->screenGlow > 0 ? vec4(vec3(0.08f), 1) : vec4(1);
        glBindTextureUnit(4, b->screenTex), emTex = 1, emissive = vec3(b->screenGlow);
      }
      pixelSampler(mat.nearest);   // (polishA) pixel art
      Pp->set("uBaseColor", baseColor);
      Pp->set("uMaterial", vec4(mat.metallic, mat.roughness, mat.occlusionStrength, mat.normalScale));
      Pp->set("uEmissive", vec4(emissive, mat.alphaCutoff));
      Pp->set("uTexFlags", flags);
      Pp->set("uFlags", ivec4(emTex, (int)mat.alpha, mat.unlit ? 1 : 0, mat.doubleSided ? 1 : 0));
      if (mat.doubleSided == culling) {
        culling = !mat.doubleSided;
        if (culling) glEnable(GL_CULL_FACE);
        else glDisable(GL_CULL_FACE);
      }
      u32 first, count;
      primRange(pr, b->lod, first, count);
      glDrawElementsInstancedBaseVertex(GL_TRIANGLES, count, GL_UNSIGNED_INT, (void*)(uintptr_t)(first * 4), b->count, pr.baseVertex);
      st.drawCalls++;
      st.triangles += (size_t)count / 3 * b->count;
    }
  }
  { bool all = g_pixelSamplerAll; g_pixelSamplerAll = false; pixelSampler(false); g_pixelSamplerAll = all; }   // (polishA) unbound after
  glEnable(GL_CULL_FACE);
  if (transparent) {
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
  } else glStencilFunc(GL_ALWAYS, 0, 1);
}

}  // namespace kosmos
