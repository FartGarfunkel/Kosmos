// voxel_grid.cpp: VoxelGrid storage (see voxel.h): sparse 16^3 chunks (uniform chunks keep no array), dirty 32^3 mesh
// chunks, bulk fills, dense extraction for the meshing jobs, greedy boxes for physics, a chunk-skipping ray cast, the
// whole-grid mesher (small grids, navigation), the dense greedy cube mesher (big grids), JSON (old scenes) and the
// compact binary format.
//
// Binary format "KVX1" (Grid saves, network spawns, `voxel.export` of native grids):
//   "KVX1" | u32 raw size | zlib deflate of:
//     f32 voxel | u8 style | u8 flags (1 = palette) | [varint n, n x u32 RGBA] | varint chunk count |
//     per chunk, in key order: zigzag varint dx dy dz (from the previous chunk) | u8 kind | payload
//       kind 0: uniform, u8 material
//       kind 1: local palette: u8 count (2..16), count x u8 material, then 4096 indices packed at 1, 2 or 4 bits
//       kind 2: raw, 4096 bytes
#include <optional>
#include "voxel.h"

#include <miniz.h>

#include <algorithm>

namespace kosmos {

static constexpr int GC = VoxelGrid::GC, GC3 = GC * GC * GC, MC = VoxelGrid::MC;
static inline int cidx(ivec3 l) { return (l.z * GC + l.y) * GC + l.x; }

u64 VoxelGrid::key(ivec3 c) { return (u64(u32(c.x) & 0x1fffff) << 42) | (u64(u32(c.y) & 0x1fffff) << 21) | u64(u32(c.z) & 0x1fffff); }
ivec3 VoxelGrid::unkey(u64 k) {
  ivec3 c(int(k >> 42), int((k >> 21) & 0x1fffff), int(k & 0x1fffff));
  for (int i = 0; i < 3; i++)
    if (c[i] & 0x100000) c[i] -= 0x200000;   // sign-extend 21 bits
  return c;
}
static bool keyLess(ivec3 a, ivec3 b) { return a.z != b.z ? a.z < b.z : a.y != b.y ? a.y < b.y : a.x < b.x; }

void VoxelGrid::Chunk::dense() {
  if (v) return;
  std::unique_ptr<u8[]> d(new u8[GC3]);
  if (pk) {
    for (int i = 0; i < GC3; i++) d[i] = at(i);   // (decoded from pk: v is still empty)
    pk.reset();
    bits = npal = 0;
  } else memset(d.get(), uni, GC3);
  v = std::move(d);
}
bool VoxelGrid::Chunk::pack() {
  if (!v) return true;
  u8 slot[256];
  memset(slot, 0xff, sizeof slot);
  u8 p[16];
  int np = 0;
  for (int i = 0; i < GC3; i++)
    if (slot[v[i]] == 0xff) {
      if (np == 16) return false;
      slot[v[i]] = (u8)np;
      p[np++] = v[i];
    }
  if (np == 1) {   // one material everywhere (empty chunks never exist)
    uni = p[0];
    v.reset();
    return true;
  }
  int b = np <= 2 ? 1 : np <= 4 ? 2 : 4;
  std::unique_ptr<u8[]> q(new u8[GC3 * b / 8]());
  for (int i = 0; i < GC3; i++) {
    int o = i * b;
    q[o >> 3] |= u8(slot[v[i]] << (o & 7));
  }
  memcpy(pal, p, np);
  npal = (u8)np, bits = (u8)b;
  pk = std::move(q);
  v.reset();
  return true;
}

u8 VoxelGrid::get(ivec3 p) const {
  auto it = chunks_.find(key(p >> 4));
  if (it == chunks_.end()) return 0;
  return it->second.at(cidx(p & 15));
}

void VoxelGrid::markMeshDirty(ivec3 p) {
  ivec3 mc = p >> 5, l = p & 31;
  u64 k = key(mc);
  if (l.x >= 2 && l.y >= 2 && l.z >= 2 && l.x < MC - 2 && l.y < MC - 2 && l.z < MC - 2) {   // only its own chunk reads it
    if (k != lastDirtyKey_) dirtyMesh_.insert(k), lastDirtyKey_ = k;
    return;
  }
  ivec3 a(l.x < 2 ? -1 : 0, l.y < 2 ? -1 : 0, l.z < 2 ? -1 : 0), b(l.x >= MC - 2, l.y >= MC - 2, l.z >= MC - 2);
  for (int z = a.z; z <= b.z; z++)
    for (int y = a.y; y <= b.y; y++)
      for (int x = a.x; x <= b.x; x++) dirtyMesh_.insert(key(mc + ivec3(x, y, z)));
  lastDirtyKey_ = k;
}
void VoxelGrid::markMeshDirtyBox(ivec3 lo, ivec3 hi) {
  ivec3 a = (lo - 2) >> 5, b = (hi + 2) >> 5;
  for (int z = a.z; z <= b.z; z++)
    for (int y = a.y; y <= b.y; y++)
      for (int x = a.x; x <= b.x; x++) dirtyMesh_.insert(key(ivec3(x, y, z)));
  lastDirtyKey_ = ~0ull;
}

void VoxelGrid::set(ivec3 p, u8 m) {
  u64 k = key(p >> 4);
  auto it = chunks_.find(k);
  if (it == chunks_.end()) {
    if (!m) return;
    it = chunks_.emplace(k, Chunk{}).first;
    it->second.v.reset(new u8[GC3]());
    chunkAdded(p >> 4);
  }
  Chunk& ch = it->second;
  int i = cidx(p & 15);
  u8 old = ch.at(i);
  if (old == m) return;
  ch.dense();
  packAt_[k] = nowSeconds();
  ch.v[i] = m;
  int delta = (m != 0) - (old != 0);
  ch.n += delta;
  count_ += delta;
  dirty_ = true;
  rev_++;
  markMeshDirty(p);
  if (!m && trackRemovals) {
    if (removed_.size() < (1u << 22)) removed_.push_back(p);
    else removedOverflow_ = true;
  }
  if (journal && journal->size() < 65536) journal->push_back({p, m});
  if (ch.n == 0) chunks_.erase(it), boundsValid_ = false;
}

// a shaped edit logged as itself (network: one small message), its cells not journaled one by one
struct OpScope {
  VoxelGrid& g;
  std::shared_ptr<std::vector<std::pair<ivec3, u8>>> keep;
  explicit OpScope(VoxelGrid& grid, const VoxelOp& op) : g(grid) {
    VoxelOp o = op;
    o.cellsBefore = g.journal ? (u32)g.journal->size() : 0;
    if (g.opJournal->size() < 4096) g.opJournal->push_back(o);
    keep = g.journal;
    g.journal.reset();
  }
  ~OpScope() { g.journal = keep; }
};
void VoxelGrid::apply(const VoxelOp& op) {
  if (op.kind == 0) fillBox(op.a, op.b, op.m);
  else fillSphere(op.c, op.r, op.m);
}
void VoxelGrid::fillBox(ivec3 a, ivec3 b, u8 m) {
  std::optional<OpScope> logged;
  if (opJournal) {
    VoxelOp op;
    op.kind = 0, op.a = a, op.b = b, op.m = m;
    logged.emplace(*this, op);
  }
  ivec3 lo = glm::min(a, b), hi = glm::max(a, b);
  bool slow = journal != nullptr;
  ivec3 c0 = lo >> 4, c1 = hi >> 4;
  for (int cz = c0.z; cz <= c1.z; cz++)
    for (int cy = c0.y; cy <= c1.y; cy++)
      for (int cx = c0.x; cx <= c1.x; cx++) {
        ivec3 c(cx, cy, cz), cb = c * GC;
        ivec3 l0 = glm::max(lo - cb, ivec3(0)), l1 = glm::min(hi - cb, ivec3(GC - 1));
        if (slow) {
          for (int z = l0.z; z <= l1.z; z++)
            for (int y = l0.y; y <= l1.y; y++)
              for (int x = l0.x; x <= l1.x; x++) set(cb + ivec3(x, y, z), m);
          continue;
        }
        u64 k = key(c);
        auto it = chunks_.find(k);
        if (it == chunks_.end()) {
          if (!m) continue;
          it = chunks_.emplace(k, Chunk{}).first;
          it->second.v.reset(new u8[GC3]());
          chunkAdded(c);
          packAt_[k] = nowSeconds();
        }
        Chunk& ch = it->second;
        bool full = l0 == ivec3(0) && l1 == ivec3(GC - 1);
        // removal seeds lie on the box's faces; a chunk that touches none of them can take the shortcut
        bool onFace = (m == 0 && trackRemovals) &&
                      (cb.x + l0.x == lo.x || cb.y + l0.y == lo.y || cb.z + l0.z == lo.z || cb.x + l1.x == hi.x || cb.y + l1.y == hi.y || cb.z + l1.z == hi.z);
        if (full && !onFace) {
          count_ += (m ? GC3 : 0) - ch.n;
          if (!m) {
            chunks_.erase(it);
            boundsValid_ = false;
            continue;
          }
          ch.v.reset(), ch.pk.reset();
          ch.bits = ch.npal = 0;
          ch.uni = m;
          ch.n = GC3;
          packAt_.erase(k);
          continue;
        }
        if (ch.uniform() && ch.uni == m) continue;
        ch.dense();
        packAt_[k] = nowSeconds();
        for (int z = l0.z; z <= l1.z; z++)
          for (int y = l0.y; y <= l1.y; y++)
            for (int x = l0.x; x <= l1.x; x++) {
              u8& v = ch.v[cidx(ivec3(x, y, z))];
              if (v == m) continue;
              int d = (m != 0) - (v != 0);
              ch.n += d, count_ += d;
              if (!m && trackRemovals) {
                ivec3 p = cb + ivec3(x, y, z);
                if (p.x == lo.x || p.y == lo.y || p.z == lo.z || p.x == hi.x || p.y == hi.y || p.z == hi.z) {
                  if (removed_.size() < (1u << 22)) removed_.push_back(p);
                  else removedOverflow_ = true;
                }
              }
              v = m;
            }
        if (ch.n == 0) chunks_.erase(it), boundsValid_ = false;
      }
  if (!slow) markMeshDirtyBox(lo, hi);
  dirty_ = true;
  rev_++;
}

void VoxelGrid::fillSphere(vec3 c, float r, u8 m) {
  std::optional<OpScope> logged;
  if (opJournal) {
    VoxelOp op;
    op.kind = 1, op.c = c, op.r = r, op.m = m;
    logged.emplace(*this, op);
  }
  ivec3 lo = ivec3(glm::floor(c - r)), hi = ivec3(glm::ceil(c + r));
  float r2 = r * r;
  auto inside = [&](ivec3 p) { return glm::distance2(vec3(p) + 0.5f, c) <= r2; };
  if (journal) {
    for (int z = lo.z; z <= hi.z; z++)
      for (int y = lo.y; y <= hi.y; y++)
        for (int x = lo.x; x <= hi.x; x++)
          if (inside({x, y, z})) set({x, y, z}, m);
    return;
  }
  ivec3 c0 = lo >> 4, c1 = hi >> 4;
  for (int cz = c0.z; cz <= c1.z; cz++)
    for (int cy = c0.y; cy <= c1.y; cy++)
      for (int cx = c0.x; cx <= c1.x; cx++) {
        ivec3 cc(cx, cy, cz), cb = cc * GC;
        ivec3 l0 = glm::max(lo - cb, ivec3(0)), l1 = glm::min(hi - cb, ivec3(GC - 1));
        u64 k = key(cc);
        auto it = chunks_.find(k);
        if (it == chunks_.end()) {
          if (!m) continue;
          bool any = false;   // don't make a chunk the sphere misses
          for (int z = l0.z; z <= l1.z && !any; z++)
            for (int y = l0.y; y <= l1.y && !any; y++)
              for (int x = l0.x; x <= l1.x && !any; x++) any = inside(cb + ivec3(x, y, z));
          if (!any) continue;
          it = chunks_.emplace(k, Chunk{}).first;
          it->second.v.reset(new u8[GC3]());
          chunkAdded(cc);
          packAt_[k] = nowSeconds();
        }
        Chunk& ch = it->second;
        bool full = true;
        for (int i = 0; i < 8 && full; i++) full = inside(cb + ivec3(i & 1 ? GC - 1 : 0, i & 2 ? GC - 1 : 0, i & 4 ? GC - 1 : 0));
        if (full && m == 0 && trackRemovals) full = false;   // seeds may lie anywhere near the sphere's surface
        if (full) {
          count_ += (m ? GC3 : 0) - ch.n;
          if (!m) {
            chunks_.erase(it);
            boundsValid_ = false;
            continue;
          }
          ch.v.reset(), ch.pk.reset();
          ch.bits = ch.npal = 0;
          ch.uni = m;
          ch.n = GC3;
          packAt_.erase(k);
          continue;
        }
        if (ch.uniform() && ch.uni == m) continue;
        ch.dense();
        packAt_[k] = nowSeconds();
        for (int z = l0.z; z <= l1.z; z++)
          for (int y = l0.y; y <= l1.y; y++)
            for (int x = l0.x; x <= l1.x; x++) {
              ivec3 p = cb + ivec3(x, y, z);
              if (!inside(p)) continue;
              u8& v = ch.v[cidx(ivec3(x, y, z))];
              if (v == m) continue;
              int d = (m != 0) - (v != 0);
              ch.n += d, count_ += d;
              if (!m && trackRemovals) {   // a seed source only if a neighbour stays outside the sphere
                bool edge = !inside(p + ivec3(1, 0, 0)) || !inside(p - ivec3(1, 0, 0)) || !inside(p + ivec3(0, 1, 0)) ||
                            !inside(p - ivec3(0, 1, 0)) || !inside(p + ivec3(0, 0, 1)) || !inside(p - ivec3(0, 0, 1));
                if (edge) {
                  if (removed_.size() < (1u << 22)) removed_.push_back(p);
                  else removedOverflow_ = true;
                }
              }
              v = m;
            }
        if (ch.n == 0) chunks_.erase(it), boundsValid_ = false;
      }
  markMeshDirtyBox(lo, hi);
  dirty_ = true;
  rev_++;
}

void VoxelGrid::bounds(ivec3& mn, ivec3& mx) const {
  if (!boundsValid_) {
    bmin_ = ivec3(INT32_MAX);
    bmax_ = ivec3(INT32_MIN);
    for (auto& [k, ch] : chunks_) {
      ivec3 c = unkey(k);
      bmin_ = glm::min(bmin_, c * GC);
      bmax_ = glm::max(bmax_, c * GC + GC - 1);
    }
    boundsValid_ = true;
  }
  mn = bmin_, mx = bmax_;
}
void VoxelGrid::tightBounds(ivec3& mn, ivec3& mx) const {
  mn = ivec3(INT32_MAX);
  mx = ivec3(INT32_MIN);
  for (auto& [k, ch] : chunks_) {
    ivec3 cb = unkey(k) * GC;
    if (ch.uniform()) {
      mn = glm::min(mn, cb), mx = glm::max(mx, cb + GC - 1);
      continue;
    }
    for (int z = 0; z < GC; z++)
      for (int y = 0; y < GC; y++)
        for (int x = 0; x < GC; x++)
          if (ch.at(cidx({x, y, z}))) mn = glm::min(mn, cb + ivec3(x, y, z)), mx = glm::max(mx, cb + ivec3(x, y, z));
  }
}

void VoxelGrid::clear() {
  chunks_.clear();
  packAt_.clear();
  boundsValid_ = false;
  count_ = 0;
  removed_.clear();
  markDirty();
}
size_t VoxelGrid::memoryBytes() const {
  size_t b = sizeof(*this) + chunks_.bucket_count() * sizeof(void*) + chunks_.size() * (sizeof(Chunk) + 32);
  for (auto& [k, ch] : chunks_) {
    if (ch.v) b += GC3;
    if (ch.pk) b += GC3 * ch.bits / 8;
  }
  return b + dirtyMesh_.size() * 24 + packAt_.size() * 32 + removed_.capacity() * sizeof(ivec3);
}
bool VoxelGrid::takeDirty(std::vector<ivec3>& out) {
  bool all = allDirty_;
  out.clear();
  out.reserve(dirtyMesh_.size());
  for (u64 k : dirtyMesh_) out.push_back(unkey(k));
  std::sort(out.begin(), out.end(), keyLess);
  dirtyMesh_.clear();
  allDirty_ = false;
  lastDirtyKey_ = ~0ull;
  return all;
}
std::vector<ivec3> VoxelGrid::meshChunks() const {
  std::vector<ivec3> r;
  r.reserve(chunks_.size() / 4 + 1);
  for (auto& [k, ch] : chunks_) r.push_back(unkey(k) >> 1);   // MC = 2 GC
  std::sort(r.begin(), r.end(), keyLess);
  r.erase(std::unique(r.begin(), r.end()), r.end());
  return r;
}
std::vector<ivec3> VoxelGrid::chunkCoords() const {
  std::vector<ivec3> r;
  r.reserve(chunks_.size());
  for (auto& [k, ch] : chunks_) r.push_back(unkey(k));
  std::sort(r.begin(), r.end(), keyLess);
  return r;
}
const u8* VoxelGrid::chunkData(ivec3 c, u8& uniform, u8* scratch) const {
  auto it = chunks_.find(key(c));
  uniform = 0;
  if (it == chunks_.end()) return nullptr;
  const Chunk& ch = it->second;
  uniform = ch.uni;
  if (ch.v) return ch.v.get();
  if (!ch.pk) return nullptr;
  for (int i = 0; i < GC3; i++) scratch[i] = ch.at(i);
  return scratch;
}
void VoxelGrid::extract(ivec3 o, ivec3 size, u8* out) const {
  memset(out, 0, (size_t)size.x * size.y * size.z);
  ivec3 hi = o + size - 1, c0 = o >> 4, c1 = hi >> 4;
  for (int cz = c0.z; cz <= c1.z; cz++)
    for (int cy = c0.y; cy <= c1.y; cy++)
      for (int cx = c0.x; cx <= c1.x; cx++) {
        auto it = chunks_.find(key({cx, cy, cz}));
        if (it == chunks_.end()) continue;
        const Chunk& ch = it->second;
        ivec3 cb = ivec3(cx, cy, cz) * GC, l0 = glm::max(o, cb), l1 = glm::min(hi, cb + GC - 1);
        int len = l1.x - l0.x + 1;
        for (int z = l0.z; z <= l1.z; z++)
          for (int y = l0.y; y <= l1.y; y++) {
            u8* dst = out + ((size_t)(z - o.z) * size.y + (y - o.y)) * size.x + (l0.x - o.x);
            if (ch.v) memcpy(dst, &ch.v[cidx(ivec3(l0.x, y, z) - cb)], len);
            else if (ch.pk) {
              int i0 = cidx(ivec3(l0.x, y, z) - cb);
              for (int x = 0; x < len; x++) dst[x] = ch.at(i0 + x);
            } else memset(dst, ch.uni, len);
          }
      }
}
void VoxelGrid::compact() {
  for (auto& [k, ch] : chunks_) ch.pack();
  packAt_.clear();
}
void VoxelGrid::packIdle(double now, double after) {
  for (auto it = packAt_.begin(); it != packAt_.end();) {
    if (now - it->second < after) {
      ++it;
      continue;
    }
    auto c = chunks_.find(it->first);
    if (c != chunks_.end()) c->second.pack();
    it = packAt_.erase(it);
  }
}

// ---- greedy boxes ---------------------------------------------------------------------------------------------------
// solid cells of a dense block (x fastest) -> boxes (merged regardless of material, like the old per-chunk boxes)
void voxelGreedyBoxes(const u8* d, ivec3 size, ivec3 offset, std::vector<VoxelGrid::Box>& out) {
  std::vector<u8> done((size_t)size.x * size.y * size.z, 0);
  auto at = [&](int x, int y, int z) { return ((size_t)z * size.y + y) * size.x + x; };
  auto free_ = [&](int x, int y, int z) { size_t i = at(x, y, z); return d[i] && !done[i]; };
  for (int z = 0; z < size.z; z++)
    for (int y = 0; y < size.y; y++)
      for (int x = 0; x < size.x; x++) {
        if (!free_(x, y, z)) continue;
        int x1 = x, y1 = y, z1 = z;
        while (x1 + 1 < size.x && free_(x1 + 1, y, z)) x1++;
        auto rowOk = [&](int yy, int zz) {
          for (int xx = x; xx <= x1; xx++)
            if (!free_(xx, yy, zz)) return false;
          return true;
        };
        while (y1 + 1 < size.y && rowOk(y1 + 1, z)) y1++;
        for (;;) {
          if (z1 + 1 >= size.z) break;
          bool ok = true;
          for (int yy = y; yy <= y1 && ok; yy++) ok = rowOk(yy, z1 + 1);
          if (!ok) break;
          z1++;
        }
        for (int zz = z; zz <= z1; zz++)
          for (int yy = y; yy <= y1; yy++) memset(&done[at(x, yy, zz)], 1, x1 - x + 1);
        out.push_back({offset + ivec3(x, y, z), offset + ivec3(x1, y1, z1), d[at(x, y, z)]});
      }
}
std::vector<VoxelGrid::Box> VoxelGrid::boxes() const {
  std::vector<Box> r;
  std::vector<u8> tmp(GC3);
  for (ivec3 c : chunkCoords()) {
    u8 uni;
    const u8* v = chunkData(c, uni, tmp.data());
    if (!v) {
      r.push_back({c * GC, c * GC + GC - 1, uni});
      continue;
    }
    voxelGreedyBoxes(v, ivec3(GC), c * GC, r);
  }
  return r;
}
void VoxelGrid::boxesIn(ivec3 lo, ivec3 size, std::vector<Box>& out) const {
  std::vector<u8> d((size_t)size.x * size.y * size.z);
  extract(lo, size, d.data());
  voxelGreedyBoxes(d.data(), size, lo, out);
}

// ---- ray cast: voxel DDA that jumps over missing chunks -------------------------------------------------------------
bool VoxelGrid::raycast(vec3 o, vec3 dir, float maxDist, ivec3& hit, ivec3& before, float* distOut) const {
  if (count_ == 0 || glm::length2(dir) < 1e-20f) return false;
  vec3 d = glm::normalize(dir);
  vec3 p = o / voxel;
  ivec3 mn, mx;
  bounds(mn, mx);
  // clip the ray to the grid's box
  vec3 inv = 1.0f / glm::max(glm::abs(d), vec3(1e-9f)) * glm::sign(d + vec3(1e-30f));
  for (int i = 0; i < 3; i++)
    if (d[i] == 0.0f) inv[i] = 1e30f;
  vec3 t0 = (vec3(mn) - p) * inv, t1 = (vec3(mx + 1) - p) * inv;
  vec3 tn = glm::min(t0, t1), tf = glm::max(t0, t1);
  float tEnter = std::max(std::max(tn.x, tn.y), std::max(tn.z, 0.0f)), tExit = std::min(std::min(tf.x, tf.y), tf.z);
  float maxT = maxDist / voxel;
  if (tEnter > tExit || tEnter > maxT) return false;
  VoxelAccess acc(*this);
  ivec3 step = ivec3(glm::sign(d));
  vec3 adinv(std::abs(d.x) > 1e-9f ? 1.0f / std::abs(d.x) : 1e30f, std::abs(d.y) > 1e-9f ? 1.0f / std::abs(d.y) : 1e30f,
             std::abs(d.z) > 1e-9f ? 1.0f / std::abs(d.z) : 1e30f);
  float t = tEnter;
  int enterAxis = tn.x >= tn.y && tn.x >= tn.z ? 0 : tn.y >= tn.z ? 1 : 2;
  for (int restart = 0; restart < 4096; restart++) {
    vec3 q = p + d * (t + 1e-4f);
    ivec3 cell = ivec3(glm::floor(q));
    vec3 tMax;
    for (int i = 0; i < 3; i++) tMax[i] = t + (step[i] > 0 ? (cell[i] + 1 - q[i]) : (q[i] - cell[i])) * adinv[i];
    ivec3 prev = cell;
    prev[enterAxis] -= step[enterAxis];
    bool jumped = false;
    while (t <= std::min(maxT, tExit + 1e-3f)) {
      if (acc.get(cell)) {
        hit = cell;
        before = prev;
        if (distOut) *distOut = t * voxel;
        return true;
      }
      ivec3 ch = cell >> 4;
      if (acc.lastChunkEmpty()) {   // empty chunk: go to where the ray leaves it
        vec3 lo = vec3(ch * GC), hi = lo + float(GC);
        vec3 a = (lo - p) * inv, b = (hi - p) * inv;
        vec3 far = glm::max(a, b);
        float te = std::min(std::min(far.x, far.y), far.z);
        enterAxis = far.x <= far.y && far.x <= far.z ? 0 : far.y <= far.z ? 1 : 2;
        t = te;
        jumped = true;
        break;
      }
      prev = cell;
      int ax = tMax.x < tMax.y ? (tMax.x < tMax.z ? 0 : 2) : (tMax.y < tMax.z ? 1 : 2);
      t = tMax[ax];
      tMax[ax] += adinv[ax];
      cell[ax] += step[ax];
    }
    if (!jumped || t > std::min(maxT, tExit)) return false;
  }
  return false;
}

// ---- whole-grid mesh (small grids, navigation) -----------------------------------------------------------------------
void meshGridCubes(const u8* block, float voxel, vec3 origin, MeshData& out) {
  constexpr int N = SN;   // padded block side (MC + 4)
  auto B = [&](ivec3 l) { return block[((l.z + SPAD) * N + (l.y + SPAD)) * N + (l.x + SPAD)]; };
  u8 mask[MC * MC];
  for (int dir = 0; dir < 6; dir++) {
    int a = dir >> 1, sgn = (dir & 1) ? -1 : 1;
    int b = (a + 1) % 3, c = (a + 2) % 3;
    ivec3 ea(0);
    ea[a] = sgn;
    vec3 n(0);
    n[a] = (float)sgn;
    u32 pn = packNormal(n);
    for (int sl = 0; sl < MC; sl++) {
      bool any = false;
      for (int j = 0; j < MC; j++)
        for (int i = 0; i < MC; i++) {
          ivec3 l(0);
          l[a] = sl, l[b] = i, l[c] = j;
          u8 m = B(l);
          if (m && B(l + ea)) m = 0;
          mask[j * MC + i] = m;
          any |= m != 0;
        }
      if (!any) continue;
      for (int j = 0; j < MC; j++)
        for (int i = 0; i < MC;) {
          u8 m = mask[j * MC + i];
          if (!m) {
            i++;
            continue;
          }
          int w = 1, h = 1;
          while (i + w < MC && mask[j * MC + i + w] == m) w++;
          for (; j + h < MC; h++) {
            bool ok = true;
            for (int t = 0; t < w && ok; t++) ok = mask[(j + h) * MC + i + t] == m;
            if (!ok) break;
          }
          for (int jj = 0; jj < h; jj++) memset(&mask[(j + jj) * MC + i], 0, w);
          float pa = float(sl + (sgn > 0 ? 1 : 0));
          u32 base = (u32)out.verts.size();
          for (int q = 0; q < 4; q++) {
            vec3 p;
            p[a] = pa;
            p[b] = float(i + ((q == 1 || q == 2) ? w : 0));
            p[c] = float(j + ((q >= 2) ? h : 0));
            p = origin + p * voxel;
            out.verts.push_back({p.x, p.y, p.z, pn, m, 255, 0, 0});
            out.bmin = glm::min(out.bmin, p);
            out.bmax = glm::max(out.bmax, p);
          }
          if (sgn > 0) out.indices.insert(out.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
          else out.indices.insert(out.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
          i += w;
        }
    }
  }
  out.solidIndexCount = (u32)out.indices.size();
}

void gridSamples(const u8* block, float voxel, bool sharp, VoxelSamples& s) {
  constexpr int N = SN, N3 = SN * SN * SN;
  for (int i = 0; i < N3; i++) {
    s.m[i] = block[i];
    s.d[i] = block[i] ? -0.5f * voxel : 0.5f * voxel;
  }
  if (!sharp) return;
  // separable 3-tap sums of occupancy (the block's outer layer repeats itself)
  thread_local std::vector<float> a, b;
  a.resize(N3), b.resize(N3);
  auto at = [](int x, int y, int z) { return (z * N + y) * N + x; };
  for (int i = 0; i < N3; i++) a[i] = block[i] ? 1.0f : 0.0f;
  for (int z = 0; z < N; z++)
    for (int y = 0; y < N; y++)
      for (int x = 0; x < N; x++) b[at(x, y, z)] = a[at(std::max(x - 1, 0), y, z)] + a[at(x, y, z)] + a[at(std::min(x + 1, N - 1), y, z)];
  for (int z = 0; z < N; z++)
    for (int y = 0; y < N; y++)
      for (int x = 0; x < N; x++) a[at(x, y, z)] = b[at(x, std::max(y - 1, 0), z)] + b[at(x, y, z)] + b[at(x, std::min(y + 1, N - 1), z)];
  for (int z = 0; z < N; z++)
    for (int y = 0; y < N; y++)
      for (int x = 0; x < N; x++) {
        int i = at(x, y, z);
        float sum27 = a[at(x, y, std::max(z - 1, 0))] + a[i] + a[at(x, y, std::min(z + 1, N - 1))];
        float c = block[i] ? 1.0f : 0.0f;
        float occ = 0.6f * c + 0.4f * (sum27 - c) / 26.0f;
        s.d[i] = (0.5f - occ) * voxel;
      }
}

void VoxelGrid::mesh(MeshData& out) const {
  out.clear();
  if (count_ == 0) return;
  auto samples = std::make_unique<VoxelSamples>();
  std::vector<u8> block(SN * SN * SN);
  MeshData part;
  for (ivec3 mc : meshChunks()) {
    ivec3 o = mc * MC;
    extract(o - SPAD, ivec3(SN), block.data());
    if (style == GridStyle::Cubes) {
      meshGridCubes(block.data(), voxel, vec3(o) * voxel, out);
      continue;
    }
    // smooth / sharp: an occupancy field over voxel centres
    if (style == GridStyle::Sharp) meshGridSharp(block.data(), voxel, part);
    else {
      gridSamples(block.data(), voxel, false, *samples);
      meshSurfaceNets(*samples, voxel, false, part);
    }
    u32 base = (u32)out.verts.size();
    vec3 off = (vec3(o) + 0.5f) * voxel;   // samples sit at voxel centres
    for (auto v : part.verts) {
      v.x += off.x, v.y += off.y, v.z += off.z;
      out.verts.push_back(v);
      out.bmin = glm::min(out.bmin, vec3(v.x, v.y, v.z));
      out.bmax = glm::max(out.bmax, vec3(v.x, v.y, v.z));
    }
    for (u32 i : part.indices) out.indices.push_back(base + i);
  }
  out.solidIndexCount = (u32)out.indices.size();
}

// ---- JSON (old scenes) ----------------------------------------------------------------------------------------------
json VoxelGrid::toJson() const {
  json j;
  j["voxel"] = voxel;
  j["style"] = (int)style;
  json cs = json::array();
  std::vector<u8> tmp(GC3);
  for (ivec3 c : chunkCoords()) {
    u8 uni;
    const u8* v = chunkData(c, uni, tmp.data());
    json rle = json::array();
    if (!v) rle = json::array({uni, GC3});
    else
      for (int i = 0; i < GC3;) {
        int run = 1;
        while (i + run < GC3 && v[i + run] == v[i]) run++;
        rle.push_back(v[i]);
        rle.push_back(run);
        i += run;
      }
    cs.push_back({{"c", {c.x, c.y, c.z}}, {"rle", rle}});
  }
  j["chunks"] = cs;
  if (!palette.empty()) j["palette"] = palette;
  return j;
}
void VoxelGrid::fromJson(const json& j) {
  chunks_.clear();
  packAt_.clear();
  boundsValid_ = false;
  count_ = 0;
  voxel = j.value("voxel", 0.25f);
  style = (GridStyle)std::min(j.value("style", 0), 2);
  palette.clear();
  if (j.contains("palette") && j["palette"].is_array())
    for (auto& c : j["palette"]) palette.push_back(c.get<u32>());
  if (j.contains("chunks"))
    for (auto& e : j["chunks"]) {
      ivec3 c(e["c"][0].get<int>(), e["c"][1].get<int>(), e["c"][2].get<int>());
      Chunk ch;
      ch.v.reset(new u8[GC3]());
      int i = 0;
      auto& rle = e["rle"];
      for (size_t r = 0; r + 1 < rle.size(); r += 2) {
        u8 v = (u8)rle[r].get<int>();
        int run = rle[r + 1].get<int>();
        for (int t = 0; t < run && i < GC3; t++) ch.v[i++] = v;
      }
      for (int t = 0; t < GC3; t++) ch.n += ch.v[t] != 0;
      count_ += ch.n;
      if (ch.n) chunks_[key(c)] = std::move(ch);
    }
  compact();
  markDirty();
}

// ---- binary ---------------------------------------------------------------------------------------------------------
namespace {
struct Out {
  std::vector<u8> b;
  void u8_(u8 v) { b.push_back(v); }
  void var(u64 v) {
    while (v >= 0x80) b.push_back(u8(v | 0x80)), v >>= 7;
    b.push_back(u8(v));
  }
  void svar(i64 v) { var((u64(v) << 1) ^ u64(v >> 63)); }
  void raw(const void* p, size_t n) { b.insert(b.end(), (const u8*)p, (const u8*)p + n); }
};
struct In {
  const u8* p;
  const u8* e;
  bool ok = true;
  u8 u8_() {
    if (p >= e) return ok = false, 0;
    return *p++;
  }
  u64 var() {
    u64 v = 0;
    for (int s = 0; s < 64; s += 7) {
      u8 c = u8_();
      v |= u64(c & 0x7f) << s;
      if (!(c & 0x80)) return v;
    }
    ok = false;
    return 0;
  }
  i64 svar() {
    u64 v = var();
    return i64(v >> 1) ^ -i64(v & 1);
  }
  bool raw(void* d, size_t n) {
    if (size_t(e - p) < n) return ok = false;
    memcpy(d, p, n);
    p += n;
    return true;
  }
};
}  // namespace

std::vector<u8> VoxelGrid::toBinary() const {
  Out o;
  o.raw(&voxel, 4);
  o.u8_((u8)style);
  o.u8_(palette.empty() ? 0 : 1);
  if (!palette.empty()) {
    o.var(palette.size());
    o.raw(palette.data(), palette.size() * 4);
  }
  auto cs = chunkCoords();
  o.var(cs.size());
  ivec3 prev(0);
  std::vector<u8> tmp(GC3);
  for (ivec3 c : cs) {
    o.svar(c.x - prev.x), o.svar(c.y - prev.y), o.svar(c.z - prev.z);
    prev = c;
    u8 uni;
    const u8* v = chunkData(c, uni, tmp.data());
    if (!v) {
      o.u8_(0), o.u8_(uni);
      continue;
    }
    u8 pal[16];
    int np = 0;
    bool fits = true;
    u8 slot[256];
    memset(slot, 0xff, sizeof slot);
    for (int i = 0; i < GC3 && fits; i++)
      if (slot[v[i]] == 0xff) {
        if (np == 16) fits = false;
        else slot[v[i]] = (u8)np, pal[np++] = v[i];
      }
    if (!fits) {
      o.u8_(2);
      o.raw(v, GC3);
      continue;
    }
    int bits = np <= 2 ? 1 : np <= 4 ? 2 : 4, per = 8 / bits;
    o.u8_(1);
    o.u8_((u8)np);
    o.raw(pal, np);
    for (int i = 0; i < GC3; i += per) {
      u8 byte = 0;
      for (int k = 0; k < per; k++) byte |= u8(slot[v[i + k]] << (k * bits));
      o.u8_(byte);
    }
  }
  mz_ulong n = mz_compressBound((mz_ulong)o.b.size());
  std::vector<u8> out(8 + n);
  memcpy(out.data(), "KVX1", 4);
  u32 rawSize = (u32)o.b.size();
  memcpy(out.data() + 4, &rawSize, 4);
  if (mz_compress2(out.data() + 8, &n, o.b.data(), (mz_ulong)o.b.size(), 6) != MZ_OK) return {};
  out.resize(8 + n);
  return out;
}

bool VoxelGrid::fromBinary(const u8* data, size_t size) {
  if (size < 8 || memcmp(data, "KVX1", 4) != 0) return false;
  u32 rawSize;
  memcpy(&rawSize, data + 4, 4);
  if (rawSize > (1u << 30)) return false;
  std::vector<u8> raw(rawSize);
  mz_ulong n = rawSize;
  if (mz_uncompress(raw.data(), &n, data + 8, (mz_ulong)(size - 8)) != MZ_OK || n != rawSize) return false;
  In in{raw.data(), raw.data() + raw.size()};
  float vx;
  in.raw(&vx, 4);
  u8 st = in.u8_(), flags = in.u8_();
  std::vector<u32> pal;
  if (flags & 1) {
    u64 np = in.var();
    if (np > 256) return false;
    pal.resize(np);
    in.raw(pal.data(), np * 4);
  }
  u64 nc = in.var();
  if (!in.ok || nc > (1u << 24)) return false;
  std::unordered_map<u64, Chunk> cs;
  int total = 0;
  ivec3 prev(0);
  for (u64 k = 0; k < nc && in.ok; k++) {
    int dx = (int)in.svar(), dy = (int)in.svar(), dz = (int)in.svar();   // (one at a time: argument order is unspecified)
    ivec3 c = prev + ivec3(dx, dy, dz);
    prev = c;
    Chunk ch;
    u8 kind = in.u8_();
    if (kind == 0) {
      ch.uni = in.u8_();
      ch.n = ch.uni ? GC3 : 0;
    } else if (kind == 1) {
      int np = in.u8_();
      if (np < 1 || np > 16) return false;
      u8 p[16];
      in.raw(p, np);
      int bits = np <= 2 ? 1 : np <= 4 ? 2 : 4, per = 8 / bits;
      ch.v.reset(new u8[GC3]);
      for (int i = 0; i < GC3; i += per) {
        u8 byte = in.u8_();
        for (int t = 0; t < per; t++) ch.v[i + t] = p[std::min((byte >> (t * bits)) & ((1 << bits) - 1), np - 1)];
      }
    } else if (kind == 2) {
      ch.v.reset(new u8[GC3]);
      in.raw(ch.v.get(), GC3);
    } else return false;
    if (ch.v)
      for (int i = 0; i < GC3; i++) ch.n += ch.v[i] != 0;
    total += ch.n;
    if (ch.n) cs[key(c)] = std::move(ch);
  }
  if (!in.ok) return false;
  // same voxel size and style (undo, play/stop): only chunks whose contents differ re-mesh
  bool diff = vx == voxel && std::min<int>(st, 2) == (int)style && !chunks_.empty();
  if (diff) {
    auto same = [](const Chunk& a, const Chunk& b) {
      if (a.n != b.n) return false;
      if (a.uniform() && b.uniform()) return a.uni == b.uni;
      for (int i = 0; i < GC3; i++)
        if (a.at(i) != b.at(i)) return false;
      return true;
    };
    for (auto& [k, ch] : chunks_) {
      auto it = cs.find(k);
      if (it == cs.end() || !same(ch, it->second)) markMeshDirtyBox(unkey(k) * GC, unkey(k) * GC + GC - 1);
    }
    for (auto& [k, ch] : cs)
      if (!chunks_.count(k)) markMeshDirtyBox(unkey(k) * GC, unkey(k) * GC + GC - 1);
  }
  chunks_ = std::move(cs);
  packAt_.clear();
  boundsValid_ = false;
  count_ = total;
  voxel = vx;
  style = (GridStyle)std::min<int>(st, 2);
  palette = std::move(pal);
  removed_.clear();
  compact();
  if (diff) dirty_ = true, rev_++;
  else markDirty();
  return true;
}

}  // namespace kosmos
