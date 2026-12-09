// vehicles.cpp: driving (game module). The "Car" behaviour goes on Vehicle entities:
//   walk up to one and press F (pad B) to get in; W/S or the triggers drive (S brakes first, then reverses), A/D or the
//   left stick steer, Space (pad X) is the handbrake, F again gets out (on the driver's side). The player is disabled
//   while driving and rides along with the car; the chase camera swings behind the car, the mouse / right stick orbit it.
// Commands: vehicle.spawn [car|truck|bike|tank] (in front of the player, or of the editor camera), vehicle.info [entity],
// vehicle.enter [entity], vehicle.exit. Built into the engine (registerVehicleBehaviours), so every project can drive.
#include <SDL.h>

#include <algorithm>

#include "kosmos.h"

namespace kosmos {
void registerVehicleBehaviours(Engine* en);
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
    v.gears = "4.0 2.6 1.6 1.0";   // ~45 km/h flat out
    v.color = vec3(0.33f, 0.38f, 0.22f);
  }
}

struct DriveInput {
  float throttle = 0, steer = 0, handbrake = 0;
  bool toggle = false;
  vec2 look{0};
};

DriveInput readDrive(Engine& en, const LocalPlayer& lp) {
  DriveInput d;
  Input& in = en.input;
  if (lp.pad < 0) {
    if (!en.gameInput) return d;
    auto k = [&](SDL_Scancode a, SDL_Scancode b) { return in.down(a) || in.down(b) ? 1.0f : 0.0f; };
    d.throttle = k(SDL_SCANCODE_W, SDL_SCANCODE_UP) - k(SDL_SCANCODE_S, SDL_SCANCODE_DOWN);
    d.steer = k(SDL_SCANCODE_D, SDL_SCANCODE_RIGHT) - k(SDL_SCANCODE_A, SDL_SCANCODE_LEFT);
    d.handbrake = in.down(SDL_SCANCODE_SPACE) ? 1.0f : 0.0f;
    d.toggle = in.pressed(SDL_SCANCODE_F);
    d.look = in.mouseDelta * settings().value("mouseSensitivity", 0.12f) * 0.0174533f;
    return d;
  }
  if (lp.pad >= (int)in.pads.size()) return d;
  Gamepad& p = in.pads[lp.pad];
  d.throttle = p.axis[PAD_RT] - p.axis[PAD_LT];
  d.steer = p.axis[PAD_LX];
  d.handbrake = p.btn[PAD_X] ? 1.0f : 0.0f;
  d.toggle = p.pressed(PAD_B);
  d.look = vec2(p.axis[PAD_RX], p.axis[PAD_RY]) * (float)en.dt * 2.6f;
  return d;
}

// "up" at a point of the frame an entity lives in: radial on planets, the terrain's y on flat worlds
dvec3 upIn(Scene& sc, u32 frame, dvec3 local) {
  Entity* f = sc.get(frame);
  if (Terrain* t = f ? f->get<Terrain>() : nullptr) return t->rt->upAt(local);
  return glm::length(local) > 1e-6 ? glm::normalize(local) : dvec3(0, 1, 0);
}

dvec3 tangent(dvec3 v, dvec3 up, dvec3 fallback) {
  dvec3 t = v - up * glm::dot(v, up);
  return glm::length(t) > 1e-6 ? glm::normalize(t) : fallback;
}

void enterCar(Scene& sc, Entity& car, Script& s, Entity& pe, int local) {
  Character* ch = engine().character(pe.id, false);
  if (!ch) return;
  s.props["driver"] = pe.id;
  s.props["local"] = local;
  s.props["camYaw"] = 0.0;
  s.props.erase("camDir");
  s.props["steerSmooth"] = 0.0;
  ch->setEnabled(false);
  pe.enabled = false;
  g_toggleFrame = engine().frame;
  KLOG("%s got into %s", pe.name.c_str(), car.name.c_str());
}

