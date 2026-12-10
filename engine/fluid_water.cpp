// fluid_water.cpp: water that moves (environment.h env::pourWater, kits.h kit::waterAt).
//  - Rivers: spline rivers (world.h, profile River) run downstream at Spline::flowSpeed: kit::waterAt answers inside
//    their channel (depth, surface, the current along the spline), so bodies drift (buoyancy and drag toward the flow,
//    here in play mode) and characters swim and drift (their waterQuery is kit::waterAt). Where the river drops steeply
//    the current pours down (waterfalls) and, while playing, spray rises at the foot and drifts in the wind.
//  - Poured water: a shallow-water simulation (the virtual-pipe model: O'Brien & Hodgins 1995; Mei, Decaudin & Hu 2007)
//    on a 128 x 128 grid of 0.5 m cells (64 m) in the ground's tangent plane round where water was poured. It runs
//    downhill, pools, fills dug holes, leaves over open edges, takes rain and slowly soaks away. Its bed is the terrain
//    with every edit (dig a channel and the water follows it), refreshed where the terrain is edited. Drawn with the
//    water material through water.h's heightfield API; kit::waterAt sees it (buoyancy, swimming, splashes).
#include <glm/gtx/quaternion.hpp>

#include <algorithm>

#include "terrain_edits.h"
#include "env_internal.h"
#include "kits.h"
#include "water.h"
#include "world.h"

