// live.cpp: the live API. A tiny HTTP server on 127.0.0.1 (never on the network) that lets tools and AI agents drive
// the running engine: run any console command, read the log, take screenshots. Requests are handed to the main
// thread and answered between frames, so they see and change exactly what the person at the editor sees.
//   POST /cmd            body: a command line ("ent.list", "terrain.brush dig 3") -> JSON
//   GET  /cmd?q=...      the same, URL-encoded
//   GET  /screenshot     PNG of the current view (?window=1 for the whole window with the UI)
//   GET  /log?since=N    log lines after id N
//   POST /batch          body: ["cmd", "cmd", ...] or {"commands": [...], "atomic": true, "dryRun": false}: one undo step
//   GET  /               what is here
// tools/kctl is a small command-line client.
#include <algorithm>
#include <condition_variable>
#include <deque>

#include "app.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define closesock closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define closesock close
#endif

namespace kosmos {

struct LiveReq {
  std::string method, path, query, body;
  int status = 200;
  std::string type = "application/json", out;
  int defer = 0;
  std::string shotPath;
  bool done = false;
};

static std::thread g_thread;
static std::atomic<bool> g_run{false};
static int g_port = 0;
static std::mutex g_mu;
static std::condition_variable g_cv;
static std::deque<std::shared_ptr<LiveReq>> g_queue;
static std::vector<std::shared_ptr<LiveReq>> g_deferred;
static intptr_t g_listen = -1;

static std::string urlDecode(const std::string& s) {
  std::string r;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '+') r += ' ';
    else if (s[i] == '%' && i + 2 < s.size()) {
      r += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
      i += 2;
    } else r += s[i];
  }
  return r;
}
static std::string queryParam(const std::string& q, const std::string& key) {
  size_t p = 0;
  while (p < q.size()) {
    size_t e = q.find('&', p);
    if (e == std::string::npos) e = q.size();
    std::string kv = q.substr(p, e - p);
    size_t eq = kv.find('=');
    if (kv.substr(0, eq) == key) return eq == std::string::npos ? "1" : urlDecode(kv.substr(eq + 1));
    p = e + 1;
  }
  return "";
}

static void finish(LiveReq& r) {
  std::lock_guard lk(g_mu);
  r.done = true;
  g_cv.notify_all();
}

static void serve(intptr_t c) {
  std::string data;
  char buf[8192];
  size_t headerEnd = std::string::npos, need = 0;
  for (;;) {
    int n = (int)recv((int)c, buf, sizeof buf, 0);
    if (n <= 0) break;
    data.append(buf, n);
    if (headerEnd == std::string::npos) {
      headerEnd = data.find("\r\n\r\n");
      if (headerEnd != std::string::npos) {
        std::string h = data.substr(0, headerEnd);
        std::transform(h.begin(), h.end(), h.begin(), ::tolower);
        size_t cl = h.find("content-length:");
        need = cl == std::string::npos ? 0 : std::stoul(h.substr(cl + 15));
      }
    }
    if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + need) break;
    if (data.size() > (1 << 22)) break;
  }
  auto req = std::make_shared<LiveReq>();
  if (headerEnd != std::string::npos) {
    std::string first = data.substr(0, data.find("\r\n"));
    auto sp1 = first.find(' '), sp2 = first.rfind(' ');
    req->method = first.substr(0, sp1);
    std::string target = first.substr(sp1 + 1, sp2 - sp1 - 1);
    auto qm = target.find('?');
    req->path = target.substr(0, qm);
    if (qm != std::string::npos) req->query = target.substr(qm + 1);
    req->body = data.substr(headerEnd + 4, need);
    {
      std::lock_guard lk(g_mu);
      g_queue.push_back(req);
    }
    std::unique_lock lk(g_mu);
    g_cv.wait_for(lk, std::chrono::seconds(120), [&] { return req->done || !g_run; });
    if (!req->done) {
      req->status = 503;
      req->out = "{\"error\":\"timed out or shutting down\"}";
    }
  } else {
    req->status = 400;
    req->out = "{\"error\":\"bad request\"}";
  }
  std::string head = strf("HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n",
                          req->status, req->status == 200 ? "OK" : "Error", req->type.c_str(), req->out.size());
  std::string all = head + req->out;
  size_t sent = 0;
  while (sent < all.size()) {
    int n = (int)send((int)c, all.data() + sent, (int)(all.size() - sent), 0);
    if (n <= 0) break;
    sent += n;
  }
  closesock((int)c);
}

bool liveStart(int port) {
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  for (int p = port; p < port + 10; p++) {
    intptr_t s = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((u16)p);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // this machine only
    if (bind((int)s, (sockaddr*)&a, sizeof a) == 0 && listen((int)s, 8) == 0) {
      g_listen = s;
      g_port = p;
      break;
    }
    closesock((int)s);
  }
  if (g_listen < 0) {
    KWARN("live API: no free port from %d", port);
    return false;
  }
  g_run = true;
  g_thread = std::thread([] {
    while (g_run) {
#ifdef _WIN32
      WSAPOLLFD pf{(SOCKET)g_listen, POLLIN, 0};
      if (WSAPoll(&pf, 1, 200) <= 0) continue;
#else
      pollfd pf{(int)g_listen, POLLIN, 0};
      if (poll(&pf, 1, 200) <= 0) continue;
#endif
      intptr_t c = accept((int)g_listen, nullptr, nullptr);
      if (c < 0) continue;
      std::thread(serve, c).detach();
    }
  });
  KLOG("live API on http://127.0.0.1:%d (try: tools/kctl help)", g_port);
  return true;
}

