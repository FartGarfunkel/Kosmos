// worldstore.cpp: the continuous, incremental world store and player records. See worldstore.h.
// Region files follow DokuQuest's DQR1 (src/world/region.cpp: a table, then blobs, the whole file replaced atomically;
// the owner's own code) with a CRC per blob and the chunk's level and coordinates in the table, so a terrain learns
// what is baked from the tables alone (stubs) and reads a region's blobs only when it wants them.
#include "worldstore.h"

#include <miniz.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <ctime>
#include <deque>
#include <filesystem>
#include <unordered_set>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <io.h>
#endif

#include "app.h"
#include "savegame.h"
#include "streaming.h"
#include "terrain_edits.h"

namespace kosmos {
namespace fs = std::filesystem;

// ---- durable files -------------------------------------------------------------------------------------------------------
static u32 crc32Of(const void* d, size_t n) { return (u32)mz_crc32(MZ_CRC32_INIT, (const u8*)d, n); }
static bool syncFile(FILE* f) {
  if (fflush(f) != 0) return false;
#ifndef _WIN32
  return ::fsync(fileno(f)) == 0;
#else
  return _commit(_fileno(f)) == 0;
#endif
}
static void syncDir(const fs::path& d) {
#ifndef _WIN32
  int fd = ::open(d.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd >= 0) {
    ::fsync(fd);
    ::close(fd);
  }
#else
  (void)d;
#endif
}
// temp file, fsync, (old one kept as .bak when asked), rename, fsync of the folder
static bool writeDurable(const std::string& path, const void* data, size_t n, bool keepBak = false) {
  fs::path p(path);
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::string tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(data, 1, n, f) == n && syncFile(f);
  fclose(f);
  if (!ok) return fs::remove(tmp, ec), false;
  if (keepBak && fs::exists(p, ec)) fs::rename(p, path + ".bak", ec);
  fs::rename(tmp, p, ec);
  if (ec) return false;
  syncDir(p.parent_path());
  return true;
}
static bool readAll(const std::string& path, std::vector<u8>& out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize(n > 0 ? (size_t)n : 0);
  bool ok = n <= 0 || fread(out.data(), 1, (size_t)n, f) == (size_t)n;
  fclose(f);
  return ok;
}
static void w32(u8* p, u32 v) {
  for (int i = 0; i < 4; i++) p[i] = u8(v >> (i * 8));
}
static void w64(u8* p, u64 v) {
  for (int i = 0; i < 8; i++) p[i] = u8(v >> (i * 8));
}
static u32 r32(const u8* p) { return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24; }
static u64 r64(const u8* p) { return u64(r32(p)) | u64(r32(p + 4)) << 32; }

// ---- the IO thread ----------------------------------------------------------------------------------------------------------
namespace {
struct Io {
  std::thread t;
  std::mutex mu;
  std::condition_variable cv, idle;
  std::deque<std::function<void()>> q;
  bool stop = false;
  int busy = 0;
  std::atomic<u64> bytesWritten{0}, writes{0};
  void start() {
    if (t.joinable()) return;
    stop = false;
    t = std::thread([this] {
      for (;;) {
        std::function<void()> fn;
        {
          std::unique_lock lk(mu);
          cv.wait(lk, [&] { return stop || !q.empty(); });
          if (q.empty()) return;
          fn = std::move(q.front());
          q.pop_front();
          busy++;
        }
        fn();
        std::lock_guard lk(mu);
        busy--;
        if (q.empty() && !busy) idle.notify_all();
      }
    });
  }
  void post(std::function<void()> fn) {
    start();
    std::lock_guard lk(mu);
    q.push_back(std::move(fn));
    cv.notify_one();
  }
  void wait() {
    if (!t.joinable()) return;
    std::unique_lock lk(mu);
    idle.wait(lk, [&] { return q.empty() && !busy; });
  }
  int pending() {
    std::lock_guard lk(mu);
    return (int)q.size() + busy;
  }
  ~Io() {
    {
      std::lock_guard lk(mu);
      stop = true;
      cv.notify_all();
    }
    if (t.joinable()) t.join();
  }
};
Io& io() {
  static Io i;
  return i;
}

// ---- region files ("KREG") ----------------------------------------------------------------------------------------------
// "KREG", u32 version, u32 count, u32 table CRC; count x 48-byte entries {u64 key, u32 offset, u32 length, u32 crc,
// u32 version, i64 unixTime, i32 cx, cy, cz, u8 level, u8 flags (1 surface), u16 0}; then the blobs.
constexpr u32 KREG_VERSION = 1;
constexpr size_t KREG_HEAD = 16, KREG_ENTRY = 48;
struct RegionEntry {
  u64 key = 0;
  int level = 0;
  ivec3 c{0};
  bool surface = false;
  i64 time = 0;
  std::shared_ptr<const BakedChunk> chunk;   // (blob inside)
};
std::vector<u8> encodeRegion(const std::vector<RegionEntry>& es) {
  size_t total = KREG_HEAD + es.size() * KREG_ENTRY;
  for (auto& e : es) total += e.chunk->blob.size();
  std::vector<u8> out(total);
  memcpy(out.data(), "KREG", 4);
  w32(out.data() + 4, KREG_VERSION);
  w32(out.data() + 8, (u32)es.size());
  size_t off = KREG_HEAD + es.size() * KREG_ENTRY;
  for (size_t i = 0; i < es.size(); i++) {
    u8* t = out.data() + KREG_HEAD + i * KREG_ENTRY;
    const auto& e = es[i];
    const auto& b = e.chunk->blob;
    w64(t, e.key);
    w32(t + 8, (u32)off);
    w32(t + 12, (u32)b.size());
    w32(t + 16, crc32Of(b.data(), b.size()));
    w32(t + 20, 1);
    w64(t + 24, (u64)e.time);
    w32(t + 32, (u32)e.c.x), w32(t + 36, (u32)e.c.y), w32(t + 40, (u32)e.c.z);
    t[44] = (u8)e.level, t[45] = e.surface ? 1 : 0, t[46] = t[47] = 0;
    memcpy(out.data() + off, b.data(), b.size());
    off += b.size();
  }
  w32(out.data() + 12, crc32Of(out.data() + KREG_HEAD, es.size() * KREG_ENTRY));
  return out;
}
// the table only (blobs: false) or everything, each blob checked against its CRC (a damaged one is left out)
bool readRegion(const std::string& path, std::vector<RegionEntry>& out, bool blobs, std::string* err = nullptr) {
  out.clear();
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  u8 h[KREG_HEAD];
  bool ok = fread(h, 1, KREG_HEAD, f) == KREG_HEAD && memcmp(h, "KREG", 4) == 0 && r32(h + 4) <= KREG_VERSION;
  u32 n = ok ? r32(h + 8) : 0;
  std::vector<u8> table(n * KREG_ENTRY);
  ok = ok && n < 1000000 && fread(table.data(), 1, table.size(), f) == table.size() && crc32Of(table.data(), table.size()) == r32(h + 12);
  if (!ok) {
    fclose(f);
    if (err) *err = "damaged table";
    return false;
  }
  std::vector<u8> blob;
  for (u32 i = 0; i < n; i++) {
    const u8* t = table.data() + i * KREG_ENTRY;
    RegionEntry e;
    e.key = r64(t);
    e.time = (i64)r64(t + 24);
    e.c = ivec3((i32)r32(t + 32), (i32)r32(t + 36), (i32)r32(t + 40));
    e.level = t[44];
    e.surface = t[45] & 1;
    if (blobs) {
      u32 off = r32(t + 8), len = r32(t + 12);
      blob.resize(len);
      if (fseek(f, (long)off, SEEK_SET) != 0 || fread(blob.data(), 1, len, f) != len || crc32Of(blob.data(), len) != r32(t + 16)) {
        if (err) *err = "damaged blob";
        continue;
      }
      e.chunk = decodeBakedBlob(blob.data(), blob.size());
      if (!e.chunk) continue;
    }
    out.push_back(std::move(e));
  }
  fclose(f);
  return true;
}

// region of a chunk: its corner in level-0 chunks, 8 a side
u64 regionOf(int level, ivec3 c) { return bakedRegionOf(level, c); }
ivec3 regionCoords(u64 r) {
  auto sx = [](u64 v) { return (int)(i64(v << 43) >> 43); };
  return ivec3(sx(r >> 42), sx((r >> 21) & 0x1fffff), sx(r & 0x1fffff));
}
std::string regionFile(const std::string& tdir, u64 r) {
  ivec3 c = regionCoords(r);
  return strf("%s/r.%d.%d.%d.kreg", tdir.c_str(), c.x, c.y, c.z);
}

// ---- the journal ---------------------------------------------------------------------------------------------------------
// "KEDJ" u32 version; records [u8 type][u64 seq][32-byte edit if type 1][u32 CRC32 of what came before in the record].
// type 1: edit `seq`; type 2: the log was cut back to end at `seq` (an undo). Read until the first bad record.
constexpr u8 J_EDIT = 1, J_TRUNC = 2;
struct Journal {   // IO thread only
  std::string path;
  FILE* f = nullptr;
  bool dirty = false;
  u64 bytes = 0;
  void close() {
    if (f) syncFile(f), fclose(f), f = nullptr;
  }
  bool openAppend() {
    if (f) return true;
    bool fresh = !fs::exists(path);
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    f = fopen(path.c_str(), "ab");
    if (f && fresh) {
      u8 h[8];
      memcpy(h, "KEDJ", 4);
      w32(h + 4, 1);
      fwrite(h, 1, 8, f);
    }
    return f != nullptr;
  }
};
void journalRecord(std::vector<u8>& out, u8 type, u64 seq, const SdfEdit* e) {
  size_t at = out.size();
  out.push_back(type);
  out.resize(at + 9);
  w64(out.data() + at + 1, seq);
  if (e) {
    EditRecord r = packEdit(*e);
    out.insert(out.end(), r.b, r.b + 32);
  }
  u32 crc = crc32Of(out.data() + at, out.size() - at);
  out.resize(out.size() + 4);
  w32(out.data() + out.size() - 4, crc);
}
// the live edits it holds from `base` on (edits before base are baked)
bool readJournal(const std::string& path, u64 base, std::vector<SdfEdit>& out) {
  out.clear();
  std::vector<u8> d;
  if (!readAll(path, d) || d.size() < 8 || memcmp(d.data(), "KEDJ", 4) != 0) return false;
  std::map<u64, SdfEdit> log;   // seq -> edit (a truncation drops the tail)
  u64 end = base;
  size_t at = 8;
  while (at + 13 <= d.size()) {
    u8 type = d[at];
    size_t len = type == J_EDIT ? 1 + 8 + 32 : type == J_TRUNC ? 1 + 8 : 0;
    if (!len || at + len + 4 > d.size() || crc32Of(d.data() + at, len) != r32(d.data() + at + len)) break;   // a torn tail
    u64 seq = r64(d.data() + at + 1);
    if (type == J_EDIT) {
      EditRecord r;
      memcpy(r.b, d.data() + at + 9, 32);
      if (seq >= base) log[seq] = unpackEdit(r);
      end = std::max(end, seq + 1);
    } else {
      log.erase(log.lower_bound(seq), log.end());
      end = std::max(base, seq);
    }
    at += len + 4;
  }
  for (u64 s = base; s < end; s++) {   // contiguous from the base
    auto it = log.find(s);
    if (it == log.end()) break;
    out.push_back(it->second);
  }
  return true;
}

// ---- state ---------------------------------------------------------------------------------------------------------------
struct TStore {   // one terrain in the store (main thread)
  u64 guid = 0;
  u32 entity = 0;
  std::string dir;
  std::shared_ptr<Journal> journal = std::make_shared<Journal>();
  std::shared_ptr<const EditList> journaledSnap;   // what the journal holds (compared each frame)
  u64 journaledEnd = 0;
  bool journalDirty = false;
  std::unordered_set<u64> regions;                 // region files on disk (or being written)
  std::unordered_set<u64> loading, loaded;         // regions read on demand
  std::vector<std::shared_ptr<const BakedChunk>> arrived;   // read, waiting to join the terrain (once a frame)
  u64 bakedSeq = 0, lineage = 0;
  bool attached = false;
};
struct Capture {
  std::vector<u32> ids;
  size_t next = 0;
  json head, ents = json::array();
  std::unordered_map<std::string, json> cells;      // streamed entities by cell
  std::unordered_map<std::string, u64> cellEpochs;  // each loaded cell's epoch when the capture began
  double started = 0, mainMs = 0;
  std::vector<std::function<void(bool)>> done;
};
struct Cell {   // a place streamed entities live in
  u64 frame = 0;   // the guid of the planet / flat land it is in (0: no frame)
  ivec3 c{0};
  bool onDisk = false, loaded = false, loading = false;
  u64 epoch = 0;   // bumps when it loads or unloads (a capture that saw an older one leaves its file alone)
  u64 hash = 0;    // of what its file holds
};
struct CellLoad {   // a cell read from disk, being made a few entities a frame
  std::string key;
  json ents;
  size_t next = 0;
  std::unordered_map<u32, u32> remap;
  u32 frameId = 0;
};
// Streamed entities: the component marks the root of what moves together (a prop, a dropped item, an NPC, a small
// build: its children go with it). Persistent entities (planets, players, managers) stay in scene.kscn.
struct Streamed : Component {
  static constexpr const char* TYPE = "Streamed";
  const char* typeName() const override { return TYPE; }
};
struct State {
  bool open = false;
  std::string dir, name, legacyScene;   // legacyScene: an old worlds/<name>/scene.json to read once
  json info = json::object();           // world.json
  std::unordered_map<u64, TStore> terrains;   // by terrain entity guid
  std::unique_ptr<Capture> cap;
  double lastSave = 0, lastSync = 0, lastScan = 0;
  u64 gen = 1;                          // bumps on close/restore: IO results of an older world are dropped
  int saves = 0;
  double lastSaveMs = 0, lastCaptureMs = 0, worstSliceMs = 0, lastSaveBytes = 0;
  std::unordered_map<std::string, Cell> cells;   // "frameHex/c.x.y.z"
  std::deque<CellLoad> cellLoads;
  double lastCellCheck = 0;
  u64 cellsLoaded = 0, cellsUnloaded = 0, cellWrites = 0, cellEntitiesMade = 0;
  double worstCellSliceMs = 0;
  std::unordered_map<u64, u64> gridRevs;   // grid guid -> the revision its file holds (written only when changed)
  u64 gridWrites = 0, gridSkips = 0;
  double sliceMs = 0;                   // this frame's
  // main-thread time persistence took per frame (bake passes finishing, journals, capture slices, finishing a save)
  double worstFrameMs = 0, sumMs = 0, worstCpuMs = 0;
  u64 frames = 0, over1 = 0, over2 = 0, over4 = 0, cpuOver2 = 0, cpuOver4 = 0;
};
State& S() {
  static State s;
  return s;
}
std::string hex(u64 v) { return strf("%016llx", (unsigned long long)v); }

// the streamed root an entity belongs to (itself or an ancestor with Streamed), or null
const Entity* streamedRoot(const Scene& sc, const Entity* e) {
  for (const Entity* x = e; x; x = sc.get(x->parent))
    if (x->get<Streamed>()) return x;
  return nullptr;
}
std::string cellKeyOf(const Scene& sc, const Entity& root, u64* frameOut = nullptr, ivec3* cOut = nullptr) {
  const Entity* f = sc.get(root.parent);
  u64 frame = f ? f->guid : 0;
  double size = std::max(8.0, world::options().cellSize);
  ivec3 c = ivec3(glm::floor(root.pos / size));
  if (frameOut) *frameOut = frame;
  if (cOut) *cOut = c;
  return strf("%s/c.%d.%d.%d", hex(frame).c_str(), c.x, c.y, c.z);
}
}  // namespace

world::Options& world::options() {
  static Options o;
  return o;
}

// ---- player records ------------------------------------------------------------------------------------------------------
namespace {
struct PlayersState {
  json records = json::object();
  std::unordered_set<std::string> dirty;
  std::string noStoreFile;
  struct Hook {
    std::string name;
    players::WriteFn write;
    players::ReadFn read;
    int module = 0;
  };
  std::vector<Hook> hooks;
};
PlayersState& P() {
  static PlayersState p;
  return p;
}
}  // namespace

std::string players::keyFor(const std::string& n) {
  std::string k;
  for (char c : n) k += std::isalnum((unsigned char)c) || c == '-' || c == '_' ? (char)std::tolower((unsigned char)c) : '_';
  return k.empty() ? "_" : k;
}
json players::get(const std::string& key) { return P().records.value(key, json()); }
void players::set(const std::string& key, const json& r) {
  P().records[key] = r;
  P().dirty.insert(key);
}
void players::erase(const std::string& key) {
  P().records.erase(key);
  P().dirty.insert(key);
}
std::vector<std::string> players::keys() {
  std::vector<std::string> k;
  for (auto& [key, v] : P().records.items()) k.push_back(key);
  return k;
}
json players::all() { return P().records; }
void players::replaceAll(const json& r) {
  for (auto& [k, v] : P().records.items()) P().dirty.insert(k);
  P().records = r.is_object() ? r : json::object();
  for (auto& [k, v] : P().records.items()) P().dirty.insert(k);
}
void players::load(const std::string& file) {
  PlayersState& p = P();
  p.noStoreFile = file;
  json j;
  if (S().open) return;   // (a world store has its own)
  if (loadJson(file, j) && j.is_object())
    for (auto& [k, v] : j.items())   // (keys from before players:: were lower-case names: made file-safe)
      if (!p.records.contains(keyFor(k))) p.records[keyFor(k)] = v;
}
void players::save() {
  PlayersState& p = P();
  if (S().open) {
    std::string dir = S().dir + "/players/";
    for (auto& k : p.dirty) {
      json r = p.records.value(k, json());
      std::string path = dir + keyFor(k) + ".json";
      io().post([r, path] {
        std::error_code ec;
        if (r.is_null()) fs::remove(path, ec);
        else {
          std::string s = r.dump(1);
          writeDurable(path, s.data(), s.size());
        }
      });
    }
    p.dirty.clear();
    return;
  }
  if (p.noStoreFile.empty()) return;
  std::string s = p.records.dump(1), path = p.noStoreFile;
  io().post([s, path] { writeDurable(path, s.data(), s.size()); });
  p.dirty.clear();
}
void players::addHook(const std::string& name, WriteFn w, ReadFn r) {
  auto& h = P().hooks;
  std::erase_if(h, [&](auto& x) { return x.name == name; });
  h.push_back({name, std::move(w), std::move(r), currentModule()});
}
void players::runWriteHooks(const Entity& e, json& rec) {
  for (auto& h : P().hooks)
    if (h.write) h.write(e, rec);
}
void players::runReadHooks(Entity& e, const json& rec) {
  for (auto& h : P().hooks)
    if (h.read) h.read(e, rec);
}
void playersDropModuleHooks(int module) { std::erase_if(P().hooks, [&](auto& h) { return h.module == module; }); }

static void loadStorePlayers() {
  PlayersState& p = P();
  p.records = json::object();
  p.dirty.clear();
  for (auto& f : listDir(S().dir + "/players")) {
    fs::path fp(f);
    std::string full = fp.is_absolute() ? f : S().dir + "/players/" + f;
    if (fs::path(full).extension() != ".json") continue;
    json r;
    if (loadJson(full, r) && r.is_object()) p.records[fs::path(full).stem().string()] = r;
  }
}

// ---- terrains ------------------------------------------------------------------------------------------------------------
static Terrain* terrainByGuid(u64 guid, Entity** out = nullptr) {
  Entity* e = engine().scene.findGuid(guid);
  if (out) *out = e;
  return e ? e->get<Terrain>() : nullptr;
}

// write chunks into their region files (merged with what each file holds), then the layer's meta, then the journal
// cut back to the live edits
static void storeChunks(TStore& ts, const std::vector<std::shared_ptr<const BakedChunk>>& chunks, u64 seq, u64 lineage, bool plane,
                        float voxel, std::vector<SdfEdit> live, u64 liveFirst) {
  std::unordered_map<u64, std::vector<RegionEntry>> byRegion;
  i64 now = (i64)std::time(nullptr);
  for (auto& b : chunks) {
    if (b->stub) continue;
    RegionEntry e;
    e.key = terrainNodeKey(plane, b->level, b->c);
    e.level = b->level, e.c = b->c, e.surface = b->surface, e.time = now, e.chunk = b;
    byRegion[regionOf(b->level, b->c)].push_back(std::move(e));
  }
  std::string tdir = ts.dir;
  for (auto& [r, es] : byRegion) {
    ts.regions.insert(r);
    std::string path = regionFile(tdir, r);
    io().post([path, es = std::move(es)]() mutable {
      std::vector<RegionEntry> have;
      readRegion(path, have, true);   // (what the file holds: replaced where re-baked)
      std::unordered_map<u64, size_t> at;
      for (size_t i = 0; i < have.size(); i++) at[have[i].key] = i;
      for (auto& e : es) {
        auto it = at.find(e.key);
        if (it != at.end()) have[it->second] = std::move(e);
        else at[e.key] = have.size(), have.push_back(std::move(e));
      }
      std::vector<u8> bytes = encodeRegion(have);
      if (!writeDurable(path, bytes.data(), bytes.size())) KERR("world: could not write %s", path.c_str());
      io().bytesWritten += bytes.size();
      io().writes++;
    });
  }
  ts.bakedSeq = seq, ts.lineage = lineage;
  json meta = {{"bakedSeq", std::to_string(seq)}, {"lineage", std::to_string(lineage)}, {"plane", plane}, {"voxel", voxel}};
  std::string mpath = tdir + "/meta.json";
  auto jr = ts.journal;
  io().post([meta, mpath, jr, live = std::move(live), liveFirst] {
    std::string s = meta.dump(1);
    writeDurable(mpath, s.data(), s.size());
    // the journal again, holding only the live edits (the baked ones are in the regions now)
    jr->close();
    std::vector<u8> d(8);
    memcpy(d.data(), "KEDJ", 4);
    w32(d.data() + 4, 1);
    for (size_t i = 0; i < live.size(); i++) journalRecord(d, J_EDIT, liveFirst + i, &live[i]);
    writeDurable(jr->path, d.data(), d.size());
    jr->bytes = d.size();
  });
}

// the terrain's journal follows its log: new edits appended, an undo as a cut
static void followLog(TStore& ts, Terrain& t) {
  auto cur = t.rt->field().edits;
  if (cur == ts.journaledSnap) return;
  const EditList& L = *cur;
  std::vector<u8> rec;
  u64 from = L.first;
  if (ts.journaledSnap && ts.journaledSnap->lineage == L.lineage) {
    u64 common = EditList::commonEnd(*ts.journaledSnap, L);
    if (common < ts.journaledEnd) journalRecord(rec, J_TRUNC, common, nullptr);
    from = std::max(common, L.first);
  } else journalRecord(rec, J_TRUNC, L.first, nullptr);   // another log: the journal holds this one from its start
  for (u64 s = from; s < L.last; s++) journalRecord(rec, J_EDIT, s, &L.at(s));
  ts.journaledSnap = cur;
  ts.journaledEnd = L.last;
  if (rec.empty()) return;
  ts.journalDirty = true;
  auto jr = ts.journal;
  io().post([jr, rec = std::move(rec)] {
    if (!jr->openAppend()) return;
    fwrite(rec.data(), 1, rec.size(), jr->f);
    jr->bytes += rec.size();
    jr->dirty = true;
  });
}

static void attachTerrain(Entity& e, Terrain& t) {
  State& st = S();
  TStore& ts = st.terrains[e.guid];
  ts.guid = e.guid;
  ts.entity = e.id;
  ts.dir = st.dir + "/terrain/" + hex(e.guid);
  ts.journal->path = ts.dir + "/journal.kedl";
  world::Options& o = world::options();
  t.rt->bake.enabled = o.bake;
  t.rt->bake.minEdits = o.bakeMinEdits;
  t.rt->bake.keepSeconds = o.bakeKeepSeconds;
  u64 guid = e.guid, gen = st.gen;
  t.rt->onBaked = [guid](const std::vector<std::shared_ptr<const BakedChunk>>& chunks, u64 seq) {
    State& s = S();
    auto it = s.terrains.find(guid);
    Terrain* tt = terrainByGuid(guid);
    if (!s.open || it == s.terrains.end() || !tt) return;
    auto L = tt->rt->baked();
    followLog(it->second, *tt);   // (the journal is complete before it is cut back)
    storeChunks(it->second, chunks, seq, L ? L->lineage : 0, L ? L->plane : false, L ? L->voxel : tt->p.voxel,
                tt->rt->editsFrom((int)std::min<u64>(seq, INT32_MAX)), std::max<u64>(seq, tt->rt->editBase()));
  };
  t.rt->onMissing = [guid, gen](int level, ivec3 c) {
    State& s = S();
    auto it = s.terrains.find(guid);
    if (!s.open || it == s.terrains.end() || s.gen != gen) return;
    TStore& ts = it->second;
    u64 r = regionOf(level, c);
    if (ts.loading.count(r) || ts.loaded.count(r) || !ts.regions.count(r)) return;
    ts.loading.insert(r);
    std::string path = regionFile(ts.dir, r);
    io().post([guid, gen, r, path] {
      std::vector<RegionEntry> es;
      std::string err;
      if (!readRegion(path, es, true, &err)) KWARN("world: %s: %s", path.c_str(), err.empty() ? "could not read" : err.c_str());
      std::vector<std::shared_ptr<const BakedChunk>> chunks;
      for (auto& e : es) chunks.push_back(e.chunk);
      jobs().runOnMain([guid, gen, r, chunks = std::move(chunks)] {
        State& s = S();
        auto it = s.terrains.find(guid);
        Terrain* tt = terrainByGuid(guid);
        if (s.gen != gen || it == s.terrains.end() || !tt) return;
        it->second.loading.erase(r);
        it->second.loaded.insert(r);
        auto& a = it->second.arrived;   // (joined in world::update: one new layer a frame however many regions came)
        a.insert(a.end(), chunks.begin(), chunks.end());
      });
    });
  };
  // a layer the store does not have yet (a scene or slot save brought it, or a new terrain): write it all
  auto L = t.rt->baked();
  if (L && L->lineage != ts.lineage && !L->chunks.empty()) {
    std::vector<std::shared_ptr<const BakedChunk>> all;
    for (auto& [k, b] : L->chunks)
      if (!b->stub) all.push_back(b);
    storeChunks(ts, all, L->seq, L->lineage, L->plane, L->voxel, t.rt->editsFrom(0), t.rt->editBase());
  }
  ts.journaledSnap.reset();
  followLog(ts, t);
  ts.attached = true;
}

// read a terrain's stored ground: region tables (stubs), meta, journal
static bool loadTerrainStore(Terrain& t, const json& j, std::vector<SdfEdit>& edits, u64& first, std::shared_ptr<const BakedLayer>& layer) {
  State& st = S();
  if (!st.open || !t.entity) return false;
  u64 guid = t.entity->guid;
  if (j.contains("store") && j["store"].is_string()) guid = std::stoull(j["store"].get<std::string>(), nullptr, 16);
  TStore& ts = st.terrains[t.entity->guid];
  ts.guid = t.entity->guid;
  ts.entity = t.entity->id;
  ts.dir = st.dir + "/terrain/" + hex(guid);
  ts.journal->path = ts.dir + "/journal.kedl";
  json meta;
  loadJson(ts.dir + "/meta.json", meta);
  ts.bakedSeq = meta.is_object() ? std::stoull(meta.value("bakedSeq", std::string("0"))) : 0;
  ts.lineage = meta.is_object() ? std::stoull(meta.value("lineage", std::string("0"))) : 0;
  auto l = std::make_shared<BakedLayer>();
  l->lineage = ts.lineage ? ts.lineage : newBakedLineage();
  l->seq = ts.bakedSeq;
  l->plane = meta.is_object() ? meta.value("plane", t.p.shape == TerrainShape::Plane) : t.p.shape == TerrainShape::Plane;
  l->voxel = meta.is_object() ? meta.value("voxel", t.p.voxel) : t.p.voxel;
  ts.regions.clear();
  ts.loaded.clear();
  ts.loading.clear();
  for (auto& f : listDir(ts.dir)) {
    std::string full = fs::path(f).is_absolute() ? f : ts.dir + "/" + f;
    if (fs::path(full).extension() != ".kreg") continue;
    std::vector<RegionEntry> es;
    if (!readRegion(full, es, false)) {
      KWARN("world: %s is damaged (skipped)", full.c_str());
      continue;
    }
    for (auto& e : es) {
      auto b = std::make_shared<BakedChunk>();
      b->stub = true, b->level = e.level, b->c = e.c, b->surface = e.surface, b->seq = l->seq;
      b->voxel = l->voxel * float(1 << e.level);
      l->chunks[terrainNodeKey(l->plane, e.level, e.c)] = b;
      ts.regions.insert(regionOf(e.level, e.c));
    }
  }
  l->stubs = l->chunks.size();
  // the live edits: the journal (newer than any scene capture), else the scene's own tail
  first = ts.bakedSeq;
  if (!readJournal(ts.journal->path, first, edits)) {
    edits.clear();
    if (j.contains("editLog") && j["editLog"].is_string()) {
      std::vector<u8> blob = base64Decode(j["editLog"].get_ref<const std::string&>());
      u64 f0 = 0;
      std::vector<SdfEdit> tail;
      if (unpackEditBlob(blob.data(), blob.size(), tail, &f0) && f0 <= first)
        for (u64 s = first; s - f0 < tail.size(); s++) edits.push_back(tail[s - f0]);
    }
  }
  layer = l->chunks.empty() && first == 0 ? nullptr : l;
  return true;
}

// ---- the scene file ("KSCN") -------------------------------------------------------------------------------------------------
// "KSCN", u32 version, u32 raw size, u32 CRC32 of the deflated bytes, then deflated msgpack
static std::vector<u8> packScene(const json& j) {
  std::vector<u8> raw = json::to_msgpack(j);
  mz_ulong n = mz_compressBound((mz_ulong)raw.size());
  std::vector<u8> out(16 + n);
  memcpy(out.data(), "KSCN", 4);
  w32(out.data() + 4, 1);
  w32(out.data() + 8, (u32)raw.size());
  if (mz_compress2(out.data() + 16, &n, raw.data(), (mz_ulong)raw.size(), 3) != MZ_OK) return {};
  out.resize(16 + n);
  w32(out.data() + 12, crc32Of(out.data() + 16, n));
  return out;
}
static bool unpackScene(const std::vector<u8>& d, json& j, std::string& err) {
  if (d.size() < 16 || memcmp(d.data(), "KSCN", 4) != 0) return err = "not a world scene", false;
  if (crc32Of(d.data() + 16, d.size() - 16) != r32(d.data() + 12)) return err = "damaged (CRC)", false;
  u32 size = r32(d.data() + 8);
  std::vector<u8> raw(size);
  mz_ulong n = size;
  if (mz_uncompress(raw.data(), &n, d.data() + 16, (mz_ulong)(d.size() - 16)) != MZ_OK || n != size) return err = "damaged (deflate)", false;
  j = json::from_msgpack(raw, true, false);
  if (j.is_discarded() || !j.is_object()) return err = "damaged (msgpack)", false;
  return true;
}

static json worldInfoNow() {
  Engine& en = engine();
  State& st = S();
  json w = st.info.is_object() ? st.info : json::object();
  i64 now = (i64)std::time(nullptr);
  w["format"] = "kosmos.world/1";
  w["minReadable"] = 1;
  w["name"] = st.name;
  w["project"] = paths::projectName();
  if (!w.contains("created")) w["created"] = now;
  w["lastPlayed"] = now;
  w["playSeconds"] = saves::playTime();
  w["gameVersion"] = en.project.is_object() ? en.project.value("version", "") : "";
  w["engine"] = "Kosmos 0.1";
  json ts = json::object();
  for (auto& [g, t] : st.terrains) ts[hex(g)] = {{"bakedSeq", std::to_string(t.bakedSeq)}, {"lineage", std::to_string(t.lineage)}};
  w["terrains"] = ts;
  return w;
}

// ---- entity cells ---------------------------------------------------------------------------------------------------------
static std::string cellFile(const std::string& key) { return S().dir + "/cells/" + key + ".kcel"; }
// write the cells whose entities changed: `cells` holds every loaded cell's entities as captured (a loaded cell missing
// from it has none left: its file goes). Cells loaded or unloaded since the capture began are left alone.
static void writeCells(std::unordered_map<std::string, json>& cells, const std::unordered_map<std::string, u64>* epochs) {
  State& st = S();
  auto write = [&](const std::string& key, const json& ents) {
    Cell& cell = st.cells[key];
    std::string dump = ents.dump();
    u64 h = hashString(dump);
    if (cell.onDisk && h == cell.hash) return;
    cell.hash = h;
    std::string path = cellFile(key);
    st.cellWrites++;
    if (ents.empty()) {
      cell.onDisk = false;
      io().post([path] {
        std::error_code ec;
        fs::remove(path, ec);
      });
      return;
    }
    cell.onDisk = true;
    json body = {{"format", "kosmos.cell/1"}, {"componentVersions", Scene::componentVersions()}, {"entities", ents}};
    io().post([path, body = std::move(body)] {
      std::vector<u8> bytes = packScene(body);
      writeDurable(path, bytes.data(), bytes.size());
    });
  };
  for (auto& [key, ents] : cells) {
    if (epochs) {
      auto it = epochs->find(key);
      if (it != epochs->end() && st.cells[key].epoch != it->second) continue;
    }
    st.cells[key].loaded = true;
    write(key, ents);
  }
  if (epochs)
    for (auto& [key, ep] : *epochs)
      if (!cells.count(key) && st.cells[key].epoch == ep && st.cells[key].loaded) write(key, json::array());
}

// sources: where cells must be (world positions)
static void cellSources(std::vector<dvec3>& out) {
  Engine& en = engine();
  Scene& sc = en.scene;
  out = sc.lodViewers;
  out.insert(out.end(), sc.streamViewers.begin(), sc.streamViewers.end());
  WorldXf fx = sc.world(sc.activeFrame);
  for (auto& [frame, local] : sc.physicsViewers) out.push_back(fx.toWorld(local));
  for (auto& p : en.players)
    if (Entity* e = sc.get(p.entity)) out.push_back(sc.world(e).pos);
}

static void updateCells() {
  State& st = S();
  Engine& en = engine();
  Scene& sc = en.scene;
  world::Options& o = world::options();
  double size = std::max(8.0, o.cellSize);
  // make the cells read from disk, a few entities a frame
  double t0 = nowSeconds(), budget = streaming::budgets().instantiateMs;
  while (!st.cellLoads.empty() && (nowSeconds() - t0) * 1000 < budget) {
    CellLoad& L = st.cellLoads.front();
    auto& es = L.ents;
    if (L.next == 0)
      for (auto& je : es) L.remap[je.value("id", 0u)] = sc.nextId++;
    while (L.next < es.size() && (nowSeconds() - t0) * 1000 < budget) {
      json je = es[L.next++];
      u32 oid = je.value("id", 0u), op = je.value("parent", 0u);
      je["id"] = L.remap[oid];
      if (L.remap.count(op)) je["parent"] = L.remap[op];
      else {   // the cell's roots: under their frame, found by guid
        Entity* f = sc.findGuid(std::stoull(je.value("parentGuid", std::string("0"))));
        je["parent"] = f ? f->id : 0u;
      }
      je.erase("parentGuid");
      json versions = Scene::componentVersions();
      sc.loadEntity(je, &versions);
      u32 id = L.remap[oid];
      if (Entity* e = sc.get(id))
        if (Entity* p = sc.get(e->parent)) p->children.push_back(id);
      st.cellEntitiesMade++;
    }
    if (L.next >= es.size()) {
      Cell& cell = st.cells[L.key];
      cell.loading = false;
      cell.loaded = true;
      cell.epoch++;
      st.cellsLoaded++;
      sc.revision++;
      st.cellLoads.pop_front();
    }
  }
  st.worstCellSliceMs = std::max(st.worstCellSliceMs, (nowSeconds() - t0) * 1000);
  if (en.time - st.lastCellCheck < 0.5) return;
  st.lastCellCheck = en.time;
  std::vector<dvec3> src;
  cellSources(src);
  auto nearest = [&](u64 frame, ivec3 c) {
    Entity* f = frame ? sc.findGuid(frame) : nullptr;
    if (frame && !f) return 1e300;
    WorldXf xf = f ? sc.world(f) : WorldXf{};
    dvec3 centre = xf.toWorld((dvec3(c) + 0.5) * size);
    double best = 1e300;
    for (auto& p : src) best = std::min(best, glm::distance(p, centre));
    return best;
  };
  // cells whose streamed entities are here are loaded (a scene that had them before the store, entities made in play)
  std::unordered_map<std::string, std::vector<u32>> live;
  for (auto& [id, e] : sc.entities())
    if (e->get<Streamed>()) {
      u64 frame;
      ivec3 c;
      std::string k = cellKeyOf(sc, *e, &frame, &c);
      live[k].push_back(id);
      Cell& cell = st.cells[k];
      cell.frame = frame, cell.c = c;
      if (!cell.loaded && !cell.loading && !cell.onDisk) cell.loaded = true;
    }
  if (!sc.playing) return;
  // load near, unload far (hysteresis between the two radii)
  int unloads = 0;
  for (auto& [key, cell] : st.cells) {
    double d = nearest(cell.frame, cell.c);
    if (!cell.loaded && !cell.loading && cell.onDisk && d < o.cellLoadRadius) {
      cell.loading = true;
      std::string path = cellFile(key), k = key;
      u64 gen = st.gen;
      io().post([path, k, gen] {
        std::vector<u8> bytes;
        json j;
        std::string err;
        bool ok = readAll(path, bytes) && unpackScene(bytes, j, err);
        jobs().runOnMain([k, gen, ok, j = std::move(j)]() mutable {
          State& s = S();
          if (s.gen != gen) return;
          if (!ok) {
            KWARN("world: cell %s could not be read", k.c_str());
            s.cells[k].loading = false;
            s.cells[k].onDisk = false;
            return;
          }
          CellLoad L;
          L.key = k;
          L.ents = j.value("entities", json::array());
          s.cellLoads.push_back(std::move(L));
        });
      });
    } else if (cell.loaded && d > o.cellUnloadRadius && unloads < 4) {   // save it and let it go
      auto it = live.find(key);
      json ents = json::array();
      std::vector<u32> roots = it == live.end() ? std::vector<u32>{} : it->second;
      {
        SaveScope scope(SaveFor::Store);
        for (u32 r : roots) {
          std::vector<u32> stack{r};
          while (!stack.empty()) {
            u32 id = stack.back();
            stack.pop_back();
            Entity* e = sc.get(id);
            if (!e) continue;
            json je = entityToJson(*e);
            if (id == r) {
              const Entity* f = sc.get(e->parent);
              je["parentGuid"] = std::to_string(f ? f->guid : 0);
            }
            ents.push_back(std::move(je));
            for (u32 k : e->children) stack.push_back(k);
          }
        }
      }
      std::unordered_map<std::string, json> one{{key, std::move(ents)}};
      writeCells(one, nullptr);
      for (u32 r : roots) sc.destroy(r);
      cell.loaded = false;
      cell.epoch++;
      st.cellsUnloaded++;
      unloads++;
    }
  }
}

// a capture done: the rest off the main thread
static void finishCapture(std::unique_ptr<Capture> cap) {
  State& st = S();
  Engine& en = engine();
  json bundle;
  cap->head["entities"] = std::move(cap->ents);
  bundle["format"] = "kosmos.worldscene/1";
  bundle["scene"] = std::move(cap->head);
  bundle["runtime"] = saves::captureRuntime();
  bundle["data"] = saves::captureHooks();
  bundle["playSeconds"] = saves::playTime();
  bundle["gameVersion"] = en.project.is_object() ? en.project.value("version", "") : "";
  json info = worldInfoNow();
  st.info = info;
  players::save();
  writeCells(cap->cells, &cap->cellEpochs);
  std::string dir = st.dir;
  double mainMs = cap->mainMs, started = cap->started;
  auto done = std::move(cap->done);
  u64 gen = st.gen;
  io().post([bundle = std::move(bundle), info, dir, mainMs, started, done = std::move(done), gen] {
    std::vector<u8> bytes = packScene(bundle);
    bool ok = !bytes.empty() && writeDurable(dir + "/scene.kscn", bytes.data(), bytes.size(), true);
    std::string w = info.dump(1);
    ok = ok && writeDurable(dir + "/world.json", w.data(), w.size());
    io().bytesWritten += bytes.size();
    double total = (nowSeconds() - started) * 1000;
    size_t n = bytes.size();
    jobs().runOnMain([ok, n, total, mainMs, done, gen] {
      State& s = S();
      if (s.gen == gen) {
        s.saves++;
        s.lastSaveMs = total;
        s.lastCaptureMs = mainMs;
        s.lastSaveBytes = (double)n;
      }
      if (ok) KLOG("world: saved %s (scene %s, %.1f ms on the main thread, %.0f ms in all)", s.name.c_str(), fmtBytes((double)n).c_str(), mainMs, total);
      else KERR("world: could not save %s", s.dir.c_str());
      for (auto& d : done)
        if (d) d(ok);
    });
  });
}

static void startCapture(std::function<void(bool)> done) {
  State& st = S();
  Scene& sc = engine().scene;
  if (st.cap) {   // one is running: this save rides on it
    if (done) st.cap->done.push_back(std::move(done));
    return;
  }
  auto cap = std::make_unique<Capture>();
  cap->started = nowSeconds();
  json& h = cap->head;
  h["format"] = "kosmos.scene/2";
  h["componentVersions"] = Scene::componentVersions();
  h["name"] = sc.name;
  h["time"] = sc.time;
  h["timeScale"] = sc.timeScale;
  h["starId"] = std::to_string(sc.starId);
  h["nextId"] = sc.nextId;
  h["activeFrame"] = sc.activeFrame;
  for (auto& [id, e] : sc.entities()) cap->ids.push_back(id);
  std::sort(cap->ids.begin(), cap->ids.end());
  for (auto& [k, cell] : st.cells)
    if (cell.loaded) cap->cellEpochs[k] = cell.epoch;
  if (done) cap->done.push_back(std::move(done));
  st.cap = std::move(cap);
}

// capture entities until the slice is spent (budget <= 0: all of them now)
static void stepCapture(double budgetMs) {
  State& st = S();
  if (!st.cap) return;
  Capture& c = *st.cap;
  Scene& sc = engine().scene;
  double t0 = nowSeconds();
  SaveScope scope(SaveFor::Store);
  // every terrain's journal is up to date before its tail goes into the scene
  for (auto& [g, ts] : st.terrains)
    if (Terrain* t = terrainByGuid(g)) followLog(ts, *t);
  while (c.next < c.ids.size()) {
    if (Entity* e = sc.get(c.ids[c.next]); e && savesEntity(sc, *e)) {   // (polishA: save filters, scene.h)
      if (const Entity* root = streamedRoot(sc, e)) {   // a streamed entity: its cell's file, not the scene's
        json je = entityToJson(*e);
        if (root == e) {   // (the root's parent is its frame: by guid, the frame's id may differ when the cell comes back)
          const Entity* f = sc.get(e->parent);
          je["parentGuid"] = std::to_string(f ? f->guid : 0);
        }
        c.cells[cellKeyOf(sc, *root)].push_back(std::move(je));
      } else
        c.ents.push_back(entityToJson(*e));
    }
    c.next++;
    if (budgetMs > 0 && (nowSeconds() - t0) * 1000 > budgetMs) break;
  }
  double ms = (nowSeconds() - t0) * 1000;
  c.mainMs += ms;
  st.sliceMs = std::max(st.sliceMs, ms);
  st.worstSliceMs = std::max(st.worstSliceMs, ms);
  if (c.next >= c.ids.size()) {
    auto cap = std::move(st.cap);
    double f0 = nowSeconds();
    finishCapture(std::move(cap));
    st.sliceMs += (nowSeconds() - f0) * 1000;
    st.worstSliceMs = std::max(st.worstSliceMs, st.sliceMs);
  }
}

// ---- world:: ------------------------------------------------------------------------------------------------------------------
bool world::isOpen() { return S().open; }
const std::string& world::dir() { return S().dir; }
std::string world::name() { return S().name; }
bool world::hasScene() { return fileExists(S().dir + "/scene.kscn") || fileExists(S().dir + "/scene.kscn.bak") || !S().legacyScene.empty(); }
bool world::saving() { return S().cap != nullptr || io().pending() > 0; }
void world::flushIo() { io().wait(); }

static void readProjectOptions() {
  world::Options& o = world::options();
  const json& p = engine().project;
  if (p.is_object() && p.contains("world") && p["world"].is_object()) {
    const json& w = p["world"];
    o.autosaveSeconds = w.value("autosaveSeconds", o.autosaveSeconds);
    o.bake = w.value("bake", o.bake);
    o.bakeMinEdits = w.value("bakeMinEdits", o.bakeMinEdits);
    o.bakeKeepSeconds = w.value("bakeKeepSeconds", o.bakeKeepSeconds);
  }
}

bool world::open(const std::string& dirIn, std::string* err) {
  State& st = S();
  if (st.open) close(true);
  std::error_code ec;
  fs::create_directories(dirIn, ec);
  if (ec) {
    if (err) *err = "cannot make " + dirIn;
    return false;
  }
  readProjectOptions();
  st = State{};
  st.gen = (u64)(nowSeconds() * 1000) + 1;
  st.dir = fs::absolute(dirIn).lexically_normal().string();
  st.name = fs::path(st.dir).filename().string();
  json info;
  if (loadJson(st.dir + "/world.json", info) && info.is_object()) {
    if (info.value("minReadable", 1) > 1) {
      if (err) *err = "made by a newer engine";
      return false;
    }
    st.info = info;
    st.name = info.value("name", st.name);
  } else if (fileExists(st.dir + "/scene.json")) st.legacyScene = st.dir + "/scene.json";   // a world from before stores
  st.open = true;
  st.lastSave = engine().time;
  loadStorePlayers();
  std::error_code ec2;
  for (auto it = fs::recursive_directory_iterator(st.dir + "/cells", ec2); !ec2 && it != fs::recursive_directory_iterator(); it.increment(ec2)) {
    if (!it->is_regular_file() || it->path().extension() != ".kcel") continue;
    std::string key = it->path().parent_path().filename().string() + "/" + it->path().stem().string();
    Cell& cell = st.cells[key];
    cell.onDisk = true;
    cell.frame = std::stoull(it->path().parent_path().filename().string(), nullptr, 16);
    if (sscanf(it->path().stem().string().c_str(), "c.%d.%d.%d", &cell.c.x, &cell.c.y, &cell.c.z) != 3) st.cells.erase(key);
  }
  KLOG("world: opened %s%s", st.dir.c_str(), st.legacyScene.empty() ? (st.info.empty() ? " (new)" : "") : " (an old scene.json world: it becomes a store)");
  return true;
}

bool world::load(Scene& sc) {
  State& st = S();
  Engine& en = engine();
  if (!st.open) return false;
  json bundle, scene;
  std::string err;
  if (!st.legacyScene.empty()) {
    if (!loadJson(st.legacyScene, scene)) return KERR("world: cannot read %s", st.legacyScene.c_str()), false;
  } else {
    std::vector<u8> d;
    bool ok = false;
    for (const char* f : {"/scene.kscn", "/scene.kscn.bak"}) {
      if (!readAll(st.dir + f, d)) continue;
      std::string e;
      if (unpackScene(d, bundle, e)) {
        ok = true;
        if (std::string(f).ends_with(".bak")) KWARN("world: using the backup scene (%s)", err.c_str());
        break;
      }
      err = e;
    }
    if (!ok) return KERR("world: %s: %s", st.dir.c_str(), err.empty() ? "no scene" : err.c_str()), false;
    scene = bundle.value("scene", json());
  }
  if (!scene.is_object() || !scene.contains("entities")) return KERR("world: the scene in %s is not a scene", st.dir.c_str()), false;
  st.gen++;
  st.terrains.clear();
  if (en.server) {
    sc.clear();
    sc.load(scene);
    sc.playing = true;
  } else if (!en.loadPlayState(scene))
    return false;
  if (bundle.is_object()) {
    saves::restoreRuntime(bundle.value("runtime", json::object()), bundle.value("playSeconds", 0.0));
    if (bundle.contains("data")) saves::restoreHooks(bundle["data"], bundle.value("gameVersion", ""));
  }
  attach(sc);
  if (!st.legacyScene.empty()) {   // the old file becomes a store now
    save(true);
    std::error_code ec;
    fs::rename(st.legacyScene, st.legacyScene + ".old", ec);
    st.legacyScene.clear();
  }
  KLOG("world: loaded %s (%d entities)", st.name.c_str(), (int)sc.entities().size());
  return true;
}

void world::attach(Scene& sc) {
  State& st = S();
  if (!st.open) return;
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->rt) {
      auto it = st.terrains.find(e->guid);
      if (it != st.terrains.end() && it->second.attached && it->second.entity == id) continue;
      attachTerrain(*e, *t);
    }
}

