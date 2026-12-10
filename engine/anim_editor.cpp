// anim_editor.cpp: the animation components' registration, the anim.* commands and the "Animation" editor panel
// (parameters, a state graph you can edit, states, transitions and conditions, layers, a timeline with event markers,
// preview of the selected entity). Edits apply live (every entity using the graph re-binds); Save writes the JSON.
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "anim_internal.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }
static bool g_panelFront = false;   // anim.panel: bring the Animation panel forward on its next draw
static std::string g_panelState;    // anim.panel <state>: select it (timeline, transitions)
static int g_scrollTimeline = 0;    // frames until the panel scrolls to the timeline
static Entity* entityArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (s == "selected") return sc.get(editorSelection());
  if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}
static std::string stemOf(const std::string& p) {
  size_t a = p.find_last_of('/');
  std::string s = a == std::string::npos ? p : p.substr(a + 1);
  return lowerStr(s.substr(0, s.find('.')));
}
// where a new graph for this model goes: projects/<p>/anim/<model>.animgraph.json (root-relative)
static std::string defaultGraphPath(const std::string& model) {
  std::string proj = paths::project(), root = paths::root();
  std::string base = !proj.empty() && proj.rfind(root + "/", 0) == 0 ? proj.substr(root.size() + 1) : proj;
  if (base.empty()) base = "data";
  return base + "/anim/" + stemOf(model) + ".animgraph.json";
}
static AnimInstance* instFor(Entity* e) {
  Animator* an = e ? e->get<Animator>() : nullptr;
  return an ? &animInstance(*an) : nullptr;
}
static json stateJson(Entity* e) {
  Animator* an = e->get<Animator>();
  AnimInstance* in = an ? &animInstance(*an) : nullptr;
  json r{{"entity", e->id}, {"graph", an ? an->graph : ""}};
  if (!in || !in->bound || !in->def) return r;
  const AnimGraphDef& G = *in->def;
  json ls = json::array();
  for (size_t l = 0; l < in->layers.size() && l < G.layers.size(); l++) {
    const LayerRt& L = in->layers[l];
    auto name = [&](int s) { return s >= 0 && s < (int)G.layers[l].states.size() ? G.layers[l].states[s].name : std::string(); };
    json lj{{"layer", G.layers[l].name}, {"state", name(L.cur.state)}, {"time", L.cur.u}, {"cycleSeconds", L.cur.dur}};
    if (L.cur.state >= 0 && l < in->bg.layers.size() && L.cur.state < (int)in->bg.layers[l].states.size()) {   // blend weights
      const BoundState& bs = in->bg.layers[l].states[L.cur.state];
      std::vector<float> w;
      animComputeWeights(*in, bs, w);
      json wj = json::object();
      const Model* m = animModel(*e);
      for (size_t i = 0; i < w.size(); i++)
        if (w[i] > 1e-4f && bs.pts[i].clip >= 0 && m) wj[m->clips[bs.pts[i].clip].name] = std::round(w[i] * 1000) / 1000;
      lj["weights"] = wj;
    }
    if (L.fading) lj["from"] = L.frozen ? std::string("(interrupted blend)") : name(L.prev.state), lj["fade"] = L.fade;
    ls.push_back(lj);
  }
  r["layers"] = ls;
  json ps = json::object();
  for (size_t i = 0; i < G.params.size() && i < in->values.size(); i++) ps[G.params[i].name] = in->values[i];
  r["params"] = ps;
  r["rootVelocity"] = {in->rootVel.x, in->rootVel.y, in->rootVel.z};
  return r;
}

// anim.watch: in play mode the first player's camera looks at an entity (checking animation, ragdolls, IK in play)
static struct {
  u32 entity = 0;
  double dist = 3, height = 1, angle = 0;
} W;
static void watchHook(double) {
  Engine& en = engine();
  if (!W.entity || !en.playing() || en.players.empty()) return;
  Scene& sc = en.scene;
  Entity* e = sc.get(W.entity);
  if (!e) return W.entity = 0, void();
  WorldXf xf = sc.world(e);
  dvec3 up = animUpAt(sc, *e, xf);
  dvec3 ax = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0))), ay = glm::cross(up, ax);
  double a = glm::radians(W.angle);
  dvec3 pos = xf.pos + (ax * std::cos(a) + ay * std::sin(a)) * W.dist + up * W.height;
  dvec3 target = xf.pos + up * 0.3;
  en.players[0].cam.pos = pos;
  en.players[0].cam.rot = glm::quatLookAt(glm::normalize(target - pos), up);
}

