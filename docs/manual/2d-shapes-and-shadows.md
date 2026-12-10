# 2D: polygon colliders, one-way platforms, light and shadow

## Polygon colliders

A **Collider2D** can be a box, circle, capsule or **Polygon**. Switch `shape` to Polygon and the collider starts as
the box it was. Then, in the 2D view with the entity selected:

- drag a white square to move a point (hold Ctrl to snap to 1/16 m)
- click a green **+** between two points to add one there
- Ctrl+click a point to remove it (three always stay)

The outline can be concave. Physics splits it into convex parts, shown as faint lines inside it. An outline whose
edges cross turns red: fix it, or the parts will be wrong. A negative scale mirrors the polygon. The `radius` field
rounds its corners a little.

From a terminal or an agent: `kctl shape2d.points <entity> '[[0,0],[2,0],[2,0.6],[0.6,0.6],[0.6,2],[0,2]]'`.
Without a list, the command shows the points and the convex parts.

## One-way platforms

Tick `oneWay` on a Collider2D. Bodies then pass up through it from below and land on its top. The top is the
entity's local +y, so rotate the entity to change which way it lets things through. In the 2D view, one-way
colliders are yellow with an arrow pointing to their top.

For tiles, set `"oneWay": true` on a tile in the tileset JSON. The tile's top is the tilemap's +y.

To drop down through a platform (down + jump), turn the player's collision with the platform's category off for a
moment (`Collider2D.category` / `mask`).

## Light occluders and shadows

1. Turn on `shadows` on a point **Light2D** (group *Shadows*). Also there: `shadowSoftness` (soft edges) and
   `shadowStrength` (how dark the shadow is).
2. Give the things that block light a **LightOccluder2D**:
   - `useCollider` on (default): the entity's Collider2D outline blocks the light (box, circle, capsule or polygon).
   - `useCollider` off: it has its own outline. Edit it in the 2D view like a polygon collider (violet). Turn
     `closed` off for an open line, like a fence.
   - `litItself` (default on): its own shape stays lit. Only its far side casts the shadow, so a crate is lit on
     the side facing the lamp and throws its shadow behind it.
3. A **Tilemap** with `occluder` on blocks light with its solid tiles (not one-way ones).

Each view has room for 16 shadowed lights; the ones nearest the view get them. The Tile Palette's *2D stats* shows
how many lights cast shadows and how many occluder edges there are (`kctl twod.stats` too).

Directional and ambient 2D lights cast no shadows.
