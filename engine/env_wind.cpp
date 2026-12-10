// env_wind.cpp: the ground's hand in the wind (environment.h), and the wind as a 3D texture for shaders.
//
// Wind maps: round every viewer, a 96 x 96 grid of 6 m cells (576 m) in the ground's tangent plane, built on a job from
// the terrain generator plus the boxes of buildings and props (voxel grids, models): per cell the ground height, how far
// it stands above or below its 60 m surroundings (crests, valleys), the valley's axis, and for 8 directions the highest
// obstacle within 72 m that way. shapeWind() then calms and gusts the lee of hills, cliffs and buildings (fading above the
// obstacle's height), speeds the flow over crests and turns it along valleys. Maps rebuild when the viewer wanders off
// or the terrain is edited.
//
// The GPU wind box: round every view, 32 x 12 x 32 texels (6 m x 5 m x 6 m) of the mean field (prevailing + systems +
// zones + terrain + profile), in the ground's east/north/up axes, refreshed on a job four times a second. Shaders add the
// same gusts and flutter as env::windAt (the value noise in shaders/env_wind.glsl is the C++ one) and the local sources
// (uniforms), so GPU foliage and particles and CPU cloth and hair move together.
#include <algorithm>

#include "terrain_edits.h"
#include "env_internal.h"
#include "graphics.h"
#include "render_impl.h"

