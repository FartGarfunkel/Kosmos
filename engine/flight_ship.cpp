// flight_ship.cpp: the Ship component and its flight model (flight.h). The pilot, input, cameras, HUD and commands are
// in flight_pilot.cpp, interiors in flight_realm.cpp.
// The handling is the owner's DokuQuest ship engine (src/sim/ship_flight.cpp engineSpeed / steerTurn / flyAir / flySpace;
// numbers in data/flight/ships.json): there the ship's pose was moved directly; here the same rules say what velocity and
// turn the ship wants each physics step, and its thrusters push a real Jolt body toward them, so ships collide, land on
// their gear, carry people and feel gravity:
//   - speed along the nose eases toward the throttle's (min + throttle x (max - min), boost: its own top) at
//     thrustForce x (1 - v/v*)^falloff; over the top it is braked (overspeedBrake), the brake slows it to the floor
//     (minSpeed: some handlings never hover in the air), a hard turn bleeds speed (turnBrake);
//   - the slide off the nose dies at directionBrake (x5 along the ship's up): the velocity swings onto the nose;
//   - the reticle (mouse) or the stick (pad) asks for a turn: pitch at kTurn x turnStrength, the yaw x 0.4, the roll on its
//     keys; in the air the ship banks into its turns and levels itself (rollAutoTime: the horizon assist);
//   - flight assist on: gravity, drag and lift are held off (velocity hold); off: the thrusters push only when asked,
//     the ship coasts, falls and orbits (Newtonian);
//   - near the ground in the air: a soft layer pushes it up and a hard floor stops it diving in (DokuQuest groundSoft);
//   - landing (hold "down" low and slow, or ship_land): the helper levels it, stops it over the spot and lets it down on
//     its gear (four ground probes as springs) until it stands; lift takes it off again;
//   - the pulse drive (space): held, it charges, then runs far faster, slowing as a planet comes up ahead and dropping
//     out short of it (DokuQuest flySpace);
//   - drag and lift from the planet's air (density falls to nothing at the atmosphere's top) against the air's own
//     motion: the wind (env::windAt) and, in a space frame, the planet's turning; hovering low blows a downwash
//     (env::addWindSource) that grass, dust and cloth feel.
#include <algorithm>

#include "audio.h"
#include "environment.h"
#include "flight.h"
#include "net.h"
#include "physics_components.h"
#include "streaming.h"
#include "voxel_grid.h"

namespace kosmos {

// ---- data ---------------------------------------------------------------------------------------------------------------
static ShipNums g_nums;
static i64 g_numsStamp = -1;

static void readEngine(const json& o, ShipEngine& E) {
  auto f = [&](const char* k, float& v) {
    if (o.contains(k) && o[k].is_number()) v = o[k].get<float>();
  };
  f("thrustForce", E.thrustForce), f("maxSpeed", E.maxSpeed), f("minSpeed", E.minSpeed), f("falloff", E.falloff), f("minSpeedForce", E.minSpeedForce);
  f("boostThrustForce", E.boostThrustForce), f("boostMaxSpeed", E.boostMaxSpeed), f("boostFalloff", E.boostFalloff), f("boostingTurnDamp", E.boostingTurnDamp);
  f("directionBrakeMin", E.directionBrakeMin), f("directionBrake", E.directionBrake), f("reverseBrake", E.reverseBrake), f("overspeedBrake", E.overspeedBrake);
  f("lowSpeedTurnDamper", E.lowSpeedTurnDamper), f("turnBrakeMin", E.turnBrakeMin), f("turnBrakeMax", E.turnBrakeMax), f("turnStrength", E.turnStrength);
  f("rollAmount", E.rollAmount), f("rollForce", E.rollForce), f("rollAutoTime", E.rollAutoTime);
}

const ShipNums& shipNums() {
  std::string path = paths::project().empty() ? std::string() : paths::projectFile("data/flight/ships.json");
  if (path.empty() || !fileExists(path)) path = paths::data("flight/ships.json");
  i64 stamp = (i64)fileMTime(path) ^ (i64)hashString(path);
  if (stamp == g_numsStamp) return g_nums;
  g_numsStamp = stamp;
  json j;
  ShipNums N;
  if (!loadJson(path, j) || !j.is_object()) KWARN("flight: %s missing (built-in ship numbers)", path.c_str());
  else {
    auto f = [](const json& o, const char* k, float& v) {
      if (o.contains(k) && o[k].is_number()) v = o[k].get<float>();
    };
    if (j.contains("steer")) {
      const json& s = j["steer"];
      f(s, "kTurn", N.kTurn), f(s, "turnRudder", N.turnRudder), f(s, "mouseDeadPx", N.mouseDeadPx), f(s, "mouseMaxPx", N.mouseMaxPx);
      f(s, "mouseRadPerPx", N.mouseRadPerPx), f(s, "padDead", N.padDead), f(s, "bankDown", N.bankDown), f(s, "bankUp", N.bankUp);
      f(s, "rudderToRollSpace", N.rudderToRollSpace), f(s, "levelRollMin", N.levelRollMin), f(s, "levelRollMax", N.levelRollMax);
      f(s, "levelPitchMin", N.levelPitchMin), f(s, "levelPitchMax", N.levelPitchMax), f(s, "thrustSmooth", N.thrustSmooth);
      f(s, "thrustDecay", N.thrustDecay), f(s, "linearDamping", N.linearDamping), f(s, "groundSoft", N.groundSoft);
      f(s, "groundSoftForce", N.groundSoftForce), f(s, "groundHard", N.groundHard), f(s, "pitchSoftDown", N.pitchSoftDown);
      f(s, "pitchSoftHeight", N.pitchSoftHeight), f(s, "directionBrakeVertical", N.directionBrakeVertical), f(s, "lift", N.lift);
      f(s, "liftAccel", N.liftAccel);
    }
    if (j.contains("landing")) {
      const json& s = j["landing"];
      f(s, "reach", N.landReach), f(s, "maxSpeed", N.landMaxSpeed), f(s, "maxAngle", N.landMaxAngle), f(s, "press", N.landPress);
      f(s, "helperTurn", N.helperTurn), f(s, "helperRoll", N.helperRoll), f(s, "sinkFast", N.sinkFast), f(s, "sinkSlow", N.sinkSlow);
    }
    if (j.contains("pulse")) {
      const json& s = j["pulse"];
      f(s, "charge", N.pulseCharge), f(s, "spool", N.pulseSpool), f(s, "speedPerMetre", N.pulsePerMetre), f(s, "speedMin", N.pulseMin);
      f(s, "marginPlanet", N.marginPlanet), f(s, "marginStar", N.marginStar), f(s, "exitSpeed", N.pulseExit), f(s, "cooldown", N.pulseCooldown);
      f(s, "alignDeg", N.alignDeg), f(s, "alignRate", N.alignRate);
    }
    if (j.contains("handlings") && j["handlings"].is_object())
      for (auto& [k, v] : j["handlings"].items()) {
        ShipHandling H;
        H.name = k;
        if (v.contains("space")) readEngine(v["space"], H.space);
        if (v.contains("planet")) readEngine(v["planet"], H.planet);
        N.handlings.push_back(H);
      }
    KLOG("flight: %d ship handlings from %s", (int)N.handlings.size(), path.c_str());
  }
  g_nums = N;
  return g_nums;
}

const ShipHandling& shipHandling(const std::string& name) {
  const ShipNums& N = shipNums();
  static ShipHandling def{"corvette", {}, {}};
  for (auto& h : N.handlings)
    if (h.name == name) return h;
  for (auto& h : N.handlings)
    if (h.name == "corvette") return h;
  return N.handlings.empty() ? def : N.handlings[0];
}
std::vector<std::string> shipHandlingNames() {
  std::vector<std::string> v;
  for (auto& h : shipNums().handlings) v.push_back(h.name);
  return v;
}
const char* shipPhaseName(ShipPhase p) {
  static const char* n[] = {"parked", "flying", "landing", "landed", "pulse_charge", "pulse"};
  return n[std::min((int)p, 5)];
}

// ---- small maths --------------------------------------------------------------------------------------------------------
namespace {

constexpr u32 kGround = (1u << (u32)PhysLayer::Static) | (1u << (u32)PhysLayer::Dynamic) | (1u << (u32)PhysLayer::Vehicle);

float smooth01(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3 - 2 * x);
}
ShipEngine mixEngine(const ShipEngine& a, const ShipEngine& b, float t) {   // field by field (t: 0 a .. 1 b)
  ShipEngine r;
  const float* pa = &a.thrustForce;
  const float* pb = &b.thrustForce;
  float* pr = &r.thrustForce;
  constexpr int n = sizeof(ShipEngine) / sizeof(float);
  static_assert(sizeof(ShipEngine) == n * sizeof(float), "ShipEngine is floats only");
  for (int i = 0; i < n; i++) pr[i] = pa[i] + (pb[i] - pa[i]) * t;
  return r;
}
dvec3 flatten(dvec3 v, dvec3 up) { return v - up * glm::dot(v, up); }

// the hull's box in its own space (for the gear, the ground clearance and the camera)
struct HullCache {
  u64 rev = ~0ull;
  vec3 lo{0}, hi{0};
};
std::unordered_map<u32, HullCache> g_hulls;
void hullBox(const Entity& e, const Ship& S, vec3& lo, vec3& hi) {
  if (const Grid* g = e.get<Grid>(); g && g->grid.count() > 0) {
    HullCache& c = g_hulls[e.id];
    if (c.rev != g->grid.revision()) {
      ivec3 a, b;
      g->grid.tightBounds(a, b);
      c.lo = vec3(a) * g->grid.voxel;
      c.hi = vec3(b + 1) * g->grid.voxel;
      c.rev = g->grid.revision();
    }
    lo = c.lo, hi = c.hi;
    return;
  }
  if (const RigidBody* rb = e.get<RigidBody>()) {
    vec3 h = rb->shape == PropShape::Box ? rb->size : vec3(rb->size.x);
    lo = -h, hi = h;
    return;
  }
  lo = -S.size, hi = S.size;
}

}  // namespace

