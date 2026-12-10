// kit_net.cpp: the gameplay kits in a network session. Every change is made by the machine that owns the entity it
// changes (Engine::simulates / NetObject.owner: the server owns everything but players, a client owns its players),
// so it replicates the normal way (field patches and component extras). A change aimed at an entity another machine
// owns (an NPC hitting a client's player, a client hitting an NPC, taking from a server-owned chest, picking up a
// server-owned item) travels as the RPC "kits.op": clients send it to the server, the server applies it or relays
// it to the owning client. Ops: damage, heal, kill, revive, effect, give, take, takeall, pickup, interact, explode,
// spawnPickup. Offline everything is local and nothing here runs.
#include "kit_internal.h"
#include "net.h"

namespace kosmos {
using namespace kiti;

namespace {
int ownerOf(Scene& sc, u32 entity) {
  Entity* e = sc.get(entity);
  NetObject* n = e ? e->get<NetObject>() : nullptr;
  return n ? n->owner : 0;
}
json vec(dvec3 v) { return json::array({v.x, v.y, v.z}); }
dvec3 vecOf(const json& j, dvec3 def = dvec3(0)) {
  return j.is_array() && j.size() == 3 ? dvec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>()) : def;
}

void apply(Scene& sc, const json& op, int from) {
  std::string kind = op.value("op", std::string());
  u32 t = op.value("target", 0u);
  Entity* te = sc.get(t);
  if (kind == "damage" && te) {
    DamageInfo d;
    d.amount = op.value("amount", 0.0f);
    d.type = op.value("type", d.type);
    d.source = op.value("source", 0u);
    d.zone = op.value("zone", std::string());
    d.knockback = op.value("knockback", 0.0f);
    d.pierce = op.value("pierce", 0.0f);
    d.ignoreArmour = op.value("ignoreArmour", false);
    d.ignoreInvuln = op.value("ignoreInvuln", false);
    if (op.contains("point")) d.point = vecOf(op["point"]), d.hasPoint = true;
    if (op.contains("dir")) d.dir = vec3(vecOf(op["dir"]));
    kit::damage(sc, t, d);
  } else if (kind == "heal" && te) kit::heal(sc, t, op.value("amount", 0.0f), op.value("source", 0u));
  else if (kind == "kill" && te) kit::kill(sc, t, op.value("source", 0u), op.value("type", std::string("generic")));
  else if (kind == "revive" && te) kit::revive(sc, t, op.value("fraction", 1.0f));
  else if (kind == "effect" && te) stats::applyEffect(sc, t, op.value("id", std::string()), op.value("secs", 0.0f), op.value("level", 0), op.value("source", 0u));
  else if (kind == "give" && te) {
    ItemStack s = ItemStack::fromJson(op.value("stack", json()));
    int n0 = s.n;
    Inventory* inv = te->get<Inventory>();
    int left = inv ? items::add(*inv, s) : s.n;
    if (left > 0) {   // no room: it drops where the target is
      ItemStack rest = s;
      rest.n = left;
      items::spawnPickup(sc, rest, kit::actorCenter(sc, *te) + upAt(sc, sc.world(te).pos) * 0.5);
    }
    if (n0 - left > 0) kit::send(sc, "pickup", t, 0, json{{"item", s.id}, {"n", n0 - left}});
  } else if ((kind == "take" || kind == "takeall") && te) {   // out of a container (a chest) into someone's inventory
    Inventory* inv = te->get<Inventory>();
    u32 to = op.value("to", 0u);
    if (!inv) return;
    std::vector<int> slots;
    if (kind == "takeall")
      for (int i = 0; i < (int)inv->slots.size(); i++) slots.push_back(i);
    else slots.push_back(op.value("slot", -1));
    for (int i : slots) {
      if (i < 0 || i >= (int)inv->slots.size() || inv->slots[i].empty()) continue;
      ItemStack s = inv->slots[i];
      inv->slots[i].clear();
      inv->changed();
      json g = {{"op", "give"}, {"target", to}, {"stack", s.toJson()}};
      if (!routeOp(sc, to, g)) apply(sc, g, 0);
    }
  } else if (kind == "pickup" && te) {
    ItemPickup* ip = te->get<ItemPickup>();
    u32 who = op.value("collector", 0u);
    if (!ip || !sc.get(who)) return;
    ItemStack s = ip->stack();
    sc.destroy(t);
    json g = {{"op", "give"}, {"target", who}, {"stack", s.toJson()}};
    if (!routeOp(sc, who, g)) apply(sc, g, 0);
  } else if (kind == "interact" && te) kit::interact(sc, op.value("user", 0u), t, true);   // (the asking machine checked needs and range)
  else if (kind == "explode") {
    ExplodeOpts o;
    o.radius = op.value("radius", o.radius);
    o.damage = op.value("damage", o.damage);
    o.impulse = op.value("impulse", o.impulse);
    o.dig = op.value("dig", 0.0f);
    o.source = op.value("source", 0u);
    o.type = op.value("type", o.type);
    kit::explode(sc, vecOf(op.value("pos", json())), o);
  } else if (kind == "spawnPickup" && net::role() != NetRole::Client) {
    ItemStack s = ItemStack::fromJson(op.value("stack", json()));
    items::spawnPickup(sc, s, vecOf(op.value("pos", json())), vec3(vecOf(op.value("vel", json()))));
  }
  (void)from;
}
}  // namespace