// ---- commands -------------------------------------------------------------------------------------------------------
static void registerAnimCommands() {
  registerCommand("anim.graph", "anim.graph <entity> <path.animgraph.json|none> [off|apply|velocity]: drive the entity's Animator with a graph (root motion mode)", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.graph <entity> <path|none> [rootMotion]");
    editorPushUndo("anim graph");
    Animator* an = e->get<Animator>();
    if (!an) an = engine().scene.add<Animator>(e);
    an->graph = a[2] == "none" ? "" : a[2];
    if (a.size() > 3) an->rootMotion = a[3] == "apply" ? RootMotion::Apply : a[3] == "velocity" ? RootMotion::Velocity : RootMotion::Off;
    if (!an->graph.empty() && !animGraphAsset(an->graph)) return fail("cannot read " + an->graph + " (anim.newgraph makes one)");
    return json{{"entity", e->id}, {"graph", an->graph}};
  });
  registerCommand("anim.newgraph", "anim.newgraph <entity> [path]: write a starting graph from the entity's model clips (a speed blend space if it has idle/walk/run) and use it", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    const Model* m = e ? animModel(*e) : nullptr;
    if (!m) return fail("anim.newgraph <entity with a loaded model> [path]");
    std::string path = a.size() > 2 ? a[2] : defaultGraphPath(e->get<MeshRenderer>()->model);
    AnimGraphDef g = animGraphDefault(*m);
    g.path = path;
    if (!animGraphSave(g)) return fail("cannot write " + path);
    if (AnimGraphRef cached = animGraphAsset(path)) {   // (re)load into the cache so users see the new file
      *cached = g;
      animGraphEdited(*cached);
    }
    Animator* an = e->get<Animator>();
    if (!an) an = engine().scene.add<Animator>(e);
    an->graph = path;
    return json{{"graph", path}, {"states", g.layers[0].states.size()}};
  });
  auto setter = [](const std::vector<std::string>& a, int kind) -> json {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e || !e->get<Animator>()) return fail("no Animator on that entity");
    bool ok = false;
    if (kind == 2) ok = animTrigger(e->id, a[2]);
    else if (a.size() > 3) ok = a[3] == "true" || a[3] == "false" ? animSetBool(e->id, a[2], a[3] == "true") : animSetFloat(e->id, a[2], std::stof(a[3]));
    if (!ok) return fail("no parameter '" + a[2] + "' in the entity's graph");
    return json{{a[2], kind == 2 ? json("triggered") : json(animGetFloat(e->id, a[2]))}};
  };
  registerCommand("anim.set", "anim.set <entity> <param> <number|true|false>: set a graph parameter", [setter](auto& a) { return setter(a, 1); });
  registerCommand("anim.trigger", "anim.trigger <entity> <param>: fire a trigger parameter", [setter](auto& a) { return setter(a, 2); });
  registerCommand("anim.state", "anim.state <entity>: states per layer, normalized time, blends, parameters", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.state <entity>");
    return stateJson(e);
  });
  registerCommand("anim.goto", "anim.goto <entity> <state> [crossfade s] [layer]: jump to a state", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.goto <entity> <state> [crossfade] [layer]");
    if (!animPlay(e->id, a[2], a.size() > 3 ? std::stof(a[3]) : 0.2f, a.size() > 4 ? std::stoi(a[4]) : 0)) return fail("no such state");
    return json("ok");
  });
  registerCommand("anim.events", "anim.events <entity> [clear]: the last events the entity's graph fired (name, clip, clip time, scene time)", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    AnimInstance* in = instFor(e);
    if (!in) return fail("anim.events <entity with an Animator>");
    json r = json::array();
    for (auto& ev : in->history)
      r.push_back({{"name", ev.name}, {"clip", ev.clip}, {"state", ev.state}, {"clipTime", ev.time}, {"late", ev.late}, {"at", ev.at}, {"data", ev.data}, {"weight", ev.weight}, {"layer", ev.layer}});
    if (a.size() > 2 && a[2] == "clear") in->history.clear();
    return r;
  });
  registerCommand("anim.ragdoll", "anim.ragdoll <entity> [on|off|toggle|info] [ix iy iz] [blendBack s] | <entity> hit <bone> [ix iy iz] [seconds]: "
                  "ragdoll (play mode); impulse in N s (frame space); hit = a hit reaction (the struck part gives way, then it recovers)", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e || !e->get<Animator>()) return fail("anim.ragdoll <entity with an Animator> [on|off|toggle] [ix iy iz]");
    std::string mode = a.size() > 2 ? a[2] : "toggle";
    if (mode == "info") return animRagdollInfo(e->id);
    if (mode == "hit") {   // at a bone (as drawn now), else the entity's middle
      Scene& sc = engine().scene;
      WorldXf xf = sc.world(e);
      dvec3 at = xf.pos;
      Animator* an = e->get<Animator>();
      if (a.size() > 3 && an && an->inst && an->valid)
        if (int nd = an->inst->sk.find(a[3]); nd >= 0 && nd < (int)an->nodes.size()) at = xf.toWorld(dvec3(vec3(an->nodes[nd][3]) * e->scale));
      WorldXf fx = sc.world(animFrameOf(sc, *e));
      vec3 imp = a.size() > 6 ? vec3(fx.rot * dvec3(std::stod(a[4]), std::stod(a[5]), std::stod(a[6]))) : vec3(0);
      bool ok = animRagdollHit(e->id, at, imp, a.size() > 7 ? std::stof(a[7]) : -1.0f);
      return json{{"hit", ok}, {"at", {at.x, at.y, at.z}}};
    }
    bool on = mode == "on" ? true : mode == "off" ? false : !animRagdollActive(e->id);
    vec3 imp(0);
    if (a.size() > 5) imp = vec3(std::stof(a[3]), std::stof(a[4]), std::stof(a[5]));
    float bb = a.size() > 6 ? std::stof(a[6]) : -1.0f;
    animRagdoll(e->id, on, imp, bb);
    json r{{"entity", e->id}, {"ragdoll", on}};
    if (on && !engine().playing()) r["note"] = "ragdolls simulate in play mode (play)";
    return r;
  });
  registerCommand("anim.footik", "anim.footik <entity> [on|off|info] [debug] [tilt 0..1] [lock on|off]: foot IK (adds/removes a FootIK component); "
                  "info: how much the feet slide on the ground (m/s), planted and stepping legs", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.footik <entity> [on|off|info] [debug] [tilt] [lock on|off]");
    if (a.size() > 2 && a[2] == "info") {
      FootSlip s = animFootSlip(e->id);
      return json{{"slip", s.slip}, {"contact", s.contact}, {"legs", s.legs}, {"locked", s.locked}, {"stepping", s.stepping}, {"steps", s.steps},
                  {"lockFeet", e->get<FootIK>() ? e->get<FootIK>()->lockFeet : false}};
    }
    editorPushUndo("foot ik");
    Scene& sc = engine().scene;
    if (a.size() > 2 && a[2] == "off") {
      if (FootIK* f = e->get<FootIK>()) sc.removeComponent(e, f);
      return json("off");
    }
    FootIK* f = e->get<FootIK>();
    if (!f) f = sc.add<FootIK>(e);
    for (size_t i = 2; i < a.size(); i++) {
      if (a[i] == "debug") f->debug = true;
      if (a[i] == "tilt" && i + 1 < a.size()) f->bodyTilt = std::stof(a[++i]);
      if (a[i] == "lock" && i + 1 < a.size()) f->lockFeet = a[++i] != "off";
    }
    f->rt.reset();
    return json{{"footIK", true}, {"debug", f->debug}, {"bodyTilt", f->bodyTilt}, {"lockFeet", f->lockFeet}};
  });
  registerCommand("anim.lookat", "anim.lookat <entity> <target entity|camera|off> [weight] [axis +Z|-Z|+X|-X|+Y|-Y]: head/spine look-at (LookAt component; axis = the way the model faces)", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.lookat <entity> <target|camera|off> [weight] [axis]");
    Scene& sc = engine().scene;
    if (a[2] == "off") {
      if (LookAt* l = e->get<LookAt>()) sc.removeComponent(e, l);
      animLookAt(e->id, dvec3(0), 0);
      return json("off");
    }
    LookAt* l = e->get<LookAt>();
    if (!l) l = sc.add<LookAt>(e);
    l->target = a[2];
    if (a.size() > 3) l->weight = std::stof(a[3]);
    if (a.size() > 4) {
      static const char* ax[] = {"+Z", "-Z", "+X", "-X", "+Y", "-Y"};
      for (int i = 0; i < 6; i++)
        if (a[4] == ax[i]) l->axis = (LookAxis)i;
    }
    return json{{"target", l->target}, {"axis", (int)l->axis}};
  });
  registerCommand("anim.ik", "anim.ik <entity> <end bone> <x y z|off> [weight]: pull a bone (hand, foot) to a point in the entity's parent frame (two-bone IK)", [](auto& a) {
    Entity* e = a.size() > 3 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.ik <entity> <bone> <x y z|off> [weight]");
    if (a[3] == "off") return json(animIKGoal(e->id, a[2], dvec3(0), 0));
    if (a.size() < 6) return fail("anim.ik <entity> <bone> <x y z> [weight]");
    Scene& sc = engine().scene;
    dvec3 p = sc.world(e->parent).toWorld(dvec3(std::stod(a[3]), std::stod(a[4]), std::stod(a[5])));
    return json(animIKGoal(e->id, a[2], p, a.size() > 6 ? std::stof(a[6]) : 1.0f));
  });
  registerCommand("anim.retarget", "anim.retarget <entity> <source model> [map=src:dst,...] [prefix=name] | <entity> off: play another skeleton's clips on this "
                  "model (its MeshRenderer becomes retarget:<model>|<source>; bones pair by name); check <model>: the model onto itself must match", [](auto& a) {
    if (a.size() > 2 && a[1] == "check") return animRetargetCheck(a[2]);   // (a model onto itself must agree)
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
    if (!mr) return fail("anim.retarget <entity with a model> <source model> [map=...] [prefix=...] | off | check <model>");
    std::string base = mr->model;
    if (base.rfind("retarget:", 0) == 0) base = base.substr(9, base.find('|') - 9);   // (retargeting again: from the original)
    editorPushUndo("anim.retarget");
    if (a[2] == "off") mr->model = base;
    else {
      std::string p = "retarget:" + base + "|" + a[2];
      for (size_t i = 3; i < a.size(); i++) p += "|" + a[i];
      mr->model = p;
    }
    mr->resolve();
    return json{{"model", mr->model}};
  });
  registerCommand("anim.bones", "anim.bones <entity>: the model's nodes (parent, skin joint, rest height)", [](auto& a) {
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    const Model* m = e ? animModel(*e) : nullptr;
    if (!m) return fail("anim.bones <entity with a loaded model>");
    json r = json::array();
    for (size_t i = 0; i < m->nodes.size(); i++)
      r.push_back({{"i", i}, {"name", m->nodes[i].name}, {"parent", m->nodes[i].parent}, {"y", m->nodes[i].global[3].y}});
    return r;
  });
  registerCommand("anim.pose", "anim.pose <entity> <bone...>: world position of bones as drawn now, and their height over the terrain below", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    Animator* an = e ? e->get<Animator>() : nullptr;
    if (!an || !an->valid || !an->inst) return fail("anim.pose <animated entity> <bone...>");
    Scene& sc = engine().scene;
    WorldXf xf = sc.world(e);
    dvec3 up = animUpAt(sc, *e, xf);
    u32 frame = animFrameOf(sc, *e);
    json r = json::object();
    r["entity"] = {{"world", {xf.pos.x, xf.pos.y, xf.pos.z}}};
    for (size_t i = 2; i < a.size(); i++) {
      int nd = an->inst->sk.find(a[i]);
      if (nd < 0 || nd >= (int)an->nodes.size()) continue;
      dvec3 w = xf.toWorld(dvec3(vec3(an->nodes[nd][3]) * e->scale));
      dvec3 hit, n;
      json b{{"world", {w.x, w.y, w.z}}};
      if (animGroundRay(sc, frame, w + up * 2.0, -up, 6.0, hit, n, false)) b["aboveGround"] = glm::dot(w - hit, up);   // the terrain
      r[an->inst->sk.model->nodes[nd].name] = b;
    }
    return r;
  });
  registerCommand("anim.preview", "anim.preview <entity> <state|off> [normalized time] [layer]: hold a state at a time (editor scrubbing)", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    AnimInstance* in = instFor(e);
    if (!in || !in->bound) return fail("anim.preview <entity with a graph> <state|off> [time] [layer]");
    if (a[2] == "off") return in->preview = false, json("off");
    int layer = a.size() > 4 ? std::stoi(a[4]) : 0;
    int s = in->def->findState(layer, a[2]);
    if (s < 0) return fail("no such state");
    in->preview = true, in->previewLayer = layer, in->previewState = s, in->previewTime = a.size() > 3 ? std::stof(a[3]) : 0.0f;
    return json("ok");
  });
  registerCommand("anim.watch", "anim.watch <entity|off> [distance m] [height m] [angle deg]: in play mode, the first player's camera looks at the entity", [](auto& a) {
    if (a.size() > 1 && a[1] == "off") return W.entity = 0, json("off");
    Entity* e = a.size() > 1 ? entityArg(a[1]) : nullptr;
    if (!e) return fail("anim.watch <entity|off> [distance] [height] [angle]");
    W.entity = e->id;
    W.dist = a.size() > 2 ? std::stod(a[2]) : 3.0;
    W.height = a.size() > 3 ? std::stod(a[3]) : 1.0;
    W.angle = a.size() > 4 ? std::stod(a[4]) : 0.0;
    return json{{"watching", e->id}};
  });
  registerCommand("anim.parallel", "anim.parallel [on|off]: evaluate characters on the job system (default on; off = main thread only, for comparing)", [](auto& a) {
    if (a.size() > 1) g_animParallel = a[1] != "off";
    return json(g_animParallel);
  });
  registerCommand("anim.panel", "anim.panel [state]: bring the Animation panel to the front (select an entity with a model first), optionally selecting a state", [](auto& a) {
    g_panelFront = true;
    g_panelState = a.size() > 1 ? a[1] : "";
    return json{{"_deferFrames", 2}};
  });
  registerCommand("anim.stats", "animation cost: animated characters, graphs, IK, ragdolls, ms per frame, CPU microseconds per character", [](auto&) {
    AnimStats s = animStats();
    return json{{"animators", s.animators}, {"graphs", s.graphs}, {"footIK", s.footIK}, {"lookAt", s.lookAt}, {"ikGoals", s.ikGoals},
                {"ragdolls", s.ragdolls}, {"evalMs", s.evalMs}, {"lateMs", s.lateMs}, {"totalMs", s.totalMs},
                {"usPerCharacter", s.usPerCharacter}, {"parallel", s.parallel}, {"threads", jobs().threads()}};
  });
  registerCommand("anim.stress", "anim.stress <count> <graph> [model] [spacing m] [scale] [footik]: many animated characters with random speeds (cost test)", [](auto& a) {
    if (a.size() < 3) return fail("anim.stress <count> <graph> [model] [spacing] [scale] [footik]");
    std::string model = a.size() > 3 ? a[3] : "data/samples/Fox/Fox.gltf";
    std::string sp = a.size() > 4 ? a[4] : "2", scale = a.size() > 5 ? a[5] : "0.01";
    bool fik = a.size() > 6 && a[6] == "footik";
    json r = runCommand("model.stress \"" + model + "\" " + a[1] + " " + sp + " " + scale);
    if (r.contains("error")) return r;
    Scene& sc = engine().scene;
    Entity* g = sc.get(r["group"].get<u32>());
    if (!g) return fail("no group");
    Rng rng((u64)(nowSeconds() * 1e6));
    int n = 0;
    for (u32 c : g->children) {
      Entity* e = sc.get(c);
      if (!e) continue;
      Animator* an = e->get<Animator>();
      if (!an) an = sc.add<Animator>(e);
      an->graph = a[2];
      animSetFloat(c, "speed", (float)rng.range(0, 5));
      if (fik) sc.add<FootIK>(e);
      n++;
    }
    return json{{"group", g->id}, {"animated", n}};
  });
}

