// tween.cpp (parity1): tweens (see tween.h). Easing curves are Robert Penner's equations (the standard set every
// engine ships; written here from their published formulas).
#include "tween.h"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "app.h"
#include "kits.h"
#include "physics_components.h"

namespace kosmos::tween {

// ---- easing -------------------------------------------------------------------------------------------------------------
namespace {
constexpr float PI_F = 3.14159265358979f;
float outBounce(float t) {
  const float n = 7.5625f, d = 2.75f;
  if (t < 1 / d) return n * t * t;
  if (t < 2 / d) return t -= 1.5f / d, n * t * t + 0.75f;
  if (t < 2.5f / d) return t -= 2.25f / d, n * t * t + 0.9375f;
  return t -= 2.625f / d, n * t * t + 0.984375f;
}
// the "in" curve of each family; out and inOut are made from it
float inCurve(int fam, float t) {
  switch (fam) {
    case 1: return t * t;                                                   // Quad
    case 2: return t * t * t;                                               // Cubic
    case 3: return t * t * t * t;                                           // Quart
    case 4: return t * t * t * t * t;                                       // Quint
    case 5: return 1 - std::cos(t * PI_F / 2);                              // Sine
    case 6: return t <= 0 ? 0 : std::pow(2.0f, 10 * t - 10);                // Expo
    case 7: return 1 - std::sqrt(std::max(0.0f, 1 - t * t));                // Circ
    case 8: { const float c1 = 1.70158f, c3 = c1 + 1; return c3 * t * t * t - c1 * t * t; }   // Back
    case 9: {                                                               // Elastic
      if (t <= 0 || t >= 1) return t;
      return -std::pow(2.0f, 10 * t - 10) * std::sin((t * 10 - 10.75f) * (2 * PI_F / 3));
    }
    case 10: return 1 - outBounce(1 - t);                                   // Bounce
    default: return t;
  }
}
const char* kFamilies[] = {"linear", "quad", "cubic", "quart", "quint", "sine", "expo", "circ", "back", "elastic", "bounce"};
struct EaseId {
  int fam = 0, mode = 0;   // mode 0 in, 1 out, 2 inOut
};
EaseId parseEase(std::string n) {
  std::transform(n.begin(), n.end(), n.begin(), ::tolower);
  std::erase_if(n, [](char c) { return c == '_' || c == '-' || c == '.' || c == ' '; });
  if (n.rfind("ease", 0) == 0) n = n.substr(4);
  EaseId e;
  if (n.rfind("inout", 0) == 0) e.mode = 2, n = n.substr(5);
  else if (n.rfind("in", 0) == 0) e.mode = 0, n = n.substr(2);
  else if (n.rfind("out", 0) == 0) e.mode = 1, n = n.substr(3);
  else if (n.size() > 5 && n.substr(n.size() - 5) == "inout") e.mode = 2, n = n.substr(0, n.size() - 5);   // "quadinout"
  else if (n.size() > 3 && n.substr(n.size() - 3) == "out") e.mode = 1, n = n.substr(0, n.size() - 3);
  else if (n.size() > 2 && n.substr(n.size() - 2) == "in") e.mode = 0, n = n.substr(0, n.size() - 2);
  for (int i = 1; i < 11; i++)
    if (n == kFamilies[i]) e.fam = i;
  return e;
}
float evalEase(EaseId e, float t) {
  t = std::clamp(t, 0.0f, 1.0f);
  if (e.fam == 0) return t;
  if (e.mode == 0) return inCurve(e.fam, t);
  if (e.mode == 1) return 1 - inCurve(e.fam, 1 - t);
  return t < 0.5f ? inCurve(e.fam, 2 * t) * 0.5f : 1 - inCurve(e.fam, 2 - 2 * t) * 0.5f;
}
}  // namespace

float ease(const std::string& name, float t) { return evalEase(parseEase(name), t); }
const std::vector<std::string>& easeNames() {
  static std::vector<std::string> v = [] {
    std::vector<std::string> r{"linear"};
    for (int i = 1; i < 11; i++) {
      std::string f = kFamilies[i];
      f[0] = (char)toupper(f[0]);
      for (const char* m : {"in", "out", "inOut"}) r.push_back(m + f);
    }
    return r;
  }();
  return v;
}

// ---- values and properties ----------------------------------------------------------------------------------------------
Value Value::fromJson(const json& x) {
  Value r;
  if (x.is_number()) return Value(x.get<double>());
  if (x.is_array() && x.size() == 3 && x[0].is_number()) return Value(dvec3(x[0].get<double>(), x[1].get<double>(), x[2].get<double>()));
  if (x.is_array() && x.size() == 4 && x[0].is_number()) return Value(dquat(x[0].get<double>(), x[1].get<double>(), x[2].get<double>(), x[3].get<double>()));
  if (x.is_object() && x.contains("w")) return Value(dquat(x.value("w", 1.0), x.value("x", 0.0), x.value("y", 0.0), x.value("z", 0.0)));
  r.kind = Json;
  r.j = x;
  return r;
}
static json toJsonValue(const Value& v) {
  switch (v.kind) {
    case Value::Number: return v.v.x;
    case Value::Vector: return json::array({v.v.x, v.v.y, v.v.z});
    case Value::Rotation: return json::array({v.q.w, v.q.x, v.q.y, v.q.z});
    default: return v.j;
  }
}
static void syncBody(Scene& s, Entity* e) {   // as Luau's Entity.position does
  if (!s.playing) return;
  if (Character* c = engine().character(e->id, false)) {
    c->setPosition(e->pos);
    return;
  }
  BodyId b = entityBody(e);
  if (b != NO_BODY && e->parent == s.activeFrame) physics().setTransform(b, e->pos, e->rot);
}
static bool splitProp(const std::string& prop, std::string& type, std::string& field) {
  size_t dot = prop.find('.');
  if (dot == std::string::npos) return false;
  type = prop.substr(0, dot), field = prop.substr(dot + 1);
  return true;
}
static const Field* findField(Entity* e, const std::string& prop, Component*& comp) {
  std::string type, field;
  if (!splitProp(prop, type, field)) return nullptr;
  comp = e->get(type);
  const ComponentType* ct = componentType(type);
  if (!comp || !ct) return nullptr;
  for (auto& f : ct->fields)
    if (f.name == field) return &f;
  return nullptr;
}
bool getProp(Scene& s, u32 id, const std::string& prop, Value& out) {
  Entity* e = s.get(id);
  if (!e) return false;
  if (prop == "position") return out = Value(e->pos), true;
  if (prop == "rotation") return out = Value(e->rot), true;
  if (prop == "scale") return out = Value(dvec3(e->scale)), true;
  Component* c = nullptr;
  const Field* f = findField(e, prop, c);
  if (!f) return false;
  out = Value::fromJson(fieldGet(c, *f));
  if (out.kind == Value::Rotation) out = Value::fromJson(json(out.j));   // (4 numbers are never a field)
  return true;
}
bool setProp(Scene& s, u32 id, const std::string& prop, const Value& v) {
  Entity* e = s.get(id);
  if (!e) return false;
  if (prop == "position" && v.kind == Value::Vector) return e->pos = v.v, syncBody(s, e), true;
  if (prop == "rotation" && v.kind == Value::Rotation) return e->rot = glm::normalize(v.q), syncBody(s, e), true;
  if (prop == "scale") return e->scale = v.kind == Value::Number ? vec3((float)v.v.x) : vec3(v.v), true;
  Component* c = nullptr;
  const Field* f = findField(e, prop, c);
  if (!f) return false;
  json j = toJsonValue(v);
  if (f->type == FieldType::Int && j.is_number()) j = (int)std::lround(j.get<double>());
  try {
    if (!fieldSet(c, *f, j)) return false;
  } catch (...) {
    return false;
  }
  c->onEdited(s, *f);
  return true;
}

// a target made to match the kind of the start value (euler degrees -> rotation, a number -> a uniform vector)
static Value coerce(const Value& start, Value t) {
  if (start.kind == Value::Rotation && t.kind == Value::Vector) return Value(dquat(glm::radians(t.v)));
  if (start.kind == Value::Vector && t.kind == Value::Number) return Value(dvec3(t.v.x));
  if (start.kind == Value::Number && t.kind == Value::Vector) return Value(t.v.x);
  if (start.kind == Value::Json && t.kind != Value::Json) {
    Value r;
    r.kind = Value::Json;
    r.j = toJsonValue(t);
    return r;
  }
  return t;
}
static Value addTo(const Value& a, const Value& b) {
  if (a.kind == Value::Number || a.kind == Value::Vector) {
    Value r = a;
    r.v += b.v;
    return r;
  }
  if (a.kind == Value::Rotation) return Value(glm::normalize(a.q * b.q));
  return b;
}
static Value mixValues(const Value& a, const Value& b, float p) {
  switch (a.kind) {
    case Value::Number:
    case Value::Vector: {
      Value r = a;
      r.v = a.v + (b.v - a.v) * (double)p;
      return r;
    }
    case Value::Rotation: {   // slerp (overshoot from Back/Elastic: extrapolated along the same arc)
      dquat q = glm::slerp(a.q, b.q, (double)std::clamp(p, 0.0f, 1.0f));
      if (p > 1 || p < 0) {
        dquat d = b.q * glm::inverse(a.q);
        if (d.w < 0) d = -d;
        double ang = 2 * std::acos(std::clamp(d.w, -1.0, 1.0));
        dvec3 ax = glm::length(dvec3(d.x, d.y, d.z)) > 1e-9 ? glm::normalize(dvec3(d.x, d.y, d.z)) : dvec3(0, 1, 0);
        q = glm::angleAxis(ang * p, ax) * a.q;
      }
      return Value(q);
    }
    default: return p >= 1 ? b : a;
  }
}

// ---- the running tweens -------------------------------------------------------------------------------------------------
namespace {
struct Track {
  Step s;
  EaseId ease;
  Value a, b;
  bool ready = false;   // start/end worked out (first time the slot runs)
  bool dead = false;    // no such entity/property
};
struct Slot {   // steps that run together
  std::vector<Track> tracks;
  std::vector<std::function<void()>> calls;
  float seconds = 0;
};
struct Tween {
  Id id = 0;
  std::vector<Slot> slots;
  Options o;
  int slot = 0;
  double t = 0;         // time inside the slot
  double delay = 0;
  int run = 0;          // runs finished
  bool back = false;    // ping-pong: going back
  bool paused = false, done = false, single = false, entered = false;
  float total = 0;
};
struct State {
  std::vector<Tween> tweens;
  Id next = 1;
  bool wasPlaying = false;
};
State& st() {
  static State s;
  return s;
}

void prepare(Scene& sc, Track& tr) {
  if (tr.ready) return;
  tr.ready = true;
  Value cur;
  if (!getProp(sc, tr.s.entity, tr.s.prop, cur)) {
    tr.dead = true;
    KWARN("tween: entity %u has no property '%s'", tr.s.entity, tr.s.prop.c_str());
    return;
  }
  tr.a = tr.s.from ? coerce(cur, *tr.s.from) : cur;
  Value t = coerce(tr.a, tr.s.target);
  tr.b = tr.s.relative ? addTo(tr.a, t) : t;
}
void applyTrack(Scene& sc, Track& tr, float u, bool back) {
  if (tr.dead) return;
  float p = evalEase(tr.ease, back ? 1 - u : u);
  if (!setProp(sc, tr.s.entity, tr.s.prop, mixValues(tr.a, tr.b, p))) tr.dead = true;
}
void fire(const std::function<void()>& fn, const char* what) {
  if (!fn) return;
  try {
    fn();
  } catch (const std::exception& ex) {
    KERR("tween %s callback: %s", what, ex.what());
  }
}

// advance one tween; false when finished
bool advance(Scene& sc, Tween& tw, double dt) {
  if (tw.delay > 0) {
    tw.delay -= dt;
    if (tw.delay > 0) return true;
    dt = -tw.delay;
    tw.delay = 0;
  }
  int guard = 0;
  while (guard++ < 1000) {
    int n = (int)tw.slots.size();
    int si = tw.back ? n - 1 - tw.slot : tw.slot;
    Slot& s = tw.slots[si];
    if (!tw.entered) {   // entering a slot: start values, callbacks
      tw.entered = true;
      for (auto& tr : s.tracks) prepare(sc, tr);
      for (auto& c : s.calls) fire(c, "step");
    }
    double left = s.seconds - tw.t;
    bool finishes = dt >= left;
    tw.t = finishes ? s.seconds : tw.t + dt;
    for (auto& tr : s.tracks) {
      float u = tr.s.seconds > 0 ? (float)std::min(1.0, tw.t / tr.s.seconds) : 1.0f;
      applyTrack(sc, tr, u, tw.back);
    }
    if (tw.o.onUpdate && tw.total > 0) {
      double before = 0;
      for (int i = 0; i < tw.slot; i++) before += tw.slots[tw.back ? n - 1 - i : i].seconds;
      fire([&] { tw.o.onUpdate((float)std::min(1.0, (before + tw.t) / tw.total)); }, "update");
    }
    if (!finishes) return true;
    dt -= std::max(0.0, left);
    tw.t = 0;
    tw.entered = false;
    if (++tw.slot < n) continue;
    // a run ended
    tw.slot = 0;
    tw.run++;
    if (tw.o.loops >= 0 && tw.run > tw.o.loops) {
      fire(tw.o.onComplete, "complete");
      return false;
    }
    if (tw.o.pingPong) tw.back = !tw.back;
    fire(tw.o.onLoop, "loop");
    if (tw.total <= 0 && dt <= 0) return true;   // zero-length looping: one run per frame
  }
  return true;
}

Id add(Tween tw) {
  State& S = st();
  tw.id = S.next++;
  tw.delay = tw.o.delay;
  for (auto& s : tw.slots) tw.total += s.seconds;
  S.tweens.push_back(std::move(tw));
  return S.tweens.back().id;
}
}  // namespace

Step step(u32 entity, const std::string& prop, Value target, float seconds, const std::string& ease, bool with) {
  Step s;
  s.entity = entity, s.prop = prop, s.target = std::move(target), s.seconds = std::max(0.0f, seconds), s.ease = ease, s.with = with;
  return s;
}
Step wait(float seconds) {
  Step s;
  s.seconds = std::max(0.0f, seconds);
  return s;
}
Step call(std::function<void()> fn) {
  Step s;
  s.call = std::move(fn);
  s.with = false;
  return s;
}

Id sequence(std::vector<Step> steps, Options o) {
  Tween tw;
  tw.o = std::move(o);
  for (auto& s : steps) {
    if (tw.slots.empty() || !s.with) {
      // a callback right after a step runs when that step is over: it opens the next slot
      tw.slots.emplace_back();
    }
    Slot& sl = tw.slots.back();
    if (s.call) sl.calls.push_back(std::move(s.call));
    else if (s.prop.empty()) sl.seconds = std::max(sl.seconds, s.seconds);
    else {
      Track tr;
      tr.ease = parseEase(s.ease);
      tr.s = std::move(s);
      sl.seconds = std::max(sl.seconds, tr.s.seconds);
      sl.tracks.push_back(std::move(tr));
    }
  }
  if (tw.slots.empty()) return 0;
  return add(std::move(tw));
}

Id to(u32 entity, const std::string& prop, Value target, float seconds, const std::string& easeName, Options o) {
  if (o.exclusive)   // another to/from on the same property stops (sequences keep running)
    for (auto& t : st().tweens)
      if (t.single && !t.done && !t.slots.empty() && !t.slots[0].tracks.empty() && t.slots[0].tracks[0].s.entity == entity && t.slots[0].tracks[0].s.prop == prop) t.done = true;
  Step s = step(entity, prop, std::move(target), seconds, easeName);
  s.relative = o.relative;
  s.from = o.from;
  Tween tw;
  tw.single = true;
  tw.o = std::move(o);
  Slot sl;
  Track tr;
  tr.ease = parseEase(s.ease);
  tr.s = std::move(s);
  sl.seconds = tr.s.seconds;
  sl.tracks.push_back(std::move(tr));
  tw.slots.push_back(std::move(sl));
  return add(std::move(tw));
}
Id from(u32 entity, const std::string& prop, Value start, float seconds, const std::string& easeName, Options o) {
  Value cur;
  if (!getProp(engine().scene, entity, prop, cur)) return 0;
  o.from = std::move(start);
  return to(entity, prop, cur, seconds, easeName, std::move(o));
}

bool cancel(Id id) {
  for (auto& t : st().tweens)
    if (t.id == id && !t.done) return t.done = true;
  return false;
}
int cancelEntity(u32 entity, const std::string& prop) {
  int n = 0;
  for (auto& t : st().tweens) {
    if (t.done) continue;
    bool hit = false;
    for (auto& s : t.slots)
      for (auto& tr : s.tracks)
        if (tr.s.entity == entity && (prop.empty() || tr.s.prop == prop)) hit = true;
    if (hit) t.done = true, n++;
  }
  return n;
}
bool active(Id id) {
  for (auto& t : st().tweens)
    if (t.id == id) return !t.done;
  return false;
}
void pause(Id id, bool p) {
  for (auto& t : st().tweens)
    if (t.id == id) t.paused = p;
}
void clear() { st().tweens.clear(); }
int count() {
  int n = 0;
  for (auto& t : st().tweens) n += !t.done;
  return n;
}

void update(Scene& sc, double dt) {
  State& S = st();
  if (!sc.playing) {   // play stopped: tweens belonged to the play session
    if (S.wasPlaying) S.tweens.clear();
    S.wasPlaying = false;
    return;
  }
  if (!S.wasPlaying) S.tweens.clear();   // a new play session
  S.wasPlaying = true;
  // callbacks may add tweens: walk by index over the ones that exist now
  size_t n = S.tweens.size();
  for (size_t i = 0; i < n && i < S.tweens.size(); i++) {
    if (S.tweens[i].done || S.tweens[i].paused) continue;
    Tween tw = std::move(S.tweens[i]);   // (a callback adding tweens may reallocate the list)
    bool more = advance(sc, tw, dt);
    bool cancelled = S.tweens[i].done;   // cancelled from its own callback
    S.tweens[i] = std::move(tw);
    if (!more || cancelled) S.tweens[i].done = true;
  }
  std::erase_if(S.tweens, [](const Tween& t) { return t.done; });
}

json list() {
  json a = json::array();
  for (auto& t : st().tweens) {
    if (t.done) continue;
    json props = json::array();
    for (auto& s : t.slots)
      for (auto& tr : s.tracks) props.push_back(strf("%u.%s", tr.s.entity, tr.s.prop.c_str()));
    a.push_back({{"id", t.id}, {"steps", t.slots.size()}, {"step", t.slot}, {"time", t.t}, {"delay", std::max(0.0, t.delay)},
                 {"run", t.run}, {"loops", t.o.loops}, {"pingPong", t.o.pingPong}, {"back", t.back}, {"paused", t.paused}, {"props", props}});
  }
  return a;
}
}  // namespace kosmos::tween

