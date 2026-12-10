// voxel_runtime.cpp: the Grid component at runtime (see voxel_grid.h).
// Per frame: the grid's dirty 32^3 mesh chunks are copied out (a padded dense block, main thread, ~40 us each) and
// meshed on the job system (cubes, surface nets or dual contouring), each job also building that chunk's physics part
// (greedy boxes, or the drawn triangles for static smooth/sharp grids). Results are uploaded within a time budget. The
// grid's one Jolt body is a compound of the parts, rebuilt on a job whenever a part changed and swapped in with
// setShape (a static building, or a dynamic ship/debris piece keeps its velocity). Tiny edits (one or two chunks) are
// meshed inline so a placed block shows the same frame.
#include <algorithm>

#include "net.h"
#include "voxel_grid.h"

namespace kosmos {

static bool autoRayMarch(const Grid& g) { return g.grid.voxel <= 0.051f && g.grid.count() >= 2000000; }

GridRuntime::~GridRuntime() {
  shared->alive = false;
  if (gpu) voxelGpuDestroy(gpu);
}

// ---- base64 (binary grids inside JSON scenes) -----------------------------------------------------------------------
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static std::string b64encode(const std::vector<u8>& d) {
  std::string s;
  s.reserve((d.size() + 2) / 3 * 4);
  for (size_t i = 0; i < d.size(); i += 3) {
    u32 v = u32(d[i]) << 16 | (i + 1 < d.size() ? u32(d[i + 1]) << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    s += B64[(v >> 18) & 63];
    s += B64[(v >> 12) & 63];
    s += i + 1 < d.size() ? B64[(v >> 6) & 63] : '=';
    s += i + 2 < d.size() ? B64[v & 63] : '=';
  }
  return s;
}
static std::vector<u8> b64decode(const std::string& s) {
  static int8_t T[256];
  static bool init = false;
  if (!init) {
    memset(T, -1, sizeof T);
    for (int i = 0; i < 64; i++) T[(u8)B64[i]] = (int8_t)i;
    init = true;
  }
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

// ---- jobs -----------------------------------------------------------------------------------------------------------
struct ChunkJob {
  u64 key;
  ivec3 mc;
  u32 version;
  bool mesh;
  int shape;   // 0 none, 1 boxes, 2 triangles
  float voxel;
  GridStyle style;
  std::vector<u8> block;   // (MC+4)^3, 2 voxels of border
};

static void runChunkJob(ChunkJob& j, GridRuntime::Result& r) {
  double t0 = nowSeconds();
  r.key = j.key;
  r.version = j.version;
  constexpr int MC = VoxelGrid::MC;
  bool any = false;
  for (int z = 0; z < MC && !any; z++)
    for (int y = 0; y < MC && !any; y++) {
      const u8* row = &j.block[((z + SPAD) * SN + (y + SPAD)) * SN + SPAD];
      for (int x = 0; x < MC; x++) any |= row[x] != 0;
    }
  MeshData md;
  bool needMesh = j.mesh || j.shape == 2;
  if (any && needMesh) {
    if (j.style == GridStyle::Cubes) meshGridCubes(j.block.data(), j.voxel, vec3(j.mc * MC) * j.voxel, md);
    else {
      thread_local std::unique_ptr<VoxelSamples> s;
      if (!s) s = std::make_unique<VoxelSamples>();
      if (j.style == GridStyle::Sharp) meshGridSharp(j.block.data(), j.voxel, md);
      else {
        gridSamples(j.block.data(), j.voxel, false, *s);
        meshSurfaceNets(*s, j.voxel, false, md);
      }
      vec3 off = (vec3(j.mc * MC) + 0.5f) * j.voxel;   // samples sit at voxel centres
      for (auto& v : md.verts) v.x += off.x, v.y += off.y, v.z += off.z;
      md.bmin += off, md.bmax += off;
    }
  }
  if (any && j.shape == 1) {
    std::vector<u8> inner(MC * MC * MC);
    for (int z = 0; z < MC; z++)
      for (int y = 0; y < MC; y++) memcpy(&inner[(z * MC + y) * MC], &j.block[((z + SPAD) * SN + (y + SPAD)) * SN + SPAD], MC);
    std::vector<VoxelGrid::Box> boxes;
    voxelGreedyBoxes(inner.data(), ivec3(MC), j.mc * MC, boxes);
    r.shape = makeBoxesShape(boxes, j.voxel);
  } else if (j.shape == 2 && md.solidIndexCount) r.shape = makeMeshShape(md);
  if (j.mesh) {
    r.mesh = std::move(md);
    r.meshed = true;
  }
  r.ms = (nowSeconds() - t0) * 1000;
}

// ---- the component --------------------------------------------------------------------------------------------------
void Grid::onEdited(Scene&, const Field& f) {
  float vx = std::clamp(voxelSize, 0.025f, 2.0f);
  if (grid.voxel != vx || (int)grid.style != style) {
    grid.voxel = vx;
    grid.style = (GridStyle)std::min<int>(style, 2);
    grid.markDirty();
  }
  if ((f.name == "physicsMode" || f.name == "density" || f.name == "voxelSize") && body != NO_BODY && physics().ready()) {
    physics().remove(body);
    body = NO_BODY;
  }
}

void Grid::onRemove(Scene&) {
  if (body != NO_BODY && physics().ready()) physics().remove(body);
  body = NO_BODY;
  rt.reset();
}

static void applyResult(GridRuntime& R, GridRuntime::Result& r) {
  auto it = R.chunks.find(r.key);
  if (it == R.chunks.end()) return;
  auto& c = it->second;
  c.queued = false;
  if (r.version < c.built) return;   // an older job finished late
  c.built = r.version;
  if (r.meshed) {
    if (c.mesh || !r.mesh.empty()) voxelGpuSetChunk(R.gpu, r.key, &r.mesh);
    R.tris += int(r.mesh.solidIndexCount / 3) - int(c.tris);
    c.mesh = !r.mesh.empty();
    c.tris = r.mesh.solidIndexCount / 3;
  }
  if (R.shapeKind) {
    c.shape = r.shape;
    R.partsVersion++;
  }
  R.lastMeshMs = r.ms;
}

void Grid::update(Scene& s, double dt) {
  if (!rt) rt = std::make_shared<GridRuntime>();
  GridRuntime& R = *rt;
  float vx = std::clamp(voxelSize, 0.025f, 2.0f);
  if (grid.voxel != vx || (int)grid.style != std::min<int>(style, 2)) {
    grid.voxel = vx;
    grid.style = (GridStyle)std::min<int>(style, 2);
    grid.markDirty();
  }
  grid.trackRemovals = destructible && s.playing;
  grid.packIdle(nowSeconds());   // chunks nobody edited for 2 s go back to their packed form
  if (s.playing) R.sinceSpawn += dt;
  if (splitFrom && entity) {
    if (!R.splitApplied) {   // a piece that arrived from the server: cut its voxels out of our copy of the source
      Entity* se = s.get((u32)splitFrom);
      if (Grid* sg = se ? se->get<Grid>() : nullptr) {
        auto keep = sg->grid.journal;   // somebody else's edit: not sent back
        auto keepOps = sg->grid.opJournal;
        sg->grid.journal.reset();
        sg->grid.opJournal.reset();
        bool track = sg->grid.trackRemovals;
        sg->grid.trackRemovals = false;
        ivec3 off = ivec3(glm::round(splitOffset));
        int before = sg->grid.count();
        std::vector<u8> tmp(4096);
        for (ivec3 c : grid.chunkCoords()) {
          u8 uni;
          const u8* v = grid.chunkData(c, uni, tmp.data());
          for (int i = 0; i < 4096; i++)
            if (v ? v[i] : uni) sg->grid.set(c * VoxelGrid::GC + ivec3(i & 15, (i >> 4) & 15, i >> 8) + off, 0);
        }
        KLOG("voxel: piece '%s' (%d voxels) cut out of '%s': %d -> %d", entity->name.c_str(), grid.count(), se->name.c_str(), before, sg->grid.count());
        sg->grid.trackRemovals = track;
        sg->grid.journal = keep;
        sg->grid.opJournal = keepOps;
      }
      R.splitApplied = true;
    } else if (R.sinceSpawn > 3.0 && !(net::inSession() && net::role() == NetRole::Client))
      splitFrom = 0;   // every client has it by now (and saves should not cut it again)
  }
  if (!R.gpu && voxelGpuAvailable()) R.gpu = voxelGpuCreate();
  if (s.playing && lifetime > 0) R.age += dt;
  bool ray = voxelGpuAvailable() && (renderMode == (u8)GridRender::RayMarch || (renderMode == (u8)GridRender::Auto && autoRayMarch(*this)));
  // physics lives in the active frame (a planet, a flat world's terrain, or the root in space); bodies are placed by the
  // entity's local transform, so the grid must be a direct child of that frame (like RigidBody)
  bool physWanted = s.playing && physics().ready() && physicsMode != GridPhysics::None && grid.count() > 0 && entity &&
                    entity->parent == s.activeFrame;
  int kind = !physWanted ? 0 : (physicsMode == GridPhysics::Dynamic || grid.style == GridStyle::Cubes || ray) ? 1 : 2;

  // what changed: voxels (dirty chunks), how it is drawn, what physics needs
  std::vector<ivec3> dirty;
  bool all = grid.takeDirty(dirty);
  bool redoAll = all || R.builtVoxel != grid.voxel || R.builtStyle != (int)grid.style || R.builtRay != ray;
  bool reshape = R.builtShape != kind;
  R.builtVoxel = grid.voxel, R.builtStyle = (int)grid.style, R.builtRay = ray, R.builtShape = kind;
  R.shapeKind = kind;
  R.rayMarch = ray;
  if (redoAll || reshape) {
    std::vector<ivec3> every = grid.meshChunks();
    for (auto& [k, c] : R.chunks) every.push_back(VoxelGrid::unkey(k));
    for (ivec3 mc : every) R.chunks[VoxelGrid::key(mc)].want++;
    if (redoAll) dirty = every;
    if (ray) {   // ray marched: chunk meshes go away
      voxelGpuClearChunks(R.gpu);
      for (auto& [k, c] : R.chunks) c.mesh = false, c.tris = 0;
      R.tris = 0;
    }
    if (!kind)
      for (auto& [k, c] : R.chunks) c.shape.reset();
    R.partsVersion++;
  } else
    for (ivec3 mc : dirty) R.chunks[VoxelGrid::key(mc)].want++;
  if (!dirty.empty() || redoAll) {
    std::sort(dirty.begin(), dirty.end(), [](ivec3 a, ivec3 b) { return VoxelGrid::key(a) < VoxelGrid::key(b); });
    dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());
    if (R.gpu) voxelGpuSync(R.gpu, grid, dirty, redoAll, ray);
  } else if (R.gpu && !grid.palette.empty())
    voxelGpuSync(R.gpu, grid, {}, false, ray);   // palette edits

  // submit: chunks whose voxels changed since they were built. Small batches run inline (a placed block shows now).
  bool needMesh = !ray && voxelGpuAvailable();
  std::vector<u64> todo;
  for (auto& [k, c] : R.chunks)
    if (c.want > c.built && !c.queued) todo.push_back(k);
  if (!todo.empty()) {
    std::sort(todo.begin(), todo.end());
    bool inline_ = todo.size() <= 2;
    double t0 = nowSeconds();
    for (u64 k : todo) {
      if (!inline_ && nowSeconds() - t0 > 0.004) break;   // copying blocks out: 4 ms per frame at most
      auto& c = R.chunks[k];
      if (!needMesh && !kind) {   // nothing to build (ray marched, no physics)
        c.built = c.want;
        continue;
      }
      ChunkJob j{k, VoxelGrid::unkey(k), c.want, needMesh, kind, grid.voxel, grid.style, std::vector<u8>(SN * SN * SN)};
      grid.extract(j.mc * VoxelGrid::MC - SPAD, ivec3(SN), j.block.data());
      c.queued = true;
      if (inline_) {
        GridRuntime::Result r;
        runChunkJob(j, r);
        applyResult(R, r);
        continue;
      }
      auto sh = R.shared;
      sh->inFlight++;
      R.pending++;
      jobs().submit(
          [sh, j = std::move(j)]() mutable {
            if (!sh->alive) {
              sh->inFlight--;
              return;
            }
            GridRuntime::Result r;
            runChunkJob(j, r);
            std::lock_guard lk(sh->mu);
            sh->results.push_back(std::move(r));
            sh->inFlight--;
          },
          100);
    }
  }
  // results, within 6 ms
  {
    std::vector<GridRuntime::Result> res;
    {
      std::lock_guard lk(R.shared->mu);
      res.swap(R.shared->results);
    }
    double t0 = nowSeconds();
    size_t i = 0;
    for (; i < res.size(); i++) {
      if (nowSeconds() - t0 > 0.006) break;
      applyResult(R, res[i]);
      R.pending--;
    }
    if (i < res.size()) {   // the rest next frame
      std::lock_guard lk(R.shared->mu);
      for (; i < res.size(); i++) R.shared->results.push_back(std::move(res[i]));
    }
  }
  // batch timing: from the first chunk that needed work until every chunk is built again (what an edit costs to see)
  {
    int busy = 0;
    for (auto& [k, c] : R.chunks) busy += c.want > c.built;
    if (busy && R.lastBatchStart == 0) R.lastBatchStart = nowSeconds(), R.lastBatch = busy;
    if (busy) R.lastBatch = std::max(R.lastBatch, busy);
    if (!busy && R.lastBatchStart > 0) R.lastBatchMs = (nowSeconds() - R.lastBatchStart) * 1000, R.lastBatchStart = 0;
  }
  // chunks left with nothing
  for (auto it = R.chunks.begin(); it != R.chunks.end();) {
    auto& c = it->second;
    if (!c.queued && c.built >= c.want && !c.mesh && !c.shape) it = R.chunks.erase(it);
    else ++it;
  }

  // physics: one body, a compound of the chunk parts (built on a job when every part is ready)
  if (!physWanted) {
    if (body != NO_BODY && physics().ready() && s.playing) physics().remove(body), body = NO_BODY;
    R.compoundApplied = R.compoundWanted = 0;
    R.compoundQueued = false;
    return;
  }
  bool partsReady = true;
  for (auto& [k, c] : R.chunks)
    if (c.want > c.built) partsReady = false;
  if (partsReady && R.compoundWanted != R.partsVersion && !R.compoundQueued) {
    std::vector<std::pair<u64, ShapePtr>> parts;
    for (auto& [k, c] : R.chunks)
      if (c.shape) parts.push_back({k, c.shape});
    std::sort(parts.begin(), parts.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::vector<ShapePtr> ps;
    for (auto& p : parts) ps.push_back(p.second);
    R.compoundWanted = R.partsVersion;
    R.compoundQueued = true;
    auto sh = R.shared;
    u32 ver = R.partsVersion;
    auto build = [sh, ps = std::move(ps), ver] {
      double t0 = nowSeconds();
      vec3 c(0);
      ShapePtr cs = makeCompoundShape(ps, &c);
      std::lock_guard lk(sh->mu);
      sh->compound = cs;
      sh->com = c;
      sh->compoundVersion = ver;
      sh->compoundMs = (nowSeconds() - t0) * 1000;
    };
    if (ps.size() <= 4) build();
    else jobs().submit(build, 90);
  }
  ShapePtr shape;
  {
    std::lock_guard lk(R.shared->mu);
    if (R.shared->compoundVersion == R.compoundWanted && R.compoundQueued) {
      R.compoundQueued = false;
      R.compoundApplied = R.compoundWanted;
      shape = R.shared->compound;
      com = R.shared->com;
      if (body != NO_BODY && shape) physics().setShape(body, shape);
    }
  }
  if (R.waitFor) {   // a piece cut from another grid: wait until that grid's shape no longer holds these voxels
    Entity* se = s.get(R.waitFor);
    Grid* sg = se ? se->get<Grid>() : nullptr;
    bool ready = !sg || !sg->rt || sg->body == NO_BODY ||
                 (sg->rt->pending == 0 && !sg->rt->compoundQueued && sg->rt->compoundApplied == sg->rt->partsVersion);
    if (!ready && R.age < 2.0) {
      R.age += dt;
      return;
    }
    R.waitFor = 0;
    R.age = 0;
  }
  if (body == NO_BODY && !R.compoundQueued && R.compoundApplied) {
    std::lock_guard lk(R.shared->mu);
    shape = R.shared->compound;
    if (shape) {
      BodyDesc d;
      d.shape = shape;
      d.motion = physicsMode == GridPhysics::Dynamic ? Motion::Dynamic : Motion::Static;
      d.density = density;
      d.pos = entity->pos;
      d.rot = entity->rot;
      d.user = entity->id;
      if (lifetime > 0 && physicsMode == GridPhysics::Dynamic) d.layer = PhysLayer::Debris;
      body = physics().add(d);
      if (body != NO_BODY && glm::length2(R.spawnVelocity) > 0) physics().setVelocity(body, R.spawnVelocity);
      R.spawnVelocity = vec3(0);
    }
  }
}

void Grid::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  if (!rt || !rt->gpu) return;
  GridDraw d;
  d.pos = xf.pos;
  d.rot = xf.rot;
  d.entity = entity ? entity->id : 0;
  d.gpu = rt->gpu;
  d.rayMarch = rt->rayMarch && rt->gpu && grid.count() > 0;
  d.castShadows = castShadows;
  d.voxel = grid.voxel;
  fs.grids.push_back(d);
}

void Grid::save(json& j) const {
  if (saveFor() == SaveFor::Store && storeSave && storeSave(*this, j)) return;   // (its own file, written when changed)
  std::string s = b64encode(grid.toBinary());
  if (rt) rt->savedHash = hashString(s), rt->savedRev = grid.revision();
  j["vbin"] = std::move(s);
}
void Grid::load(Scene&, const json& j) {
  if (j.contains("store") && storeLoad) {
    if (!storeLoad(*this, j)) KWARN("grid: the world store has no voxels for '%s'", entity ? entity->name.c_str() : "?");
  } else if (j.contains("vbin") && j["vbin"].is_string()) {
    const std::string& s = j["vbin"].get_ref<const std::string&>();
    u64 h = hashString(s);
    if (!(rt && rt->savedHash == h && rt->savedRev == grid.revision())) {   // unchanged since saved: keep everything
      auto bin = b64decode(s);
      if (!grid.fromBinary(bin.data(), bin.size())) KWARN("grid: bad voxel data in '%s'", entity ? entity->name.c_str() : "?");
      if (rt) rt->savedHash = h, rt->savedRev = grid.revision();
    }
  } else if (j.contains("voxels")) grid.fromJson(j["voxels"]);   // scenes from before the binary format
  voxelSize = grid.voxel;
  style = (u8)grid.style;
}

}  // namespace kosmos
