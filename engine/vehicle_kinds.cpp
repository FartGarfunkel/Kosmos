// vehicle_kinds.cpp: HoverCraft and Flyer (physics_components.h), the drivable-anything helpers (driveApply...) and
// vehicleFlip. Both kinds are a dynamic box on the Vehicle layer pushed by forces before every fixed physics step (a
// step hook on the main thread), under the planet's gravity, so they work round planets and on flat worlds, and the
// same commands drive them offline and over the network.
// The hovercraft's stabilisers follow Torque3D's HoverVehicle::updateForces (Engine/source/T3D/vehicles/hoverVehicle.cpp,
// MIT, Copyright (c) 2012 GarageGames, LLC): spring-and-damper points under the hull that push off the ground or the
// water, gyro drag, and a turn toward the ground's normal; here four corner points (steadier on rough voxel ground).
#include <algorithm>

#include "app.h"
#include "environment.h"
#include "physics_components.h"

namespace kosmos {

namespace {

constexpr u32 kGround = (1u << (u32)PhysLayer::Static) | (1u << (u32)PhysLayer::Dynamic) | (1u << (u32)PhysLayer::Vehicle);

dvec3 flatten(dvec3 v, dvec3 up) { return v - up * glm::dot(v, up); }
dvec3 unitOr(dvec3 v, dvec3 fb) { return glm::length(v) > 1e-6 ? glm::normalize(v) : fb; }

// the air's motion at a point of the active frame (frame space): the wind (environment.h)
dvec3 windHere(dvec3 p) {
  Scene& sc = engine().scene;
  WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
  return glm::inverse(fx.rot) * env::windAt(fx.toWorld(p));
}

// the craft's up from gravity (no gravity: its own up)
dvec3 gravityUp(dvec3 p, dvec3 fallback, double& gl) {
  dvec3 g = physics().gravityAt(p);
  gl = glm::length(g);
  return gl > 1e-6 ? -g / gl : fallback;
}

void hoverForces(HoverCraft& H, float h) {
  Physics& P = physics();
  BodyId b = H.body;
  dvec3 p;
  dquat q;
  if (!P.transform(b, p, q)) return;
  double gl;
  dvec3 upB = q * dvec3(0, 1, 0), fwdB = q * dvec3(0, 0, -1);
  dvec3 upG = gravityUp(p, upB, gl);
  float m = std::max(1.0f, H.mass);
  vec3 v = P.velocity(b), w = P.angularVelocity(b);
  // stabilisers: four springs under the corners hold the hull hoverHeight off the ground (or the water)
  float hh = std::max(0.1f, H.hoverHeight), K = std::max(0.2f, H.spring) * m * (float)std::max(gl, 1.0) / hh;
  float reach = hh * (1 + 1 / std::max(0.2f, H.spring));   // where a spring stops pushing
  float c = H.damping * 2 * std::sqrt(K / 4 * m / 4);
  float alt = 0;
  int touching = 0;
  for (int i = 0; i < 4; i++) {
    dvec3 local((i & 1) ? H.size.x * 0.85 : -H.size.x * 0.85, -H.size.y, (i & 2) ? H.size.z * 0.85 : -H.size.z * 0.85);
    dvec3 corner = p + q * local;
    double d = reach + 1;
    RayHit hit;
    QueryFilter f;
    f.layers = kGround;
    f.ignore = b;
    if (P.raycast(corner, vec3(-upB), reach + 1, hit, f)) d = hit.dist;
    WaterSample ws;
    if (H.overWater && P.waterAt(corner, ws)) d = std::min(d, std::max(0.0, -ws.depth));   // the water's surface carries it too
    alt += (float)std::min(d, (double)reach + 1);
    if (d >= reach) continue;
    touching++;
    vec3 r = vec3(corner - p);
    float vp = glm::dot(v + glm::cross(w, r), vec3(upB));
    float force = K / 4 * (float)(reach - d) - c * vp;
    if (force > 0) P.addForceAt(b, vec3(upB) * force, corner);
  }
  H.altitude = alt / 4;
  // drive: thrust along the ground, sideways grip, drag, braking when let go
  dvec3 fwd = unitOr(flatten(fwdB, upG), fwdB), right = glm::cross(fwd, upG);
  float th = H.in[0], steer = H.in[1], br = H.in[2], hb = H.in[3];
  dvec3 vFlat = flatten(dvec3(v), upG);
  double fwdSpeed = glm::dot(vFlat, fwd);
  dvec3 F = fwd * (double)(m * (th > 0 ? th * H.thrust : th * H.reverse));
  F -= fwd * (std::clamp(fwdSpeed * 2.0, -1.0, 1.0) * br * H.thrust * m);   // braking works against the motion
  F -= right * (glm::dot(vFlat, right) * m * H.grip * (touching ? 1.0 : 0.3));
  F -= (dvec3(v) - windHere(p)) * (double)(m * H.drag);   // drag against the air (the wind pushes it)
  if (th == 0 && br == 0) F -= vFlat * (double)(m * 0.25);
  if (hb > 0) F -= vFlat * (double)(m * 2.5 * hb);
  P.addForce(b, vec3(F));
  // turning about its up, gyro drag on the rest, and a gentle push back upright
  float turnDir = fwdSpeed < -1 ? -1.0f : 1.0f;
  float wantYaw = -steer * H.turnRate * turnDir;
  vec3 wUp = vec3(upB) * glm::dot(w, vec3(upB));
  vec3 torque = vec3(upB) * ((wantYaw - glm::dot(w, vec3(upB))) * 4.0f) - (w - wUp) * 1.5f + vec3(glm::cross(upB, upG)) * 4.0f;
  P.addTorque(b, P.inertiaTimes(b, torque));
}

void flyerForces(Flyer& Fl, float h) {
  Physics& P = physics();
  BodyId b = Fl.body;
  dvec3 p;
  dquat q;
  if (!P.transform(b, p, q)) return;
  double gl;
  dvec3 upG = gravityUp(p, q * dvec3(0, 1, 0), gl);
  dvec3 g = physics().gravityAt(p);
  float m = std::max(1.0f, Fl.mass);
  vec3 v = P.velocity(b), w = P.angularVelocity(b);
  // the heading it holds, turned by the stick (kept level with the ground below)
  dvec3 aim = Fl.headingSet ? dvec3(std::cos(Fl.heading), 0, std::sin(Fl.heading)) : q * dvec3(0, 0, -1);
  if (!Fl.headingSet) {
    aim = unitOr(flatten(aim, dvec3(0, 1, 0)), dvec3(0, 0, -1));
    Fl.heading = std::atan2(aim.z, aim.x);
    Fl.headingSet = true;
  }
  Fl.heading -= (double)(Fl.in[1] * Fl.turnRate * h);
  // (the heading is an angle in the frame's x/z; on a planet it is carried onto the local horizon)
  dvec3 fwd = unitOr(flatten(dvec3(std::cos(Fl.heading), 0, std::sin(Fl.heading)), upG), unitOr(flatten(q * dvec3(0, 0, -1), upG), dvec3(1, 0, 0)));
  // the velocity it wants: forward/back on the throttle, up/down on lift; the engines get it there (capped), plus
  // whatever holds it up against gravity
  dvec3 vWant = fwd * (double)(Fl.in[0] * Fl.maxSpeed) + upG * (double)(Fl.in[2] * Fl.climbSpeed);
  if (Fl.in[3] > 0) vWant *= 1.0 - Fl.in[3];
  dvec3 a = (vWant - dvec3(v)) * (double)Fl.response;
  if (glm::length(a) > Fl.accel) a = glm::normalize(a) * (double)Fl.accel;
  dvec3 wind = windHere(p);
  P.addForce(b, vec3((a - g + (wind - dvec3(v)) * 0.06) * (double)m));   // (the air drags it toward the wind: gusts push it about)
  // rotor wash on the ground under it while it hovers low: grass, dust and cloth feel it
  if (glm::length(dvec3(v)) < 15 && Fl.in[3] < 0.5f) {
    RayHit hit;
    QueryFilter f;
    f.layers = kGround;
    f.ignore = b;
    if (P.raycast(p, vec3(-upG), 14, hit, f) && Fl.washT <= 0) {
      Scene& sc = engine().scene;
      WorldXf fx = sc.activeFrame ? sc.world(sc.activeFrame) : WorldXf{};
      env::addWindSource(fx.toWorld(hit.pos), std::max(4.0f, glm::length(Fl.size) * 2.0f), (float)(10.0 * (1.0 - hit.dist / 14.0) + 3.0), 0.5f);
      Fl.washT = 0.2f;
    }
  }
  Fl.washT -= h;
  // attitude: level, tilted toward the push, nose on the heading
  dvec3 aH = flatten(a, upG);
  dvec3 upT = glm::normalize(upG + aH * (double)(Fl.tilt / std::max(1.0f, Fl.accel)));
  dvec3 fT = unitOr(flatten(fwd, upT), fwd);
  dquat tgt = glm::quatLookAt(fT, upT);
  dquat err = glm::normalize(tgt * glm::inverse(q));
  if (err.w < 0) err = -err;
  double ang = 2 * std::acos(std::clamp(err.w, -1.0, 1.0));
  dvec3 axis = ang > 1e-5 ? glm::normalize(dvec3(err.x, err.y, err.z)) : dvec3(0);
  vec3 wantW = vec3(axis * ang * 5.0);
  P.addTorque(b, P.inertiaTimes(b, (wantW - w) * 8.0f));
}

int g_hook = 0;
u32 g_hookGen = 0;

// a body for a hover/flyer (play, direct child of the active frame)
template <class T>
void syncBody(Scene& s, Entity& e, T& c, float halfH) {
  Physics& P = physics();
  u32 gen = P.generation();
  if (c.gen != gen) c.body = NO_BODY, c.gen = gen;
  if (c.body != NO_BODY && !P.exists(c.body)) c.body = NO_BODY;
  if (c.body == NO_BODY) {
    if (!s.playing || !e.enabled || e.parent != s.activeFrame) return;
    BodyDesc d;
    vec3 hs = glm::max(c.size, vec3(0.1f));
    d.shape = makeBoxShape(hs);
    d.pos = e.pos;
    d.rot = e.rot;
    d.motion = Motion::Dynamic;
    d.density = c.mass / (8 * hs.x * hs.y * hs.z);
    d.friction = 0.4f;
    d.restitution = 0.1f;
    d.layer = PhysLayer::Vehicle;
    d.user = e.id;
    c.body = P.add(d);
    (void)halfH;
    return;
  }
  if (simulatedHere(e)) P.drawTransform(c.body, e.pos, e.rot), applyDrawOffset(e, engine().dt);
  else {
    P.setTransform(c.body, e.pos, e.rot, false);
    P.setVelocity(c.body, vec3(0));
  }
  s.physicsViewers.push_back({s.activeFrame, e.pos});
}

}  // namespace

// ---- components -------------------------------------------------------------------------------------------------------
void HoverCraft::onRemove(Scene&) {
  if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
  body = NO_BODY;
}
void HoverCraft::onEdited(Scene& s, const Field& f) { onRemove(s), (void)f; }
void Flyer::onRemove(Scene&) {
  if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
  body = NO_BODY;
}
void Flyer::onEdited(Scene& s, const Field& f) { onRemove(s), (void)f; }

static void boxDraw(const WorldXf& xf, FrameScene& fs, u64 id, vec3 c, quat r, vec3 half, vec4 tint, bool ball = false) {
  MeshDraw m;
  m.mesh = ball ? renderer().unitSphere() : renderer().unitBox();
  m.pos = xf.toWorld(dvec3(c));
  m.rot = glm::normalize(xf.rot * dquat(r));
  m.scale = half;
  m.tint = tint;
  m.entity = id;
  fs.meshes.push_back(m);
}
void HoverCraft::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  u64 id = entity ? entity->id : 0;
  const quat I(1, 0, 0, 0);
  vec4 paint(color, 1), dark(0.08f, 0.08f, 0.09f, 1);
  boxDraw(xf, fs, id, vec3(0, 0.1f, 0), I, size * vec3(1, 0.7f, 1), paint);
  boxDraw(xf, fs, id, vec3(0, -size.y * 0.55f, 0), I, vec3(size.x * 1.05f, size.y * 0.45f, size.z * 1.05f), dark);   // the skirt
  boxDraw(xf, fs, id, vec3(0, size.y * 0.9f, size.z * 0.15f), I, vec3(size.x * 0.6f, size.y * 0.5f, size.z * 0.35f), vec4(0.12f, 0.15f, 0.19f, 1));
  boxDraw(xf, fs, id, vec3(0, size.y * 1.2f, size.z * 0.85f), I, vec3(size.x * 0.7f, size.y * 0.9f, 0.08f), dark);   // the fan
}
void Flyer::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  u64 id = entity ? entity->id : 0;
  const quat I(1, 0, 0, 0);
  vec4 paint(color, 1), dark(0.1f, 0.1f, 0.12f, 1), glass(0.12f, 0.16f, 0.22f, 1);
  boxDraw(xf, fs, id, vec3(0), I, size * vec3(0.55f, 1, 1), paint);
  boxDraw(xf, fs, id, vec3(0, size.y * 0.6f, -size.z * 0.45f), I, vec3(size.x * 0.42f, size.y * 0.55f, size.z * 0.35f), glass);
  for (int i = 0; i < 4; i++) {   // four rotor pods
    vec3 c((i & 1) ? size.x : -size.x, size.y * 0.3f, (i & 2) ? size.z * 0.6f : -size.z * 0.6f);
    boxDraw(xf, fs, id, c, I, vec3(size.x * 0.32f, 0.06f, size.x * 0.32f), dark, true);
  }
}

