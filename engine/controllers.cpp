// controllers.cpp: behaviours built into the engine, so a new project plays before it has any code.
//   "Character": walk, run, crouch (held), crawl (toggle), jump (coyote time, buffer, short hops), swim, climb ladders,
//   ride moving platforms; first person, over the shoulder or third person (V / pad Back) through the CameraRig;
//   keyboard+mouse or a gamepad; works on round planets (up follows gravity) and flat worlds. Footsteps, landings and
//   jumps are feel events with sounds picked by the ground's surface.
//   Props (Script::props, all optional): speed 4.3, runSpeed 5.7, crouchSpeed 1.8, crawlSpeed 1.2, swimSpeed 2.2,
//   swimRunSpeed 4.4 (m/s); the movement tuning of CharacterParams by the same names (height, radius, crouchHeight,
//   crawlHeight, eye, crouchEye, crawlEye, accel, airAccel, waterAccel, jumpHeight, jumpCutGravity, fallGravity,
//   coyoteTime, jumpBuffer, maxFall, stepHeight, maxSlope, edgeGuard, floatDepth, swimUp, swimDown, mass, strength);
//   jump (old: a fixed jump speed in m/s instead of jumpHeight); local (which local player drives it).
// A project replaces it by registering its own behaviour named "Player" (the space game does).
// Movement is one command per step (characterStep): offline it runs every frame and the physics steps it at its fixed
// rate; online the network runs it at its fixed tick on the player's machine (prediction) and on the server
// (net_predict.cpp). It reads nothing but the command and the character's own state, so both sides agree.
#include <SDL.h>

#include "app.h"
#include "audio.h"
#include "camera_rig.h"
#include "graphics.h"
#include "net.h"
#include "physics_components.h"