namespace kosmos {
static json fail(const std::string& m) { return json{{"error", m}}; }
static json ok(json j) { return j; }
using kit::entityArg;
void registerTweens() {
  engine().addUpdateHook([](double dt) { tween::update(engine().scene, engine().paused ? 0.0 : dt); });
  registerCommand("tween.to", "tween.to <entity> <prop> <value | x y z> <seconds> [ease] [loops] [pingpong]: animate a property "
                  "(position, rotation (euler degrees), scale, Light.intensity, any Type.field) while playing", [](auto& a) {
    if (a.size() < 5) return fail("tween.to <entity> <prop> <value | x y z> <seconds> [ease] [loops] [pingpong]");
    Entity* e = entityArg(a[1]);
    if (!e) return fail("no entity " + a[1]);
    if (!engine().scene.playing) return fail("tweens run while playing");
    // numbers after the property: 1 or 3 values, then seconds
    std::vector<double> nums;
    size_t i = 3;
    for (; i < a.size(); i++) {
      char* end = nullptr;
      double v = strtod(a[i].c_str(), &end);
      if (end == a[i].c_str() || *end) break;
      nums.push_back(v);
      if (nums.size() == 4) { i++; break; }
    }
    if (nums.size() != 2 && nums.size() != 4) return fail("give a value (1 or 3 numbers) and the seconds");
    tween::Value v = nums.size() == 2 ? tween::Value(nums[0]) : tween::Value(dvec3(nums[0], nums[1], nums[2]));
    float secs = (float)nums.back();
    std::string ease = i < a.size() ? a[i++] : "inOutQuad";
    tween::Options o;
    if (i < a.size()) o.loops = std::atoi(a[i++].c_str());
    if (i < a.size()) o.pingPong = a[i] == "pingpong" || a[i] == "1" || a[i] == "true";
    tween::Value cur;
    if (!tween::getProp(engine().scene, e->id, a[2], cur)) return fail("no property " + a[2] + " on " + e->name);
    tween::Id id = tween::to(e->id, a[2], v, secs, ease, o);
    return ok({{"id", id}});
  });
  registerCommand("tween.list", "tween.list: running tweens", [](auto&) { return ok(tween::list()); });
  registerCommand("tween.cancel", "tween.cancel <id> | <entity>: stop tweens (they stay where they are)", [](auto& a) {
    if (a.size() < 2) return fail("tween.cancel <id> | <entity>");
    if (Entity* e = entityArg(a[1]); e && !tween::active((tween::Id)std::atoi(a[1].c_str())))
      return ok({{"cancelled", tween::cancelEntity(e->id)}});
    return ok({{"cancelled", tween::cancel((tween::Id)std::atoi(a[1].c_str())) ? 1 : 0}});
  });
  registerCommand("tween.eases", "tween.eases [name t]: the easing curves (or one curve's value at t)", [](auto& a) {
    if (a.size() >= 3) return ok({{"value", tween::ease(a[1], (float)std::atof(a[2].c_str()))}});
    return ok(tween::easeNames());
  });
}
}  // namespace kosmos
