# Audit C: simulation, animation, AI and gameplay kits (2026-12-09)

Read-only audit. Nothing was built, edited or run.

Path prefixes:
- `K/` = `~/Documents/AI Projects/DokuQuest-Space/Kosmos/`
- `DQ/` = `…/DokuQuest-Smooth/`
- `REF/` = `~/.cache/kosmos-ref/`

Licences (RESEARCH §28.1): Godot, Esoterica, Torque3D, Wicked, godot_voxel and BehaviorTree.CPP are MIT, so code may be
ported with a header and a NOTICES row. DokuQuest is the owner's own code.

## 0. Verdict in five lines
1. **Kosmos's physics foundation is better than DokuQuest's.** It has Jolt in double precision, real rigid bodies,
   joints, Jolt vehicles, radial gravity and a Recast navmesh; DokuQuest has hand-written AABB-vs-voxel collision.
   Keep Kosmos's core.
2. **DokuQuest is far ahead on everything that makes a game feel good and easy to make:**
   - movement feel: acceleration, coyote time, jump buffer, ledges, swimming, crawling, ladders;
   - camera rigs and "juice";
   - a tuned flight model, jetpack and ship handling;
   - combat timing, damage, stats, items, crafting;
   - creature "life" animation, weather and wind.

   Almost none of these exist in Kosmos today, and most can be made general.
3. **The "character sinks ~2 cm/s" bug is almost certainly gravity added while grounded.** Jolt projects it onto the
   (never perfectly flat) terrain triangle, so the capsule creeps downhill at g·h·sinθ, which is 2 cm/s at 7°.
   The fix is about 10 lines (§2.1).
4. **The walking camera and props judder at refresh rates other than 60 Hz.** Vehicles extrapolate their drawn pose,
   but characters and props are drawn at the raw 60 Hz physics pose (§2.2). It is cheap to fix and players notice it
   immediately.
5. **The biggest structural gap for the space game is ship interiors as their own physics frame.** DokuQuest's "ship
   realm" pattern does this. For every other game type, the biggest gaps are the missing gameplay kits: interaction,
   health/damage, items, camera rigs and AI decision-making.

## 1. Best-of table

Notes on the columns:
- Effort: S < 1 day, M 1–3 days, L ≥ 1 week.
- Impact: ★ to ★★★, with the game types it matters most for (S space, D driving, F voxel shooter, R RPG, M online
  world, 2 2D).
- "anim🔄", "voxel🔄" and "net🔄" mean an agent is already building it; I did not re-audit that work.

### Physics
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| Rigid bodies, joints, layers, queries, contact events | ✅ Jolt 5.3, double precision (`K/engine/physics.cpp`) | Hand-written AABB-vs-voxel (`DQ/src/sim/physics.cpp`) | Jolt itself | — | **Keep** Kosmos | — | — |
| Planet gravity | Inverse square, active frame only, clamped at r ≥ R/2 (`K/engine/scene.cpp:122`) | Constant per realm; gravity plates in ships | — | ✅ | **Improve**: linear inside the planet; fold centrifugal into an "effective g"; fictitious forces for fast bodies (§2.6) | S | ★★ S |
| Moving frames: walking inside a flying ship or RV | One Jolt world = the active planet frame | Ship realm: the rooms never move, only the ship's pose does (`DQ/src/sim/ship_flight.h:4-12`) | Jolt supports several `PhysicsSystem`s | Idea | **Port the idea**: a sub-frame physics world per ship interior (§2.6) | L | ★★★ S D |
| Physics materials (friction, ice, mud, footstep sounds) | None. Mesh triangles get material 0 (`physics.cpp:1213`); all terrain friction is 0.8 (`K/engine/planet.cpp:592`) | Block flags slow, slippery, bouncy, sticky, and skates (`DQ/src/sim/player.cpp:220-230, 328-337`) | Jolt `PhysicsMaterial` per triangle; `VehicleConstraint::SetCombineFriction` (`Jolt/…/VehicleConstraint.h:87`); `CharacterBase::GetGroundMaterial` | ✅ | **Merge**: voxel material → `PhysicsMaterial` (§2.4) | M | ★★★ D S |
| Drawn pose between physics steps | Vehicles extrapolate (`K/engine/physics_components.cpp:359-380`); characters and props do not | — | Godot 4.4 physics interpolation (idea) | ✅ | **Improve** (§2.2) | S | ★★★ all |
| Character controller | `CharacterVirtual`; velocity changes instantly; gravity added on the ground (creep) | Acceleration 14 / 3 / 2 (ice), coyote 0.13 s, buffer 0.14 s, sneak edge guard, crawl, swim (`DQ/src/sim/player.cpp:144-475`) | Godot `REF/godot/scene/3d/physics/character_body_3d.cpp:156-251` (stop_on_slope, block_on_wall) and `:362-394` (constant_speed, snap) | ✅ | **Merge**: DokuQuest feel on Jolt (§2.1, §2.3) | M | ★★★ all |
| Traversal: ledge, climb, ladder, rope, glide, dodge, dash | None | Ledge hang/shimmy/climb (`player.cpp:155-174, 340-366, 439-457`); `rope_swing.h`; `elytra.h`; ladders (`:269-282`); dodge/dash (`:232-243`) | Esoterica `REF/esoterica/Code/Game/Player/StateMachine/` (action state machine: Move/Jump/Falling/Dodge/Slide/Interact) | ✅ | **Port** as character abilities driven by a small action state machine | M | ★★ R F S |
| Jetpack, zero-G, magnetic boots | Fixed 16 m/s² jet in game code (`K/projects/kosmos/game/game.cpp:142-147`) | `JetModel` (`DQ/src/sim/jetpack.h`); damper model (`flight_model.cpp`, 80 lines); mag boots (`player.cpp:427-437`); numbers in `DQ/data/space/flight.json` | — | ✅ | **Port** (copy nearly as is) | S | ★★★ S |
| Wheeled / tracked / motorbike | ✅ Jolt `VehicleConstraint`, four presets, Car behaviour (`K/engine/vehicles.cpp`) | Carts, boats, sail ship, riders standing on decks (`DQ/src/sim/vehicles.h`) | Jolt samples; Torque3D `wheeledVehicle.cpp` (ideas) | ✅ | **Keep and improve** (§2.5) | S–M | ★★★ D |
| Hover and flying vehicles, ships | None | Six tuned ship "handlings" (`DQ/src/sim/ship_flight.{h,cpp}` with `data/space/ship_flight.json`); `ship_fly.cpp` covers take-off, landing helper and ground avoidance | Torque3D `REF/torque3d/Engine/source/T3D/vehicles/hoverVehicle.cpp:686` and `flyingVehicle.cpp:512` (`updateForces`) | ✅ | **Port** DokuQuest's model as a `Flyer` component on a Jolt body; use Torque3D's stabiliser springs for hovercraft | M–L | ★★★ S D |
| Buoyancy and water | Ocean sphere or plane only; whole-body; flat surface; cars float like corks; characters can't swim | Swim, tread water, dive, water drag (`player.cpp:245-268`) | Wicked `REF/wicked/WickedEngine/wiPhysics_Jolt.cpp:2476-2546` (wave-height buoyancy, water volumes, "entered water" events) | ✅ | **Improve** (§2.7) | M | ★★★ S D R |
| Fluid simulation | None | Block liquids | Wicked `wiEmittedParticle` (GPU SPH) | — | Later; the voxel/water agents' area | L | ★ |
| Cloth, ropes, soft bodies | None | Rope drawn as a swaying chain; `hip_swing.cpp` pendulum | Jolt SoftBody plus Wicked `wiPhysics_Jolt.cpp:386+` (cloth from a mesh with pinned weights, wind) | ✅ | **Port** Wicked's soft-body glue (capes, flags, tow ropes) | M | ★★ |
| Destruction, explosions | voxel🔄 | `DQ/src/sim/explosion.cpp:12` (`explode(power)`: hurt, knockback, 30% drops); `cavein.cpp` | godot_voxel `REF/godot_voxel/edition/floating_chunks.cpp:119` (`separate_floating_chunks`) | ✅ | voxel agent. Add an engine `explode()` (§3) | M | ★★ F S |

