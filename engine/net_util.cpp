// net_util.cpp: the network's building blocks. Compression, quantised transforms and edits on the wire, snapshot
// interpolation (NetInterp, ported from DokuQuest's sim/net_interp.cpp), LAN announcements (DokuQuest's net/lan) and
// router port mapping over UPnP (DokuQuest's net/portmap, miniupnpc), the machine's home-network address.
#include <enet/enet.h>
#include <miniupnpc.h>
#include <miniz.h>
#include <upnpcommands.h>
#include <upnperrors.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "net_internal.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace kosmos::net {

// ---- ENet start/stop (reference counted) ------------------------------------------------------------------------------
static std::mutex g_enetMu;
static int g_enetRefs = 0;
bool enetUp() {
  std::lock_guard lk(g_enetMu);
  if (g_enetRefs++ > 0) return true;
  if (enet_initialize() != 0) {
    g_enetRefs = 0;
    KERR("net: ENet could not start");
    return false;
  }
  return true;
}
void enetDown() {
  std::lock_guard lk(g_enetMu);
  if (g_enetRefs > 0 && --g_enetRefs == 0) enet_deinitialize();
}

// ---- compression ------------------------------------------------------------------------------------------------------
std::vector<u8> pack(const std::vector<u8>& raw) {
  mz_ulong n = mz_compressBound((mz_ulong)raw.size());
  std::vector<u8> out(4 + n);
  u32 size = (u32)raw.size();
  memcpy(out.data(), &size, 4);
  if (mz_compress2(out.data() + 4, &n, raw.data(), (mz_ulong)raw.size(), 6) != MZ_OK) return {};
  out.resize(4 + n);
  return out;
}
bool unpack(const std::vector<u8>& packed, std::vector<u8>& raw) {
  if (packed.size() < 4) return false;
  u32 size;
  memcpy(&size, packed.data(), 4);
  if (size > (256u << 20)) return false;
  raw.resize(size);
  mz_ulong n = size;
  return mz_uncompress(raw.data(), &n, packed.data() + 4, (mz_ulong)packed.size() - 4) == MZ_OK && n == size;
}
std::vector<u8> packJson(const json& j) { return pack(json::to_msgpack(j)); }
bool unpackJson(const std::vector<u8>& packed, json& j) {
  std::vector<u8> raw;
  if (!unpack(packed, raw)) return false;
  j = json::from_msgpack(raw, true, false);
  return !j.is_discarded();
}

// ---- transforms and edits on the wire ---------------------------------------------------------------------------------
QState quantize(u32 id, u32 parent, dvec3 p, dquat q) {
  QState s;
  s.id = id;
  s.parent = parent;
  if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) p = dvec3(0);   // (a body physics lost)
  for (int i = 0; i < 3; i++) s.p[i] = (i64)std::llround(std::clamp(p[i], -9e12, 9e12) * 1000.0);
  if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || glm::length(q) < 1e-9) q = dquat(1, 0, 0, 0);
  q = glm::normalize(q);
  if (q.w < 0) q = -q;   // one sign for one rotation (so an unchanged rotation is the same bytes)
  double c[4] = {q.w, q.x, q.y, q.z};
  for (int i = 0; i < 4; i++) s.q[i] = (i16)std::clamp(std::lround(c[i] * 32767.0), -32767L, 32767L);
  return s;
}
dquat qRot(const QState& s) {
  dquat q(s.q[0] / 32767.0, s.q[1] / 32767.0, s.q[2] / 32767.0, s.q[3] / 32767.0);
  double l = glm::length(q);
  return l > 1e-6 ? q / l : dquat(1, 0, 0, 0);
}
void writeState(Writer& w, const QState& s) {
  w.var(s.parent);
  for (int i = 0; i < 3; i++) w.svar(s.p[i]);
  for (int i = 0; i < 4; i++) w.svar(s.q[i]);
}
QState readState(Reader& r, u32 id) {
  QState s;
  s.id = id;
  s.parent = (u32)r.var();
  for (int i = 0; i < 3; i++) s.p[i] = r.svar();
  for (int i = 0; i < 4; i++) s.q[i] = (i16)r.svar();
  return s;
}

