// flight_realm.cpp: ship interiors as their own physics worlds (flight.h), after the owner's DokuQuest "ship realm"
// (src/sim/ship_flight.h: the ship's rooms never move, the floor's gravity plates keep "down" at the deck, only the
// ship's pose moves in the world). Here each walk-in Ship (interior on, a Grid hull) gets a Physics sub-world:
//   - its hull's voxels as one static body at the origin: the inside is the ship's own space (entity-local);
//   - gravity plates: interiorGravity along the ship's -Y (0: weightless inside: the suit's zero-G flight);
//   - people inside are children of the ship entity and their characters live in the sub-world, stepped in lockstep
//     with the main world (one stepOnce per main step); drawn with the main world's alpha and the ship's drawn pose, so
//     nothing slides or shakes however the ship flies, turns, lands or changes frames;
//   - walking in through the door (the character's middle inside the interior box) moves the character into the
//     sub-world with its place, velocity relative to the deck (v - v_ship - w x r) and drawn pose carried; walking
//     out moves it back; the same rule runs on every machine that simulates the character, and a parent changed by the
//     network moves the character to the right world (the parent decides);
//   - props inside (RigidBody children of the ship) are bodies of the sub-world.
#include <algorithm>

#include "flight.h"
#include "net.h"
#include "physics_components.h"
#include "streaming.h"

