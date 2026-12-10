// voxel_destruct.cpp: destruction for building grids (see voxel_grid.h).
// After an edit removes voxels, every solid voxel next to a removed one is a seed. From all seeds at once, depth-first
// searches race (round robin, the downward neighbour first, so a search of a standing structure dives to its base);
// searches that meet merge (union-find). A group that reaches an anchor stops at once; a group that runs out of voxels
// without one is an island: it is cut out into a new dynamic Grid entity that falls (or, when tiny, short-lived debris).
// On a grid without anchors (a dynamic ship) the last group still searching is the main body and stays, so a ship cut
// in two keeps its larger half and only the cut-off half is explored. The search budget bounds the work; groups still
// searching when it runs out are treated as held.
// Determinism (network): seeds are sorted, the neighbour order and round robin are fixed, islands are ordered by their
// smallest voxel. The same grid and the same edit give the same pieces with the same voxels on every machine; a client
// in a session leaves splitting to the server (the pieces arrive as spawned entities, the removals as voxel edits).
// The flood-fill idea follows godot_voxel's floating chunks (edition/floating_chunks.cpp, MIT, Zylann) and
// pyspades' falling blocks; the racing search and union-find are written for Kosmos grids.
#include <algorithm>
#include <functional>

#include "net.h"
#include "voxel_grid.h"

