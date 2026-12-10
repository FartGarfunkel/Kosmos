// vgraph_compile.cpp: a visual script graph -> Luau (vgraph.h). Each event node fills a script method (start, update,
// interact...: several of the same kind run one after the other); exec wires become statements in order, flow nodes
// become if / for / while / timer.after; pure nodes become expressions where their values are used; an action's results
// are locals that the nodes after it may use. Every exec wire calls vgraph.trace(gid, wire) first (the editor's live
// highlighting; nothing in a game build). Errors are kept per node; a graph with errors does not replace its Luau.
#include <algorithm>
#include <filesystem>
#include <functional>
#include <regex>
#include <set>
#include <sstream>

#include "vgraph.h"

namespace kosmos::vgraph {

namespace {
struct Ctx {
  const Graph& g;
  Compiled& out;
  std::vector<std::string> lines;   // the body being written (one entry per line)
  std::vector<std::set<std::string>> scope;   // locals visible here (block by block)
  std::string fn;                   // the method being written
  std::vector<int> stack;           // exec nodes being emitted (loops in the wiring)
  int depth = 0;
  std::unordered_map<int, std::string> nodeFn;   // exec node -> the method it was written into
  explicit Ctx(const Graph& gg, Compiled& o) : g(gg), out(o) {}

  void err(int node, const std::string& m) {
    if (!out.errors.count(node)) out.errors[node] = m;
  }
  void line(int indent, const std::string& s0) {
    // (x).f / (x):m() with a plain name in the brackets: no brackets; a statement still starting with "(" gets ";"
    // first (Luau would read it as the arguments of the line before)
    static const std::regex simple(R"((^|[^A-Za-z0-9_\])\]])\(([A-Za-z_][A-Za-z0-9_.]*)\)(?=[:.\[]))");
    std::string s = std::regex_replace(s0, simple, "$1$2");
    if (!s.empty() && s[0] == '(') s = ";" + s;
    lines.push_back(std::string(indent * 2, ' ') + s);
  }
  int here() const { return (int)lines.size(); }   // (the index the next line gets, fixed up to file lines later)
  bool visible(const std::string& local) const {
    for (auto& s : scope)
      if (s.count(local)) return true;
    return false;
  }
  const Link* linkInto(int node, const std::string& pin) const {
    for (auto& l : g.links)
      if (l.toNode == node && l.toPin == pin) return &l;
    return nullptr;
  }
  std::vector<const Link*> linksFrom(int node, const std::string& pin) const {
    std::vector<const Link*> r;
    for (auto& l : g.links)
      if (l.fromNode == node && l.fromPin == pin) r.push_back(&l);
    return r;
  }
};

std::string luaString(const std::string& s) {
  std::string r = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') r += '\\', r += c;
    else if (c == '\n') r += "\\n";
    else r += c;
  }
  return r + "\"";
}
std::string luaNumber(double v) {
  if (std::isnan(v) || std::isinf(v)) return "0";
  std::string s = strf("%.10g", v);
  return s;
}
std::string ident(std::string s) {   // a safe Luau name from a user's name
  std::string r;
  for (char c : s) r += isalnum((unsigned char)c) || c == '_' ? c : '_';
  if (r.empty() || isdigit((unsigned char)r[0])) r = "_" + r;
  return r;
}
std::string literal(const json& v, PinType t) {
  if (t == PinType::Entity || (v.is_string() && t == PinType::Any && (v == "self" || v == "player"))) {
    std::string s = v.is_string() ? v.get<std::string>() : "";
    if (s.empty() || s == "self") return "self.entity";
    if (s == "player") return "scene.player()";
    return "scene.find(" + luaString(s) + ")";
  }
  if (v.is_null()) return "nil";
  if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
  if (v.is_number()) return luaNumber(v.get<double>());
  if (v.is_string()) {
    if (t == PinType::Number) return luaNumber(atof(v.get<std::string>().c_str()));
    return luaString(v.get<std::string>());
  }
  if (v.is_array() && v.size() == 3 && v[0].is_number()) return "vec3(" + luaNumber(v[0].get<double>()) + ", " + luaNumber(v[1].get<double>()) + ", " + luaNumber(v[2].get<double>()) + ")";
  if (v.is_array() || v.is_object()) return "nil";
  return "nil";
}
std::string varRef(const Graph& g, const std::string& name, bool& ok) {
  for (auto& v : g.vars)
    if (v.name == name) {
      ok = true;
      return v.entityScope ? "self.props." + ident(name) : "shared." + ident(name);
    }
  ok = false;
  return "nil";
}
std::string localOf(int node, const std::string& pin) { return "v" + std::to_string(node) + "_" + ident(pin); }

// the param names of a method's function, and how an event's outputs read from them
std::string params(const std::string& method, const NodeDef& d) {
  if (method == "update") return "dt";
  if (method == "contact") return "ev";
  if (d.id == "event.interact" || d.id == "event.hurt" || d.id == "event.died" || d.id == "event.kit") return "other, args";
  if (d.id == "event.custom") return "a, b";
  return "";
}
std::string eventOut(const Node& n, const std::string& pin) {
  const std::string& t = n.type;
  if (t == "event.update" && pin == "dt") return "dt";
  if (t == "event.trigger") return pin == "other" ? "ev.other" : "ev.point";
  if (t == "event.interact" || t == "event.died") return "other";
  if (t == "event.hurt") return pin == "by" ? "other" : "(if type(args) == \"table\" then (args.amount or 0) else 0)";
  if (t == "event.kit") return pin == "other" ? "other" : "args";
  if (t == "event.custom") return pin;
  if (t == "event.broadcast") return pin == "entity" ? "e" : pin == "other" ? "o" : "x";
  if (t == "event.playerJoined") return pin == "player" ? "e" : "i";
  return "nil";
}

std::string expr(Ctx& c, int node, const std::string& pin, PinType want, const json& fallback);

// a template with $pins / $params filled
std::string fill(Ctx& c, const Node& n, const std::string& tpl) {
  std::vector<PinDef> ins = inputsOf(c.g, n);
  std::string r;
  for (size_t i = 0; i < tpl.size();) {
    if (tpl[i] != '$') {
      r += tpl[i++];
      continue;
    }
    size_t j = i + 1;
    while (j < tpl.size() && (isalnum((unsigned char)tpl[j]) || tpl[j] == '_')) j++;
    std::string name = tpl.substr(i + 1, j - i - 1);
    i = j;
    if (name == "self") {
      r += "self";
      continue;
    }
    bool done = false;
    for (auto& p : ins)
      if (p.name == name) {
        json v = n.values.contains(name) ? n.values[name] : p.def;
        r += expr(c, n.id, name, p.type, v);
        done = true;
        break;
      }
    if (done) continue;
    const NodeDef* d = def(n.type);
    if (d && d->params.contains(name)) r += literal(n.params.contains(name) ? n.params[name] : d->params[name], PinType::Any);
    else if (n.params.contains(name)) r += literal(n.params[name], PinType::Any);
    else r += "nil";
  }
  return r;
}

std::string pureExpr(Ctx& c, const Node& n, const std::string& pin) {
  const NodeDef* d = def(n.type);
  if (!d) return "nil";
  if (++c.depth > 64) {
    c.err(n.id, "values wired in a circle");
    c.depth--;
    return "nil";
  }
  std::string r;
  if (n.type == "var.get") {
    bool ok;
    r = varRef(c.g, n.params.value("name", ""), ok);
    if (!ok) c.err(n.id, "no variable '" + n.params.value("name", "") + "' (pick one in its settings)");
  } else if (n.type == "value.number" || n.type == "value.string" || n.type == "value.bool") {
    r = literal(n.params.value("value", d->params["value"]), n.type == "value.number" ? PinType::Number : PinType::Any);
  } else if (!d->outCode.empty()) {
    for (size_t i = 0; i < d->outs.size() && i < d->outCode.size(); i++)
      if (d->outs[i].name == pin) r = fill(c, n, d->outCode[i]);
  } else r = fill(c, n, d->code);
  c.depth--;
  return r.empty() ? "nil" : r;
}

// an input's value: what is wired to it, else its constant
std::string expr(Ctx& c, int node, const std::string& pin, PinType want, const json& fallback) {
  const Link* l = c.linkInto(node, pin);
  if (!l) return literal(fallback, want);
  const Node* src = c.g.node(l->fromNode);
  const NodeDef* sd = src ? def(src->type) : nullptr;
  if (!sd) {
    c.err(node, "wired to a node that is gone");
    return "nil";
  }
  switch (sd->kind) {
    case NodeKind::Pure: return pureExpr(c, *src, l->fromPin);
    case NodeKind::Event: {
      std::string m = src->type == "event.timer" || src->type == "event.broadcast" || src->type == "event.playerJoined" || src->type == "event.input"
                          ? "" : sd->method.empty() ? src->params.value("name", "") : sd->method;
      if (c.nodeFn.count(-src->id) && c.nodeFn[-src->id] != c.fn) {
        c.err(node, "this value comes from another event ('" + sd->title + "'): store it in a variable there");
        return "nil";
      }
      return eventOut(*src, l->fromPin);
    }
    default: {   // an action's / flow node's result: a local of an earlier statement
      std::string loc = localOf(src->id, l->fromPin);
      if (src->type == "var.set" || src->type == "var.add") {
        bool ok;
        return varRef(c.g, src->params.value("name", ""), ok);
      }
      if (!c.visible(loc)) {
        c.err(node, "this value isn't ready here: '" + sd->title + "' has to run before this node (on the same white wire)");
        return "nil";
      }
      return loc;
    }
  }
}

void emitFrom(Ctx& c, int node, const std::string& outPin, int indent);

void emitNode(Ctx& c, const Link* via, int indent) {
  const Node* n = c.g.node(via->toNode);
  const NodeDef* d = n ? def(n->type) : nullptr;
  if (!d) {
    if (n) c.err(n->id, "unknown node '" + n->type + "'");
    return;
  }
  if (std::find(c.stack.begin(), c.stack.end(), n->id) != c.stack.end()) {
    c.err(n->id, "the white wires go round in a circle: use a For / While node to repeat");
    return;
  }
  if (c.stack.size() > 200) {
    c.err(n->id, "too many nodes in a row (over 200)");
    return;
  }
  c.stack.push_back(n->id);
  c.nodeFn[n->id] = c.fn;
  c.line(indent, "T(GID, " + std::to_string(via->id) + ")");
  if (!c.out.lineOf.count(n->id)) c.out.lineOf[n->id] = c.here();
  const std::string& t = n->type;
  const std::string& in = via->toPin;
  std::string id = std::to_string(n->id);
  auto in_ = [&](const std::string& pin) {
    for (auto& p : inputsOf(c.g, *n))
      if (p.name == pin) return expr(c, n->id, pin, p.type, n->values.contains(pin) ? n->values[pin] : p.def);
    return std::string("nil");
  };
  auto block = [&](const std::string& out, int ind, std::set<std::string> locals = {}) {
    c.scope.push_back(locals);
    emitFrom(c, n->id, out, ind);
    c.scope.pop_back();
  };
  if (t == "flow.branch") {
    c.line(indent, "if " + in_("condition") + " then");
    block("true", indent + 1);
    bool hasElse = !c.linksFrom(n->id, "false").empty();
    if (hasElse) {
      c.line(indent, "else");
      block("false", indent + 1);
    }
    c.line(indent, "end");
  } else if (t == "flow.sequence") {
    for (const char* o : {"then1", "then2", "then3", "then4"})
      if (!c.linksFrom(n->id, o).empty()) {
        c.line(indent, "do");
        block(o, indent + 1);
        c.line(indent, "end");
      }
  } else if (t == "flow.foreach") {
    std::string it = localOf(n->id, "item"), ix = localOf(n->id, "index");
    c.line(indent, "for " + ix + ", " + it + " in (" + in_("list") + " or {}) do");
    block("body", indent + 1, {it, ix});
    c.line(indent, "end");
    emitFrom(c, n->id, "done", indent);
  } else if (t == "flow.for") {
    std::string i = localOf(n->id, "i");
    c.line(indent, "for " + i + " = " + in_("first") + ", " + in_("last") + " do");
    block("body", indent + 1, {i});
    c.line(indent, "end");
    emitFrom(c, n->id, "done", indent);
  } else if (t == "flow.while") {
    std::string g = "guard" + id;
    int max = n->params.value("max", 10000);
    c.line(indent, "local " + g + " = 0");
    c.line(indent, "while " + in_("condition") + " do");
    c.line(indent + 1, g + " += 1");
    c.line(indent + 1, "if " + g + " > " + std::to_string(max) + " then warn(\"While (node " + id + ") stopped after " + std::to_string(max) + " loops\") break end");
    block("body", indent + 1);
    c.line(indent, "end");
    emitFrom(c, n->id, "done", indent);
  } else if (t == "flow.delay") {
    c.line(indent, "timer.after(" + in_("seconds") + ", function()");
    block("then", indent + 1);
    c.line(indent, "end)");
  } else if (t == "flow.gate") {
    std::string s = "self.__gate" + id;
    bool open = n->params.value("open", true);
    std::string isOpen = open ? "(" + s + " ~= false)" : "(" + s + " == true)";
    if (in == "enter") {
      c.line(indent, "if " + isOpen + " then");
      block("exit", indent + 1);
      c.line(indent, "end");
    } else if (in == "open") c.line(indent, s + " = true");
    else if (in == "close") c.line(indent, s + " = false");
    else c.line(indent, s + " = not " + isOpen);
  } else if (t == "flow.once") {
    std::string s = "self.__once" + id;
    if (in == "reset") c.line(indent, s + " = nil");
    else {
      c.line(indent, "if not " + s + " then");
      c.line(indent + 1, s + " = true");
      block("then", indent + 1);
      c.line(indent, "end");
    }
  } else if (t == "flow.flipflop") {
    std::string s = "self.__ff" + id, a = localOf(n->id, "isA");
    c.line(indent, s + " = not " + s);
    c.line(indent, "local " + a + " = " + s);
    c.scope.back().insert(a);
    c.line(indent, "if " + a + " then");
    block("a", indent + 1);
    c.line(indent, "else");
    block("b", indent + 1);
    c.line(indent, "end");
  } else if (t == "var.set" || t == "var.add") {
    bool ok;
    std::string ref = varRef(c.g, n->params.value("name", ""), ok);
    if (!ok) c.err(n->id, "no variable '" + n->params.value("name", "") + "' (pick one in its settings)");
    else c.line(indent, ref + (t == "var.add" ? " += " + in_("amount") : " = " + in_("value")));
    emitFrom(c, n->id, "then", indent);
  } else if (t == "custom.call") {
    std::string name = n->params.value("name", "");
    if (name.empty()) c.err(n->id, "which custom event? (its settings)");
    const Link* tl = c.linkInto(n->id, "target");
    std::string tv = n->values.value("target", "");
    if (!tl && (tv.empty() || tv == "self")) c.line(indent, "if self." + ident(name) + " then self:" + ident(name) + "(" + in_("a") + ", " + in_("b") + ") end");
    else c.line(indent, "local tgt" + id + " = " + in_("target") + "; if tgt" + id + " then tgt" + id + ":send(" + luaString(name) + ", " + in_("a") + ", " + in_("b") + ") end");
    emitFrom(c, n->id, "then", indent);
  } else {   // an action: its code, its results as locals
    std::vector<PinDef> outs = outputsOf(c.g, *n);
    std::vector<std::string> res;
    for (auto& o : outs)
      if (o.type != PinType::Exec) res.push_back(localOf(n->id, o.name));
    std::string code = fill(c, *n, d->code);
    if (res.empty()) c.line(indent, code);
    else {
      std::string lhs;
      for (auto& r : res) lhs += (lhs.empty() ? "" : ", ") + r;
      c.line(indent, "local " + lhs + " = " + code);
      for (auto& r : res) c.scope.back().insert(r);
    }
    emitFrom(c, n->id, "then", indent);
  }
  c.stack.pop_back();
}

void emitFrom(Ctx& c, int node, const std::string& outPin, int indent) {
  for (const Link* l : c.linksFrom(node, outPin)) emitNode(c, l, indent);
}
}  // namespace

