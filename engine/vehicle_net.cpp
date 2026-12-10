// vehicle_net.cpp: driving over the network. A client's player gets into a server's car (or hovercraft, flyer):
//   - the client asks (RPC vehicle.enter); the server checks reach and hands the car to that client (NetObject.owner),
//     so the client's Car behaviour runs (camera, HUD, getting out) and its driving goes out as commands (the "Car"
//     NetMover) with the player's own, at the command tick;
//   - both sides queue the commands and the physics uses one per fixed step (a step hook), so the server's car and the
//     client's predicted car run the same inputs for the same steps; each side keeps the car's state after each command;
//   - the server acknowledges with its state for the last command it used; the client compares it with its own for that
//     command and eases its car toward the server's (a fifth of the difference per acknowledgement; a big difference
//     is taken at once), moving its later states with it. No rewinding: Jolt is not replayed;
//   - getting out (RPC vehicle.exit) gives the car back to the server and the player back to their commands.
// net.sim <lag> shows how it holds up; vehicle.net prints queue lengths and errors.
#include <deque>

#include "camera_rig.h"
#include "kosmos.h"
#include "net.h"
#include "vehicles.h"

namespace kosmos {

namespace {

struct NetDrive {
  std::deque<std::pair<u32, DriveInput>> q;   // commands waiting for a physics step
  u32 consumed = 0;                           // the command the body runs now
  DriveInput cur;
  float steer = 0;
  NetMoverState last;                         // the body after the first step that ran `consumed`
  bool fresh = false;                         // `consumed` was taken for the step just run
  bool buffering = true;                      // server: waiting for a couple of commands before going on (jitter)
  std::deque<NetMoverState> hist;             // client: after each command it ran (to compare with the server's)
  u64 steps = 0, underruns = 0, skips = 0, acks = 0, snaps = 0, missing = 0;
  double errSum = 0, errMax = 0, angMax = 0, velMax = 0;
  std::deque<std::pair<double, float>> recent;
  std::deque<std::string> snapLog;
};
std::unordered_map<u32, NetDrive> g_nd;
int g_hook = 0;
u32 g_hookGen = 0;
bool g_reconcile = true;   // (vehicle.net reconcile off: tests)

Scene& sc() { return engine().scene; }

NetMoverState stateOf(BodyId b, u32 seq) {
  NetMoverState s;
  s.seq = seq;
  physics().transform(b, s.pos, s.rot);
  s.vel = physics().velocity(b);
  s.angVel = physics().angularVelocity(b);
  physics().vehicleState(b, s.extra);   // engine, gear, clutch, wheel spins (wheeled vehicles)
  if (Entity* e = sc().get((u32)physics().userOf(b)))
    if (Flyer* f = e->get<Flyer>()) s.extra = {(float)f->heading};   // (the heading it holds is its own state)
  return s;
}

// before every fixed physics step: each network-driven vehicle takes its next command
void stepHook(float h) {
  bool client = net::role() == NetRole::Client;
  for (auto& [id, nd] : g_nd) {
    Entity* e = sc().get(id);
    BodyId b = e ? driveBody(*e) : NO_BODY;
    if (!e || b == NO_BODY) continue;
    if (nd.consumed && nd.fresh) {   // where one step of that command left it (both sides compare exactly this)
      nd.last = stateOf(b, nd.consumed);
      if (client) {
        nd.hist.push_back(nd.last);
        while (nd.hist.size() > 240) nd.hist.pop_front();
      }
    }
    nd.fresh = false;
    // the server keeps two commands in hand against jitter: after running dry it waits for two again
    size_t want = client ? 1 : 3;
    if (nd.buffering && nd.q.size() >= want) nd.buffering = false;
    if (!nd.q.empty() && !nd.buffering) {
      while (nd.q.size() > want + 4) nd.q.pop_front(), nd.skips++;   // fallen behind (a burst after a stall): catch up
      nd.consumed = nd.q.front().first;
      nd.cur = nd.q.front().second;
      nd.q.pop_front();
      nd.fresh = true;
    } else if (nd.consumed) {   // none came in time: the last one goes on
      nd.underruns++;
      if (!client) nd.buffering = true;
    }
    nd.steps++;
    driveApply(*e, shapeDrive(*e, nd.cur, nd.steer, h));
  }
}

// ---- the mover --------------------------------------------------------------------------------------------------------
void moverGather(Entity& e, Script& s, NetCmd& c) {
  int local = localIndexOf(s.props.value("driver", 0u));
  if (local < 0) {
    c.move = vec2(0);
    return;
  }
  DriveInput in = readDrive(engine(), engine().players[local]);
  c.move = glm::clamp(vec2(in.steer, in.throttle - in.brake), vec2(-1), vec2(1));
  c.set("handbrake", in.handbrake > 0.5f);
  c.set("jump", in.lift > 0);
  c.set("crouch", in.lift < 0);
  (void)e;
}
void moverStep(Scene&, Entity& e, Script&, const NetCmd& c, float) {
  DriveInput in;
  in.steer = c.move.x;
  in.throttle = std::max(0.0f, c.move.y);
  in.brake = std::max(0.0f, -c.move.y);
  in.handbrake = c.down("handbrake") ? 1.0f : 0.0f;
  in.lift = (c.down("jump") ? 1.0f : 0.0f) - (c.down("crouch") ? 1.0f : 0.0f);
  g_nd[e.id].q.push_back({c.seq, in});
}
bool moverSample(Entity& e, NetMoverState& st) {
  auto it = g_nd.find(e.id);
  if (it == g_nd.end() || !it->second.last.seq) return false;
  st = it->second.last;
  return true;
}
void moverReconcile(Entity& e, const NetMoverState& server) {
  NetDrive& nd = g_nd[e.id];
  while (!nd.hist.empty() && nd.hist.front().seq < server.seq) nd.hist.pop_front();
  if (nd.hist.empty() || nd.hist.front().seq != server.seq) {
    nd.missing++;
    return;
  }
  NetMoverState mine = nd.hist.front();
  BodyId b = driveBody(e);
  if (b == NO_BODY) return;
  dvec3 dp = server.pos - mine.pos;
  vec3 dv = server.vel - mine.vel, dw = server.angVel - mine.angVel;
  dquat dq = glm::normalize(server.rot * glm::inverse(mine.rot));
  if (dq.w < 0) dq = -dq;
  double ang = 2 * std::acos(std::clamp(dq.w, -1.0, 1.0));
  double err = glm::length(dp);
  double now = nowSeconds();
  nd.acks++;
  nd.errSum += err;
  nd.errMax = std::max(nd.errMax, err);
  nd.recent.push_back({now, (float)err});
  while (!nd.recent.empty() && now - nd.recent.front().first > 5) nd.recent.pop_front();
  nd.angMax = std::max(nd.angMax, ang);
  nd.velMax = std::max(nd.velMax, (double)glm::length(dv));
  // tumbling (rolling over, flipped, airborne and spinning) Jolt amplifies the smallest difference: the server's state
  // is taken whole at every acknowledgement instead of eased toward
  vec3 wNow = physics().angularVelocity(b);
  bool tumbling = glm::length(wNow) > 1.2f || glm::dot(vec3(e.rot * dvec3(0, 1, 0)), vec3(vehicleUp(sc(), e))) < 0.6f;
  bool snap = err > 4 || ang > 0.6 || (tumbling && (err > 0.03 || ang > glm::radians(1.0)));   // (logged: a roll or a crash)
  if (snap) {
    nd.snaps++;
    nd.snapLog.push_back(strf("seq %u: %.2f m, %.0f deg, %.1f m/s", server.seq, err, glm::degrees(ang), glm::length(dv)));
    if (nd.snapLog.size() > 6) nd.snapLog.pop_front();
  }
  // within a few centimetres and a degree it is left alone (every acknowledgement would nudge it: a fine shimmer)
  if (!g_reconcile || (!snap && err < 0.03 && ang < glm::radians(1.0) && glm::length(dv) < 0.15f)) return;
  // the body takes the server's place and turn at once (what it would be now had it been right then; the drawn car
  // eases over), and a quarter of its speed difference (a whole one would jolt the camera every acknowledgement)
  float kv = snap ? 1.0f : 0.25f;
  if (Flyer* f = e.get<Flyer>(); f && server.extra.size() == 1 && mine.extra.size() == 1) f->heading += server.extra[0] - mine.extra[0];
  physics().nudge(b, dp, dq);
  physics().setVelocity(b, physics().velocity(b) + dv * kv);
  physics().setAngularVelocity(b, physics().angularVelocity(b) + dw * kv);
  addDrawOffset(e.id, -dp, glm::inverse(dq));
  // the drivetrain: the server's gear and clutch, its engine and wheels' speed differences
  if (server.extra.size() >= 3 && server.extra.size() == mine.extra.size()) {
    std::vector<float> now;
    bool gearOff = std::lround(server.extra[1]) != std::lround(mine.extra[1]), rpmOff = std::abs(server.extra[0] - mine.extra[0]) > 300;
    if ((gearOff || rpmOff || snap) && physics().vehicleState(b, now) && now.size() == server.extra.size()) {
      now[0] += server.extra[0] - mine.extra[0];
      now[1] = server.extra[1], now[2] = server.extra[2];
      for (size_t i = 3; i < now.size(); i++) now[i] += server.extra[i] - mine.extra[i];
      physics().setVehicleState(b, now);
    }
  }
  for (auto& h : nd.hist) {   // the commands still in flight: their predictions move with it (not counted again)
    h.pos += dp;
    h.rot = glm::normalize(dq * h.rot);
    h.vel += dv * kv;
    h.angVel += dw * kv;
  }
  nd.last = nd.hist.back();
}

// ---- getting in and out ------------------------------------------------------------------------------------------------
Entity* carArg(const json& a) {
  Entity* e = sc().get(a.value("car", 0u));
  Script* s = e ? e->get<Script>() : nullptr;
  return e && s && s->behaviour == "Car" && drivable(*e) ? e : nullptr;
}
int ownerOf(const Entity& e) {
  auto* n = e.get<NetObject>();
  return n ? n->owner : 0;
}
void setOwner(Entity& e, int peer) {
  NetObject* n = e.get<NetObject>();
  if (!n) n = sc().add<NetObject>(&e);
  n->owner = peer;
}

// server: a client's player gets in
void onEnter(const NetCall& c) {
  Entity* car = carArg(c.args);
  Entity* pe = sc().get(c.args.value("player", 0u));
  if (car && pe) vehicleNetEnter(*car, *pe, c.from);
}
// the client: in we are (the car becomes ours to drive)
void onEntered(const NetCall& c) {
  Entity* car = carArg(c.args);
  Entity* pe = sc().get(c.args.value("player", 0u));
  int local = pe ? localIndexOf(pe->id) : -1;
  if (!car || !pe || local < 0) return;
  enterVehicle(sc(), *car, *car->get<Script>(), *pe, local);
  g_nd.erase(car->id);
}
// server: the client got out (where its player now stands)
void onExit(const NetCall& c) {
  Entity* car = carArg(c.args);
  if (!car || ownerOf(*car) != c.from) return;
  Script* s = car->get<Script>();
  Entity* pe = sc().get(s->props.value("driver", 0u));
  dvec3 out = car->pos;
  if (c.args.contains("pos") && c.args["pos"].is_array() && c.args["pos"].size() == 3) out = dvec3(c.args["pos"][0], c.args["pos"][1], c.args["pos"][2]);
  if (glm::distance(out, car->pos) > 12) out = car->pos + vehicleUp(sc(), *car) * 2.0;   // (not a teleport)
  setOwner(*car, 0);
  g_nd.erase(car->id);
  if (pe && ownerOf(*pe) == c.from) exitVehicle(sc(), *car, *s, &out);
  else s->props["driver"] = 0;
  KLOG("net: peer %d left %s", c.from, car->name.c_str());
}
void onFlip(const NetCall& c) {
  Entity* car = carArg(c.args);
  if (car && ownerOf(*car) == c.from) vehicleFlip(*car, true);
}

// every frame: clients ask to get in; the server keeps remote drivers with their cars and takes back cars whose
// driver left; finished entries go
void frame(double) {
  Engine& en = engine();
  NetRole role = net::role();
  if (!en.playing() || role == NetRole::Off) return;
  Physics& P = physics();
  if (P.ready() && (g_hookGen != P.generation() || !g_hook)) {
    if (g_hook) P.removeStepHook(g_hook);
    g_hook = P.addStepHook(stepHook);
    g_hookGen = P.generation();
  }
  std::erase_if(g_nd, [](auto& kv) {
    Entity* e = sc().get(kv.first);
    return !e || !net::movesFromCommands(*e);
  });
  if (role == NetRole::Client && !en.paused) {
    for (auto& lp : en.players) {
      Entity* pe = sc().get(lp.entity);
      if (!pe || !pe->enabled || !actions().pressed("vehicle_toggle", en.input, lp.pad, en.gameInput)) continue;
      Entity* best = nullptr;
      double bd = 1e9;
      for (auto& [id, e] : sc().entities()) {
        Script* s = e->get<Script>();
        if (!s || s->behaviour != "Car" || !drivable(*e) || e->parent != pe->parent || s->props.value("driver", 0u)) continue;
        vec3 half = e->get<Vehicle>() ? e->get<Vehicle>()->d.halfSize : vec3(2);
        double d = glm::distance(e->pos, pe->pos);
        if (d < glm::length(half) + 2.5 && d < bd) bd = d, best = e.get();
      }
      if (best) net::rpc(0, "vehicle.enter", json{{"car", best->id}, {"player", pe->id}});
    }
  }
  if (role == NetRole::Host) {
    std::vector<int> peers;
    for (auto& p : net::players()) peers.push_back(p.peer);
    for (auto& [id, e] : sc().entities()) {
      Script* s = e->get<Script>();
      int owner = ownerOf(*e);
      if (!s || s->behaviour != "Car" || owner == 0) continue;
      Entity* pe = sc().get(s->props.value("driver", 0u));
      if (std::find(peers.begin(), peers.end(), owner) == peers.end() || !pe) {   // the driver left the game
        setOwner(*e, 0);
        s->props["driver"] = 0;
        g_nd.erase(id);
        continue;
      }
      if (Character* ch = en.character(pe->id, false)) {   // the driver rides along here too
        ch->setPosition(e->pos + vehicleUp(sc(), *e) * 0.8);
        pe->pos = ch->position();
      }
    }
  }
}

}  // namespace

bool vehicleNetEnter(Entity& car, Entity& pe, int peer) {
  Script* s = car.get<Script>();
  if (!s || s->behaviour != "Car" || !drivable(car) || peer <= 0 || ownerOf(pe) != peer || !pe.enabled) return false;
  if (s->props.value("driver", 0u) || ownerOf(car) != 0) return false;
  vec3 half = car.get<Vehicle>() ? car.get<Vehicle>()->d.halfSize : vec3(2);
  if (pe.parent != car.parent || glm::distance(pe.pos, car.pos) > glm::length(half) + 4.0) return false;
  enterVehicle(sc(), car, *s, pe, -1);
  setOwner(car, peer);
  g_nd.erase(car.id);
  net::rpc(peer, "vehicle.entered", json{{"car", car.id}, {"player", pe.id}});
  KLOG("net: peer %d drives %s", peer, car.name.c_str());
  return true;
}

void registerVehicleNet() {
  net::registerMover({"Car", moverStep, moverGather, moverSample, moverReconcile});
  RpcOptions any;
  any.from = RpcFrom::AnyPeer;
  any.perSecond = 20;
  net::rpcRegister("vehicle.enter", onEnter, any);
  net::rpcRegister("vehicle.exit", onExit, any);
  net::rpcRegister("vehicle.flip", onFlip, any);
  net::rpcRegister("vehicle.entered", onEntered);
  engine().addUpdateHook(frame);
  registerCommand("vehicle.roll", "vehicle.roll [entity]: tests: kick a vehicle up and over onto its side or roof (network rollover tests)", [](auto& a) {
    Scene& s = sc();
    Entity* e = nullptr;
    if (a.size() > 1) e = s.get((u32)std::atoi(a[1].c_str()));
    if (!e)
      for (auto& [id, x] : s.entities())
        if (drivable(*x)) e = x.get();
    BodyId b = e ? driveBody(*e) : NO_BODY;
    if (b == NO_BODY) return json{{"error", "no vehicle here"}};
    float m = physics().mass(b);
    vec3 up = vec3(vehicleUp(s, *e)), fwd = vec3(e->rot * dvec3(0, 0, -1));
    physics().addImpulse(b, up * (m * 6.0f));
    physics().addAngularImpulse(b, physics().inertiaTimes(b, fwd * 7.0f));
    return json{{"rolled", e->name}};
  });
  registerCommand("vehicle.net", "vehicle.net [reconcile on|off]: network driving: vehicles driven by commands, queues, prediction error against the server", [](auto& a) {
    if (a.size() > 2 && a[1] == "reconcile") g_reconcile = a[2] == "on";
    json r = json::array();
    double now = nowSeconds();
    for (auto& [id, nd] : g_nd) {
      Entity* e = sc().get(id);
      double rs = 0, rm = 0;
      int rn = 0;
      for (auto& [t, v] : nd.recent)
        if (now - t < 5) rs += v, rm = std::max(rm, (double)v), rn++;
      r.push_back({{"id", id}, {"name", e ? e->name : "?"}, {"owner", e ? ownerOf(*e) : -1}, {"queue", nd.q.size()}, {"command", nd.consumed},
                   {"steps", nd.steps}, {"underruns", nd.underruns}, {"skips", nd.skips}, {"acks", nd.acks}, {"snaps", nd.snaps}, {"missing", nd.missing},
                   {"errMeanMm", nd.acks ? nd.errSum / nd.acks * 1000 : 0.0}, {"errMaxMm", nd.errMax * 1000}, {"errRecentMeanMm", rn ? rs / rn * 1000 : 0.0},
                   {"errRecentMaxMm", rm * 1000}, {"angMaxDeg", glm::degrees(nd.angMax)}, {"velErrMax", nd.velMax}, {"snapLog", nd.snapLog}});
    }
    return json{{"role", net::role() == NetRole::Host ? "host" : net::role() == NetRole::Client ? "client" : "off"}, {"vehicles", r}};
  });
}

}  // namespace kosmos
