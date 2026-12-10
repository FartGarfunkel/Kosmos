// terrain_edits.cpp: the 32-byte edit record and the indexed, segmented edit log. See terrain_edits.h.
#include "terrain_edits.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>

namespace kosmos {

// ---- the record ---------------------------------------------------------------------------------------------------------
static void put16(u8* p, u16 v) { p[0] = u8(v), p[1] = u8(v >> 8); }
static u16 get16(const u8* p) { return u16(p[0] | p[1] << 8); }
static void put32(u8* p, u32 v) {
  for (int i = 0; i < 4; i++) p[i] = u8(v >> (i * 8));
}
static u32 get32(const u8* p) { return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24; }
static void put48(u8* p, i64 v) {
  for (int i = 0; i < 6; i++) p[i] = u8(u64(v) >> (i * 8));
}
static i64 get48(const u8* p) {
  u64 v = 0;
  for (int i = 0; i < 6; i++) v |= u64(p[i]) << (i * 8);
  if (v & (1ull << 47)) v |= 0xffff000000000000ull;   // sign
  return (i64)v;
}
static constexpr double POS_SCALE = 1024.0;           // 1/1024 m
static constexpr i64 POS_MAX = (1ll << 47) - 1;

// octahedral normal (Cigolle et al. 2014, "A Survey of Efficient Representations for Independent Unit Vectors")
static vec2 octEncode(vec3 n) {
  float l1 = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
  if (!(l1 > 1e-12f)) return vec2(0, 1);   // (0,1,0)
  n /= l1;
  if (n.z >= 0) return vec2(n.x, n.y);
  auto sgn = [](float v) { return v >= 0 ? 1.0f : -1.0f; };
  return vec2((1 - std::abs(n.y)) * sgn(n.x), (1 - std::abs(n.x)) * sgn(n.y));
}
static vec3 octDecode(vec2 o) {
  vec3 n(o.x, o.y, 1 - std::abs(o.x) - std::abs(o.y));
  float t = std::max(-n.z, 0.0f);
  n.x += n.x >= 0 ? -t : t;
  n.y += n.y >= 0 ? -t : t;
  return glm::normalize(n);
}

EditRecord packEdit(const SdfEdit& e) {
  EditRecord r{};
  r.b[0] = u8((u8(e.kind) & 15) | (u8(e.shape) << 4));
  r.b[1] = e.material;
  put16(r.b + 2, (u16)glm::packHalf1x16(std::isfinite(e.radius) ? e.radius : 0.0f));
  put16(r.b + 4, (u16)glm::packHalf1x16(std::isfinite(e.strength) ? e.strength : 0.0f));
  vec2 o = octEncode(glm::all(glm::isnan(e.normal)) ? vec3(0, 1, 0) : e.normal);
  put16(r.b + 6, (u16)(i16)std::lround(std::clamp(o.x, -1.0f, 1.0f) * 32767.0f));
  put16(r.b + 8, (u16)(i16)std::lround(std::clamp(o.y, -1.0f, 1.0f) * 32767.0f));
  for (int a = 0; a < 3; a++) {
    double v = std::isfinite(e.center[a]) ? e.center[a] * POS_SCALE : 0.0;
    put48(r.b + 10 + a * 6, std::clamp<i64>((i64)std::llround(v), -POS_MAX, POS_MAX));
  }
  put32(r.b + 28, e.author);
  return r;
}

SdfEdit unpackEdit(const EditRecord& r) {
  SdfEdit e;
  e.kind = (EditKind)std::min<u8>(r.b[0] & 15, (u8)EditKind::Smooth);
  e.shape = (BrushShape)std::min<u8>(r.b[0] >> 4, (u8)BrushShape::Cylinder);
  e.material = r.b[1];
  e.radius = glm::unpackHalf1x16(get16(r.b + 2));
  e.strength = glm::unpackHalf1x16(get16(r.b + 4));
  e.normal = octDecode(vec2((i16)get16(r.b + 6), (i16)get16(r.b + 8)) / 32767.0f);
  for (int a = 0; a < 3; a++) e.center[a] = (double)get48(r.b + 10 + a * 6) / POS_SCALE;
  e.author = get32(r.b + 28);
  return e;
}

SdfEdit canonicalEdit(const SdfEdit& e) { return unpackEdit(packEdit(e)); }

bool editsEqual(const SdfEdit& a, const SdfEdit& b) {
  return a.kind == b.kind && a.shape == b.shape && a.material == b.material && a.radius == b.radius && a.strength == b.strength &&
         a.center == b.center && a.normal == b.normal && a.author == b.author;
}

std::vector<u8> packEditBlob(const std::vector<SdfEdit>& edits, u64 firstSeq) {
  std::vector<u8> out(16 + edits.size() * 32);
  memcpy(out.data(), "KED1", 4);
  put32(out.data() + 4, (u32)edits.size());
  put32(out.data() + 8, (u32)firstSeq);
  put32(out.data() + 12, (u32)(firstSeq >> 32));
  for (size_t i = 0; i < edits.size(); i++) {
    EditRecord r = packEdit(edits[i]);
    memcpy(out.data() + 16 + i * 32, r.b, 32);
  }
  return out;
}

bool unpackEditBlob(const u8* d, size_t n, std::vector<SdfEdit>& out, u64* firstSeq) {
  out.clear();
  if (n < 16 || memcmp(d, "KED1", 4) != 0) return false;
  u32 count = get32(d + 4);
  if ((size_t)count * 32 + 16 > n) return false;
  if (firstSeq) *firstSeq = u64(get32(d + 8)) | u64(get32(d + 12)) << 32;
  out.resize(count);
  for (u32 i = 0; i < count; i++) {
    EditRecord r;
    memcpy(r.b, d + 16 + (size_t)i * 32, 32);
    out[i] = unpackEdit(r);
  }
  return true;
}

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string base64Encode(const u8* d, size_t n) {
  std::string s;
  s.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    u32 v = u32(d[i]) << 16 | (i + 1 < n ? u32(d[i + 1]) << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
    s += B64[(v >> 18) & 63];
    s += B64[(v >> 12) & 63];
    s += i + 1 < n ? B64[(v >> 6) & 63] : '=';
    s += i + 2 < n ? B64[v & 63] : '=';
  }
  return s;
}
std::vector<u8> base64Decode(const std::string& s) {
  static const auto T = [] {
    std::array<i8, 256> t;
    t.fill(-1);
    for (int i = 0; i < 64; i++) t[(u8)B64[i]] = (i8)i;
    return t;
  }();
  std::vector<u8> d;
  d.reserve(s.size() / 4 * 3);
  u32 v = 0;
  int bits = 0;
  for (char c : s) {
    int x = T[(u8)c];
    if (x < 0) continue;
    v = v << 6 | (u32)x;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      d.push_back(u8(v >> bits));
    }
  }
  return d;
}

