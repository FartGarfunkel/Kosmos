// ui_shell.cpp: the default game shell every Kosmos game gets (ui.h: openShell, caption, notify, glyphs):
//  - screens in data/ui/shell/ (a project overrides any of them in projects/<p>/ui/shell/): title, pause, load/save
//    (save slots with thumbnails), multiplayer (name, host, join by address with the on-screen keyboard, LAN list,
//    join progress), credits (third_party/VERSIONS.md + NOTICES.md + the project's), options (ui_options.cpp);
//  - the overlay every player has while playing: captions / subtitles and notices (controllers connected...);
//  - quit to title (the world starts again from the project's start scene), leave for split-screen players 2-4;
//  - button glyphs: <glyph action="jump"/> and the data-rml transform 'jump' | glyph.
// Flows after DokuQuest's ui/title.cpp, worlds.cpp, multiplayer.cpp, menus.cpp and client/split.cpp (the owner's own),
// in Kosmos's own look (data/ui/shell/shell.rcss).
#include <SDL.h>

#include <algorithm>

#include "net.h"
#include "options.h"
#include "savegame.h"
#include "ui_internal.h"

namespace kosmos {
namespace uii {

struct Msg { std::string text, speaker; double until; };
struct ShellState {
  std::vector<Msg> captions[8], toasts[8];
  json shown[8];                 // the overlay model last pushed per player
  bool wantTitle = false;        // open the title once play has started (release builds, --title)
  int toTitle = 0;               // quit to title: 1 stopped, play again next frame
  std::vector<int> leaving;      // split-screen players leaving (done next frame: their UI is mid-event now)
  bool titleAsked = false;
  std::string loadMode[8];       // load.rml: "load" or "save"
  int saveIn = -1;               // a save waits for the menus to be gone from player 1's view (its thumbnail)
  std::string saveSlot;
  std::string deleteArm;         // a slot pressed "delete" once
  double deleteAt = 0;
  bool mpOpen[8] = {};
  json mpShown[8];
  std::string mpAddress = "127.0.0.1", mpError, mpPassword;
  bool mpJoining = false;
  double mpJoinAt = 0;
};
static ShellState& SH() {
  static ShellState s;
  return s;
}

static Engine& en() { return engine(); }

// ---- glyphs -----------------------------------------------------------------------------------------------------------
static bool usesPad(int player) {
  auto& pl = en().players;
  if (player >= 0 && player < (int)pl.size() && pl[player].pad >= 0) return true;
  return en().input.lastWasPad || S().lastInputPad;
}
static int padOf(int player) {
  auto& pl = en().players;
  return player >= 0 && player < (int)pl.size() ? pl[player].pad : -1;
}
static std::string esc(const std::string& s) {
  std::string o;
  for (char c : s) o += c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : std::string(1, c);
  return o;
}

std::string glyphRml(const std::string& action, int player, bool pad) {
  std::string bind;
  for (auto& b : actions().bound(action)) {
    bool isPad = b.rfind("pad:", 0) == 0 || b.rfind("axis:", 0) == 0;
    if (isPad == pad) {
      bind = b;
      break;
    }
  }
  if (bind.empty()) {   // nothing on this device: the other one's, else the action's name
    auto all = actions().bound(action);
    if (all.empty()) return "<span class=\"glyph key none\">" + esc(action) + "</span>";
    bind = all[0];
  }
  return bindRml(bind, en().input.padStyle(padOf(player)));
}

std::string bindRml(const std::string& bind, PadStyle st) {
  std::string sty = padStyleName(st);
  size_t c = bind.find(':');
  if (c == std::string::npos) return "<span class=\"glyph key\">" + esc(bind) + "</span>";
  std::string kind = bind.substr(0, c), name = bind.substr(c + 1);
  if (kind == "key") return "<span class=\"glyph key\">" + esc(name) + "</span>";
  if (kind == "mouse") return "<span class=\"glyph mouse\"><img src=\"glyph:mouse-" + name + "\"/></span>";
  if (kind == "pad") {
    int b = padButtonByName(name);
    if (b >= PAD_A && b <= PAD_Y) {
      static const char* ps[] = {"cross", "circle", "square", "triangle"};
      if (st == PadStyle::PlayStation) return std::string("<span class=\"glyph face ps ") + ps[b] + "\"><img src=\"glyph:" + ps[b] + "\"/></span>";
      static const char* pos[] = {"south", "east", "west", "north"};
      return "<span class=\"glyph face " + sty + " " + pos[b] + "\">" + esc(padButtonLabel(b, st)) + "</span>";
    }
    if (b >= PAD_UP && b <= PAD_RIGHT) {
      static const char* d[] = {"up", "down", "left", "right"};
      return std::string("<span class=\"glyph dpad\"><img src=\"glyph:dpad-") + d[b - PAD_UP] + "\"/></span>";
    }
    if (b == PAD_LS || b == PAD_RS) return std::string("<span class=\"glyph stick\">") + (st == PadStyle::PlayStation ? (b == PAD_LS ? "L3" : "R3") : (b == PAD_LS ? "LS" : "RS")) + "</span>";
    if (b == PAD_LB || b == PAD_RB) return "<span class=\"glyph shoulder\">" + esc(padButtonLabel(b, st)) + "</span>";
    return "<span class=\"glyph small\">" + esc(padButtonLabel(b, st)) + "</span>";
  }
  if (kind == "axis") {
    if (name == "LT" || name == "RT") return "<span class=\"glyph shoulder trigger\">" + esc(bindingLabel(bind, st)) + "</span>";
    if (name.size() >= 3) {
      std::string dir = name[1] == 'X' ? (name[2] == '+' ? "right" : "left") : (name[2] == '+' ? "down" : "up");
      return std::string("<span class=\"glyph stick\">") + name[0] + "<img src=\"glyph:arrow-" + dir + "\"/></span>";
    }
  }
  return "<span class=\"glyph key\">" + esc(bind) + "</span>";
}

class ElementGlyph : public Rml::Element {
 public:
  explicit ElementGlyph(const Rml::String& tag) : Rml::Element(tag) {}
 protected:
  void OnUpdate() override {
    std::string action = GetAttribute<Rml::String>("action", "");
    int player = 0;
    if (Doc* d = docOf(this)) player = std::max(0, docPlayer(d));
    std::string dev = GetAttribute<Rml::String>("device", "");
    bool pad = dev == "pad" ? true : dev == "keyboard" ? false : usesPad(player);
    std::string m = action.empty() ? "" : glyphRml(action, player, pad);
    if (m != last_) {
      last_ = m;
      SetInnerRML(m);
    }
  }
 private:
  std::string last_;
};

void registerGlyphs() {
  static Rml::ElementInstancerGeneric<ElementGlyph> inst;
  Rml::Factory::RegisterElementInstancer("glyph", &inst);
}

// ---- overlay: captions and notices ----------------------------------------------------------------------------------
static int nPlayers() { return std::max(1, (int)en().players.size()); }

static void pushOverlay() {
  double now = nowSeconds();
  bool subs = options::get("access.subtitles") != false;
  std::string size = options::get("access.captionSize").is_string() ? options::get("access.captionSize").get<std::string>() : "medium";
  float bg = options::get("access.captionBackground").is_number() ? options::get("access.captionBackground").get<float>() : 0.6f;
  for (int p = 0; p < nPlayers() && p < 8; p++) {
    std::erase_if(SH().captions[p], [now](auto& m) { return m.until < now; });
    std::erase_if(SH().toasts[p], [now](auto& m) { return m.until < now; });
    json caps = json::array(), toasts = json::array();
    if (subs)
      for (auto& m : SH().captions[p]) caps.push_back({{"text", m.text}, {"speaker", m.speaker}});
    for (auto& m : SH().toasts[p]) toasts.push_back({{"text", m.text}});
    json o = {{"captions", caps}, {"toasts", toasts}, {"size", size}, {"bg", strf("#000000%02x", (int)std::lround(std::clamp(bg, 0.0f, 1.0f) * 255))}};
    if (o != SH().shown[p]) {
      SH().shown[p] = o;
      ui::setVar("overlay", o, p);
    }
  }
}

static void takeNotices() {
  Input& in = en().input;
  for (auto& n : in.notices) {
    int owner = -1;
    for (auto& lp : en().players)
      if (n.pad >= 0 && lp.pad == n.pad) owner = lp.index;
    if (n.kind == '+') ui::notify(ui::tr("shell.pad_connected", json{{"name", n.name}}), 3, -1);
    else if (n.kind == '-') {
      ui::notify(owner > 0 ? ui::tr("shell.pad_lost_player", json{{"n", owner + 1}}) : ui::tr("shell.pad_removed", json{{"name", n.name}}), owner > 0 ? 6 : 3, -1);
      if (owner > 0 && en().playing() && !ui::capturing(owner)) ui::openShell("pause", owner);   // their game waits for them
    } else if (n.kind == '?') ui::notify(ui::tr("shell.pad_unknown", json{{"name", n.name}}), 6, -1);
  }
  in.notices.clear();
}

// ---- save slots ----------------------------------------------------------------------------------------------------
static std::string fmtPlay(double s) {
  int m = (int)(s / 60);
  return m >= 60 ? strf("%dh %02dm", m / 60, m % 60) : strf("%dm", m);
}
static json slotsModel(int player) {
  json list = json::array();
  bool save = SH().loadMode[player] == "save";
  if (save) list.push_back({{"slot", "+new"}, {"title", ui::tr("shell.new_save")}, {"when", ""}, {"thumb", ""}, {"play", ""}, {"auto", false}, {"isnew", true}});
  for (auto& s : saves::list()) {
    if (save && s.autosave) continue;   // (autosaves rotate by themselves)
    list.push_back({{"slot", s.slot}, {"title", s.title}, {"when", s.savedAt}, {"thumb", s.thumb}, {"play", fmtPlay(s.playSeconds)}, {"auto", s.autosave}, {"isnew", false}});
  }
  return {{"mode", save ? "save" : "load"}, {"list", list}, {"empty", list.empty()}, {"arm", SH().deleteArm}};
}
static void refreshSlots() {
  for (int p = 0; p < 8; p++)
    if (ui::isOpen("ui/shell/load.rml", p)) ui::setVar("saves", slotsModel(p), p);
}
static std::string newSlotName() {
  for (int i = 1; i < 1000; i++)
    if (!saves::exists(strf("slot-%d", i))) return strf("slot-%d", i);
  return "slot-x";
}

// ---- credits --------------------------------------------------------------------------------------------------------
static std::vector<std::string> mdCells(const std::string& line) {
  std::vector<std::string> out;
  size_t a = line.find('|');
  while (a != std::string::npos) {
    size_t b = line.find('|', a + 1);
    if (b == std::string::npos) break;
    std::string c = line.substr(a + 1, b - a - 1);
    c.erase(0, c.find_first_not_of(" "));
    c.erase(c.find_last_not_of(" ") + 1);
    std::erase(c, '`');
    std::erase(c, '*');
    out.push_back(c);
    a = b;
  }
  return out;
}
static json creditsModel() {
  json sections = json::array();
  Engine& e = en();
  // the game's own: project.json "credits" ([strings] or [{"title", "lines"}]) and projects/<p>/CREDITS.md
  json pc = e.project.value("credits", json());
  if (pc.is_array()) {
    json lines = json::array();
    for (auto& x : pc) {
      if (x.is_string()) lines.push_back(x);
      else if (x.is_object()) sections.push_back({{"title", x.value("title", "")}, {"lines", x.value("lines", json::array())}});
    }
    if (!lines.empty()) sections.insert(sections.begin(), json{{"title", e.project.value("name", paths::projectName())}, {"lines", lines}});
  }
  std::string md;
  if (!paths::project().empty() && readFile(paths::projectFile("CREDITS.md"), md)) {
    json cur = {{"title", e.project.value("name", paths::projectName())}, {"lines", json::array()}};
    size_t a = 0;
    while (a < md.size()) {
      size_t b = md.find('\n', a);
      std::string l = md.substr(a, b == std::string::npos ? std::string::npos : b - a);
      a = b == std::string::npos ? md.size() : b + 1;
      if (l.empty()) continue;
      if (l[0] == '#') {
        if (!cur["lines"].empty()) sections.push_back(cur);
        cur = {{"title", l.substr(l.find_first_not_of("# "))}, {"lines", json::array()}};
      } else cur["lines"].push_back(l);
    }
    if (!cur["lines"].empty()) sections.push_back(cur);
  }
  sections.push_back({{"title", ui::tr("shell.made_with")}, {"lines", {std::string("Kosmos ") + KOSMOS_VERSION}}});
  auto table = [&](const std::string& file, const std::string& title, auto row) {
    std::string t;
    if (!readFile(paths::root() + "/third_party/" + file, t) && !readFile(paths::root() + "/" + file, t)) return;
    json lines = json::array();
    size_t a = 0;
    int n = 0;
    while (a < t.size()) {
      size_t b = t.find('\n', a);
      std::string l = t.substr(a, b == std::string::npos ? std::string::npos : b - a);
      a = b == std::string::npos ? t.size() : b + 1;
      if (l.rfind("|", 0) != 0) {
        if (l.rfind("Fonts", 0) == 0) lines.push_back(l);
        continue;
      }
      auto c = mdCells(l);
      if (c.size() < 3 || c[0].find("---") != std::string::npos || n++ == 0) continue;   // (the header row)
      std::string r = row(c);
      if (!r.empty()) lines.push_back(r);
    }
    if (!lines.empty()) sections.push_back({{"title", title}, {"lines", lines}});
  };
  table("VERSIONS.md", ui::tr("shell.libraries"), [](const std::vector<std::string>& c) {
    std::string v = c[1].substr(0, c[1].find(" ("));
    return c[0] + "  " + v + "  ·  " + c[2].substr(0, c[2].find(" (")); });
  table("NOTICES.md", ui::tr("shell.ported"), [](const std::vector<std::string>& c) {
    return c.size() >= 4 ? c[1] + "  ·  " + c[2] + "  ·  " + c[3] : std::string(); });
  return {{"sections", sections}};
}

// ---- multiplayer (engine/net.h: HostOptions, JoinOptions, joinProgress, LAN games) -------------------------------------
static json mpModel() {
  json lan = json::array();
  for (auto& g : net::lanGames())
    lan.push_back({{"name", g.name}, {"address", g.address + ":" + std::to_string(g.port)}, {"players", g.players}, {"max", g.maxPlayers}, {"host", g.host},
                   {"dedicated", g.dedicated}, {"locked", g.password}, {"motd", g.motd}});
  NetRole r = net::role();
  JoinProgress jp = net::joinProgress();
  std::string status;
  int progress = 0;
  if (r == NetRole::Host) status = ui::tr("shell.hosting", json{{"n", (int)net::players().size()}, {"port", net::hostOptions().port}});
  else if (r == NetRole::Client) {
    progress = (int)std::lround(jp.fraction * 100);
    status = jp.stage >= 4 ? ui::tr("shell.joined", json{{"addr", SH().mpAddress}}) : jp.text;
  } else if (!SH().mpError.empty()) status = SH().mpError;
  return {{"name", settings().value("playerName", std::string("Player"))}, {"address", SH().mpAddress}, {"password", SH().mpPassword},
          {"role", r == NetRole::Host ? "host" : r == NetRole::Client ? "client" : "off"}, {"status", status}, {"progress", progress},
          {"joining", r == NetRole::Client && jp.stage < 4}, {"lan", lan}, {"lanEmpty", lan.empty()}, {"port", options::get("net.port")},
          {"failed", r == NetRole::Off && !SH().mpError.empty()}};
}

// ---- screens ------------------------------------------------------------------------------------------------------
static std::string shellPath(const std::string& screen) {
  if (screen == "pause") {
    std::string custom = en().project.value("shell", json::object()).value("pause", std::string());
    if (!custom.empty()) return custom;
  }
  if (screen == "save") return "ui/shell/load.rml";
  return "ui/shell/" + screen + ".rml";
}

static void titleModel(int player) {
  auto list = saves::list();
  json latest = nullptr;
  if (!list.empty()) latest = {{"title", list[0].title}, {"when", list[0].savedAt}, {"thumb", list[0].thumb}, {"slot", list[0].slot}};
  Engine& e = en();
  ui::setVar("shell", {{"game", e.project.value("name", paths::projectName())}, {"version", e.project.value("version", std::string(""))},
                       {"hasSave", !list.empty()}, {"latest", latest}, {"editor", e.mode == Mode::Editor}, {"release", e.release},
                       {"player", player}, {"canLeave", player > 0}, {"session", net::role() != NetRole::Off},
                       {"canSave", net::role() != NetRole::Client}, {"version_line", std::string("Kosmos ") + KOSMOS_VERSION}},
             player);
}

static void closeShellScreens(int player) {
  for (const char* s : {"title", "pause", "load", "multiplayer", "credits", "options", "padsetup", "calibrate", "achievements", "mods"})   // (parity2: achievements; polishC: mods)
    ui::close(shellPath(s), player);
}

static void leavePlayer(int p) {   // a split-screen player (2-4) leaves: their entity goes, the others close up
  Engine& e = en();
  if (p <= 0 || p >= (int)e.players.size()) return;
  closeShellScreens(p);
  for (int q = p; q < (int)e.players.size(); q++)   // their UIs are made again with the new numbers
    if (Surface* s = surfaceOfPlayer(q)) destroySurface(s);
  if (e.players[p].entity) e.scene.destroy(e.players[p].entity);
  e.players[p].view.destroy();
  e.players.erase(e.players.begin() + p);
  for (int q = p; q < (int)e.players.size(); q++) {
    e.players[q].index = q;
    if (Entity* ent = e.scene.get(e.players[q].entity))
      if (Script* sc = ent->get<Script>()) sc->props["local"] = q;
  }
  KLOG("shell: player %d left (%d local players)", p + 1, (int)e.players.size());
  ui::notify(ui::tr("shell.player_left", json{{"n", p + 1}}), 3, 0);
}

static void quitToTitle() {
  Engine& e = en();
  if (net::role() != NetRole::Off) net::leave("quit to title");
  if (e.mode == Mode::Editor) {   // the editor has no title: back to editing
    e.stop();
    return;
  }
  for (int p = (int)e.players.size() - 1; p > 0; p--) leavePlayer(p);
  e.stop();
  SH().toTitle = 1;
}

static void shellAction(const ui::Event& ev) {
  if (ev.args.empty()) return;
  const std::string& a = ev.args[0];
  int p = std::max(0, ev.player);
  std::string arg = ev.args.size() > 1 ? ev.args[1] : "";
  if (a == "open") ui::openShell(arg, p);
  else if (a == "newgame") {   // the world under the title is a fresh start already (quit to title restarts it)
    closeShellScreens(p);
  } else if (a == "continue") {
    auto list = saves::list();
    if (!list.empty() && saves::load(list[0].slot)) closeShellScreens(p);
  } else if (a == "load" && !arg.empty()) {
    if (saves::load(arg)) {
      for (int q = 0; q < nPlayers(); q++) closeShellScreens(q);
      ui::notify(ui::tr("shell.loaded"), 2, -1);
    } else ui::notify(ui::tr("shell.load_failed"), 3, p);
  } else if (a == "save" && !arg.empty()) {
    SH().saveSlot = arg == "+new" ? newSlotName() : arg;
    SH().saveIn = 3;   // after the menus are gone from player 1's view (the thumbnail)
    for (int q = 0; q < nPlayers(); q++) closeShellScreens(q);
  } else if (a == "delete" && !arg.empty() && arg != "+new") {
    if (SH().deleteArm == arg && nowSeconds() - SH().deleteAt < 3) {
      saves::remove(arg);
      SH().deleteArm.clear();
    } else SH().deleteArm = arg, SH().deleteAt = nowSeconds();
    refreshSlots();
  } else if (a == "leave") SH().leaving.push_back(p);   // (next frame: this event comes from that player's own UI)
  else if (a == "totitle") SH().titleAsked = true;
  else if (a == "host") {
    HostOptions o;
    o.port = options::get("net.port").is_number() ? options::get("net.port").get<int>() : NET_DEFAULT_PORT;
    o.upnp = options::get("net.upnp") == true;   // (net.cpp never asks the router in test runs: KOSMOS_NO_UPNP)
    o.maxPlayers = options::get("net.maxPlayers").is_number() ? options::get("net.maxPlayers").get<int>() : 16;
    o.password = SH().mpPassword;
    o.motd = options::get("net.motd").is_string() ? options::get("net.motd").get<std::string>() : "";
    bool ok = net::host(o);
    SH().mpError = ok ? "" : net::status().value("lastError", ui::tr("shell.host_failed"));
    if (ok) ui::notify(ui::tr("shell.hosting", json{{"n", 1}, {"port", net::hostOptions().port}}), 3, p);
  } else if (a == "join") {
    std::string addr = arg.empty() ? ui::getVar("mp.address", p).is_string() ? ui::getVar("mp.address", p).get<std::string>() : SH().mpAddress : arg;
    if (!addr.empty()) {
      SH().mpAddress = addr;
      JoinOptions o;
      o.address = addr;
      o.password = SH().mpPassword;
      SH().mpJoining = net::join(o);
      SH().mpJoinAt = nowSeconds();
      SH().mpError = SH().mpJoining ? "" : net::status().value("lastError", ui::tr("shell.join_failed"));
    }
  } else if (a == "disconnect") {
    net::leave("left");
    SH().mpJoining = false;
  }
}

}  // namespace uii

// ---- the ui:: API ---------------------------------------------------------------------------------------------------
namespace ui {
using namespace uii;

int openShell(const std::string& screen, int player) {
  if (!S().ready || !engine().playing()) return 0;
  if (screen == "save" || screen == "load") SH().loadMode[std::clamp(player, 0, 7)] = screen;
  return open(shellPath(screen), player);
}

void caption(const std::string& text, const std::string& speaker, float seconds, int player) {
  double until = nowSeconds() + std::max(0.5f, seconds);
  for (int p = 0; p < 8; p++)
    if (player < 0 || p == player) {
      auto& c = SH().captions[p];
      c.push_back({text, speaker, until});
      if (c.size() > 3) c.erase(c.begin());
    }
}
void notify(const std::string& text, float seconds, int player) {
  double until = nowSeconds() + std::max(0.5f, seconds);
  for (int p = 0; p < 8; p++)
    if (player < 0 || p == player) {
      auto& t = SH().toasts[p];
      t.push_back({text, "", until});
      if (t.size() > 4) t.erase(t.begin());
    }
  KLOG("ui: notice: %s", text.c_str());
}
std::string glyphText(const std::string& action, int player) {
  bool pad = uii::usesPad(player);
  for (auto& b : actions().bound(action)) {
    bool isPad = b.rfind("pad:", 0) == 0 || b.rfind("axis:", 0) == 0;
    if (isPad == pad) return bindingLabel(b, engine().input.padStyle(uii::padOf(player)));
  }
  auto all = actions().bound(action);
  return all.empty() ? action : bindingLabel(all[0], engine().input.padStyle(uii::padOf(player)));
}
std::string glyphMarkup(const std::string& action, int player) { return uii::glyphRml(action, player, uii::usesPad(player)); }

}  // namespace ui

namespace uii {

void shellFrame() {
  Engine& e = en();
  takeNotices();
  if (!SH().leaving.empty()) {
    auto l = std::move(SH().leaving);
    SH().leaving.clear();
    std::sort(l.rbegin(), l.rend());
    for (int p : l) leavePlayer(p);
  }
  if (SH().titleAsked) {
    SH().titleAsked = false;
    quitToTitle();
  }
  if (SH().toTitle == 1 && !e.playing()) {   // quit to title: play again from the start scene, at the title
    SH().toTitle = 2;
    return;
  }
  if (SH().toTitle == 2) {
    SH().toTitle = 0;
    e.play();
    e.input.setRelativeMouse(true);
    SH().wantTitle = true;
  }
  if (!e.playing()) return;
  if (!S().everyPlayerDocs.count("ui/shell/overlay.rml")) ui::open("ui/shell/overlay.rml", -1);
  if (SH().wantTitle) {
    SH().wantTitle = false;
    ui::openShell("title", 0);
  }
  if (SH().saveIn > 0 && --SH().saveIn == 0) {
    bool ok = saves::save(SH().saveSlot);
    ui::notify(ui::tr(ok ? "shell.saved" : "shell.save_failed"), 2, 0);
  }
  for (int p = 0; p < 8; p++)   // the multiplayer screen follows the session
    if (SH().mpOpen[p]) {
      json m = mpModel();
      // (polishC) what the player types stays as typed: pushing the saved name back raced the next key (an erase,
      // then the old name written into the box with the caret at its start: "PedP")
      for (const char* k : {"name", "address", "password"})
        if (SH().mpShown[p].is_object() && SH().mpShown[p].contains(k)) m[k] = SH().mpShown[p][k];
      if (m != SH().mpShown[p]) SH().mpShown[p] = m, ui::setVar("mp", m, p);
    }
  if (SH().mpJoining && net::role() == NetRole::Client && net::joinProgress().stage >= 4) {   // in: the menus go
    SH().mpJoining = false;
    for (int q = 0; q < nPlayers(); q++) closeShellScreens(q);
  }
  if (SH().mpJoining && net::role() == NetRole::Off) {   // refused, unreachable, timed out: say why
    SH().mpError = net::status().value("lastError", ui::tr("shell.join_failed"));
    SH().mpJoining = false;
  }
  pushOverlay();
}

void registerShell() {
  Engine& e = en();
  bool game = std::find(e.args.begin(), e.args.end(), "--game") != e.args.end();
  bool title = std::find(e.args.begin(), e.args.end(), "--title") != e.args.end() ||
               (std::find(e.args.begin(), e.args.end(), "--release") != e.args.end() && game);
  SH().wantTitle = title && e.project.value("shell", json::object()).value("title", true);
  auto showTitle = [](Doc* d) { titleModel(std::max(0, docPlayer(d))); };
  registerController("title", {nullptr, showTitle, nullptr});
  registerController("pause", {nullptr, showTitle, nullptr});
  registerController("load", {nullptr, [](Doc* d) {
                                int p = std::clamp(docPlayer(d), 0, 7);
                                if (SH().loadMode[p].empty()) SH().loadMode[p] = "load";
                                ui::setVar("saves", slotsModel(p), p);
                              },
                              [](Doc* d) { SH().loadMode[std::clamp(docPlayer(d), 0, 7)].clear(); }});
  registerController("credits", {nullptr, [](Doc* d) { ui::setVar("credits", creditsModel(), std::max(0, docPlayer(d))); }, nullptr});
  registerController("multiplayer", {nullptr, [](Doc* d) {
                                       int p = std::clamp(docPlayer(d), 0, 7);
                                       SH().mpOpen[p] = true;
                                       SH().mpShown[p] = mpModel();
                                       ui::setVar("mp", SH().mpShown[p], p);
                                     },
                                     [](Doc* d) { SH().mpOpen[std::clamp(docPlayer(d), 0, 7)] = false; }});
  ui::onEvent("shell", shellAction);
  ui::onEvent("var:mp", [](const ui::Event& ev) {   // the name and address boxes
    if (!ev.value.is_object()) return;
    if (json& shown = SH().mpShown[std::clamp(ev.player, 0, 7)]; shown.is_object())   // (polishC) the boxes as typed
      for (const char* k : {"name", "address", "password"})
        if (ev.value.contains(k)) shown[k] = ev.value[k];
    std::string addr = ev.value.value("address", std::string());
    if (!addr.empty()) SH().mpAddress = addr;
    SH().mpPassword = ev.value.value("password", std::string());
    std::string name = ev.value.value("name", std::string());
    if (!name.empty() && name != settings().value("playerName", std::string())) options::set("playerName", name);
  });
  registerCommand("shell.open", "shell.open <title|pause|options|load|save|multiplayer|credits|achievements> [player]: a screen of the game shell", [](auto& a) {
    if (a.size() < 2) return json{{"error", "shell.open <screen> [player]"}};
    int h = ui::openShell(a[1], a.size() > 2 ? std::stoi(a[2]) : 0);
    return h ? json{{"opened", shellPath(a[1])}, {"_deferFrames", 3}} : json{{"error", "could not open (is the game playing? see ui.list)"}};
  });
  registerCommand("shell.title", "quit to the title screen (the world starts again from the project's start scene)", [](auto&) {
    SH().titleAsked = true;
    return json{{"title", true}, {"_deferFrames", 6}};
  });
  registerCommand("ui.caption", "ui.caption <text> [speaker] [seconds] [player]: a caption / subtitle line", [](auto& a) {
    if (a.size() < 2) return json{{"error", "ui.caption <text> [speaker] [seconds] [player]"}};
    ui::caption(a[1], a.size() > 2 ? a[2] : "", a.size() > 3 ? (float)atof(a[3].c_str()) : 4, a.size() > 4 ? std::stoi(a[4]) : -1);
    return json{{"caption", a[1]}, {"_deferFrames", 2}};
  });
  registerCommand("ui.notify", "ui.notify <text> [seconds] [player]: a notice at the top right", [](auto& a) {
    if (a.size() < 2) return json{{"error", "ui.notify <text>"}};
    ui::notify(a[1], a.size() > 2 ? (float)atof(a[2].c_str()) : 3, a.size() > 3 ? std::stoi(a[3]) : -1);
    return json{{"notify", a[1]}, {"_deferFrames", 2}};
  });
  registerCommand("ui.glyph", "ui.glyph <action> [player]: an action's button as players see it (text and markup)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "ui.glyph <action> [player]"}};
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    return json{{"text", ui::glyphText(a[1], p)}, {"pad", glyphRml(a[1], p, true)}, {"keyboard", glyphRml(a[1], p, false)},
                {"labels", padStyleName(engine().input.padStyle(padOf(p)))}};
  });
}

}  // namespace uii
}  // namespace kosmos
