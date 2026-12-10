// vfx_lightning.cpp: lightning bolts you can see, at a place you can hear (vfx.h vfxLastLightningStrike). The weather
// (vfx_weather.cpp) decides when storms flash; this module watches its flash clock (vfxLastLightning) and, at each new
// flash, picks where the bolt strikes round the camera (mostly far, sometimes close), finds the ground under it and
// grows a bolt from the cloud base down to it: a jagged main channel (midpoint displacement) with forks that branch off
// and fade. It is drawn during the flash's flickers as camera-facing ribbons, white-hot in the core with a blue glow
// (HDR: it blooms), depth-tested against the scene and kept in the frame of the planet it struck. Thunder (audio_game.cpp)
// comes from the strike point after the sound's travel time.
#include <algorithm>

#include "app.h"
#include "vfx_internal.h"

namespace kosmos {

namespace {
struct Seg {
  dvec3 a, b;         // in the frame
  float width, glow;  // metres; brightness 0..1
};
struct LState {
  double seenFlash = -10;
  bool have = false;
  u32 frame = 0;              // the planet (or 0) it struck on
  dvec3 strikeL{0};           // in that frame
  double strikeTime = -10;    // engine time
  std::vector<Seg> segs;
  Rng rng{0x6c696768746e696eULL};
  GLuint vao = 0, vbo = 0;
  size_t cap = 0;
  int strikes = 0;
};
LState& L() {
  static LState s;
  return s;
}

struct Vert {
  vec3 p;
  vec2 uv;    // x across (-1..1), y unused
  vec4 c;     // rgb colour * intensity, a brightness
};

// a jagged channel from a to b: midpoint displacement sideways, finer at every level (sideways = across `up`)
void channel(LState& S, dvec3 a, dvec3 b, dvec3 up, float width, float glow, int levels, double rough, int branchBudget, std::vector<Seg>& out) {
  std::vector<dvec3> pts{a, b};
  for (int l = 0; l < levels; l++) {
    std::vector<dvec3> next;
    next.reserve(pts.size() * 2);
    for (size_t i = 0; i + 1 < pts.size(); i++) {
      dvec3 p = pts[i], q = pts[i + 1], d = q - p;
      double len = glm::length(d);
      dvec3 dir = d / std::max(len, 1e-6);
      dvec3 s1 = glm::normalize(glm::cross(dir, std::abs(glm::dot(dir, up)) < 0.95 ? up : dvec3(1, 0, 0)));
      dvec3 s2 = glm::cross(dir, s1);
      double ang = S.rng.range(0, TAU);
      dvec3 m = (p + q) * 0.5 + (s1 * std::cos(ang) + s2 * std::sin(ang)) * (len * rough * S.rng.range(0.3, 1.0));
      next.push_back(p);
      next.push_back(m);
    }
    next.push_back(pts.back());
    pts.swap(next);
  }
  for (size_t i = 0; i + 1 < pts.size(); i++) {
    float t = (float)i / (float)(pts.size() - 1);
    out.push_back({pts[i], pts[i + 1], width, glow * (0.85f + 0.15f * (1.0f - t))});
    // forks: off the channel, downward and outward, thinner and dimmer, each with a few smaller forks of its own
    if (branchBudget > 0 && i > 2 && S.rng.uniform() < 0.06) {
      branchBudget--;
      dvec3 p = pts[i], dir = glm::normalize(pts[i + 1] - pts[i]);
      dvec3 side = glm::normalize(glm::cross(dir, up) + dvec3(S.rng.range(-0.3, 0.3), S.rng.range(-0.3, 0.3), S.rng.range(-0.3, 0.3)));
      double remain = glm::length(pts.back() - p);
      double blen = remain * S.rng.range(0.15, 0.45);
      dvec3 e = p + glm::normalize(dir * 0.8 + side * S.rng.range(0.4, 1.1)) * blen;
      channel(S, p, e, up, width * 0.45f, glow * 0.55f, std::max(levels - 2, 2), rough, branchBudget / 3, out);
    }
  }
}

// a new strike round the camera (the weather flashed)
void strike(LState& S) {
  Engine& en = engine();
  Scene& sc = en.scene;
  const Camera& cam = en.mode == Mode::Game || en.playing() ? (en.players.empty() ? en.editorCam : en.players[0].cam) : en.editorCam;
  u32 frame = sc.planetAt(cam.pos);
  WorldXf fx = sc.world(frame);
  dvec3 up = vfxUpAt(sc, cam.pos, frame);
  dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
  double u = S.rng.uniform();
  double dist = 250.0 + u * u * 5200.0;   // mostly far, now and then close
  double az = S.rng.range(0, TAU);
  dvec3 horiz = e1 * std::cos(az) + e2 * std::sin(az);
  // the cloud base over the strike: the planet's cloud layer if it has one
  double base = 1400;
  for (auto& [id, e] : sc.entities())
    if (const Clouds* c = e->enabled ? e->get<Clouds>() : nullptr; c && vfxFrameOf(sc, id) == frame) base = std::clamp((double)c->altitude, 300.0, 4000.0);
  dvec3 above = cam.pos + horiz * dist + up * (base + 200.0);
  dvec3 hit, n;
  u32 hitId = 0;
  dvec3 ground = above - up * (base + 200.0);   // (no ground found: the camera's level)
  if (en.raycastWorld(above, -up, base * 3.0 + 2000.0, hit, n, hitId)) ground = hit;
  dvec3 top = ground + up * base;
  // the planet's sea: a bolt over water ends on its surface
  if (auto* fe = sc.get(frame))
    if (Terrain* t = fe->get<Terrain>(); t && t->p.ocean && t->p.shape == TerrainShape::Sphere) {
      double sea = t->p.radius + t->p.seaLevel, r = glm::length(ground - fx.pos);
      if (r < sea) ground = fx.pos + (ground - fx.pos) / r * sea;
    }
  S.frame = frame;
  S.strikeL = fx.toLocal(ground);
  S.strikeTime = en.time;
  S.have = true;
  S.strikes++;
  S.segs.clear();
  dvec3 upL = glm::inverse(fx.rot) * up;
  double len = glm::length(top - ground);
  channel(S, fx.toLocal(top), S.strikeL, upL, (float)std::clamp(len * 0.0016, 0.8, 3.5), 1.0f, 7, 0.16, 9, S.segs);
}

void update(double) {
  LState& S = L();
  double f = vfxLastLightning();
  if (f > S.seenFlash + 0.25 && f > engine().time - 1.0) strike(S);
  if (f > S.seenFlash) S.seenFlash = f;
}
}  // namespace

bool vfxLastLightningStrike(dvec3& worldPos, double* time) {
  LState& S = L();
  if (!S.have) return false;
  worldPos = engine().scene.world(S.frame).toWorld(S.strikeL);
  if (time) *time = S.strikeTime;
  return true;
}

int lightningStrikes() { return L().strikes; }

void lightningRegister() {
  engine().addUpdateHook(update);
  registerCommand("vfx.lightning", "vfx.lightning [x y z]: a lightning strike now (at a world point, else round the camera); answers where it hit", [](auto& a) {
    LState& S = L();
    if (a.size() >= 4) {
      Scene& sc = engine().scene;
      dvec3 p(std::stod(a[1]), std::stod(a[2]), std::stod(a[3]));
      u32 frame = sc.planetAt(p);
      WorldXf fx = sc.world(frame);
      dvec3 up = vfxUpAt(sc, p, frame), upL = glm::inverse(fx.rot) * up;
      S.frame = frame;
      S.strikeL = fx.toLocal(p);
      S.strikeTime = engine().time;
      S.have = true;
      S.strikes++;
      S.segs.clear();
      channel(S, fx.toLocal(p + up * 1400.0), S.strikeL, upL, 2.5f, 1.0f, 7, 0.16, 9, S.segs);
    } else strike(S);
    dvec3 w;
    vfxLastLightningStrike(w);
    return json{{"pos", {w.x, w.y, w.z}}, {"segments", (int)S.segs.size()}, {"distance", glm::distance(w, engine().editorCam.pos)}};
  });
}

bool lightningAny() {
  LState& S = L();
  return S.have && engine().time - S.strikeTime < 0.8;
}

void lightningDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  (void)I;
  LState& S = L();
  if (!lightningAny() || S.segs.empty()) return;
  Shader* sh = vfxShader("vfx_lightning");
  if (!sh || !sh->prog) return;
  // brightness over time: a first stroke, a dim pause, return strokes, then it fades (the weather's flash shape)
  double a = engine().time - S.strikeTime;
  float k = a < 0.06 ? 1.0f : a < 0.12 ? 0.2f : a < 0.2 ? 0.85f : a < 0.55 ? (float)(0.8 * std::exp(-(a - 0.2) * 10)) : 0.0f;
  if (k <= 0.003f) return;
  const Camera& cam = *f.cam;
  WorldXf fx = engine().scene.world(S.frame);
  std::vector<Vert> verts;
  verts.reserve(S.segs.size() * 6);
  vec3 fwd = vec3(cam.forward());
  for (const Seg& s : S.segs) {
    vec3 pa = vec3(fx.toWorld(s.a) - cam.pos), pb = vec3(fx.toWorld(s.b) - cam.pos);
    vec3 d = pb - pa;
    vec3 mid = (pa + pb) * 0.5f;
    vec3 side = glm::cross(d, glm::length(mid) > 1e-3f ? mid : fwd);
    if (glm::length2(side) < 1e-12f) continue;
    // ribbons wider than the core: the glow round it (at least ~2 pixels far away, so far bolts stay visible)
    float px = glm::length(mid) * 0.0025f;
    float w = std::max(s.width * 6.0f, px * 3.0f);
    side = glm::normalize(side) * w;
    vec4 c(vec3(0.75f, 0.82f, 1.0f) * 60.0f * s.glow * k, s.width / w);
    verts.push_back({pa - side, vec2(-1, 0), c});
    verts.push_back({pa + side, vec2(1, 0), c});
    verts.push_back({pb + side, vec2(1, 1), c});
    verts.push_back({pa - side, vec2(-1, 0), c});
    verts.push_back({pb + side, vec2(1, 1), c});
    verts.push_back({pb - side, vec2(-1, 1), c});
  }
  if (verts.empty()) return;
  if (!S.vao) {
    glCreateVertexArrays(1, &S.vao);
    glEnableVertexArrayAttrib(S.vao, 0);
    glVertexArrayAttribFormat(S.vao, 0, 3, GL_FLOAT, GL_FALSE, offsetof(Vert, p));
    glVertexArrayAttribBinding(S.vao, 0, 0);
    glEnableVertexArrayAttrib(S.vao, 1);
    glVertexArrayAttribFormat(S.vao, 1, 2, GL_FLOAT, GL_FALSE, offsetof(Vert, uv));
    glVertexArrayAttribBinding(S.vao, 1, 0);
    glEnableVertexArrayAttrib(S.vao, 2);
    glVertexArrayAttribFormat(S.vao, 2, 4, GL_FLOAT, GL_FALSE, offsetof(Vert, c));
    glVertexArrayAttribBinding(S.vao, 2, 0);
  }
  size_t bytes = verts.size() * sizeof(Vert);
  if (bytes > S.cap) {
    if (S.vbo) glDeleteBuffers(1, &S.vbo);
    S.cap = std::max<size_t>(bytes * 2, 1 << 16);
    glCreateBuffers(1, &S.vbo);
    glNamedBufferData(S.vbo, S.cap, nullptr, GL_STREAM_DRAW);
  } else glInvalidateBufferData(S.vbo);
  glNamedBufferSubData(S.vbo, 0, bytes, verts.data());
  glBindFramebuffer(GL_FRAMEBUFFER, v.particleFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_FALSE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);
  glUseProgram(sh->prog);
  sh->set("uViewProj", f.VP);
  glBindVertexArray(S.vao);
  glVertexArrayVertexBuffer(S.vao, 0, S.vbo, 0, sizeof(Vert));
  glDrawArrays(GL_TRIANGLES, 0, (GLsizei)verts.size());
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
}

void lightningShutdown() {
  LState& S = L();
  if (!engine().server) {
    if (S.vbo) glDeleteBuffers(1, &S.vbo);
    if (S.vao) glDeleteVertexArrays(1, &S.vao);
  }
  S.vbo = S.vao = 0;
  S.cap = 0;
}

}  // namespace kosmos
