// render_terrain.cpp: the terrain arena, the per-view chunk list (frustum + horizon culling, nearest first) and the
// multi-draw passes for the view and the shadow maps. See render_terrain.h.
//
// Arena (after DokuQuest's world_renderer.cpp grow/alloc/release): 64 MB pages, never regrown or copied (regrowing one
// buffer stalled DokuQuest for seconds on shared-memory laptops); best-fit free lists merged on release. A chunk is one
// block: its vertices (16 B, the allocation unit) then its 16-bit indices. Draw commands address it by baseVertex and
// firstIndex; baseInstance is the chunk's row in this view's per-draw SSBO (read through an instanced attribute that
// counts 0, 1, 2..., so it works on GL 4.5 without gl_DrawID).
#include "render_terrain.h"

#include <algorithm>
#include <map>

#include "planet.h"
#include "render_impl.h"
#include "render_lighting.h"

namespace kosmos {

TerrainGfx& terrainGfx() {
  static TerrainGfx g;
  return g;
}

// ---- packing (worker threads) ---------------------------------------------------------------------------------------
void packTerrainMesh(const MeshData& m, float voxel, PackedTerrainMesh& out) {
  out.verts.clear();
  out.indices.clear();
  out.solid.clear();
  out.skirt.clear();
  out.palCount = 0;
  out.tris = 0;
  if (m.indices.empty()) return;
  out.bmin = m.bmin, out.bmax = m.bmax;
  // the palette: the chunk's materials, most used first (a ninth and beyond take slot 0, the commonest)
  u32 count[256] = {};
  for (auto& v : m.verts) count[v.mat]++;
  u8 slotOf[256] = {};
  for (int s = 0; s < TERRAIN_PALETTE; s++) {
    int best = -1;
    u32 bc = 0;
    for (int i = 0; i < 256; i++)
      if (count[i] > bc) bc = count[i], best = i;
    if (best < 0) break;
    out.palette[s] = (u8)best;
    slotOf[best] = (u8)s;
    count[best] = 0;
    out.palCount++;
  }
  std::vector<TerrainVertexP> packed(m.verts.size());
  float k = TERRAIN_QPOS / voxel;
  for (size_t i = 0; i < m.verts.size(); i++) {
    const VoxelVertex& v = m.verts[i];
    auto q = [&](float p) { return (u16)std::clamp((int)std::lround((p * k) + TERRAIN_QOFS * TERRAIN_QPOS), 0, 65535); };
    packed[i] = {q(v.x), q(v.y), q(v.z), 0, v.normal, v.mat, v.ao, v.flags, slotOf[v.mat]};
  }
  u32 solidN = m.solidIndexCount ? m.solidIndexCount : (u32)m.indices.size();
  u32 total = (u32)m.indices.size();
  out.tris = solidN / 3;
  if (m.verts.size() <= 65536) {   // every chunk of smooth or sharp terrain: one piece per range, vertices shared
    out.verts = std::move(packed);
    out.indices.resize(total);
    for (u32 i = 0; i < total; i++) out.indices[i] = (u16)m.indices[i];
    out.solid.push_back({0, solidN, 0});
    if (total > solidN) out.skirt.push_back({solidN, total - solidN, 0});
    return;
  }
  // big meshes (blocks): pieces of under 65,536 vertices each, with their own copies of the vertices they use
  std::vector<i32> remap(m.verts.size(), -1);
  std::vector<u32> touched;
  auto range = [&](u32 first, u32 n, std::vector<PackedTerrainMesh::Piece>& dst) {
    PackedTerrainMesh::Piece pc{(u32)out.indices.size(), 0, (u32)out.verts.size()};
    u32 local = 0;
    auto close = [&] {
      pc.count = (u32)out.indices.size() - pc.firstIndex;
      if (pc.count) dst.push_back(pc);
      for (u32 t : touched) remap[t] = -1;
      touched.clear();
      local = 0;
      pc = {(u32)out.indices.size(), 0, (u32)out.verts.size()};
    };
    for (u32 t = first; t + 2 < first + n; t += 3) {
      int need = 0;
      for (int c = 0; c < 3; c++) need += remap[m.indices[t + c]] < 0;
      if (local + need > 65536) close();
      for (int c = 0; c < 3; c++) {
        u32 vi = m.indices[t + c];
        if (remap[vi] < 0) {
          remap[vi] = (i32)local++;
          touched.push_back(vi);
          out.verts.push_back(packed[vi]);
        }
        out.indices.push_back((u16)remap[vi]);
      }
    }
    close();
  };
  range(0, solidN, out.solid);
  if (total > solidN) range(solidN, total - solidN, out.skirt);
}

// ---- the arena ------------------------------------------------------------------------------------------------------
namespace {
constexpr u32 UNIT = 16;                         // allocation granule = one vertex
constexpr u32 PAGE_UNITS = (64u << 20) / UNIT;   // 64 MB pages
using Piece = PackedTerrainMesh::Piece;

struct Page {
  GLuint buf = 0;
  u32 units = 0;
  std::map<u32, u32> free;   // offset -> size (units)
};
struct GpuChunk {
  bool live = false;
  u32 gen = 0;                        // upload counter (a reused handle is a different mesh)
  u32 page = 0, off = 0, units = 0;   // block in the page (units)
  u32 idxBase = 0;                    // first index of the block, in u16 indices from the page start
  std::vector<Piece> solid, skirt;
  u8 pal[TERRAIN_PALETTE] = {};
  size_t bytes = 0;
};
struct DrawCmd {   // glMultiDrawElementsIndirect
  u32 count, instanceCount, firstIndex;
  i32 baseVertex;
  u32 baseInstance;
};
struct DrawGpu {   // std430, shaders/voxel.glsl TerrainDraw
  vec4 origin;     // xyz camera-relative chunk origin, w voxel size
  vec4 local;      // xyz chunk origin in the terrain's frame (wrapped on flat worlds), w level
  vec4 fade;       // x presence (fade in; 1 solid)
  u32 pal[4];      // x, y: the 8 palette material ids (bytes); z, w: per octant, the finer nodes' presence (bytes)
};
static_assert(sizeof(DrawGpu) == 64);

struct Item {      // one collected chunk in this view
  const PlanetDraw* pd;
  int planet;      // index into the view's planet list
  u32 h;
  vec3 c;          // camera-relative bounding sphere
  float r;
  float dist;
  bool visible, fading, caster, sunHidden;
};
struct PlanetCtx {
  const PlanetDraw* pd;
  mat3 R;
  bool sphere;
  dvec3 sunL;      // toward the sun, terrain frame
  double occ;      // radius of the solid core (horizon occluder), 0 = none
};

struct State {
  bool gl = false;
  std::vector<Page> pages;
  std::vector<GpuChunk> chunks{1};
  std::vector<u32> freeHandles;
  size_t used = 0, total = 0;
  GLuint vao = 0, iota = 0, drawBuf = 0, cmdBuf = 0;
  u32 iotaCap = 0;
  size_t drawCap = 0, cmdCap = 0, cmdOff = 0;
  // this view
  std::vector<PlanetCtx> planets;
  std::vector<Item> items;
  std::vector<DrawGpu> gpu;
  std::vector<u32> order;
  std::vector<DrawCmd> cmds;
  std::vector<TerrainDraw> td;
  bool prepared = false;
  // stats
  double uploadMs = 0, lastUploadMs = 0, maxUploadMs = 0, uploadCpuMs = 0;
  int horizonCulled = 0, frustumCulled = 0, mdiCalls = 0, cmdsMain = 0, shadowCmds = 0, fading = 0, occluded = 0;
  int uploads = 0, frees = 0;
  u32 gens = 0;
};
State& st() {
  static State s;
  return s;
}

void addFree(Page& p, u32 off, u32 n) {
  auto it = p.free.emplace(off, n).first;
  auto nx = std::next(it);
  if (nx != p.free.end() && it->first + it->second == nx->first) {
    it->second += nx->second;
    p.free.erase(nx);
  }
  if (it != p.free.begin()) {
    auto pv = std::prev(it);
    if (pv->first + pv->second == it->first) {
      pv->second += it->second;
      p.free.erase(it);
    }
  }
}

bool alloc(u32 n, u32& page, u32& off) {
  State& S = st();
  for (int pass = 0; pass < 2; pass++) {
    for (u32 pi = 0; pi < S.pages.size(); pi++) {   // best fit, first page with room
      Page& p = S.pages[pi];
      auto best = p.free.end();
      for (auto it = p.free.begin(); it != p.free.end(); ++it)
        if (it->second >= n && (best == p.free.end() || it->second < best->second)) {
          best = it;
          if (it->second == n) break;
        }
      if (best == p.free.end()) continue;
      u32 o = best->first, sz = best->second;
      p.free.erase(best);
      if (sz > n) p.free[o + n] = sz - n;
      page = pi, off = o;
      return true;
    }
    // a new page of its own (64 MB, more only for one huge mesh): never a copy of an old one
    Page p;
    p.units = std::max(PAGE_UNITS, n);
    glCreateBuffers(1, &p.buf);
    glNamedBufferStorage(p.buf, (GLsizeiptr)p.units * UNIT, nullptr, GL_DYNAMIC_STORAGE_BIT);
    p.free[0] = p.units;
    S.pages.push_back(std::move(p));
    S.total += (size_t)S.pages.back().units * UNIT;
    KLOG("terrain arena: %.0f MB in %d page(s)", S.total / 1048576.0, (int)S.pages.size());
  }
  return false;
}

template <class T>
void streamUpload(GLuint& buf, size_t& cap, const std::vector<T>& v) {   // orphaned per upload: no waits on the GPU
  size_t bytes = std::max<size_t>(v.size() * sizeof(T), 64);
  if (bytes > cap) {
    if (buf) glDeleteBuffers(1, &buf);
    cap = std::max<size_t>(bytes * 3 / 2, 64 << 10);
    glCreateBuffers(1, &buf);
    glNamedBufferData(buf, cap, nullptr, GL_STREAM_DRAW);
  } else glInvalidateBufferData(buf);
  if (!v.empty()) glNamedBufferSubData(buf, 0, v.size() * sizeof(T), v.data());
}

void ensureIota(u32 n) {
  State& S = st();
  if (n <= S.iotaCap) return;
  u32 cap = std::max<u32>(n * 2, 4096);
  std::vector<u32> v(cap);
  for (u32 i = 0; i < cap; i++) v[i] = i;
  if (S.iota) glDeleteBuffers(1, &S.iota);
  glCreateBuffers(1, &S.iota);
  glNamedBufferStorage(S.iota, cap * 4, v.data(), 0);
  glVertexArrayVertexBuffer(S.vao, 1, S.iota, 0, 4);
  S.iotaCap = cap;
}

// commands for this pass go to the indirect buffer at a fresh offset (one buffer per view, orphaned when full)
size_t pushCmds(const std::vector<DrawCmd>& c) {
  State& S = st();
  size_t bytes = c.size() * sizeof(DrawCmd);
  if (S.cmdOff + bytes > S.cmdCap) {
    if (bytes * 4 > S.cmdCap) {
      if (S.cmdBuf) glDeleteBuffers(1, &S.cmdBuf);
      S.cmdCap = std::max<size_t>(bytes * 8, 256 << 10);
      glCreateBuffers(1, &S.cmdBuf);
      glNamedBufferData(S.cmdBuf, S.cmdCap, nullptr, GL_STREAM_DRAW);
    } else glInvalidateBufferData(S.cmdBuf);
    S.cmdOff = 0;
  }
  size_t off = S.cmdOff;
  glNamedBufferSubData(S.cmdBuf, off, bytes, c.data());
  S.cmdOff += (bytes + 63) & ~size_t(63);
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, S.cmdBuf);
  return off;
}

// the commands of one chunk (surface, and optionally skirts) into `out`
void chunkCmds(const GpuChunk& g, u32 drawIdx, bool skirts, std::vector<DrawCmd>& out) {
  for (auto& p : g.solid) out.push_back({p.count, 1, g.idxBase + p.firstIndex, (i32)(g.off + p.baseVertex), drawIdx});
  if (skirts)
    for (auto& p : g.skirt) out.push_back({p.count, 1, g.idxBase + p.firstIndex, (i32)(g.off + p.baseVertex), drawIdx});
}

// a run of commands on one arena page: one multi-draw (or one draw each when multi-draw is off)
int issue(u32 page, size_t first, size_t n, size_t byteOff) {
  State& S = st();
  if (!n) return 0;
  glVertexArrayVertexBuffer(S.vao, 0, S.pages[page].buf, 0, UNIT);
  glVertexArrayElementBuffer(S.vao, S.pages[page].buf);
  if (terrainGfx().multiDraw) {
    glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, (const void*)(uintptr_t)byteOff, (GLsizei)n, 0);
    return 1;
  }
  for (size_t i = first; i < first + n; i++) {
    const DrawCmd& c = S.cmds[i];
    glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES, c.count, GL_UNSIGNED_SHORT, (const void*)(uintptr_t)(c.firstIndex * 2u), 1,
                                                  c.baseVertex, c.baseInstance);
  }
  return (int)n;
}