namespace kiti {
bool ownsHere(Scene& sc, u32 entity) {
  if (!net::inSession()) return true;
  Entity* e = sc.get(entity);
  if (!e) return true;
  Engine& en = engine();
  return !en.simulates || en.simulates(*e);
}
// send an op to the machine that owns `target` (true), or false when this machine owns it (the caller goes on)
bool routeOp(Scene& sc, u32 target, const json& op) {
  if (!net::inSession()) return false;
  if (target && ownsHere(sc, target)) return false;
  json o = op;
  if (target) o["target"] = target;
  int dest = net::role() == NetRole::Client ? 0 : ownerOf(sc, target);
  if (net::role() != NetRole::Client && dest == 0) return false;   // (the server owns it after all)
  net::rpc(dest, "kits.op", o);
  return true;
}
// ops that only the server may run (spawning pickups, explosions that hurt many): a client sends them there
bool toServer(const json& op) {
  if (!net::inSession() || net::role() != NetRole::Client) return false;
  net::rpc(0, "kits.op", op);
  return true;
}
json damageOp(const DamageInfo& d) {
  json o = {{"op", "damage"}, {"amount", d.amount}, {"type", d.type}, {"source", d.source}, {"zone", d.zone}, {"knockback", d.knockback},
            {"pierce", d.pierce}, {"ignoreArmour", d.ignoreArmour}, {"ignoreInvuln", d.ignoreInvuln}};
  if (d.hasPoint) o["point"] = vec(d.point);
  if (glm::length(d.dir) > 0) o["dir"] = vec(dvec3(d.dir));
  return o;
}
void registerKitNet() {
  // the kits' player template puts these on every player, the joining client's too (net::playerSpawnable)
  for (const char* t : {"Health", "Inventory", "Equipment", "Stats"}) net::playerSpawnable().push_back(t);
  RpcOptions o;
  o.from = RpcFrom::AnyPeer;   // clients ask (the server checks below that they act as their own players)
  o.perSecond = 60;
  net::rpcRegister("kits.op", [](const NetCall& c) {
    Scene& sc = engine().scene;
    json op = c.args;
    u32 t = op.value("target", 0u);
    if (net::role() != NetRole::Client && c.from != 0) {   // a client's request: it acts only as its own entities
      for (const char* k : {"source", "user", "collector", "to"})
        if (op.contains(k) && op[k].get<u32>() && ownerOf(sc, op[k].get<u32>()) != c.from) {
          KWARN("kits: peer %d asked for '%s' as entity %u it does not own (ignored)", c.from, op.value("op", std::string()).c_str(), op[k].get<u32>());
          return;
        }
      if (t && !ownsHere(sc, t)) {   // someone else's (another client's player): pass it on
        if (ownerOf(sc, t) != c.from) net::rpc(ownerOf(sc, t), "kits.op", op);
        return;
      }
    }
    if (t && !ownsHere(sc, t)) return;
    apply(sc, op, c.from);
  }, o);
}
}  // namespace kiti

}  // namespace kosmos
