// vehicles.h: what vehicles.cpp (the Car behaviour, input, enter/exit) and vehicle_net.cpp (network driving) share.
#pragma once
#include "app.h"
#include "physics_components.h"

namespace kosmos {

struct DriveInput {   // one frame (or one network command) of a driver's input
  float throttle = 0, brake = 0, steer = 0, handbrake = 0, lift = 0;
  bool toggle = false, flip = false, view = false, lookHeld = false;
  vec2 look{0};
};
DriveInput readDrive(Engine& en, const LocalPlayer& lp);
// input -> what the vehicle gets: S brakes then reverses, speed-sensitive eased steering (steerSmooth is its state)
DriveCmd shapeDrive(const Entity& e, const DriveInput& in, float& steerSmooth, float dt);
void enterVehicle(Scene& sc, Entity& car, Script& s, Entity& pe, int local);   // local < 0: a remote player
void exitVehicle(Scene& sc, Entity& car, Script& s, dvec3* where = nullptr);
dvec3 vehicleUp(Scene& sc, const Entity& e);
int localIndexOf(u32 playerEntity);   // the local player driving as this entity, -1 if remote
void registerVehicleNet();
bool vehicleNetEnter(Entity& car, Entity& player, int peer);   // server: a client's player gets in (checks reach)

}  // namespace kosmos