namespace kosmos {
namespace envi {

bool WindMap::sample(dvec3 l, WindCell& out) const {
  dvec3 d = l - o;
  double x = glm::dot(d, E) / cell + n * 0.5 - 0.5, y = glm::dot(d, N) / cell + n * 0.5 - 0.5;
  if (x < 0 || y < 0 || x > n - 1.001 || y > n - 1.001) return false;
  int i = (int)x, j = (int)y;
  float fx = (float)(x - i), fy = (float)(y - j);
  const WindCell& a = cells[j * n + i];
  const WindCell& b = cells[j * n + i + 1];
  const WindCell& c = cells[(j + 1) * n + i];
  const WindCell& e = cells[(j + 1) * n + i + 1];
  auto L = [&](float A, float B, float C, float D) { return glm::mix(glm::mix(A, B, fx), glm::mix(C, D, fx), fy); };
  out.h = L(a.h, b.h, c.h, e.h);
  out.rel = L(a.rel, b.rel, c.rel, e.rel);
  out.valley = L(a.valley, b.valley, c.valley, e.valley);
  // the nearest cell's axis (axes flip sign freely)
  const WindCell& nn = fx < 0.5f ? (fy < 0.5f ? a : c) : (fy < 0.5f ? b : e);
  out.axis = nn.axis;
  for (int k = 0; k < 8; k++) out.up8[k] = L(a.up8[k], b.up8[k], c.up8[k], e.up8[k]);
  return true;
}

vec2 shapeWind(const WindMap*, const WindCell* c, vec2 w, float z, float strength, float* gustAdd) {
  float sp = glm::length(w);
  if (sp < 1e-4f || !c || strength <= 0) return w;
  strength = std::min(strength, 2.0f);
  // lee: the highest obstacle upwind (8 directions, interpolated)
  float up = std::atan2(-w.y, -w.x);   // where it comes from
  float f = up / (float)(TAU / 8);
  if (f < 0) f += 8;
  int k0 = (int)f % 8, k1 = (k0 + 1) % 8;
  float H = glm::mix(c->up8[k0], c->up8[k1], f - std::floor(f));
  float s = std::clamp(H / 10.0f, 0.0f, 1.0f) * (1.0f - smooth01(0.5f * H, 1.7f * H + 1.0f, z)) * std::min(strength, 1.3f);
  float factor = 1.0f - 0.7f * std::min(s, 1.0f);
  if (gustAdd) *gustAdd += 0.5f * s;
  // crests: faster
  if (c->rel > 0) factor *= 1.0f + 0.35f * smooth01(0, 25, c->rel) * (1.0f - smooth01(10, 60, z)) * strength;
  // valleys: the flow turns along the axis (keeping its sense); across it, calm
  float cv = std::clamp(c->valley, 0.0f, 1.0f) * (1.0f - smooth01(5, 40, z)) * std::min(strength, 1.0f);
  if (cv > 0) {
    vec2 ax = c->axis;
    vec2 along = ax * glm::dot(w, ax) * 1.25f;
    w = glm::mix(w, along, cv);
  }
  return w * factor;
}

namespace {
constexpr int MAP_N = 96;
constexpr double MAP_CELL = 6;

struct Obstacle { dvec3 lo, hi; };   // frame-local AABB

struct MapState {
  std::shared_ptr<const WindMap> map;
  double lastUsed = 0;
  bool building = false;
  dvec3 want{0};
};
struct WorldMaps { std::vector<MapState> maps; };
struct WState {
  std::unordered_map<u32, WorldMaps> worlds;
  std::mutex mu;
  std::vector<std::pair<u32, std::shared_ptr<WindMap>>> done;
  int built = 0;
  double lastBuildMs = 0;
};
WState& WS() {
  static WState s;
  return s;
}

void buildMap(WindMap& m, const TerrainField& f, bool flat, double radius, const std::vector<Obstacle>& obs) {
  int n = m.n;
  m.cells.assign((size_t)n * n, WindCell{});
  std::vector<float> h((size_t)n * n, 0);
  double half = n * 0.5 - 0.5;
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++) {
      dvec3 p = m.o + m.E * ((i - half) * m.cell) + m.N * ((j - half) * m.cell);
      float hh = 0;
      if (f.gen) {
        dvec3 q = flat ? dvec3(p.x, 0, p.z) : glm::normalize(p) * radius;
        hh = f.gen->heightAt(q);
      }
      h[j * n + i] = hh;
    }
  // buildings and props: their tops (in the same "height above the base surface")
  for (const Obstacle& b : obs) {
    dvec3 c = (b.lo + b.hi) * 0.5;
    dvec3 d = c - m.o;
    double cx = glm::dot(d, m.E) / m.cell + half, cy = glm::dot(d, m.N) / m.cell + half;
    double ext = std::max(b.hi.x - b.lo.x, b.hi.z - b.lo.z) * 0.5 / m.cell;
    if (!flat) ext = glm::length(b.hi - b.lo) * 0.35 / m.cell;
    double top = flat ? b.hi.y : glm::length(c) + glm::length(b.hi - b.lo) * 0.4 - radius;
    int i0 = std::max(0, (int)std::floor(cx - ext)), i1 = std::min(n - 1, (int)std::ceil(cx + ext));
    int j0 = std::max(0, (int)std::floor(cy - ext)), j1 = std::min(n - 1, (int)std::ceil(cy + ext));
    for (int j = j0; j <= j1; j++)
      for (int i = i0; i <= i1; i++) h[j * n + i] = std::max(h[j * n + i], (float)top);
  }
  // surroundings: a 60 m box mean (separable), and a lightly smoothed field for curvature
  auto blur = [&](const std::vector<float>& src, int r) {
    std::vector<float> tmp(src.size()), out(src.size());
    for (int j = 0; j < n; j++)
      for (int i = 0; i < n; i++) {
        float s = 0;
        int c = 0;
        for (int k = std::max(0, i - r); k <= std::min(n - 1, i + r); k++) s += src[j * n + k], c++;
        tmp[j * n + i] = s / c;
      }
    for (int j = 0; j < n; j++)
      for (int i = 0; i < n; i++) {
        float s = 0;
        int c = 0;
        for (int k = std::max(0, j - r); k <= std::min(n - 1, j + r); k++) s += tmp[k * n + i], c++;
        out[j * n + i] = s / c;
      }
    return out;
  };
  std::vector<float> mean = blur(h, 10), sm = blur(h, 2);
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++) {
      WindCell& c = m.cells[j * n + i];
      c.h = h[j * n + i];
      c.rel = c.h - mean[j * n + i];
      // valley: below its surroundings, and curved across one axis much more than along the other
      auto H = [&](int x, int y) { return sm[std::clamp(y, 0, n - 1) * n + std::clamp(x, 0, n - 1)]; };
      int s = 3;
      float hxx = (H(i + s, j) - 2 * H(i, j) + H(i - s, j)), hyy = (H(i, j + s) - 2 * H(i, j) + H(i, j - s));
      float hxy = (H(i + s, j + s) - H(i + s, j - s) - H(i - s, j + s) + H(i - s, j - s)) * 0.25f;
      float tr = hxx + hyy, det = hxx * hyy - hxy * hxy;
      float disc = std::sqrt(std::max(0.0f, tr * tr * 0.25f - det));
      float l1 = tr * 0.5f + disc, l2 = tr * 0.5f - disc;   // l1 >= l2
      // the axis: the direction of the smaller-magnitude curvature
      float lmin = std::abs(l1) < std::abs(l2) ? l1 : l2, lmax = std::abs(l1) < std::abs(l2) ? l2 : l1;
      vec2 ax = std::abs(hxy) > 1e-6f ? glm::normalize(vec2(lmin - hyy, hxy)) : (std::abs(hxx) < std::abs(hyy) ? vec2(1, 0) : vec2(0, 1));
      float aniso = (std::abs(lmax) - std::abs(lmin)) / (std::abs(lmax) + std::abs(lmin) + 1e-4f);
      c.axis = ax;
      c.valley = std::clamp(-c.rel / 12.0f, 0.0f, 1.0f) * aniso * (lmax > 0 ? 1.0f : 0.3f);
      // the highest obstacle within 72 m, each way
      for (int k = 0; k < 8; k++) {
        double a = k * TAU / 8;
        double dx = std::cos(a), dy = std::sin(a);
        float best = 0;
        for (int st = 1; st <= 12; st++) {
          double d = st * 6.0;
          int x = (int)std::lround(i + dx * d / m.cell), y = (int)std::lround(j + dy * d / m.cell);
          if (x < 0 || y < 0 || x >= n || y >= n) break;
          float rise = (h[y * n + x] - c.h) * (float)(1.0 - d / 90.0);
          best = std::max(best, rise);
        }
        c.up8[k] = best;
      }
    }
}

std::vector<Obstacle> gatherObstacles(const Scene& sc, const WorldSnap& w, dvec3 centre, double reach) {
  std::vector<Obstacle> out;
  dquat inv = glm::inverse(w.xf.rot);
  auto addBox = [&](const WorldXf& xf, vec3 s, dvec3 lo, dvec3 hi) {
    dvec3 mn(1e300), mx(-1e300);
    for (int k = 0; k < 8; k++) {
      dvec3 c((k & 1) ? hi.x : lo.x, (k & 2) ? hi.y : lo.y, (k & 4) ? hi.z : lo.z);
      dvec3 wp = xf.toWorld(c * dvec3(s));
      dvec3 l = inv * (wp - w.xf.pos);
      mn = glm::min(mn, l), mx = glm::max(mx, l);
    }
    if (glm::distance((mn + mx) * 0.5, centre) > reach) return;
    if (glm::length(mx - mn) < 1.5 || glm::length(mx - mn) > 400) return;   // pebbles and whole islands don't shelter
    out.push_back({mn, mx});
  };
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (const Grid* g = e->get<Grid>(); g && g->physicsMode != GridPhysics::Dynamic) {
      ivec3 mn, mx;
      g->grid.tightBounds(mn, mx);
      if (mx.x < mn.x) continue;
      addBox(sc.world(e.get()), e->scale, dvec3(mn) * (double)g->voxelSize, dvec3(mx + 1) * (double)g->voxelSize);
    } else if (const MeshRenderer* mr = e->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready()) {
      const RigidBody* rb = e->get<RigidBody>();
      if (rb && rb->motion == Motion::Dynamic) continue;
      if (e->get<Animator>()) continue;   // characters and creatures move
      addBox(sc.world(e.get()), e->scale, dvec3(mr->ref->bmin), dvec3(mr->ref->bmax));
    }
  }
  return out;
}
}  // namespace

