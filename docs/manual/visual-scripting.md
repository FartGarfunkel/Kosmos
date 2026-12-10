# Visual scripting (no code)

You can make things happen in your game without writing code. You connect boxes (**nodes**) with wires. A door that
opens when you use it, a coin you can pick up, an enemy that chases you: each is a small picture of boxes.

## Start from a ready-made one

Open **Create > Visual scripts** and pick one:

| Template | What it does |
|---|---|
| Door that opens when used | Press E (pad X) at it: it slides open. Again: it shuts. |
| Pickup that gives an item | Use it: the item goes into your backpack, and it disappears. |
| Enemy that chases | Wanders, chases you when it sees you, hits you when close, adds to the score when it dies. |
| Checkpoint | Walk through it: after dying, you come back here. |
| Score counter | Adds up points, shows them, and unlocks an achievement at the goal. |
| Empty visual script | One box to start from. |

The thing appears where you're looking, and its graph opens in **View > Visual Script**. Press **Play** to try it.

## Reading a graph

- **Red boxes are events**: *when* something happens ("On start", "When used", "Every 0.5 s", "Trigger / collision").
- **White wires** say what happens next, in order, from left to right.
- **Coloured wires** carry values: green numbers, pink text, red true/false, yellow positions, blue entities.
- **Blue boxes do something**: move, play a sound, give an item, show a message.
- **Grey boxes decide**: Branch (if), Delay, For each, Do once, Gate...
- **Purple boxes are variables**, values the graph remembers (score, open/shut...).
- **Coloured frames are comments**, notes that group boxes.

While the game plays, the wires that are running light up yellow, so you can watch it work.

## Changing a graph

- **Add a box:** right-click empty space (or press Space). Type what you want ("sound", "give", "wait") and press
  Enter.
- **Wire two boxes:** drag from a dot to another dot. A wire only fits pins that go together (a number into a
  number). Drop a wire on empty space and the list shows only the boxes that fit it.
- **Remove a wire:** Ctrl+click its dot. **Delete boxes:** select them and press Delete.
- **Change a value:** click the little field next to a dot (seconds, a sound's name, a message...). The panel on the
  left shows the selected box's settings and what it does.
- **Variables:** on the left. **entity** variables are per object and show in the Inspector, so each door can have
  its own height. **graph** variables are shared by every object using the graph (one score for all).
- **Moving around:** drag with the right or middle mouse button. The wheel zooms. **Home** shows everything.
  **Pop out (large)** gives the graph a big window.
- Ctrl+Z / Ctrl+Y undo and redo. Ctrl+C / Ctrl+V copy and paste boxes, even between graphs.
- **Ctrl+S saves.** The game uses your change right away, even while playing.

A box with a **red outline** has a problem: point at it to read what's wrong. The list on the left shows every
problem, and clicking one jumps to the box. While a graph has problems, the game keeps running the last good version.

## Give a graph to something else

Select an object in the scene and press **Attach to selection** in the Visual Script panel. In the Inspector, it's a
Script whose behaviour ends in `.vgraph.lua`.

## Finding mistakes

Select a box and press **F9** (or right-click it: Breakpoint). A red dot appears. Press Play: when that box runs, the
game stops and the debugger shows which box it's at ("visual script node: ..."), with the values around it. Continue
with F5, or step box by box with F10. See *Debugging a script* in the Luau scripting page.

## Under the hood

Each graph (`scripts/<name>.vgraph.json`) becomes a Luau script (`<name>.vgraph.lua`) when you save it. You can read
it in the panel's **Luau (generated)** tab. That's why graphs work wherever scripts do: in exported games, in mods,
and in multiplayer, where the server runs them and everyone sees the result.

The boxes come from the engine itself: every component setting (Get / Set Light.intensity...) and every scripting
function (items, health, quests, dialogue, tweens, timelines, sounds, UI, achievements...). New components appear as
new boxes by themselves.

For agents and scripts: `vgraph.create <template>`, `vgraph.open`, `vgraph.add <type> x y`, `vgraph.link`,
`vgraph.set`, `vgraph.var`, `vgraph.save`, `vgraph.compile`, `vgraph.attach`, `vgraph.break <node>`, `vgraph.trace`,
`vgraph.nodes [search]`.
