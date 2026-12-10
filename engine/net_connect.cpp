// net_connect.cpp: getting players connected through real home networks. Ported from DokuQuest (the owner's own game,
// ../DokuQuest-Smooth/src/net: portmap.cpp, tcp_relay.cpp, lan.cpp, client.cpp, server_host.cpp; launcher/server_dash.cpp)
// and adapted to Kosmos:
//  - the router (UPnP IGD, miniupnpc): forwards TCP and UDP on the game port, asks the router directly when the
//    search goes unanswered, retries with a permanent lease (error 725), opens IPv6 firewall pinholes for this
//    computer's IPv6 address, renews every half hour, takes everything back when hosting stops, and explains CGNAT /
//    double NAT in plain words. On by default when hosting.
//  - the TCP relay: the host also listens for TCP on its own port (one dual-stack IPv6 socket); each TCP connection
//    gets a loopback UDP socket that talks to the ENet server, so the server sees an ordinary player (its real address
//    is kept). A joining client that hears nothing over UDP after a moment tries TCP alongside and keeps whichever
//    answers first (UDP when both do). Packets travel as [2-byte length][packet].
//  - network adapters: which one is the home network, and whether a VPN is on (with advice); the IPv6 address.
//  - "Heard from X" (the first packet from each new address): separates "never reaches us" from "our answers don't
//    get back". While connecting, an answer from the host's other address (NAT hairpin) or port is accepted.
//  - firewalls: firewalld on Linux (the exact command, or run it through pkexec: the system asks for the password);
//    Windows Firewall through one UAC prompt (netsh), compiled on Windows only.
//  - identity: a random key per install (user()/identity.key), so a player's record and session belong to them.
//  - forwards a crashed or killed game left on the router are taken back by the next game (a ledger per process).
//  - NAT rebinding: a player whose packets start coming from another address keeps its session once it proves who it is.
#ifdef _WIN32
#define FD_SETSIZE 256   // (Windows' default 64 would cap the relay at ~31 TCP players; before the socket headers)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <shellapi.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <signal.h>
#include <unistd.h>
#include <cerrno>
#endif
#include <enet/enet.h>
#include <enet/time.h>
#include <miniupnpc.h>
#include <upnpcommands.h>
#include <upnperrors.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <random>
#include <sstream>

#include "net_internal.h"

namespace kosmos::net {

// ---- network adapters, VPNs, addresses (DokuQuest lan.cpp) ------------------------------------------------------------
namespace {
struct Adapter {
  std::string name, ip;
  bool vpn = false, other = false, gateway = false;
};
std::string lowerOf(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool hasAny(const std::string& s, std::initializer_list<const char*> keys) {
  for (auto k : keys)
    if (s.find(k) != std::string::npos) return true;
  return false;
}
bool startsAny(const std::string& s, std::initializer_list<const char*> keys) {
  for (auto k : keys)
    if (s.rfind(k, 0) == 0) return true;
  return false;
}
// privacy VPNs (they hide you from the internet) vs adapters that are neither home network nor VPN (mesh VPNs, VMs)
bool vpnName(const std::string& n) {
  std::string l = lowerOf(n);
  return hasAny(l, {"nord", "proton", "mullvad", "wintun", "wireguard", "openvpn", "tap-windows", "expressvpn", "surfshark", "cyberghost", "windscribe",
                    "private internet", "pia "}) ||
         startsAny(l, {"tun", "tap", "wg", "ppp", "ipsec", "pvpn", "utun"});
}
bool otherName(const std::string& n) {
  std::string l = lowerOf(n);
  return l == "lo" || hasAny(l, {"tailscale", "zerotier", "hamachi", "radmin", "hyper-v", "virtualbox", "vmware", "loopback", "vethernet", "bluetooth", "docker"}) ||
         startsAny(l, {"zt", "docker", "br-", "virbr", "veth", "vmnet", "vboxnet", "lxc", "lxd"});
}
std::vector<Adapter> adapters() {
  std::vector<Adapter> out;
#ifdef _WIN32
  ULONG len = 16 * 1024;
  std::vector<unsigned char> buf(len);
  ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
  ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &len);
  if (r == ERROR_BUFFER_OVERFLOW) buf.resize(len), r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &len);
  if (r != NO_ERROR) return out;
  for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    char fn[256] = {0}, ds[256] = {0};
    WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, fn, sizeof fn, nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, ds, sizeof ds, nullptr, nullptr);
    std::string both = std::string(fn) + " / " + ds;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
      char ip[64] = {0};
      inet_ntop(AF_INET, &((sockaddr_in*)u->Address.lpSockaddr)->sin_addr, ip, sizeof ip);
      Adapter ad;
      ad.name = std::string(fn).empty() ? ds : fn;
      ad.ip = ip;
      ad.other = otherName(both);
      ad.vpn = !ad.other && (vpnName(both) || a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_PROP_VIRTUAL);
      ad.gateway = a->FirstGatewayAddress != nullptr;
      out.push_back(ad);
    }
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (ifaddrs* i = list; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
    char ip[64] = {0};
    inet_ntop(AF_INET, &((sockaddr_in*)i->ifa_addr)->sin_addr, ip, sizeof ip);
    Adapter ad;
    ad.name = i->ifa_name;
    ad.ip = ip;
    ad.other = otherName(ad.name);
    ad.vpn = !ad.other && (vpnName(ad.name) || (i->ifa_flags & IFF_POINTOPOINT));
    ad.gateway = true;
    out.push_back(ad);
  }
  freeifaddrs(list);
#endif
  return out;
}
std::vector<Adapter> cachedAdapters() {   // (screens ask every frame)
  static std::mutex mu;
  static double at = -100;
  static std::vector<Adapter> list;
  std::lock_guard lk(mu);
  if (nowSeconds() - at > 5) list = adapters(), at = nowSeconds();
  return list;
}
}  // namespace

bool privateAddress(const std::string& ip) {
  unsigned a = 0, b = 0;
  if (std::sscanf(ip.c_str(), "%u.%u", &a, &b) != 2) return false;
  return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}
