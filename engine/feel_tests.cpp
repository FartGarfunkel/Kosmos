// feel_tests.cpp: measuring how movement feels, from the live API.
//   character.info [entity]   the character's state (ground, stance, timers, surface, water, ladder, landings)
//   camera.set <key> <value>  the player's camera settings: viewBob, cameraShake, fovKick, landingDip (0..1), fov
//   feel.test [name|all]      deterministic scenarios on temporary bodies high above the player, stepped at the
//                             physics rate with scripted input: coyote, buffer, jump, surfaces, slope, ceiling, edge,
//                             ladder, swim. Each reports numbers (times in s, distances in m).
#include "app.h"
#include "physics_components.h"

namespace kosmos {

CharacterParams characterParamsFrom(const json& p);   // controllers.cpp

namespace {

struct TestWorld {
  std::vector<BodyId> bodies;
  Character* ch = nullptr;
  dvec3 base{0}, up{0, 1, 0}, fwd{1, 0, 0}, side{0, 0, 1};
  float h = 1.0f / 60;
  CharacterInput in;
  ~TestWorld() {
    for (BodyId b : bodies) physics().remove(b);
    if (ch) physics().destroyCharacter(ch);
  }
  BodyId box(dvec3 centre, vec3 half, dquat rot = dquat(1, 0, 0, 0), const char* surf = nullptr) {
    BodyDesc d;
    d.shape = makeBoxShape(half);
    d.pos = centre;
    d.rot = rot;
    d.motion = Motion::Static;
    BodyId b = physics().add(d);
    if (surf) physics().setBodySurface(b, surfaceIndex(surf));
    bodies.push_back(b);
    return b;
  }
  // a frame whose y is up, at the base
  dquat frame() const { return glm::normalize(glm::quat_cast(dmat3(fwd, up, side))); }
  dvec3 at(double x, double y, double z) const { return base + fwd * x + up * y + side * z; }
  void spawn(dvec3 feet) {
    if (ch) physics().destroyCharacter(ch);
    ch = physics().createCharacter(feet + up * 0.9, 1.8f, 0.35f, 0);
    ch->manual = true;
    ch->setParams(characterParamsFrom(json::object()));
    in = CharacterInput{};
    for (int i = 0; i < 3; i++) step();   // settle onto the ground
  }
  void step() {
    ch->setInput(in);
    in.jumpPressed = false;
    in.crawl = false;
    ch->simulate(h);
  }
  double height() const { return glm::dot(ch->feet() - base, up); }
  double along() const { return glm::dot(ch->feet() - base, fwd); }
  float vUp() const { return glm::dot(ch->velocity(), vec3(up)); }
  void press() { in.jump = true, in.jumpPressed = true; }
};

TestWorld* makeWorld(std::string& err) {
  Engine& en = engine();
  Entity* pe = en.players.empty() ? nullptr : en.scene.get(en.players[0].entity);
  Character* pc = pe ? en.character(pe->id, false) : nullptr;
  if (!en.playing() || !pc) {
    err = "play first (the tests run above player 1)";
    return nullptr;
  }
  auto* w = new TestWorld();
  w->up = dvec3(pc->up());
  w->base = pc->position() + w->up * 300.0;
  w->fwd = glm::normalize(glm::cross(w->up, std::abs(w->up.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(0, 0, 1)));
  w->side = glm::cross(w->fwd, w->up);
  w->h = 1.0f / std::clamp(physics().stepRate, 10.0f, 1000.0f);
  return w;
}

json testCoyote() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  json r = json::array();
  for (int delay : {0, 3, 6, 7, 8, 9, 10, 12, 18}) {
    W->box(W->at(0, -0.5, 0), vec3(5, 0.5, 5), W->frame());
    W->spawn(W->at(3.5, 0.02, 0));
    W->in.move = vec3(W->fwd * 4.3);
    int off = -1, jumpedAt = -1;
    for (int i = 0; i < 200 && jumpedAt < 0; i++) {
      if (off < 0 && !W->ch->onGround() && W->along() > 4.9) off = i;
      if (off >= 0 && i == off + delay) W->press();
      if (off >= 0 && i > off + delay) W->in.jump = true;
      W->step();
      if (off >= 0 && W->vUp() > 2) jumpedAt = i;
    }
    r.push_back({{"pressedAfterLastOnGroundS", (delay + 1) * W->h}, {"jumped", jumpedAt >= 0}});
    for (BodyId b : W->bodies) physics().remove(b);
    W->bodies.clear();
  }
  return json{{"coyoteTime", CharacterParams{}.coyoteTime}, {"walkOffThenJump", r}};
}

json testBuffer() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(5, 0.5, 5), W->frame());
  auto landStep = [&](int pressAt, bool& jumped) {
    W->spawn(W->at(0, 2.5, 0));
    int land = -1;
    jumped = false;
    for (int i = 0; i < 300; i++) {
      if (i == pressAt) W->press();
      W->in.jump = false;   // a tap
      bool was = W->ch->onGround();
      W->step();
      if (land < 0 && !was && W->ch->onGround()) land = i;
      if (land >= 0 && i <= land + 2 && W->vUp() > 2) jumped = true;
      if (land >= 0 && i > land + 3) break;
    }
    return land;
  };
  bool j;
  int L = landStep(-1, j);
  json r = json::array();
  for (int before : {1, 3, 5, 7, 8, 9, 10, 12, 16}) {
    bool jumped;
    landStep(L - before, jumped);
    r.push_back({{"pressToJumpS", (before + 1) * W->h}, {"jumpedOnLanding", jumped}});
  }
  return json{{"jumpBuffer", CharacterParams{}.jumpBuffer}, {"landingStep", L}, {"pressBeforeLanding", r}};
}

