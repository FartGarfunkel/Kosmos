// road.cpp: the endless procedural road (world.h: RoadGenerator) for driving games on flat worlds, and road.* commands.
//
// The centre line is a deterministic chain of 20 m segments of constant curvature: a plan of straights and curves
// drawn from (seed, element index), with curvature eased in and out (clothoid-like transitions), nudged each segment
// toward flatter ground and away from the sea, and pulled back toward its start heading (`keepHeading`). Everything
// depends only on the seed and the terrain generator, so the same road comes back on every machine and every run, and
// generating 3,000 km of it takes about a second. Heights: the terrain's height along the centre line, smoothed twice
// over `smoothing` metres (a deterministic, local filter: any piece can be built on its own) and kept above the sea.
// Pieces (~200 m) are built on the job pool round the viewer: a mesh (asphalt with lane markings, gravel shoulders,
// power poles with sagging wires) and a corridor shaper that cuts and fills the terrain under it (banks widen with the
// cut); pieces behind are dropped. Ideas from RESEARCH.md section 19 (Galin et al. 2010; design speed/grade limits).
#include <algorithm>
#include <unordered_set>

#include "app.h"
#include "physics_components.h"
#include "world_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

namespace {
constexpr double SEG = 20;      // metres per centre-line segment
constexpr double HSTEP = 10;    // metres between height samples
constexpr double CELL = 256;    // spatial hash for "where on the road am I"

struct Seg {
  dvec2 p;          // start (x, z)
  double th = 0;    // heading (radians, 0 = +x, toward +z)
  double k = 0;     // curvature (1/m, + turns toward +z)
};

dvec2 dir2(double th) { return dvec2(std::cos(th), std::sin(th)); }

// the point and heading at distance u into a segment
void segPoint(const Seg& s, double u, dvec2& p, double& th) {
  th = s.th + s.k * u;
  if (std::abs(s.k) < 1e-9) p = s.p + dir2(s.th) * u;
  else p = s.p + dvec2(std::sin(th) - std::sin(s.th), -(std::cos(th) - std::cos(s.th))) / s.k;
}

struct PieceSpec {   // what a piece job needs (a copy)
  i64 index = 0;
  double s0 = 0, s1 = 0, firstS = 0;   // the piece; segments[0] starts at firstS
  std::vector<Seg> segs;
  float width = 7, shoulder = 1.2f, falloff = 10, smoothing = 220, poleSpacing = 45;
  int lanes = 2;
  bool poles = true, shape = true;
  float sea = -1e9f;                   // keep above this (no sea: -inf)
};
struct PieceResult {
  i64 index = 0;
  u64 gen = 0;
  WMesh mesh;
  dvec3 origin{0};
  std::shared_ptr<PolylineShaper> shaper;
  double ms = 0;
  float maxCut = 0;
};
struct Shared {
  std::mutex mu;
  std::vector<PieceResult> results;
  std::atomic<int> inFlight{0};
  std::atomic<bool> alive{true};
};

// centre-line point at arc length s from a piece's segment copy
bool specPoint(const PieceSpec& P, double s, dvec2& p, double& th) {
  double rel = s - P.firstS;
  i64 i = (i64)std::floor(rel / SEG);
  if (i < 0 || i >= (i64)P.segs.size()) return false;
  segPoint(P.segs[(size_t)i], rel - i * SEG, p, th);
  return true;
}

void buildPiece(const PieceSpec& P, const PlanetGen& gen, PieceResult& out) {
  double t0 = nowSeconds();
  out.index = P.index;
  // raw heights every HSTEP over the piece plus the smoothing reach, then two box passes (~ a Gaussian)
  int W = std::max(1, (int)std::round(P.smoothing * 0.5 / HSTEP));
  double extra = P.poleSpacing + 10;
  i64 j0 = (i64)std::floor(P.s0 / HSTEP) - 2 * W - 1, j1 = (i64)std::ceil((P.s1 + extra) / HSTEP) + 2 * W + 1;
  std::vector<double> raw((size_t)(j1 - j0 + 1)), a(raw.size()), b(raw.size());
  for (i64 j = j0; j <= j1; j++) {
    dvec2 p;
    double th;
    double s = std::max(0.0, j * HSTEP);
    if (!specPoint(P, s, p, th)) specPoint(P, std::clamp(s, P.firstS, P.firstS + P.segs.size() * SEG - 0.01), p, th);
    raw[(size_t)(j - j0)] = gen.heightAt(dvec3(p.x, 0, p.y));
  }
  auto box = [&](const std::vector<double>& in, std::vector<double>& o) {
    for (size_t i = 0; i < in.size(); i++) {
      double sum = 0;
      int c = 0;
      for (int d = -W; d <= W; d++) {
        i64 k = (i64)i + d;
        if (k < 0 || k >= (i64)in.size()) continue;
        sum += in[(size_t)k], c++;
      }
      o[i] = sum / c;
    }
  };
  box(raw, a);
  box(a, b);
  auto height = [&](double s) {
    double f = s / HSTEP - (double)j0;
    i64 i = std::clamp((i64)std::floor(f), (i64)0, (i64)b.size() - 2);
    double t = std::clamp(f - (double)i, 0.0, 1.0);
    return std::max(glm::mix(b[(size_t)i], b[(size_t)i + 1], t), (double)P.sea);
  };
  auto rawAt = [&](double s) {
    double f = s / HSTEP - (double)j0;
    i64 i = std::clamp((i64)std::floor(f), (i64)0, (i64)raw.size() - 2);
    return glm::mix(raw[(size_t)i], raw[(size_t)i + 1], std::clamp(f - (double)i, 0.0, 1.0));
  };
  // samples every 2 m from s0 to s1 + one pole spacing (the wires reach the next piece's first pole)
  std::vector<RibbonSample> rs;
  const double step = 2;
  for (double s = P.s0; s <= P.s1 + extra + 1e-6; s += step) {
    dvec2 p;
    double th;
    if (!specPoint(P, s, p, th)) break;
    RibbonSample r;
    double h = height(s);
    r.pos = dvec3(p.x, h + 0.05, p.y);
    double dh = (height(s + 1) - height(s - 1)) * 0.5;
    r.tangent = glm::normalize(dvec3(std::cos(th), dh, std::sin(th)));
    r.right = glm::normalize(glm::cross(r.tangent, dvec3(0, 1, 0)));
    r.up = glm::normalize(glm::cross(r.right, r.tangent));
    r.dist = s;
    rs.push_back(r);
  }
  if (rs.size() < 2) return;
  size_t last = 0;
  while (last + 1 < rs.size() && rs[last + 1].dist <= P.s1 + 1e-6) last++;
  out.origin = rs[0].pos;
  ProfileSpec spec;
  spec.profile = SplineProfile::Road;
  spec.width = P.width;
  spec.shoulder = P.shoulder;
  spec.thickness = 0.8f;
  spec.lanes = P.lanes;
  spec.repeat = P.poles ? SplineRepeat::PowerPoles : SplineRepeat::None;
  spec.spacing = P.poleSpacing;
  spec.offset = 3.0f;
  extrudeProfile(rs, 0, last, spec, out.origin, out.mesh);
  addRepeats(rs, spec, P.s0, P.s1, out.origin, out.mesh, nullptr);
  // the corridor: flat under the road and shoulders, banks that widen with the cut or fill
  if (P.shape) {
    auto sh = std::make_shared<PolylineShaper>();
    sh->plane = true;
    float maxDelta = 0;
    for (double s = P.s0 - 6; s <= P.s1 + 6 + 1e-6; s += 5) {
      dvec2 p;
      double th;
      if (!specPoint(P, std::max(0.0, s), p, th)) continue;
      PolylineShaper::Pt pt;
      pt.q = dvec3(p.x, 0, p.y);
      pt.h = height(std::max(0.0, s));
      float cut = (float)std::abs(pt.h - rawAt(std::max(0.0, s)));
      pt.half = P.width * 0.5f + P.shoulder + 0.6f;
      pt.fall = std::max(P.falloff, cut * 1.6f + 3.0f);
      maxDelta = std::max(maxDelta, cut);
      sh->pts.push_back(pt);
    }
    out.maxCut = maxDelta;
    sh->maxDelta = maxDelta + gen.params().warp * 22.0f + gen.params().detailHeight * 2 + 4;
    sh->build();
    out.shaper = sh;
  }
  out.ms = (nowSeconds() - t0) * 1000;
}

}  // namespace

