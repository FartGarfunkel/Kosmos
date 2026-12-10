// render_taa.cpp: temporal anti-aliasing (render_lighting.h; shader taa.glsl).
//  - taaBeginView jitters the projection by a Halton(2,3) sub-pixel offset (16 positions) and hands the previous
//    frame's un-jittered camera-relative view-projection to the lit shaders (FrameUbo) for motion vectors.
//  - taaGeometryTargets attaches two extra targets to the view's scene framebuffer: velocity (RG16F, cleared to
//    "none") and indirect light (RGBA16F, the AO pass's input). Shaders write them only where render.cpp turns their
//    colour masks on (lightingMrt), so passes from other subsystems never leave garbage there.
//  - taaResolve blends the HDR image (sky, clouds and particles included) with the reprojected history; pixels with no
//    motion of their own follow the planet (or flat world) under the camera: the terrain stays put on a turning,
//    orbiting planet. The result replaces hdrTex, so bloom, exposure and tonemapping see the anti-aliased image.
#include <algorithm>

#include "render_lighting.h"
#include "render_retro.h"

namespace kosmos {

namespace {

struct TaaView {
  ivec2 size{0};
  GLuint velocity = 0, indirect = 0;     // scene MRT attachments 1, 2
  bool cut = true;                       // (polishB) this frame started the history again (no motion blur)
  GLuint attachedFbo = 0;
  ivec2 histSize{0};
  GLuint hist[2] = {}, motion[2] = {};
  int cur = 0;
  bool valid = false;
  u32 index = 0;
  bool on = false;
  // the previous frame
  bool have = false;
  dvec3 prevCam{0};
  dquat prevRot{1, 0, 0, 0};
  mat4 prevP{1};
  u64 prevFrameEnt = ~0ull;
  dvec3 prevFramePos{0};
  dquat prevFrameRot{1, 0, 0, 0};
  double prevTime = 0;
  // this frame
  u64 frameEnt = 0;
  dvec3 framePos{0};
  dquat frameRot{1, 0, 0, 0};
  mat4 P{1};
};

// render scale: the 3D image is drawn into a smaller internal view and upscaled into the real one
struct ScaledView {
  ViewTarget lo;
  float scale = 1;         // current (dynamic resolution moves it)
  double lastChange = 0;
  GLuint easuTex = 0, easuFbo = 0;   // EASU's output (view size), sharpened into outTex
  ivec2 easuSize{0};
  int retroK = 1;          // (polishB) > 1: drawn at 1/k for a low-resolution retro look, blown up k x k (nearest)
};

struct TaaState {
  Shader resolve{"taa"}, easu{"fsr", "EASU"}, rcas{"fsr", "RCAS"};
  std::unordered_map<const ViewTarget*, TaaView> views;
  std::unordered_map<const ViewTarget*, ScaledView> scaled;
  PassTimer timer{"TAA resolve"}, tEasu{"FSR1 upscale (EASU + RCAS)"}, tRcas{"sharpen (RCAS)"};
};
TaaState* gT = nullptr;

float halton(u32 i, u32 b) {
  float f = 1, r = 0;
  while (i > 0) {
    f /= (float)b;
    r += f * (float)(i % b);
    i /= b;
  }
  return r;
}

GLuint makeTarget(GLenum fmt, ivec2 s, GLenum filter) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, fmt, s.x, s.y);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, filter);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, filter);
  glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}

// the frame things on the ground stand still in: the planet (or flat world) under the camera
void frameOf(const FrameCtx& f, u64& ent, dvec3& pos, dquat& rot) {
  ent = 0, pos = dvec3(0), rot = dquat(1, 0, 0, 0);
  if (!f.near) return;
  ent = f.near->entity;
  if (f.near->flat) pos = f.near->terrainPos, rot = f.near->terrainRot;
  else pos = f.near->center, rot = f.near->rot;
}

// camera-relative now -> last frame's camera-relative, through the frame of the ground (it turns and orbits)
mat4 frameReproj(const TaaView& v, const Camera& cam) {
  dmat3 A(1.0);
  dvec3 tr = cam.pos - v.prevCam;
  if (v.have && v.prevFrameEnt == v.frameEnt) {
    A = dmat3(glm::mat3_cast(v.prevFrameRot)) * glm::transpose(dmat3(glm::mat3_cast(v.frameRot)));
    tr = A * (cam.pos - v.framePos) + v.prevFramePos - v.prevCam;
  }
  mat4 Am = mat4(mat3(A));
  Am[3] = vec4(vec3(tr), 1);
  return Am;
}

}  // namespace

