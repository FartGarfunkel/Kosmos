// lua_ui.cpp: the game UI from Luau (data model values, documents, messages, events), so games stop sending console
// commands for their UI (ROADMAP O):
//   ui.set(path, value[, player])            "pk.name" = "Ada"; tables become JSON objects / arrays (player: 1-based,
//   ui.set(doc, key, value)                    nil = everyone). With a document (".rml") first: the key is set for the
//                                              players who have that document open (everyone if nobody has)
//   ui.get(path[, player]) / ui.get(doc, key)
//   ui.open / close / toggle / isOpen(doc[, player]), ui.notify(text[, secs[, player]]), ui.caption(text[, who[, secs]])
//   ui.on(doc, id, event, fn) -> handle       doc: "ui/hud.rml", its file name, or "*"; id: an element id ("*": any);
//                                              event: a DOM event (click, dblclick, focus, blur, change, submit, keydown,
//                                              mouseover...) or an action word a document sends (onclick="buy sword",
//                                              data-event-click="emit('buy', 'sword')": "buy"; "var:<root>" for
//                                              two-way bound changes). fn(ev): ev = {doc, id, event, action, args,
//                                              value, player}. Dropped with the script instance that made it.
//   ui.off(handle), ui.emit(action, ...)       run an action as if a document sent it (built-ins too: open, close...)
// Events are queued and handed to Luau once a frame (script frame), never from inside the UI's own event processing:
// a handler may close the very document that sent the event.
#include <RmlUi/Core.h>

#include "script_internal.h"
#include "ui.h"
#include "ui_internal.h"

namespace kosmos::lua {

namespace {
using uii::Doc;
using uii::S;

struct Reg {
  std::string doc, id, event;
  bool dom = false;   // a DOM event (listened for on the document), else an action word
};
std::unordered_map<int, Reg> g_regs;   // by listener id (VM listeners "ui:<id>": they go with their instance)
struct Pending {
  int listener;
  json ev;
};
std::vector<Pending> g_queue;

bool isDomEvent(const std::string& e) {
  static const std::set<std::string> dom = {"click", "dblclick", "mousedown", "mouseup", "mouseover", "mouseout", "mousescroll", "focus", "blur",
                                            "change", "submit", "keydown", "keyup", "textinput", "scroll", "show", "hide", "dragstart",
                                            "drag", "dragend", "dragdrop", "resize", "animationend", "transitionend", "tabchange"};
  return dom.count(e) > 0;
}
bool docMatches(const std::string& want, const std::string& path) {
  if (want == "*" || want == path) return true;
  if (path.size() > want.size() && path.ends_with(want) && path[path.size() - want.size() - 1] == '/') return true;   // "hud.rml"
  return false;
}
bool live(int listener) {
  for (auto& l : vm().listeners)
    if (l.id == listener && l.fn != LUA_NOREF) return true;
  return false;
}
json eventJson(const std::string& doc, const std::string& id, const std::string& event, const std::string& action, const std::vector<std::string>& args,
               const json& value, int player) {
  json j = {{"doc", doc}, {"id", id}, {"event", event}, {"action", action}, {"args", args}, {"value", value}};
  if (player >= 0) j["player"] = player + 1;
  return j;
}

// a document's DOM events of one kind (capture phase on its root: every element's, focus and blur too)
std::set<std::pair<Rml::Element*, std::string>> g_attached;
class DomListener : public Rml::EventListener {
 public:
  explicit DomListener(std::string type) : type_(std::move(type)) {}
  void ProcessEvent(Rml::Event& ev) override {
    Rml::Element* t = ev.GetTargetElement();
    Doc* d = uii::docOf(t);
    if (!d || t == d->el) return;   // (the document itself: focus on open, nothing anyone asked about)
    std::vector<std::string> ids;   // the target and its ancestors' ids (a click on a button's label is the button's)
    for (Rml::Element* x = t; x && x != d->el; x = x->GetParentNode())
      if (!x->GetId().empty()) ids.push_back(x->GetId());
    json value;
    if (ev.GetParameters().count("value")) value = ev.GetParameters().at("value").Get<Rml::String>();
    else if (t && t->HasAttribute("value")) value = t->GetAttribute<Rml::String>("value", "");
    int player = uii::docPlayer(d);
    for (auto& [lid, r] : g_regs) {
      if (!r.dom || r.event != type_ || !docMatches(r.doc, d->path)) continue;
      std::string hit = r.id == "*" ? (ids.empty() ? "" : ids[0]) : "";
      if (r.id != "*") {
        if (std::find(ids.begin(), ids.end(), r.id) == ids.end()) continue;
        hit = r.id;
      }
      g_queue.push_back({lid, eventJson(d->path, hit, type_, "", {}, value, player)});
    }
  }
  void OnDetach(Rml::Element* el) override {
    g_attached.erase({el, type_});
    delete this;
  }