void writeEdit(Writer& w, const SdfEdit& e) {
  w.u8_((u8)e.kind);
  w.u8_((u8)e.shape);
  w.u8_(e.material);
  w.f32(e.radius);
  w.f32(e.strength);
  w.f64(e.center.x), w.f64(e.center.y), w.f64(e.center.z);
  w.f32(e.normal.x), w.f32(e.normal.y), w.f32(e.normal.z);
  w.var(e.author);
}
SdfEdit readEdit(Reader& r) {
  SdfEdit e;
  e.kind = (EditKind)r.u8_();
  e.shape = (BrushShape)r.u8_();
  e.material = r.u8_();
  e.radius = r.f32();
  e.strength = r.f32();
  e.center.x = r.f64(), e.center.y = r.f64(), e.center.z = r.f64();
  e.normal.x = r.f32(), e.normal.y = r.f32(), e.normal.z = r.f32();
  e.author = (u32)r.var();
  return e;
}
bool sameEdit(const SdfEdit& a, const SdfEdit& b) {
  return a.kind == b.kind && a.shape == b.shape && a.material == b.material && a.radius == b.radius && a.strength == b.strength &&
         a.center == b.center && a.normal == b.normal && a.author == b.author;
}

const char* msgName(u8 t) {
  switch (t) {
    case C_HELLO: return "HELLO";
    case C_STATE: return "STATE";
    case C_SPAWN: case S_SPAWN: return "SPAWN";
    case C_DESTROY: case S_DESTROY: return "DESTROY";
    case C_PATCH: case S_PATCH: return "PATCH";
    case C_TEDIT: case S_TEDIT: return "TEDIT";
    case C_VEDIT: case S_VEDIT: return "VEDIT";
    case C_CHAT: case S_CHAT: return "CHAT";
    case C_TSYNC: case S_TSYNC: return "TSYNC";
    case S_REFUSE: return "REFUSE";
    case S_WELCOME: return "WELCOME";
    case S_SCENE: return "SCENE";
    case S_SNAP: return "SNAP";
    case S_PLAYERS: return "PLAYERS";
    case S_KICK: return "KICK";
    case S_CORRECT: return "CORRECT";
    case C_CMDS: return "CMDS";
    case C_RPC: case S_RPC: return "RPC";
  }
  return "?";
}

}  // namespace kosmos::net

