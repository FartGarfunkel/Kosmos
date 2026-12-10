// nav.cpp: navigation meshes (see nav.h). Regions of tiles in local frames of a terrain entity. Each tile is built on
// a worker from the terrain field (LOD0 chunks meshed on demand and cached, so nav never depends on what the renderer
// has loaded), static grids and static props, with Recast (rasterise, filter, watershed regions, contours, polygons,
// detail mesh), then handed to Detour on the main thread. The scheduler (an update hook) keeps tiles round agents and
// pinned areas, rebuilds the ones terrain edits or grid changes touched, and drops what nobody needs. Queries (paths,
// raycasts, random points) run on the main thread with Detour.
#include <DetourNavMeshBuilder.h>
#include <Recast.h>

#include <algorithm>
#include <queue>
#include <unordered_set>

#include "app.h"
#include "navmesh.h"
#include "physics_components.h"
#include "twod.h"

namespace kosmos::navi {

// ---- settings -------------------------------------------------------------------------------------------------------
json Config::toJson() const {
  return {{"cellSize", cellSize}, {"cellHeight", cellHeight}, {"agentRadius", agentRadius}, {"agentHeight", agentHeight},
          {"agentClimb", agentClimb}, {"agentSlope", agentSlope}, {"autoAgent", autoAgent}, {"tileCells", tileCells},
          {"buildRadius", buildRadius}, {"regionRadius", regionRadius}, {"avoidWater", avoidWater}, {"maxJobs", maxJobs}};
}
void Config::fromJson(const json& j) {
  if (!j.is_object()) return;
  Config d;
  cellSize = std::clamp(j.value("cellSize", d.cellSize), 0.05f, 2.0f);
  cellHeight = std::clamp(j.value("cellHeight", d.cellHeight), 0.02f, 1.0f);
  agentRadius = std::clamp(j.value("agentRadius", d.agentRadius), 0.05f, 5.0f);
  agentHeight = std::clamp(j.value("agentHeight", d.agentHeight), 0.1f, 20.0f);
  agentClimb = std::clamp(j.value("agentClimb", d.agentClimb), 0.0f, 5.0f);
  agentSlope = std::clamp(j.value("agentSlope", d.agentSlope), 0.0f, 89.0f);
  autoAgent = j.value("autoAgent", d.autoAgent);
  tileCells = std::clamp(j.value("tileCells", d.tileCells), 16, 512);
  buildRadius = std::clamp(j.value("buildRadius", d.buildRadius), 4.0f, 500.0f);
  regionRadius = std::clamp(j.value("regionRadius", d.regionRadius), 50.0f, 5000.0f);
  avoidWater = j.value("avoidWater", d.avoidWater);
  maxJobs = std::clamp(j.value("maxJobs", d.maxJobs), 1, 32);
}
bool Config::sameBuild(const Config& o) const {
  return sameGeometry(o) && cellHeight == o.cellHeight && agentRadius == o.agentRadius && agentHeight == o.agentHeight &&
         agentClimb == o.agentClimb && agentSlope == o.agentSlope && avoidWater == o.avoidWater && regionRadius == o.regionRadius;
}

namespace {

// ---- shared with worker jobs ----------------------------------------------------------------------------------------
struct TriMesh {   // triangles in their own frame (a terrain chunk, a grid, a prop)
  std::vector<vec3> v;
  std::vector<u32> i;
  size_t bytes() const { return v.size() * sizeof(vec3) + i.size() * 4 + 64; }
};
using MeshPtr = std::shared_ptr<const TriMesh>;

struct CKey {   // a LOD0 terrain chunk of one terrain field (epoch changes with the generator)
  u32 frame, epoch;
  ivec3 c;
  bool operator==(const CKey& o) const { return frame == o.frame && epoch == o.epoch && c == o.c; }
};
struct CKeyHash {
  size_t operator()(const CKey& k) const {
    u64 h = (u64(u32(k.c.x)) * 73856093ull) ^ (u64(u32(k.c.y)) * 19349663ull) ^ (u64(u32(k.c.z)) * 83492791ull);
    return (size_t)hashCombine(hashCombine(k.frame, k.epoch), h);
  }
};

struct Result {
  int region = 0;
  u64 key = 0, version = 0;
  unsigned char* data = nullptr;
  int size = 0, polys = 0, chunks = 0;
  size_t tris = 0;
  double ms = 0, recastMs = 0, terrainMs = 0;   // total; Recast after rasterising; meshing terrain chunks (cache misses)
  int meshed = 0;                               // chunks meshed (not from the cache)
  bool failed = false;
  int links = 0;                                // off-mesh links baked into it
};

struct Shared {
  std::mutex mu;
  struct Entry {
    MeshPtr m;
    u64 serial = 0, used = 0;
  };
  std::unordered_map<CKey, Entry, CKeyHash> cache;   // chunk meshes (LRU, shared by neighbouring tiles)
  std::unordered_map<CKey, u64, CKeyHash> changed;   // chunk -> field serial of its last edit
  size_t bytes = 0;
  u64 clock = 0;
  std::vector<Result> results;
  std::atomic<int> inFlight{0};
};

struct Obstacle {   // a static grid or prop on the terrain
  u64 sig = 0;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};   // object -> frame
  MeshPtr mesh;
  dvec3 lo{0}, hi{0};      // frame-local bounds
  bool seen = false;
  double hashedAt = 0;
  u64 contentHash = 0;
};

struct Link {   // an off-mesh connection (frame-local ends)
  dvec3 a{0}, b{0};
  float radius = 0.6f;
  bool both = true;
  u8 kind = 0;    // NavLinkKind
};

struct FrameState {   // a terrain entity regions live on
  TerrainField field;
  u32 epoch = 0;
  u64 serial = 1;
  std::unordered_map<u32, Obstacle> obstacles;
  std::vector<Link> links;   // NavLink components and ladders (this frame)
  u64 linkSig = 0;
};

struct Pin {
  u32 frame;
  dvec3 c;
  float r;
  double until;
  int size = 0;
};


struct JobIn {
  int region = 0;
  u64 key = 0, version = 0;
  int tx = 0, tz = 0;
  u32 frame = 0, epoch = 0;
  u64 serial = 0;
  TerrainField field;
  dvec3 anchor{0};
  dquat rot{1, 0, 0, 0}, irot{1, 0, 0, 0};
  Config cfg;
  std::vector<Obstacle> obstacles;
  std::vector<Link> links;   // authored and ladder links near the tile
};

struct State {
  Config cfg, eff;
  std::shared_ptr<Shared> sh = std::make_shared<Shared>();
  std::vector<std::unique_ptr<Region>> regions;
  std::unordered_map<u32, FrameState> frames;
  std::vector<Pin> pins;
  int nextRegion = 1;
  u32 nextEpoch = 1;
  NavStats stats;
  bool showMesh = false, showPaths = true, showAgents = true, simulate = true;
  u64 drawnFrame = ~0ull;
  double buildMsSum = 0, terrainMsSum = 0, recastMsSum = 0;
  int buildCount = 0, failures = 0;
  dtQueryFilter filter;
};
// Never destroyed: components (NavAgent) may be torn down after static destructors have run.
State& S() {
  static State* s = new State();
  return *s;
}

constexpr size_t CACHE_BYTES = 96u << 20;   // terrain chunk meshes kept for tile rebuilds
constexpr double TILE_KEEP = 10.0;          // seconds a tile nobody wants stays loaded
constexpr double REGION_KEEP = 20.0;

u64 tileKey(int x, int z) { return (u64(u32(x)) << 32) | u64(u32(z)); }

dquat fromTo(dvec3 a, dvec3 b) {
  a = glm::normalize(a);
  b = glm::normalize(b);
  double d = glm::dot(a, b);
  if (d > 0.999999) return dquat(1, 0, 0, 0);
  if (d < -0.999999) return glm::angleAxis(PI, dvec3(1, 0, 0));
  dvec3 c = glm::cross(a, b);
  return glm::normalize(dquat(1 + d, c.x, c.y, c.z));
}

Terrain* terrainOf(Scene& sc, u32 frame) {
  Entity* e = sc.get(frame);
  Terrain* t = e ? e->get<Terrain>() : nullptr;
  return t && t->rt ? t : nullptr;
}

// ---- building a tile (worker thread) --------------------------------------------------------------------------------
MeshPtr chunkMesh(Shared& sh, const JobIn& in, ivec3 c, Result& res) {
  CKey k{in.frame, in.epoch, c};
  {
    std::lock_guard lk(sh.mu);
    auto it = sh.cache.find(k);
    if (it != sh.cache.end()) {
      auto ch = sh.changed.find(k);
      if (ch == sh.changed.end() || it->second.serial >= ch->second) {
        it->second.used = ++sh.clock;
        return it->second.m;
      }
    }
  }
  double t0 = nowSeconds();
  res.meshed++;
  auto m = std::make_shared<TriMesh>();
  // clearly empty? The density is close to a distance (gradient up to ~2.5 where the warp makes cliffs): if each
  // octant's centre is further from the surface than its half-diagonal allows, skip the full fill (8 probes, not 1000)
  const PlanetGen& gen = *in.field.gen;
  double C = in.field.chunkSize(0), pad = gen.params().voxel * 2.0;
  double bound = 2.5 * (C * 0.25 * 1.7320508 + pad) + gen.params().detailHeight + 0.5;
  bool maybe = false;
  int sign = 0;
  for (int k = 0; k < 8 && !maybe; k++) {
    dvec3 q = (dvec3(c) + dvec3((k & 1) ? 0.75 : 0.25, (k & 2) ? 0.75 : 0.25, (k & 4) ? 0.75 : 0.25)) * C;
    float d = gen.density(q, in.field.edits.get());
    maybe = std::abs(d) < bound || (sign && (d < 0 ? -1 : 1) != sign);
    sign = d < 0 ? -1 : 1;
  }
  MeshData md;
  if (maybe && in.field.meshChunk(0, c, md)) {
    u32 n = md.solidIndexCount ? md.solidIndexCount : (u32)md.indices.size();
    m->v.reserve(md.verts.size());
    for (auto& v : md.verts) m->v.push_back(vec3(v.x, v.y, v.z));
    m->i.assign(md.indices.begin(), md.indices.begin() + n);
  }
  res.terrainMs += (nowSeconds() - t0) * 1000;
  std::lock_guard lk(sh.mu);
  auto& e = sh.cache[k];
  if (!e.m || e.serial <= in.serial) {
    if (e.m) sh.bytes -= e.m->bytes();
    e.m = m;
    e.serial = in.serial;
    sh.bytes += m->bytes();
  }
  e.used = ++sh.clock;
  return m;
}

Result buildTile(const JobIn& in, Shared& sh) {
  double t0 = nowSeconds();
  Result res;
  res.region = in.region;
  res.key = in.key;
  res.version = in.version;
  const Config& c = in.cfg;
  const PlanetGen& gen = *in.field.gen;
  const PlanetParams& pp = gen.params();
  const bool flat = gen.flat();
  const float cs = c.cellSize, ch = c.cellHeight, W = c.tileWidth();
  const int walkH = (int)std::ceil(c.agentHeight / ch), walkClimb = (int)std::floor(c.agentClimb / ch);
  const int walkR = (int)std::ceil(c.agentRadius / cs), border = walkR + 3;
  float bmin[3], bmax[3];
  bmin[0] = in.tx * W - border * cs;
  bmin[2] = in.tz * W - border * cs;
  bmax[0] = (in.tx + 1) * W + border * cs;
  bmax[2] = (in.tz + 1) * W + border * cs;
  auto toFrame = [&](dvec3 q) { return in.anchor + in.rot * q; };
  auto toNav = [&](dvec3 p) { return in.irot * (p - in.anchor); };

  // 1. the band the ground can be in over the tile: the height function (no caves, no warp) on a 3x3 grid, widened by
  //    the warp, the detail and the relief; edits and obstacles over the tile widen it further
  double ylo = 1e30, yhi = -1e30;
  for (int j = 0; j <= 2; j++)
    for (int i = 0; i <= 2; i++) {
      dvec3 p = toFrame(dvec3(glm::mix(bmin[0], bmax[0], i * 0.5f), 0, glm::mix(bmin[2], bmax[2], j * 0.5f)));
      dvec3 g;
      if (flat) g = dvec3(p.x, gen.heightAt(dvec3(p.x, 0, p.z)), p.z);
      else {
        dvec3 d = glm::normalize(p);
        g = d * (pp.radius + gen.height(d));
      }
      double y = toNav(g).y;
      ylo = std::min(ylo, y);
      yhi = std::max(yhi, y);
    }
  double M = 4.0 + pp.warp * 22.0 + pp.detailHeight + (yhi - ylo) * 0.25;
  double gy = (ylo + yhi) * 0.5;
  ylo -= M;
  yhi += M + c.agentHeight;
  auto overXZ = [&](dvec3 lo, dvec3 hi) { return hi.x >= bmin[0] && lo.x <= bmax[0] && hi.z >= bmin[2] && lo.z <= bmax[2]; };
  std::vector<std::pair<dvec3, dvec3>> editBoxes;   // frame-local bounds of edits near the tile (they may open caves)
  {
    // the tile's whole column, frame-local, for the terrain's edit index (live edits and baked chunks)
    double reachV = pp.maxHeight + pp.maxDepth + 64.0;
    dvec3 flo(1e300), fhi(-1e300);
    for (int k = 0; k < 8; k++) {
      dvec3 f = toFrame(dvec3((k & 1) ? bmax[0] : bmin[0], (k & 2) ? gy + reachV : gy - reachV, (k & 4) ? bmax[2] : bmin[2]));
      flo = glm::min(flo, f), fhi = glm::max(fhi, f);
    }
    std::vector<std::pair<dvec3, dvec3>> boxes;
    in.field.editBoxes(flo, fhi, boxes);
    for (auto& [lo, hi] : boxes) {
      double r = glm::length(hi - lo) * 0.5;
      dvec3 q = toNav((lo + hi) * 0.5);
      if (!overXZ(q - r, q + r)) continue;
      ylo = std::min(ylo, q.y - r);
      yhi = std::max(yhi, q.y + r + c.agentHeight);
      editBoxes.push_back({lo, hi});
    }
  }
  for (auto& o : in.obstacles)
    for (int k = 0; k < 8; k++) {
      dvec3 q = toNav(dvec3((k & 1) ? o.hi.x : o.lo.x, (k & 2) ? o.hi.y : o.lo.y, (k & 4) ? o.hi.z : o.lo.z));
      ylo = std::min(ylo, q.y - 1.0);
      yhi = std::max(yhi, q.y + c.agentHeight);
    }
  double maxBand = (RC_SPAN_MAX_HEIGHT - 64) * (double)ch;   // span heights have 13 bits
  if (yhi - ylo > maxBand) {
    ylo = std::max(ylo, gy - maxBand * 0.5);
    yhi = ylo + maxBand;
  }
  // every tile of a region voxelises on the same vertical grid: neighbours then agree on the spans along their shared
  // edge and their polygons meet exactly (else portals between tiles get gaps that block agents)
  ylo = std::floor(ylo / ch) * (double)ch;
  yhi = ylo + std::ceil((yhi - ylo) / ch) * (double)ch;
  bmin[1] = (float)ylo;
  bmax[1] = (float)yhi;

  rcContext ctx(false);
  rcHeightfield* hf = rcAllocHeightfield();
  int size = c.tileCells + border * 2;
  if (!hf || !rcCreateHeightfield(&ctx, *hf, size, size, bmin, bmax, cs, ch)) {
    rcFreeHeightField(hf);
    res.failed = true;
    return res;
  }

  // 2. rasterise the terrain chunks under the tile, then grids and props
  std::vector<float> verts, alt;
  std::vector<u8> areas;
  const bool water = c.avoidWater && pp.ocean;
  const float wade = std::max(0.3f, c.agentHeight * 0.35f);   // deeper than this under the sea: not walkable
  auto rasterize = [&](const TriMesh& m, dvec3 o, dquat r) {
    size_t nv = m.v.size(), nt = m.i.size() / 3;
    if (!nt) return;
    verts.resize(nv * 3);
    if (water) alt.resize(nv);
    for (size_t i = 0; i < nv; i++) {
      dvec3 p = o + r * dvec3(m.v[i]);
      dvec3 q = toNav(p);
      verts[i * 3] = (float)q.x;
      verts[i * 3 + 1] = (float)q.y;
      verts[i * 3 + 2] = (float)q.z;
      if (water) alt[i] = (float)gen.altitude(p);
    }
    areas.assign(nt, 0);
    const int* tris = reinterpret_cast<const int*>(m.i.data());
    rcMarkWalkableTriangles(&ctx, c.agentSlope, verts.data(), (int)nv, tris, (int)nt, areas.data());
    if (water)
      for (size_t t = 0; t < nt; t++)
        if (areas[t] && (alt[m.i[t * 3]] + alt[m.i[t * 3 + 1]] + alt[m.i[t * 3 + 2]]) / 3.0f < pp.seaLevel - wade) areas[t] = RC_NULL_AREA;
    rcRasterizeTriangles(&ctx, verts.data(), (int)nv, tris, areas.data(), (int)nt, *hf, walkClimb);
    res.tris += nt;
  };
  double C = in.field.chunkSize(0);
  dvec3 alo(1e30), ahi(-1e30);
  for (int k = 0; k < 8; k++) {
    dvec3 p = toFrame(dvec3((k & 1) ? bmax[0] : bmin[0], (k & 2) ? bmax[1] : bmin[1], (k & 4) ? bmax[2] : bmin[2]));
    alo = glm::min(alo, p);
    ahi = glm::max(ahi, p);
  }
  ivec3 clo = ivec3(glm::floor(alo / C)), chi = ivec3(glm::floor(ahi / C));
  double half = C * 0.8660254;
  long budget = 6000;   // chunks: a sanity cap (a tile normally reads a few dozen)
  for (int z = clo.z; z <= chi.z && budget > 0; z++)
    for (int y = clo.y; y <= chi.y && budget > 0; y++)
      for (int x = clo.x; x <= chi.x && budget > 0; x++, budget--) {
        ivec3 cc(x, y, z);
        int cls = in.field.surfaceClass(0, cc);
        if (cls == 0) continue;
        dvec3 o = dvec3(cc) * C;
        if (cls == 2) {   // under the ground: only where an edit dug
          bool dug = false;
          for (auto& [lo, hi] : editBoxes) dug |= glm::all(glm::lessThanEqual(lo, o + C)) && glm::all(glm::greaterThanEqual(hi, o));
          if (!dug) continue;
        }
        if (!flat) {   // tilted tile: skip chunks of the bounding box that miss it
          dvec3 q = toNav(o + C * 0.5);
          if (q.x + half < bmin[0] || q.x - half > bmax[0] || q.z + half < bmin[2] || q.z - half > bmax[2] || q.y + half < ylo || q.y - half > yhi)
            continue;
        }
        MeshPtr m = chunkMesh(sh, in, cc, res);
        res.chunks++;
        rasterize(*m, o, dquat(1, 0, 0, 0));
      }
  for (auto& o : in.obstacles) rasterize(*o.mesh, o.pos, o.rot);

  // 3. Recast: filter, compact, erode by the agent radius, watershed regions, contours, polygons, detail
  double tr = nowSeconds();
  rcFilterLowHangingWalkableObstacles(&ctx, walkClimb, *hf);
  rcFilterLedgeSpans(&ctx, walkH, walkClimb, *hf);
  rcFilterWalkableLowHeightSpans(&ctx, walkH, *hf);
  rcCompactHeightfield* chf = rcAllocCompactHeightfield();
  bool ok = chf && rcBuildCompactHeightfield(&ctx, walkH, walkClimb, *hf, *chf);
  rcFreeHeightField(hf);
  ok = ok && rcErodeWalkableArea(&ctx, walkR, *chf);
  ok = ok && rcBuildDistanceField(&ctx, *chf);
  ok = ok && rcBuildRegions(&ctx, *chf, border, 8 * 8, 20 * 20);
  rcContourSet* cset = rcAllocContourSet();
  ok = ok && cset && rcBuildContours(&ctx, *chf, 1.3f, (int)(12.0f / cs), *cset);
  rcPolyMesh* pm = nullptr;
  rcPolyMeshDetail* dm = nullptr;
  if (ok && cset->nconts > 0) {
    pm = rcAllocPolyMesh();
    dm = rcAllocPolyMeshDetail();
    ok = pm && dm && rcBuildPolyMesh(&ctx, *cset, DT_VERTS_PER_POLYGON, *pm) && rcBuildPolyMeshDetail(&ctx, *pm, *chf, cs * 6.0f, ch, *dm);
    if (ok && pm->npolys > 0 && pm->nverts < 0xffff) {
      for (int i = 0; i < pm->npolys; i++) {
        pm->flags[i] = pm->areas[i] != RC_NULL_AREA ? 1 : 0;
        pm->areas[i] = 0;
      }
      // off-mesh links whose start is in this tile: the authored ones and ladders, and drops/jumps found at ledges
      std::vector<float> omV;
      std::vector<float> omR;
      std::vector<u8> omDir, omArea;
      std::vector<u16> omFlags;
      std::vector<unsigned int> omId;
      auto inTile = [&](const dvec3& q) { return q.x >= in.tx * W && q.x < (in.tx + 1) * W && q.z >= in.tz * W && q.z < (in.tz + 1) * W; };
      auto addLink = [&](dvec3 a, dvec3 b, float rad, bool both, u8 kind) {
        if (omR.size() >= 256) return;
        omV.insert(omV.end(), {(float)a.x, (float)a.y, (float)a.z, (float)b.x, (float)b.y, (float)b.z});
        omR.push_back(rad);
        omDir.push_back(both ? DT_OFFMESH_CON_BIDIR : 0);
        omArea.push_back(0);
        omFlags.push_back(1);
        omId.push_back(kind);
      };
      for (auto& l : in.links) {
        dvec3 a = toNav(l.a), b = toNav(l.b);
        if (inTile(a)) addLink(a, b, l.radius, l.both, l.kind);
        else if (l.both && inTile(b)) addLink(b, a, l.radius, true, l.kind);
      }
      // ledges: a border edge of the mesh with walkable ground below it within reach: a drop (and a jump back up when
      // low enough). Found in the compact heightfield (what survived erosion is walkable)
      if (c.dropMax > 0) {
        const int nvp = pm->nvp;
        std::vector<dvec3> made;
        for (int pi = 0; pi < pm->npolys; pi++) {
          const unsigned short* pv = &pm->polys[pi * nvp * 2];
          for (int j = 0; j < nvp && pv[j] != RC_MESH_NULL_IDX; j++) {
            if (pv[nvp + j] != RC_MESH_NULL_IDX) continue;   // a neighbour (or a tile portal: 0x8000 bits)
            int k = (j + 1 < nvp && pv[j + 1] != RC_MESH_NULL_IDX) ? j + 1 : 0;
            const unsigned short *va = &pm->verts[pv[j] * 3], *vb = &pm->verts[pv[k] * 3];
            const float* pb = pm->bmin;   // (the polymesh's origin: the heightfield's moved in by the border)
            dvec3 A(pb[0] + va[0] * cs, pb[1] + va[1] * ch, pb[2] + va[2] * cs), B(pb[0] + vb[0] * cs, pb[1] + vb[1] * ch, pb[2] + vb[2] * cs);
            dvec3 E = B - A;
            double len = glm::length(dvec3(E.x, 0, E.z));
            if (len < 0.8) continue;
            dvec3 side = glm::normalize(dvec3(E.z, 0, -E.x));
            int samples = std::max(1, (int)(len / 3.0));
            for (int sI = 0; sI < samples; sI++) {
              dvec3 M = A + E * ((sI + 0.5) / samples);
              if (!inTile(M)) continue;
              bool near = false;
              for (auto& q : made) near |= glm::distance(q, M) < 2.0;
              if (near) continue;
              // both sides: the polygon's own side meets ground at its level and is passed over
              for (dvec3 out : {side, -side})
              for (double reach : {c.agentRadius * 2.0 + 0.5, c.agentRadius * 2.0 + 1.0}) {
                if (!made.empty() && made.back() == M) break;
                dvec3 Q = M + out * reach;
                int cx = (int)((Q.x - chf->bmin[0]) / cs), cz = (int)((Q.z - chf->bmin[2]) / cs);
                if (cx < 0 || cz < 0 || cx >= chf->width || cz >= chf->height) break;
                const rcCompactCell& cell = chf->cells[cx + cz * chf->width];
                // the topmost walkable surface under the edge's level: within a step of it the ground just goes on
                double top = -1e9, solid = -1e9;   // (solid: anything there up to head height, walkable or not)
                for (int si = (int)cell.index, ni = (int)(cell.index + cell.count); si < ni; si++) {
                  double y = chf->bmin[1] + chf->spans[si].y * ch;
                  if (y <= M.y + c.agentHeight && y > solid) solid = y;
                  if (chf->areas[si] == RC_NULL_AREA) continue;
                  if (y <= M.y + c.agentClimb && y > top) top = y;
                }
                if (solid > M.y + c.agentClimb + 0.2) break;   // a wall or a step up: not a ledge
                if (top > -1e9 && M.y - top <= c.agentClimb + 0.2) break;
                double best = (top > -1e9 && M.y - top <= c.dropMax) ? top : -1e9;
                if (best > -1e9) {
                  dvec3 land(Q.x, best, Q.z);
                  bool jumpBack = M.y - best <= c.jumpUp;
                  addLink(M - out * 0.2, land, c.agentRadius, jumpBack, jumpBack ? (u8)NavLinkKind::Jump : (u8)NavLinkKind::Drop);
                  made.push_back(M);
                  break;
                }
              }
            }
          }
        }
      }
      dtNavMeshCreateParams p{};
      if (!omR.empty()) {
        p.offMeshConVerts = omV.data();
        p.offMeshConRad = omR.data();
        p.offMeshConDir = omDir.data();
        p.offMeshConAreas = omArea.data();
        p.offMeshConFlags = omFlags.data();
        p.offMeshConUserID = omId.data();
        p.offMeshConCount = (int)omR.size();
        res.links = (int)omR.size();
      }
      p.verts = pm->verts;
      p.vertCount = pm->nverts;
      p.polys = pm->polys;
      p.polyAreas = pm->areas;
      p.polyFlags = pm->flags;
      p.polyCount = pm->npolys;
      p.nvp = pm->nvp;
      p.detailMeshes = dm->meshes;
      p.detailVerts = dm->verts;
      p.detailVertsCount = dm->nverts;
      p.detailTris = dm->tris;
      p.detailTriCount = dm->ntris;
      p.walkableHeight = c.agentHeight;
      p.walkableRadius = c.agentRadius;
      p.walkableClimb = c.agentClimb;
      p.tileX = in.tx;
      p.tileY = in.tz;
      p.tileLayer = 0;
      rcVcopy(p.bmin, pm->bmin);
      rcVcopy(p.bmax, pm->bmax);
      p.cs = cs;
      p.ch = ch;
      p.buildBvTree = true;
      if (dtCreateNavMeshData(&p, &res.data, &res.size)) res.polys = pm->npolys;
      else res.data = nullptr;
    }
  }
  res.failed = !ok;
  rcFreeCompactHeightfield(chf);
  rcFreeContourSet(cset);
  rcFreePolyMesh(pm);
  rcFreePolyMeshDetail(dm);
  res.recastMs = (nowSeconds() - tr) * 1000;
  res.ms = (nowSeconds() - t0) * 1000;
  return res;
}

// ---- regions --------------------------------------------------------------------------------------------------------
void freeRegion(Region& r) {
  if (r.crowd) dtFreeCrowd(r.crowd);
  if (r.query) dtFreeNavMeshQuery(r.query);
  if (r.mesh) dtFreeNavMesh(r.mesh);   // frees its tiles' data
  r.crowd = nullptr;
  r.query = nullptr;
  r.mesh = nullptr;
}

void destroyRegions(u32 frame /* 0 = all */) {
  auto& v = S().regions;
  for (auto& r : v)
    if (!frame || r->frame == frame) freeRegion(*r);
  std::erase_if(v, [&](auto& r) { return !r->mesh; });
}

Region* makeRegion(u32 frame, dvec3 p, const Terrain& t, int size) {
  State& s = S();
  auto r = std::make_unique<Region>();
  r->id = s.nextRegion++;
  r->frame = frame;
  r->size = std::clamp(size, 0, NAV_SIZES - 1);
  r->sphere = t.p.shape == TerrainShape::Sphere;
  float W = s.eff.tileWidth();
  if (r->sphere) {   // a tangent frame: y along the radial direction at the anchor
    r->anchor = p;
    r->rot = fromTo(dvec3(0, 1, 0), p);
    r->radius = s.eff.regionRadius;
  } else {           // snapped to the tile grid: neighbouring regions share it
    r->anchor = dvec3(std::floor(p.x / W) * W, 0, std::floor(p.z / W) * W);
    r->radius = 6000;
  }
  r->irot = glm::inverse(r->rot);
  dtNavMeshParams np{};
  np.tileWidth = W;
  np.tileHeight = W;
  np.maxTiles = 8192;
  np.maxPolys = 1 << 16;
  r->mesh = dtAllocNavMesh();
  r->query = dtAllocNavMeshQuery();
  r->crowd = dtAllocCrowd();
  if (!r->mesh || dtStatusFailed(r->mesh->init(&np)) || !r->query || dtStatusFailed(r->query->init(r->mesh, 8192)) || !r->crowd ||
      !r->crowd->init(MAX_AGENTS_PER_REGION, std::max(1.0f, configFor(r->size).agentRadius * 2), r->mesh)) {
    KERR("nav: could not make a navmesh region");
    freeRegion(*r);
    return nullptr;
  }
  // obstacle avoidance presets 0..3 (low .. high quality), as in the Recast demo
  dtObstacleAvoidanceParams ap = *r->crowd->getObstacleAvoidanceParams(0);
  const u8 q[4][3] = {{5, 2, 1}, {5, 2, 2}, {7, 2, 3}, {7, 3, 3}};
  for (int i = 0; i < 4; i++) {
    ap.velBias = 0.5f;
    ap.adaptiveDivs = q[i][0];
    ap.adaptiveRings = q[i][1];
    ap.adaptiveDepth = q[i][2];
    r->crowd->setObstacleAvoidanceParams(i, &ap);
  }
  r->lastUsed = nowSeconds();
  KLOG("nav: region %d on %u (%s, %s agents) anchored at %.1f %.1f %.1f", r->id, frame, r->sphere ? "tangent frame" : "flat",
       r->size == 0 ? "human" : r->size == 1 ? "large" : "vehicle", r->anchor.x, r->anchor.y, r->anchor.z);
  s.regions.push_back(std::move(r));
  return s.regions.back().get();
}

Tile& tileAt(Region& r, int x, int z) {
  Tile& t = r.tiles[tileKey(x, z)];
  t.tx = x;
  t.tz = z;
  return t;
}

// mark tiles touching a frame-local box for rebuild (terrain edits, grids, props)
void dirtyBox(u32 frame, dvec3 lo, dvec3 hi) {
  State& s = S();
  float W = s.eff.tileWidth(), m = (std::ceil(configFor(NAV_SIZES - 1).agentRadius / s.eff.cellSize) + 4) * s.eff.cellSize;
  for (auto& r : s.regions) {
    if (r->frame != frame) continue;
    vec3 nlo(1e30f), nhi(-1e30f);
    for (int k = 0; k < 8; k++) {
      vec3 q = r->toNav(dvec3((k & 1) ? hi.x : lo.x, (k & 2) ? hi.y : lo.y, (k & 4) ? hi.z : lo.z));
      nlo = glm::min(nlo, q);
      nhi = glm::max(nhi, q);
    }
    int x0 = (int)std::floor((nlo.x - m) / W), x1 = (int)std::floor((nhi.x + m) / W);
    int z0 = (int)std::floor((nlo.z - m) / W), z1 = (int)std::floor((nhi.z + m) / W);
    if ((i64)(x1 - x0 + 1) * (z1 - z0 + 1) > (i64)r->tiles.size() * 4) {   // a huge box: walk the tiles instead
      for (auto& [k, t] : r->tiles)
        if (t.tx >= x0 && t.tx <= x1 && t.tz >= z0 && t.tz <= z1) t.want = std::max(t.want, (t.queued ? t.want : t.built) + 1);
      continue;
    }
    for (int z = z0; z <= z1; z++)
      for (int x = x0; x <= x1; x++) {
        auto it = r->tiles.find(tileKey(x, z));
        // (a tile being built now was started without this change: it builds again after)
        if (it != r->tiles.end()) it->second.want = std::max(it->second.want, (it->second.queued ? it->second.want : it->second.built) + 1);
      }
  }
}

// ---- watching terrains, grids and props for changes ------------------------------------------------------------------
void addPrism(TriMesh& m, int n, float r, float h, bool box, vec3 half) {   // closed prism round y (props)
  u32 b = (u32)m.v.size();
  for (int i = 0; i < n; i++) {
    float a = float(TAU * i / n);
    vec3 p = box ? vec3((i == 0 || i == 3) ? half.x : -half.x, 0, (i < 2) ? half.z : -half.z) : vec3(std::cos(a) * r, 0, std::sin(a) * r);
    float hh = box ? half.y : h;
    m.v.push_back(vec3(p.x, -hh, p.z));
    m.v.push_back(vec3(p.x, hh, p.z));
  }
  for (int i = 0; i < n; i++) {
    u32 a0 = b + i * 2, a1 = a0 + 1, b0 = b + ((i + 1) % n) * 2, b1 = b0 + 1;
    m.i.insert(m.i.end(), {a0, b0, b1, a0, b1, a1});   // sides
  }
  for (int i = 1; i + 1 < n; i++) {
    m.i.insert(m.i.end(), {b + 1, b + (u32)(i + 1) * 2 + 1, b + (u32)i * 2 + 1});   // top (up-facing)
    m.i.insert(m.i.end(), {b, b + (u32)i * 2, b + (u32)(i + 1) * 2});              // bottom
  }
}

void watchObstacles(Scene& sc, u32 frame, FrameState& fs, double now) {
  for (auto& [id, o] : fs.obstacles) o.seen = false;
  WorldXf fx = sc.world(frame);
  dquat ifr = glm::inverse(fx.rot);
  for (auto& [id, e] : sc.entities()) {
    Grid* g = e->get<Grid>();
    RigidBody* rb = e->get<RigidBody>();
    if (g && (g->physicsMode != GridPhysics::Static || g->grid.count() == 0)) g = nullptr;
    if (rb && rb->motion == Motion::Dynamic && (rb->body == NO_BODY || physics().isActive(rb->body))) rb = nullptr;   // (moving: not yet)
    if ((!g && !rb) || !e->enabled || navFrameOf(id) != frame || id == frame) continue;
    if (e->parent != frame) continue;   // (a box carried by an agent or a player is not ground: only things standing in the world)
    WorldXf ex = sc.world(e.get());
    dvec3 pos = fx.toLocal(ex.pos);
    dquat rot = glm::normalize(ifr * ex.rot);
    Obstacle& o = fs.obstacles[id];
    o.seen = true;
    u64 sig = hashCombine(u64(std::llround(pos.x * 1000)), hashCombine(u64(std::llround(pos.y * 1000)), u64(std::llround(pos.z * 1000))));
    sig = hashCombine(sig, u64(std::llround(rot.x * 1e4) * 7 + std::llround(rot.y * 1e4) * 131 + std::llround(rot.z * 1e4) * 4099 + std::llround(rot.w * 1e4) * 65537));
    if (g) {
      ivec3 mn, mx;
      g->grid.bounds(mn, mx);
      sig = hashCombine(sig, hashCombine(u64(g->grid.count()), u64(mn.x * 31 + mn.y * 961 + mn.z * 29791 + mx.x * 7 + mx.y * 49 + mx.z * 343)));
      sig = hashCombine(sig, u64(g->grid.voxel * 1e5f) + (u64)g->grid.style * 3);
      if (g->grid.count() < 60000 && now - o.hashedAt > 2.0) {   // same count and bounds can still be a different shape
        o.hashedAt = now;
        o.contentHash = hashString(g->grid.toJson().dump());
      }
      sig = hashCombine(sig, o.contentHash);
    } else {
      sig = hashCombine(sig, hashCombine((u64)rb->shape + 1, u64(rb->size.x * 1e4f) * 3 + u64(rb->size.y * 1e4f) * 5 + u64(rb->size.z * 1e4f) * 7));
    }
    if (o.sig == sig && o.mesh) continue;
    if (o.mesh) dirtyBox(frame, o.lo, o.hi);   // where it was
    auto m = std::make_shared<TriMesh>();
    if (g) {
      MeshData md;
      g->grid.mesh(md);
      for (auto& v : md.verts) m->v.push_back(vec3(v.x, v.y, v.z));
      m->i.assign(md.indices.begin(), md.indices.begin() + (md.solidIndexCount ? md.solidIndexCount : md.indices.size()));
    } else if (rb->shape == PropShape::Box) addPrism(*m, 4, 0, 0, true, rb->size);
    else if (rb->shape == PropShape::Sphere) addPrism(*m, 8, rb->size.x, rb->size.x, false, vec3(0));
    else addPrism(*m, 8, rb->size.x, rb->size.y + rb->size.x, false, vec3(0));
    o.sig = sig;
    o.pos = pos;
    o.rot = rot;
    o.mesh = m;
    o.lo = dvec3(1e30);
    o.hi = dvec3(-1e30);
    for (auto& v : m->v) {
      dvec3 p = pos + rot * dvec3(v);
      o.lo = glm::min(o.lo, p);
      o.hi = glm::max(o.hi, p);
    }
    dirtyBox(frame, o.lo, o.hi);
  }
  for (auto it = fs.obstacles.begin(); it != fs.obstacles.end();) {
    if (!it->second.seen) {
      if (it->second.mesh) dirtyBox(frame, it->second.lo, it->second.hi);
      it = fs.obstacles.erase(it);
    } else ++it;
  }
}

// links agents may take: NavLink components and ladders (foot to top) on this terrain; a change rebuilds the tiles
void watchLinks(Scene& sc, u32 frame, FrameState& fs) {
  std::vector<Link> ls;
  WorldXf fx = sc.world(frame);
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled || navFrameOf(id) != frame) continue;
    if (NavLink* l = e->get<NavLink>(); l && l->enabled) {
      WorldXf w = sc.world(e.get());
      ls.push_back({fx.toLocal(w.pos), fx.toLocal(w.toWorld(dvec3(l->end))), l->radius, l->bidirectional, (u8)l->kind});
    }
    if (Ladder* L = e->get<Ladder>()) {   // its foot (in front of it, +Z) to its top (onto what it leans on, -Z)
      WorldXf w = sc.world(e.get());
      ls.push_back({fx.toLocal(w.toWorld(dvec3(0, -L->size.y, 0.5))), fx.toLocal(w.toWorld(dvec3(0, L->size.y, -0.6))), 0.5f, true, (u8)NavLinkKind::Ladder});
    }
  }
  u64 sig = ls.size();
  for (auto& l : ls)
    for (double v : {l.a.x, l.a.y, l.a.z, l.b.x, l.b.y, l.b.z}) sig = hashCombine(sig, (u64)std::llround(v * 100));
  if (sig == fs.linkSig) return;
  for (auto* v : {&fs.links, &ls})
    for (auto& l : *v) dirtyBox(frame, glm::min(l.a, l.b) - 1.0, glm::max(l.a, l.b) + 1.0);
  fs.links = std::move(ls);
  fs.linkSig = sig;
}

