// net_rpc.cpp: remote procedure calls and entity events. Main thread only.
//  RPCs are registered by name (C++ now, the scripting layer later) with who may call them (the server only, any
//  client, or a client for entities it owns), reliable or not, and a per-client rate limit. On the wire a call is its
//  name's 32-bit hash (both sides hash the same names), the entity, and its arguments as msgpack JSON or raw bytes.
//  Clients' calls go to the server, which checks them and runs them, or passes them on (to one client, all, or the
//  others). Entity events go to the entity's Behaviour::netEvent on every machine that has the entity (interest
//  management decides which clients do); the sender runs its own copy at once.
//  The design follows Godot's SceneRPCInterface (modules/multiplayer: rpc_config authority/any_peer, call_local,
//  reliable/unreliable); the code is Kosmos's own.
//  Wire: C_RPC [kind 0 rpc / 1 event][target svar][hash u32 | name][entity var][args 0 none / 1 msgpack / 2 bytes][blob]
//        S_RPC [kind][from u8][hash u32 | name][entity var][args][blob]
#include <enet/enet.h>

#include "net_internal.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }

static u32 rpcHash(std::string_view s) {   // FNV-1a
  u32 h = 2166136261u;
  for (char c : s) h = (h ^ (u8)c) * 16777619u;
  return h;
}
struct RpcReg {
  std::string name;
  RpcFn fn;
  RpcOptions o;
  int module = 0;
  std::weak_ptr<int> alive;
};
static std::unordered_map<u32, RpcReg> g_rpcs;
static std::unordered_map<std::string, RpcOptions> g_eventOpts;
static std::unordered_map<u64, Bucket> g_buckets;   // (peer, hash) -> calls allowed
struct Seen {
  double t;
  int from;
  u32 entity;
  std::string name, args;
};
static std::deque<Seen> g_events;   // the last events delivered here (net.events)
static json g_echo;                 // net.rpctest

void rpcReset() { g_buckets.clear(); }

void rpcRegister(const std::string& name, RpcFn fn, RpcOptions o) {
  u32 h = rpcHash(name);
  auto it = g_rpcs.find(h);
  if (it != g_rpcs.end() && it->second.name != name) {
    KERR("net: RPC '%s' has the same hash as '%s': rename one", name.c_str(), it->second.name.c_str());
    return;
  }
  RpcReg r{name, std::move(fn), o, currentModule(), {}};
  if (r.module) {   // dropped with its module: its update hooks go, and with them this token
    auto tok = std::make_shared<int>(0);
    r.alive = tok;
    engine().addUpdateHook([tok](double) {});
  }
  g_rpcs[h] = std::move(r);
}
void rpcUnregister(const std::string& name) { g_rpcs.erase(rpcHash(name)); }
void eventOptions(const std::string& name, RpcOptions o) { g_eventOpts[name] = o; }

static const RpcReg* findRpc(u32 h) {
  auto it = g_rpcs.find(h);
  if (it == g_rpcs.end() || (it->second.module && it->second.alive.expired())) return nullptr;
  return &it->second;
}
static void callLocal(const RpcReg& r, int from, u32 entity, const json& args, const std::vector<u8>& bin) {
  NetCall c{r.name, from, entity, args, bin};
  try {
    r.fn(c);
  } catch (std::exception& e) {
    KWARN("net: RPC %s failed: %s", r.name.c_str(), e.what());
  }
}
static void deliverEvent(const NetCall& c) {
  g_events.push_back({nowSeconds(), c.from, c.entity, c.name, c.args.is_null() ? std::string() : c.args.dump().substr(0, 200)});
  if (g_events.size() > 32) g_events.pop_front();
  Entity* e = sc().get(c.entity);
  Script* s = e ? e->get<Script>() : nullptr;
  const Behaviour* b = s ? findBehaviour(s->behaviour) : nullptr;
  if (b && b->netEvent) {
    try {
      b->netEvent(sc(), *e, *s, c);
    } catch (std::exception& ex) {
      KWARN("net: event %s on %s failed: %s", c.name.c_str(), e->name.c_str(), ex.what());
    }
  }
}

