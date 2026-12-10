// render_occlusion.cpp: occlusion culling from the previous frames' depth (render_lighting.h occlusion*).
// After each view's opaque pass a compute shader (shaders/occlusion.glsl) keeps the farthest depth of every 8 x 8 pixel
// tile; the small map is read back without waiting (a pixel-pack buffer and a fence, a ring of three: typically a frame
// or two old) together with the camera and projection it was drawn with. Before drawing, models and terrain chunks
// that passed the frustum test are tested against the newest map that arrived: a bounding sphere whose nearest point
// lies behind the farthest surface of every tile it covers (seen from where that frame's camera was) is hidden, and
// skipped. Conservative where it cannot know: off the old picture, too close, too big on screen, or sky in the tiles.
// The ground of a turning or orbiting planet moves under a still camera, so spheres are grown by a margin for the
// frames of latency. The occlusion map is per view (split-screen, editor and thumbnails each have their own).
#include <algorithm>
#include <cstring>

#include "render_lighting.h"

namespace kosmos {

namespace {
constexpr int TILE = 8, RING = 3;
struct Pending {
  GLuint pbo = 0;
  GLsync fence = nullptr;
  ivec2 tiles{0};
  mat4 VP{1};
  dvec3 cam{0};
  float p00 = 1, p11 = 1, nearZ = 0.05f;
};
struct OccView {
  ivec2 size{0}, tiles{0};
  GLuint tex = 0;
  Pending ring[RING];
  int next = 0;
  // the newest map that arrived
  bool valid = false;
  std::vector<float> depth;
  ivec2 mapTiles{0};
  std::vector<std::vector<float>> mips;   // the map halved again and again (each texel the farthest of its four)
  std::vector<ivec2> mipSize;
  mat4 VP{1};
  dvec3 cam{0};
  float p00 = 1, p11 = 1, nearZ = 0.05f;
  u64 usedFrame = 0;
};
struct OccState {
  Shader prog{"occlusion"};
  std::unordered_map<const ViewTarget*, OccView> views;
  OccView* cur = nullptr;
  int tested = 0, hidden = 0;
  PassTimer timer{"occlusion map (farthest depth per tile)"};
};
OccState* gO = nullptr;

void freeView(OccView& v) {
  if (v.tex) glDeleteTextures(1, &v.tex);
  for (auto& p : v.ring) {
    if (p.pbo) glDeleteBuffers(1, &p.pbo);
    if (p.fence) glDeleteSync(p.fence);
    p = Pending{};
  }
  v.tex = 0;
}
}  // namespace

void occlusionInit(Renderer::Impl& I) {
  gO = new OccState();
  I.extraShaders.push_back(&gO->prog);
}
void occlusionShutdown(Renderer::Impl& I) {
  if (!gO) return;
  for (auto& [vt, v] : gO->views) freeView(v);
  gO->timer.destroy();
  auto& ex = I.extraShaders;
  ex.erase(std::remove(ex.begin(), ex.end(), &gO->prog), ex.end());
  if (gO->prog.prog) glDeleteProgram(gO->prog.prog);
  delete gO;
  gO = nullptr;
}

// this view's newest arrived map becomes current (before anything is culled)
void occlusionBegin(FrameCtx& f) {
  if (!gO) return;
  OccView& v = gO->views[f.vt];
  gO->cur = &v;
  gO->tested = gO->hidden = 0;
  for (int k = 0; k < RING; k++) {   // the newest finished readback (oldest first, so the last one read wins)
    Pending& p = v.ring[(v.next + k) % RING];
    if (!p.fence) continue;
    GLint st = GL_UNSIGNALED;
    glGetSynciv(p.fence, GL_SYNC_STATUS, 1, nullptr, &st);
    if (st != GL_SIGNALED) continue;
    glDeleteSync(p.fence);
    p.fence = nullptr;
    size_t n = (size_t)p.tiles.x * p.tiles.y;
    v.depth.resize(n);
    if (void* ptr = glMapNamedBufferRange(p.pbo, 0, (GLsizeiptr)(n * 4), GL_MAP_READ_BIT)) {
      memcpy(v.depth.data(), ptr, n * 4);
      glUnmapNamedBuffer(p.pbo);
      v.valid = true;
      v.mapTiles = p.tiles;
      // the pyramid: a test reads the level where the ball covers at most 4 x 4 texels
      v.mips.clear();
      v.mipSize.clear();
      v.mips.push_back(v.depth);
      v.mipSize.push_back(p.tiles);
      while (v.mipSize.back().x > 1 || v.mipSize.back().y > 1) {
        ivec2 s = v.mipSize.back(), d = (s + 1) / 2;
        const std::vector<float>& a = v.mips.back();
        std::vector<float> b((size_t)d.x * d.y);
        for (int y = 0; y < d.y; y++)
          for (int x = 0; x < d.x; x++) {
            float m = 1;
            for (int k = 0; k < 4; k++) {
              int sx = std::min(x * 2 + (k & 1), s.x - 1), sy = std::min(y * 2 + (k >> 1), s.y - 1);
              m = std::min(m, a[(size_t)sy * s.x + sx]);
            }
            b[(size_t)y * d.x + x] = m;
          }
        v.mips.push_back(std::move(b));
        v.mipSize.push_back(d);
      }
      v.VP = p.VP, v.cam = p.cam, v.p00 = p.p00, v.p11 = p.p11, v.nearZ = p.nearZ;
    }
  }
  if (!f.rs->occlusionCulling) v.valid = false;
}

// true: the ball (camera-relative centre now, radius) was hidden behind what this view drew a frame or two ago
bool occlusionHidden(const FrameCtx& f, vec3 c, float r) {
  if (!gO || !gO->cur || !gO->cur->valid || !f.rs->occlusionCulling) return false;
  OccView& v = *gO->cur;
  gO->tested++;
  vec3 co = c + vec3(f.cam->pos - v.cam);   // where it was relative to that frame's camera
  float dist = glm::length(co);
  r += 0.75f + dist * 0.01f;                // (latency: turning/orbiting ground, small camera moves)
  vec4 clip = v.VP * vec4(co, 1.0f);
  float w = clip.w;
  if (w - r <= v.nearZ * 4.0f) return false;
  vec2 ndc = vec2(clip) / w;
  float rx = r * v.p00 / (w - r), ry = r * v.p11 / (w - r);
  if (ndc.x - rx < -1 || ndc.x + rx > 1 || ndc.y - ry < -1 || ndc.y + ry > 1) return false;   // (not wholly on that picture)
  float nearest = v.nearZ / (w - r);   // reversed-Z depth of its nearest point
  vec2 a = (ndc - vec2(rx, ry)) * 0.5f + 0.5f, b = (ndc + vec2(rx, ry)) * 0.5f + 0.5f;   // 0..1 on the picture
  for (size_t l = 0; l < v.mips.size(); l++) {   // the finest level where it spans at most 4 x 4 texels
    ivec2 T = v.mipSize[l];
    ivec2 lo = glm::clamp(ivec2(a * vec2(T)), ivec2(0), T - 1), hi = glm::clamp(ivec2(b * vec2(T)), ivec2(0), T - 1);
    if ((hi.x - lo.x) > 3 || (hi.y - lo.y) > 3) continue;
    const std::vector<float>& d = v.mips[l];
    for (int y = lo.y; y <= hi.y; y++)
      for (int x = lo.x; x <= hi.x; x++)
        if (d[(size_t)y * T.x + x] <= nearest) return false;   // something there is not in front of it
    gO->hidden++;
    return true;
  }
  return false;
}

// after the opaque pass: this frame's tile map, and its readback started
void occlusionBuild(Renderer::Impl& I, FrameCtx& f) {
  (void)I;
  if (!gO || !gO->prog.prog || !f.rs->occlusionCulling) return;
  ViewTarget& vt = *f.vt;
  OccView& v = gO->views[f.vt];
  ivec2 tiles = (vt.size + TILE - 1) / TILE;
  if (v.size != vt.size || !v.tex) {
    freeView(v);
    v.size = vt.size, v.tiles = tiles, v.valid = false;
    glCreateTextures(GL_TEXTURE_2D, 1, &v.tex);
    glTextureStorage2D(v.tex, 1, GL_R32F, tiles.x, tiles.y);
    for (auto& p : v.ring) {
      glCreateBuffers(1, &p.pbo);
      glNamedBufferStorage(p.pbo, (GLsizeiptr)tiles.x * tiles.y * 4, nullptr, GL_MAP_READ_BIT | GL_CLIENT_STORAGE_BIT);
    }
  }
  Pending& p = v.ring[v.next];
  if (p.fence) return;   // (all three still in flight: skip this frame's)
  gO->timer.begin();
  Shader& S = gO->prog;
  glUseProgram(S.prog);
  glProgramUniform2i(S.prog, S.loc("uSize"), vt.size.x, vt.size.y);
  glBindTextureUnit(0, vt.depth);
  glBindImageTexture(0, v.tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
  glDispatchCompute((tiles.x + 7) / 8, (tiles.y + 7) / 8, 1);
  glMemoryBarrier(GL_PIXEL_BUFFER_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, p.pbo);
  glGetTextureImage(v.tex, 0, GL_RED, GL_FLOAT, tiles.x * tiles.y * 4, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  p.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  p.tiles = tiles;
  p.VP = f.VPnoJitter;
  p.cam = f.cam->pos;
  p.p00 = f.P[0][0], p.p11 = f.P[1][1], p.nearZ = f.cam->nearZ;
  v.next = (v.next + 1) % RING;
  gO->timer.end();
}

json occlusionStats() {
  if (!gO) return json::object();
  return json{{"tested", gO->tested}, {"hidden", gO->hidden}, {"gpuMs", gO->timer.ms}};
}

}  // namespace kosmos