namespace kosmos {

static dquat fromTo(dvec3 a, dvec3 b) {
  a = glm::normalize(a);
  b = glm::normalize(b);
  double d = glm::dot(a, b);
  if (d > 0.999999) return dquat(1, 0, 0, 0);
  if (d < -0.999999) {
    dvec3 ax = glm::cross(dvec3(1, 0, 0), a);
    if (glm::length(ax) < 1e-6) ax = glm::cross(dvec3(0, 0, 1), a);
    return glm::angleAxis(PI, glm::normalize(ax));
  }
  dvec3 c = glm::cross(a, b);
  return glm::normalize(dquat(1 + d, c.x, c.y, c.z));
}

// the movement tuning from Script props (defaults: CharacterParams)
CharacterParams characterParamsFrom(const json& p) {
  CharacterParams c;
  if (!p.is_object()) return c;
  auto f = [&](const char* k, float& v) {
    auto it = p.find(k);
    if (it != p.end() && it->is_number()) v = it->get<float>();
  };
  f("height", c.height), f("radius", c.radius), f("crouchHeight", c.crouchHeight), f("crawlHeight", c.crawlHeight);
  f("eye", c.eye), f("crouchEye", c.crouchEye), f("crawlEye", c.crawlEye), f("swimEye", c.swimEye);
  f("accel", c.accel), f("airAccel", c.airAccel), f("waterAccel", c.waterAccel);
  f("jumpHeight", c.jumpHeight), f("jumpCutGravity", c.jumpCutGravity), f("fallGravity", c.fallGravity);
  f("coyoteTime", c.coyoteTime), f("jumpBuffer", c.jumpBuffer), f("maxFall", c.maxFall);
  f("stepHeight", c.stepHeight), f("maxSlope", c.maxSlopeDeg), f("floatDepth", c.floatDepth), f("swimUp", c.swimUp), f("swimDown", c.swimDown);
  f("mass", c.mass), f("strength", c.strength);
  if (auto it = p.find("edgeGuard"); it != p.end() && it->is_boolean()) c.edgeGuard = it->get<bool>();
  return c;
}

// one step of walking from a command (orientation, move, buttons); reads nothing but the command and the character
static void characterStep(Scene&, Entity& e, Script& s, const NetCmd& c, float dt) {
  Character* ch = engine().character(e.id);
  if (!ch) return;
  ch->setParams(characterParamsFrom(s.props));
  ch->jumpSpeed = s.props.contains("jump") && s.props["jump"].is_number() ? s.props["jump"].get<float>() : 0.0f;
  dvec3 up = dvec3(ch->up());
  dquat q = glm::normalize(c.view);
  q = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
  e.rot = q;
  dvec3 fwd = q * dvec3(0, 0, -1), right = q * dvec3(1, 0, 0);
  vec2 move = c.move;
  if (glm::length(move) > 1) move = glm::normalize(move);
  const CharacterState& st = ch->state();
  bool run = c.down("run") && move.y > 0.3f;   // sprinting is forward
  double speed = st.swimming ? (run ? s.props.value("swimRunSpeed", 4.4) : s.props.value("swimSpeed", 2.2))
                 : st.stance == Stance::Crawl  ? s.props.value("crawlSpeed", 1.2)
                 : st.stance == Stance::Crouch ? s.props.value("crouchSpeed", 1.8)
                 : run                         ? s.props.value("runSpeed", 5.7)
                                               : s.props.value("speed", 4.3);
  CharacterInput in;
  in.move = vec3((fwd * (double)move.y + right * (double)move.x) * speed);
  in.look = vec3(q * glm::angleAxis((double)c.pitch, dvec3(1, 0, 0)) * dvec3(0, 0, -1));
  in.jump = c.down("jump");
  in.jumpPressed = c.pressed("jump");
  in.crouch = c.down("crouch");
  in.crawl = c.pressed("crawl");
  ch->setInput(in);
  if (ch->manual) ch->simulate(dt);
  e.pos = ch->position();
}

// presentation state per character (not simulation: replays never touch it)
struct CharFeel {
  u32 landings = 0, jumps = 0;
  bool init = false, sprint = false;
  float stride = 0;
  dvec3 lastFeet{0};
  u32 buttons = 0;
};
static std::unordered_map<u32, CharFeel>& feel() {
  static std::unordered_map<u32, CharFeel> m;
  return m;
}

static void characterUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size()) return;
  LocalPlayer& lp = en.players[local];
  lp.entity = e.id;
  Character* ch = en.character(e.id);
  if (!ch) return;
  dvec3 up = dvec3(ch->up());

  // input
  vec2 move(0), look(0);
  bool toggleView = false;
  u32 held = 0;
  Input& in = en.input;
  Actions& A = actions();   // data/input.json (rebind in the editor's Input panel)
  NetCmd c;
  if (dt > 0 && !en.paused) {   // keyboard/mouse only when they belong to the game (gameInput), gamepads always
    bool kbm = en.gameInput;
    move = vec2(A.axis("move_left", "move_right", in, lp.pad, kbm), A.axis("move_back", "move_forward", in, lp.pad, kbm));
    look = vec2(A.axis("look_left", "look_right", in, lp.pad, kbm), A.axis("look_up", "look_down", in, lp.pad, kbm)) * (float)dt * 2.6f;
    if (lp.pad < 0 && kbm) look += glm::clamp(in.mouseDelta, vec2(-150), vec2(150)) * settings().value("mouseSensitivity", 0.12f) * 0.0174533f;
    for (const char* b : {"jump", "run", "crouch", "crawl"}) c.set(b, A.down(b, in, lp.pad, kbm) || A.pressed(b, in, lp.pad, kbm));
    held = c.buttons;
    toggleView = A.pressed("toggle_view", in, lp.pad, kbm);
  }
  if (toggleView) {
    const CameraRig* rig = e.get<CameraRig>();
    if (!rig || rig->canToggle) cameraToggle(local, false);
    s.props["thirdPerson"] = cameraMode(local) != CamMode::FirstPerson;
  }

  // orientation: carried round planets by the smallest turn that keeps it upright, and turned by a spinning platform
  dquat q(1, 0, 0, 0);
  if (s.props.contains("q")) {
    auto& a = s.props["q"];
    q = glm::normalize(dquat(a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()));
  }
  q = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
  float spin = ch->state().platformYaw;
  q = glm::normalize(glm::angleAxis(-(double)look.x + (double)spin * dt, up) * q);
  double pitch = std::clamp(s.props.value("pitch", 0.0) - look.y, -1.5, 1.5);
  s.props["pitch"] = pitch;
  s.props["q"] = {q.w, q.x, q.y, q.z};
  e.rot = q;

  if (!net::movesFromCommands(e)) {   // offline (or client-authoritative): move now, physics steps it this frame
    CharFeel& F = feel()[e.id];
    c.move = move;
    c.view = q;
    c.pitch = (float)pitch;
    c.prev = F.buttons;
    F.buttons = held;
    characterStep(sc, e, s, c, (float)dt);
  }
}

