// render_ao.cpp: ground-truth ambient occlusion (with bent normals) and contact shadows (render_lighting.h; shader
// gtao.glsl). Runs once the opaque geometry and decals are drawn, before the transparent models and the sky pass:
//   1. half-resolution view depth;
//   2. GTAO at half resolution (2-4 slices, 6 steps; its noise turns every frame and TAA averages it);
//   3. a full-resolution composite, in place on the scene colour: the sky light every lit shader also wrote to the
//      indirect target (lighting.glsl outIndirect) is removed where it is occluded, so AO never darkens sunlight;
//      the bent normal tints what is left (a crevice sees the horizon's light, not the zenith's); then contact shadows
//      take the sun's share away where a short ray toward the sun hits the depth buffer.
#include <algorithm>

#include "render_lighting.h"

namespace kosmos {

namespace {
struct AoView {
  ivec2 size{0}, half{0};
  GLuint z = 0, ao = 0;
  u32 frame = 0;
};
struct AoState {
  Shader depth{"gtao", "DEPTH"}, gtao{"gtao", "GTAO"}, comp{"gtao", "COMPOSITE"};
  std::unordered_map<const ViewTarget*, AoView> views;
  PassTimer tGtao{"GTAO (half res)"}, tComp{"AO + contact shadow composite"};
};
AoState* gA = nullptr;

GLuint makeTex(GLenum fmt, ivec2 s) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, fmt, s.x, s.y);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}
}  // namespace

void aoInit(Renderer::Impl& I) {
  gA = new AoState();
  for (Shader* s : {&gA->depth, &gA->gtao, &gA->comp}) I.extraShaders.push_back(s);
}

void aoShutdown(Renderer::Impl& I) {
  if (!gA) return;
  for (auto& [vt, v] : gA->views) {
    GLuint t[] = {v.z, v.ao};
    glDeleteTextures(2, t);
  }
  for (PassTimer* t : {&gA->tGtao, &gA->tComp}) t->destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : {&gA->depth, &gA->gtao, &gA->comp}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gA;
  gA = nullptr;
}

void aoRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)st;
  if (!gA) return;
  const RenderSettings& rs = *f.rs;
  const Camera& cam = *f.cam;
  bool ao = rs.ao && gA->depth.prog && gA->gtao.prog && (rs.debugView == 0 || rs.debugView == 3);
  bool contact = rs.contactShadows && f.hasSun && rs.debugView == 0 && f.sunRadiance != vec3(0);
  GLuint indirect = lightingIndirectTex(f);
  if ((!ao && !contact) || !gA->comp.prog || !indirect || cam.ortho) return;
  AoView& v = gA->views[f.vt];
  ViewTarget& vt = *f.vt;
  if (v.size != vt.size || !v.z) {
    GLuint t[] = {v.z, v.ao};
    glDeleteTextures(2, t);
    v.size = vt.size;
    v.half = glm::max(ivec2(1), (vt.size + 1) / 2);
    v.z = makeTex(GL_R32F, v.half);
    v.ao = makeTex(GL_RGBA8, v.half);
    glTextureParameteri(v.z, GL_TEXTURE_MIN_FILTER, GL_LINEAR);   // (taps between texels: a smooth horizon)
    glTextureParameteri(v.z, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }
  v.frame++;
  float th = std::tan(cam.fovY * 0.5f);
  vec2 tanv(th * f.aspect, th);
  mat3 camRot = mat3(glm::mat3_cast(cam.rot));
  auto common = [&](Shader& S, ivec2 size) {
    glUseProgram(S.prog);
    glProgramUniform2i(S.prog, S.loc("uSize"), size.x, size.y);
    glProgramUniform2i(S.prog, S.loc("uFull"), vt.size.x, vt.size.y);
    S.set("uTan", tanv);
    S.set("uNear", cam.nearZ);
    S.set("uJitter", f.jitter);
  };
  if (ao) {
    gA->tGtao.begin();
    common(gA->depth, v.half);
    glBindTextureUnit(0, vt.depth);
    glBindImageTexture(0, v.z, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    glDispatchCompute((v.half.x + 7) / 8, (v.half.y + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    Shader& G = gA->gtao;
    common(G, v.half);
    static const float slices[3] = {2, 3, 4}, steps[3] = {4, 6, 8};
    int q = std::clamp(rs.aoQuality, 0, 2);
    G.set("uCamRot", camRot);
    G.set("uRadius", std::max(0.05f, rs.aoRadius));
    G.set("uProjScale", 0.5f * (float)v.half.y / th);
    G.set("uSlices", slices[q]);
    G.set("uSteps", steps[q]);
    G.set("uFrame", (int)v.frame);
    G.set("uIntensity", std::clamp(rs.aoStrength, 0.0f, 2.0f));
    glBindTextureUnit(0, v.z);
    glBindImageTexture(0, v.ao, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glDispatchCompute((v.half.x + 7) / 8, (v.half.y + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    gA->tGtao.end();
  }
  gA->tComp.begin();
  Shader& C = gA->comp;
  common(C, vt.size);
  C.set("uCamRot", camRot);
  C.set("uAoOn", ao ? 1 : 0);
  C.set("uContact", contact ? 1 : 0);
  C.set("uSunView", glm::transpose(camRot) * f.sunDir);
  C.set("uFrame", (int)v.frame);
  C.set("uDebug", rs.debugView);
  glBindTextureUnit(0, vt.depth);
  glBindTextureUnit(1, v.z);
  glBindTextureUnit(2, v.ao);
  glBindTextureUnit(3, indirect);
  glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT);
  glBindImageTexture(0, vt.color, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
  glDispatchCompute((vt.size.x + 7) / 8, (vt.size.y + 7) / 8, 1);
  glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  gA->tComp.end();
  // back to the scene's state for the transparent models (render.cpp)
  glBindFramebuffer(GL_FRAMEBUFFER, vt.fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  (void)I;
}

}  // namespace kosmos
