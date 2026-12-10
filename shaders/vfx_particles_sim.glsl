// vfx_particles_sim.glsl: GPU particle simulation (engine/vfx_particles.cpp). One file, one program per variant:
//   EMIT     new particles from the frame's spawn records (pop the dead list, push the alive list)
//   KICK     indirect dispatch size for SIM
//   SIM      age, gravity (planet pull or constant), drag toward the wind, curl-noise turbulence, depth-buffer
//            collision; survivors go to the other alive list, the dead back to the dead list
//   SUBKICK  dispatch size for SUBEMIT (sub-emitter events SIM recorded)
//   SUBEMIT  each event (a particle died or hit something) makes particles of the sub-emitter's slot, pushed onto the
//            alive list SIM wrote (GPU-only, as Godot's sub-emitters: no read-back)
//   FINISH   the new alive count becomes current; dispatch size for the per-view passes
//   KEYS     per view: frustum cull, distance bucket (4096 log buckets, far first), lighting of lit particles
//   PREFIX   per view: bucket offsets (one workgroup), the draw's vertex count
//   SCATTER  per view: the draw list, back to front
// Positions live in their slot's frame (a planet's rotating frame, or the emitter for local-space effects).
#include "common.glsl"
#include "vfx_particle_common.glsl"

#ifdef COMPUTE
#define NB 4096

#if defined(KEYS)
#include "lighting.glsl"
#endif
#if defined(SIM)
#include "env_wind.glsl"
#endif

layout(std430, binding = 11) buffer AliveCur { uint aliveCur[]; };
layout(std430, binding = 12) buffer AliveNext { uint aliveNext[]; };
layout(std430, binding = 13) buffer DeadBuf { uint deadList[]; };
layout(std430, binding = 16) readonly buffer SpawnBuf { uvec4 spawns[]; };   // slot, count, first index, flags
layout(std430, binding = 17) buffer DrawList { uint drawList[]; };
layout(std430, binding = 18) buffer Buckets { uint buckets[]; };
layout(std430, binding = 19) buffer PLightBuf { vec4 plight[]; };
layout(std430, binding = 20) readonly buffer MeshPts { vec4 meshPts[]; };     // pairs: position, normal
layout(std430, binding = 21) buffer KeyBuf { uint keys[]; };
struct SubEvent { vec4 posSlot; vec4 velCount; };   // xyz position (relative to the simulating camera), w target slot; xyz velocity (world), w count
layout(std430, binding = 28) buffer SubBuf { SubEvent subEvents[]; };
uniform uint uSubCap;

uniform float uDt;
uniform float uTime;
uniform uint uSeed;
uniform uint uTotal;        // EMIT: particles to make
uniform int uRecords;       // EMIT: spawn records
uniform mat4 uViewProj;     // camera-relative world -> clip
uniform mat3 uCamRot;
uniform vec2 uTan;          // tan(fov/2) * aspect, tan(fov/2)
uniform vec2 uScreenPx;     // pixels
uniform float uNear;
uniform vec3 uCamOffset;    // this view's camera - the simulating camera
layout(binding = 0) uniform sampler3D uCurl;
layout(binding = 1) uniform sampler2D uDepth;   // scene depth (reversed-Z: near / distance)
layout(binding = 2) uniform sampler2D uHmap;    // off-screen collisions: the ground round the camera from above (depth 0..1)
uniform int uHmapOn;
uniform mat4 uHmapVP;       // camera-relative world -> the height map's clip space (orthographic, looking down)
uniform vec3 uHmapUp;
uniform float uHmapRange;   // metres the map's depth range covers

#if defined(PREFIX)
layout(local_size_x = 1024) in;
#elif defined(KICK) || defined(FINISH) || defined(SUBKICK)
layout(local_size_x = 1) in;
#elif defined(SUBEMIT)
layout(local_size_x = 64) in;
#else
layout(local_size_x = 256) in;
#endif