void world::save(bool wait, std::function<void(bool)> done) {
  State& st = S();
  if (!st.open) {
    if (done) done(false);
    return;
  }
  attach(engine().scene);
  startCapture(std::move(done));
  st.lastSave = engine().time;
  if (wait) {
    stepCapture(0);
    for (auto& [g, ts] : st.terrains)
      if (ts.journal->f || ts.journalDirty) io().post([jr = ts.journal] {
          if (jr->f) syncFile(jr->f);
        });
    io().wait();
    jobs().pumpMain(1.0);   // (the done callbacks)
  }
}

void world::snapshot(const std::string& to, std::function<void(bool)> done) {
  State& st = S();
  if (!st.open) {
    if (done) done(false);
    return;
  }
  std::string from = st.dir;
  io().post([from, to, done] {
    std::error_code ec;
    fs::remove_all(to, ec);
    fs::create_directories(to, ec);
    bool ok = !ec;
    size_t links = 0, copies = 0;
    for (auto it = fs::recursive_directory_iterator(from, ec); ok && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      std::string fn = it->path().filename().string();
      if (!it->is_regular_file() || fn.ends_with(".tmp")) continue;
      fs::path rel = fs::relative(it->path(), from, ec), dst = fs::path(to) / rel;
      fs::create_directories(dst.parent_path(), ec);
      std::error_code e2;
      // files that are only ever replaced share their bytes (hard links); the journal grows in place: a copy
      if (fn != "journal.kedl") fs::create_hard_link(it->path(), dst, e2);
      if (fn == "journal.kedl" || e2) {
        fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, e2);
        copies++;
        if (e2) ok = false;
      } else
        links++;
    }
    syncDir(to);
    KLOG("world: snapshot to %s (%zu hard links, %zu copies)", to.c_str(), links, copies);
    if (done) jobs().runOnMain([done, ok] { done(ok); });
  });
}

