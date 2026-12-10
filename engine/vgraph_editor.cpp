// vgraph_editor.cpp: the Visual Script panel and the rest of visual scripting's editor side (vgraph.h): the node canvas
// (pan with the middle/right mouse or the arrow keys, zoom with the wheel, drag nodes, box-select, wires from pin to pin
// checked by type, coloured by type; white = the order things happen), search-to-add (Space / Tab / right-click /
// drop a wire on empty space: only nodes that fit that wire), undo/redo, copy/paste (as JSON, also between graphs),
// comments, a minimap, errors on nodes, breakpoints on nodes (F9: the Luau debugger stops there), live highlighting of
// the wires that run while playing, the generated Luau (read-only), variables, node settings; the Luau side (the
// vgraph.trace hook and a small ui library), the commands and the templates (Create > Visual scripts).
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <filesystem>
#include <set>

#include "editor_internal.h"
#include "script.h"
#include "script_internal.h"
#include "ui.h"
#include "vgraph.h"

namespace kosmos::vgraph {

namespace {
namespace fs = std::filesystem;

// ---- the Luau side -------------------------------------------------------------------------------------------------------
std::unordered_map<u64, double> g_trace;   // (graph id << 32 | wire) -> when it last ran (editor runs only)
int l_trace(lua_State* L) {
  if (engine().mode != Mode::Editor) return 0;
  u32 g = (u32)luaL_checknumber(L, 1);
  u32 w = (u32)luaL_checknumber(L, 2);
  g_trace[(u64)g << 32 | w] = nowSeconds();
  return 0;
}
int optPlayer(lua_State* L, int i, int def) { return lua_isnoneornil(L, i) ? def : (int)luaL_checkinteger(L, i) - 1; }   // 1-based in Luau
int u_set(lua_State* L) {
  ui::setVar(luaL_checkstring(L, 1), lua::toJson(L, 2), optPlayer(L, 3, -1));
  return 0;
}
int u_get(lua_State* L) {
  lua::pushJson(L, ui::getVar(luaL_checkstring(L, 1), std::max(0, optPlayer(L, 2, 0))));
  return 1;
}
int u_open(lua_State* L) {
  lua_pushnumber(L, ui::open(luaL_checkstring(L, 1), optPlayer(L, 2, 0)));
  return 1;
}
int u_close(lua_State* L) {
  ui::close(luaL_checkstring(L, 1), optPlayer(L, 2, -1));
  return 0;
}
int u_toggle(lua_State* L) {
  ui::toggle(luaL_checkstring(L, 1), std::max(0, optPlayer(L, 2, 0)));
  return 0;
}
int u_notify(lua_State* L) {
  ui::notify(luaL_checkstring(L, 1), (float)luaL_optnumber(L, 2, 3), optPlayer(L, 3, -1));
  return 0;
}
int u_caption(lua_State* L) {
  ui::caption(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), (float)luaL_optnumber(L, 3, 4), optPlayer(L, 4, -1));
  return 0;
}

// ---- the open graph --------------------------------------------------------------------------------------------------------
struct Search {
  bool open = false, focus = false;
  std::string query;
  int sel = 0;
  ImVec2 at{0, 0};             // canvas point the new node goes to
  int wireNode = 0;            // a wire dropped here: connect the new node to it
  std::string wirePin;
  bool wireFromOut = false;
  PinType wireType = PinType::Any;
};
struct Ed {
  std::string path;            // project-relative graph file ("" = none open)
  Graph g;
  Compiled comp;
  json types = json::array();  // the type checker's findings for the generated Luau (on save)
  bool dirty = false;
  std::vector<json> undo, redo;
  ImVec2 pan{40, 40};
  float zoom = 1;
  std::set<int> sel;
  int selComment = 0;
  bool dragging = false, moved = false, boxing = false, panning = false, resizing = false;
  ImVec2 boxFrom{0, 0}, pressAt{0, 0};
  int wireNode = 0;            // a wire being dragged from this pin
  std::string wirePin;
  bool wireFromOut = false;
  PinType wireType = PinType::Any;
  Search search;
  bool minimap = true;
  int tab = 0;                 // 0 graph, 1 Luau
  int focusNode = 0;           // centre on it next frame
  std::string status;
  json clipboard;
  ImVec2 origin{0, 0};         // the canvas's screen corner
  ImVec2 canvasSize{800, 500};
  bool popout = false;         // shown in a large window of its own
  bool fitNext = false;        // frame every node next draw
};
Ed& E2() {
  static Ed e;
  return e;
}

ImU32 typeColor(PinType t, float a = 1) {
  int al = (int)(a * 255);
  switch (t) {
    case PinType::Exec: return IM_COL32(235, 235, 235, al);
    case PinType::Bool: return IM_COL32(220, 70, 70, al);
    case PinType::Number: return IM_COL32(110, 210, 120, al);
    case PinType::String: return IM_COL32(230, 110, 220, al);
    case PinType::Vec3: return IM_COL32(240, 200, 60, al);
    case PinType::Quat: return IM_COL32(150, 160, 255, al);
    case PinType::Entity: return IM_COL32(70, 160, 255, al);
    case PinType::Table: return IM_COL32(200, 140, 80, al);
    default: return IM_COL32(170, 170, 170, al);
  }
}
ImU32 headerColor(const NodeDef* d) {
  if (!d) return IM_COL32(120, 40, 40, 255);
  switch (d->kind) {
    case NodeKind::Event: return IM_COL32(150, 45, 45, 255);
    case NodeKind::Flow: return IM_COL32(80, 80, 90, 255);
    case NodeKind::Pure: return d->category == "Variables" ? IM_COL32(110, 60, 150, 255) : IM_COL32(45, 110, 70, 255);
    default: return d->category == "Variables" ? IM_COL32(110, 60, 150, 255) : IM_COL32(40, 85, 150, 255);
  }
}

std::string absOf(const std::string& rel) { return isAbsPath(rel) ? rel : paths::projectFile(rel); }
std::string relOf(const std::string& abs) {
  const std::string& p = paths::project();
  return abs.rfind(p + "/", 0) == 0 ? abs.substr(p.size() + 1) : abs;
}

void recompile() {
  Ed& e = E2();
  e.comp = compile(e.g, e.path);
}
void snap() {
  Ed& e = E2();
  e.undo.push_back(e.g.toJson());
  if (e.undo.size() > 200) e.undo.erase(e.undo.begin());
  e.redo.clear();
  e.dirty = true;
}
void changed() { recompile(); }

bool openGraph(const std::string& rel) {
  Ed& e = E2();
  json j;
  if (!loadJson(absOf(rel), j) || !j.is_object()) return false;
  e.path = relOf(absOf(rel));
  e.g = Graph::fromJson(j);
  e.undo.clear(), e.redo.clear(), e.sel.clear();
  e.dirty = false;
  e.types = json::array();
  e.pan = ImVec2(40, 40), e.zoom = 1;
  recompile();
  if (bool* f = panelFlag("Visual Script")) *f = true;
  return true;
}
bool saveOpen() {
  Ed& e = E2();
  if (e.path.empty()) return false;
  Compiled c;
  bool ok = save(absOf(e.path), e.g, &c);
  e.comp = c;
  e.dirty = false;
  if (c.ok) e.types = lua::typeCheck(luaPathOf(e.path), true);
  e.status = c.ok ? (e.types.empty() ? "Saved: the script runs it now" : "Saved (the type checker has notes: see below)") : "Saved the graph; it has errors, so the old script still runs";
  return ok;
}

// ---- node geometry (canvas units) ------------------------------------------------------------------------------------------
constexpr float kRow = 22, kHead = 26, kPin = 5;
struct Geo {
  ImVec2 size;
  std::vector<PinDef> ins, outs;
};
Geo geo(const Node& n) {
  Geo g;
  g.ins = inputsOf(E2().g, n);
  g.outs = outputsOf(E2().g, n);
  const NodeDef* d = def(n.type);
  std::string title = d ? d->title : n.type;
  float tw = ImGui::CalcTextSize(title.c_str()).x;
  float li = 0, lo = 0;
  bool widget = false;
  for (auto& p : g.ins) {
    li = std::max(li, ImGui::CalcTextSize((p.label.empty() ? p.name : p.label).c_str()).x);
    widget |= p.type != PinType::Exec && p.type != PinType::Table;
  }
  for (auto& p : g.outs) lo = std::max(lo, ImGui::CalcTextSize((p.label.empty() ? p.name : p.label).c_str()).x);
  float w = std::max({150.0f, tw + 40, li + lo + 60 + (widget ? 86.0f : 0)});
  int rows = (int)std::max(g.ins.size(), g.outs.size());
  std::string sub;
  if (n.params.contains("name")) sub = n.params["name"].is_string() ? n.params["name"].get<std::string>() : "";
  g.size = ImVec2(w, kHead + rows * kRow + 8 + (sub.empty() ? 0 : 0));
  return g;
}
ImVec2 toScreen(ImVec2 p) {
  Ed& e = E2();
  return ImVec2(e.origin.x + (p.x + e.pan.x) * e.zoom, e.origin.y + (p.y + e.pan.y) * e.zoom);
}
ImVec2 toCanvas(ImVec2 s) {
  Ed& e = E2();
  return ImVec2((s.x - e.origin.x) / e.zoom - e.pan.x, (s.y - e.origin.y) / e.zoom - e.pan.y);
}
ImVec2 pinPos(const Node& n, const Geo& g, bool out, int i) {
  return toScreen(ImVec2(n.x + (out ? g.size.x : 0), n.y + kHead + i * kRow + kRow * 0.5f));
}
bool linked(int node, const std::string& pin, bool out) {
  for (auto& l : E2().g.links)
    if (out ? (l.fromNode == node && l.fromPin == pin) : (l.toNode == node && l.toPin == pin)) return true;
  return false;
}

// ---- editing ---------------------------------------------------------------------------------------------------------------
int addNode(const std::string& type, ImVec2 at, const json& params = json::object()) {
  Ed& e = E2();
  const NodeDef* d = def(type);
  if (!d) return 0;
  Node n;
  n.id = e.g.nextId++;
  n.type = type;
  n.x = at.x, n.y = at.y;
  n.params = d->params;
  for (auto& [k, v] : params.items()) n.params[k] = v;
  e.g.nodes.push_back(n);
  return n.id;
}
bool connect(int a, const std::string& ap, int b, const std::string& bp, std::string* why = nullptr) {
  Ed& e = E2();
  const Node *na = e.g.node(a), *nb = e.g.node(b);
  if (!na || !nb || a == b) return false;
  PinType ta = PinType::Any, tb = PinType::Any;
  bool fa = false, fb = false;
  for (auto& p : outputsOf(e.g, *na))
    if (p.name == ap) ta = p.type, fa = true;
  for (auto& p : inputsOf(e.g, *nb))
    if (p.name == bp) tb = p.type, fb = true;
  if (!fa || !fb) return false;
  if (!pinsConnect(ta, tb)) {
    if (why) *why = strf("A %s value can't go into a %s pin", pinTypeName(ta), pinTypeName(tb));
    return false;
  }
  if (ta == PinType::Exec) std::erase_if(e.g.links, [&](const Link& l) { return l.fromNode == a && l.fromPin == ap; });   // one white wire out
  else std::erase_if(e.g.links, [&](const Link& l) { return l.toNode == b && l.toPin == bp; });                           // one value in
  e.g.links.push_back({e.g.nextId++, a, b, ap, bp});
  return true;
}
void deleteSelection() {
  Ed& e = E2();
  if (e.sel.empty() && !e.selComment) return;
  snap();
  std::erase_if(e.g.nodes, [&](const Node& n) { return e.sel.count(n.id); });
  std::erase_if(e.g.links, [&](const Link& l) { return e.sel.count(l.fromNode) || e.sel.count(l.toNode); });
  std::erase_if(e.g.comments, [&](const Comment& c) { return c.id == e.selComment; });
  e.sel.clear(), e.selComment = 0;
  changed();
}
json copySelection() {
  Ed& e = E2();
  json ns = json::array(), ls = json::array();
  Graph tmp;
  for (auto& n : e.g.nodes)
    if (e.sel.count(n.id)) tmp.nodes.push_back(n);
  for (auto& l : e.g.links)
    if (e.sel.count(l.fromNode) && e.sel.count(l.toNode)) tmp.links.push_back(l);
  json j = tmp.toJson();
  j["kosmosVgraphClip"] = true;
  return j;
}
void paste(const json& j, ImVec2 at) {
  Ed& e = E2();
  if (!j.is_object() || !j.value("kosmosVgraphClip", false)) return;
  Graph src = Graph::fromJson(j);
  if (src.nodes.empty()) return;
  snap();
  float mx = 1e9f, my = 1e9f;
  for (auto& n : src.nodes) mx = std::min(mx, n.x), my = std::min(my, n.y);
  std::unordered_map<int, int> remap;
  e.sel.clear();
  for (auto n : src.nodes) {
    int id = e.g.nextId++;
    remap[n.id] = id;
    n.id = id;
    n.x = at.x + (n.x - mx), n.y = at.y + (n.y - my);
    e.g.nodes.push_back(n);
    e.sel.insert(id);
  }
  for (auto l : src.links) {
    l.id = e.g.nextId++;
    l.fromNode = remap[l.fromNode], l.toNode = remap[l.toNode];
    e.g.links.push_back(l);
  }
  changed();
}
void doUndo() {
  Ed& e = E2();
  if (e.undo.empty()) return;
  e.redo.push_back(e.g.toJson());
  e.g = Graph::fromJson(e.undo.back());
  e.undo.pop_back();
  e.dirty = true;
  changed();
}
void doRedo() {
  Ed& e = E2();
  if (e.redo.empty()) return;
  e.undo.push_back(e.g.toJson());
  e.g = Graph::fromJson(e.redo.back());
  e.redo.pop_back();
  e.dirty = true;
  changed();
}

// breakpoints on nodes: the debugger's, on the node's line in the generated Luau
std::set<int> nodeBreaks() {
  Ed& e = E2();
  std::set<int> r;
  json b = runCommand("debug.breaks");
  std::string lua = luaPathOf(e.path);
  if (b.is_array())
    for (auto& x : b)
      if (x.value("file", "") == lua)
        for (auto& [nid, ln] : e.comp.lineOf)
          if (ln == x.value("line", 0) || ln == x.value("actual", 0)) r.insert(nid);
  return r;
}
std::string toggleBreak(int node, int on = -1) {
  Ed& e = E2();
  auto it = e.comp.lineOf.find(node);
  if (it == e.comp.lineOf.end()) return "this node has no line of its own (values are worked out where they are used): break on the node using it";
  if (e.dirty && !lua::dbg::paused()) saveOpen();   // (not while the debugger holds a script)
  bool has = nodeBreaks().count(node);
  bool want = on < 0 ? !has : on == 1;
  runCommand(strf("debug.break %s %d%s", luaPathOf(e.path).c_str(), it->second, want ? "" : " off"));
  return want ? "Breakpoint set: Play, and the debugger stops when this node runs" : "Breakpoint removed";
}

// ---- search-to-add ---------------------------------------------------------------------------------------------------------
struct Cand {
  std::string type, title, cat;
  json params = json::object();
  int score = 0;
};
bool fits(const Cand& c, const Search& s) {
  if (!s.wireNode) return true;
  Node tmp;
  tmp.type = c.type;
  tmp.params = c.params;
  auto pins = s.wireFromOut ? inputsOf(E2().g, tmp) : outputsOf(E2().g, tmp);
  for (auto& p : pins)
    if (s.wireFromOut ? pinsConnect(s.wireType, p.type) : pinsConnect(p.type, s.wireType)) return true;
  return false;
}
std::vector<Cand> candidates(const Search& s) {
  Ed& e = E2();
  std::vector<Cand> all;
  for (auto& v : e.g.vars) {
    all.push_back({"var.get", "Get " + v.name, "Variables", {{"name", v.name}}});
    all.push_back({"var.set", "Set " + v.name, "Variables", {{"name", v.name}}});
    if (v.type == PinType::Number) all.push_back({"var.add", "Add to " + v.name, "Variables", {{"name", v.name}}});
  }
  for (auto& n : e.g.nodes)
    if (n.type == "event.custom") all.push_back({"custom.call", "Call " + n.params.value("name", ""), "Variables", {{"name", n.params.value("name", "")}}});
  for (auto& d : library()) {
    if (d.id == "var.get" || d.id == "var.set" || d.id == "var.add") continue;
    all.push_back({d.id, d.title, d.category});
  }
  std::vector<Cand> out;
  for (auto& c : all) {
    if (!fits(c, s)) continue;
    if (s.query.empty()) c.score = 0;
    else {
      int a = fuzzyScore(s.query, c.title), b = fuzzyScore(s.query, c.cat + " " + c.title);
      const NodeDef* d = def(c.type);
      int k = -1;
      if (d)
        for (auto& w : d->keywords) k = std::max(k, fuzzyScore(s.query, w));
      c.score = std::max({a >= 0 ? a + 20 : -1, b, k});
      if (c.score < 0) continue;
    }
    out.push_back(c);
  }
  std::stable_sort(out.begin(), out.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
  if (out.size() > 120) out.resize(120);
  return out;
}
void pick(const Cand& c) {
  Ed& e = E2();
  Search& s = e.search;
  snap();
  int id = addNode(c.type, s.at, c.params);
  if (id && s.wireNode) {   // the dropped wire: to the first pin that fits
    Node* n = e.g.node(id);
    auto pins = s.wireFromOut ? inputsOf(e.g, *n) : outputsOf(e.g, *n);
    for (auto& p : pins) {
      bool ok = s.wireFromOut ? pinsConnect(s.wireType, p.type) : pinsConnect(p.type, s.wireType);
      if (!ok) continue;
      if (s.wireFromOut) connect(s.wireNode, s.wirePin, id, p.name);
      else connect(id, p.name, s.wireNode, s.wirePin);
      break;
    }
  }
  e.sel = {id};
  s.open = false;
  changed();
}
void openSearch(ImVec2 canvasAt, int wireNode = 0, const std::string& pin = "", bool fromOut = false, PinType t = PinType::Any) {
  Search& s = E2().search;
  s.open = s.focus = true;
  s.query.clear();
  s.sel = 0;
  s.at = canvasAt;
  s.wireNode = wireNode, s.wirePin = pin, s.wireFromOut = fromOut, s.wireType = t;
}
void searchWindow() {
  Ed& e = E2();
  Search& s = e.search;
  if (!s.open) return;
  ImGui::SetNextWindowPos(toScreen(s.at), ImGuiCond_Appearing);
  ImGui::SetNextWindowSize(ImVec2(340, 380), ImGuiCond_Appearing);
  bool keep = true;
  if (ImGui::Begin("Add a node##vgsearch", &keep, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking)) {
    if (s.wireNode) ImGui::TextDisabled("Only nodes that fit this %s wire", pinTypeName(s.wireType));
    if (s.focus) ImGui::SetKeyboardFocusHere(), s.focus = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##q", "type to search (Enter adds, arrows pick)", &s.query)) s.sel = 0;
    auto list = candidates(s);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) s.sel = std::min(s.sel + 1, (int)list.size() - 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) s.sel = std::max(s.sel - 1, 0);
    bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) keep = false;
    ImGui::BeginChild("list");
    for (int i = 0; i < (int)list.size(); i++) {
      auto& c = list[i];
      ImGui::PushID(i);
      if (ImGui::Selectable(c.title.c_str(), i == s.sel)) {
        pick(c);
        ImGui::PopID();
        break;
      }
      if (i == s.sel && ImGui::IsItemVisible() == false) ImGui::SetScrollHereY();
      ImGui::SameLine(230);
      ImGui::TextDisabled("%s", c.cat.c_str());
      if (ImGui::IsItemHovered() || i == s.sel)
        if (const NodeDef* d = def(c.type); d && !d->help.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", d->help.c_str());
      ImGui::PopID();
    }
    if (enter && !list.empty() && s.open) pick(list[std::clamp(s.sel, 0, (int)list.size() - 1)]);
    ImGui::EndChild();
  }
  ImGui::End();
  if (!keep) s.open = false;
}

// ---- the canvas ------------------------------------------------------------------------------------------------------------
void inlineValue(Node& n, const PinDef& p, ImVec2 at, float w) {
  Ed& e = E2();
  ImGui::SetCursorScreenPos(at);
  ImGui::PushID(n.id);
  ImGui::PushID(p.name.c_str());
  ImGui::SetNextItemWidth(w);
  json v = n.values.contains(p.name) ? n.values[p.name] : p.def;
  bool ch = false, done = false;
  switch (p.type) {
    case PinType::Number: {
      float f = v.is_number() ? v.get<float>() : 0;
      ch = ImGui::DragFloat("##v", &f, 0.1f, 0, 0, "%.3g");
      if (ch) v = f;
      break;
    }
    case PinType::Bool: {
      bool b = v.is_boolean() ? v.get<bool>() : false;
      if (ImGui::Checkbox("##v", &b)) v = b, ch = done = true;
      break;
    }
    case PinType::Vec3: {
      float a[3] = {0, 0, 0};
      for (int i = 0; i < 3 && v.is_array() && (int)v.size() > i; i++) a[i] = v[i].get<float>();
      ch = ImGui::DragFloat3("##v", a, 0.1f, 0, 0, "%.2g");
      if (ch) v = {a[0], a[1], a[2]};
      break;
    }
    case PinType::Entity: {
      std::string s = v.is_string() ? v.get<std::string>() : "";
      ch = ImGui::InputTextWithHint("##v", "self", &s);
      if (ch) v = s;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("empty / self: this entity; player: the player; or an entity's name");
      break;
    }
    case PinType::String:
    case PinType::Any: {
      std::string s = v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump();
      ch = ImGui::InputText("##v", &s);
      if (ch) {
        json num = json::parse(s, nullptr, false);
        v = p.type == PinType::Any && !num.is_discarded() && (num.is_number() || num.is_boolean()) ? num : json(s);
      }
      break;
    }
    default: break;
  }
  if (ImGui::IsItemActivated() || done) snap();
  if (ch) {
    n.values[p.name] = v;
    changed();
  }
  ImGui::PopID();
  ImGui::PopID();
  (void)e;
}

void drawLinkCurve(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float th) {
  float dx = std::max(40.0f * E2().zoom, std::abs(b.x - a.x) * 0.5f);
  dl->AddBezierCubic(a, ImVec2(a.x + dx, a.y), ImVec2(b.x - dx, b.y), b, col, th);
}

void canvas() {
  Ed& e = E2();
  ImGuiIO& io = ImGui::GetIO();
  ImGui::BeginChild("vgcanvas", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 cmin = ImGui::GetCursorScreenPos(), csize = ImGui::GetContentRegionAvail();
  e.origin = cmin;
  e.canvasSize = csize;
  if (e.fitNext && !e.g.nodes.empty()) {   // every node (and comment) in view
    e.fitNext = false;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (auto& n : e.g.nodes) {
      Geo g = geo(n);
      x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x + g.size.x), y1 = std::max(y1, n.y + g.size.y);
    }
    for (auto& c : e.g.comments) x0 = std::min(x0, c.x), y0 = std::min(y0, c.y), x1 = std::max(x1, c.x + c.w), y1 = std::max(y1, c.y + c.h);
    e.zoom = std::clamp(std::min((csize.x - 40) / std::max(1.0f, x1 - x0), (csize.y - 40) / std::max(1.0f, y1 - y0)), 0.3f, 1.2f);
    e.pan = ImVec2(20 / e.zoom - x0 + ((csize.x - 40) / e.zoom - (x1 - x0)) * 0.5f, 20 / e.zoom - y0 + ((csize.y - 40) / e.zoom - (y1 - y0)) * 0.5f);
  }
  ImGui::SetWindowFontScale(e.zoom);
  dl->AddRectFilled(cmin, ImVec2(cmin.x + csize.x, cmin.y + csize.y), IM_COL32(24, 26, 32, 255));
  float step = 32 * e.zoom;   // grid
  if (step > 8)
    for (float x = std::fmod(e.pan.x * e.zoom, step); x < csize.x; x += step) dl->AddLine(ImVec2(cmin.x + x, cmin.y), ImVec2(cmin.x + x, cmin.y + csize.y), IM_COL32(40, 44, 52, 255));
  if (step > 8)
    for (float y = std::fmod(e.pan.y * e.zoom, step); y < csize.y; y += step) dl->AddLine(ImVec2(cmin.x, cmin.y + y), ImVec2(cmin.x + csize.x, cmin.y + y), IM_COL32(40, 44, 52, 255));
  bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  ImVec2 mouse = io.MousePos;
  bool widgetUsed = false;
  // centre on a node asked for
  if (e.focusNode)
    if (Node* n = e.g.node(e.focusNode)) {
      e.pan = ImVec2(csize.x * 0.5f / e.zoom - n->x - 80, csize.y * 0.5f / e.zoom - n->y - 40);
      e.focusNode = 0;
    }
  // comments (behind)
  for (auto& c : e.g.comments) {
    ImVec2 a = toScreen(ImVec2(c.x, c.y)), b = toScreen(ImVec2(c.x + c.w, c.y + c.h));
    ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.color.x, c.color.y, c.color.z, 0.25f));
    dl->AddRectFilled(a, b, col, 6);
    dl->AddRect(a, b, c.id == e.selComment ? IM_COL32(255, 210, 90, 255) : ImGui::ColorConvertFloat4ToU32(ImVec4(c.color.x, c.color.y, c.color.z, 0.8f)), 6, 0, 1.5f);
    dl->AddText(ImVec2(a.x + 8, a.y + 5), IM_COL32(230, 230, 230, 255), c.text.c_str());
  }
  // links
  double now = nowSeconds();
  std::set<int> errorsAt;
  for (auto& [nid, m] : e.comp.errors) errorsAt.insert(nid);
  for (auto& l : e.g.links) {
    const Node *a = e.g.node(l.fromNode), *b = e.g.node(l.toNode);
    if (!a || !b) continue;
    Geo ga = geo(*a), gb = geo(*b);
    int ia = -1, ib = -1;
    PinType t = PinType::Any;
    for (int i = 0; i < (int)ga.outs.size(); i++)
      if (ga.outs[i].name == l.fromPin) ia = i, t = ga.outs[i].type;
    for (int i = 0; i < (int)gb.ins.size(); i++)
      if (gb.ins[i].name == l.toPin) ib = i;
    if (ia < 0 || ib < 0) continue;
    ImVec2 pa = pinPos(*a, ga, true, ia), pb = pinPos(*b, gb, false, ib);
    auto it = g_trace.find((u64)e.comp.gid << 32 | (u32)l.id);
    double age = it == g_trace.end() ? 1e9 : now - it->second;
    bool hot = age < 0.5 && engine().playing();
    drawLinkCurve(dl, pa, pb, hot ? IM_COL32(255, 220, 80, 255) : typeColor(t, 0.9f), (hot ? 4.5f : 2.2f) * e.zoom);
    if (hot) {   // a dot running along it
      float f = (float)std::fmod(now * 2.0, 1.0);
      ImVec2 p = ImBezierCubicCalc(pa, ImVec2(pa.x + std::max(40.0f * e.zoom, std::abs(pb.x - pa.x) * 0.5f), pa.y),
                                   ImVec2(pb.x - std::max(40.0f * e.zoom, std::abs(pb.x - pa.x) * 0.5f), pb.y), pb, f);
      dl->AddCircleFilled(p, 4 * e.zoom, IM_COL32(255, 250, 200, 255));
    }
  }
  // nodes
  std::set<int> breaks;
  static double breaksAt = -10;
  static std::set<int> breaksCache;
  if (now - breaksAt > 0.5) breaksCache = nodeBreaks(), breaksAt = now;
  breaks = breaksCache;
  int hoverNode = 0, hoverPinNode = 0;
  std::string hoverPin;
  bool hoverPinOut = false;
  PinType hoverPinType = PinType::Any;
  for (auto& n : e.g.nodes) {
    Geo g = geo(n);
    const NodeDef* d = def(n.type);
    ImVec2 a = toScreen(ImVec2(n.x, n.y)), b = toScreen(ImVec2(n.x + g.size.x, n.y + g.size.y));
    bool sel = e.sel.count(n.id) > 0;
    dl->AddRectFilled(ImVec2(a.x + 3, a.y + 4), ImVec2(b.x + 3, b.y + 4), IM_COL32(0, 0, 0, 90), 6 * e.zoom);
    dl->AddRectFilled(a, b, IM_COL32(38, 42, 50, 240), 6 * e.zoom);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + kHead * e.zoom), headerColor(d), 6 * e.zoom, ImDrawFlags_RoundCornersTop);
    std::string title = d ? d->title : n.type;
    if ((n.type == "var.get" || n.type == "var.set" || n.type == "var.add" || n.type == "custom.call" || n.type == "event.custom" ||
         n.type == "event.kit" || n.type == "event.broadcast" || n.type == "custom.broadcast") && n.params.contains("name"))
      title += ": " + n.params.value("name", "");
    if (n.type == "event.input") title += ": " + n.params.value("action", "") + " (" + n.params.value("when", "pressed") + ")";
    if (n.type == "event.timer") title = strf("Every %g s", n.params.value("seconds", 1.0));
    if (n.type == "value.number" || n.type == "value.string" || n.type == "value.bool") title += " = " + n.params.value("value", json()).dump();
    dl->AddText(ImVec2(a.x + 8 * e.zoom, a.y + 5 * e.zoom), IM_COL32(255, 255, 255, 255), title.c_str());
    bool err = errorsAt.count(n.id) > 0;
    dl->AddRect(a, b, err ? IM_COL32(255, 70, 70, 255) : sel ? IM_COL32(255, 200, 80, 255) : IM_COL32(70, 76, 90, 255), 6 * e.zoom, 0, (sel || err ? 2.5f : 1) * e.zoom);
    if (breaks.count(n.id)) dl->AddCircleFilled(ImVec2(a.x, a.y), 7 * e.zoom, IM_COL32(230, 50, 50, 255));
    if (err) dl->AddText(ImVec2(b.x - 16 * e.zoom, a.y + 5 * e.zoom), IM_COL32(255, 230, 230, 255), "!");
    // pins
    for (int pass = 0; pass < 2; pass++) {
      bool out = pass == 1;
      auto& pins = out ? g.outs : g.ins;
      for (int i = 0; i < (int)pins.size(); i++) {
        const PinDef& p = pins[i];
        ImVec2 pp = pinPos(n, g, out, i);
        bool on = linked(n.id, p.name, out);
        ImU32 col = typeColor(p.type);
        float r = kPin * e.zoom;
        if (p.type == PinType::Exec) {
          ImVec2 t0(pp.x - r, pp.y - r), t1(pp.x - r, pp.y + r), t2(pp.x + r, pp.y);
          if (on) dl->AddTriangleFilled(t0, t1, t2, col);
          else dl->AddTriangle(t0, t1, t2, col, 1.5f);
        } else if (on) dl->AddCircleFilled(pp, r, col);
        else dl->AddCircle(pp, r, col, 0, 1.5f);
        std::string label = p.label.empty() ? p.name : p.label;
        ImVec2 ts = ImGui::CalcTextSize(label.c_str());
        if (label != " ") dl->AddText(out ? ImVec2(pp.x - 10 * e.zoom - ts.x, pp.y - ts.y * 0.5f) : ImVec2(pp.x + 10 * e.zoom, pp.y - ts.y * 0.5f), IM_COL32(210, 214, 222, 255), label.c_str());
        float dx = mouse.x - pp.x, dy = mouse.y - pp.y;
        if (dx * dx + dy * dy < (9 * e.zoom) * (9 * e.zoom)) hoverPinNode = n.id, hoverPin = p.name, hoverPinOut = out, hoverPinType = p.type;
        // a constant for an input nothing feeds
        if (!out && !on && p.type != PinType::Exec && p.type != PinType::Table && e.zoom > 0.55f) {
          inlineValue(n, p, ImVec2(pp.x + 14 * e.zoom + ts.x, pp.y - ImGui::GetFrameHeight() * 0.5f), 80 * e.zoom);
          widgetUsed |= ImGui::IsItemHovered() || ImGui::IsItemActive();
        }
      }
    }
    if (mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y) hoverNode = n.id;
    if (err && hoverNode == n.id && !widgetUsed) ImGui::SetTooltip("%s", e.comp.errors[n.id].c_str());
  }
  widgetUsed |= ImGui::IsAnyItemActive();
  // the wire being dragged
  if (e.wireNode) {
    if (const Node* n = e.g.node(e.wireNode)) {
      Geo g = geo(*n);
      auto& pins = e.wireFromOut ? g.outs : g.ins;
      for (int i = 0; i < (int)pins.size(); i++)
        if (pins[i].name == e.wirePin) {
          ImVec2 pp = pinPos(*n, g, e.wireFromOut, i);
          bool ok = !hoverPinNode || (hoverPinOut != e.wireFromOut && (e.wireFromOut ? pinsConnect(e.wireType, hoverPinType) : pinsConnect(hoverPinType, e.wireType)));
          ImU32 col = ok ? typeColor(e.wireType) : IM_COL32(255, 60, 60, 255);
          if (e.wireFromOut) drawLinkCurve(dl, pp, mouse, col, 2.5f * e.zoom);
          else drawLinkCurve(dl, mouse, pp, col, 2.5f * e.zoom);
          if (!ok) ImGui::SetTooltip("%s doesn't fit a %s pin", pinTypeName(e.wireType), pinTypeName(hoverPinType));
        }
    }
  }
  // the mouse
  if (hovered && !widgetUsed && !e.search.open) {
    if (io.MouseWheel != 0) {   // zoom about the mouse
      ImVec2 before = toCanvas(mouse);
      e.zoom = std::clamp(e.zoom * std::pow(1.12f, io.MouseWheel), 0.3f, 2.0f);
      ImVec2 after = toCanvas(mouse);
      e.pan.x += after.x - before.x, e.pan.y += after.y - before.y;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      e.pressAt = mouse;
      if (hoverPinNode) {   // a wire from this pin (from an input that has one: pick that wire up)
        const Link* existing = nullptr;
        if (!hoverPinOut)
          for (auto& l : e.g.links)
            if (l.toNode == hoverPinNode && l.toPin == hoverPin) existing = &l;
        if (io.KeyCtrl) {   // Ctrl+click: cut its wires
          snap();
          std::erase_if(e.g.links, [&](const Link& l) { return hoverPinOut ? (l.fromNode == hoverPinNode && l.fromPin == hoverPin) : (l.toNode == hoverPinNode && l.toPin == hoverPin); });
          changed();
        } else if (existing && hoverPinType != PinType::Exec) {
          snap();
          e.wireNode = existing->fromNode, e.wirePin = existing->fromPin, e.wireFromOut = true;
          for (auto& p : outputsOf(e.g, *e.g.node(existing->fromNode)))
            if (p.name == existing->fromPin) e.wireType = p.type;
          int lid = existing->id;
          std::erase_if(e.g.links, [&](const Link& l) { return l.id == lid; });
          changed();
        } else e.wireNode = hoverPinNode, e.wirePin = hoverPin, e.wireFromOut = hoverPinOut, e.wireType = hoverPinType;
      } else if (hoverNode) {
        if (io.KeyShift) {
          if (e.sel.count(hoverNode)) e.sel.erase(hoverNode);
          else e.sel.insert(hoverNode);
        } else if (!e.sel.count(hoverNode)) e.sel = {hoverNode};
        e.selComment = 0;
        e.dragging = true, e.moved = false;
      } else {
        int hitComment = 0;
        for (auto& c : e.g.comments) {
          ImVec2 a = toScreen(ImVec2(c.x, c.y)), b = toScreen(ImVec2(c.x + c.w, c.y + 24));
          ImVec2 br = toScreen(ImVec2(c.x + c.w, c.y + c.h));
          if (mouse.x >= br.x - 14 && mouse.x <= br.x + 2 && mouse.y >= br.y - 14 && mouse.y <= br.y + 2) hitComment = c.id, e.resizing = true;
          else if (mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y) hitComment = c.id;
        }
        if (hitComment) {   // a comment: drag it with the nodes in it
          e.selComment = hitComment;
          e.sel.clear();
          if (!e.resizing)
            for (auto& c : e.g.comments)
              if (c.id == hitComment)
                for (auto& n : e.g.nodes)
                  if (n.x >= c.x && n.y >= c.y && n.x <= c.x + c.w && n.y <= c.y + c.h) e.sel.insert(n.id);
          e.dragging = true, e.moved = false;
        } else {
          if (!io.KeyShift) e.sel.clear();
          e.selComment = 0;
          e.boxing = true;
          e.boxFrom = mouse;
        }
      }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) e.pressAt = mouse, e.panning = true;
  }
  if (e.panning) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
      e.pan.x += io.MouseDelta.x / e.zoom, e.pan.y += io.MouseDelta.y / e.zoom;
    } else {
      e.panning = false;
      float d = std::hypot(mouse.x - e.pressAt.x, mouse.y - e.pressAt.y);
      if (d < 4 && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {   // a right click: on a node its menu, else add
        if (hoverNode) {
          if (!e.sel.count(hoverNode)) e.sel = {hoverNode};
          ImGui::OpenPopup("vgnode");
        } else openSearch(toCanvas(mouse));
      }
    }
  }
  if (e.dragging) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (!e.moved && (std::abs(io.MouseDelta.x) + std::abs(io.MouseDelta.y)) > 0) snap(), e.moved = true;
      ImVec2 d(io.MouseDelta.x / e.zoom, io.MouseDelta.y / e.zoom);
      if (e.resizing) {
        for (auto& c : e.g.comments)
          if (c.id == e.selComment) c.w = std::max(120.0f, c.w + d.x), c.h = std::max(60.0f, c.h + d.y);
      } else {
        for (auto& n : e.g.nodes)
          if (e.sel.count(n.id)) n.x += d.x, n.y += d.y;
        for (auto& c : e.g.comments)
          if (c.id == e.selComment) c.x += d.x, c.y += d.y;
      }
    } else e.dragging = e.resizing = false;
  }
  if (e.boxing) {
    dl->AddRectFilled(e.boxFrom, mouse, IM_COL32(90, 150, 255, 40));
    dl->AddRect(e.boxFrom, mouse, IM_COL32(90, 150, 255, 200));
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      ImVec2 a = toCanvas(ImVec2(std::min(e.boxFrom.x, mouse.x), std::min(e.boxFrom.y, mouse.y)));
      ImVec2 b = toCanvas(ImVec2(std::max(e.boxFrom.x, mouse.x), std::max(e.boxFrom.y, mouse.y)));
      for (auto& n : e.g.nodes) {
        Geo g = geo(n);
        if (n.x + g.size.x >= a.x && n.x <= b.x && n.y + g.size.y >= a.y && n.y <= b.y) e.sel.insert(n.id);
      }
      e.boxing = false;
    }
  }
  if (e.wireNode && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {   // the wire let go: on a pin, or on empty space (add)
    if (hoverPinNode && hoverPinOut != e.wireFromOut) {
      std::string why;
      snap();
      bool ok = e.wireFromOut ? connect(e.wireNode, e.wirePin, hoverPinNode, hoverPin, &why) : connect(hoverPinNode, hoverPin, e.wireNode, e.wirePin, &why);
      if (!ok) {
        e.undo.pop_back();
        if (!why.empty()) toast(why, 2);
      }
      changed();
    } else if (!hoverPinNode && !hoverNode && std::hypot(mouse.x - e.pressAt.x, mouse.y - e.pressAt.y) > 6)
      openSearch(toCanvas(mouse), e.wireNode, e.wirePin, e.wireFromOut, e.wireType);
    e.wireNode = 0;
  }
  // the node menu
  if (ImGui::BeginPopup("vgnode")) {
    int id = e.sel.empty() ? 0 : *e.sel.begin();
    if (ImGui::MenuItem("Breakpoint (F9)", nullptr, nodeBreaks().count(id) > 0)) e.status = toggleBreak(id);
    if (ImGui::MenuItem("Duplicate", "Ctrl+D")) paste(copySelection(), ImVec2(e.g.node(id) ? e.g.node(id)->x + 30 : 0, e.g.node(id) ? e.g.node(id)->y + 30 : 0));
    if (ImGui::MenuItem("Comment around", "C")) {
      snap();
      float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
      for (auto& n : e.g.nodes)
        if (e.sel.count(n.id)) {
          Geo g = geo(n);
          x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x + g.size.x), y1 = std::max(y1, n.y + g.size.y);
        }
      e.g.comments.push_back({e.g.nextId++, x0 - 20, y0 - 40, x1 - x0 + 40, y1 - y0 + 60, "Comment"});
    }
    if (ImGui::MenuItem("Delete", "Del")) deleteSelection();
    if (const NodeDef* d = def(e.g.node(id) ? e.g.node(id)->type : ""); d && !d->help.empty()) {
      ImGui::Separator();
      ImGui::TextDisabled("%s", d->help.c_str());
    }
    ImGui::EndPopup();
  }
  // keys (the canvas has the mouse, nothing is being typed)
  if ((hovered || ImGui::IsWindowFocused()) && !io.WantTextInput && !e.search.open) {
    bool ctrl = io.KeyCtrl;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) deleteSelection();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z)) io.KeyShift ? doRedo() : doUndo();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y)) doRedo();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_C)) ImGui::SetClipboardText(copySelection().dump().c_str());
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_X)) ImGui::SetClipboardText(copySelection().dump().c_str()), deleteSelection();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_V)) {
      const char* t = ImGui::GetClipboardText();
      if (t) paste(json::parse(t, nullptr, false), toCanvas(mouse));
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D)) {
      json c = copySelection();
      float mx = 1e9f, my = 1e9f;
      for (auto& n : e.g.nodes)
        if (e.sel.count(n.id)) mx = std::min(mx, n.x), my = std::min(my, n.y);
      paste(c, ImVec2(mx + 30, my + 30));
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S)) saveOpen();
    if (!ctrl && (ImGui::IsKeyPressed(ImGuiKey_Space) || ImGui::IsKeyPressed(ImGuiKey_Tab))) openSearch(toCanvas(hovered ? mouse : ImVec2(cmin.x + csize.x * 0.4f, cmin.y + csize.y * 0.4f)));
    if (ImGui::IsKeyPressed(ImGuiKey_F9) && !e.sel.empty()) e.status = toggleBreak(*e.sel.begin());
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_F) && !e.g.nodes.empty()) e.focusNode = e.sel.empty() ? e.g.nodes[0].id : *e.sel.begin();
    if (ImGui::IsKeyPressed(ImGuiKey_Home)) e.fitNext = true;
    float k = 400 * io.DeltaTime / e.zoom;   // the keyboard pans too
    if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) e.pan.x += k;
    if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) e.pan.x -= k;
    if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) e.pan.y += k;
    if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) e.pan.y -= k;
  }
  // the minimap
  if (e.minimap && !e.g.nodes.empty()) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (auto& n : e.g.nodes) x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x + 200), y1 = std::max(y1, n.y + 100);
    ImVec2 mm(180, 120), mp(cmin.x + csize.x - mm.x - 10, cmin.y + csize.y - mm.y - 10);
    float s = std::min(mm.x / std::max(1.0f, x1 - x0), mm.y / std::max(1.0f, y1 - y0));
    dl->AddRectFilled(mp, ImVec2(mp.x + mm.x, mp.y + mm.y), IM_COL32(10, 12, 16, 200), 4);
    for (auto& n : e.g.nodes) {
      Geo g = geo(n);
      ImVec2 a(mp.x + (n.x - x0) * s, mp.y + (n.y - y0) * s);
      dl->AddRectFilled(a, ImVec2(a.x + g.size.x * s, a.y + g.size.y * s), errorsAt.count(n.id) ? IM_COL32(220, 60, 60, 255) : headerColor(def(n.type)));
    }
    ImVec2 v0 = toCanvas(cmin), v1 = toCanvas(ImVec2(cmin.x + csize.x, cmin.y + csize.y));
    dl->AddRect(ImVec2(mp.x + (v0.x - x0) * s, mp.y + (v0.y - y0) * s), ImVec2(mp.x + (v1.x - x0) * s, mp.y + (v1.y - y0) * s), IM_COL32(255, 255, 255, 160));
    if (hovered && ImGui::IsMouseDown(ImGuiMouseButton_Left) && mouse.x >= mp.x && mouse.y >= mp.y && mouse.x <= mp.x + mm.x && mouse.y <= mp.y + mm.y && !e.dragging) {
      ImVec2 c(x0 + (mouse.x - mp.x) / s, y0 + (mouse.y - mp.y) / s);
      e.pan = ImVec2(csize.x * 0.5f / e.zoom - c.x, csize.y * 0.5f / e.zoom - c.y);
      e.boxing = false;
    }
  }
  if (e.g.nodes.empty())
    dl->AddText(ImVec2(cmin.x + 20, cmin.y + 20), IM_COL32(160, 170, 185, 255), "Right-click (or Space) to add a node. Start with an event: 'On start', 'When used'...");
  ImGui::SetWindowFontScale(1);
  ImGui::EndChild();
}

