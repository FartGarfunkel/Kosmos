# Achievements, leaderboards and stores

Achievements, stats, leaderboards, cloud saves, "what I'm doing" status for friends, invites and lobbies. Your game
calls one set of functions; Kosmos does the rest for wherever the game runs: on its own (the **local** store), or on
**Steam**.

## Define your achievements
Create `data/achievements.json` in your project:

```
{
  "achievements": [
    {"id": "first_steps", "name": "First steps", "description": "Walk 5 metres.",
     "icon": "assets/ui/achievements/first_steps.png"},
    {"id": "jumper", "name": "Jumper", "description": "Jump 25 times.", "stat": "jumps", "goal": 25},
    {"id": "secret", "name": "Off the map", "description": "Find the hidden corner.", "hidden": true}
  ],
  "stats": [ {"name": "jumps", "type": "int"} ],
  "leaderboards": [ {"name": "fastest_lap", "sort": "ascending"} ]
}
```
- *icon*: a PNG in your project (square, 64 to 256 pixels). Locked achievements show it faded.
- *stat* and *goal*: the achievement follows a stat, shows a progress bar, and unlocks by itself at the goal.
- *hidden*: shown as "Hidden achievement" until it unlocks.
- A *name* or *description* that starts with `#` is a translation key (`"#ach.jumper"`).
- The file reloads when you save it.

## Unlock them
| Luau | C++ | Console |
|---|---|---|
| `store.unlock("first_steps")` | `store::unlock("first_steps")` | `store.unlock first_steps` |
| `store.addStat("jumps", 1)` | `store::addStat("jumps", 1)` | `store.stat jumps +1` |
| `store.progress("explorer", 3, 10)` | `store::progress("explorer", 3, 10)` | `store.progress explorer 3 10` |
| `store.unlocked("first_steps")` | `store::isUnlocked(...)` | `store.list` |

When one unlocks, a toast slides in at the top of the screen with its icon. Players see them all in
**Achievements** on the title screen and in the pause menu (the button appears when your game has achievements):
icon, name, description, when it was unlocked, or a progress bar.

In the editor, the **Achievements** panel (**View > Game > Achievements**) lists them with a tick box to unlock or lock each one, the
stats, and the cloud settings. `store.reset` (or the panel's button) starts over, for testing.

The sandbox project has an example: `projects/sandbox/data/achievements.json` and
`projects/sandbox/scripts/autoload/achievements.lua`.

## Leaderboards
```
store.submitScore("fastest_lap", 61250)                       -- keeps the player's best
store.scores("fastest_lap", { range = "global", count = 10 }, function(res)
  for _, e in res.entries do print(e.rank, e.user, e.score) end
end)
```
*range* is `global` (the top), `around` (round the player's own place) or `friends`. On the local store the board
holds the scores made on this computer; on Steam it is the world's.

## Cloud saves
`store.cloud on` (or the tick box in the Achievements panel) copies the player's save slots to the cloud after every
save and brings newer ones back, so a game continues on another computer. A slot deleted on one computer is deleted
on the other. On Steam it uses Steam Cloud; on the local store it uses a folder (`store.cloud dir <folder>`: put it
in a Dropbox, Syncthing or network folder). Files over 100 MB stay on the computer they were made on. Turn it on by
default for your game with `"store": {"cloud": true}` in `project.json`.

## Friends, invites and lobbies
- `store.presence("status", "Racing on Ridge Road")` tells friends what the player is doing. While the player
  hosts, a *connect* entry is set by itself, so friends can join from their friends list.
- `store.invite()` opens the platform's invite window (on the local store: the address is copied, to send any way).
- `store.createLobby({max = 8})` hosts a game and opens a lobby others can find; `store.lobbies(fn)` lists them and
  `store.joinLobby(id)` joins. On the local store, lobbies are the games on your home network.
- When a friend accepts an invite or presses *Join game*, the game joins the host by itself. Game code can take over
  with `store::onJoinRequest(fn)`.

## Steam
To ship on Steam you need a Steamworks partner account and the Steamworks SDK from Valve (it can't come with Kosmos).
1. Build Kosmos with the SDK: `cmake -S . -B build -DKOSMOS_STEAMWORKS_SDK=/path/to/sdk` (the folder that has
   `public/` and `redistributable_bin/`), then build as usual.
2. In `project.json`: `"store": {"backend": "steam", "steam": {"appId": 480}}` (your own app id; 480 is Valve's test
   app). Add the same achievement ids, stats and leaderboards in your app's Steamworks settings (if Steam's ids
   differ, add `"steam": "ACH_ID"` to the achievement), and turn on Steam Cloud there.
3. Start the game with Steam running. `store.info` says which store is in use; if Steam can't start (not running, or
   no SDK in this build), the game carries on with the local store and the log says why.

Unlocks made while offline or before Steam was added are kept and sent to Steam the next time it runs.

See also: [Saving games](saving-games.md), [Networking](networking.md).
