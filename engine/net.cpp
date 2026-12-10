// net.cpp: multiplayer sessions over ENet (UDP). Transport, the handshake, players, kicks, chat, LAN announcements,
// the net.* commands and the Network editor panel. Replication itself is net_repl.cpp; building blocks net_util.cpp;
// the dedicated server's loop net_server.cpp.
//
// PROTOCOL (version net::PROTO). Every packet is [u8 message][body]; bodies are binary: varints (LEB128), zigzag for
// signed numbers, little-endian floats, strings as [varint length][bytes]. JSON only for rare bulk (the scene, a
// spawned entity, a whole edit log: msgpack + deflate) and for Script props changes (a msgpack merge patch).
// Channels: 0 WORLD reliable+ordered (everything that changes the scene, so it applies in one order everywhere),
//           1 EVENT reliable on its own sequence (hello, players, chat, kicks, corrections: never stuck behind a big
//             world packet), 2 MOVE unreliable+sequenced (snapshots, client states: a lost one holds nothing up).
//  client -> server
//   HELLO   (1) u16 proto, u64 component-schema hash, version, name                     EVENT, once
//   STATE   (2) ack (last snapshot decoded), client time, n x [id, parent, pos mm, quat]  MOVE, every tick
//   SPAWN   (3) msgpack+deflate entity JSON (ids in the sender's range: peer << 24)       WORLD
//   DESTROY (4) id                                                                        WORLD
//   PATCH   (5) id, n x [component, op, n x (field index, raw value), merge patch]        WORLD, 10 Hz when changed
//   TEDIT   (6) planet, local seq, SdfEdit (the 32-byte record, terrain_edits.h)          WORLD
//   VEDIT   (7) grid, n x [x y z, material]                                               WORLD
//   CHAT (8) text   TSYNC (9) planet: "send me the whole edit log"
//   TBAKE  (12) planet, region: "send me the baked terrain of this region" (the stubs its terrain wants)
//  server -> client
//   REFUSE (32) reason · WELCOME (33) peer id, id range, first id, server time, tick rate, spawn planet and place,
//   session name · SCENE (34) Scene::save, msgpack+deflate · SNAP (35) seq, base seq, server time, scene time, time
//   scale, changed entities [id delta, flags, absolute state or deltas vs the base], removed ids — MOVE, every tick,
//   only entities within the interest radius of the client's players, never the client's own ·
//   SPAWN/DESTROY/PATCH (36-38) as above · TEDIT (39) planet, log index, author peer, author seq, SdfEdit: in the
//   server's log order, to everyone (the author takes it as confirmation) · VEDIT (40) · TSYNC (41) planet, the live
//   log as a KED1 blob (32-byte records from its base; older edits are baked) · TLOG (47) planet, first seq, end, KED1
//   piece (after the scene: its terrains carry their baked chunks only as keys) · TBAKED (48) planet, n x KBC1 chunk ·
//   PLAYERS (42) the player list · CHAT (43) · KICK (44) reason · CORRECT (45) id, state: "you are here"
// Authority: the server orders and applies everything. Clients own their Player entities (movement is
// client-authoritative, the server checks the speed and corrects); everything else the server simulates. Clients
// predict their own terrain edits and reorder them when the server's order differs (net_repl.cpp onEdit).
#include <enet/enet.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "mods.h"
#include "net_internal.h"
#include "savegame.h"