void taaInit(Renderer::Impl& I) {
  gT = new TaaState();
  for (Shader* s : {&gT->resolve, &gT->easu, &gT->rcas}) I.extraShaders.push_back(s);
}

void taaShutdown(Renderer::Impl& I) {
  if (!gT) return;
  for (auto& [vt, v] : gT->views) {
    GLuint t[] = {v.velocity, v.indirect, v.hist[0], v.hist[1], v.motion[0], v.motion[1]};
    glDeleteTextures(6, t);
  }
  for (auto& [vt, sv] : gT->scaled) {
    sv.lo.destroy();
    if (sv.easuTex) glDeleteTextures(1, &sv.easuTex);
    if (sv.easuFbo) glDeleteFramebuffers(1, &sv.easuFbo);
  }
  for (PassTimer* t : {&gT->timer, &gT->tEasu, &gT->tRcas}) t->destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : {&gT->resolve, &gT->easu, &gT->rcas}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gT;
  gT = nullptr;
}

// Bodies that move through the world on their own (far planets orbiting, turning): each one's last two transforms,
// shifted once per renderer frame (split-screen views of one frame agree), and from them the reprojection of a point
// on it from this view's camera-relative space to last frame's camera-relative space (motion vectors).
namespace {
struct BodyXf { u64 frame = 0; dvec3 curP{0}, prevP{0}; dquat curR{1, 0, 0, 0}, prevR{1, 0, 0, 0}; };
std::unordered_map<u64, BodyXf>& bodyXfs() {
  static std::unordered_map<u64, BodyXf> m;
  return m;
}
}  // namespace
mat4 taaBodyReproj(const FrameCtx& f, u64 key, dvec3 pos, dquat rot) {
  BodyXf& b = bodyXfs()[key];
  if (b.frame != f.frameNo) {
    if (b.frame + 1 == f.frameNo) b.prevP = b.curP, b.prevR = b.curR;
    else b.prevP = pos, b.prevR = rot;
    b.curP = pos, b.curR = rot, b.frame = f.frameNo;
    if (bodyXfs().size() > 256)   // (forget bodies not seen for a while)
      for (auto it = bodyXfs().begin(); it != bodyXfs().end();) it = it->second.frame + 60 < f.frameNo ? bodyXfs().erase(it) : std::next(it);
  }
  // prevRel = prevP - prevCam + prevR * inverse(curR) * (rel + cam - curP)
  dmat3 A = dmat3(glm::mat3_cast(b.prevR)) * glm::transpose(dmat3(glm::mat3_cast(b.curR)));
  dvec3 t = b.prevP - f.prevCamPos + A * (f.cam->pos - b.curP);
  mat4 M = mat4(mat3(A));
  M[3] = vec4(vec3(t), 1.0f);
  return M;
}

bool taaActive(const FrameCtx& f) {
  if (!gT) return false;
  auto it = gT->views.find(f.vt);
  return it != gT->views.end() && it->second.on;
}
vec2 taaJitterNdc(const FrameCtx& f) { return f.jitter; }
mat4 taaPrevViewProj(const FrameCtx& f) { return f.prevVP; }

