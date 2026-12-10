# Scenes, entities and components

Everything in a Kosmos game is made of three things.

## Scenes
A **scene** is one level or world, saved as a file in your project's `scenes/` folder (`scenes/main.json`). It holds
every entity and every setting. The project's *start scene* (Project > Project settings...) is the one a player
starts in.
- **File > New scene** (a flat world, an empty stage or a star system) opens it in a new tab under the view.
- **File > Open scene**, **Save scene** (**Ctrl+S**), **Save scene as...**, **Save all**, **Close scene**.
- A scene with unsaved changes is marked on its tab. The editor keeps autosave backups: **File > Recover autosave
  backup**.

## Entities
An **entity** is one thing in the scene: a tree, a car, a light, a spawn point, an invisible trigger box. Each has a
*name*, a *position*, *rotation* and *scale*, and may have **children** that move with it (the wheels of a car, the
lamp a player carries). The **Hierarchy** panel lists them as a tree; drag one onto another to make it a child.
- **Create** menu or right-click in the view: ready-made entities.
- **Create > Empty entity**: an entity with nothing on it yet.
- Select with a click, **Ctrl**-click adds, **Ctrl+A** selects all. **Del** deletes, **Ctrl+D** duplicates, **F2**
  renames, **F** frames it in the view. **Ctrl+Z** / **Ctrl+Y** undo and redo.
- The search box at the top of the Hierarchy finds entities by name; `#tag` finds those with a tag.

## Components
What an entity *is* comes from its **components**: blocks of settings shown in the **Inspector**.
- A **MeshRenderer** draws a model; a **Light** lights; a **RigidBody** makes it solid and fall; an **AudioSource**
  plays a sound; a **Script** gives it behaviour (a built-in one like *Character* or *Car*, or your own Luau script).
- **Add component** at the bottom of the Inspector adds one; the **x** on a component's header removes it; the **?**
  opens its help (every setting, its range and default).
- Hover any setting to read what it does. The round arrow beside a changed value puts it back to the default.
- Select several entities to change a setting on all of them at once.

**Help > Reference** lists every component and setting the engine has, generated from the running engine, so it is
always up to date.

## Play and Stop
**Play** (**F5**) starts the game in the editor. Everything that happens while playing (things breaking, moving,
being picked up) is undone when you press **Stop** (**Shift+F5**): the scene goes back to how you built it. Changes
you make in the Inspector while playing are kept only until Stop, so you can try values out. To keep a value, note
it, stop, and set it again (or save the game while playing: [Saving games](saving-games.md)).

## Tags
Tags are short words on an entity (`enemy`, `pickup`). Add them in the Inspector, under the name. Trigger zones and
AI senses can react only to entities with a tag, and scripts find them with `scene.tagged("enemy")`.

## Moving things precisely
**W** move, **E** rotate, **R** scale, **Q** select; **G** turns snapping on, **X** switches between the entity's own
axes and the world's. **End** drops the selection onto the ground. **Ctrl+1..9** stores a camera view, **1..9**
returns to it.

See also: [Prefabs](prefabs.md), [Editor basics](editor-basics.md).
