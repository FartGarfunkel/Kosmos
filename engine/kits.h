// kits.h: gameplay kits. Reusable engine features that most games need, as components and APIs:
//   1. Interaction: Interactable, look/proximity targeting per local player, prompt with the bound key/button, holds.
//   2. Health and damage: Health, a damage pipeline (hooks, resistances, armour, hit zones, knockback), death and
//      respawn, explode() (physics impulses + terrain dig + damage falloff), hitscan against actors, floating numbers.
//   3. Items: an item database (data/items/*.json + projects/<p>/data/items), ItemStack, Inventory, Equipment, world
//      pickups, item use, recipes (data/recipes + the project's) and crafting with stations and craft times.
//   4. Stats and effects: Stats with base values and modifiers (add / percent / override, source, duration) that
//      explain their sources; timed status effects (data/effects) with stacking rules and ticks; seeded dice.
//   5. Water: WaterVolume (box or the frame's sea), waterAt(), buoyancy and drag for bodies, enter/exit events,
//      a basic float/swim for characters.
//   6. AI: Perception (sight cone + line of sight, hearing, memory, factions) and Brain (BehaviorTree.CPP XML trees
//      on a tick budget, a blackboard, built-in Kosmos nodes, custom nodes from C++ and Luau).
// Everything is reflected (KFIELD), so it is saved (scenes and save games), shown in the inspector, reachable from
// Luau (e:get("Health.current")) and replicated. Lists (inventory slots, modifiers, effects, the blackboard) are the
// components' extra data: saved and replicated as JSON. Files: kit_core.cpp (events, players, dice, panel, commands),
// kit_interact.cpp, kit_health.cpp, kit_items.cpp, kit_crafting.cpp, kit_stats.cpp, kit_water.cpp, kit_ai.cpp,
// kit_brain.cpp, kit_lua.cpp. Engine::init calls registerKits().
//
// Events: every kit reports what happened through kit::send(name, entity, other, args). They reach
//   - C++: kit::on(name, fn) (any entity) and kit::onBehaviour(behaviour, name, fn) (entities running that behaviour);
//   - Luau: the entity's script method of that name (function Door:interact(user, args)) and events.on(name, fn)
//     listeners (fn(entity, other, args));
//   names: interact, hurt, died, killed (to the killer), revived, healed, pickup, dropped, used, equipped, unequipped,
//   crafted, effectStart, effectEnd, waterEnter, waterExit, say, spotted (a perceiver saw a hostile), lost, heard,
//   explosion (entity 0, args.pos).
// Players: project.json "kits": {"player": {"Health": {...}, "Inventory": {...}, ...}} adds those components (with
// those fields) to every local player's entity. Input actions used (engine defaults are added if a project has none):
// interact (E / pad X), inventory (I, Tab / pad D-pad up).
// Network sessions (kit_net.cpp): each machine simulates the entities it owns (the server: NPCs, chests, pickups; a
// client: its players), and a change aimed at another machine's entity travels there as the RPC "kits.op".
// Commands (console / live API): kits.status kits.demo(sandbox) kits.goto kits.face roll dice.seed | interact.target
// interact.do interact.list | health.get health.damage health.heal health.kill health.revive explode hitscan |
// items.list items.reload inv.get inv.give inv.take inv.count inv.move inv.split inv.transfer inv.sort inv.use inv.equip
// inv.unequip inv.drop inv.open item.spawn | craft craft.list craft.can craft.open | stats.get stats.base stats.mod
// stats.unmod effect.add effect.clear effects.list | water.at | ai.list ai.bb ai.tree ai.nodes ai.reload ai.budget
// ai.stats ai.spawn ai.noise ai.sees ai.perception ai.factions. Editor panel: "Gameplay".
#pragma once
#include <map>

#include "app.h"

