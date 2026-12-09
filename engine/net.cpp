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
//   TEDIT   (6) planet, local seq, SdfEdit (49 bytes)                                     WORLD
//   VEDIT   (7) grid, n x [x y z, material]                                               WORLD
//   CHAT (8) text   TSYNC (9) planet: "send me the whole edit log"
//  server -> client
//   REFUSE (32) reason · WELCOME (33) peer id, id range, first id, server time, tick rate, spawn planet and place,
//   session name · SCENE (34) Scene::save, msgpack+deflate · SNAP (35) seq, base seq, server time, scene time, time
//   scale, changed entities [id delta, flags, absolute state or deltas vs the base], removed ids — MOVE, every tick,
//   only entities within the interest radius of the client's players, never the client's own ·
//   SPAWN/DESTROY/PATCH (36-38) as above · TEDIT (39) planet, log index, author peer, author seq, SdfEdit: in the
//   server's log order, to everyone (the author takes it as confirmation) · VEDIT (40) · TSYNC (41) planet, whole log ·
//   PLAYERS (42) the player list · CHAT (43) · KICK (44) reason · CORRECT (45) id, state: "you are here"
// Authority: the server orders and applies everything. Clients own their Player entities (movement is
// client-authoritative, the server checks the speed and corrects); everything else the server simulates. Clients
// predict their own terrain edits and reorder them when the server's order differs (net_repl.cpp onEdit).
#include <enet/enet.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "net_internal.h"

