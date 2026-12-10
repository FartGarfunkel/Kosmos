// kits_demo.cpp: the gameplay kits (engine/kits.h) used from game code. Registered from kosmos_game_load (game.cpp).
//  - The player (the built-in Character) gets Health, Inventory, Equipment and Stats from project.json "kits.player".
//  - Attack: the "use" action (left mouse / RT) swings at what the view points at (kit::hitscan, 2.6 m) for 20 damage,
//    more with a sword (its damageDealt stat); a noise guards can hear.
//  - Items: data/items/demo.json, recipes: data/recipes/demo.json; a custom use kind "bomb" (kit::explode).
//  - A C++ behaviour reacting to "interact": "Lever" toggles the lights it names (props.lights).
//  - The HUD (ui/hud.rml) shows the player's Health; the inventory screen (ui/inventory.rml) is a real Inventory.
//  - `kits.demo` builds the demo round player 1 (or round the spawn point in the editor; scenes/kits.json is one saved):
//    guards that patrol, see you, chase, hit and flee when hurt; a chest, a workbench and a forge, pickups, a pool with
//    a floating crate, a locked shed door (the key is on a guard), a lever that switches two lamps.
#include "kits.h"
#include "kosmos.h"

using namespace kosmos;

namespace {

void attack(Engine* en, LocalPlayer& lp) {
  Scene& sc = en->scene;
  Entity* me = sc.get(lp.entity);
  if (!me) return;
  if (Health* h = me->get<Health>(); h && h->dead) return;
  ActorHit hit;
  if (kit::hitscan(sc, lp.cam.pos, lp.cam.forward(), 2.6, hit, lp.entity) && hit.actor) {
    DamageInfo d;
    d.amount = 20;
    d.source = lp.entity;
    d.point = hit.point;
    d.hasPoint = true;
    d.dir = vec3(lp.cam.forward());
    d.knockback = 5;
    d.zone = hit.zone;
    kit::damage(sc, hit.entity, d);
    audio::playAt("synth:hit", hit.point, 0.8f);
  }
  ai::noise(sc, lp.cam.pos, 8, lp.entity, "swing");
}

// a pickup-free little world in front of the player: everything the kits do, ready to play with
json buildDemo(Engine* en) {
  Scene& sc = en->scene;
  Entity* land = sc.get(sc.activeFrame);
  Terrain* t = land ? land->get<Terrain>() : nullptr;
  if (!t || !t->rt) return json{{"error", "no terrain to build on (play in a flat world)"}};
  u32 pl = kit::playerEntity(0);   // round player 1 while playing, else round the spawn point (the editor)
  dvec3 c(0);
  if (pl && sc.get(pl)) c = sc.get(pl)->pos;
  else
    for (auto& [id, e] : sc.entities())
      if (e->get<SpawnPoint>() && e->parent == sc.activeFrame) c = e->pos;
  auto ground = [&](double x, double z) { return t->rt->groundBelow(c + dvec3(x, 40, z)); };
  auto make = [&](const std::string& name, double x, double z, double lift) {
    Entity* e = sc.create(name, sc.activeFrame);
    e->pos = ground(x, z) + dvec3(0, lift, 0);
    return e;
  };
  auto box = [&](Entity* e, vec3 half, vec3 color, Motion m) {
    RigidBody* rb = sc.add<RigidBody>(e);
    rb->size = half;
    rb->color = color;
    rb->motion = m;
    return rb;
  };
  int n = 0;
  // the game UI: the HUD (health) and the inventory screen (I / Tab / pad D-pad up), unless the scene has them
  bool hasHud = false;
  for (auto& [id, e] : sc.entities())
    if (UIDocument* d = e->get<UIDocument>(); d && d->path == "ui/hud.rml") hasHud = true;
  if (!hasHud) {
    Entity* g = sc.create("Game UI", 0);
    auto doc = [&](const char* name, const char* path, bool vis, const char* toggle) {
      Entity* d = sc.create(name, g->id);
      UIDocument* u = sc.add<UIDocument>(d);
      u->path = path;
      u->visible = vis;
      u->toggleAction = toggle;
    };
    doc("HUD", "ui/hud.rml", true, "");
    doc("Inventory", "ui/inventory.rml", false, "inventory");
  }
  // guards: patrol a square, see the player, chase, hit, flee when hurt
  for (int g = 0; g < 3; g++) {
    double gx = -12 + g * 12, gz = -18;
    Entity* e = make("Guard " + std::to_string(g + 1), gx, gz, 0.02);
    NavAgent* na = sc.add<NavAgent>(e);
    na->mode = NavMode::Idle;
    na->speed = 2.0f;
    dvec3 a = ground(gx - 4, gz - 4), b = ground(gx + 4, gz - 4), cc = ground(gx + 4, gz + 4), d = ground(gx - 4, gz + 4);
    na->patrol = strf("%.2f %.2f %.2f; %.2f %.2f %.2f; %.2f %.2f %.2f; %.2f %.2f %.2f", a.x, a.y, a.z, b.x, b.y, b.z, cc.x, cc.y, cc.z, d.x, d.y, d.z);
    Health* h = sc.add<Health>(e);
    h->max = h->current = 60;
    h->armour = 2;
    h->destroyAfter = 8;
    h->hurtSound = "synth:villager_hurt";
    h->deathSound = "synth:villager_death";
    Perception* p = sc.add<Perception>(e);
    p->faction = "guards";
    p->sight = 18;
    p->fov = 140;
    Brain* br = sc.add<Brain>(e);
    br->tree = "ai/guard.xml";
    Inventory* inv = sc.add<Inventory>(e);   // what it drops: game code below spills it on death
    inv->size = 4;
    ItemStack coins("coin", 5 + g * 3), key("key", 1);
    items::add(*inv, coins);
    if (g == 1) items::add(*inv, key);
    // a visible body (a model with an Animator would go here). Children of the guard get no physics body, so
    // Dynamic only means "not baked into the navmesh" (static/kinematic RigidBodies are walls for navigation)
    Entity* body = sc.create("body", e->id);
    body->pos = dvec3(0, 0.75, 0);
    box(body, vec3(0.28f, 0.7f, 0.2f), vec3(0.75f, 0.2f, 0.15f), Motion::Dynamic);
    Entity* head = sc.create("head", e->id);
    head->pos = dvec3(0, 1.62, -0.03);
    box(head, vec3(0.15f), vec3(0.95f, 0.8f, 0.65f), Motion::Dynamic);
    n++;
  }
  // a chest with things in it (interact: the container screen)
  {
    Entity* e = make("Chest", 4, -4, 0.35);
    box(e, vec3(0.5f, 0.35f, 0.35f), vec3(0.55f, 0.36f, 0.18f), Motion::Static);
    Interactable* it = sc.add<Interactable>(e);
    it->prompt = "Open chest";
    Inventory* inv = sc.add<Inventory>(e);
    inv->size = 12;
    inv->title = "Old chest";
    for (auto [id, k] : std::vector<std::pair<const char*, int>>{{"iron_ore", 6}, {"wood", 6}, {"stone", 4}, {"helmet", 1}, {"breastplate", 1}, {"medkit", 1}, {"potion_haste", 2}}) {
      ItemStack s(id, k);
      items::add(*inv, s);
    }
    n++;
  }
  // stations
  {
    Entity* e = make("Workbench", 7, -2, 0.45);
    box(e, vec3(0.8f, 0.45f, 0.4f), vec3(0.62f, 0.45f, 0.28f), Motion::Static);
    sc.add<CraftingStation>(e)->station = "workbench";
    sc.add<Interactable>(e)->prompt = "Craft";
    Entity* f = make("Forge", 7, 2, 0.6);
    box(f, vec3(0.6f, 0.6f, 0.6f), vec3(0.3f, 0.3f, 0.32f), Motion::Static);
    sc.add<CraftingStation>(f)->station = "forge";
    sc.add<Interactable>(f)->prompt = "Smelt";
    Light* l = sc.add<Light>(f);
    l->color = vec3(1, 0.5f, 0.2f);
    l->intensity = 6;
    n += 2;
  }
  // pickups lying about
  const char* loose[] = {"wood", "stone", "cloth", "iron_ore", "bandage", "coin"};
  for (int i = 0; i < 6; i++) {
    double ang = i * 1.05;
    items::spawnPickup(sc, ItemStack(loose[i], i == 5 ? 10 : 2), sc.world(sc.activeFrame).toWorld(ground(3 * std::cos(ang), 3 * std::sin(ang) + 4) + dvec3(0, 0.3, 0)));
    n++;
  }
  // a pool: a hole in the ground with a water volume in it, and a crate that floats
  {
    dvec3 pc = ground(-8, 2);   // (well above the sea, or the sea shows in the pit: the highest ground near by)
    for (int gx = -3; gx <= 3; gx++)
      for (int gz = -3; gz <= 3; gz++)
        if (std::abs(gx) + std::abs(gz) >= 2 && ground(gx * 8.0, gz * 8.0).y > pc.y) pc = ground(gx * 8.0, gz * 8.0);
    SdfEdit ed;
    ed.kind = EditKind::Dig;
    ed.shape = BrushShape::Cube;
    ed.center = pc + dvec3(0, -1.0, 0);
    ed.radius = 2.6f;
    ed.normal = vec3(0, 1, 0);
    t->rt->edit(ed);
    Entity* w = sc.create("Pool", sc.activeFrame);
    w->pos = pc + dvec3(0, -2.2, 0);   // the surface 0.8 m under the rim (hillside rims are uneven)
    WaterVolume* wv = sc.add<WaterVolume>(w);
    wv->size = vec3(2.5f, 1.4f, 2.5f);
    wv->flow = vec3(0.3f, 0, 0);
    Entity* crate = sc.create("Floating crate", sc.activeFrame);
    crate->pos = pc + dvec3(0, -0.5, 0);
    RigidBody* rb = box(crate, vec3(0.35f), vec3(0.7f, 0.55f, 0.3f), Motion::Dynamic);
    rb->density = 450;
    Entity* rock = sc.create("Sinking rock", sc.activeFrame);
    rock->pos = pc + dvec3(1.0, -0.5, 1.0);
    RigidBody* rr = box(rock, vec3(0.25f), vec3(0.45f, 0.45f, 0.48f), Motion::Dynamic);
    rr->shape = PropShape::Sphere;
    rr->density = 2600;
    n += 3;
  }
  // a shed door that needs the key (a guard carries it), and a lever that switches the lamps
  {
    Entity* d = make("Shed door", -4, -6, 1.1);
    box(d, vec3(0.6f, 1.1f, 0.08f), vec3(0.4f, 0.28f, 0.16f), Motion::Static);
    Interactable* it = sc.add<Interactable>(d);
    it->prompt = "Unlock";
    it->needs = "key";
    it->hold = 1.0f;
    Script* s = sc.add<Script>(d);
    s->behaviour = "lua:scripts/kit_door.lua";
    Entity* lamp1 = make("Lamp 1", 0, -8, 2.5);
    Entity* lamp2 = make("Lamp 2", 6, -8, 2.5);
    for (Entity* l : {lamp1, lamp2}) {
      Light* li = sc.add<Light>(l);
      li->intensity = 8;
      li->range = 10;
    }
    Entity* lever = make("Lever", 2, -6, 0.5);
    box(lever, vec3(0.08f, 0.5f, 0.08f), vec3(0.85f, 0.8f, 0.2f), Motion::Static);
    sc.add<Interactable>(lever)->prompt = "Pull lever";
    Script* ls = sc.add<Script>(lever);
    ls->behaviour = "Lever";
    ls->props["lights"] = json::array({lamp1->id, lamp2->id});
    n += 4;
  }
  return json{{"built", n}, {"center", {c.x, c.y, c.z}}};
}

}  // namespace

