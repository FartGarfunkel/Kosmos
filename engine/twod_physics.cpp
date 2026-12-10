// twod_physics.cpp: 2D physics on Box2D v3 (no Box2D types outside this file) and the built-in 2D behaviours.
//  - The world exists while playing (made on the first frame of play, dropped at stop: Physics::generation() tells).
//    It steps at a fixed 60 Hz (4 substeps) from an engine update hook; entities get poses interpolated between the
//    last two steps, so motion is smooth at any frame rate.
//  - Body2D -> a body; Collider2D -> a shape on the entity's own Body2D or the nearest Body2D above it (none: an
//    implicit static body). An entity moved by code or the editor (its pose differs from what physics wrote) is
//    teleported (static/dynamic) or driven to it (kinematic, so it pushes what it touches).
//  - Tilemaps with collision: per chunk, one static body of greedy-merged boxes over solid tiles, rebuilt when the
//    chunk's tiles change (digging and placing while playing). Contacts with it report the tilemap's entity.
//  - Polygon colliders: concave outlines split into convex parts (twod_poly.cpp), one Box2D polygon each.
//  - One-way platforms (Collider2D.oneWay, one-way tiles): a pre-solve callback keeps a contact only when the other
//    body comes onto the top (local +y) and is not already deep inside; continuous collision likewise. The idea is
//    Box2D's own platformer sample's (MIT); the code is ours.
//  - Joint2D -> Box2D joints once both bodies exist (re-made when a body is rebuilt; breakForce -> JointBreak).
//  - Events: contact begin/end/hit and sensor enter/exit go to Behaviour::contact of both entities (userA = self).
//  - Behaviours: "Platformer2D" and "TileDigger2D" (see registerTwoDPhysics).
#include <box2d/box2d.h>
#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <deque>

#include "app.h"
#include "twod.h"

namespace kosmos {

namespace {

constexpr double STEP = 1.0 / 60.0;
constexpr int SUBSTEPS = 4;

struct BodySlot {
  b2BodyId id = b2_nullBodyId;
  u32 entity = 0;
  const Component* owner = nullptr;   // the Body2D, or the Collider2D of an implicit static body
  bool implicit = false;
  Body2DType type = Body2DType::Static;
  dvec2 prevP{0}, curP{0};
  double prevA = 0, curA = 0;
  dvec3 written{0};
  double writtenA = 0;
  bool hasWritten = false;
  int shapes = 0;
  bool live = false;
};
struct TileBody {
  b2BodyId id = b2_nullBodyId;
  u32 rev = 0;
  int shapes = 0;
};
struct TileMapPhys {
  const Tilemap* comp = nullptr;
  u64 setVersion = 0;
  dvec3 pos{0};
  double angle = 0, cellSize = 0;
  std::unordered_map<u64, TileBody> chunks;
};
struct JointSlot {
  b2JointId id = b2_nullJointId;
  u32 entity = 0;
  const Joint2D* comp = nullptr;
};
struct PlatState {
  float coyote = 0, buffer = 0;
  bool jumping = false;
  int airJumps = 0;
  double digT = 0;
};
struct P2D {
  b2WorldId world = b2_nullWorldId;
  u32 gen = 0;
  std::vector<BodySlot> bodies;
  std::vector<u32> freeSlots;
  std::unordered_map<u32, u32> implicitOf;    // entity -> slot
  std::unordered_map<u32, TileMapPhys> tilemaps;
  std::vector<JointSlot> joints;
  b2BodyId ground = b2_nullBodyId;
  double accum = 0;
  int stepsThisFrame = 0;
  Physics2DStats stats;
  bool debug = false;
  std::unordered_map<u32, PlatState> plat;
  std::unordered_map<u64, vec2> oneWay;       // one-way shapes (b2StoreShapeId) -> their top in the body's space (read by step threads)
  std::deque<std::pair<double, ContactEvent>> recent;
  // virtual cursors (one per local player): window position, the view rect it lives in
  vec2 cursor[4] = {};
  ivec4 viewRect[4] = {};
  bool cursorSet[4] = {};
};
P2D& P() {
  static P2D p;
  return p;
}

inline void* toUser(u32 e) { return (void*)(uintptr_t)e; }
inline u32 fromUser(void* p) { return (u32)(uintptr_t)p; }
inline b2Pos pos2(dvec2 p) { return b2Pos{(decltype(b2Pos{}.x))p.x, (decltype(b2Pos{}.y))p.y}; }
inline dvec2 dv(b2Pos p) { return dvec2(p.x, p.y); }
double angleOf(dquat q) { return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z)); }

// ---- world lifetime -------------------------------------------------------------------------------------------------
void resetHandles(Scene& sc) {
  for (auto& [id, e] : sc.entities()) {
    if (auto* b = e->get<Body2D>()) b->handle = 0;
    if (auto* c = e->get<Collider2D>()) c->handle = 0;
    if (auto* j = e->get<Joint2D>()) j->handle = 0, j->broken = false;
  }
}

void destroyWorld() {
  P2D& p = P();
  if (B2_IS_NON_NULL(p.world)) b2DestroyWorld(p.world);
  p.world = b2_nullWorldId;
  p.bodies.clear();
  p.freeSlots.clear();
  p.implicitOf.clear();
  p.tilemaps.clear();
  p.joints.clear();
  p.ground = b2_nullBodyId;
  p.plat.clear();
  p.oneWay.clear();
  p.accum = 0;
  p.stats = Physics2DStats{};
}

vec2 sceneGravity(const Scene& sc) {
  for (auto& [id, e] : sc.entities())
    if (World* w = e->get<World>()) return vec2(w->gravity.x, w->gravity.y);
  return vec2(0, -9.81f);
}

// one-way platforms (called from Box2D's worker threads: reads only)
bool oneWayKeep(b2ShapeId a, b2ShapeId b, b2Vec2 normal, float minSep) {
  auto& ow = P().oneWay;
  auto ia = ow.find(b2StoreShapeId(a));
  auto ib = ia == ow.end() ? ow.find(b2StoreShapeId(b)) : ow.end();
  if (ia == ow.end() && ib == ow.end()) return true;
  b2ShapeId plat = ia != ow.end() ? a : b;
  vec2 up = ia != ow.end() ? ia->second : ib->second;
  float sign = ia != ow.end() ? 1.0f : -1.0f;   // the normal points from A to B: from the platform when it is A
  b2Vec2 w = b2RotateVector(b2Body_GetRotation(b2Shape_GetBody(plat)), b2Vec2{up.x, up.y});
  float nUp = sign * (normal.x * w.x + normal.y * w.y);
  return nUp > 0.7f && minSep > -0.06f;   // onto the top, not already half through it
}
void preSolve(b2ShapeId a, b2ShapeId b, b2Manifold* m, void*) {
  float minSep = FLT_MAX;
  for (int i = 0; i < m->pointCount; i++) minSep = std::min(minSep, m->points[i].separation);
  if (!oneWayKeep(a, b, m->normal, minSep)) m->pointCount = 0;
}
bool preContinuous(b2ShapeId a, b2ShapeId b, b2Pos, b2Vec2 normal, void*) { return oneWayKeep(a, b, normal, 0); }   // (normal: A to B too)

void createWorld(Scene& sc) {
  P2D& p = P();
  destroyWorld();
  b2WorldDef wd = b2DefaultWorldDef();
  vec2 g = sceneGravity(sc);
  wd.gravity = b2Vec2{g.x, g.y};
  wd.hitEventThreshold = 1.0f;
  p.world = b2CreateWorld(&wd);
  b2World_SetPreSolveCallback(p.world, preSolve, preContinuous, nullptr);
  b2BodyDef bd = b2DefaultBodyDef();
  p.ground = b2CreateBody(p.world, &bd);
  resetHandles(sc);
}

// ---- bodies ---------------------------------------------------------------------------------------------------------
BodySlot* slotOf(u32 handle) {
  P2D& p = P();
  if (!handle || handle > p.bodies.size() || !p.bodies[handle - 1].live) return nullptr;
  return &p.bodies[handle - 1];
}

void freeSlot(u32 handle) {
  P2D& p = P();
  BodySlot* s = slotOf(handle);
  if (!s) return;
  if (B2_IS_NON_NULL(p.world) && b2Body_IsValid(s->id)) b2DestroyBody(s->id);
  if (s->implicit) p.implicitOf.erase(s->entity);
  *s = BodySlot{};
  p.freeSlots.push_back(handle - 1);
}