namespace kosmos {

namespace {

bool isFrameEntity(const Entity& e) { return e.get<Body>() || e.get<Terrain>() || e.get<SpaceFrame>(); }

struct Realm {
  std::unique_ptr<Physics> phys;
  float gravity = 9.81f;                        // the gravity plates (read by its gravityAt)
  BodyId hull = NO_BODY;
  u64 rev = ~0ull;                              // the grid revision its hull was built from
  std::unordered_map<u32, BodyId> props;        // RigidBody children -> bodies here
};
std::unordered_map<u32, Realm> g_realms;        // by ship entity
u32 g_gen = 0;                                  // the main world's generation they belong to
int g_hook = 0;

bool wantsRealm(const Scene& sc, const Entity& e) {
  const Ship* S = e.get<Ship>();
  const Grid* g = e.get<Grid>();
  return sc.playing && S && S->interior && g && g->grid.count() > 0;
}

Realm* realmFor(Scene& sc, Entity& ship) {
  auto it = g_realms.find(ship.id);
  if (it != g_realms.end()) return &it->second;
  if (!wantsRealm(sc, ship) || !physics().ready()) return nullptr;
  Realm& R = g_realms[ship.id];
  R.phys = std::make_unique<Physics>();
  if (!R.phys->initSub(physics(), 2048)) {
    g_realms.erase(ship.id);
    return nullptr;
  }
  R.gravity = ship.get<Ship>()->interiorGravity;
  float* gp = &R.gravity;   // (map nodes stay put)
  R.phys->gravityAt = [gp](dvec3) { return dvec3(0, -(double)*gp, 0); };   // the gravity plates
  KLOG("realm: %s has an inside (its own physics world)", ship.name.c_str());
  return &R;
}

void dropRealm(u32 id) {
  auto it = g_realms.find(id);
  if (it == g_realms.end()) return;
  Engine& en = engine();
  // characters still inside go with it (their entities stay; the engine makes new ones where they are next asked)
  for (auto& [eid, e] : en.scene.entities())
    if (Character* ch = en.character(eid, false); ch && ch->world() == it->second.phys.get()) en.setCharacter(eid, nullptr);
  it->second.phys->shutdown();
  g_realms.erase(it);
}

// the ship's pose and motion in the main world (the physics one, not the drawn one)
struct ShipPose {
  dvec3 pos{0}, com{0};
  dquat rot{1, 0, 0, 0};
  vec3 v{0}, w{0};
  dvec3 drawPos{0};
  dquat drawRot{1, 0, 0, 0};
  dvec3 prevPos{0};
  dquat prevRot{1, 0, 0, 0};
  bool hasPrev = false;
  vec3 pointVel(dvec3 p) const { return v + glm::cross(w, vec3(p - com)); }
};
bool shipPose(const Entity& ship, ShipPose& o) {
  Physics& P = physics();
  BodyId b = shipBody(ship);
  o.drawPos = ship.pos, o.drawRot = ship.rot;
  if (b == NO_BODY || !P.transform(b, o.pos, o.rot)) {
    o.pos = o.com = ship.pos, o.rot = ship.rot;
    return false;
  }
  o.com = P.centerOfMass(b);
  o.v = P.velocity(b);
  o.w = P.angularVelocity(b);
  o.hasPrev = P.prevPose(b, o.prevPos, o.prevRot);
  if (!o.hasPrev) o.prevPos = o.pos, o.prevRot = o.rot;
  return true;
}

dquat propQ(const Script* s, bool& ok) {
  ok = s && s->props.contains("q") && s->props["q"].is_array() && s->props["q"].size() == 4;
  if (!ok) return dquat(1, 0, 0, 0);
  auto& a = s->props["q"];
  return glm::normalize(dquat(a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()));
}
void turnPropQ(Entity& e, dquat by) {
  Script* s = e.get<Script>();
  bool ok;
  dquat q = propQ(s, ok);
  if (ok) {
    q = glm::normalize(by * q);
    s->props["q"] = {q.w, q.x, q.y, q.z};
  }
}

// a new character in `to` like `old` (shape, tuning, state), placed and moving as given
Character* cloneInto(Physics& to, Character* old, u32 id, dvec3 pos, vec3 vel, dvec3 drawFrom) {
  const CharacterParams& prm = old->params();
  Character* c = to.createCharacter(pos, prm.height, prm.radius, id);
  if (!c) return nullptr;
  c->setParams(prm);
  c->setState(old->state());
  c->jumpSpeed = old->jumpSpeed;
  c->manual = old->manual;
  c->setVelocity(vel);
  c->setDrawFrom(drawFrom);
  if (!old->enabled()) c->setEnabled(false);
  return c;
}

}  // namespace

Physics* realmOf(const Scene&, u32 ship) {
  auto it = g_realms.find(ship);
  return it == g_realms.end() ? nullptr : it->second.phys.get();
}

bool insideShip(const Scene&, const Entity& ship, dvec3 l, float margin) {
  const Ship* S = ship.get<Ship>();
  if (!S || !S->interior) return false;
  vec3 lo = glm::min(S->interiorMin, S->interiorMax) - vec3(margin), hi = glm::max(S->interiorMin, S->interiorMax) + vec3(margin);
  return l.x > lo.x && l.y > lo.y && l.z > lo.z && l.x < hi.x && l.y < hi.y && l.z < hi.z;
}

bool realmEnter(Scene& sc, Entity& ship, Entity& who) {
  Engine& en = engine();
  Realm* R = realmFor(sc, ship);
  Character* old = en.character(who.id, false);
  if (!R || !old || old->world() == R->phys.get()) return false;
  ShipPose sp;
  shipPose(ship, sp);
  dquat inv = glm::inverse(sp.rot);
  dvec3 p = old->position();
  dvec3 local = inv * (p - sp.pos);
  vec3 lv = vec3(inv * dvec3(old->velocity() - sp.pointVel(p)));
  // drawn: where it was drawn from, in the ship as it was then (the ship's own pose before the step)
  dvec3 from = glm::inverse(sp.prevRot) * (old->drawFrom() - sp.prevPos);
  dvec3 drawnWorld = sc.world(who.parent).toWorld(who.pos);
  Character* nc = cloneInto(*R->phys, old, who.id, local, lv, from);
  if (!nc) return false;
  en.setCharacter(who.id, nc);
  sc.setParent(who.id, ship.id, false);
  who.pos = sc.world(&ship).toLocal(drawnWorld);
  turnPropQ(who, inv);
  KLOG("realm: %s walked into %s (deck speed %.2f m/s)", who.name.c_str(), ship.name.c_str(), glm::length(lv));
  return true;
}

bool realmExit(Scene& sc, Entity& ship, Entity& who) {
  Engine& en = engine();
  Character* old = en.character(who.id, false);
  Realm* R = realmFor(sc, ship);
  if (!old || (R && old->world() != R->phys.get())) return false;
  ShipPose sp;
  shipPose(ship, sp);
  dvec3 local = old->position();
  dvec3 p = sp.pos + sp.rot * local;
  vec3 v = sp.pointVel(p) + vec3(sp.rot * dvec3(old->velocity()));
  dvec3 from = sp.prevPos + sp.prevRot * old->drawFrom();
  dvec3 drawnWorld = sc.world(&ship).toWorld(who.pos);
  u32 frame = ship.parent;
  Character* nc = cloneInto(physics(), old, who.id, p, v, from);
  if (!nc) return false;
  en.setCharacter(who.id, nc);
  sc.setParent(who.id, frame, false);
  who.pos = sc.world(frame).toLocal(drawnWorld);
  turnPropQ(who, sp.rot);
  if (frame != sc.activeFrame) nc->setEnabled(false);   // (a ship parked in a frame physics isn't simulating)
  else if (frames::kind(sc, frame) == FrameKind::Planet) streaming::hold(who.id, "out of a ship");   // (the ground must be in)
  KLOG("realm: %s walked out of %s", who.name.c_str(), ship.name.c_str());
  return true;
}

// every frame after the main step: realms made and dropped, hulls rebuilt, people moved in and out, props synced
void flightRealmsAfterStep(Scene& sc, double) {
  Engine& en = engine();
  Physics& P = physics();
  if (!P.ready()) return;
  if (g_gen != P.generation() || !sc.playing) {   // a new physics world (play, stop, a load): the old insides go
    std::vector<u32> all;
    for (auto& [id, r] : g_realms) all.push_back(id);
    for (u32 id : all) dropRealm(id);
    g_gen = P.generation();
    g_hook = 0;
    if (!sc.playing) return;
  }
  if (!g_hook)   // the insides step with the main world, one fixed step each
    g_hook = P.addStepHook([](float h) {
      for (auto& [id, R] : g_realms) R.phys->stepOnce(h);
    });
  // realms for walk-in ships; gone with their ship
  std::vector<u32> gone;
  for (auto& [id, R] : g_realms)
    if (Entity* e = sc.get(id); !e || !wantsRealm(sc, *e)) gone.push_back(id);
  for (u32 id : gone) dropRealm(id);
  for (auto& [id, e] : sc.entities()) {
    if (!wantsRealm(sc, *e)) continue;
    Realm* R = realmFor(sc, *e);
    if (!R) continue;
    R->gravity = e->get<Ship>()->interiorGravity;
    Grid* g = e->get<Grid>();
    if (R->rev != g->grid.revision()) {   // the hull (built or edited): the inside's walls follow
      ShapePtr s = makeGridShape(g->grid);
      if (R->hull != NO_BODY) R->phys->remove(R->hull), R->hull = NO_BODY;
      if (s) {
        BodyDesc d;
        d.shape = s;
        d.motion = Motion::Static;
        d.friction = 0.8f;
        d.user = id;
        R->hull = R->phys->add(d);
      }
      R->rev = g->grid.revision();
    }
  }
  // the parent decides the world: a character whose entity is in a ship lives in its inside, else outside
  for (auto& [id, e] : sc.entities()) {
    Character* ch = en.character(id, false);
    if (!ch) continue;
    Entity* par = sc.get(e->parent);
    bool inShip = par && par->get<Ship>() && g_realms.count(par->id);
    Physics* want = inShip ? g_realms[par->id].phys.get() : &P;
    if (ch->world() == want) continue;
    if (inShip && ch->world() == &P) {   // (moved in by the network or a load: its local place is the truth)
      Character* nc = cloneInto(*want, ch, id, e->pos, vec3(0), e->pos);
      if (nc) en.setCharacter(id, nc);
    } else if (!inShip && par && isFrameEntity(*par)) {
      Character* nc = cloneInto(P, ch, id, e->pos, vec3(0), e->pos);
      if (nc) en.setCharacter(id, nc);
    }
  }
  // walking in and out (where the character is simulated: offline, the server, a client's own predicted player)
  for (auto& [sid, R] : g_realms) {
    Entity* ship = sc.get(sid);
    if (!ship || ship->parent != sc.activeFrame) continue;
    std::vector<u32> in, out;
    ShipPose sp;
    shipPose(*ship, sp);
    dquat inv = glm::inverse(sp.rot);
    for (auto& [id, e] : sc.entities()) {
      Character* ch = en.character(id, false);
      if (!ch || !ch->enabled() || !e->enabled) continue;
      if (net::role() != NetRole::Off && !simulatedHere(*e) && !ch->manual) continue;
      if (e->parent == ship->parent && ch->world() == &P && insideShip(sc, *ship, inv * (ch->position() - sp.pos), -0.15f)) in.push_back(id);
      else if (e->parent == sid && ch->world() == R.phys.get() && !insideShip(sc, *ship, ch->position(), 0.3f)) out.push_back(id);
    }
    for (u32 id : in) realmEnter(sc, *ship, *sc.get(id));
    for (u32 id : out) realmExit(sc, *ship, *sc.get(id));
  }
  // props inside: bodies of the inside's world, drawn where it says
  for (auto& [sid, R] : g_realms) {
    Entity* ship = sc.get(sid);
    if (!ship) continue;
    for (auto it = R.props.begin(); it != R.props.end();) {
      Entity* pe = sc.get(it->first);
      if (!pe || pe->parent != sid || !pe->get<RigidBody>()) {
        R.phys->remove(it->second);
        it = R.props.erase(it);
      } else ++it;
    }
    for (u32 c : ship->children) {
      Entity* pe = sc.get(c);
      RigidBody* rb = pe ? pe->get<RigidBody>() : nullptr;
      if (!rb || !pe->enabled) continue;
      auto it = R.props.find(c);
      if (it == R.props.end()) {
        BodyDesc d;
        d.shape = rb->shape == PropShape::Box ? makeBoxShape(rb->size) : rb->shape == PropShape::Sphere ? makeSphereShape(rb->size.x) : makeCapsuleShape(rb->size.y, rb->size.x);
        d.pos = pe->pos;
        d.rot = pe->rot;
        d.motion = rb->motion;
        d.density = rb->density;
        d.friction = rb->friction;
        d.restitution = rb->restitution;
        d.layer = rb->layer;
        d.sensor = rb->isSensor;
        d.user = c;
        R.props[c] = R.phys->add(d);
      } else if (rb->motion == Motion::Dynamic) R.phys->drawTransform(it->second, pe->pos, pe->rot);
    }
  }
}

void registerFlightRealms() {
  // characters made for an entity inside a walk-in ship live in its inside
  engine().characterWorld = [](const Entity& e) -> Physics* {
    auto it = g_realms.find(e.parent);
    return it == g_realms.end() ? nullptr : it->second.phys.get();
  };
  registerCommand("realm.info", "realm.info: ship insides (their physics worlds): bodies, characters, gravity", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    json r = json::array();
    for (auto& [id, R] : g_realms) {
      Entity* e = sc.get(id);
      json people = json::array();
      for (auto& [eid, ee] : sc.entities())
        if (Character* ch = en.character(eid, false); ch && ch->world() == R.phys.get()) {
          dvec3 p = ch->position();
          vec3 v = ch->velocity();
          people.push_back({{"id", eid}, {"name", ee->name}, {"local", {p.x, p.y, p.z}}, {"vel", {v.x, v.y, v.z}}, {"onGround", ch->onGround()},
                            {"enabled", ch->enabled()}});
        }
      r.push_back({{"ship", id}, {"name", e ? e->name : "?"}, {"bodies", R.phys->bodyCount()}, {"props", R.props.size()},
                   {"gravity", e && e->get<Ship>() ? e->get<Ship>()->interiorGravity : 0.0f}, {"people", people}});
    }
    return r;
  });
}

}  // namespace kosmos
