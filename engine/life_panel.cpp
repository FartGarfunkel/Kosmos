// life_panel.cpp: the life subsystem's registration, stats, commands and the "Life" editor panel (life.h).
//  - life.creature <seed> [plan] [spawn]: a creature species (body, size, speeds, temperament, niche); spawn one
//  - life.spawn [count] [seed | herd | predator | flyer | swimmer | roster index] [plan]: creatures where the view looks
//  - life.roster: the species living on the world in view; life.tame <entity>; life.stats
//  - life.preview <flora id | creature seed> [plan] | spin on|off | save <name> | clear: a preview in front of the camera
//  (life.flora, life.climate and life.populate are in life_flora.cpp)
#include <imgui.h>

#include <mutex>

#include "anim.h"
#include "kits.h"
#include "life_internal.h"
#include "nav.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

static LifeStats g_stats;
static std::mutex g_genMu;
LifeStats& lifeStatsMut() { return g_stats; }
void lifeNoteGenerated(bool creature, double ms) {
  std::lock_guard lk(g_genMu);
  double& avg = creature ? g_stats.creatureGenMs : g_stats.floraGenMs;
  int& n = creature ? g_stats.creatureGenerated : g_stats.floraGenerated;
  avg = (avg * n + ms) / (n + 1);
  n++;
}
LifeStats lifeStats() {
  LifeStats s;
  {
    std::lock_guard lk(g_genMu);
    s = g_stats;
  }
  Scene& sc = engine().scene;
  s.plants = 0, s.floraLayers = 0;
  for (auto& [id, e] : sc.entities()) {
    if (e->get<Plant>()) s.plants++;
    if (Scatter* l = e->get<Scatter>(); l && l->kind == ScatterKind::Flora) s.floraLayers++, s.plants += l->instances;
  }
  std::unordered_set<u64> sp;
  for (auto& [id, e] : sc.entities())
    if (Creature* c = e->get<Creature>()) sp.insert(hashCombine(c->species, (u64)c->plan));
  s.species = (int)sp.size();
  return s;
}

// ---- the view -----------------------------------------------------------------------------------------------------------
static const Camera& viewCam() {
  Engine& en = engine();
  if (en.playing() && !en.players.empty()) return en.players[0].cam;
  return en.editorCam;
}
static Entity* viewTerrain(Scene& sc) {
  Engine& en = engine();
  if (en.playing() && !en.players.empty())
    if (Entity* p = sc.get(en.players[0].entity))
      for (Entity* q = sc.get(p->parent); q; q = sc.get(q->parent))
        if (q->get<Terrain>()) return q;
  Entity* t = sc.get(en.focusPlanet());
  if (t && t->get<Terrain>()) return t;
  for (auto& [id, e] : sc.entities())
    if (e->get<Terrain>()) return e.get();
  return nullptr;
}
// the ground where the view looks (terrain-local), at most `maxDist` away; else the ground under the camera
static bool viewGround(Entity* te, dvec3& out, double maxDist = 80) {
  Engine& en = engine();
  Scene& sc = en.scene;
  Terrain* t = te ? te->get<Terrain>() : nullptr;
  if (!t || !t->rt) return false;
  WorldXf fx = sc.world(te);
  const Camera& cam = viewCam();
  dvec3 o, d, hit, n;
  u32 hitE = 0;
  en.pickRay(cam, vec2(0), o, d);
  if (en.raycastWorld(o, d, maxDist, hit, n, hitE, [&](u32 id) { return sc.get(id) && sc.get(id)->get<Creature>(); })) out = t->rt->groundBelow(fx.toLocal(hit));
  else {
    dvec3 cl = fx.toLocal(cam.pos + d * std::min(maxDist * 0.3, 20.0));
    out = t->rt->groundBelow(cl);
  }
  return true;
}

static json speciesJson(const CreatureSpecies& s) {
  return json{{"seed", s.seed},
              {"name", s.name},
              {"plan", bodyPlanName(s.plan)},
              {"model", s.path},
              {"temperament", temperamentName(s.temperament)},
              {"diet", s.herbivore ? "herbivore" : "carnivore"},
              {"nocturnal", s.nocturnal},
              {"height", s.height},
              {"length", s.length},
              {"mass", s.mass},
              {"walkSpeed", s.walkSpeed},
              {"runSpeed", s.runSpeed},
              {"health", s.health},
              {"damage", s.damage},
              {"herd", {s.herdMin, s.herdMax}},
              {"niche", {{"temperature", {s.temp.x, s.temp.y}}, {"moisture", {s.moist.x, s.moist.y}}}},
              {"feet", s.feet},
              {"springs", s.springs},
              {"bones", s.bones}};
}
static int planArg(const std::string& s) {
  for (int i = 0; i < (int)BodyPlan::Count; i++)
    if (s == bodyPlanName((BodyPlan)i)) return i;
  return -1;
}