// ---- the body -----------------------------------------------------------------------------------------------------------
BodyId shipBody(const Entity& e) {
  const Ship* S = e.get<Ship>();
  if (!S) return NO_BODY;
  if (const Grid* g = e.get<Grid>(); g && g->body != NO_BODY) return g->body;
  if (const RigidBody* rb = e.get<RigidBody>(); rb && rb->body != NO_BODY) return rb->body;
  return S->body != NO_BODY && S->gen == physics().generation() ? S->body : NO_BODY;
}

bool shipFlownHere(const Entity& e) {
  NetRole r = net::role();
  if (r == NetRole::Off) return true;
  const NetObject* no = e.get<NetObject>();
  int owner = no ? no->owner : 0;
  if (r != NetRole::Client) return owner == 0;   // the server: unless a client's pilot has it
  return owner != 0 && engine().simulates && engine().simulates(e);
}

void Ship::onRemove(Scene&) {
  if (body != NO_BODY && gen == physics().generation() && physics().ready()) physics().remove(body);
  body = NO_BODY;
}
void Ship::onEdited(Scene& s, const Field& f) {
  if (f.name == "size" || f.name == "mass") onRemove(s);   // its own hull: rebuilt with the new size
}

static void boxDraw(const WorldXf& xf, FrameScene& fs, u64 id, vec3 c, quat r, vec3 half, vec4 tint) {
  MeshDraw m;
  m.mesh = renderer().unitBox();
  m.pos = xf.toWorld(dvec3(c));
  m.rot = glm::normalize(xf.rot * dquat(r));
  m.scale = half;
  m.tint = tint;
  m.entity = id;
  fs.meshes.push_back(m);
}
void Ship::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  if (!entity) return;
  u64 id = entity->id;
  const quat I(1, 0, 0, 0);
  bool own = !entity->get<Grid>() && !entity->get<RigidBody>();
  vec4 paint(color, 1), dark(0.1f, 0.1f, 0.12f, 1), glass(0.12f, 0.16f, 0.22f, 1);
  if (own) {   // its own hull: a simple fuselage, canopy and wings
    boxDraw(xf, fs, id, vec3(0), I, size * vec3(0.5f, 1, 1), paint);
    boxDraw(xf, fs, id, vec3(0, size.y * 0.7f, -size.z * 0.45f), I, vec3(size.x * 0.32f, size.y * 0.45f, size.z * 0.3f), glass);
    boxDraw(xf, fs, id, vec3(0, -size.y * 0.2f, size.z * 0.15f), I, vec3(size.x, size.y * 0.12f, size.z * 0.35f), paint);
    boxDraw(xf, fs, id, vec3(0, 0, size.z * 1.02f), I, vec3(size.x * 0.35f, size.y * 0.5f, 0.05f), vec4(0.3f + thr * 0.5f, 0.5f + thr * 0.3f, 1, 1));
  }
  if (gearOut > 0.02f) {   // the gear legs
    vec3 lo, hi;
    hullBox(*entity, *this, lo, hi);
    float len = gear * gearOut;
    vec3 mid = gearAuto ? vec3((lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f) : gearAt;
    for (int i = 0; i < 4; i++) {
      vec3 foot = mid + vec3((i & 1) ? gearSpread.x : -gearSpread.x, 0, (i & 2) ? gearSpread.z : -gearSpread.z);
      boxDraw(xf, fs, id, foot - vec3(0, len * 0.5f, 0), I, vec3(0.07f, len * 0.5f, 0.07f), dark);
      boxDraw(xf, fs, id, foot - vec3(0, len, 0), I, vec3(0.22f, 0.05f, 0.22f), dark);
    }
  }
}

