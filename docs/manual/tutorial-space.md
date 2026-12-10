# Make your first game: space with ships

A star system you can walk on, fly a jetpack over, and leave in a ship: up through the air into orbit, across to
another planet, and down onto it, with no loading screens.

## 1. Make the project
**Project > New project...**, a name (`my_space`), and **Sandbox planet** (or **Plain star system** at the bottom
of the list), then **Create and open**. You start on a planet of a generated star system. Space projects wear a
jetpack: `data/flight/suit.json` in the project says `"jetpack": {"wear": true}`.

## 2. Walk and fly the suit
1. **F5** (Play). Walk with **W A S D**; the planet is round, so walk far enough and you see the horizon curve.
2. Hold **Space** in the air to fly with the jetpack (watch the fuel). **B** turns on magnetic boots, **Z** the
   dampers that stop you drifting in zero gravity.
3. **Esc** frees the mouse, **Shift+F5** stops.

## 3. Get a ship
While playing, type in the **Console**:
- `ship.spawn shuttle`: a shuttle lands in front of you. Walk up its ramp at the back; inside you can walk about
  while it flies. Go to the pilot's seat and press **E** (pad **X**) to sit down.
- `ship.spawn fighter`: a small ship you fly from outside. Stand next to it and press **F** (pad **Y**).

> Ships made in Play go away when you stop, like everything else made while playing. A Create-menu entry for ships
> is not there yet; game code and scripts can spawn them the same way (`run("ship.spawn shuttle")`).

## 4. Fly
| Keys (pad) | What they do |
|---|---|
| W / S (RT / LT) | Thrust forward / brake |
| Mouse (left stick) | Steer: the mouse moves a reticle that the ship follows |
| A / D (LB / RB) | Roll |
| Space / Ctrl (A / B) | Up / down. Hold down when low and slow to land |
| Shift (LS) | Boost |
| J, hold (RS) | Pulse drive: very fast travel between planets |
| Z (D-pad up) | Flight assist on/off (off: real space physics, you keep drifting) |
| V (Back) | Cockpit or chase camera |
| F (Y) | Stand up |

Fly straight up. The air thins, the sky goes black and you are in orbit: the ship now moves in the planet's space
frame, and its speed is carried over exactly. **View > Scene > Universe** shows where the other planets are. Point the ship
at one and hold **J** for the pulse drive. Slow down near it and fly into its air. Hold **Ctrl** low over flat ground to
land.

`ship.info` in the Console shows speed, altitude, air and gear. `ship.handling` lists the six ways a ship can
handle (fighter, light, heavy, heavyHover, corvette, hover); `ship.handling heavy` changes the flown ship's.

## 5. Change the worlds
- Stop, and select a planet in the Hierarchy: its **Terrain** settings change its size (*radius*), *seed*, *style*
  (smooth, blocks or sharp) and, under *Shape*, how high its continents, mountains and hills are. The planet is made
  again at once.
- **View > Scene > Universe** speeds up time to watch the orbits.
- `scene.system random` makes a whole new star system (it replaces the scene: save first if you want to keep yours).

## 6. Save and share
**Ctrl+S** saves the scene; **Project > Export (standalone build)** makes a folder to give away ([Exporting](exporting.md)).

## Where next
- [Physics and vehicles](physics-and-vehicles.md): ships are vehicles too; rovers and hovercraft drive on planets.
- [Networking](networking.md): fly together (ships, interiors and frames work online).
- [Making each game type](game-types.md): digging and building on planets.