bool world::restore(const std::string& from, Scene& sc) {
  State& st = S();
  if (!st.open || !fileExists(from + "/world.json")) return false;
  st.cap.reset();
  io().wait();
  for (auto& [g, ts] : st.terrains) io().post([jr = ts.journal] { jr->close(); });
  io().wait();
  st.gen++;
  std::string dir = st.dir;
  std::error_code ec;
  for (auto& p : fs::directory_iterator(dir, ec)) fs::remove_all(p.path(), ec);
  size_t n = 0;
  for (auto it = fs::recursive_directory_iterator(from, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec || !it->is_regular_file()) continue;
    fs::path dst = fs::path(dir) / fs::relative(it->path(), from, ec);
    fs::create_directories(dst.parent_path(), ec);
    std::error_code e2;
    if (it->path().filename() != "journal.kedl") fs::create_hard_link(it->path(), dst, e2);
    if (it->path().filename() == "journal.kedl" || e2) fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, e2);
    n++;
  }
  std::string name = st.name;
  st.open = false;   // (reopened as the snapshot: nothing of the old state may be saved over it)
  if (!world::open(dir)) return false;
  KLOG("world: %s restored from %s (%zu files)", name.c_str(), from.c_str(), n);
  return load(sc);
}

void world::close(bool save) {
  State& st = S();
  if (!st.open) return;
  if (save) world::save(true);
  for (auto& [g, ts] : st.terrains) {
    io().post([jr = ts.journal] { jr->close(); });
    if (Terrain* t = terrainByGuid(g)) t->rt->onBaked = nullptr, t->rt->onMissing = nullptr, t->rt->bake.enabled = false;
  }
  io().wait();
  KLOG("world: closed %s", st.dir.c_str());
  st.open = false;
  st.gen++;
  st.terrains.clear();
  st.cap.reset();
}