namespace kosmos {

void NetObject::update(Scene&, double dt) {
  if (entity) net::entityFrame(*entity, dt);
}

namespace net {

static State g_state;
State& S() { return g_state; }
static Scene& sc() { return engine().scene; }

// ---- transport --------------------------------------------------------------------------------------------------------
static u32 packetFlags(int ch, size_t size) {
  if (ch != CH_MOVE && ch != CH_UNREL) return ENET_PACKET_FLAG_RELIABLE;
  return size > 1172 ? ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT : 0;   // (ENet fragments past MTU 1200 - 28: must not turn reliable)
}
Peer* peerById(int id) {
  for (auto& p : S().peers)
    if (p.id == id) return &p;
  return nullptr;
}
static Peer* peerOf(ENetPeer* e) {
  for (auto& p : S().peers)
    if (p.peer == e) return &p;
  return nullptr;
}
// ---- net.sim: packets wait (lag, jitter) or are lost on the way out and on the way in. Reliable channels keep their
//      order, and a "lost" reliable packet arrives a resend later (ENet below would send it again); unreliable ones
//      may come out of order or not at all. ENet's own pings don't see any of it: the RTT we show is measured on our
//      packets (the snapshot echoes the client's clock).
static bool g_noSim = false;   // (goodbyes while leaving go at once)
static Rng& simRng() {
  static Rng r((u64)(nowSeconds() * 1e6));
  return r;
}
static bool simHold(ENetPeer* p, int ch, bool in, const u8* d, size_t n) {
  NetSim& sm = S().sim;
  if (!sm.on() || g_noSim) return false;
  bool reliable = ch != CH_MOVE && ch != CH_UNREL;
  double delay = sm.lag * 0.5e-3 + (sm.jitter > 0 ? simRng().range(-0.5, 0.5) * sm.jitter * 1e-3 : 0.0);
  if (sm.loss > 0 && simRng().uniform() < sm.loss) {
    if (!reliable) {
      sm.dropped++;
      return true;
    }
    delay += std::max(0.05, sm.lag * 1e-3 * 1.5);   // (a resend)
  }
  double at = nowSeconds() + std::max(0.0, delay);
  if (reliable) {
    double& last = sm.lastAt[(u64)(uintptr_t)p * 16 + (u64)ch * 2 + (in ? 1 : 0)];
    at = std::max(at, last);
    last = at;
  }
  auto it = sm.q.end();
  while (it != sm.q.begin() && std::prev(it)->at > at) --it;
  sm.q.insert(it, NetSim::Pkt{at, p, ch, in, std::vector<u8>(d, d + n)});
  sm.delayed++;
  return true;
}
static void rawSend(ENetPeer* p, int ch, const u8* d, size_t n) {
  ENetPacket* pk = enet_packet_create(d, n, packetFlags(ch, n));
  if (enet_peer_send(p, (u8)ch, pk) < 0) enet_packet_destroy(pk);
}
void countMsg(bool out, u8 type, size_t bytes) {
  MsgCount& c = (out ? S().typeOut : S().typeIn)[type];
  c.msgs++;
  c.bytes += bytes;
}
void sendTo(ENetPeer* p, int ch, const Writer& w) {
  if (!p || w.b.empty()) return;
  S().msgsOut++;
  S().appOut += w.b.size();
  countMsg(true, w.b[0], w.b.size());
  if (Peer* pp = peerOf(p)) pp->bytesOut += w.b.size();
  if (!simHold(p, ch, false, w.b.data(), w.b.size())) rawSend(p, ch, w.b.data(), w.b.size());
}
void toServer(int ch, const Writer& w) { sendTo(S().server, ch, w); }
void broadcast(int ch, const Writer& w, int exceptPeer) {
  if (S().sim.on() && !g_noSim) {
    for (auto& p : S().peers)
      if (p.state == 2 && p.id != exceptPeer) sendTo(p.peer, ch, w);
    return;
  }
  ENetPacket* pk = nullptr;
  for (auto& p : S().peers)
    if (p.state == 2 && p.id != exceptPeer) {
      if (!pk) pk = enet_packet_create(w.b.data(), w.b.size(), packetFlags(ch, w.b.size()));
      enet_peer_send(p.peer, (u8)ch, pk);
      p.bytesOut += w.b.size();
      S().appOut += w.b.size();
      S().msgsOut++;
      countMsg(true, w.b[0], w.b.size());
    }
  if (pk && pk->referenceCount == 0) enet_packet_destroy(pk);
}
static std::string peerAddress(const ENetPeer* p) {
  char buf[64] = "?";
  if (p) enet_address_get_host_ip(&p->address, buf, sizeof buf);
  return strf("%s:%d", buf, p ? (int)p->address.port : 0);
}
static void steady(ENetPeer* p) {   // ENet's own throttle would drop unreliable packets on any jittery link: we pace ourselves
  p->packetThrottleDeceleration = 0;
  p->packetThrottle = p->packetThrottleLimit;
  enet_peer_timeout(p, 0, 10000, 30000);   // half a minute without a word: gone (DokuQuest's patience: Wi-Fi drops out)
}

// the component types and their fields, by name: peers must agree (field indices travel on the wire)
u64 schemaHash() {
  std::vector<std::string> parts;
  for (auto& t : componentTypes()) {
    std::string s = t.name;
    for (auto& f : t.fields) s += strf("|%s:%d", f.name.c_str(), (int)f.type);
    parts.push_back(s);
  }
  std::sort(parts.begin(), parts.end());
  u64 h = 1469598103934665603ULL;
  for (auto& p : parts) h = hashCombine(h, hashString(p));
  return h;
}

// ---- players ------------------------------------------------------------------------------------------------------
static std::vector<NetPlayer> buildPlayers() {
  State& st = S();
  std::vector<NetPlayer> v;
  for (auto& [id, e] : sc().entities()) {
    auto* s = e->get<Script>();
    auto* n = e->get<NetObject>();
    if (!s || !isPlayerEntity(*e) || !n) continue;
    if (n->owner == 0 && st.dedicated) continue;   // (a player saved in the scene file, nobody's)
    Peer* pr = peerById(n->owner);
    if (n->owner && !pr) continue;
    NetPlayer p;
    p.peer = (u8)n->owner;
    p.entity = id;
    p.local = s->props.value("local", 0);
    p.name = n->owner == 0 ? st.name : pr->name;
    if (p.local > 0) p.name += strf(" (%d)", p.local + 1);
    p.ping = pr ? (float)pr->peer->roundTripTime : 0.f;
    v.push_back(p);
  }
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.peer != b.peer ? a.peer < b.peer : a.local < b.local; });
  return v;
}
static void updatePlayers(double now) {
  State& st = S();
  std::vector<NetPlayer> v = buildPlayers();
  bool same = v.size() == st.playerList.size();
  for (size_t i = 0; same && i < v.size(); i++) same = v[i].entity == st.playerList[i].entity && v[i].name == st.playerList[i].name;
  if (same && !st.playersDirty && now - st.playersAt < 2.0) return;
  st.playerList = v;
  st.playersDirty = false;
  st.playersAt = now;
  Writer w(S_PLAYERS);
  w.var(v.size());
  for (auto& p : v) {
    w.u8_(p.peer);
    w.u8_((u8)p.local);
    w.var(p.entity);
    w.str(p.name);
    w.u16_((u16)std::min(65535.f, p.ping));
  }
  broadcast(CH_EVENT, w);
}
static void st_rejected() { S().rejected++; }
static std::string lowerName(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
static std::string uniqueName(std::string n) {
  if (n.empty()) n = "Player";
  n = n.substr(0, 32);
  auto taken = [&](const std::string& s) {
    if (s == S().name) return true;
    for (auto& p : S().peers)
      if (p.name == s) return true;
    return false;
  };
  if (!taken(n)) return n;
  for (int i = 2;; i++)
    if (!taken(strf("%s #%d", n.c_str(), i))) return strf("%s #%d", n.c_str(), i);
}
static void chatLine(const std::string& from, const std::string& text) {
  std::string l = from + ": " + text;
  KLOG("[chat] %s", l.c_str());
  S().chat.push_back(l);
  if (S().chat.size() > 50) S().chat.erase(S().chat.begin());
}

// ---- sessions ---------------------------------------------------------------------------------------------------------
static void dropTcpTry() {
  JoinState& js = S().join;
  if (js.host2) {
    if (js.peer2) enet_peer_disconnect_now(js.peer2, BYE_NORMAL);
    enet_host_destroy(js.host2);
    js.host2 = nullptr, js.peer2 = nullptr;
    js.tcp.reset();
  }
}

static void resetSession() {
  State& st = S();
  st.role = NetRole::Off;
  st.host = nullptr;
  st.server = nullptr;
  st.peers.clear();
  st.playerList.clear();
  st.me = 0;
  st.cstate = 0;
  st.dedicated = false;
  st.tickAcc = st.fieldAcc = 0;
  st.idBase = 1, st.idEnd = 1u << ID_SHIFT, st.idNext = 1;
  st.serverClock = NetClock{};
  st.sim.q.clear();
  st.sim.lastAt.clear();
  st.upnp.reset();
  st.tcp.reset();
  st.lan.reset();
  st.join = JoinState{};
  st.kept.clear();
  st.resumeEntities.clear();
  st.records = json::object();
  st.recordApplied.clear();
  st.patchPending.clear();
}

bool host(int port, bool upnp, bool dedicated) {
  HostOptions o = S().hostOpts;
  o.port = port, o.upnp = upnp, o.dedicated = dedicated;
  return host(o);
}
HostOptions& hostOptions() { return S().hostOpts; }

bool host(const HostOptions& o) {
  State& st = S();
  if (st.role != NetRole::Off) leave("hosting anew");
  if (!enetUp()) return false;
  connLogClear();
  ENetHost* h = nullptr;
  int bound = 0;
  for (int port = o.port; port < o.port + 10 && !h; port++) {   // a taken port: the next ones (DokuQuest)
    ENetAddress a;
    a.host = ENET_HOST_ANY;
    a.port = (u16)port;
    h = enet_host_create(&a, MAX_PEERS, CHANNELS, 0, 0);
    if (h) bound = port;
  }
  if (!h) {
    enetDown();
    st.lastError = strf("no free UDP port between %d and %d (another game on them?)", o.port, o.port + 9);
    KERR("net: %s", st.lastError.c_str());
    return false;
  }
  h->mtu = 1200;   // fits VPN tunnels and PPPoE links without being cut up on the way (ENet: 1392)
  h->intercept = knockIntercept;
  Engine& en = engine();
  if (!o.dedicated && !en.playing()) en.play();   // the host plays too
  resetSession();
  st.hostOpts = o;
  st.hostOpts.port = bound;
  st.host = h;
  st.role = NetRole::Host;
  st.dedicated = o.dedicated;
  st.port = bound;
  st.startedAt = nowSeconds();
  st.lastError.clear();
  if (!o.dedicated || st.sessionName.empty()) st.sessionName = o.dedicated ? sc().name : st.name + "'s game";   // (--name names a server)
  replStart();
  loadPlayerRecords();
  st.lan = std::make_unique<LanBeacon>();
  if (bound != o.port) connLog(strf("Port %d was taken: hosting on %d (friends must use :%d, and the router must forward %d)", o.port, bound, bound, bound));
  else connLog(strf("Listening on UDP port %d", bound));
  if (o.tcp) {   // and TCP on the same number: a friend whose network drops incoming UDP carries on over TCP
    st.tcp = std::make_unique<TcpRelayServer>();
    if (st.tcp->start(bound, bound))
      connLog(strf("Listening on TCP port %d too (%s): friends can join with only TCP forwarded", bound, st.tcp->dual ? "IPv4 and IPv6" : "IPv4"));
    else {
      connLog(strf("TCP port %d is taken: friends can join over UDP only", bound));
      st.tcp.reset();
    }
  }
  const char* noUpnp = getenv("KOSMOS_NO_UPNP");   // test runs (tools/headless.sh sets it): never touch the real router
  bool testRun = noUpnp && *noUpnp && std::string(noUpnp) != "0";
  const char* fakeRouter = getenv("KOSMOS_UPNP_URL");   // tests: a pretend router on 127.0.0.1 (net_connect.cpp asks only it)
  if (fakeRouter && std::string(fakeRouter).rfind("http://127.0.0.1:", 0) == 0) testRun = false;
  if (o.upnp && testRun) connLog("Not asking the router (KOSMOS_NO_UPNP is set: a test run)");
  else if (o.upnp) {
    st.upnp = std::make_unique<PortMapper>();
    st.upnp->start(bound);
  } else if (!o.upnp) connLog("Not asking the router to let friends in from the internet (switched off)");
  if (std::string six = internetAddress6(); !six.empty()) connLog(strf("This computer's IPv6 address: friends can join [%s]:%d (over TCP)", six.c_str(), bound));
  if (std::string v = vpnAdvice(bound); !v.empty()) connLog(v);
  if (firewalldRunning())
    connLog(strf("The firewall (firewalld) is on: other computers can't reach port %d until it is opened. Run: %s (or Network panel: Open the firewall)",
                 bound, firewallCommand(bound).c_str()));
  std::string lanAddr = localAddress();
  KLOG("net: hosting '%s' on UDP %d%s%s%s", st.sessionName.c_str(), bound, lanAddr.empty() ? "" : ", LAN address ",
       lanAddr.empty() ? "" : strf("%s:%d", lanAddr.c_str(), bound).c_str(), o.password.empty() ? "" : " (password)");
  return true;
}

// "host", "host:port", "kosmos://host:port/...", "[v6]:port" (IPv6 goes over TCP: ENet's UDP is IPv4 only)
static bool parseAddress(const std::string& text, std::string& hostName, int& port) {
  std::string s = text;
  while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
  while (!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
  if (auto i = s.find("://"); i != std::string::npos) s = s.substr(i + 3);
  if (auto i = s.find('/'); i != std::string::npos) s = s.substr(0, i);
  port = NET_DEFAULT_PORT;
  if (!s.empty() && s[0] == '[') {
    auto e = s.find(']');
    if (e == std::string::npos) return false;
    hostName = s.substr(1, e - 1);
    if (e + 1 < s.size() && s[e + 1] == ':') port = atoi(s.c_str() + e + 2);
    return !hostName.empty() && port > 0 && port < 65536;
  }
  auto c = s.rfind(':');
  if (c != std::string::npos && s.find(':') == c) {
    port = atoi(s.c_str() + c + 1);
    s = s.substr(0, c);
  }
  hostName = s;
  return !hostName.empty() && port > 0 && port < 65536;
}

bool join(const std::string& address) {
  JoinOptions o;
  o.address = address;
  return join(o);
}

static void startTcpTry() {
  State& st = S();
  JoinState& js = st.join;
  js.triedTcp = true;
  auto r = std::make_unique<TcpRelayClient>();
  if (!r->start(js.hostName, js.port)) {
    connLog("Could not look up " + js.hostName + " for a TCP connection");
    return;
  }
  js.host2 = enet_host_create(nullptr, 1, CHANNELS, 0, 0);
  if (!js.host2) return;
  js.host2->mtu = 1200;
  ENetAddress a;
  enet_address_set_host_ip(&a, "127.0.0.1");
  a.port = (u16)r->localPort();
  js.peer2 = enet_host_connect(js.host2, &a, CHANNELS, PROTO);
  if (!js.peer2) {
    enet_host_destroy(js.host2);
    js.host2 = nullptr;
    return;
  }
  enet_peer_timeout(js.peer2, 0, 10000, 30000);
  js.tcp = std::move(r);
  if (nowSeconds() - st.startedAt > 0.5) st.startedAt = nowSeconds();   // (its own 15 s, as DokuQuest)
  connLog(strf("Trying %s:%d over TCP as well (the first to answer is kept, UDP if both do)", js.hostName.c_str(), js.port));
}

bool join(const JoinOptions& o) {
  State& st = S();
  std::string hostName;
  int port;
  if (!parseAddress(o.address, hostName, port)) {
    st.lastError = "that address doesn't look right: " + o.address;
    KERR("net: %s", st.lastError.c_str());
    return false;
  }
  if (st.role != NetRole::Off) leave("joining another game");
  if (!enetUp()) return false;
  connLogClear();
  ENetHost* h = enet_host_create(nullptr, 1, CHANNELS, 0, 0);
  if (!h) {
    enetDown();
    st.lastError = "the network could not start";
    return false;
  }
  h->mtu = 1200;
  h->intercept = hairpinIntercept;
  ENetAddress a;
  bool udpNowhere = enet_address_set_host(&a, hostName.c_str()) != 0;   // (an IPv6 address or name: TCP can reach it)
  if (udpNowhere && !hostResolves(hostName)) {
    enet_host_destroy(h);
    enetDown();
    st.lastError = "Could not find " + hostName + ": check the name (and that this computer is online)";
    connLog(st.lastError);
    return false;
  }
  a.port = (u16)port;
  if (o.testUdpLost || o.tcpOnly || udpNowhere) {   // (UDP goes nowhere: the discard port)
    enet_address_set_host_ip(&a, "127.0.0.1");
    a.port = 9;
  }
  ENetPeer* p = enet_host_connect(h, &a, CHANNELS, PROTO);
  if (!p) {
    enet_host_destroy(h);
    enetDown();
    st.lastError = "could not start a connection";
    return false;
  }
  enet_peer_timeout(p, 0, 10000, 30000);
  resetSession();
  st.host = h;
  st.server = p;
  st.role = NetRole::Client;
  st.cstate = 0;
  st.address = strf("%s:%d", hostName.c_str(), port);
  st.startedAt = nowSeconds();
  st.lastError.clear();
  JoinState& js = st.join;
  js.opts = o;
  js.hostName = hostName;
  js.port = port;
  js.udpNowhere = udpNowhere;
  js.heardAt = st.startedAt;
  if (udpNowhere) connLog(hostName + " has no IPv4 address (IPv6, or a name not found): trying TCP");
  if (o.testUdpLost) connLog("(test: the UDP attempt goes nowhere)");
  if (o.tcpOnly || udpNowhere) startTcpTry();
  KLOG("net: joining %s ...", st.address.c_str());
  return true;
}

static void sayHello() {
  State& st = S();
  Writer w(C_HELLO);
  w.u16_(PROTO);
  w.u64_(schemaHash());
  w.str(KOSMOS_VERSION);
  w.str(st.name);
  w.str(st.join.opts.password);
  w.str(identityKey());
  w.u8_((u8)std::clamp((int)engine().players.size(), 1, 4));   // our split-screen players (kept ones come back)
  w.str(mods::netList().dump());   // (polishC) our player mods that change the game: the server checks them (mods.cpp)
  toServer(CH_EVENT, w);
  st.cstate = 1;
}

// the join in progress: the TCP attempt alongside, the first to answer kept (UDP when both do)
static void joinPoll(double now) {
  State& st = S();
  JoinState& js = st.join;
  if (st.role != NetRole::Client || st.cstate != 0) return;
  if (!js.triedTcp && js.opts.tcpAfter >= 0 && now - st.startedAt > js.opts.tcpAfter) startTcpTry();
  if (!js.host2) return;
  ENetEvent ev;
  bool won = false;
  while (js.host2 && enet_host_service(js.host2, &ev, 0) > 0) {
    if (ev.type == ENET_EVENT_TYPE_CONNECT) {
      won = true;
      break;
    }
    if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
    if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
      connLog("The TCP attempt was turned away");
      dropTcpTry();
      return;
    }
  }
  if (won) {
    if (st.server) enet_peer_disconnect_now(st.server, BYE_NORMAL);   // (the UDP side may have got half way)
    enet_host_destroy(st.host);
    st.host = js.host2, st.server = js.peer2;
    js.host2 = nullptr, js.peer2 = nullptr;
    js.overTcp = true;
    js.heardAt = now;
    connLog("The host answered over TCP: going on that way");
    steady(st.server);
    sayHello();
  } else if (js.tcp && js.tcp->failed()) {
    connLog("TCP got no answer either");
    dropTcpTry();
  }
}

// why a join failed, in words that say what to do (DokuQuest client.cpp)
static std::string noAnswerAdvice() {
  State& st = S();
  JoinState& js = st.join;
  if (privateAddress(js.hostName))
    return "No answer from " + js.hostName + ". That's an address inside the host's home: it only works on the host's own network. From mobile data or "
           "another house, join by the host's internet address (the host's Network panel shows what the router said)";
  std::string vpn = vpnOn();
  return std::string("No answer from ") + st.address + (js.triedTcp ? " over UDP or TCP" : "") +
         ". Check the address and the port. On the internet the host's router must forward that port (TCP and UDP) to the host's computer (the "
         "host's Network panel says whether the router did it by itself), and the host's firewall must let it in" +
         (vpn.empty() ? std::string(".") : ". A VPN is on here (" + vpn + "): it can keep you from reaching computers on your home network; turn it off to play together.");
}

JoinProgress joinProgress() {
  State& st = S();
  JoinProgress p;
  JoinState& js = st.join;
  p.overTcp = js.overTcp;
  if (st.role != NetRole::Client) return p;
  if (st.cstate == 0) {
    p.stage = 1, p.fraction = 0.03f, p.text = "Reaching " + st.address + (js.host2 ? " (UDP and TCP)" : "");
  } else if (st.cstate == 1) {
    p.stage = 2, p.fraction = 0.08f, p.text = "Saying hello";
  } else if (st.cstate == 2) {
    p.stage = 3, p.done = (double)js.worldGot, p.total = (double)js.worldBytes;
    p.fraction = 0.1f + 0.85f * (js.worldBytes ? (float)std::min(1.0, p.done / p.total) : 0.f);
    p.text = js.worldBytes ? strf("Downloading the world: %s of %s", fmtBytes(p.done).c_str(), fmtBytes(p.total).c_str()) : "Waiting for the world";
  } else {
    p.stage = 4, p.done = (double)js.logGot, p.total = (double)js.logBytes;
    p.fraction = js.logBytes && js.logGot < js.logBytes ? 0.95f + 0.05f * (float)(p.done / p.total) : 1.f;
    p.text = js.logBytes && js.logGot < js.logBytes ? strf("In the world; terrain changes still coming: %s of %s", fmtBytes(p.done).c_str(), fmtBytes(p.total).c_str())
                                                     : "In the world";
  }
  return p;
}

void leave(const std::string& why) {
  State& st = S();
  if (st.role == NetRole::Off) return;
  Engine& en = engine();
  bool client = st.role == NetRole::Client, inWorld = st.cstate == 3;
  g_noSim = true;   // (the goodbyes go now)
  if (st.role == NetRole::Host) {
    Writer w(S_KICK);
    w.str(why == "left" ? "the host closed the game" : why);
    for (auto& p : st.peers) {
      sendTo(p.peer, CH_EVENT, w);
      enet_peer_disconnect_later(p.peer, BYE_CLOSED);
    }
    for (auto& p : std::vector<Peer>(st.peers)) peerGone(p, false);   // their players leave with them (we may play on alone)
    savePlayerRecords();
  } else if (st.server) enet_peer_disconnect_later(st.server, BYE_NORMAL);
  dropTcpTry();
  if (st.host) {   // a moment for the goodbyes to go out
    ENetEvent ev;
    double until = nowSeconds() + (st.peers.empty() && !client ? 0.0 : 0.3);
    while (nowSeconds() < until && enet_host_service(st.host, &ev, 10) >= 0)
      if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
    enet_host_destroy(st.host);
    st.join.tcp.reset();   // (after the host: its thread bridged it)
    enetDown();
  }
  replStop();
  resetSession();
  g_noSim = false;
  if (client) {   // this machine's own scene comes back
    if (inWorld && en.playing()) en.stop();
    if (st.restore) {
      std::string path = st.restoreScene.value("_path", "");
      en.scene.clear();
      en.scene.load(st.restoreScene);
      en.scene.path = path;
      st.restore = false;
      st.restoreScene = nullptr;
    }
    if (en.mode == Mode::Game && !en.playing() && !en.quit) en.play();   // (the game alone goes on, single-player)
  }
  KLOG("net: session over (%s)", why.c_str());
}

bool kick(const std::string& who, const std::string& reason) {
  if (!isServer()) return false;
  for (auto& p : S().peers)
    if (std::to_string(p.id) == who || p.name == who) {
      Writer w(S_KICK);
      w.str(reason);
      sendTo(p.peer, CH_EVENT, w);
      enet_peer_disconnect_later(p.peer, BYE_KICKED);
      KLOG("net: kicked %s (%s)", p.name.c_str(), reason.c_str());
      return true;
    }
  return false;
}

NetRole role() { return S().role; }
bool inSession() { return S().role == NetRole::Host || (S().role == NetRole::Client && S().cstate == 3); }
u8 localPeer() { return S().me; }
std::vector<NetPlayer> players() { return isServer() ? buildPlayers() : S().playerList; }
std::vector<LanGame> lanGames() {
  State& st = S();
  if (!st.lan) st.lan = std::make_unique<LanBeacon>();
  st.lan->listen();
  st.lan->poll();
  return st.lan->found;
}

// ---- incoming ---------------------------------------------------------------------------------------------------------
static bool validName(const std::string& n) {
  if (n.empty() || n.size() > 24 || n[0] == ' ' || n.back() == ' ') return false;
  for (char c : n)
    if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != ' ' && c != '#' && c != '(' && c != ')') return false;
  return true;
}
static void refuse(Peer& p, const std::string& why) {
  Writer w(S_REFUSE);
  w.str(why);
  sendTo(p.peer, CH_EVENT, w);
  enet_peer_disconnect_later(p.peer, BYE_REFUSED);
  p.state = -1;
  KWARN("net: refused %s (%s): %s", p.address.c_str(), p.name.c_str(), why.c_str());
  connLog("Turned away " + p.name + " (" + p.address + "): " + why);
}
static void onHello(Peer& p, Reader& r) {
  State& st = S();
  u16 proto = r.u16_();
  u64 schema = r.u64_();
  std::string version = r.str(), name = r.str(), password = r.str(), key = r.str();
  p.locals = std::clamp((int)r.u8_(), 1, 4);
  std::string theirMods = r.ok && r.p < r.e ? r.str() : std::string("[]");   // (polishC; an older client sends none)
  if (!r.ok || proto != PROTO) return refuse(p, strf("A different network protocol (%d; this server speaks %d): update the game", proto, PROTO));
  // (polishC) player mods first: a mod's components would also make the schema differ, with a vaguer reason
  if (std::string why = mods::checkPeer(theirMods); !why.empty()) return refuse(p, why);
  if (schema != schemaHash()) return refuse(p, "A different build of the engine or game (component fields differ): " + version + " vs " KOSMOS_VERSION);
  HostOptions& o = st.hostOpts;
  if (!o.password.empty() && password != o.password) return refuse(p, password.empty() ? "This server needs a password." : "That password isn't right.");
  name = name.substr(0, 24);
  if (!validName(name)) name = "Player";
  if (key.size() < 16 || key.size() > 128) return refuse(p, "No identity key (an old game?)");
  p.idHash = identityHash(key);
  p.name = name;
  // the same player again (a crash, a dropped line): it takes over its old session; anyone else picks another name
  for (auto& other : st.peers)
    if (&other != &p && other.state >= 1 && lowerName(other.name) == lowerName(name)) {
      if (other.idHash != p.idHash) return refuse(p, "Someone called " + name + " is playing here now: pick another name (Network panel: Your name)");
      KLOG("net: %s came back: the old session goes", name.c_str());
      enet_peer_disconnect_now(other.peer, BYE_TAKEN_OVER);
      Peer gone = other;
      std::erase_if(st.peers, [&](const Peer& x) { return x.peer == gone.peer; });
      peerGone(gone, true);
      break;
    }
  Peer* me = peerOf(p.peer);   // (the list may have changed)
  if (!me) return;
  if (std::string why = banRefusal(*me); !why.empty()) return refuse(*me, why);   // (by identity, name or address: net_admin.cpp)
  if (std::string why = claimRecord(*me); !why.empty()) return refuse(*me, why);
  int playing = 0;
  for (auto& q : st.peers) playing += q.state >= 1;
  if (playing >= o.maxPlayers) return refuse(*me, strf("The server is full (%d players). Try again in a while.", o.maxPlayers));
  if (lowerName(me->name) == lowerName(st.name) && !st.dedicated) me->name = uniqueName(me->name);   // (the host's own name)
  me->state = 1;   // the world goes out on the next tick
  connLog(strf("%s joined from %s (peer %d%s)", me->name.c_str(), me->address.c_str(), me->id, me->resumes.empty() ? "" : strf(", taking %d player(s) back", (int)me->resumes.size()).c_str()));
}

