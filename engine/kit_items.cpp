// kit_items.cpp: the items kit (kits.h §3): the item database (data/items/*.json, then projects/<p>/data/items/*.json,
// hot-reloaded), ItemStack, Inventory / Equipment / ItemPickup components, the inventory operations (ported from
// DokuQuest's inventory.cpp addToSlots/removeFrom and inv_ops.cpp slotClick/quickMove/sortGroup, without the block
// game's slot groups), item use, equipping (worn items' stats become Stats modifiers), world pickups, and the game UI
// binding: each local player's "inventory", an open "container" and the UI actions inv_* (see data/ui/container.rml).
#include <algorithm>
#include <array>

#include "audio.h"
#include <stb_image.h>
#include <stb_image_write.h>

#include <filesystem>

#include "kit_internal.h"
#include "worldstore.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

// ---- the database ---------------------------------------------------------------------------------------------------------
namespace {
std::vector<ItemDef>& defs() { static std::vector<ItemDef> v; return v; }
std::unordered_map<std::string, size_t>& index() { static std::unordered_map<std::string, size_t> m; return m; }
i64 g_stamp = 0;

ItemDef parseDef(const std::string& id, const json& j, const std::string& file) {
  ItemDef d;
  d.id = id;
  d.file = file;
  d.name = j.value("name", id);
  d.desc = j.value("desc", std::string());
  d.icon = j.value("icon", std::string());
  d.model = j.value("model", std::string());
  d.color = j.value("color", d.color);
  d.rarity = j.value("rarity", d.rarity);
  d.maxStack = std::max(1, j.value("stack", j.value("maxStack", 64)));
  d.weight = j.value("weight", 0.0f);
  if (j.contains("tags") && j["tags"].is_array())
    for (auto& t : j["tags"])
      if (t.is_string()) d.tags.push_back(t.get<std::string>());
  d.equip = j.value("equip", std::string());
  if (!d.equip.empty() && !j.contains("stack") && !j.contains("maxStack")) d.maxStack = 1;
  if (j.contains("stats") && j["stats"].is_object()) d.stats = j["stats"];
  if (j.contains("use")) d.use = j["use"];
  for (auto& [k, v] : j.items())
    if (k == "data" && v.is_object()) d.data.update(v);
    else if (k == "weapon" || k == "moveset" || k == "shield" || k == "actions") d.data[k] = v;   // (the combat kit's: kits.h §8)
  return d;
}
void loadItems() {
  auto files = dataFiles("items");
  g_stamp = filesStamp(files);
  defs().clear();
  index().clear();
  int bad = 0;
  for (auto& f : files) {
    json j;
    if (!loadJson(f, j)) {
      KWARN("items: could not read %s", f.c_str());
      bad++;
      continue;
    }
    const json& list = j.is_object() && j.contains("items") ? j["items"] : j;
    auto put = [&](const std::string& id, const json& v) {
      if (id.empty() || !v.is_object()) return;
      ItemDef d = parseDef(id, v, f);
      auto it = index().find(id);
      if (it != index().end()) defs()[it->second] = std::move(d);   // a later file (the project) replaces it
      else index()[id] = defs().size(), defs().push_back(std::move(d));
    };
    if (list.is_array())
      for (auto& v : list) put(v.value("id", std::string()), v);
    else if (list.is_object())
      for (auto& [k, v] : list.items()) put(v.value("id", k), v);
  }
  KLOG("items: %d item(s) from %d file(s)%s", (int)defs().size(), (int)files.size(), bad ? " (some failed: see above)" : "");
}
}  // namespace

bool ItemDef::hasTag(const std::string& t) const {
  std::string x = !t.empty() && t[0] == '#' ? t.substr(1) : t;
  return std::find(tags.begin(), tags.end(), x) != tags.end();
}
bool ItemStack::canMerge(const ItemStack& o) const {   // DokuQuest canMergeStacks: same item, no wear, same data, stackable
  return !empty() && !o.empty() && id == o.id && wear == 0 && o.wear == 0 && tag == o.tag && items::maxStack(id) > 1;
}
json ItemStack::toJson() const {
  if (empty()) return nullptr;
  json j = tag.is_object() ? tag : json::object();
  if (!tag.is_null() && !tag.is_object()) j["tag"] = tag;
  j["id"] = id;
  j["n"] = n;
  if (wear > 0) j["wear"] = wear;
  return j;
}
ItemStack ItemStack::fromJson(const json& j) {
  ItemStack s;
  if (!j.is_object() || !j.contains("id") || !j["id"].is_string()) return s;
  s.id = j["id"].get<std::string>();
  s.n = std::max(1, j.value("n", 1));
  s.wear = j.value("wear", 0.0f);
  for (auto& [k, v] : j.items())
    if (k != "id" && k != "n" && k != "wear") {
      if (s.tag.is_null()) s.tag = json::object();
      s.tag[k] = v;
    }
  return s;
}

namespace items {
const ItemDef* def(const std::string& id) {
  auto it = index().find(id);
  return it == index().end() ? nullptr : &defs()[it->second];
}
const std::vector<ItemDef>& all() { return defs(); }
bool matches(const std::string& want, const std::string& id) {
  if (want.empty()) return true;
  if (want[0] == '#') {
    const ItemDef* d = def(id);
    return d && d->hasTag(want);
  }
  return want == id;
}
int maxStack(const std::string& id) {
  const ItemDef* d = def(id);
  return d ? d->maxStack : 64;
}
std::string name(const std::string& id) {
  const ItemDef* d = def(id);
  return d ? d->name : id;
}
void reload() {
  loadItems();
  loadRecipes();
}
}  // namespace items

namespace kiti {
void itemsReloadIfChanged() {
  if (filesStamp(dataFiles("items")) != g_stamp) {
    loadItems();
    for (auto& [id, e] : engine().scene.entities())   // UIs show the new names
      if (Inventory* inv = e->get<Inventory>()) inv->changed();
  }
  recipesReloadIfChanged();
}
}  // namespace kiti

