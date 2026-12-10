// vgraph_nodes.cpp: the visual scripting node library (vgraph.h). Built-in nodes (events, flow, maths, variables,
// actions), then nodes made from what the engine declares: every reflected component field (get / set), the Entity
// type's properties and methods, and every library function in data/luau/kosmos.d.luau (scene, items, stats, health,
// audio, tween, timeline, dialogue, quests, ui, store...). Reading the definitions keeps nodes and scripts in step.
#include <algorithm>
#include <regex>
#include <set>

#include "scene.h"
#include "vgraph.h"

namespace kosmos::vgraph {

namespace {
std::vector<NodeDef> g_lib;
bool g_built = false;

PinDef P(const std::string& n, PinType t, json def = nullptr, const std::string& label = "") { return PinDef{n, t, def, label}; }
PinDef X(const std::string& n = "then", const std::string& label = "") { return PinDef{n, PinType::Exec, nullptr, label}; }

NodeDef& add(std::string id, std::string title, std::string cat, NodeKind k, std::vector<PinDef> ins, std::vector<PinDef> outs,
             std::string code = "", std::string help = "") {
  NodeDef d;
  d.id = std::move(id), d.title = std::move(title), d.category = std::move(cat), d.kind = k;
  d.ins = std::move(ins), d.outs = std::move(outs), d.code = std::move(code), d.help = std::move(help);
  g_lib.push_back(std::move(d));
  return g_lib.back();
}
NodeDef& pure(std::string id, std::string title, std::string cat, std::vector<PinDef> ins, PinType out, std::string code, std::string help = "") {
  return add(id, title, cat, NodeKind::Pure, ins, {P("value", out)}, code, help);
}
NodeDef& action(std::string id, std::string title, std::string cat, std::vector<PinDef> ins, std::string code, std::string help = "",
                std::vector<PinDef> outs = {}) {
  std::vector<PinDef> i{X("in", " ")};
  i.insert(i.end(), ins.begin(), ins.end());
  std::vector<PinDef> o{X("then", " ")};
  o.insert(o.end(), outs.begin(), outs.end());
  return add(id, title, cat, NodeKind::Exec, i, o, code, help);
}
NodeDef& event(std::string id, std::string title, std::string method, std::vector<PinDef> outs, std::string help) {
  std::vector<PinDef> o{X("then", " ")};
  o.insert(o.end(), outs.begin(), outs.end());
  NodeDef& d = add(id, title, "Events", NodeKind::Event, {}, o, "", help);
  d.method = method;
  return d;
}

void builtins() {
  // ---- events (when something happens: the script method they fill) ----
  event("event.start", "On start", "start", {}, "When the game starts (or the entity appears while playing)");
  event("event.update", "Every frame", "update", {P("dt", PinType::Number, nullptr, "seconds")}, "Every frame while playing; dt: seconds since the last");
  event("event.stop", "On stop", "stop", {}, "When the game stops or the entity goes away");
  event("event.input", "Input action", "update", {}, "When a player presses (or releases, or holds) an input action (Project Settings > Input)")
      .params = {{"action", "jump"}, {"when", "pressed"}};
  event("event.trigger", "Trigger / collision", "contact", {P("other", PinType::Entity), P("point", PinType::Vec3)},
        "When something enters (or leaves) this entity's trigger, or bumps into it")
      .params = {{"kind", "TriggerEnter"}};
  event("event.interact", "When used", "interact", {P("user", PinType::Entity)}, "When a player uses this entity (it needs an Interactable)");
  event("event.hurt", "When hurt", "hurt", {P("by", PinType::Entity), P("amount", PinType::Number)}, "When this entity takes damage (it needs Health)");
  event("event.died", "When it dies", "died", {P("killer", PinType::Entity)}, "When this entity's health reaches zero");
  event("event.kit", "Kit event", "", {P("other", PinType::Entity), P("args", PinType::Table)},
        "A gameplay event this entity gets: pickup, dropped, used, equipped, healed, revived, killed, crafted, waterEnter, waterExit, spotted, lost, heard...")
      .params = {{"name", "pickup"}};
  event("event.timer", "Every N seconds", "start", {}, "Again and again while playing, every so many seconds").params = {{"seconds", 1.0}};
  event("event.custom", "Custom event", "", {P("a", PinType::Any), P("b", PinType::Any)},
        "An event of your own: Call custom event runs it (on this entity or another: other:send)")
      .params = {{"name", "opened"}};
  event("event.broadcast", "Broadcast received", "start", {P("entity", PinType::Entity), P("other", PinType::Entity), P("value", PinType::Any)},
        "When anyone broadcasts this message (Broadcast), or a gameplay event happens anywhere (died, pickup...)")
      .params = {{"name", "scoreChanged"}};
  event("event.playerJoined", "Player joined", "start", {P("player", PinType::Entity), P("index", PinType::Number)},
        "When a player's character appears: the local players and, in a network session on the server, everyone who joins");

  // ---- flow ----
  add("flow.branch", "Branch (if)", "Flow", NodeKind::Flow, {X("in", " "), P("condition", PinType::Bool, true)}, {X("true"), X("false")}, "",
      "Goes one way when the condition is true, the other way when it is false");
  add("flow.sequence", "Sequence", "Flow", NodeKind::Flow, {X("in", " ")}, {X("then1", "1"), X("then2", "2"), X("then3", "3"), X("then4", "4")}, "",
      "Runs each output in turn: 1, then 2, then 3, then 4");
  add("flow.foreach", "For each", "Flow", NodeKind::Flow, {X("in", " "), P("list", PinType::Table)},
      {X("body", "each"), P("item", PinType::Any), P("index", PinType::Number), X("done")}, "", "Runs 'each' for every item of a list, then 'done'");
  add("flow.for", "For loop", "Flow", NodeKind::Flow, {X("in", " "), P("first", PinType::Number, 1), P("last", PinType::Number, 10)},
      {X("body", "each"), P("i", PinType::Number), X("done")}, "", "Counts from first to last, running 'each' every time, then 'done'");
  add("flow.while", "While", "Flow", NodeKind::Flow, {X("in", " "), P("condition", PinType::Bool, false)}, {X("body", "each"), X("done")}, "",
        "Runs 'each' while the condition is true (stopped after 'max loops' so the game cannot freeze)")
      .params = {{"max", 10000}};
  add("flow.delay", "Delay", "Flow", NodeKind::Flow, {X("in", " "), P("seconds", PinType::Number, 1.0)}, {X("then", "after")}, "",
      "Waits, then goes on (the rest of the event goes on at once)");
  add("flow.gate", "Gate", "Flow", NodeKind::Flow, {X("enter"), X("open"), X("close"), X("toggle")}, {X("exit")}, "",
        "Lets 'enter' through to 'exit' only while open")
      .params = {{"open", true}};
  add("flow.once", "Do once", "Flow", NodeKind::Flow, {X("in", " "), X("reset")}, {X("then", "first time")}, "", "Goes on the first time only (until reset)");
  add("flow.flipflop", "Flip flop", "Flow", NodeKind::Flow, {X("in", " ")}, {X("a", "A"), X("b", "B"), P("isA", PinType::Bool)}, "",
      "Goes to A, then B, then A again...");

  // ---- variables, custom events, messages ----
  add("var.get", "Get variable", "Variables", NodeKind::Pure, {}, {P("value", PinType::Any)}, "", "A variable's value").params = {{"name", ""}};
  action("var.set", "Set variable", "Variables", {P("value", PinType::Any)}, "", "Changes a variable", {P("value", PinType::Any)}).params = {{"name", ""}};
  action("var.add", "Add to variable", "Variables", {P("amount", PinType::Number, 1)}, "", "Adds to a number variable (score += 1)",
         {P("value", PinType::Number)})
      .params = {{"name", ""}};
  action("custom.call", "Call custom event", "Variables", {P("target", PinType::Entity), P("a", PinType::Any), P("b", PinType::Any)}, "",
         "Runs a Custom event: on this entity, or on another (its script)")
      .params = {{"name", "opened"}};
  action("custom.broadcast", "Broadcast", "Variables", {P("value", PinType::Any)}, "events.emit($name, $self.entity, nil, $value)",
         "Tells every 'Broadcast received' listening for this name (any entity)")
      .params = {{"name", "scoreChanged"}};

  // ---- values ----
  pure("value.number", "Number", "Values", {}, PinType::Number, "$value").params = {{"value", 0}};
  pure("value.string", "Text", "Values", {}, PinType::String, "$value").params = {{"value", ""}};
  pure("value.bool", "True / false", "Values", {}, PinType::Bool, "$value").params = {{"value", true}};
  pure("value.vec3", "Vector", "Values", {P("x", PinType::Number, 0), P("y", PinType::Number, 0), P("z", PinType::Number, 0)}, PinType::Vec3,
       "vec3($x, $y, $z)", "A position or direction from x, y, z");
  add("value.break", "Split vector", "Values", NodeKind::Pure, {P("v", PinType::Vec3)},
      {P("x", PinType::Number), P("y", PinType::Number), P("z", PinType::Number)}, "", "A vector's x, y and z")
      .outCode = {"($v).x", "($v).y", "($v).z"};
  pure("value.self", "This entity", "Values", {}, PinType::Entity, "$self.entity", "The entity this script is on");
  pure("value.player", "Player", "Values", {P("index", PinType::Number, 1)}, PinType::Entity, "scene.player($index)", "A local player's character (1: the first)");
  pure("value.find", "Find entity", "Values", {P("name", PinType::String, "")}, PinType::Entity, "scene.find($name)", "The entity with this name");
  pure("value.time", "Game time", "Values", {}, PinType::Number, "scene.time", "Seconds since the game started");
  pure("value.isServer", "Is server", "Values", {}, PinType::Bool, "engine.server", "True on a network session's server (it decides the game)");

  // ---- maths and logic ----
  struct Op { const char *id, *title, *code; PinType a, b, r; };
  const Op ops[] = {{"math.add", "Add (+)", "($a + $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.sub", "Subtract (-)", "($a - $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.mul", "Multiply (*)", "($a * $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.div", "Divide (/)", "($a / $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.mod", "Remainder (%)", "($a % $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.min", "Smaller of", "math.min($a, $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.max", "Larger of", "math.max($a, $b)", PinType::Number, PinType::Number, PinType::Number},
                    {"math.lt", "Less than (<)", "($a < $b)", PinType::Number, PinType::Number, PinType::Bool},
                    {"math.le", "At most (<=)", "($a <= $b)", PinType::Number, PinType::Number, PinType::Bool},
                    {"math.gt", "Greater than (>)", "($a > $b)", PinType::Number, PinType::Number, PinType::Bool},
                    {"math.ge", "At least (>=)", "($a >= $b)", PinType::Number, PinType::Number, PinType::Bool},
                    {"math.eq", "Equal (==)", "($a == $b)", PinType::Any, PinType::Any, PinType::Bool},
                    {"math.ne", "Not equal (~=)", "($a ~= $b)", PinType::Any, PinType::Any, PinType::Bool},
                    {"logic.and", "And", "($a and $b)", PinType::Bool, PinType::Bool, PinType::Bool},
                    {"logic.or", "Or", "($a or $b)", PinType::Bool, PinType::Bool, PinType::Bool},
                    {"vec.add", "Add vectors", "($a + $b)", PinType::Vec3, PinType::Vec3, PinType::Vec3},
                    {"vec.sub", "Subtract vectors", "($a - $b)", PinType::Vec3, PinType::Vec3, PinType::Vec3},
                    {"vec.scale", "Scale vector", "($a * $b)", PinType::Vec3, PinType::Number, PinType::Vec3},
                    {"vec.distance", "Distance", "($a):distance($b)", PinType::Vec3, PinType::Vec3, PinType::Number},
                    {"vec.dot", "Dot product", "($a):dot($b)", PinType::Vec3, PinType::Vec3, PinType::Number},
                    {"vec.cross", "Cross product", "($a):cross($b)", PinType::Vec3, PinType::Vec3, PinType::Vec3},
                    {"text.join", "Join text", "(tostring($a) .. tostring($b))", PinType::Any, PinType::Any, PinType::String}};
  for (auto& o : ops) {
    json da = o.a == PinType::Number ? json(0) : o.a == PinType::Bool ? json(true) : o.a == PinType::String ? json("") : json(nullptr);
    json db = o.b == PinType::Number ? json(std::string(o.id) == "math.div" || std::string(o.id) == "vec.scale" ? 1 : 0) : o.b == PinType::Bool ? json(true) : json(nullptr);
    pure(o.id, o.title, o.id[0] == 'v' ? "Vectors" : o.id[0] == 'l' ? "Logic" : o.id[0] == 't' ? "Text" : "Maths", {P("a", o.a, da), P("b", o.b, db)}, o.r, o.code);
  }
  pure("logic.not", "Not", "Logic", {P("a", PinType::Bool, false)}, PinType::Bool, "(not $a)");
  pure("logic.select", "Pick (if-else value)", "Logic", {P("condition", PinType::Bool, true), P("yes", PinType::Any), P("no", PinType::Any)}, PinType::Any,
       "(if $condition then $yes else $no)", "One value when the condition is true, the other when false");
  pure("math.random", "Random number", "Maths", {P("min", PinType::Number, 0), P("max", PinType::Number, 1)}, PinType::Number,
       "($min + math.random() * ($max - $min))");
  pure("math.randomInt", "Random whole number", "Maths", {P("min", PinType::Number, 1), P("max", PinType::Number, 6)}, PinType::Number,
       "math.random($min, $max)");
  pure("math.clamp", "Clamp", "Maths", {P("value", PinType::Number, 0), P("min", PinType::Number, 0), P("max", PinType::Number, 1)}, PinType::Number,
       "math.clamp($value, $min, $max)");
  pure("math.lerp", "Blend (lerp)", "Maths", {P("a", PinType::Number, 0), P("b", PinType::Number, 1), P("t", PinType::Number, 0.5)}, PinType::Number,
       "($a + ($b - $a) * $t)");
  for (const char* f : {"abs", "floor", "ceil", "sqrt", "sin", "cos"})
    pure(std::string("math.") + f, f, "Maths", {P("x", PinType::Number, 0)}, PinType::Number, std::string("math.") + f + "($x)");
  pure("math.round", "round", "Maths", {P("x", PinType::Number, 0)}, PinType::Number, "math.round($x)");
  pure("vec.length", "Vector length", "Vectors", {P("v", PinType::Vec3)}, PinType::Number, "($v):length()");
  pure("vec.normalize", "Normalize", "Vectors", {P("v", PinType::Vec3)}, PinType::Vec3, "($v):normalized()");
  pure("vec.lerp", "Blend vectors", "Vectors", {P("a", PinType::Vec3), P("b", PinType::Vec3), P("t", PinType::Number, 0.5)}, PinType::Vec3,
       "($a):lerp($b, $t)");
  pure("text.tostring", "To text", "Text", {P("value", PinType::Any)}, PinType::String, "tostring($value)");
  pure("text.number", "Text to number", "Text", {P("text", PinType::String, "0")}, PinType::Number, "(tonumber($text) or 0)");
  pure("list.count", "List length", "Lists", {P("list", PinType::Table)}, PinType::Number, "#($list)");
  pure("list.get", "List item", "Lists", {P("list", PinType::Table), P("index", PinType::Number, 1)}, PinType::Any, "($list)[$index]");
  pure("table.field", "Field of", "Lists", {P("table", PinType::Table), P("key", PinType::String, "")}, PinType::Any, "($table)[$key]",
       "A field of a table (an event's args, a result)");

  // ---- actions ----
  action("act.print", "Print", "Actions", {P("text", PinType::Any, "Hello")}, "print($text)", "Writes to the console (for testing)");
  action("act.notify", "Show message", "Actions", {P("text", PinType::String, "Hello"), P("seconds", PinType::Number, 3)},
         "ui.notify(tostring($text), $seconds)", "A message on every player's screen");
  action("act.destroy", "Destroy", "Entities", {P("entity", PinType::Entity)}, "$entity:destroy()", "Removes an entity (at the end of the frame)");
  action("act.spawn", "Spawn prefab", "Entities", {P("prefab", PinType::String, "prefabs/crate.prefab.json"), P("position", PinType::Vec3)},
         "scene.spawn($prefab, $position)", "Places a prefab (or a model) in the world", {P("entity", PinType::Entity)});
  action("act.moveTo", "Tween to", "Entities",
         {P("entity", PinType::Entity), P("property", PinType::String, "position"), P("to", PinType::Any), P("seconds", PinType::Number, 1),
          P("ease", PinType::String, "quadInOut")},
         "tween.to($entity, $property, $to, $seconds, $ease)", "Animates a property (position, rotation, scale, Light.intensity...) smoothly");
  action("act.sound", "Play sound", "Audio", {P("clip", PinType::String, "synth:pickup"), P("at", PinType::Entity)},
         "$self.entity:play($clip)", "Plays a sound from this entity (synth:door_open, a file...)");
}

// ---- nodes from the definitions (data/luau/kosmos.d.luau) and the reflected components ----------------------------------
PinType typeOfDecl(std::string t, bool& optional, bool& skip) {
  optional = false, skip = false;
  while (!t.empty() && isspace((unsigned char)t.back())) t.pop_back();
  while (!t.empty() && isspace((unsigned char)t[0])) t.erase(0, 1);
  if (t.ends_with("?")) optional = true, t.pop_back();
  if (t.size() > 2 && t[0] == '(' && t.back() == ')') t = t.substr(1, t.size() - 2);
  if (t.ends_with("?")) optional = true, t.pop_back();
  if (t.find("->") != std::string::npos) {   // a callback: not a pin
    skip = true;
    return PinType::Any;
  }
  if (t == "number") return PinType::Number;
  if (t == "string" || t[0] == '"') return PinType::String;
  if (t == "boolean") return PinType::Bool;
  if (t == "vec3") return PinType::Vec3;
  if (t == "quat") return PinType::Quat;
  if (t == "Entity") return PinType::Entity;
  if (t[0] == '{' || t.find("Options") != std::string::npos || t == "HitInfo" || t == "RayHit") return PinType::Table;
  return PinType::Any;
}
std::vector<std::string> splitTop(const std::string& s) {   // "a: x, b: { c, d }" -> top-level parts
  std::vector<std::string> r;
  int depth = 0;
  std::string cur;
  for (char c : s) {
    if (c == '(' || c == '{' || c == '<') depth++;
    if (c == ')' || c == '}' || c == '>') depth--;
    if (c == ',' && depth == 0) {
      r.push_back(cur);
      cur.clear();
    } else cur += c;
  }
  if (!cur.empty() && cur.find_first_not_of(" \t") != std::string::npos) r.push_back(cur);
  return r;
}
std::string cap(std::string s) {
  if (!s.empty()) s[0] = (char)toupper((unsigned char)s[0]);
  return s;
}
const std::set<std::string> kPureNames = {"get", "count", "find", "player", "value", "down", "pressed", "axis", "state", "stage", "stamina", "target",
                                           "canSee", "hostile", "faction", "at", "now", "unlocked", "stat", "def", "distance", "playing", "active",
                                           "time", "density", "ground", "gravity", "raycast", "overlapSphere", "list", "user", "explain", "effectTime",
                                           "tagged", "all", "selected", "frame", "key", "mouse", "enabled", "env", "toWorld", "toLocal", "has",
                                           "hasTag", "jointValue", "isValid", "child", "component", "canCraft", "recipes"};

void fromDefinitions() {
  std::string src;
  if (!readFile(paths::data("luau/kosmos.d.luau"), src)) return;
  static const std::set<std::string> skipLibs = {"editor", "files", "json", "http", "cursor"};
  // `declare lib: {` ... `}` blocks of `name: (args) -> ret,`
  size_t p = 0;
  static const std::regex fnRe(R"(^\s*(\w+):\s*\((.*)\)\s*->\s*(.+?),?\s*$)");
  while ((p = src.find("\ndeclare ", p)) != std::string::npos) {
    p += 9;
    size_t colon = src.find(':', p), nl = src.find('\n', p);
    if (colon == std::string::npos || colon > nl || src.compare(p, 9, "function ") == 0 || src.compare(p, 7, "extern ") == 0) continue;
    std::string lib = src.substr(p, colon - p);
    if (src.find('{', colon) > nl || skipLibs.count(lib)) continue;
    size_t end = src.find("\n}", p);
    std::string body = src.substr(nl + 1, end - nl - 1);
    size_t q = 0;
    while (q < body.size()) {
      size_t e = body.find('\n', q);
      if (e == std::string::npos) e = body.size();
      std::string line = body.substr(q, e - q);
      q = e + 1;
      std::smatch m;
      if (!std::regex_match(line, m, fnRe)) continue;
      std::string fn = m[1], args = m[2], ret = m[3];
      NodeDef d;
      d.id = "call:" + lib + "." + fn;
      d.title = cap(lib) + ": " + fn;
      d.category = cap(lib);
      d.keywords = {lib, fn};
      bool isPure = kPureNames.count(fn) > 0;
      d.kind = isPure ? NodeKind::Pure : NodeKind::Exec;
      if (!isPure) d.ins.push_back(X("in", " "));
      std::string call = lib + "." + fn + "(";
      bool bad = false;
      int n = 0;
      for (auto& a : splitTop(args)) {
        size_t c = a.find(':');
        if (c == std::string::npos) continue;
        std::string an = a.substr(0, c);
        an.erase(0, an.find_first_not_of(" \t"));
        if (an.rfind("...", 0) == 0) continue;
        bool opt, skip;
        PinType t = typeOfDecl(a.substr(c + 1), opt, skip);
        if (skip) {
          if (!opt) bad = true;   // a function that needs a callback: not a node
          break;
        }
        d.ins.push_back(P(an, t, opt ? json(nullptr) : t == PinType::Number ? json(0) : t == PinType::String ? json("") : t == PinType::Bool ? json(false) : json(nullptr)));
        call += std::string(n++ ? ", " : "") + "$" + an;
      }
      if (bad) continue;
      call += ")";
      d.code = call;
      if (!isPure) d.outs.push_back(X("then", " "));
      std::string r = ret;
      while (!r.empty() && isspace((unsigned char)r.back())) r.pop_back();
      if (r != "()") {
        std::string inner = r.size() > 2 && r[0] == '(' && r.back() == ')' ? r.substr(1, r.size() - 2) : r;
        auto rs = r[0] == '(' && inner.find("->") == std::string::npos ? splitTop(inner) : std::vector<std::string>{r};
        int k = 0;
        for (auto& rt : rs) {
          bool opt, skip;
          PinType t = typeOfDecl(rt, opt, skip);
          d.outs.push_back(P(k == 0 ? "result" : "result" + std::to_string(k + 1), t));
          k++;
        }
      }
      if (isPure && d.outs.empty()) continue;
      if (isPure && d.outs.size() > 1) {   // several results: an expression each (a select)
        for (size_t i = 0; i < d.outs.size(); i++) d.outCode.push_back("(select(" + std::to_string(i + 1) + ", " + call + "))");
      }
      g_lib.push_back(std::move(d));
    }
    p = end;
  }
  // the Entity type: properties (get / set) and methods (with a target pin)
  size_t a = src.find("declare extern type Entity with"), b = src.find("\nend", a);
  if (a == std::string::npos) return;
  std::string body = src.substr(a, b - a);
  static const std::regex propRe(R"(^\s*(\w+):\s*([^,]+)$)"), methRe(R"(^\s*function (\w+)\(self(?:,\s*(.*))?\):\s*(.+)$)");
  static const std::set<std::string> readOnly = {"id", "children", "worldPosition", "worldRotation", "framePosition", "forward", "right", "up",
                                                 "mass", "grounded", "script", "behaviour", "components", "valid", "tags", "props"};
  size_t q = 0;
  while (q < body.size()) {
    size_t e = body.find('\n', q);
    if (e == std::string::npos) e = body.size();
    std::string line = body.substr(q, e - q);
    q = e + 1;
    std::smatch m;
    if (std::regex_match(line, m, propRe)) {
      bool opt, skip;
      PinType t = typeOfDecl(m[2], opt, skip);
      std::string f = m[1];
      if (skip || f == "props") continue;
      NodeDef g;
      g.id = "eget:" + f, g.title = "Get " + f, g.category = "Entities", g.kind = NodeKind::Pure;
      g.ins = {P("entity", PinType::Entity)};
      g.outs = {P("value", t)};
      g.code = "($entity)." + f;
      g.keywords = {"entity", f};
      g_lib.push_back(g);
      if (readOnly.count(f)) continue;
      NodeDef s;
      s.id = "eset:" + f, s.title = "Set " + f, s.category = "Entities", s.kind = NodeKind::Exec;
      s.ins = {X("in", " "), P("entity", PinType::Entity), P("value", t, t == PinType::Bool ? json(true) : t == PinType::Number ? json(0) : json(nullptr))};
      s.outs = {X("then", " ")};
      s.code = "($entity)." + f + " = $value";
      s.keywords = {"entity", f};
      g_lib.push_back(s);
    } else if (std::regex_match(line, m, methRe)) {
      std::string fn = m[1], args = m[2], ret = m[3];
      if (fn == "get" || fn == "set" || fn == "add" || fn == "send" || fn == "component") continue;   // (by reflection / custom events instead)
      NodeDef d;
      d.id = "emethod:" + fn, d.title = "Entity: " + fn, d.category = "Entities", d.keywords = {"entity", fn};
      bool isPure = kPureNames.count(fn) > 0;
      d.kind = isPure ? NodeKind::Pure : NodeKind::Exec;
      if (!isPure) d.ins.push_back(X("in", " "));
      d.ins.push_back(P("entity", PinType::Entity));
      std::string call = "($entity):" + fn + "(";
      int n = 0;
      bool bad = false;
      for (auto& x : splitTop(args)) {
        size_t c = x.find(':');
        if (c == std::string::npos) continue;
        std::string an = x.substr(0, c);
        an.erase(0, an.find_first_not_of(" \t"));
        if (an.rfind("...", 0) == 0) continue;
        bool opt, skip;
        PinType t = typeOfDecl(x.substr(c + 1), opt, skip);
        if (skip) {
          bad = !opt;
          break;
        }
        d.ins.push_back(P(an, t, opt ? json(nullptr) : t == PinType::Number ? json(0) : t == PinType::String ? json("") : json(nullptr)));
        call += std::string(n++ ? ", " : "") + "$" + an;
      }
      if (bad) continue;
      d.code = call + ")";
      if (!isPure) d.outs.push_back(X("then", " "));
      bool opt, skip;
      std::string r = ret;
      while (!r.empty() && isspace((unsigned char)r.back())) r.pop_back();
      if (r != "()") d.outs.push_back(P("result", typeOfDecl(r, opt, skip)));
      if (isPure && d.outs.empty()) continue;
      g_lib.push_back(d);
    }
  }
}

PinType fieldPin(FieldType t) {
  switch (t) {
    case FieldType::Bool: return PinType::Bool;
    case FieldType::Vec3:
    case FieldType::Color:
    case FieldType::DVec3: return PinType::Vec3;
    case FieldType::String:
    case FieldType::Enum: return PinType::String;
    default: return PinType::Number;
  }
}
void fromComponents() {
  for (auto& t : componentTypes()) {
    if (t.name == "Script" || t.name == "PrefabLink") continue;
    for (auto& f : t.fields) {
      PinType pt = fieldPin(f.type);
      std::string path = t.name + "." + f.name;
      NodeDef g;
      g.id = "get:" + path, g.title = "Get " + path, g.category = "Components: " + t.name, g.kind = NodeKind::Pure;
      g.ins = {P("entity", PinType::Entity)};
      g.outs = {P("value", pt)};
      g.code = "($entity):get(\"" + path + "\")";
      g.help = f.tip;
      g.keywords = {t.name, f.name, "component"};
      g_lib.push_back(g);
      NodeDef s;
      s.id = "set:" + path, s.title = "Set " + path, s.category = "Components: " + t.name, s.kind = NodeKind::Exec;
      json d = pt == PinType::Bool ? json(true) : pt == PinType::Number ? json(0) : pt == PinType::String ? json("") : json(nullptr);
      s.ins = {X("in", " "), P("entity", PinType::Entity), P("value", pt, d)};
      s.outs = {X("then", " ")};
      s.code = "($entity):set(\"" + path + "\", $value)";
      s.help = f.tip;
      s.keywords = {t.name, f.name, "component"};
      g_lib.push_back(s);
    }
    NodeDef h;   // "Has <Type>"
    h.id = "has:" + t.name, h.title = "Has " + t.name, h.category = "Components: " + t.name, h.kind = NodeKind::Pure;
    h.ins = {P("entity", PinType::Entity)};
    h.outs = {P("value", PinType::Bool)};
    h.code = "($entity):has(\"" + t.name + "\")";
    g_lib.push_back(h);
  }
}
}  // namespace

const char* pinTypeName(PinType t) {
  static const char* n[] = {"exec", "any", "bool", "number", "string", "vec3", "quat", "entity", "table"};
  return n[(int)t];
}
PinType pinTypeOf(const std::string& s) {
  for (int i = 0; i < 9; i++)
    if (s == pinTypeName((PinType)i)) return (PinType)i;
  return PinType::Any;
}
bool pinsConnect(PinType from, PinType to) {
  if (from == PinType::Exec || to == PinType::Exec) return from == to;
  return from == to || from == PinType::Any || to == PinType::Any || (to == PinType::String && from == PinType::Number);
}

const std::vector<NodeDef>& library() {
  if (!g_built) {
    g_built = true;
    g_lib.clear();
    builtins();
    fromDefinitions();
    fromComponents();
  }
  return g_lib;
}
void refreshLibrary() { g_built = false; }
const NodeDef* def(const std::string& type) {
  for (auto& d : library())
    if (d.id == type) return &d;
  return nullptr;
}

// ---- pins a node has (variables, custom events and calls shape theirs from settings) ---------------------------------------
std::vector<PinDef> inputsOf(const Graph& g, const Node& n) {
  const NodeDef* d = def(n.type);
  if (!d) return {};
  std::vector<PinDef> r = d->ins;
  if (n.type == "var.set") {
    std::string name = n.params.value("name", "");
    for (auto& v : g.vars)
      if (v.name == name) r[1].type = v.type, r[1].def = v.def;
  }
  return r;
}
std::vector<PinDef> outputsOf(const Graph& g, const Node& n) {
  const NodeDef* d = def(n.type);
  if (!d) return {};
  std::vector<PinDef> r = d->outs;
  if (n.type == "var.get" || n.type == "var.set") {
    std::string name = n.params.value("name", "");
    for (auto& v : g.vars)
      if (v.name == name) (n.type == "var.get" ? r[0] : r[1]).type = v.type;
  }
  return r;
}

// ---- the graph file ----------------------------------------------------------------------------------------------------------
Node* Graph::node(int id) {
  for (auto& n : nodes)
    if (n.id == id) return &n;
  return nullptr;
}
const Node* Graph::node(int id) const {
  for (auto& n : nodes)
    if (n.id == id) return &n;
  return nullptr;
}
json Graph::toJson() const {
  json j = {{"format", "kosmos.vgraph/1"}};
  json vs = json::array(), ns = json::array(), ls = json::array(), cs = json::array();
  for (auto& v : vars) vs.push_back({{"name", v.name}, {"type", pinTypeName(v.type)}, {"default", v.def}, {"scope", v.entityScope ? "entity" : "graph"}});
  for (auto& n : nodes) {
    json o = {{"id", n.id}, {"type", n.type}, {"x", std::round(n.x)}, {"y", std::round(n.y)}};
    if (!n.params.empty()) o["params"] = n.params;
    if (!n.values.empty()) o["values"] = n.values;
    ns.push_back(o);
  }
  for (auto& l : links) ls.push_back({{"id", l.id}, {"from", {l.fromNode, l.fromPin}}, {"to", {l.toNode, l.toPin}}});
  for (auto& c : comments) cs.push_back({{"id", c.id}, {"x", c.x}, {"y", c.y}, {"w", c.w}, {"h", c.h}, {"text", c.text}, {"color", {c.color.x, c.color.y, c.color.z}}});
  j["vars"] = vs, j["nodes"] = ns, j["links"] = ls, j["comments"] = cs;
  return j;
}
Graph Graph::fromJson(const json& j) {
  Graph g;
  int top = 0;
  for (auto& v : j.value("vars", json::array()))
    g.vars.push_back({v.value("name", ""), pinTypeOf(v.value("type", "number")), v.value("default", json(0)), v.value("scope", "entity") == "entity"});
  for (auto& n : j.value("nodes", json::array())) {
    Node x;
    x.id = n.value("id", 0), x.type = n.value("type", ""), x.x = n.value("x", 0.0f), x.y = n.value("y", 0.0f);
    x.params = n.value("params", json::object()), x.values = n.value("values", json::object());
    top = std::max(top, x.id);
    g.nodes.push_back(x);
  }
  for (auto& l : j.value("links", json::array())) {
    Link x;
    x.id = l.value("id", 0);
    if (l.contains("from") && l["from"].size() == 2) x.fromNode = l["from"][0].get<int>(), x.fromPin = l["from"][1].get<std::string>();
    if (l.contains("to") && l["to"].size() == 2) x.toNode = l["to"][0].get<int>(), x.toPin = l["to"][1].get<std::string>();
    top = std::max(top, x.id);
    g.links.push_back(x);
  }
  for (auto& c : j.value("comments", json::array())) {
    Comment x;
    x.id = c.value("id", 0), x.x = c.value("x", 0.0f), x.y = c.value("y", 0.0f), x.w = c.value("w", 300.0f), x.h = c.value("h", 160.0f);
    x.text = c.value("text", "");
    if (c.contains("color") && c["color"].size() == 3) x.color = vec3(c["color"][0].get<float>(), c["color"][1].get<float>(), c["color"][2].get<float>());
    top = std::max(top, x.id);
    g.comments.push_back(x);
  }
  g.nextId = top + 1;
  return g;
}

}  // namespace kosmos::vgraph
