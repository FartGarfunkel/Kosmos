// worldgen.h: data-driven world generation (biomes, strata, ores, caverns, cave biomes, structures) for planets and
// flat worlds. The GAME defines the content; the engine runs it:
//   data/biomes.json                 engine defaults (procedural flora, so worlds without game data look alive)
//   projects/<p>/data/biomes/*.json  the game's: same keys; a biome/ore/structure/layer with a known name replaces the
//                                    default one, new names are added; "replace": true drops the engine defaults
// One file format (every key optional):
//   "materials":  [ {material json (data/materials.json keys) + "ground": "grass|rock|sand|snow|deeprock"} ]
//   "biomes":     [ {"name", "temperature": [centre, width], "humidity": [c, w], "altitude": [lo, hi], "weight",
//                    "ground": {"top", "sub", "shore", "snow"} (material names), "colors": {"grass", "soil", "sand", "snow", "rock"}
//                    (auto materials "<biome>.top"/".shore"/... when colours are given), "shape": {"hills", "mountains",
//                    "dunes", "offset", "flatten"}, "scatter": [layer...]} ]
//   scatter layer: {"kind": "grass|flower|bush|tree|conifer|palm|cactus|rock|log|fern|mushroom|crystal|model",
//                   "flora": form (procedural species), "models": [glTF or prefab paths], "density" (per m2),
//                   "maxDistance", "fadeStart", "cluster" (metres) + "clusterThreshold", "slope": [min, max] deg,
//                   "altitude": [lo, hi], "scale": [min, max], "randomYaw", "align", "sink", "tint", "collider":
//                   "none|trunk|sphere|box", "wind" (sway 0..1), "stiffness", "shadows", "tree": {Tree component fields}}
//   "strata":     [ {"material", "from": metres under the ground, "jitter"} | {"material", "core": fraction of radius} ]
//   "ores":       [ {"name", "material", "depth": [lo, hi], "size" (m), "shape": "blob|vein", "rarity" 0 common..1 rare,
//                    "tiers": [lo, hi], "biomes": {"desert": 2.0}} ]
//   "caveBiomes": [ {"name", "depth": [lo, hi], "region" (metres), "share" 0..1, "scatter": [layer...]} ]
//   "structures": [ {"name", "placement": "surface|underground", "spacing" (m), "chance", "depth": [lo, hi],
//                    "biomes": [names], "tiers": [lo, hi], "prefab", "size": [x, y, z], "pad" (m: flattened ground),
//                    "rooms": [{"prefab", "size": [x,y,z] (2 m grid), "doors": [[x,y,z,dir]...], "weight", "max"}],
//                    "roomCount": [lo, hi], "event"} ]
// PlanetParams::tier picks a planet's ores and structures (Starbound-style tiers); PlanetParams::biomes filters the set.
#pragma once
#include "planet.h"

#include <functional>

namespace kosmos {

class Scene;

struct WgScatter {   // one scatter layer of a biome or cave biome (becomes engine-owned Scatter layers)
  std::string kind = "grass", flora;
  std::vector<std::string> models;
  float density = 1, maxDistance = 60, fadeStart = 0.6f, lodDistance = 25;
  float cluster = 0, clusterThreshold = 0, clusterFalloff = 0.3f;
  vec2 slope{0, 35}, altitude{-1e4f, 1e4f}, scale{0.8f, 1.25f};
  bool randomYaw = true, shadows = false, hasShadows = false;
  float align = 0.5f, sink = 0.03f;
  vec3 tint{1};
  float colorVariation = 0.15f;
  std::string collider;          // "" = the kind's default
  float colliderRadius = 0.3f, colliderHeight = 5, wind = -1, stiffness = 0;
  json tree;                     // trees: Tree component fields (felling); null = not choppable
  json raw;                      // the entry as written
};
struct WgBiome {
  std::string name;
  vec2 temperature{0.5f, 0.2f}, humidity{0.5f, 0.2f}, altitude{-1e4f, 1e4f};
  float weight = 1;
  bool beach = false;            // lives at the shore (altitude window round the sea)
  u8 top = 1, sub = 1, shore = 3, snow = 4;   // material ids
  float hills = 1, mountains = 1, dunes = 0, offset = 0, flatten = 0;
  std::vector<WgScatter> scatter;
};
struct WgStratum { u8 material = 2; float from = 0, jitter = 3, core = 0; };
struct WgOre {
  std::string name;
  u8 material = 2;
  vec2 depth{2, 100};
  float size = 3, rarity = 0.5f;
  bool vein = false;
  ivec2 tiers{1, 99};
  std::vector<std::pair<std::string, float>> biomes;
};
struct WgCaveBiome {
  std::string name;
  vec2 depth{8, 200};
  float region = 120, share = 0.5f;
  std::vector<WgScatter> scatter;
};
struct WgRoom {
  std::string prefab;
  ivec3 size{8, 4, 8};           // metres, multiples of 2
  std::vector<ivec4> doors;      // x, y, z (metres from the room's min corner, on its faces) + dir 0..3 (+x -x +z -z)
  float weight = 1;
  int max = 99;
};
struct WgStructure {
  std::string name, prefab, event;
  bool underground = false;
  float spacing = 400, chance = 0.5f, pad = 0;
  vec2 depth{20, 60};
  vec3 size{8, 5, 8};
  std::vector<std::string> biomes;
  ivec2 tiers{1, 99};
  std::vector<WgRoom> rooms;
  ivec2 roomCount{4, 8};
};

struct WorldgenData {
  std::vector<WgBiome> biomes;
  std::vector<WgStratum> strata;
  std::vector<WgOre> ores;
  std::vector<WgCaveBiome> caveBiomes;
  std::vector<WgStructure> structures;
  u64 version = 0;
  int find(const std::string& biome) const;
};
std::shared_ptr<const WorldgenData> worldgenData();   // the current set (any thread)
void worldgenReload();                                 // read the files again; terrains and layers regenerate
u64 worldgenVersion();

// A placed structure (deterministic from the terrain seed and its region cell). Boxes are in the structure's frame:
// origin at `pos` (terrain-local), axes `rot` (y = up there).
struct WgPlaced {
  int def = -1;
  u64 id = 0;                    // stable: hash of the seed, the definition and the cell
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  struct Room { vec3 lo, hi; int room = -1; };   // carved boxes (a single prefab: one box of `size`)
  std::vector<Room> rooms;
  float radius = 0;              // reach of its boxes from pos
};

// The biome at a point (terrain-local, on or near the ground)
struct BiomeHit {
  int biome = -1, second = -1;   // indices in worldgenData()->biomes (-1: none)
  float blend = 0;               // 0 all `biome` .. 0.5 halfway to `second`
  float temperature = 0, humidity = 0;
};
BiomeHit biomeAt(const PlanetGen& gen, dvec3 p);
json worldgenBiomeJson(const PlanetGen& gen, dvec3 p);   // {name, second, blend, temperature, humidity}; null: no biomes
std::string materialName(u8 m);

// structures spawned near players (worldgen_struct.cpp): root entity (tagged "structure", "structure:<name>"), the
// definition's name, its stable id, and whether this is the first time this session (loot, creatures)
void worldgenOnStructure(std::function<void(Scene&, u32 root, const std::string& name, u64 id, bool first)> fn);
std::string wgAssetPath(const std::string& p);   // project-relative data paths -> what the asset cache reads

void registerWorldgen();   // commands (biome.*, worldgen.*), the biome scatter manager, structures, trees

}  // namespace kosmos