// Is a ball (terrain frame) hidden behind the solid core of radius `occ` seen from `v`? It is when it lies wholly
// inside the cone of the core's silhouette and beyond the plane of the horizon circle (then every sight line to it
// enters the core first).
bool belowHorizon(dvec3 v, double occ, dvec3 c, double r) {
  double d2 = glm::dot(v, v);
  if (occ <= 0 || d2 <= occ * occ * 1.0001) return false;
  double d = std::sqrt(d2);
  dvec3 n = v / d;
  if (glm::dot(c, n) > occ * occ / d - r) return false;   // not wholly beyond the horizon plane
  dvec3 tc = c - v;
  double lc = glm::length(tc);
  if (lc <= r) return false;
  double cone = std::asin(std::min(1.0, occ / d));
  double ang = std::acos(std::clamp(glm::dot(-n, tc) / lc, -1.0, 1.0));
  return ang + std::asin(std::min(1.0, r / lc)) <= cone;
}

void bindDraws() {
  State& S = st();
  glBindVertexArray(S.vao);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 23, S.drawBuf);
}
}  // namespace

// ---- LodFade (render_terrain.h) -------------------------------------------------------------------------------------
void LodFade::begin(double now) {
  step_ = seconds_ > 0 ? (float)(std::clamp(now - last_, 0.0, 0.25) / seconds_) : 1.0f;
  last_ = now;
  frame_++;
  if (frame_ % 120 == 0)   // forget what nobody asked about for a while
    for (auto it = p_.begin(); it != p_.end();) it = it->second.second + 120 < frame_ ? p_.erase(it) : std::next(it);
}
float LodFade::presence(u64 id, bool wanted) {
  auto it = p_.find(id);
  if (it == p_.end()) {
    if (!wanted) return 0;
    it = p_.emplace(id, std::make_pair(0.0f, frame_)).first;
  }
  auto& [p, seen] = it->second;
  if (seen != frame_) p = std::clamp(p + (wanted ? step_ : -step_), 0.0f, 1.0f), seen = frame_;
  float r = p;
  if (!wanted && r <= 0) p_.erase(it);
  return r;
}

