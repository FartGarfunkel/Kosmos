// camera_rig.h: cameras that feel good, for every game (camera_rig.cpp). The built-in Character and Car use it, so a new
// project plays with these cameras before it has code; a game's own player calls cameraRigUpdate the same way.
//   modes: FirstPerson (eye eased between stances, step-ups risen at a walking pace instead of jumping, view bob, landing
//          dip), Shoulder (side probe then back probe, never inside a wall), Orbit (third person on a sphere-cast spring
//          arm: in at once, out slowly), Chase (vehicles: heading lag, speed-based distance and FOV, look-ahead, lifted
//          over the ground, sphere-cast), Cockpit (a seat in the vehicle with free look that returns to centre).
//   juice: trauma shake (cameraShake: trauma^2, decays), FOV kick (sprint, speed), bob, landing dip; each scaled by the
//          player's settings (viewBob, cameraShake, fovKick, landingDip: 0..1; motion-sickness friendly defaults).
//   works with any "up" (round planets: radial; flat worlds: y) and per local player (split-screen).
// Put a CameraRig component on the entity a player controls to tune it (inspector); without one the defaults apply.
#pragma once
#include "app.h"

namespace kosmos {

enum class CamMode : u8 { FirstPerson, Shoulder, Orbit, Chase, Cockpit };
const char* camModeName(CamMode m);

struct CameraRig : Component {
  static constexpr const char* TYPE = "CameraRig";
  const char* typeName() const override { return TYPE; }
  CamMode mode = CamMode::FirstPerson;   // the first mode (toggle_view cycles: walkers FP/Shoulder/Orbit, vehicles Chase/Cockpit)
  bool canToggle = true;
  float fov = 0;                // degrees; 0 = the player's setting
  float distance = 4;           // Orbit: arm length; Chase: base distance (0 = from the vehicle's size)
  float height = 0.3f;          // Orbit/Shoulder: pivot above the eyes; Chase: look point above the body
  float side = 0.6f;            // Shoulder: offset to the right (negative: left)
  float radius = 0.25f;         // the camera's size for collision (sphere cast)
  float lag = 0.25f;            // Chase: seconds the heading trails the vehicle's
  float speedBack = 0.6f;       // Chase: extra distance at full speed (fraction of distance)
  float speedUp = 0.25f;        // Chase: extra height at full speed (fraction of distance)
  float fullSpeed = 40;         // Chase: m/s counted as full speed
  float fovKick = 6;            // degrees at sprint / full speed
  float bob = 1, landingDip = 1, shake = 1;   // this rig's share of the juice (times the player's settings)
  vec3 seat{0, 0.55f, 0.15f};   // Cockpit: the eyes in the vehicle's frame (m)
  float freeYaw = 80, freePitch = 50;   // Cockpit: free look limits (degrees)
  float freeReturn = 0.8f;      // Cockpit: seconds without looking before it eases back
};

// What the rig follows this frame. Positions in the frame the target lives in (its parent: a planet or flat land).
struct RigTarget {
  WorldXf frame;                // that frame in the world
  dvec3 pos{0};                 // walkers: the feet (drawn, interpolated); vehicles: the body's centre
  dquat body{1, 0, 0, 0};       // the body's rotation (frame)
  dquat view{1, 0, 0, 0};       // where the player looks (frame): walkers yaw * pitch; vehicles: the orbit offset applied by the rig
  dvec3 up{0, 1, 0};
  vec3 vel{0};                  // frame m/s
  float eye = 1.62f;            // walkers: eye height over the feet for the stance (eased by the rig)
  float size = 2;               // vehicles: the body's radius (half diagonal)
  float halfHeight = 0.5f;      // vehicles: half the body's height
  bool grounded = true, sprinting = false, vehicle = false, swimming = false;
  float landed = 0;             // a landing this frame: its speed (m/s), else 0
  vec2 look{0};                 // this frame's look input (radians): chase/cockpit orbit and free look
  bool lookHeld = false;        // the player is steering the view (no auto return)
  bool driving = false;         // throttle held: the chase camera swings back behind
  BodyId ignore[3] = {NO_BODY, NO_BODY, NO_BODY};   // own bodies the camera passes through
};

// Sets lp.cam from the rig (rig may be null: defaults for the target's kind). Call once per frame after physics (lateUpdate).
void cameraRigUpdate(LocalPlayer& lp, const CameraRig* rig, const RigTarget& t, double dt);
CamMode cameraMode(int player);              // what the player's rig shows now
void cameraSetMode(int player, CamMode m);
void cameraToggle(int player, bool vehicle); // the next mode (toggle_view)
void cameraReset(int player);                // forget smoothing (teleports, getting in/out)

// juice
void cameraShake(int player, float trauma);  // add trauma 0..1 (player < 0: everyone); shake ~ trauma^2, decays 1.5/s
void cameraShakeAt(dvec3 worldPos, float trauma, float radius);   // explosions: players within radius, less with distance
void cameraFovPunch(int player, float degrees);   // a quick widening that eases out (boosts, hits)

void registerCameraRig();                    // the component, camera.* commands
json cameraStats(int player);                // camera.stats: smoothing state and frame-to-frame motion (judder tests)

}  // namespace kosmos