std::string vpnOn() {
  for (auto& a : cachedAdapters())
    if (a.vpn) {
      std::string l = lowerOf(a.name);
      return l.find("nord") != std::string::npos ? "NordVPN" : l.find("proton") != std::string::npos ? "Proton VPN" : l.find("mullvad") != std::string::npos ? "Mullvad" : a.name;
    }
  return "";
}
std::string vpnAdvice(int port) {
  std::string v = vpnOn();
  if (v.empty()) return "";
  std::string p = std::to_string(port);
  return "A VPN is on (" + v + "): friends on the internet can't reach this computer through it, and the internet address it shows is the VPN's, "
         "not your home's. Turn it off while you play together, or let the game's port skip it" +
         (v == "NordVPN" ? " (NordVPN on Linux: nordvpn allowlist add port " + p + " protocol UDP and nordvpn allowlist add port " + p +
                               " protocol TCP; on Windows: Split tunneling, turn the VPN off for Kosmos)"
                         : " (split tunnelling, or allow incoming on UDP and TCP port " + p + ")") +
         ".";
}
std::string localAddress() {
  {   // the home network: a private address on an adapter that isn't a VPN, a VM or a mesh network
    std::string best;
    int bestScore = -1;
    for (auto& a : cachedAdapters()) {
      if (a.vpn || a.other || !privateAddress(a.ip)) continue;
      int sc = (a.gateway ? 2 : 0) + (a.ip.rfind("192.168.", 0) == 0 ? 1 : 0);
      if (sc > bestScore) bestScore = sc, best = a.ip;
    }
    if (!best.empty() && !vpnOn().empty()) return best;   // (with a VPN on, the route below would give the VPN's address)
  }
  if (!enetUp()) return "";
  std::string out;
  ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s != ENET_SOCKET_NULL) {
    ENetAddress a, me;
    enet_address_set_host_ip(&a, "8.8.8.8");
    a.port = 53;   // a UDP "connect" sends nothing: it only picks the route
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
// this computer's public IPv6 address, if it has one (2000::/3): the route toward a public IPv6 address picks it
std::string internetAddress6() {
  if (!enetUp()) return "";
  std::string out;
#ifdef _WIN32
  SOCKET s = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
  bool ok = s != INVALID_SOCKET;
#else
  int s = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
  bool ok = s >= 0;
#endif
  if (ok) {
    sockaddr_in6 to{};
    to.sin6_family = AF_INET6;
    to.sin6_port = htons(53);
    inet_pton(AF_INET6, "2001:4860:4860::8888", &to.sin6_addr);
    sockaddr_in6 me{};
    socklen_t ml = sizeof me;
    if (::connect(s, (sockaddr*)&to, sizeof to) == 0 && ::getsockname(s, (sockaddr*)&me, &ml) == 0 && (me.sin6_addr.s6_addr[0] & 0xE0) == 0x20) {
      char b[INET6_ADDRSTRLEN] = "";
      inet_ntop(AF_INET6, &me.sin6_addr, b, sizeof b);
      out = b;
    }
#ifdef _WIN32
    closesocket(s);
#else
    ::close(s);
#endif
  }
  enetDown();
  return out;
}

// ---- the router: UPnP (DokuQuest portmap.cpp) ----------------------------------------------------------------------
struct PortMapper::Shared {
  std::atomic<bool> running{true}, done{false};
  std::mutex mu;
  std::vector<std::string> log;
};
static std::string gatewayIPv4() {
#ifdef _WIN32
  MIB_IPFORWARDROW r{};
  DWORD dst = 0;
  inet_pton(AF_INET, "8.8.8.8", &dst);
  if (GetBestRoute(dst, 0, &r) == NO_ERROR && r.dwForwardNextHop) {
    char b[32];
    in_addr a{};
    a.s_addr = r.dwForwardNextHop;
    inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
  }
#else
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
  std::string me = localAddress();   // (most home networks: the router is .1)
  size_t k = me.rfind('.');
  return k == std::string::npos ? std::string() : me.substr(0, k) + ".1";
}
// asked straight at the router: some Wi-Fi networks never deliver the search everyone hears, but the router answers
// one sent to it. Its description's address ("" if no answer).
static std::string askGatewayDirect(const std::string& gw) {
  if (gw.empty()) return "";
#ifdef _WIN32
  SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return "";
  DWORD tv = 2500;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
#else
  int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) return "";
  timeval tv{2, 500000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
#endif
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(1900);
  inet_pton(AF_INET, gw.c_str(), &to.sin_addr);
  std::string out;
  for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2"}) {
    std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: ") + gw + ":1900\r\nST: " + st + "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\r\n";
    ::sendto(s, msg.data(), (int)msg.size(), 0, (sockaddr*)&to, sizeof to);
    char buf[2048];
    int n = (int)::recvfrom(s, buf, sizeof buf - 1, 0, nullptr, nullptr);
    if (n <= 0) continue;
    buf[n] = 0;
    std::string r = buf, low = lowerOf(r);
    size_t at = low.find("\nlocation:");
    if (at == std::string::npos) continue;
    size_t b = at + 10;
    while (b < r.size() && (r[b] == ' ' || r[b] == ':')) b++;
    size_t e = r.find_first_of("\r\n", b);
    out = r.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (!out.empty()) break;
  }
#ifdef _WIN32
  closesocket(s);
#else
  ::close(s);
#endif
  return out;
}
// Forwards a game made and never took back (it crashed or was killed: SIGKILL, a power cut) stay on the router, and the
// permanent ones a router insists on (error 725) never expire. Each game writes what it forwarded to its own ledger
// (user()/upnp/forwards-<pid>.json, gone once taken back) and names the forward "Kosmos <pid>"; the next game to ask the
// router takes back the forwards of games no longer running that point at this computer: from the ledgers, and from
// the router's own list.
static std::string ledgerFile(long pid) { return paths::userFile(strf("upnp/forwards-%ld.json", pid)); }
static long myPid() {
#ifdef _WIN32
  return (long)GetCurrentProcessId();
#else
  return (long)getpid();
#endif
}
static bool pidAlive(long pid) {
  if (pid <= 0) return false;
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  if (!h) return false;
  DWORD code = 0;
  bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
#else
  return kill((pid_t)pid, 0) == 0 || errno == EPERM;
#endif
}
static int cleanStaleForwards(const UPNPUrls& urls, const IGDdatas& data, const char* lan, const std::function<void(const std::string&)>& say) {
  int gone = 0;
  long me = myPid();
  std::error_code ec;
  std::filesystem::path dir = paths::userFile("upnp");
  if (std::filesystem::is_directory(dir, ec))
    for (auto& f : std::filesystem::directory_iterator(dir, ec)) {
      std::string n = f.path().filename().string();
      if (n.rfind("forwards-", 0) != 0) continue;
      long pid = std::atol(n.c_str() + 9);
      if (pid == me || pidAlive(pid)) continue;
      json j;
      if (loadJson(f.path().string(), j) && j.is_object() && j.value("lan", std::string()) == lan)
        for (auto& fw : j.value("forwards", json::array())) {
          std::string ps = std::to_string(fw.value("port", 0)), pr = fw.value("proto", std::string("UDP"));
          if (UPNP_DeletePortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), pr.c_str(), nullptr) == UPNPCOMMAND_SUCCESS) gone++;
        }
      std::filesystem::remove(f.path(), ec);
    }
  for (int i = 0, seen = 0; seen < 256; seen++) {   // the router's list: "Kosmos <pid>" forwards here whose game is gone
    char ext[8] = "", ic[48] = "", ip[8] = "", pr[8] = "", desc[96] = "", en[8] = "", rh[72] = "", dur[24] = "";
    if (UPNP_GetGenericPortMappingEntry(urls.controlURL, data.first.servicetype, std::to_string(i).c_str(), ext, ic, ip, pr, desc, en, rh, dur) != UPNPCOMMAND_SUCCESS) break;
    long pid = std::strncmp(desc, "Kosmos ", 7) == 0 ? std::atol(desc + 7) : 0;
    if (pid && pid != me && !pidAlive(pid) && !std::strcmp(ic, lan) &&
        UPNP_DeletePortMapping(urls.controlURL, data.first.servicetype, ext, pr, nullptr) == UPNPCOMMAND_SUCCESS) {
      gone++;
      continue;   // (the next entry has this index now)
    }
    i++;
  }
  if (gone) say(strf("Took back %d router forward(s) left by a Kosmos that stopped without cleaning up (crashed or killed)", gone));
  return gone;
}
static void portMapRun(std::shared_ptr<PortMapper::Shared> S, int port) {
  struct Done {
    PortMapper::Shared* s;
    ~Done() { s->done = true; }
  } done{S.get()};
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
  say("Asking the router to let friends in (UPnP)...");
  const char* testUrl = getenv("KOSMOS_UPNP_URL");   // tests: a pretend router on this computer (never the real one)
  if (testUrl && *testUrl) {
    if (std::strncmp(testUrl, "http://127.0.0.1:", 17) != 0) {
      say("KOSMOS_UPNP_URL must be a router on 127.0.0.1 (a test): not asking anyone");
      return;
    }
    if (UPNP_GetIGDFromUrl(testUrl, &urls, &data, lan, sizeof lan) > 0) {
      igd = UPNP_CONNECTED_IGD;
      snprintf(lan, sizeof lan, "%s", localAddress().empty() ? "127.0.0.1" : localAddress().c_str());
      UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, wan);
      say(std::string("Test router at ") + testUrl);
    }
  } else if (UPNPDev* devs = upnpDiscover(2000, nullptr, nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &err)) {
    igd = UPNP_GetValidIGD(devs, &urls, &data, lan, sizeof lan, wan, sizeof wan);
    freeUPNPDevlist(devs);
    if (igd == UPNP_UNKNOWN_DEVICE) FreeUPNPUrls(&urls), igd = UPNP_NO_IGD;   // (another computer's UPnP, not a router)
  }
  if (igd == UPNP_NO_IGD && on() && !(testUrl && *testUrl)) {   // nobody answered the search everyone hears: ask the router itself
    std::string gw = gatewayIPv4(), url = askGatewayDirect(gw);
    if (!url.empty() && UPNP_GetIGDFromUrl(url.c_str(), &urls, &data, lan, sizeof lan) > 0) {
      igd = UPNP_CONNECTED_IGD;
      UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, wan);
      say("Found the router by asking it directly (" + gw + "): it didn't answer the usual search from this computer");
    }
  }
  if (igd == UPNP_NO_IGD) {
    say("No router that takes automatic port requests was found (UPnP is off or not there): friends from outside need port " + std::to_string(port) +
        " (TCP and UDP) forwarded to this computer by hand, or the IPv6 address");
    return;
  }
  if (!on()) {
    FreeUPNPUrls(&urls);
    return;
  }
  if (igd == UPNP_PRIVATEIP_IGD)
    say(std::string("The router's own internet address is ") + wan +
        ", a private one: either it sits behind another router (forward the port on that one too) or your provider shares one address among many "
        "homes (CGNAT: then use the IPv6 address, or ask the provider for a public IPv4 address)");
  else if (wan[0])
    say(std::string("The router's internet address is ") + wan + ": friends join " + wan + ":" + std::to_string(port));
  cleanStaleForwards(urls, data, lan, say);
  std::string ps = std::to_string(port), desc = strf("Kosmos %ld", myPid());
  bool mapped[2] = {false, false};
  const char* proto[2] = {"TCP", "UDP"};
  auto writeLedger = [&] {   // what we forwarded, until we take it back (a crash leaves it for the next game)
    json fw = json::array();
    for (int k = 0; k < 2; k++)
      if (mapped[k]) fw.push_back({{"port", port}, {"proto", proto[k]}});
    std::error_code ec;
    std::filesystem::create_directories(paths::userFile("upnp"), ec);
    if (!fw.empty()) saveJson(ledgerFile(myPid()), json{{"pid", myPid()}, {"lan", lan}, {"forwards", fw}, {"at", (double)std::time(nullptr)}});
  };
  auto addAll = [&](bool quiet) {
    for (int k = 0; k < 2 && on(); k++) {
      int r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), ps.c_str(), lan, desc.c_str(), proto[k], nullptr, "3600");
      if (r == 725) r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), ps.c_str(), lan, desc.c_str(), proto[k], nullptr, "0");   // (only permanent ones allowed)
      mapped[k] = mapped[k] || r == UPNPCOMMAND_SUCCESS;
      if (quiet) continue;
      if (r == UPNPCOMMAND_SUCCESS) say(std::string("The router forwarded ") + proto[k] + " port " + ps + " to this computer (" + lan + ") by itself (UPnP)");
      else
        say(std::string("The router refused to forward ") + proto[k] + " port " + ps + " to this computer (" + lan + "): " + strupnperror(r) +
            " (another computer may already have it: forward it here by hand)");
    }
  };
  addAll(false);
  writeLedger();
  char pin[2][16] = {"", ""};   // IPv6: routers with IPv6 firewall control open this computer's own address on the port
  std::string six = internetAddress6();
  if (on() && !six.empty() && data.IPv6FC.controlurl[0])
    for (int k = 0; k < 2 && on(); k++) {
      int r = UPNP_AddPinhole(urls.controlURL_6FC, data.IPv6FC.servicetype, "", "0", six.c_str(), ps.c_str(), k ? "17" : "6", "3600", pin[k]);
      say(std::string("The router's IPv6 firewall ") + (r == UPNPCOMMAND_SUCCESS ? "opened " : "wouldn't open ") + proto[k] + " port " + ps + " for [" + six + "]" +
          (r == UPNPCOMMAND_SUCCESS ? "" : std::string(": ") + strupnperror(r)));
      if (r != UPNPCOMMAND_SUCCESS) pin[k][0] = 0;
    }
  double t0 = nowSeconds();   // kept while hosting: renewed every half hour
  while (on()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (nowSeconds() - t0 > 30 * 60) {
      t0 = nowSeconds();
      addAll(true);
      for (int k = 0; k < 2; k++)
        if (pin[k][0]) UPNP_UpdatePinhole(urls.controlURL_6FC, data.IPv6FC.servicetype, pin[k], "3600");
    }
  }
  int back = 0;   // hosting stopped: taken back (on this thread; PortMapper::stop waits a moment for it)
  for (int k = 0; k < 2; k++)
    if (mapped[k]) back += UPNP_DeletePortMapping(urls.controlURL, data.first.servicetype, ps.c_str(), proto[k], nullptr) == UPNPCOMMAND_SUCCESS;
  for (int k = 0; k < 2; k++)
    if (pin[k][0]) back += UPNP_DeletePinhole(urls.controlURL_6FC, data.IPv6FC.servicetype, pin[k]) == UPNPCOMMAND_SUCCESS;
  if (back) KLOG("net: the router's forwards for port %s were taken back (%d)", ps.c_str(), back);
  std::error_code ec;
  std::filesystem::remove(ledgerFile(myPid()), ec);
  FreeUPNPUrls(&urls);
}
void PortMapper::start(int port) {
  stop();
  sh = std::make_shared<Shared>();
  std::thread([S = sh, port] { portMapRun(S, port); }).detach();
}
void PortMapper::stop(bool waitForRouter) {   // the thread takes back what it added (the game never waits, except at exit)
  if (!sh) return;
  sh->running = false;
  if (waitForRouter)
    for (double until = nowSeconds() + 3; !sh->done && nowSeconds() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  sh.reset();
}
std::vector<std::string> PortMapper::takeLog() {
  if (!sh) return {};
  std::lock_guard lk(sh->mu);
  auto v = std::move(sh->log);
  sh->log.clear();
  return v;
}

// ---- the TCP relay (DokuQuest tcp_relay.cpp) ---------------------------------------------------------------------------
namespace {
template <class F> void frames(std::string& in, F&& f) {   // whole packets out of a TCP stream
  while (in.size() >= 2) {
    size_t n = ((u8)in[0] << 8) | (u8)in[1];
    if (in.size() < 2 + n) break;
    f(in.data() + 2, n);
    in.erase(0, 2 + n);
  }
}
void frameTo(std::string& out, const char* d, size_t n) {
  out.push_back((char)(n >> 8));
  out.push_back((char)(n & 255));
  out.append(d, n);
}
#ifdef _WIN32
using NSock = SOCKET;
void nClose(NSock s) { closesocket(s); }
void nNonblock(NSock s) {
  u_long one = 1;
  ioctlsocket(s, FIONBIO, &one);
}
bool nWouldBlock() {
  int e = WSAGetLastError();
  return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
constexpr int SEND_FLAGS = 0;
#else
using NSock = int;
void nClose(NSock s) { ::close(s); }
void nNonblock(NSock s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
bool nWouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
constexpr int SEND_FLAGS = MSG_NOSIGNAL;   // (a closed connection must not kill the program)
#endif
constexpr NSock NNONE = (NSock)ENET_SOCKET_NULL;
void nNoDelay(NSock s) {
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
}
std::string addrText(const sockaddr_storage& a, u16* port) {   // an IPv4 player on the dual-stack listener shows as itself
  char b[INET6_ADDRSTRLEN] = "?";
  if (a.ss_family == AF_INET) {
    auto* v = (const sockaddr_in*)&a;
    inet_ntop(AF_INET, (void*)&v->sin_addr, b, sizeof b);
    if (port) *port = ntohs(v->sin_port);
  } else if (a.ss_family == AF_INET6) {
    auto* v = (const sockaddr_in6*)&a;
    inet_ntop(AF_INET6, (void*)&v->sin6_addr, b, sizeof b);
    if (port) *port = ntohs(v->sin6_port);
  }
  std::string s = b;
  if (s.rfind("::ffff:", 0) == 0 && s.find('.') != std::string::npos) s = s.substr(7);
  return s;
}
std::string withPort(const std::string& ip, u16 port) { return (ip.find(':') != std::string::npos ? "[" + ip + "]" : ip) + ":" + std::to_string(port); }
bool flushN(NSock s, std::string& out) {
  while (!out.empty()) {
    int n = (int)::send(s, out.data(), (int)out.size(), SEND_FLAGS);
    if (n < 0) return nWouldBlock();
    if (n == 0) return true;
    out.erase(0, (size_t)n);
  }
  return true;
}
bool readN(NSock s, std::string& in) {
  char buf[16384];
  int n = (int)::recv(s, buf, sizeof buf, 0);
  if (n == 0) return false;
  if (n < 0) return nWouldBlock();
  in.append(buf, (size_t)n);
  return in.size() < (8u << 20);
}
ENetSocket loopUdp(u16* port) {
  ENetSocket u = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (u == ENET_SOCKET_NULL) return u;
  ENetAddress a;
  a.port = 0;
  enet_address_set_host_ip(&a, "127.0.0.1");
  if (enet_socket_bind(u, &a) < 0) {
    enet_socket_destroy(u);
    return ENET_SOCKET_NULL;
  }
  enet_socket_set_option(u, ENET_SOCKOPT_NONBLOCK, 1);
  ENetAddress got;
  if (port && enet_socket_get_address(u, &got) == 0) *port = got.port;
  return u;
}
}  // namespace

bool TcpRelayServer::start(int tcpPort, int gamePort) {
  stop();
  NSock s = ::socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);   // one IPv6 socket that takes IPv4 too
  bool six = s != NNONE;
  if (six) {
    int off = 0, one = 1;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&off, sizeof off);
#ifndef _WIN32
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
    (void)one;
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_any;
    a.sin6_port = htons((u16)tcpPort);
    if (::bind(s, (sockaddr*)&a, sizeof a) != 0 || ::listen(s, 16) != 0) nClose(s), s = NNONE, six = false;
  }
  if (s == NNONE) {
    s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NNONE) return false;
#ifndef _WIN32
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((u16)tcpPort);
    if (::bind(s, (sockaddr*)&a, sizeof a) != 0 || ::listen(s, 16) != 0) {
      nClose(s);
      return false;
    }
  }
  nNonblock(s);
  dual = six;
  listener = (intptr_t)s;
  game = gamePort;
  running = true;
  th = std::thread([this] { run(); });
  return true;
}
void TcpRelayServer::stop() {
  running = false;
  if (th.joinable()) th.join();
  if (listener != -1) nClose((NSock)listener), listener = -1;
}
std::string TcpRelayServer::realAddress(int loopPort) {
  std::lock_guard lk(mu);
  auto it = real.find(loopPort);
  return it == real.end() ? std::string() : it->second;
}
std::vector<std::string> TcpRelayServer::takeLog() {
  std::lock_guard lk(mu);
  auto v = std::move(log);
  log.clear();
  return v;
}
void TcpRelayServer::run() {
  struct Conn {
    ENetSocket tcp, udp;
    std::string in, out, who;
    int loop = 0;
    double heard = 0;
  };
  std::vector<Conn> conns;
  ENetAddress gameAt;
  gameAt.port = (u16)game;
  enet_address_set_host_ip(&gameAt, "127.0.0.1");
  auto say = [&](const std::string& l) {
    std::lock_guard lk(mu);
    log.push_back(l);
  };
  while (running) {
    ENetSocketSet rs;
    ENET_SOCKETSET_EMPTY(rs);
    ENetSocket top = (ENetSocket)listener;
    ENET_SOCKETSET_ADD(rs, (ENetSocket)listener);
    for (auto& c : conns) {
      ENET_SOCKETSET_ADD(rs, c.tcp);
      ENET_SOCKETSET_ADD(rs, c.udp);
      top = std::max(top, std::max(c.tcp, c.udp));
    }
    if (enet_socketset_select(top, &rs, nullptr, 50) < 0) continue;
    if (ENET_SOCKETSET_CHECK(rs, (ENetSocket)listener)) {
      sockaddr_storage from{};
      socklen_t fl = sizeof from;
      NSock t = ::accept((NSock)listener, (sockaddr*)&from, &fl);
      if (t != NNONE) {
        nNonblock(t);
        nNoDelay(t);
        u16 loop = 0;
        ENetSocket u = loopUdp(&loop);
        u16 fport = 0;
        std::string ip = addrText(from, &fport);
        if (u == ENET_SOCKET_NULL || conns.size() >= 64) {
          nClose(t);
          if (u != ENET_SOCKET_NULL) enet_socket_destroy(u);
        } else {
          conns.push_back({(ENetSocket)t, u, {}, {}, withPort(ip, fport), loop, nowSeconds()});
          {
            std::lock_guard lk(mu);
            real[loop] = ip;
          }
          say("Heard from " + conns.back().who + " over TCP (someone trying to join)");
        }
      }
    }
    for (size_t i = 0; i < conns.size();) {
      Conn& c = conns[i];
      bool alive = true;
      if (ENET_SOCKETSET_CHECK(rs, c.tcp)) {
        alive = readN((NSock)c.tcp, c.in);
        c.heard = nowSeconds();
        frames(c.in, [&](const char* d, size_t n) {
          ENetBuffer b;
          b.data = (void*)d;
          b.dataLength = n;
          enet_socket_send(c.udp, &gameAt, &b, 1);
        });
      }
      if (alive && ENET_SOCKETSET_CHECK(rs, c.udp))
        for (int k = 0; k < 256; k++) {
          char buf[4096];
          ENetBuffer b;
          b.data = buf;
          b.dataLength = sizeof buf;
          ENetAddress from;
          int n = enet_socket_receive(c.udp, &from, &b, 1);
          if (n <= 0) break;
          frameTo(c.out, buf, (size_t)n);
        }
      if (alive) alive = flushN((NSock)c.tcp, c.out) && c.out.size() < (8u << 20);
      bool idle = nowSeconds() - c.heard > 60;   // a game in touch sends many times a second: a minute of nothing, it's gone
      if (!alive || idle) {
        say("The TCP connection from " + c.who + (idle ? " went quiet: closed" : " closed"));
        nClose((NSock)c.tcp);
        enet_socket_destroy(c.udp);
        {
          std::lock_guard lk(mu);
          real.erase(c.loop);
        }
        conns.erase(conns.begin() + (long)i);
        continue;
      }
      i++;
    }
  }
  for (auto& c : conns) nClose((NSock)c.tcp), enet_socket_destroy(c.udp);
}

