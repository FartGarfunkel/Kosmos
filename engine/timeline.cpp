// timeline.cpp: timeline assets (JSON), key interpolation, the Director component and its per-frame playback, the API,
// timeline.* commands and the Luau "timeline" library. See timeline.h. The panel is timeline_editor.cpp.
#include "timeline.h"

#include <algorithm>

#include "anim.h"
#include "audio.h"
#include "graphics.h"
#include "platform.h"
#include "script.h"
#include "script_internal.h"

namespace kosmos {

const char* tlTrackTypeName(TlTrackType t) {
  static const char* n[] = {"property", "anim", "audio", "event", "camera", "active"};
  return n[std::min((int)t, 5)];
}
const char* tlInterpName(TlInterp i) {
  static const char* n[] = {"constant", "linear", "bezier"};
  return n[std::min((int)i, 2)];
}
static TlTrackType trackTypeFrom(const std::string& s) {
  for (int i = 0; i < (int)TlTrackType::Count; i++)
    if (s == tlTrackTypeName((TlTrackType)i)) return (TlTrackType)i;
  return TlTrackType::Property;
}
static TlInterp interpFrom(const std::string& s) { return s == "constant" ? TlInterp::Constant : s == "linear" ? TlInterp::Linear : TlInterp::Bezier; }
std::string TlTrack::label() const {
  std::string t = target.empty() ? "(flat)" : target;
  if (type == TlTrackType::Property) return t + " " + component + "." + field;
  return t + " " + tlTrackTypeName(type);
}
void TlTrack::sort() { std::stable_sort(keys.begin(), keys.end(), [](const TlKey& a, const TlKey& b) { return a.t < b.t; }); }

// ---- JSON ---------------------------------------------------------------------------------------------------------------
static std::vector<double> nums(const json& j) {
  std::vector<double> v;
  if (j.is_array())
    for (auto& x : j) v.push_back(x.is_number() ? x.get<double>() : 0.0);
  else if (j.is_number()) v.push_back(j.get<double>());
  return v;
}
bool timelineFromJson(const json& j, TimelineDef& T, std::string& err) {
  try {
    T.length = j.value("length", 10.0);
    T.tracks.clear();
    for (auto& tj : j.value("tracks", json::array())) {
      TlTrack tr;
      tr.type = trackTypeFrom(tj.value("type", std::string("property")));
      tr.target = tj.value("target", std::string());
      tr.component = tj.value("component", std::string());
      tr.field = tj.value("field", std::string());
      tr.muted = tj.value("muted", false);
      for (auto& kj : tj.value("keys", json::array())) {
        TlKey k;
        k.t = kj.value("t", 0.0);
        k.v = kj.contains("v") ? kj["v"] : json();
        k.interp = interpFrom(kj.value("interp", std::string("bezier")));
        if (kj.contains("in")) k.in = nums(kj["in"]);
        if (kj.contains("out")) k.out = nums(kj["out"]);
        if (kj.contains("data") && kj["data"].is_object()) k.data = kj["data"];
        tr.keys.push_back(std::move(k));
      }
      tr.sort();
      T.tracks.push_back(std::move(tr));
    }
    T.markers.clear();
    for (auto& mj : j.value("markers", json::array())) T.markers.push_back({mj.value("t", 0.0), mj.value("name", std::string("marker"))});
    return true;
  } catch (std::exception& e) {
    err = e.what();
    return false;
  }
}
json timelineToJson(const TimelineDef& T) {
  json j{{"format", "kosmos.timeline/1"}, {"length", T.length}};
  json ts = json::array();
  for (auto& tr : T.tracks) {
    json tj{{"type", tlTrackTypeName(tr.type)}};
    if (!tr.target.empty()) tj["target"] = tr.target;
    if (tr.type == TlTrackType::Property) tj["component"] = tr.component, tj["field"] = tr.field;
    if (tr.muted) tj["muted"] = true;
    json ks = json::array();
    for (auto& k : tr.keys) {
      json kj{{"t", std::round(k.t * 10000) / 10000}, {"v", k.v}};
      if (tr.type == TlTrackType::Property && k.interp != TlInterp::Bezier) kj["interp"] = tlInterpName(k.interp);
      if (!k.in.empty()) kj["in"] = k.in;
      if (!k.out.empty()) kj["out"] = k.out;
      if (!k.data.empty()) kj["data"] = k.data;
      ks.push_back(kj);
    }
    tj["keys"] = ks;
    ts.push_back(tj);
  }
  j["tracks"] = ts;
  json ms = json::array();
  for (auto& m : T.markers) ms.push_back(json{{"t", m.t}, {"name", m.name}});
  j["markers"] = ms;
  return j;
}

// ---- the asset cache ----------------------------------------------------------------------------------------------------
static std::unordered_map<std::string, TimelineRef>& cache() {
  static std::unordered_map<std::string, TimelineRef> c;
  return c;
}
static u64 g_tlVersion = 1;
// a timeline path: project-relative ("timelines/intro.timeline.json"), or from the engine root ("projects/...", "data/...")
static std::string tlFile(const std::string& p) {
  if (p.empty() || isAbsPath(p) /* (platform) */ || p.rfind("projects/", 0) == 0 || p.rfind("data/", 0) == 0 || paths::project().empty()) return assets().resolve(p);
  return paths::projectFile(p);
}
static bool loadFile(TimelineDef& T) {
  json j;
  std::string file = tlFile(T.path);
  if (!loadJson(file, j)) return false;
  TimelineDef tmp;
  std::string err;
  if (!timelineFromJson(j, tmp, err)) {
    KERR("timeline %s: %s", T.path.c_str(), err.c_str());
    return false;
  }
  tmp.path = T.path;
  tmp.mtime = fileMTime(file);
  tmp.version = ++g_tlVersion;
  T = std::move(tmp);
  return true;
}
TimelineRef timelineAsset(const std::string& path) {
  if (path.empty()) return nullptr;
  auto& c = cache();
  if (auto it = c.find(path); it != c.end() && it->second) return it->second;
  auto t = std::make_shared<TimelineDef>();
  t->path = path;
  if (!loadFile(*t)) return nullptr;
  c[path] = t;
  return t;
}
bool timelineSave(TimelineDef& T) {
  std::string file = tlFile(T.path);
  if (!writeFile(file, timelineToJson(T).dump(2) + "\n")) return false;
  T.mtime = fileMTime(file);
  return true;
}
void timelineEdited(TimelineDef& T) { T.version = ++g_tlVersion; }
static void hotReload() {
  static double next = 0;
  if (nowSeconds() < next) return;
  next = nowSeconds() + 0.5;
  for (auto& [p, t] : cache()) {
    if (!t) continue;
    i64 mt = fileMTime(tlFile(p));
    if (mt && mt != t->mtime) {
      if (loadFile(*t)) KLOG("timeline %s reloaded", p.c_str());
      else t->mtime = mt;
    }
  }
}

// ---- interpolation ------------------------------------------------------------------------------------------------------
static bool numericKey(const TlKey& k) { return k.v.is_number() || (k.v.is_array() && !k.v.empty() && k.v[0].is_number()); }
void tlAutoSlopes(const TlTrack& tr, size_t k, std::vector<double>& in, std::vector<double>& out) {
  const auto& K = tr.keys;
  std::vector<double> v = nums(K[k].v);
  size_t n = v.size();
  std::vector<double> s(n, 0.0);   // smooth (Catmull-Rom); flat at the ends
  if (k > 0 && k + 1 < K.size() && K[k + 1].t > K[k - 1].t) {
    std::vector<double> a = nums(K[k - 1].v), b = nums(K[k + 1].v);
    for (size_t i = 0; i < n && i < a.size() && i < b.size(); i++) s[i] = (b[i] - a[i]) / (K[k + 1].t - K[k - 1].t);
  }
  in = K[k].in.size() == n ? K[k].in : s;
  out = K[k].out.size() == n ? K[k].out : (K[k].in.size() == n ? K[k].in : s);
}
bool tlEvalNumbers(const TlTrack& tr, double t, std::vector<double>& out) {
  const auto& K = tr.keys;
  if (K.empty() || !numericKey(K[0])) return false;
  if (t <= K.front().t) return out = nums(K.front().v), true;
  if (t >= K.back().t) return out = nums(K.back().v), true;
  size_t k = (size_t)(std::upper_bound(K.begin(), K.end(), t, [](double x, const TlKey& a) { return x < a.t; }) - K.begin()) - 1;
  const TlKey &a = K[k], &b = K[k + 1];
  std::vector<double> va = nums(a.v), vb = nums(b.v);
  size_t n = std::min(va.size(), vb.size());
  out.assign(va.begin(), va.end());
  if (a.interp == TlInterp::Constant || !numericKey(b)) return true;
  double h = b.t - a.t, u = h > 1e-9 ? (t - a.t) / h : 1.0;
  if (a.interp == TlInterp::Linear) {
    for (size_t i = 0; i < n; i++) out[i] = va[i] + (vb[i] - va[i]) * u;
    return true;
  }
  std::vector<double> ia, oa, ib, ob;   // cubic Hermite with the keys' slopes
  tlAutoSlopes(tr, k, ia, oa);
  tlAutoSlopes(tr, k + 1, ib, ob);
  double u2 = u * u, u3 = u2 * u, h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
  for (size_t i = 0; i < n; i++) out[i] = h00 * va[i] + h10 * h * (i < oa.size() ? oa[i] : 0) + h01 * vb[i] + h11 * h * (i < ib.size() ? ib[i] : 0);
  return true;
}
json tlEval(const TlTrack& tr, double t) {
  if (tr.keys.empty()) return nullptr;
  std::vector<double> v;
  if (tlEvalNumbers(tr, t, v)) {
    if (tr.keys[0].v.is_number()) return v.empty() ? json(0) : json(v[0]);
    return json(v);
  }
  const TlKey* last = &tr.keys.front();   // steps: the last key at or before t
  for (auto& k : tr.keys)
    if (k.t <= t + 1e-9) last = &k;
  return last->v;
}

// ---- fields, transform included ----------------------------------------------------------------------------------------
static const Field* findField(const std::string& comp, const std::string& field) {
  const ComponentType* ct = componentType(comp);
  if (!ct) return nullptr;
  for (auto& f : ct->fields)
    if (f.name == field) return &f;
  return nullptr;
}
bool tlGetField(Entity& e, const std::string& comp, const std::string& field, json& out) {
  if (comp == "Transform") {
    if (field == "pos") return out = json::array({e.pos.x, e.pos.y, e.pos.z}), true;
    if (field == "scale") return out = json::array({e.scale.x, e.scale.y, e.scale.z}), true;
    if (field == "rot") {
      dvec3 a = glm::degrees(glm::eulerAngles(e.rot));
      return out = json::array({a.x, a.y, a.z}), true;
    }
    return false;
  }
  Component* c = e.get(comp);
  const Field* f = c ? findField(comp, field) : nullptr;
  if (!f) return false;
  out = fieldGet(c, *f);
  return true;
}
bool tlSetField(Entity& e, const std::string& comp, const std::string& field, const json& v) {
  if (comp == "Transform") {
    std::vector<double> n = nums(v);
    if (n.size() < 3) return false;
    if (field == "pos") e.pos = dvec3(n[0], n[1], n[2]);
    else if (field == "scale") e.scale = vec3((float)n[0], (float)n[1], (float)n[2]);
    else if (field == "rot") e.rot = glm::normalize(dquat(glm::radians(dvec3(n[0], n[1], n[2]))));
    else return false;
    return true;
  }
  Component* c = e.get(comp);
  const Field* f = c ? findField(comp, field) : nullptr;
  if (!f) return false;
  json val = v;
  if (f->type == FieldType::Int && v.is_number()) val = (int)std::lround(v.get<double>());
  if (f->type == FieldType::Bool && v.is_number()) val = v.get<double>() >= 0.5;
  return fieldSet(c, *f, val);
}

// ---- the Director ---------------------------------------------------------------------------------------------------------
struct DirectorRt {
  TimelineRef def;
  std::string path;
  double time = 0, prevTime = 0;
  bool playing = false, paused = false, started = false, finished = false;
  int wasPlaying = -1;
  std::vector<int> stateIdx;            // camera/active/anim tracks: the key applied last (-1 none)
  std::vector<int> sounds;              // handles started by audio tracks
  json before = json::object();         // values before play/preview: "slot|comp|field" -> value
  bool previewing = false;
};
static std::unordered_set<Director*>& directors() {
  static std::unordered_set<Director*> s;
  return s;
}
static std::vector<std::weak_ptr<std::function<void(const TimelineEvent&)>>>& listeners() {
  static std::vector<std::weak_ptr<std::function<void(const TimelineEvent&)>>> v;
  return v;
}
void timelineOnEvent(std::function<void(const TimelineEvent&)> fn) {
  auto sp = std::make_shared<std::function<void(const TimelineEvent&)>>(std::move(fn));
  engine().addUpdateHook([sp](double) {});   // (owned by the registering module's hooks: dropped with it)
  listeners().push_back(sp);
}

Director::~Director() { directors().erase(this); }
void Director::onRemove(Scene&) {
  if (rt)
    for (int h : rt->sounds) audio::stop(h, 0.2f);
  directors().erase(this);
}
void Director::update(Scene&, double) { directors().insert(this); }

static Entity* entityRef(Scene& sc, const std::string& r) {
  if (r.empty()) return nullptr;
  if (r[0] == '#') {
    try {
      return sc.findGuid(std::stoull(r.substr(1)));
    } catch (...) {
      return nullptr;
    }
  }
  if (std::all_of(r.begin(), r.end(), [](char c) { return c >= '0' && c <= '9'; })) return sc.get((u32)std::stoul(r));
  return sc.find(r);
}
static std::string trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = s.find_first_not_of(" \t");
  return i == std::string::npos ? "" : s.substr(i);
}
u32 timelineSlotEntity(Scene& sc, const Director& d, const std::string& slot) {
  if (slot.empty()) return 0;
  size_t a = 0;
  while (a <= d.bindings.size()) {
    size_t b = d.bindings.find_first_of(";,", a);
    if (b == std::string::npos) b = d.bindings.size();
    std::string part = d.bindings.substr(a, b - a);
    size_t eq = part.find('=');
    if (eq != std::string::npos && trim(part.substr(0, eq)) == slot)
      if (Entity* e = entityRef(sc, trim(part.substr(eq + 1)))) return e->id;
    a = b + 1;
  }
  if (slot == "self") return d.entity ? d.entity->id : 0;
  Entity* e = sc.find(slot);
  return e ? e->id : 0;
}

