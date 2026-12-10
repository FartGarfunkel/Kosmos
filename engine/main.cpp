// main.cpp: the one program. `kosmos` opens the editor. Options: --game (the game alone), --scene FILE, --play,
// --world NAME --seed S, --system STAR_ID, --userdir DIR, --live-port P, --no-live, --size WxH, --hidden,
// --smoke-frames N --smoke-shot f.png (tests), --resume (used by restarts). Multiplayer: --host [PORT], --join ADDR,
// --name NAME; --server [--port N --rate HZ --upnp] runs a dedicated server (no window; net_server.cpp). Exports:
// --export DIR [--target linux|windows] [--no-pack] [--no-strip] (export.cpp). See AGENTS.md.
#include <string>
#include <vector>

#include "app.h"

int main(int argc, char** argv) {
  kosmos::os::consoleInit();   // (platform) Windows: print into the console we were started from
  kosmos::os::netInit();       // (platform) Winsock for ENet, the live API, the relay and UPnP
  int rc = kosmos::engine().run(argc, argv);
  if (kosmos::engine().restartRequested) {   // engine code changed: become the new build, same session
    std::vector<std::string> a;   // the engine's (possibly changed: another project) arguments
    for (auto& s : kosmos::engine().args)
      if (s != "--resume") a.push_back(s);
    a.push_back("--resume");
    std::string exe = kosmos::paths::exeDir() + "/" + kosmos::os::exeName("kosmos");
    for (int i = 0; i < 90 && !kosmos::engineBinariesReady(); i++) kosmos::os::sleepMs(300);   // (a link still writing them)
    kosmos::os::replaceProcess(exe, std::vector<std::string>(a.begin() + (a.empty() ? 0 : 1), a.end()));   // (execv; Windows: start + exit)
  }
  return rc;
}