u32 allocSlot() {
  P2D& p = P();
  if (!p.freeSlots.empty()) {
    u32 i = p.freeSlots.back();
    p.freeSlots.pop_back();
    return i + 1;
  }
  p.bodies.emplace_back();
  return (u32)p.bodies.size();
}

// the entity whose Body2D a collider on `e` joins (self or the nearest ancestor), or 0
u32 bodyOwner(const Scene& sc, const Entity* e) {
  for (const Entity* x = e; x; x = sc.get(x->parent))
    if (x->get<Body2D>()) return x->id;
  return 0;
}

b2Filter filterOf(const Collider2D& c) {
  b2Filter f = b2DefaultShapeDef().filter;
  f.categoryBits = (u64)(u32)c.category;
  f.maskBits = c.mask == -1 ? ~0ULL : (u64)(u32)c.mask;
  return f;
}

bool addShape(const Scene& sc, BodySlot& s, const Entity* bodyE, const Entity* ce, Collider2D& c) {
  WorldXf bx = sc.world(bodyE), cx = sc.world(ce);
  dvec3 lc = bx.toLocal(cx.toWorld(dvec3(c.offset)));
  double ra = angleOf(glm::inverse(bx.rot) * cx.rot);
  b2Vec2 center{(float)lc.x, (float)lc.y};
  b2Rot rot = b2MakeRot((float)ra);
  vec2 sc2 = glm::abs(vec2(ce->scale.x, ce->scale.y));
  b2ShapeDef d = b2DefaultShapeDef();
  d.userData = toUser(ce->id);
  d.density = std::max(c.density, 0.0f);
  d.material.friction = c.friction;
  d.material.restitution = c.restitution;
  d.isSensor = c.sensor;
  d.enableSensorEvents = true;
  d.enableContactEvents = true;
  d.enableHitEvents = s.type == Body2DType::Dynamic;
  d.filter = filterOf(c);
  d.updateBodyMass = false;
  d.enablePreSolveEvents = c.oneWay && !c.sensor;
  b2ShapeId sid = b2_nullShapeId;
  auto noteOneWay = [&](b2ShapeId id) {   // its top: the collider entity's +y, in the body's space
    if (!d.enablePreSolveEvents || B2_IS_NULL(id)) return;
    dvec3 upB = glm::inverse(bx.rot) * (cx.rot * dvec3(0, 1, 0));
    P().oneWay[b2StoreShapeId(id)] = glm::normalize(vec2(upB.x, upB.y) + vec2(0, 1e-6f));
  };
  switch (c.shape) {
    case Shape2D::Box: {
      float hx = std::max(c.size.x * sc2.x, 0.005f), hy = std::max(c.size.y * sc2.y, 0.005f);
      float r = std::min({c.radius, hx * 0.95f, hy * 0.95f});
      b2Polygon poly = r > 0 ? b2MakeOffsetRoundedBox(hx - r, hy - r, center, rot, r) : b2MakeOffsetBox(hx, hy, center, rot);
      sid = b2CreatePolygonShape(s.id, &d, &poly);
      break;
    }
    case Shape2D::Circle: {
      b2Circle circ{center, std::max(c.size.x * sc2.x, 0.005f)};
      sid = b2CreateCircleShape(s.id, &d, &circ);
      break;
    }
    case Shape2D::Capsule: {
      float r = std::max(c.size.x * sc2.x, 0.005f), hh = std::max(c.size.y * sc2.y, 0.001f);
      b2Vec2 up = b2RotateVector(rot, b2Vec2{0, hh});
      b2Capsule cap{b2Vec2{center.x - up.x, center.y - up.y}, b2Vec2{center.x + up.x, center.y + up.y}, r};
      sid = b2CreateCapsuleShape(s.id, &d, &cap);
      break;
    }
    case Shape2D::Polygon: {   // convex parts (twod_poly.cpp), each in the body's space
      std::vector<vec2> pts;
      for (auto& q : c.points) {
        dvec3 w = cx.toWorld(dvec3(dvec2(c.offset) + dvec2(q) * dvec2(ce->scale.x, ce->scale.y), 0));
        dvec3 l = bx.toLocal(w);
        pts.push_back(vec2(l.x, l.y));
      }
      int made = 0;
      for (auto& part : convexParts(pts, B2_MAX_POLYGON_VERTICES)) {
        std::vector<b2Vec2> bv;
        for (auto& v : part) bv.push_back(b2Vec2{v.x, v.y});
        b2Hull hull = b2ComputeHull(bv.data(), (int)bv.size());
        if (hull.count < 3) continue;   // (a sliver thinner than Box2D's slop)
        b2Polygon poly = b2MakePolygon(&hull, std::max(0.0f, std::min(c.radius, 0.25f)));
        b2ShapeId id = b2CreatePolygonShape(s.id, &d, &poly);
        noteOneWay(id);
        if (B2_IS_NON_NULL(id)) sid = id, made++;
      }
      if (!made && !c.points.empty()) KWARN("Collider2D on '%s': its polygon has no usable area (%d points)", ce->name.c_str(), (int)c.points.size());
      s.shapes += std::max(0, made - 1);   // (one more below)
      break;
    }
  }
  if (c.shape != Shape2D::Polygon) noteOneWay(sid);
  c.handle = B2_IS_NON_NULL(sid) ? 1 : 0;
  s.shapes += c.handle;
  return c.handle != 0;
}

void createBody(Scene& sc, Entity* e, const Component* owner, bool implicit) {
  P2D& p = P();
  Body2D* b = implicit ? nullptr : e->get<Body2D>();
  u32 h = allocSlot();
  BodySlot& s = p.bodies[h - 1];
  s = BodySlot{};
  s.live = true;
  s.entity = e->id;
  s.owner = owner;
  s.implicit = implicit;
  s.type = b ? b->type : Body2DType::Static;
  WorldXf xf = sc.world(e);
  b2BodyDef bd = b2DefaultBodyDef();
  bd.type = s.type == Body2DType::Dynamic ? b2_dynamicBody : s.type == Body2DType::Kinematic ? b2_kinematicBody : b2_staticBody;
  bd.position = pos2(dvec2(xf.pos));
  double a = angleOf(xf.rot);
  bd.rotation = b2MakeRot((float)a);
  bd.userData = toUser(e->id);
  if (b) {
    bd.gravityScale = b->gravityScale;
    bd.linearDamping = b->linearDamping;
    bd.angularDamping = b->angularDamping;
    bd.motionLocks.angularZ = b->fixedRotation;
    bd.isBullet = b->bullet;
    bd.enableSleep = b->canSleep;
    bd.linearVelocity = b2Vec2{b->velocity.x, b->velocity.y};
    b->handle = h;
  }
  s.id = b2CreateBody(p.world, &bd);
  s.prevP = s.curP = dvec2(xf.pos);
  s.prevA = s.curA = a;
  s.written = xf.pos;
  s.writtenA = a;
  s.hasWritten = true;
  if (implicit) p.implicitOf[e->id] = h;
  // its colliders: its own, and those of descendants that have no Body2D of their own
  std::vector<Entity*> stack{e};
  while (!stack.empty()) {
    Entity* x = stack.back();
    stack.pop_back();
    if (Collider2D* c = x->get<Collider2D>(); c && x->enabled) addShape(sc, s, e, x, *c);
    if (!implicit)
      for (u32 k : x->children)
        if (Entity* ke = sc.get(k); ke && !ke->get<Body2D>()) stack.push_back(ke);
  }
  b2Body_UpdateMassFromShapes(s.id);
}