### Animation
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| Graphs, blend spaces, foot IK, look-at, ragdoll | anim🔄 (`~/.cache/kosmos-worktrees/anim/engine/anim.h`: state machines, 1D/2D blends, layers, events, root motion, FootIK, LookAt, IKTarget, Jolt Ragdoll) | Per-kind sine walks; verlet ragdoll (`DQ/src/sim/ragdoll.h`) | Esoterica `Graph/`; Godot IK | — | **Keep** the anim branch. DokuQuest's verlet ragdoll is not needed. | — | — |
| Motion warping (vaults, ledge climbs, lunges onto targets) | None | Attack `lunge` (`DQ/src/sim/attack_moves.h`) | Esoterica `REF/esoterica/Code/Engine/Animation/AnimationRootMotionWarp.cpp` and `Graph/Nodes/…TargetWarp.cpp` / `…OrientationWarp.cpp` | ✅ | **Port** after anim merges | M | ★★ R F |
| Powered ragdoll, hit reactions | Ragdoll on/off with blend-back | Death crumple, flinch | Esoterica `…_PoweredRagdoll.cpp`; Jolt `Ragdoll::DriveToPoseUsingMotors` | ✅ | **Port** | M | ★★ |
| Secondary motion: tails, ears, hair, dangling gear | None | Life layer (`DQ/src/sim/creature_rig.cpp:734 rigPose`: tail springs, ear twitch, turn lean, breathing, shake dry); `hip_swing.cpp:16` damped pendulum | Godot `REF/godot/scene/3d/spring_bone_simulator_3d.cpp` plus `spring_bone_collision_{sphere,capsule,plane}_3d.cpp` | ✅ | **Port Godot**, add DokuQuest's turn lean, idle twitch and "dangler" as options | M | ★★ all |
| Procedural chains: snakes, fish, wings, tentacles | None | `DQ/src/sim/beast_anim.cpp` expression VM with chainSwing / chainWave / chainFlap | Godot `fabr_ik_3d.cpp`, `ccd_ik_3d.cpp`, `spline_ik_3d.cpp` | ✅ | **Port** as a "ProceduralChain" graph node (needed by procedural creatures) | M | ★★ S |
| Retargeting (share clips between skeletons) | None | — | Godot `retarget_modifier_3d.cpp` | ✅ | **Port** | M | ★★ R M |

