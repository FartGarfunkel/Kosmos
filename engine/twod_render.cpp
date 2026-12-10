// twod_render.cpp: the 2D view pass. Added to every view with Renderer::addViewPass, so it runs after the 3D image is
// tonemapped: sprites and tilemap chunks draw into the final colour, depth-tested against the 3D depth.
//  - Once per frame: gather sprites (world quads, sort keys), tilemaps (chunk buffers rebuilt when their tiles or a
//    neighbour's autotile changed) and 2D lights (Light2D + glowing tiles).
//  - Per view: clear the background (Camera2D colour) where nothing was drawn, cull, sort by (layer, order, y, z,
//    texture), upload one instance buffer, draw consecutive sprites that share textures as one instanced draw and each
//    visible chunk as one instanced draw; then the overlay lines (editor tools, physics debug).
#include <glad/gl.h>

#include <algorithm>

#include "app.h"
#include "render_impl.h"
#include "twod.h"

namespace kosmos {

namespace {

using glm::uvec2;

struct SpriteInst {   // 84 bytes, shaders/sprite.glsl locations 0..5
  vec3 origin, axisX, axisY;
  vec4 uv, color, params;
};
static_assert(sizeof(SpriteInst) == 84);

struct GSprite {      // a sprite gathered this frame (world space)
  dvec3 corner;
  vec3 ax, ay;
  vec4 uv, color, params;
  float parallax;
  int layer, order;
  float ySortKey, z;
  u32 tex, nrm, sampler;
  u32 entity;
};
struct GChunk {
  Tilemap* map;
  Tilemap::Chunk* chunk;
  dvec3 corner;
  vec3 cx, cy;        // one cell
  int layer, order;
  float z;
  u32 tex, nrm, sampler;
  u32 entity;
};
struct GLight {
  dvec3 pos;
  vec3 color;
  float radius, falloff, height;
  bool shadows = false;
  float softness = 0, strength = 0;
};
struct Item {         // a sprite or a chunk in the view's draw order
  int layer, order;
  float ySortKey, z;
  u32 tex;
  u32 entity;
  int kind;           // 0 sprite, 1 chunk
  int index;
};
struct LineV {
  vec3 p;
  vec4 c;
};
struct LightUbo {
  vec4 pos[128], col[128];
  vec4 ambient, dirDir, dirCol;
  vec4 shadow[128];   // x shadow map row (-1: none), y softness, z strength
  vec4 shadowInfo;    // x rows, y 1 / width
};

struct R2D {
  bool ready = false;
  Shader sprite{"sprite"}, tile{"sprite", "TILE"}, lines{"sprite", "LINES"};
  GLuint spriteVao = 0, tileVao = 0, lineVao = 0;
  GLuint instBuf = 0, lineBuf = 0, lightUbo = 0;
  size_t instCap = 0, lineCap = 0;
  GLuint samplers[2] = {};
  std::unordered_map<const ViewTarget*, GLuint> fbos;
  double nextPoll = 0;
  // gathered once per frame
  u64 gatherFrame = ~0ULL;
  std::vector<GSprite> sprites;
  std::vector<GChunk> chunks;
  std::vector<GLight> lights;
  vec3 ambient{1};
  bool hasDir = false;
  vec3 dirColor{0};
  vec2 dirTravel{0, -1};
  float dirHeight = 1;
  // overlay lines: added (line2D) until a frame's first 2D pass takes them (drawLAB/drawLCol) for all its views
  std::vector<std::pair<dvec3, dvec3>> lineAB, drawLAB;
  std::vector<vec4> lineCol, drawLCol;
  // GPU time: timestamp pairs, read 4 frames later
  GLuint stamps[4][2] = {};
  bool pending[4] = {};
  int stampIdx = 0;
  Render2DStats stats;
};
R2D& R() {
  static R2D r;
  return r;
}
const int k2dSetReg = (addShaderSet([](std::vector<Shader*>& out) {   // (polish B: start-up compile and count, render.cpp)
  for (Shader* s : {&R().sprite, &R().tile, &R().lines}) out.push_back(s);
}), 0);

vec3 srgbToLinear(vec3 c) { return glm::pow(glm::max(c, vec3(0)), vec3(2.2f)); }

void initGl(R2D& r) {
  r.ready = true;
  std::string log;
  for (Shader* s : {&r.sprite, &r.tile, &r.lines})
    if (!compileShader(*s, log)) KERR("2D shaders: %s", log.c_str());
  glCreateVertexArrays(1, &r.spriteVao);
  const int locs[6] = {3, 3, 3, 4, 4, 4};
  int off = 0;
  for (int i = 0; i < 6; i++) {
    glEnableVertexArrayAttrib(r.spriteVao, i);
    glVertexArrayAttribFormat(r.spriteVao, i, locs[i], GL_FLOAT, GL_FALSE, off);
    glVertexArrayAttribBinding(r.spriteVao, i, 0);
    off += locs[i] * 4;
  }
  glVertexArrayBindingDivisor(r.spriteVao, 0, 1);
  glCreateVertexArrays(1, &r.tileVao);
  glEnableVertexArrayAttrib(r.tileVao, 0);
  glVertexArrayAttribIFormat(r.tileVao, 0, 2, GL_UNSIGNED_INT, 0);
  glVertexArrayAttribBinding(r.tileVao, 0, 0);
  glVertexArrayBindingDivisor(r.tileVao, 0, 1);
  glCreateVertexArrays(1, &r.lineVao);
  glEnableVertexArrayAttrib(r.lineVao, 0);
  glVertexArrayAttribFormat(r.lineVao, 0, 3, GL_FLOAT, GL_FALSE, 0);
  glVertexArrayAttribBinding(r.lineVao, 0, 0);
  glEnableVertexArrayAttrib(r.lineVao, 1);
  glVertexArrayAttribFormat(r.lineVao, 1, 4, GL_FLOAT, GL_FALSE, 12);
  glVertexArrayAttribBinding(r.lineVao, 1, 0);
  glCreateBuffers(1, &r.lightUbo);
  glNamedBufferStorage(r.lightUbo, sizeof(LightUbo), nullptr, GL_DYNAMIC_STORAGE_BIT);
  glCreateSamplers(2, r.samplers);
  for (int i = 0; i < 2; i++) {
    GLint f = i == 0 ? GL_NEAREST : GL_LINEAR;
    glSamplerParameteri(r.samplers[i], GL_TEXTURE_MIN_FILTER, f);
    glSamplerParameteri(r.samplers[i], GL_TEXTURE_MAG_FILTER, f);
    glSamplerParameteri(r.samplers[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(r.samplers[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  for (auto& s : r.stamps) glCreateQueries(GL_TIMESTAMP, 2, s);
}

void pollShaders(R2D& r) {
  double t = nowSeconds();
  if (t < r.nextPoll) return;
  r.nextPoll = t + 0.3;
  for (Shader* s : {&r.sprite, &r.tile, &r.lines})
    for (size_t i = 0; i < s->files.size() && i < s->mtimes.size(); i++)
      if (fileMTime(s->files[i]) != s->mtimes[i]) {
        std::string log;
        if (compileShader(*s, log)) KLOG("shader %s%s%s reloaded", s->name.c_str(), s->defs.empty() ? "" : ":", s->defs.c_str());
        else KERR("%s", log.c_str());
        break;
      }
}

// ---- tile chunks: instance data with autotile variants -------------------------------------------------------------
void rebuildChunk(Tilemap& tm, Tilemap::Chunk& ch, const Tileset& ts) {
  const int N = Tilemap::CHUNK;
  std::vector<uvec2> inst;
  inst.reserve(ch.count);
  ch.glow.clear();
  auto at = [&](int lx, int ly) -> u16 {
    if (lx >= 0 && ly >= 0 && lx < N && ly < N) return ch.t[ly * N + lx];
    return tm.get(ch.c.x * N + lx, ch.c.y * N + ly);
  };
  const auto& order = blobOrder();
  for (int ly = 0; ly < N; ly++)
    for (int lx = 0; lx < N; lx++) {
      u16 id = ch.t[ly * N + lx];
      if (!id) continue;
      const TileDef* d = ts.tile(id);
      int frame = d ? d->frame : 0;
      u32 flags = 0;
      if (d && d->autotile != Autotile::None) {
        auto same = [&](u16 n) {
          if (!n) return false;
          if (n == id || std::find(d->connects.begin(), d->connects.end(), n) != d->connects.end()) return true;
          if (d->connectSolid)
            if (const TileDef* o = ts.tile(n)) return o->solid;
          return false;
        };
        bool nN = same(at(lx, ly + 1)), nE = same(at(lx + 1, ly)), nS = same(at(lx, ly - 1)), nW = same(at(lx - 1, ly));
        if (d->autotile == Autotile::Cardinal && d->frames.size() >= 16) {
          frame = d->frames[(nN ? 1 : 0) | (nE ? 2 : 0) | (nS ? 4 : 0) | (nW ? 8 : 0)];
        } else if (d->autotile == Autotile::Blob && d->frames.size() >= 47) {
          int m = (nN ? 1 : 0) | (nE ? 4 : 0) | (nS ? 16 : 0) | (nW ? 64 : 0);
          if (nN && nE && same(at(lx + 1, ly + 1))) m |= 2;
          if (nS && nE && same(at(lx + 1, ly - 1))) m |= 8;
          if (nS && nW && same(at(lx - 1, ly - 1))) m |= 32;
          if (nN && nW && same(at(lx - 1, ly + 1))) m |= 128;
          auto it = std::lower_bound(order.begin(), order.end(), (u8)m);
          frame = d->frames[it - order.begin()];
        }
      }
      if (d && d->light.r + d->light.g + d->light.b > 0) {
        flags |= 1;
        ch.glow.push_back((u16)(ly * N + lx));
      }
      inst.push_back(uvec2((u32)lx | (u32)ly << 8 | flags << 16, (u32)std::max(frame, 0)));
    }
  if (inst.size() > ch.gpuCap || !ch.gpuBuf) {
    if (ch.gpuBuf) glDeleteBuffers(1, &ch.gpuBuf);
    ch.gpuCap = std::max<u32>((u32)inst.size(), 64);
    glCreateBuffers(1, &ch.gpuBuf);
    glNamedBufferStorage(ch.gpuBuf, ch.gpuCap * sizeof(uvec2), nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  if (!inst.empty()) glNamedBufferSubData(ch.gpuBuf, 0, inst.size() * sizeof(uvec2), inst.data());
  ch.gpuCount = (u32)inst.size();
  ch.gpuRev = ch.visRev;
  ch.gpuSet = ts.version;
}

// ---- gather (once per frame) ----------------------------------------------------------------------------------------
void gather(R2D& r) {
  Engine& en = engine();
  Scene& sc = en.scene;
  r.sprites.clear();
  r.chunks.clear();
  r.lights.clear();
  r.ambient = vec3(0);
  bool anyAmbient = false;
  r.hasDir = false;
  r.stats.sprites = 0;
  r.stats.chunks = 0;
  r.stats.chunkUploads = 0;
  float t = (float)std::fmod(sc.time, 1000.0);
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    Sprite* s = e->get<Sprite>();
    Tilemap* tm = e->get<Tilemap>();
    Light2D* l = e->get<Light2D>();
    if (!s && !tm && !l) continue;
    WorldXf xf = sc.world(e.get());
    if (s) {
      r.stats.sprites++;
      GSprite g;
      if (spriteQuad(sc, *e, *s, g.corner, g.ax, g.ay, &g.uv, &xf)) {
        const Texture* tex = s->atlas ? s->atlas->tex.get() : s->tex.get();
        g.color = vec4(srgbToLinear(s->color), s->alpha);
        g.params = vec4(s->lit ? 1.f : 0.f, s->emissive, std::max(s->repeatX, 0.001f), std::max(s->repeatY, 0.001f));
        g.parallax = s->parallax;
        g.layer = s->layer, g.order = s->order;
        g.ySortKey = s->ySort ? -(float)xf.pos.y : 0.0f;
        g.z = (float)xf.pos.z;
        g.tex = tex->id;
        g.nrm = s->nrm && s->nrm->state.load() == AssetState::Ready ? s->nrm->id : 0;
        g.sampler = (u32)s->filter;
        g.entity = id;
        r.sprites.push_back(g);
      }
    }
    if (tm) {
      if (!tm->ts || tm->ts->path != tm->tileset) tm->resolve();
      const Tileset* ts = tm->ts.get();
      if (ts && ts->tex && ts->tex->state.load() == AssetState::Ready) {
        double cs = tm->cellSize;
        for (auto& [k, ch] : tm->chunks) {
          if (!ch.count) continue;
          r.stats.chunks++;
          if (ch.gpuRev != ch.visRev || ch.gpuSet != ts->version || !ch.gpuBuf) {
            rebuildChunk(*tm, ch, *ts);
            r.stats.chunkUploads++;
          }
          GChunk g;
          g.map = tm;
          g.chunk = &ch;
          g.corner = xf.toWorld(dvec3(ch.c.x * Tilemap::CHUNK * cs, ch.c.y * Tilemap::CHUNK * cs, 0));
          g.cx = vec3(xf.rot * dvec3(cs, 0, 0));
          g.cy = vec3(xf.rot * dvec3(0, cs, 0));
          g.layer = tm->layer, g.order = tm->order;
          g.z = (float)xf.pos.z;
          g.tex = ts->tex->id;
          g.nrm = ts->normalTex && ts->normalTex->state.load() == AssetState::Ready ? ts->normalTex->id : 0;
          g.sampler = 0;
          g.entity = id;
          r.chunks.push_back(g);
          for (u16 cell : ch.glow) {   // glowing tiles are point lights
            const TileDef* d = ts->tile(ch.t[cell]);
            if (!d) continue;
            ivec2 c = ch.c * Tilemap::CHUNK + ivec2(cell % Tilemap::CHUNK, cell / Tilemap::CHUNK);
            r.lights.push_back({xf.toWorld(dvec3((c.x + 0.5) * cs, (c.y + 0.5) * cs, 0)), srgbToLinear(vec3(d->light)), (float)(d->light.a * cs), 1.4f, 1.0f});
          }
        }
      }
    }
    if (l) {
      vec3 col = srgbToLinear(l->color) * l->intensity;
      if (l->flicker) col *= 0.82f + 0.18f * (0.5f + 0.5f * std::sin(t * 13.0f + id * 1.7f) * std::sin(t * 7.3f + id));
      if (l->type == Light2DType::Ambient) {
        r.ambient += col;
        anyAmbient = true;
      } else if (l->type == Light2DType::Directional) {
        if (!r.hasDir) {
          r.hasDir = true;
          r.dirColor = col;
          r.dirTravel = vec2(std::cos(l->angle), std::sin(l->angle));
          r.dirHeight = l->height;
        }
      } else r.lights.push_back({xf.pos, col, l->radius, l->falloff, l->height, l->shadows, l->shadowSoftness, l->shadowStrength});
    }
  }
  if (!anyAmbient) r.ambient = vec3(1);   // no ambient light: art at full brightness, lights add on top
  bool anyShadows = false;
  for (auto& L : r.lights) anyShadows |= L.shadows;
  if (anyShadows) shadow2d::gather(sc);   // occluder edges (twod_shadow.cpp)
}

// the Camera2D whose background this view shows (null: none)
const Camera2D* viewCamera2D(const Camera* cam) {
  Engine& en = engine();
  int player = -1;
  for (size_t i = 0; i < en.players.size(); i++)
    if (&en.players[i].cam == cam) player = (int)i;
  bool editor = cam == &en.editorCam;
  if (!editor && player < 0) return nullptr;
  const Camera2D* best = nullptr;
  for (auto& [id, e] : en.scene.entities())
    if (Camera2D* c = e->get<Camera2D>(); c && e->enabled) {
      if (editor || c->player == player)
        if (!best || id < best->entity->id) best = c;
    }
  return best;
}

// ---- the pass -------------------------------------------------------------------------------------------------------
void pass2D(const ViewPass& v) {
  R2D& r = R();
  Engine& en = engine();
  if (!r.ready) initGl(r);
  pollShaders(r);
  if (r.gatherFrame != en.frame) {
    r.gatherFrame = en.frame;
    // (polishC) the lines added since the last frame's pass: the editor adds its 2D overlays in its UI, which runs
    // before the update hooks, so clearing them in a hook dropped them before every render
    r.drawLAB.swap(r.lineAB);
    r.drawLCol.swap(r.lineCol);
    r.lineAB.clear();
    r.lineCol.clear();
    double c0 = nowSeconds();
    gather(r);
    r.stats.cpuMs = (nowSeconds() - c0) * 1000;
  }
  const Camera2D* cam2d = viewCamera2D(v.cam);
  bool bg = cam2d && cam2d->clearBackground;
  bool editor2D = v.cam == &en.editorCam && editor2DMode();
  if (r.sprites.empty() && r.chunks.empty() && r.drawLAB.empty() && !bg && !editor2D) return;
  if (!r.sprite.prog || !r.tile.prog || !r.lines.prog) return;
  double c0 = nowSeconds();

  // GPU time (timestamps work inside the renderer's own elapsed-time query)
  int si = r.stampIdx;
  r.stampIdx = (si + 1) % 4;
  if (r.pending[si]) {
    GLint avail = 0;
    glGetQueryObjectiv(r.stamps[si][1], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (avail) {
      GLuint64 a = 0, b = 0;
      glGetQueryObjectui64v(r.stamps[si][0], GL_QUERY_RESULT, &a);
      glGetQueryObjectui64v(r.stamps[si][1], GL_QUERY_RESULT, &b);
      r.stats.gpuMs = (b - a) / 1e6;
      r.pending[si] = false;
    }
  }
  bool stamp = !r.pending[si];
  if (stamp) glQueryCounter(r.stamps[si][0], GL_TIMESTAMP);

  ViewTarget& vt = *v.vt;
  GLuint& fbo = r.fbos[&vt];
  if (!fbo) glCreateFramebuffers(1, &fbo);
  glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, vt.outTex, 0);   // (re-attached: view textures get re-made on resize)
  glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, vt.depth, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  glDisable(GL_CULL_FACE);
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_FALSE);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  const Camera& cam = *v.cam;
  dvec3 cp = cam.pos;
  auto rel = [&](dvec3 w, float parallax) {
    dvec3 d = w - cp;
    if (parallax != 1.0f) d.x += cp.x * (1.0 - parallax), d.y += cp.y * (1.0 - parallax);
    return vec3(d);
  };
  auto uploadLines = [&](const std::vector<LineV>& lv) {
    size_t bytes = lv.size() * sizeof(LineV);
    if (bytes > r.lineCap) {
      if (r.lineBuf) glDeleteBuffers(1, &r.lineBuf);
      r.lineCap = std::max<size_t>(bytes * 2, 1 << 14);
      glCreateBuffers(1, &r.lineBuf);
      glNamedBufferStorage(r.lineBuf, r.lineCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(r.lineBuf, 0, bytes, lv.data());
    glVertexArrayVertexBuffer(r.lineVao, 0, r.lineBuf, 0, sizeof(LineV));
  };

  // background: only where neither 3D nor anything else was drawn (depth still 0)
  if (bg || (editor2D && !cam2d)) {
    vec3 c = cam2d ? cam2d->background : vec3(0.16f, 0.17f, 0.2f);
    std::vector<LineV> tri = {{vec3(-1, -1, 0), vec4(c, 1)}, {vec3(3, -1, 0), vec4(c, 1)}, {vec3(-1, 3, 0), vec4(c, 1)}};
    uploadLines(tri);
    glUseProgram(r.lines.prog);
    r.lines.set("uViewProj", mat4(1));
    glBindVertexArray(r.lineVao);
    glDepthFunc(GL_EQUAL);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEnable(GL_BLEND);
  }
  glDepthFunc(GL_GEQUAL);

  // cull + sort
  Frustum fr;
  fr.from(v.viewProj);
  std::vector<Item> items;
  items.reserve(r.sprites.size() + r.chunks.size());
  for (size_t i = 0; i < r.sprites.size(); i++) {
    const GSprite& g = r.sprites[i];
    vec3 c = rel(g.corner, g.parallax) + (g.ax + g.ay) * 0.5f;
    if (!fr.sphere(c, glm::length(g.ax + g.ay) * 0.5f + 0.01f)) continue;
    items.push_back({g.layer, g.order, g.ySortKey, g.z, g.tex, g.entity, 0, (int)i});
  }
  int tilesDrawn = 0;
  for (size_t i = 0; i < r.chunks.size(); i++) {
    const GChunk& g = r.chunks[i];
    vec3 ext = (g.cx + g.cy) * (float)Tilemap::CHUNK;
    vec3 c = rel(g.corner, g.map->parallax) + ext * 0.5f;
    if (!fr.sphere(c, glm::length(ext) * 0.5f)) continue;
    items.push_back({g.layer, g.order, 0.0f, g.z, g.tex, g.entity, 1, (int)i});
  }
  std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
    if (a.layer != b.layer) return a.layer < b.layer;
    if (a.order != b.order) return a.order < b.order;
    if (a.ySortKey != b.ySortKey) return a.ySortKey < b.ySortKey;
    if (a.z != b.z) return a.z < b.z;
    if (a.kind != b.kind) return a.kind > b.kind;   // tilemaps under sprites at the same depth
    if (a.tex != b.tex) return a.tex < b.tex;
    return a.entity < b.entity;
  });

  // lights in view: nearest the view first
  {
    LightUbo lu{};
    vec3 centre = vec3(0);
    std::vector<std::pair<float, int>> cand;
    for (size_t i = 0; i < r.lights.size(); i++) {
      vec3 p = rel(r.lights[i].pos, 1);
      if (!fr.sphere(p, r.lights[i].radius)) continue;
      cand.push_back({glm::length(vec2(p - centre)), (int)i});
    }
    std::sort(cand.begin(), cand.end());
    int n = std::min<int>((int)cand.size(), 128);
    // shadows: the nearest shadowed lights get a row of the polar shadow map each (twod_shadow.cpp)
    std::vector<std::pair<dvec2, float>> sl;
    std::vector<int> slk, rows;
    for (int k = 0; k < n && (int)sl.size() < shadow2d::MAX_ROWS; k++)
      if (const GLight& L = r.lights[cand[k].second]; L.shadows) {
        sl.push_back({dvec2(L.pos), std::max(L.radius, 0.01f)});
        slk.push_back(k);
      }
    u32 shadowTex = sl.empty() ? 0 : shadow2d::render(sl, rows);
    for (int k = 0; k < n; k++) lu.shadow[k] = vec4(-1, 0, 0, 0);
    if (shadowTex)
      for (size_t i = 0; i < sl.size(); i++)
        if (rows[i] >= 0) {
          const GLight& L = r.lights[cand[slk[i]].second];
          lu.shadow[slk[i]] = vec4((float)rows[i], L.softness, L.strength, 0);
        }
    lu.shadowInfo = vec4((float)shadow2d::MAX_ROWS, 1.0f / 1024.0f, 0, 0);
    r.stats.shadowLights = 0;
    for (int row : rows) r.stats.shadowLights += row >= 0 && shadowTex ? 1 : 0;
    r.stats.occluderEdges = sl.empty() ? 0 : shadow2d::edgeCount();
    glBindTextureUnit(2, shadowTex);
    for (int k = 0; k < n; k++) {
      const GLight& L = r.lights[cand[k].second];
      vec3 p = rel(L.pos, 1);
      lu.pos[k] = vec4(p.x, p.y, L.height, std::max(L.radius, 0.01f));
      lu.col[k] = vec4(L.color, L.falloff);
    }
    lu.ambient = vec4(r.ambient, (float)n);
    lu.dirDir = vec4(r.dirTravel, r.dirHeight, r.hasDir ? 1.f : 0.f);
    lu.dirCol = vec4(r.dirColor, 0);
    glNamedBufferSubData(r.lightUbo, 0, sizeof lu, &lu);
    glBindBufferBase(GL_UNIFORM_BUFFER, 5, r.lightUbo);
    r.stats.lights = n;
  }

  // sprite instances in draw order
  std::vector<SpriteInst> inst;
  inst.reserve(items.size());
  for (auto& it : items)
    if (it.kind == 0) {
      const GSprite& g = r.sprites[it.index];
      inst.push_back({rel(g.corner, g.parallax), g.ax, g.ay, g.uv, g.color, g.params});
    }
  if (!inst.empty()) {
    size_t bytes = inst.size() * sizeof(SpriteInst);
    if (bytes > r.instCap) {
      if (r.instBuf) glDeleteBuffers(1, &r.instBuf);
      r.instCap = std::max<size_t>(bytes * 3 / 2, 1 << 16);
      glCreateBuffers(1, &r.instBuf);
      glNamedBufferStorage(r.instBuf, r.instCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(r.instBuf, 0, bytes, inst.data());
    glVertexArrayVertexBuffer(r.spriteVao, 0, r.instBuf, 0, sizeof(SpriteInst));
  }
  r.sprite.set("uViewProj", v.viewProj);
  r.tile.set("uViewProj", v.viewProj);
  int batches = 0, spritesDrawn = 0, chunksDrawn = 0;
  u32 boundTex = ~0u, boundNrm = ~0u, boundSampler = ~0u;
  auto bind = [&](u32 tex, u32 nrm, u32 sampler, Shader& S) {
    if (tex != boundTex) glBindTextureUnit(0, tex), boundTex = tex;
    if (nrm != boundNrm) {
      if (nrm) glBindTextureUnit(1, nrm);
      boundNrm = nrm;
    }
    if (sampler != boundSampler) {
      glBindSampler(0, r.samplers[sampler]);
      glBindSampler(1, r.samplers[sampler]);
      boundSampler = sampler;
    }
    S.set("uHasNormal", nrm ? 1 : 0);
  };
  int instAt = 0;
  for (size_t i = 0; i < items.size();) {
    const Item& it = items[i];
    if (it.kind == 0) {
      const GSprite& g0 = r.sprites[it.index];
      size_t j = i + 1;
      while (j < items.size() && items[j].kind == 0) {
        const GSprite& g = r.sprites[items[j].index];
        if (g.tex != g0.tex || g.nrm != g0.nrm || g.sampler != g0.sampler) break;
        j++;
      }
      int n = (int)(j - i);
      glUseProgram(r.sprite.prog);
      glBindVertexArray(r.spriteVao);
      bind(g0.tex, g0.nrm, g0.sampler, r.sprite);
      glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, n, (GLuint)instAt);
      instAt += n;
      spritesDrawn += n;
      batches++;
      i = j;
    } else {
      const GChunk& g = r.chunks[it.index];
      const Tileset& ts = *g.map->ts;
      glUseProgram(r.tile.prog);
      glBindVertexArray(r.tileVao);
      bind(g.tex, g.nrm, g.sampler, r.tile);
      ivec2 tsz = ts.tex->size;
      int cols = std::max(1, tsz.x / std::max(1, ts.tileSize.x));
      r.tile.set("uOrigin", rel(g.corner, g.map->parallax));
      r.tile.set("uCellX", g.cx);
      r.tile.set("uCellY", g.cy);
      r.tile.set("uColumns", cols);
      r.tile.set("uTileUV", vec2(ts.tileSize) / vec2(tsz));
      r.tile.set("uTint", vec4(srgbToLinear(g.map->color), g.map->alpha));
      r.tile.set("uLit", g.map->lit ? 1.0f : 0.0f);
      glVertexArrayVertexBuffer(r.tileVao, 0, g.chunk->gpuBuf, 0, sizeof(uvec2));
      glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)g.chunk->gpuCount);
      tilesDrawn += (int)g.chunk->gpuCount;
      chunksDrawn++;
      batches++;
      i++;
    }
  }
  glBindSampler(0, 0);
  glBindSampler(1, 0);

  // overlay lines, on top of everything
  if (!r.drawLAB.empty()) {
    std::vector<LineV> lv;
    lv.reserve(r.drawLAB.size() * 2);
    for (size_t i = 0; i < r.drawLAB.size(); i++) {
      lv.push_back({vec3(r.drawLAB[i].first - cp), r.drawLCol[i]});
      lv.push_back({vec3(r.drawLAB[i].second - cp), r.drawLCol[i]});
    }
    uploadLines(lv);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(r.lines.prog);
    r.lines.set("uViewProj", v.viewProj);
    glBindVertexArray(r.lineVao);
    glDrawArrays(GL_LINES, 0, (GLsizei)lv.size());
  }
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glBindVertexArray(0);
  if (stamp) {
    glQueryCounter(r.stamps[si][1], GL_TIMESTAMP);
    r.pending[si] = true;
  }
  r.stats.spritesDrawn = spritesDrawn;
  r.stats.chunksDrawn = chunksDrawn;
  r.stats.tilesDrawn = tilesDrawn;
  r.stats.batches = batches;
  r.stats.cpuMs += (nowSeconds() - c0) * 1000;
}

}  // namespace

const Render2DStats& render2DStats() { return R().stats; }

void line2D(dvec3 a, dvec3 b, vec4 color) {
  if (R().lineAB.size() > 1000000) return;   // (no 2D pass for a long time: no views)
  R().lineAB.push_back({a, b});
  R().lineCol.push_back(color);
}
void rect2D(dvec3 c, vec2 h, double angle, vec4 color) {
  dvec3 ax(std::cos(angle) * h.x, std::sin(angle) * h.x, 0), ay(-std::sin(angle) * h.y, std::cos(angle) * h.y, 0);
  dvec3 p[4] = {c - ax - ay, c + ax - ay, c + ax + ay, c - ax + ay};
  for (int i = 0; i < 4; i++) line2D(p[i], p[(i + 1) % 4], color);
}

void releaseGpuBuffer(u32 buf) {
  if (buf && assetsGlAlive()) glDeleteBuffers(1, &buf);
}

void registerTwoDRender() {
  renderer().addViewPass(pass2D);
  // (overlay lines: taken by the next frame's first 2D pass, see pass2D)
}

}  // namespace kosmos
