# Audit D: networking, servers, co-op, mods, launcher (2026-12-09)

Read-only audit. Sources:
- **Kosmos main**: `engine/net*.{h,cpp}`, `app.cpp` (players), `controllers.cpp`, docs §9e, RESEARCH §21/§22/§28.
- **Netcode worktree** (`~/.cache/kosmos-worktrees/netcode`, not yet committed): `net_predict.cpp`, `net_scope.cpp`, `net_panel.cpp`.
- **Script worktree** (`~/.cache/kosmos-worktrees/script`): Luau.
- **DokuQuest-Smooth**: `src/net`, `src/server`, `src/client`, `src/mod`, `src/launcher`, `src/sim/traveller.h`.
- **Reference code**: Torque3D `sim/` and `app/net/serverQuery.cpp`; Godot `modules/multiplayer`, `modules/enet`.

Tags: **[NC]** = already on the netcode agent's list · **GAP** = on nobody's list.

**Verdict.**
- Kosmos's replication core is already better than DokuQuest's. It uses binary varints, ack-based deltas and reflection patches. The worktree adds ordered terrain edits, prediction and Torque-style scoping. DokuQuest sends msgpack'd JSON with hash diffs.
- DokuQuest is far ahead on everything around the replication core:
  - getting a connection through real home networks;
  - joining patiently;
  - server administration and player records;
  - split-screen UI;
  - mods and the launcher.
- Kosmos today also has **authority holes** that must close before the shooter or MMO work (section 4).

---

## 1. Best-of table

Effort: XS < 1 h, S ≈ 1 day, M ≈ 2–5 days, L ≈ 1–3 weeks. Impact is for the owner's five game types.

