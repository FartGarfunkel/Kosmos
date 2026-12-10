// vfx_particle_common.glsl: the GPU particle data shared by the simulation (vfx_particles_sim.glsl) and the draw
// (vfx_particles.glsl). Layouts mirror engine/vfx_particles.cpp (GpuSlot, Particle, counters).
// The pool scheme (a dead list, alive lists that ping-pong each frame, counters that feed indirect dispatches) follows
// Wicked Engine's emittedparticle_* shaders (MIT, Copyright (c) Turanszki Janos).
#ifndef VFX_PARTICLE_COMMON
#define VFX_PARTICLE_COMMON

struct Particle {
  vec4 posAge;      // slot-local position, age (s)
  vec4 velLife;     // slot-local velocity (m/s), lifetime (s)
  uvec4 info;       // x slot, y random seed, z size (float bits), w rotation | rotation speed (half floats)
};
struct Slot {       // one emitter (or a retired one whose particles are still out)
  mat4 toWorld;     // slot-local -> world, relative to the camera that simulated this frame
  mat4 spawnXf;     // emitter shape space -> slot-local, now
  mat4 spawnPrev;   // ... at the start of the frame (spawns spread along the way)
  vec4 shape;       // x type (0 point 1 sphere 2 hemisphere 3 cone 4 box 5 circle 6 mesh), y radius, z cone angle, w on surface
  vec4 box;         // xyz half extents, w mesh points offset
  vec4 speed;       // x min, y max, z spread, w mesh points count
  vec4 emitVel;     // xyz emitter velocity (slot-local) x inherit, w size min
  vec4 life;        // x min, y max, z size max, w random rotation (0/1)
  vec4 rot;         // x rotation speed, y blend (0 additive 1 alpha), z lit, w intensity
  vec4 grav;        // xyz constant gravity (slot-local, scaled), w mu (radial pull when > 0)
  vec4 gravC;       // xyz centre of that pull (slot-local), w drag (1/s)
  vec4 wind;        // xyz air velocity (slot-local, x influence), w turbulence (m/s^2)
  vec4 noise;       // x turbulence frequency (1/m), y collide (0/1), z bounce, w friction
  vec4 collide;     // x life lost per hit, y softness (m), z stretch, w facing (0 camera 1 velocity 2 flat)
  vec4 colA;        // rgb colour A, w curve row
  vec4 colB;        // rgb colour B, w texture layer
  vec4 flip;        // x cols, y rows, z fps, w space (0 world 1 local)
  vec4 sub;         // sub-emitter: x target slot + 1 (0 none), y particles per event, z trigger (1 death, 2 hit), w inherit
  vec4 env;         // x share of the environment's wind field felt per particle (env_wind.glsl)
};

layout(std430, binding = 10) buffer ParticleBuf { Particle particles[]; };
layout(std430, binding = 15) readonly buffer SlotBuf { Slot slots[]; };
layout(std430, binding = 14) buffer CounterBuf {
  int deadCount;
  uint aliveCount;
  uint aliveNew;
  uint emitted;
  uint simArgs[4];
  uint drawArgs[4];   // DrawArraysIndirectCommand: count, instances, first, base instance
  uint viewArgs[4];
  uint collisions;
  uint subRecords;    // sub-emitter events this frame (SIM writes, SUBEMIT reads)
  uint subMade;
  uint pad0;
  uint subArgs[4];    // SUBEMIT's dispatch size
};

uint pcg(uint v) {
  uint state = v * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float rnd(inout uint s) { s = pcg(s); return float(s >> 8) * (1.0 / 16777216.0); }

#endif