// ---- the flight model ---------------------------------------------------------------------------------------------------
namespace {

struct Air {
  float density = 0;     // kg/m^3
  float near = 0;        // 0 space .. 1 low over a planet (the planet engine, the horizon assist)
  dvec3 vel{0};          // the air's motion (frame space)
  dvec3 up{0, 1, 0};     // the horizon's up (from gravity; else the ship's)
  double alt = 1e9;      // over the body's radius
  u32 body = 0;
};

Air airAt(Scene& sc, u32 frame, dvec3 com, dvec3 g, dvec3 shipUp) {
  Air a;
  double gl = glm::length(g);
  a.up = gl > 0.05 ? -g / gl : shipUp;
  a.body = frames::bodyOf(sc, frame);
  Entity* be = sc.get(a.body);
  Body* b = be ? be->get<Body>() : nullptr;
  if (!b) return a;
  a.alt = glm::length(com) - b->radius;
  const Atmosphere* atm = be->get<Atmosphere>();
  double top = atm ? std::max(600.0, (double)atm->height) : 600.0;
  if (be->get<Terrain>()) a.near = smooth01((float)((top - a.alt) / (top * 0.5)));
  if (atm && atm->height > 1) {
    float f = std::clamp(1.0f - (float)(a.alt / atm->height), 0.0f, 1.0f);
    a.density = 1.225f * atm->density * f * f;
  }
  if (a.density > 0) {   // the air moves: the wind, and in a space frame the planet turning under it
    FrameMotion M = frames::motion(sc, frame);
    a.vel = glm::inverse(M.rot) * env::windAt(M.toWorld(com));
    if (frames::kind(sc, frame) == FrameKind::Space) a.vel += glm::cross(glm::inverse(M.rot) * frames::motion(sc, a.body).spin, com);
  }
  return a;
}

// DokuQuest engineSpeed: the speed along the nose after one step (S.speed, S.throttle its state)
void engineSpeed(const ShipNums& N, const ShipEngine& E, Ship& S, const ShipInput& in, float turnFrac, bool floorOff, float dt) {
  float want = std::clamp(in.thrust, 0.0f, 1.0f);
  if (want > S.throttle) S.throttle += (want - S.throttle) * std::min(1.0f, dt / std::max(0.02f, N.thrustSmooth));
  else S.throttle += (want - S.throttle) * std::min(1.0f, dt * N.thrustDecay);
  bool braking = in.brake > 0.05f, boosting = in.boost && !braking;
  float floor = floorOff ? 0.0f : E.minSpeed;
  float vstar = boosting ? E.boostMaxSpeed : floor + S.throttle * (E.maxSpeed - floor);
  float thr = 0, retro = 0;
  if (S.speed < vstar - 1e-3f && (boosting || S.throttle > 0.01f)) {
    float k = std::pow(std::clamp(1.0f - S.speed / std::max(1e-3f, vstar), 0.0f, 1.0f), boosting ? E.boostFalloff : E.falloff);
    float a = (boosting ? E.boostThrustForce : E.thrustForce) * k;
    S.speed = std::min(vstar, S.speed + a * dt);
    thr = boosting ? 1.0f + k : S.throttle * std::max(0.3f, k);
  }
  float top = boosting ? E.boostMaxSpeed : E.maxSpeed;
  if (S.speed > top + 1e-3f) S.speed = top + (S.speed - top) * std::exp(-E.overspeedBrake * dt), retro = std::max(retro, 0.3f);
  if (braking) {
    if (S.speed > floor) S.speed = std::max(floor, S.speed - E.thrustForce * (1 + 2 * E.reverseBrake) * std::min(1.0f, in.brake) * dt);
    retro = std::min(1.0f, in.brake);
  }
  if (boosting) thr = std::max(thr, 1.4f);
  else if (S.throttle > 0.01f) thr = std::max(thr, S.throttle * 0.7f);
  if (!braking && S.speed < floor) S.speed = std::min(floor, S.speed + E.minSpeedForce * dt), thr = std::max(thr, 0.3f);
  if (!braking && thr <= 0 && S.speed > floor) S.speed = std::max(floor, S.speed - S.speed * N.linearDamping * dt);
  if (turnFrac > 0.05f) {
    float tb = E.turnBrakeMin + (E.turnBrakeMax - E.turnBrakeMin) * std::clamp(turnFrac, 0.0f, 1.0f);
    S.speed -= S.speed * std::clamp(turnFrac, 0.0f, 1.0f) * tb * 0.05f * dt;
  }
  S.speed = std::max(0.0f, S.speed);
  S.thr += (thr - S.thr) * std::min(1.0f, dt * 8);
  S.retro += (retro - S.retro) * std::min(1.0f, dt * 8);
}

// the gear: four feet under the hull's bottom as spring-dampers on what they touch (the hovercraft's stabilisers,
// Torque3D HoverVehicle); returns how many touch
int gearForces(Ship& S, const Entity& e, BodyId b, dvec3 pos, dquat q, dvec3 com, vec3 v, vec3 w, float m, double gl, float h) {
  if (S.gearOut < 0.3f) return 0;
  Physics& P = physics();
  vec3 lo, hi;
  hullBox(e, S, lo, hi);
  dvec3 up = q * dvec3(0, 1, 0);
  float len = std::max(0.2f, S.gear * S.gearOut);
  // stiff enough to hold the ship a third of the way down, damped near critical
  float K = m * (float)std::max(gl, 1.0) / std::min(0.35f * len, 0.25f) / 4, c = 1.6f * std::sqrt(K * m / 4);
  dvec3 mid = S.gearAuto ? dvec3((lo.x + hi.x) * 0.5, lo.y, (lo.z + hi.z) * 0.5) : dvec3(S.gearAt);
  int touching = 0;
  QueryFilter f;
  f.layers = kGround;
  f.ignore = b;
  for (int i = 0; i < 4; i++) {
    dvec3 local = mid + dvec3((i & 1) ? S.gearSpread.x : -S.gearSpread.x, 0.3, (i & 2) ? S.gearSpread.z : -S.gearSpread.z);
    dvec3 top = pos + q * local;
    RayHit hit;
    if (!P.raycast(top, vec3(-up), len + 0.3, hit, f)) continue;
    double comp = len + 0.3 - hit.dist;   // how far the leg is pushed in
    if (comp <= 0) continue;
    touching++;
    vec3 r = vec3(top - com);
    float vp = glm::dot(v + glm::cross(w, r), vec3(up));
    float force = K * (float)comp - c * vp;
    if (force > 0) P.addForceAt(b, vec3(up) * force, top);
    // the feet grip: what slides along the ground is held back
    vec3 slide = v + glm::cross(w, r);
    slide -= vec3(up) * glm::dot(slide, vec3(up));
    P.addForceAt(b, -slide * (m * 0.25f * 4.0f / 4.0f), hit.pos);
  }
  (void)h;
  return touching;
}

// one physics step of one ship
void shipStep(Scene& sc, Entity& e, Ship& S, BodyId b, float h) {
  const ShipNums& N = shipNums();
  Physics& P = physics();
  dvec3 pos, com;
  dquat q;
  if (!P.transform(b, pos, q)) return;
  com = P.centerOfMass(b);
  vec3 v = P.velocity(b), w = P.angularVelocity(b);
  float m = P.mass(b);
  if (m <= 0) return;
  S.accel = (v - S.lastVel) / h;
  S.lastVel = v;
  dvec3 fwd = q * dvec3(0, 0, -1), up = q * dvec3(0, 1, 0), right = q * dvec3(1, 0, 0);
  dvec3 g = P.gravityAt(com);
  double gl = glm::length(g);
  Air air = airAt(sc, e.parent, com, g, up);
  S.airDensity = air.density;
  S.altitude = (float)std::min(air.alt, 1e7);
  const ShipHandling& H = shipHandling(S.handling);
  ShipEngine E = mixEngine(H.space, H.planet, air.near);
  ShipInput in = S.in;
  bool piloted = S.pilot != 0 || S.autopilot;
  if (!piloted) in = ShipInput{}, in.assist = true;
  // the ground under it (along the horizon's down), clear of the hull
  vec3 lo, hi;
  hullBox(e, S, lo, hi);
  dvec3 comL = glm::inverse(q) * (com - pos);
  double belly = comL.y - lo.y;   // the centre of mass over the hull's bottom
  QueryFilter gf;
  gf.layers = kGround;
  gf.ignore = b;
  RayHit gh;
  double hGround = P.raycast(com, vec3(-air.up), 400, gh, gf) ? gh.dist - belly : 1e9;
  S.ground = (float)std::clamp(hGround, 0.0, 1e9);
  S.groundAt = hGround < 400 ? gh.pos : com - air.up * std::min(hGround, 400.0);
  // gear: out while landing, landed or parked low; in when flying clear
  bool gearWanted = S.phase == ShipPhase::Landing || S.phase == ShipPhase::Landed || (S.phase == ShipPhase::Parked && hGround < 30) ||
                    (S.phase == ShipPhase::Flying && hGround < S.gear + 2 && glm::length(v) < 8);
  S.gearOut = std::clamp(S.gearOut + (gearWanted ? h : -h) * 1.2f, 0.0f, 1.0f);
  S.gearDown = gearForces(S, e, b, pos, q, com, v, w, m, gl, h);
  float speedNow = glm::length(v);

  // ---- the phase ----
  if (!piloted && S.phase != ShipPhase::Landed && S.phase != ShipPhase::Parked) S.phase = ShipPhase::Parked;
  if (S.phase == ShipPhase::Parked && piloted) S.phase = S.gearDown >= 3 ? ShipPhase::Landed : ShipPhase::Flying;
  if (S.phase == ShipPhase::Landed) {
    if (in.lift > 0.5f || in.thrust > 0.5f) {   // lift off
      S.phase = ShipPhase::Flying;
      S.speed = 0;
    }
  }
  if (S.phase == ShipPhase::Flying || S.phase == ShipPhase::PulseCharge) {
    // landing: asked (held down low, or the land key), close, slow and level enough
    S.landHold = in.land ? S.landHold + h : 0.0f;
    if (S.landHold >= N.landPress && air.near > 0) {
      double pitchDeg = glm::degrees(std::asin(std::clamp(glm::dot(fwd, air.up), -1.0, 1.0)));
      double rollDeg = glm::degrees(std::atan2(-glm::dot(right, air.up), glm::dot(up, air.up)));
      std::string why;
      if (hGround > N.landReach) why = "Too high to land: come lower";
      else if (speedNow > N.landMaxSpeed) why = "Too fast to land: slow down first";
      else if (std::abs(pitchDeg) > N.landMaxAngle || std::abs(rollDeg) > N.landMaxAngle) why = "Level out to land";
      else if (gh.body != NO_BODY && glm::dot(dvec3(gh.normal), air.up) < std::cos(glm::radians(30.0))) why = "Too steep to land here";
      if (why.empty()) {
        S.phase = ShipPhase::Landing;
        S.speed = 0;
        S.say = "Landing";
      } else if (S.say != why) S.say = why;
      S.sayT = sc.time;
    }
  }
  if (S.phase == ShipPhase::Landing && (in.lift > 0.5f || in.thrust > 0.5f)) {
    S.phase = ShipPhase::Flying;
    S.say = "Landing called off";
    S.sayT = sc.time;
  }
  if (S.phase == ShipPhase::Landing && S.gearDown >= 3 && speedNow < 1.0f) {
    S.phase = ShipPhase::Landed;
    S.say = "Landed";
    S.sayT = sc.time;
  }
  // the pulse drive (space only): held, it charges; then it runs until a body comes up or the brake
  bool space = air.near < 0.01f && air.density <= 0;
  if (S.phase == ShipPhase::Flying && in.pulse && space && S.pulseCharge > -1) {
    S.phase = ShipPhase::PulseCharge;
    S.pulseCharge = 0;
  }
  if (S.phase == ShipPhase::PulseCharge) {
    if (!in.pulse || !space) S.phase = ShipPhase::Flying, S.pulseCharge = 0;
    else if ((S.pulseCharge += h) >= N.pulseCharge) {
      S.phase = ShipPhase::Pulse;
      S.pulseSpeedNow = std::max(glm::dot(v, vec3(fwd)), 0.0f);
      S.say = "Pulse";
      S.sayT = sc.time;
    }
  }
  if (S.pulseCharge < 0) S.pulseCharge = std::min(0.0f, S.pulseCharge + h);   // (cooling down)

  // ---- the turn it wants (ship space: pitch x, yaw y, roll z) ----
  vec2 st = in.stick;
  float boostK = in.boost ? 1.0f / (1.0f + E.boostingTurnDamp * std::max(0.0f, S.speed) / 100.0f) : 1.0f;
  float slow = S.phase == ShipPhase::Pulse ? 0.35f : 1.0f;
  float k = N.kTurn * E.turnStrength * slow * boostK;
  float maxP = k, maxY = k * N.turnRudder, maxR = E.rollAmount * slow;
  vec3 want(st.y * maxP, -st.x * maxY, -std::clamp(in.roll, -1.0f, 1.0f) * maxR);
  // the horizon assist: in the air, let go of roll and it banks into the turn and levels out; in space near a planet
  // it rights itself when it is nearly upright (DokuQuest levelRoll band)
  double pitchA = std::asin(std::clamp(glm::dot(fwd, air.up), -1.0, 1.0));
  double rollA = std::atan2(-glm::dot(right, air.up), glm::dot(up, air.up));   // > 0: banked right
  bool level = gl > 0.05 && in.assist;
  if (level && std::abs(in.roll) <= 0.05f) {
    if (air.near > 0.01f) {
      double most = glm::radians(pitchA > glm::radians(10.0) ? N.bankUp : N.bankDown);
      double wantRoll = st.x * most * std::min(1.0, S.speed / 12.0);
      want.z = (float)(-(wantRoll - rollA) * 2.0 / std::max(0.05f, E.rollAutoTime)) * air.near + want.z * (1 - air.near);
    } else {
      double ar = std::abs(glm::degrees(rollA)), ap = glm::degrees(pitchA);
      if (ar >= N.levelRollMin && ar <= N.levelRollMax && ap >= N.levelPitchMin && ap <= N.levelPitchMax)
        want.z = (float)(rollA / std::max(0.1f, E.rollAutoTime));
      want.z += st.x * E.rollAmount * N.rudderToRollSpace * -1.0f;
    }
  }
  if (S.phase == ShipPhase::Landing || S.phase == ShipPhase::Landed) {   // the landing helper: level (nose over 0.4 s, roll over 1.5 s)
    want.x = (float)(-pitchA / std::max(0.05f, N.helperTurn));
    want.z = (float)(rollA / std::max(0.05f, N.helperRoll));
    want.y = S.phase == ShipPhase::Landed ? 0.0f : want.y * 0.3f;
  }
  if (S.phase == ShipPhase::Flying && air.near > 0 && hGround < N.pitchSoftHeight && pitchA < -glm::radians(N.pitchSoftDown))
    want.x = std::max(want.x, 1.2f);   // the nose held up near the ground
  // ease toward it at a quarter second's worth (DokuQuest steerTurn), as a torque on the body
  vec3 wl = vec3(glm::inverse(q) * dvec3(w));
  vec3 acc(std::max(0.2f, maxP) / 0.25f, std::max(0.2f, maxY) / 0.25f, std::max(0.2f, std::max(maxR, std::abs(want.z))) / 0.25f * std::max(0.5f, E.rollForce));
  if (S.phase == ShipPhase::Landed && S.gearDown >= 3) acc *= 0.0f;   // standing: the gear holds it
  vec3 alpha = glm::clamp((want - wl) / h, -acc, acc);
  S.w = want;
  S.rcs = vec3(maxP > 1e-3f ? wl.x / maxP : 0.0f, maxY > 1e-3f ? wl.y / maxY : 0.0f, maxR > 1e-3f ? std::clamp(wl.z / maxR, -1.0f, 1.0f) : 0.0f);
  if (glm::length(acc) > 0) P.addTorque(b, P.inertiaTimes(b, vec3(q * dvec3(alpha))));

  // ---- aerodynamics: drag against the air, lift off the wings (felt in both modes; the assist holds them off) ----
  dvec3 vRel = dvec3(v) - air.vel;
  dvec3 Faero(0);
  if (air.density > 0) {
    double vr = glm::length(vRel);
    Faero -= vRel * (0.5 * air.density * S.dragArea * (m / 1000.0) * vr);
    double along = std::max(0.0, glm::dot(vRel, fwd));
    Faero += up * (S.lift * (m / 1000.0) * (air.density / 1.225) * along * along * std::max(0.0, glm::dot(glm::normalize(vRel + fwd * 1e-3), fwd)));
  }

  // ---- the velocity it wants ----
  dvec3 F = Faero;
  dvec3 V = dvec3(v);
  dvec3 vDes = V;
  bool servo = true;
  float turnFrac = std::max(std::abs(S.rcs.x), std::abs(S.rcs.y));
  if (S.phase == ShipPhase::Landed || S.phase == ShipPhase::Parked) {
    servo = false;   // standing on its gear (or parked: engines off)
    S.speed = 0;
    S.thr += (0.0f - S.thr) * std::min(1.0f, h * 4);
    if (S.phase == ShipPhase::Parked && hGround > 30 && in.assist) {   // left in the air: it holds where it is
      servo = true;
      vDes = dvec3(0);
    }
  } else if (S.phase == ShipPhase::Landing) {
    // over the spot: the way along the ground dies; down at a pace that slows near the ground
    dvec3 horiz = flatten(V, air.up);
    double sink = std::clamp(hGround * 0.5, (double)N.sinkSlow, (double)N.sinkFast);
    if (S.gearDown > 0) sink = N.sinkSlow * 0.5;
    // the ground under it must be in (its baked chunks and colliders: streaming.h) before it comes down onto it
    if (hGround < 40 && S.groundWait < 8 && !streaming::ready(e.parent, S.groundAt, 14)) {
      sink = 0;
      S.groundWait += h;
      S.say = "Landing: waiting for the ground";
      S.sayT = sc.time;
    } else if (S.gearDown > 0) S.groundWait = 0;
    vDes = horiz * std::exp(-1.5 * h) - air.up * sink;
    S.thr += (0.15f - S.thr) * std::min(1.0f, h * 4);
  } else if (S.phase == ShipPhase::Pulse) {
    // far faster than the engines, slowing as something comes up ahead (its margin short of its face)
    double clear = 1e18;
    WorldXf fw = sc.world(e.parent);
    dvec3 wpos = fw.toWorld(com), wfwd = fw.rot * fwd;
    bool stop = in.brake > 0.5f;
    dvec3 bestTo(0);
    double bestAng = glm::radians((double)N.alignDeg);
    for (auto& [id, be] : sc.entities()) {
      Body* bb = be->get<Body>();
      if (!bb) continue;
      dvec3 to = sc.world(be.get()).pos - wpos;
      double d = glm::length(to), along = glm::dot(wfwd, to);
      double margin = bb->kind == BodyKind::Star ? N.marginStar : N.marginPlanet;
      if (d < 1) continue;
      if (along > 0) {
        double miss = std::sqrt(std::max(0.0, d * d - along * along));
        if (miss < bb->radius + margin * 1.5) clear = std::min(clear, d - bb->radius - margin);
        double ang = std::acos(std::clamp(along / d, -1.0, 1.0));
        if (ang < bestAng) bestAng = ang, bestTo = to / d;
      }
    }
    if (glm::length(bestTo) > 0.5) {   // a body near the nose draws the course in
      dvec3 axis = glm::cross(wfwd, bestTo);
      if (glm::length(axis) > 1e-9) P.addTorque(b, P.inertiaTimes(b, vec3(glm::inverse(fw.rot) * (glm::normalize(axis) * (double)N.alignRate * 2.0))));
    }
    double target = std::clamp(clear * N.pulsePerMetre, (double)N.pulseMin, (double)S.pulseSpeed);
    S.pulseSpeedNow += (float)(target - S.pulseSpeedNow) * std::min(1.0f, h / std::max(0.02f, N.pulseSpool));
    if (clear < S.pulseSpeedNow * 1.5 || stop) {   // out of the drive
      S.phase = ShipPhase::Flying;
      S.speed = std::min(S.pulseSpeedNow, N.pulseExit);
      S.pulseCharge = -N.pulseCooldown;
      S.say = stop ? "Pulse stopped" : "Pulse: arrived";
      S.sayT = sc.time;
      vDes = fwd * (double)S.speed;
    } else vDes = fwd * (double)S.pulseSpeedNow;
    S.thr = 2;
  } else if (in.assist) {
    // DokuQuest's engine: the speed along the nose; the slide off it dies away
    S.speed = (float)std::max(0.0, glm::dot(V, fwd));
    bool landingLow = in.land;
    engineSpeed(N, E, S, in, turnFrac, landingLow || air.near < 0.5f, h);
    // the vertical thrusters' axis: the horizon's up in the air, the ship's own up in space
    dvec3 U = air.near > 0.5f ? air.up : up;
    dvec3 lat = V - fwd * glm::dot(V, fwd);
    double vU = glm::dot(lat, U);
    lat -= U * vU;
    // the slide off the nose dies at directionBrake (x5 along the ship's up)
    double db = std::max(E.directionBrakeMin, E.directionBrake);
    double vUp = glm::dot(lat, up);
    lat = (lat - up * vUp) * std::exp(-db * h) + up * vUp * std::exp(-db * (double)N.directionBrakeVertical * h);
    // up and down: toward what the stick asks at liftAccel; let go, the climb or sink dies away
    double wantU = in.lift * N.lift * (air.near > 0.5f ? 1.0 : 2.0);
    double nu = std::abs(in.lift) > 0.05f ? vU + std::clamp(wantU - vU, -(double)N.liftAccel * h, (double)N.liftAccel * h)
                                          : vU * std::exp(-db * (double)N.directionBrakeVertical * h);
    vDes = fwd * (double)S.speed + lat + U * nu;
    // near the ground in the air: a soft layer pushes it up, a hard floor stops it going in
    if (air.near > 0.5f && !landingLow && hGround < N.groundSoft) {
      double kk = std::sin(PI * 0.5 * std::clamp(1.0 - hGround / N.groundSoft, 0.0, 1.0));
      vDes += air.up * (N.groundSoftForce * 0.25 * kk);
      if (hGround < N.groundHard && glm::dot(vDes, air.up) < 0) vDes = flatten(vDes, air.up);
    }
  } else {
    // flight assist off: Newtonian. The main drive and retros push along the nose, the vertical thrusters along its
    // up; nothing holds gravity off and nothing stops the drift
    servo = false;
    bool boosting = in.boost && in.brake < 0.05f;
    float want = std::clamp(in.thrust, 0.0f, 1.0f);
    S.throttle += (want - S.throttle) * std::min(1.0f, h / std::max(0.02f, N.thrustSmooth));
    F += fwd * (double)(m * ((boosting ? E.boostThrustForce : E.thrustForce) * (boosting ? 1.0f : S.throttle) - E.thrustForce * (1 + 2 * E.reverseBrake) * in.brake));
    F += up * (double)(m * in.lift * N.liftAccel);
    S.speed = (float)glm::dot(V, fwd);
    S.thr = boosting ? 1.5f : S.throttle;
    S.retro = in.brake;
  }
  if (servo) {
    // the thrusters give what gets it from here to vDes in this step, holding off gravity and the air (capped:
    // a ship can't stop on the spot)
    dvec3 a = (vDes - V) / (double)h - g - Faero / (double)m;
    double cap = S.phase == ShipPhase::Pulse ? 5000.0 : 400.0;
    if (glm::length(a) > cap) a = glm::normalize(a) * cap;
    F = Faero + a * (double)m;
  }
  P.addForce(b, vec3(F));

  // a downwash under it when it hovers low: the grass, dust and cloth feel it (env sources fade by themselves)
  if (S.phase != ShipPhase::Parked && S.phase != ShipPhase::Landed && air.density > 0.05f && hGround < 25 && speedNow < 20 && gh.body != NO_BODY) {
    static std::unordered_map<u32, double> last;
    double& t = last[e.id];
    if (sc.time - t > 0.2 || sc.time < t) {
      t = sc.time;
      WorldXf fw = sc.world(e.parent);
      float r = std::max(4.0f, glm::length(vec2(hi.x - lo.x, hi.z - lo.z)) * 0.8f);
      env::addWindSource(fw.toWorld(gh.pos), r, (float)(12.0 * std::clamp(1.0 - hGround / 25.0, 0.2, 1.0)), 0.5f);
    }
  }
}

int g_hook = 0;
u32 g_hookGen = 0;

// a ship without a Grid or RigidBody makes its own box hull
void syncOwnBody(Scene& s, Entity& e, Ship& S) {
  Physics& P = physics();
  if (e.get<Grid>() || e.get<RigidBody>()) return;
  u32 gen = P.generation();
  if (S.gen != gen) S.body = NO_BODY, S.gen = gen;
  if (S.body != NO_BODY && !P.exists(S.body)) S.body = NO_BODY;
  if (S.body == NO_BODY) {
    if (!s.playing || !e.enabled || e.parent != s.activeFrame) return;
    BodyDesc d;
    vec3 hs = glm::max(S.size, vec3(0.2f));
    d.shape = makeBoxShape(hs);
    d.pos = e.pos;
    d.rot = e.rot;
    d.motion = Motion::Dynamic;
    float mass = S.mass > 0 ? S.mass : 8 * hs.x * hs.y * hs.z * 120;   // (a light hull: ~120 kg per cubic metre of box)
    d.density = mass / (8 * hs.x * hs.y * hs.z);
    d.friction = 0.5f;
    d.restitution = 0.05f;
    d.layer = PhysLayer::Vehicle;
    d.user = e.id;
    S.body = P.add(d);
  }
}

}  // namespace