 private:
  std::string type_;
};
void attachTo(Doc* d) {
  if (!d || d->dead || !d->el) return;
  for (auto& [lid, r] : g_regs)
    if (r.dom && docMatches(r.doc, d->path) && !g_attached.count({d->el, r.event})) {
      g_attached.insert({d->el, r.event});
      d->el->AddEventListener(r.event, new DomListener(r.event), true);
    }
}
void attachDom() {   // every open document gets a listener per DOM event someone asked for in it
  if (g_regs.empty()) return;
  for (auto& d : S().docs) attachTo(d.get());
}
// action words (and var:<root>) from every document: one handler for all
void onAction(const ui::Event& e) {
  for (auto& [lid, r] : g_regs)
    if (!r.dom && r.event == e.action && docMatches(r.doc, e.doc) && (r.id == "*" || r.id == e.element))
      g_queue.push_back({lid, eventJson(e.doc, e.element, e.type, e.action, e.args, e.value, e.player)});
}

int optPlayer(lua_State* L, int i, int def) { return lua_isnoneornil(L, i) ? def : (int)luaL_checkinteger(L, i) - 1; }   // 1-based in Luau
bool isDocArg(lua_State* L, int i) {
  size_t n = 0;
  const char* s = lua_isstring(L, i) && lua_type(L, i) == LUA_TSTRING ? lua_tolstring(L, i, &n) : nullptr;
  return s && n > 4 && std::string(s + n - 4) == ".rml";
}
std::vector<int> playersWith(const std::string& doc) {   // local players with this document open
  std::vector<int> r;
  for (auto& d : S().docs)
    if (!d->dead && d->visible && d->surf && d->surf->kind == uii::SurfaceKind::Player && docMatches(doc, d->path)) r.push_back(d->surf->player);
  return r;
}
int u_set(lua_State* L) {
  if (isDocArg(L, 1)) {   // ui.set(doc, key, value)
    std::string key = luaL_checkstring(L, 2);
    json v = toJson(L, 3);
    auto ps = playersWith(lua_tostring(L, 1));
    if (ps.empty()) ui::setVar(key, v, -1);
    for (int p : ps) ui::setVar(key, v, p);
    return 0;
  }
  ui::setVar(luaL_checkstring(L, 1), toJson(L, 2), optPlayer(L, 3, -1));
  return 0;
}
int u_get(lua_State* L) {
  if (isDocArg(L, 1)) {
    auto ps = playersWith(lua_tostring(L, 1));
    pushJson(L, ui::getVar(luaL_checkstring(L, 2), ps.empty() ? 0 : ps[0]));
    return 1;
  }
  pushJson(L, ui::getVar(luaL_checkstring(L, 1), std::max(0, optPlayer(L, 2, 0))));
  return 1;
}
int u_open(lua_State* L) {
  lua_pushnumber(L, ui::open(luaL_checkstring(L, 1), optPlayer(L, 2, 0)));
  return 1;
}
int u_close(lua_State* L) {
  ui::close(luaL_optstring(L, 1, ""), optPlayer(L, 2, -1));
  return 0;
}
int u_toggle(lua_State* L) {
  ui::toggle(luaL_checkstring(L, 1), std::max(0, optPlayer(L, 2, 0)));
  return 0;
}
int u_isOpen(lua_State* L) {
  lua_pushboolean(L, ui::isOpen(luaL_checkstring(L, 1), std::max(0, optPlayer(L, 2, 0))));
  return 1;
}
int u_notify(lua_State* L) {
  ui::notify(luaL_checkstring(L, 1), (float)luaL_optnumber(L, 2, 3), optPlayer(L, 3, -1));
  return 0;
}
int u_caption(lua_State* L) {
  ui::caption(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), (float)luaL_optnumber(L, 3, 4), optPlayer(L, 4, -1));
  return 0;
}
int u_on(lua_State* L) {   // ui.on(doc, id, event, fn) -> handle
  Reg r{luaL_checkstring(L, 1), luaL_checkstring(L, 2), luaL_checkstring(L, 3)};
  luaL_checktype(L, 4, LUA_TFUNCTION);
  if (r.doc.empty()) r.doc = "*";
  if (r.id.empty()) r.id = "*";
  r.dom = isDomEvent(r.event);
  VM& V = vm();
  Listener l;
  l.event = "ui:" + r.event;
  l.owner = V.current;
  lua_pushvalue(L, 4);
  l.fn = lua_ref(L, -1);
  lua_pop(L, 1);
  l.id = V.nextListener++;
  V.listeners.push_back(l);
  g_regs[l.id] = r;
  attachDom();
  lua_pushinteger(L, l.id);
  return 1;
}
int u_off(lua_State* L) {
  int id = (int)luaL_checkinteger(L, 1);
  for (auto& l : vm().listeners)
    if (l.id == id && l.fn != LUA_NOREF) lua_unref(L, l.fn), l.fn = LUA_NOREF;
  std::erase_if(vm().listeners, [](auto& l) { return l.fn == LUA_NOREF; });
  g_regs.erase(id);
  return 0;
}
int u_emit(lua_State* L) {   // ui.emit(action, ...): as if a document sent it
  ui::Event e;
  e.action = luaL_checkstring(L, 1);
  for (int i = 2; i <= lua_gettop(L); i++) e.args.push_back(lua_isstring(L, i) ? lua_tostring(L, i) : toJson(L, i).dump());
  e.type = "emit";
  ui::emit(e);
  return 0;
}
}  // namespace