// ---- the side bar --------------------------------------------------------------------------------------------------------
std::vector<std::string> graphFiles() {
  std::vector<std::string> r;
  std::error_code ec;
  for (auto& f : projectAssets())
    if (f.ends_with(".vgraph.json")) r.push_back(relOf(f));
  return r;
}
void paramEditor(Node& n, const std::string& k, json& v) {
  Ed& e = E2();
  bool ch = false;
  std::string label = k;
  if (k == "name" && (n.type == "var.get" || n.type == "var.set" || n.type == "var.add")) {
    std::string cur = v.is_string() ? v.get<std::string>() : "";
    if (ImGui::BeginCombo("variable", cur.c_str())) {
      for (auto& x : e.g.vars)
        if (ImGui::Selectable(x.name.c_str(), x.name == cur)) snap(), v = x.name, ch = true;
      ImGui::EndCombo();
    }
  } else if (k == "action") {
    std::string cur = v.is_string() ? v.get<std::string>() : "";
    if (ImGui::BeginCombo("action", cur.c_str())) {
      for (auto& [a, b] : actions().bindings().items())
        if (ImGui::Selectable(a.c_str(), a == cur)) snap(), v = a, ch = true;
      ImGui::EndCombo();
    }
  } else if (k == "kind" || k == "when") {
    static const char* kinds[] = {"TriggerEnter", "TriggerExit", "Begin", "End", "Hit"};
    static const char* whens[] = {"pressed", "released", "held"};
    std::string cur = v.is_string() ? v.get<std::string>() : "";
    if (ImGui::BeginCombo(label.c_str(), cur.c_str())) {
      for (const char* o : k == "kind" ? std::vector<const char*>(std::begin(kinds), std::end(kinds)) : std::vector<const char*>(std::begin(whens), std::end(whens)))
        if (ImGui::Selectable(o, cur == o)) snap(), v = o, ch = true;
      ImGui::EndCombo();
    }
  } else if (v.is_boolean()) {
    bool b = v.get<bool>();
    if (ImGui::Checkbox(label.c_str(), &b)) snap(), v = b, ch = true;
  } else if (v.is_number()) {
    float f = v.get<float>();
    if (ImGui::DragFloat(label.c_str(), &f, 0.05f)) v = f, ch = true;
    if (ImGui::IsItemActivated()) snap();
  } else {
    std::string s = v.is_string() ? v.get<std::string>() : v.dump();
    if (ImGui::InputText(label.c_str(), &s)) v = s, ch = true;
    if (ImGui::IsItemActivated()) snap();
  }
  if (ch) changed();
}
void sidebar() {
  Ed& e = E2();
  // the file
  if (ImGui::BeginCombo("##file", e.path.empty() ? "(open a graph)" : e.path.c_str())) {
    for (auto& f : graphFiles())
      if (ImGui::Selectable(f.c_str(), f == e.path)) openGraph(f);
    ImGui::EndCombo();
  }
  if (ImGui::Button("Save (Ctrl+S)") && !e.path.empty()) saveOpen();
  ImGui::SameLine();
  ImGui::BeginDisabled(e.path.empty() || editorSelection() == 0);
  if (ImGui::Button("Attach to selection")) runCommand("vgraph.attach " + std::to_string(editorSelection()) + " " + e.path);
  ImGui::EndDisabled();
  if (ImGui::Button("Undo")) doUndo();
  ImGui::SameLine();
  if (ImGui::Button("Redo")) doRedo();
  ImGui::SameLine();
  ImGui::Checkbox("Minimap", &e.minimap);
  if (ImGui::Button(e.popout ? "Back in the panel" : "Pop out (large)")) e.popout = !e.popout;
  ImGui::SameLine();
  if (ImGui::Button("Fit (Home)")) e.fitNext = true;
  if (!e.status.empty()) ImGui::TextWrapped("%s", e.status.c_str());
  if (e.dirty) ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "Unsaved changes");
  // problems
  if (!e.comp.errors.empty() || !e.comp.warnings.empty() || !e.types.empty()) {
    ImGui::SeparatorText("Problems");
    for (auto& [nid, m] : e.comp.errors) {
      const Node* n = e.g.node(nid);
      const NodeDef* d = n ? def(n->type) : nullptr;
      if (ImGui::Selectable(strf("%s: %s##e%d", d ? d->title.c_str() : "graph", m.c_str(), nid).c_str())) e.sel = {nid}, e.focusNode = nid;
    }
    for (auto& w : e.comp.warnings) ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "%s", w.c_str());
    for (auto& t : e.types)
      if (t.is_object()) {
        int ln = t.value("line", 0), nid = nodeAtLine(luaPathOf(e.path), ln);
        if (ImGui::Selectable(strf("type: %s (line %d)##t%d", t.value("message", "").c_str(), ln, ln).c_str()) && nid) e.sel = {nid}, e.focusNode = nid;
      }
  }
  // variables
  ImGui::SeparatorText("Variables");
  int del = -1;
  for (int i = 0; i < (int)e.g.vars.size(); i++) {
    Var& v = e.g.vars[i];
    ImGui::PushID(i);
    ImGui::SetNextItemWidth(90);
    std::string nm = v.name;
    if (ImGui::InputText("##n", &nm)) {
      snap();
      for (auto& n : e.g.nodes)
        if (n.params.value("name", "") == v.name && (n.type == "var.get" || n.type == "var.set" || n.type == "var.add")) n.params["name"] = nm;
      v.name = nm;
      changed();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    if (ImGui::BeginCombo("##t", pinTypeName(v.type))) {
      for (PinType t : {PinType::Number, PinType::Bool, PinType::String, PinType::Vec3, PinType::Entity, PinType::Table, PinType::Any})
        if (ImGui::Selectable(pinTypeName(t), t == v.type)) {
          snap();
          v.type = t;
          v.def = t == PinType::Number ? json(0) : t == PinType::Bool ? json(false) : t == PinType::String ? json("") : t == PinType::Vec3 ? json({0, 0, 0}) : json(nullptr);
          changed();
        }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(v.entityScope ? "entity" : "graph")) snap(), v.entityScope = !v.entityScope, changed();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("entity: each entity has its own (shown in the Inspector, saved with the game)\ngraph: one value shared by every entity running this graph");
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) del = i;
    if (v.type == PinType::Number) {
      float f = v.def.is_number() ? v.def.get<float>() : 0;
      ImGui::SetNextItemWidth(120);
      if (ImGui::DragFloat("start value", &f, 0.1f)) v.def = f, changed();
      if (ImGui::IsItemActivated()) snap();
    } else if (v.type == PinType::Bool) {
      bool b = v.def.is_boolean() && v.def.get<bool>();
      if (ImGui::Checkbox("start value", &b)) snap(), v.def = b, changed();
    } else if (v.type == PinType::String) {
      std::string s = v.def.is_string() ? v.def.get<std::string>() : "";
      ImGui::SetNextItemWidth(120);
      if (ImGui::InputText("start value", &s)) v.def = s, changed();
      if (ImGui::IsItemActivated()) snap();
    }
    ImGui::PopID();
  }
  if (del >= 0) snap(), e.g.vars.erase(e.g.vars.begin() + del), changed();
  if (ImGui::SmallButton("+ Variable")) {
    snap();
    std::string nm = "value";
    for (int k = 2; std::any_of(e.g.vars.begin(), e.g.vars.end(), [&](auto& v) { return v.name == nm; }); k++) nm = "value" + std::to_string(k);
    e.g.vars.push_back({nm, PinType::Number, 0, true});
    changed();
  }
  // the selected node
  if (e.sel.size() == 1)
    if (Node* n = e.g.node(*e.sel.begin())) {
      const NodeDef* d = def(n->type);
      ImGui::SeparatorText(d ? d->title.c_str() : n->type.c_str());
      if (d && !d->help.empty()) ImGui::TextWrapped("%s", d->help.c_str());
      for (auto& [k, v] : n->params.items()) paramEditor(*n, k, v);
      if (auto it = e.comp.errors.find(n->id); it != e.comp.errors.end()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", it->second.c_str());
      if (auto it = e.comp.lineOf.find(n->id); it != e.comp.lineOf.end()) {
        ImGui::TextDisabled("Luau line %d", it->second);
        ImGui::SameLine();
        if (ImGui::SmallButton(nodeBreaks().count(n->id) ? "Remove breakpoint" : "Breakpoint (F9)")) e.status = toggleBreak(n->id);
      }
    }
  ImGui::SeparatorText("Keys");
  ImGui::TextDisabled("Space / right-click: add  |  drag a pin: wire\nCtrl+click a pin: cut  |  Del: delete\nCtrl+Z / Y, C / V / D, S  |  F9: breakpoint\nWheel: zoom  |  right / middle drag: pan");
}