static Director* directorOf(u32 id) {
  Entity* e = engine().scene.get(id);
  Director* d = e ? e->get<Director>() : nullptr;
  if (d && !d->rt) d->rt = std::make_shared<DirectorRt>();
  return d;
}
static bool bind(Director& d) {
  DirectorRt& r = *d.rt;
  if (!r.def || r.path != d.timeline) {
    r.path = d.timeline;
    r.def = timelineAsset(d.timeline);
    r.stateIdx.clear();
  }
  if (r.def && r.stateIdx.size() != r.def->tracks.size()) r.stateIdx.assign(r.def->tracks.size(), -2);
  return r.def != nullptr;
}

static void sendEvent(Scene& sc, Director& d, u32 target, const std::string& name, const json& data, double t) {
  TimelineEvent ev{d.entity->id, target, name, data, t};
  auto& ls = listeners();
  std::erase_if(ls, [](auto& w) { return w.expired(); });
  for (auto& w : ls)
    if (auto f = w.lock()) (*f)(ev);
  script::emit("timeline", json::array({ev.director, name, data, t}));
  if (target && data.is_object() && data.contains("call") && data["call"].is_string()) {   // a method of the bound entity's script
    std::string line = "script.send " + std::to_string(target) + " " + data["call"].get<std::string>();
    if (data.contains("args")) line += " '" + data["args"].dump() + "'";
    runCommand(line);
  }
  (void)sc;
}

