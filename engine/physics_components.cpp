// physics_components.cpp: Vehicle, Joint, Ladder and PhysicsSurface components, feel events (footsteps, landings,
// impacts with sounds by surface), the after-step glue (bodies -> entities, interpolated drawn poses, network-followed
// vehicles, events -> behaviours, lateUpdate, water, ladders, Coriolis, debug drawing), physics commands and the Physics
// editor panel. See physics_components.h.
#include "physics_components.h"
#include "flight.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <deque>
#include <sstream>

#include "app.h"
#include "audio.h"
#include "camera_rig.h"
#include "graphics.h"
#include "net.h"

namespace kosmos {

u32 vehicleDamageDrawMask(const Entity& e);   // vehicle_damage.h (what Vehicle::draw leaves to the damage system)

PhysicsDebugState& physicsDebug() {
  static PhysicsDebugState s;
  return s;
}

// ---- feel events ----------------------------------------------------------------------------------------------------
namespace {
struct FeelListener {
  std::function<void(const FeelEvent&)> fn;
  int module = 0;
  std::weak_ptr<int> alive;   // a module's token: expires with its update hooks (hot reload, unload)
};
std::vector<FeelListener>& feelListeners() {
  static std::vector<FeelListener> v;
  return v;
}
std::deque<std::pair<double, FeelEvent>>& feelLog() {
  static std::deque<std::pair<double, FeelEvent>> q;
  return q;
}
}  // namespace
void onFeelEvent(std::function<void(const FeelEvent&)> fn) {
  FeelListener l;
  l.fn = std::move(fn);
  l.module = currentModule();
  if (l.module) {
    auto tok = std::make_shared<int>(0);
    l.alive = tok;
    engine().addUpdateHook([tok](double) {});
  }
  feelListeners().push_back(std::move(l));
}
std::string surfaceSound(int surf) {
  if (surf == -2) return "ladder";
  std::string s = surf >= 0 ? surface(surf).sound : "stone";
  return s.empty() || s == "default" ? "stone" : s;
}
void feelEvent(const FeelEvent& e) {
  auto& q = feelLog();
  q.push_back({engine().scene.time, e});
  if (q.size() > 200) q.pop_front();
  auto& ls = feelListeners();
  std::erase_if(ls, [](const FeelListener& l) { return l.module && l.alive.expired(); });
  for (auto& l : ls) l.fn(e);
  if (!settings().value("feelSounds", true) || !audio::running()) return;
  audio::feelSound(e.kind, e.pos, e.speed, e.surface, e.quiet, e.entity);   // recipes by surface and speed (audio_game.cpp)
}

// ---- ladders (what Physics::ladderQuery sees: rebuilt after every step, frame space) --------------------------------
namespace {
struct LadderBox {
  dvec3 pos;
  dquat rot;
  vec3 size;
  float speed, reach;
};
std::vector<LadderBox>& ladders() {
  static std::vector<LadderBox> v;
  return v;
}
bool ladderAt(dvec3 p, LadderSample& o) {
  for (const LadderBox& L : ladders()) {
    dvec3 l = glm::inverse(L.rot) * (p - L.pos);   // the standing capsule's centre in the ladder's frame
    double feetY = l.y - 0.9;
    if (std::abs(l.x) > L.size.x + 0.25 || l.z < -L.size.z - 0.1 || l.z > L.size.z + L.reach || feetY > L.size.y + 0.05 || l.y < -L.size.y - 0.9)
      continue;
    o.on = true;
    o.up = vec3(L.rot * dvec3(0, 1, 0));
    o.out = vec3(L.rot * dvec3(0, 0, 1));
    o.speed = L.speed;
    o.top = L.size.y - feetY;
    return true;
  }
  return false;
}
}  // namespace
void Ladder::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  if (!visible) return;
  u64 id = entity ? entity->id : 0;
  auto add = [&](vec3 c, vec3 half, vec4 tint) {
    MeshDraw m;
    m.mesh = renderer().unitBox();
    m.pos = xf.toWorld(dvec3(c));
    m.rot = xf.rot;
    m.scale = half;
    m.tint = tint;
    m.entity = id;
    fs.meshes.push_back(m);
  };
  vec4 wood(0.45f, 0.32f, 0.2f, 1);
  for (float sx : {-1.0f, 1.0f}) add(vec3(sx * size.x, 0, 0), vec3(0.025f, size.y, 0.025f), wood);
  int rungs = std::max(1, (int)std::floor(size.y * 2 / 0.3f));
  for (int i = 0; i < rungs; i++) add(vec3(0, -size.y + 0.15f + i * 0.3f, 0), vec3(size.x, 0.018f, 0.018f), wood);
}

// ---- drawn-pose offsets (corrections eased out) ---------------------------------------------------------------------
namespace {
struct DrawOffset {
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
};
std::unordered_map<u32, DrawOffset>& drawOffsets() {
  static std::unordered_map<u32, DrawOffset> m;
  return m;
}
}  // namespace
void addDrawOffset(u32 entity, dvec3 dpos, dquat drot) {
  DrawOffset& o = drawOffsets()[entity];
  o.pos += dpos;
  o.rot = glm::normalize(drot * o.rot);
  if (glm::length(o.pos) > 6) drawOffsets().erase(entity);   // (too far to hide: shown as the jump it is)
}
void applyDrawOffset(Entity& e, double dt) {
  auto it = drawOffsets().find(e.id);
  if (it == drawOffsets().end()) return;
  DrawOffset& o = it->second;
  e.pos += o.pos;
  e.rot = glm::normalize(o.rot * e.rot);
  double k = std::exp(-std::max(0.0, dt) / 0.2);
  o.pos *= k;
  o.rot = glm::normalize(glm::slerp(dquat(1, 0, 0, 0), o.rot, k));
  if (glm::length(o.pos) < 1e-4 && std::abs(o.rot.w) > 0.999999) drawOffsets().erase(it);
}

// ---- which machine's body is the truth ------------------------------------------------------------------------------
bool simulatedHere(const Entity& e) {
  if (net::role() != NetRole::Client) return true;   // offline, or the server (a client's car moves from its commands here)
  const Engine& en = engine();
  if (!en.simulates || en.simulates(e)) return true;
  // a trailer hitched to a car this client drives (predicted here): it is pulled along here too, else the predicted
  // car would tug at a copy that only follows the network
  if (const Vehicle* v = e.get<Vehicle>(); v && v->trailer)
    if (const Joint* j = e.get<Joint>(); j && !j->broken && j->other)
      if (const Entity* car = en.scene.get((u32)j->other); car && car != &e && net::movesFromCommands(*car) && en.simulates(*car)) return true;
  return false;
}