// ---- tilemap colliders ----------------------------------------------------------------------------------------------
void buildChunk(TileMapPhys& tp, const Tilemap& tm, const Tilemap::Chunk& ch, TileBody& tb) {
  P2D& p = P();
  if (B2_IS_NON_NULL(tb.id) && b2Body_IsValid(tb.id)) b2DestroyBody(tb.id);
  tb.id = b2_nullBodyId;
  tb.shapes = 0;
  tb.rev = ch.rev;
  if (!ch.count) return;
  const int N = Tilemap::CHUNK;
  const Tileset* ts = tm.ts.get();
  auto solidF = [&](int i) -> float {   // friction of a solid cell (+1000: one-way), < 0 if not solid
    u16 id = ch.t[i];
    if (!id) return -1;
    const TileDef* d = ts ? ts->tile(id) : nullptr;
    if (d && !d->solid) return -1;
    return d ? d->friction + (d->oneWay ? 1000.0f : 0.0f) : 0.6f;
  };
  std::vector<u8> used(N * N, 0);
  b2BodyDef bd = b2DefaultBodyDef();
  bd.position = pos2(dvec2(tp.pos));
  bd.rotation = b2MakeRot((float)tp.angle);
  bd.userData = toUser(tm.entity->id);
  double cs = tm.cellSize;
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      int i = y * N + x;
      float f = solidF(i);
      if (used[i] || f < 0) continue;
      int w = 1;   // greedy: widest run, then as many identical rows as fit
      while (x + w < N && !used[i + w] && solidF(i + w) == f) w++;
      int h = 1;
      for (; y + h < N; h++) {
        bool ok = true;
        for (int k = 0; k < w && ok; k++) ok = !used[(y + h) * N + x + k] && solidF((y + h) * N + x + k) == f;
        if (!ok) break;
      }
      for (int yy = 0; yy < h; yy++)
        for (int k = 0; k < w; k++) used[(y + yy) * N + x + k] = 1;
      if (B2_IS_NULL(tb.id)) tb.id = b2CreateBody(p.world, &bd);
      b2ShapeDef sd = b2DefaultShapeDef();
      sd.userData = toUser(tm.entity->id);
      sd.material.friction = f >= 1000 ? f - 1000 : f;
      sd.enablePreSolveEvents = f >= 1000;   // one-way tiles (platforms): the tilemap's +y is their top
      sd.enableSensorEvents = true;
      sd.enableContactEvents = true;
      double cx = (ch.c.x * N + x + w * 0.5) * cs, cy = (ch.c.y * N + y + h * 0.5) * cs;
      b2Polygon box = b2MakeOffsetBox((float)(w * cs * 0.5), (float)(h * cs * 0.5), b2Vec2{(float)cx, (float)cy}, b2Rot_identity);
      b2ShapeId tsid = b2CreatePolygonShape(tb.id, &sd, &box);
      if (sd.enablePreSolveEvents) p.oneWay[b2StoreShapeId(tsid)] = vec2(0, 1);
      tb.shapes++;
    }
}

void syncTilemaps(Scene& sc) {
  P2D& p = P();
  double t0 = nowSeconds();
  std::unordered_map<u32, bool> seen;
  for (auto& [id, e] : sc.entities()) {
    Tilemap* tm = e->get<Tilemap>();
    if (!tm || !tm->collision || !e->enabled) continue;
    if (!tm->ts || tm->ts->path != tm->tileset) tm->resolve();
    seen[id] = true;
    TileMapPhys& tp = p.tilemaps[id];
    WorldXf xf = sc.world(e.get());
    double a = angleOf(xf.rot);
    u64 setV = tm->ts ? tm->ts->version : 0;
    bool moved = tp.comp != tm || glm::distance(tp.pos, xf.pos) > 1e-6 || std::abs(tp.angle - a) > 1e-6 || tp.cellSize != tm->cellSize || tp.setVersion != setV;
    if (moved) {   // everything again
      for (auto& [k, tb] : tp.chunks)
        if (B2_IS_NON_NULL(tb.id) && b2Body_IsValid(tb.id)) b2DestroyBody(tb.id);
      tp.chunks.clear();
      tp.comp = tm;
      tp.pos = xf.pos;
      tp.angle = a;
      tp.cellSize = tm->cellSize;
      tp.setVersion = setV;
    }
    for (auto& [k, ch] : tm->chunks) {
      TileBody& tb = tp.chunks[k];
      if (tb.rev != ch.rev || (B2_IS_NULL(tb.id) && ch.count && tb.rev == 0)) buildChunk(tp, *tm, ch, tb);
    }
  }
  for (auto it = p.tilemaps.begin(); it != p.tilemaps.end();) {
    if (seen.count(it->first)) {
      ++it;
      continue;
    }
    for (auto& [k, tb] : it->second.chunks)
      if (B2_IS_NON_NULL(tb.id) && b2Body_IsValid(tb.id)) b2DestroyBody(tb.id);
    it = p.tilemaps.erase(it);
  }
  p.stats.tileBuildMs = (nowSeconds() - t0) * 1000;
}

// ---- joints ---------------------------------------------------------------------------------------------------------
b2BodyId bodyIdOfEntity(const Scene& sc, u32 entity) {
  P2D& p = P();
  const Entity* e = sc.get(entity);
  if (!e) return b2_nullBodyId;
  if (u32 o = bodyOwner(sc, e))
    if (BodySlot* s = slotOf(sc.get(o)->get<Body2D>()->handle)) return s->id;
  if (auto it = p.implicitOf.find(entity); it != p.implicitOf.end())
    if (BodySlot* s = slotOf(it->second)) return s->id;
  return b2_nullBodyId;
}

void createJoint(Scene& sc, Entity* e, Joint2D& j) {
  P2D& p = P();
  b2BodyId a = bodyIdOfEntity(sc, e->id);
  Entity* oe = j.other ? sc.get((u32)j.other) : nullptr;
  if (j.other && !oe) return;
  b2BodyId b = oe ? bodyIdOfEntity(sc, oe->id) : p.ground;
  if (B2_IS_NULL(a) || B2_IS_NULL(b) || B2_ID_EQUALS(a, b)) return;
  WorldXf xf = sc.world(e);
  dvec3 wa = xf.toWorld(dvec3(j.anchor));
  dvec3 wb = oe ? sc.world(oe).toWorld(dvec3(j.otherAnchor)) : dvec3(j.otherAnchor);
  if (j.type != Joint2DType::Distance) wb = wa;   // the others pin one shared point
  dvec3 axisW = xf.rot * dvec3(j.axis);
  b2Rot axisRot = b2MakeRot((float)std::atan2(axisW.y, axisW.x));
  if (j.type == Joint2DType::Revolute || j.type == Joint2DType::Weld) axisRot = b2Rot_identity;
  b2JointDef base{};
  auto fill = [&](b2JointDef& bj) {
    bj.bodyIdA = a;
    bj.bodyIdB = b;
    bj.localFrameA.p = b2Body_GetLocalPoint(a, pos2(dvec2(wa)));
    bj.localFrameB.p = b2Body_GetLocalPoint(b, pos2(dvec2(wb)));
    bj.localFrameA.q = b2InvMulRot(b2Body_GetRotation(a), axisRot);
    bj.localFrameB.q = b2InvMulRot(b2Body_GetRotation(b), axisRot);
    bj.collideConnected = j.collideConnected;
    bj.forceThreshold = j.breakForce > 0 ? j.breakForce : FLT_MAX;
    bj.torqueThreshold = FLT_MAX;
    bj.userData = toUser(e->id);
  };
  b2JointId id = b2_nullJointId;
  switch (j.type) {
    case Joint2DType::Distance: {
      b2DistanceJointDef d = b2DefaultDistanceJointDef();
      fill(d.base);
      d.length = j.length > 0 ? j.length : (float)std::max(0.01, glm::distance(dvec2(wa), dvec2(wb)));
      d.enableSpring = j.stiffness > 0;
      d.hertz = j.stiffness;
      d.dampingRatio = j.damping;
      d.enableLimit = j.limits;
      d.minLength = j.lower;
      d.maxLength = j.upper > j.lower ? j.upper : FLT_MAX;
      d.enableMotor = j.motor;
      d.maxMotorForce = j.maxMotorForce;
      d.motorSpeed = j.motorSpeed;
      id = b2CreateDistanceJoint(p.world, &d);
      break;
    }
    case Joint2DType::Revolute: {
      b2RevoluteJointDef d = b2DefaultRevoluteJointDef();
      fill(d.base);
      d.enableLimit = j.limits;
      d.lowerAngle = j.lower;
      d.upperAngle = j.upper;
      d.enableMotor = j.motor;
      d.maxMotorTorque = j.maxMotorForce;
      d.motorSpeed = j.motorSpeed;
      d.enableSpring = j.stiffness > 0;
      d.hertz = j.stiffness;
      d.dampingRatio = j.damping;
      id = b2CreateRevoluteJoint(p.world, &d);
      break;
    }
    case Joint2DType::Prismatic: {
      b2PrismaticJointDef d = b2DefaultPrismaticJointDef();
      fill(d.base);
      d.enableLimit = j.limits;
      d.lowerTranslation = j.lower;
      d.upperTranslation = j.upper;
      d.enableMotor = j.motor;
      d.maxMotorForce = j.maxMotorForce;
      d.motorSpeed = j.motorSpeed;
      d.enableSpring = j.stiffness > 0;
      d.hertz = j.stiffness;
      d.dampingRatio = j.damping;
      id = b2CreatePrismaticJoint(p.world, &d);
      break;
    }
    case Joint2DType::Weld: {
      b2WeldJointDef d = b2DefaultWeldJointDef();
      fill(d.base);
      d.linearHertz = d.angularHertz = j.stiffness;
      d.linearDampingRatio = d.angularDampingRatio = j.damping;
      id = b2CreateWeldJoint(p.world, &d);
      break;
    }
    case Joint2DType::Wheel: {
      b2WheelJointDef d = b2DefaultWheelJointDef();
      fill(d.base);
      d.enableSpring = j.stiffness > 0;
      if (j.stiffness > 0) d.hertz = j.stiffness;
      d.dampingRatio = j.damping;
      d.enableLimit = j.limits;
      d.lowerTranslation = j.lower;
      d.upperTranslation = j.upper;
      d.enableMotor = j.motor;
      d.maxMotorTorque = j.maxMotorForce;
      d.motorSpeed = j.motorSpeed;
      id = b2CreateWheelJoint(p.world, &d);
      break;
    }
  }
  (void)base;
  if (B2_IS_NULL(id)) return;
  p.joints.push_back({id, e->id, &j});
  j.handle = (u32)p.joints.size();
}