bool TcpRelayClient::start(const std::string& host, int port) {
  stop();
  targets.clear();   // looked up here, for any family (IPv6 and IPv4)
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* res = nullptr;
  std::string ps = std::to_string(port);
  if (getaddrinfo(host.c_str(), ps.c_str(), &hints, &res) != 0 || !res) return false;
  for (addrinfo* r = res; r && targets.size() < 6; r = r->ai_next) {
    if (r->ai_family != AF_INET && r->ai_family != AF_INET6) continue;
    sockaddr_storage ss{};
    std::memcpy(&ss, r->ai_addr, std::min((size_t)r->ai_addrlen, sizeof ss));
    targets.push_back(std::string((const char*)&ss, sizeof ss));
  }
  freeaddrinfo(res);
  if (targets.empty()) return false;
  u16 lp = 0;
  ENetSocket u = loopUdp(&lp);
  if (u == ENET_SOCKET_NULL) return false;
  local = lp;
  udp = (intptr_t)u;
  running = true;
  dead = false;
  th = std::thread([this, host, port] { run(host, port); });
  return true;
}
void TcpRelayClient::stop() {
  running = false;
  if (th.joinable()) th.join();
  if (udp != -1) enet_socket_destroy((ENetSocket)udp), udp = -1;
}
void TcpRelayClient::run(std::string host, int port) {
  NSock t = NNONE;   // each address in turn, without blocking (leaving never waits), ~10 s in all
  std::string via;
  int each = std::max(40, 200 / (int)targets.size());
  for (size_t ti = 0; ti < targets.size() && t == NNONE && running; ti++) {
    sockaddr_storage ss{};
    std::memcpy(&ss, targets[ti].data(), sizeof ss);
    NSock c = ::socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (c == NNONE) continue;
    nNonblock(c);
    socklen_t sl = ss.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
    int r0 = ::connect(c, (sockaddr*)&ss, sl);
    bool up = r0 == 0;
    if (!up && nWouldBlock())
      for (int k = 0; k < each && running; k++) {
        fd_set ws, es;
        FD_ZERO(&ws);
        FD_ZERO(&es);
        FD_SET(c, &ws);
        FD_SET(c, &es);
        timeval tv{0, 50000};
        int r = ::select((int)c + 1, nullptr, &ws, &es, &tv);
        if (r < 0) break;
        if (r > 0) {
          int e = 0;
          socklen_t el = sizeof e;
          getsockopt(c, SOL_SOCKET, SO_ERROR, (char*)&e, &el);
          up = e == 0 && FD_ISSET(c, &ws);
          break;
        }
      }
    if (up) t = c, via = addrText(ss, nullptr);
    else nClose(c);
  }
  if (t == NNONE) {
    dead = true;
    if (running) KWARN("net: TCP to %s:%d failed too", host.c_str(), port);
    return;
  }
  nNoDelay(t);
  KLOG("net: connected to %s:%d over TCP (%s)", host.c_str(), port, via.c_str());
  std::string in, out;
  ENetAddress game{};
  bool haveGame = false;
  ENetSocket u = (ENetSocket)udp;
  while (running) {
    ENetSocketSet rs;
    ENET_SOCKETSET_EMPTY(rs);
    ENET_SOCKETSET_ADD(rs, (ENetSocket)t);
    ENET_SOCKETSET_ADD(rs, u);
    if (enet_socketset_select(std::max((ENetSocket)t, u), &rs, nullptr, 50) < 0) continue;
    if (ENET_SOCKETSET_CHECK(rs, u))
      for (int k = 0; k < 256; k++) {
        char buf[4096];
        ENetBuffer b;
        b.data = buf;
        b.dataLength = sizeof buf;
        ENetAddress from;
        int n = enet_socket_receive(u, &from, &b, 1);
        if (n <= 0) break;
        game = from, haveGame = true;
        frameTo(out, buf, (size_t)n);
      }
    bool alive = true;
    if (ENET_SOCKETSET_CHECK(rs, (ENetSocket)t)) {
      alive = readN(t, in);
      frames(in, [&](const char* d, size_t n) {
        if (!haveGame) return;
        ENetBuffer b;
        b.data = (void*)d;
        b.dataLength = n;
        enet_socket_send(u, &game, &b, 1);
      });
    }
    if (alive) alive = flushN(t, out) && out.size() < (8u << 20);
    if (!alive) {
      KLOG("net: the TCP connection closed");
      dead = true;
      break;
    }
  }
  nClose(t);
}