namespace kosmos {

// ---- snapshot interpolation ----------------------------------------------------------------------------------------
// With nothing heard, a replica goes on the way it was going at full speed for EXTRAPOLATE seconds, then slows (its
// speed halving every ~0.2 s): a gap of 0.6 s shows no stop, and a real stop is hardly overshot.
static constexpr double EXTRAPOLATE = 0.35, COAST = 0.3, COAST_MAX = 1.5;
static double coastTravel(double a) { return a <= EXTRAPOLATE ? a : EXTRAPOLATE + COAST * (1 - std::exp(-(a - EXTRAPOLATE) / COAST)); }
static double coastSpeed(double a) { return a <= EXTRAPOLATE ? 1 : std::exp(-(a - EXTRAPOLATE) / COAST); }

void NetInterp::reset() {
  hist.clear();
  lastRt = -1;
  viewAt = -1;
  corr = dvec3(0);
  vel = dvec3(0);
}

bool NetInterp::eval(double rt, dvec3& p, dquat& q, dvec3* v) const {
  size_t n = hist.size();
  if (n == 0) return false;
  if (v) *v = dvec3(0);
  const Sample& f = hist.front();
  if (n == 1 || rt <= f.t) {
    p = f.p, q = f.q;
    return true;
  }
  const Sample& b = hist.back();
  if (rt >= b.t) {   // past the newest: on the way it was going for a moment (a late or lost packet), then wait there
    size_t ai = n - 2;
    while (ai > 0 && b.t - hist[ai].t < 0.15) ai--;   // the way it was going over the last ~0.15 s (steadier)
    const Sample& a = hist[ai];
    p = b.p, q = b.q;
    double span = b.t - a.t, ahead = std::min(rt - b.t, COAST_MAX), go = coastTravel(ahead);
    bool stopped = glm::distance(hist[n - 2].p, b.p) < 1e-3;   // (a stop is said twice: no coasting past it)
    if (!stopped && span > 1e-3 && span < 0.6) {
      dvec3 vel_ = (b.p - a.p) / span;
      p = b.p + vel_ * go;
      if (v) *v = vel_ * coastSpeed(ahead);
    }
    return true;
  }
  size_t i = 1;
  while (i < n && hist[i].t <= rt) i++;
  const Sample& a = hist[i - 1];
  const Sample& c = hist[i];
  double span = std::max(1e-6, c.t - a.t), k = (rt - a.t) / span;
  p = glm::mix(a.p, c.p, k);
  q = glm::slerp(a.q, c.q, k);
  if (v) *v = (c.p - a.p) / span;
  return true;
}

void NetInterp::push(double t, double now, double senderOff, dvec3 p, dquat q) {
  if (std::isfinite(senderOff)) {
    offTarget = senderOff;
    if (!offKnown || std::fabs(senderOff - off) > 1.5) off = senderOff, offKnown = true;
  }
  if (!std::isfinite(t) || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
  if (!hist.empty()) {
    if (t < hist.back().t - 5 || t > hist.back().t + 30) reset();   // the sender's clock started over
    else {   // a teleport (respawn, a big correction): there at once, not slid across the map
      const Sample& nr = t >= hist.back().t ? hist.back() : hist.front();
      if (glm::distance(nr.p, p) > 8.0 + 12.0 * std::fabs(t - nr.t)) reset();
    }
  }
  if (!hist.empty()) {
    if (hist.size() >= 2 && t < hist.front().t) return;   // older than everything kept
    for (auto& s : hist)
      if (std::fabs(s.t - t) < 1e-4) return;              // heard twice
  }
  dvec3 before{0};
  dquat qb;
  bool haveBefore = lastRt >= 0 && eval(lastRt, before, qb);   // what is drawn now (a correction is eased, not jumped)
  bool newest = hist.empty() || t > hist.back().t;
  if (newest && !hist.empty()) {
    double g = t - hist.back().t;
    if (g < 0.5) gap += (std::clamp(g, 0.02, 0.5) - gap) * 0.1;
    // nothing heard for a while after it had stopped: it set off only now (not slowly all that time)
    size_t n = hist.size();
    bool stood = n >= 2 && glm::distance(hist[n - 1].p, hist[n - 2].p) < 1e-3;
    if (stood && g > std::max(0.35, 3 * gap)) {
      Sample h = hist.back();
      h.t = t - gap;
      hist.push_back(h);
    }
  }
  Sample s{t, p, q};
  hist.insert(std::upper_bound(hist.begin(), hist.end(), t, [](double v, const Sample& x) { return v < x.t; }), s);
  // how late it came beyond the quickest (the clock is set by the quickest): the delay has to cover this
  double age = std::max(0.0, now + offTarget - t), a = std::min(age, 0.6);
  if (ageMean < 0) ageMean = a;
  double err = a - ageMean;
  ageMean += err * 0.05;
  ageDev += (std::fabs(err) - ageDev) * 0.05;
  if (lastRt >= 0) {   // forget what is long drawn (keep two before the time drawn)
    size_t drop = 0;
    while (drop + 2 < hist.size() && hist[drop + 1].t < lastRt - 0.5) drop++;
    if (drop) hist.erase(hist.begin(), hist.begin() + drop);
  }
  if (hist.size() > 40) hist.erase(hist.begin(), hist.begin() + (hist.size() - 40));
  if (haveBefore) {
    dvec3 after;
    dquat qa;
    if (eval(lastRt, after, qa)) {
      corr += before - after;
      if (glm::length(corr) > 3.0) corr = dvec3(0);   // too far to ease: there at once
    }
  }
}

bool NetInterp::view(double now, dvec3& p, dquat& q) {
  if (hist.empty()) return false;
  bool first = viewAt < 0;
  double dt = first ? 0.0 : std::clamp(now - viewAt, 0.0, 0.25);
  viewAt = now;
  // late by up to about the mean and 2.5 spreads: ~1 in 50 comes too late and is bridged
  double want = std::clamp(gap + std::max(0.0, ageMean) + 2.5 * ageDev + 0.01, 0.05, 0.75);
  if (first) delay = want;
  else if (want > delay) delay = std::min(want, delay + dt * 0.3);   // played at 70% speed meanwhile: no jump
  else delay = std::max(want, delay - dt * 0.04);
  if (first || std::fabs(offTarget - off) > 1.5) off = offTarget;   // the sender's clock: eased, never a jump
  else off += std::clamp(offTarget - off, -0.1 * dt, 0.1 * dt);
  double rt = now + off - delay;
  if (lastRt >= 0 && rt < lastRt) rt = lastRt;   // never backwards
  eval(rt, p, q, &vel);
  corr *= std::exp(-dt / 0.2);                   // a correction blended in over ~0.2 s
  if (glm::length2(corr) < 1e-10) corr = dvec3(0);
  p += corr;
  lastRt = rt;
  return true;
}

}  // namespace kosmos

namespace kosmos::net {

// ---- LAN: a host says "a game is open here" every 1.5 s by UDP broadcast; a listener lists what it heard -------------
LanBeacon::~LanBeacon() {
  if (tx != -1) enet_socket_destroy((ENetSocket)tx), enetDown();
  if (rx != -1) enet_socket_destroy((ENetSocket)rx), enetDown();
}
bool LanBeacon::announce(const json& info) {
  if (tx == -1) {
    if (!enetUp()) return false;
    ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (s == ENET_SOCKET_NULL) {
      enetDown();
      return false;
    }
    enet_socket_set_option(s, ENET_SOCKOPT_BROADCAST, 1);
    enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
    tx = (intptr_t)s;
  }
  double now = nowSeconds();
  if (now < nextAnnounce) return true;
  nextAnnounce = now + 1.5;
  std::string msg = info.dump();
  ENetBuffer b;
  b.data = msg.data();
  b.dataLength = msg.size();
  for (const char* target : {"255.255.255.255", "127.0.0.1"}) {   // (the loopback copy: games on this machine)
    ENetAddress a;
    enet_address_set_host_ip(&a, target);
    a.port = NET_DISCOVERY_PORT;
    enet_socket_send((ENetSocket)tx, &a, &b, 1);
  }
  return true;
}
bool LanBeacon::listen() {
  if (rx != -1) return true;
  if (!enetUp()) return false;
  ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s == ENET_SOCKET_NULL) {
    enetDown();
    return false;
  }
  enet_socket_set_option(s, ENET_SOCKOPT_REUSEADDR, 1);
  enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
  ENetAddress a;
  a.host = ENET_HOST_ANY;
  a.port = NET_DISCOVERY_PORT;
  if (enet_socket_bind(s, &a) != 0) {
    enet_socket_destroy(s);
    enetDown();
    KWARN("net: LAN discovery port %d is taken; type an address instead", NET_DISCOVERY_PORT);
    return false;
  }
  rx = (intptr_t)s;
  return true;
}
void LanBeacon::poll() {
  if (rx == -1) return;
  char buf[2048];
  for (int n = 0; n < 64; n++) {
    ENetAddress from;
    ENetBuffer b;
    b.data = buf;
    b.dataLength = sizeof buf - 1;
    int got = enet_socket_receive((ENetSocket)rx, &from, &b, 1);
    if (got <= 0) break;
    json o = json::parse(std::string(buf, got), nullptr, false);
    if (!o.is_object() || o.value("kosmos", 0) != 1 || !o.value("port", 0)) continue;
    char ip[64] = "?";
    enet_address_get_host_ip(&from, ip, sizeof ip);
    LanGame g;
    g.address = ip;
    g.port = o.value("port", 0);
    g.name = o.value("name", "A game");
    g.host = o.value("host", "someone");
    g.version = o.value("version", "");
    g.players = o.value("players", 0);
    g.maxPlayers = o.value("max", 0);
    g.proto = o.value("proto", 0);
    g.dedicated = o.value("dedicated", false);
    g.seenAt = nowSeconds();
    bool merged = false;
    for (auto& f : found)
      if (f.port == g.port && (f.address == g.address || (f.name == g.name && f.host == g.host))) {
        std::string addr = f.address != "127.0.0.1" && g.address == "127.0.0.1" ? f.address : g.address;   // keep the LAN address
        f = g;
        f.address = addr;
        merged = true;
        break;
      }
    if (!merged) found.push_back(g);
  }
  double now = nowSeconds();
  std::erase_if(found, [&](const LanGame& g) { return now - g.seenAt > 5; });
}

std::string localAddress() {
  // a UDP "connect" sends nothing: it only picks the route, and the socket's own address is then this machine's
  if (!enetUp()) return "";
  std::string out;
  ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s != ENET_SOCKET_NULL) {
    ENetAddress a, me;
    enet_address_set_host_ip(&a, "8.8.8.8");
    a.port = 53;
    if (enet_socket_connect(s, &a) == 0 && enet_socket_get_address(s, &me) == 0) {
      char ip[64];
      enet_address_get_host_ip(&me, ip, sizeof ip);
      out = ip;
    }
    enet_socket_destroy(s);
  }
  enetDown();
  return out == "0.0.0.0" ? "" : out;
}

