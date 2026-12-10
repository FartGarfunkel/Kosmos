// anim.h: animation system v2: state machines, blend spaces, layers, events, root motion, IK and ragdolls.
//
// Anim graphs are assets (JSON, conventionally projects/<p>/anim/<name>.animgraph.json) used by the Animator component
// (graphics.h): set `Animator::graph` and the graph drives the pose instead of the single `clip`.
//  - parameters: float, int, bool, trigger. A parameter can fill itself from the entity's motion every frame
//    (`source`: speed, forwardSpeed, sideSpeed, direction, turnRate, verticalSpeed, grounded), so anything that moves
//    an entity (the Character controller, a NavAgent, physics, game code) animates it with no code.
//  - layers: each has a state machine, a weight, a bone mask (bones and everything under them) and a blend mode
//    (override, or additive: the layer's difference from its first frame is added on top).
//  - states play a clip, a 1D blend space (one parameter) or a 2D blend space (two parameters, freeform cartesian
//    gradient-band weights). Clips in a blend space play in sync (one normalized phase, so feet stay in step).
//  - transitions: conditions on parameters, an optional exit time (normalized), a cross-fade duration, an offset or
//    phase sync for the destination, interruption. From "*" = from any state.
//  - events: named markers at clip times; delivered to Behaviour::animEvent of the entity's Script, to animOnEvent
//    listeners, and listed by animEvents() for the frame they fired in.
//  - root motion: the root bone's horizontal travel and yaw are taken out of the pose and moved onto the entity
//    (Animator::rootMotion = Apply) or offered as a velocity for controllers (Velocity: animRootVelocity()).
// Components here post-process the Animator's pose after physics, before drawing:
//  - FootIK: legs found by name (or listed), ground found with physics rays (terrain SDF rays where there are no
//    colliders), pelvis lowered, feet planted and aligned, optional body tilt; works with any "up" (round planets).
//  - LookAt: a spine/neck/head chain turns toward an entity, the camera or a point (animLookAt).
//  - IKTarget: put it on any entity to pull a character's bone (hand, foot) there with two-bone IK.
//  - Ragdoll: capsules and joint limits built from the skeleton (limits learned from the clips' range of motion);
//    `active` = simulate (Jolt), off = blend back to the animation over `blendBack` seconds.
// Evaluation runs once per frame in an engine update hook (after the world moved, before drawing), in parallel on the
// job system when there are many characters.
#pragma once
#include "graphics.h"