void watchFrames(Scene& sc, double now) {
  State& s = S();
  std::unordered_set<u32> used;
  for (auto& r : s.regions) used.insert(r->frame);
  for (auto it = s.frames.begin(); it != s.frames.end();) it = used.count(it->first) ? std::next(it) : s.frames.erase(it);
  for (u32 f : used) {
    Terrain* t = terrainOf(sc, f);
    if (!t) {   // the terrain went away (new scene, deleted)
      destroyRegions(f);
      s.frames.erase(f);
      continue;
    }
    TerrainField nf = t->rt->field();
    auto [it, fresh] = s.frames.try_emplace(f);
    FrameState& fs = it->second;
    if (fresh || nf.gen != fs.field.gen) {   // new terrain or new generator settings: start over
      u32 old = fs.epoch;
      fs.field = nf;
      fs.epoch = s.nextEpoch++;
      fs.obstacles.clear();
      if (!fresh) {
        KLOG("nav: terrain %u changed its settings: rebuilding its navmesh", f);
        destroyRegions(f);
        std::lock_guard lk(s.sh->mu);
        std::erase_if(s.sh->changed, [&](auto& kv) { return kv.first.frame == f && kv.first.epoch == old; });
      }
      continue;
    }
    if (nf.edits != fs.field.edits) {   // edits: the parts of the two logs that differ touched the ground
      std::vector<std::pair<dvec3, dvec3>> changed;
      bool all = false;
      TerrainField::changedBoxes(fs.field, nf, changed, all);
      if (all) {   // another log was loaded (a save): start over, as for new settings
        u32 old = fs.epoch;
        fs.field = nf;
        fs.epoch = s.nextEpoch++;
        fs.obstacles.clear();
        destroyRegions(f);
        std::lock_guard lk(s.sh->mu);
        std::erase_if(s.sh->changed, [&](auto& kv) { return kv.first.frame == f && kv.first.epoch == old; });
        continue;
      }
      fs.serial++;
      double C = nf.chunkSize(0), pad = nf.gen->params().voxel * 3.0;
      {
        std::lock_guard lk(s.sh->mu);
        for (auto& [blo, bhi] : changed) {
          dvec3 lo = blo - pad, hi = bhi + pad;
          ivec3 a = ivec3(glm::floor(lo / C)), b = ivec3(glm::floor(hi / C));
          for (int z = a.z; z <= b.z; z++)
            for (int y = a.y; y <= b.y; y++)
              for (int x = a.x; x <= b.x; x++) s.sh->changed[{f, fs.epoch, ivec3(x, y, z)}] = fs.serial;
        }
      }
      for (auto& [blo, bhi] : changed) dirtyBox(f, blo - pad, bhi + pad);
      fs.field = nf;
    }
    watchObstacles(sc, f, fs, now);
    watchLinks(sc, f, fs);
  }
}