void windMapsUpdate(const Scene& sc, Snap& s, const std::vector<std::pair<u32, dvec3>>& viewers) {
  WState& st = WS();
  double now = nowSeconds();
  {
    std::lock_guard<std::mutex> l(st.mu);
    for (auto& [wid, m] : st.done) {
      auto& wm = st.worlds[wid];
      bool placed = false;
      for (auto& ms : wm.maps)
        if (ms.building && glm::distance(ms.want, m->o) < 1) {
          ms.map = m, ms.building = false, ms.lastUsed = now, placed = true;
          break;
        }
      if (!placed) wm.maps.push_back({m, now, false, m->o});
    }
    st.done.clear();
  }
  for (WorldSnap& w : s.worlds) {
    if (!w.air) continue;
    auto& wm = st.worlds[w.entity];
    int edits = w.field.edits ? (int)w.field.edits->last : 0;   // (the edit sequence: baking removes old edits from the list)
    for (auto& [vid, vp] : viewers) {
      if (vid != w.entity) continue;
      dvec3 l = w.xf.toLocal(vp);
      if (std::abs(altitudeOf(w, l) - w.seaLevel) > 1500) continue;   // high in the sky: no ground effects
      MapState* use = nullptr;
      for (auto& ms : wm.maps) {
        if (!ms.map) continue;
        dvec3 d = l - ms.map->o;
        double half = ms.map->n * ms.map->cell * 0.5;
        if (std::abs(glm::dot(d, ms.map->E)) < half * 0.6 && std::abs(glm::dot(d, ms.map->N)) < half * 0.6) { use = &ms; break; }
      }
      if (use) use->lastUsed = now;
      bool stale = use && use->map->edits != edits;
      bool pending = std::any_of(wm.maps.begin(), wm.maps.end(), [&](const MapState& m) {
        return m.building && glm::distance(m.want, l) < MAP_N * MAP_CELL * 0.3;
      });
      if ((use && !stale) || pending) continue;
      // a new map centred here (snapped), built on a job
      auto map = std::make_shared<WindMap>();
      map->world = w.entity;
      map->n = MAP_N, map->cell = MAP_CELL;
      map->edits = edits;
      dvec3 E, N, U;
      basis(w, l, E, N, U);
      dvec3 o = l;
      if (w.flat) o = dvec3(std::round(l.x / 48) * 48, 0, std::round(l.z / 48) * 48);
      else o = glm::normalize(dvec3(std::round(l.x / 48) * 48, std::round(l.y / 48) * 48, std::round(l.z / 48) * 48)) * w.radius;
      basis(w, o, E, N, U);
      map->o = o, map->E = E, map->N = N, map->U = U;
      std::vector<Obstacle> obs = gatherObstacles(sc, w, o, MAP_N * MAP_CELL);
      TerrainField f = w.field;
      bool flat = w.flat;
      double radius = w.radius;
      u32 wid = w.entity;
      if (use && stale) use->building = true, use->want = o;
      else wm.maps.push_back({nullptr, now, true, o});
      jobs().submit([map, f, flat, radius, obs, wid] {
        double t0 = nowSeconds();
        buildMap(*map, f, flat, radius, obs);
        WState& st = WS();
        std::lock_guard<std::mutex> l(st.mu);
        st.done.push_back({wid, map});
        st.built++;
        st.lastBuildMs = (nowSeconds() - t0) * 1000;
      }, 1);
    }
    // forget maps nobody stood in for a while (keep 4 at most)
    std::erase_if(wm.maps, [&](const MapState& m) { return !m.building && now - m.lastUsed > 20; });
    while (wm.maps.size() > 4) {
      auto it = std::min_element(wm.maps.begin(), wm.maps.end(), [](auto& a, auto& b) { return a.lastUsed < b.lastUsed; });
      if (it->building) break;
      wm.maps.erase(it);
    }
    for (auto& ms : wm.maps)
      if (ms.map) w.maps.push_back(ms.map);
  }
}

