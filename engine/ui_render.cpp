// ui_render.cpp: drawing the game UI. Each surface's RmlUi context is drawn by its own RmlUi OpenGL 3 renderer
// (third_party/rmlui/Backends, patched to composite into the framebuffer bound at BeginFrame):
//  - a local player's screen UI straight into that player's view (the tonemapped RGBA8 output), so split-screen,
//    the editor's play viewport, screenshots and Run in window all show it;
//  - a world-space panel into its own texture (mipmapped), then onto a quad in every view, depth-tested against the
//    view's scene depth (shaders/ui_world.glsl). Panels are lit like a matte card (UIDocument::emissive 0) or glow like
//    a screen (1): the sun (the renderer's choice of sun, its dusk colour, a shadow ray), lamps (Light components, the
//    renderer's falloff) on the CPU, the sky light (its SH, uniform block 2) and the view's exposure on the GPU.
#include <glad/gl.h>
#include <stb_image.h>

#include "graphics.h"
#include "options.h"
#include "ui_internal.h"
#include "video.h"   // (polishA)

namespace kosmos::uii {

// ---- button glyph icons drawn by code ("glyph:<name>", 64x64 white with alpha, tinted with image-color) ---------------
static float segDist(vec2 p, vec2 a, vec2 b) {
  vec2 pa = p - a, ba = b - a;
  float h = std::clamp(glm::dot(pa, ba) / glm::dot(ba, ba), 0.0f, 1.0f);
  return glm::length(pa - ba * h);
}
static float boxDist(vec2 p, vec2 c, vec2 half, float r = 0) {   // rounded box, < 0 inside
  vec2 d = glm::abs(p - c) - half + vec2(r);
  return glm::length(glm::max(d, vec2(0))) + std::min(std::max(d.x, d.y), 0.0f) - r;
}
static bool glyphImage(const std::string& name, std::vector<u8>& px, int n) {
  px.assign((size_t)n * n * 4, 0);
  const float T = 5.5f;   // stroke width
  auto shade = [&](auto alphaAt) {
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++) {
        float a = 0;
        for (int s = 0; s < 4; s++) a += alphaAt(vec2(x + 0.25f + 0.5f * (s & 1), y + 0.25f + 0.5f * (s >> 1)));   // 4 samples
        a = std::clamp(a * 0.25f, 0.0f, 1.0f);
        u8 v = (u8)std::lround(a * 255);
        u8* o = &px[((size_t)y * n + x) * 4];
        o[0] = o[1] = o[2] = v;   // premultiplied white
        o[3] = v;
      }
  };
  auto cov = [](float d) { return std::clamp(0.5f - d, 0.0f, 1.0f); };
  vec2 c(32, 32);
  if (name == "cross") shade([&](vec2 p) { return cov(std::min(segDist(p, {18, 18}, {46, 46}), segDist(p, {18, 46}, {46, 18})) - T * 0.5f); });
  else if (name == "circle") shade([&](vec2 p) { return cov(std::abs(glm::length(p - c) - 15) - T * 0.5f); });
  else if (name == "square") shade([&](vec2 p) { return cov(std::abs(boxDist(p, c, {14, 14})) - T * 0.5f); });
  else if (name == "triangle") {
    vec2 a(32, 15), b(48, 44), d(16, 44);
    shade([&](vec2 p) { return cov(std::min({segDist(p, a, b), segDist(p, b, d), segDist(p, d, a)}) - T * 0.5f); });
  } else if (name.rfind("dpad-", 0) == 0) {
    std::string dir = name.substr(5);
    vec2 arm = dir == "up" ? vec2(32, 17) : dir == "down" ? vec2(32, 47) : dir == "left" ? vec2(17, 32) : vec2(47, 32);
    vec2 armHalf = dir == "up" || dir == "down" ? vec2(8, 10) : vec2(10, 8);
    shade([&](vec2 p) {
      float plus = std::min(boxDist(p, c, {8, 25}, 3), boxDist(p, c, {25, 8}, 3));
      return std::max(cov(plus) * 0.32f, cov(boxDist(p, arm, armHalf, 3)));
    });
  } else if (name.rfind("mouse-", 0) == 0) {
    std::string b = name.substr(6);
    shade([&](vec2 p) {
      float body = boxDist(p, {32, 34}, {14, 21}, 13);
      float a = cov(std::abs(body) - 2.2f);
      bool top = p.y < 30 && body < 0;
      bool fill = (b == "left" && top && p.x < 31) || (b == "right" && top && p.x > 33) || (b == "middle" && boxDist(p, {32, 22}, {3, 6}, 3) < 0) ||
                  ((b == "x1" || b == "x2") && body < 0 && p.y > 38);
      if (fill) a = std::max(a, 0.95f);
      else if (top && std::abs(p.x - 32) < 1.2f) a = std::max(a, 0.8f);
      return a;
    });
  } else if (name == "reset") {   // a circular arrow
    shade([&](vec2 p) {
      vec2 q = p - c;
      float ang = std::atan2(q.y, q.x), d = std::abs(glm::length(q) - 15) - T * 0.45f;
      if (ang > -0.5f && ang < 0.35f) d = 1e9f;   // the gap
      vec2 tip = c + vec2(std::cos(-0.5f), std::sin(-0.5f)) * 15.0f;
      float head = std::min(segDist(p, tip, tip + vec2(-9, -2)), segDist(p, tip, tip + vec2(1, -10))) - T * 0.45f;
      return cov(std::min(d, head));
    });
  } else if (name.rfind("arrow-", 0) == 0) {
    std::string dir = name.substr(6);
    auto rot = [&](vec2 p) {   // draw "up", turned to the direction
      vec2 q = p - c;
      if (dir == "down") q = -q;
      else if (dir == "left") q = vec2(-q.y, q.x);
      else if (dir == "right") q = vec2(q.y, -q.x);
      return q + c;
    };
    shade([&](vec2 p) {
      vec2 q = rot(p);
      float d = std::min({segDist(q, {32, 14}, {32, 50}), segDist(q, {32, 14}, {20, 26}), segDist(q, {32, 14}, {44, 26})});
      return cov(d - T * 0.5f);
    });
  } else return false;
  return true;
}

