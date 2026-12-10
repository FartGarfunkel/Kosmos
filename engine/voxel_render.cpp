// voxel_render.cpp: drawing building grids (see voxel_grid.h, render_impl.h).
//  - Meshed grids: every 32^3 chunk mesh is frustum-culled on its own (shadow maps cull by their own boxes), all drawn
//    with the voxel shader and the grid's transform set once.
//  - Ray-marched grids: the GPU copy of the grid is a brick map (a 3D texture of 8^3-voxel bricks: empty, uniform
//    material, or a slot in a brick pool SSBO with a 2^3-cell occupancy mip and the brick's main material) plus a
//    region map (32^3 voxels: any brick). Only bricks of dirty mesh chunks are re-uploaded. shaders/voxel_raymarch.glsl
//    walks them per pixel and writes depth; the same walk from the light draws the grid into sun and spot shadow maps.
//  - Palettes (.vox colours): a 256-colour UBO per grid, read instead of the material table.
#include <algorithm>
#include <map>

#include "assets.h"
#include "render_impl.h"
#include "render_lighting.h"
#include "voxel_grid.h"

namespace kosmos {

namespace {
// first-fit range allocator (element units) with coalescing: chunk meshes come and go as the grid is edited
struct RangeAlloc {
  std::map<u32, u32> free;   // offset -> size
  u32 cap = 0;
  bool alloc(u32 n, u32& off) {
    for (auto it = free.begin(); it != free.end(); ++it)
      if (it->second >= n) {
        off = it->first;
        u32 rest = it->second - n;
        free.erase(it);
        if (rest) free[off + n] = rest;
        return true;
      }
    return false;
  }
  void release(u32 off, u32 n) {
    if (!n) return;
    auto it = free.emplace(off, n).first;
    auto nx = std::next(it);
    if (nx != free.end() && it->first + it->second == nx->first) it->second += nx->second, free.erase(nx);
    if (it != free.begin()) {
      auto pv = std::prev(it);
      if (pv->first + pv->second == it->first) pv->second += it->second, free.erase(it);
    }
  }
  void grow(u32 newCap) {
    release(cap, newCap - cap);
    cap = newCap;
  }
};
struct ChunkAlloc {
  u32 v = 0, nv = 0, i = 0, ni = 0, solid = 0;
  vec3 bmin{0}, bmax{0};
};
struct GridGpu {
  // meshed chunks: one vertex and one index buffer per grid, drawn with one multi-draw per pass
  GLuint vbo = 0, ibo = 0;
  RangeAlloc va, ia;
  std::unordered_map<u64, ChunkAlloc> chunks;
  GLuint palUbo = 0;
  u64 palHash = 0;
  bool hasPal = false;
  bool ray = false;
  ivec3 org{0}, dims{0};             // brick map: bricks [org, org + dims), multiples of 4 (whole 32^3 regions)
  GLuint brickMap = 0, regionMap = 0, pool = 0, info = 0;
  u32 cap = 0, used = 0;             // pool slots
  std::vector<u32> freeSlots;
  std::vector<u32> map;              // CPU copy of the brick map
  std::vector<u8> poolCpu;           // CPU copy of the pool (uploads go out in runs of dirty slots)
  std::vector<glm::uvec4> infoCpu;
  std::vector<u32> dirtySlots;
  size_t bytes() const {
    size_t b = (size_t)cap * (512 + 16) + map.size() * 4 + map.size() / 64;
    return b + (palUbo ? 4096 : 0) + (size_t)va.cap * sizeof(VoxelVertex) + (size_t)ia.cap * 4;
  }
  void freeMeshes() {
    GLuint b[2] = {vbo, ibo};
    glDeleteBuffers(2, b);
    vbo = ibo = 0;
    va = RangeAlloc{}, ia = RangeAlloc{};
    chunks.clear();
  }
  void freeVolume() {
    GLuint t[2] = {brickMap, regionMap}, b[2] = {pool, info};
    glDeleteTextures(2, t);
    glDeleteBuffers(2, b);
    brickMap = regionMap = pool = info = 0;
    cap = used = 0;
    freeSlots.clear();
    map.clear();
    poolCpu.clear();
    infoCpu.clear();
    dirtySlots.clear();
    ray = false;
  }
};
std::vector<std::unique_ptr<GridGpu>> gGpu;   // handle = index + 1
std::vector<u32> gFreeHandles;
GLuint gDummyUbo = 0;
Shader gRm{"voxel_raymarch"}, gRmInside{"voxel_raymarch", "INSIDE"}, gRmShadow{"voxel_raymarch", "SHADOW"};
const int kRmSetReg = (addShaderSet([](std::vector<Shader*>& out) {   // (polish B: start-up compile and count, render.cpp)
  for (Shader* s : {&gRm, &gRmInside, &gRmShadow}) out.push_back(s);
}), 0);
bool gCompiled = false;
double gNextPoll = 0;
struct VoxelRenderStats {
  int chunksDrawn = 0, chunksCulled = 0, rayGrids = 0, shadowChunks = 0, shadowAcc = 0;
} gStats;

GridGpu* gpuOf(u32 h) { return h && h <= gGpu.size() ? gGpu[h - 1].get() : nullptr; }

// a bigger buffer with the old contents (bytes)
void growBuffer(GLuint& buf, size_t oldBytes, size_t newBytes) {
  GLuint nb;
  glCreateBuffers(1, &nb);
  glNamedBufferStorage(nb, (GLsizeiptr)newBytes, nullptr, GL_DYNAMIC_STORAGE_BIT);
  if (buf) {
    if (oldBytes) glCopyNamedBufferSubData(buf, nb, 0, 0, (GLsizeiptr)oldBytes);
    glDeleteBuffers(1, &buf);
  }
  buf = nb;
}
u32 allocIn(RangeAlloc& ra, GLuint& buf, u32 n, size_t elem) {
  u32 off;
  if (!ra.alloc(n, off)) {
    u32 cap = std::max(ra.cap * 2, ra.cap + n + 16384);
    growBuffer(buf, (size_t)ra.cap * elem, (size_t)cap * elem);
    ra.grow(cap);
    ra.alloc(n, off);
  }
  return off;
}

bool shaders() {
  if (!gCompiled) {
    std::string log;
    for (Shader* s : {&gRm, &gRmInside, &gRmShadow}) compileShader(*s, log);
    if (!log.empty()) KERR("%s", log.c_str());
    gCompiled = true;
  }
  double t = nowSeconds();
  if (t > gNextPoll) {   // hot reload, like the renderer's own shaders
    gNextPoll = t + 0.3;
    for (Shader* s : {&gRm, &gRmInside, &gRmShadow})
      for (size_t i = 0; i < s->files.size(); i++)
        if (fileMTime(s->files[i]) != s->mtimes[i]) {
          std::string log;
          if (compileShader(*s, log)) KLOG("shader %s%s%s reloaded", s->name.c_str(), s->defs.empty() ? "" : ":", s->defs.c_str());
          else KERR("%s", log.c_str());
          break;
        }
  }
  return gRm.prog && gRmInside.prog && gRmShadow.prog;
}

// ---- bricks ---------------------------------------------------------------------------------------------------------
void growPool(GridGpu& G, u32 cap) {
  GLuint np, ni;
  glCreateBuffers(1, &np);
  glNamedBufferStorage(np, (GLsizeiptr)cap * 512, nullptr, GL_DYNAMIC_STORAGE_BIT);
  glCreateBuffers(1, &ni);
  glNamedBufferStorage(ni, (GLsizeiptr)cap * 16, nullptr, GL_DYNAMIC_STORAGE_BIT);
  if (G.pool) {
    glCopyNamedBufferSubData(G.pool, np, 0, 0, (GLsizeiptr)G.cap * 512);
    glCopyNamedBufferSubData(G.info, ni, 0, 0, (GLsizeiptr)G.cap * 16);
    glDeleteBuffers(1, &G.pool);
    glDeleteBuffers(1, &G.info);
  }
  G.pool = np, G.info = ni, G.cap = cap;
  G.poolCpu.resize((size_t)cap * 512);
  G.infoCpu.resize(cap);
}
u32 allocSlot(GridGpu& G) {
  if (!G.freeSlots.empty()) {
    u32 s = G.freeSlots.back();
    G.freeSlots.pop_back();
    return s;
  }
  if (G.used == G.cap) growPool(G, std::max(256u, G.cap * 2));
  return G.used++;
}
void allocVolume(GridGpu& G, ivec3 org, ivec3 dims) {
  GLuint t[2] = {G.brickMap, G.regionMap};
  glDeleteTextures(2, t);
  G.org = org, G.dims = dims;
  glCreateTextures(GL_TEXTURE_3D, 1, &G.brickMap);
  glTextureStorage3D(G.brickMap, 1, GL_R32UI, dims.x, dims.y, dims.z);
  glCreateTextures(GL_TEXTURE_3D, 1, &G.regionMap);
  glTextureStorage3D(G.regionMap, 1, GL_R8UI, dims.x / 4, dims.y / 4, dims.z / 4);
  for (GLuint tex : {G.brickMap, G.regionMap}) {
    glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  }
  u32 zero = 0;
  glClearTexImage(G.brickMap, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
  glClearTexImage(G.regionMap, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, &zero);
  G.map.assign((size_t)dims.x * dims.y * dims.z, 0);
  G.freeSlots.clear();
  G.used = 0;
  G.ray = true;
}
// one 32^3 mesh chunk = one region = 4^3 bricks
void syncChunk(GridGpu& G, const VoxelGrid& g, ivec3 mc, std::vector<u8>& block, bool uploadMap) {
  constexpr int R = VoxelGrid::MC;
  g.extract(mc * R, ivec3(R), block.data());
  u32 entries[64];
  bool any = false;
  u8 data[512];
  int hist[256];
  for (int bz = 0; bz < 4; bz++)
    for (int by = 0; by < 4; by++)
      for (int bx = 0; bx < 4; bx++) {
        ivec3 rel = mc * 4 + ivec3(bx, by, bz) - G.org;
        size_t mi = ((size_t)rel.z * G.dims.y + rel.y) * G.dims.x + rel.x;
        u32 old = G.map[mi];
        int count = 0;
        u32 mip[2] = {0, 0};
        bool uniform = true;
        memset(hist, 0, sizeof hist);
        for (int z = 0; z < 8; z++)
          for (int y = 0; y < 8; y++) {
            const u8* row = &block[((bz * 8 + z) * R + by * 8 + y) * R + bx * 8];
            for (int x = 0; x < 8; x++) {
              u8 v = row[x];
              data[(z * 8 + y) * 8 + x] = v;
              uniform &= v == data[0];
              if (!v) continue;
              count++;
              hist[v]++;
              int bit = ((z >> 1) * 4 + (y >> 1)) * 4 + (x >> 1);
              mip[bit >> 5] |= 1u << (bit & 31);
            }
          }
        u32 e = 0;
        bool hadSlot = old && !(old & 0x80000000u);
        if (count == 512 && uniform) e = 0x80000000u | data[0];
        else if (count) {
          u32 slot = hadSlot ? old - 1 : allocSlot(G);
          int rep = 1;
          for (int m = 1; m < 256; m++)
            if (hist[m] > hist[rep]) rep = m;
          memcpy(&G.poolCpu[(size_t)slot * 512], data, 512);
          G.infoCpu[slot] = glm::uvec4(mip[0], mip[1], (u32)rep, (u32)count);
          G.dirtySlots.push_back(slot);
          e = slot + 1;
        }
        if (hadSlot && (e == 0 || (e & 0x80000000u))) G.freeSlots.push_back(old - 1);
        G.map[mi] = e;
        entries[(bz * 4 + by) * 4 + bx] = e;
        any |= e != 0;
      }
  if (!uploadMap) return;
  ivec3 r0 = mc * 4 - G.org;
  glTextureSubImage3D(G.brickMap, 0, r0.x, r0.y, r0.z, 4, 4, 4, GL_RED_INTEGER, GL_UNSIGNED_INT, entries);
  u8 rv = any ? 1 : 0;
  glTextureSubImage3D(G.regionMap, 0, r0.x / 4, r0.y / 4, r0.z / 4, 1, 1, 1, GL_RED_INTEGER, GL_UNSIGNED_BYTE, &rv);
}
void flushSlots(GridGpu& G) {
  if (G.dirtySlots.empty()) return;
  auto& d = G.dirtySlots;
  std::sort(d.begin(), d.end());
  d.erase(std::unique(d.begin(), d.end()), d.end());
  // runs of consecutive slots; too many runs -> one upload of the whole span
  size_t runs = 1;
  for (size_t i = 1; i < d.size(); i++) runs += d[i] != d[i - 1] + 1;
  auto upload = [&](u32 a, u32 b) {   // slots [a, b]
    glNamedBufferSubData(G.pool, (GLintptr)a * 512, (GLsizeiptr)(b - a + 1) * 512, &G.poolCpu[(size_t)a * 512]);
    glNamedBufferSubData(G.info, (GLintptr)a * 16, (GLsizeiptr)(b - a + 1) * 16, &G.infoCpu[a]);
  };
  if (runs > 512) upload(d.front(), d.back());
  else
    for (size_t i = 0; i < d.size();) {
      size_t j = i;
      while (j + 1 < d.size() && d[j + 1] == d[j] + 1) j++;
      upload(d[i], d[j]);
      i = j + 1;
    }
  d.clear();
}
void uploadWholeMap(GridGpu& G) {
  glTextureSubImage3D(G.brickMap, 0, 0, 0, 0, G.dims.x, G.dims.y, G.dims.z, GL_RED_INTEGER, GL_UNSIGNED_INT, G.map.data());
  ivec3 rd = G.dims / 4;
  std::vector<u8> reg((size_t)rd.x * rd.y * rd.z, 0);
  for (int z = 0; z < G.dims.z; z++)
    for (int y = 0; y < G.dims.y; y++)
      for (int x = 0; x < G.dims.x; x++)
        if (G.map[((size_t)z * G.dims.y + y) * G.dims.x + x]) reg[((size_t)(z / 4) * rd.y + y / 4) * rd.x + x / 4] = 1;
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);   // byte rows are not padded to 4
  glTextureSubImage3D(G.regionMap, 0, 0, 0, 0, rd.x, rd.y, rd.z, GL_RED_INTEGER, GL_UNSIGNED_BYTE, reg.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

// ---- per-grid uniforms ----------------------------------------------------------------------------------------------
void planetUniforms(Shader& S, const FrameCtx& f, dvec3 pos) {
  const FrameScene& sc = *f.sc;
  const PlanetDraw* near = nullptr;
  double best = 1e300;
  for (auto& pd : sc.planets) {
    double d = pd.flat ? 0.0 : glm::distance(pd.center, pos) - pd.radius;
    if (d < best) best = d, near = &pd;
  }
  const Camera& cam = *f.cam;
  const StarDraw* sun = f.hasSun ? &f.sunStar : nullptr;
  vec3 pc = !near ? vec3(0, -1e6f, 0) : near->flat ? vec3(near->terrainPos - near->terrainRot * dvec3(0, 1e7, 0) - cam.pos) : vec3(near->center - cam.pos);
  S.set("uPlanetCenter", pc);
  S.set("uSunDir", sun ? vec3(glm::normalize(sun->center - pos)) : vec3(0, 1, 0));
  S.set("uSkyColor", (near && near->atmosphere ? near->rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f)) * (sun ? sun->intensity * 0.05f : 0.0f));
  if (near) glProgramUniform3fv(S.prog, S.loc("uPalette"), 5, &near->palette[0].x);
}
mat4 gridModel(const GridDraw& gd, const Camera& cam) {
  mat4 M = mat4(mat3(glm::mat3_cast(gd.rot)));
  M[3] = vec4(vec3(gd.pos - cam.pos), 1.0f);
  return M;
}
void bindPalette(Shader& S, GridGpu* G) {
  bool pal = G && G->hasPal && G->palUbo;
  glBindBufferBase(GL_UNIFORM_BUFFER, 7, pal ? G->palUbo : gDummyUbo);
  S.set("uUsePalette", pal ? 1 : 0);
}
// the drawn box: the brick map's extent (whole regions), in grid voxels
void volumeBox(const GridGpu& G, vec3& mn, vec3& mx) {
  mn = vec3(G.org * 8);
  mx = vec3((G.org + G.dims) * 8);
}
void rayUniforms(Shader& S, const GridGpu& G, const GridDraw& gd, const mat4& M, const mat4& VP, vec2 viewport) {
  vec3 mn, mx;
  volumeBox(G, mn, mx);
  S.set("uViewProj", VP);
  S.set("uInvViewProj", glm::inverse(VP));
  S.set("uModel", M);
  S.set("uInvModel", glm::inverse(M));
  S.set("uBoxMin", mn);
  S.set("uBoxMax", mx);
  glProgramUniform3i(S.prog, S.loc("uVolOrigin"), G.org.x * 8, G.org.y * 8, G.org.z * 8);
  glProgramUniform3i(S.prog, S.loc("uVolDims"), G.dims.x, G.dims.y, G.dims.z);
  S.set("uVoxel", gd.voxel);
  S.set("uViewport", viewport);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, G.pool);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, G.info);
  glBindTextureUnit(18, G.brickMap);    // (12-15 belong to the sky light and the atmosphere LUTs)
  glBindTextureUnit(19, G.regionMap);
}
// every chunk of a grid's mesh buffer that passes `keep` (grid-local bounds), in one call. Returns the chunk count.
// pull: voxel.glsl reads the vertices itself (SSBOs 8/9, no indices); else the VAO's attributes (the shadow shader)
template <class Keep>
int multiDraw(Renderer::Impl& I, GridGpu& G, Keep keep, size_t& tris, bool pull) {
  static std::vector<std::pair<u32, u32>> vis;   // index offset, count
  static std::vector<GLsizei> counts;
  static std::vector<GLint> firsts;          // first index of each range (pull)
  static std::vector<const void*> offs;      // its byte offset (indexed)
  vis.clear(), counts.clear(), offs.clear(), firsts.clear();
  for (auto& [k, c] : G.chunks) {
    if (!keep(c.bmin, c.bmax)) continue;
    vis.push_back({c.i, c.solid});
    tris += c.solid / 3;
  }
  if (vis.empty()) return 0;
  // neighbours in the index buffer merge into one range (chunks have no skirts: solid == all their indices)
  std::sort(vis.begin(), vis.end());
  u32 start = vis[0].first, end = vis[0].first + vis[0].second;
  auto flush = [&] {
    counts.push_back((GLsizei)(end - start));
    firsts.push_back((GLint)start);
    offs.push_back((const void*)(uintptr_t)((size_t)start * 4));
  };
  for (size_t k = 1; k < vis.size(); k++) {
    if (vis[k].first == end) end += vis[k].second;
    else flush(), start = vis[k].first, end = vis[k].first + vis[k].second;
  }
  flush();
  if (pull) {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, G.vbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, G.ibo);
    glBindVertexArray(I.emptyVao);
    glMultiDrawArrays(GL_TRIANGLES, firsts.data(), counts.data(), (GLsizei)counts.size());
    return (int)vis.size();
  }
  glBindVertexArray(I.vao);
  glVertexArrayVertexBuffer(I.vao, 0, G.vbo, 0, sizeof(VoxelVertex));
  glVertexArrayElementBuffer(I.vao, G.ibo);
  glMultiDrawElements(GL_TRIANGLES, counts.data(), GL_UNSIGNED_INT, offs.data(), (GLsizei)counts.size());
  return (int)vis.size();
}
}  // namespace