static bool flooding(Peer& p, size_t size) {   // more than 1 MB or 3000 messages a second for 5 s in a row: kicked
  double now = nowSeconds();
  if (now - p.floodAt >= 1.0) {
    bool over = p.floodBytes > (1u << 20) || p.floodMsgs > 3000;
    p.floodSeconds = over ? p.floodSeconds + 1 : 0;
    p.floodBytes = p.floodMsgs = 0;
    p.floodAt = now;
    if (p.floodSeconds >= 5) {
      kick(std::to_string(p.id), "too much traffic (flooding)");
      return true;
    }
  }
  p.floodBytes += size;
  p.floodMsgs++;
  return false;
}

static void onServerPacket(Peer& p, const u8* data, size_t size) {
  p.bytesIn += size;
  if (p.state < 0 || flooding(p, size)) return;
  Reader r(data + 1, size - 1);
  u8 type = data[0];
  if (type == C_HELLO) {
    if (p.state == 0) onHello(p, r);
    return;
  }
  if (p.rebindNonce) {   // at a new address, on trial: nothing but its proof is taken (net_connect.cpp rebindFrom)
    if (type == C_REBIND) rebindAnswer(p, r);
    return;
  }
  if (type == C_REBIND) return;
  if (type == C_CHAT) {
    std::string text = r.str().substr(0, 400);
    if (!r.ok || text.empty() || p.state != 2) return;
    if (!p.chat.take(1.0, 5)) {   // a line a second, five at once
      st_rejected();
      return;
    }
    if (chatCommand(p, text)) return;   // "/kick bob": a command, with the player's permission level
    if (isMuted(p)) return;
    Writer w(S_CHAT);
    w.str(p.name);
    w.str(text);
    broadcast(CH_EVENT, w);
    chatLine(p.name, text);
    return;
  }
  if (p.state != 2) return;
  if (type == C_CMDS) onCommands(p, r);
  else if (type == C_RPC) onRpc(&p, r);
  else onClientMessage(p, type, r);
}

