// vehicles.cpp: driving. The "Car" behaviour goes on anything drivable (Vehicle: cars, trucks, bikes, tanks;
// HoverCraft; Flyer):
//   walk up to one and press vehicle_toggle (F / pad Y) to get in; throttle and brake (W/S, the triggers; S brakes while
//   rolling forward, then reverses), steer (A/D, the left stick; speed-sensitive, eased), handbrake (Space / pad B).
//   Flyers climb with vehicle_up (Space / RB) and sink with vehicle_down (Ctrl / LB). Hold vehicle_flip (R / D-pad left) to put it back on its
//   wheels. toggle_view (V / pad Back) switches chase and cockpit cameras (CameraRig); the mouse / right stick orbit the
//   chase camera, which swings back behind when you drive. Pads get response curves (settings steerCurve, triggerCurve).
//   The player rides along (disabled) and gets out on the driver's side.
// Network (vehicle_net.cpp): a client drives a server's car by commands (the car's NetMover), predicted on its side.
// Commands: vehicle.spawn [car|truck|bike|tank|trailer|hover|flyer], vehicle.info, vehicle.enter, vehicle.exit,
// vehicle.flip, vehicle.hitch. Built into the engine (registerVehicleBehaviours), so every project can drive.
#include <SDL.h>

#include <algorithm>

#include "camera_rig.h"
#include "kits.h"
#include "kosmos.h"
#include "net.h"
#include "vehicles.h"

namespace kosmos {
void registerVehicleBehaviours(Engine* en);
void vehicleDamageOnSpawn(Scene& sc, Entity& vehicle, const std::string& kind);   // vehicle_damage.h
}

using namespace kosmos;