json testJump() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(5, 0.5, 5), W->frame());
  json r = json::object();
  for (auto [name, holdSteps] : std::vector<std::pair<const char*, int>>{{"tap", 1}, {"hold0.1s", 6}, {"hold0.2s", 12}, {"held", 1000}}) {
    W->spawn(W->at(0, 0.02, 0));
    W->press();
    double top = 0;
    int i = 0, landed = -1;
    for (; i < 400; i++) {
      W->in.jump = i < holdSteps;
      W->step();
      top = std::max(top, W->height());
      if (i > 3 && W->ch->onGround()) {
        landed = i;
        break;
      }
    }
    r[name] = {{"height", top}, {"airTime", (landed + 1) * W->h}};
  }
  r["gravity"] = glm::length(physics().gravityAt(W->base));
  return r;
}

json testSurfaces() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  json r = json::object();
  for (const char* surf : {"rock", "snow", "mud", "ice"}) {
    for (BodyId b : W->bodies) physics().remove(b);
    W->bodies.clear();
    W->box(W->at(10, -0.5, 0), vec3(30, 0.5, 5), W->frame(), surf);
    W->spawn(W->at(-15, 0.02, 0));
    W->in.move = vec3(W->fwd * 5.7);   // run
    int to95 = -1;
    double top = 0;
    for (int i = 0; i < 300; i++) {
      W->step();
      double v = glm::length(W->ch->velocity());
      top = std::max(top, v);
      if (to95 < 0 && v > 0.95 * 5.7 * std::max(0.05f, surface(surfaceIndex(surf)).speed)) to95 = i;
    }
    double x0 = W->along();
    W->in.move = vec3(0);
    int stop = -1;
    for (int i = 0; i < 1200 && stop < 0; i++) {
      double a0 = W->along();
      W->step();
      if (std::abs(W->along() - a0) < 0.05 * W->h) stop = i;
    }
    r[surf] = {{"topSpeed", top}, {"timeTo95pctS", to95 < 0 ? -1.0 : (to95 + 1) * W->h}, {"slideAfterLettingGoM", W->along() - x0},
               {"stopTimeS", stop < 0 ? -1.0 : (stop + 1) * W->h}};
  }
  return r;
}