// the deployable ramp: out while it stands on its gear (down to the ground under it), in when it flies
struct RampRt {
  std::vector<ivec3> cells;
  bool out = false;
};
std::unordered_map<u32, RampRt> g_ramps;
void rampUpdate(Scene& s, Entity& e, Ship& S) {
  Grid* g = e.get<Grid>();
  if (!S.ramp || !g || !shipFlownHere(e)) return;
  RampRt& R = g_ramps[e.id];
  bool standing = (S.phase == ShipPhase::Landed || S.phase == ShipPhase::Parked) && S.gearDown >= 3;
  BodyId b = shipBody(e);
  if (standing && !R.out && b != NO_BODY && glm::length(physics().velocity(b)) < 0.5f) {
    Physics& P = physics();
    float v = g->grid.voxel;
    ivec3 f = ivec3(glm::round(S.rampFrom));
    int width = std::max(1, (int)S.rampWidth);
    int metal = std::max(1, materials().find("dark_metal"));
    dvec3 up = e.rot * dvec3(0, 1, 0);
    QueryFilter qf;
    qf.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic);
    qf.ignore = b;
    for (int st = 0; st < (int)S.rampMax; st++) {
      ivec3 c = f + ivec3(0, -st, 2 * st);
      for (int x = 0; x < width; x++)
        for (int dz = 0; dz < 2; dz++)
          if (!g->grid.get(c + ivec3(x, 0, dz))) g->grid.set(c + ivec3(x, 0, dz), (u8)metal), R.cells.push_back(c + ivec3(x, 0, dz));
      // the ground at the next step's place: close under this step's top, the ramp has arrived
      dvec3 top = e.pos + e.rot * (dvec3(f.x + width * 0.5, c.y + 1, c.z + 2.5) * (double)v);
      RayHit h;
      if (P.raycast(top + up * 0.5, vec3(-up), 0.5 + v * 1.5, h, qf)) break;
    }
    R.out = true;
    KLOG("ship: %s's ramp out (%d voxels)", e.name.c_str(), (int)R.cells.size());
  } else if (!standing && R.out && (S.phase == ShipPhase::Flying || S.phase == ShipPhase::Landing) && S.gearDown == 0) {
    for (ivec3 c : R.cells) g->grid.set(c, 0);
    R.cells.clear();
    R.out = false;
    KLOG("ship: %s's ramp stowed", e.name.c_str());
  }
  (void)s;
}