// ---- API (voxel_grid.h) ---------------------------------------------------------------------------------------------
bool voxelGpuAvailable() { return renderer().unitBox() != 0; }
u32 voxelGpuCreate() {
  if (!voxelGpuAvailable()) return 0;
  if (!gDummyUbo) {
    glCreateBuffers(1, &gDummyUbo);
    std::vector<vec4> z(256, vec4(0.5f, 0.5f, 0.5f, 1));
    glNamedBufferStorage(gDummyUbo, 4096, z.data(), 0);
  }
  u32 h;
  if (!gFreeHandles.empty()) h = gFreeHandles.back(), gFreeHandles.pop_back();
  else gGpu.emplace_back(), h = (u32)gGpu.size();
  gGpu[h - 1] = std::make_unique<GridGpu>();
  return h;
}
void voxelGpuDestroy(u32 h) {
  GridGpu* G = gpuOf(h);
  if (!G) return;
  if (assetsGlAlive()) {
    G->freeVolume();
    G->freeMeshes();
    if (G->palUbo) glDeleteBuffers(1, &G->palUbo);
  }
  gGpu[h - 1].reset();
  gFreeHandles.push_back(h);
}
void voxelGpuSetChunk(u32 h, u64 key, const MeshData* m) {
  GridGpu* G = gpuOf(h);
  if (!G) return;
  auto it = G->chunks.find(key);
  if (it != G->chunks.end()) {
    G->va.release(it->second.v, it->second.nv);
    G->ia.release(it->second.i, it->second.ni);
    G->chunks.erase(it);
  }
  if (!m || m->indices.empty()) return;
  ChunkAlloc a;
  a.nv = (u32)m->verts.size();
  a.ni = (u32)m->indices.size();
  a.solid = m->solidIndexCount ? m->solidIndexCount : a.ni;
  a.v = allocIn(G->va, G->vbo, a.nv, sizeof(VoxelVertex));
  a.i = allocIn(G->ia, G->ibo, a.ni, 4);
  a.bmin = m->bmin, a.bmax = m->bmax;
  glNamedBufferSubData(G->vbo, (GLintptr)a.v * sizeof(VoxelVertex), (GLsizeiptr)a.nv * sizeof(VoxelVertex), m->verts.data());
  // absolute indices: chunks next to each other in the index buffer draw as one range
  static std::vector<u32> idx;
  idx.resize(a.ni);
  for (u32 k = 0; k < a.ni; k++) idx[k] = m->indices[k] + a.v;
  glNamedBufferSubData(G->ibo, (GLintptr)a.i * 4, (GLsizeiptr)a.ni * 4, idx.data());
  G->chunks[key] = a;
}
void voxelGpuClearChunks(u32 h) {
  if (GridGpu* G = gpuOf(h)) G->freeMeshes();
}
int voxelGpuChunkCount(u32 h) {
  GridGpu* G = gpuOf(h);
  return G ? (int)G->chunks.size() : 0;
}
size_t voxelGpuBytes(u32 h) {
  GridGpu* G = gpuOf(h);
  return G ? G->bytes() : 0;
}