// ---- UPnP: ask the home router to forward the port (on a thread of its own; taken back when hosting stops) ----------
struct PortMapper::Shared {
  std::atomic<bool> running{true};
  std::mutex mu;
  std::vector<std::string> log;
};

static std::string gatewayIPv4() {
#ifndef _WIN32
  std::ifstream f("/proc/net/route");
  std::string line;
  std::getline(f, line);
  while (std::getline(f, line)) {
    std::istringstream is(line);
    std::string ifc, dest, gw;
    is >> ifc >> dest >> gw;
    if (dest == "00000000" && gw.size() == 8) {
      in_addr a{};
      a.s_addr = (u32)std::stoul(gw, nullptr, 16);
      char b[32];
      inet_ntop(AF_INET, &a, b, sizeof b);
      return b;
    }
  }
#endif
  std::string me = localAddress();   // most home networks: the router is .1
  size_t k = me.rfind('.');
  return k == std::string::npos ? std::string() : me.substr(0, k) + ".1";
}

// asked straight at the router: some Wi-Fi networks never deliver the search everyone hears, but the router answers
// one sent to it. Returns its description's URL ("" if no answer).
static std::string askGatewayDirect(const std::string& gw) {
#ifdef _WIN32
  (void)gw;
  return "";
#else
  if (gw.empty()) return "";
  int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) return "";
  timeval tv{2, 500000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(1900);
  inet_pton(AF_INET, gw.c_str(), &to.sin_addr);
  std::string out;
  for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2"}) {
    std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: ") + gw + ":1900\r\nST: " + st + "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\r\n";
    ::sendto(s, msg.data(), msg.size(), 0, (sockaddr*)&to, sizeof to);
    char buf[2048];
    int n = (int)::recvfrom(s, buf, sizeof buf - 1, 0, nullptr, nullptr);
    if (n <= 0) continue;
    buf[n] = 0;
    std::string r = buf, low = r;
    for (auto& c : low) c = (char)std::tolower((unsigned char)c);
    size_t at = low.find("\nlocation:");
    if (at == std::string::npos) continue;
    size_t b = at + 10;
    while (b < r.size() && (r[b] == ' ' || r[b] == ':')) b++;
    size_t e = r.find_first_of("\r\n", b);
    out = r.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (!out.empty()) break;
  }
  ::close(s);
  return out;
