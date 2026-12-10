// anim_bones.cpp: (polishD, combat) bones in the world for gameplay: where each bone is (hit tests, blades, sockets),
// its flesh as a capsule (from the skin's per-joint bounds, like the ragdoll's parts), the bone a point is on, and
// hidden subtrees (a severed limb: its vertices shrink into the joint, whatever drives the pose, ragdolls included).
// See anim.h "bones for gameplay".
#include "anim.h"
#include "anim_internal.h"
#include "app.h"
#include "graphics.h"

#include <mutex>

namespace kosmos {

namespace {
struct Hidden {
  std::vector<int> roots;
  bool invert = false;   // show only the roots' subtrees
};
std::mutex g_hideMu;
std::unordered_map<u32, Hidden> g_hidden;

Animator* animOf(Entity* e) { return e ? e->get<Animator>() : nullptr; }
bool ready(Entity* e, Animator*& an, const Model*& m) {
  an = animOf(e);
  if (!an || !an->valid || !an->model || an->nodes.empty()) return false;
  m = an->model;
  return an->nodes.size() == m->nodes.size();
}
dvec3 toWorld(Scene& sc, Entity& e, vec3 model) {
  WorldXf w = sc.world(&e);
  return w.pos + w.rot * dvec3(model * e.scale);
}
}  // namespace

int animBoneNode(u32 entity, const std::string& name) {
  Entity* e = engine().scene.get(entity);
  Animator* an;
  const Model* m;
  if (!ready(e, an, m) || name.empty()) return -1;
  for (int i = 0; i < (int)m->nodes.size(); i++)
    if (m->nodes[i].name == name) return i;
  std::string l = lowerStr(name);
  for (int i = 0; i < (int)m->nodes.size(); i++)
    if (lowerStr(m->nodes[i].name).find(l) != std::string::npos) return i;
  return -1;
}
std::string animBoneName(u32 entity, int node) {
  Entity* e = engine().scene.get(entity);
  Animator* an;
  const Model* m;
  if (!ready(e, an, m) || node < 0 || node >= (int)m->nodes.size()) return "";
  return m->nodes[node].name;
}
int animBoneParent(u32 entity, int node) {
  Entity* e = engine().scene.get(entity);
  Animator* an;
  const Model* m;
  if (!ready(e, an, m) || node < 0 || node >= (int)m->nodes.size()) return -1;
  return m->nodes[node].parent;
}
bool animBoneWorld(u32 entity, int node, dvec3& pos, dquat* rot) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  Animator* an;
  const Model* m;
  if (!ready(e, an, m) || node < 0 || node >= (int)an->nodes.size()) return false;
  const mat4& G = an->nodes[(size_t)node];
  pos = toWorld(sc, *e, vec3(G[3]));
  if (rot) *rot = sc.world(e).rot * dquat(glm::normalize(glm::quat_cast(mat3(glm::normalize(vec3(G[0])), glm::normalize(vec3(G[1])), glm::normalize(vec3(G[2]))))));
  return true;
}
int animBoneCapsules(u32 entity, std::vector<AnimBoneCapsule>& out) {
  out.clear();
  Scene& sc = engine().scene;
  Entity* e = sc.get(entity);
  Animator* an;
  const Model* m;
  if (!ready(e, an, m) || m->skins.empty()) return 0;
  const Skin& skin = m->skins[0];
  if (skin.boundsCount.size() != skin.joints.size()) return 0;
  float es = std::max(std::abs(e->scale.x), std::max(std::abs(e->scale.y), std::abs(e->scale.z)));
  for (size_t j = 0; j < skin.joints.size(); j++) {
    int nd = skin.joints[j];
    if (nd < 0 || nd >= (int)an->nodes.size() || skin.boundsCount[j] <= 0) continue;
    vec3 lo = skin.boundsMin[j], hi = skin.boundsMax[j], c = (lo + hi) * 0.5f, ex = hi - lo;
    int ax = ex.x >= ex.y && ex.x >= ex.z ? 0 : (ex.y >= ex.z ? 1 : 2);
    float r = std::min((ex[(ax + 1) % 3] + ex[(ax + 2) % 3]) * 0.25f, ex[ax] * 0.5f);
    vec3 a = c, b = c;
    a[ax] = lo[ax] + r, b[ax] = hi[ax] - r;
    const mat4& G = an->nodes[(size_t)nd];
    float gs = glm::length(vec3(G[0]));   // the joint's own scale
    AnimBoneCapsule cap;
    cap.node = nd;
    cap.a = toWorld(sc, *e, vec3(G * vec4(a, 1)));
    cap.b = toWorld(sc, *e, vec3(G * vec4(b, 1)));
    cap.radius = std::max(r * gs * es, 1e-4f);
    out.push_back(cap);
  }
  return (int)out.size();
}
void animHideBones(u32 entity, const std::vector<int>& roots, bool invert) {
  std::lock_guard<std::mutex> lk(g_hideMu);
  if (roots.empty()) g_hidden.erase(entity);
  else g_hidden[entity] = Hidden{roots, invert};
}
std::vector<int> animHiddenBones(u32 entity, bool* invert) {
  std::lock_guard<std::mutex> lk(g_hideMu);
  auto it = g_hidden.find(entity);
  if (invert) *invert = it != g_hidden.end() && it->second.invert;
  return it == g_hidden.end() ? std::vector<int>{} : it->second.roots;
}
void animForgetHidden() {
  std::lock_guard<std::mutex> lk(g_hideMu);
  g_hidden.clear();
}
// animLate (anim_ik.cpp): the joint matrices with the hidden subtrees shrunk into their root joint
bool animHiddenJoints(u32 entity, const AnimSkeleton& sk, const Model& m, const std::vector<mat4>& globals, std::vector<mat4>& joints) {
  Hidden h;
  {
    std::lock_guard<std::mutex> lk(g_hideMu);
    auto it = g_hidden.find(entity);
    if (it == g_hidden.end()) return false;
    h = it->second;
  }
  if (globals.size() != (size_t)sk.n) return false;
  std::vector<mat4> g = globals;
  auto rootOf = [&](int n) {   // the hidden root above n (or n), -1 if none
    for (int r : h.roots)
      if (r >= 0 && r < sk.n && sk.isAncestor(r, n)) return r;
    return -1;
  };
  int anchor = h.roots.empty() ? -1 : h.roots[0];
  for (int n = 0; n < sk.n; n++) {
    int r = rootOf(n);
    bool hide = h.invert ? r < 0 : r >= 0;
    if (!hide) continue;
    int at = h.invert ? anchor : r;
    vec3 p = at >= 0 && at < sk.n ? vec3(globals[(size_t)at][3]) : vec3(g[(size_t)n][3]);
    mat4 c = g[(size_t)n] * glm::scale(mat4(1), vec3(1e-4f));
    c[3] = vec4(p, 1);
    g[(size_t)n] = c;
  }
  animJoints(m, g, joints);
  return true;
}

}  // namespace kosmos