void GlRenderer::ReleaseTexture(Rml::TextureHandle t) {   // (polishA)
  if (!video::uiOwns((u32)t)) RenderInterface_GL3::ReleaseTexture(t);
}

// ---- images: PNG/JPG/TGA/BMP through stb, premultiplied as RmlUi expects -------------------------------------------
Rml::TextureHandle GlRenderer::LoadTexture(Rml::Vector2i& dims, const Rml::String& source) {
  if (size_t r = source.find("rt:"); r != std::string::npos) {   // a render target (render_rtt.cpp): a view of its texture
    TextureRef t = renderTargetTexture(source.substr(r + 3));
    if (!t || !t->id) return 0;
    GLuint v = 0;
    glGenTextures(1, &v);
    glTextureView(v, GL_TEXTURE_2D, t->id, GL_RGBA8, 0, 1, 0, 1);
    dims = Rml::Vector2i(t->size.x, t->size.y);
    return (Rml::TextureHandle)v;
  }
  u32 vt = 0;
  ivec2 vs{0};
  if (source.find("?video:") != std::string::npos && video::uiTexture(source, vt, vs)) {   // (polishA) a video's picture
    dims = Rml::Vector2i(vs.x, vs.y);
    return (Rml::TextureHandle)vt;
  }
  if (size_t g = source.find("glyph:"); g != std::string::npos) {
    std::vector<u8> px;
    if (!glyphImage(source.substr(g + 6), px, 64)) {
      Rml::Log::Message(Rml::Log::LT_WARNING, "unknown glyph image %s", source.c_str());
      return 0;
    }
    dims = Rml::Vector2i(64, 64);
    return GenerateTexture({px.data(), px.size()}, dims);
  }
  Rml::FileInterface* fi = Rml::GetFileInterface();
  Rml::FileHandle h = fi->Open(source);
  if (!h) {
    Rml::Log::Message(Rml::Log::LT_WARNING, "image not found: %s", source.c_str());
    return 0;
  }
  size_t n = fi->Length(h);
  std::vector<u8> buf(n);
  fi->Read(buf.data(), n, h);
  fi->Close(h);
  int w = 0, hh = 0, c = 0;
  u8* px = stbi_load_from_memory(buf.data(), (int)n, &w, &hh, &c, 4);
  if (!px) {
    Rml::Log::Message(Rml::Log::LT_WARNING, "could not read image %s: %s", source.c_str(), stbi_failure_reason());
    return 0;
  }
  size_t bytes = (size_t)w * hh * 4;
  for (size_t i = 0; i < bytes; i += 4) {
    unsigned a = px[i + 3];
    px[i] = (u8)(px[i] * a / 255);
    px[i + 1] = (u8)(px[i + 1] * a / 255);
    px[i + 2] = (u8)(px[i + 2] * a / 255);
  }
  dims = Rml::Vector2i(w, hh);
  Rml::TextureHandle t = GenerateTexture({px, bytes}, dims);
  stbi_image_free(px);
  return t;
}

