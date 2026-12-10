// anim_internal.h: runtime structures shared by anim_graph.cpp, anim_ik.cpp, anim_ragdoll.cpp and anim_editor.cpp.
// Not part of the API game code sees (that is anim.h).
#pragma once
#include "anim.h"
#include "app.h"

namespace kosmos {

// A model's node hierarchy in a form that is fast to walk: depth-first order (parents first, every subtree contiguous),
// names, the skin's inverse binds by node.
struct AnimSkeleton {
  const Model* model = nullptr;
  u64 version = 0;
  int n = 0;
  std::vector<int> parent;       // node -> parent node (-1)
  std::vector<int> order;        // depth-first, parents first
  std::vector<int> pos;          // node -> index in `order`
  std::vector<int> end;          // index in `order` -> one past the last index of its subtree
  std::vector<int> joint;        // node -> joint index in the first skin (-1)
  std::vector<mat4> rest;        // node -> rest global (model space)
  float height = 1;              // rest-pose height of the model (model units)
  void build(const Model& m);
  int find(const std::string& name) const;   // exact name, else the first case-insensitive substring match
  bool isAncestor(int a, int b) const;       // a == b or a is above b
};
std::string lowerStr(std::string s);

// node globals from local TRS, for the subtree range [from, to) of skeleton order (to < 0: the end)
void animGlobals(const AnimSkeleton& sk, const Pose& p, std::vector<mat4>& g, int from = 0, int to = -1);
void animJoints(const Model& m, const std::vector<mat4>& g, std::vector<mat4>& joints);
// anim_bones.cpp: the joints with the hidden subtrees (animHideBones) shrunk into their joint; false = none hidden
bool animHiddenJoints(u32 entity, const AnimSkeleton& sk, const Model& m, const std::vector<mat4>& globals, std::vector<mat4>& joints);
inline mat4 trs(vec3 t, quat r, vec3 s) {
  mat4 m = glm::mat4_cast(r);
  m[0] *= s.x, m[1] *= s.y, m[2] *= s.z;
  m[3] = vec4(t, 1);
  return m;
}
inline quat rotOf(const mat4& m) {
  mat3 r(glm::normalize(vec3(m[0])), glm::normalize(vec3(m[1])), glm::normalize(vec3(m[2])));
  return glm::normalize(glm::quat_cast(r));
}
quat fromToQ(vec3 a, vec3 b);      // the shortest rotation taking direction a to b

// ---- a graph bound to one model (indices resolved) ------------------------------------------------------------------
struct BoundPoint {
  int clip = -1;
  vec2 pos{0};
  float speed = 1, phase = 0;
};
struct BoundState {
  AnimMotion motion = AnimMotion::Clip;
  std::vector<BoundPoint> pts;   // Clip: one; 1D: sorted by x
  int px = -1, py = -1, speedParam = -1;
  float speed = 1;
  bool loop = true;
};
struct BoundCond {
  int param = -1;
  AnimCondOp op = AnimCondOp::IsTrue;
  float value = 0;
  bool trigger = false;
};
struct BoundTransition {
  int from = -1, to = -1;        // from -1 = any state
  float duration = 0.25f, exitTime = -1, offset = 0;
  bool syncPhase = false, interruptible = true, toSelf = false;
  std::vector<BoundCond> conds;
};
struct BoundLayer {
  int entry = 0;
  AnimLayerBlend blend = AnimLayerBlend::Override;
  float weight = 1;
  int weightParam = -1;
  std::vector<BoundState> states;
  std::vector<BoundTransition> trans;
  std::vector<float> mask;       // per node 0..1 (empty = all 1)
};
struct BoundEvent {
  float time = 0;
  int def = 0;                   // index into AnimGraphDef::events
};
struct BoundClip {
  std::vector<BoundEvent> events;   // sorted by time
  int rootT = -1, rootR = -1;       // channels of the root motion bone
};
struct BoundGraph {
  std::vector<BoundLayer> layers;
  std::vector<BoundClip> clips;     // per model clip
  int rootNode = -1;
  quat rootParentRot{1, 0, 0, 0};   // rest global rotation of the root bone's parent
  vec3 rootParentPos{0};
  mat3 rootParentLinear{1};         // rest global linear part (rotation and scale) of the root bone's parent
};

struct StatePlay {
  int state = -1;
  float u = 0, prevU = 0;        // normalized time (loops count up), last frame's
  float dur = 1;                 // seconds per cycle at the last update
};
struct LayerRt {
  StatePlay cur, prev;
  bool fading = false, frozen = false;   // frozen: blending out of a snapshot (an interrupted cross-fade)
  float fade = 1, fadeDur = 0;
  int trans = -1;                // the transition cross-fading now
  float weight = -1;             // runtime override (< 0: the graph's)
  Pose frozenPose, out;
  bool hasOut = false;
};

struct IKGoal {
  std::string bone;
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  bool hasRot = false;
  float weight = 1;
  dvec3 pole{0};
  bool hasPole = false;
};

// Everything the animation system keeps per Animator (Animator::inst).
struct AnimInstance {
  AnimSkeleton sk;
  // the graph
  AnimGraphRef def;
  std::string defPath;
  u64 defVersion = 0;
  BoundGraph bg;
  bool bound = false;
  std::vector<float> values;                       // per graph parameter
  std::vector<std::pair<std::string, float>> pending;   // set before the graph was bound
  // network: triggers and state jumps travel as counters in the Animator's saved data (they replicate as a merge
  // patch); a copy another machine simulates fires what the counters say it missed
  std::unordered_map<std::string, u32> trigFired;  // by name: triggers fired here
  std::unordered_map<std::string, u32> trigSeen;   // by name: the counters last read from the owner
  u32 playFired = 0, playSeen = 0;
  bool playSeenInit = false;
  std::string playState;
  int playLayer = 0;
  float playFade = 0.2f;
  std::vector<LayerRt> layers;
  Pose tmp, acc, base, ref;                        // scratch
  std::vector<float> wts;                          // scratch: blend weights
  // this frame's results
  std::vector<AnimEvent> events;
  std::vector<AnimEvent> history;                  // the last ~40 (editor)
  dvec3 rootDelta{0};                              // model space, this frame
  float rootYaw = 0;
  vec3 rootVel{0};                                 // frame space m/s
  float rootTurn = 0;
  bool rootGround = true;                          // root motion Apply: the feet were on the ground last frame
  // motion tracking (parameter sources)
  bool haveLast = false;
  dvec3 lastPos{0};
  dquat lastRot{1, 0, 0, 0};
  vec3 vel{0};                                     // smoothed, frame space
  float turnRate = 0;
  // IK requests from code (kept) and from IKTarget components (gathered every frame)
  std::vector<IKGoal> goals, frameGoals;
  struct Seg {
    dvec3 a, b;
    vec4 c;
  };
  std::vector<Seg> dbg;                            // debug lines (drawn on the main thread)
  dvec3 lookPoint{0};
  float lookWeight = 0;
  std::shared_ptr<struct LookAtRt> apiLook;        // animLookAt() on an entity without a LookAt component
  // final pose (after IK / ragdoll): node globals in model space
  std::vector<mat4> globals;
  Pose final;                                      // local pose after IK (what was drawn)
  // editor preview: hold a state at a time
  bool preview = false;
  int previewLayer = 0, previewState = -1;
  float previewTime = 0;
  u64 lastFrame = ~0ull;
};

// the per-frame passes (anim_graph.cpp drives them)
AnimInstance& animInstance(Animator& an);
const Model* animModel(Entity& e);               // the MeshRenderer's model when loaded
bool animBind(AnimInstance& in, Animator& an, const Model& m);   // (re)bind graph and skeleton; false = no graph
void animEvaluate(AnimInstance& in, Animator& an, const Model& m, Entity& e, double dt);   // graph -> an.pose
void animLate(AnimInstance& in, Animator& an, const Model& m, Entity& e, double dt);       // IK, ragdoll, matrices
void animDispatchEvents(AnimInstance& in, Entity& e);
void animLayerPose(AnimInstance& in, const Model& m, int layer, Pose& out);   // editor: sample a layer now
float animStateDuration(AnimInstance& in, const Model& m, int layer, int state);
void animComputeWeights(const AnimInstance& in, const BoundState& st, std::vector<float>& w);

// the frame an entity lives in: its nearest ancestor that is a planet or terrain (Body / Terrain), else its topmost
// ancestor, else 0 (world). Physics, ground rays and motion are measured there.
u32 animFrameOf(const Scene& sc, const Entity& e);

// IK (anim_ik.cpp)
dvec3 animUpAt(const Scene& sc, const Entity& e, const WorldXf& xf);    // gravity up (planet radial, else the frame's +Y)
// two-bone IK on the chain grandparent(c) -> parent(c) -> c, toward `target` (model space); updates p and g
bool twoBoneIK(const AnimSkeleton& sk, Pose& p, std::vector<mat4>& g, int c, vec3 target, float w, const vec3* pole, const quat* endRot);
void animApplyIK(AnimInstance& in, Animator& an, const Model& m, Entity& e, const WorldXf& xf, double dt);
bool animHasPoseLayer(const Entity& e);   // a procedural pose layer (anim.h) wants this entity
bool animGroundRay(const Scene& sc, u32 frame, dvec3 originW, dvec3 dirW, double maxDist, dvec3& hitW, dvec3& normalW, bool usePhysics = true,
                   bool* fromPhysics = nullptr);
extern bool g_animParallel;   // anim.parallel

// spring bones (anim_spring.cpp): after IK, on in.final / in.globals
void animApplySprings(AnimInstance& in, Entity& e, const WorldXf& xf, double dt);
void registerSprings();

// ragdolls (anim_ragdoll.cpp)
bool ragdollPose(AnimInstance& in, Animator& an, const Model& m, Entity& e, const WorldXf& xf, double dt);   // true: the pose is the ragdoll's
void ragdollFrame(Scene& sc, double dt);   // main thread: activations, hit reactions, powered drives, removals, following
int ragdollActiveCount();
json animRagdollInfo(u32 entity);

// editor (anim_editor.cpp)
void registerAnimEditor();
// retargeting (anim_retarget.cpp): the "retarget:<target>|<source>" model provider
void animRegisterRetarget();
json animRetargetCheck(const std::string& model);   // a model's clips vs the model retargeted onto itself

}  // namespace kosmos
