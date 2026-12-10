// vfx_editor.cpp: the "Particles" and "Weather & Clouds" editor panels (curve editors, presets, live numbers) and the
// vfx.* console / live API commands. See vfx.h.
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "app.h"
#include "vfx_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

static const Camera& activeCamera() {
  Engine& en = engine();
  if ((en.playing() || en.mode == Mode::Game) && !en.players.empty()) return en.players[0].cam;
  return en.editorCam;
}
static Entity* entityArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (s == "selected") return sc.get(editorSelection());
  if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}
static bool isNum(const std::string& s) {
  char* e = nullptr;
  std::strtod(s.c_str(), &e);
  return !s.empty() && e && *e == 0;
}
// where the camera looks: the surface it hits (and its normal), else a point ahead
static dvec3 lookPoint(dvec3* normal = nullptr, double ahead = 8) {
  Engine& en = engine();
  const Camera& cam = activeCamera();
  dvec3 hit, n;
  u32 ent;
  if (en.raycastWorld(cam.pos, cam.forward(), 200, hit, n, ent)) {
    if (normal) *normal = n;
    return hit;
  }
  dvec3 p = cam.pos + cam.forward() * ahead;
  dvec3 up = vfxUpAt(en.scene, p, en.scene.planetAt(p));
  if (en.raycastWorld(p + up * 30.0, -up, 200, hit, n, ent)) {
    if (normal) *normal = n;
    return hit;
  }
  if (normal) *normal = up;
  return p;
}
// the entity that stands for the world the camera is on: its planet, or the flat terrain
static Entity* worldEntity() {
  Scene& sc = engine().scene;
  const Camera& cam = activeCamera();
  if (u32 p = sc.planetAt(cam.pos)) return sc.get(p);
  for (auto& [id, e] : sc.entities())
    if (Terrain* t = e->get<Terrain>(); t && t->p.shape == TerrainShape::Plane) return e.get();
  for (auto& [id, e] : sc.entities())
    if (e->get<World>()) return e.get();
  return nullptr;
}

// user presets: projects/<p>/data/vfx/<name>.json ({"parts": [emitter json...], "oneShot": bool})
static std::string userPresetFile(const std::string& name) { return paths::projectFile("data/vfx/" + name + ".json"); }
static u32 spawnUserPreset(const std::string& name, dvec3 pos) {
  json j;
  if (paths::project().empty() || !loadJson(userPresetFile(name), j) || !j.contains("parts")) return 0;
  Scene& sc = engine().scene;
  u32 frame = sc.planetAt(pos);
  WorldXf fx = sc.world(frame);
  Entity* root = sc.create("FX " + name, frame);
  root->pos = fx.toLocal(pos);
  dvec3 up = vfxUpAt(sc, pos, frame);
  dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 x = glm::normalize(glm::cross(up, ref)), z = glm::cross(x, up);
  root->rot = glm::normalize(glm::inverse(fx.rot) * glm::quat_cast(dmat3(x, up, z)));
  auto& parts = j["parts"];
  for (size_t i = 0; i < parts.size(); i++) {
    Entity* e = parts.size() == 1 ? root : sc.create(strf("%s %d", name.c_str(), (int)i), root->id);
    auto* pe = sc.add<ParticleEmitter>(e);
    emitterFromJson(*pe, parts[i]);
    if (j.value("oneShot", false)) pe->autoDestroy = true;
    pe->restart();
  }
  return root->id;
}
static std::vector<std::string> userPresets() {
  std::vector<std::string> v;
  if (paths::project().empty()) return v;
  for (auto& f : listDir(paths::projectFile("data/vfx")))
    if (f.size() > 5 && f.substr(f.size() - 5) == ".json") v.push_back(f.substr(0, f.size() - 5));
  return v;
}

