// render_dof.cpp: motion blur and depth of field (shaders/dof_blur.glsl), after TAA on the view's HDR image.
//  - Motion blur (RenderSettings.motionBlur, on in the High and Ultra presets): along TAA's per-pixel motion, scaled by
//    the shutter (motionBlurShutter x the camera's motionBlur); needs TAA (its motion field).
//  - Depth of field (RenderSettings.dof allows it, on in High and Ultra): only for a camera with a focus distance
//    (Camera::focusDistance, the Camera component's; else RenderSettings.dofFocus; < 0 focuses on the middle of the
//    view), f-stop from the camera or dofFStop; the lens's focal length follows the field of view (24 mm sensor).
#include <algorithm>
#include <unordered_map>

#include "render_lighting.h"

namespace kosmos {

namespace {
struct DofState {
  Shader mb{"dof_blur", "MOTION"}, dof{"dof_blur", "DOF"};
  struct Scratch { GLuint tex = 0; ivec2 size{0}; };
  std::unordered_map<const ViewTarget*, Scratch> scratch;
  PassTimer tMb{"motion blur"}, tDof{"depth of field"};
  bool warm = false;
};
DofState* gD = nullptr;

GLuint scratchFor(const ViewTarget& vt) {
  auto& s = gD->scratch[&vt];
  if (s.size != vt.size || !s.tex) {
    if (s.tex) glDeleteTextures(1, &s.tex);
    glCreateTextures(GL_TEXTURE_2D, 1, &s.tex);
    glTextureStorage2D(s.tex, 1, GL_RGBA16F, vt.size.x, vt.size.y);
    float z[4] = {0, 0, 0, 0};
    glClearTexImage(s.tex, 0, GL_RGBA, GL_FLOAT, z);   // (its memory committed now, not at the first blur)
    s.size = vt.size;
  }
  return s.tex;
}
}  // namespace

void dofInit(Renderer::Impl& I) {
  gD = new DofState();
  I.extraShaders.push_back(&gD->mb);
  I.extraShaders.push_back(&gD->dof);
}
void dofShutdown(Renderer::Impl& I) {
  if (!gD) return;
  for (auto& [vt, s] : gD->scratch)
    if (s.tex) glDeleteTextures(1, &s.tex);
  gD->tMb.destroy();
  gD->tDof.destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : {&gD->mb, &gD->dof}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gD;
  gD = nullptr;
}

// (polishB) both programs run once on an 8x8 target as soon as they exist, so a driver that compiles on first use does
// it at load, not mid-game. (The 1-14 ms the "motion blur" timer showed on the first move was not the pass: timestamps
// are not fenced, and a camera jump's heavy shadow/terrain work before it lands between them; measured with glFinish
// the first real dispatch takes 0.18 ms.)
static void warmUp(Renderer::Impl& I) {
  if (gD->warm || !gD->mb.prog || !gD->dof.prog) return;
  gD->warm = true;
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, GL_RGBA16F, 8, 8);
  for (Shader* S : {&gD->mb, &gD->dof}) {
    glUseProgram(S->prog);
    glBindTextureUnit(0, I.whiteTex);
    glBindTextureUnit(1, I.whiteTex);
    glBindTextureUnit(2, I.whiteTex);
    glBindImageTexture(0, t, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glProgramUniform2i(S->prog, S->loc("uSize"), 8, 8);
    glDispatchCompute(1, 1, 1);
  }
  glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glDeleteTextures(1, &t);
}

void dofMotionBlurRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)I, (void)st;
  if (!gD) return;
  warmUp(I);
  ViewTarget& vt = *f.vt;
  const RenderSettings& rs = *f.rs;
  const Camera& cam = *f.cam;
  if (rs.debugView != 0 || cam.ortho) return;
  if (rs.motionBlur || rs.dof) scratchFor(vt);   // (made with the view, not mid-game the first time something moves)
  GLuint motion = taaMotionTex(f);
  float shutter = rs.motionBlurShutter * cam.motionBlur;
  // (nothing moved: no pass) the camera against last frame's, or a model that moved or animates
  bool camMoved = glm::distance2(f.prevCamPos, cam.pos) > 1e-8;   // (views are camera-relative: VP holds the turn only)
  for (int c = 0; c < 4 && !camMoved; c++)
    for (int r = 0; r < 4; r++) camMoved |= std::abs(f.prevVP[c][r] - f.VPnoJitter[c][r]) > 1e-5f * (1.0f + std::abs(f.VPnoJitter[c][r]));
  bool mb = rs.motionBlur && motion && shutter > 0 && gD->mb.prog && (camMoved || f.movingModels);
  float focus = cam.focusDistance != 0 ? cam.focusDistance : rs.dofFocus;
  bool dof = rs.dof && focus != 0 && gD->dof.prog;
  if (!mb && !dof) return;
  GLuint tmp = scratchFor(vt);
  ivec3 groups((vt.size.x + 7) / 8, (vt.size.y + 7) / 8, 1);
  auto run = [&](Shader& S) {
    glBindTextureUnit(0, vt.hdrTex);
    glBindTextureUnit(1, vt.depth);
    glBindImageTexture(0, tmp, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glProgramUniform2i(S.prog, S.loc("uSize"), vt.size.x, vt.size.y);
    S.set("uNear", cam.nearZ);
    glDispatchCompute(groups.x, groups.y, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glCopyImageSubData(tmp, GL_TEXTURE_2D, 0, 0, 0, 0, vt.hdrTex, GL_TEXTURE_2D, 0, 0, 0, 0, vt.size.x, vt.size.y, 1);
  };
  float scale = vt.size.y / 1080.0f;   // (blur sizes are set for 1080 lines)
  if (mb) {
    gD->tMb.begin();
    Shader& S = gD->mb;
    glUseProgram(S.prog);
    glBindTextureUnit(2, motion);
    S.set("uShutter", shutter);
    S.set("uMaxPx", 48.0f * scale);
    run(S);
    gD->tMb.end();
  }
  if (dof) {
    gD->tDof.begin();
    Shader& S = gD->dof;
    glUseProgram(S.prog);
    const float sensor = 0.024f;
    float fl = sensor * 0.5f / std::tan(cam.fovY * 0.5f);   // focal length (m)
    float N = std::max(0.5f, cam.fStop > 0 ? cam.fStop : rs.dofFStop);
    S.set("uFocus", focus);
    S.set("uFocal", fl);
    S.set("uLensK", fl * fl / (N * sensor) * vt.size.y);
    S.set("uMaxCoc", std::max(2.0f, 16.0f * scale));
    run(S);
    gD->tDof.end();
  }
}

}  // namespace kosmos