void voxelGpuSync(u32 h, const VoxelGrid& g, const std::vector<ivec3>& dirty, bool all, bool rayMarch) {
  GridGpu* G = gpuOf(h);
  if (!G) return;
  // palette: sRGB bytes -> linear colours
  u64 ph = g.palette.empty() ? 0 : hashString(std::string_view((const char*)g.palette.data(), g.palette.size() * 4));
  if (ph != G->palHash) {
    G->palHash = ph;
    G->hasPal = !g.palette.empty();
    if (G->hasPal) {
      std::vector<vec4> c(256, vec4(0.5f, 0.5f, 0.5f, 1));
      for (size_t i = 0; i < g.palette.size() && i < 256; i++) {
        u32 p = g.palette[i];
        c[i] = vec4(glm::pow(vec3(p & 255, (p >> 8) & 255, (p >> 16) & 255) / 255.0f, vec3(2.2f)), 1);
      }
      if (!G->palUbo) {
        glCreateBuffers(1, &G->palUbo);
        glNamedBufferStorage(G->palUbo, 4096, nullptr, GL_DYNAMIC_STORAGE_BIT);
      }
      glNamedBufferSubData(G->palUbo, 0, 4096, c.data());
    }
  }
  if (!rayMarch) {
    if (G->ray) G->freeVolume();
    return;
  }
  if (g.count() == 0) {
    if (G->ray) G->freeVolume();
    return;
  }
  // the brick map must cover the grid (whole 32^3 regions); grow it with a region of margin when it does not
  ivec3 mn, mx;
  g.bounds(mn, mx);
  ivec3 lo = (mn >> 5) * 4, hi = ((mx >> 5) + 1) * 4;   // bricks
  bool fits = G->ray && glm::all(glm::greaterThanEqual(lo, G->org)) && glm::all(glm::lessThanEqual(hi, G->org + G->dims));
  std::vector<u8> block(VoxelGrid::MC * VoxelGrid::MC * VoxelGrid::MC);
  if (!fits || all) {
    ivec3 org = lo - 4, dims = hi - lo + 8;
    if (G->ray && fits) org = G->org, dims = G->dims;
    allocVolume(*G, org, dims);
    for (ivec3 mc : g.meshChunks()) syncChunk(*G, g, mc, block, false);
    uploadWholeMap(*G);
  } else
    for (ivec3 mc : dirty) {
      ivec3 b = mc * 4;
      if (glm::any(glm::lessThan(b, G->org)) || glm::any(glm::greaterThan(b + 4, G->org + G->dims))) continue;
      syncChunk(*G, g, mc, block, true);
    }
  flushSlots(*G);
}