// ---- events ---------------------------------------------------------------------------------------------------------
void deliver2D(Scene& s, u64 self, const ContactEvent& ev, bool swap) {
  Entity* e = s.get((u32)self);
  if (!self || !e || !e->enabled) return;
  Script* sc = e->get<Script>();
  const Behaviour* b = sc ? findBehaviour(sc->behaviour) : nullptr;
  if (!b || !b->contact) return;
  ContactEvent me = ev;
  if (swap) {
    std::swap(me.bodyA, me.bodyB);
    std::swap(me.userA, me.userB);
    me.normal = -me.normal;
  }
  b->contact(s, *e, *sc, me);
}

u32 shapeEntity(b2ShapeId s) { return b2Shape_IsValid(s) ? fromUser(b2Shape_GetUserData(s)) : 0; }

void collectEvents(Scene& sc, std::vector<ContactEvent>& out) {
  P2D& p = P();
  b2ContactEvents ce = b2World_GetContactEvents(p.world);
  for (int i = 0; i < ce.beginCount; i++) {
    auto& b = ce.beginEvents[i];
    ContactEvent ev;
    ev.kind = ContactKind::Begin;
    ev.userA = shapeEntity(b.shapeIdA);
    ev.userB = shapeEntity(b.shapeIdB);
    if (b2Contact_IsValid(b.contactId)) {
      b2ContactData cd = b2Contact_GetData(b.contactId);
      ev.normal = vec3(cd.manifold.normal.x, cd.manifold.normal.y, 0);
      if (cd.manifold.pointCount > 0 && b2Shape_IsValid(b.shapeIdA)) {
        b2Pos bp = b2Body_GetPosition(b2Shape_GetBody(b.shapeIdA));
        ev.point = dvec3(bp.x + cd.manifold.points[0].anchorA.x, bp.y + cd.manifold.points[0].anchorA.y, 0);
      }
    }
    out.push_back(ev);
  }
  for (int i = 0; i < ce.endCount; i++) {
    ContactEvent ev;
    ev.kind = ContactKind::End;
    ev.userA = shapeEntity(ce.endEvents[i].shapeIdA);
    ev.userB = shapeEntity(ce.endEvents[i].shapeIdB);
    out.push_back(ev);
  }
  for (int i = 0; i < ce.hitCount; i++) {
    auto& h = ce.hitEvents[i];
    ContactEvent ev;
    ev.kind = ContactKind::Hit;
    ev.userA = shapeEntity(h.shapeIdA);
    ev.userB = shapeEntity(h.shapeIdB);
    ev.point = dvec3(h.point.x, h.point.y, 0);
    ev.normal = vec3(h.normal.x, h.normal.y, 0);
    ev.speed = h.approachSpeed;
    out.push_back(ev);
  }
  b2SensorEvents se = b2World_GetSensorEvents(p.world);
  for (int i = 0; i < se.beginCount; i++) {
    ContactEvent ev;
    ev.kind = ContactKind::TriggerEnter;
    ev.userA = shapeEntity(se.beginEvents[i].sensorShapeId);
    ev.userB = shapeEntity(se.beginEvents[i].visitorShapeId);
    out.push_back(ev);
  }
  for (int i = 0; i < se.endCount; i++) {
    ContactEvent ev;
    ev.kind = ContactKind::TriggerExit;
    ev.userA = shapeEntity(se.endEvents[i].sensorShapeId);
    ev.userB = shapeEntity(se.endEvents[i].visitorShapeId);
    out.push_back(ev);
  }
  b2JointEvents je = b2World_GetJointEvents(p.world);
  for (int i = 0; i < je.count; i++) {   // over the threshold: it breaks
    b2JointId jid = je.jointEvents[i].jointId;
    if (!b2Joint_IsValid(jid)) continue;
    u32 ent = fromUser(je.jointEvents[i].userData);
    b2Vec2 f = b2Joint_GetConstraintForce(jid);
    ContactEvent ev;
    ev.kind = ContactKind::JointBreak;
    ev.userA = ev.userB = ent;
    ev.impulse = std::sqrt(f.x * f.x + f.y * f.y);
    for (size_t k = 0; k < p.joints.size(); k++)
      if (B2_ID_EQUALS(p.joints[k].id, jid)) {
        ev.joint = (u32)k + 1;
        if (Entity* e = sc.get(ent))
          if (Joint2D* j = e->get<Joint2D>()) j->broken = true, j->handle = 0;
        p.joints[k].id = b2_nullJointId;
      }
    b2DestroyJoint(jid);
    KLOG("2D joint on '%s' broke (%.0f N)", sc.get(ent) ? sc.get(ent)->name.c_str() : "?", ev.impulse);
    out.push_back(ev);
  }
}

// ---- debug draw -----------------------------------------------------------------------------------------------------
vec4 hexColor(b2HexColor c, float a = 0.9f) { return vec4(((u32)c >> 16 & 255) / 255.f, ((u32)c >> 8 & 255) / 255.f, ((u32)c & 255) / 255.f, a); }
dvec3 xfPoint(b2WorldTransform t, b2Vec2 v) {
  b2Vec2 r = b2RotateVector(t.q, v);
  return dvec3(t.p.x + r.x, t.p.y + r.y, 0.01);
}
void drawCircleLines(dvec3 c, double r, vec4 col) {
  dvec3 prev = c + dvec3(r, 0, 0);
  for (int i = 1; i <= 24; i++) {
    double a = TAU * i / 24;
    dvec3 q = c + dvec3(std::cos(a) * r, std::sin(a) * r, 0);
    line2D(prev, q, col);
    prev = q;
  }
}
void debugDrawWorld(const Camera& cam) {
  P2D& p = P();
  b2DebugDraw dd = b2DefaultDebugDraw();
  dd.DrawPolygonFcn = [](b2WorldTransform t, const b2Vec2* v, int n, b2HexColor c, void*) {
    for (int i = 0; i < n; i++) line2D(xfPoint(t, v[i]), xfPoint(t, v[(i + 1) % n]), hexColor(c));
  };
  dd.DrawSolidPolygonFcn = [](b2WorldTransform t, const b2Vec2* v, int n, float, b2HexColor c, void*) {
    for (int i = 0; i < n; i++) line2D(xfPoint(t, v[i]), xfPoint(t, v[(i + 1) % n]), hexColor(c));
  };
  dd.DrawCircleFcn = [](b2Pos c, float r, b2HexColor col, void*) { drawCircleLines(dvec3(c.x, c.y, 0.01), r, hexColor(col)); };
  dd.DrawSolidCircleFcn = [](b2WorldTransform t, b2Vec2 c, float r, b2HexColor col, void*) {
    dvec3 cc = xfPoint(t, c);
    drawCircleLines(cc, r, hexColor(col));
    b2Vec2 ax = b2RotateVector(t.q, b2Vec2{r, 0});
    line2D(cc, cc + dvec3(ax.x, ax.y, 0), hexColor(col));
  };
  dd.DrawSolidCapsuleFcn = [](b2Pos a, b2Pos b, float r, b2HexColor col, void*) {
    dvec3 pa(a.x, a.y, 0.01), pb(b.x, b.y, 0.01);
    drawCircleLines(pa, r, hexColor(col));
    drawCircleLines(pb, r, hexColor(col));
    dvec3 d = pb - pa;
    dvec3 n = glm::length(d) > 1e-6 ? glm::normalize(dvec3(-d.y, d.x, 0)) * (double)r : dvec3(r, 0, 0);
    line2D(pa + n, pb + n, hexColor(col));
    line2D(pa - n, pb - n, hexColor(col));
  };
  dd.DrawLineFcn = [](b2Pos a, b2Pos b, b2HexColor col, void*) { line2D(dvec3(a.x, a.y, 0.01), dvec3(b.x, b.y, 0.01), hexColor(col)); };
  dd.DrawPointFcn = [](b2Pos a, float, b2HexColor col, void*) { rect2D(dvec3(a.x, a.y, 0.01), vec2(0.05f), 0, hexColor(col)); };
  double h = cam.ortho ? cam.orthoHeight : 40.0;
  dd.drawingBounds.lowerBound = b2Vec2{(float)(cam.pos.x - h * 1.2), (float)(cam.pos.y - h * 0.7)};
  dd.drawingBounds.upperBound = b2Vec2{(float)(cam.pos.x + h * 1.2), (float)(cam.pos.y + h * 0.7)};
  dd.drawShapes = true;
  dd.drawJoints = true;
  dd.drawContacts = false;
  b2World_Draw(p.world, &dd);
}

