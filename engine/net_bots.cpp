// net_bots.cpp: bot clients for load tests. `net.bots <n> <address[:port]> [seconds]` opens n connections from this
// machine, each a whole client as the server sees it: its own identity, the hello, the world download (counted, not
// loaded), a player entity of the built-in "Character" behaviour, then commands at the server's tick (walking about at
// random, turning, jumping now and then) with snapshot acks, so the server runs their movement, scoping, snapshots and
// budgets exactly as for real players. Nothing here touches this machine's own scene. `net.bots` shows them, `net.bots
// stop` closes them. Measure on the server with net.status / net.msgstats / profile while they run.
#include <enet/enet.h>

#include "net_internal.h"

namespace kosmos::net {

namespace {
struct Bot {
  int index = 0;
  ENetHost* host = nullptr;
  ENetPeer* peer = nullptr;
  std::string name, key;
  int state = 0;                        // 0 connecting, 1 said hello, 2 welcomed (world coming), 3 in the world (player sent), -1 gone
  u8 me = 0;
  u32 idBase = 0, entity = 0, planet = 0;
  bool hasPos = false;
  dvec3 pos{0};
  u64 worldTotal = 0, worldGot = 0;
  u32 lastSnap = 0, snapBits = 0, seq = 0;
  double tickAcc = 0, turnAt = 0, startedAt = 0, inAt = 0;
  vec2 move{0};
  double yaw = 0;
  u64 bytesIn = 0, bytesOut = 0, snaps = 0, msgs = 0;
  Rng rng{1};
  std::string why;
};
std::vector<std::unique_ptr<Bot>> g_bots;
double g_until = 0, g_tick = 60, g_pumpMs = 0;
bool g_hooked = false;

void send(Bot& b, int ch, const Writer& w) {
  ENetPacket* pk = enet_packet_create(w.b.data(), w.b.size(), ch == CH_MOVE ? 0 : ENET_PACKET_FLAG_RELIABLE);
  if (enet_peer_send(b.peer, (u8)ch, pk) < 0) enet_packet_destroy(pk);
  b.bytesOut += w.b.size();
}
void hello(Bot& b) {
  Writer w(C_HELLO);
  w.u16_(PROTO);
  w.u64_(schemaHash());
  w.str(KOSMOS_VERSION);
  w.str(b.name);
  w.str("");
  w.str(b.key);
  w.u8_(1);
  send(b, CH_EVENT, w);
  b.state = 1;
}
void spawnPlayer(Bot& b) {   // our player, as a real client's C_SPAWN carries it
  b.entity = b.idBase;
  dvec3 p = b.hasPos ? b.pos + dvec3(b.rng.range(-6, 6), 0.5, b.rng.range(-6, 6)) : dvec3(b.rng.range(-20, 20), 2, b.rng.range(-20, 20));
  json je = {{"id", b.entity}, {"name", b.name}, {"parent", b.planet}, {"pos", {p.x, p.y, p.z}}, {"rot", {1, 0, 0, 0}}, {"scale", {1, 1, 1}}, {"enabled", true},
             {"components", {{"Script", {{"behaviour", "Character"}, {"props", {{"local", 0}}}}}, {"NetObject", {{"owner", b.me}, {"transform", true}, {"fields", true}}}}}};
  Writer w(C_SPAWN);
  w.blob(packJson(je));
  send(b, CH_WORLD, w);
  b.state = 3;
  b.inAt = nowSeconds();
}
void commands(Bot& b, double now) {   // one packet of the newest commands (4, like a real client's redundancy)
  if (now > b.turnAt) {
    b.turnAt = now + b.rng.range(0.5, 3.0);
    b.move = b.rng.uniform() < 0.15 ? vec2(0) : vec2((float)b.rng.range(-1, 1), (float)b.rng.range(0.2, 1));
  }
  b.yaw += 0.6 / g_tick;
  dquat view = glm::angleAxis(b.yaw, dvec3(0, 1, 0));
  b.seq++;
  Writer w(C_CMDS);
  w.var(b.lastSnap);
  w.u32_(b.snapBits);
  w.f64(now);
  w.u16_(60);
  w.var(1);
  w.var(b.entity);
  int k = (int)std::min<u32>(4, b.seq);
  w.u8_((u8)k);
  w.var(b.seq - (u32)k + 1);
  w.f64(now - 0.1);
  for (int i = 0; i < k; i++) {
    w.u8_((u8)(i8)std::lround(b.move.x * 127));
    w.u8_((u8)(i8)std::lround(b.move.y * 127));
    double c[4] = {view.w, view.x, view.y, view.z};
    if (c[0] < 0)
      for (double& v : c) v = -v;
    for (double v : c) w.u16_((u16)(i16)std::lround(v * 32767.0));
    w.u16_(0);
    w.var(b.rng.uniform() < 0.01 ? 1u : 0u);   // (bit 0: the first command button, a jump now and then)
    w.svar(0);
  }
  send(b, CH_MOVE, w);
}
void onPacket(Bot& b, const u8* d, size_t n) {
  b.bytesIn += n;
  b.msgs++;
  if (!n) return;
  Reader r(d + 1, n - 1);
  switch (d[0]) {
    case S_REFUSE: b.why = "refused: " + r.str(); b.state = -1; break;
    case S_KICK: b.why = "kicked: " + r.str(); b.state = -1; break;
    case S_WELCOME:
      b.me = r.u8_();
      b.idBase = r.u32_();
      r.u32_(), r.u32_(), r.f64(), r.f32();
      b.planet = (u32)r.var();
      b.hasPos = r.u8_() != 0;
      b.pos.x = r.f64(), b.pos.y = r.f64(), b.pos.z = r.f64();
      r.str(), r.u8_();
      g_tick = std::clamp((double)r.f32(), 10.0, 240.0);
      b.state = 2;
      break;
    case S_SCENE: {
      b.worldTotal = r.var();
      r.var(), r.var();
      b.worldGot += r.blob().size();
      if (b.state == 2 && b.worldGot >= b.worldTotal) spawnPlayer(b);
      break;
    }
    case S_SNAP: {
      u32 seq = (u32)r.var();
      b.snaps++;
      if (seq > b.lastSnap) {
        u32 dd = seq - b.lastSnap;
        b.snapBits = dd >= 32 ? 0 : b.snapBits << dd;
        if (b.lastSnap && dd <= 32) b.snapBits |= 1u << (dd - 1);
        b.lastSnap = seq;
      } else if (b.lastSnap - seq <= 32 && seq < b.lastSnap) b.snapBits |= 1u << (b.lastSnap - seq - 1);
      break;
    }
    case S_REBIND: {
      u64 nonce = r.u64_();
      Writer w(C_REBIND);
      w.str(rebindProof(identityHash(b.key), nonce));
      send(b, CH_EVENT, w);
      break;
    }
    default: break;
  }
}
void pump(double dt) {
  double t0 = nowSeconds(), now = t0;
  bool any = false;
  for (auto& bp : g_bots) {
    Bot& b = *bp;
    if (!b.host || b.state < 0) continue;
    any = true;
    ENetEvent ev;
    while (b.host && enet_host_service(b.host, &ev, 0) > 0) {
      if (ev.type == ENET_EVENT_TYPE_CONNECT) {
        ev.peer->packetThrottleDeceleration = 0;
        hello(b);
      } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
        onPacket(b, ev.packet->data, ev.packet->dataLength);
        enet_packet_destroy(ev.packet);
      } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
        if (b.why.empty()) b.why = strf("disconnected (%s)", byeText(ev.data));
        b.state = -1;
      }
    }
    if (b.state == 0 && now - b.startedAt > 15) b.why = "no answer", b.state = -1;
    if (b.state == 3) {
      b.tickAcc += dt;
      int n = 0;
      while (b.tickAcc >= 1.0 / g_tick && n++ < 4) b.tickAcc -= 1.0 / g_tick, commands(b, now);
      if (n >= 4) b.tickAcc = 0;
    }
    if (b.host) enet_host_flush(b.host);
  }
  if (any && g_until > 0 && now > g_until) {
    KLOG("net: bot test time is up: closing %d bots", (int)g_bots.size());
    g_until = 0;
    for (auto& b : g_bots)
      if (b->peer && b->state >= 0) enet_peer_disconnect_now(b->peer, BYE_NORMAL);
    for (auto& b : g_bots)
      if (b->host) enet_host_destroy(b->host), b->host = nullptr, b->state = -1, b->why = "time up";
  }
  g_pumpMs = g_pumpMs * 0.95 + (nowSeconds() - t0) * 1000.0 * 0.05;
}
void stopAll() {
  for (auto& b : g_bots) {
    if (b->peer && b->state >= 0) enet_peer_disconnect_now(b->peer, BYE_NORMAL);
    if (b->host) enet_host_destroy(b->host);
  }
  g_bots.clear();
}
json botStatus() {
  json a = json::array();
  int in = 0, gone = 0;
  u64 bi = 0, bo = 0, snaps = 0;
  for (auto& b : g_bots) {
    in += b->state == 3, gone += b->state < 0;
    bi += b->bytesIn, bo += b->bytesOut, snaps += b->snaps;
    if (a.size() < 16)
      a.push_back({{"name", b->name}, {"state", b->state}, {"entity", b->entity}, {"worldBytes", b->worldGot}, {"snaps", b->snaps}, {"in", b->bytesIn},
                   {"out", b->bytesOut}, {"why", b->why}});
  }
  return json{{"bots", (int)g_bots.size()}, {"inWorld", in}, {"gone", gone}, {"bytesIn", bi}, {"bytesOut", bo}, {"snapshots", snaps},
              {"pumpMs", g_pumpMs}, {"tickHz", g_tick}, {"first", a}};
}
}  // namespace