// ---- surfaces -----------------------------------------------------------------------------------------------------
static bool hasVisibleDoc(Surface* s) {
  for (auto& d : S().docs)
    if (d->surf == s && d->visible && d->el) return true;
  return false;
}

static void updateSurface(Surface* s, ivec2 size, float dp) {
  if (!s->ctx || s->updatedFrame == engine().frame) return;
  size = glm::max(size, ivec2(16));
  Rml::Vector2i cur = s->ctx->GetDimensions();
  if (cur.x != size.x || cur.y != size.y) s->ctx->SetDimensions(Rml::Vector2i(size.x, size.y));
  if (std::abs(s->ctx->GetDensityIndependentPixelRatio() - dp) > 1e-4f) s->ctx->SetDensityIndependentPixelRatio(dp);
  s->size = size;
  s->dp = dp;
  s->ctx->Update();
  s->updatedFrame = engine().frame;
}

void renderSurface(Surface* s, u32 fbo, ivec2 size) {
  if (!s || !s->ctx || !s->gl) return;
  GLint prev = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  GLboolean clamp = glIsEnabled(GL_DEPTH_CLAMP);
  glEnable(GL_DEPTH_CLAMP);   // 3D transforms in documents: no near/far clipping (the engine uses a 0..1 clip range)
  s->gl->SetViewport(size.x, size.y);
  s->gl->BeginFrame();
  s->ctx->Render();
  s->gl->EndFrame();
  if (!clamp) glDisable(GL_DEPTH_CLAMP);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
}