// ---- copy-on-write helpers ------------------------------------------------------------------------------------------------
// A list being changed is owned by the main thread and not yet published: a part only it holds (use count 1) is
// changed in place; a part an older snapshot shares (a worker may be reading it) is copied first.
template <class T> static T* writable(std::shared_ptr<const T>& p) {
  if (!p) {
    auto n = std::make_shared<T>();
    p = n;
    return n.get();
  }
  if (p.use_count() != 1) {
    auto n = std::make_shared<T>(*p);
    p = n;
    return n.get();
  }
  std::atomic_thread_fence(std::memory_order_acquire);   // (pairs with the release of the last other owner)
  return const_cast<T*>(p.get());
}

// ---- the index ----------------------------------------------------------------------------------------------------------
static int shardOf(u64 key) { return (int)(hash64(key) & (EditList::SHARDS - 1)); }

const EditList::CellList* EditList::cellList(u64 key) const {
  const Shard* s = shards[shardOf(key)].get();
  if (!s) return nullptr;
  auto it = std::lower_bound(s->cells.begin(), s->cells.end(), key, [](auto& a, u64 k) { return a.first < k; });
  return it != s->cells.end() && it->first == key ? it->second.get() : nullptr;
}

EditList::CellList* EditList::cellForWrite(u64 key, bool create) {
  auto& sp = shards[shardOf(key)];
  if (!sp && !create) return nullptr;
  Shard* s = writable(sp);
  auto it = std::lower_bound(s->cells.begin(), s->cells.end(), key, [](auto& a, u64 k) { return a.first < k; });
  if (it == s->cells.end() || it->first != key) {
    if (!create) return nullptr;
    it = s->cells.insert(it, {key, nullptr});
  }
  return writable(it->second);
}