namespace kosmos {
namespace envi {

namespace {
// ---- rivers ------------------------------------------------------------------------------------------------------------
struct RiverS { dvec3 pos, tan, up, right; float half; double dist; };   // world space
struct River {
  u32 entity = 0, frame = 0;   // the spline, the terrain it lies on
  u64 key = 0;
  std::vector<RiverS> s;
  dvec3 lo{1e300}, hi{-1e300};
  float speed = 1.2f, depth = 2.5f;
  std::vector<int> falls;   // sample indices where the river drops steeply (the lip)
  std::vector<u32> mist;    // spray emitters (play mode)
};

// ---- the shallow-water grid --------------------------------------------------------------------------------------------
constexpr int GN = 128;
constexpr float GL = 0.5f;          // cell size (m)
constexpr float GRAV = 9.81f;
struct Sim {
  u32 world = 0;                    // env world (planet / flat terrain entity)
  dvec3 o{0}, E{1, 0, 0}, N{0, 0, 1}, U{0, 1, 0};   // centre (frame-local) and plane axes
  std::vector<float> b, d;          // bed height (m over the plane through o, along U), water depth
  std::vector<float> fl, fr, ft, fb;   // outflow fluxes (m3/s) to -x, +x, -z (N-), +z
  std::vector<float> vx, vz;        // velocity (m/s)
  bool bedReady = false, building = false;
  int edits = -1;
  u32 field = 0;                    // water.h heightfield
  double acc = 0;
  float volume = 0, lost = 0;
  std::vector<std::pair<dvec3, float>> sources;   // frame-local point, m3/s
  bool active() const { return volume > 1e-4f || !sources.empty(); }
};
struct FState {
  std::mutex mu;
  std::unordered_map<u32, River> rivers;
  std::vector<std::unique_ptr<Sim>> sims;
  struct Bed { Sim* sim; std::vector<float> b; std::vector<int> cells; int edits; };
  std::vector<Bed> beds;
  double stepMs = 0;
  int steps = 0;
};
FState& F() {
  static FState s;
  return s;
}

const WorldSnap* worldFor(const Snap& s, u32 id) { return worldById(s, id); }

// the ground's height along U at plane point (x, z) of a sim: the terrain field with its edits (a job)
float bedAt(const TerrainField& f, bool flat, double radius, dvec3 o, dvec3 E, dvec3 N, dvec3 U, double x, double z, float guess) {
  if (!f.gen) return 0;
  dvec3 base = o + E * x + N * z;
  auto dens = [&](double h) { return f.gen->density(base + U * h, f.edits.get()); };
  double h0 = guess;
  if (!(h0 > -1e6)) {   // start from the generator's height (no edits), along U from the plane
    dvec3 q = flat ? dvec3(base.x, 0, base.z) : glm::normalize(base) * radius;
    double hg = f.gen->heightAt(q);
    h0 = flat ? hg - o.y : (radius + hg) - glm::length(base);
  }
  double lo, hi;
  if (dens(h0) < 0) {   // under the ground: up to air
    lo = h0;
    hi = h0;
    for (int i = 0; i < 80; i++) {
      hi += 0.25;
      if (dens(hi) >= 0) break;
      lo = hi;
    }
  } else {   // in the air: down to the ground (pits)
    hi = h0;
    lo = h0;
    for (int i = 0; i < 120; i++) {
      lo -= 0.25;
      if (dens(lo) < 0) break;
      hi = lo;
    }
  }
  for (int i = 0; i < 6; i++) {
    double m = (lo + hi) * 0.5;
    if (dens(m) < 0) lo = m;
    else hi = m;
  }
  return (float)((lo + hi) * 0.5);
}

void computeBed(Sim& sm, const TerrainField& f, bool flat, double radius, std::vector<float>& out, const std::vector<int>& cells) {
  double half = (GN - 1) * 0.5 * GL;
  auto one = [&](int k) {
    int i = k % GN, j = k / GN;
    float guess = out[k] > -1e8f ? out[k] : -1e9f;
    out[k] = bedAt(f, flat, radius, sm.o, sm.E, sm.N, sm.U, i * GL - half, j * GL - half, guess);
  };
  if (cells.empty())
    for (int k = 0; k < GN * GN; k++) one(k);
  else
    for (int k : cells) one(k);
}

void startBed(Sim& sm, const WorldSnap& w, std::vector<int> cells) {
  sm.building = true;
  Sim* sp = &sm;
  TerrainField f = w.field;
  bool flat = w.flat;
  double radius = w.radius;
  int edits = f.edits ? (int)f.edits->last : 0;   // (the edit sequence, not the list size: baking shortens the list)
  std::vector<float> start = sm.b.empty() ? std::vector<float>((size_t)GN * GN, -1e9f) : sm.b;
  jobs().submit([sp, f, flat, radius, start, cells, edits]() mutable {
    computeBed(*sp, f, flat, radius, start, cells);
    FState& st = F();
    std::lock_guard<std::mutex> l(st.mu);
    st.beds.push_back({sp, std::move(start), std::move(cells), edits});
  }, 1);
}

// one step of the virtual-pipe model
void stepSim(Sim& s, float dt, float rain, float soak) {
  const int n = GN;
  const float A = GL * GL;   // pipe cross-section x length / length: g * l per unit head
  auto H = [&](int k) { return s.b[k] + s.d[k]; };
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++) {
      int k = j * n + i;
      float h = H(k);
      float damp = 0.995f;
      // open edges: water leaves over them (toward a virtual cell one bed lower)
      float hl = i > 0 ? H(k - 1) : s.b[k] - 1, hr = i < n - 1 ? H(k + 1) : s.b[k] - 1;
      float ht = j > 0 ? H(k - n) : s.b[k] - 1, hb = j < n - 1 ? H(k + n) : s.b[k] - 1;
      float c = dt * GRAV * GL;
      s.fl[k] = std::max(0.0f, s.fl[k] * damp + c * (h - hl));
      s.fr[k] = std::max(0.0f, s.fr[k] * damp + c * (h - hr));
      s.ft[k] = std::max(0.0f, s.ft[k] * damp + c * (h - ht));
      s.fb[k] = std::max(0.0f, s.fb[k] * damp + c * (h - hb));
      float out = (s.fl[k] + s.fr[k] + s.ft[k] + s.fb[k]) * dt;
      float have = s.d[k] * A;
      if (out > have && out > 0) {
        float K = have / out;
        s.fl[k] *= K, s.fr[k] *= K, s.ft[k] *= K, s.fb[k] *= K;
      }
    }
  float vol = 0, lost = 0;
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++) {
      int k = j * n + i;
      float inL = i > 0 ? s.fr[k - 1] : 0, inR = i < n - 1 ? s.fl[k + 1] : 0;
      float inT = j > 0 ? s.fb[k - n] : 0, inB = j < n - 1 ? s.ft[k + n] : 0;
      float outSum = s.fl[k] + s.fr[k] + s.ft[k] + s.fb[k];
      if (i == 0) lost += s.fl[k] * dt;
      if (i == n - 1) lost += s.fr[k] * dt;
      if (j == 0) lost += s.ft[k] * dt;
      if (j == n - 1) lost += s.fb[k] * dt;
      float d0 = s.d[k];
      float d1 = std::max(0.0f, d0 + dt * (inL + inR + inT + inB - outSum) / A);
      d1 += rain * dt;
      d1 = std::max(0.0f, d1 - soak * dt);
      s.d[k] = d1;
      float dm = std::max(0.02f, (d0 + d1) * 0.5f);
      s.vx[k] = (inL - s.fl[k] + s.fr[k] - inR) * 0.5f / (GL * dm);
      s.vz[k] = (inT - s.ft[k] + s.fb[k] - inB) * 0.5f / (GL * dm);
      float sp = std::sqrt(s.vx[k] * s.vx[k] + s.vz[k] * s.vz[k]);
      if (sp > 8) s.vx[k] *= 8 / sp, s.vz[k] *= 8 / sp;
      vol += d1 * A;
    }
  s.volume = vol;
  s.lost += lost;
}

void uploadField(Sim& s, const WorldSnap& w) {
  if (!s.field) s.field = waterFieldCreate(GN, GN);
  if (!s.field) return;
  WaterField f;
  double half = (GN - 1) * 0.5 * GL;
  float base = 1e9f;
  for (int k = 0; k < GN * GN; k++)
    if (s.d[k] > 0.003f) base = std::min(base, s.b[k]);
  if (base > 1e8f) base = 0;
  f.center = w.xf.toWorld(s.o + s.U * (double)base);
  f.rot = w.xf.rot * glm::quat_cast(dmat3(s.E, s.U, s.N));
  f.halfSize = vec2((float)half);
  f.color = vec3(0.07f, 0.2f, 0.2f);
  f.clarity = 0.7f;
  f.ripples = 0.3f;
  float mvx = 0, mvz = 0, wsum = 0;
  std::vector<float> hs((size_t)GN * GN), ds((size_t)GN * GN);
  for (int k = 0; k < GN * GN; k++) {
    hs[k] = s.b[k] + s.d[k] - base;
    ds[k] = s.d[k];
    if (s.d[k] > 0.01f) mvx += s.vx[k] * s.d[k], mvz += s.vz[k] * s.d[k], wsum += s.d[k];
  }
  if (wsum > 0) f.flow = vec3(mvx / wsum, 0, mvz / wsum);
  f.visible = s.volume > 1e-3f;
  waterFieldSet(s.field, f, hs.data(), ds.data());
}

Sim* simAt(const WorldSnap& w, dvec3 l) {
  for (auto& s : F().sims) {
    if (s->world != w.entity) continue;
    dvec3 d = l - s->o;
    double half = (GN - 1) * 0.5 * GL;
    if (std::abs(glm::dot(d, s->E)) <= half && std::abs(glm::dot(d, s->N)) <= half) return s.get();
  }
  return nullptr;
}

bool simSample(const Sim& s, dvec3 l, float& bed, float& depth, vec2& vel) {
  if (!s.bedReady) return false;
  double half = (GN - 1) * 0.5 * GL;
  dvec3 d = l - s.o;
  double x = (glm::dot(d, s.E) + half) / GL, z = (glm::dot(d, s.N) + half) / GL;
  if (x < 0 || z < 0 || x > GN - 1.001 || z > GN - 1.001) return false;
  int i = (int)x, j = (int)z;
  float fx = (float)(x - i), fz = (float)(z - j);
  auto L = [&](const std::vector<float>& v) {
    return glm::mix(glm::mix(v[j * GN + i], v[j * GN + i + 1], fx), glm::mix(v[(j + 1) * GN + i], v[(j + 1) * GN + i + 1], fx), fz);
  };
  bed = L(s.b), depth = L(s.d), vel = vec2(L(s.vx), L(s.vz));
  return true;
}

// ---- rivers --------------------------------------------------------------------------------------------------------------
void updateRivers(const Scene& sc) {
  FState& st = F();
  std::vector<u32> seen;
  for (auto& [id, e] : sc.entities()) {
    const Spline* sp = e->get<Spline>();
    if (!sp || sp->profile != SplineProfile::River || !e->enabled || sp->points.size() < 2) continue;
    seen.push_back(id);
    WorldXf ex = sc.world(e.get());
    u64 key = hashCombine((u64)(ex.pos.x * 1000) ^ (u64)(ex.pos.z * 1000), (u64)(ex.pos.y * 1000));
    key = hashCombine(key, (u64)(sp->width * 1000) + (u64)(sp->depth * 7919) + (u64)(sp->heightOffset * 100003) + (u64)sp->drape);
    for (auto& p : sp->points) key = hashCombine(key, hashCombine((u64)(i64)(p.pos.x * 1000), hashCombine((u64)(i64)(p.pos.y * 1000), (u64)(i64)(p.pos.z * 1000) ^ (u64)(p.width * 1000))));
    River& r = st.rivers[id];
    r.speed = sp->flowSpeed;
    r.depth = std::max(0.2f, sp->depth) + 0.3f;
    if (r.key == key) continue;
    r.key = key;
    r.entity = id;
    r.s.clear();
    r.falls.clear();
    r.lo = dvec3(1e300), r.hi = dvec3(-1e300);
    std::vector<SplineSample> b;
    sp->bake(b, std::max(0.5f, sp->resolution));
    const Entity* te = nullptr;
    for (const Entity* p = e.get(); p; p = sc.get(p->parent))
      if (p->get<Terrain>()) { te = p; break; }
    const Terrain* ter = te ? te->get<Terrain>() : nullptr;
    WorldXf fx = te ? sc.world(te) : WorldXf{};
    r.frame = te ? te->id : 0;
    for (auto& x : b) {
      RiverS s;
      dvec3 wpos = ex.toWorld(x.pos);
      dvec3 l = fx.toLocal(wpos);
      dvec3 up = ter && ter->rt ? ter->rt->upAt(l) : dvec3(0, 1, 0);
      if (sp->drape && ter && ter->rt) l = ter->rt->groundBelow(l);
      l += up * (double)sp->heightOffset;
      s.pos = fx.toWorld(l);
      s.up = fx.rot * up;
      s.tan = glm::normalize(ex.rot * x.tangent);
      s.right = glm::normalize(glm::cross(s.tan, s.up));
      s.half = sp->width * x.width * 0.5f;
      s.dist = x.dist;
      r.s.push_back(s);
      r.lo = glm::min(r.lo, s.pos - dvec3(s.half + r.depth));
      r.hi = glm::max(r.hi, s.pos + dvec3(s.half + r.depth));
    }
    // waterfalls: a steep drop over a short run (lip sample)
    for (size_t i = 1; i + 1 < r.s.size(); i++) {
      dvec3 d = r.s[i + 1].pos - r.s[i].pos;
      double drop = -glm::dot(d, r.s[i].up), run = glm::length(d - r.s[i].up * glm::dot(d, r.s[i].up));
      if (drop > 0.8 && drop > run * 0.9 && (r.falls.empty() || (int)i > r.falls.back() + 3)) r.falls.push_back((int)i);
    }
  }
  for (auto it = st.rivers.begin(); it != st.rivers.end();)
    it = std::find(seen.begin(), seen.end(), it->first) == seen.end() ? st.rivers.erase(it) : std::next(it);
}

bool riverAt(const River& r, dvec3 p, WaterQuery& q) {
  if (p.x < r.lo.x || p.y < r.lo.y || p.z < r.lo.z || p.x > r.hi.x || p.y > r.hi.y || p.z > r.hi.z) return false;
  double best = 1e300;
  int bi = -1;
  double bt = 0;
  for (size_t i = 0; i + 1 < r.s.size(); i++) {
    const RiverS &a = r.s[i], &b = r.s[i + 1];
    dvec3 ab = b.pos - a.pos;
    double L2 = glm::dot(ab, ab);
    double t = L2 > 1e-12 ? std::clamp(glm::dot(p - a.pos, ab) / L2, 0.0, 1.0) : 0;
    dvec3 c = a.pos + ab * t;
    dvec3 d = p - c;
    double side = std::abs(glm::dot(d, a.right));
    double half = glm::mix((double)a.half, (double)b.half, t);
    if (side > half) continue;
    double vert = glm::dot(d, a.up);
    if (vert > 3 || vert < -r.depth - 1) continue;
    double dd = side + std::abs(vert) * 0.5;
    if (dd < best) best = dd, bi = (int)i, bt = t;
  }
  if (bi < 0) return false;
  const RiverS &a = r.s[bi], &b = r.s[bi + 1];
  dvec3 c = glm::mix(a.pos, b.pos, bt);
  dvec3 up = glm::normalize(glm::mix(a.up, b.up, bt));
  dvec3 d = p - c;
  dvec3 surf = p - up * glm::dot(d, up);
  // along the channel: the surface follows the samples (a straight line between them)
  q = WaterQuery{};
  q.depth = glm::dot(surf - p, up);
  q.inWater = q.depth > 0;
  q.surface = surf;
  q.up = up;
  dvec3 tan = glm::normalize(b.pos - a.pos);
  // across: slower near the banks (a parabolic profile)
  double side = glm::dot(d, a.right) / std::max(0.1, glm::mix((double)a.half, (double)b.half, bt));
  double prof = std::max(0.25, 1.0 - side * side * 0.6);
  q.flow = vec3(tan * ((double)r.speed * prof));
  bool fall = false;
  for (int fi : r.falls)
    if (std::abs(fi - bi) <= 1) fall = true;
  if (fall) q.flow += vec3(-up * 3.0);   // the fall pushes down
  q.density = 1000;
  q.drag = 1.0f;
  q.volume = r.entity;
  return true;
}

// spray at the foot of waterfalls while playing (entities made in play mode go away with Stop)
void updateMist(Scene& sc) {
  FState& st = F();
  for (auto& [id, r] : st.rivers) {
    if (!sc.playing) {
      r.mist.clear();
      continue;
    }
    if (r.mist.size() == r.falls.size()) continue;
    for (u32 m : r.mist) sc.destroy(m);
    r.mist.clear();
    for (int fi : r.falls) {
      size_t foot = std::min(r.s.size() - 1, (size_t)fi + 2);
      Entity* me = sc.create("Waterfall spray", r.frame);
      WorldXf fx = r.frame ? sc.world(r.frame) : WorldXf{};
      me->pos = fx.toLocal(r.s[foot].pos + r.s[foot].up * 0.3);
      me->rot = glm::inverse(fx.rot) * glm::rotation(dvec3(0, 1, 0), r.s[foot].up);
      ParticleEmitter* pe = sc.add<ParticleEmitter>(me);
      vfxApplyPreset(*pe, "steam");
      pe->rate = 60 + r.s[fi].half * 20;
      pe->shape = EmitShape::Circle;
      pe->radius = r.s[fi].half;
      pe->speedMin = 1, pe->speedMax = 3.5f;
      pe->spread = 0.6f;
      pe->drag = 1.2f;
      pe->windInfluence = 1;
      pe->gravityScale = -0.05f;
      pe->colorA = pe->colorB = vec3(0.85f, 0.9f, 0.95f);
      pe->lit = true;
      pe->lifeMin = 1.5f, pe->lifeMax = 3;
      pe->sizeMin = 0.6f, pe->sizeMax = 1.4f;
      r.mist.push_back(me->id);
    }
  }
}
}  // namespace