// ---- the panel ------------------------------------------------------------------------------------------------------
static struct {
  u32 entity = 0;
  int layer = 0, state = -1, trans = -1, link = -2;   // link: making a transition from this state (-1 = any state)
  bool dirty = false, preview = false;
  float scrub = 0;
  int clip = -1;                                      // timeline clip of a blend state (-1: the one weighing most now)
  ImVec2 scroll{20, 20};
  std::string newPath;
} P;

static void edited(AnimGraphDef& g) {
  animGraphEdited(g);
  P.dirty = true;
}
static const char* kSources[] = {"", "speed", "forwardSpeed", "sideSpeed", "direction", "turnRate", "verticalSpeed", "grounded"};

static bool comboStr(const char* label, std::string& v, const std::vector<std::string>& items, bool allowEmpty = true) {
  bool ch = false;
  if (ImGui::BeginCombo(label, v.empty() ? "(none)" : v.c_str())) {
    if (allowEmpty && ImGui::Selectable("(none)", v.empty())) v.clear(), ch = true;
    for (auto& it : items)
      if (ImGui::Selectable(it.c_str(), it == v)) v = it, ch = true;
    ImGui::EndCombo();
  }
  return ch;
}

static void paramsUi(AnimGraphDef& g, AnimInstance& in) {
  std::vector<std::string> remove;
  if (ImGui::BeginTable("##params", 5, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("name", 0, 1.2f);
    ImGui::TableSetupColumn("type", 0, 0.7f);
    ImGui::TableSetupColumn("value", 0, 1.3f);
    ImGui::TableSetupColumn("from motion", 0, 1.0f);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < g.params.size(); i++) {
      AnimParamDef& p = g.params[i];
      ImGui::PushID((int)i);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      std::string old = p.name;
      if (ImGui::InputText("##n", &p.name, ImGuiInputTextFlags_EnterReturnsTrue) && p.name != old) {   // rename everywhere
        for (auto& L : g.layers) {
          if (L.weightParam == old) L.weightParam = p.name;
          for (auto& s : L.states) {
            if (s.paramX == old) s.paramX = p.name;
            if (s.paramY == old) s.paramY = p.name;
            if (s.speedParam == old) s.speedParam = p.name;
          }
          for (auto& t : L.transitions)
            for (auto& c : t.conditions)
              if (c.param == old) c.param = p.name;
        }
        edited(g);
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      int ty = (int)p.type;
      if (ImGui::Combo("##t", &ty, "float\0int\0bool\0trigger\0")) p.type = (AnimParamType)ty, edited(g);
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      float* v = i < in.values.size() ? &in.values[i] : nullptr;
      if (v) {
        if (p.type == AnimParamType::Float) ImGui::DragFloat("##v", v, 0.02f);
        else if (p.type == AnimParamType::Int) {
          int iv = (int)*v;
          if (ImGui::DragInt("##v", &iv)) *v = (float)iv;
        } else if (p.type == AnimParamType::Bool) {
          bool b = *v != 0;
          if (ImGui::Checkbox("##v", &b)) *v = b ? 1.0f : 0.0f;
        } else if (ImGui::Button(*v != 0 ? "set (waiting)" : "fire", ImVec2(-1, 0))) *v = 1;
        if (p.type != AnimParamType::Trigger && ImGui::BeginPopupContextItem("##def")) {
          if (ImGui::MenuItem("Make this the default")) p.value = *v, edited(g);
          ImGui::EndPopup();
        }
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##s", p.source.empty() ? "code" : p.source.c_str())) {
        for (const char* s : kSources)
          if (ImGui::Selectable(*s ? s : "code (set by game code)", p.source == s)) p.source = s, edited(g);
        ImGui::EndCombo();
      }
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("x")) remove.push_back(p.name);
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  for (auto& r : remove) {
    g.params.erase(std::remove_if(g.params.begin(), g.params.end(), [&](auto& p) { return p.name == r; }), g.params.end());
    edited(g);
  }
  if (ImGui::SmallButton("+ parameter")) {
    std::string n = "param";
    for (int k = 1; g.findParam(n) >= 0; k++) n = "param" + std::to_string(k);
    g.params.push_back({n, AnimParamType::Float, 0, ""});
    edited(g);
  }
}

static std::vector<std::string> paramNames(const AnimGraphDef& g) {
  std::vector<std::string> v;
  for (auto& p : g.params) v.push_back(p.name);
  return v;
}
static std::vector<std::string> clipNames(const Model* m) {
  std::vector<std::string> v;
  if (m)
    for (auto& c : m->clips) v.push_back(c.name);
  return v;
}

// the state graph: boxes (drag to move), arrows (click to select), right-click menus
static void graphUi(AnimGraphDef& g, AnimInstance& in, int li) {
  AnimLayerDef& L = g.layers[li];
  ImVec2 size(ImGui::GetContentRegionAvail().x, 250);
  ImGui::BeginChild("##graph", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 c0 = ImGui::GetCursorScreenPos();
  ImVec2 o(c0.x + P.scroll.x, c0.y + P.scroll.y);
  for (float x = std::fmod(P.scroll.x, 32.0f); x < size.x; x += 32) dl->AddLine(ImVec2(c0.x + x, c0.y), ImVec2(c0.x + x, c0.y + size.y), IM_COL32(255, 255, 255, 12));
  for (float y = std::fmod(P.scroll.y, 32.0f); y < size.y; y += 32) dl->AddLine(ImVec2(c0.x, c0.y + y), ImVec2(c0.x + size.x, c0.y + y), IM_COL32(255, 255, 255, 12));
  ImGui::SetCursorScreenPos(c0);
  ImGui::InvisibleButton("##bg", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Left))) {
    ImVec2 d = ImGui::GetIO().MouseDelta;
    P.scroll.x += d.x, P.scroll.y += d.y;
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) P.link = -2;
  bool bgMenu = ImGui::IsItemClicked(ImGuiMouseButton_Right);
  ImVec2 mouse = ImGui::GetIO().MousePos;
  const ImVec2 box(140, 44);
  const LayerRt* lr = li < (int)in.layers.size() ? &in.layers[li] : nullptr;
  auto center = [&](int s) {
    if (s < 0) return ImVec2(o.x - 10 + box.x * 0.5f, o.y - 10 + 12);   // the Any State pill
    vec2 p = L.states[s].pos;
    return ImVec2(o.x + p.x + box.x * 0.5f, o.y + p.y + box.y * 0.5f);
  };
  // transitions
  for (size_t ti = 0; ti < L.transitions.size(); ti++) {
    auto& t = L.transitions[ti];
    int a = t.from == "*" ? -1 : g.findState(li, t.from), b = g.findState(li, t.to);
    if (b < 0 || (a < 0 && t.from != "*")) continue;
    ImVec2 pa = center(a), pb = center(b);
    float dx = pb.x - pa.x, dy = pb.y - pa.y, len = std::sqrt(dx * dx + dy * dy);
    if (len < 1) continue;
    float nx = -dy / len * 6, ny = dx / len * 6;
    pa.x += nx, pa.y += ny, pb.x += nx, pb.y += ny;
    bool active = lr && lr->fading && lr->trans >= 0 && lr->cur.state == b;
    ImU32 col = (int)ti == P.trans ? IM_COL32(255, 255, 255, 255) : active ? IM_COL32(255, 200, 60, 255) : IM_COL32(170, 180, 200, 200);
    dl->AddLine(pa, pb, col, (int)ti == P.trans || active ? 2.5f : 1.5f);
    ImVec2 m((pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f);
    float ux = dx / len, uy = dy / len;
    dl->AddTriangleFilled(ImVec2(m.x + ux * 7, m.y + uy * 7), ImVec2(m.x - ux * 5 + uy * 5, m.y - uy * 5 - ux * 5), ImVec2(m.x - ux * 5 - uy * 5, m.y - uy * 5 + ux * 5), col);
    // click near the line
    float px = mouse.x - pa.x, py = mouse.y - pa.y, u = std::clamp((px * dx + py * dy) / (len * len), 0.0f, 1.0f);
    float ex = px - dx * u, ey = py - dy * u;
    if (ImGui::IsWindowHovered() && ex * ex + ey * ey < 36 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) P.trans = (int)ti, P.state = -1;
  }
  // the Any State pill
  {
    ImVec2 a(o.x - 10, o.y - 10), b(a.x + box.x, a.y + 24);
    dl->AddRectFilled(a, b, IM_COL32(60, 70, 110, 230), 12);
    dl->AddText(ImVec2(a.x + 30, a.y + 4), IM_COL32(220, 230, 255, 255), "Any State");
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##any", ImVec2(box.x, 24));
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##anymenu");
    if (ImGui::BeginPopup("##anymenu")) {
      if (ImGui::MenuItem("Add transition from any state...")) P.link = -1;
      ImGui::EndPopup();
    }
  }
  // states
  int removeState = -1;
  for (size_t si = 0; si < L.states.size(); si++) {
    AnimStateDef& s = L.states[si];
    ImGui::PushID((int)si);
    ImVec2 a(o.x + s.pos.x, o.y + s.pos.y), b(a.x + box.x, a.y + box.y);
    bool cur = lr && lr->cur.state == (int)si, prev = lr && lr->fading && !lr->frozen && lr->prev.state == (int)si;
    bool entry = (L.entry.empty() && si == 0) || L.entry == s.name;
    ImU32 fill = cur ? IM_COL32(150, 95, 30, 240) : prev ? IM_COL32(100, 70, 40, 230) : IM_COL32(48, 52, 60, 235);
    dl->AddRectFilled(a, b, fill, 5);
    dl->AddRect(a, b, (int)si == P.state ? IM_COL32(255, 255, 255, 255) : entry ? IM_COL32(90, 200, 110, 255) : IM_COL32(110, 115, 125, 255), 5, 0, (int)si == P.state || entry ? 2.0f : 1.0f);
    dl->AddText(ImVec2(a.x + 8, a.y + 5), IM_COL32(240, 240, 240, 255), s.name.c_str());
    std::string sub = s.motion == AnimMotion::Clip ? s.clip : (s.motion == AnimMotion::Blend1D ? "1D " + s.paramX : "2D " + s.paramX + "," + s.paramY) + " (" + std::to_string(s.points.size()) + ")";
    dl->AddText(ImVec2(a.x + 8, a.y + 22), IM_COL32(170, 175, 185, 255), sub.c_str());
    if (cur) {
      float f = lr->cur.u - std::floor(lr->cur.u);
      dl->AddRectFilled(ImVec2(a.x + 3, b.y - 4), ImVec2(a.x + 3 + (box.x - 6) * f, b.y - 2), IM_COL32(255, 210, 120, 255));
    }
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##st", box);
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
      ImVec2 d = ImGui::GetIO().MouseDelta;
      s.pos += vec2(d.x, d.y);
      P.dirty = true;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
      if (P.link >= -1) {   // finishing a new transition
        AnimTransitionDef t;
        t.from = P.link < 0 ? "*" : L.states[P.link].name;
        t.to = s.name;
        if (P.link >= 0) t.exitTime = 0.9f;
        L.transitions.push_back(t);
        P.trans = (int)L.transitions.size() - 1;
        P.state = -1;
        P.link = -2;
        edited(g);
      } else P.state = (int)si, P.trans = -1;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##stmenu");
    if (ImGui::BeginPopup("##stmenu")) {
      if (ImGui::MenuItem("Add transition from here...")) P.link = (int)si;
      if (ImGui::MenuItem("Set as entry")) L.entry = s.name, edited(g);
      if (ImGui::MenuItem("Play now")) animPlay(P.entity, s.name, 0.2f, li);
      if (ImGui::MenuItem("Delete")) removeState = (int)si;
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  if (P.link >= -1) dl->AddLine(center(P.link), mouse, IM_COL32(255, 255, 255, 160), 1.5f);
  if (removeState >= 0) {
    std::string n = L.states[removeState].name;
    L.states.erase(L.states.begin() + removeState);
    L.transitions.erase(std::remove_if(L.transitions.begin(), L.transitions.end(), [&](auto& t) { return t.from == n || t.to == n; }), L.transitions.end());
    P.state = P.trans = -1;
    edited(g);
  }
  if (bgMenu) ImGui::OpenPopup("##bgmenu");
  if (ImGui::BeginPopup("##bgmenu")) {
    ImVec2 at(mouse.x - o.x, mouse.y - o.y);
    auto add = [&](AnimMotion mo) {
      AnimStateDef s;
      s.name = "State";
      for (int k = 1; g.findState(li, s.name) >= 0; k++) s.name = "State" + std::to_string(k);
      s.motion = mo;
      s.pos = vec2(at.x, at.y);
      L.states.push_back(s);
      P.state = (int)L.states.size() - 1;
      edited(g);
    };
    if (ImGui::MenuItem("Add state (clip)")) add(AnimMotion::Clip);
    if (ImGui::MenuItem("Add 1D blend space")) add(AnimMotion::Blend1D);
    if (ImGui::MenuItem("Add 2D blend space")) add(AnimMotion::Blend2D);
    ImGui::EndPopup();
  }
  ImGui::SetCursorScreenPos(ImVec2(c0.x + 6, c0.y + size.y - 20));
  ImGui::TextDisabled(P.link >= -1 ? "click the destination state (click the background to cancel)" : "drag: move/pan  |  right-click: add states, transitions");
  ImGui::EndChild();
}

static void stateUi(AnimGraphDef& g, int li, const Model* m) {
  AnimLayerDef& L = g.layers[li];
  if (P.state < 0 || P.state >= (int)L.states.size()) return;
  AnimStateDef& s = L.states[P.state];
  ImGui::PushID("state");
  std::string old = s.name;
  if (ImGui::InputText("Name", &s.name, ImGuiInputTextFlags_EnterReturnsTrue) && s.name != old) {
    if (L.entry == old) L.entry = s.name;
    for (auto& t : L.transitions) {
      if (t.from == old) t.from = s.name;
      if (t.to == old) t.to = s.name;
    }
    edited(g);
  }
  int mo = (int)s.motion;
  if (ImGui::Combo("Motion", &mo, "Clip\0Blend space 1D\0Blend space 2D\0")) s.motion = (AnimMotion)mo, edited(g);
  auto pn = paramNames(g);
  auto cn = clipNames(m);
  if (s.motion == AnimMotion::Clip) {
    if (comboStr("Clip", s.clip, cn, false)) edited(g);
  } else {
    if (comboStr(s.motion == AnimMotion::Blend1D ? "Parameter" : "Parameter X", s.paramX, pn)) edited(g);
    if (s.motion == AnimMotion::Blend2D && comboStr("Parameter Y", s.paramY, pn)) edited(g);
    int rm = -1;
    if (ImGui::BeginTable("##pts", s.motion == AnimMotion::Blend2D ? 6 : 5, ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("clip", 0, 1.5f);
      ImGui::TableSetupColumn("x", 0, 0.8f);
      if (s.motion == AnimMotion::Blend2D) ImGui::TableSetupColumn("y", 0, 0.8f);
      ImGui::TableSetupColumn("speed", 0, 0.8f);
      ImGui::TableSetupColumn("phase", 0, 0.8f);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22);
      ImGui::TableHeadersRow();
      for (size_t i = 0; i < s.points.size(); i++) {
        auto& p = s.points[i];
        ImGui::PushID((int)i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
        if (comboStr("##c", p.clip, cn, false)) edited(g);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::DragFloat("##x", &p.pos.x, 0.02f)) edited(g);
        if (s.motion == AnimMotion::Blend2D) {
          ImGui::TableNextColumn();
          ImGui::SetNextItemWidth(-1);
          if (ImGui::DragFloat("##y", &p.pos.y, 0.02f)) edited(g);
        }
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::DragFloat("##sp", &p.speed, 0.01f, 0.05f, 5)) edited(g);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderFloat("##ph", &p.phase, 0, 1)) edited(g);
        ImGui::TableNextColumn();
        if (ImGui::SmallButton("x")) rm = (int)i;
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    if (rm >= 0) s.points.erase(s.points.begin() + rm), edited(g);
    if (ImGui::SmallButton("+ clip")) {
      AnimBlendPoint p;
      p.clip = cn.empty() ? "" : cn[0];
      p.pos.x = s.points.empty() ? 0 : s.points.back().pos.x + 1;
      s.points.push_back(p);
      edited(g);
    }
  }
  if (ImGui::DragFloat("Speed", &s.speed, 0.01f, -4, 4)) edited(g);
  if (comboStr("Speed parameter", s.speedParam, pn)) edited(g);
  if (ImGui::Checkbox("Loop", &s.loop)) edited(g);
  ImGui::PopID();
}

static void transitionUi(AnimGraphDef& g, int li) {
  AnimLayerDef& L = g.layers[li];
  if (P.trans < 0 || P.trans >= (int)L.transitions.size()) return;
  AnimTransitionDef& t = L.transitions[P.trans];
  ImGui::PushID("trans");
  std::vector<std::string> sn{"*"};
  for (auto& s : L.states) sn.push_back(s.name);
  if (comboStr("From", t.from, sn, false)) edited(g);
  if (comboStr("To", t.to, std::vector<std::string>(sn.begin() + 1, sn.end()), false)) edited(g);
  if (ImGui::DragFloat("Cross-fade (s)", &t.duration, 0.01f, 0, 3)) edited(g);
  bool hasExit = t.exitTime >= 0;
  if (ImGui::Checkbox("Exit time", &hasExit)) t.exitTime = hasExit ? 0.9f : -1, edited(g);
  if (hasExit) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::DragFloat("##exit", &t.exitTime, 0.01f, 0, 10, "%.2f (normalized)")) edited(g);
  }
  if (ImGui::SliderFloat("Destination offset", &t.offset, 0, 1)) edited(g);
  if (ImGui::Checkbox("Sync phase", &t.syncPhase)) edited(g);
  ImGui::SameLine();
  if (ImGui::Checkbox("Interruptible", &t.interruptible)) edited(g);
  if (t.from == "*") {
    ImGui::SameLine();
    if (ImGui::Checkbox("To itself", &t.toSelf)) edited(g);
  }
  ImGui::TextDisabled("Conditions (all must hold)%s", t.conditions.empty() && !hasExit ? ": none and no exit time, it never fires" : "");
  auto pn = paramNames(g);
  int rm = -1;
  for (size_t i = 0; i < t.conditions.size(); i++) {
    auto& c = t.conditions[i];
    ImGui::PushID((int)i);
    ImGui::SetNextItemWidth(130);
    if (comboStr("##p", c.param, pn, false)) edited(g);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    int op = (int)c.op;
    if (ImGui::Combo("##op", &op, ">\0<\0==\0!=\0true\0false\0")) c.op = (AnimCondOp)op, edited(g);
    if (c.op != AnimCondOp::IsTrue && c.op != AnimCondOp::IsFalse) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(80);
      if (ImGui::DragFloat("##v", &c.value, 0.02f)) edited(g);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) rm = (int)i;
    ImGui::PopID();
  }
  if (rm >= 0) t.conditions.erase(t.conditions.begin() + rm), edited(g);
  if (ImGui::SmallButton("+ condition")) {
    AnimCondition c;
    c.param = pn.empty() ? "" : pn[0];
    t.conditions.push_back(c);
    edited(g);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Delete transition")) {
    L.transitions.erase(L.transitions.begin() + P.trans);
    P.trans = -1;
    edited(g);
  }
  ImGui::PopID();
}

// the timeline of one clip of the selected state: playhead, scrubbing, event markers
static void timelineUi(AnimGraphDef& g, AnimInstance& in, const Model& m, int li) {
  AnimLayerDef& L = g.layers[li];
  if (P.state < 0 || P.state >= (int)L.states.size()) {
    ImGui::TextDisabled("select a state to see its clip timeline and events");
    return;
  }
  AnimStateDef& s = L.states[P.state];
  std::vector<std::string> clips;
  if (s.motion == AnimMotion::Clip) clips.push_back(s.clip);
  else
    for (auto& p : s.points) clips.push_back(p.clip);
  if (clips.empty()) return;
  int cl = P.clip;
  if (cl < 0 && in.bound && li < (int)in.bg.layers.size() && P.state < (int)in.bg.layers[li].states.size()) {   // the dominant clip
    std::vector<float> w;
    animComputeWeights(in, in.bg.layers[li].states[P.state], w);
    cl = 0;
    for (size_t i = 1; i < w.size() && i < clips.size(); i++)
      if (w[i] > w[cl]) cl = (int)i;
  }
  cl = std::clamp(cl, 0, (int)clips.size() - 1);
  if (clips.size() > 1) {
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("Clip##tl", P.clip < 0 ? ("(now) " + clips[cl]).c_str() : clips[cl].c_str())) {
      if (ImGui::Selectable("(the one playing most)", P.clip < 0)) P.clip = -1;
      for (size_t i = 0; i < clips.size(); i++)
        if (ImGui::Selectable(clips[i].c_str(), P.clip == (int)i)) P.clip = (int)i;
      ImGui::EndCombo();
    }
    ImGui::SameLine();
  }
  int ci = m.clipIndex(clips[cl]);
  if (ci < 0) {
    ImGui::TextDisabled("clip '%s' is not in the model", clips[cl].c_str());
    return;
  }
  float dur = std::max(m.clips[ci].duration, 1e-3f);
  float phase = s.motion == AnimMotion::Clip ? 0.0f : s.points[cl].phase;
  if (ImGui::Checkbox("Preview (hold this state at the scrub time)", &P.preview)) {
    in.preview = P.preview;
    in.previewLayer = li;
    in.previewState = P.state;
  }
  if (P.preview) in.preview = true, in.previewLayer = li, in.previewState = P.state, in.previewTime = P.scrub / dur - phase;
  // the bar
  ImVec2 c0 = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x, h = 42;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(c0, ImVec2(c0.x + w, c0.y + h), IM_COL32(30, 33, 38, 255), 3);
  for (float t = 0; t <= dur + 1e-4f; t += 0.1f) {
    float x = c0.x + t / dur * w;
    bool major = std::abs(std::round(t) - t) < 1e-3f;
    dl->AddLine(ImVec2(x, c0.y + h - (major ? 14 : 7)), ImVec2(x, c0.y + h), IM_COL32(150, 155, 165, major ? 200 : 110));
  }
  dl->AddText(ImVec2(c0.x + 4, c0.y + 2), IM_COL32(170, 175, 185, 255), strf("%s  %.2f s", clips[cl].c_str(), dur).c_str());
  const LayerRt* lr = li < (int)in.layers.size() ? &in.layers[li] : nullptr;
  if (lr && lr->cur.state == P.state && !P.preview) {   // live playhead
    float u = s.loop ? (lr->cur.u + phase) - std::floor(lr->cur.u + phase) : std::clamp(lr->cur.u + phase, 0.0f, 1.0f);
    float x = c0.x + u * w;
    dl->AddLine(ImVec2(x, c0.y), ImVec2(x, c0.y + h), IM_COL32(255, 170, 60, 255), 2);
  }
  float sx = c0.x + P.scrub / dur * w;
  dl->AddLine(ImVec2(sx, c0.y), ImVec2(sx, c0.y + h), IM_COL32(255, 255, 255, 220), 1.5f);
  ImGui::InvisibleButton("##bar", ImVec2(w, h));
  bool barActive = ImGui::IsItemActive();
  ImVec2 mouse = ImGui::GetIO().MousePos;
  // markers (drag to move)
  static int dragEv = -1;
  int hovered = -1;
  for (size_t i = 0; i < g.events.size(); i++) {
    auto& ev = g.events[i];
    if (ev.clip != clips[cl]) continue;
    float x = c0.x + ev.time / dur * w;
    bool hov = std::abs(mouse.x - x) < 6 && mouse.y >= c0.y && mouse.y <= c0.y + h;
    if (hov) hovered = (int)i;
    ImU32 col = hov || dragEv == (int)i ? IM_COL32(120, 255, 160, 255) : IM_COL32(80, 200, 255, 255);
    dl->AddTriangleFilled(ImVec2(x - 6, c0.y + 16), ImVec2(x + 6, c0.y + 16), ImVec2(x, c0.y + 26), col);
    dl->AddText(ImVec2(x + 5, c0.y + 26), col, ev.name.c_str());
  }
  if (barActive && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dragEv = hovered;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    if (dragEv >= 0) edited(g);
    dragEv = -1;
  }
  float tAtMouse = std::clamp((mouse.x - c0.x) / w, 0.0f, 1.0f) * dur;
  if (barActive) {
    if (dragEv >= 0 && dragEv < (int)g.events.size()) g.events[dragEv].time = tAtMouse;
    else P.scrub = tAtMouse;
  }
  if (hovered >= 0 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s at %.3f s%s%s", g.events[hovered].name.c_str(), g.events[hovered].time,
                                                                  g.events[hovered].data.empty() ? "" : "  data: ", g.events[hovered].data.c_str());
  ImGui::Text("scrub %.3f s", P.scrub);
  ImGui::SameLine();
  if (ImGui::SmallButton("+ event at scrub")) {
    g.events.push_back({clips[cl], P.scrub, "event", ""});
    edited(g);
  }
  int rm = -1;
  for (size_t i = 0; i < g.events.size(); i++) {
    auto& ev = g.events[i];
    if (ev.clip != clips[cl]) continue;
    ImGui::PushID((int)i);
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputText("##n", &ev.name, ImGuiInputTextFlags_EnterReturnsTrue)) edited(g);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    if (ImGui::DragFloat("##t", &ev.time, 0.002f, 0, dur, "%.3f s")) edited(g);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    if (ImGui::InputTextWithHint("##d", "data", &ev.data, ImGuiInputTextFlags_EnterReturnsTrue)) edited(g);
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) rm = (int)i;
    ImGui::PopID();
  }
  if (rm >= 0) g.events.erase(g.events.begin() + rm), edited(g);
}

