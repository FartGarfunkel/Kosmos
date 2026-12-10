// render_look.cpp: how a world looks after lighting (render_lighting.h), and the renderer's scalability.
//  - Look (component): a world's colour grade (white balance, contrast, saturation, lift/gamma/gain) baked on the CPU
//    into a 32^3 LUT applied after the tonemapper, its exposure offset and tonemapper, and its height fog (post.glsl
//    fades the ground into the exact sky colour behind it, DokuQuest's "fog meets the sky").
//  - Tonemap extras (tonemap.glsl): AgX (Godot's port of Blender's) or ACES, DokuQuest sun rays and lens flare,
//    vignette.
//  - Quality presets Low / Medium / High / Ultra (applyQualityPreset), picked once by a short GPU benchmark on the first
//    run of an install (not under the headless test driver), `render.quality`.
//  - `render.passes` (GPU ms of every lighting pass) and the editor's Lighting panel.
#include <imgui.h>

#include <algorithm>

#include "app.h"
#include "render_lighting.h"
#include "render_retro.h"   // (polishA)

namespace kosmos {

// ---- the Look component -----------------------------------------------------------------------------------------------
struct Look : Component {
  static constexpr const char* TYPE = "Look";
  const char* typeName() const override { return TYPE; }
  int tonemapper = 0;          // 0 the render settings', 1 ACES, 2 AgX
  float exposureEV = 0;        // stops added to the exposure
  float contrast = 1, saturation = 1;
  float temperature = 0, tint = 0;   // -1 cool .. 1 warm; -1 green .. 1 magenta
  vec3 lift{0}, gamma{1}, gain{1};   // shadows / midtones / highlights (ASC CDL-like: (x * gain + lift) ^ (1/gamma))
  float fogDensity = 0;        // per km at fogHeight (0: none)
  float fogHeight = 0;         // metres over the ground's origin plane (flat world) or the sea (planet)
  float fogFalloff = 60;       // metres: the fog thins by e every this much higher
  float vignette = -1;         // < 0: the render settings'
  // an HDRI sky (polishB, render_sky.cpp): an equirectangular .hdr / .exr as the sky light (and the background)
  std::string hdri;
  float hdriIntensity = 1;
  float hdriRotation = 0;      // degrees round "up"
  bool hdriBackground = true;  // false: it lights the world, the atmosphere stays the background
};

namespace {

json fail(const std::string& m) { return json{{"error", m}}; }

struct LookParams {
  bool any = false;
  u32 entity = 0;
  Look look;
};

struct LookState {
  std::vector<LookParams> looks;   // every enabled Look of the scene (refreshed each frame)
  GLuint lut = 0;
  u64 lutKey = 0;
  bool lutIdentity = true;
  // first-run benchmark
  int benchState = 0;   // 0 waiting, 1 measuring, 2 done
  int benchFrames = 0;
  double benchSum = 0;
  u64 benchStart = 0;
  PassTimer tTonemap{"tonemap + rays + grade"};
};
LookState& LS() {
  static LookState s;
  return s;
}

const Look* lookFor(const FrameCtx& f) {
  auto& L = LS();
  const Look* global = nullptr;
  for (auto& p : L.looks) {
    if (f.near && p.entity == f.near->entity) return &p.look;
    if (!global) global = &p.look;
  }
  return global;
}

// ---- the grade LUT ------------------------------------------------------------------------------------------------------
float srgbToLin(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float linToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

vec3 gradeColor(const Look& L, vec3 s) {
  vec3 c(srgbToLin(s.x), srgbToLin(s.y), srgbToLin(s.z));
  // white balance: warm/cool along blue-orange, tint along green-magenta (gains, luminance kept)
  vec3 wb = vec3(1.0f + 0.10f * L.temperature, 1.0f, 1.0f - 0.10f * L.temperature) * vec3(1.0f + 0.05f * L.tint, 1.0f - 0.08f * L.tint, 1.0f + 0.05f * L.tint);
  wb /= glm::dot(wb, vec3(0.2126f, 0.7152f, 0.0722f));
  c *= wb;
  // lift / gamma / gain
  c = glm::max(c * L.gain + L.lift * (1.0f - c), vec3(0));
  c = glm::pow(c, 1.0f / glm::max(L.gamma, vec3(0.05f)));
  // contrast round middle grey (in log space), saturation round luminance
  const float mid = 0.18f;
  c = glm::max(c, vec3(1e-6f));
  c = mid * glm::pow(c / mid, vec3(L.contrast));
  float y = glm::dot(c, vec3(0.2126f, 0.7152f, 0.0722f));
  c = glm::max(glm::mix(vec3(y), c, L.saturation), vec3(0));
  c = glm::clamp(c, vec3(0), vec3(1));
  return vec3(linToSrgb(c.x), linToSrgb(c.y), linToSrgb(c.z));
}

void bakeLut(const Look* L) {
  auto& S = LS();
  u64 key = 0x10c;
  if (L) {
    const float* p = &L->contrast;   // contrast .. gain: 13 floats
    for (int i = 0; i < 13; i++) key = hashCombine(key, (u64)(i64)std::llround(p[i] * 1e5));
  }
  if (S.lut && key == S.lutKey) return;
  S.lutKey = key;
  S.lutIdentity = !L || (L->contrast == 1 && L->saturation == 1 && L->temperature == 0 && L->tint == 0 && L->lift == vec3(0) &&
                         L->gamma == vec3(1) && L->gain == vec3(1));
  const int N = 32;
  std::vector<u8> px((size_t)N * N * N * 4);
  Look id;
  for (int b = 0; b < N; b++)
    for (int g = 0; g < N; g++)
      for (int r = 0; r < N; r++) {
        vec3 c = gradeColor(L ? *L : id, vec3(r, g, b) / float(N - 1));
        u8* o = &px[(((size_t)b * N + g) * N + r) * 4];
        o[0] = (u8)std::lround(c.x * 255), o[1] = (u8)std::lround(c.y * 255), o[2] = (u8)std::lround(c.z * 255), o[3] = 255;
      }
  if (!S.lut) {
    glCreateTextures(GL_TEXTURE_3D, 1, &S.lut);
    glTextureStorage3D(S.lut, 1, GL_RGBA8, N, N, N);
    glTextureParameteri(S.lut, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(S.lut, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(S.lut, w, GL_CLAMP_TO_EDGE);
  }
  glTextureSubImage3D(S.lut, 0, 0, 0, 0, N, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
}

// Godot's allenwp curve constants for AgX (environment_storage.cpp; MIT, Godot Engine contributors)
vec4 agxParams(float contrast) {
  const float cross = 0.18f, shoulderMax = 1.0f - cross, white = 16.29f;
  float toeA = ((1.0f / cross) - 1.0f) * std::pow(cross, contrast);
  float den = std::pow(cross, contrast) + toeA;
  float slope = (contrast * std::pow(cross, contrast - 1.0f) * toeA) / (den * den);
  float w = (white - cross) * (white - cross) / shoulderMax * slope;
  return vec4(contrast, toeA, slope, w);
}

}  // namespace

// the world's HDRI sky (render_sky.cpp): path, intensity, rotation (degrees), shown as the background
bool lookHdri(const FrameCtx& f, std::string& path, float& intensity, float& rotation, bool& background) {
  const Look* L = lookFor(f);
  if (!L || L->hdri.empty()) return false;
  path = L->hdri, intensity = L->hdriIntensity, rotation = L->hdriRotation, background = L->hdriBackground;
  return true;
}

// fog for post.glsl (render_sky.cpp sets it): x density per metre at the base, y 1/falloff, z the camera's height over
// the base, w 1 = on; up = "up" at the camera
bool lookFog(const FrameCtx& f, vec4& fog, vec3& up) {
  const Look* L = lookFor(f);
  if (!f.rs->heightFog || !f.near) return false;
  float density = 0, base = 0, falloff = 60;
  if (L) density = L->fogDensity / 1000.0f, base = L->fogHeight, falloff = std::max(1.0f, L->fogFalloff);
  else if (f.near->flat && f.near->atmosphere) density = 0.12f / 1000.0f, base = 0, falloff = 35;   // a little valley mist
  if (density <= 0) return false;
  const Camera& cam = *f.cam;
  double h;
  if (f.near->flat) {
    dvec3 u = f.near->terrainRot * dvec3(0, 1, 0);
    h = glm::dot(cam.pos - f.near->terrainPos, u);
    up = vec3(u);
  } else {
    dvec3 d = cam.pos - f.near->center;
    double r = glm::length(d);
    up = vec3(d / r);
    h = r - (f.near->ocean ? f.near->seaRadius : f.near->radius);
  }
  fog = vec4(density, 1.0f / falloff, (float)(h - base), 1);
  return true;
}

void lookTonemapUniforms(Renderer::Impl& I, const FrameCtx& f, Shader& T) {
  (void)I;
  const RenderSettings& rs = *f.rs;
  const Look* L = lookFor(f);
  int tm = L && L->tonemapper > 0 ? L->tonemapper - 1 : rs.tonemapper;
  T.set("uTonemapper", tm);
  T.set("uAgx", agxParams(std::clamp(rs.agxContrast, 0.8f, 2.0f)));
  // AgX keeps mid grey at 0.18 (ACES fit lifts it): +0.4 EV keeps the scenes' brightness where they were tuned
  float ev = (L ? L->exposureEV : 0.0f) + (tm == 1 ? 0.4f : 0.0f);
  T.set("uExposure", rs.exposure * std::exp2(ev));
  bool grade = rs.grading && L && rs.debugView == 0;
  if (grade) bakeLut(L);
  grade = grade && !LS().lutIdentity && LS().lut;
  T.set("uGradeOn", grade ? 1 : 0);
  if (grade) glBindTextureUnit(2, LS().lut);
  T.set("uVignette", rs.debugView ? 0.0f : (L && L->vignette >= 0 ? L->vignette : rs.vignette));
  glBindTextureUnit(3, f.vt->depth);
  // the sun on screen (for rays and the flare)
  vec4 sun(0.5f, 0.5f, 0, f.aspect);
  float rays = 0, flare = 0;
  if (f.hasSun && rs.debugView == 0 && !f.cam->ortho) {
    vec4 c = f.VPnoJitter * vec4(f.sunDir, 0.0f);
    if (c.w > 1e-4f) {
      vec2 uv = vec2(c) / c.w * 0.5f + 0.5f;
      if (uv.x > -0.4f && uv.x < 1.4f && uv.y > -0.4f && uv.y < 1.4f) sun = vec4(uv, 1, f.aspect);
    }
    // rays need a sky to scatter in; strongest with the sun low
    float up = f.near ? glm::dot(glm::normalize(-f.planetCenter), f.sunDir) : 1.0f;
    if (rs.sunRays && skyCameraInAir(f)) rays = rs.sunRaysStrength * glm::smoothstep(-0.05f, 0.05f, up) * (1.0f - 0.5f * glm::smoothstep(0.2f, 0.8f, up));
    if (rs.lensFlare) flare = 1.0f;
  }
  T.set("uSun", sun);
  T.set("uSunTint", skySunAtCamera(f));
  T.set("uRays", rays);
  T.set("uFlare", flare);
}

// ---- quality presets ----------------------------------------------------------------------------------------------------
void applyQualityPreset(RenderSettings& rs, int level) {
  level = std::clamp(level, 0, 3);
  rs.quality = level;
  rs.shadows = true;
  rs.shadowRes = level == 0 ? 1024 : level == 3 ? 4096 : 2048;
  rs.shadowDistance = level == 0 ? 80.0f : level == 1 ? 120.0f : level == 2 ? 150.0f : 250.0f;
  rs.terrainShadowCascades = level == 0 ? 2 : level == 1 ? 3 : 4;
  rs.shadowSoftness = 1.0f;
  rs.bloom = true;
  rs.skyLight = true;
  rs.skyLightRes = level <= 1 ? 64 : level == 2 ? 128 : 256;
  rs.lutAtmosphere = true;   // (cheaper than the analytic model per pixel, and better)
  rs.taa = level >= 1;
  rs.fxaa = level == 0;
  rs.taaSharpness = 0.25f;
  rs.renderScale = level == 0 ? 0.75f : level == 1 ? 0.85f : 1.0f;
  rs.dynamicResolution = false;
  rs.ao = level >= 1;
  rs.aoQuality = level <= 1 ? 0 : level == 2 ? 1 : 2;
  rs.contactShadows = level >= 2;
  rs.sunRays = level >= 1;
  rs.lensFlare = level >= 3;
  rs.gi = level == 0 ? 0 : level == 1 ? 2 : 3;   // (polishB) global illumination: off on Low, Medium, High
  rs.motionBlur = level >= 2;   // (polishB) motion blur and depth of field: off below High
  rs.dof = level >= 2;
  rs.galaxyStars = true;
  rs.nebula = true;
  rs.globes = true;
}

namespace {
const char* kQualityNames[] = {"Low", "Medium", "High", "Ultra"};

// the first run of an install: a few seconds at High, then the preset that fits this GPU (once; not for test runs)
void benchmarkStep() {
  auto& S = LS();
  Engine& en = engine();
  if (S.benchState == 2 || en.server) return;
  if (S.benchState == 0) {
    const char* drv = std::getenv("SDL_VIDEODRIVER");
    if (settings().value("renderQualityBenchmarked", false) || (drv && std::string(drv) == "offscreen") || std::getenv("KOSMOS_HEADLESS")) {   // (platform: Wine's hidden window)
      S.benchState = 2;
      return;
    }
    if (en.frame < 90) return;   // (shaders, terrain and the sky settle first)
    S.benchState = 1;
    S.benchStart = en.frame;
    S.benchFrames = 0;
    S.benchSum = 0;
    return;
  }
  double ms = renderer().stats.gpuMs;
  if (ms > 0) S.benchSum += ms, S.benchFrames++;
  if (S.benchFrames < 120 && en.frame < S.benchStart + 600) return;
  S.benchState = 2;
  ivec2 sz = en.editorView.size.x ? en.editorView.size : ivec2(1920, 1080);
  double avg = S.benchFrames ? S.benchSum / S.benchFrames : 8.0;
  double at1080 = avg * (1920.0 * 1080.0) / std::max(1.0, (double)sz.x * sz.y);   // (fill-bound: by pixels)
  int level = at1080 < 5.0 ? 3 : at1080 < 9.0 ? 2 : at1080 < 15.0 ? 1 : 0;
  applyQualityPreset(en.rs, level);
  settings()["renderQualityBenchmarked"] = true;
  settings()["renderQuality"] = level;
  KLOG("render: GPU benchmark %.2f ms per frame (%.2f ms at 1080p) -> quality %s", avg, at1080, kQualityNames[level]);
}

void refreshLooks() {
  auto& S = LS();
  S.looks.clear();
  for (auto& [id, e] : engine().scene.entities()) {
    if (!e->enabled) continue;
    if (Look* l = e->get<Look>()) {
      LookParams p;
      p.any = true;
      // a Look on a child of a world belongs to that world
      u32 owner = id;
      for (const Entity* a = e.get(); a; a = engine().scene.get(a->parent))
        if (a->get<Terrain>() || a->get<Body>()) {
          owner = a->id;
          break;
        }
      p.entity = owner;
      p.look = *l;
      S.looks.push_back(p);
    }
  }
}

// ---- the Lighting panel ----------------------------------------------------------------------------------------------------
void panelLighting() {
  RenderSettings& rs = engine().rs;
  int q = rs.quality;
  const char* items[] = {"Low", "Medium", "High", "Ultra", "Custom"};
  int sel = q < 0 || q > 3 ? 4 : q;
  if (ImGui::Combo("Quality", &sel, items, 5) && sel < 4) applyQualityPreset(rs, sel);
  bool changed = false;
  if (ImGui::CollapsingHeader("Sky and light", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGui::Checkbox("Sky light (IBL)", &rs.skyLight);
    int r = rs.skyLightRes <= 64 ? 0 : rs.skyLightRes <= 128 ? 1 : 2;
    const char* res[] = {"64", "128", "256"};
    if (ImGui::Combo("Sky capture", &r, res, 3)) rs.skyLightRes = 64 << r, changed = true;
    changed |= ImGui::Checkbox("LUT atmosphere (multiple scattering)", &rs.lutAtmosphere);
    changed |= ImGui::Checkbox("Ambient occlusion (GTAO)", &rs.ao);
    if (rs.ao) {
      changed |= ImGui::SliderFloat("AO radius", &rs.aoRadius, 0.2f, 4.0f, "%.2f m");
      changed |= ImGui::SliderFloat("AO strength", &rs.aoStrength, 0.0f, 2.0f);
      const char* aq[] = {"Low", "Medium", "High"};
      changed |= ImGui::Combo("AO quality", &rs.aoQuality, aq, 3);
    }
    changed |= ImGui::Checkbox("Contact shadows", &rs.contactShadows);
    const char* gq[] = {"Off", "Low", "Medium", "High"};   // (polishB) render_gi.cpp
    changed |= ImGui::Combo("Global illumination", &rs.gi, gq, 4);
    if (rs.gi > 0) {
      changed |= ImGui::SliderFloat("GI strength", &rs.giIntensity, 0.0f, 3.0f);
      changed |= ImGui::SliderFloat("GI bounce", &rs.giBounce, 0.0f, 1.0f);
      const char* gd[] = {"None", "Indirect light alone", "Probes", "Sky share"};
      if (ImGui::Combo("GI debug", &rs.giDebug, gd, 4)) rs.debugView = rs.giDebug == 1 ? 10 : rs.giDebug == 3 ? 11 : 0, changed = true;
    }
  }
  if (ImGui::CollapsingHeader("Anti-aliasing and resolution", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGui::Checkbox("TAA", &rs.taa);
    if (!rs.taa) changed |= ImGui::Checkbox("FXAA", &rs.fxaa);
    changed |= ImGui::SliderFloat("Sharpen (RCAS)", &rs.taaSharpness, 0.0f, 1.0f);
    changed |= ImGui::Checkbox("Dynamic resolution", &rs.dynamicResolution);
    if (rs.dynamicResolution) changed |= ImGui::SliderFloat("GPU budget", &rs.gpuBudgetMs, 4.0f, 33.0f, "%.1f ms");
    else changed |= ImGui::SliderFloat("Render scale", &rs.renderScale, 0.5f, 1.0f, "%.2f");
    ImGui::Text("3D resolution: %.0f %% (FSR1 upscale below 100 %%)", taaRenderScale(engine().editorView) * 100.0f);
  }
  if (ImGui::CollapsingHeader("Look", ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* tms[] = {"ACES", "AgX"};
    changed |= ImGui::Combo("Tonemapper", &rs.tonemapper, tms, 2);
    if (rs.tonemapper == 1) changed |= ImGui::SliderFloat("AgX contrast", &rs.agxContrast, 0.8f, 2.0f);
    changed |= ImGui::Checkbox("Sun rays", &rs.sunRays);
    if (rs.sunRays) changed |= ImGui::SliderFloat("Rays strength", &rs.sunRaysStrength, 0.0f, 1.5f);
    changed |= ImGui::Checkbox("Lens flare", &rs.lensFlare);
    changed |= ImGui::SliderFloat("Vignette", &rs.vignette, 0.0f, 0.6f);
    changed |= ImGui::Checkbox("World colour grade (Look)", &rs.grading);
    changed |= ImGui::Checkbox("Height fog", &rs.heightFog);
  }
  if (ImGui::CollapsingHeader("Space")) {
    changed |= ImGui::Checkbox("Galaxy stars", &rs.galaxyStars);
    changed |= ImGui::Checkbox("Nebula backdrop", &rs.nebula);
    changed |= ImGui::Checkbox("Planet globes (far)", &rs.globes);
  }
  if (changed) rs.quality = -1;
  if (ImGui::CollapsingHeader("GPU time per pass", ImGuiTreeNodeFlags_DefaultOpen)) {
    auto& st = renderer().stats;
    ImGui::Text("view %.2f ms: shadows %.2f, scene %.2f, post %.2f", st.gpuMs, st.shadowMs, st.opaqueMs, st.postMs);
    for (PassTimer* t : passTimers()) ImGui::Text("%-34s %6.3f ms", t->name, t->ms);
  }
}

}  // namespace

void lookInit(Renderer::Impl& I) { (void)I; }
void lookShutdown(Renderer::Impl& I) {
  (void)I;
  auto& S = LS();
  if (S.lut) glDeleteTextures(1, &S.lut);
  S.lut = 0;
  S.tTonemap.destroy();
}

void registerRenderTests();   // render_tests.cpp: terrain.fly and other measurements
void registerLighting() {
  spaceRegister();        // the Rings component (render_space.cpp)
  registerRenderTests();
  ComponentType t{"Look", "Rendering",
                  "How this world looks: colour grade (white balance, contrast, saturation, lift/gamma/gain), exposure, "
                  "tonemapper, height fog and an HDRI sky. Put it on the planet / terrain entity (or anywhere for every world).",
                  {}, [] { return std::make_unique<Look>(); }};
  t.fields = {enumField(KFIELD(Look, tonemapper, FieldType::Enum, 0, 0, "Render settings: whatever the player chose"), {"Render settings", "ACES", "AgX"}),
              KFIELD(Look, exposureEV, FieldType::Float, -4, 4, "stops"),
              inGroup(KFIELD(Look, contrast, FieldType::Float, 0.5f, 2), "Grade"), inGroup(KFIELD(Look, saturation, FieldType::Float, 0, 2), "Grade"),
              inGroup(KFIELD(Look, temperature, FieldType::Float, -1, 1, "cool .. warm"), "Grade"),
              inGroup(KFIELD(Look, tint, FieldType::Float, -1, 1, "green .. magenta"), "Grade"),
              inGroup(KFIELD(Look, lift, FieldType::Color, 0, 0, "added in the shadows"), "Grade"),
              inGroup(KFIELD(Look, gamma, FieldType::Color, 0, 0, "midtones (1 = none)"), "Grade"),
              inGroup(KFIELD(Look, gain, FieldType::Color, 0, 0, "highlights (1 = none)"), "Grade"),
              inGroup(KFIELD(Look, fogDensity, FieldType::Float, 0, 20, "per km where it is thickest (0: none)"), "Height fog"),
              inGroup(KFIELD(Look, fogHeight, FieldType::Float, -500, 5000, "metres: where it is thickest (flat: over the ground's origin; planets: over the sea)"), "Height fog"),
              inGroup(KFIELD(Look, fogFalloff, FieldType::Float, 1, 2000, "metres: thinner by e every this much higher"), "Height fog"),
              KFIELD(Look, vignette, FieldType::Float, -1, 1, "< 0: the render settings'"),
              inGroup(assetField(KFIELD(Look, hdri, FieldType::String, 0, 0, "an equirectangular .hdr .exr .png .jpg, or a cubemap (polishA: a folder of 6 faces, one face of a set, a cross): the sky's light (and background)"), "hdri"), "HDRI sky"),
              inGroup(KFIELD(Look, hdriIntensity, FieldType::Float, 0, 16), "HDRI sky"),
              inGroup(KFIELD(Look, hdriRotation, FieldType::Float, -180, 180, "degrees round up"), "HDRI sky"),
              inGroup(KFIELD(Look, hdriBackground, FieldType::Bool, 0, 0, "shown as the sky (off: it only lights the world)"), "HDRI sky")};
  registerComponentType(t);

  registerCommand("render.passes", "GPU milliseconds of every lighting pass (sky LUTs, sky light, GTAO, TAA, FSR...) and the renderer's stages", [](auto&) {
    json r = json::object();
    for (PassTimer* p : passTimers()) r[p->name] = std::round(p->ms * 1000.0) / 1000.0;
    auto& st = renderer().stats;
    r["(stage) shadows"] = st.shadowMs, r["(stage) scene"] = st.opaqueMs, r["(stage) post"] = st.postMs, r["(view) total"] = st.gpuMs;
    r["(view) render scale"] = taaRenderScale(engine().editorView);
    return r;
  });
  registerCommand("render.quality", "render.quality [0-3|low|medium|high|ultra|bench]: apply a quality preset (bench: measure the GPU again)", [](auto& a) {
    RenderSettings& rs = engine().rs;
    if (a.size() < 2) return json{{"quality", rs.quality}, {"name", rs.quality >= 0 && rs.quality <= 3 ? kQualityNames[rs.quality] : "Custom"}};
    std::string w = a[1];
    if (w == "bench") {
      settings()["renderQualityBenchmarked"] = false;
      LS().benchState = 0;
      os::setEnv("SDL_VIDEODRIVER", nullptr);   // (an explicit request runs even headless) (platform)
      return json("benchmark scheduled");
    }
    int level = -1;
    for (int i = 0; i < 4; i++)
      if (w == kQualityNames[i] || w == std::string(1, (char)std::tolower(kQualityNames[i][0])) + (kQualityNames[i] + 1)) level = i;
    if (level < 0 && !w.empty() && std::isdigit((unsigned char)w[0])) level = std::stoi(w);
    if (level < 0 || level > 3) return fail("render.quality 0-3 | low | medium | high | ultra | bench");
    applyQualityPreset(rs, level);
    return json{{"quality", level}, {"name", kQualityNames[level]}};
  });
  editorAddPanel("Lighting", panelLighting, "Rendering");
  engine().addUpdateHook([](double) {
    refreshLooks();
    benchmarkStep();
  });
}

// every lighting module, in order (Renderer::init / shutdown)
void lightingInit(Renderer::Impl& I) {
  skyInit(I);
  taaInit(I);
  aoInit(I);
  lookInit(I);
  spaceInit(I);
  occlusionInit(I);
  impostorInit(I);
  probesInit(I);
  dofInit(I);
  giInit(I);
  retroInit(I);   // (polishA) render_retro.cpp
}
void lightingShutdown(Renderer::Impl& I) {
  giShutdown(I);
  retroShutdown(I);   // (polishA)
  dofShutdown(I);
  probesShutdown(I);
  impostorShutdown(I);
  occlusionShutdown(I);
  spaceShutdown(I);
  lookShutdown(I);
  aoShutdown(I);
  taaShutdown(I);
  skyShutdown(I);
}

}  // namespace kosmos