json world::status() {
  State& st = S();
  json ts = json::object();
  for (auto& [g, t] : st.terrains) {
    Terrain* tt = terrainByGuid(g);
    auto L = tt ? tt->rt->baked() : nullptr;
    ts[hex(g)] = {{"entity", t.entity}, {"regions", t.regions.size()}, {"loadedRegions", t.loaded.size()}, {"loading", t.loading.size()},
                  {"bakedSeq", t.bakedSeq}, {"journalEnd", t.journaledEnd}, {"stubs", L ? L->stubs : 0}, {"bakedChunks", L ? L->chunks.size() : 0},
                  {"live", tt ? tt->rt->editCount() - (int)tt->rt->editBase() : 0}};
  }
  // bytes on disk
  u64 bytes = 0, files = 0;
  std::error_code ec;
  if (st.open)
    for (auto it = fs::recursive_directory_iterator(st.dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec))
      if (!ec && it->is_regular_file()) bytes += it->file_size(ec), files++;
  return {{"open", st.open}, {"dir", st.dir}, {"name", st.name}, {"saves", st.saves}, {"capturing", st.cap != nullptr},
          {"ioPending", io().pending()}, {"lastSaveMs", st.lastSaveMs}, {"lastCaptureMainMs", st.lastCaptureMs},
          {"worstSliceMs", st.worstSliceMs}, {"lastSceneBytes", st.lastSaveBytes}, {"diskBytes", bytes}, {"files", files},
          {"ioBytesWritten", io().bytesWritten.load()}, {"regionWrites", io().writes.load()}, {"terrains", ts},
          {"players", P().records.size()}, {"autosaveSeconds", options().autosaveSeconds},
          {"grids", {{"written", st.gridWrites}, {"unchanged", st.gridSkips}}},
          {"cells", {{"known", st.cells.size()}, {"loaded", std::count_if(st.cells.begin(), st.cells.end(), [](auto& c) { return c.second.loaded; })},
                     {"loads", st.cellsLoaded}, {"unloads", st.cellsUnloaded}, {"writes", st.cellWrites}, {"entitiesMade", st.cellEntitiesMade},
                     {"pending", st.cellLoads.size()}, {"worstSliceMs", st.worstCellSliceMs}}},
          {"mainThread", {{"frames", st.frames}, {"worstMs", st.worstFrameMs}, {"meanMs", st.frames ? st.sumMs / st.frames : 0.0},
                          {"over1ms", st.over1}, {"over2ms", st.over2}, {"over4ms", st.over4}, {"worstCpuMs", st.worstCpuMs},
                          {"cpuOver2ms", st.cpuOver2}, {"cpuOver4ms", st.cpuOver4}}}};
}

