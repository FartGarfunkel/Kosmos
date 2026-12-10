// environment.h: the world's shared physical environment. Every system that reacts to wind, weather or temperature asks
// here, so they all agree: foliage, particles, cloth and soft bodies, hair and spring bones, water waves, clouds, sails and
// flying vehicles, sound. (Water itself: kits.h kit::waterAt for volumes, and the water renderer's surface for waves.)
//
// Today the answers come from the Weather zones (vfx.h) and the scatter wind settings. The weather simulation
// (environment.cpp grows into it: climate per planet, moving fronts, seasons, local wind sources) keeps these
// signatures, so code written against them never changes.
#pragma once
#include <functional>

#include "core.h"

namespace kosmos {

enum class WeatherType : u8;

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
}  // namespace env

void registerEnvironment();

}  // namespace kosmos