namespace {

u64 g_toggleFrame = ~0ull;   // one enter/exit per key press, even with several cars around

void preset(Vehicle& v, const std::string& kind) {
  VehicleDesc& d = v.d;
  d = VehicleDesc{};
  v.gears = "2.66 1.78 1.3 1.0 0.74";
  v.maxSteerDeg = 32;
  v.maxPitchRollDeg = 180;
  v.color = vec3(0.72f, 0.12f, 0.1f);
  if (kind == "truck") {
    d.mass = 4200;
    d.halfSize = vec3(1.25f, 0.55f, 3.4f);
    d.comOffset = vec3(0, -0.45f, 0);
    d.axles = 3;
    d.frontAxle = 2.4f, d.rearAxle = 2.3f, d.trackWidth = 1.05f, d.wheelY = -0.2f;
    d.wheelRadius = 0.52f, d.wheelWidth = 0.36f;
    d.suspMin = 0.15f, d.suspMax = 0.5f, d.suspFrequency = 1.3f, d.antiRoll = 8000;
    d.maxTorque = 1500, d.minRpm = 700, d.maxRpm = 3200, d.shiftUpRpm = 2600, d.shiftDownRpm = 1200;
    d.finalDrive = 4.1f, d.drive = DriveType::AllWheel, d.brakeTorque = 5000, d.handbrakeTorque = 9000;
    d.velocitySteps = 15;
    v.gears = "5.0 3.2 2.1 1.4 1.0 0.8";
    v.maxSteerDeg = 30;
    v.color = vec3(0.18f, 0.38f, 0.66f);
  } else if (kind == "bike") {
    d.type = VehicleType::Motorcycle;
    d.mass = 240;
    d.halfSize = vec3(0.2f, 0.3f, 0.55f);
    d.comOffset = vec3(0, -0.3f, 0);
    d.frontAxle = 0.72f, d.rearAxle = 0.7f, d.trackWidth = 0, d.wheelY = -0.27f;
    d.wheelRadius = 0.32f, d.wheelWidth = 0.08f;
    d.suspMin = 0.3f, d.suspMax = 0.5f, d.suspFrequency = 2.0f, d.antiRoll = 0;
    d.maxTorque = 150, d.minRpm = 1000, d.maxRpm = 10000, d.shiftUpRpm = 8000, d.shiftDownRpm = 2000;
    d.reverseGear = -4, d.finalDrive = 4.8f, d.clutchStrength = 2, d.brakeTorque = 500, d.handbrakeTorque = 1000;
    v.gears = "2.27 1.63 1.3 1.09 0.96 0.88";
    v.maxSteerDeg = 30;
    v.maxPitchRollDeg = 60;
    v.color = vec3(0.1f, 0.1f, 0.12f);
  } else if (kind == "tank") {
    d.type = VehicleType::Tracked;
    d.mass = 6000;
    d.halfSize = vec3(1.7f, 0.5f, 3.2f);
    d.comOffset = vec3(0, -0.5f, 0);
    d.axles = 9;
    d.frontAxle = 2.95f, d.rearAxle = 2.75f, d.trackWidth = 1.7f, d.wheelY = -0.3f;
    d.wheelRadius = 0.3f, d.wheelWidth = 0.4f;
    d.suspMin = 0.3f, d.suspMax = 0.5f, d.suspFrequency = 1.0f, d.antiRoll = 0;
    d.maxTorque = 1800, d.maxRpm = 4000, d.shiftUpRpm = 3200, d.shiftDownRpm = 1400, d.finalDrive = 10, d.brakeTorque = 1500;
    d.velocitySteps = 15;
    v.gears = "4.0 2.6 1.6 1.0";   // ~45 km/h flat out
    v.color = vec3(0.33f, 0.38f, 0.22f);
  } else if (kind == "trailer") {
    d.mass = 700;
    d.halfSize = vec3(0.85f, 0.3f, 1.4f);
    d.comOffset = vec3(0, -0.2f, 0);
    d.axles = 1;
    d.trackWidth = 0.8f, d.wheelY = -0.05f;
    d.wheelRadius = 0.33f, d.wheelWidth = 0.2f;
    d.maxTorque = 10, d.brakeTorque = 600, d.handbrakeTorque = 1500;
    v.trailer = true;
    v.color = vec3(0.5f, 0.5f, 0.52f);
  }
}

// speed-sensitive, eased steering and "S brakes, then reverses"
float shapeCurve(float v, float k) { return (v < 0 ? -1.0f : 1.0f) * std::pow(std::abs(v), std::clamp(k, 0.5f, 4.0f)); }

// the frame an entity lives in: radial up on planets, the terrain's y on flat worlds
dvec3 upIn(Scene& sc, u32 frame, dvec3 local) {
  Entity* f = sc.get(frame);
  if (Terrain* t = f ? f->get<Terrain>() : nullptr) return t->rt->upAt(local);
  return glm::length(local) > 1e-6 ? glm::normalize(local) : dvec3(0, 1, 0);
}
dvec3 tangent(dvec3 v, dvec3 up, dvec3 fallback) {
  dvec3 t = v - up * glm::dot(v, up);
  return glm::length(t) > 1e-6 ? glm::normalize(t) : fallback;
}

// presentation and per-frame state of a driven vehicle (not saved)
struct CarRt {
  DriveInput in;
  float steerSmooth = 0, flipHeld = 0, skidT = 0;
};
std::unordered_map<u32, CarRt>& carRt() {
  static std::unordered_map<u32, CarRt> m;
  return m;
}

// the kits' interaction prompt ("[F] Drive"), on the same button as vehicle_toggle
void addDrivePrompt(Scene& sc, Entity& e) {
  if (e.get<Interactable>() || !drivable(e)) return;
  Interactable* it = sc.add<Interactable>(&e);
  it->prompt = "Drive";
  it->action = "vehicle_toggle";
  it->range = 3.5f;
  it->offset = vec3(0, 0.3f, 0);
}

void carStart(Scene& sc, Entity& e, Script& s) {
  if (!s.props.contains("driver")) s.props["driver"] = 0;
  addDrivePrompt(sc, e);
}

// kits: someone used the car's Interactable: in they get (on a client the server hands the car over)
void carInteract(Scene& sc, Entity& car, Script& s, const kit::Event& ev) {
  Engine& en = engine();
  if (s.props.value("driver", 0u) || en.frame == g_toggleFrame || !drivable(car)) return;
  Entity* pe = sc.get(ev.other);
  if (!pe || !pe->enabled) return;
  int local = localIndexOf(pe->id);
  if (net::role() == NetRole::Client) {
    if (local >= 0) net::rpc(0, "vehicle.enter", json{{"car", car.id}, {"player", pe->id}});
    return;
  }
  if (local >= 0) enterVehicle(sc, car, s, *pe, local);
  else if (net::role() == NetRole::Host)
    if (auto* no = pe->get<NetObject>()) vehicleNetEnter(car, *pe, no->owner);   // a client's player, interacting here
}
void carStop(Scene&, Entity& e, Script&) { carRt().erase(e.id); }

void carUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  if (!drivable(e)) return;
  Vehicle* v = e.get<Vehicle>();
  u32 driver = s.props.value("driver", 0u);
  if (!driver) {
    if (!v || !v->trailer) driveApply(e, DriveCmd{0, 0, 0, 1, 0});   // parked
    if (dt <= 0 || en.frame == g_toggleFrame) return;
    double reach = (v ? glm::length(v->d.halfSize) : e.get<HoverCraft>() ? glm::length(e.get<HoverCraft>()->size) : 2.5) + 2.5;
    for (auto& lp : en.players) {   // someone close presses F: in they get
      Entity* pe = sc.get(lp.entity);
      Character* ch = pe ? en.character(pe->id, false) : nullptr;
      if (!pe || !ch || !pe->enabled || pe->parent != e.parent) continue;
      if (glm::distance(ch->position(), e.pos) > reach) continue;
      if (readDrive(en, lp).toggle) {
        enterVehicle(sc, e, s, *pe, lp.index);
        return;
      }
    }
    return;
  }
  Entity* pe = sc.get(driver);
  Character* ch = pe ? en.character(driver, false) : nullptr;
  int local = localIndexOf(driver);
  if (local < 0) return;   // a remote player drives (the network moves it: vehicle_net.cpp)
  if (!pe || !ch) {
    s.props["driver"] = 0;
    return;
  }
  CarRt& R = carRt()[e.id];
  DriveInput in = dt > 0 ? readDrive(en, en.players[local]) : DriveInput{};
  R.in = in;
  if (in.toggle && en.frame != g_toggleFrame) {
    exitVehicle(sc, e, s);
    return;
  }
  // hold flip for half a second: back on its wheels
  R.flipHeld = in.flip ? R.flipHeld + (float)dt : 0.0f;
  if (R.flipHeld > 0.5f) {
    R.flipHeld = -10;
    if (net::role() == NetRole::Client) net::rpc(0, "vehicle.flip", json{{"car", e.id}});
    vehicleFlip(e, true);
  }
  if (in.view) {
    const CameraRig* rig = e.get<CameraRig>();
    if (!rig || rig->canToggle) cameraToggle(local, true);
  }
  if (!net::movesFromCommands(e)) driveApply(e, shapeDrive(e, in, R.steerSmooth, (float)dt));
  // the driver rides along (terrain detail and colliders follow players)
  ch->setPosition(e.pos + vehicleUp(sc, e) * 0.8);
  pe->pos = ch->position();
}