// one-shot keys crossed in (a, b]: anim plays, sounds, events, markers
static void fireKeys(Scene& sc, Director& d, double a, double b) {
  DirectorRt& r = *d.rt;
  const TimelineDef& T = *r.def;
  auto crossed = [&](double t) { return t > a && t <= b; };
  for (size_t i = 0; i < T.tracks.size(); i++) {
    const TlTrack& tr = T.tracks[i];
    if (tr.muted) continue;
    u32 target = timelineSlotEntity(sc, d, tr.target);
    for (auto& k : tr.keys) {
      if (!crossed(k.t)) continue;
      if (tr.type == TlTrackType::Audio) {
        std::string snd = k.v.is_string() ? k.v.get<std::string>() : "";
        if (snd.empty()) continue;
        if (k.data.value("music", false)) {
          audio::music(snd);
          continue;
        }
        PlayParams pp;
        pp.volume = k.data.value("volume", 1.0f);
        if (target) pp.spatial = true, pp.entity = target;
        int h = audio::play(snd, pp);
        if (h > 0) r.sounds.push_back(h);
      } else if (tr.type == TlTrackType::Event) {
        sendEvent(sc, d, target, k.v.is_string() ? k.v.get<std::string>() : "event", k.data, k.t);
      }
    }
  }
  for (auto& m : T.markers)
    if (crossed(m.t)) sendEvent(sc, d, 0, m.name, json{{"marker", true}}, m.t);
}