void codeView() {
  Ed& e = E2();
  ImGui::TextDisabled("Made from the graph when it is saved (%s). Read-only: change the graph.", luaPathOf(e.path).c_str());
  ImGui::BeginChild("lua", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::PushFont(engine().monoFont);
  int selLine = -1;
  if (e.sel.size() == 1)
    if (auto it = e.comp.lineOf.find(*e.sel.begin()); it != e.comp.lineOf.end()) selLine = it->second;
  int ln = 1;
  size_t p = 0;
  const std::string& s = e.comp.lua;
  while (p < s.size()) {
    size_t q = s.find('\n', p);
    if (q == std::string::npos) q = s.size();
    std::string line = s.substr(p, q - p);
    if (ln == selLine) {
      ImVec2 a = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + ImGui::GetContentRegionAvail().x, a.y + ImGui::GetTextLineHeight()), IM_COL32(120, 100, 20, 140));
      if (e.focusNode == -1) ImGui::SetScrollHereY();
    }
    ImGui::TextDisabled("%4d", ln);
    ImGui::SameLine();
    ImGui::TextUnformatted(line.c_str());
    p = q + 1;
    ln++;
  }
  ImGui::PopFont();
  ImGui::EndChild();
}

void content() {
  Ed& e = E2();
  ImGui::BeginChild("vgside", ImVec2(260, 0), ImGuiChildFlags_ResizeX);
  sidebar();
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("vgmain");
  if (ImGui::BeginTabBar("vgtabs")) {
    if (ImGui::BeginTabItem("Graph")) {
      e.tab = 0;
      if (e.path.empty()) ImGui::TextDisabled("Open a graph (the list on the left), or Create > Visual scripts for a ready-made one.");
      else canvas();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Luau (generated)")) {
      e.tab = 1;
      codeView();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::EndChild();
  searchWindow();
}
void panel() {
  Ed& e = E2();
  if (!e.popout) return content();
  ImGui::TextDisabled("The graph is in its own large window.");
  if (ImGui::Button("Back in the panel")) e.popout = false;
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.04f, vp->Pos.y + vp->Size.y * 0.06f), ImGuiCond_Appearing);
  ImGui::SetNextWindowSize(ImVec2(vp->Size.x * 0.92f, vp->Size.y * 0.9f), ImGuiCond_Appearing);
  bool open = true;
  if (ImGui::Begin(("Visual Script: " + e.path + "###vgbig").c_str(), &open, ImGuiWindowFlags_NoDocking)) content();
  ImGui::End();
  if (!open) e.popout = false;
}