// ---- per frame -----------------------------------------------------------------------------------------------------------
void fluidUpdate(Scene& sc, const Snap& s, double dt) {
  FState& st = F();
  updateRivers(sc);
  updateMist(sc);
  {
    std::lock_guard<std::mutex> l(st.mu);
    for (auto& bd : st.beds)
      for (auto& sm : st.sims)
        if (sm.get() == bd.sim) {
          sm->b = std::move(bd.b);
          sm->bedReady = true;
          sm->building = false;
          sm->edits = bd.edits;
        }
    st.beds.clear();
  }
  double t0 = nowSeconds();
  for (auto& smp : st.sims) {
    Sim& sm = *smp;
    const WorldSnap* w = worldFor(s, sm.world);
    if (!w) continue;
    // the terrain changed: re-measure the bed round the new edits
    int edits = w->field.edits ? (int)w->field.edits->last : 0;
    if (sm.bedReady && !sm.building && edits != sm.edits) {
      std::vector<int> cells;
      const EditList& list = *w->field.edits;
      double half = (GN - 1) * 0.5 * GL;
      // edits this bed never saw were baked away meanwhile, or another log replaced this one: re-measure everything
      bool all = sm.edits < (int)list.first || edits < sm.edits;
      if (all)
        for (int c = 0; c < GN * GN; c++) cells.push_back(c);
      for (u64 k = all ? list.last : (u64)std::max(0, sm.edits); k < list.last; k++) {
        const SdfEdit& e = list.at(k);
        dvec3 d = e.center - sm.o;
        double cx = (glm::dot(d, sm.E) + half) / GL, cz = (glm::dot(d, sm.N) + half) / GL, r = e.reach() / GL + 1;
        for (int j = std::max(0, (int)(cz - r)); j <= std::min(GN - 1, (int)(cz + r)); j++)
          for (int i = std::max(0, (int)(cx - r)); i <= std::min(GN - 1, (int)(cx + r)); i++) cells.push_back(j * GN + i);
      }
      std::sort(cells.begin(), cells.end());
      cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
      if (cells.empty()) sm.edits = edits;
      else startBed(sm, *w, cells);
    }
    if (!sm.bedReady) continue;
    // sources, rain, soaking in
    float rain = 0;
    {
      AirField f = fieldAt(s, w->xf.toWorld(sm.o + sm.U * 2.0), false);
      rain = f.rain * 0.00015f;   // ~9 mm a minute in heavy rain (play-scaled)
    }
    if (!sm.active() && rain <= 0) continue;
    double half = (GN - 1) * 0.5 * GL;
    sm.acc = std::min(sm.acc + dt, 0.1);
    const double h = 1.0 / 60.0;
    while (sm.acc >= h) {
      sm.acc -= h;
      for (auto& [pt, rate] : sm.sources) {
        dvec3 d = pt - sm.o;
        int i = (int)std::lround((glm::dot(d, sm.E) + half) / GL), j = (int)std::lround((glm::dot(d, sm.N) + half) / GL);
        if (i >= 1 && j >= 1 && i < GN - 1 && j < GN - 1)
          for (int dj = -1; dj <= 1; dj++)
            for (int di = -1; di <= 1; di++) sm.d[(j + dj) * GN + i + di] += rate * (float)h / (9 * GL * GL);
      }
      stepSim(sm, (float)h, rain, 0.000004f);
      st.steps++;
    }
    uploadField(sm, *w);
  }
  st.stepMs = st.stepMs * 0.9 + (nowSeconds() - t0) * 1000 * 0.1;
  // bodies in rivers and poured water (play mode): buoyancy and drag toward the current
  if (sc.playing && dt > 0 && physics().ready()) {
    Physics& P = physics();
    WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
    dquat toF = glm::inverse(fx.rot);
    for (auto& [id, e] : sc.entities()) {
      RigidBody* rb = e->get<RigidBody>();
      if (!rb || rb->motion != Motion::Dynamic || rb->body == NO_BODY || rb->isSensor) continue;
      dvec3 p;
      dquat q;
      if (!P.transform(rb->body, p, q)) continue;
      WaterQuery wq;
      if (!fluidWaterAt(sc, fx.toWorld(p), wq) || wq.depth < -1.5) continue;
      P.buoyancy(rb->body, fx.toLocal(wq.surface), vec3(toF * wq.up), wq.density, vec3(toF * dvec3(wq.flow)), (float)dt, 0.5f * wq.drag, 0.05f);
    }
  }
}

}  // namespace envi

