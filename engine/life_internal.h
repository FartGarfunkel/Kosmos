// life_internal.h: what life_creature.cpp (bodies) and life_gait.cpp (their clips) share. Not for game code (life.h).
// Creature space: +Y up, the creature faces -Z (as NavAgent turns entities), +X is its right. Every bone's rest
// rotation is identity, so a bone's rest global transform is a translation to its joint.
#pragma once
#include "assets.h"
#include "life.h"

namespace kosmos {
namespace lifeimpl {

enum Role : u8 { R_ROOT, R_BODY, R_HEAD, R_JAW, R_UPPER, R_LOWER, R_FOOT, R_WING0, R_WING1, R_WING2, R_FIN, R_EAR, R_ANTENNA, R_TAIL, R_NECK };

struct BoneDef {
  std::string name;
  int parent = -1;
  vec3 pos{0};        // joint, model space (rest)
  Role role = R_BODY;
};
struct Leg {
  int upper = -1, lower = -1, foot = -1;
  vec3 toe{0};        // the toe tip (rest, model space)
  float side = 1;     // +1 right, -1 left
  float phaseWalk = 0, phaseRun = 0;
  bool arm = false;   // a biped's arm (swings, never stands)
};
struct Rig {
  std::vector<BoneDef> bones;
  std::vector<int> chain;        // the body loft: joints from the tail tip to the head
  std::vector<vec2> chainRad;    // per chain joint: half width, half height
  vec3 tailTip{0}, snout{0};     // the loft's two ends
  vec2 tailTipRad{0.01f}, snoutRad{0.02f};
  std::vector<Leg> legs;         // legs and arms
  int root = 0, pelvis = -1, chest = -1, head = -1, jaw = -1;
  std::vector<int> spine, neck, tail;   // bones (root side first)
  int wing[2][3] = {{-1, -1, -1}, {-1, -1, -1}};
  float wingChord = 0.3f;
  int fin[2] = {-1, -1}, dorsal = -1;
  std::vector<int> ears, antennae;      // chain starts (an antenna has two bones)
  int horns = 0;
  float hornLen = 0.2f;
  bool swimmerBody = false;      // the root is the body's middle, not the ground
  int find(const std::string& n) const {
    for (size_t i = 0; i < bones.size(); i++)
      if (bones[i].name == n) return (int)i;
    return -1;
  }
  int add(const std::string& n, int parent, vec3 pos, Role role) {
    bones.push_back({n, parent, pos, role});
    return (int)bones.size() - 1;
  }
};
struct Look {
  vec3 main{0.5f}, belly{0.8f}, accent{0.9f, 0.3f, 0.2f}, eye{0.05f}, horn{0.85f, 0.8f, 0.7f}, membrane{0.6f, 0.3f, 0.3f};
  int pattern = 0;               // 0 plain, 1 stripes, 2 spots, 3 back stripe, 4 patches, 5 rings on the tail, 6 gradient
  float patScale = 1, patAmount = 0.8f;
  u64 seed = 1;
};
struct Gait {
  float strideWalk = 0.6f, strideRun = 1.4f;   // metres a foot travels per cycle (rest scale)
  float dutyWalk = 0.65f, dutyRun = 0.4f;      // share of the cycle a foot stands
  float liftWalk = 0.08f, liftRun = 0.18f;     // metres
  float bob = 0.03f;
  bool gallop = false;                         // quadruped run: a bound instead of a trot
  float flapHz = 2.5f, swimHz = 1.2f;
};
struct CreatureBuild {
  CreatureSpecies sp;
  Rig rig;
  Look look;
  Gait gait;
};
CreatureBuild rollCreature(u64 seed, BodyPlan plan);                 // life_creature.cpp
void bakeClips(const CreatureBuild& b, std::vector<AnimClip>& out);   // life_gait.cpp

// spring chains, lean and look: the pose layer's own state (life_anim.cpp; written only by that entity's layer call)
struct PoseState {
  const Model* model = nullptr;
  u64 version = 0;
  std::string spec;                  // the chains it was built for
  struct Chain {
    std::vector<int> nodes;          // root first
    std::vector<dvec3> cur, prev;    // world positions of each bone's tip
    bool init = false;
  };
  std::vector<Chain> chains;
  int head = -1, pelvis = -1, root = -1;
  std::vector<int> neck;
  float lean = 0;
  vec2 look{0};                      // smoothed yaw, pitch (radians)
};

// a long body lying on the ground (serpents): each joint of the spine and tail sits on the ground under it (life_anim.cpp)
struct BodyGround {
  const Model* model = nullptr;
  u64 version = 0;
  std::vector<int> fwd, back;        // pelvis .. head, pelvis .. tail tip (nodes)
  struct Joint {
    dvec3 rayBase{1e30}, point{0}, normal{0, 1, 0};
    float age = 1e9f, need = 0;
    bool hit = false, phys = false;
  };
  std::vector<Joint> fj, bj;
  bool init = false;
};

}  // namespace lifeimpl

// a creature's runtime (not saved): what its update, behaviour nodes and pose layer share
struct CreatureRt {
  CreatureSpecies sp;
  u64 key = 0;                       // species + plan it was made for
  u32 terrain = 0;
  // motion, measured every frame (terrain-local)
  bool havePos = false;
  dvec3 lastPos{0};
  dquat lastRot{1, 0, 0, 0};
  vec3 vel{0};
  float speed = 0, turnRate = 0;     // m/s, rad/s (+ = left)
  // steering for flyers and swimmers (walkers use their NavAgent)
  enum class Steer : u8 { None, Goto, Circle, Land, Hover } steer = Steer::None;
  dvec3 goal{0};                     // terrain-local
  float goalSpeed = 0;
  float circleAngle = 0;
  double steerUntil = 0;
  vec3 airVel{0};                    // terrain-local m/s
  // obstacle feelers (flyers, swimmers): rays ahead a few times a second; a blocked way turns toward the clearest
  vec3 avoidDir{0};                  // terrain-local unit (0 = the way is clear)
  double avoidUntil = 0, nextFeel = 0;
  float feelClear = 1e9f;            // metres free straight ahead at the last look
  int avoids = 0;                    // times it turned away (life.debug)
  // animation inputs
  bool eating = false, resting = false;
  double eatUntil = 0;
  float lastHealth = -1;
  double hurtAt = -1e9;
  u32 attacker = 0;
  bool deadSeen = false;
  // look and lean (pose layer reads these)
  dvec3 lookAt{0};                   // world
  float lookWeight = 0;
  float bank = 0;                    // radians (flyers roll into turns)
  lifeimpl::PoseState pose;
  lifeimpl::BodyGround ground;       // serpents: the body on the ground (pose layer)
  double nextThink = 0;
  double nextWater = 0;              // walkers check for deep water a few times a second
  // anim parameters as last set (only changes are sent)
  float sentPace = -1, sentGait = -1;
  int sentFlags = -1;
};
CreatureRt& lifeCreatureRt(Creature& c);   // made on first use (life_fauna.cpp)
double lifeTakePoseMs();                   // pose layer time since the last call, all threads (life_anim.cpp)
void lifeNoteGenerated(bool creature, double ms);   // generation timing (any thread)
bool lifeIsNight(const Scene& sc, dvec3 worldPos);   // the sun under this point's horizon
}  // namespace kosmos