vec3 randDir(inout uint s) {
  float z = rnd(s) * 2.0 - 1.0, a = rnd(s) * 6.2831853;
  float r = sqrt(max(1.0 - z * z, 0.0));
  return vec3(r * cos(a), z, r * sin(a));
}

#ifdef EMIT
void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= uTotal) return;
  int lo = 0, hi = uRecords - 1;
  while (lo < hi) {
    int mid = (lo + hi + 1) >> 1;
    if (spawns[mid].z <= id) lo = mid;
    else hi = mid - 1;
  }
  uvec4 rec = spawns[lo];
  int d = atomicAdd(deadCount, -1);
  if (d <= 0) { atomicAdd(deadCount, 1); return; }   // the pool is full
  uint pi = deadList[d - 1];
  Slot s = slots[rec.x];
  uint seed = pcg(id * 9781u + uSeed * 6271u + 17u);
  // where in the frame it was born (0 start .. 1 end): moving emitters leave an even trail; bursts all at the end
  float frac = (rec.w & 1u) != 0u ? 1.0 : (float(id - rec.z) + rnd(seed)) / float(max(rec.y, 1u));
  int type = int(s.shape.x);
  bool surf = s.shape.w > 0.5;
  vec3 p = vec3(0.0), dir = vec3(0.0, 1.0, 0.0);
  if (type == 1 || type == 2) {   // sphere / hemisphere: outward
    dir = randDir(seed);
    if (type == 2) dir.y = abs(dir.y);
    p = dir * s.shape.y * (surf ? 1.0 : pow(rnd(seed), 1.0 / 3.0));
  } else if (type == 3) {   // cone: from a disc of the radius, inside the angle round +y
    float a = rnd(seed) * 6.2831853, r = s.shape.y * (surf ? 1.0 : sqrt(rnd(seed)));
    p = vec3(cos(a) * r, 0.0, sin(a) * r);
    float ct = mix(cos(s.shape.z), 1.0, rnd(seed)), st = sqrt(max(1.0 - ct * ct, 0.0));
    float b = rnd(seed) * 6.2831853;
    dir = vec3(st * cos(b), ct, st * sin(b));
  } else if (type == 4) {   // box
    vec3 u = vec3(rnd(seed), rnd(seed), rnd(seed)) * 2.0 - 1.0;
    if (surf) { int ax = int(rnd(seed) * 3.0); u[ax] = u[ax] < 0.0 ? -1.0 : 1.0; }
    p = u * s.box.xyz;
  } else if (type == 5) {   // circle in the xz plane: outward (rings, shockwaves)
    float a = rnd(seed) * 6.2831853, r = s.shape.y * (surf ? 1.0 : sqrt(rnd(seed)));
    dir = vec3(cos(a), 0.0, sin(a));
    p = dir * r;
  } else if (type == 6 && s.speed.w > 0.5) {   // mesh surface: a stored point and its normal
    uint k = uint(s.box.w) + min(uint(rnd(seed) * s.speed.w), uint(s.speed.w) - 1u);
    p = meshPts[k * 2u].xyz;
    dir = meshPts[k * 2u + 1u].xyz;
  }
  if (s.speed.z > 0.0) dir = normalize(mix(dir, randDir(seed), s.speed.z) + vec3(0.0, 1e-4, 0.0));
  vec4 a = s.spawnPrev * vec4(p, 1.0), b = s.spawnXf * vec4(p, 1.0);
  vec3 pos = mix(a.xyz, b.xyz, frac);
  vec3 vdir = normalize(mat3(s.spawnXf) * dir + vec3(0.0, 1e-6, 0.0));
  vec3 vel = vdir * mix(s.speed.x, s.speed.y, rnd(seed)) + s.emitVel.xyz;
  float life = max(mix(s.life.x, s.life.y, rnd(seed)), 0.01);
  float size = mix(s.emitVel.w, s.life.z, rnd(seed));
  float rot = s.life.w > 0.5 ? rnd(seed) * 6.2831853 : 0.0;
  float rs = s.rot.x * (0.5 + 0.5 * rnd(seed)) * (rnd(seed) < 0.5 ? -1.0 : 1.0);
  float early = (1.0 - frac) * uDt;   // simulated in this frame's SIM: start it back by the part of the frame it missed
  Particle P;
  P.posAge = vec4(pos - vel * (uDt - early), -(uDt - early));
  P.velLife = vec4(vel, life);
  P.info = uvec4(rec.x, pcg(seed), floatBitsToUint(size), packHalf2x16(vec2(rot, rs)));
  particles[pi] = P;
  uint ai = atomicAdd(aliveCount, 1u);
  aliveCur[ai] = pi;
  atomicAdd(emitted, 1u);
}
#endif

