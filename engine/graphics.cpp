// graphics.cpp: MeshRenderer / Light / Animator, their console commands and the "Rendering" editor panel.
// See graphics.h.
#include "graphics.h"
#include "materials.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "app.h"
#include "video.h"   // (polishA)
#include "render_retro.h"   // (polishA)
#include "character.h"   // (polishA)

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

void MeshRenderer::resolve() {
  if (model.empty()) ref.reset();
  else if (!ref || ref->path != model) ref = assets().model(model);
}

// ---- animation ------------------------------------------------------------------------------------------------------
void Animator::update(Scene&, double dt) {
  MeshRenderer* mr = entity ? entity->get<MeshRenderer>() : nullptr;
  if (mr && (!mr->ref || mr->ref->path != mr->model)) mr->resolve();
  const Model* m = mr && mr->ref && mr->ref->ready() ? mr->ref.get() : nullptr;
  if (!m || m->nodes.empty()) {
    valid = false;
    return;
  }
  if (!graph.empty()) return;   // a graph animator: evaluated once per frame by the animation system (anim_graph.cpp)
  if (m != model || m->version != modelVersion) {   // new model, or the file was reloaded: start clean
    model = m;
    modelVersion = m->version;
    cur = m->clipIndex(clip);
    curName = clip;
    prev = -1;
    time = 0;
    fade = 1;
  }
  if (clip != curName) {   // the clip was changed (inspector, API, game code): cross-fade into it
    curName = clip;
    int next = m->clipIndex(clip);
    if (next != cur) {
      prev = cur;
      prevTime = time;
      cur = next;
      time = 0;
      fade = crossfade > 0 && prev >= 0 ? 0.0f : 1.0f;
    }
  }
  auto wrap = [&](int ci, float& t) {
    float dur = m->clips[ci].duration;
    if (dur <= 0) return 0.0f;
    if (loop) {
      t = std::fmod(t, dur);
      if (t < 0) t += dur;
      return t;
    }
    return std::clamp(t, 0.0f, dur);
  };
  if (playing) {
    float d = (float)dt * speed;
    time += d;
    prevTime += d;
    fade = crossfade > 0 ? fade + (float)dt / crossfade : 1.0f;
  }
  restPose(*m, pose);
  if (cur >= 0) sampleClip(m->clips[cur], wrap(cur, time), pose);
  if (prev >= 0 && fade < 1) {
    restPose(*m, blend);
    sampleClip(m->clips[prev], wrap(prev, prevTime), blend);
    float w = fade * fade * (3 - 2 * fade);
    blendPose(blend, pose, w);
    std::swap(pose, blend);
  } else prev = -1;
  poseMatrices(*m, pose, nodes, joints);
  valid = true;
}

// ---- frame ----------------------------------------------------------------------------------------------------------
static std::vector<std::function<void(const Scene&, FrameScene&)>>& frameModelFns() {
  static std::vector<std::function<void(const Scene&, FrameScene&)>> v;
  return v;
}
// ---- blend shapes (polishA) -----------------------------------------------------------------------------------------------
void BlendShapes::update(Scene&, double) {
  MeshRenderer* mr = entity ? entity->get<MeshRenderer>() : nullptr;
  const Model* m = mr && mr->ref && mr->ref->ready() ? mr->ref.get() : nullptr;
  std::string n;
  if (m)
    for (int i = 0; i < m->morphCount; i++) n += (i ? ", " : "") + std::to_string(i) + " " + m->morphNames[i];
  if (m && n != names) names = n;
}
void blendShapeWeights(const Entity& e, const Model& m, std::vector<float>& out) {
  out.clear();
  if (m.morphCount <= 0) return;
  out = m.morphDefault;
  if (Animator* an = e.get<Animator>(); an && an->valid && an->model == &m && an->pose.w.size() == (size_t)m.morphCount) out = an->pose.w;
  if (BlendShapes* b = e.get<BlendShapes>()) {
    for (int i = 0; i < m.morphCount && i < 16; i++) out[i] = b->replace ? b->w[i] : out[i] + b->w[i];
    std::string word;   // "name=value" words
    for (char c : b->set + " ") {
      if (c != ' ' && c != ',' && c != ';') {
        word += c;
        continue;
      }
      size_t eq = word.find('=');
      if (eq != std::string::npos)
        if (int i = m.morphIndex(word.substr(0, eq)); i >= 0) out[i] = (float)std::atof(word.c_str() + eq + 1);
      word.clear();
    }
  }
  bool any = false;
  for (float& x : out) x = std::clamp(x, -1.0f, 2.0f), any |= std::abs(x) > 1e-5f;
  if (!any) out.clear();
}