void taaBeginView(Renderer::Impl& I, FrameCtx& f) {
  f.frameNo = I.frameNo;
  f.VPnoJitter = f.VP;
  f.prevVP = f.VP;
  f.prevCamPos = f.cam->pos;
  f.jitter = vec2(0);
  f.motion = false;
  if (!gT) return;
  const Camera& cam = *f.cam;
  const RenderSettings& rs = *f.rs;
  TaaView& v = gT->views[f.vt];
  v.P = cam.proj(f.aspect);
  frameOf(f, v.frameEnt, v.framePos, v.frameRot);
  v.on = rs.taa && !cam.ortho && rs.debugView == 0 && gT->resolve.prog != 0;
  bool retro = false;   // (polishB) a retro look's own low resolution: the history still smooths noise (rain, wind), but
  for (auto& [o, sv] : gT->scaled)   //   without jitter: edges held still as the PS1's were (a half-pixel wobble of
    retro |= &sv.lo == f.vt && sv.retroK > 1;   //   4x4-pixel blocks flickered)
  if (v.have) {
    f.prevVP = v.prevP * mat4(glm::transpose(mat3(glm::mat3_cast(v.prevRot))));
    f.prevCamPos = v.prevCam;
    f.frameDt = (float)std::clamp(f.sc->time - v.prevTime, 0.0, 0.25);
  }
  f.frameReproj = frameReproj(v, cam);
  if (!v.on) {
    v.valid = false;
    return;
  }
  // a camera cut (teleport, a new view, a jump of the FOV) starts the history again
  if (v.have) {
    dmat3 A = dmat3(glm::mat3_cast(v.prevFrameRot)) * glm::transpose(dmat3(glm::mat3_cast(v.frameRot)));
    dvec3 moved = A * (cam.pos - v.framePos) + v.prevFramePos - v.prevCam;
    if (v.prevFrameEnt != v.frameEnt || glm::length(moved) > 60.0 || std::abs(v.prevP[1][1] - v.P[1][1]) > 1e-3f * v.P[1][1])
      v.valid = false;
  }
  v.cut = !v.valid || !v.have;
  f.motion = true;
  v.index = v.index % 16 + 1;
  // (retro: jitter only while the camera moves - then the history smooths the big pixels' crawl - and none when it
  // holds still, where it only made edges wobble)
  bool moving = !v.have || glm::distance2(cam.pos, v.prevCam) > 1e-6 || std::abs(glm::dot(cam.rot, v.prevRot)) < 1.0 - 1e-9;
  vec2 j = retro && !moving ? vec2(0) : vec2(halton(v.index, 2) - 0.5f, halton(v.index, 3) - 0.5f) * 2.0f / vec2(f.vt->size);
  f.jitter = j;
  f.P[2][0] -= j.x;   // ndc.x = P00 x / -z - P20: the image moves by +j
  f.P[2][1] -= j.y;
  f.VP = f.P * f.V;
}

void lightingMrt(bool velocity, bool indirect) {
  GLboolean a = velocity ? GL_TRUE : GL_FALSE, b = indirect ? GL_TRUE : GL_FALSE;
  glColorMaski(1, a, a, a, a);
  glColorMaski(2, b, b, b, b);
}

