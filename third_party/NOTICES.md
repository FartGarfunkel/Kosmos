# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/savegame.cpp` (backup, importBackup) | DokuQuest `src/ui/worlds.cpp` (backupWorldFolder, importWorldZip) | owner's own | the owner |
| shaders/sprite.glsl (`lightNormalCompute`, normal-map unpack rotated by the item's axes) | Godot `drivers/gles3/shaders/canvas.glsl` (`light_normal_compute`, normal-map handling in the fragment stage) | MIT | (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur |
| `engine/net_scope.cpp` (`updatePriority`) | Torque3D `Engine/source/T3D/gameBase/gameBase.cpp` (`GameBase::getUpdatePriority`) | MIT | Copyright (c) 2012 GarageGames, LLC |
| `engine/net_predict.cpp` (`latchButtons`: trigger presses kept for the next move) | Torque3D `Engine/source/T3D/gameBase/moveList.cpp` (`MoveList::getNextMove`) | MIT | Copyright (c) 2012 GarageGames, LLC |
| `engine/net_connect.cpp` (router mapping, TCP relay, adapters/VPN, firewall, intercepts), `engine/net.cpp` (patient join, TCP race, port fallback, hello checks), `engine/net_players.cpp` | DokuQuest `src/net/portmap.cpp`, `tcp_relay.cpp`, `lan.cpp`, `client.cpp`, `server_host.cpp`, `src/launcher/server_dash.cpp` | owner's own | the owner |