void liveStop() {
  if (!g_run) return;
  g_run = false;
  g_cv.notify_all();
  if (g_thread.joinable()) g_thread.join();
  closesock((int)g_listen);
  g_listen = -1;
}
int livePort() { return g_port; }

static void handle(LiveReq& r) {
  if (r.path == "/" || r.path == "/help") {
    json h = {{"kosmos", KOSMOS_VERSION},
              {"endpoints", {"POST /cmd (body: command line)", "GET /cmd?q=<command>", "GET /screenshot[?window=1]", "GET /log?since=<id>",
                             "POST /batch (body: JSON array of command lines, or {commands, atomic, dryRun}): one undo step"}},
              {"commands", runCommand("help")}};
    r.out = h.dump(2);
    return;
  }
  if (r.path == "/log") {
    u64 since = r.query.empty() ? 0 : std::stoull("0" + queryParam(r.query, "since"));
    json a = json::array();
    for (auto& l : logSince(since, 500)) a.push_back({{"id", l.id}, {"t", l.time}, {"level", (int)l.level}, {"text", l.text}});
    r.out = a.dump();
    return;
  }
  if (r.path == "/screenshot") {
    engine().agentLast = "screenshot";
    engine().agentTime = engine().time;
    r.shotPath = paths::userFile(strf("screenshots/live_%llu.png", (unsigned long long)engine().frame));
    engine().requestScreenshot(r.shotPath, queryParam(r.query, "window").empty() ? -1 : -2);
    r.defer = 1;
    r.type = "image/png";
    return;
  }
  if (r.path == "/cmd") {
    std::string line = r.method == "POST" ? r.body : queryParam(r.query, "q");
    if (!line.empty() && line[0] == '{') {   // {"cmd": "..."}
      try {
        line = json::parse(line).value("cmd", "");
      } catch (...) {}
    }
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    // show the person at the editor what the agent is doing (quiet for read-only polling)
    std::string w0 = line.substr(0, line.find(' '));
    if (w0 != "stats" && w0 != "log" && w0 != "wait" && w0 != "help" && w0 != "player.info" && w0 != "scene.info") {
      logMsg(LogLevel::Agent, "%s", line.c_str());
      engine().agentLast = line;
      engine().agentTime = engine().time;
    }
    json res = runCommand(line);
    if (res.is_object() && res.contains("_deferFrames")) {
      r.defer = std::max(1, res["_deferFrames"].get<int>());
      res.erase("_deferFrames");
    }
    r.out = res.dump(2);
    if (res.is_object() && res.contains("error")) r.status = 400;
    return;
  }
  if (r.path == "/batch") {   // several commands as one undo step (atomic: all or nothing; dryRun: run, report, put back)
    json body;
    try {
      body = json::parse(r.body);
    } catch (std::exception& e) {
      r.status = 400;
      r.out = json{{"error", std::string("batch: bad JSON: ") + e.what()}}.dump();
      return;
    }
    json cmds = body.is_array() ? body : body.value("commands", json::array());
    bool atomic = body.is_object() && body.value("atomic", false), dry = body.is_object() && body.value("dryRun", false);
    logMsg(LogLevel::Agent, "batch of %d command(s)%s", (int)cmds.size(), dry ? " (dry run)" : "");
    engine().agentLast = strf("batch (%d)", (int)cmds.size());
    engine().agentTime = engine().time;
    json res = editorBatch(cmds, atomic, dry);
    r.out = res.dump(2);
    if (!res.value("ok", false)) r.status = 400;
    return;
  }
  r.status = 404;
  r.out = "{\"error\":\"not found (GET / lists what is here)\"}";
}

void livePump() {
  // deferred answers (screenshots, waits) whose frames have passed
  for (size_t i = 0; i < g_deferred.size();) {
    auto& r = *g_deferred[i];
    if (--r.defer > 0) {
      i++;
      continue;
    }
    if (!r.shotPath.empty()) {
      if (!readFile(r.shotPath, r.out)) {
        r.status = 500;
        r.type = "application/json";
        r.out = "{\"error\":\"screenshot failed\"}";
      }
    }
    finish(r);
    g_deferred.erase(g_deferred.begin() + i);
  }
  std::deque<std::shared_ptr<LiveReq>> q;
  {
    std::lock_guard lk(g_mu);
    q.swap(g_queue);
  }
  for (auto& r : q) {
    try {
      handle(*r);
    } catch (std::exception& e) {
      r->status = 500;
      r->out = json{{"error", e.what()}}.dump();
    }
    if (r->defer > 0) g_deferred.push_back(r);
    else finish(*r);
  }
}

}  // namespace kosmos
