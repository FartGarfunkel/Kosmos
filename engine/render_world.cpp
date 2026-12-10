// render_world.cpp: draws the world-building batches (world_render.h): scatter tiles (grass, trees, rocks, glTF props)
// and spline meshes (roads, rivers, rails), lit like the terrain (sun + cascades + clustered lights) and casting into
// every shadow map. Called by render.cpp (worldPrepare after the lights, worldDraw after the opaque models) and
// render_pbr.cpp (worldShadows inside every cascade/spot shadow pass). Shader: shaders/worldmesh.glsl.
#include <algorithm>

#include "assets.h"
#include "environment.h"
#include "render_impl.h"
#include "world_render.h"

namespace kosmos {

namespace {

struct WGpuMesh {
  GLuint vbo = 0, ibo = 0;
  u32 count = 0;
  size_t bytes = 0;
  bool live = false;
};
struct WGpuInst {
  GLuint buf = 0;
  u32 count = 0;
  size_t bytes = 0;
  bool live = false;
};
struct WState {
  std::vector<WGpuMesh> meshes{1};
  std::vector<WGpuInst> insts{1};
  std::vector<u32> freeMesh, freeInst;
  std::vector<WSource> sources;
  std::vector<WBatch> batches;     // this view's
  GLuint vao = 0, single = 0;      // WVertex layout; one identity instance
  Shader mesh{"worldmesh"}, model{"worldmesh", "MODEL"}, meshShadow{"worldmesh", "SHADOW"}, modelShadow{"worldmesh", "MODEL SHADOW"};
  bool compiled = false;
  double nextPoll = 0;
  size_t gpuBytes = 0;
  WorldRenderStats stats;
  WindSettings wind;
};
WState& W() {
  static WState s;
  return s;
}

Shader* shaders(WState& w, int i);
const int kWorldSetReg = (addShaderSet([](std::vector<Shader*>& out) {   // (polish B: start-up compile and count, render.cpp)
  for (int i = 0; i < 4; i++) out.push_back(shaders(W(), i));
}), 0);
Shader* shaders(WState& w, int i) {
  Shader* s[] = {&w.mesh, &w.model, &w.meshShadow, &w.modelShadow};
  return s[i];
}

bool ensureGl(Renderer::Impl& I) {
  WState& w = W();
  if (!w.vao) {
    glCreateVertexArrays(1, &w.vao);
    auto attr = [&](int loc, int n, GLenum type, bool norm, int off, bool integer = false) {
      glEnableVertexArrayAttrib(w.vao, loc);
      if (integer) glVertexArrayAttribIFormat(w.vao, loc, n, type, off);
      else glVertexArrayAttribFormat(w.vao, loc, n, type, norm, off);
      glVertexArrayAttribBinding(w.vao, loc, 0);
    };
    attr(0, 3, GL_FLOAT, false, offsetof(WVertex, pos));
    attr(1, 4, GL_INT_2_10_10_10_REV, true, offsetof(WVertex, normal));
    attr(2, 2, GL_FLOAT, false, offsetof(WVertex, uv));
    attr(3, 4, GL_UNSIGNED_BYTE, true, offsetof(WVertex, color));
    attr(4, 2, GL_UNSIGNED_BYTE, false, offsetof(WVertex, mat), true);
    WInstance one;
    glCreateBuffers(1, &w.single);
    glNamedBufferStorage(w.single, sizeof one, &one, 0);
  }
  double t = nowSeconds();
  if (!w.compiled) {
    std::string log;
    for (int i = 0; i < 4; i++) compileShader(*shaders(w, i), log);
    if (!log.empty()) KERR("%s", log.c_str());
    w.compiled = true;
    w.nextPoll = t + 0.3;
  } else if (t > w.nextPoll) {   // hot reload, like the renderer's own shaders
    w.nextPoll = t + 0.3;
    for (int i = 0; i < 4; i++) {
      Shader& s = *shaders(w, i);
      for (size_t k = 0; k < s.files.size(); k++)
        if (fileMTime(s.files[k]) != s.mtimes[k]) {
          std::string log;
          if (compileShader(s, log)) KLOG("shader worldmesh%s%s reloaded", s.defs.empty() ? "" : ":", s.defs.c_str());
          else KERR("%s", log.c_str());
          break;
        }
    }
  }
  (void)I;
  return w.mesh.prog && w.model.prog && w.meshShadow.prog && w.modelShadow.prog;
}

// camera-relative frame of a batch
mat3 batchRot(const WBatch& b) { return mat3(glm::mat3_cast(b.rot)); }
vec3 batchOrigin(const WBatch& b, const Camera& cam) { return vec3(b.origin - cam.pos); }
vec3 batchCenter(const WBatch& b, const Camera& cam) { return batchOrigin(b, cam) + batchRot(b) * b.center; }

void setBatchUniforms(Shader& S, const WBatch& b, const Camera& cam, double time) {
  const WindSettings& wd = W().wind;
  S.set("uOrigin", batchOrigin(b, cam));
  S.set("uRot", batchRot(b));
  S.set("uFade", vec2(b.fadeStart, std::max(b.fadeEnd, b.fadeStart + 0.01f)));
  // with the environment's field the layer's own response is the strength (WindSettings.strength is the prevailing
  // wind's speed then); legacy batches keep the global setting
  S.set("uWind", vec4(b.windDir, b.windMean.w >= 0 ? b.wind : b.wind * wd.strength));
  S.set("uWindMean", b.windMean);
  S.set("uWind2", vec4((float)std::fmod(time, 3600.0), wd.speed, wd.gust, b.swayHeight));
  S.set("uUp", b.up);
  S.set("uPhaseOrigin", b.phaseOrigin);
  S.set("uDepthPull", b.depthPull);
  S.set("uSingle", b.instances ? 0 : 1);
  S.set("uHideWater", b.water ? 1 : 0);   // (its water is drawn by the water pass, render_water.cpp)
}

void bindInstances(const WBatch& b) {
  WState& w = W();
  GLuint buf = w.single;
  if (b.instances && b.instances < w.insts.size() && w.insts[b.instances].live) buf = w.insts[b.instances].buf;
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, buf);
}

// every primitive of a model, instanced; `shadow` skips blended materials
template <class PerPrim>
void drawModel(Renderer::Impl& I, const Model& m, u32 count, Shader& S, PerPrim perPrim) {
  glBindVertexArray(I.modelVao);
  glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
  glVertexArrayElementBuffer(I.modelVao, m.ibo);
  for (int ni : m.drawNodes) {
    const ModelNode& n = m.nodes[ni];
    if (n.mesh < 0 || n.mesh >= (int)m.meshes.size()) continue;
    S.set("uNode", n.global);
    for (auto& pr : m.meshes[n.mesh].prims) {
      const PbrMaterial* mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? &m.materials[pr.material] : nullptr;
      if (!perPrim(mat)) continue;
      glDrawElementsInstancedBaseVertex(GL_TRIANGLES, pr.indexCount, GL_UNSIGNED_INT, (void*)(uintptr_t)(pr.firstIndex * 4), count, pr.baseVertex);
    }
  }
}

}  // namespace