bool EditList::boxCells(const SdfEdit& e, ivec3& a, ivec3& b) const {
  double r = e.reach();
  a = cellOf(e.center - r);
  b = cellOf(e.center + r);
  ivec3 n = b - a + 1;
  return n.x <= 4 && n.y <= 4 && n.z <= 4;
}

void EditList::indexAdd(u64 seq, const SdfEdit& e) {
  if (seq - ibase >= 0xffffffffull) return reindex();
  u32 k = u32(seq - ibase);
  ivec3 a, b;
  if (!boxCells(e, a, b)) {
    writable(big)->push_back(k);
    return;
  }
  for (int z = a.z; z <= b.z; z++)
    for (int y = a.y; y <= b.y; y++)
      for (int x = a.x; x <= b.x; x++) cellForWrite(cellKey({x, y, z}), true)->push_back(k);
}

void EditList::indexRemove(u64 seq, const SdfEdit& e) {
  if (seq < ibase) return;
  u32 k = u32(seq - ibase);
  auto drop = [k](CellList& l) {
    for (size_t i = l.size(); i-- > 0;)
      if (l[i] == k) {
        l.erase(l.begin() + (long)i);
        break;
      }
  };
  ivec3 a, b;
  if (!boxCells(e, a, b)) {
    if (big) drop(*writable(big));
    return;
  }
  for (int z = a.z; z <= b.z; z++)
    for (int y = a.y; y <= b.y; y++)
      for (int x = a.x; x <= b.x; x++) {
        u64 key = cellKey({x, y, z});
        CellList* l = cellForWrite(key, false);
        if (!l) continue;
        drop(*l);
        if (l->empty()) {   // the cell goes
          Shard* s = writable(shards[shardOf(key)]);
          auto it = std::lower_bound(s->cells.begin(), s->cells.end(), key, [](auto& c, u64 kk) { return c.first < kk; });
          if (it != s->cells.end() && it->first == key) s->cells.erase(it);
        }
      }
}

void EditList::reindex() {
  shards = {};
  big.reset();
  ibase = first;
  for (u64 s = first; s < last; s++) indexAdd(s, at(s));
}

// ---- changes ------------------------------------------------------------------------------------------------------------
void EditList::push(const SdfEdit& e) {
  u64 seq = last, k = seq / SEG;
  if (segs.empty()) segFirst = k;
  while (segFirst + segs.size() <= k) segs.push_back(nullptr);
  Seg* s = writable(segs[k - segFirst]);
  if (s->v.size() != seq % SEG) s->v.resize(seq % SEG);   // (a list starting mid-segment: unused slots before `first`)
  s->v.push_back(e);
  last++;
  indexAdd(seq, e);
}

void EditList::truncate(u64 end) {
  end = std::clamp(end, first, last);
  if (end == last) return;
  bool rebuild = (last - end) * 4 > count();
  if (!rebuild)
    for (u64 s = last; s-- > end;) indexRemove(s, at(s));
  u64 keep = end == 0 ? 0 : (end - 1) / SEG + 1;   // segments up to the one holding end-1
  if (end <= segFirst * SEG) keep = segFirst;
  segs.resize(keep > segFirst ? keep - segFirst : 0);
  if (!segs.empty() && end % SEG) {
    Seg* s = writable(segs.back());
    s->v.resize(end % SEG);
  }
  last = end;
  if (rebuild) reindex();
}