// ---- components --------------------------------------------------------------------------------------------------------------
static float stackWeight(const ItemStack& s) {
  const ItemDef* d = items::def(s.id);
  return d && !s.empty() ? d->weight * s.n : 0.0f;
}
float Inventory::weight() const {
  float w = 0;
  for (auto& s : slots) w += stackWeight(s);
  return w;
}
void Inventory::fit() {
  size = std::clamp(size, 0, 1000);
  if ((int)slots.size() != size) slots.resize(size);
}
void Inventory::save(json& j) const {
  json a = json::array();
  for (auto& s : slots) a.push_back(s.toJson());
  j["items"] = a;
  if (!crafting.empty()) j["crafting"] = crafting;
}
void Inventory::load(Scene&, const json& j) {
  if (j.contains("items") && j["items"].is_array()) {
    slots.clear();
    for (auto& x : j["items"]) slots.push_back(ItemStack::fromJson(x));
  }
  crafting = j.contains("crafting") && j["crafting"].is_array() ? j["crafting"] : json::array();
  fit();
  changed();
}
std::vector<std::string> Equipment::names() const {
  std::vector<std::string> ordered;   // in the written order
  std::string cur;
  for (char c : slotNames + " ") {
    if (c == ' ' || c == ',') {
      if (!cur.empty()) ordered.push_back(cur);
      cur.clear();
    } else cur += c;
  }
  return ordered;
}
void Equipment::save(json& j) const {
  json w = json::object();
  for (auto& [k, s] : worn)
    if (!s.empty()) w[k] = s.toJson();
  j["worn"] = w;
}
void Equipment::load(Scene&, const json& j) {
  worn.clear();
  if (j.contains("worn") && j["worn"].is_object())
    for (auto& [k, v] : j["worn"].items()) worn[k] = ItemStack::fromJson(v);
  rev++;
}

// ---- inventory operations ------------------------------------------------------------------------------------------------------
namespace items {
static int roomByWeight(const Inventory& inv, const std::string& id, int want, float alreadyLeaving = 0) {
  if (inv.maxWeight <= 0) return want;
  const ItemDef* d = def(id);
  if (!d || d->weight <= 0) return want;
  float free = inv.maxWeight - inv.weight() + alreadyLeaving;
  return std::clamp((int)std::floor(free / d->weight + 1e-4f), 0, want);
}
int add(Inventory& inv, ItemStack& s) {
  inv.fit();
  if (s.empty()) return 0;
  int allowed = roomByWeight(inv, s.id, s.n), held = s.n - allowed;
  s.n = allowed;
  int mx = maxStack(s.id);
  if (mx > 1)
    for (auto& t : inv.slots)
      if (!t.empty() && t.canMerge(s) && t.n < mx) {
        int k = std::min(mx - t.n, s.n);
        t.n += k;
        s.n -= k;
        if (!s.n) break;
      }
  for (auto& t : inv.slots) {
    if (!s.n) break;
    if (!t.empty()) continue;
    int k = std::min(mx, s.n);
    t = s;
    t.n = k;
    s.n -= k;
  }
  s.n += held;
  inv.changed();
  return s.n;
}
int remove(Inventory& inv, const std::string& want, int n) {
  for (int i = (int)inv.slots.size() - 1; i >= 0 && n > 0; i--) {   // from the back, like DokuQuest's removeFrom
    ItemStack& s = inv.slots[i];
    if (s.empty() || !matches(want, s.id)) continue;
    int k = std::min(n, s.n);
    s.n -= k;
    n -= k;
    if (!s.n) s.clear();
  }
  inv.changed();
  return n;
}
int count(const Inventory& inv, const std::string& want) {
  int n = 0;
  for (auto& s : inv.slots)
    if (!s.empty() && matches(want, s.id)) n += s.n;
  return n;
}
bool move(Inventory& from, int i, Inventory& to, int j, int n) {
  from.fit();
  to.fit();
  if (i < 0 || i >= (int)from.slots.size() || j < 0 || j >= (int)to.slots.size()) return false;
  if (&from == &to && i == j) return false;
  ItemStack& s = from.slots[i];
  ItemStack& t = to.slots[j];
  if (s.empty()) return false;
  bool other = &from != &to;
  int cnt = n < 0 ? s.n : std::min(n, s.n);
  if (t.empty()) {
    if (other) cnt = roomByWeight(to, s.id, cnt);
    if (cnt <= 0) return false;
    t = s;
    t.n = cnt;
    s.n -= cnt;
    if (s.n <= 0) s.clear();
  } else if (t.canMerge(s)) {
    int k = std::min(maxStack(t.id) - t.n, cnt);
    if (other) k = roomByWeight(to, s.id, k);
    if (k <= 0) return false;
    t.n += k;
    s.n -= k;
    if (s.n <= 0) s.clear();
  } else if (cnt == s.n) {   // a different item: swap (weights allowing)
    if (other && ((to.maxWeight > 0 && to.weight() - stackWeight(t) + stackWeight(s) > to.maxWeight + 1e-4f) ||
                  (from.maxWeight > 0 && from.weight() - stackWeight(s) + stackWeight(t) > from.maxWeight + 1e-4f)))
      return false;
    std::swap(s, t);
  } else return false;
  from.changed();
  to.changed();
  return true;
}
bool split(Inventory& inv, int i, int n) {
  inv.fit();
  if (i < 0 || i >= (int)inv.slots.size() || inv.slots[i].n < 2) return false;
  int k = n < 0 ? inv.slots[i].n / 2 : std::min(n, inv.slots[i].n - 1);
  if (k <= 0) return false;
  for (auto& t : inv.slots)
    if (t.empty()) {
      t = inv.slots[i];
      t.n = k;
      inv.slots[i].n -= k;
      inv.changed();
      return true;
    }
  return false;
}
int transfer(Inventory& from, int i, Inventory& to) {
  from.fit();
  if (i < 0 || i >= (int)from.slots.size() || from.slots[i].empty() || &from == &to) return 0;
  ItemStack mv = from.slots[i];
  int before = mv.n;
  int left = add(to, mv);
  from.slots[i].n = left;
  if (!left) from.slots[i].clear();
  from.changed();
  return before - left;
}
int transferAll(Inventory& from, Inventory& to) {
  int n = 0;
  for (int i = 0; i < (int)from.slots.size(); i++) n += transfer(from, i, to);
  return n;
}
bool sort(Inventory& inv) {   // DokuQuest sortGroup: join like with like, then by kind, id, count
  std::vector<ItemStack> in, out;
  for (auto& s : inv.slots)
    if (!s.empty()) in.push_back(s);
  for (auto& s : in) {
    for (auto& o : out) {
      if (s.n <= 0) break;
      if (!o.canMerge(s)) continue;
      int room = maxStack(o.id) - o.n;
      if (room > 0) {
        int k = std::min(room, s.n);
        o.n += k;
        s.n -= k;
      }
    }
    if (s.n > 0) out.push_back(s);
  }
  auto rank = [](const ItemStack& s) {
    const ItemDef* d = def(s.id);
    if (!d) return 9;
    if (!d->equip.empty()) return 0;
    if (!d->use.is_null()) return 1;
    return 2;
  };
  std::stable_sort(out.begin(), out.end(), [&](const ItemStack& x, const ItemStack& y) {
    int rx = rank(x), ry = rank(y);
    if (rx != ry) return rx < ry;
    if (x.id != y.id) return x.id < y.id;
    return x.n > y.n;
  });
  bool same = out.size() == in.size();
  out.resize(std::max(out.size(), inv.slots.size()));   // (empty stacks after the sorted ones)
  for (size_t i = 0; i < inv.slots.size(); i++) {
    if (out[i].id != inv.slots[i].id || out[i].n != inv.slots[i].n) same = false;
    inv.slots[i] = std::move(out[i]);
  }
  if (!same) inv.changed();
  return !same;
}
}  // namespace items