// after physics (drawn poses are in): the camera, footsteps, landings
static void characterLate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size() || !e.enabled) return;
  LocalPlayer& lp = en.players[local];
  Character* ch = en.character(e.id, false);
  if (!ch || !ch->enabled()) return;
  WorldXf fxf = e.parent ? sc.world(e.parent) : WorldXf{};   // the frame physics runs in (planet or flat land)
  dvec3 up = dvec3(ch->up());
  const CharacterParams& P = ch->params();
  double standH = std::max(P.height, 2 * P.radius + 0.02f);
  dvec3 feetL = e.pos - up * (standH * 0.5);   // e.pos is the drawn (interpolated) place
  const CharacterState& st = ch->state();
  CharFeel& F = feel()[e.id];
  bool kbm = en.gameInput;
  bool sprint = actions().down("run", en.input, lp.pad, kbm) && glm::length(ch->velocity()) > P.height * 2.6f;
  float landed = 0;
  if (F.init && st.landings != F.landings) {
    landed = st.landSpeed;
    if (landed > 2.5f) {
      FeelEvent ev;
      ev.kind = "land";
      ev.entity = e.id;
      ev.pos = fxf.toWorld(feetL);
      ev.speed = landed;
      ev.surface = ch->groundSurface();
      feelEvent(ev);
    }
    F.stride = 0;
  }
  if (F.init && st.jumps != F.jumps) {
    FeelEvent ev;
    ev.kind = "jump";
    ev.entity = e.id;
    ev.pos = fxf.toWorld(feetL);
    ev.surface = ch->groundSurface();
    feelEvent(ev);
  }
  // footsteps: one per stride walked on the ground (ladders: per rung climbed)
  if (F.init && dt > 0) {
    dvec3 d = feetL - F.lastFeet;
    double flat = glm::length(d - up * glm::dot(d, up));
    bool climbing = st.ladder;
    if ((ch->onGround() || climbing) && !st.swimming && flat < 2.0) {
      F.stride += (float)(climbing ? std::abs(glm::dot(d, up)) * 2.0 : flat);
      float strideLen = st.stance == Stance::Stand ? 1.4f : 1.0f;
      if (F.stride > strideLen) {
        F.stride -= strideLen;
        FeelEvent ev;
        ev.kind = "step";
        ev.entity = e.id;
        ev.pos = fxf.toWorld(feetL);
        ev.speed = (float)(flat / dt);
        ev.surface = climbing ? -2 : ch->groundSurface();
        ev.quiet = st.stance != Stance::Stand;
        feelEvent(ev);
      }
    }
  }
  F.landings = st.landings, F.jumps = st.jumps, F.lastFeet = feetL, F.init = true;

  // camera
  RigTarget t;
  t.frame = fxf;
  t.pos = feetL;
  t.body = e.rot;
  t.view = e.rot * glm::angleAxis(s.props.value("pitch", 0.0), dvec3(1, 0, 0));
  t.up = up;
  t.vel = ch->velocity();
  t.eye = ch->eyeHeight();
  t.grounded = ch->onGround();
  t.sprinting = sprint;
  t.swimming = st.swimming;
  t.landed = landed;
  t.ignore[0] = ch->bodyId();
  const CameraRig* rig = e.get<CameraRig>();
  if (!rig && s.props.value("thirdPerson", false) && cameraMode(local) == CamMode::FirstPerson) cameraSetMode(local, CamMode::Orbit);
  cameraRigUpdate(lp, rig, t, dt);
  if (cameraMode(local) != CamMode::FirstPerson && !e.get<MeshRenderer>()) {   // no model yet: the body as an outline
    WorldXf cx{fxf.toWorld(e.pos), fxf.rot * e.rot};
    double hh = ch->height, r = ch->radius;
    dvec3 base = fxf.toWorld(feetL);
    dvec3 U = fxf.rot * up;
    renderer().circle(base + U * (hh - r), U, r, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().circle(base + U * r, U, r, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().line(cx.pos, cx.pos + fxf.rot * (e.rot * dvec3(0, 0, -1)) * 0.6, vec4(1, 0.4f, 0.2f, 1));
  }
}

static void characterStop(Scene&, Entity& e, Script&) { feel().erase(e.id); }

void registerBuiltinBehaviours() {
  registerBehaviour({"Character",
                     "Built-in player: walk, run (Shift), crouch (Ctrl), crawl (C), jump, swim, ladders; V = camera view; gamepad. "
                     "Works on planets and flat worlds. Tuning in props (see controllers.cpp).",
                     nullptr, characterStop, characterUpdate, nullptr, characterLate});
  net::registerMover({"Character", characterStep, nullptr});   // predicted online, moved by the server from commands
}

}  // namespace kosmos