// ---- driving anything ---------------------------------------------------------------------------------------------------
BodyId driveBody(const Entity& e) {
  u32 gen = physics().generation();
  if (auto* v = e.get<Vehicle>(); v && v->alive()) return v->body;
  if (auto* h = e.get<HoverCraft>(); h && h->body != NO_BODY && h->gen == gen) return h->body;
  if (auto* f = e.get<Flyer>(); f && f->body != NO_BODY && f->gen == gen) return f->body;
  return NO_BODY;
}
bool drivable(const Entity& e) { return e.get<Vehicle>() || e.get<HoverCraft>() || e.get<Flyer>(); }
void driveApply(Entity& e, const DriveCmd& c) {
  if (auto* v = e.get<Vehicle>()) {
    v->drive(c.throttle, c.steer, c.brake, c.handbrake);
    return;
  }
  BodyId b = driveBody(e);
  if (auto* h = e.get<HoverCraft>()) h->in[0] = c.throttle, h->in[1] = c.steer, h->in[2] = c.brake, h->in[3] = c.handbrake;
  if (auto* f = e.get<Flyer>()) f->in[0] = std::clamp(c.throttle - c.brake, -1.0f, 1.0f), f->in[1] = c.steer, f->in[2] = c.lift, f->in[3] = c.handbrake;
  if (b != NO_BODY && (c.throttle != 0 || c.steer != 0 || c.lift != 0 || c.brake != 0)) physics().setVelocity(b, physics().velocity(b));   // (wakes it)
}
float driveSpeed(const Entity& e) {
  if (auto* v = e.get<Vehicle>()) return v->telemetry.speed;
  BodyId b = driveBody(e);
  return b == NO_BODY ? 0.0f : glm::dot(physics().velocity(b), vec3(e.rot * dvec3(0, 0, -1)));
}