// ---- the scheduler ----------------------------------------------------------------------------------------------------
void wantCircle(Region& r, vec3 c, float rad, double now, float bias) {
  float W = S().eff.tileWidth();
  int x0 = (int)std::floor((c.x - rad) / W), x1 = (int)std::floor((c.x + rad) / W);
  int z0 = (int)std::floor((c.z - rad) / W), z1 = (int)std::floor((c.z + rad) / W);
  for (int z = z0; z <= z1; z++)
    for (int x = x0; x <= x1; x++) {
      float dx = std::max({x * W - c.x, 0.0f, c.x - (x + 1) * W}), dz = std::max({z * W - c.z, 0.0f, c.z - (z + 1) * W});
      float d = std::sqrt(dx * dx + dz * dz);
      if (d > rad) continue;
      Tile& t = tileAt(r, x, z);
      t.lastWanted = now;
      t.pri = std::min(t.pri, d + bias);
    }
}

void wantLine(Region& r, vec3 a, vec3 b, double now) {   // tiles along the way to a target (up to 400 m ahead)
  float W = S().eff.tileWidth();
  vec3 d = b - a;
  float len = std::min(glm::length(vec2(d.x, d.z)), 400.0f);
  if (len < W * 0.5f) return;
  vec3 dir = d / glm::length(vec2(d.x, d.z));
  for (float t = W * 0.5f; t <= len + W * 0.5f; t += W * 0.5f) {
    vec3 p = a + dir * std::min(t, len);
    if (glm::length(vec2(p.x, p.z)) > r.radius) break;
    wantCircle(r, p, W * 0.6f, now, 8.0f + t * 0.5f);
  }
}