| Feature | Kosmos today | DokuQuest | Best external | Compat | Recommendation | Effort | Impact |
|---|---|---|---|---|---|---|---|
| Transport | ENet 1.3.18, 3 channels, binary varints (`net_internal.h`) | ENet, 3 channels, msgpack JSON with short keys | GameNetworkingSockets (BSD-3): encryption, lanes, P2P; Godot ENet: IPv6, DTLS, range coder | same lib | Keep ENet. Move to an IPv6 fork (below). GNS only if Steam/P2P is ever needed | – | – |
| IPv6 | none: `net.cpp:232` refuses `[v6]` | over the TCP relay (dual-stack listener), UPnP IPv6 pinholes, prints the public IPv6 (`lan.cpp:276 internetAddress6`) | zpl-c/enet (MIT, dual-stack); Godot's patched enet | drop-in API | Dual-stack UDP **and** port DQ's pinholes and address display | M | High (mobile, CGNAT homes) |
| UPnP | UDP only, opt-in checkbox (`net_util.cpp portMapRun`) | TCP+UDP, IPv6 pinholes, CGNAT/double-NAT advice, **on by default** (`portmap.cpp:98`) | Godot `modules/upnp` (same miniupnpc) | same code | Port DQ verbatim **[NC]** | S | High |
| TCP fallback | none | `tcp_relay.cpp`: TCP raced against UDP, first answer wins, UDP preferred; loopback UDP shim so the server sees a normal peer | GNS relays, TURN | drop-in (ENet unchanged) | Port **[NC]** | S | High |
| NAT punch / relay | none | none | Torque arranged connections + master server; GNS ICE; Valve SDR | – | Rendezvous plus UDP hole punch through the master server. A public relay that reuses `tcp_relay` framing covers CGNAT↔CGNAT. **GAP** | M–L | High |
| Hairpin / multi-homed host | none | `client.cpp:103 hairpinIntercept` | – | ENet `intercept` | Port. **GAP** | XS | Med |
| MTU | ENet default 1392 (`SNAP_MTU 1150` in the worktree is packing only) | `host->mtu = 1200` on both sides (VPN, PPPoE) | GNS ≈1200 | 1 line | Set `host->mtu = 1200`. **GAP** | XS | Med |
| Join patience | 8 s to welcome (`net.cpp:541`), 10 s peer timeout (`steady()`); world arrives as one blob with no progress | 15 s to reach the host, 25 s "quiet", 300 s cap, 30 s peer timeout, `progress()` (`client.h JoinOptions`) | – | yes | **[NC]**, plus a chunked world download (row "Initial sync") | S | High |
| Connection diagnostics | `lastError` string | knock log, private-address advice, VPN detection, firewall rule, public IP, human-readable refusals and disconnect codes | – | yes | Port all (list in §2.1). Most are **GAP** | S | High |
| Connection security | proto + schema hash; no auth, no encryption | password; same name only from the same IP | yojimbo connect tokens; GNS AES-GCM; Godot `set_auth_callback` + DTLS | additive | TOFU identity key now; signed connect tokens for the MMO. **GAP** | S / M | High (public servers) |
| Snapshots, deltas, scoping | ack deltas + interest radius; worktree adds Torque scoping, priority and budget | hash diffs; "sent once more after a stop"; ≤1100 B datagram packing | Torque `netGhost`, O3DE | – | **[NC]**. Nothing to take from DQ except the datagram packing (already in `SNAP_MTU`) | – | – |
| Field replication policy | all reflected fields at 10 Hz, any writer | per-entity data hash | Godot synchronizer: per-property spawn / always / on-change, visibility filters | fits KFIELD | Per-field `replicate` mode and a `clientWritable` flag on KFIELD. **GAP** | S | High |
| Client→server validation | holes (§4) | move sanity (`applyMe`), hit distance ≤ 12 m | Godot `spawn_limit`, RPC authority modes | – | Fix §4. **GAP** (critical) | S | Critical |
| Initial world sync | whole `Scene::save()` as one reliable msgpack+deflate packet (`sendWorld`) | changed-chunk records nearest first, 1.5 MB/s cap, checksums for untouched chunks + `NEED` (`server_sync.cpp:369 flushChunks`) | Torque `netDownload.cpp` (chunked files); godot_voxel terrain synchronizer | partial | Chunked, resumable scene stream with progress, then per-region edit logs plus checksums. **GAP** | M | High (MMO, big worlds) |
| Version tolerance | refuses on any `schemaHash` difference (`net.cpp:358`) | block palette by key in WELCOME; unknown fields and messages ignored; missing blocks become air | – | yes | Name tables in WELCOME (component/field name → index); refuse only on real type clashes. **GAP** | M | Med (mods) |
| Spatial one-shot events | RPCs **[NC]** | `NetFx`: sounds and particles filtered by distance and realm, unreliable (`server_sync.cpp`) | Unreal multicast with relevancy | – | `net::fx(name, pos, radius)`: unreliable and interest-filtered. **GAP** | S | Med |
| Several worlds live on one server | one physics `activeFrame` (`net_server.cpp`) | every realm a player is in runs (`liveRealms`, `liveAnchors`) | – | needs a physics world per frame | Per-planet physics worlds on the server (space sandbox co-op on two planets). **GAP** | L | High (S) |
| Dedicated server | `--server`, fixed tick, stdin, live API, `--world` | `DedicatedServer` on its own thread, launcher tab, `server.json`-style config, TPS/MSPT | – | – | Config file, status with TPS/MSPT, crash-safe autosave | S | Med |
| Admin | `net.kick` only | kick, ban, banip, pardon, op, deop, tp, give, msg, motd, maxplayers; `bans.json`, `ops.json` (`server_host.cpp:214–248`, `server_sync.cpp registerNetCommands`) | Source rcon | yes | Port, plus permission levels and an authenticated remote console. **GAP** (except password/MOTD/max players, which are **[NC]**) | S | High |
| Player records | none **[NC]** | `players/<name>.json`, client `SAVE` every 8 s, `FLUSH` before stop, `BYE` carries the last save | Nakama storage | yes | **[NC]**, but key records by identity, not by typed name (§3) | M | High |
| Reconnect | a returning player becomes "Name #2" (`net.cpp:153 uniqueName`); `peerGone` destroys players at once | same name from the same IP takes over the old session (`server_host.cpp welcome`) | Source "retry" | – | Session-resume token, 60 s grace before destroying. **GAP** | S | High |
| Host migration | session ends | session ends | – | – | Skip. Use persistent dedicated servers instead | – | Low |
| Split-screen | ≤4 views, Start joins (`app.cpp:901`), no leave, one shared HUD | own ImGui context per viewport, own menus and on-screen keyboard, leave, view distance shrinks per player, P1 pad claim, name tags, per-person profiles (`client/split.cpp`) | – | ImGui multi-context | Port `splitUi`, `removeLocal`, `routeInput`, `checkJoin`, `renderDist`, profiles. **GAP** | M | High |
| Split-screen online | each local player is an entity of the same peer (simpler and good) | each couch player gets its own "sub" lite link | – | keep Kosmos | Keep the Kosmos model. Add a name and identity per local player | S | Med |
| Scripting / mods sandbox | Luau worktree: sandbox, step and time budget, memory cap | QuickJS runtime per mod, 256 MB, 1 MB stack, interrupt budget, 3 strikes then off (`js_mod.cpp:90 call`) | Roblox Luau model: capabilities, memory categories | – | Mods on Luau. Port DQ's per-mod fault and strike UX. **GAP** | M | High |
| Native plugins | game modules (trusted, hot reload) | C ABI with `abi` + `size`, struct only grows (`dq_plugin.h`) | – | – | Server-side plugins only, never sent to clients | S | Med |
| Mod distribution | none | local folder + `mods.json` | Torque `netDownload`; Minecraft server resource packs; Steam Workshop | – | Server-sent, content-addressed packs (§6). **GAP** | L | High |
| Launcher / updater | none (planned) | GitHub-releases updater: SHA-256, previous version kept as fallback; news; in-process server tab with map, iso view, console, plugins; MCP (`launcher/*`) | – | ports | Port `updater.cpp`, `process.cpp`, server dashboard | M | Med |
| Server browser | LAN beacon (no password/MOTD/full flags) | LAN with MOTD, password, self flags (`lan.cpp`) | Torque `serverQuery.cpp`: master, favourites, ping, heartbeat | – | Master list, favourites/recent, connectionless info ping, join codes. **GAP** | M | High |
| Chat | broadcast only, 400-character cap | broadcast + `/msg` `/tell`, chat commands | Nakama channels (rooms, groups, DMs) | – | Channels (say/party/whisper/global), rate limit, mute. **GAP** | S | Med |
| Net tooling | stats panel; worktree adds `net.sim` + net graph | test switches `testUdpLost`, `tcpOnly`; `Stats` struct | GNS stats; Unreal Network Insights | – | Bytes per message type, headless bot clients, packet record/replay. **GAP** | M | High (MMO) |
| Voice | none | none | Opus (BSD) | – | Later: proximity voice on a 4th channel | M | Low–Med |
| Character portability | – | Traveller check-out/check-in, single owner, written before sending (`sim/traveller.h`) | – | design only | The template for MMO zone hand-off and cross-server characters (§5) | M | High (M) |

