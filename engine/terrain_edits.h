// terrain_edits.h: the terrain edit log at scale (docs/audit/B_world.md §5.4). Internal to the terrain (planet.cpp,
// terrain_bake.cpp, worldstore.cpp); game code uses PlanetTerrain / TerrainField.
//  - EditRecord: one edit in 32 bytes (journal, network wire, undo snapshots, saves). Logs hold only edits that went
//    through it (canonicalEdit: 1/1024 m centres, f16 radius and strength, octahedral normal), so a live session and
//    its reload are bit-identical and every machine applies the very same numbers.
//  - EditList: an immutable snapshot (shared with worker jobs) of
//      * the ordered edits, in copy-on-write segments of 256 (an edit copies one segment and a pointer table),
//      * a spatial index (cells of one LOD0 chunk -> edit numbers, in 64 copy-on-write shards; edits reaching more than
//        4 cells per axis sit in a short "big" list), so a point or a chunk only tests the edits near it,
//      * the procedural shapers (roads, rivers) and the baked layer under the log (terrain_bake.cpp).
//    Edits are numbered by a sequence that never restarts: edits before `first` were baked into chunks and retired.
#pragma once
#include <array>

#include "voxel.h"

namespace kosmos {

struct TerrainShaper;
using ShaperPtr = std::shared_ptr<const TerrainShaper>;
struct BakedLayer;   // terrain_bake.cpp

// ---- the 32-byte record -----------------------------------------------------------------------------------------------
// [0] kind | shape << 4  [1] material  [2..3] radius f16  [4..5] strength f16  [6..9] normal (octahedral, 2 x snorm16)
// [10..27] centre x, y, z: signed 48-bit, 1/1024 m (+-137,000 km)  [28..31] author. Little-endian.
struct EditRecord {
  u8 b[32];
  bool operator==(const EditRecord& o) const { return memcmp(b, o.b, 32) == 0; }
};
static_assert(sizeof(EditRecord) == 32);
EditRecord packEdit(const SdfEdit& e);
SdfEdit unpackEdit(const EditRecord& r);
SdfEdit canonicalEdit(const SdfEdit& e);                   // = unpackEdit(packEdit(e))
bool editsEqual(const SdfEdit& a, const SdfEdit& b);        // every field (canonical edits compare exactly)
// many records: "KED1", u32 count, u64 first sequence, then the records (no compression: they are already dense)
std::vector<u8> packEditBlob(const std::vector<SdfEdit>& edits, u64 firstSeq);
bool unpackEditBlob(const u8* data, size_t size, std::vector<SdfEdit>& out, u64* firstSeq = nullptr);
std::string base64Encode(const u8* d, size_t n);
std::vector<u8> base64Decode(const std::string& s);

// ---- the log ------------------------------------------------------------------------------------------------------------
struct EditList {
  static constexpr u64 SEG = 256;
  static constexpr int SHARDS = 64;
  struct Seg {
    std::vector<SdfEdit> v;   // edits [k * SEG, k * SEG + v.size()) of segment k (aligned in sequence numbers)
  };
  using CellList = std::vector<u32>;   // edit numbers (seq - ibase), ascending
  struct Shard {
    std::vector<std::pair<u64, std::shared_ptr<const CellList>>> cells;   // sorted by cell key
  };

  std::vector<std::shared_ptr<const Seg>> segs;   // segs[i] is segment segFirst + i
  u64 segFirst = 0;
  u64 first = 0, last = 0;                        // the edits held: [first, last)
  double cell = 8;                                // index cell size, metres (one LOD0 chunk)
  u64 ibase = 0;
  std::array<std::shared_ptr<const Shard>, SHARDS> shards{};
  std::shared_ptr<const CellList> big;
  std::vector<ShaperPtr> shapers;
  std::shared_ptr<const BakedLayer> baked;        // chunks holding every edit before `first` (null: none baked)
  u64 lineage = 0;                                // changes when a log from elsewhere replaces this one (not on edits/bakes)

  u64 count() const { return last - first; }
  const SdfEdit& at(u64 seq) const { return segs[seq / SEG - segFirst]->v[seq % SEG]; }
  // changes (only on a list not yet shared with readers: the terrain builds a new one, then publishes it)
  void push(const SdfEdit& e);                    // e must be canonical
  void truncate(u64 end);                         // drop edits >= end
  void retire(u64 upTo);                          // drop edits < upTo (now held by `baked`); the index is rebuilt
  void reindex();                                 // rebuild the spatial index from the held edits
  // queries (any thread). Edits are visited oldest first, as they must be applied.
  template <class F> void forAt(dvec3 p, F&& f, u64 minSeq = 0) const;   // every edit (from minSeq) whose reach box holds p
  void query(dvec3 lo, dvec3 hi, std::vector<const SdfEdit*>& out, u64 fromSeq = 0) const;   // reach box meets [lo, hi]
  bool any(dvec3 lo, dvec3 hi) const;             // some edit's reach box meets [lo, hi]
  // the sequence where two logs part (edits held by both and equal up to there; retired ones count as equal)
  static u64 commonEnd(const EditList& a, const EditList& b);