void renderOffscreen(Surface* s, ivec2 size) {
  if (!s || !s->ctx) return;
  size = glm::clamp(size, ivec2(16), ivec2(4096));
  if (!s->tex || s->texSize != size) {
    if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
    if (s->tex) glDeleteTextures(1, &s->tex);
    int levels = 1 + (int)std::floor(std::log2((float)std::max(size.x, size.y)));
    glCreateTextures(GL_TEXTURE_2D, 1, &s->tex);
    glTextureStorage2D(s->tex, levels, GL_RGBA8, size.x, size.y);
    glTextureParameteri(s->tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(s->tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(s->tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(s->tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTextureParameterf(s->tex, GL_TEXTURE_MAX_ANISOTROPY, 8.0f);
    glCreateFramebuffers(1, &s->fbo);
    glNamedFramebufferTexture(s->fbo, GL_COLOR_ATTACHMENT0, s->tex, 0);
    s->texSize = size;
  }
  updateSurface(s, size, s->dp);
  float clear[4] = {0, 0, 0, 0};
  if (s->kind == SurfaceKind::Preview) clear[0] = clear[1] = clear[2] = 0.11f, clear[3] = 1;   // the editor shows it opaque
  glClearNamedFramebufferfv(s->fbo, GL_COLOR, 0, clear);
  renderSurface(s, s->fbo, size);
  glGenerateTextureMipmap(s->tex);
}

// ---- world-space panels ---------------------------------------------------------------------------------------------
struct WorldGl {
  u32 prog = 0, vao = 0;
  i64 mtime = -1;
  std::string file;
  int uMVP = -1, uHalf = -1, uTex = -1, uBrightness = -1, uHover = -1;
  int uNormal = -1, uLight = -1, uEmissive = -1, uExposure = -1, uAuto = -1;
  std::unordered_map<const ViewTarget*, u32> viewFbo;   // the view's output + its scene depth
};
static WorldGl g_w;

static u32 compileStage(GLenum type, const std::string& src, std::string& log) {
  u32 sh = glCreateShader(type);
  const char* p = src.c_str();
  glShaderSource(sh, 1, &p, nullptr);
  glCompileShader(sh);
  GLint ok = 0;
  glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char buf[2048];
    glGetShaderInfoLog(sh, sizeof buf, nullptr, buf);
    log += buf;
    glDeleteShader(sh);
    return 0;
  }
  return sh;
}

static bool worldProgram() {
  if (g_w.file.empty()) g_w.file = paths::shader("ui_world.glsl");
  i64 m = fileMTime(g_w.file);
  if (g_w.prog && m == g_w.mtime) return true;
  if (m == g_w.mtime) return false;   // failed before and unchanged
  g_w.mtime = m;
  std::string raw, src, log;
  if (!readFile(g_w.file, raw)) {
    KERR("ui: %s missing", g_w.file.c_str());
    return false;
  }
  for (size_t a = 0; a < raw.size();) {   // #include "x.glsl" (the sky light's SH)
    size_t e = raw.find('\n', a);
    std::string line = raw.substr(a, e == std::string::npos ? std::string::npos : e - a);
    std::string inc;
    if (line.rfind("#include", 0) == 0 && line.find('"') != std::string::npos && readFile(paths::shader(line.substr(line.find('"') + 1, line.rfind('"') - line.find('"') - 1)), inc)) src += inc + "\n";
    else src += line + "\n";
    if (e == std::string::npos) break;
    a = e + 1;
  }
  u32 vs = compileStage(GL_VERTEX_SHADER, "#version 450 core\n#define VERTEX\n" + src, log);
  u32 fs = compileStage(GL_FRAGMENT_SHADER, "#version 450 core\n#define FRAGMENT\n" + src, log);
  if (!vs || !fs) {
    KERR("ui: ui_world.glsl: %s", log.c_str());
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    return g_w.prog != 0;   // keep the old program running
  }
  u32 p = glCreateProgram();
  glAttachShader(p, vs);
  glAttachShader(p, fs);
  glLinkProgram(p);
  glDeleteShader(vs);
  glDeleteShader(fs);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char buf[2048];
    glGetProgramInfoLog(p, sizeof buf, nullptr, buf);
    KERR("ui: ui_world.glsl link: %s", buf);
    glDeleteProgram(p);
    return g_w.prog != 0;
  }
  if (g_w.prog) glDeleteProgram(g_w.prog);
  g_w.prog = p;
  g_w.uMVP = glGetUniformLocation(p, "uMVP");
  g_w.uHalf = glGetUniformLocation(p, "uHalf");
  g_w.uTex = glGetUniformLocation(p, "uTex");
  g_w.uBrightness = glGetUniformLocation(p, "uBrightness");
  g_w.uHover = glGetUniformLocation(p, "uHover");
  g_w.uNormal = glGetUniformLocation(p, "uNormal");
  g_w.uLight = glGetUniformLocation(p, "uLight");
  g_w.uEmissive = glGetUniformLocation(p, "uEmissive");
  g_w.uExposure = glGetUniformLocation(p, "uExposure");
  g_w.uAuto = glGetUniformLocation(p, "uAuto");
  if (!g_w.vao) glCreateVertexArrays(1, &g_w.vao);
  return true;
}

// ---- the light on a world panel (CPU): the sun as the renderer picks it, lamps ----------------------------------------
namespace {
struct SunNow {
  bool has = false, star = false;
  dvec3 pos{0};                 // a star's world position
  vec3 toSun{0, 1, 0};          // a directional light's direction toward it
  vec3 radiance{0};             // as the renderer's sunRadiance (colour * intensity * 0.05)
  u32 entity = 0;
};
SunNow findSun(const Scene& sc) {
  SunNow s;
  for (auto& [id, e] : sc.entities())   // a star first (FrameScene::stars[0]), else a shadow-casting directional light
    if (const Star* st = e->get<Star>(); st && e->enabled) {
      s.has = s.star = true;
      s.pos = sc.world(e.get()).pos;
      s.radiance = blackbodyColor(st->temperature) * st->intensity * 0.05f;
      s.entity = id;
      return s;
    }
  for (auto& [id, e] : sc.entities())
    if (const Light* l = e->get<Light>(); l && e->enabled && l->type == LightType::Directional && l->castShadows) {
      s.has = true;
      s.toSun = -vec3(glm::normalize(sc.world(e.get()).rot * dvec3(0, 0, -1)));
      s.radiance = l->color * l->intensity;
      s.entity = id;
      return s;
    }
  return s;
}
dvec3 upAtPanel(const Scene& sc, u32 entity, dvec3 p) {   // the local "up": its planet's, its flat world's, else +Y
  for (const Entity* e = sc.get(entity); e; e = sc.get(e->parent))
    if (const Terrain* t = e->get<Terrain>()) {
      WorldXf xf = sc.world(e);
      return t->p.shape == TerrainShape::Plane ? xf.rot * dvec3(0, 1, 0) : glm::normalize(p - xf.pos);
    }
  return dvec3(0, 1, 0);
}
float smooth01(float a, float b, float x) {
  float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3 - 2 * t);
}
}  // namespace

static void panelLight(Surface* s) {
  Engine& en = engine();
  if (s->lightAt >= 0 && std::abs(en.time - s->lightAt) < 0.12) return;
  s->lightAt = en.time;
  const Scene& sc = en.scene;
  dvec3 n = s->rot * dvec3(0, 0, 1), p = s->pos;
  vec3 N(n);
  s->sunLight = vec3(0);
  if (SunNow sun = findSun(sc); sun.has) {   // the sun: pbr.glsl's dusk fade and colour, a shadow ray instead of the cascades
    vec3 L = sun.star ? vec3(glm::normalize(sun.pos - p)) : sun.toSun;
    float sunUp = (float)glm::dot(upAtPanel(sc, s->entity, p), dvec3(L));
    float day = smooth01(-0.12f, 0.08f, sunUp), NoL = glm::dot(N, L);
    if (day > 0 && NoL > 0) {
      dvec3 hit, hn;
      u32 he = 0;
      u32 self = s->entity;
      bool shadow = en.raycastWorld(p + n * 0.05 + dvec3(L) * 0.02, dvec3(L), 1500, hit, hn, he, [self, &sun](u32 id) { return id == self || id == sun.entity; });
      if (!shadow) s->sunLight = sun.radiance * glm::mix(vec3(1.0f, 0.45f, 0.2f), vec3(1.0f), smooth01(0.0f, 0.35f, sunUp)) * day * NoL;
    }
  }
  vec3 local(0);   // lamps: lighting.glsl's windowed inverse square and spot cones
  for (auto& [id, e] : sc.entities()) {
    const Light* l = e->get<Light>();
    if (!l || !e->enabled || l->intensity <= 0) continue;
    WorldXf xf = sc.world(e.get());
    if (l->type == LightType::Directional) {
      if (l->castShadows) continue;   // (the sun, above)
      local += l->color * l->intensity * std::max(0.0f, glm::dot(N, -vec3(glm::normalize(xf.rot * dvec3(0, 0, -1)))));
      continue;
    }
    dvec3 dl = xf.pos - p;
    float d = (float)glm::length(dl), range = std::max(l->range, 0.01f);
    if (d >= range) continue;
    vec3 L = d > 1e-4f ? vec3(dl / (double)d) : N;
    float x = d / range, w = std::clamp(1.0f - x * x * x * x, 0.0f, 1.0f), att = w * w / (d * d + 0.01f);
    if (l->type == LightType::Spot) {
      float oc = (float)std::cos(std::clamp(l->outerCone, 0.01, 1.55)), ic = std::max((float)std::cos(std::clamp(l->innerCone, 0.0, l->outerCone)), oc + 1e-4f);
      att *= smooth01(oc, ic, glm::dot(-L, vec3(glm::normalize(xf.rot * dvec3(0, 0, -1)))));
    }
    local += l->color * l->intensity * att * std::max(0.0f, glm::dot(N, L));
  }
  s->localLight = local;
}

static void drawWorld(ViewTarget& vt, const Camera& cam) {
  std::vector<Surface*> panels;
  for (auto& s : S().surfaces)
    if (s->alive && s->kind == SurfaceKind::World && s->tex && hasVisibleDoc(s.get())) {
      dvec3 n = s->rot * dvec3(0, 0, 1);
      if (glm::dot(cam.pos - s->pos, n) > 0) panels.push_back(s.get());   // only the front face
    }
  if (panels.empty() || !vt.outTex || !vt.depth || !worldProgram()) return;
  std::sort(panels.begin(), panels.end(), [&](Surface* a, Surface* b) {   // see-through panels: back to front
    return glm::distance2(a->pos, cam.pos) > glm::distance2(b->pos, cam.pos);
  });
  u32& fbo = g_w.viewFbo[&vt];
  if (!fbo) glCreateFramebuffers(1, &fbo);
  glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, vt.outTex, 0);   // re-attached each time (views get resized)
  glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, vt.depth, 0);
  if (glCheckNamedFramebufferStatus(fbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return;

  GLint prevFbo = 0, prevProg = 0, prevVao = 0, vp[4], depthFunc = 0, bs = 0, bd = 0, bsa = 0, bda = 0;
  GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE), depthMask = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
  glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  glGetIntegerv(GL_BLEND_SRC_RGB, &bs);
  glGetIntegerv(GL_BLEND_DST_RGB, &bd);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &bsa);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &bda);

  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);   // reversed-Z
  glDepthMask(GL_FALSE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_CULL_FACE);
  glUseProgram(g_w.prog);
  glBindVertexArray(g_w.vao);
  mat4 VP = cam.proj(vt.size.x / (float)std::max(1, vt.size.y)) * cam.view();
  glUniform1i(g_w.uTex, 0);
  glUniform1f(g_w.uBrightness, 1.0f);
  const RenderSettings& rs = engine().rs;
  if (vt.exposureBuf) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, vt.exposureBuf);   // the view's eye adaptation
  glUniform1f(g_w.uExposure, rs.exposure);
  glUniform1i(g_w.uAuto, rs.autoExposure && vt.exposureBuf ? 1 : 0);
  for (Surface* s : panels) {
    panelLight(s);
    vec3 n = vec3(s->rot * dvec3(0, 0, 1)), light = s->sunLight + s->localLight;
    glUniform3f(g_w.uNormal, n.x, n.y, n.z);
    glUniform3f(g_w.uLight, light.x, light.y, light.z);
    glUniform1f(g_w.uEmissive, s->emissive);
    mat4 M = glm::translate(mat4(1), vec3(s->pos - cam.pos)) * mat4(glm::mat3_cast(quat(s->rot)));
    mat4 MVP = VP * M;
    glUniformMatrix4fv(g_w.uMVP, 1, GL_FALSE, &MVP[0][0]);
    glUniform2f(g_w.uHalf, s->sizeM.x * 0.5f, s->sizeM.y * 0.5f);
    glUniform1f(g_w.uHover, s->hovered ? 1.0f : 0.0f);
    glBindTextureUnit(0, s->tex);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  glDepthFunc((GLenum)depthFunc);
  glDepthMask(depthMask);
  glBlendFuncSeparate((GLenum)bs, (GLenum)bd, (GLenum)bsa, (GLenum)bda);
  if (!depthTest) glDisable(GL_DEPTH_TEST);
  if (!blend) glDisable(GL_BLEND);
  if (cull) glEnable(GL_CULL_FACE);
}

