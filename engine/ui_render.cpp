// ui_render.cpp: drawing the game UI. Each surface's RmlUi context is drawn by its own RmlUi OpenGL 3 renderer
// (third_party/rmlui/Backends, patched to composite into the framebuffer bound at BeginFrame):
//  - a local player's screen UI straight into that player's view (the tonemapped RGBA8 output), so split-screen,
//    the editor's play viewport, screenshots and Run in window all show it;
//  - a world-space panel into its own texture (mipmapped), then onto a quad in every view, depth-tested against the
//    view's scene depth (shaders/ui_world.glsl).
#include <glad/gl.h>
#include <stb_image.h>

#include "ui_internal.h"

namespace kosmos::uii {

// ---- images: PNG/JPG/TGA/BMP through stb, premultiplied as RmlUi expects -------------------------------------------
Rml::TextureHandle GlRenderer::LoadTexture(Rml::Vector2i& dims, const Rml::String& source) {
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
  std::string src, log;
  if (!readFile(g_w.file, src)) {
    KERR("ui: %s missing", g_w.file.c_str());
    return false;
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
  if (!g_w.vao) glCreateVertexArrays(1, &g_w.vao);
  return true;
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
  for (Surface* s : panels) {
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
  updateSurface(s, vt.size, dpRatio(vt.size));
  if (hasVisibleDoc(s)) renderSurface(s, vt.outFbo, vt.size);
}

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
}

}  // namespace kosmos::uii
