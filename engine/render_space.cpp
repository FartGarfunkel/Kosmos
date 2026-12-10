// render_space.cpp: the sky beyond the air (render_lighting.h; shader space.glsl), drawn into the scene's empty sky
// before post.glsl (whose atmosphere then fades it by day):
//  - the real stars round the current system: Galaxy::starsNear within 160 ly on a worker job, the 3000 brightest by
//    apparent brightness (luminosity / distance^2) as points at their true directions, coloured by temperature: the
//    star you see is a star you can fly to (DokuQuest's GalaxyPoints, sky_bodies.cpp);
//  - a nebula / galaxy-band backdrop painted once per system into a 512^2 cubemap, one face per frame so a new system
//    never hitches (DokuQuest's space_backdrop.cpp + space_bake.glsl). Its colours come from the galaxy region, so
//    neighbouring stars look out on similar clouds; the band lies in the galaxy's disc (xz) and swells toward its core.
//  - far planets as painted globes (DokuQuest's sky bodies): each planet's picture is painted once from its own terrain
//    generator (seas, coasts, slopes, snow line, its palette) on worker jobs; below ~40 px across the globe replaces
//    the terrain chunks (render.cpp skips them), between 40 and 80 px the two cross-fade (dithered, TAA-smoothed),
//    and while a planet's octree has nothing loaded yet the globe stands in for it at any size: no empty planets.
// The old per-pixel hash stars in post.glsl stay as the faint uncountable ones.
#include <FastNoiseLite.h>

#include <algorithm>
#include <atomic>
#include <mutex>

#include "app.h"
#include "planet.h"
#include "render_lighting.h"
#include "space.h"
#include "vfx.h"