// ---- entities: give, take, use, equip, drop, pickups ------------------------------------------------------------------------
namespace {
struct UseH { std::string kind; items::UseFn fn; u64 epoch; };
std::vector<UseH>& useFns() { static std::vector<UseH> v; return v; }
std::unordered_map<u32, vec3>& pendingVel() { static std::unordered_map<u32, vec3> m; return m; }
Inventory* invOf(Scene& sc, u32 e) {
  Entity* x = sc.get(e);
  return x ? x->get<Inventory>() : nullptr;
}
}  // namespace

namespace kiti {
void equipmentStats(Scene& sc, Entity& e) {
  Equipment* eq = e.get<Equipment>();
  Stats* st = e.get<Stats>();
  bool any = false;
  if (eq)
    for (auto& [slot, s] : eq->worn)
      if (const ItemDef* d = items::def(s.id); d && !s.empty() && !d->stats.empty()) any = true;
  if (!st && !any) return;
  if (!st) st = sc.add<Stats>(&e);
  std::erase_if(st->mods, [](const Modifier& m) { return m.source.rfind("equip:", 0) == 0; });
  if (eq)
    for (auto& [slot, s] : eq->worn) {
      const ItemDef* d = items::def(s.id);
      if (!d || s.empty()) continue;
      for (auto& [stat, v] : d->stats.items()) {
        auto addMod = [&](ModOp op, float val) {
          Modifier m;
          m.stat = stat;
          m.op = op;
          m.value = val;
          m.source = "equip:" + d->name;
          st->mods.push_back(m);
        };
        if (v.is_number()) addMod(ModOp::Add, v.get<float>());
        else if (v.is_object()) {
          if (v.contains("add")) addMod(ModOp::Add, v["add"].get<float>());
          if (v.contains("pct")) addMod(ModOp::Percent, v["pct"].get<float>());
          if (v.contains("set")) addMod(ModOp::Override, v["set"].get<float>());
        }
      }
    }
  st->rev++;
}
}  // namespace kiti