struct RoadRt {
  struct Piece {
    u32 mesh = 0;
    dvec3 origin{0};
    vec3 center{0};
    float radius = 0;
    bool ready = false, queued = false;
    double lastWanted = 0;
  };
  std::vector<Seg> segs;
  // generation state (the next segment starts here)
  dvec2 p{0};
  double th = 0, k = 0, th0 = 0;
  double planRemain = 0, planK = 0;
  u64 planIdx = 0;
  std::unordered_map<u64, std::vector<u32>> cells;
  std::string key;                     // settings the road was generated with
  u32 terrain = 0;
  WorldXf xf;
  std::map<i64, Piece> pieces;
  std::shared_ptr<Shared> sh = std::make_shared<Shared>();
  u64 gen = 1;                         // bumps when settings change (stale results are dropped)
  size_t hint = 0;                     // last nearest segment
  double viewerS = -1;
  double genMs = 0;
  float maxCut = 0;
  std::shared_ptr<const PlanetGen> planet;
};

static std::unordered_set<RoadGenerator*>& roads() {
  static std::unordered_set<RoadGenerator*> s;
  return s;
}
static u64 cellOf(dvec2 p) { return hashCombine(u64((i64)std::floor(p.x / CELL)), u64((i64)std::floor(p.y / CELL))); }

