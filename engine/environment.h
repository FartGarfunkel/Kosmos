// environment.h: the world's shared physical environment. Every system that reacts to wind, weather or temperature asks
// here, so they all agree: foliage, particles, cloth and soft bodies, hair and spring bones, water waves, clouds, sails and
// flying vehicles, sound. (Water itself: kits.h kit::waterAt for volumes, rivers and poured water, and the water
// renderer's surface for waves.)
//
// What answers (environment.cpp, env_climate.cpp, env_wind.cpp, env_accum.cpp):
//  - Climate per world (a round planet or a flat world; the Climate component tunes it, worlds with air get a default):
//    temperature by latitude, altitude and season (from the planet's orbit and axial tilt), humidity from its oceans,
//    a prevailing wind (trade winds, westerlies on planets). Moving weather systems (fronts with a gust front, rain
//    lows, thunderstorm cells, clear highs) form, drift with the wind aloft and die away: a pure function of the world
//    seed and the weather clock (scene time + Climate::timeOffset), so every network client and every save agrees
//    without syncing anything. Authored Weather zones (vfx.h) still win where they are.
//  - Wind field: prevailing + weather systems + authored zones, shaped by the ground round active areas (lee sides and
//    the space behind cliffs and buildings calmer and gustier, crests faster, valleys channel the flow), a log-law
//    profile with height, gusts that roll downwind (frozen turbulence carried by the mean wind), small-scale flutter,
//    and short-lived local sources. The same field is a 3D texture round every view (shaders/env_wind.glsl).
//  - Ground cover round players: snow that builds up and melts, wet ground and puddles that dry, ice on still water.
// Everything here is safe to call from any thread (it reads an immutable per-frame snapshot).
#pragma once
#include <functional>
#include <memory>

#include "core.h"

namespace kosmos {

enum class WeatherType : u8;
struct Shader;
struct Camera;

namespace env {
// wind velocity (m/s, world space) at a world point and time: prevailing wind + zones + gusts + local sources
dvec3 windAt(dvec3 worldPos);
// the same, with the fast turbulence removed (for things that respond slowly: water waves, clouds, sails' trim)
dvec3 windMeanAt(dvec3 worldPos);
// air temperature (°C) and relative humidity (0..1) at a world point: altitude, latitude, time of day, weather
float temperatureAt(dvec3 worldPos);
float humidityAt(dvec3 worldPos);
// the weather felt at a point (type, intensity 0..1)
WeatherType weatherAt(dvec3 worldPos, float* intensity = nullptr);
// a short-lived local wind source: an explosion's blast, a helicopter's or ship's downwash, a passing truck
// (radius m, peak speed m/s outward from the centre, or along `dir` when it isn't zero; fades over `seconds`)
void addWindSource(dvec3 worldPos, float radius, float speed, float seconds, dvec3 dir = dvec3(0));

// ---- more of the same field (added with the weather simulation) ----------------------------------------------------
struct Sample {                    // everything about the air and ground at a point
  dvec3 wind{0}, windMean{0};      // m/s, world space
  float gustiness = 0;             // 0..1 how much the wind varies here (lee sides more)
  float temperature = 15;          // °C
  float humidity = 0.5f;           // 0..1
  WeatherType weather{};           // the strongest weather felt (zones and the simulation)
  float intensity = 0;
  float rain = 0, snow = 0, storm = 0, dust = 0;   // 0..1 each (storm counts in rain too)
  float cloudCover = 0;            // 0..1 of the sky
  float lightning = 0;             // flashes per minute within a few km
  float snowDepth = 0;             // m of snow on the ground (tracked round players; else the climate's snowpack)
  float wetness = 0;               // 0..1 wet ground (puddles above ~0.7)
  float airDensity = 1.225f;       // kg/m3 (thinner up high, warmer air lighter)
  float pressure = 1013;           // hPa (lows and highs move it; for HUDs)
  float season = 0;                // 0 spring, 1 summer, 2 autumn, 3 winter (fractions between; the hemisphere's own)
  bool simulated = false;          // a weather simulation runs on this world
};
Sample sample(dvec3 worldPos);
float snowDepthAt(dvec3 worldPos);     // m
float wetnessAt(dvec3 worldPos);       // 0..1
float iceAt(dvec3 worldPos);           // m of ice on still water here (WaterVolumes, poured water, the sea)
float gripAt(dvec3 worldPos);          // multiplier for tyre grip and foot traction (snow, slush, ice, wet): 0.15..1
double time();                         // the weather clock: scene time + the active world's Climate::timeOffset

// Water that moves (fluid_water.cpp): pour water at a world point; it runs downhill, pools, fills dug holes (a local
// shallow-water simulation round the spot, drawn with the water material; kit::waterAt sees it: buoyancy, swimming).
// Spline rivers' currents (Spline::flowSpeed) are in kit::waterAt too. Not networked: each machine simulates its own.
void pourWater(dvec3 worldPos, float cubicMetres, float radius = 1);

// For bulk callers (cloth, hair, thousands of particles on the CPU): holds one snapshot, no lock per query.
struct SnapshotData;
class Sampler {
 public:
  Sampler();
  dvec3 wind(dvec3 worldPos) const;
  dvec3 windMean(dvec3 worldPos) const;
  float temperature(dvec3 worldPos) const;
 private:
  std::shared_ptr<const SnapshotData> s_;
};

// GPU: the same wind as a 3D texture round the view. Programs that #include "env_wind.glsl" call this once after
// glUseProgram (any shader stage), then use envWind(rel) / envWindMean(rel) with camera-relative positions.
// `dtBack` > 0 binds the field as it was that many seconds ago (motion vectors). Texture unit 24.
void bindWind(Shader& s, const Camera& cam, float dtBack = 0);
// GPU: ground cover round the view (snow depth, wetness) for surface shaders that #include "env_accum.glsl"
// (texture unit 25). False when nothing is tracked here.
bool bindAccum(Shader& s, const Camera& cam);
}  // namespace env

void registerEnvironment();

}  // namespace kosmos