json testSlope() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  json r = json::object();
  for (double deg : {7.0, 20.0, 35.0, 45.0, 55.0}) {
    for (BodyId b : W->bodies) physics().remove(b);
    W->bodies.clear();
    dquat tilt = glm::angleAxis(glm::radians(deg), W->side);
    W->box(W->at(0, -0.5, 0), vec3(8, 0.5, 4), tilt * W->frame());
    dvec3 top = W->at(0, 0, 0) + tilt * W->up * 0.02;
    W->spawn(top);
    for (int i = 0; i < 30; i++) W->step();
    dvec3 p0 = W->ch->position();
    for (int i = 0; i < 300; i++) W->step();   // 5 s standing
    r[strf("%.0fdeg", deg)] = {{"driftIn5sMm", glm::distance(W->ch->position(), p0) * 1000.0}, {"onGround", W->ch->onGround()}};
  }
  return r;
}

json testCeiling() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(8, 0.5, 4), W->frame());
  W->box(W->at(-3, 1.45 + 0.25, 0), vec3(2, 0.25, 4), W->frame());   // a roof 1.45 m over the floor from x -5 to -1
  W->spawn(W->at(2, 0.02, 0));
  json r;
  W->in.crouch = true;
  for (int i = 0; i < 10; i++) W->step();
  r["crouchedHeight"] = W->ch->height;
  W->in.move = vec3(-W->fwd * 1.8);
  for (int i = 0; i < 150; i++) W->step();   // under the roof
  r["underRoofAt"] = W->along();
  W->in.crouch = false;
  W->in.move = vec3(0);
  for (int i = 0; i < 20; i++) W->step();
  r["standUpUnderRoof"] = W->ch->state().stance == Stance::Stand;
  r["heightUnderRoof"] = W->ch->height;
  W->in.move = vec3(W->fwd * 1.8);
  for (int i = 0; i < 150; i++) W->step();
  r["outAt"] = W->along();
  r["stoodUpOutside"] = W->ch->state().stance == Stance::Stand;
  // prone
  W->in.move = vec3(0);
  W->in.crawl = true;
  W->step();
  for (int i = 0; i < 5; i++) W->step();
  r["proneHeight"] = W->ch->height;
  r["proneEye"] = W->ch->eyeHeight();
  return r;
}

json testEdge() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(3, 0.5, 3), W->frame());
  json r;
  for (bool crouch : {true, false}) {
    W->spawn(W->at(1.5, 0.02, 0.4));
    W->in.crouch = crouch;
    W->in.move = vec3(glm::normalize(W->fwd + W->side * 0.3) * 1.8);   // at the edge, a little sideways
    double maxX = 0;
    json trace = json::array();
    for (int i = 0; i < 240; i++) {
      W->step();
      maxX = std::max(maxX, W->along());
      if (i % 12 == 0 && crouch) trace.push_back({W->along(), W->height(), W->ch->onGround(), (int)W->ch->state().stance});
    }
    if (crouch) r["trace"] = trace;
    r[crouch ? "crouched" : "standing"] = {{"edgeAt", 3.0}, {"furthest", maxX}, {"stillOnTop", W->height() > -0.1}, {"slidAlongEdge", glm::dot(W->ch->feet() - W->base, W->side) - 0.4}};
  }
  return r;
}

