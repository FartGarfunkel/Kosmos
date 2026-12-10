// render_shadow_cache.cpp: sun cascades kept between frames (after DokuQuest's world_fx.cpp, whose one shadow map is
// redrawn only when the camera leaves a cell, the sun moves or time passes).
//  - Each cascade keeps its box in the frame of the planet (or flat land) under the camera, so the terrain's depth stays
//    valid while the planet turns and the camera moves: the box is re-expressed relative to the camera every frame.
//    Far cascades are made a little larger than they need to be, so the camera can travel or turn a while inside them.
//  - Terrain depth is drawn into a static layer per cascade, again only when the box must move, the sun has moved
//    (0.1 degrees in the planet's frame), or the terrain chunks casting into it changed (LOD, edits). Each update copies
//    it into the cascade and draws the moving casters (models, grids, props, scatter) over it.
//  - Updates are staggered: cascade 0 every frame, 1 every 2nd, 2 and 3 every 4th (on different frames).
// Views get their own maps (the first two views; any further view, e.g. a thumbnail, draws uncached into a shared one).
#include "render_impl.h"
#include "render_terrain.h"

namespace kosmos {

namespace {
struct CascadeCache {
  bool valid = false;
  u64 anchor = 0;
  dvec3 centre{0};           // box centre in the anchor's frame (relative to its origin)
  dvec3 lx{1, 0, 0}, ly{0, 1, 0}, lz{0, 0, 1};   // light basis in the anchor's frame
  double r = 0, texel = 0;
  u64 terrainHash = 0;
  int res = 0;
};
struct ViewShadows {
  const ViewTarget* vt = nullptr;
  u64 lastUse = 0, frame = 0;
  int res = 0;
  GLuint finalTex = 0, staticTex = 0, finalFbo[SHADOW_CASCADES] = {}, staticFbo[SHADOW_CASCADES] = {};
  CascadeCache c[SHADOW_CASCADES];
};
constexpr int MAX_CACHED_VIEWS = 2;
struct Cache {
  ViewShadows views[MAX_CACHED_VIEWS];
  ViewShadows shared;        // uncached views
  u64 renders = 0;
  int stats[3] = {};         // last view: cascades skipped, dynamic-only, full
  u64 why[4] = {};           // full redraws since start: new/anchor/size, sun moved, box moved, terrain changed
};
Cache& cache() {
  static Cache c;
  return c;
}

void makeArray(GLuint& tex, GLuint* fbos, int res) {
  if (tex) glDeleteTextures(1, &tex);
  glDeleteFramebuffers(SHADOW_CASCADES, fbos);
  glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &tex);
  glTextureStorage3D(tex, 1, GL_DEPTH_COMPONENT32F, res, res, SHADOW_CASCADES);
  glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTextureParameteri(tex, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
  glTextureParameteri(tex, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
  glCreateFramebuffers(SHADOW_CASCADES, fbos);
  for (int c = 0; c < SHADOW_CASCADES; c++) {
    glNamedFramebufferTextureLayer(fbos[c], GL_DEPTH_ATTACHMENT, tex, 0, c);
    glNamedFramebufferDrawBuffer(fbos[c], GL_NONE);
  }
}
void freeView(ViewShadows& v) {
  GLuint t[2] = {v.finalTex, v.staticTex};
  glDeleteTextures(2, t);
  glDeleteFramebuffers(SHADOW_CASCADES, v.finalFbo);
  glDeleteFramebuffers(SHADOW_CASCADES, v.staticFbo);
  v = ViewShadows{};
}

// the cascade's matrix and culling sphere, relative to this frame's camera
void apply(FrameCtx& f, int c, const CascadeCache& C) {
  vec3 X = vec3(f.shadowQ * C.lx), Y = vec3(f.shadowQ * C.ly), Z = vec3(f.shadowQ * C.lz);
  vec3 cr = vec3(f.shadowO + f.shadowQ * C.centre - f.cam->pos);
  float r = (float)C.r;
  vec3 eye = cr + Z * r;
  mat4 Lv(1);
  for (int i = 0; i < 3; i++) Lv[i][0] = X[i], Lv[i][1] = Y[i], Lv[i][2] = Z[i];
  Lv[3] = vec4(-glm::dot(X, eye), -glm::dot(Y, eye), -glm::dot(Z, eye), 1);
  f.shadowVP[c] = glm::ortho(-r, r, -r, r, 0.0f, 2 * r) * Lv;
  f.cascadeCenter[c] = vec4(cr, r);
  f.texel[c] = (float)C.texel;
}
}  // namespace

// Decide this view's cascades: plan[c] 0 = keep last frame's map, 1 = copy terrain depth + draw moving casters,
// 2 = terrain depth again too. Replaces f's cascade matrices with the kept boxes. Returns the targets to draw into.
ShadowTargets shadowCacheBegin(Renderer::Impl& I, FrameCtx& f, int plan[SHADOW_CASCADES]) {
  Cache& K = cache();
  const RenderSettings& rs = *f.rs;
  int res = rs.shadowRes;
  K.renders++;
  // this view's maps (a free or stale slot; else the shared, uncached ones)
  ViewShadows* v = nullptr;
  for (auto& s : K.views)
    if (s.vt == f.vt) v = &s;
  if (!v)
    for (auto& s : K.views)
      if (!s.vt || s.lastUse + 240 < K.renders) {
        if (s.vt) freeView(s);
        v = &s;
        v->vt = f.vt;
        break;
      }
  bool cached = v && terrainGfx().shadowCache;
  if (!v) v = &K.shared;
  v->lastUse = K.renders;
  v->frame++;
  if (v->res != res || !v->finalTex) {
    makeArray(v->finalTex, v->finalFbo, res);
    if (v != &K.shared) makeArray(v->staticTex, v->staticFbo, res);
    v->res = res;
    for (auto& c : v->c) c.valid = false;
  }
  I.shadowTex = v->finalTex;   // what pbrBindFrame binds for this view
  ShadowTargets T;
  T.cached = cached;
  T.finalTex = v->finalTex;
  T.staticTex = v->staticTex;
  for (int c = 0; c < SHADOW_CASCADES; c++) T.finalFbo[c] = v->finalFbo[c], T.staticFbo[c] = v->staticFbo[c];
  K.stats[0] = K.stats[1] = K.stats[2] = 0;
  for (int c = 0; c < SHADOW_CASCADES; c++) {
    if (!cached || !f.shadowsOn) {
      plan[c] = 2;
      if (v != &K.shared) v->c[c].valid = false;
      continue;
    }
    CascadeCache& C = v->c[c];
    const dvec3 lz = f.lightL[2];
    dvec3 want = f.cascadeL[c];
    double r = f.cascadeR[c];
    bool fresh = !C.valid || C.anchor != f.shadowAnchor || C.res != res;
    if (fresh) K.why[0]++;
    else if (glm::dot(C.lz, lz) < std::cos(glm::radians(0.1))) fresh = true, K.why[1]++;
    else {   // does the box the view needs now still fit in the kept one?
      dvec3 d = want - C.centre;
      double m = C.r - r;
      fresh = std::abs(glm::dot(d, C.lx)) > m || std::abs(glm::dot(d, C.ly)) > m || std::abs(glm::dot(d, C.lz)) > m;
      if (fresh) K.why[2]++;
    }
    if (fresh) {
      double R = std::ceil(r * (c == 0 ? 1.06 : 1.2) * 16.0) / 16.0;   // room to move (far cascades more) before redrawing
      C.valid = true;
      C.anchor = f.shadowAnchor;
      C.res = res;
      C.lx = f.lightL[0], C.ly = f.lightL[1], C.lz = lz;
      C.r = R;
      C.texel = 2 * R / res;
      dvec3 ls(glm::dot(want, C.lx), glm::dot(want, C.ly), glm::dot(want, C.lz));
      ls.x = std::floor(ls.x / C.texel) * C.texel;
      ls.y = std::floor(ls.y / C.texel) * C.texel;
      C.centre = C.lx * ls.x + C.ly * ls.y + C.lz * ls.z;
    }
    apply(f, c, C);
    // the terrain chunks casting into it (a new LOD node or an edit draws its depth again)
    u64 h = c < rs.terrainShadowCascades ? terrainShadowHash([&](vec3 p, float rad) { return shadowCaster(f, c, p, rad); }) : 0;
    if (h != C.terrainHash && !fresh) fresh = true, K.why[3]++;
    C.terrainHash = h;
    static const int period[SHADOW_CASCADES] = {1, 2, 4, 4}, phase[SHADOW_CASCADES] = {0, 0, 1, 3};
    bool due = (int)(v->frame % period[c]) == phase[c];
    plan[c] = fresh ? 2 : due ? 1 : 0;
    K.stats[plan[c]]++;
  }
  return T;
}

void shadowCacheInvalidate() {
  for (auto& v : cache().views)
    for (auto& c : v.c) c.valid = false;
}

void shadowCacheShutdown(Renderer::Impl& I) {
  Cache& K = cache();
  for (auto& v : K.views) freeView(v);
  freeView(K.shared);
  I.shadowTex = 0;
}

json shadowCacheStats() {
  Cache& K = cache();
  return json{{"skipped", K.stats[0]}, {"dynamicOnly", K.stats[1]}, {"full", K.stats[2]},
              {"fullSince", {{"new", K.why[0]}, {"sun", K.why[1]}, {"box", K.why[2]}, {"terrain", K.why[3]}}}};
}

}  // namespace kosmos
