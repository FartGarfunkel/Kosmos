// streaming.h: no loading screens (docs/audit/B_world.md §6). One place that knows where things must be ready:
//  - Sources: local players (their cameras drive detail, their characters drive colliders), remote players on a server,
//    StreamAnchor components (quest areas, a portal's far side, a landing site, the road ahead), and look-ahead points
//    (pos + vel x 0.6 s for colliders; the terrain itself requests detail ~2.5 s ahead of fast viewers).
//  - Budgets per frame: terrain GPU uploads (ms), entity instantiation (ms), the world store's scene capture (ms);
//    disk IO runs on the world store's IO thread, generation and baking on jobs.
//  - Readiness gates instead of screens: ready(frame, pos, radius) is true when the level-0 ground (and its colliders
//    when physics runs) round the point exists and no baked chunk there is still on disk or on the server. hold(entity)
//    keeps a character where it is (no falling, no "inside the ground" rescue on ground that is not loaded yet) until
//    the ground under it is ready; spawn, save loads, world loads, joins and teleports use it.
//  - Additive loads: loadAdditive() parses a scene file on a job and instantiates its entities into the live scene in
//    slices (interiors, dungeons, prefab districts) under one root; unload by destroying the root. No Scene::clear().
#pragma once
#include <functional>

#include "core.h"

namespace kosmos {

class Scene;
class Character;

struct StreamBudgets {
  double terrainUploadMs = 3.0;    // terrain meshes uploaded per frame, all terrains together (planet.cpp applyResults)
  double instantiateMs = 1.5;      // entities made per frame by additive loads
  double captureMs = 1.5;          // a world save's scene capture per frame (world::options().sliceMs)
  double holdSeconds = 15.0;       // the longest a hold waits for the ground before letting go
  double colliderRadius = 14.0;    // ground a held character needs round it
};

namespace streaming {
StreamBudgets& budgets();
bool ready(u32 frame, dvec3 localPos, double radius);            // the ground round a point is here (see above)
void hold(u32 entity, const char* why = "");                     // until ready (or budgets().holdSeconds)
bool held(u32 entity);
// a prop's dynamic body (RigidBody / Grid in the physics frame): kept still where it is, with colliders built round it,
// until the ground there is in (Play start does this for every such body whose ground is not ready)
void holdBody(u32 entity, const char* why = "");
// called by Engine::updatePlay for each character after the physics step: true = it is held (pinned where it was)
bool pinCharacter(u32 entity, Character& c);
// a scene file's entities into the live scene, under a new root at `pos` in `parent`'s frame, a few per frame
// (budgets().instantiateMs). done(rootId) on the main thread when every entity is in (0 if the file was unreadable).
void loadAdditive(const std::string& path, u32 parent, dvec3 pos, std::function<void(u32 root)> done = nullptr);
json stats();
void update(double dt);   // per frame (engine update hook): sources, holds, additive loads
// more that must be in before ready() says yes (a world store's entity cells round the point)
void setReadyCheck(std::function<bool(u32 frame, dvec3 localPos)> fn);
}  // namespace streaming

void registerStreaming();   // StreamAnchor component, update hook, stream.* commands

}  // namespace kosmos