---

## 2. What DokuQuest does better than Kosmos (exact places)

### 2.1 Connection-reliability tricks: all of them
Every DokuQuest trick is listed. NC = the netcode agent plans it; **GAP** = Kosmos has no plan for it.

**Joining (client side)**

| # | Trick | DokuQuest (file:function) | Kosmos | Status |
|---|---|---|---|---|
| 1 | Hairpin / multi-homed answer: while connecting, accept the host's reply from another IP on the same port (NAT hairpin) or the same IP on another port. ENet's connect ID still guards it | `net/client.cpp:103 hairpinIntercept`, set in `NetClient::begin` | none | **GAP** |
| 2 | MTU 1200 on both sides, so packets fit VPN and PPPoE tunnels without fragmenting | `client.cpp begin` (`host->mtu=1200`), `server_host.cpp start` | ENet default 1392 | **GAP** |
| 3 | TCP raced against UDP: a second ENet host connects through a loopback shim; whichever connects first wins; UDP preferred if both do; the loser is dropped (`dropTcpTry`) | `client.cpp:157 poll` (`serviceTcpTry`), `tcp_relay.cpp:189/216 TcpRelayClient` | none | NC |
| 4 | Server listens for TCP on the **same port number**, IPv6 dual-stack socket (`IPV6_V6ONLY` off), IPv4-mapped addresses printed cleanly, 64 connections at most, a connection dropped after 60 s of silence, `TCP_NODELAY`, `MSG_NOSIGNAL`, 8 MB buffer caps, Windows `FD_SETSIZE` raised | `tcp_relay.cpp:95 start`, `:131 run` | none | NC |
| 5 | The TCP client resolves IPv6 and IPv4 (`getaddrinfo AF_UNSPEC`), tries each address in turn without blocking, ~10 s in all | `tcp_relay.cpp:189–250` | none | NC |
| 6 | An IPv6-only address or name automatically switches to TCP-only (ENet UDP can't reach it) | `client.cpp begin` (`udpNowhere`) | refuses `[v6]` | NC (via relay) |
| 7 | Patient join: 15 s to reach the host; once it answers, any packet resets a 25 s "quiet" timer; 300 s cap; `enet_peer_timeout(0, 10000, 30000)` | `client.h JoinOptions`, `client.cpp poll` | 8 s, then nothing; 10 s peer timeout | NC |
| 8 | Progress from chunk records received vs. expected (`CKDONE n`) | `client.cpp NetClient::progress` | none | NC (needs §1 "Initial sync") |
| 9 | Failure text that tells the player what to do: private address used from outside, router forward for TCP+UDP, "Could not find host" | `client.cpp poll` (`privateAddr`) | generic | **GAP** (small) |
| 10 | `parseAddress` accepts `dq://host:port/path`, `[v6]:port`, whitespace | `protocol.cpp:88` | no v6 | NC |

**Hosting (server side)**

| # | Trick | DokuQuest (file:function) | Kosmos | Status |
|---|---|---|---|---|
| 11 | Port fallback: tries the next 9 ports and says which one it got | `server_host.cpp:99 start` | fails | **GAP** |
| 12 | "Heard from X" knock log: the first packet from each new address, again after a quiet minute. It separates "never reaches us" from "our answers don't get back" | `server_host.cpp:41 knockIntercept` | none | **GAP** |
| 13 | UPnP: SSDP search, then an M-SEARCH sent straight to the gateway (some Wi-Fi drops the multicast), gateway from `/proc/net/route` or `GetBestRoute`. Maps TCP+UDP; error 725 retries with a permanent lease; renews every 30 min; IPv6 firewall pinholes (`UPNP_AddPinhole`/`UpdatePinhole`/`DeletePinhole`); removes everything on stop from its own thread; CGNAT/double-NAT explanation when the WAN address is private; "another computer has the port" hint | `portmap.cpp:46/65/98` | UDP only, opt-in, no IPv6, no Windows gateway | NC |
| 14 | Prints the IPv6 join address `[addr]:port` at start | `server_host.cpp start`, `lan.cpp:276` | none | NC |
| 15 | VPN detection by adapter names (Nord, Proton, Mullvad, WireGuard, tun/tap, PPP…) with specific advice (e.g. `nordvpn allowlist add port`); mesh VPNs and VMs (Tailscale, ZeroTier, docker, vbox) not mistaken for it | `lan.cpp:182 vpnOn`, `:191 vpnAdvice` | none | **GAP** |
| 16 | LAN address chosen among adapters (private IP, has a gateway, prefers 192.168), not the VPN's route | `lan.cpp:228 localAddress` | the 8.8.8.8 route trick only (gives the VPN's address) | **GAP** |
| 17 | Public IPv4 via `curl api.ipify.org`, off the main thread | `lan.cpp:253 internetAddress` | none | **GAP** (privacy: ask before calling an outside service) |
| 18 | Windows firewall: one UAC "Yes" deletes old rules and adds in/out allow rules for the exe; reports antivirus firewalls | `lan.cpp:200 firewallAllowSelf` | none | NC (+ firewalld via pkexec) |