json testLadder() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(6, 0.5, 4), W->frame());
  W->box(W->at(1.6, 2.5, 0), vec3(0.3, 3, 2), W->frame());   // a wall 6 m high; the ladder on its face (-x side)
  W->box(W->at(4, 5.5 - 0.5 + 0.0, 0), vec3(2.2, 0.5, 2), W->frame());   // the top floor
  dvec3 ladderC = W->at(1.25, 3, 0);
  dvec3 lup = W->up, lout = -W->fwd;
  auto saved = physics().ladderQuery;
  physics().ladderQuery = [&](dvec3 p, LadderSample& o) {
    dvec3 d = p - ladderC;
    double y = glm::dot(d, lup), x = glm::dot(d, glm::cross(lup, lout)), z = glm::dot(d, lout);
    if (std::abs(x) > 0.55 || z < -0.15 || z > 0.6 || y - 0.9 > 3.05 || y < -3.9) return false;
    o.on = true, o.up = vec3(lup), o.out = vec3(lout), o.speed = 2.6f, o.top = 3 - (y - 0.9);
    return true;
  };
  W->spawn(W->at(0.6, 0.02, 0));
  W->in.move = vec3(W->fwd * 4.3);   // walking into it
  json r;
  double h0 = W->height();
  for (int i = 0; i < 60; i++) W->step();
  r["climbed1s"] = W->height() - h0;
  r["onLadder"] = W->ch->state().ladder;
  int top = -1;
  for (int i = 0; i < 240 && top < 0; i++) {
    W->step();
    if (W->ch->onGround() && W->height() > 5.4) top = i;
  }
  r["onTopFloorAfterS"] = top < 0 ? -1.0 : (top + 61) * W->h;
  r["climbSpeed"] = 2.6;
  r["final"] = {{"height", W->height()}, {"along", W->along()}, {"onGround", W->ch->onGround()}};
  physics().ladderQuery = saved;
  return r;
}

json testSwim() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(10, 0.5, 10), W->frame());
  W->box(W->at(10, 1.5, 0), vec3(0.5, 2.0, 10), W->frame());   // a pool wall at x = 9.5, 0.5 m out of the water
  dvec3 surfaceP = W->at(0, 3, 0), up = W->up;
  auto saved = physics().waterQuery;
  dvec3 fwd = W->fwd, base = W->base;
  physics().waterQuery = [&](dvec3 p, WaterSample& o) {
    if (glm::dot(p - base, fwd) > 9.5) return false;   // the pool ends at its wall
    o.depth = glm::dot(surfaceP - p, up);
    o.in = o.depth > 0;
    o.up = vec3(up);
    return true;
  };
  json r;
  W->spawn(W->at(0, 0.02, 0));
  int surfaced = -1;
  double minD = 1e9, maxD = -1e9;
  for (int i = 0; i < 600; i++) {
    W->step();
    float d = W->ch->waterDepth();
    if (surfaced < 0 && d < CharacterParams{}.floatDepth + 0.1f) surfaced = i;
    if (i > 360) minD = std::min(minD, (double)d), maxD = std::max(maxD, (double)d);
  }
  r["floatUpFromBottomS"] = surfaced < 0 ? -1.0 : (surfaced + 1) * W->h;
  r["treading"] = {{"centreDepthMin", minD}, {"centreDepthMax", maxD}, {"swimming", W->ch->state().swimming}, {"eyesUnder", W->ch->state().underwater}};
  W->in.crouch = true;
  for (int i = 0; i < 90; i++) W->step();
  r["dive1.5s"] = W->ch->waterDepth();
  W->in.crouch = false;
  W->in.jump = true;
  for (int i = 0; i < 120; i++) W->step();
  r["swimUp2s"] = W->ch->waterDepth();
  // swim to the wall and hop out
  W->in.move = vec3(W->fwd * 4.4);
  W->in.look = vec3(W->fwd);
  int out = -1;
  for (int i = 0; i < 600 && out < 0; i++) {
    W->step();
    if (W->along() > 10.6 && W->ch->onGround()) out = i;
  }
  r["hopOut"] = {{"outOnTheWallAfterS", out < 0 ? -1.0 : (out + 1) * W->h}, {"height", W->height()}, {"onGround", W->ch->onGround()}, {"inWater", W->ch->state().swimming}};
  physics().waterQuery = saved;
  return r;
}