bool worldRay(const Camera& cam, ivec2 view, vec2 pixel, dvec3& o, dvec3& d) {
  if (view.x <= 0 || view.y <= 0) return false;
  vec2 ndc(2.0f * pixel.x / view.x - 1.0f, 1.0f - 2.0f * pixel.y / view.y);
  if (std::abs(ndc.x) > 1 || std::abs(ndc.y) > 1) return false;
  double th = std::tan(cam.fovY * 0.5), aspect = view.x / (double)view.y;
  o = cam.pos;
  d = glm::normalize(cam.rot * glm::normalize(dvec3(ndc.x * th * aspect, ndc.y * th, -1.0)));
  return true;
}

Surface* pickWorld(dvec3 o, dvec3 d, double maxDist, vec2& px, double& dist) {
  Surface* hit = nullptr;
  double best = maxDist;
  for (auto& s : S().surfaces) {
    if (!s->alive || s->kind != SurfaceKind::World || !s->interactive || !hasVisibleDoc(s.get())) continue;
    dquat inv = glm::conjugate(s->rot);
    dvec3 lo = inv * (o - s->pos), ld = inv * d;
    if (ld.z > -1e-9) continue;   // from the front only
    double t = -lo.z / ld.z;
    if (t <= 0 || t >= best) continue;
    dvec3 h = lo + ld * t;
    if (std::abs(h.x) > s->sizeM.x * 0.5 || std::abs(h.y) > s->sizeM.y * 0.5) continue;
    best = t;
    hit = s.get();
    px = vec2((float)((h.x / s->sizeM.x + 0.5) * s->size.x), (float)((0.5 - h.y / s->sizeM.y) * s->size.y));
  }
  dist = best;
  return hit;
}