// ---- curve widgets ----------------------------------------------------------------------------------------------------
static bool scalarCurveEdit(const char* label, VfxCurve& c, float vmax) {
  ImGui::TextUnformatted(label);
  ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 120.0f), 80);
  ImGui::PushID(label);
  ImGui::InvisibleButton("##curve", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, b, IM_COL32(25, 28, 34, 255));
  for (int i = 1; i < 4; i++) {
    float x = a.x + (b.x - a.x) * i / 4.0f, y = a.y + (b.y - a.y) * i / 4.0f;
    dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), IM_COL32(50, 55, 65, 255));
    dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), IM_COL32(50, 55, 65, 255));
  }
  auto toScr = [&](float t, float v) { return ImVec2(a.x + t * (b.x - a.x), b.y - std::clamp(v / vmax, 0.0f, 1.0f) * (b.y - a.y)); };
  auto fromScr = [&](ImVec2 p, float& t, float& v) {
    t = std::clamp((p.x - a.x) / (b.x - a.x), 0.0f, 1.0f);
    v = std::clamp((b.y - p.y) / (b.y - a.y), 0.0f, 1.0f) * vmax;
  };
  ImVec2 prev = toScr(0, c.eval(0).x);
  for (int i = 1; i <= 48; i++) {
    float t = i / 48.0f;
    ImVec2 p = toScr(t, c.eval(t).x);
    dl->AddLine(prev, p, IM_COL32(120, 200, 255, 255), 2);
    prev = p;
  }
  bool changed = false;
  static ImGuiID dragId = 0;
  static int dragKey = -1;
  ImGuiID me = ImGui::GetID("##curve");
  ImVec2 mp = ImGui::GetIO().MousePos;
  int hover = -1;
  for (int i = 0; i < (int)c.keys.size(); i++) {
    ImVec2 p = toScr(c.keys[i].t, c.keys[i].v.x);
    bool h = std::abs(p.x - mp.x) < 6 && std::abs(p.y - mp.y) < 6;
    if (h) hover = i;
    dl->AddCircleFilled(p, h || (dragId == me && dragKey == i) ? 6.0f : 4.5f, IM_COL32(255, 210, 90, 255));
  }
  if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(0)) {
    editorPushUndo("curve");
    if (hover >= 0) dragId = me, dragKey = hover;
    else if ((int)c.keys.size() < VFX_CURVE_KEYS) {   // a click on empty space adds a key there
      float t, v;
      fromScr(mp, t, v);
      c.keys.push_back({t, vec4(v, 0, 0, 1)});
      std::sort(c.keys.begin(), c.keys.end(), [](auto& x, auto& y) { return x.t < y.t; });
      for (int i = 0; i < (int)c.keys.size(); i++)
        if (c.keys[i].t == t) dragKey = i;
      dragId = me;
      changed = true;
    }
  }
  if (dragId == me && dragKey >= 0 && dragKey < (int)c.keys.size()) {
    if (ImGui::IsMouseDown(0)) {
      float t, v;
      fromScr(mp, t, v);
      c.keys[dragKey].t = t;
      c.keys[dragKey].v.x = v;
      changed = true;
      ImGui::SetTooltip("t %.2f  value %.2f", t, v);
    } else {
      std::sort(c.keys.begin(), c.keys.end(), [](auto& x, auto& y) { return x.t < y.t; });
      dragId = 0, dragKey = -1;
    }
  }
  if (hover >= 0 && ImGui::IsMouseClicked(1) && c.keys.size() > 1) {   // right-click deletes a key
    editorPushUndo("curve key");
    c.keys.erase(c.keys.begin() + hover);
    changed = true;
  }
  ImGui::PopID();
  return changed;
}

static bool colorCurveEdit(VfxCurve& c) {
  ImGui::TextUnformatted("Colour over life (click a marker to pick, empty bar adds, right-click removes)");
  ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 120.0f), 26);
  ImGui::PushID("colorcurve");
  ImGui::InvisibleButton("##grad", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const int N = 48;
  for (int i = 0; i < N; i++) {
    float t0 = i / (float)N, t1 = (i + 1) / (float)N;
    vec4 c0 = glm::clamp(c.eval(t0), 0.0f, 1.0f), c1 = glm::clamp(c.eval(t1), 0.0f, 1.0f);
    dl->AddRectFilledMultiColor(ImVec2(a.x + t0 * size.x, a.y), ImVec2(a.x + t1 * size.x, b.y - 8),
                                ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x, c0.y, c0.z, 1)), ImGui::ColorConvertFloat4ToU32(ImVec4(c1.x, c1.y, c1.z, 1)),
                                ImGui::ColorConvertFloat4ToU32(ImVec4(c1.x, c1.y, c1.z, 1)), ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x, c0.y, c0.z, 1)));
  }
  bool changed = false;
  static int pick = -1;
  ImVec2 mp = ImGui::GetIO().MousePos;
  int hover = -1;
  for (int i = 0; i < (int)c.keys.size(); i++) {
    float x = a.x + c.keys[i].t * size.x;
    bool h = std::abs(mp.x - x) < 6 && mp.y > a.y && mp.y < b.y + 2;
    if (h) hover = i;
    dl->AddTriangleFilled(ImVec2(x, b.y - 9), ImVec2(x - 5, b.y), ImVec2(x + 5, b.y), h ? IM_COL32(255, 255, 255, 255) : IM_COL32(200, 200, 200, 255));
  }
  if (ImGui::IsItemClicked(0)) {
    if (hover >= 0) {
      pick = hover;
      ImGui::OpenPopup("pickcol");
    } else if ((int)c.keys.size() < VFX_CURVE_KEYS) {
      editorPushUndo("colour key");
      float t = std::clamp((mp.x - a.x) / size.x, 0.0f, 1.0f);
      vec4 v = c.eval(t);
      c.keys.push_back({t, vec4(vec3(v), 1)});
      std::sort(c.keys.begin(), c.keys.end(), [](auto& x, auto& y) { return x.t < y.t; });
      changed = true;
    }
  }
  if (hover >= 0 && ImGui::IsMouseClicked(1) && c.keys.size() > 1) {
    editorPushUndo("colour key");
    c.keys.erase(c.keys.begin() + hover);
    changed = true;
  }
  if (ImGui::BeginPopup("pickcol")) {
    if (pick >= 0 && pick < (int)c.keys.size()) {
      if (ImGui::IsWindowAppearing()) editorPushUndo("colour key");
      changed |= ImGui::ColorPicker3("##c", &c.keys[pick].v.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
      changed |= ImGui::SliderFloat("time", &c.keys[pick].t, 0, 1);
    }
    ImGui::EndPopup();
  } else if (pick >= 0) {
    std::sort(c.keys.begin(), c.keys.end(), [](auto& x, auto& y) { return x.t < y.t; });
    pick = -1;
  }
  ImGui::PopID();
  return changed;
}

