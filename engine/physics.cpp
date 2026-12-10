// physics.cpp: Jolt Physics wrapper. See physics.h. Sections: layers, the world (gravity, buoyancy, Coriolis, contacts),
// stepping (fixed steps, drawn-pose interpolation, step hooks), bodies, surfaces, queries, joints, ragdolls, debug
// drawing, shapes. Characters are in physics_character.cpp, vehicles in physics_vehicle.cpp (physics_internal.h).
#include "physics_internal.h"

#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Renderer/DebugRendererSimple.h>

using namespace JPH;

namespace kosmos {

dvec3 gravityOf(const Physics* P, dvec3 p) {
  dvec3 g = P->gravityAt(p);
  return std::isfinite(g.x) && std::isfinite(g.y) && std::isfinite(g.z) ? g : dvec3(0);
}

// ---- layers ---------------------------------------------------------------------------------------------------------
static int bpOf(ObjectLayer l) {   // broad phase: 0 static, 1 moving, 2 triggers, 3 debris
  if (l == OL(PhysLayer::Static)) return 0;
  if (l == OL(PhysLayer::Trigger)) return 2;
  if (l == OL(PhysLayer::Debris)) return 3;
  return 1;
}
const char* physLayerName(PhysLayer l) {
  static const char* n[] = {"Auto", "Static", "Dynamic", "Character", "Vehicle", "Trigger", "Debris"};
  return (int)l < (int)PhysLayer::Count ? n[(int)l] : "None";
}
const char* contactKindName(ContactKind k) {
  static const char* n[] = {"Begin", "End", "Hit", "TriggerEnter", "TriggerExit", "JointBreak"};
  return n[std::min((int)k, 5)];
}
void LayerMasks::set(int a, int b, bool on) {
  if (on) mask[a] |= 1u << b, mask[b] |= 1u << a;
  else mask[a] &= ~(1u << b), mask[b] &= ~(1u << a);
  for (auto& m : bpMask) m = 0;
  for (int l = 1; l < NUM_LAYERS; l++) bpMask[bpOf((ObjectLayer)l)] |= 1u << l;
}
void LayerMasks::defaults() {
  for (auto& m : mask) m = 0;
  using P = PhysLayer;
  auto on = [&](P a, std::initializer_list<P> bs) { for (P b : bs) set((int)a, (int)b, true); };
  on(P::Static, {P::Dynamic, P::Character, P::Vehicle, P::Debris});
  on(P::Dynamic, {P::Dynamic, P::Character, P::Vehicle, P::Trigger, P::Debris});
  on(P::Character, {P::Character, P::Vehicle, P::Trigger});
  on(P::Vehicle, {P::Vehicle, P::Trigger, P::Debris});
}
BroadPhaseLayer BPLayers::GetBroadPhaseLayer(ObjectLayer l) const { return BroadPhaseLayer((BroadPhaseLayer::Type)bpOf(l)); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
const char* BPLayers::GetBroadPhaseLayerName(BroadPhaseLayer l) const {
  static const char* n[] = {"STATIC", "MOVING", "TRIGGER", "DEBRIS"};
  return n[l.GetValue() & 3];
}
#endif

class DbgRenderer final : public DebugRendererSimple {
 public:
  const DebugLineFn* fn = nullptr;
  const Physics::Impl* P = nullptr;
  void DrawLine(RVec3Arg a, RVec3Arg b, ColorArg c) override {
    if (fn) (*fn)(P->toD(a), P->toD(b), vec4(c.r, c.g, c.b, c.a) / 255.0f);
  }
  void DrawText3D(RVec3Arg, const string_view&, ColorArg, float) override {}
};

// ---- the world --------------------------------------------------------------------------------------------------------
// gravity toward the planet (scaled per body by its gravity factor), Coriolis for fast bodies in a spinning frame, and
// buoyancy in the ocean
void Physics::Impl::OnStep(const PhysicsStepListenerContext& ctx) {
  const BodyLockInterface& li = ctx.mPhysicsSystem->GetBodyLockInterfaceNoLock();
  BodyIDVector ids;
  ctx.mPhysicsSystem->GetActiveBodies(EBodyType::RigidBody, ids);
  const Water w = owner->water;
  const Vec3 spin = toJ(owner->frameSpin);
  const float cor2 = owner->coriolisSpeed * owner->coriolisSpeed;
  const bool coriolis = owner->coriolisSpeed > 0 && spin.LengthSq() > 1e-12f;
  for (const BodyID& id : ids) {
    BodyLockWrite lock(li, id);
    if (!lock.Succeeded()) continue;
    Body& b = lock.GetBody();
    if (!b.IsDynamic()) continue;
    MotionProperties* mp = b.GetMotionProperties();
    RVec3 com = b.GetCenterOfMassPosition();
    dvec3 g = gravityOf(owner, toD(com));
    float gf = mp->GetGravityFactor();
    if (gf != 0) b.AddForce(toJ(g) * gf / mp->GetInverseMass());
    if (coriolis) {   // -2 w x v (the frame turns under a fast body: it is not dragged round with the ground)
      Vec3 v = b.GetLinearVelocity();
      if (v.LengthSq() > cor2) b.AddForce(-2.0f * spin.Cross(v) / mp->GetInverseMass());
    }
    if (!w.on) continue;
    dvec3 rel = toD(com) - w.center;
    double r = w.flat ? glm::dot(toD(com), w.up) : glm::length(rel);   // height (flat) or distance from the centre
    if ((!w.flat && r < 1e-3) || r - b.GetWorldSpaceBounds().GetExtent().Length() > w.radius + (w.waves ? 6.0 : 0.0)) continue;   // (+ crests)
    float vol = b.GetShape()->GetVolume();
    if (vol <= 0) continue;
    dvec3 n = w.flat ? w.up : rel / r;
    float buoy = w.density * vol * mp->GetInverseMass();   // = water density / body density
    float gs = vehicleBodies.count(id.GetIndexAndSequenceNumber()) ? 1.0f : gf;
    dvec3 surf = w.flat ? toD(com) - w.up * (r - w.radius) : w.center + n * w.radius;
    vec3 flow(0);
    if (w.waves) {   // ride the waves that are drawn (water_sim.cpp): their surface, slope and motion under the body
      dvec3 ws;
      vec3 wn;
      if (w.waves(toD(com), ws, wn, flow)) surf = ws, n = dvec3(wn);
    }
    b.ApplyBuoyancyImpulse(toR(surf), toJ(n), buoy, w.linearDrag, w.angularDrag, toJ(flow), toJ(g) * gs, ctx.mDeltaTime);
  }
}

int Physics::Impl::surfaceOf(const Body& b, const SubShapeID& sub) const {
  if (const auto* m = b.IsSoftBody() ? nullptr : dynamic_cast<const SurfaceMat*>(b.GetShape()->GetMaterial(sub))) return m->index;
  auto it = bodySurfaces.find(b.GetID().GetIndexAndSequenceNumber());
  return it == bodySurfaces.end() ? -1 : it->second;
}

// contacts: Begin/End per body pair (counting sub-shape contacts), Hit for fast new contacts
void Physics::Impl::OnContactAdded(const Body& b1, const Body& b2, const ContactManifold& m, ContactSettings& cs) {
  bool sensor = b1.IsSensor() || b2.IsSensor();
  RVec3 p = m.GetWorldSpaceContactPointOn1(0);
  Vec3 n = m.mWorldSpaceNormal;
  float approach = 0, imp = 0;
  if (!sensor) {
    approach = std::max(0.0f, -(b2.GetPointVelocity(p) - b1.GetPointVelocity(p)).Dot(n));
    float i1 = b1.IsDynamic() ? b1.GetMotionProperties()->GetInverseMass() : 0.0f;
    float i2 = b2.IsDynamic() ? b2.GetMotionProperties()->GetInverseMass() : 0.0f;
    if (i1 + i2 > 0) imp = approach * (1 + cs.mCombinedRestitution) / (i1 + i2);
  }
  ContactEvent e;
  e.bodyA = b1.GetID().GetIndexAndSequenceNumber();
  e.bodyB = b2.GetID().GetIndexAndSequenceNumber();
  e.userA = b1.GetUserData();
  e.userB = b2.GetUserData();
  e.point = toD(p);
  e.normal = toF(n);
  e.speed = approach;
  if (!sensor) e.surfaceA = surfaceOf(b1, m.mSubShapeID1), e.surfaceB = surfaceOf(b2, m.mSubShapeID2);
  std::lock_guard lk(cmu);
  if (owner->debugContacts) dbgContacts.push_back({p, n});
  ContactPair& pr = pairs[pairKey(b1.GetID(), b2.GetID())];
  if (pr.n++ == 0) {
    pr.ua = e.userA, pr.ub = e.userB, pr.sensor = sensor;
    e.kind = sensor ? ContactKind::TriggerEnter : ContactKind::Begin;
    pending.push_back(e);
  }
  if (!sensor && approach >= owner->hitSpeed) {
    e.kind = ContactKind::Hit;
    e.impulse = imp;
    pending.push_back(e);
  }
}
void Physics::Impl::OnContactPersisted(const Body&, const Body&, const ContactManifold& m, ContactSettings&) {
  if (!owner->debugContacts) return;
  std::lock_guard lk(cmu);
  dbgContacts.push_back({m.GetWorldSpaceContactPointOn1(0), m.mWorldSpaceNormal});
}
void Physics::Impl::OnContactRemoved(const SubShapeIDPair& sp) {
  std::lock_guard lk(cmu);
  auto it = pairs.find(pairKey(sp.GetBody1ID(), sp.GetBody2ID()));
  if (it == pairs.end() || --it->second.n > 0) return;
  ContactEvent e;
  e.kind = it->second.sensor ? ContactKind::TriggerExit : ContactKind::End;
  e.bodyA = sp.GetBody1ID().GetIndexAndSequenceNumber();
  e.bodyB = sp.GetBody2ID().GetIndexAndSequenceNumber();
  e.userA = it->second.ua;
  e.userB = it->second.ub;
  pending.push_back(e);
  pairs.erase(it);
}

// the moving bodies' poses before a step: drawn poses interpolate from them to where the step leaves them
void Physics::Impl::capturePrev() {
  BodyIDVector ids;
  sys.GetActiveBodies(EBodyType::RigidBody, ids);
  const BodyInterface& b = sys.GetBodyInterfaceNoLock();
  u64 s = owner->stepCount();
  for (const BodyID& id : ids) {
    RVec3 p;
    Quat q;
    b.GetPositionAndRotation(id, p, q);
    PrevPose& pp = prev[id.GetIndexAndSequenceNumber()];
    pp.pos = toD(p);
    pp.rot = fromQ(q);
    pp.step = s;
  }
  if (prev.size() > ids.size() * 2 + 256)   // drop bodies that went to sleep long ago
    std::erase_if(prev, [&](auto& kv) { return kv.second.step + 2 < s; });
}


// ---- surfaces ---------------------------------------------------------------------------------------------------------
// One SurfaceMat per voxel material index, embedded in a static array (never freed: mesh shapes on worker threads point
// at them). Their numbers live in g_surfaces, swapped whole on reload (readers take the shared_ptr).
static constexpr int MAX_SURF = Materials::MAX;
static std::array<SurfaceMat, MAX_SURF>& surfMats() {
  static std::array<SurfaceMat, MAX_SURF>* a = [] {
    auto* arr = new std::array<SurfaceMat, MAX_SURF>();
    for (int i = 0; i < MAX_SURF; i++) (*arr)[i].index = i, (*arr)[i].SetEmbedded();
    return arr;
  }();
  return *a;
}
const SurfaceMat* surfaceMat(int i) { return i >= 0 && i < MAX_SURF ? &surfMats()[i] : nullptr; }
int surfaceIndexOf(const Body& b, const SubShapeID& sub) {
  if (b.IsSoftBody()) return -1;   // (soft bodies pass no triangle: their shape would read past its faces)
  const PhysicsMaterial* m = b.GetShape()->GetMaterial(sub);
  auto& a = surfMats();
  if (m < (const PhysicsMaterial*)&a[0] || m > (const PhysicsMaterial*)&a[MAX_SURF - 1]) return -1;
  return static_cast<const SurfaceMat*>(m)->index;
}
// the table: a fixed array of plain values written on the main thread at reload; readers (contact callbacks on
// worker threads) read single floats, so a reload mid-step only mixes old and new numbers for one step
static std::array<PhysSurface, MAX_SURF> g_surf;
static std::atomic<int> g_surfCount{0};
const PhysSurface& surface(int i) {
  static const PhysSurface def;
  return i >= 0 && i < g_surfCount.load(std::memory_order_relaxed) ? g_surf[i] : def;
}
int surfaceIndex(const std::string& name) {
  for (int i = 0; i < g_surfCount; i++)
    if (g_surf[i].name == name) return i;
  return -1;
}
int surfaceCount() { return g_surfCount; }
void loadSurfaces() {
  json j;
  auto l = std::make_unique<std::vector<PhysSurface>>();
  if (loadJson(paths::data("materials.json"), j) && j.contains("materials"))
    for (auto& e : j["materials"]) {
      PhysSurface s;
      s.name = e.value("name", "?");
      s.friction = e.value("friction", s.friction);
      s.restitution = e.value("restitution", s.restitution);
      s.grip = e.value("grip", s.grip);
      s.traction = e.value("traction", s.traction);
      s.speed = e.value("speed", s.speed);
      s.sound = e.value("sound", s.sound);
      l->push_back(s);
      if ((int)l->size() >= MAX_SURF) break;
    }
  int n = std::min((int)l->size(), MAX_SURF);
  for (int i = 0; i < n; i++) {   // (strings are only read on the main thread)
    g_surf[i].name = (*l)[i].name, g_surf[i].sound = (*l)[i].sound;
    g_surf[i].friction = (*l)[i].friction, g_surf[i].restitution = (*l)[i].restitution;
    g_surf[i].grip = (*l)[i].grip, g_surf[i].traction = (*l)[i].traction, g_surf[i].speed = (*l)[i].speed;
  }
  g_surfCount = n;
}

static void joltTrace(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char buf[1024];
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  KLOG("jolt: %s", buf);
}

static bool g_joltGlobal = false;

bool Physics::init() { return initWorld(nullptr, 65536); }
bool Physics::initSub(Physics& main, int maxBodies) { return main.impl_ && initWorld(&main, std::max(64, maxBodies)); }

bool Physics::initWorld(Physics* main, int maxBodies) {
  if (impl_) return true;
  if (!g_joltGlobal) {
    RegisterDefaultAllocator();
    Trace = joltTrace;
    Factory::sInstance = new Factory();
    RegisterTypes();
    g_joltGlobal = true;
  }
  impl_ = new Impl();
  impl_->owner = this;
  impl_->masks.defaults();
  impl_->ovb.m = impl_->op.m = &impl_->masks;
  impl_->temp = std::make_unique<TempAllocatorImpl>(main ? 4 * 1024 * 1024 : 32 * 1024 * 1024);
  int th = std::max(1, (int)std::thread::hardware_concurrency() / 2 - 1);
  if (main) impl_->jobs = main->impl_->jobs;   // a sub-world (a ship's interior): the main world's threads
  else {
    impl_->ownJobs = std::make_unique<JobSystemThreadPool>(cMaxPhysicsJobs, cMaxPhysicsBarriers, th);
    impl_->jobs = impl_->ownJobs.get();
  }
  uint mb = (uint)maxBodies;
  impl_->sys.Init(mb, 0, mb, std::max(1024u, mb / 3), impl_->bp, impl_->ovb, impl_->op);
  impl_->sys.SetGravity(Vec3::sZero());   // gravity is ours (OnStep), per body, toward the planet
  PhysicsSettings ps = impl_->sys.GetPhysicsSettings();
  ps.mStepListenerBatchesPerJob = INT_MAX;   // gravity + vehicle listeners run in order on one job (no races)
  impl_->sys.SetPhysicsSettings(ps);
  impl_->sys.AddStepListener(impl_);
  impl_->sys.SetContactListener(impl_);
  // per-triangle surfaces (terrain): friction and restitution from the triangle's surface, else the body's
  impl_->sys.SetCombineFriction([](const Body& b1, const SubShapeID& s1, const Body& b2, const SubShapeID& s2) {
    int a = surfaceIndexOf(b1, s1), b = surfaceIndexOf(b2, s2);
    float f1 = a >= 0 ? surface(a).friction : b1.GetFriction(), f2 = b >= 0 ? surface(b).friction : b2.GetFriction();
    return std::sqrt(std::max(0.0f, f1 * f2));
  });
  impl_->sys.SetCombineRestitution([](const Body& b1, const SubShapeID& s1, const Body& b2, const SubShapeID& s2) {
    int a = surfaceIndexOf(b1, s1), b = surfaceIndexOf(b2, s2);
    return std::max(a >= 0 ? surface(a).restitution : b1.GetRestitution(), b >= 0 ? surface(b).restitution : b2.GetRestitution());
  });
  accum_ = 0;
  if (main) {
    clock = main;
    return true;
  }
  loadSurfaces();
  KLOG("physics: Jolt ready (%d threads, double precision)", th);
  return true;
}

void Physics::shutdown() {
  if (!impl_) return;
  clear();
  impl_->sys.RemoveStepListener(impl_);
  impl_->sys.SetContactListener(nullptr);
  delete impl_;
  impl_ = nullptr;
}

void Physics::clear() {
  if (!impl_) return;
  for (auto& [id, r] : impl_->ragdolls) r->RemoveFromPhysicsSystem();
  impl_->ragdolls.clear();   // (a ragdoll destroys its own bodies)
  for (auto& [id, j] : impl_->joints)
    if (j.c) impl_->sys.RemoveConstraint(j.c);
  impl_->joints.clear();
  std::vector<u32> vs;
  for (auto& [id, v] : impl_->vehicles) vs.push_back(id);
  for (u32 id : vs) impl_->removeVehicle(id);
  for (auto* c : impl_->chars) delete c;
  impl_->chars.clear();
  BodyIDVector ids;
  impl_->sys.GetBodies(ids);
  BodyInterface& bi = impl_->bi();
  for (auto& id : ids) {
    if (bi.IsAdded(id)) bi.RemoveBody(id);
    bi.DestroyBody(id);
  }
  std::lock_guard lk(impl_->cmu);
  impl_->pairs.clear();
  impl_->pending.clear();
  impl_->events.clear();
  impl_->dbgContacts.clear();
  impl_->prev.clear();
  impl_->bodySurfaces.clear();
  gen_++;
  impl_->origin = dvec3(0);   // an empty world starts at the frame's origin again
}

static std::vector<std::function<void(dvec3, dvec3)>>& rebaseListeners() {
  static std::vector<std::function<void(dvec3, dvec3)>> v;
  return v;
}
void Physics::addRebaseListener(std::function<void(dvec3, dvec3)> fn) { rebaseListeners().push_back(std::move(fn)); }
dvec3 Physics::origin() const { return impl_ ? impl_->origin : dvec3(0); }
void Physics::setOrigin(dvec3 o) {
  if (!impl_) return;
  dvec3 from = impl_->origin;
  if (o == from) return;
  {   // move the simulated world by -(o - from): every body, character and world-anchored joint
    dvec3 dd = o - from;
    RVec3 d(dd.x, dd.y, dd.z);
    BodyInterface& bi = impl_->bi();
    BodyIDVector ids;
    impl_->sys.GetBodies(ids);
    for (auto& id : ids) bi.SetPosition(id, bi.GetPosition(id) - d, EActivation::DontActivate);
    for (auto* c : impl_->chars) c->cv->SetPosition(c->cv->GetPosition() - d);
    for (auto& [jid, j] : impl_->joints)
      if (j.b.IsInvalid()) {   // anchored to the world: its anchor lives in Jolt's space
        j.lbW -= d;
        if (j.c) j.c->NotifyShapeChanged(BodyID(), Vec3((float)dd.x, (float)dd.y, (float)dd.z));
      }
    std::lock_guard lk(impl_->cmu);
    impl_->dbgContacts.clear();
  }
  impl_->origin = o;
  if (this == &physics())   // (listeners hear about the main world only)
    for (auto& fn : rebaseListeners()) fn(from, o);
}

void Physics::step(float dt) {
  if (!impl_) return;
  const float h = 1.0f / std::clamp(stepRate, 10.0f, 1000.0f);
  const int maxSteps = std::max(4, (int)std::ceil(stepRate / 30.0f));   // catch up to 1/30 s per frame
  accum_ += std::min(dt, 0.1f);
  impl_->events.clear();
  static u64 surfVersion = 0;   // materials.json was saved: the surfaces follow
  if (materials().version() != surfVersion) surfVersion = materials().version(), loadSurfaces();
  int n = 0;
  while (accum_ >= h && n < maxSteps) {
    if (n == 0) {
      std::lock_guard lk(impl_->cmu);
      impl_->dbgContacts.clear();
    }
    fixedStep(h);
    accum_ -= h;
    n++;
  }
  if (n == maxSteps) accum_ = 0;
  takeEvents();
}

void Physics::fixedStep(float h) {
  for (size_t i = 0; i < impl_->stepHooks.size(); i++) impl_->stepHooks[i].second(h);   // (a hook may add hooks)
  impl_->capturePrev();
  for (auto* c : impl_->chars)
    if (c->on && !c->manual) {
      c->prevPos = c->position();
      c->substep(h);
      c->curPos = c->position();
      c->curStep = steps_ + 1;
    }
  impl_->sys.Update(h, 1, impl_->temp.get(), impl_->jobs);
  impl_->reshaped.clear();   // contacts are fresh again (vehicleTelemetry)
  impl_->checkJoints(h);
  steps_++;
}

void Physics::stepOnce(float h) {
  if (!impl_ || h <= 0) return;
  {
    std::lock_guard lk(impl_->cmu);
    impl_->dbgContacts.clear();
  }
  impl_->events.clear();
  fixedStep(h);
  takeEvents();
}

void Physics::takeEvents() {
  // hand the events over; several Hits of one pair in a step (mesh triangles) become one, the strongest
  std::lock_guard lk(impl_->cmu);
  std::unordered_map<u64, size_t> hitAt;
  for (auto& e : impl_->pending) {
    if (e.kind == ContactKind::Hit) {
      u64 k = pairKey(BodyID(e.bodyA), BodyID(e.bodyB));
      auto it = hitAt.find(k);
      if (it != hitAt.end()) {
        ContactEvent& prev = impl_->events[it->second];
        if (e.impulse > prev.impulse) prev = e;
        continue;
      }
      hitAt[k] = impl_->events.size();
    }
    impl_->events.push_back(e);
  }
  impl_->pending.clear();
}

float Physics::alpha() const {
  if (clock) return clock->alpha();
  float h = 1.0f / std::clamp(stepRate, 10.0f, 1000.0f);
  return std::clamp((float)accum_ / h, 0.0f, 1.0f);
}
bool Physics::prevPose(BodyId id, dvec3& pos, dquat& rot) const {
  if (!impl_) return false;
  auto it = impl_->prev.find(id);
  if (it == impl_->prev.end() || it->second.step + 1 != steps_) return false;
  pos = it->second.pos;
  rot = it->second.rot;
  return true;
}
void Physics::setPrevPose(BodyId id, dvec3 pos, dquat rot) {
  if (!impl_ || id == NO_BODY) return;
  PrevPose& pp = impl_->prev[id];
  pp.pos = pos;
  pp.rot = rot;
  pp.step = steps_ - 1;
}
bool Physics::drawTransform(BodyId id, dvec3& pos, dquat& rot) const {
  if (!transform(id, pos, rot)) return false;
  if (!interpolate) return true;
  auto it = impl_->prev.find(id);
  if (it == impl_->prev.end() || it->second.step + 1 != steps_) return true;   // didn't move in the last step
  double a = alpha();
  pos = glm::mix(it->second.pos, pos, a);
  rot = glm::slerp(it->second.rot, rot, a);
  return true;
}
void Physics::nudge(BodyId id, dvec3 dpos, dquat drot) {
  if (!impl_ || id == NO_BODY || !exists(id)) return;
  dvec3 p;
  dquat q;
  transform(id, p, q);
  impl_->bi().SetPositionAndRotation(BodyID(id), impl_->toR(p + dpos), toQ(glm::normalize(drot * q)), EActivation::Activate);
  auto it = impl_->prev.find(id);
  if (it != impl_->prev.end()) it->second.pos += dpos, it->second.rot = glm::normalize(drot * it->second.rot);
}
int Physics::addStepHook(std::function<void(float)> fn) {
  if (!impl_) return 0;
  int id = impl_->nextHook++;
  impl_->stepHooks.push_back({id, std::move(fn)});
  return id;
}
void Physics::removeStepHook(int id) {
  if (impl_) std::erase_if(impl_->stepHooks, [&](auto& h) { return h.first == id; });
}

const std::vector<ContactEvent>& Physics::events() const {
  static const std::vector<ContactEvent> none;
  return impl_ ? impl_->events : none;
}

// ---- bodies ---------------------------------------------------------------------------------------------------------
BodyId Physics::add(const BodyDesc& d) {
  if (!impl_ || !d.shape || !d.shape->s) return NO_BODY;
  EMotionType mt = d.motion == Motion::Static ? EMotionType::Static : d.motion == Motion::Kinematic ? EMotionType::Kinematic : EMotionType::Dynamic;
  PhysLayer layer = d.layer != PhysLayer::Auto ? d.layer : d.sensor ? PhysLayer::Trigger : d.motion == Motion::Static ? PhysLayer::Static : PhysLayer::Dynamic;
  if (d.sensor && mt == EMotionType::Static) mt = EMotionType::Kinematic;   // active: sees sleeping bodies too
  BodyCreationSettings s(d.shape->s, impl_->toR(d.pos), toQ(d.rot), mt, OL(layer));
  s.mFriction = d.friction;
  s.mRestitution = d.restitution;
  s.mUserData = d.user;
  s.mIsSensor = d.sensor;
  if (d.sensor) s.mCollideKinematicVsNonDynamic = true;   // triggers also notice kinematic bodies (moving platforms, doors)
  s.mGravityFactor = d.gravityScale;
  s.mMaxLinearVelocity = std::max(1.0f, d.maxSpeed);
  if (d.continuous) s.mMotionQuality = EMotionQuality::LinearCast;
  if (mt == EMotionType::Dynamic) {
    MassProperties mp = d.shape->s->GetMassProperties();
    if (mp.mMass > 0) {
      mp.ScaleToMass(mp.mMass * d.density / 1000.0f);
      s.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
      s.mMassPropertiesOverride = mp;
    }
  }
  BodyID id = impl_->bi().CreateAndAddBody(s, mt == EMotionType::Static ? EActivation::DontActivate : EActivation::Activate);
  return id.IsInvalid() ? NO_BODY : id.GetIndexAndSequenceNumber();
}

void Physics::remove(BodyId id) {
  if (!impl_ || id == NO_BODY) return;
  BodyID b(id);
  if (!impl_->valid(b)) return;   // stale (cleared world, removed twice)
  impl_->removeVehicle(id);
  impl_->removeJointsOn(b);
  BodyInterface& bi = impl_->bi();
  if (bi.IsAdded(b)) bi.RemoveBody(b);
  bi.DestroyBody(b);
}
bool Physics::exists(BodyId id) const { return impl_ && id != NO_BODY && impl_->valid(BodyID(id)); }
void Physics::setShape(BodyId id, ShapePtr s) {
  if (!impl_ || id == NO_BODY || !s) return;
  impl_->bi().SetShape(BodyID(id), s->s, true, EActivation::Activate);
  impl_->reshaped.insert(id);
}
bool Physics::transform(BodyId id, dvec3& pos, dquat& rot) const {
  if (!impl_ || id == NO_BODY) return false;
  RVec3 p;
  Quat q;
  impl_->sys.GetBodyInterface().GetPositionAndRotation(BodyID(id), p, q);
  pos = impl_->toD(p);
  rot = fromQ(q);
  return true;
}
void Physics::setTransform(BodyId id, dvec3 pos, dquat rot, bool wake) {
  if (!impl_ || id == NO_BODY) return;
  impl_->prev.erase(id);   // moved by hand: drawn where it is (no sweep from the old place)
  impl_->bi().SetPositionAndRotation(BodyID(id), impl_->toR(pos), toQ(rot), wake ? EActivation::Activate : EActivation::DontActivate);
}
vec3 Physics::velocity(BodyId id) const { return impl_ && id != NO_BODY ? toF(impl_->sys.GetBodyInterface().GetLinearVelocity(BodyID(id))) : vec3(0); }
vec3 Physics::angularVelocity(BodyId id) const { return impl_ && id != NO_BODY ? toF(impl_->sys.GetBodyInterface().GetAngularVelocity(BodyID(id))) : vec3(0); }
void Physics::setMaxSpeed(BodyId id, float v) {
  if (!impl_ || id == NO_BODY) return;
  BodyLockWrite lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  if (lock.Succeeded() && lock.GetBody().GetMotionPropertiesUnchecked()) lock.GetBody().GetMotionPropertiesUnchecked()->SetMaxLinearVelocity(std::max(1.0f, v));
}
float Physics::maxSpeed(BodyId id) const {
  if (!impl_ || id == NO_BODY) return 0;
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  return lock.Succeeded() && lock.GetBody().GetMotionPropertiesUnchecked() ? lock.GetBody().GetMotionPropertiesUnchecked()->GetMaxLinearVelocity() : 0.0f;
}
dvec3 Physics::centerOfMass(BodyId id) const {
  if (!impl_ || id == NO_BODY) return dvec3(0);
  return impl_->toD(impl_->sys.GetBodyInterface().GetCenterOfMassPosition(BodyID(id)));
}
void Physics::setVelocity(BodyId id, vec3 v) {
  if (impl_ && id != NO_BODY) impl_->bi().SetLinearVelocity(BodyID(id), toJ(v));
}
void Physics::addImpulse(BodyId id, vec3 i) {
  if (impl_ && id != NO_BODY) impl_->bi().AddImpulse(BodyID(id), toJ(i));
}
void Physics::addForce(BodyId id, vec3 f) {
  if (impl_ && id != NO_BODY) impl_->bi().AddForce(BodyID(id), toJ(f));
}
void Physics::setAngularVelocity(BodyId id, vec3 w) {
  if (impl_ && id != NO_BODY) impl_->bi().SetAngularVelocity(BodyID(id), toJ(w));
}
void Physics::addTorque(BodyId id, vec3 t) {
  if (impl_ && id != NO_BODY) impl_->bi().AddTorque(BodyID(id), toJ(t));
}
void Physics::addForceAt(BodyId id, vec3 f, dvec3 p) {
  if (impl_ && id != NO_BODY) impl_->bi().AddForce(BodyID(id), toJ(f), impl_->toR(p));
}
void Physics::addImpulseAt(BodyId id, vec3 i, dvec3 p) {
  if (impl_ && id != NO_BODY) impl_->bi().AddImpulse(BodyID(id), toJ(i), impl_->toR(p));
}
void Physics::addAngularImpulse(BodyId id, vec3 i) {
  if (impl_ && id != NO_BODY) impl_->bi().AddAngularImpulse(BodyID(id), toJ(i));
}
bool Physics::buoyancy(BodyId id, dvec3 surf, vec3 up, float density, vec3 flow, float dt, float linDrag, float angDrag) {
  if (!impl_ || id == NO_BODY || dt <= 0) return false;
  bool in = false, wake = false;
  {
    BodyLockWrite lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
    if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return false;
    Body& b = lock.GetBody();
    float vol = b.GetShape()->GetVolume();
    if (vol <= 0) return false;
    float buoy = density * vol * b.GetMotionProperties()->GetInverseMass();   // water density / body density
    Vec3 g = toJ(gravityOf(this, impl_->toD(b.GetCenterOfMassPosition()))) * b.GetMotionProperties()->GetGravityFactor();
    if (impl_->vehicleBodies.count(id)) g = toJ(gravityOf(this, impl_->toD(b.GetCenterOfMassPosition())));   // (vehicles apply their own gravity)
    in = b.ApplyBuoyancyImpulse(impl_->toR(surf), toJ(up).NormalizedOr(Vec3::sAxisY()), buoy, linDrag, angDrag, toJ(flow), g, dt);
    wake = in && !b.IsActive();
  }
  // (woken after the lock is released: the locking BodyInterface inside a BodyLockWrite deadlocked: "Resource deadlock avoided")
  if (wake) impl_->bi().ActivateBody(BodyID(id));
  return in;
}
vec3 Physics::inertiaTimes(BodyId id, vec3 w) const {
  if (!impl_ || id == NO_BODY) return vec3(0);
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return vec3(0);
  const Body& b = lock.GetBody();
  Mat44 inv = b.GetInverseInertia();   // world space
  return toF(inv.Inversed3x3() * toJ(w));
}
void Physics::setBodySurface(BodyId id, int surf) {
  if (!impl_ || id == NO_BODY || !exists(id)) return;
  if (surf < 0) {
    impl_->bodySurfaces.erase(id);
    return;
  }
  impl_->bodySurfaces[id] = surf;
  const PhysSurface& s = surface(surf);
  impl_->bi().SetFriction(BodyID(id), s.friction);
  impl_->bi().SetRestitution(BodyID(id), s.restitution);
}
int Physics::bodySurface(BodyId id) const {
  if (!impl_) return -1;
  auto it = impl_->bodySurfaces.find(id);
  return it == impl_->bodySurfaces.end() ? -1 : it->second;
}
int Physics::surfaceAt(BodyId id, u32 sub) const {
  if (!impl_ || id == NO_BODY) return -1;
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  if (!lock.Succeeded()) return -1;
  SubShapeID ss;
  ss.SetValue(sub);
  return impl_->surfaceOf(lock.GetBody(), ss);
}
bool Physics::waterAt(dvec3 p, WaterSample& o) const {
  o = WaterSample{};
  if (waterQuery) return waterQuery(p, o);
  const Water& w = water;
  if (!w.on) return false;
  dvec3 up = w.flat ? w.up : (glm::length(p - w.center) > 1e-6 ? glm::normalize(p - w.center) : dvec3(0, 1, 0));
  double h = w.flat ? glm::dot(p, w.up) : glm::length(p - w.center);
  o.depth = w.radius - h;
  o.in = o.depth > 0;
  o.up = vec3(up);
  o.density = w.density;
  return true;
}
float Physics::mass(BodyId id) const {
  if (!impl_ || id == NO_BODY) return 0;
  BodyLockRead lock(impl_->sys.GetBodyLockInterface(), BodyID(id));
  if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return 0;
  float im = lock.GetBody().GetMotionProperties()->GetInverseMass();
  return im > 0 ? 1.0f / im : 0.0f;
}
u64 Physics::userOf(BodyId id) const { return impl_ && id != NO_BODY ? impl_->sys.GetBodyInterface().GetUserData(BodyID(id)) : 0; }
bool Physics::isActive(BodyId id) const { return impl_ && id != NO_BODY && impl_->sys.GetBodyInterface().IsActive(BodyID(id)); }
void Physics::wakeIn(dvec3 mn, dvec3 mx) {
  if (!impl_) return;
  ObjectLayer L = OL(PhysLayer::Dynamic);
  impl_->bi().ActivateBodiesInAABox(AABox(toJ(mn - impl_->origin), toJ(mx - impl_->origin)), impl_->sys.GetDefaultBroadPhaseLayerFilter(L), impl_->sys.GetDefaultLayerFilter(L));
}
void Physics::setLayer(BodyId id, PhysLayer l) {
  if (impl_ && id != NO_BODY && l != PhysLayer::Auto && l < PhysLayer::Count) impl_->bi().SetObjectLayer(BodyID(id), OL(l));
}
PhysLayer Physics::layerOf(BodyId id) const {
  if (!impl_ || id == NO_BODY) return PhysLayer::Auto;
  ObjectLayer l = impl_->sys.GetBodyInterface().GetObjectLayer(BodyID(id));
  return l < (ObjectLayer)PhysLayer::Count ? (PhysLayer)l : PhysLayer::Auto;
}
void Physics::setLayersCollide(PhysLayer a, PhysLayer b, bool c) {
  if (impl_ && a != PhysLayer::Auto && b != PhysLayer::Auto && a < PhysLayer::Count && b < PhysLayer::Count) impl_->masks.set((int)a, (int)b, c);
}
bool Physics::layersCollide(PhysLayer a, PhysLayer b) const { return impl_ && ((impl_->masks.mask[(int)a] >> (int)b) & 1u); }

// ---- queries --------------------------------------------------------------------------------------------------------
static void fillHit(const Physics::Impl* P, BodyID body, SubShapeID sub, RVec3 p, Vec3 normal, bool surfaceNormal, double dist, RayHit& hit) {
  hit.pos = P->toD(p);
  hit.dist = dist;
  hit.body = body.GetIndexAndSequenceNumber();
  hit.normal = toF(normal);
  BodyLockRead lock(P->sys.GetBodyLockInterface(), body);
  if (!lock.Succeeded()) return;
  if (surfaceNormal) hit.normal = toF(lock.GetBody().GetWorldSpaceSurfaceNormal(sub, p));
  hit.user = lock.GetBody().GetUserData();
}

bool Physics::raycast(dvec3 o, vec3 dir, double maxDist, RayHit& hit, BodyId ignore) const {
  QueryFilter f;
  f.ignore = ignore;
  return raycast(o, dir, maxDist, hit, f);
}
bool Physics::raycast(dvec3 o, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_ || glm::length(dir) < 1e-9f) return false;
  RRayCast ray{impl_->toR(o), toJ(glm::normalize(dir) * (float)maxDist)};
  RayCastResult res;
  QLayers lf(f.layers);
  QBodies bf(f);
  if (!impl_->sys.GetNarrowPhaseQuery().CastRay(ray, res, {}, lf, bf)) return false;
  fillHit(impl_, res.mBodyID, res.mSubShapeID2, ray.GetPointOnRay(res.mFraction), Vec3::sAxisY(), true, res.mFraction * maxDist, hit);
  return true;
}
int Physics::raycastAll(dvec3 o, vec3 dir, double maxDist, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_ || glm::length(dir) < 1e-9f) return 0;
  RRayCast ray{impl_->toR(o), toJ(glm::normalize(dir) * (float)maxDist)};
  ClosestHitPerBodyCollisionCollector<CastRayCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  impl_->sys.GetNarrowPhaseQuery().CastRay(ray, RayCastSettings(), col, {}, lf, bf);
  col.Sort();
  for (auto& r : col.mHits) {
    RayHit h;
    fillHit(impl_, r.mBodyID, r.mSubShapeID2, ray.GetPointOnRay(r.mFraction), Vec3::sAxisY(), true, r.mFraction * maxDist, h);
    hits.push_back(h);
  }
  return (int)hits.size();
}
static bool castShape(const Physics::Impl* P, const Shape* sh, dvec3 o, Quat rot, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) {
  if (glm::length(dir) < 1e-9f) return false;
  RVec3 base = P->toR(o);
  RShapeCast sc = RShapeCast::sFromWorldTransform(sh, Vec3::sOne(), RMat44::sRotationTranslation(rot, base), toJ(glm::normalize(dir) * (float)maxDist));
  ShapeCastSettings ss;
  ss.mReturnDeepestPoint = true;
  ClosestHitCollisionCollector<CastShapeCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  P->sys.GetNarrowPhaseQuery().CastShape(sc, ss, base, col, {}, lf, bf);
  if (!col.HadHit()) return false;
  const ShapeCastResult& r = col.mHit;
  fillHit(P, r.mBodyID2, r.mSubShapeID2, base + r.mContactPointOn2, -r.mPenetrationAxis.NormalizedOr(Vec3::sAxisY()), false, r.mFraction * maxDist, hit);
  return true;
}
bool Physics::sphereCast(dvec3 o, float radius, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_ || radius <= 0) return false;
  RefConst<Shape> s = new SphereShape(radius);
  return castShape(impl_, s, o, Quat::sIdentity(), dir, maxDist, hit, f);
}
bool Physics::boxCast(dvec3 o, dquat rot, vec3 h, vec3 dir, double maxDist, RayHit& hit, const QueryFilter& f) const {
  if (!impl_) return false;
  h = glm::max(h, vec3(0.01f));
  RefConst<Shape> s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, glm::min(h.x, glm::min(h.y, h.z)) * 0.5f));
  return castShape(impl_, s, o, toQ(rot), dir, maxDist, hit, f);
}
static int overlapShape(const Physics::Impl* P, const Shape* sh, dvec3 c, Quat rot, std::vector<RayHit>& hits, const QueryFilter& f) {
  hits.clear();
  RVec3 base = P->toR(c);
  CollideShapeSettings cs;
  AllHitCollisionCollector<CollideShapeCollector> col;
  QLayers lf(f.layers);
  QBodies bf(f);
  P->sys.GetNarrowPhaseQuery().CollideShape(sh, Vec3::sOne(), RMat44::sRotationTranslation(rot, base), cs, base, col, {}, lf, bf);
  std::unordered_set<u32> seen;
  for (auto& r : col.mHits) {
    if (!seen.insert(r.mBodyID2.GetIndexAndSequenceNumber()).second) continue;
    RayHit h;
    fillHit(P, r.mBodyID2, r.mSubShapeID2, base + r.mContactPointOn2, -r.mPenetrationAxis.NormalizedOr(Vec3::sAxisY()), false, 0, h);
    hits.push_back(h);
  }
  return (int)hits.size();
}
int Physics::overlapSphere(dvec3 c, float radius, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_ || radius <= 0) return 0;
  RefConst<Shape> s = new SphereShape(radius);
  return overlapShape(impl_, s, c, Quat::sIdentity(), hits, f);
}
int Physics::overlapBox(dvec3 c, dquat rot, vec3 h, std::vector<RayHit>& hits, const QueryFilter& f) const {
  hits.clear();
  if (!impl_) return 0;
  h = glm::max(h, vec3(0.01f));
  RefConst<Shape> s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, glm::min(h.x, glm::min(h.y, h.z)) * 0.5f));
  return overlapShape(impl_, s, c, toQ(rot), hits, f);
}

