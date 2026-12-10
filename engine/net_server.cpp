// net_server.cpp: the dedicated server. `kosmos --server [--scene file | --world name] [--port N] [--name text]
// [--rate hz] [--noupnp] [--password p] [--motd text] [--max n] [--live-port P] [--userdir dir]` runs the scene with no window, GPU or UI: behaviours, physics
// and terrain jobs at a fixed tick (30 Hz unless --rate), the network serviced between ticks (packets are handled as
// they arrive, not once a tick), commands typed on stdin (any console command; results printed as JSON), and the live
// API (127.0.0.1, port 7870 unless --live-port). Engine::init skips the window when --server is given; Engine::run
// calls runServer().
#include <deque>
#include <iostream>

#include "net_internal.h"

namespace kosmos {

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
  if (std::string w = serverArg("--world", ""); !w.empty()) {   // a saved world: user()/worlds/<name>/scene.json
    std::string p = paths::userFile("worlds/" + w + "/scene.json");
    if (!en.loadScene(p)) KWARN("server: no world at %s; serving the current scene", p.c_str());
    en.scene.path = p;
  }
  // the world runs as in play mode, without a player of its own. Physics runs on the spawn planet.
  u32 planet = en.spawnPlanet;
  for (auto& [id, e] : en.scene.entities())
    if (e->get<SpawnPoint>()) planet = en.scene.bodyOf(id);
  if (!planet || !en.scene.get(planet) || !en.scene.get(planet)->get<Terrain>()) planet = en.focusPlanet();
  physics().clear();
  en.scene.activeFrame = planet;
  en.scene.playing = true;
  en.paused = false;
  net::S().rate = rate;
  if (net::S().name == "Player") net::S().name = "Server";
  if (std::string n = serverArg("--name", ""); !n.empty()) net::S().sessionName = n;
  HostOptions o;
  o.port = port;
  o.upnp = !has("--noupnp");   // (the router is asked unless told not to)
  o.dedicated = true;
  o.password = serverArg("--password", "");
  o.motd = serverArg("--motd", "");
  o.maxPlayers = std::clamp(atoi(serverArg("--max", "32").c_str()), 1, 63);
  if (!net::host(o)) {
    en.scene.playing = false;
    return 2;
  }
  Entity* pe = en.scene.get(planet);
  KLOG("server: '%s' on UDP %d at %.0f Hz, players start on %s; live API on %d. Type commands (help, net.status, quit).",
       net::S().sessionName.c_str(), port, rate, pe ? pe->name.c_str() : "(no planet)", livePort());

  struct Console {   // stdin, read on its own thread (it may block forever: shared, never joined)
    std::mutex mu;
    std::deque<std::string> lines;
  };
  auto con = std::make_shared<Console>();
  std::thread([con] {
    std::string l;
    while (std::getline(std::cin, l)) {
      std::lock_guard lk(con->mu);
      con->lines.push_back(l);
    }
  }).detach();

  double step = 1.0 / rate, next = nowSeconds();
  while (!en.quit) {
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
  net::leave("the server is shutting down");
  en.scene.playing = false;
  return 0;
}

}  // namespace kosmos