// ---- the view hook --------------------------------------------------------------------------------------------------
void viewHook(ViewTarget& vt, const Camera& cam, LocalPlayer* p) {
  if (!S().ready) return;
  CpuTimer timer;
  Engine& en = engine();
  for (auto& s : S().surfaces)   // world panels: documents into their textures, once a frame
    if (s->alive && s->kind == SurfaceKind::World && s->drawnFrame != en.frame && hasVisibleDoc(s.get())) {
      renderOffscreen(s.get(), s->size);
      s->drawnFrame = en.frame;
    }
  drawWorld(vt, cam);
  if (!p || !en.playing()) return;
  Surface* s = playerSurface(p->index, false);
  if (!s || !s->ctx) return;
  if (en.mode == Mode::Game && (p->rect.z != vt.size.x || p->rect.w != vt.size.y)) return;   // a smaller view: drawn on the window (drawScaledUi)
  updateSurface(s, vt.size, dpRatio(vt.size));
  if (hasVisibleDoc(s)) renderSurface(s, vt.outFbo, vt.size);
}

// ---- the colour-blind filter (Options > Accessibility), on each player's view after its UI ------------------------
struct FilterGl {
  u32 prog = 0, vao = 0, tmp = 0, tmpFbo = 0;
  ivec2 tmpSize{0};
  i64 mtime = -1;
  int uTex = -1, uKind = -1, uAmt = -1;
};
static FilterGl g_f;
static int g_filterKind = 0;
static float g_filterAmt = 1;