// [hash|name][entity][args]
static void writeBody(Writer& w, u8 kind, u32 hash, const std::string& name, u32 entity, const json* args, const std::vector<u8>* bin) {
  if (kind == 0) w.u32_(hash);
  else w.str(name);
  w.var(entity);
  if (bin) {
    w.u8_(2);
    w.blob(*bin);
  } else if (args && !args->is_null() && !(args->is_object() && args->empty())) {
    w.u8_(1);
    w.blob(json::to_msgpack(*args));
  } else w.u8_(0);
}
static bool readArgs(Reader& r, json& args, std::vector<u8>& bin, bool fromClient) {
  u8 k = r.u8_();
  size_t n = (size_t)Reader(r).var();
  if (fromClient && n > 64 * 1024) return false;   // (a client's arguments: at most 64 KB)
  if (k == 1) {
    args = json::from_msgpack(r.blob(), true, false);
    if (args.is_discarded()) return false;
  } else if (k == 2) bin = r.blob();
  else args = json::object();
  return r.ok;
}

static bool allowed(int peer, u32 hash, float perSecond) {   // a token bucket per client and name
  return g_buckets[(u64)peer << 32 | hash].take(perSecond, std::max(1.f, perSecond));
}

// server: send to the clients that have this entity (and are in the world)
static void toHolders(u32 entity, int ch, const Writer& w, int except) {
  for (auto& p : S().peers) {
    if (p.state != 2 || p.id == except) continue;
    auto it = p.ghosts.find(entity);
    bool has = it != p.ghosts.end() ? it->second.state == 1 : !sc().get(entity) || !sc().get(entity)->get<NetObject>();
    if (has) sendTo(p.peer, ch, w);
  }
}

// ---- sending ----------------------------------------------------------------------------------------------------------
static void countRpc(bool out, const std::string& name, size_t bytes) {
  auto& m = out ? S().rpcOut : S().rpcIn;
  if (m.size() > 512 && !m.count(name)) return;   // (a flood of made-up names is not kept)
  MsgCount& c = m[name];
  c.msgs++;
  c.bytes += bytes;
}
static bool send(int target, u8 kind, const std::string& name, u32 entity, const json* args, const std::vector<u8>* bin, bool reliable) {
  State& st = S();
  u32 h = rpcHash(name);
  int ch = reliable ? CH_WORLD : CH_UNREL;
  if (st.role == NetRole::Client) {
    if (st.cstate != 3) return false;
    Writer w(C_RPC);
    w.u8_(kind);
    w.svar(target);
    writeBody(w, kind, h, name, entity, args, bin);
    toServer(ch, w);
    countRpc(true, name, w.b.size());
    return true;
  }
  Writer w(S_RPC);
  w.u8_(kind);
  w.u8_(0);
  writeBody(w, kind, h, name, entity, args, bin);
  if (st.role == NetRole::Off) return true;
  countRpc(true, name, w.b.size());
  if (kind == 1) toHolders(entity, ch, w, -1);
  else if (target > 0) {
    Peer* p = peerById(target);
    if (!p || p->state != 2) return false;
    sendTo(p->peer, ch, w);
  } else broadcast(ch, w);
  return true;
}

bool rpc(int target, const std::string& name, const json& args, u32 entity) {
  State& st = S();
  const RpcReg* r = findRpc(rpcHash(name));
  bool server = st.role != NetRole::Client;   // (offline, this machine is the server)
  if (server && target == 0) {
    if (!r) return false;
    callLocal(*r, 0, entity, args, {});
    return true;
  }
  if (r && r->o.callLocal && (target == RPC_ALL || (!server && target == st.me))) callLocal(*r, server ? 0 : st.me, entity, args, {});
  return send(target, 0, name, entity, &args, nullptr, r ? r->o.reliable : true);
}
bool rpcBinary(int target, const std::string& name, const std::vector<u8>& args, u32 entity) {
  State& st = S();
  const RpcReg* r = findRpc(rpcHash(name));
  bool server = st.role != NetRole::Client;
  if (server && target == 0) {
    if (!r) return false;
    callLocal(*r, 0, entity, json(), args);
    return true;
  }
  if (r && r->o.callLocal && target == RPC_ALL) callLocal(*r, server ? 0 : st.me, entity, json(), args);
  return send(target, 0, name, entity, nullptr, &args, r ? r->o.reliable : true);
}
bool sendEvent(u32 entity, const std::string& name, const json& args, bool reliable) {
  State& st = S();
  if (!sc().get(entity)) return false;
  deliverEvent(NetCall{name, st.role == NetRole::Client ? (int)st.me : 0, entity, args, {}});
  if (st.role == NetRole::Off) return true;
  return send(0, 1, name, entity, &args, nullptr, reliable);
}