// falls: 3 m and 5 m drops; the landing speed Health's fall damage reads (fallSpeed 9 m/s by default: ~4 m is safe)
json testFall() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  json r;
  for (double drop : {3.0, 5.0}) {
    W->box(W->at(0, -0.5, 0), vec3(10, 0.5f, 10), W->frame());
    W->box(W->at(0, drop - 0.5, 0), vec3(0.6f, 0.5f, 0.6f), W->frame());
    W->spawn(W->at(0, drop, 0));
    W->in.move = vec3(W->fwd * 4.3);
    int i = 0;
    for (; i < 120 && W->ch->state().air < 0.1f; i++) W->step();   // off the edge
    u32 l0 = W->ch->state().landings;
    for (; i < 400 && W->ch->state().landings == l0; i++) W->step();
    r[strf("drop%.0fm", drop)] = {{"landSpeed", W->ch->state().landSpeed}, {"hurts", W->ch->state().landSpeed > 9.0f}, {"steps", i}, {"along", W->along()}, {"height", W->height()}};
    for (BodyId b : W->bodies) physics().remove(b);
    W->bodies.clear();
  }
  return r;
}

// a low gap: walking in ducks by itself (crouch under 1.4 m, crawl under 1.0 m), standing again beyond it
json testCrawl() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  static const char* names[] = {"stand", "crouch", "crawl"};
  json r;
  for (double gap : {1.4, 0.95}) {
    W->box(W->at(6, -0.5, 0), vec3(12, 0.5f, 3), W->frame());
    W->box(W->at(6, gap + 0.5, 0), vec3(2, 0.5f, 3), W->frame());   // a slab from x 4 to 8
    W->spawn(W->at(0, 0, 0));
    W->in.move = vec3(W->fwd * 4.3);
    W->in.look = vec3(W->fwd);
    int lowest = 0;
    double through = -1;
    for (int i = 0; i < 900 && through < 0; i++) {
      W->step();
      lowest = std::max(lowest, (int)W->ch->state().stance);
      if (W->along() > 9.5) through = (i + 1) * W->h;
    }
    r[strf("gap%.2fm", gap)] = {{"lowest", names[lowest]}, {"throughAfterS", through}, {"stanceAfter", names[(int)W->ch->state().stance]}};
    for (BodyId b : W->bodies) physics().remove(b);
    W->bodies.clear();
  }
  return r;
}

// a 1.9 m wall: jump at it, hang on its top, push on to climb over; stand on top
json testLedge() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  W->box(W->at(0, -0.5, 0), vec3(6, 0.5f, 3), W->frame());
  W->box(W->at(3.5, 0.95, 0), vec3(1.5f, 0.95f, 3), W->frame());   // the wall's face at x = 2, its top at 1.9 m
  W->spawn(W->at(0.8, 0, 0));
  W->in.move = vec3(W->fwd * 4.3);
  W->in.look = vec3(W->fwd);
  W->press();
  int hungAt = -1, topAt = -1;
  for (int i = 0; i < 300 && topAt < 0; i++) {
    W->step();
    W->in.jump = i < 20;
    if (hungAt < 0 && W->ch->state().hanging) hungAt = i;
    if (W->ch->onGround() && W->height() > 1.8) topAt = i;
  }
  return json{{"hungAfterS", hungAt < 0 ? -1.0 : (hungAt + 1) * W->h}, {"onTopAfterS", topAt < 0 ? -1.0 : (topAt + 1) * W->h}, {"height", W->height()}};
}

// a building grid's voxels carry their own surfaces (an ice voxel is ice under the feet)
json testGridSurface() {
  std::string err;
  std::unique_ptr<TestWorld> W(makeWorld(err));
  if (!W) return json{{"error", err}};
  int ice = materials().find("ice"), metal = materials().find("metal");
  std::vector<VoxelGrid::Box> boxes = {{ivec3(0, 0, 0), ivec3(7, 0, 7), (u8)std::max(1, ice)}, {ivec3(8, 0, 0), ivec3(15, 0, 7), (u8)std::max(1, metal)}};
  BodyDesc d;
  d.shape = makeBoxesShape(boxes, 0.5f);
  d.pos = W->base - W->up * 0.5 - W->fwd * 1.0 - W->side * 2.0;
  d.rot = W->frame();
  d.motion = Motion::Static;
  W->bodies.push_back(physics().add(d));
  json r;
  W->spawn(W->at(0.2, 0.1, 0));
  for (int i = 0; i < 30; i++) W->step();
  r["onIce"] = W->ch->groundSurface() >= 0 ? surface(W->ch->groundSurface()).name : "";
  r["grounded"] = W->ch->onGround();
  r["feet"] = W->height();
  W->spawn(W->at(5.5, 0.1, 0));
  for (int i = 0; i < 30; i++) W->step();
  r["onMetal"] = W->ch->groundSurface() >= 0 ? surface(W->ch->groundSurface()).name : "";
  return r;
}

}  // namespace