// ---- the step -------------------------------------------------------------------------------------------------------
void writeEntity(Scene& sc, Entity* e, dvec2 pos, double a, BodySlot& s) {
  WorldXf w = sc.world(e);
  dvec3 wp(pos.x, pos.y, w.pos.z);
  dquat wr = glm::angleAxis(a, dvec3(0, 0, 1));
  WorldXf par = e->parent ? sc.world(e->parent) : WorldXf{};
  e->pos = par.toLocal(wp);
  e->rot = glm::normalize(glm::inverse(par.rot) * wr);
  s.written = wp;
  s.writtenA = a;
  s.hasWritten = true;
}

void update2D(double dt) {
  Engine& en = engine();
  Scene& sc = en.scene;
  P2D& p = P();
  if (!sc.playing) {
    if (B2_IS_NON_NULL(p.world)) {
      destroyWorld();
      resetHandles(sc);
    }
    return;
  }
  // is there anything 2D to simulate? (a 3D game pays nothing)
  bool any = B2_IS_NON_NULL(p.world);
  if (!any)
    for (auto& [id, e] : sc.entities())
      if (e->get<Body2D>() || e->get<Collider2D>() || (e->get<Tilemap>() && e->get<Tilemap>()->collision)) {
        any = true;
        break;
      }
  if (!any) return;
  if (B2_IS_NULL(p.world) || p.gen != physics().generation()) {
    createWorld(sc);
    p.gen = physics().generation();
  }
  vec2 g = sceneGravity(sc);
  b2World_SetGravity(p.world, b2Vec2{g.x, g.y});

  // bodies gone or changed
  for (u32 h = 1; h <= p.bodies.size(); h++) {
    BodySlot& s = p.bodies[h - 1];
    if (!s.live) continue;
    Entity* e = sc.get(s.entity);
    bool ok = e && e->enabled;
    if (ok && !s.implicit) ok = e->get<Body2D>() == s.owner && e->get<Body2D>()->handle == h;
    if (ok && s.implicit) ok = e->get<Collider2D>() == s.owner && !bodyOwner(sc, e) && e->get<Collider2D>()->handle;
    if (!ok) {
      if (e && !s.implicit)
        if (Body2D* b = e->get<Body2D>(); b && b->handle == h) b->handle = 0;
      freeSlot(h);
    }
  }
  // new bodies, implicit static bodies, late colliders
  for (auto& [id, e] : sc.entities()) {
    if (!e->enabled) continue;
    if (Body2D* b = e->get<Body2D>(); b && !slotOf(b->handle)) createBody(sc, e.get(), b, false);
    if (Collider2D* c = e->get<Collider2D>(); c && !c->handle) {
      u32 o = bodyOwner(sc, e.get());
      if (!o) {
        if (!p.implicitOf.count(id)) createBody(sc, e.get(), c, true);
      } else if (BodySlot* s = slotOf(sc.get(o)->get<Body2D>()->handle)) {
        addShape(sc, *s, sc.get(o), e.get(), *c);
        b2Body_UpdateMassFromShapes(s->id);
      }
    }
  }
  syncTilemaps(sc);
  // joints
  for (auto& js : p.joints)
    if (B2_IS_NON_NULL(js.id) && !b2Joint_IsValid(js.id)) {   // a body it held was rebuilt
      if (Entity* e = sc.get(js.entity))
        if (Joint2D* j = e->get<Joint2D>(); j == js.comp && !j->broken) j->handle = 0;
      js.id = b2_nullJointId;
    }
  for (auto& [id, e] : sc.entities())
    if (Joint2D* j = e->get<Joint2D>(); j && e->enabled && !j->broken && (!j->handle || j->handle > p.joints.size() || B2_IS_NULL(p.joints[j->handle - 1].id)))
      createJoint(sc, e.get(), *j);

  // steps due this frame
  double step = en.paused ? 0.0 : dt;
  p.accum += step;
  int n = 0;
  while (p.accum >= STEP && n < 4) p.accum -= STEP, n++;
  if (p.accum > STEP) p.accum = STEP * 0.999;   // far behind: drop time rather than spiral
  p.stepsThisFrame = n;
  // entities moved by code or the editor since physics last wrote them
  for (auto& s : p.bodies) {
    if (!s.live) continue;
    Entity* e = sc.get(s.entity);
    WorldXf xf = sc.world(e);
    double a = angleOf(xf.rot);
    if (s.hasWritten && glm::distance(xf.pos, s.written) < 1e-7 && std::abs(a - s.writtenA) < 1e-7) continue;
    b2WorldTransform t{pos2(dvec2(xf.pos)), b2MakeRot((float)a)};
    if (s.type == Body2DType::Kinematic && n > 0) b2Body_SetTargetTransform(s.id, t, (float)(n * STEP), true);
    else {
      b2Body_SetTransform(s.id, t.p, t.q);
      s.prevP = s.curP = dvec2(xf.pos);
      s.prevA = s.curA = a;
    }
    s.written = xf.pos;
    s.writtenA = a;
    s.hasWritten = true;
  }
  std::vector<ContactEvent> events;
  double t0 = nowSeconds();
  for (int i = 0; i < n; i++) {
    for (auto& s : p.bodies)
      if (s.live && s.type != Body2DType::Static) s.prevP = s.curP, s.prevA = s.curA;
    b2World_Step(p.world, (float)STEP, SUBSTEPS);
    for (auto& s : p.bodies)
      if (s.live && s.type != Body2DType::Static) {
        b2Pos bp = b2Body_GetPosition(s.id);
        s.curP = dv(bp);
        s.curA = b2Rot_GetAngle(b2Body_GetRotation(s.id));
      }
    collectEvents(sc, events);
    p.stats.steps++;
  }
  if (n) p.stats.stepMs = (nowSeconds() - t0) * 1000 / n;
  // poses back to entities, between the last two steps
  double alpha = std::clamp(p.accum / STEP, 0.0, 1.0);
  for (auto& s : p.bodies) {
    if (!s.live || s.type == Body2DType::Static) continue;
    Entity* e = sc.get(s.entity);
    if (!e) continue;
    double da = s.curA - s.prevA;
    if (da > PI) da -= TAU;
    if (da < -PI) da += TAU;
    writeEntity(sc, e, glm::mix(s.prevP, s.curP, alpha), s.prevA + da * alpha, s);
  }
  // events to behaviours
  for (auto& ev : events) {
    p.recent.push_back({sc.time, ev});
    if (p.recent.size() > 256) p.recent.pop_front();
  }
  for (auto& ev : events) {
    deliver2D(sc, ev.userA, ev, false);
    if (ev.userB != ev.userA) deliver2D(sc, ev.userB, ev, true);
  }
  // stats, debug
  int bodies = 0, shapes = 0, tb = 0, ts = 0;
  for (auto& s : p.bodies)
    if (s.live) bodies++, shapes += s.shapes;
  for (auto& [id, tp] : p.tilemaps)
    for (auto& [k, c] : tp.chunks)
      if (B2_IS_NON_NULL(c.id)) tb++, ts += c.shapes;
  p.stats.bodies = bodies;
  p.stats.shapes = shapes;
  p.stats.tileBodies = tb;
  p.stats.tileShapes = ts;
  p.stats.awake = b2World_GetAwakeBodyCount(p.world);
  b2Counters cn = b2World_GetCounters(p.world);
  p.stats.contacts = cn.contactCount;
  p.stats.joints = cn.jointCount;
  if (p.debug) {
    const Camera& cam = en.mode == Mode::Editor && !en.players.empty() && en.playing() ? en.players[0].cam : (en.players.empty() ? en.editorCam : en.players[0].cam);
    debugDrawWorld(cam);
  }
}

