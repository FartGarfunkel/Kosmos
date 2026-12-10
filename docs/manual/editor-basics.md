# Editor basics

## The panels
- **Viewport**: the world. The bar above it has Play, Run in window, the tools and the snapping options. The tabs
  under it are your open scenes.
- **Hierarchy**: every entity in the scene. Click to select (**Ctrl** adds, **Shift** selects a range); drag one onto
  another to make it a child; right-click for more. **+ Create** adds a ready-made object.
- **Inspector**: the selected entity's settings, grouped by component. The search box at the top finds a setting by
  name. The **?** on a component opens its help, and hovering a setting explains it.
- **Assets**: the project's files with pictures. Drag a model or prefab into the view to place it. Drag a file onto
  a file field in the Inspector to use it there.
- **Console**: messages, and a place to type commands. **Ctrl+P** searches every action, command, entity and file.
- **Problems**: build errors, script errors and missing files. Click one to go to it.
- **History**: what was changed, by you or by an AI agent, and an Undo button for each step.
- **Getting Started** and **Help**: the checklist, the manual and the reference.

Every panel is in the **View** menu. **View > Reset layout** puts them back where they started.

## Adding things
- **Create** menu: lights, physics props, spawn points, trigger zones, doors, pickups, vehicles, NPCs, roads, rivers,
  forests, sounds, UI panels, building grids...
- **Right-click the ground** in the view: the same list, placed where you clicked.
- **Assets panel**: drag models and prefabs into the view.
- **From your computer**: drag files from your file manager onto the editor window, or use **File > Import...**. They
  are copied into the project's `assets/` folder. A model dropped on the view is placed where you dropped it.

## Shortcuts
| Keys | What they do |
|---|---|
| F5 / Shift+F5 | Play / Stop |
| F6 | Run the game in its own window |
| F7 | Build the game's C++ code (it swaps in while everything runs) |
| Q W E R | Select, Move, Rotate, Scale |
| T / B | Terrain brush / Build voxels |
| Right mouse + W A S D | Fly the camera (mouse wheel: speed) |
| F | Frame the selection |
| F2 | Rename |
| Del | Delete |
| End | Drop the selection onto the ground |
| Ctrl+C / Ctrl+V / Ctrl+D | Copy / Paste / Duplicate |
| Ctrl+Z / Ctrl+Y | Undo / Redo (your own steps; see History) |
| G / Shift+G | Snapping on or off / show the grid |
| X / P | Local or global gizmo axes / pivot |
| Ctrl+1..9 / 1..9 | Store / recall a camera position |
| Ctrl+P | Command palette: search everything |
| Ctrl+S / Ctrl+Shift+S | Save the scene / save every open scene |
| Ctrl+N / Ctrl+W | New scene / close the scene |
| F11 | Full screen |

## The terrain and build tools
Press **T** for the terrain brush, then pick what it does in the **Tools** panel: **Dig, Add, Flatten, Smooth** or
**Paint**. Hold the left mouse button in the view. **[** and **]** change its size, and the swatches pick the material.
**B** builds voxel grids: click the ground to start one, click a block to add the next, and **Shift**+click removes.

To let *players* dig and build while playing, use **Create > Gameplay > Player tools**. No code is needed.

## Undo and the History
Every change is one step in the **History** panel. **Ctrl+Z** undoes *your own* last step. If an AI agent changed
something after you, its work stays. You can undo any single step from the History panel, yours or the agent's. A
change that someone else touched since is kept, and a note tells you so.

## Scenes and saving
A project can have many scenes (levels, menus, test areas). Each open scene is a tab above the view. A dot on the tab
means it has unsaved changes. Kosmos also keeps a backup every two minutes: **File > Recover autosave backup**. If
Kosmos ever crashes, it starts again and offers to put your unsaved scenes back.