void graphicsBuildFrame(const Scene& sc, FrameScene& fs) {
  fs.models.clear();
  fs.lights.clear();
  fs.morphWeights.clear();
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    MeshRenderer* mr = e->get<MeshRenderer>();
    Light* l = e->get<Light>();
    if (!mr && !l) continue;
    WorldXf xf = sc.world(e.get());
    if (mr) {
      if (!mr->ref || mr->ref->path != mr->model) mr->resolve();
      if (mr->ref) {
        ModelDraw d;
        d.model = mr->ref.get();
        d.pos = xf.pos;
        d.rot = xf.rot;
        d.scale = e->scale;
        d.tint = vec4(mr->tint, 1);
        d.castShadows = mr->castShadows;
        d.receiveDecals = mr->decals == 1 || (mr->decals == 0 && d.model->jointCount == 0);
        if (!mr->texture.empty()) {   // a texture shown on its materials (images, render targets "rt:<name>")
          if (mr->texture.rfind("rt:", 0) == 0) mr->texRef = renderTargetTexture(mr->texture.substr(3));
          else if (!mr->texRef || mr->texRef->path != mr->texture) mr->texRef = assets().texture(mr->texture, true);
          if (mr->texRef && mr->texRef->id) d.texOverride = mr->texRef->id, d.texSlot = mr->textureSlot, d.texGlow = mr->textureGlow;
        } else mr->texRef.reset();
        if (mr->overrideMaterial) d.metalRough = vec2(mr->metallic, mr->roughness);
        if (mr->emissiveStrength > 0) d.emissive = mr->emissive * mr->emissiveStrength;
        d.material = matassets::handle(mr->material);
        d.entity = id;
        if (Animator* an = e->get<Animator>(); an && an->valid && an->model == d.model && an->modelVersion == d.model->version) {
          d.nodes = an->nodes.data();
          d.joints = an->joints.empty() ? nullptr : an->joints.data();
        } else if (const mat4 *pn = nullptr, *pj = nullptr; skinnedPartPose(sc, *e, *d.model, pn, pj)) {   // (polishA) a part on another's skeleton
          d.nodes = pn, d.joints = pj;
        }
        if (d.model->ready() && d.model->morphCount > 0) {   // (polishA) blend shapes
          static std::vector<float> w;
          if (!skinnedPartShapes(sc, *e, *d.model, w)) blendShapeWeights(*e, *d.model, w);   // (polishA: a part follows its body's shapes)
          if (!w.empty()) d.morphBase = (int)fs.morphWeights.size(), fs.morphWeights.insert(fs.morphWeights.end(), w.begin(), w.end());
        }
        if (VideoPlayer* vp = e->get<VideoPlayer>(); vp && vp->id)   // (polishA) an in-world screen (video.h)
          if (u32 t = video::texture(vp->id, true)) d.screenTex = t, d.screenMat = vp->material, d.screenGlow = vp->glow;
        fs.models.push_back(d);
      }
    }
    if (l) {
      LightDraw ld;
      ld.type = l->type;
      ld.pos = xf.pos;
      ld.dir = vec3(glm::normalize(xf.rot * dvec3(0, 0, -1)));
      ld.color = l->color * l->intensity;
      ld.range = std::max(l->range, 0.01f);
      ld.outerCos = (float)std::cos(std::clamp(l->outerCone, 0.01, 1.55));
      ld.innerCos = std::max((float)std::cos(std::clamp(l->innerCone, 0.0, l->outerCone)), ld.outerCos + 1e-4f);
      ld.castShadows = l->castShadows;
      ld.entity = id;
      fs.lights.push_back(ld);
    }
  }
  // the selected light's reach, drawn in the editor (lights have no mesh to click on otherwise)
  Engine& en = engine();
  Entity* sel = en.mode == Mode::Editor && !en.playing() ? sc.get(editorSelection()) : nullptr;
  if (Light* l = sel ? sel->get<Light>() : nullptr) {
    WorldXf xf = sc.world(sel);
    dvec3 fwd = xf.rot * dvec3(0, 0, -1), up = xf.rot * dvec3(0, 1, 0), right = xf.rot * dvec3(1, 0, 0);
    vec4 c(l->color, 0.9f);
    if (l->type == LightType::Point) {
      for (dvec3 n : {right, up, fwd}) renderer().circle(xf.pos, n, l->range, c);
    } else if (l->type == LightType::Spot) {
      double r = l->range * std::tan(std::clamp(l->outerCone, 0.01, 1.5)), ri = l->range * std::tan(std::clamp(l->innerCone, 0.0, 1.5));
      dvec3 end = xf.pos + fwd * (double)l->range;
      renderer().circle(end, fwd, r, c);
      renderer().circle(end, fwd, ri, c * vec4(1, 1, 1, 0.5f));
      for (dvec3 s : {right, -right, up, -up}) renderer().line(xf.pos, end + s * r, c);
    } else {
      renderer().line(xf.pos, xf.pos + fwd * 3.0, c);
      renderer().line(xf.pos + fwd * 3.0, xf.pos + fwd * 2.5 + right * 0.3, c);
      renderer().line(xf.pos + fwd * 3.0, xf.pos + fwd * 2.5 - right * 0.3, c);
    }
  }
  for (auto& fn : frameModelFns()) fn(sc, fs);   // soft bodies, dented vehicle bodies (addFrameModels)
}
void addFrameModels(std::function<void(const Scene&, FrameScene&)> fn) { frameModelFns().push_back(std::move(fn)); }

bool raycastModel(const Entity& e, const WorldXf& xf, dvec3 o, dvec3 dir, double& best, dvec3& hit, dvec3& normal) {
  MeshRenderer* mr = e.get<MeshRenderer>();
  if (!mr || !mr->ref || !mr->ref->ready()) return false;
  const Model& m = *mr->ref;
  dvec3 s = glm::max(glm::abs(dvec3(e.scale)), dvec3(1e-6));
  dquat ri = glm::inverse(xf.rot);
  dvec3 lo = ri * (o - xf.pos) / s, ld = ri * dir / s;   // same ray parameter t as in world space
  double t0 = 0, t1 = best;
  int axis = -1;
  for (int i = 0; i < 3; i++) {
    if (std::abs(ld[i]) < 1e-12) {
      if (lo[i] < m.bmin[i] || lo[i] > m.bmax[i]) return false;
      continue;
    }
    double ta = (m.bmin[i] - lo[i]) / ld[i], tb = (m.bmax[i] - lo[i]) / ld[i];
    if (ta > tb) std::swap(ta, tb);
    if (ta > t0) t0 = ta, axis = i;
    t1 = std::min(t1, tb);
    if (t0 > t1) return false;
  }
  if (axis < 0 || t0 >= best) return false;   // starting inside the box: not a hit
  dvec3 nl(0);
  nl[axis] = ld[axis] > 0 ? -1 : 1;
  best = t0;
  hit = o + dir * t0;
  normal = glm::normalize(xf.rot * (nl / s));
  return true;
}