RoadGenerator::RoadGenerator() = default;
RoadGenerator::~RoadGenerator() {
  roads().erase(this);
  if (rt) {
    rt->sh->alive = false;
    if (!engine().server)
      for (auto& [i, p] : rt->pieces)
        if (p.mesh) wrDestroyMesh(p.mesh);
    delete rt;
  }
}
void RoadGenerator::onAdd(Scene&) {
  if (!rt) rt = new RoadRt();
  roads().insert(this);
}
static u64 pieceKey(const RoadGenerator& g, i64 i) { return hashCombine(hashCombine(0x70adULL, g.entity ? g.entity->id : 0), (u64)i); }
static void dropPieces(Scene& sc, RoadGenerator& g) {
  RoadRt& R = *g.rt;
  Entity* te = sc.get(R.terrain);
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  for (auto& [i, p] : R.pieces) {
    if (p.mesh && !engine().server) wrDestroyMesh(p.mesh);
    if (ter && ter->rt) ter->rt->setShaper(pieceKey(g, i), nullptr);
  }
  R.pieces.clear();
}
void RoadGenerator::onRemove(Scene& sc) {
  roads().erase(this);
  if (rt) dropPieces(sc, *this);
}
void RoadGenerator::onEdited(Scene&, const Field&) {
  if (rt) rt->key.clear();   // regenerate from the start with the new settings
}