// everything that holds a value at time t: properties, the camera cut, activation, the anim state (on change)
static void applyAt(Scene& sc, Director& d, double t, bool seek) {
  DirectorRt& r = *d.rt;
  const TimelineDef& T = *r.def;
  for (size_t i = 0; i < T.tracks.size(); i++) {
    const TlTrack& tr = T.tracks[i];
    if (tr.muted || tr.keys.empty()) continue;
    if (tr.type == TlTrackType::Property) {
      Entity* e = sc.get(timelineSlotEntity(sc, d, tr.target));
      if (e) tlSetField(*e, tr.component, tr.field, tlEval(tr, t));
      continue;
    }
    if (tr.type != TlTrackType::Camera && tr.type != TlTrackType::Active && tr.type != TlTrackType::Anim) continue;
    int idx = -1;
    for (size_t k = 0; k < tr.keys.size(); k++)
      if (tr.keys[k].t <= t + 1e-9) idx = (int)k;
    if (idx == r.stateIdx[i] && !seek) continue;
    bool changed = idx != r.stateIdx[i];
    r.stateIdx[i] = idx;
    if (idx < 0) continue;
    const TlKey& k = tr.keys[idx];
    if (tr.type == TlTrackType::Active) {
      if (Entity* e = sc.get(timelineSlotEntity(sc, d, tr.target))) e->enabled = k.v.is_boolean() ? k.v.get<bool>() : nums(k.v).size() && nums(k.v)[0] != 0;
    } else if (tr.type == TlTrackType::Camera) {   // cut: this one active, the track's others not
      std::string to = k.v.is_string() ? k.v.get<std::string>() : tr.target;
      std::unordered_set<std::string> slots;
      for (auto& kk : tr.keys) slots.insert(kk.v.is_string() ? kk.v.get<std::string>() : tr.target);
      for (auto& s : slots)
        if (Entity* e = sc.get(timelineSlotEntity(sc, d, s))) tlSetField(*e, "Camera", "active", s == to);
    } else if (tr.type == TlTrackType::Anim && (changed || seek)) {
      u32 id = timelineSlotEntity(sc, d, tr.target);
      std::string st = k.v.is_string() ? k.v.get<std::string>() : "";
      Entity* e = sc.get(id);
      Animator* an = e ? e->get<Animator>() : nullptr;
      if (!an || st.empty()) continue;
      float fade = seek ? 0.0f : k.data.value("fade", 0.2f);
      if (!an->graph.empty()) animPlay(id, st, fade, k.data.value("layer", 0));
      else an->crossfade = fade, an->clip = st;
    }
  }
}