**Keeping the connection alive**

| # | Trick | DokuQuest (file:function) | Kosmos | Status |
|---|---|---|---|---|
| 19 | ENet throttle off (`steadyPeer`), so jitter doesn't drop unreliable movement | `protocol.cpp:74` | same (`net.cpp:90 steady`) | ✅ already in Kosmos |
| 20 | Unreliable packets kept under one datagram (`MOVE_PACKET_MAX 1100`); oversized entries go reliable | `server_sync.cpp:400 sendEntities` | `SNAP_MTU 1150` in the worktree | NC ✅ |
| 21 | 30 s silence before a peer is gone; the disconnect log line gives the reason, seconds since connect and the code (`BYE_*` 4000/4001/4002) | `server_host.cpp:503 update`, `protocol.h Bye` | 10 s, no reason | **GAP** (small) |
| 22 | Same name from the same IP takes over the old session (crash, rejoin); a different IP is refused; the host's own name is reserved; `validPlayerName` (≤24 characters, a safe character set) | `server_host.cpp welcome`, `:67` | "#2" suffix | **GAP** |
| 23 | Clean goodbye: the client sends `BYE` with its last save, flushes and waits up to 0.3 s. On stop the server sends `FLUSH` and waits up to 1.5 s for everyone's `SAVE` | `client.cpp:883 close`, `server_host.cpp:482 flushSaves` | `S_KICK` + 0.3 s | NC (records) |
| 24 | A lost host shows its reason to the player and the copy of the host's world is closed | `netplay.cpp:161 netAfterFrame`, `client.cpp:874 disconnected` | yes (restores own scene) | ✅ |

**Replication robustness**

| # | Trick | DokuQuest (file:function) | Kosmos | Status |
|---|---|---|---|---|
| 25 | Edits to chunks the server hasn't loaded yet are queued with a deadline and applied when loaded (`pendingBlocks`) | `server_host.cpp update` | terrain: not needed (edit log); grids: n/a | – |
| 26 | Numbered container edits: the client's change gets a sequence number, and the server's older news is ignored until it includes that change | `client.cpp onBlockEntityChanged` (`bePend`), `server_host beAck` | `C_PATCH` has no sequence (a race can revert a change) | **GAP** |
| 27 | Realm-switch race: entity news held until the client's own update says it arrived | `server_sync.cpp sendEntities` (`meRealm`) | parent in snapshots (fine) | – |
| 28 | Test switches for the fallback paths (`testUdpLost`, `tcpOnly`) | `client.h` | none | **GAP**: needed to test #3–#6 in CI |

### 2.2 Server, persistence, admin (beyond the connection)
- **`DedicatedServer`** (`server/server.h`) runs the world on its own thread.
  - It has a thread-safe command queue, a log ring (`logSince`), and `status()` with TPS, MSPT, players and plugins.
  - It is reused by the launcher's in-process Server tab and by the headless binary.
  - Kosmos has a stdin console and the live API, but no status object.
- **Console commands** (`server.cpp:133 console`): stop, save, say, list, kick, ban, pardon, op, deop, tp, give, msg, motd, maxplayers, plugins. Anything typed that isn't a command is said to everyone.
- **`HostOptions`**: name, hostName, port, maxPlayers, motd, password, lan, upnp, viewDistance (capped per player), pvp, dedicated.
  - Refusals are human-readable: the version and what to do, server full, banned, wrong password.
  - The MOTD arrives a moment after spawn (`motdAt`).
- **Server-side mirrors** (`diffMirrors`, `server_host.cpp:916`) let gameplay treat remote players like local ones. Damage, knockback, teleports and stamina are noticed on the mirror and sent to the owner as `SELF`.
  - This is useful while movement stays client-owned. With [NC] prediction the server owns movement and this goes away.
- **The Traveller** (`sim/traveller.h`) is the best idea for the MMO:
  - it has one owner at a time;
  - the record is written atomically (temp file, rename, `.bak`) **before** anything leaves the machine;
  - check-out marks the home "away" and check-in clears it;
  - a crash is reconciled on the next open.

  It is a correct no-dupe ownership-transfer protocol (§5.4).

