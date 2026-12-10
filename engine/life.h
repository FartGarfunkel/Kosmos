// life.h: procedural life. Plants and creatures are generated from a world's seed and a stable key, so the same
// species grows in the same places on every machine, in every session, and a save or a network message only needs
// the key. registerLife() (Engine::init) adds everything below.
//  - Climate (life_flora.cpp): a world's climate read from its terrain (palette, snow line, sea), atmosphere and
//    gravity, and the local biome (temperature, moisture) anywhere on it: latitude, altitude, a seeded moisture field.
//  - Flora (life_flora.cpp): species "<form>:<seed>" (tree, conifer, palm, bush, cactus, succulent, alien, grass,
//    flower, fern, mushroom, crystal) grown into meshes: trunks and limbs from DokuQuest's tree grower, crowns of leaf
//    clusters, fronds, ribbed columns, rosettes, bulbs and tendrils; a simpler LOD; per-vertex wind weights; colours
//    from the climate. They render through Scatter (kind Flora, `species`: tiles, instancing, wind, shadows,
//    colliders), or one at a time through the Plant component. A world's palette (lifeFloraPalette) picks species
//    that suit its climate; each species has a biome niche Scatter checks at every candidate point.
//  - Creatures (life_creature.cpp): body plans (biped, quadruped, hexapod, serpent, flyer, swimmer) from a seed: a
//    skeleton, a skinned body lofted along it, a patterned skin, and animation clips baked by a gait generator (idle,
//    walk, run, fly, glide, swim, attack, eat, hurt, die). A creature is the model "life:creature/<seed>/<plan>" (an
//    asset provider, assets.h), so MeshRenderer, Animator (data/life/creature.animgraph.json: speed and turn fill
//    themselves from motion), FootIK and Ragdoll use it like any glTF model.
//  - SpringChain (life_anim.cpp): tails, necks, ears and antennae that lag and swing (Godot's spring bone verlet),
//    a procedural pose layer (anim.h); creatures also lean into turns and turn their heads toward what they watch.
//  - Creature and Fauna (life_fauna.cpp): a Creature (species, temperament, herd) runs on the kits: Perception,
//    Brain (data/ai/life_*.xml), Health, NavAgent for walkers, its own steering for flyers (circle, swoop, land) and
//    swimmers (kit::waterAt). Fauna on a terrain spawns creatures round players from a deterministic grid of cells
//    (species by region and biome, herds, day/night) and removes them far away; only changes are saved (killed cells
//    in Fauna, tamed creatures as entities). The server spawns; clients see the replicated entities.
// Commands: life.flora, life.creature, life.spawn, life.populate, life.climate, life.stats. Editor panel "Life".
#pragma once
#include "world.h"