// ---- drawing (render.cpp / render_pbr.cpp call these) ---------------------------------------------------------------
void voxelDrawGrids(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  gStats.shadowChunks = gStats.shadowAcc;   // this view's shadow passes ran just before
  gStats.shadowAcc = gStats.chunksDrawn = gStats.chunksCulled = gStats.rayGrids = 0;
  const FrameScene& sc = *f.sc;
  if (sc.grids.empty()) return;
  const Camera& cam = *f.cam;
  Shader& S = I.voxel;
  glUseProgram(S.prog);
  glBindVertexArray(I.vao);
  S.set("uMode", 1);
  S.set("uBlocks", 0);
  S.set("uLocalOrigin", vec3(0));
  S.set("uTint", vec4(1));
  bool anyRay = false;
  for (auto& gd : sc.grids) {
    if (gd.rayMarch) {
      anyRay = true;
      continue;
    }
    GridGpu* G = gpuOf(gd.gpu);
    if (!G || G->chunks.empty()) continue;
    mat4 M = gridModel(gd, cam);
    planetUniforms(S, f, gd.pos);
    S.set("uModel", M);
    S.set("uSelected", gd.entity && gd.entity == sc.selected ? 1.0f : 0.0f);
    bindPalette(S, G);
    int n = multiDraw(I, *G, [&](vec3 lo, vec3 hi) {
      bool in = f.fr.sphere(vec3(M * vec4((lo + hi) * 0.5f, 1.0f)), glm::length(hi - lo) * 0.5f);
      if (!in) gStats.chunksCulled++;
      return in;
    }, st.triangles, true);
    st.drawCalls += n > 0;
    gStats.chunksDrawn += n;
  }
  S.set("uUsePalette", 0);
  S.set("uSelected", 0.0f);
  glBindVertexArray(I.vao);   // (multiDraw's vertex pulling leaves the empty one bound)
  if (!anyRay || !shaders()) return;
  // ray-marched grids
  u32 box = renderer().unitBox();
  if (!box || box >= I.meshes.size()) return;
  GpuMesh& bm = I.meshes[box];
  glVertexArrayVertexBuffer(I.vao, 0, bm.vbo, 0, sizeof(VoxelVertex));
  glVertexArrayElementBuffer(I.vao, bm.ibo);
  const StarDraw* sun = f.hasSun ? &f.sunStar : nullptr;
  vec3 sunCol = sun ? sun->color * sun->intensity * 0.05f : vec3(0);
  float pixelAngle = 2.0f * std::tan(cam.fovY * 0.5f) / float(std::max(f.vt->size.y, 1));
  glEnable(GL_CULL_FACE);
  for (auto& gd : sc.grids) {
    GridGpu* G = gpuOf(gd.gpu);
    if (!gd.rayMarch || !G || !G->ray) continue;
    mat4 M = gridModel(gd, cam);
    vec3 mn, mx;
    volumeBox(*G, mn, mx);
    vec3 c = vec3(M * vec4((mn + mx) * 0.5f * gd.voxel, 1.0f));
    if (!f.fr.sphere(c, glm::length(mx - mn) * 0.5f * gd.voxel)) continue;
    vec3 camLocal = vec3(glm::inverse(M) * vec4(0, 0, 0, 1)) / gd.voxel;
    float margin = cam.nearZ * 2.0f / gd.voxel;
    bool inside = glm::all(glm::greaterThan(camLocal, mn - margin)) && glm::all(glm::lessThan(camLocal, mx + margin));
    Shader& R = inside ? gRmInside : gRm;
    glUseProgram(R.prog);
    glCullFace(inside ? GL_FRONT : GL_BACK);
    rayUniforms(R, *G, gd, M, f.VP, vec2(f.vt->size));
    planetUniforms(R, f, gd.pos);
    R.set("uPixelAngle", pixelAngle);
    R.set("uOrthoTexel", 0.0f);
    R.set("uLodBias", 1.0f);
    R.set("uSunColor", sunCol);
    R.set("uAmbient", f.rs->ambient);
    R.set("uDebugView", f.rs->debugView);
    R.set("uSelected", gd.entity && gd.entity == sc.selected ? 1.0f : 0.0f);
    R.set("uAO", 1);
    bindPalette(R, G);
    glDrawElements(GL_TRIANGLES, bm.solid, GL_UNSIGNED_INT, nullptr);
    st.drawCalls++;
    gStats.rayGrids++;
  }
  glCullFace(GL_BACK);
  glUseProgram(S.prog);
}