static void onClientPacket(const u8* data, size_t size) {
  State& st = S();
  Reader r(data + 1, size - 1);
  u8 type = data[0];
  switch (type) {
    case S_REFUSE: {
      std::string why = r.str();
      st.lastError = "refused: " + why;
      KERR("net: the server refused us: %s", why.c_str());
      leave("refused");
      return;
    }
    case S_KICK: {
      std::string why = r.str();
      st.lastError = why;
      KWARN("net: %s", why.c_str());
      leave(why);
      return;
    }
    case S_WELCOME: {
      if (st.cstate == 3) {   // the host loaded a save: the world comes again (our own scene stays kept for leaving)
        replStop();
        st.join.worldBuf.clear();
        st.join.worldGot = st.join.logGot = 0;
        KLOG("net: the host loaded a save: getting the world again");
      }
      st.me = r.u8_();
      st.idBase = r.u32_();
      st.idEnd = r.u32_();
      st.idNext = r.u32_();
      double serverT = r.f64();
      st.rate = r.f32();
      st.spawnPlanet = (u32)r.var();
      st.hasSpawnPos = r.u8_() != 0;
      st.spawnPos.x = r.f64(), st.spawnPos.y = r.f64(), st.spawnPos.z = r.f64();
      st.sessionName = r.str();
      st.dedicated = r.u8_() != 0;
      st.tickRate = r.f32();
      st.serverMove = r.u8_() != 0;
      st.resumeEntities.clear();
      for (u64 i = 0, n = std::min<u64>(r.var(), 4); i < n && r.ok; i++) {   // our players the server kept: [local][entity]
        int local = r.u8_();
        st.resumeEntities[(u32)r.var()] = std::clamp(local, 0, 3);
      }
      std::vector<u8> rec = r.blob();
      st.records = rec.empty() ? json() : json::from_msgpack(rec, true, false);
      if (!st.records.is_object()) st.records = json::object();
      st.recordApplied.clear();
      if (!r.ok) return;
      st.serverClock.heard(serverT, nowSeconds());
      st.cstate = 2;
      KLOG("net: welcome to '%s': we are peer %d, loading the world...", st.sessionName.c_str(), st.me);
      return;
    }
    case S_REBIND: {   // our packets reach the server from a new address (our router moved us): prove it is us
      u64 nonce = r.u64_();
      if (!r.ok) return;
      Writer w(C_REBIND);
      w.str(rebindProof(identityHash(identityKey()), nonce));
      toServer(CH_EVENT, w);
      KLOG("net: the server sees us at a new address: answered its check");
      return;
    }
    case S_SCENE:
      if (st.cstate == 2 && !loadWorld(r)) {
        st.lastError = "the world did not load";
        leave(st.lastError);
      }
      return;
    case S_PLAYERS: {
      std::vector<NetPlayer> v(r.var());
      for (auto& p : v) {
        p.peer = r.u8_();
        p.local = r.u8_();
        p.entity = (u32)r.var();
        p.name = r.str();
        p.ping = r.u16_();
      }
      if (r.ok) st.playerList = v;
      return;
    }
    case S_CHAT: {
      std::string from = r.str(), text = r.str();
      if (r.ok) chatLine(from, text);
      return;
    }
    case S_RPC:
      if (st.cstate == 3) onRpc(nullptr, r);
      return;
    default:
      if (type == S_SNAP) st.snapBytes = st.snapBytes * 0.95 + (double)size * 0.05;
      onServerMessage(type, r);
  }
}

