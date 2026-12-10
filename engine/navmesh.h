// navmesh.h: the engine-internal side of navigation, shared by nav.cpp (regions, tiles, building, queries, mesh debug
// drawing) and agents.cpp (NavAgent, crowds, behaviours, events, commands, the Navigation panel). It includes Detour:
// never include it from kosmos.h (game code uses nav.h).
#pragma once
#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "nav.h"

namespace kosmos::navi {

// Build settings (the Navigation panel edits them; saved in settings()["nav"]).
constexpr int MAX_AGENTS_PER_REGION = 512;   // one DetourCrowd per region

struct Config {
  float cellSize = 0.25f, cellHeight = 0.1f;   // voxelisation of the walkable space (metres)
  float agentRadius = 0.4f, agentHeight = 1.8f, agentClimb = 0.45f, agentSlope = 45.0f;
  bool autoAgent = true;                       // agent size from the agents (biggest radius/height, lowest climb/slope)
  int tileCells = 96;                          // tile side in cells
  float buildRadius = 32.0f;                   // metres of mesh kept round each agent
  float regionRadius = 300.0f;                 // round planets: size of a tangent-frame region
  bool avoidWater = true;                      // ground under the sea (deeper than wading) is not walkable
  float dropMax = 4.0f, jumpUp = 1.2f;         // ledge links: drops down to this, jumps back up within this (0: none)
  int maxJobs = 4;                             // tile builds in flight
  json toJson() const;
  void fromJson(const json& j);
  bool sameGeometry(const Config& o) const { return cellSize == o.cellSize && tileCells == o.tileCells; }
  bool sameBuild(const Config& o) const;
  float tileWidth() const { return tileCells * cellSize; }
};

struct Tile {
  int tx = 0, tz = 0;
  dtTileRef ref = 0;
  int polys = 0;
  bool queued = false;
  u64 want = 1, built = 0;      // version wanted / last built (rebuild while built < want)
  double lastWanted = 0;
  float pri = 1e9f;             // this pass: distance to whoever wants it
};

// A navmesh in a local frame of a terrain entity: flat worlds anchor it on the tile grid with y up; planets anchor it
// at a point with y along the radial direction there (a tangent frame).
struct Region {
  int id = 0;
  int size = 0;                              // agent size class (NavSize: 0 Human, 1 Large, 2 Vehicle)
  u32 frame = 0;
  bool sphere = false;
  dvec3 anchor{0};
  dquat rot{1, 0, 0, 0}, irot{1, 0, 0, 0};   // region -> frame, frame -> region
  double radius = 0;                         // agents further than this from the anchor move to another region
  dtNavMesh* mesh = nullptr;
  dtNavMeshQuery* query = nullptr;           // main-thread queries
  dtCrowd* crowd = nullptr;
  std::unordered_map<u64, Tile> tiles;
  double lastUsed = 0;
  int agents = 0;                            // agents in its crowd (agents.cpp counts them each frame)
  vec3 toNav(dvec3 p) const { return vec3(irot * (p - anchor)); }
  dvec3 toFrame(const float* q) const { return anchor + rot * dvec3(q[0], q[1], q[2]); }
  dvec3 toFrame(vec3 q) const { return anchor + rot * dvec3(q); }
  dvec3 up() const { return rot * dvec3(0, 1, 0); }
};

// What agents ask of the tile builder this frame (agents.cpp fills it).
struct Demand {
  int region = 0;
  vec3 pos{0};          // nav coordinates
  float radius = 0;
  bool hasTarget = false;
  vec3 target{0};       // build along the way there too
};

// nav.cpp
Config& settingsConfig();            // what the panel edits
const Config& config();              // in effect (auto agent size applied)
void applySettings();                // after the panel changed settingsConfig(): save, rebuild if needed
Region* regionAt(u32 frame, dvec3 p, bool create, int size = 0);   // the region holding p (frame-local) for that size
Region* newRegion(u32 frame, dvec3 anchor, int size = 0);           // a fresh one anchored there (planet hand-offs)
Config configFor(int size);                                         // build settings for an agent size class
Region* regionById(int id);
const std::vector<std::unique_ptr<Region>>& allRegions();
bool nearestPoly(Region& r, vec3 p, vec3 halfExt, dtPolyRef& ref, vec3& out);
bool tileBuilt(const Region& r, vec3 p);           // the tile under p (nav coordinates) has been built
const dtQueryFilter& filter();
void rebuildAll();                   // drop every region (agents re-join)
void pinArea(u32 frame, dvec3 center, float radius, double seconds, int size = 0);
void drawMesh(Scene& sc);            // once per frame at most
NavStats& stats();
void init();                         // hooks
bool& showMesh();
bool& showPaths();
bool& showAgents();
bool& simulateInEditor();
float frand();

// agents.cpp
void agentDemands(Scene& sc, std::vector<Demand>& out);
void agentsAutoSize(Config& c);      // only when c.autoAgent
void dispatchEvents();
void tick(Scene& sc, double dt);

}  // namespace kosmos::navi