namespace {
struct LoggedEvent {
  double time;
  ContactEvent e;
};
std::deque<LoggedEvent>& recentEvents() {
  static std::deque<LoggedEvent> q;
  return q;
}
const std::vector<std::string> kLayerNames = {"Auto", "Static", "Dynamic", "Character", "Vehicle", "Trigger", "Debris"};
const std::vector<std::string> kJointTypes = {"Fixed", "Point", "Hinge", "Slider", "Distance", "Cone"};

// wheel layout at rest (the editor draws vehicles before physics exists); mirrors Physics::addVehicle
void restWheels(const VehicleDesc& d, std::vector<WheelState>& out) {
  out.clear();
  const quat axleX = glm::angleAxis(-(float)PI * 0.5f, vec3(0, 0, 1));   // cylinder Y -> X
  auto add = [&](vec3 p, float susp) {
    WheelState w;
    w.localPos = p - vec3(0, susp, 0);
    w.localRot = axleX;
    w.radius = d.wheelRadius;
    w.width = d.wheelWidth;
    out.push_back(w);
  };
  float rest = glm::mix(std::min(d.suspMin, d.suspMax), std::max(d.suspMin, d.suspMax), 0.6f);
  if (d.type == VehicleType::Motorcycle) {
    add(vec3(0, d.wheelY, -d.frontAxle), rest);
    add(vec3(0, d.wheelY, d.rearAxle), rest);
  } else if (d.type == VehicleType::Tracked) {
    int n = std::clamp(d.axles, 3, 12);
    for (int t = 0; t < 2; t++)
      for (int i = 0; i < n; i++) {
        bool idler = i == 0 || i == n - 1;
        float z = glm::mix(-d.frontAxle, d.rearAxle, i / float(n - 1));
        add(vec3(t == 0 ? -d.trackWidth : d.trackWidth, d.wheelY + (idler ? 0.25f * d.wheelRadius : 0.0f), z), idler ? d.suspMin : rest);
      }
  } else {
    int axles = std::clamp(d.axles, 1, 8);
    for (int a = 0; a < axles; a++) {
      float z = axles == 1 ? 0.0f : glm::mix(-d.frontAxle, d.rearAxle, a / float(axles - 1));
      for (int side = 0; side < 2; side++) add(vec3(side == 0 ? -d.trackWidth : d.trackWidth, d.wheelY, z), rest);
    }
  }
}

std::vector<float> parseFloats(const std::string& s) {
  std::vector<float> r;
  std::stringstream ss(s);
  float f;
  while (ss >> f)
    if (f > 0) r.push_back(f);
  return r;
}

WorldXf frameXf(const Scene& s) { return s.activeFrame ? s.world(s.activeFrame) : WorldXf{}; }

dvec3 viewerLocal(const Scene& s) {   // where the first player looks from, in the active frame
  Engine& en = engine();
  dvec3 w = !en.players.empty() && en.playing() ? en.players[0].cam.pos : en.editorCam.pos;
  return frameXf(s).toLocal(w);
}

void deliver(Scene& s, u64 self, const ContactEvent& ev, bool swap) {
  Entity* e = s.get((u32)self);
  if (!self || !e || !e->enabled) return;
  Script* sc = e->get<Script>();
  const Behaviour* b = sc ? findBehaviour(sc->behaviour) : nullptr;
  if (!b || !b->contact) return;
  // (parity1) a sensor with triggerTags only hears from entities carrying one of them
  if (ev.kind == ContactKind::TriggerEnter || ev.kind == ContactKind::TriggerExit)
    if (RigidBody* rb = e->get<RigidBody>(); rb && rb->isSensor && !rb->triggerTags.empty()) {
      Entity* other = s.get((u32)(swap ? ev.userA : ev.userB));
      bool any = false;
      std::istringstream tags(rb->triggerTags);
      for (std::string t; tags >> t && !any;) any = other && other->hasTag(t);
      if (!any) return;
    }
  ContactEvent me = ev;
  if (swap) {
    std::swap(me.bodyA, me.bodyB);
    std::swap(me.userA, me.userB);
    me.normal = -me.normal;
  }
  b->contact(s, *e, *sc, me);
}

json eventJson(const Scene& s, const ContactEvent& e) {
  auto name = [&](u64 u) { Entity* x = s.get((u32)u); return x ? x->name : std::string(u ? "?" : "-"); };
  json j = {{"kind", contactKindName(e.kind)}, {"a", e.userA}, {"aName", name(e.userA)}, {"b", e.userB}, {"bName", name(e.userB)}};
  if (e.kind == ContactKind::Begin || e.kind == ContactKind::Hit) j["point"] = {e.point.x, e.point.y, e.point.z};
  if (e.kind == ContactKind::Hit || e.kind == ContactKind::Begin) j["speed"] = e.speed;
  if (e.kind == ContactKind::Hit || e.kind == ContactKind::JointBreak) j["impulse"] = e.impulse;
  if (e.kind == ContactKind::JointBreak) j["joint"] = e.joint;
  return j;
}

json hitJson(const Scene& s, const RayHit& h) {
  Entity* e = s.get((u32)h.user);
  return {{"body", h.body}, {"entity", h.user}, {"name", e ? e->name : (h.user ? "?" : "terrain")}, {"pos", {h.pos.x, h.pos.y, h.pos.z}},
          {"normal", {h.normal.x, h.normal.y, h.normal.z}}, {"dist", h.dist}};
}

json telemetryJson(const VehicleTelemetry& t) {
  json w = json::array();
  for (auto& x : t.wheels) w.push_back({{"contact", x.contact}, {"susp", x.suspension}, {"w", x.angularVelocity}, {"slip", x.slipLong}});
  return {{"speed", t.speed}, {"kmh", t.speed * 3.6f}, {"rpm", t.rpm}, {"gear", t.gear}, {"shifting", t.shifting}, {"throttle", t.throttle},
          {"steer", t.steer}, {"brake", t.brake}, {"handbrake", t.handbrake}, {"wheelsOnGround", t.wheelsOnGround}, {"wheels", w}};
}

json fail(const std::string& m) { return json{{"error", m}}; }

// "cam" or x y z: an origin (and direction) in the active frame, for the query commands
bool rayArgs(const std::vector<std::string>& a, size_t& i, dvec3& o, vec3& d) {
  Scene& s = engine().scene;
  if (i < a.size() && a[i] == "cam") {
    Engine& en = engine();
    const Camera& c = !en.players.empty() && en.playing() ? en.players[0].cam : en.editorCam;
    WorldXf fx = frameXf(s);
    o = fx.toLocal(c.pos);
    d = vec3(glm::inverse(fx.rot) * c.forward());
    i++;
    return true;
  }
  if (i + 6 > a.size()) return false;
  o = dvec3(std::stod(a[i]), std::stod(a[i + 1]), std::stod(a[i + 2]));
  d = vec3(std::stof(a[i + 3]), std::stof(a[i + 4]), std::stof(a[i + 5]));
  i += 6;
  return true;
}

void panel() {
  static bool placed = false;   // first time, unless imgui.ini knows better: a tab next to Stats (not floating)
  if (!placed) {
    placed = true;
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    ImGuiWindow* stats = ImGui::FindWindowByName("Stats");
    if (w && w->DockId == 0 && !ImGui::FindWindowSettingsByWindow(w) && stats && stats->DockId) ImGui::DockBuilderDockWindow(w->Name, stats->DockId);
  }
  auto& D = physicsDebug();
  Physics& P = physics();
  ImGui::Checkbox("Debug draw", &D.on);
  ImGui::SameLine();
  ImGui::Checkbox("shapes", &D.opts.shapes);
  ImGui::SameLine();
  ImGui::Checkbox("terrain", &D.opts.terrain);
  ImGui::Checkbox("contacts", &D.opts.contacts);
  ImGui::SameLine();
  ImGui::Checkbox("joints + wheels", &D.opts.joints);
  ImGui::SameLine();
  ImGui::Checkbox("velocities", &D.opts.velocities);
  float r = (float)D.opts.radius;
  if (ImGui::SliderFloat("radius (m)", &r, 5, 300)) D.opts.radius = r;
  ImGui::SliderFloat("hit speed (m/s)", &P.hitSpeed, 0.1f, 10);
  ImGui::Text("bodies %d (awake %d)  vehicles %d  joints %d", P.bodyCount(), P.activeCount(), P.vehicleCount(), P.jointCount());
  if (P.water.on) ImGui::Text("ocean: radius %.1f m (buoyancy on)", P.water.radius);
  else ImGui::TextDisabled("no ocean in the active frame");
  if (ImGui::CollapsingHeader("Collision layers")) {
    const int n = (int)PhysLayer::Count;
    if (ImGui::BeginTable("layers", n, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("");
      for (int b = 1; b < n; b++) ImGui::TableSetupColumn(kLayerNames[b].substr(0, 4).c_str());
      ImGui::TableHeadersRow();
      for (int a = 1; a < n; a++) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(kLayerNames[a].c_str());
        for (int b = 1; b < n; b++) {
          ImGui::TableNextColumn();
          if (b < a) continue;
          bool on = P.layersCollide((PhysLayer)a, (PhysLayer)b);
          ImGui::PushID(a * 16 + b);
          if (ImGui::Checkbox("##c", &on)) P.setLayersCollide((PhysLayer)a, (PhysLayer)b, on);
          ImGui::PopID();
        }
      }
      ImGui::EndTable();
    }
  }
  if (ImGui::CollapsingHeader("Recent events")) {
    Scene& s = engine().scene;
    auto& q = recentEvents();
    for (int i = (int)q.size() - 1, k = 0; i >= 0 && k < 40; i--, k++) {
      const ContactEvent& e = q[i].e;
      Entity* a = s.get((u32)e.userA);
      Entity* b = s.get((u32)e.userB);
      ImGui::Text("%7.2f  %-12s %s / %s %s", q[i].time, contactKindName(e.kind), a ? a->name.c_str() : "-", b ? b->name.c_str() : "-",
                  e.kind == ContactKind::Hit ? strf("%.1f m/s %.0f Ns", e.speed, e.impulse).c_str() : "");
    }
  }
}
}  // namespace

