// camera_rig.cpp: CameraRig (camera_rig.h). Numbers from the owner's DokuQuest (src/client/play.cpp: bob, eye easing,
// viewRise, shoulder probes, third-person distance easing; src/sim/ship_flight.cpp: chase heading lag and speed curve).
// The orbit arm is a sphere cast that comes in at once and goes out slowly:
// Ported from Godot Engine scene/3d/physics/spring_arm_3d.cpp SpringArm3D::process_spring (MIT, Copyright (c) 2014-present
// Godot Engine contributors; Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur): cast the shape along the arm, the
// camera goes to the safe fraction of its length minus a margin.
#include "camera_rig.h"

#include <array>

#include "physics.h"

namespace kosmos {

const char* camModeName(CamMode m) {
  static const char* n[] = {"FirstPerson", "Shoulder", "Orbit", "Chase", "Cockpit"};
  return n[std::min((int)m, 4)];
}

namespace {

struct RigState {
  bool init = false, vehicle = false, modeSet = false;
  CamMode mode = CamMode::FirstPerson;
  float eye = 0, stepLag = 0;
  dvec3 lastFeet{0}, lastUp{0, 1, 0};
  float bobPh = 0, bobAmt = 0;
  float dip = 0, dipVel = 0;
  float fov = 0, punch = 0;
  float trauma = 0;
  double shakeT = 0;
  float arm = -1;
  bool hasShoulder = false;
  dvec3 shoulder{0};
  bool hasChase = false;
  dquat chaseQ{1, 0, 0, 0};
  float yawOff = 0, pitchOff = 0.22f, freeYaw = 0, freePitch = 0, idle = 0, lift = 0;
  // frame-to-frame motion of the camera in its frame (judder measurements)
  bool hasLast = false;
  dvec3 lastCam{0};
  double lastSpeed = -1, n = 0, sum = 0, sum2 = 0, jerk2 = 0, maxJerk = 0;
};
std::array<RigState, 8> g_rig;
RigState& R(int p) { return g_rig[(size_t)std::clamp(p, 0, 7)]; }

float setting(const char* k, float def) { return std::clamp(settings().value(k, def), 0.0f, 2.0f); }
dvec3 tangentOf(dvec3 v, dvec3 up, dvec3 fallback) {
  dvec3 t = v - up * glm::dot(v, up);
  return glm::length(t) > 1e-6 ? glm::normalize(t) : fallback;
}
// smooth noise for shake (sums of sines: no popping, gentler than random jitter)
float wobble(double t, double a, double b) { return (float)(std::sin(t * 13.1 + a) * 0.6 + std::sin(t * 27.7 + b) * 0.4); }

QueryFilter camFilter(const RigTarget& t, BodyId extra = NO_BODY) {
  QueryFilter f;
  f.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);
  f.ignore = t.ignore[0] != NO_BODY ? t.ignore[0] : extra;
  return f;
}
// the spring arm: how far along `dir` from `from` a sphere of `radius` gets before it touches something (the ignore
// list beyond the filter's one body is honoured by casting again past it)
double armLength(const RigTarget& t, dvec3 from, dvec3 dir, double len, float radius) {
  if (len <= 0.01) return len;
  RayHit h;
  double start = 0;
  for (int i = 0; i < 3; i++) {
    QueryFilter f = camFilter(t);
    if (!physics().sphereCast(from + dir * start, radius, vec3(dir), len - start, h, f)) return len;
    bool own = h.body == t.ignore[1] || h.body == t.ignore[2];
    if (!own) return std::max(0.05, start + h.dist - 0.05);
    start += h.dist + 0.05;
    if (start >= len) return len;
  }
  return len;
}

void measure(RigState& S, dvec3 camLocal, double dt) {
  if (dt <= 0) return;
  if (S.hasLast) {
    double v = glm::length(camLocal - S.lastCam) / dt;
    if (v < 200) {
      S.n++;
      S.sum += v;
      S.sum2 += v * v;
      if (S.lastSpeed >= 0) {
        double j = std::abs(v - S.lastSpeed);
        S.jerk2 += j * j;
        S.maxJerk = std::max(S.maxJerk, j);
      }
      S.lastSpeed = v;
    }
  }
  S.lastCam = camLocal;
  S.hasLast = true;
}

}  // namespace