// after the physics step: bodies, the force hook (re-made after a physics restart), entity poses
void flightShipsAfterStep(Scene& s, double dt) {
  Physics& P = physics();
  if (!P.ready()) return;
  if (g_hookGen != P.generation() || !g_hook) {
    if (g_hook) P.removeStepHook(g_hook);
    g_hook = P.addStepHook([](float h) {
      Scene& sc = engine().scene;
      if (!sc.playing) return;
      std::vector<u32> ids;
      for (auto& [id, e] : sc.entities())
        if (e->get<Ship>()) ids.push_back(id);
      std::sort(ids.begin(), ids.end());
      for (u32 id : ids) {
        Entity* e = sc.get(id);
        Ship* S = e ? e->get<Ship>() : nullptr;
        BodyId b = S ? shipBody(*e) : NO_BODY;
        if (b == NO_BODY || !e->enabled) continue;
        if (shipFlownHere(*e)) shipStep(sc, *e, *S, b, h);
        else {   // flown on another machine: the hull follows the replicated pose (pushing what it meets)
          static std::unordered_map<u32, std::pair<dvec3, double>> last;
          auto& [lp, lt] = last[id];
          vec3 v = sc.time > lt && glm::distance(lp, e->pos) < 500 ? vec3((e->pos - lp) / std::max(1e-3, sc.time - lt)) : vec3(0);
          if (sc.time > lt) lp = e->pos, lt = sc.time;
          physics().setTransform(b, e->pos, e->rot, true);
          physics().setVelocity(b, v);
          physics().setAngularVelocity(b, vec3(0));
        }
      }
    });
    g_hookGen = P.generation();
  }
  for (auto& [id, e] : s.entities()) {
    Ship* S = e->get<Ship>();
    if (!S) continue;
    syncOwnBody(s, *e, *S);
    rampUpdate(s, *e, *S);
    if (BodyId hull = shipBody(*e); hull != NO_BODY && P.maxSpeed(hull) < S->pulseSpeed * 1.5f) P.setMaxSpeed(hull, S->pulseSpeed * 1.5f + 1000);   // (Jolt's default 500)
    BodyId b = S->body != NO_BODY && S->gen == P.generation() ? S->body : NO_BODY;
    if (b == NO_BODY) continue;
    if (shipFlownHere(*e)) P.drawTransform(b, e->pos, e->rot), applyDrawOffset(*e, dt);
  }
  // sounds (audio v2): the drive as a turbine, its roar boosting and pulsing, the attitude jets' puffs
  if (dt > 0)
    for (auto& [id, e] : s.entities()) {
      Ship* S = e->get<Ship>();
      if (!S || !e->enabled || (S->phase == ShipPhase::Parked && S->thr < 0.02f) || S->phase == ShipPhase::Landed) continue;
      PlayParams p;
      p.spatial = true;
      p.entity = id;
      p.minDistance = 4;
      p.maxDistance = 300;
      p.reverb = 0.1f;
      float size = std::clamp(std::sqrt(std::max(1.0f, shipBody(*e) != NO_BODY ? P.mass(shipBody(*e)) : 9000.0f) / 9000.0f), 0.6f, 3.0f);
      EngineSound es;
      es.kind = 3;   // a turbine: the ship's drive
      es.rpm = 2500 + 9000 * std::clamp(S->thr, 0.0f, 1.2f);
      es.load = std::clamp(S->thr, 0.0f, 1.0f);
      es.throttle = S->throttle;
      es.size = size;
      PlayParams pe = p;
      pe.volume = 0.55f;
      audio::engineSound(strf("ship%u", id), es, pe);
      float roar = std::max(S->thr - 0.9f, 0.0f) + S->retro * 0.4f + (S->phase == ShipPhase::Landing ? 0.35f : 0.0f) +
                   std::max({std::abs(S->rcs.x), std::abs(S->rcs.y), std::abs(S->rcs.z)}) * 0.15f;
      if (roar > 0.03f) {
        PlayParams pt = p;
        pt.volume = 0.7f;
        audio::thrusterSound(strf("ship%u", id), std::clamp(roar, 0.0f, 1.2f), size, pt);
      }
    }
  // terrain colliders round ships in a planet's frame: under them and ahead of them
  for (auto& [id, e] : s.entities()) {
    if (!e->get<Ship>() || e->parent != s.activeFrame || frames::kind(s, s.activeFrame) != FrameKind::Planet) continue;
    BodyId b = shipBody(*e);
    vec3 v = b != NO_BODY ? P.velocity(b) : vec3(0);
    s.physicsViewers.push_back({s.activeFrame, e->pos});
    Ship* S = e->get<Ship>();
    vec3 lo, hi;
    hullBox(*e, *S, lo, hi);
    dvec3 up = glm::length(e->pos) > 1 ? glm::normalize(e->pos) : dvec3(0, 1, 0);
    s.physicsViewers.push_back({s.activeFrame, e->pos - up * (double)(S->gear + 6)});   // (the gear's ground)
    if (S->ground < 400) s.physicsViewers.push_back({s.activeFrame, S->groundAt});         // (where it will land)
    for (double t : {0.25, 0.5, 1.0})
      if (glm::length(v) * t > 8) s.physicsViewers.push_back({s.activeFrame, e->pos + dvec3(v) * t});
    for (int i = 0; i < 4; i++) {   // the hull's corners (a long ship is wider than the 14 m collider reach)
      dvec3 c((i & 1) ? hi.x : lo.x, lo.y, (i & 2) ? hi.z : lo.z);
      s.physicsViewers.push_back({s.activeFrame, e->pos + e->rot * c});
    }
  }
}

