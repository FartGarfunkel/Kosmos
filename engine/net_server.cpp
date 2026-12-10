// net_server.cpp: the dedicated server. `kosmos --server [--scene file | --world name] [--port N] [--name text]
// [--rate hz] [--noupnp] [--nolan] [--password p] [--motd text] [--max n] [--live-port P] [--userdir dir]` runs the scene with no window, GPU or UI: behaviours, physics
// and terrain jobs at a fixed tick (30 Hz unless --rate), the network serviced between ticks (packets are handled as
// they arrive, not once a tick), commands typed on stdin (any console command; results printed as JSON), and the live
// API (127.0.0.1, port 7870 unless --live-port). Engine::init skips the window when --server is given; Engine::run
// calls runServer().
#include <signal.h>

#include <deque>

#include "net_internal.h"
#include "worldstore.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace kosmos {

static volatile sig_atomic_t g_stopSignal = 0;
static void onStopSignal(int) { g_stopSignal = 1; }   // SIGTERM / SIGINT: leave the loop, the world is saved on the way out

static std::string serverArg(const char* name, const char* def) {
  auto& a = engine().args;
  for (size_t i = 1; i + 1 < a.size(); i++)
    if (a[i] == name) return a[i + 1];
  return def;
}

int runServer() {
  Engine& en = engine();
  auto has = [&](const char* f) { return std::find(en.args.begin(), en.args.end(), f) != en.args.end(); };
  int port = atoi(serverArg("--port", "25600").c_str());
  double rate = std::clamp(atof(serverArg("--rate", "30").c_str()), 5.0, 120.0);
  if (std::string w = serverArg("--world", ""); !w.empty()) {   // a world store: user()/worlds/<name>/ (worldstore.h)
    std::string d = w.find('/') != std::string::npos ? w : paths::userFile("worlds/" + w), err;
    if (!world::open(d, &err)) KERR("server: cannot open the world %s: %s", d.c_str(), err.c_str());
    else if (world::hasScene()) {
      if (!world::load(en.scene)) KWARN("server: the world at %s did not load; serving the current scene", d.c_str());
    } else KLOG("server: a new world at %s (the current scene, saved every %.0f s and on quit)", d.c_str(), world::options().autosaveSeconds);
    en.scene.path.clear();   // (scene.save must not write over a file: the store keeps the world)
  }
  signal(SIGTERM, onStopSignal);
  signal(SIGINT, onStopSignal);
#ifdef _WIN32
  // (platform) Windows: Ctrl+C, Ctrl+Break and closing the console window stop the server the same way
  SetConsoleCtrlHandler([](DWORD) -> BOOL { onStopSignal(0); return TRUE; }, TRUE);
#endif
  // the world runs as in play mode, without a player of its own. Physics runs on the spawn planet.
  u32 planet = en.spawnPlanet;
  for (auto& [id, e] : en.scene.entities())
    if (e->get<SpawnPoint>()) planet = en.scene.bodyOf(id);
  if (!planet || !en.scene.get(planet) || !en.scene.get(planet)->get<Terrain>()) planet = en.focusPlanet();
  physics().clear();
  en.scene.activeFrame = planet;
  en.scene.playing = true;
  en.paused = false;
  if (world::isOpen()) world::attach(en.scene);
  net::S().rate = rate;
  if (net::S().name == "Player") net::S().name = "Server";
  if (std::string n = serverArg("--name", ""); !n.empty()) net::S().sessionName = n;
  HostOptions o;
  o.port = port;
  o.upnp = !has("--noupnp");   // (the router is asked unless told not to)
  o.lan = !has("--nolan");     // (announced on the local network unless told not to)
  o.dedicated = true;
  o.password = serverArg("--password", "");
  o.motd = serverArg("--motd", "");
  o.maxPlayers = std::clamp(atoi(serverArg("--max", "32").c_str()), 1, 63);
  if (!net::host(o)) {
    en.scene.playing = false;
    return 2;
  }
  Entity* pe = en.scene.get(planet);
  KLOG("server: '%s' on UDP %d at %.0f Hz, players start on %s; live API on %d%s. Type commands (help, net.status, quit).",
       net::S().sessionName.c_str(), net::S().port, rate, pe ? pe->name.c_str() : "(no planet)", livePort(), o.lan ? "" : "; not announced on the LAN");

  struct Console {   // stdin, read on its own thread (it may block forever: shared, never joined)
    std::mutex mu;
    std::deque<std::string> lines;
  };
  auto con = std::make_shared<Console>();
  std::thread([con] {   // (raw reads: std::cin held stdin's stdio lock, and exit()'s stream flush waited on it forever)
    std::string buf, chunk;
    while (os::readStdin(chunk)) {
      buf += chunk;
      for (size_t e; (e = buf.find('\n')) != std::string::npos; buf.erase(0, e + 1)) {
        std::lock_guard lk(con->mu);
        con->lines.push_back(buf.substr(0, e));
      }
    }
    if (!buf.empty()) {
      std::lock_guard lk(con->mu);
      con->lines.push_back(buf);
    }
  }).detach();

  double step = 1.0 / rate, next = nowSeconds();
  while (!en.quit && !g_stopSignal) {
    std::deque<std::string> lines;
    {
      std::lock_guard lk(con->mu);
      lines.swap(con->lines);
    }
    for (auto& l : lines) {
      if (l.find_first_not_of(" \t\r") == std::string::npos) continue;
      json r = runCommand(l);
      printf("%s\n", r.dump().c_str());
      fflush(stdout);
    }
    int steps = 0;
    while (nowSeconds() >= next && steps < 5) {   // fixed steps; far behind (a hitch) -> the backlog is dropped
      double t0 = nowSeconds();
      en.tick(step);
      en.time += step;
      en.frame++;
      en.frameMs = (nowSeconds() - t0) * 1000.0;
      en.fps = rate;
      next += step;
      steps++;
    }
    if (steps == 5 && nowSeconds() > next) next = nowSeconds();
    net::poll(std::max(0, (int)((next - nowSeconds()) * 1000.0)));   // wait in the network: packets handled as they come
  }
  if (g_stopSignal) KLOG("server: stop signal: saving and shutting down");
  net::leave("the server is shutting down");
  if (world::isOpen()) world::close(true);   // (everything on disk before the process goes)
  en.scene.playing = false;
  return 0;
}

}  // namespace kosmos
