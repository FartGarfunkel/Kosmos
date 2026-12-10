# Game UI

The game's menus, HUD, signs and screens are **UI documents**: `.rml` files that look like small web pages (HTML)
styled by `.rcss` files (CSS). Save one and the running game changes at once.

## What every game already has
You don't have to build the basics. Every Kosmos game has a **game shell**:
- a **title screen** (in exported games): Continue, New game, Load, Multiplayer, Options, Achievements (when the
  game has some), Credits, Quit;
- a **pause menu** (**Esc** / **Start**): Resume, Save, Load, Options, Multiplayer, quit;
- **Options**: graphics, controls with press-to-bind, audio, language, accessibility (text size, subtitles, colour
  filters), network;
- **save slots** with pictures, **credits** (your project's and every library's licence), **captions** and
  **notices**, on-screen keyboard and button prompts for gamepads.

To change one of these screens, copy it from the engine's `data/ui/shell/` into your project's `ui/shell/` folder
and edit the copy (for example `ui/shell/title.rml`). Your copy is used instead.

## Your own documents
- **Create > UI > UI: screen panel**: a document drawn on the screen (a HUD, a message).
- **Create > UI > UI: sign in the world**: a document on a panel in the world (a sign, a computer screen). Players
  point at it and click.
Both make an entity with a **UIDocument** component; its *path* says which `.rml` file it shows. Put your files in
the project's `ui/` folder and double-click them in the Assets panel to edit.

```
<rml>
<head>
  <link type="text/rcss" href="@ui/theme.rcss"/>
</head>
<body data-model="game">
  <div class="hud">Stars: {{ hud.stars }}</div>
  <button onclick="open ui/shop.rml">[[shop.open]]</button>
</body>
</rml>
```

- `{{ hud.stars }}` shows a value from the game's **data model**. Starting values go in `ui/model.json`
  (`{"hud": {"stars": 0}}`); game code changes them (C++ `ui::setVar("hud.stars", 3)`; Luau
  `ui.set("hud.stars", 3)`, tables too: `ui.set("shop.items", { { name = "Sword", price = 10 } })`).
- `[[shop.open]]` is translated text from `data/lang/<language>.json`, so the game can be played in other languages.
- `onclick="..."` runs actions: `open <doc>`, `close`, `back`, `resume`, `quit`, `set <var> <value>`, or your own
  (game code hears them with `ui::onEvent`; Luau with `ui.on`, below).
- `<body capture="true">` makes it a menu: it gets the mouse and the gamepad, and the game stops reacting to them.
  `pause="true"` pauses the game while it is open.
- `<glyph action="jump"/>` shows the button for an action, as the player's own keyboard or pad shows it.

Gamepads work in every document: the D-pad or left stick moves between buttons, **A** clicks, **B** goes back.

## From Luau scripts
Scripts set what documents show and hear what players do, without console commands:

```lua
ui.open("ui/shop.rml")
ui.set("shop.gold", 120)                                   -- {{ shop.gold }}
ui.set("ui/shop.rml", "shop.title", "Smithy")              -- only for the players who have the shop open
ui.on("shop.rml", "buy", "click", function(ev)             -- <button id="buy">: clicked (or anything inside it)
  log("player", ev.player, "bought")
end)
ui.on("*", "*", "craft", function(ev)                      -- onclick="craft plank 2" in any document
  log(ev.args[1], ev.args[2])                              -- "plank", "2"
end)
ui.on("shop.rml", "name", "change", function(ev) log(ev.value) end)
```

Events: `click`, `dblclick`, `focus`, `blur`, `change`, `submit`, `keydown`, `mouseover`, `mouseout`... on an element
by its `id` (`"*"`: any element), or an action word from `onclick="..."` / `data-event-click="emit('word', ...)"`
(`"var:<name>"`: the player changed a two-way bound value). `ui.off(handle)` stops one; handlers also stop with the
script that made them. `ui.emit("open", "ui/map.rml")` runs an action as a document would. The whole list is in the
[Luau API](luau-api.md#ui).

## Small messages
- `ui.notify <text>`: a notice at the top right (Luau `ui.notify("Door unlocked")`).
- `ui.caption <text> [speaker]`, or Luau `audio.say(text, entity, speaker)`: a subtitle line.
- `kit.floatText(position, text)` (Luau): text floating up in the world.

## Finding problems
- `ui.list` lists every document on screen and any load errors (errors are in the log too).
- `ui.debug` opens RmlUi's debugger (the element tree and styles) on the game's UI.
- The **UI** panel previews a document in the editor (`ui.preview ui/hud.rml`).

The sandbox project has examples: `projects/sandbox/ui/` (a HUD, an inventory, a dialogue box, a terminal).

See also: [Input actions](input-actions.md), [Achievements, leaderboards and stores](achievements-and-stores.md).