void registerShipComponent() {
  ComponentType t{"Ship", "Physics",
                  "A ship: thrusters with DokuQuest's handlings, reticle/pad steering, flight assist, landing helper, pulse drive; "
                  "a pilot seat; optional walkable interior (its own physics world). Put it on a dynamic Grid hull, a RigidBody, or alone (its own box).",
                  {}, [] { return std::make_unique<Ship>(); }};
  t.fields = {
      KFIELD(Ship, handling, FieldType::String, 0, 0, "fighter light heavy heavyHover corvette hover (data/flight/ships.json)"),
      KFIELD(Ship, size, FieldType::Vec3, 0.2f, 40, "its own box hull's half extents (no Grid/RigidBody)"),
      KFIELD(Ship, mass, FieldType::Float, 0, 1e6f, "kg, its own hull (0: from the size)"),
      inGroup(KFIELD(Ship, seat, FieldType::Vec3, 0, 0, "the pilot's seat (ship space, -Z is the nose)"), "Cockpit"),
      inGroup(KFIELD(Ship, eye, FieldType::Vec3, 0, 0, "the cockpit camera"), "Cockpit"),
      inGroup(KFIELD(Ship, exitPos, FieldType::Vec3, 0, 0, "where the pilot stands up (0: beside the seat)"), "Cockpit"),
      inGroup(KFIELD(Ship, gear, FieldType::Float, 0.2f, 6, "landing gear reach under the hull (m)"), "Gear"),
      inGroup(KFIELD(Ship, gearSpread, FieldType::Vec3, 0, 20, "gear feet half spread (x, z)"), "Gear"),
      inGroup(KFIELD(Ship, gearAuto, FieldType::Bool, 0, 0, "the gear hangs from the hull's bottom centre (off: gearAt)"), "Gear"),
      inGroup(KFIELD(Ship, gearAt, FieldType::Vec3, 0, 0, "the gear's centre (ship space)"), "Gear"),
      inGroup(KFIELD(Ship, interior, FieldType::Bool, 0, 0, "a walkable inside with its own physics world"), "Interior"),
      inGroup(KFIELD(Ship, interiorMin, FieldType::Vec3, 0, 0, "the inside's box (ship space)"), "Interior"),
      inGroup(KFIELD(Ship, interiorMax, FieldType::Vec3), "Interior"),
      inGroup(KFIELD(Ship, interiorGravity, FieldType::Float, 0, 30, "gravity plates (m/s^2 along -Y; 0 weightless)"), "Interior"),
      inGroup(KFIELD(Ship, dragArea, FieldType::Float, 0, 10, "drag coefficient x area per tonne (m^2)"), "Air"),
      inGroup(KFIELD(Ship, lift, FieldType::Float, 0, 5, "wing lift per tonne (N per (m/s)^2 at sea level)"), "Air"),
      KFIELD(Ship, pulseSpeed, FieldType::Float, 300, 200000, "pulse drive top speed (m/s)"),
      inGroup(KFIELD(Ship, ramp, FieldType::Bool, 0, 0, "a deployable ramp of hull voxels (Grid hulls)"), "Ramp"),
      inGroup(KFIELD(Ship, rampFrom, FieldType::Vec3, 0, 0, "the first step's voxel (its left end)"), "Ramp"),
      inGroup(KFIELD(Ship, rampWidth, FieldType::Float, 1, 64, "voxels"), "Ramp"),
      inGroup(KFIELD(Ship, rampMax, FieldType::Float, 1, 64, "most steps"), "Ramp"),
      KFIELD(Ship, color, FieldType::Color),
  };
  registerComponentType(t);
}