// ---- helpers for commands -------------------------------------------------------------------------------------------
static Entity* entityArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (s == "selected") return sc.get(editorSelection());
  if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}
static const Camera& activeCamera() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty()) return en.players[0].cam;
  return en.editorCam;
}
static bool isNumber(const std::string& s) {
  char* end = nullptr;
  std::strtod(s.c_str(), &end);
  return !s.empty() && end && *end == 0;
}

// "up" at a point on the entity `frame`: a planet (Body) pulls toward its centre; flat land's up is its +Y

// models whose Animator gets added once they finish loading (model.spawn cannot know the clips before)
static std::vector<std::pair<u32, ModelRef>>& pendingAnimators() {
  static std::vector<std::pair<u32, ModelRef>> v;
  return v;
}

// "up" at a world point in a frame: away from a planet's centre, a flat world's own y (a Plane terrain), else world y
static dvec3 upIn(u32 planet, dvec3 posW) {
  Scene& sc = engine().scene;
  Entity* pe = sc.get(planet);
  if (!pe) return dvec3(0, 1, 0);
  if (Terrain* t = pe->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) return sc.world(pe).rot * dvec3(0, 1, 0);
  return glm::normalize(posW - sc.world(pe).pos);
}

// a new entity at `posW` (world), standing up on the planet under it, facing the camera
static Entity* spawnAt(const std::string& name, dvec3 posW, u32 planet) {
  Engine& en = engine();
  Scene& sc = en.scene;
  WorldXf pxf = sc.world(planet);
  dvec3 up = upIn(planet, posW);
  dvec3 toCam = activeCamera().pos - posW;
  toCam -= up * glm::dot(toCam, up);
  if (glm::length2(toCam) < 1e-9) toCam = glm::cross(up, std::abs(up.x) < 0.9 ? dvec3(1, 0, 0) : dvec3(0, 0, 1));
  dvec3 fwd = glm::normalize(toCam), right = glm::cross(up, fwd);
  dquat rotW = glm::quat_cast(dmat3(right, up, fwd));
  Entity* e = sc.create(name, planet);
  e->pos = pxf.toLocal(posW);
  e->rot = glm::normalize(glm::inverse(pxf.rot) * rotW);
  return e;
}
// where the camera looks: the ground it hits within 60 m, else the ground under a point `ahead` metres away
static dvec3 lookTarget(double ahead = 6) {
  Engine& en = engine();
  const Camera& cam = activeCamera();
  dvec3 hit, n;
  u32 ent;
  if (en.raycastWorld(cam.pos, cam.forward(), 60, hit, n, ent)) return hit;
  dvec3 p = cam.pos + cam.forward() * ahead;
  u32 planet = en.focusPlanet();
  dvec3 up = upIn(planet, p);
  if (en.raycastWorld(p + up * 30.0, -up, 200, hit, n, ent)) return hit;
  return p;
}
static std::string stem(const std::string& p) {
  size_t a = p.find_last_of('/');
  std::string s = a == std::string::npos ? p : p.substr(a + 1);
  return s.substr(0, s.find('.'));
}

static json spawnModel(const std::string& path, dvec3 posW, bool explicitPos, dvec3 local, float scale) {
  Engine& en = engine();
  Scene& sc = en.scene;
  u32 planet = en.focusPlanet();
  if (planet && glm::distance(sc.world(planet).pos, activeCamera().pos) > 20000) planet = 0;   // out in space
  if (explicitPos) {   // on a planet: dropped onto the ground under the given point (when there is ground nearby)
    posW = sc.world(planet).toWorld(local);
    dvec3 up = upIn(planet, posW), hit, n;
    u32 ent;
    if (planet && en.raycastWorld(posW + up * 40.0, -up, 80, hit, n, ent)) posW = hit;
  }
  Entity* e = spawnAt(stem(path), posW, planet);
  e->scale = vec3(scale);
  auto* mr = sc.add<MeshRenderer>(e);
  mr->model = path;
  mr->resolve();
  if (mr->ref) pendingAnimators().push_back({e->id, mr->ref});
  editorSelection() = e->id;
  return json{{"id", e->id}, {"name", e->name}, {"parent", planet}, {"pos", {e->pos.x, e->pos.y, e->pos.z}}};
}