CamMode cameraMode(int p) { return R(p).mode; }
void cameraSetMode(int p, CamMode m) {
  R(p).mode = m;
  R(p).modeSet = true;
  R(p).arm = -1;
  R(p).hasShoulder = false;
}
void cameraToggle(int p, bool vehicle) {
  RigState& S = R(p);
  CamMode m = S.mode;
  if (vehicle) m = m == CamMode::Chase ? CamMode::Cockpit : CamMode::Chase;
  else m = m == CamMode::FirstPerson ? CamMode::Shoulder : m == CamMode::Shoulder ? CamMode::Orbit : CamMode::FirstPerson;
  cameraSetMode(p, m);
}
void cameraReset(int p) {
  RigState& S = R(p);
  CamMode m = S.mode;
  bool ms = S.modeSet, v = S.vehicle;
  float trauma = S.trauma;
  S = RigState{};
  S.mode = m, S.modeSet = ms, S.vehicle = v, S.trauma = trauma;
}
void cameraShake(int p, float trauma) {
  if (p < 0) {
    for (auto& S : g_rig) S.trauma = std::clamp(S.trauma + trauma, 0.0f, 1.0f);
    return;
  }
  R(p).trauma = std::clamp(R(p).trauma + trauma, 0.0f, 1.0f);
}
void cameraShakeAt(dvec3 w, float trauma, float radius) {
  Engine& en = engine();
  for (auto& lp : en.players) {
    double d = glm::distance(lp.cam.pos, w);
    if (d < radius) cameraShake(lp.index, trauma * (float)(1.0 - d / radius));
  }
}
void cameraFovPunch(int p, float deg) { R(p).punch += deg; }

