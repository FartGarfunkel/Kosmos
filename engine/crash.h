// crash.h: crash safety (crash.cpp; the Problems panel and the Restore prompt are in editor_problems.cpp).
//  - install() catches fatal signals (SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS) and uncaught exceptions. It writes
//    <user>/crash/report-<time>.txt: the signal, what was running (behaviour, script or game-module call, and the
//    entity), a backtrace and the last log lines. In the editor it also writes <user>/crash/session.json (every open
//    scene with its unsaved changes, the camera, the selection) and starts the editor again. The new editor offers to
//    restore that session. The handler on the DokuQuest one (common.cpp, the owner's code).
//  - Game code runs guarded. registerBehaviour() wraps a behaviour's callbacks. A C++ exception from one is reported
//    (log, Problems panel), the behaviour is switched off for that entity, and the editor keeps running. Play clears
//    the switch. Game-module update hooks, HUDs and load/unload are guarded the same way.
//  - Scope marks what runs now, so a crash report can name it. It is cheap: a few stores per call.
#pragma once
#include "scene.h"

namespace kosmos::crash {

void install(int argc, char** argv);   // Engine::init, as early as possible

// what this thread is running now (a stack; the crash report lists it innermost first)
struct Scope {
  Scope(const char* kind, const char* name, const char* what = nullptr, u32 entity = 0, const char* entityName = nullptr);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
};
std::string running();                     // the main thread's scopes now, as text ("" when idle)

Behaviour guardBehaviour(Behaviour b);     // registerBehaviour does this to every behaviour
bool guarded(const char* what, const std::function<void()>& fn);   // false: it threw (reported)
void hookThrew(const char* what, const char* message);              // (guardFn)
// a game-module callback (update hook, HUD...), guarded: a throw is reported once and the callback switched off
template <class... A>
std::function<void(A...)> guardFn(const char* what, std::function<void(A...)> fn) {
  if (!fn) return fn;
  auto off = std::make_shared<bool>(false);
  return [fn = std::move(fn), off, what](A... a) {
    if (*off) return;
    Scope scope("game module", what);
    try {
      fn(a...);
    } catch (const std::exception& e) {
      *off = true;
      hookThrew(what, e.what());
    } catch (...) {
      *off = true;
      hookThrew(what, "an unknown C++ exception");
    }
  };
}

struct Failure {   // a behaviour switched off after it threw
  u32 entity = 0;
  std::string entityName, behaviour, callback, message;
  double time = 0;
};
const std::vector<Failure>& failures();
void clearFailures(u32 entity = 0);        // 0: all of them (Play clears them too)
bool switchedOff(u32 entity, const std::string& behaviour);

// the editor's session for the report (called from the signal handler, best effort: it may fail, then it is skipped)
void setSessionWriter(std::function<json()> fn);
std::string crashDir();                    // <user>/crash
bool relaunched();                         // this process was started again after a crash (--crash-restore)

}  // namespace kosmos::crash
