# Review: DokuQuest v1.0.0-alpha.42 connection kit vs the Kosmos port

Read-only review, 2026-12-09. Nothing was edited, built or run.

**Sources**
- **A** = `~/.cache/kosmos-ref/dokuquest-a42/` (tag v1.0.0-alpha.42, commit e40474d).
  - `src/...` is the checked-out code.
  - `ui/multiplayer.cpp` and `docs/NETWORKING.md` came from the same commit (`git show HEAD:<path>`). They are the join screen and the owner's record of the connection hunt.
- **K** = `Kosmos/engine/`.
- ENet in Kosmos is 1.3.18 (`third_party/enet`). miniupnpc is 2.3.5 in both.

**Status words**
- **same**: faithful port.
- **different**: changed, and neither better nor worse overall.
- **weaker**: works less well than in A.
- **missing**: A had it; K does not.
- **better**: K does more than A.
- **bug**: K's own feature doesn't do what it claims.

---

## 1. UPnP / router (A `src/net/portmap.cpp`, K `net_connect.cpp`)

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| Multicast SSDP discovery (2 s, IPv4, ttl 2) | portmap.cpp:105 | net_connect.cpp:322 | same | – |
| IGD validity: UNKNOWN_DEVICE treated as "no router" (another PC's UPnP) | portmap.cpp:106-108 | net_connect.cpp:323-325 | same | – |
| Fallback: M-SEARCH unicast to the default gateway (IGD:1 then IGD:2, 2.5 s each), then `UPNP_GetIGDFromUrl` | portmap.cpp:65-96, 110-117 | net_connect.cpp:265-305, 327-334 | same | – |
| Gateway from `/proc/net/route`, Windows `GetBestRoute`, else `<lan>.1` | portmap.cpp:46-61 | net_connect.cpp:230-262 | same | – |
| "No router..." advice | portmap.cpp:118 | net_connect.cpp:335-339 (adds the port and "TCP and UDP") | same (slightly better) | – |
| CGNAT / double-NAT text when the WAN is private (PRIVATEIP_IGD) | portmap.cpp:120-121 | net_connect.cpp:344-347 (same words) | same | Both skip this check when the router was found by the direct ask (the WAN from `GetExternalIPAddress` is never tested). Run `privateAddress(wan)` (plus 100.64/10) on both paths. |
| Shows the router's public WAN address ("friends join X:port") | – (A used ipify instead) | net_connect.cpp:348-349 | better | – |
| TCP **and** UDP mapping, lease "3600", error 725 retried as permanent "0" | portmap.cpp:125-136 (725 at :128) | net_connect.cpp:353-365 (725 at :356) | same | – |
| Per-protocol log lines (forwarded, or refused with `strupnperror` and the "another computer may have it" hint) | portmap.cpp:130-133 | net_connect.cpp:358-363 | same | – |
| IPv6 pinholes (TCP 6 / UDP 17, 3600 s) for `internetAddress6()` when the IGD has IPv6FC | portmap.cpp:138-146 | net_connect.cpp:366-374 | same | – |
| Renewal every 30 min (mappings re-added quietly, pinholes updated) | portmap.cpp:148-156 | net_connect.cpp:375-384 | same | – |
| Removal on stop (mappings and pinholes, on the worker) | portmap.cpp:157-160 | net_connect.cpp:385-391 (+ log of how many) | same | – |
| `stop()` never blocks the game | portmap.cpp:36-39 (flag only, worker detached) | net_connect.cpp:398-403 **waits up to 3 s** on the caller's thread | different (weaker for "never block"; better at exit) | Return at once on a normal leave. Wait only in the shutdown hook (net.cpp:1256-1269), where it fixes A's race in which the process exits before the worker deletes the forwards. |
| Cleanup on normal program exit | none: the detached worker can be killed first. Leases expire within 1 h; 725-permanent forwards stay. | shutdown hook → `leave` → `resetSession` → `PortMapper::stop` waits (net.cpp:1268, :248) | better | – |
| Cleanup on crash / Ctrl+C / SIGTERM of the dedicated server | none | none (net_server.cpp:72-98 loops on `en.quit`; there is no signal handler) | same (gap in both) | SIGINT/SIGTERM → `en.quit = true`. On host start, delete leftover "Kosmos" mappings pointing at this LAN IP (`UPNP_GetGenericPortMappingEntry`), because 725 forwards are permanent. |
| Worker thread; log lines drained each frame | portmap.cpp:31-43; server_host.cpp:437 | net_connect.cpp:393-410; net.cpp:973-974 | same | – |
| Test guard (never touch the real router in tests) | – (`opts.upnp=false` in tests) | net.cpp:312-314 `KOSMOS_NO_UPNP` | better | – |
| Hosting a world on LAN asks the router by default | A: `upnp` on by default (`lanInternet` default true, multiplayer.cpp:399) | net.h:124, net.cpp:315 | same | – |

## 2. TCP relay (A `src/net/tcp_relay.cpp`, K `net_connect.cpp:412-766`)

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| Server listener: one AF_INET6 socket with `IPV6_V6ONLY` off, `SO_REUSEADDR` (not on Windows), backlog 16, IPv4-only fallback | tcp_relay.cpp:95-122 | net_connect.cpp:501-541 | same | – |
| Same port number as the UDP game port (the bound one, after fallback) | server_host.cpp:112 | net.cpp:303-311 | same | – |
| Each accepted connection gets a loopback UDP socket (127.0.0.1:0) bridged to the ENet server; at most 64; `TCP_NODELAY`; non-blocking | tcp_relay.cpp:142-156 | net_connect.cpp:584-607 | same | – |
| Real-address map (loop port → ip); IPv4-mapped addresses printed without `::ffff:` | tcp_relay.cpp:55-63, 128, 152 | net_connect.cpp:451-466, 547-551, 602 | same | – |
| The server uses the real address for the player and skips "Heard from" for relay packets | server_host.cpp:43, 446 | net.cpp:819-822; net_connect.cpp:778 | same | – |
| Framing `[u16 BE length][packet]`, 4 KB datagrams, up to 256 per wake, 16 KB reads, 8 MB caps, `MSG_NOSIGNAL`, Windows `FD_SETSIZE 256` | tcp_relay.cpp:30-38, 65-81, 5 | net_connect.cpp:414-426, 467-483, 19 | same | – |
| Idle TCP connection closed after 60 s; "went quiet / closed" log | tcp_relay.cpp:173-181 | net_connect.cpp:633-644 | same | – |
| Client: `getaddrinfo(AF_UNSPEC)`, up to 6 addresses, non-blocking connect to each (`max(40, 200/n)` × 50 ms, about 10 s in all) | tcp_relay.cpp:189-241 | net_connect.cpp:651-717 | same | – |
| Client bridge loop and "TCP closed" handling | tcp_relay.cpp:243-266 | net_connect.cpp:723-765 | same | – |
| Race timing: TCP tried alongside UDP | A: `tcpAfter = 0`, both **at once** (client.h:26; NETWORKING.md "at the same time") | K: `tcpAfter = 1.5 s` (net.h:136; net.cpp:460) | different (weaker on UDP-blocked networks: 1.5 s later) | Default `tcpAfter = 0` as in A, or keep 1.5 s and write the reason down. |
| The timeout clock restarts when the TCP attempt starts | client.cpp:220 (`startedAt = now`) | not restarted (net.cpp:360-384) | weaker (small) | Give the TCP attempt its own 15 s (set `startedAt` in `startTcpTry`). |
| Which transport wins: UDP serviced first, the first CONNECT wins, UDP if both connect; the loser is disconnected and destroyed | client.cpp:160-184 | net.cpp:456-490, 840-844 | same | – |
| IPv6 literal or a name with only IPv6 addresses → TCP only (UDP sent to the discard port) | client.cpp:131-133 | net.cpp:407-412, 437 | same | – |
| **Name lookup fails** (a typo, no DNS) | immediate fail: "Could not find <host>" (client.cpp:226) | logs "Could not look up..." (net.cpp:365-368), then waits 15 s and shows "No answer from X... router must forward..." (net.cpp:923-926) | weaker | When `udpNowhere` and `TcpRelayClient::start` fails, fail at once with "Could not find <host>: check the name". |
| Cleanup order: ENet host destroyed before the relay thread stops | client.cpp:785-788 | net.cpp:549-550 | same | – |

## 3. ENet settings

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| MTU 1200 on the client host, the TCP-attempt host and the server | client.cpp:128, 217; server_host.cpp:107 | net.cpp:404, 371, 284 | same | – |
| Peer timeouts `(0, 10000, 30000)` on connect, on the TCP peer and on the server's CONNECT | client.cpp:136, 220; server_host.cpp:448 | net.cpp:420, 381, 137 (`steady`) | same | – |
| Throttle off (`packetThrottleDeceleration = 0`) on both sides after connecting | protocol.cpp:72-79; client.cpp:174, 183; server_host.cpp:449 | net.cpp:134-138; :484, :846, :825 | same | – |
| Bandwidth limits 0/0; ENet's default ping interval (500 ms) | client.cpp:125; server_host.cpp:97 | net.cpp:275, 398 | same | – |
| Peer count | maxPlayers + 4 (server_host.cpp:97) | MAX_PEERS = 64 (net.cpp:275) | different (fine) | – |
| Channels | 3: 0 reliable world, 1 reliable entity news, 2 unreliable **unsequenced** movement (protocol.h:23-28; protocol.cpp:69) | 4: 0 world, 1 event, 2 unreliable sequenced, 3 "unreliable" (net_internal.h:16-20) | different | – |
| `CH_UNREL` really unreliable | n/a | **bug:** `packetFlags` returns RELIABLE for every channel except CH_MOVE (net.cpp:53-55), so "unreliable" RPCs and events (net_rpc.cpp:135, 230, 247) go reliable. Meanwhile `simHold` treats them as unreliable (net.cpp:79). | bug | `if (ch == CH_MOVE \|\| ch == CH_UNREL)` → unreliable / UNRELIABLE_FRAGMENT. |
| Unreliable packets kept to one datagram | MOVE_PACKET_MAX 1100; movement split into ≤ 1100 B packets (protocol.h:28; server_sync.cpp:313-328) | snapshots cut at SNAP_MTU 1150 (net_scope.cpp:357). The UNRELIABLE_FRAGMENT switch is at > 1200 B (net.cpp:55), but ENet fragments above mtu − 28 = **1172 B**, so 1173-1200 B CH_MOVE packets go as *reliable* fragments. `C_STATE` has no size cap (net_repl.cpp:1014-1037). | weaker (edge case) | Threshold = `peer->mtu - 28`. Split `C_STATE` at SNAP_MTU as A did. |
| Hairpin / multi-homed intercept (another IP on the same port, or the same IP on another port, while connecting) | client.cpp:101-118 | net_connect.cpp:792-807; set at net.cpp:405 | same | – |
| Knock intercept "Heard from X (someone trying to join)" | server_host.cpp:34-54. Re-logged every 60 s **while knocks continue** (timestamp updated only when it logs, :49-50). | net_connect.cpp:770-787. Timestamp updated on every packet (:785), so it re-logs only after a quiet minute. | different | Optional: A's periodic re-log reminds the host that someone is *still* knocking ("Heard from" with no "A connection from" = answers don't get back). |
| Port fallback (+9) and the "Port N was taken: friends must use :M, router must forward M" line | server_host.cpp:95-109 | net.cpp:271-283, 301-302 | same | The dedicated server's start line prints the *requested* port (net_server.cpp:55, uses `port`). Use `net::S().port`. |
| Address parsing: "host", "host:port", "[v6]:port", "scheme://host:port/path", whitespace | protocol.cpp:86-104 | net.cpp:331-352 | same | – |
| Socket options on the LAN sockets (broadcast, non-blocking, REUSEADDR on the listener) | lan.cpp:34-35, 63-64 | net_util.cpp:313-314, 340-341 | same | – |