### 2.3 Split-screen (`client/split.cpp`)
- **Own UI per person.** `splitUi` (:241) gives each viewport its own ImGui context (shared font atlas). Each gets the UI scaled to its viewport, its own menus, its own on-screen keyboard, and controller navigation. The draw data is shifted into place.
  - Kosmos: one HUD callback per player, and the menu belongs to player 1 only (`app.cpp:896`).
- **Joining and leaving.**
  - `checkJoin` (:94): Start on an unclaimed pad joins. A pad is P1's once it moves P1, so P1 keeps pausing with it.
  - `routeInput` (:80) routes devices.
  - `removeLocal` (:153) lets a player leave; Kosmos has no leave.
- **View distance.** `renderDist` (:51) caps it at 6 with 2 players and 4 with 3–4 players. Kosmos `scene.lodViewers` adds a viewer per player but doesn't lower the LOD.
- **Profiles.** `profileLook` gives each person a name, skin and cape, and their inventory loads by name. `drawNameTags` (:212) draws coloured tags per player.

### 2.4 Mods (`src/mod`)
- **Isolation.** Each mod gets its own QuickJS runtime with:
  - a 256 MB memory limit and a 1 MB stack;
  - an interrupt-based deadline: 2 s at load, a per-call budget;
  - **3 timeouts → switched off** (`JsMod::call`, `js_mod.cpp:90`).
- **API.** No `std` or `os` modules, so no file or network access. Code is wrapped as `function(DQ){"use strict"; …}`; `checkSyntax` checks it before install.
- **Kinds.** "Plugin" mods run only while hosting (`setServing`). There are also data packs (JSON + textures), native plugins (C ABI with `abi` and `size`, struct only grows: `dq_plugin.h`), and shader and resource packs.
- **Faults.** Errors are recorded in `ModInfo::error` and shown in the Mods list (`ModRuntime::fault`).
- **Missing: distribution.** Mods are local only; a server can't send them and there is no hash or version check.

---

## 3. Checking the netcode agent's list against DokuQuest

On the list and matching DQ: fixed tick + commands, prediction/reconciliation, lag compensation, RPCs, scoping + budgets, net.sim, net graph, portmap (TCP+UDP, pinholes, CGNAT text, on by default), tcp_relay, patient timeouts + progress, firewall help, password/MOTD/max players, player records by name.