// a packet for the game (now, or when net.sim lets it through)
static void dispatch(ENetPeer* from, const u8* data, size_t size) {
  State& st = S();
  if (!size) return;
  st.msgsIn++;
  st.appIn += size;
  countMsg(false, data[0], size);
  try {
    if (st.role == NetRole::Host) {
      if (Peer* p = peerOf(from)) onServerPacket(*p, data, size);
    } else if (st.role == NetRole::Client && from == st.server) {
      st.join.heardAt = nowSeconds();
      onClientPacket(data, size);
    }
  } catch (std::exception& e) {   // (a malformed message is dropped, never the game)
    KWARN("net: bad %s from %s: %s", msgName(data[0]), peerAddress(from).c_str(), e.what());
  }
}
void simPump() {
  State& st = S();
  NetSim& sm = st.sim;
  double now = nowSeconds();
  while (!sm.q.empty() && sm.q.front().at <= now && st.role != NetRole::Off) {
    NetSim::Pkt pk = std::move(sm.q.front());
    sm.q.pop_front();
    bool alive = st.role == NetRole::Host ? peerOf(pk.peer) != nullptr : pk.peer == st.server;
    if (!alive) continue;
    if (pk.in) dispatch(pk.peer, pk.data.data(), pk.data.size());
    else rawSend(pk.peer, pk.ch, pk.data.data(), pk.data.size());
  }
}

static void handle(ENetEvent& ev) {
  State& st = S();
  if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
    if (!simHold(ev.peer, ev.channelID, true, ev.packet->data, ev.packet->dataLength)) dispatch(ev.peer, ev.packet->data, ev.packet->dataLength);
    enet_packet_destroy(ev.packet);
    return;
  }
  if (st.role == NetRole::Host) {
    if (ev.type == ENET_EVENT_TYPE_CONNECT) {
      int id = 1;
      while (peerById(id) && id < MAX_PEERS) id++;
      if (id >= MAX_PEERS || ev.data != PROTO) {
        std::string from = peerAddress(ev.peer);
        if (ev.data != PROTO) {
          connLog(strf("Turned away %s: a different version of the game (network protocol %u; this one speaks %u)", from.c_str(), (unsigned)ev.data, (unsigned)PROTO));
          enet_peer_disconnect(ev.peer, BYE_VERSION + PROTO);
        } else {
          connLog("Turned away " + from + ": the server is full");
          enet_peer_disconnect(ev.peer, BYE_FULL);
        }
        return;
      }
      Peer p;
      p.peer = ev.peer;
      p.id = (u8)id;
      p.address = peerAddress(ev.peer);
      if (st.tcp && p.address.rfind("127.0.0.1:", 0) == 0) {   // over the TCP relay: its real address
        std::string real = st.tcp->realAddress(ev.peer->address.port);
        if (!real.empty()) p.realAddress = real, p.address = real + " (TCP)";
      }
      p.name = "?";
      p.joinedAt = nowSeconds();
      steady(ev.peer);
      st.peers.push_back(p);
      connLog("A connection from " + p.address);
    } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
      Peer* p = peerOf(ev.peer);
      if (!p) return;
      bool dropped = ev.data == BYE_TIMEOUT;
      if (p->state > 0)
        connLog(strf("%s %s (after %.0f s, code %u)%s", p->name.c_str(), dropped ? "dropped: their game stopped answering or the line went" : "left",
                     nowSeconds() - p->joinedAt, (unsigned)ev.data, dropped && p->state == 2 ? ": kept 60 s for them to come back" : ""));
      Peer gone = *p;
      std::erase_if(st.peers, [&](const Peer& x) { return x.peer == ev.peer; });
      peerGone(gone, dropped && gone.state == 2);   // dropped (not left): kept a while to come back to
    }
    return;
  }
  // client
  if (ev.type == ENET_EVENT_TYPE_CONNECT) {
    if (st.join.host2) {
      connLog("The host answered over UDP");
      dropTcpTry();
    }
    st.join.heardAt = nowSeconds();
    steady(ev.peer);
    sayHello();
    KLOG("net: connected to %s, saying hello", st.address.c_str());
  } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
    u32 code = ev.data;
    std::string why = (code & 0xffff0000u) == BYE_VERSION
                          ? strf("The host is playing a different version of the game (network protocol %u; this one speaks %u). Update so you both have the same one.",
                                 code & 0xffffu, (unsigned)PROTO)
                      : code == BYE_FULL                 ? "The server is full. Try again in a while."
                      : st.cstate == 0                   ? noAnswerAdvice()
                      : st.cstate < 3 && code == BYE_TIMEOUT ? "The host stopped answering while sending the world"
                      : st.cstate < 3                    ? strf("The host closed the connection while sending the world (%s)", byeText(code))
                      : code == BYE_TIMEOUT              ? "Lost the connection to the host (it stopped answering, or the line dropped)"
                                                         : strf("The connection to the server ended (%s)", byeText(code));
    if (st.lastError.empty()) st.lastError = why;
    st.server = nullptr;
    leave(why);
  }
}