// ---- meshes and instances -------------------------------------------------------------------------------------------
void WMesh::add(vec3 p, vec3 n, vec2 uv, vec4 c, u8 mat, float wind) {
  WVertex vx;
  vx.pos = p;
  vx.normal = packNormal(glm::length(n) > 1e-8f ? glm::normalize(n) : vec3(0, 1, 0));
  vx.uv = uv;
  for (int k = 0; k < 4; k++) vx.color[k] = (u8)std::clamp(c[k] * 255.0f + 0.5f, 0.0f, 255.0f);
  vx.mat = mat;
  vx.wind = (u8)std::clamp(wind * 255.0f + 0.5f, 0.0f, 255.0f);
  v.push_back(vx);
  bmin = glm::min(bmin, p);
  bmax = glm::max(bmax, p);
}
void WMesh::append(const WMesh& o, const mat4& m) {
  u32 b = base();
  mat3 nm = glm::transpose(glm::inverse(mat3(m)));
  for (const WVertex& s : o.v) {
    WVertex vx = s;
    vx.pos = vec3(m * vec4(s.pos, 1));
    vx.normal = packNormal(glm::normalize(nm * unpackNormal(s.normal)));
    v.push_back(vx);
    bmin = glm::min(bmin, vx.pos);
    bmax = glm::max(bmax, vx.pos);
  }
  for (u32 k : o.i) i.push_back(b + k);
}

