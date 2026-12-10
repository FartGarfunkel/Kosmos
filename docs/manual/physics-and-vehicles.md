# Physics and vehicles

Things fall, roll, bump, float and break by themselves once they have a body. Kosmos uses the Jolt physics engine.

## Make something solid
Add a **RigidBody** (or use **Create > Basic > Physics box / ball / capsule**):
- *shape*: Box, Sphere, Capsule, Cylinder, or **Mesh** / **Convex** made from the entity's model (Convex can split a
  model into several *hulls* so a chair or a rock collides well).
- *size*: half the box's width, height and depth (or the radius).
- *motion*: **Static** never moves (walls, floors), **Dynamic** falls and gets pushed, **Kinematic** is moved by
  scripts or animations and pushes others (lifts, doors on rails).
- *density* (how heavy), *restitution* (bounciness), *continuous* for fast things so they don't pass through walls.
- *layer*: what collides with what (Debris doesn't push players, for example).

Settings can change while the game runs: a felled tree trunk that was **Static** starts falling the moment a script
switches it to **Dynamic** (`log:set("RigidBody.motion", "Dynamic")`), with its weight from its size and density. A
new size or shape works the same way (the body is made again where the entity is).

The terrain, building grids and the planets collide by themselves.

## Trigger zones
Tick *isSensor*: the body notices what enters and leaves, but nothing bumps into it. **Create > Gameplay > Trigger
zone** is one. Scripts hear `contact(ev)` with `ev.kind == "TriggerEnter"` or `"TriggerExit"` and `ev.other`.
*triggerTags* makes it notice only entities with those tags.

## Joints
A **Joint** connects two bodies: *type* Fixed, Point, Hinge (a door), Slider (a drawer), Distance (a rope), Cone
(a shoulder). *Limits* stop it at angles, a *Motor* turns or slides it, and *breakForce* / *breakTorque* let it snap.
**Create > Gameplay > Door on a hinge (physics)** is an example.

## Water
**Create > World > Water pool (swim)**: players swim, and bodies float or sink by their density. The sea of a world
does the same, waves included.

## Soft bodies
A **SoftBody** component makes cloth, flags, ropes, rope bridges and jelly that move in the wind
(`softbody.demo` in the Console shows each).

## Vehicles
**Create > Vehicles**: car, truck, motorbike, tank. Walk up and press **F** (pad **Y**) to get in; the *Car*
behaviour drives it, with a chase camera and a speedometer. The **Vehicle** component has every setting, in groups:
- *Wheels* (how many axles, where they are, size), *Suspension* (travel, stiffness, damping, anti-roll),
- *Tyres* (*grip*, steering angle, brakes), *Engine* (torque, rpm, *gears*, automatic or not, which wheels drive),
- *Body* (*maxPitchRollDeg*: 180 lets it roll over).

More from the Console: `vehicle.spawn hover` (a hovercraft) or `vehicle.spawn flyer`, `vehicle.hitch` (a trailer),
`vehicle.info` (speed, revs, gear). Vehicles dent where they hit things and their parts (wheels, engine, doors) can
be damaged, swapped and repaired: the **Vehicle** panel shows them (`vehicle.parts`, `vehicle.repair`).

Ships fly with their own controls: see [Make your first game: space with ships](tutorial-space.md).

## Checking physics
- `physics.debug` draws every collision shape.
- The **Physics** panel (**View > Simulation > Physics**) counts bodies, vehicles and joints, turns the debug drawing on (shapes, contacts,
  joints and wheels, velocities) and sets which collision layers collide.

See also: [Make your first game: driving](tutorial-driving.md), [Scripting in Luau](scripting-luau.md)
(`:impulse`, `physics.raycast`).