### AI
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| Navmesh and crowds | ✅ Recast/Detour tiles, planet tangent regions (`K/engine/nav.h`) | Grid A* (`DQ/src/sim/npc_path.cpp`) | Godot `REF/godot/modules/navigation_3d/nav_link_3d.cpp`; Detour `offMeshCon*` in `dtNavMeshCreateParams` | ✅ | **Improve**: jump/ladder/door links, one mesh per agent size class | M | ★★ R M |
| Long trips (across regions, planets, towns) | Fails across regions (ARCHITECTURE §9f) | Road and waystone graphs (`way_net.h`, villager roads); `traffic_avoid.h` for ships | — | Idea | **Build** a coarse graph (regions or roads) over the navmesh | M | ★★ M S |
| Decision-making | NavAgent modes only | A hand-coded "brain" per creature (`creature*.cpp`, `boss_brains.cpp`, `villager_ai.cpp`) | BehaviorTree.CPP v4 (MIT; **not fetched yet**); Esoterica `Game/NPC/Behavior/BehaviorSelector.h` | ✅ | **Vendor BehaviorTree.CPP**, with Kosmos action nodes (§3.8) | M | ★★★ R M F S |
| Perception: sight, hearing, memory | None | `hiddenFrom` (`effects.h`), temperament (easy-going/shy/curious), aggro ramps (`creature.h:102, 146`) | — | ✅ | **Build** (§3.8) | S–M | ★★★ |
| NPC body (gravity, pushing, knockback, swimming) | Kinematic agents with no physics | Mobs use the player's movement code; wall and ceiling climbers (`creature.h:167`) | — | ✅ | NavAgent steers a `Character` (one locomotion code path for player and NPC) | M | ★★ |
| Spawning, ecology, schedules | None | Habitats and rosters (`creature_spawn.cpp`); village routines (`villager_life.cpp`, `villager_jobs.cpp`, `villager_chores.cpp`) | — | Idea | `Spawner` and `Schedule` components (§3.8) | M | ★★ M R S |

### Gameplay kits
| Feature | Kosmos today | DokuQuest | Best external source | Compat | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| Interaction (prompt, use, hold, sit) | Hard-coded F key (`K/engine/vehicles.cpp:83-87`) | Interact/use, seats (`seatAt`), `usables.cpp` | Esoterica `PlayerAction_Interact.h` | ✅ | **Build** a kit (§3.1) | S | ★★★ all |
| Health, damage, death | None (physics Hit events only) | `DamageSource` (element, pierce, armour slot, hit part); armour formula (3.2%/pt, max 80%, at least 1/5 of the blow); hurt-handler registry (`DQ/src/sim/combat.h`); locational damage (`creature_rig.cpp:901 creatureBodyHit`) | Esoterica `Game/Damage/Components/Component_Health.h` | ✅ | **Port** (§3.2) | M | ★★★ F R M S |
| Stats, modifiers, status effects | None | Every number lists its sources (`gear_stats.h` StatLine / StatSource); clamp table (`balance.h` TALENTS); timed effects with levels (`effects.h`) | SRD 5.2 (CC-BY) | ✅ | **Port** (§3.3) | M | ★★ R M |
| Inventory and items | None (JSON in `Script::props`) | `DQ/src/core/itemstack.h` (id, n, wear, json tag); `inventory.h` (add/merge/remove/tags); `inv_ops.h` | — | ✅ | **Port** after stripping block-game keys (§3.4) | M | ★★★ S R M D |
| Crafting | None | `crafting.h` (shaped/shapeless grid, tags, keep/keepTool, gates); furnace, forge and heat (`heat.h`) | — | ✅ | **Port** (§3.4) | M | ★★ S R |
| Melee and ranged combat | None | Move table (`attack_moves.h`: len, turnLock, hitFrom, hitTo, recovery, lunge, reach, pierce); stamina, dodge, block, parry, posture (`combat_rpg.h`, `balance.h`); arrows against shields | Esoterica `PlayerOverlayAction_MeleeAttack.h` | ✅ | **Port**, with hit windows driven by anim events (§3.5) | M | ★★ R F M |
| Quests, dialogue, hints | None | Village quests; story tree with clue/hint (`rpg.h`); "what next" goals and first-time hints (`guidance.h`) | inkcpp (MIT) | ✅ | ink plus a quest state machine; port DokuQuest's hints and objectives UX | M | ★★ R M |
| Weather, wind and temperature as gameplay | `DayCycle` only | Fronts per biome, lightning, puddles and snow (`weather.h`); `wind_field.h` (a pure function of position and time); `heat.h` | — | ✅ | **Port** `windAt` and the weather queries (§3.7) | S–M | ★★ D S |
| Camera rigs | First person plus a one-ray third person (`K/engine/controllers.cpp:73-90`); chase cam with one ray against static only (`vehicles.cpp:219-254`) | `DQ/src/client/play.cpp:225-394`: bob, dip, roll, nod, hurt tilt, shake, FOV, eye easing, step rise, shoulder cam with side probe, 5-ray third person, chase lag and ground lift; `ship_flight.cpp:155 chaseCamOffsets`, `:163 freeLookStep` | Godot `spring_arm_3d.cpp` (shape cast); Esoterica `Component_PlayerCamera.h` and `…PlayerTargeting.h` | ✅ | **Port** as `CameraRig` (§3.6) | M | ★★★ all |
| Juice: shake, hit-stop, rumble, FOV kick | Rumble on crash only | Shake, hurt tilt, landing dip, sprint FOV +6 (`play.cpp:227-243`; `controller.cpp:440-444`) | — | ✅ | **Port** (§3.6) | S | ★★ all |

## 2. Physics quality and feel review (Kosmos), with concrete fixes

### 2.1 "A standing character sinks ~2 cm/s" (LOG.md:38): cause and fix