namespace kosmos {

// ---- the anim graph asset -------------------------------------------------------------------------------------------
enum class AnimParamType : u8 { Float, Int, Bool, Trigger };
const char* animParamTypeName(AnimParamType t);
struct AnimParamDef {
  std::string name;
  AnimParamType type = AnimParamType::Float;
  float value = 0;             // default
  std::string source;          // "" = set by code; else filled from motion (see above)
};
enum class AnimMotion : u8 { Clip, Blend1D, Blend2D };
struct AnimBlendPoint {
  std::string clip;
  vec2 pos{0};                 // where the clip sits in the blend space (1D: x)
  float speed = 1;             // playback speed of the clip inside the blend
  float phase = 0;             // sync offset (0..1 of the clip): cycles that start on the other foot
};
struct AnimStateDef {
  std::string name;
  AnimMotion motion = AnimMotion::Clip;
  std::string clip;            // Clip
  std::string paramX, paramY;  // blend space parameters
  std::vector<AnimBlendPoint> points;
  float speed = 1;
  std::string speedParam;      // optional float parameter multiplying the speed
  bool loop = true;
  vec2 pos{0};                 // where the editor draws it
};
enum class AnimCondOp : u8 { Greater, Less, Equal, NotEqual, IsTrue, IsFalse };
struct AnimCondition {
  std::string param;
  AnimCondOp op = AnimCondOp::IsTrue;   // triggers: IsTrue (consumed when the transition fires)
  float value = 0;
};
struct AnimTransitionDef {
  std::string from, to;        // from "*" = any state
  float duration = 0.25f;      // cross-fade seconds
  float exitTime = -1;         // normalized source time it waits for (< 0: none). With no conditions it fires there.
  float offset = 0;            // normalized time the destination starts at
  bool syncPhase = false;      // the destination starts at the source's phase (walk -> run in step)
  bool interruptible = true;   // other transitions may cut in while it blends
  bool toSelf = false;         // any-state transitions: may restart the state already playing
  std::vector<AnimCondition> conditions;   // all must hold
};
enum class AnimLayerBlend : u8 { Override, Additive };
struct AnimLayerDef {
  std::string name = "Base";
  float weight = 1;
  std::string weightParam;         // optional float parameter that sets the weight (0..1)
  AnimLayerBlend blend = AnimLayerBlend::Override;
  std::vector<std::string> mask;   // bones, each with everything under it; empty = the whole skeleton
  std::string entry;               // first state ("" = the first in the list)
  std::vector<AnimStateDef> states;
  std::vector<AnimTransitionDef> transitions;
};
struct AnimEventDef {
  std::string clip;
  float time = 0;              // seconds into the clip
  std::string name, data;
};
struct AnimGraphDef {
  std::string path;            // project-relative (or absolute)
  u64 version = 1;             // bumps on every load/edit: instances re-bind
  i64 mtime = 0;
  std::string rootBone;        // root motion bone ("" = the topmost bone with translation keys)
  std::vector<AnimParamDef> params;
  std::vector<AnimLayerDef> layers;
  std::vector<AnimEventDef> events;
  int findParam(const std::string& n) const;
  int findState(int layer, const std::string& n) const;
};
using AnimGraphRef = std::shared_ptr<AnimGraphDef>;
AnimGraphRef animGraphAsset(const std::string& path);   // cached; reloaded when the file changes; null if unreadable
bool animGraphFromJson(const json& j, AnimGraphDef& out, std::string& err);
json animGraphToJson(const AnimGraphDef& g);
bool animGraphSave(AnimGraphDef& g);                     // writes g.path
void animGraphEdited(AnimGraphDef& g);                   // changed in memory: users re-bind at once
AnimGraphDef animGraphDefault(const Model& m);           // a starting graph from a model's clips

// ---- events ---------------------------------------------------------------------------------------------------------
struct AnimEvent {
  u32 entity = 0;
  std::string name, data, clip, state;
  int layer = 0;
  float time = 0;              // clip time of the marker (s)
  float weight = 1;            // the clip's blend weight when it fired
  double at = 0;               // scene time it fired at (s)
  float late = 0;              // how far (s of clip time) playback had passed the marker when it fired (< one frame)
};
// Every event of every entity (main thread). Lives as long as the module that registered it.
// Luau scripts get them as the script event "anim": events.on("anim", function(entity, name, data, clip, state, clipTime)),
// and drive graphs with run("anim.set <id> <param> <value>"), run("anim.trigger <id> <param>"), run("anim.ragdoll <id> on").
void animOnEvent(std::function<void(const AnimEvent&)> fn);

// ---- API for game code and scripts (entity ids; false / empty when the entity has no Animator with a graph) --------
bool animSetFloat(u32 entity, const std::string& param, float v);
bool animSetInt(u32 entity, const std::string& param, int v);
bool animSetBool(u32 entity, const std::string& param, bool v);
bool animTrigger(u32 entity, const std::string& param);
bool animResetTrigger(u32 entity, const std::string& param);
float animGetFloat(u32 entity, const std::string& param);   // also ints, bools (0/1)
std::string animState(u32 entity, int layer = 0);            // the state playing (the destination while blending)
float animStateTime(u32 entity, int layer = 0);              // normalized; loops count up (2.5 = half way, third loop)
bool animInTransition(u32 entity, int layer = 0);
bool animPlay(u32 entity, const std::string& state, float crossfade = 0.2f, int layer = 0);   // jump to a state
bool animSetLayerWeight(u32 entity, int layer, float w);
const std::vector<AnimEvent>& animEvents(u32 entity);        // fired this frame
vec3 animRootVelocity(u32 entity);                           // root motion this frame, frame space (m/s)
float animRootTurnRate(u32 entity);                          // root motion yaw (rad/s, + = left about up)
// a controller's walk from root motion: the Animator on the entity (or its first child with one) in Velocity or Apply
// mode with a graph. True and the horizontal velocity (frame space, m/s) when it has one; the Character uses it.
bool animRootMotionMove(u32 entity, vec3& velocity, float* turnRate = nullptr);
// IK goals from code (two-bone: the bone's parent and grandparent bend). Kept until cleared (weight 0 clears).
bool animIKGoal(u32 entity, const std::string& endBone, dvec3 worldPos, float weight = 1, const dquat* worldRot = nullptr);
bool animLookAt(u32 entity, dvec3 worldPoint, float weight = 1);   // overrides the LookAt target; weight 0 clears
// ragdolls (play mode). impulse (frame space, N s) is spread over the parts; blendBack < 0 keeps the component's.
bool animRagdoll(u32 entity, bool on, vec3 impulse = vec3(0), float blendBack = -1);
bool animRagdollActive(u32 entity);          // simulating because the component is active (not a hit reaction)
bool animRagdollDown(u32 entity);            // limp and moving the entity (not powered, not partial, not a hit): movers let go
// a hit reaction: a powered, partial ragdoll for `seconds` (< 0: Ragdoll::hitTime): the part nearest the world point
// goes limp and is kicked to `velocity` (m/s, world; any size of body), the parts further away hold the animation,
// then it blends back. The entity keeps moving under its controller. Adds a Ragdoll if there is none. Play mode.
bool animRagdollHit(u32 entity, dvec3 worldPoint, vec3 velocity, float seconds = -1);

// ---- bones for gameplay (polishD: melee hits, severed limbs; anim_bones.cpp) --------------------------------------------
// From the last drawn pose (the entity's Animator; world space, the entity's own scale applied). Nodes are the model's.
struct AnimBoneCapsule { int node = -1; dvec3 a{0}, b{0}; float radius = 0; };   // the flesh a joint moves most
int animBoneNode(u32 entity, const std::string& name);        // exact, else the first case-insensitive substring; -1
std::string animBoneName(u32 entity, int node);
int animBoneParent(u32 entity, int node);
bool animBoneWorld(u32 entity, int node, dvec3& pos, dquat* rot = nullptr);
int animBoneCapsules(u32 entity, std::vector<AnimBoneCapsule>& out);   // one per skinned joint with vertices
// hide subtrees (a severed limb: every vertex under them shrinks into the joint; ragdolls too). invert: show only
// those subtrees (the cut-off limb's own copy). Empty roots: show everything again. Not saved (the owner re-applies).
void animHideBones(u32 entity, const std::vector<int>& roots, bool invert = false);
std::vector<int> animHiddenBones(u32 entity, bool* invert = nullptr);   // the roots (invert: they are what is shown)
void animForgetHidden();

// ---- procedural pose layers ------------------------------------------------------------------------------------------
// Code that adds motion clips can't (spring chains on tails and ears, a head that turns, a body leaning into turns):
// for every animated entity with the component named `component`, `fn` edits the local pose (node TRS, after the graph
// or clip) before IK, foot IK and ragdolls, so feet are still planted afterwards. It runs on worker threads when
// there are many characters: touch only that entity's own data. `globals` are the pose's node matrices (model space);
// a layer that changes the pose and needs them again calls animPoseGlobals. Layers are kept for the engine's life.
struct AnimSkeleton;
using AnimPoseLayerFn = void (*)(Entity& e, const Model& m, const AnimSkeleton& sk, Pose& pose, std::vector<mat4>& globals, double dt);
void animAddPoseLayer(const char* component, AnimPoseLayerFn fn);
void animPoseGlobals(const AnimSkeleton& sk, const Pose& pose, std::vector<mat4>& globals);   // recompute every node

// ---- components -----------------------------------------------------------------------------------------------------
struct FootIKRt;
struct FootIK : Component {
  static constexpr const char* TYPE = "FootIK";
  const char* typeName() const override { return TYPE; }
  std::string legs;            // "upper lower foot; ..." per leg; empty = found by name (foot/ankle/hand/paw near the ground)
  std::string pelvis;          // bone lowered to let the lowest foot reach; empty = the legs' common ancestor
  float weight = 1;
  float rayUp = 0.5f;          // metres above the animated foot the ground search starts
  float rayDown = 0.8f;        // metres below it the search ends
  float maxPelvisDrop = 0.45f; // metres
  float footAlign = 1;         // 0..1: feet turn to the ground's slope
  double maxFootAngle = 0.7;   // radians
  float bodyTilt = -1;         // 0..1: the body pitches/rolls with the ground under the feet; < 0 automatic (polishA:
                               // 0.8 with four or more legs, 0 with two)
  float smoothing = 14;        // 1/s: how fast the pelvis, feet and tilt follow
  float lodDistance = 60;      // metres from the camera beyond which it stays off
  // step planning: a foot the animation puts down stays where it landed (world, on the ground) until the animation
  // lifts it, so turning on the spot, shuffles and slow starts don't slide it (faster, the clips plant them). A
  // planted foot that lags its animated spot by more than stepStrain (share of the leg's length) steps there.
  bool lockFeet = true;
  float lockMaxSpeed = 0.6f;   // m/s: faster than this the locomotion clips plant the feet themselves (no locks)
  float stepStrain = 0.3f;     // share of the leg's length
  float stepTime = 0.22f;      // seconds per procedural step (for a 1 m leg; shorter legs step quicker)
  float stepHeight = 0.12f;    // share of the leg's length a procedural step lifts the foot
  bool debug = false;          // draw rays, hits and targets
  std::shared_ptr<FootIKRt> rt;
  void onEdited(Scene&, const Field&) override { rt.reset(); }
};
// how much the drawn feet slide while on the ground (FootIK, anim.footik info): mean horizontal speed of feet within
// a few cm of the ground over the last second (m/s), and of those the planted (locked) ones
struct FootSlip {
  float slip = 0, contact = 0;     // m/s; share of foot-time on the ground
  int legs = 0, locked = 0, stepping = 0, steps = 0;
};
FootSlip animFootSlip(u32 entity);
struct LookAtRt;
enum class LookAxis : u8 { PosZ, NegZ, PosX, NegX, PosY, NegY };
vec3 lookAxisVec(LookAxis a);
struct LookAt : Component {
  static constexpr const char* TYPE = "LookAt";
  const char* typeName() const override { return TYPE; }
  std::string target;          // entity name/id, "camera"; empty = only animLookAt()
  std::string bones;           // "spine neck head" (root first); empty = found by name (spine, neck, head)
  float weight = 1;
  double maxAngle = 1.3;       // radians off the body's forward it will turn (beyond: it fades out)
  float speed = 5;             // 1/s
  LookAxis axis = LookAxis::PosZ;   // the way the model faces in its rest pose (glTF: +Z; procedural creatures: -Z)
  std::shared_ptr<LookAtRt> rt;
  void onEdited(Scene&, const Field&) override { rt.reset(); }
};
struct IKTarget : Component {   // on any entity: pulls `character`'s `bone` here
  static constexpr const char* TYPE = "IKTarget";
  const char* typeName() const override { return TYPE; }
  std::string character;       // entity name or id with the Animator
  std::string bone;            // the end bone (hand, foot); its parent and grandparent bend
  float weight = 1;
  bool alignRotation = false;  // the end bone also takes this entity's rotation
  std::string pole;            // optional entity the elbow/knee points toward
};
struct RagdollRt;
struct Ragdoll : Component {
  static constexpr const char* TYPE = "Ragdoll";
  const char* typeName() const override { return TYPE; }
  bool active = false;         // simulate (play mode); turning it off blends back to the animation
  float blendBack = 0.6f;      // seconds
  float density = 1000;        // kg/m3 of the bone capsules
  float thickness = 1;         // capsule radius scale (radii come from the mesh skinned to each bone)
  float minBone = 0.07f;       // bones shorter than this fraction of the model height join their parent
  double limitMargin = 0.35;   // radians added to the joint limits learned from the clips
  float friction = 0.8f;
  float jointFriction = 0.5f;  // N m per kg of the part: stiff joints settle instead of jiggling
  bool followRoot = true;      // the entity follows the ragdoll's root (pelvis) while it is down
  float totalMass = 0;         // kg of the whole body (0 = from density and the capsules)
  // powered: while active the parts are pulled toward the animation (strength), so it stays up and reacts to pushes
  // and hits; the entity and its controller keep moving it. Death (Health) always goes limp.
  bool powered = false;
  float strength = 0.6f;       // 0..1 how hard powered parts follow the animation
  std::string simulate;        // partial: bones (each with everything under it) that simulate; the rest stays animated
  bool hitReactions = true;    // hits (Health damage) make the struck part give way for a moment (animRagdollHit)
  float hitTime = 0.6f;        // seconds a hit reaction lasts
  std::shared_ptr<RagdollRt> rt;
  void onEdited(Scene&, const Field&) override;
  void onRemove(Scene&) override;
};

// Secondary motion (anim_spring.cpp, a port of Godot's SpringBoneSimulator3D): after the animation and IK, each chain's
// bones lag behind the character's motion, swing back toward the animated pose, sag, blow in the environment's wind
// (environment.h env::windAt) and stay out of colliders. Creatures (life.h) get one with their species' chains.
struct SpringRt;
struct SpringBones : Component {
  static constexpr const char* TYPE = "SpringBones";
  const char* typeName() const override { return TYPE; }
  std::string chains;          // "a b c; d": bones (by name) of each chain, root first (a gap is filled down the
                               // hierarchy, so "root end" works; one bone swings on its own); empty = found by name
                               // (tail, hair, ear, cape, cloak, skirt, braid, ponytail, antenna, chain, tentacle, scarf)
  float stiffness = 2.0f;      // 1/s: how fast a bone swings back to its animated direction (per its length)
  float stiffnessTip = 0.5f;   // x stiffness at the chain's tip (softer ends)
  float drag = 0.25f;          // 0..1: velocity lost each step (60 Hz)
  float gravity = 0.25f;       // m/s pull down (sag)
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

// ---- stats ----------------------------------------------------------------------------------------------------------
struct AnimStats {
  int animators = 0, graphs = 0, footIK = 0, lookAt = 0, ikGoals = 0, ragdolls = 0;
  double evalMs = 0;           // last frame: graphs (state machines, sampling, blending, events, root motion)
  double lateMs = 0;           // last frame: IK, ragdoll poses, matrices
  double totalMs = 0;          // wall time of the whole pass
  double usPerCharacter = 0;   // CPU time (all threads) per animated character, averaged over a second
  bool parallel = false;
};
AnimStats animStats();

void registerAnimation();      // Engine::init: components, anim.* commands, the Animation panel, the update hook

}  // namespace kosmos