// ---- a ship to fly (ship.spawn) -----------------------------------------------------------------------------------------
// "shuttle": a walk-in voxel hull (0.25 m voxels): a cabin you walk into up a rear ramp, a cockpit with a window band and
// a pilot's seat, gravity plates; "fighter": a small hull of its own (a box), no inside
u32 spawnShip(Scene& sc, u32 frame, dvec3 pos, dquat rot, const std::string& kind) {
  Entity* e = sc.create(kind == "fighter" ? "Fighter" : "Shuttle", frame);
  e->pos = pos;
  e->rot = rot;
  Ship* S = sc.add<Ship>(e);
  if (kind == "fighter") {
    S->handling = "fighter";
    S->size = vec3(2.2f, 0.8f, 4.5f);
    S->mass = 9000;
    S->seat = vec3(0, 0.5f, -1.5f);
    S->eye = vec3(0, 1.0f, -1.8f);
    S->gear = 1.4f;
    S->gearSpread = vec3(1.6f, 0, 3.0f);
    S->color = vec3(0.75f, 0.22f, 0.12f);
  } else {
    const float vx = 0.25f;
    Grid* g = sc.add<Grid>(e);
    g->voxelSize = vx;
    g->grid.voxel = vx;
    g->physicsMode = GridPhysics::Dynamic;
    g->density = 400;   // (a hull of panels, not solid metal)
    int metal = std::max(1, materials().find("metal")), dark = std::max(1, materials().find("dark_metal"));
    int white = std::max(1, materials().find("white")), glass = std::max(1, materials().find("glass_blue")), glow = std::max(1, materials().find("glow"));
    // in voxels: x -14..13 (7 m wide), y 0..15 (4 m: floor 0, roof 15), z -28..27 (14 m long; the nose at -z)
    const int X0 = -14, X1 = 13, Y1 = 15, Z0 = -28, Z1 = 27;
    auto halfW = [&](int z) {   // the nose narrows
      int base = X1;
      if (z < -20) base = X1 - (-20 - z);
      return std::max(5, base);
    };
    for (int z = Z0; z <= Z1; z++) {
      int hw = halfW(z);
      for (int y = 0; y <= Y1; y++)
        for (int x = X0; x <= X1; x++) {
          int ax = x < 0 ? -x - 1 : x;   // (symmetric about the middle)
          if (ax > hw) continue;
          bool shell = y == 0 || y == Y1 || ax == hw || z == Z0 || z == Z1;
          if (!shell) continue;
          u8 m = (u8)(y == 0 ? dark : (y == Y1 && (ax + z) % 9 == 0) ? glow : (ax == hw && y == 6 && z % 4 == 0) ? white : metal);
          if (z <= -21 && y >= 5 && y <= 11 && (ax == hw || z == Z0)) m = 0;   // the cockpit's windows: the nose and its sides
          if (z <= -24 && y == Y1 && ax <= hw - 2) m = 0;                       // and a skylight over the console
          if (z == Z1 && ax <= 5 && y >= 1 && y <= 10) m = 0;                    // the rear door
          g->grid.set({x, y, z}, m);
        }
    }
    (void)glass;
    // the ramp: steps of one voxel (0.25 m, under the walk's step height) from the door down to the ground, laid out
    // when it stands on its gear (as many as the ground there needs), stowed in flight
    S->ramp = true;
    S->rampFrom = vec3(-6, -1, Z1 + 1);
    S->rampWidth = 12;
    S->rampMax = 20;
    // the cockpit: a console and the pilot's seat
    for (int x = -4; x <= 3; x++)
      for (int y = 1; y <= 3; y++) g->grid.set({x, y, -24}, (u8)dark);
    for (int x = -2; x <= 1; x++) {
      g->grid.set({x, 1, -19}, (u8)white);
      g->grid.set({x, 1, -18}, (u8)white);
      g->grid.set({x, 2, -17}, (u8)white);
      g->grid.set({x, 3, -17}, (u8)white);
    }
    S->handling = "corvette";
    S->interior = true;
    S->interiorMin = vec3(X0 * vx + vx, vx, Z0 * vx + vx);
    S->interiorMax = vec3((X1 + 1) * vx - vx, Y1 * vx, Z1 * vx);
    S->seat = vec3(0, 0.5f, -4.6f);
    S->eye = vec3(0, 1.45f, -4.9f);
    S->exitPos = vec3(0, 0.3f, -3.2f);
    S->gear = 2.35f;   // (from the cabin's floor to just under the ramp's foot: it stands 10 cm over the ground)
    S->gearAuto = false;
    S->gearAt = vec3(0, 0, -0.5f);
    S->gearSpread = vec3(2.6f, 0, 5.0f);
    S->dragArea = 0.25f;
    S->lift = 0.05f;
    // the seat you sit in to fly
    Entity* seat = sc.create("Pilot seat", e->id);
    seat->pos = dvec3(S->seat);
    Script* ss = sc.add<Script>(seat);
    ss->behaviour = "ShipSeat";
  }
  Script* s = sc.add<Script>(e);
  s->behaviour = "Ship";
  return e->id;
}

}  // namespace kosmos