// ---- the GPU wind box -----------------------------------------------------------------------------------------------------
namespace {
constexpr int BX = 32, BY = 12, BZ = 32;
constexpr float BCELL = 6, BCELLY = 5;

struct Box {
  GLuint tex = 0;
  u32 world = 0;
  dvec3 o{0}, E{1, 0, 0}, N{0, 0, 1}, U{0, 1, 0};   // the box's corner and axes, frame-local
  double builtAt = -1, usedAt = 0;
  bool ready = false, building = false;
  std::shared_ptr<std::vector<u16>> pending;        // RGBA16F texels waiting for upload (job -> main thread)
  dvec3 wantO{0}, wantE{1, 0, 0}, wantN{0, 0, 1}, wantU{0, 1, 0};   // the box being built (main thread)
  u32 wantWorld = 0;
};
struct GState {
  Box boxes[4];
  std::mutex mu;
  int uploads = 0;
  double lastFillMs = 0;
};
GState& GS() {
  static GState s;
  return s;
}

u16 toHalf(float f) {
  u32 x;
  memcpy(&x, &f, 4);
  u32 sign = (x >> 16) & 0x8000;
  int e = (int)((x >> 23) & 0xff) - 127 + 15;
  u32 m = x & 0x7fffff;
  if (e <= 0) return (u16)sign;
  if (e >= 31) return (u16)(sign | 0x7c00);
  return (u16)(sign | (e << 10) | (m >> 13));
}
}  // namespace