namespace items {
int give(Scene& sc, u32 e, const std::string& id, int n, bool dropRest) {
  if (n <= 0 || id.empty()) return 0;
  if (routeOp(sc, e, json{{"op", "give"}, {"stack", ItemStack(id, n).toJson()}})) return n;
  if (!def(id)) KWARN("items: '%s' is not in the item database (given anyway)", id.c_str());
  Inventory* inv = invOf(sc, e);
  ItemStack s(id, n);
  int left = inv ? add(*inv, s) : n;
  if (left > 0 && dropRest && sc.get(e)) {
    ItemStack rest(id, left);
    Entity* x = sc.get(e);
    spawnPickup(sc, rest, kit::actorCenter(sc, *x) + kiti::upAt(sc, sc.world(x).pos) * 0.5);
  }
  if (n - left > 0) kit::send(sc, "pickup", e, 0, json{{"item", id}, {"n", n - left}});
  return n - left;
}
int take(Scene& sc, u32 e, const std::string& want, int n) {
  Inventory* inv = invOf(sc, e);
  if (!inv || n <= 0) return 0;
  if (routeOp(sc, e, json{{"op", "remove"}, {"want", want}, {"n", n}})) return std::min(n, count(*inv, want));   // (the server takes them)
  return n - remove(*inv, want, n);
}
int count(Scene& sc, u32 e, const std::string& want) {
  Inventory* inv = invOf(sc, e);
  return inv ? count(*inv, want) : 0;
}
void onUse(const std::string& kind, UseFn fn) { useFns().push_back({kind, std::move(fn), moduleEpoch()}); }

bool use(Scene& sc, u32 user, int slot) {
  Inventory* inv = invOf(sc, user);
  if (!inv || slot < 0 || slot >= (int)inv->slots.size() || inv->slots[slot].empty()) return false;
  ItemStack s = inv->slots[slot];
  const ItemDef* d = def(s.id);
  if (!d) return false;
  if (routeOp(sc, user, json{{"op", "use"}, {"slot", slot}})) return true;   // (a client's own items: the server uses them)
  if (!d->equip.empty() && !d->use.is_object()) return equip(sc, user, slot);
  if (!d->use.is_object()) return false;
  const json& u = d->use;
  bool ok = false;
  if (u.contains("heal")) ok |= kit::heal(sc, user, u["heal"].get<float>(), user) > 0;
  if (u.contains("effect")) ok |= stats::applyEffect(sc, user, u["effect"].get<std::string>(), u.value("secs", 0.0f), u.value("level", 0), user);
  if (u.contains("stat")) {
    Modifier m;
    m.stat = u["stat"].get<std::string>();
    m.op = u.contains("set") ? ModOp::Override : u.contains("pct") ? ModOp::Percent : ModOp::Add;
    m.value = u.value(u.contains("set") ? "set" : u.contains("pct") ? "pct" : "add", 0.0f);
    m.secs = u.value("secs", -1.0f);
    m.source = d->name;
    stats::addModifier(sc, user, m);
    ok = true;
  }
  if (u.contains("kind")) {
    std::string k = u["kind"].get<std::string>();
    std::vector<UseH> fs = useFns();
    for (auto& f : fs)
      if (f.kind == k) ok |= f.fn(sc, user, s, u);
  }
  if (u.contains("event")) {
    kit::send(sc, u["event"].get<std::string>(), user, user, json{{"item", s.id}, {"slot", slot}});
    ok = true;
  }
  if (!ok) return false;
  if ((inv = invOf(sc, user)) && u.value("consume", true) && slot < (int)inv->slots.size() && inv->slots[slot].id == s.id) {
    if (--inv->slots[slot].n <= 0) inv->slots[slot].clear();
    inv->changed();
  }
  if (Entity* e = sc.get(user)) audio::playAt(u.value("sound", std::string(u.contains("heal") ? "synth:heal" : "synth:drink")), kit::actorCenter(sc, *e), 0.8f);
  kit::send(sc, "used", user, 0, json{{"item", s.id}, {"slot", slot}});
  return true;
}
bool equip(Scene& sc, u32 ent, int slot) {
  Entity* e = sc.get(ent);
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  if (!inv || slot < 0 || slot >= (int)inv->slots.size() || inv->slots[slot].empty()) return false;
  const ItemDef* d = def(inv->slots[slot].id);
  if (!d || d->equip.empty()) return false;
  if (routeOp(sc, ent, json{{"op", "equip"}, {"slot", slot}})) return true;
  Equipment* eq = e->get<Equipment>();
  if (!eq) eq = sc.add<Equipment>(e);
  auto names = eq->names();
  if (std::find(names.begin(), names.end(), d->equip) == names.end()) return false;
  ItemStack one = inv->slots[slot];
  one.n = 1;
  ItemStack old = eq->worn[d->equip];
  if (--inv->slots[slot].n <= 0) inv->slots[slot].clear();
  if (!old.empty()) {
    if (inv->slots[slot].empty()) inv->slots[slot] = old;
    else if (add(*inv, old) > 0) spawnPickup(sc, old, kit::actorCenter(sc, *e));
  }
  eq->worn[d->equip] = one;
  eq->rev++;
  inv->changed();
  equipmentStats(sc, *e);
  audio::playAt("synth:equip", kit::actorCenter(sc, *e), 0.8f);
  kit::send(sc, "equipped", ent, 0, json{{"item", one.id}, {"slot", d->equip}});
  return true;
}
bool unequip(Scene& sc, u32 ent, const std::string& slotName) {
  Entity* e = sc.get(ent);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  if (!eq || !eq->worn.count(slotName) || eq->worn[slotName].empty()) return false;
  if (routeOp(sc, ent, json{{"op", "unequip"}, {"slotName", slotName}})) return true;
  Inventory* inv = e->get<Inventory>();
  ItemStack s = eq->worn[slotName];
  if (inv) {
    ItemStack t = s;
    if (add(*inv, t) > 0) return false;   // no room
  } else spawnPickup(sc, s, kit::actorCenter(sc, *e));
  eq->worn.erase(slotName);
  eq->rev++;
  if (inv) inv->changed();
  equipmentStats(sc, *e);
  kit::send(sc, "unequipped", ent, 0, json{{"item", s.id}, {"slot", slotName}});
  return true;
}
u32 spawnPickup(Scene& sc, const ItemStack& s, dvec3 w, vec3 vel) {
  if (s.empty()) return 0;
  if (toServer(json{{"op", "spawnPickup"}, {"stack", s.toJson()}, {"pos", vecJson(w)}, {"vel", vecJson(vel)}})) return 0;   // the server makes world items
  const ItemDef* d = def(s.id);
  Entity* p = sc.create(d ? d->name : s.id, sc.activeFrame);
  p->pos = toFrame(sc, w);
  ItemPickup* ip = sc.add<ItemPickup>(p);
  ip->item = s.id;
  ip->count = s.n;
  ip->wear = s.wear;
  ip->tag = s.tag;
  RigidBody* rb = sc.add<RigidBody>(p);
  float half = d && d->data.contains("size") ? d->data["size"].get<float>() : 0.14f;
  rb->size = vec3(half);
  rb->density = 300;
  rb->friction = 0.8f;
  std::string c = d ? d->color : "#9aa7b4";
  unsigned v = c.size() >= 7 ? (unsigned)std::strtoul(c.c_str() + 1, nullptr, 16) : 0x9aa7b4u;
  rb->color = vec3((v >> 16 & 255) / 255.0f, (v >> 8 & 255) / 255.0f, (v & 255) / 255.0f);
  Interactable* it = sc.add<Interactable>(p);
  it->prompt = s.n > 1 ? strf("Pick up %s (%d)", d ? d->name.c_str() : s.id.c_str(), s.n) : "Pick up " + (d ? d->name : s.id);
  it->range = 2.6f;
  if (glm::length(vel) > 0) pendingVel()[p->id] = vec3(glm::inverse(frameXf(sc).rot) * dvec3(vel));
  return p->id;
}
u32 drop(Scene& sc, u32 ent, int slot, int n) {
  Entity* e = sc.get(ent);
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  if (!inv || slot < 0 || slot >= (int)inv->slots.size() || inv->slots[slot].empty()) return 0;
  dvec3 fwd = sc.world(e).rot * dvec3(0, 0, -1);
  int lp = kit::localPlayerOf(ent);
  if (lp >= 0) fwd = engine().players[lp].cam.forward();
  if (routeOp(sc, ent, json{{"op", "drop"}, {"slot", slot}, {"n", n}, {"dir", vecJson(fwd)}})) return ent;   // (the server drops it: the pickup comes as a spawn)
  return kiti::dropNow(sc, ent, slot, n, fwd);
}
}  // namespace items
namespace kiti {
u32 dropNow(Scene& sc, u32 ent, int slot, int n, dvec3 fwd) {
  Entity* e = sc.get(ent);
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  if (!inv || slot < 0 || slot >= (int)inv->slots.size() || inv->slots[slot].empty()) return 0;
  ItemStack s = inv->slots[slot];
  s.n = n < 0 ? s.n : std::min(n, s.n);
  if (s.n <= 0) return 0;
  inv->slots[slot].n -= s.n;
  if (inv->slots[slot].n <= 0) inv->slots[slot].clear();
  inv->changed();
  dvec3 c = kit::actorCenter(sc, *e), up = kiti::upAt(sc, c);
  fwd = fwd - up * glm::dot(fwd, up);
  fwd = glm::length(fwd) > 1e-6 ? glm::normalize(fwd) : dvec3(1, 0, 0);
  u32 id = items::spawnPickup(sc, s, c + fwd * 0.8 + up * 0.3, vec3(fwd * 2.0 + up * 1.5));
  kit::send(sc, "dropped", ent, id, json{{"item", s.id}, {"n", s.n}});
  return id;
}
}  // namespace kiti
namespace items {
bool pickUp(Scene& sc, u32 collector, u32 pickup) {
  Entity* p = sc.get(pickup);
  ItemPickup* ip = p ? p->get<ItemPickup>() : nullptr;
  Inventory* inv = invOf(sc, collector);
  if (!ip || !inv) return false;
  if (!authority(sc, pickup)) {   // the server's item: ask for it (once a second while it is still there)
    static std::unordered_map<u32, double> asked;
    if (asked.size() > 256) asked.clear();
    double& t = asked[pickup];
    if (engine().time - t > 1.0) t = engine().time, routeOp(sc, pickup, json{{"op", "pickup"}, {"collector", collector}});
    return true;
  }
  if (!authority(sc, collector)) return false;   // (an item only this machine has cannot go into the server's inventory)
  ItemStack s = ip->stack();
  int before = s.n;
  int left = add(*inv, s);
  if (left == before) return false;
  if (Entity* c = sc.get(collector)) audio::playAt("synth:pickup_chime", kit::actorCenter(sc, *c), 0.7f);
  kit::send(sc, "pickup", collector, pickup, json{{"item", ip->item}, {"n", before - left}});
  if ((p = sc.get(pickup)) && (ip = p->get<ItemPickup>())) {
    if (left <= 0) sc.destroy(pickup);
    else {
      ip->count = left;
      if (Interactable* it = p->get<Interactable>()) it->prompt = strf("Pick up %s (%d)", name(ip->item).c_str(), left);
    }
  }
  return true;
}
}  // namespace items