void voxelDrawGridShadows(Renderer::Impl& I, FrameCtx& f, RenderStats& st, const mat4& VP, const std::function<bool(vec3, float)>& keep) {
  const FrameScene& sc = *f.sc;
  if (sc.grids.empty()) return;
  const Camera& cam = *f.cam;
  Shader& V = I.voxelShadow;
  bool anyRay = false;
  glBindVertexArray(I.vao);
  for (auto& gd : sc.grids) {
    if (!gd.castShadows) continue;
    if (gd.rayMarch) {
      anyRay = true;
      continue;
    }
    GridGpu* G = gpuOf(gd.gpu);
    if (!G || G->chunks.empty()) continue;
    mat4 M = gridModel(gd, cam);
    V.set("uModel", M);
    size_t tris = 0;
    int n = multiDraw(I, *G, [&](vec3 lo, vec3 hi) { return keep(vec3(M * vec4((lo + hi) * 0.5f, 1.0f)), glm::length(hi - lo) * 0.5f); }, tris, false);
    st.shadowDraws += n > 0;
    gStats.shadowAcc += n;
  }
  if (!anyRay || !shaders()) return;
  u32 box = renderer().unitBox();
  if (!box || box >= I.meshes.size()) return;
  GpuMesh& bm = I.meshes[box];
  glVertexArrayVertexBuffer(I.vao, 0, bm.vbo, 0, sizeof(VoxelVertex));
  glVertexArrayElementBuffer(I.vao, bm.ibo);
  GLint vp[4];
  glGetIntegerv(GL_VIEWPORT, vp);
  bool ortho = std::abs(VP[0][3]) < 1e-7f && std::abs(VP[1][3]) < 1e-7f && std::abs(VP[2][3]) < 1e-7f;
  vec3 row0(VP[0][0], VP[1][0], VP[2][0]), row2(VP[0][2], VP[1][2], VP[2][2]);
  Shader& R = gRmShadow;
  glUseProgram(R.prog);
  if (ortho) glEnable(GL_CULL_FACE), glCullFace(GL_BACK);
  for (auto& gd : sc.grids) {
    GridGpu* G = gpuOf(gd.gpu);
    if (!gd.castShadows || !gd.rayMarch || !G || !G->ray) continue;
    mat4 M = gridModel(gd, cam);
    vec3 mn, mx;
    volumeBox(*G, mn, mx);
    if (!keep(vec3(M * vec4((mn + mx) * 0.5f * gd.voxel, 1.0f)), glm::length(mx - mn) * 0.5f * gd.voxel)) continue;
    rayUniforms(R, *G, gd, M, VP, vec2(vp[2], vp[3]));
    R.set("uOrtho", ortho ? 1 : 0);
    R.set("uOrthoTexel", ortho ? 2.0f / (glm::length(row0) * float(std::max(vp[2], 1))) : 0.0f);
    R.set("uPixelAngle", ortho ? 0.0f : 2.0f / float(std::max(vp[2], 1)));
    R.set("uLodBias", 2.0f);   // shadows take one level less detail than the view
    R.set("uDepthBias", ortho ? glm::length(row2) * gd.voxel * 1.0f : 2e-5f);
    glDrawElements(GL_TRIANGLES, bm.solid, GL_UNSIGNED_INT, nullptr);
    st.shadowDraws++;
  }
  if (ortho) glDisable(GL_CULL_FACE);
  glUseProgram(V.prog);
}

