// terrain_bake.cpp: baking the edit log into per-chunk fields (docs/audit/B_world.md §5.4, item 6).
// A bake pass takes a cut in the log (edits older than the policy's keepSeconds), finds every chunk at every level of
// detail those edits reach (inside the terrain's shell), fills each one exactly as generation does (its previous bake,
// else the generator, plus the live edits up to the cut) on worker jobs, quantises it (terrainNodeKey -> BakedChunk) and
// then, on the main thread, retires the baked edits from the log. Nothing is re-meshed: the field is the same (to
// 1/256 voxel). A world store writes the new chunks to region files (worldstore.cpp).
// Mips: each level is its own exact fill (like the per-level replay it replaces), not a decimation of level 0, so a
// coarse chunk shows what it showed before the edits left the log (caves are skipped at coarse levels, surfaces are
// thickened; a decimated LOD0 copy would not match).
#include <miniz.h>

#include <algorithm>
#include <ctime>
#include <list>
#include <unordered_set>

#include "app.h"
#include "planet.h"
#include "terrain_edits.h"

namespace kosmos {

u64 terrainNodeKey(bool plane, int level, ivec3 c) {
  if (plane) {
    auto m = [](int v, u32 bits) { return u64(u32(v) & ((1u << bits) - 1)); };
    return (u64(level) << 59) | (m(c.y, 13) << 46) | (m(c.x, 23) << 23) | m(c.z, 23);
  }
  auto m = [](int v) { return u64(u32(v) & 0x7ffff); };
  return (u64(level) << 57) | (m(c.x) << 38) | (m(c.y) << 19) | m(c.z);
}

// ---- encoding -------------------------------------------------------------------------------------------------------------
static constexpr int NS = SN * SN * SN;
static constexpr size_t HEAD = 104;
static constexpr float BAKE_STEPS = 32.0f;   // d steps per voxel
static std::atomic<u64> g_bakeId{1};

static void w32(u8* p, u32 v) {
  for (int i = 0; i < 4; i++) p[i] = u8(v >> (i * 8));
}
static u32 r32(const u8* p) { return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24; }

std::shared_ptr<BakedChunk> encodeBaked(const VoxelSamples& s, int level, ivec3 c, float voxel, u64 seq, const u64* edited) {
  auto b = std::make_shared<BakedChunk>();
  b->id = g_bakeId++;
  b->seq = seq, b->level = level, b->c = c, b->voxel = voxel;
  if (edited) memcpy(b->edited, edited, sizeof b->edited);
  // planes: d (a +-4 voxel band in 1/32 voxel steps) as deltas along x, then materials: both deflate well
  std::vector<u8> raw((size_t)NS * 2);
  bool neg = false, pos = false;
  float k = BAKE_STEPS / voxel;
  for (int row = 0; row < SN * SN; row++) {
    i8 prev = 0;
    for (int x = 0; x < SN; x++) {
      int i = row * SN + x;
      float d = s.d[i];
      (d < 0 ? neg : pos) = true;
      // (never 0: the sign must survive, a sample exactly on the surface counts as air like d >= 0 does)
      int qi = std::clamp((int)std::lround(d * k), -127, 127);
      if (qi == 0) qi = d < 0 ? -1 : 0;
      i8 q = (i8)qi;
      raw[i] = u8(q - prev);
      prev = q;
      raw[NS + i] = s.m[i];
    }
  }
  b->surface = neg && pos;
  mz_ulong n = mz_compressBound((mz_ulong)raw.size());
  b->blob.resize(HEAD + n);
  u8* h = b->blob.data();
  memcpy(h, "KBC1", 4);
  h[4] = (u8)level, h[5] = b->surface ? 1 : 0, h[6] = h[7] = 0;
  w32(h + 8, (u32)c.x), w32(h + 12, (u32)c.y), w32(h + 16, (u32)c.z);
  memcpy(h + 20, &voxel, 4);
  w32(h + 24, (u32)seq), w32(h + 28, (u32)(seq >> 32));
  for (int i = 0; i < 8; i++) w32(h + 32 + i * 8, (u32)b->edited[i]), w32(h + 36 + i * 8, (u32)(b->edited[i] >> 32));
  w32(h + 96, (u32)raw.size());
  if (mz_compress2(h + HEAD, &n, raw.data(), (mz_ulong)raw.size(), 6) != MZ_OK) n = 0;
  w32(h + 100, (u32)n);
  b->blob.resize(HEAD + n);
  return b;
}

std::shared_ptr<const BakedChunk> decodeBakedBlob(const u8* d, size_t size) {
  if (size < HEAD || memcmp(d, "KBC1", 4) != 0) return nullptr;
  auto b = std::make_shared<BakedChunk>();
  b->id = g_bakeId++;
  b->level = d[4];
  b->surface = d[5] & 1;
  b->c = ivec3((i32)r32(d + 8), (i32)r32(d + 12), (i32)r32(d + 16));
  memcpy(&b->voxel, d + 20, 4);
  b->seq = u64(r32(d + 24)) | u64(r32(d + 28)) << 32;
  for (int i = 0; i < 8; i++) b->edited[i] = u64(r32(d + 32 + i * 8)) | u64(r32(d + 36 + i * 8)) << 32;
  if (r32(d + 96) != (u32)NS * 2 || HEAD + r32(d + 100) > size || !(b->voxel > 0)) return nullptr;
  b->blob.assign(d, d + HEAD + r32(d + 100));
  return b;
}

static std::shared_ptr<const BakedSamples> decodeSamples(const BakedChunk& b) {
  if (b.blob.size() < HEAD) return nullptr;
  std::vector<u8> raw((size_t)NS * 2);
  mz_ulong n = (mz_ulong)raw.size();
  if (mz_uncompress(raw.data(), &n, b.blob.data() + HEAD, (mz_ulong)(b.blob.size() - HEAD)) != MZ_OK || n != raw.size()) return nullptr;
  auto s = std::make_shared<BakedSamples>();
  s->d.resize(NS);
  s->m.assign(raw.begin() + NS, raw.end());
  for (int row = 0; row < SN * SN; row++) {
    u8 prev = 0;
    for (int x = 0; x < SN; x++) {
      int i = row * SN + x;
      prev = u8(prev + raw[i]);
      s->d[i] = (i8)prev;
    }
  }
  return s;
}

// decoded samples, most recently used kept
namespace {
struct SampleCache {
  std::mutex mu;
  std::list<u64> order;   // most recent first
  std::unordered_map<u64, std::pair<std::shared_ptr<const BakedSamples>, std::list<u64>::iterator>> map;
  size_t cap = 512;   // (~93 KB each)
};
SampleCache& cache() {
  static SampleCache c;
  return c;
}
}  // namespace

std::shared_ptr<const BakedSamples> bakedSamples(const BakedChunk& b) {
  SampleCache& C = cache();
  {
    std::lock_guard lk(C.mu);
    auto it = C.map.find(b.id);
    if (it != C.map.end()) {
      C.order.splice(C.order.begin(), C.order, it->second.second);
      return it->second.first;
    }
  }
  auto s = decodeSamples(b);   // (outside the lock: two threads may decode the same chunk once each)
  if (!s) return nullptr;
  std::lock_guard lk(C.mu);
  if (C.map.count(b.id)) return C.map[b.id].first;
  C.order.push_front(b.id);
  C.map[b.id] = {s, C.order.begin()};
  while (C.map.size() > C.cap) {
    C.map.erase(C.order.back());
    C.order.pop_back();
  }
  return s;
}

void bakedToSamples(const BakedChunk& b, VoxelSamples& s) {
  auto bs = bakedSamples(b);
  float k = b.voxel / BAKE_STEPS;
  if (!bs) {   // damaged: air (never seen in practice; the store checks CRCs)
    for (int i = 0; i < NS; i++) s.d[i] = b.voxel * 4, s.m[i] = 0;
    return;
  }
  for (int i = 0; i < NS; i++) s.d[i] = bs->d[i] * k, s.m[i] = bs->m[i];
}

// ---- layer queries --------------------------------------------------------------------------------------------------------
bool BakedLayer::edited(dvec3 p) const {
  double S = CHUNK * (double)voxel;
  ivec3 c = ivec3(glm::floor(p / S));
  const BakedChunk* b = ready(0, c);
  if (!b) return false;
  ivec3 l = glm::clamp(ivec3(glm::floor((p - dvec3(c) * S) / (voxel * 4.0))), ivec3(0), ivec3(7));
  int bit = (l.z * 8 + l.y) * 8 + l.x;
  return (b->edited[bit >> 6] >> (bit & 63)) & 1;
}

bool BakedLayer::density(dvec3 p, float& d, u64* seq) const {
  double S = CHUNK * (double)voxel;
  ivec3 c = ivec3(glm::floor(p / S));
  const BakedChunk* b = ready(0, c);
  if (!b) return false;
  auto bs = bakedSamples(*b);
  if (!bs) return false;
  dvec3 l = (p - dvec3(c) * S) / (double)voxel;
  ivec3 i = glm::clamp(ivec3(glm::floor(l)), ivec3(0), ivec3(CHUNK - 1));
  vec3 t = vec3(glm::clamp(l - dvec3(i), 0.0, 1.0));
  auto D = [&](int x, int y, int z) { return (float)bs->d[VoxelSamples::idx(i.x + x, i.y + y, i.z + z)]; };
  float x00 = glm::mix(D(0, 0, 0), D(1, 0, 0), t.x), x10 = glm::mix(D(0, 1, 0), D(1, 1, 0), t.x);
  float x01 = glm::mix(D(0, 0, 1), D(1, 0, 1), t.x), x11 = glm::mix(D(0, 1, 1), D(1, 1, 1), t.x);
  d = glm::mix(glm::mix(x00, x10, t.y), glm::mix(x01, x11, t.y), t.z) * (voxel / BAKE_STEPS);
  if (seq) *seq = b->seq;
  return true;
}

bool BakedLayer::material(dvec3 p, u8& m, u64* seq) const {
  double S = CHUNK * (double)voxel;
  ivec3 c = ivec3(glm::floor(p / S));
  const BakedChunk* b = ready(0, c);
  if (!b) return false;
  auto bs = bakedSamples(*b);
  if (!bs) return false;
  ivec3 i = glm::clamp(ivec3(glm::round((p - dvec3(c) * S) / (double)voxel)), ivec3(0), ivec3(CHUNK));
  m = bs->m[VoxelSamples::idx(i.x, i.y, i.z)];
  if (seq) *seq = b->seq;
  return true;
}

size_t BakedLayer::bytes() const {
  size_t n = 0;
  for (auto& [k, b] : chunks) n += b->blob.size();
  return n;
}

// ---- bake passes ----------------------------------------------------------------------------------------------------------
struct PlanetTerrain::BakePass {
  u64 cut = 0;
  std::shared_ptr<const EditList> snap;     // the log at the cut (last = cut)
  std::shared_ptr<const PlanetGen> gen;
  int rootLevel = 0;
  double c0 = 8;
  std::mutex mu;
  std::vector<std::shared_ptr<const BakedChunk>> done;
  std::vector<std::pair<int, ivec3>> missing;   // previous bakes not here yet (stubs): the pass waits for them
  std::atomic<int> left{1};                 // the planning job, then one per chunk
  std::atomic<bool> planned{false};
  double started = 0, cpuMs = 0;
  size_t chunks = 0;
  // the new layer (the old one + this pass's chunks) is put together on a job: copying a big layer's table is too
  // slow for the main thread. Done again if region arrivals changed the layer meanwhile.
  std::shared_ptr<const BakedLayer> base, layer;
  std::atomic<int> compose{0};              // 0 not yet, 1 on a job, 2 done
};

static bool inShell(const PlanetParams& p, double c0, int level, ivec3 c) {
  double S = c0 * double(1 << level);
  dvec3 lo = dvec3(c) * S, hi = lo + S;
  double m = p.voxel * double(1 << level) * 3;
  if (p.shape == TerrainShape::Plane) return lo.y <= p.maxHeight + m && hi.y >= -p.shellDepth() - m;
  double dmin = glm::length(glm::clamp(dvec3(0), lo, hi)), dmax = glm::length(glm::max(glm::abs(lo), glm::abs(hi)));
  return dmin <= p.radius + p.maxHeight + m && dmax >= p.radius - p.shellDepth() - m;
}

// the chunks at `level` whose padded sample box an edit's reach box meets (what fillChunk would apply it to)
static void chunksOf(const SdfEdit& e, double c0, float voxel0, int level, ivec3& a, ivec3& b) {
  double S = c0 * double(1 << level), pad = voxel0 * double(1 << level) * (SPAD + 1), r = e.reach();
  a = ivec3(glm::floor((e.center - r - pad) / S));
  b = ivec3(glm::floor((e.center + r + pad) / S));
}

void PlanetTerrain::bakeNow(bool all) {
  if (bakePass_ || edits_->count() == 0) return;
  double now = nowSeconds();
  u64 cut = edits_->last;
  if (!all)   // the newest edits stay live a while (undo in play, rapid re-digging)
    for (auto& [seq, t] : editTimes_)
      if (now - t < bake.keepSeconds) {
        cut = std::min(cut, seq);
        break;
      }
  if (cut <= edits_->first) return;
  auto bp = std::make_shared<BakePass>();
  auto snap = std::make_shared<EditList>(*edits_);
  snap->last = cut;   // (a frozen view: the index entries past the cut are skipped by every query)
  bp->snap = snap;
  bp->cut = cut;
  bp->gen = gen_;
  bp->rootLevel = rootLevel_;
  bp->c0 = c0_;
  bp->started = now;
  bakePass_ = bp;
  jobs().submit(
      [bp] {
        double t0 = nowSeconds();
        const EditList& L = *bp->snap;
        const PlanetParams& P = bp->gen->params();
        std::unordered_set<u64> seen;
        std::vector<std::pair<int, ivec3>> todo;
        for (u64 s = L.first; s < L.last; s++)
          for (int lv = 0; lv <= bp->rootLevel; lv++) {
            ivec3 a, b;
            chunksOf(L.at(s), bp->c0, P.voxel, lv, a, b);
            for (int z = a.z; z <= b.z; z++)
              for (int y = a.y; y <= b.y; y++)
                for (int x = a.x; x <= b.x; x++) {
                  ivec3 c(x, y, z);
                  if (!inShell(P, bp->c0, lv, c) || !seen.insert(terrainNodeKey(P.shape == TerrainShape::Plane, lv, c)).second) continue;
                  todo.push_back({lv, c});
                }
          }
        bp->chunks = todo.size();
        bp->left += (int)todo.size();
        for (auto& [lv, c] : todo)
          jobs().submit(
              [bp, lv = lv, c = c] {
                double t1 = nowSeconds();
                thread_local std::unique_ptr<VoxelSamples> s;
                if (!s) s = std::make_unique<VoxelSamples>();
                const PlanetParams& P = bp->gen->params();
                if (bp->snap->baked)
                  if (const BakedChunk* old = bp->snap->baked->find(lv, c); old && old->stub) {   // its ground is not here yet
                    std::lock_guard lk(bp->mu);
                    bp->missing.push_back({lv, c});
                    bp->left--;
                    return;
                  }
                float voxel = P.voxel * float(1 << lv);
                dvec3 origin = dvec3(c) * (bp->c0 * double(1 << lv));
                bp->gen->fillChunk(*s, origin, voxel, bp->snap.get(), true);
                u64 mask[8] = {};
                if (lv == 0) {   // which 4-voxel cells an edit reached (nothing grows there: scatter)
                  const EditList& L = *bp->snap;
                  if (L.baked)
                    if (const BakedChunk* old = L.baked->find(0, c)) memcpy(mask, old->edited, sizeof mask);
                  double cs = voxel * 4.0;
                  std::vector<const SdfEdit*> near;
                  L.query(origin, origin + bp->c0, near);
                  for (const SdfEdit* e : near) {
                    double rr = e->reach() + 0.3;
                    ivec3 a = glm::clamp(ivec3(glm::floor((e->center - rr - origin) / cs)), ivec3(0), ivec3(7));
                    ivec3 z = glm::clamp(ivec3(glm::floor((e->center + rr - origin) / cs)), ivec3(0), ivec3(7));
                    for (int k = a.z; k <= z.z; k++)
                      for (int j = a.y; j <= z.y; j++)
                        for (int i = a.x; i <= z.x; i++) {
                          dvec3 lo = origin + dvec3(i, j, k) * cs;
                          if (glm::distance(glm::clamp(e->center, lo, lo + cs), e->center) >= rr) continue;
                          int bit = (k * 8 + j) * 8 + i;
                          mask[bit >> 6] |= 1ull << (bit & 63);
                        }
                  }
                }
                auto b = encodeBaked(*s, lv, c, voxel, bp->cut, lv == 0 ? mask : nullptr);
                std::lock_guard lk(bp->mu);
                bp->done.push_back(std::move(b));
                bp->cpuMs += (nowSeconds() - t1) * 1000.0;
                bp->left--;
              },
              -100);
        {
          std::lock_guard lk(bp->mu);
          bp->cpuMs += (nowSeconds() - t0) * 1000.0;
        }
        bp->planned = true;
        bp->left--;
      },
      -100);
}

bool PlanetTerrain::baking() const { return bakePass_ != nullptr; }
std::shared_ptr<const BakedLayer> PlanetTerrain::baked() const { return edits_->baked; }
u64 PlanetTerrain::editBase() const { return edits_->first; }

static double g_bakeMainMs = 0, g_bakeMainCpuMs = 0;
double takeBakeMainMs() {
  double v = g_bakeMainMs;
  g_bakeMainMs = 0;
  return v;
}
double takeBakeMainCpuMs() {
  double v = g_bakeMainCpuMs;
  g_bakeMainCpuMs = 0;
  return v;
}
double threadCpuMs() {
#ifndef _WIN32
  timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
#else
  return nowSeconds() * 1e3;
#endif
}

void PlanetTerrain::bakeUpdate() {
  // start a pass when enough edits are old enough
  if (!bakePass_ && bake.enabled && edits_->count() >= (u64)std::max(1, bake.minEdits) && nowSeconds() >= bakeRetryAt_) {
    double now = nowSeconds();
    u64 old = 0;
    for (auto& [seq, t] : editTimes_)
      if (now - t >= bake.keepSeconds) old++;
    // edits loaded with no time (a scene, a save) count as old
    u64 timed = editTimes_.size(), untimed = edits_->count() > timed ? edits_->count() - timed : 0;
    if (old + untimed >= (u64)bake.minEdits) bakeNow(false);
  }
  if (!bakePass_ || !bakePass_->planned || bakePass_->left.load() > 0) return;
  double tMain = nowSeconds();
  struct Account {
    double t0, c0;
    ~Account() {
      g_bakeMainMs += (nowSeconds() - t0) * 1000;
      g_bakeMainCpuMs += threadCpuMs() - c0;
    }
  } account{tMain, threadCpuMs()};
  BakePass& pass = *bakePass_;
  if (!pass.missing.empty()) {   // some of its chunks were baked before and are still on disk / on the server: fetch, retry
    for (auto& [lv, c] : pass.missing)
      if (onMissing) onMissing(lv, c);
    bakeRetryAt_ = nowSeconds() + 1.0;
    bakePass_.reset();
    return;
  }
  // the log must still hold the cut (no undo below it, no other log loaded meanwhile)
  if (edits_->first != pass.snap->first || EditList::commonEnd(*edits_, *pass.snap) < pass.cut || edits_->last < pass.cut ||
      (edits_->baked && pass.snap->baked && edits_->baked->lineage != pass.snap->baked->lineage)) {
    KLOG("terrain: a bake pass was dropped (the edit log changed under it)");
    bakePass_.reset();
    return;
  }
  if (pass.compose == 2 && pass.base != edits_->baked) pass.compose = 0;   // regions arrived meanwhile: on the new layer
  if (pass.compose == 0) {
    pass.compose = 1;
    pass.base = edits_->baked;
    auto bpp = bakePass_;
    bool plane = params_.shape == TerrainShape::Plane;
    float voxel = params_.voxel;
    jobs().submit(
        [bpp, plane, voxel] {
          auto layer = std::make_shared<BakedLayer>();
          if (bpp->base) *layer = *bpp->base;
          else {
            layer->lineage = newBakedLineage();
            layer->plane = plane;
            layer->voxel = voxel;
          }
          layer->seq = bpp->cut;
          for (auto& b : bpp->done) {
            auto& slot = layer->chunks[terrainNodeKey(layer->plane, b->level, b->c)];
            if (slot && slot->stub) layer->stubs--;
            slot = b;
          }
          bpp->layer = layer;
          bpp->compose = 2;
        },
        -100);
    return;
  }
  if (pass.compose != 2) return;
  auto bp = std::move(bakePass_);
  bakePass_.reset();
  auto layer = bp->layer;
  auto nl = std::make_shared<EditList>(*edits_);
  nl->baked = layer;
  nl->retire(bp->cut);
  edits_ = nl;
  std::erase_if(editTimes_, [&](auto& st) { return st.first < bp->cut; });
  size_t bytes = 0;
  for (auto& b : bp->done) bytes += b->blob.size();
  stats_.bakes++;
  stats_.bakeMs = (nowSeconds() - bp->started) * 1000.0;
  KLOG("terrain: baked %zu chunks (%s, %.0f ms on jobs, %.0f ms wall); %llu edits left the log, %llu stay", bp->done.size(),
       fmtBytes((double)bytes).c_str(), bp->cpuMs, stats_.bakeMs, (unsigned long long)(bp->cut - bp->snap->first),
       (unsigned long long)edits_->count());
  if (onBaked) onBaked(bp->done, bp->cut);
  stats_.bakeMainMs = (nowSeconds() - tMain) * 1000;
}


bool PlanetTerrain::bakeWait(double timeout) {
  double t0 = nowSeconds();
  bool en = bake.enabled;
  bake.enabled = false;   // (finish this pass only)
  while (bakePass_ && nowSeconds() - t0 < timeout) {
    bakeUpdate();
    if (bakePass_) std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  bake.enabled = en;
  return !bakePass_;
}

u64 bakedRegionOf(int level, ivec3 c) {
  i64 x = (i64)c.x * (1ll << level), y = (i64)c.y * (1ll << level), z = (i64)c.z * (1ll << level);
  auto m = [](i64 v) { return u64(u32(i32(v >> 3)) & 0x1fffff); };
  return (m(x) << 42) | (m(y) << 21) | m(z);
}

// [i32 x, y, z][u8 level][u8 flags: 1 surface] per chunk
std::vector<u8> BakedLayer::keyList() const {
  std::vector<u8> out;
  out.reserve(chunks.size() * 14);
  for (auto& [k, b] : chunks) {
    size_t at = out.size();
    out.resize(at + 14);
    w32(out.data() + at, (u32)b->c.x), w32(out.data() + at + 4, (u32)b->c.y), w32(out.data() + at + 8, (u32)b->c.z);
    out[at + 12] = (u8)b->level, out[at + 13] = b->surface ? 1 : 0;
  }
  return out;
}
std::shared_ptr<BakedLayer> BakedLayer::fromKeyList(const u8* d, size_t n, u64 lineage, u64 seq, bool plane, float voxel) {
  auto l = std::make_shared<BakedLayer>();
  l->lineage = lineage, l->seq = seq, l->plane = plane, l->voxel = voxel;
  for (size_t at = 0; at + 14 <= n; at += 14) {
    auto b = std::make_shared<BakedChunk>();
    b->stub = true;
    b->c = ivec3((i32)r32(d + at), (i32)r32(d + at + 4), (i32)r32(d + at + 8));
    b->level = d[at + 12], b->surface = d[at + 13] & 1, b->seq = seq, b->voxel = voxel * float(1 << b->level);
    l->chunks[terrainNodeKey(plane, b->level, b->c)] = b;
  }
  l->stubs = l->chunks.size();
  return l;
}

u64 newBakedLineage() {
  static std::atomic<u64> n{1};
  return hash64((u64)(nowSeconds() * 1e9) ^ (n++ << 40));
}

// ---- tools: terrain.bake, terrain.upgrade, terrain.bench ---------------------------------------------------------------
namespace {
json fail(const std::string& m) { return json{{"error", m}}; }
Terrain* terrainArg(const std::vector<std::string>& a, size_t i, Entity** out = nullptr) {
  Scene& sc = engine().scene;
  Entity* e = nullptr;
  if (a.size() > i) {
    bool num = !a[i].empty() && std::all_of(a[i].begin(), a[i].end(), ::isdigit);
    e = num ? sc.get((u32)std::stoul(a[i])) : sc.find(a[i]);
  } else
    for (auto& [id, en] : sc.entities())
      if (en->get<Terrain>() && (!e || en->get<Terrain>()->p.shape == TerrainShape::Plane || id == sc.activeFrame)) e = en.get();
  if (out) *out = e;
  return e ? e->get<Terrain>() : nullptr;
}

// the edit hot paths as they were before the index (planet.cpp at 3cf3ddb), for before/after numbers on the same data
struct OldPaths {
  const PlanetGen& gen;
  const std::vector<SdfEdit>& v;
  float density(dvec3 p) const {
    float d = gen.density(p, nullptr);   // (no shapers in the bench terrain: base + detail, as before)
    u8 m = 0;
    for (auto& e : v) {
      dvec3 rel = p - e.center;
      if (std::abs(rel.x) > e.reach() || std::abs(rel.y) > e.reach() || std::abs(rel.z) > e.reach()) continue;
      e.apply(vec3(rel), d, m, gen.params().voxel);
    }
    return d;
  }
  size_t chunkScan(dvec3 origin, float voxel) const {   // fillChunk's walk over the whole log
    dvec3 lo = origin - dvec3(SPAD * voxel), hi = origin + dvec3((CHUNK + 2) * voxel);
    size_t n = 0;
    for (auto& e : v) {
      double r = e.reach();
      if (e.center.x + r < lo.x || e.center.x - r > hi.x || e.center.y + r < lo.y || e.center.y - r > hi.y || e.center.z + r < lo.z ||
          e.center.z - r > hi.z)
        continue;
      n++;
    }
    return n;
  }
};
// PlanetTerrain::raycast's march, over any density
template <class D> bool marchRay(D&& density, dvec3 o, dvec3 dir, double maxDist, double outer, dvec3& hit, int& calls) {
  dir = glm::normalize(dir);
  double t = 0, prevT = 0;
  calls = 0;
  auto f = [&](dvec3 p) { calls++; return density(p); };
  if (o.y > outer) {
    if (dir.y >= 0) return false;
    t = (o.y - outer) / -dir.y;
  }
  float d = f(o + dir * t);
  if (d < 0) return false;
  for (int i = 0; i < 600 && t < maxDist; i++) {
    dvec3 p = o + dir * t;
    d = f(p);
    if (d < 0) {
      double a = prevT, bb = t;
      for (int k = 0; k < 20; k++) {
        double m = (a + bb) * 0.5;
        (f(o + dir * m) < 0 ? bb : a) = m;
      }
      hit = o + dir * bb;
      double e = 0.125;
      for (int k = 0; k < 6; k++) f(hit + dvec3(k == 0 ? e : k == 1 ? -e : 0, k == 2 ? e : k == 3 ? -e : 0, k == 4 ? e : k == 5 ? -e : 0));
      return true;
    }
    prevT = t;
    t += std::max((double)d * 0.6, 0.05 + t * 0.0004);
  }
  return false;
}
}  // namespace

void registerTerrainPersistCommands() {
  registerCommand("terrain.bake", "terrain.bake [planet] [all] [wait]: bake the terrain's old edits into chunks now (they leave the log)", [](auto& a) {
    Entity* e = nullptr;
    Terrain* t = terrainArg(a, 1, &e);
    if (!t) return fail("no terrain");
    bool all = std::find(a.begin(), a.end(), "all") != a.end(), wait = std::find(a.begin(), a.end(), "wait") != a.end();
    u64 before = t->rt->editBase();
    double t0 = nowSeconds();
    t->rt->bakeNow(all);
    if (wait) t->rt->bakeWait(120);
    auto L = t->rt->baked();
    return json{{"terrain", e->name}, {"baking", t->rt->baking()}, {"retired", t->rt->editBase() - before}, {"live", t->rt->editCount() - (int)t->rt->editBase()},
                {"bakedChunks", L ? L->chunks.size() : 0}, {"bakedBytes", L ? L->bytes() : 0}, {"ms", (nowSeconds() - t0) * 1000}};
  });
  registerCommand("terrain.info", "terrain.info [planet] [x y z]: the edit log, baked ground and generator version (and the density at a planet-local point)", [](auto& a) {
    Entity* e = nullptr;
    Terrain* t = terrainArg(a, 1, &e);
    if (!t) return fail("no terrain");
    auto L = t->rt->baked();
    const TerrainStats& st = t->rt->stats();
    json r = {{"terrain", e->name}, {"guid", std::to_string(e->guid)}, {"genVersion", t->p.genVersion}, {"editSeq", t->rt->editCount()},
              {"editBase", t->rt->editBase()}, {"live", t->rt->editCount() - (int)t->rt->editBase()}, {"bakedChunks", L ? L->chunks.size() : 0},
              {"bakedBytes", L ? L->bytes() : 0}, {"bakedSeq", L ? L->seq : 0}, {"baking", t->rt->baking()}, {"bakes", st.bakes},
              {"bakePolicy", {{"enabled", t->rt->bake.enabled}, {"minEdits", t->rt->bake.minEdits}, {"keepSeconds", t->rt->bake.keepSeconds}}},
              {"chunks", st.chunks}, {"queued", st.queued}};
    if (a.size() >= 5) {
      dvec3 p(std::stod(a[a.size() - 3]), std::stod(a[a.size() - 2]), std::stod(a[a.size() - 1]));
      r["density"] = t->rt->density(p);
      r["material"] = t->rt->gen().materialAt(p, t->rt->field().edits.get());
    }
    return r;
  });
  registerCommand("terrain.upgrade", "terrain.upgrade [planet]: move a terrain to the newest generator; edited ground is baked first and stays", [](auto& a) {
    Entity* e = nullptr;
    Terrain* t = terrainArg(a, 1, &e);
    if (!t) return fail("no terrain");
    int from = t->p.genVersion;
    if (from >= CURRENT_GEN_VERSION) return json{{"terrain", e->name}, {"genVersion", from}, {"note", "already the newest generator"}};
    t->rt->bakeWait(120);
    t->rt->bakeNow(true);
    t->rt->bakeWait(120);
    t->p.genVersion = CURRENT_GEN_VERSION;
    t->rt->setParams(t->p);
    KLOG("terrain: %s moved from generator %d to %d (edited ground kept)", e->name.c_str(), from, CURRENT_GEN_VERSION);
    return json{{"terrain", e->name}, {"from", from}, {"genVersion", CURRENT_GEN_VERSION}};
  });
  registerCommand("terrain.bench", "terrain.bench [edits=50000] [tunnel|cavern]: edit-log costs, new paths vs the old linear ones, on a scratch flat terrain", [](auto& a) {
    int n = a.size() > 1 ? std::max(100, std::stoi(a[1])) : 50000;
    bool cavern = a.size() > 2 && a[2] == "cavern";
    PlanetTerrain T;
    PlanetParams P;
    P.shape = TerrainShape::Plane;
    P.seed = 7;
    P.radius = 3000;
    P.caves = 0;   // (no caves: the dig path stays in solid ground)
    T.setParams(P);
    const PlanetGen& gen = T.gen();
    std::vector<SdfEdit> all;
    all.reserve(n);
    Rng rng(42);
    // a dig loop: 14 edits a second along a winding tunnel 1-3 m under the ground (or all of them in a 24 m cavern)
    dvec3 at(0, gen.heightAt(dvec3(0)) - 2.0, 0), dir(1, 0, 0);
    double tEdit = 0, worstEdit = 0;
    std::vector<double> lastTimes;
    for (int i = 0; i < n; i++) {
      SdfEdit e;
      e.kind = i % 7 == 6 ? EditKind::Add : EditKind::Dig;
      e.radius = 1.4f;
      e.normal = vec3(0, 1, 0);
      if (cavern) e.center = dvec3(rng.range(-12, 12), at.y + rng.range(-8, 4), rng.range(-12, 12));
      else {
        dir = glm::normalize(dir + dvec3(rng.range(-0.08, 0.08), 0, rng.range(-0.08, 0.08)));
        at += dir * 0.1;
        double g = gen.heightAt(dvec3(at.x, 0, at.z));
        at.y = glm::mix(at.y, g - 2.0, 0.05);
        e.center = at + dvec3(rng.range(-0.5, 0.5), rng.range(-0.5, 0.5), rng.range(-0.5, 0.5));
      }
      e.author = 1;
      double t0 = nowSeconds();
      T.edit(e);
      double dt = nowSeconds() - t0;
      tEdit += dt;
      if (i >= n - 1000) worstEdit = std::max(worstEdit, dt), lastTimes.push_back(dt);
      all.push_back(canonicalEdit(e));
    }
    dvec3 face = all.back().center;
    OldPaths old{gen, all};
    // old edit(): the whole log copied per edit
    double t0 = nowSeconds();
    for (int k = 0; k < 10; k++) {
      std::vector<SdfEdit> copy = all;
      copy.push_back(all.back());
      if (copy.size() == 7) KLOG(" ");
    }
    double oldEditUs = (nowSeconds() - t0) / 10 * 1e6;
    // density at points round the dig face
    std::vector<dvec3> pts;
    for (int i = 0; i < 2000; i++) pts.push_back(face + dvec3(rng.range(-3, 3), rng.range(-3, 3), rng.range(-3, 3)));
    auto timeDensity = [&](auto&& f) {
      double s = nowSeconds(), sink = 0;
      for (auto& p : pts) sink += f(p);
      if (sink == 1234.5) KLOG(" ");
      return (nowSeconds() - s) / pts.size() * 1e6;
    };
    double newDensUs = timeDensity([&](dvec3 p) { return T.density(p); });
    double oldDensUs = timeDensity([&](dvec3 p) { return old.density(p); });
    // the aim ray (game.cpp: 9 m from the eye) at the dig face, from above
    dvec3 eye = face + dvec3(0, 6, 0) + dvec3(rng.range(-1, 1), 0, rng.range(-1, 1)), hit;
    int callsNew = 0, callsOld = 0;
    double outer = P.maxHeight + 2;
    t0 = nowSeconds();
    for (int k = 0; k < 20; k++) marchRay([&](dvec3 p) { return T.density(p); }, eye, face - eye, 12.0, outer, hit, callsNew);
    double newRayUs = (nowSeconds() - t0) / 20 * 1e6;
    t0 = nowSeconds();
    for (int k = 0; k < 3; k++) marchRay([&](dvec3 p) { return old.density(p); }, eye, face - eye, 12.0, outer, hit, callsOld);
    double oldRayUs = (nowSeconds() - t0) / 3 * 1e6;
    // a level-0 chunk at the dig face: the new fill (index) and the old walk over the log
    thread_local std::unique_ptr<VoxelSamples> smp;
    if (!smp) smp = std::make_unique<VoxelSamples>();
    float v0 = P.voxel;
    dvec3 origin = glm::floor(face / (CHUNK * (double)v0)) * (CHUNK * (double)v0);
    TerrainField F = T.field();
    t0 = nowSeconds();
    for (int k = 0; k < 5; k++) gen.fillChunk(*smp, origin, v0, F.edits.get());
    double newFillMs = (nowSeconds() - t0) / 5 * 1e3;
    t0 = nowSeconds();
    size_t scanned = 0;
    for (int k = 0; k < 5; k++) scanned = old.chunkScan(origin, v0);
    double oldScanMs = (nowSeconds() - t0) / 5 * 1e3;
    std::vector<const SdfEdit*> mine;
    t0 = nowSeconds();
    for (int k = 0; k < 5; k++) F.editsIn(origin - dvec3(SPAD * v0), origin + dvec3((CHUNK + 2) * v0), mine);
    double idxQueryMs = (nowSeconds() - t0) / 5 * 1e3;
    // saving and loading the log: JSON objects (old) vs 32-byte records
    t0 = nowSeconds();
    json oldJson = T.editsToJson();
    double oldSaveMs = (nowSeconds() - t0) * 1e3;
    size_t oldBytes = oldJson.dump().size();
    t0 = nowSeconds();
    std::vector<u8> blob = T.logBlob();
    std::string b64 = base64Encode(blob.data(), blob.size());
    double newSaveMs = (nowSeconds() - t0) * 1e3;
    t0 = nowSeconds();
    size_t same = 0;   // the old editsFromJson's compare (two JSON objects per edit)
    while (same < all.size() && all[same].toJson() == SdfEdit::fromJson(oldJson[same]).toJson()) same++;
    double oldCompareMs = (nowSeconds() - t0) * 1e3;
    t0 = nowSeconds();
    {
      std::vector<u8> d = base64Decode(b64);
      std::vector<SdfEdit> back;
      u64 first = 0;
      unpackEditBlob(d.data(), d.size(), back, &first);
      T.loadLog(back, first, T.baked());   // the same log: found equal, nothing rebuilds
    }
    double newLoadMs = (nowSeconds() - t0) * 1e3;
    std::sort(lastTimes.begin(), lastTimes.end());
    auto pct = [&](double q) { return lastTimes.empty() ? 0.0 : lastTimes[std::min(lastTimes.size() - 1, (size_t)(q * lastTimes.size()))] * 1e6; };
    json r = {{"edits", n},
              {"scene", cavern ? "cavern (24 m)" : "tunnel"},
              {"edit_us", {{"new_mean", tEdit / n * 1e6}, {"new_p50_last1000", pct(0.5)}, {"new_p99_last1000", pct(0.99)},
                           {"new_worst_last1000", worstEdit * 1e6}, {"old_copy_at_end", oldEditUs}}},
              {"density_us", {{"new", newDensUs}, {"old", oldDensUs}}},
              {"aim_ray_us", {{"new", newRayUs}, {"old", oldRayUs}, {"density_calls", callsNew}}},
              {"chunk_fill_ms", {{"new_fill", newFillMs}, {"new_index_query", idxQueryMs}, {"old_log_walk", oldScanMs}, {"edits_in_chunk", scanned}}},
              {"save", {{"old_json_ms", oldSaveMs}, {"old_json_bytes", oldBytes}, {"new_records_ms", newSaveMs}, {"new_base64_bytes", b64.size()}}},
              {"load_compare_ms", {{"old_json", oldCompareMs}, {"new_records", newLoadMs}}}};
    // a bake pass: every edit into chunks, then the same queries again
    if (std::find(a.begin(), a.end(), "nobake") == a.end()) {
      t0 = nowSeconds();
      T.bakeNow(true);
      T.bakeWait(600);
      double bakeMs = (nowSeconds() - t0) * 1e3;
      auto L = T.baked();
      double bDens = timeDensity([&](dvec3 p) { return T.density(p); });
      t0 = nowSeconds();
      for (int k = 0; k < 20; k++) marchRay([&](dvec3 p) { return T.density(p); }, eye, face - eye, 12.0, outer, hit, callsNew);
      double bRay = (nowSeconds() - t0) / 20 * 1e6;
      TerrainField F2 = T.field();
      t0 = nowSeconds();
      for (int k = 0; k < 5; k++) gen.fillChunk(*smp, origin, v0, F2.edits.get());
      double bFill = (nowSeconds() - t0) / 5 * 1e3;
      size_t lvl0 = 0;
      for (auto& [k, b] : L->chunks) lvl0 += b->level == 0;
      r["baked"] = {{"pass_ms", bakeMs}, {"chunks", L ? L->chunks.size() : 0}, {"level0_chunks", lvl0}, {"bytes", L ? L->bytes() : 0},
                    {"live_edits_left", T.editCount() - (int)T.editBase()}, {"density_us", bDens}, {"aim_ray_us", bRay}, {"chunk_fill_ms", bFill}};
    }
    return r;
  });
}

}  // namespace kosmos
