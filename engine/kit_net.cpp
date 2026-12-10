// kit_net.cpp: the gameplay kits in a network session. The server decides every entity's kit state: Health, Inventory,
// Equipment and Stats (net::serverOwned), the clients' own players included, so a client cannot give itself health or
// items (anti-cheat). Simulation stays with the entity's owner (Engine::simulates: AI, pickups' bodies, the player's
// movement); kit changes do not:
//  - On a client, every change to a networked entity's kit state becomes a request, the RPC "kits.op", to the server.
//    The server checks it (the acting entity must be the client's own; reach, damage and range limits; what a client may
//    ask at all: kits.h kit::allowClientOps) and runs it. The result comes back as field patches.
//  - The server's events about a client's player ("hurt", "died", "pickup", "used"...) are sent on to that client
//    ("kits.ev"), so its HUD, sounds and scripts hear them as before; damage numbers and hurt sounds go to everyone
//    ("kits.fx"); a push (knockback) moves the player on its own machine ("kits.push"); a respawn places it (net::place).
//  - A client's new player gets its kit components from the server: the project's player template, then what the
//    player's record kept ("kits" in the record; split-screen players have records of their own).
// Ops: damage, heal, kill, revive, effect, clearEffect, mod, unmod, give, remove, take, takeall, put, pickup, interact,
// explode, spawnPickup, use, equip, unequip, drop, move, split, sort, craft. Offline everything is local.
#include "audio.h"
#include "kit_internal.h"
#include "net.h"
#include "ui.h"
#include "worldstore.h"