namespace kosmos {

// A planet's rings (polish B): banded annuli in its equatorial plane, seen from anywhere (from its surface they arc
// across the sky), lit by the sun, shadowed by the planet, and casting their own shadow band across its globe.
struct Rings : Component {
  static constexpr const char* TYPE = "Rings";
  const char* typeName() const override { return TYPE; }
  float inner = 1.35f;           // inner edge, in planet radii
  float outer = 2.3f;            // outer edge, in planet radii
  float opacity = 0.85f;
  vec3 color{0.84f, 0.77f, 0.66f};    // the bright outer bands
  vec3 color2{0.52f, 0.48f, 0.44f};   // the dusty inner ones
  int seed = 7;                  // the band pattern
};

namespace {

struct Backdrop {
  vec3 top, mid, bottom, neb0, neb1, neb2, bandN, bandCol, coreDir;
  float centre, freq, sparse, wisp, tendril, bright, fog, turb, distort, band;
  int seed;
  vec3 blobs[4];
  float blobR[4];
};

// a planet's painted picture (equirect, 512 x 256; rgb ground, a = sea), painted by jobs a band of rows each
struct GlobePaint {
  static constexpr int W = 512, H = 256, BANDS = 8;
  std::vector<u8> px = std::vector<u8>((size_t)W * H * 4);
  std::vector<u8> cloud = std::vector<u8>((size_t)W * H);   // the cloud shell's density (coverage applied when drawn)
  std::atomic<int> bandsDone{0};
};
struct Globe {
  GLuint tex = 0, cloudTex = 0;
  std::shared_ptr<GlobePaint> paint;
  u64 key = 0;
};
struct GlobeDraw {
  const PlanetDraw* pd;
  float alpha;
};

struct SpaceState {
  Shader bake{"space", "BAKE"}, backdrop{"space", "BACKDROP"}, stars{"space", "STARS"}, globe{"space", "GLOBE"}, rings{"space", "RINGS"};
  std::unordered_map<u64, Globe> globes;      // by planet entity
  std::vector<GlobeDraw> frameGlobes;         // this view's (filled during the terrain loop)
  u32 frame = 0;
  GLuint cube = 0, fbo[6] = {};
  int res = 512, nextFace = 6;
  u64 bakedFor = ~0ull, starsFor = ~0ull;
  bool cubeValid = false;
  Backdrop bd{};
  GLuint starBuf = 0;
  int starCount = 0;
  struct Pending {   // a stars job's result (shared: the job may outlive the renderer)
    std::mutex mu;
    std::vector<vec4> data;
    bool ready = false;
    u64 id = 0;
  };
  std::shared_ptr<Pending> pending = std::make_shared<Pending>();
  PassTimer tBake{"nebula backdrop bake (a face)"}, tSky{"space sky (backdrop + stars + globes)"}, tRings{"planet rings"};
};
SpaceState* gP = nullptr;

vec3 hsv(float h, float s, float v) {
  h = h - std::floor(h);
  vec3 k = glm::clamp(glm::abs(glm::mod(h * 6.0f + vec3(0, 4, 2), 6.0f) - 3.0f) - 1.0f, 0.0f, 1.0f);
  return v * glm::mix(vec3(1), k, s);
}

// the backdrop's look from the galaxy region (500 ly cells: neighbours share it) and the star itself
Backdrop backdropFor(const StarInfo& s) {
  Backdrop b{};
  dvec3 reg = glm::floor(s.posLy / 500.0);
  Rng r(hashCombine(hashCombine(hashCombine(0x6e6562756c61ULL, (u64)(i64)reg.x), (u64)(i64)reg.y), (u64)(i64)reg.z));
  float h = (float)r.uniform();
  b.neb0 = hsv(h, 0.55f, 0.9f);
  b.neb1 = hsv(h + 0.08f + 0.1f * (float)r.uniform(), 0.35f, 1.0f);
  b.neb2 = hsv(h - 0.12f - 0.1f * (float)r.uniform(), 0.7f, 0.55f);
  b.top = hsv(h + 0.5f, 0.4f, 0.035f);
  b.mid = hsv(h + 0.3f, 0.3f, 0.05f);
  b.bottom = hsv(h - 0.2f, 0.4f, 0.03f);
  b.centre = 6.0f;
  b.freq = 1.2f + 1.6f * (float)r.uniform();
  b.sparse = 0.45f + 0.3f * (float)r.uniform();
  b.wisp = (float)r.uniform();
  b.tendril = (float)r.uniform();
  b.bright = 0.6f + 0.6f * (float)r.uniform();
  b.fog = 0.3f + 0.5f * (float)r.uniform();
  b.turb = (float)r.uniform();
  b.distort = 0.05f + 0.15f * (float)r.uniform();
  b.seed = (int)(r.next() & 0x7fffffff);
  for (int i = 0; i < 4; i++) {
    double z = r.range(-1, 1), a = r.range(0, TAU), q = std::sqrt(1 - z * z);
    b.blobs[i] = vec3((float)(q * std::cos(a)), (float)z, (float)(q * std::sin(a)));
    b.blobR[i] = i < 2 ? (float)r.range(0.5, 1.1) : 0.0f;
  }
  b.bandN = vec3(0, 1, 0);   // the galaxy's disc is its xz plane
  b.bandCol = vec3(0.55f, 0.5f, 0.45f);
  dvec3 core = -s.posLy;
  b.coreDir = glm::length(core) > 1 ? vec3(glm::normalize(core)) : vec3(1, 0, 0);
  // seen from far above or below the disc, the band thins away
  b.band = (float)(1.0 - glm::smoothstep(300.0, 3000.0, std::abs(s.posLy.y)));
  return b;
}

// the system the camera is in (the home star for worlds that are not in one: flat worlds see its night sky)
bool currentStar(StarInfo& s) {
  Engine& en = engine();
  if (en.scene.starId && en.galaxy.star(en.scene.starId, s)) return true;
  static StarInfo home;
  static bool have = false;
  if (!have) home = en.galaxy.homeStar(), have = true;
  s = home;
  return true;
}

void startStarsJob(const StarInfo& sys) {
  Galaxy g = engine().galaxy;
  u64 id = sys.id;
  dvec3 pos = sys.posLy;
  std::shared_ptr<SpaceState::Pending> pend = gP->pending;
  jobs().submit([g, id, pos, pend] {
    auto all = g.starsNear(pos, 160.0, 1u << 30);
    struct S { float flux; const StarInfo* s; };
    std::vector<S> v;
    v.reserve(all.size());
    for (auto& s : all) {
      double d = glm::distance(s.posLy, pos);
      if (d < 0.5) continue;   // (the system's own star)
      v.push_back({(float)(s.luminosity / (d * d)), &s});
    }
    std::sort(v.begin(), v.end(), [](const S& a, const S& b) { return a.flux > b.flux; });
    if (v.size() > 3000) v.resize(3000);
    std::vector<vec4> out;
    out.reserve(v.size() * 2);
    for (auto& e : v) {
      // apparent brightness: Sirius-like (25 Lsun at 8.6 ly) ~2.5, a Sun at 30 ly ~0.06
      float b = std::clamp(2.5f * std::sqrt(e.flux / 0.34f), 0.0f, 8.0f);
      if (b < 0.015f) continue;
      vec3 dir = vec3(glm::normalize(e.s->posLy - pos));
      vec3 col = glm::mix(e.s->color, vec3(1), 0.4f);
      out.push_back(vec4(dir, b));
      out.push_back(vec4(col, 0));
    }
    std::lock_guard<std::mutex> lk(pend->mu);
    pend->data = std::move(out);
    pend->id = id;
    pend->ready = true;
  });
}

// paint a planet's picture from its generator: heights on the sphere, slopes from neighbouring heights, then the
// terrain shader's rules (voxel.glsl materialColor) in broad strokes: grass on gentle slopes, rock on steep ones, sand
// at the shore, snow over the snow line, the sea below sea level
void startPaint(Globe& g, const PlanetDraw& pd) {
  auto paint = std::make_shared<GlobePaint>();
  g.paint = paint;
  PlanetParams pp = pd.terrain->params();
  vec3 pal[5] = {pd.palette[0], pd.palette[1], pd.palette[2], pd.palette[3], pd.palette[4]};
  vec3 water = pd.waterColor;
  auto gen = std::make_shared<PlanetGen>(pp);
  for (int band = 0; band < GlobePaint::BANDS; band++)
    jobs().submit([paint, gen, pp, pal, water, band] {
      const int W = GlobePaint::W, H = GlobePaint::H, rows = H / GlobePaint::BANDS;
      FastNoiseLite cn((int)(pp.seed % 1000003ULL) + 4242);
      cn.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
      cn.SetFractalType(FastNoiseLite::FractalType_FBm);
      cn.SetFractalOctaves(5);
      cn.SetFrequency(1.0f);
      auto dirAt = [](double x, double y) {
        double lon = x / W * TAU, lat = PI * 0.5 - y / H * PI;
        return dvec3(std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon));
      };
      double step = TAU / W * pp.radius;
      for (int y = band * rows; y < (band + 1) * rows; y++)
        for (int x = 0; x < W; x++) {
          double xc = x + 0.5, yc = y + 0.5;
          float h = gen->height(dirAt(xc, yc));
          float hx = gen->height(dirAt(xc + 1, yc)), hy = gen->height(dirAt(xc, yc + 1));
          float slope = (float)(glm::length(vec2(hx - h, hy - h)) / step);   // rise over run
          float n = 0.5f + 0.5f * std::sin(h * 0.37f + (float)x * 0.11f) * std::cos((float)y * 0.13f);
          vec3 c;
          float sea = 0;
          if (pp.ocean && h < pp.seaLevel) {
            float depth = pp.seaLevel - h;
            c = glm::mix(water * 1.6f + vec3(0.03f, 0.05f, 0.05f), water * 0.7f, glm::smoothstep(0.0f, 25.0f, depth));
            sea = 1;
          } else {
            float up = 1.0f / std::sqrt(1.0f + slope * slope);   // cos of the slope
            vec3 rock = pal[2] * (0.85f + 0.3f * n);
            vec3 green = glm::mix(pal[1], pal[0], glm::smoothstep(0.78f, 0.9f, up));
            c = glm::mix(rock, green, glm::smoothstep(0.5f, 0.68f, up));
            if (pp.ocean && h < pp.seaLevel + 4.0f) c = glm::mix(c, pal[3], 0.8f);
            if (h > pp.snowLine) c = glm::mix(c, pal[4], glm::smoothstep(0.55f, 0.75f, up));
          }
          u8* o = &paint->px[((size_t)y * W + x) * 4];
          o[0] = (u8)std::clamp(c.x * 255.0f, 0.0f, 255.0f);
          o[1] = (u8)std::clamp(c.y * 255.0f, 0.0f, 255.0f);
          o[2] = (u8)std::clamp(c.z * 255.0f, 0.0f, 255.0f);
          o[3] = (u8)(sea * 255);
          // the cloud shell: banded by latitude (calm belts, stormy middles), swirled fbm (polish B)
          dvec3 d = dirAt(xc, yc);
          double lat = std::asin(std::clamp(d.y, -1.0, 1.0));
          dvec3 q = d * 3.0;
          q += dvec3(cn.GetNoise(q.x * 1.7, q.y * 1.7, q.z * 1.7), cn.GetNoise(q.y * 1.7 + 5, q.z * 1.7, q.x * 1.7),
                     cn.GetNoise(q.z * 1.7, q.x * 1.7 + 9, q.y * 1.7)) * 0.45;
          float cv = 0.5f + 0.5f * cn.GetNoise(q.x, q.y * 1.6, q.z);   // (stretched along the latitudes: the winds)
          cv = cv * (0.8f + 0.25f * (float)std::cos(lat * 6.0)) + 0.05f * (float)std::cos(lat * 2.0);
          paint->cloud[(size_t)y * W + x] = (u8)std::clamp(cv * 255.0f, 0.0f, 255.0f);
        }
      paint->bandsDone++;
    });
}

void ensureCube() {
  auto& P = *gP;
  if (P.cube) return;
  glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &P.cube);
  glTextureStorage2D(P.cube, 1, GL_R11F_G11F_B10F, P.res, P.res);
  glTextureParameteri(P.cube, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(P.cube, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glCreateFramebuffers(6, P.fbo);
  for (int f = 0; f < 6; f++) glNamedFramebufferTextureLayer(P.fbo[f], GL_COLOR_ATTACHMENT0, P.cube, 0, f);
}

void bakeFace(Renderer::Impl& I, int face) {
  auto& P = *gP;
  Shader& B = P.bake;
  const Backdrop& b = P.bd;
  glUseProgram(B.prog);
  B.set("uFace", face);
  B.set("uSize", (float)P.res);
  B.set("uTop", b.top), B.set("uMid", b.mid), B.set("uBottom", b.bottom), B.set("uCentre", b.centre);
  B.set("uNeb0", b.neb0), B.set("uNeb1", b.neb1), B.set("uNeb2", b.neb2);
  B.set("uFreq", b.freq), B.set("uSparse", b.sparse), B.set("uWisp", b.wisp), B.set("uTendril", b.tendril);
  B.set("uBright", b.bright), B.set("uFog", b.fog), B.set("uTurb", b.turb), B.set("uDistort", b.distort);
  B.set("uSeed", b.seed);
  B.set("uBandN", b.bandN), B.set("uBandCol", b.bandCol), B.set("uBand", b.band), B.set("uCoreDir", b.coreDir);
  glProgramUniform3fv(B.prog, B.loc("uBlobs"), 4, &b.blobs[0].x);
  glProgramUniform1fv(B.prog, B.loc("uBlobR"), 4, b.blobR);
  glBindFramebuffer(GL_FRAMEBUFFER, P.fbo[face]);
  glViewport(0, 0, P.res, P.res);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

}  // namespace

void spaceInit(Renderer::Impl& I) {
  gP = new SpaceState();
  for (Shader* s : {&gP->bake, &gP->backdrop, &gP->stars, &gP->globe, &gP->rings}) I.extraShaders.push_back(s);
}

void spaceShutdown(Renderer::Impl& I) {
  if (!gP) return;
  auto& P = *gP;
  if (P.cube) {
    glDeleteTextures(1, &P.cube);
    glDeleteFramebuffers(6, P.fbo);
  }
  if (P.starBuf) glDeleteBuffers(1, &P.starBuf);
  for (PassTimer* t : {&P.tBake, &P.tSky, &P.tRings}) t->destroy();
  for (auto& [e, g] : P.globes) {
    if (g.tex) glDeleteTextures(1, &g.tex);
    if (g.cloudTex) glDeleteTextures(1, &g.cloudTex);
  }
  auto& ex = I.extraShaders;
  for (Shader* s : {&P.bake, &P.backdrop, &P.stars, &P.globe, &P.rings}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gP;
  gP = nullptr;
}

// a planet's Rings (on its entity) and its cloud layer (a Clouds component on it or under it): coverage, drift
static const Rings* ringsOf(u64 entity) {
  Entity* e = engine().scene.get((u32)entity);
  return e && e->enabled ? e->get<Rings>() : nullptr;
}
static bool cloudsOf(const PlanetDraw& pd, double time, float& cover, float& spin) {
  Scene& sc = engine().scene;
  for (auto& [id, e] : sc.entities()) {
    const Clouds* c = e->enabled ? e->get<Clouds>() : nullptr;
    if (!c) continue;
    const Entity* a = e.get();
    while (a && !a->get<Body>()) a = sc.get(a->parent);
    if (!a || a->id != (u32)pd.entity) continue;
    cover = std::clamp(c->coverage, 0.0f, 1.0f);
    // the shell drifts round the axis at the clouds' wind (its east-west part), slowly from afar
    spin = (float)std::fmod(time * c->windSpeed * std::cos(c->windHeading) / std::max(pd.radius + c->altitude, 1.0), TAU);
    return true;
  }
  return false;
}
static vec4 ringParams(const Rings* r) {
  if (!r) return vec4(0);
  return vec4(std::max(r->inner, 1.0f), std::max(r->outer, r->inner + 0.01f), std::clamp(r->opacity, 0.0f, 1.0f), (float)(r->seed % 97));
}

// the terrain loop asks, per planet: draw its chunks, or (far, or nothing loaded yet) its globe instead?
bool spaceGlobeFor(FrameCtx& f, const PlanetDraw& pd, int chunks) {
  if (!gP || !f.rs->globes || pd.flat || !pd.terrain || !gP->globe.prog || f.rs->debugView) return false;
  const Camera& cam = *f.cam;
  double dist = glm::distance(cam.pos, pd.center);
  if (dist < pd.radius * 1.3) return false;   // (close: always the real terrain)
  float pxPerRad = f.vt->size.y / (2.0f * std::tan(cam.fovY * 0.5f));
  float px = (float)(std::asin(std::min(1.0, pd.radius / dist)) * pxPerRad);
  float alpha = 1.0f - glm::smoothstep(40.0f, 80.0f, px);
  if (chunks == 0) alpha = 1.0f;
  if (alpha <= 0.0f) return false;
  auto& P = *gP;
  Globe& g = P.globes[pd.entity];
  u64 key = hashCombine(pd.terrain->params().seed, (u64)(pd.radius * 16));
  if (g.key != key || (!g.tex && !g.paint)) {
    g.key = key;
    if (g.tex) glDeleteTextures(1, &g.tex);
    if (g.cloudTex) glDeleteTextures(1, &g.cloudTex);
    g.tex = g.cloudTex = 0;
    startPaint(g, pd);
  }
  if (!g.tex && g.paint && g.paint->bandsDone.load() == GlobePaint::BANDS) {
    glCreateTextures(GL_TEXTURE_2D, 1, &g.tex);
    int levels = (int)std::log2((float)GlobePaint::W) + 1;
    glTextureStorage2D(g.tex, levels, GL_RGBA8, GlobePaint::W, GlobePaint::H);
    glTextureSubImage2D(g.tex, 0, 0, 0, GlobePaint::W, GlobePaint::H, GL_RGBA, GL_UNSIGNED_BYTE, g.paint->px.data());
    glGenerateTextureMipmap(g.tex);
    glTextureParameteri(g.tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(g.tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(g.tex, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(g.tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateTextures(GL_TEXTURE_2D, 1, &g.cloudTex);   // the cloud shell (polish B)
    glTextureStorage2D(g.cloudTex, levels, GL_R8, GlobePaint::W, GlobePaint::H);
    glTextureSubImage2D(g.cloudTex, 0, 0, 0, GlobePaint::W, GlobePaint::H, GL_RED, GL_UNSIGNED_BYTE, g.paint->cloud.data());
    glGenerateTextureMipmap(g.cloudTex);
    glTextureParameteri(g.cloudTex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(g.cloudTex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(g.cloudTex, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(g.cloudTex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g.paint.reset();
  }
  if (!g.tex) return false;   // (still painting: keep the terrain)
  P.frameGlobes.push_back({&pd, alpha});
  return alpha >= 0.999f;
}

bool spaceBackdropOn(const FrameCtx& f) { return gP && f.rs->stars && f.rs->nebula && gP->cubeValid; }

void spaceDrawSky(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)st;
  if (!gP) return;
  if (!f.rs->stars || f.rs->debugView) {
    gP->frameGlobes.clear();
    return;
  }
  auto& P = *gP;
  StarInfo sys;
  if (!currentStar(sys)) return;
  // a new system: start its stars and its backdrop
  if (f.rs->galaxyStars && P.starsFor != sys.id) {
    P.starsFor = sys.id;
    startStarsJob(sys);
  }
  {
    auto& pd = *P.pending;
    std::lock_guard<std::mutex> lk(pd.mu);
    if (pd.ready && pd.id == P.starsFor) {
      if (P.starBuf) glDeleteBuffers(1, &P.starBuf);
      glCreateBuffers(1, &P.starBuf);
      glNamedBufferStorage(P.starBuf, std::max<size_t>(16, pd.data.size() * sizeof(vec4)), pd.data.empty() ? nullptr : pd.data.data(), 0);
      P.starCount = (int)pd.data.size() / 2;
      pd.ready = false;
      pd.data.clear();
      KLOG("space: %d galaxy stars round %s", P.starCount, sys.name.c_str());
    }
  }
  bool backdrop = f.rs->nebula && P.bake.prog && P.backdrop.prog;
  if (backdrop) {
    if (P.bakedFor != sys.id) {
      P.bakedFor = sys.id;
      P.bd = backdropFor(sys);
      P.nextFace = 0;
      P.cubeValid = false;
      ensureCube();
    }
    if (P.nextFace < 6) {   // one face a frame
      P.tBake.begin();
      bakeFace(I, P.nextFace++);
      P.tBake.end();
      if (P.nextFace == 6) P.cubeValid = true;
    }
  }
  ViewTarget& vt = *f.vt;
  const Camera& cam = *f.cam;
  P.tSky.begin();
  glBindFramebuffer(GL_FRAMEBUFFER, vt.fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  glDisable(GL_CULL_FACE);
  glBindVertexArray(I.emptyVao);
  float th = std::tan(cam.fovY * 0.5f);
  mat3 camRot = mat3(glm::mat3_cast(cam.rot));
  P.frame++;
  if (!P.frameGlobes.empty()) {   // far planets: painted globes, depth-tested and writing their depth like terrain
    Shader& G = P.globe;
    glUseProgram(G.prog);
    G.set("uCamRot", camRot);
    G.set("uTan", vec2(th * f.aspect, th));
    G.set("uNear", cam.nearZ);
    G.set("uFrame", (int)P.frame);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    lightingMrt(f.motion, false);   // (globes write their own motion: they orbit and turn)
    G.set("uVelOnly", 0);
    G.set("uMotion", f.motion ? 1 : 0);
    G.set("uVPnoJ", f.VPnoJitter);
    G.set("uPrevVP", f.prevVP);
    for (auto& gd : P.frameGlobes) {
      const PlanetDraw& pd = *gd.pd;
      auto it = P.globes.find(pd.entity);
      if (it == P.globes.end() || !it->second.tex) continue;
      vec3 c = vec3(pd.center - cam.pos);
      float r = (float)pd.radius;
      // its bounds on screen (a scissor): the sphere's centre and angular radius
      vec4 cc = f.VP * vec4(c, 1.0f);
      if (cc.w <= 0.0f) continue;
      vec2 sc = vec2(cc) / cc.w * 0.5f + 0.5f;
      float ang = std::asin(std::min(1.0f, r / glm::length(c)));
      float rad = std::tan(ang) / th * 0.5f * 1.3f + 2.0f / vt.size.y;
      ivec2 lo = glm::clamp(ivec2((sc - vec2(rad / f.aspect, rad)) * vec2(vt.size)), ivec2(0), vt.size);
      ivec2 hi = glm::clamp(ivec2((sc + vec2(rad / f.aspect, rad)) * vec2(vt.size)) + 1, ivec2(0), vt.size);
      if (hi.x <= lo.x || hi.y <= lo.y) continue;
      glScissor(lo.x, lo.y, hi.x - lo.x, hi.y - lo.y);
      G.set("uC", c);
      G.set("uR", r);
      G.set("uRot", mat3(glm::mat3_cast(pd.rot)));
      vec3 L = f.hasSun ? vec3(glm::normalize(f.sunStar.center - pd.center)) : vec3(0, 1, 0);
      G.set("uL", L);
      G.set("uSunRad", f.sunRadiance);
      G.set("uAlpha", gd.alpha);
      float cover = 0, spin = 0;
      if (!cloudsOf(pd, f.sc->time, cover, spin)) cover = 0;
      G.set("uCover", it->second.cloudTex ? cover : 0.0f);
      G.set("uCloudSpin", spin);
      const Rings* rg = ringsOf(pd.entity);
      G.set("uRing", ringParams(rg));
      vec3 airCol = pd.atmosphere ? glm::normalize(pd.rayleigh + vec3(1e-3f)) * 0.9f : vec3(0);
      G.set("uAir", vec4(airCol, pd.atmosphere ? std::clamp(pd.atmoDensity, 0.1f, 2.0f) : 0.0f));
      if (f.motion) G.set("uPrevXf", taaBodyReproj(f, pd.entity * 4 + 1, pd.center, pd.rot));
      glBindTextureUnit(0, it->second.tex);
      glBindTextureUnit(1, it->second.cloudTex ? it->second.cloudTex : it->second.tex);
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glDisable(GL_SCISSOR_TEST);
    lightingMrt(false, false);
    P.frameGlobes.clear();
  }
  // analytic gas giants (post.glsl paints them): only their motion vectors, so TAA follows them as they orbit and turn
  if (f.motion && P.globe.prog) {
    bool any = false;
    Shader& G = P.globe;
    for (auto& pd : f.sc->planets) {
      if (!pd.gasGiant || pd.terrain || pd.radius <= 0) continue;
      vec3 c = vec3(pd.center - cam.pos);
      vec4 cc = f.VP * vec4(c, 1.0f);
      if (cc.w <= 0.0f) continue;
      if (!any) {
        any = true;
        glUseProgram(G.prog);
        G.set("uCamRot", camRot);
        G.set("uTan", vec2(th * f.aspect, th));
        G.set("uNear", cam.nearZ);
        G.set("uVelOnly", 1);
        G.set("uMotion", 1);
        G.set("uVPnoJ", f.VPnoJitter);
        G.set("uPrevVP", f.prevVP);
        G.set("uAlpha", 1.0f);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glDisable(GL_BLEND);
        glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        lightingMrt(true, false);
        glBindTextureUnit(0, I.whiteTex);
        glBindTextureUnit(1, I.whiteTex);
      }
      G.set("uC", c);
      G.set("uR", (float)pd.radius);
      G.set("uPrevXf", taaBodyReproj(f, pd.entity * 4 + 1, pd.center, pd.rot));
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    if (any) {
      glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      lightingMrt(false, false);
      glDepthMask(GL_TRUE);
    }
  }
  if (backdrop && P.cubeValid) {   // the backdrop where nothing was drawn
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    Shader& K = P.backdrop;
    glUseProgram(K.prog);
    K.set("uCamRot", camRot);
    K.set("uTan", vec2(th * f.aspect, th));
    K.set("uK", 0.1f);
    glBindTextureUnit(0, P.cube);
    glBindTextureUnit(1, vt.depth);
    glDepthMask(GL_FALSE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  if (f.rs->galaxyStars && P.starCount > 0 && P.stars.prog) {   // the stars: points at infinity, only on the empty sky
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glEnable(GL_PROGRAM_POINT_SIZE);
    Shader& S = P.stars;
    glUseProgram(S.prog);
    S.set("uViewProj", f.VP);
    S.set("uK", 1.0f);
    S.set("uPxScale", std::max(0.75f, vt.size.y / 900.0f));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 26, P.starBuf);
    glDrawArrays(GL_POINTS, 0, P.starCount);
    glDisable(GL_PROGRAM_POINT_SIZE);
    glDisable(GL_BLEND);
  }
  // back to the scene's state (render.cpp)
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  P.tSky.end();
}

// every planet's rings, over the HDR image after post.glsl (render.cpp): the bound framebuffer is the view's hdrFbo
void spaceDrawRings(Renderer::Impl& I, FrameCtx& f) {
  if (!gP || !gP->rings.prog || f.rs->debugView) return;
  auto& P = *gP;
  const Camera& cam = *f.cam;
  ViewTarget& vt = *f.vt;
  bool any = false;
  for (auto& pd : f.sc->planets) {
    const Rings* rg = pd.flat ? nullptr : ringsOf(pd.entity);
    if (!rg || rg->opacity <= 0.0f || pd.radius <= 0) continue;
    if (!any) {
      any = true;
      P.tRings.begin();
      Shader& R = P.rings;
      glUseProgram(R.prog);
      float th = std::tan(cam.fovY * 0.5f);
      R.set("uCamRot", mat3(glm::mat3_cast(cam.rot)));
      R.set("uTan", vec2(th * f.aspect, th));
      R.set("uNear", cam.nearZ);
      R.set("uFrame", (int)P.frame);
      glViewport(0, 0, vt.size.x, vt.size.y);
      glDisable(GL_DEPTH_TEST);
      glDepthMask(GL_FALSE);
      glDisable(GL_CULL_FACE);
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glBindVertexArray(I.emptyVao);
      glBindTextureUnit(1, vt.depth);
    }
    Shader& R = P.rings;
    R.set("uC", vec3(pd.center - cam.pos));
    R.set("uR", (float)pd.radius);
    R.set("uN", vec3(glm::normalize(pd.rot * dvec3(0, 1, 0))));
    R.set("uL", f.hasSun ? vec3(glm::normalize(f.sunStar.center - pd.center)) : vec3(0, 1, 0));
    R.set("uSunRad", f.sunRadiance);
    R.set("uRing", ringParams(rg));
    R.set("uRingCol", rg->color);
    R.set("uRingCol2", rg->color2);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  if (!any) return;
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  P.tRings.end();
}

void spaceRegister() {
  ComponentType t{"Rings", "Rendering",
                  "Rings round a planet, in its equatorial plane: banded, lit by the sun, shadowed by the planet; they "
                  "shadow its globe. Put it on the planet's entity (the one with the Body).",
                  {}, [] { return std::make_unique<Rings>(); }};
  t.fields = {KFIELD(Rings, inner, FieldType::Float, 1.0f, 6.0f, "inner edge, planet radii"),
              KFIELD(Rings, outer, FieldType::Float, 1.0f, 8.0f, "outer edge, planet radii"),
              KFIELD(Rings, opacity, FieldType::Float, 0.0f, 1.0f),
              KFIELD(Rings, color, FieldType::Color, 0, 0, "the bright outer bands"),
              KFIELD(Rings, color2, FieldType::Color, 0, 0, "the dusty inner bands"),
              KFIELD(Rings, seed, FieldType::Int, 0, 1000, "the band pattern")};
  registerComponentType(t);
}

}  // namespace kosmos