namespace kosmos {

void NetObject::update(Scene&, double) {
  if (entity) net::entityFrame(*entity);
}

namespace net {

static State g_state;
State& S() { return g_state; }
static Scene& sc() { return engine().scene; }

// ---- transport --------------------------------------------------------------------------------------------------------
static u32 packetFlags(int ch, size_t size) {
  if (ch != CH_MOVE) return ENET_PACKET_FLAG_RELIABLE;
  return size > 1200 ? ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT : 0;   // (a big snapshot must not turn reliable)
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
void sendTo(ENetPeer* p, int ch, const Writer& w) {
  if (!p || w.b.empty()) return;
  ENetPacket* pk = enet_packet_create(w.b.data(), w.b.size(), packetFlags(ch, w.b.size()));
  if (enet_peer_send(p, (u8)ch, pk) < 0) enet_packet_destroy(pk);
  S().msgsOut++;
  if (Peer* pp = peerOf(p)) pp->bytesOut += w.b.size();
}
void toServer(int ch, const Writer& w) { sendTo(S().server, ch, w); }
void broadcast(int ch, const Writer& w, int exceptPeer) {
  ENetPacket* pk = nullptr;
  for (auto& p : S().peers)
    if (p.state == 2 && p.id != exceptPeer) {
      if (!pk) pk = enet_packet_create(w.b.data(), w.b.size(), packetFlags(ch, w.b.size()));
      enet_peer_send(p.peer, (u8)ch, pk);
      p.bytesOut += w.b.size();
      S().msgsOut++;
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
  enet_peer_timeout(p, 32, 4000, 10000);
}

// the component types and their fields, by name: peers must agree (field indices travel on the wire)
static u64 schemaHash() {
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
    if (!s || s->behaviour != "Player" || !n) continue;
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
  st.upnp.reset();
  st.lan.reset();
}

bool host(int port, bool upnp, bool dedicated) {
  State& st = S();
  if (st.role != NetRole::Off) leave("hosting anew");
  if (!enetUp()) return false;
  ENetAddress a;
  a.host = ENET_HOST_ANY;
  a.port = (u16)port;
  ENetHost* h = enet_host_create(&a, MAX_PEERS, CHANNELS, 0, 0);
  if (!h) {
    enetDown();
    st.lastError = strf("could not open UDP port %d (another game on it?)", port);
    KERR("net: %s", st.lastError.c_str());
    return false;
  }
  Engine& en = engine();
  if (!dedicated && !en.playing()) en.play();   // the host plays too
  resetSession();
  st.host = h;
  st.role = NetRole::Host;
  st.dedicated = dedicated;
  st.port = port;
  st.startedAt = nowSeconds();
  st.lastError.clear();
  if (!dedicated || st.sessionName.empty()) st.sessionName = dedicated ? sc().name : st.name + "'s game";   // (--name names a server)
  replStart();
  st.lan = std::make_unique<LanBeacon>();
  if (upnp) {
    st.upnp = std::make_unique<PortMapper>();
    st.upnp->start(port);
  }
  std::string lanAddr = localAddress();
  KLOG("net: hosting '%s' on UDP %d%s%s", st.sessionName.c_str(), port, lanAddr.empty() ? "" : ", LAN address ",
       lanAddr.empty() ? "" : strf("%s:%d", lanAddr.c_str(), port).c_str());
  return true;
}

static bool parseAddress(const std::string& text, std::string& hostName, int& port) {
  std::string s = text;
  while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
  while (!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
  if (auto i = s.find("://"); i != std::string::npos) s = s.substr(i + 3);
  if (s.empty() || s[0] == '[') return false;   // (ENet 1.3 speaks IPv4)
  port = NET_DEFAULT_PORT;
  auto c = s.rfind(':');
  if (c != std::string::npos) {
    port = atoi(s.c_str() + c + 1);
    s = s.substr(0, c);
  }
  hostName = s;
  return !hostName.empty() && port > 0 && port < 65536;
}

bool join(const std::string& address) {
  State& st = S();
  std::string hostName;
  int port;
  if (!parseAddress(address, hostName, port)) {
    st.lastError = "not an address: " + address;
    KERR("net: %s", st.lastError.c_str());
    return false;
  }
  if (st.role != NetRole::Off) leave("joining another game");
  if (!enetUp()) return false;
  ENetAddress a;
  if (enet_address_set_host(&a, hostName.c_str()) != 0) {
    enetDown();
    st.lastError = "unknown host " + hostName;
    KERR("net: %s", st.lastError.c_str());
    return false;
  }
  a.port = (u16)port;
  ENetHost* h = enet_host_create(nullptr, 1, CHANNELS, 0, 0);
  ENetPeer* p = h ? enet_host_connect(h, &a, CHANNELS, PROTO) : nullptr;
  if (!p) {
    if (h) enet_host_destroy(h);
    enetDown();
    st.lastError = "could not start a connection";
    return false;
  }
  resetSession();
  st.host = h;
  st.server = p;
  st.role = NetRole::Client;
  st.cstate = 0;
  st.address = strf("%s:%d", hostName.c_str(), port);
  st.startedAt = nowSeconds();
  st.lastError.clear();
  KLOG("net: joining %s ...", st.address.c_str());
  return true;
}

void leave(const std::string& why) {
  State& st = S();
  if (st.role == NetRole::Off) return;
  Engine& en = engine();
  bool client = st.role == NetRole::Client, inWorld = st.cstate == 3;
  if (st.role == NetRole::Host) {
    Writer w(S_KICK);
    w.str(why == "left" ? "the host closed the game" : why);
    for (auto& p : st.peers) {
      sendTo(p.peer, CH_EVENT, w);
      enet_peer_disconnect_later(p.peer, 0);
    }
    for (auto& p : std::vector<Peer>(st.peers)) peerGone(p);   // their players leave with them (we may play on alone)
  } else if (st.server) enet_peer_disconnect(st.server, 0);
  if (st.host) {   // a moment for the goodbyes to go out
    ENetEvent ev;
    double until = nowSeconds() + (st.peers.empty() && !client ? 0.0 : 0.3);
    while (nowSeconds() < until && enet_host_service(st.host, &ev, 10) >= 0)
      if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
    enet_host_destroy(st.host);
    enetDown();
  }
  replStop();
  resetSession();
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
      enet_peer_disconnect_later(p.peer, 4000);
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
static void onServerPacket(Peer& p, const u8* data, size_t size) {
  p.bytesIn += size;
  Reader r(data + 1, size - 1);
  u8 type = data[0];
  if (type == C_HELLO) {
    u16 proto = r.u16_();
    u64 schema = r.u64_();
    std::string version = r.str(), name = r.str();
    std::string why;
    if (!r.ok || proto != PROTO) why = strf("a different network protocol (%d, this server speaks %d)", proto, PROTO);
    else if (schema != schemaHash()) why = "a different build of the engine or game (component fields differ): " + version + " vs " KOSMOS_VERSION;
    if (!why.empty()) {
      Writer w(S_REFUSE);
      w.str(why);
      sendTo(p.peer, CH_EVENT, w);
      enet_peer_disconnect_later(p.peer, 4002);
      KWARN("net: refused %s: %s", p.address.c_str(), why.c_str());
      return;
    }
    p.name = uniqueName(name);
    p.state = 1;   // the world goes out on the next tick
    KLOG("net: %s joined from %s (peer %d)", p.name.c_str(), p.address.c_str(), p.id);
    return;
  }
  if (type == C_CHAT) {
    std::string text = r.str().substr(0, 400);
    if (!r.ok || text.empty()) return;
    Writer w(S_CHAT);
    w.str(p.name);
    w.str(text);
    broadcast(CH_EVENT, w);
    chatLine(p.name, text);
    return;
  }
  if (p.state == 2) onClientMessage(p, type, r);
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
      if (!r.ok) return;
      st.serverClock.heard(serverT, nowSeconds());
      st.cstate = 2;
      KLOG("net: welcome to '%s': we are peer %d, loading the world...", st.sessionName.c_str(), st.me);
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
    default:
      if (type == S_SNAP) st.snapBytes = st.snapBytes * 0.95 + (double)size * 0.05;
      onServerMessage(type, r);
  }
}

static void handle(ENetEvent& ev) {
  State& st = S();
  if (st.role == NetRole::Host) {
    if (ev.type == ENET_EVENT_TYPE_CONNECT) {
      int id = 1;
      while (peerById(id) && id < MAX_PEERS) id++;
      if (id >= MAX_PEERS || ev.data != PROTO) {
        enet_peer_disconnect(ev.peer, 4002);
        return;
      }
      Peer p;
      p.peer = ev.peer;
      p.id = (u8)id;
      p.address = peerAddress(ev.peer);
      p.name = "?";
      steady(ev.peer);
      st.peers.push_back(p);
    } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
      try {
        if (Peer* p = peerOf(ev.peer); p && ev.packet->dataLength > 0) onServerPacket(*p, ev.packet->data, ev.packet->dataLength);
      } catch (std::exception& e) {   // (a malformed message is dropped, never the game)
        KWARN("net: bad %s from %s: %s", msgName(ev.packet->data[0]), peerAddress(ev.peer).c_str(), e.what());
      }
      st.msgsIn++;
      enet_packet_destroy(ev.packet);
    } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
      Peer* p = peerOf(ev.peer);
      if (!p) return;
      if (p->state > 0) KLOG("net: %s left", p->name.c_str());
      Peer gone = *p;
      std::erase_if(st.peers, [&](const Peer& x) { return x.peer == ev.peer; });
      peerGone(gone);
    }
    return;
  }
  // client
  if (ev.type == ENET_EVENT_TYPE_CONNECT) {
    steady(ev.peer);
    Writer w(C_HELLO);
    w.u16_(PROTO);
    w.u64_(schemaHash());
    w.str(KOSMOS_VERSION);
    w.str(st.name);
    toServer(CH_EVENT, w);
    st.cstate = 1;
    KLOG("net: connected to %s, saying hello", st.address.c_str());
  } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
    try {
      if (ev.packet->dataLength > 0) onClientPacket(ev.packet->data, ev.packet->dataLength);
    } catch (std::exception& e) {
      KWARN("net: bad %s from the server: %s", msgName(ev.packet->data[0]), e.what());
    }
    st.msgsIn++;
    if (ev.packet) enet_packet_destroy(ev.packet);
  } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
    std::string why = st.cstate == 0 ? "could not reach " + st.address : "the connection to the server was lost";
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
static void frame(double dt) {
  State& st = S();
  if (st.role == NetRole::Off) {
    if (st.lan) st.lan->poll();
    return;
  }
  Engine& en = engine();
  poll(0);
  if (st.role == NetRole::Off) return;
  double now = nowSeconds();
  if (st.role == NetRole::Host && !st.dedicated && !en.playing()) return leave("the host stopped playing");
  if (st.role == NetRole::Client) {
    if (st.cstate < 2 && now - st.startedAt > 8) {
      st.lastError = "no answer from " + st.address;
      return leave(st.lastError);
    }
    if (st.cstate == 3 && !en.playing()) return leave("stopped playing");
  }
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
    } else clientTick(now, fieldsDue);
    if (st.host) enet_host_flush(st.host);
  }
  if (isServer() && st.lan)
    st.lan->announce({{"kosmos", 1}, {"name", st.sessionName}, {"host", st.name}, {"port", st.port}, {"players", (int)st.playerList.size()},
                      {"max", MAX_PEERS - 1}, {"proto", PROTO}, {"version", KOSMOS_VERSION}, {"dedicated", st.dedicated}});
  if (st.lan) st.lan->poll();
  if (st.upnp)
    for (auto& l : st.upnp->takeLog()) KLOG("net: %s", l.c_str());
  if (now - st.statAt >= 1.0 && st.host) {   // bandwidth, once a second (ENet's totals: payload + protocol headers)
    double span = st.statAt > 0 ? now - st.statAt : 1.0;
    st.upRate = st.host->totalSentData / span;
    st.downRate = st.host->totalReceivedData / span;
    st.host->totalSentData = st.host->totalReceivedData = 0;
    st.statAt = now;
  }
}

json status() {
  State& st = S();
  static const char* roles[] = {"off", "host", "client"};
  json j = {{"role", roles[(int)st.role]}, {"name", st.name}};
  if (!st.lastError.empty()) j["lastError"] = st.lastError;
  if (st.role == NetRole::Off) return j;
  j["session"] = st.sessionName;
  j["peer"] = st.me;
  j["dedicated"] = st.dedicated;
  j["port"] = st.port;
  j["tickHz"] = st.rate;
  j["upKBs"] = st.upRate / 1024.0;
  j["downKBs"] = st.downRate / 1024.0;
  j["replicated"] = replicatedCount();
  j["interpDelayMs"] = meanDelay() * 1000.0;
  j["snapBytes"] = st.snapBytes;
  j["snapEntities"] = st.snapEnts;
  j["edits"] = {{"in", st.editsIn}, {"out", st.editsOut}};
  j["corrections"] = st.corrections;
  j["rejected"] = st.rejected;
  j["messages"] = {{"in", st.msgsIn}, {"out", st.msgsOut}};
  json pl = json::array();
  for (auto& p : players()) pl.push_back({{"name", p.name}, {"peer", p.peer}, {"local", p.local}, {"entity", p.entity}, {"pingMs", p.ping}});
  j["players"] = pl;
  if (st.role == NetRole::Host) {
    json peers = json::array();
    for (auto& p : st.peers)
      peers.push_back({{"id", p.id}, {"name", p.name}, {"address", p.address}, {"state", p.state}, {"rttMs", p.peer->roundTripTime},
                       {"loss", p.peer->packetLoss / (double)ENET_PEER_PACKET_LOSS_SCALE}, {"bytesOut", p.bytesOut}, {"bytesIn", p.bytesIn},
                       {"ack", p.ack}, {"violations", p.violations}});
    j["peers"] = peers;
  } else {
    static const char* cs[] = {"connecting", "hello", "loading", "in the world"};
    j["state"] = cs[std::clamp(st.cstate, 0, 3)];
    j["server"] = st.address;
    if (st.server) j["rttMs"] = st.server->roundTripTime, j["loss"] = st.server->packetLoss / (double)ENET_PEER_PACKET_LOSS_SCALE;
    j["lastSnapshot"] = st.lastSnap;
    j["idRange"] = {st.idBase, st.idEnd};
  }
  return j;
}

// ---- commands ---------------------------------------------------------------------------------------------------------
static json fail(const std::string& m) { return json{{"error", m}}; }

static void registerNetCommands() {
  registerCommand("net.host", "net.host [port] [upnp]: host the scene (starts play; others join with net.join)", [](auto& a) {
    int port = a.size() > 1 && isdigit((unsigned char)a[1][0]) ? std::stoi(a[1]) : NET_DEFAULT_PORT;
    bool upnp = std::find(a.begin(), a.end(), "upnp") != a.end();
    if (!host(port, upnp, engine().server)) return fail(S().lastError);
    return status();
  });
  registerCommand("net.join", "net.join <address[:port]>: join a game (default port 25600)", [](auto& a) {
    if (a.size() < 2) return fail("net.join <address[:port]>");
    if (!join(a[1])) return fail(S().lastError);
    return json{{"joining", S().address}};
  });
  registerCommand("net.leave", "leave the game (or stop hosting)", [](auto&) {
    leave();
    return json("left");
  });
  registerCommand("net.status", "role, players, ping, bandwidth, replication numbers", [](auto&) { return status(); });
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
  registerCommand("net.set", "net.set rate|fields|radius|maxspeed|reach <value>: tick Hz, field Hz, interest m, max m/s (0 off), edit reach m", [](auto& a) {
    State& st = S();
    if (a.size() < 3) return json{{"rate", st.rate}, {"fields", st.fieldRate}, {"radius", st.radius}, {"maxspeed", st.maxSpeed}, {"reach", st.reach}};
    double v = std::stod(a[2]);
    if (a[1] == "rate") st.rate = std::clamp(v, 1.0, 120.0);
    else if (a[1] == "fields") st.fieldRate = std::clamp(v, 0.5, 60.0);
    else if (a[1] == "radius") st.radius = v;
    else if (a[1] == "maxspeed") st.maxSpeed = v;
    else if (a[1] == "reach") st.reach = v;
    else return fail("unknown setting");
    return json("ok");
  });
}

// ---- the Network panel ------------------------------------------------------------------------------------------------
static void panel() {
  State& st = S();
  static int port = NET_DEFAULT_PORT;
  static bool upnp = false;
  static std::string addr = "127.0.0.1";
  static std::string lanAddr;
  static double lanAddrAt = -100;
  ImGui::SetNextItemWidth(180);
  if (ImGui::InputText("Your name", &st.name)) settings()["playerName"] = st.name;
  if (!st.lastError.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", st.lastError.c_str());
  if (st.role == NetRole::Off) {
    ImGui::SeparatorText("Host");
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("UDP port", &port);
    ImGui::SameLine();
    ImGui::Checkbox("Ask the router (UPnP)", &upnp);
    if (ImGui::Button("Host this scene", ImVec2(-1, 0))) host(port, upnp, false);
    ImGui::SeparatorText("Join");
    ImGui::SetNextItemWidth(-80);
    ImGui::InputText("##addr", &addr);
    ImGui::SameLine();
    if (ImGui::Button("Join", ImVec2(-1, 0))) join(addr);
    ImGui::SeparatorText("On this network");
    auto games = lanGames();
    if (games.empty()) ImGui::TextDisabled("(listening for games...)");
    for (auto& g : games) {
      ImGui::PushID((g.address + std::to_string(g.port)).c_str());
      if (ImGui::SmallButton("Join")) join(strf("%s:%d", g.address.c_str(), g.port));
      ImGui::SameLine();
      ImGui::Text("%s  (%s, %d players%s)  %s:%d", g.name.c_str(), g.host.c_str(), g.players, g.dedicated ? ", server" : "", g.address.c_str(), g.port);
      ImGui::PopID();
    }
    return;
  }
  if (st.role == NetRole::Host) {
    if (nowSeconds() - lanAddrAt > 10) lanAddr = localAddress(), lanAddrAt = nowSeconds();
    ImGui::Text("Hosting '%s' on UDP %d", st.sessionName.c_str(), st.port);
    if (!lanAddr.empty()) ImGui::TextDisabled("others on this network join %s:%d", lanAddr.c_str(), st.port);
  } else {
    static const char* cs[] = {"connecting to", "saying hello to", "loading the world from", "playing on"};
    ImGui::Text("%s %s  (peer %d)", cs[std::clamp(st.cstate, 0, 3)], st.address.c_str(), st.me);
    if (st.server) ImGui::Text("ping %u ms, loss %.1f%%", st.server->roundTripTime, 100.0 * st.server->packetLoss / (double)ENET_PEER_PACKET_LOSS_SCALE);
  }
  if (ImGui::Button(isServer() ? "Stop hosting" : "Leave", ImVec2(-1, 0))) {
    leave();
    return;
  }
  ImGui::SeparatorText("Players");
  if (ImGui::BeginTable("players", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    for (auto& p : players()) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(p.name.c_str());
      ImGui::TableNextColumn();
      ImGui::Text(p.peer ? "peer %d" : "server", p.peer);
      ImGui::TableNextColumn();
      ImGui::Text("%.0f ms", p.ping);
      ImGui::TableNextColumn();
      if (isServer() && p.peer && p.local == 0) {
        ImGui::PushID(p.peer);
        if (ImGui::SmallButton("Kick")) kick(std::to_string(p.peer));
        ImGui::PopID();
      }
    }
    ImGui::EndTable();
  }
  ImGui::SeparatorText("Traffic");
  ImGui::Text("up %.1f KB/s   down %.1f KB/s   tick %.0f Hz", st.upRate / 1024.0, st.downRate / 1024.0, st.rate);
  ImGui::Text("replicated entities %d   snapshot ~%.0f B, %.1f changed", replicatedCount(), st.snapBytes, st.snapEnts);
  ImGui::Text("interpolation delay %.0f ms   edits in %llu / out %llu", meanDelay() * 1000.0, (unsigned long long)st.editsIn, (unsigned long long)st.editsOut);
  if (st.corrections || st.rejected) ImGui::Text("corrections %llu   rejected %llu", (unsigned long long)st.corrections, (unsigned long long)st.rejected);
  if (!st.chat.empty()) {
    ImGui::SeparatorText("Chat");
    for (size_t i = st.chat.size() > 8 ? st.chat.size() - 8 : 0; i < st.chat.size(); i++) ImGui::TextWrapped("%s", st.chat[i].c_str());
  }
  static std::string say;
  ImGui::SetNextItemWidth(-1);
  if (ImGui::InputText("##say", &say, ImGuiInputTextFlags_EnterReturnsTrue) && !say.empty()) {
    runCommand("net.say " + say);
    say.clear();
  }
}

}  // namespace net

// ---- registration (Engine::init) --------------------------------------------------------------------------------------
void registerNetComponents() {
  ComponentType t{"NetObject", "Network", "Replicates this entity in multiplayer and says which machine simulates it.", {},
                  [] { return std::make_unique<NetObject>(); }};
  t.fields = {KFIELD(NetObject, owner, FieldType::Int, 0, net::MAX_PEERS - 1, "the machine that simulates it: 0 = the server"),
              KFIELD(NetObject, transform, FieldType::Bool, 0, 0, "stream its transform when it moves"),
              KFIELD(NetObject, fields, FieldType::Bool, 0, 0, "send its components' field changes"),
              KFIELD(NetObject, radius, FieldType::Float, -1, 5000, "interest radius (m): 0 = the session's, < 0 = always")};
  registerComponentType(t);
  net::registerNetCommands();
  editorAddPanel("Network", net::panel);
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
    net::leave("shutting down");
  });
}

}  // namespace kosmos
