// vfx_trails.cpp: ribbons / trails (see vfx.h, Trail). Each Trail records where its entity has been (in the frame of
// the planet it is on, so a trail stays put on a turning planet), drops points older than its lifetime, and is drawn
// after the particles as a strip: facing the camera (projectiles, comets, magic), or spanning the entity's local +Y
// edge (sword swings, wing tips: two points per sample). Width, colour and alpha go from start to end over the age.
#include "app.h"
#include "vfx_internal.h"

namespace kosmos {

struct TrailVert { vec3 p; vec2 uv; vec4 c; };

struct TState {
  GLuint vao = 0, vbo = 0;
  size_t cap = 0;
};
static TState& T() {
  static TState t;
  return t;
}

void Trail::clear() {
  points.clear();
  frame = ~0u;
}

static double trailClock() { return engine().time; }

void trailsUpdate() {
  Scene& sc = engine().scene;
  double now = trailClock();
  for (auto& [id, e] : sc.entities()) {
    Trail* tr = e->get<Trail>();
    if (!tr) continue;
    u32 frame = vfxFrameOf(sc, id);
    if (frame == id) frame = vfxFrameOf(sc, e->parent);
    if (frame != tr->frame) tr->points.clear(), tr->frame = frame;
    WorldXf fx = sc.world(frame), xf = sc.world(e.get());
    dvec3 a = fx.toLocal(xf.pos), b = fx.toLocal(xf.pos + xf.rot * dvec3(0, tr->width * e->scale.y, 0));
    while (!tr->points.empty() && now - tr->points.front().t > tr->lifetime) tr->points.erase(tr->points.begin());
    if (!e->enabled || !tr->emitting) continue;
    if (tr->points.empty() || glm::distance(a, tr->points.back().a) >= std::max(tr->minDistance, 0.001f)) {
      tr->points.push_back({a, b, now});
      if (tr->points.size() > 1024) tr->points.erase(tr->points.begin());
    }
    tr->head = {a, b, now};
  }
}

void trailsDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  Scene& sc = engine().scene;
  struct Draw { int first, count, layer; bool alpha; };
  std::vector<TrailVert> verts;
  std::vector<Draw> draws;
  double now = trailClock();
  const Camera& cam = *f.cam;
  for (auto& [id, e] : sc.entities()) {
    Trail* tr = e->get<Trail>();
    if (!tr || tr->points.empty() || (tr->frame && !sc.get(tr->frame))) continue;
    WorldXf fx = sc.world(tr->frame);
    std::vector<Trail::Point> pts = tr->points;
    if (e->enabled && tr->emitting) pts.push_back(tr->head);
    if (pts.size() < 2) continue;
    int layer = vfxTextureLayer(tr->texture);
    if (layer < 0) layer = std::max(0, vfxTextureLayer("soft"));
    Draw d{(int)verts.size(), 0, layer, tr->blend == ParticleBlend::Alpha};
    size_t n = pts.size();
    std::vector<vec3> ca(n), cb(n);
    for (size_t i = 0; i < n; i++) {
      ca[i] = vec3(fx.toWorld(pts[i].a) - cam.pos);
      cb[i] = vec3(fx.toWorld(pts[i].b) - cam.pos);
    }
    auto vert = [&](size_t i, float side) {
      float t = std::clamp((float)((now - pts[i].t) / std::max(tr->lifetime, 0.01f)), 0.0f, 1.0f);
      vec4 col(glm::mix(tr->colorStart, tr->colorEnd, t) * tr->intensity, glm::mix(tr->alphaStart, tr->alphaEnd, t));
      if (i == 0) col.w = 0;   // the tail fades in (no hard cut where points expire)
      vec3 p;
      if (tr->mode == TrailMode::Edge) p = side < 0 ? ca[i] : glm::mix(ca[i], cb[i], glm::mix(1.0f, tr->widthEnd, t));
      else {
        vec3 tan = ca[std::min(i + 1, n - 1)] - ca[i > 0 ? i - 1 : 0];
        vec3 sd = glm::cross(tan, ca[i]);
        float l = glm::length(sd);
        sd = l > 1e-8f ? sd / l : vec3(cam.up());
        p = ca[i] + sd * side * tr->width * 0.5f * glm::mix(1.0f, tr->widthEnd, t);
      }
      return TrailVert{p, vec2(t, side < 0 ? 0.0f : 1.0f), col};
    };
    for (size_t i = 0; i + 1 < n; i++) {
      TrailVert a0 = vert(i, -1), a1 = vert(i, 1), b0 = vert(i + 1, -1), b1 = vert(i + 1, 1);
      verts.insert(verts.end(), {a0, b0, b1, a0, b1, a1});
    }
    d.count = (int)verts.size() - d.first;
    if (d.count) draws.push_back(d);
  }
  if (draws.empty()) return;
  Shader* S = vfxShader("vfx_trail");
  if (!S->prog) return;
  auto& t = T();
  if (!t.vao) {
    glCreateVertexArrays(1, &t.vao);
    glEnableVertexArrayAttrib(t.vao, 0);
    glVertexArrayAttribFormat(t.vao, 0, 3, GL_FLOAT, GL_FALSE, offsetof(TrailVert, p));
    glVertexArrayAttribBinding(t.vao, 0, 0);
    glEnableVertexArrayAttrib(t.vao, 1);
    glVertexArrayAttribFormat(t.vao, 1, 2, GL_FLOAT, GL_FALSE, offsetof(TrailVert, uv));
    glVertexArrayAttribBinding(t.vao, 1, 0);
    glEnableVertexArrayAttrib(t.vao, 2);
    glVertexArrayAttribFormat(t.vao, 2, 4, GL_FLOAT, GL_FALSE, offsetof(TrailVert, c));
    glVertexArrayAttribBinding(t.vao, 2, 0);
  }
  size_t bytes = verts.size() * sizeof(TrailVert);
  if (bytes > t.cap) {
    if (t.vbo) glDeleteBuffers(1, &t.vbo);
    t.cap = std::max<size_t>(bytes * 2, 1 << 16);
    glCreateBuffers(1, &t.vbo);
    glNamedBufferData(t.vbo, t.cap, nullptr, GL_STREAM_DRAW);
  } else glInvalidateBufferData(t.vbo);
  glNamedBufferSubData(t.vbo, 0, bytes, verts.data());
  glBindFramebuffer(GL_FRAMEBUFFER, v.particleFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_FALSE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(S->prog);
  S->set("uViewProj", f.VP);
  S->set("uNear", cam.nearZ);
  glBindTextureUnit(0, vfxG().texArray);
  glBindTextureUnit(1, v.depthCopy);
  glBindVertexArray(t.vao);
  glVertexArrayVertexBuffer(t.vao, 0, t.vbo, 0, sizeof(TrailVert));
  for (auto& d : draws) {
    S->set("uLayer", (float)d.layer);
    S->set("uAlphaBlend", d.alpha ? 1.0f : 0.0f);
    glDrawArrays(GL_TRIANGLES, d.first, d.count);
  }
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
}

bool trailsAny() {
  for (auto& [id, e] : engine().scene.entities())
    if (Trail* t = e->get<Trail>(); t && !t->points.empty()) return true;
  return false;
}

void trailsShutdown() {
  auto& t = T();
  if (!engine().server) {
    if (t.vbo) glDeleteBuffers(1, &t.vbo);
    if (t.vao) glDeleteVertexArrays(1, &t.vao);
  }
  t = TState{};
}

void trailsRegister() {
  ComponentType t{"Trail", "Effects",
                  "A ribbon left behind as the entity moves (projectiles, swords, magic, light streaks). Camera mode faces the "
                  "camera; Edge mode spans the entity's local +Y (weapon swings).",
                  {}, [] { return std::make_unique<Trail>(); }};
  t.fields = {KFIELD(Trail, emitting, FieldType::Bool),
              KFIELD(Trail, lifetime, FieldType::Float, 0.05f, 30, "seconds a point lasts"),
              KFIELD(Trail, width, FieldType::Float, 0.001f, 20, "metres (Edge: length along +Y)"),
              KFIELD(Trail, widthEnd, FieldType::Float, 0, 2, "width at the tail, x width"),
              KFIELD(Trail, minDistance, FieldType::Float, 0.001f, 10, "a new point every this many metres"),
              enumField(KFIELD(Trail, mode, FieldType::Enum), {"Camera", "Edge"}),
              KFIELD(Trail, colorStart, FieldType::Color), KFIELD(Trail, colorEnd, FieldType::Color),
              KFIELD(Trail, alphaStart, FieldType::Float, 0, 1), KFIELD(Trail, alphaEnd, FieldType::Float, 0, 1),
              KFIELD(Trail, intensity, FieldType::Float, 0, 50, "HDR multiplier"),
              enumField(KFIELD(Trail, blend, FieldType::Enum), {"Additive", "Alpha"}),
              KFIELD(Trail, texture, FieldType::String, 0, 0, "its profile across the ribbon (soft, spark, flare... or an image)")};
  registerComponentType(t);
}

}  // namespace kosmos
