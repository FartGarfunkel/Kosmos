// render_gi.cpp: real-time global illumination (MUST #32): bounced sun and sky light, light from lamps and glowing
// surfaces, all moving with the sun, digging and moving things. OpenGL 4.5 compute, no hardware ray tracing.
//
// The world round the camera is kept as voxels in cascades (64^3 each; the finest 0.25 m, each next one twice as
// coarse: 16 m .. 512 m across at High), locked to the frame of the planet (or flat world) under the camera so they
// stay put on a turning planet, and placed in double precision (floating origin). Each frame ONE cascade is refreshed
// (the finest every other frame, the next every fourth...: a constant cost, no hitch when cascades scroll):
//   1. voxelise: terrain, voxel grids and meshes (voxel.glsl VOXELIZE) and models (pbr.glsl VOXELIZE) drawn three
//      times with orthographic views down the cascade's axes, without attachments, writing albedo / normal / emission
//      into 3D images (gi_voxelize.glsl) - no geometry stage;
//   2. inject (gi_inject.glsl): the light leaving each filled voxel: sun (shadow map + a voxel ray toward the sun),
//      point and spot lights (voxel shadow rays), its emission and last frame's probe light (more bounces each frame);
//      8^3 bricks are marked for empty-space skipping;
//   3. probes (gi_probe.glsl): its 16^3 probes cast 32-64 rays each through the voxels (sky past the last cascade) and
//      blend the result into octahedral irradiance + distance-moment atlases (DDGI).
// Lit shaders read the probes (gi.glsl via skylight.glsl skyIrradianceAt): bounce light instead of the sky light, the
// sky included only where rays escaped - caves and ship interiors go dark by themselves, and their sky reflections too.
// Why this and not SDFGI / VCT: see the commit message; in short, SDFGI keeps static occluders only (re-voxelised on
// scrolling) and VCT costs per pixel; probes traced through refreshed voxels take moving and dug geometry with a fixed
// per-frame budget and a per-pixel cost of one 8-probe lookup.
#include <algorithm>

#include "render_lighting.h"

namespace kosmos {

namespace {
constexpr int VOX = 64, PROBES = 16, MAXC = 8;
constexpr float BASE_VOXEL = 0.25f;

struct GpuLight {   // shaders/lighting.glsl Light
  vec4 posRange, colorType, dirCos, extra;
};
struct GiUbo {   // std140, gi.glsl GiData
  mat4 rot;
  vec4 params;
  vec4 corner[MAXC];
  ivec4 cell[MAXC];
  vec4 atlas;
};
struct Cascade {
  ivec3 corner{0};   // global voxel index of the min corner (multiple of 4: probe cells), GI frame
  bool valid = false;
  u64 updated = 0;
};
struct GiState {
  Shader voxTerrain{"voxel", "TERRAIN VOXELIZE"}, voxGrid{"voxel", "VOXELIZE"}, voxPbr{"pbr", "VOXELIZE"};
  Shader bricks{"gi_inject", "BRICKS"}, inject{"gi_inject"}, probe{"gi_probe"}, debug{"gi_debug"};
  GLuint albedo = 0, normal = 0, emit = 0, rad = 0, brick = 0, irr = 0, depth = 0, state = 0, fbo = 0, ubo = 0, lights = 0;
  size_t lightCap = 0;
  int C = 0;        // cascades the textures were made for
  Cascade cas[MAXC];
  dvec3 O{0};
  dquat Q{1, 0, 0, 0};
  u64 anchor = ~0ull;
  u64 frame = 0, lastDriven = ~0ull, step = 0;
  int cur = -1;     // the cascade refreshed by this frame's driving view (-1: none)
  vec4 curSphere{0};
  GiUbo data{};   // (the last view's uniform block)
  PassTimer tVox{"GI voxelise"}, tInject{"GI light injection"}, tProbe{"GI probes"};
  int updates = 0;
  Rng rng{77};
};
GiState* gG = nullptr;
int gMeshVox[2] = {0, 0};   // (debug: scene meshes, voxelised)

struct Quality { int cascades, rays; };
Quality qualityOf(int level) {
  switch (level) {
    case 1: return {4, 32};
    case 2: return {5, 48};
    default: return {6, 64};
  }
}

GLuint tex3D(GLenum fmt, int w, int h, int d, GLint filter) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_3D, 1, &t);
  glTextureStorage3D(t, 1, fmt, w, h, d);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, filter);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, filter);
  for (GLenum wr : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(t, wr, GL_CLAMP_TO_EDGE);
  return t;
}
GLuint tex2D(GLenum fmt, int w, int h) {
  GLuint t;
  glCreateTextures(GL_TEXTURE_2D, 1, &t);
  glTextureStorage2D(t, 1, fmt, w, h);
  glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}