// ---- receiving --------------------------------------------------------------------------------------------------------
void onRpc(Peer* from, Reader& r) {
  State& st = S();
  u8 kind = r.u8_();
  int target = 0, sender = 0;
  if (from) target = (int)r.svar();
  else sender = r.u8_();
  u32 h = 0;
  std::string name;
  if (kind == 0) h = r.u32_();
  else name = r.str().substr(0, 128);
  u32 entity = (u32)r.var();
  json args;
  std::vector<u8> bin;
  if (!readArgs(r, args, bin, from != nullptr) || !r.ok) {
    if (from) st.rejected++;
    return;
  }
  {
    const RpcReg* rr = kind == 0 ? findRpc(h) : nullptr;
    countRpc(false, kind == 1 ? "event:" + name : rr ? rr->name : strf("#%08x", h), (size_t)(r.e - r.p) + 8);
  }
  if (!from) {   // client: from the server (which checked the sender)
    if (kind == 1) deliverEvent(NetCall{name, sender, entity, args, bin});
    else if (const RpcReg* reg = findRpc(h)) callLocal(*reg, sender, entity, args, bin);
    return;
  }
  // server: a client's call
  Entity* e = entity ? sc().get(entity) : nullptr;
  auto* no = e ? e->get<NetObject>() : nullptr;
  if (kind == 1) {
    auto oi = g_eventOpts.find(name);
    RpcOptions o = oi != g_eventOpts.end() ? oi->second : RpcOptions{RpcFrom::Owner, true, false, 60};
    bool ok = e && (o.from == RpcFrom::AnyPeer || (no && no->owner == from->id));
    if (!ok || !allowed(from->id, rpcHash(name), o.perSecond)) {
      st.rejected++;
      return;
    }
    deliverEvent(NetCall{name, from->id, entity, args, bin});
    Writer w(S_RPC);
    w.u8_(1);
    w.u8_(from->id);
    writeBody(w, 1, 0, name, entity, &args, bin.empty() ? nullptr : &bin);
    toHolders(entity, o.reliable ? CH_WORLD : CH_UNREL, w, from->id);
    return;
  }
  const RpcReg* reg = findRpc(h);
  if (!reg) return;   // (not registered here: a different build, or a name for clients only)
  bool ok = reg->o.from == RpcFrom::AnyPeer || (reg->o.from == RpcFrom::Owner && no && no->owner == from->id);
  if (!ok || !allowed(from->id, h, reg->o.perSecond)) {
    st.rejected++;
    KWARN("net: %s may not call %s (or calls it too often)", from->name.c_str(), reg->name.c_str());
    return;
  }
  if (target == 0 || target == RPC_ALL || target == RPC_OTHERS) callLocal(*reg, from->id, entity, args, bin);
  if (target == 0) return;
  Writer w(S_RPC);   // passed on
  w.u8_(0);
  w.u8_(from->id);
  writeBody(w, 0, h, reg->name, entity, &args, bin.empty() ? nullptr : &bin);
  int ch = reg->o.reliable ? CH_WORLD : CH_UNREL;
  if (target > 0) {
    if (Peer* p = peerById(target); p && p->state == 2) sendTo(p->peer, ch, w);
  } else broadcast(ch, w, from->id);
}