void carLate(Scene& sc, Entity& e, Script& s, double dt) {   // chase / cockpit camera, tyre events, after physics moved it
  Engine& en = engine();
  int local = localIndexOf(s.props.value("driver", 0u));
  if (!drivable(e) || local < 0) return;
  Entity* planet = sc.get(e.parent);
  if (!planet) return;
  LocalPlayer& lp = en.players[local];
  CarRt& R = carRt()[e.id];
  BodyId b = driveBody(e);
  Vehicle* v = e.get<Vehicle>();
  RigTarget t;
  t.frame = sc.world(planet);
  t.pos = e.pos;
  t.body = e.rot;
  t.view = e.rot;
  t.up = vehicleUp(sc, e);
  t.vel = b != NO_BODY ? physics().velocity(b) : vec3(0);
  vec3 half = v ? v->d.halfSize : e.get<HoverCraft>() ? e.get<HoverCraft>()->size : e.get<Flyer>() ? e.get<Flyer>()->size : vec3(1);
  t.size = glm::length(half);
  t.halfHeight = half.y;
  t.vehicle = true;
  t.look = R.in.look;
  t.lookHeld = R.in.lookHeld;
  t.driving = std::abs(R.in.throttle - R.in.brake) > 0.1f;
  t.ignore[0] = b;
  if (Character* ch = en.character(s.props.value("driver", 0u), false)) t.ignore[1] = ch->bodyId();
  cameraRigUpdate(lp, e.get<CameraRig>(), t, dt);
  // tyres: a skid event (with the surface) while a wheel slides
  if (v && dt > 0) {
    R.skidT -= (float)dt;
    for (auto& w : v->telemetry.wheels)
      if (w.contact && R.skidT <= 0 && std::abs(v->telemetry.speed) > 3 && (std::abs(w.slipLat) > 0.3f || std::abs(w.slipLong) > 0.4f)) {
        FeelEvent fe;
        fe.kind = "skid";
        fe.entity = e.id;
        fe.pos = t.frame.toWorld(e.pos + e.rot * dvec3(w.localPos));
        fe.speed = std::abs(v->telemetry.speed);
        fe.surface = w.surface;
        feelEvent(fe);
        R.skidT = 0.3f;
        break;
      }
  }
}

// physics events (Behaviour::contact): hard hits count as crashes, shake the camera and the driver's pad
void carContact(Scene& sc, Entity& e, Script& s, const ContactEvent& ev) {
  if (ev.kind != ContactKind::Hit || ev.impulse < 4000) return;
  s.props["crashes"] = s.props.value("crashes", 0) + 1;
  s.props["lastCrash"] = {{"impulse", ev.impulse}, {"speed", ev.speed}, {"with", sc.get((u32)ev.userB) ? sc.get((u32)ev.userB)->name : ""}};
  int local = localIndexOf(s.props.value("driver", 0u));
  Engine& en = engine();
  if (local >= 0) {
    int pad = en.players[local].pad;
    if (pad >= 0 && pad < (int)en.input.pads.size()) en.input.pads[pad].rumble(0.8f, 0.8f, 250);
    cameraShake(local, std::clamp(ev.speed * 0.06f, 0.15f, 0.8f));
  }
}

