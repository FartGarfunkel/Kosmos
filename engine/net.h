// net.h: multiplayer. ENet over UDP, server-authoritative.
//  - Sessions: a listen server (the host plays too: `net.host`), a dedicated server (`kosmos --server`), clients
//    (`net.join addr`). Every Player entity is a network player, so split-screen players on one machine are separate
//    players. LAN games announce themselves by UDP broadcast (`net.lan`); a host can ask its router for the port (UPnP).
//  - Replication: a client that joins gets the scene (Scene::save, msgpack + deflate; terrain edit logs and grids are in
//    it), then a stream of changes: entities spawned and destroyed, component fields changed (reflection, binary),
//    terrain edits (SdfEdit) and grid voxels in the server's order, and transform snapshots of moving entities at the
//    tick rate (delta-compressed against the last snapshot the client acknowledged, only entities near its players).
//    Clients draw remote entities a little in the past, between two snapshots (NetInterp).
//  - Ownership: NetObject says which machine simulates an entity (runs its behaviours). Players are owned by their
//    client; everything else by the server. Behaviours of entities another machine owns do not run here
//    (Engine::simulates).
//  - Movement (netcode v2): a player whose behaviour has a NetMover ("Character" does) moves from input commands at a
//    fixed tick (net.set tick, 60 Hz). Its machine runs each command at once (prediction) and sends it with the few
//    before it (unreliable, redundant); the server runs the same commands (authority) and answers with where that
//    left the player; the client goes back there and replays the commands the server has not seen yet, easing out
//    small differences. `net.set movement client` brings back client-authoritative movement with a speed check.
//  - Interest management (Torque-style ghosting): each client gets only the entities near its players (or always
//    relevant ones), spawned when they come into scope and removed when they leave it; spawns, field changes and
//    transforms share a per-client bandwidth budget, highest priority first (near, in view, moving, important,
//    waiting long), so thousands of entities and many clients degrade by updating far things less often.
//  - Lag compensation: the server keeps ~1 s of where every replicated body and character was, and rewinds rays to
//    what a client saw when it acted (net::rewindRaycast).
//  - RPCs: named calls between machines (net::rpc), and per-entity events delivered to Behaviour::netEvent.
//  - net.sim <lag> <jitter> <loss> simulates a bad network on this machine; the Network panel draws a net graph.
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
  float priority = 0;         // how much clients care (0..1; 0 = automatic: players and vehicles 0.75, others 0)
  bool ownerOnly = false;     // only its owner gets it (and the server): inventories, private state
  void update(Scene&, double dt) override;   // a remote entity follows the network (interpolated, physics proxies)
};

// ---- commands: one tick of a player's input -------------------------------------------------------------------------
// Built from the input actions at the network tick on the player's machine, run there at once (prediction) and on
// the server (authority). Buttons are the actions in net::commandButtons() (held at any moment of the tick).
struct NetCmd {
  u32 seq = 0;                // per entity, counting up
  vec2 move{0};               // -1..1: x right, y forward (move_* actions; a vehicle: steer, throttle)
  dquat view{1, 0, 0, 0};     // where the body faces, in its parent's frame: the player's own to say (like view angles)
  float pitch = 0;            // view pitch (radians)
  u32 buttons = 0, prev = 0;  // held this tick / in the command before (the receiver fills prev)
  double viewT = 0;           // server time of what the player saw of others (lag compensation)
  bool down(const char* button) const;      // held this tick
  bool pressed(const char* button) const;   // went down this tick
  void set(const char* button, bool on);
};
// Moves the entities of one Script behaviour from commands. `step` runs one tick: on the player's machine (also again
// when it replays after a correction) and on the server, so it must read nothing but the command and the world (no
// input, no randomness). `gather` (optional) adds to a command what the actions don't say (the default takes move
// from the move_* actions, view from the entity's rotation and pitch from Script props "pitch").
// The engine's "Character" registers one; a game's own player behaviour registers its own to be predicted.
// Movers whose motion the physics step makes (vehicles: step() only hands the command to the body) add `sample` and
// `reconcile`: the server acknowledges with sample()'s state (with the command it belongs to), and the client, instead
// of rewinding and replaying, compares it with what it had for that command and eases its body toward it. Their
// entities are drawn where their bodies are (the predictor leaves the entity's pose alone).
struct NetMoverState {
  u32 seq = 0;                // the command this state follows (0: the last one run)
  dvec3 pos{0};
  dquat rot{1, 0, 0, 0};
  vec3 vel{0}, angVel{0};
  std::vector<float> extra;   // the mover's own state (a vehicle: engine rpm, gear, clutch, wheel spins), at most 32
};
struct NetMover {
  std::string behaviour;
  std::function<void(Scene&, Entity&, Script&, const NetCmd&, float dt)> step;
  std::function<void(Entity&, Script&, NetCmd&)> gather;
  std::function<bool(Entity&, NetMoverState&)> sample;
  std::function<void(Entity&, const NetMoverState& server)> reconcile;
};

