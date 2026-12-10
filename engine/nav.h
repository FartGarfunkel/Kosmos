// nav.h: navigation for NPCs. Recast/Detour work behind this header (no Recast, Detour or Jolt types here).
//  - Navigation meshes are built at runtime in tiles from what is really walkable: the terrain's LOD0 surface (meshed
//    on demand from the field, loaded or not), static building grids and static props. Tiles are built on the job
//    pool round active agents (and wherever game code asks: navRequestArea), dropped when nobody needs them, and
//    rebuilt when the terrain is edited or a grid changes there. Worlds are endless: only the areas in use have a mesh.
//  - Frames: everything is in a terrain entity's local frame (agents are children of the terrain, like players).
//    A navmesh "region" is a float-precision navmesh in a local frame of that terrain. Flat worlds (y up): large
//    regions (re-anchored every few km). Round planets: regions in local tangent frames, a few hundred metres across,
//    whose "up" is the planet's radial direction at their centre; an agent leaving one is handed to a region anchored
//    where it is. Limits on planets: a path never crosses regions (long trips go leg by leg as the agent re-anchors),
//    slopes are measured against the region's up (off by up to radius/R radians at its edge, ~8 deg at 300 m on a 2 km
//    planet), and one agent size per world (the build settings; "auto" takes the biggest agent).
//  - NavAgent: a component that walks its entity over the mesh with DetourCrowd (path following, steering, local
//    avoidance): Idle, MoveTo a point, Follow an entity, Wander round where it started, Patrol a list of points.
//    Agents are kinematic (no physics body yet). The entity's pos is the agent's FEET (frame-local).
//  - Agent sizes: each size class has its own navmeshes (Human: the build settings, Large: big creatures ~1.1 m radius,
//    Vehicle: ~1.7 m, low climb and slope), so a big agent routes round a gap a small one walks through.
//  - Links (Detour off-mesh connections): NavLink components (jump, drop, ladder, door: start at the entity, end at
//    `end`), every Ladder component (foot to top), and drop/jump links found by themselves at ledges while a tile builds
//    (down to dropMax, back up when within jumpUp). Agents cross them along a short arc.
//  - Moving obstacles: static and kinematic bodies (doors) are baked where they are and re-baked when they move;
//    dynamic bodies count once they come to rest.
//  - Grids and tilemaps: navGridPath (A* on any 2D grid), navTilemapPath (a Tilemap's non-solid cells).
// All positions below are dvec3 in the frame (terrain entity) local coordinates. Main thread only.
#pragma once
#include "scene.h"

namespace kosmos {

enum class NavMode : u8 { Idle, MoveTo, Follow, Wander, Patrol };
enum class NavSize : u8 { Auto, Human, Large, Vehicle };   // Auto: by the agent's radius (<= 0.6 Human, <= 1.4 Large)
enum class NavLinkKind : u8 { Jump, Drop, Ladder, Door };
constexpr int NAV_SIZES = 3;   // Human, Large, Vehicle navmeshes

// An off-mesh link agents may take: from the entity's place to `end` (in the entity's own space)
struct NavLink : Component {
  static constexpr const char* TYPE = "NavLink";
  const char* typeName() const override { return TYPE; }
  NavLinkKind kind = NavLinkKind::Jump;
  vec3 end{0, 0, 2};
  bool bidirectional = true;
  float radius = 0.6f;             // how near its ends an agent must be to take it
  bool enabled = true;
  void draw(const Scene&, const WorldXf& xf, FrameScene& fs) const override;   // (nav.debug: the link as a line)
};

struct NavAgentRt;   // runtime state (crowd slot, region, timers): engine-internal

struct NavAgent : Component {
  static constexpr const char* TYPE = "NavAgent";
  const char* typeName() const override { return TYPE; }
  NavMode mode = NavMode::Wander;
  float speed = 3.0f;              // m/s
  float acceleration = 10.0f;      // m/s^2
  float radius = 0.4f;             // m (avoidance; the mesh is built for the build settings' radius)
  float height = 1.8f;             // m
  float maxClimb = 0.45f;          // step height, m
  float maxSlope = 45.0f;          // degrees
  dvec3 target{0};                 // MoveTo: where to go (frame-local)
  u64 targetEntity = 0;            // Follow: whom to follow
  float arrivalDistance = 0.6f;    // MoveTo/Follow/Patrol: close enough (Follow: keeps this distance)
  float wanderRadius = 12.0f;      // Wander: how far from where it started
  float pause = 1.5f;              // Wander/Patrol: seconds to wait at each point
  std::string patrol;              // Patrol: "x y z; x y z; ..." frame-local points, visited in a loop
  bool avoidance = true;           // steer round other agents
  NavSize size = NavSize::Auto;    // which navmesh it walks (agents of other sizes have their own)
  // read-only state (not saved)
  bool arrived = false;            // reached its MoveTo/Follow target (cleared when the target changes)
  int arrivals = 0;                // counts arrivals (MoveTo, Follow, each patrol point)
  std::string status;              // what it is doing / waiting for
  NavAgentRt* rt = nullptr;

