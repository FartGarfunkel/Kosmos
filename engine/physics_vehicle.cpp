// physics_vehicle.cpp: wheeled, motorcycle and tracked vehicles on Jolt's VehicleConstraint (see physics.h). Wheels
// roll on Static, Dynamic and Vehicle bodies only (VehicleDesc::wheelLayers: a character's capsule launched cars,
// rubble dipped the chassis), and their grip is the ground's: surface friction x grip from data/materials.json
// (ice is slippery, asphalt grips) times the vehicle's own tyre grip.
#include "physics_internal.h"

#include <Jolt/Physics/Vehicle/MotorcycleController.h>
#include <Jolt/Physics/Vehicle/TrackedVehicleController.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

using namespace JPH;

namespace kosmos {

static void scaleCurve(LinearCurve& c, float k) {
  for (auto& p : c.mPoints) p.mY *= k;
}

BodyId Physics::addVehicle(const VehicleDesc& d) {
  if (!impl_) return NO_BODY;
  BodyInterface& bi = impl_->bi();
  vec3 hs = glm::max(d.halfSize, vec3(0.05f));
  RefConst<Shape> box = new BoxShape(toJ(hs), std::min(cDefaultConvexRadius, glm::min(hs.x, glm::min(hs.y, hs.z)) * 0.5f));
  auto sr = OffsetCenterOfMassShapeSettings(toJ(d.comOffset), box).Create();
  if (sr.HasError()) return NO_BODY;
  BodyCreationSettings s(sr.Get(), impl_->toR(d.pos), toQ(d.rot), EMotionType::Dynamic, OL(PhysLayer::Vehicle));
  s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
  s.mMassPropertiesOverride.mMass = std::max(1.0f, d.mass);
  s.mGravityFactor = 0;   // the vehicle applies gravityAt itself (OverrideGravity, every step)
  s.mFriction = d.friction;
  s.mUserData = d.user;
  if (d.velocitySteps > 0) s.mNumVelocityStepsOverride = (uint)d.velocitySteps;
  Body* body = bi.CreateBody(s);
  if (!body) return NO_BODY;
  BodyID id = body->GetID();
  bi.AddBody(id, EActivation::Activate);

  VehicleConstraintSettings vs;
  vs.mUp = Vec3::sAxisY();
  vs.mForward = Vec3(0, 0, -1);
  vs.mMaxPitchRollAngle = std::clamp(d.maxPitchRoll, 0.1f, JPH_PI);
  const Vec3 down(0, -1, 0);
  auto baseWheel = [&](WheelSettings* w, Vec3 pos) {
    w->mPosition = pos;
    w->mSuspensionDirection = down;
    w->mSteeringAxis = Vec3::sAxisY();
    w->mWheelUp = Vec3::sAxisY();
    w->mWheelForward = Vec3(0, 0, -1);
    w->mSuspensionMinLength = std::min(d.suspMin, d.suspMax);
    w->mSuspensionMaxLength = std::max(d.suspMin, d.suspMax);
    w->mSuspensionSpring = SpringSettings(ESpringMode::FrequencyAndDamping, d.suspFrequency, d.suspDamping);
    w->mRadius = d.wheelRadius;
    w->mWidth = d.wheelWidth;
  };
  float wheelMass = std::clamp(d.mass * 0.015f, 6.0f, 150.0f);
  auto wvWheel = [&](Vec3 pos, bool steer, bool handbrake) {
    auto* w = new WheelSettingsWV;
    baseWheel(w, pos);
    w->mInertia = 0.5f * wheelMass * d.wheelRadius * d.wheelRadius;
    w->mMaxSteerAngle = steer ? d.maxSteer : 0.0f;
    w->mMaxBrakeTorque = d.brakeTorque;
    w->mMaxHandBrakeTorque = handbrake ? d.handbrakeTorque : 0.0f;
    scaleCurve(w->mLongitudinalFriction, d.grip);
    scaleCurve(w->mLateralFriction, d.grip);
    vs.mWheels.push_back(w);
    return w;
  };
  auto setEngine = [&](VehicleEngineSettings& e, VehicleTransmissionSettings& t) {
    e.mMaxTorque = d.maxTorque;
    e.mMinRPM = d.minRpm;
    e.mMaxRPM = std::max(d.maxRpm, d.minRpm + 100);
    t.mMode = d.autoGear ? ETransmissionMode::Auto : ETransmissionMode::Manual;
    if (!d.gears.empty()) {
      t.mGearRatios.clear();
      for (float g : d.gears) t.mGearRatios.push_back(g);
    }
    t.mReverseGearRatios = {d.reverseGear < 0 ? d.reverseGear : -d.reverseGear};
    t.mShiftUpRPM = d.shiftUpRpm;
    t.mShiftDownRPM = d.shiftDownRpm;
    t.mClutchStrength = d.clutchStrength;
  };
  float collideRadiusFraction = 0.1f;
  if (d.type == VehicleType::Motorcycle) {
    const float caster = 0.45f;
    auto* front = wvWheel(Vec3(0, d.wheelY, -d.frontAxle), true, false);
    front->mSuspensionDirection = Vec3(0, -1, -std::tan(caster)).Normalized();
    front->mSteeringAxis = front->mWheelUp = -front->mSuspensionDirection;
    wvWheel(Vec3(0, d.wheelY, d.rearAxle), false, true);
    auto* c = new MotorcycleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    c->mDifferentials.resize(1);
    c->mDifferentials[0].mLeftWheel = -1;
    c->mDifferentials[0].mRightWheel = 1;
    c->mDifferentials[0].mDifferentialRatio = d.finalDrive;
    vs.mController = c;
    collideRadiusFraction = 1.0f;   // rounded tyre
  } else if (d.type == VehicleType::Tracked) {
    int n = std::clamp(d.axles, 3, 12);
    auto* c = new TrackedVehicleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    for (int t = 0; t < 2; t++) {   // 0 left (-X), 1 right (+X)
      VehicleTrackSettings& tr = c->mTracks[t];
      tr.mWheels.clear();
      for (int i = 0; i < n; i++) {
        float z = glm::mix(-d.frontAxle, d.rearAxle, i / float(n - 1));
        bool idler = i == 0 || i == n - 1;
        auto* w = new WheelSettingsTV;
        baseWheel(w, Vec3(t == 0 ? -d.trackWidth : d.trackWidth, d.wheelY + (idler ? 0.25f * d.wheelRadius : 0.0f), z));
        if (idler) w->mSuspensionMaxLength = w->mSuspensionMinLength;
        w->mLongitudinalFriction *= d.grip;
        w->mLateralFriction *= d.grip;
        tr.mWheels.push_back((uint)vs.mWheels.size());
        vs.mWheels.push_back(w);
      }
      tr.mDrivenWheel = tr.mWheels.back();   // the rear sprocket
      tr.mMaxBrakeTorque = d.brakeTorque * 10;
      tr.mDifferentialRatio = d.finalDrive;
    }
    vs.mController = c;
  } else {
    int axles = std::clamp(d.axles, 1, 8);
    std::vector<int> driven;
    for (int a = 0; a < axles; a++) {
      float z = axles == 1 ? 0.0f : glm::mix(-d.frontAxle, d.rearAxle, a / float(axles - 1));
      bool steer = a == 0 || (axles >= 4 && a == 1);
      bool rear = a == axles - 1 || (axles >= 3 && a == axles - 2);
      for (int side = 0; side < 2; side++) wvWheel(Vec3(side == 0 ? -d.trackWidth : d.trackWidth, d.wheelY, z), steer, rear);
      bool drive = d.drive == DriveType::AllWheel || (d.drive == DriveType::FrontWheel && a == 0) || (d.drive == DriveType::RearWheel && rear);
      if (drive && !d.towed) driven.push_back(a);
      if (d.antiRoll > 0) {
        VehicleAntiRollBar bar;
        bar.mLeftWheel = 2 * a;
        bar.mRightWheel = 2 * a + 1;
        bar.mStiffness = d.antiRoll;
        vs.mAntiRollBars.push_back(bar);
      }
    }
    auto* c = new WheeledVehicleControllerSettings;
    setEngine(c->mEngine, c->mTransmission);
    for (int a : driven) {
      VehicleDifferentialSettings ds;
      ds.mLeftWheel = 2 * a;
      ds.mRightWheel = 2 * a + 1;
      ds.mDifferentialRatio = d.finalDrive;
      ds.mLimitedSlipRatio = d.limitedSlip;
      ds.mEngineTorqueRatio = 1.0f / (float)driven.size();
      c->mDifferentials.push_back(ds);
    }
    c->mDifferentialLimitedSlipRatio = d.limitedSlip;
    vs.mController = c;
  }

  auto v = std::make_unique<VehicleImpl>();
  v->body = id;
  v->type = d.type;
  v->c = new VehicleConstraint(*body, vs);
  v->wheelLayers = std::make_unique<QLayers>(d.wheelLayers);
  Ref<VehicleCollisionTester> tester = new VehicleCollisionTesterCastCylinder(OL(PhysLayer::Vehicle), collideRadiusFraction);
  tester->SetObjectLayerFilter(v->wheelLayers.get());
  v->c->SetVehicleCollisionTester(tester);
  // tyre grip on this ground: its surface's friction and grip (ice, mud, asphalt), else the body's friction; times what
  // lies on it (snow, ice, wet: groundGrip)
  Physics* self = this;
  VehicleConstraint* vcon = v->c;
  Impl* world = impl_;   // (this Physics world's floating origin: ships' interiors are worlds of their own)
  v->c->SetCombineFriction([self, vcon, world](uint wheel, float& lon, float& lat, const Body& b2, const SubShapeID& sub2) {
    int si = surfaceIndexOf(b2, sub2);
    float f = si >= 0 ? surface(si).friction : b2.GetFriction(), g = si >= 0 ? surface(si).grip : 1.0f;
    if (self->groundGrip) g *= self->groundGrip(world->toD(vcon->GetWheel(wheel)->GetContactPosition()));
    lon = std::sqrt(std::max(0.0f, lon * f)) * g;
    lat = std::sqrt(std::max(0.0f, lat * f)) * g;
  });
  Physics* P = this;
  Impl* I = impl_;
  v->c->OverrideGravity(toJ(gravityOf(this, d.pos)));
  v->c->SetPreStepCallback([P, I](VehicleConstraint& vc, const PhysicsStepListenerContext&) {   // gravity of a round planet
    vc.OverrideGravity(toJ(gravityOf(P, I->toD(vc.GetVehicleBody()->GetCenterOfMassPosition()))));
  });
  if (d.type == VehicleType::Tracked) static_cast<TrackedVehicleController*>(v->c->GetController())->SetDriverInput(0, 1, 1, 0);
  impl_->sys.AddConstraint(v->c);
  impl_->sys.AddStepListener(v->c);
  u32 key = id.GetIndexAndSequenceNumber();
  impl_->vehicleBodies.insert(key);
  impl_->vehicles[key] = std::move(v);
  return key;
}

void Physics::Impl::removeVehicle(BodyId id) {
  auto it = vehicles.find(id);
  if (it == vehicles.end()) return;
  sys.RemoveStepListener(it->second->c);
  sys.RemoveConstraint(it->second->c);
  vehicles.erase(it);
  vehicleBodies.erase(id);
}
bool Physics::isVehicle(BodyId id) const { return impl_ && impl_->vehicles.count(id); }
int Physics::vehicleCount() const { return impl_ ? (int)impl_->vehicles.size() : 0; }

void Physics::setVehicleInput(BodyId id, float th, float st, float br, float hb) {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return;
  th = std::clamp(th, -1.0f, 1.0f), st = std::clamp(st, -1.0f, 1.0f), br = std::clamp(br, 0.0f, 1.0f), hb = std::clamp(hb, 0.0f, 1.0f);
  bool changed = th != v->throttle || st != v->steer || br != v->brake || hb != v->handbrake;
  v->throttle = th, v->steer = st, v->brake = br, v->handbrake = hb;
  VehicleController* c = v->c->GetController();
  if (v->type == VehicleType::Tracked) {
    float fwd = th, left = 1, right = 1, brake = std::max(br, hb);
    if (std::abs(st) > 0.05f) {
      Vec3 vel = impl_->bi().GetLinearVelocity(v->body);
      float speed = vel.Dot(impl_->bi().GetRotation(v->body) * Vec3(0, 0, -1));
      if (brake == 0 && std::abs(th) < 0.05f && std::abs(speed) < 1.5f) {   // pivot turn on the spot
        fwd = std::abs(st);
        (st > 0 ? right : left) = -1;
      } else (st > 0 ? right : left) = 1.0f - 0.5f * std::abs(st);
    }
    static_cast<TrackedVehicleController*>(c)->SetDriverInput(fwd, left, right, brake);
  } else static_cast<WheeledVehicleController*>(c)->SetDriverInput(th, st, br, hb);
  if (changed && (th != 0 || st != 0 || hb < 0.5f)) impl_->bi().ActivateBody(v->body);
}

void Physics::setVehicleGear(BodyId id, int gear) {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return;
  VehicleTransmission& t = v->type == VehicleType::Tracked ? static_cast<TrackedVehicleController*>(v->c->GetController())->GetTransmission()
                                                            : static_cast<WheeledVehicleController*>(v->c->GetController())->GetTransmission();
  t.Set(std::clamp(gear, -1, (int)t.mGearRatios.size()), 1.0f);
  impl_->bi().ActivateBody(v->body);
}

static VehicleEngine* engineOf(VehicleImpl* v, VehicleTransmission*& tr) {
  VehicleController* c = v->c->GetController();
  if (v->type == VehicleType::Tracked) {
    tr = &static_cast<TrackedVehicleController*>(c)->GetTransmission();
    return &static_cast<TrackedVehicleController*>(c)->GetEngine();
  }
  tr = &static_cast<WheeledVehicleController*>(c)->GetTransmission();
  return &static_cast<WheeledVehicleController*>(c)->GetEngine();
}
bool Physics::vehicleState(BodyId id, std::vector<float>& out) const {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  out.clear();
  if (!v) return false;
  VehicleTransmission* tr;
  VehicleEngine* eng = engineOf(v, tr);
  out.push_back(eng->GetCurrentRPM());
  out.push_back((float)tr->GetCurrentGear());
  out.push_back(tr->GetClutchFriction());
  for (const Wheel* w : v->c->GetWheels())
    if (out.size() < 32) out.push_back(w->GetAngularVelocity());
  return true;
}
void Physics::setVehicleState(BodyId id, const std::vector<float>& in) {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v || in.size() < 3) return;
  VehicleTransmission* tr;
  VehicleEngine* eng = engineOf(v, tr);
  eng->SetCurrentRPM(in[0]);
  tr->Set((int)std::lround(in[1]), std::clamp(in[2], 0.0f, 1.0f));
  const Wheels& ws = v->c->GetWheels();
  for (size_t i = 3; i < in.size() && i - 3 < ws.size(); i++) ws[i - 3]->SetAngularVelocity(in[i]);
}

