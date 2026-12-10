// anim_retarget.cpp: animation retargeting between skeletons, as a procedural model (assets.h providers):
//   "retarget:<target model>|<source model>[|map=src:dst,src:dst][|prefix=name]"
// is the target model (mesh, skin, materials, its own clips) with every clip of the source model carried over onto its
// skeleton. Bones pair up by name (exactly, else by a normalised name: case, separators, common rig prefixes like
// "mixamorig:", "Armature_", "Bip01", "DEF-", "b_" and index suffixes like "_01" ignored), plus an explicit map,
// (polishA) and by humanoid role for what is left: a Mixamo set (LeftUpLeg, LeftLeg, LeftArm, LeftForeArm, Spine1/2) on
// a Blender rig (thigh.L, shin.L, upper_arm.L, forearm.L, spine/chest), Unity or Unreal names, and back (humanoidRole). As a
// model path it works everywhere one does: MeshRenderer, Animator clips and graphs, prefabs, saves, the network.
// A source clip with the same name as one of the target's replaces it (unless a prefix renames the source's clips).
// Each paired bone keeps the source's turn away from its rest pose, expressed through both skeletons' parent rests, so
// skeletons whose bones point different ways still move alike; translations (hips) are scaled by the ratio of the two
// skeletons' hip heights, so feet stay on the ground for longer or shorter legs.
//
// Ported from Godot Engine scene/3d/retarget_modifier_3d.cpp (MIT, Copyright (c) 2014-present Godot Engine
// contributors; Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur): RetargetModifier3D::cache_bone_rests and
// _retarget_pose (pre_basis / post_basis and the motion scale ratio), baked here into clips instead of run per frame.
#include "anim_internal.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace kosmos {

