// render_retro.cpp: (polishA) retro looks, independent of render.quality.
//  - RetroLook (component) on the world (any entity that is not a camera: the whole game), or on a Camera entity (only
//    while looking through it), with presets: "PS1" (all of the below) and "Low-poly" (flat or toon shading only).
//  - The PS1 look: vertex snapping to the low-resolution grid (shaders/retro.glsl), affine texture warp (pbr.glsl's
//    RETRO variant: uv without perspective), crisp textures (nearest texels, render_pbr.cpp's pixel sampler), low
//    internal resolution blown up with nearest filtering, colour depth (5 bits a channel: the PS1's 15-bit colour)
//    with a 4x4 ordered dither, distance fog toward a colour (shaders/retro_post.glsl).
//  - Flat shading (one normal per face) and toon shading (light in steps) for stylized low-poly kits.
//  The screen pass runs after the tonemap (and the render-scale upscale) and before the 2D / UI passes, so menus stay
//  sharp. Models get the vertex effects; terrain, voxels and particles get the screen ones (resolution, colour, fog).
// Console: render.retro [off|ps1|lowpoly|flat|toon] (on the open scene's World), render.retro.info.
#include "render_retro.h"

#include <glad/gl.h>

#include "app.h"
#include "scene.h"

namespace kosmos {

extern bool g_pixelSamplerAll;   // render_pbr.cpp

struct RetroLook : Component {
  static constexpr const char* TYPE = "RetroLook";
  const char* typeName() const override { return TYPE; }
  int height = 240;            // internal lines (0: the full resolution)
  bool snapVertices = true;    // vertices on the low-resolution grid
  float snapStrength = 1;      // (polishB) 1: the low-resolution grid; less: a finer grid (less wobble)
  bool affine = true;          // textures without perspective correction
  bool crispTextures = true;   // nearest texels on every model
  int colorBits = 5;           // per channel (8: full)
  float dither = 1;            // ordered dither strength (0: plain banding)
  bool fog = true;
  float fogStart = 15, fogEnd = 90;   // metres
  vec3 fogColor{0.45f, 0.47f, 0.55f};
  float fogStrength = 1;
  int shading = 0;             // 0 smooth, 1 flat, 2 toon, 3 flat + toon
  float toonSteps = 1;         // steps per doubling of light
};

namespace {

struct RetroParams {
  bool on = false;
  RetroLook l;
};
struct RetroState {
  Shader pbrRetro{"pbr", "RETRO"}, post{"retro_post"};
  struct View {
    GLuint tex = 0, fbo = 0;
    ivec2 size{0};
  };
  std::unordered_map<const ViewTarget*, View> views;
  struct Entry {
    dvec3 pos;
    bool camera;
    RetroLook l;
    u32 id = 0;
  };
  std::vector<Entry> list;   // every enabled RetroLook (refreshed each frame)
  u64 frames = 0, passes = 0;
};
RetroState* gR = nullptr;
int g_forceHeight = -1;   // >= 0: every view gets the PS1 look at this many lines (import.restyle's previews)
std::vector<RetroState::Entry> g_list;   // (kept apart from the GL state: the scene side runs without a renderer)

void collect(double) {
  g_list.clear();
  Scene& sc = engine().scene;
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (RetroLook* r = e->get<RetroLook>()) g_list.push_back({sc.world(e.get()).pos, e->get("Camera") != nullptr, *r, id});
  }
  // (polishB) two world looks: the one with the lowest entity id, every frame (the map's order could change when
  // entities came and went, and the view swapped looks - their fog and resolution - between frames)
  std::sort(g_list.begin(), g_list.end(), [](auto& a, auto& b) { return a.id < b.id; });
}
// the look for this view: one on the camera it is seen through, else the world's
RetroParams paramsForCam(const Camera* cam);
RetroParams paramsFor(const FrameCtx& f) { return paramsForCam(f.cam); }
RetroParams paramsForCam(const Camera* cam) {
  RetroParams p;
  if (g_forceHeight >= 0) {
    p.on = true, p.l.height = g_forceHeight, p.l.fog = false;
    return p;
  }
  const RetroState::Entry* world = nullptr;
  for (auto& e : g_list) {
    if (e.camera && cam && glm::length(e.pos - cam->pos) < 0.05) {
      p.on = true, p.l = e.l;
      return p;
    }
    if (!e.camera && !world) world = &e;
  }
  if (world) p.on = true, p.l = world->l;
  return p;
}
// (polishB) a whole number of screen pixels per big pixel: 240 lines on 1080 (4.5 each) made rows of 4 and 5 alternate,
// lines that crawled whenever anything moved. The nearest whole scale to the lines asked for; the picture is cropped
// by under one big pixel round the edge (centred)
int lowScale(const RetroLook& l, ivec2 full) {
  if (l.height <= 0 || l.height >= full.y) return 1;
  return std::max(1, (int)std::lround((double)full.y / std::max(l.height, 32)));
}
ivec2 lowSize(const RetroLook& l, ivec2 full) {
  int k = lowScale(l, full);
  return k <= 1 ? full : (full + k - 1) / k;
}

}  // namespace