// ---- the preview --------------------------------------------------------------------------------------------------------
static u32 g_preview = 0;
static bool g_spin = true;
static std::string g_previewWhat;
static u32 makePreview(const std::string& what, int plan, std::string* err) {
  Engine& en = engine();
  Scene& sc = en.scene;
  Entity* te = viewTerrain(sc);
  dvec3 g;
  if (!te || !viewGround(te, g, 25)) {
    if (err) *err = "no terrain in view";
    return 0;
  }
  if (g_preview && sc.get(g_preview)) sc.destroy(g_preview);
  g_preview = 0;
  FloraForm form;
  u64 seed;
  Terrain* t = te->get<Terrain>();
  if (lifeFloraParse(what, form, seed)) {
    FloraSpecies s = lifeFloraSpecies(what, lifeClimate(t->p));
    Entity* e = sc.create(s.name + " (" + floraFormName(s.form) + ")", te->id);
    e->pos = g;
    dvec3 up = t->rt->upAt(g);
    e->rot = dquat(glm::rotation(dvec3(0, 1, 0), up));
    sc.add<Plant>(e)->species = s.id;
    g_preview = e->id;
  } else {
    seed = std::all_of(what.begin(), what.end(), ::isdigit) && !what.empty() ? std::stoull(what) : hashString(what);
    u32 id = lifeSpawnCreature(sc, te->id, g, seed, plan, 1, 0);
    if (!id) {
      if (err) *err = "could not place it";
      return 0;
    }
    g_preview = id;
  }
  g_previewWhat = what;
  if (Entity* e = sc.get(g_preview)) e->name += " [preview]";
  return g_preview;
}