void submit(State& s, Region& r, Tile& t, u64 key) {
  auto fit = s.frames.find(r.frame);
  if (fit == s.frames.end() || !fit->second.field.gen) return;   // (its terrain not watched yet: next frame)
  auto in = std::make_shared<JobIn>();
  FrameState& fs = fit->second;
  in->region = r.id;
  in->key = key;
  in->version = t.want;
  in->tx = t.tx;
  in->tz = t.tz;
  in->frame = r.frame;
  in->epoch = fs.epoch;
  in->serial = fs.serial;
  in->field = fs.field;
  in->anchor = r.anchor;
  in->rot = r.rot;
  in->irot = r.irot;
  in->cfg = configFor(r.size);
  float W = s.eff.tileWidth(), m = (std::ceil(in->cfg.agentRadius / s.eff.cellSize) + 4) * s.eff.cellSize;
  for (auto& l : fs.links) {
    vec3 a = r.toNav(l.a), b = r.toNav(l.b);
    float tw = W + 4;
    if ((a.x > t.tx * W - 4 && a.x < t.tx * W + tw && a.z > t.tz * W - 4 && a.z < t.tz * W + tw) ||
        (b.x > t.tx * W - 4 && b.x < t.tx * W + tw && b.z > t.tz * W - 4 && b.z < t.tz * W + tw))
      in->links.push_back(l);
  }
  vec2 lo(t.tx * W - m, t.tz * W - m), hi((t.tx + 1) * W + m, (t.tz + 1) * W + m);
  for (auto& [id, o] : fs.obstacles) {
    vec3 nlo(1e30f), nhi(-1e30f);
    for (int k = 0; k < 8; k++) {
      vec3 q = r.toNav(dvec3((k & 1) ? o.hi.x : o.lo.x, (k & 2) ? o.hi.y : o.lo.y, (k & 4) ? o.hi.z : o.lo.z));
      nlo = glm::min(nlo, q);
      nhi = glm::max(nhi, q);
    }
    if (nhi.x >= lo.x && nlo.x <= hi.x && nhi.z >= lo.y && nlo.z <= hi.y) in->obstacles.push_back(o);
  }
  t.queued = true;
  s.sh->inFlight++;
  auto sh = s.sh;
  int prio = 995000 - (int)std::min(t.pri * 2.0f, 50000.0f);   // among the terrain's own mid-distance chunk jobs
  jobs().submit(
      [in, sh] {
        Result res = buildTile(*in, *sh);
        std::lock_guard lk(sh->mu);
        sh->results.push_back(res);
        sh->inFlight--;
      },
      prio);
}