void poll(int waitMs) {
  State& st = S();
  if (!st.host) {
    if (waitMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
    return;
  }
  ENetEvent ev;
  int r = enet_host_service(st.host, &ev, (u32)std::max(0, waitMs));
  while (r > 0) {
    handle(ev);
    if (!st.host) return;   // (left while handling)
    r = enet_host_service(st.host, &ev, 0);
  }
}

// ---- the per-frame hook -----------------------------------------------------------------------------------------------
static double popcount32(u32 v) {
  double n = 0;
  for (; v; v &= v - 1) n++;
  return n;
}
static void sampleGraph(double now) {
  State& st = S();
  auto& g = st.graph;
  if (now < g.nextAt) return;
  g.nextAt = now + 0.1;
  int i = g.at++ % State::Graph::N;
  float rtt = 0, loss = 0, scope = 0;
  if (isServer()) {
    int n = 0;
    for (auto& p : st.peers)
      if (p.state == 2) rtt += p.rtt, loss += (float)p.loss, scope += (float)p.inScope, n++;
    if (n) rtt /= (float)n, loss /= (float)n, scope /= (float)n;
  } else {
    rtt = st.rtt;
    loss = st.lastSnap > 33 ? (float)(1.0 - popcount32(st.snapBits) / 32.0) : 0.f;
    scope = (float)replicatedCount();
  }
  float corr = 0, err = 0;
  predictGraph(corr, err);
  g.rtt[i] = rtt;
  g.up[i] = (float)(st.appOutRate / 1024.0);
  g.down[i] = (float)(st.appInRate / 1024.0);
  g.loss[i] = loss * 100.f;
  g.corr[i] = corr;
  g.err[i] = err;
  g.scope[i] = scope;
}

static void frame(double dt) {
  State& st = S();
  if (st.role == NetRole::Off) {
    if (st.lan) st.lan->poll();
    return;
  }
  Engine& en = engine();
  simPump();
  poll(0);
  if (st.role == NetRole::Off) return;
  double now = nowSeconds();
  if (st.role == NetRole::Host && !st.dedicated && !en.playing()) return leave("the host stopped playing");
  if (st.role == NetRole::Client) {
    JoinState& js = st.join;
    joinPoll(now);
    if (st.cstate == 0 && now - st.startedAt > js.opts.timeout) {   // patient: 15 s to reach the host
      st.lastError = noAnswerAdvice();
      KWARN("net: join failed: %s", st.lastError.c_str());
      return leave(st.lastError);
    }
    if (st.cstate >= 1 && st.cstate < 3 && (now - js.heardAt > js.opts.quiet || now - st.startedAt > js.opts.cap)) {   // the world stopped coming
      st.lastError = "The host stopped answering while sending the world";
      KWARN("net: join failed: %s", st.lastError.c_str());
      return leave(st.lastError);
    }
    if (st.cstate == 3 && !en.playing()) return leave("stopped playing");
  }
  if (isServer()) {
    for (auto& p : st.peers)   // the message of the day, a moment after they arrive
      if (p.motdAt > 0 && now >= p.motdAt) {
        p.motdAt = -1;
        if (!st.hostOpts.motd.empty()) {
          Writer w(S_CHAT);
          w.str("[Server]");
          w.str(st.hostOpts.motd);
          sendTo(p.peer, CH_EVENT, w);
        }
      }
    playerRecordsFrame(now);
    if (st.tcp)
      for (auto& l : st.tcp->takeLog()) connLog(l);
  }
  if (isServer()) {
    stressFrame();          // (net.stress test entities)
    historyRecord(now);     // lag compensation: where everything is now
  } else predictAfterUpdate(dt);   // our predicted players: drawn where predicted; their commands go out
  st.tickAcc += dt;
  st.fieldAcc += dt;
  double step = 1.0 / std::clamp(st.rate, 1.0, 120.0);
  if (st.tickAcc + 1e-6 >= step) {
    st.tickAcc = std::min(st.tickAcc - step, step);
    bool fieldsDue = st.fieldAcc + 1e-6 >= 1.0 / st.fieldRate;
    if (fieldsDue) st.fieldAcc = 0;
    if (isServer()) {
      serverTick(now, fieldsDue);
      updatePlayers(now);
      rebindFrame(now);
    } else clientTick(now, fieldsDue);
  }
  simPump();
  if (st.host) enet_host_flush(st.host);
  if (isServer() && st.lan && st.hostOpts.lan)   // (HostOptions.lan off: not announced)
    st.lan->announce({{"kosmos", 1}, {"name", st.sessionName}, {"host", st.name}, {"port", st.port}, {"players", (int)st.playerList.size()},
                      {"max", st.hostOpts.maxPlayers}, {"proto", PROTO}, {"version", KOSMOS_VERSION}, {"dedicated", st.dedicated},
                      {"password", !st.hostOpts.password.empty()}, {"motd", st.hostOpts.motd}});
  if (st.lan) st.lan->poll();
  if (st.upnp)
    for (auto& l : st.upnp->takeLog()) connLog(l);
  if (now - st.statAt >= 1.0 && st.host) {   // bandwidth, once a second (ENet's totals: payload + protocol headers)
    double span = st.statAt > 0 ? now - st.statAt : 1.0;
    st.upRate = st.host->totalSentData / span;
    st.downRate = st.host->totalReceivedData / span;
    st.host->totalSentData = st.host->totalReceivedData = 0;
    st.appOutRate = (double)(st.appOut - st.lastAppOut) / span;
    st.appInRate = (double)(st.appIn - st.lastAppIn) / span;
    st.lastAppOut = st.appOut, st.lastAppIn = st.appIn;
    for (auto& p : st.peers) {
      p.outRate = (double)(p.bytesOut - p.lastOut) / span;
      p.inRate = (double)(p.bytesIn - p.lastIn) / span;
      p.lastOut = p.bytesOut, p.lastIn = p.bytesIn;
      u64 got = p.snapsGot - p.lastGot, lost = p.snapsLost - p.lastLost;
      p.loss = got + lost ? (double)lost / (double)(got + lost) : 0.0;
      p.lastGot = p.snapsGot, p.lastLost = p.snapsLost;
    }
    st.statAt = now;
  }
  sampleGraph(now);
}

double serverTime() {
  State& st = S();
  if (st.role == NetRole::Client && st.serverClock.known) return nowSeconds() + st.serverClock.off;
  return nowSeconds();
}
void simulate(double lagMs, double jitterMs, double loss) {
  NetSim& sm = S().sim;
  sm.lag = std::clamp(lagMs, 0.0, 5000.0);
  sm.jitter = std::clamp(jitterMs, 0.0, 5000.0);
  sm.loss = std::clamp(loss, 0.0, 1.0);
  if (!sm.on()) {   // what waits goes now
    g_noSim = true;
    for (auto& pk : sm.q) {
      bool alive = S().role == NetRole::Host ? peerOf(pk.peer) != nullptr : pk.peer == S().server;
      if (!alive) continue;
      if (pk.in) dispatch(pk.peer, pk.data.data(), pk.data.size());
      else rawSend(pk.peer, pk.ch, pk.data.data(), pk.data.size());
    }
    sm.q.clear();
    g_noSim = false;
  }
  KLOG("net: simulating %.0f ms lag (round trip), %.0f ms jitter, %.1f%% loss", sm.lag, sm.jitter, sm.loss * 100.0);
}
void setVisibility(std::function<int(const Entity&, int)> fn) { S().visibility = std::move(fn); }

json status() {
  State& st = S();
  static const char* roles[] = {"off", "host", "client"};
  json j = {{"role", roles[(int)st.role]}, {"name", st.name}};
  if (!st.lastError.empty()) j["lastError"] = st.lastError;
  if (st.sim.on()) j["sim"] = {{"lagMs", st.sim.lag}, {"jitterMs", st.sim.jitter}, {"loss", st.sim.loss}, {"dropped", st.sim.dropped}};
  if (st.role == NetRole::Off) return j;
  j["session"] = st.sessionName;
  j["peer"] = st.me;
  j["dedicated"] = st.dedicated;
  j["port"] = st.port;
  j["snapshotHz"] = st.rate;
  j["tickHz"] = st.tickRate;
  j["movement"] = st.serverMove ? "server" : "client";
  j["upKBs"] = st.upRate / 1024.0;
  j["downKBs"] = st.downRate / 1024.0;
  j["appUpKBs"] = st.appOutRate / 1024.0;
  j["appDownKBs"] = st.appInRate / 1024.0;
  j["replicated"] = replicatedCount();
  j["interpDelayMs"] = meanDelay() * 1000.0;
  j["snapBytes"] = st.snapBytes;
  j["snapEntities"] = st.snapEnts;
  j["edits"] = {{"in", st.editsIn}, {"out", st.editsOut}, {"voxelOpsIn", st.voxelOpsIn}, {"voxelOpsOut", st.voxelOpsOut}};
  j["corrections"] = st.corrections;
  j["rejected"] = st.rejected;
  j["messages"] = {{"in", st.msgsIn}, {"out", st.msgsOut}};
  j["predict"] = predictStatus();
  json pl = json::array();
  for (auto& p : players()) pl.push_back({{"name", p.name}, {"peer", p.peer}, {"local", p.local}, {"entity", p.entity}, {"pingMs", p.ping}});
  j["players"] = pl;
  if (st.role == NetRole::Host) {
    j["bandwidthKBs"] = st.bandwidth / 1024.0;
    j["lanAnnounce"] = st.hostOpts.lan;
    j["serverTickMs"] = st.tickMs;
    j["serverTickMsMax"] = st.tickMsMax;
    j["scopeMs"] = st.scopeMs;
    j["entities"] = (int)sc().entities().size();
    json peers = json::array();
    for (auto& p : st.peers)
      peers.push_back({{"id", p.id}, {"name", p.name}, {"address", p.address}, {"state", p.state}, {"rttMs", p.rtt},
                       {"enetRttMs", p.peer->roundTripTime}, {"loss", p.loss}, {"outKBs", p.outRate / 1024.0}, {"inKBs", p.inRate / 1024.0},
                       {"bytesOut", p.bytesOut}, {"bytesIn", p.bytesIn}, {"scope", scopeStatus(p)}, {"ack", p.ack},
                       {"commands", {{"in", p.cmdsIn}, {"late", p.cmdsLate}, {"waited", p.cmdsDropped}}}, {"viewLagMs", (nowSeconds() - p.viewT) * 1000.0},
                       {"violations", p.violations}});
    j["peers"] = peers;
  } else {
    static const char* cs[] = {"connecting", "hello", "loading", "in the world"};
    j["state"] = cs[std::clamp(st.cstate, 0, 3)];
    j["server"] = st.address;
    j["rttMs"] = st.rtt;
    if (st.server) j["enetRttMs"] = st.server->roundTripTime;
    j["snapshotLoss"] = st.lastSnap > 33 ? 1.0 - popcount32(st.snapBits) / 32.0 : 0.0;
    j["lastSnapshot"] = st.lastSnap;
    j["decodeFails"] = st.decodeFails;
    j["idRange"] = {st.idBase, st.idEnd};
  }
  return j;
}

// ---- commands ---------------------------------------------------------------------------------------------------------
static json fail(const std::string& m) { return json{{"error", m}}; }

static void registerNetCommands() {
  registerCommand("net.host", "net.host [port] [noupnp] [notcp] [nolan] [password=..] [motd=..] [max=n]: host the scene (starts play; the router is "
                  "asked to forward the port unless noupnp; announced on the LAN unless nolan)", [](auto& a) {
    HostOptions o = S().hostOpts;
    o.port = a.size() > 1 && isdigit((unsigned char)a[1][0]) ? std::stoi(a[1]) : NET_DEFAULT_PORT;
    o.dedicated = engine().server;
    o.lan = true;   // (announced unless this call says nolan: not kept from the last session)
    for (size_t i = 1; i < a.size(); i++) {
      const std::string& w = a[i];
      if (w == "noupnp") o.upnp = false;
      else if (w == "upnp") o.upnp = true;
      else if (w == "notcp") o.tcp = false;
      else if (w == "nolan") o.lan = false;
      else if (w == "lan") o.lan = true;
      else if (w.rfind("password=", 0) == 0) o.password = w.substr(9);
      else if (w.rfind("motd=", 0) == 0) o.motd = w.substr(5);
      else if (w.rfind("max=", 0) == 0) o.maxPlayers = std::clamp(atoi(w.c_str() + 4), 1, MAX_PEERS - 1);
    }
    if (!host(o)) return fail(S().lastError);
    return status();
  });
  registerCommand("net.join", "net.join <address[:port]> [password=..] [tcponly] [testudplost] [tcpafter=s] [timeout=s]: join a game "
                  "(default port 25600); UDP first, TCP alongside after a moment", [](auto& a) {
    if (a.size() < 2) return fail("net.join <address[:port]> [options]");
    JoinOptions o;
    o.address = a[1];
    for (size_t i = 2; i < a.size(); i++) {
      const std::string& w = a[i];
      if (w == "tcponly") o.tcpOnly = true;
      else if (w == "testudplost") o.testUdpLost = true;
      else if (w.rfind("password=", 0) == 0) o.password = w.substr(9);
      else if (w.rfind("tcpafter=", 0) == 0) o.tcpAfter = atof(w.c_str() + 9);
      else if (w.rfind("timeout=", 0) == 0) o.timeout = atof(w.c_str() + 8);
    }
    if (!join(o)) return fail(S().lastError);
    return json{{"joining", S().address}};
  });
  registerCommand("net.progress", "the join in progress (stage, bytes, text) and the connection log", [](auto&) {
    JoinProgress p = joinProgress();
    return json{{"stage", p.stage}, {"done", p.done}, {"total", p.total}, {"fraction", p.fraction}, {"overTcp", p.overTcp}, {"text", p.text},
                {"log", routerLog()}};
  });
  registerCommand("net.firewall", "net.firewall [open|address]: is a firewall in the way (the exact command); open: open the port (asks for the password); address: find this home's internet address (asks api.ipify.org)", [](auto& a) {
    int port = S().role == NetRole::Host ? S().port : S().hostOpts.port;
    if (a.size() > 1 && a[1] == "open") {
      firewallOpen(port);
      return json("asked (see net.progress log)");
    }
    if (a.size() > 1 && a[1] == "address") {   // (an outside service: only when asked)
      findPublicAddress();
      return json("asked (the answer goes to the connection log: net.progress)");
    }
    return json{{"firewalld", firewalldRunning()}, {"command", firewallCommand(port)}, {"vpn", vpnOn()}, {"advice", vpnAdvice(port)},
                {"lan", localAddress()}, {"ipv6", internetAddress6()}};
  });
  registerCommand("net.leave", "leave the game (or stop hosting)", [](auto&) {
    leave();
    return json("left");
  });
  registerCommand("net.status", "role, players, ping, bandwidth, replication numbers", [](auto&) { return status(); });
  registerCommand("net.msgstats", "net.msgstats [reset]: messages and bytes per message type and per RPC name, both ways", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "reset") {
      S().typeIn.fill({}), S().typeOut.fill({}), S().rpcIn.clear(), S().rpcOut.clear();
      return json{{"ok", true}};
    }
    return msgStats();
  });
  registerCommand("net.lan", "games heard on the local network (listening starts on first use; they announce every 1.5 s)", [](auto&) {
    json r = json::array();
    for (auto& g : lanGames())
      r.push_back({{"address", strf("%s:%d", g.address.c_str(), g.port)}, {"name", g.name}, {"host", g.host}, {"players", g.players},
                   {"dedicated", g.dedicated}, {"version", g.version}});
    return r;
  });
  registerCommand("net.kick", "net.kick <peer id|name> [reason]", [](auto& a) {
    if (a.size() < 2) return fail("net.kick <peer|name> [reason]");
    std::string reason = "kicked by the host";
    if (a.size() > 2) {
      reason.clear();
      for (size_t i = 2; i < a.size(); i++) reason += (i > 2 ? " " : "") + a[i];
    }
    return kick(a[1], reason) ? json("kicked") : fail("no such player (or not hosting)");
  });
  registerCommand("net.name", "net.name [name]: your name in multiplayer", [](auto& a) {
    if (a.size() > 1) {
      S().name = a[1].substr(0, 32);
      settings()["playerName"] = S().name;
    }
    return json(S().name);
  });
  registerCommand("net.say", "net.say <text>: chat", [](auto& a) {
    std::string t;
    for (size_t i = 1; i < a.size(); i++) t += (i > 1 ? " " : "") + a[i];
    if (t.empty() || role() == NetRole::Off) return fail("net.say <text> (in a game)");
    if (isServer()) {
      Writer w(S_CHAT);
      w.str(S().name);
      w.str(t);
      broadcast(CH_EVENT, w);
      chatLine(S().name, t);
    } else {
      Writer w(C_CHAT);
      w.str(t);
      toServer(CH_EVENT, w);
    }
    return json("said");
  });
  registerCommand("net.set", "net.set <setting> <value>: rate (snapshot Hz), tick (command Hz), movement server|client, redundancy (commands "
                  "per packet), tolerance (mm of prediction error without a replay), bandwidth (KB/s per client), radius (interest m), hysteresis, fields (Hz), maxspeed (m/s, client movement), reach (m)",
                  [](auto& a) {
    State& st = S();
    if (a.size() < 3)
      return json{{"rate", st.rate}, {"tick", st.tickRate}, {"movement", st.serverMove ? "server" : "client"}, {"redundancy", st.redundancy},
                  {"tolerance", st.tolerance * 1000.0}, {"bandwidth", st.bandwidth / 1024.0}, {"radius", st.radius}, {"hysteresis", st.hysteresis}, {"fields", st.fieldRate},
                  {"maxspeed", st.maxSpeed}, {"reach", st.reach}};
    if (a[1] == "movement") {
      if (a[2] != "server" && a[2] != "client") return fail("net.set movement server|client");
      setServerMovement(a[2] == "server");
      if (isServer()) rpc(RPC_ALL, "net.config", {{"tick", st.tickRate}, {"movement", a[2]}});
      return json("ok");
    }
    double v = std::stod(a[2]);
    if (a[1] == "rate") st.rate = std::clamp(v, 1.0, 120.0);
    else if (a[1] == "tick") {
      st.tickRate = std::clamp(v, 10.0, 240.0);
      if (isServer()) rpc(RPC_ALL, "net.config", {{"tick", st.tickRate}, {"movement", st.serverMove ? "server" : "client"}});
    } else if (a[1] == "redundancy") st.redundancy = std::clamp((int)v, 1, 32);
    else if (a[1] == "tolerance") st.tolerance = std::clamp(v, 0.0, 1000.0) / 1000.0;
    else if (a[1] == "bandwidth") st.bandwidth = std::clamp(v, 1.0, 1e6) * 1024.0;
    else if (a[1] == "hysteresis") st.hysteresis = std::clamp(v, 1.0, 4.0);
    else if (a[1] == "fields") st.fieldRate = std::clamp(v, 0.5, 60.0);
    else if (a[1] == "radius") st.radius = v;
    else if (a[1] == "maxspeed") st.maxSpeed = v;
    else if (a[1] == "reach") st.reach = v;
    else return fail("unknown setting");
    return json("ok");
  });
  registerCommand("net.sim", "net.sim <lag ms> [jitter ms] [loss %]: a bad network on this machine (round-trip lag, both ways); net.sim 0 = off",
                  [](auto& a) {
    if (a.size() < 2) {
      NetSim& sm = S().sim;
      return json{{"lagMs", sm.lag}, {"jitterMs", sm.jitter}, {"loss", sm.loss}, {"dropped", sm.dropped}, {"delayed", sm.delayed}, {"waiting", sm.q.size()}};
    }
    simulate(std::stod(a[1]), a.size() > 2 ? std::stod(a[2]) : 0.0, a.size() > 3 ? std::stod(a[3]) / 100.0 : 0.0);
    return json("ok");
  });
  registerPredictCommands();
  registerPlayerCommands();
  registerLagCommands();
  registerRpcCommands();
  registerAdmin();
  registerBots();
  registerScopeCommands();
}

}  // namespace net

