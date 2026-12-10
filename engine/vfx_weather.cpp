// vfx_weather.cpp: weather (see vfx.h). Each frame the Weather components of the world the camera is on are blended
// into the weather felt at the camera (rain, snow, dust, storm; wind with gusts; lightning; surfaces getting wet or
// white over time). Drawing (shaders/vfx_weather.glsl, vfx_surface.glsl):
//   - the roof map: a top-down depth map of terrain, grids, props and models round the camera (96 m, ~19 cm texels),
//     re-drawn as the camera moves; it hides rain under roofs and in caves and tells splashes where the rain lands;
//   - rain streaks / snow flakes / dust in a box round the camera, fixed in the planet's frame, wrapping;
//   - splashes on whatever the rain lands on (roofs, ground, the sea);
//   - wet ground and snow cover where the sky reaches, cloud shadows (one full-screen pass after opaque geometry).
#include "app.h"
#include "assets.h"
#include "vfx_internal.h"

namespace kosmos {

constexpr int OCC_RES = 512;
constexpr double OCC_HALF = 48, OCC_ABOVE = 120, OCC_RANGE = 600;

struct GpuInstance {   // shaders/pbr.glsl Instance (std430)
  mat4 model;
  vec4 tint;
  u32 jointBase, flags, pad0, pad1;
};
static_assert(sizeof(GpuInstance) == 96);

struct WState {
  WeatherState st;
  double flashT = -10, nextFlash = 0;
  Rng rng{77};
  GLuint occTex = 0, occFbo = 0, instBuf = 0;
  size_t instCap = 0;
  bool occValid = false;
  u32 occFrame = 0;
  dvec3 occEye{0}, occRight{1, 0, 0}, occUp{0, 1, 0}, occFwd{0, 0, 1};   // in the frame
  dvec3 occCam{0};
  double occTime = -1;
};
static WState& W() {
  static WState w;
  return w;
}
const WeatherState& weatherState() { return W().st; }

static const Camera& activeCam() {
  Engine& en = engine();
  if ((en.playing() || en.mode == Mode::Game) && !en.players.empty()) return en.players[0].cam;
  return en.editorCam;
}

// east/north at a point of a frame (planet: round its spin axis; flat world: the terrain's x and z)
static void tangentFrame(const Scene& sc, u32 frame, dvec3 p, dvec3& east, dvec3& north, dvec3& up) {
  if (const Entity* fe = sc.get(frame); fe && fe->get<Body>()) {
    WorldXf fx = sc.world(fe);
    up = glm::normalize(p - fx.pos);
    dvec3 axis = fx.rot * dvec3(0, 1, 0);
    dvec3 e = glm::cross(axis, up);
    east = glm::length2(e) > 1e-8 ? glm::normalize(e) : fx.rot * dvec3(1, 0, 0);
    north = glm::cross(up, east);
    return;
  }
  dquat r(1, 0, 0, 0);
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) { r = sc.world(e.get()).rot; break; }
  east = r * dvec3(1, 0, 0);
  north = r * dvec3(0, 0, 1);
  up = r * dvec3(0, 1, 0);
}

struct Zone { const Weather* w; float weight; dvec3 pos; };
static std::vector<Zone> zonesAt(const Scene& sc, u32 frame, dvec3 p) {
  std::vector<Zone> v;
  for (auto& [id, e] : sc.entities()) {
    Weather* w = e->get<Weather>();
    if (!w || !e->enabled || vfxFrameOf(sc, id) != frame) continue;
    WorldXf xf = sc.world(e.get());
    float wt = 1;
    if (w->radius > 0) wt = 1.0f - glm::smoothstep(w->radius, w->radius + std::max(w->falloff, 1.0f), (float)glm::distance(xf.pos, p));
    if (wt > 0) v.push_back({w, wt, xf.pos});
  }
  return v;
}
static double gust(const Weather& w, double t) {
  return 1.0 + w.gustiness * (0.5 * std::sin(t * 0.7) + 0.3 * std::sin(t * 1.9 + 1.3) + 0.2 * std::sin(t * 4.1 + 0.4));
}
static dvec3 windOf(const Scene& sc, u32 frame, dvec3 p, const std::vector<Zone>& zs, double t) {
  dvec3 east, north, up, sum(0);
  double ws = 0;
  tangentFrame(sc, frame, p, east, north, up);
  for (auto& z : zs) {
    dvec3 dir = east * std::cos(z.w->windHeading) + north * std::sin(z.w->windHeading);
    sum += dir * (double)z.w->windSpeed * gust(*z.w, t) * (double)z.weight;
    ws += z.weight;
  }
  return ws > 1 ? sum / ws : sum;
}