// ---- arena API --------------------------------------------------------------------------------------------------------
u32 terrainGpuUpload(const PackedTerrainMesh& p) {
  State& S = st();
  if (!S.gl || p.empty()) return 0;
  double t0 = nowSeconds();
  size_t vBytes = p.verts.size() * sizeof(TerrainVertexP);
  size_t iBytes = p.indices.size() * 2;
  u32 vUnits = (u32)p.verts.size(), iUnits = (u32)((iBytes + UNIT - 1) / UNIT);
  u32 page = 0, off = 0;
  if (!alloc(vUnits + iUnits, page, off)) return 0;
  GLuint buf = S.pages[page].buf;
  glNamedBufferSubData(buf, (GLintptr)off * UNIT, (GLsizeiptr)vBytes, p.verts.data());
  glNamedBufferSubData(buf, (GLintptr)(off + vUnits) * UNIT, (GLsizeiptr)iBytes, p.indices.data());
  u32 h;
  if (!S.freeHandles.empty()) h = S.freeHandles.back(), S.freeHandles.pop_back();
  else h = (u32)S.chunks.size(), S.chunks.emplace_back();
  GpuChunk& g = S.chunks[h];
  g.live = true;
  g.gen = ++S.gens;
  g.page = page, g.off = off, g.units = vUnits + iUnits;
  g.idxBase = (off + vUnits) * (UNIT / 2);
  g.solid = p.solid, g.skirt = p.skirt;
  memcpy(g.pal, p.palette, sizeof g.pal);
  g.bytes = (size_t)g.units * UNIT;
  S.used += g.bytes;
  S.uploads++;
  S.uploadCpuMs += (nowSeconds() - t0) * 1000;
  return h;
}