// a remote call or an entity event as it arrives
struct NetCall {
  std::string name;
  int from = 0;               // the peer that sent it (0 = the server)
  u32 entity = 0;             // entity events: the entity
  json args;                  // JSON arguments (msgpack on the wire), or
  std::vector<u8> bin;        // compact binary arguments
};
enum class RpcFrom : u8 { Server, AnyPeer, Owner };   // who may call it (Owner: clients, for entities they own)
struct RpcOptions {
  RpcFrom from = RpcFrom::Server;   // clients may call it only when opted in: AnyPeer, or Owner (with an entity of theirs)
  bool reliable = true;       // reliable (ordered with world changes) or unreliable (may be lost; never late)
  bool callLocal = false;     // a call to everyone also runs here
  float perSecond = 120;      // server: calls per second a client may make (more are dropped)
};
using RpcFn = std::function<void(const NetCall&)>;

// lag compensation: what a rewound ray hit
struct NetRewindHit {
  u32 entity = 0;             // 0 = the static world (terrain, static grids) or nothing
  dvec3 pos{0};
  vec3 normal{0};
  double dist = 0;
  double at = 0;              // the server time it was evaluated at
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
  std::string address, name, host, version, motd;
  int port = 0, players = 0, maxPlayers = 0, proto = 0;
  bool dedicated = false, password = false;
  double seenAt = 0;
};

// hosting: the router is asked to forward the port (TCP and UDP) unless upnp is off; the TCP relay listens on the same
// port; a taken port moves up to 9 ports on. Password, message of the day and max players are announced over LAN.
struct HostOptions {
  int port = NET_DEFAULT_PORT;
  bool upnp = true;                // ask the router (UPnP IGD; IPv6 pinholes too)
  bool tcp = true;                 // also listen for TCP on the port (players whose network drops incoming UDP)
  bool lan = true;                 // announce the game on the local network (off: only those given the address find it)
  bool dedicated = false;
  std::string password, motd;      // empty: none
  int maxPlayers = 16;
};
// joining: UDP first; TCP alongside after tcpAfter seconds (the first to answer is kept, UDP when both do)
struct JoinOptions {
  std::string address;             // "host", "host:port", "kosmos://host:port"
  std::string password;
  double timeout = 15;             // seconds to reach the host
  double quiet = 25, cap = 300;    // once it answers: give up after this long without a word / in all (big worlds)
  double tcpAfter = 0;             // TCP alongside UDP from the start, as DokuQuest (< 0: never)
  bool tcpOnly = false;            // tests: straight over TCP
  bool testUdpLost = false;        // tests: the UDP attempt goes nowhere (a network that drops UDP from outside)
};
struct JoinProgress {
  int stage = 0;                   // 0 not joining, 1 reaching the host, 2 saying hello, 3 the world, 4 in (terrain may still stream)
  double done = 0, total = 0;      // bytes of the world (then of the terrain logs) received / expected
  float fraction = 0;              // 0..1
  bool overTcp = false;
  std::string text;                // "Downloading the world: 1.2 MB of 4.0 MB"
};