// ---- templates (data/vgraph/*.vgraph.json with a "template" block: title, description, the entity to make) ----------------
std::string uniqueGraphPath(const std::string& base) {
  std::string rel = "scripts/" + base + ".vgraph.json";
  for (int k = 2; fileExists(paths::projectFile(rel)); k++) rel = "scripts/" + base + std::to_string(k) + ".vgraph.json";
  return rel;
}
}  // namespace

// ---- the API ----------------------------------------------------------------------------------------------------------------
bool save(const std::string& abs, const Graph& g, Compiled* out) {
  std::string rel = relOf(abs);
  Compiled c = compile(g, rel);
  std::error_code ec;
  fs::create_directories(fs::path(abs).parent_path(), ec);
  json j = g.toJson();
  json old;
  if (loadJson(abs, old) && old.contains("template")) j["template"] = old["template"];   // (a template's own description stays)
  bool ok = saveJson(abs, j);
  if (c.ok) ok &= writeFile(luaPathOf(abs), c.lua);
  if (out) *out = c;
  return ok;
}

int nodeAtLine(const std::string& luaPathIn, int line) {
  std::string lua = relOf(absOf(luaPathIn));
  if (!lua.ends_with(".vgraph.lua")) return 0;
  std::string graph = lua.substr(0, lua.size() - 4) + ".json";
  static std::unordered_map<std::string, std::pair<i64, Compiled>> cache;
  i64 mt = fileMTime(absOf(graph));
  auto& c = cache[graph];
  if (c.first != mt) {
    json j;
    if (!loadJson(absOf(graph), j)) return 0;
    c = {mt, compile(Graph::fromJson(j), graph)};
  }
  int best = 0, bestLine = 0;
  for (auto& [nid, ln] : c.second.lineOf)
    if (ln <= line && ln > bestLine) best = nid, bestLine = ln;
  return best;
}
std::string nodeTitle(const std::string& luaPath, int nodeId) {
  std::string lua = relOf(absOf(luaPath));
  std::string graph = lua.size() > 4 ? lua.substr(0, lua.size() - 4) + ".json" : lua;
  json j;
  if (!loadJson(absOf(graph), j)) return "";
  Graph g = Graph::fromJson(j);
  const Node* n = g.node(nodeId);
  const NodeDef* d = n ? def(n->type) : nullptr;
  return d ? d->title : "";
}
double lastTrace(u32 gid, int link) {
  auto it = g_trace.find((u64)gid << 32 | (u32)link);
  return it == g_trace.end() ? -1 : it->second;
}