// ---- panels ---------------------------------------------------------------------------------------------------------
static void timingsLine() {
  auto& g = vfxG();
  ImGui::Text("GPU ms  sim %.3f  particles %.3f  clouds %.3f  rain/snow %.3f  roof map %.3f  decals %.3f  surfaces %.3f", g.tSim.ms, g.tParticles.ms,
              g.tClouds.ms, g.tWeather.ms, g.tOcclusion.ms, g.tDecals.ms, g.tSurface.ms);
  ImGui::TextDisabled("(best of the last 64: sim %.3f  particles %.3f  clouds %.3f  rain/snow %.3f  decals %.3f  surfaces %.3f)", g.tSim.minMs,
                      g.tParticles.minMs, g.tClouds.minMs, g.tWeather.minMs, g.tDecals.minMs, g.tSurface.minMs);
}

static int focusPanel = 0;   // vfx.panel: 1 Particles, 2 Weather & Clouds to the front
static void bringToFront(int which) {
  if (focusPanel != which) return;
  focusPanel = 0;
  ImGui::SetWindowFocus();
  ImGui::SetWindowPos(ImVec2(320, 70));
  ImGui::SetWindowSize(ImVec2(620, 760));
}

static void panelParticles() {
  auto& g = vfxG();
  bringToFront(1);
  Engine& en = engine();
  Scene& sc = en.scene;
  ParticleStats ps = particlesStats();
  ImGui::Text("%d particles alive of %d  |  %d emitters, %d slots  |  %d decals", ps.alive, ps.capacity, ps.emitters, ps.slots, decalsCount());
  timingsLine();
  ImGui::Checkbox("Simulate while editing", &g.simulateInEditor);
  ImGui::SameLine();
  ImGui::Checkbox("Pause", &g.paused);
  ImGui::SameLine();
  if (ImGui::Button("Clear all")) particlesClearAll();
  if (ImGui::CollapsingHeader("Presets", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextDisabled("click: spawn where the camera looks");
    int i = 0;
    for (auto& n : vfxPresetNames()) {
      if (i++ % 4) ImGui::SameLine();
      if (ImGui::Button(n.c_str(), ImVec2(110, 0))) runCommand("vfx.spawn \"" + n + "\"");
    }
    for (auto& n : userPresets()) {
      if (i++ % 4) ImGui::SameLine();
      if (ImGui::Button((n + " *").c_str(), ImVec2(110, 0))) runCommand("vfx.spawn \"" + n + "\"");
    }
  }
  Entity* e = sc.get(editorSelection());
  ParticleEmitter* pe = e ? e->get<ParticleEmitter>() : nullptr;
  if (!pe) {
    ImGui::Separator();
    ImGui::TextDisabled("Select an entity with a ParticleEmitter to edit its curves.");
    if (e && ImGui::Button("Add ParticleEmitter to selection")) {
      editorPushUndo("add emitter");
      sc.add<ParticleEmitter>(e);
    }
    return;
  }
  ImGui::Separator();
  ImGui::Text("%s  (slot %d, t %.1f s%s)", e->name.c_str(), pe->slot, pe->time, pe->finished ? ", finished" : "");
  if (ImGui::Button("Restart")) pe->restart();
  ImGui::SameLine();
  if (ImGui::Button("Burst 100")) vfxBurst(e->id, 100);
  ImGui::SameLine();
  static int presetIdx = 0, partIdx = 0;
  auto names = vfxPresetNames();
  ImGui::SetNextItemWidth(130);
  if (ImGui::BeginCombo("##preset", names[std::clamp(presetIdx, 0, (int)names.size() - 1)].c_str())) {
    for (int k = 0; k < (int)names.size(); k++)
      if (ImGui::Selectable(names[k].c_str(), k == presetIdx)) presetIdx = k, partIdx = 0;
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  json pj = presetJson(names[presetIdx]);
  int parts = pj.is_null() ? 1 : (int)pj["parts"].size();
  if (parts > 1) {
    ImGui::SetNextItemWidth(70);
    ImGui::SliderInt("part", &partIdx, 0, parts - 1);
    ImGui::SameLine();
  }
  if (ImGui::Button("Apply preset")) {
    editorPushUndo("apply preset");
    vfxApplyPreset(*pe, names[presetIdx], std::clamp(partIdx, 0, parts - 1));
  }
  bool ch = false;
  static float sizeRange = 2;   // the size graph's top: grows to fit the keys (and shrinks back when they come down)
  float top = 1;
  for (auto& kk : pe->sizeCurve.keys) top = std::max(top, kk.v.x);
  if (!ImGui::IsMouseDown(0)) sizeRange = std::max(2.0f, std::ceil(top * 1.25f));
  ch |= scalarCurveEdit("Size over life (x start size)", pe->sizeCurve, sizeRange);
  ch |= scalarCurveEdit("Alpha over life", pe->alphaCurve, 1.0f);
  ch |= colorCurveEdit(pe->colorCurve);
  if (ch) pe->curveVersion++;
  static std::string saveName = "my_effect";
  ImGui::SetNextItemWidth(160);
  ImGui::InputText("##savename", &saveName);
  ImGui::SameLine();
  if (ImGui::Button("Save as preset") && !paths::project().empty()) {
    json j{{"oneShot", pe->autoDestroy}, {"parts", json::array()}};
    // the selected entity's emitter, or every emitter under it
    std::vector<Entity*> ems;
    if (pe) ems.push_back(e);
    for (u32 k : e->children)
      if (Entity* c = sc.get(k); c && c->get<ParticleEmitter>()) ems.push_back(c);
    for (Entity* x : ems) j["parts"].push_back(emitterToJson(*x->get<ParticleEmitter>()));
    if (saveJson(userPresetFile(saveName), j)) KLOG("vfx: preset saved: %s", userPresetFile(saveName).c_str());
  }
  ImGui::TextDisabled("Every other setting is in the Inspector (ParticleEmitter).");
}

static void panelWeather() {
  Engine& en = engine();
  bringToFront(2);
  const WeatherState& w = weatherState();
  const char* tn[] = {"clear", "rain", "snow", "storm", "dust"};
  ImGui::Text("here: %s %.2f  (rain %.2f snow %.2f dust %.2f storm %.2f)  wind %.1f m/s", tn[(int)w.type], w.intensity, w.rain, w.snow, w.dust,
              w.storm, glm::length(w.wind));
  ImGui::Text("ground: wet %.2f  snow cover %.2f%s", w.wetness, w.snowCover, w.flash > 0 ? "  LIGHTNING" : "");
  timingsLine();
  Entity* we = worldEntity();
  if (!we) {
    ImGui::TextDisabled("no planet or flat world here");
    return;
  }
  ImGui::Text("world: %s", we->name.c_str());
  for (int i = 0; i < 5; i++) {
    if (i) ImGui::SameLine();
    if (ImGui::Button(tn[i])) runCommand(strf("vfx.weather %s", tn[i]));
  }
  Scene& sc = en.scene;
  if (Weather* wc = we->get<Weather>()) {
    float pre = wc->intensity;
    if (ImGui::SliderFloat("intensity", &wc->intensity, 0, 1)) (void)pre;
    ImGui::SliderFloat("wind m/s", &wc->windSpeed, 0, 40);
    float hd = (float)glm::degrees(wc->windHeading);
    if (ImGui::SliderFloat("wind heading", &hd, 0, 360, "%.0f deg")) wc->windHeading = glm::radians((double)hd);
  }
  ImGui::Separator();
  Clouds* c = we->get<Clouds>();
  if (!c) {
    if (ImGui::Button("Add clouds to this world")) {
      editorPushUndo("clouds");
      sc.add<Clouds>(we);
    }
    return;
  }
  ImGui::SliderFloat("coverage", &c->coverage, 0, 1);
  ImGui::SliderFloat("density", &c->density, 0, 3);
  ImGui::SliderFloat("altitude m", &c->altitude, 0, std::max(5000.0f, c->altitude * 2), "%.0f");
  ImGui::SliderFloat("thickness m", &c->thickness, 1, std::max(4000.0f, c->thickness * 2), "%.0f");
  ImGui::SliderFloat("scale m", &c->scale, 10, std::max(20000.0f, c->scale * 2), "%.0f", ImGuiSliderFlags_Logarithmic);
  ImGui::SliderFloat("detail", &c->detail, 0, 1);
  ImGui::SliderFloat("cloud wind m/s", &c->windSpeed, 0, 60);
  const char* q[] = {"Low", "Medium", "High"};
  int qi = (int)c->quality;
  if (ImGui::Combo("quality", &qi, q, 3)) c->quality = (CloudQuality)qi;
  ImGui::Checkbox("shadows", &c->shadows);
}

// ---- commands -------------------------------------------------------------------------------------------------------
static WeatherType weatherType(const std::string& s) {
  if (s == "rain") return WeatherType::Rain;
  if (s == "snow") return WeatherType::Snow;
  if (s == "storm") return WeatherType::Storm;
  if (s == "dust") return WeatherType::Dust;
  return WeatherType::Clear;
}

static void registerCommands() {
  registerCommand("vfx.spawn", "vfx.spawn <preset> [x y z]: a particle effect where the camera looks (or at x y z in the planet's frame); "
                               "vfx.presets lists them", [](auto& a) {
    if (a.size() < 2) return fail("vfx.spawn <preset> [x y z]");
    Engine& en = engine();
    Scene& sc = en.scene;
    dvec3 pos;
    if (a.size() >= 5 && isNum(a[2]) && isNum(a[3]) && isNum(a[4])) {
      u32 planet = en.focusPlanet();
      if (planet && glm::distance(sc.world(planet).pos, activeCamera().pos) > 20000) planet = 0;
      pos = sc.world(planet).toWorld(dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4])));
    } else pos = lookPoint();
    editorPushUndo("vfx spawn");
    u32 id = vfxSpawn(a[1], pos);
    if (!id) id = spawnUserPreset(a[1], pos);
    if (!id) return fail("no preset '" + a[1] + "' (vfx.presets)");
    editorSelection() = id;
    return json{{"id", id}, {"preset", a[1]}};
  });
  registerCommand("vfx.presets", "the particle presets (built-in and the project's data/vfx/*.json)", [](auto&) {
    json r = json::array();
    for (auto& n : vfxPresetNames()) {
      json p = presetJson(n);
      r.push_back({{"name", n}, {"help", p["help"]}, {"oneShot", p["oneShot"]}, {"parts", p["parts"].size()}});
    }
    for (auto& n : userPresets()) r.push_back({{"name", n}, {"user", true}});
    return r;
  });
  registerCommand("vfx.preset.json", "vfx.preset.json <preset>: every field and curve of a preset (to copy into a project preset)", [](auto& a) {
    if (a.size() < 2) return fail("vfx.preset.json <preset>");
    json j = presetJson(a[1]);
    return j.is_null() ? fail("no preset " + a[1]) : j;
  });
  registerCommand("vfx.emitter", "vfx.emitter <entity> <preset> [part]: give an entity a ParticleEmitter set up as a preset", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("vfx.emitter <entity> <preset> [part]");
    editorPushUndo("emitter preset");
    auto* pe = engine().scene.add<ParticleEmitter>(e);
    if (!vfxApplyPreset(*pe, a[2], a.size() > 3 ? std::stoi(a[3]) : 0)) return fail("no preset/part " + a[2]);
    return json{{"id", e->id}};
  });
  registerCommand("vfx.burst", "vfx.burst <entity> [count]: extra particles now from its emitters (and its children's)", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("vfx.burst <entity> [count]");
    vfxBurst(e->id, a.size() > 2 ? std::stoi(a[2]) : 50);
    return json("ok");
  });
  registerCommand("vfx.curve", "vfx.curve <entity> <size|alpha|color> <t v ...> (color: t r g b ...): set an emitter's curve", [](auto& a) {
    Entity* e = a.size() > 3 ? entityArg(a[1]) : nullptr;
    ParticleEmitter* pe = e ? e->get<ParticleEmitter>() : nullptr;
    if (!pe) return fail("vfx.curve <entity> <size|alpha|color> <t v ...>");
    bool col = a[2] == "color" || a[2] == "colour";
    VfxCurve* c = a[2] == "size" ? &pe->sizeCurve : a[2] == "alpha" ? &pe->alphaCurve : col ? &pe->colorCurve : nullptr;
    if (!c) return fail("curve: size, alpha or color");
    int stride = col ? 4 : 2;
    std::vector<double> v;
    for (size_t i = 3; i < a.size(); i++) v.push_back(std::stod(a[i]));
    if (v.size() < (size_t)stride || v.size() % stride) return fail(col ? "color keys: t r g b ..." : "keys: t v ...");
    editorPushUndo("curve");
    c->keys.clear();
    for (size_t i = 0; i + stride <= v.size() && c->keys.size() < VFX_CURVE_KEYS; i += stride)
      c->keys.push_back({(float)v[i], col ? vec4((float)v[i + 1], (float)v[i + 2], (float)v[i + 3], 1) : vec4((float)v[i + 1], 0, 0, 1)});
    std::sort(c->keys.begin(), c->keys.end(), [](auto& x, auto& y) { return x.t < y.t; });
    pe->curveVersion++;
    return c->toJson();
  });
  registerCommand("vfx.decal", "vfx.decal [texture] [size m] [lit|multiply|emissive] [life s] [r g b]: a throw-away decal where the camera "
                               "looks (scorch blood paint dirt crack bullet, or an image path)", [](auto& a) {
    std::string tex = a.size() > 1 ? a[1] : "scorch";
    float size = a.size() > 2 ? std::stof(a[2]) : 2.0f;
    DecalMode mode = a.size() > 3 ? (a[3] == "multiply" ? DecalMode::Multiply : a[3] == "emissive" ? DecalMode::Emissive : DecalMode::Lit) : DecalMode::Lit;
    float life = a.size() > 4 ? std::stof(a[4]) : 120.0f;
    dvec3 n;
    dvec3 p = lookPoint(&n);
    vec4 col(1);
    if (a.size() > 7) col = vec4(std::stof(a[5]), std::stof(a[6]), std::stof(a[7]), 1);
    vfxSpawnDecal(p, n, tex, size, col, life, mode, (float)(nowSeconds() * 1.7));
    return json{{"pos", {p.x, p.y, p.z}}, {"normal", {n.x, n.y, n.z}}};
  });
  registerCommand("vfx.decal.entity", "vfx.decal.entity [texture] [size m]: a Decal entity (saved with the scene) where the camera looks", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 n;
    dvec3 p = lookPoint(&n);
    u32 frame = sc.planetAt(p);
    WorldXf fx = sc.world(frame);
    editorPushUndo("decal");
    Entity* e = sc.create("Decal", frame);
    dvec3 ref = std::abs(n.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
    dvec3 x = glm::normalize(glm::cross(n, ref)), z = glm::cross(x, n);
    e->pos = fx.toLocal(p);
    e->rot = glm::normalize(glm::inverse(fx.rot) * glm::quat_cast(dmat3(x, n, z)));
    auto* d = sc.add<Decal>(e);
    if (a.size() > 1) d->texture = a[1];
    float s = a.size() > 2 ? std::stof(a[2]) : 2.0f;
    d->size = vec3(s, std::max(1.0f, s * 0.5f), s);
    editorSelection() = e->id;
    return json{{"id", e->id}};
  });
  registerCommand("vfx.decals.clear", "remove every throw-away decal", [](auto&) {
    vfxClearDecals();
    return json("ok");
  });
  registerCommand("vfx.weather", "vfx.weather <clear|rain|snow|storm|dust> [intensity] [wind m/s] [heading deg] [now]: the weather of "
                                 "the world the camera is on ('now': wet ground / snow cover at once)", [](auto& a) {
    if (a.size() < 2) return fail("vfx.weather <clear|rain|snow|storm|dust> [intensity] [wind] [heading] [now]");
    Entity* we = worldEntity();
    if (!we) return fail("no world here");
    editorPushUndo("weather");
    Weather* w = engine().scene.add<Weather>(we);
    w->type = weatherType(a[1]);
    std::vector<double> nums;
    bool now = false;
    for (size_t i = 2; i < a.size(); i++) {
      if (a[i] == "now") now = true;
      else if (isNum(a[i])) nums.push_back(std::stod(a[i]));
    }
    if (nums.size() > 0) w->intensity = (float)std::clamp(nums[0], 0.0, 1.0);
    if (nums.size() > 1) w->windSpeed = (float)nums[1];
    if (nums.size() > 2) w->windHeading = glm::radians(nums[2]);
    if (now) {
      weatherUpdate(0);
      auto& st = const_cast<WeatherState&>(weatherState());
      st.wetness = w->type == WeatherType::Rain || w->type == WeatherType::Storm ? std::min(1.0f, 0.35f + w->intensity) : 0.0f;
      st.snowCover = w->type == WeatherType::Snow ? std::min(1.0f, 0.25f + w->intensity) : 0.0f;
    }
    return json{{"entity", we->id}, {"type", a[1]}, {"intensity", w->intensity}};
  });
  registerCommand("vfx.clouds", "vfx.clouds [coverage] [density] [altitude m] [thickness m] [low|medium|high] | off: clouds over the world "
                                "the camera is on", [](auto& a) {
    Entity* we = worldEntity();
    if (!we) return fail("no world here");
    Scene& sc = engine().scene;
    editorPushUndo("clouds");
    if (a.size() > 1 && a[1] == "off") {
      if (Clouds* c = we->get<Clouds>()) sc.removeComponent(we, c);
      return json("off");
    }
    Clouds* c = sc.add<Clouds>(we);
    std::vector<double> nums;
    for (size_t i = 1; i < a.size(); i++) {
      if (isNum(a[i])) nums.push_back(std::stod(a[i]));
      else if (a[i] == "low") c->quality = CloudQuality::Low;
      else if (a[i] == "medium") c->quality = CloudQuality::Medium;
      else if (a[i] == "high") c->quality = CloudQuality::High;
    }
    if (nums.size() > 0) c->coverage = (float)nums[0];
    if (nums.size() > 1) c->density = (float)nums[1];
    if (nums.size() > 2) c->altitude = (float)nums[2];
    if (nums.size() > 3) c->thickness = (float)nums[3];
    return json{{"entity", we->id}, {"coverage", c->coverage}, {"altitude", c->altitude}, {"thickness", c->thickness}, {"scale", c->scale}};
  });
  registerCommand("vfx.stats", "particles alive, emitters, decals, weather here, GPU ms of each VFX stage", [](auto&) {
    auto& g = vfxG();
    ParticleStats ps = particlesStats();
    const WeatherState& w = weatherState();
    return json{{"particles", ps.alive}, {"capacity", ps.capacity}, {"emitters", ps.emitters}, {"slots", ps.slots}, {"spawned", ps.spawnedLastFrame},
                {"collisions", ps.collisions}, {"subEmitted", ps.subMade},
                {"decals", decalsCount()},
                {"weather", {{"rain", w.rain}, {"snow", w.snow}, {"dust", w.dust}, {"storm", w.storm}, {"wet", w.wetness}, {"snowCover", w.snowCover},
                             {"wind", glm::length(w.wind)}, {"flash", w.flash}}},
                {"gpuMs", {{"sim", g.tSim.ms}, {"particles", g.tParticles.ms}, {"clouds", g.tClouds.ms}, {"weather", g.tWeather.ms},
                           {"roofMap", g.tOcclusion.ms}, {"decals", g.tDecals.ms}, {"surfaces", g.tSurface.ms}, {"depthCopy", g.tCopy.ms},
                           {"trails", g.tTrails.ms}}},
                {"gpuMinMs", {{"sim", g.tSim.minMs}, {"particles", g.tParticles.minMs}, {"clouds", g.tClouds.minMs}, {"weather", g.tWeather.minMs},
                              {"roofMap", g.tOcclusion.minMs}, {"decals", g.tDecals.minMs}, {"surfaces", g.tSurface.minMs}, {"depthCopy", g.tCopy.minMs},
                              {"trails", g.tTrails.minMs}}},
                {"cpuMs", {{"update", g.cpuUpdateMs}, {"afterOpaque", g.cpuOpaqueMs}, {"sim", g.cpuSimMs}, {"afterPost", g.cpuPostMs}}},
                {"frameGpuMs", renderer().stats.gpuMs}};
  });
  registerCommand("vfx.stress", "vfx.stress <particles> [life s]: an emitter keeping about that many particles alive where the camera looks", [](auto& a) {
    if (a.size() < 2) return fail("vfx.stress <count> [life]");
    double n = std::clamp(std::stod(a[1]), 1.0, 2.0e6);
    float life = a.size() > 2 ? std::stof(a[2]) : 4.0f;
    Scene& sc = engine().scene;
    dvec3 p = lookPoint(nullptr, 20);
    u32 frame = sc.planetAt(p);
    WorldXf fx = sc.world(frame);
    editorPushUndo("vfx stress");
    Entity* e = sc.create("VFX stress", frame);
    e->pos = fx.toLocal(p + vfxUpAt(sc, p, frame) * 3.0);
    dvec3 up = vfxUpAt(sc, p, frame);
    dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
    dvec3 x = glm::normalize(glm::cross(up, ref)), z = glm::cross(x, up);
    e->rot = glm::normalize(glm::inverse(fx.rot) * glm::quat_cast(dmat3(x, up, z)));
    auto* pe = sc.add<ParticleEmitter>(e);
    pe->shape = EmitShape::Sphere;
    pe->radius = 2;
    pe->rate = (float)(n / life);
    pe->maxParticles = (int)n + 1;
    pe->lifeMin = pe->lifeMax = life;
    pe->speedMin = 1, pe->speedMax = 4;
    pe->spread = 1;
    pe->sizeMin = 0.03f, pe->sizeMax = 0.06f;
    pe->turbulence = 3;
    pe->blend = ParticleBlend::Additive;
    pe->intensity = 2;
    pe->texture = "soft";
    pe->colorA = vec3(0.3f, 0.6f, 1), pe->colorB = vec3(1, 0.5f, 0.2f);
    pe->curveVersion++;
    editorSelection() = e->id;
    return json{{"id", e->id}, {"rate", pe->rate}};
  });
  registerCommand("vfx.trail.test", "vfx.trail.test: an entity that flies circles where the camera looks, with a Trail (and sparks)", [](auto& a) {
    Scene& sc = engine().scene;
    dvec3 p = lookPoint(nullptr, 12);
    u32 frame = sc.planetAt(p);
    WorldXf fx = sc.world(frame);
    dvec3 up = vfxUpAt(sc, p, frame);
    editorPushUndo("trail test");
    Entity* pivot = sc.create("Trail test", frame);
    pivot->pos = fx.toLocal(p + up * 2.0);
    dvec3 ref = std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
    dvec3 x = glm::normalize(glm::cross(up, ref)), z = glm::cross(x, up);
    pivot->rot = glm::normalize(glm::inverse(fx.rot) * glm::quat_cast(dmat3(x, up, z)));
    Entity* e = sc.create("Trail mover", pivot->id);
    e->pos = dvec3(2.5, 0, 0);
    auto* t = sc.add<Trail>(e);
    t->width = 0.25f, t->lifetime = 1.2f;
    t->colorStart = vec3(0.4f, 0.8f, 1), t->colorEnd = vec3(0.6f, 0.3f, 1);
    return json{{"pivot", pivot->id}, {"mover", e->id}};
  });
  registerCommand("vfx.clear", "kill every particle now", [](auto&) {
    particlesClearAll();
    return json("ok");
  });
  registerCommand("vfx.enable", "vfx.enable <0|1>: every VFX pass off/on (to compare frame times)", [](auto& a) {
    if (a.size() > 1) vfxG().enabled = a[1] != "0" && a[1] != "off" && a[1] != "false";
    return json{{"enabled", vfxG().enabled}};
  });
  registerCommand("vfx.panel", "vfx.panel <particles|weather>: bring that editor panel to the front", [](auto& a) {
    focusPanel = a.size() > 1 && a[1] == "weather" ? 2 : 1;
    return json("ok");
  });
  registerCommand("vfx.textures", "the built-in VFX texture names (particles and decals)", [](auto&) { return json(vfxTextureNames()); });
}