// ---- intercepts: "Heard from X" (server) and the hairpin answer (client) ------------------------------------------------
static std::unordered_map<std::string, double> g_knocks;
// NAT rebinding: a player's packets now come from another address (its router gave it a new port, a phone moved to
// another network, its TCP relay connected again): ENet would drop them all until the line timed out. A packet whose
// header names a connected player's peer and session, once its old address has been quiet 1.5 s, moves the peer to the
// new address on trial: the server asks it to prove who it is (S_REBIND: a nonce; the answer is a hash of its identity
// and the nonce, which only it and the server know) and takes nothing else from it meanwhile. Without the answer within
// 5 s the old address is put back (so a forged packet costs a real player a few seconds at most, never the session).
static bool rebindFrom(_ENetHost* h) {
  if (h->receivedDataLength < 2) return false;
  u16 hdr = ENET_NET_TO_HOST_16(*(const enet_uint16*)h->receivedData);
  u16 peerID = hdr & ~(ENET_PROTOCOL_HEADER_FLAG_MASK | ENET_PROTOCOL_HEADER_SESSION_MASK);
  u8 session = (u8)((hdr & ENET_PROTOCOL_HEADER_SESSION_MASK) >> ENET_PROTOCOL_HEADER_SESSION_SHIFT);
  if (peerID >= h->peerCount) return false;
  ENetPeer* pe = &h->peers[peerID];
  if (pe->state != ENET_PEER_STATE_CONNECTED || pe->outgoingPeerID >= ENET_PROTOCOL_MAXIMUM_PEER_ID || session != pe->incomingSessionID) return false;
  Peer* p = nullptr;
  for (auto& q : S().peers)
    if (q.peer == pe) p = &q;
  double now = nowSeconds();
  if (!p || p->state != 2 || p->idHash.empty() || p->rebindNonce || now - p->rebindAt < 10) return false;
  if (ENET_TIME_DIFFERENCE(h->serviceTime, pe->lastReceiveTime) < 1500) return false;   // (its old address still talks)
  char was[64] = "?", is[64] = "?";
  enet_address_get_host_ip(&pe->address, was, sizeof was);
  enet_address_get_host_ip(&h->receivedAddress, is, sizeof is);
  p->oldHost = pe->address.host, p->oldPort = pe->address.port, p->oldAddress = p->address;
  pe->address = h->receivedAddress;
  std::random_device rd;
  p->rebindNonce = ((u64)rd() << 32 | rd()) | 1;
  p->rebindAt = now;
  p->rebindUntil = now + 5;
  p->address = strf("%s:%u", is, (unsigned)h->receivedAddress.port);
  Writer w(S_REBIND);
  w.u64_(p->rebindNonce);
  sendTo(pe, CH_EVENT, w);
  connLog(strf("%s's packets come from %s now (was %s:%u): checking it is them", p->name.c_str(), p->address.c_str(), was, (unsigned)p->oldPort));
  return true;
}
std::string rebindProof(const std::string& idHash, u64 nonce) { return identityHash(idHash + strf(":%016llx", (unsigned long long)nonce)); }
void rebindFrame(double now) {   // a peer on trial that did not prove it in time goes back to its old address
  for (auto& p : S().peers)
    if (p.rebindNonce && now > p.rebindUntil) {
      p.peer->address.host = p.oldHost, p.peer->address.port = p.oldPort;
      connLog(strf("%s did not prove it was them from %s: their old address %s is back", p.name.c_str(), p.address.c_str(), p.oldAddress.c_str()));
      p.address = p.oldAddress;
      p.rebindNonce = 0;
    }
}
bool rebindAnswer(Peer& p, Reader& r) {   // C_REBIND: [proof]
  std::string proof = r.str();
  if (!p.rebindNonce || !r.ok) return false;
  if (proof != rebindProof(p.idHash, p.rebindNonce)) {
    connLog(p.name + " answered the address check wrongly: the old address is back");
    p.rebindUntil = 0;   // (rebindFrame puts it back)
    return false;
  }
  p.rebindNonce = 0;
  p.rebinds++;
  connLog(strf("%s is now at %s (checked: their router moved them)", p.name.c_str(), p.address.c_str()));
  return true;
}

