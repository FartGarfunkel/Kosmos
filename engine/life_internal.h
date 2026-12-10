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

}  // namespace lifeimpl
}  // namespace kosmos
