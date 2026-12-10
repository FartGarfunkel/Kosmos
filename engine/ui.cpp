// ui.cpp: the game UI core (see ui.h): RmlUi start-up and its system/file interfaces, surfaces (one RmlUi context
// each: a local player's screen, a world-space panel, the editor preview), documents, the JSON data model,
// localization, actions, UIDocument components, hot reload, and the ui:: API.
#include <RmlUi/Debugger.h>
#include <SDL.h>

#include <algorithm>
#include <filesystem>

#include "cursor.h"   // (parity1)
#include "text.h"     // (parity1) messages, HarfBuzz/bidi font engine, fallback fonts, IME
#include "options.h"
#include "ui_internal.h"
#include "video.h"   // (polishA)

namespace kosmos {
namespace uii {

State& S() {
  static State s;
  return s;
}

static std::string trim(std::string s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// ---- paths: "ui/hud.rml" is project-relative with the engine's data/ as the fallback (so ui/theme.rcss finds the
// default theme); "@engine/x" is data/ui/x, "@project/x" the project folder; absolute paths stay as they are --------
static std::string resolvePath(const std::string& p) {
  if (p.rfind("@engine/", 0) == 0) return paths::data("ui/" + p.substr(8));
  if (p.rfind("@ui/", 0) == 0) return resolvePath("ui/" + p.substr(4));   // the project's ui/ first, else the engine's
  if (p.rfind("@project/", 0) == 0) return paths::projectFile(p.substr(9));
  if (isAbsPath(p)) return p;   // (platform)
  if (!paths::project().empty()) {
    std::string f = paths::projectFile(p);
    if (fileExists(f)) return f;
  }
  std::string d = paths::data(p);
  if (fileExists(d)) return d;
  return paths::root() + "/" + p;   // assets/fonts/..., or a missing file (the error names it)
}

// ---- localization ---------------------------------------------------------------------------------------------------
static void flatten(const json& j, const std::string& prefix, std::unordered_map<std::string, std::string>& out) {
  for (auto& [k, v] : j.items()) {
    std::string key = prefix.empty() ? k : prefix + "." + k;
    if (v.is_object()) flatten(v, key, out);
    else out[key] = v.is_string() ? v.get<std::string>() : v.dump();
  }
}
static void loadLangInto(const std::string& code, std::unordered_map<std::string, std::string>& out) {
  for (const std::string& f : {paths::data("lang/" + code + ".json"), paths::project().empty() ? std::string() : paths::projectFile("data/lang/" + code + ".json")}) {
    if (f.empty()) continue;
    S().watched[f] = fileMTime(f);   // edits (and new files) reload
    json j;
    if (fileExists(f) && loadJson(f, j)) flatten(j, "", out);
  }
}
static json& languageList();
static void loadLanguage() {
  languageList() = nullptr;   // names may have changed
  S().strings.clear();
  S().fallback.clear();
  loadLangInto("en", S().fallback);
  if (S().lang != "en") loadLangInto(S().lang, S().strings);
}
// (parity1) a document gets the UI language (shaping) and, for right-to-left languages, dir="rtl" unless it says otherwise
static void langAttributes(Rml::Element* doc) {
  if (!doc) return;
  if (!doc->HasAttribute("lang")) doc->SetAttribute("lang", S().lang);
  if (!doc->HasAttribute("dir") && kosmos::text::isRtl(S().lang)) doc->SetAttribute("dir", "rtl");
}
static const std::string* lookup(const std::string& key) {
  auto it = S().strings.find(key);
  if (it != S().strings.end()) return &it->second;
  it = S().fallback.find(key);
  return it != S().fallback.end() ? &it->second : nullptr;
}

// ---- RmlUi interfaces -----------------------------------------------------------------------------------------------
class SystemIf : public Rml::SystemInterface {
 public:
  double GetElapsedTime() override { return nowSeconds(); }
  // [[key]] in document text (and in bound text) becomes the current language's string
  int TranslateString(Rml::String& out, const Rml::String& in) override {
    size_t p = in.find("[[");
    if (p == std::string::npos) {
      out = in;
      return 0;
    }
    int n = 0;
    out.clear();
    size_t at = 0;
    while (p != std::string::npos) {
      size_t e = in.find("]]", p + 2);
      if (e == std::string::npos) break;
      out.append(in, at, p - at);
      std::string key = trim(in.substr(p + 2, e - p - 2));
      // (parity1) [[key count=3 name=Ann]]: arguments for the message (plurals, select, {name})
      json args = json::object();
      if (size_t sp = key.find(' '); sp != std::string::npos && key.find('=', sp) != std::string::npos) {
        for (auto& w : splitWords(key.substr(sp + 1)))
          if (size_t eq = w.find('='); eq != std::string::npos) args[w.substr(0, eq)] = w.substr(eq + 1);
        key = key.substr(0, sp);
      }
      const std::string* s = lookup(key);
      out += s ? (args.empty() && s->find('{') == std::string::npos ? *s : kosmos::text::format(*s, args, S().lang)) : key;
      n++;
      at = e + 2;
      p = in.find("[[", at);
    }
    out.append(in, at, std::string::npos);
    return n;
  }
  void JoinPath(Rml::String& out, const Rml::String& docPath, const Rml::String& path) override {
    if (!path.empty() && (path[0] == '@' || isAbsPath(path))) {   // (platform)
      out = path;
      return;
    }
    Rml::SystemInterface::JoinPath(out, docPath, path);
    if (!docPath.empty() && docPath[0] == '/' && (out.empty() || out[0] != '/')) out = "/" + out;   // keep absolute folders absolute
#ifdef _WIN32
    // (platform) RmlUi's join of "Z:\\dir\\doc.rml" + "x.rcss" gives "Z:/dir/x.rcss"... or drops the drive: put it back
    if (docPath.size() > 2 && docPath[1] == ':' && !isAbsPath(out)) out = docPath.substr(0, 2) + (out.empty() || out[0] == '/' ? "" : "/") + out;
#endif
  }
  bool LogMessage(Rml::Log::Type t, const Rml::String& m) override {
    if (t == Rml::Log::LT_DEBUG) return true;
    if (S().loading && t <= Rml::Log::LT_WARNING) {
      Doc* d = S().loading;
      if (d->error.size() < 4000) d->error += (d->error.empty() ? "" : "\n") + m;
    }
    if (t == Rml::Log::LT_ERROR || t == Rml::Log::LT_ASSERT) KERR("ui: %s", m.c_str());
    else if (t == Rml::Log::LT_WARNING) KWARN("ui: %s", m.c_str());
    else KLOG("ui: %s", m.c_str());
    return true;
  }
  void SetMouseCursor(const Rml::String& name) override { cursor::fromUi(name); }   // (parity1) RCSS `cursor:` (cursor.h)
  void ActivateKeyboard(Rml::Vector2f caret, float lineHeight) override { kosmos::text::imeCaret(caret.x, caret.y, lineHeight); }   // (parity1) IME window
  void SetClipboardText(const Rml::String& text) override { SDL_SetClipboardText(text.c_str()); }
  void GetClipboardText(Rml::String& text) override {
    char* c = SDL_GetClipboardText();
    text = c ? c : "";
    SDL_free(c);
  }
};

class FileIf : public Rml::FileInterface {
 public:
  Rml::FileHandle Open(const Rml::String& path) override {
    std::string f = resolvePath(path);
    FILE* fp = fopen(f.c_str(), "rb");
    if (fp) S().watched[f] = fileMTime(f);   // everything a document used hot-reloads
    return (Rml::FileHandle)fp;
  }
  void Close(Rml::FileHandle f) override { fclose((FILE*)f); }
  size_t Read(void* buf, size_t size, Rml::FileHandle f) override { return fread(buf, 1, size, (FILE*)f); }
  bool Seek(Rml::FileHandle f, long off, int origin) override { return fseek((FILE*)f, off, origin) == 0; }
  size_t Tell(Rml::FileHandle f) override { return (size_t)ftell((FILE*)f); }
};

// ---- the data model: JSON values behind RmlUi variables (scalars, arrays for data-for, objects for a.b) ---------------
static bool g_uiWrote = false;   // a two-way binding wrote into a surface's model this frame
class JsonDef final : public Rml::VariableDefinition {
 public:
  JsonDef() : Rml::VariableDefinition(Rml::DataVariableType::Struct) {}
  static json& nullValue() {
    static json n;
    n = nullptr;
    return n;
  }
  bool Get(void* p, Rml::Variant& v) override {
    const json& j = *(const json*)p;
    switch (j.type()) {
      case json::value_t::boolean: v = j.get<bool>(); break;
      case json::value_t::number_integer: v = (int64_t)j.get<int64_t>(); break;
      case json::value_t::number_unsigned: v = (int64_t)j.get<uint64_t>(); break;
      case json::value_t::number_float: v = j.get<double>(); break;
      case json::value_t::string: v = j.get<std::string>(); break;
      case json::value_t::null: v = Rml::String(); break;
      default: v = Rml::String(j.dump()); break;
    }
    return true;
  }
  bool Set(void* p, const Rml::Variant& v) override {
    json& j = *(json*)p;
    if (&j == &nullValue()) return false;
    json nv;
    switch (v.GetType()) {
      case Rml::Variant::BOOL: nv = v.Get<bool>(); break;
      case Rml::Variant::INT: case Rml::Variant::INT64: case Rml::Variant::UINT: case Rml::Variant::UINT64: case Rml::Variant::BYTE:
        nv = v.Get<int64_t>(); break;
      case Rml::Variant::FLOAT: case Rml::Variant::DOUBLE: nv = v.Get<double>(); break;
      default: {
        std::string s = v.Get<Rml::String>();
        if (j.is_number()) {   // form controls hand values over as text: keep numbers numbers
          char* end = nullptr;
          double d = strtod(s.c_str(), &end);
          if (end && end != s.c_str()) nv = (j.is_number_integer() && d == (double)(int64_t)d) ? json((int64_t)d) : json(d);
          else nv = s;
        } else if (j.is_boolean()) nv = (s == "true" || s == "1" || s == "on" || s == "checked");
        else nv = s;
      }
    }
    if (nv != j) {
      j = nv;
      g_uiWrote = true;
    }
    return true;
  }
  int Size(void* p) override {
    const json& j = *(const json*)p;
    return j.is_array() || j.is_object() ? (int)j.size() : 0;
  }
  Rml::StringList ReflectMemberNames() override { return {}; }   // members differ per value (the debugger asks)
  Rml::DataVariable Child(void* p, const Rml::DataAddressEntry& a) override {
    json& j = *(json*)p;
    if (a.index >= 0) {
      if (j.is_array() && a.index < (int)j.size()) return Rml::DataVariable(this, &j[(size_t)a.index]);
      return Rml::DataVariable(this, &nullValue());
    }
    if (a.name == "size" && j.is_array()) return Rml::MakeLiteralIntVariable((int)j.size());
    if (j.is_object()) {
      auto it = j.find(a.name);
      if (it != j.end()) return Rml::DataVariable(this, &*it);
    }
    return Rml::DataVariable(this, &nullValue());   // not set yet: empty, without an error per frame
  }
};
static JsonDef& jsonDef() {
  static JsonDef d;
  return d;
}
bool takeModelWrites() {
  bool w = g_uiWrote;
  g_uiWrote = false;
  return w;
}

static void bindVar(Surface* s, const std::string& name) {
  if (s->vars.count(name)) return;
  json& slot = s->vars[name];
  slot = nullptr;
  s->model.BindCustomDataVariable(name, Rml::DataVariable(&jsonDef(), &slot));
}
void applyVar(Surface* s, const std::string& root) {
  bindVar(s, root);
  s->seen[root] = s->vars[root];
  if (s->handle) s->handle.DirtyVariable(root);
}

// identifiers a document's bindings use, so they exist in the model before it loads (RmlUi needs every top-level
// name bound when a view is made; unknown ones start as null and fill in when code sets them)
static void prebind(Surface* s, const std::string& path) {
  std::string src;
  if (!readFile(resolvePath(path), src)) return;
  std::set<std::string> names, aliases;
  static const std::set<std::string> skip = {"true", "false", "null", "emit", "tr", "it", "it_index", "ev", "and", "or", "not"};
  auto scanExpr = [&](const std::string& e) {
    char quote = 0;
    for (size_t i = 0; i < e.size(); i++) {
      char c = e[i];
      if (quote) { if (c == quote) quote = 0; continue; }
      if (c == '\'' || c == '"') { quote = c; continue; }
      if (!(std::isalpha((unsigned char)c) || c == '_')) continue;
      size_t b = i;
      while (i < e.size() && (std::isalnum((unsigned char)e[i]) || e[i] == '_')) i++;
      std::string id = e.substr(b, i - b);
      size_t pb = b;
      while (pb > 0 && e[pb - 1] == ' ') pb--;
      size_t na = i;
      while (na < e.size() && e[na] == ' ') na++;
      bool member = pb > 0 && (e[pb - 1] == '.' || e[pb - 1] == '&'), call = na < e.size() && e[na] == '(', transform = pb > 0 && e[pb - 1] == '|';
      if (!member && !call && !transform && !skip.count(id)) names.insert(id);
      i--;
    }
  };
  for (size_t p = src.find("{{"); p != std::string::npos; p = src.find("{{", p + 2)) {
    size_t e = src.find("}}", p);
    if (e == std::string::npos) break;
    scanExpr(src.substr(p + 2, e - p - 2));
  }
  for (size_t p = src.find("data-"); p != std::string::npos; p = src.find("data-", p + 5)) {
    size_t eq = src.find('=', p), q = eq == std::string::npos ? eq : src.find_first_of("\"'", eq);
    if (q == std::string::npos || eq - p > 40) continue;
    std::string attr = src.substr(p + 5, eq - p - 5);
    if (attr == "model" || attr.rfind("alias", 0) == 0) continue;
    size_t qe = src.find(src[q], q + 1);
    if (qe == std::string::npos) break;
    std::string v = src.substr(q + 1, qe - q - 1);
    if (attr == "for") {   // "item : list" or "item, i : list"
      size_t colon = v.find(':');
      if (colon != std::string::npos) {
        std::string lhs = v.substr(0, colon);
        for (size_t a = 0; a < lhs.size();) {
          size_t c = lhs.find(',', a);
          aliases.insert(trim(lhs.substr(a, c == std::string::npos ? std::string::npos : c - a)));
          if (c == std::string::npos) break;
          a = c + 1;
        }
        v = v.substr(colon + 1);
      }
    }
    scanExpr(v);
  }
  for (auto& n : names)
    if (!aliases.count(n) && !s->vars.count(n)) applyVar(s, n);
}

// ---- actions --------------------------------------------------------------------------------------------------------
Doc* docOf(Rml::Element* el) {
  Rml::ElementDocument* od = el ? el->GetOwnerDocument() : nullptr;
  for (auto& d : S().docs)
    if (d->el && d->el == od) return d.get();
  return nullptr;
}

class ActionListener : public Rml::EventListener {
 public:
  explicit ActionListener(std::string v) : value_(std::move(v)) {}
  void ProcessEvent(Rml::Event& ev) override {
    Rml::Element* el = ev.GetCurrentElement();
    runActions(value_, el, &ev, docOf(el));
  }
  void OnDetach(Rml::Element*) override { delete this; }
 private:
  std::string value_;
};
class ActionInstancer : public Rml::EventListenerInstancer {
 public:
  Rml::EventListener* InstanceEventListener(const Rml::String& value, Rml::Element*) override { return new ActionListener(value); }
};

static int playerOfDoc(const Doc* d) {
  if (!d || !d->surf) return 0;
  return d->surf->kind == SurfaceKind::Player ? d->surf->player : -1;
}

static UIDocument* componentOf(const Doc* d) {
  if (!d || !d->entity) return nullptr;
  Entity* e = engine().scene.get(d->entity);
  return e ? e->get<UIDocument>() : nullptr;
}

void setWanted(Doc* d, bool show) {
  d->want = show;
  showDoc(d, show);
  int copies = 0;   // one copy (one player): the component's own `visible` follows, so the inspector shows it
  for (auto& x : S().docs) copies += x->entity == d->entity && !x->dead;
  if (UIDocument* c = componentOf(d); c && copies <= 1) c->visible = d->compVisible = show;
}

static void dismiss(Doc* d) {   // close a document: components hide theirs, code-opened ones unload
  if (!d) return;
  if (componentOf(d)) setWanted(d, false);
  else if (d->surf && d->surf->kind == SurfaceKind::Player) closeDoc(d);
  else showDoc(d, false);
}

static void dispatch(const ui::Event& e, Doc* d) {
  const std::string& a = e.action;
  int pl = std::max(0, e.player);
  if (a == "close") {
    if (e.args.empty()) dismiss(d);
    else for (auto& x : S().docs) if (!x->dead && x->path == e.args[0] && x->surf && x->surf->kind == SurfaceKind::Player && x->surf->player == pl) { dismiss(x.get()); break; }
  } else if (a == "open" && !e.args.empty()) ui::open(e.args[0], pl);
  else if (a == "toggle" && !e.args.empty()) ui::toggle(e.args[0], pl);
  else if (a == "back") back(d);
  else if (a == "resume") {   // this player's pausing menus (every player's when a world panel or code asks)
    std::vector<Doc*> pausing;
    for (auto& x : S().docs)
      if (x->visible && x->pause && (e.player < 0 || !x->surf || x->surf->kind != SurfaceKind::Player || x->surf->player == e.player)) pausing.push_back(x.get());
    for (Doc* x : pausing) dismiss(x);
  } else if (a == "quit") S().pending.push_back({"quit", ""});
  else if (a == "lang" && !e.args.empty()) S().pending.push_back({"lang", e.args[0]});
  else if (a == "set" && e.args.size() >= 2) {
    std::string rest;
    for (size_t i = 1; i < e.args.size(); i++) rest += (i > 1 ? " " : "") + e.args[i];
    json v = json::parse(rest, nullptr, false);
    ui::setVar(e.args[0], v.is_discarded() ? json(rest) : v, -1);
    std::string root = e.args[0].substr(0, e.args[0].find('.'));
    ui::Event ve;   // a document changed the model: code hears it like a two-way binding's change
    ve.action = "var:" + root;
    ve.type = "var";
    ve.value = ui::getVar(root, pl);
    ve.doc = e.doc;
    ve.player = e.player;
    dispatch(ve, d);
  } else if (a == "cmd" && !e.args.empty()) {
    std::string line;
    for (auto& w : e.args) line += (line.empty() ? "" : " ") + (w.find(' ') != std::string::npos ? "\"" + w + "\"" : w);
    S().pending.push_back({"cmd", line});
  } else if (a == "uiscale") {
    float v = !e.args.empty() ? (float)atof(e.args[0].c_str()) : e.value.is_string() ? (float)atof(e.value.get<std::string>().c_str()) : e.value.is_number() ? e.value.get<float>() : 1.0f;
    settings()["gameUiScale"] = std::clamp(v, 0.25f, 4.0f);
  }
  // every action (built in or not) also goes to the handlers: game code, scripts
  std::vector<ui::EventFn> fns;
  for (auto& h : S().handlers)
    if (h.action == a || h.action == "*") fns.push_back(h.fn);
  for (auto& fn : fns) {
    try {
      fn(e);
    } catch (const std::exception& ex) {
      KERR("ui: handler for '%s' threw: %s", a.c_str(), ex.what());
    }
  }
}

void runActions(const std::string& actions, Rml::Element* el, Rml::Event* ev, Doc* d) {
  size_t a = 0;
  while (a <= actions.size()) {
    size_t sc = actions.find(';', a);
    std::string one = trim(actions.substr(a, sc == std::string::npos ? std::string::npos : sc - a));
    a = sc == std::string::npos ? actions.size() + 1 : sc + 1;
    if (one.empty()) continue;
    std::vector<std::string> w = splitWords(one);
    if (w.empty()) continue;
    ui::Event e;
    e.action = w[0];
    e.args.assign(w.begin() + 1, w.end());
    if (ev) {
      e.type = ev->GetType();
      const Rml::Variant* v = ev->GetParameters().count("value") ? &ev->GetParameters().at("value") : nullptr;
      if (v) e.value = v->Get<Rml::String>();
    }
    if (el) {
      e.element = el->GetId();
      if (e.value.is_null() && el->HasAttribute("value")) e.value = el->GetAttribute<Rml::String>("value", "");
    }
    e.doc = d ? d->path : "";
    e.player = playerOfDoc(d);
    dispatch(e, d);
  }
}

void back(Doc* d) {
  if (!d || !d->el) return;
  if (d->el->HasAttribute("onback")) {
    Rml::Element* f = d->surf && d->surf->ctx ? d->surf->ctx->GetFocusElement() : nullptr;
    if (!f || f->GetOwnerDocument() != d->el) f = d->el;
    f->DispatchEvent("back", Rml::Dictionary(), true, true);
  } else if (d->capture) dismiss(d);
}

// ---- surfaces and documents -----------------------------------------------------------------------------------------
float dpRatio(ivec2 view) {
  float scale = settings().value("gameUiScale", 1.0f);
  if (settings().value("uiScaleMode", std::string("screen")) == "dpi") {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(engine().window.sdl(), &ww, &wh);
    float dpi = ww > 0 ? engine().window.size().x / (float)ww : 1.0f;
    return std::max(0.25f, scale * dpi);
  }
  return std::max(0.25f, scale * view.y / 1080.0f);   // "screen": laid out for 1080 lines, scaled with the view
}

static json& languageList() {   // [{code, name, current}] for language pickers; rebuilt when languages load
  static json list;
  static std::string forLang = "-";
  if (forLang != S().lang || list.is_null()) {
    forLang = S().lang;
    list = json::array();
    for (auto& c : ui::languages()) {
      json j;
      std::string name = c;
      if (loadJson(paths::data("lang/" + c + ".json"), j) || loadJson(paths::projectFile("data/lang/" + c + ".json"), j)) name = j.value("_name", c);
      list.push_back({{"code", c}, {"name", name}, {"current", c == S().lang}});
    }
  }
  return list;
}

void updateBuiltinVars(Surface* s) {
  int pl = s->kind == SurfaceKind::Player ? s->player : -1;
  bool pad = S().lastInputPad || (pl >= 0 && pl < (int)engine().players.size() && engine().players[pl].pad >= 0);
  json u = {{"player", pl}, {"gamepad", pad}, {"labels", padStyleName(engine().input.padStyle(pl >= 0 && pl < (int)engine().players.size() ? engine().players[pl].pad : -1))},
            {"lang", S().lang},
            {"languages", languageList()}, {"scale", settings().value("gameUiScale", 1.0f)}, {"playing", engine().playing()}};
  bindVar(s, "ui");
  if (s->vars["ui"] != u) {
    s->vars["ui"] = u;
    s->seen["ui"] = u;
    if (s->handle) s->handle.DirtyVariable("ui");
  }
}

Surface* createSurface(SurfaceKind kind, const std::string& name, ivec2 size) {
  if (!S().ready) return nullptr;
  auto s = std::make_unique<Surface>();
  s->kind = kind;
  s->name = name;
  for (auto& dead : S().surfaces)   // a closed surface's renderer is reused (RmlUi keeps per-renderer caches until shutdown)
    if (!dead->alive && dead->gl) {
      s->gl = std::move(dead->gl);
      break;
    }
  if (!s->gl) s->gl = std::make_unique<GlRenderer>();
  if (!*s->gl) {
    KERR("ui: the OpenGL UI renderer could not start (shaders)");
    return nullptr;
  }
  s->size = glm::max(size, ivec2(16));
  s->ctx = Rml::CreateContext(name, Rml::Vector2i(s->size.x, s->size.y), s->gl.get());
  if (!s->ctx) return nullptr;
  s->model = s->ctx->CreateDataModel("game");
  Surface* raw = s.get();
  s->model.BindEventCallback("emit", [raw](Rml::DataModelHandle, Rml::Event& ev, const Rml::VariantList& args) {
    if (args.empty()) return;
    ui::Event e;
    e.action = args[0].Get<Rml::String>();
    for (size_t i = 1; i < args.size(); i++)   // booleans as true/false (so `set` keeps them booleans)
      e.args.push_back(args[i].GetType() == Rml::Variant::BOOL ? (args[i].Get<bool>() ? "true" : "false") : args[i].Get<Rml::String>());
    while (!e.args.empty() && e.args.back().empty()) e.args.pop_back();   // emit(c.action, c.arg) with no arg
    e.type = ev.GetType();
    Rml::Element* el = ev.GetCurrentElement();
    if (el) e.element = el->GetId();
    if (ev.GetParameters().count("value")) e.value = ev.GetParameters().at("value").Get<Rml::String>();
    Doc* d = docOf(el);
    e.doc = d ? d->path : "";
    e.player = raw->kind == SurfaceKind::Player ? raw->player : -1;
    dispatch(e, d);
  });
  s->model.RegisterTransformFunc("tr", [](const Rml::VariantList& a) -> Rml::Variant {   // {{ 'key' | tr(arg0, arg1) }}
    if (a.empty()) return Rml::Variant();
    json args = json::array();
    for (size_t i = 1; i < a.size(); i++) args.push_back(a[i].Get<Rml::String>());
    return Rml::Variant(ui::tr(a[0].Get<Rml::String>(), args));
  });
  s->model.RegisterTransformFunc("glyph", [raw](const Rml::VariantList& a) -> Rml::Variant {   // data-rml="'jump' | glyph(ui.gamepad)"
    if (a.empty()) return Rml::Variant();
    int pl = raw->kind == SurfaceKind::Player ? raw->player : 0;
    bool pad = a.size() > 1 ? a[1].Get<bool>() : (S().lastInputPad || (pl < (int)engine().players.size() && engine().players[pl].pad >= 0));
    return Rml::Variant(glyphRml(a[0].Get<Rml::String>(), pl, pad));
  });
  for (auto& [k, v] : S().globals) {
    bindVar(raw, k);
    raw->vars[k] = v;
    raw->seen[k] = v;
  }
  updateBuiltinVars(raw);
  s->handle = s->model.GetModelHandle();
  attachUiSounds(raw);   // focus, click, change, text: UI sounds (ui_sounds.cpp)
  S().surfaces.push_back(std::move(s));
  return raw;
}

void destroySurface(Surface* s) {
  if (!s) return;
  for (auto& d : S().docs)
    if (d->surf == s) d->surf = nullptr, d->el = nullptr;
  std::erase_if(S().docs, [](auto& d) { return d->surf == nullptr; });
  if (s->ctx) Rml::RemoveContext(s->ctx->GetName());
  s->ctx = nullptr;
  s->alive = false;   // its renderer waits for the next surface (RmlUi may still release resources through it)
  releaseSurfaceGl(s);
}

Surface* playerSurface(int player, bool create) {
  for (auto& s : S().surfaces)
    if (s->alive && s->kind == SurfaceKind::Player && s->player == player) return s.get();
  if (!create) return nullptr;
  ivec2 size = engine().window.size();
  if (player < (int)engine().players.size() && engine().players[player].view.size.x > 0) size = engine().players[player].view.size;
  Surface* s = createSurface(SurfaceKind::Player, strf("player%d", player), size);
  if (!s) return nullptr;
  s->player = player;
  updateBuiltinVars(s);
  for (auto& p : S().everyPlayerDocs)   // documents opened for every player
    if (Doc* d = loadDoc(s, p, 0)) {
      d->everyPlayer = true;
      showDoc(d, true);
    }
  return s;
}

// C++ screens (<body controller="options">) and the accessibility text scale (the body's font size; theme sizes are em)
void registerController(const std::string& name, Controller c) { S().controllers[name] = std::move(c); }
static void applyTextScale(Doc* d) {
  if (!d || !d->el) return;
  if (std::abs(S().textScale - 1.0f) < 1e-3f) d->el->RemoveProperty("font-size");
  else d->el->SetProperty("font-size", strf("%.2fdp", 20.0f * S().textScale));
}
std::function<void(Doc*)> docLoadedHook;   // (polishC) Luau ui.on listeners (lua_ui.cpp)
static void attachController(Doc* d) {
  if (!d || !d->el) return;
  if (docLoadedHook) docLoadedHook(d);   // (polishC) before it shows and takes the focus
  applyTextScale(d);
  d->controller = d->el->GetAttribute<Rml::String>("controller", "");
  if (d->controller.empty()) return;
  auto it = S().controllers.find(d->controller);
  if (it == S().controllers.end()) KWARN("ui: %s: no controller '%s'", d->path.c_str(), d->controller.c_str());
  else if (it->second.attach) it->second.attach(d);
}
static void controllerCall(Doc* d, bool show) {
  if (d->controller.empty()) return;
  auto it = S().controllers.find(d->controller);
  if (it == S().controllers.end()) return;
  auto& fn = show ? it->second.show : it->second.hide;
  if (fn) fn(d);
}
int docPlayer(const Doc* d) { return playerOfDoc(d); }
void setTextScale(float k) {
  k = std::clamp(k, 0.5f, 2.5f);
  if (std::abs(k - S().textScale) < 1e-4f) return;
  S().textScale = k;
  for (auto& d : S().docs)
    if (d->el) applyTextScale(d.get());
}
Surface* surfaceOfPlayer(int player) { return playerSurface(player, false); }

Doc* loadDoc(Surface* s, const std::string& path, u32 entity) {
  if (!s || !s->ctx) return nullptr;
  auto d = std::make_unique<Doc>();
  d->id = S().nextDocId++;
  d->path = path;
  d->surf = s;
  d->entity = entity;
  Doc* raw = d.get();
  S().docs.push_back(std::move(d));
  S().loading = raw;
  prebind(s, path);
  raw->el = s->ctx->LoadDocument(path);
  S().loading = nullptr;
  if (!raw->el) {
    if (raw->error.empty()) raw->error = "could not load " + path + " (" + resolvePath(path) + ")";
    KERR("ui: %s", raw->error.c_str());
    return raw;
  }
  langAttributes(raw->el);   // (parity1)
  raw->capture = raw->el->GetAttribute<Rml::String>("capture", "") == "true";
  raw->pause = raw->el->GetAttribute<Rml::String>("pause", "") == "true";
  raw->el->Hide();
  attachController(raw);
  return raw;
}

void focusFirstOf(Doc* d) {
  if (!d || !d->el || !d->surf || !d->surf->ctx) return;
  Rml::Element* f = d->surf->ctx->GetFocusElement();
  if (f && f != d->el && f->GetOwnerDocument() == d->el) return;
  Rml::Element* first = d->el->QuerySelector("[autofocus]");
  if (first && !first->IsVisible(true)) first = nullptr;   // (hidden by data-if)
  if (!first) {   // the first focusable element in document order
    std::vector<Rml::Element*> stack = {d->el};
    while (!stack.empty() && !first) {
      Rml::Element* e = stack.back();
      stack.pop_back();
      if (e != d->el && e->IsVisible(true) && e->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto) {
        first = e;
        break;
      }
      for (int i = e->GetNumChildren() - 1; i >= 0; i--) stack.push_back(e->GetChild(i));
    }
  }
  if (first) first->Focus(true);
}

Doc* topCapturing(Surface* s) {
  Doc* best = nullptr;
  for (auto& d : S().docs)
    if (d->surf == s && d->el && d->visible && d->capture && (!best || d->raised > best->raised)) best = d.get();
  return best;
}
bool surfaceCaptures(Surface* s) { return s && topCapturing(s) != nullptr; }

void showDoc(Doc* d, bool show) {
  if (!d || !d->el) return;
  if (show) {
    if (!d->visible) {
      if (!d->controller.empty()) {
        controllerCall(d, true);
        if (d->surf && d->surf->ctx) d->surf->ctx->Update();   // its model applied (data-if) before focus is chosen
      }
      if (d->capture)
        if (Doc* t = topCapturing(d->surf); t && t != d)
          if (Rml::Element* f = d->surf->ctx->GetFocusElement(); f && f->GetOwnerDocument() == t->el) t->savedFocus = f->GetObserverPtr();
      int z = d->order;
      if (d->capture)   // a menu opened now goes above everything already showing (a settings page over the pause menu)
        for (auto& x : S().docs)
          if (x.get() != d && x->surf == d->surf && x->visible && x->el) z = std::max(z, x->el->GetProperty<int>("z-index") + 1);
      d->el->SetProperty("z-index", std::to_string(z));
      if (d->capture && !S().reloading) uiSound("open", d->el), uiSoundsQuiet(0.2);   // (a menu: its sound, not its first control's)
      d->el->Show(Rml::ModalFlag::None, d->capture ? Rml::FocusFlag::Auto : Rml::FocusFlag::None);
      d->visible = true;
    }
    d->raised = ++S().raiseCounter;
    d->el->PullToFront();
    if (d->capture) focusFirstOf(d);
  } else if (d->visible) {
    if (d->capture && !S().reloading && engine().playing()) uiSound("close", d->el), uiSoundsQuiet(0.2);
    d->el->Hide();
    d->visible = false;
    controllerCall(d, false);
    if (Doc* t = topCapturing(d->surf)) {   // the menu underneath gets its focus back
      if (t->savedFocus && t->savedFocus->GetOwnerDocument() == t->el) t->savedFocus->Focus(true);
      else focusFirstOf(t);
    }
  }
}

void closeDoc(Doc* d) {
  if (!d || d->dead) return;
  showDoc(d, false);
  if (d->el) d->el->Close();
  d->el = nullptr;
  d->dead = true;   // the Doc itself goes next frame (inputHook): an event handler may still hold it
}

// ---- UIDocument components -> documents and world panels --------------------------------------------------------------
void syncComponents() {
  Engine& en = engine();
  bool playing = en.playing();
  std::set<Doc*> keep;
  std::set<u32> worlds;
  for (auto& [id, e] : en.scene.entities()) {
    UIDocument* c = e->get<UIDocument>();
    if (!c || c->path.empty()) continue;
    if (c->worldSpace) {
      Surface* s = nullptr;
      for (auto& x : S().surfaces)
        if (x->alive && x->kind == SurfaceKind::World && x->entity == id) s = x.get();
      WorldXf xf = en.scene.world(e.get());
      vec2 sz = glm::max(c->size * vec2(e->scale.x, e->scale.y), vec2(0.01f));
      ivec2 px = glm::clamp(ivec2(sz * c->pixelsPerMetre), ivec2(16), ivec2(4096));
      if (!s) {
        s = createSurface(SurfaceKind::World, strf("world%u", id), px);
        if (!s) continue;
        s->entity = id;
      }
      s->pos = xf.pos;
      s->rot = xf.rot;
      s->sizeM = sz;
      s->size = px;
      s->dp = c->pixelsPerMetre / 600.0f;   // world documents are laid out at 600 dp per metre
      s->interactive = c->interactive;
      s->interactDistance = c->interactDistance;
      s->emissive = std::clamp(c->emissive, 0.0f, 1.0f);
      Doc* d = nullptr;
      for (auto& x : S().docs)
        if (x->surf == s && !x->dead) d = x.get();
      if (d && d->path != c->path) closeDoc(d), d = nullptr;
      if (!d) d = loadDoc(s, c->path, id);
      if (d) {
        d->order = c->order;
        showDoc(d, c->visible && e->enabled);
      }
      worlds.insert(id);
      continue;
    }
    int n = std::max(1, (int)en.players.size());
    for (int p = 0; p < n; p++) {
      if (c->player >= 0 && c->player != p) continue;
      Surface* s = playerSurface(p, playing);
      if (!s) continue;
      Doc* d = nullptr;
      for (auto& x : S().docs)
        if (x->entity == id && x->surf == s && !x->dead) d = x.get();
      if (d && d->path != c->path) closeDoc(d), d = nullptr;
      if (!d) {
        if (!playing) continue;
        d = loadDoc(s, c->path, id);
        if (!d) continue;
        d->want = d->compVisible = c->visible;
      }
      if (c->visible != d->compVisible) d->compVisible = d->want = c->visible;   // edited (inspector, API, code)
      d->order = c->order;
      bool want = playing && d->want && e->enabled;
      if (want != d->visible) showDoc(d, want);
      keep.insert(d);
    }
  }
  std::vector<Doc*> gone;
  for (auto& d : S().docs)
    if (d->entity && !d->dead && d->surf && d->surf->kind == SurfaceKind::Player && !keep.count(d.get())) gone.push_back(d.get());
  for (Doc* d : gone) closeDoc(d);
  for (auto& s : S().surfaces)
    if (s->alive && s->kind == SurfaceKind::World && !worlds.count(s->entity)) destroySurface(s.get());
}

// ---- data model defaults: projects/<p>/ui/model.json (then the engine's data/ui/model.json for missing keys) ----------
static void loadModelDefaults() {
  for (const std::string& f : {paths::project().empty() ? std::string() : paths::projectFile("ui/model.json"), paths::data("ui/model.json")}) {
    if (f.empty()) continue;
    S().watched[f] = fileMTime(f);
    json j;
    if (!fileExists(f) || !loadJson(f, j) || !j.is_object()) continue;
    for (auto& [k, v] : j.items())
      if (f == paths::data("ui/model.json") ? !S().globals.count(k) : true) ui::setVar(k, v, -1);
  }
}

// ---- hot reload -------------------------------------------------------------------------------------------------------
void pollHotReload() {
  double t = nowSeconds();
  if (t < S().nextPoll) return;
  S().nextPoll = t + 0.3;
  bool docs = false, images = false, lang = false, model = false;
  for (auto& [f, m] : S().watched) {
    i64 now = fileMTime(f);
    if (now == m) continue;
    m = now;
    if (f.ends_with("ui/model.json")) model = true;
    else if (f.ends_with(".json")) lang = true;
    else if (f.ends_with(".rml") || f.ends_with(".rcss")) docs = true;
    else images = true;
    KLOG("ui: %s changed", f.c_str());
  }
  if (lang) loadLanguage();
  if (model) loadModelDefaults();
  if (images) Rml::ReleaseTextures();
  if (docs || lang) ui::reload();
}

void runPending() {
  auto p = std::move(S().pending);
  S().pending.clear();
  for (auto& [what, arg] : p) {
    if (what == "lang") ui::setLanguage(arg);
    else if (what == "reload") ui::reload();
    else if (what == "cmd") {
      json r = runCommand(arg);
      KLOG("ui: %s -> %s", arg.c_str(), r.dump().substr(0, 200).c_str());
    } else if (what == "quit") {
      Engine& en = engine();
      if (en.mode == Mode::Editor) en.stop();
      else {
        en.saveWorld();
        en.quit = true;
      }
    }
  }
}

std::vector<std::string> listDocuments() {
  std::vector<std::string> out;
  std::set<std::string> seen;
  auto scan = [&](const std::string& dir, const std::string& prefix) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      if (ec || !it->is_regular_file() || it->path().extension() != ".rml") continue;
      std::string rel = prefix + std::filesystem::relative(it->path(), dir, ec).generic_string();
      if (seen.insert(rel).second) out.push_back(rel);
    }
  };
  if (!paths::project().empty()) scan(paths::projectFile("ui"), "ui/");
  scan(paths::data("ui"), "ui/");
  std::sort(out.begin(), out.end());
  return out;
}

// ---- game-module handlers die with their module: a do-nothing update hook registered in the module's name holds a
// sentinel; when the engine drops the module's hooks (hot reload), the sentinel's destructor drops its handlers --------
struct ModuleSentinel {
  u64 epoch;
  ~ModuleSentinel() {
    u64 ep = epoch;
    std::erase_if(S().handlers, [ep](const Handler& h) { return h.epoch == ep; });
  }
};
static std::weak_ptr<ModuleSentinel> g_sentinel;
static u64 g_epoch = 0;
static u64 moduleEpoch() {
  if (currentModule() == 0) return 0;
  if (auto s = g_sentinel.lock()) return s->epoch;
  auto s = std::make_shared<ModuleSentinel>();
  s->epoch = ++g_epoch;
  g_sentinel = s;
  engine().addUpdateHook([s](double) {});   // tagged with the current (game) module
  return s->epoch;
}

// ---- start-up / shutdown ----------------------------------------------------------------------------------------------
static SystemIf* g_system = nullptr;
static FileIf* g_files = nullptr;
static ActionInstancer* g_instancer = nullptr;

static void loadFonts() {
  int n = 0;
  for (const std::string& dir : {paths::asset("fonts"), paths::project().empty() ? std::string() : paths::projectFile("assets/fonts"),
                                 paths::project().empty() ? std::string() : paths::projectFile("ui/fonts")}) {
    if (dir.empty()) continue;
    for (auto& f : listDir(dir)) {
      if (!(f.ends_with(".ttf") || f.ends_with(".otf"))) continue;
      bool fallback = f.find("Mono") != std::string::npos || f.find("Fallback") != std::string::npos;   // extra glyphs
      if (Rml::LoadFontFace(dir + "/" + f, fallback)) n++;
    }
  }
  n += kosmos::text::loadSystemFallbackFonts();   // (parity1) CJK, Arabic, Hebrew, Indic, Thai... from the system's fonts
  KLOG("ui: %d font face(s)", n);
}

static void shutdownUi() {
  State& st = S();
  if (!st.ready) return;
  for (auto& d : st.docs) d->el = nullptr;
  st.docs.clear();
  for (auto& s : st.surfaces)
    if (s->ctx) Rml::RemoveContext(s->ctx->GetName()), s->ctx = nullptr;
  Rml::Shutdown();
  releaseRenderResources();
  st.surfaces.clear();   // the renderers outlive RmlUi (it releases its textures and geometry through them)
  st.ready = false;
  delete g_instancer;
  delete g_files;
  delete g_system;
}

static void initRmlUi() {
  g_system = new SystemIf();
  g_files = new FileIf();
  g_instancer = new ActionInstancer();
  Rml::SetSystemInterface(g_system);
  Rml::SetFontEngineInterface(kosmos::text::fontEngine());     // (parity1) HarfBuzz shaping + bidi runs (text.cpp)
  Rml::SetTextInputHandler(kosmos::text::imeHandler());       // (parity1) IME compositions into text fields
  Rml::SetFileInterface(g_files);
  if (!Rml::Initialise()) {
    KERR("ui: RmlUi did not start");
    return;
  }
  Rml::Factory::RegisterEventListenerInstancer(g_instancer);
  S().ready = true;
  loadFonts();
  S().lang = settings().value("language", std::string("en"));
  loadLanguage();
  loadModelDefaults();
}

void showDebugger(Rml::Context* ctx, bool on) {   // RmlUi's visual debugger (it needs a context to start)
  static bool started = false;
  if (!ctx) return;
  if (!started) started = Rml::Debugger::Initialise(ctx);
  else Rml::Debugger::SetContext(ctx);
  Rml::Debugger::SetVisible(on);
}

}  // namespace uii

