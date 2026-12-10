// kit_interact.cpp: the interaction kit (kits.h §1). Each local player picks the best Interactable in front of them
// (a look cone, or the nearest in range for needLook = false) with a line-of-sight ray, sees a prompt with the key or
// pad button bound to its action (game UI document ui/interact.rml, the project's or the engine's data/ui/), and
// presses (or holds) the action. The interaction reaches the target as the event "interact" (C++, behaviours, Luau
// `function X:interact(user, args)`); pickups, containers and crafting stations also react by themselves.
#include <array>

#include "kit_internal.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

namespace {
struct PState {
  bool usingPad = false;         // player 1: the last thing touched was the gamepad (prompts show its buttons)
  u32 target = 0, holding = 0;
  float hold = 0;
  bool waitRelease = false;
  std::string reason;
  json last;                     // the prompt last sent to the UI
  double nextDocCheck = 0;
};
std::array<PState, 8> g_ps;
const char* PROMPT_DOC = "ui/interact.rml";

bool related(const Scene& sc, u32 a, u32 b) {   // a is b, or one is an ancestor of the other
  for (const Entity* e = sc.get(a); e; e = sc.get(e->parent))
    if (e->id == b) return true;
  for (const Entity* e = sc.get(b); e; e = sc.get(e->parent))
    if (e->id == a) return true;
  return false;
}

// nothing solid between the eye and the point but the target (or its parts) and the user
bool clearLine(Scene& sc, dvec3 eyeW, dvec3 toW, u32 user, u32 target) {
  if (!physics().ready() || !sc.playing) return true;
  dvec3 a = toFrame(sc, eyeW), b = toFrame(sc, toW);
  dvec3 d = b - a;
  double len = glm::length(d);
  if (len < 1e-4) return true;
  std::vector<RayHit> hits;
  physics().raycastAll(a, vec3(d / len), len, hits);
  for (auto& h : hits) {
    u32 u = (u32)h.user;
    if (u && (related(sc, u, user))) continue;
    if (u && related(sc, u, target)) return true;
    if (h.dist < len - 0.15) return false;
  }
  return true;
}

dvec3 focusOf(const Scene& sc, const Entity& e, const Interactable& it) {
  WorldXf xf = sc.world(&e);
  return xf.toWorld(dvec3(it.offset) * dvec3(e.scale));
}

u32 pick(Scene& sc, const PlayerView& pv, const std::vector<u32>& cands) {
  u32 best = 0;
  double bestScore = 1e30;
  for (u32 id : cands) {
    Entity* e = sc.get(id);
    Interactable* it = e ? e->get<Interactable>() : nullptr;
    if (!it || id == pv.entity || related(sc, id, pv.entity)) continue;
    if (Health* h = e->get<Health>(); h && h->dead) continue;
    dvec3 f = focusOf(sc, *e, *it);
    dvec3 d = f - pv.eye;
    double dist = glm::length(d);
    if (dist > it->range || dist < 1e-4) continue;
    double cosA = glm::dot(d / dist, pv.fwd), score;
    if (it->needLook) {
      double ang = std::acos(std::clamp(cosA, -1.0, 1.0)), allow = std::atan2(0.45, dist) + glm::radians(8.0);
      if (ang > allow) continue;
      score = ang / allow * 2 + dist / it->range * 0.5;
    } else {
      score = dist / it->range + (1 - cosA) * 0.3;
    }
    if (score >= bestScore) continue;
    if (!clearLine(sc, pv.eye, f, pv.entity, id)) continue;
    best = id;
    bestScore = score;
  }
  return best;
}

json hidden() { return json{{"show", false}, {"text", ""}, {"key", ""}, {"button", ""}, {"pad", false}, {"hold", false}, {"progress", 0}, {"blocked", false}, {"reason", ""}}; }
void sendPrompt(int player, const json& j) {
  PState& st = g_ps[player];
  if (st.last == j) return;
  st.last = j;
  ui::setVar("interact", j, player);
}
}  // namespace

namespace kit {
u32 interactTarget(int p) { return p >= 0 && p < (int)g_ps.size() ? g_ps[p].target : 0; }
float interactProgress(int p) {
  if (p < 0 || p >= (int)g_ps.size() || !g_ps[p].holding) return 0;
  Entity* e = engine().scene.get(g_ps[p].holding);
  Interactable* it = e ? e->get<Interactable>() : nullptr;
  return it && it->hold > 0 ? std::clamp(g_ps[p].hold / it->hold, 0.0f, 1.0f) : 0;
}

bool interact(Scene& sc, u32 user, u32 target, bool force, std::string* why) { return kiti::interactWith(sc, user, target, force, 1.2, why); }
}  // namespace kit