void integrate(State& s) {
  std::vector<Result> res;
  {
    std::lock_guard lk(s.sh->mu);
    res.swap(s.sh->results);
  }
  for (auto& r : res) {
    Region* rg = regionById(r.region);
    Tile* t = nullptr;
    if (rg) {
      auto it = rg->tiles.find(r.key);
      if (it != rg->tiles.end()) t = &it->second;
    }
    if (!t || r.version <= t->built) {
      if (t) t->queued = false;
      if (r.data) dtFree(r.data);
      continue;
    }
    t->queued = false;
    if (t->ref) {
      rg->mesh->removeTile(t->ref, nullptr, nullptr);
      t->ref = 0;
    }
    if (r.data) {
      dtTileRef ref = 0;
      if (dtStatusSucceed(rg->mesh->addTile(r.data, r.size, DT_TILE_FREE_DATA, 0, &ref))) t->ref = ref;
      else dtFree(r.data);
    }
    t->polys = t->ref ? r.polys : 0;
    t->built = r.version;
    NavStats& st = s.stats;
    st.tilesBuilt++;
    st.lastBuildMs = r.ms;
    st.lastRecastMs = r.recastMs;
    st.maxBuildMs = std::max(st.maxBuildMs, r.ms);
    s.buildMsSum += r.ms;
    s.terrainMsSum += r.terrainMs;
    s.recastMsSum += r.recastMs;
    s.buildCount++;
    st.avgBuildMs = s.buildMsSum / s.buildCount;
    st.avgTerrainMs = s.terrainMsSum / s.buildCount;
    st.avgRecastMs = s.recastMsSum / s.buildCount;
    st.lastChunks = r.chunks;
    st.lastMeshed = r.meshed;
    if (r.failed) s.failures++;
  }
}

