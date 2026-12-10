// flight_frames.cpp: physics frames and seamless switching between them (flight.h). The idea of switching the reference
// body at a sphere with hysteresis is from Zylann's solar_system_demo (solar_system/solar_system.gd: 3.0 R in, 3.1 R
// out); here the switch also carries the velocity exactly (its TODO), the frames are a planet's turning frame and
// inertial space frames, and what moves near the player goes along.
#include <algorithm>

#include "flight.h"
#include "net.h"
#include "physics_components.h"

namespace kosmos {

namespace {

std::vector<FrameSwitch> g_log;
std::vector<std::function<void(u32, u32, u32)>> g_listeners;
std::unordered_set<u32> g_frozenChars;   // characters this file held when their frame stopped being simulated
double g_bubble = 3000;                  // m: what moves this near the focus switches with it
bool g_auto = true;                      // frame.auto off: switches only by hand (tests)
u64 g_framesMadeFor = ~0ull;             // the play session space frames were made for (scene revision at play start)

json fail(const std::string& m) { return json{{"error", m}}; }
json v3(dvec3 v) { return json::array({v.x, v.y, v.z}); }

Entity* entArg(Scene& sc, const std::string& s) {
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

bool isFrame(const Entity* e) { return e && (e->get<Body>() || e->get<Terrain>() || e->get<SpaceFrame>()); }

// a body's world velocity: its orbit's, and its parent's (moons)
dvec3 bodyVelocity(const Scene& sc, const Entity* e) {
  dvec3 v(0);
  for (int depth = 0; e && depth < 8; depth++) {
    const Entity* p = sc.get(e->parent);
    const Body* b = e->get<Body>();
    const Body* pb = p ? p->get<Body>() : nullptr;
    if (b && pb && b->onRails) v += b->orbit.velocity(sc.time, pb->mu);
    e = p;
  }
  return v;
}

// the body an entity moves with in the main physics world (any kind), and whether it is free to move
BodyId movingBody(const Entity& e, bool* dynamic = nullptr) {
  bool dyn = false;
  BodyId b = NO_BODY;
  if (auto* rb = e.get<RigidBody>(); rb && rb->body != NO_BODY) b = rb->body, dyn = rb->motion == Motion::Dynamic;
  else if (auto* g = e.get<Grid>(); g && g->body != NO_BODY) b = g->body, dyn = g->physicsMode == GridPhysics::Dynamic;
  else if (BodyId s = shipBody(e); s != NO_BODY) b = s, dyn = true;
  else if (BodyId d = driveBody(e); d != NO_BODY) b = d, dyn = true;
  if (b != NO_BODY && !physics().exists(b)) b = NO_BODY;
  if (dynamic) *dynamic = dyn && b != NO_BODY;
  return b;
}

// drop an entity's bodies from the main world: it stays where it is until physics comes back to its frame
void freeze(Scene& sc, Entity& e) {
  Physics& P = physics();
  if (auto* rb = e.get<RigidBody>(); rb && rb->body != NO_BODY) P.remove(rb->body), rb->body = NO_BODY;
  if (auto* g = e.get<Grid>(); g && g->body != NO_BODY) P.remove(g->body), g->body = NO_BODY;
  if (auto* v = e.get<Vehicle>()) v->onRemove(sc);
  if (auto* h = e.get<HoverCraft>()) h->onRemove(sc);
  if (auto* f = e.get<Flyer>()) f->onRemove(sc);
  if (auto* s = e.get<Ship>(); s && s->body != NO_BODY) P.remove(s->body), s->body = NO_BODY;
  if (Character* ch = engine().character(e.id, false); ch && ch->world() == &P && ch->enabled()) {
    ch->setEnabled(false);
    g_frozenChars.insert(e.id);
  }
}

}  // namespace

dvec3 FrameMotion::velocityAt(dvec3 local, dvec3 localVel) const { return vel + glm::cross(spin, rot * local) + rot * localVel; }

namespace frames {

bool authority() { return net::role() != NetRole::Client; }
const std::vector<FrameSwitch>& log() { return g_log; }
void onSwitch(std::function<void(u32, u32, u32)> fn) { g_listeners.push_back(std::move(fn)); }

FrameKind kind(const Scene& sc, u32 f) {
  const Entity* e = sc.get(f);
  if (!e) return FrameKind::None;
  if (e->get<SpaceFrame>()) return FrameKind::Space;
  if (const Terrain* t = e->get<Terrain>()) return t->p.shape == TerrainShape::Plane ? FrameKind::Flat : FrameKind::Planet;
  if (e->get<Body>()) return FrameKind::Planet;   // (a body without land: a gas giant's own frame)
  return FrameKind::None;
}

u32 frameOf(const Scene& sc, u32 id) {
  const Entity* e = sc.get(id);
  for (e = e ? sc.get(e->parent) : nullptr; e; e = sc.get(e->parent))
    if (isFrame(e)) return e->id;
  return 0;
}

u32 bodyOf(const Scene& sc, u32 f) {
  const Entity* e = sc.get(f);
  if (!e) return 0;
  if (e->get<SpaceFrame>()) e = sc.get(e->parent);
  return e && e->get<Body>() ? e->id : 0;
}

u32 spaceOf(Scene& sc, u32 body, bool create) {
  Entity* be = sc.get(body);
  if (!be || !be->get<Body>()) return 0;
  for (u32 c : be->children)
    if (Entity* ce = sc.get(c); ce && ce->get<SpaceFrame>()) return c;
  if (!create || !authority()) return 0;
  Entity* f = sc.create(be->name + " space", body);
  f->pos = dvec3(0);
  f->rot = dquat(1, 0, 0, 0);
  sc.add<SpaceFrame>(f);
  return f->id;
}

FrameMotion motion(const Scene& sc, u32 f) {
  FrameMotion m;
  const Entity* e = sc.get(f);
  if (!e) return m;
  WorldXf w = sc.world(e);
  m.pos = w.pos;
  m.rot = w.rot;
  FrameKind k = kind(sc, f);
  if (k == FrameKind::Space) m.vel = bodyVelocity(sc, sc.get(e->parent));
  else if (k == FrameKind::Planet) {
    m.vel = bodyVelocity(sc, e);
    if (const Body* b = e->get<Body>(); b && b->spin.period != 0) m.spin = w.rot * dvec3(0, TAU / b->spin.period, 0);   // its day
  }
  return m;
}

dvec3 gravityIn(const Scene& sc, u32 f, dvec3 local) {
  const Entity* be = sc.get(bodyOf(sc, f));
  const Body* b = be ? be->get<Body>() : nullptr;
  return b ? b->gravityAt(local) : dvec3(0);
}

double soiRadius(const Scene& sc, u32 body) {
  const Entity* e = sc.get(body);
  const Body* b = e ? e->get<Body>() : nullptr;
  if (!b) return 0;
  const Entity* p = sc.get(e->parent);
  const Body* pb = p ? p->get<Body>() : nullptr;
  if (!pb) return 1e300;   // the star: everything
  return std::max(sphereOfInfluence(b->orbit.a, b->mu, pb->mu), b->radius * 3);
}
double entryRadius(const Scene& sc, u32 body) {
  const Entity* e = sc.get(body);
  const Body* b = e ? e->get<Body>() : nullptr;
  const Terrain* t = e ? e->get<Terrain>() : nullptr;
  if (!b || !t || t->p.shape != TerrainShape::Sphere || b->kind == BodyKind::Star) return 0;   // no land: stay in space
  double top = t->p.maxHeight;
  if (const Atmosphere* a = e->get<Atmosphere>()) top = std::max(top, (double)a->height);
  return b->radius + top + 150;   // over the highest mountain and the air: nothing to hit, no wind to feel
}
double exitRadius(const Scene& sc, u32 body) {
  double r = entryRadius(sc, body);
  return r > 0 ? r + 150 : 0;
}

bool switchTo(Scene& sc, u32 id, u32 to) {
  Entity* e = sc.get(id);
  Entity* te = sc.get(to);
  if (!e || !te || !isFrame(te) || e->parent == to || id == to) return false;
  u32 from = e->parent;
  FrameMotion A = motion(sc, from), B = motion(sc, to);
  Physics& P = physics();
  bool dyn = false;
  BodyId b = movingBody(*e, &dyn);
  Character* ch = engine().character(id, false);
  if (ch && ch->world() != &P) ch = nullptr;   // (inside a ship: it rides along)
  // where it is and how it moves (the physics state, not the drawn one)
  dvec3 pos = e->pos, com = e->pos, drawn = e->pos, from0 = e->pos;
  dquat rot = e->rot, drawnRot = e->rot, fromRot = e->rot;
  vec3 v(0), w(0);
  bool hasPrev = false;
  if (b != NO_BODY) {
    P.transform(b, pos, rot);
    com = P.centerOfMass(b);
    v = P.velocity(b);
    w = P.angularVelocity(b);
    hasPrev = P.prevPose(b, from0, fromRot);
  } else if (ch) {
    pos = com = ch->position();
    v = ch->velocity();
    from0 = ch->drawFrom();
    hasPrev = true;
  }
  // into the world and out into the new frame (positions exact in doubles; the frames' own motion carried)
  auto mapP = [&](dvec3 p) { return B.toLocal(A.toWorld(p)); };
  auto mapQ = [&](dquat q) { return glm::normalize(glm::inverse(B.rot) * (A.rot * q)); };
  dvec3 wcom = A.toWorld(com);
  dvec3 wv = A.velocityAt(com, dvec3(v));
  dvec3 ww = A.spin + A.rot * dvec3(w);
  dvec3 nv = glm::inverse(B.rot) * (wv - B.vel - glm::cross(B.spin, wcom - B.pos));
  dvec3 nw = glm::inverse(B.rot) * (ww - B.spin);
  dvec3 np = mapP(pos);
  dquat nr = mapQ(rot);
  FrameSwitch L;
  L.time = sc.time;
  L.entity = id, L.from = from, L.to = to;
  L.worldPos = A.toWorld(pos);
  L.worldVelBefore = wv;
  L.localVelBefore = dvec3(v);
  L.localVelAfter = nv;
  L.worldVelAfter = B.velocityAt(B.toLocal(wcom), nv);
  L.posError = glm::length(B.toWorld(np) - L.worldPos);
  dvec3 drawnWorld = A.toWorld(drawn);
  // reparent, keeping the drawn pose where it is
  sc.setParent(id, to, false);
  e->pos = mapP(drawn);
  e->rot = mapQ(drawnRot);
  L.drawError = glm::length(B.toWorld(e->pos) - drawnWorld);
  bool simulated = to == sc.activeFrame || from == sc.activeFrame;   // (activate makes `to` active right after)
  if (b != NO_BODY && simulated) {
    if (P.maxSpeed(b) < glm::length(nv) * 1.5 + 100) P.setMaxSpeed(b, (float)(glm::length(nv) * 1.5 + 1000));   // (Jolt's 500 m/s cap: space is faster)
    P.setTransform(b, np, nr);
    P.setVelocity(b, vec3(nv));
    P.setAngularVelocity(b, vec3(nw));
    if (hasPrev) P.setPrevPose(b, mapP(from0), mapQ(fromRot));
  } else if (ch && simulated) {
    ch->setPosition(np);
    ch->setVelocity(vec3(nv));
    if (hasPrev) ch->setDrawFrom(mapP(from0));
  }
  if (Script* s = e->get<Script>(); s && s->props.contains("q") && s->props["q"].is_array() && s->props["q"].size() == 4) {
    auto& a = s->props["q"];   // a player's facing lives in its props (Character, Player behaviours)
    dquat q = mapQ(glm::normalize(dquat(a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>())));
    s->props["q"] = {q.w, q.x, q.y, q.z};
  }
  g_log.push_back(L);
  if (g_log.size() > 64) g_log.erase(g_log.begin());
  KLOG("frame switch: %s  %s -> %s  |v| %.3f m/s local -> %.3f m/s local, world %.6f -> %.6f m/s (dv %.2e), dpos %.2e m, drawn %.2e m",
       e->name.c_str(), sc.get(from) ? sc.get(from)->name.c_str() : "-", te->name.c_str(), glm::length(v), glm::length(nv), glm::length(wv),
       glm::length(L.worldVelAfter), glm::length(L.worldVelAfter - wv), L.posError, L.drawError);
  for (auto& fn : g_listeners) fn(id, from, to);
  return true;
}

void activate(Scene& sc, u32 to, u32 focus) {
  u32 from = sc.activeFrame;
  if (from == to || !isFrame(sc.get(to))) return;
  Physics& P = physics();
  Entity* fe = sc.get(focus);
  dvec3 fpos = fe ? fe->pos : dvec3(0);
  if (fe) {
    bool d;
    if (BodyId b = movingBody(*fe, &d); b != NO_BODY) fpos = P.centerOfMass(b);
  }
  FrameKind kFrom = kind(sc, from);
  double floorR = kFrom == FrameKind::Planet ? entryRadius(sc, from) : 0;   // leaving the land: only what is above it goes
  std::vector<u32> carry, hold;
  for (auto& [id, e] : sc.entities()) {
    if (e->parent != from || id == to) continue;
    if (id == focus) {
      carry.push_back(id);
      continue;
    }
    bool dyn = false;
    BodyId b = movingBody(*e, &dyn);
    Character* ch = engine().character(id, false);
    bool walker = ch && ch->world() == &P && ch->enabled();
    dvec3 p = b != NO_BODY ? P.centerOfMass(b) : walker ? ch->position() : e->pos;
    bool near = glm::distance(p, fpos) < g_bubble && (floorR <= 0 || glm::length(p) > floorR);
    if ((dyn || walker) && near && fe && e->enabled) carry.push_back(id);
    else if (b != NO_BODY || walker || e->get<Grid>() || e->get<Vehicle>() || e->get<Ship>()) hold.push_back(id);
  }
  for (u32 id : hold)
    if (Entity* e = sc.get(id)) freeze(sc, *e);
  sc.activeFrame = to;
  for (u32 id : carry) switchTo(sc, id, to);
  // characters held in this frame before walk again
  for (auto it = g_frozenChars.begin(); it != g_frozenChars.end();) {
    Entity* e = sc.get(*it);
    Character* ch = e ? engine().character(*it, false) : nullptr;
    if (!e || !ch) it = g_frozenChars.erase(it);
    else if (e->parent == to) {
      ch->setPosition(e->pos);
      ch->setEnabled(true);
      it = g_frozenChars.erase(it);
    } else ++it;
  }
  // the world's surroundings: no turning frame (Coriolis) or sea in space; the origin near the focus there
  FrameKind k = kind(sc, to);
  Entity* te = sc.get(to);
  Body* tb = te ? te->get<Body>() : nullptr;
  P.frameSpin = k == FrameKind::Planet && tb && tb->spin.period != 0 ? vec3(0, (float)(TAU / tb->spin.period), 0) : vec3(0);
  if (k == FrameKind::Space) P.water.on = false;
  if (fe && k == FrameKind::Space) P.setOrigin(glm::round(fe->pos / 100.0) * 100.0);
  else if (k == FrameKind::Planet) P.setOrigin(dvec3(0));
  KLOG("frame: physics now simulates %s (%s), %d carried, %d held", te ? te->name.c_str() : "?", k == FrameKind::Space ? "space" : "planet",
       (int)carry.size(), (int)hold.size());
}

u32 focusOf(const Scene& sc, int local) {
  Engine& en = engine();
  if (local < 0 || local >= (int)en.players.size()) return 0;
  u32 pl = en.players[local].entity;
  const Entity* pe = sc.get(pl);
  if (!pe) return 0;
  Scene& msc = const_cast<Scene&>(sc);
  if (Entity* s = shipOf(msc, pl)) return s->id;
  return pl;
}

}  // namespace frames

// ---- every frame: make the space frames, follow the focus, keep the origin near it ---------------------------------
namespace {

dvec3 physicsPos(const Entity& e) {
  bool d;
  if (BodyId b = movingBody(e, &d); b != NO_BODY) return physics().centerOfMass(b);
  if (Character* ch = engine().character(e.id, false); ch && ch->world() == &physics()) return ch->position();
  return e.pos;
}

void ensureSpaceFrames(Scene& sc) {
  if (!frames::authority()) return;
  std::vector<u32> bodies;
  for (auto& [id, e] : sc.entities())
    if (e->get<Body>()) bodies.push_back(id);
  for (u32 b : bodies) frames::spaceOf(sc, b, true);
}

// where the focus belongs now (0: where it is)
u32 wantedFrame(Scene& sc, const Entity& fe) {
  u32 f = fe.parent;
  FrameKind k = frames::kind(sc, f);
  dvec3 p = physicsPos(fe);
  double r = glm::length(p);
  if (k == FrameKind::Planet) {
    double out = frames::exitRadius(sc, f);
    if (out > 0 && r > out) return frames::spaceOf(sc, f);
    return 0;
  }
  if (k != FrameKind::Space) return 0;
  u32 body = frames::bodyOf(sc, f);
  if (double in = frames::entryRadius(sc, body); in > 0 && r < in) return body;   // down into the air
  // into a child body's sphere of influence (a planet from the star's space, a moon from a planet's)
  FrameMotion M = frames::motion(sc, f);
  if (Entity* be = sc.get(body))
    for (u32 c : be->children) {
      Entity* ce = sc.get(c);
      if (!ce || !ce->get<Body>()) continue;
      double d = glm::distance(M.toLocal(sc.world(ce).pos), p);
      if (d < frames::soiRadius(sc, c) * 0.97) return frames::spaceOf(sc, c);
    }
  // out of this body's
  Entity* be = sc.get(body);
  Entity* pe = be ? sc.get(be->parent) : nullptr;
  if (pe && pe->get<Body>() && r > frames::soiRadius(sc, body) * 1.03) return frames::spaceOf(sc, pe->id);
  return 0;
}

}  // namespace

static void flightFramesUpdate(Scene& sc) {
  if (!sc.playing || !physics().ready()) return;
  if (g_framesMadeFor != physics().generation()) {   // (a new play: the space frames, once)
    g_framesMadeFor = physics().generation();
    g_frozenChars.clear();
    ensureSpaceFrames(sc);
  }
  u32 focus = frames::focusOf(sc, 0);
  Entity* fe = sc.get(focus);
  if (!fe) return;
  if (fe->parent != sc.activeFrame && isFrame(sc.get(fe->parent))) {   // moved there by the network or a load
    frames::activate(sc, fe->parent, focus);
    return;
  }
  // decided where the focus is simulated: a ship where it is flown, a player on the server
  bool decide = fe->get<Ship>() ? shipFlownHere(*fe) : frames::authority();
  if (g_auto && decide)
    if (u32 to = wantedFrame(sc, *fe); to && to != fe->parent) frames::activate(sc, to, focus);
  // space frames: Jolt's origin stays near the focus (its float parts exact hundreds of km out)
  if (frames::kind(sc, sc.activeFrame) == FrameKind::Space && fe->parent == sc.activeFrame) {
    dvec3 p = physicsPos(*fe);
    if (glm::length(p - physics().origin()) > 1000) physics().setOrigin(glm::round(p / 100.0) * 100.0);
  }
}

// the other flight files' parts
void registerShipComponent();
void registerFlightRealms();
void registerFlightPilot();
void flightShipsAfterStep(Scene& s, double dt);
void flightRealmsAfterStep(Scene& s, double dt);
void flightPilotAfterStep(Scene& s, double dt);
void registerFlightFrames();

void registerFlight() {
  registerShipComponent();
  registerFlightFrames();
  registerFlightRealms();
  registerFlightPilot();
}

void flightAfterStep(Scene& s, double dt) {
  KPROFILE("flight");
  flightShipsAfterStep(s, dt);
  flightPilotAfterStep(s, dt);
  flightRealmsAfterStep(s, dt);
  flightFramesUpdate(s);
}

void registerFlightFrames() {
  {
    ComponentType t{"SpaceFrame", "Space", "An inertial frame round its parent body (flight.h): ships in space live in one. Made by the game when play starts.", {},
                    [] { return std::make_unique<SpaceFrame>(); }};
    t.addable = false;
    registerComponentType(t);
  }
  registerCommand("frame.info", "frame.info [entity]: the physics frame, the focus (or entity): where it is and how fast (local and world), the switch radii", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : sc.get(frames::focusOf(sc, 0));
    json j = {{"activeFrame", sc.activeFrame}, {"activeName", sc.get(sc.activeFrame) ? sc.get(sc.activeFrame)->name : ""},
              {"kind", (int)frames::kind(sc, sc.activeFrame)}, {"origin", v3(physics().origin())}, {"switches", g_log.size()}};
    if (!e) return j;
    FrameMotion M = frames::motion(sc, e->parent);
    dvec3 p = physicsPos(*e);
    bool d;
    BodyId b = movingBody(*e, &d);
    dvec3 v = b != NO_BODY ? dvec3(physics().velocity(b)) : dvec3(0);
    if (Character* ch = en.character(e->id, false); b == NO_BODY && ch && ch->world() == &physics()) v = dvec3(ch->velocity());
    u32 body = frames::bodyOf(sc, e->parent);
    Entity* be = sc.get(body);
    Body* bb = be ? be->get<Body>() : nullptr;
    j.update(json{{"entity", e->id}, {"name", e->name}, {"frame", e->parent}, {"frameName", sc.get(e->parent) ? sc.get(e->parent)->name : ""},
                  {"frameKind", frames::kind(sc, e->parent) == FrameKind::Space ? "space" : "planet"}, {"body", be ? be->name : ""},
                  {"local", v3(p)}, {"r", glm::length(p)}, {"altitude", glm::length(p) - (bb ? bb->radius : 0.0)},
                  {"localVel", v3(v)}, {"speed", glm::length(v)}, {"worldVel", v3(M.velocityAt(p, v))}, {"worldPos", v3(M.toWorld(p))},
                  {"entryR", frames::entryRadius(sc, body)}, {"exitR", frames::exitRadius(sc, body)}, {"soiR", frames::soiRadius(sc, body)}});
    return j;
  });
  registerCommand("frame.log", "frame.log: the last frame switches (entity, frames, world velocity before/after, position and drawn-pose errors)", [](auto&) {
    Scene& sc = engine().scene;
    json r = json::array();
    for (auto& L : g_log)
      r.push_back({{"t", L.time}, {"entity", sc.get(L.entity) ? sc.get(L.entity)->name : std::to_string(L.entity)},
                   {"from", sc.get(L.from) ? sc.get(L.from)->name : ""}, {"to", sc.get(L.to) ? sc.get(L.to)->name : ""},
                   {"worldVelBefore", v3(L.worldVelBefore)}, {"worldVelAfter", v3(L.worldVelAfter)}, {"dvWorld", glm::length(L.worldVelAfter - L.worldVelBefore)},
                   {"speedLocalBefore", glm::length(L.localVelBefore)}, {"speedLocalAfter", glm::length(L.localVelAfter)},
                   {"posError", L.posError}, {"drawError", L.drawError}});
    return r;
  });
  registerCommand("frame.switch", "frame.switch <entity> <frame entity>: move it into another frame (velocity carried); with the focus, physics follows", [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 3) return fail("frame.switch <entity> <frame>");
    Entity* e = entArg(sc, a[1]);
    Entity* f = entArg(sc, a[2]);
    if (!e || !f) return fail("no such entity");
    if (e->id == frames::focusOf(sc, 0)) {
      frames::activate(sc, f->id, e->id);
      return json{{"activated", f->name}};
    }
    return json{{"switched", frames::switchTo(sc, e->id, f->id)}};
  });
  registerCommand("frame.auto", "frame.auto on|off: frames follow the player's ship by themselves (default on)", [](auto& a) {
    if (a.size() > 1) g_auto = a[1] == "on";
    return json{{"auto", g_auto}};
  });
  registerCommand("frame.bubble", "frame.bubble [m]: what moves this near the focus switches frames with it (3000)", [](auto& a) {
    if (a.size() > 1) g_bubble = std::stod(a[1]);
    return json{{"bubble", g_bubble}};
  });
}

}  // namespace kosmos