// ---- built-in calls and test commands ---------------------------------------------------------------------------------
// console arguments: JSON, or key=value words (numbers and true/false understood; the console strips quotes)
static json argsFrom(const std::vector<std::string>& a, size_t from) {
  if (a.size() <= from) return json::object();
  std::string all;
  for (size_t i = from; i < a.size(); i++) all += (i > from ? " " : "") + a[i];
  json j = json::parse(all, nullptr, false);
  if (!j.is_discarded() && j.is_object()) return j;
  j = json::object();
  for (size_t i = from; i < a.size(); i++) {
    auto eq = a[i].find('=');
    if (eq == std::string::npos) {
      j["text"] = j.value("text", std::string()) + (j.contains("text") ? " " : "") + a[i];
      continue;
    }
    std::string k = a[i].substr(0, eq), v = a[i].substr(eq + 1);
    json pv = json::parse(v, nullptr, false);
    j[k] = pv.is_discarded() ? json(v) : pv;
  }
  return j;
}

void registerRpcCommands() {
  rpcRegister("net.config", [](const NetCall& c) {   // the server's tick and movement mode changed
    if (S().role != NetRole::Client) return;
    S().tickRate = c.args.value("tick", S().tickRate);
    setServerMovement(c.args.value("movement", std::string("server")) == "server");
  }, {RpcFrom::Server, true, false, 10});
  rpcRegister("net.echo", [](const NetCall& c) { rpc(c.from, "net.echo.reply", c.args); }, {RpcFrom::AnyPeer, true, false, 200});
  rpcRegister("net.echo.reply", [](const NetCall& c) {
    double t = c.args.value("t", 0.0);
    double ms = (nowSeconds() - t) * 1000.0;
    g_echo["replies"] = g_echo.value("replies", 0) + 1;
    g_echo["lastMs"] = ms;
    g_echo["sumMs"] = g_echo.value("sumMs", 0.0) + ms;
    g_echo["meanMs"] = g_echo["sumMs"].get<double>() / g_echo["replies"].get<int>();
    g_echo["maxMs"] = std::max(g_echo.value("maxMs", 0.0), ms);
  }, {RpcFrom::Server, true, false, 200});
  registerCommand("net.rpctest", "net.rpctest [n|result]: (client) n echo RPCs to the server and back; result: round-trip times", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "result") return g_echo.is_null() ? json{{"error", "nothing yet"}} : g_echo;
    if (S().role != NetRole::Client || S().cstate != 3) return json{{"error", "join a game first"}};
    int n = a.size() > 1 ? std::max(1, std::stoi(a[1])) : 1;
    g_echo = json::object();
    g_echo["sent"] = n;
    for (int i = 0; i < n; i++) rpc(0, "net.echo", {{"t", nowSeconds()}, {"i", i}});
    return g_echo;
  });
  registerCommand("net.rpc", "net.rpc <target: 0 server|peer|all|others> <name> [args: JSON or key=value...]: call a registered RPC", [](auto& a) -> json {
    if (a.size() < 3) {
      json names = json::array();
      for (auto& [h, r] : g_rpcs) names.push_back(r.name);
      return json{{"registered", names}};
    }
    int target = a[1] == "all" ? RPC_ALL : a[1] == "others" ? RPC_OTHERS : std::stoi(a[1]);
    return json{{"sent", rpc(target, a[2], argsFrom(a, 3))}};
  });
  registerCommand("net.event", "net.event <entity> <name> [args: JSON or key=value...]: an entity event (Behaviour::netEvent everywhere the "
                  "entity is)", [](auto& a) -> json {
    if (a.size() < 3) return json{{"error", "net.event <entity> <name> [args]"}};
    return json{{"sent", sendEvent((u32)std::stoul(a[1]), a[2], argsFrom(a, 3))}};
  });
  registerCommand("net.events", "the last entity events delivered on this machine", [](auto&) {
    json r = json::array();
    for (auto& e : g_events) r.push_back({{"t", e.t}, {"from", e.from}, {"entity", e.entity}, {"name", e.name}, {"args", e.args}});
    return r;
  });
}

}  // namespace kosmos::net