// a trigger zone (RigidBody with isSensor) for races and missions: counts who passes through
void checkpointContact(Scene& sc, Entity& e, Script& s, const ContactEvent& ev) {
  Entity* o = sc.get((u32)ev.userB);
  if (ev.kind == ContactKind::TriggerEnter) {
    s.props["entered"] = s.props.value("entered", 0) + 1;
    s.props["inside"] = s.props.value("inside", 0) + 1;
    s.props["last"] = o ? o->name : "";
    KLOG("checkpoint %s: %s entered", e.name.c_str(), o ? o->name.c_str() : "?");
  } else if (ev.kind == ContactKind::TriggerExit) {
    s.props["inside"] = std::max(0, s.props.value("inside", 0) - 1);
    KLOG("checkpoint %s: %s left", e.name.c_str(), o ? o->name.c_str() : "?");
  }
}

// the vehicle a player drives, or 0
Entity* drivenBy(Scene& sc, u32 player) {
  for (auto& [id, e] : sc.entities())
    if (Script* s = e->get<Script>(); s && s->behaviour == "Car" && drivable(*e) && player && s->props.value("driver", 0u) == player) return e.get();
  return nullptr;
}
Entity* nearestCar(Scene& sc, dvec3 pos, u32 frame, double maxDist) {
  Entity* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (drivable(*e) && e->parent == frame) {
      double d = glm::distance(e->pos, pos);
      if (d < maxDist) maxDist = d, best = e.get();
    }
  return best;
}

void hud(LocalPlayer& lp, ivec4 r) {
  Engine& en = engine();
  Scene& sc = en.scene;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImU32 white = IM_COL32(235, 240, 255, 230), dim = IM_COL32(20, 24, 32, 170), accent = IM_COL32(255, 170, 60, 255);
  Entity* car = drivenBy(sc, lp.entity);
  if (!car) {   // walking: hint when a car is in reach
    Entity* pe = sc.get(lp.entity);
    Character* ch = pe && pe->enabled ? en.character(pe->id, false) : nullptr;
    Entity* near = ch ? nearestCar(sc, ch->position(), pe->parent, 6.0) : nullptr;
    bool kitPrompt = near && near->get<Interactable>() && near->get<Interactable>()->enabled;   // (the kits draw "[F] Drive")
    if (near && !kitPrompt && near->get<Script>() && near->get<Script>()->behaviour == "Car" && !near->get<Script>()->props.value("driver", 0u)) {
      std::string t = strf("%s  drive the %s", lp.pad >= 0 ? "Y" : "F", near->name.c_str());
      ImVec2 ts = ImGui::CalcTextSize(t.c_str());
      ImVec2 p(r.x + r.z * 0.5f - ts.x * 0.5f, r.y + r.w * 0.5f + 40);
      dl->AddRectFilled(ImVec2(p.x - 10, p.y - 5), ImVec2(p.x + ts.x + 10, p.y + ts.y + 5), dim, 6);
      dl->AddText(p, white, t.c_str());
    }
    return;
  }
  Vehicle* v = car->get<Vehicle>();
  float w = 230, h = 112;
  ImVec2 a(r.x + r.z - w - 24, r.y + r.w - h - 90), b(a.x + w, a.y + h);
  dl->AddRectFilled(a, b, dim, 8);
  ImFont* big = en.bigFont ? en.bigFont : ImGui::GetFont();
  float speed = driveSpeed(*car);
  dl->AddText(big, big->FontSize, ImVec2(a.x + 14, a.y + 6), white, strf("%.0f", std::abs(speed) * 3.6f).c_str());
  dl->AddText(ImVec2(a.x + 120, a.y + 18), white, "km/h");
  std::string help;
  if (v) {
    const VehicleTelemetry& t = v->telemetry;
    std::string gear = t.gear < 0 ? "R" : t.gear == 0 ? "N" : std::to_string(t.gear);
    dl->AddText(ImVec2(a.x + 175, a.y + 10), accent, gear.c_str());
    float rpm01 = std::clamp(t.rpm / std::max(1.0f, v->d.maxRpm), 0.0f, 1.0f);
    dl->AddRectFilled(ImVec2(a.x + 14, a.y + 62), ImVec2(a.x + w - 14, a.y + 72), IM_COL32(60, 64, 76, 200), 3);
    dl->AddRectFilled(ImVec2(a.x + 14, a.y + 62), ImVec2(a.x + 14 + (w - 28) * rpm01, a.y + 72), rpm01 > 0.85f ? IM_COL32(255, 80, 60, 255) : accent, 3);
    dl->AddText(ImVec2(a.x + 14, a.y + 80), white, strf("%.0f rpm   %d/%d wheels down%s", t.rpm, t.wheelsOnGround, (int)t.wheels.size(), t.handbrake > 0.5f ? "   (P)" : "").c_str());
    help = lp.pad >= 0 ? "RT/LT drive  stick steer  B handbrake  Y get out  hold D-pad left: flip  Back: camera"
                       : "W/S drive  A/D steer  Space handbrake  F get out  hold R: flip  V: camera";
  } else {
    dvec3 up = vehicleUp(sc, *car);
    RayHit hit;
    QueryFilter f;
    f.ignore = driveBody(*car);
    double alt = physics().raycast(car->pos, vec3(-up), 2000, hit, f) ? hit.dist : -1;
    dl->AddText(ImVec2(a.x + 14, a.y + 62), white, alt >= 0 ? strf("altitude %.1f m", alt).c_str() : "altitude: high");
    help = car->get<Flyer>() ? (lp.pad >= 0 ? "RT/LT fly  stick turn  RB climb  LB sink  Y get out" : "W/S fly  A/D turn  Space climb  Ctrl sink  F get out")
                             : (lp.pad >= 0 ? "RT/LT thrust  stick steer  B brake  Y get out" : "W/S thrust  A/D steer  Space brake  F get out");
  }
  ImVec2 hs = ImGui::CalcTextSize(help.c_str());
  dl->AddText(ImVec2(r.x + r.z * 0.5f - hs.x * 0.5f, r.y + 46), white, help.c_str());
}