void terrainGpuFree(u32 h) {
  State& S = st();
  if (!h || h >= S.chunks.size() || !S.chunks[h].live) return;
  GpuChunk& g = S.chunks[h];
  if (g.page < S.pages.size()) addFree(S.pages[g.page], g.off, g.units);
  S.used -= g.bytes;
  g = GpuChunk{};
  S.freeHandles.push_back(h);
  S.frees++;
}
size_t terrainGpuBytes() { return st().used; }
double terrainUploadMs() { return st().uploadMs; }
void terrainUploadSpend(double ms) { st().uploadMs += ms; }
void terrainUploadFrameReset() {
  State& S = st();
  S.lastUploadMs = S.uploadMs;
  S.maxUploadMs = std::max(S.maxUploadMs, S.uploadMs);
  S.uploadMs = 0;
}
bool terrainGpuEnabled() { return st().gl; }

// ---- renderer hooks (render.cpp, render_pbr.cpp) ----------------------------------------------------------------------
void terrainRenderInit(Renderer::Impl&) {
  State& S = st();
  S.gl = true;
  glCreateVertexArrays(1, &S.vao);
  GLuint v = S.vao;
  glEnableVertexArrayAttrib(v, 0);   // position: 4 x u16 (fixed point, voxel units)
  glVertexArrayAttribFormat(v, 0, 4, GL_UNSIGNED_SHORT, GL_FALSE, 0);
  glVertexArrayAttribBinding(v, 0, 0);
  glEnableVertexArrayAttrib(v, 1);   // normal
  glVertexArrayAttribFormat(v, 1, 4, GL_INT_2_10_10_10_REV, GL_TRUE, 8);
  glVertexArrayAttribBinding(v, 1, 0);
  glEnableVertexArrayAttrib(v, 2);   // material, ao, flags, palette slot
  glVertexArrayAttribIFormat(v, 2, 4, GL_UNSIGNED_BYTE, 12);
  glVertexArrayAttribBinding(v, 2, 0);
  glEnableVertexArrayAttrib(v, 3);   // the draw's row in the per-draw SSBO (baseInstance + 0)
  glVertexArrayAttribIFormat(v, 3, 1, GL_UNSIGNED_INT, 0);
  glVertexArrayAttribBinding(v, 3, 1);
  glVertexArrayBindingDivisor(v, 1, 1);
  ensureIota(4096);
}

