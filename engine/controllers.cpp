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
// Kits: Stats "speed" and "jump" scale the speeds and the jump height (a base is the walking speed in m/s / the jump
// height in m; modifiers alone scale the props); a dead Health takes no input; each landing sends kit event "landed"
// {speed} (fall damage); the water it swims in is kit::waterAt (WaterVolume boxes, the sea), swim_up / swim_down.
// A project replaces it by registering its own behaviour named "Player" (the space game does).
// Movement is one command per step (characterStep): offline it runs every frame and the physics steps it at its fixed
// rate; online the network runs it at its fixed tick on the player's machine (prediction) and on the server
// (net_predict.cpp). It reads nothing but the command and the character's own state, so both sides agree.
#include <SDL.h>

#include "anim.h"
#include "app.h"
#include "audio.h"
#include "camera_rig.h"
#include "environment.h"
#include "flight.h"
#include "graphics.h"
#include "kits.h"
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

// the suit's numbers (jetpack, zero-G thrusters, mag boots): data/flight/suit.json, the project's own if it has one
static SuitParams suitDefaults() {
  static SuitParams S;
  static i64 stamp = -1;
  // the engine's file, then the project's on top (it only needs the values it changes, e.g. {"jetpack": {"wear": true}})
  std::string base = paths::data("flight/suit.json");
  std::string proj = paths::project().empty() ? std::string() : paths::projectFile("data/flight/suit.json");
  if (!proj.empty() && !fileExists(proj)) proj.clear();
  i64 st = ((i64)fileMTime(base) ^ (i64)hashString(base)) * 31 + (proj.empty() ? 0 : ((i64)fileMTime(proj) ^ (i64)hashString(proj)));
  if (st == stamp) return S;
  stamp = st;
  S = SuitParams{};
  for (const std::string& path : {base, proj}) {
    json j;
    if (path.empty() || !loadJson(path, j) || !j.is_object()) continue;
    auto f = [](const json& o, const char* k, float& v) {
      if (o.is_object() && o.contains(k) && o[k].is_number()) v = o[k].get<float>();
    };
    const json& J = j.value("jetpack", json::object());
    f(J, "tank", S.tank), f(J, "minLight", S.minLight), f(J, "kickG", S.kickG), f(J, "kickTime", S.kickTime), f(J, "holdG", S.holdG);
    f(J, "climb", S.climb), f(J, "airAccel", S.airAccel), f(J, "airTop", S.airTop), f(J, "sideBurn", S.sideBurn), f(J, "freeRange", S.freeRange);
    f(J, "hoverBurn", S.hoverBurn), f(J, "refill", S.refill), f(J, "refillFloat", S.refillFloat), f(J, "airlessKick", S.airlessKick);
    f(J, "airlessHold", S.airlessHold), f(J, "airlessAir", S.airlessAir);
    const json& Z = j.value("zeroG", json::object());
    f(Z, "accel", S.accel), f(Z, "top", S.top), f(Z, "boostAccel", S.boostAccel), f(Z, "boostTop", S.boostTop), f(Z, "brake", S.brake);
    f(Z, "settle", S.settle), f(Z, "floor", S.floor), f(Z, "burn", S.burn), f(Z, "boostBurn", S.boostBurn), f(Z, "dampBurn", S.dampBurn);
    f(Z, "rollRate", S.rollRate), f(Z, "zeroG", S.zeroG);
    const json& M = j.value("magBoots", json::object());
    f(M, "magReach", S.magReach), f(M, "magG", S.magG);
    if (J.is_object() && J.contains("wear") && J["wear"].is_boolean()) S.pack = J["wear"].get<bool>();
  }
  return S;
}

// the movement tuning from Script props (defaults: CharacterParams; the suit: data/flight/suit.json, prop "jetpack")
CharacterParams characterParamsFrom(const json& p) {
  CharacterParams c;
  c.suit = suitDefaults();
  if (!p.is_object()) return c;
  if (auto it = p.find("jetpack"); it != p.end() && it->is_boolean()) c.suit.pack = it->get<bool>();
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
  if (auto it = p.find("autoCrawl"); it != p.end() && it->is_boolean()) c.autoCrawl = it->get<bool>();
  if (auto it = p.find("ledgeGrab"); it != p.end() && it->is_boolean()) c.ledgeGrab = it->get<bool>();
  f("ledgeReach", c.ledgeReach);
  return c;
}

