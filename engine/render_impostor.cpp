// render_impostor.cpp: octahedral impostors for far models (shaders/impostor.glsl). A model that stays small on screen
// (under impostorPx pixels of projected radius) is drawn as a single card: the first time one is needed the model is
// pictured from 8 x 8 directions spread over the sphere (octahedral layout, one 128 px cell each) into a colour +
// coverage atlas and a normal atlas; each card then shows the cell nearest to the direction the camera sees it from,
// lit by the sun (with shadows) and the sky light. Cards swap with the model's coarsest level with the same dithered
// cross-fade as the levels (render_pbr.cpp). Skinned and alpha-blended models never use impostors.
// Ideas after Wicked Engine's impostor system (MIT, Copyright (c) Turanszki Janos) and octahedral impostors (Ryan
// Brucks); the code is Kosmos's own.
#include <algorithm>

#include "assets.h"
#include "render_lighting.h"

namespace kosmos {

namespace {
constexpr int CELLS = 8, CELL_PX = 128, ATLAS = CELLS * CELL_PX, LEVELS = 5;
struct Imp {
  GLuint albedo = 0, normal = 0;
  u64 version = ~0ull;
  bool ok = false;
};
struct Card {
  vec4 posSize, rot, fade;
};
struct ImpState {
  Shader bake{"impostor", "BAKE"}, draw{"impostor"};
  std::unordered_map<const Model*, Imp> imps;
  std::unordered_map<const Model*, std::vector<Card>> cards;   // this view's
  GLuint fbo = 0, depth = 0, buf = 0;
  size_t cap = 0;
  int drawn = 0, baked = 0;
  PassTimer timer{"impostors (far model cards)"};
};
ImpState* gI = nullptr;

vec3 octDecode(vec2 p) {
  vec3 n(p.x, 1.0f - std::abs(p.x) - std::abs(p.y), p.y);
  if (n.y < 0) {
    float x = n.x, z = n.z;
    n.x = (1.0f - std::abs(z)) * (x >= 0 ? 1.0f : -1.0f);
    n.z = (1.0f - std::abs(x)) * (z >= 0 ? 1.0f : -1.0f);
  }
  return glm::normalize(n);
}

bool bakeModel(Renderer::Impl& I, const Model& m, Imp& imp) {
  auto& S = *gI;
  if (!S.bake.prog || !m.vbo) return false;
  if (!imp.albedo) {
    for (GLuint* t : {&imp.albedo, &imp.normal}) {
      glCreateTextures(GL_TEXTURE_2D, 1, t);
      glTextureStorage2D(*t, LEVELS, GL_RGBA8, ATLAS, ATLAS);
      glTextureParameteri(*t, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTextureParameteri(*t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTextureParameteri(*t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTextureParameteri(*t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
  }
  if (!S.fbo) {
    glCreateFramebuffers(1, &S.fbo);
    glCreateTextures(GL_TEXTURE_2D, 1, &S.depth);
    glTextureStorage2D(S.depth, 1, GL_DEPTH_COMPONENT32F, ATLAS, ATLAS);
    glNamedFramebufferTexture(S.fbo, GL_DEPTH_ATTACHMENT, S.depth, 0);
  }
  glNamedFramebufferTexture(S.fbo, GL_COLOR_ATTACHMENT0, imp.albedo, 0);
  glNamedFramebufferTexture(S.fbo, GL_COLOR_ATTACHMENT1, imp.normal, 0);
  GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
  glNamedFramebufferDrawBuffers(S.fbo, 2, bufs);
  float zero[4] = {0, 0, 0, 0}, nz[4] = {0.5f, 0.5f, 1, 0}, one = 1;
  glClearNamedFramebufferfv(S.fbo, GL_COLOR, 0, zero);
  glClearNamedFramebufferfv(S.fbo, GL_COLOR, 1, nz);
  glClearNamedFramebufferfv(S.fbo, GL_DEPTH, 0, &one);
  glBindFramebuffer(GL_FRAMEBUFFER, S.fbo);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LESS);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  Shader& B = S.bake;
  glUseProgram(B.prog);
  glBindVertexArray(I.modelVao);
  glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
  glVertexArrayElementBuffer(I.modelVao, m.ibo);
  vec3 c = (m.bmin + m.bmax) * 0.5f;
  float R = std::max(glm::length(m.bmax - m.bmin) * 0.5f, 1e-3f);
  for (int gy = 0; gy < CELLS; gy++)
    for (int gx = 0; gx < CELLS; gx++) {
      vec3 dc = octDecode((vec2(gx, gy) + 0.5f) / float(CELLS) * 2.0f - 1.0f);
      vec3 up0 = std::abs(dc.y) < 0.99f ? vec3(0, 1, 0) : vec3(0, 0, 1);
      vec3 rx = glm::normalize(glm::cross(up0, dc)), ry = glm::cross(dc, rx);
      mat4 V(1);   // clip = (rx.(p-c)/R, ry.(p-c)/R, (R - dc.(p-c))/2R, 1)
      for (int k = 0; k < 3; k++) V[k][0] = rx[k] / R, V[k][1] = ry[k] / R, V[k][2] = -dc[k] / (2 * R), V[k][3] = 0;
      V[3] = vec4(-glm::dot(rx, c) / R, -glm::dot(ry, c) / R, (R + glm::dot(dc, c)) / (2 * R), 1);
      B.set("uViewProj", V);
      glViewport(gx * CELL_PX, gy * CELL_PX, CELL_PX, CELL_PX);
      for (int ni : m.drawNodes) {
        const ModelNode& n = m.nodes[ni];
        B.set("uNode", n.global);
        for (auto& pr : m.meshes[n.mesh].prims) {
          const PbrMaterial* mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? &m.materials[pr.material] : nullptr;
          if (mat && mat->alpha == AlphaMode::Blend) continue;
          B.set("uBaseColor", mat ? mat->baseColor : vec4(0.8f, 0.8f, 0.8f, 1));
          bool tex = mat && mat->baseTex && mat->baseTex->id;
          B.set("uHasBase", tex ? 1 : 0);
          B.set("uCutoff", mat && mat->alpha == AlphaMode::Mask ? mat->alphaCutoff : 0.0f);
          glBindTextureUnit(0, tex ? mat->baseTex->id : I.whiteTex);
          glDrawElementsBaseVertex(GL_TRIANGLES, pr.indexCount, GL_UNSIGNED_INT, (void*)(uintptr_t)(pr.firstIndex * 4), pr.baseVertex);
        }
      }
    }
  glGenerateTextureMipmap(imp.albedo);
  glGenerateTextureMipmap(imp.normal);
  imp.version = m.version;
  imp.ok = true;
  S.baked++;
  return true;
}
}  // namespace

void impostorInit(Renderer::Impl& I) {
  gI = new ImpState();
  I.extraShaders.push_back(&gI->bake);
  I.extraShaders.push_back(&gI->draw);
}
void impostorShutdown(Renderer::Impl& I) {
  if (!gI) return;
  for (auto& [m, imp] : gI->imps) {
    GLuint t[2] = {imp.albedo, imp.normal};
    glDeleteTextures(2, t);
  }
  if (gI->fbo) glDeleteFramebuffers(1, &gI->fbo);
  if (gI->depth) glDeleteTextures(1, &gI->depth);
  if (gI->buf) glDeleteBuffers(1, &gI->buf);
  gI->timer.destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : {&gI->bake, &gI->draw}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gI;
  gI = nullptr;
}

bool impostorAllowed(const Model& m) {
  if (!gI || !gI->draw.prog || m.skinned || m.jointCount > 0) return false;
  for (auto& mat : m.materials)
    if (mat.alpha == AlphaMode::Blend) return false;
  return true;
}
void impostorBegin() {
  if (gI)
    for (auto& [m, v] : gI->cards) v.clear();
}
// a card for an instance: its bounds' centre (camera-relative), radius, rotation, LOD dither (presence, finer's)
void impostorAdd(const Model* m, vec3 centerRel, float radius, quat rot, float fadeA, float fadeB) {
  if (!gI) return;
  gI->cards[m].push_back({vec4(centerRel, radius), vec4(rot.x, rot.y, rot.z, rot.w), vec4(fadeA, fadeB, 0, 0)});
}

// the cards, after the opaque models (into the bound scene framebuffer; restores its state)
void impostorDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  if (!gI) return;
  auto& S = *gI;
  S.drawn = 0;
  bool any = false;
  for (auto& [m, v] : S.cards) any |= !v.empty();
  if (!any || !S.draw.prog) return;
  S.timer.begin();
  // pictures first (once per model and version), then back to the view
  for (auto& [m, v] : S.cards) {
    if (v.empty()) continue;
    Imp& imp = S.imps[m];
    if (!imp.ok || imp.version != m->version) bakeModel(I, *m, imp);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, f.vt->fbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  lightingMrt(false, true);   // (colour + the sky light share for AO; no motion vectors)
  Shader& D = S.draw;
  glUseProgram(D.prog);
  pbrBindFrame(I);
  D.set("uViewProj", f.VP);
  D.set("uPlanetCenter", f.planetCenter);
  glBindVertexArray(I.emptyVao);
  for (auto& [m, v] : S.cards) {
    if (v.empty()) continue;
    Imp& imp = S.imps[m];
    if (!imp.ok) continue;
    size_t bytes = v.size() * sizeof(Card);
    if (bytes > S.cap) {
      if (S.buf) glDeleteBuffers(1, &S.buf);
      S.cap = std::max<size_t>(bytes * 2, 64 << 10);
      glCreateBuffers(1, &S.buf);
      glNamedBufferStorage(S.buf, S.cap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(S.buf, 0, bytes, v.data());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 27, S.buf);
    glBindTextureUnit(0, imp.albedo);
    glBindTextureUnit(1, imp.normal);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)v.size());
    st.drawCalls++;
    st.triangles += v.size() * 2;
    S.drawn += (int)v.size();
  }
  glEnable(GL_CULL_FACE);
  S.timer.end();
}

json impostorStats() {
  if (!gI) return json::object();
  return json{{"cards", gI->drawn}, {"baked", gI->baked}, {"models", (int)gI->imps.size()}, {"gpuMs", gI->timer.ms}};
}

}  // namespace kosmos