namespace kosmos {
using namespace kiti;

namespace {
std::function<bool(int, const json&)> g_allow;
kit::ClientLimits g_limits;
bool g_fromNet = false;   // an event that came from the server: not sent on again
u64 g_refused = 0, g_requests = 0;

int ownerOf(Scene& sc, u32 entity) {
  Entity* e = sc.get(entity);
  NetObject* n = e ? e->get<NetObject>() : nullptr;
  return n ? n->owner : 0;
}
json vec(dvec3 v) { return json::array({v.x, v.y, v.z}); }
dvec3 vecOf(const json& j, dvec3 def = dvec3(0)) {
  return j.is_array() && j.size() == 3 && j[0].is_number() && j[1].is_number() && j[2].is_number()
             ? dvec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>())
             : def;
}
u32 idOf(const json& op, const char* k) { return op.contains(k) && op[k].is_number_unsigned() ? op[k].get<u32>() : 0; }
Inventory* invOn(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  return e ? e->get<Inventory>() : nullptr;
}
bool isPlayerEnt(const Entity& e) {
  const Script* s = e.get<Script>();
  return s && (s->behaviour == "Player" || s->behaviour == "Character");
}
// a container a player may open: an Inventory that is not someone (no Health, not a player)
bool isContainer(const Entity& e) { return e.get<Inventory>() && !e.get<Health>() && !isPlayerEnt(e); }
double between(Scene& sc, u32 a, u32 b) {
  Entity *ea = sc.get(a), *eb = sc.get(b);
  if (!ea || !eb) return 1e30;
  return glm::distance(kit::actorCenter(sc, *ea), kit::actorCenter(sc, *eb));
}

// server: may client `peer` ask for this? "" = yes, else why not
std::string refusal(Scene& sc, int peer, const json& op) {
  std::string kind = op.value("op", std::string());
  u32 t = idOf(op, "target");
  Entity* te = sc.get(t);
  auto mine = [&](u32 id) { return id && sc.get(id) && ownerOf(sc, id) == peer; };
  for (const char* k : {"source", "user", "collector", "to"})   // it acts only as its own entities
    if (u32 id = idOf(op, k); id && !mine(id)) return strf("acts as entity %u it does not own", id);
  if (g_allow && g_allow(peer, op)) return "";
  const kit::ClientLimits& L = g_limits;
  if (kind == "damage") {
    float amt = op.value("amount", 0.0f);
    u32 src = idOf(op, "source");
    if (!te) return "no target";
    if (!(amt >= 0 && amt <= L.maxDamage)) return strf("damage %.0f is over the limit (%.0f)", amt, L.maxDamage);
    if (!src) return mine(t) ? "" : "damage from nobody to someone else";   // (its own player: falls, drowning)
    if (src != t && between(sc, src, t) > L.reach) return strf("out of reach (%.0f m)", between(sc, src, t));
    return "";
  }
  if (kind == "kill") return mine(t) ? "" : "kills only its own player";
  if (kind == "explode") {
    u32 src = idOf(op, "source");
    if (!src) return "an explosion by nobody";
    Entity* se = sc.get(src);
    double reach = 64;
    if (glm::distance(kit::actorCenter(sc, *se), vecOf(op.value("pos", json()))) > reach) return "too far from it";
    if (op.value("radius", 4.0f) > 16 || op.value("damage", 0.0f) > L.maxDamage || op.value("dig", 0.0f) > 8 || op.value("impulse", 0.0f) > 60) return "too big";
    return "";
  }
  if (kind == "interact") {
    u32 user = idOf(op, "user");
    if (!te || !user) return "nothing to use";
    Interactable* it = te->get<Interactable>();
    double range = (it ? it->range : 2.5) + 1.2 + L.slack;
    if (Entity* ue = sc.get(user); ue && it) {
      dvec3 focus = sc.world(te).toWorld(dvec3(it->offset));
      if (glm::distance(kit::actorCenter(sc, *ue), focus) > range) return "out of range";
    } else if (between(sc, user, t) > range) return "out of range";
    return "";
  }
  if (kind == "pickup") {
    u32 who = idOf(op, "collector");
    if (!te || !te->get<ItemPickup>() || !who) return "no such item";
    Inventory* inv = invOn(sc, who);
    Interactable* it = te->get<Interactable>();
    double range = std::max(inv ? inv->pickupRadius : 1.6f, it ? it->range : 2.6f) + 1.2 + L.slack;
    return glm::distance(kit::actorCenter(sc, *sc.get(who)), sc.world(te).pos) > range ? "out of range" : "";
  }
  if (kind == "take" || kind == "takeall") {
    u32 to = idOf(op, "to");
    if (!te || !to || !isContainer(*te)) return "not a container";
    return between(sc, to, t) > 4.5 + L.slack ? "out of range" : "";
  }
  if (kind == "use" || kind == "equip" || kind == "unequip" || kind == "drop" || kind == "split" || kind == "sort" || kind == "craft" ||
      kind == "remove" || kind == "combat" || kind == "weapon") {
    return mine(t) ? "" : "not its own";
  }
  if (kind == "move") {
    if (!mine(t)) return "not its own";
    u32 to = idOf(op, "toEntity");
    if (to && to != t) {
      Entity* ce = sc.get(to);
      if (!ce || (!mine(to) && !isContainer(*ce))) return "not its own";
      if (!mine(to) && between(sc, t, to) > 4.5 + L.slack) return "out of range";
    }
    return "";
  }
  if (kind == "put") {
    u32 c = idOf(op, "container");
    Entity* ce = sc.get(c);
    if (!mine(t) || !ce || !isContainer(*ce)) return "not a container";
    return between(sc, t, c) > 4.5 + L.slack ? "out of range" : "";
  }
  return "'" + kind + "' is the server's (kit::allowClientOps)";
}
}  // namespace

namespace kit {
void allowClientOps(std::function<bool(int, const json&)> fn) { g_allow = std::move(fn); }
ClientLimits& clientLimits() { return g_limits; }
}  // namespace kit