dvec3 vfxWindAt(dvec3 p) {
  const Scene& sc = engine().scene;
  u32 frame = sc.planetAt(p);
  return windOf(sc, frame, p, zonesAt(sc, frame, p), engine().time);
}
double vfxLastLightning() { return W().flashT; }

WeatherType vfxWeatherAt(dvec3 p, float* intensity) {
  const Scene& sc = engine().scene;
  WeatherType best = WeatherType::Clear;
  float bi = 0;
  for (auto& z : zonesAt(sc, sc.planetAt(p), p)) {
    float i = z.w->intensity * z.weight;
    if (z.w->type != WeatherType::Clear && i > bi) bi = i, best = z.w->type;
  }
  if (intensity) *intensity = bi;
  return best;
}

std::vector<WeatherZone> weatherZones(u32 frame) {
  const Scene& sc = engine().scene;
  std::vector<WeatherZone> v;
  WorldXf fx = sc.world(frame);
  for (auto& [id, e] : sc.entities()) {
    Weather* w = e->get<Weather>();
    if (!w || !e->enabled || w->type == WeatherType::Clear || vfxFrameOf(sc, id) != frame) continue;
    float wet = w->type == WeatherType::Dust ? 0.0f : w->intensity;
    float storm = w->type == WeatherType::Storm ? w->intensity : w->type == WeatherType::Rain ? w->intensity * 0.35f : 0.0f;
    v.push_back({fx.toLocal(sc.world(e.get()).pos), w->radius, std::max(w->falloff, 1.0f), wet, storm});
  }
  return v;
}
float weatherCoverageBoost(u32 frame, float* storm) {
  float b = 0, s = 0;
  for (auto& z : weatherZones(frame))
    if (z.radius <= 0) b = std::max(b, z.intensity * 0.85f), s = std::max(s, z.storm);
  if (storm) *storm = s;
  return b;
}

void weatherUpdate(double dt) {
  auto& w = W();
  Engine& en = engine();
  const Scene& sc = en.scene;
  const Camera& cam = activeCam();
  WeatherState& st = w.st;
  float wet = st.wetness, cover = st.snowCover;
  st = WeatherState{};
  st.wetness = wet, st.snowCover = cover;
  st.frame = sc.planetAt(cam.pos);
  auto zs = zonesAt(sc, st.frame, cam.pos);
  float lightning = 0;
  for (auto& z : zs) {
    float i = z.w->intensity * z.weight;
    switch (z.w->type) {
      case WeatherType::Rain: st.rain = std::max(st.rain, i); break;
      case WeatherType::Snow: st.snow = std::max(st.snow, i); break;
      case WeatherType::Storm:
        st.rain = std::max(st.rain, i);
        st.storm = std::max(st.storm, i);
        if (z.w->lightning) lightning = std::max(lightning, i);
        break;
      case WeatherType::Dust: st.dust = std::max(st.dust, i); break;
      default: break;
    }
    if (z.w->type != WeatherType::Clear) {
      st.haze = std::max(st.haze, z.w->haze * z.weight);
      st.wetOn = st.wetOn && z.w->wetness;
      st.coverOn = st.coverOn && z.w->snowCover;
    }
  }
  st.intensity = std::max({st.rain, st.snow, st.dust});
  st.type = st.intensity <= 0 ? WeatherType::Clear : st.storm >= st.intensity * 0.99f ? WeatherType::Storm
          : st.rain >= std::max(st.snow, st.dust) ? WeatherType::Rain : st.snow >= st.dust ? WeatherType::Snow : WeatherType::Dust;
  st.wind = windOf(sc, st.frame, cam.pos, zs, en.time);
  // surfaces get wet / white over time and dry / melt slower
  auto ease = [&](float& v, float target, float up, float down) {
    float rate = target > v ? up : down;
    v += (target - v) * std::min(1.0f, (float)dt / rate);
  };
  ease(st.wetness, st.wetOn && st.rain > 0.02f ? std::min(1.0f, 0.35f + st.rain) : 0.0f, 12.0f, 90.0f);
  ease(st.snowCover, st.coverOn && st.snow > 0.02f ? std::min(1.0f, 0.25f + st.snow) : 0.0f, 40.0f, 240.0f);
  // lightning: flashes at random, more in a stronger storm; each a few flickers
  double t = en.time;
  if (lightning > 0.15f) {
    if (w.nextFlash <= 0 || w.nextFlash > t + 60) w.nextFlash = t + w.rng.range(1, 6);
    if (t >= w.nextFlash) {
      w.flashT = t;
      w.nextFlash = t + w.rng.range(3.0, 14.0) / lightning;
    }
  }
  double a = t - w.flashT;
  st.flash = a < 0.06 ? 1.0f : a < 0.12 ? 0.25f : a < 0.2 ? 0.8f : a < 0.5 ? (float)(0.8 * std::exp(-(a - 0.2) * 12)) : 0.0f;
}