BodyId entityBody(const Entity* e) {
  if (!e) return NO_BODY;
  if (auto* v = e->get<Vehicle>(); v && v->alive()) return v->body;
  if (auto* r = e->get<RigidBody>(); r && r->body != NO_BODY) return r->body;
  if (auto* g = e->get<Grid>(); g && g->body != NO_BODY) return g->body;
  return NO_BODY;
}

// ---- Vehicle --------------------------------------------------------------------------------------------------------
bool Vehicle::alive() const { return body != NO_BODY && gen == physics().generation(); }
void Vehicle::drive(float throttle, float steer, float brake, float handbrake) const {
  if (alive()) physics().setVehicleInput(body, throttle, steer, brake, handbrake);
}
VehicleDesc Vehicle::desc() const {
  VehicleDesc r = d;
  auto g = parseFloats(gears);
  if (!g.empty()) r.gears = g;
  r.maxSteer = glm::radians(std::clamp(maxSteerDeg, 0.0f, 80.0f));
  r.maxPitchRoll = glm::radians(std::clamp(maxPitchRollDeg, 5.0f, 180.0f));
  r.towed = trailer;
  return r;
}
void Vehicle::onRemove(Scene&) {
  if (alive()) physics().remove(body);
  body = NO_BODY;
}
void Vehicle::onEdited(Scene& s, const Field&) {
  if (alive()) physics().remove(body);   // rebuilt after the next step with the new settings
  body = NO_BODY;
}
static void vehicleOutline(const Vehicle& v, const WorldXf& xf);
void Vehicle::draw(const Scene&, const WorldXf& xf, FrameScene& fs) const {
  if (physicsDebug().on && !alive()) vehicleOutline(*this, xf);   // editor: chassis, wheels, suspension travel
  u64 id = entity ? entity->id : 0;
  auto add = [&](u32 mesh, vec3 c, quat r, vec3 scale, vec4 tint) {
    MeshDraw m;
    m.mesh = mesh;
    m.pos = xf.toWorld(dvec3(c));
    m.rot = glm::normalize(xf.rot * dquat(r));
    m.scale = scale;
    m.tint = tint;
    m.entity = id;
    fs.meshes.push_back(m);
  };
  const quat I(1, 0, 0, 0);
  u32 box = renderer().unitBox(), ball = renderer().unitSphere();
  vec3 hs = d.halfSize;
  vec4 paint(color, 1), dark(0.07f, 0.07f, 0.08f, 1), glass(0.12f, 0.15f, 0.19f, 1);
  u32 vdm = entity ? vehicleDamageDrawMask(*entity) : 0;   // vehicle_damage.cpp: bit 0 it draws the (dented) body, bit 1+i wheel i is off
  if (!(vdm & 1)) add(box, vec3(0), I, hs, paint);
  if (d.type == VehicleType::Wheeled && !(vdm & 1)) add(box, vec3(0, hs.y * 1.7f, hs.z * 0.12f), I, vec3(hs.x * 0.86f, hs.y * 0.7f, hs.z * 0.42f), glass);
  if (d.type == VehicleType::Tracked && !(vdm & 1)) {
    add(box, vec3(0, hs.y * 1.55f, hs.z * 0.1f), I, vec3(hs.x * 0.55f, hs.y * 0.55f, hs.z * 0.38f), paint * vec4(0.8f, 0.8f, 0.8f, 1));
    add(box, vec3(0, hs.y * 1.55f, -hs.z * 0.75f), I, vec3(0.09f, 0.09f, hs.z * 0.55f), dark);
  }
  std::vector<WheelState> rest;
  const std::vector<WheelState>* ws = &telemetry.wheels;
  if (!alive() || ws->empty()) {
    restWheels(d, rest);
    ws = &rest;
  }
  if (d.type == VehicleType::Tracked && !ws->empty()) {   // a track belt per side round the road wheels
    for (int side = 0; side < 2; side++) {
      float y = 0;
      int n = 0;
      for (auto& w : *ws)
        if ((w.localPos.x < 0) == (side == 0)) y += w.localPos.y, n++;
      y /= std::max(1, n);
      add(box, vec3(side == 0 ? -d.trackWidth : d.trackWidth, y, (d.rearAxle - d.frontAxle) * 0.5f), I,
          vec3(d.wheelWidth * 0.5f + 0.03f, d.wheelRadius + 0.05f, (d.frontAxle + d.rearAxle) * 0.5f + d.wheelRadius), dark);
    }
    return;
  }
  for (auto& w : *ws) {
    if ((vdm >> (1 + (&w - ws->data()))) & 1) continue;   // (a wheel that came off)
    add(ball, w.localPos, w.localRot, vec3(w.radius, w.width * 0.5f, w.radius), dark);
    add(box, w.localPos, w.localRot, vec3(w.radius * 0.72f, w.width * 0.52f, w.radius * 0.13f), vec4(0.55f, 0.56f, 0.6f, 1));
  }
}

