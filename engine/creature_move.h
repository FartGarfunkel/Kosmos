// creature_move.h: (polishA) moving imported creature models (creature_move.cpp): PSX animals and monsters, spiders,
// anything with a skeleton and idle / walk / run clips, not only the engine's generated creatures (life_*).
//  CreatureMover: steers the entity toward a target (a point or an entity) at its speed and keeps it on what is under
//  it, turning the body to that surface; picks the idle / walk / run clip by how fast it actually goes (and scales
//  the clip's speed); adds FootIK (feet planted with locking and step planning, the hips lowered, the body tilted along
//  the ground for four or more legs) when it has legs.
//   - ground (default): "down" is gravity (the planet's centre, or the world's -Y); the body leans with the slope.
//   - crawl: "down" is the surface under the creature itself: spiders and crawlers walk up walls and along ceilings,
//     wrapping round outside edges (a probe past the front edge finds the face round the corner) and climbing into
//     inside corners (a probe ahead finds the wall). With nothing under it, it falls (and lands on whatever it hits).
//     Its steering follows the surfaces: the way to the target, flattened onto the surface it is on, so it climbs what
//     is in the way (crawlers need no navmesh: every surface is walkable).
//  Surfaces: physics colliders in play (terrain near players, voxel grids, models with a RigidBody), else the terrain.
//  Legs: found by name (foot / ankle / hand / paw / hoof bones near the ground), or the model's .import.json
//  "rig": {"legs": "upper lower foot; ...", "pelvis": "hips"} (one leg's three bones, legs separated by ;).
// Console (and Lua through run()): creature.go <entity> <x y z | entity> [run], creature.stop <entity>,
// creature.info <entity>, creature.crawl <entity> [on|off].
#pragma once
#include "scene.h"

namespace kosmos {

struct CreatureMover : Component {
  static constexpr const char* TYPE = "CreatureMover";
  const char* typeName() const override { return TYPE; }
  bool crawl = false;          // walls and ceilings (its own "down" is the surface under it)
  float speed = 1.4f;          // walking, m/s
  float runSpeed = 3.5f;       // running (creature.go ... run), m/s
  float turnRate = 220;        // degrees per second
  float align = 0.6f;          // ground mode: 0 upright, 1 the body lies along the slope
  float height = 0;            // the entity's origin above the surface (0: at it, as models are made)
  float size = 0;              // metres: its body length for the probes (0: the model's bounds)
  float clipSpeed = 0;         // m/s at which the walk clip plays at its own pace (0: measured from the clip's feet)
  std::string idleClip = "idle", walkClip = "walk", runClip = "run";
  bool footIK = true;          // add FootIK (feet on the ground) when the model has legs
  bool forwardMinusZ = false;  // the model faces -Z (glTF models usually face +Z)
  // orders (also saved: a creature heading somewhere keeps going after a load)
  bool going = false, running = false;
  dvec3 target{0};             // world position
  u32 follow = 0;              // an entity to go to (0: target)
  float arrive = 0.6f;         // metres: close enough
  // runtime
  dvec3 up{0}, fwd{0};         // world
  bool onSurface = false;
  double fallSpeed = 0;
  float moved = 0;             // m/s actually moved (clip choice)
  std::string clipNow;
  int transitions = 0;         // surface changes (crawl): walls climbed, edges wrapped
  dvec3 settledUp{0};
};

bool creatureSurfaceUp(const Entity& e, dvec3& up);   // a crawling creature's own up (FootIK and the pose rays)
void registerCreatureMover();

}  // namespace kosmos