static void updateInner();
static double g_partMs[5];   // this frame: journals, region arrivals, cells, capture slice (+ finishing a save), autosave start
void world::update(double) {
  State& st = S();
  double t0 = nowSeconds(), c0 = threadCpuMs();
  for (double& p : g_partMs) p = 0;
  updateInner();
  double bake = takeBakeMainMs(), ms = (nowSeconds() - t0) * 1000 + bake;
  double cpu = threadCpuMs() - c0 + takeBakeMainCpuMs();   // (wall time also counts the OS running other threads)
  if (!st.open) return;
  st.frames++;
  st.sumMs += ms;
  st.worstFrameMs = std::max(st.worstFrameMs, ms);
  st.worstCpuMs = std::max(st.worstCpuMs, cpu);
  st.over1 += ms > 1, st.over2 += ms > 2, st.over4 += ms > 4;
  st.cpuOver2 += cpu > 2, st.cpuOver4 += cpu > 4;
  if (ms > 2)   // which part (tests: no frame over 4 ms from saving)
    KLOG("world: a %.2f ms persistence frame (%.2f ms of CPU): bake finish %.2f, journals %.2f, regions in %.2f, cells %.2f, capture %.2f, autosave %.2f", ms,
         cpu, bake, g_partMs[0], g_partMs[1], g_partMs[2], g_partMs[3], g_partMs[4]);
}
static void updateInner() {
  State& st = S();
  Engine& en = engine();
  st.sliceMs = 0;
  if (!st.open) return;
  // terrains: journals follow the logs; new terrains join
  if (en.time - st.lastScan > 1.0) {
    st.lastScan = en.time;
    world::attach(en.scene);
  }
  double tp = nowSeconds();
  for (auto& [g, ts] : st.terrains)
    if (Terrain* t = terrainByGuid(g)) {
      followLog(ts, *t);
      if (!ts.arrived.empty()) {
        double ta = nowSeconds();
        t->rt->addBaked(ts.arrived), ts.arrived.clear();
        g_partMs[1] += (nowSeconds() - ta) * 1000;
      }
    }
  g_partMs[0] += (nowSeconds() - tp) * 1000 - g_partMs[1];
  if (en.time - st.lastSync > 1.0) {   // the journals reach the disk at least every second
    st.lastSync = en.time;
    for (auto& [g, ts] : st.terrains)
      if (ts.journalDirty) {
        ts.journalDirty = false;
        io().post([jr = ts.journal] {
          if (jr->f && jr->dirty) syncFile(jr->f), jr->dirty = false;
        });
      }
  }
  tp = nowSeconds();
  updateCells();
  g_partMs[2] = (nowSeconds() - tp) * 1000;
  // autosave (playing worlds and servers)
  tp = nowSeconds();
  if (en.playing() && world::options().autosaveSeconds > 0 && !st.cap && en.time - st.lastSave > world::options().autosaveSeconds) world::save(false);
  g_partMs[4] = (nowSeconds() - tp) * 1000;
  tp = nowSeconds();
  stepCapture(world::options().sliceMs);
  g_partMs[3] = (nowSeconds() - tp) * 1000;
}