## 4. Join flow, handshake, refusals, disconnects

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| Patient timeouts: 15 s to reach the host, 25 s quiet, 300 s cap | client.h:22-25; client.cpp:227-243 | net.h:134-135; net.cpp:923-932 | same | – |
| The quiet timer resets on any packet from the host | client.cpp:180 | net.cpp:779 (`dispatch`), :845, :482 | same | – |
| Progress | stages plus records received vs CKDONE n (client.cpp:142-149) | bytes of 32 KB scene pieces, then terrain logs (net.cpp:504-525; net_repl.cpp:565-592, 919-930) | better | – |
| "No answer" advice: a private address used from outside, router forward, firewall; "over TCP or UDP" | client.cpp:229-238 | net.cpp:493-502 | same (says "TCP and UDP" where A said "TCP, or TCP and UDP"; A's doc: TCP alone is enough) | Say "TCP (enough), or TCP and UDP" again. |
| Joiner-side hints on failure: "check the address, that you're on the same network, the host's firewall"; **a VPN on this machine**; Windows firewall | ui/multiplayer.cpp:50-57 | none (`noAnswerAdvice` only) | missing | Add `vpnOn()` and the generic hint to `noAnswerAdvice`/`lastError`. |
| **PROTO mismatch** refusal text | in HELLO: "The host is playing version X and you have Y. Update so you both have the same one." (server_host.cpp:336-339) | refused at ENet CONNECT, with no message (`ev.data != PROTO`, net.cpp:811-814). The client already got CONNECT, so it reports **"The host closed the connection while sending the world"** (net.cpp:850-852). The HELLO proto text (:617) can never be reached. Same for "no free peer id". | weaker (misleading) | Send `S_REFUSE` with the version text before `enet_peer_disconnect_later`, or accept the peer and refuse in HELLO. Client: `BYE_REFUSED` during cstate 1-2 → "turned away (different version or full)". |
| Schema/build mismatch text | n/a | net.cpp:618 | better | – |
| Password texts | server_host.cpp:343 | net.cpp:620 (identical) | same | – |
| Server full text | server_host.cpp:344-345 | net.cpp:640-642 (identical) | same | – |
| Invalid name | refused with "Pick a name of letters..." (server_host.cpp:341) | silently renamed "Player" (net.cpp:621-622) | different | Fine. Maybe tell the player. |
| Host's own name taken | refused (server_host.cpp:351-353) | renamed uniquely (net.cpp:643) | different (friendlier) | – |
| Ban lists (names, IPs; bans.json/ops.json) | server_host.cpp:207-241, 342 | none | missing (admin) | Port when the admin kit is done (the earlier audit, item 7). |
| Session takeover: same player again ends the old session | same **name + same IP** (server_host.cpp:347-350) | same **name + same identity key** (net.cpp:627-636; net_players.cpp:103-119) | better (survives IP changes and mobile NAT rebinding) | – |
| **Reconnect grace (60 s, the same entity back)** | none (A saved and removed at once; rejoin restored the saved record) | `keep = ev.data != BYE_NORMAL && state==2` (net.cpp:835). ENet reports a **timeout as data 0** (third_party/enet/protocol.c:149, called from check_timeouts :1379), the same as a clean leave (BYE_NORMAL = 0). A real drop is therefore **never** kept; only a rejoin before the server notices the timeout (10-30 s) is resumed. Records still restore, as in A. | bug (the ARCHITECTURE §9o claim does not hold) | Client leaves with a distinct code (e.g. `BYE_LEFT = 4004` through `disconnect_later`), or sends an app-level goodbye. Server: keep when `ev.data == 0 && state == 2`. |
| Disconnect reason in the server log | "X's connection ended without a goodbye (their game stopped answering or the line dropped / shut it, N s, code)" to the console and dashboard (server_host.cpp:463-466). A clean leave was logged from the BYE message (:640). | KLOG "X left (byeText, after N s, code)" (net.cpp:832). `byeText(0)` = "left" (net_util.cpp:129), so a **timeout is logged as "left"**. Not in the Network panel's connection log. | weaker | Fixed by the code split above. Also `connLog` joins, leaves and refusals. |
| Refusal log on the server | "Turned away X: why" in the console (server_host.cpp:329) | KWARN only (net.cpp:610) | weaker (diagnostics) | Also `connLog` it. |
| Client message when the host is lost | "Lost the connection to the host." / kicked / closed (client.cpp:761-767) | "The connection to the server was lost (left)" for code 0 (net.cpp:852 + byeText) | weaker wording | Client side: code 0 → "timed out (the line dropped)". |
| Client leaving | BYE with the last save, flush, `disconnect_later`, then 0.3 s (client.cpp:772-783) | `enet_peer_disconnect` (net.cpp:542), which **resets ENet's queues** (drops unsent reliable data), then 0.3 s | weaker (small) | Use `enet_peer_disconnect_later`. |
| Host stopping: KICK "closed" + `disconnect_later` to everyone, a short wait | server_host.cpp:155-188 (FLUSH saves 1.5 s, then up to 0.5 s, early exit) | net.cpp:533-552 (0.3 s, records saved on the server) | same (adapted) | – |
| Kick: message + `disconnect_later(BYE_KICKED)` | server_host.cpp:280-288 | net.cpp:571-583 | same | – |
| MOTD 1.5 s after arriving | server_host.cpp:488-492, 740 | net_repl.cpp:593; net.cpp:936-945 | same | – |
| Couch players: their own link, TCP when the main link is TCP | client.cpp:406-416 | n/a: local players are entities of the same peer | different (simpler) | – |

## 5. LAN, VPN, addresses, firewall

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| Announce every 1.5 s to 255.255.255.255 and 127.0.0.1 on the discovery port; JSON with name, host, players, max, port, proto, version, motd, password | lan.cpp:44-56; server_host.cpp:199-204 | net_util.cpp:305-331; net.cpp:968-971 (+ dedicated) | same | – |
| "Announce on LAN" switch | `HostOptions.lan` (server_host.h:27, :150) | always announces | missing (minor) | Add `HostOptions.lan`. |
| Scanner: REUSEADDR bind, up to 64 datagrams per poll, merge loopback and LAN copies (keep the LAN address), expire after 5 s | lan.cpp:58-102 | net_util.cpp:332-394 | same | `LanGame.self` / "(this computer)" is not ported (lan.cpp:88). |
| Discovery port taken | DQ_WARN every retry | KWARN on **every frame** while the panel is open (net_util.cpp:348 via net.cpp:592) | same (both spam) | Warn once. |
| Empty LAN list → firewall hint for the discovery port | "sudo firewall-cmd --add-port=25581/udp" (ui/multiplayer.cpp:274) | "(listening for games...)" only (net_panel.cpp:110). `firewallCommand` covers only the game port (net_connect.cpp:810-812). | missing | Show the hint for 25601/udp; include it in `firewallOpen`. |
| Adapter list; VPN vs mesh/VM classification; name lists | lan.cpp:107-180 | net_connect.cpp:51-137 | same (identical lists, 5 s cache) | – |
| `vpnOn` / `vpnAdvice` (NordVPN allowlist commands; generic advice) | lan.cpp:182-198 | net_connect.cpp:144-162 (generic advice mentions TCP too) | same (+) | – |
| VPN advice shown to the host | server_host.cpp:117; dashboard; LAN host screen | net.cpp:320 (log); net_panel.cpp:96 | same | – |
| Real LAN address (private, not VPN/VM, gateway first, 192.168 preferred; route trick otherwise) | lan.cpp:228-250 | net_connect.cpp:163-190 | same | – |
| Public IPv6 (2000::/3 via the route to 2001:4860:4860::8888); join hint `[v6]:port` | lan.cpp:276-301; server_host.cpp:116; UI refreshed every 10 s with Copy | net_connect.cpp:192-222; net.cpp:319 (logged once at host start) | same (UI thinner) | Optional: show it in the host panel with Copy. |
| Public IPv4 "Find my internet address" (curl api.ipify.org, user-initiated, off the main thread) | lan.cpp:253-271; server_dash.cpp:234-238; multiplayer.cpp:445-449 | none (only the UPnP WAN line) | missing | A button that runs it on a worker, only when clicked (it calls an outside service). |
| Windows Firewall allow-self (one UAC yes, netsh delete + in/out rules, antivirus hint) | lan.cpp:200-226; button + worker thread (multiplayer.cpp:296-308) | the code is ported (net_connect.cpp:853-891), **but** the panel shows firewall help only when `firewalldRunning()`, which is always false on Windows (net_panel.cpp:57; net_connect.cpp:815-816). The command path `net.firewall open` runs it **on the main thread**, blocking up to 20 s (net_connect.cpp:832-836). | weaker (Windows) | Show the button on Windows; run it on a worker as A did. |
| firewalld help | a copyable command for the 25580-25589 range, UDP+TCP (multiplayer.cpp:29, 420-427; server_dash.cpp:251-253) | detects firewalld; exact command for the bound port; **pkexec** button (net_connect.cpp:810-852; net.cpp:321-323; net_panel.cpp:56-64) | better (no range) | Optional: the range, in case of port fallback. |
| CGNAT guidance in the UI ("if your router's WAN address isn't the one above...") | multiplayer.cpp:461 | covered by the UPnP log lines | same (adapted) | – |
| Connection log storage | console ring | `g_connLog`, 40 lines, **no mutex**; written from the `firewallOpen` worker (net_connect.cpp:847, 916-923) while the panel reads it | bug (data race, minor) | Guard it with a mutex. |

## 6. Staying connected / practical extras

| Behaviour | DokuQuest a42 | Kosmos | Status | What to change |
|---|---|---|---|---|
| Keep-alives while loading | ENet pings; any packet resets "quiet"; level built synchronously afterwards | the same (pieces reset quiet; `loadWorld` loads the scene synchronously, net_repl.cpp:931-966) | same | A very slow scene load (> 10-30 s) could hit the server's ENet timeout in both. Load off-thread later if worlds grow. |
| Pacing of big world sends | initial chunks unthrottled (`flushChunks(p, 1<<30)`); then 1.5 MB/s per player (server_sync.cpp:254-282) | whole scene + terrain logs queued at once in 32 KB pieces (net_repl.cpp:564-592); steady-state entities under the per-client budget (net_scope.cpp:392 ff.) | same / better | – |
| Resend behaviour | ENet default | ENet default | same | – |
| NAT rebinding mid-session (client port changes) | not handled (only while connecting, through the hairpin intercept) | not handled. The identity takeover makes a manual rejoin seamless (within 10-30 s, see the reconnect bug). | same | Later: in the server intercept, accept a known peer's packets from a new address when the session ID matches (spoofing risk: needs care). |
| Flood / rate limits | – | net.cpp:648-663, buckets | better | – |
| Test switches `tcpOnly`, `testUdpLost` | client.h:28-29 | net.h:137-138; `net.join tcponly testudplost tcpafter= timeout=` (net.cpp:1100-1115) | same (+ console) | – |
| A game-facing join screen (Joining... bar, saved servers, Direct Connect) | ui/multiplayer.cpp:31-368 | editor Network panel and console only (net_panel.cpp); none in `projects/` | missing (UI) | When a game UI is built, use `joinProgress()` and `lastError`. |

---

## Where Kosmos is better than a42
- Session takeover by identity key, not by IP: it survives IP changes and mobile NAT.
- firewalld detection, and opening the port through pkexec.
- UPnP forwards are really removed on a clean exit (a42's detached worker could be killed first).
- The router's WAN address is shown in the log.
- Byte-accurate join progress, with terrain logs streaming in after the world.
- `KOSMOS_NO_UPNP` keeps test runs away from the real router.
- Flood limits.
- The schema-mismatch refusal text.

---

## Prioritised fix list

1. **Reconnect grace never fires for real drops** (bug). ENet timeout = data 0 = BYE_NORMAL (net.cpp:835; enet protocol.c:149).
   - Clients leave with a non-zero `BYE_LEFT`, through `disconnect_later`.
   - Server: `keep = ev.data == 0 && state == 2`.
   - Fix `byeText(0)` and the "left" log wording on both sides.
2. **Version-mismatch refusals are silent and misleading** (net.cpp:811-814, 850-852).
   - Send `S_REFUSE` with A's version text at CONNECT (or move the check into HELLO).
   - The client maps `BYE_REFUSED` in cstate 1-2 to a refusal message.
3. **Unresolvable host name**: fail at once with "Could not find <host>" (A client.cpp:226) instead of waiting 15 s for a misleading "No answer..." (net.cpp:365-368).
4. **TCP race timing**: restore A's `tcpAfter = 0` (UDP and TCP at once, as the owner's NETWORKING.md describes). Restart the timeout when TCP starts (A client.cpp:220).
5. **Windows firewall**: show "Allow through Windows Firewall" in the panel on Windows, and run it on a worker; today it is hidden (net_panel.cpp:57) and blocks up to 20 s from the command (net_connect.cpp:832-836).
6. **`CH_UNREL` is sent reliable** (net.cpp:53-55). Make it unreliable, and set the UNRELIABLE_FRAGMENT threshold to `mtu - 28` (1172), not 1200. Split `C_STATE` at SNAP_MTU.
7. **Don't block the game for up to 3 s when hosting stops** (`PortMapper::stop`, net_connect.cpp:398-403). Non-blocking on leave; wait only in the shutdown hook.
8. **Joiner-side advice** (A multiplayer.cpp:50-57):
   - a VPN on *this* machine;
   - "check the address / same network / host firewall";
   - "TCP alone is enough" in the router hint.
9. **Diagnostics in the Network panel's connection log**: joined, turned away (with the reason), and left/dropped (with seconds and code), as A's server console had. Keep A's periodic "Heard from" re-log while knocks continue.
10. **LAN discovery firewall hint** (25601/udp) when the list is empty; include it in `firewallOpen`. Warn once (not every frame) when the discovery port is taken.
11. **Client leave** uses `enet_peer_disconnect_later` (not `enet_peer_disconnect`, which drops queued data).
12. **"Find my internet address"** (ipify, worker thread, only when clicked) and a Copy button for the IPv6 address.
13. **Robustness gaps that a42 shared** (optional improvements):
    - SIGINT/SIGTERM → clean `leave` on the dedicated server;
    - remove stale "Kosmos" UPnP forwards at start (725-permanent ones never expire);
    - the CGNAT check on the direct-ask path;
    - a mutex on `g_connLog`;
    - the dedicated server's start log should show the bound port.
14. **Missing extras**:
    - a `HostOptions.lan` switch;
    - `LanGame.self`;
    - ban/op lists;
    - a game-facing join screen.