// the selected Decal's box and the selected emitter's shape, drawn in the editor (debug lines show this frame)
static void drawGizmos() {
  Engine& en = engine();
  if (en.mode != Mode::Editor || en.playing()) return;
  Scene& sc = en.scene;
  Entity* e = sc.get(editorSelection());
  if (!e) return;
  WorldXf xf = sc.world(e);
  Renderer& r = renderer();
  if (Decal* d = e->get<Decal>()) {
    vec3 h = d->size * e->scale * 0.5f;
    r.box(xf.pos, xf.rot, h, vec4(1.0f, 0.55f, 0.2f, 0.9f));
    r.line(xf.pos, xf.pos - xf.rot * dvec3(0, h.y * 1.4, 0), vec4(1.0f, 0.55f, 0.2f, 0.9f));   // projects this way
  }
  if (ParticleEmitter* pe = e->get<ParticleEmitter>()) {
    vec4 c(0.4f, 0.85f, 1.0f, 0.8f);
    dvec3 up = xf.rot * dvec3(0, 1, 0), right = xf.rot * dvec3(1, 0, 0), fwd = xf.rot * dvec3(0, 0, 1);
    double s = std::max({e->scale.x, e->scale.y, e->scale.z});
    double rad = pe->radius * s;
    switch (pe->shape) {
      case EmitShape::Sphere:
      case EmitShape::Hemisphere:
        r.circle(xf.pos, up, rad, c);
        r.circle(xf.pos, right, rad, c);
        r.circle(xf.pos, fwd, rad, c);
        break;
      case EmitShape::Cone: {
        double len = std::max(1.0, rad * 3), top = rad + len * std::tan(std::clamp((double)pe->coneAngle, 0.0, 1.5));
        r.circle(xf.pos, up, rad, c);
        r.circle(xf.pos + up * len, up, top, c);
        for (dvec3 d : {right, -right, fwd, -fwd}) r.line(xf.pos + d * rad, xf.pos + up * len + d * top, c);
        break;
      }
      case EmitShape::Box: r.box(xf.pos, xf.rot, pe->boxSize * e->scale, c); break;
      case EmitShape::Circle: r.circle(xf.pos, up, rad, c); break;
      default: r.line(xf.pos, xf.pos + up * std::max(0.5, rad * 2), c); break;
    }
  }
}

void vfxEditorRegister() {
  registerCommands();
  engine().addUpdateHook([](double) { drawGizmos(); });
  editorAddPanel("Particles", panelParticles, "Rendering");
  editorAddPanel("Weather & Clouds", panelWeather, "Rendering");
}

}  // namespace kosmos