**Where it happens.** `K/engine/physics.cpp:314-346`, `CharacterImpl::substep`:
- On the ground it sets `nv = groundVelocity + want`.
- Then line 337 always adds `nv += g*dt`, a downward velocity of 9.81/60 = 0.1635 m/s every substep.

**What Jolt does with that velocity.** The contact solver cancels only the component along the contact normal
(`third_party/jolt/…/CharacterVirtual.cpp:915`: `new_velocity = velocity - relative_velocity.Dot(plane_normal) *
plane_normal`). On any triangle tilted θ from "up", the remainder `g·dt·sinθ` slides the capsule along the slope.

**Why it is the same every frame.** The ground branch resets the velocity each substep, so there is no growth: a
steady creep of 0.1635·sinθ m/s.
- That is 2.0 cm/s at θ ≈ 7°, the measured number.
- Surface-net triangles are never level: on planets "up" is radial and LOD0 facets tilt by a few degrees, and flat
  worlds have noise.
- Downhill motion reads as "sinking".
- It shows from play start, as logged.

Other candidates were checked and ruled out:
- `mSupportingVolume = Plane(Y, halfCyl)` correctly selects the lower hemisphere.
- The inner body is ignored by Jolt (`IgnoreSingleBodyFilterChained`).
- Colliders are chunk-local, so there is no float error.
- The safety net (`K/engine/app.cpp:597`) only acts at 0.5 m depth.

**Fix.** Replace the ground branch in `CharacterImpl::substep` with the following, which is what Godot does with
`floor_stop_on_slope` and `floor_constant_speed` (`character_body_3d.cpp:196, 362`):
```cpp
if (ground && (vertical - gv).Dot(up) < 0.1f) {
  Vec3 n = cv->GetGroundNormal();
  Vec3 w = want - n * want.Dot(n);                       // walk ALONG the ground plane...
  if (w.LengthSq() > 1e-8f) w = w.Normalized() * want.Length();   // ...at the asked speed (constant speed up/down hills)
  nv = gv + w;
  if (jumpQueued) nv += up * jumpSpeed;
  else nv += n * toJ(g).Dot(n) * dt;                     // only the NORMAL part of gravity: holds contact, no creep
} else { nv = vertical + horiz + (want - horiz) * k; nv += toJ(g) * dt; }
```
Optionally also call `cv->SetEnhancedInternalEdgeRemoval(true)` to remove ghost bumps at chunk seams.

**Verify.**
1. Play, wait 2 s, then call `player.info` twice 10 s apart: on terrain slopes from 0° to 40° the drift should be
   under 1 mm/s.
2. On a slope over 50° (the max slope) the character must still slide.
3. As a control, stand on a static `RigidBody` box tilted 10°: the bug reproduces at 2.8 cm/s and disappears after
   the fix.

**Coordinate with the netcode worktree.** It changes `physics.cpp` and the `Character` interface (`manual`,
`simulate()`, `refresh()`). Prediction replays this function, so land the fix before or with it.

### 2.2 Judder: drawn poses are raw 60 Hz physics
- `Physics::step` runs fixed 1/60 s substeps (`physics.cpp:439-458`).
- Vehicles are extrapolated by `stepRemainder()` (`physics_components.cpp:359-380`).
- Characters (`app.cpp:603`, and `controllers.cpp:74` builds the camera from `ch->position()`) and dynamic props
  (`app.cpp:606-613`) are drawn without it.
- So at 144 Hz the first-person camera holds for two or three frames and then jumps. This is felt as stutter, which
  is the opposite of "immersive".

Fix:
1. Keep `prev` and `cur` positions per character, updated in `step()` before each substep.
2. Expose `Character::drawPosition(alpha)` with `alpha = accum_/h`.
3. Feed the camera and `e->pos` from it. Interpolate characters rather than extrapolate them, so they don't overshoot
   into the ground on landing.
4. Extrapolate props the same way as vehicles.
5. Also smooth the eye height: Jolt `WalkStairs` teleports up to 0.4 m. Port DokuQuest's `viewRise`
   (`DQ/src/sim/player.h:27`), which rises at a rate matched to walking speed.

### 2.3 Character controller feel (port from DokuQuest on top of Jolt)
| Missing | DokuQuest numbers and code |
|---|---|
| Acceleration and deceleration (the velocity is set instantly today) | `k = min(1, accel*dt)`, accel 14 on ground, 3 in air, 2 on ice, 5 on skates (`player.cpp:230-243`) |
| Coyote time, jump buffer | 0.13 s and 0.14 s (`player.cpp:458-473`) |
| Crouch and crawl (the header comment claims crouch, but there is no code) | Eye 1.62 / 1.45 / 0.42 m (`player.h:22,33`); use Jolt `SetShape(shape, maxPenetration)` |
| Swim, tread water, dive | `player.cpp:245-268` (tread: target the waterline −1.3 m, ±0.3 m sine bob) |
| Sneak edge guard | `player.cpp:367-413` (already written for smooth land, using corner probes) |
| Landing event: fall damage, dip, dust, sound | `landT = 0.2` when the fall exceeds 1.2 (`controller.cpp:440-444`); add `Character::landed(speed)` |
| Riding a moving or rotating body | Jolt handles ground velocity, but the yaw does not turn with the platform. Rotate the controller's `q` by `GetGroundAngularVelocity()·dt` (planned for ships and RVs) |
| Size per entity | `Engine::character` hard-codes 1.8 / 0.35 (`app.cpp:406`); read it from Script props |