static void remember(Scene& sc, Director& d) {   // the values before (holdLast off, previews)
  DirectorRt& r = *d.rt;
  r.before = json::object();
  for (auto& tr : r.def->tracks) {
    Entity* e = sc.get(timelineSlotEntity(sc, d, tr.target));
    if (!e) continue;
    json v;
    if (tr.type == TlTrackType::Property && tlGetField(*e, tr.component, tr.field, v)) r.before[tr.target + "|" + tr.component + "|" + tr.field] = v;
    if (tr.type == TlTrackType::Active) r.before[tr.target + "|enabled"] = e->enabled;
    if (tr.type == TlTrackType::Camera)
      for (auto& k : tr.keys) {
        std::string s = k.v.is_string() ? k.v.get<std::string>() : tr.target;
        if (Entity* c = sc.get(timelineSlotEntity(sc, d, s)); c && tlGetField(*c, "Camera", "active", v)) r.before[s + "|Camera|active"] = v;
      }
  }
}
static void restore(Scene& sc, Director& d) {
  DirectorRt& r = *d.rt;
  for (auto& [key, v] : r.before.items()) {
    size_t a = key.find('|'), b = key.find('|', a + 1);
    Entity* e = sc.get(timelineSlotEntity(sc, d, key.substr(0, a)));
    if (!e) continue;
    if (b == std::string::npos) e->enabled = v.get<bool>();
    else tlSetField(*e, key.substr(a + 1, b - a - 1), key.substr(b + 1), v);
  }
  r.before = json::object();
}

static void startPlay(Scene& sc, Director& d, double from) {
  DirectorRt& r = *d.rt;
  if (!bind(d)) return;
  if (!r.previewing) remember(sc, d);
  r.playing = true, r.paused = false, r.finished = false, r.started = true;
  r.time = r.prevTime = std::clamp(from, 0.0, r.def->length);
  std::fill(r.stateIdx.begin(), r.stateIdx.end(), -2);
  applyAt(sc, d, r.time, true);
  fireKeys(sc, d, r.time - 1e-6, r.time);   // keys at the start
  sendEvent(sc, d, 0, "started", json::object(), r.time);
}
static void finish(Scene& sc, Director& d, bool skipped) {
  DirectorRt& r = *d.rt;
  r.playing = false, r.finished = true;
  if (!d.holdLast && !r.previewing) restore(sc, d);
  sendEvent(sc, d, 0, skipped ? "skipped" : "finished", json::object(), r.time);
}