// ---- item icons: an item with a model and no icon gets one rendered from the model (editor_assets.cpp's offscreen
// thumbnail renderer), cached as user()/cache/icons/<id>-<hash of the model and its date>.png, one a frame at most
bool thumbnailRender(const std::string& asset, const std::string& pngOut, int size);   // editor_assets.cpp
namespace {
std::unordered_map<std::string, std::string> g_icons;   // item -> icon file ("" while it is being made)
std::vector<std::string> g_iconQueue;
std::unordered_map<std::string, int> g_iconTries;
std::string iconCache(const ItemDef& d) {
  std::string m = d.model;
  std::string abs = fileExists(paths::projectFile(m)) ? paths::projectFile(m) : paths::root() + "/" + m;
  return paths::userFile(strf("cache/icons/%s-%016llx.png", players::keyFor(d.id).c_str(), (unsigned long long)hashCombine(hashString(abs), (u64)fileMTime(abs))));
}
}  // namespace
namespace items {
std::string icon(const std::string& id) {
  const ItemDef* d = def(id);
  if (!d) return "";
  if (!d->icon.empty() || d->model.empty() || engine().server) return d->icon;
  auto it = g_icons.find(id);
  if (it != g_icons.end()) return it->second;
  std::string f = iconCache(*d);
  if (fileExists(f)) return g_icons[id] = f;
  g_icons[id] = "";
  g_iconQueue.push_back(id);
  return "";
}
}  // namespace items
namespace kiti {
void iconsFrame() {   // one icon a frame (main thread, GL)
  static double next = 0;
  if (g_iconQueue.empty() || engine().time < next) return;
  std::string id = g_iconQueue.front();
  const ItemDef* d = items::def(id);
  if (!d) {
    g_iconQueue.erase(g_iconQueue.begin());
    return;
  }
  std::string f = iconCache(*d);
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(f).parent_path(), ec);
  if (thumbnailRender(d->model, f, 128)) {
    int w = 0, h = 0, n = 0;   // the thumbnail's backdrop (black) becomes transparent: an icon over any slot
    if (stbi_uc* px = stbi_load(f.c_str(), &w, &h, &n, 4)) {
      for (int i = 0; i < w * h; i++)
        if (px[i * 4] < 4 && px[i * 4 + 1] < 4 && px[i * 4 + 2] < 4) px[i * 4 + 3] = 0;
      stbi_write_png(f.c_str(), w, h, 4, px, w * 4);
      stbi_image_free(px);
    }
    g_icons[id] = f;
    g_iconQueue.erase(g_iconQueue.begin());
    for (auto& [eid, e] : engine().scene.entities())   // (inventory screens show it)
      if (Inventory* inv = e->get<Inventory>()) inv->changed();
    KLOG("items: icon for '%s' rendered from %s", id.c_str(), d->model.c_str());
  } else if (++g_iconTries[id] > 40) {   // (the model would not load: the colour swatch stays)
    KWARN("items: no icon for '%s': its model %s did not render", id.c_str(), d->model.c_str());
    g_iconQueue.erase(g_iconQueue.begin());
  } else next = engine().time + 0.25;   // (still loading: again shortly)
}
}  // namespace kiti

// ---- the UI binding -------------------------------------------------------------------------------------------------------------
namespace {
struct UiState {
  u32 entity = 0;
  u64 invRev = 0, eqRev = 0;
  u32 container = 0;
  u64 contRev = 0;
  u32 station = 0;
  u64 craftRev = 0;
  double craftT = 0;
};
std::array<UiState, 8> g_ui;
const char* CONTAINER_DOC = "ui/container.rml";
const char* CRAFTING_DOC = "ui/crafting.rml";

json slotJson(const ItemStack& s, int i) {
  const ItemDef* d = items::def(s.id);
  if (s.empty()) return json{{"slot", i}, {"id", ""}, {"count", 0}, {"name", ""}, {"desc", ""}, {"color", "#00000000"}, {"rarity", ""}};
  return json{{"slot", i}, {"id", s.id}, {"count", s.n}, {"name", d ? d->name : s.id}, {"desc", d ? d->desc : ""}, {"color", d ? d->color : "#9aa7b4"},
              {"rarity", d ? d->rarity : "common"}, {"icon", d ? items::icon(s.id) : ""}, {"weight", d ? d->weight * s.n : 0.0f},
              {"equip", d ? d->equip : ""}, {"usable", d && (d->use.is_object() || !d->equip.empty())}, {"wear", s.wear}};
}
int selectedOf(int p, const char* var) {
  json v = ui::getVar(std::string(var) + ".selected", p);
  return v.is_number() ? v.get<int>() : 0;
}
}  // namespace