json fail(const std::string& m) { return json{{"error", m}}; }

Entity* entArg(Scene& sc, const std::string& s) {
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

}  // namespace

// ---- shared with vehicle_net.cpp --------------------------------------------------------------------------------------
namespace kosmos {

dvec3 vehicleUp(Scene& sc, const Entity& e) { return upIn(sc, e.parent, e.pos); }
int localIndexOf(u32 player) {
  if (!player) return -1;
  for (auto& lp : engine().players)
    if (lp.entity == player) return lp.index;
  return -1;
}

// driving through input actions (data/input.json: throttle, brake, steer_left/right, handbrake, vehicle_toggle,
// vehicle_flip, toggle_view; flyers: vehicle_up / vehicle_down), so it can be rebound and player 1 drives
// with the keyboard or their gamepad. Pads: a response curve on the stick (fine control near the middle) and triggers.
DriveInput readDrive(Engine& en, const LocalPlayer& lp) {
  DriveInput d;
  if (en.paused) return d;
  Input& in = en.input;
  Actions& A = actions();
  int pad = lp.pad;
  bool kbm = en.gameInput;
  float tc = settings().value("triggerCurve", 1.3f), sc = settings().value("steerCurve", 1.6f);
  d.throttle = shapeCurve(std::clamp(A.value("throttle", in, pad, kbm), 0.0f, 1.0f), tc);
  d.brake = shapeCurve(std::clamp(A.value("brake", in, pad, kbm), 0.0f, 1.0f), tc);
  d.steer = shapeCurve(std::clamp(A.axis("steer_left", "steer_right", in, pad, kbm), -1.0f, 1.0f), sc);
  d.handbrake = std::clamp(A.value("handbrake", in, pad, kbm), 0.0f, 1.0f);
  d.lift = A.axis("vehicle_down", "vehicle_up", in, pad, kbm);   // flyers
  d.toggle = A.pressed("vehicle_toggle", in, pad, kbm);
  d.flip = A.down("vehicle_flip", in, pad, kbm);
  d.view = A.pressed("toggle_view", in, pad, kbm);
  d.look = A.look(in, pad, kbm, (float)en.dt);   // the player's look settings (Options)
  d.lookHeld = glm::length(d.look) > 1e-5f;
  return d;
}

DriveCmd shapeDrive(const Entity& e, const DriveInput& in, float& st, float dt) {
  DriveCmd c;
  float speed = driveSpeed(e);
  bool flyer = e.get<Flyer>() != nullptr;
  float th = in.throttle - in.brake, br = 0;
  if (!flyer) {   // S brakes while rolling forward, then reverses (and W the other way round)
    if (th < 0 && speed > 1.0f) br = -th, th = 0;
    else if (th > 0 && speed < -1.0f) br = th, th = 0;
  }
  float target = flyer ? in.steer : in.steer / (1.0f + std::abs(speed) * 0.04f);
  float rate = (std::abs(target) < std::abs(st) ? 5.0f : 3.0f) * dt;
  st += std::clamp(target - st, -rate, rate);
  c.throttle = th;
  c.brake = br;
  c.steer = st;
  c.handbrake = flyer ? 0.0f : in.handbrake;
  c.lift = in.lift;
  return c;
}

void enterVehicle(Scene& sc, Entity& car, Script& s, Entity& pe, int local) {
  Character* ch = engine().character(pe.id, false);
  if (!ch) return;
  s.props["driver"] = pe.id;
  s.props["local"] = local;
  ch->setEnabled(false);
  pe.enabled = false;
  g_toggleFrame = engine().frame;
  if (local >= 0) cameraReset(local);
  KLOG("%s got into %s", pe.name.c_str(), car.name.c_str());
  (void)sc;
}

void exitVehicle(Scene& sc, Entity& car, Script& s, dvec3* where) {
  Engine& en = engine();
  Entity* pe = sc.get(s.props.value("driver", 0u));
  int local = localIndexOf(s.props.value("driver", 0u));
  s.props["driver"] = 0;
  g_toggleFrame = en.frame;
  Vehicle* v = car.get<Vehicle>();
  if (!v || !v->trailer) driveApply(car, DriveCmd{0, 0, 0, 1, 0});
  Character* ch = pe ? en.character(pe->id, false) : nullptr;
  if (!pe || !ch) return;
  dvec3 up = vehicleUp(sc, car), right = car.rot * dvec3(1, 0, 0);
  vec3 half = v ? v->d.halfSize : car.get<HoverCraft>() ? car.get<HoverCraft>()->size : car.get<Flyer>() ? car.get<Flyer>()->size : vec3(1);
  double side = half.x + 0.8;
  // driver's side first, then the other side, then the roof
  dvec3 spots[3] = {car.pos - right * side + up * 0.4, car.pos + right * side + up * 0.4, car.pos + up * (half.y + 1.4)};
  dvec3 out = spots[2];
  for (auto& p : spots) {
    std::vector<RayHit> hits;
    QueryFilter f;
    f.layers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);
    if (physics().overlapSphere(p, 0.45f, hits, f) == 0) {
      out = p;
      break;
    }
  }
  if (where) out = *where;
  ch->setPosition(out);
  ch->setEnabled(true);
  BodyId b = driveBody(car);
  if (b != NO_BODY) ch->setVelocity(physics().velocity(b));
  pe->enabled = true;
  pe->pos = out;
  if (Script* ps = pe->get<Script>()) {   // face the way the car faces
    dquat q = car.rot;
    ps->props["q"] = {q.w, q.x, q.y, q.z};
    ps->props["pitch"] = -0.15;
  }
  if (local >= 0) cameraReset(local);
  if (net::role() == NetRole::Client) net::rpc(0, "vehicle.exit", json{{"car", car.id}, {"pos", {out.x, out.y, out.z}}});
  KLOG("%s got out of %s", pe->name.c_str(), car.name.c_str());
}

}  // namespace kosmos