// ---- registration ---------------------------------------------------------------------------------------------------------
void registerWorldStore() {
  Engine& en = engine();
  en.addUpdateHook([](double dt) { world::update(dt); });
  en.addShutdownHook([] {
    if (world::isOpen()) world::close(true);
    io().wait();
  });
  Terrain::storeSave = [](const Terrain& t, json& j) {
    if (!S().open || !t.entity) return false;
    j["store"] = hex(t.entity->guid);
    return true;
  };
  Terrain::storeLoad = loadTerrainStore;
  {
    ComponentType t{"Streamed", "World", "Lives in the world's cells: saved by place, made when a player comes near, saved and removed when none is (world stores).", {}, [] { return std::make_unique<Streamed>(); }};
    registerComponentType(t);
  }
  streaming::setReadyCheck([](u32 frame, dvec3 local) {   // the cell under a point (and its neighbours) is in
    State& st = S();
    if (!st.open) return true;
    Entity* f = engine().scene.get(frame);
    u64 fg = f ? f->guid : 0;
    double size = std::max(8.0, world::options().cellSize), R = world::options().cellLoadRadius;
    ivec3 c = ivec3(glm::floor(local / size));
    for (int z = -1; z <= 1; z++)
      for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {   // the cells the point would load (their centres within the load radius)
          ivec3 cc = c + ivec3(x, y, z);
          if (glm::distance((dvec3(cc) + 0.5) * size, local) >= R) continue;
          auto it = st.cells.find(strf("%s/c.%d.%d.%d", hex(fg).c_str(), cc.x, cc.y, cc.z));
          if (it != st.cells.end() && it->second.onDisk && !it->second.loaded) return false;
        }
    return true;
  });
  // grids: grids/<guid>.kvx ("KGRD", u32 CRC32, KVX1 bytes), rewritten only when the grid's revision moved
  Grid::storeSave = [](const Grid& g, json& j) {
    State& st = S();
    if (!st.open || !g.entity) return false;
    u64 guid = g.entity->guid, rev = g.grid.revision();
    std::string path = st.dir + "/grids/" + hex(guid) + ".kvx";
    auto it = st.gridRevs.find(guid);
    if (it == st.gridRevs.end() || it->second != rev || !fileExists(path)) {
      std::vector<u8> bin = g.grid.toBinary();   // (main thread: the voxels change under us otherwise)
      std::vector<u8> out(8 + bin.size());
      memcpy(out.data(), "KGRD", 4);
      w32(out.data() + 4, crc32Of(bin.data(), bin.size()));
      memcpy(out.data() + 8, bin.data(), bin.size());
      io().post([path, out = std::move(out)] { writeDurable(path, out.data(), out.size()); });
      st.gridRevs[guid] = rev;
      st.gridWrites++;
    } else
      st.gridSkips++;
    j["store"] = hex(guid);
    return true;
  };
  Grid::storeLoad = [](Grid& g, const json& j) {
    State& st = S();
    if (!st.open) return false;
    std::string path = st.dir + "/grids/" + j.value("store", std::string()) + ".kvx";
    std::vector<u8> d;
    if (!readAll(path, d) || d.size() < 8 || memcmp(d.data(), "KGRD", 4) != 0 || crc32Of(d.data() + 8, d.size() - 8) != r32(d.data() + 4)) return false;
    if (!g.grid.fromBinary(d.data() + 8, d.size() - 8)) return false;
    g.voxelSize = g.grid.voxel;
    g.style = (u8)g.grid.style;
    if (g.entity) st.gridRevs[g.entity->guid] = g.grid.revision();
    return true;
  };
  registerCommand("world.open", "world.open <name|dir> [load]: mount a world store (user()/worlds/<name>); load: play what it holds, else the scene being played becomes its content", [](auto& a) {
    if (a.size() < 2) return json{{"error", "world.open <name|dir> [load]"}};
    std::string d = a[1].find('/') != std::string::npos ? a[1] : paths::userFile("worlds/" + a[1]);
    std::string err;
    if (!world::open(d, &err)) return json{{"error", err}};
    bool load = a.size() > 2 && a[2] == "load";
    if (load && world::hasScene()) {
      if (!world::load(engine().scene)) return json{{"error", "could not load (see the log)"}};
    } else {
      world::attach(engine().scene);
      world::save(false);
    }
    return world::status();
  });
  registerCommand("world.save", "world.save [wait]: save the open world now (incremental; wait: block until it is on disk)", [](auto& a) {
    if (!world::isOpen()) return json{{"error", "no world open (world.open)"}};
    bool wait = a.size() > 1 && a[1] == "wait";
    double t0 = nowSeconds();
    world::save(wait);
    return json{{"saving", true}, {"ms", (nowSeconds() - t0) * 1000}};
  });
  registerCommand("world.status", "world.status: the open world store (files, bytes, terrains, regions, save timings)", [](auto&) { return world::status(); });
  registerCommand("world.close", "world.close [nosave]: save and close the world store", [](auto& a) {
    world::close(!(a.size() > 1 && a[1] == "nosave"));
    return json("closed");
  });
  registerCommand("world.flush", "world.flush: wait until every pending world write is on disk", [](auto&) {
    double t0 = nowSeconds();
    world::flushIo();
    return json{{"ms", (nowSeconds() - t0) * 1000}};
  });
  registerCommand("world.autosave", "world.autosave [seconds] [bake 0|1]: incremental autosave interval of world stores (0 = off)", [](auto& a) {
    world::Options& o = world::options();
    if (a.size() > 1) o.autosaveSeconds = std::stod(a[1]);
    if (a.size() > 3 && a[2] == "bake") o.bake = a[3] == "1";
    return json{{"autosaveSeconds", o.autosaveSeconds}, {"bake", o.bake}, {"bakeMinEdits", o.bakeMinEdits}, {"bakeKeepSeconds", o.bakeKeepSeconds}};
  });
  registerCommand("players.list", "players.list: the player records of this world", [](auto&) {
    json r = players::all();
    for (auto& [k, v] : r.items())
      if (v.is_object()) v.erase("id");   // (identity hashes stay here)
    return r;
  });
}

}  // namespace kosmos