// ---- editor outlines (physics.debug while not playing; in play Jolt draws the real bodies) ---------------------------
void RigidBody::draw(const Scene& s, const WorldXf& xf, FrameScene&) const {
  if (s.playing || !physicsDebug().on) return;
  vec4 c = isSensor ? vec4(1, 0.85f, 0.2f, 1) : motion == Motion::Static ? vec4(0.65f, 0.65f, 0.7f, 1) : motion == Motion::Kinematic ? vec4(0.3f, 0.6f, 1, 1) : vec4(0.3f, 1, 0.4f, 1);
  if (shape == PropShape::Box) {
    renderer().box(xf.pos, xf.rot, size, c);
    return;
  }
  if (shape == PropShape::Mesh || shape == PropShape::Convex) {   // the model's bounds
    MeshRenderer* mr = entity ? entity->get<MeshRenderer>() : nullptr;
    if (!mr || !mr->ref || !mr->ref->ready()) return;
    vec3 sc = entity->scale, mn = mr->ref->bmin * sc, mx = mr->ref->bmax * sc;
    renderer().box(xf.toWorld(dvec3((mn + mx) * 0.5f)), xf.rot, glm::abs(mx - mn) * 0.5f, c);
    return;
  }
  double r = size.x, hh = shape == PropShape::Capsule || shape == PropShape::Cylinder ? size.y : 0.0;
  dvec3 X = xf.rot * dvec3(1, 0, 0), Y = xf.rot * dvec3(0, 1, 0), Z = xf.rot * dvec3(0, 0, 1);
  for (double h : {-hh, hh}) {
    renderer().circle(xf.pos + Y * h, Y, r, c, 32);
    renderer().circle(xf.pos + Y * h, X, r, c, 32);
    renderer().circle(xf.pos + Y * h, Z, r, c, 32);
  }
  if (hh > 0)
    for (dvec3 side : {X, -X, Z, -Z}) renderer().line(xf.pos + side * r - Y * hh, xf.pos + side * r + Y * hh, c);
}
static void vehicleOutline(const Vehicle& v, const WorldXf& xf) {
  vec4 c(0.3f, 0.8f, 1, 1), w(1, 0.6f, 0.2f, 1);
  renderer().box(xf.toWorld(dvec3(v.d.comOffset)), xf.rot, vec3(0.08f), w);   // centre of mass
  renderer().box(xf.pos, xf.rot, v.d.halfSize, c);
  std::vector<WheelState> ws;
  restWheels(v.d, ws);
  dvec3 axle = xf.rot * dvec3(1, 0, 0), up = xf.rot * dvec3(0, 1, 0);
  for (auto& s : ws) {
    dvec3 p = xf.toWorld(dvec3(s.localPos));
    renderer().circle(p, axle, s.radius, w, 24);
    double mount = v.d.wheelY - s.localPos.y;   // suspension travel: mount .. max droop
    renderer().line(p + up * mount, p + up * (mount - std::max(v.d.suspMin, v.d.suspMax)), c);
  }
}

// ---- Joint ----------------------------------------------------------------------------------------------------------
float Joint::value() const {
  if (id == NO_JOINT || gen != physics().generation()) return 0;
  float v = physics().jointValue(id);
  return type == JointType::Hinge ? glm::degrees(v) : v;
}
void Joint::onRemove(Scene&) {
  if (id != NO_JOINT && gen == physics().generation()) physics().removeJoint(id);
  id = NO_JOINT;
}
void Joint::onEdited(Scene&, const Field& f) {
  if (id != NO_JOINT && gen == physics().generation()) physics().removeJoint(id);   // re-made with the new settings
  id = NO_JOINT;
  if (f.name != "broken") broken = false;
}
void Joint::update(Scene& s, double) {
  if (s.playing || !physicsDebug().on || !entity) return;
  WorldXf xf = s.world(entity);
  dvec3 p = xf.toWorld(dvec3(anchor));
  dvec3 ax = xf.rot * dvec3(glm::length(axis) > 1e-6f ? glm::normalize(axis) : vec3(0, 1, 0));
  renderer().line(p - ax * 0.6, p + ax * 0.6, vec4(1, 0.4f, 0.9f, 1));
  renderer().circle(p, ax, 0.25, vec4(1, 0.4f, 0.9f, 1), 24);
  Entity* oe = other ? s.get(other) : nullptr;
  dvec3 q = oe ? s.world(oe).toWorld(dvec3(type == JointType::Distance ? otherAnchor : vec3(0))) : xf.toWorld(dvec3(otherAnchor));
  if (oe || type == JointType::Distance) renderer().line(p, q, vec4(0.9f, 0.9f, 0.3f, 1));
}