void update(double) {
  State& s = S();
  Scene& sc = engine().scene;
  double now = nowSeconds();
  struct Timer {   // the scheduler's own cost, whichever way it returns
    double t0 = nowSeconds();
    ~Timer() { S().stats.schedMs = S().stats.schedMs * 0.9 + (nowSeconds() - t0) * 100.0; }
  } timer;
  integrate(s);
  // the build settings in effect (auto agent size); a different tile grid needs new regions
  Config e = s.cfg;
  agentsAutoSize(e);
  if (!e.sameBuild(s.eff)) {
    bool geo = !e.sameGeometry(s.eff) || e.regionRadius != s.eff.regionRadius;
    s.eff = e;
    KLOG("nav: build settings changed (agent r %.2f h %.2f climb %.2f slope %.0f): rebuilding", e.agentRadius, e.agentHeight, e.agentClimb, e.agentSlope);
    if (geo) destroyRegions(0);
    else
      for (auto& r : s.regions)
        for (auto& [k, t] : r->tiles) t.want = std::max(t.want, t.built + 1);
  }
  s.eff.buildRadius = s.cfg.buildRadius;
  s.eff.maxJobs = s.cfg.maxJobs;
  watchFrames(sc, now);

  // what is wanted: round agents and along their way, pinned areas
  for (auto& r : s.regions)
    for (auto& [k, t] : r->tiles) t.pri = 1e9f;
  std::vector<Demand> ds;
  agentDemands(sc, ds);
  std::erase_if(s.pins, [&](auto& p) { return p.until < now || !terrainOf(sc, p.frame); });
  for (auto& p : s.pins)
    if (Region* r = regionAt(p.frame, p.c, true, p.size)) ds.push_back({r->id, r->toNav(p.c), p.r});
  for (auto& d : ds) {
    Region* r = regionById(d.region);
    if (!r) continue;
    r->lastUsed = now;
    wantCircle(*r, d.pos, d.radius, now, 0);
    if (d.hasTarget) wantLine(*r, d.pos, d.target, now);
  }
  // build the nearest wanted tiles first; drop the ones nobody wanted for a while
  std::vector<std::tuple<float, Region*, u64>> cand;
  for (auto& r : s.regions)
    for (auto& [k, t] : r->tiles)
      if (t.pri < 1e9f && !t.queued && t.built < t.want) cand.push_back({t.pri, r.get(), k});
  std::sort(cand.begin(), cand.end(), [](auto& a, auto& b) { return std::get<0>(a) < std::get<0>(b); });
  int slots = s.eff.maxJobs - s.sh->inFlight.load();
  for (auto& [pri, r, k] : cand) {
    if (slots-- <= 0) break;
    submit(s, *r, r->tiles[k], k);
  }
  for (auto& r : s.regions)
    for (auto it = r->tiles.begin(); it != r->tiles.end();) {
      Tile& t = it->second;
      if (!t.queued && now - t.lastWanted > TILE_KEEP) {
        if (t.ref) r->mesh->removeTile(t.ref, nullptr, nullptr);
        it = r->tiles.erase(it);
      } else ++it;
    }
  for (auto& r : s.regions) {
    bool busy = false;
    for (auto& [k, t] : r->tiles) busy |= t.queued;
    if (!busy && r->agents == 0 && now - r->lastUsed > REGION_KEEP) {
      KLOG("nav: region %d dropped (unused)", r->id);
      freeRegion(*r);
    }
  }
  std::erase_if(s.regions, [](auto& r) { return !r->mesh; });
  // chunk cache: least recently used out
  {
    Shared& sh = *s.sh;
    std::lock_guard lk(sh.mu);
    if (sh.bytes > CACHE_BYTES) {
      std::vector<std::pair<u64, CKey>> v;
      for (auto& [k, e] : sh.cache) v.push_back({e.used, k});
      std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
      for (auto& [u, k] : v) {
        if (sh.bytes < CACHE_BYTES * 3 / 4) break;
        auto it = sh.cache.find(k);
        sh.bytes -= it->second.m->bytes();
        sh.cache.erase(it);
      }
    }
    s.stats.cacheChunks = (int)sh.cache.size();
    s.stats.cacheBytes = sh.bytes;
  }
  NavStats& st = s.stats;
  st.regions = (int)s.regions.size();
  st.tiles = st.polys = st.queued = st.wanted = 0;
  for (auto& r : s.regions)
    for (auto& [k, t] : r->tiles) {
      st.tiles += t.ref != 0;
      st.polys += t.polys;
      st.queued += t.queued;
      st.wanted += t.pri < 1e9f;
    }
  st.building = s.sh->inFlight.load();
  dispatchEvents();
}