void windGpuShutdown() {
  GState& g = GS();
  if (!engine().server)
    for (Box& b : g.boxes)
      if (b.tex) glDeleteTextures(1, &b.tex), b.tex = 0;
}

// env.gpucheck: the GPU's wind (env_wind.glsl) at points round the camera against env::windAt
json windGpuCheck(int n, double spread) {
  static Shader probe("env_probe");
  if (engine().server) return json{{"error", "no GPU"}};
  if (!probe.prog) {
    std::string log;
    if (!compileShader(probe, log)) return json{{"error", log}};
  }
  Engine& en = engine();
  const Camera& cam = (en.mode == Mode::Game || en.playing()) && !en.players.empty() ? en.players[0].cam : en.editorCam;
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, cam.pos);
  if (!w) return json{{"error", "no world here"}};
  dvec3 camL = w->xf.toLocal(cam.pos), E, N, U;
  basis(*w, camL, E, N, U);
  Rng r(7);
  std::vector<vec4> pts;
  std::vector<dvec3> world;
  for (int i = 0; i < n; i++) {
    dvec3 l = camL + E * r.range(-spread, spread) + N * r.range(-spread, spread);
    double gh = groundHeight(*w, l);
    l += U * (gh + r.range(0.5, 12.0) - altitudeOf(*w, l));
    dvec3 wp = w->xf.toWorld(l);
    world.push_back(wp);
    pts.push_back(vec4(vec3(wp - cam.pos), 0));
  }
  GLuint buf[2];
  glCreateBuffers(2, buf);
  glNamedBufferStorage(buf[0], pts.size() * sizeof(vec4), pts.data(), 0);
  glNamedBufferStorage(buf[1], pts.size() * sizeof(vec4), nullptr, GL_MAP_READ_BIT);
  glUseProgram(probe.prog);
  env::bindWind(probe, cam);
  probe.set("uCount", n);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buf[0]);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, buf[1]);
  glDispatchCompute((n + 63) / 64, 1, 1);
  glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
  std::vector<vec4> out(n);
  glGetNamedBufferSubData(buf[1], 0, n * sizeof(vec4), out.data());
  glDeleteBuffers(2, buf);
  // compare: speed, direction, and the gust part (wind - mean) that makes foliage and particles move together
  double sumErr = 0, sumSpeed = 0, maxErr = 0, sumCos = 0, sumGustCos = 0;
  int gustN = 0;
  json sample = json::array();
  for (int i = 0; i < n; i++) {
    dvec3 cpu = env::windAt(world[i]), mean = env::windMeanAt(world[i]);
    dvec3 gpu = dvec3(vec3(out[i]));
    double e = glm::length(cpu - gpu);
    sumErr += e, maxErr = std::max(maxErr, e), sumSpeed += glm::length(cpu);
    if (glm::length(cpu) > 0.1 && glm::length(gpu) > 0.1) sumCos += glm::dot(glm::normalize(cpu), glm::normalize(gpu));
    dvec3 gc = cpu - mean, gg = gpu - mean;
    if (glm::length(gc) > 0.3 && glm::length(gg) > 0.3) sumGustCos += glm::dot(glm::normalize(gc), glm::normalize(gg)), gustN++;
    if (i < 6)
      sample.push_back({{"cpu", {std::round(cpu.x * 100) / 100, std::round(cpu.y * 100) / 100, std::round(cpu.z * 100) / 100}},
                        {"gpu", {std::round(gpu.x * 100) / 100, std::round(gpu.y * 100) / 100, std::round(gpu.z * 100) / 100}}});
  }
  return json{{"points", n}, {"meanSpeed", sumSpeed / n}, {"meanError", sumErr / n}, {"maxError", maxErr}, {"meanCosine", sumCos / n},
              {"gustCosine", gustN ? sumGustCos / gustN : 0}, {"gustPoints", gustN}, {"sample", sample}};
}