using namespace envi;

// kit::waterAt's hook (kit_water.cpp): rivers and poured water
bool fluidWaterAt(const Scene&, dvec3 p, WaterQuery& q) {
  FState& st = F();
  bool any = false;
  for (auto& [id, r] : st.rivers) {
    WaterQuery rq;
    if (riverAt(r, p, rq) && (!any || rq.depth > q.depth)) q = rq, any = true;
  }
  auto s = snapshot();
  if (const WorldSnap* w = worldOf(*s, p)) {
    dvec3 l = w->xf.toLocal(p);
    if (Sim* sm = simAt(*w, l)) {
      float bed, depth;
      vec2 vel;
      if (simSample(*sm, l, bed, depth, vel) && depth > 0.003f) {
        double hgt = glm::dot(l - sm->o, sm->U);
        double surf = bed + depth;
        if (hgt > bed - 0.6 && (!any || surf - hgt > q.depth)) {
          q = WaterQuery{};
          q.depth = surf - hgt;
          q.inWater = q.depth > 0;
          dvec3 sl = l + sm->U * (surf - hgt);
          q.surface = w->xf.toWorld(sl);
          q.up = w->xf.rot * sm->U;
          q.flow = vec3(w->xf.rot * (sm->E * (double)vel.x + sm->N * (double)vel.y));
          q.density = 1000;
          q.drag = 1.2f;
          q.volume = 0x7f000000u | sm->world;
          any = true;
        }
      }
    }
  }
  return any;
}