**Missing from the list or underspecified (add them):**
1. **Hairpin intercept, MTU 1200, knock log, port fallback +9, VPN advice, adapter-aware LAN address, disconnect reasons and codes, failure advice text** (§2.1 #1, 2, 9, 11, 12, 15, 16, 21). All are small and copy straight across.
2. **Player records by name need identity first.**
   - Today `uniqueName` turns a rejoin into "Name #2" (a new record), and anyone can type anyone's name and take that character.
   - Minimum: a 32-byte random secret per install (`user()/identity.key`), sent in `C_HELLO`.
   - The server keeps `sha256(secret)` in the record (trust on first use) and lets the same identity take over its old session (DQ #22).
   - Each split-screen local needs its own sub-identity (`secret + local index` or a per-profile key).
3. **Progress needs a chunked world.** `sendWorld` (`net_repl.cpp:485`) sends one reliable blob, so there is nothing to measure.
   - Send `S_SCENE_BEGIN {bytes, chunks}`, then ≤64 KB pieces on CH_WORLD, then `S_SCENE_END`.
   - The client's quiet timer resets on every piece, as DQ #7 does.
4. **Joining inside an RPC/scoping world.** With scoping, the initial scene should hold only the always-relevant roots; everything else should arrive through scope. That also shrinks the join.
5. **Server-sent content and mod lists in `S_WELCOME`** (§6). Without them, schema-hash refusals will hit every modded server.
6. **RPC default.** In the worktree `net.h`, `RpcOptions::from = AnyPeer`. Make the default `Server` (or `Owner`) and opt in to `AnyPeer`. Add a per-RPC rate limit and an argument size cap. This matches Godot's `rpc_mode authority` default.
7. **Test switches** (`testUdpLost`, `tcpOnly`, `--net-sim`) so CI covers the fallbacks.

---

## 4. Authority holes in Kosmos today (fix before BattleSpades or a public server)

All are still present in the netcode worktree (same checks at `net_repl.cpp:705/720`).

| Where (main) | Hole | Fix |
|---|---|---|
| `net_repl.cpp:761 C_PATCH` | Any client may patch **server-owned** entities (`owner != p.id && owner != 0` lets owner 0 through): health, doors, scores, any KFIELD | Owner 0 → reject, unless the field or component is `clientWritable` (new KFIELD flag) or the change comes through a validated RPC |
| `net_repl.cpp:749 C_DESTROY` | Any client may destroy any server-owned entity, including planets | Only the client's own entities; everything else through gameplay RPCs |
| `net_repl.cpp:723 C_SPAWN` | Any entity JSON with any components (a Terrain, 10⁶ entities…); only the id range is checked | Spawn allow-list: prefab names the server accepts from clients, plus a per-peer spawn cap (Godot `MultiplayerSpawner::spawn_limit`). Players are spawned by the server from `C_HELLO` |
| `net_repl.cpp:813 C_VEDIT` | Up to 65,536 voxels per message, no reach or rate check, any grid | Reach check (as `C_TEDIT` does), a per-peer edit token bucket, ownership or permission per grid |
| `net_repl.cpp:775 C_TEDIT` | Reach is checked; rate is not | Token bucket (e.g. 20 edits/s, burst 40) |
| `net_util.cpp unpack` | A client message may inflate to **256 MB** | Cap client→server packets at 1 MB; cap the whole scene only for server→client |
| `net.cpp:372 C_CHAT` | No rate limit or mute | 1 msg/s with a burst of 5, mute and ignore lists, length checks |
| `net.cpp:457` | `MAX_PEERS 64`; `ID_SHIFT 24` ties entity ids to a u8 peer | Fine for co-op. The MMO needs server-allocated ids (§5.2) |
| (all) | No per-peer receive budget | Bytes/s and messages/s per peer; kick on a sustained flood |

---

## 5. An MMO path for Kosmos

These steps build on the netcode worktree. Each phase can ship on its own.

### 5.1 Phase M0: one big server, done right (co-op sandbox, BattleSpades, RPG)
1. Land [NC], then fix §4 and add identity (§3.2).
2. Persistence through a small `net/persist` interface with two back-ends.
   - **Back-ends:** SQLite (one file per world; good for player-hosted servers) and PostgreSQL (libpq, PostgreSQL licence) for hosted servers.
   - **Tables:**
     - `accounts(id, name, key_hash, created, flags)`
     - `characters(id, account, name, zone, pos, data jsonb, version)`
     - `items(uid u64 PK, owner_char, container, slot, def, count, data)`: one row per stack, unique ids, so dupes show up
     - `world_edits(zone, planet, seq, blob)`: the existing `SdfEdit` log, appended
     - `kv(zone, key, blob)`: `saves::addHook` sections
   - **Write-behind:** a worker thread with a dirty set, flushed every 30 s and on logout. Trades and mail run **in one DB transaction**.
   - The server owns inventory. Never copy DQ's client-sent `SAVE` bags.
3. Server-side activity LOD: behaviours, physics and nav run only within N m of a player (Albion's "activate monsters near players").
4. A bot client for load tests: `kosmos --game --headless --bot N --join addr`, walking random `NetCmd`s. Measure CPU, bandwidth and MSPT at 50, 150 and 300 players. Record numbers in `LOG.md`.
5. Raise `MAX_PEERS` to 512 (ENet allows 4095). Snapshots are already per-client.

### 5.2 Phase M1: services split out
- **Gateway/login**
  - A small HTTPS service (or **Nakama**, Apache-2.0, run as a separate process) for accounts, passwords or OAuth, friends, parties, presence, storage.
  - It issues **connect tokens**: AEAD-sealed `{account, character, zone addr, expiry, session key}` with the zone fleet's key (yojimbo's design, libsodium or monocypher).
  - `C_HELLO` carries the token; the zone verifies it offline and derives the session key. Optional packet encryption with ChaCha20-Poly1305 wraps ENet payloads.
- **Chat service**
  - Rooms: zone-local "say" (radius, through the zone server), party, guild, whisper, global.
  - Rate limits, mute, block and report, offline messages. Nakama chat covers it, or one small process (Albion's lesson).
- **Entity ids:** server-allocated 64-bit ids (zone prefix + counter). Clients use temporary negative ids for predicted spawns, mapped on ack. This retires `ID_SHIFT`.
- **World directory:** zone id → process address, load, layer count. The gateway assigns.

### 5.3 Phase M2: zones and shards
- **A zone is a frame:**
  - a flat-world tile (e.g. 2 km, matching the plane octree roots);
  - a planet, or a planet face for large planets;
  - a star system for space.
  - Kosmos's frames (`activeFrame`, planet-local coordinates) are a natural seam.
- **Processes:** `kosmos --server --zone <id> --db <dsn>`, one process per zone at first, layers (copies) when crowded, instance servers for dungeons.
- **Overload:** time dilation (EVE): lower the tick rate and tell clients the time scale. `S_SNAP` already carries `timeScale`.

### 5.4 Phase M3: seamless hand-off without loading screens
1. **Border band** (≈ interest radius, 150–300 m).
   - Neighbouring zone servers replicate entities inside the band to each other as read-only proxies. Use the same snapshot code, with a zone server as a "peer".
   - DokuQuest's `updateRange` portal-window logic, which streams the far side of a portal to players near it, is the client-side precedent.
2. **Pre-connect.** When a player enters the band, the gateway (or the current zone) gives the client a token for the neighbour. The client opens a second ENet connection and receives that zone's entities scoped round it.
   - Entity ids are zone-prefixed, so there are no collisions.
   - The client draws both in one scene, because `NetInterp` is per entity and clock-offset aware.
3. **Ownership transfer** (DokuQuest Traveller rules, §2.2):
   - a. Zone A stops taking the player's commands after `seq N`.
   - b. A writes the character to the DB (or sends `HANDOFF{char record, seq N, item uids}` to B with an ack).
   - c. B becomes authority from `N+1` and A drops its copy only after B's ack.
   - d. The client switches its command stream to B. Prediction carries on locally, so nothing visible happens.
   - e. A timeout returns ownership to A. One owner at a time, written before release: no dupes, no loss.
4. Vehicles and ships hand off as a group: the root and its passengers in one transaction.
5. Fallback for v1: a short fade at zone borders, or system jumps only. Space travel hides it naturally.

### 5.5 Client-side needs
- RmlUi nameplates, chat and hotbar.
- Animation LOD for hundreds of characters (RESEARCH §22).
- World streaming (§24).
- A patcher: the DQ updater.
- RPG tick option: a 600 ms server tick for tile-based RuneScape/D&D games, sending actions, not transforms. Keep `tickRate` per project.

---

## 6. Mod and scripting security and distribution

**Runtime: one language, Luau.**
- The script worktree already has a sandboxed Luau VM with budgets and a memory cap. Don't add QuickJS.
- Port DokuQuest's operational ideas into Luau:
  - **Per mod:**
    - its own environment table (no shared globals);
    - a Luau **memory category** per mod (`lua_setmemcat`) with a cap;
    - a per-call **and** per-tick budget;
    - **3 strikes → disabled**, with the fault shown in a Mods panel (`JsMod::call`, `ModRuntime::fault`).
  - **Globals:** no `io`/`os`/`debug`/bytecode `load`. `require` only inside the mod's own package.
  - **Capabilities:** the manifest lists what the API exposes, e.g. `world.read`, `world.edit`, `entities.spawn`, `net.rpc`, `ui`, `storage.own`. Ungranted calls throw. Server owners can veto capabilities.

**Trust levels:**
- **Data and asset packs:** auto-download is OK; parsed by engine loaders with size limits and no code.
- **Client Luau:** only UI, HUD and cosmetics. It never changes authority state; that goes through rate-limited server RPCs with validated arguments.
- **Server Luau (gameplay):** runs only on the server; clients get its effects through replication. Allows "vanilla client joins a modded server" for most mods.
- **Native plugins:** server-side only, admin-installed. Never auto-downloaded. A C ABI with `abi` + `size` that only grows (copy `dq_plugin.h`).

**Packaging** (`.kpak` = zip via miniz):
- `mod.json`: `id`, `name`, `version` (semver), `engine` (API range), `side` (client|server|both), `depends [{id, range}]`, `capabilities`, `files {path: sha256}`.
- Optional **ed25519 signature** (monocypher, CC0/BSD-2) from a mod portal key.
- The engine API version is a single integer, as DQ_PLUGIN_ABI is.

**Server-sent content** (Torque `netDownload.cpp` model, content-addressed):
1. `S_WELCOME` lists the required packs: `{id, version, sha256, size, url?}`.
2. The client looks in `user()/cache/<sha256>.kpak`. A hit costs nothing and the cache is shared across servers.
3. On a miss it downloads from the `url` (HTTP mirror or CDN, preferred) or from the server over a 4th low-priority ENet channel in 64 KB chunks. It shows progress, resumes, and verifies the hash.
4. **Consent:** data packs install silently. Client scripts prompt once per server ("This server wants to run 3 scripts: minimap, …"). Native code is never sent.
5. Mounted only for that session, unmounted on leave (Kosmos already restores its own scene on leave: `restoreScene`).

**Versioning:**
- Replace the strict `schemaHash` refusal with a component/field **name table** in WELCOME, the way DQ's block palette (`client.cpp onWelcome`, "missing blocks show as air") tolerates differences.
- Worlds keep a `mods.lock` (ids, versions, hashes) so a save knows its mods.
- Mods may ship `migrate(fromVersion, data)` hooks for their save sections.

---

## 7. Launcher and server browser

- **Launcher:** a separate program, as ARCHITECTURE §1 plans. Port DokuQuest's:
  - `launcher/process.{h,cpp}`: `posix_spawn` / `CreateProcessW`;
  - `updater.{h,cpp}`: GitHub Releases feed, SHA-256 from the digest or `SHA256SUMS`, unpack into `versions/<v>`, keep `previous` and fall back if the new game fails to start;
  - news;
  - the in-process server tab and dashboard (`server_tab.cpp`, `server_dash.cpp`, `server_views.cpp`: map, isometric view, players, console, settings, plugins).

  The Kosmos launcher can host `runServer()` the same way.
- **Server browser, with four sources:**
  1. **LAN:** the existing beacon. Add `password`, `motd`, `full`, `self` (DQ `lan.cpp`) and a project/game id, so the space sandbox and BattleSpades don't list each other.
  2. **Internet:** a tiny master service: `POST /heartbeat` from servers every 60 s with a challenge to prove the port is reachable; `GET /servers?game=` for the list. This is Torque `serverQuery.cpp`'s heartbeat/list/challenge design.
  3. **Favourites and recent:** history with the last ping and the last error.
  4. **Join codes:** the master maps a 6-character code to the address, and works as the hole-punch rendezvous.
- **Connectionless info ping:** answer a magic-prefixed UDP query in the ENet `intercept` callback (DQ already uses intercept twice) with `{name, players, max, game, version, password, motd}`. The browser shows live pings without connecting, like Torque `pushPingRequest` and Source A2S_INFO.
- **Rendezvous + punch:** both peers send to each other's observed public address from their ENet socket (`enet_socket_send(host->socket, …)`) a few times, then connect. If that fails, fall back to TCP relay, then to a public relay.

---

## 8. Top 15, in priority order

| # | Item | Why now | Where | Effort |
|---|---|---|---|---|
| 1 | **Close the authority holes** (§4): owner-0 `C_PATCH`/`C_DESTROY`, spawn allow-list + cap, `C_VEDIT` reach and rate, 1 MB inflate cap, per-peer token buckets, RPC default `Server` | Anyone can wreck any session; the shooter is meaningless without it | `net_repl.cpp onClientMessage`, worktree `net.h RpcOptions` | S |
| 2 | **Identity key + session takeover** (TOFU secret; same identity replaces its ghost; per-local sub-identity) | [NC] player records by name are unsafe and split on rejoin without it | `net.cpp uniqueName/onServerPacket`; DQ `server_host.cpp welcome` | S |
| 3 | **The rest of DQ's connection kit**: hairpin intercept, MTU 1200, knock log, port fallback, VPN advice, adapter-aware LAN address, reason codes, advice texts, 30 s peer timeout | Owner: "solved real issues with connections". Most are not on the NC list | DQ `client.cpp:103`, `server_host.cpp:41/99`, `lan.cpp:182–250` | S |
| 4 | **Chunked world download** with progress, quiet watchdog, resume; scope-driven join | Patient join [NC] needs something to measure; big worlds stall today | `net_repl.cpp sendWorld/loadWorld` | M |
| 5 | **Reconnect-in-place**: resume token in WELCOME, 60 s grace in `peerGone` | Wi-Fi blips currently kill the character | `net_repl.cpp:525 peerGone` | S |
| 6 | **Split-screen v2**: ImGui context per viewport, own menus and pad navigation, leave, LOD scaling, P1 pad claim, profiles and name tags | Split-screen co-op is a headline feature; menus are P1-only today | `app.cpp:896–928`; DQ `split.cpp:51–308` | M |
| 7 | **Admin kit**: ban, banip, pardon, op, tp, give, motd, maxplayers; `bans.json` and `ops.json`; permission levels; `server.json`; TPS/MSPT status; token-protected remote console over the live API | Any public dedicated server needs it | DQ `server_host.cpp:214–310`, `server_sync.cpp registerNetCommands`, `server.cpp:133` | S |
| 8 | **IPv6 dual-stack UDP** (zpl-c/enet or Godot's enet) | CGNAT homes and phones; the TCP relay only covers TCP | `third_party/enet`, `net.cpp parseAddress` | M |
| 9 | **Field replication policy** on KFIELD: replicate never / spawn / onChange / always, `clientWritable`, `ownerOnly` per field, sequence-acked client patches (DQ `bePend`) | Basis for safe gameplay state and less bandwidth | `scene.h KFIELD`, `net_repl.cpp diffEntity/applyPatch` | S |
| 10 | **Name-table WELCOME + mod list** (tolerant versions) | Every mod or patch mismatch is a hard refusal today | `net.cpp:358` | M |
| 11 | **Server browser**: master heartbeat and list, connectionless info ping via intercept, favourites and recent, join codes | Players can only find LAN games today | new `net_browse.cpp`; Torque `serverQuery.cpp` | M |
| 12 | **NAT punch through the master + public relay fallback** (reuse `tcp_relay` framing) | CGNAT↔CGNAT is the last case UPnP, IPv6 and TCP can't fix | `net_util.cpp` | M–L |
| 13 | **Mods on Luau**: per-mod env, memory category, budgets with 3 strikes, capabilities manifest, `.kpak` packages, server-sent content-addressed packs with consent | ROADMAP "Mods"; DQ proved the sandbox design | script worktree + `net` channel 4 | L |
| 14 | **Net test and observability**: bytes per message type, bot clients, packet record/replay, `testUdpLost`/`tcpOnly` switches in CI | Can't scale toward an MMO without measurements | `net_panel.cpp`, `tools/` | M |
| 15 | **MMO M0→M1**: persistence interface (SQLite, Postgres), server-owned items with unique ids, activity LOD, gateway tokens, chat service, 64-bit server-allocated ids | Unlocks the RuneScape/WoW-like game; the M2 zones and M3 hand-off (§5) follow | new `engine/persist.cpp`, services out of process | L |

Later: launcher and updater port (M), per-planet physics worlds on one server (L), proximity voice (M), host migration (skip).