namespace kiti {
json inventoryJson(const Inventory& inv, int selected) {
  json a = json::array();
  for (int i = 0; i < (int)inv.slots.size(); i++) a.push_back(slotJson(inv.slots[i], i));
  std::string title = inv.title.empty() && inv.entity ? inv.entity->name : inv.title;
  return json{{"items", a}, {"selected", std::max(0, selected)}, {"size", inv.size}, {"weight", std::round(inv.weight() * 10) / 10},
              {"maxWeight", inv.maxWeight}, {"title", title}, {"entity", inv.entity ? inv.entity->id : 0}};
}

void itemsUi(Scene& sc) {
  Engine& en = engine();
  if (en.server) return;
  iconsFrame();
  for (auto& lp : en.players) {
    if (lp.index < 0 || lp.index >= (int)g_ui.size()) continue;
    UiState& u = g_ui[lp.index];
    Entity* e = sc.playing ? sc.get(lp.entity) : nullptr;
    Inventory* inv = e ? e->get<Inventory>() : nullptr;
    Equipment* eq = e ? e->get<Equipment>() : nullptr;
    if (lp.entity != u.entity) u = UiState{}, u.entity = lp.entity;
    if (inv && (inv->rev != u.invRev || (eq && eq->rev != u.eqRev))) {
      u.invRev = inv->rev;
      u.eqRev = eq ? eq->rev : 0;
      json j = inventoryJson(*inv, selectedOf(lp.index, "inventory"));
      json w = json::array();
      if (eq)
        for (auto& n : eq->names()) {
          auto it = eq->worn.find(n);
          json s = slotJson(it == eq->worn.end() ? ItemStack() : it->second, -1);
          s["slotName"] = n;
          w.push_back(s);
        }
      j["equipment"] = w;
      ui::setVar("inventory", j, lp.index);
    }
    // an open container: closes when the player walks away or it goes
    if (u.container) {
      Entity* c = sc.get(u.container);
      Inventory* ci = c ? c->get<Inventory>() : nullptr;
      bool open = ui::isOpen(CONTAINER_DOC, lp.index);
      bool far = !e || !c || glm::distance(kit::actorCenter(sc, *e), sc.world(c).pos) > 4.5;
      if (!ci || !open || far) {
        if (open) ui::close(CONTAINER_DOC, lp.index);
        u.container = 0;
        ui::setVar("container", json{{"open", false}}, lp.index);
      } else if (ci->rev != u.contRev) {
        u.contRev = ci->rev;
        json j = inventoryJson(*ci, selectedOf(lp.index, "container"));
        j["open"] = true;
        ui::setVar("container", j, lp.index);
      }
    }
    if (u.station || ui::isOpen(CRAFTING_DOC, lp.index)) {
      Entity* st = sc.get(u.station);
      bool open = ui::isOpen(CRAFTING_DOC, lp.index);
      bool far = u.station && (!e || !st || glm::distance(kit::actorCenter(sc, *e), sc.world(st).pos) > 5.0);
      if (!open || far || !e) {
        if (open && far) ui::close(CRAFTING_DOC, lp.index);
        u.station = 0;
      } else if ((inv && inv->rev != u.craftRev) || en.time > u.craftT) {
        u.craftRev = inv ? inv->rev : 0;
        u.craftT = en.time + 0.5;
        CraftingStation* cs = st ? st->get<CraftingStation>() : nullptr;
        ui::setVar("crafting", craftingJson(sc, e->id, cs ? cs->station : ""), lp.index);
      }
    }
  }
}
}  // namespace kiti

namespace items {
void openContainer(int p, u32 container) {
  if (p < 0 || p >= (int)g_ui.size() || engine().server) return;
  g_ui[p].container = container;
  g_ui[p].contRev = 0;
  if (Entity* c = engine().scene.get(container))
    if (Inventory* ci = c->get<Inventory>()) {
      json j = kiti::inventoryJson(*ci, 0);
      j["open"] = true;
      ui::setVar("container", j, p);
      g_ui[p].contRev = ci->rev;
    }
  ui::open(CONTAINER_DOC, p);
  audio::playUi("synth:click", 0.6f);
}
void openCrafting(int p, u32 station) {
  if (p < 0 || p >= (int)g_ui.size() || engine().server) return;
  g_ui[p].station = station;
  g_ui[p].craftT = 0;
  Scene& sc = engine().scene;
  Entity* st = sc.get(station);
  CraftingStation* cs = st ? st->get<CraftingStation>() : nullptr;
  ui::setVar("crafting", kiti::craftingJson(sc, kit::playerEntity(p), cs ? cs->station : ""), p);
  ui::open(CRAFTING_DOC, p);
  audio::playUi("synth:click", 0.6f);
}
}  // namespace items

