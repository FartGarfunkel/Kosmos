// anim_spring.cpp: SpringBones: secondary motion for hair, tails, ears, capes and coat tails, chains, antennas. After the
// animation and IK (anim_ik.cpp animApplyIK), each chain's bones lag behind the character's motion, swing back toward
// the animated pose, sag with gravity, blow in the environment's wind (environment.h) and stay out of colliders
// (spheres and capsules on bones, the ground plane, SpringCollider entities).
//
// Ported from Godot Engine scene/3d/spring_bone_simulator_3d.cpp (_init_joints, _process_joints) and
// spring_bone_collision_{sphere,capsule,plane}_3d.cpp (MIT, Copyright (c) 2014-present Godot Engine contributors,
// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur), whose spring logic came from the VRM spring bone (MIT,
// (c) VRM Consortium). Changes: fixed 60 Hz substeps (frame-rate independent), simulation in the character's planet frame
// (doubles: no drift on orbiting worlds), stiffness relative to each bone's length, wind from env::windAt, chains found
// by bone names, a soft tip and an extended end bone by default.
#include "anim_internal.h"
#include "environment.h"

namespace kosmos {

// ---- components -----------------------------------------------------------------------------------------------------
struct SpringRt;
struct SpringBones : Component {
  static constexpr const char* TYPE = "SpringBones";
  const char* typeName() const override { return TYPE; }
  std::string chains;          // "root [end]; root [end]": bones (by name) from a chain's root down to its end; empty =
                               // found by name (tail, hair, ear, cape, cloak, skirt, braid, ponytail, antenna, chain)
  float stiffness = 2.0f;      // 1/s: how fast a bone swings back to its animated direction (per its length)
  float stiffnessTip = 0.5f;   // x stiffness at the chain's tip (softer ends)
  float drag = 0.25f;          // 0..1: velocity lost each step (60 Hz)
  float gravity = 0.4f;        // m/s pull down (sag)
  float wind = 1.0f;           // share of the environment's wind felt
  float radius = 0.02f;        // m: joints' collision radius
  std::string colliders;       // "bone r; boneA boneB r; ...": spheres and capsules on bones (r in m)
  bool ground = true;          // don't swing through the ground plane under the entity
  float weight = 1;            // 0..1 blend with the animated pose
  float lodDistance = 80;      // m from the camera beyond which it rests
  bool debug = false;          // draw joints, tails and colliders
  std::shared_ptr<SpringRt> rt;
  void onEdited(Scene&, const Field&) override { rt.reset(); }
};

enum class SpringShape : u8 { Sphere, Capsule, Plane };
struct SpringCollider : Component {   // on any entity: spring bones near it stay out (a pole, a wall, a table)
  static constexpr const char* TYPE = "SpringCollider";
  const char* typeName() const override { return TYPE; }
  SpringShape shape = SpringShape::Sphere;
  float radius = 0.3f;         // sphere / capsule radius
  float height = 1.0f;         // capsule: full height along the entity's Y
  bool inside = false;         // keep bones inside instead (Godot's "inside")
};

namespace {
struct SJoint {
  int bone = -1, child = -1;   // child -1: an extended end (a virtual tail)
  vec3 fwd{0, 1, 0};           // bone-local direction to the tail (model units, normalized)
  float len = 0.1f;            // model units
  dvec3 tail{0}, prev{0};      // frame-local
};
struct SChain { std::vector<SJoint> j; };
struct SCol { int a = -1, b = -1; float r = 0.05f; };
}  // namespace

struct SpringRt {
  const Model* model = nullptr;
  u64 version = 0;
  std::vector<SChain> chains;
  std::vector<SCol> cols;
  u32 frame = ~0u;
  bool init = false;
  double acc = 0;
  dvec3 lastRoot{0};
  float w = 0;
};

namespace {
std::vector<std::string> wordsOf(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == ' ' || c == '\t' || c == ',') {
      if (!cur.empty()) out.push_back(cur), cur.clear();
    } else cur += c;
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}
std::vector<std::string> splitSemi(const std::string& s) {
  std::vector<std::string> out;
  size_t a = 0;
  while (a <= s.size()) {
    size_t b = s.find(';', a);
    if (b == std::string::npos) b = s.size();
    std::string part = s.substr(a, b - a);
    if (part.find_first_not_of(" \t") != std::string::npos) out.push_back(part);
    a = b + 1;
  }
  return out;
}
bool springLike(const std::string& n) {
  std::string l = lowerStr(n);
  for (const char* k : {"tail", "hair", "ear", "cape", "cloak", "skirt", "braid", "ponytail", "antenna", "chain", "tentacle", "scarf", "coat"})
    if (l.find(k) != std::string::npos) return true;
  return false;
}
int firstChild(const AnimSkeleton& sk, int b) {
  for (int i = 0; i < sk.n; i++)
    if (sk.parent[i] == b) return i;
  return -1;
}

void resolve(SpringRt& rt, const SpringBones& sb, const AnimSkeleton& sk) {
  rt = SpringRt{};
  rt.model = sk.model;
  rt.version = sk.version;
  std::vector<std::pair<int, int>> roots;   // (root, end)
  if (!sb.chains.empty()) {
    for (auto& part : splitSemi(sb.chains)) {
      auto w = wordsOf(part);
      if (w.empty()) continue;
      int r = sk.find(w[0]), e = w.size() > 1 ? sk.find(w[1]) : -1;
      if (r >= 0) roots.push_back({r, e});
    }
  } else {   // by name: the topmost bones that look like hair, tails...
    for (int b = 0; b < sk.n; b++) {
      if (!springLike(sk.model->nodes[b].name)) continue;
      int p = sk.parent[b];
      if (p >= 0 && springLike(sk.model->nodes[p].name)) continue;
      roots.push_back({b, -1});
    }
  }
  for (auto [r, e] : roots) {
    std::vector<int> bones;
    if (e >= 0 && sk.isAncestor(r, e)) {
      for (int b = e; b >= 0; b = sk.parent[b]) {
        bones.insert(bones.begin(), b);
        if (b == r) break;
      }
    } else
      for (int b = r; b >= 0 && bones.size() < 32; b = firstChild(sk, b)) bones.push_back(b);
    if (bones.empty()) continue;
    SChain ch;
    for (size_t i = 0; i < bones.size(); i++) {
      SJoint j;
      j.bone = bones[i];
      mat4 restB = sk.rest[bones[i]];
      if (i + 1 < bones.size()) {
        j.child = bones[i + 1];
        vec3 axis = vec3(glm::inverse(restB) * sk.rest[j.child][3]);   // the child's rest position in this bone's space
        if (glm::length(axis) < 1e-6f) continue;
        j.fwd = glm::normalize(axis);
        j.len = glm::length(vec3(sk.rest[j.child][3]) - vec3(restB[3]));
      } else if (i > 0) {   // the end: a virtual tail continuing the last segment (Godot's extend end bone)
        const SJoint& pj = ch.j.empty() ? j : ch.j.back();
        vec3 dirM = glm::normalize(vec3(restB[3]) - vec3(sk.rest[bones[i - 1]][3]));
        j.fwd = glm::normalize(glm::inverse(mat3(restB)) * dirM);
        j.len = pj.len * 0.7f;
        j.child = -1;
      } else continue;
      ch.j.push_back(j);
    }
    if (!ch.j.empty()) rt.chains.push_back(ch);
  }
  for (auto& part : splitSemi(sb.colliders)) {
    auto w = wordsOf(part);
    if (w.size() < 2) continue;
    SCol c;
    c.a = sk.find(w[0]);
    if (w.size() >= 3) c.b = sk.find(w[1]);
    c.r = std::stof(w.back());
    if (c.a >= 0) rt.cols.push_back(c);
  }
}

// Godot spring_bone_collision_sphere_3d.cpp _collide_sphere
dvec3 collideSphere(dvec3 o, double r, bool inside, double boneR, dvec3 p) {
  dvec3 d = p - o;
  double l = glm::length(d);
  double rr = inside ? r - boneR : boneR + r;
  double dist = inside ? rr - l : l - rr;
  if (dist > 0 || l < 1e-9) return p;
  return o + d / l * rr;
}
// spring_bone_collision_capsule_3d.cpp _collide
dvec3 collideCapsule(dvec3 a, dvec3 b, double r, bool inside, double boneR, dvec3 p) {
  dvec3 ab = b - a, q = p - a;
  double dot = glm::dot(ab, q);
  if (dot <= 0) return collideSphere(a, r, inside, boneR, p);
  double pls = glm::dot(ab, ab);
  if (pls < 1e-12) return p;
  if (pls <= dot) return collideSphere(b, r, inside, boneR, p);
  return collideSphere(a + ab * (dot / pls), r, inside, boneR, p);
}
// spring_bone_collision_plane_3d.cpp _collide
dvec3 collidePlane(dvec3 o, dvec3 n, double boneR, dvec3 p) {
  double d = glm::dot(p - o, n) - boneR;
  return d > 0 ? p : p - n * d;
}

struct WorldCol { SpringShape shape; dvec3 a, b; double r; bool inside; };
std::mutex g_colMu;
u64 g_colFrame = ~0ull;
std::vector<std::pair<u32, WorldCol>> g_cols;   // (frame entity, collider in that frame)

void worldColliders(const Scene& sc, u32 frame, std::vector<WorldCol>& out) {
  std::lock_guard<std::mutex> l(g_colMu);
  u64 f = engine().frame;
  if (g_colFrame != f) {
    g_colFrame = f;
    g_cols.clear();
    for (auto& [id, e] : sc.entities()) {
      const SpringCollider* c = e->get<SpringCollider>();
      if (!c || !e->enabled) continue;
      u32 fr = animFrameOf(sc, *e);
      WorldXf fx = fr ? sc.world(fr) : WorldXf{};
      WorldXf xf = sc.world(e.get());
      dvec3 up = glm::inverse(fx.rot) * (xf.rot * dvec3(0, 1, 0));
      dvec3 p = fx.toLocal(xf.pos);
      double s = std::max({e->scale.x, e->scale.y, e->scale.z});
      double h = std::max(0.0, c->height * 0.5 * e->scale.y - c->radius * s);
      g_cols.push_back({fr, {c->shape, p - up * h, c->shape == SpringShape::Plane ? up : p + up * h, c->radius * s, c->inside}});
    }
  }
  for (auto& [fr, c] : g_cols)
    if (fr == frame) out.push_back(c);
}

void setGlobalRotation(const AnimSkeleton& sk, Pose& p, const std::vector<mat4>& g, int node, quat R) {
  int par = sk.parent[node];
  quat pr = par >= 0 ? rotOf(g[par]) : quat(1, 0, 0, 0);
  p.r[node] = glm::normalize(glm::inverse(pr) * R);
}
}  // namespace

