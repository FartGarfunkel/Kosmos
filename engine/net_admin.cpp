// net_admin.cpp: running a server (DokuQuest server_host.cpp's ban and op lists and server_sync.cpp's chat commands,
// grown up). Server side; main thread only.
//  - Bans: by identity (the install's key hash: a ban survives a new name), by name, and by address. A banned player
//    is turned away at hello with the reason. Mutes: their chat is dropped.
//  - Permissions: 0 player, 1 moderator (kick, mute), 2 admin (ban, pardon, tp, give, say, motd, max), 3 owner (op /
//    deop; nobody grants a level at or above their own unless they are the owner). Kept by identity.
//  - The lists live with the world (a world store's folder) or in user()/server/ (bans.json, ops.json).
//  - Chat: a line starting with "/" is a command, run with the sender's level; the answer goes to the sender only.
//  - Remote console: with a token set (--admin-token, KOSMOS_ADMIN_TOKEN or admin.token), a connected player may run
//    any console command through `net.rcon <token> <command>` (constant-time check; five wrong tokens in a minute and
//    the connection is closed). The live API itself stays on 127.0.0.1.
//  - Console / live API: admin.ban, admin.banip, admin.pardon, admin.op, admin.deop, admin.mute, admin.unmute,
//    admin.list, admin.tp, admin.give, admin.say, admin.msg, admin.motd, admin.max, admin.token.
#include <enet/enet.h>

#include "kits.h"
#include "net_internal.h"
#include "worldstore.h"

