# Prefabs

A **prefab** is an entity (with its children and components) saved as a file, so you can place it again and again:
a lamp post, an enemy, a house, a car you tuned.

## Make one
Right-click the entity in the **Hierarchy** and pick **Save as prefab**. It is written to your project's `prefabs/`
folder as `<name>.prefab.json`. (Console: `prefab.save <entity> [name]`.)

## Place one
- Drag it from the **Assets** panel (folder `prefabs`) into the view: it lands where you drop it.
- Double-click it in the Assets panel: it is placed in front of the camera.
- Console: `prefab.spawn <name> [x y z]`.
- Scripts: `scene.spawn("prefabs/lamp.prefab.json", position)`.

Models (`.gltf`, `.glb`) are placed the same way, from the Assets panel or by dropping the file from your computer
onto the editor window.

## Copies, not links (yet)
A placed prefab is a **copy**: each one remembers which prefab it came from (its *PrefabLink* component), but changing
the prefab file later does not change copies already in your scenes. To change many at once, select them all (the
Hierarchy search finds them by name) and edit them together in the Inspector, or delete them and place the new
version. Live prefabs (edits reaching every copy, overrides, nested prefabs) are planned.

## Good uses
- Things you place often: props, pickups, enemies, lights.
- Things game code or scripts spawn while playing: bullets, dropped items, effects.
- A tuned vehicle or character to start from in another scene.

See also: [Scenes, entities and components](scenes-and-entities.md).