// ---- behaviours -----------------------------------------------------------------------------------------------------
float approach(float v, float target, float d) { return v < target ? std::min(v + d, target) : std::max(v - d, target); }

void ensureBody(Scene& sc, Entity& e) {
  if (!e.get<Body2D>()) {
    Body2D* b = sc.add<Body2D>(&e);
    b->type = Body2DType::Dynamic;
    b->fixedRotation = true;
    b->canSleep = false;
  }
  if (!e.get<Collider2D>()) {
    Collider2D* c = sc.add<Collider2D>(&e);
    c->shape = Shape2D::Capsule;
    c->size = vec3(0.35f, 0.3f, 0);
    c->offset = vec3(0, 0.66f, 0);
    c->friction = 0;
  }
}

// "Platformer2D": run, jump (coyote time, buffering, variable height, optional air jumps), gamepad, flip + clips
void platformerUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size()) return;
  LocalPlayer& lp = en.players[local];
  lp.entity = e.id;
  ensureBody(sc, e);
  if (!physics2d::active() || dt <= 0) return;
  P2D& p = P();
  PlatState& st = p.plat[e.id];
  float speed = s.props.value("speed", 7.0f), runMul = s.props.value("runMultiplier", 1.5f);
  float accel = s.props.value("accel", 70.0f), airAccel = s.props.value("airAccel", 40.0f), decel = s.props.value("decel", 60.0f);
  float jumpSpeed = s.props.value("jumpSpeed", 13.0f), jumpCut = s.props.value("jumpCut", 0.45f);
  float coyote = s.props.value("coyoteTime", 0.1f), buffer = s.props.value("jumpBuffer", 0.12f);
  float fallGravity = s.props.value("fallGravity", 1.7f), maxFall = s.props.value("maxFall", 24.0f);
  int airJumps = s.props.value("airJumps", 0);
  // input
  float move = 0;
  bool jumpPressed = false, jumpHeld = false, run = false;
  Actions& A = actions();
  if (!en.paused) {   // keyboard/mouse only when they belong to the game (gameInput), gamepads always
    bool kbm = en.gameInput;
    move = A.axis("move_left", "move_right", en.input, lp.pad, kbm);
    jumpPressed = A.pressed("jump", en.input, lp.pad, kbm);
    jumpHeld = A.down("jump", en.input, lp.pad, kbm);
    run = A.down("run", en.input, lp.pad, kbm);
  }
  vec2 gn;
  bool ground = physics2d::grounded(e.id, 0.08f, &gn);
  vec2 v = physics2d::velocity(e.id);
  if (ground && v.y <= 0.05f) st.jumping = false, st.airJumps = airJumps;
  st.coyote = ground ? coyote : st.coyote - (float)dt;
  st.buffer = jumpPressed ? buffer : st.buffer - (float)dt;
  float target = move * speed * (run ? runMul : 1.0f);
  float a = std::abs(move) > 0.01f ? (ground ? accel : airAccel) : (ground ? decel : airAccel * 0.5f);
  v.x = approach(v.x, target, a * (float)dt);
  if (st.buffer > 0 && (st.coyote > 0 || st.airJumps > 0)) {
    if (st.coyote <= 0) st.airJumps--;
    v.y = jumpSpeed;
    st.buffer = 0;
    st.coyote = 0;
    st.jumping = true;
    s.props["jumps"] = s.props.value("jumps", 0) + 1;
  }
  if (st.jumping && !jumpHeld && v.y > 0) {   // let go early: a lower jump
    v.y *= jumpCut;
    st.jumping = false;
  }
  vec2 g = physics2d::gravity();
  if (v.y < 0) v.y += g.y * (fallGravity - 1.0f) * (float)dt;   // fall faster than rising: snappier arcs
  v.y = std::max(v.y, -maxFall);
  physics2d::setVelocity(e.id, v);
  s.props["grounded"] = ground;
  // look: face the way it moves, pick a clip
  if (Sprite* sp = e.get<Sprite>()) {
    if (move > 0.1f) sp->flipX = false;
    if (move < -0.1f) sp->flipX = true;
  }
  if (SpriteAnimator* an = e.get<SpriteAnimator>()) {
    std::string clip = ground ? (std::abs(v.x) > 0.6f ? s.props.value("runClip", "run") : s.props.value("idleClip", "idle"))
                              : (v.y > 0 ? s.props.value("jumpClip", "jump") : s.props.value("fallClip", "fall"));
    an->play(clip);
    an->speed = ground && std::abs(v.x) > 0.6f ? std::clamp(std::abs(v.x) / speed, 0.6f, 1.6f) : 1.0f;
  }
}

// contacts: remember the last landing (speed, what it landed on) for game code (sounds, fall damage)
void platformerContact(Scene& sc, Entity& e, Script& s, const ContactEvent& ev) {
  if (ev.kind != ContactKind::Hit && ev.kind != ContactKind::Begin) return;
  if (ev.normal.y > -0.5f) return;   // normal points from self to the other: the other is below
  if (ev.kind == ContactKind::Hit) s.props["lastLandingSpeed"] = ev.speed;
  Entity* o = sc.get((u32)ev.userB);
  s.props["lastGround"] = o ? o->name : std::string();
  s.props["landings"] = s.props.value("landings", 0) + (ev.kind == ContactKind::Begin ? 1 : 0);
}

// the local player's aim point in the world (virtual cursor in its view; ortho cameras)
bool cursorWorld(int local, dvec2& out) {
  Engine& en = engine();
  P2D& p = P();
  if (local < 0 || local >= 4 || local >= (int)en.players.size() || !p.cursorSet[local]) return false;
  const Camera& cam = en.players[local].cam;
  ivec4 r = p.viewRect[local];
  if (r.z <= 0 || r.w <= 0 || !cam.ortho) return false;
  vec2 uv = (p.cursor[local] - vec2(r.x, r.y)) / vec2(r.z, r.w);
  double h = cam.orthoHeight, w = h * r.z / (double)r.w;
  out = dvec2(cam.pos.x + (uv.x - 0.5) * w, cam.pos.y - (uv.y - 0.5) * h);
  return true;
}

Tilemap* digTarget(Scene& sc, const Script& s) {
  if (int id = s.props.value("tilemap", 0))
    if (Entity* e = sc.get((u32)id)) return e->get<Tilemap>();
  Tilemap* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (Tilemap* t = e->get<Tilemap>(); t && t->collision && e->enabled && (!best || id < best->entity->id)) best = t;
  return best;
}

// "TileDigger2D": dig ("use") and place ("alt_use") tiles at the aim point within reach
void diggerUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size() || dt <= 0) return;
  LocalPlayer& lp = en.players[local];
  Tilemap* tm = digTarget(sc, s);
  if (!tm) return;
  dvec3 from = sc.world(&e).pos;
  dvec2 aim;
  if (!cursorWorld(local, aim)) aim = dvec2(from) + dvec2(1.5, 0);
  ivec2 cell = tm->cellAt(sc, dvec3(aim, 0));
  dvec3 cc = tm->cellCenter(sc, cell);
  double reach = s.props.value("reach", 5.0);
  bool inReach = glm::distance(dvec2(cc), dvec2(from)) <= reach;
  rect2D(cc, vec2(tm->cellSize * 0.5f), 0, inReach ? vec4(1, 1, 1, 0.85f) : vec4(1, 0.3f, 0.2f, 0.6f));
  bool canAct = !en.paused;
  Actions& A = actions();
  bool dig = canAct && A.down("use", en.input, lp.pad, en.gameInput), place = canAct && A.down("alt_use", en.input, lp.pad, en.gameInput);
  PlatState& st = P().plat[e.id];
  st.digT -= dt;
  if (!inReach || (!dig && !place) || st.digT > 0) return;
  st.digT = 1.0 / std::max(1.0, s.props.value("rate", 8.0));
  u16 cur = tm->get(cell.x, cell.y);
  if (dig && cur) {
    tm->set(cell.x, cell.y, 0);
    s.props["tile"] = cur;   // what it places next: the last thing it dug
    s.props["dug"] = s.props.value("dug", 0) + 1;
  } else if (place && !cur) {
    u16 id = (u16)s.props.value("tile", 1);
    std::vector<u32> hits;   // never place a tile inside a body
    double h = tm->cellSize * 0.45;
    physics2d::overlapBox(dvec2(cc), vec2((float)h), hits);
    for (u32 hit : hits)
      if (hit != tm->entity->id) return;
    tm->set(cell.x, cell.y, id);
    s.props["placed"] = s.props.value("placed", 0) + 1;
  }
}