// ---- joints ---------------------------------------------------------------------------------------------------------
JointId Physics::addJoint(const JointDesc& d) {
  if (!impl_ || d.a == NO_BODY || !exists(d.a) || (d.b != NO_BODY && !exists(d.b)) || d.a == d.b) return NO_JOINT;
  BodyID a(d.a), b = d.b == NO_BODY ? BodyID() : BodyID(d.b);
  Vec3 axis = glm::length(d.axis) > 1e-6f ? toJ(glm::normalize(d.axis)) : Vec3::sAxisY();
  Vec3 normal = axis.GetNormalizedPerpendicular();
  RVec3 pa = impl_->toR(d.pointA), pb = impl_->toR(d.pointB);
  SpringSettings spring(ESpringMode::FrequencyAndDamping, d.springFrequency, d.springDamping);
  Ref<TwoBodyConstraintSettings> s;
  switch (d.type) {
    case JointType::Fixed: {
      auto* f = new FixedConstraintSettings;
      f->mPoint1 = f->mPoint2 = pa;
      s = f;
      break;
    }
    case JointType::Point: {
      auto* p = new PointConstraintSettings;
      p->mPoint1 = p->mPoint2 = pa;
      s = p;
      break;
    }
    case JointType::Hinge: {
      auto* h = new HingeConstraintSettings;
      h->mPoint1 = h->mPoint2 = pa;
      h->mHingeAxis1 = h->mHingeAxis2 = axis;
      h->mNormalAxis1 = h->mNormalAxis2 = normal;
      if (d.zero != 0) h->mNormalAxis2 = Quat::sRotation(axis, d.zero) * normal;   // (polishC) the pose now reads d.zero
      if (d.limits) {
        h->mLimitsMin = std::clamp(d.limitMin, -JPH_PI, 0.0f);
        h->mLimitsMax = std::clamp(d.limitMax, 0.0f, JPH_PI);
        h->mLimitsSpringSettings = spring;
      }
      h->mMaxFrictionTorque = d.friction;
      h->mMotorSettings = MotorSettings(2.0f, 1.0f);
      h->mMotorSettings.SetTorqueLimit(d.motorMaxForce);
      s = h;
      break;
    }
    case JointType::Slider: {
      auto* sl = new SliderConstraintSettings;
      sl->mPoint1 = sl->mPoint2 = pa;
      sl->mSliderAxis1 = sl->mSliderAxis2 = axis;
      sl->mNormalAxis1 = sl->mNormalAxis2 = normal;
      if (d.limits) {
        sl->mLimitsMin = std::min(d.limitMin, 0.0f);
        sl->mLimitsMax = std::max(d.limitMax, 0.0f);
        sl->mLimitsSpringSettings = spring;
      }
      sl->mMaxFrictionForce = d.friction;
      sl->mMotorSettings = MotorSettings(2.0f, 1.0f);
      sl->mMotorSettings.SetForceLimit(d.motorMaxForce);
      s = sl;
      break;
    }
    case JointType::Distance: {
      auto* di = new DistanceConstraintSettings;
      di->mPoint1 = pa;
      di->mPoint2 = pb;
      if (d.limits) {
        di->mMinDistance = std::max(0.0f, std::min(d.limitMin, d.limitMax));
        di->mMaxDistance = std::max(d.limitMin, d.limitMax);
      }
      di->mLimitsSpringSettings = spring;
      s = di;
      break;
    }
    case JointType::Cone: {
      auto* c = new ConeConstraintSettings;
      c->mPoint1 = c->mPoint2 = pa;
      c->mTwistAxis1 = c->mTwistAxis2 = axis;
      c->mHalfConeAngle = d.limits ? std::clamp(d.limitMax, 0.0f, JPH_PI) : 0.5f;
      s = c;
      break;
    }
  }
  BodyInterface& bi = impl_->bi();
  TwoBodyConstraint* c = bi.CreateConstraint(s, a, b);
  if (!c) return NO_JOINT;
  JointImpl j;
  j.c = c;
  j.type = d.type;
  j.a = a;
  j.b = b;
  j.la = Vec3(bi.GetWorldTransform(a).InversedRotationTranslation() * pa);
  if (b.IsInvalid()) j.lbW = d.type == JointType::Distance ? pb : pa;
  else j.lb = Vec3(bi.GetWorldTransform(b).InversedRotationTranslation() * (d.type == JointType::Distance ? pb : pa));
  j.breakForce = d.breakForce;
  j.breakTorque = d.breakTorque;
  j.user = d.user;
  impl_->sys.AddConstraint(c);
  bi.ActivateBody(a);
  if (!b.IsInvalid()) bi.ActivateBody(b);
  JointId id = impl_->nextJoint++;
  impl_->joints[id] = std::move(j);
  if (d.motor != MotorMode::Off) setJointMotor(id, d.motor, d.motorTarget);
  return id;
}
void Physics::removeJoint(JointId id) {
  if (!impl_) return;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end()) return;
  if (it->second.c) impl_->sys.RemoveConstraint(it->second.c);
  impl_->joints.erase(it);
}
void Physics::Impl::removeJointsOn(BodyID b) {
  for (auto it = joints.begin(); it != joints.end();) {
    if (it->second.a == b || it->second.b == b) {
      if (it->second.c) sys.RemoveConstraint(it->second.c);
      it = joints.erase(it);
    } else ++it;
  }
}
bool Physics::jointExists(JointId id) const {
  if (!impl_) return false;
  auto it = impl_->joints.find(id);
  return it != impl_->joints.end() && it->second.c;
}
int Physics::jointCount() const { return impl_ ? (int)impl_->joints.size() : 0; }
void Physics::setJointMotor(JointId id, MotorMode m, float target) {
  if (!impl_) return;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end() || !it->second.c) return;
  JointImpl& j = it->second;
  EMotorState st = m == MotorMode::Velocity ? EMotorState::Velocity : m == MotorMode::Position ? EMotorState::Position : EMotorState::Off;
  if (j.type == JointType::Hinge) {
    auto* h = static_cast<HingeConstraint*>(j.c.GetPtr());
    h->SetMotorState(st);
    if (m == MotorMode::Velocity) h->SetTargetAngularVelocity(target);
    else if (m == MotorMode::Position) h->SetTargetAngle(target);
  } else if (j.type == JointType::Slider) {
    auto* s = static_cast<SliderConstraint*>(j.c.GetPtr());
    s->SetMotorState(st);
    if (m == MotorMode::Velocity) s->SetTargetVelocity(target);
    else if (m == MotorMode::Position) s->SetTargetPosition(target);
  } else return;
  impl_->bi().ActivateBody(j.a);
  if (!j.b.IsInvalid()) impl_->bi().ActivateBody(j.b);
}
float Physics::jointValue(JointId id) const {
  if (!impl_) return 0;
  auto it = impl_->joints.find(id);
  if (it == impl_->joints.end() || !it->second.c) return 0;
  const JointImpl& j = it->second;
  if (j.type == JointType::Hinge) return static_cast<const HingeConstraint*>(j.c.GetPtr())->GetCurrentAngle();
  if (j.type == JointType::Slider) return static_cast<const SliderConstraint*>(j.c.GetPtr())->GetCurrentPosition();
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  RVec3 wa = bi.GetWorldTransform(j.a) * j.la;
  RVec3 wb = j.b.IsInvalid() ? j.lbW : bi.GetWorldTransform(j.b) * j.lb;
  RVec3 dw = wa - wb;
  return (float)glm::length(dvec3(dw.GetX(), dw.GetY(), dw.GetZ()));
}
void Physics::Impl::checkJoints(float h) {
  for (auto& [id, j] : joints) {
    if (!j.c || (j.breakForce <= 0 && j.breakTorque <= 0)) continue;
    float f = 0, t = 0;
    TwoBodyConstraint* c = j.c.GetPtr();
    switch (j.type) {
      case JointType::Fixed:
        f = static_cast<FixedConstraint*>(c)->GetTotalLambdaPosition().Length();
        t = static_cast<FixedConstraint*>(c)->GetTotalLambdaRotation().Length();
        break;
      case JointType::Point: f = static_cast<PointConstraint*>(c)->GetTotalLambdaPosition().Length(); break;
      case JointType::Hinge: {
        auto* hc = static_cast<HingeConstraint*>(c);
        auto r = hc->GetTotalLambdaRotation();
        f = hc->GetTotalLambdaPosition().Length();
        t = std::sqrt(r[0] * r[0] + r[1] * r[1]) + std::abs(hc->GetTotalLambdaRotationLimits());
        break;
      }
      case JointType::Slider: {
        auto* sc = static_cast<SliderConstraint*>(c);
        auto p = sc->GetTotalLambdaPosition();
        f = std::sqrt(p[0] * p[0] + p[1] * p[1]) + std::abs(sc->GetTotalLambdaPositionLimits());
        t = sc->GetTotalLambdaRotation().Length();
        break;
      }
      case JointType::Distance: f = std::abs(static_cast<DistanceConstraint*>(c)->GetTotalLambdaPosition()); break;
      case JointType::Cone:
        f = static_cast<ConeConstraint*>(c)->GetTotalLambdaPosition().Length();
        t = std::abs(static_cast<ConeConstraint*>(c)->GetTotalLambdaRotation());
        break;
    }
    f /= h;
    t /= h;
    bool byF = j.breakForce > 0 && f > j.breakForce, byT = j.breakTorque > 0 && t > j.breakTorque;
    if (!byF && !byT) continue;
    sys.RemoveConstraint(j.c);
    j.c = nullptr;
    ContactEvent e;
    e.kind = ContactKind::JointBreak;
    e.bodyA = j.a.GetIndexAndSequenceNumber();
    e.bodyB = j.b.IsInvalid() ? NO_BODY : j.b.GetIndexAndSequenceNumber();
    e.userA = j.user;
    e.impulse = byF ? f : t;
    e.joint = id;
    BodyLockRead lock(sys.GetBodyLockInterface(), j.a);
    if (lock.Succeeded()) e.point = toD(lock.GetBody().GetCenterOfMassPosition());
    std::lock_guard lk(cmu);
    pending.push_back(e);
  }
}
// ---- ragdolls -------------------------------------------------------------------------------------------------------
RagdollId Physics::addRagdoll(const RagdollDesc& d) {
  if (!impl_ || d.parts.empty()) return NO_RAGDOLL;
  Ref<RagdollSettings> rs = new RagdollSettings();
  rs->mSkeleton = new Skeleton();
  RVec3 origin = impl_->toR(d.parts[0].pos);
  std::vector<Mat44> mats;
  ObjectLayer layer = OL(d.layer == PhysLayer::Auto ? PhysLayer::Dynamic : d.layer);
  for (size_t i = 0; i < d.parts.size(); i++) {
    const RagdollPartDesc& p = d.parts[i];
    int parent = p.parent >= 0 && p.parent < (int)i ? p.parent : -1;
    rs->mSkeleton->AddJoint(std::to_string(i), parent);
    Ref<CapsuleShape> cap = new CapsuleShape(std::max(p.halfHeight, 0.002f), std::max(p.radius, 0.004f));
    cap->SetDensity(std::max(d.density, 1.0f));
    RagdollSettings::Part part;
    part.SetShape(cap);
    part.mPosition = impl_->toR(p.pos);
    part.mRotation = toQ(p.rot);
    part.mMotionType = EMotionType::Dynamic;
    part.mObjectLayer = layer;
    part.mMotionQuality = EMotionQuality::LinearCast;   // thin limbs must not tunnel through the ground
    part.mFriction = d.friction;
    part.mRestitution = d.restitution;
    part.mLinearDamping = d.linearDamping;
    part.mAngularDamping = d.angularDamping;
    part.mLinearVelocity = toJ(p.velocity);
    part.mAngularVelocity = toJ(p.angularVelocity);
    if (parent >= 0) {
      Ref<SwingTwistConstraintSettings> c = new SwingTwistConstraintSettings();
      c->mSpace = EConstraintSpace::LocalToBodyCOM;
      c->mPosition1 = RVec3(p.pivotParent.x, p.pivotParent.y, p.pivotParent.z);
      c->mTwistAxis1 = toJ(p.frameParent * vec3(1, 0, 0)).Normalized();
      c->mPlaneAxis1 = toJ(p.frameParent * vec3(0, 1, 0)).Normalized();
      c->mPosition2 = RVec3(p.pivotSelf.x, p.pivotSelf.y, p.pivotSelf.z);
      c->mTwistAxis2 = toJ(p.frameSelf * vec3(1, 0, 0)).Normalized();
      c->mPlaneAxis2 = toJ(p.frameSelf * vec3(0, 1, 0)).Normalized();
      c->mNormalHalfConeAngle = c->mPlaneHalfConeAngle = std::clamp(p.swing, 0.01f, 3.0f);
      c->mTwistMinAngle = std::clamp(p.twistMin, -3.1f, 0.0f);
      c->mTwistMaxAngle = std::clamp(p.twistMax, 0.0f, 3.1f);
      c->mMaxFrictionTorque = p.jointFriction;
      part.mToParent = c;
    }
    rs->mParts.push_back(part);
    mats.push_back(Mat44::sRotationTranslation(toQ(p.rot), Vec3(impl_->toR(p.pos) - origin)));
  }
  rs->Stabilize();
  rs->DisableParentChildCollisions(mats.data(), 0.0f);   // parents, and parts touching in the starting pose
  rs->CalculateBodyIndexToConstraintIndex();
  RagdollId id = impl_->nextRagdoll++;
  Ragdoll* r = rs->CreateRagdoll((CollisionGroup::GroupID)id, d.user, &impl_->sys);
  if (!r) return NO_RAGDOLL;
  r->AddToPhysicsSystem(EActivation::Activate);
  impl_->ragdolls[id] = r;
  return id;
}
void Physics::removeRagdoll(RagdollId id) {
  if (!impl_) return;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return;
  it->second->RemoveFromPhysicsSystem();
  impl_->ragdolls.erase(it);
}
bool Physics::ragdollExists(RagdollId id) const { return impl_ && impl_->ragdolls.count(id); }
int Physics::ragdollCount() const { return impl_ ? (int)impl_->ragdolls.size() : 0; }
bool Physics::ragdollPose(RagdollId id, std::vector<dvec3>& pos, std::vector<dquat>& rot) const {
  if (!impl_) return false;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return false;
  const Ragdoll& r = *it->second;
  size_t n = r.GetBodyCount();
  pos.resize(n), rot.resize(n);
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  for (size_t i = 0; i < n; i++) {
    RVec3 p;
    Quat q;
    bi.GetPositionAndRotation(r.GetBodyID((int)i), p, q);
    pos[i] = impl_->toD(p);
    rot[i] = fromQ(q);
  }
  return true;
}
void Physics::ragdollImpulse(RagdollId id, int part, vec3 imp) {
  if (!impl_) return;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return;
  Ragdoll& r = *it->second;
  BodyInterface& bi = impl_->bi();
  if (part >= 0) {
    if (part < (int)r.GetBodyCount()) bi.AddImpulse(r.GetBodyID(part), toJ(imp));
    return;
  }
  float total = 0;
  for (size_t i = 0; i < r.GetBodyCount(); i++) total += mass(r.GetBodyID((int)i).GetIndexAndSequenceNumber());
  if (total <= 0) return;
  for (size_t i = 0; i < r.GetBodyCount(); i++) {
    BodyID b = r.GetBodyID((int)i);
    bi.AddImpulse(b, toJ(imp * (mass(b.GetIndexAndSequenceNumber()) / total)));
  }
}
// (polishA) powered ragdolls: a velocity drive toward the animated pose (anim_ragdoll.cpp)
void Physics::ragdollDrive(RagdollId id, const std::vector<dvec3>& pos, const std::vector<dquat>& rot, const std::vector<float>& strength, float dt) {
  if (!impl_ || dt <= 0) return;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end()) return;
  Ragdoll& r = *it->second;
  BodyInterface& bi = impl_->bi();
  for (size_t i = 0; i < r.GetBodyCount() && i < pos.size() && i < rot.size() && i < strength.size(); i++) {
    float s = std::clamp(strength[i], 0.0f, 1.0f);
    if (s <= 0) continue;
    BodyID b = r.GetBodyID((int)i);
    RVec3 p;
    Quat q;
    bi.GetPositionAndRotation(b, p, q);
    Vec3 v = bi.GetLinearVelocity(b), w = bi.GetAngularVelocity(b);
    Vec3 vNeed = Vec3(impl_->toR(pos[i]) - p) / dt;
    Quat dq = (toQ(rot[i]) * q.Conjugated()).Normalized();
    if (dq.GetW() < 0) dq = -dq;
    Vec3 axis;
    float ang = 0;
    dq.GetAxisAngle(axis, ang);
    Vec3 wNeed = ang > 1e-5f ? axis * (ang / dt) : Vec3::sZero();
    bi.SetLinearAndAngularVelocity(b, v + (vNeed - v) * s, w + (wNeed - w) * s);
  }
}
BodyId Physics::ragdollBody(RagdollId id, int part) const {
  if (!impl_) return NO_BODY;
  auto it = impl_->ragdolls.find(id);
  if (it == impl_->ragdolls.end() || part < 0 || part >= (int)it->second->GetBodyCount()) return NO_BODY;
  return it->second->GetBodyID(part).GetIndexAndSequenceNumber();
}
int Physics::bodyCount() const { return impl_ ? (int)impl_->sys.GetNumBodies() : 0; }
int Physics::activeCount() const { return impl_ ? (int)impl_->sys.GetNumActiveBodies(EBodyType::RigidBody) : 0; }