void registerKitsDemo(Engine* en) {
  // swing with "use" (left mouse / RT), every local player with their own input
  en->addUpdateHook([en](double) {
    if (!en->playing() || en->paused) return;
    for (auto& lp : en->players) {
      bool kbm = lp.pad < 0 && en->gameInput;
      if (ui::capturing(lp.index) || !actions().pressed("use", en->input, lp.pad, kbm)) continue;
      attack(en, lp);
    }
    // the HUD: each player's health
    for (auto& lp : en->players)
      if (Entity* e = en->scene.get(lp.entity))
        if (Health* h = e->get<Health>()) {
          static std::map<int, int> last;
          int v = (int)std::ceil(h->current / std::max(1.0f, h->max) * 100);
          if (last[lp.index] != v) ui::setVar("hud.health", v, lp.index), last[lp.index] = v;
        }
  });
  // a bomb: the item's use is {"kind": "bomb", radius, damage, dig}; it goes off where the view points (up to 6 m)
  items::onUse("bomb", [en](Scene& sc, u32 user, const ItemStack&, const json& use) {
    int lp = kit::localPlayerOf(user);
    if (lp < 0) return false;
    auto& cam = en->players[lp].cam;
    ActorHit hit;
    dvec3 at = kit::hitscan(sc, cam.pos, cam.forward(), 6, hit, user) ? hit.point : cam.pos + cam.forward() * 6.0;
    ExplodeOpts o;
    o.radius = use.value("radius", 5.0f);
    o.damage = use.value("damage", 70.0f);
    o.dig = use.value("dig", 2.0f);
    o.source = user;
    kit::explode(sc, at, o);
    return true;
  });
  // NPCs fall over (no ragdoll yet: the anim kit's ragdoll can hang off kit::onDeath) and spill what they carried
  kit::on("died", [](Scene& sc, const kit::Event& ev) {
    Entity* e = sc.get(ev.entity);
    if (!e || kit::localPlayerOf(ev.entity) >= 0) return;
    if (e->get<NavAgent>()) e->rot = glm::normalize(e->rot * glm::angleAxis(1.45, dvec3(1, 0, 0)));
    Inventory* inv = e->get<Inventory>();
    if (!inv) return;
    dvec3 at = kit::actorCenter(sc, *e);
    int i = 0;
    for (auto& s : inv->slots)
      if (!s.empty()) items::spawnPickup(sc, s, at + dvec3(0.3 * i++, 0.4, 0));
    for (auto& s : inv->slots) s.clear();
    inv->changed();
  });
  // a C++ behaviour driven by the interaction kit: pulling the lever toggles the lights in props.lights
  registerBehaviour({"Lever", "Interactable lever: toggles the Light components of the entities in props.lights.", nullptr, nullptr, nullptr});
  kit::onBehaviour("Lever", "interact", [](Scene& sc, Entity& self, Script& s, const kit::Event&) {
    bool on = !s.props.value("on", true);
    s.props["on"] = on;
    if (s.props.contains("lights"))
      for (auto& id : s.props["lights"])
        if (Entity* l = sc.get(id.get<u32>()))
          if (Light* li = l->get<Light>()) li->intensity = on ? 8.0f : 0.0f;
    self.rot = glm::angleAxis(on ? 0.0 : 0.6, dvec3(1, 0, 0));
    audio::playAt("synth:click", sc.world(&self).pos, 0.8f);
  });
  registerCommand("kits.demo", "kits.demo: build the gameplay-kit demo round player 1 (or the spawn point in the editor): guards, chest, stations, pickups, pool, door, lever", [en](auto&) {
    if (!en->playing()) editorPushUndo("kits.demo");
    return buildDemo(en);
  });
}