void registerUiLib(lua_State* L) {
  static bool hooked = false;
  if (!hooked) {   // once: every document action reaches ui.on handlers
    hooked = true;
    ui::onEvent("*", onAction);
    uii::docLoadedHook = attachTo;   // documents loaded later: listening before they show (their first focus too)
  }
  g_regs.clear();   // (a new VM: the old listeners are gone)
  g_queue.clear();
  static const luaL_Reg uiL[] = {{"set", u_set},       {"get", u_get},       {"open", u_open}, {"close", u_close}, {"toggle", u_toggle},
                                 {"isOpen", u_isOpen}, {"notify", u_notify}, {"caption", u_caption}, {"on", u_on},   {"off", u_off},
                                 {"emit", u_emit},     {nullptr, nullptr}};
  luaL_register(L, "ui", uiL);
  lua_pop(L, 1);
}

void uiFrame() {   // the script frame: listeners on new documents, queued events to their handlers
  VM& V = vm();
  if (!V.L) return;
  std::erase_if(g_regs, [](auto& kv) { return !live(kv.first); });
  attachDom();
  if (g_queue.empty()) return;
  std::vector<Pending> q;
  q.swap(g_queue);
  for (auto& p : q) {
    auto it = std::find_if(V.listeners.begin(), V.listeners.end(), [&](auto& l) { return l.id == p.listener && l.fn != LUA_NOREF; });
    if (it == V.listeners.end()) continue;
    u32 owner = it->owner;
    Instance* in = instanceOf(owner);
    lua_getref(V.L, it->fn);
    pushJson(V.L, p.ev);
    call(V.L, 1, 0, in ? in->file : nullptr, owner, "ui.on");
  }
}

}  // namespace kosmos::lua
