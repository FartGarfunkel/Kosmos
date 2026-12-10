// vfx_clouds.cpp: volumetric clouds (see vfx.h), ported from DokuQuest's VolumetricClouds (the owner's
// clouds_volume.cpp / clouds_vol.glsl / clouds_comp.glsl). Per view, after post.glsl:
//   1. clouds_march.glsl  raymarch at half (or quarter) size into cloudRaw (+ distances), jittered every frame
//   2. clouds_resolve.glsl  temporal accumulation with the last frame (reprojected in the planet's frame)
//   3. clouds_comp.glsl   over hdrTex at full size, hidden by nearer surfaces; the weather's haze in the same pass
// The cloud layer belongs to the nearest entity with a Clouds component: a round planet (shell round its Body) or a
// flat world (a layer on the flat sky's virtual Earth-sized planet). Weather zones thicken and darken it.
#include "app.h"
#include "env_internal.h"
#include "render_lighting.h"
#include "vfx_internal.h"

namespace kosmos {

constexpr double FLAT_R = 6360000.0;   // post.glsl: the flat sky's virtual planet

struct CState {
  GLuint shape = 0, detail = 0;
  bool noiseReady = false;
  double gpuMs = 0;
};
static CState& C() {
  static CState c;
  return c;
}

void Clouds::onAdd(Scene& sc) {
  if (!entity) return;
  // on a round planet: size the layer for it (planets here are a few km across, their air a few hundred metres)
  for (Entity* e = entity; e; e = sc.get(e->parent)) {
    Body* b = e->get<Body>();
    if (!b) continue;
    Atmosphere* a = e->get<Atmosphere>();
    double H = a ? a->height : b->radius * 0.18;
    altitude = (float)(H * 0.3);
    thickness = (float)(H * 0.28);
    scale = (float)(b->radius * 0.3);
    windSpeed = 3;
    return;
  }
}

static bool ensureNoise() {
  auto& c = C();
  if (c.noiseReady) return true;
  Shader* sh = vfxShader("clouds_noise", "SHAPE");
  Shader* de = vfxShader("clouds_noise", "DETAIL");
  if (!sh->prog || !de->prog) return false;
  auto make = [](GLuint& t, int n) {
    glCreateTextures(GL_TEXTURE_3D, 1, &t);
    int levels = (int)std::log2((float)n) + 1;
    glTextureStorage3D(t, levels, GL_RGBA8, n, n, n);
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    for (GLenum w : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTextureParameteri(t, w, GL_REPEAT);
  };
  make(c.shape, 128);
  make(c.detail, 32);
  glUseProgram(sh->prog);
  sh->set("uSize", 128);
  glBindImageTexture(0, c.shape, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
  glDispatchCompute(32, 32, 32);
  glUseProgram(de->prog);
  de->set("uSize", 32);
  glBindImageTexture(0, c.detail, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
  glDispatchCompute(8, 8, 8);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glGenerateTextureMipmap(c.shape);
  glGenerateTextureMipmap(c.detail);
  c.noiseReady = true;
  KLOG("vfx: cloud noise built (128^3 + 32^3)");
  return true;
}

// the cloud layer seen from this view
struct CloudSetup {
  const Clouds* c = nullptr;
  u32 entity = 0, frame = 0;   // frame: the planet (Body) whose weather zones apply; 0 on a flat world
  bool flat = false;
  const PlanetDraw* pd = nullptr;
  dvec3 up{0, 1, 0};
  double R = 0, h0 = 0;
  dvec3 centerRel{0};          // the sphere's centre (camera-relative)
  dvec3 framePos{0};
  dquat frameRot{1, 0, 0, 0};
  mat3 noiseRot{1};
  vec3 noiseOrigin{0};
  float ground = 0, limit = 1e5f;
};

static bool setupClouds(const FrameCtx& f, CloudSetup& cs) {
  Scene& sc = engine().scene;
  const Camera& cam = *f.cam;
  double best = 1e300;
  for (auto& [id, e] : sc.entities()) {
    Clouds* c = e->get<Clouds>();
    if (!c || !e->enabled || c->coverage <= 0.001f || c->density <= 0) continue;
    // the world it covers: the entity's planet, or a flat terrain (itself or an ancestor)
    const Entity* owner = nullptr;
    bool flat = false;
    for (const Entity* a = e.get(); a; a = sc.get(a->parent)) {
      if (a->get<Body>()) { owner = a; break; }
      if (Terrain* t = a->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) { owner = a; flat = true; break; }
    }
    if (!owner) continue;
    WorldXf ox = sc.world(owner);
    double d = flat ? 0.0 : glm::distance(ox.pos, cam.pos) - owner->get<Body>()->radius;
    if (d >= best) continue;
    best = d;
    cs = CloudSetup{};
    cs.c = c;
    cs.entity = owner->id;
    cs.flat = flat;
    cs.framePos = ox.pos;
    cs.frameRot = ox.rot;
    cs.frame = flat ? 0 : owner->id;
  }
  if (!cs.c) return false;
  for (auto& p : f.sc->planets)
    if (p.entity == cs.entity) cs.pd = &p;
  const Clouds& c = *cs.c;
  double t = sc.time;
  double tile = std::max(c.scale, 10.0f) * 8.0;
  // where the world simulates weather the clouds drift with its wind aloft, like the weather systems they mark
  // (environment.h); else with the component's own wind
  double et = 0, omega = 0;
  vec2 steer(0);
  bool envMove = envi::cloudMotion(cs.entity, et, steer, omega);
  if (cs.flat) {
    cs.up = cs.frameRot * dvec3(0, 1, 0);
    cs.R = FLAT_R;
    cs.h0 = glm::dot(cam.pos - cs.framePos, cs.up);
    cs.centerRel = cs.framePos - cs.up * FLAT_R - cam.pos;
    dvec3 local = glm::inverse(cs.frameRot) * (cam.pos - cs.framePos);
    dvec3 wind = envMove ? dvec3(steer.x, 0, steer.y) * et : dvec3(std::cos(c.windHeading), 0, std::sin(c.windHeading)) * (double)c.windSpeed * t;
    dvec3 o = local - wind;
    o.x -= std::floor(o.x / tile) * tile;
    o.z -= std::floor(o.z / tile) * tile;
    cs.noiseRot = mat3(glm::mat3_cast(glm::inverse(cs.frameRot)));
    cs.noiseOrigin = vec3(o);
    Terrain* tr = sc.get(cs.entity)->get<Terrain>();
    cs.ground = tr && tr->p.ocean ? tr->p.seaLevel : -100.0f;
    cs.limit = 80000;
  } else {
    Body* b = sc.get(cs.entity)->get<Body>();
    cs.R = b->radius;
    dvec3 rel = cam.pos - cs.framePos;
    double dist = glm::length(rel);
    cs.up = dist > 1e-6 ? rel / dist : dvec3(0, 1, 0);
    cs.h0 = dist - cs.R;
    cs.centerRel = cs.framePos - cam.pos;
    // the clouds circle the planet: a turn about an axis tilted by the wind's heading
    dvec3 axis = envMove ? dvec3(0, 1, 0) : glm::normalize(dvec3(0, std::cos(c.windHeading), std::sin(c.windHeading)));
    double ang = envMove ? omega * et : c.windSpeed / (cs.R + c.altitude + c.thickness * 0.5) * t;
    dquat wr = glm::angleAxis(-std::fmod(ang, TAU), axis);
    dquat toNoise = wr * glm::inverse(cs.frameRot);
    cs.noiseRot = mat3(glm::mat3_cast(toNoise));
    cs.noiseOrigin = vec3(toNoise * rel);
    Terrain* tr = sc.get(cs.entity)->get<Terrain>();
    cs.ground = tr && tr->p.ocean ? tr->p.seaLevel : -60.0f;
    cs.limit = (float)(4 * (cs.R + c.altitude + c.thickness));
  }
  return true;
}

static void setCommonUniforms(Shader& s, const CloudSetup& cs, const FrameCtx& f) {
  const Clouds& c = *cs.c;
  float storm = 0;
  float boost = weatherCoverageBoost(cs.frame, &storm);
  s.set("uCUp", vec3(cs.up));
  s.set("uCR", (float)cs.R);
  s.set("uCH0", (float)cs.h0);
  float thick = std::max(c.thickness, 1.0f);
  s.set("uCLayer", vec4(c.altitude, c.altitude + thick, 1.0f / thick, std::clamp(c.coverage, 0.0f, 1.0f)));
  s.set("uCShape", vec4(c.density, c.detail, 1.0f / std::max(c.scale, 10.0f), cs.flat ? 1.f : 0.f));
  s.set("uCRot", cs.noiseRot);
  s.set("uCOrigin", cs.noiseOrigin);
  s.set("uCStorm", vec4(storm, boost, weatherState().flash, cs.limit));
  // local weather zones on this world (authored, then the simulated systems nearest the camera; negative boosts clear)
  vec4 za[8] = {}, zb[8] = {};
  int n = 0;
  Scene& sc = engine().scene;
  WorldXf fx = sc.world(cs.frame);
  for (auto& z : weatherZones(cs.frame)) {
    if (z.radius <= 0 || n >= 8) continue;
    za[n] = vec4(vec3(fx.toWorld(z.center) - f.cam->pos), z.radius);
    zb[n] = vec4(z.falloff, z.intensity * 0.85f, z.storm, 0);
    n++;
  }
  s.set("uCZones", n);
  glProgramUniform4fv(s.prog, s.loc("uCZone"), 8, &za[0].x);
  glProgramUniform4fv(s.prog, s.loc("uCZoneB"), 8, &zb[0].x);
  glBindTextureUnit(5, C().shape);
  glBindTextureUnit(6, C().detail);
}

bool cloudsActive(const FrameCtx& f) {
  CloudSetup cs;
  return setupClouds(f, cs);
}

bool cloudsSetShadowUniforms(Shader& s, const FrameCtx& f) {
  CloudSetup cs;
  if (!C().noiseReady || !setupClouds(f, cs) || !cs.c->shadows) return false;
  setCommonUniforms(s, cs, f);
  return true;
}

static void makeTargets(VfxView& v, ivec2 s) {
  GLuint t[] = {v.cloudRaw, v.cloudRawD, v.cloudHist[0], v.cloudHist[1], v.cloudHistD[0], v.cloudHistD[1]};
  glDeleteTextures(6, t);
  auto tex = [&](GLuint& id, GLenum fmt) {
    glCreateTextures(GL_TEXTURE_2D, 1, &id);
    glTextureStorage2D(id, 1, fmt, s.x, s.y);
    glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(id, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  };
  tex(v.cloudRaw, GL_RGBA16F);
  tex(v.cloudRawD, GL_RG32F);
  for (int i = 0; i < 2; i++) {
    tex(v.cloudHist[i], GL_RGBA16F);
    tex(v.cloudHistD[i], GL_RG32F);
  }
  v.cloudSize = s;
  v.histValid = false;
}

// the haze of the weather felt at the camera (rain, snow, dust): colour lit like the sky, density per metre
static vec4 weatherHaze(const FrameCtx& f) {
  const WeatherState& w = weatherState();
  float dens = w.haze * (w.rain * 0.0008f + w.storm * 0.0008f + w.snow * 0.0016f + w.dust * 0.004f);
  if (dens <= 1e-6f) return vec4(0);
  vec3 up = glm::normalize(-f.planetCenter);
  float sunUp = glm::dot(up, f.sunDir);
  float day = glm::smoothstep(-0.12f, 0.1f, sunUp);
  vec3 light = f.skyColor * f.rs->ambient * 6.0f * (0.08f + 0.92f * glm::smoothstep(-0.25f, 0.2f, sunUp)) + f.sunRadiance * 0.12f * day;
  float tot = w.rain + w.storm + w.snow + w.dust + 1e-4f;
  vec3 tint = (vec3(0.72f, 0.76f, 0.82f) * (w.rain + w.storm) + vec3(0.92f, 0.94f, 0.97f) * w.snow + vec3(1.0f, 0.68f, 0.36f) * w.dust) / tot;
  tint *= 1.0f - 0.45f * w.storm;   // storms are dark
  return vec4(light * tint * (1.0f + w.flash * 3.0f), dens);
}

void cloudsRender(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  CloudSetup cs;
  bool clouds = setupClouds(f, cs) && ensureNoise();
  vec4 hz = weatherHaze(f);
  if (!clouds && hz.w <= 0) {
    v.histValid = false;
    return;
  }
  const Camera& cam = *f.cam;
  float th = std::tan(cam.fovY * 0.5f);
  vec2 tanv(th * f.aspect, th);
  mat3 camRot = mat3(glm::mat3_cast(cam.rot));
  if (clouds) {
    const Clouds& c = *cs.c;
    int div = c.quality == CloudQuality::Low ? 4 : 2;
    float steps = c.quality == CloudQuality::Low ? 40.f : c.quality == CloudQuality::Medium ? 64.f : 110.f;
    ivec2 sz = glm::max(ivec2(1), (f.vt->size + div - 1) / div);
    if (sz != v.cloudSize || !v.cloudRaw) makeTargets(v, sz);
    Shader* M = vfxShader("clouds_march");
    Shader* R = vfxShader("clouds_resolve");
    if (!M->prog || !R->prog) clouds = false;
    else {
      // 1. march
      glUseProgram(M->prog);
      setCommonUniforms(*M, cs, f);
      glProgramUniform2i(M->prog, M->loc("uSize"), sz.x, sz.y);
      glProgramUniform2i(M->prog, M->loc("uFull"), f.vt->size.x, f.vt->size.y);
      M->set("uDiv", div);
      M->set("uCamRot", camRot);
      M->set("uTan", tanv);
      M->set("uNear", cam.nearZ);
      M->set("uFrame", (int)v.frameIndex);
      M->set("uSteps", steps);
      M->set("uGround", cs.ground);
      M->set("uSunDir", f.sunDir);
      M->set("uSunRad", f.hasSun ? f.sunRadiance : vec3(0));
      M->set("uSunColor", f.hasSun ? f.sunStar.color * f.sunStar.intensity : vec3(0));
      vec3 sky = cs.pd && cs.pd->atmosphere ? cs.pd->rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f);
      M->set("uAmb", sky * (f.hasSun ? f.sunStar.intensity * 0.05f : 0.0f) * f.rs->ambient * 6.0f);
      M->set("uTint", c.tint);
      skySetEffectUniforms(*M, f);   // the LUT atmosphere's haze + sunlight when it is active (render_sky.cpp)
      bool atmo = cs.pd && cs.pd->atmosphere && f.rs->atmosphere;
      M->set("uAtmoOn", atmo ? 1 : 0);
      if (atmo) {
        const PlanetDraw& p = *cs.pd;
        if (p.flat) {   // the sky's virtual planet, anchored near the camera like post.glsl's (exact far from the origin)
          M->set("uAtmoC", vec3(flatAnchor(p, cam.pos) - cs.up * FLAT_R - cam.pos));
          M->set("uAtmoR", vec3((float)FLAT_R, (float)(FLAT_R + p.atmoRadius), p.atmoDensity));
        } else {
          M->set("uAtmoC", vec3(p.center - cam.pos));
          M->set("uAtmoR", vec3((float)p.radius, (float)p.atmoRadius, p.atmoDensity));
        }
        M->set("uRayleigh", vec4(p.rayleigh, p.mie));
      }
      glBindTextureUnit(2, f.vt->depth);
      glBindImageTexture(0, v.cloudRaw, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
      glBindImageTexture(1, v.cloudRawD, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
      glDispatchCompute((sz.x + 7) / 8, (sz.y + 7) / 8, 1);
      glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
      // 2. temporal: reproject through the planet's frame (it turns and orbits under the camera)
      bool valid = v.histValid && v.prevCloudEntity == cs.entity;
      dmat3 Rn = glm::mat3_cast(cs.frameRot), Rp = glm::mat3_cast(v.prevFrameRot);
      dmat3 A = Rp * glm::transpose(Rn);
      dvec3 tr = A * (cam.pos - cs.framePos) + v.prevFramePos - v.prevCam;
      mat4 Am = mat4(mat3(A));
      Am[3] = vec4(vec3(tr), 1);
      double moved = glm::length(tr);
      glUseProgram(R->prog);
      glProgramUniform2i(R->prog, R->loc("uSize"), sz.x, sz.y);
      R->set("uCamRot", camRot);
      R->set("uTan", tanv);
      R->set("uReproj", v.prevVP * Am);
      R->set("uValid", valid ? 1 : 0);
      R->set("uBlend", moved > 200.0 ? 0.5f : 0.12f);
      int w = v.hist ^ 1;
      glBindTextureUnit(0, v.cloudRaw);
      glBindTextureUnit(1, v.cloudRawD);
      glBindTextureUnit(2, v.cloudHist[v.hist]);
      glBindTextureUnit(3, v.cloudHistD[v.hist]);
      glBindImageTexture(0, v.cloudHist[w], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
      glBindImageTexture(1, v.cloudHistD[w], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
      glDispatchCompute((sz.x + 7) / 8, (sz.y + 7) / 8, 1);
      glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
      v.hist = w;
      v.histValid = true;
      v.prevVP = f.P * f.V;
      v.prevCam = cam.pos;
      v.prevFramePos = cs.framePos;
      v.prevFrameRot = cs.frameRot;
      v.prevCloudEntity = cs.entity;
    }
  } else v.histValid = false;
  // 3. over the picture (+ haze)
  Shader* K = vfxShader("clouds_comp");
  if (!K->prog) return;
  glBindFramebuffer(GL_FRAMEBUFFER, f.vt->hdrFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_SRC_ALPHA);
  glUseProgram(K->prog);
  K->set("uClouds", clouds ? 1 : 0);
  K->set("uTan", tanv);
  K->set("uNear", cam.nearZ);
  K->set("uHaze", hz);
  K->set("uHazeSky", 1100.0f);   // the sky counts as this far: heavy weather greys it, the clouds still show
  if (clouds) {
    glBindTextureUnit(0, v.cloudHist[v.hist]);
    glBindTextureUnit(1, v.cloudHistD[v.hist]);
  }
  glBindTextureUnit(2, f.vt->depth);
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND);
}

double cloudsGpuMs() { return vfxG().tClouds.ms; }
vec4 cloudsHaze(const FrameCtx& f) { return weatherHaze(f); }   // (polish B: particles take the same haze, vfx_particles.cpp)

void cloudsShutdown() {
  auto& c = C();
  if (c.noiseReady && !engine().server) {
    GLuint t[] = {c.shape, c.detail};
    glDeleteTextures(2, t);
  }
  c = CState{};
}

void cloudsRegister() {
  ComponentType t{"Clouds", "Effects",
                  "Volumetric clouds over the planet (a shell) or flat world (a layer) this entity belongs to. Put it on the planet / "
                  "terrain entity. Weather zones thicken and darken them.",
                  {}, [] { return std::make_unique<Clouds>(); }};
  t.fields = {KFIELD(Clouds, coverage, FieldType::Float, 0, 1, "0 clear .. 1 overcast"),
              KFIELD(Clouds, density, FieldType::Float, 0, 3),
              KFIELD(Clouds, altitude, FieldType::Float, 0, 20000, "cloud base above the surface (m)"),
              KFIELD(Clouds, thickness, FieldType::Float, 1, 10000, "metres"),
              KFIELD(Clouds, scale, FieldType::Float, 10, 50000, "size of the cloud pattern (m)"),
              KFIELD(Clouds, detail, FieldType::Float, 0, 1, "wispy edges"),
              KFIELD(Clouds, windSpeed, FieldType::Float, 0, 60, "m/s"),
              KFIELD(Clouds, windHeading, FieldType::Angle, 0, 360),
              KFIELD(Clouds, tint, FieldType::Color),
              KFIELD(Clouds, shadows, FieldType::Bool, 0, 0, "shade the ground"),
              enumField(KFIELD(Clouds, quality, FieldType::Enum), {"Low", "Medium", "High"})};
  registerComponentType(t);
}

}  // namespace kosmos