Physics& physics() {
  static Physics p;
  return p;
}

// ---- debug drawing --------------------------------------------------------------------------------------------------
class NearFilter final : public BodyDrawFilter {
 public:
  Vec3 c;
  float r2;
  bool terrain;
  bool ShouldDraw(const Body& b) const override {
    if (!terrain && b.IsStatic() && b.GetUserData() == 0) return false;   // terrain chunk colliders
    AABox bb = b.GetWorldSpaceBounds();
    if (bb.Contains(c)) return false;   // the viewer is inside it (a first-person camera in its own capsule)
    return (bb.GetClosestPoint(c) - c).LengthSq() < r2;
  }
};
void Physics::debugDraw(const PhysicsDebug& o, const DebugLineFn& line) {
  if (!impl_) return;
  if (!impl_->dbg) impl_->dbg = std::make_unique<DbgRenderer>();
  DbgRenderer& r = *impl_->dbg;
  r.fn = &line;
  r.P = impl_;
  r.SetCameraPos(impl_->toR(o.center));
  if (o.shapes || o.velocities) {
    BodyManager::DrawSettings ds;
    ds.mDrawShape = o.shapes;
    ds.mDrawShapeWireframe = true;
    ds.mDrawShapeColor = o.sleeping ? BodyManager::EShapeColor::SleepColor : BodyManager::EShapeColor::MotionTypeColor;
    ds.mDrawVelocity = o.velocities;
    NearFilter f;
    f.c = toJ(o.center - impl_->origin);
    f.r2 = (float)(o.radius * o.radius);
    f.terrain = o.terrain;
    impl_->sys.DrawBodies(ds, &r, &f);
  }
  if (o.joints) {
    impl_->sys.DrawConstraints(&r);
    impl_->sys.DrawConstraintLimits(&r);
  }
  if (o.contacts) {
    std::lock_guard lk(impl_->cmu);
    for (auto& [p, n] : impl_->dbgContacts) {
      dvec3 c = impl_->toD(p), nn = dvec3(toF(n));
      line(c, c + nn * 0.4, vec4(1, 0.9f, 0.1f, 1));
      line(c - dvec3(0.06, 0, 0), c + dvec3(0.06, 0, 0), vec4(1, 0.3f, 0.1f, 1));
      line(c - dvec3(0, 0.06, 0), c + dvec3(0, 0.06, 0), vec4(1, 0.3f, 0.1f, 1));
      line(c - dvec3(0, 0, 0.06), c + dvec3(0, 0, 0.06), vec4(1, 0.3f, 0.1f, 1));
    }
  }
  r.fn = nullptr;
}