void env::pourWater(dvec3 p, float m3, float radius) {
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, p);
  if (!w || !w->field.gen) return;
  dvec3 l = w->xf.toLocal(p);
  FState& st = F();
  Sim* sm = simAt(*w, l);
  if (!sm) {   // a new grid centred here (or replace the oldest idle one)
    if (st.sims.size() >= 4) {
      auto it = std::find_if(st.sims.begin(), st.sims.end(), [](auto& x) { return !x->active() && !x->building; });
      if (it == st.sims.end()) return;
      if ((*it)->field) waterFieldDestroy((*it)->field);
      st.sims.erase(it);
    }
    auto n = std::make_unique<Sim>();
    n->world = w->entity;
    dvec3 E, N, U;
    basis(*w, l, E, N, U);
    dvec3 o = w->flat ? dvec3(std::round(l.x / GL) * GL, 0, std::round(l.z / GL) * GL) : glm::normalize(l) * w->radius;
    n->o = o, n->E = E, n->N = N, n->U = U;
    size_t c = (size_t)GN * GN;
    n->d.assign(c, 0), n->fl.assign(c, 0), n->fr.assign(c, 0), n->ft.assign(c, 0), n->fb.assign(c, 0), n->vx.assign(c, 0), n->vz.assign(c, 0);
    sm = n.get();
    st.sims.push_back(std::move(n));
    startBed(*sm, *w, {});
  }
  // the water lands as a mound over `radius` (it spreads from there)
  double half = (GN - 1) * 0.5 * GL;
  dvec3 d = l - sm->o;
  double cx = (glm::dot(d, sm->E) + half) / GL, cz = (glm::dot(d, sm->N) + half) / GL;
  double r = std::max(0.5, (double)radius) / GL;
  std::vector<std::pair<int, float>> cells;
  float wsum = 0;
  for (int j = (int)(cz - r); j <= (int)(cz + r) + 1; j++)
    for (int i = (int)(cx - r); i <= (int)(cx + r) + 1; i++) {
      if (i < 0 || j < 0 || i >= GN || j >= GN) continue;
      double q = std::hypot(i - cx, j - cz) / r;
      if (q > 1) continue;
      float wgt = (float)(1 - q * q);
      cells.push_back({j * GN + i, wgt});
      wsum += wgt;
    }
  for (auto& [k, wgt] : cells) sm->d[k] += m3 * wgt / wsum / (GL * GL);
  sm->volume += m3;
}