using namespace uii;

// ---- the API ----------------------------------------------------------------------------------------------------------
namespace ui {

int open(const std::string& doc, int player) {
  if (!S().ready || doc.empty()) return 0;
  if (player < 0) {
    S().everyPlayerDocs.insert(doc);
    int first = 0, n = std::max(1, (int)engine().players.size());
    for (int p = 0; p < n; p++) {
      int h = open(doc, p);
      for (auto& d : S().docs) if (d->id == h) d->everyPlayer = true;
      if (!first) first = h;
    }
    return first;
  }
  Surface* s = playerSurface(player, true);
  if (!s) return 0;
  for (auto& d : S().docs)   // already loaded (by code, or a UIDocument's): show it on top
    if (d->surf == s && d->path == doc && d->el) {
      if (componentOf(d.get())) setWanted(d.get(), true);
      else showDoc(d.get(), true);
      return d->id;
    }
  std::erase_if(S().docs, [&](auto& d) { return d->surf == s && d->path == doc && !d->entity && !d->el && !d->dead; });   // an old failed load
  Doc* d = loadDoc(s, doc, 0);
  if (!d || !d->el) return 0;
  showDoc(d, true);
  return d->id;
}

void close(const std::string& doc, int player) {
  bool all = doc.empty() || doc == "*";
  if (player < 0 && !all) S().everyPlayerDocs.erase(doc);
  if (player < 0 && all) S().everyPlayerDocs.clear();
  std::vector<Doc*> hit;
  for (auto& d : S().docs)
    if (!d->dead && d->surf && d->surf->kind == SurfaceKind::Player && (all ? !d->entity : d->path == doc) && (player < 0 || d->surf->player == player)) hit.push_back(d.get());
  for (Doc* d : hit) dismiss(d);
}

bool isOpen(const std::string& doc, int player) {
  for (auto& d : S().docs)
    if (d->path == doc && d->visible && d->surf && d->surf->kind == SurfaceKind::Player && d->surf->player == player) return true;
  return false;
}

void toggle(const std::string& doc, int player) {
  if (isOpen(doc, player)) close(doc, player);
  else open(doc, player);
}

void reload() {
  if (!S().ready) return;
  uiSoundsQuiet(0.4);
  S().reloading = true;   // (documents shown again here make no open/close sounds)
  Rml::Factory::ClearStyleSheetCache();
  Rml::Factory::ClearTemplateCache();
  std::vector<Doc*> list;
  for (auto& d : S().docs)
    if (!d->dead) list.push_back(d.get());
  for (Doc* d : list) {
    if (!d->surf || !d->surf->ctx) continue;
    bool vis = d->visible;
    // the focused element (or the one a menu above will give back) by id: the same control has it after the reload, so
    // switching the language on the Options screen leaves you on the language row (polishC)
    std::string fid;
    if (d->el) {
      Rml::Element* f = d->surf->ctx->GetFocusElement();
      if (!(f && f->GetOwnerDocument() == d->el)) f = d->savedFocus.get();
      if (f && f->GetOwnerDocument() == d->el && f != d->el) fid = f->GetId();
    }
    if (d->el) {
      d->el->Hide();
      d->el->Close();
    }
    d->el = nullptr;
    d->visible = false;
    d->error.clear();
    S().loading = d;
    prebind(d->surf, d->path);
    d->el = d->surf->ctx->LoadDocument(d->path);
    S().loading = nullptr;
    if (!d->el) {
      if (d->error.empty()) d->error = "could not load " + d->path;
      continue;
    }
    langAttributes(d->el);   // (parity1)
    d->capture = d->el->GetAttribute<Rml::String>("capture", "") == "true";
    d->pause = d->el->GetAttribute<Rml::String>("pause", "") == "true";
    d->el->Hide();
    attachController(d);
    if (vis) showDoc(d, true);
    if (!fid.empty()) d->restoreFocus = fid, d->restoreFrames = 4;
  }
  S().reloading = false;
  KLOG("ui: reloaded %d document(s)", (int)list.size());
}

void setVar(const std::string& path, const json& value, int player) {
  if (path.empty()) return;
  std::vector<std::string> parts;
  for (size_t a = 0;;) {
    size_t d = path.find('.', a);
    parts.push_back(path.substr(a, d == std::string::npos ? std::string::npos : d - a));
    if (d == std::string::npos) break;
    a = d + 1;
  }
  auto write = [&](json& root) {
    json* cur = &root;
    for (size_t i = 1; i < parts.size(); i++) {
      const std::string& k = parts[i];
      bool idx = !k.empty() && std::all_of(k.begin(), k.end(), ::isdigit);
      if (idx && cur->is_array()) {
        size_t n = std::stoul(k);
        if (n >= cur->size()) cur->get_ref<json::array_t&>().resize(n + 1);
        cur = &(*cur)[n];
      } else {
        if (!cur->is_object()) *cur = json::object();
        cur = &(*cur)[k];
      }
    }
    *cur = value;
  };
  const std::string& root = parts[0];
  if (player < 0) {
    write(S().globals[root]);
    for (auto& s : S().surfaces) {
      if (!s->alive) continue;
      bindVar(s.get(), root);
      write(s->vars[root]);
      applyVar(s.get(), root);
    }
    return;
  }
  Surface* s = playerSurface(player, true);
  if (!s) {   // no UI (a server): keep it in the model for when one appears
    write(S().globals[root]);
    return;
  }
  bindVar(s, root);
  write(s->vars[root]);
  applyVar(s, root);
}

json getVar(const std::string& path, int player) {
  Surface* s = playerSurface(player, false);
  const std::map<std::string, json>& m = s ? s->vars : S().globals;
  size_t dot = path.find('.');
  auto it = m.find(path.substr(0, dot));
  if (it == m.end()) return nullptr;
  if (dot == std::string::npos) return it->second;
  std::string ptr = "/" + path.substr(dot + 1);
  std::replace(ptr.begin(), ptr.end(), '.', '/');
  json::json_pointer jp(ptr);
  return it->second.contains(jp) ? it->second.at(jp) : json();
}

void onEvent(const std::string& action, EventFn fn) {
  Handler h;
  h.action = action;
  h.fn = std::move(fn);
  h.module = currentModule();
  h.epoch = moduleEpoch();
  S().handlers.push_back(std::move(h));
}

void emit(const Event& e) {
  Doc* d = nullptr;
  for (auto& x : S().docs)
    if (!x->dead && x->path == e.doc && x->surf && ((x->surf->kind == SurfaceKind::Player && x->surf->player == e.player) || e.player < 0)) d = x.get();
  dispatch(e, d);
}

std::string tr(const std::string& key, const json& args) {
  const std::string* s = lookup(key);
  std::string out = s ? *s : key;
  // {name} from an object, {0} {1} from an array; (parity1) plural/select/number forms (text.h)
  return kosmos::text::format(out, args.is_object() || args.is_array() ? args : json::object(), S().lang);
}

void setLanguage(const std::string& code) {
  if (code.empty()) return;
  S().lang = code;
  settings()["language"] = code;
  saveSettings();
  loadLanguage();
  for (auto& s : S().surfaces)
    if (s->alive) updateBuiltinVars(s.get()), s->handle.DirtyAllVariables();
  reload();   // static [[key]] text is translated when a document loads
  KLOG("ui: language %s", code.c_str());
}

const std::string& language() { return S().lang; }

std::vector<std::string> languages() {
  std::set<std::string> out;
  for (const std::string& dir : {paths::data("lang"), paths::project().empty() ? std::string() : paths::projectFile("data/lang")})
    if (!dir.empty())
      for (auto& f : listDir(dir))
        if (f.ends_with(".json")) out.insert(f.substr(0, f.size() - 5));
  return {out.begin(), out.end()};
}

bool capturing(int player) { return surfaceCaptures(playerSurface(player, false)); }

}  // namespace ui

void registerUi() {
  Engine& en = engine();
  if (!en.server) {
    initRmlUi();
    en.addInputHook(inputHook);
    en.addViewHook(viewHook);
    en.addViewHook(colourFilterHook);   // after the UI: the filter covers the scene and the player's UI
    en.addShutdownHook(shutdownUi);
    registerGlyphs();
    registerVideoElement();   // (polishA) <video> (video.cpp)
  }
  registerUiEditor();
  registerUiSounds();   // ui.sounds, ui.sound (ui_sounds.cpp)
  registerOptions();   // options.h: settings schema, Options screen, rebinding, pad wizard (ui_options.cpp)
  if (!en.server) registerShell();   // the default game shell, captions, notices (ui_shell.cpp)
}

}  // namespace kosmos
