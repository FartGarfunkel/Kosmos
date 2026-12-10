// water.h: water everywhere. The sea's waves are one wind-driven spectrum split into three FFT cascades by wavelength
// (233 m, 41 m and 7.3 m tiles). The GPU builds all three every frame (shaders/water_fft.glsl, render_water.cpp) and
// draws: a camera-centred, displaced near-field mesh over planet oceans and flat-world seas that hands over to the
// analytic sea sphere/plane of post.glsl further out; the tops of WaterVolume boxes (pools, lakes); spline rivers with
// normal maps flowing along the river. Shading (shaders/water_common.glsl): sky light reflections + screen-space
// reflections, refraction with depth-based absorption, sun glitter, foam (wave crests, shorelines), caustics, rain rings,
// and from below: Snell's window, total internal reflection, underwater fog and a wavy waterline.
// The CPU (water_sim.cpp) runs the same spectrum's two big cascades, so buoyancy, swimming and kit::waterAt follow the
// waves that are drawn: waterSurfaceAt().
#pragma once
#include "core.h"

namespace kosmos {

struct WaterSettings {
  bool enabled = true;          // FFT waves, the near-field mesh, box and river surfaces (off: the old flat analytic sea)
  int fftSize = 256;            // 128 / 256 / 512 texels per cascade
  float windSpeed = 7;          // m/s over the water when no Weather zone blows
  float windHeading = 0.6f;     // radians in the frame's plane (flat: from +x toward +z)
  float weatherWind = 1;        // 0..1: how much a Weather zone's wind drives the sea (smoothed over ~8 s)
  float fetch = 60000;          // metres of open water the wind has blown over (longer: bigger, longer waves)
  float swell = 0.8f;           // long-crested swell 0..2
  float spread = 0.25f;         // 0 waves follow the wind .. 1 from every direction
  float detail = 1;             // 0..1: damps the shortest waves when lower
  float choppiness = 0.75f;     // horizontal displacement (sharp crests), 0..1.5
  float depth = 40;             // m: the sea's depth for the dispersion (shallow seas: slower, shorter waves)
  float waveScale = 1;          // multiplies the spectrum's wave height
  float foam = 1;               // whitecaps 0..3
  float nearDistance = 700;     // m: waves displace the mesh up to here, normals only beyond
  bool reflections = true;      // screen-space reflections on the water (the sky light's cubemap is always used)
  bool refraction = true;       // see into the water (else: the deep colour)
  bool caustics = true;         // sunlight patterns under water
  bool underwater = true;       // fog, absorption and the wavy waterline when the camera is under the surface
  bool rain = true;             // rain rings on water in Rain/Storm weather
  float clarity = 1;            // multiplies how far you see into water (absorption length)
};
WaterSettings& waterSettings();

// The sea state both the GPU and the CPU simulate (water_sim.cpp updates it once per frame from the settings and the
// weather's wind round the focus point).
constexpr int WATER_CASCADES = 3;
struct WaveParams {
  bool on = false;              // a sea or other water exists: simulate
  float tile[WATER_CASCADES] = {233.0f, 41.0f, 7.3f};   // metres per cascade tile
  float kmin[WATER_CASCADES] = {}, kmax[WATER_CASCADES] = {};   // each cascade's band of wave numbers (rad/m)
  float chop = 0.9f;
  float alpha = 0, peakOmega = 1, windSpeed = 7, windAngle = 0, depth = 40, swell = 0.8f, detail = 1, spread = 0.25f;
  float scale = 1;              // amplitude multiplier (sqrt of the energy factor)
  ivec2 seed{1234, 5678};
  double time = 0;              // scene seconds
  float timeWrapped = 0;        // fmod(time, period): every wave repeats over the period
  float omega0 = 0;             // 2 pi / period
  u64 key = 0;                  // the spectrum's parameters (rebuild when it changes)
  vec2 wind{0};                 // smoothed wind in the frame's plane (m/s), for the renderer
  float rain = 0;               // rain intensity at the focus (rain rings)
};
const WaveParams& waveParams();
void waterSetFocus(dvec3 worldPos);   // where the wind is read (the renderer's main camera)

// the active frame's sea, with waves: the surface above or below a frame-space point. Flat worlds: a plane at sea
// level (+y); planets: a sphere round the frame's origin. Thread-safe (reads the field built on the main thread).
struct WaveSample {
  dvec3 surface{0};             // frame space: the surface point over/under the query
  dvec3 normal{0, 1, 0};        // the wave surface's normal there
  double depth = 0;             // metres below the surface along the up axis (negative: above it)
  vec3 velocity{0};             // the water's motion at the surface (orbital velocity, m/s)
};
bool waterSurfaceAt(dvec3 framePos, WaveSample& out);
// the height of the waves (metres over still sea level) at a frame-space point of the sea; 0 without waves
double waterWaveHeight(dvec3 framePos);

void registerWaterSim();      // update hook + physics hookup (called by the kits' water registration)

// ---- water heightfields: any water surface given as heights over a box (a shallow-water simulation, flooded pits,
// puddles), drawn with the same water material as the sea (render_water.cpp, water_surface.glsl FIELD): refraction and
// absorption by depth, reflections, sun glint, ripples, rain rings, caustics, shore foam, the view from below.
// Main thread; safe without a renderer (a dedicated server keeps the data and draws nothing).
struct WaterField {
  dvec3 center{0};              // world: the middle of the field's base
  dquat rot{1, 0, 0, 0};        // its frame (y up)
  vec2 halfSize{1};             // half extents along the frame's x and z (m)
  vec3 color{0.05f, 0.22f, 0.25f};   // the water's colour (what the depths scatter back)
  float clarity = 1;            // x how far you see into it
  float ripples = 0.35f;        // small-wave normal strength (0 glassy)
  vec3 flow{0};                 // the ripples' drift (frame x/z, m/s)
  bool visible = true;
};
u32 waterFieldCreate(int resX, int resZ);   // a grid of resX x resZ vertices (2..1024 each): a handle (0 = failed)
// heights: the surface, metres over the base; depths: the water's depth there (under 3 mm: dry, cut out). Row-major,
// x fastest, resX * resZ values each; null keeps the previous data. Uploaded on the next frame drawn.
void waterFieldSet(u32 h, const WaterField& d, const float* heights = nullptr, const float* depths = nullptr);
void waterFieldDestroy(u32 h);

}  // namespace kosmos