namespace net {
bool host(int port = NET_DEFAULT_PORT, bool upnp = true, bool dedicated = false);   // starts play if needed
bool host(const HostOptions& o);
HostOptions& hostOptions();                      // the session's (password, motd, max players: changeable while hosting)
bool join(const std::string& address);           // "host", "host:port"
bool join(const JoinOptions& o);
JoinProgress joinProgress();                     // for a joining screen (game UI) and the Network panel
std::vector<std::string> routerLog();            // what the router, the relay and the network checks said
void leave(const std::string& why = "left");
bool kick(const std::string& who, const std::string& reason = "kicked by the host");   // peer id or player name
NetRole role();
bool inSession();                                // hosting, or joined with the world loaded
u8 localPeer();                                  // 0 on the server
// a client hands an entity it drove back to the server (a car got out of): not ours from now on, drawn from the
// server's snapshots again (the old ones are dropped; the server's say on the owner doesn't reach what we own)
void giveBack(u32 entity);
std::vector<NetPlayer> players();
json status();
std::vector<LanGame> lanGames();                 // starts listening on first use; games heard in the last 5 s
void poll(int waitMs = 0);                       // service the network now (the dedicated server waits in here)

// commands and movement
void registerMover(NetMover m);                  // replaces one for the same behaviour; dropped with its module
const NetMover* moverFor(const std::string& behaviour);
bool movesFromCommands(const Entity& e);         // the network drives its movement (the behaviour should only look)
void setServerMovement(bool on);                 // server-authoritative movement (default) or client (+ speed check)
std::vector<std::string>& commandButtons();      // action names; bit i of NetCmd::buttons (max 32)
int buttonBit(const std::string& action);        // -1 if not a command button
double tickRate();                               // the command tick (Hz)

// interest management (server): a filter over the default (distance, owner, radius < 0 = always):
// return 1 = this client always gets it, -1 = never, 0 = the default rule
void setVisibility(std::function<int(const Entity&, int peer)> fn);

// lag compensation (server). The ray (origin, dir in the active physics frame) is tested against where replicated
// characters (capsules), bodies (their shapes) and vehicles (chassis boxes) were when `peer` acted, and against the
// static world as it is now. ignore: an entity (and its children) not to hit, e.g. the shooter.
bool rewindRaycast(int peer, dvec3 origin, dvec3 dir, double maxDist, NetRewindHit& hit, u32 ignore = 0);
bool rewindRaycastAt(double serverT, dvec3 origin, dvec3 dir, double maxDist, NetRewindHit& hit, u32 ignore = 0);
double viewTime(int peer);                       // the server time `peer` last saw (now, for the server itself)
bool rewoundPose(u32 entity, double serverT, dvec3& pos, dquat& rot);   // where it was then (the active physics frame)
double serverTime();                             // the server's clock (on a client: its estimate)

// RPCs: string-keyed, usable from C++ now and from scripting later. target: 0 = the server, a peer id, or
// RPC_ALL / RPC_OTHERS. A server calling the server, or a call with callLocal, runs here directly.
constexpr int RPC_ALL = -1, RPC_OTHERS = -2;
void rpcRegister(const std::string& name, RpcFn fn, RpcOptions o = {});   // dropped with its module
void rpcUnregister(const std::string& name);
bool rpc(int target, const std::string& name, const json& args = json::object(), u32 entity = 0);
bool rpcBinary(int target, const std::string& name, const std::vector<u8>& args, u32 entity = 0);
// Entity events: delivered to the entity's Behaviour::netEvent on every machine that has the entity (the sender
// too). Clients may send events for entities they own (or any, for names opened with eventOptions).
bool sendEvent(u32 entity, const std::string& name, const json& args = json::object(), bool reliable = true);
void eventOptions(const std::string& name, RpcOptions o);

// net.sim: added round-trip lag (ms), jitter (ms) and loss (0..1) on this machine's traffic
void simulate(double lagMs, double jitterMs, double loss);

// ---- authority (server): what clients may do beyond their own entities ----
// Clients may create entities whose components are all in this list (players always; default: Script, NetObject,
// RigidBody, Grid, MeshRenderer, Light, AudioSource, PrefabLink), at most `spawnCap` live per client.
std::vector<std::string>& clientSpawnable();
// What a client's OWN PLAYER may carry (every client makes its player): the list above plus what engine systems put on
// players (kits: Health, Inventory, Equipment, Stats; CameraRig, Animator...). Subsystems add their types at registration.
std::vector<std::string>& playerSpawnable();
void setSpawnFilter(std::function<bool(int peer, const json& entity)> fn);   // final say on a client's spawn
// May this client change this component of an entity it does not own? (default: never)
void setPatchFilter(std::function<bool(int peer, const Entity& e, const std::string& component)> fn);
// Components the server decides even on entities a client owns (anti-cheat; the kits add Health, Inventory, Equipment
// and Stats). A client never sends field changes for them (the server would refuse them) and its player's spawn cannot
// set them: it asks the server through RPCs ("kits.op") and gets the server's values back as field patches. The
// server's onPlayerArrive hooks give a client's new player its values (the kits: the project's player template and the
// player's record).
std::vector<std::string>& serverOwned();
bool isServerOwned(const std::string& component);
// server: a client's player entity has arrived (its spawn, or the kept entity of a reconnect: resumed = true).
// local: its split-screen index on that machine; record: its saved record (null if none). Dropped with its module.
using PlayerArriveFn = std::function<void(int peer, int local, Entity& player, const json& record, bool resumed)>;
void onPlayerArrive(const std::string& name, PlayerArriveFn fn);
// server: this machine moved a client's entity on purpose (a respawn, a teleport): its machine puts it there too, and
// the movement checks start again from there (states it sent before it heard are ignored)
void place(u32 entity);
// server: the scene is about to be replaced (the host loads a save) / was replaced. Before: every client's players are
// written to their records (players the save never saw keep what they carry). After: the save's copies of client players
// go and every client gets the world again; its players come back from their records, which a save holding them put
// back as they were then (no duplicating items by loading).
void beforeWorldReplace();
void afterWorldReplace();

// ---- player records (server): each player's saved state, by name, tied to their install's identity key ----
// Kept when they leave (and every 30 s), handed back when they come back: their machine spawns them where they were,
// with their Script props, and game hooks restore the rest. Saved in user()/netplayers/<world>.json; playerRecords()
// / setPlayerRecords() let a world save carry them instead. Split-screen players 2-4 of a machine have records of
// their own ("name+2".."name+4", same identity) and come back after a drop like player 1.
using PlayerSaveFn = std::function<void(const Entity& player, json& record)>;   // server: add game data to the record
using PlayerLoadFn = std::function<void(Entity& player, const json& record)>;   // the player's machine: restore it
void addPlayerRecordHook(const std::string& name, PlayerSaveFn save, PlayerLoadFn load);   // dropped with its module
json playerRecords();
void setPlayerRecords(const json& all);
json playerRecord(const std::string& name);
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