bool timelinePlay(u32 id, double from) {
  Director* d = directorOf(id);
  if (!d || !bind(*d)) return false;
  startPlay(engine().scene, *d, from);
  return true;
}
bool timelineStop(u32 id) {
  Director* d = directorOf(id);
  if (!d) return false;
  d->rt->playing = false;
  return true;
}
bool timelinePause(u32 id, bool p) {
  Director* d = directorOf(id);
  if (!d) return false;
  d->rt->paused = p;
  return true;
}
bool timelineSeek(u32 id, double t) {
  Director* d = directorOf(id);
  if (!d || !bind(*d)) return false;
  DirectorRt& r = *d->rt;
  r.time = r.prevTime = std::clamp(t, 0.0, r.def->length);
  applyAt(engine().scene, *d, r.time, true);
  return true;
}
bool timelineSkip(u32 id) {
  Director* d = directorOf(id);
  if (!d || !bind(*d) || !d->rt->playing) return false;
  Scene& sc = engine().scene;
  DirectorRt& r = *d->rt;
  for (int h : r.sounds) audio::stop(h, 0.25f);   // what it started goes quiet
  r.sounds.clear();
  for (auto& tr : r.def->tracks)   // events marked "always" still happen (they set game state)
    if (tr.type == TlTrackType::Event && !tr.muted)
      for (auto& k : tr.keys)
        if (k.t > r.time && k.data.value("always", false)) sendEvent(sc, *d, timelineSlotEntity(sc, *d, tr.target), k.v.is_string() ? k.v.get<std::string>() : "event", k.data, k.t);
  r.time = r.def->length;
  applyAt(sc, *d, r.time, true);
  finish(sc, *d, true);
  return true;
}
double timelineTime(u32 id) {
  Director* d = directorOf(id);
  return d ? d->rt->time : 0.0;
}
bool timelinePlaying(u32 id) {
  Director* d = directorOf(id);
  return d && d->rt->playing && !d->rt->paused;
}
bool timelinePreviewBegin(u32 id) {
  Director* d = directorOf(id);
  if (!d || !bind(*d)) return false;
  if (!d->rt->previewing) remember(engine().scene, *d), d->rt->previewing = true;
  return true;
}
void timelinePreviewEnd(u32 id) {
  Director* d = directorOf(id);
  if (!d || !d->rt->previewing) return;
  d->rt->playing = false;
  restore(engine().scene, *d);
  d->rt->previewing = false;
  std::fill(d->rt->stateIdx.begin(), d->rt->stateIdx.end(), -2);
}
bool timelinePreviewing(u32 id) {
  Director* d = directorOf(id);
  return d && d->rt->previewing;
}

// per frame (after the world moved, before drawing)
static void timelineFrame(double dt) {
  Scene& sc = engine().scene;
  hotReload();
  if ((engine().playing() && engine().paused) || sc.paused) dt = 0;
  Engine& en = engine();
  for (Director* d : std::vector<Director*>(directors().begin(), directors().end())) {
    if (!directors().count(d) || !d->entity) continue;
    if (!d->rt) d->rt = std::make_shared<DirectorRt>();
    DirectorRt& r = *d->rt;
    if (r.wasPlaying != (int)sc.playing) {   // play mode started or stopped
      r.wasPlaying = (int)sc.playing;
      r.playing = r.started = r.finished = false;
      r.sounds.clear();
      if (r.previewing) r.previewing = false, r.before = json::object();
    }
    bool sim = !en.simulates || en.simulates(*d->entity);
    if (sc.playing && sim && d->playOnStart && !r.started && d->entity->enabled && bind(*d)) startPlay(sc, *d, 0);
    if (!r.playing || r.paused || !bind(*d) || !d->entity->enabled) continue;
    if (sc.playing && d->skippable && !d->skipAction.empty() && actions().pressed(d->skipAction, en.input, -1, en.gameInput)) {
      timelineSkip(d->entity->id);
      continue;
    }
    double len = std::max(r.def->length, 1e-3);
    double t0 = r.time, t1 = r.time + dt * d->speed;
    if (t1 >= len && d->loop) {   // wrap: the rest of this pass, then from the start
      fireKeys(sc, *d, t0, len);
      t1 = std::fmod(t1, len);
      std::fill(r.stateIdx.begin(), r.stateIdx.end(), -2);
      fireKeys(sc, *d, -1e-6, t1);
    } else {
      t1 = std::min(t1, len);
      fireKeys(sc, *d, t0, t1);
    }
    r.prevTime = t0;
    r.time = t1;
    applyAt(sc, *d, r.time, false);
    if (!d->loop && r.time >= len) finish(sc, *d, false);
  }
}

// ---- Luau: timeline.play(e[, from]) .stop(e) .skip(e) .seek(e, t) .time(e) .playing(e) ------------------------------------
namespace {
int l_play(lua_State* L) { return lua_pushboolean(L, timelinePlay(lua::toEntityId(L, 1), luaL_optnumber(L, 2, 0))), 1; }
int l_stop(lua_State* L) { return lua_pushboolean(L, timelineStop(lua::toEntityId(L, 1))), 1; }
int l_skip(lua_State* L) { return lua_pushboolean(L, timelineSkip(lua::toEntityId(L, 1))), 1; }
int l_seek(lua_State* L) { return lua_pushboolean(L, timelineSeek(lua::toEntityId(L, 1), luaL_checknumber(L, 2))), 1; }
int l_time(lua_State* L) { return lua_pushnumber(L, timelineTime(lua::toEntityId(L, 1))), 1; }
int l_playing(lua_State* L) { return lua_pushboolean(L, timelinePlaying(lua::toEntityId(L, 1))), 1; }
}  // namespace

