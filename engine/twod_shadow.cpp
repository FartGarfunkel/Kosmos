// twod_shadow.cpp: 2D light shadows (Light2D.shadows; LightOccluder2D, occluder tilemaps). The technique is Godot's
// (MIT, ideas: drivers/gles3/shaders/canvas_occlusion.glsl and the canvas light's shadow sampling): each shadowed light
// owns one row of a polar distance map (the angle around the light across, the nearest occluder's distance stored),
// and lit sprites/tiles compare their own distance with it (sprite.glsl, with soft filtering). Here the occluder edges
// are drawn as angular spans and each texel solves its ray-edge hit exactly, MIN-blended (no depth buffer).
// Like Godot's occluder cull mode, a closed occluder is lit itself: only its edges facing away from a light cast.
#include <algorithm>
#include <cmath>

#include "render_impl.h"
#include "twod.h"

namespace kosmos::shadow2d {

namespace {
constexpr int W = 1024;   // texels around a light (0.35 degrees each)
struct Edge {
  dvec2 a, b;
  bool oneSided;          // only when its outer side (right of a->b) faces away from the light
};
struct TileCache {
  u64 rev = 0;
  std::vector<std::pair<vec2, vec2>> edges;   // tilemap space, outer side on the right
};
struct S2D {
  bool ready = false;
  Shader prog{"shadow2d"};
  GLuint tex = 0, fbo = 0, vao = 0, buf = 0;
  size_t cap = 0;
  std::vector<Edge> edges;
  std::unordered_map<u32, TileCache> tiles;
  double nextPoll = 0;
};
S2D& G() {
  static S2D s;
  return s;
}

double cross2(dvec2 a, dvec2 b) { return a.x * b.y - a.y * b.x; }

// the outline of a tilemap's occluding tiles: an edge where a solid cell meets an empty one, runs merged
void tileEdges(const Tilemap& tm, TileCache& tc) {
  tc.edges.clear();
  const Tileset* ts = tm.ts.get();
  auto solid = [&](int x, int y) {
    u16 id = tm.get(x, y);
    if (!id) return false;
    const TileDef* d = ts ? ts->tile(id) : nullptr;
    return !d || (d->solid && !d->oneWay);
  };
  ivec2 mn, mx;
  if (!tm.bounds(mn, mx)) return;
  float cs = tm.cellSize;
  // horizontal sides, row by row: bottom (cell below empty) runs left->right, top runs right->left
  for (int y = mn.y; y <= mx.y; y++)
    for (int side = 0; side < 2; side++) {
      int x = mn.x;
      while (x <= mx.x) {
        auto open = [&](int xx) { return solid(xx, y) && !solid(xx, side ? y + 1 : y - 1); };
        if (!open(x)) { x++; continue; }
        int x0 = x;
        while (x <= mx.x && open(x)) x++;
        float yy = (side ? y + 1 : y) * cs;
        if (side == 0) tc.edges.push_back({vec2(x0 * cs, yy), vec2(x * cs, yy)});
        else tc.edges.push_back({vec2(x * cs, yy), vec2(x0 * cs, yy)});
      }
    }
  // vertical sides, column by column: right (cell to the right empty) runs up, left runs down
  for (int x = mn.x; x <= mx.x; x++)
    for (int side = 0; side < 2; side++) {
      int y = mn.y;
      while (y <= mx.y) {
        auto open = [&](int yy) { return solid(x, yy) && !solid(side ? x + 1 : x - 1, yy); };
        if (!open(y)) { y++; continue; }
        int y0 = y;
        while (y <= mx.y && open(y)) y++;
        float xx = (side ? x + 1 : x) * cs;
        if (side == 1) tc.edges.push_back({vec2(xx, y0 * cs), vec2(xx, y * cs)});
        else tc.edges.push_back({vec2(xx, y * cs), vec2(xx, y0 * cs)});
      }
    }
}

void init(S2D& s) {
  s.ready = true;
  std::string log;
  if (!compileShader(s.prog, log)) KERR("%s", log.c_str());
  glCreateTextures(GL_TEXTURE_2D, 1, &s.tex);
  glTextureStorage2D(s.tex, 1, GL_R32F, W, MAX_ROWS);
  glTextureParameteri(s.tex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTextureParameteri(s.tex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTextureParameteri(s.tex, GL_TEXTURE_WRAP_S, GL_REPEAT);   // the angle goes round
  glTextureParameteri(s.tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glCreateFramebuffers(1, &s.fbo);
  glNamedFramebufferTexture(s.fbo, GL_COLOR_ATTACHMENT0, s.tex, 0);
  glCreateVertexArrays(1, &s.vao);
  glEnableVertexArrayAttrib(s.vao, 0);
  glVertexArrayAttribFormat(s.vao, 0, 4, GL_FLOAT, GL_FALSE, 0);
  glVertexArrayAttribBinding(s.vao, 0, 0);
  glVertexArrayBindingDivisor(s.vao, 0, 1);
}

void poll(S2D& s) {
  double t = nowSeconds();
  if (t < s.nextPoll) return;
  s.nextPoll = t + 0.3;
  for (size_t i = 0; i < s.prog.files.size() && i < s.prog.mtimes.size(); i++)
    if (fileMTime(s.prog.files[i]) != s.prog.mtimes[i]) {
      std::string log;
      if (compileShader(s.prog, log)) KLOG("shader shadow2d reloaded");
      else KERR("%s", log.c_str());
      break;
    }
}
}  // namespace

void gather(const Scene& sc) {
  S2D& s = G();
  s.edges.clear();
  std::unordered_map<u32, bool> seenMaps;
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (const LightOccluder2D* o = e->get<LightOccluder2D>()) {
      bool closed = true;
      std::vector<dvec2> pts = occluderOutline(sc, *e, *o, closed);
      if (pts.size() < 2) continue;
      bool oneSided = closed && pts.size() >= 3 && o->litItself;
      if (closed && pts.size() >= 3) {   // counter-clockwise: the outside is on each edge's right
        double a = 0;
        for (size_t i = 0; i < pts.size(); i++) a += cross2(pts[i], pts[(i + 1) % pts.size()]);
        if (a < 0) std::reverse(pts.begin(), pts.end());
      }
      size_t n = closed ? pts.size() : pts.size() - 1;
      for (size_t i = 0; i < n; i++) s.edges.push_back({pts[i], pts[(i + 1) % pts.size()], oneSided});
    }
    if (const Tilemap* tm = e->get<Tilemap>(); tm && tm->occluder) {
      TileCache& tc = s.tiles[id];
      if (tc.rev != tm->rev || tc.edges.empty()) {
        tileEdges(*tm, tc);
        tc.rev = tm->rev;
      }
      seenMaps[id] = true;
      WorldXf xf = sc.world(e.get());
      for (auto& [a, b] : tc.edges) s.edges.push_back({dvec2(xf.toWorld(dvec3(a, 0))), dvec2(xf.toWorld(dvec3(b, 0))), true});
    }
  }
  for (auto it = s.tiles.begin(); it != s.tiles.end();) it = seenMaps.count(it->first) ? std::next(it) : s.tiles.erase(it);
}

int edgeCount() { return (int)G().edges.size(); }

u32 render(const std::vector<std::pair<dvec2, float>>& lights, std::vector<int>& rows) {
  S2D& s = G();
  rows.assign(lights.size(), -1);
  if (lights.empty() || s.edges.empty()) return 0;
  if (!s.ready) init(s);
  poll(s);
  if (!s.prog.prog) return 0;
  // each light's edges, relative to it, as one buffer of instance ranges
  std::vector<vec4> segs;
  std::vector<std::pair<int, int>> range(lights.size(), {0, 0});
  int row = 0;
  for (size_t i = 0; i < lights.size() && row < MAX_ROWS; i++) {
    dvec2 L = lights[i].first;
    double r = lights[i].second;
    int first = (int)segs.size();
    for (auto& e : s.edges) {
      dvec2 a = e.a - L, b = e.b - L, d = b - a;
      double len2 = glm::dot(d, d);
      double t = len2 > 0 ? std::clamp(-glm::dot(a, d) / len2, 0.0, 1.0) : 0.0;
      if (glm::length(a + d * t) > r) continue;            // out of its reach
      if (std::abs(cross2(a, b)) < 1e-9) continue;          // seen edge-on: no width
      if (e.oneSided && cross2(d, -a) < 0) continue;        // faces the light (the light is on its outer side): the occluder is lit
      segs.push_back(vec4(a.x, a.y, b.x, b.y));
    }
    if ((int)segs.size() == first) continue;   // nothing near it casts: no row
    range[i] = {first, (int)segs.size() - first};
    rows[i] = row++;
  }
  if (segs.empty()) return 0;
  size_t bytes = segs.size() * sizeof(vec4);
  if (bytes > s.cap) {
    if (s.buf) glDeleteBuffers(1, &s.buf);
    s.cap = std::max<size_t>(bytes * 2, 1 << 14);
    glCreateBuffers(1, &s.buf);
    glNamedBufferStorage(s.buf, s.cap, nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  glNamedBufferSubData(s.buf, 0, bytes, segs.data());
  glVertexArrayVertexBuffer(s.vao, 0, s.buf, 0, sizeof(vec4));
  // draw: every row cleared to "nothing" (far), then each light's edges MIN-blended into its row
  GLint prevFbo = 0, vp[4];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_VIEWPORT, vp);
  GLboolean depth = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND);
  glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
  float far[4] = {1e9f, 0, 0, 0};
  glClearNamedFramebufferfv(s.fbo, GL_COLOR, 0, far);
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_BLEND);
  glBlendEquation(GL_MIN);
  glUseProgram(s.prog.prog);
  s.prog.set("uWidth", (float)W);
  s.prog.set("uTexel", (float)(TAU / W));
  glBindVertexArray(s.vao);
  for (size_t i = 0; i < lights.size(); i++) {
    if (rows[i] < 0) continue;
    glViewport(0, rows[i], W, 1);
    glDrawArraysInstancedBaseInstance(GL_TRIANGLES, 0, 12, range[i].second, (GLuint)range[i].first);
  }
  glBlendEquation(GL_FUNC_ADD);
  if (!blend) glDisable(GL_BLEND);
  if (depth) glEnable(GL_DEPTH_TEST);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  return s.tex;
}

}  // namespace kosmos::shadow2d