// after IK (anim_ik.cpp): every SpringBones chain of the entity, on the final pose
void animApplySprings(AnimInstance& in, Entity& e, const WorldXf& xf, double dt) {
  SpringBones* sb = e.get<SpringBones>();
  if (!sb || !in.sk.model) return;
  if (!sb->rt) sb->rt = std::make_shared<SpringRt>();
  SpringRt& rt = *sb->rt;
  AnimSkeleton& sk = in.sk;
  if (rt.model != sk.model || rt.version != sk.version) resolve(rt, *sb, sk);
  if (rt.chains.empty()) return;
  Scene& sc = engine().scene;
  dvec3 cam = engine().editorCam.pos;
  if ((engine().mode == Mode::Game || engine().playing()) && !engine().players.empty()) cam = engine().players[0].cam.pos;
  if (glm::distance(cam, xf.pos) > sb->lodDistance) {
    rt.init = false;
    return;
  }
  u32 fr = animFrameOf(sc, e);
  WorldXf fx = fr ? sc.world(fr) : WorldXf{};
  if (fr != rt.frame) rt.frame = fr, rt.init = false;
  // the entity in its frame; model space -> frame
  dquat er = glm::inverse(fx.rot) * xf.rot;
  dvec3 ep = fx.toLocal(xf.pos);
  vec3 s3 = e.scale;
  double sc1 = (std::abs(s3.x) + std::abs(s3.y) + std::abs(s3.z)) / 3.0;
  Pose& p = in.final;
  auto& g = in.globals;
  auto originOf = [&](int b) { return ep + er * dvec3(vec3(g[b][3]) * s3); };
  auto rotOfB = [&](int b) { return er * dquat(rotOf(g[b])); };
  // teleports and the first frame: start from the animated pose
  dvec3 root = originOf(rt.chains[0].j[0].bone);
  if (rt.init && glm::distance(root, rt.lastRoot) > 3.0) rt.init = false;
  rt.lastRoot = root;
  if (!rt.init) {
    for (auto& ch : rt.chains)
      for (auto& j : ch.j) {
        j.tail = originOf(j.bone) + rotOfB(j.bone) * dvec3(j.fwd) * (double)(j.len * sc1);
        j.prev = j.tail;
      }
    rt.init = true;
    rt.acc = 0;
  }
  // forces this frame: gravity (frame space) and the wind at each chain's middle (one sample per chain)
  dvec3 down = -animUpAt(sc, e, xf);
  down = glm::inverse(fx.rot) * down;
  env::Sampler air;
  std::vector<dvec3> winds;
  for (auto& ch : rt.chains) {
    const SJoint& mid = ch.j[ch.j.size() / 2];
    dvec3 w = air.wind(fx.toWorld(mid.tail));
    winds.push_back(glm::inverse(fx.rot) * w);
  }
  std::vector<WorldCol> wcols;
  worldColliders(sc, fr, wcols);
  dvec3 up = er * dvec3(0, 1, 0);
  // fixed 60 Hz steps (Godot steps once per frame: here the feel does not depend on the frame rate)
  const double h = 1.0 / 60.0;
  rt.acc = std::min(rt.acc + dt, h * 4);
  int steps = 0;
  while (rt.acc >= h) rt.acc -= h, steps++;
  float drag = std::clamp(sb->drag, 0.0f, 1.0f);
  for (int st = 0; st < steps; st++) {
    for (size_t ci = 0; ci < rt.chains.size(); ci++) {
      auto& ch = rt.chains[ci];
      int n = (int)ch.j.size();
      for (int k = 0; k < n; k++) {
        SJoint& j = ch.j[k];
        float t = n > 1 ? (float)k / (n - 1) : 1.0f;
        double len = j.len * sc1;
        dvec3 o = originOf(j.bone);
        dquat R = rotOfB(j.bone);
        // _process_joints: verlet + stiffness toward the animated direction + external forces
        double stiff = sb->stiffness * glm::mix(1.0f, sb->stiffnessTip, t);
        dvec3 flutter(0);
        if (sb->wind > 0) {   // a little life along the chain: each joint feels the gust a moment apart
          double ph = engine().scene.time * 7.0 + k * 1.3 + ci * 2.1;
          flutter = winds[ci] * 0.12 * std::sin(ph);
        }
        dvec3 ext = down * (double)sb->gravity + (winds[ci] + flutter) * (double)(sb->wind * 0.1f);
        dvec3 vel = (j.tail - j.prev) * (double)(1.0f - drag);
        dvec3 next = j.tail + vel + R * dvec3(j.fwd) * (len * stiff * h) + ext * h;
        // limit the bone's length
        dvec3 dv = next - o;
        double dl = glm::length(dv);
        next = dl > 1e-9 ? o + dv / dl * len : o + R * dvec3(j.fwd) * len;
        // colliders: bones, the ground, SpringCollider entities
        double br = sb->radius;
        for (const SCol& c : rt.cols) {
          dvec3 a = originOf(c.a);
          if (c.b >= 0) next = collideCapsule(a, originOf(c.b), c.r, false, br, next);
          else next = collideSphere(a, c.r, false, br, next);
          dvec3 d2 = next - o;
          next = o + d2 / std::max(1e-9, glm::length(d2)) * len;
        }
        for (const WorldCol& c : wcols) {
          if (c.shape == SpringShape::Plane) next = collidePlane(c.a, c.b, br, next);
          else if (c.shape == SpringShape::Capsule) next = collideCapsule(c.a, c.b, c.r, c.inside, br, next);
          else next = collideSphere((c.a + c.b) * 0.5, c.r, c.inside, br, next);
          dvec3 d2 = next - o;
          next = o + d2 / std::max(1e-9, glm::length(d2)) * len;
        }
        if (sb->ground) {
          next = collidePlane(ep, up, br, next);
          dvec3 d2 = next - o;
          next = o + d2 / std::max(1e-9, glm::length(d2)) * len;
        }
        j.prev = j.tail;
        j.tail = next;
        // the bone turns to point at its tail; children follow (regather)
        if (st == steps - 1) {
          dvec3 from = R * dvec3(j.fwd), to = glm::normalize(next - o);
          quat q = fromToQ(vec3(from), vec3(to));
          quat w = glm::slerp(quat(1, 0, 0, 0), q, std::clamp(sb->weight, 0.0f, 1.0f));
          quat Rm = quat(glm::inverse(er) * (dquat(w) * R));   // back to model space
          setGlobalRotation(sk, p, g, j.bone, glm::normalize(Rm));
          animGlobals(sk, p, g, sk.pos[j.bone], sk.end[sk.pos[j.bone]]);
        }
      }
    }
  }
  if (steps == 0) {   // no step this frame: keep last frame's directions
    for (auto& ch : rt.chains)
      for (auto& j : ch.j) {
        dvec3 o = originOf(j.bone);
        dquat R = rotOfB(j.bone);
        dvec3 from = R * dvec3(j.fwd), to = glm::normalize(j.tail - o);
        quat q = glm::slerp(quat(1, 0, 0, 0), fromToQ(vec3(from), vec3(to)), std::clamp(sb->weight, 0.0f, 1.0f));
        setGlobalRotation(sk, p, g, j.bone, glm::normalize(quat(glm::inverse(er) * (dquat(q) * R))));
        animGlobals(sk, p, g, sk.pos[j.bone], sk.end[sk.pos[j.bone]]);
      }
  }
  if (sb->debug) {
    for (auto& ch : rt.chains)
      for (auto& j : ch.j) {
        dvec3 o = fx.toWorld(originOf(j.bone)), t = fx.toWorld(j.tail);
        in.dbg.push_back({o, t, vec4(1, 0.8f, 0.2f, 1)});
        in.dbg.push_back({t - dvec3(0, 0.02, 0), t + dvec3(0, 0.02, 0), vec4(1, 0.3f, 0.2f, 1)});
      }
    for (const SCol& c : rt.cols) {
      dvec3 a = fx.toWorld(originOf(c.a)), b = c.b >= 0 ? fx.toWorld(originOf(c.b)) : a;
      in.dbg.push_back({a, b + dvec3(0, 0.001, 0), vec4(0.3f, 0.8f, 1, 1)});
    }
  }
}