void RoadGenerator::generateTo(double metres) {
  if (!rt || !rt->planet) return;
  RoadRt& R = *rt;
  const PlanetGen& gen = *R.planet;
  const PlanetParams& P = gen.params();
  double minR = std::max(30.0, (double)minRadius);
  double kMax = 1.0 / minR, dkMax = SEG / (minR * 140.0);
  auto h = [&](dvec2 q) { return (double)gen.heightAt(dvec3(q.x, 0, q.y)); };
  double sea = P.ocean ? P.seaLevel + 1.0 : -1e9;
  while ((double)R.segs.size() * SEG < metres) {
    if (R.planRemain <= 0) {   // the next element of the plan: a straight or a curve
      Rng r(hashCombine(seed, R.planIdx++));
      if (r.uniform() < straightness) R.planK = 0, R.planRemain = r.range(300, 2200);
      else {
        double rad = r.range(minR, minR * 5), ang = r.range(0.2, 1.3);
        R.planK = (r.uniform() < 0.5 ? -1 : 1) / rad;
        R.planRemain = ang * rad;
      }
    }
    // steer toward flatter ground and away from the sea (looks ahead at three headings)
    double look = 160, h0 = h(R.p);
    auto cost = [&](double th) {
      double hh = h(R.p + dir2(th) * look);
      return std::abs(hh - h0) / look + (hh < sea ? 3.0 : 0.0);
    };
    double cl = cost(R.th + 0.18), cr = cost(R.th - 0.18);
    double steer = std::clamp((cr - cl) * 0.012, -kMax * 0.5, kMax * 0.5);
    double drift = std::remainder(R.th - R.th0, TAU);
    double bias = -keepHeading * drift / 1500.0;
    double want = std::clamp(R.planK + steer + bias, -kMax, kMax);
    R.k += std::clamp(want - R.k, -dkMax, dkMax);
    Seg s{R.p, R.th, R.k};
    R.cells[cellOf(R.p)].push_back((u32)R.segs.size());
    R.segs.push_back(s);
    double th;
    segPoint(s, SEG, R.p, th);
    R.th = th;
    R.planRemain -= SEG;
  }
  generatedKm = float(R.segs.size() * SEG / 1000.0);
}

bool RoadGenerator::pointAt(double m, dvec3& pos, dvec3& dir) {
  if (!rt || !rt->planet) return false;
  generateTo(m + SEG);
  RoadRt& R = *rt;
  size_t i = std::min(R.segs.size() - 1, (size_t)std::max(0.0, std::floor(m / SEG)));
  dvec2 p;
  double th;
  segPoint(R.segs[i], m - i * SEG, p, th);
  // the built height if a piece has it, else the smoothed profile
  PieceSpec ps;
  ps.s0 = std::max(0.0, m - 1), ps.s1 = m + 1;
  ps.smoothing = smoothing;
  ps.poleSpacing = 0;
  double reach = smoothing + 60;
  size_t a = (size_t)std::max(0.0, std::floor((m - reach) / SEG)), b = std::min(R.segs.size(), (size_t)std::ceil((m + reach) / SEG) + 2);
  generateTo((double)b * SEG + SEG);
  b = std::min(R.segs.size(), b);
  ps.segs.assign(R.segs.begin() + a, R.segs.begin() + b);
  ps.firstS = a * SEG;
  ps.width = width;
  ps.poles = false;
  ps.shape = false;
  const PlanetParams& P = R.planet->params();
  ps.sea = P.ocean ? P.seaLevel + 1.5f : -1e9f;
  PieceResult pr;
  buildPiece(ps, *R.planet, pr);
  double h = pr.origin.y - 0.05;
  pos = dvec3(p.x, h, p.y);
  dir = dvec3(std::cos(th), 0, std::sin(th));
  return true;
}

