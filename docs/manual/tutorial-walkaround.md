# Make your first game: a 3D walk-around

In about twenty minutes you make a small world to walk round: a hill, a forest, a few things to push, a light that
spins, and a title screen. No programming is needed until the last (optional) step.

## 1. Make the project
1. **Project > New project...**
2. Type a name (for example `my_walk`) and pick **Plain flat world** at the bottom of the list.
3. Press **Create**. The editor opens the new project with an endless flat world, sea, sky and a sun that moves.

> Everything you make lives in `projects/my_walk/`: scenes, scripts, models and settings. You can copy that folder
> to another computer.

## 2. Walk round
Press **F5** (Play). You walk with **W A S D**, jump with **Space**, run with **Shift**, and look with the mouse.
A gamepad works at once. **Esc** frees the mouse; **Shift+F5** stops. Everything goes back to how it was before you
pressed Play, so you can try things without breaking them.

## 3. Shape the land
1. Press **T** in the view for the terrain brush (or open **View > Scene > Tools**).
2. Choose *Add* and paint a hill with the left mouse button. *Dig* makes holes; *Smooth* and *Flatten* tidy up.
3. **Ctrl+Z** undoes a stroke.

## 4. Add things
Use the **Create** menu (or right-click the ground in the view):
- **Create > World > Pine forest** and **Grass**: trees and grass scattered over the land by rules (how steep, how
  high, how dense). Select the forest and change *density* in the Inspector to see it change at once.
- **Create > Basic > Physics box** and **Physics ball**: press Play and push them about.
- **Create > Basic > Static platform**: something to jump onto.
- **Create > Lights > Point light**: a lamp. Change its *colour* and *intensity* in the Inspector.
- **Create > Audio > Sound source**: a sound in the world. It gets louder as you walk up to it.

Move what you made with **W** (move), **E** (rotate) and **R** (scale) and drag the arrows. **End** drops the
selection onto the ground. **F** frames it in the view.

## 5. Save
**Ctrl+S** saves the scene into `scenes/`. The project starts there next time.

## 6. Make it spin (optional, a first script)
1. In the **Console** type `script.new Spinner` and press Enter. It makes `scripts/spinner.lua`.
2. In the **Assets** panel open the `scripts` folder and double-click `spinner.lua`: it opens in the **Code** panel.
   Replace the text with the spinner from [Scripting in Luau](scripting-luau.md) and press **Ctrl+S**.
3. Select the point light. In the Inspector press **Add component > Script**, and in *Behaviour* pick
   `lua:scripts/spinner.lua` (under *Scripts (Luau)*).
4. Press Play: the light turns. Change *speed* while it plays; the change shows at once.

## 7. Play it like a player
- **F6** (Run in window) starts the game in its own window, as a player sees it: the pause menu (**Esc** or
  **Start**), Options (graphics, controls, sound, language), saving and loading.
- **Project > Export (standalone build)** makes a folder you can give to people. Started from there, the game opens
  on its title screen. See [Exporting](exporting.md).

## Where next
- [Scenes, entities and components](scenes-and-entities.md): what the Hierarchy and Inspector really show.
- [Prefabs](prefabs.md): make something once, place it many times.
- [Input actions](input-actions.md): add your own buttons.