#ifdef KICK
void main() {
  simArgs[0] = (aliveCount + 255u) / 256u;
  simArgs[1] = 1u;
  simArgs[2] = 1u;
  aliveNew = 0u;
  subRecords = 0u;
}
#endif

#ifdef SUBKICK
void main() {
  uint n = min(subRecords, uSubCap);
  subArgs[0] = (n + 63u) / 64u;
  subArgs[1] = 1u;
  subArgs[2] = 1u;
}
#endif

#ifdef SUBEMIT
// one event: its count of particles of the target slot, at the event's place, flung out in every direction (spread
// by the target's own speed and spread), with a share of the parent's velocity
void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= min(subRecords, uSubCap)) return;
  SubEvent ev = subEvents[id];
  uint ts = floatBitsToUint(ev.posSlot.w);
  Slot s = slots[ts];
  mat3 R = mat3(s.toWorld);
  vec3 posL = transpose(R) * (ev.posSlot.xyz - s.toWorld[3].xyz);
  vec3 velL = transpose(R) * ev.velCount.xyz;
  uint n = uint(ev.velCount.w);
  uint seed = pcg(id * 7919u + uSeed);
  for (uint k = 0u; k < n; k++) {
    int d = atomicAdd(deadCount, -1);
    if (d <= 0) { atomicAdd(deadCount, 1); return; }
    uint pi = deadList[d - 1];
    vec3 dir = randDir(seed);
    vec3 vel = dir * mix(s.speed.x, s.speed.y, rnd(seed)) + velL;
    float life = max(mix(s.life.x, s.life.y, rnd(seed)), 0.01);
    float size = mix(s.emitVel.w, s.life.z, rnd(seed));
    float rot = s.life.w > 0.5 ? rnd(seed) * 6.2831853 : 0.0;
    float rs = s.rot.x * (0.5 + 0.5 * rnd(seed)) * (rnd(seed) < 0.5 ? -1.0 : 1.0);
    Particle P;
    P.posAge = vec4(posL + vel * uDt * rnd(seed), 0.0);
    P.velLife = vec4(vel, life);
    P.info = uvec4(ts, pcg(seed), floatBitsToUint(size), packHalf2x16(vec2(rot, rs)));
    particles[pi] = P;
    uint ai = atomicAdd(aliveNew, 1u);
    aliveNext[ai] = pi;
    atomicAdd(subMade, 1u);
  }
}
#endif

#ifdef SIM
// camera-relative position of a pixel at a linear view depth
vec3 viewPos(vec2 uv, float z) { return uCamRot * vec3((uv * 2.0 - 1.0) * uTan * z, -z); }
float linDepth(ivec2 px) {
  float d = texelFetch(uDepth, clamp(px, ivec2(0), ivec2(uScreenPx) - 1), 0).r;
  return d > 0.0 ? uNear / d : 1e30;
}

