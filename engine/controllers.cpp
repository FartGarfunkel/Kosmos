// controllers.cpp: behaviours built into the engine, so a new project plays before it has any code.
//   "Character": walk, run, crouch-walk, jump; first person or third person (V); keyboard+mouse or a gamepad;
//   works on round planets (up follows gravity) and flat worlds. Props (Script::props): speed, runSpeed, jump,
//   thirdPerson, camDistance, local (which local player drives it).
// A project replaces it by registering its own behaviour named "Player" (the space game does).
// Movement is one command per step (characterStep): offline it runs every frame; online the network runs it at its
// fixed tick on the player's machine (prediction) and on the server (net_predict.cpp), and the behaviour only looks.
#include <SDL.h>

#include "app.h"
#include "net.h"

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

// one step of walking from a command (orientation, walk/run velocity, jump); reads nothing but the command
static void characterStep(Scene&, Entity& e, Script& s, const NetCmd& c, float dt) {
  Character* ch = engine().character(e.id);
  if (!ch) return;
  dvec3 up = dvec3(ch->up());
  dquat q = glm::normalize(c.view);
  q = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
  e.rot = q;
  dvec3 fwd = q * dvec3(0, 0, -1), right = q * dvec3(1, 0, 0);
  vec2 move = c.move;
  if (glm::length(move) > 1) move = glm::normalize(move);
  double speed = c.down("run") ? s.props.value("runSpeed", 8.0) : s.props.value("speed", 4.2);
  ch->jumpSpeed = (float)s.props.value("jump", 5.0);
  ch->update(dt, vec3((fwd * (double)move.y + right * (double)move.x) * speed), c.pressed("jump"), 0.0f);
  if (ch->manual) ch->simulate(dt);
  e.pos = ch->position();
}

static void characterUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size()) return;
  LocalPlayer& lp = en.players[local];
  lp.entity = e.id;
  Character* ch = en.character(e.id);
  if (!ch) return;
  WorldXf fxf = e.parent ? sc.world(e.parent) : WorldXf{};   // the frame physics runs in (planet or flat land)
  dvec3 up = dvec3(ch->up());

  // input
  vec2 move(0), look(0);
  bool jump = false, run = false, toggleView = false;
  Input& in = en.input;
  Actions& A = actions();   // data/input.json (rebind in the editor's Input panel)
  if (dt > 0 && !en.paused) {   // keyboard/mouse only when they belong to the game (gameInput), gamepads always
    bool kbm = en.gameInput;
    move = vec2(A.axis("move_left", "move_right", in, lp.pad, kbm), A.axis("move_back", "move_forward", in, lp.pad, kbm));
    look = A.look(in, lp.pad, kbm, (float)dt);   // sticks + mouse with the player's sensitivity, curve and invert (Options)
    jump = A.pressed("jump", in, lp.pad, kbm);
    run = A.down("run", in, lp.pad, kbm);
    toggleView = A.pressed("toggle_view", in, lp.pad, kbm);
  }
  if (toggleView) s.props["thirdPerson"] = !s.props.value("thirdPerson", false);

  // orientation: carried round planets by the smallest turn that keeps it upright
  dquat q(1, 0, 0, 0);
  if (s.props.contains("q")) {
    auto& a = s.props["q"];
    q = glm::normalize(dquat(a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()));
  }
  q = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
  q = glm::normalize(glm::angleAxis(-(double)look.x, up) * q);
  double pitch = std::clamp(s.props.value("pitch", 0.0) - look.y, -1.5, 1.5);
  s.props["pitch"] = pitch;
  s.props["q"] = {q.w, q.x, q.y, q.z};
  e.rot = q;

  if (!net::movesFromCommands(e)) {   // offline (or client-authoritative): move now, physics steps it this frame
    NetCmd c;
    c.move = move;
    c.view = q;
    c.pitch = (float)pitch;
    c.set("jump", jump);
    c.set("run", run);
    characterStep(sc, e, s, c, (float)dt);
  }

  // camera (from the entity: online it is where the network draws the predicted player)
  dquat camL = q * glm::angleAxis(pitch, dvec3(1, 0, 0));
  dvec3 eye = e.pos + up * (ch->height * 0.5 - 0.12);
  lp.cam.fovY = glm::radians(settings().value("fov", 70.0f));
  lp.cam.nearZ = 0.03f;
  if (s.props.value("thirdPerson", false)) {
    double dist = s.props.value("camDistance", 4.0);
    dvec3 back = camL * dvec3(0, 0, 1);
    RayHit hit;   // don't put the camera inside a wall
    if (physics().raycast(eye + up * 0.4, vec3(back), dist, hit)) dist = std::max(0.3, hit.dist - 0.2);
    eye = eye + up * 0.4 + back * dist;
    // the body, drawn as an outline until the character has a model
    WorldXf cx{fxf.toWorld(e.pos), fxf.rot * q};
    renderer().circle(cx.pos + fxf.rot * up * (double)(ch->height * 0.5 - ch->radius), fxf.rot * up, ch->radius, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().circle(cx.pos - fxf.rot * up * (double)(ch->height * 0.5 - ch->radius), fxf.rot * up, ch->radius, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().line(cx.pos, cx.pos + fxf.rot * (q * dvec3(0, 0, -1)) * 0.6, vec4(1, 0.4f, 0.2f, 1));
  }
  lp.cam.pos = fxf.toWorld(eye);
  lp.cam.rot = glm::normalize(fxf.rot * camL);
}

void registerBuiltinBehaviours() {
  Behaviour ch{"Character", "Built-in player: walk, run (Shift), jump, V = first/third person, gamepad. Works on planets and flat worlds.",
               nullptr, nullptr, characterUpdate};
  ch.props = {propSpec("speed", 4.2, "walking speed (m/s)", 0.5f, 20),
              propSpec("runSpeed", 8.0, "speed while Run is held (m/s)", 0.5f, 40),
              propSpec("jump", 5.0, "jump speed (m/s): 5 is about 1.2 m high", 0, 30),
              propSpec("thirdPerson", false, "start in third person (V switches)"),
              propSpec("camDistance", 4.0, "third person: camera distance (m)", 1, 20),
              propSpec("local", 0, "which local player drives it (0 = player 1; split-screen 1..3)", 0, 3)};
  registerBehaviour(ch);
  net::registerMover({"Character", characterStep, nullptr});   // predicted online, moved by the server from commands
  registerToolBehaviours();   // tool_behaviours.cpp: TerrainTool, BuildTool (sandbox tools any project can use)
}

}  // namespace kosmos