// ---- registration (Engine::init) --------------------------------------------------------------------------------------
void registerNetComponents() {
  ComponentType t{"NetObject", "Network", "Replicates this entity in multiplayer and says which machine simulates it.", {},
                  [] { return std::make_unique<NetObject>(); }};
  t.fields = {KFIELD(NetObject, owner, FieldType::Int, 0, net::MAX_PEERS - 1, "the machine that simulates it: 0 = the server"),
              KFIELD(NetObject, transform, FieldType::Bool, 0, 0, "stream its transform when it moves"),
              KFIELD(NetObject, fields, FieldType::Bool, 0, 0, "send its components' field changes"),
              KFIELD(NetObject, radius, FieldType::Float, -1, 5000, "interest radius (m): 0 = the session's, < 0 = always"),
              KFIELD(NetObject, priority, FieldType::Float, 0, 1, "how much clients care (0 = automatic: players and vehicles 0.75)"),
              KFIELD(NetObject, ownerOnly, FieldType::Bool, 0, 0, "only its owner (and the server) gets it")};
  registerComponentType(t);
  net::registerNetCommands();
  editorAddPanel("Network", net::drawPanel);
  saves::addHook("netPlayers", [] {   // the server's player records travel with the world's save
    net::savePlayerRecords();
    return net::playerRecords();
  }, [](const json& d, const std::string&) { net::setPlayerRecords(d); });
  Engine& en = engine();
  net::S().name = settings().value("playerName", std::string("Player"));
  for (size_t i = 1; i + 1 < en.args.size(); i++)
    if (en.args[i] == "--name") net::S().name = en.args[i + 1];
  en.addUpdateHook([](double dt) {
    static bool first = true;   // --host [port] / --join addr on the command line: start once the engine runs
    if (first) {
      first = false;
      auto& a = engine().args;
      for (size_t i = 1; i < a.size(); i++) {
        if (a[i] == "--join" && i + 1 < a.size()) net::join(a[i + 1]);
        if (a[i] == "--host" && !engine().server) net::host(i + 1 < a.size() && isdigit((unsigned char)a[i + 1][0]) ? std::stoi(a[i + 1]) : NET_DEFAULT_PORT);
      }
    }
    net::frame(dt);
  });
  en.addShutdownHook([] {
    // restarting (the engine was rebuilt) while a client: the session to come back to is this machine's own scene
    auto& st = net::S();
    if (engine().restartRequested && st.role == NetRole::Client && st.restore) {
      json j;
      std::string f = paths::userFile("session.json");
      if (loadJson(f, j)) {
        j["path"] = st.restoreScene.value("_path", "");
        j["scene"] = st.restoreScene;
        saveJson(f, j);
      }
    }
    if (st.upnp) st.upnp->stop(true);   // at exit only: wait for the router's forwards to be taken back
    net::leave("shutting down");
  });
}

}  // namespace kosmos