// ---- info for tests and the inspector -----------------------------------------------------------------------------
json animSpringInfo(Entity& e) {
  SpringBones* sb = e.get<SpringBones>();
  if (!sb) return json{{"error", "no SpringBones"}};
  json chains = json::array();
  Scene& sc = engine().scene;
  if (sb->rt)
    for (auto& ch : sb->rt->chains) {
      json js = json::array();
      for (auto& j : ch.j) {
        const Model* m = sb->rt->model;
        u32 fr = sb->rt->frame;
        WorldXf fx = fr && fr != ~0u ? sc.world(fr) : WorldXf{};
        dvec3 t = fx.toWorld(j.tail);
        js.push_back({{"bone", m && j.bone < (int)m->nodes.size() ? m->nodes[j.bone].name : "?"}, {"tail", {t.x, t.y, t.z}}, {"len", j.len}});
      }
      chains.push_back(js);
    }
  return json{{"chains", chains}, {"colliders", sb->rt ? sb->rt->cols.size() : 0}};
}

void registerSprings() {
  ComponentType t{"SpringBones", "Animation",
                  "Secondary motion after the animation: hair, tails, ears, capes, coat tails, chains, antennas swing with the "
                  "character's motion, sag, blow in the wind (Weather) and stay out of colliders. Chains are found by bone name "
                  "(tail, hair, ear, cape...) or listed. Port of Godot's SpringBoneSimulator3D.",
                  {}, [] { return std::make_unique<SpringBones>(); }};
  t.fields = {KFIELD(SpringBones, chains, FieldType::String, 0, 0, "'root [end]; root [end]' bone names; empty = found by name"),
              KFIELD(SpringBones, stiffness, FieldType::Float, 0, 20, "1/s back to the animated pose"),
              KFIELD(SpringBones, stiffnessTip, FieldType::Float, 0, 2, "x stiffness at the tip"),
              KFIELD(SpringBones, drag, FieldType::Float, 0, 1, "velocity lost per step"),
              KFIELD(SpringBones, gravity, FieldType::Float, 0, 10, "m/s sag"),
              KFIELD(SpringBones, wind, FieldType::Float, 0, 5, "share of the wind felt"),
              KFIELD(SpringBones, radius, FieldType::Float, 0, 0.5f, "m joint collision radius"),
              KFIELD(SpringBones, colliders, FieldType::String, 0, 0, "'bone r; boneA boneB r': spheres and capsules (m)"),
              KFIELD(SpringBones, ground, FieldType::Bool, 0, 0, "stay above the ground plane under the entity"),
              KFIELD(SpringBones, weight, FieldType::Float, 0, 1),
              KFIELD(SpringBones, lodDistance, FieldType::Float, 1, 1000, "m from the camera"),
              KFIELD(SpringBones, debug, FieldType::Bool)};
  registerComponentType(t);
  ComponentType c{"SpringCollider", "Animation", "A sphere, capsule (along Y) or plane (its XZ) that SpringBones chains (hair, tails, capes) stay out of.",
                  {}, [] { return std::make_unique<SpringCollider>(); }};
  c.fields = {enumField(KFIELD(SpringCollider, shape, FieldType::Enum), {"Sphere", "Capsule", "Plane"}),
              KFIELD(SpringCollider, radius, FieldType::Float, 0, 10, "m"),
              KFIELD(SpringCollider, height, FieldType::Float, 0, 20, "m (capsule)"),
              KFIELD(SpringCollider, inside, FieldType::Bool, 0, 0, "keep bones inside")};
  registerComponentType(c);
  registerCommand("anim.springs", "anim.springs <entity>: its SpringBones chains (bones, tail positions) for tests", [](auto& a) {
    if (a.size() < 2) return json{{"error", "anim.springs <entity>"}};
    Scene& sc = engine().scene;
    const std::string& s = a[1];
    Entity* e = std::all_of(s.begin(), s.end(), ::isdigit) ? sc.get((u32)std::stoul(s)) : sc.find(s);
    if (!e) return json{{"error", "no entity " + s}};
    return animSpringInfo(*e);
  });
}

}  // namespace kosmos