namespace kiti {
bool ownsHere(Scene& sc, u32 entity) {
  if (!net::inSession()) return true;
  Entity* e = sc.get(entity);
  if (!e) return true;
  Engine& en = engine();
  return !en.simulates || en.simulates(*e);
}
bool authority(Scene& sc, u32 entity) {
  if (!net::inSession() || net::role() != NetRole::Client) return true;   // offline, or the server: everything
  Entity* e = sc.get(entity);
  return e && !e->get<NetObject>();   // a client: only what exists on this machine alone
}
// a client sends an op on a networked entity to the server (true), or false: it runs here (the caller goes on)
bool routeOp(Scene& sc, u32 target, const json& op) {
  if (!net::inSession() || net::role() != NetRole::Client) return false;
  if (target && authority(sc, target)) return false;
  for (const char* k : {"source", "user", "collector", "to"})   // acting as someone else's entity (an NPC's blow seen here):
    if (u32 id = idOf(op, k); id && ownerOf(sc, id) != (int)net::localPeer()) return true;   // the server does its own
  json o = op;
  if (target) o["target"] = target;
  net::rpc(0, "kits.op", o);
  g_requests++;
  return true;
}
// ops that only the server may run (spawning pickups, explosions that hurt many): a client sends them there
bool toServer(const json& op) {
  if (!net::inSession() || net::role() != NetRole::Client) return false;
  net::rpc(0, "kits.op", op);
  g_requests++;
  return true;
}
json damageOp(const DamageInfo& d) {
  json o = {{"op", "damage"}, {"amount", d.amount}, {"type", d.type}, {"source", d.source}, {"zone", d.zone}, {"knockback", d.knockback},
            {"pierce", d.pierce}, {"ignoreArmour", d.ignoreArmour}, {"ignoreInvuln", d.ignoreInvuln}};
  if (d.hasPoint) o["point"] = vec(d.point);
  if (glm::length(d.dir) > 0) o["dir"] = vec(dvec3(d.dir));
  return o;
}
bool invOp(Scene& sc, u32 entity, json op) {
  if (routeOp(sc, entity, op)) return true;
  op["target"] = entity;
  applyOp(sc, op, 0);
  return true;
}

void applyOp(Scene& sc, const json& op, int from) {
  std::string kind = op.value("op", std::string());
  u32 t = idOf(op, "target");
  Entity* te = sc.get(t);
  auto slotArg = [&](const char* k = "slot") { return op.value(k, -1); };
  if (kind == "damage" && te) {
    DamageInfo d;
    d.amount = op.value("amount", 0.0f);
    d.type = op.value("type", d.type);
    d.source = idOf(op, "source");
    d.zone = op.value("zone", std::string());
    d.knockback = std::clamp(op.value("knockback", 0.0f), 0.0f, 60.0f);
    d.pierce = op.value("pierce", 0.0f);
    d.ignoreArmour = op.value("ignoreArmour", false) && !from;   // (a client's blow goes through armour as it is)
    d.ignoreInvuln = op.value("ignoreInvuln", false) && !from;
    if (op.contains("point")) d.point = vecOf(op["point"]), d.hasPoint = true;
    if (op.contains("dir")) d.dir = vec3(vecOf(op["dir"]));
    kit::damage(sc, t, d);
  } else if (kind == "heal" && te) kit::heal(sc, t, op.value("amount", 0.0f), idOf(op, "source"));
  else if (kind == "kill" && te) kit::kill(sc, t, idOf(op, "source"), op.value("type", std::string("generic")));
  else if (kind == "revive" && te) kit::revive(sc, t, op.value("fraction", 1.0f));
  else if (kind == "effect" && te) stats::applyEffect(sc, t, op.value("id", std::string()), op.value("secs", 0.0f), op.value("level", 0), idOf(op, "source"));
  else if (kind == "clearEffect" && te) stats::clearEffect(sc, t, op.value("id", std::string()));
  else if (kind == "combat" && te) combatOp(sc, t, op);
  else if (kind == "weapon" && te) weaponOp(sc, t, op, from);
  else if (kind == "flag" && te) dialogue::setFlag(sc, t, op.value("name", std::string()), op.value("value", json()));
  else if (kind == "quest" && te) {   // (the server's own, or a game that allows it: kit::allowClientOps)
    std::string q = op.value("id", std::string()), what = op.value("what", std::string());
    if (what == "start") quests::start(sc, t, q);
    else if (what == "progress") quests::progress(sc, t, q, op.value("objective", std::string()), op.value("n", 1));
    else if (what == "advance") quests::advance(sc, t, q);
    else if (what == "complete") quests::complete(sc, t, q);
    else if (what == "fail") quests::fail(sc, t, q);
  }
  else if (kind == "mod" && te) {
    Modifier m;
    m.stat = op.value("stat", std::string());
    m.op = (ModOp)std::clamp(op.value("kind", 0), 0, 2);
    m.value = op.value("value", 0.0f);
    m.source = op.value("source", std::string());
    m.secs = op.value("secs", -1.0f);
    stats::addModifier(sc, t, m);
  } else if (kind == "unmod" && te) stats::removeModifiers(sc, t, op.value("source", std::string()), op.value("stat", std::string()));
  else if (kind == "give" && te) {
    ItemStack s = ItemStack::fromJson(op.value("stack", json()));
    if (!s.empty()) items::give(sc, t, s.id, s.n, true);
  } else if (kind == "remove" && te) items::take(sc, t, op.value("want", std::string()), op.value("n", 1));
  else if ((kind == "take" || kind == "takeall") && te) {   // out of a container (a chest) into someone's inventory
    Inventory* inv = te->get<Inventory>();
    Inventory* to = invOn(sc, idOf(op, "to"));
    if (!inv || !to) return;
    if (kind == "takeall") items::transferAll(*inv, *to);
    else items::transfer(*inv, slotArg(), *to);
  } else if (kind == "put" && te) {   // the player's slot into a container
    Inventory *inv = te->get<Inventory>(), *c = invOn(sc, idOf(op, "container"));
    if (inv && c) items::transfer(*inv, slotArg(), *c);
  } else if (kind == "pickup" && te) items::pickUp(sc, idOf(op, "collector"), t);
  else if (kind == "interact" && te) {
    u32 user = idOf(op, "user");
    std::string why;   // a client's: checked here as on its machine (enabled, cooldown, range with slack, needs; takes them)
    if (from && !interactWith(sc, user, t, false, 1.2 + g_limits.slack, &why)) KLOG("kits: peer %d could not use %s: %s", from, te->name.c_str(), why.c_str());
    if (!from) kit::interact(sc, user, t, true);
  } else if (kind == "explode") {
    ExplodeOpts o;
    o.radius = op.value("radius", o.radius);
    o.damage = op.value("damage", o.damage);
    o.impulse = op.value("impulse", o.impulse);
    o.dig = op.value("dig", 0.0f);
    o.source = idOf(op, "source");
    o.type = op.value("type", o.type);
    kit::explode(sc, vecOf(op.value("pos", json())), o);
  } else if (kind == "spawnPickup" && net::role() != NetRole::Client) {
    ItemStack s = ItemStack::fromJson(op.value("stack", json()));
    items::spawnPickup(sc, s, vecOf(op.value("pos", json())), vec3(vecOf(op.value("vel", json()))));
  } else if (kind == "use" && te) items::use(sc, t, slotArg());
  else if (kind == "equip" && te) items::equip(sc, t, slotArg());
  else if (kind == "unequip" && te) items::unequip(sc, t, op.value("slotName", std::string()));
  else if (kind == "drop" && te) dropNow(sc, t, slotArg(), op.value("n", -1), vecOf(op.value("dir", json()), sc.world(te).rot * dvec3(0, 0, -1)));
  else if (kind == "move" && te) {
    Inventory* inv = te->get<Inventory>();
    Inventory* to = idOf(op, "toEntity") ? invOn(sc, idOf(op, "toEntity")) : inv;
    if (inv && to) items::move(*inv, op.value("from", -1), *to, op.value("to", -1), op.value("n", -1));
  } else if (kind == "split" && te) {
    if (Inventory* inv = te->get<Inventory>()) items::split(*inv, slotArg(), op.value("n", -1));
  } else if (kind == "sort" && te) {
    if (Inventory* inv = te->get<Inventory>()) items::sort(*inv);
  } else if (kind == "craft" && te) {
    std::string why;
    if (!crafting::craft(sc, t, op.value("recipe", std::string()), std::clamp(op.value("times", 1), 1, 999), &why) && from)
      net::rpc(from, "kits.msg", json{{"entity", t}, {"text", why}});   // (its crafting screen says why)
  }
}

void netForward(Scene& sc, const kit::Event& ev) {
  if (g_fromNet || net::role() != NetRole::Host || !net::inSession() || !ev.entity) return;
  int owner = ownerOf(sc, ev.entity);
  if (owner <= 0) return;
  if (ev.name == "landed" || ev.name == "waterEnter" || ev.name == "waterExit" || ev.name == "explosion") return;   // (from its own machine)
  json args = ev.args;
  if (ev.name == "revived")   // where it is back (a respawn moved it: net::place told its machine)
    if (Entity* e = sc.get(ev.entity)) args["_frame"] = e->parent;
  net::rpc(owner, "kits.ev", json{{"name", ev.name}, {"entity", ev.entity}, {"other", ev.other}, {"args", args}});
}
void fx(Scene& sc, dvec3 at, const std::string& text, vec4 color, const std::string& sound, float volume, float rise) {
  if (!text.empty()) kit::floatText(at + upAt(sc, at) * 0.3, text, color, 1.0f, rise);
  if (!sound.empty()) audio::playAt(sound, at, volume);
  if (net::role() == NetRole::Host && net::inSession())
    net::rpc(net::RPC_OTHERS, "kits.fx", json{{"pos", vec(at)}, {"text", text}, {"color", {color.r, color.g, color.b, color.a}}, {"sound", sound}, {"vol", volume}, {"rise", rise}});
}
void pushRemote(Scene& sc, Entity& e, dvec3 dv) {
  if (net::role() != NetRole::Host || !net::inSession()) return;
  int owner = ownerOf(sc, e.id);
  if (owner > 0 && !net::movesFromCommands(e)) net::rpc(owner, "kits.push", json{{"entity", e.id}, {"v", vec(dv)}});   // (commands: the server's state carries it)
}

void registerKitNet() {
  // the server decides these on every entity, the clients' players too (net_repl.cpp refuses clients' changes to them)
  for (const char* t : {"Health", "Inventory", "Equipment", "Stats", "QuestLog", "Combatant"}) {
    net::playerSpawnable().push_back(t);
    net::serverOwned().push_back(t);
  }
  RpcOptions o;
  o.from = RpcFrom::AnyPeer;   // clients ask (checked below)
  o.perSecond = 90;   // (an automatic gun's shots are ops too)
  net::rpcRegister("kits.op", [](const NetCall& c) {
    Scene& sc = engine().scene;
    if (net::role() == NetRole::Client) return;   // (only the server runs requests)
    if (c.from != 0) {
      if (!c.args.is_object()) return;
      if (std::string why = refusal(sc, c.from, c.args); !why.empty()) {
        g_refused++;
        KWARN("kits: peer %d asked for '%s' on %u: refused (%s)", c.from, c.args.value("op", std::string()).c_str(), idOf(c.args, "target"), why.c_str());
        return;
      }
    }
    applyOp(sc, c.args, c.from);
  }, o);
  RpcOptions srv;   // server -> client
  net::rpcRegister("kits.ev", [](const NetCall& c) {   // an event about our player, from the server
    Scene& sc = engine().scene;
    std::string name = c.args.value("name", std::string());
    u32 id = idOf(c.args, "entity");
    json args = c.args.value("args", json::object());
    Entity* e = sc.get(id);
    if (!e || name.empty()) return;
    if (Character* ch = engine().character(id, false)) {   // its body here does what the server's did
      if (name == "died") ch->setVelocity(vec3(0)), ch->setEnabled(false);
      if (name == "revived") ch->setEnabled(true);
    }
    args.erase("_frame");
    g_fromNet = true;
    kit::send(sc, name, id, idOf(c.args, "other"), args);
    g_fromNet = false;
  }, srv);
  RpcOptions un;
  un.reliable = false;
  net::rpcRegister("kits.fx", [](const NetCall& c) {   // damage numbers and hurt sounds, seen and heard everywhere
    if (net::role() != NetRole::Client) return;
    dvec3 at = vecOf(c.args.value("pos", json()));
    json col = c.args.value("color", json::array({1, 1, 1, 1}));
    vec4 cl(1);
    if (col.is_array() && col.size() == 4)
      for (int i = 0; i < 4; i++) cl[i] = col[(size_t)i].get<float>();
    std::string text = c.args.value("text", std::string()), sound = c.args.value("sound", std::string());
    Scene& sc = engine().scene;
    if (!text.empty()) kit::floatText(at + upAt(sc, at) * 0.3, text, cl, 1.0f, c.args.value("rise", 0.8f));
    if (!sound.empty()) audio::playAt(sound, at, c.args.value("vol", 0.9f));
  }, un);
  net::rpcRegister("kits.push", [](const NetCall& c) {   // knockback on our own player (we move it)
    Scene& sc = engine().scene;
    Entity* e = sc.get(idOf(c.args, "entity"));
    Character* ch = e ? engine().character(e->id, false) : nullptr;
    if (!ch) return;
    vec3 df = vec3(glm::inverse(frameXf(sc).rot) * vecOf(c.args.value("v", json())));
    ch->setVelocity(ch->velocity() + df);
  }, srv);
  net::rpcRegister("kits.msg", [](const NetCall& c) {   // why the server would not do what we asked (crafting)
    int lp = kit::localPlayerOf(idOf(c.args, "entity"));
    if (lp >= 0) ui::setVar("crafting.message", c.args.value("text", std::string()), lp);
  }, srv);

  // a client's new player: the server's own template, then what its record kept
  net::onPlayerArrive("kits", [](int peer, int local, Entity& e, const json& rec, bool resumed) {
    if (resumed) return;   // (a kept player has its own)
    Scene& sc = engine().scene;
    applyPlayerTemplate(sc, e);
    if (rec.is_object() && rec.contains("kits") && rec["kits"].is_object())
      for (auto& [type, cj] : rec["kits"].items())
        if (net::isServerOwned(type) && cj.is_object()) applyComponentJson(sc, e, type, cj, true);
    if (Health* h = e.get<Health>(); h && h->dead && h->respawnTime <= 0) h->dead = false, h->current = std::max(1.0f, h->max * 0.5f);   // (no way back otherwise)
    if (Entity* again = sc.get(e.id)) equipmentStats(sc, *again);
    KLOG("kits: peer %d's player %d (%u) has its kits from the server%s", peer, local + 1, e.id, rec.is_object() && rec.contains("kits") ? " (and its record)" : "");
  });
  players::addHook("kits", [](const Entity& e, json& rec) {   // what the server keeps of a player's kits
    if (net::role() == NetRole::Client) return;
    json k = json::object();
    for (const char* t : {"Health", "Inventory", "Equipment", "Stats", "QuestLog", "Combatant"})
      if (const Component* c = e.get(t)) k[t] = componentJson(*c);
    if (!k.empty()) rec["kits"] = k;
  }, [](Entity&, const json&) {});   // (read on the server, when the player arrives: onPlayerArrive above)

  registerCommand("kits.net", "kits.net: kit requests sent / refused (network sessions) and the client limits", [](auto&) {
    return json{{"requests", g_requests}, {"refused", g_refused}, {"maxDamage", g_limits.maxDamage}, {"reach", g_limits.reach}, {"slack", g_limits.slack}};
  });
}
}  // namespace kiti

}  // namespace kosmos