void shutdown() {
  State& s = S();
  destroyRegions(0);
  s.frames.clear();
  std::lock_guard lk(s.sh->mu);
  for (auto& r : s.sh->results)
    if (r.data) dtFree(r.data);
  s.sh->results.clear();
  s.sh->cache.clear();
  s.sh->bytes = 0;
}

}  // namespace

// ---- internal API (navmesh.h) ------------------------------------------------------------------------------------------
Config& settingsConfig() { return S().cfg; }
const Config& config() { return S().eff; }
void applySettings() {
  settings()["nav"] = S().cfg.toJson();
  saveSettings();
}
Region* regionById(int id) {
  for (auto& r : S().regions)
    if (r->id == id) return r.get();
  return nullptr;
}
const std::vector<std::unique_ptr<Region>>& allRegions() { return S().regions; }

Region* regionAt(u32 frame, dvec3 p, bool create, int size) {
  Region* best = nullptr;
  double bd = 1e300;
  for (auto& r : S().regions)
    if (r->frame == frame && r->size == size) {
      double d = glm::length(p - r->anchor) / r->radius;
      if (d < bd) bd = d, best = r.get();
    }
  if (best && bd < 0.7) return best;
  if (!create) return best && bd < 1.0 ? best : nullptr;
  Terrain* t = terrainOf(engine().scene, frame);
  if (!t) return nullptr;
  if (best && bd < 1.0 && !best->sphere) return best;
  return makeRegion(frame, p, *t, size);
}

Region* newRegion(u32 frame, dvec3 anchor, int size) {
  Terrain* t = terrainOf(engine().scene, frame);
  return t ? makeRegion(frame, anchor, *t, size) : nullptr;
}

// the build settings per agent size: Human is what the settings (and auto sizing) say; the big ones are fixed classes
Config configFor(int size) {
  Config c = S().eff;
  if (size == 1) c.agentRadius = 1.1f, c.agentHeight = 2.8f, c.agentClimb = 0.5f, c.agentSlope = 40, c.jumpUp = 0, c.dropMax = 1.2f;
  else if (size >= 2) c.agentRadius = 1.7f, c.agentHeight = 2.2f, c.agentClimb = 0.3f, c.agentSlope = 25, c.jumpUp = 0, c.dropMax = 0;
  return c;
}

const dtQueryFilter& filter() { return S().filter; }

bool nearestPoly(Region& r, vec3 p, vec3 ext, dtPolyRef& ref, vec3& out) {
  ref = 0;
  if (dtStatusFailed(r.query->findNearestPoly(glm::value_ptr(p), glm::value_ptr(ext), &S().filter, &ref, glm::value_ptr(out)))) return false;
  return ref != 0;
}

bool tileBuilt(const Region& r, vec3 p) {
  float W = S().eff.tileWidth();
  auto it = r.tiles.find(tileKey((int)std::floor(p.x / W), (int)std::floor(p.z / W)));
  return it != r.tiles.end() && it->second.built > 0;
}

void rebuildAll() {
  KLOG("nav: rebuilding every navmesh");
  destroyRegions(0);
}

void pinArea(u32 frame, dvec3 c, float radius, double seconds, int size) {
  double until = nowSeconds() + seconds;
  for (auto& p : S().pins)
    if (p.frame == frame && p.size == size && glm::distance(p.c, c) < 1.0) {
      p.r = std::max(p.r, radius);
      p.until = std::max(p.until, until);
      return;
    }
  S().pins.push_back({frame, c, radius, until, size});
}

void drawMesh(Scene& sc) {
  State& s = S();
  if (!s.showMesh || s.drawnFrame == engine().frame) return;
  s.drawnFrame = engine().frame;
  Engine& en = engine();
  dvec3 camW = en.playing() && !en.players.empty() ? en.players[0].cam.pos : en.editorCam.pos;
  for (auto& r : s.regions) {
    Entity* fe = sc.get(r->frame);
    if (!fe) continue;
    WorldXf fx = sc.world(fe);
    vec3 cam = r->toNav(fx.toLocal(camW));
    dvec3 lift = r->up() * 0.12;
    const dtNavMesh* m = r->mesh;
    for (int i = 0; i < m->getMaxTiles(); i++) {
      const dtMeshTile* t = m->getTile(i);
      if (!t || !t->header) continue;
      float dx = std::max({t->header->bmin[0] - cam.x, 0.0f, cam.x - t->header->bmax[0]});
      float dz = std::max({t->header->bmin[2] - cam.z, 0.0f, cam.z - t->header->bmax[2]});
      if (dx * dx + dz * dz > 200.0f * 200.0f) continue;
      for (int p = 0; p < t->header->polyCount; p++) {
        const dtPoly& poly = t->polys[p];
        if (poly.getType() != DT_POLYTYPE_GROUND) continue;
        for (int j = 0; j < poly.vertCount; j++) {
          u16 nei = poly.neis[j];
          bool edge = nei == 0, portal = (nei & DT_EXT_LINK) != 0;
          if (!edge && !portal && (int)(nei - 1) < p) continue;   // an inner edge, drawn once
          const float* a = &t->verts[poly.verts[j] * 3];
          const float* b = &t->verts[poly.verts[(j + 1) % poly.vertCount] * 3];
          vec4 col = edge ? vec4(0.02f, 0.5f, 0.6f, 1) : portal ? vec4(0.05f, 0.12f, 0.6f, 1) : vec4(0.02f, 0.2f, 0.26f, 1);
          renderer().line(fx.toWorld(r->toFrame(a) + lift), fx.toWorld(r->toFrame(b) + lift), col);
        }
      }
    }
  }
}

NavStats& stats() { return S().stats; }
bool& showMesh() { return S().showMesh; }
bool& showPaths() { return S().showPaths; }
bool& showAgents() { return S().showAgents; }
bool& simulateInEditor() { return S().simulate; }
float frand() {
  thread_local Rng rng(hash64((u64)std::hash<std::thread::id>()(std::this_thread::get_id()) ^ (u64)(nowSeconds() * 1e6)));
  return (float)rng.uniform();
}

void init() {
  State& s = S();
  s.cfg.fromJson(settings().value("nav", json::object()));
  s.eff = s.cfg;
  s.filter.setIncludeFlags(1);
  s.filter.setExcludeFlags(0);
  engine().addUpdateHook(update);
  engine().addShutdownHook(shutdown);
}

}  // namespace kosmos::navi

