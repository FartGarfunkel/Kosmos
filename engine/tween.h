// tween.h (parity1): tweens. Animate any entity property over time with an easing curve: the transform ("position",
// "rotation", "scale": local to the parent) or any reflected component field by name ("Light.intensity",
// "Light.color", "MeshRenderer.tint", "RigidBody.size", "Vehicle.d.halfSize"...: what ent.set and the inspector use).
// Numbers and vectors are interpolated; rotations slerp (a rotation target may be a quat or euler degrees); bools,
// enums and strings switch at the end. Bodies follow tweened positions/rotations (kinematic doors and lifts).
// Tweens run while playing (scene time: paused stops them) and are all dropped when play stops.
//
//   tween::to(door, "position", dvec3(0, 0, 2), 1.2f, "inOutQuad");
//   tween::Options o; o.loops = -1; o.pingPong = true; o.delay = 0.5f;
//   tween::to(lamp, "Light.intensity", 5.0, 0.8f, "outSine", o);
//   tween::sequence({tween::step(door, "position", dvec3(0, 0, 2), 1), tween::wait(2),
//                    tween::step(door, "position", dvec3(0), 1), tween::call([] { KLOG("closed"); })});
// Steps marked `with` run alongside the step before (slide and fade together).
// Eases (Robert Penner's set): linear, in/out/inOut + Quad Cubic Quart Quint Sine Expo Circ Back Elastic Bounce
// ("outQuad", "inOutBack"; also "easeOutQuad", case-insensitive). Unknown names are linear.
// Luau: tween.to(e, "Light.intensity", 5, 1.2, "outQuad"[, {delay, loops, pingPong, relative, from, onComplete,
// onLoop}]) -> id, tween.from(...), tween.sequence({ {e, prop, value, secs[, ease[, {with=true}]]}, secs, fn, ... }[, opts]),
// tween.cancel(id | e[, prop]), tween.active(id), tween.pause(id[, on]), tween.ease(name, t), tween.count().
// Commands: tween.to <entity> <prop> <value | x y z> <seconds> [ease] [loops] [pingpong], tween.list, tween.cancel
// <id|entity>, tween.eases.
#pragma once
#include <optional>

#include "core.h"

namespace kosmos {
class Scene;

namespace tween {
using Id = u32;

// a value a tween moves to: a number, a vector, a rotation, or anything ent.set takes (json)
struct Value {
  enum Kind : u8 { Number, Vector, Rotation, Json } kind = Number;
  dvec3 v{0};
  dquat q{1, 0, 0, 0};
  json j;
  Value() = default;
  Value(double x) : v(x, 0, 0) {}
  Value(int x) : v(x, 0, 0) {}
  Value(float x) : v(x, 0, 0) {}
  Value(dvec3 x) : kind(Vector), v(x) {}
  Value(vec3 x) : kind(Vector), v(x) {}
  Value(dquat x) : kind(Rotation), q(x) {}
  static Value fromJson(const json& x);   // number, [x,y,z], {"w","x","y","z"} quat, else as is
};

struct Options {
  float delay = 0;                     // seconds before it starts (start values are read then)
  int loops = 0;                       // extra runs: 0 = once, -1 = forever
  bool pingPong = false;               // every other run goes back
  bool relative = false;               // the target is added to the start value
  bool exclusive = true;               // to/from: stops other to/from tweens on the same entity and property
  std::optional<Value> from;           // start here instead of the current value
  std::function<void()> onComplete, onLoop;
  std::function<void(float)> onUpdate; // progress 0..1 of the current run
};

struct Step {
  u32 entity = 0;
  std::string prop;                    // empty: a wait or a call
  Value target;
  float seconds = 0;
  std::string ease = "linear";
  bool with = false;                   // runs alongside the step before instead of after it
  bool relative = false;
  std::optional<Value> from;
  std::function<void()> call;          // a callback step
};
Step step(u32 entity, const std::string& prop, Value target, float seconds, const std::string& ease = "inOutQuad", bool with = false);
Step wait(float seconds);
Step call(std::function<void()> fn);

Id to(u32 entity, const std::string& prop, Value target, float seconds, const std::string& ease = "inOutQuad", Options o = {});
Id from(u32 entity, const std::string& prop, Value start, float seconds, const std::string& ease = "inOutQuad", Options o = {});   // from start to the current value
Id sequence(std::vector<Step> steps, Options o = {});
bool cancel(Id id);
int cancelEntity(u32 entity, const std::string& prop = "");   // how many were cancelled
bool active(Id id);
void pause(Id id, bool paused = true);
void clear();
int count();

// easing: t 0..1 -> 0..1 (Back and Elastic overshoot)
float ease(const std::string& name, float t);
const std::vector<std::string>& easeNames();

// properties (also for other systems): read / write an entity's property as a Value (false: no such property)
bool getProp(Scene& s, u32 entity, const std::string& prop, Value& out);
bool setProp(Scene& s, u32 entity, const std::string& prop, const Value& v);

void update(Scene& s, double dt);      // the engine calls this once per frame (registerTweens hooks it)
json list();
}  // namespace tween

void registerTweens();                 // Engine::init: the update hook and tween.* commands
}  // namespace kosmos
