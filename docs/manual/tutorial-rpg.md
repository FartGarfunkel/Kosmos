# Make your first game: an RPG village

A village with a chest, a workbench, guards who chase you, animals and a companion, and a villager you can talk to.

> Branching dialogue (choices, conditions) and quests are coming as gameplay kits. Until they land, this tutorial
> makes a villager talk with a small script and captions; the same script will work with the dialogue kit later.

## 1. Make the project
**Project > New project...**, a name (`my_rpg`), **RPG village**, **Create and open**. Players get health and a
backpack from the project's `kits` setting, so the village is playable at once.

## 2. Play
**F5**. Walk round (**W A S D**, **Space**, **Shift**).
- **E** (pad **X**) uses what you look at: open the **chest** and move items into your backpack, craft at the
  **workbench** (planks, bandages, a sword).
- **I** or **Tab** (pad D-pad up) opens your backpack.
- The **guards** see and hear you, shout, and chase you. Swim in the **pond** to get away.
- Coins and wood lie about: walk over them to pick them up.

## 3. Look at how it works
Stop (**Shift+F5**) and select things:
- **Guard 1**: its **Brain** runs `data/ai/guard.xml`, a behaviour tree (patrol, chase, flee when hurt). Its
  **Perception** sets how far it sees and hears. See [AI and navigation](ai-and-navigation.md).
- **Villager 1**, **Villager 2**: a **NavAgent** in *Wander* mode walks them about. **Companion**: *Follow* mode.
- **Village sign**: a **UIDocument** in the world, a small web-page-like file (`.rml`). See [Game UI](game-ui.md).
- The village music comes from a **MusicZone** (mood `surface:village`).

## 4. A villager who talks
1. In the Console type `script.new Talker`, double-click `scripts/talker.lua` in the Assets panel, and replace its
   text with:

```
-- Talker: says its lines in turn when a player talks to it (an Interactable: E / pad X).
local Talker = {
  props = {
    speaker = "Villager",
    lines = { "Hello, traveller!", "The guards don't like strangers.", "If they chase you, jump in the pond." },
  },
}

function Talker:interact(user, args)
  self.n = (self.n or 0) % #self.props.lines + 1
  audio.say(self.props.lines[self.n], self.entity, self.props.speaker)
end

return Talker
```

2. **Ctrl+S**. Select **Villager 1** and **Add component > Interactable**; set its *prompt* to `Talk`.
3. **Add component > Script** and pick `lua:scripts/talker.lua`. Change *speaker* to a name, and the *lines*.
4. Play, walk up to the villager and press **E**: the line shows as a caption with the speaker's name, in a voice
   made from the words. Captions follow the player's settings (Options > Accessibility: on/off, size, background).

## 5. A reward for exploring
Give an achievement when the player finds the pond:
1. Create `data/achievements.json`:
   `{"achievements": [{"id": "found_pond", "name": "Cool water", "description": "Find the village pond."}]}`
2. **Create > Gameplay > Trigger zone** at the pond; give it a script whose `contact` calls
   `store.unlock("found_pond")` when `ev.kind == "TriggerEnter"`.
3. Play and walk to the pond: a toast says *Achievement unlocked*, and the pause menu now has **Achievements**. See
   [Achievements, leaderboards and stores](achievements-and-stores.md).

## 6. Save and share
**Ctrl+S** saves the scene. Players save their game from the pause menu (**Esc** > Save). **Project > Export
(standalone build)** makes a folder to give away ([Exporting](exporting.md)).

## Where next
- [Saving games](saving-games.md): what a save holds, autosave, and keeping your own data in it.
- [Animation and timelines](animation-and-timelines.md): a cutscene when the player enters the village.
- [Networking](networking.md): the village online, for friends.