void RoadGenerator::update(Scene& sc, double) {
  if (!rt) onAdd(sc);
  RoadRt& R = *rt;
  Entity* te = nullptr;
  for (Entity* p = entity; p; p = sc.get(p->parent))
    if (p->get<Terrain>()) {
      te = p;
      break;
    }
  Terrain* ter = te ? te->get<Terrain>() : nullptr;
  if (!ter || !ter->rt || ter->p.shape != TerrainShape::Plane || !entity->enabled) {
    if (!R.pieces.empty()) dropPieces(sc, *this);
    return;
  }
  R.terrain = te->id;
  R.xf = sc.world(te);
  // the road depends on its settings and the terrain's (heights, sea): either changes -> start over
  std::string key = ter->p.toJson().dump() + strf("|%llu|%g|%g|%g|%g|%g|%g|%g", (unsigned long long)seed, start.x, start.z, heading, keepHeading,
                                                  minRadius, straightness, smoothing) +
                    strf("|%g|%d|%g|%g|%d|%g|%d", width, lanes, shoulder, falloff, (int)poles, poleSpacing, (int)shape);
  if (key != R.key) {
    dropPieces(sc, *this);
    R.sh->alive = false;
    R.sh = std::make_shared<Shared>();
    R.gen++;
    double keep = R.segs.size() * SEG;
    R.segs.clear();
    R.cells.clear();
    R.p = dvec2(start.x, start.z);
    R.th = R.th0 = glm::radians((double)heading);
    R.k = 0, R.planRemain = 0, R.planK = 0, R.planIdx = 0, R.hint = 0;
    R.key = key;
    R.planet = std::make_shared<PlanetGen>(ter->p);   // the generator alone: the road never reads its own shaping
    generateTo(std::max(keep, 5000.0));
  }
  // where is the viewer along the road? (the nearest segment near the last one, else by the spatial hash)
  double now = nowSeconds();
  R.viewerS = -1;
  double bestD = 1e300;
  std::vector<dvec3> views;   // cameras, and players/vehicles (a dedicated server has no cameras but must shape the road)
  for (auto& vw : sc.lodViewers) views.push_back(R.xf.toLocal(vw));
  for (auto& [frame, local] : sc.physicsViewers)
    if (frame == te->id) views.push_back(local);
  for (dvec3 v : views) {
    dvec2 q(v.x, v.z);
    auto tryIdx = [&](size_t i) {
      if (i >= R.segs.size()) return;
      dvec2 p;
      double th;
      // project onto the segment (its chord is close enough at 20 m)
      dvec2 a = R.segs[i].p;
      segPoint(R.segs[i], SEG, p, th);
      dvec2 ab = p - a;
      double t = std::clamp(glm::dot(q - a, ab) / std::max(1e-9, glm::dot(ab, ab)), 0.0, 1.0);
      double d = glm::distance(q, a + ab * t);
      if (d < bestD) bestD = d, R.viewerS = (i + t) * SEG, R.hint = i;
    };
    size_t h = R.hint;
    for (size_t i = h > 60 ? h - 60 : 0; i < std::min(R.segs.size(), h + 60); i++) tryIdx(i);
    if (bestD > 200) {
      i64 cx = (i64)std::floor(q.x / CELL), cz = (i64)std::floor(q.y / CELL);
      for (i64 z = cz - 2; z <= cz + 2; z++)
        for (i64 x = cx - 2; x <= cx + 2; x++) {
          auto it = R.cells.find(hashCombine(u64(x), u64(z)));
          if (it != R.cells.end())
            for (u32 i : it->second) tryIdx(i);
        }
    }
  }
  if (bestD > lookAhead) R.viewerS = -1;   // nobody near the road
  viewerKm = R.viewerS < 0 ? -1.0f : float(R.viewerS / 1000.0);
  // apply finished pieces
  {
    std::vector<PieceResult> res;
    {
      std::lock_guard lk(R.sh->mu);
      res.swap(R.sh->results);
    }
    for (auto& r : res) {
      auto it = R.pieces.find(r.index);
      if (it == R.pieces.end() || r.gen != R.gen) continue;
      RoadRt::Piece& pc = it->second;
      pc.queued = false;
      pc.ready = true;
      pc.origin = r.origin;
      if (!engine().server && !r.mesh.empty()) {
        pc.mesh = wrCreateMesh(r.mesh);
        pc.center = (r.mesh.bmin + r.mesh.bmax) * 0.5f;
        pc.radius = glm::length(r.mesh.bmax - r.mesh.bmin) * 0.5f + 2;
      }
      if (shape && r.shaper) ter->rt->setShaper(pieceKey(*this, r.index), r.shaper);
      R.genMs = R.genMs * 0.8 + r.ms * 0.2;
      R.maxCut = std::max(R.maxCut, r.maxCut);
    }
  }
  // pieces round the viewer: build ahead (and a little behind), drop the rest
  const double L = 200;
  if (R.viewerS >= 0) {
    double need = R.viewerS + lookAhead + smoothing * 2 + L + 200;
    if ((double)R.segs.size() * SEG < need) generateTo(need + 2000);
    i64 a = (i64)std::floor(std::max(0.0, R.viewerS - keepBehind) / L), b = (i64)std::floor((R.viewerS + lookAhead) / L);
    std::vector<std::pair<double, i64>> want;
    for (i64 i = a; i <= b; i++) {
      RoadRt::Piece& pc = R.pieces[i];
      pc.lastWanted = now;
      if (!pc.ready && !pc.queued) want.push_back({std::abs((i + 0.5) * L - R.viewerS), i});
    }
    std::sort(want.begin(), want.end());
    int budget = std::max(0, jobs().threads() - R.sh->inFlight.load());
    const PlanetParams& P = ter->p;
    for (auto& [d, i] : want) {
      if (budget-- <= 0) break;
      RoadRt::Piece& pc = R.pieces[i];
      pc.queued = true;
      PieceSpec ps;
      ps.index = i;
      ps.s0 = i * L, ps.s1 = (i + 1) * L;
      ps.width = width, ps.shoulder = shoulder, ps.falloff = falloff, ps.smoothing = smoothing, ps.poleSpacing = poleSpacing;
      ps.lanes = lanes, ps.poles = poles, ps.shape = shape;
      ps.sea = P.ocean ? P.seaLevel + 1.5f : -1e9f;
      double reach = smoothing + poleSpacing + 80;
      size_t s0 = (size_t)std::max(0.0, std::floor((ps.s0 - reach) / SEG)), s1 = std::min(R.segs.size(), (size_t)std::ceil((ps.s1 + reach) / SEG) + 1);
      ps.segs.assign(R.segs.begin() + s0, R.segs.begin() + s1);
      ps.firstS = s0 * SEG;
      auto sh = R.sh;
      auto planet = R.planet;
      u64 g = R.gen;
      R.sh->inFlight++;
      jobs().submit(
          [sh, planet, ps, g] {
            if (!sh->alive) {
              sh->inFlight--;
              return;
            }
            PieceResult r;
            buildPiece(ps, *planet, r);
            r.gen = g;
            std::lock_guard lk(sh->mu);
            sh->results.push_back(std::move(r));
            sh->inFlight--;
          },
          400000 - (int)std::min(d, 300000.0));
    }
  }
  for (auto it = R.pieces.begin(); it != R.pieces.end();) {
    if (!it->second.queued && now - it->second.lastWanted > 2.0) {
      if (it->second.mesh) wrDestroyMesh(it->second.mesh);
      ter->rt->setShaper(pieceKey(*this, it->first), nullptr);
      it = R.pieces.erase(it);
    } else ++it;
  }
  pieces = 0;
  for (auto& [i, p] : R.pieces) pieces += p.ready;
}