// ---- the after-step glue --------------------------------------------------------------------------------------------
void physicsAfterStep(Scene& s, double dt) {
  Physics& P = physics();
  if (!P.ready()) return;
  u32 gen = P.generation();
  Entity* frameE = s.get(s.activeFrame);
  // the ocean of the active frame (used by the next steps)
  Terrain* terr = frameE ? frameE->get<Terrain>() : nullptr;
  P.water.on = terr && terr->p.ocean;
  P.water.center = dvec3(0);
  P.water.flat = terr && terr->p.shape == TerrainShape::Plane;
  P.water.up = dvec3(0, 1, 0);
  P.water.radius = !terr ? 0 : P.water.flat ? terr->p.seaLevel : terr->p.radius + terr->p.seaLevel;   // flat: the sea's height
  // the frame's spin (a planet turns under fast bodies: Coriolis); project.json "coriolis": false turns it off
  Body* fb = frameE ? frameE->get<Body>() : nullptr;
  bool cor = engine().project.value("coriolis", true);
  P.frameSpin = fb && cor && fb->spin.period != 0 ? vec3(0, (float)(TAU / fb->spin.period), 0) : vec3(0);
  std::vector<u32> ids;
  for (auto& [id, e] : s.entities()) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  // ladders in the active frame, and the surfaces bodies were given
  ladders().clear();
  WorldXf fxf = frameXf(s);
  for (u32 id : ids) {
    Entity* e = s.get(id);
    if (!e || !e->enabled) continue;
    if (Ladder* l = e->get<Ladder>()) {
      WorldXf w = s.world(e);
      ladders().push_back({fxf.toLocal(w.pos), glm::normalize(glm::inverse(fxf.rot) * w.rot), l->size, l->speed, l->reach});
    }
    if (PhysicsSurface* ps = e->get<PhysicsSurface>()) {
      BodyId b = entityBody(e);
      if (b != NO_BODY && b != ps->applied) P.setBodySurface(b, surfaceIndex(ps->surface)), ps->applied = b;
    }
  }

  // vehicles: create (play, direct children of the active frame), sync chassis -> entity, terrain colliders round them
  for (u32 id : ids) {
    Entity* e = s.get(id);
    Vehicle* v = e ? e->get<Vehicle>() : nullptr;
    if (!v) continue;
    if (v->gen != gen) v->body = NO_BODY, v->gen = gen, v->telemetry = {};
    if (v->body != NO_BODY && !P.exists(v->body)) v->body = NO_BODY;
    if (v->body == NO_BODY) {
      if (s.playing && e->enabled && e->parent == s.activeFrame) {
        VehicleDesc d = v->desc();
        d.pos = e->pos;
        d.rot = e->rot;
        d.user = id;
        v->body = P.addVehicle(d);
        if (v->body != NO_BODY) v->drive(0, 0, 0, v->trailer ? 0.0f : 1.0f);   // parked (a trailer rolls free)
      }
      continue;
    }
    vec3 lv = P.velocity(v->body);
    if (simulatedHere(*e)) P.drawTransform(v->body, e->pos, e->rot), applyDrawOffset(*e, dt);   // between the last two steps: no judder
    else {   // someone else drives it: our copy follows the network's (interpolated) pose, pushing what it meets
      static std::unordered_map<u32, std::pair<dvec3, double>> last;
      auto& [lp, lt] = last[id];
      lv = dt > 0 && s.time > lt && glm::distance(lp, e->pos) < 20 ? vec3((e->pos - lp) / std::max(1e-3, s.time - lt)) : vec3(0);
      lp = e->pos, lt = s.time;
      P.setTransform(v->body, e->pos, e->rot, glm::length(lv) > 0.05f);
      P.setVelocity(v->body, lv);
    }
    P.vehicleTelemetry(v->body, v->telemetry);
    {   // tyres: a skid event (with the surface: grids' own voxels too) while a wheel slides, any car, driven or not
      static std::unordered_map<u32, double> skidAt;
      double& t = skidAt[id];
      if (dt > 0 && s.time - t > 0.3)
        for (auto& w : v->telemetry.wheels)
          if (w.contact && std::abs(v->telemetry.speed) > 3 && (std::abs(w.slipLat) > 0.3f || std::abs(w.slipLong) > 0.4f)) {
            FeelEvent fe;
            fe.kind = "skid";
            fe.entity = id;
            fe.pos = frameXf(s).toWorld(e->pos + e->rot * dvec3(w.localPos));
            fe.speed = std::abs(v->telemetry.speed);
            fe.surface = w.surface;
            feelEvent(fe);
            t = s.time;
            break;
          }
    }
    s.physicsViewers.push_back({s.activeFrame, e->pos});
    if (glm::length(lv) > 3) s.physicsViewers.push_back({s.activeFrame, e->pos + dvec3(lv) * 0.6});   // colliders ahead of it
  }

  vehicleKindsAfterStep(s);   // hovercraft, flyers
  flightAfterStep(s, dt);     // ships, their insides, frame switches (flight.h)

  // contact events -> recent log, broken joints, behaviours
  if (dt > 0) {
    std::vector<ContactEvent> evs = P.events();
    auto& q = recentEvents();
    for (ContactEvent& ev : evs) {
      if (ev.kind != ContactKind::JointBreak) {   // terrain (no owner) is reported as the planet
        if (!ev.userA && ev.bodyA != NO_BODY) ev.userA = s.activeFrame;
        if (!ev.userB && ev.bodyB != NO_BODY) ev.userB = s.activeFrame;
      } else {
        for (u32 id : ids)
          if (Entity* e = s.get(id))
            if (Joint* j = e->get<Joint>(); j && j->id == ev.joint && j->gen == gen) {
              j->broken = true;
              j->id = NO_JOINT;
              KLOG("joint on '%s' broke (%.0f)", e->name.c_str(), ev.impulse);
            }
      }
      q.push_back({s.time, ev});
      if (q.size() > 256) q.pop_front();
    }
    for (const ContactEvent& ev : evs) {
      deliver(s, ev.userA, ev, false);
      if (ev.userB != ev.userA) deliver(s, ev.userB, ev, true);
      if (ev.kind == ContactKind::Hit && ev.speed > 2.0f && ev.impulse > 15) {   // things knocking together: a sound by surface
        FeelEvent fe;
        fe.kind = "impact";
        fe.entity = (u32)ev.userA, fe.other = (u32)ev.userB;
        fe.pos = frameXf(s).toWorld(ev.point);
        fe.speed = ev.speed;
        fe.surface = ev.surfaceB >= 0 ? ev.surfaceB : ev.surfaceA;
        feelEvent(fe);
      }
    }
  }

  // joints: made once both bodies exist; re-made when a body was rebuilt; never again once broken
  for (u32 id : ids) {
    Entity* e = s.get(id);
    Joint* j = e ? e->get<Joint>() : nullptr;
    if (!j) continue;
    if (j->gen != gen) j->id = NO_JOINT, j->gen = gen;
    if (!s.playing || j->broken || !e->enabled) continue;
    BodyId a = entityBody(e);
    Entity* oe = j->other ? s.get((u32)j->other) : nullptr;
    BodyId b = oe ? entityBody(oe) : NO_BODY;
    bool ready = a != NO_BODY && (j->other == 0 || b != NO_BODY);
    if (j->id != NO_JOINT && (!ready || !P.jointExists(j->id) || a != j->bodyA || b != j->bodyB)) {
      P.removeJoint(j->id);
      j->id = NO_JOINT;
    }
    if (j->id != NO_JOINT || !ready) continue;
    bool angular = j->type == JointType::Hinge || j->type == JointType::Cone;
    float k = angular ? glm::radians(1.0f) : 1.0f;
    JointDesc d;
    d.type = j->type;
    d.a = a;
    d.b = b;
    d.pointA = e->pos + e->rot * dvec3(j->anchor);
    d.pointB = oe ? oe->pos + oe->rot * dvec3(j->otherAnchor) : e->pos + e->rot * dvec3(j->otherAnchor);
    d.axis = vec3(e->rot * dvec3(glm::length(j->axis) > 1e-6f ? glm::normalize(j->axis) : vec3(0, 1, 0)));
    d.limits = j->limits;
    d.limitMin = j->limitMin * k;
    d.limitMax = j->limitMax * k;
    d.springFrequency = j->springFrequency;
    d.springDamping = j->springDamping;
    d.friction = j->friction;
    d.motor = j->motor;
    d.motorTarget = j->motorTarget * k;
    d.motorMaxForce = j->motorMaxForce;
    d.breakForce = j->breakForce;
    d.breakTorque = j->breakTorque;
    d.zero = j->type == JointType::Hinge ? glm::radians(j->zeroAngle) : 0.0f;   // (polishC: joint zero angle)
    d.user = id;
    j->id = P.addJoint(d);
    j->bodyA = a;
    j->bodyB = b;
  }

  // behaviours that follow bodies (cameras): after the step and the sync
  for (u32 id : ids) {
    Entity* e = s.get(id);
    Script* sc = e && e->enabled ? e->get<Script>() : nullptr;
    const Behaviour* b = sc && sc->started ? findBehaviour(sc->behaviour) : nullptr;
    if (b && b->lateUpdate) b->lateUpdate(s, *e, *sc, dt);
  }

  // debug lines (frame space -> world)
  auto& D = physicsDebug();
  P.debugContacts = D.on && D.opts.contacts;
  if (D.on) {
    WorldXf fx = frameXf(s);
    D.opts.center = viewerLocal(s);
    P.debugDraw(D.opts, [&](dvec3 a, dvec3 b, vec4 c) { renderer().line(fx.toWorld(a), fx.toWorld(b), c); });
  }
}