u32 wrCreateMesh(const WMesh& m) {
  if (m.i.empty() || m.v.empty()) return 0;
  WState& w = W();
  u32 h;
  if (!w.freeMesh.empty()) h = w.freeMesh.back(), w.freeMesh.pop_back();
  else h = (u32)w.meshes.size(), w.meshes.emplace_back();
  WGpuMesh& g = w.meshes[h];
  glCreateBuffers(1, &g.vbo);
  glNamedBufferStorage(g.vbo, m.v.size() * sizeof(WVertex), m.v.data(), 0);
  glCreateBuffers(1, &g.ibo);
  glNamedBufferStorage(g.ibo, m.i.size() * 4, m.i.data(), 0);
  g.count = (u32)m.i.size();
  g.bytes = m.v.size() * sizeof(WVertex) + m.i.size() * 4;
  g.live = true;
  w.gpuBytes += g.bytes;
  return h;
}
void wrDestroyMesh(u32 h) {
  WState& w = W();
  if (!h || h >= w.meshes.size() || !w.meshes[h].live) return;
  WGpuMesh& g = w.meshes[h];
  glDeleteBuffers(1, &g.vbo);
  glDeleteBuffers(1, &g.ibo);
  w.gpuBytes -= g.bytes;
  g = WGpuMesh{};
  w.freeMesh.push_back(h);
}
u32 wrCreateInstances(const WInstance* inst, size_t n) {
  if (!n) return 0;
  WState& w = W();
  u32 h;
  if (!w.freeInst.empty()) h = w.freeInst.back(), w.freeInst.pop_back();
  else h = (u32)w.insts.size(), w.insts.emplace_back();
  WGpuInst& g = w.insts[h];
  glCreateBuffers(1, &g.buf);
  glNamedBufferStorage(g.buf, n * sizeof(WInstance), inst, 0);
  g.count = (u32)n;
  g.bytes = n * sizeof(WInstance);
  g.live = true;
  w.gpuBytes += g.bytes;
  return h;
}
void wrDestroyInstances(u32 h) {
  WState& w = W();
  if (!h || h >= w.insts.size() || !w.insts[h].live) return;
  glDeleteBuffers(1, &w.insts[h].buf);
  w.gpuBytes -= w.insts[h].bytes;
  w.insts[h] = WGpuInst{};
  w.freeInst.push_back(h);
}
size_t wrGpuBytes() { return W().gpuBytes; }
void wrAddSource(WSource fn) { W().sources.push_back(std::move(fn)); }
const WorldRenderStats& wrStats() { return W().stats; }
WindSettings& windSettings() { return W().wind; }

// ---- per view -------------------------------------------------------------------------------------------------------
void worldPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats&) {
  WState& w = W();
  double t0 = nowSeconds();
  w.batches.clear();
  w.stats = WorldRenderStats{};
  if (w.sources.empty()) return;
  for (auto& s : w.sources) s(*f.cam, w.batches);
  if (!w.batches.empty() && !ensureGl(I)) w.batches.clear();
  w.stats.batches = (int)w.batches.size();
  w.stats.cpuMs = (nowSeconds() - t0) * 1000;
}

void wrForEachWater(const std::function<void(const WBatch& b, u32 vao, u32 indexCount)>& fn) {
  WState& w = W();
  for (const WBatch& b : w.batches) {
    if (!b.water || !b.mesh || b.mesh >= w.meshes.size() || !w.meshes[b.mesh].live) continue;
    WGpuMesh& g = w.meshes[b.mesh];
    glVertexArrayVertexBuffer(w.vao, 0, g.vbo, 0, sizeof(WVertex));
    glVertexArrayElementBuffer(w.vao, g.ibo);
    fn(b, w.vao, g.count);
  }
}

void worldShadows(Renderer::Impl& I, FrameCtx& f, const mat4& lightVP, const std::function<bool(vec3, float)>& keep) {
  WState& w = W();
  if (w.batches.empty()) return;
  const Camera& cam = *f.cam;
  double time = f.sc->time;
  // world size of one texel of this map (orthographic cascades; spot maps are perspective: no rule)
  bool ortho = lightVP[0][3] == 0 && lightVP[1][3] == 0 && lightVP[2][3] == 0;
  float texel = ortho ? 2.0f / std::max(1e-9f, glm::length(vec3(lightVP[0][0], lightVP[1][0], lightVP[2][0]))) / std::max(64, f.rs->shadowRes) : 0;
  for (int pass = 0; pass < 2; pass++) {   // procedural meshes, then models
    Shader& S = pass ? w.modelShadow : w.meshShadow;
    bool bound = false;
    for (const WBatch& b : w.batches) {
      if (!b.shadows || (pass == 0) != (b.model == nullptr)) continue;
      if (pass == 0 && (!b.mesh || b.mesh >= w.meshes.size() || !w.meshes[b.mesh].live)) continue;
      if (pass == 1 && (!b.model->ready() || !b.model->vbo)) continue;
      if (texel > 0 && b.instanceRadius > 0 && b.instanceRadius < texel * b.minShadowTexels) continue;   // sub-texel here
      if (!keep(batchCenter(b, cam), b.radius)) continue;
      if (!bound) {
        glUseProgram(S.prog);
        S.set("uViewProj", lightVP);
        env::bindWind(S, cam);   // the same wind field as the view (environment.h)
        bound = true;
      }
      setBatchUniforms(S, b, cam, time);
      bindInstances(b);
      u32 n = b.instances ? b.count : 1;
      if (pass == 0) {
        WGpuMesh& g = w.meshes[b.mesh];
        glBindVertexArray(w.vao);
        glVertexArrayVertexBuffer(w.vao, 0, g.vbo, 0, sizeof(WVertex));
        glVertexArrayElementBuffer(w.vao, g.ibo);
        glDrawElementsInstanced(GL_TRIANGLES, g.count, GL_UNSIGNED_INT, nullptr, n);
      } else {
        drawModel(I, *b.model, n, S, [&](const PbrMaterial* mat) {
          if (mat && mat->alpha == AlphaMode::Blend) return false;
          bool mask = mat && mat->alpha == AlphaMode::Mask;
          S.set("uAlphaCutoff", mask ? mat->alphaCutoff : -1.0f);
          S.set("uBaseColor", mat ? mat->baseColor : vec4(1));
          glBindTextureUnit(0, mat && mat->baseTex && mat->baseTex->id ? mat->baseTex->id : I.whiteTex);
          return true;
        });
      }
      w.stats.shadowDraws++;
    }
  }
}

void worldDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  WState& w = W();
  if (w.batches.empty()) return;
  const Camera& cam = *f.cam;
  const RenderSettings& rs = *f.rs;
  double time = f.sc->time;
  bool culling = true;
  glEnable(GL_CULL_FACE);
  for (int pass = 0; pass < 2; pass++) {
    Shader& S = pass ? w.model : w.mesh;
    bool bound = false;
    for (const WBatch& b : w.batches) {
      if ((pass == 0) != (b.model == nullptr)) continue;
      if (pass == 0 && (!b.mesh || b.mesh >= w.meshes.size() || !w.meshes[b.mesh].live)) continue;
      if (pass == 1 && (!b.model->ready() || !b.model->vbo)) continue;
      vec3 c = batchCenter(b, cam);
      if (!f.fr.sphere(c, b.radius) || glm::length(c) - b.radius > b.fadeEnd) {
        w.stats.culled++;
        continue;
      }
      if (!bound) {
        glUseProgram(S.prog);
        pbrBindFrame(I);
        S.set("uViewProj", f.VP);
        S.set("uPlanetCenter", f.planetCenter);
        S.set("uSkyColor", f.skyColor);
        S.set("uSunColor", f.sunRadiance);
        S.set("uSunDirW", f.sunDir);
        S.set("uAmbient", rs.ambient);
        env::bindWind(S, cam, f.frameDt);   // the wind field round this view (environment.h, shaders/env_wind.glsl)
        bound = true;
      }
      setBatchUniforms(S, b, cam, time);
      S.set("uSelected", b.entity && b.entity == f.sc->selected ? 1.0f : 0.0f);
      bindInstances(b);
      u32 n = b.instances ? b.count : 1;
      auto cull = [&](bool twoSided) {
        if (twoSided == culling) {
          culling = !twoSided;
          if (culling) glEnable(GL_CULL_FACE);
          else glDisable(GL_CULL_FACE);
        }
      };
      if (pass == 0) {
        WGpuMesh& g = w.meshes[b.mesh];
        cull(b.twoSided);
        glBindVertexArray(w.vao);
        glVertexArrayVertexBuffer(w.vao, 0, g.vbo, 0, sizeof(WVertex));
        glVertexArrayElementBuffer(w.vao, g.ibo);
        glDrawElementsInstanced(GL_TRIANGLES, g.count, GL_UNSIGNED_INT, nullptr, n);
        st.drawCalls++;
        st.triangles += (size_t)g.count / 3 * n;
        w.stats.triangles += (size_t)g.count / 3 * n;
      } else {
        const Model& m = *b.model;
        drawModel(I, m, n, S, [&](const PbrMaterial* mat) {
          if (mat && mat->alpha == AlphaMode::Blend) return false;   // see-through scatter is not supported (yet)
          cull(b.twoSided || (mat && mat->doubleSided));
          bool hasTex = mat && mat->baseTex && mat->baseTex->id;
          glBindTextureUnit(0, hasTex ? mat->baseTex->id : I.whiteTex);
          S.set("uBaseColor", mat ? mat->baseColor : vec4(0.8f, 0.8f, 0.8f, 1));
          S.set("uAlphaCutoff", mat && mat->alpha == AlphaMode::Mask ? mat->alphaCutoff : -1.0f);
          S.set("uRoughness", mat ? mat->roughness : 0.7f);
          st.drawCalls++;
          return true;
        });
        w.stats.triangles += (size_t)m.triangleCount * n;
      }
      w.stats.drawn++;
      w.stats.instances += n;
    }
  }
  glEnable(GL_CULL_FACE);
}

}  // namespace kosmos