bool vehicleFlip(Entity& e, bool force) {
  BodyId b = driveBody(e);
  if (b == NO_BODY) return false;
  double gl;
  dvec3 upB = e.rot * dvec3(0, 1, 0);
  dvec3 up = gravityUp(e.pos, dvec3(0, 1, 0), gl);
  if (!force && glm::dot(upB, up) > 0.55) return false;
  dvec3 fwd = unitOr(flatten(e.rot * dvec3(0, 0, -1), up), unitOr(flatten(upB, up), unitOr(flatten(dvec3(1, 0, 0), up), dvec3(0, 0, 1))));
  float half = 1;
  if (auto* v = e.get<Vehicle>()) half = v->d.halfSize.y + v->d.wheelRadius + v->d.suspMax;
  if (auto* h = e.get<HoverCraft>()) half = h->size.y + h->hoverHeight;
  if (auto* f = e.get<Flyer>()) half = f->size.y;
  dvec3 pos = e.pos + up * (double)(half + 0.6);
  dquat rot = glm::quatLookAt(fwd, up);
  physics().setTransform(b, pos, rot);
  physics().setVelocity(b, vec3(0));
  physics().setAngularVelocity(b, vec3(0));
  e.pos = pos;
  e.rot = rot;
  return true;
}

void vehicleKindsAfterStep(Scene& s) {
  Physics& P = physics();
  if (!P.ready()) return;
  if (g_hookGen != P.generation() || !g_hook) {   // the force hook (re-added after a physics restart)
    if (g_hook) P.removeStepHook(g_hook);
    g_hook = P.addStepHook([](float h) {
      Scene& sc = engine().scene;
      if (!sc.playing) return;
      u32 gen = physics().generation();
      for (auto& [id, e] : sc.entities()) {
        if (auto* hc = e->get<HoverCraft>(); hc && hc->body != NO_BODY && hc->gen == gen && simulatedHere(*e)) hoverForces(*hc, h);
        if (auto* fl = e->get<Flyer>(); fl && fl->body != NO_BODY && fl->gen == gen && simulatedHere(*e)) flyerForces(*fl, h);
      }
    });
    g_hookGen = P.generation();
  }
  for (auto& [id, e] : s.entities()) {
    if (auto* hc = e->get<HoverCraft>()) syncBody(s, *e, *hc, hc->size.y);
    if (auto* fl = e->get<Flyer>()) syncBody(s, *e, *fl, fl->size.y);
  }
}