// the HUD hook: keeps each local player's virtual cursor (mouse, or the right stick) and draws it
void cursorHud(LocalPlayer& lp, ivec4 r) {
  Engine& en = engine();
  P2D& p = P();
  int i = lp.index;
  if (i < 0 || i >= 4 || !en.playing()) return;
  bool wants = false;
  for (auto& [id, e] : en.scene.entities())
    if (Script* s = e->get<Script>(); s && s->behaviour == "TileDigger2D" && s->props.value("local", 0) == i) wants = true;
  if (!wants) return;
  p.viewRect[i] = r;
  if (!p.cursorSet[i]) p.cursor[i] = vec2(r.x + r.z * 0.5f, r.y + r.w * 0.5f), p.cursorSet[i] = true;
  static vec2 lastMouse[4] = {};
  if (lp.pad >= 0 && lp.pad < (int)en.input.pads.size()) p.cursor[i] += en.input.pads[lp.pad].stick(1) * 700.0f * (float)en.dt;
  else if (en.input.relativeMouse()) p.cursor[i] += en.input.mouseDelta;
  else if (en.input.mousePos != lastMouse[i]) p.cursor[i] = en.input.mousePos;   // (a still mouse leaves an aim set by code alone)
  lastMouse[i] = en.input.mousePos;
  p.cursor[i] = glm::clamp(p.cursor[i], vec2(r.x, r.y), vec2(r.x + r.z - 1, r.y + r.w - 1));
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImVec2 c(p.cursor[i].x, p.cursor[i].y);
  dl->AddCircle(c, 7, IM_COL32(255, 255, 255, 220), 16, 2);
  dl->AddLine(ImVec2(c.x - 11, c.y), ImVec2(c.x - 4, c.y), IM_COL32(255, 255, 255, 220), 2);
  dl->AddLine(ImVec2(c.x + 4, c.y), ImVec2(c.x + 11, c.y), IM_COL32(255, 255, 255, 220), 2);
}

json fail(const std::string& m) { return json{{"error", m}}; }

}  // namespace

// ---- component hooks ------------------------------------------------------------------------------------------------
void Body2D::onRemove(Scene&) {
  if (handle) freeSlot(handle);
  handle = 0;
}
void Body2D::onEdited(Scene& s, const Field&) { onRemove(s); }   // playing: re-made with the new settings next frame
void Collider2D::onRemove(Scene& s) {
  if (!handle || !entity) return;
  handle = 0;
  // rebuild the body that carried it
  P2D& p = P();
  if (u32 o = bodyOwner(s, entity)) {
    if (Body2D* b = s.get(o)->get<Body2D>()) b->onRemove(s);
  } else if (auto it = p.implicitOf.find(entity->id); it != p.implicitOf.end()) freeSlot(it->second);
}
void Collider2D::onEdited(Scene& s, const Field& f) {
  if (f.name == "shape" && shape == Shape2D::Polygon && points.size() < 3) {   // start from the box it was
    float hx = std::max(size.x, 0.05f), hy = std::max(size.y, 0.05f);
    points = {vec2(-hx, -hy), vec2(hx, -hy), vec2(hx, hy), vec2(-hx, hy)};
  }
  onRemove(s);
}
void Joint2D::onRemove(Scene&) {
  P2D& p = P();
  if (handle && handle <= p.joints.size()) {
    JointSlot& js = p.joints[handle - 1];
    if (B2_IS_NON_NULL(js.id) && b2Joint_IsValid(js.id)) b2DestroyJoint(js.id);
    js.id = b2_nullJointId;
  }
  handle = 0;
}
void Joint2D::onEdited(Scene& s, const Field&) {
  onRemove(s);
  broken = false;
}

// ---- API ------------------------------------------------------------------------------------------------------------
namespace physics2d {
static BodySlot* bodyFor(u32 entity) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  Body2D* b = e ? e->get<Body2D>() : nullptr;
  return b ? slotOf(b->handle) : nullptr;
}
bool active() { return B2_IS_NON_NULL(P().world); }
const Physics2DStats& stats() { return P().stats; }
void debugDraw(bool on) { P().debug = on; }
bool debugDrawing() { return P().debug; }
vec2 gravity() { return active() ? vec2(b2World_GetGravity(P().world).x, b2World_GetGravity(P().world).y) : sceneGravity(engine().scene); }
vec2 velocity(u32 entity) {
  BodySlot* s = bodyFor(entity);
  if (!s) return vec2(0);
  b2Vec2 v = b2Body_GetLinearVelocity(s->id);
  return vec2(v.x, v.y);
}
void setVelocity(u32 entity, vec2 v) {
  if (BodySlot* s = bodyFor(entity)) b2Body_SetLinearVelocity(s->id, b2Vec2{v.x, v.y});
}
void addImpulse(u32 entity, vec2 i) {
  if (BodySlot* s = bodyFor(entity)) b2Body_ApplyLinearImpulseToCenter(s->id, b2Vec2{i.x, i.y}, true);
}
void addForce(u32 entity, vec2 f) {
  if (BodySlot* s = bodyFor(entity)) b2Body_ApplyForceToCenter(s->id, b2Vec2{f.x, f.y}, true);
}
float mass(u32 entity) {
  BodySlot* s = bodyFor(entity);
  return s ? b2Body_GetMass(s->id) : 0.0f;
}
bool teleport(u32 entity, dvec2 pos, double angle) {
  BodySlot* s = bodyFor(entity);
  if (!s) return false;
  b2Body_SetTransform(s->id, pos2(pos), b2MakeRot((float)angle));
  s->prevP = s->curP = pos;
  s->prevA = s->curA = angle;
  if (Entity* e = engine().scene.get(entity)) writeEntity(engine().scene, e, pos, angle, *s);
  return true;
}

struct RayCtx {
  b2BodyId ignore;
  bool ignoreSet;
  RayHit2D hit;
  bool any = false;
};
static float rayCb(b2ShapeId sh, b2Pos point, b2Vec2 normal, float fraction, void* ctx) {
  RayCtx& c = *(RayCtx*)ctx;
  if (b2Shape_IsSensor(sh)) return -1;
  if (c.ignoreSet && B2_ID_EQUALS(b2Shape_GetBody(sh), c.ignore)) return -1;
  c.any = true;
  c.hit.entity = fromUser(b2Shape_GetUserData(sh));
  c.hit.point = dvec2(point.x, point.y);
  c.hit.normal = vec2(normal.x, normal.y);
  c.hit.fraction = fraction;
  return fraction;
}
bool raycast(dvec2 o, vec2 dir, float maxDist, RayHit2D& hit, u32 mask, u32 ignoreEntity) {
  if (!active() || glm::length(dir) < 1e-9f) return false;
  RayCtx c;
  c.ignoreSet = false;
  if (ignoreEntity)
    if (BodySlot* s = bodyFor(ignoreEntity)) c.ignore = s->id, c.ignoreSet = true;
  vec2 d = glm::normalize(dir) * maxDist;
  b2QueryFilter f = b2DefaultQueryFilter();
  f.maskBits = mask == ~0u ? ~0ULL : (u64)mask;
  b2World_CastRay(P().world, pos2(o), b2Vec2{d.x, d.y}, f, rayCb, &c);
  if (c.any) {
    hit = c.hit;
    hit.fraction *= maxDist;   // distance
  }
  return c.any;
}
struct OverlapCtx {
  std::vector<u32>* out;
};
static bool overlapCb(b2ShapeId sh, void* ctx) {
  auto& o = *((OverlapCtx*)ctx)->out;
  if (!b2Shape_IsValid(sh) || b2Shape_IsSensor(sh)) return true;
  u32 e = fromUser(b2Shape_GetUserData(sh));
  if (std::find(o.begin(), o.end(), e) == o.end()) o.push_back(e);
  return true;
}
int overlapBox(dvec2 c, vec2 h, std::vector<u32>& out, u32 mask) {
  out.clear();
  if (!active()) return 0;
  b2QueryFilter f = b2DefaultQueryFilter();
  f.maskBits = mask == ~0u ? ~0ULL : (u64)mask;
  b2Polygon box = b2MakeBox(h.x, h.y);
  b2ShapeProxy proxy = b2MakeProxy(box.vertices, box.count, 0.0f);
  OverlapCtx ctx{&out};
  b2World_OverlapShape(P().world, pos2(c), &proxy, f, overlapCb, &ctx);
  return (int)out.size();
}
bool grounded(u32 entity, float probe, vec2* normal, u32* groundEntity) {
  BodySlot* s = bodyFor(entity);
  if (!s || !active()) return false;
  b2AABB bb = b2Body_ComputeBounds(s->id);
  if (bb.upperBound.x < bb.lowerBound.x) return false;
  float inset = std::min(0.06f, (bb.upperBound.x - bb.lowerBound.x) * 0.25f);
  float xs[3] = {bb.lowerBound.x + inset, (bb.lowerBound.x + bb.upperBound.x) * 0.5f, bb.upperBound.x - inset};
  for (float x : xs) {
    RayHit2D h;
    if (raycast(dvec2(x, bb.lowerBound.y + 0.05), vec2(0, -1), probe + 0.05f, h, ~0u, entity) && h.normal.y > 0.5f) {
      if (normal) *normal = h.normal;
      if (groundEntity) *groundEntity = h.entity;
      return true;
    }
  }
  return false;
}
}  // namespace physics2d