// ---- public queries (nav.h) -------------------------------------------------------------------------------------------
namespace kosmos {
using namespace navi;

u32 navFrameOf(u32 entity) {
  Scene& sc = engine().scene;
  for (Entity* e = sc.get(entity); e; e = sc.get(e->parent))
    if (e->get<Terrain>()) return e->id;
  return 0;
}

int navSizeIndex(NavSize s, float radius) {
  if (s == NavSize::Human) return 0;
  if (s == NavSize::Large) return 1;
  if (s == NavSize::Vehicle) return 2;
  return radius <= 0.6f ? 0 : radius <= 1.4f ? 1 : 2;
}

static Region* queryRegion(u32 frame, dvec3 p, int size = 0) {
  Region* r = regionAt(frame, p, true, size);
  if (r) r->lastUsed = nowSeconds();
  return r;
}
static bool placeOn(Region& r, u32 frame, dvec3 p, vec3 ext, dtPolyRef& ref, vec3& out) {
  if (nearestPoly(r, r.toNav(p), ext, ref, out)) return true;
  pinArea(frame, p, config().tileWidth(), 15, r.size);   // build it for next time
  return false;
}

bool navFindPath(u32 frame, dvec3 from, dvec3 to, std::vector<dvec3>& out, bool* partial, NavSize size) {
  out.clear();
  Region* r = queryRegion(frame, from, navSizeIndex(size));
  if (!r) return false;
  dtPolyRef ra, rb;
  vec3 pa, pb, ext(2, 4, 2);
  bool okA = placeOn(*r, frame, from, ext, ra, pa), okB = placeOn(*r, frame, to, ext, rb, pb);
  if (!okA || !okB) return false;
  static dtPolyRef polys[1024];
  int np = 0;
  dtStatus st = r->query->findPath(ra, rb, glm::value_ptr(pa), glm::value_ptr(pb), &filter(), polys, &np, 1024);
  if (dtStatusFailed(st) || np == 0) return false;
  vec3 end = pb;
  bool part = (st & DT_PARTIAL_RESULT) || polys[np - 1] != rb;
  if (polys[np - 1] != rb) r->query->closestPointOnPoly(polys[np - 1], glm::value_ptr(pb), glm::value_ptr(end), nullptr);
  static float pts[512 * 3];
  int ns = 0;
  r->query->findStraightPath(glm::value_ptr(pa), glm::value_ptr(end), polys, np, pts, nullptr, nullptr, &ns, 512);
  for (int i = 0; i < ns; i++) out.push_back(r->toFrame(&pts[i * 3]));
  if (partial) *partial = part;
  return !out.empty();
}

bool navRaycast(u32 frame, dvec3 from, dvec3 to, dvec3* hit) {
  Region* r = queryRegion(frame, from);
  dtPolyRef ra;
  vec3 pa;
  if (!r || !placeOn(*r, frame, from, vec3(1, 3, 1), ra, pa)) {
    if (hit) *hit = from;
    return true;   // no ground known there: treat as blocked
  }
  vec3 b = r->toNav(to);
  float t = 0, n[3];
  dtPolyRef path[256];
  int np = 0;
  r->query->raycast(ra, glm::value_ptr(pa), glm::value_ptr(b), &filter(), &t, n, path, &np, 256);
  bool blocked = t <= 1.0f;
  if (hit) *hit = blocked ? r->toFrame(pa + (b - pa) * t) : to;
  return blocked;
}

bool navClosestPoint(u32 frame, dvec3 p, dvec3& out, float searchRadius) {
  Region* r = queryRegion(frame, p);
  dtPolyRef ref;
  vec3 q;
  if (!r || !placeOn(*r, frame, p, vec3(searchRadius, std::max(searchRadius, 4.0f), searchRadius), ref, q)) return false;
  out = r->toFrame(q);
  return true;
}

bool navRandomPoint(u32 frame, dvec3 center, float radius, dvec3& out) {
  Region* r = queryRegion(frame, center);
  dtPolyRef ref, rr = 0;
  vec3 q, pt;
  if (!r || !placeOn(*r, frame, center, vec3(2, 4, 2), ref, q)) return false;
  // Detour picks a polygon touching the circle, then a point anywhere in it: keep the ones inside the circle; failing
  // that, slide from the centre toward the last one, as far as the radius allows (still reachable, inside the circle)
  for (int tries = 0; tries < 12; tries++) {
    if (dtStatusFailed(r->query->findRandomPointAroundCircle(ref, glm::value_ptr(q), radius, &filter(), frand, &rr, glm::value_ptr(pt))) || !rr) continue;
    float d = glm::distance(vec2(pt.x, pt.z), vec2(q.x, q.z));
    if (d <= radius) {
      out = r->toFrame(pt);
      return true;
    }
    if (tries == 11) return navMoveAlong(frame, center, r->toFrame(q + (pt - q) * (radius / d)), out);
  }
  return false;
}

bool navMoveAlong(u32 frame, dvec3 from, dvec3 to, dvec3& out) {
  Region* r = queryRegion(frame, from);
  dtPolyRef ref;
  vec3 q, res;
  if (!r || !placeOn(*r, frame, from, vec3(2, 4, 2), ref, q)) return false;
  vec3 b = r->toNav(to);
  dtPolyRef visited[64];
  int nv = 0;
  if (dtStatusFailed(r->query->moveAlongSurface(ref, glm::value_ptr(q), glm::value_ptr(b), &filter(), glm::value_ptr(res), visited, &nv, 64)) || !nv)
    return false;
  float h = res.y;
  if (dtStatusSucceed(r->query->getPolyHeight(visited[nv - 1], glm::value_ptr(res), &h))) res.y = h;
  out = r->toFrame(res);
  return true;
}

void navRequestArea(u32 frame, dvec3 center, float radius, double keepSeconds, NavSize size) {
  pinArea(frame, center, radius, keepSeconds, navSizeIndex(size));
}

bool navAreaReady(u32 frame, dvec3 center, float radius) {
  Region* r = regionAt(frame, center, false);
  if (!r) return false;
  vec3 c = r->toNav(center);
  float W = config().tileWidth();
  for (int z = (int)std::floor((c.z - radius) / W); z <= (int)std::floor((c.z + radius) / W); z++)
    for (int x = (int)std::floor((c.x - radius) / W); x <= (int)std::floor((c.x + radius) / W); x++) {
      auto it = r->tiles.find(tileKey(x, z));
      if (it == r->tiles.end() || it->second.built == 0 || it->second.built < it->second.want) return false;
    }
  return true;
}

NavStats navStats() { return S().stats; }

// ---- grids and tilemaps: A* ---------------------------------------------------------------------------------------------
bool navGridPath(ivec2 from, ivec2 to, const std::function<bool(ivec2)>& walkable, std::vector<ivec2>& out, bool diagonal, int maxNodes) {
  out.clear();
  auto key = [](ivec2 c) { return ((u64)(u32)c.x << 32) | (u32)c.y; };
  auto h = [&](ivec2 c) {   // octile distance (manhattan without diagonals)
    int dx = std::abs(c.x - to.x), dy = std::abs(c.y - to.y);
    return diagonal ? (double)std::max(dx, dy) + 0.41421356 * std::min(dx, dy) : (double)(dx + dy);
  };
  struct Node { double g; ivec2 parent; bool closed; };
  std::unordered_map<u64, Node> nodes;
  using QE = std::pair<double, ivec2>;
  auto cmp = [](const QE& a, const QE& b) { return a.first > b.first; };
  std::priority_queue<QE, std::vector<QE>, decltype(cmp)> open(cmp);
  nodes[key(from)] = {0, from, false};
  open.push({h(from), from});
  ivec2 best = from;
  double bestH = h(from);
  bool found = false;
  int expanded = 0;
  static const ivec2 dirs[8] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
  while (!open.empty() && expanded < maxNodes) {
    ivec2 c = open.top().second;
    open.pop();
    Node& n = nodes[key(c)];
    if (n.closed) continue;
    n.closed = true;
    expanded++;
    if (h(c) < bestH) bestH = h(c), best = c;
    if (c == to) {
      found = true;
      break;
    }
    for (int d = 0; d < (diagonal ? 8 : 4); d++) {
      ivec2 nc = c + dirs[d];
      if (!walkable(nc)) continue;
      if (d >= 4 && (!walkable(ivec2(c.x + dirs[d].x, c.y)) || !walkable(ivec2(c.x, c.y + dirs[d].y)))) continue;   // no corner cutting
      double g = n.g + (d >= 4 ? 1.41421356 : 1.0);
      auto it = nodes.find(key(nc));
      if (it != nodes.end() && (it->second.closed || it->second.g <= g)) continue;
      nodes[key(nc)] = {g, c, false};
      open.push({g + h(nc), nc});
    }
  }
  ivec2 c = found ? to : best;
  for (int guard = 0; guard < 1000000; guard++) {
    out.push_back(c);
    if (c == from) break;
    c = nodes[key(c)].parent;
  }
  std::reverse(out.begin(), out.end());
  return found;
}

bool navTilemapPath(u32 tilemap, ivec2 from, ivec2 to, std::vector<ivec2>& out, bool diagonal) {
  Entity* e = engine().scene.get(tilemap);
  Tilemap* tm = e ? e->get<Tilemap>() : nullptr;
  if (!tm) return false;
  ivec2 mn(0), mx(0);
  tm->bounds(mn, mx);
  mn = glm::min(glm::min(mn, from), to) - 8, mx = glm::max(glm::max(mx, from), to) + 8;   // (a margin round what's drawn)
  return navGridPath(from, to, [&](ivec2 c) {
    if (c.x < mn.x || c.y < mn.y || c.x > mx.x || c.y > mx.y) return false;
    u16 id = tm->get(c.x, c.y);
    if (!id) return true;
    const TileDef* d = tm->ts ? tm->ts->tile(id) : nullptr;
    return d ? !d->solid : false;
  }, out, diagonal);
}

void NavLink::draw(const Scene&, const WorldXf& xf, FrameScene&) const {
  if (!navi::showMesh()) return;
  dvec3 a = xf.pos, b = xf.toWorld(dvec3(end));
  vec4 col = kind == NavLinkKind::Ladder ? vec4(0.3f, 0.9f, 1, 1) : kind == NavLinkKind::Drop ? vec4(1, 0.6f, 0.2f, 1) : vec4(0.4f, 1, 0.4f, 1);
  dvec3 mid = (a + b) * 0.5 + glm::normalize(xf.rot * dvec3(0, 1, 0)) * (glm::distance(a, b) * 0.25);
  renderer().line(a, mid, col);
  renderer().line(mid, b, col);
}

}  // namespace kosmos