json fluidStats() {
  FState& st = F();
  json sims = json::array();
  for (auto& s : st.sims) {
    float mx = 0;
    int wet = 0;
    for (float x : s->d) mx = std::max(mx, x), wet += x > 0.003f;
    sims.push_back({{"world", s->world}, {"bedReady", s->bedReady}, {"volumeM3", s->volume}, {"lostM3", s->lost}, {"maxDepth", mx}, {"wetCells", wet},
                    {"sources", s->sources.size()}, {"field", s->field}});
  }
  json rivers = json::array();
  for (auto& [id, r] : st.rivers) rivers.push_back({{"entity", id}, {"samples", r.s.size()}, {"flowSpeed", r.speed}, {"falls", r.falls.size()}, {"spray", r.mist.size()}});
  return json{{"sims", sims}, {"rivers", rivers}, {"stepMs", st.stepMs}, {"steps", st.steps}};
}

void registerFluids() {
  engine().addUpdateHook([](double dt) {
    KPROFILE("fluids");
    auto s = snapshot();
    fluidUpdate(engine().scene, *s, engine().scene.paused ? 0.0 : dt * engine().scene.timeScale);
  });
  engine().addShutdownHook([] {
    for (auto& s : F().sims)
      if (s->field) waterFieldDestroy(s->field);
    F().sims.clear();
  });
  auto lookPoint = [](const std::vector<std::string>& a, size_t at, dvec3& p) {
    if (a.size() >= at + 3) {
      p = dvec3(std::stod(a[at]), std::stod(a[at + 1]), std::stod(a[at + 2]));
      return true;
    }
    // where the camera looks: the terrain under its gaze
    Engine& en = engine();
    const Camera& cam = (en.mode == Mode::Game || en.playing()) && !en.players.empty() ? en.players[0].cam : en.editorCam;
    Scene& sc = en.scene;
    u32 f = sc.planetAt(cam.pos);
    const Entity* te = sc.get(f);
    const Terrain* t = te ? te->get<Terrain>() : nullptr;
    if (!t)
      for (auto& [id, e] : sc.entities())
        if (const Terrain* tt = e->get<Terrain>(); tt && tt->p.shape == TerrainShape::Plane) { t = tt, te = e.get(); break; }
    if (!t || !t->rt) return false;
    WorldXf xf = sc.world(te);
    dvec3 hit;
    dvec3 dir = cam.rot * dvec3(0, 0, -1);
    if (!t->rt->raycast(xf.toLocal(cam.pos), glm::inverse(xf.rot) * dir, 2000, hit)) return false;
    p = xf.toWorld(hit) + xf.rot * t->rt->upAt(hit) * 0.3;
    return true;
  };
  registerCommand("fluid.pour", "fluid.pour <m3> [radius m] [x y z]: pour water (where the camera looks): it runs downhill, pools, fills holes", [lookPoint](auto& a) {
    if (a.size() < 2) return json{{"error", "fluid.pour <m3> [radius] [x y z]"}};
    dvec3 p;
    if (!lookPoint(a, 3, p)) return json{{"error", "no ground in view"}};
    env::pourWater(p, std::stof(a[1]), a.size() > 2 ? std::stof(a[2]) : 1.0f);
    return json{{"ok", true}, {"at", {p.x, p.y, p.z}}};
  });
  registerCommand("fluid.source", "fluid.source <m3/s> [x y z] | off: a spring that keeps pouring (where the camera looks)", [lookPoint](auto& a) {
    if (a.size() < 2) return json{{"error", "fluid.source <m3/s> [x y z] | off"}};
    if (a[1] == "off") {
      for (auto& s : F().sims) s->sources.clear();
      return json{{"ok", true}};
    }
    dvec3 p;
    if (!lookPoint(a, 2, p)) return json{{"error", "no ground in view"}};
    env::pourWater(p, 0.001f, 0.5f);
    auto s = snapshot();
    if (const WorldSnap* w = worldOf(*s, p))
      if (Sim* sm = simAt(*w, w->xf.toLocal(p))) sm->sources.push_back({w->xf.toLocal(p), std::stof(a[1])});
    return json{{"ok", true}, {"at", {p.x, p.y, p.z}}};
  });
  registerCommand("fluid.clear", "fluid.clear: remove all poured water", [](auto&) {
    for (auto& s : F().sims)
      if (s->field) waterFieldDestroy(s->field);
    F().sims.clear();
    return json{{"ok", true}};
  });
  registerCommand("fluid.stats", "fluid.stats: shallow-water grids (volume, depth, wet cells) and rivers (flow, waterfalls)", [](auto&) { return fluidStats(); });
}

}  // namespace kosmos