void exitCar(Scene& sc, Entity& car, Script& s) {
  Engine& en = engine();
  Entity* pe = sc.get(s.props.value("driver", 0u));
  s.props["driver"] = 0;
  g_toggleFrame = en.frame;
  Vehicle* v = car.get<Vehicle>();
  if (v) v->drive(0, 0, 0, 1);
  Character* ch = pe ? en.character(pe->id, false) : nullptr;
  if (!pe || !ch) return;
  dvec3 up = upIn(en.scene, car.parent, car.pos), right = car.rot * dvec3(1, 0, 0);
  double side = (v ? v->d.halfSize.x : 1.0) + 0.8;
  // driver's side first, then the other side, then the roof
  dvec3 spots[3] = {car.pos - right * side + up * 0.4, car.pos + right * side + up * 0.4, car.pos + up * ((v ? v->d.halfSize.y : 1.0) + 1.4)};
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
  ch->setPosition(out);
  ch->setEnabled(true);
  if (v && v->alive()) ch->setVelocity(physics().velocity(v->body));
  pe->enabled = true;
  pe->pos = out;
  if (Script* ps = pe->get<Script>()) {   // face the way the car faces
    dquat q = car.rot;
    ps->props["q"] = {q.w, q.x, q.y, q.z};
    ps->props["pitch"] = -0.15;
  }
  KLOG("%s got out of %s", pe->name.c_str(), car.name.c_str());
}

void carStart(Scene&, Entity&, Script& s) {
  if (!s.props.contains("driver")) s.props["driver"] = 0;
}

void carUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  Vehicle* v = e.get<Vehicle>();
  if (!v) return;
  u32 driver = s.props.value("driver", 0u);
  if (!driver) {
    v->drive(0, 0, 0, 1);   // parked
    if (dt <= 0 || en.frame == g_toggleFrame) return;
    for (auto& lp : en.players) {   // someone close presses F: in they get
      Entity* pe = sc.get(lp.entity);
      Character* ch = pe ? en.character(pe->id, false) : nullptr;
      if (!pe || !ch || !pe->enabled || pe->parent != e.parent) continue;
      if (glm::distance(ch->position(), e.pos) > glm::length(v->d.halfSize) + 2.5) continue;
      if (readDrive(en, lp).toggle) {
        enterCar(sc, e, s, *pe, lp.index);
        return;
      }
    }
    return;
  }
  Entity* pe = sc.get(driver);
  Character* ch = pe ? en.character(driver, false) : nullptr;
  int local = s.props.value("local", 0);
  if (!pe || !ch || local >= (int)en.players.size()) {
    s.props["driver"] = 0;
    return;
  }
  DriveInput in = dt > 0 ? readDrive(en, en.players[local]) : DriveInput{};
  if (in.toggle && en.frame != g_toggleFrame) {
    exitCar(sc, e, s);
    return;
  }
  // S brakes while rolling forward, then reverses (and W the other way round)
  float speed = v->telemetry.speed, th = in.throttle, br = 0;
  if (th < 0 && speed > 1.0f) br = -th, th = 0;
  else if (th > 0 && speed < -1.0f) br = th, th = 0;
  // smooth, speed-sensitive steering (keys are all-or-nothing)
  double st = s.props.value("steerSmooth", 0.0), target = in.steer / (1.0 + std::abs(speed) * 0.04);
  double rate = (std::abs(target) < std::abs(st) ? 5.0 : 3.0) * dt;
  st += std::clamp(target - st, -rate, rate);
  s.props["steerSmooth"] = st;
  v->drive(th, (float)st, br, in.handbrake);
  // the driver rides along (terrain detail and colliders follow players)
  ch->setPosition(e.pos + upIn(engine().scene, e.parent, e.pos) * 0.8);
  pe->pos = ch->position();
  // orbit the camera with the mouse; it swings back behind the car when driving
  double yaw = s.props.value("camYaw", 0.0) - in.look.x, pitch = std::clamp(s.props.value("camPitch", 0.22) + in.look.y, -0.2, 1.2);
  if (std::abs(th) > 0.1f && glm::length(in.look) < 1e-4f) yaw *= std::exp(-dt * 1.5);
  s.props["camYaw"] = yaw;
  s.props["camPitch"] = pitch;
}