// ---- registration ---------------------------------------------------------------------------------------------------
void registerFeelTests();   // feel_tests.cpp
void registerPhysicsComponents() {
  {
    ComponentType t{"Vehicle", "Physics", "A drivable vehicle (car/truck, motorcycle, tracked). Forward is -Z.", {}, [] { return std::make_unique<Vehicle>(); }};
    t.fields = {
        enumField(KFIELD(Vehicle, d.type, FieldType::Enum), {"Wheeled", "Motorcycle", "Tracked"}),
        KFIELD(Vehicle, d.mass, FieldType::Float, 50, 80000, "kg"),
        KFIELD(Vehicle, d.halfSize, FieldType::Vec3, 0.05f, 10, "chassis half extents (m)"),
        KFIELD(Vehicle, d.comOffset, FieldType::Vec3, -3, 3, "centre of mass offset (lower = more stable)"),
        KFIELD(Vehicle, color, FieldType::Color),
        inGroup(KFIELD(Vehicle, d.axles, FieldType::Int, 1, 12, "rows of wheels (tracked: road wheels per side)"), "Wheels"),
        inGroup(KFIELD(Vehicle, d.frontAxle, FieldType::Float, -10, 10, "front axle: metres ahead of the centre"), "Wheels"),
        inGroup(KFIELD(Vehicle, d.rearAxle, FieldType::Float, -10, 10, "rear axle: metres behind the centre"), "Wheels"),
        inGroup(KFIELD(Vehicle, d.trackWidth, FieldType::Float, 0, 5, "wheel offset sideways (m)"), "Wheels"),
        inGroup(KFIELD(Vehicle, d.wheelY, FieldType::Float, -3, 3, "suspension mount height (m)"), "Wheels"),
        inGroup(KFIELD(Vehicle, d.wheelRadius, FieldType::Float, 0.05f, 2), "Wheels"),
        inGroup(KFIELD(Vehicle, d.wheelWidth, FieldType::Float, 0.02f, 2), "Wheels"),
        inGroup(KFIELD(Vehicle, d.suspMin, FieldType::Float, 0, 2, "shortest suspension (m)"), "Suspension"),
        inGroup(KFIELD(Vehicle, d.suspMax, FieldType::Float, 0, 2, "longest suspension (m)"), "Suspension"),
        inGroup(KFIELD(Vehicle, d.suspFrequency, FieldType::Float, 0.3f, 6, "spring frequency (Hz)"), "Suspension"),
        inGroup(KFIELD(Vehicle, d.suspDamping, FieldType::Float, 0, 2, "damping ratio"), "Suspension"),
        inGroup(KFIELD(Vehicle, d.antiRoll, FieldType::Float, 0, 50000, "anti-roll bar stiffness per axle (N/m)"), "Suspension"),
        inGroup(KFIELD(Vehicle, d.grip, FieldType::Float, 0.1f, 4, "tyre friction multiplier"), "Tyres"),
        inGroup(KFIELD(Vehicle, maxSteerDeg, FieldType::Float, 0, 70, "degrees"), "Tyres"),
        inGroup(KFIELD(Vehicle, d.brakeTorque, FieldType::Float, 0, 50000, "N m per wheel"), "Tyres"),
        inGroup(KFIELD(Vehicle, d.handbrakeTorque, FieldType::Float, 0, 50000, "N m per rear wheel"), "Tyres"),
        inGroup(KFIELD(Vehicle, d.maxTorque, FieldType::Float, 10, 20000, "engine N m"), "Engine"),
        inGroup(KFIELD(Vehicle, d.minRpm, FieldType::Float, 100, 5000), "Engine"),
        inGroup(KFIELD(Vehicle, d.maxRpm, FieldType::Float, 1000, 20000), "Engine"),
        inGroup(KFIELD(Vehicle, d.autoGear, FieldType::Bool, 0, 0, "automatic gearbox (else physics().setVehicleGear)"), "Engine"),
        inGroup(KFIELD(Vehicle, gears, FieldType::String, 0, 0, "gear ratios, 1st first"), "Engine"),
        inGroup(KFIELD(Vehicle, d.reverseGear, FieldType::Float, -10, 0), "Engine"),
        inGroup(KFIELD(Vehicle, d.finalDrive, FieldType::Float, 0.5f, 20, "differential ratio"), "Engine"),
        inGroup(KFIELD(Vehicle, d.shiftUpRpm, FieldType::Float, 500, 20000), "Engine"),
        inGroup(KFIELD(Vehicle, d.shiftDownRpm, FieldType::Float, 200, 20000), "Engine"),
        inGroup(KFIELD(Vehicle, d.clutchStrength, FieldType::Float, 0.5f, 50), "Engine"),
        inGroup(enumField(KFIELD(Vehicle, d.drive, FieldType::Enum), {"RearWheel", "FrontWheel", "AllWheel"}), "Engine"),
        inGroup(KFIELD(Vehicle, d.limitedSlip, FieldType::Float, 1, 100, "limited-slip ratio (large = open differential)"), "Engine"),
        inGroup(KFIELD(Vehicle, maxPitchRollDeg, FieldType::Float, 5, 180, "180 = may roll over"), "Body"),
        inGroup(KFIELD(Vehicle, d.friction, FieldType::Float, 0, 2, "chassis friction"), "Body"),
        inGroup(KFIELD(Vehicle, trailer, FieldType::Bool, 0, 0, "a trailer: no engine or driver, wheels roll free (hitch it with a Joint)"), "Body"),
        inGroup(KFIELD(Vehicle, d.velocitySteps, FieldType::Int, 0, 40, "solver iterations (0 = default; heavy trucks, tanks: 15+)"), "Body"),
    };
    registerComponentType(t);
  }
  {
    ComponentType t{"Ladder", "Physics", "A climbable ladder: characters in front of its face (+Z) climb it (local Y is up).", {}, [] { return std::make_unique<Ladder>(); }};
    t.fields = {
        KFIELD(Ladder, size, FieldType::Vec3, 0.05f, 50, "half extents: width, height, depth (m)"),
        KFIELD(Ladder, speed, FieldType::Float, 0.2f, 10, "climbing speed (m/s)"),
        KFIELD(Ladder, reach, FieldType::Float, 0, 2, "how far in front of its face you can climb from (m)"),
        KFIELD(Ladder, visible, FieldType::Bool, 0, 0, "draw rails and rungs"),
    };
    registerComponentType(t);
  }
  {
    ComponentType t{"PhysicsSurface", "Physics", "The surface of this entity's body (a data/materials.json name): friction, bounce, tyre grip, footstep and impact sounds.",
                    {}, [] { return std::make_unique<PhysicsSurface>(); }};
    t.fields = {KFIELD(PhysicsSurface, surface, FieldType::String, 0, 0, "material name: metal, wood, ice, mud, asphalt...")};
    registerComponentType(t);
  }
  physics().ladderQuery = [](dvec3 p, LadderSample& o) { return !ladders().empty() && ladderAt(p, o); };
  registerVehicleKinds();
  registerFlight();
  engine().addUpdateHook(remotePlayers);   // controllers.cpp (after the network's hook: it moves them first)
  registerCameraRig();
  registerFeelTests();
  {
    ComponentType t{"Joint", "Physics", "Joins this entity's body to another entity's body (or the world).", {}, [] { return std::make_unique<Joint>(); }};
    t.fields = {
        enumField(KFIELD(Joint, type, FieldType::Enum), kJointTypes),
        KFIELD(Joint, other, FieldType::Int, 0, 0, "entity id of the other body (0 = the world)"),
        KFIELD(Joint, anchor, FieldType::Vec3, -20, 20, "attachment point, this entity's local space"),
        KFIELD(Joint, otherAnchor, FieldType::Vec3, -20, 20, "Distance: the other end (other entity's space; world: this one's)"),
        KFIELD(Joint, axis, FieldType::Vec3, -1, 1, "hinge / slider / cone axis, local"),
        KFIELD(Joint, zeroAngle, FieldType::Float, -180, 180, "hinge: the angle the pose in the scene reads (a door saved 45 deg open: 45); limits and motor positions count from 0"),
        inGroup(KFIELD(Joint, limits, FieldType::Bool), "Limits"),
        inGroup(KFIELD(Joint, limitMin, FieldType::Float, -180, 180, "hinge: degrees, slider/distance: metres"), "Limits"),
        inGroup(KFIELD(Joint, limitMax, FieldType::Float, -180, 180, "hinge/cone: degrees, slider/distance: metres"), "Limits"),
        inGroup(KFIELD(Joint, springFrequency, FieldType::Float, 0, 20, "soft limits (Hz, 0 = hard)"), "Limits"),
        inGroup(KFIELD(Joint, springDamping, FieldType::Float, 0, 2), "Limits"),
        inGroup(enumField(KFIELD(Joint, motor, FieldType::Enum), {"Off", "Velocity", "Position"}), "Motor"),
        inGroup(KFIELD(Joint, motorTarget, FieldType::Float, 0, 0, "hinge: deg/s or deg; slider: m/s or m"), "Motor"),
        inGroup(KFIELD(Joint, motorMaxForce, FieldType::Float, 0, 1e6f, "N or N m"), "Motor"),
        inGroup(KFIELD(Joint, friction, FieldType::Float, 0, 1e5f, "N or N m"), "Motor"),
        inGroup(KFIELD(Joint, breakForce, FieldType::Float, 0, 1e7f, "N (0 = never)"), "Breaking"),
        inGroup(KFIELD(Joint, breakTorque, FieldType::Float, 0, 1e7f, "N m (0 = never)"), "Breaking"),
        inGroup(KFIELD(Joint, broken, FieldType::Bool), "Breaking"),
    };
    registerComponentType(t);
  }

  registerCommand("physics.debug", "physics.debug [on|off|shapes|terrain|contacts|joints|velocities] [radius m]: debug drawing", [](auto& a) {
    auto& D = physicsDebug();
    if (a.size() < 2) D.on = !D.on;
    for (size_t i = 1; i < a.size(); i++) {
      const std::string& w = a[i];
      if (w == "on") D.on = true;
      else if (w == "off") D.on = false;
      else if (w == "shapes") D.opts.shapes = !D.opts.shapes, D.on = true;
      else if (w == "terrain") D.opts.terrain = !D.opts.terrain, D.on = true;
      else if (w == "contacts") D.opts.contacts = !D.opts.contacts, D.on = true;
      else if (w == "joints") D.opts.joints = !D.opts.joints, D.on = true;
      else if (w == "velocities") D.opts.velocities = !D.opts.velocities, D.on = true;
      else if (isdigit((unsigned char)w[0])) D.opts.radius = std::stod(w);
      else return fail("unknown option " + w);
    }
    return json{{"on", D.on}, {"shapes", D.opts.shapes}, {"terrain", D.opts.terrain}, {"contacts", D.opts.contacts}, {"joints", D.opts.joints},
                {"velocities", D.opts.velocities}, {"radius", D.opts.radius}};
  });
  registerCommand("physics.info", "bodies, vehicles, joints, water, events of the last step", [](auto&) {
    Physics& P = physics();
    json counts = json::object();
    for (auto& e : P.events()) counts[contactKindName(e.kind)] = counts.value(contactKindName(e.kind), 0) + 1;
    return json{{"bodies", P.bodyCount()}, {"active", P.activeCount()}, {"vehicles", P.vehicleCount()}, {"joints", P.jointCount()},
                {"generation", P.generation()}, {"steps", P.stepCount()}, {"water", {{"on", P.water.on}, {"radius", P.water.radius}}},
                {"hitSpeed", P.hitSpeed}, {"lastStepEvents", counts}};
  });
  registerCommand("physics.layers", "physics.layers [A B on|off]: the collision matrix (or set one pair)", [](auto& a) {
    Physics& P = physics();
    auto find = [](const std::string& n) {
      auto it = std::find(kLayerNames.begin(), kLayerNames.end(), n);
      return it == kLayerNames.end() ? -1 : (int)(it - kLayerNames.begin());
    };
    if (a.size() >= 4) {
      int x = find(a[1]), y = find(a[2]);
      if (x < 1 || y < 1) return fail("layers: Static Dynamic Character Vehicle Trigger Debris");
      P.setLayersCollide((PhysLayer)x, (PhysLayer)y, a[3] == "on" || a[3] == "1" || a[3] == "true");
    }
    json r = json::object();
    for (int x = 1; x < (int)PhysLayer::Count; x++) {
      json l = json::array();
      for (int y = 1; y < (int)PhysLayer::Count; y++)
        if (P.layersCollide((PhysLayer)x, (PhysLayer)y)) l.push_back(kLayerNames[y]);
      r[kLayerNames[x]] = l;
    }
    return r;
  });
  registerCommand("physics.events", "physics.events [n]: the latest contact events (kind, entities, speed, impulse)", [](auto& a) {
    size_t n = a.size() > 1 ? std::stoul(a[1]) : 20;
    auto& q = recentEvents();
    json r = json::array();
    for (size_t i = q.size() > n ? q.size() - n : 0; i < q.size(); i++) {
      json j = eventJson(engine().scene, q[i].e);
      j["t"] = q[i].time;
      r.push_back(j);
    }
    return r;
  });
  registerCommand("physics.ray", "physics.ray cam|x y z dx dy dz [max] [all]: raycast in the active frame (all = every body hit)", [](auto& a) {
    size_t i = 1;
    dvec3 o;
    vec3 d;
    if (!rayArgs(a, i, o, d)) return fail("physics.ray cam|x y z dx dy dz [max] [all]");
    double mx = i < a.size() && a[i] != "all" ? std::stod(a[i++]) : 100.0;
    bool all = i < a.size() && a[i] == "all";
    Scene& s = engine().scene;
    if (all) {
      std::vector<RayHit> hs;
      physics().raycastAll(o, d, mx, hs);
      json r = json::array();
      for (auto& h : hs) r.push_back(hitJson(s, h));
      return r;
    }
    RayHit h;
    if (!physics().raycast(o, d, mx, h)) return json(nullptr);
    return hitJson(s, h);
  });
  registerCommand("physics.sphere", "physics.sphere cam|x y z dx dy dz radius [max]: sphere cast in the active frame", [](auto& a) {
    size_t i = 1;
    dvec3 o;
    vec3 d;
    if (!rayArgs(a, i, o, d) || i >= a.size()) return fail("physics.sphere cam|x y z dx dy dz radius [max]");
    float r = std::stof(a[i++]);
    double mx = i < a.size() ? std::stod(a[i]) : 100.0;
    RayHit h;
    if (!physics().sphereCast(o, r, d, mx, h)) return json(nullptr);
    return hitJson(engine().scene, h);
  });
  registerCommand("physics.overlap", "physics.overlap x y z radius [sensors]: bodies within a sphere (active frame)", [](auto& a) {
    if (a.size() < 5) return fail("physics.overlap x y z radius [sensors]");
    QueryFilter f;
    f.sensors = a.size() > 5 && a[5] == "sensors";
    std::vector<RayHit> hs;
    physics().overlapSphere(dvec3(std::stod(a[1]), std::stod(a[2]), std::stod(a[3])), std::stof(a[4]), hs, f);
    json r = json::array();
    for (auto& h : hs) r.push_back(hitJson(engine().scene, h));
    return r;
  });
  registerCommand("physics.vehicles", "every vehicle: entity, position, telemetry", [](auto&) {
    Scene& s = engine().scene;
    json r = json::array();
    for (auto& [id, e] : s.entities())
      if (auto* v = e->get<Vehicle>()) {
        json j = {{"id", id}, {"name", e->name}, {"alive", v->alive()}, {"pos", {e->pos.x, e->pos.y, e->pos.z}}};
        if (v->alive()) j["telemetry"] = telemetryJson(v->telemetry);
        r.push_back(j);
      }
    return r;
  });
  registerCommand("physics.joints", "every Joint: entity, type, other, live, broken, value (deg or m)", [](auto&) {
    Scene& s = engine().scene;
    json r = json::array();
    for (auto& [id, e] : s.entities())
      if (auto* j = e->get<Joint>())
        r.push_back({{"id", id}, {"name", e->name}, {"type", kJointTypes[(int)j->type]}, {"other", j->other},
                     {"live", j->id != NO_JOINT && physics().jointExists(j->id)}, {"broken", j->broken}, {"value", j->value()}});
    return r;
  });
  registerCommand("physics.teleport", "physics.teleport <entity> x y z [qw qx qy qz]: move an entity with its body/character (frame metres)", [](auto& a) {
    Scene& s = engine().scene;
    Entity* e = a.size() > 4 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? s.get((u32)std::stoul(a[1])) : s.find(a[1])) : nullptr;
    if (!e) return fail("physics.teleport <entity> x y z [qw qx qy qz]");
    dvec3 p(std::stod(a[2]), std::stod(a[3]), std::stod(a[4]));
    e->pos = p;
    if (a.size() > 8) e->rot = glm::normalize(dquat(std::stod(a[5]), std::stod(a[6]), std::stod(a[7]), std::stod(a[8])));
    if (Character* c = engine().character(e->id, false)) c->setPosition(p), c->setVelocity(vec3(0));
    if (BodyId b = entityBody(e); b != NO_BODY) physics().setTransform(b, p, e->rot), physics().setVelocity(b, vec3(0));
    for (auto& [id, o] : s.entities())   // joints anchor where they were made: re-make the ones on this entity
      if (Joint* j = o->get<Joint>(); j && j->id != NO_JOINT && (o.get() == e || (u32)j->other == e->id)) {
        if (j->gen == physics().generation()) physics().removeJoint(j->id);
        j->id = NO_JOINT;
      }
    return json("ok");
  });
  registerCommand("physics.feel", "physics.feel [n]: the latest feel events (steps, landings, jumps, impacts) with their surfaces", [](auto& a) {
    size_t n = a.size() > 1 ? std::stoul(a[1]) : 20;
    auto& q = feelLog();
    json r = json::array();
    for (size_t i = q.size() > n ? q.size() - n : 0; i < q.size(); i++) {
      const FeelEvent& e = q[i].second;
      r.push_back({{"t", q[i].first}, {"kind", e.kind}, {"entity", e.entity}, {"speed", e.speed}, {"surface", e.surface},
                   {"name", e.surface >= 0 ? surface(e.surface).name : e.surface == -2 ? "ladder" : ""}, {"sound", surfaceSound(e.surface)}});
    }
    return r;
  });
  registerCommand("physics.surfaces", "the surfaces (data/materials.json physics fields): friction, restitution, grip, traction, speed, sound", [](auto&) {
    json r = json::array();
    for (int i = 0; i < surfaceCount(); i++) {
      const PhysSurface& x = surface(i);
      r.push_back({{"i", i}, {"name", x.name}, {"friction", x.friction}, {"restitution", x.restitution}, {"grip", x.grip}, {"traction", x.traction},
                   {"speed", x.speed}, {"sound", x.sound}});
    }
    return r;
  });
  registerCommand("physics.gravity", "physics.gravity [depth fractions...]: gravity of the active frame's planet at its surface and at fractions of its radius (inside it falls to 0 at the centre)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* f = sc.get(sc.activeFrame);
    Body* b = f ? f->get<Body>() : nullptr;
    if (!b) return json{{"error", "the active frame is not a planet"}};
    json r = json::array();
    std::vector<double> fr = {2.0, 1.5, 1.0, 0.75, 0.5, 0.25, 0.0};
    if (a.size() > 1) {
      fr.clear();
      for (size_t i = 1; i < a.size(); i++) fr.push_back(std::stod(a[i]));
    }
    for (double k : fr) r.push_back({{"radiusFraction", k}, {"g", glm::length(b->gravityAt(dvec3(0, b->radius * k, 0)))}});
    return json{{"radius", b->radius}, {"surfaceG", b->surfaceGravity()}, {"spin", physics().frameSpin.y}, {"samples", r}};
  });
  registerCommand("physics.interp", "physics.interp [on|off]: drawn poses between physics steps (off: raw step poses, to compare)", [](auto& a) {
    if (a.size() > 1) physics().interpolate = a[1] == "on" || a[1] == "1";
    return json{{"interpolate", physics().interpolate}, {"alpha", physics().alpha()}, {"stepRate", physics().stepRate}};
  });
  editorAddPanel("Physics", panel);
}

}  // namespace kosmos