namespace kosmos {

// an actor's shape for hits, sight and interaction: feet, up and size (agents, characters, bodies), world space
struct ActorShape { dvec3 base{0}; dvec3 up{0, 1, 0}; float height = 1.0f, radius = 0.4f; };

// ---- events -----------------------------------------------------------------------------------------------------------
namespace kit {
struct Event {
  std::string name;
  u32 entity = 0;            // whom it happened to
  u32 other = 0;             // who caused it (the user, attacker, collector...)
  json args = json::object();
};
using EventFn = std::function<void(Scene&, const Event&)>;
using BehaviourEventFn = std::function<void(Scene&, Entity&, Script&, const Event&)>;
void on(const std::string& name, EventFn fn);   // "*": every event. Game-module registrations go with the module.
void onBehaviour(const std::string& behaviour, const std::string& name, BehaviourEventFn fn);
void send(Scene& sc, const std::string& name, u32 entity, u32 other = 0, const json& args = json::object());

// entities: "player" / "player2" (a local player's entity), "selected", an id or a name
Entity* entityArg(const std::string& s);
u32 playerEntity(int localPlayer = 0);
int localPlayerOf(u32 entity);                 // -1: not a local player
std::string displayName(const Entity& e);      // the entity's name without " (123)" style suffixes
// an actor's shape (ActorShape above): agents, characters, bodies, anything with Health
bool actorShape(const Scene& sc, const Entity& e, ActorShape& out);   // world space
dvec3 actorCenter(const Scene& sc, const Entity& e);                // world space, the middle of its shape
// floating text in the world (damage numbers, "Halt!"), drawn on every local player's view
void floatText(dvec3 worldPos, const std::string& text, vec4 color = vec4(1), float seconds = 1.2f, float rise = 0.8f);

// Network sessions (kit_net.cpp): the server decides every entity's Health, Inventory, Equipment and Stats, the
// clients' own players' too. A client's calls (damage, use, equip, craft, pick up...) become requests ("kits.op") the
// server checks and runs; the results come back as field patches and events ("hurt", "pickup"...) on the player's
// machine. By default a client may: hurt others as one of its own entities (within reach, at most maxDamage), hurt or
// kill its own player, explode near itself, interact/pick up/take within reach, and use, equip, drop, move, sort and
// craft its own items. Everything else (heal, revive, effects, give, spawn items, modifiers) is the server's alone
// unless the game allows it here (return true to allow an op from that client: {"op", "target", ...}).
void allowClientOps(std::function<bool(int peer, const json& op)> fn);
struct ClientLimits {
  float maxDamage = 500;            // per request
  double reach = 300;               // m from the acting entity to its target (hitscan range)
  double slack = 2.5;               // m added to interaction/pickup ranges (the server sees the player a moment late)
  bool clientDialogues = false;     // a client's script may start a dialogue with nobody (dialogues can give items)
};
ClientLimits& clientLimits();
}  // namespace kit

// ---- 1. interaction -----------------------------------------------------------------------------------------------------
struct Interactable : Component {
  static constexpr const char* TYPE = "Interactable";
  const char* typeName() const override { return TYPE; }
  std::string prompt = "Use";        // shown as "[E] Use" (a localisation key works too)
  std::string action = "interact";   // input action that triggers it
  float range = 2.5f;                // metres from the user's eye to the focus point
  float hold = 0;                    // seconds to hold the action (0 = press)
  bool needLook = true;              // must be looked at; off: the nearest in range wins (pickups, doors)
  bool enabled = true;
  vec3 offset{0};                    // focus point, local to the entity
  std::string needs;                 // item id or #tag the user must carry ("" = nothing)
  bool consume = false;              // use up one `needs` item
  float cooldown = 0.3f;             // seconds between uses
  int uses = 0;                      // times it was used (read-only)
  double lastUsed = -1e9;            // runtime
};
namespace kit {
u32 interactTarget(int localPlayer);           // what this local player would interact with now (0 = nothing)
float interactProgress(int localPlayer);       // 0..1 while holding
// run an interaction now (as if `user` pressed the action): checks range/needs unless force. why: the reason it failed
bool interact(Scene& sc, u32 user, u32 target, bool force = false, std::string* why = nullptr);
}  // namespace kit

// ---- 2. health and damage -------------------------------------------------------------------------------------------
struct DamageInfo {
  float amount = 0;
  std::string type = "physical";    // physical, fire, frost, poison, explosion, fall, drown, magic... (resistances)
  u32 source = 0;                   // attacker entity (0 = the world)
  dvec3 point{0};                   // world hit point (hasPoint)
  bool hasPoint = false;
  vec3 dir{0};                      // world direction of the blow (knockback); 0 = from the source
  float knockback = 0;              // m/s given to the target (bodies: times their mass)
  std::string zone;                 // "head", "leg"... or a bone name; "" = from the hit point (top 12% = head)
  float pierce = 0;                 // share of the target's armour ignored (0..1)
  bool ignoreArmour = false, ignoreInvuln = false, cancel = false;
  bool traced = false;              // the blow was traced against the body (melee sweeps, shots): raised shields already met it
  // results
  float dealt = 0, multiplier = 1;
  bool killed = false;
};
struct Health : Component {
  static constexpr const char* TYPE = "Health";
  const char* typeName() const override { return TYPE; }
  float max = 100, current = 100;
  float regen = 0;                  // per second
  float regenDelay = 3;             // seconds after a hit before regen starts
  float armour = 0;                 // points: 3.2% less damage each, at most 80%, never under a fifth of the blow
  std::string resist;               // "fire:0.5 poison:1 explosion:-0.5": share taken off by type (negative = weak)
  std::string zones = "head:1.75 neck:1.5 arm:0.85 hand:0.7 leg:0.85 foot:0.7 tail:0.7 wing:0.85";
  float invulnTime = 0.25f;         // seconds immune after a hit
  bool invulnerable = false;        // takes no damage at all
  bool dead = false;
  float respawnTime = 0;            // > 0: alive again after this long (players: at a SpawnPoint / where they began)
  float destroyAfter = -1;          // >= 0: non-players are removed this long after death
  float knockbackScale = 1;
  float fallDamage = 0;             // characters: damage per m/s of landing speed over fallSpeed (0 = none)
  float fallSpeed = 9;              // m/s landing speed that does no harm (~4 m drop)
  std::string hurtSound = "synth:hurt", deathSound = "synth:death";   // "" = silent
  bool numbers = true;              // floating damage numbers over it
  // runtime (not saved)
  float invulnLeft = 0, sinceHit = 1e9f, deadFor = 0, fallV = 0;
  u32 lastAttacker = 0;
  std::string lastType;
  float fraction() const { return max > 0 ? std::clamp(current / max, 0.0f, 1.0f) : 0.0f; }
};
struct ExplodeOpts {
  float radius = 4;                 // damage and push reach (m)
  float damage = 60;                // at the centre, falling off linearly to 0 at the radius
  float impulse = 12;               // m/s given at the centre (bodies, characters), falling off the same way
  float dig = 0;                    // terrain crater radius (0 = none)
  u32 source = 0;                   // who set it off (not hurt by it unless selfDamage)
  bool selfDamage = false;
  std::string type = "explosion";
  bool sound = true;
};
struct ActorHit {
  u32 entity = 0;                   // the entity hit (0: terrain / nothing; the frame for terrain hits)
  dvec3 point{0};                   // world
  dvec3 normal{0, 1, 0};
  double dist = 0;
  std::string zone;                 // head/body for actors
  bool actor = false;               // an entity with Health (or a character / agent)
};
namespace kit {
float damage(Scene& sc, u32 target, DamageInfo& d);              // -> dealt
float damage(Scene& sc, u32 target, float amount, const std::string& type = "physical", u32 source = 0);
float heal(Scene& sc, u32 target, float amount, u32 source = 0); // -> healed
void kill(Scene& sc, u32 target, u32 source = 0, const std::string& type = "generic");
void revive(Scene& sc, u32 target, float fraction = 1);
// hooks: onDamage runs first (set d.cancel or change d.amount / d.type); onDeath after "died" (ragdolls, loot)
using DamageHook = std::function<void(Scene&, Entity&, DamageInfo&)>;
void onDamage(DamageHook fn);
void onDeath(std::function<void(Scene&, Entity&, const DamageInfo&)> fn);
int explode(Scene& sc, dvec3 worldPos, const ExplodeOpts& o = {});   // -> entities hurt
// the first thing a ray hits: terrain/bodies, or an actor's capsule (ignore: the shooter)
bool hitscan(Scene& sc, dvec3 origin, dvec3 dir, double maxDist, ActorHit& out, u32 ignore = 0);
}  // namespace kit

// ---- 3. items, inventory, crafting -----------------------------------------------------------------------------------
struct ItemDef {
  std::string id, name, desc;
  std::string icon;                 // image path for UIs ("" = use color)
  std::string model;                // glTF for pickups ("" = a coloured box)
  std::string color = "#9aa7b4";    // UI swatch / pickup colour
  std::string rarity = "common";
  int maxStack = 64;
  float weight = 0;                 // kg each
  std::vector<std::string> tags;
  std::string equip;                // equipment slot ("" = not wearable): head, body, mainhand...
  json stats = json::object();      // while equipped: {"armour": 3, "damageDealt": 0.1, "speed": {"pct": -0.05}}
                                    // (a number adds; {"add", "pct", "set"} pick the modifier kind)
  json use;                         // {"heal": 25} {"effect": "regen", "secs": 10, "level": 0} {"event": "eat"}
                                    // {"stat": "maxHealth", "add": 10, "secs": 60} {"kind": "custom"}; "consume": false keeps it
  json data = json::object();       // anything else the game reads
  std::string file;                 // where it was defined
  bool hasTag(const std::string& t) const;
};
struct ItemStack {
  std::string id;
  int n = 0;
  float wear = 0;                   // 0 new .. 1 broken
  json tag;                         // per-stack data (null if none): custom names, contents...
  ItemStack() = default;
  ItemStack(std::string i, int count, float w = 0) : id(std::move(i)), n(count), wear(w) {}
  bool empty() const { return id.empty() || n <= 0; }
  void clear() { id.clear(); n = 0; wear = 0; tag = nullptr; }
  bool canMerge(const ItemStack& o) const;
  json toJson() const;              // {"id", "n", "wear"?, ...tag}; null when empty
  static ItemStack fromJson(const json& j);
};
struct Inventory : Component {
  static constexpr const char* TYPE = "Inventory";
  const char* typeName() const override { return TYPE; }
  int size = 24;                    // slots
  float maxWeight = 0;              // kg (0 = no limit)
  bool autoPickup = false;          // collect ItemPickups that come within pickupRadius
  float pickupRadius = 1.6f;
  std::string title;                // shown on container screens ("" = the entity's name)
  std::vector<ItemStack> slots;     // saved as "items"
  json crafting = json::array();    // timed crafts in progress [{recipe, left, times}]
  u64 rev = 1;                      // runtime: bumps on every change (UIs refresh)
  float weight() const;
  void fit();                       // slots.size() == size
  void changed() { rev++; }
  void onAdd(Scene&) override { fit(); }
  void onEdited(Scene&, const Field&) override { fit(); changed(); }
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};
struct Equipment : Component {
  static constexpr const char* TYPE = "Equipment";
  const char* typeName() const override { return TYPE; }
  std::string slotNames = "head body legs feet hands mainhand offhand";
  std::map<std::string, ItemStack> worn;   // saved as "worn"
  u64 rev = 1;
  std::vector<std::string> names() const;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};
struct ItemPickup : Component {       // an item lying in the world (made by spawnPickup / dropItem, or placed)
  static constexpr const char* TYPE = "ItemPickup";
  const char* typeName() const override { return TYPE; }
  std::string item;
  int count = 1;
  float wear = 0;
  bool autoPickup = true;           // Inventories with autoPickup collect it by walking over it
  float despawn = 0;                // seconds until it disappears (0 = never)
  json tag;                         // the stack's data
  float age = 0;                    // runtime: seconds since it appeared (auto pickup waits 1 s after a drop)
  ItemStack stack() const { ItemStack s(item, count, wear); s.tag = tag; return s; }
  void save(json& j) const override { if (!tag.is_null()) j["tag"] = tag; }
  void load(Scene&, const json& j) override { tag = j.contains("tag") ? j["tag"] : json(); }
};
struct CraftingStation : Component {
  static constexpr const char* TYPE = "CraftingStation";
  const char* typeName() const override { return TYPE; }
  std::string station = "workbench";   // recipes with this station need one within range
  float range = 3;
};
struct Ingredient { std::string item; int n = 1; };   // item: id or #tag
struct Recipe {
  std::string id, name;
  std::vector<Ingredient> inputs;
  std::vector<ItemStack> outputs;
  std::string station;              // "" = anywhere
  float time = 0;                   // seconds (0 = at once)
  std::vector<std::string> keep;    // inputs (ids or #tags) that are needed but not used up (tools)
  std::vector<std::string> pattern; // optional shaped grid ("AB", " A"), with key {A: id|#tag}
  std::map<char, std::string> key;
  std::string file;
};
namespace items {
const ItemDef* def(const std::string& id);
const std::vector<ItemDef>& all();
bool matches(const std::string& want, const std::string& id);   // want: an id or "#tag"
int maxStack(const std::string& id);
std::string name(const std::string& id);
std::string icon(const std::string& id);   // its icon file: "icon", else one rendered from its "model" (cached; "" until made)
void reload();                                                  // items and recipes (files hot-reload by themselves)
// inventory operations (DokuQuest's inv_ops, general): counts left over / moved
int add(Inventory& inv, ItemStack& s);                          // merge, then empty slots; weight limit; -> left (s.n too)
int remove(Inventory& inv, const std::string& want, int n);     // -> what could not be removed
int count(const Inventory& inv, const std::string& want);
bool move(Inventory& from, int slot, Inventory& to, int toSlot, int n = -1);   // move / merge / swap
bool split(Inventory& inv, int slot, int n = -1);               // n (half by default) into the first empty slot
int transfer(Inventory& from, int slot, Inventory& to);         // the whole stack, merging -> moved
int transferAll(Inventory& from, Inventory& to);
bool sort(Inventory& inv);                                      // like with like, by kind then name
// entities
int give(Scene& sc, u32 entity, const std::string& id, int n = 1, bool dropRest = true);   // -> given
int take(Scene& sc, u32 entity, const std::string& want, int n = 1);                       // -> taken
int count(Scene& sc, u32 entity, const std::string& want);
bool use(Scene& sc, u32 user, int slot);
bool equip(Scene& sc, u32 entity, int slot);                    // inventory slot -> its equipment slot (swaps)
bool unequip(Scene& sc, u32 entity, const std::string& slotName);
u32 drop(Scene& sc, u32 entity, int slot, int n = -1);          // a pickup in front of it
u32 spawnPickup(Scene& sc, const ItemStack& s, dvec3 worldPos, vec3 velocity = vec3(0));
bool pickUp(Scene& sc, u32 collector, u32 pickup);
// custom "use" kinds: an item whose use is {"kind": "teleport", ...} calls fn; return true if it was used
using UseFn = std::function<bool(Scene&, u32 user, const ItemStack&, const json& use)>;
void onUse(const std::string& kind, UseFn fn);
// UI: the local player's inventory and an open container/crafting screen go into the game UI's data model
void openContainer(int localPlayer, u32 container);             // shows ui/container.rml bound to it
void openCrafting(int localPlayer, u32 station);                // shows ui/crafting.rml
}  // namespace items
namespace crafting {
const Recipe* recipe(const std::string& id);
const std::vector<Recipe>& all();
bool stationNear(Scene& sc, u32 crafter, const std::string& station);
bool canCraft(Scene& sc, u32 crafter, const Recipe& r, std::map<std::string, int>* missing = nullptr, int times = 1);
bool craft(Scene& sc, u32 crafter, const std::string& recipeId, int times = 1, std::string* why = nullptr);
const Recipe* matchGrid(const std::vector<ItemStack>& grid, int width, const std::string& station = "");
void update(Scene& sc, double dt);                              // timed crafts (the kits' frame hook calls it)
}  // namespace crafting

// ---- 4. stats, modifiers, effects, dice ----------------------------------------------------------------------------
enum class ModOp : u8 { Add, Percent, Override };
struct Modifier {
  std::string stat;
  ModOp op = ModOp::Add;
  float value = 0;                  // Add: + value; Percent: +value*100 % (0.1 = +10%); Override: the value
  std::string source;               // "Iron helmet", "effect:poison", "talent:tough"
  float secs = -1;                  // seconds left (-1 = until removed)
};
struct StatSource { std::string what; float value = 0; ModOp op = ModOp::Add; float secs = -1; };
struct StatLine {
  std::string stat, name, unit;
  float base = 0, total = 0;
  bool clamped = false;
  std::vector<StatSource> sources;  // the base first, then every modifier
};
struct ActiveEffect {
  std::string id;
  float secs = 0;                   // left (-1 = until cleared)
  int level = 0;                    // 0 = I
  int stacks = 1;
  u32 source = 0;
  float tickT = 0;
};
struct Stats : Component {
  static constexpr const char* TYPE = "Stats";
  const char* typeName() const override { return TYPE; }
  std::string base = "";            // "strength:10 dexterity:14 speed:4.2 maxHealth:120"
  std::vector<Modifier> mods;       // saved as "mods"
  std::vector<ActiveEffect> effects;   // saved as "effects"
  u64 rev = 1;
  mutable std::string baseParsed_;   // cache of `base`
  mutable std::map<std::string, float> baseMap_;
  float baseOf(const std::string& stat, float def = 0) const;
  void setBase(const std::string& stat, float v);
  bool has(const std::string& stat) const;   // a base value or a modifier
  float value(const std::string& stat, float def = 0) const;   // (base + adds) * (1 + percents), or an override; clamped
  StatLine explain(const std::string& stat) const;
  std::vector<std::string> names() const;   // every stat with a base or a modifier
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
  void onEdited(Scene&, const Field&) override { rev++; }
};
struct EffectDef {
  std::string id, name, desc;
  bool bad = false;
  std::string stack = "refresh";    // refresh (longest time, highest level), extend (add time), stack (+1 stack,
                                    // up to maxStacks, scales mods and ticks), replace, ignore (keep the old one)
  int maxStacks = 1;
  float duration = 10;              // default seconds (-1 = until cleared)
  float tick = 0;                   // seconds between ticks (0 = none)
  float damage = 0, heal = 0;       // per tick, times (level + 1) * stacks
  std::string damageType = "magic";
  bool lethal = true;               // tick damage may kill (false: stops at 1)
  std::vector<Modifier> mods;       // while active, times (level + 1) * stacks
  json data = json::object();
};
namespace stats {
float get(Scene& sc, u32 entity, const std::string& stat, float def = 0);
void addModifier(Scene& sc, u32 entity, const Modifier& m);    // replaces one with the same stat and source
int removeModifiers(Scene& sc, u32 entity, const std::string& source, const std::string& stat = "");
const EffectDef* effect(const std::string& id);
const std::vector<EffectDef>& effects();
bool applyEffect(Scene& sc, u32 target, const std::string& id, float secs = 0, int level = 0, u32 source = 0);   // secs 0 = the default
int clearEffect(Scene& sc, u32 target, const std::string& id = "");   // "" = all; -> removed
float effectTime(Scene& sc, u32 target, const std::string& id);       // seconds left, 0 = not under it
void update(Scene& sc, double dt);                                    // timers and ticks (the kits' frame hook)
// stat names the other kits read: maxHealth, armour, healthRegen, resist.<type>, damageDealt (+share),
// damageTaken (+share), knockbackResist, sightRange, speed (a hook for movement), carryWeight
struct StatInfo { std::string name, unit; float min = -1e30f, max = 1e30f; };
const StatInfo* info(const std::string& stat);                        // data/stats.json (+ the project's)
}  // namespace stats
// Dice (SRD 5.2 style): "2d6+3", "1d20+5", "4d6kh3" (keep highest 3), "2d20kh1" (advantage), "2d20kl1"
// (disadvantage), "d%", "3d8-1d4+2", "1d20adv+4" / "1d20dis". Every roll lists its dice; streams are seeded.
struct DiceRoll {
  int total = 0;
  std::vector<int> rolls;           // every die rolled, in order
  std::vector<int> kept;            // the ones that counted (keep highest/lowest)
  std::string expr, error;
  bool crit = false, fumble = false;   // a d20 that came up 20 / 1 (single d20 rolls and adv/dis)
  bool ok() const { return error.empty(); }
  std::string text() const;         // "2d6+3 = [4, 2] + 3 = 9"
};
namespace dice {
DiceRoll roll(const std::string& expr, Rng& rng);
DiceRoll roll(const std::string& expr, const std::string& stream = "dice");   // a named, seeded stream
int d20(int modifier = 0, int advantage = 0, const std::string& stream = "dice");   // +1 advantage, -1 disadvantage
Rng& stream(const std::string& name);       // per-purpose streams: seed(name hash ^ world seed); replayable
void seed(u64 seed);                        // reseeds every stream (saved with the game)
u64 seed();
}  // namespace dice

// ---- 5. water --------------------------------------------------------------------------------------------------------
struct WaterVolume : Component {
  static constexpr const char* TYPE = "WaterVolume";
  const char* typeName() const override { return TYPE; }
  vec3 size{4, 1, 4};               // half extents of the box (the entity's frame); its top face is the surface
  bool global = false;              // the active frame's sea instead of a box (its density/flow/drag apply there)
  float density = 1000;             // kg/m3 (lava ~3000, oil ~900)
  vec3 flow{0};                     // current, m/s in the entity's frame (rivers)
  float drag = 1.0f;                // linear drag (1/s) relative to the flow
  bool affectCharacters = true;     // characters float, tread water and drift with the flow
  bool outline = true;              // draw the box in the editor (and while playing with physics.debug)
  vec3 color{0.1f, 0.45f, 0.8f};
};
struct WaterQuery {
  bool inWater = false;
  double depth = 0;                 // metres below the surface (negative: above it)
  dvec3 surface{0};                 // world point on the surface above/below the query
  dvec3 up{0, 1, 0};
  vec3 flow{0};                     // world m/s
  float density = 0, drag = 0;
  u32 volume = 0;                   // the WaterVolume entity (0: the frame's sea)
};
namespace kit {
WaterQuery waterAt(Scene& sc, dvec3 worldPos);   // the deepest volume holding the point, else the sea
}

// ---- 6. AI: perception and brains -----------------------------------------------------------------------------------
struct Perception : Component {
  static constexpr const char* TYPE = "Perception";
  const char* typeName() const override { return TYPE; }
  float sight = 25;                 // metres
  float fov = 120;                  // degrees, full cone
  float hearing = 15;               // metres (noises add their own radius)
  float memory = 8;                 // seconds a lost target is remembered
  float eyeHeight = 1.6f;           // metres above the feet
  std::string faction = "neutral";
  std::string hostileTo;            // extra hostile factions, space-separated ("player bandits")
  std::string hostileTags;          // (parity1) entities with one of these tags (space-separated) are hostile too
  float tickRate = 5;               // updates per second (staggered)
  // runtime (not saved)
  struct Known {
    u32 entity = 0;
    dvec3 lastPos{0};               // world, where it was last seen or heard
    double lastSeen = -1e9, lastHeard = -1e9;
    bool visible = false, hostile = false;
    float dist = 0;
  };
  std::vector<Known> known;
  u32 target = 0;                   // the nearest visible (or remembered) hostile
  double nextTick = 0;
  double lastLook = -1;              // perception clock of the last look (noises since then are heard)
  const Known* find(u32 e) const;
};
struct BrainRt;
struct Brain : Component {
  static constexpr const char* TYPE = "Brain";
  const char* typeName() const override { return TYPE; }
  std::string tree = "ai/guard.xml";   // BehaviorTree.CPP v4 XML, project-relative (data/ai/ is the fallback)
  bool enabled = true;
  float tickRate = 10;              // ticks per second
  bool debug = false;               // log node status changes
  bool navAgent = true;             // add a NavAgent when it has none (off: flyers, swimmers, things that move themselves)
  std::string status;               // read-only: running / success / failure / error...
  std::string node;                 // read-only: the action running now
  json blackboard = json::object(); // saved: the blackboard's plain values (numbers, strings, bools)
  BrainRt* rt = nullptr;
  Brain();
  ~Brain() override;
  void onEdited(Scene&, const Field&) override;
  void onRemove(Scene&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};
namespace ai {
enum class Relation : u8 { Friendly, Neutral, Hostile };
Relation relation(const std::string& a, const std::string& b);    // data/ai/factions.json (+ the project's)
std::string factionOf(Scene& sc, u32 entity);                      // Perception.faction; players: "player"
bool hostile(Scene& sc, u32 a, u32 b);                             // a treats b as an enemy
bool canSee(Scene& sc, u32 viewer, u32 target);                    // range, cone and line of sight now
void noise(Scene& sc, dvec3 worldPos, float radius, u32 source, const std::string& kind = "noise");
// blackboard (JSON values: numbers, strings, bools)
json get(Scene& sc, u32 entity, const std::string& key);
void set(Scene& sc, u32 entity, const std::string& key, const json& v);
// custom nodes. ports: names of the node's input attributes (strings in XML; {key} reads the blackboard)
enum class Status : u8 { Running, Success, Failure };
struct NodeCtx {
  Scene& sc;
  Entity& self;
  Brain& brain;
  double dt;                        // seconds since this node last ticked (0 on its first tick)
  bool first;                       // the node just started
  void* impl = nullptr;
  std::string port(const std::string& name, const std::string& def = "") const;   // an input (blackboard refs resolved)
  double portNum(const std::string& name, double def = 0) const;
  json get(const std::string& key) const;                                         // blackboard
  void set(const std::string& key, const json& v);
  json& state() const;                                                            // this node's own scratch values
};
using NodeFn = std::function<Status(NodeCtx&)>;
void registerAction(const std::string& name, NodeFn tick, std::vector<std::string> ports = {}, std::function<void(NodeCtx&)> halt = {});
void registerCondition(const std::string& name, std::function<bool(NodeCtx&)> check, std::vector<std::string> ports = {});
void reloadTrees();                 // every brain rebuilds its tree (files hot-reload by themselves)
double budgetMs();                  // the per-frame brain tick budget (ai.budget)
}  // namespace ai

// ---- 7. dialogue and quests (kit_dialogue.cpp, kit_quest.cpp, kit_dialogue_editor.cpp) -----------------------------
// Dialogue graphs are JSON (data/dialogue/*.json + projects/<p>/data/dialogue/*.json, hot reload):
//   {"id": "guard", "start": "hello",
//    "speakers": {"guard": {"name": "Guard", "portrait": "images/guard.png", "say": false}},
//    "nodes": {"hello": {"speaker": "guard", "text": "Halt!", "clip": "", "bg": "", "do": [..], "next": "x",
//                        "choices": [{"text": "A friend.", "next": "friend", "if": {..}, "do": [..]}]}}}
//   A node without choices shows "Continue" (or "End" with no next). Text may be a localisation key.
//   Conditions ("if": an object, or a list of them, all must hold): {"item": id|#tag, "n": 1} {"noItem": id}
//   {"flag": name} {"notFlag": name} {"flag": name, "is": value} {"stat": name, "min": v, "max": v}
//   {"quest": id, "state": "none|active|done|failed"} {"quest": id, "stage": n} (at least) {"lua": name} (dialogue.condition)
//   Actions ("do": a list): {"give": id, "n": 1} {"take": id, "n": 1} {"set": flag, "value": v} {"quest": id, "start": true}
//   {"quest": id, "objective": oid, "n": 1} {"quest": id, "advance": true} {"quest": id, "complete": true}
//   {"quest": id, "fail": true} {"heal": n} {"event": name, "args": {..}} (kit::send to the NPC: Luau methods and
//   listeners) {"lua": name} (dialogue.action) {"goto": node} {"end": true}
// The Dialogue component on an NPC adds an Interactable ("Talk"); interacting starts the dialogue for that player.
// autoStart begins it for player 1 when play starts (a visual novel scene: dialogue + "bg" backgrounds that stay until
// a node changes them, "none" clears; no code).
// The box is ui/dialogue.rml (engine default in data/ui; a project's file wins), bound to "dialogue": speaker, text
// (typewriter), portrait, bg, choices [{text, action: "dlg_choose", a1: index}]. A voice clip plays with audio::line
// (captions); a speaker with "say": true is spoken by audio::say.
// Network sessions: the server runs every dialogue and quest (flags, items and quests are its to change); a client's
// choice is a request ("dlg.choose"), the box comes from the server ("dlg.show").
struct Dialogue : Component {
  static constexpr const char* TYPE = "Dialogue";
  const char* typeName() const override { return TYPE; }
  std::string asset;                // dialogue id (or file name without .json)
  std::string start;                // node to begin at ("" = the asset's start)
  std::string speaker;              // a name for speaker "self" / nodes without one ("" = the entity's name)
  bool autoStart = false;           // begin for player 1 when play starts (visual novel scenes)
  void onAdd(Scene& sc) override;   // (adds an Interactable "Talk" if there is none)
};
// Quests are JSON (data/quests/*.json + the project's):
//   {"id": "errand", "title": "..", "desc": "..", "rewards": [actions],
//    "stages": [{"text": "journal text", "objectives": [{"id": "wood", "type": "collect", "item": "wood", "n": 3, "text": ".."},
//      {"type": "talk", "target": "Guard 1"}, {"type": "kill", "target": "Wolf", "n": 2}, {"type": "reach", "target":
//      "Shed door", "radius": 4}, {"type": "use", "target": "Lever"}, {"id": "x", "type": "custom", "n": 1}],
//      "do": [actions when the stage is done]}]}
//   targets: an entity name (prefix), "#tag" (Perception faction) or "id:123". All of a stage's objectives done ->
//   the next stage; after the last the quest is done and its rewards run. A player's quests, flags and journal are
//   the QuestLog component (saved with the player, in save games and network player records). Events: questStarted,
//   questStage, questObjective, questCompleted, questFailed (entity = the player, args.quest). The quest log is
//   ui/quests.rml ("quests" action: J / pad Right); the tracked quest's targets get world markers on the HUD.
struct QuestLog : Component {
  static constexpr const char* TYPE = "QuestLog";
  const char* typeName() const override { return TYPE; }
  std::string tracked;              // the quest whose markers show ("" = the newest active one)
  json data = json::object();       // {"flags": {}, "quests": {id: {state, stage, counts}}, "journal": [{quest, text, t}]}
  u64 rev = 1;
  void save(json& j) const override { j["data"] = data; }
  void load(Scene&, const json& j) override {
    data = j.contains("data") && j["data"].is_object() ? j["data"] : json::object();
    rev++;
  }
  void onEdited(Scene&, const Field&) override { rev++; }
};
namespace dialogue {
bool start(Scene& sc, u32 player, const std::string& asset, u32 npc = 0, const std::string& node = "");   // false: no such dialogue
bool choose(Scene& sc, u32 player, int choice);   // the player picks a shown choice (0-based)
void end(Scene& sc, u32 player);
bool active(u32 player);
json flag(Scene& sc, u32 player, const std::string& name);                 // null if unset
void setFlag(Scene& sc, u32 player, const std::string& name, const json& v);
bool check(Scene& sc, u32 player, const json& cond, u32 npc = 0);          // a condition as dialogues write them
void run(Scene& sc, u32 player, const json& actions, u32 npc = 0);         // actions as dialogues write them
using CheckFn = std::function<bool(Scene&, u32 player, u32 npc, const json& cond)>;
using ActionFn = std::function<void(Scene&, u32 player, u32 npc, const json& action)>;
void onCondition(const std::string& name, CheckFn fn);   // {"lua": name} / {"check": name}
void onAction(const std::string& name, ActionFn fn);     // {"lua": name} / {"call": name}
std::vector<std::string> assets();
}  // namespace dialogue
namespace quests {
bool start(Scene& sc, u32 player, const std::string& id);
bool progress(Scene& sc, u32 player, const std::string& id, const std::string& objective, int n = 1);   // custom objectives
bool advance(Scene& sc, u32 player, const std::string& id);    // finish the current stage
bool complete(Scene& sc, u32 player, const std::string& id);
bool fail(Scene& sc, u32 player, const std::string& id);
std::string state(Scene& sc, u32 player, const std::string& id);   // none, active, done, failed
int stage(Scene& sc, u32 player, const std::string& id);           // -1 if not started
const json* def(const std::string& id);
std::vector<std::string> all();
void openLog(int localPlayer);
}  // namespace quests

// ---- 8. combat and weapons (kit_combat.cpp: melee, guard, stamina; kit_weapons.cpp: guns) ----------------------------
// A Combatant fights: melee moves, stamina, block/parry, dodge, posture (stagger). Players with one use the actions
// attack (left mouse / RT), block (right mouse / LT), dodge (Left Alt / pad B), reload (R / pad Left) and fire_mode (X).
// What the main hand holds decides the fight:
//   - an item with "weapon": {"kind": "hitscan" | "projectile", "damage", "type", "rate" (shots/s), "mode": "semi" |
//     "auto" | "burst", "burst": 3, "mag": 12, "ammo": item id, "reload": s, "spread": degrees, "spreadMove": extra
//     degrees while moving, "recoil": degrees, "range": m, "pellets": n, "speed": m/s, "gravity": 0..1, "explode":
//     {"radius", "damage", "dig"}, "knockback", "pierce", "sound", "modes": ["semi", "auto"]} is a gun;
//   - an item with "moveset": "sword" | "dagger" | "axe" | "greatsword" | "spear" | "mace" | "tool" and an optional
//     "weapon": {"damage": n} is a melee weapon; nothing in hand fights with fists.
// Melee: DokuQuest's moves (attack_moves.cpp, the owner's own: per move its length, the window the blow is live in,
// when the next press is taken, damage and impact multipliers, targets per blow, reach), chained into combos (a
// sprinting press: the dash move; in the air: the air move). (polishD, kit_melee.cpp) The blade is physical: the
// weapon's edge ("weapon": {"edge": [[hilt], [tip]] in the hand socket's frame, "edgeRadius", "cut": 0..1, "socket"})
// is swept each frame from the hand socket while an attack animation swings it (else along the move's arc), meeting
// raised shields, then each body's bones (the bone struck is the zone: "attackHit" has "bone" and "point"), then the
// world (Jolt sphere casts: loose bodies knocked, walls stop it: "bladeStopped"); hit stop, sparks/blood, decals.
// Shields: an off-hand item with "shield": {"size": [w, h, d], "durability", "glance" (|cos| under it slides off),
// "stability" (impact a blow needs to drive the defender back instead of recoiling), "keep" (share let through)}.
// Dismember (component): cut limbs fall off as their own physics pieces ("severed"). Tool actions: an item's
// "actions": [{"target": "tree", "move": "chop", "type": "wood", "damage", "dig", "sound"}, {"target": "creature",
// "move": "swing"}] (tags axe / pickaxe give defaults): the press picks by what the aim finds ("toolHit", "toolMiss").
// Guard (DokuQuest combat_rpg.cpp numbers): stamina 100, regen 28/s after 0.45 s; a raised guard keeps 35% of a blow
// from the front for 14 stamina; raised in the last 0.18 s it is a parry (nothing taken, the attacker staggered);
// dodging costs 30 and gives 0.4 s untouchable; every blow taken fills posture (2 per damage): full = staggered (1 s,
// takes 1.5x). Events: attackStart, attackHit, blocked, parried, guardBroken, staggered, dodged, shot, shotHit,
// reloadStart, reloaded, dryFire, deflected, bladeHit, bladeStopped, shieldBroken, severed, toolHit, toolMiss
// (entity = the one acting; blocked/parried/deflected: the defender).
// Network sessions: everything is decided on the server (a client's presses are requests: "combat.act", "weapons.fire");
// shots are traced there rewound to what the shooter saw (net::rewindRaycast). The shooter's own machine shows its
// shot at once (sound, tracer, recoil) with the same spread; others get the tracer ("weapons.fx").
struct Combatant : Component {
  static constexpr const char* TYPE = "Combatant";
  const char* typeName() const override { return TYPE; }
  float stamina = 100, maxStamina = 100, staminaRegen = 28, staminaDelay = 0.45f;
  float posture = 0, maxPosture = 100, postureDecay = 12;   // per second
  float blockKeep = 0.35f, blockCost = 14, parryWindow = 0.18f, parryCost = 18, dodgeCost = 30, dodgeTime = 0.4f;
  float fistDamage = 6;             // bare hands (a melee item's weapon.damage replaces it)
  bool hud = true;                  // stamina and ammo on the player's HUD
  // runtime (the server's; replicated for HUDs)
  int move = 0;                     // the melee move running (0 none)
  float moveT = 0, comboT = 9, dodgeT = 0, staggerT = 0, blockT = 0, sinceSpend = 9;
  int combo = 0;
  int swingPath = 0;                // where the blade sweeps from: 0 auto (the hand socket while an attack animation plays, else
                                    // the move's arc), 1 the hand socket, 2 the arc
  bool blocking = false, queued = false;
  std::vector<u32> hitThisMove;
  float hitStop = 0;                // the move's clock held after a hit (hit stop)
  int tool = -1;                    // the item action this move does (chop, mine: "actions"), -1 a swing
  std::string toolKind;
  u32 toolTarget = 0;
  bool toolDone = false;
};
struct WeaponState {                // a gun's state for HUDs (weapons::state)
  bool armed = false, reloading = false;
  int mag = 0, magSize = 0, reserve = 0;
  float reloadLeft = 0, reloadTime = 0;
  std::string item, mode, ammo;
};
namespace combat {
bool attack(Scene& sc, u32 entity);                    // a press: starts (or queues) the next melee move
void block(Scene& sc, u32 entity, bool raised);
bool dodge(Scene& sc, u32 entity, dvec3 worldDir);
float stamina(Scene& sc, u32 entity);
std::string moveName(int move);
}  // namespace combat
namespace weapons {
const json* def(Scene& sc, u32 entity);                // the held gun's "weapon" data (null: none)
// pull the trigger (down: held this frame, pressed: went down). origin/dir: the eye ray (world); 0 dir = the entity's view
bool trigger(Scene& sc, u32 entity, bool down, bool pressed, dvec3 origin = dvec3(0), dvec3 dir = dvec3(0));
bool reload(Scene& sc, u32 entity);
void nextMode(Scene& sc, u32 entity);
WeaponState state(Scene& sc, u32 entity);
// one shot as the server traces it (no ammo or rate checks: game code, turrets, NPC brains). -> the entity hit
u32 shoot(Scene& sc, u32 shooter, const json& weapon, dvec3 origin, dvec3 dir, u32 seq = 0);
}  // namespace weapons

void registerKits();   // Engine::init: every kit's components, commands, hooks, Luau libraries and the Gameplay panel

}  // namespace kosmos