void carLate(Scene& sc, Entity& e, Script& s, double dt) {   // chase camera, after physics moved the car
  Engine& en = engine();
  Vehicle* v = e.get<Vehicle>();
  int local = s.props.value("local", 0);
  if (!v || !s.props.value("driver", 0u) || local >= (int)en.players.size()) return;
  Entity* planet = sc.get(e.parent);
  if (!planet) return;
  LocalPlayer& lp = en.players[local];
  WorldXf pxf = sc.world(planet);
  dvec3 up = upIn(sc, e.parent, e.pos);
  dvec3 fwd = tangent(e.rot * dvec3(0, 0, -1), up, tangent(dvec3(0, 0, -1), up, dvec3(1, 0, 0)));
  dvec3 dir = fwd;   // the camera's heading follows the car's, a little late (swings in turns)
  if (s.props.contains("camDir")) {
    auto& c = s.props["camDir"];
    dir = tangent(dvec3(c[0].get<double>(), c[1].get<double>(), c[2].get<double>()), up, fwd);
    double k = 1.0 - std::exp(-dt * 4.0);
    dir = tangent(glm::mix(dir, fwd, k), up, fwd);
  }
  s.props["camDir"] = {dir.x, dir.y, dir.z};
  double yaw = s.props.value("camYaw", 0.0), pitch = s.props.value("camPitch", 0.22);
  dvec3 d = glm::angleAxis(yaw, up) * dir;
  double size = glm::length(v->d.halfSize);
  double dist = 3.5 + size * 1.6;
  dvec3 look = e.pos + up * (v->d.halfSize.y + 0.9);
  dvec3 cam = look - d * (dist * std::cos(pitch)) + up * (dist * std::sin(pitch));
  RayHit h;   // keep the camera out of the ground and walls
  QueryFilter f;
  f.ignore = v->body;
  f.layers = layerBit(PhysLayer::Static);
  dvec3 to = cam - look;
  if (physics().raycast(look, vec3(to), glm::length(to) + 0.3, h, f)) cam = look + glm::normalize(to) * std::max(0.5, h.dist - 0.3);
  lp.cam.pos = pxf.toWorld(cam);
  lp.cam.rot = glm::quatLookAt(glm::normalize(pxf.toWorld(look) - lp.cam.pos), pxf.rot * up);
  lp.cam.fovY = glm::radians(settings().value("fov", 75.0f));
  lp.cam.nearZ = 0.05f;
}

