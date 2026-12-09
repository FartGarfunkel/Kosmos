// controllers.cpp: behaviours built into the engine, so a new project plays before it has any code.
//   "Character": walk, run, crouch-walk, jump; first person or third person (V); keyboard+mouse or a gamepad;
//   works on round planets (up follows gravity) and flat worlds. Props (Script::props): speed, runSpeed, jump,
//   thirdPerson, camDistance, local (which local player drives it).
// A project replaces it by registering its own behaviour named "Player" (the space game does).
#include <SDL.h>

#include "app.h"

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
  if (lp.pad < 0 && en.gameInput && dt > 0) {
    move.y = (in.down(SDL_SCANCODE_W) ? 1.f : 0.f) - (in.down(SDL_SCANCODE_S) ? 1.f : 0.f);
    move.x = (in.down(SDL_SCANCODE_D) ? 1.f : 0.f) - (in.down(SDL_SCANCODE_A) ? 1.f : 0.f);
    look = glm::clamp(in.mouseDelta, vec2(-150), vec2(150)) * settings().value("mouseSensitivity", 0.12f) * 0.0174533f;
    jump = in.pressed(SDL_SCANCODE_SPACE);
    run = in.down(SDL_SCANCODE_LSHIFT);
    toggleView = in.pressed(SDL_SCANCODE_V);
  } else if (lp.pad >= 0 && lp.pad < (int)in.pads.size() && dt > 0) {
    Gamepad& p = in.pads[lp.pad];
    move = vec2(p.axis[PAD_LX], -p.axis[PAD_LY]);
    look = vec2(p.axis[PAD_RX], p.axis[PAD_RY]) * (float)dt * 2.6f;
    jump = p.pressed(PAD_A);
    run = p.btn[PAD_LS];
    toggleView = p.pressed(PAD_RS);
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

  dvec3 fwd = q * dvec3(0, 0, -1), right = q * dvec3(1, 0, 0);
  if (glm::length(move) > 1) move = glm::normalize(move);
  double speed = run ? s.props.value("runSpeed", 8.0) : s.props.value("speed", 4.2);
  ch->jumpSpeed = (float)s.props.value("jump", 5.0);
  ch->update((float)dt, vec3((fwd * (double)move.y + right * (double)move.x) * speed), jump, 0.0f);
  e.pos = ch->position();
  e.rot = q;

  // camera
  dquat camL = q * glm::angleAxis(pitch, dvec3(1, 0, 0));
  dvec3 eye = ch->position() + up * (ch->height * 0.5 - 0.12);
  lp.cam.fovY = glm::radians(settings().value("fov", 70.0f));
  lp.cam.nearZ = 0.03f;
  if (s.props.value("thirdPerson", false)) {
    double dist = s.props.value("camDistance", 4.0);
    dvec3 back = camL * dvec3(0, 0, 1);
    RayHit hit;   // don't put the camera inside a wall
    if (physics().raycast(eye + up * 0.4, vec3(back), dist, hit)) dist = std::max(0.3, hit.dist - 0.2);
    eye = eye + up * 0.4 + back * dist;
    // the body, drawn as an outline until the character has a model
    WorldXf cx{fxf.toWorld(ch->position()), fxf.rot * q};
    renderer().circle(cx.pos + fxf.rot * up * (double)(ch->height * 0.5 - ch->radius), fxf.rot * up, ch->radius, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().circle(cx.pos - fxf.rot * up * (double)(ch->height * 0.5 - ch->radius), fxf.rot * up, ch->radius, vec4(0.9f, 0.8f, 0.5f, 1));
    renderer().line(cx.pos, cx.pos + fxf.rot * fwd * 0.6, vec4(1, 0.4f, 0.2f, 1));
  }
  lp.cam.pos = fxf.toWorld(eye);
  lp.cam.rot = glm::normalize(fxf.rot * camL);
}

void registerBuiltinBehaviours() {
  registerBehaviour({"Character", "Built-in player: walk, run (Shift), jump, V = first/third person, gamepad. Works on planets and flat worlds.",
                     nullptr, nullptr, characterUpdate});
}

}  // namespace kosmos