void retroForce(int height) { g_forceHeight = height; }
// (polishB) the whole scale a low-resolution retro look draws this camera's view at (1: none). The 3D view is drawn at
// that resolution (render_taa.cpp taaRenderTarget) so textures pick their mip levels, TAA and snapping work on the big
// pixels: drawn at full size and averaged down, detail finer than a big pixel aliased and crawled as the view moved
int retroScale(const Camera& cam, ivec2 full) {
  if (!gR) return 1;
  RetroParams p = paramsForCam(&cam);
  return p.on ? lowScale(p.l, full) : 1;
}

void retroInit(Renderer::Impl& I) {
  gR = new RetroState();
  for (Shader* s : {&gR->pbrRetro, &gR->post}) I.extraShaders.push_back(s);
}
void retroShutdown(Renderer::Impl& I) {
  if (!gR) return;
  for (auto& [vt, v] : gR->views) {
    if (v.fbo) glDeleteFramebuffers(1, &v.fbo);
    if (v.tex) glDeleteTextures(1, &v.tex);
  }
  auto& ex = I.extraShaders;
  for (Shader* s : {&gR->pbrRetro, &gR->post}) {
    ex.erase(std::remove(ex.begin(), ex.end(), s), ex.end());
    if (s->prog) glDeleteProgram(s->prog);
  }
  delete gR;
  gR = nullptr;
}

void retroUniforms(Shader& P, const FrameCtx& f) {
  RetroParams p = paramsFor(f);
  vec4 u(0);
  if (p.on) {
    ivec2 lo = lowSize(p.l, f.vt->size);
    if (p.l.snapVertices) {
      float k = 1.0f / std::clamp(p.l.snapStrength, 0.05f, 1.0f);
      float s = (float)lowScale(p.l, f.vt->size);   // (the big pixels' own grid: the view's size over the whole scale)
      u.x = f.vt->size.y / s * k, u.y = f.vt->size.x / s * k;
      (void)lo;
    }
    u.z = (float)std::clamp(p.l.shading, 0, 3);
    u.w = p.l.toonSteps;
  }
  P.set("uRetro", u);
  g_pixelSamplerAll = p.on && p.l.crispTextures;
}

Shader* retroModelProgram(Renderer::Impl& I, const FrameCtx& f) {
  if (!gR || !gR->pbrRetro.prog) return &I.pbr;
  RetroParams p = paramsFor(f);
  return p.on && p.l.affine ? &gR->pbrRetro : &I.pbr;
}

