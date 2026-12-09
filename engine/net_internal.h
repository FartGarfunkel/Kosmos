// net_internal.h: what engine/net*.cpp share (not for other code: use net.h). Wire helpers, message ids, the session.
#pragma once
#include <deque>
#include <unordered_set>

#include "app.h"
#include "net.h"

struct _ENetHost;
struct _ENetPeer;

namespace kosmos::net {

constexpr u16 PROTO = 1;            // bump when an older peer could no longer understand a newer one
constexpr int CHANNELS = 3;
constexpr int CH_WORLD = 0;         // reliable, ordered: everything that changes the scene (and the scene itself)
constexpr int CH_EVENT = 1;         // reliable, its own order: hello, players, chat, kicks, corrections
constexpr int CH_MOVE = 2;          // unreliable, sequenced: snapshots and client states (a lost one holds nothing up)
constexpr u32 ID_SHIFT = 24;        // peer k creates entity ids in [k << 24, (k + 1) << 24); the server from 1
constexpr int MAX_PEERS = 64;
constexpr int SENT_RING = 32, SNAP_RING = 64;

enum Msg : u8 {
  // client -> server
  C_HELLO = 1, C_STATE = 2, C_SPAWN = 3, C_DESTROY = 4, C_PATCH = 5, C_TEDIT = 6, C_VEDIT = 7, C_CHAT = 8, C_TSYNC = 9,
  // server -> client
  S_REFUSE = 32, S_WELCOME = 33, S_SCENE = 34, S_SNAP = 35, S_SPAWN = 36, S_DESTROY = 37, S_PATCH = 38, S_TEDIT = 39,
  S_VEDIT = 40, S_TSYNC = 41, S_PLAYERS = 42, S_CHAT = 43, S_KICK = 44, S_CORRECT = 45,
};
const char* msgName(u8 t);

// ---- byte streams: little-endian, varints (LEB128) and zigzag for signed ---------------------------------------------
struct Writer {
  std::vector<u8> b;
  Writer() = default;
  explicit Writer(u8 type) { b.push_back(type); }
  void raw(const void* p, size_t n) { auto* c = (const u8*)p; b.insert(b.end(), c, c + n); }
  void raw(const std::vector<u8>& v) { b.insert(b.end(), v.begin(), v.end()); }
  void u8_(u8 v) { b.push_back(v); }
  void u16_(u16 v) { raw(&v, 2); }
  void u32_(u32 v) { raw(&v, 4); }
  void u64_(u64 v) { raw(&v, 8); }
  void f32(float v) { raw(&v, 4); }
  void f64(double v) { raw(&v, 8); }
  void var(u64 v) {
    while (v >= 0x80) b.push_back(u8(v) | 0x80), v >>= 7;
    b.push_back(u8(v));
  }
  void svar(i64 v) { var((u64(v) << 1) ^ u64(v >> 63)); }
  void str(std::string_view s) { var(s.size()); raw(s.data(), s.size()); }
  void blob(const std::vector<u8>& v) { var(v.size()); raw(v); }
};
struct Reader {
  const u8* p;
  const u8* e;
  bool ok = true;
  Reader(const u8* d, size_t n) : p(d), e(d + n) {}
  bool need(size_t n) {
    if (!ok || (size_t)(e - p) < n) return ok = false;
    return true;
  }
  void raw(void* out, size_t n) {
    if (need(n)) memcpy(out, p, n), p += n;
  }
  template <class T> T get() {
    T v{};
    raw(&v, sizeof v);
    return v;
  }
  u8 u8_() { return get<u8>(); }
  u16 u16_() { return get<u16>(); }
  u32 u32_() { return get<u32>(); }
  u64 u64_() { return get<u64>(); }
  float f32() { return get<float>(); }
  double f64() { return get<double>(); }
  u64 var() {
    u64 v = 0;
    for (int s = 0; s < 64; s += 7) {
      if (!need(1)) return 0;
      u8 c = *p++;
      v |= u64(c & 0x7f) << s;
      if (!(c & 0x80)) return v;
    }
    ok = false;
    return 0;
  }
  i64 svar() {
    u64 v = var();
    return i64(v >> 1) ^ -i64(v & 1);
  }
  std::string str() {
    u64 n = var();
    if (!need(n)) return {};
    std::string s((const char*)p, n);
    p += n;
    return s;
  }
  std::vector<u8> blob() {
    u64 n = var();
    if (!need(n)) return {};
    std::vector<u8> v(p, p + n);
    p += n;
    return v;
  }
};

// deflate / inflate (miniz) with the raw size in front
std::vector<u8> pack(const std::vector<u8>& raw);
bool unpack(const std::vector<u8>& packed, std::vector<u8>& raw);
std::vector<u8> packJson(const json& j);   // msgpack, then deflate
bool unpackJson(const std::vector<u8>& packed, json& j);

// ---- transforms on the wire: millimetres (parent frame) and a quaternion in 1/32767 ----------------------------------
struct QState {
  u32 id = 0, parent = 0;
  i64 p[3] = {0, 0, 0};
  i16 q[4] = {32767, 0, 0, 0};
  bool samePos(const QState& o) const { return p[0] == o.p[0] && p[1] == o.p[1] && p[2] == o.p[2]; }
  bool sameRot(const QState& o) const { return q[0] == o.q[0] && q[1] == o.q[1] && q[2] == o.q[2] && q[3] == o.q[3]; }
};
QState quantize(u32 id, u32 parent, dvec3 p, dquat q);
inline dvec3 qPos(const QState& s) { return dvec3((double)s.p[0], (double)s.p[1], (double)s.p[2]) * 0.001; }
dquat qRot(const QState& s);
void writeState(Writer& w, const QState& s);   // absolute
QState readState(Reader& r, u32 id);

void writeEdit(Writer& w, const SdfEdit& e);
SdfEdit readEdit(Reader& r);
bool sameEdit(const SdfEdit& a, const SdfEdit& b);

// ---- what one machine keeps per replicated entity -------------------------------------------------------------------
struct CompBase {                       // a component as last sent or received: each field's bytes, extra save data
  std::vector<std::vector<u8>> fields;
  json extra;
};
struct Rep {
  std::unordered_map<std::string, CompBase> comps;
  NetInterp interp;                     // remote entities: where to draw them
  u32 interpParent = 0;
  QState raw;                           // server: the latest state its owning client sent (what other clients get)
  bool hasRaw = false;
  double rawClientT = -1, lastCorrect = -10;
  QState sent;                          // client: the last state sent for an entity of ours
  double lastChange = -10, lastSentAt = -10;
};
struct TerrainSync {                    // a planet's edit log against the server's order
  int known = 0;                        // log length at the last look (more = new local edits)
  int confirmed = 0;                    // edits the server has ordered
  std::deque<std::pair<u32, SdfEdit>> pending;   // client: ours, sent, not echoed yet (local seq, edit)
  u32 seq = 0;
  bool syncing = false;                 // client: asked for the whole log (out of step); edits wait for it
};
using Journal = std::shared_ptr<std::vector<std::pair<ivec3, u8>>>;

struct Peer {                           // server: one connected machine
  _ENetPeer* peer = nullptr;
  u8 id = 0;
  std::string name, address;
  int state = 0;                        // 0 connected, 1 said hello (gets the world next tick), 2 in the world
  NetClock clock;
  u32 ack = 0, nextSeq = 1;
  struct Sent { u32 seq = 0; std::vector<QState> s; };
  std::vector<Sent> sent;               // ring of SENT_RING snapshots (delta baselines)
  u64 bytesOut = 0, bytesIn = 0;
  int violations = 0;
  double joinedAt = 0;
};

struct LanBeacon;
struct PortMapper;

struct State {
  NetRole role = NetRole::Off;
  bool dedicated = false;
  _ENetHost* host = nullptr;
  _ENetPeer* server = nullptr;          // client: the connection
  u8 me = 0;
  int port = NET_DEFAULT_PORT;
  std::string name = "Player", sessionName, address, lastError;
  int cstate = 0;                       // client: 0 connecting, 1 said hello, 2 welcomed, 3 in the world
  double startedAt = 0;
  std::vector<Peer> peers;
  // replication
  std::unordered_map<u32, Rep> reps;
  std::unordered_set<u32> known;        // entity ids at the last tick
  std::unordered_map<u32, TerrainSync> terrains;
  std::unordered_map<u32, Journal> journals;   // grid entity -> its voxel change journal
  NetClock serverClock;
  struct Snap { u32 seq = 0; std::vector<QState> s; };
  std::vector<Snap> snaps;              // client: ring of SNAP_RING decoded snapshots
  u32 lastSnap = 0;
  u32 idBase = 1, idEnd = 1u << ID_SHIFT, idNext = 1;   // the ids this machine creates entities with
  // client: from the welcome
  u32 spawnPlanet = 0;
  bool hasSpawnPos = false;
  dvec3 spawnPos{0};
  json restoreScene;                    // client: the scene to put back on leaving
  bool restore = false;
  // settings
  double rate = 30, fieldRate = 10, radius = 600, maxSpeed = 120, reach = 64;   // Hz, Hz, m, m/s, m
  double tickAcc = 0, fieldAcc = 0;
  bool playersDirty = true;
  double playersAt = 0;
  std::vector<NetPlayer> playerList;
  // stats
  double statAt = 0, upRate = 0, downRate = 0, snapBytes = 0, snapEnts = 0;
  u64 msgsIn = 0, msgsOut = 0, editsIn = 0, editsOut = 0, corrections = 0, rejected = 0;
  std::vector<std::string> chat;
  std::unique_ptr<LanBeacon> lan;
  std::unique_ptr<PortMapper> upnp;
};
State& S();

// transport (net.cpp)
void sendTo(_ENetPeer* p, int ch, const Writer& w);
void toServer(int ch, const Writer& w);
void broadcast(int ch, const Writer& w, int exceptPeer = -1);   // to every machine in the world
Peer* peerById(int id);
inline bool isServer() { return S().role == NetRole::Host; }

// replication (net_repl.cpp)
void replStart();
void replStop();
void serverTick(double now, bool fieldsDue);
void clientTick(double now, bool fieldsDue);
void sendWorld(Peer& p);
bool loadWorld(Reader& r);
void onClientMessage(Peer& p, u8 type, Reader& r);    // server: C_* world messages
void onServerMessage(u8 type, Reader& r);             // client: S_* world messages
void peerGone(Peer& p);                               // server: its players go, its other entities pass to the server
void entityFrame(Entity& e);                          // NetObject::update: remote entities follow the network
bool ownsHere(const Entity& e);
int replicatedCount();
double meanDelay();

// LAN and router (net_util.cpp)
struct LanBeacon {
  intptr_t tx = -1, rx = -1;
  double nextAnnounce = 0;
  std::vector<LanGame> found;
  ~LanBeacon();
  bool announce(const json& info);      // call every frame while hosting (sends every 1.5 s)
  bool listen();                        // bind the discovery port (false: taken)
  void poll();
};
struct PortMapper {
  struct Shared;
  std::shared_ptr<Shared> sh;
  void start(int port);                 // asks the router on its own thread
  void stop();
  std::vector<std::string> takeLog();
  ~PortMapper() { stop(); }
};
std::string localAddress();             // this machine on the home network ("" if none)
bool enetUp();
void enetDown();

}  // namespace kosmos::net