void freeTextures() {
  auto& G = *gG;
  GLuint t[] = {G.albedo, G.normal, G.emit, G.rad, G.brick, G.irr, G.depth, G.state};
  glDeleteTextures(8, t);
  G.albedo = G.normal = G.emit = G.rad = G.brick = G.irr = G.depth = G.state = 0;
  G.C = 0;
  for (auto& c : G.cas) c = Cascade{};
}
void ensureTextures(int C) {
  auto& G = *gG;
  if (G.C == C && G.albedo) return;
  freeTextures();
  G.C = C;
  G.albedo = tex3D(GL_RGBA8, VOX, VOX, VOX * C, GL_NEAREST);
  G.normal = tex3D(GL_RGBA8, VOX, VOX, VOX * C, GL_NEAREST);
  G.emit = tex3D(GL_RGBA16F, VOX, VOX, VOX * C, GL_NEAREST);
  G.rad = tex3D(GL_RGBA16F, VOX, VOX, VOX * C, GL_NEAREST);
  G.brick = tex3D(GL_R8, VOX / 8, VOX / 8, VOX / 8 * C, GL_NEAREST);
  G.irr = tex2D(GL_RGBA16F, PROBES * PROBES * 8, PROBES * 8 * C);
  G.depth = tex2D(GL_RG16F, PROBES * PROBES * 8, PROBES * 8 * C);
  glCreateTextures(GL_TEXTURE_2D, 1, &G.state);
  glTextureStorage2D(G.state, 1, GL_RGBA32I, PROBES * PROBES, PROBES * C);
  float zero[4] = {0, 0, 0, 0};
  for (GLuint t : {G.albedo, G.normal, G.emit, G.rad}) glClearTexImage(t, 0, GL_RGBA, GL_FLOAT, zero);
  glClearTexImage(G.brick, 0, GL_RED, GL_FLOAT, zero);
  float off[4] = {0, 0, 0, -1};   // (probes start "off" until traced)
  glClearTexImage(G.irr, 0, GL_RGBA, GL_FLOAT, off);
  glClearTexImage(G.depth, 0, GL_RG, GL_FLOAT, zero);
  int z[4] = {0, 0, 0, 0};
  glClearTexImage(G.state, 0, GL_RGBA_INTEGER, GL_INT, z);
}

// the frame the cascades are locked to: the flat world's ground, the planet under the camera, else the world
void anchorOf(const FrameCtx& f, dvec3& O, dquat& Q, u64& id) {
  O = dvec3(0), Q = dquat(1, 0, 0, 0), id = 0;
  const Camera& cam = *f.cam;
  if (f.near && f.near->flat) O = f.near->terrainPos, Q = f.near->terrainRot, id = f.near->entity * 2 + 1;
  else if (f.near && glm::distance(f.near->center, cam.pos) < f.near->radius * 3) O = f.near->center, Q = f.near->rot, id = f.near->entity * 2 + 2;
}
float voxelSize(int c) { return BASE_VOXEL * float(1 << c); }
dvec3 camInFrame(const FrameCtx& f) { return glm::inverse(gG->Q) * (f.cam->pos - gG->O); }
// a cascade's min corner, GI-frame metres from the camera
vec3 cornerRel(const FrameCtx& f, int c) { return vec3(dvec3(gG->cas[c].corner) * double(voxelSize(c)) - camInFrame(f)); }
}  // namespace