void taaGeometryTargets(Renderer::Impl& I, FrameCtx& f) {
  (void)I;
  if (!gT) return;
  TaaView& v = gT->views[f.vt];
  ViewTarget& vt = *f.vt;
  if (v.size != vt.size || !v.velocity) {
    GLuint t[] = {v.velocity, v.indirect};
    glDeleteTextures(2, t);
    v.size = vt.size;
    v.velocity = makeTarget(GL_RG16F, vt.size, GL_NEAREST);
    v.indirect = makeTarget(GL_RGBA16F, vt.size, GL_NEAREST);
    v.attachedFbo = 0;
  }
  GLint att = 0;   // (the view's framebuffer is re-made on resize, and GL reuses names: ask what is attached)
  glGetNamedFramebufferAttachmentParameteriv(vt.fbo, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &att);
  if (v.attachedFbo != vt.fbo || (GLuint)att != v.velocity) {
    glNamedFramebufferTexture(vt.fbo, GL_COLOR_ATTACHMENT1, v.velocity, 0);
    glNamedFramebufferTexture(vt.fbo, GL_COLOR_ATTACHMENT2, v.indirect, 0);
    GLenum bufs[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    glNamedFramebufferDrawBuffers(vt.fbo, 3, bufs);
    v.attachedFbo = vt.fbo;
  }
  lightingMrt(true, true);
  float none[4] = {4096.0f, 4096.0f, 0, 0}, zero[4] = {0, 0, 0, 0};
  glClearNamedFramebufferfv(vt.fbo, GL_COLOR, 1, none);
  glClearNamedFramebufferfv(vt.fbo, GL_COLOR, 2, zero);
  lightingMrt(false, false);
}

GLuint lightingIndirectTex(const FrameCtx& f) {
  if (!gT) return 0;
  auto it = gT->views.find(f.vt);
  return it == gT->views.end() ? 0 : it->second.indirect;
}
GLuint taaMotionTex(const FrameCtx& f) {   // (polishB: motion blur, render_dof.cpp) after taaResolve
  if (!gT) return 0;
  auto it = gT->views.find(f.vt);
  return it == gT->views.end() || !it->second.on || it->second.cut ? 0 : it->second.motion[it->second.cur];
}
GLuint lightingVelocityTex(const FrameCtx& f) {
  if (!gT) return 0;
  auto it = gT->views.find(f.vt);
  return it == gT->views.end() ? 0 : it->second.velocity;
}

void taaResolve(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)I, (void)st;
  if (!gT) return;
  TaaView& v = gT->views[f.vt];
  if (!v.on) return;
  ViewTarget& vt = *f.vt;
  const Camera& cam = *f.cam;
  if (v.histSize != vt.size || !v.hist[0]) {
    GLuint t[] = {v.hist[0], v.hist[1], v.motion[0], v.motion[1]};
    glDeleteTextures(4, t);
    for (int i = 0; i < 2; i++) {
      v.hist[i] = makeTarget(GL_RGBA16F, vt.size, GL_LINEAR);
      v.motion[i] = makeTarget(GL_RG16F, vt.size, GL_NEAREST);
    }
    v.histSize = vt.size;
    v.valid = false;
  }
  gT->timer.begin();
  Shader& S = gT->resolve;
  glUseProgram(S.prog);
  int w = v.cur ^ 1;
  glProgramUniform2i(S.prog, S.loc("uSize"), vt.size.x, vt.size.y);
  S.set("uCamRot", mat3(glm::mat3_cast(cam.rot)));
  float th = std::tan(cam.fovY * 0.5f);
  S.set("uTan", vec2(th * f.aspect, th));
  S.set("uNear", cam.nearZ);
  S.set("uJitter", f.jitter);
  S.set("uReproj", f.prevVP * f.frameReproj);
  S.set("uPrevSky", f.prevVP);
  S.set("uValid", v.valid && v.have ? 1 : 0);
  S.set("uFeedback", 1.0f / 16.0f);
  glBindTextureUnit(0, vt.hdrTex);
  glBindTextureUnit(1, vt.depth);
  glBindTextureUnit(2, v.velocity);
  glBindTextureUnit(3, v.hist[v.cur]);
  glBindTextureUnit(4, v.motion[v.cur]);
  glBindImageTexture(0, v.hist[w], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
  glBindImageTexture(1, v.motion[w], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG16F);
  glDispatchCompute((vt.size.x + 7) / 8, (vt.size.y + 7) / 8, 1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
  glCopyImageSubData(v.hist[w], GL_TEXTURE_2D, 0, 0, 0, 0, vt.hdrTex, GL_TEXTURE_2D, 0, 0, 0, 0, vt.size.x, vt.size.y, 1);
  v.cur = w;
  v.valid = true;
  gT->timer.end();
}

void taaEndView(Renderer::Impl& I, FrameCtx& f) {
  (void)I;
  if (!gT) return;
  TaaView& v = gT->views[f.vt];
  v.have = true;
  v.prevCam = f.cam->pos;
  v.prevRot = f.cam->rot;
  v.prevP = v.P;
  v.prevFrameEnt = v.frameEnt;
  v.prevFramePos = v.framePos;
  v.prevFrameRot = v.frameRot;
  v.prevTime = f.sc->time;
}

// ---- render scale, dynamic resolution, FSR1 -----------------------------------------------------------------------
ViewTarget& taaRenderTarget(Renderer::Impl& I, ViewTarget& out, const RenderSettings& rs, double lastGpuMs, const Camera& cam) {
  (void)I;
  if (!gT || !gT->easu.prog || !gT->rcas.prog) return out;
  ScaledView& sv = gT->scaled[&out];
  sv.retroK = retroScale(cam, out.size);
  if (sv.retroK > 1) {   // (polishB) the retro look's own resolution (render_retro.cpp retroScale)
    sv.lo.resize((out.size + sv.retroK - 1) / sv.retroK);
    return sv.lo;
  }
  double now = nowSeconds();
  if (!rs.dynamicResolution) sv.scale = std::clamp(rs.renderScale, 0.5f, 1.0f);
  else if (now - sv.lastChange > 0.5 && lastGpuMs > 0) {
    // hold the GPU budget: step down at once when over it, creep back up when well under (no oscillation)
    float s = sv.scale;
    if (lastGpuMs > rs.gpuBudgetMs * 1.05) s *= std::sqrt((float)(rs.gpuBudgetMs / lastGpuMs));
    else if (lastGpuMs < rs.gpuBudgetMs * 0.75) s += 0.05f;
    s = std::clamp(std::round(s * 20.0f) / 20.0f, 0.5f, 1.0f);
    if (s != sv.scale) sv.scale = s, sv.lastChange = now;
  }
  if (sv.scale >= 0.999f) {
    if (sv.lo.size.x) sv.lo.destroy();
    return out;
  }
  ivec2 size = glm::max(ivec2(8), ivec2(glm::round(vec2(out.size) * sv.scale)) & ~1);
  sv.lo.resize(size);
  return sv.lo;
}

float taaRenderScale(const ViewTarget& out) {
  if (!gT) return 1;
  auto it = gT->scaled.find(&out);
  return it == gT->scaled.end() || !it->second.lo.size.x ? 1.0f : it->second.scale;
}

bool taaSharpens(const FrameCtx& f) {
  if (!gT || !gT->rcas.prog || f.rs->taaSharpness <= 0.0f || !taaActive(f)) return false;
  for (auto& [o, sv] : gT->scaled)
    if (&sv.lo == f.vt) return false;   // (the upscale sharpens instead)
  return true;
}

static void rcas(Renderer::Impl& I, GLuint src, GLuint dstFbo, ivec2 size, float sharpness) {
  Shader& R = gT->rcas;
  glUseProgram(R.prog);
  R.set("uSharp", std::exp2(-(1.0f - std::clamp(sharpness, 0.0f, 1.0f)) * 2.0f));   // 1 -> 0 stops, 0 -> 2 stops
  glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
  glViewport(0, 0, size.x, size.y);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glBindTextureUnit(0, src);
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

void taaSharpen(Renderer::Impl& I, FrameCtx& f) {
  gT->tRcas.begin();
  rcas(I, f.vt->ldrTex, f.vt->outFbo, f.vt->size, f.rs->taaSharpness);
  gT->tRcas.end();
}

void taaUpscale(Renderer::Impl& I, FrameCtx& f, ViewTarget& out) {
  ViewTarget& lo = *f.vt;
  ScaledView& sv = gT->scaled[&out];
  if (sv.retroK > 1) {   // (polishB) a retro look's low resolution: k x k screen pixels each, centred like retroPost
    int k = sv.retroK;
    ivec2 off = (out.size - lo.size * k) / 2;
    float black[4] = {0, 0, 0, 1};
    glClearNamedFramebufferfv(out.outFbo, GL_COLOR, 0, black);
    glBlitNamedFramebuffer(lo.outFbo, out.outFbo, 0, 0, lo.size.x, lo.size.y, off.x, off.y, off.x + lo.size.x * k, off.y + lo.size.y * k,
                           GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBlitNamedFramebuffer(lo.fbo, out.fbo, 0, 0, lo.size.x, lo.size.y, off.x, off.y, off.x + lo.size.x * k, off.y + lo.size.y * k,
                           GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    return;
  }
  gT->tEasu.begin();
  if (sv.easuSize != out.size || !sv.easuTex) {
    if (sv.easuTex) glDeleteTextures(1, &sv.easuTex);
    if (sv.easuFbo) glDeleteFramebuffers(1, &sv.easuFbo);
    sv.easuTex = makeTarget(GL_RGBA8, out.size, GL_LINEAR);
    glCreateFramebuffers(1, &sv.easuFbo);
    glNamedFramebufferTexture(sv.easuFbo, GL_COLOR_ATTACHMENT0, sv.easuTex, 0);
    sv.easuSize = out.size;
  }
  // FsrEasuCon: output pixel -> input pixel, and the gather offsets round 'F'
  vec2 in = vec2(lo.size), o = vec2(out.size);
  Shader& E = gT->easu;
  glUseProgram(E.prog);
  E.set("uCon0", vec4(in.x / o.x, in.y / o.y, 0.5f * in.x / o.x - 0.5f, 0.5f * in.y / o.y - 0.5f));
  E.set("uCon1", vec4(1.0f / in.x, 1.0f / in.y, 1.0f / in.x, -1.0f / in.y));
  E.set("uCon2", vec4(-1.0f / in.x, 2.0f / in.y, 1.0f / in.x, 2.0f / in.y));
  E.set("uCon3", vec4(0.0f, 4.0f / in.y, 0, 0));
  glBindFramebuffer(GL_FRAMEBUFFER, sv.easuFbo);
  glViewport(0, 0, out.size.x, out.size.y);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glBindTextureUnit(0, lo.outTex);
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  rcas(I, sv.easuTex, out.outFbo, out.size, std::max(f.rs->taaSharpness, 0.2f));
  // the 2D and world-UI passes depth-test against the view's depth: bring it up to size (nearest: no blended depths)
  glBlitNamedFramebuffer(lo.fbo, out.fbo, 0, 0, lo.size.x, lo.size.y, 0, 0, out.size.x, out.size.y, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
  gT->tEasu.end();
}

}  // namespace kosmos