void registerFeelTests() {
  registerCommand("character.info", "character.info [entity]: a character's movement state (player 1's by default)", [](auto& a) {
    Engine& en = engine();
    u32 id = a.size() > 1 ? (u32)std::stoul(a[1]) : (en.players.empty() ? 0 : en.players[0].entity);
    Character* c = en.character(id, false);
    if (!c) return json{{"error", "no character"}};
    const CharacterState& s = c->state();
    dvec3 p = c->position();
    vec3 v = c->velocity();
    int gs = c->groundSurface();
    static const char* st[] = {"stand", "crouch", "crawl"};
    return json{{"pos", {p.x, p.y, p.z}}, {"vel", {v.x, v.y, v.z}}, {"speed", glm::length(v)}, {"onGround", c->onGround()}, {"stance", st[(int)s.stance]},
                {"height", c->height}, {"eye", c->eyeHeight()}, {"coyote", s.coyote}, {"buffer", s.buffer}, {"air", s.air}, {"jumps", s.jumps},
                {"landings", s.landings}, {"landSpeed", s.landSpeed}, {"swimming", s.swimming}, {"underwater", s.underwater}, {"ladder", s.ladder},
                {"waterDepth", c->waterDepth()}, {"surface", gs >= 0 ? surface(gs).name : ""}, {"groundEntity", c->groundUser()}, {"platformYaw", s.platformYaw},
                {"manual", c->manual}};
  });
  registerCommand("camera.set", "camera.set <viewBob|cameraShake|fovKick|landingDip|fov|feelSounds> <value>: player camera settings (saved)", [](auto& a) {
    if (a.size() < 3) {
      json& S = settings();
      return json{{"viewBob", S.value("viewBob", 1.0)}, {"cameraShake", S.value("cameraShake", 1.0)}, {"fovKick", S.value("fovKick", 1.0)},
                  {"landingDip", S.value("landingDip", 1.0)}, {"fov", S.value("fov", 70.0)}, {"feelSounds", S.value("feelSounds", true)}};
    }
    if (a[1] == "feelSounds") settings()[a[1]] = a[2] == "1" || a[2] == "on" || a[2] == "true";
    else settings()[a[1]] = std::stod(a[2]);
    saveSettings();
    return json("ok");
  });
  registerCommand("feel.test", "feel.test [coyote|buffer|jump|surfaces|slope|ceiling|edge|ladder|swim|fall|crawl|ledge|gridsurface|all]: movement scenarios with numbers (play first)", [](auto& a) {
    std::string t = a.size() > 1 ? a[1] : "all";
    json r = json::object();
    if (t == "coyote" || t == "all") r["coyote"] = testCoyote();
    if (t == "buffer" || t == "all") r["buffer"] = testBuffer();
    if (t == "jump" || t == "all") r["jump"] = testJump();
    if (t == "surfaces" || t == "all") r["surfaces"] = testSurfaces();
    if (t == "slope" || t == "all") r["slope"] = testSlope();
    if (t == "ceiling" || t == "all") r["ceiling"] = testCeiling();
    if (t == "edge" || t == "all") r["edge"] = testEdge();
    if (t == "ladder" || t == "all") r["ladder"] = testLadder();
    if (t == "swim" || t == "all") r["swim"] = testSwim();
    if (t == "fall" || t == "all") r["fall"] = testFall();
    if (t == "crawl" || t == "all") r["crawl"] = testCrawl();
    if (t == "ledge" || t == "all") r["ledge"] = testLedge();
    if (t == "gridsurface" || t == "all") r["gridsurface"] = testGridSurface();
    return r;
  });
}

}  // namespace kosmos
