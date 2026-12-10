// render_probes.cpp: reflection probes. A ReflectionProbe is a box in the scene (rooms, caves, halls, a street) whose
// surroundings are pictured into a cubemap from a point inside it: the whole renderer draws the six faces (90 degrees,
// HDR before exposure: ViewTarget::hdrTex), the picture is mip-mapped and prefiltered for GGX like the sky light
// (shaders/ibl.glsl PREFILTER), into one slot of a cubemap array. Lit shaders (skylight.glsl skySpecularAt) take
// reflections from the probes whose box holds the pixel, smallest box first, each fading out over `blend` metres inside
// its walls, the sky light for the rest; with box projection the reflected ray is traced to the box's wall so the
// reflections of a room's walls line up (Lagarde & Zanuttini, "Local Image-based Lighting With Parallax-corrected
// Cubemaps", 2012).
//   Baked     captured when it first appears, again when it moves or is edited, or on `render.probes bake`
//   Realtime  captured again `rate` times a second, one face per frame (a whole capture over six frames)
// Probe views draw without TAA, occlusion culling and point/spot light shadows (they would need per-view history).
#include <algorithm>

#include "editor_internal.h"
#include "render_lighting.h"

namespace kosmos {

struct ReflectionProbe : Component {
  static constexpr const char* TYPE = "ReflectionProbe";
  const char* typeName() const override { return TYPE; }
  vec3 size{10, 5, 10};        // the box (metres, the entity's frame, centred on it)
  float blend = 1;             // metres over which it fades out inside its walls
  int mode = 0;                // 0 baked, 1 realtime
  float rate = 1;              // realtime: whole captures per second
  float intensity = 1;
  bool boxProjection = true;   // reflections line up with the box's walls (rooms); off: as if infinitely far (open spaces)
  vec3 captureOffset{0};       // where it pictures from, relative to the box's centre
};

namespace {
constexpr int MAX_PROBES = 16;
struct GpuProbe {   // std430, shaders/skylight.glsl ReflProbe
  vec4 center;      // camera-relative box centre, w blend (m)
  vec4 halfExt;     // xyz half size, w slot
  vec4 ax, ay, az;  // box axes (world); ax.w 1 = box projection
  vec4 origin;      // camera-relative capture point, w intensity
};
struct ProbeRec {
  dvec3 pos{0}, capPos{0};
  dquat rot{1, 0, 0, 0};
  vec3 half{5};
  float blend = 1, intensity = 1, rate = 1;
  bool box = true, realtime = false;
  u64 key = 0, seen = 0;
  int slot = -1;
  bool ready = false, dirty = true;
  double lastDone = -1e9;
};
struct ProbeState {
  Shader prefilter{"ibl", "PREFILTER"};
  GLuint cubes = 0, capture = 0, ssbo = 0, views[MAX_PROBES] = {};   // ssbo: the view's list (uniform block 10)
  int res = 0, levels = 0;
  ViewTarget vt;
  std::unordered_map<u64, ProbeRec> probes;
  u64 cur = 0;          // the probe being captured, and its next face
  int face = 0;
  u64 frame = 0;
  int captures = 0, faces = 0;
  bool on = true;
  PassTimer timer{"reflection probes (prefilter)"};
};
ProbeState* gP = nullptr;

vec3 faceDir(int face, float s, float t) {   // the GL cubemap convention (ibl.glsl faceDir)
  switch (face) {
    case 0: return vec3(1, -t, -s);
    case 1: return vec3(-1, -t, s);
    case 2: return vec3(s, 1, t);
    case 3: return vec3(s, -1, -t);
    case 4: return vec3(s, -t, 1);
    default: return vec3(-s, -t, -1);
  }
}

void ensureTextures(int res) {
  auto& P = *gP;
  if (P.cubes && P.res == res) return;
  if (P.cubes) {
    glDeleteTextures(MAX_PROBES, P.views);
    glDeleteTextures(1, &P.cubes);
    glDeleteTextures(1, &P.capture);
  }
  P.res = res;
  P.levels = std::max(1, (int)std::log2((float)res) - 1);   // (down to 4 x 4: the roughest reflections)
  glCreateTextures(GL_TEXTURE_CUBE_MAP_ARRAY, 1, &P.cubes);
  glTextureStorage3D(P.cubes, P.levels, GL_RGBA16F, res, res, 6 * MAX_PROBES);
  glTextureParameteri(P.cubes, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTextureParameteri(P.cubes, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &P.capture);
  glTextureStorage2D(P.capture, (int)std::log2((float)res) + 1, GL_RGBA16F, res, res);
  glTextureParameteri(P.capture, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTextureParameteri(P.capture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glGenTextures(MAX_PROBES, P.views);
  for (int k = 0; k < MAX_PROBES; k++) glTextureView(P.views[k], GL_TEXTURE_CUBE_MAP, P.cubes, GL_RGBA16F, 0, P.levels, k * 6, 6);
  for (auto& [id, r] : P.probes) r.ready = false, r.dirty = true;
  P.cur = 0;
}

// one face of the probe being captured; after the sixth its mips and prefiltered levels
void captureFace(ProbeRec& r, const FrameScene& fs, const RenderSettings& rs0) {
  auto& P = *gP;
  RenderSettings rs = rs0;
  rs.taa = false, rs.renderScale = 1, rs.dynamicResolution = false, rs.occlusionCulling = false, rs.lightShadowMax = 0;
  rs.contactShadows = false, rs.bloom = false, rs.sunRays = false, rs.lensFlare = false, rs.dof = false, rs.motionBlur = false;
  rs.giDrive = false;   // (the GI stays round the player's camera)
  Camera cam;
  cam.pos = r.capPos;
  vec3 c = faceDir(P.face, 0, 0);
  cam.rot = dquat(glm::quat_cast(mat3(faceDir(P.face, 1, 0) - c, faceDir(P.face, 0, 1) - c, -c)));
  cam.fovY = glm::radians(90.0f);
  cam.nearZ = 0.05f;
  P.vt.resize(ivec2(P.res));
  renderer().render(P.vt, cam, fs, rs);
  glCopyImageSubData(P.vt.hdrTex, GL_TEXTURE_2D, 0, 0, 0, 0, P.capture, GL_TEXTURE_CUBE_MAP, 0, 0, 0, P.face, P.res, P.res, 1);
  P.faces++;
  if (++P.face < 6) return;
  // all six: mips, the sharp level as it is, then the rougher ones prefiltered (GGX)
  P.timer.begin();
  glGenerateTextureMipmap(P.capture);
  glCopyImageSubData(P.capture, GL_TEXTURE_CUBE_MAP, 0, 0, 0, 0, P.cubes, GL_TEXTURE_CUBE_MAP_ARRAY, 0, 0, 0, r.slot * 6, P.res, P.res, 6);
  Shader& F = P.prefilter;
  glUseProgram(F.prog);
  glBindTextureUnit(0, P.capture);
  F.set("uSrcSize", (float)P.res);
  F.set("uSamples", 32);
  for (int L = 1; L < P.levels; L++) {
    int size = std::max(1, P.res >> L);
    float x = (float)L / (float)(P.levels - 1);
    F.set("uSize", size);
    F.set("uRough", 1.0f - std::sqrt(std::max(0.0f, 1.0f - x)));   // inverse of lod = r * (2 - r) (skylight.glsl)
    glBindImageTexture(0, P.views[r.slot], L, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute((size + 7) / 8, (size + 7) / 8, 6);
  }
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  P.timer.end();
  r.ready = true;
  r.dirty = false;
  r.lastDone = nowSeconds();
  P.captures++;
  P.cur = 0;
  P.face = 0;
}

void drawBox(const ProbeRec& r, vec4 col) {
  Renderer& R = renderer();
  dvec3 c[8];
  for (int i = 0; i < 8; i++)
    c[i] = r.pos + r.rot * dvec3((i & 1 ? 1 : -1) * r.half.x, (i & 2 ? 1 : -1) * r.half.y, (i & 4 ? 1 : -1) * r.half.z);
  for (int i = 0; i < 8; i++)
    for (int b : {1, 2, 4})
      if (!(i & b)) R.line(c[i], c[i | b], col);
  R.line(r.capPos - r.rot * dvec3(0.2, 0, 0), r.capPos + r.rot * dvec3(0.2, 0, 0), col);
  R.line(r.capPos - r.rot * dvec3(0, 0.2, 0), r.capPos + r.rot * dvec3(0, 0.2, 0), col);
}
}  // namespace

void probesInit(Renderer::Impl& I) {
  gP = new ProbeState();
  I.extraShaders.push_back(&gP->prefilter);
}
void probesShutdown(Renderer::Impl& I) {
  if (!gP) return;
  auto& P = *gP;
  P.vt.destroy();
  if (P.cubes) {
    glDeleteTextures(MAX_PROBES, P.views);
    glDeleteTextures(1, &P.cubes);
    glDeleteTextures(1, &P.capture);
  }
  if (P.ssbo) glDeleteBuffers(1, &P.ssbo);
  P.timer.destroy();
  auto& ex = I.extraShaders;
  ex.erase(std::remove(ex.begin(), ex.end(), &P.prefilter), ex.end());
  if (P.prefilter.prog) glDeleteProgram(P.prefilter.prog);
  delete gP;
  gP = nullptr;
}

// every frame before the views (scene_camera.cpp sceneCamerasRenderTargets): the scene's probes, slots, captures
void reflectionProbesUpdate(const FrameScene& fs) {
  if (!gP || !renderer().ready() || !gP->prefilter.prog) return;
  auto& P = *gP;
  Engine& en = engine();
  P.frame++;
  bool editor = !en.playing() && en.mode == Mode::Editor;
  for (auto& [id, e] : en.scene.entities()) {
    const ReflectionProbe* c = e->get<ReflectionProbe>();
    if (!c || !e->enabled) continue;
    WorldXf w = en.scene.world(e.get());
    ProbeRec& r = P.probes[id];
    r.pos = w.pos, r.rot = w.rot;
    r.half = glm::max(c->size * 0.5f, vec3(0.05f));
    r.capPos = w.pos + w.rot * dvec3(glm::clamp(c->captureOffset, -r.half, r.half));
    r.blend = std::max(0.01f, c->blend), r.intensity = c->intensity, r.rate = std::max(0.01f, c->rate);
    r.box = c->boxProjection, r.realtime = c->mode == 1;
    u64 k = hashCombine((u64)std::llround(r.capPos.x * 100), (u64)std::llround(r.capPos.y * 100) ^ (u64)std::llround(r.capPos.z * 100) << 24);
    k = hashCombine(k, (u64)std::llround(r.half.x * 100) ^ (u64)std::llround(r.half.y * 100) << 20 ^ (u64)std::llround(r.half.z * 100) << 40);
    k = hashCombine(k, (u64)std::llround(w.rot.x * 1e4) ^ (u64)std::llround(w.rot.y * 1e4) << 16 ^ (u64)std::llround(w.rot.z * 1e4) << 32);
    if (k != r.key) r.key = k, r.dirty = true;
    r.seen = P.frame;
    if (editor) drawBox(r, id == E.selected ? vec4(0.4f, 0.9f, 1.0f, 1) : vec4(0.4f, 0.7f, 0.9f, 0.35f));
  }
  std::vector<int> used;
  for (auto it = P.probes.begin(); it != P.probes.end();) {
    if (it->second.seen != P.frame) {
      if (P.cur == it->first) P.cur = 0, P.face = 0;
      it = P.probes.erase(it);
    } else {
      if (it->second.slot >= 0) used.push_back(it->second.slot);
      ++it;
    }
  }
  if (P.probes.empty() || !P.on) return;
  ensureTextures(std::clamp(en.rs.probeRes, 32, 512));
  // slots (the nearest probes when there are more than slots)
  std::vector<std::pair<double, u64>> want;
  for (auto& [id, r] : P.probes)
    if (r.slot < 0) want.push_back({glm::distance(r.pos, en.editorCam.pos), id});
  std::sort(want.begin(), want.end());
  for (auto& [d, id] : want)
    for (int s = 0; s < MAX_PROBES; s++)
      if (std::find(used.begin(), used.end(), s) == used.end()) {
        P.probes[id].slot = s, P.probes[id].dirty = true;
        used.push_back(s);
        break;
      }
  // the next capture: changed probes first, then realtime ones that are due (the longest waiting)
  double now = nowSeconds();
  if (!P.cur || !P.probes.count(P.cur) || P.probes[P.cur].slot < 0) {
    P.cur = 0, P.face = 0;
    double best = -1;
    for (auto& [id, r] : P.probes) {
      if (r.slot < 0) continue;
      double wait = r.dirty ? 1e9 : (r.realtime ? now - r.lastDone - 1.0 / r.rate : -1);
      if (wait >= 0 && wait > best) best = wait, P.cur = id;
    }
  }
  if (!P.cur) return;
  ProbeRec& r = P.probes[P.cur];
  int faces = r.realtime && r.ready ? 1 : 6;   // (a new or changed probe in one go)
  for (int i = 0; i < faces && P.cur; i++) captureFace(r, fs, en.rs);
}

// this view's probes (camera-relative), for skylight.glsl; smallest boxes first
void probesPrepareView(Renderer::Impl& I, FrameCtx& f) {
  (void)I;
  if (!gP) return;
  auto& P = *gP;
  std::vector<GpuProbe> v;
  struct S { float vol; GpuProbe g; };
  std::vector<S> list;
  if (P.on && f.rs->reflectionProbes)
    for (auto& [id, r] : P.probes) {
      if (!r.ready || r.slot < 0) continue;
      mat3 B = mat3(glm::mat3_cast(r.rot));
      GpuProbe g;
      g.center = vec4(vec3(r.pos - f.cam->pos), r.blend);
      g.halfExt = vec4(r.half, (float)r.slot);
      g.ax = vec4(B[0], r.box ? 1.0f : 0.0f), g.ay = vec4(B[1], 0), g.az = vec4(B[2], 0);
      g.origin = vec4(vec3(r.capPos - f.cam->pos), r.intensity);
      list.push_back({r.half.x * r.half.y * r.half.z, g});
    }
  std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.vol < b.vol; });
  if (list.size() > MAX_PROBES) list.resize(MAX_PROBES);
  struct Head { vec4 h; } head{vec4((float)list.size(), (float)std::max(0, P.levels - 1), 0, 0)};
  size_t bytes = sizeof(Head) + list.size() * sizeof(GpuProbe);
  if (!P.ssbo) {   // (uniform block 10, skylight.glsl ReflProbes)
    glCreateBuffers(1, &P.ssbo);
    glNamedBufferStorage(P.ssbo, sizeof(Head) + MAX_PROBES * sizeof(GpuProbe), nullptr, GL_DYNAMIC_STORAGE_BIT);
  }
  std::vector<u8> blob(bytes);
  memcpy(blob.data(), &head, sizeof(Head));
  for (size_t i = 0; i < list.size(); i++) memcpy(blob.data() + sizeof(Head) + i * sizeof(GpuProbe), &list[i].g, sizeof(GpuProbe));
  glNamedBufferSubData(P.ssbo, 0, bytes, blob.data());
}
void probesBind() {
  if (!gP) return;
  if (!gP->ssbo) {   // (never prepared: an empty list)
    std::vector<u8> z(sizeof(vec4) + MAX_PROBES * sizeof(GpuProbe), 0);
    glCreateBuffers(1, &gP->ssbo);
    glNamedBufferStorage(gP->ssbo, z.size(), z.data(), GL_DYNAMIC_STORAGE_BIT);
  }
  glBindBufferBase(GL_UNIFORM_BUFFER, 10, gP->ssbo);
  glBindTextureUnit(17, gP->cubes);
}

void registerReflectionProbe() {
  ComponentType t{"ReflectionProbe", "Rendering",
                  "Reflections for the inside of a box (rooms, caves, halls, streets): its surroundings pictured from a point and "
                  "reflected by shiny surfaces in the box instead of the sky. Baked: pictured once (and when moved or edited); "
                  "Realtime: again and again.",
                  {}, [] { return std::make_unique<ReflectionProbe>(); }};
  t.fields = {KFIELD(ReflectionProbe, size, FieldType::Vec3, 0.1f, 2000, "the box (metres) it covers, centred on the entity"),
              KFIELD(ReflectionProbe, blend, FieldType::Float, 0.01f, 50, "metres over which it fades out inside its walls"),
              enumField(KFIELD(ReflectionProbe, mode, FieldType::Enum, 0, 0, "Baked: pictured once; Realtime: again rate times a second"), {"Baked", "Realtime"}),
              KFIELD(ReflectionProbe, rate, FieldType::Float, 0.01f, 30, "realtime: pictures per second (one face per frame)"),
              KFIELD(ReflectionProbe, intensity, FieldType::Float, 0, 8),
              KFIELD(ReflectionProbe, boxProjection, FieldType::Bool, 0, 0, "reflections line up with the box's walls (rooms); off: far away (open spaces)"),
              KFIELD(ReflectionProbe, captureOffset, FieldType::Vec3, -1000, 1000, "where it pictures from, relative to the box's centre")};
  registerComponentType(t);
  registerCommand("render.probes", "render.probes [bake|on|off]: reflection probes (ready, captures); bake pictures every probe again", [](auto& a) {
    if (!gP) return json{{"error", "no renderer"}};
    if (a.size() > 1 && a[1] == "bake")
      for (auto& [id, r] : gP->probes) r.dirty = true;
    if (a.size() > 1 && (a[1] == "on" || a[1] == "off")) gP->on = engine().rs.reflectionProbes = a[1] == "on";
    int ready = 0;
    for (auto& [id, r] : gP->probes) ready += r.ready;
    return json{{"probes", (int)gP->probes.size()}, {"ready", ready}, {"captures", gP->captures}, {"faces", gP->faces},
                {"res", gP->res}, {"on", gP->on}, {"prefilterMs", gP->timer.ms}};
  });
}

}  // namespace kosmos