void EditList::retire(u64 upTo) {
  upTo = std::clamp(upTo, first, last);
  first = upTo;
  u64 k = first / SEG;
  if (!segs.empty() && k > segFirst) {
    size_t n = std::min<size_t>(segs.size(), k - segFirst);
    segs.erase(segs.begin(), segs.begin() + (long)n);
    segFirst += n;
  }
  if (segs.empty()) segFirst = first / SEG;
  reindex();
}

// ---- queries --------------------------------------------------------------------------------------------------------------
static ivec3 keyCell(u64 k) {
  auto sx = [](u64 v, int bits) { return (int)(i64(v << (64 - bits)) >> (64 - bits)); };
  return ivec3(sx(k >> 42, 22), sx(k & 0xfffff, 20), sx((k >> 20) & 0x3fffff, 22));
}

static void gather(const EditList& L, dvec3 lo, dvec3 hi, std::vector<u32>& ks) {
  ks.clear();
  ivec3 a = L.cellOf(lo), b = L.cellOf(hi);
  dvec3 n = dvec3(b - a) + 1.0;
  if (n.x * n.y * n.z <= 512) {
    for (int z = a.z; z <= b.z; z++)
      for (int y = a.y; y <= b.y; y++)
        for (int x = a.x; x <= b.x; x++)
          if (const EditList::CellList* l = L.cellList(EditList::cellKey({x, y, z}))) ks.insert(ks.end(), l->begin(), l->end());
  } else   // a big box (a coarse chunk): every occupied cell is fewer than the cells it spans
    for (auto& sh : L.shards) {
      if (!sh) continue;
      for (auto& [key, l] : sh->cells) {
        ivec3 c = keyCell(key);
        if (c.x < a.x || c.y < a.y || c.z < a.z || c.x > b.x || c.y > b.y || c.z > b.z) continue;
        ks.insert(ks.end(), l->begin(), l->end());
      }
    }
  if (L.big) ks.insert(ks.end(), L.big->begin(), L.big->end());
  std::sort(ks.begin(), ks.end());
  ks.erase(std::unique(ks.begin(), ks.end()), ks.end());
}

static bool boxMeets(const SdfEdit& e, dvec3 lo, dvec3 hi) {
  double r = e.reach();
  return !(e.center.x + r < lo.x || e.center.x - r > hi.x || e.center.y + r < lo.y || e.center.y - r > hi.y || e.center.z + r < lo.z ||
           e.center.z - r > hi.z);
}

void EditList::query(dvec3 lo, dvec3 hi, std::vector<const SdfEdit*>& out, u64 fromSeq) const {
  out.clear();
  if (last == first) return;
  thread_local std::vector<u32> ks;
  gather(*this, lo, hi, ks);
  u64 from = std::max(first, fromSeq);
  for (u32 k : ks) {
    u64 seq = ibase + k;
    if (seq < from || seq >= last) continue;
    const SdfEdit& e = at(seq);
    if (boxMeets(e, lo, hi)) out.push_back(&e);
  }
}

bool EditList::any(dvec3 lo, dvec3 hi) const {
  if (last == first) return false;
  thread_local std::vector<u32> ks;
  gather(*this, lo, hi, ks);
  for (u32 k : ks) {
    u64 seq = ibase + k;
    if (seq >= first && seq < last && boxMeets(at(seq), lo, hi)) return true;
  }
  return false;
}

u64 EditList::commonEnd(const EditList& a, const EditList& b) {
  u64 lo = std::max(a.first, b.first), hi = std::min(a.last, b.last);
  u64 s = lo;
  while (s < hi) {
    u64 k = s / SEG, segEnd = std::min((k + 1) * SEG, hi);
    const Seg* sa = a.segs[k - a.segFirst].get();
    const Seg* sb = b.segs[k - b.segFirst].get();
    if (sa == sb) {   // shared: equal (both copies of a segment hold the same edits up to the shorter one)
      s = segEnd;
      continue;
    }
    for (; s < segEnd; s++)
      if (!editsEqual(sa->v[s % SEG], sb->v[s % SEG])) return s;
  }
  return std::min(hi, std::max(lo, hi));
}

}  // namespace kosmos
