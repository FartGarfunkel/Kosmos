// vfx.h: visual effects: GPU particles, weather (rain, snow, storms, dust), volumetric clouds and decals.
//
//  - ParticleEmitter: a GPU particle effect. Shapes (point, sphere, hemisphere, cone, box, circle, mesh surface), rate,
//    rate over distance and bursts; lifetime curves for size, colour and alpha; speed, gravity (the planet's radial
//    pull or the World's gravity: works on round planets), drag toward the wind, curl-noise turbulence, collision with
//    the depth buffer; additive or alpha-blended (sorted back to front), soft, flipbook textures, lit or unlit, world
//    or local space, billboards, velocity-stretched streaks or flat (ground-aligned) quads. Simulated and sorted on the
//    GPU (compute + indirect draw, one draw call for every particle in the scene); 1M particles budget.
//    Presets: fire, smoke, sparks, dust, explosion, magic, rain splash, fountain, snow puff, embers, steam.
//  - Weather: rain, snow, storm or dust round the camera on its world (a planet or a flat world; a radius makes a
//    local zone with a soft edge). Hidden under roofs and in caves (a top-down height map of the scene round the
//    camera); splashes where drops land; wet ground, snow cover, storm haze and lightning. Its wind is the wind field
//    particles drift in (`windAt`).
//  - Clouds: volumetric clouds (ported from DokuQuest): a spherical shell on a round planet, a layer over a flat world
//    (on the flat sky's virtual Earth-sized planet, so they curve under the horizon). Half-resolution raymarch with a
//    temporal reprojection, dual-lobe Henyey-Greenstein phase, Beer-powder, multiple-scattering octaves, lit by the
//    sun through the atmosphere (sunsets colour them, the planet's shadow darkens them), aerial perspective in front,
//    shadows on the ground. Storms (Weather) thicken and darken them.
//  - Decal: a box projected onto whatever is under it (terrain, grids, models), along the entity's -Y: scorch, blood,
//    paint, dirt, cracks... Lit, multiply or emissive. `spawnDecal` places throw-away decals (bullet holes, footprints)
//    without making entities.
//  - Trail: a ribbon behind a moving entity (camera-facing, or an edge along its +Y for weapon swings).
// Textures: built-in procedural ones (see `vfxTextureNames`) or any image path; they share one texture array.
// Console: vfx.spawn <preset> [x y z], vfx.burst, vfx.decal, vfx.weather, vfx.clouds, vfx.stats, vfx.stress...
// Editor: the "Particles" panel (curves, presets, stats) and "Weather & Clouds".
#pragma once
#include "scene.h"

