// physics_character.cpp: the walking character (Character in physics.h) on Jolt's CharacterVirtual.
// Movement feel ported from the owner's DokuQuest (src/sim/player.cpp Player::baseMove / Player::move, src/sim/player.h):
// blocks there were metres, so its speeds and timings carry over; its gravity was 28 m/s^2, so jumps are set by height
// here and gravity is the planet's. Everything below runs in fixed physics steps from the latched input alone, so the
// network's prediction replays it exactly (CharacterState holds the timers a replay restores).
//   - ground: velocity eases toward what is asked (14/s; on ice the surface's traction scales it: ~2/s), walking follows
//     the ground plane at the asked speed (no creep downhill: only the normal part of gravity), a surface's speed
//     factor (mud) slows the feet;
//   - air: 3/s control; jump by height with coyote time (0.13 s) and a jump buffer (0.14 s); letting go of jump while
//     rising cuts the jump (short hops), falls are a little heavier than rises (snappier arcs);
//   - stances: stand, crouch (held) and crawl (toggled) swap the capsule with the feet kept in place; standing up is
//     refused under a ceiling; crouching keeps you from walking off edges (probes under the capsule's rim);
//   - water (Physics::waterAt: the sea or the kits' volumes): wading slows you, swimming follows the look, treading
//     floats with the head out and bobs, jump swims up, crouch dives, a wall at the surface lets you hop out;
//   - ladders (Physics::ladderQuery): forward climbs (down when looking down), jump climbs, crouch slides;
//   - moving platforms: their velocity carries you, and their spin turns you (CharacterState::platformYaw).
#include "physics_internal.h"

using namespace JPH;