static json directorJson(Director& d) {
  DirectorRt& r = *d.rt;
  bind(d);
  json j{{"director", d.entity->id}, {"timeline", d.timeline}, {"time", r.time}, {"playing", r.playing}, {"paused", r.paused}, {"finished", r.finished},
         {"previewing", r.previewing}};
  if (r.def) {
    j["length"] = r.def->length;
    json tr = json::array();
    Scene& sc = engine().scene;
    for (auto& t : r.def->tracks) tr.push_back(json{{"track", t.label()}, {"keys", t.keys.size()}, {"bound", timelineSlotEntity(sc, d, t.target)}});
    j["tracks"] = tr;
  }
  return j;
}

void registerTimeline() {
  ComponentType c{"Director", "Animation",
                  "Plays a timeline (.timeline.json): keyed properties, animation, sound, events, camera cuts, activation. Slots bind to entities (bindings).", {},
                  [] { return std::make_unique<Director>(); }};
  c.fields = {assetField(KFIELD(Director, timeline, FieldType::String, 0, 0, "the .timeline.json it plays"), "timeline"),
              KFIELD(Director, playOnStart, FieldType::Bool, 0, 0, "start when play mode starts"), KFIELD(Director, loop, FieldType::Bool),
              KFIELD(Director, speed, FieldType::Float, -4, 4),
              KFIELD(Director, bindings, FieldType::String, 0, 0, "slot=#guid, slot=name, slot=id (; or , between; an unbound slot is the entity of that name)"),
              KFIELD(Director, skippable, FieldType::Bool, 0, 0, "the skip action jumps to the end"), KFIELD(Director, skipAction, FieldType::String, 0, 0, "input action"),
              KFIELD(Director, holdLast, FieldType::Bool, 0, 0, "keep the last values at the end (off: put things back)")};
  registerComponentType(c);
  engine().addUpdateHook(timelineFrame);
  auto dirArg = [](const std::string& s) -> Director* {
    Entity* e = entityRef(engine().scene, s);
    if (!e) e = engine().scene.find(s);
    return e ? directorOf(e->id) : nullptr;
  };
  registerCommand("timeline.new", "timeline.new <path.timeline.json> [length s]: an empty timeline asset", [](auto& a) {
    if (a.size() < 2) return json{{"error", "timeline.new <path> [length]"}};
    TimelineDef T;
    T.path = a[1];
    T.length = a.size() > 2 ? std::stod(a[2]) : 10.0;
    if (!timelineSave(T)) return json{{"error", "cannot write " + a[1]}};
    cache().erase(a[1]);
    return json{{"timeline", a[1]}};
  });
  registerCommand("timeline.play", "timeline.play <director> [from s]: play its timeline", [dirArg](auto& a) {
    Director* d = a.size() > 1 ? dirArg(a[1]) : nullptr;
    if (!d) return json{{"error", "timeline.play <entity with a Director> [from]"}};
    timelinePlay(d->entity->id, a.size() > 2 ? std::stod(a[2]) : 0.0);
    return directorJson(*d);
  });
  registerCommand("timeline.stop", "timeline.stop <director>", [dirArg](auto& a) {
    Director* d = a.size() > 1 ? dirArg(a[1]) : nullptr;
    if (!d) return json{{"error", "timeline.stop <director>"}};
    timelineStop(d->entity->id);
    return directorJson(*d);
  });
  registerCommand("timeline.skip", "timeline.skip <director>: to the end now (as the skip action does)", [dirArg](auto& a) {
    Director* d = a.size() > 1 ? dirArg(a[1]) : nullptr;
    if (!d) return json{{"error", "timeline.skip <director>"}};
    json r{{"skipped", timelineSkip(d->entity->id)}};
    r.update(directorJson(*d));
    return r;
  });
  registerCommand("timeline.seek", "timeline.seek <director> <s>: everything as it is at that time (nothing fires)", [dirArg](auto& a) {
    Director* d = a.size() > 2 ? dirArg(a[1]) : nullptr;
    if (!d) return json{{"error", "timeline.seek <director> <s>"}};
    timelineSeek(d->entity->id, std::stod(a[2]));
    return directorJson(*d);
  });
  registerCommand("timeline.info", "timeline.info <director>: its timeline, time, tracks and who they are bound to", [dirArg](auto& a) {
    Director* d = a.size() > 1 ? dirArg(a[1]) : nullptr;
    if (!d) return json{{"error", "timeline.info <director>"}};
    return directorJson(*d);
  });
  registerCommand("timeline.key", "timeline.key <timeline> <property|anim|audio|event|camera|active> <slot> [Comp.field] <t> <value json> [interp] [key=value...]: add "
                  "or replace a key (a track is made if needed); data: fade= layer= (anim) volume= music= (audio) call= always= (event)", [](auto& a) {
    if (a.size() < 5) return json{{"error", "timeline.key <timeline> <type> <slot> [Comp.field] <t> <value> [interp] [data]"}};
    TimelineRef T = timelineAsset(a[1]);
    if (!T) return json{{"error", "no timeline " + a[1]}};
    TlTrackType type = trackTypeFrom(a[2]);
    size_t i = 4;
    std::string comp, field;
    if (type == TlTrackType::Property) {
      size_t dot = a[4].find('.');
      if (dot == std::string::npos || a.size() < 7) return json{{"error", "property keys: <slot> <Comp.field> <t> <value>"}};
      comp = a[4].substr(0, dot), field = a[4].substr(dot + 1), i = 5;
    }
    if (a.size() <= i + 1) return json{{"error", "time and value missing"}};
    TlTrack* tr = nullptr;
    for (auto& t : T->tracks)
      if (t.type == type && t.target == (a[3] == "-" ? "" : a[3]) && t.component == comp && t.field == field) tr = &t;
    if (!tr) {
      T->tracks.push_back(TlTrack{type, a[3] == "-" ? "" : a[3], comp, field});
      tr = &T->tracks.back();
    }
    TlKey k;
    k.t = std::stod(a[i]);
    k.v = json::parse(a[i + 1], nullptr, false);
    if (k.v.is_discarded()) k.v = a[i + 1];
    if (a.size() > i + 2) k.interp = interpFrom(a[i + 2]);
    for (size_t j = i + 3; j < a.size(); j++) {   // data: key=value words (fade=0.1 always=true call=OpenDoor), or a JSON object
      json dj = json::parse(a[j], nullptr, false);
      if (dj.is_object()) {
        k.data.update(dj);
        continue;
      }
      size_t eq = a[j].find('=');
      if (eq == std::string::npos) continue;
      json v = json::parse(a[j].substr(eq + 1), nullptr, false);
      k.data[a[j].substr(0, eq)] = v.is_discarded() ? json(a[j].substr(eq + 1)) : v;
    }
    std::erase_if(tr->keys, [&](const TlKey& o) { return std::abs(o.t - k.t) < 1e-4; });
    tr->keys.push_back(k);
    tr->sort();
    T->length = std::max(T->length, k.t);
    timelineEdited(*T);
    return json{{"track", tr->label()}, {"keys", tr->keys.size()}};
  });
  registerCommand("timeline.marker", "timeline.marker <timeline> <t> <name>: a named marker (fires as an event)", [](auto& a) {
    TimelineRef T = a.size() > 3 ? timelineAsset(a[1]) : nullptr;
    if (!T) return json{{"error", "timeline.marker <timeline> <t> <name>"}};
    T->markers.push_back({std::stod(a[2]), a[3]});
    timelineEdited(*T);
    return json{{"markers", T->markers.size()}};
  });
  registerCommand("timeline.save", "timeline.save <timeline>: write it to its file", [](auto& a) {
    TimelineRef T = a.size() > 1 ? timelineAsset(a[1]) : nullptr;
    if (!T) return json{{"error", "timeline.save <timeline>"}};
    return json{{"saved", timelineSave(*T)}, {"path", T->path}};
  });
  registerCommand("timeline.eval", "timeline.eval <timeline> <track index> <t>: a track's value at a time", [](auto& a) {
    TimelineRef T = a.size() > 3 ? timelineAsset(a[1]) : nullptr;
    int i = a.size() > 3 ? std::stoi(a[2]) : -1;
    if (!T || i < 0 || i >= (int)T->tracks.size()) return json{{"error", "timeline.eval <timeline> <track> <t>"}};
    return json{{"track", T->tracks[i].label()}, {"value", tlEval(T->tracks[i], std::stod(a[3]))}};
  });
  // Luau
  if (lua_State* L = lua::L()) {
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setreadonly(L, -1, false);
    lua_pop(L, 1);
    static const luaL_Reg fns[] = {{"play", l_play}, {"stop", l_stop}, {"skip", l_skip}, {"seek", l_seek}, {"time", l_time}, {"playing", l_playing}, {nullptr, nullptr}};
    luaL_register(L, "timeline", fns);
    lua_setreadonly(L, -1, true);
    lua_pop(L, 1);
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setreadonly(L, -1, true);
    lua_pop(L, 1);
  }
  registerTimelineEditor();
}

}  // namespace kosmos