// a sub-emitter event at slot-local pos with slot-local vel (the parent particle's slot s)
void subEvent(Slot s, vec3 pos, vec3 vel, float trigger) {
  if (s.sub.x < 0.5 || (int(s.sub.z) & int(trigger)) == 0) return;
  uint k = atomicAdd(subRecords, 1u);
  if (k >= uSubCap) return;
  mat3 R = mat3(s.toWorld);
  subEvents[k].posSlot = vec4((s.toWorld * vec4(pos, 1.0)).xyz, uintBitsToFloat(uint(s.sub.x) - 1u));
  subEvents[k].velCount = vec4(R * vel * s.sub.w, s.sub.y);
}

void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= aliveCount) return;
  uint pi = aliveCur[id];
  Particle P = particles[pi];
  Slot s = slots[P.info.x];
  float age = P.posAge.w + uDt;
  if (age >= P.velLife.w) {
    subEvent(s, P.posAge.xyz, P.velLife.xyz, 1.0);
    uint d = uint(atomicAdd(deadCount, 1));
    deadList[d] = pi;
    return;
  }
  vec3 pos = P.posAge.xyz, vel = P.velLife.xyz;
  vec3 g = s.grav.xyz;
  if (s.grav.w > 0.0) {   // a planet's pull (inverse square toward its centre)
    vec3 dc = s.gravC.xyz - pos;
    float r2 = max(dot(dc, dc), 1.0);
    g += dc * inversesqrt(r2) * (s.grav.w / r2);
  }
  vel += g * uDt;
  if (s.wind.w != 0.0) {   // curl-noise swirls (divergence-free: smoke curls instead of bunching up)
    vec3 q = pos * s.noise.x + vec3(0.031, 0.047, -0.023) * uTime;
    vel += texture(uCurl, q).xyz * s.wind.w * uDt;
  }
  float drag = s.gravC.w;
  if (drag > 0.0) {   // drag pulls it to the air's speed: the environment's wind field where it is, else the emitter's
    vec3 air = s.wind.xyz;
    if (uEnvOn != 0 && s.env.x != 0.0) air = transpose(mat3(s.toWorld)) * envWind((s.toWorld * vec4(pos, 1.0)).xyz) * s.env.x;
    vel = air + (vel - air) * exp(-drag * uDt);
  }
  pos += vel * uDt;
  float rot = unpackHalf2x16(P.info.w).x, rs = unpackHalf2x16(P.info.w).y;
  rot = mod(rot + rs * uDt, 6.2831853);

  // Ported from Wicked Engine WickedEngine/shaders/emittedparticle_simulateCS.hlsl (DEPTHCOLLISIONS)
  // (MIT, Copyright (c) Turanszki Janos): collide with what the camera sees, normal from three depth texels.
  bool hit = false;
  if (s.noise.y > 0.5) {
    mat3 R = mat3(s.toWorld);
    vec3 wp = (s.toWorld * vec4(pos, 1.0)).xyz;   // relative to the simulating camera (this view)
    vec4 clip = uViewProj * vec4(wp, 1.0);
    bool onScreen = clip.w > 0.05 && all(lessThan(abs(clip.xy / clip.w), vec2(0.999)));
    // off screen: the ground round the camera seen from above (vfx_particles.cpp heightMap)
    if (!onScreen && uHmapOn != 0) {
      vec4 hc = uHmapVP * vec4(wp, 1.0);
      vec2 huv = hc.xy * 0.5 + 0.5;
      if (all(greaterThan(huv, vec2(0.002))) && all(lessThan(huv, vec2(0.998))) && hc.z > 0.0 && hc.z < 1.0) {
        float gd = texture(uHmap, huv).r;
        float below = (hc.z - gd) * uHmapRange;   // metres under the ground's top surface here
        float size = uintBitsToFloat(P.info.z);
        if (gd < 0.9999 && below > -size * 0.25 && below < 0.5 + length(vel) * uDt * 2.0) {
          vec2 tx = vec2(1.0 / 512.0);
          float gx = (texture(uHmap, huv + vec2(tx.x, 0.0)).r - texture(uHmap, huv - vec2(tx.x, 0.0)).r) * uHmapRange;
          float gz = (texture(uHmap, huv + vec2(0.0, tx.y)).r - texture(uHmap, huv - vec2(0.0, tx.y)).r) * uHmapRange;
          vec3 ax = normalize(transpose(mat3(uHmapVP))[0]), az = normalize(transpose(mat3(uHmapVP))[1]);
          float texM = 2.0 / (length(vec3(uHmapVP[0][0], uHmapVP[1][0], uHmapVP[2][0])) * 512.0);   // metres per texel
          vec3 n = normalize(uHmapUp + (ax * gx + az * gz) / max(2.0 * texM, 1e-4));
          vec3 vw = R * vel;
          float vn = dot(vw, n);
          if (vn < 0.0) {
            vec3 vt = vw - n * vn;
            vw = vt * (1.0 - s.noise.w) - n * vn * s.noise.z;
            vel = transpose(R) * vw;
            age += P.velLife.w * s.collide.x;
            atomicAdd(collisions, 1u);
            hit = true;
          }
          if (below > 0.0) pos += transpose(R) * (uHmapUp * (below + size * 0.25));
        }
      }
    }
    if (onScreen) {
      vec2 ndc = clip.xy / clip.w;
      if (all(lessThan(abs(ndc), vec2(0.999)))) {
        vec2 uv = ndc * 0.5 + 0.5;
        ivec2 px = ivec2(uv * uScreenPx);
        float surf = linDepth(px);
        float size = uintBitsToFloat(P.info.z);
        float thick = 0.4 + length(vel) * uDt * 2.0;
        if (clip.w + size * 0.5 > surf && clip.w - size * 0.5 < surf + thick) {
          vec2 tx = 1.0 / uScreenPx;
          vec3 p0 = viewPos(uv, surf);
          vec3 p1 = viewPos(uv + vec2(tx.x, 0.0), linDepth(px + ivec2(1, 0)));
          vec3 p2 = viewPos(uv + vec2(0.0, tx.y), linDepth(px + ivec2(0, 1)));
          vec3 n = normalize(cross(p1 - p0, p2 - p0));
          if (dot(n, p0) > 0.0) n = -n;   // toward the camera
          vec3 vw = R * vel;
          float vn = dot(vw, n);
          if (vn < 0.0) {
            vec3 vt = vw - n * vn;
            vw = vt * (1.0 - s.noise.w) - n * vn * s.noise.z;
            vel = transpose(R) * vw;
            age += P.velLife.w * s.collide.x;
            atomicAdd(collisions, 1u);
            hit = true;
          }
          if (clip.w > surf) {   // pushed back out onto the surface
            vec3 out_ = p0 + n * (size * 0.25 + 0.01);
            pos = transpose(R) * (out_ - s.toWorld[3].xyz);
          }
        }
      }
    }
  }
  if (hit) subEvent(s, pos, vel, 2.0);
  if (age >= P.velLife.w) {
    if (!hit) subEvent(s, pos, vel, 1.0);
    uint d = uint(atomicAdd(deadCount, 1));
    deadList[d] = pi;
    return;
  }
  P.posAge = vec4(pos, age);
  P.velLife.xyz = vel;
  P.info.w = packHalf2x16(vec2(rot, rs));
  particles[pi] = P;
  uint ni = atomicAdd(aliveNew, 1u);
  aliveNext[ni] = pi;
}
#endif