namespace kiti {
// slack: metres past the Interactable's range still in reach (the server adds more: it sees the player a moment late)
bool interactWith(Scene& sc, u32 user, u32 target, bool force, double slack, std::string* why) {
  using namespace kit;
  auto no = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  Entity* t = sc.get(target);
  if (!t) return no("no such target");
  Interactable* it = t->get<Interactable>();
  if (it && !force) {
    if (!it->enabled || !t->enabled) return no("disabled");
    if (engine().time - it->lastUsed < it->cooldown) return no("cooling down");
    if (Entity* u = sc.get(user)) {
      double reach = glm::distance(actorCenter(sc, *u), focusOf(sc, *t, *it));
      if (reach > it->range + slack) return no(strf("out of range (%.1f m)", reach));
    }
    if (!it->needs.empty() && items::count(sc, user, it->needs) <= 0)
      return no("needs " + (it->needs[0] == '#' ? it->needs.substr(1) : items::name(it->needs)));
  }
  int lp = localPlayerOf(user);
  if (!authority(sc, target)) {   // the server's object: it runs the interaction (and takes what it needs); screens open here
    if (it) it->lastUsed = engine().time;
    routeOp(sc, target, json{{"op", "interact"}, {"user", user}});
    if (t->get<CraftingStation>() && lp >= 0) items::openCrafting(lp, target);
    else if (t->get<Inventory>() && !t->get<Health>() && !t->get<ItemPickup>() && lp >= 0) items::openContainer(lp, target);
    return true;
  }
  if (it) {
    if (it->consume && !it->needs.empty()) items::take(sc, user, it->needs, 1);   // (a client's own items: asked of the server)
    it->uses++;
    it->lastUsed = engine().time;
  }
  send(sc, "interact", target, user, json{{"action", it ? it->action : std::string("interact")}, {"player", lp}});
  // built-in reactions
  t = sc.get(target);
  if (!t) return true;
  if (t->get<ItemPickup>()) items::pickUp(sc, user, target);
  else if (t->get<CraftingStation>() && lp >= 0) items::openCrafting(lp, target);
  else if (t->get<Inventory>() && !t->get<Health>() && lp >= 0) items::openContainer(lp, target);
  return true;
}

void interactFrame(Scene& sc, double dt) {
  Engine& en = engine();
  auto players = localPlayers();
  bool live = sc.playing && dt > 0;
  for (size_t i = 0; i < g_ps.size(); i++) {   // players that left / not playing: no prompt
    bool here = live && std::any_of(players.begin(), players.end(), [&](auto& p) { return p.index == (int)i; });
    if (!here && (g_ps[i].target || (g_ps[i].last.is_object() && g_ps[i].last.value("show", false)))) {
      g_ps[i] = PState{};
      if (i < en.players.size()) sendPrompt((int)i, hidden());
    }
  }
  if (!live) return;
  std::vector<u32> cands;
  for (auto& [id, e] : sc.entities())
    if (Interactable* it = e->get<Interactable>(); it && it->enabled && e->enabled) cands.push_back(id);
  const Input& in = en.input;
  for (auto& pv : players) {
    if (pv.index < 0 || pv.index >= (int)g_ps.size()) continue;
    PState& st = g_ps[pv.index];
    if (pv.pad < 0) {   // keyboard+mouse or its shared pad: whichever was used last
      int sp = in.sharedPad;
      if (sp >= 0 && sp < (int)in.pads.size()) {
        const Gamepad& gp = in.pads[sp];
        for (int b = 0; b < PAD_BUTTONS && !st.usingPad; b++) st.usingPad = gp.pressed(b);
        for (int a = 0; a < PAD_AXES && !st.usingPad; a++) st.usingPad = std::abs(gp.axis[a]) > 0.4f;
      }
      bool kb = glm::length(in.mouseDelta) > 2.0f;
      for (int k = 4; k < 512 && !kb; k++) kb = in.pressed(k);
      for (int m = 0; m < 8 && !kb; m++) kb = in.mousePressed(m);
      if (kb) st.usingPad = false;
    } else st.usingPad = true;
    if (en.time > st.nextDocCheck) {   // the prompt document (re-opened if something closed it)
      st.nextDocCheck = en.time + 1.0;
      if (!en.server && !ui::isOpen(PROMPT_DOC, pv.index)) {
        st.last = hidden();
        ui::setVar("interact", st.last, pv.index);   // (before it loads: its bindings never see nothing)
        ui::open(PROMPT_DOC, pv.index);
      }
    }
    Entity* self = sc.get(pv.entity);
    Health* h = self ? self->get<Health>() : nullptr;
    bool canAct = !(h && h->dead) && !ui::capturing(pv.index);
    st.target = canAct ? pick(sc, pv, cands) : 0;
    Entity* te = sc.get(st.target);
    Interactable* it = te ? te->get<Interactable>() : nullptr;
    if (!it) {
      st.holding = 0, st.hold = 0;
      sendPrompt(pv.index, hidden());
      continue;
    }
    bool blocked = !it->needs.empty() && items::count(sc, pv.entity, it->needs) <= 0;
    std::string reason = blocked ? "needs " + (it->needs[0] == '#' ? it->needs.substr(1) : items::name(it->needs)) : "";
    // input: press, or hold for it->hold seconds
    bool kbm = kbmFor(pv.pad);
    bool down = actions().down(it->action, en.input, pv.pad, kbm), pressed = actions().pressed(it->action, en.input, pv.pad, kbm);
    if (st.waitRelease && !down) st.waitRelease = false;
    if (!blocked && !st.waitRelease) {
      if (it->hold <= 0) {
        if (pressed) kit::interact(sc, pv.entity, st.target);
      } else {
        if (pressed || (down && st.holding != st.target)) st.holding = st.target, st.hold = 0;
        if (down && st.holding == st.target) st.hold += (float)dt;
        if (!down) st.holding = 0, st.hold = 0;
        if (st.holding && st.hold >= it->hold) {
          kit::interact(sc, pv.entity, st.target);
          st.holding = 0, st.hold = 0, st.waitRelease = true;
        }
      }
    }
    Entity* again = sc.get(st.target);   // (the interaction may have removed it: a pickup)
    if (!again || !again->get<Interactable>()) {
      sendPrompt(pv.index, hidden());
      continue;
    }
    json p = {{"show", true}, {"text", ui::tr(it->prompt)}, {"name", te->name}, {"key", bindingLabel(it->action, false)},
              {"button", bindingLabel(it->action, true)}, {"pad", st.usingPad}, {"hold", it->hold > 0},
              {"progress", (int)std::lround(kit::interactProgress(pv.index) * 100)}, {"blocked", blocked}, {"reason", reason}};
    sendPrompt(pv.index, p);
  }
}

void registerInteract() {
  ComponentType t{"Interactable", "Gameplay", "Something a player can use: a prompt with the bound key/button, press or hold, events to behaviours and scripts (\"interact\").", {}, [] { return std::make_unique<Interactable>(); }};
  t.fields = {KFIELD(Interactable, prompt, FieldType::String, 0, 0, "shown after the key: \"[E] Open\" (a localisation key works)"),
              KFIELD(Interactable, action, FieldType::String, 0, 0, "input action (data/input.json)"),
              KFIELD(Interactable, range, FieldType::Float, 0.2f, 50, "metres from the eye"),
              KFIELD(Interactable, hold, FieldType::Float, 0, 10, "seconds to hold (0 = press)"),
              KFIELD(Interactable, needLook, FieldType::Bool, 0, 0, "must be looked at (off: the nearest in range)"),
              KFIELD(Interactable, enabled, FieldType::Bool),
              KFIELD(Interactable, offset, FieldType::Vec3, -5, 5, "focus point (local)"),
              KFIELD(Interactable, needs, FieldType::String, 0, 0, "item id or #tag the user must carry"),
              KFIELD(Interactable, consume, FieldType::Bool, 0, 0, "use up one needed item"),
              KFIELD(Interactable, cooldown, FieldType::Float, 0, 30, "seconds between uses"),
              KFIELD(Interactable, uses, FieldType::Int, 0, 0, "times used")};
  registerComponentType(t);

  registerCommand("interact.target", "interact.target [player]: what a local player would interact with now", [](auto& a) {
    int p = a.size() > 1 ? std::atoi(a[1].c_str()) : 0;
    u32 t = kit::interactTarget(p);
    Entity* e = engine().scene.get(t);
    json r = {{"target", t}, {"name", e ? e->name : ""}, {"progress", kit::interactProgress(p)}};
    if (p >= 0 && p < (int)g_ps.size()) r["prompt"] = g_ps[p].last;
    return r;
  });
  registerCommand("interact.do", "interact.do <target> [user]: interact as if the user (default: player 1) pressed the action", [](auto& a) {
    if (a.size() < 2) return fail("interact.do <target> [user]");
    Entity* t = kit::entityArg(a[1]);
    Entity* u = kit::entityArg(a.size() > 2 ? a[2] : "player");
    if (!t) return fail("no such target");
    std::string why;
    bool ok = kit::interact(engine().scene, u ? u->id : 0, t->id, false, &why);
    return ok ? json{{"ok", true}} : fail(why);
  });
  registerCommand("interact.list", "interact.list: every Interactable (id, name, prompt, distance to player 1)", [](auto&) {
    Scene& sc = engine().scene;
    json r = json::array();
    Entity* p = sc.get(kit::playerEntity(0));
    for (auto& [id, e] : sc.entities())
      if (Interactable* it = e->get<Interactable>()) {
        json j = {{"id", id}, {"name", e->name}, {"prompt", it->prompt}, {"action", it->action}, {"enabled", it->enabled}, {"uses", it->uses}};
        if (p) j["distance"] = glm::distance(sc.world(p).pos, focusOf(sc, *e, *it));
        r.push_back(j);
      }
    return r;
  });
}
}  // namespace kiti

}  // namespace kosmos
