# Networking: playing together

Any Kosmos game can be played online or on a home network with no extra work: one player **hosts**, the others
**join**. What one player builds, digs, drives or moves, everyone sees.

## For players: the Multiplayer screen
In a running game, **pause menu > Multiplayer** (or the title screen):
- **Host**: your game is open for others. It says the port and how many are in.
- **Join**: type the host's address (`192.168.1.20`, or `example.org:25600`), or pick a game from the list of games
  on your own network. A bar shows the join's progress: reaching the host, the world, in.
- A *password* keeps strangers out; **Options > Network** sets the port (25600 by default), the player limit, a
  welcome message, and whether to ask the router to open the port.

Split-screen works too: press **Start** on a second gamepad to add a player on the same computer. Each local player is
a separate network player.

## Testing on one computer
1. Press Play, open the **Network** panel (View menu) and press **Host this scene** (or type `net.host`).
2. Press **F6** (Run in window). In the new window's pause menu > Multiplayer, join `127.0.0.1`.
3. Walk about in both windows. `net.sim 150 20 2` (in either Console) adds 150 ms of lag, jitter and 2% lost packets
   to see how the game feels on a bad connection; `net.sim 0` turns it off.

## Over the internet
The host's computer must be reachable from outside. The host can ask the home router to open the port by itself
(UPnP: the Network panel's host button, `net.host`, or the Options setting for the Multiplayer screen); the log says
whether it worked and, when it didn't, what to do (forward port 25600, TCP and UDP, to the host by hand, or use the
IPv6 address). `net.firewall` says whether this computer's firewall is in the way.
Friends on Steam can join with an invite: see [Achievements, leaderboards and stores](achievements-and-stores.md).

## A dedicated server
A server with no window and no player of its own, for games that run all the time:
`kosmos --server --project <name>`. Admins are set by identity; chat commands start with `/`; bans, kicks and a
password-protected remote console (`net.rcon`) are built in.

## What is sent, and what you do in your game
- **Players** move on their own computer at once and the server checks every move (so nobody can walk through walls
  or speed); small corrections are smoothed out.
- **Everything else** is run by the server: physics, AI, doors, pickups, vehicles. Other players see it a fraction
  of a second later, smoothly.
- Entities made while a game is running are sent to everyone by themselves. To make something in the scene send its
  changes, it needs a **NetObject** component (props, grids, scripted entities get one when a session starts).
- Scripts run on the machine that owns the entity (usually the server). Scripts on players' own entities run on
  their computer.
- Health, items and crafting are decided by the server; a player's computer can't give itself items.
- Game code can call named functions on other machines (RPCs, `net.rpc`) and send per-entity events (`net.event`).

## Checking it
`net.status` (role, players, ping, bandwidth), `net.players`, and the **Network** panel's graph of what is sent.

See also: [Saving games](saving-games.md) (who can save in a network game), [Make your first game: driving](tutorial-driving.md).