namespace {

std::string normBone(const std::string& s0) {
  std::string s = s0;
  auto colon = s.find_last_of(':');   // "mixamorig:Hips"
  if (colon != std::string::npos) s = s.substr(colon + 1);
  std::string l = lowerStr(s);
  for (const char* pre : {"armature_", "armature.", "armature", "bip001", "bip01", "def-", "def_", "b_", "bone_", "jnt_", "j_"})
    if (l.rfind(pre, 0) == 0 && l.size() > strlen(pre)) {
      l = l.substr(strlen(pre));
      break;
    }
  // an index suffix ("spine01_02" -> "spine01"; "hip_01" -> "hip")
  size_t us = l.find_last_of("_.");
  if (us != std::string::npos && us + 1 < l.size() && std::all_of(l.begin() + us + 1, l.end(), ::isdigit)) l = l.substr(0, us);
  std::string out;
  for (char c : l)
    if (std::isalnum((unsigned char)c)) out += c;
  return out;
}

// (polishA) humanoid roles: rigs name the same bones differently (Mixamo LeftUpLeg / LeftLeg / LeftArm / LeftForeArm,
// Blender thigh.L / shin.L / upper_arm.L / forearm.L, Unity UpperLeg / LowerLeg, Unreal thigh_l / calf_l / upperarm_l,
// 3ds Max Bip01 L Thigh / Calf / UpperArm / Forearm). Each bone gets a role ("upperleg.l", "spine#1"...): a side from
// "left"/"right"/".l"/"_r"/"l_"... and a body part from the rest of its name. Spine chains of different lengths pair
// first with first and last with last (the chest). Fingers are left to the names.
std::string humanoidRole(const std::string& raw) {
  std::string s = raw;
  if (auto c = s.find_last_of(':'); c != std::string::npos) s = s.substr(c + 1);
  std::string l = lowerStr(s);
  for (const char* pre : {"def-", "def_", "org-", "mch-", "bip001 ", "bip01 ", "bip001_", "bip01_", "armature_", "armature."})
    if (l.rfind(pre, 0) == 0) l = l.substr(strlen(pre));
  // the side
  char side = 0;
  auto cut = [&](const std::string& tok, bool atStart, char sd) {
    if (side) return;
    if (atStart && l.rfind(tok, 0) == 0 && l.size() > tok.size()) side = sd, l = l.substr(tok.size());
    else if (!atStart && l.size() > tok.size() && l.compare(l.size() - tok.size(), tok.size(), tok) == 0) side = sd, l = l.substr(0, l.size() - tok.size());
  };
  for (auto [tok, sd] : {std::pair<const char*, char>{"left", 'l'}, {"right", 'r'}}) {
    size_t p = l.find(tok);
    if (p != std::string::npos && !side) side = sd, l.erase(p, strlen(tok));
  }
  for (auto [tok, sd] : {std::pair<const char*, char>{".l", 'l'}, {"_l", 'l'}, {"-l", 'l'}, {" l", 'l'}, {".r", 'r'}, {"_r", 'r'}, {"-r", 'r'}, {" r", 'r'}}) cut(tok, false, sd);
  for (auto [tok, sd] : {std::pair<const char*, char>{"l_", 'l'}, {"l.", 'l'}, {"l ", 'l'}, {"r_", 'r'}, {"r.", 'r'}, {"r ", 'r'}}) cut(tok, true, sd);
  std::string w;
  for (char c : l)
    if (std::isalnum((unsigned char)c)) w += c;
  for (const char* f : {"thumb", "index", "middle", "ring", "pinky", "little", "finger", "end", "top", "nub", "twist", "roll", "ik", "pole", "tip"})
    if (w.find(f) != std::string::npos) return "";
  auto is = [&](std::initializer_list<const char*> names) {
    for (auto n : names)
      if (w == n) return true;
    return false;
  };
  std::string sd = side ? std::string(".") + side : "";
  if (side) {
    if (is({"upleg", "upperleg", "thigh", "leg1", "legupper", "thighbone"})) return "upperleg" + sd;
    if (is({"leg", "lowerleg", "shin", "calf", "knee", "leg2", "loleg", "lowleg", "leglower"})) return "lowerleg" + sd;
    if (is({"foot", "ankle"})) return "foot" + sd;
    if (is({"toebase", "toe", "toes", "ball", "toe0"})) return "toes" + sd;
    if (is({"shoulder", "clavicle", "collar", "collarbone"})) return "shoulder" + sd;
    if (is({"arm", "upperarm", "uparm", "armupper", "arm1"})) return "upperarm" + sd;
    if (is({"forearm", "lowerarm", "elbow", "loarm", "armlower", "arm2", "lowarm"})) return "lowerarm" + sd;
    if (is({"hand", "wrist"})) return "hand" + sd;
    return "";
  }
  if (is({"hips", "hip", "pelvis"})) return "hips";
  if (is({"neck", "neck1", "neck01"})) return "neck";
  if (is({"head", "head1"})) return "head";
  if (w.rfind("spine", 0) == 0 || is({"chest", "upperchest", "torso", "abdomen"})) {
    // a position in the chain: "spine" 0, "spine1"/"spine01"/"spine001"/"spine_02" n, chest late, upper chest last
    if (w == "chest") return "spine#80";
    if (w == "upperchest") return "spine#90";
    std::string d = w.substr(std::min<size_t>(5, w.size()));
    int n = d.empty() ? 0 : std::atoi(d.c_str());
    return "spine#" + std::to_string(std::min(n, 79));
  }
  return "";
}
// role per node; spine chains renumbered first .. last (the last one: "chest")
std::vector<std::string> humanoidRoles(const ModelData& m) {
  std::vector<std::string> r(m.nodes.size());
  std::vector<std::pair<int, int>> spine;   // (order, node)
  for (size_t i = 0; i < m.nodes.size(); i++) {
    r[i] = humanoidRole(m.nodes[i].name);
    if (r[i].rfind("spine#", 0) == 0) spine.push_back({std::atoi(r[i].c_str() + 6), (int)i});
  }
  std::sort(spine.begin(), spine.end());
  for (size_t k = 0; k < spine.size(); k++)
    r[spine[k].second] = k + 1 == spine.size() && spine.size() > 1 ? "chest" : k == 0 ? "spine" : "spine.mid" + std::to_string(k);
  return r;
}

struct Rests {
  std::vector<quat> gr;   // global rest rotation
  std::vector<mat3> gb;   // global rest basis (with scale)
  std::vector<vec3> gp;   // global rest position
};
void globalRests(const ModelData& m, Rests& r) {
  size_t n = m.nodes.size();
  r.gr.assign(n, quat(1, 0, 0, 0)), r.gb.assign(n, mat3(1)), r.gp.assign(n, vec3(0));
  std::vector<u8> done(n, 0);
  std::vector<int> chain;
  for (size_t i = 0; i < n; i++) {
    chain.clear();
    for (int c = (int)i; c >= 0 && c < (int)n && !done[c]; c = m.nodes[c].parent) chain.push_back(c);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      int c = *it, p = m.nodes[c].parent;
      const ModelNode& nd = m.nodes[c];
      mat3 lb = glm::mat3_cast(nd.r);
      lb[0] *= nd.s.x, lb[1] *= nd.s.y, lb[2] *= nd.s.z;
      if (p >= 0) {
        r.gr[c] = glm::normalize(r.gr[p] * nd.r);
        r.gb[c] = r.gb[p] * lb;
        r.gp[c] = r.gp[p] + r.gb[p] * nd.t;
      } else {
        r.gr[c] = nd.r, r.gb[c] = lb, r.gp[c] = nd.t;
      }
      done[c] = 1;
    }
  }
}