namespace kosmos {

// ---- climate and biomes -------------------------------------------------------------------------------------------
struct Climate {
  float temperature = 0.5f;          // 0 frozen .. 0.5 temperate .. 1 scorching
  float moisture = 0.5f;             // 0 desert .. 1 wet
  float alien = 0;                   // 0 Earth-like greens .. 1 strange hues
  float life = 1;                    // 0 barren .. 1 lush (air and water)
  float gravity = 9.81f;             // m/s2 at the surface
  vec3 leaf{0.30f, 0.42f, 0.16f};    // the world's living colour (its palette's grass)
  vec3 soil{0.36f, 0.26f, 0.16f}, rock{0.42f, 0.40f, 0.38f}, sand{0.76f, 0.68f, 0.48f};
  vec3 sky{0.18f, 0.42f, 1.0f};      // atmosphere colour (alien plants pick accents from it)
  bool ocean = true, flat = false;
  float seaLevel = 0, snowLine = 170, maxHeight = 320;
  double radius = 2000;
  u64 seed = 1;
};
Climate lifeClimate(const PlanetParams& p);               // from the terrain alone (any thread)
Climate lifeClimateOf(const Scene& sc, u32 terrainEntity); // + its atmosphere and gravity (main thread)
struct BiomeSample {
  float temperature = 0.5f, moisture = 0.5f;   // 0..1, like Climate
  float altitude = 0;                          // metres above the base surface
};
BiomeSample lifeBiomeAt(const PlanetGen& gen, const Climate& c, dvec3 p);   // p terrain-local, on the ground
const char* lifeBiomeName(const BiomeSample& b);                            // "desert", "rainforest", ...
float lifeNicheFit(const BiomeSample& b, vec2 temp, vec2 moist);            // 0..1: centre and half-width of a niche

// ---- flora --------------------------------------------------------------------------------------------------------
enum class FloraForm : u8 { Tree, Conifer, Palm, Bush, Cactus, Succulent, Alien, Grass, Flower, Fern, Mushroom, Crystal, Count };
const char* floraFormName(FloraForm f);
struct FloraSpecies {
  std::string id;                    // "tree:1234": what scenes, saves and the network keep
  FloraForm form = FloraForm::Tree;
  u64 seed = 1;
  std::string name;                  // a made-up name for the panel
  float height = 5;                  // metres at scale 1
  vec2 temp{0.5f, 0.3f}, moist{0.5f, 0.35f};   // biome niche: centre, half-width
  vec3 leaf{0.3f, 0.45f, 0.15f}, bark{0.35f, 0.25f, 0.17f}, accent{0.9f, 0.3f, 0.4f};
  // how it scatters (lifeFloraLayer copies these into a Scatter layer)
  float density = 0.004f, maxDistance = 500, lodDistance = 90, fadeStart = 0.85f;
  float clump = 0, clumpThreshold = 0;   // noise clumps (m, -1..1)
  float scaleMin = 0.8f, scaleMax = 1.25f, alignToNormal = 0.05f, sink = 0.2f, maxSlope = 30, wind = 0.4f;
  bool shadows = true;
  ScatterCollider collider = ScatterCollider::None;
  float colliderRadius = 0.3f, colliderHeight = 4;
};
bool lifeFloraParse(const std::string& id, FloraForm& form, u64& seed);
std::string lifeFloraId(FloraForm form, u64 seed);
FloraSpecies lifeFloraSpecies(const std::string& id, const Climate& c);   // false-proof: unknown ids become a bush
// grow its mesh (lo: the simpler LOD for distance); trisOut: triangles made. Any thread.
void lifeFloraMesh(const FloraSpecies& s, bool lo, WMesh& out);
void lifeFloraLayer(Scatter& layer, const FloraSpecies& s);   // a Scatter layer's rules from the species (kind Flora)
// species that suit a world: trees and bushes to grass and flowers, by its climate (count ~ richness)
std::vector<std::string> lifeFloraPalette(const Climate& c, int richness = 10);

// One plant on its own (previews, gardens, prefabs): drawn like scattered ones, with a static collider while playing.
struct PlantRt;
struct Plant : Component {
  static constexpr const char* TYPE = "Plant";
  const char* typeName() const override { return TYPE; }
  std::string species = "tree:1";
  bool castShadows = true;
  bool collide = true;               // trunks and cacti block players while playing
  float wind = 1;
  std::shared_ptr<PlantRt> rt;
  void onEdited(Scene&, const Field&) override { rt.reset(); }
  void onRemove(Scene&) override;
  void update(Scene&, double dt) override;
};

// ---- creatures ----------------------------------------------------------------------------------------------------
enum class BodyPlan : u8 { Biped, Quadruped, Hexapod, Serpent, Flyer, Swimmer, Count };
const char* bodyPlanName(BodyPlan p);
enum class Temperament : u8 { Passive, Skittish, Territorial, Predator, Herd, Count };
const char* temperamentName(Temperament t);
enum class CreatureMedium : u8 { Ground, Air, Water };

struct CreatureSpecies {
  u64 seed = 1;
  BodyPlan plan = BodyPlan::Quadruped;
  std::string name;                  // a made-up name
  std::string path;                  // its model: "life:creature/<seed>/<plan>"
  float height = 1;                  // metres to the top of the back/head at scale 1
  float length = 1;                  // nose to tail
  float mass = 60;                   // kg
  float walkSpeed = 1.4f, runSpeed = 5;   // m/s at scale 1
  float hipHeight = 0.6f;            // the pelvis over the ground (FootIK reach)
  Temperament temperament = Temperament::Passive;
  bool herbivore = true, nocturnal = false;
  int herdMin = 1, herdMax = 1;
  float health = 60, damage = 8, sight = 20, hearing = 15;
  vec2 temp{0.5f, 0.35f}, moist{0.5f, 0.4f};   // biome niche (centre, half-width)
  float cruiseHeight = 0;            // flyers: metres above ground they circle at
  // rig names the components need
  std::string feet;                  // FootIK legs ("leg0_foot leg1_foot ...")
  std::string springs;               // SpringChain chains ("tail0 tail1 tail2; ear_l; ...")
  std::string head = "head";
  int bones = 0, triangles = 0;
  double genMs = 0;                  // how long the model took to build (filled by the provider)
};
std::string lifeCreaturePath(u64 seed, BodyPlan plan);
bool lifeCreatureParsePath(const std::string& path, u64& seed, BodyPlan& plan);
BodyPlan lifeCreaturePlanOf(u64 seed);                        // the plan a seed picks by itself
CreatureSpecies lifeCreatureSpecies(u64 seed, BodyPlan plan);  // any thread, deterministic
CreatureSpecies lifeCreatureSpecies(u64 seed);                 // with its own plan

// tails, necks, ears and antennae that swing behind the motion (Godot's spring bones)
struct SpringChainRt;
struct SpringChain : Component {
  static constexpr const char* TYPE = "SpringChain";
  const char* typeName() const override { return TYPE; }
  std::string chains;                // "a b c; d e": bones root first, chains separated by ';'
  float stiffness = 3;               // pull back to the animated pose (1/s)
  float drag = 0.35f;                // 0..1 of the velocity lost each step
  float gravity = 0.4f;              // m/s2 of droop
  float lodDistance = 70;            // metres from the camera beyond which it rests
  std::shared_ptr<SpringChainRt> rt;
  void onEdited(Scene&, const Field&) override { rt.reset(); }
};

struct CreatureRt;
struct Creature : Component {
  static constexpr const char* TYPE = "Creature";
  const char* typeName() const override { return TYPE; }
  u64 species = 1;                   // the species seed (its model, rig and behaviour come from it)
  BodyPlan plan = BodyPlan::Quadruped;
  Temperament temperament = Temperament::Passive;
  u64 herd = 0;                      // creatures with the same herd move together (0 = none)
  bool leader = false;               // the one the herd follows
  dvec3 home{0};                     // terrain-local point it keeps near (wander, territory, circling)
  float homeRadius = 25;
  CreatureMedium medium = CreatureMedium::Ground;   // where it is now (replicated: clients animate from it)
  bool tamed = false;                // kept and saved; follows its owner
  u32 owner = 0;                     // who tamed it
  u64 spawnKey = 0;                  // the Fauna cell slot it came from (0: placed by hand)
  std::string state;                 // read-only: what it is doing
  std::shared_ptr<CreatureRt> rt;
  void update(Scene&, double dt) override;
  void onRemove(Scene&) override;
};

struct FaunaRt;
struct Fauna : Component {           // on a terrain (or under one): creatures round players
  static constexpr const char* TYPE = "Fauna";
  const char* typeName() const override { return TYPE; }
  bool enabled = true;
  u64 seed = 0;                      // mixed with the terrain's seed (0 = the terrain's alone)
  int species = 8;                   // roster size: how many species live on this world
  float density = 1;                 // groups per spawn cell, scaled by the biome (0..4)
  float cellSize = 64;               // metres: one spawn cell (a group or a herd at most)
  float spawnRadius = 90;            // metres round players where creatures exist
  float despawnRadius = 130;         // metres: removed beyond (with hysteresis)
  int maxCreatures = 80;             // per world, nearest cells first
  bool flyers = true, swimmers = true;
  bool dayNight = true;              // nocturnal species come out at night, the others by day
  bool inEditor = false;             // spawn in the editor too (previews); otherwise only while playing
  // read-only
  int alive = 0, cells = 0;
  double spawnMs = 0;
  std::vector<u64> killed;           // saved: cells' creatures that died (they don't come back)
  std::shared_ptr<FaunaRt> rt;
  void update(Scene&, double dt) override;
  void onRemove(Scene&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};
// the species living on a world (roster order is fixed by the seed); plans and temperaments vary
std::vector<u64> lifeFaunaRoster(const Climate& c, u64 seed, int count);
// make one creature (a child of the terrain at a terrain-local point); returns the entity
u32 lifeSpawnCreature(Scene& sc, u32 terrain, dvec3 local, u64 speciesSeed, int plan = -1, float scale = 1, u64 herd = 0);

// ---- stats ---------------------------------------------------------------------------------------------------------
struct LifeStats {
  int creatures = 0, plants = 0, floraLayers = 0, faunaComponents = 0;
  int species = 0;                   // creature species built (models)
  double creatureMs = 0;             // last frame: Creature updates (steering, herds, medium, anim parameters)
  double springMs = 0;               // last frame: spring chains + lean/look (all threads, summed)
  double faunaMs = 0;                // last frame: spawning and despawning
  double floraGenMs = 0, creatureGenMs = 0;   // average generation time per species
  int floraGenerated = 0, creatureGenerated = 0;
};
LifeStats lifeStats();

void registerLife();                 // Engine::init: components, providers, pose layers, behaviour nodes, commands, panel

// internal, shared by the life_*.cpp files
void lifeRegisterFlora();
void lifeRegisterCreatures();
void lifeRegisterAnim();
void lifeRegisterFauna();
void lifeRegisterPanel();
LifeStats& lifeStatsMut();

}  // namespace kosmos