void terrainRenderShutdown(Renderer::Impl&) {
  State& S = st();
  for (auto& p : S.pages) glDeleteBuffers(1, &p.buf);
  GLuint b[] = {S.iota, S.drawBuf, S.cmdBuf};
  glDeleteBuffers(3, b);
  glDeleteVertexArrays(1, &S.vao);
  S = State{};
}

// Collect every planet's chunks once for this view: bounding spheres, frustum and horizon tests, per-draw data (all
// chunks: shadow maps need the ones out of view too), the visible ones nearest first. Uploads the per-draw SSBO.
void terrainPrepare(Renderer::Impl&, FrameCtx& f, RenderStats& stats) {
  KPROFILE("terrain prepare");
  State& S = st();
  const TerrainGfx& G = terrainGfx();
  const Camera& cam = *f.cam;
  S.planets.clear();
  S.items.clear();
  S.gpu.clear();
  S.order.clear();
  S.horizonCulled = S.frustumCulled = S.mdiCalls = S.cmdsMain = S.shadowCmds = S.fading = S.occluded = 0;
  S.prepared = true;
  if (!S.gl) return;
  for (auto& pd : f.sc->planets) {
    if (!pd.terrain) continue;
    S.td.clear();
    pd.terrain->collect(S.td);
    if (S.td.empty()) continue;
    if (spaceGlobeFor(f, pd, (int)S.td.size())) continue;   // far away: a painted globe instead (render_space.cpp)
    const PlanetParams& pp = pd.terrain->params();
    PlanetCtx pc;
    pc.pd = &pd;
    pc.R = mat3(glm::mat3_cast(pd.terrainRot));
    pc.sphere = pp.shape == TerrainShape::Sphere;
    dquat inv = glm::inverse(pd.terrainRot);
    dvec3 camL = inv * (cam.pos - pd.terrainPos);
    pc.sunL = f.hasSun ? glm::normalize(inv * glm::normalize(f.sunPos - pd.terrainPos)) : dvec3(0);
    // the solid core: nothing is generated or dug below radius - maxDepth
    pc.occ = pc.sphere ? std::max(0.0, pp.radius - (double)pp.maxDepth - 2.0) : 0.0;
    int pi = (int)S.planets.size();
    S.planets.push_back(pc);
    for (auto& t : S.td) {
      if (!t.mesh || t.mesh >= S.chunks.size() || !S.chunks[t.mesh].live) continue;
      const GpuChunk& g = S.chunks[t.mesh];
      dvec3 cL = t.origin + dvec3((t.bmin + t.bmax) * 0.5f);
      float r = glm::length(t.bmax - t.bmin) * 0.5f + t.voxel * 3.0f;   // (skirts hang 3 voxels below the bounds)
      Item it;
      it.pd = &pd;
      it.planet = pi;
      it.h = t.mesh;
      it.c = vec3(pd.terrainPos + pd.terrainRot * cL - cam.pos);
      it.r = r;
      it.dist = std::max(0.0f, glm::length(it.c) - r);
      bool octs = false;
      for (u8 q : t.fadeOct) octs |= q != 0;
      it.fading = t.fadeIn < 0.999f || octs;
      it.caster = t.caster;   // shadows: the chunks the octree wants now (no dither in shadow maps)
      it.sunHidden = pc.sphere && f.hasSun && glm::dot(cL, pc.sunL) < 0 &&
                     glm::length(cL - pc.sunL * glm::dot(cL, pc.sunL)) < pc.occ - r;
      bool inFrustum = f.fr.sphere(it.c, r);
      bool hidden = inFrustum && G.horizonCull && pc.sphere && belowHorizon(camL, pc.occ, cL, r);
      bool occluded = inFrustum && !hidden && occlusionHidden(f, it.c, r);   // (behind nearer ground: render_occlusion.cpp)
      it.visible = inFrustum && !hidden && !occluded;
      S.occluded += occluded;
      if (!inFrustum) S.frustumCulled++;
      if (hidden) S.horizonCulled++;
      S.fading += it.fading;
      DrawGpu d;
      d.origin = vec4(vec3(pd.terrainPos + pd.terrainRot * t.origin - cam.pos), t.voxel);
      dvec3 lo = t.origin;
      if (pd.flat) {   // texture noise stays exact thousands of km out (render.cpp wrapFlat)
        auto w = [](double v) { return v - std::floor(v / FLAT_WRAP + 0.5) * FLAT_WRAP; };
        lo = dvec3(w(lo.x), lo.y, w(lo.z));
      }
      d.local = vec4(vec3(lo), (float)t.level);
      d.fade = vec4(t.fadeIn, 0, 0, 0);
      auto pack4 = [](const u8* b) { return u32(b[0]) | u32(b[1]) << 8 | u32(b[2]) << 16 | u32(b[3]) << 24; };
      d.pal[0] = pack4(g.pal);
      d.pal[1] = pack4(g.pal + 4);
      d.pal[2] = pack4(t.fadeOct);
      d.pal[3] = pack4(t.fadeOct + 4);
      S.items.push_back(it);
      S.gpu.push_back(d);
      if (it.visible) {
        S.order.push_back((u32)S.items.size() - 1);
        if (f.rs->showChunkBounds) {
          vec3 h = (t.bmax - t.bmin) * 0.5f;
          renderer().box(pd.terrainPos + pd.terrainRot * cL, pd.terrainRot, h, vec4(0.2f, 1, 0.4f, 1));
        }
      }
    }
  }
  if (G.sortNearFirst) std::sort(S.order.begin(), S.order.end(), [&](u32 a, u32 b) { return S.items[a].dist < S.items[b].dist; });
  stats.chunksDrawn += (int)S.order.size();
  stats.chunksCulled += S.frustumCulled + S.horizonCulled;
  ensureIota((u32)S.gpu.size());
  streamUpload(S.drawBuf, S.drawCap, S.gpu);
}