namespace kosmos::net {

static Scene& sc() { return engine().scene; }
static json g_bans, g_ops;   // bans {names:[], ids:[], ips:[], why:{}} · ops {"<idHash>": {"name", "level"}}
static std::string g_dir, g_token;
static std::unordered_map<int, std::deque<double>> g_rconFails;   // peer -> times of wrong tokens
static std::string g_rconResult;

static std::string low(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
static bool inList(const json& a, const std::string& s) {
  if (!a.is_array()) return false;
  for (auto& v : a)
    if (v.is_string() && low(v.get<std::string>()) == low(s)) return true;
  return false;
}
static void removeFrom(json& a, const std::string& s) {
  json o = json::array();
  for (auto& v : a)
    if (!(v.is_string() && low(v.get<std::string>()) == low(s))) o.push_back(v);
  a = o;
}
static std::string adminDir() { return world::isOpen() ? world::dir() : paths::userFile("server"); }
static void load() {
  std::string d = adminDir();
  if (d == g_dir && g_bans.is_object()) return;
  g_dir = d;
  if (!loadJson(d + "/bans.json", g_bans) || !g_bans.is_object()) g_bans = json::object();
  for (const char* k : {"names", "ids", "ips", "muted"})
    if (!g_bans.contains(k) || !g_bans[k].is_array()) g_bans[k] = json::array();
  if (!g_bans.contains("why") || !g_bans["why"].is_object()) g_bans["why"] = json::object();
  if (!loadJson(d + "/ops.json", g_ops) || !g_ops.is_object()) g_ops = json::object();
}
static void save() {
  std::error_code ec;
  std::filesystem::create_directories(g_dir, ec);
  saveJson(g_dir + "/bans.json", g_bans);
  saveJson(g_dir + "/ops.json", g_ops);
}
static Peer* peerNamed(const std::string& who) {
  for (auto& p : S().peers)
    if (p.state >= 1 && (std::to_string(p.id) == who || low(p.name) == low(who))) return &p;
  return nullptr;
}
static std::string ipOf(const std::string& address) {
  size_t c = address.rfind(':');
  return c == std::string::npos ? address : address.substr(0, c);
}
static std::string realIp(const Peer& p) { return ipOf(p.realAddress.empty() ? p.address : p.realAddress); }

int permLevel(const Peer& p) {
  load();
  auto it = g_ops.find(p.idHash);
  return it != g_ops.end() && it->is_object() ? std::clamp(it->value("level", 0), 0, 3) : 0;
}
bool isMuted(const Peer& p) {
  load();
  return inList(g_bans["muted"], p.idHash);
}
std::string banRefusal(const Peer& p) {
  load();
  std::string key;
  if (inList(g_bans["ids"], p.idHash)) key = p.idHash;
  else if (inList(g_bans["names"], p.name)) key = low(p.name);
  else if (inList(g_bans["ips"], realIp(p))) key = realIp(p);
  if (key.empty()) return "";
  std::string why = g_bans["why"].value(key, std::string());
  return "You are banned from this server" + (why.empty() ? std::string(".") : ": " + why);
}

// ---- what the commands do (shared by the console, chat commands and the remote console) ----------------------------
static std::string ban(const std::string& who, const std::string& why) {
  load();
  Peer* p = peerNamed(who);
  json rec = playerRecord(who);
  std::string id = p ? p->idHash : rec.is_object() ? rec.value("id", std::string()) : std::string();
  if (!inList(g_bans["names"], who)) g_bans["names"].push_back(low(p ? p->name : who));
  if (!id.empty() && !inList(g_bans["ids"], id)) g_bans["ids"].push_back(id);
  if (p && realIp(*p) != "127.0.0.1" && !inList(g_bans["ips"], realIp(*p))) g_bans["ips"].push_back(realIp(*p));
  if (!id.empty()) {   // (the name it was banned under -> its identity: pardon by that name finds it)
    if (!g_bans.contains("byName") || !g_bans["byName"].is_object()) g_bans["byName"] = json::object();
    g_bans["byName"][low(p ? p->name : who)] = id;
  }
  if (!why.empty()) {
    g_bans["why"][low(p ? p->name : who)] = why;
    if (!id.empty()) g_bans["why"][id] = why;
  }
  save();
  connLog("Banned " + who + (why.empty() ? "" : " (" + why + ")") + (id.empty() ? " (by name only: never seen here)" : ""));
  if (p) kick(std::to_string(p->id), why.empty() ? "You are banned from this server." : "You are banned from this server: " + why);
  return "Banned " + who;
}
static std::string pardon(const std::string& s) {
  load();
  json rec = playerRecord(s);
  std::string id = rec.is_object() ? rec.value("id", std::string()) : std::string();
  if (g_bans.contains("byName") && g_bans["byName"].contains(low(s))) {
    id = g_bans["byName"][low(s)].get<std::string>();
    g_bans["byName"].erase(low(s));
  }
  bool had = inList(g_bans["names"], s) || inList(g_bans["ips"], s) || inList(g_bans["ids"], s) || (!id.empty() && inList(g_bans["ids"], id));
  removeFrom(g_bans["names"], s), removeFrom(g_bans["ips"], s), removeFrom(g_bans["ids"], s);
  if (!id.empty()) removeFrom(g_bans["ids"], id), g_bans["why"].erase(id);
  g_bans["why"].erase(low(s));
  save();
  return had ? s + " may come back" : s + " wasn't banned";
}
static std::string setOp(const std::string& who, int level, int byLevel) {
  load();
  Peer* p = peerNamed(who);
  json rec = playerRecord(who);
  std::string id = p ? p->idHash : rec.is_object() ? rec.value("id", std::string()) : std::string();
  if (id.empty()) return "Nobody called " + who + " has played here";
  int had = g_ops.contains(id) ? g_ops[id].value("level", 0) : 0;
  if (byLevel < 3 && (level >= byLevel || had >= byLevel)) return "You can't change that player's level";
  if (level <= 0) g_ops.erase(id);
  else g_ops[id] = {{"name", p ? p->name : who}, {"level", std::clamp(level, 1, 3)}};
  save();
  static const char* names[] = {"a player", "a moderator", "an admin", "an owner"};
  connLog(strf("%s is now %s", who.c_str(), names[std::clamp(level, 0, 3)]));
  return strf("%s is now %s", who.c_str(), names[std::clamp(level, 0, 3)]);
}
static void tellPeer(Peer& p, const std::string& text) {
  Writer w(S_CHAT);
  w.str("server");
  w.str(text);
  sendTo(p.peer, CH_EVENT, w);
}
static Entity* playerEntityOf(const std::string& who) {
  Peer* p = peerNamed(who);
  for (auto& [id, e] : sc().entities())
    if (isPlayerEntity(*e)) {
      auto* n = e->get<NetObject>();
      if (p ? (n && n->owner == p->id && e->get<Script>()->props.value("local", 0) == 0) : low(e->name) == low(who)) return e.get();
    }
  return nullptr;
}
static std::string teleport(const std::string& who, const std::vector<std::string>& to) {
  Entity* e = playerEntityOf(who);
  if (!e) return "Nobody called " + who;
  dvec3 pos;
  if (to.size() >= 3) pos = dvec3(std::atof(to[0].c_str()), std::atof(to[1].c_str()), std::atof(to[2].c_str()));
  else if (to.size() == 1 || to.size() == 2) {   // next to a player or any entity by name (distance: the second word)
    Entity* t = playerEntityOf(to[0]);
    if (!t) t = sc().find(to[0]);
    if (!t) return "Nothing called " + to[0];
    if (t->parent != e->parent) sc().setParent(e->id, t->parent, false);
    double d = to.size() == 2 ? std::atof(to[1].c_str()) : 1.2;
    pos = t->pos + dvec3(d, 0.2, 0);
    if (Entity* f = sc().get(t->parent))
      if (Terrain* tr = f->get<Terrain>(); tr && tr->rt) pos = tr->rt->groundBelow(pos + tr->rt->upAt(pos) * 3.0) + tr->rt->upAt(pos) * 1.0;
  } else return "Usage: tp <name> <x y z | name [distance]>";
  e->pos = pos;
  if (Character* c = engine().character(e->id, false)) c->setPosition(pos), c->setVelocity(vec3(0));
  place(e->id);   // (a client's player: its machine puts it there)
  return strf("Moved %s to %.1f %.1f %.1f", who.c_str(), pos.x, pos.y, pos.z);
}

// a command line: words[0] is the command; level: the caller's permission (3 = this machine's console)
static std::string runAdmin(const std::vector<std::string>& a, int level, const std::string& by) {
  if (a.empty()) return "";
  std::string c = low(a[0]);
  auto rest = [&](size_t from) {
    std::string o;
    for (size_t i = from; i < a.size(); i++) o += (i > from ? " " : "") + a[i];
    return o;
  };
  auto need = [&](int l) { return level >= l; };
  if (c == "help")
    return "Commands: /list /msg <name> <text>" + std::string(level >= 1 ? " /kick <name> [why] /mute <name> /unmute <name>" : "") +
           (level >= 2 ? " /ban <name> [why] /banip <ip> /pardon <name|ip> /tp <name> <x y z|name> /give <name> <item> [n] /say <text> /motd <text> /max <n>" : "") +
           (level >= 3 ? " /op <name> [level 1-3] /deop <name>" : "");
  if (c == "list") {
    std::string o;
    for (auto& p : players()) o += (o.empty() ? "" : ", ") + p.name;
    return "Playing: " + (o.empty() ? std::string("nobody") : o);
  }
  if (c == "msg" || c == "tell") {
    if (a.size() < 3) return "Usage: /msg <name> <message>";
    Peer* p = peerNamed(a[1]);
    if (!p) return "Nobody called " + a[1];
    tellPeer(*p, "[" + by + " -> you] " + rest(2));
    return "[you -> " + p->name + "] " + rest(2);
  }
  if (c == "kick" && need(1)) {
    if (a.size() < 2) return "Usage: /kick <name> [reason]";
    Peer* p = peerNamed(a[1]);
    if (!p) return "Nobody called " + a[1];
    if (permLevel(*p) >= level && level < 3) return "You can't kick " + p->name;
    kick(std::to_string(p->id), a.size() > 2 ? rest(2) : "kicked by " + by);
    return "Kicked " + a[1];
  }
  if ((c == "mute" || c == "unmute") && need(1)) {
    if (a.size() < 2) return "Usage: /" + c + " <name>";
    Peer* p = peerNamed(a[1]);
    if (!p) return "Nobody called " + a[1];
    load();
    removeFrom(g_bans["muted"], p->idHash);
    if (c == "mute") g_bans["muted"].push_back(p->idHash);
    save();
    return (c == "mute" ? "Muted " : "Unmuted ") + p->name;
  }
  if (c == "ban" && need(2)) {
    if (a.size() < 2) return "Usage: /ban <name> [reason]";
    if (Peer* p = peerNamed(a[1]); p && permLevel(*p) >= level && level < 3) return "You can't ban " + p->name;
    return ban(a[1], rest(2));
  }
  if (c == "banip" && need(2)) {
    if (a.size() < 2) return "Usage: /banip <address>";
    load();
    if (!inList(g_bans["ips"], a[1])) g_bans["ips"].push_back(a[1]);
    save();
    for (auto& p : S().peers)
      if (realIp(p) == a[1]) kick(std::to_string(p.id), "You are banned from this server.");
    return "Banned " + a[1];
  }
  if (c == "pardon" && need(2)) return a.size() < 2 ? "Usage: /pardon <name|address>" : pardon(a[1]);
  if (c == "tp" && need(2)) return a.size() < 3 ? "Usage: /tp <name> <x y z | name>" : teleport(a[1], std::vector<std::string>(a.begin() + 2, a.end()));
  if (c == "give" && need(2)) {
    if (a.size() < 3) return "Usage: /give <name> <item> [n]";
    Entity* e = playerEntityOf(a[1]);
    if (!e) return "Nobody called " + a[1];
    int n = a.size() > 3 ? std::max(1, std::atoi(a[3].c_str())) : 1;
    return strf("Gave %s %d %s", a[1].c_str(), items::give(sc(), e->id, a[2], n), a[2].c_str());
  }
  if (c == "say" && need(2)) {
    Writer w(S_CHAT);
    w.str("[" + by + "]");
    w.str(rest(1).substr(0, 400));
    broadcast(CH_EVENT, w);
    return "Said it";
  }
  if (c == "motd" && need(2)) {
    if (a.size() > 1) S().hostOpts.motd = rest(1);
    return "Message of the day: " + S().hostOpts.motd;
  }
  if (c == "max" && need(2)) {
    if (a.size() > 1) S().hostOpts.maxPlayers = std::clamp(std::atoi(a[1].c_str()), 1, MAX_PEERS - 1);
    return strf("At most %d players", S().hostOpts.maxPlayers);
  }
  if ((c == "op" || c == "deop") && need(2)) {
    if (a.size() < 2) return "Usage: /" + c + " <name> [level]";
    return setOp(a[1], c == "deop" ? 0 : a.size() > 2 ? std::atoi(a[2].c_str()) : 1, level);
  }
  return level == 0 ? "Unknown command (try /help)" : "Unknown command, or not yours to use (try /help)";
}

bool chatCommand(Peer& p, const std::string& line) {
  if (line.empty() || line[0] != '/') return false;
  std::vector<std::string> a;
  std::string cur;
  for (char ch : line.substr(1) + " ")
    if (ch == ' ') {
      if (!cur.empty()) a.push_back(cur), cur.clear();
    } else cur += ch;
  std::string r = runAdmin(a, permLevel(p), p.name);
  KLOG("net: %s ran /%s -> %s", p.name.c_str(), line.c_str() + 1, r.c_str());
  if (!r.empty()) tellPeer(p, r);
  return true;
}

void registerAdmin() {
  if (const char* t = getenv("KOSMOS_ADMIN_TOKEN"); t && strlen(t) >= 8) g_token = t;
  {
    auto& args = engine().args;
    for (size_t i = 1; i + 1 < args.size(); i++)
      if (args[i] == "--admin-token" && args[i + 1].size() >= 8) g_token = args[i + 1];
  }
  RpcOptions any;
  any.from = RpcFrom::AnyPeer;
  any.perSecond = 4;
  rpcRegister("admin.rcon", [](const NetCall& c) {   // server: a client runs a console command with the token
    if (!isServer() || c.from <= 0) return;
    Peer* p = peerById(c.from);
    if (!p) return;
    std::string tok = c.args.value("token", std::string()), cmd = c.args.value("command", std::string());
    bool ok = !g_token.empty() && tok.size() == g_token.size();
    unsigned diff = ok ? 0u : 1u;   // (constant time over the token's length)
    for (size_t i = 0; i < g_token.size(); i++) diff |= (unsigned)(u8)(i < tok.size() ? tok[i] : 0) ^ (u8)g_token[i];
    if (!ok || diff) {
      auto& f = g_rconFails[p->id];
      double now = nowSeconds();
      f.push_back(now);
      while (!f.empty() && now - f.front() > 60) f.pop_front();
      connLog(strf("%s gave a wrong remote console token (%d in a minute)", p->name.c_str(), (int)f.size()));
      rpc(c.from, "admin.rcon.result", json{{"error", g_token.empty() ? "this server has no remote console (no admin token)" : "wrong token"}});
      if (f.size() >= 5) kick(std::to_string(p->id), "too many wrong remote console tokens");
      return;
    }
    connLog(p->name + " ran on the remote console: " + cmd);
    json r = runCommand(cmd);
    rpc(c.from, "admin.rcon.result", json{{"command", cmd}, {"result", r}});
  }, any);
  rpcRegister("admin.rcon.result", [](const NetCall& c) {
    g_rconResult = c.args.dump();
    KLOG("net: remote console: %s", g_rconResult.substr(0, 2000).c_str());
  }, {});
  registerCommand("net.rcon", "net.rcon <token> <command...> | result: (client) run a console command on the server (it needs an admin token)", [](auto& a) -> json {
    if (a.size() > 1 && a[1] == "result") return g_rconResult.empty() ? json{{"error", "no answer yet"}} : json::parse(g_rconResult, nullptr, false);
    if (a.size() < 3) return json{{"error", "net.rcon <token> <command...>"}};
    if (role() != NetRole::Client) return json{{"error", "join a server first"}};
    std::string cmd;
    for (size_t i = 2; i < a.size(); i++) cmd += (i > 2 ? " " : "") + a[i];
    g_rconResult.clear();
    rpc(0, "admin.rcon", json{{"token", a[1]}, {"command", cmd}});
    return json{{"sent", cmd}, {"then", "net.rcon result"}};
  });
  registerCommand("admin.token", "admin.token [token|off]: the remote console's token (8+ characters; also --admin-token, KOSMOS_ADMIN_TOKEN)", [](auto& a) -> json {
    if (a.size() > 1) {
      if (a[1] == "off") g_token.clear();
      else if (a[1].size() < 8) return json{{"error", "at least 8 characters"}};
      else g_token = a[1];
    }
    return json{{"remoteConsole", !g_token.empty()}};
  });
  for (const char* c : {"kick", "ban", "banip", "pardon", "op", "deop", "mute", "unmute", "tp", "give", "say", "msg", "motd", "max"})
    registerCommand(std::string("admin.") + c, std::string("admin.") + c + ": server administration (as /" + c + " in chat; see net_admin.cpp)", [c](auto& a) -> json {
      if (!isServer()) return json{{"error", "host a game first"}};
      std::vector<std::string> w = {c};
      w.insert(w.end(), a.begin() + 1, a.end());
      return json{{"result", runAdmin(w, 3, "server")}};
    });
  registerCommand("admin.list", "admin.list: bans, mutes and operators", [](auto&) -> json {
    load();
    return json{{"bans", g_bans}, {"ops", g_ops}, {"dir", g_dir}, {"remoteConsole", !g_token.empty()}};
  });
}

}  // namespace kosmos::net
