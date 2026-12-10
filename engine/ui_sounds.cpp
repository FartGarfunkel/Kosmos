// ui_sounds.cpp: sounds for the game UI, so menus feel alive with no work from a game.
//  - Kinds: move (the focus moves: keys, D-pad, stick), confirm (a button or row is pressed), change (a value steps
//    left/right, a checkbox, a slider), open / close (a menu that takes the input appears / goes), back, type (text),
//    deny (something refused).
//  - Which sound: data/ui/sounds.json (the engine's, the owner's synth: "synth:ship_ui_*"), a project's ui/sounds.json
//    overrides any kind; an element (or an ancestor) with sound-<kind>="synth:name" or "none" overrides it there.
//  - Played on the "ui" bus (Options > Audio > Menus); hovering with the mouse is silent; a burst of focus changes
//    (a menu choosing its first control, a reload) makes no sound.
//  - ui.sounds: the last sounds played (tests), ui.sound <kind>: play one.
#include <RmlUi/Core.h>
#include <SDL.h>

#include <deque>

#include "audio.h"
#include "ui_internal.h"

namespace kosmos::uii {

namespace {
json g_table;
i64 g_engineM = -1, g_projectM = -1;
std::deque<json> g_recent;
double g_quietUntil = 0;
std::unordered_map<std::string, double> g_last;

const json& table() {
  std::string ef = paths::data("ui/sounds.json"), pf = paths::project().empty() ? std::string() : paths::projectFile("ui/sounds.json");
  i64 em = fileMTime(ef), pm = pf.empty() ? 0 : fileMTime(pf);
  if (em != g_engineM || pm != g_projectM || g_table.is_null()) {   // (edits reload)
    g_engineM = em, g_projectM = pm;
    g_table = json::object();
    for (const std::string& f : {ef, pf}) {
      json j;
      if (!f.empty() && fileExists(f) && loadJson(f, j) && j.is_object())
        for (auto& [k, v] : j.items())
          if (k[0] != '_') g_table[k] = v;
    }
  }
  return g_table;
}

class SoundListener : public Rml::EventListener {
 public:
  void ProcessEvent(Rml::Event& e) override {
    Rml::Element* t = e.GetTargetElement();
    if (!t) return;
    switch (e.GetId()) {
      case Rml::EventId::Focus:
        if (t == t->GetOwnerDocument()) return;   // a document taking the focus (a menu opening: its own sound)
        if (nowSeconds() < g_quietUntil || mouseDriven()) return;
        uiSound("move", t);
        break;
      case Rml::EventId::Click:
        if (interactive(t)) uiSound("confirm", t);
        break;
      case Rml::EventId::Change:
        if (t->GetTagName() == "input" && (t->GetAttribute<Rml::String>("type", "") == "text" || t->GetAttribute<Rml::String>("type", "") == "password")) return;
        uiSound("change", t);
        break;
      case Rml::EventId::Textinput: uiSound("type", t); break;
      default: break;
    }
  }
  static bool mouseDriven() { return (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0; }   // (a click's focus: the click sounds)
  static bool interactive(Rml::Element* e) {   // a button or a control, not the background of a panel
    for (; e && e != e->GetOwnerDocument(); e = e->GetParentNode()) {
      const Rml::String& tag = e->GetTagName();
      if (tag == "button" || tag == "select" || (tag == "input" && e->GetAttribute<Rml::String>("type", "") != "text")) return true;
      if (e->HasAttribute("onclick") || e->HasAttribute("data-event-click") || e->HasAttribute("tabindex")) return true;
      if (e->IsClassSet("opt-row") || e->IsClassSet("bind-cell") || e->IsClassSet("tab") || e->IsClassSet("slot")) return true;
    }
    return false;
  }
};
SoundListener g_listener;
}  // namespace

// the sound of a kind for an element (its own sound-<kind> attribute, an ancestor's, else the table)
void uiSound(const std::string& kind, Rml::Element* el) {
  std::string clip;
  for (Rml::Element* e = el; e; e = e->GetParentNode())
    if (e->HasAttribute("sound-" + kind)) {
      clip = e->GetAttribute<Rml::String>("sound-" + kind, "");
      break;
    }
  if (clip.empty()) {
    const json& t = table();
    if (t.contains(kind) && t[kind].is_string()) clip = t[kind].get<std::string>();
  }
  if (clip.empty() || clip == "none") return;
  double now = nowSeconds();
  if (now - g_last[kind] < 0.045) return;   // (one per kind per frame or two: a held key repeats at a sane rate)
  g_last[kind] = now;
  float vol = 1;
  if (table().contains("volume") && table()["volume"].is_object()) vol = table()["volume"].value(kind, 1.0f);
  int h = audio::playUi(clip, vol);
  g_recent.push_back({{"kind", kind}, {"clip", clip}, {"played", h > 0}, {"frame", engine().frame}});
  while (g_recent.size() > 32) g_recent.pop_front();
}

void uiSoundsQuiet(double seconds) { g_quietUntil = std::max(g_quietUntil, nowSeconds() + seconds); }

void attachUiSounds(Surface* s) {
  if (!s || !s->ctx || !s->ctx->GetRootElement()) return;
  Rml::Element* root = s->ctx->GetRootElement();
  for (auto id : {Rml::EventId::Focus, Rml::EventId::Click, Rml::EventId::Change, Rml::EventId::Textinput}) root->AddEventListener(id, &g_listener, true);
}

void registerUiSounds() {
  registerCommand("ui.sounds", "ui.sounds: the game UI's last sounds (kind, clip) and the table (data/ui/sounds.json + the project's ui/sounds.json)", [](auto&) {
    json r = json::array();
    for (auto& x : g_recent) r.push_back(x);
    return json{{"recent", r}, {"table", table()}};
  });
  registerCommand("ui.sound", "ui.sound <move|confirm|change|open|close|back|type|deny>: play a UI sound", [](auto& a) {
    if (a.size() < 2) return json{{"error", "ui.sound <kind>"}};
    uiSound(a[1], nullptr);
    return g_recent.empty() ? json() : g_recent.back();
  });
}

}  // namespace kosmos::uii