static void roadSource(const Camera& cam, std::vector<WBatch>& out) {
  for (RoadGenerator* g : roads()) {
    if (!g->rt || !g->entity || !g->entity->enabled) continue;
    RoadRt& R = *g->rt;
    for (auto& [i, p] : R.pieces) {
      if (!p.mesh) continue;
      dvec3 w = R.xf.toWorld(p.origin);
      if (glm::distance(cam.pos, w + R.xf.rot * dvec3(p.center)) - p.radius > 8000) continue;
      WBatch b;
      b.mesh = p.mesh;
      b.origin = w;
      b.rot = R.xf.rot;
      b.center = p.center;
      b.radius = p.radius;
      b.depthPull = 0.0015f;
      b.entity = g->entity->id;
      out.push_back(b);
    }
  }
}

// ---- commands -------------------------------------------------------------------------------------------------------
static Entity* flatTerrain(Scene& sc) {
  Entity* t = sc.get(engine().focusPlanet());
  if (t && t->get<Terrain>() && t->get<Terrain>()->p.shape == TerrainShape::Plane) return t;
  for (auto& [id, e] : sc.entities())
    if (Terrain* ter = e->get<Terrain>(); ter && ter->p.shape == TerrainShape::Plane) return e.get();
  return nullptr;
}
static RoadGenerator* findRoad(Scene& sc) {
  for (auto& [id, e] : sc.entities())
    if (auto* g = e->get<RoadGenerator>()) return g;
  return nullptr;
}