  NavAgent();
  ~NavAgent() override;
  void update(Scene&, double dt) override;   // the first agent each frame steps every crowd (see agents.cpp)
};

// ---- events: dispatched once per frame, after the scene updates (safe to create/destroy entities) ------------------
enum class NavEventKind : u8 { Arrived, PatrolPoint, Unreachable };
struct NavEvent {
  u32 agent = 0;
  NavEventKind kind = NavEventKind::Arrived;
  dvec3 pos{0};                    // where the agent is (frame-local)
};
// The callback lives as long as the module that registered it (a game module's are dropped when it reloads).
void navOnEvent(std::function<void(const NavEvent&)> fn);

// ---- agents -----------------------------------------------------------------------------------------------------------
bool navSetTarget(u32 agent, dvec3 point);                   // MoveTo
bool navFollow(u32 agent, u32 target, float distance = 1.5f);
bool navWander(u32 agent, float radius);                     // round where it is now
bool navPatrol(u32 agent, const std::vector<dvec3>& points);
bool navStop(u32 agent);                                     // Idle
u32 navFrameOf(u32 entity);                                  // the Terrain entity an entity lives on (0 if none)

// ---- queries ------------------------------------------------------------------------------------------------------
// They see the tiles built so far. A query where no tiles exist yet asks for them (built in the background) and fails
// this time; call navRequestArea() ahead (a level start, a quest area) to have them ready.
bool navFindPath(u32 frame, dvec3 from, dvec3 to, std::vector<dvec3>& out, bool* partial = nullptr, NavSize size = NavSize::Human);
int navSizeIndex(NavSize s, float radius = 0.4f);   // 0 Human, 1 Large, 2 Vehicle (Auto: by radius)
bool navRaycast(u32 frame, dvec3 from, dvec3 to, dvec3* hit = nullptr);   // true if a straight walk is blocked
bool navClosestPoint(u32 frame, dvec3 p, dvec3& out, float searchRadius = 4.0f);
bool navRandomPoint(u32 frame, dvec3 center, float radius, dvec3& out);     // reachable from center
// slide from a point toward another over the mesh, stopping at its edges (formations, knockback): reachable from `from`
bool navMoveAlong(u32 frame, dvec3 from, dvec3 to, dvec3& out);
void navRequestArea(u32 frame, dvec3 center, float radius, double keepSeconds = 30, NavSize size = NavSize::Human);
bool navAreaReady(u32 frame, dvec3 center, float radius);                  // every tile there is built

struct NavStats {
  int regions = 0, tiles = 0, polys = 0, queued = 0, building = 0, wanted = 0;
  int agents = 0, agentsMoving = 0, agentsWaiting = 0;
  int tilesBuilt = 0;              // since start
  double lastBuildMs = 0, avgBuildMs = 0, maxBuildMs = 0;   // one tile, on a worker (terrain meshing + Recast)
  double lastRecastMs = 0;         // of which Recast/Detour
  double avgTerrainMs = 0, avgRecastMs = 0;   // per tile: meshing terrain chunks (cache misses), Recast/Detour
  int lastChunks = 0, lastMeshed = 0;         // terrain chunks the last tile read, and how many were not cached
  double crowdMs = 0, tickMs = 0;  // main thread per frame: crowd steering, all agent logic
  double schedMs = 0;              // main thread per frame: tile scheduling, change watching, adding built tiles
  int cacheChunks = 0;
  size_t cacheBytes = 0;
};
NavStats navStats();

// A* on a 2D grid (tile games, board games, rooms): `walkable(cell)` says which cells can be entered; diagonal moves
// don't cut corners. out: the cells from `from` to `to` (both included). false: no way (out: toward the nearest reached).
bool navGridPath(ivec2 from, ivec2 to, const std::function<bool(ivec2)>& walkable, std::vector<ivec2>& out, bool diagonal = true, int maxNodes = 200000);
// the same over a Tilemap entity's cells: a cell is walkable when its tile is empty or not solid
bool navTilemapPath(u32 tilemap, ivec2 from, ivec2 to, std::vector<ivec2>& out, bool diagonal = true);

void registerNavComponents();      // Engine::init: the NavAgent component, nav.* commands, the Navigation panel

}  // namespace kosmos