// (polishB) building grids into a GI cascade's voxels (render_gi.cpp): voxel.glsl's VOXELIZE variant, chunks in `keep`
// (ray-marched grids are left out)
void voxelGridsVoxelize(Renderer::Impl& I, FrameCtx& f, Shader& S, const std::function<bool(vec3, float)>& keep) {
  const FrameScene& sc = *f.sc;
  if (sc.grids.empty() || !S.prog) return;
  const Camera& cam = *f.cam;
  glUseProgram(S.prog);
  S.set("uMode", 1);
  S.set("uBlocks", 0);
  S.set("uLocalOrigin", vec3(0));
  S.set("uTint", vec4(1));
  S.set("uSelected", 0.0f);
  for (auto& gd : sc.grids) {
    if (gd.rayMarch) continue;
    GridGpu* G = gpuOf(gd.gpu);
    if (!G || G->chunks.empty()) continue;
    mat4 M = gridModel(gd, cam);
    planetUniforms(S, f, gd.pos);
    S.set("uModel", M);
    bindPalette(S, G);
    size_t tris = 0;
    multiDraw(I, *G, [&](vec3 lo, vec3 hi) { return keep(vec3(M * vec4((lo + hi) * 0.5f, 1.0f)), glm::length(hi - lo) * 0.5f); }, tris, true);
  }
  S.set("uUsePalette", 0);
  glBindVertexArray(I.vao);
}

json voxelRenderStats() {
  return {{"gridChunksDrawn", gStats.chunksDrawn}, {"gridChunksCulled", gStats.chunksCulled}, {"rayMarchedGrids", gStats.rayGrids},
          {"gridShadowChunks", gStats.shadowChunks}};
}

}  // namespace kosmos