bool Physics::vehicleTelemetry(BodyId id, VehicleTelemetry& t) const {
  VehicleImpl* v = impl_ ? impl_->vehicle(id) : nullptr;
  if (!v) return false;
  const BodyInterface& bi = impl_->sys.GetBodyInterface();
  t.speed = bi.GetLinearVelocity(v->body).Dot(bi.GetRotation(v->body) * Vec3(0, 0, -1));
  const VehicleController* c = v->c->GetController();
  const VehicleEngine* eng;
  const VehicleTransmission* tr;
  if (v->type == VehicleType::Tracked) {
    eng = &static_cast<const TrackedVehicleController*>(c)->GetEngine();
    tr = &static_cast<const TrackedVehicleController*>(c)->GetTransmission();
  } else {
    eng = &static_cast<const WheeledVehicleController*>(c)->GetEngine();
    tr = &static_cast<const WheeledVehicleController*>(c)->GetTransmission();
  }
  t.rpm = eng->GetCurrentRPM();
  t.gear = tr->GetCurrentGear();
  t.shifting = tr->IsSwitchingGear();
  t.throttle = v->throttle, t.steer = v->steer, t.brake = v->brake, t.handbrake = v->handbrake;
  t.wheelsOnGround = 0;
  t.wheels.clear();
  const Wheels& ws = v->c->GetWheels();
  for (uint i = 0; i < ws.size(); i++) {
    const Wheel* w = ws[i];
    WheelState s;
    s.contact = w->HasContact();
    if (s.contact) {
      t.wheelsOnGround++;
      s.groundUser = bi.GetUserData(w->GetContactBodyID());
      BodyLockRead lock(impl_->sys.GetBodyLockInterface(), w->GetContactBodyID());
      // (a ground collider rebuilt since the last step: the wheel's sub-shape id belongs to the old mesh; reading it
      // in the new one ran off its end and crashed. Use the body's surface until the step refreshes the contact.)
      bool stale = impl_->reshaped.count(w->GetContactBodyID().GetIndexAndSequenceNumber()) > 0;
      if (stale) {
        auto it = impl_->bodySurfaces.find(w->GetContactBodyID().GetIndexAndSequenceNumber());
        s.surface = it == impl_->bodySurfaces.end() ? -1 : it->second;
      } else if (lock.Succeeded())
        s.surface = impl_->surfaceOf(lock.GetBody(), w->GetContactSubShapeID());
    }
    s.suspension = w->GetSuspensionLength();
    s.angularVelocity = w->GetAngularVelocity();
    s.radius = w->GetSettings()->mRadius;
    s.width = w->GetSettings()->mWidth;
    if (v->type != VehicleType::Tracked) {
      s.slipLong = static_cast<const WheelWV*>(w)->mLongitudinalSlip;
      s.slipLat = static_cast<const WheelWV*>(w)->mLateralSlip;
    }
    Mat44 m = v->c->GetWheelLocalTransform(i, Vec3::sAxisY(), Vec3::sAxisX());
    s.localPos = toF(m.GetTranslation());
    Quat q = m.GetQuaternion().Normalized();
    s.localRot = quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
    t.wheels.push_back(s);
  }
  return true;
}
}  // namespace kosmos
