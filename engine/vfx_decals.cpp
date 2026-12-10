// vfx_decals.cpp: projected box decals (see vfx.h): Decal components plus a ring of throw-away decals spawned by game
// code (vfxSpawnDecal: bullet holes, footprints, scorch marks), drawn after opaque geometry by shaders/vfx_decal.glsl.
// Throw-away decals are kept in the frame of the planet they were put on, so they stay on the ground as it turns.
#include <algorithm>

#include "app.h"
#include "vfx_internal.h"

namespace kosmos {

constexpr int MAX_DECALS = 4096;
constexpr int vfxMaxTransientDecals = 2048;

struct DecalGpu {
  mat4 boxToRel, relToBox;
  vec4 color, params, uvRect, up;
  vec4 normal;   // x normal map layer (-1: bump from the texture's alpha), y strength
};
static_assert(sizeof(DecalGpu) == 208);

struct TransientDecal {
  u32 frame = 0;
  dvec3 pos{0};          // in the frame
  dquat rot{1, 0, 0, 0}; // in the frame (box +Y = the surface normal)
  vec3 size{1};
  std::string texture;
  vec4 color{1};
  float life = 30, fadeOut = 2;
  double born = 0;
  DecalMode mode = DecalMode::Lit;
};

struct DState {
  GLuint buf = 0;
  std::vector<TransientDecal> ring;
  size_t next = 0;
  int lastCount = 0;
};
static DState& D() {
  static DState d;
  return d;
}

void vfxSpawnDecal(dvec3 worldPos, dvec3 normal, const std::string& texture, float size, vec4 color, float lifetime, DecalMode mode,
                   float rotation) {
  auto& d = D();
  Scene& sc = engine().scene;
  TransientDecal t;
  t.frame = sc.planetAt(worldPos);
  WorldXf fx = sc.world(t.frame);
  dvec3 n = glm::length2(normal) > 1e-12 ? glm::normalize(normal) : vfxUpAt(sc, worldPos, t.frame);
  dvec3 ref = std::abs(n.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 x = glm::normalize(glm::cross(n, ref)), z = glm::cross(x, n);
  dquat rw = glm::angleAxis((double)rotation, n) * glm::quat_cast(dmat3(x, n, z));
  t.pos = fx.toLocal(worldPos);
  t.rot = glm::normalize(glm::inverse(fx.rot) * rw);
  t.size = vec3(size, std::max(size * 0.5f, 0.3f), size);
  t.texture = texture;
  t.color = color;
  t.life = lifetime;
  t.born = sc.time;
  t.mode = mode;
  if ((int)d.ring.size() < vfxMaxTransientDecals) d.ring.push_back(t);
  else {
    d.ring[d.next] = t;
    d.next = (d.next + 1) % d.ring.size();
  }
}
void vfxClearDecals() {
  D().ring.clear();
  D().next = 0;
}
int decalsCount() { return D().lastCount; }
bool decalsAny() {
  if (!D().ring.empty()) return true;
  for (auto& [id, e] : engine().scene.entities())
    if (e->enabled && e->get<Decal>()) return true;
  return false;
}

// one decal box (world position, rotation, full size) -> GPU entry
static bool makeGpu(DecalGpu& g, const FrameCtx& f, dvec3 posW, dquat rotW, vec3 size, const std::string& texture, int frame,
                    int cols, int rows, vec4 color, DecalMode mode, float emissive, double angleFade, const std::string& normalMap = "",
                    float bump = 0.0f) {
  int tc = 1, tr = 1;
  int layer = vfxTextureLayer(texture, &tc, &tr);
  if (layer < 0) return false;
  if (cols <= 1 && rows <= 1 && (tc > 1 || tr > 1)) {   // built-in sheets (blood, paint): a variant per decal
    cols = tc, rows = tr;
    frame = (int)(hash64((u64)(posW.x * 1000) ^ (u64)(posW.z * 7919)) % (u64)(cols * rows));
  }
  cols = std::max(cols, 1), rows = std::max(rows, 1);
  int fr = ((frame % (cols * rows)) + cols * rows) % (cols * rows);
  vec3 rel = vec3(posW - f.cam->pos);
  float rad = glm::length(size) * 0.5f;
  if (!f.fr.sphere(rel, rad) || glm::length(rel) - rad > 3000) return false;
  mat4 R = mat4(mat3(glm::mat3_cast(rotW)));
  mat4 M = glm::scale(R, size * 0.5f);
  M[3] = vec4(rel, 1);
  g.boxToRel = M;
  g.relToBox = glm::inverse(M);
  g.color = color;
  g.params = vec4((float)layer, (float)std::cos(std::clamp(angleFade, 0.0, 3.1)), (float)(int)mode, emissive);
  g.uvRect = vec4((fr % cols) / (float)cols, (rows - 1 - fr / cols) / (float)rows, 1.0f / cols, 1.0f / rows);
  g.up = vec4(vec3(R[1]), 0);
  int nl = normalMap.empty() ? -1 : vfxTextureLayer(normalMap);   // (-1 while it loads: the bump meanwhile)
  g.normal = vec4((float)nl, mode == DecalMode::Lit ? std::max(bump, 0.0f) : 0.0f, 0, 0);
  return true;
}

void decalsDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  auto& d = D();
  Scene& sc = engine().scene;
  std::vector<DecalGpu> list[3];
  double now = sc.time;
  for (auto& [id, e] : sc.entities()) {
    Decal* dc = e->get<Decal>();
    if (!dc || !e->enabled) continue;
    if (dc->born < 0 || dc->born > now) dc->born = now;
    double age = now - dc->born;
    float fade = dc->fadeIn > 0 ? (float)std::min(age / dc->fadeIn, 1.0) : 1.0f;
    if (dc->lifetime > 0) fade *= (float)std::clamp(1.0 - (age - dc->lifetime) / std::max(dc->fadeOut, 0.01f), 0.0, 1.0);
    if (fade <= 0) continue;
    WorldXf xf = sc.world(e.get());
    DecalGpu g;
    vec4 col(dc->color, dc->opacity * fade);
    if (makeGpu(g, f, xf.pos, xf.rot, dc->size * e->scale, dc->texture, dc->frame, dc->cols, dc->rows, col, dc->mode, dc->emissive, dc->angleFade,
                dc->normalMap, dc->bump))
      list[(int)dc->mode].push_back(g);
  }
  for (auto& t : d.ring) {
    double age = now - t.born;
    if (t.life > 0 && age > t.life + t.fadeOut) continue;
    float fade = t.life > 0 ? (float)std::clamp(1.0 - (age - t.life) / t.fadeOut, 0.0, 1.0) : 1.0f;
    if (t.frame && !sc.get(t.frame)) continue;
    WorldXf fx = sc.world(t.frame);
    DecalGpu g;
    float glow = t.mode == DecalMode::Emissive ? 4.0f : 0.0f;
    if (makeGpu(g, f, fx.toWorld(t.pos), fx.rot * t.rot, t.size, t.texture, 0, 1, 1, t.color * vec4(1, 1, 1, fade), t.mode, glow, 1.2))
      list[(int)t.mode].push_back(g);
  }
  size_t total = list[0].size() + list[1].size() + list[2].size();
  d.lastCount = (int)total;
  if (!total) return;
  Shader* S = vfxShader("vfx_decal");
  if (!S->prog) return;
  if (!d.buf) {
    glCreateBuffers(1, &d.buf);
    glNamedBufferStorage(d.buf, sizeof(DecalGpu) * MAX_DECALS, nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  std::vector<DecalGpu> all;
  all.reserve(total);
  int base[3];
  for (int m = 0; m < 3; m++) {
    base[m] = (int)all.size();
    all.insert(all.end(), list[m].begin(), list[m].end());
  }
  if (all.size() > (size_t)MAX_DECALS) all.resize(MAX_DECALS);
  glNamedBufferSubData(d.buf, 0, all.size() * sizeof(DecalGpu), all.data());
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 22, d.buf);
  glUseProgram(S->prog);
  S->set("uViewProj", f.VP);
  S->set("uCamRot", mat3(glm::mat3_cast(f.cam->rot)));
  float th = std::tan(f.cam->fovY * 0.5f);
  S->set("uTan", vec2(th * f.aspect, th));
  S->set("uNear", f.cam->nearZ);
  vfxSetLightUniforms(*S, f);
  glBindTextureUnit(0, vfxG().texArray);
  glBindTextureUnit(1, v.depthCopy);
  glBindVertexArray(I.emptyVao);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LEQUAL);   // back faces behind the scene's surface (reversed-Z): the box reaches it
  glDepthMask(GL_FALSE);
  glEnable(GL_STENCIL_TEST);   // not on surfaces that take no decals (characters: the stencil's bit 0, render.cpp)
  glStencilFunc(GL_EQUAL, 0, 1);
  glStencilMask(0);
  glEnable(GL_CULL_FACE);
  glCullFace(GL_FRONT);
  glEnable(GL_BLEND);
  for (int m = 0; m < 3; m++) {
    int n = std::min((int)list[m].size(), MAX_DECALS - base[m]);
    if (n <= 0) continue;
    if (m == 1) glBlendFunc(GL_DST_COLOR, GL_ZERO);
    else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    S->set("uBase", base[m]);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 36, n);
  }
  glCullFace(GL_BACK);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glDisable(GL_STENCIL_TEST);
}