// a Stats stat as a scale of `ref`: a base is the value itself (m/s, m), modifiers alone scale ref
static float statScale(const Stats& st, const char* stat, float ref) {
  if (!st.has(stat) || ref <= 0) return 1;
  if (st.baseOf(stat, -1e30f) > -1e29f) return std::max(0.0f, st.value(stat, ref)) / ref;
  Stats tmp = st;
  tmp.setBase(stat, ref);
  return std::max(0.0f, tmp.value(stat, ref)) / ref;
}

// one step of walking from a command (orientation, move, buttons); reads nothing but the command and the character
static void characterStep(Scene&, Entity& e, Script& s, const NetCmd& c, float dt) {
  Character* ch = engine().character(e.id);
  if (!ch) return;
  CharacterParams prm = characterParamsFrom(s.props);
  float speedK = 1, jumpK = 1;
  if (const Stats* st = e.get<Stats>()) {   // (replicated, so the server and the predicting client scale alike)
    speedK = statScale(*st, "speed", (float)s.props.value("speed", 4.3));
    jumpK = statScale(*st, "jump", prm.jumpHeight);
    prm.jumpHeight *= jumpK;
  }
  ch->setParams(prm);
  ch->jumpSpeed = s.props.contains("jump") && s.props["jump"].is_number() ? s.props["jump"].get<float>() * std::sqrt(jumpK) : 0.0f;
  const Health* hp = e.get<Health>();
  bool dead = hp && hp->dead;
  dvec3 up = dvec3(ch->up());
  dquat q = glm::normalize(c.view);
  const bool zeroG = ch->state().zeroG;   // floating: the view turns freely (roll too); else upright on the ground
  if (!zeroG) q = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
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
  in.look = vec3(q * glm::angleAxis((double)c.pitch, dvec3(1, 0, 0)) * dvec3(0, 0, -1));
  if (!dead) {   // (the dead don't walk: they fall where they are)
    in.move = vec3((fwd * (double)move.y + right * (double)move.x) * speed * (double)speedK);
    // (polishA) root motion: an Animator in Velocity (or Apply) mode on this character walks it at its clips' speed;
    // the input then only steers the animation (graph parameters). Prediction replays see today's root velocity.
    if (vec3 rv; animRootMotionMove(e.id, rv)) in.move = rv * speedK;
    in.jump = c.down("jump");
    in.jumpPressed = c.pressed("jump");
    in.crouch = c.down("crouch");
    in.crawl = c.pressed("crawl");
    in.swimUp = c.down("swim_up");
    in.swimDown = c.down("swim_down");
    // the suit: zero-G thrust along the view (forward/back, sideways, jump up / crouch down), boost on run, the
    // dampers and mag boots as the player set them; space frames have no air; the dampers stop you beside a ship
    dvec3 upB = q * dvec3(0, 1, 0);
    dvec3 fly = fwd * (double)move.y + right * (double)move.x + upB * (double)((c.down("jump") ? 1 : 0) - (c.down("crouch") ? 1 : 0));
    if (glm::length(fly) > 1) fly = glm::normalize(fly);
    in.fly = vec3(fly);
    in.upWant = vec3(upB);
    in.boost = c.down("run");
    in.dampers = !c.down("damp_off");
    in.magBoots = c.down("mag_on");
    in.space = frames::kind(engine().scene, e.parent) == FrameKind::Space;
    if (!in.space && frames::kind(engine().scene, e.parent) != FrameKind::None) {   // the wind, in the character's frame
      WorldXf fx = engine().scene.world(e.parent);
      in.wind = vec3(glm::inverse(fx.rot) * env::windAt(fx.toWorld(ch->position())));
    }
    if (in.space || zeroG) {
      double best = 60;
      for (auto& [id, se] : engine().scene.entities()) {
        if (!se->get<Ship>() || se->parent != e.parent) continue;
        double d = glm::distance(se->pos, ch->position());
        BodyId b = shipBody(*se);
        if (d < best && b != NO_BODY && ch->world() == &physics()) {
          best = d;
          vec3 w = physics().angularVelocity(b);
          in.refVel = physics().velocity(b) + glm::cross(w, vec3(ch->position() - physics().centerOfMass(b)));
          in.refAccel = glm::length(se->get<Ship>()->accel) < 200 ? se->get<Ship>()->accel : vec3(0);
        }
      }
    }
  }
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
  float roll = 0;
  bool toggleView = false;
  u32 held = 0;
  Input& in = en.input;
  Actions& A = actions();   // data/input.json (rebind in the editor's Input panel)
  NetCmd c;
  if (dt > 0 && !en.paused) {   // keyboard/mouse only when they belong to the game (gameInput), gamepads always
    bool kbm = en.gameInput;
    move = vec2(A.axis("move_left", "move_right", in, lp.pad, kbm), A.axis("move_back", "move_forward", in, lp.pad, kbm));
    look = A.look(in, lp.pad, kbm, (float)dt);   // sticks + mouse with the player's sensitivity, curve and invert (Options)
    for (const char* b : {"jump", "run", "crouch", "crawl", "swim_up", "swim_down"}) c.set(b, A.down(b, in, lp.pad, kbm) || A.pressed(b, in, lp.pad, kbm));
    toggleView = A.pressed("toggle_view", in, lp.pad, kbm);
    if (A.pressed("mag_boots", in, lp.pad, kbm)) s.props["mag"] = !s.props.value("mag", false);
    if (A.pressed("dampers", in, lp.pad, kbm)) s.props["dampers"] = !s.props.value("dampers", true);
    roll = A.axis("suit_roll_left", "suit_roll_right", in, lp.pad, kbm);
  }
  c.set("mag_on", s.props.value("mag", false));
  c.set("damp_off", !s.props.value("dampers", true));
  held = c.buttons;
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
  double pitch = s.props.value("pitch", 0.0);
  if (ch->state().zeroG && ch->enabled()) {
    // floating: six ways free. The pitch folds into the body, the look turns it about its own axes, roll on its keys
    float rr = ch->params().suit.rollRate;
    q = glm::normalize(q * glm::angleAxis(pitch, dvec3(1, 0, 0)));
    q = glm::normalize(q * glm::angleAxis(-(double)look.x, dvec3(0, 1, 0)) * glm::angleAxis(-(double)look.y, dvec3(1, 0, 0)) *
                       glm::angleAxis(-(double)roll * rr * dt, dvec3(0, 0, 1)));
    pitch = 0;
  } else {
    // back under gravity: the body comes upright over a moment (not at once), then follows "up" exactly
    dquat upright = glm::normalize(fromTo(q * dvec3(0, 1, 0), up) * q);
    double off = std::acos(std::clamp(glm::dot(q * dvec3(0, 1, 0), up), -1.0, 1.0));
    q = off > 0.03 && dt > 0 ? glm::normalize(glm::slerp(q, upright, std::min(1.0, 6.0 * dt))) : upright;
    float spin = ch->state().platformYaw;
    q = glm::normalize(glm::angleAxis(-(double)look.x + (double)spin * dt, dvec3(q * dvec3(0, 1, 0))) * q);
    pitch = std::clamp(pitch - look.y, -1.5, 1.5);
  }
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
    kit::send(sc, "landed", e.id, 0, json{{"speed", landed}});   // fall damage (Health.fallDamage), sounds, dust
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
  // the suit's thrusters: the jetpack's burn, zero-G pushes and the dampers' puffs
  if (dt > 0 && (st.jetting || glm::length(st.thrust) > 0.3f)) {
    PlayParams jp;
    jp.spatial = true;
    jp.entity = e.id;
    jp.minDistance = 1;
    jp.maxDistance = 60;
    jp.volume = 0.45f;
    float power = st.jetting ? (st.ignite > 0 ? 1.0f : 0.7f) : std::clamp(glm::length(st.thrust) / std::max(1.0f, P.suit.boostAccel), 0.1f, 0.8f);
    audio::thrusterSound(strf("suit%u", e.id), power, 0.25f, jp);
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

void characterControl(Scene& sc, Entity& e, Script& s, double dt) { characterUpdate(sc, e, s, dt); }
void characterCamera(Scene& sc, Entity& e, Script& s, double dt) { characterLate(sc, e, s, dt); }
void registerCharacterMover(const std::string& behaviour) {
  net::registerMover({behaviour, characterStep, [](Entity&, Script& s, NetCmd& c) {
                        c.set("mag_on", s.props.value("mag", false));
                        c.set("damp_off", !s.props.value("dampers", true));
                      }});
}

// the water characters swim in: the kits' WaterVolume boxes and the frame's sea (kit::waterAt), in frame space
static bool kitWater(dvec3 p, WaterSample& o) {
  Scene& sc = engine().scene;
  WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
  WaterQuery q = kit::waterAt(sc, fx.toWorld(p));
  if (q.depth < -1e20) return false;   // no water anywhere
  if (Entity* ve = q.volume ? sc.get(q.volume) : nullptr)
    if (WaterVolume* v = ve->get<WaterVolume>(); v && !v->affectCharacters) return false;
  dquat toF = glm::inverse(fx.rot);
  o.in = q.inWater;
  o.depth = q.depth;
  o.up = vec3(toF * q.up);
  o.flow = vec3(toF * dvec3(q.flow));
  o.density = q.density;
  return true;
}

// Other machines' players (a server running a client's player from its commands; a client seeing everyone else):
// drawn between their last two steps instead of at the raw step positions (commands arrive in bursts), and their
// footsteps and landings sound like a local player's.
struct RemoteFeel {
  dvec3 cur{0};
  double t = -1, pushedAt = 0;   // the latest step's time on the step timeline, when it was pushed (our clock)
  NetInterp ni;                  // drawn a little in the past between steps, the delay following how they come
  bool init = false;
  float stride = 0;
  u32 landings = 0;
  dvec3 lastDrawn{0};
  // numbers for net.remotefeel: drawn movement per frame (smooth: max near the mean), steps sounded
  u32 frames = 0, moving = 0, steps = 0, stills = 0, stalls = 0, stallFrames = 0, run = 0;
  double sum = 0, mx = 0, runStart = 0, dtSum = 0;
};
static std::unordered_map<u32, RemoteFeel> g_remoteFeel;
void remotePlayers(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  auto& st = g_remoteFeel;
  if (!sc.playing || net::role() == NetRole::Off) {
    st.clear();
    return;
  }
  std::erase_if(st, [&](auto& kv) { return !sc.get(kv.first); });
  double now = nowSeconds(), tick = 1.0 / std::max(10.0, net::tickRate());
  for (auto& [id, e] : sc.entities()) {
    Script* s = e->get<Script>();
    if (!s || (s->behaviour != "Player" && s->behaviour != "Character") || !e->enabled) continue;
    bool local = false;
    for (auto& lp : en.players) local |= lp.entity == id;
    if (local) continue;
    RemoteFeel& R = st[id];
    Character* ch = en.character(id, false);
    if (ch && ch->manual) {   // the server moves it one command at a time, in bursts as they arrive
      // each command is one tick of the sender's: its steps get times a tick apart (from now after a pause), then
      // drawn like any remote entity. Standing still: the same place again each tick (no coasting past the stop)
      dvec3 p = ch->position();
      if (!R.init || glm::distance(p, R.cur) > 5) {
        R.ni.reset();
        R.t = -1;
        R.init = true;
      }
      if (R.t < 0 || p != R.cur || now - R.pushedAt > tick * 1.5) {
        double t = (R.t >= 0 && now - (R.t + tick) < 0.3 && R.t + tick < now + 0.1) ? R.t + tick : now;
        R.ni.push(t, now, 0.0, p, e->rot);
        R.t = t, R.pushedAt = now, R.cur = p;
      }
      dvec3 vp;
      dquat vq;
      if (R.ni.view(now, vp, vq)) e->pos = vp;
    }
    // footsteps from how it moves (a client sees remote players as interpolated poses: no character there)
    WorldXf fx = sc.world(e->parent);
    dvec3 up = ch ? fx.rot * dvec3(ch->up()) : glm::normalize(fx.rot * (glm::length(e->pos) > 1 ? glm::normalize(e->pos) : dvec3(0, 1, 0)));
    dvec3 w = fx.toWorld(e->pos);
    bool grounded = ch ? ch->onGround() : true;
    if (!ch) {   // near the ground under it?
      RayHit h;
      QueryFilter f;
      f.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);
      grounded = e->parent == sc.activeFrame && physics().raycast(e->pos, vec3(glm::inverse(fx.rot) * -up), 1.3, h, f);
    }
    if (R.lastDrawn != dvec3(0) && dt > 0) {
      dvec3 d = w - R.lastDrawn;
      double flat = glm::length(d - up * glm::dot(d, up));
      // a stall: frames drawn without moving between moving ones, shorter than 0.4 s (longer: it stood still)
      if (flat < 2.0 && flat > 1e-4) {
        if (R.run && now - R.runStart < 0.4) R.stalls++, R.stallFrames += R.run;
        R.run = 0;
        R.frames++, R.moving++, R.sum += flat, R.mx = std::max(R.mx, flat / dt), R.dtSum += dt;
      } else if (flat <= 1e-4 && R.moving) {
        if (!R.run++) R.runStart = now;
        R.frames++, R.stills++;
      }
      if (grounded && flat < 2.0) {
        R.stride += (float)flat;
        if (R.stride > 1.4f) {
          R.stride -= 1.4f;
          FeelEvent ev;
          ev.kind = "step";
          ev.entity = id;
          ev.pos = w - up * 0.9;
          ev.speed = (float)(flat / dt);
          ev.surface = ch ? ch->groundSurface() : -1;
          feelEvent(ev);
          R.steps++;
        }
      }
      if (ch && ch->state().landings != R.landings && ch->state().landSpeed > 2.5f) {
        FeelEvent ev;
        ev.kind = "land";
        ev.entity = id;
        ev.pos = w - up * 0.9;
        ev.speed = ch->state().landSpeed;
        ev.surface = ch->groundSurface();
        feelEvent(ev);
      }
    }
    if (ch) R.landings = ch->state().landings;
    R.lastDrawn = w;
  }
}

void registerBuiltinBehaviours() {
  registerCommand("net.remotefeel", "net.remotefeel [reset]: other machines' players as drawn here: frames, mean/max drawn speed (m/s), frames without movement, footsteps", [](auto& a) {
    if (a.size() > 1 && a[1] == "reset") {
      for (auto& [id, R] : g_remoteFeel) R.frames = R.moving = R.steps = R.stills = R.stalls = R.stallFrames = R.run = 0, R.sum = R.mx = R.dtSum = 0;
      return json("reset");
    }
    json r = json::object();
    for (auto& [id, R] : g_remoteFeel)
      r[std::to_string(id)] = {{"frames", R.frames}, {"stillFrames", R.stills}, {"meanSpeed", R.dtSum > 0 ? R.sum / R.dtSum : 0}, {"maxSpeed", R.mx}, {"steps", R.steps},
                                    {"stalls", R.stalls}, {"stallFrames", R.stallFrames}, {"frameMs", R.moving ? R.dtSum / R.moving * 1000 : 0}};
    return r;
  });
  physics().waterQuery = kitWater;
  for (const char* b : {"mag_on", "damp_off"})   // the suit's switches travel in the movement commands
    if (net::buttonBit(b) < 0) net::commandButtons().push_back(b);
  Behaviour ch{"Character",
               "Built-in player: walk, run (Shift), crouch (Ctrl), crawl (C), jump, swim, ladders; V = camera view; gamepad. "
               "Works on planets and flat worlds. Tuning in props (see controllers.cpp).",
               nullptr, characterStop, characterUpdate, nullptr, characterLate};
  auto tune = [](const char* n, double def, const char* tip, float mn, float mx) {   // CharacterParams by name (Tuning)
    PropSpec p = propSpec(n, def, tip, mn, mx);
    p.group = "Tuning";
    return p;
  };
  ch.props = {propSpec("speed", 4.3, "walking speed (m/s)", 0.5f, 20), propSpec("runSpeed", 5.7, "speed while Run is held (m/s)", 0.5f, 40),
              propSpec("crouchSpeed", 1.8, "crouching speed (m/s)", 0.2f, 10), propSpec("crawlSpeed", 1.2, "crawling speed (m/s)", 0.2f, 10),
              propSpec("swimSpeed", 2.2, "swimming speed (m/s)", 0.2f, 10), propSpec("swimRunSpeed", 4.4, "swimming with Run held (m/s)", 0.2f, 15),
              propSpec("jumpHeight", 1.1, "how high a held jump goes (m)", 0, 10),
              propSpec("thirdPerson", false, "start in a third-person view (V / pad Back switches)"),
              propSpec("local", 0, "which local player drives it (0 = player 1; split-screen 1..3)", 0, 3),
              tune("accel", 14, "how fast it gets up to speed (1/s)", 1, 60), tune("airAccel", 3, "steering in the air (1/s)", 0, 30),
              tune("waterAccel", 6, "steering in water (1/s)", 0, 30), tune("jumpCutGravity", 2.6, "gravity while rising with jump let go (short hops)", 1, 6),
              tune("fallGravity", 1.35, "gravity while falling (1 = plain physics)", 0.5f, 4), tune("coyoteTime", 0.13, "seconds a jump still works after leaving an edge", 0, 0.5f),
              tune("jumpBuffer", 0.14, "seconds a jump pressed early is remembered", 0, 0.5f), tune("maxFall", 60, "fastest fall (m/s)", 5, 200),
              tune("stepHeight", 0.4, "steps it walks up without jumping (m)", 0, 1.5f), tune("maxSlope", 50, "steepest walkable slope (degrees)", 10, 89),
              tune("height", 1.8, "standing height (m)", 0.5f, 4), tune("radius", 0.35, "body radius (m)", 0.1f, 2),
              tune("eye", 1.62, "eye height when standing (m)", 0.3f, 4), tune("mass", 80, "kg (pushing bodies)", 10, 1000),
              tune("strength", 400, "push force (N)", 0, 5000)};
  registerBehaviour(ch);
  registerCharacterMover("Character");   // predicted online, moved by the server from commands
  registerToolBehaviours();   // tool_behaviours.cpp: TerrainTool, BuildTool (sandbox tools any project can use)
}

}  // namespace kosmos