// The view's terrain: per planet and arena page, the solid chunks then the fading ones (their shader discards dithered
// pixels, which costs early depth writes, so they get a program of their own). Skirts come with their chunk: their
// triangles exist in both windings, so back-face culling draws each side once.
void terrainDrawMain(Renderer::Impl& I, FrameCtx& f, RenderStats& stats) {
  State& S = st();
  if (!S.prepared || S.order.empty()) return;
  KPROFILE("terrain draw");
  const RenderSettings& rs = *f.rs;
  const Camera& cam = *f.cam;
  const StarDraw* sun = f.hasSun ? &f.sunStar : nullptr;
  bindDraws();
  glEnable(GL_CULL_FACE);
  for (int variant = 0; variant < 2; variant++) {
    Shader& Sh = variant ? I.voxelTerrainFade : I.voxelTerrain;
    if (!Sh.prog) continue;
    glUseProgram(Sh.prog);
    Sh.set("uViewProj", f.VP);
    Sh.set("uSunColor", sun ? sun->color * sun->intensity * 0.05f : vec3(0));
    Sh.set("uAmbient", rs.ambient);
    Sh.set("uDebugView", rs.debugView);
    Sh.set("uMode", 0);
    Sh.set("uSelected", 0.0f);
    Sh.set("uUsePalette", 0);
    terrainBindMaterials(I, Sh);
    for (int pi = 0; pi < (int)S.planets.size(); pi++) {
      const PlanetCtx& pc = S.planets[pi];
      const PlanetDraw& pd = *pc.pd;
      // this planet's commands, page by page, nearest first within a page
      S.cmds.clear();
      std::vector<std::pair<u32, size_t>> runs;   // (page, count)
      for (u32 page = 0; page < S.pages.size(); page++) {
        size_t before = S.cmds.size();
        for (u32 i : S.order) {
          const Item& it = S.items[i];
          if (it.planet != pi || it.fading != (variant == 1) || S.chunks[it.h].page != page) continue;
          chunkCmds(S.chunks[it.h], i, rs.skirts, S.cmds);
        }
        if (S.cmds.size() > before) runs.push_back({page, S.cmds.size() - before});
      }
      if (S.cmds.empty()) continue;
      for (auto& c : S.cmds) stats.triangles += c.count / 3;
      dvec3 upW = pd.terrainRot * dvec3(0, 1, 0);
      vec3 pcen = pd.flat ? vec3(flatAnchor(pd, cam.pos) - upW * 1.0e7 - cam.pos) : vec3(pd.center - cam.pos);
      Sh.set("uPlanetCenter", pcen);
      Sh.set("uSunDir", sun ? vec3(glm::normalize(sun->center - pd.center)) : vec3(0, 1, 0));
      Sh.set("uSkyColor", (pd.atmosphere ? pd.rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f)) * (sun ? sun->intensity * 0.05f : 0.0f));
      glProgramUniform3fv(Sh.prog, Sh.loc("uPalette"), 5, &pd.palette[0].x);
      Sh.set("uBlocks", pd.terrain->params().style == TerrainStyle::Blocks ? 1 : 0);
      Sh.set("uTerrainRot", pc.R);
      // motion vectors (TAA): every planet's own motion (a far one orbits and turns against the one under the camera)
      Sh.set("uMotion", f.motion ? 1 : 0);
      if (f.motion) Sh.set("uPrevXf", taaBodyReproj(f, pd.entity * 4 + 1, pd.terrainPos, pd.terrainRot));
      size_t off = pushCmds(S.cmds), first = 0;
      for (auto& [page, n] : runs) {
        int calls = issue(page, first, n, off + first * sizeof(DrawCmd));
        stats.drawCalls += calls;
        S.mdiCalls += calls;
        first += n;
      }
      S.cmdsMain += (int)S.cmds.size();
    }
  }
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