// ---- shapes ---------------------------------------------------------------------------------------------------------
ShapePtr makeMeshShape(const MeshData& m) {
  if (m.solidIndexCount < 3) return nullptr;
  VertexList verts;
  verts.reserve(m.verts.size());
  for (auto& v : m.verts) verts.push_back(Float3(v.x, v.y, v.z));
  // each triangle carries its voxel material's surface (the one most of its corners have): friction, grip, sounds.
  // A mesh holds up to 32 materials; past that the rest share the first.
  IndexedTriangleList tris;
  tris.reserve(m.solidIndexCount / 3);
  PhysicsMaterialList mats;
  int slot[256];
  std::fill(std::begin(slot), std::end(slot), -1);
  for (u32 i = 0; i + 2 < m.solidIndexCount; i += 3) {
    u8 a = m.verts[m.indices[i]].mat, b = m.verts[m.indices[i + 1]].mat, c = m.verts[m.indices[i + 2]].mat;
    u8 mat = (b == c) ? b : a;
    if (slot[mat] < 0 && mats.size() < 32) slot[mat] = (int)mats.size(), mats.push_back(surfaceMat(std::min<int>(mat, Materials::MAX - 1)));
    tris.push_back(IndexedTriangle(m.indices[i], m.indices[i + 1], m.indices[i + 2], (uint32)std::max(0, slot[mat])));
  }
  MeshShapeSettings s(std::move(verts), std::move(tris), std::move(mats));
  s.Sanitize();
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = r.Get();
  return p;
}
ShapePtr makeBoxShape(vec3 h) {
  float mn = std::min(h.x, std::min(h.y, h.z));
  auto p = std::make_shared<PhysShape>();
  p->s = new BoxShape(toJ(h), std::min(cDefaultConvexRadius, mn * 0.5f));
  return p;
}
ShapePtr makeSphereShape(float r) {
  auto p = std::make_shared<PhysShape>();
  p->s = new SphereShape(r);
  return p;
}
ShapePtr makeCapsuleShape(float hh, float r) {
  auto p = std::make_shared<PhysShape>();
  p->s = new CapsuleShape(hh, r);
  return p;
}
ShapePtr makeBoxesShape(const std::vector<VoxelGrid::Box>& boxes, float voxel) {
  if (boxes.empty()) return nullptr;
  auto box = [&](const VoxelGrid::Box& b) {
    vec3 mn = vec3(b.a) * voxel, mx = vec3(b.b + 1) * voxel, h = (mx - mn) * 0.5f;
    float m = std::min(h.x, std::min(h.y, h.z));
    // each box carries its voxel material's surface (friction, footsteps, tyre grip, skid sounds): data/materials.json
    return std::pair<Vec3, Ref<Shape>>(toJ((mn + mx) * 0.5f), new BoxShape(toJ(h), std::min(cDefaultConvexRadius, m * 0.5f), surfaceMat(b.m)));
  };
  auto p = std::make_shared<PhysShape>();
  if (boxes.size() == 1) {
    auto [c, sh] = box(boxes[0]);
    p->s = new RotatedTranslatedShape(c, Quat::sIdentity(), sh);
    return p;
  }
  StaticCompoundShapeSettings s;
  for (auto& b : boxes) {
    auto [c, sh] = box(b);
    s.AddShape(c, Quat::sIdentity(), sh);
  }
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  p->s = r.Get();
  return p;
}
ShapePtr makeCompoundShape(const std::vector<ShapePtr>& parts, vec3* com) {
  StaticCompoundShapeSettings s;
  const PhysShape* only = nullptr;
  int n = 0;
  for (auto& part : parts)
    if (part && part->s) s.AddShape(Vec3::sZero(), Quat::sIdentity(), part->s), only = part.get(), n++;
  if (!n) return nullptr;
  auto p = std::make_shared<PhysShape>();
  if (n == 1) p->s = only->s;
  else {
    auto r = s.Create();
    if (r.HasError()) return nullptr;
    p->s = r.Get();
  }
  if (com) *com = toF(p->s->GetCenterOfMass());
  return p;
}
ShapePtr makeGridShape(const VoxelGrid& g, vec3* com) {
  auto boxes = g.boxes();
  if (boxes.empty()) return nullptr;
  StaticCompoundShapeSettings s;
  for (auto& b : boxes) {
    vec3 mn = vec3(b.a) * g.voxel, mx = vec3(b.b + 1) * g.voxel;
    vec3 h = (mx - mn) * 0.5f;
    float m = std::min(h.x, std::min(h.y, h.z));
    s.AddShape(toJ((mn + mx) * 0.5f), Quat::sIdentity(), new BoxShape(toJ(h), std::min(cDefaultConvexRadius, m * 0.5f), surfaceMat(b.m)));
  }
  auto r = s.Create();
  if (r.HasError()) return nullptr;
  auto p = std::make_shared<PhysShape>();
  p->s = r.Get();
  if (com) *com = toF(p->s->GetCenterOfMass());
  return p;
}

}  // namespace kosmos
