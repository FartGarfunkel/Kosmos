// main.cpp: the one program. `kosmos` opens the editor. Options: --game (the game alone), --scene FILE, --play,
// --world NAME --seed S, --system STAR_ID, --userdir DIR, --live-port P, --no-live, --size WxH, --hidden,
// --smoke-frames N --smoke-shot f.png (tests), --resume (used by restarts). Multiplayer: --host [PORT], --join ADDR,
// --name NAME; --server [--port N --rate HZ --upnp] runs a dedicated server (no window; net_server.cpp). See AGENTS.md.
#include <string>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "app.h"

int main(int argc, char** argv) {
  int rc = kosmos::engine().run(argc, argv);
#ifndef _WIN32
  if (kosmos::engine().restartRequested) {   // engine code changed: become the new build, same session
    std::vector<std::string> a;   // the engine's (possibly changed: another project) arguments
    for (auto& s : kosmos::engine().args)
      if (s != "--resume") a.push_back(s);
    a.push_back("--resume");
    std::vector<char*> av;
    for (auto& s : a) av.push_back(s.data());
    av.push_back(nullptr);
    std::string exe = kosmos::paths::exeDir() + "/kosmos";
    for (int i = 0; i < 90 && !kosmos::engineBinariesReady(); i++) usleep(300000);   // (a link still writing them)
    execv(exe.c_str(), av.data());
  }
#endif
  return rc;
}