void registerRoads() {
  ComponentType t;
  t.name = "RoadGenerator";
  t.category = "World";
  t.help = "An endless procedural road over a flat terrain (put it under the terrain): built ahead of the viewer, shaped into the ground";
  t.make = [] { return std::make_unique<RoadGenerator>(); };
  const char* L = "Layout", *Lk = "Look";
  t.fields = {
      KFIELD(RoadGenerator, seed, FieldType::U64),
      inGroup(KFIELD(RoadGenerator, start, FieldType::DVec3, 0, 0, "terrain-local start (y ignored)"), L),
      inGroup(KFIELD(RoadGenerator, heading, FieldType::Float, -180, 180, "degrees (0 = +x)"), L),
      inGroup(KFIELD(RoadGenerator, keepHeading, FieldType::Float, 0, 1, "0 wanders .. 1 holds its heading"), L),
      inGroup(KFIELD(RoadGenerator, minRadius, FieldType::Float, 30, 3000, "tightest curve (m)"), L),
      inGroup(KFIELD(RoadGenerator, straightness, FieldType::Float, 0, 1), L),
      inGroup(KFIELD(RoadGenerator, smoothing, FieldType::Float, 20, 2000, "height profile smoothing (m)"), L),
      inGroup(KFIELD(RoadGenerator, lookAhead, FieldType::Float, 200, 20000, "metres built ahead"), L),
      inGroup(KFIELD(RoadGenerator, keepBehind, FieldType::Float, 0, 20000, "metres kept behind"), L),
      inGroup(KFIELD(RoadGenerator, width, FieldType::Float, 2, 40), Lk),
      inGroup(KFIELD(RoadGenerator, lanes, FieldType::Int, 0, 8), Lk),
      inGroup(KFIELD(RoadGenerator, shoulder, FieldType::Float, 0, 10), Lk),
      inGroup(KFIELD(RoadGenerator, falloff, FieldType::Float, 1, 80, "minimum bank width (m)"), Lk),
      inGroup(KFIELD(RoadGenerator, poles, FieldType::Bool), Lk),
      inGroup(KFIELD(RoadGenerator, poleSpacing, FieldType::Float, 10, 200), Lk),
      inGroup(KFIELD(RoadGenerator, shape, FieldType::Bool, 0, 0, "cut and fill the terrain under it"), Lk),
      inGroup(KFIELD(RoadGenerator, generatedKm, FieldType::Float, 0, 0, "read-only"), "Stats"),
      inGroup(KFIELD(RoadGenerator, viewerKm, FieldType::Float, 0, 0, "read-only"), "Stats"),
      inGroup(KFIELD(RoadGenerator, pieces, FieldType::Int, 0, 0, "read-only"), "Stats"),
  };
  registerComponentType(t);
  wrAddSource(roadSource);

  registerCommand("road.generate", "road.generate [length_km] [seed]: an endless road on the flat terrain in view (generated this far now, "
                                   "then extended ahead of the viewer as they drive)",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    Entity* te = flatTerrain(sc);
                    if (!te) return fail("road.generate needs a flat terrain (world.flat)");
                    RoadGenerator* g = findRoad(sc);
                    if (!g) {
                      editorPushUndo("road.generate");
                      Entity* e = sc.create("Road", te->id);
                      g = sc.add<RoadGenerator>(e);
                      // start on land near the origin
                      Terrain* ter = te->get<Terrain>();
                      for (int i = 0; i < 64; i++) {
                        dvec3 q(std::cos(i * 2.4) * i * 40.0, 0, std::sin(i * 2.4) * i * 40.0);
                        if (!ter->p.ocean || ter->rt->gen().heightAt(q) > ter->p.seaLevel + 2) {
                          g->start = q;
                          break;
                        }
                      }
                    }
                    if (a.size() > 2) g->seed = std::stoull(a[2]);
                    double km = a.size() > 1 ? std::stod(a[1]) : 5.0;
                    g->update(sc, 0);   // settings -> state
                    double t0 = nowSeconds();
                    g->generateTo(km * 1000.0);
                    double ms = (nowSeconds() - t0) * 1000;
                    return json{{"entity", g->entity->id}, {"km", g->generatedKm}, {"ms", ms}};
                  });
  registerCommand("road.goto", "road.goto <km>: the editor camera (and the spawn point) to the road at that distance; playing: the player or "
                               "the car they drive, on the road facing along it",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    RoadGenerator* g = findRoad(sc);
                    if (!g || !g->rt || a.size() < 2) return fail("road.goto <km> (road.generate first)");
                    g->update(sc, 0);
                    double m = std::stod(a[1]) * 1000.0;
                    dvec3 pos, dir;
                    if (!g->pointAt(m, pos, dir)) return fail("no road");
                    Entity* te = sc.get(g->rt->terrain);
                    WorldXf xf = sc.world(te);
                    if (en.playing() && !en.players.empty()) {
                      u32 pl = en.players[0].entity;
                      Entity* car = nullptr;
                      for (auto& [id, e] : sc.entities())
                        if (Script* s = e->get<Script>(); s && s->behaviour == "Car" && s->props.value("driver", 0u) == pl && pl) car = e.get();
                      if (car) {
                        Vehicle* v = car->get<Vehicle>();
                        dvec3 p = pos + dvec3(0, v->d.suspMax + v->d.wheelRadius - v->d.wheelY + 0.3, 0);
                        dquat r = glm::quatLookAt(dir, dvec3(0, 1, 0));
                        car->pos = p, car->rot = r;
                        if (v->body != NO_BODY) {
                          physics().setTransform(v->body, p, r);
                          physics().setVelocity(v->body, vec3(0));
                        }
                        return json{{"car", car->id}, {"pos", {p.x, p.y, p.z}}};
                      }
                      if (Character* c = en.character(pl, false)) {
                        c->setPosition(pos + dvec3(0, 1.2, 0));
                        c->setVelocity(vec3(0));
                        if (Entity* pe = sc.get(pl)) pe->pos = pos + dvec3(0, 1.2, 0);
                        return json{{"player", pl}, {"pos", {pos.x, pos.y, pos.z}}};
                      }
                    }
                    en.editorCam.pos = xf.toWorld(pos + dvec3(0, 4, 0) - dir * 12.0);
                    en.editorCam.rot = glm::quatLookAt(glm::normalize(xf.rot * (dir * 30.0 - dvec3(0, 4, 0))), xf.rot * dvec3(0, 1, 0));
                    for (auto& [id, e] : sc.entities())
                      if (e->get<SpawnPoint>() && e->parent == te->id) e->pos = pos + dir * 6.0;   // play starts here
                    return json{{"pos", {pos.x, pos.y, pos.z}}, {"dir", {dir.x, dir.z}}};
                  });
  registerCommand("road.info", "road.info: the endless road's length, pieces, where the viewer is", [](auto&) {
    RoadGenerator* g = findRoad(engine().scene);
    if (!g || !g->rt) return fail("no road (road.generate)");
    int queued = 0;
    for (auto& [i, p] : g->rt->pieces) queued += p.queued;
    return json{{"entity", g->entity->id}, {"generatedKm", g->generatedKm}, {"viewerKm", g->viewerKm}, {"pieces", g->pieces}, {"queued", queued},
                {"msPerPiece", g->rt->genMs}, {"deepestCut", g->rt->maxCut}, {"segments", g->rt->segs.size()}};
  });
}

}  // namespace kosmos