bool provideRetarget(const std::string& path, ModelData& out, std::string& err) {
  // "retarget:<target>|<source>|map=a:b,c:d|prefix=x"
  std::string rest = path.substr(path.find(':') + 1);
  std::vector<std::string> parts;
  for (size_t a = 0;;) {
    size_t b = rest.find('|', a);
    parts.push_back(rest.substr(a, b == std::string::npos ? std::string::npos : b - a));
    if (b == std::string::npos) break;
    a = b + 1;
  }
  if (parts.size() < 2 || parts[0].empty() || parts[1].empty()) return err = "retarget:<target model>|<source model>[|map=src:dst,...][|prefix=name]", false;
  std::vector<std::pair<std::string, std::string>> map;
  std::string prefix;
  for (size_t i = 2; i < parts.size(); i++) {
    if (parts[i].rfind("map=", 0) == 0) {
      std::string m = parts[i].substr(4);
      for (size_t a = 0; a < m.size();) {
        size_t b = m.find(',', a);
        std::string pr = m.substr(a, b == std::string::npos ? std::string::npos : b - a);
        size_t c = pr.find(':');
        if (c != std::string::npos) map.push_back({pr.substr(0, c), pr.substr(c + 1)});
        if (b == std::string::npos) break;
        a = b + 1;
      }
    } else if (parts[i].rfind("prefix=", 0) == 0) prefix = parts[i].substr(7);
  }
  double t0 = nowSeconds();
  ModelData S;
  if (!assetsBuildModelData(parts[0], out, err)) return err = "target " + parts[0] + ": " + err, false;
  if (!assetsBuildModelData(parts[1], S, err)) return err = "source " + parts[1] + ": " + err, false;
  if (S.clips.empty()) return err = "source " + parts[1] + " has no clips", false;
  const ModelData& T = out;
  // pairs: target node -> source node
  std::vector<int> src(T.nodes.size(), -1);
  auto findS = [&](const std::string& n, bool norm) {
    for (size_t i = 0; i < S.nodes.size(); i++)
      if (norm ? normBone(S.nodes[i].name) == n : S.nodes[i].name == n) return (int)i;
    return -1;
  };
  int paired = 0;
  for (size_t t = 0; t < T.nodes.size(); t++) {
    const std::string& tn = T.nodes[t].name;
    for (auto& [a, b] : map)
      if (b == tn) src[t] = findS(a, false);
    if (src[t] < 0) src[t] = findS(tn, false);
    if (src[t] < 0 && !normBone(tn).empty()) src[t] = findS(normBone(tn), true);
    paired += src[t] >= 0;
  }
  {   // (polishA) humanoid roles for what the names left unpaired (a Mixamo set on a Blender rig and the other way round)
    std::vector<std::string> rt = humanoidRoles(T), rs = humanoidRoles(S);
    std::vector<bool> used(S.nodes.size(), false);
    for (int s : src)
      if (s >= 0) used[s] = true;
    for (size_t t = 0; t < T.nodes.size(); t++) {
      if (src[t] >= 0 || rt[t].empty()) continue;
      for (size_t s = 0; s < S.nodes.size(); s++)
        if (!used[s] && rs[s] == rt[t]) {
          src[t] = (int)s, used[s] = true, paired++;
          break;
        }
    }
  }
  if (!paired) return err = "no bones of " + parts[1] + " match " + parts[0] + " by name (add |map=source:target,...)", false;
  Rests RS, RT;
  globalRests(S, RS);
  globalRests(T, RT);
  // the motion scale: hip heights (the topmost paired source bone that moves in the clips)
  int hipS = -1, hipT = -1;
  {
    int bestDepth = 1 << 30;
    for (size_t t = 0; t < T.nodes.size(); t++) {
      int s = src[t];
      if (s < 0) continue;
      bool moves = false;
      for (auto& c : S.clips)
        for (auto& ch : c.channels) moves |= ch.node == s && ch.path == AnimPath::Translation;
      int depth = 0;
      for (int p = S.nodes[s].parent; p >= 0; p = S.nodes[p].parent) depth++;
      if (std::abs(RS.gp[s].y) < 1e-3f || std::abs(RT.gp[t].y) < 1e-3f) continue;   // (a root on the ground says nothing of leg length)
      if (moves && depth < bestDepth) bestDepth = depth, hipS = s, hipT = (int)t;
    }
  }
  float ratio = 1;
  if (hipS >= 0 && std::abs(RS.gp[hipS].y) > 1e-4f) ratio = std::clamp(RT.gp[hipT].y / RS.gp[hipS].y, 0.01f, 100.0f);
  // per pair (Godot's cache_bone_rests): pre = tgtParentGlobalRest^-1 * srcParentGlobalRest,
  // post = srcRest^-1 * srcParentGlobalRest^-1 * tgtParentGlobalRest * tgtRest
  struct Pair {
    int t, s;
    quat preR, postR;
    mat3 preB;
  };
  std::vector<Pair> pairs;
  for (size_t t = 0; t < T.nodes.size(); t++) {
    int s = src[t];
    if (s < 0) continue;
    int sp = S.nodes[s].parent, tp = T.nodes[t].parent;
    quat sPG = sp >= 0 ? RS.gr[sp] : quat(1, 0, 0, 0), tPG = tp >= 0 ? RT.gr[tp] : quat(1, 0, 0, 0);
    mat3 sPB = sp >= 0 ? RS.gb[sp] : mat3(1), tPB = tp >= 0 ? RT.gb[tp] : mat3(1);
    Pair p;
    p.t = (int)t, p.s = s;
    p.preR = glm::normalize(glm::inverse(tPG) * sPG);
    p.postR = glm::normalize(glm::inverse(S.nodes[s].r) * glm::inverse(sPG) * tPG * T.nodes[t].r);
    p.preB = glm::inverse(tPB) * sPB;
    pairs.push_back(p);
  }
  // bake every source clip onto the target's bones, at the source's key times
  Model sm;   // (a Model view of the source's nodes for restPose / sampleClip)
  sm.nodes = S.nodes;
  Pose ps;
  int clipsMade = 0;
  for (auto& sc : S.clips) {
    AnimClip c;
    c.name = prefix + sc.name;
    c.duration = sc.duration;
    // the source's own key times (every channel's, merged), else 30 a second
    std::vector<float> times;
    for (auto& ch : sc.channels) times.insert(times.end(), ch.times.begin(), ch.times.end());
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](float a, float b) { return std::abs(a - b) < 1e-5f; }), times.end());
    if (times.size() < 2 || times.size() > 4000) {
      int n = std::clamp((int)std::ceil(sc.duration * 30.0f), 1, 4000);
      times.resize(n + 1);
      for (int i = 0; i <= n; i++) times[i] = sc.duration * (float)i / (float)n;
    }
    int keys = (int)times.size() - 1;
    std::vector<u8> movesT(S.nodes.size(), 0), turns(S.nodes.size(), 0);
    for (auto& ch : sc.channels)
      if (ch.node >= 0 && ch.node < (int)S.nodes.size()) (ch.path == AnimPath::Translation ? movesT : turns)[ch.node] = 1;
    std::vector<AnimChannel> rot(pairs.size()), pos(pairs.size());
    for (size_t i = 0; i < pairs.size(); i++) {
      rot[i].node = pos[i].node = pairs[i].t;
      rot[i].path = AnimPath::Rotation, pos[i].path = AnimPath::Translation;
      rot[i].times = pos[i].times = times;
    }
    for (int k = 0; k <= keys; k++) {
      restPose(sm, ps);
      sampleClip(sc, times[k], ps);
      for (size_t i = 0; i < pairs.size(); i++) {
        const Pair& P = pairs[i];
        quat r = glm::normalize(P.preR * ps.r[P.s] * P.postR);
        if (!rot[i].values.empty()) {
          vec4 prev = rot[i].values.back();
          if (glm::dot(quat(prev.w, prev.x, prev.y, prev.z), r) < 0) r = -r;
        }
        rot[i].values.push_back(vec4(r.x, r.y, r.z, r.w));
        vec3 t = P.preB * ((ps.t[P.s] - S.nodes[P.s].t) * ratio) + T.nodes[P.t].t;
        pos[i].values.push_back(vec4(t, 0));
      }
    }
    for (size_t i = 0; i < pairs.size(); i++) {
      if (turns[pairs[i].s]) c.channels.push_back(std::move(rot[i]));
      if (movesT[pairs[i].s]) c.channels.push_back(std::move(pos[i]));
    }
    std::erase_if(out.clips, [&](const AnimClip& o) { return o.name == c.name; });   // a source clip replaces the target's own
    out.clips.push_back(std::move(c));
    clipsMade++;
  }
  KLOG("retarget %s <- %s: %d of %zu bones paired, %d clips, motion scale %.3f, %.1f ms", parts[0].c_str(), parts[1].c_str(), paired, T.nodes.size(), clipsMade,
       ratio, (nowSeconds() - t0) * 1000);
  return true;
}

}  // namespace

