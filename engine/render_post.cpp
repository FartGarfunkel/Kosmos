// render_post.cpp: the steps after post.glsl (sky, oceans, atmospheres -> ViewTarget::hdrTex): bloom chain, eye
// adaptation (luminance histogram on the GPU, nothing read back), ACES tonemap, FXAA -> ViewTarget::outTex.
// Debug views skip bloom and eye adaptation (they should show raw values).
#include <algorithm>

#include "render_impl.h"
#include "render_lighting.h"

namespace kosmos {

struct ExposureState {   // std430 (shaders/exposure.glsl, tonemap.glsl)
  u32 hist[64];
  float exposure, avgLum, pad0, pad1;
};

void postInit(Renderer::Impl& I) {
  // persistently mapped: reading it is a plain memory read (a glGetBufferSubData here cost a full GPU sync per frame)
  GLbitfield fl = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
  glCreateBuffers(1, &I.expReadBuf);
  glNamedBufferStorage(I.expReadBuf, 16, nullptr, fl | GL_CLIENT_STORAGE_BIT);
  I.expReadPtr = glMapNamedBufferRange(I.expReadBuf, 0, 16, fl);
}
void postShutdown(Renderer::Impl& I) {
  if (I.expFence) glDeleteSync((GLsync)I.expFence);
  if (I.expReadPtr) glUnmapNamedBuffer(I.expReadBuf);
  glDeleteBuffers(1, &I.expReadBuf);
}

static ivec2 mipSize(ivec2 s, int level) { return glm::max(ivec2(1), ivec2(s.x >> (level + 1), s.y >> (level + 1))); }

void postResize(ViewTarget& vt) {
  ivec2 s = vt.size;
  auto tex = [&](GLenum fmt, ivec2 sz, int levels, GLuint& t) {
    glCreateTextures(GL_TEXTURE_2D, 1, &t);
    glTextureStorage2D(t, levels, fmt, sz.x, sz.y);
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  };
  tex(GL_RGBA16F, s, 1, vt.hdrTex);
  glCreateFramebuffers(1, &vt.hdrFbo);
  glNamedFramebufferTexture(vt.hdrFbo, GL_COLOR_ATTACHMENT0, vt.hdrTex, 0);
  tex(GL_RGBA8, s, 1, vt.ldrTex);
  glCreateFramebuffers(1, &vt.ldrFbo);
  glNamedFramebufferTexture(vt.ldrFbo, GL_COLOR_ATTACHMENT0, vt.ldrTex, 0);
  // bloom: half size down to ~8 px on the short side, at most 8 levels
  int levels = std::clamp((int)std::floor(std::log2((float)std::min(s.x, s.y))) - 3, 1, 8);
  vt.bloomLevels = levels;
  tex(GL_R11F_G11F_B10F, mipSize(s, 0), levels, vt.bloomTex);
  glCreateFramebuffers(levels, vt.bloomFbo);
  for (int i = 0; i < levels; i++) glNamedFramebufferTexture(vt.bloomFbo[i], GL_COLOR_ATTACHMENT0, vt.bloomTex, i);
  ExposureState e{};
  e.exposure = 1.0f;
  e.avgLum = 0.2f;
  glCreateBuffers(1, &vt.exposureBuf);
  glNamedBufferStorage(vt.exposureBuf, sizeof e, &e, GL_DYNAMIC_STORAGE_BIT);
  vt.exposureTime = 0;
}

void postDestroy(ViewTarget& vt) {
  GLuint fb[2] = {vt.hdrFbo, vt.ldrFbo};
  glDeleteFramebuffers(2, fb);
  if (vt.bloomLevels) glDeleteFramebuffers(vt.bloomLevels, vt.bloomFbo);
  GLuint t[3] = {vt.hdrTex, vt.ldrTex, vt.bloomTex};
  glDeleteTextures(3, t);
  if (vt.exposureBuf) glDeleteBuffers(1, &vt.exposureBuf);
  vt.hdrFbo = vt.ldrFbo = vt.hdrTex = vt.ldrTex = vt.bloomTex = vt.exposureBuf = 0;
  for (auto& b : vt.bloomFbo) b = 0;
  vt.bloomLevels = 0;
}

void postRun(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  ViewTarget& vt = *f.vt;
  const RenderSettings& rs = *f.rs;
  bool debug = rs.debugView != 0;
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  glBindVertexArray(I.emptyVao);

  // bloom: down the chain, then back up adding each level into the next bigger one
  bool bloom = rs.bloom && !debug && I.bloom.prog && vt.bloomLevels > 1;
  if (bloom) {
    Shader& B = I.bloom;
    glUseProgram(B.prog);
    int n = vt.bloomLevels;
    // sample exactly one level of the chain while drawing into another (no feedback loop)
    auto only = [&](int lvl) {
      glTextureParameteri(vt.bloomTex, GL_TEXTURE_BASE_LEVEL, lvl);
      glTextureParameteri(vt.bloomTex, GL_TEXTURE_MAX_LEVEL, lvl);
    };
    for (int i = 0; i < n; i++) {
      ivec2 src = i == 0 ? vt.size : mipSize(vt.size, i - 1), dst = mipSize(vt.size, i);
      glBindFramebuffer(GL_FRAMEBUFFER, vt.bloomFbo[i]);
      glViewport(0, 0, dst.x, dst.y);
      if (i == 0) glBindTextureUnit(0, vt.hdrTex);
      else {
        only(i - 1);
        glBindTextureUnit(0, vt.bloomTex);
      }
      B.set("uMode", i == 0 ? 0 : 1);
      B.set("uSrcTexel", 1.0f / vec2(src));
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    B.set("uMode", 2);
    B.set("uRadius", rs.bloomRadius);
    for (int i = n - 2; i >= 0; i--) {
      ivec2 src = mipSize(vt.size, i + 1), dst = mipSize(vt.size, i);
      glBindFramebuffer(GL_FRAMEBUFFER, vt.bloomFbo[i]);
      glViewport(0, 0, dst.x, dst.y);
      only(i + 1);
      glBindTextureUnit(0, vt.bloomTex);
      B.set("uSrcTexel", 1.0f / vec2(src));
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glDisable(GL_BLEND);
    glTextureParameteri(vt.bloomTex, GL_TEXTURE_BASE_LEVEL, 0);
    glTextureParameteri(vt.bloomTex, GL_TEXTURE_MAX_LEVEL, n - 1);
  }

  // eye adaptation: histogram -> exposure, all on the GPU (the tonemap reads it from the same buffer)
  bool autoExp = rs.autoExposure && !debug && I.expHist.prog && I.expAvg.prog;
  if (autoExp) {
    double now = nowSeconds();
    float dt = vt.exposureTime > 0 ? (float)std::clamp(now - vt.exposureTime, 0.0, 0.5) : 10.0f;   // first frame: settle at once
    vt.exposureTime = now;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, vt.exposureBuf);
    Shader& H = I.expHist;
    glUseProgram(H.prog);
    glBindTextureUnit(0, vt.hdrTex);
    glBindTextureUnit(1, vt.depth);
    glProgramUniform2i(H.prog, H.loc("uSize"), vt.size.x, vt.size.y);
    H.set("uSkyWeight", skyCameraInAir(f) ? 1.0f : 0.25f);   // under a sky it counts fully (render_sky.cpp)
    glDispatchCompute((vt.size.x / 2 + 15) / 16, (vt.size.y / 2 + 15) / 16, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    Shader& A = I.expAvg;
    glUseProgram(A.prog);
    A.set("uKey", rs.exposureKey);
    A.set("uMinExp", std::exp2(rs.exposureMinEV));
    A.set("uMaxExp", std::exp2(rs.exposureMaxEV));
    A.set("uAdapt", 1.0f - std::exp(-dt * rs.adaptSpeed));
    A.set("uAdaptK", 0.85f);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  }
  // the exposure for the stats panel: read a frame late from a copy, never stalls on this frame's work
  if (I.expReadPtr) {
    GLsync& fence = (GLsync&)I.expFence;
    GLint status = GL_UNSIGNALED;
    if (fence) glGetSynciv(fence, GL_SYNC_STATUS, 1, nullptr, &status);
    if (fence && status == GL_SIGNALED) {
      I.lastExposure = ((const float*)I.expReadPtr)[0];
      glDeleteSync(fence);
      fence = nullptr;
    }
    if (!fence && vt.exposureBuf && autoExp) {
      glCopyNamedBufferSubData(vt.exposureBuf, I.expReadBuf, offsetof(ExposureState, exposure), 0, 8);
      fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    st.exposure = autoExp ? I.lastExposure * rs.exposure : rs.exposure;
  }

  // tonemap (+ luma for FXAA)
  bool fxaa = rs.fxaa && I.fxaa.prog && !taaActive(f);   // (TAA replaces it)
  bool sharpen = !fxaa && taaSharpens(f);                 // after TAA: RCAS (render_taa.cpp)
  glBindFramebuffer(GL_FRAMEBUFFER, fxaa || sharpen ? vt.ldrFbo : vt.outFbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  Shader& T = I.tonemap;
  glUseProgram(T.prog);
  glBindTextureUnit(0, vt.hdrTex);
  glBindTextureUnit(1, vt.bloomTex);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, vt.exposureBuf);
  T.set("uExposure", rs.exposure);
  T.set("uAuto", autoExp ? 1 : 0);
  T.set("uBloomOn", bloom ? 1 : 0);
  T.set("uBloomStrength", rs.bloomStrength);
  T.set("uTime", (float)std::fmod(f.sc->time, 10000.0));
  lookTonemapUniforms(I, f, T);   // tonemapper, grade, sun rays, flare, vignette (render_look.cpp)
  glDrawArrays(GL_TRIANGLES, 0, 3);
  if (fxaa) {
    glBindFramebuffer(GL_FRAMEBUFFER, vt.outFbo);
    Shader& F = I.fxaa;
    glUseProgram(F.prog);
    glBindTextureUnit(0, vt.ldrTex);
    F.set("uTexel", 1.0f / vec2(vt.size));
    glDrawArrays(GL_TRIANGLES, 0, 3);
  } else if (sharpen) taaSharpen(I, f);
}

}  // namespace kosmos
