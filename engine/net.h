// net.h: multiplayer. ENet over UDP, server-authoritative.
//  - Sessions: a listen server (the host plays too: `net.host`), a dedicated server (`kosmos --server`), clients
//    (`net.join addr`). Every Player entity is a network player, so split-screen players on one machine are separate
//    players. LAN games announce themselves by UDP broadcast (`net.lan`); a host can ask its router for the port (UPnP).
//  - Replication: a client that joins gets the scene (Scene::save, msgpack + deflate; terrain edit logs and grids are in
//    it), then a stream of changes: entities spawned and destroyed, component fields changed (reflection, binary),
//    terrain edits (SdfEdit) and grid voxels in the server's order, and transform snapshots of moving entities at the
//    tick rate (delta-compressed against the last snapshot the client acknowledged, only entities near its players).
//    Clients draw remote entities a little in the past, between two snapshots (NetInterp).
//  - Ownership: NetObject says which machine simulates an entity (runs its behaviours, sends its transform). Players
//    are owned by their client (client-authoritative movement, the server checks the speed); everything else by the
//    server. Behaviours of entities another machine owns do not run here (Engine::simulates).
// The wire format and the message list are at the top of net.cpp.
#pragma once
#include "scene.h"

namespace kosmos {

constexpr int NET_DEFAULT_PORT = 25600;     // the game (UDP)
constexpr int NET_DISCOVERY_PORT = 25601;   // LAN announcements (UDP broadcast)

// Marks an entity for replication and says which machine simulates it. The network adds it by itself to entities
// spawned during a session and to players, props, grids and scripted entities when a session starts; add it in the
// inspector to anything else that should replicate (otherwise only its creation and removal do).
struct NetObject : Component {
  static constexpr const char* TYPE = "NetObject";
  const char* typeName() const override { return TYPE; }
  int owner = 0;              // the peer that simulates it: 0 = the server, 1.. = a client
  bool transform = true;      // stream its transform in snapshots when it moves
  bool fields = true;         // send its components' field changes
  float radius = 0;           // interest radius (m): 0 = the session's default, < 0 = every client, always
  void update(Scene&, double dt) override;   // a remote entity follows the network (interpolated, physics proxies)
};
// NetObject, the net.* commands, the Network editor panel and the network's per-frame hook (one call in Engine::init)
void registerNetComponents();

enum class NetRole : u8 { Off, Host, Client };   // Host: a listen server or a dedicated server

struct NetPlayer {          // a player in the session
  u8 peer = 0;              // the machine: 0 = the server
  int local = 0;            // its split-screen index on that machine
  u32 entity = 0;
  std::string name;
  float ping = 0;           // round trip, ms
};

struct LanGame {            // a game heard on the local network
  std::string address, name, host, version;
  int port = 0, players = 0, maxPlayers = 0, proto = 0;
  bool dedicated = false;
  double seenAt = 0;
};

namespace net {
bool host(int port = NET_DEFAULT_PORT, bool upnp = false, bool dedicated = false);   // starts play if needed
bool join(const std::string& address);           // "host", "host:port", "[v6addr]:port"
void leave(const std::string& why = "left");
bool kick(const std::string& who, const std::string& reason = "kicked by the host");   // peer id or player name
NetRole role();
bool inSession();                                // hosting, or joined with the world loaded
u8 localPeer();                                  // 0 on the server
std::vector<NetPlayer> players();
json status();
std::vector<LanGame> lanGames();                 // starts listening on first use; games heard in the last 5 s
void poll(int waitMs = 0);                       // service the network now (the dedicated server waits in here)
}  // namespace net

int runServer();            // the dedicated server's loop (net_server.cpp): fixed tick, stdin console; exit code

// ---- building blocks ------------------------------------------------------------------------------------------------
// The other side's clock against ours, from the send times on its packets: the quickest packets say it best (a late
// one only says it was late); drifts down slowly in case the quickest was a fluke. (DokuQuest's NetClock.)
struct NetClock {
  double off = 0;           // their clock - ours (minus the quickest one-way trip)
  bool known = false;
  void heard(double theirT, double ourNow) {
    double o = theirT - ourNow;
    if (!known || o > off + 2 || o < off - 2) off = o, known = true;
    else if (o > off) off = o;
    else off += (o - off) * 0.002;
  }
};

// Snapshot interpolation for one remote entity (DokuQuest's net_interp, in doubles and quaternions). Samples carry the
// time they were true on the sender's clock; the view is drawn a little in the past, between two real places. The
// delay follows how late samples have been coming (gap + mean lateness + 2.5 sigma, 0.05..0.75 s, eased); with nothing
// new it goes on the way it was going for 0.35 s and then slows; a jump of more than 8 m + 12 m/s is a teleport; a
// correction from a late sample is eased out over ~0.2 s. Positions are in the entity's parent frame.
struct NetInterp {
  struct Sample { double t; dvec3 p; dquat q; };
  std::vector<Sample> hist;
  double gap = 0.05, ageMean = -1, ageDev = 0, delay = 0.1, off = 0, offTarget = 0, viewAt = -1, lastRt = -1;
  bool offKnown = false;
  dvec3 corr{0}, vel{0};
  void reset();
  // t: when it was true (sender's clock); now: our clock; senderOff: sender's clock - ours (its NetClock::off)
  void push(double t, double now, double senderOff, dvec3 p, dquat q);
  bool eval(double rt, dvec3& p, dquat& q, dvec3* vel = nullptr) const;
  bool view(double now, dvec3& p, dquat& q);   // where to draw it now (call once per frame)
};

}  // namespace kosmos