void registerBots() {
  registerCommand("net.bots", "net.bots <n> <address[:port]> [seconds] | stop | (status): n bot clients join a server for a load test", [](auto& a) -> json {
    if (a.size() < 2) return botStatus();
    if (a[1] == "stop") {
      int n = (int)g_bots.size();
      stopAll();
      return json{{"stopped", n}};
    }
    if (a.size() < 3) return json{{"error", "net.bots <n> <address[:port]> [seconds]"}};
    int n = std::clamp(std::atoi(a[1].c_str()), 1, 250);
    std::string addr = a[2];
    int port = NET_DEFAULT_PORT;
    if (size_t c = addr.rfind(':'); c != std::string::npos) port = std::atoi(addr.c_str() + c + 1), addr = addr.substr(0, c);
    if (!enetUp()) return json{{"error", "ENet did not start"}};
    ENetAddress ad{};
    if (enet_address_set_host(&ad, addr.c_str()) != 0) return json{{"error", "cannot find " + addr}};
    ad.port = (u16)port;
    g_until = a.size() > 3 ? nowSeconds() + std::atof(a[3].c_str()) : 0;
    size_t first = g_bots.size();
    for (int i = 0; i < n; i++) {
      auto b = std::make_unique<Bot>();
      b->index = (int)(first + (size_t)i);
      b->name = strf("bot%d", b->index + 1);
      b->rng = Rng(hashCombine(hashString(b->name), (u64)(nowSeconds() * 1000)));
      for (int k = 0; k < 32; k++) b->key += strf("%02x", (unsigned)(b->rng.next() & 255));
      b->host = enet_host_create(nullptr, 1, CHANNELS, 0, 0);
      if (!b->host) {
        b->why = "no socket";
        b->state = -1;
      } else {
        b->host->mtu = 1200;
        b->peer = enet_host_connect(b->host, &ad, CHANNELS, PROTO);
        if (b->peer) enet_peer_timeout(b->peer, 0, 10000, 30000);
      }
      b->startedAt = nowSeconds();
      g_bots.push_back(std::move(b));
    }
    if (!g_hooked) {
      g_hooked = true;
      engine().addUpdateHook([](double dt) {
        if (!g_bots.empty()) pump(dt);
      });
    }
    return json{{"started", n}, {"to", strf("%s:%d", addr.c_str(), port)}, {"total", (int)g_bots.size()}};
  });
  engine().addShutdownHook([] { stopAll(); });
}

}  // namespace kosmos::net