void retroPost(Renderer::Impl& I, FrameCtx& f, ViewTarget& out) {
  if (!gR || !gR->post.prog || !out.outTex) return;
  gR->frames++;
  RetroParams p = paramsFor(f);
  if (!p.on) return;
  const RetroLook& l = p.l;
  ivec2 lo = lowSize(l, out.size);
  bool colour = l.colorBits >= 1 && l.colorBits < 8;
  if (lo == out.size && !colour && !(l.fog && l.fogStrength > 0)) return;
  auto& v = gR->views[&out];
  if (v.size != lo || !v.tex) {
    if (v.fbo) glDeleteFramebuffers(1, &v.fbo);
    if (v.tex) glDeleteTextures(1, &v.tex);
    glCreateTextures(GL_TEXTURE_2D, 1, &v.tex);
    glTextureStorage2D(v.tex, 1, GL_RGBA8, lo.x, lo.y);
    glCreateFramebuffers(1, &v.fbo);
    glNamedFramebufferTexture(v.fbo, GL_COLOR_ATTACHMENT0, v.tex, 0);
    v.size = lo;
  }
  Shader& S = gR->post;
  glBindFramebuffer(GL_FRAMEBUFFER, v.fbo);
  glViewport(0, 0, lo.x, lo.y);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glUseProgram(S.prog);
  glBindTextureUnit(0, out.outTex);
  glBindTextureUnit(1, f.vt->depth);
  S.set("uLow", vec2(lo));
  int k = lowScale(l, out.size);
  ivec2 off = (out.size - lo * k) / 2;   // (<= 0: centred, the overhang clipped)
  S.set("uMap", vec3((float)k, (float)off.x, (float)off.y));
  S.set("uFog", vec4(l.fogStart, l.fogEnd, l.fog ? std::clamp(l.fogStrength, 0.0f, 1.0f) : 0.0f, f.cam ? f.cam->nearZ : 0.05f));
  S.set("uFogColor", l.fogColor);
  S.set("uColor", vec2(colour ? (float)(1 << l.colorBits) : 0.0f, std::clamp(l.dither, 0.0f, 2.0f)));
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  // blown up with nearest filtering: big crisp pixels
  glBlitNamedFramebuffer(v.fbo, out.outFbo, 0, 0, lo.x, lo.y, off.x, off.y, off.x + lo.x * k, off.y + lo.y * k, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  gR->passes++;
}

// ---- the component and the console ------------------------------------------------------------------------------------
static void preset(RetroLook& r, const std::string& name) {
  r = RetroLook{};
  if (name == "lowpoly" || name == "flat" || name == "toon") {   // shading only, full resolution and colour
    r.height = 0, r.snapVertices = r.affine = r.crispTextures = false, r.colorBits = 8, r.fog = false;
    r.shading = name == "flat" ? 1 : name == "toon" ? 2 : 3;
  }
}

void registerRetro() {
  {
    ComponentType t{"RetroLook", "Rendering",
                    "A retro look: on the world (every view) or on a Camera (that view). PS1: vertex snapping, affine textures, crisp texels, low resolution, "
                    "15-bit colour with dithering, distance fog. Flat / toon shading for low-poly kits.",
                    {}, [] { return std::make_unique<RetroLook>(); }};
    static const std::vector<std::string> shadings = {"Smooth", "Flat", "Toon", "Flat + toon"};
    t.fields = {inGroup(KFIELD(RetroLook, height, FieldType::Int, 0, 1080, "internal lines (240: the PS1; 0: full resolution)"), "Screen"),
                inGroup(KFIELD(RetroLook, colorBits, FieldType::Int, 1, 8, "bits per colour channel (5: the PS1's 15-bit colour; 8: full)"), "Screen"),
                inGroup(KFIELD(RetroLook, dither, FieldType::Float, 0, 2, "ordered dither strength"), "Screen"),
                inGroup(KFIELD(RetroLook, snapVertices, FieldType::Bool, 0, 0, "vertices snap to the low-resolution grid (they wobble)"), "Models"),
                inGroup(KFIELD(RetroLook, snapStrength, FieldType::Float, 0.05f, 1, "1: the low-resolution grid; less: a finer grid (less wobble)"), "Models"),
                inGroup(KFIELD(RetroLook, affine, FieldType::Bool, 0, 0, "textures without perspective correction (they swim)"), "Models"),
                inGroup(KFIELD(RetroLook, crispTextures, FieldType::Bool, 0, 0, "nearest texels on every model"), "Models"),
                inGroup(enumField(KFIELD(RetroLook, shading, FieldType::Enum), shadings), "Models"),
                inGroup(KFIELD(RetroLook, toonSteps, FieldType::Float, 0.25f, 4, "toon: steps per doubling of light"), "Models"),
                inGroup(KFIELD(RetroLook, fog, FieldType::Bool), "Fog"),
                inGroup(KFIELD(RetroLook, fogStart, FieldType::Float, 0, 2000, "metres"), "Fog"),
                inGroup(KFIELD(RetroLook, fogEnd, FieldType::Float, 1, 5000, "metres"), "Fog"),
                inGroup(KFIELD(RetroLook, fogColor, FieldType::Color), "Fog"),
                inGroup(KFIELD(RetroLook, fogStrength, FieldType::Float, 0, 1), "Fog")};
    registerComponentType(t);
  }
  engine().addUpdateHook(collect);
  registerCommand("render.retro", "render.retro [off|ps1|lowpoly|flat|toon] [entity]: a RetroLook preset on the World (or the entity); no argument: what is on",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    u32 id = a.size() > 2 ? (u32)std::stoul(a[2]) : 0;
                    if (!id)
                      for (auto& [eid, e] : sc.entities())
                        if (e->get("World")) id = eid;
                    Entity* e = sc.get(id);
                    if (a.size() < 2) {
                      json j = json::array();
                      for (auto& x : g_list) j.push_back(json{{"camera", x.camera}, {"height", x.l.height}, {"shading", x.l.shading}, {"colorBits", x.l.colorBits}});
                      return json{{"looks", j}};
                    }
                    if (!e) return json{{"error", "no World entity (give one)"}};
                    if (a[1] == "off") {
                      if (Component* c = e->get("RetroLook")) sc.removeComponent(e, c);
                      return json{{"retro", "off"}, {"entity", id}};
                    }
                    RetroLook* r = static_cast<RetroLook*>(e->get("RetroLook"));
                    if (!r) r = static_cast<RetroLook*>(sc.addComponent(e, "RetroLook"));
                    if (!r) return json{{"error", "cannot add RetroLook"}};
                    preset(*r, a[1]);
                    return json{{"retro", a[1]}, {"entity", id}};
                  });
  registerCommand("render.retro.info", "render.retro.info: frames seen, screen passes drawn, the RETRO model program compiled", [](auto&) {
    return json{{"frames", gR ? gR->frames : 0}, {"passes", gR ? gR->passes : 0}, {"affineProgram", gR && gR->pbrRetro.prog != 0},
                {"postProgram", gR && gR->post.prog != 0}, {"looks", (int)g_list.size()}};
  });
}

}  // namespace kosmos