u32 graphId(const std::string& graphPath) { return (u32)(hashString(graphPath) & 0x7fffffff); }
std::string luaPathOf(const std::string& graphPath) {
  std::string p = graphPath;
  if (p.ends_with(".vgraph.json")) p = p.substr(0, p.size() - 5);
  else if (p.ends_with(".json")) p = p.substr(0, p.size() - 5);
  return p + ".lua";
}

Compiled compile(const Graph& g, const std::string& graphPath) {
  Compiled out;
  out.gid = graphId(graphPath);
  Ctx c(g, out);
  // check every node and wire first
  for (auto& n : g.nodes)
    if (!def(n.type)) out.errors[n.id] = "unknown node '" + n.type + "' (a component or library that is gone?)";
  for (auto& l : g.links) {
    const Node *a = g.node(l.fromNode), *b = g.node(l.toNode);
    if (!a || !b) continue;
    PinType ta = PinType::Any, tb = PinType::Any;
    bool fa = false, fb = false;
    for (auto& p : outputsOf(g, *a))
      if (p.name == l.fromPin) ta = p.type, fa = true;
    for (auto& p : inputsOf(g, *b))
      if (p.name == l.toPin) tb = p.type, fb = true;
    if (!fa || !fb) out.errors[b->id] = "a wire to a pin it no longer has (" + l.toPin + ")";
    else if (!pinsConnect(ta, tb)) out.errors[b->id] = strf("a %s wire into a %s pin", pinTypeName(ta), pinTypeName(tb));
  }
  // methods: the event nodes by the function they fill (in node order: top to bottom on the canvas)
  std::vector<const Node*> events;
  for (auto& n : g.nodes)
    if (const NodeDef* d = def(n.type); d && d->kind == NodeKind::Event) events.push_back(&n);
  std::stable_sort(events.begin(), events.end(), [](auto a, auto b) { return a->y < b->y; });
  std::vector<std::string> order;
  std::unordered_map<std::string, std::vector<const Node*>> byMethod;
  for (auto* e : events) {
    const NodeDef* d = def(e->type);
    std::string m = d->method.empty() ? ident(e->params.value("name", "")) : d->method;
    if (m.empty() || m == "_") {
      out.errors[e->id] = "give it a name (its settings)";
      continue;
    }
    if (d->id == "event.custom" && (m == "start" || m == "update" || m == "stop" || m == "contact")) {
      out.errors[e->id] = "'" + m + "' is a built-in event: pick another name";
      continue;
    }
    if (!byMethod.count(m)) order.push_back(m);
    byMethod[m].push_back(e);
  }
  // the file
  std::vector<std::string> head;
  head.push_back("-- " + std::filesystem::path(luaPathOf(graphPath)).filename().string() + ": made from " + graphPath +
                 " by the visual script editor. Do not edit: change the graph (Visual Script panel).");
  head.push_back("--!vgraph " + graphPath);
  std::string props, info;
  for (auto& v : g.vars)
    if (v.entityScope) {
      props += (props.empty() ? "" : ", ") + ident(v.name) + " = " + literal(v.def, v.type);
    }
  head.push_back("local G = { props = { " + props + " } }");
  head.push_back("local T = vgraph.trace");
  head.push_back("local GID = " + std::to_string(out.gid));
  std::string shared;
  for (auto& v : g.vars)
    if (!v.entityScope) shared += (shared.empty() ? "" : ", ") + ident(v.name) + " = " + literal(v.def, v.type);
  head.push_back("local shared = { " + shared + " }   -- graph variables (every entity running this graph)");
  head.push_back("local _ = shared");
  std::vector<std::string> body;
  std::unordered_map<int, int> bodyLine;   // node -> line within body
  for (auto& m : order) {
    auto& evs = byMethod[m];
    const NodeDef* d0 = def(evs[0]->type);
    c.lines.clear();
    c.out.lineOf.clear();
    c.fn = m;
    c.scope = {{}};
    for (auto* e : evs) c.nodeFn[-e->id] = m;
    c.line(0, "function G:" + m + "(" + params(m, *d0) + ")");
    for (auto* e : evs) {
      const std::string& t = e->type;
      if (!c.out.lineOf.count(e->id)) c.out.lineOf[e->id] = c.here() + 1;
      if (t == "event.input") {
        std::string when = e->params.value("when", "pressed");
        std::string act = luaString(e->params.value("action", "jump"));
        std::string cond = when == "held" ? "input.down(" + act + ")" : when == "released" ? "(not input.down(" + act + ") and self.__held" + std::to_string(e->id) + ")"
                                                                                               : "input.pressed(" + act + ")";
        if (when == "released") {
          c.line(1, "local rel" + std::to_string(e->id) + " = " + cond);
          c.line(1, "self.__held" + std::to_string(e->id) + " = input.down(" + act + ")");
          c.line(1, "if rel" + std::to_string(e->id) + " then");
        } else c.line(1, "if " + cond + " then");
        c.scope.push_back({});
        emitFrom(c, e->id, "then", 2);
        c.scope.pop_back();
        c.line(1, "end");
      } else if (t == "event.trigger") {
        c.line(1, "if ev.kind == " + luaString(e->params.value("kind", "TriggerEnter")) + " then");
        c.scope.push_back({});
        emitFrom(c, e->id, "then", 2);
        c.scope.pop_back();
        c.line(1, "end");
      } else if (t == "event.timer") {
        c.line(1, "timer.every(" + literal(e->params.value("seconds", json(1.0)), PinType::Number) + ", function()");
        c.scope.push_back({});
        emitFrom(c, e->id, "then", 2);
        c.scope.pop_back();
        c.line(1, "end)");
      } else if (t == "event.broadcast" || t == "event.playerJoined") {
        std::string name = t == "event.playerJoined" ? "playerSpawned" : e->params.value("name", "");
        c.line(1, "events.on(" + luaString(name) + (t == "event.playerJoined" ? ", function(e, i)" : ", function(e, o, x)"));
        c.scope.push_back({});
        emitFrom(c, e->id, "then", 2);
        c.scope.pop_back();
        c.line(1, "end)");
      } else {
        c.line(1, "do");
        c.scope.push_back({});
        emitFrom(c, e->id, "then", 2);
        c.scope.pop_back();
        c.line(1, "end");
      }
    }
    c.line(0, "end");
    int base = (int)body.size();
    for (auto& [nid, ln] : c.out.lineOf) bodyLine[nid] = base + ln;
    for (auto& l : c.lines) body.push_back(l);
    body.push_back("");
  }
  std::vector<std::string> all = head;
  all.push_back("");
  int off = (int)all.size();
  for (auto& l : body) all.push_back(l);
  all.push_back("return G");
  out.lineOf.clear();
  for (auto& [nid, ln] : bodyLine) out.lineOf[nid] = off + ln + 1;   // (1-based lines)
  std::string lua;
  for (auto& l : all) lua += l + "\n";
  out.lua = lua;
  // nodes that never run (no white wire reaches them) and settings
  for (auto& n : g.nodes) {
    const NodeDef* d = def(n.type);
    if (!d || d->kind == NodeKind::Pure || d->kind == NodeKind::Event) continue;
    bool reached = false;
    for (auto& l : g.links)
      if (l.toNode == n.id) {
        for (auto& p : inputsOf(g, n))
          if (p.name == l.toPin && p.type == PinType::Exec) reached = true;
      }
    if (!reached) out.warnings.push_back(strf("node %d (%s) is not on any white wire: it never runs", n.id, d->title.c_str()));
  }
  if (events.empty()) out.warnings.push_back("no event yet: add 'On start', 'When used'... (nothing runs without one)");
  out.ok = out.errors.empty();
  return out;
}

}  // namespace kosmos::vgraph