static bool filterProgram() {
  std::string file = paths::shader("colour_filter.glsl");
  i64 m = fileMTime(file);
  if (g_f.prog && m == g_f.mtime) return true;
  if (m == g_f.mtime) return false;
  g_f.mtime = m;
  std::string src, log;
  if (!readFile(file, src)) return false;
  u32 vs = compileStage(GL_VERTEX_SHADER, "#version 450 core\n#define VERTEX\n" + src, log);
  u32 fs = compileStage(GL_FRAGMENT_SHADER, "#version 450 core\n#define FRAGMENT\n" + src, log);
  if (!vs || !fs) {
    KERR("ui: colour_filter.glsl: %s", log.c_str());
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    return g_f.prog != 0;
  }
  u32 p = glCreateProgram();
  glAttachShader(p, vs);
  glAttachShader(p, fs);
  glLinkProgram(p);
  glDeleteShader(vs);
  glDeleteShader(fs);
  if (g_f.prog) glDeleteProgram(g_f.prog);
  g_f.prog = p;
  g_f.uTex = glGetUniformLocation(p, "uTex");
  g_f.uKind = glGetUniformLocation(p, "uKind");
  g_f.uAmt = glGetUniformLocation(p, "uAmt");
  if (!g_f.vao) glCreateVertexArrays(1, &g_f.vao);
  return true;
}