void giInit(Renderer::Impl& I) {
  gG = new GiState();
  for (Shader* s : {&gG->voxTerrain, &gG->voxGrid, &gG->voxPbr, &gG->bricks, &gG->inject, &gG->probe, &gG->debug}) I.extraShaders.push_back(s);
}
void giShutdown(Renderer::Impl& I) {
  if (!gG) return;
  auto& G = *gG;
  freeTextures();
  GLuint b[] = {G.ubo, G.lights};
  glDeleteBuffers(2, b);
  if (G.fbo) glDeleteFramebuffers(1, &G.fbo);
  for (PassTimer* t : {&G.tVox, &G.tInject, &G.tProbe}) t->destroy();
  auto& ex = I.extraShaders;
  for (Shader* s : {&G.voxTerrain, &G.voxGrid, &G.voxPbr, &G.bricks, &G.inject, &G.probe, &G.debug}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gG;
  gG = nullptr;
}

// which cascade this view refreshes (only the first driving view of a renderer frame), where it goes now
void giPlan(Renderer::Impl& I, FrameCtx& f) {
  if (!gG) return;
  auto& G = *gG;
  const RenderSettings& rs = *f.rs;
  G.cur = -1;
  bool progs = G.voxTerrain.prog && G.voxGrid.prog && G.voxPbr.prog && G.bricks.prog && G.inject.prog && G.probe.prog;
  if (rs.gi <= 0 || !progs || !rs.giDrive || G.lastDriven == I.frameNo || f.cam->ortho) return;
  G.lastDriven = I.frameNo;
  Quality q = qualityOf(rs.gi);
  ensureTextures(q.cascades);
  dvec3 O;
  dquat Q;
  u64 id;
  anchorOf(f, O, Q, id);
  if (id != G.anchor) {   // another world: start again
    G.O = O, G.Q = Q, G.anchor = id;
    for (auto& c : G.cas) c.valid = false;
  }
  G.O = O, G.Q = Q;   // (the anchor's own frame moves with it)
  // schedule: the finest every other frame, the next every 4th, ... (a cascade never filled goes first)
  int c = -1;
  for (int k = 0; k < G.C && c < 0; k++)
    if (!G.cas[k].valid) c = k;
  if (c < 0) {
    G.step++;
    u64 s = G.step;
    c = 0;
    while ((s & 1) == 0 && c < G.C - 1) s >>= 1, c++;
  }
  G.cur = c;
  float vs = voxelSize(c);
  dvec3 cg = camInFrame(f) / double(vs * 4.0f);   // probe cells
  G.cas[c].corner = (ivec3(glm::floor(cg)) - ivec3(PROBES / 2)) * 4;
  vec3 cr = cornerRel(f, c);
  float half = VOX * vs * 0.5f;
  G.curSphere = vec4(mat3(glm::mat3_cast(quat(G.Q))) * (cr + vec3(half)), half * 1.7321f);
}

bool giVoxelizeSphere(const FrameCtx& f, vec4& sphere) {
  (void)f;
  if (!gG || gG->cur < 0) return false;
  sphere = gG->curSphere;
  return true;
}

// the per-view uniform block: every valid cascade's corner relative to this camera
static void uploadUbo(FrameCtx& f) {
  auto& G = *gG;
  const RenderSettings& rs = *f.rs;
  GiUbo& u = G.data;
  u = GiUbo{};
  int n = 0;
  if (rs.gi > 0 && G.albedo && !f.cam->ortho)
    while (n < G.C && G.cas[n].valid) n++;
  u.rot = mat4(mat3(glm::mat3_cast(quat(G.Q))));
  u.params = vec4((float)n, (float)PROBES, rs.giIntensity, 0);
  for (int c = 0; c < n; c++) {
    u.corner[c] = vec4(cornerRel(f, c), voxelSize(c));
    u.cell[c] = ivec4(G.cas[c].corner / 4, 0);
  }
  u.atlas = vec4(1.0f / (PROBES * PROBES * 8), 1.0f / (PROBES * 8 * std::max(G.C, 1)), 0, rs.giBounce);
  if (!G.ubo) {
    glCreateBuffers(1, &G.ubo);
    glNamedBufferStorage(G.ubo, sizeof(GiUbo), nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  glNamedBufferSubData(G.ubo, 0, sizeof(GiUbo), &u);
}

void giBind() {
  if (!gG) return;
  if (!gG->ubo) {   // (before any view: GI off)
    GiUbo z{};
    glCreateBuffers(1, &gG->ubo);
    glNamedBufferStorage(gG->ubo, sizeof(GiUbo), &z, GL_DYNAMIC_STORAGE_BIT);
  }
  glBindBufferBase(GL_UNIFORM_BUFFER, 11, gG->ubo);
  glBindTextureUnit(10, gG->irr);
  glBindTextureUnit(23, gG->depth);
}

// after the shadow maps (pbrBindFrame bound): this frame's cascade, then the view's uniform block
void giUpdate(Renderer::Impl& I, FrameCtx& f, RenderStats& st) {
  (void)st;
  if (!gG) return;
  KPROFILE("GI update");
  auto& G = *gG;
  const RenderSettings& rs = *f.rs;
  int c = G.cur;
  if (c >= 0) {
    // the cascade being refreshed counts as valid for its own passes (its probes read the voxels just made)
    bool was = G.cas[c].valid;
    G.cas[c].valid = true;
    uploadUbo(f);
    giBind();
    float vs = voxelSize(c);
    mat3 R = mat3(glm::mat3_cast(quat(G.Q)));
    vec3 cr = cornerRel(f, c);
    // camera-relative -> voxel coordinates (GI frame), and the three axis views of the cascade
    mat4 toVox = glm::scale(mat4(1), vec3(1.0f / vs)) * glm::translate(mat4(1), -cr) * mat4(glm::transpose(R));
    G.tVox.begin();
    float zero[4] = {0, 0, 0, 0};
    for (GLuint t : {G.albedo, G.normal, G.emit}) glClearTexSubImage(t, 0, 0, 0, VOX * c, VOX, VOX, VOX, GL_RGBA, GL_FLOAT, zero);
    if (!G.fbo) {
      glCreateFramebuffers(1, &G.fbo);
      glNamedFramebufferParameteri(G.fbo, GL_FRAMEBUFFER_DEFAULT_WIDTH, VOX * 2);
      glNamedFramebufferParameteri(G.fbo, GL_FRAMEBUFFER_DEFAULT_HEIGHT, VOX * 2);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, G.fbo);
    glViewport(0, 0, VOX * 2, VOX * 2);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glBindImageTexture(0, G.albedo, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(1, G.normal, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, G.emit, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, I.matUbo);
    vec3 sc = vec3(G.curSphere);
    float sr = G.curSphere.w;
    auto keep = [sc, sr](vec3 p, float r) { return glm::distance(p, sc) < sr + r; };
    const Camera& cam = *f.cam;
    mat4 VPs[3];
    for (int axis = 0; axis < 3; axis++) {
      // voxel coordinates -> clip: the two other axes across the image, this one as depth (0..1)
      mat4 A(0);
      int u = (axis + 1) % 3, v = (axis + 2) % 3;
      A[u][0] = 2.0f / VOX, A[v][1] = 2.0f / VOX, A[axis][2] = 1.0f / VOX;
      A[3] = vec4(-1, -1, 0, 1);
      VPs[axis] = A * toVox;
    }
    for (Shader* s : {&G.voxTerrain, &G.voxGrid, &G.voxPbr}) {
      s->set("uGiToVoxel", toVox);
      s->set("uGiLayer", VOX * c);
    }
    terrainVoxelize(I, f, G.voxTerrain, VPs, 3, keep);
    for (int axis = 0; axis < 3; axis++) {
      const mat4& VP = VPs[axis];
      // voxel meshes (props, chunk meshes of edited bodies)
      Shader& Vs = G.voxGrid;
      glUseProgram(Vs.prog);
      Vs.set("uViewProj", VP);
      Vs.set("uMode", 1);
      Vs.set("uBlocks", 0);
      Vs.set("uUsePalette", 0);
      Vs.set("uSelected", 0.0f);
      glBindVertexArray(I.emptyVao);
      gMeshVox[0] = (int)f.sc->meshes.size(), gMeshVox[1] = 0;
      for (auto& md : f.sc->meshes) {
        if (!md.mesh || md.mesh >= I.meshes.size() || !I.meshes[md.mesh].live) continue;
        GpuMesh& g = I.meshes[md.mesh];
        mat4 M = glm::scale(mat4(mat3(glm::mat3_cast(md.rot))), md.scale);
        M[3] = vec4(vec3(md.pos - cam.pos), 1.0f);
        float r = glm::length(g.bmax - g.bmin) * 0.5f * std::max({md.scale.x, md.scale.y, md.scale.z});
        if (!keep(vec3(M * vec4((g.bmin + g.bmax) * 0.5f, 1)), r)) continue;
        gMeshVox[1]++;
        Vs.set("uModel", M);
        Vs.set("uLocalOrigin", vec3(0));
        Vs.set("uTint", md.tint);
        Vs.set("uPlanetCenter", f.planetCenter);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, g.vbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, g.ibo);
        glDrawArrays(GL_TRIANGLES, 0, g.solid);
      }
      Vs.set("uViewProj", VP);
      voxelGridsVoxelize(I, f, Vs, keep);
      pbrVoxelize(I, f, G.voxPbr, VP);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    G.tVox.end();

    // light: bricks first (the injection's rays skip by them), then every voxel's light
    G.tInject.begin();
    glClearTexSubImage(G.brick, 0, 0, 0, 8 * c, 8, 8, 8, GL_RED, GL_FLOAT, zero);
    glBindTextureUnit(0, G.albedo);
    glBindTextureUnit(1, G.normal);
    glBindTextureUnit(2, G.emit);
    glBindTextureUnit(5, G.rad);
    glBindTextureUnit(6, G.brick);
    Shader& B = G.bricks;
    glUseProgram(B.prog);
    B.set("uCascade", c);
    glBindImageTexture(1, G.brick, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8);
    glDispatchCompute(VOX / 4, VOX / 4, VOX / 4);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    // point and spot lights that reach the cascade (camera-relative, like the view's list)
    std::vector<GpuLight> ls;
    for (auto& l : f.sc->lights) {
      if (l.type == LightType::Directional) continue;
      vec3 p = vec3(l.pos - cam.pos);
      if (glm::distance(p, sc) > sr + l.range || ls.size() >= 64) continue;
      bool spot = l.type == LightType::Spot;
      ls.push_back({vec4(p, l.range), vec4(l.color, spot ? 2 : 1), vec4(glm::normalize(l.dir), spot ? l.outerCos : -1.0f), vec4(l.innerCos, -1, 0, 0)});
    }
    size_t bytes = std::max<size_t>(ls.size(), 1) * sizeof(GpuLight);
    if (!G.lights || bytes > G.lightCap) {
      if (G.lights) glDeleteBuffers(1, &G.lights);
      G.lightCap = std::max<size_t>(bytes, 16 * sizeof(GpuLight));
      glCreateBuffers(1, &G.lights);
      glNamedBufferStorage(G.lights, G.lightCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    if (!ls.empty()) glNamedBufferSubData(G.lights, 0, ls.size() * sizeof(GpuLight), ls.data());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, G.lights);
    Shader& J = G.inject;
    glUseProgram(J.prog);
    J.set("uCascade", c);
    J.set("uLightCount", (int)ls.size());
    J.set("uPlanetCenter", f.planetCenter);
    glBindImageTexture(0, G.rad, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute(VOX / 4, VOX / 4, VOX / 4);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    G.tInject.end();

    // probes
    G.tProbe.begin();
    Shader& Pr = G.probe;
    glUseProgram(Pr.prog);
    Quality q = qualityOf(rs.gi);
    Pr.set("uCascade", c);
    Pr.set("uRays", q.rays);
    vec3 axis = glm::normalize(vec3((float)G.rng.range(-1, 1), (float)G.rng.range(-1, 1), (float)G.rng.range(-1, 1)) + vec3(1e-4f));
    Pr.set("uRayRot", mat3(glm::rotate(mat4(1), (float)G.rng.range(0, 6.2831853f), axis)));
    Pr.set("uHysteresis", was ? 0.9f : 0.0f);
    Pr.set("uMaxDist", vs * 4.0f * 1.5f);
    glBindTextureUnit(5, G.rad);
    glBindTextureUnit(6, G.brick);
    glBindTextureUnit(7, G.normal);
    glBindImageTexture(0, G.irr, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    glBindImageTexture(1, G.depth, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG16F);
    glBindImageTexture(2, G.state, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32I);
    glDispatchCompute(PROBES, PROBES, PROBES);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    G.tProbe.end();
    G.cas[c].updated = I.frameNo;
    G.updates++;
    G.cur = -1;
    glBindFramebuffer(GL_FRAMEBUFFER, f.vt->fbo);
    glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  }
  uploadUbo(f);
  giBind();
}

// probes as little spheres lit by their own irradiance (render.gi debug probes): the two finest cascades
void giDebugDraw(Renderer::Impl& I, FrameCtx& f) {
  if (!gG || f.rs->giDebug != 2 || !gG->debug.prog || gG->data.params.x <= 0) return;
  Shader& D = gG->debug;
  glUseProgram(D.prog);
  giBind();
  D.set("uViewProj", f.VP);
  D.set("uCount", std::min(2, (int)gG->data.params.x));
  glBindVertexArray(I.emptyVao);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDisable(GL_CULL_FACE);
  glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, PROBES * PROBES * PROBES * std::min(2, (int)gG->data.params.x));
  glEnable(GL_CULL_FACE);
}

extern int gTerrainVoxCmds, gTerrainVoxItems;
json giStats() {
  if (!gG) return json::object();
  json cs = json::array();
  // each cascade's probes, read back: how many are off, their mean irradiance and sky share (a debugging aid)
  std::vector<float> px;
  int W = PROBES * PROBES * 8, H = PROBES * 8;
  for (int c = 0; c < gG->C; c++) {
    json j{{"valid", gG->cas[c].valid}, {"voxel", voxelSize(c)}, {"updatedFrame", gG->cas[c].updated}};
    if (gG->irr && gG->cas[c].valid) {
      px.resize((size_t)W * H * 4);
      glGetTextureSubImage(gG->irr, 0, 0, H * c, 0, W, H, 1, GL_RGBA, GL_FLOAT, (GLsizei)(px.size() * 4), px.data());
      int off = 0, on = 0;
      double lum = 0, sky = 0;
      for (int py = 0; py < H; py += 8)
        for (int pxl = 0; pxl < W; pxl += 8) {
          const float* t = &px[((size_t)(py + 4) * W + pxl + 4) * 4];   // (an interior texel)
          if (t[3] < 0) { off++; continue; }
          on++, lum += 0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2], sky += t[3];
        }
      j["probesOff"] = off, j["meanIrradiance"] = on ? lum / on : 0.0, j["meanSkyShare"] = on ? sky / on : 0.0;
      // filled voxels, and how many have no normal written (debugging the voxeliser)
      std::vector<u8> al((size_t)VOX * VOX * VOX * 4), nm((size_t)VOX * VOX * VOX * 4);
      glGetTextureSubImage(gG->albedo, 0, 0, 0, VOX * c, VOX, VOX, VOX, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)al.size(), al.data());
      glGetTextureSubImage(gG->normal, 0, 0, 0, VOX * c, VOX, VOX, VOX, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)nm.size(), nm.data());
      int filled = 0, noNormal = 0;
      for (size_t i = 0; i < al.size(); i += 4)
        if (al[i + 3]) filled++, noNormal += nm[i + 3] == 0;
      j["voxels"] = filled, j["voxelsWithoutNormal"] = noNormal;
    }
    cs.push_back(j);
  }
  return json{{"cascades", cs}, {"terrainVoxCmds", gTerrainVoxCmds}, {"meshes", gMeshVox[0]}, {"meshesVoxelised", gMeshVox[1]}, {"terrainItems", gTerrainVoxItems},
              {"sphere", {gG->curSphere.x, gG->curSphere.y, gG->curSphere.z, gG->curSphere.w}}, {"updates", gG->updates}, {"voxeliseMs", gG->tVox.ms}, {"injectMs", gG->tInject.ms},
              {"probesMs", gG->tProbe.ms}, {"activeCascades", (int)gG->data.params.x}};
}

}  // namespace kosmos