// ---- the panel ----------------------------------------------------------------------------------------------------------
static void lifePanel() {
  Engine& en = engine();
  Scene& sc = en.scene;
  static int kind = 1, form = 0, plan = -1;
  static u64 seed = 1;
  ImGui::TextDisabled("Preview a species");
  ImGui::RadioButton("Plant", &kind, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Creature", &kind, 1);
  if (kind == 0) {
    static const char* forms[] = {"tree", "conifer", "palm", "bush", "cactus", "succulent", "alien", "grass", "flower", "fern", "mushroom", "crystal"};
    ImGui::Combo("form", &form, forms, IM_ARRAYSIZE(forms));
  } else {
    static const char* plans[] = {"(from seed)", "biped", "quadruped", "hexapod", "serpent", "flyer", "swimmer"};
    int pi = plan + 1;
    if (ImGui::Combo("plan", &pi, plans, IM_ARRAYSIZE(plans))) plan = pi - 1;
  }
  ImGui::InputScalar("seed", ImGuiDataType_U64, &seed);
  bool show = false;
  if (ImGui::Button("Random")) seed = hash64((u64)(nowSeconds() * 1e6)) % 1000000, show = true;
  ImGui::SameLine();
  if (ImGui::Button("Previous")) seed = seed > 1 ? seed - 1 : 1, show = true;
  ImGui::SameLine();
  if (ImGui::Button("Next")) seed++, show = true;
  ImGui::SameLine();
  if (ImGui::Button("Show")) show = true;
  if (show) {
    std::string what = kind == 0 ? lifeFloraId((FloraForm)form, seed) : std::to_string(seed);
    std::string err;
    if (!makePreview(what, kind == 0 ? -1 : plan, &err)) editorToast(err, 2);
  }
  ImGui::Checkbox("spin", &g_spin);
  Entity* pe = sc.get(g_preview);
  if (pe) {
    ImGui::SameLine();
    if (ImGui::Button("Save as prefab")) {
      std::string name = pe->name.substr(0, pe->name.find(" [preview]"));
      for (char& ch : name)
        if (!std::isalnum((unsigned char)ch)) ch = '_';
      if (savePrefab(pe->id, name)) editorToast("prefab " + name + " saved", 1);
      else editorToast("could not save the prefab", 3);
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove")) sc.destroy(g_preview), g_preview = 0, pe = nullptr;
  }
  if (pe) {
    if (Creature* c = pe->get<Creature>()) {
      CreatureSpecies s = lifeCreatureSpecies(c->species, c->plan);
      ImGui::Text("%s: %s %s, %s, %.2f m tall, %.1f m long, %.0f kg", s.name.c_str(), s.herbivore ? "herbivore" : "carnivore", bodyPlanName(s.plan),
                  temperamentName(s.temperament), s.height, s.length, s.mass);
      if (MeshRenderer* mr = pe->get<MeshRenderer>(); mr && mr->ref && mr->ref->ready())
        ImGui::Text("%d bones, %u triangles, %zu clips", s.bones, mr->ref->triangleCount, mr->ref->clips.size());
      ImGui::Text("walk %.1f m/s, run %.1f m/s, herd %d-%d%s", s.walkSpeed, s.runSpeed, s.herdMin, s.herdMax, s.nocturnal ? ", nocturnal" : "");
      static const char* clips[] = {"Idle", "Move", "Eat", "Attack", "Hurt", "Die"};
      for (int i = 0; i < 6; i++) {
        if (i) ImGui::SameLine();
        if (ImGui::SmallButton(clips[i])) animPlay(pe->id, clips[i], 0.2f);
      }
    } else if (Plant* p = pe->get<Plant>()) {
      Terrain* t = nullptr;
      for (Entity* q = sc.get(pe->parent); q && !t; q = sc.get(q->parent)) t = q->get<Terrain>();
      FloraSpecies s = lifeFloraSpecies(p->species, t ? lifeClimate(t->p) : Climate{});
      ImGui::Text("%s (%s): %.1f m, niche temperature %.2f, moisture %.2f", s.name.c_str(), floraFormName(s.form), s.height, s.temp.x, s.moist.x);
    }
  }
  ImGui::Separator();
  Entity* te = viewTerrain(sc);
  if (te && te->get<Terrain>() && te->get<Terrain>()->rt) {
    Terrain* t = te->get<Terrain>();
    Climate c = lifeClimateOf(sc, te->id);
    ImGui::TextDisabled("World: %s", te->name.c_str());
    ImGui::Text("temperature %.2f, moisture %.2f, alien %.2f, life %.2f, gravity %.1f", c.temperature, c.moisture, c.alien, c.life, c.gravity);
    dvec3 g;
    if (viewGround(te, g)) {
      BiomeSample b = lifeBiomeAt(t->rt->gen(), c, g);
      ImGui::Text("biome in view: %s (%.2f, %.2f), altitude %.0f m", lifeBiomeName(b), b.temperature, b.moisture, b.altitude);
    }
    if (ImGui::Button("Populate flora")) runCommand("life.populate flora");
    ImGui::SameLine();
    if (ImGui::Button("Add fauna")) runCommand("life.populate fauna");
    if (Fauna* f = te->get<Fauna>()) {
      ImGui::Text("fauna: %d creatures in %d cells (%.2f ms), %zu killed", f->alive, f->cells, f->spawnMs, f->killed.size());
      if (ImGui::TreeNode("Roster")) {
        for (u64 s : lifeFaunaRoster(c, f->seed, std::clamp(f->species, 1, 24))) {
          CreatureSpecies sp = lifeCreatureSpecies(s);
          ImGui::PushID((int)(s % 100000000));
          if (ImGui::SmallButton("spawn")) runCommand(strf("life.spawn %d %llu", std::max(1, sp.herdMin), (unsigned long long)s));
          ImGui::SameLine();
          ImGui::Text("%s: %s %s", sp.name.c_str(), bodyPlanName(sp.plan), temperamentName(sp.temperament));
          ImGui::PopID();
        }
        ImGui::TreePop();
      }
    }
  }
  ImGui::Separator();
  LifeStats st = lifeStats();
  AnimStats as = animStats();
  ImGui::Text("%d creatures (%d species), %d plants in %d flora layers", st.creatures, st.species, st.plants, st.floraLayers);
  ImGui::Text("frame: creatures %.2f ms, pose layer %.2f ms (all threads), spawning %.2f ms; anim %.2f ms", st.creatureMs, st.springMs, st.faunaMs, as.totalMs);
  ImGui::Text("generation: plant %.2f ms (%d), creature %.1f ms (%d)", st.floraGenMs, st.floraGenerated, st.creatureGenMs, st.creatureGenerated);
}

// ---- registration -------------------------------------------------------------------------------------------------------
void registerLife() {
  lifeRegisterFlora();
  lifeRegisterCreatures();
  lifeRegisterAnim();
  lifeRegisterFauna();
  lifeRegisterPanel();
}

void lifeRegisterPanel() {
  editorAddPanel("Life", lifePanel, "Content");
  engine().addUpdateHook([](double dt) {   // the preview turns slowly
    if (!g_spin || !g_preview) return;
    Scene& sc = engine().scene;
    Entity* e = sc.get(g_preview);
    if (!e) {
      g_preview = 0;
      return;
    }
    if (engine().playing()) return;
    e->rot = glm::normalize(e->rot * glm::angleAxis(dt * 0.5, dvec3(0, 1, 0)));
  });

  registerCommand("life.creature", "life.creature <seed> [plan] [spawn]: a procedural creature species (body plan, size, speeds, temperament, niche); "
                                   "spawn: one where the view looks",
                  [](auto& a) {
                    if (a.size() < 2) return fail("life.creature <seed> [biped|quadruped|hexapod|serpent|flyer|swimmer] [spawn]");
                    u64 seed = std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? std::stoull(a[1]) : hashString(a[1]);
                    int plan = -1;
                    bool spawn = false;
                    for (size_t i = 2; i < a.size(); i++) {
                      if (a[i] == "spawn") spawn = true;
                      else if (planArg(a[i]) >= 0) plan = planArg(a[i]);
                    }
                    BodyPlan p = plan < 0 ? lifeCreaturePlanOf(seed) : (BodyPlan)plan;
                    double t0 = nowSeconds();
                    CreatureSpecies s = lifeCreatureSpecies(seed, p);
                    double ms = (nowSeconds() - t0) * 1000;
                    json j = speciesJson(s);
                    j["speciesMs"] = ms;
                    if (spawn) {
                      Scene& sc = engine().scene;
                      Entity* te = viewTerrain(sc);
                      dvec3 g;
                      if (!te || !viewGround(te, g)) return fail("no terrain in view");
                      if (!engine().playing()) editorPushUndo("life.creature spawn");
                      j["entity"] = lifeSpawnCreature(sc, te->id, g, seed, (int)p, 1, 0);
                    }
                    return j;
                  });
  registerCommand("life.spawn", "life.spawn [count] [seed | herd | predator | skittish | territorial | passive | flyer | swimmer | serpent | roster index] [plan] "
                                "[at x y z]: creatures where the view looks, or at a terrain-local point (more than one: one herd)",
                  [](auto& a) {
                    Engine& en = engine();
                    Scene& sc = en.scene;
                    int n = a.size() > 1 ? std::clamp(std::stoi(a[1]), 1, 500) : 1;
                    Entity* te = viewTerrain(sc);
                    dvec3 g;
                    size_t at = std::find(a.begin(), a.end(), std::string("at")) - a.begin();
                    if (te && at + 3 < a.size()) g = dvec3(std::stod(a[at + 1]), std::stod(a[at + 2]), std::stod(a[at + 3]));   // terrain-local
                    else if (!te || !viewGround(te, g)) return fail("no terrain in view");
                    Climate c = lifeClimateOf(sc, te->id);
                    Fauna* f = te->get<Fauna>();
                    std::vector<u64> roster = lifeFaunaRoster(c, f ? f->seed : 0, f ? std::clamp(f->species, 1, 24) : 10);
                    u64 seed = roster.empty() ? 1 : roster[0];
                    int plan = a.size() > 3 && a[3] != "at" ? planArg(a[3]) : -1;
                    if (a.size() > 2 && a[2] != "at") {
                      const std::string& w = a[2];
                      bool found = false;
                      for (u64 s : roster) {
                        CreatureSpecies sp = lifeCreatureSpecies(s);
                        if (w == temperamentName(sp.temperament) || w == bodyPlanName(sp.plan)) {
                          seed = s, found = true;
                          break;
                        }
                      }
                      if (!found && std::all_of(w.begin(), w.end(), ::isdigit)) {
                        u64 v = std::stoull(w);
                        seed = v < roster.size() ? roster[v] : v;
                      } else if (!found)
                        return fail("no " + w + " in this world's roster (life.roster)");
                    }
                    BodyPlan p = plan < 0 ? lifeCreaturePlanOf(seed) : (BodyPlan)plan;
                    CreatureSpecies s = lifeCreatureSpecies(seed, p);
                    Terrain* t = te->get<Terrain>();
                    if (!en.playing()) editorPushUndo("life.spawn");
                    u64 herd = n > 1 ? hash64((u64)(nowSeconds() * 1e6)) | 1 : 0;
                    Rng r(herd ^ seed);
                    json ids = json::array();
                    dvec3 up = t->rt->upAt(g);
                    dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), e2 = glm::cross(up, e1);
                    for (int i = 0; i < n; i++) {
                      double ang = r.range(0, TAU), d = i ? std::sqrt(r.uniform()) * (2.0 + std::sqrt((double)n) * std::max(1.2f, s.length * 1.2f)) : 0.0;
                      dvec3 q = t->rt->groundBelow(g + (e1 * std::cos(ang) + e2 * std::sin(ang)) * d + up * 3.0);
                      if (p == BodyPlan::Swimmer && t->rt->gen().altitude(q) > t->p.seaLevel - s.height) continue;   // too shallow here
                      if (p == BodyPlan::Flyer) q += t->rt->upAt(q) * (double)(s.cruiseHeight * r.range(0.5, 1.0));
                      if (p == BodyPlan::Swimmer) {
                        double depth = t->p.seaLevel - t->rt->gen().altitude(q);
                        q += t->rt->upAt(q) * std::min(depth * 0.5, depth - s.height * 0.5);
                      }
                      u32 id = lifeSpawnCreature(sc, te->id, q, seed, (int)p, (float)r.range(0.9, 1.1), herd);
                      if (!id) continue;
                      if (Creature* cr = sc.get(id)->get<Creature>()) cr->leader = i == 0 && herd, cr->home = g;
                      ids.push_back(id);
                    }
                    return json{{"species", speciesJson(s)}, {"entities", ids}, {"herd", herd}};
                  });
  registerCommand("life.roster", "life.roster: the creature species living on the world in view", [](auto&) {
    Scene& sc = engine().scene;
    Entity* te = viewTerrain(sc);
    if (!te) return fail("no terrain");
    Fauna* f = te->get<Fauna>();
    Climate c = lifeClimateOf(sc, te->id);
    json out = json::array();
    for (u64 s : lifeFaunaRoster(c, f ? f->seed : 0, f ? std::clamp(f->species, 1, 24) : 10)) out.push_back(speciesJson(lifeCreatureSpecies(s)));
    return json{{"terrain", te->id}, {"roster", out}};
  });
  registerCommand("life.debug", "life.debug <creature entity>: its runtime (motion, steering goal, medium, flags, look, pose layer)", [](auto& a) {
    Entity* e = a.size() > 1 ? kit::entityArg(a[1]) : nullptr;
    Creature* c = e ? e->get<Creature>() : nullptr;
    if (!c || !c->rt) return fail("life.debug <creature entity>");
    CreatureRt& r = *c->rt;
    static const char* steers[] = {"none", "goto", "circle", "land", "hover"};
    return json{{"entity", e->id}, {"species", speciesJson(r.sp)}, {"pos", {e->pos.x, e->pos.y, e->pos.z}}, {"speed", r.speed}, {"turnRate", r.turnRate},
                {"steer", steers[(int)r.steer]}, {"goal", {r.goal.x, r.goal.y, r.goal.z}}, {"goalSpeed", r.goalSpeed}, {"airVel", {r.airVel.x, r.airVel.y, r.airVel.z}},
                {"medium", (int)c->medium}, {"eating", r.eating}, {"resting", r.resting}, {"dead", r.deadSeen}, {"lookWeight", r.lookWeight},
                {"bank", r.bank}, {"lean", r.pose.lean}, {"springChains", r.pose.chains.size()}, {"state", c->state},
                {"avoids", r.avoids}, {"feelClear", r.feelClear}};
  });
  registerCommand("life.ground", "life.ground [on|off]: serpents' bodies follow the ground along their length (default on)", [](auto& a) {
    extern bool g_serpentGround;
    if (a.size() > 1) g_serpentGround = a[1] != "off";
    return json{{"ground", g_serpentGround}};
  });
  registerCommand("life.goto", "life.goto <flyer|swimmer entity> <x y z> [speed m/s]: steer it to a terrain-local point (tests; its Brain may change "
                  "the goal again: ent.set <id> Brain.enabled false)", [](auto& a) {
    Entity* e = a.size() > 4 ? kit::entityArg(a[1]) : nullptr;
    Creature* c = e ? e->get<Creature>() : nullptr;
    if (!c || (c->plan != BodyPlan::Flyer && c->plan != BodyPlan::Swimmer)) return fail("life.goto <flyer|swimmer> <x y z> [speed]");
    CreatureRt& r = lifeCreatureRt(*c);
    r.goal = dvec3(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
    r.steer = CreatureRt::Steer::Goto;
    r.goalSpeed = a.size() > 5 ? std::stof(a[5]) : r.sp.walkSpeed * 3;
    return json{{"entity", e->id}, {"goal", {r.goal.x, r.goal.y, r.goal.z}}, {"speed", r.goalSpeed}};
  });
  registerCommand("life.tame", "life.tame <entity> [owner]: tame a creature (it follows its owner, default player 1, and is kept in saves)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? kit::entityArg(a[1]) : nullptr;
    Creature* c = e ? e->get<Creature>() : nullptr;
    if (!c) return fail("life.tame <creature entity> [owner]");
    Entity* o = a.size() > 2 ? kit::entityArg(a[2]) : sc.get(kit::playerEntity(0));
    c->tamed = true;
    c->owner = o ? o->id : 0;
    if (Perception* p = e->get<Perception>()) p->hostileTo = "fauna_predator";
    return json{{"entity", e->id}, {"owner", c->owner}};
  });
  registerCommand("life.preview", "life.preview <flora id | creature seed> [plan] | spin on|off | save <name> | clear: a species in front of the camera", [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 2) return json{{"preview", g_preview}, {"what", g_previewWhat}, {"spin", g_spin}};
    if (a[1] == "spin") {
      g_spin = a.size() < 3 || a[2] == "on" || a[2] == "1";
      return json{{"spin", g_spin}};
    }
    if (a[1] == "clear") {
      if (g_preview && sc.get(g_preview)) sc.destroy(g_preview);
      g_preview = 0;
      return json{{"ok", true}};
    }
    if (a[1] == "save") {
      if (!sc.get(g_preview)) return fail("no preview");
      std::string name = a.size() > 2 ? a[2] : "life_preview";
      return savePrefab(g_preview, name) ? json{{"saved", name}} : fail("could not save");
    }
    std::string err;
    u32 id = makePreview(a[1], a.size() > 2 ? planArg(a[2]) : -1, &err);
    if (!id) return fail(err);
    return json{{"preview", id}, {"name", sc.get(id)->name}};
  });
  registerCommand("life.stats", "life.stats: creatures, plants, species, frame costs (creatures, pose layer, spawning, animation), generation times", [](auto&) {
    LifeStats s = lifeStats();
    AnimStats as = animStats();
    NavStats ns = navStats();
    Scene& sc = engine().scene;
    json plans = json::object(), tempers = json::object(), states = json::object();
    int tamed = 0, dead = 0;
    for (auto& [id, e] : sc.entities())
      if (Creature* c = e->get<Creature>()) {
        plans[bodyPlanName(c->plan)] = plans.value(bodyPlanName(c->plan), 0) + 1;
        tempers[temperamentName(c->temperament)] = tempers.value(temperamentName(c->temperament), 0) + 1;
        std::string st = c->state.empty() ? "-" : c->state;
        states[st] = states.value(st, 0) + 1;
        tamed += c->tamed;
        if (Health* h = e->get<Health>(); h && h->dead) dead++;
      }
    json faunas = json::array();
    for (auto& [id, e] : sc.entities())
      if (Fauna* f = e->get<Fauna>()) faunas.push_back({{"terrain", id}, {"alive", f->alive}, {"cells", f->cells}, {"spawnMs", f->spawnMs}, {"killed", f->killed.size()}});
    return json{{"creatures", s.creatures}, {"species", s.species}, {"plants", s.plants}, {"floraLayers", s.floraLayers}, {"tamed", tamed}, {"dead", dead},
                {"byPlan", plans}, {"byTemperament", tempers}, {"states", states}, {"fauna", faunas},
                {"frameMs", {{"creatures", s.creatureMs}, {"poseLayer", s.springMs}, {"spawning", s.faunaMs}, {"animTotal", as.totalMs}, {"animEval", as.evalMs},
                             {"animLate", as.lateMs}, {"usPerAnimated", as.usPerCharacter}, {"navCrowd", ns.crowdMs}, {"navTick", ns.tickMs}}},
                {"animators", as.animators}, {"footIK", as.footIK},
                {"generation", {{"plantMs", s.floraGenMs}, {"plants", s.floraGenerated}, {"creatureMs", s.creatureGenMs}, {"creatures", s.creatureGenerated}}}};
  });
}

}  // namespace kosmos