void registerVehicleKinds() {
  {
    ComponentType t{"HoverCraft", "Physics", "A hovercraft: spring stabilisers over ground and water, thrust, yaw. Drive it with the Car behaviour.", {},
                    [] { return std::make_unique<HoverCraft>(); }};
    t.fields = {
        KFIELD(HoverCraft, size, FieldType::Vec3, 0.1f, 20, "hull half extents (m)"),
        KFIELD(HoverCraft, mass, FieldType::Float, 50, 50000, "kg"),
        KFIELD(HoverCraft, hoverHeight, FieldType::Float, 0.1f, 5, "skirt height over the ground (m)"),
        KFIELD(HoverCraft, spring, FieldType::Float, 0.3f, 20, "stabiliser stiffness"),
        KFIELD(HoverCraft, damping, FieldType::Float, 0, 3, "stabiliser damping ratio"),
        KFIELD(HoverCraft, thrust, FieldType::Float, 0, 60, "forward push (m/s^2)"),
        KFIELD(HoverCraft, reverse, FieldType::Float, 0, 60, "backward push (m/s^2)"),
        KFIELD(HoverCraft, turnRate, FieldType::Float, 0, 6, "rad/s at full steer"),
        KFIELD(HoverCraft, grip, FieldType::Float, 0, 10, "sideways grip (1/s; 0 = drifts like ice)"),
        KFIELD(HoverCraft, drag, FieldType::Float, 0, 2, "air drag (1/s)"),
        KFIELD(HoverCraft, overWater, FieldType::Bool, 0, 0, "hovers on the sea too"),
        KFIELD(HoverCraft, color, FieldType::Color),
    };
    registerComponentType(t);
  }
  {
    ComponentType t{"Flyer", "Physics", "A simple flying vehicle (VTOL): holds its height, throttle flies forward, steer turns, jump/crouch climb and sink.",
                    {}, [] { return std::make_unique<Flyer>(); }};
    t.fields = {
        KFIELD(Flyer, size, FieldType::Vec3, 0.1f, 30, "body half extents (m)"),
        KFIELD(Flyer, mass, FieldType::Float, 50, 100000, "kg"),
        KFIELD(Flyer, maxSpeed, FieldType::Float, 1, 400, "m/s"),
        KFIELD(Flyer, climbSpeed, FieldType::Float, 0, 100, "m/s"),
        KFIELD(Flyer, accel, FieldType::Float, 0.5f, 100, "m/s^2 the engines add"),
        KFIELD(Flyer, turnRate, FieldType::Float, 0, 6, "rad/s"),
        KFIELD(Flyer, tilt, FieldType::Float, 0, 1.2f, "radians of lean at full push (looks)"),
        KFIELD(Flyer, response, FieldType::Float, 0.1f, 10, "1/s: how fast it follows the stick"),
        KFIELD(Flyer, color, FieldType::Color),
    };
    registerComponentType(t);
  }
}

}  // namespace kosmos