static void registerCommands() {
  registerCommand("model.spawn", "model.spawn <path.gltf|.glb> [scale] | [x y z [scale]]: an entity with a MeshRenderer "
                                 "where the camera looks (or at x y z in the planet's frame); Animator added if the model has clips",
                  [](auto& a) {
    if (a.size() < 2) return fail("model.spawn <path> [scale] | [x y z [scale]]");
    if (!fileExists(assets().resolve(a[1]))) return fail("no such file: " + a[1]);
    std::vector<double> nums;
    for (size_t i = 2; i < a.size(); i++)
      if (isNumber(a[i])) nums.push_back(std::stod(a[i]));
    editorPushUndo("spawn model");
    bool xyz = nums.size() >= 3;
    float scale = xyz ? (nums.size() > 3 ? (float)nums[3] : 1.0f) : (nums.size() == 1 ? (float)nums[0] : 1.0f);
    return spawnModel(a[1], lookTarget(), xyz, xyz ? dvec3(nums[0], nums[1], nums[2]) : dvec3(0), scale);
  });
  registerCommand("model.stress", "model.stress <path> <count> [spacing m] [scale]: a grid of copies where the camera looks (instancing test)", [](auto& a) {
    if (a.size() < 3) return fail("model.stress <path> <count> [spacing] [scale]");
    if (!fileExists(assets().resolve(a[1]))) return fail("no such file: " + a[1]);
    int n = std::clamp(std::stoi(a[2]), 1, 100000);
    double sp = a.size() > 3 ? std::stod(a[3]) : 2.0;
    float scale = a.size() > 4 ? std::stof(a[4]) : 1.0f;
    Engine& en = engine();
    Scene& sc = en.scene;
    editorPushUndo("model stress");
    u32 planet = en.focusPlanet();
    if (planet && glm::distance(sc.world(planet).pos, activeCamera().pos) > 20000) planet = 0;
    dvec3 c = lookTarget(20);
    WorldXf pxf = sc.world(planet);
    dvec3 up = upIn(planet, c);
    dvec3 ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), ay = glm::cross(up, ax);
    int side = (int)std::ceil(std::sqrt((double)n));
    Entity* group = sc.create("Stress " + stem(a[1]), planet);
    group->pos = pxf.toLocal(c);
    for (int i = 0; i < n; i++) {
      dvec3 off = ax * ((i % side) - side * 0.5) * sp + ay * ((i / side) - side * 0.5) * sp;
      dvec3 p = c + off;
      bool curved = planet && glm::length(upIn(planet, c) - glm::normalize(c - pxf.pos)) < 1e-6;   // a planet, not flat land
      if (curved) p = pxf.pos + glm::normalize(p - pxf.pos) * glm::length(c - pxf.pos);   // follow the curve
      Entity* e = spawnAt(stem(a[1]), p, planet);
      e->scale = vec3(scale);
      sc.setParent(e->id, group->id, true);
      auto* mr = sc.add<MeshRenderer>(e);
      mr->model = a[1];
      mr->resolve();
      if (i == 0 && mr->ref) pendingAnimators().push_back({e->id, mr->ref});
    }
    return json{{"group", group->id}, {"count", n}};
  });
  registerCommand("model.list", "loaded models (state, size, clips)", [](auto&) {
    json r = json::array();
    for (auto& m : assets().models()) {
      json clips = json::array();
      for (auto& c : m->clips) clips.push_back(c.name);
      const char* st = m->state == AssetState::Ready ? "ready" : m->state == AssetState::Loading ? "loading" : "failed";
      r.push_back({{"path", m->path}, {"state", st}, {"verts", m->vertexCount}, {"tris", m->triangleCount}, {"materials", m->materials.size()},
                   {"nodes", m->nodes.size()}, {"skins", m->skins.size()}, {"clips", clips}, {"gpuMB", m->gpuBytes / 1048576.0},
                   {"version", m->version}, {"error", m->error}});
    }
    return r;
  });
  registerCommand("model.reload", "model.reload [path]: load a model (or every model and texture) again", [](auto& a) {
    assets().reload(a.size() > 1 ? a[1] : "");
    return json("reloading");
  });
  registerCommand("anim.clips", "anim.clips <entity>: the clips of the entity's model", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
    if (!mr || !mr->ref || !mr->ref->ready()) return fail("no loaded MeshRenderer on that entity");
    json r = json::array();
    for (auto& c : mr->ref->clips) r.push_back({{"name", c.name}, {"seconds", c.duration}});
    return r;
  });
  registerCommand("blendshapes", "blendshapes <entity> [name|index value]: the model's blend shapes and the weights it is drawn with (sets one: adds BlendShapes)",
                  [](auto& a) {   // (polishA)
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
    const Model* m = mr && mr->ref && mr->ref->ready() ? mr->ref.get() : nullptr;
    if (!m) return json{{"error", "blendshapes <entity with a loaded model> [name value]"}};
    if (a.size() > 3) {
      int i = m->morphIndex(a[2]);
      if (i < 0) return json{{"error", "no blend shape " + a[2]}};
      BlendShapes* b = e->get<BlendShapes>();
      if (!b) b = sc.add<BlendShapes>(e);
      if (i < 16) b->w[i] = (float)std::atof(a[3].c_str());
      else b->set += " " + m->morphNames[i] + "=" + a[3];
    }
    std::vector<float> w;
    blendShapeWeights(*e, *m, w);
    json r = json::array();
    for (int i = 0; i < m->morphCount; i++) r.push_back(json{{"name", m->morphNames[i]}, {"weight", i < (int)w.size() ? w[i] : 0.0f}});
    return json{{"entity", e->id}, {"shapes", r}};
  });
  registerCommand("anim.play", "anim.play <entity> <clip|index> [crossfade s] [speed]: play a clip (adds an Animator)", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.play <entity> <clip> [crossfade] [speed]");
    Animator* an = e->get<Animator>();
    if (!an) an = engine().scene.add<Animator>(e);
    if (a.size() > 3) an->crossfade = std::stof(a[3]);
    if (a.size() > 4) an->speed = std::stof(a[4]);
    an->clip = a[2];
    an->playing = true;
    return json{{"clip", an->clip}, {"crossfade", an->crossfade}};
  });
  registerCommand("light.spawn", "light.spawn [point|spot|directional] [intensity] [range] [r g b]: a light where the camera looks", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    editorPushUndo("spawn light");
    std::string kind = a.size() > 1 ? a[1] : "point";
    u32 planet = en.focusPlanet();
    if (planet && glm::distance(sc.world(planet).pos, activeCamera().pos) > 20000) planet = 0;
    dvec3 t = lookTarget();
    dvec3 up = upIn(planet, t);
    Entity* e = spawnAt(kind == "spot" ? "Spot light" : kind == "directional" ? "Directional light" : "Point light", t + up * 2.0, planet);
    Light* l = sc.add<Light>(e);
    l->type = kind == "spot" ? LightType::Spot : kind == "directional" ? LightType::Directional : LightType::Point;
    if (a.size() > 2) l->intensity = std::stof(a[2]);
    if (a.size() > 3) l->range = std::stof(a[3]);
    if (a.size() > 6) l->color = vec3(std::stof(a[4]), std::stof(a[5]), std::stof(a[6]));
    if (l->type != LightType::Point) {   // aim down at the ground (spot) / along the camera, tilted down (directional)
      WorldXf pxf = sc.world(planet);
      dvec3 dir = l->type == LightType::Spot ? -up : glm::normalize(activeCamera().forward() - up * 0.8);
      dvec3 z = -dir, x = glm::normalize(glm::cross(std::abs(glm::dot(up, z)) < 0.99 ? up : dvec3(1, 0, 0), z)), y = glm::cross(z, x);
      e->rot = glm::normalize(glm::inverse(pxf.rot) * glm::quat_cast(dmat3(x, y, z)));
      l->castShadows = true;   // a spot gets a shadow map tile; a directional light becomes the sun when there is no star
    }
    editorSelection() = e->id;
    return json{{"id", e->id}};
  });
  registerCommand("light.stress", "light.stress <count> [radius m] [intensity] [range]: random coloured point lights round where the camera looks", [](auto& a) {
    if (a.size() < 2) return fail("light.stress <count> [radius] [intensity] [range]");
    Engine& en = engine();
    Scene& sc = en.scene;
    int n = std::clamp(std::stoi(a[1]), 1, 4096);
    double rad = a.size() > 2 ? std::stod(a[2]) : 30.0;
    float inten = a.size() > 3 ? std::stof(a[3]) : 6.0f, range = a.size() > 4 ? std::stof(a[4]) : 6.0f;
    editorPushUndo("light stress");
    u32 planet = en.focusPlanet();
    if (planet && glm::distance(sc.world(planet).pos, activeCamera().pos) > 20000) planet = 0;
    WorldXf pxf = sc.world(planet);
    dvec3 c = lookTarget(20);
    dvec3 up = upIn(planet, c);
    dvec3 ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), ay = glm::cross(up, ax);
    Entity* group = sc.create("Light stress", planet);
    group->pos = pxf.toLocal(c);
    Rng rng((u64)(nowSeconds() * 1e6));
    for (int i = 0; i < n; i++) {
      double r = rad * std::sqrt(rng.uniform()), t = rng.range(0, TAU);
      dvec3 p = c + (ax * std::cos(t) + ay * std::sin(t)) * r + up * rng.range(0.6, 2.0);
      Entity* e = sc.create("Light", planet);
      e->pos = pxf.toLocal(p);
      sc.setParent(e->id, group->id, true);
      Light* l = sc.add<Light>(e);
      float h = (float)rng.uniform();
      l->color = glm::clamp(vec3(std::abs(h * 6 - 3) - 1, 2 - std::abs(h * 6 - 2), 2 - std::abs(h * 6 - 4)), vec3(0), vec3(1));
      l->intensity = inten;
      l->range = range;
    }
    return json{{"group", group->id}, {"count", n}};
  });
  registerCommand("cam.lookat", "cam.lookat <entity> [distance m] [height m] [angle deg]: the editor camera near an entity, looking at it, upright on its planet", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("cam.lookat <entity> [distance] [height] [angle]");
    Engine& en = engine();
    Scene& sc = en.scene;
    double dist = a.size() > 2 ? std::stod(a[2]) : 4, h = a.size() > 3 ? std::stod(a[3]) : 1.5;
    double ang = glm::radians(a.size() > 4 ? std::stod(a[4]) : 0.0);
    WorldXf xf = sc.world(e);
    u32 planet = sc.bodyOf(e->id);
    dvec3 up = planet && planet != e->id ? upIn(planet, xf.pos) : dvec3(0, 1, 0);
    dvec3 ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), ay = glm::cross(up, ax);
    dvec3 pos = xf.pos + (ax * std::cos(ang) + ay * std::sin(ang)) * dist + up * h;
    dvec3 target = xf.pos + up * (double)(e->scale.y * 0.5f);
    en.editorCam.pos = pos;
    en.editorCam.rot = glm::quatLookAt(glm::normalize(target - pos), up);
    json r{{"pos", {pos.x, pos.y, pos.z}}};
    if (planet && planet != e->id) {   // heights over the planet's centre (handy to check the camera is above ground)
      WorldXf pw = sc.world(planet);
      r["entityRadius"] = glm::length(xf.pos - pw.pos);
      r["cameraRadius"] = glm::length(pos - pw.pos);
    }
    return r;
  });
  registerCommand("render.opt", "render.opt [name value]: the renderer's settings (shadows, bloom, exposure, fxaa...); no args lists them", [](auto& a) {
    RenderSettings& rs = engine().rs;
    struct Opt { const char* name; char kind; void* p; };
    Opt opts[] = {{"debugView", 'i', &rs.debugView}, {"shadows", 'b', &rs.shadows}, {"shadowRes", 'i', &rs.shadowRes},
                  {"shadowDistance", 'f', &rs.shadowDistance}, {"cascadeSplit", 'f', &rs.cascadeSplit}, {"shadowBias", 'f', &rs.shadowBias},
                  {"shadowSoftness", 'f', &rs.shadowSoftness}, {"terrainShadowCascades", 'i', &rs.terrainShadowCascades},
                  {"bloom", 'b', &rs.bloom}, {"bloomStrength", 'f', &rs.bloomStrength}, {"bloomRadius", 'f', &rs.bloomRadius},
                  {"autoExposure", 'b', &rs.autoExposure}, {"exposureKey", 'f', &rs.exposureKey}, {"exposureMinEV", 'f', &rs.exposureMinEV},
                  {"exposureMaxEV", 'f', &rs.exposureMaxEV}, {"adaptSpeed", 'f', &rs.adaptSpeed}, {"exposure", 'f', &rs.exposure},
                  {"ambient", 'f', &rs.ambient}, {"fxaa", 'b', &rs.fxaa},
                  // lighting, sky, anti-aliasing, look (render_lighting.h)
                  {"quality", 'i', &rs.quality}, {"skyLight", 'b', &rs.skyLight}, {"skyLightRes", 'i', &rs.skyLightRes},
                  {"lutAtmosphere", 'b', &rs.lutAtmosphere}, {"taa", 'b', &rs.taa}, {"taaSharpness", 'f', &rs.taaSharpness},
                  {"renderScale", 'f', &rs.renderScale}, {"dynamicResolution", 'b', &rs.dynamicResolution},
                  {"gpuBudgetMs", 'f', &rs.gpuBudgetMs}, {"ao", 'b', &rs.ao}, {"aoRadius", 'f', &rs.aoRadius},
                  {"aoStrength", 'f', &rs.aoStrength}, {"aoQuality", 'i', &rs.aoQuality}, {"contactShadows", 'b', &rs.contactShadows},
                  {"tonemapper", 'i', &rs.tonemapper}, {"agxContrast", 'f', &rs.agxContrast}, {"sunRays", 'b', &rs.sunRays},
                  {"sunRaysStrength", 'f', &rs.sunRaysStrength}, {"lensFlare", 'b', &rs.lensFlare}, {"vignette", 'f', &rs.vignette},
                  {"grading", 'b', &rs.grading}, {"heightFog", 'b', &rs.heightFog}, {"galaxyStars", 'b', &rs.galaxyStars},
                  {"nebula", 'b', &rs.nebula}, {"globes", 'b', &rs.globes}};
    auto get = [](const Opt& o) -> json { return o.kind == 'b' ? json(*(bool*)o.p) : o.kind == 'i' ? json(*(int*)o.p) : json(*(float*)o.p); };
    if (a.size() < 3) {
      json r = json::object();
      for (auto& o : opts) r[o.name] = get(o);
      return r;
    }
    for (auto& o : opts)
      if (a[1] == o.name) {
        double v = a[2] == "true" ? 1 : a[2] == "false" ? 0 : std::stod(a[2]);
        if (o.kind == 'b') *(bool*)o.p = v != 0;
        else if (o.kind == 'i') *(int*)o.p = (int)v;
        else *(float*)o.p = (float)v;
        if (o.p == &rs.shadowRes) rs.shadowRes = std::clamp(rs.shadowRes, 256, 8192);
        return json{{o.name, get(o)}};
      }
    return fail("unknown setting " + a[1]);
  });
  registerCommand("render.stats", "renderer numbers: models, batches, lights, shadow draws, GPU ms per stage, exposure, assets", [](auto&) {
    auto& s = renderer().stats;
    AssetStats as = assets().stats();
    return json{{"gpuMs", s.gpuMs}, {"shadowMs", s.shadowMs}, {"opaqueMs", s.opaqueMs}, {"postMs", s.postMs}, {"drawCalls", s.drawCalls},
                {"triangles", s.triangles}, {"models", s.models}, {"modelsDrawn", s.modelsDrawn}, {"modelsCulled", s.modelsCulled},
                {"modelBatches", s.modelBatches}, {"lights", s.lights}, {"lightsVisible", s.lightsVisible}, {"spotShadows", s.spotShadows},
                {"shadowTiles", s.shadowTiles}, {"shadowTilesDrawn", s.shadowTilesDrawn}, {"shadowDraws", s.shadowDraws},
                {"exposure", s.exposure}, {"cpuMs", s.cpuMs}, {"cpuPrepMs", s.cpuPrepMs}, {"cpuShadowMs", s.cpuShadowMs}, {"fps", engine().fps}, {"frameMs", engine().frameMs},
                {"assets", {{"models", as.models}, {"textures", as.textures}, {"loading", as.loading}, {"failed", as.failed}, {"gpuMB", as.gpuBytes / 1048576.0}}}};
  });
}