void cameraRigUpdate(LocalPlayer& lp, const CameraRig* rigIn, const RigTarget& t, double dt) {
  static const CameraRig walkerDefaults;
  static const CameraRig vehicleDefaults = [] {
    CameraRig r;
    r.mode = CamMode::Chase;
    r.distance = 0;
    r.height = 0.6f;
    r.radius = 0.3f;
    r.fovKick = 8;
    return r;
  }();
  const CameraRig& rig = rigIn ? *rigIn : t.vehicle ? vehicleDefaults : walkerDefaults;
  RigState& S = R(lp.index);
  float fdt = (float)std::clamp(dt, 0.0, 0.1);
  if (S.vehicle != t.vehicle || (S.init && glm::distance(S.lastFeet, t.pos) > 25)) {   // got in/out, or teleported
    bool kind = S.vehicle != t.vehicle;
    cameraReset(lp.index);
    S.vehicle = t.vehicle;
    if (kind) S.modeSet = false;
  }
  if (!S.modeSet) {
    S.mode = rig.mode;
    if (t.vehicle && S.mode != CamMode::Cockpit) S.mode = CamMode::Chase;
    if (!t.vehicle && (S.mode == CamMode::Chase || S.mode == CamMode::Cockpit)) S.mode = CamMode::FirstPerson;
    S.modeSet = true;
  }
  const dvec3 up = glm::normalize(t.up);
  const float bobK = rig.bob * setting("viewBob", 1), dipK = rig.landingDip * setting("landingDip", 1);
  const float shakeK = rig.shake * setting("cameraShake", 1), kickK = setting("fovKick", 1);
  float baseFov = rig.fov > 0 ? rig.fov : settings().value("fov", t.vehicle ? 75.0f : 70.0f);

  // shake: trauma^2, decaying; small angles and a few centimetres
  S.trauma = std::max(0.0f, S.trauma - fdt * 1.5f);
  S.shakeT += dt;
  float sh = S.trauma * S.trauma * shakeK;
  vec3 shakeRot = vec3(wobble(S.shakeT, 0, 1), wobble(S.shakeT * 1.13, 2, 3), wobble(S.shakeT * 0.87, 4, 5)) * glm::radians(2.5f) * sh;
  dvec3 shakePos = dvec3(wobble(S.shakeT * 1.3, 6, 7), wobble(S.shakeT * 1.1, 8, 9), 0) * (0.04 * sh);

  dvec3 camPos;
  dquat camRot;
  float fovTarget = baseFov;
  float spd = glm::length(t.vel - vec3(up) * glm::dot(t.vel, vec3(up)));

  if (!t.vehicle) {
    // eyes: crouching/standing eased (down 18/s, up 11/s); a step up risen at a walking pace (DokuQuest viewRise)
    if (!S.init) S.eye = t.eye;
    S.eye += (t.eye - S.eye) * std::min(1.0f, fdt * (t.eye < S.eye ? 18.0f : 11.0f));
    if (S.init) {
      float rise = (float)glm::dot(t.pos - S.lastFeet, up);
      float vUp = glm::dot(t.vel, vec3(up));
      float rate = t.grounded ? 0.9f + 1.1f * spd : std::max(0.0f, vUp) + 6.0f;
      if (rise < 0 || S.stepLag + rise >= 1.05f) S.stepLag = std::max(0.0f, S.stepLag + std::min(rise, 0.0f));
      else S.stepLag = std::max(0.0f, S.stepLag + rise - rate * fdt);
      if (rise >= 1.05f) S.stepLag = 0;
    }
    // bob: a dip with each step, a sway, a touch of roll and nod (DokuQuest play.cpp)
    S.bobAmt += ((t.grounded && !t.swimming ? std::min(1.0f, spd / 4.3f) : 0.0f) - S.bobAmt) * std::min(1.0f, fdt * 8);
    S.bobPh += spd * fdt * 1.6f * 1.4f;
    float sn = std::sin(S.bobPh), a = S.bobAmt * bobK;
    float bx = sn * 0.03f * a, by = -sn * sn * 0.05f * a, roll = sn * 0.0055f * a, nod = sn * sn * 0.006f * a;
    // landing dip: a spring pushed down by the landing's speed
    if (t.landed > 3) S.dipVel -= std::min(1.4f, (t.landed - 3) * 0.16f) * dipK;
    if (t.landed > 7) cameraShake(lp.index, std::min(0.45f, (t.landed - 7) * 0.05f));
    float kSpring = 140, cDamp = 2 * std::sqrt(kSpring) * 0.85f;
    S.dipVel += (-kSpring * S.dip - cDamp * S.dipVel) * fdt;
    S.dip = std::clamp(S.dip + S.dipVel * fdt, -0.35f, 0.1f);

    dvec3 right = t.view * dvec3(1, 0, 0);
    dvec3 eye = t.pos + up * (double)(S.eye - S.stepLag + by + S.dip) + right * (double)bx;
    dquat view = t.view * glm::angleAxis((double)-nod, dvec3(1, 0, 0));
    fovTarget += t.sprinting ? rig.fovKick * kickK : 0.0f;
    if (S.mode == CamMode::FirstPerson) {
      camPos = eye;
      camRot = view * glm::angleAxis((double)roll, dvec3(0, 0, 1));
      lp.cam.nearZ = 0.03f;
    } else if (S.mode == CamMode::Shoulder) {
      // over the shoulder: a side probe, then a back probe, never inside a wall
      dvec3 h = eye + up * 0.12;
      dvec3 sideDir = tangentOf(right, up, right) * (rig.side < 0 ? -1.0 : 1.0);
      double so = armLength(t, h, sideDir, std::abs(rig.side) + 0.25, 0.2f) - 0.2;
      dvec3 o = h + sideDir * std::max(0.0, so);
      dvec3 back = -(t.view * dvec3(0, 0, -1));
      double want = std::max(0.4, armLength(t, o, back, 2.9, rig.radius) - 0.25);
      dvec3 tgt = o + back * want;
      double k = S.hasShoulder ? std::min(1.0, dt * 14) : 1.0;
      if (!S.hasShoulder) S.shoulder = tgt;
      S.shoulder += (tgt - S.shoulder) * k;
      if (glm::length(S.shoulder - o) > want + 0.05) S.shoulder = tgt;   // a wall came closer: in at once
      S.hasShoulder = true;
      camPos = S.shoulder;
      camRot = t.view;
      lp.cam.nearZ = 0.05f;
    } else {   // Orbit
      dvec3 pivot = t.pos + up * (double)(S.eye + rig.height);
      dvec3 back = -(t.view * dvec3(0, 0, -1));
      double want = armLength(t, pivot, back, rig.distance, rig.radius);
      if (S.arm < 0 || want < S.arm) S.arm = (float)want;   // in at once
      else S.arm += (float)(want - S.arm) * std::min(1.0f, fdt * 5);   // out slowly
      camPos = pivot + back * (double)S.arm;
      camRot = t.view;
      lp.cam.nearZ = 0.05f;
    }
  } else {
    float s = std::pow(std::clamp(std::abs(glm::dot(t.vel, vec3(t.body * dvec3(0, 0, -1)))) / std::max(1.0f, rig.fullSpeed), 0.0f, 1.0f), 1.5f);
    fovTarget += rig.fovKick * kickK * s;
    if (S.mode == CamMode::Cockpit) {
      // a seat in the vehicle: free look that eases back to the front when let go
      if (t.lookHeld) S.idle = 0;
      else S.idle += fdt;
      S.freeYaw = std::clamp(S.freeYaw - t.look.x, -glm::radians(rig.freeYaw), glm::radians(rig.freeYaw));
      S.freePitch = std::clamp(S.freePitch - t.look.y, -glm::radians(rig.freePitch), glm::radians(rig.freePitch));
      if (S.idle > rig.freeReturn) {
        float k = 1 - std::exp(-fdt * 4);
        S.freeYaw -= S.freeYaw * k, S.freePitch -= S.freePitch * k;
      }
      camPos = t.pos + t.body * dvec3(rig.seat);
      camRot = t.body * glm::angleAxis((double)S.freeYaw, dvec3(0, 1, 0)) * glm::angleAxis((double)S.freePitch, dvec3(1, 0, 0));
      lp.cam.nearZ = 0.03f;
    } else {
      // chase: the heading trails the vehicle's (it is seen to turn), drawn back and up with speed, looking a little
      // ahead, never inside walls or under the ground
      dvec3 fwd = tangentOf(t.body * dvec3(0, 0, -1), up, tangentOf(dvec3(0, 0, -1), up, dvec3(1, 0, 0)));
      dquat target = glm::quatLookAt(fwd, up);
      if (!S.hasChase || glm::dot(S.chaseQ, target) < 0.3) S.chaseQ = target, S.hasChase = true;
      S.chaseQ = glm::normalize(glm::slerp(S.chaseQ, target, 1.0 - std::exp(-dt / std::max(0.02, (double)rig.lag))));
      dvec3 dir = tangentOf(S.chaseQ * dvec3(0, 0, -1), up, fwd);
      S.yawOff -= t.look.x;
      S.pitchOff = std::clamp(S.pitchOff + t.look.y, -0.2f, 1.2f);
      if (t.driving && !t.lookHeld) {
        float k = 1 - std::exp(-fdt * 1.5f);
        S.yawOff -= S.yawOff * k;
        S.pitchOff += (0.22f - S.pitchOff) * k;
      }
      dvec3 d = glm::angleAxis((double)S.yawOff, up) * dir;
      double base = rig.distance > 0 ? rig.distance : 3.5 + t.size * 1.6;
      double dist = base * (1.0 + rig.speedBack * s);
      dvec3 aheadV = dvec3(t.vel) * 0.12;
      if (glm::length(aheadV) > 3) aheadV = glm::normalize(aheadV) * 3.0;
      dvec3 look = t.pos + up * (double)(t.halfHeight + rig.height + 0.3) + aheadV;
      double p = S.pitchOff;
      dvec3 offs = -d * (dist * std::cos(p)) + up * (dist * std::sin(p) + base * rig.speedUp * s);
      double len = glm::length(offs);
      dvec3 odir = offs / std::max(len, 1e-6);
      double want = armLength(t, look, odir, len, rig.radius);
      if (S.arm < 0 || want < S.arm) S.arm = (float)want;
      else S.arm += (float)(want - S.arm) * std::min(1.0f, fdt * 3);
      camPos = look + odir * (double)S.arm;
      // lifted over the ground behind (a hillside, a crater's rim): eased up fast, down slowly
      RayHit g;
      QueryFilter f = camFilter(t);
      f.layers = layerBit(PhysLayer::Static);
      double lift = 0;
      if (physics().raycast(camPos + up * 1.5, vec3(-up), 2.5, g, f)) lift = std::max(0.0, 1.5 - g.dist + 0.6);
      S.lift += (float)((lift - S.lift) * std::min(1.0, dt * (lift > S.lift ? 12.0 : 2.0)));
      camPos += up * (double)S.lift;
      camRot = glm::quatLookAt(glm::normalize(look - camPos), up);
      lp.cam.nearZ = 0.05f;
    }
  }

  // FOV: kicks eased in and out; punches fade
  S.punch *= std::exp(-fdt * 4);
  if (!S.init) S.fov = fovTarget;
  S.fov += (fovTarget - S.fov) * std::min(1.0f, fdt * 8);
  camPos += camRot * shakePos;
  camRot = camRot * glm::angleAxis((double)shakeRot.x, dvec3(0, 1, 0)) * glm::angleAxis((double)shakeRot.y, dvec3(1, 0, 0)) *
           glm::angleAxis((double)shakeRot.z, dvec3(0, 0, 1));
  lp.cam.pos = t.frame.toWorld(camPos);
  lp.cam.rot = glm::normalize(t.frame.rot * camRot);
  lp.cam.fovY = glm::radians(std::clamp(S.fov + S.punch, 10.0f, 150.0f));
  S.lastFeet = t.pos;
  S.lastUp = up;
  S.init = true;
  measure(S, camPos, dt);
}