static void panelAnimation() {
  Engine& en = engine();
  if (g_panelFront) {
    g_panelFront = false;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetWindowPos(ImVec2(vp->Pos.x + 60, vp->Pos.y + 60));
    ImGui::SetWindowSize(ImVec2(std::min(760.0f, vp->Size.x - 80), vp->Size.y - 100));
    ImGui::SetWindowFocus();
  }
  Scene& sc = en.scene;
  Entity* e = sc.get(editorSelection());
  AnimStats st = animStats();
  ImGui::TextDisabled("%d animated (%d graphs, %d foot IK, %d ragdolls)  |  %.3f ms/frame  |  %.1f us per character%s", st.animators, st.graphs,
                      st.footIK, st.ragdolls, st.totalMs, st.usPerCharacter, st.parallel ? " (parallel)" : "");
  if (!e) {
    ImGui::TextWrapped("Select an entity with a model (MeshRenderer) to edit its animation.");
    return;
  }
  if (P.entity != e->id) P = {}, P.entity = e->id;
  MeshRenderer* mr = e->get<MeshRenderer>();
  const Model* m = animModel(*e);
  Animator* an = e->get<Animator>();
  ImGui::Text("%s", e->name.c_str());
  if (!mr) {
    ImGui::TextDisabled("no MeshRenderer");
    return;
  }
  if (!an) {
    if (ImGui::Button("Add Animator")) editorPushUndo("add animator"), sc.add<Animator>(e);
    return;
  }
  AnimInstance& in = animInstance(*an);
  // the graph asset
  if (P.newPath.empty()) P.newPath = an->graph.empty() ? defaultGraphPath(mr->model) : an->graph;
  ImGui::SetNextItemWidth(-230);
  ImGui::InputText("##path", &P.newPath);
  ImGui::SameLine();
  if (ImGui::Button("Use")) {
    editorPushUndo("anim graph");
    an->graph = P.newPath;
    if (!animGraphAsset(an->graph)) KWARN("no graph at %s yet: New makes one", an->graph.c_str());
  }
  ImGui::SameLine();
  if (ImGui::Button("New") && m) runCommand("anim.newgraph " + std::to_string(e->id) + " \"" + P.newPath + "\"");
  ImGui::SameLine();
  if (ImGui::Button("Clip only")) an->graph.clear();
  if (an->graph.empty() || !in.def) {
    ImGui::TextWrapped("The Animator plays one clip. Give it a graph (New writes one from the model's clips) for states, blend spaces, layers and events.");
    return;
  }
  AnimGraphDef& g = *in.def;
  ImGui::SameLine();
  if (ImGui::Button(P.dirty ? "Save*" : "Save")) {
    if (animGraphSave(g)) P.dirty = false, KLOG("saved %s", g.path.c_str());
    else KERR("cannot write %s", g.path.c_str());
  }
  int rmo = (int)an->rootMotion;
  ImGui::SetNextItemWidth(120);
  if (ImGui::Combo("Root motion", &rmo, "Off\0Apply\0Velocity\0")) an->rootMotion = (RootMotion)rmo;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(140);
  if (ImGui::InputTextWithHint("Root bone", "(auto)", &g.rootBone, ImGuiInputTextFlags_EnterReturnsTrue)) edited(g);
  ImGui::SameLine();
  ImGui::Checkbox("Playing", &an->playing);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(80);
  ImGui::DragFloat("Speed##an", &an->speed, 0.01f, -4, 4);
  if (ImGui::CollapsingHeader("Parameters", ImGuiTreeNodeFlags_DefaultOpen)) paramsUi(g, in);
  if (g.layers.empty()) g.layers.push_back(AnimLayerDef{});
  P.layer = std::clamp(P.layer, 0, (int)g.layers.size() - 1);
  if (ImGui::BeginTabBar("##layers")) {
    for (size_t l = 0; l < g.layers.size(); l++)
      if (ImGui::BeginTabItem((g.layers[l].name + "##" + std::to_string(l)).c_str())) {
        if (P.layer != (int)l) P.layer = (int)l, P.state = P.trans = -1, P.link = -2;
        ImGui::EndTabItem();
      }
    if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing)) {
      AnimLayerDef L;
      L.name = "Layer" + std::to_string(g.layers.size());
      L.weight = 1;
      g.layers.push_back(L);
      edited(g);
    }
    ImGui::EndTabBar();
  }
  if (!g_panelState.empty()) {   // (anim.panel <state>)
    for (size_t l = 0; l < g.layers.size(); l++)
      if (int s = g.findState((int)l, g_panelState); s >= 0) P.layer = (int)l, P.state = s, P.trans = -1;
    g_panelState.clear();
    g_scrollTimeline = 2;
  }
  AnimLayerDef& L = g.layers[P.layer];
  if (ImGui::TreeNode("Layer settings")) {
    if (ImGui::InputText("Name##layer", &L.name, ImGuiInputTextFlags_EnterReturnsTrue)) edited(g);
    if (ImGui::SliderFloat("Weight", &L.weight, 0, 1)) edited(g);
    if (comboStr("Weight parameter", L.weightParam, paramNames(g))) edited(g);
    int bl = (int)L.blend;
    if (ImGui::Combo("Blend", &bl, "Override\0Additive\0")) L.blend = (AnimLayerBlend)bl, edited(g);
    std::string mask;
    for (auto& b : L.mask) mask += (mask.empty() ? "" : " ") + b;
    if (ImGui::InputTextWithHint("Bone mask", "bones (with what is under them); empty = all", &mask, ImGuiInputTextFlags_EnterReturnsTrue)) {
      L.mask.clear();
      std::string cur;
      for (char ch : mask + " ")
        if (ch == ' ' || ch == ',') {
          if (!cur.empty()) L.mask.push_back(cur), cur.clear();
        } else cur += ch;
      edited(g);
    }
    if (P.layer > 0 && ImGui::SmallButton("Delete layer")) {
      g.layers.erase(g.layers.begin() + P.layer);
      P.layer = 0;
      edited(g);
      ImGui::TreePop();
      return;
    }
    ImGui::TreePop();
  }
  graphUi(g, in, P.layer);
  if (P.layer >= (int)g.layers.size()) return;
  if (P.state >= 0) {
    if (ImGui::CollapsingHeader("State", ImGuiTreeNodeFlags_DefaultOpen)) stateUi(g, P.layer, m);
    bool tl = m && ImGui::CollapsingHeader("Timeline and events", ImGuiTreeNodeFlags_DefaultOpen);
    if (g_scrollTimeline > 0 && --g_scrollTimeline == 0) ImGui::SetScrollHereY(0.0f);
    if (tl) timelineUi(g, in, *m, P.layer);
    // its transitions
    auto& Ls = g.layers[P.layer];
    if (P.state < (int)Ls.states.size() && ImGui::CollapsingHeader("Transitions from this state")) {
      for (size_t ti = 0; ti < Ls.transitions.size(); ti++) {
        auto& t = Ls.transitions[ti];
        if (t.from != Ls.states[P.state].name && t.from != "*") continue;
        if (ImGui::Selectable(strf("%s -> %s  (%.2f s%s, %d conditions)##t%d", t.from.c_str(), t.to.c_str(), t.duration, t.exitTime >= 0 ? ", exit time" : "",
                                   (int)t.conditions.size(), (int)ti).c_str(), false))
          P.trans = (int)ti, P.state = -1;
      }
    }
  } else if (P.trans >= 0) {
    if (ImGui::CollapsingHeader("Transition", ImGuiTreeNodeFlags_DefaultOpen)) transitionUi(g, P.layer);
  }
  if (!P.preview && in.preview && in.previewLayer == P.layer) in.preview = false;
  if (ImGui::CollapsingHeader("Events fired")) {
    for (auto it = in.history.rbegin(); it != in.history.rend(); ++it)
      ImGui::Text("%8.2f s  %-12s %s @ %.3f s (w %.2f)%s%s", it->at, it->name.c_str(), it->clip.c_str(), it->time, it->weight, it->data.empty() ? "" : "  ", it->data.c_str());
  }
}

