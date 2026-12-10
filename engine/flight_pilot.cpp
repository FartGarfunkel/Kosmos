// flight_pilot.cpp: flying a Ship (flight.h): the "Ship" and "ShipSeat" behaviours, sitting down and standing up, the
// pilot's input (actions with pad defaults), cockpit and chase cameras, the HUD, a test autopilot, ship.* commands.
// Controls (data/input.json, rebindable; set "vehicle"):
//   throttle W / RT, brake S / LT, roll A D / LB RB, up and down Space Ctrl / A B (hold down low and slow: land;
//   or ship_land G / D-pad down), steer: the mouse moves a reticle that works as a stick (DokuQuest: dead within 30 px,
//   full at 450 px, eased) or the left stick / arrow keys; boost Shift / LS, pulse drive (hold) J / RS, flight assist
//   on/off Z / D-pad up, camera V / Back (cockpit, chase), free look the right stick, stand up F / Y.
//   Sit down: walk to the pilot's seat and interact (E / X); a ship with no inside: F / Y next to it.
#include <imgui.h>

#include <algorithm>

#include "camera_rig.h"
#include "flight.h"
#include "kits.h"
#include "net.h"
#include "physics_components.h"
#include "streaming.h"
#include "vehicles.h"

namespace kosmos {

namespace {

json fail(const std::string& m) { return json{{"error", m}}; }
json v3(dvec3 v) { return json::array({v.x, v.y, v.z}); }
Entity* entArg(Scene& sc, const std::string& s) {
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

// per local player: the reticle (the mouse's stick), the land key's hold, free look
struct PilotRt {
  vec2 aim{0};
  u64 boardedFrame = 0;
};
PilotRt g_pilot[4];

// tests: input held for a while instead of the player's (ship.input), and the autopilot
struct Override {
  ShipInput in;
  int frames = 0;
};
std::unordered_map<u32, Override> g_override;
struct Autopilot {
  u32 target = 0;
  bool land = true;
  int stage = 0;
  double stageT = 0;
  std::string note;
};
std::unordered_map<u32, Autopilot> g_auto;

float easeOutExpo(float x) { return x >= 1 ? 1.0f : 1.0f - std::pow(2.0f, -10.0f * std::max(0.0f, x)); }

vec3 hullHalf(const Entity& e) {
  if (const Grid* g = e.get<Grid>(); g && g->grid.count() > 0) {
    ivec3 a, b;
    g->grid.tightBounds(a, b);
    return vec3(b + 1 - a) * g->grid.voxel * 0.5f;
  }
  if (const Ship* S = e.get<Ship>()) return S->size;
  return vec3(2);
}

void addSeatPrompt(Scene& sc, Entity& seat) {
  if (seat.get<Interactable>()) return;
  Interactable* it = sc.add<Interactable>(&seat);
  it->prompt = "Fly";
  it->action = "interact";
  it->range = 2.2f;
  it->offset = vec3(0, 0.6f, 0);
}
void addHullPrompt(Scene& sc, Entity& ship) {
  Ship* S = ship.get<Ship>();
  if (ship.get<Interactable>() || !S || S->interior) return;
  Interactable* it = sc.add<Interactable>(&ship);
  it->prompt = "Fly";
  it->action = "vehicle_toggle";
  it->needLook = false;
  it->range = glm::length(hullHalf(ship)) + 2.5f;
}

void shipStart(Scene& sc, Entity& e, Script& s) {
  if (!s.props.contains("assist")) s.props["assist"] = true;
  if (!e.get<CameraRig>()) {
    CameraRig* rig = sc.add<CameraRig>(&e);
    rig->mode = CamMode::Cockpit;
    if (Ship* S = e.get<Ship>()) rig->seat = S->eye;
    rig->freeYaw = 80, rig->freePitch = 50, rig->freeReturn = 0.8f;
  }
  addHullPrompt(sc, e);
}

void shipUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Ship* S = e.get<Ship>();
  if (!S) return;
  Engine& en = engine();
  Entity* pe = sc.get(S->pilot);
  if (S->pilot && !pe) S->pilot = 0;   // (the pilot is gone)
  int local = localIndexOf(S->pilot);
  if (pe) {   // the pilot rides in the seat
    pe->pos = dvec3(S->seat);
    pe->rot = dquat(1, 0, 0, 0);
  }
  ShipInput in;
  in.assist = s.props.value("assist", true);
  if (auto it = g_override.find(e.id); it != g_override.end()) {
    in = it->second.in;
    if (--it->second.frames <= 0) g_override.erase(it);
  } else if (local >= 0 && dt > 0) {
    LocalPlayer& lp = en.players[local];
    in = readShipInput(en, lp, e);
    bool kbm = en.gameInput;
    if (actions().pressed("ship_assist", en.input, lp.pad, kbm)) {
      s.props["assist"] = !s.props.value("assist", true);
      S->say = s.props.value("assist", true) ? "Flight assist on" : "Flight assist off: Newtonian";
      S->sayT = sc.time;
    }
    in.assist = s.props.value("assist", true);
    if (actions().pressed("toggle_view", en.input, lp.pad, kbm)) cameraToggle(local, true);
    if (actions().pressed("vehicle_toggle", en.input, lp.pad, kbm) && en.frame > g_pilot[local].boardedFrame + 2) {
      if (net::role() == NetRole::Client) net::rpc(0, "ship.leave", json{{"ship", e.id}});
      else shipLeave(sc, e);
      return;
    }
  }
  if (g_auto.count(e.id)) return;   // (the autopilot sets S->in before each step)
  if (!net::movesFromCommands(e) && (local >= 0 || g_override.count(e.id) || !S->pilot)) S->in = in;
}

void shipLate(Scene& sc, Entity& e, Script&, double dt) {
  Ship* S = e.get<Ship>();
  int local = S ? localIndexOf(S->pilot) : -1;
  if (local < 0) return;
  Engine& en = engine();
  LocalPlayer& lp = en.players[local];
  BodyId b = shipBody(e);
  vec3 half = hullHalf(e);
  RigTarget t;
  t.frame = sc.world(e.parent);
  t.pos = e.pos;
  t.body = e.rot;
  t.view = e.rot;
  t.up = e.rot * dvec3(0, 1, 0);
  t.vel = b != NO_BODY ? physics().velocity(b) : vec3(0);
  t.size = glm::length(half);
  t.halfHeight = half.y;
  t.vehicle = true;
  // free look with the right stick (the mouse steers the reticle)
  vec2 look(actions().axis("look_left", "look_right", en.input, lp.pad, en.gameInput), actions().axis("look_up", "look_down", en.input, lp.pad, en.gameInput));
  t.look = look * (float)dt * 2.6f;
  t.lookHeld = glm::length(look) > 0.15f;
  t.driving = S->in.thrust > 0.1f;
  t.ignore[0] = b;
  cameraRigUpdate(lp, e.get<CameraRig>(), t, dt);
  // a little shake with the drive and the air
  if (S->thr > 1.2f || (S->airDensity > 0.2f && glm::length(t.vel) > 120)) cameraShake(local, 0.02f);
}

void seatStart(Scene& sc, Entity& e, Script&) { addSeatPrompt(sc, e); }

// someone used the seat (or a hull's Fly prompt): they sit down (a client asks the server)
void boardFromKit(Scene& sc, Entity& ship, const kit::Event& ev) {
  Entity* pe = sc.get(ev.other);
  if (!pe) return;
  int local = localIndexOf(pe->id);
  if (net::role() == NetRole::Client) {
    if (local >= 0) net::rpc(0, "ship.board", json{{"ship", ship.id}, {"player", pe->id}});
    return;
  }
  shipBoard(sc, ship, *pe);
}

void hud(LocalPlayer& lp, ivec4 r) {
  Engine& en = engine();
  Scene& sc = en.scene;
  Entity* ship = pilotedBy(sc, lp.entity);
  if (!ship) return;
  Ship* S = ship->get<Ship>();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImU32 white = IM_COL32(235, 240, 255, 230), dim = IM_COL32(20, 24, 32, 170), accent = IM_COL32(90, 200, 255, 255), warn = IM_COL32(255, 170, 60, 255);
  ImVec2 c(r.x + r.z * 0.5f, r.y + r.w * 0.5f);
  // the reticle: where the stick (mouse) asks the nose to go
  float rad = std::min(r.z, r.w) * 0.32f;
  vec2 st = S->in.stick;
  ImVec2 ret(c.x + st.x * rad, c.y - st.y * rad);
  dl->AddCircle(c, rad, IM_COL32(200, 220, 255, 40), 64, 1.5f);
  dl->AddCircle(c, rad * (shipNums().mouseDeadPx / shipNums().mouseMaxPx), IM_COL32(200, 220, 255, 60), 32, 1);
  dl->AddCircle(ret, 7, accent, 20, 2);
  dl->AddLine(c, ret, IM_COL32(90, 200, 255, 90), 1.5f);
  dl->AddCircle(c, 3, white, 12, 2);
  // the panel
  BodyId b = shipBody(*ship);
  vec3 v = b != NO_BODY ? physics().velocity(b) : vec3(0);
  float w = 300, h = 132;
  ImVec2 a(r.x + r.z - w - 24, r.y + r.w - h - 60), bb(a.x + w, a.y + h);
  dl->AddRectFilled(a, bb, dim, 8);
  ImFont* big = en.bigFont ? en.bigFont : ImGui::GetFont();
  dl->AddText(big, big->FontSize, ImVec2(a.x + 14, a.y + 6), white, strf("%.0f", glm::length(v)).c_str());
  dl->AddText(ImVec2(a.x + 120, a.y + 18), white, "m/s");
  Script* s = ship->get<Script>();
  bool assist = s ? s->props.value("assist", true) : true;
  dl->AddText(ImVec2(a.x + 175, a.y + 10), assist ? accent : warn, assist ? "ASSIST" : "NEWTON");
  dl->AddText(ImVec2(a.x + 175, a.y + 28), white, shipPhaseName(S->phase));
  Entity* fr = sc.get(ship->parent);
  std::string alt = S->ground < 2000 ? strf("ground %.0f m", S->ground) : S->altitude < 1e6f ? strf("alt %.0f m", S->altitude) : std::string("deep space");
  dl->AddText(ImVec2(a.x + 14, a.y + 62), white, strf("%s   %s", alt.c_str(), fr ? fr->name.c_str() : "").c_str());
  dl->AddText(ImVec2(a.x + 14, a.y + 80), white, strf("throttle %3.0f%%  air %.2f  gear %d", S->throttle * 100, S->airDensity, S->gearDown).c_str());
  if (S->phase == ShipPhase::PulseCharge) dl->AddText(ImVec2(a.x + 14, a.y + 98), warn, strf("pulse drive charging %.1f s", std::max(0.0f, shipNums().pulseCharge - S->pulseCharge)).c_str());
  if (S->phase == ShipPhase::Pulse) dl->AddText(ImVec2(a.x + 14, a.y + 98), accent, strf("PULSE %.1f km/s", S->pulseSpeedNow / 1000).c_str());
  if (!S->say.empty() && sc.time - S->sayT < 3) {
    ImVec2 ts = ImGui::CalcTextSize(S->say.c_str());
    dl->AddText(ImVec2(c.x - ts.x * 0.5f, r.y + r.w * 0.22f), warn, S->say.c_str());
  }
  std::string help = lp.pad >= 0 ? "RT/LT thrust  L-stick steer  LB/RB roll  A/B up/down (hold B low: land)  LS boost  RS pulse  Up assist  Y stand up  Back camera"
                                 : "W/S thrust  mouse steer  A/D roll  Space/Ctrl up/down (hold Ctrl low: land)  Shift boost  J pulse  Z assist  F stand up  V camera";
  ImVec2 hs = ImGui::CalcTextSize(help.c_str());
  dl->AddText(ImVec2(c.x - hs.x * 0.5f, r.y + 46), white, help.c_str());
}

// ---- the autopilot (tests: the same input a pilot gives, worked out each step) -----------------------------------
// up off the ground, out of the air, turn to the target, pulse there, come in and land
void autopilotHook(float) {
  Scene& sc = engine().scene;
  if (!sc.playing) return;
  for (auto it = g_auto.begin(); it != g_auto.end();) {
    Entity* e = sc.get(it->first);
    Ship* S = e ? e->get<Ship>() : nullptr;
    Entity* te = sc.get(it->second.target);
    Body* tb = te ? te->get<Body>() : nullptr;
    BodyId b = e ? shipBody(*e) : NO_BODY;
    if (!S || !tb || b == NO_BODY) {
      if (S) S->autopilot = false;
      it = g_auto.erase(it);
      continue;
    }
    S->autopilot = true;
    Autopilot& A = it->second;
    Physics& P = physics();
    WorldXf fw = sc.world(e->parent);
    dvec3 pos, com = P.centerOfMass(b);
    dquat q;
    P.transform(b, pos, q);
    dvec3 wpos = fw.toWorld(com);
    dquat wq = fw.rot * q;
    dvec3 tpos = sc.world(te).pos;
    dvec3 to = tpos - wpos;
    double dist = glm::length(to), surf = dist - tb->radius;
    vec3 v = P.velocity(b);
    dvec3 g = P.gravityAt(com);
    dvec3 upL = glm::length(g) > 0.05 ? -glm::normalize(g) : q * dvec3(0, 1, 0);   // the local up (frame)
    ShipInput in;
    in.assist = true;
    auto steerTo = [&](dvec3 dirWorld) {   // stick toward a direction (the reticle's job)
      dvec3 l = glm::inverse(wq) * glm::normalize(dirWorld);
      double yaw = std::atan2(l.x, -l.z), pitch = std::atan2(l.y, std::sqrt(l.x * l.x + l.z * l.z));
      in.stick = glm::clamp(vec2((float)(yaw * 2.5), (float)(pitch * 2.5)), vec2(-1), vec2(1));
      return std::acos(std::clamp(-l.z, -1.0, 1.0));
    };
    bool home = e->parent == te->id || frames::bodyOf(sc, e->parent) == te->id;   // in the target's own frames
    double alt = glm::length(com) - (frames::bodyOf(sc, e->parent) ? sc.get(frames::bodyOf(sc, e->parent))->get<Body>()->radius : 0.0);
    A.stageT += 1.0 / 60;
    switch (A.stage) {
      case 0:   // off the ground: straight up
        in.lift = 1;
        if (S->phase == ShipPhase::Landed || S->phase == ShipPhase::Parked) break;
        if (alt > 60 || home) A.stage = 1, A.stageT = 0;
        break;
      case 1: {   // climb out of the air, nose up the local vertical, then over toward the target
        dvec3 wantDir = fw.rot * glm::normalize(upL * 1.0 + dvec3(glm::inverse(fw.rot) * glm::normalize(to)) * 0.35);
        double err = steerTo(wantDir);
        in.thrust = err < 0.6 ? 1.0f : 0.3f;
        in.boost = err < 0.3 && S->airDensity < 0.6f;
        if (S->airDensity <= 0 && alt > 900) A.stage = 2, A.stageT = 0;
        if (home && surf < 4000) A.stage = 3, A.stageT = 0;
        break;
      }
      case 2: {   // aim at the target, pulse there
        double err = steerTo(to);
        in.thrust = 1;
        in.pulse = err < 0.08 && surf > 12000;
        if (S->phase == ShipPhase::Pulse) in.pulse = false;
        if (S->phase == ShipPhase::Flying && A.stageT > 4 && surf < 12000) A.stage = 3, A.stageT = 0;
        break;
      }
      case 3: {   // come in: down toward the ground ahead, slowing as it nears
        dvec3 downW = -glm::normalize(to);   // (from the planet's centre out: the ship's up over it)
        dvec3 tangent = fw.rot * dvec3(v) - downW * glm::dot(fw.rot * dvec3(v), downW);
        dvec3 aim = glm::length(tangent) > 5 ? glm::normalize(tangent) * 0.4 - downW : -downW * 1.0 + glm::normalize(glm::cross(downW, dvec3(0, 1, 0)) + dvec3(1e-6)) * 0.2;
        if (surf < 600) aim = glm::normalize(glm::length(tangent) > 1 ? glm::normalize(tangent) : glm::cross(downW, dvec3(0, 1, 0))) - downW * 0.25;
        steerTo(aim);
        double speedWant = std::clamp(surf * 0.12, 10.0, 160.0);
        float sp = glm::length(v);
        in.thrust = sp < speedWant ? 0.6f : 0.0f;
        in.brake = sp > speedWant * 1.2 ? 1.0f : 0.0f;
        in.lift = surf > 400 ? -1.0f : 0.0f;
        if (home && S->airDensity > 0 && S->altitude < 900 && sp < 60 && !A.land) A.stage = 9;
        if (home && A.land && sp < 70) {
          RayHit h;
          QueryFilter f;
          f.ignore = b;
          f.layers = layerBit(PhysLayer::Static);
          bool low = P.raycast(com, vec3(-upL), 90, h, f);
          if (low || S->altitude < 450) A.stage = 4, A.stageT = 0;
        }
        break;
      }
      case 4: {   // low and slow: level, stop, hold land
        dvec3 fwdW = wq * dvec3(0, 0, -1);
        dvec3 upW = fw.rot * upL;
        steerTo(glm::normalize(fwdW - upW * glm::dot(fwdW, upW)));
        float sp = glm::length(v);
        in.brake = sp > 3 ? 1.0f : 0.0f;
        in.lift = -1;
        in.land = true;
        if (S->phase == ShipPhase::Landed) A.stage = 9, A.note = "landed";
        break;
      }
      default: break;
    }
    if (A.stage == 9) {
      S->in = ShipInput{};
      S->autopilot = false;
      KLOG("autopilot: %s %s", e->name.c_str(), A.note.empty() ? "done" : A.note.c_str());
      it = g_auto.erase(it);
      continue;
    }
    S->in = in;
    ++it;
  }
}

int g_autoHook = 0;
u32 g_autoGen = 0;

}  // namespace

// ---- shared -------------------------------------------------------------------------------------------------------------
Entity* shipOf(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  for (int depth = 0; e && depth < 4; depth++) {
    Entity* p = sc.get(e->parent);
    if (p && p->get<Ship>()) return p;
    e = p;
  }
  return nullptr;
}
Entity* pilotedBy(Scene& sc, u32 player) {
  if (!player) return nullptr;
  Entity* s = shipOf(sc, player);
  if (s && s->get<Ship>()->pilot == player) return s;
  for (auto& [id, e] : sc.entities())
    if (Ship* S = e->get<Ship>(); S && S->pilot == player) return e.get();
  return nullptr;
}

ShipInput readShipInput(Engine& en, const LocalPlayer& lp, Entity& ship) {
  ShipInput si;
  if (en.paused) return si;
  Input& in = en.input;
  Actions& A = actions();
  int pad = lp.pad;
  bool kbm = en.gameInput;
  const ShipNums& N = shipNums();
  si.thrust = std::clamp(A.value("throttle", in, pad, kbm), 0.0f, 1.0f);
  si.brake = std::clamp(A.value("brake", in, pad, kbm), 0.0f, 1.0f);
  si.roll = std::clamp(A.axis("ship_roll_left", "ship_roll_right", in, pad, kbm), -1.0f, 1.0f);
  si.lift = std::clamp(A.axis("ship_down", "ship_up", in, pad, kbm), -1.0f, 1.0f);
  si.boost = A.down("ship_boost", in, pad, kbm);
  si.pulse = A.down("ship_pulse", in, pad, kbm);
  si.land = A.down("ship_land", in, pad, kbm) || si.lift < -0.5f;   // hold down to land (when low and slow enough)
  // steering: the pad's stick (or arrow keys) is the stick; else the mouse moves the reticle
  PilotRt& R = g_pilot[std::clamp(lp.index, 0, 3)];
  vec2 stick(A.axis("ship_yaw_left", "ship_yaw_right", in, pad, kbm), A.axis("ship_pitch_down", "ship_pitch_up", in, pad, kbm));
  float sm = glm::length(stick);
  if (sm > N.padDead) {
    float x = std::clamp((sm - N.padDead) / (1 - N.padDead), 0.0f, 1.0f);
    si.stick = stick / sm * x;
    R.aim = vec2(0);
  } else {
    if (pad < 0 && kbm) {
      vec2 md = glm::clamp(in.mouseDelta, vec2(-150), vec2(150)) * in.cfg.mouseSensitivity * 0.0174533f;
      if (in.cfg.invertMouseY) md.y = -md.y;
      float k = 1.0f / std::max(1e-5f, N.mouseRadPerPx * N.mouseMaxPx);   // radians of look -> the reticle's share of its reach
      R.aim += vec2(md.x, -md.y) * k;
    }
    float m = glm::length(R.aim);
    if (m > 1) R.aim /= m, m = 1;
    float dead = N.mouseDeadPx / N.mouseMaxPx;
    float x = std::clamp((m - dead) / std::max(1e-3f, 1 - dead), 0.0f, 1.0f);
    si.stick = m > 1e-6f ? R.aim * (easeOutExpo(x) / m) : vec2(0);
  }
  (void)ship;
  return si;
}

bool shipBoard(Scene& sc, Entity& ship, Entity& pe) {
  Engine& en = engine();
  Ship* S = ship.get<Ship>();
  Character* ch = en.character(pe.id, false);
  if (!S || S->pilot || !ch || !pe.enabled) return false;
  // close enough: inside it, or (no inside) next to it
  WorldXf sx = sc.world(&ship), px = sc.world(&pe);
  if (glm::distance(sx.toWorld(dvec3(S->seat)), px.pos) > glm::length(hullHalf(ship)) + 4) return false;
  S->pilot = pe.id;
  S->in = ShipInput{};
  if (pe.parent != ship.id) sc.setParent(pe.id, ship.id, false);
  pe.pos = dvec3(S->seat);
  pe.rot = dquat(1, 0, 0, 0);
  ch->setEnabled(false);
  ch->setVelocity(vec3(0));
  pe.enabled = false;
  int local = localIndexOf(pe.id);
  if (local >= 0) {
    g_pilot[local].aim = vec2(0);
    g_pilot[local].boardedFrame = en.frame;
    cameraReset(local);
    cameraSetMode(local, CamMode::Cockpit);
  }
  if (S->phase == ShipPhase::Parked) S->phase = S->gearDown >= 3 ? ShipPhase::Landed : ShipPhase::Flying;
  KLOG("%s sat down to fly %s", pe.name.c_str(), ship.name.c_str());
  return true;
}

void shipLeave(Scene& sc, Entity& ship) {
  Engine& en = engine();
  Ship* S = ship.get<Ship>();
  Entity* pe = S ? sc.get(S->pilot) : nullptr;
  if (!S) return;
  S->pilot = 0;
  if (!g_auto.count(ship.id)) S->in = ShipInput{};   // (an autopilot flies on)
  if (!pe) return;
  pe->enabled = true;
  Character* ch = en.character(pe->id, false);
  int local = localIndexOf(pe->id);
  if (S->interior && realmOf(sc, ship.id)) {   // up from the seat, inside
    dvec3 at = glm::length(S->exitPos) > 0.01f ? dvec3(S->exitPos) : dvec3(S->seat) + dvec3(0.9, 0.4, 0);
    pe->pos = at;
    if (ch) {
      if (ch->world() != realmOf(sc, ship.id)) {   // (sat down from outside: in it goes)
        realmEnter(sc, ship, *pe);
        ch = en.character(pe->id, false);
      }
      ch->setPosition(at + dvec3(0, ch->params().height * 0.5, 0));
      ch->setVelocity(vec3(0));
      ch->setEnabled(true);
      pe->pos = ch->position();
    }
    if (Script* ps = pe->get<Script>()) ps->props["q"] = {1.0, 0.0, 0.0, 0.0}, ps->props["pitch"] = -0.1;   // facing the nose
  } else {   // out beside it, on the ground or floating alongside
    WorldXf fx = sc.world(ship.parent);
    vec3 half = hullHalf(ship);
    dvec3 side = ship.rot * dvec3(-(half.x + 1.0), 0, 0);
    dvec3 out = ship.pos + side;
    BodyId b = shipBody(ship);
    sc.setParent(pe->id, ship.parent, false);
    pe->pos = out;
    if (ch) {
      if (ch->world() != &physics()) {
        Character* nc = physics().createCharacter(out, ch->params().height, ch->params().radius, pe->id);
        nc->setParams(ch->params());
        en.setCharacter(pe->id, nc);
        ch = nc;
      }
      ch->setPosition(out);
      ch->setEnabled(true);
      if (frames::kind(sc, ship.parent) == FrameKind::Planet) streaming::hold(pe->id, "out of a ship");
      ch->setVelocity(b != NO_BODY ? physics().velocity(b) : vec3(0));
    }
    if (Script* ps = pe->get<Script>()) {
      dquat q = ship.rot;
      ps->props["q"] = {q.w, q.x, q.y, q.z};
      ps->props["pitch"] = -0.1;
    }
    (void)fx;
  }
  if (local >= 0) cameraReset(local), cameraSetMode(local, CamMode::FirstPerson);
  if (net::role() == NetRole::Client) net::rpc(0, "ship.leave", json{{"ship", ship.id}});
  KLOG("%s stood up from %s", pe->name.c_str(), ship.name.c_str());
}

void flightPilotAfterStep(Scene& sc, double) {
  Physics& P = physics();
  if (!P.ready()) return;
  if (g_autoGen != P.generation() || !g_autoHook) {
    if (g_autoHook) P.removeStepHook(g_autoHook);
    g_autoHook = P.addStepHook(autopilotHook);
    g_autoGen = P.generation();
  }
  // a ship with no Script gets the "Ship" behaviour (it flies with a pilot); seats theirs
  std::vector<u32> add;
  for (auto& [id, e] : sc.entities())
    if (e->get<Ship>() && !e->get<Script>()) add.push_back(id);
  for (u32 id : add)
    if (Entity* e = sc.get(id)) sc.add<Script>(e)->behaviour = "Ship";
}

void registerFlightPilot() {
  registerBehaviour({"Ship", "Fly it (Ship component): sit in the pilot's seat (E / X) or, with no inside, F / Y beside it. Controls in flight_pilot.cpp.",
                     shipStart, nullptr, shipUpdate, nullptr, shipLate});
  registerBehaviour({"ShipSeat", "A ship's pilot seat (a child of the Ship): interact to fly.", seatStart, nullptr, nullptr});
  kit::onBehaviour("ShipSeat", "interact", [](Scene& sc, Entity& seat, Script&, const kit::Event& ev) {
    if (Entity* ship = sc.get(seat.parent); ship && ship->get<Ship>()) boardFromKit(sc, *ship, ev);
  });
  kit::onBehaviour("Ship", "interact", [](Scene& sc, Entity& ship, Script&, const kit::Event& ev) { boardFromKit(sc, ship, ev); });
  engine().addHud(hud);
  // network: a client sits down and stands up through the server
  RpcOptions any;
  any.from = RpcFrom::AnyPeer;
  any.perSecond = 20;
  net::rpcRegister("ship.board", [](const NetCall& c) {
    Scene& sc = engine().scene;
    Entity* ship = sc.get(c.args.value("ship", 0u));
    Entity* pe = sc.get(c.args.value("player", 0u));
    auto* no = pe ? pe->get<NetObject>() : nullptr;
    if (!ship || !pe || !no || no->owner != c.from) return;
    if (shipBoard(sc, *ship, *pe)) {
      NetObject* sn = ship->get<NetObject>() ? ship->get<NetObject>() : sc.add<NetObject>(ship);
      sn->owner = c.from;
      net::rpc(c.from, "ship.boarded", json{{"ship", ship->id}, {"player", pe->id}});
    }
  }, any);
  net::rpcRegister("ship.boarded", [](const NetCall& c) {
    Scene& sc = engine().scene;
    Entity* ship = sc.get(c.args.value("ship", 0u));
    Entity* pe = sc.get(c.args.value("player", 0u));
    if (ship && pe && localIndexOf(pe->id) >= 0) shipBoard(sc, *ship, *pe);
  });
  net::rpcRegister("ship.leave", [](const NetCall& c) {
    Scene& sc = engine().scene;
    Entity* ship = sc.get(c.args.value("ship", 0u));
    if (!ship || net::role() != NetRole::Host) return;
    auto* no = ship->get<NetObject>();
    if (no && no->owner == c.from) {
      no->owner = 0;
      if (Ship* S = ship->get<Ship>(); S && S->pilot) {
        Entity* pe = sc.get(S->pilot);
        S->pilot = 0;
        S->in = ShipInput{};
        if (pe) pe->enabled = true;
      }
    }
  }, any);

  registerCommand("ship.spawn", "ship.spawn [shuttle|fighter] [handling]: a ship in front of the player (shuttle: walk in up its ramp; fighter: fly it from outside)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    std::string kind = a.size() > 1 ? a[1] : "shuttle";
    if (kind != "shuttle" && kind != "fighter") return fail("ship.spawn [shuttle|fighter] [handling]");
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    Character* ch = pe ? en.character(pe->id, false) : nullptr;
    if (!pe || !ch || !en.playing()) return fail("play first (the ship lands in front of the player)");
    u32 frame = pe->parent;
    Entity* fe = sc.get(frame);
    Terrain* t = fe ? fe->get<Terrain>() : nullptr;
    dvec3 up = dvec3(ch->up());
    Script* ps = pe->get<Script>();
    dquat q = ps && ps->props.contains("q") ? dquat(ps->props["q"][0].get<double>(), ps->props["q"][1].get<double>(), ps->props["q"][2].get<double>(), ps->props["q"][3].get<double>()) : dquat(1, 0, 0, 0);
    dvec3 fwd = q * dvec3(0, 0, -1);
    fwd = glm::normalize(fwd - up * glm::dot(fwd, up) + dvec3(1e-9));
    double ahead = kind == "fighter" ? 9 : 16;
    dvec3 at = ch->position() + fwd * ahead;
    double clear = kind == "fighter" ? 2.6 : 2.6;
    if (t) {
      dvec3 g = t->rt->groundBelow(at + up * 20.0);
      up = t->rt->upAt(g);
      at = g + up * clear;
    }
    // facing away from the player: the ramp (at the back) toward them
    dquat rot = glm::quatLookAt(glm::normalize(fwd - up * glm::dot(fwd, up)), up);
    u32 id = spawnShip(sc, frame, at, rot, kind);
    Entity* e = sc.get(id);
    if (a.size() > 2) e->get<Ship>()->handling = a[2];
    return json{{"id", id}, {"name", e->name}, {"pos", v3(e->pos)}, {"handling", e->get<Ship>()->handling}};
  });
  registerCommand("ship.info", "ship.info [entity]: the ship flown (or the nearest): phase, speed, altitude, air, gear, input, frame", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : nullptr;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!e && pe) e = pilotedBy(sc, pe->id);
    if (!e && pe) e = shipOf(sc, pe->id);
    if (!e)
      for (auto& [id, x] : sc.entities())
        if (x->get<Ship>()) e = x.get();
    if (!e || !e->get<Ship>()) return fail("no ship");
    Ship* S = e->get<Ship>();
    BodyId b = shipBody(*e);
    vec3 v = b != NO_BODY ? physics().velocity(b) : vec3(0), w = b != NO_BODY ? physics().angularVelocity(b) : vec3(0);
    Script* s = e->get<Script>();
    FrameMotion M = frames::motion(sc, e->parent);
    json player;
    if (Character* pc = pe ? en.character(pe->id, false) : nullptr) {   // the first player as the ship sees them
      dvec3 l = pe->parent == e->id ? pc->position() : glm::inverse(e->rot) * (pc->position() - e->pos);
      player = {{"shipLocal", v3(l)}, {"inside", pe->parent == e->id}, {"onGround", pc->onGround()}, {"groundUser", pc->groundUser()},
                {"world", pc->world() == &physics() ? "outside" : "inside"}};
    }
    return json{{"id", e->id}, {"name", e->name}, {"handling", S->handling}, {"phase", shipPhaseName(S->phase)}, {"pilot", S->pilot}, {"player", player},
                {"frame", sc.get(e->parent) ? sc.get(e->parent)->name : ""}, {"pos", v3(e->pos)}, {"r", glm::length(e->pos)},
                {"speed", glm::length(v)}, {"vel", v3(dvec3(v))}, {"spin", glm::length(w)}, {"worldVel", v3(M.velocityAt(e->pos, dvec3(v)))},
                {"altitude", S->altitude}, {"ground", S->ground}, {"air", S->airDensity}, {"gearDown", S->gearDown}, {"gearOut", S->gearOut}, {"throttle", S->throttle},
                {"engineSpeed", S->speed}, {"pulse", S->pulseSpeedNow}, {"assist", s ? s->props.value("assist", true) : true}, {"say", S->say},
                {"mass", b != NO_BODY ? physics().mass(b) : 0.0f}, {"alive", b != NO_BODY},
                {"input", {{"thrust", S->in.thrust}, {"brake", S->in.brake}, {"roll", S->in.roll}, {"lift", S->in.lift}, {"stick", {S->in.stick.x, S->in.stick.y}},
                           {"boost", S->in.boost}, {"land", S->in.land}, {"pulse", S->in.pulse}}},
                {"autopilot", g_auto.count(e->id) ? json{{"stage", g_auto[e->id].stage}, {"target", g_auto[e->id].target}} : json(nullptr)}};
  });
  registerCommand("ship.board", "ship.board [ship]: the first player sits down to fly (the nearest ship)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!pe || !en.playing()) return fail("not playing");
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : shipOf(sc, pe->id);
    if (!e) {
      double best = 1e18;
      for (auto& [id, x] : sc.entities())
        if (x->get<Ship>() && x->parent == pe->parent && glm::distance(x->pos, pe->pos) < best) best = glm::distance(x->pos, pe->pos), e = x.get();
    }
    if (!e || !e->get<Ship>()) return fail("no ship");
    if (net::role() == NetRole::Client) {
      net::rpc(0, "ship.board", json{{"ship", e->id}, {"player", pe->id}});
      return json{{"asked", e->name}};
    }
    if (!shipBoard(sc, *e, *pe)) return fail("can't sit down (taken, or too far)");
    return json{{"flying", e->name}};
  });
  registerCommand("ship.leave", "ship.leave: the first player stands up", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = en.players.empty() ? nullptr : pilotedBy(sc, en.players[0].entity);
    if (!e) return fail("not flying");
    shipLeave(sc, *e);
    return json("standing");
  });
  registerCommand("ship.input", "ship.input <frames> [thrust brake roll lift stickX stickY boost land pulse assist]: hold an input on the flown ship (tests)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = en.players.empty() ? nullptr : pilotedBy(sc, en.players[0].entity);
    if (!e) return fail("not flying");
    Override o;
    o.frames = a.size() > 1 ? std::stoi(a[1]) : 60;
    auto f = [&](size_t i, float d) { return a.size() > i ? std::stof(a[i]) : d; };
    o.in.thrust = f(2, 0), o.in.brake = f(3, 0), o.in.roll = f(4, 0), o.in.lift = f(5, 0), o.in.stick = vec2(f(6, 0), f(7, 0));
    o.in.boost = f(8, 0) > 0.5f, o.in.land = f(9, 0) > 0.5f, o.in.pulse = f(10, 0) > 0.5f, o.in.assist = f(11, 1) > 0.5f;
    g_override[e->id] = o;
    return json{{"holding", o.frames}};
  });
  registerCommand("ship.autopilot", "ship.autopilot <body|off> [land|noland]: fly the ship there with the pilot's own controls (tests): up, out, pulse, in, land", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = en.players.empty() ? nullptr : pilotedBy(sc, en.players[0].entity);
    if (!e && en.players.size()) e = shipOf(sc, en.players[0].entity);
    if (a.size() > 3) e = entArg(sc, a[3]);
    if (!e || !e->get<Ship>()) return fail("not flying or aboard (or ship.autopilot <body> land|noland <ship>)");
    if (a.size() < 2 || a[1] == "off") {
      g_auto.erase(e->id);
      e->get<Ship>()->autopilot = false;
      e->get<Ship>()->in = ShipInput{};
      return json("off");
    }
    Entity* t = entArg(sc, a[1]);
    if (!t || !t->get<Body>()) return fail("no such body");
    Autopilot A;
    A.target = t->id;
    A.land = !(a.size() > 2 && a[2] == "noland");
    A.stage = 0;
    g_auto[e->id] = A;
    return json{{"autopilot", t->name}};
  });
  registerCommand("ship.place", "ship.place <x y z> [yawDeg] [ship|-] [player]: put the first player's (or a player's) feet at a point of the ship (its own space), facing its nose turned by yaw (tests)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    if (a.size() < 4) return fail("ship.place <x y z> [yawDeg] [ship]");
    Entity* pe = a.size() > 6 ? entArg(sc, a[6]) : en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    Entity* ship = a.size() > 5 && a[5] != "-" ? entArg(sc, a[5]) : nullptr;
    if (!ship)
      for (auto& [id, x] : sc.entities())
        if (x->get<Ship>()) ship = x.get();
    Character* ch = pe ? en.character(pe->id, false) : nullptr;
    if (!pe || !ch || !ship || !pe->enabled) return fail("no player or ship");
    dvec3 l(std::stod(a[1]), std::stod(a[2]) + ch->params().height * 0.5, std::stod(a[3]));   // (given: the feet)
    double yaw = a.size() > 4 ? glm::radians(std::stod(a[4])) : 0.0;
    dquat face = glm::angleAxis(yaw, dvec3(0, 1, 0));
    if (Entity* in = shipOf(sc, pe->id); in && in->id == ship->id && ch->world() != &physics()) {   // already inside
      ch->setPosition(l);
      ch->setVelocity(vec3(0));
      pe->pos = l;
      if (Script* s = pe->get<Script>()) s->props["q"] = {face.w, face.x, face.y, face.z}, s->props["pitch"] = 0.0;
      return json{{"inside", true}};
    }
    if (ch->world() != &physics()) return fail("inside another ship");
    WorldXf sx = sc.world(ship), fx = sc.world(pe->parent);
    dvec3 p = fx.toLocal(sx.toWorld(l));
    ch->setPosition(p);
    ch->setVelocity(vec3(0));
    pe->pos = p;
    dquat q = glm::normalize(glm::inverse(fx.rot) * sx.rot * face);
    if (Script* s = pe->get<Script>()) s->props["q"] = {q.w, q.x, q.y, q.z}, s->props["pitch"] = 0.0;
    return json{{"placed", v3(p)}};
  });
  registerCommand("suit.info", "suit.info: the first player's suit: jetpack fuel and burn, zero-G, mag boots, dampers, height over the ground, speed", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    Character* ch = pe ? en.character(pe->id, false) : nullptr;
    if (!pe || !ch) return fail("not playing");
    const CharacterState& st = ch->state();
    dvec3 p = ch->position();
    vec3 v = ch->velocity(), up = ch->up();
    RayHit h;
    QueryFilter f;
    f.ignore = ch->bodyId();
    double hg = ch->world()->raycast(p, -up, 500, h, f) ? h.dist - ch->height * 0.5 : -1;
    Script* s = pe->get<Script>();
    return json{{"pack", ch->params().suit.pack}, {"fuel", st.fuel}, {"tank", ch->params().suit.tank}, {"jetting", st.jetting}, {"zeroG", st.zeroG}, {"mag", st.mag},
                {"magBoots", s ? s->props.value("mag", false) : false}, {"dampers", s ? s->props.value("dampers", true) : true},
                {"onGround", ch->onGround()}, {"height", hg}, {"speed", glm::length(v)}, {"vUp", glm::dot(v, up)}, {"vel", v3(dvec3(v))},
                {"thrust", v3(dvec3(st.thrust))}, {"frame", sc.get(pe->parent) ? sc.get(pe->parent)->name : ""},
                {"inside", ch->world() != &physics()}, {"local", v3(p)}, {"up", v3(dvec3(up))}};
  });
  registerCommand("ship.handling", "ship.handling [name]: the flown ship's handling (fighter light heavy heavyHover corvette hover); no name: the list", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    if (a.size() < 2) return json(shipHandlingNames());
    Entity* e = en.players.empty() ? nullptr : pilotedBy(sc, en.players[0].entity);
    if (!e) return fail("not flying");
    e->get<Ship>()->handling = a[1];
    return json{{"handling", a[1]}};
  });
}

}  // namespace kosmos