A smaller bug: the third-person ray in `controllers.cpp:81` does not ignore the character's own inner body, so
looking up from 0.28 m over the head can clamp the camera into the head. Expose `Character::bodyId()` and pass it as
`ignore`.

### 2.4 Physics materials: ice, sand and mud for tyres and feet
1. Add `friction`, `restitution`, `surface` (the sound/VFX class) and `grip` to `data/materials.json`.
2. Pass the dominant voxel material as the `IndexedTriangle` material index (`physics.cpp:1213` passes 0), with
   `MeshShapeSettings::mMaterials` holding a `KPhysicsMaterial : PhysicsMaterial` per entry.
3. Vehicles: `SetCombineFriction` scales the tyre curves by the ground material's grip. This is Arctic Drive's "icy
   road", and also suits a Pacejka-lite tyre via `SetTireMaxImpulseCallback`.
4. Characters: `GetGroundMaterial()` drives footstep sounds and slipperiness (DokuQuest's ice acceleration of 2).
5. Contact events gain `material` for impact sounds and decals.

### 2.5 Vehicles (`physics.cpp:879-1029`, `vehicles.cpp`)
- **Wheel casts use the Vehicle layer filter (`physics.cpp:1017`).** That layer collides with Character and Debris,
  so wheels can ride up onto a player's kinematic capsule, and rubble dips the chassis (the known Jolt issue, RESEARCH
  §19). Give `VehicleCollisionTesterCastCylinder` an object-layer filter of Static | Dynamic only; debris is still hit
  by the chassis.
- **Input uses raw SDL scancodes (`vehicles.cpp:78-99`).** Move it to `actions()` with `throttle`, `brake`, `steer`,
  `handbrake` and `interact`, so controls can be rebound and pads work everywhere (an owner rule).