int ENET_CALLBACK knockIntercept(_ENetHost* h, _ENetEvent*) {
  State& st = S();
  for (size_t i = 0; i < h->peerCount; i++) {   // one of ours already: nothing to say
    const ENetPeer& pe = h->peers[i];
    if (pe.state != ENET_PEER_STATE_DISCONNECTED && pe.address.host == h->receivedAddress.host && pe.address.port == h->receivedAddress.port) return 0;
  }
  if (rebindFrom(h)) return 0;   // (a known player at a new address: ENet takes the packet now)
  char ip[64] = "?";
  enet_address_get_host_ip(&h->receivedAddress, ip, sizeof ip);
  if (std::string(ip) == "127.0.0.1" && st.tcp && !st.tcp->realAddress(h->receivedAddress.port).empty()) return 0;   // (a TCP player's relay)
  std::string who = std::string(ip) + ":" + std::to_string(h->receivedAddress.port);
  double now = nowSeconds();
  auto it = g_knocks.find(who);   // the first packet from a new address, and again after a quiet minute
  if (it == g_knocks.end() || now - it->second > 60) {
    connLog("Heard from " + who + " (someone trying to join)");
    g_knocks[who] = now;
  } else it->second = now;
  return 0;
}
// Joining by the host's internet address from the same house: many routers turn the packets round to the host without
// rewriting the sender, so the answer comes from the host's home address instead of the one we called, and ENet drops
// it. While connecting, an answer from the same port at another address (or the same address on another port) is the
// host's: the peer moves there. ENet still checks the connection id in the answer.
int ENET_CALLBACK hairpinIntercept(_ENetHost* h, _ENetEvent*) {
  if (!h || h->peerCount < 1) return 0;
  ENetPeer* pe = &h->peers[0];
  bool making = pe->state == ENET_PEER_STATE_CONNECTING || pe->state == ENET_PEER_STATE_ACKNOWLEDGING_CONNECT ||
                pe->state == ENET_PEER_STATE_CONNECTION_PENDING || pe->state == ENET_PEER_STATE_CONNECTION_SUCCEEDED;
  bool otherHost = h->receivedAddress.port == pe->address.port && h->receivedAddress.host != pe->address.host;
  bool otherPort = h->receivedAddress.host == pe->address.host && h->receivedAddress.port != pe->address.port;
  if (making && (otherHost || otherPort)) {
    char was[64] = "?", now[64] = "?";
    enet_address_get_host_ip(&pe->address, was, sizeof was);
    enet_address_get_host_ip(&h->receivedAddress, now, sizeof now);
    KLOG("net: the host answered from %s:%u instead of %s:%u: going on with that", now, (unsigned)h->receivedAddress.port, was, (unsigned)pe->address.port);
    pe->address = h->receivedAddress;
  }
  return 0;
}