#endif
}

static void portMapRun(std::shared_ptr<PortMapper::Shared> S, int port) {
  auto say = [&](const std::string& l) {
    std::lock_guard lk(S->mu);
    S->log.push_back(l);
  };
  auto on = [&] { return S->running.load(); };
  int err = 0;
  UPNPUrls urls{};
  IGDdatas data{};
  char lan[64] = "", wan[64] = "";
  int igd = UPNP_NO_IGD;
  if (UPNPDev* devs = upnpDiscover(2000, nullptr, nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &err)) {
    igd = UPNP_GetValidIGD(devs, &urls, &data, lan, sizeof lan, wan, sizeof wan);
    freeUPNPDevlist(devs);
    if (igd == UPNP_UNKNOWN_DEVICE) FreeUPNPUrls(&urls), igd = UPNP_NO_IGD;   // another machine's UPnP, not a router
  }
  if (igd == UPNP_NO_IGD && on()) {
    std::string gw = gatewayIPv4(), url = askGatewayDirect(gw);
    if (!url.empty() && UPNP_GetIGDFromUrl(url.c_str(), &urls, &data, lan, sizeof lan) > 0) {
      igd = UPNP_CONNECTED_IGD;
      UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, wan);
    }
  }
  if (igd == UPNP_NO_IGD) {
    say("UPnP: no router that takes port requests was found; forward UDP port " + std::to_string(port) + " by hand for players outside");
    return;
  }
  if (igd == UPNP_PRIVATEIP_IGD)
    say(std::string("UPnP: the router's own internet address is private (") + wan + "): another router in front, or carrier-grade NAT");
  std::string ps = std::to_string(port);
  bool mapped = false;
  auto add = [&](bool quiet) {
    int r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), ps.c_str(), lan, "Kosmos", "UDP", nullptr, "3600");
    if (r == 725) r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), ps.c_str(), lan, "Kosmos", "UDP", nullptr, "0");
    mapped = mapped || r == UPNPCOMMAND_SUCCESS;
    if (!quiet) say(r == UPNPCOMMAND_SUCCESS ? "UPnP: the router forwards UDP " + ps + " to " + lan + " (internet address " + wan + ")"
                                             : std::string("UPnP: the router refused UDP ") + ps + ": " + strupnperror(r));
  };
  if (on()) add(false);
  double renew = nowSeconds() + 1800;
  while (on()) {   // kept while hosting: renewed every half hour
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (nowSeconds() > renew) add(true), renew = nowSeconds() + 1800;
  }
  if (mapped) UPNP_DeletePortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), "UDP", nullptr);
  FreeUPNPUrls(&urls);
}

void PortMapper::start(int port) {
  stop();
  sh = std::make_shared<Shared>();
  std::thread([s = sh, port] { portMapRun(s, port); }).detach();
}
void PortMapper::stop() {
  if (sh) sh->running = false;   // the thread takes the mapping back by itself (nobody waits for the router)
  sh.reset();
}
std::vector<std::string> PortMapper::takeLog() {
  if (!sh) return {};
  std::lock_guard lk(sh->mu);
  return std::exchange(sh->log, {});
}

}  // namespace kosmos::net