void decalsShutdown() {
  auto& d = D();
  if (d.buf && !engine().server) glDeleteBuffers(1, &d.buf);
  d = DState{};
}

void decalsRegister() {
  ComponentType t{"Decal", "Effects",
                  "Projects a texture onto whatever is inside its box, along the entity's -Y (scorch, blood, paint, dirt, cracks). "
                  "Lit, multiply or emissive.",
                  {}, [] { return std::make_unique<Decal>(); }};
  t.fields = {KFIELD(Decal, texture, FieldType::String, 0, 0, "built-in: scorch blood paint dirt crack bullet ring splash... or an image path"),
              KFIELD(Decal, size, FieldType::Vec3, 0, 0, "metres: width, projection depth, length"),
              KFIELD(Decal, color, FieldType::Color),
              KFIELD(Decal, opacity, FieldType::Float, 0, 1),
              enumField(KFIELD(Decal, mode, FieldType::Enum), {"Lit", "Multiply", "Emissive"}),
              KFIELD(Decal, emissive, FieldType::Float, 0, 50, "glow (HDR)"),
              KFIELD(Decal, normalMap, FieldType::String, 0, 0, "Lit: a normal map image (empty: relief from the texture's alpha)"),
              KFIELD(Decal, bump, FieldType::Float, 0, 4, "Lit: how much the relief bends the light (0 flat)"),
              KFIELD(Decal, angleFade, FieldType::Angle, 0, 175, "surfaces turned further than this from the projection get none"),
              KFIELD(Decal, fadeIn, FieldType::Float, 0, 10, "seconds"),
              KFIELD(Decal, lifetime, FieldType::Float, 0, 600, "seconds (0 = forever)"),
              KFIELD(Decal, fadeOut, FieldType::Float, 0, 30, "seconds"),
              KFIELD(Decal, frame, FieldType::Int, 0, 63, "cell of a sprite sheet"),
              KFIELD(Decal, cols, FieldType::Int, 1, 8),
              KFIELD(Decal, rows, FieldType::Int, 1, 8)};
  registerComponentType(t);
}

}  // namespace kosmos