// ---- the Rendering panel --------------------------------------------------------------------------------------------
static void panelRendering() {
  Engine& en = engine();
  RenderSettings& rs = en.rs;
  auto& s = renderer().stats;
  ImGui::Text("GPU %.2f ms  (shadows %.2f, scene %.2f, post %.2f)", s.gpuMs, s.shadowMs, s.opaqueMs, s.postMs);
  ImGui::Text("CPU submit %.2f ms  (lights + instances %.2f, shadow maps %.2f)", s.cpuMs, s.cpuPrepMs, s.cpuShadowMs);
  ImGui::Text("models %d (drawn %d, culled %d) in %d instanced draws", s.models, s.modelsDrawn, s.modelsCulled, s.modelBatches);
  ImGui::Text("lights %d (%d in view, %d with shadows: %d tiles, %d redrawn)  |  shadow draws %d  |  exposure %.2f", s.lights,
              s.lightsVisible, s.spotShadows, s.shadowTiles, s.shadowTilesDrawn, s.shadowDraws, s.exposure);
  const char* views[] = {"Lit", "Normals", "LOD levels", "Ambient occlusion", "Materials", "Faces", "Albedo", "Metallic / roughness",
                         "Light count (clusters)", "Shadow cascades", "Indirect light (GI)", "GI sky share"};
  ImGui::Combo("Debug view", &rs.debugView, views, IM_ARRAYSIZE(views));

  if (ImGui::CollapsingHeader("Sun shadows", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox("Shadows", &rs.shadows);
    ImGui::SliderFloat("Distance", &rs.shadowDistance, 20, 1000, "%.0f m", ImGuiSliderFlags_Logarithmic);
    int resIdx = rs.shadowRes <= 1024 ? 0 : rs.shadowRes <= 2048 ? 1 : 2;
    const char* res[] = {"1024", "2048", "4096"};
    if (ImGui::Combo("Resolution", &resIdx, res, 3)) rs.shadowRes = 1024 << resIdx;
    ImGui::SliderFloat("Cascade split", &rs.cascadeSplit, 0, 1, "%.2f");
    ImGui::SliderFloat("Bias", &rs.shadowBias, 0.1f, 4, "%.2f");
    ImGui::SliderFloat("Softness", &rs.shadowSoftness, 0.25f, 3, "%.2f texels");
    ImGui::SliderInt("Terrain casts in cascades", &rs.terrainShadowCascades, 0, 4);
  }
  if (ImGui::CollapsingHeader("Camera and post", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox("Auto exposure", &rs.autoExposure);
    if (rs.autoExposure) {
      ImGui::SliderFloat("Key (brightness)", &rs.exposureKey, 0.05f, 0.6f, "%.2f");
      ImGui::SliderFloat("Min EV", &rs.exposureMinEV, -8, 0, "%.1f");
      ImGui::SliderFloat("Max EV", &rs.exposureMaxEV, 0, 10, "%.1f");
      ImGui::SliderFloat("Adapt speed", &rs.adaptSpeed, 0.1f, 10, "%.1f /s", ImGuiSliderFlags_Logarithmic);
    }
    ImGui::SliderFloat(rs.autoExposure ? "Compensation" : "Exposure", &rs.exposure, 0.1f, 5.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::Checkbox("Bloom", &rs.bloom);
    if (rs.bloom) {
      ImGui::SliderFloat("Bloom strength", &rs.bloomStrength, 0, 0.3f, "%.3f");
      ImGui::SliderFloat("Bloom radius", &rs.bloomRadius, 0.5f, 3, "%.2f");
    }
    ImGui::Checkbox("FXAA", &rs.fxaa);
    ImGui::SliderFloat("Ambient", &rs.ambient, 0.0f, 0.5f);
  }
  if (ImGui::CollapsingHeader("Models")) {
    AssetStats as = assets().stats();
    ImGui::Text("%d models, %d textures, %s GPU  (%d loading, %d failed)", as.models, as.textures, fmtBytes((double)as.gpuBytes).c_str(), as.loading, as.failed);
    static std::string path = "data/samples/Fox/Fox.gltf";
    ImGui::InputText("##spawn", &path);
    ImGui::SameLine();
    if (ImGui::Button("Spawn")) {
      json r = runCommand("model.spawn \"" + path + "\"");
      if (r.contains("error")) KERR("%s", r["error"].get<std::string>().c_str());
    }
    if (ImGui::Button("Reload all")) assets().reload();
    for (auto& m : assets().models()) {
      const char* st = m->state == AssetState::Ready ? "" : m->state == AssetState::Loading ? " (loading)" : " (FAILED)";
      ImGui::BulletText("%s%s  %u tris, %d clips", m->path.c_str(), st, m->triangleCount, (int)m->clips.size());
      if (!m->error.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "  %s", m->error.c_str());
    }
  }
  // the selected entity's animation clips: click to cross-fade
  if (Entity* e = en.scene.get(editorSelection())) {
    MeshRenderer* mr = e->get<MeshRenderer>();
    if (mr && mr->ref && mr->ref->ready() && !mr->ref->clips.empty() && ImGui::CollapsingHeader("Animation (selected)", ImGuiTreeNodeFlags_DefaultOpen)) {
      Animator* an = e->get<Animator>();
      for (size_t i = 0; i < mr->ref->clips.size(); i++) {
        const AnimClip& c = mr->ref->clips[i];
        bool on = an && an->cur == (int)i;
        if (ImGui::Selectable(strf("%s  (%.2f s)", c.name.c_str(), c.duration).c_str(), on)) {
          editorPushUndo("play clip");
          if (!an) an = en.scene.add<Animator>(e);
          an->clip = c.name;
          an->playing = true;
        }
      }
      if (an) ImGui::Text("time %.2f s%s", an->time, an->prev >= 0 ? "  (cross-fading)" : "");
    }
  }
}

void registerGraphicsComponents() {
  registerAssetIds();   // (polishA) stable asset ids, import settings, the Import panel (asset_ids.cpp)
  registerVideo();      // (polishA) VideoPlayer, video.* (video.cpp)
  registerRetro();      // (polishA) RetroLook, render.retro (render_retro.cpp)
  {
    ComponentType t{"MeshRenderer", "Rendering", "Draws a glTF model (.gltf/.glb). Copies of one model are drawn instanced.", {},
                    [] { return std::make_unique<MeshRenderer>(); }};
    t.fields = {KFIELD(MeshRenderer, model, FieldType::String, 0, 0, "path relative to the project root, e.g. data/samples/Fox/Fox.gltf"),
                KFIELD(MeshRenderer, castShadows, FieldType::Bool),
                enumField(KFIELD(MeshRenderer, decals, FieldType::Enum, 0, 0, "decals projected onto it: Auto = not on skinned models (characters, creatures)"),
                          {"Auto", "Receive", "None"}),
                assetField(KFIELD(MeshRenderer, texture, FieldType::String, 0, 0, "shown instead of the base colour texture: an image, or rt:<name> (a Camera's render target)"), "texture"),
                KFIELD(MeshRenderer, textureSlot, FieldType::Int, -1, 32, "the material it replaces (-1: all)"),
                KFIELD(MeshRenderer, textureGlow, FieldType::Float, 0, 20, "> 0: it glows (a screen) this bright"),
                inGroup(KFIELD(MeshRenderer, tint, FieldType::Color, 0, 0, "base colour: multiplies the model's"), "Material override"),
                inGroup(KFIELD(MeshRenderer, overrideMaterial, FieldType::Bool, 0, 0, "use the metallic/roughness below for this instance"), "Material override"),
                inGroup(KFIELD(MeshRenderer, metallic, FieldType::Float, 0, 1), "Material override"),
                inGroup(KFIELD(MeshRenderer, roughness, FieldType::Float, 0, 1), "Material override"),
                inGroup(KFIELD(MeshRenderer, emissive, FieldType::Color, 0, 0, "glow colour (added to the model's emission)"), "Material override"),
                inGroup(KFIELD(MeshRenderer, emissiveStrength, FieldType::Float, 0, 50, "0: no extra glow"), "Material override"),
                KFIELD(MeshRenderer, material, FieldType::String, 0, 0,
                       "a material asset (.material.json) whose surface shader draws this model; its parameters show below")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Light", "Rendering", "Directional, point or spot light. A shadow-casting directional light is the sun when there is no star.", {},
                    [] { return std::make_unique<Light>(); }};
    t.fields = {enumField(KFIELD(Light, type, FieldType::Enum), {"Directional", "Point", "Spot"}),
                KFIELD(Light, color, FieldType::Color),
                KFIELD(Light, intensity, FieldType::Float, 0, 200, "point/spot: ~sun brightness at 3 m for 10; directional: 1 = a star"),
                KFIELD(Light, range, FieldType::Float, 0.1f, 200, "metres"),
                KFIELD(Light, innerCone, FieldType::Angle, 0, 89, "spot: full brightness inside"),
                KFIELD(Light, outerCone, FieldType::Angle, 1, 89, "spot: dark outside"),
                KFIELD(Light, castShadows, FieldType::Bool, 0, 0, "directional: the sun's cascades (scenes without a star); point/spot: shadow map tiles (the most important 16)")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Animator", "Rendering", "Plays the MeshRenderer model's animation clips; changing the clip cross-fades. With a graph, a state machine plays them.", {},
                    [] { return std::make_unique<Animator>(); }};
    t.fields = {KFIELD(Animator, clip, FieldType::String, 0, 0, "clip name or index (empty: the first)"),
                KFIELD(Animator, speed, FieldType::Float, -4, 4), KFIELD(Animator, loop, FieldType::Bool),
                KFIELD(Animator, playing, FieldType::Bool), KFIELD(Animator, crossfade, FieldType::Float, 0, 2, "seconds"),
                KFIELD(Animator, graph, FieldType::String, 0, 0, "anim graph (.animgraph.json): a state machine with blend spaces, layers and events drives the pose (the Animation panel edits it)"),
                enumField(KFIELD(Animator, rootMotion, FieldType::Enum, 0, 0, "graphs: Apply = the root bone's travel moves the entity; Velocity = given to controllers (animRootVelocity)"),
                          {"Off", "Apply", "Velocity"})};
    registerComponentType(t);
  }
  {   // (polishA) blend shapes
    ComponentType t{"BlendShapes", "Rendering", "Blend-shape (morph target) weights of the model: added to the animation's (or replacing them); keyable in timelines.", {},
                    [] { return std::make_unique<BlendShapes>(); }};
    static const char* wn[16] = {"w[0]", "w[1]", "w[2]", "w[3]", "w[4]", "w[5]", "w[6]", "w[7]", "w[8]", "w[9]", "w[10]", "w[11]", "w[12]", "w[13]", "w[14]", "w[15]"};
    for (int i = 0; i < 16; i++)
      t.fields.push_back(makeField(wn[i], FieldType::Float, [i](void* o) -> void* { return &static_cast<BlendShapes*>(o)->w[i]; }, 0, 1, "blend shape weight (names below)"));
    t.fields.push_back(KFIELD(BlendShapes, replace, FieldType::Bool, 0, 0, "replace the animation's weights (else add to them)"));
    t.fields.push_back(KFIELD(BlendShapes, set, FieldType::String, 0, 0, "more by name: smile=0.5 blink=1"));
    t.fields.push_back(KFIELD(BlendShapes, names, FieldType::String, 0, 0, "read-only: the model's blend shapes"));
    registerComponentType(t);
  }
  registerCommands();
  editorAddPanel("Rendering", panelRendering);
  engine().addUpdateHook([](double) {
    assets().update();
    // spawned models get an Animator once they have loaded and turn out to have clips
    auto& pend = pendingAnimators();
    for (size_t i = 0; i < pend.size();) {
      auto& [id, m] = pend[i];
      if (m->state == AssetState::Loading) { i++; continue; }
      Entity* e = engine().scene.get(id);
      if (e && m->ready() && !m->clips.empty() && !e->get<Animator>()) engine().scene.add<Animator>(e);
      pend.erase(pend.begin() + i);
    }
  });
}

}  // namespace kosmos