void registerTwoDPhysics() {
  engine().addUpdateHook(update2D);
  engine().addShutdownHook([] { destroyWorld(); });
  engine().addHud(cursorHud);
  registerBehaviour({"Platformer2D",
                     "Built-in 2D player: run (A/D, stick; Shift runs), jump (Space / pad A) with coyote time, buffering and variable height. "
                     "Adds Body2D + capsule Collider2D if missing; flips the Sprite, plays SpriteAnimator clips idle/run/jump/fall. Props: speed, "
                     "jumpSpeed, accel, airAccel, coyoteTime, jumpBuffer, jumpCut, fallGravity, maxFall, airJumps, runMultiplier, local.",
                     nullptr, nullptr, platformerUpdate, platformerContact});
  registerBehaviour({"TileDigger2D",
                     "Built-in tile tool: aim with the mouse (or the right stick), dig with use (left mouse / RT), place with alt_use (right "
                     "mouse / LT) within reach. Props: reach (m), tile (id to place; the last dug), rate (/s), tilemap (entity; 0 = first "
                     "colliding one), local.",
                     nullptr, nullptr, diggerUpdate});
  registerCommand("shape2d.points", "shape2d.points <entity> [[x,y],...] [occluder]: a polygon outline (entity space) for its Collider2D "
                                    "(shape becomes Polygon) or its LightOccluder2D (own points); no list: the current points and convex parts",
                  [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    if (!e) return json{{"error", "shape2d.points <entity> [[x,y],...] [occluder]"}};
    bool occ = a.size() > 3 ? a[3] == "occluder" : (a.size() > 2 && a[2] == "occluder");
    Collider2D* c = e->get<Collider2D>();
    LightOccluder2D* o = e->get<LightOccluder2D>();
    if (occ ? !o : !c) return json{{"error", std::string("no ") + (occ ? "LightOccluder2D" : "Collider2D") + " on " + e->name}};
    std::vector<vec2>& pts = occ ? o->points : c->points;
    if (a.size() > 2 && a[2] != "occluder") {
      json j = json::parse(a[2], nullptr, false);
      if (!j.is_array()) return json{{"error", "points: a JSON list [[x,y],...]"}};
      editorPushUndo("polygon points");
      pts.clear();
      for (auto& p : j)
        if (p.is_array() && p.size() >= 2) pts.push_back(vec2(p[0].get<float>(), p[1].get<float>()));
      if (occ) o->useCollider = false;
      else {
        c->shape = Shape2D::Polygon;
        c->onRemove(sc);
      }
    }
    json out = json::array(), parts = json::array();
    for (auto& p : pts) out.push_back({p.x, p.y});
    for (auto& part : convexParts(pts)) {
      json q = json::array();
      for (auto& p : part) q.push_back({p.x, p.y});
      parts.push_back(q);
    }
    return json{{"points", out}, {"simple", polygonSimple(pts)}, {"convexParts", parts}};
  });
  registerCommand("physics2d.debug", "physics2d.debug [on|off]: draw 2D shapes and joints", [](auto& a) {
    physics2d::debugDraw(a.size() > 1 ? (a[1] == "on" || a[1] == "1") : !physics2d::debugDrawing());
    return json(physics2d::debugDrawing());
  });
  registerCommand("physics2d.ray", "physics2d.ray x y dx dy [max]: first 2D hit (while playing)", [](auto& a) {
    if (a.size() < 5) return fail("physics2d.ray x y dx dy [max]");
    RayHit2D h;
    if (!physics2d::raycast(dvec2(std::stod(a[1]), std::stod(a[2])), vec2(std::stof(a[3]), std::stof(a[4])), a.size() > 5 ? std::stof(a[5]) : 100.0f, h))
      return json{{"hit", false}};
    Entity* e = engine().scene.get(h.entity);
    return json{{"hit", true}, {"entity", h.entity}, {"name", e ? e->name : ""}, {"point", {h.point.x, h.point.y}}, {"normal", {h.normal.x, h.normal.y}}, {"distance", h.fraction}};
  });
  registerCommand("physics2d.events", "physics2d.events [n]: the latest 2D contact events", [](auto& a) {
    size_t n = a.size() > 1 ? std::stoul(a[1]) : 20;
    json r = json::array();
    auto& q = P().recent;
    Scene& sc = engine().scene;
    auto name = [&](u64 u) { Entity* x = sc.get((u32)u); return x ? x->name : std::string("-"); };
    for (size_t i = q.size() > n ? q.size() - n : 0; i < q.size(); i++) {
      auto& [t, e] = q[i];
      r.push_back({{"t", t}, {"kind", contactKindName(e.kind)}, {"a", name(e.userA)}, {"b", name(e.userB)}, {"speed", e.speed}});
    }
    return r;
  });
  registerCommand("physics2d.body", "physics2d.body <entity>: velocity, mass, grounded", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    if (!e) return fail("physics2d.body <entity>");
    vec2 v = physics2d::velocity(e->id);
    WorldXf xf = sc.world(e);
    return json{{"pos", {xf.pos.x, xf.pos.y}}, {"vel", {v.x, v.y}}, {"mass", physics2d::mass(e->id)}, {"grounded", physics2d::grounded(e->id, 0.08f)}};
  });
  registerCommand("physics2d.impulse", "physics2d.impulse <entity> ix iy: push a 2D body (N s)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 3 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    if (!e) return fail("physics2d.impulse <entity> ix iy");
    physics2d::addImpulse(e->id, vec2(std::stof(a[2]), std::stof(a[3])));
    return json("ok");
  });
  registerCommand("player2d.aim", "player2d.aim x y [player]: put a player's tile cursor on a world point (tests)", [](auto& a) {
    if (a.size() < 3) return fail("player2d.aim x y [player]");
    int i = a.size() > 3 ? std::stoi(a[3]) : 0;
    Engine& en = engine();
    P2D& p = P();
    if (i < 0 || i >= 4 || i >= (int)en.players.size()) return fail("no such player");
    const Camera& cam = en.players[i].cam;
    ivec4 r = p.viewRect[i];
    if (r.z <= 0 || !cam.ortho) return fail("the player has no 2D view yet");
    double h = cam.orthoHeight, w = h * r.z / (double)r.w;
    vec2 uv((float)((std::stod(a[1]) - cam.pos.x) / w + 0.5), (float)(0.5 - (std::stod(a[2]) - cam.pos.y) / h));
    p.cursor[i] = vec2(r.x, r.y) + uv * vec2(r.z, r.w);
    p.cursorSet[i] = true;
    return json{{"cursor", {p.cursor[i].x, p.cursor[i].y}}};
  });
}

}  // namespace kosmos