namespace kosmos {

static const u32 kSolidLayers = layerBit(PhysLayer::Static) | layerBit(PhysLayer::Dynamic) | layerBit(PhysLayer::Vehicle);

void CharacterImpl::buildShapes() {
  float r = std::max(0.05f, prm.radius);
  float hs = std::max(prm.height, 2 * r + 0.02f);
  float hc = std::clamp(prm.crouchHeight, 2 * r + 0.01f, hs);
  float hp = std::clamp(prm.crawlHeight, 2 * r, hc);
  float hh[3] = {hs, hc, hp};
  for (int i = 0; i < 3; i++) {
    float half = std::max(0.0f, hh[i] * 0.5f - r);
    RefConst<Shape> cap = half > 0.001f ? RefConst<Shape>(new CapsuleShape(half, r)) : RefConst<Shape>(new SphereShape(r));
    float drop = (hs - hh[i]) * 0.5f;   // the feet stay where the standing capsule's are
    shapes[i] = drop > 1e-4f ? RefConst<Shape>(RotatedTranslatedShapeSettings(Vec3(0, -drop, 0), Quat::sIdentity(), cap).Create().Get()) : cap;
  }
  shapeH = prm.height, shapeR = prm.radius;
}

static float stanceHeight(const CharacterParams& p, Stance s) {
  float r = p.radius, hs = std::max(p.height, 2 * r + 0.02f);
  if (s == Stance::Crouch) return std::clamp(p.crouchHeight, 2 * r + 0.01f, hs);
  if (s == Stance::Crawl) return std::clamp(p.crawlHeight, 2 * r, std::clamp(p.crouchHeight, 2 * r + 0.01f, hs));
  return hs;
}

bool CharacterImpl::setStance(Stance s) {
  if (s == st.stance && cv->GetShape() == shapes[(int)s].GetPtr()) return true;
  ObjectLayer L = OL(PhysLayer::Character);
  // taller: refused if it would push into something (a ceiling); shorter always fits
  float maxPen = (int)s < (int)st.stance ? 0.03f : FLT_MAX;
  if (!cv->SetShape(shapes[(int)s], maxPen, P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp)) return false;
  cv->SetInnerBodyShape(shapes[(int)s]);
  st.stance = s;
  height = stanceHeight(prm, s);
  return true;
}

void CharacterImpl::setInput(const CharacterInput& i) {
  if (i.jumpPressed) pressLatch = true;
  if (i.crawl) crawlLatch = true;
  in = i;
  legacyJump = false;
}
void CharacterImpl::update(float, vec3 mv, bool j, float jt) {
  in = CharacterInput{};
  in.move = mv;
  in.jet = jt;
  in.jump = j;
  if (j) pressLatch = true;
  legacyJump = true;   // the old API says "jump now" only: no jump cut
}
void CharacterImpl::setParams(const CharacterParams& p) {
  bool shape = p.height != prm.height || p.radius != prm.radius || p.crouchHeight != prm.crouchHeight || p.crawlHeight != prm.crawlHeight;
  prm = p;
  cv->SetMass(prm.mass);
  cv->SetMaxStrength(prm.strength);
  cv->SetMaxSlopeAngle(DegreesToRadians(std::clamp(prm.maxSlopeDeg, 5.0f, 89.0f)));
  if (shape) {
    buildShapes();
    ObjectLayer L = OL(PhysLayer::Character);
    cv->SetShape(shapes[(int)st.stance], FLT_MAX, P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp);
    cv->SetInnerBodyShape(shapes[(int)st.stance]);
    height = stanceHeight(prm, st.stance);
    radius = prm.radius;
  }
}
dvec3 CharacterImpl::position() const { return P->toD(cv->GetPosition()); }
dvec3 CharacterImpl::drawPosition() const {
  if (manual || !P->owner->interpolate || curStep != P->owner->stepCount()) return position();
  return glm::mix(prevPos, curPos, (double)P->owner->alpha());
}
void CharacterImpl::setPosition(dvec3 p) {
  cv->SetPosition(P->toR(p));
  prevPos = curPos = p;
}
void CharacterImpl::setDrawFrom(dvec3 p) {
  prevPos = p;
  curPos = position();
}
dvec3 CharacterImpl::drawFrom() const { return curStep == P->owner->stepCount() ? prevPos : position(); }
Physics* CharacterImpl::world() const { return P->owner; }
vec3 CharacterImpl::velocity() const { return toF(cv->GetLinearVelocity()); }
void CharacterImpl::setVelocity(vec3 v) { cv->SetLinearVelocity(toJ(v)); }
bool CharacterImpl::onGround() const { return cv->GetGroundState() == CharacterVirtual::EGroundState::OnGround; }
dvec3 CharacterImpl::feet() const { return position() - dvec3(upv) * (double)(std::max(prm.height, 2 * prm.radius + 0.02f) * 0.5f); }
float CharacterImpl::eyeHeight() const {
  if (st.stance == Stance::Crawl) return prm.crawlEye;
  if (st.stance == Stance::Crouch) return prm.crouchEye;
  if (st.swimming) return prm.swimEye;
  return prm.eye;
}
void CharacterImpl::setState(const CharacterState& s) {
  Stance want = s.stance;
  st = s;
  st.stance = want == Stance::Stand ? Stance::Crouch : Stance::Stand;   // (force the shape to be set)
  if (!setStance(want)) {   // a replay must land where the server was: take the shape whatever it touches
    ObjectLayer L = OL(PhysLayer::Character);
    cv->SetShape(shapes[(int)want], FLT_MAX, P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp);
    cv->SetInnerBodyShape(shapes[(int)want]);
    height = stanceHeight(prm, want);
  }
  st.stance = want;
  pressLatch = crawlLatch = false;
}
vec3 CharacterImpl::groundVelocity() const { return onGround() ? toF(cv->GetGroundVelocity()) : vec3(0); }
BodyId CharacterImpl::bodyId() const {
  BodyID b = cv->GetInnerBodyID();
  return b.IsInvalid() ? NO_BODY : b.GetIndexAndSequenceNumber();
}
void CharacterImpl::setEnabled(bool e) {
  if (e == on) return;
  on = e;
  BodyID ib = cv->GetInnerBodyID();
  if (!ib.IsInvalid()) P->bi().SetObjectLayer(ib, e ? OL(PhysLayer::Character) : L_NONE);
  in = CharacterInput{};
  pressLatch = crawlLatch = false;
  cv->SetLinearVelocity(Vec3::sZero());
}
void CharacterImpl::simulate(float dt) {
  if (on && dt > 0) {
    prevPos = position();
    substep(dt);
    curPos = position();
  }
}
void CharacterImpl::refresh() {
  ObjectLayer L = OL(PhysLayer::Character);
  cv->RefreshContacts(P->sys.GetDefaultBroadPhaseLayerFilter(L), P->sys.GetDefaultLayerFilter(L), {}, {}, *P->temp);
}

// one fixed step
void CharacterImpl::substep(float dt) {
  const Physics* W = P->owner;
  dvec3 pos = P->toD(cv->GetPosition());
  dvec3 g = gravityOf(W, pos);
  const SuitParams& S = prm.suit;
  if (st.fuel < 0) st.fuel = S.tank;
  // mag boots: a surface under the feet is "down" (hulls, the ground); the ship it belongs to carries you
  bool wasMag = st.mag;
  st.mag = false;
  if (in.magBoots) {
    QueryFilter f;
    f.layers = kSolidLayers;
    f.ignore = bodyId();
    RayHit h;
    float half = std::max(prm.height, 2 * prm.radius + 0.02f) * 0.5f;
    if (W->raycast(pos, -upv, half + S.magReach + (wasMag ? 0.25f : 0.0f), h, f)) g = -dvec3(h.normal) * (double)S.magG, st.mag = true;
  }
  double gl = glm::length(g);
  const bool zero = !st.mag && (in.space || gl < S.zeroG);
  st.zeroG = zero;
  vec3 upT = zero ? (glm::length(in.upWant) > 0.5f ? glm::normalize(in.upWant) : upv) : gl > 1e-6 ? vec3(-g / gl) : upv;
  if (glm::length(upT) < 0.5f) upT = vec3(0, 1, 0);
  if (st.mag || wasMag) {   // stepping onto a wall or off it: the body turns over a moment, not at once
    vec3 m = upv + (upT - upv) * std::min(1.0f, 10.0f * dt);
    upv = glm::length(m) > 1e-4f ? glm::normalize(m) : upT;
  } else upv = upT;
  const Vec3 up = toJ(upv), gJ = toJ(g);
  cv->SetUp(up);
  cv->SetRotation(Quat::sFromTo(Vec3::sAxisY(), up));
  cv->UpdateGroundVelocity();
  if (zero) {
    zeroGStep(dt, g);
    return;
  }
  st.thrust = vec3(0);
  const bool wasGround = onGround();
  const Vec3 gv = wasGround ? cv->GetGroundVelocity() : Vec3::sZero();
  const bool pressed = pressLatch, crawlToggle = crawlLatch;
  pressLatch = crawlLatch = false;
  const float hs = std::max(prm.height, 2 * prm.radius + 0.02f);

  // water: depth of the standing centre (the surface is flat over a body's size)
  WaterSample w;
  bool water = W->waterAt(pos, w) && w.depth > -hs;
  waterD = water ? (float)w.depth : -1e9f;
  float submerged = water ? (float)std::clamp((w.depth + hs * 0.5) / hs, 0.0, 1.0) : 0.0f;
  float eyeDepth = water ? (float)w.depth - (prm.eye - hs * 0.5f) : -1e9f;
  st.underwater = eyeDepth > 0;
  bool swim = water && submerged > 0.45f && (st.swimming || submerged > 0.7f) && !(wasGround && eyeDepth < -0.15f);
  st.swimming = swim;

  // ladder
  LadderSample lad;
  bool ladder = !swim && W->ladderQuery && W->ladderQuery(pos, lad) && lad.on;
  Vec3 lUp = toJ(lad.up), lOut = toJ(lad.out);
  float toward = ladder ? -toJ(in.move).Dot(lOut) : 0;   // m/s pushed into the ladder
  if (ladder && wasGround && toward < 0.3f && !in.jump) ladder = false;   // standing at its foot, not climbing
  st.ladder = ladder;

  // stance: crawl toggles, crouch is held; water and ladders stand you up; standing up needs room
  if (crawlToggle) st.prone = !st.prone;
  if (swim || ladder) st.prone = false;
  Stance want = st.prone ? Stance::Crawl : (in.crouch && !swim && !ladder) ? Stance::Crouch : Stance::Stand;
  // auto-crawl: walking into a gap too low to stand in ducks to the stance that fits (crouch, else crawl); out of it
  // (or stopped) it stands up again by itself as soon as there is room (standing up never goes into a ceiling)
  st.autoStance = Stance::Stand;
  if (prm.autoCrawl && wasGround && !swim && !ladder) {
    Vec3 mv = toJ(in.move);
    mv -= up * mv.Dot(up);
    if (mv.LengthSq() > 0.25f) {
      dvec3 d = dvec3(toF(mv.Normalized()));
      dvec3 feetP = pos - dvec3(upv) * (double)(hs * 0.5f);
      QueryFilter f;
      f.layers = kSolidLayers;
      f.ignore = bodyId();
      RayHit h;
      double reach = prm.radius + 0.4;
      bool lowFree = !W->raycast(feetP + dvec3(upv) * 0.3, vec3(d), reach, h, f);
      if (lowFree && W->raycast(feetP + d * reach + dvec3(upv) * 0.3, upv, hs, h, f)) {
        double clear = 0.3 + h.dist;   // room under the ceiling ahead
        float hc = stanceHeight(prm, Stance::Crouch), hp = stanceHeight(prm, Stance::Crawl);
        if (clear < hs + 0.02 && clear >= hp + 0.03) st.autoStance = clear >= hc + 0.03 ? Stance::Crouch : Stance::Crawl;
      }
    }
  }
  if ((int)st.autoStance > (int)want) want = st.autoStance;   // (the lower of the two)
  if (want != st.stance && !setStance(want) && want == Stance::Stand) setStance(Stance::Crouch);   // (under a low roof: crouch)

  // jump timers (coyote time: a jump just after walking off; buffer: a press just before landing)
  if (pressed) st.buffer = prm.jumpBuffer;
  else st.buffer = std::max(0.0f, st.buffer - dt);
  if (wasGround) st.coyote = st.jumped ? 0.0f : prm.coyoteTime;
  else st.coyote = std::max(0.0f, st.coyote - dt);

  // horizontal: toward what is asked, at the surface's pace
  Vec3 vel = cv->GetLinearVelocity();
  Vec3 rel = vel - gv;
  float vUp = rel.Dot(up);
  Vec3 horiz = rel - up * vUp;
  Vec3 gn = cv->GetGroundNormal();
  if (gn.LengthSq() < 0.5f) gn = up;
  float away = rel.Dot(gn);   // leaving the ground (a jump), not walking uphill
  if (wasGround) {   // along the ground at its own speed: what was pushed into the ground last step is dropped
    Vec3 plane = rel - gn * away;
    Vec3 flat = plane - up * plane.Dot(up);
    horiz = flat.LengthSq() > 1e-10f ? flat.Normalized() * plane.Length() : Vec3::sZero();
  }
  Vec3 want3 = toJ(in.move);
  want3 -= up * want3.Dot(up);
  float traction = 1;
  if (wasGround) {
    const PhysSurface& s = surface(groundSurf);
    traction = std::clamp(s.traction, 0.02f, 4.0f);
    if (P->owner->groundGrip) traction *= P->owner->groundGrip(feet());   // snow, ice, wet ground (environment.h)
    want3 *= std::clamp(s.speed, 0.05f, 4.0f);
  }
  if (water && !swim) want3 *= 1.0f - 0.55f * submerged;   // wading
  float accel = swim || (water && !wasGround) ? prm.waterAccel : wasGround ? prm.accel * traction : prm.airAccel;
  float k = std::min(1.0f, accel * dt);
  Vec3 nh = horiz + (want3 - horiz) * k;

  // crouching on the ground: don't step off an edge (probes round the capsule's rim must find ground below)
  if (st.stance != Stance::Stand && prm.edgeGuard && wasGround && !st.prone && nh.LengthSq() > 1e-6f) {
    auto supported = [&](Vec3 d) {
      dvec3 c = pos + dvec3(toF(d)) - dvec3(upv) * (double)(hs * 0.5f - prm.radius);
      // ground under the middle: a capsule's round bottom balanced on a lip rolls off it (DokuQuest's box feet could
      // lean out past the edge; ours stop with the middle still over it)
      QueryFilter f;
      f.layers = kSolidLayers;
      f.ignore = bodyId();
      RayHit h;
      return W->raycast(c, -upv, prm.radius + 0.45, h, f) && glm::dot(h.normal, upv) > 0.64f;
    };
    Vec3 step = nh * dt + nh.NormalizedOr(Vec3::sZero()) * 0.05f;   // (a little ahead: stop before the lip)
    if (!supported(step)) {
      Vec3 fwd = toJ(in.look);
      fwd -= up * fwd.Dot(up);
      fwd = fwd.LengthSq() > 1e-6f ? fwd.Normalized() : up.GetNormalizedPerpendicular();
      Vec3 side = up.Cross(fwd);
      Vec3 a = fwd * nh.Dot(fwd), b = side * nh.Dot(side);   // slide along the edge if one axis is still held up
      auto ok = [&](Vec3 v) { return v.LengthSq() > 1e-8f && supported(v * dt + v.Normalized() * 0.05f); };
      if (a.LengthSq() >= b.LengthSq() && ok(a)) nh = a;
      else if (ok(b)) nh = b;
      else if (ok(a)) nh = a;
      else nh = Vec3::sZero();
    }
  }

  // ledges: jumping or falling at a wall whose top is within reach catches it; hanging and climbing over move on their own
  if (st.climbT < 0) st.climbT = std::min(0.0f, st.climbT + dt);   // (just let go: no grabbing at once)
  if (st.hanging || st.climbT > 0) {
    ledgeStep(dt, pressed);
    return;
  }
  if (prm.ledgeGrab && !wasGround && !swim && !ladder && st.stance == Stance::Stand && st.climbT >= 0 && vUp < 2.5f && st.air > 0.12f) {
    Vec3 mv = toJ(in.move);
    mv -= up * mv.Dot(up);
    if (mv.LengthSq() > 1.0f) {
      dvec3 d = dvec3(toF(mv.Normalized())), U = dvec3(upv);
      dvec3 feetP = pos - U * (double)(hs * 0.5f);
      QueryFilter f;
      f.layers = kSolidLayers;
      f.ignore = bodyId();
      RayHit wall, top, over;
      double R = prm.radius + 0.35, hi = prm.ledgeReach + 0.3;
      if (W->raycast(feetP + U * 1.2, vec3(d), R, wall, f) && std::abs(glm::dot(dvec3(wall.normal), U)) < 0.35 &&
          !W->raycast(feetP + U * hi, vec3(d), R + 0.3, over, f)) {
        dvec3 n = glm::normalize(dvec3(wall.normal) - U * glm::dot(dvec3(wall.normal), U));
        dvec3 start = wall.pos - n * 0.25 + U * (hi - 1.2);
        if (W->raycast(start, vec3(-U), hi - 0.9, top, f) && glm::dot(dvec3(top.normal), U) > 0.7) {
          double topH = glm::dot(top.pos - feetP, U);
          if (topH > 1.0 && topH <= prm.ledgeReach) {
            st.hanging = true;
            st.ledge = vec3(top.pos + n * 0.25);   // the edge, over the wall's face
            st.ledgeOut = vec3(n);
            st.jumped = false;
          }
        }
      }
    }
  }

  // vertical
  const bool canJump = (wasGround || st.coyote > 0) && !swim && !ladder && st.stance != Stance::Crawl;
  const bool jumpNow = st.buffer > 0 && canJump;
  Vec3 nv;
  if (jumpNow) {
    float js = jumpSpeed > 0 ? jumpSpeed : (float)std::sqrt(2.0 * std::max(gl, 0.1) * std::max(0.05f, prm.jumpHeight));
    nv = gv + nh + up * js;   // a moving platform's speed goes with you
    st.jumped = true;
    st.jumpHeld = true;
    st.buffer = st.coyote = 0;
    st.jumps++;
  } else if (swim) {
    // swimming: forward follows the look (down when looking down), jump swims up, crouch dives; treading water floats
    // with the head out and bobs; the current carries you
    Vec3 L = toJ(in.look).NormalizedOr(Vec3(0, 0, -1));
    Vec3 Lh = L - up * L.Dot(up);
    float fwdAmt = Lh.LengthSq() > 1e-6f ? nh.Dot(Lh.Normalized()) : 0.0f;   // m/s along the look's heading
    float tgtUp;
    bool upHeld = in.jump || in.swimUp, downHeld = in.crouch || in.swimDown;
    // treading water: the head held out at the waterline, bobbing gently (DokuQuest: not popping out and splashing back)
    float tread = std::clamp(((float)w.depth - prm.floatDepth) * 5.0f, -2.0f, 2.5f) + std::sin(st.swimPhase * 1.6f) * 0.3f;
    if (upHeld) tgtUp = st.underwater ? prm.swimUp : tread;
    else if (downHeld) tgtUp = -prm.swimDown;
    else if (st.underwater && std::abs(fwdAmt) > 0.3f) tgtUp = fwdAmt * L.Dot(up) / std::max(0.2f, Lh.Length());
    else tgtUp = st.underwater ? std::min(tread, 0.8f) : tread;   // (rising gently from below)
    // a wall at the surface: jump hops out (onto the bank, the pool's edge)
    bool wall = false;
    for (auto& c : cv->GetActiveContacts())
      if (c.mHadCollision && std::abs(c.mSurfaceNormal.Dot(up)) < 0.4f) wall = true;
    float nUp = vUp + (tgtUp - vUp) * std::min(1.0f, 5.0f * dt);
    if (upHeld && wall && eyeDepth < 0.4f) nUp = std::max(nUp, 4.6f);
    Vec3 flow = toJ(w.flow);
    flow -= up * flow.Dot(up);
    nv = nh + (flow - horiz) * std::min(1.0f, 0.8f * dt) + up * nUp;
    st.swimPhase = std::fmod(st.swimPhase + dt * (2.4f + nh.Length() * 0.5f), 628.3f);
    st.jumped = false;
  } else if (ladder) {
    // climbing: pushing into the ladder goes up (down when looking down), jump climbs, crouch slides down;
    // sideways moves along it; at the top a little push carries you over
    float look = toJ(in.look).Dot(lUp);
    float f = std::clamp(toward / 2.0f, -1.0f, 1.0f) * (look < -0.6f ? -1.0f : 1.0f);
    if (in.jump) f = 1;
    if (in.crouch) f = -1.2f;
    Vec3 side = nh - lUp * nh.Dot(lUp);
    side -= lOut * side.Dot(lOut);
    nv = lUp * (lad.speed * f) + side * 0.6f - lOut * 0.4f;   // (held lightly against it)
    if (f > 0 && lad.top < 0.35) nv += lUp * 1.0f - lOut * 1.8f;   // over the top
    st.jumped = false;
    st.coyote = 0;
  } else if (wasGround && away < 0.1f) {
    // walking: along the ground plane at the asked speed, only the normal part of gravity (no creep downhill)
    Vec3 n = gn;
    Vec3 hw = nh - n * nh.Dot(n);
    if (hw.LengthSq() > 1e-8f) hw = hw.Normalized() * nh.Length();
    nv = gv + hw + n * gJ.Dot(n) * dt;
  } else {
    // air: a jump let go while rising is cut short; falls are a touch heavier than rises
    float gm = 1;
    if (!in.jump && !legacyJump) st.jumpHeld = false;
    if (vUp > 0 && st.jumped && !st.jumpHeld) gm = prm.jumpCutGravity;
    else if (vUp < 0) gm = prm.fallGravity;
    if (water) gm *= 1.0f - 0.8f * submerged;   // (wading in from a jump)
    nv = gv + nh + up * vUp + gJ * (gm * dt);
    // the wind drags at a body in the air (sideways only: a light pull, a little more spread out on a burning pack)
    Vec3 wind = toJ(in.wind) - gv;
    wind -= up * wind.Dot(up);
    nv += (wind - nh) * std::min(1.0f, (st.jetting ? 0.25f : 0.08f) * dt);
    float fall = -nv.Dot(up);
    if (fall > prm.maxFall) nv += up * (fall - prm.maxFall);
  }
  if (in.jet > 0) nv += up * in.jet * dt;
  // the jetpack (DokuQuest jetpackStep): jump held in the air lights it
  bool lit = S.pack && !wasGround && !jumpNow && !swim && !ladder && in.jump && (st.air > 0.3f || pressed || vUp < 0) && st.fuel > 0;
  if (lit && !st.jetting) {
    if (st.fuel < S.minLight) lit = false;   // too little to light
    else st.ignite = S.kickTime;
  }
  st.jetting = lit;
  if (lit) {
    const bool airless = in.space;
    const float airK = airless ? S.airlessAir : 1.0f;
    float burnK = 1, g1 = (float)std::max(gl, 1.0);
    float upNow = (nv - gv).Dot(up);
    if (in.crouch) {   // hovering where you are: this step's gravity held off, any climb or fall eased out
      float hov = upNow - (gJ * dt).Dot(up);
      hov += (0.0f - hov) * std::min(1.0f, 6.0f * dt);
      nv += up * (hov - upNow);
      burnK = S.hoverBurn;
      st.ignite = 0;
    } else {
      float push = (S.holdG * (airless ? S.airlessHold : 1.0f) + (st.ignite > 0 ? S.kickG * (airless ? S.airlessKick : 1.0f) : 0.0f)) * g1;
      float nu = std::min(upNow + push * dt, std::max(upNow, S.climb * (airless ? 1.25f : 1.0f)));
      nv += up * (nu - upNow);
      st.ignite = std::max(0.0f, st.ignite - dt);
    }
    // a little steering through the air while it burns
    Vec3 t = toJ(in.move);
    t -= up * t.Dot(up);
    float a = std::min(1.0f, t.Length() / 4.3f);
    if (a > 0.05f) {
      Vec3 d = t.Normalized();
      float top = S.airTop * airK * a, along = (nv - gv).Dot(d);
      if (along < top) nv += d * std::min(S.airAccel * airK * dt, top - along);
    }
    // the burn: free hopping low over the ground (not hovering), more with the stick over
    QueryFilter f;
    f.layers = kSolidLayers;
    f.ignore = bodyId();
    RayHit h;
    bool low = W->raycast(pos, -upv, hs * 0.5f + S.freeRange, h, f);
    if (in.crouch || !low) st.fuel = std::max(0.0f, st.fuel - dt * burnK * (1 + (S.sideBurn - 1) * a));
  } else st.ignite = 0;
  float fallBefore = std::max(0.0f, -(nv - gv).Dot(up));
  cv->SetLinearVelocity(nv);

  CharacterVirtual::ExtendedUpdateSettings s;
  bool grounded = wasGround && !jumpNow && !swim && !ladder;
  s.mStickToFloorStepDown = grounded ? -up * 0.5f : Vec3::sZero();
  s.mWalkStairsStepUp = grounded || ladder ? up * prm.stepHeight : Vec3::sZero();
  ObjectLayer Lr = OL(PhysLayer::Character);
  cv->ExtendedUpdate(dt, gJ, s, P->sys.GetDefaultBroadPhaseLayerFilter(Lr), P->sys.GetDefaultLayerFilter(Lr), {}, {}, *P->temp);

  // after the move: landings, ground info, a platform's spin
  bool nowGround = onGround();
  if (nowGround && !wasGround && !swim) {
    // (as fast as a fall from the same height under plain gravity: the heavier falling gravity is for snappier arcs,
    // not harder landings, so Health's fallSpeed still means "a ~4 m drop")
    st.landSpeed = fallBefore / std::sqrt(std::max(1.0f, prm.fallGravity));
    st.landings++;
  }
  if (nowGround) {
    if (!jumpNow) st.jumped = false;
    st.air = 0;
  } else st.air += dt;
  if ((nowGround || st.mag || swim) && !st.jetting) st.fuel = std::min(S.tank, st.fuel + S.refill * dt);   // the tank fills on the ground
  groundSurf = -1;
  groundUsr = 0;
  st.platformYaw = 0;
  if (nowGround) {
    const PhysicsMaterial* m = cv->GetGroundMaterial();
    const SurfaceMat* s0 = surfaceMat(0);
    const SurfaceMat* s1 = surfaceMat(Materials::MAX - 1);
    if (m >= (const PhysicsMaterial*)s0 && m <= (const PhysicsMaterial*)s1) groundSurf = static_cast<const SurfaceMat*>(m)->index;
    BodyID gb = cv->GetGroundBodyID();
    if (groundSurf < 0 && !gb.IsInvalid()) {
      auto it = P->bodySurfaces.find(gb.GetIndexAndSequenceNumber());
      if (it != P->bodySurfaces.end()) groundSurf = it->second;
    }
    groundUsr = cv->GetGroundUserData();
    if (!gb.IsInvalid()) st.platformYaw = P->sys.GetBodyInterfaceNoLock().GetAngularVelocity(gb).Dot(up);
  }
}

// hanging on a ledge and climbing over it (st.ledge: the edge's top, st.ledgeOut: away from the wall)
void CharacterImpl::ledgeStep(float dt, bool pressed) {
  const Physics* W = P->owner;
  dvec3 pos = position(), U = dvec3(upv), L = dvec3(st.ledge), n = dvec3(st.ledgeOut);
  const float hs = std::max(prm.height, 2 * prm.radius + 0.02f);
  dvec3 want(0);
  Vec3 mv = toJ(in.move);
  mv -= toJ(upv) * mv.Dot(toJ(upv));
  double toward = -glm::dot(dvec3(toF(mv)), n);   // m/s pushed into the wall
  if (st.hanging) {
    // the hands on the edge, the body under it against the wall
    dvec3 hang = L + n * (double)(prm.radius + 0.08) - U * (double)(hs * 0.5f + 0.05f);
    want = (hang - pos) * 12.0;
    if (in.crouch) {   // let go
      st.hanging = false;
      st.climbT = -0.5f;
    } else if (pressed || in.jump || toward > 2.0) {   // up and over
      st.hanging = false;
      st.climbT = 0.7f;
    }
  } else {
    st.climbT -= dt;
    double h = glm::dot(pos - L, U);   // the body's middle over the edge
    dvec3 onTop = L - n * (double)(prm.radius + 0.3) + U * (double)(hs * 0.5f + 0.04f);
    if (h < hs * 0.5 - 0.02) want = U * 4.0 + n * 0.3;   // up first, clear of the lip
    else {
      dvec3 d = onTop - pos;
      want = (d - U * glm::dot(d, U)) * 8.0 + U * std::max(0.0, glm::dot(d, U)) * 8.0;
      if (glm::length(d - U * glm::dot(d, U)) < 0.05) st.climbT = 0;
    }
    if (st.climbT <= 0) st.climbT = 0;
  }
  if (glm::length(want) > 6) want = glm::normalize(want) * 6.0;
  cv->SetLinearVelocity(toJ(want));
  CharacterVirtual::ExtendedUpdateSettings s;
  s.mStickToFloorStepDown = Vec3::sZero();
  s.mWalkStairsStepUp = Vec3::sZero();
  ObjectLayer Lr = OL(PhysLayer::Character);
  cv->ExtendedUpdate(dt, Vec3::sZero(), s, P->sys.GetDefaultBroadPhaseLayerFilter(Lr), P->sys.GetDefaultLayerFilter(Lr), {}, {}, *P->temp);
  st.air = 0;
  st.coyote = st.buffer = 0;
  groundSurf = -1;
  groundUsr = 0;
  (void)W;
}

// zero-G flight, after DokuQuest's flightStep (flight_model.cpp): thrust builds toward `top` along the way pushed; the
// dampers take off what isn't wanted (all of it when let go: a firm pull while quick, easing off near the stop, `floor`
// for the last of it; pushing: the drift sideways, any way back and anything over top), all against refVel (a ship
// alongside: you come to rest beside it, falling round the planet with it). Gravity still acts (an orbit is a fall).
void CharacterImpl::zeroGStep(float dt, dvec3 g) {
  const SuitParams& S = prm.suit;
  pressLatch = crawlLatch = false;
  st.jetting = st.swimming = st.ladder = st.prone = false;
  st.ignite = st.coyote = st.buffer = 0;
  if (st.stance != Stance::Stand) setStance(Stance::Stand);
  const Vec3 ref = toJ(in.refVel);
  Vec3 vr = cv->GetLinearVelocity() - ref;
  Vec3 want = toJ(in.fly);
  float amt = want.Length();
  const bool pushing = S.pack && amt > 0.05f;
  const Vec3 dir = pushing ? want / amt : Vec3::sZero();
  amt = std::min(amt, 1.0f);
  const bool boosting = pushing && in.boost;
  const float accel = (boosting ? S.boostAccel : S.accel) * amt, top = (boosting ? S.boostTop : S.top) * amt;
  Vec3 push = Vec3::sZero(), fix = Vec3::sZero();
  if (pushing) {
    float along = vr.Dot(dir);
    if (along < top) push = dir * std::min(accel * dt, top - along), vr += push;
  }
  if (in.dampers && S.pack) {
    Vec3 unwanted = vr;
    if (pushing) {
      float al = vr.Dot(dir);
      unwanted = vr - dir * al + dir * (al > top ? al - top : al < 0 ? al : 0.0f);
    }
    float u = unwanted.Length();
    if (u > 1e-5f) {
      float a = std::clamp(u / std::max(0.01f, S.settle), std::min(S.floor, S.brake), S.brake);
      float d = std::min(u, a * dt);
      fix = -unwanted / u * d;
      vr += fix;
      if (!pushing && d >= u) vr = Vec3::sZero();   // (stopped: exactly)
    }
  }
  const Vec3 gJ = toJ(g);
  // the dampers also hold you with the reference: whatever pulls you apart from it (gravity it doesn't feel, its own
  // thrust) is matched, so you float beside a hovering ship as you would beside one falling round the planet
  Vec3 hold = in.dampers && S.pack ? toJ(in.refAccel) - gJ : Vec3::sZero();
  if (hold.Length() > S.brake * 2) hold = hold.Normalized() * S.brake * 2;
  fix += hold * dt;
  float used = S.burn * ((pushing ? amt * (boosting ? S.boostBurn : 1.0f) * dt : 0.0f) + S.dampBurn * fix.Length() / std::max(0.01f, S.brake));
  st.fuel = std::clamp(st.fuel - used + S.refillFloat * dt, 0.0f, S.tank);   // floating: it never runs out
  st.thrust = toF((push + fix) / std::max(dt, 1e-4f));
  cv->SetLinearVelocity(ref + vr + (gJ + hold) * dt);
  CharacterVirtual::ExtendedUpdateSettings s;
  s.mStickToFloorStepDown = Vec3::sZero();
  s.mWalkStairsStepUp = Vec3::sZero();
  ObjectLayer Lr = OL(PhysLayer::Character);
  cv->ExtendedUpdate(dt, gJ, s, P->sys.GetDefaultBroadPhaseLayerFilter(Lr), P->sys.GetDefaultLayerFilter(Lr), {}, {}, *P->temp);
  groundSurf = -1;
  groundUsr = 0;
  st.platformYaw = 0;
  st.air += dt;
  waterD = -1e9f;
}

// ---- creation -----------------------------------------------------------------------------------------------------------
Character* Physics::createCharacter(dvec3 pos, float height, float radius, u64 user) {
  if (!impl_) return nullptr;
  auto* c = new CharacterImpl();
  c->P = impl_;
  c->prm.height = height;
  c->prm.radius = radius;
  c->prm.crouchHeight = std::min(c->prm.crouchHeight, height);
  c->prm.crawlHeight = std::min(c->prm.crawlHeight, height);
  c->buildShapes();
  float halfCyl = std::max(0.05f, std::max(height, 2 * radius + 0.02f) * 0.5f - radius);
  Ref<CharacterVirtualSettings> s = new CharacterVirtualSettings();
  s->mShape = c->shapes[0];
  s->mInnerBodyShape = s->mShape;
  s->mInnerBodyLayer = OL(PhysLayer::Character);
  s->mMaxSlopeAngle = DegreesToRadians(c->prm.maxSlopeDeg);
  s->mSupportingVolume = Plane(Vec3::sAxisY(), halfCyl);   // contacts on the lower hemisphere carry us (every stance: the feet stay put)
  s->mMass = c->prm.mass;
  s->mMaxStrength = c->prm.strength;
  s->mCharacterPadding = 0.02f;
  s->mPenetrationRecoverySpeed = 1.0f;
  c->height = height;
  c->radius = radius;
  c->cv = new CharacterVirtual(s, impl_->toR(pos), Quat::sIdentity(), user, &impl_->sys);
  c->cv->SetEnhancedInternalEdgeRemoval(true);   // no ghost bumps at terrain chunk seams
  c->prevPos = c->curPos = pos;
  impl_->chars.push_back(c);
  return c;
}
void Physics::destroyCharacter(Character* c) {
  if (!impl_ || !c) return;
  if (auto* ci = static_cast<CharacterImpl*>(c); ci->P != impl_) {   // it lives in another world (a ship's interior)
    ci->P->owner->destroyCharacter(c);
    return;
  }
  auto& v = impl_->chars;
  v.erase(std::remove(v.begin(), v.end(), (CharacterImpl*)c), v.end());
  delete c;
}

}  // namespace kosmos