#ifdef FINISH
void main() {
  aliveCount = aliveNew;
  aliveNew = 0u;
  viewArgs[0] = (aliveCount + 255u) / 256u;
  viewArgs[1] = 1u;
  viewArgs[2] = 1u;
}
#endif

#ifdef KEYS
uniform vec3 uPlanetCenter;
uniform vec3 uSkyColor;
uniform float uAmbient;

// sun (shadowed, reddened low), sky and the cluster's point/spot lights, at the particle's centre
vec3 particleLight(vec3 posRel, vec2 fragCoord) {
  vec3 up = normalize(posRel - uPlanetCenter);
  vec3 L = uSunDirF.xyz;
  float sunUp = dot(up, L);
  float day = smoothstep(-0.12, 0.08, sunUp);
  vec3 sunCol = uSunRadiance.rgb * mix(vec3(1.0, 0.45, 0.2), vec3(1.0), smoothstep(0.0, 0.35, sunUp)) * day;
  int cascade;
  float sh = day > 0.0 ? sunShadow(posRel, L, 1.0, cascade) : 0.0;
  vec3 col = sunCol * sh * 0.75 + mix(skyAverage(), skyIrradiance(up), 0.5);   // the sky light (skylight.glsl)
  vec3 V = normalize(-posRel);
  int n;
  col += 0.5 * (localLights(fragCoord, posRel, V, V, vec3(1.0), vec3(0.0), 1.0, 0.0, n) +
                localLights(fragCoord, posRel, -V, V, vec3(1.0), vec3(0.0), 1.0, 0.0, n));
  return col;
}