// ---- registration ---------------------------------------------------------------------------------------------------
void registerAnimEditor() {
  {
    ComponentType t{"FootIK", "Animation", "Plants the Animator's feet on the ground (terrain, props) with two-bone IK; lowers the pelvis; works on planets.", {},
                    [] { return std::make_unique<FootIK>(); }};
    t.fields = {KFIELD(FootIK, legs, FieldType::String, 0, 0, "end bones of the legs (feet, paws), space separated; empty = found by name"),
                KFIELD(FootIK, pelvis, FieldType::String, 0, 0, "bone lowered so the lowest foot reaches; empty = the legs' common parent"),
                KFIELD(FootIK, weight, FieldType::Float, 0, 1), KFIELD(FootIK, rayUp, FieldType::Float, 0, 3, "m above the foot the ground search starts"),
                KFIELD(FootIK, rayDown, FieldType::Float, 0, 3, "m below the foot it ends"), KFIELD(FootIK, maxPelvisDrop, FieldType::Float, 0, 2, "m"),
                KFIELD(FootIK, footAlign, FieldType::Float, 0, 1, "feet turn to the slope"), KFIELD(FootIK, maxFootAngle, FieldType::Angle, 0, 80),
                KFIELD(FootIK, bodyTilt, FieldType::Float, -1, 1, "the body pitches with the ground (-1: automatic, 0.8 with four or more legs)"),
                KFIELD(FootIK, smoothing, FieldType::Float, 1, 40, "1/s"), KFIELD(FootIK, lodDistance, FieldType::Float, 5, 500, "m from the camera"),
                inGroup(KFIELD(FootIK, lockFeet, FieldType::Bool, 0, 0, "planted feet stay where they landed until the animation lifts them (no sliding)"), "Steps"),
                inGroup(KFIELD(FootIK, lockMaxSpeed, FieldType::Float, 0, 20, "m/s: moving faster, the clips plant the feet (no locks)"), "Steps"),
                inGroup(KFIELD(FootIK, stepStrain, FieldType::Float, 0.05f, 1, "share of the leg's length a planted foot may lag before it steps"), "Steps"),
                inGroup(KFIELD(FootIK, stepTime, FieldType::Float, 0.05f, 1, "seconds per step (1 m leg)"), "Steps"),
                inGroup(KFIELD(FootIK, stepHeight, FieldType::Float, 0, 0.5f, "share of the leg's length a step lifts"), "Steps"),
                KFIELD(FootIK, debug, FieldType::Bool, 0, 0, "draw rays and targets (blue: planted, yellow: stepping)")};
    registerComponentType(t);
  }
  {
    ComponentType t{"LookAt", "Animation", "Turns the head (and some of the spine) toward an entity, the camera or animLookAt().", {}, [] { return std::make_unique<LookAt>(); }};
    t.fields = {KFIELD(LookAt, target, FieldType::String, 0, 0, "entity name or id, or 'camera'"),
                KFIELD(LookAt, bones, FieldType::String, 0, 0, "chain root first (spine neck head); empty = found by name"),
                KFIELD(LookAt, weight, FieldType::Float, 0, 1), KFIELD(LookAt, maxAngle, FieldType::Angle, 10, 170, "beyond this off the body's forward it lets go"),
                KFIELD(LookAt, speed, FieldType::Float, 0.5f, 30, "1/s"),
                enumField(KFIELD(LookAt, axis, FieldType::Enum, 0, 0, "the way the model faces at rest (glTF +Z; procedural creatures -Z)"), {"+Z", "-Z", "+X", "-X", "+Y", "-Y"})};
    registerComponentType(t);
  }
  {
    ComponentType t{"IKTarget", "Animation", "Pulls a character's bone (hand, foot) to this entity with two-bone IK (doors, wheels, ledges).", {}, [] { return std::make_unique<IKTarget>(); }};
    t.fields = {KFIELD(IKTarget, character, FieldType::String, 0, 0, "the animated entity (name or id)"),
                KFIELD(IKTarget, bone, FieldType::String, 0, 0, "end bone; its parent and grandparent bend"), KFIELD(IKTarget, weight, FieldType::Float, 0, 1),
                KFIELD(IKTarget, alignRotation, FieldType::Bool, 0, 0, "the bone also takes this entity's rotation"),
                KFIELD(IKTarget, pole, FieldType::String, 0, 0, "optional entity the elbow/knee points at")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Ragdoll", "Animation", "Physics ragdoll built from the skeleton (capsules from the mesh, joint limits from the clips). Active = falls; off = blends back.", {},
                    [] { return std::make_unique<Ragdoll>(); }};
    t.fields = {KFIELD(Ragdoll, active, FieldType::Bool, 0, 0, "simulate now (play mode)"), KFIELD(Ragdoll, blendBack, FieldType::Float, 0, 3, "s back to the animation"),
                KFIELD(Ragdoll, density, FieldType::Float, 100, 3000, "kg/m3"), KFIELD(Ragdoll, thickness, FieldType::Float, 0.2f, 2, "capsule radius scale"),
                KFIELD(Ragdoll, minBone, FieldType::Float, 0, 0.5f, "smaller bones (fraction of the height) join their parent"),
                KFIELD(Ragdoll, limitMargin, FieldType::Angle, 0, 90, "added to the joint limits learned from the clips"),
                KFIELD(Ragdoll, friction, FieldType::Float, 0, 2), KFIELD(Ragdoll, jointFriction, FieldType::Float, 0, 5, "N m per kg: stiffer joints"),
                KFIELD(Ragdoll, followRoot, FieldType::Bool, 0, 0, "the entity follows the pelvis while down"),
                KFIELD(Ragdoll, totalMass, FieldType::Float, 0, 2000, "kg of the whole body (0 = from the density)"),
                inGroup(KFIELD(Ragdoll, powered, FieldType::Bool, 0, 0, "while active the parts follow the animation (strength): it stays up and reacts"), "Powered"),
                inGroup(KFIELD(Ragdoll, strength, FieldType::Float, 0, 1, "how hard powered parts follow the animation"), "Powered"),
                inGroup(KFIELD(Ragdoll, simulate, FieldType::String, 0, 0, "partial: bones (with what hangs below) that simulate; empty = all"), "Powered"),
                inGroup(KFIELD(Ragdoll, hitReactions, FieldType::Bool, 0, 0, "damage makes the struck part give way for a moment"), "Powered"),
                inGroup(KFIELD(Ragdoll, hitTime, FieldType::Float, 0.1f, 3, "seconds a hit reaction lasts"), "Powered")};
    registerComponentType(t);
  }
  registerAnimCommands();
  editorAddPanel("Animation", panelAnimation);
  engine().addUpdateHook(watchHook);
}

}  // namespace kosmos