- **The chase camera uses one ray against Static only (`vehicles.cpp:244-249`).** Use a 0.3 m `sphereCast` against
  Static | Dynamic | Vehicle (Godot's SpringArm), coming in fast and going out slowly. Also add DokuQuest's speed
  curve (`chaseCamOffsets`) and look-ahead.
- **Missing pieces:**
  - a flip-upright helper (`vehicle.reset`, or hold Y);
  - a trailer hitch helper (a Point joint plus electrics);
  - heavier solver settings for trucks and tanks (`mNumVelocityStepsOverride`);
  - per-wheel surface telemetry (for skid audio and VFX).
- **Buoyancy of cars:** a 1.3 t box of 5.3 m³ floats like a cork (Jolt buoyancy factor ≈ 4). Use a per-body
  buoyancy override and "flooding" (§2.7).
- **Later (RESEARCH §19): car parts, damage, physical cargo.** All of it relies on walking inside moving frames (§2.6).

### 2.6 Gravity, frames and large distances
- **Inside a planet**, `Body::gravityAt` (`scene.cpp:122`) is inverse-square, clamped at r = R/2, so g is 4× surface
  gravity at half depth. Uniform density gives `g = mu·r/R³` for r < R. This matters for Astroneer-style digging.
- **The rotating frame** (days of 20–90 min) is ignored:
  - Centrifugal ω²r is 0.055 m/s² at 2 km, which is negligible.
  - Coriolis 2ωv is about 1 m/s² at 100 m/s, which is 10% of g, so rockets and ships leaving the surface fly wrong.
  - Fix: either add `-2ω×v` for bodies above about 50 m/s in `OnStep` (with `Physics::frameSpin`), or switch fast
    ships to the planet's non-rotating frame. The second also prepares for ROADMAP Phase 3 frame switching.
- **Ship interiors: adopt DokuQuest's ship realm.** The interior is a separate, static frame with its own Jolt
  `PhysicsSystem` and gravity plates; the ship's pose moves in the outer world (`ship_flight.h:4-12`). People and
  cargo inside are then rock-stable at any speed or orbit. The same pattern serves RV and train interiors and space
  stations.
- **Large distances.** With Jolt double precision and chunk-local colliders (`planet.cpp:590`), the remaining float
  spots are small:
  - `wakeIn` builds a float `AABox` (about 0.25 m error at 2,000 km);
  - Jolt's broadphase bounds grow conservatively.

  Fine up to the ±2,000 km flat world. The world agent's floating origin is only needed for rendering and the network.

### 2.7 Water and buoyancy (`physics.cpp:213-241`, `physics_components.cpp:347-353`)
Today there is one global `Water` (sphere or plane):
- it is flat (rendered waves are ignored);
- drag is the same for all bodies;
- there are no water volumes (dug pools, lakes, rivers, ship ballast);
- characters can't swim;
- there are no splash events.

Plan (Wicked `wiPhysics_Jolt.cpp:2476-2546` does most of this on Jolt):
1. `WaterQuery waterAt(dvec3)` returns depth, surface point, normal, flow and density. It is shared by buoyancy,
   characters, audio, VFX and the renderer, and samples the same wave function as the ocean shader on the CPU.
2. A `WaterVolume` component: a box or convex shape on the Trigger layer with surface height, flow velocity
   (`ApplyBuoyancyImpulse`'s `inFluidVelocity`) and density. It is enough for rivers, pools and lava.
3. Per-body `buoyancy` multiplier and `floodRate`: a car loses buoyancy over 30–60 s and sinks.
4. Multi-point hull buoyancy for boats, so they pitch and roll on waves: apply it per sub-shape, or as 4–8 point
   forces.
5. `WaterEnter` / `WaterExit` contact events with the entry speed, for splashes and sound.
6. A character water state: wade, swim, tread, dive, using DokuQuest's numbers.

## 3. DokuQuest systems to generalise into engine kits (proposed APIs)

Style: components with `KFIELD`, Behaviour callbacks, `*.` commands on the live API, data in `data/*.json` with
project overrides, and few large files. Suggested files:
- `engine/gameplay.{h,cpp}`: interaction, health, stats, effects;
- `engine/items.{h,cpp}`: items, inventory, crafting;
- `engine/flight.cpp`: flyer, thruster, hover;
- `engine/camera_rig.cpp`;
- `engine/ai.{h,cpp}`: perception, brain, spawner, schedule.

Fishing, farming, husbandry, magic, villages and the story stay **game content**. Only their generic parts (timers,
growth stages, familiarity counters) belong in data or scripts.

### 3.1 Interaction
```cpp
struct Interactable : Component { std::string verb = "Use", action = "interact"; float range = 2.5f, hold = 0;
  bool needLook = true, enabled = true; std::string requires; };   // requires: item id / tag / fact
// Behaviour gains: std::function<bool(Scene&, Entity& self, Script&, u32 user, InteractPhase)> interact;
u32 interactTarget(int localPlayer);          // look ray + overlap; HUD prompt "[E] Drive Car" from action bindings
```
- The Car behaviour becomes the first user: the `F` key goes and `vehicle.enter` stays.
- Seats use `Seat : Component { dvec3 offset; std::string pose; bool exitLeft; }`, after DokuQuest's `seatAt` and
  `sitOn`.

### 3.2 Health and damage (from `DQ/src/sim/combat.h`, `creature_rig.cpp:901`)
```cpp
struct DamageInfo { float amount; std::string type, element; u32 attacker = 0; dvec3 point{0}; vec3 dir{0};
  float knockback = -1, pierce = 0; int bone = -1; bool bypassArmor = false, bypassInvuln = false; };
struct Health : Component { float hp = 100, maxHp = 100, regen = 0, regenDelay = 4, invuln = 0.25f, armor = 0;
  json resist; std::string onDeath = "ragdoll"; bool dead = false; };   // json resist {"fire": 0.5}
float damage(Scene&, u32 target, DamageInfo d);  // invuln → handlers → resist/armour (DQ: 3.2%/pt, ≤80%, ≥1/5 raw)
                                                 // → locational (head 1.75, limb 0.85, tail 0.7) → posture → events
void onHurt(const std::string& tagOrPrefix, std::function<float(Scene&, Entity&, float, const DamageInfo&)>);
void explode(Scene&, u32 frame, dvec3 at, float power, ExplodeOpts);  // terrain dig + impulses + damage + debris
```
- Events: `Behaviour::hurt` and `died`.
- Fall damage comes from `Character::landed`.
- The bone-to-region table belongs in the anim skeleton asset.

### 3.3 Stats, modifiers and effects (from `gear_stats.h`, `balance.h`, `effects.h`)
```cpp
struct Modifier { std::string stat, source; float add = 0, mul = 0, secs = -1; int level = 0; std::string stack = "refresh"; };
struct Stats : Component { json base; std::vector<Modifier> mods;   // timed mods = status effects
  float value(const std::string& s) const; StatLine explain(const std::string& s) const; };  // DQ StatLine: total + every source
```
- Clamps come from a data table, as DokuQuest's TALENTS rows do (`lo`, `hi`, `flatScale`).
- Add a `dice("2d20kh1+5", rngStream)` parser for SRD rules.
- Add a `balance.sim` command that runs time-to-kill and time-to-die tables, as DokuQuest's `test_balance.cpp` does.

### 3.4 Items, inventory and crafting (from `core/itemstack.h`, `inventory.h`, `inv_ops.h`, `crafting.h`)
```cpp
struct ItemDef { std::string id, name, icon, model; int maxStack = 64; float mass = 1; std::vector<std::string> tags; json data; };
struct ItemStack { std::string id; int n = 0; float wear = 0; json tag; };          // DQ's shape, wear as 0..1
struct Inventory : Component { int slots = 36; float maxMass = 0; std::vector<ItemStack> items; json equip; };
int invAdd(Inventory&, ItemStack&); int invRemove(Inventory&, std::string idOrTag, int n); int invCount(...);
u32 dropItem(Scene&, u32 frame, dvec3 pos, ItemStack, vec3 vel);   // a RigidBody pickup ("Free placement" roadmap)
struct Recipe { std::string id, station; std::vector<std::string> pattern; std::vector<std::pair<std::string,int>> in;
  ItemStack out; float seconds = 0; std::vector<std::string> keep; };
CraftMatch craftMatch(const std::vector<ItemStack>& grid, int W, const std::string& station);
```
- Inventories are saved through reflection and replicated as field patches.
- The UI comes from the RmlUi agent.

### 3.5 Combat moves (from `attack_moves.h`, `combat_rpg.h`)
- A data table holds DokuQuest's columns per move: `len`, `turnLock`, `hitFrom`, `hitTo`, `recovery`, `lunge`,
  `dmg`, `impact`, `strikes`, `reach`, `pierce`.
- The anim graph's events open and close the hit window.
- While it is open, a `sphereCast` sweeps from the weapon bone's previous position to its current one. The hit bone
  is then known for §3.2.
- Stamina, dodge (i-frames), block, parry window and posture/stagger come from DokuQuest's numbers (`STAMINA_MAX`
  100, `DODGE_COST` 30, `DODGE_TIME` 0.40 s, `POSTURE_PER_DMG` 2).
- Melee lunges use motion warping (Esoterica TargetWarp).

### 3.6 Camera rig (from `DQ/src/client/play.cpp:225-394`, `ship_flight.cpp:155-163`)
```cpp
struct CameraRig : Component { enum Mode { FirstPerson, Shoulder, Orbit, Chase, Cockpit } mode = FirstPerson;
  float distance = 4, height = 0.4f, side = 0.6f, radius = 0.25f, lag = 0.25f, fovKick = 6, bob = 1, tilt = 1;
  vec2 freeLook{80, 50}; float freeLookReturn = 0.8f; std::string speedCurve; };  // chase: back/up vs speed
void cameraShake(int player, float trauma); void cameraPunch(int player, vec3 dir);  // trauma² decays 1.5/s
```
- **First person:** a step dip `-sin²(ph)·0.05`, sway 0.03, roll 0.0055, nod 0.006; sprint FOV +6 eased at 8/s;
  eye height eased at 18/11 per s; `viewRise`; hurt tilt.
- **Shoulder:** a side probe at 0.85 m, then a back probe at 2.9 m.
- **Orbit:** a sphere cast that comes in at once and goes out at 5/s.
- **Chase:** slerp lag of `1-exp(-4·dt)`, a speed curve (back 28→40, up 2→10, gamma 1.5), and a lift over the
  ground.
- **Cockpit:** free look 80°/50° that returns in 0.8 s.
- **Lock-on:** Esoterica `Component_PlayerTargeting`.
- The built-in Character and Car behaviours use this rig, so every project gets good cameras with no code.

### 3.7 Flight and world queries
- **`Thruster`** is a component on a character or body. It wraps `FlightModel` (accel/top 6/7, boost 12/11,
  brake 12, settle 0.15, floor 2, fuel burn) and `JetModel` (tank 2.75 s, kick, hold, climb 12, refill), with magnetic
  boots as a per-character gravity override.
- **`Flyer`** is a ship on a Jolt dynamic body using DokuQuest's `ShipFlightNums::Engine`:
  - `thrustForce`, `maxSpeed`, `falloff`, `directionBrake`, `turnBrake`, `rollAutoTime`, and a PID follow;
  - `Steer`: mouse reticle with dead zone 30 px, full at 450 px, ease-out-expo, bank into turns;
  - ground avoidance: a soft layer at 23 m and a hard layer at 5.8 m;
  - landing helper: reach 40, max speed 20, max angle 45°, max slope 25°, hover 3.

  It applies forces under `gravityAt`, so it works around planets. Copy the handling JSON (fighter, light, heavy,
  heavyHover, corvette, hover).
- **`HoverCraft`:** Torque3D `HoverVehicle::updateForces` (stabiliser spring 30 / damping 10, gyro drag, roll/pitch
  restore).
- **World queries:**
  - `vec3 windAt(dvec3, double t)` (DokuQuest `wind_field.h`: a pure function, so all clients agree; used by
    particles, cloth, sails, flight drag and audio);
  - `float temperatureAt(dvec3)` (biome, altitude, night, weather);
  - `WeatherState` events (rain, snow, fog, storm) for gameplay such as grip, visibility and body heat.

### 3.8 AI
```cpp
struct Perception : Component { float sight = 25, fovDeg = 110, hearing = 15, memory = 8; std::string team, temper;
  /* rt */ std::vector<Seen> seen; };              // LOS = physics().raycast, throttled 5-10 Hz, round-robin
void aiNoise(u32 frame, dvec3 at, float radius, u32 source, std::string kind);   // gunshots, footsteps, digging
struct Brain : Component { std::string tree; json blackboard; };   // BehaviorTree.CPP XML asset, hot-reloaded
// built-in nodes: MoveTo/Follow/Wander/Patrol/Flee (NavAgent), FaceTarget, PlayAnim(trigger), Attack(move), Wait,
// Say(ink line), SetFact, IsVisible, InRange, HealthBelow; blackboard keys bound to Perception/Health/Stats
struct Spawner : Component { std::string table; float radius = 60, despawn = 120; int cap = 8; json rules; };  // habitat/biome/time/light
struct Schedule : Component { json entries; };      // [{from: "07:00", to: "12:00", place: "work", activity: "smith"}]
```
- Vendor BehaviorTree.CPP v4 (MIT; add it to `tools/fetch-refs.sh`). The imgui-node-editor tree view can come later.
- NavAgent should steer a `Character` (gravity, swimming, knockback, pushing).
- Add Detour off-mesh links (jump, ladder, door) with auto-generated ledge links, after Godot `nav_link_3d.cpp`.

## 4. Concurrent worktrees: the best source for what remains
- **anim** (`~/.cache/kosmos-worktrees/anim`). It already has graphs, blend spaces, layers, events, root motion,
  foot/look/two-bone IK and Jolt ragdolls. Next, from the sources in §1:
  - motion and orientation warping, and powered ragdoll (Esoterica);
  - spring bones and retargeting (Godot);
  - FABRIK, CCD and spline IK for creature chains (Godot);
  - the procedural-chain node and life layer (DokuQuest `beast_anim.cpp`, `creature_rig.cpp`).
- **voxel** (destruction). Best source is godot_voxel `edition/floating_chunks.cpp` (connected components, then
  bodies via the existing `makeGridShape`), with DokuQuest's `explode()` API shape and `cavein.cpp` support-span rule
  as an optional "immersive" setting.
- **netcode.** Character prediction needs the §2.1 fix first (a deterministic grounded step with no tangential
  creep). For driven vehicles, prefer client-authoritative movement with server checks over a full re-simulation.
  Jolt is not cross-platform deterministic unless built with `JPH_CROSS_PLATFORM_DETERMINISTIC`.

## 5. Prioritised top 15 (sources to port)
| # | What | Source to port or copy | Effort | Impact |
|---|---|---|---|---|
| 1 | Fix the slope creep (the "sinking"): ground-plane walking, only the normal part of gravity on the ground, edge removal | Godot `character_body_3d.cpp:196, 362`; fix in §2.1 | S | ★★★ |
| 2 | Interpolate drawn poses for characters and props (no judder at 144 Hz); step-rise eye smoothing | `DQ/src/sim/player.h:27 viewRise` | S | ★★★ |
| 3 | Character feel pack: acceleration, coyote and buffer, crouch/crawl shape swap, swim/tread/dive, sneak edge, landing events, moving-platform yaw, size props | `DQ/src/sim/player.cpp:144-475` | M | ★★★ |
| 4 | `CameraRig` (first person, shoulder, orbit sphere-cast, chase with lag and speed curve, cockpit free look, trauma shake, FOV kick) used by Character and Car | `DQ/src/client/play.cpp:225-394`; `ship_flight.cpp:155-163`; Godot `spring_arm_3d.cpp` | M | ★★★ |
| 5 | Physics materials per voxel material → tyre grip (`SetCombineFriction`), footsteps, slipperiness, impact sounds | Jolt `PhysicsMaterial`; `VehicleConstraint.h:87` | M | ★★★ |
| 6 | Interaction kit plus Health/Damage kit (pipeline, locational, knockback, death → ragdoll, `explode()`) | `DQ/src/sim/combat.h`; `creature_rig.cpp:873, 901`; `explosion.cpp:12`; Esoterica `Game/Damage` | M | ★★★ |
| 7 | Water kit: `waterAt`, `WaterVolume`, per-body buoyancy and flooding, hull points, enter events, character swimming | Wicked `wiPhysics_Jolt.cpp:2476-2546`; `DQ/src/sim/player.cpp:245-268` | M | ★★★ |
| 8 | `Thruster` (jetpack, zero-G dampers, mag boots) and `Flyer` (ship handling, reticle steering, landing helper) | `DQ/src/sim/flight_model.{h,cpp}`, `jetpack.{h,cpp}`, `ship_flight.{h,cpp}`, `ship_fly.cpp`, `data/space/{flight,ship_flight}.json` | M–L | ★★★ (S) |
| 9 | Items, inventory, crafting, plus world pickups | `DQ/src/core/itemstack.h`, `src/sim/inventory.h`, `inv_ops.h`, `crafting.h` | M | ★★★ |
| 10 | AI: `Perception`, `Brain` (vendored BehaviorTree.CPP), NavAgent driving a Character | BehaviorTree.CPP (MIT); Esoterica `Game/NPC/Behavior`; DokuQuest temperament and aggro | M–L | ★★★ |
| 11 | Ship and vehicle interiors as sub-frame physics worlds (walk inside moving ships and RVs) | DokuQuest ship-realm design (`ship_flight.h:4-12`); Jolt multi-`PhysicsSystem` | L | ★★★ (S D) |
| 12 | Vehicle polish: wheel-cast layer filter, actions input, sphere-cast chase cam, flip-upright, hitch, Torque3D hovercraft | `K/engine/physics.cpp:1017`, `vehicles.cpp:78-99, 219-254`; Torque3D `hoverVehicle.cpp:686` | S–M | ★★ |
| 13 | Stats, modifiers and status effects (with source breakdown) plus the melee move table, stamina and parry | `gear_stats.h`, `balance.h`, `effects.h`, `attack_moves.h`, `combat_rpg.h` | M | ★★ |
| 14 | Secondary and procedural animation: spring bones, life layer, chain nodes, warping, powered ragdoll (after the anim merge) | Godot `spring_bone_simulator_3d.cpp`, `fabr_ik_3d.cpp`; DokuQuest `beast_anim.cpp`, `hip_swing.cpp`; Esoterica `AnimationRootMotionWarp.cpp`, `…PoweredRagdoll.cpp` | M | ★★ |
| 15 | Gravity and navigation correctness: linear gravity inside planets, Coriolis or an inertial frame for fast bodies, Detour off-mesh links, a long-trip graph, `windAt` / `temperatureAt` | `K/engine/scene.cpp:122`; Godot `nav_link_3d.cpp`; `DQ/src/sim/wind_field.h`, `way_net.h` | M | ★★ |

## 6. Notes for whoever ports
- Each MIT port gets a `// Ported from <engine> <path> (MIT, Copyright …)` header and a row in
  `third_party/NOTICES.md`.
- When copying DokuQuest code, rename keys away from the block game (blocks → metres; `GRAVITY` 28 → `gravityAt`;
  the `JUMP_V` 8.6 b/s number needs rescaling to metres).
- DokuQuest's comment style is very long. Port the numbers and logic, not the prose.
- Keep the owner's rules: full controller support (every new kit binds through `actions()` with pad defaults); no
  hunger mechanic in any survival kit.