namespace kosmos {

namespace {
bool keyLess(ivec3 a, ivec3 b) { return a.z != b.z ? a.z < b.z : a.y != b.y ? a.y < b.y : a.x < b.x; }

// visited labels per 16^3 storage chunk (u16: search index + 1)
struct Labels {
  std::unordered_map<u64, std::unique_ptr<u16[]>> chunks;
  u64 lastKey = ~0ull;
  u16* last = nullptr;
  u16* chunk(ivec3 p, bool make) {
    u64 k = VoxelGrid::key(p >> 4);
    if (k == lastKey) return last;
    auto it = chunks.find(k);
    if (it == chunks.end()) {
      if (!make) return nullptr;
      it = chunks.emplace(k, std::unique_ptr<u16[]>(new u16[4096]())).first;
    }
    lastKey = k;
    last = it->second.get();
    return last;
  }
  u16 get(ivec3 p) {
    u16* c = chunk(p, false);
    if (!c) return 0;
    ivec3 l = p & 15;
    return c[(l.z * 16 + l.y) * 16 + l.x];
  }
  void set(ivec3 p, u16 v) {
    u16* c = chunk(p, true);
    ivec3 l = p & 15;
    c[(l.z * 16 + l.y) * 16 + l.x] = v;
  }
};

// anchors: Base = the bottom `layers` voxel layers (y in [0, layers)); Terrain = voxels touching the ground of the
// terrain the grid stands on (tested lazily, with a coarse "far from the ground" test per 4^3 block)
struct Anchors {
  GridAnchor mode = GridAnchor::None;
  int layers = 1;
  const PlanetTerrain* terrain = nullptr;
  WorldXf toTerrain;   // grid-local metres -> terrain-local
  float voxel = 0.25f;
  dvec3 down{0, -1, 0};
  std::unordered_map<u64, u8> blocks;   // 4^3 blocks: 1 far from the ground, 2 near
  std::unordered_map<u64, u8> cells;
  bool test(ivec3 p) {
    if (mode == GridAnchor::Base) return p.y >= 0 && p.y < layers;
    if (mode != GridAnchor::Terrain || !terrain) return false;
    ivec3 b = p >> 2;
    u64 bk = VoxelGrid::key(b);
    auto bi = blocks.find(bk);
    if (bi == blocks.end()) {
      dvec3 c = toTerrain.toWorld((dvec3(b * 4) + 2.0) * (double)voxel);
      float d = terrain->density(c);
      bi = blocks.emplace(bk, std::abs(d) > voxel * 4.5f ? 1 : 2).first;
    }
    if (bi->second == 1) return false;
    u64 ck = VoxelGrid::key(p);
    auto ci = cells.find(ck);
    if (ci != cells.end()) return ci->second;
    dvec3 q = toTerrain.toWorld((dvec3(p) + 0.5) * (double)voxel) + down * (double)voxel;
    bool a = terrain->density(q) < voxel * 0.5f;
    cells.emplace(ck, a);
    return a;
  }
};

struct Island {
  std::vector<ivec3> voxels;
  ivec3 first{0};   // smallest voxel (the island's name)
};
}  // namespace

std::vector<ivec3> splitSeeds(const VoxelGrid& g, const std::vector<ivec3>& removed) {
  static const ivec3 N6[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  VoxelAccess acc(g);
  std::vector<ivec3> seeds;
  for (ivec3 p : removed) {
    if (acc.get(p)) continue;   // filled again since
    for (auto& d : N6)
      if (acc.get(p + d)) seeds.push_back(p + d);
  }
  std::sort(seeds.begin(), seeds.end(), keyLess);
  seeds.erase(std::unique(seeds.begin(), seeds.end()), seeds.end());
  return seeds;
}

SplitResult voxelSplit(Scene& s, Entity& e, Grid& g, std::vector<ivec3> seeds) {
  SplitResult res;
  double t0 = nowSeconds();
  if (seeds.empty() || g.grid.count() == 0) return res;
  std::sort(seeds.begin(), seeds.end(), keyLess);
  seeds.erase(std::unique(seeds.begin(), seeds.end()), seeds.end());
  if (seeds.size() > 60000) seeds.resize(60000);   // u16 labels; a carve that big is rare (the rest join by flood)

  Anchors anc;
  anc.mode = g.physicsMode == GridPhysics::Dynamic ? GridAnchor::None : (GridAnchor)g.anchor;
  anc.layers = std::max(1, g.anchorLayers);
  anc.voxel = g.grid.voxel;
  if (anc.mode == GridAnchor::Terrain) {
    for (Entity* p = s.get(e.parent); p; p = s.get(p->parent))
      if (Terrain* t = p->get<Terrain>()) {
        anc.terrain = t->rt.get();
        // grid-local -> terrain-local: both are in the scene; compose world transforms
        WorldXf tw = s.world(p), gw = s.world(&e);
        anc.toTerrain.rot = glm::inverse(tw.rot) * gw.rot;
        anc.toTerrain.pos = tw.toLocal(gw.pos);
        dvec3 mid = anc.toTerrain.toWorld(dvec3(0));
        anc.down = -anc.terrain->upAt(mid);
        break;
      }
    if (!anc.terrain) anc.mode = GridAnchor::Base;
  }

  // the racing searches (solid: which voxels count; the structural pass leaves thin necks out)
  auto search = [&](const std::vector<ivec3>& seedsIn, const std::function<bool(ivec3)>& solid, std::vector<Island>& islands, bool& noneHeld) {
  const std::vector<ivec3>& seeds = seedsIn;
  const int n = (int)seeds.size();
  std::vector<int> parent(n), groupSize(n, 0);
  std::vector<u8> anchored(n, 0);
  std::vector<std::vector<ivec3>> stacks(n), visited(n);
  for (int i = 0; i < n; i++) parent[i] = i;
  auto find = [&](int i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
  };
  Labels labels;
  for (int i = 0; i < n; i++) {
    u16 l = labels.get(seeds[i]);
    if (l) {   // a seed another seed already reached
      int a = find(i), b = find(l - 1);
      if (a != b) parent[a] = b, anchored[b] |= anchored[a];
      continue;
    }
    labels.set(seeds[i], (u16)(i + 1));
    stacks[i].push_back(seeds[i]);
    visited[i].push_back(seeds[i]);
  }
  // neighbour push order: the last pushed is searched first -> down (-y) first, up last
  static const ivec3 ORDER[6] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}};
  const int budget = 8000000;
  int total = 0;
  bool out = false;
  std::vector<int> active;
  for (int i = 0; i < n; i++)
    if (!stacks[i].empty()) active.push_back(i);
  for (;;) {
    // groups still searching
    int groupsLive = 0, lastLive = -1;
    std::vector<int> nextActive;
    for (int i : active) {
      int r = find(i);
      if (anchored[r]) {
        stacks[i].clear();
        continue;
      }
      if (stacks[i].empty()) continue;
      nextActive.push_back(i);
    }
    active.swap(nextActive);
    if (active.empty()) break;
    {
      std::vector<int> roots;
      for (int i : active) roots.push_back(find(i));
      std::sort(roots.begin(), roots.end());
      roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
      groupsLive = (int)roots.size();
      lastLive = roots.front();
    }
    // without anchors, the last group still searching is the main body: everything else is decided
    if (anc.mode == GridAnchor::None && groupsLive == 1) {
      bool othersDone = true;   // (exhausted groups exist, or this is the only one)
      (void)othersDone;
      anchored[lastLive] = 1;   // "held": it stays in this grid
      break;
    }
    if (out) {   // budget spent: what still searches is held
      for (int i : active) anchored[find(i)] = 1;
      break;
    }
    for (int i : active) {
      int steps = 0;
      auto& st = stacks[i];
      while (!st.empty() && steps < 64) {
        ivec3 p = st.back();
        st.pop_back();
        steps++;
        int r = find(i);
        if (anchored[r]) {
          st.clear();
          break;
        }
        if (anc.test(p)) {
          anchored[r] = 1;
          st.clear();
          break;
        }
        for (auto& d : ORDER) {
          ivec3 q = p + d;
          if (!solid(q)) continue;
          u16 l = labels.get(q);
          if (!l) {
            labels.set(q, (u16)(i + 1));
            st.push_back(q);
            visited[i].push_back(q);
            total++;
          } else {
            int a = find(i), b = find(l - 1);
            if (a != b) {   // two searches met: one group (the smaller index is the root: deterministic)
              int lo = std::min(a, b), hi = std::max(a, b);
              parent[hi] = lo;
              anchored[lo] |= anchored[hi];
            }
          }
        }
      }
      if (total > budget) out = true;
    }
  }
  res.visited += total;

  // islands: groups that ended without an anchor
  std::vector<int> rootOf(n);
  for (int i = 0; i < n; i++) rootOf[i] = find(i);
  {
    std::unordered_map<int, int> idx;
    for (int i = 0; i < n; i++) {
      int r = rootOf[i];
      if (anchored[r] || visited[i].empty()) continue;
      auto it = idx.find(r);
      if (it == idx.end()) it = idx.emplace(r, (int)islands.size()).first, islands.emplace_back();
      auto& isl = islands[it->second];
      isl.voxels.insert(isl.voxels.end(), visited[i].begin(), visited[i].end());
    }
  }
  for (auto& isl : islands) {
    std::sort(isl.voxels.begin(), isl.voxels.end(), keyLess);
    isl.first = isl.voxels.front();
  }
  std::sort(islands.begin(), islands.end(), [](const Island& a, const Island& b) {
    if (a.voxels.size() != b.voxels.size()) return a.voxels.size() > b.voxels.size();
    return keyLess(a.first, b.first);
  });
  noneHeld = true;
  for (int i = 0; i < n; i++)
    if (anchored[rootOf[i]]) noneHeld = false;
  };
  VoxelAccess acc(g.grid);
  std::vector<Island> islands;
  bool noneHeld = true;
  search(seeds, [&](ivec3 q) { return acc.get(q) != 0; }, islands, noneHeld);
  // structural support: what hangs on by a thin neck (voxels with at most two solid faces: a column or a beam one voxel
  // thick) and weighs more than the neck holds breaks off with it. The same search, thin voxels left out.
  if (g.support > 0 && !noneHeld) {
    static const ivec3 N6[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    auto thin = [&](ivec3 q) {
      int k = 0;
      for (auto& d : N6) k += acc.get(q + d) != 0;
      return k <= 2;
    };
    std::vector<ivec3> strong;   // seeds that are not thin, and the non-thin neighbours of thin seeds
    for (ivec3 p : seeds) {
      if (!acc.get(p)) continue;
      if (!thin(p)) strong.push_back(p);
      else
        for (auto& d : N6)
          if (acc.get(p + d) && !thin(p + d)) strong.push_back(p + d);
    }
    std::sort(strong.begin(), strong.end(), keyLess);
    strong.erase(std::unique(strong.begin(), strong.end()), strong.end());
    std::vector<ivec3> inIsl;   // (voxels already falling)
    for (auto& isl : islands) inIsl.insert(inIsl.end(), isl.voxels.begin(), isl.voxels.end());
    std::sort(inIsl.begin(), inIsl.end(), keyLess);
    auto falling = [&](ivec3 q) { return std::binary_search(inIsl.begin(), inIsl.end(), q, keyLess); };
    std::erase_if(strong, falling);
    std::vector<Island> weak;
    bool weakNone = true;
    if (!strong.empty()) search(strong, [&](ivec3 q) { return acc.get(q) != 0 && !thin(q) && !falling(q); }, weak, weakNone);
    if (weakNone && !weak.empty()) weak.erase(weak.begin());   // (the largest stays when nothing strong holds)
    for (auto& w : weak) {
      std::vector<ivec3> neck;   // thin voxels touching it
      for (ivec3 p : w.voxels)
        for (auto& d : N6)
          if (acc.get(p + d) && thin(p + d)) neck.push_back(p + d);
      std::sort(neck.begin(), neck.end(), keyLess);
      neck.erase(std::unique(neck.begin(), neck.end()), neck.end());
      if (neck.empty() || (double)w.voxels.size() <= (double)neck.size() * g.support) continue;   // the neck holds it
      w.voxels.insert(w.voxels.end(), neck.begin(), neck.end());   // (it snaps: the neck goes with it)
      std::sort(w.voxels.begin(), w.voxels.end(), keyLess);
      w.voxels.erase(std::unique(w.voxels.begin(), w.voxels.end()), w.voxels.end());
      w.first = w.voxels.front();
      res.snapped++;
      islands.push_back(std::move(w));
    }
    std::sort(islands.begin(), islands.end(), [](const Island& a, const Island& b) {
      if (a.voxels.size() != b.voxels.size()) return a.voxels.size() > b.voxels.size();
      return keyLess(a.first, b.first);
    });
  }
  // a grid with nothing left holding it: on an anchorless grid every group ended (the pieces are all small): the
  // largest stays. On an anchored grid with no anchor left the largest also stays, and the grid itself starts to fall.
  if (noneHeld && !islands.empty()) {
    islands.erase(islands.begin());
    if (g.physicsMode == GridPhysics::Static) {
      g.physicsMode = GridPhysics::Dynamic;
      if (g.body != NO_BODY && physics().ready()) physics().remove(g.body), g.body = NO_BODY;
    }
  }
  res.islands = (int)islands.size();
  if (islands.empty()) {
    res.ms = (nowSeconds() - t0) * 1000;
    return res;
  }

  // the pieces: the largest `maxPieces` fall as grids; smaller ones (or beyond the limit) are debris while the scene
  // holds fewer than 64 debris pieces; the rest vanish
  int liveDebris = 0;
  for (auto& [id, ent] : s.entities())
    if (Grid* og = ent->get<Grid>(); og && og->lifetime > 0) liveDebris++;
  vec3 vel(0), angVel(0);
  if (g.body != NO_BODY && physics().ready() && g.physicsMode == GridPhysics::Dynamic) vel = physics().velocity(g.body), angVel = physics().angularVelocity(g.body);
  bool track = g.grid.trackRemovals;
  g.grid.trackRemovals = false;   // cutting pieces out is not an edit that needs another split
  // nor a voxel edit to send: each piece goes out as a spawned entity (its voxels in the compact binary format) that
  // names the grid and place it came from, and clients cut it out of their copy themselves (Grid::update)
  auto journal = g.grid.journal;
  auto opJournal = g.grid.opJournal;
  g.grid.journal.reset();
  g.grid.opJournal.reset();
  int made = 0;
  for (size_t k = 0; k < islands.size(); k++) {
    auto& isl = islands[k];
    bool debris = (int)isl.voxels.size() < g.debrisVoxels || made >= std::max(1, g.maxPieces);
    bool keep = !debris || liveDebris < 64;
    ivec3 lo(INT32_MAX), hi(INT32_MIN);
    for (ivec3 p : isl.voxels) lo = glm::min(lo, p), hi = glm::max(hi, p);
    if (keep) {
      Entity* pe = s.create(e.name + ".piece", e.parent);
      pe->rot = e.rot;
      pe->pos = e.pos + e.rot * (dvec3(lo) * (double)g.grid.voxel);
      Grid* ng = s.add<Grid>(pe);
      ng->voxelSize = g.voxelSize;
      ng->style = g.style;
      ng->renderMode = g.renderMode;
      ng->castShadows = g.castShadows;
      ng->density = g.density;
      ng->physicsMode = GridPhysics::Dynamic;
      ng->destructible = g.destructible;
      ng->anchor = (u8)GridAnchor::None;
      ng->maxPieces = g.maxPieces;
      ng->debrisVoxels = g.debrisVoxels;
      ng->debrisLifetime = g.debrisLifetime;
      ng->lifetime = debris ? g.debrisLifetime : 0.0f;
      ng->grid.voxel = g.grid.voxel;
      ng->grid.style = g.grid.style;
      ng->grid.palette = g.grid.palette;
      VoxelAccess src(g.grid);
      for (ivec3 p : isl.voxels) ng->grid.set(p - lo, src.get(p));
      ng->grid.compact();
      if (!ng->rt) ng->rt = std::make_shared<GridRuntime>();
      ng->rt->spawnVelocity = vel;
      if (g.rt && g.rt->blast > 0) {   // an explosion made this piece: away from its centre
        WorldXf gw = s.world(&e);
        dvec3 pc = gw.toWorld((dvec3(lo + hi) * 0.5 + 0.5) * (double)g.grid.voxel);
        dvec3 d = pc - g.rt->blastCenter;
        double dist = std::max(glm::length(d), 0.1);
        WorldXf fw = s.world(e.parent);   // velocities are in the physics frame
        vec3 dir = vec3(glm::inverse(fw.rot) * (d / dist));
        ng->rt->spawnVelocity += dir * (g.rt->blast / float(1.0 + dist));
      }
      ng->rt->spawnAngular = angVel;
      ng->rt->waitFor = e.id;
      ng->rt->splitApplied = true;
      ng->splitFrom = (int)e.id;
      ng->splitOffset = vec3(lo);
      res.spawned.push_back(pe->id);
      if (debris) res.debris++, liveDebris++;
      else res.pieces++, made++;
    } else res.dropped++;
    for (ivec3 p : isl.voxels) g.grid.set(p, 0);
    res.moved += (int)isl.voxels.size();
  }
  g.grid.trackRemovals = track;
  g.grid.journal = journal;
  g.grid.opJournal = opJournal;
  if (g.rt) g.rt->blast = 0;
  res.ms = (nowSeconds() - t0) * 1000;
  if (g.rt) g.rt->lastSplitMs = res.ms;
  return res;
}

}  // namespace kosmos