namespace kiti {
void itemsFrame(Scene& sc, double dt) {
  if (dt <= 0) return;
  std::vector<u32> pickups, gone;
  for (auto& [id, e] : sc.entities())
    if (ItemPickup* ip = e->get<ItemPickup>()) {
      ip->age += (float)dt;
      if (ip->despawn > 0 && ip->age >= ip->despawn && ownsHere(sc, id)) gone.push_back(id);
      else pickups.push_back(id);
    }
  for (u32 id : gone) sc.destroy(id);
  // safety net: an item inside solid ground (it fell before the terrain's colliders were built round it, at play start)
  // is put back on the surface, like the engine does for characters
  Entity* fe = sc.get(sc.activeFrame);
  Terrain* terr = fe ? fe->get<Terrain>() : nullptr;
  if (terr && terr->rt)
    for (u32 id : pickups) {
      Entity* e = sc.get(id);
      RigidBody* rb = e ? e->get<RigidBody>() : nullptr;
      if (!rb || rb->body == NO_BODY || e->parent != sc.activeFrame || !ownsHere(sc, id)) continue;
      if (terr->rt->density(e->pos) > -0.05f) continue;
      dvec3 g = terr->rt->groundBelow(e->pos + terr->rt->upAt(e->pos) * 2.0);
      physics().setTransform(rb->body, g + terr->rt->upAt(g) * (double)(rb->size.y + 0.05f), e->rot);
      physics().setVelocity(rb->body, vec3(0));
    }
  for (auto it = pendingVel().begin(); it != pendingVel().end();) {   // dropped items fly once their body exists
    Entity* e = sc.get(it->first);
    RigidBody* rb = e ? e->get<RigidBody>() : nullptr;
    if (!rb) {
      it = pendingVel().erase(it);
      continue;
    }
    if (rb->body != NO_BODY) {
      physics().setVelocity(rb->body, it->second);
      it = pendingVel().erase(it);
    } else ++it;
  }
  if (pickups.empty()) return;
  for (auto& [id, e] : sc.entities()) {
    Inventory* inv = e->get<Inventory>();
    if (!inv || !inv->autoPickup || !e->enabled || !authority(sc, id)) continue;   // (the server collects for clients' players)
    if (Health* h = e->get<Health>(); h && h->dead) continue;
    dvec3 c = kit::actorCenter(sc, *e);
    for (u32 pid : pickups) {
      Entity* p = sc.get(pid);
      ItemPickup* ip = p ? p->get<ItemPickup>() : nullptr;
      if (!ip || !ip->autoPickup || ip->age < 1.0f) continue;
      if (glm::distance(sc.world(p).pos, c) <= inv->pickupRadius) items::pickUp(sc, id, pid);
    }
  }
}

void registerItems() {
  {
    ComponentType t{"Inventory", "Gameplay", "Item slots with an optional weight limit (players, chests, NPCs). Items: data/items/*.json.", {}, [] { return std::make_unique<Inventory>(); }};
    t.fields = {KFIELD(Inventory, size, FieldType::Int, 0, 1000, "slots"), KFIELD(Inventory, maxWeight, FieldType::Float, 0, 100000, "kg (0 = no limit)"),
                KFIELD(Inventory, autoPickup, FieldType::Bool, 0, 0, "collect pickups by walking over them"),
                KFIELD(Inventory, pickupRadius, FieldType::Float, 0.1f, 10), KFIELD(Inventory, title, FieldType::String, 0, 0, "container screens' title")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Equipment", "Gameplay", "Worn items (their stats become Stats modifiers).", {}, [] { return std::make_unique<Equipment>(); }};
    t.fields = {KFIELD(Equipment, slotNames, FieldType::String, 0, 0, "slot names, space-separated")};
    registerComponentType(t);
  }
  {
    ComponentType t{"ItemPickup", "Gameplay", "An item lying in the world: interact (or walk over it with an autoPickup Inventory) to take it.", {}, [] { return std::make_unique<ItemPickup>(); }};
    t.fields = {KFIELD(ItemPickup, item, FieldType::String), KFIELD(ItemPickup, count, FieldType::Int, 1, 100000), KFIELD(ItemPickup, wear, FieldType::Float, 0, 1),
                KFIELD(ItemPickup, autoPickup, FieldType::Bool), KFIELD(ItemPickup, despawn, FieldType::Float, 0, 3600, "seconds (0 = never)")};
    registerComponentType(t);
  }
  loadItems();
  onEpochDrop([](u64 ep) { std::erase_if(useFns(), [ep](auto& f) { return f.epoch == ep; }); });

  // the game UI's actions (documents: onclick="inv_use 3", data-event-click="emit('inv_use', i)")
  auto playerInv = [](const ui::Event& e) -> Inventory* {
    Entity* p = engine().scene.get(kit::playerEntity(std::max(0, e.player)));
    return p ? p->get<Inventory>() : nullptr;
  };
  auto argInt = [](const ui::Event& e, size_t i, int def) { return i < e.args.size() ? (int)num(e.args[i], def) : def; };
  ui::onEvent("inv_select", [](const ui::Event& e) {
    json v = ui::getVar("inventory", e.player);
    if (!v.is_object()) return;
    v["selected"] = e.args.empty() ? 0 : (int)num(e.args[0]);
    ui::setVar("inventory", v, e.player);
  });
  ui::onEvent("container_select", [](const ui::Event& e) {
    json v = ui::getVar("container", e.player);
    if (!v.is_object()) return;
    v["selected"] = e.args.empty() ? 0 : (int)num(e.args[0]);
    ui::setVar("container", v, e.player);
  });
  ui::onEvent("inv_use", [=](const ui::Event& e) {
    items::use(engine().scene, kit::playerEntity(e.player), argInt(e, 0, selectedOf(e.player, "inventory")));
  });
  ui::onEvent("inv_drop", [=](const ui::Event& e) {
    items::drop(engine().scene, kit::playerEntity(e.player), argInt(e, 0, selectedOf(e.player, "inventory")), argInt(e, 1, -1));
  });
  ui::onEvent("inv_equip", [=](const ui::Event& e) { items::equip(engine().scene, kit::playerEntity(e.player), argInt(e, 0, selectedOf(e.player, "inventory"))); });
  ui::onEvent("inv_unequip", [](const ui::Event& e) {
    if (!e.args.empty()) items::unequip(engine().scene, kit::playerEntity(e.player), e.args[0]);
  });
  // (in a network session these are requests to the server, which owns the player's items: kiti::invOp)
  ui::onEvent("inv_split", [=](const ui::Event& e) {
    if (Inventory* inv = playerInv(e)) invOp(engine().scene, inv->entity->id, json{{"op", "split"}, {"slot", argInt(e, 0, selectedOf(e.player, "inventory"))}});
  });
  ui::onEvent("inv_sort", [=](const ui::Event& e) {
    if (Inventory* inv = playerInv(e)) invOp(engine().scene, inv->entity->id, json{{"op", "sort"}});
  });
  ui::onEvent("inv_move", [=](const ui::Event& e) {
    if (Inventory* inv = playerInv(e)) invOp(engine().scene, inv->entity->id, json{{"op", "move"}, {"from", argInt(e, 0, -1)}, {"to", argInt(e, 1, -1)}, {"n", argInt(e, 2, -1)}});
  });
  auto container = [](const ui::Event& e) -> Inventory* {
    if (e.player < 0 || e.player >= (int)g_ui.size()) return nullptr;
    Entity* c = engine().scene.get(g_ui[e.player].container);
    return c ? c->get<Inventory>() : nullptr;
  };
  // (a container on the server: the server moves the items, between its copies of both inventories)
  ui::onEvent("inv_take", [=](const ui::Event& e) {   // container slot -> the player's inventory
    Inventory *c = container(e), *inv = playerInv(e);
    if (!c || !inv) return;
    invOp(engine().scene, c->entity->id, json{{"op", "take"}, {"slot", argInt(e, 0, selectedOf(e.player, "container"))}, {"to", inv->entity->id}});
  });
  ui::onEvent("inv_put", [=](const ui::Event& e) {    // the player's slot -> the container
    Inventory *c = container(e), *inv = playerInv(e);
    if (!c || !inv) return;
    invOp(engine().scene, inv->entity->id, json{{"op", "put"}, {"slot", argInt(e, 0, selectedOf(e.player, "inventory"))}, {"container", c->entity->id}});
  });
  ui::onEvent("inv_takeall", [=](const ui::Event& e) {
    Inventory *c = container(e), *inv = playerInv(e);
    if (!c || !inv) return;
    invOp(engine().scene, c->entity->id, json{{"op", "takeall"}, {"to", inv->entity->id}});
  });
  ui::onEvent("craft", [](const ui::Event& e) {
    if (e.args.empty()) return;
    std::string why;
    if (!crafting::craft(engine().scene, kit::playerEntity(e.player), e.args[0], e.args.size() > 1 ? std::max(1, (int)num(e.args[1], 1)) : 1, &why))
      ui::setVar("crafting.message", why, e.player);
    else ui::setVar("crafting.message", "", e.player);
  });

  // commands
  auto invArg = [](const std::string& s, Entity*& e) -> Inventory* {
    e = kit::entityArg(s);
    return e ? e->get<Inventory>() : nullptr;
  };
  registerCommand("items.list", "items.list [filter]: the item database", [](auto& a) {
    json r = json::array();
    for (auto& d : items::all()) {
      if (a.size() > 1 && d.id.find(a[1]) == std::string::npos && !d.hasTag(a[1])) continue;
      r.push_back(json{{"id", d.id}, {"name", d.name}, {"stack", d.maxStack}, {"weight", d.weight}, {"tags", d.tags}, {"equip", d.equip}, {"use", d.use}});
    }
    return r;
  });
  registerCommand("items.reload", "items.reload: reload the item and recipe files", [](auto&) {
    items::reload();
    return json{{"items", items::all().size()}, {"recipes", crafting::all().size()}};
  });
  registerCommand("inv.get", "inv.get [entity]: an Inventory (and Equipment)", [=](auto& a) {
    Entity* e = nullptr;
    Inventory* inv = invArg(a.size() > 1 ? a[1] : "player", e);
    if (!inv) return fail("no Inventory on that entity");
    json j = inventoryJson(*inv);
    json items = json::array();
    for (auto& it : j["items"])
      if (it["count"].get<int>() > 0) items.push_back(json{{"slot", it["slot"]}, {"id", it["id"]}, {"n", it["count"]}});
    j["items"] = items;
    if (Equipment* eq = e->get<Equipment>()) {
      json w = json::object();
      for (auto& [k, s] : eq->worn) w[k] = s.toJson();
      j["worn"] = w;
    }
    return j;
  });
  registerCommand("inv.give", "inv.give <entity> <item> [n]: add items (the rest drops as a pickup)", [](auto& a) {
    if (a.size() < 3) return fail("inv.give <entity> <item> [n]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    return json{{"given", items::give(engine().scene, e->id, a[2], a.size() > 3 ? (int)num(a[3], 1) : 1)}};
  });
  registerCommand("inv.take", "inv.take <entity> <item|#tag> [n]", [](auto& a) {
    if (a.size() < 3) return fail("inv.take <entity> <item|#tag> [n]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    return json{{"taken", items::take(engine().scene, e->id, a[2], a.size() > 3 ? (int)num(a[3], 1) : 1)}};
  });
  registerCommand("inv.count", "inv.count <entity> <item|#tag>", [](auto& a) {
    if (a.size() < 3) return fail("inv.count <entity> <item|#tag>");
    Entity* e = kit::entityArg(a[1]);
    return e ? json(items::count(engine().scene, e->id, a[2])) : fail("no such entity");
  });
  registerCommand("inv.move", "inv.move <entity> <from> <to> [n] [toEntity]: move / merge / swap slots", [=](auto& a) {
    if (a.size() < 4) return fail("inv.move <entity> <from> <to> [n] [toEntity]");
    Entity *e = nullptr, *e2 = nullptr;
    Inventory* inv = invArg(a[1], e);
    Inventory* to = a.size() > 5 ? invArg(a[5], e2) : inv;
    if (!inv || !to) return fail("no Inventory");
    json op = {{"op", "move"}, {"from", (int)num(a[2], -1)}, {"to", (int)num(a[3], -1)}, {"n", a.size() > 4 ? (int)num(a[4], -1) : -1}};
    if (e2) op["toEntity"] = e2->id;
    return json(invOp(engine().scene, e->id, op));
  });
  registerCommand("inv.split", "inv.split <entity> <slot> [n]", [=](auto& a) {
    if (a.size() < 3) return fail("inv.split <entity> <slot> [n]");
    Entity* e = nullptr;
    Inventory* inv = invArg(a[1], e);
    return inv ? json(invOp(engine().scene, e->id, json{{"op", "split"}, {"slot", (int)num(a[2], -1)}, {"n", a.size() > 3 ? (int)num(a[3], -1) : -1}})) : fail("no Inventory");
  });
  registerCommand("inv.transfer", "inv.transfer <from> <slot|all> <to>: quick-move a stack (or everything) between inventories", [=](auto& a) {
    if (a.size() < 4) return fail("inv.transfer <from> <slot|all> <to>");
    Entity *e = nullptr, *e2 = nullptr;
    Inventory* from = invArg(a[1], e);
    Inventory* to = invArg(a[3], e2);
    if (!from || !to) return fail("no Inventory");
    Scene& sc = engine().scene;
    if (!authority(sc, e->id) || !authority(sc, e2->id)) {   // a network client: asked of the server (container <-> its player)
      if (a[2] == "all") return json{{"asked", invOp(sc, e->id, json{{"op", "takeall"}, {"to", e2->id}})}};
      bool fromPlayer = e->get<Health>() || e->get<Script>();
      return json{{"asked", fromPlayer ? invOp(sc, e->id, json{{"op", "put"}, {"slot", (int)num(a[2], -1)}, {"container", e2->id}})
                                       : invOp(sc, e->id, json{{"op", "take"}, {"slot", (int)num(a[2], -1)}, {"to", e2->id}})}};
    }
    return json{{"moved", a[2] == "all" ? items::transferAll(*from, *to) : items::transfer(*from, (int)num(a[2], -1), *to)}};
  });
  registerCommand("inv.sort", "inv.sort <entity>", [=](auto& a) {
    Entity* e = nullptr;
    Inventory* inv = invArg(a.size() > 1 ? a[1] : "player", e);
    return inv ? json(invOp(engine().scene, e->id, json{{"op", "sort"}})) : fail("no Inventory");
  });
  registerCommand("inv.use", "inv.use <entity> <slot>", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e || a.size() < 3) return fail("inv.use <entity> <slot>");
    return json(items::use(engine().scene, e->id, (int)num(a[2], -1)));
  });
  registerCommand("inv.equip", "inv.equip <entity> <slot>: wear an inventory item", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e || a.size() < 3) return fail("inv.equip <entity> <slot>");
    return json(items::equip(engine().scene, e->id, (int)num(a[2], -1)));
  });
  registerCommand("inv.unequip", "inv.unequip <entity> <slotName>", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e || a.size() < 3) return fail("inv.unequip <entity> <slotName>");
    return json(items::unequip(engine().scene, e->id, a[2]));
  });
  registerCommand("inv.drop", "inv.drop <entity> <slot> [n]: drop as a pickup in front of it", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e || a.size() < 3) return fail("inv.drop <entity> <slot> [n]");
    u32 id = items::drop(engine().scene, e->id, (int)num(a[2], -1), a.size() > 3 ? (int)num(a[3], -1) : -1);
    return id ? json{{"pickup", id}} : fail("nothing dropped");
  });
  registerCommand("item.spawn", "item.spawn <item> [n] [x y z]: a pickup (default: 2 m in front of player 1)", [](auto& a) {
    if (a.size() < 2) return fail("item.spawn <item> [n] [x y z]");
    Scene& sc = engine().scene;
    dvec3 w(0);
    if (a.size() >= 6) w = dvec3(num(a[3]), num(a[4]), num(a[5]));
    else if (!engine().players.empty()) {
      auto& cam = engine().players[0].cam;
      w = cam.pos + cam.forward() * 2.0;
    }
    u32 id = items::spawnPickup(sc, ItemStack(a[1], a.size() > 2 ? std::max(1, (int)num(a[2], 1)) : 1), w);
    return json{{"pickup", id}};
  });
  registerCommand("inv.open", "inv.open <container> [player]: show a container screen to a local player", [](auto& a) {
    Entity* c = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!c || !c->get<Inventory>()) return fail("no Inventory on that entity");
    items::openContainer(a.size() > 2 ? (int)num(a[2]) : 0, c->id);
    return json{{"ok", true}};
  });
}
}  // namespace kiti

}  // namespace kosmos
