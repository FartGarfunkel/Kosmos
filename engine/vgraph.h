// vgraph.h: visual scripting (vgraph_nodes.cpp, vgraph_compile.cpp, vgraph_editor.cpp). A node graph asset
// (<name>.vgraph.json) compiles to Luau on save (<name>.vgraph.lua next to it), which a Script runs like any other
// ("lua:scripts/door.vgraph.lua"): in game builds, mods and network sessions (scripts run on the entity's authority),
// with the Luau debugger (breakpoints on nodes) and the type checker. The editor's "Visual Script" panel edits graphs:
// pan/zoom canvas, typed search-to-add, wires checked by type and coloured by it, live wire highlighting in Play,
// errors on nodes, undo/redo, copy/paste, comments, a minimap, the generated Luau (read-only), templates.
// Ideas after Unreal Blueprints and Godot's VisualScript (exec wires + pure data nodes); the code is Kosmos's own.
//
// The graph file:
//   {"format": "kosmos.vgraph/1", "vars": [{"name", "type", "default", "scope": "entity" | "graph"}],
//    "nodes": [{"id", "type", "x", "y", "params": {...}, "values": {"<input pin>": constant}}],
//    "links": [{"id", "from": [node, "<out pin>"], "to": [node, "<in pin>"]}],
//    "comments": [{"id", "x", "y", "w", "h", "text", "color": [r, g, b]}]}
// Variables: entity scope = the script's props (per entity, in the Inspector, saved); graph scope = shared by every
// entity running the graph.
#pragma once
#include "core.h"

struct lua_State;

namespace kosmos::vgraph {

enum class PinType : u8 { Exec, Any, Bool, Number, String, Vec3, Quat, Entity, Table };
const char* pinTypeName(PinType t);
PinType pinTypeOf(const std::string& name);
bool pinsConnect(PinType from, PinType to);   // an output of `from` may feed an input of `to`

struct PinDef {
  std::string name;
  PinType type = PinType::Any;
  json def;                    // an input's constant when nothing is wired (null: nil / self for entities)
  std::string label;           // shown (default: the name)
};
enum class NodeKind : u8 { Event, Exec, Pure, Flow };
struct NodeDef {
  std::string id;              // "event.start", "flow.branch", "call:items.give", "get:Light.intensity", "var.get"...
  std::string title, category, help;
  NodeKind kind = NodeKind::Exec;
  std::vector<PinDef> ins, outs;   // exec pins have PinType::Exec
  std::string code;            // Exec: a statement or a call whose results go to the outputs; Pure: an expression
                               // ($pin = an input's expression, $param = a setting, $self = the script instance)
  std::vector<std::string> outCode;   // Pure with several outputs: one expression per output
  std::string method;          // Event: the script method it fills ("start", "update", "interact"...)
  json params = json::object();// editable settings with their defaults ({"action": "jump"}, {"name": "opened"})
  std::vector<std::string> keywords;   // more words the search finds it by
};

struct Node {
  int id = 0;
  std::string type;
  float x = 0, y = 0;
  json params = json::object(), values = json::object();
};
struct Link {
  int id = 0;
  int fromNode = 0, toNode = 0;
  std::string fromPin, toPin;
};
struct Comment {
  int id = 0;
  float x = 0, y = 0, w = 300, h = 160;
  std::string text;
  vec3 color{0.3f, 0.45f, 0.6f};
};
struct Var {
  std::string name;
  PinType type = PinType::Number;
  json def = 0;
  bool entityScope = true;
};
struct Graph {
  std::vector<Node> nodes;
  std::vector<Link> links;
  std::vector<Comment> comments;
  std::vector<Var> vars;
  int nextId = 1;
  Node* node(int id);
  const Node* node(int id) const;
  json toJson() const;
  static Graph fromJson(const json& j);
};

// the node library: built-in nodes + nodes made from the reflected components and data/luau/kosmos.d.luau
const std::vector<NodeDef>& library();
const NodeDef* def(const std::string& type);
// a node's pins as this node has them (variables, custom events and some others shape their pins from params)
std::vector<PinDef> inputsOf(const Graph& g, const Node& n);
std::vector<PinDef> outputsOf(const Graph& g, const Node& n);
void refreshLibrary();         // (component types or the definitions changed)

struct Compiled {
  bool ok = false;
  std::string lua;
  std::unordered_map<int, int> lineOf;          // node id -> its first line in the Luau
  std::unordered_map<int, std::string> errors;  // node id -> what is wrong (0: the graph)
  std::vector<std::string> warnings;
  u32 gid = 0;                                  // the trace id (vgraph.trace)
};
Compiled compile(const Graph& g, const std::string& graphPath);
std::string luaPathOf(const std::string& graphPath);   // scripts/door.vgraph.json -> scripts/door.vgraph.lua
// save a graph: the JSON and its Luau (only when it compiles; the last good Luau stays otherwise)
bool save(const std::string& absPath, const Graph& g, Compiled* out = nullptr);
int nodeAtLine(const std::string& luaPath, int line);   // the debugger: which node a generated line belongs to (0: none)
std::string nodeTitle(const std::string& luaPath, int nodeId);

// live highlighting: generated code calls vgraph.trace(gid, link) as execution passes a wire (editor runs only)
double lastTrace(u32 gid, int link);           // engine time it last ran (-1: never)
u32 graphId(const std::string& graphPath);

void registerVGraph();         // the panel, commands, the templates (Create > Visual scripts)
void registerLua(lua_State* L);   // the Luau side: vgraph.trace, the ui library (script.cpp, before the globals lock)

}  // namespace kosmos::vgraph