void registerLua(lua_State* L) {
  static const luaL_Reg vg[] = {{"trace", l_trace}, {nullptr, nullptr}};
  luaL_register(L, "vgraph", vg);
  lua_pop(L, 1);
  static const luaL_Reg uiL[] = {{"set", u_set}, {"get", u_get}, {"open", u_open}, {"close", u_close}, {"toggle", u_toggle},
                                 {"notify", u_notify}, {"caption", u_caption}, {nullptr, nullptr}};
  luaL_register(L, "ui", uiL);
  lua_pop(L, 1);
}

void registerVGraph() {
  editorAddPanel("Visual Script", panel, "Content");
  auto openOrError = [](const std::vector<std::string>& a, size_t i) -> std::string {
    Ed& e = E2();
    if (a.size() > i && a[i].ends_with(".json") && relOf(absOf(a[i])) != e.path && !openGraph(a[i])) return "cannot open " + a[i];
    return e.path.empty() ? "no graph open (vgraph.open <file>)" : "";
  };
  registerCommand("vgraph.templates", "vgraph.templates: the visual script templates (data/vgraph/)", [](auto&) {
    json r = json::array();
    for (auto& f : listDir(paths::data("vgraph")))
      if (f.ends_with(".vgraph.json")) {
        json j;
        loadJson(paths::data("vgraph/" + f), j);
        json t = j.value("template", json::object());
        r.push_back({{"id", f.substr(0, f.size() - 12)}, {"title", t.value("title", f)}, {"description", t.value("description", "")}});
      }
    return r;
  });
  registerCommand("vgraph.create", "vgraph.create <template> [name]: a graph from a template in scripts/, compiled, on a new entity the template describes (Create > Visual scripts)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "vgraph.create <template> [name] (vgraph.templates)"}};
    json t;
    if (!loadJson(paths::data("vgraph/" + a[1] + ".vgraph.json"), t)) return json{{"error", "no template " + a[1]}};
    json meta = t.value("template", json::object());
    std::string rel = uniqueGraphPath(a.size() > 2 ? a[2] : a[1]);
    Graph g = Graph::fromJson(t);
    Compiled c;
    save(paths::projectFile(rel), g, &c);
    Scene& sc = engine().scene;
    json ent = meta.value("entity", json{{"name", meta.value("title", a[1])}, {"components", json::object()}});
    ent["components"]["Script"] = {{"behaviour", "lua:" + luaPathOf(rel)}, {"props", json::object()}};
    json es = json::array();
    ent["id"] = 1;
    es.push_back(ent);
    for (auto& ch : meta.value("children", json::array())) {
      json x = ch;
      x["id"] = (int)es.size() + 1;
      x["parent"] = 1;
      es.push_back(x);
    }
    editorPushUndo("create visual script");
    u32 id = sc.instantiate(json{{"root", 1}, {"entities", es}}, engine().focusPlanet(), dvec3(0));
    openGraph(rel);
    if (id) selectOnly(id);
    return json{{"graph", rel}, {"lua", luaPathOf(rel)}, {"entity", id}, {"ok", c.ok}, {"errors", c.errors.size()}};
  });
  registerCommand("vgraph.new", "vgraph.new <name>: an empty graph in scripts/ (opened in the Visual Script panel)", [](auto& a) {
    std::string rel = uniqueGraphPath(a.size() > 1 ? a[1] : "visual");
    Graph g;
    save(paths::projectFile(rel), g);
    openGraph(rel);
    return json{{"graph", rel}};
  });
  registerCommand("vgraph.open", "vgraph.open <graph>: open a graph in the Visual Script panel", [](auto& a) {
    if (a.size() < 2 || !openGraph(a[1])) return json{{"error", "vgraph.open <file.vgraph.json>"}};
    return json{{"open", E2().path}, {"nodes", E2().g.nodes.size()}};
  });
  registerCommand("vgraph.info", "vgraph.info [graph]: the open graph: nodes, wires, variables, errors, warnings, lines", [openOrError](auto& a) {
    if (std::string err = openOrError(a, 1); !err.empty()) return json{{"error", err}};
    Ed& e = E2();
    json errs = json::object(), lines = json::object();
    for (auto& [k, v] : e.comp.errors) errs[std::to_string(k)] = v;
    for (auto& [k, v] : e.comp.lineOf) lines[std::to_string(k)] = v;
    json j = e.g.toJson();
    j["path"] = e.path, j["errors"] = errs, j["warnings"] = e.comp.warnings, j["lines"] = lines, j["dirty"] = e.dirty, j["ok"] = e.comp.ok;
    return j;
  });
  registerCommand("vgraph.add", "vgraph.add <node type> <x> <y> [settings json]: a node in the open graph (vgraph.nodes lists types)", [](auto& a) {
    Ed& e = E2();
    if (e.path.empty() || a.size() < 4) return json{{"error", "vgraph.add <type> <x> <y> [settings]"}};
    json params = a.size() > 4 ? json::parse(a[4], nullptr, false) : json::object();
    snap();
    int id = addNode(a[1], ImVec2(std::stof(a[2]), std::stof(a[3])), params.is_object() ? params : json::object());
    if (!id) return json{{"error", "no node type " + a[1]}};
    changed();
    return json{{"id", id}};
  });
  registerCommand("vgraph.link", "vgraph.link <node> <out pin> <node> <in pin>: a wire in the open graph (type-checked)", [](auto& a) {
    if (a.size() < 5) return json{{"error", "vgraph.link <from> <pin> <to> <pin>"}};
    snap();
    std::string why;
    bool ok = connect(std::stoi(a[1]), a[2], std::stoi(a[3]), a[4], &why);
    if (!ok) E2().undo.pop_back();
    changed();
    return ok ? json{{"linked", true}} : json{{"error", why.empty() ? "no such pins" : why}};
  });
  registerCommand("vgraph.set", "vgraph.set <node> <input pin | setting> <json value>: a constant or a setting of a node", [](auto& a) {
    Ed& e = E2();
    Node* n = a.size() > 3 ? e.g.node(std::stoi(a[1])) : nullptr;
    if (!n) return json{{"error", "vgraph.set <node> <pin|setting> <value>"}};
    json v = json::parse(a[3], nullptr, false);
    if (v.is_discarded()) v = a[3];
    snap();
    if (n->params.contains(a[2])) n->params[a[2]] = v;
    else n->values[a[2]] = v;
    changed();
    return json{{"node", n->id}, {a[2], v}};
  });
  registerCommand("vgraph.var", "vgraph.var <name> <number|bool|string|vec3|entity|table|any> <default json> [entity|graph]: add (or change) a variable", [](auto& a) {
    Ed& e = E2();
    if (a.size() < 4) return json{{"error", "vgraph.var <name> <type> <default> [entity|graph]"}};
    snap();
    json d = json::parse(a[3], nullptr, false);
    Var v{a[1], pinTypeOf(a[2]), d.is_discarded() ? json(a[3]) : d, !(a.size() > 4 && a[4] == "graph")};
    std::erase_if(e.g.vars, [&](auto& x) { return x.name == v.name; });
    e.g.vars.push_back(v);
    changed();
    return json{{"vars", e.g.vars.size()}};
  });
  registerCommand("vgraph.delete", "vgraph.delete <node>: remove a node (and its wires)", [](auto& a) {
    Ed& e = E2();
    if (a.size() < 2) return json{{"error", "vgraph.delete <node>"}};
    e.sel = {std::stoi(a[1])};
    deleteSelection();
    return json{{"nodes", e.g.nodes.size()}};
  });
  registerCommand("vgraph.undo", "vgraph.undo [redo]: undo (or redo) the open graph's last change", [](auto& a) {
    if (a.size() > 1 && a[1] == "redo") doRedo();
    else doUndo();
    return json{{"nodes", E2().g.nodes.size()}, {"links", E2().g.links.size()}};
  });
  registerCommand("vgraph.save", "vgraph.save: save the open graph and its Luau (and type-check the Luau)", [](auto&) {
    Ed& e = E2();
    if (e.path.empty()) return json{{"error", "no graph open"}};
    saveOpen();
    return json{{"saved", e.path}, {"lua", luaPathOf(e.path)}, {"ok", e.comp.ok}, {"errors", e.comp.errors.size()}, {"types", e.types}, {"warnings", e.comp.warnings}};
  });
  registerCommand("vgraph.compile", "vgraph.compile <graph>: compile a graph file and type-check the result (nothing is written)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "vgraph.compile <graph>"}};
    json j;
    if (!loadJson(absOf(a[1]), j)) return json{{"error", "cannot read " + a[1]}};
    Compiled c = compile(Graph::fromJson(j), relOf(absOf(a[1])));
    json errs = json::object();
    for (auto& [k, v] : c.errors) errs[std::to_string(k)] = v;
    return json{{"ok", c.ok}, {"errors", errs}, {"warnings", c.warnings}, {"lua", c.lua}};
  });
  registerCommand("vgraph.attach", "vgraph.attach <entity> [graph]: run a graph on an entity (a Script with its Luau)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* en = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    std::string g = a.size() > 2 ? a[2] : E2().path;
    if (!en || g.empty()) return json{{"error", "vgraph.attach <entity> [graph]"}};
    editorPushUndo("attach visual script");
    Script* c = en->get<Script>();
    if (!c) c = sc.add<Script>(en);
    if (!c) return json{{"error", "no Script component type"}};
    c->behaviour = "lua:" + luaPathOf(relOf(absOf(g)));
    return json{{"entity", en->id}, {"behaviour", "lua:" + luaPathOf(relOf(absOf(g)))}};
  });
  registerCommand("vgraph.break", "vgraph.break <node> [off]: a debugger breakpoint on a node of the open graph", [](auto& a) {
    if (a.size() < 2) return json{{"error", "vgraph.break <node> [off]"}};
    std::string msg = toggleBreak(std::stoi(a[1]), a.size() > 2 && a[2] == "off" ? 0 : 1);
    return json{{"message", msg}, {"line", E2().comp.lineOf.count(std::stoi(a[1])) ? E2().comp.lineOf[std::stoi(a[1])] : 0}};
  });
  registerCommand("vgraph.trace", "vgraph.trace [seconds]: the open graph's wires that ran lately (Play: the live highlighting)", [](auto& a) {
    Ed& e = E2();
    double s = a.size() > 1 ? atof(a[1].c_str()) : 1.0, now = nowSeconds();
    json r = json::array();
    for (auto& l : e.g.links)
      if (double t = lastTrace(e.comp.gid, l.id); t >= 0 && now - t <= s) r.push_back(l.id);
    return json{{"links", r}};
  });
  registerCommand("vgraph.nodes", "vgraph.nodes [search]: node types (the library: built-in + components + the Luau definitions)", [](auto& a) {
    json r = json::array();
    std::string q = a.size() > 1 ? a[1] : "";
    for (auto& d : library())
      if (q.empty() || fuzzyScore(q, d.title + " " + d.id) >= 0) r.push_back({{"type", d.id}, {"title", d.title}, {"category", d.category}});
    return json{{"count", library().size()}, {"nodes", r.size() > 200 ? json(r.size()) : r}};
  });
  registerCommand("vgraph.popout", "vgraph.popout [on|off]: the Visual Script panel's graph in a large window of its own", [](auto& a) {
    Ed& e = E2();
    e.popout = !(a.size() > 1 && a[1] == "off");
    if (bool* f = panelFlag("Visual Script")) *f = true;
    return json{{"popout", e.popout}, {"_deferFrames", 3}};
  });
  registerCommand("vgraph.view", "vgraph.view fit | <x> <y> [zoom]: where the open graph's canvas looks (screenshots)", [](auto& a) {
    Ed& e = E2();
    if (a.size() > 1 && a[1] == "fit") {
      e.fitNext = true;
      return json{{"fit", true}, {"_deferFrames", 2}};
    }
    if (a.size() > 2) e.pan = ImVec2(-std::stof(a[1]), -std::stof(a[2]));
    if (a.size() > 3) e.zoom = std::stof(a[3]);
    return json{{"pan", {e.pan.x, e.pan.y}}, {"zoom", e.zoom}};
  });
}

}  // namespace kosmos::vgraph