  static u64 cellKey(ivec3 c) {
    return (u64(u32(c.x) & 0x3fffff) << 42) | (u64(u32(c.z) & 0x3fffff) << 20) | u64(u32(c.y) & 0xfffff);
  }
  ivec3 cellOf(dvec3 p) const { return ivec3(glm::floor(p / cell)); }
  const CellList* cellList(u64 key) const;
 private:
  void indexAdd(u64 seq, const SdfEdit& e);
  void indexRemove(u64 seq, const SdfEdit& e);
  CellList* cellForWrite(u64 key, bool create);
  bool boxCells(const SdfEdit& e, ivec3& a, ivec3& b) const;   // false: too big for cells (the big list)
};

// ---- baked chunks (terrain_bake.cpp) ------------------------------------------------------------------------------------
// A chunk's final field (the generator + every edit before `seq`), quantised: d in 1/32 voxel steps in a +-4 voxel
// band (i8: a surface moves at most 1/64 voxel, 4 mm at 0.25 m; beyond the band only the sign matters), one material
// per sample, all SN^3 samples of the chunk (its padding included, so a baked chunk meshes alone).
// Baked chunks are absolute: a later generator (genVersion) or params change leaves them as they are. Every level of
// detail an edit reaches is baked, so the edit can leave the log and coarse levels still show it.
u64 terrainNodeKey(bool plane, int level, ivec3 c);   // the octree node key (planes: +-33,000 km)
u64 newBakedLineage();
u64 bakedRegionOf(int level, ivec3 c);
double takeBakeMainMs();   // main-thread milliseconds bake passes took since the last call (finishing: the new layer, retiring)
double takeBakeMainCpuMs();   // the same in the thread's CPU time (without time the OS gave other threads)
double threadCpuMs();         // this thread's CPU time   // the region (8^3 level-0 chunks) a chunk's corner is in: files, network requests
struct BakedChunk {
  u64 id = 0;                // unique per bake (decode cache key)
  u64 seq = 0;               // the edits before this are in it
  int level = 0;
  ivec3 c{0};
  float voxel = 0;           // this chunk's voxel, metres
  bool surface = false;      // the samples cross zero (there is something to mesh)
  bool stub = false;         // known (a region file's table, a server's list) but not here yet: never generated until
                             // it is (PlanetTerrain asks onMissing for it and keeps the coarser node drawn)
  u64 edited[8] = {};        // level 0: 8x8x8 bits, one per 4-voxel cell some edit reached (scatter, navigation)
  std::vector<u8> blob;      // encoded samples ("KBC1": header, then deflated planes)
};
struct BakedSamples {
  std::vector<i8> d;         // SN^3, d / voxel * 32
  std::vector<u8> m;         // SN^3
};
std::shared_ptr<BakedChunk> encodeBaked(const VoxelSamples& s, int level, ivec3 c, float voxel, u64 seq, const u64* edited);
std::shared_ptr<const BakedChunk> decodeBakedBlob(const u8* data, size_t size);   // from a region file / the network
std::shared_ptr<const BakedSamples> bakedSamples(const BakedChunk& b);           // decoded (cached, any thread)
void bakedToSamples(const BakedChunk& b, VoxelSamples& s);                       // into a fill
struct BakedLayer {
  u64 lineage = 0;           // bake passes keep it; a layer loaded from elsewhere gets a new one
  u64 seq = 0;               // every edit before this is baked
  std::unordered_map<u64, std::shared_ptr<const BakedChunk>> chunks;   // terrainNodeKey -> chunk
  bool plane = false;
  float voxel = 0.25f;       // the LOD0 voxel it was baked with (another voxel size cannot use it)
  const BakedChunk* find(int level, ivec3 c) const {   // (stubs too)
    auto it = chunks.find(terrainNodeKey(plane, level, c));
    return it == chunks.end() || it->second->level != level || it->second->c != c ? nullptr : it->second.get();
  }
  const BakedChunk* ready(int level, ivec3 c) const {   // resident only
    const BakedChunk* b = find(level, c);
    return b && !b->stub ? b : nullptr;
  }
  size_t stubs = 0;           // how many are not here yet
  // what it holds, without the ground: a joining client makes stubs of it and asks the server for regions as it needs them
  std::vector<u8> keyList() const;
  static std::shared_ptr<BakedLayer> fromKeyList(const u8* d, size_t n, u64 lineage, u64 seq, bool plane, float voxel);
  bool edited(dvec3 p) const;                 // inside a 4-voxel cell some baked edit reached
  // from the level-0 chunk holding p (false: not baked there); seq: the chunk's (only live edits from it apply on top)
  bool density(dvec3 p, float& d, u64* seq = nullptr) const;
  bool material(dvec3 p, u8& m, u64* seq = nullptr) const;
  size_t bytes() const;
};

inline bool editBoxHolds(const SdfEdit& e, dvec3 p) {
  double r = e.reach();
  dvec3 d = glm::abs(p - e.center);
  return d.x <= r && d.y <= r && d.z <= r;
}

template <class F> void EditList::forAt(dvec3 p, F&& f, u64 minSeq) const {
  if (last == first) return;
  u64 from = std::max(first, minSeq);
  const CellList* a = cellList(cellKey(cellOf(p)));
  const CellList* b = big.get();
  size_t i = 0, j = 0, na = a ? a->size() : 0, nb = b ? b->size() : 0;
  while (i < na || j < nb) {   // the two ascending lists merged: edits stay in order
    u32 k;
    if (j >= nb || (i < na && (*a)[i] < (*b)[j])) k = (*a)[i++];
    else k = (*b)[j++];
    u64 seq = ibase + k;
    if (seq < from || seq >= last) continue;
    const SdfEdit& e = at(seq);
    if (editBoxHolds(e, p)) f(e);
  }
}

}  // namespace kosmos