// a model's clips against the same model retargeted onto itself (must agree): the largest difference of any bone's
// local turn (radians) and position (model units) over every clip, sampled 60 times a second
json animRetargetCheck(const std::string& model) {
  ModelData a, b;
  std::string err;
  if (!assetsBuildModelData(model, a, err)) return json{{"error", err}};
  if (!provideRetarget("retarget:" + model + "|" + model, b, err)) return json{{"error", err}};
  Model ma, mb;
  ma.nodes = a.nodes, mb.nodes = b.nodes;
  Pose pa, pb;
  double maxR = 0, maxT = 0;
  int clips = 0;
  for (auto& ca : a.clips)
    for (auto& cb : b.clips) {
      if (ca.name != cb.name) continue;
      clips++;
      for (float t = 0; t <= ca.duration + 1e-4f; t += 1.0f / 60) {
        restPose(ma, pa), restPose(mb, pb);
        sampleClip(ca, t, pa), sampleClip(cb, t, pb);
        for (size_t n = 0; n < pa.r.size() && n < pb.r.size(); n++) {
          maxR = std::max(maxR, (double)(2 * std::acos(std::min(1.0f, std::abs(glm::dot(pa.r[n], pb.r[n]))))));
          maxT = std::max(maxT, (double)glm::length(pa.t[n] - pb.t[n]));
        }
      }
    }
  return json{{"model", model}, {"clips", clips}, {"maxTurnRad", maxR}, {"maxMove", maxT}};
}

void animRegisterRetarget() { assetsAddModelProvider("retarget", provideRetarget); }

}  // namespace kosmos