// declared inside kosmos_game_load (an extern "C" function), so it has C linkage
void kosmos::registerVehicleBehaviours(Engine* en) {
  registerBehaviour({"Car", "Drive it (Vehicle, HoverCraft or Flyer): F / pad Y in and out, W/S or triggers, A/D or stick, Space handbrake, V camera.",
                     carStart, carStop, carUpdate, carContact, carLate});
  registerBehaviour({"Checkpoint", "A trigger zone (RigidBody, isSensor on): counts who enters and leaves.", nullptr, nullptr, nullptr,
                     checkpointContact, nullptr});
  en->addHud(hud);
  registerVehicleNet();
  kit::onBehaviour("Car", "interact", carInteract);
  registerCommand("vehicle.spawn", "vehicle.spawn [car|truck|bike|tank|trailer|hover|flyer] [player entity]: a vehicle in front of the player (or the editor camera)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    std::string kind = a.size() > 1 ? a[1] : "car";
    static const std::vector<std::string> kinds = {"car", "truck", "bike", "tank", "trailer", "hover", "flyer"};
    if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) return fail("vehicle.spawn [car|truck|bike|tank|trailer|hover|flyer]");
    u32 planet = 0;
    dvec3 pos, fwd;
    Entity* pe = en.playing() && !en.players.empty() ? sc.get(en.players[0].entity) : nullptr;
    if (a.size() > 2 && en.playing()) pe = entArg(sc, a[2]);   // in front of another player (network tests)
    Character* ch = pe ? en.character(pe->id, false) : nullptr;
    if (pe && ch) {
      planet = pe->parent;
      pos = ch->position();
      Script* ps = pe->get<Script>();
      fwd = ps && ps->props.contains("q") ? dquat(ps->props["q"][0].get<double>(), ps->props["q"][1].get<double>(), ps->props["q"][2].get<double>(),
                                                  ps->props["q"][3].get<double>()) * dvec3(0, 0, -1)
                                          : dvec3(1, 0, 0);
    } else {
      planet = en.focusPlanet();
      Entity* p = sc.get(planet);
      if (!p || !p->get<Terrain>()) return fail("no planet near the camera");
      WorldXf xf = sc.world(p);
      dvec3 o = xf.toLocal(en.editorCam.pos), d = glm::inverse(xf.rot) * en.editorCam.forward(), hit;
      if (!p->get<Terrain>()->rt->raycast(o, d, 3000, hit)) hit = o + tangent(d, p->get<Terrain>()->rt->upAt(o), dvec3(1, 0, 0)) * 10.0;   // ahead of the camera
      pos = hit;
      fwd = d;
    }
    Entity* pl = sc.get(planet);
    Terrain* t = pl ? pl->get<Terrain>() : nullptr;
    if (!t) return fail("not on a planet");
    static const std::map<std::string, std::string> names = {{"car", "Car"}, {"truck", "Truck"}, {"bike", "Motorbike"}, {"tank", "Tank"},
                                                             {"trailer", "Trailer"}, {"hover", "Hovercraft"}, {"flyer", "Flyer"}};
    Entity* ce = sc.create(names.at(kind), planet);
    double length = 2.2, clearance = 1.0;
    if (kind == "hover") {
      HoverCraft* h = sc.add<HoverCraft>(ce);
      length = h->size.z, clearance = h->size.y + h->hoverHeight + 0.2;
    } else if (kind == "flyer") {
      Flyer* f = sc.add<Flyer>(ce);
      length = f->size.z, clearance = f->size.y + 0.3;
    } else {
      Vehicle* v = sc.add<Vehicle>(ce);
      preset(*v, kind);
      length = v->d.halfSize.z, clearance = v->d.suspMax + v->d.wheelRadius - v->d.wheelY + 0.25;
    }
    dvec3 up = t->rt->upAt(pos);
    fwd = tangent(fwd, up, tangent(dvec3(1, 0, 0), up, dvec3(0, 0, 1)));
    dvec3 at = pos + fwd * (ch ? length + 2.5 : 0.0);   // within reach: F gets in
    dvec3 g = t->rt->groundBelow(at);   // planets and flat worlds alike
    up = t->rt->upAt(g);
    double ground = t->p.shape == TerrainShape::Plane ? g.y : glm::length(g);
    ce->pos = g + up * clearance;
    ce->rot = glm::quatLookAt(tangent(fwd, up, fwd), up);   // -Z along fwd: square to the player
    if (kind != "trailer") {
      Script* s = sc.add<Script>(ce);
      s->behaviour = "Car";
      s->props["driver"] = 0;
      addDrivePrompt(sc, *ce);
    }
    vehicleDamageOnSpawn(sc, *ce, kind);   // vehicle_damage.h: dents and parts (project.json "vehicleDamage": false: none)
    return json{{"id", ce->id}, {"name", ce->name}, {"pos", {ce->pos.x, ce->pos.y, ce->pos.z}}, {"ground", ground}};
  });
  registerCommand("vehicle.info", "vehicle.info [entity]: the vehicle being driven (or the nearest): speed, rpm, gear, wheels", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : nullptr;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!e && pe) e = drivenBy(sc, pe->id);
    if (!e && pe) e = nearestCar(sc, pe->pos, pe->parent, 1e9);
    if (!e || !drivable(*e)) return fail("no vehicle");
    Entity* pl = sc.get(e->parent);
    Body* b = pl ? pl->get<Body>() : nullptr;
    Script* s = e->get<Script>();
    dvec3 up = vehicleUp(sc, *e);
    json j = {{"id", e->id}, {"name", e->name}, {"alive", driveBody(*e) != NO_BODY}, {"driver", s ? s->props.value("driver", 0u) : 0u},
              {"crashes", s ? s->props.value("crashes", 0) : 0}, {"lastCrash", s && s->props.contains("lastCrash") ? s->props["lastCrash"] : json()},
              {"speed", driveSpeed(*e)}, {"kmh", driveSpeed(*e) * 3.6f}, {"pos", {e->pos.x, e->pos.y, e->pos.z}},
              {"upright", glm::dot(e->rot * dvec3(0, 1, 0), up)}, {"altitude", glm::length(e->pos) - (b ? b->radius : 0.0)}};
    if (Vehicle* v = e->get<Vehicle>()) {
      const VehicleTelemetry& t = v->telemetry;
      json wheels = json::array();
      for (auto& w : t.wheels)
        wheels.push_back({{"contact", w.contact}, {"susp", w.suspension}, {"spin", w.angularVelocity}, {"slip", w.slipLong}, {"slipAngle", w.slipLat},
                          {"surface", w.surface >= 0 ? surface(w.surface).name : ""}});
      j.update(json{{"rpm", t.rpm}, {"gear", t.gear}, {"throttle", t.throttle}, {"steer", t.steer}, {"brake", t.brake}, {"handbrake", t.handbrake},
                    {"wheelsOnGround", t.wheelsOnGround}, {"wheels", wheels}, {"trailer", v->trailer}});
    }
    if (HoverCraft* h = e->get<HoverCraft>()) j["hoverAltitude"] = h->altitude, j["input"] = {h->in[0], h->in[1], h->in[2], h->in[3]};
    if (Flyer* f = e->get<Flyer>()) j["input"] = {f->in[0], f->in[1], f->in[2], f->in[3]};
    if (pl && pl->get<Terrain>() && pl->get<Terrain>()->p.shape == TerrainShape::Plane) {   // flat world: height over the ground
      dvec3 g = pl->get<Terrain>()->rt->groundBelow(e->pos);
      j["altitude"] = e->pos.y - g.y;
    }
    return j;
  });
  registerCommand("vehicle.enter", "vehicle.enter [entity]: the first player gets into a vehicle (default: the nearest)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!pe || !en.playing() || !pe->enabled) return fail("not playing, or already driving");
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : nearestCar(sc, pe->pos, pe->parent, 1e9);
    Script* s = e ? e->get<Script>() : nullptr;
    if (!e || !s || s->behaviour != "Car" || s->props.value("driver", 0u)) return fail("no free car");
    if (net::role() == NetRole::Client) {   // the server hands it over
      net::rpc(0, "vehicle.enter", json{{"car", e->id}, {"player", pe->id}});
      return json{{"asked", e->name}};
    }
    enterVehicle(sc, *e, *s, *pe, 0);
    return json{{"driving", e->name}};
  });
  registerCommand("vehicle.exit", "vehicle.exit: the first player gets out", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = en.players.empty() ? nullptr : drivenBy(sc, en.players[0].entity);
    if (!e) return fail("not driving");
    exitVehicle(sc, *e, *e->get<Script>());
    return json("out");
  });
  registerCommand("vehicle.flip", "vehicle.flip [entity]: put a vehicle back on its wheels (the driven or nearest one)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : pe ? drivenBy(sc, pe->id) : nullptr;
    if (!e && pe) e = nearestCar(sc, pe->pos, pe->parent, 1e9);
    if (!e) return fail("no vehicle");
    bool done = vehicleFlip(*e, true);
    return json{{"flipped", done}, {"name", e->name}};
  });
  registerCommand("vehicle.hitch", "vehicle.hitch [trailer]: hitch a trailer behind the driven (or nearest) car; with none near, one is made", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    Entity* car = pe ? drivenBy(sc, pe->id) : nullptr;
    if (!car && pe) car = nearestCar(sc, pe->pos, pe->parent, 1e9);
    Vehicle* cv = car ? car->get<Vehicle>() : nullptr;
    if (!cv || cv->trailer) return fail("no car to hitch to");
    Entity* tr = a.size() > 1 ? entArg(sc, a[1]) : nullptr;
    if (!tr)
      for (auto& [id, e] : sc.entities())
        if (Vehicle* v = e->get<Vehicle>(); v && v->trailer && e->parent == car->parent && !e->get<Joint>() && glm::distance(e->pos, car->pos) < 25) tr = e.get();
    if (!tr) {
      tr = sc.create("Trailer", car->parent);
      preset(*sc.add<Vehicle>(tr), "trailer");
    }
    Vehicle* tv = tr->get<Vehicle>();
    if (!tv) return fail("not a trailer");
    // the tow ball behind the car, the trailer's drawbar on it, both square to the car
    dvec3 back = car->rot * dvec3(0, 0, 1);
    dvec3 ball = car->pos + car->rot * dvec3(0, -cv->d.halfSize.y * 0.6, cv->d.halfSize.z + 0.35);
    double bar = tv->d.halfSize.z + 0.9;
    tr->rot = car->rot;
    tr->pos = ball + back * bar + vehicleUp(sc, *car) * (double)(cv->d.halfSize.y * 0.6 + 0.05);
    if (BodyId b = driveBody(*tr); b != NO_BODY) physics().setTransform(b, tr->pos, tr->rot), physics().setVelocity(b, physics().velocity(driveBody(*car)));
    Joint* j = tr->get<Joint>() ? tr->get<Joint>() : sc.add<Joint>(tr);
    j->type = JointType::Cone;   // a ball hitch: free to turn and pitch, not to fold up
    j->other = (int)car->id;
    j->anchor = vec3(0, -tv->d.halfSize.y * 0.6f - 0.05f, -(float)bar);
    j->axis = vec3(0, 0, 1);
    j->limits = true;
    j->limitMax = 75;
    j->broken = false;
    if (j->id != NO_JOINT && j->gen == physics().generation()) physics().removeJoint(j->id);
    j->id = NO_JOINT;
    return json{{"trailer", tr->id}, {"car", car->id}};
  });
}