// Terrain chunks into the bound shadow map (a sun cascade, a spot light, the rain roof map): the view's collected list,
// each chunk's bounding sphere through `keep`. Leaves I.voxelShadow and I.vao bound (callers draw grids and props next).
void drawTerrainShadows(Renderer::Impl& I, FrameCtx& f, const mat4& lightVP, RenderStats& stats, const std::function<bool(vec3, float)>& keep) {
  State& S = st();
  if (!S.prepared || S.items.empty() || !I.terrainShadow.prog) return;
  Shader& Sh = I.terrainShadow;
  glUseProgram(Sh.prog);
  Sh.set("uLightVP", lightVP);
  bindDraws();
  for (int pi = 0; pi < (int)S.planets.size(); pi++) {
    S.cmds.clear();
    std::vector<std::pair<u32, size_t>> runs;
    for (u32 page = 0; page < S.pages.size(); page++) {
      size_t before = S.cmds.size();
      for (u32 i = 0; i < S.items.size(); i++) {
        const Item& it = S.items[i];
        if (it.planet != pi || !it.caster || it.sunHidden || S.chunks[it.h].page != page || !keep(it.c, it.r)) continue;
        chunkCmds(S.chunks[it.h], i, false, S.cmds);
      }
      if (S.cmds.size() > before) runs.push_back({page, S.cmds.size() - before});
    }
    if (S.cmds.empty()) continue;
    Sh.set("uTerrainRot", S.planets[pi].R);
    size_t off = pushCmds(S.cmds), first = 0;
    for (auto& [page, n] : runs) {
      stats.shadowDraws += issue(page, first, n, off + first * sizeof(DrawCmd));
      first += n;
    }
    S.shadowCmds += (int)S.cmds.size();
  }
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
  glUseProgram(I.voxelShadow.prog);
  glBindVertexArray(I.vao);
}