void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= aliveCount) return;
  uint pi = aliveCur[id];
  Particle P = particles[pi];
  Slot s = slots[P.info.x];
  vec3 wp = (s.toWorld * vec4(P.posAge.xyz, 1.0)).xyz - uCamOffset;
  float size = uintBitsToFloat(P.info.z) * (1.0 + s.collide.z * length(P.velLife.xyz));
  vec4 clip = uViewProj * vec4(wp, 1.0);
  float r = size * 1.5 + 0.1;
  // off screen (with a margin of its size): not drawn in this view
  bool vis = clip.w > -r && all(lessThan(abs(clip.xy), vec2(clip.w) + r / uTan));   // (clip x = view x / tan)
  vis = vis && dot(wp, wp) < 4.0e10;
  if (!vis) { keys[id] = NB; return; }
  float dist = max(length(wp), 0.02);
  int b = int(clamp(log2(dist / 0.02) / log2(1.0e6) * float(NB), 0.0, float(NB - 1)));
  uint key = uint(NB - 1 - b);   // far first
  keys[id] = key;
  atomicAdd(buckets[key], 1u);
  if (s.rot.z > 0.5) {
    vec2 fc = (clip.xy / max(clip.w, 1e-3) * 0.5 + 0.5) * uScreenPx;
    plight[pi] = vec4(particleLight(wp, fc), 1.0);
  }
}
#endif

#ifdef PREFIX
shared uint partial[1024];
void main() {
  uint t = gl_LocalInvocationID.x;
  uint v[4];
  uint sum = 0u;
  for (int k = 0; k < 4; k++) { v[k] = buckets[t * 4u + uint(k)]; sum += v[k]; }
  partial[t] = sum;
  barrier();
  // Hillis-Steele inclusive scan over the 1024 partial sums
  for (uint off = 1u; off < 1024u; off <<= 1u) {
    uint add = t >= off ? partial[t - off] : 0u;
    barrier();
    partial[t] += add;
    barrier();
  }
  uint run = partial[t] - sum;   // exclusive
  for (int k = 0; k < 4; k++) { buckets[t * 4u + uint(k)] = run; run += v[k]; }
  if (t == 1023u) {
    drawArgs[0] = partial[1023] * 6u;
    drawArgs[1] = 1u;
    drawArgs[2] = 0u;
    drawArgs[3] = 0u;
  }
}
#endif

#ifdef SCATTER
void main() {
  uint id = gl_GlobalInvocationID.x;
  if (id >= aliveCount) return;
  uint key = keys[id];
  if (key >= uint(NB)) return;
  uint at = atomicAdd(buckets[key], 1u);
  drawList[at] = aliveCur[id];
}
#endif

#endif