// ---- the roof map ---------------------------------------------------------------------------------------------------
static bool occMatrices(const FrameCtx& f, mat4& VP) {
  auto& w = W();
  if (!w.occValid) return false;
  const Scene& sc = engine().scene;
  if (w.occFrame && !sc.get(w.occFrame)) return false;
  WorldXf fx = sc.world(w.occFrame);
  vec3 eye = vec3(fx.toWorld(w.occEye) - f.cam->pos);
  vec3 up = vec3(fx.rot * w.occUp), fwd = vec3(fx.rot * w.occFwd);
  mat4 V = glm::lookAt(eye, eye - up, fwd);
  mat4 P = glm::ortho(-(float)OCC_HALF, (float)OCC_HALF, -(float)OCC_HALF, (float)OCC_HALF, 0.0f, (float)OCC_RANGE);
  VP = P * V;
  return true;
}

void weatherOcclusion(Renderer::Impl& I, FrameCtx& f) {
  auto& w = W();
  const WeatherState& st = w.st;
  bool need = st.rain + st.snow + st.dust > 0.001f || st.wetness > 0.01f || st.snowCover > 0.01f;
  if (!need) {
    w.occValid = false;
    return;
  }
  const Scene& sc = engine().scene;
  WorldXf fx = sc.world(st.frame);
  dvec3 camL = fx.toLocal(f.cam->pos);
  dvec3 upL = glm::inverse(fx.rot) * vfxUpAt(sc, f.cam->pos, st.frame);
  double now = engine().time;
  bool stale = !w.occValid || w.occFrame != st.frame || glm::distance(camL, w.occCam) > 6.0 || now - w.occTime > 0.5 ||
               glm::dot(upL, w.occUp) < 0.9995;
  if (!stale) return;
  if (!w.occTex) {
    glCreateTextures(GL_TEXTURE_2D, 1, &w.occTex);
    glTextureStorage2D(w.occTex, 1, GL_DEPTH_COMPONENT32F, OCC_RES, OCC_RES);
    glTextureParameteri(w.occTex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(w.occTex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(w.occTex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(w.occTex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateFramebuffers(1, &w.occFbo);
    glNamedFramebufferTexture(w.occFbo, GL_DEPTH_ATTACHMENT, w.occTex, 0);
    glNamedFramebufferDrawBuffer(w.occFbo, GL_NONE);
  }
  // a stable basis in the frame, the centre snapped to whole texels (no crawling as the camera moves)
  dvec3 ref = std::abs(upL.x) < 0.9 ? dvec3(1, 0, 0) : dvec3(0, 0, 1);
  dvec3 right = glm::normalize(ref - upL * glm::dot(ref, upL)), fwd = glm::cross(right, upL);
  double tex = OCC_HALF * 2 / OCC_RES * 4;
  double x = glm::dot(camL, right), z = glm::dot(camL, fwd);
  dvec3 centre = camL - right * (x - std::floor(x / tex) * tex) - fwd * (z - std::floor(z / tex) * tex);
  w.occEye = centre + upL * OCC_ABOVE;
  w.occRight = right, w.occUp = upL, w.occFwd = fwd;
  w.occFrame = st.frame;
  w.occCam = camL;
  w.occTime = now;
  w.occValid = true;
  mat4 VP;
  occMatrices(f, VP);
  vec3 eyeW = vec3(fx.toWorld(w.occEye) - f.cam->pos), upW = vec3(fx.rot * upL);
  vec3 rW = vec3(fx.rot * right), fW = vec3(fx.rot * fwd);
  auto keep = [&](vec3 c, float r) {
    vec3 d = c - eyeW;
    float down = -glm::dot(d, upW);
    return std::abs(glm::dot(d, rW)) < OCC_HALF + r && std::abs(glm::dot(d, fW)) < OCC_HALF + r && down > -r && down < OCC_RANGE + r;
  };
  glBindFramebuffer(GL_FRAMEBUFFER, w.occFbo);
  glViewport(0, 0, OCC_RES, OCC_RES);
  float one = 1.0f;
  glClearNamedFramebufferfv(w.occFbo, GL_DEPTH, 0, &one);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LESS);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  RenderStats dummy;
  Shader& V = I.voxelShadow;
  if (V.prog) {
    glUseProgram(V.prog);
    drawTerrainShadows(I, f, VP, dummy, keep);
    worldShadows(I, f, VP, keep);   // trees, rocks, roads (render_world.cpp): rain stays off under them too
    glUseProgram(V.prog);
    V.set("uLightVP", VP);
    glBindVertexArray(I.vao);
    for (auto& md : f.sc->meshes) {
      if (!md.mesh || md.mesh >= I.meshes.size() || !I.meshes[md.mesh].live) continue;
      GpuMesh& g = I.meshes[md.mesh];
      mat4 M = glm::scale(mat4(mat3(glm::mat3_cast(md.rot))), md.scale);
      M[3] = vec4(vec3(md.pos - f.cam->pos), 1.0f);
      float r = glm::length(g.bmax - g.bmin) * 0.5f * std::max({md.scale.x, md.scale.y, md.scale.z});
      if (!keep(vec3(M * vec4((g.bmin + g.bmax) * 0.5f, 1)), r)) continue;
      V.set("uModel", M);
      glVertexArrayVertexBuffer(I.vao, 0, g.vbo, 0, sizeof(VoxelVertex));
      glVertexArrayElementBuffer(I.vao, g.ibo);
      glDrawElements(GL_TRIANGLES, g.solid, GL_UNSIGNED_INT, nullptr);
    }
  }
  // models (roofs, sheds, trees): one instance each, rest pose
  Shader& P = I.pbrShadow;
  if (P.prog) {
    struct Draw { const Model* m; int node; u32 inst; };
    std::vector<GpuInstance> inst;
    std::vector<Draw> draws;
    for (auto& d : f.sc->models) {
      const Model* m = d.model;
      if (!m || !m->ready() || !m->vbo || !d.castShadows) continue;
      mat4 M = glm::scale(mat4(mat3(glm::mat3_cast(d.rot))), d.scale);
      M[3] = vec4(vec3(d.pos - f.cam->pos), 1.0f);
      vec3 c = vec3(M * vec4((m->bmin + m->bmax) * 0.5f, 1));
      float r = glm::length(m->bmax - m->bmin) * 0.5f * std::max({std::abs(d.scale.x), std::abs(d.scale.y), std::abs(d.scale.z)});
      if (!keep(c, r)) continue;
      for (int ni : m->drawNodes) {
        const ModelNode& n = m->nodes[ni];
        bool skinned = n.skin >= 0;
        GpuInstance gi{skinned ? M : M * (d.nodes ? d.nodes[ni] : n.global), vec4(1), 0xffffffffu, 0, 0, 0};
        draws.push_back({m, ni, (u32)inst.size()});
        inst.push_back(gi);
      }
    }
    if (!inst.empty()) {
      size_t bytes = inst.size() * sizeof(GpuInstance);
      if (bytes > w.instCap) {
        if (w.instBuf) glDeleteBuffers(1, &w.instBuf);
        w.instCap = std::max<size_t>(bytes * 2, 16384);
        glCreateBuffers(1, &w.instBuf);
        glNamedBufferStorage(w.instBuf, w.instCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
      }
      glNamedBufferSubData(w.instBuf, 0, bytes, inst.data());
      glUseProgram(P.prog);
      P.set("uViewProj", VP);
      P.set("uAlphaMode", 0);
      glBindVertexArray(I.modelVao);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, w.instBuf);
      for (auto& dr : draws) {
        const Model& m = *dr.m;
        glVertexArrayVertexBuffer(I.modelVao, 0, m.vbo, 0, sizeof(ModelVertex));
        glVertexArrayElementBuffer(I.modelVao, m.ibo);
        P.set("uInstanceBase", (int)dr.inst);
        for (auto& pr : m.meshes[m.nodes[dr.node].mesh].prims) {
          const PbrMaterial* mat = pr.material >= 0 && pr.material < (int)m.materials.size() ? &m.materials[pr.material] : nullptr;
          if (mat && mat->alpha == AlphaMode::Blend) continue;
          glDrawElementsInstancedBaseVertex(GL_TRIANGLES, pr.indexCount, GL_UNSIGNED_INT, (void*)(uintptr_t)(pr.firstIndex * 4), 1, pr.baseVertex);
        }
      }
    }
  }
}

bool weatherSurfacesAny() {
  const WeatherState& st = W().st;
  return (st.wetOn && st.wetness > 0.01f) || (st.coverOn && st.snowCover > 0.01f);
}

// ---- surfaces: wet, snow-covered, under cloud shadows ------------------------------------------------------------------
void weatherSurface(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  auto& w = W();
  const WeatherState& st = w.st;
  Shader* S = vfxShader("vfx_surface");
  if (!S->prog) return;
  bool clouds = cloudsSetShadowUniforms(*S, f);
  float wet = st.wetOn ? st.wetness : 0, cover = st.coverOn ? st.snowCover : 0;
  if (!clouds && wet < 0.01f && cover < 0.01f) return;
  mat4 occ(1);
  bool occOn = occMatrices(f, occ);
  const Scene& sc = engine().scene;
  WorldXf fx = sc.world(st.frame);
  dvec3 camL = fx.toLocal(f.cam->pos);
  camL -= glm::floor(camL / 1000.0) * 1000.0;
  glUseProgram(S->prog);
  S->set("uCamRot", mat3(glm::mat3_cast(f.cam->rot)));
  float th = std::tan(f.cam->fovY * 0.5f);
  S->set("uTan", vec2(th * f.aspect, th));
  S->set("uNear", f.cam->nearZ);
  S->set("uOccVP", occ);
  S->set("uOccOn", occOn ? 1 : 0);
  S->set("uWet", wet);
  S->set("uSnow", cover);
  S->set("uCloudShadow", clouds ? 1 : 0);
  S->set("uLocalRot", mat3(glm::mat3_cast(glm::inverse(fx.rot))));
  S->set("uLocalOrigin", vec3(camL));
  vfxSetLightUniforms(*S, f);
  glBindTextureUnit(1, v.depthCopy);
  glBindTextureUnit(3, w.occTex ? w.occTex : v.depthCopy);
  glBindVertexArray(I.emptyVao);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_FALSE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_SRC_ALPHA);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
}

// ---- rain, snow, dust, splashes -------------------------------------------------------------------------------------
void weatherDraw(Renderer::Impl& I, FrameCtx& f, VfxView& v) {
  auto& w = W();
  const WeatherState& st = w.st;
  if (st.rain + st.snow + st.dust <= 0.001f) return;
  Shader* S = vfxShader("vfx_weather");
  if (!S->prog) return;
  const Scene& sc = engine().scene;
  const Camera& cam = *f.cam;
  WorldXf fx = sc.world(st.frame);
  dvec3 camL = fx.toLocal(cam.pos);
  dvec3 upL = glm::inverse(fx.rot) * vfxUpAt(sc, cam.pos, st.frame);
  vec3 windL = vec3(glm::inverse(fx.rot) * st.wind);
  mat4 occ(1), occInv(1);
  bool occOn = occMatrices(f, occ);
  if (occOn) occInv = glm::inverse(occ);
  // light on a drop: the sky, some sun, lightning
  vec3 up = glm::normalize(-f.planetCenter);
  float sunUp = glm::dot(up, f.sunDir);
  float day = glm::smoothstep(-0.12f, 0.1f, sunUp);
  vec3 light = f.skyColor * f.rs->ambient * 6.0f * (0.08f + 0.92f * glm::smoothstep(-0.25f, 0.2f, sunUp)) + f.sunRadiance * 0.3f * day +
               vec3(st.flash * 1.5f);
  // the sea under the camera (splashes land on it)
  vec2 sea(0);
  if (const PlanetDraw* pd = f.near; pd && pd->ocean) {
    if (pd->flat) sea = vec2((float)(pd->seaRadius - glm::dot(cam.pos - pd->terrainPos, pd->terrainRot * dvec3(0, 1, 0))), 1);
    else sea = vec2((float)(pd->seaRadius - glm::distance(cam.pos, pd->center)), 1);
  }
  float th = std::tan(cam.fovY * 0.5f);
  glBindFramebuffer(GL_FRAMEBUFFER, v.particleFbo);
  glViewport(0, 0, f.vt->size.x, f.vt->size.y);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_FALSE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(S->prog);
  S->set("uViewProj", f.VP);
  S->set("uFrameRot", mat3(glm::mat3_cast(fx.rot)));
  S->set("uDown", vec3(-upL));
  S->set("uWind", windL);
  S->set("uTime", (float)std::fmod(engine().time, 600.0));
  S->set("uPixel", 2.0f * th / std::max(f.vt->size.y, 1));
  S->set("uOccVP", occ);
  S->set("uOccInv", occInv);
  S->set("uOccOn", occOn ? 1 : 0);
  S->set("uSea", sea);
  glBindTextureUnit(0, vfxG().texArray);
  glBindTextureUnit(3, w.occTex ? w.occTex : v.depthCopy);
  glBindVertexArray(I.emptyVao);
  auto pass = [&](int mode, float box, float speed, float size, float alpha, vec3 col, int count, const char* tex) {
    if (count <= 0) return;
    dvec3 wrap = camL - glm::floor(camL / (double)box) * (double)box;
    S->set("uMode", mode);
    S->set("uBox", box);
    S->set("uCamWrap", vec3(wrap));
    S->set("uSpeed", speed);
    S->set("uSize", size);
    S->set("uAlpha", alpha);
    S->set("uLight", col);
    S->set("uLayer", (float)std::max(0, vfxTextureLayer(tex)));
    S->set("uSplashR", 16.0f);
    glDrawArrays(GL_TRIANGLES, 0, count * 6);
  };
  float rain = st.rain;
  pass(0, 32, 9.0f, 0.0035f, 0.5f, light * 0.9f, (int)(80000 * std::pow(rain, 0.8f)), "soft");
  if (occOn) pass(3, 32, 0, 0.07f, 0.55f, light * 1.1f, (int)(2500 * rain), "splash");
  pass(1, 24, 1.1f, 0.022f, 1.0f, light * 1.3f, (int)(50000 * std::pow(st.snow, 0.8f)), "snow");
  pass(2, 40, 0.25f, 0.06f, 0.22f, light * vec3(0.9f, 0.66f, 0.4f), (int)(30000 * st.dust), "soft");
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
}

void weatherShutdown() {
  auto& w = W();
  if (!engine().server) {
    if (w.occTex) glDeleteTextures(1, &w.occTex);
    if (w.occFbo) glDeleteFramebuffers(1, &w.occFbo);
    if (w.instBuf) glDeleteBuffers(1, &w.instBuf);
  }
  w = WState{};
}

void weatherRegister() {
  ComponentType t{"Weather", "Effects",
                  "Rain, snow, storm or dust round the camera on the world this entity is on (radius 0: all of it; else a zone "
                  "that fades out over 'falloff'). Its wind moves particles. Storms flash and thicken the Clouds.",
                  {}, [] { return std::make_unique<Weather>(); }};
  t.fields = {enumField(KFIELD(Weather, type, FieldType::Enum), {"Clear", "Rain", "Snow", "Storm", "Dust"}),
              KFIELD(Weather, intensity, FieldType::Float, 0, 1),
              KFIELD(Weather, windSpeed, FieldType::Float, 0, 40, "m/s"),
              KFIELD(Weather, windHeading, FieldType::Angle, 0, 360, "0 = east (+x), 90 = north (+z of the local frame)"),
              KFIELD(Weather, gustiness, FieldType::Float, 0, 1),
              KFIELD(Weather, radius, FieldType::Float, 0, 20000, "0 = the whole world; else a zone round this entity (m)"),
              KFIELD(Weather, falloff, FieldType::Float, 1, 5000, "metres to fade out past the radius"),
              KFIELD(Weather, wetness, FieldType::Bool, 0, 0, "rain darkens and shines the ground"),
              KFIELD(Weather, snowCover, FieldType::Bool, 0, 0, "snow whitens surfaces open to the sky"),
              KFIELD(Weather, haze, FieldType::Float, 0, 4, "fog in heavy weather"),
              KFIELD(Weather, lightning, FieldType::Bool, 0, 0, "storms flash")};
  registerComponentType(t);
}

}  // namespace kosmos