// ---- firewalls ----------------------------------------------------------------------------------------------------------
std::string firewallCommand(int port) {   // the game's port, and the LAN discovery port (finding games on this network)
  return strf("sudo firewall-cmd --permanent --add-port=%d/udp --add-port=%d/tcp --add-port=%d/udp && sudo firewall-cmd --reload", port, port,
              NET_DISCOVERY_PORT);
}
// firewalld running (openSUSE, Fedora...): incoming game traffic is dropped until the port is opened
bool firewalldRunning() {
#ifdef _WIN32
  return false;
#else
  static double at = -100;
  static bool on = false;
  if (nowSeconds() - at < 30) return on;
  at = nowSeconds();
  FILE* f = popen("firewall-cmd --state 2>/dev/null", "r");
  if (!f) return on = false;
  char buf[64] = {0};
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  pclose(f);
  return on = std::string(buf, n).rfind("running", 0) == 0;
#endif
}
// opens the port in firewalld through pkexec (the system's own dialog asks for the password; we never see it)
void firewallOpen(int port) {
#ifdef _WIN32
  std::thread([] {   // (Windows' question may stay open a while: never on the game's thread)
    std::string err;
    if (firewallAllowSelf(&err)) connLog("Kosmos is allowed through Windows Firewall now");
    else connLog("Windows Firewall: " + err);
  }).detach();
  (void)port;
#else
  std::thread([port] {
    std::string cmd = strf("pkexec sh -c 'firewall-cmd --permanent --add-port=%d/udp --add-port=%d/tcp --add-port=%d/udp && firewall-cmd --reload' 2>&1",
                           port, port, NET_DISCOVERY_PORT);
    FILE* f = popen(cmd.c_str(), "r");
    std::string out;
    if (f) {
      char buf[256];
      while (fgets(buf, sizeof buf, f)) out += buf;
      int rc = pclose(f);
      while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
      connLog(rc == 0 ? strf("The firewall lets port %d (TCP and UDP) in now", port)
                      : "The firewall was not changed (" + (out.empty() ? std::string("cancelled") : out) + "): run " + firewallCommand(port));
    }
  }).detach();
#endif
}
bool firewallAllowSelf(std::string* err) {
#ifdef _WIN32
  // Windows asks once whether the game may use the network; refused, it blocks the game from then on. Clear every rule
  // for this program and allow it, in and out, on every kind of network, through one "Yes" (netsh needs an administrator).
  wchar_t exe[MAX_PATH] = {0};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    if (err) *err = "Couldn't find the program's own file";
    return false;
  }
  std::wstring e = exe;
  std::wstring args = L"/c netsh advfirewall firewall delete rule name=all program=\"" + e + L"\" & netsh advfirewall firewall add rule name=\"Kosmos\" dir=in action=allow program=\"" + e +
                      L"\" enable=yes profile=any & netsh advfirewall firewall add rule name=\"Kosmos\" dir=out action=allow program=\"" + e + L"\" enable=yes profile=any";
  SHELLEXECUTEINFOW si{};
  si.cbSize = sizeof si;
  si.fMask = SEE_MASK_NOCLOSEPROCESS;
  si.lpVerb = L"runas";
  si.lpFile = L"cmd.exe";
  si.lpParameters = args.c_str();
  si.nShow = SW_HIDE;
  if (!ShellExecuteExW(&si)) {
    if (err) *err = "Windows didn't let it through (the question was answered No)";
    return false;
  }
  if (si.hProcess) {
    WaitForSingleObject(si.hProcess, 20000);
    DWORD code = 1;
    GetExitCodeProcess(si.hProcess, &code);
    CloseHandle(si.hProcess);
    if (code != 0) {
      if (err) *err = "Windows Firewall didn't take the rule (an antivirus may run the firewall instead: allow Kosmos there)";
      return false;
    }
  }
  return true;