json windStats() {
  WState& st = WS();
  GState& g = GS();
  int maps = 0;
  for (auto& [id, wm] : st.worlds) maps += (int)wm.maps.size();
  int boxes = 0;
  for (Box& b : g.boxes) boxes += b.ready;
  return json{{"maps", maps}, {"mapsBuilt", st.built}, {"lastMapMs", st.lastBuildMs}, {"gpuBoxes", boxes}, {"boxUploads", g.uploads},
              {"lastBoxFillMs", g.lastFillMs}};
}

}  // namespace envi

using namespace envi;

void env::bindWind(Shader& sh, const Camera& cam, float dtBack) {
  if (!sh.prog) return;
  GState& g = GS();
  auto s = snapshot();
  const WorldSnap* w = worldOf(*s, cam.pos);
  double now = nowSeconds();
  if (!w || !w->air) {
    sh.set("uEnvOn", 0);
    return;
  }
  dvec3 camL = w->xf.toLocal(cam.pos);
  // the box for this camera: the one it is in, else rebuild the least used one here
  Box* box = nullptr;
  auto near = [&](u32 world, dvec3 o, dvec3 E, dvec3 N) {
    dvec3 c = o + E * (BX * BCELL * 0.5) + N * (BZ * BCELL * 0.5);
    return world == w->entity && std::abs(glm::dot(camL - c, E)) < BX * BCELL * 0.2 && std::abs(glm::dot(camL - c, N)) < BZ * BCELL * 0.2;
  };
  for (Box& b : g.boxes)
    if ((b.ready && near(b.world, b.o, b.E, b.N)) || (b.building && near(b.wantWorld, b.wantO, b.wantE, b.wantN))) { box = &b; break; }
  {
    std::lock_guard<std::mutex> l(g.mu);
    for (Box& b : g.boxes)
      if (b.pending && !engine().server) {
        if (!b.tex) {
          glCreateTextures(GL_TEXTURE_3D, 1, &b.tex);
          glTextureStorage3D(b.tex, 1, GL_RGBA16F, BX, BY, BZ);
          glTextureParameteri(b.tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
          glTextureParameteri(b.tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          for (GLenum e : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(b.tex, e, GL_CLAMP_TO_EDGE);
        }
        glTextureSubImage3D(b.tex, 0, 0, 0, 0, BX, BY, BZ, GL_RGBA, GL_HALF_FLOAT, b.pending->data());
        b.o = b.wantO, b.E = b.wantE, b.N = b.wantN, b.U = b.wantU, b.world = b.wantWorld;
        b.pending.reset();
        b.ready = true;
        b.building = false;
        g.uploads++;
      }
  }
  bool needNew = !box;
  if (box && !box->building && now - box->builtAt > 0.25) needNew = true;   // systems and zones move: refresh
  if (needNew) {
    Box* tgt = box;
    if (!tgt) {
      tgt = &g.boxes[0];
      for (Box& b : g.boxes)
        if (!b.building && (!b.ready || b.usedAt < tgt->usedAt || tgt->building)) tgt = &b;
    }
    if (!tgt->building) {
      tgt->building = true;
      tgt->builtAt = now;
      dvec3 E, N, U;
      basis(*w, camL, E, N, U);
      double gh = groundHeight(*w, camL);
      dvec3 ground = camL + U * (gh - (altitudeOf(*w, camL)));
      // snap the corner to the texel grid along E and N (no crawling)
      dvec3 c = ground - E * (BX * BCELL * 0.5) - N * (BZ * BCELL * 0.5) - U * 15.0;
      if (w->flat) c.x = std::floor(c.x / BCELL) * BCELL, c.z = std::floor(c.z / BCELL) * BCELL;
      auto snap = s;
      u32 wid = w->entity;
      Box* bp = tgt;
      tgt->wantO = c, tgt->wantE = E, tgt->wantN = N, tgt->wantU = U, tgt->wantWorld = wid;
      jobs().submit([snap, wid, c, E, N, U, bp] {
        double t0 = nowSeconds();
        const WorldSnap* ww = worldById(*snap, wid);
        auto data = std::make_shared<std::vector<u16>>((size_t)BX * BY * BZ * 4, 0);
        if (ww) {
          dmat3 toBox = glm::transpose(dmat3(E, N, U));
          dquat inv = glm::inverse(ww->xf.rot);
          for (int z = 0; z < BZ; z++)
            for (int x = 0; x < BX; x++) {
              // one column of air: the free stream and the ground once, then each height
              dvec3 base = c + E * ((x + 0.5) * BCELL) + N * ((z + 0.5) * BCELL);
              Column col = columnAt(*snap, *ww, base);
              double baseAlt = altitudeOf(*ww, base);
              for (int y = 0; y < BY; y++) {
                double alt = baseAlt + (y + 0.5) * BCELLY;
                float gust = 0;
                dvec3 ml = toBox * (inv * meanInColumn(col, (float)(alt - col.ground), &gust));
                size_t i = (((size_t)z * BY + y) * BX + x) * 4;
                (*data)[i] = toHalf((float)ml.x), (*data)[i + 1] = toHalf((float)ml.y), (*data)[i + 2] = toHalf((float)ml.z);
                (*data)[i + 3] = toHalf(gust);
              }
            }
        }
        GState& g = GS();
        std::lock_guard<std::mutex> l(g.mu);
        bp->pending = data;
        g.lastFillMs = (nowSeconds() - t0) * 1000;
      }, 2);
    }
  }
  if (box) box->usedAt = now;
  // uniforms
  AirField fc = fieldAt(*s, cam.pos, false);
  dvec3 E, N, U;
  basis(*w, camL, E, N, U);
  dvec3 upW = w->xf.rot * U;
  sh.set("uEnvFar", vec4(vec3(fc.mean), fc.gust));
  sh.set("uEnvUp", vec3(upW));
  bool useBox = box && box->ready && box->tex;
  sh.set("uEnvOn", useBox ? 2 : 1);
  if (useBox) {
    dmat3 boxW(w->xf.rot * box->E, w->xf.rot * box->U, w->xf.rot * box->N);   // box axes x = E, y = U, z = N (texture order)
    dmat3 toBox = glm::transpose(boxW);
    dvec3 cornerRel = w->xf.toWorld(box->o) - cam.pos;
    sh.set("uEnvToBox", mat3(toBox));
    sh.set("uEnvBoxMin", vec3(toBox * cornerRel));
    sh.set("uEnvBoxInv", vec3(1.0f / (BX * BCELL), 1.0f / (BY * BCELLY), 1.0f / (BZ * BCELL)));
    // texels hold (E, N, U) components; the shader turns them back with this (columns E, N, U in world space)
    sh.set("uEnvFromBox", mat3(dmat3(w->xf.rot * box->E, w->xf.rot * box->N, w->xf.rot * box->U)));
    glBindTextureUnit(30, box->tex);   // (unit 30: the wind; 24-29 are water's)
  }
  // gust noise origin: the camera in the noise frame (now, and dtBack ago for motion vectors)
  auto noiseAt = [&](double t, vec3& n1, vec3& n2, mat3& rot) {
    dmat3 M;
    dvec3 T;
    if (w->flat) {
      M = dmat3(1);
      T = -dvec3(w->steer.x * 0.75, 0, w->steer.y * 0.75) * t + dvec3(0, t * 0.6, 0);
    } else {
      M = dmat3(glm::mat3_cast(glm::angleAxis(-std::fmod(w->omega * 0.75 * t, TAU), dvec3(0, 1, 0))));
      T = dvec3(0, t * 0.6, 0);
    }
    dvec3 q = M * camL + T;
    auto wrap = [](dvec3 v, double L) {
      dvec3 c = v / L;
      for (int i = 0; i < 3; i++) c[i] -= std::floor(c[i] / 1024.0) * 1024.0;
      return vec3(c);
    };
    n1 = wrap(q, GUST_L);
    n2 = wrap(q + dvec3(0, t * 1.7, 0), FLUTTER_L);
    rot = mat3(M * glm::mat3_cast(glm::inverse(w->xf.rot)));
  };
  vec3 a, b;
  mat3 R;
  noiseAt(w->t, a, b, R);
  sh.set("uEnvNoiseRot", R);
  sh.set("uEnvNoise1", a);
  sh.set("uEnvNoise2", b);
  noiseAt(w->t - std::max(0.0f, dtBack), a, b, R);
  sh.set("uEnvNoisePrev1", a);
  sh.set("uEnvNoisePrev2", b);
  // local sources
  vec4 sp[8] = {}, sv[8] = {};
  int ns = 0;
  for (const SourceSnap& x : s->sources) {
    if (ns >= 8 || s->sceneTime < x.start) continue;
    double life = std::clamp((x.until - s->sceneTime) / std::max(1e-3, x.until - x.start), 0.0, 1.0);
    vec3 rel = vec3(x.pos - cam.pos);
    if (glm::length(rel) > 400 + x.radius) continue;
    vec3 dir = glm::dot(x.dir, x.dir) > 1e-12 ? vec3(glm::normalize(x.dir)) : vec3(0);
    sp[ns] = vec4(rel, x.radius);
    sv[ns] = vec4(dir, x.speed * (float)life);
    ns++;
  }
  sh.set("uEnvSrcN", ns);
  if (ns) {
    glProgramUniform4fv(sh.prog, sh.loc("uEnvSrc"), ns, &sp[0].x);
    glProgramUniform4fv(sh.prog, sh.loc("uEnvSrcV"), ns, &sv[0].x);
  }
}

}  // namespace kosmos