json cameraStats(int p) {
  RigState& S = R(p);
  double mean = S.n > 0 ? S.sum / S.n : 0, var = S.n > 0 ? std::max(0.0, S.sum2 / S.n - mean * mean) : 0;
  double jr = S.n > 1 ? std::sqrt(S.jerk2 / (S.n - 1)) : 0;
  return json{{"mode", camModeName(S.mode)}, {"eye", S.eye}, {"stepLag", S.stepLag}, {"arm", S.arm}, {"fov", S.fov}, {"trauma", S.trauma},
              {"dip", S.dip}, {"frames", S.n}, {"speedMean", mean}, {"speedStd", std::sqrt(var)},
              {"judderPct", mean > 1e-3 ? std::sqrt(var) / mean * 100 : 0.0}, {"jerkRms", jr}, {"jerkMax", S.maxJerk}};
}

void registerCameraRig() {
  {
    ComponentType t{"CameraRig", "Gameplay", "How the player's camera follows this entity: first person, shoulder, orbit, chase or cockpit; shake, FOV kick, bob, landing dip.",
                    {}, [] { return std::make_unique<CameraRig>(); }};
    t.fields = {
        enumField(KFIELD(CameraRig, mode, FieldType::Enum), {"FirstPerson", "Shoulder", "Orbit", "Chase", "Cockpit"}),
        KFIELD(CameraRig, canToggle, FieldType::Bool, 0, 0, "toggle_view (V / pad Back) cycles the modes"),
        KFIELD(CameraRig, fov, FieldType::Float, 0, 120, "degrees (0 = the player's setting)"),
        KFIELD(CameraRig, distance, FieldType::Float, 0, 40, "orbit arm / chase distance (m; chase 0 = from the size)"),
        KFIELD(CameraRig, height, FieldType::Float, -2, 5, "pivot above the eyes (orbit) or the body (chase)"),
        KFIELD(CameraRig, side, FieldType::Float, -2, 2, "shoulder offset (negative: left)"),
        KFIELD(CameraRig, radius, FieldType::Float, 0.05f, 1, "camera size for collision (m)"),
        inGroup(KFIELD(CameraRig, lag, FieldType::Float, 0.02f, 2, "seconds the heading trails"), "Chase"),
        inGroup(KFIELD(CameraRig, speedBack, FieldType::Float, 0, 3, "extra distance at full speed (x distance)"), "Chase"),
        inGroup(KFIELD(CameraRig, speedUp, FieldType::Float, 0, 2, "extra height at full speed (x distance)"), "Chase"),
        inGroup(KFIELD(CameraRig, fullSpeed, FieldType::Float, 1, 400, "m/s counted as full speed"), "Chase"),
        inGroup(KFIELD(CameraRig, fovKick, FieldType::Float, 0, 30, "degrees at sprint / full speed"), "Juice"),
        inGroup(KFIELD(CameraRig, bob, FieldType::Float, 0, 2, "view bob"), "Juice"),
        inGroup(KFIELD(CameraRig, landingDip, FieldType::Float, 0, 2), "Juice"),
        inGroup(KFIELD(CameraRig, shake, FieldType::Float, 0, 2), "Juice"),
        inGroup(KFIELD(CameraRig, seat, FieldType::Vec3, -10, 10, "eyes in the vehicle's frame"), "Cockpit"),
        inGroup(KFIELD(CameraRig, freeYaw, FieldType::Float, 0, 180, "free look limit (deg)"), "Cockpit"),
        inGroup(KFIELD(CameraRig, freePitch, FieldType::Float, 0, 89, "free look limit (deg)"), "Cockpit"),
        inGroup(KFIELD(CameraRig, freeReturn, FieldType::Float, 0, 5, "seconds before it eases back"), "Cockpit"),
    };
    registerComponentType(t);
  }
  registerCommand("camera.mode", "camera.mode [FirstPerson|Shoulder|Orbit|Chase|Cockpit] [player]: show or set a player's camera mode", [](auto& a) {
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    if (a.size() > 1) {
      static const std::vector<std::string> n = {"FirstPerson", "Shoulder", "Orbit", "Chase", "Cockpit"};
      auto it = std::find(n.begin(), n.end(), a[1]);
      if (it == n.end()) return json{{"error", "modes: FirstPerson Shoulder Orbit Chase Cockpit"}};
      cameraSetMode(p, (CamMode)(it - n.begin()));
    }
    return json(camModeName(cameraMode(p)));
  });
  registerCommand("camera.shake", "camera.shake [trauma 0..1] [player]: shake a player's camera (-1 = everyone)", [](auto& a) {
    float t = a.size() > 1 ? std::stof(a[1]) : 0.5f;
    cameraShake(a.size() > 2 ? std::stoi(a[2]) : 0, t);
    return json("ok");
  });
  registerCommand("camera.stats", "camera.stats [player] [reset]: rig state and frame-to-frame camera motion (judder: speed std / mean)", [](auto& a) {
    int p = 0;
    bool reset = false;
    for (size_t i = 1; i < a.size(); i++)
      if (a[i] == "reset") reset = true;
      else p = std::stoi(a[i]);
    json j = cameraStats(p);
    if (reset) {
      RigState& S = R(p);
      S.n = S.sum = S.sum2 = S.jerk2 = S.maxJerk = 0;
      S.lastSpeed = -1;
    }
    return j;
  });
  registerCommand("time.fixed", "time.fixed <hz|0>: tests: every frame advances 1/hz s (simulates a display rate); 0 = real time", [](auto& a) {
    double hz = a.size() > 1 ? std::stod(a[1]) : 0;
    engine().fixedDt = hz > 0 ? 1.0 / hz : 0;
    return json{{"fixedDt", engine().fixedDt}};
  });
}

}  // namespace kosmos