#else
  if (err) *err = "only on Windows";
  return false;
#endif
}

// ---- identity: a random key per install ---------------------------------------------------------------------------------
std::string identityKey() {
  static std::string key;
  if (!key.empty()) return key;
  std::string f = paths::userFile("identity.key");
  std::ifstream in(f);
  std::getline(in, key);
  if (key.size() != 64) {   // 32 random bytes as hex (never shown; only its hash is kept by servers)
    std::random_device rd;
    key.clear();
    for (int i = 0; i < 32; i++) key += strf("%02x", (unsigned)(rd() & 255));
    std::ofstream o(f, std::ios::trunc);
    o << key << "\n";
    KLOG("net: made this install's identity key (%s)", f.c_str());
  }
  return key;
}
std::string identityHash(const std::string& key) {   // what a server keeps (128 bits of two different hashes)
  u64 a = hashString(key), b = hashCombine(hashString("kosmos-id:" + key), 0x6b6f736d6f73ULL);
  return strf("%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
}

// ---- the connection log: everything the router, the relay and the checks said (the Network panel shows it) ------------
static std::deque<std::string> g_connLog;
static std::mutex g_connLogMu;   // (workers write too: the firewall, the public-address lookup)
void connLog(const std::string& line) {
  KLOG("net: %s", line.c_str());
  std::lock_guard lk(g_connLogMu);
  g_connLog.push_back(line);
  if (g_connLog.size() > 40) g_connLog.pop_front();
}
std::vector<std::string> routerLog() {
  std::lock_guard lk(g_connLogMu);
  return {g_connLog.begin(), g_connLog.end()};
}
void connLogClear() {
  std::lock_guard lk(g_connLogMu);
  g_connLog.clear();
}

// ---- names and the public address ------------------------------------------------------------------------------------
bool hostResolves(const std::string& host) {
  if (!enetUp()) return false;
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_UNSPEC;
  bool ok = getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res;
  if (res) freeaddrinfo(res);
  enetDown();
  return ok;
}
// "Find my internet address" (DokuQuest lan.cpp): an outside service is asked, so only when the player clicks
void findPublicAddress() {
  connLog("Asking api.ipify.org for this home's internet address...");
  std::thread([] {
#ifdef _WIN32
    FILE* f = _popen("curl -s -m 6 https://api.ipify.org", "r");
#else
    FILE* f = popen("curl -s -m 6 https://api.ipify.org 2>/dev/null", "r");
#endif
    std::string out;
    if (f) {
      char buf[128];
      while (fgets(buf, sizeof buf, f)) out += buf;
#ifdef _WIN32
      _pclose(f);
#else
      pclose(f);
#endif
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    bool looks = !out.empty() && out.size() < 46 && out.find_first_not_of("0123456789abcdefABCDEF.:") == std::string::npos;
    connLog(looks ? "This home's internet address is " + out + ": friends outside join with it (the router must forward the port)"
                  : "Could not find the internet address (no answer from api.ipify.org)");
  }).detach();
}

}  // namespace kosmos::net