namespace kosmos {

constexpr int VFX_CURVE_KEYS = 8;
struct CurveKey {
  float t = 0;        // 0..1 over the particle's life
  vec4 v{1};          // colour curve: rgb + alpha in w; scalar curves: x
};
struct VfxCurve {      // a few keys, linear in between (the editor drags them)
  std::vector<CurveKey> keys;
  vec4 eval(float t) const;
  json toJson() const;
  void fromJson(const json& j);
};

enum class EmitShape : u8 { Point, Sphere, Hemisphere, Cone, Box, Circle, Mesh };
enum class ParticleBlend : u8 { Additive, Alpha };
enum class ParticleFacing : u8 { Camera, Velocity, Flat };   // Flat: lies across "up" (ripples, ground dust rings)
enum class ParticleSpace : u8 { World, Local };
enum class SubTrigger : u8 { Death, Collision, Both };

struct ParticleEmitter : Component {
  static constexpr const char* TYPE = "ParticleEmitter";
  const char* typeName() const override { return TYPE; }
  // emission
  bool playing = true;           // false: stopped (particles already out finish their lives)
  float rate = 30;               // particles per second
  float ratePerMeter = 0;        // more per metre the emitter moves (trails, tyre smoke)
  int burstCount = 0;            // particles at once when it starts...
  float burstInterval = 0;       // ...and every this many seconds (0 = once)
  float duration = 0;            // seconds; 0 = forever
  bool loop = true;              // start again after duration
  bool autoDestroy = false;      // delete the entity when finished and its particles are gone (one-shot effects)
  int maxParticles = 20000;      // cap (rate is limited so rate x life stays under it)
  // shape
  EmitShape shape = EmitShape::Point;
  float radius = 0.2f;           // sphere / hemisphere / cone base / circle
  float coneAngle = 0.4f;        // radians (half angle)
  vec3 boxSize{1};               // box half extents
  bool fromSurface = false;      // spawn on the shape's surface instead of inside it
  std::string mesh;              // Mesh shape: a glTF path (empty: this entity's MeshRenderer)
  // motion
  float speedMin = 1, speedMax = 2;
  float spread = 0;              // 0 along the shape's direction .. 1 any direction
  float inheritVelocity = 0;     // share of the emitter's own velocity
  float gravityScale = 0;        // 1 = falls like a stone, negative rises
  float drag = 0;                // 1/s: pulls velocity toward the wind
  float windInfluence = 1;       // share of the Weather wind the air carries
  float turbulence = 0;          // curl-noise acceleration (m/s^2)
  float turbulenceScale = 1;     // size of the swirls (m)
  ParticleSpace space = ParticleSpace::World;
  // collision with what the camera sees
  bool collide = false;           // on screen: the depth buffer; off screen: a height map of the ground round the camera
  float bounce = 0.3f, friction = 0.2f;
  float collideKill = 0;         // share of its life a particle loses on each hit (1 = dies)
  // sub-emitter: each particle that dies (and/or hits something) sets off `subCount` particles of another emitter (a
  // child entity named `subEmitter`, usually with rate 0), on the GPU: fireworks, sparks that splash, debris that smokes
  std::string subEmitter;        // the name of the emitter whose particles are made (a child of this entity, else any)
  SubTrigger subTrigger = SubTrigger::Death;
  int subCount = 12;             // particles per event
  float subInherit = 0.3f;       // share of the parent particle's velocity they start with
  // look
  float lifeMin = 1, lifeMax = 2;
  float sizeMin = 0.2f, sizeMax = 0.4f;
  float rotationSpeed = 0;       // radians/s, random sign
  bool randomRotation = true;
  vec3 colorA{1}, colorB{1};     // start colour: random between A and B (times the colour curve)
  float intensity = 1;           // HDR multiplier (fire and sparks above 1 glow and bloom)
  ParticleBlend blend = ParticleBlend::Alpha;
  bool lit = false;              // sun, sky, shadows and nearby lights (smoke, dust); unlit = emissive (fire)
  ParticleFacing facing = ParticleFacing::Camera;
  float stretch = 0;             // Velocity facing: extra length per m/s
  float softness = 0.5f;         // metres over which particles fade into surfaces (0 = hard)
  std::string texture = "soft";  // a built-in name or an image path
  int flipCols = 1, flipRows = 1;
  float flipFps = 0;             // > 0 frames per second, 0 = once over its life, < 0 = one random frame
  VfxCurve sizeCurve, colorCurve, alphaCurve;   // over life: size x, colour rgb, alpha (saved as extra data)
  u64 curveVersion = 1;
  // runtime
  int slot = -1;
  double time = 0, spawnAcc = 0, nextBurst = 0;
  dvec3 lastPos{0};
  bool started = false, finished = false;
  double finishedAt = 0;
  void onAdd(Scene&) override;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
  void restart();                // from the beginning (bursts again)
};

enum class WeatherType : u8 { Clear, Rain, Snow, Storm, Dust };
struct Weather : Component {
  static constexpr const char* TYPE = "Weather";
  const char* typeName() const override { return TYPE; }
  WeatherType type = WeatherType::Rain;
  float intensity = 0.6f;        // 0..1
  float windSpeed = 4;           // m/s
  double windHeading = 0.8;      // radians: 0 = toward +x (east), 90 deg = +z / north of the tangent frame
  float gustiness = 0.3f;        // 0..1 how much the wind varies
  float radius = 0;              // 0: the whole world it is on; else a zone round this entity (metres)...
  float falloff = 200;           // ...fading out over this many metres
  bool wetness = true;           // rain darkens and shines the ground
  bool snowCover = true;         // snow whitens surfaces open to the sky
  float haze = 1;                // extra fog in heavy weather (multiplier)
  bool lightning = true;         // storms flash
};

enum class CloudQuality : u8 { Low, Medium, High };
struct Clouds : Component {
  static constexpr const char* TYPE = "Clouds";
  const char* typeName() const override { return TYPE; }
  float coverage = 0.45f;        // 0 clear .. 1 overcast
  float density = 1;             // how opaque the cloud is
  float altitude = 1500;         // cloud base above the surface / sea level (m)
  float thickness = 1800;        // the layer's depth (m)
  float scale = 6000;            // size of the cloud pattern (m; the noise repeats over 8x this)
  float detail = 0.5f;           // wispy edges 0..1
  float windSpeed = 8;           // m/s: clouds drift (round planets: they circle it)
  double windHeading = 0.8;      // radians
  vec3 tint{1};                  // albedo
  bool shadows = true;           // shade the ground below
  CloudQuality quality = CloudQuality::Medium;
  void onAdd(Scene&) override;   // sizes itself for the planet it is on
};

enum class DecalMode : u8 { Lit, Multiply, Emissive };
struct Decal : Component {
  static constexpr const char* TYPE = "Decal";
  const char* typeName() const override { return TYPE; }
  std::string texture = "scorch";   // built-in name or image path
  vec3 size{2, 1, 2};            // metres: width (x), projection depth (y), length (z); projects along -Y
  vec3 color{1};
  float opacity = 1;
  DecalMode mode = DecalMode::Lit;
  float emissive = 0;            // Emissive mode / glowing edges (HDR)
  std::string normalMap;         // Lit mode: a normal map image (tangent space, +x along the box's x, +y along its -z);
                                 // empty: the texture's own alpha as a height (bump below)
  float bump = 0;                // Lit mode: how much the surface relief bends the light (0: flat; opt-in)
  double angleFade = 1.2;        // radians: surfaces turned further than this from -Y get none
  float fadeIn = 0, lifetime = 0, fadeOut = 1;   // seconds (lifetime 0 = forever)
  int frame = 0;                 // atlas cell for flipbook-style sheets (cols x rows)
  int cols = 1, rows = 1;
  double born = -1;              // scene time it appeared (runtime)
};

enum class TrailMode : u8 { Camera, Edge };
struct Trail : Component {      // a ribbon left behind as the entity moves
  static constexpr const char* TYPE = "Trail";
  const char* typeName() const override { return TYPE; }
  bool emitting = true;
  float lifetime = 0.6f;         // seconds a point lasts
  float width = 0.15f;           // metres (Edge mode: the edge's length along the entity's +Y)
  float widthEnd = 0;            // width at the tail (x width)
  float minDistance = 0.1f;      // a new point every this many metres
  TrailMode mode = TrailMode::Camera;
  vec3 colorStart{1, 0.8f, 0.4f}, colorEnd{1, 0.3f, 0.1f};
  float alphaStart = 1, alphaEnd = 0;
  float intensity = 3;
  ParticleBlend blend = ParticleBlend::Additive;
  std::string texture = "soft";  // its profile across the ribbon
  // runtime: the points (in the frame of the planet it is on) and where it is now
  struct Point { dvec3 a, b; double t; };
  std::vector<Point> points;
  Point head{};
  u32 frame = ~0u;
  void clear();
  void onRemove(Scene&) override { clear(); }
};

// ---- API (engine and game code) ----------------------------------------------------------------------------------
void registerVfx();                                   // components, commands, panels, render hooks (Engine::init)
std::vector<std::string> vfxPresetNames();
// a preset effect at a world point (on the planet under it, upright): returns the new entity (children: one per
// emitter). oneShot presets (explosion, sparks, splash) delete themselves when done.
u32 vfxSpawn(const std::string& preset, dvec3 worldPos, u32 parent = 0);
bool vfxApplyPreset(ParticleEmitter& pe, const std::string& preset, int part = 0);   // one emitter of a preset
void vfxBurst(u32 entity, int count);                 // extra particles now (every emitter in the entity's subtree)
// a decal that is not an entity (bullet holes, footprints, scorch marks): oldest go first past `vfxMaxTransientDecals`
void vfxSpawnDecal(dvec3 worldPos, dvec3 normal, const std::string& texture, float size, vec4 color = vec4(1),
                   float lifetime = 30, DecalMode mode = DecalMode::Lit, float rotation = 0);
void vfxClearDecals();
// the wind (world space, m/s) at a world point: Weather zones of the world it is on; gusts included
dvec3 vfxWindAt(dvec3 worldPos);
// the weather felt at a world point: type and intensity (strongest zone)
WeatherType vfxWeatherAt(dvec3 worldPos, float* intensity = nullptr);
// the engine time of the last lightning flash (-10 none yet): thunder follows it (audio)
double vfxLastLightning();
// where the last lightning bolt struck (world; it stays on the planet it hit) and when (engine time); false before the
// first. Each flash of the weather grows a bolt round the camera (vfx_lightning.cpp); `vfx.lightning` makes one now.
bool vfxLastLightningStrike(dvec3& worldPos, double* time = nullptr);
std::vector<std::string> vfxTextureNames();           // the built-in textures

}  // namespace kosmos
