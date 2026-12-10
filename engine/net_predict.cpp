// net_predict.cpp: input commands at a fixed tick, client-side prediction with server reconciliation, and the server
// running the same commands (server-authoritative movement). Main thread only.
//  Client: every tick (net.set tick, 60 Hz) each player this machine owns whose behaviour has a NetMover gets a
//  command (move vector, view, buttons) from the input actions; the mover runs it at once (prediction) and the command
//  goes to the server with the `redundancy` commands before it (unreliable: one lost packet loses nothing). The
//  player is drawn between the last two predicted ticks. When the server's state for a command arrives (in the
//  snapshot), the client compares it with what it predicted for that command; if they differ it goes back to the
//  server's state and runs the commands the server has not seen yet again (replay), and the visible jump is eased out.
//  Server: commands run as they arrive (Valve-style), at most as many as real time allows (move credit: no speed
//  hacks), missing ones (lost beyond the redundancy) are filled with the last one so both sides count the same ticks.
#include <enet/enet.h>

#include <algorithm>

#include "net_internal.h"

namespace kosmos {

// ---- command buttons --------------------------------------------------------------------------------------------------
static std::vector<std::string> g_buttons = {"jump", "run", "crouch", "use", "alt_use", "interact", "handbrake", "next_tool", "prev_tool", "crawl", "swim_up", "swim_down"};
namespace net {
std::vector<std::string>& commandButtons() { return g_buttons; }
int buttonBit(const std::string& action) {
  for (size_t i = 0; i < g_buttons.size() && i < 32; i++)
    if (g_buttons[i] == action) return (int)i;
  return -1;
}
double tickRate() { return S().tickRate; }
}  // namespace net
bool NetCmd::down(const char* button) const {
  int b = net::buttonBit(button);
  return b >= 0 && (buttons >> b & 1);
}
bool NetCmd::pressed(const char* button) const {
  int b = net::buttonBit(button);
  return b >= 0 && ((buttons & ~prev) >> b & 1);
}
void NetCmd::set(const char* button, bool on) {
  int b = net::buttonBit(button);
  if (b < 0) return;
  if (on) buttons |= 1u << b;
  else buttons &= ~(1u << b);
}

namespace net {

static Scene& sc() { return engine().scene; }

// ---- movers (registered per behaviour; a game module's are dropped when it unloads) ----------------------------------
struct MoverReg {
  NetMover m;
  int module = 0;
  std::weak_ptr<int> alive;   // the module's token: expires when its update hooks are dropped (hot reload, unload)
};
static std::vector<MoverReg> g_movers;

void registerMover(NetMover m) {
  std::erase_if(g_movers, [&](const MoverReg& r) { return r.m.behaviour == m.behaviour; });
  MoverReg r;
  r.module = currentModule();
  if (r.module) {   // tie it to the module: its update hooks die with it, and so does this token
    auto tok = std::make_shared<int>(0);
    r.alive = tok;
    engine().addUpdateHook([tok](double) {});
  }
  r.m = std::move(m);
  g_movers.push_back(std::move(r));
}
const NetMover* moverFor(const std::string& behaviour) {
  for (auto& r : g_movers)
    if (r.m.behaviour == behaviour && (r.module == 0 || !r.alive.expired())) return &r.m;
  return nullptr;
}
static const NetMover* moverOf(const Entity& e) {
  auto* s = e.get<Script>();
  return s ? moverFor(s->behaviour) : nullptr;
}

bool predictsHere(const Entity& e) {
  State& st = S();
  if (st.role != NetRole::Client || st.cstate != 3 || !st.serverMove) return false;
  auto* n = e.get<NetObject>();
  return n && n->owner == st.me && n->transform && moverOf(e);
}
bool movedByServer(const Entity& e) {
  State& st = S();
  if (st.role != NetRole::Host || !st.serverMove) return false;
  auto* n = e.get<NetObject>();
  return n && n->owner != 0 && n->transform && moverOf(e);
}
bool movesFromCommands(const Entity& e) { return predictsHere(e) || movedByServer(e); }

// ---- prediction state (client) and command state (server) ------------------------------------------------------------
struct Hist {
  NetCmd cmd;
  dvec3 pos{0};
  vec3 vel{0};
  CharacterState cs;   // a character's timers and stance after the command (a replay starts from the acked one's)
};
struct Pred {
  u32 seq = 0, acked = 0, latch = 0, lastButtons = 0;
  double acc = 0;
  std::deque<Hist> hist;       // commands the server has not acknowledged, and where each left us
  dvec3 prevPos{0}, curPos{0}; // the true predicted place before and after the last tick (drawn between them)
  dvec3 offset{0};             // a correction being eased out (drawn = true + offset)
  dvec3 render{0};
  bool started = false, ticked = false;
};
static std::unordered_map<u32, Pred> g_pred;
struct Srv {
  u32 lastSeq = 0, lastButtons = 0;
  NetCmd last;
  bool any = false;
};
static std::unordered_map<u32, Srv> g_srv;

struct Stats {
  u64 acks = 0, replays = 0, replayedCmds = 0, visible = 0, cmdsSent = 0, packets = 0, missing = 0;
  double errSum = 0, errMax = 0, offMax = 0;
  std::deque<std::pair<double, float>> recent;   // (time, error m) of the last few seconds
  double since = 0;
} g_stats;

void predictStart() {
  g_pred.clear();
  g_srv.clear();
  g_stats = Stats{};
  g_stats.since = nowSeconds();
}
void predictForget(u32 entity) { g_srv.erase(entity); }
void predictStop() {   // characters we drove by hand go back to physics stepping them
  for (auto& [id, p] : g_pred)
    if (Character* c = engine().character(id, false)) c->manual = false;
  for (auto& [id, s] : g_srv)
    if (Character* c = engine().character(id, false)) c->manual = false;
  g_pred.clear();
  g_srv.clear();
}
void setServerMovement(bool on) {
  if (S().serverMove == on) return;
  predictStop();
  S().serverMove = on;
  KLOG("net: movement is %s", on ? "server-authoritative (predicted)" : "client-authoritative (speed-checked)");
}

static bool physicsMover(const NetMover& m) { return (bool)m.sample; }   // a vehicle: its body moves it
static dvec3 truePos(Entity& e) {
  if (const NetMover* m = moverOf(e); m && m->sample) {
    NetMoverState st;
    if (m->sample(e, st)) return st.pos;
  }
  Character* c = engine().character(e.id, false);
  return c ? c->position() : e.pos;
}
static vec3 trueVel(Entity& e) {
  if (const NetMover* m = moverOf(e); m && m->sample) {
    NetMoverState st;
    if (m->sample(e, st)) return st.vel;
  }
  Character* c = engine().character(e.id, false);
  return c ? c->velocity() : vec3(0);
}
static int padOf(const Script& s) {
  int local = s.props.value("local", 0);
  auto& pl = engine().players;
  return local >= 0 && local < (int)pl.size() ? pl[local].pad : -1;
}
// keyboard and mouse only when they belong to the game (Engine::gameInput), gamepads always (as the Character reads them)
static bool inputOk(int) { return !engine().paused; }
static bool kbm() { return engine().gameInput; }

// Ported from Torque3D Engine/source/T3D/gameBase/moveList.cpp MoveList::getNextMove (MIT, Copyright (c) 2012
// GarageGames, LLC): a trigger counts for a move if it is held, or if it went down (and maybe up again) since the
// last move, so a tap shorter than a tick is never lost. Here the frames between ticks latch the held actions.
static void latchButtons(Pred& P, int pad) {
  if (!inputOk(pad)) return;
  Input& in = engine().input;
  Actions& A = actions();
  for (size_t i = 0; i < g_buttons.size() && i < 32; i++)
    if (A.down(g_buttons[i], in, pad, kbm()) || A.pressed(g_buttons[i], in, pad, kbm())) P.latch |= 1u << i;
}

static NetCmd gather(Entity& e, Script& s, Pred& P, const NetMover& m) {
  NetCmd c;
  int pad = padOf(s);
  latchButtons(P, pad);
  if (inputOk(pad)) {
    Input& in = engine().input;
    Actions& A = actions();
    c.move = glm::clamp(vec2(A.axis("move_left", "move_right", in, pad, kbm()), A.axis("move_back", "move_forward", in, pad, kbm())), vec2(-1), vec2(1));
  }
  c.buttons = P.latch;
  P.latch = 0;
  c.view = e.rot;
  c.pitch = (float)s.props.value("pitch", 0.0);
  if (m.gather) m.gather(e, s, c);
  c.prev = P.lastButtons;
  P.lastButtons = c.buttons;
  c.viewT = serverTime() - meanDelay();   // what we see of others is this far behind the server
  return c;
}

// what the wire keeps of a command: the client predicts with exactly what the server will run
static void quantizeCmd(NetCmd& c) {
  c.move = glm::round(glm::clamp(c.move, vec2(-1), vec2(1)) * 127.f) / 127.f;
  dquat q = glm::normalize(c.view);
  if (q.w < 0) q = -q;
  double v[4] = {q.w, q.x, q.y, q.z};
  for (double& x : v) x = (double)(i16)std::clamp(std::lround(x * 32767.0), -32767L, 32767L) / 32767.0;
  q = dquat(v[0], v[1], v[2], v[3]);
  c.view = glm::length(q) > 1e-6 ? q / glm::length(q) : dquat(1, 0, 0, 0);
  c.pitch = (float)(i16)std::clamp((int)std::lround(c.pitch * 10000.f), -32767, 32767) / 10000.f;
}

// ---- client: one tick ------------------------------------------------------------------------------------------------
static void tickOne(Entity& e, Script& s, Pred& P, const NetMover& m, float dt) {
  if (!physicsMover(m))
    if (Character* ch = engine().character(e.id, true)) ch->manual = true;
  NetCmd c = gather(e, s, P, m);
  quantizeCmd(c);
  c.seq = ++P.seq;
  if (!physicsMover(m)) e.pos = P.curPos;   // (a mover without a character works from the entity's true place)
  P.prevPos = P.curPos;
  m.step(sc(), e, s, c, dt);
  P.curPos = truePos(e);
  Character* chs = physicsMover(m) ? nullptr : engine().character(e.id, false);
  P.hist.push_back({c, P.curPos, trueVel(e), chs ? chs->state() : CharacterState{}});
  while (P.hist.size() > 256) P.hist.pop_front();   // (a server that stopped answering: keep the newest)
  P.ticked = true;
}

static void drawPredicted(Entity& e, Pred& P) {
  double step = 1.0 / std::clamp(S().tickRate, 10.0, 240.0);
  double a = std::clamp(P.acc / step, 0.0, 1.0);
  P.render = glm::mix(P.prevPos, P.curPos, a) + P.offset;
  if (const NetMover* m = moverOf(e); m && physicsMover(*m)) P.render = e.pos;   // (drawn where its body is)
  e.pos = P.render;
}

void predictEntityFrame(Entity& e, double dt) {
  Script* s = e.get<Script>();
  const NetMover* m = moverOf(e);
  if (!s || !m || !m->step) return;
  Pred& P = g_pred[e.id];
  if (!P.started) {
    P.started = true;
    P.curPos = P.prevPos = P.render = truePos(e);
  }
  latchButtons(P, padOf(*s));
  double step = 1.0 / std::clamp(S().tickRate, 10.0, 240.0);
  P.acc += std::max(0.0, dt);
  int n = 0;
  while (P.acc >= step && n < 8) {
    tickOne(e, *s, P, *m, (float)step);
    P.acc -= step;
    n++;
  }
  if (n == 8) P.acc = std::min(P.acc, step);   // (a long hitch: don't run away)
  P.offset *= std::exp(-std::max(0.0, dt) / 0.1);   // corrections ease out in ~0.1 s
  if (glm::length2(P.offset) < 1e-10) P.offset = dvec3(0);
  drawPredicted(e, P);
}

// quaternion and floats on the wire
static void putQuat(Writer& w, dquat q) {
  q = glm::normalize(q);
  if (q.w < 0) q = -q;
  double c[4] = {q.w, q.x, q.y, q.z};
  for (double v : c) w.u16_((u16)(i16)std::clamp(std::lround(v * 32767.0), -32767L, 32767L));
}
static dquat getQuat(Reader& r) {
  double c[4];
  for (double& v : c) v = (i16)r.u16_() / 32767.0;
  dquat q(c[0], c[1], c[2], c[3]);
  double l = glm::length(q);
  return l > 1e-6 ? q / l : dquat(1, 0, 0, 0);
}
static i8 q8(float v) { return (i8)std::clamp((int)std::lround(v * 127.f), -127, 127); }

// after the world update (the frame hook): draw at the predicted place again (physics put the character back on its
// own place), then send what this frame made
void predictAfterUpdate(double) {
  State& st = S();
  if (st.role != NetRole::Client || st.cstate != 3) return;
  Writer body;
  u64 n = 0;
  for (auto it = g_pred.begin(); it != g_pred.end();) {
    Entity* e = sc().get(it->first);
    if (!e || !predictsHere(*e)) {
      if (Character* c = engine().character(it->first, false)) c->manual = false;
      it = g_pred.erase(it);
      continue;
    }
    Pred& P = it->second;
    if (const NetMover* m = moverOf(*e); !m || !physicsMover(*m)) e->pos = P.render;
    if (P.ticked && !P.hist.empty()) {   // the newest commands (all the server lacks, up to `redundancy`)
      P.ticked = false;
      size_t k = std::min<size_t>(P.hist.size(), (size_t)std::clamp(st.redundancy, 1, 32));
      const Hist* first = &P.hist[P.hist.size() - k];
      body.var(it->first);
      body.u8_((u8)k);
      body.var(first->cmd.seq);
      double base = P.hist.back().cmd.viewT;
      body.f64(base);
      for (size_t i = P.hist.size() - k; i < P.hist.size(); i++) {
        const NetCmd& c = P.hist[i].cmd;
        body.u8_((u8)q8(c.move.x));
        body.u8_((u8)q8(c.move.y));
        putQuat(body, c.view);
        body.u16_((u16)(i16)std::clamp((int)std::lround(c.pitch * 10000.f), -32767, 32767));
        body.var(c.buttons);
        body.svar(std::llround((c.viewT - base) * 10000.0));   // 0.1 ms
      }
      n++;
      g_stats.cmdsSent++;
    }
    ++it;
  }
  if (!n) return;
  Writer w(C_CMDS);
  writeAcks(w);
  w.f64(nowSeconds());
  w.u16_((u16)std::clamp(st.rtt, 0.f, 65535.f));
  w.var(n);
  w.raw(body.b);
  toServer(CH_MOVE, w);
  g_stats.packets++;
}

// ---- server: commands in -----------------------------------------------------------------------------------------------
void onCommands(Peer& p, Reader& r) {
  State& st = S();
  double now = nowSeconds();
  u32 ack = (u32)r.var(), bits = r.u32_();
  double ct = r.f64();
  float rtt = r.u16_();
  if (!r.ok) return;
  onAcks(p, ack, bits);
  p.clock.heard(ct, now);
  p.echoT = ct, p.echoAt = now, p.rtt = rtt;
  double maxCredit = st.tickRate * 0.5;   // half a second of commands may come at once (a late burst)
  if (p.creditAt <= 0) p.creditAt = now;
  p.moveCredit = std::min(maxCredit, p.moveCredit + (now - p.creditAt) * st.tickRate);
  p.creditAt = now;
  float dt = (float)(1.0 / std::clamp(st.tickRate, 10.0, 240.0));
  u64 n = r.var();
  for (u64 i = 0; i < n && r.ok; i++) {
    u32 id = (u32)r.var();
    int k = r.u8_();
    u32 first = (u32)r.var();
    double base = r.f64();
    std::vector<NetCmd> cmds((size_t)k);
    for (int j = 0; j < k; j++) {
      NetCmd& c = cmds[(size_t)j];
      c.seq = first + (u32)j;
      c.move.x = (i8)r.u8_() / 127.f;
      c.move.y = (i8)r.u8_() / 127.f;
      c.view = getQuat(r);
      c.pitch = (i16)r.u16_() / 10000.f;
      c.buttons = (u32)r.var();
      c.viewT = base + r.svar() / 10000.0;
    }
    if (!r.ok) return;
    Entity* e = sc().get(id);
    auto* no = e ? e->get<NetObject>() : nullptr;
    Script* s = e ? e->get<Script>() : nullptr;
    const NetMover* m = e ? moverOf(*e) : nullptr;
    if (!e || !no || no->owner != p.id || !s || !m || !m->step || !movedByServer(*e)) continue;
    if (!physicsMover(*m))
      if (Character* ch = engine().character(id, true)) ch->manual = true;
    Srv& sv = g_srv[id];
    p.cmdsIn += (u64)k;
    for (NetCmd& c : cmds) {
      if (sv.any && c.seq <= sv.lastSeq) {
        p.cmdsLate++;
        continue;
      }
      // commands lost beyond the redundancy: run the last one in their place (both sides count the same ticks)
      int gap = sv.any ? (int)std::min<u32>(c.seq - sv.lastSeq - 1, 8) : 0;
      for (int g = 0; g < gap && p.moveCredit >= 1; g++) {
        NetCmd f = sv.last;
        f.seq = sv.lastSeq + 1;
        f.prev = sv.lastButtons;
        f.buttons &= sv.lastButtons;   // (no fresh presses out of thin air)
        m->step(sc(), *e, *s, f, dt);
        sv.lastSeq = f.seq;
        p.moveCredit -= 1;
      }
      if (p.moveCredit < 1) {   // faster than real time: it waits (the client hears an older ack and replays more)
        p.cmdsDropped++;
        break;
      }
      p.moveCredit -= 1;
      c.prev = sv.lastButtons;
      m->step(sc(), *e, *s, c, dt);
      sv.lastSeq = c.seq;
      sv.lastButtons = c.buttons;
      sv.last = c;
      sv.any = true;
      p.viewT = std::clamp(c.viewT, now - 1.0, now);
    }
  }
}

// the state of each server-moved entity of this client after the last command we ran: [n][id seq parent pos vel]
void writePredAcks(Peer& p, Writer& w) {
  Writer body;
  u64 n = 0;
  for (auto& [id, sv] : g_srv) {
    if (!sv.any) continue;
    Entity* e = sc().get(id);
    auto* no = e ? e->get<NetObject>() : nullptr;
    if (!e || !no || no->owner != p.id) continue;
    dvec3 pos = truePos(*e);
    vec3 v = trueVel(*e);
    NetMoverState ms;
    const NetMover* m = moverOf(*e);
    bool full = m && m->sample && m->sample(*e, ms);   // a physics mover: its state for the command it last used
    if (full && ms.seq == 0) continue;
    body.var(id);
    body.var(full ? ms.seq : sv.lastSeq);
    body.var(e->parent);
    if (full) pos = ms.pos, v = ms.vel;
    body.f64(pos.x), body.f64(pos.y), body.f64(pos.z);   // (exact: millimetres would feed back as errors through replays)
    body.f32(v.x), body.f32(v.y), body.f32(v.z);
    body.u8_(full ? 1 : 0);
    if (full) {
      putQuat(body, ms.rot);
      body.f32(ms.angVel.x), body.f32(ms.angVel.y), body.f32(ms.angVel.z);
      size_t k = std::min<size_t>(ms.extra.size(), 32);
      body.u8_((u8)k);
      for (size_t i = 0; i < k; i++) body.f32(ms.extra[i]);
    }
    n++;
  }
  w.var(n);
  w.raw(body.b);
}

// ---- client: the server's word on our commands: reconcile -----------------------------------------------------------
void readPredAcks(Reader& r) {
  State& st = S();
  double now = nowSeconds();
  u64 n = r.var();
  for (u64 i = 0; i < n && r.ok; i++) {
    u32 id = (u32)r.var(), seq = (u32)r.var(), parent = (u32)r.var();
    dvec3 pos;
    vec3 vel;
    pos.x = r.f64(), pos.y = r.f64(), pos.z = r.f64();
    vel.x = r.f32(), vel.y = r.f32(), vel.z = r.f32();
    NetMoverState ms;
    bool full = r.u8_() != 0;
    if (full) {
      ms.rot = getQuat(r);
      ms.angVel.x = r.f32(), ms.angVel.y = r.f32(), ms.angVel.z = r.f32();
      int k = r.u8_();
      for (int i = 0; i < k && i < 32 && r.ok; i++) ms.extra.push_back(r.f32());
    }
    if (!r.ok) return;
    auto it = g_pred.find(id);
    Entity* e = sc().get(id);
    if (it == g_pred.end() || !e || !predictsHere(*e)) continue;
    Pred& P = it->second;
    if (seq <= P.acked) continue;   // (an older snapshot came late)
    while (!P.hist.empty() && P.hist.front().cmd.seq < seq) P.hist.pop_front();
    if (P.hist.empty() || P.hist.front().cmd.seq != seq) {
      g_stats.missing++;
      continue;
    }
    P.acked = seq;
    Hist h = P.hist.front();
    P.hist.pop_front();
    if (const NetMover* pm = moverOf(*e); pm && pm->reconcile && full) {   // a physics mover eases toward the server
      ms.seq = seq, ms.pos = pos, ms.vel = vel;
      double err = glm::distance(h.pos, pos);
      g_stats.acks++;
      g_stats.errSum += err;
      g_stats.errMax = std::max(g_stats.errMax, err);
      g_stats.recent.push_back({now, (float)err});
      while (!g_stats.recent.empty() && now - g_stats.recent.front().first > 5) g_stats.recent.pop_front();
      pm->reconcile(*e, ms);
      continue;
    }
    double err = glm::distance(h.pos, pos);
    g_stats.acks++;
    g_stats.errSum += err;
    g_stats.errMax = std::max(g_stats.errMax, err);
    g_stats.recent.push_back({now, (float)err});
    while (!g_stats.recent.empty() && now - g_stats.recent.front().first > 5) g_stats.recent.pop_front();
    bool reparent = parent != e->parent && sc().get(parent);
    if (err < st.tolerance && !reparent) continue;   // (the server agrees, near enough: no replay)
    // rewind to the server's state and replay what it has not run yet
    Script* s = e->get<Script>();
    const NetMover* m = moverOf(*e);
    if (!s || !m) continue;
    if (reparent) sc().setParent(id, parent, false);
    dvec3 before = P.render;
    // (a vehicle's body moves it: no capsule of its own, which would sit inside the body and, left behind when the car
    // is handed back, go on moving the entity by itself)
    Character* ch = engine().character(id, !physicsMover(*m));
    if (ch) {
      ch->manual = true;
      ch->setState(h.cs);   // (as it was after the acked command: stance, coyote and jump-buffer timers, swimming)
      ch->setPosition(pos);
      ch->setVelocity(vel);
      ch->refresh();
    }
    e->pos = pos;
    P.prevPos = P.curPos = pos;
    float dt = (float)(1.0 / std::clamp(st.tickRate, 10.0, 240.0));
    for (Hist& k : P.hist) {
      e->pos = P.curPos;
      P.prevPos = P.curPos;
      m->step(sc(), *e, *s, k.cmd, dt);
      P.curPos = truePos(*e);
      k.pos = P.curPos;
      k.vel = trueVel(*e);
      if (ch) k.cs = ch->state();
    }
    g_stats.replays++;
    g_stats.replayedCmds += P.hist.size();
    if (err > 0.05) g_stats.visible++;
    P.offset = dvec3(0);
    drawPredicted(*e, P);
    P.offset = before - P.render;   // what the eye saw jump is eased out instead
    if (glm::length(P.offset) > 3.0 || reparent) P.offset = dvec3(0);   // (too far: a teleport)
    g_stats.offMax = std::max(g_stats.offMax, glm::length(P.offset));
    drawPredicted(*e, P);
    st.corrections++;
  }
}

json predictStatus() {
  State& st = S();
  double now = nowSeconds();
  json j = {{"movement", st.serverMove ? "server" : "client"}, {"tickHz", st.tickRate}, {"redundancy", st.redundancy}, {"toleranceMm", st.tolerance * 1000.0}};
  if (st.role == NetRole::Client) {
    double recentSum = 0, recentMax = 0;
    int c1 = 0;
    std::vector<float> errs;
    for (auto& [t, e] : g_stats.recent) {
      errs.push_back(e);
      recentSum += e;
      recentMax = std::max(recentMax, (double)e);
      if (now - t <= 1.0) c1 += e >= (float)st.tolerance;
    }
    std::sort(errs.begin(), errs.end());
    double span = std::max(1e-3, now - g_stats.since);
    j["predicted"] = (int)g_pred.size();
    j["acks"] = g_stats.acks;
    j["errMeanMm"] = g_stats.acks ? g_stats.errSum / (double)g_stats.acks * 1000.0 : 0.0;
    j["errMaxMm"] = g_stats.errMax * 1000.0;
    j["errRecentMeanMm"] = errs.empty() ? 0.0 : recentSum / (double)errs.size() * 1000.0;
    j["errRecentP95Mm"] = errs.empty() ? 0.0 : errs[std::min(errs.size() - 1, (size_t)(errs.size() * 0.95))] * 1000.0;
    j["errRecentMaxMm"] = recentMax * 1000.0;
    j["corrections"] = g_stats.replays;
    j["correctionsVisible"] = g_stats.visible;   // more than 5 cm
    j["correctionsPerSec"] = (double)g_stats.replays / span;
    j["correctionsLastSec"] = c1;
    j["replayedCommands"] = g_stats.replayedCmds;
    j["smoothingMaxMm"] = g_stats.offMax * 1000.0;
    j["commandsSent"] = g_stats.cmdsSent;
    j["unacked"] = 0;
    for (auto& [id, p] : g_pred) j["unacked"] = (int)p.hist.size();
    j["missingAcks"] = g_stats.missing;
    j["seconds"] = span;
  } else if (st.role == NetRole::Host) {
    json m = json::array();
    for (auto& [id, sv] : g_srv) m.push_back({{"entity", id}, {"lastCmd", sv.lastSeq}});
    j["serverMoved"] = m;
  }
  return j;
}
void predictGraph(float& corrPerSec, float& errMm) {
  double now = nowSeconds();
  int c = 0;
  double s = 0, n = 0;
  for (auto& [t, e] : g_stats.recent)
    if (now - t <= 1.0) c += e >= (float)S().tolerance, s += e, n++;
  corrPerSec = (float)c;
  errMm = n ? (float)(s / n * 1000.0) : 0.f;
}

void registerPredictCommands() {
  registerCommand("net.predict", "net.predict [reset]: prediction numbers (errors vs the server, corrections, replays)", [](auto& a) {
    if (a.size() > 1 && a[1] == "reset") {
      g_stats = Stats{};
      g_stats.since = nowSeconds();
      return json("reset");
    }
    return predictStatus();
  });
}

}  // namespace net
}  // namespace kosmos
