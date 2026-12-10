// anim_graph.cpp: anim graph assets (JSON), binding a graph to a model, the state machine, blend spaces, layers,
// events, root motion, motion-driven parameters, the parameter API and the once-per-frame animation pass.
// See anim.h.
#include "anim_internal.h"
#include "script.h"
#include "timeline.h"

#include <algorithm>
#include <cctype>
#include <thread>

namespace kosmos {

// ---- small helpers --------------------------------------------------------------------------------------------------
std::string lowerStr(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
quat fromToQ(vec3 a, vec3 b) {
  a = glm::normalize(a);
  b = glm::normalize(b);
  float d = glm::dot(a, b);
  if (d > 0.99999f) return quat(1, 0, 0, 0);
  if (d < -0.99999f) {
    vec3 ax = glm::cross(vec3(1, 0, 0), a);
    if (glm::length2(ax) < 1e-6f) ax = glm::cross(vec3(0, 0, 1), a);
    return glm::angleAxis(3.14159265f, glm::normalize(ax));
  }
  vec3 c = glm::cross(a, b);
  return glm::normalize(quat(1 + d, c.x, c.y, c.z));
}
static float fract(float x) { return x - std::floor(x); }
static float yawOf(quat q) { return 2.0f * std::atan2(q.y, q.w); }   // twist about +Y
static float wrapPi(float a) {
  while (a > 3.14159265f) a -= 6.2831853f;
  while (a < -3.14159265f) a += 6.2831853f;
  return a;
}
static vec4 chanSample(const AnimChannel& c, float time) {   // as assets.cpp samples (one channel)
  const auto& T = c.times;
  bool cubic = c.interp == Interp::Cubic;
  auto val = [&](size_t k) { return cubic ? c.values[k * 3 + 1] : c.values[k]; };
  if (T.empty()) return vec4(0, 0, 0, 1);
  if (time <= T.front()) return val(0);
  if (time >= T.back()) return val(T.size() - 1);
  size_t k = (size_t)(std::upper_bound(T.begin(), T.end(), time) - T.begin()) - 1;
  float dt = T[k + 1] - T[k];
  float u = dt > 0 ? (time - T[k]) / dt : 0.0f;
  if (c.interp == Interp::Step) return val(k);
  if (cubic) {
    float u2 = u * u, u3 = u2 * u;
    vec4 p0 = c.values[k * 3 + 1], m0 = c.values[k * 3 + 2] * dt, p1 = c.values[(k + 1) * 3 + 1], m1 = c.values[(k + 1) * 3] * dt;
    vec4 r = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
    return c.path == AnimPath::Rotation ? glm::normalize(r) : r;
  }
  vec4 a = val(k), b = val(k + 1);
  if (c.path == AnimPath::Rotation) {
    quat q = glm::slerp(quat(a.w, a.x, a.y, a.z), quat(b.w, b.x, b.y, b.z), u);
    return vec4(q.x, q.y, q.z, q.w);
  }
  return glm::mix(a, b, u);
}

// ---- skeleton -------------------------------------------------------------------------------------------------------
void AnimSkeleton::build(const Model& m) {
  model = &m;
  version = m.version;
  n = (int)m.nodes.size();
  parent.assign(n, -1);
  for (int i = 0; i < n; i++) parent[i] = m.nodes[i].parent;
  order.clear();
  pos.assign(n, -1);
  std::vector<int> stack;
  for (int r = 0; r < n; r++) {
    if (parent[r] >= 0) continue;
    stack.push_back(r);
    while (!stack.empty()) {
      int c = stack.back();
      stack.pop_back();
      if (pos[c] >= 0) continue;
      pos[c] = (int)order.size();
      order.push_back(c);
      auto& ch = m.nodes[c].children;
      for (auto it = ch.rbegin(); it != ch.rend(); ++it)
        if (*it >= 0 && *it < n) stack.push_back(*it);
    }
  }
  for (int i = 0; i < n; i++)   // nodes in a cycle or unreachable: append (their parents may come later; harmless)
    if (pos[i] < 0) pos[i] = (int)order.size(), order.push_back(i);
  end.assign(order.size(), 0);
  for (int i = (int)order.size() - 1; i >= 0; i--) {
    int node = order[i];
    int e = i + 1;
    for (int c : m.nodes[node].children)
      if (c >= 0 && c < n && pos[c] > i) e = std::max(e, end[pos[c]]);
    end[i] = e;
  }
  joint.assign(n, -1);
  if (!m.skins.empty())
    for (size_t j = 0; j < m.skins[0].joints.size(); j++) {
      int nd = m.skins[0].joints[j];
      if (nd >= 0 && nd < n) joint[nd] = (int)j;
    }
  rest.resize(n);
  float lo = 0, hi = 0;
  for (int i = 0; i < n; i++) {
    rest[i] = m.nodes[i].global;
    if (joint[i] >= 0 || m.skins.empty()) lo = std::min(lo, rest[i][3].y), hi = std::max(hi, rest[i][3].y);
  }
  height = std::max(hi - lo, (m.bmax.y - m.bmin.y) / 1.5f * 0.5f);
  if (height <= 1e-6f) height = 1;
}
int AnimSkeleton::find(const std::string& name) const {
  if (name.empty() || !model) return -1;
  for (int i = 0; i < n; i++)
    if (model->nodes[i].name == name) return i;
  std::string l = lowerStr(name);
  for (int i : order)
    if (lowerStr(model->nodes[i].name).find(l) != std::string::npos) return i;
  if (std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    int i = std::stoi(name);
    if (i >= 0 && i < n) return i;
  }
  return -1;
}
bool AnimSkeleton::isAncestor(int a, int b) const {
  if (a < 0 || b < 0) return false;
  int pa = pos[a], pb = pos[b];
  return pb >= pa && pb < end[pa];
}
void animGlobals(const AnimSkeleton& sk, const Pose& p, std::vector<mat4>& g, int from, int to) {
  if ((int)g.size() != sk.n) g.assign(sk.n, mat4(1));
  if (to < 0) to = (int)sk.order.size();
  for (int i = from; i < to; i++) {
    int c = sk.order[i];
    mat4 local = trs(p.t[c], p.r[c], p.s[c]);
    int par = sk.parent[c];
    g[c] = par >= 0 ? g[par] * local : local;
  }
}
void animJoints(const Model& m, const std::vector<mat4>& g, std::vector<mat4>& joints) {
  joints.resize(m.jointCount);
  for (size_t s = 0; s < m.skins.size(); s++) {
    const Skin& sk = m.skins[s];
    int off = s < m.skinOffset.size() ? m.skinOffset[s] : 0;
    for (size_t j = 0; j < sk.joints.size(); j++) joints[off + j] = g[sk.joints[j]] * sk.inverseBind[j];
  }
}

// ---- the asset: JSON <-> AnimGraphDef -------------------------------------------------------------------------------
const char* animParamTypeName(AnimParamType t) {
  static const char* n[] = {"float", "int", "bool", "trigger"};
  return n[(int)t];
}
int AnimGraphDef::findParam(const std::string& n) const {
  for (size_t i = 0; i < params.size(); i++)
    if (params[i].name == n) return (int)i;
  return -1;
}
int AnimGraphDef::findState(int l, const std::string& n) const {
  if (l < 0 || l >= (int)layers.size()) return -1;
  for (size_t i = 0; i < layers[l].states.size(); i++)
    if (layers[l].states[i].name == n) return (int)i;
  return -1;
}
static const char* opName(AnimCondOp o) {
  static const char* n[] = {">", "<", "==", "!=", "true", "false"};
  return n[(int)o];
}
static AnimCondOp opFrom(const std::string& s) {
  if (s == ">" || s == "greater") return AnimCondOp::Greater;
  if (s == "<" || s == "less") return AnimCondOp::Less;
  if (s == "==" || s == "=" || s == "equals") return AnimCondOp::Equal;
  if (s == "!=" || s == "notEqual") return AnimCondOp::NotEqual;
  if (s == "false" || s == "!") return AnimCondOp::IsFalse;
  return AnimCondOp::IsTrue;
}
static vec2 v2(const json& j, vec2 d = vec2(0)) {
  if (j.is_array() && j.size() >= 2) return vec2(j[0].get<float>(), j[1].get<float>());
  return d;
}

bool animGraphFromJson(const json& j, AnimGraphDef& g, std::string& err) {
  try {
    g.rootBone = j.value("rootBone", std::string());
    g.params.clear();
    for (auto& p : j.value("parameters", json::array())) {
      AnimParamDef d;
      d.name = p.value("name", std::string());
      std::string t = p.value("type", std::string("float"));
      d.type = t == "bool" ? AnimParamType::Bool : t == "trigger" ? AnimParamType::Trigger : t == "int" ? AnimParamType::Int : AnimParamType::Float;
      if (p.contains("value")) d.value = p["value"].is_boolean() ? (p["value"].get<bool>() ? 1.0f : 0.0f) : p["value"].get<float>();
      d.source = p.value("source", std::string());
      if (!d.name.empty()) g.params.push_back(d);
    }
    g.layers.clear();
    for (auto& lj : j.value("layers", json::array())) {
      AnimLayerDef L;
      L.name = lj.value("name", std::string("Layer"));
      L.weight = lj.value("weight", 1.0f);
      L.weightParam = lj.value("weightParam", std::string());
      L.blend = lj.value("blend", std::string("override")) == "additive" ? AnimLayerBlend::Additive : AnimLayerBlend::Override;
      for (auto& b : lj.value("mask", json::array())) L.mask.push_back(b.get<std::string>());
      L.entry = lj.value("entry", std::string());
      for (auto& sj : lj.value("states", json::array())) {
        AnimStateDef s;
        s.name = sj.value("name", std::string("State"));
        s.speed = sj.value("speed", 1.0f);
        s.speedParam = sj.value("speedParam", std::string());
        s.loop = sj.value("loop", true);
        s.pos = v2(sj.value("pos", json()));
        const json* bj = nullptr;
        if (sj.contains("blend1d")) s.motion = AnimMotion::Blend1D, bj = &sj["blend1d"];
        else if (sj.contains("blend2d")) s.motion = AnimMotion::Blend2D, bj = &sj["blend2d"];
        else s.clip = sj.value("clip", std::string());
        if (bj) {
          s.paramX = bj->value("param", bj->value("x", std::string()));
          s.paramY = bj->value("y", std::string());
          for (auto& pj : bj->value("points", json::array())) {
            AnimBlendPoint p;
            p.clip = pj.value("clip", std::string());
            p.pos = vec2(pj.value("x", pj.value("value", 0.0f)), pj.value("y", 0.0f));
            p.speed = pj.value("speed", 1.0f);
            p.phase = pj.value("phase", 0.0f);
            s.points.push_back(p);
          }
        }
        L.states.push_back(s);
      }
      for (auto& tj : lj.value("transitions", json::array())) {
        AnimTransitionDef t;
        t.from = tj.value("from", std::string("*"));
        t.to = tj.value("to", std::string());
        t.duration = tj.value("duration", 0.25f);
        t.exitTime = tj.value("exitTime", -1.0f);
        t.offset = tj.value("offset", 0.0f);
        t.syncPhase = tj.value("syncPhase", false);
        t.interruptible = tj.value("interruptible", true);
        t.toSelf = tj.value("toSelf", false);
        for (auto& cj : tj.value("conditions", json::array())) {
          AnimCondition c;
          c.param = cj.value("param", std::string());
          c.op = opFrom(cj.value("op", std::string(cj.contains("value") ? ">" : "true")));
          c.value = cj.contains("value") ? (cj["value"].is_boolean() ? (cj["value"].get<bool>() ? 1.0f : 0.0f) : cj["value"].get<float>()) : 0.0f;
          t.conditions.push_back(c);
        }
        L.transitions.push_back(t);
      }
      g.layers.push_back(std::move(L));
    }
    g.events.clear();
    for (auto& ej : j.value("events", json::array())) {
      AnimEventDef e;
      e.clip = ej.value("clip", std::string());
      e.time = ej.value("time", 0.0f);
      e.name = ej.value("name", std::string("event"));
      e.data = ej.value("data", std::string());
      g.events.push_back(e);
    }
    if (g.layers.empty()) g.layers.push_back(AnimLayerDef{});
    return true;
  } catch (std::exception& ex) {
    err = ex.what();
    return false;
  }
}

json animGraphToJson(const AnimGraphDef& g) {
  json j = json::object();
  if (!g.rootBone.empty()) j["rootBone"] = g.rootBone;
  json ps = json::array();
  for (auto& p : g.params) {
    json pj{{"name", p.name}, {"type", animParamTypeName(p.type)}};
    if (p.type == AnimParamType::Bool) pj["value"] = p.value != 0;
    else if (p.type != AnimParamType::Trigger) pj["value"] = p.value;
    if (!p.source.empty()) pj["source"] = p.source;
    ps.push_back(pj);
  }
  j["parameters"] = ps;
  json ls = json::array();
  for (auto& L : g.layers) {
    json lj{{"name", L.name}, {"weight", L.weight}};
    if (!L.weightParam.empty()) lj["weightParam"] = L.weightParam;
    if (L.blend == AnimLayerBlend::Additive) lj["blend"] = "additive";
    if (!L.mask.empty()) lj["mask"] = L.mask;
    if (!L.entry.empty()) lj["entry"] = L.entry;
    json ss = json::array();
    for (auto& s : L.states) {
      json sj{{"name", s.name}};
      if (s.motion == AnimMotion::Clip) sj["clip"] = s.clip;
      else {
        json pts = json::array();
        for (auto& p : s.points) {
          json pj{{"clip", p.clip}, {"x", p.pos.x}};
          if (s.motion == AnimMotion::Blend2D) pj["y"] = p.pos.y;
          if (p.speed != 1) pj["speed"] = p.speed;
          if (p.phase != 0) pj["phase"] = p.phase;
          pts.push_back(pj);
        }
        if (s.motion == AnimMotion::Blend1D) sj["blend1d"] = {{"param", s.paramX}, {"points", pts}};
        else sj["blend2d"] = {{"x", s.paramX}, {"y", s.paramY}, {"points", pts}};
      }
      if (s.speed != 1) sj["speed"] = s.speed;
      if (!s.speedParam.empty()) sj["speedParam"] = s.speedParam;
      if (!s.loop) sj["loop"] = false;
      sj["pos"] = {std::round(s.pos.x), std::round(s.pos.y)};
      ss.push_back(sj);
    }
    lj["states"] = ss;
    json ts = json::array();
    for (auto& t : L.transitions) {
      json tj{{"from", t.from}, {"to", t.to}, {"duration", t.duration}};
      if (t.exitTime >= 0) tj["exitTime"] = t.exitTime;
      if (t.offset != 0) tj["offset"] = t.offset;
      if (t.syncPhase) tj["syncPhase"] = true;
      if (!t.interruptible) tj["interruptible"] = false;
      if (t.toSelf) tj["toSelf"] = true;
      json cs = json::array();
      for (auto& c : t.conditions) {
        json cj{{"param", c.param}, {"op", opName(c.op)}};
        if (c.op != AnimCondOp::IsTrue && c.op != AnimCondOp::IsFalse) cj["value"] = c.value;
        cs.push_back(cj);
      }
      if (!cs.empty()) tj["conditions"] = cs;
      ts.push_back(tj);
    }
    lj["transitions"] = ts;
    ls.push_back(lj);
  }
  j["layers"] = ls;
  json es = json::array();
  for (auto& e : g.events) {
    json ej{{"clip", e.clip}, {"time", std::round(e.time * 1000) / 1000}, {"name", e.name}};
    if (!e.data.empty()) ej["data"] = e.data;
    es.push_back(ej);
  }
  j["events"] = es;
  return j;
}

// ---- the asset cache (hot reload by file time) ----------------------------------------------------------------------
static std::unordered_map<std::string, AnimGraphRef>& graphCache() {
  static std::unordered_map<std::string, AnimGraphRef> c;
  return c;
}
static u64 g_graphVersion = 1;   // global counter: a reloaded graph never reuses an old version
static std::string absPath(const std::string& p) { return assets().resolve(p); }

static bool loadGraphFile(AnimGraphDef& g) {
  json j;
  std::string file = absPath(g.path);
  if (!loadJson(file, j)) return false;
  AnimGraphDef tmp;
  std::string err;
  if (!animGraphFromJson(j, tmp, err)) {
    KERR("anim graph %s: %s", g.path.c_str(), err.c_str());
    return false;
  }
  tmp.path = g.path;
  tmp.mtime = fileMTime(file);
  tmp.version = ++g_graphVersion;
  g = std::move(tmp);
  return true;
}
AnimGraphRef animGraphAsset(const std::string& path) {
  if (path.empty()) return nullptr;
  auto& c = graphCache();
  auto it = c.find(path);
  if (it != c.end() && it->second) return it->second;
  auto g = std::make_shared<AnimGraphDef>();
  g->path = path;
  if (!loadGraphFile(*g)) {
    KWARN("anim graph %s: cannot read it (create it with anim.newgraph or the Animation panel)", path.c_str());
    return nullptr;
  }
  KLOG("anim graph %s: %d parameters, %d layers, %d events", path.c_str(), (int)g->params.size(), (int)g->layers.size(), (int)g->events.size());
  c[path] = g;
  return g;
}
bool animGraphSave(AnimGraphDef& g) {
  std::string file = absPath(g.path);
  if (!writeFile(file, animGraphToJson(g).dump(2) + "\n")) return false;
  g.mtime = fileMTime(file);
  return true;
}
void animGraphEdited(AnimGraphDef& g) { g.version = ++g_graphVersion; }
static void hotReloadGraphs() {
  static double last = 0;
  double now = nowSeconds();
  if (now - last < 0.5) return;
  last = now;
  for (auto& [p, g] : graphCache()) {
    if (!g) continue;
    i64 mt = fileMTime(absPath(p));
    if (mt && mt != g->mtime) {
      if (loadGraphFile(*g)) KLOG("anim graph %s reloaded", p.c_str());
      else g->mtime = mt;
    }
  }
}

AnimGraphDef animGraphDefault(const Model& m) {
  AnimGraphDef g;
  auto findClip = [&](std::initializer_list<const char*> keys) -> std::string {
    for (const char* k : keys)
      for (auto& c : m.clips)
        if (lowerStr(c.name).find(k) != std::string::npos) return c.name;
    return "";
  };
  std::string idle = findClip({"idle", "survey", "stand", "breath"}), walk = findClip({"walk"}), run = findClip({"run", "sprint", "jog"});
  g.params.push_back({"speed", AnimParamType::Float, 0, "speed"});
  AnimLayerDef L;
  if (!walk.empty() || !run.empty()) {
    AnimStateDef s;
    s.name = "Locomotion";
    s.motion = AnimMotion::Blend1D;
    s.paramX = "speed";
    if (!idle.empty()) s.points.push_back({idle, vec2(0, 0), 1, 0});
    if (!walk.empty()) s.points.push_back({walk, vec2(1.2f, 0), 1, 0});
    if (!run.empty()) s.points.push_back({run, vec2(4.0f, 0), 1, 0});
    s.pos = vec2(40, 40);
    L.states.push_back(s);
  }
  float x = 40;
  for (auto& c : m.clips) {   // every clip also gets a state of its own
    AnimStateDef s;
    s.name = c.name;
    s.clip = c.name;
    s.pos = vec2(x, 160);
    x += 150;
    L.states.push_back(s);
  }
  if (!L.states.empty()) L.entry = L.states[0].name;
  g.layers.push_back(L);
  return g;
}

// ---- binding a graph to a model -------------------------------------------------------------------------------------
AnimInstance& animInstance(Animator& an) {
  if (!an.inst) an.inst = std::make_shared<AnimInstance>();
  return *an.inst;
}
const Model* animModel(Entity& e) {
  MeshRenderer* mr = e.get<MeshRenderer>();
  if (!mr) return nullptr;
  if (!mr->ref || mr->ref->path != mr->model) mr->resolve();
  return mr->ref && mr->ref->ready() && !mr->ref->nodes.empty() ? mr->ref.get() : nullptr;
}

bool animBind(AnimInstance& in, Animator& an, const Model& m) {
  if (in.sk.model != &m || in.sk.version != m.version) {
    in.sk.build(m);
    in.bound = false;
    restPose(m, in.tmp);
    restPose(m, in.acc);
    restPose(m, in.base);
    restPose(m, in.ref);
    restPose(m, in.final);
    for (auto& L : in.layers) L.hasOut = false, L.frozen = false;
  }
  if (an.graph.empty()) {
    in.def.reset();
    in.defPath.clear();
    in.bound = false;
    return false;
  }
  if (!in.def || in.defPath != an.graph) {
    in.defPath = an.graph;
    in.def = animGraphAsset(an.graph);
    in.bound = false;
    if (!in.def) return false;
  }
  if (in.bound && in.defVersion == in.def->version) return true;
  const AnimGraphDef& G = *in.def;
  BoundGraph bg;
  auto pidx = [&](const std::string& n) { return G.findParam(n); };
  // root motion bone: named, else the topmost node with translation keys
  bg.rootNode = G.rootBone.empty() ? -1 : in.sk.find(G.rootBone);
  if (bg.rootNode < 0) {
    int best = 1 << 30;
    for (auto& c : m.clips)
      for (auto& ch : c.channels)
        if (ch.path == AnimPath::Translation && ch.node >= 0 && ch.node < in.sk.n && in.sk.pos[ch.node] < best) best = in.sk.pos[ch.node], bg.rootNode = ch.node;
  }
  if (bg.rootNode >= 0) {
    int par = in.sk.parent[bg.rootNode];
    mat4 pg = par >= 0 ? in.sk.rest[par] : mat4(1);
    bg.rootParentLinear = mat3(pg);
    bg.rootParentPos = vec3(pg[3]);
    bg.rootParentRot = rotOf(pg);
  }
  bg.clips.resize(m.clips.size());
  for (size_t ci = 0; ci < m.clips.size(); ci++) {
    BoundClip& bc = bg.clips[ci];
    for (size_t k = 0; k < m.clips[ci].channels.size(); k++) {
      auto& ch = m.clips[ci].channels[k];
      if (ch.node != bg.rootNode || ch.times.empty()) continue;
      if (ch.path == AnimPath::Translation) bc.rootT = (int)k;
      if (ch.path == AnimPath::Rotation) bc.rootR = (int)k;
    }
    for (size_t e = 0; e < G.events.size(); e++)
      if (G.events[e].clip == m.clips[ci].name) bc.events.push_back({G.events[e].time, (int)e});
    std::sort(bc.events.begin(), bc.events.end(), [](auto& a, auto& b) { return a.time < b.time; });
  }
  for (auto& L : G.layers) {
    BoundLayer bl;
    bl.blend = L.blend;
    bl.weight = L.weight;
    bl.weightParam = L.weightParam.empty() ? -1 : pidx(L.weightParam);
    for (auto& s : L.states) {
      BoundState bs;
      bs.motion = s.motion;
      bs.speed = s.speed;
      bs.loop = s.loop;
      bs.speedParam = s.speedParam.empty() ? -1 : pidx(s.speedParam);
      if (s.motion == AnimMotion::Clip) bs.pts.push_back({m.clipIndex(s.clip), vec2(0), 1, 0});
      else {
        bs.px = pidx(s.paramX);
        bs.py = pidx(s.paramY);
        for (auto& p : s.points) bs.pts.push_back({m.clipIndex(p.clip), p.pos, std::max(p.speed, 0.01f), p.phase});
        if (s.motion == AnimMotion::Blend1D) std::stable_sort(bs.pts.begin(), bs.pts.end(), [](auto& a, auto& b) { return a.pos.x < b.pos.x; });
      }
      bl.states.push_back(bs);
    }
    bl.entry = std::max(0, G.findState((int)(&L - G.layers.data()), L.entry));
    for (auto& t : L.transitions) {
      BoundTransition bt;
      int li = (int)(&L - G.layers.data());
      bt.from = t.from == "*" || t.from.empty() ? -1 : G.findState(li, t.from);
      bt.to = G.findState(li, t.to);
      if (bt.to < 0 || (bt.from < 0 && !(t.from == "*" || t.from.empty()))) continue;
      bt.duration = t.duration;
      bt.exitTime = t.exitTime;
      bt.offset = t.offset;
      bt.syncPhase = t.syncPhase;
      bt.interruptible = t.interruptible;
      bt.toSelf = t.toSelf;
      bool ok = true;
      for (auto& c : t.conditions) {
        int pi = pidx(c.param);
        if (pi < 0) { ok = false; break; }   // a condition on a missing parameter never holds
        bt.conds.push_back({pi, c.op, c.value, G.params[pi].type == AnimParamType::Trigger});
      }
      if (ok) bl.trans.push_back(bt);
    }
    // any-state transitions first (they win), then in file order
    std::stable_partition(bl.trans.begin(), bl.trans.end(), [](auto& t) { return t.from < 0; });
    if (!L.mask.empty()) {
      bl.mask.assign(in.sk.n, 0.0f);
      for (auto& b : L.mask) {
        int nd = in.sk.find(b);
        if (nd < 0) continue;
        for (int i = in.sk.pos[nd]; i < in.sk.end[in.sk.pos[nd]]; i++) bl.mask[in.sk.order[i]] = 1;
      }
    }
    bg.layers.push_back(std::move(bl));
  }
  // parameters keep their values (by name) across re-binds; values set before binding apply now
  std::vector<float> vals(G.params.size());
  for (size_t i = 0; i < G.params.size(); i++) vals[i] = G.params[i].type == AnimParamType::Trigger ? 0.0f : G.params[i].value;
  for (auto& [n, v] : in.pending) {
    int i = G.findParam(n);
    if (i >= 0) vals[i] = v;
  }
  in.pending.clear();
  // layer state: keep the state playing (by index when still valid)
  in.layers.resize(bg.layers.size());
  for (size_t l = 0; l < bg.layers.size(); l++) {
    LayerRt& L = in.layers[l];
    if (L.cur.state >= (int)bg.layers[l].states.size()) L.cur.state = -1;
    if (L.prev.state >= (int)bg.layers[l].states.size()) L.prev.state = -1, L.fading = false;
    L.trans = -1;
  }
  if (in.values.size() == vals.size() && in.bound) {   // same parameter count: an edit, keep what code set
    for (size_t i = 0; i < vals.size(); i++)
      if (G.params[i].source.empty()) vals[i] = in.values[i];
  }
  in.values = std::move(vals);
  in.bg = std::move(bg);
  in.defVersion = G.version;
  in.bound = true;
  return true;
}

// ---- parameters -----------------------------------------------------------------------------------------------------
static AnimInstance* instOf(u32 entity, Animator** anOut = nullptr) {
  Entity* e = engine().scene.get(entity);
  Animator* an = e ? e->get<Animator>() : nullptr;
  if (!an) return nullptr;
  if (anOut) *anOut = an;
  return &animInstance(*an);
}
static bool setParamIn(AnimInstance* in, const std::string& name, float v) {
  if (in->bound && in->def) {
    int i = in->def->findParam(name);
    if (i < 0 || i >= (int)in->values.size()) return false;
    in->values[i] = in->def->params[i].type == AnimParamType::Int ? std::round(v) : v;
    return true;
  }
  for (auto& [n, val] : in->pending)
    if (n == name) return val = v, true;
  in->pending.push_back({name, v});
  return true;
}
static bool setParam(u32 entity, const std::string& name, float v) {
  AnimInstance* in = instOf(entity);
  return in && setParamIn(in, name, v);
}
bool animSetFloat(u32 e, const std::string& p, float v) { return setParam(e, p, v); }
bool animSetInt(u32 e, const std::string& p, int v) { return setParam(e, p, (float)v); }
bool animSetBool(u32 e, const std::string& p, bool v) { return setParam(e, p, v ? 1.0f : 0.0f); }
bool animTrigger(u32 e, const std::string& p) {
  AnimInstance* in = instOf(e);
  if (!in || !setParamIn(in, p, 1.0f)) return false;
  in->trigFired[p]++;   // (the count travels: copies on other machines fire it too)
  return true;
}
bool animResetTrigger(u32 e, const std::string& p) { return setParam(e, p, 0.0f); }
float animGetFloat(u32 e, const std::string& p) {
  AnimInstance* in = instOf(e);
  if (!in || !in->bound || !in->def) return 0;
  int i = in->def->findParam(p);
  return i >= 0 && i < (int)in->values.size() ? in->values[i] : 0.0f;
}
std::string animState(u32 e, int layer) {
  AnimInstance* in = instOf(e);
  if (!in || !in->bound || layer < 0 || layer >= (int)in->layers.size() || layer >= (int)in->def->layers.size()) return "";
  int s = in->layers[layer].cur.state;
  return s >= 0 && s < (int)in->def->layers[layer].states.size() ? in->def->layers[layer].states[s].name : "";
}
float animStateTime(u32 e, int layer) {
  AnimInstance* in = instOf(e);
  return in && layer >= 0 && layer < (int)in->layers.size() ? in->layers[layer].cur.u : 0.0f;
}
bool animInTransition(u32 e, int layer) {
  AnimInstance* in = instOf(e);
  return in && layer >= 0 && layer < (int)in->layers.size() && in->layers[layer].fading;
}
static void startState(LayerRt& L, int to, float duration, float u, int trans) {
  if (duration <= 0 || L.cur.state < 0) {
    L.fading = L.frozen = false;
    L.prev.state = -1;
  } else if (L.fading && L.hasOut) {   // cut into a running cross-fade: blend out of what is on screen now
    L.frozenPose = L.out;
    L.frozen = true;
    L.prev.state = -1;
    L.fading = true;
  } else {
    L.prev = L.cur;
    L.frozen = false;
    L.fading = true;
  }
  L.cur.state = to;
  L.cur.u = u;
  L.cur.prevU = u - 1e-5f;
  L.fade = 0;
  L.fadeDur = std::max(duration, 1e-4f);
  L.trans = trans;
  if (duration <= 0) L.fade = 1;
}
bool animPlay(u32 e, const std::string& state, float crossfade, int layer) {
  AnimInstance* in = instOf(e);
  if (!in || !in->bound || layer < 0 || layer >= (int)in->layers.size()) return false;
  int s = in->def->findState(layer, state);
  if (s < 0) return false;
  startState(in->layers[layer], s, crossfade, 0, -1);
  in->playFired++, in->playState = state, in->playLayer = layer, in->playFade = crossfade;   // (travels like triggers)
  return true;
}
bool animSetLayerWeight(u32 e, int layer, float w) {
  AnimInstance* in = instOf(e);
  if (!in || layer < 0) return false;
  if (layer >= (int)in->layers.size()) in->layers.resize(layer + 1);
  in->layers[layer].weight = w;
  return true;
}
const std::vector<AnimEvent>& animEvents(u32 e) {
  static const std::vector<AnimEvent> none;
  AnimInstance* in = instOf(e);
  return in ? in->events : none;
}
vec3 animRootVelocity(u32 e) {
  AnimInstance* in = instOf(e);
  return in ? in->rootVel : vec3(0);
}
float animRootTurnRate(u32 e) {
  AnimInstance* in = instOf(e);
  return in ? in->rootTurn : 0.0f;
}
bool animRootMotionMove(u32 entity, vec3& v, float* turn) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  if (!e) return false;
  auto use = [&](Entity* x) {
    Animator* an = x ? x->get<Animator>() : nullptr;
    if (!an || an->rootMotion == RootMotion::Off || an->graph.empty() || !an->inst || !an->inst->bound || an->inst->bg.rootNode < 0) return false;
    if (animRagdollDown(x->id)) return false;
    v = an->inst->rootVel;
    if (turn) *turn = an->inst->rootTurn;
    return true;
  };
  if (use(e)) return true;
  for (u32 c : e->children)
    if (use(sc.get(c))) return true;
  return false;
}
bool animIKGoal(u32 e, const std::string& bone, dvec3 p, float w, const dquat* r) {
  AnimInstance* in = instOf(e);
  if (!in) return false;
  auto it = std::find_if(in->goals.begin(), in->goals.end(), [&](auto& g) { return g.bone == bone; });
  if (w <= 0) {
    if (it != in->goals.end()) in->goals.erase(it);
    return true;
  }
  if (it == in->goals.end()) it = in->goals.insert(in->goals.end(), IKGoal{bone});
  it->pos = p;
  it->weight = std::min(w, 1.0f);
  it->hasRot = r != nullptr;
  if (r) it->rot = *r;
  return true;
}
bool animLookAt(u32 e, dvec3 p, float w) {
  AnimInstance* in = instOf(e);
  if (!in) return false;
  in->lookPoint = p;
  in->lookWeight = std::clamp(w, 0.0f, 1.0f);
  return true;
}

void Animator::save(json& j) const {
  if (!inst) return;
  // triggers fired and state jumps (animPlay) as counters: a copy on another machine fires what it has not seen
  if (!inst->trigFired.empty()) {
    json t = json::object();
    for (auto& [k, n] : inst->trigFired) t[k] = n;
    j["trig"] = t;
  }
  if (inst->playFired) j["play"] = json::array({inst->playFired, inst->playState, inst->playLayer, inst->playFade});
  if (!inst->bound || !inst->def) return;
  json p = json::object();
  for (size_t i = 0; i < inst->def->params.size() && i < inst->values.size(); i++) {
    auto& d = inst->def->params[i];
    if (d.type == AnimParamType::Trigger || !d.source.empty() || inst->values[i] == d.value) continue;
    p[d.name] = inst->values[i];
  }
  if (!p.empty()) j["params"] = p;
}
void Animator::load(Scene&, const json& j) {
  AnimInstance& in = animInstance(*this);
  // another machine's copy (network): fire the triggers and jumps its owner fired since the last counters we read;
  // anything else (scene loads, undo, the owner's own data) only takes the counters as the baseline
  // (a copy already animating here counts a counter it never saw as 0; one that just arrived takes them as they are)
  bool remote = entity && engine().simulates && !engine().simulates(*entity);
  if (auto t = j.find("trig"); t != j.end() && t->is_object())
    for (auto& [k, v] : t->items()) {
      u32 n = v.is_number_unsigned() ? v.get<u32>() : v.is_number() ? (u32)std::max(0.0, v.get<double>()) : 0;
      auto seen = in.trigSeen.find(k);
      u32 was = seen != in.trigSeen.end() ? seen->second : in.bound ? 0 : n;
      if (remote && n > was) setParamIn(&in, k, 1.0f);
      in.trigSeen[k] = n;
      if (!remote) in.trigFired[k] = std::max(in.trigFired[k], n);
    }
  if (auto p = j.find("play"); p != j.end() && p->is_array() && p->size() >= 4) {
    u32 n = (*p)[0].is_number() ? (*p)[0].get<u32>() : 0;
    u32 was = in.playSeenInit ? in.playSeen : in.bound ? 0 : n;
    if (remote && n > was) {
      std::string st = (*p)[1].is_string() ? (*p)[1].get<std::string>() : "";
      int layer = (*p)[2].is_number() ? (*p)[2].get<int>() : 0;
      float fade = (*p)[3].is_number() ? (*p)[3].get<float>() : 0.2f;
      if (in.bound && in.def && layer >= 0 && layer < (int)in.layers.size())
        if (int s = in.def->findState(layer, st); s >= 0) startState(in.layers[layer], s, fade, 0, -1);
    }
    in.playSeen = n, in.playSeenInit = true;
    if (!remote) in.playFired = std::max(in.playFired, n);
  }
  if (!j.contains("params") || !j["params"].is_object()) return;
  for (auto& [k, v] : j["params"].items()) {
    float f = v.is_boolean() ? (v.get<bool>() ? 1.0f : 0.0f) : v.is_number() ? v.get<float>() : 0.0f;
    if (in.bound && in.def) {
      int i = in.def->findParam(k);
      if (i >= 0 && i < (int)in.values.size()) in.values[i] = f;
    } else {
      in.pending.push_back({k, f});
    }
  }
}

// ---- evaluation -----------------------------------------------------------------------------------------------------
void animComputeWeights(const AnimInstance& in, const BoundState& st, std::vector<float>& w) {
  size_t n = st.pts.size();
  w.assign(n, 0.0f);
  if (n == 0) return;
  if (st.motion == AnimMotion::Clip || n == 1) {
    w[0] = 1;
    return;
  }
  float x = st.px >= 0 && st.px < (int)in.values.size() ? in.values[st.px] : 0.0f;
  if (st.motion == AnimMotion::Blend1D) {
    if (x <= st.pts.front().pos.x) { w.front() = 1; return; }
    if (x >= st.pts.back().pos.x) { w.back() = 1; return; }
    for (size_t i = 0; i + 1 < n; i++) {
      float a = st.pts[i].pos.x, b = st.pts[i + 1].pos.x;
      if (x >= a && x <= b) {
        float u = b > a ? (x - a) / (b - a) : 0.0f;
        w[i] = 1 - u;
        w[i + 1] = u;
        return;
      }
    }
    return;
  }
  // 2D: freeform cartesian gradient band interpolation
  vec2 p(x, st.py >= 0 && st.py < (int)in.values.size() ? in.values[st.py] : 0.0f);
  float total = 0;
  for (size_t i = 0; i < n; i++) {
    float wi = 1;
    vec2 pi = st.pts[i].pos;
    for (size_t j = 0; j < n && wi > 0; j++) {
      if (j == i) continue;
      vec2 ij = st.pts[j].pos - pi;
      float l2 = glm::dot(ij, ij);
      if (l2 < 1e-9f) continue;
      wi = std::min(wi, std::clamp(1 - glm::dot(p - pi, ij) / l2, 0.0f, 1.0f));
    }
    w[i] = wi;
    total += wi;
  }
  if (total > 1e-6f)
    for (auto& v : w) v /= total;
  else w[0] = 1;
}

// seconds per cycle of a state with these weights (blend spaces: the weighted mean, so clips stay in sync)
static float cycleDuration(const Model& m, const BoundState& st, const std::vector<float>& w) {
  float d = 0, tw = 0;
  for (size_t i = 0; i < st.pts.size(); i++) {
    int c = st.pts[i].clip;
    if (c < 0 || w[i] <= 0) continue;
    d += w[i] * m.clips[c].duration / st.pts[i].speed;
    tw += w[i];
  }
  return tw > 0 && d > 1e-4f ? d / tw : 1.0f;
}
float animStateDuration(AnimInstance& in, const Model& m, int layer, int state) {
  if (!in.bound || layer < 0 || layer >= (int)in.bg.layers.size() || state < 0 || state >= (int)in.bg.layers[layer].states.size()) return 1;
  const BoundState& st = in.bg.layers[layer].states[state];
  std::vector<float> w;
  animComputeWeights(in, st, w);
  return cycleDuration(m, st, w);
}
static float pointPhase(const BoundState& st, const BoundPoint& p, float u) {
  return st.loop ? fract(u + p.phase) : std::clamp(u + p.phase, 0.0f, 1.0f);
}

struct RootAcc {
  vec3 d{0}, ref{0};
  float yaw = 0, refYaw = 0, w = 0;
};

// one state's pose into dst (scratch: per-clip samples). Root motion of its clips adds into ra (weighted by sw).
static void sampleState(AnimInstance& in, const Model& m, const BoundState& st, const StatePlay& sp, Pose& dst, Pose& scratch,
                        RootAcc* ra, float sw) {
  std::vector<float>& w = in.wts;
  animComputeWeights(in, st, w);
  const Pose& rest = in.ref;   // (rest pose, kept untouched)
  int cnt = 0, single = -1;
  for (size_t i = 0; i < w.size(); i++)
    if (w[i] > 1e-4f && st.pts[i].clip >= 0) cnt++, single = (int)i;
  size_t n = rest.t.size();
  if (cnt <= 1) {
    dst.t = rest.t, dst.r = rest.r, dst.s = rest.s, dst.w = rest.w;
    if (single >= 0) {
      const AnimClip& c = m.clips[st.pts[single].clip];
      sampleClip(c, pointPhase(st, st.pts[single], sp.u) * c.duration, dst);
    }
  } else {
    dst.t.assign(n, vec3(0));
    dst.s.assign(n, vec3(0));
    dst.r.assign(n, quat(0, 0, 0, 0));
    dst.w.assign(rest.w.size(), 0.0f);
    for (size_t i = 0; i < w.size(); i++) {
      if (w[i] <= 1e-4f || st.pts[i].clip < 0) continue;
      const AnimClip& c = m.clips[st.pts[i].clip];
      scratch.t = rest.t, scratch.r = rest.r, scratch.s = rest.s, scratch.w = rest.w;
      sampleClip(c, pointPhase(st, st.pts[i], sp.u) * c.duration, scratch);
      float wi = w[i];
      for (size_t k = 0; k < dst.w.size() && k < scratch.w.size(); k++) dst.w[k] += scratch.w[k] * wi;   // (blend shapes)
      for (size_t k = 0; k < n; k++) {
        dst.t[k] += scratch.t[k] * wi;
        dst.s[k] += scratch.s[k] * wi;
        quat q = scratch.r[k];
        if (glm::dot(dst.r[k], q) < 0) q = -q;
        dst.r[k] = dst.r[k] + q * wi;
      }
    }
    for (size_t k = 0; k < n; k++) {
      float l = glm::length(dst.r[k]);
      dst.r[k] = l > 1e-6f ? dst.r[k] / l : rest.r[k];
    }
  }
  if (!ra || in.bg.rootNode < 0) return;
  for (size_t i = 0; i < w.size(); i++) {   // root motion: each clip's root travel between last frame and now
    if (w[i] <= 1e-4f || st.pts[i].clip < 0) continue;
    const BoundClip& bc = in.bg.clips[st.pts[i].clip];
    const AnimClip& c = m.clips[st.pts[i].clip];
    float a = pointPhase(st, st.pts[i], sp.prevU), b = pointPhase(st, st.pts[i], sp.u);
    bool wrapped = st.loop && std::floor(sp.u + st.pts[i].phase) > std::floor(sp.prevU + st.pts[i].phase);
    float ww = w[i] * sw;
    if (bc.rootT >= 0) {
      const AnimChannel& ch = c.channels[bc.rootT];
      vec3 d = vec3(chanSample(ch, b * c.duration)) - vec3(chanSample(ch, a * c.duration));
      if (wrapped) d += vec3(chanSample(ch, c.duration)) - vec3(chanSample(ch, 0));
      ra->d += d * ww;
      ra->ref += vec3(chanSample(ch, 0)) * ww;
    } else ra->ref += rest.t[in.bg.rootNode] * ww;
    if (bc.rootR >= 0) {
      const AnimChannel& ch = c.channels[bc.rootR];
      auto yawAt = [&](float t) {
        vec4 v = chanSample(ch, t);
        return yawOf(in.bg.rootParentRot * quat(v.w, v.x, v.y, v.z));
      };
      float d = wrapPi(yawAt(b * c.duration) - yawAt(a * c.duration));
      if (wrapped) d += wrapPi(yawAt(c.duration) - yawAt(0));
      ra->yaw += d * ww;
      ra->refYaw += yawAt(0) * ww;
    } else ra->refYaw += yawOf(in.bg.rootParentRot * rest.r[in.bg.rootNode]) * ww;
    ra->w += ww;
  }
}

static bool condHolds(const AnimInstance& in, const BoundCond& c) {
  float v = c.param >= 0 && c.param < (int)in.values.size() ? in.values[c.param] : 0.0f;
  switch (c.op) {
    case AnimCondOp::Greater: return v > c.value;
    case AnimCondOp::Less: return v < c.value;
    case AnimCondOp::Equal: return std::abs(v - c.value) < 1e-4f;
    case AnimCondOp::NotEqual: return std::abs(v - c.value) >= 1e-4f;
    case AnimCondOp::IsTrue: return v != 0;
    case AnimCondOp::IsFalse: return v == 0;
  }
  return false;
}
static bool exitReached(const StatePlay& sp, float e, bool loop) {
  if (!loop || e >= 1) return sp.u >= e;
  if (sp.u < e) return false;
  return sp.prevU < e || std::floor(sp.u - e) > std::floor(sp.prevU - e);
}

static void advance(AnimInstance& in, const Model& m, const BoundLayer& B, StatePlay& sp, float dt) {
  sp.prevU = sp.u;
  if (sp.state < 0) return;
  const BoundState& st = B.states[sp.state];
  animComputeWeights(in, st, in.wts);
  float dur = cycleDuration(m, st, in.wts);
  float mul = st.speed * (st.speedParam >= 0 && st.speedParam < (int)in.values.size() ? in.values[st.speedParam] : 1.0f);
  sp.dur = dur;
  sp.u += dt * mul / dur;
  if (!st.loop) sp.u = std::clamp(sp.u, 0.0f, 1.0f);
  if (sp.u < 0 && st.loop) sp.u += std::ceil(-sp.u), sp.prevU = sp.u;   // playing backwards: keep it positive
}

// motion -> parameters with a source
static void motionSources(AnimInstance& in, Entity& e, double dt) {
  if (!in.def || dt <= 0) return;
  bool any = false;
  for (auto& p : in.def->params) any |= !p.source.empty();
  if (!any) return;
  Scene& sc = engine().scene;
  u32 frame = animFrameOf(sc, e);
  WorldXf fx = sc.world(frame), xf = sc.world(&e);
  dvec3 pos = fx.toLocal(xf.pos);
  dquat rot = glm::inverse(fx.rot) * xf.rot;
  if (!in.haveLast || glm::distance(pos, in.lastPos) > 20) {
    in.haveLast = true;
    in.lastPos = pos;
    in.lastRot = rot;
    in.vel = vec3(0);
    in.turnRate = 0;
  }
  dvec3 upW = animUpAt(sc, e, xf);
  vec3 up = vec3(glm::inverse(fx.rot) * upW);
  vec3 v = vec3((pos - in.lastPos) / dt);
  vec3 f0 = vec3(in.lastRot * dvec3(0, 0, 1)), f1 = vec3(rot * dvec3(0, 0, 1));
  f0 -= up * glm::dot(f0, up), f1 -= up * glm::dot(f1, up);
  float turn = 0;
  if (glm::length2(f0) > 1e-8f && glm::length2(f1) > 1e-8f) {
    f0 = glm::normalize(f0), f1 = glm::normalize(f1);
    turn = std::atan2(glm::dot(glm::cross(f0, f1), up), glm::dot(f0, f1)) / (float)dt;
  }
  float k = 1 - std::exp(-(float)dt * 12.0f);
  in.vel += (v - in.vel) * k;
  in.turnRate += (turn - in.turnRate) * k;
  in.lastPos = pos;
  in.lastRot = rot;
  vec3 vh = in.vel - up * glm::dot(in.vel, up);
  vec3 fwd = f1, right = glm::length2(f1) > 0 ? glm::cross(f1, up) : vec3(0);
  float fs = glm::dot(vh, fwd), ss = glm::dot(vh, right), spd = glm::length(vh);
  for (size_t i = 0; i < in.def->params.size() && i < in.values.size(); i++) {
    const std::string& s = in.def->params[i].source;
    if (s.empty()) continue;
    float val = 0;
    if (s == "speed") val = spd < 0.02f ? 0.0f : spd;
    else if (s == "forwardSpeed") val = fs;
    else if (s == "sideSpeed") val = ss;
    else if (s == "direction") val = spd < 0.05f ? 0.0f : glm::degrees(std::atan2(ss, fs));
    else if (s == "turnRate") val = glm::degrees(in.turnRate);
    else if (s == "verticalSpeed") val = glm::dot(in.vel, up);
    else if (s == "grounded") {
      Character* ch = engine().character(e.id, false);
      if (!ch && e.parent) ch = engine().character(e.parent, false);
      val = !ch || ch->onGround() ? 1.0f : 0.0f;
    } else continue;
    in.values[i] = val;
  }
}

static void stepMachine(AnimInstance& in, const Model& m, size_t l, float dt) {
  const BoundLayer& B = in.bg.layers[l];
  LayerRt& L = in.layers[l];
  if (B.states.empty()) return;
  if (L.cur.state < 0 || L.cur.state >= (int)B.states.size()) startState(L, std::min(B.entry, (int)B.states.size() - 1), 0, 0, -1);
  advance(in, m, B, L.cur, dt);
  if (L.fading) {
    if (!L.frozen) advance(in, m, B, L.prev, dt);
    L.fade += dt / L.fadeDur;
    if (L.fade >= 1) L.fading = L.frozen = false, L.prev.state = -1, L.trans = -1, L.fade = 1;
  }
  if (L.fading && L.trans >= 0 && L.trans < (int)B.trans.size() && !B.trans[L.trans].interruptible) return;
  for (size_t ti = 0; ti < B.trans.size(); ti++) {
    const BoundTransition& t = B.trans[ti];
    if (t.from >= 0 && t.from != L.cur.state) continue;
    if (t.from < 0 && t.to == L.cur.state && !t.toSelf) continue;
    if (L.fading && L.trans == (int)ti) continue;
    if (t.exitTime < 0 && t.conds.empty()) continue;
    bool ok = true;
    for (auto& c : t.conds) ok = ok && condHolds(in, c);
    if (!ok) continue;
    if (t.exitTime >= 0 && !exitReached(L.cur, t.exitTime, B.states[L.cur.state].loop)) continue;
    for (auto& c : t.conds)
      if (c.trigger) in.values[c.param] = 0;   // consumed
    float u = t.syncPhase ? fract(L.cur.u) : t.offset;
    startState(L, t.to, t.duration, u, (int)ti);
    break;
  }
}

static void fireEvents(AnimInstance& in, const Model& m, size_t l, Entity& e) {
  const BoundLayer& B = in.bg.layers[l];
  LayerRt& L = in.layers[l];
  const StatePlay* sp = L.fading && L.fade < 0.5f && !L.frozen ? &L.prev : &L.cur;
  if (sp->state < 0 || sp->u == sp->prevU) return;
  float lw = L.weight >= 0 ? L.weight : B.weightParam >= 0 ? in.values[B.weightParam] : B.weight;
  if (l > 0 && lw <= 0.01f) return;   // a layer that is not showing fires nothing
  const BoundState& st = B.states[sp->state];
  animComputeWeights(in, st, in.wts);
  int best = -1;
  for (size_t i = 0; i < in.wts.size(); i++)
    if (st.pts[i].clip >= 0 && (best < 0 || in.wts[i] > in.wts[best])) best = (int)i;
  if (best < 0) return;
  const BoundPoint& p = st.pts[best];
  const BoundClip& bc = in.bg.clips[p.clip];
  if (bc.events.empty()) return;
  float dur = m.clips[p.clip].duration;
  float a = pointPhase(st, p, sp->prevU) * dur, b = pointPhase(st, p, sp->u) * dur;
  bool wrapped = st.loop && std::floor(sp->u + p.phase) > std::floor(sp->prevU + p.phase);
  bool backwards = sp->u < sp->prevU;
  auto emit = [&](const BoundEvent& be) {
    if (be.def < 0 || be.def >= (int)in.def->events.size()) return;
    const AnimEventDef& d = in.def->events[be.def];
    AnimEvent ev;
    ev.entity = e.id;
    ev.name = d.name;
    ev.data = d.data;
    ev.clip = d.clip;
    ev.state = in.def->layers[l].states[sp->state].name;
    ev.layer = (int)l;
    ev.time = d.time;
    ev.weight = in.wts[best];
    ev.late = backwards ? a - d.time : (b >= d.time ? b - d.time : b + dur - d.time);
    in.events.push_back(std::move(ev));
  };
  for (auto& be : bc.events) {
    float t = be.time;
    bool hit = backwards ? (t < a && t >= b) : wrapped ? (t > a || t <= b) : (t > a && t <= b);
    if (!backwards && !wrapped && sp->prevU < 0 && t == 0 && b >= 0) hit = true;   // the state just started at 0
    if (hit) emit(be);
  }
}

void animEvaluate(AnimInstance& in, Animator& an, const Model& m, Entity& e, double dt) {
  in.events.clear();
  in.rootDelta = dvec3(0);
  in.rootYaw = 0;
  if (!in.bound) return;
  float sdt = an.playing ? (float)dt * an.speed : 0.0f;
  motionSources(in, e, dt);
  size_t nl = in.bg.layers.size();
  if (in.layers.size() < nl) in.layers.resize(nl);
  Pose& out = an.pose;
  if (out.t.size() != in.ref.t.size()) out = in.ref;
  if (in.preview && in.previewLayer >= 0 && in.previewLayer < (int)nl) {   // editor: hold one state at a time
    const BoundLayer& B = in.bg.layers[in.previewLayer];
    if (in.previewState >= 0 && in.previewState < (int)B.states.size()) {
      StatePlay sp;
      sp.state = in.previewState;
      sp.u = sp.prevU = in.previewTime;
      sampleState(in, m, B.states[sp.state], sp, out, in.tmp, nullptr, 1);
      return;
    }
  }
  for (size_t l = 0; l < nl; l++) stepMachine(in, m, l, sdt);
  RootAcc ra;
  bool root = an.rootMotion != RootMotion::Off && in.bg.rootNode >= 0;
  for (size_t l = 0; l < nl; l++) {
    const BoundLayer& B = in.bg.layers[l];
    LayerRt& L = in.layers[l];
    if (L.cur.state < 0) continue;
    float lw = L.weight >= 0 ? L.weight : B.weightParam >= 0 ? std::clamp(in.values[B.weightParam], 0.0f, 1.0f) : B.weight;
    if (l > 0 && lw <= 0) continue;
    float fw = L.fading ? L.fade * L.fade * (3 - 2 * L.fade) : 1.0f;
    RootAcc* r = root && l == 0 ? &ra : nullptr;
    sampleState(in, m, B.states[L.cur.state], L.cur, L.out, in.tmp, r, fw);
    if (L.fading) {
      Pose& src = L.frozen ? L.frozenPose : in.base;
      if (!L.frozen) sampleState(in, m, B.states[L.prev.state], L.prev, in.base, in.tmp, r, 1 - fw);
      blendPose(src, L.out, fw);   // src = mix(src, cur, fw)
      std::swap(L.out.t, src.t), std::swap(L.out.r, src.r), std::swap(L.out.s, src.s), std::swap(L.out.w, src.w);
      if (L.frozen) L.frozenPose = in.base;   // (src was the frozen pose: restore something valid there)
    }
    L.hasOut = true;
    // combine into the output
    size_t n = out.t.size();
    if (l == 0 && B.blend == AnimLayerBlend::Override && B.mask.empty() && lw >= 1) {
      out.t = L.out.t, out.r = L.out.r, out.s = L.out.s, out.w = L.out.w;
    } else if (B.blend == AnimLayerBlend::Override) {
      for (size_t k = 0; k < out.w.size() && k < L.out.w.size(); k++) out.w[k] += (L.out.w[k] - out.w[k]) * lw;   // (blend shapes: unmasked)
      for (size_t k = 0; k < n; k++) {
        float w = lw * (B.mask.empty() ? 1.0f : B.mask[k]);
        if (w <= 0) continue;
        out.t[k] = glm::mix(out.t[k], L.out.t[k], w);
        out.s[k] = glm::mix(out.s[k], L.out.s[k], w);
        out.r[k] = glm::slerp(out.r[k], L.out.r[k], w);
      }
    } else {   // additive: the layer's change from its own first frame
      StatePlay z = L.cur;
      z.u = z.prevU = 0;
      sampleState(in, m, B.states[L.cur.state], z, in.acc, in.tmp, nullptr, 1);
      for (size_t k = 0; k < n; k++) {
        float w = lw * (B.mask.empty() ? 1.0f : B.mask[k]);
        if (w <= 0) continue;
        out.t[k] += (L.out.t[k] - in.acc.t[k]) * w;
        out.s[k] *= glm::mix(vec3(1), L.out.s[k] / glm::max(in.acc.s[k], vec3(1e-6f)), w);
        out.r[k] = glm::normalize(out.r[k] * glm::slerp(quat(1, 0, 0, 0), glm::inverse(in.acc.r[k]) * L.out.r[k], w));
      }
      for (size_t k = 0; k < out.w.size() && k < L.out.w.size() && k < in.acc.w.size(); k++) out.w[k] += (L.out.w[k] - in.acc.w[k]) * lw;   // (blend shapes)
    }
  }
  if (root && ra.w > 1e-6f) {   // take the root's horizontal travel and yaw out of the pose
    int rn = in.bg.rootNode;
    vec3 ref = ra.ref / ra.w;
    mat3 L = in.bg.rootParentLinear, Li = glm::inverse(L);
    vec3 diff = L * (out.t[rn] - ref);
    diff.y = 0;
    out.t[rn] -= Li * diff;
    quat pr = in.bg.rootParentRot;
    quat R = pr * out.r[rn];
    float y = wrapPi(yawOf(R) - ra.refYaw / ra.w);
    out.r[rn] = glm::normalize(glm::inverse(pr) * (glm::angleAxis(-y, vec3(0, 1, 0)) * R));
    vec3 d = L * (ra.d / ra.w);
    d.y = 0;
    in.rootDelta = dvec3(d);
    in.rootYaw = ra.yaw / ra.w;
  }
  for (size_t l = 0; l < nl; l++) fireEvents(in, m, l, e);
}

// ---- events to behaviours and listeners -----------------------------------------------------------------------------
static std::vector<std::weak_ptr<std::function<void(const AnimEvent&)>>>& listeners() {
  static std::vector<std::weak_ptr<std::function<void(const AnimEvent&)>>> v;
  return v;
}
void animOnEvent(std::function<void(const AnimEvent&)> fn) {
  // owned by an update hook of the registering module: it goes when the module unloads (see navOnEvent)
  auto sp = std::make_shared<std::function<void(const AnimEvent&)>>(std::move(fn));
  engine().addUpdateHook([sp](double) {});
  listeners().push_back(sp);
}
void animDispatchEvents(AnimInstance& in, Entity& e) {
  if (in.events.empty()) return;
  for (auto& ev : in.events) {
    ev.at = engine().scene.time;
    in.history.push_back(ev);
  }
  if (in.history.size() > 40) in.history.erase(in.history.begin(), in.history.end() - 40);
  Scene& sc = engine().scene;
  if (sc.playing)
    if (Script* s = e.get<Script>())
      if (const Behaviour* b = findBehaviour(s->behaviour); b && b->animEvent)
        for (auto& ev : in.events) b->animEvent(sc, e, *s, ev);
  auto& ls = listeners();
  std::erase_if(ls, [](auto& w) { return w.expired(); });
  for (auto& ev : in.events)
    for (auto& w : ls)
      if (auto f = w.lock()) (*f)(ev);
  // Luau scripts: events.on("anim", function(entity, name, data, clip, state, clipTime) ... end)
  if (!engine().server || sc.playing)
    for (auto& ev : in.events) script::emit("anim", json::array({ev.entity, ev.name, ev.data, ev.clip, ev.state, ev.time}));
}

// ---- the per-frame pass ---------------------------------------------------------------------------------------------
bool g_animParallel = true;
static void parallelFor(int n, const std::function<void(int)>& fn, bool& usedThreads) {
  int threads = jobs().threads();
  usedThreads = false;
  if (n < 12 || threads < 1 || !g_animParallel) {
    for (int i = 0; i < n; i++) fn(i);
    return;
  }
  struct Shared {
    std::atomic<int> next{0}, done{0};
    int n = 0;
    std::function<void(int)> fn;
  };
  auto sh = std::make_shared<Shared>();
  sh->n = n;
  sh->fn = fn;
  auto run = [](Shared& s) {
    for (;;) {
      int i = s.next.fetch_add(1);
      if (i >= s.n) return;
      s.fn(i);
      s.done.fetch_add(1);
    }
  };
  int helpers = std::min(threads, n / 6);
  for (int k = 0; k < helpers; k++) jobs().submit([sh, run] { run(*sh); }, 1000);
  usedThreads = helpers > 0;
  run(*sh);   // the main thread works too (late helpers find nothing left)
  while (sh->done.load() < n) std::this_thread::yield();
}

struct Work {
  Entity* e;
  Animator* an;
  const Model* m;
  AnimInstance* in;
  bool graph, post;
  double us;
};
static AnimStats g_stats;
static double g_usAcc = 0, g_usT0 = 0;
static int g_usN = 0;
AnimStats animStats() { return g_stats; }

static void animFrame(double dt) {
  Scene& sc = engine().scene;
  if ((engine().playing() && engine().paused) || sc.paused) dt = 0;   // a paused game holds its poses
  double t0 = nowSeconds();
  hotReloadGraphs();
  ragdollFrame(sc, dt);   // activations, hit reactions, drives, removals, the entity following its ragdoll (main thread)
  static std::vector<Work> work;
  work.clear();
  AnimStats st;
  // IKTarget components: goals for their characters this frame
  static std::unordered_map<u32, std::vector<IKGoal>> targets;
  for (auto& [id, v] : targets) v.clear();
  for (auto& [id, ep] : sc.entities()) {
    IKTarget* t = ep->enabled ? ep->get<IKTarget>() : nullptr;
    if (!t || t->bone.empty() || t->character.empty() || t->weight <= 0) continue;
    auto byName = [&](const std::string& s) -> Entity* {
      if (std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return sc.get((u32)std::stoul(s));
      return sc.find(s);
    };
    Entity* ch = byName(t->character);
    if (!ch) continue;
    WorldXf x = sc.world(ep.get());
    IKGoal g{t->bone, x.pos, x.rot, t->alignRotation, std::min(t->weight, 1.0f)};
    if (Entity* pe = t->pole.empty() ? nullptr : byName(t->pole)) g.pole = sc.world(pe).pos, g.hasPole = true;
    targets[ch->id].push_back(g);
  }
  for (auto& [id, ep] : sc.entities()) {
    Entity* e = ep.get();
    Animator* an = e->get<Animator>();
    if (!an) continue;
    st.animators++;
    if (!e->enabled) continue;
    auto tg = targets.find(id);
    bool hasTargets = tg != targets.end() && !tg->second.empty();
    bool post = e->get<FootIK>() || e->get<LookAt>() || e->get<Ragdoll>() || e->get<SpringBones>() || hasTargets || animHasPoseLayer(*e) ||
                (an->inst && (!an->inst->goals.empty() || an->inst->lookWeight > 0));
    if (an->graph.empty() && !post && !(an->inst && an->inst->bound)) continue;
    const Model* m = animModel(*e);
    if (!m) {
      an->valid = false;
      continue;
    }
    AnimInstance& in = animInstance(*an);
    bool graph = animBind(in, *an, *m);
    if (!graph && an->graph.empty() && !an->valid && !post) continue;
    if (!graph && !an->graph.empty()) {   // a graph that does not load: show the rest pose
      if (an->pose.t.size() != in.ref.t.size()) an->pose = in.ref;
    }
    if (!graph && an->graph.empty() && an->pose.t.size() != (size_t)in.sk.n) continue;   // the clip player has no pose yet
    in.frameGoals.clear();
    if (hasTargets) in.frameGoals = tg->second;
    work.push_back({e, an, m, &in, graph, post, 0});
    st.graphs += graph;
    st.footIK += e->get<FootIK>() != nullptr;
    st.lookAt += e->get<LookAt>() != nullptr;
    st.ikGoals += (int)(in.goals.size() + in.frameGoals.size());
  }
  // 1. graphs: state machines, sampling, blending, events, root motion (parallel)
  bool par1 = false, par2 = false;
  double t1 = nowSeconds();
  parallelFor((int)work.size(), [&](int i) {
    Work& w = work[i];
    if (!w.graph) return;
    double a = nowSeconds();
    animEvaluate(*w.in, *w.an, *w.m, *w.e, dt);
    w.us = (nowSeconds() - a) * 1e6;
  }, par1);
  double t2 = nowSeconds();
  // 2. main thread: root motion onto entities, events out
  for (auto& w : work) {
    if (!w.graph) continue;
    AnimInstance& in = *w.in;
    in.rootVel = vec3(0);
    in.rootTurn = 0;
    if (w.an->rootMotion != RootMotion::Off && dt > 0 && !animRagdollDown(w.e->id)) {
      dvec3 dl = in.rootDelta * dvec3(w.e->scale);   // entity-local metres
      Entity* e = w.e;
      u32 frame = animFrameOf(sc, *e);
      WorldXf fx = sc.world(frame), xf = sc.world(e);
      in.rootVel = vec3(glm::inverse(fx.rot) * (xf.rot * dl)) / (float)dt;
      in.rootTurn = in.rootYaw / (float)dt;
      Character* ch = engine().character(e->id, false);
      if (!ch && e->parent) ch = engine().character(e->parent, false);
      if (w.an->rootMotion == RootMotion::Apply && !ch) {   // (a Character walks at the root velocity instead: animRootMotionMove)
        dvec3 before = xf.pos;
        e->pos += e->rot * dl;
        e->rot = glm::normalize(e->rot * glm::angleAxis((double)in.rootYaw, dvec3(0, 1, 0)));
        // ... over the ground: the feet (the entity's origin) stay on it up and down slopes and steps
        double travel = glm::length(dl);
        if (travel > 1e-6) {
          WorldXf px = sc.world(e->parent), nx = sc.world(e);
          dvec3 up = animUpAt(sc, *e, nx), hit, n;
          double reach = std::max(0.35, travel * 3 + 0.25);   // a step up or down
          bool hadGround = in.rootGround;
          if (animGroundRay(sc, frame, nx.pos + up * reach, -up, reach * 2, hit, n) && glm::dot(n, up) > 0.35) {
            double h = glm::dot(nx.pos - hit, up);
            if (hadGround || std::abs(glm::dot(before - hit, up)) < reach) e->pos = px.toLocal(nx.pos - up * h), in.rootGround = true;
          } else in.rootGround = false;
        }
      }
    }
  }
  // 3. IK, ragdoll poses, matrices (parallel)
  double t3 = nowSeconds();
  parallelFor((int)work.size(), [&](int i) {
    Work& w = work[i];
    double a = nowSeconds();
    animLate(*w.in, *w.an, *w.m, *w.e, dt);
    w.us += (nowSeconds() - a) * 1e6;
  }, par2);
  double t4 = nowSeconds();
  for (auto& w : work)   // debug lines (collected by the workers)
    for (auto& sg : w.in->dbg) renderer().line(sg.a, sg.b, sg.c);
  // 4. events out last: game code may create or destroy entities (nothing here is touched after this)
  static std::vector<std::pair<u32, std::shared_ptr<AnimInstance>>> fired;
  fired.clear();
  for (auto& w : work)
    if (w.graph && !w.in->events.empty()) fired.push_back({w.e->id, w.an->inst});
  for (auto& [id, inst] : fired)
    if (Entity* e = sc.get(id)) animDispatchEvents(*inst, *e);
  st.ragdolls = ragdollActiveCount();
  st.evalMs = (t2 - t1) * 1e3;
  st.lateMs = (t4 - t3) * 1e3;
  st.totalMs = (t4 - t0) * 1e3;
  st.parallel = par1 || par2;
  for (auto& w : work) g_usAcc += w.us, g_usN++;
  if (t4 - g_usT0 > 1.0) {
    g_stats.usPerCharacter = g_usN ? g_usAcc / g_usN : 0;
    g_usAcc = 0, g_usN = 0, g_usT0 = t4;
  }
  st.usPerCharacter = g_stats.usPerCharacter;
  g_stats = st;
}

void registerAnimation() {
  registerAnimEditor();   // components, commands, the Animation panel (anim_editor.cpp)
  registerTimeline();     // keyed properties and cutscene timelines, the Director component, the Timeline panel (timeline*.cpp)
  animRegisterRetarget();   // "retarget:<target>|<source>" models (anim_retarget.cpp)
  engine().addUpdateHook(animFrame);
}

}  // namespace kosmos