// (polishB) terrain chunks into a GI cascade's voxels (render_gi.cpp): every collected chunk in `keep`, with voxel.glsl's
// TERRAIN VOXELIZE variant and the main pass's material uniforms
int gTerrainVoxCmds = 0, gTerrainVoxItems = 0;   // (the last call's counts: render.gi)
void terrainVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& Sh, const mat4* VPs, int nVP, const std::function<bool(vec3, float)>& keep) {
  State& S = st();
  gTerrainVoxCmds = 0, gTerrainVoxItems = (int)S.items.size();
  if (!S.prepared || S.items.empty() || !Sh.prog) return;
  const Camera& cam = *f.cam;
  glUseProgram(Sh.prog);
  Sh.set("uMode", 0);
  Sh.set("uUsePalette", 0);
  Sh.set("uMotion", 0);
  terrainBindMaterials(I, Sh);
  bindDraws();
  for (int pi = 0; pi < (int)S.planets.size(); pi++) {
    const PlanetDraw& pd = *S.planets[pi].pd;
    S.cmds.clear();
    std::vector<std::pair<u32, size_t>> runs;
    for (u32 page = 0; page < S.pages.size(); page++) {
      size_t before = S.cmds.size();
      for (u32 i = 0; i < S.items.size(); i++) {
        const Item& it = S.items[i];
        if (it.planet != pi || S.chunks[it.h].page != page || !keep(it.c, it.r)) continue;
        chunkCmds(S.chunks[it.h], i, false, S.cmds);
      }
      if (S.cmds.size() > before) runs.push_back({page, S.cmds.size() - before});
    }
    gTerrainVoxCmds += (int)S.cmds.size();
    if (S.cmds.empty()) continue;
    dvec3 upW = pd.terrainRot * dvec3(0, 1, 0);
    Sh.set("uPlanetCenter", pd.flat ? vec3(flatAnchor(pd, cam.pos) - upW * 1.0e7 - cam.pos) : vec3(pd.center - cam.pos));
    glProgramUniform3fv(Sh.prog, Sh.loc("uPalette"), 5, &pd.palette[0].x);
    Sh.set("uBlocks", pd.terrain->params().style == TerrainStyle::Blocks ? 1 : 0);
    Sh.set("uTerrainRot", S.planets[pi].R);
    size_t off = pushCmds(S.cmds);
    for (int v = 0; v < nVP; v++) {   // (the same commands for every view of the cascade)
      Sh.set("uViewProj", VPs[v]);
      size_t first = 0;
      for (auto& [page, n] : runs) {
        issue(page, first, n, off + first * sizeof(DrawCmd));
        first += n;
      }
    }
  }
  glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

u64 terrainShadowHash(const std::function<bool(vec3, float)>& keep) {
  State& S = st();
  u64 h = 1469598103934665603ull;
  for (const Item& it : S.items)
    if (it.caster && !it.sunHidden && keep(it.c, it.r)) h = (h ^ (u64(S.chunks[it.h].gen) << 20 ^ it.h)) * 1099511628211ull;
  return h;
}

json terrainRenderStats() {
  State& S = st();
  const TerrainGfx& G = terrainGfx();
  size_t freeUnits = 0;
  for (auto& p : S.pages)
    for (auto& [o, n] : p.free) freeUnits += n;
  RenderStats& rs = renderer().stats;
  return json{{"chunks", (int)S.items.size()},       {"visible", (int)S.order.size()},  {"frustumCulled", S.frustumCulled},
              {"horizonCulled", S.horizonCulled},    {"fading", S.fading},              {"terrainDrawCalls", S.mdiCalls},
              {"commands", S.cmdsMain},              {"shadowCommands", S.shadowCmds},  {"arenaMB", S.total / 1048576.0},
              {"usedMB", S.used / 1048576.0},        {"pages", (int)S.pages.size()},    {"freeMB", freeUnits * UNIT / 1048576.0},
              {"uploads", S.uploads},                {"frees", S.frees},                {"multiDraw", G.multiDraw},
              {"horizonCull", G.horizonCull},        {"occluded", S.occluded},        {"lodFade", G.lodFade},            {"material", G.material},
              {"cpuMs", rs.cpuMs},                   {"cpuPrepMs", rs.cpuPrepMs},       {"cpuShadowMs", rs.cpuShadowMs},
              {"gpuMs", rs.gpuMs},                   {"shadowMs", rs.shadowMs},         {"opaqueMs", rs.opaqueMs},
              {"postMs", rs.postMs},                 {"drawCalls", rs.drawCalls},       {"shadowDraws", rs.shadowDraws},
              {"triangles", rs.triangles},           {"shadowCache", shadowCacheStats()}};
}

}  // namespace kosmos