// the filter over `size` pixels of framebuffer `fbo` at `origin` (a view's outFbo, or the window when the view was
// drawn smaller than its rectangle and blitted up: then the UI is drawn on the window and the filter must follow it)
static void colourFilterApply(u32 fbo, ivec2 origin, ivec2 size, int player) {
  {   // the setting of the player whose view this is (split-screen players have their own)
    json k = options::get("access.colourFilter", player);
    std::string s = k.is_string() ? k.get<std::string>() : "none";
    g_filterKind = s == "protanopia" ? 1 : s == "deuteranopia" ? 2 : s == "tritanopia" ? 3 : 0;
    json a = options::get("access.filterStrength", player);
    g_filterAmt = a.is_number() ? a.get<float>() : 1.0f;
  }
  if (!g_filterKind || g_filterAmt <= 0.01f || size.x <= 0 || size.y <= 0 || !filterProgram()) return;
  if (!g_f.tmp || g_f.tmpSize != size) {
    if (g_f.tmp) glDeleteTextures(1, &g_f.tmp);
    if (g_f.tmpFbo) glDeleteFramebuffers(1, &g_f.tmpFbo);
    glCreateTextures(GL_TEXTURE_2D, 1, &g_f.tmp);
    glTextureStorage2D(g_f.tmp, 1, GL_RGBA8, size.x, size.y);
    glTextureParameteri(g_f.tmp, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(g_f.tmp, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCreateFramebuffers(1, &g_f.tmpFbo);
    glNamedFramebufferTexture(g_f.tmpFbo, GL_COLOR_ATTACHMENT0, g_f.tmp, 0);
    g_f.tmpSize = size;
  }
  GLint prevFbo = 0, prevProg = 0, prevVao = 0, vp[4];
  GLboolean depth = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBlitNamedFramebuffer(fbo, g_f.tmpFbo, origin.x, origin.y, origin.x + size.x, origin.y + size.y, 0, 0, size.x, size.y,
                         GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
  glGetIntegerv(GL_VIEWPORT, vp);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(origin.x, origin.y, size.x, size.y);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glUseProgram(g_f.prog);
  glBindVertexArray(g_f.vao);
  glBindTextureUnit(0, g_f.tmp);
  glUniform1i(g_f.uTex, 0);
  glUniform1i(g_f.uKind, g_filterKind);
  glUniform1f(g_f.uAmt, g_filterAmt);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram((GLuint)prevProg);
  glBindVertexArray((GLuint)prevVao);
  if (depth) glEnable(GL_DEPTH_TEST);
  if (blend) glEnable(GL_BLEND);
  if (scissor) glEnable(GL_SCISSOR_TEST);
}

void colourFilterHook(ViewTarget& vt, const Camera&, LocalPlayer* p) {
  Engine& en = engine();
  if (!p || !en.playing() || !vt.outTex || !vt.outFbo) return;
  // a view drawn smaller than its window rectangle (Options resolution scale): its UI goes on the window after the blit
  // (drawScaledUi), and the filter goes over both there
  if (en.mode == Mode::Game && (p->rect.z != vt.size.x || p->rect.w != vt.size.y)) return;
  colourFilterApply(vt.outFbo, ivec2(0), vt.size, p->index);
}

}  // namespace kosmos::uii

namespace kosmos::ui {
// game mode with a resolution scale below 1: the player's UI goes straight onto the window, crisp (app.cpp, after the
// view is blitted); rect is where the view went (x, y from the bottom-left). The colour filter follows it there.
void drawScaledUi(LocalPlayer& p, ivec4 rect) {
  using namespace uii;
  Engine& en = engine();
  if (!en.playing() || (p.rect.z == p.view.size.x && p.rect.w == p.view.size.y)) return;
  Surface* s = S().ready ? playerSurface(p.index, false) : nullptr;
  if (s && s->ctx && hasVisibleDoc(s)) {
    ivec2 size(rect.z, rect.w);
    updateSurface(s, size, dpRatio(size));
    GLint prev = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    s->gl->SetViewport(size.x, size.y, rect.x, rect.y);
    s->gl->BeginFrame();
    s->ctx->Render();
    s->gl->EndFrame();
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
  }
  if (en.mode == Mode::Game) colourFilterApply(0, ivec2(rect.x, rect.y), ivec2(rect.z, rect.w), p.index);   // (polish B: over the scaled view and its UI)
}
}  // namespace kosmos::ui

namespace kosmos::uii {

void releaseSurfaceGl(Surface* s) {
  if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
  if (s->tex) glDeleteTextures(1, &s->tex);
  s->fbo = s->tex = 0;
  s->texSize = ivec2(0);
}

void releaseRenderResources() {
  for (auto& s : S().surfaces) {
    if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
    if (s->tex) glDeleteTextures(1, &s->tex);
    s->fbo = s->tex = 0;
  }
  for (auto& [v, f] : g_w.viewFbo) glDeleteFramebuffers(1, &f);
  g_w.viewFbo.clear();
  if (g_w.prog) glDeleteProgram(g_w.prog);
  if (g_w.vao) glDeleteVertexArrays(1, &g_w.vao);
  g_w = WorldGl();
  if (g_f.prog) glDeleteProgram(g_f.prog);
  if (g_f.vao) glDeleteVertexArrays(1, &g_f.vao);
  if (g_f.tmp) glDeleteTextures(1, &g_f.tmp);
  if (g_f.tmpFbo) glDeleteFramebuffers(1, &g_f.tmpFbo);
  g_f = FilterGl();
}

}  // namespace kosmos::uii