// physics events (Behaviour::contact): hard hits count as crashes and shake the driver's pad
void carContact(Scene& sc, Entity& e, Script& s, const ContactEvent& ev) {
  if (ev.kind != ContactKind::Hit || ev.impulse < 4000) return;
  s.props["crashes"] = s.props.value("crashes", 0) + 1;
  s.props["lastCrash"] = {{"impulse", ev.impulse}, {"speed", ev.speed}, {"with", sc.get((u32)ev.userB) ? sc.get((u32)ev.userB)->name : ""}};
  int local = s.props.value("local", 0);
  Engine& en = engine();
  if (s.props.value("driver", 0u) && local < (int)en.players.size()) {
    int pad = en.players[local].pad;
    if (pad >= 0 && pad < (int)en.input.pads.size()) en.input.pads[pad].rumble(0.8f, 0.8f, 250);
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

// the car a player drives, or 0
Entity* drivenBy(Scene& sc, u32 player) {
  for (auto& [id, e] : sc.entities())
    if (Script* s = e->get<Script>(); s && s->behaviour == "Car" && e->get<Vehicle>() && player && s->props.value("driver", 0u) == player) return e.get();
  return nullptr;
}
Entity* nearestCar(Scene& sc, dvec3 pos, u32 frame, double maxDist) {
  Entity* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (e->get<Vehicle>() && e->parent == frame) {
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
    if (near && near->get<Script>() && near->get<Script>()->behaviour == "Car") {
      std::string t = strf("F  drive the %s", near->name.c_str());
      ImVec2 ts = ImGui::CalcTextSize(t.c_str());
      ImVec2 p(r.x + r.z * 0.5f - ts.x * 0.5f, r.y + r.w * 0.5f + 40);
      dl->AddRectFilled(ImVec2(p.x - 10, p.y - 5), ImVec2(p.x + ts.x + 10, p.y + ts.y + 5), dim, 6);
      dl->AddText(p, white, t.c_str());
    }
    return;
  }
  Vehicle* v = car->get<Vehicle>();
  const VehicleTelemetry& t = v->telemetry;
  float w = 230, h = 112;
  ImVec2 a(r.x + r.z - w - 24, r.y + r.w - h - 90), b(a.x + w, a.y + h);
  dl->AddRectFilled(a, b, dim, 8);
  std::string gear = t.gear < 0 ? "R" : t.gear == 0 ? "N" : std::to_string(t.gear);
  ImFont* big = en.bigFont ? en.bigFont : ImGui::GetFont();
  dl->AddText(big, big->FontSize, ImVec2(a.x + 14, a.y + 6), white, strf("%.0f", std::abs(t.speed) * 3.6f).c_str());
  dl->AddText(ImVec2(a.x + 120, a.y + 18), white, "km/h");
  dl->AddText(ImVec2(a.x + 175, a.y + 10), accent, gear.c_str());
  float rpm01 = std::clamp(t.rpm / std::max(1.0f, v->d.maxRpm), 0.0f, 1.0f);
  dl->AddRectFilled(ImVec2(a.x + 14, a.y + 62), ImVec2(a.x + w - 14, a.y + 72), IM_COL32(60, 64, 76, 200), 3);
  dl->AddRectFilled(ImVec2(a.x + 14, a.y + 62), ImVec2(a.x + 14 + (w - 28) * rpm01, a.y + 72), rpm01 > 0.85f ? IM_COL32(255, 80, 60, 255) : accent, 3);
  dl->AddText(ImVec2(a.x + 14, a.y + 80), white, strf("%.0f rpm   %d/%d wheels down%s", t.rpm, t.wheelsOnGround, (int)t.wheels.size(), t.handbrake > 0.5f ? "   (P)" : "").c_str());
  std::string help = "W/S drive  A/D steer  Space handbrake  F get out  mouse look";
  ImVec2 hs = ImGui::CalcTextSize(help.c_str());
  dl->AddText(ImVec2(r.x + r.z * 0.5f - hs.x * 0.5f, r.y + 46), white, help.c_str());
}

json fail(const std::string& m) { return json{{"error", m}}; }

Entity* entArg(Scene& sc, const std::string& s) {
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
  return sc.find(s);
}

}  // namespace

// declared inside kosmos_game_load (an extern "C" function), so it has C linkage
void kosmos::registerVehicleBehaviours(Engine* en) {
  registerBehaviour({"Car", "A drivable vehicle: F to get in/out, WASD drive, Space handbrake, chase camera.", carStart, nullptr, carUpdate,
                     carContact, carLate});
  registerBehaviour({"Checkpoint", "A trigger zone (RigidBody, isSensor on): counts who enters and leaves.", nullptr, nullptr, nullptr,
                     checkpointContact, nullptr});
  en->addHud(hud);
  registerCommand("vehicle.spawn", "vehicle.spawn [car|truck|bike|tank]: a vehicle in front of the player (or the editor camera)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    std::string kind = a.size() > 1 ? a[1] : "car";
    if (kind != "car" && kind != "truck" && kind != "bike" && kind != "tank") return fail("vehicle.spawn [car|truck|bike|tank]");
    u32 planet = 0;
    dvec3 pos, fwd;
    Entity* pe = en.playing() && !en.players.empty() ? sc.get(en.players[0].entity) : nullptr;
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
    Entity* ce = sc.create(kind == "car" ? "Car" : kind == "truck" ? "Truck" : kind == "bike" ? "Motorbike" : "Tank", planet);
    Vehicle* v = sc.add<Vehicle>(ce);
    preset(*v, kind);
    dvec3 up = t->rt->upAt(pos);
    fwd = tangent(fwd, up, tangent(dvec3(1, 0, 0), up, dvec3(0, 0, 1)));
    dvec3 at = pos + fwd * (ch ? v->d.halfSize.z + 2.5 : 0.0);   // within reach: F gets in
    dvec3 g = t->rt->groundBelow(at);   // planets and flat worlds alike
    up = t->rt->upAt(g);
    double ground = t->p.shape == TerrainShape::Plane ? g.y : glm::length(g);
    double clearance = v->d.suspMax + v->d.wheelRadius - v->d.wheelY + 0.25;
    ce->pos = g + up * clearance;
    ce->rot = glm::quatLookAt(tangent(fwd, up, fwd), up);   // -Z along fwd: square to the player
    Script* s = sc.add<Script>(ce);
    s->behaviour = "Car";
    s->props["driver"] = 0;
    return json{{"id", ce->id}, {"name", ce->name}, {"pos", {ce->pos.x, ce->pos.y, ce->pos.z}}, {"ground", ground}};
  });
  registerCommand("vehicle.info", "vehicle.info [entity]: the vehicle being driven (or the nearest): speed, rpm, gear, wheels", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : nullptr;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!e && pe) e = drivenBy(sc, pe->id);
    if (!e && pe) e = nearestCar(sc, pe->pos, pe->parent, 1e9);
    Vehicle* v = e ? e->get<Vehicle>() : nullptr;
    if (!v) return fail("no vehicle");
    const VehicleTelemetry& t = v->telemetry;
    Entity* pl = sc.get(e->parent);
    Body* b = pl ? pl->get<Body>() : nullptr;
    json wheels = json::array();
    for (auto& w : t.wheels) wheels.push_back({{"contact", w.contact}, {"susp", w.suspension}, {"spin", w.angularVelocity}, {"slip", w.slipLong}});
    Script* s = e->get<Script>();
    return json{{"id", e->id}, {"name", e->name}, {"alive", v->alive()}, {"driver", s ? s->props.value("driver", 0u) : 0u},
                {"crashes", s ? s->props.value("crashes", 0) : 0}, {"lastCrash", s && s->props.contains("lastCrash") ? s->props["lastCrash"] : json()},
                {"speed", t.speed}, {"kmh", t.speed * 3.6f}, {"rpm", t.rpm}, {"gear", t.gear}, {"throttle", t.throttle}, {"steer", t.steer},
                {"brake", t.brake}, {"handbrake", t.handbrake}, {"wheelsOnGround", t.wheelsOnGround}, {"wheels", wheels},
                {"pos", {e->pos.x, e->pos.y, e->pos.z}}, {"altitude", glm::length(e->pos) - (b ? b->radius : 0.0)}};
  });
  registerCommand("vehicle.enter", "vehicle.enter [entity]: the first player gets into a vehicle (default: the nearest)", [](auto& a) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* pe = en.players.empty() ? nullptr : sc.get(en.players[0].entity);
    if (!pe || !en.playing() || !pe->enabled) return fail("not playing, or already driving");
    Entity* e = a.size() > 1 ? entArg(sc, a[1]) : nearestCar(sc, pe->pos, pe->parent, 1e9);
    Script* s = e ? e->get<Script>() : nullptr;
    if (!e || !s || s->behaviour != "Car" || s->props.value("driver", 0u)) return fail("no free car");
    enterCar(sc, *e, *s, *pe, 0);
    return json{{"driving", e->name}};
  });
  registerCommand("vehicle.exit", "vehicle.exit: the first player gets out", [](auto&) {
    Engine& en = engine();
    Scene& sc = en.scene;
    Entity* e = en.players.empty() ? nullptr : drivenBy(sc, en.players[0].entity);
    if (!e) return fail("not driving");
    exitCar(sc, *e, *e->get<Script>());
    return json("out");
  });
}
