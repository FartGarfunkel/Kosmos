// env_internal.h: state shared by environment.cpp (the snapshot, queries, commands), env_climate.cpp (Climate component,
// weather systems, seasons, the Weather panel), env_wind.cpp (terrain wind maps, the GPU wind box), env_accum.cpp (snow,
// wetness, ice) and fluid_water.cpp. Not for use outside them; the API is environment.h.
#pragma once
#include <mutex>

#include "app.h"
#include "environment.h"
#include "vfx.h"

namespace kosmos {

struct WeatherZone;   // vfx_internal.h
struct WaterQuery;    // kits.h
// kit::waterAt's hook (fluid_water.cpp): spline rivers and poured water at a world point (false: none here)
bool fluidWaterAt(const Scene& sc, dvec3 worldPos, WaterQuery& q);
void registerFluids();
json fluidStats();
void registerSprings();   // anim_spring.cpp (SpringBones: hair and tails in the wind), registered with the environment

// ---- the Climate component (env_climate.cpp) ------------------------------------------------------------------------
enum class ForceWeather : u8 { Auto, Clear, Rain, Snow, Storm, Dust };
struct Climate : Component {
  static constexpr const char* TYPE = "Climate";
  const char* typeName() const override { return TYPE; }
  bool simulate = true;          // moving weather systems (off: only the climate's averages and authored Weather zones)
  u64 seed = 0;                  // mixed with the terrain's seed
  float temperature = 14;        // °C yearly mean at sea level (planets: at 35° latitude)
  float latitude = 40;           // flat worlds: degrees north (south < 0): the season's strength, which way lows turn
  float seasonSwing = 1;         // x the seasons' strength
  double yearLength = 0;         // seconds; 0 = planets: their orbit; flat worlds: 28 days of the DayCycle (four seasons of seven)
  float humidity = 0.6f;         // 0 desert .. 1 wet (planets: oceans add to it)
  float windSpeed = 5;           // m/s prevailing at 10 m over open ground
  double windHeading = 0.8;      // flat worlds: the direction it blows toward (0 = +x east, 90 deg = +z north)
  float gustiness = 0.35f;       // 0..1
  float storminess = 0.5f;       // 0..1 how often weather systems form
  float systemSize = 0;          // metres, a typical system's radius (0 = auto: 2.5 km flat, 0.3 x radius planets)
  float shelter = 1;             // how much hills, cliffs and buildings shelter and channel the wind
  ForceWeather force = ForceWeather::Auto;   // the Weather panel's "force": this weather everywhere on the world
  float forceIntensity = 0.7f;
  double timeOffset = 0;         // seconds added to scene time for the weather (skip ahead / scrub the forecast)
};

namespace envi {

// resolved climate of one world
struct ClimateP {
  bool simulate = true, authored = false;
  u64 seed = 1;
  float temperature = 14, latitude = 40, seasonSwing = 1;
  double yearLength = 4 * 3600;
  float humidity = 0.6f, windSpeed = 5;
  double heading = 0.8;
  float gustiness = 0.35f, storminess = 0.5f, size = 2500, shelter = 1;
  ForceWeather force = ForceWeather::Auto;
  float forceIntensity = 0.7f;
  double timeOffset = 0;
  float lapse = 0.0065f;         // °C per metre up (play-scaled so the terrain's snow line is near 0 °C)
};

enum class SysKind : u8 { Front, Low, Cell, High };
struct WSystem {                 // one weather system at the snapshot's time
  SysKind kind = SysKind::Low;
  u64 id = 0;
  dvec3 c{0};                    // centre, frame-local (flat: (x, 0, z); planet: a point on the base sphere)
  vec2 drift{1, 0};              // direction it moves (east, north) at its centre
  double r = 1000;               // radius, m
  float strength = 0.5f;         // 0..1
  float life = 1;                // 0..1 envelope (forming, mature, dying)
  float age = 0;                 // 0..1 of its life
  float spin = 1;                // +1 turns counter-clockwise on the map (northern lows), -1 clockwise
  double born = 0, dur = 1;
};
// what the weather systems add at a point (2D = east, north)
struct Air {
  vec2 wind{0};                  // m/s added
  float calm = 1;                // x the prevailing wind (highs calm it)
  float rain = 0;                // precipitation 0..1
  float storm = 0;               // convective share 0..1
  float cloud = 0;               // -1..1 added cover
  float temp = 0;                // °C added
  float pressure = 0;            // hPa added
  float gust = 0;                // gustiness added
  float lightning = 0;           // flashes per minute nearby
};

struct WindMap;                  // env_wind.cpp
struct AccumMap;                 // env_accum.cpp

struct WorldSnap {
  u32 entity = 0;                // the planet (Body) or the flat world's terrain entity
  u32 terrainEnt = 0;
  bool flat = false, air = false, ocean = false;
  WorldXf xf;                    // the frame, world space
  double radius = 0, soi = 0;    // planets
  float seaLevel = 0, snowLine = 170;
  TerrainField field;            // gen + edits (any thread), may be empty
  ClimateP c;
  double t = 0;                  // the weather clock on this world
  // the sky's motion: flat worlds: the steering wind (east, north m/s); planets: an angular speed about local +y
  vec2 steer{0};
  double omega = 0;
  float declination = 0;         // the sun's latitude (seasons), radians
  float yearPhase = 0;           // 0..1 since the northern spring equinox
  dvec3 sunL{0, 1, 0};           // toward the star, frame-local (none: straight up)
  bool hasSun = false;
  std::vector<WSystem> systems;  // active ones near the viewers (planets: all of them)
  vec2 sysLo{1e30f}, sysHi{-1e30f};   // flat: the (x, z) box the list covers
  std::vector<std::shared_ptr<const WindMap>> maps;
  std::vector<std::shared_ptr<const AccumMap>> accum;
};
struct ZoneSnap {                // an authored Weather component
  u32 frame = 0;
  dvec3 pos{0};
  float radius = 0, falloff = 200, intensity = 0, windSpeed = 0, gustiness = 0;
  double heading = 0;
  WeatherType type{};
};
struct SourceSnap {
  dvec3 pos{0}, dir{0};
  float radius = 1, speed = 0;
  double start = 0, until = 0;
};

}  // namespace envi

struct env::SnapshotData {
  u64 frame = 0;
  double sceneTime = 0;
  WorldXf physFrame;             // the active frame physics simulates in (frame-space positions -> world)
  std::vector<envi::WorldSnap> worlds;
  std::vector<envi::ZoneSnap> zones;
  std::vector<envi::SourceSnap> sources;
};

namespace envi {
using Snap = env::SnapshotData;
std::shared_ptr<const Snap> snapshot();        // the current one (any thread)
// the world a point belongs to (planets by sphere of influence, else the flat world); null: deep space
const WorldSnap* worldOf(const Snap& s, dvec3 worldPos);
const WorldSnap* worldById(const Snap& s, u32 entity);
// local east/north/up at a frame-local point
void basis(const WorldSnap& w, dvec3 local, dvec3& east, dvec3& north, dvec3& up);
double altitudeOf(const WorldSnap& w, dvec3 local);     // above the base surface (sea level is w.seaLevel)
float groundHeight(const WorldSnap& w, dvec3 local);     // the terrain under a point (wind map, else the generator)
float latitudeOf(const WorldSnap& w, dvec3 local);       // radians (flat worlds: the climate's)

// a wind map cell (env_wind.cpp): ground height, height over its surroundings, valley depth and axis, obstacles 8 ways
struct WindCell { float h = 0, rel = 0, valley = 0; vec2 axis{1, 0}; float up8[8] = {}; };

// full field evaluation (environment.cpp)
struct AirField {
  dvec3 mean{0}, wind{0};        // world
  float gust = 0;
  float temperature = 15, humidity = 0.5f, cloud = 0, pressure = 1013, lightning = 0;
  float rain = 0, snow = 0, storm = 0, dust = 0;   // the simulation's own (no authored zones)
  float zoneWeight = 0;          // authored zones' share here
  bool simulated = false;
};
AirField fieldAt(const Snap& s, dvec3 worldPos, bool gusts);
// the field in two stages (bulk callers: the GPU box): what is the same up a column of air, then each height
struct Column {
  const WorldSnap* w = nullptr;
  dvec3 E{1, 0, 0}, N{0, 0, 1}, U{0, 1, 0};   // frame-local
  vec2 ws{0};                    // free-stream wind at 10 m (east, north)
  float G = 0, ground = 0;
  WindCell cell;
  bool map = false;
};
Column columnAt(const Snap& s, const WorldSnap& w, dvec3 local);
dvec3 meanInColumn(const Column& c, float z, float* gust);   // world-space mean wind z metres above the ground
vec3 gustNoise(const WorldSnap& w, dvec3 local, double t, float gustiness, dvec3 meanW, dvec3 upW, const dquat& frameRot);

// climate and systems (env_climate.cpp)
void registerClimate();
ClimateP resolveClimate(const Scene& sc, const Entity* worldEnt, const Terrain* t, bool flat, double radius);
void prepareWorld(const Scene& sc, WorldSnap& w, const std::vector<dvec3>& viewersLocal);   // seasons, sun, systems
void systemsNear(const WorldSnap& w, dvec3 local, double t, std::vector<WSystem>& out, double reach);   // pure function of seed + t
Air airAt(const WorldSnap& w, dvec3 local, const std::vector<WSystem>* list = nullptr);
vec2 prevailing(const WorldSnap& w, dvec3 local);       // m/s (east, north) at 10 m over open ground
float climateTemperature(const WorldSnap& w, dvec3 local, float* season = nullptr);   // no weather systems
float baseHumidity(const WorldSnap& w, dvec3 local);
Climate* climateOf(Scene& sc, u32 worldEntity, bool create);
void drawWeatherPanel();

// terrain wind maps and the GPU box (env_wind.cpp)
struct WindMap {
  u32 world = 0;
  dvec3 o{0}, E{1, 0, 0}, N{0, 0, 1}, U{0, 1, 0};   // centre and basis (frame-local)
  int n = 96;
  double cell = 6;
  std::vector<WindCell> cells;
  int edits = 0;
  bool sample(dvec3 local, WindCell& out) const;   // bilinear; false outside
};
void windMapsUpdate(const Scene& sc, Snap& s, const std::vector<std::pair<u32, dvec3>>& viewers);
// terrain shaping of a mean wind (east, north at 10 m): shelter, crest speed-up, channelling; z = height above ground
vec2 shapeWind(const WindMap* m, const WindCell* c, vec2 w, float z, float strength, float* gustAdd);
void windGpuShutdown();
json windStats();
json windGpuCheck(int n, double spread);   // env.gpucheck: the GPU's field against env::windAt

// ground cover (env_accum.cpp)
void accumUpdate(const Scene& sc, Snap& s, const std::vector<std::pair<u32, dvec3>>& viewers, double dt);
float accumSnow(const Snap& s, dvec3 worldPos, float* wet);   // < 0: not tracked here
float iceOnWater(dvec3 worldPos);
bool accumAny();                 // ground cover is tracked somewhere (surface shaders and the roof map run)
void registerAccum();
json accumStats();
float climaticSnowpack(const WorldSnap& w, dvec3 local, double t);   // m: the snow the last hours left (deterministic)

// noise shared with shaders/env_wind.glsl (same maths on both sides)
float envNoise(vec3 x);          // value noise, -1..1, period 1024 lattice units
constexpr float GUST_L = 60, FLUTTER_L = 9;

// hooks for vfx_weather.cpp / vfx_clouds.cpp
float simChannels(dvec3 worldPos, float out[4]);   // the simulation's rain, snow, storm, dust here; returns the zones' share
void cloudZones(u32 vfxFrame, std::vector<WeatherZone>& out);   // simulated systems near the camera as cloud zones
// the sky's motion on a world (clouds drift with it): its weather clock, steering wind (flat) / angular speed (planets)
bool cloudMotion(u32 worldEntity, double& t, vec2& steer, double& omega);

// misc
dvec3 cameraPos();
float smooth01(float a, float b, float x);
inline float hash01(u64 h) { return (float)((h >> 11) * (1.0 / 9007199254740992.0)); }

}  // namespace envi
}  // namespace kosmos
