// crash.cpp: see crash.h. The signal handler is ported from DokuQuest src/common/common.cpp (the owner's own code:
// signal + backtrace into the log, the terminate handler for uncaught exceptions). Kosmos adds:
//  - the report file, with what was running;
//  - the editor's session (best effort);
//  - starting the editor again;
//  - guarded game code.
// The handler works in steps, risky ones last:
//  1. the report header and a backtrace (async-signal-safe);
//  2. entity names and the log tail;
//  3. the session (allocates; the crash may have broken the heap).
// A fault or a hang (10 s alarm) inside a step jumps on to the next one. Last, the handler execs the editor again, or
// lets the signal kill the process.
#include "crash.h"

#include <csignal>
#include <exception>
#include <filesystem>
#include <set>

#include "app.h"

#ifdef _WIN32
#include <windows.h>

#include <ctime>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <setjmp.h>
#include <unistd.h>

#include <ctime>
#endif

namespace kosmos::crash {

namespace {
struct Frame {
  const char* kind;
  const char* name;
  const char* what;
  u32 entity;
  const char* entityName;
};
constexpr int kDepth = 16;
thread_local Frame t_stack[kDepth];
thread_local int t_depth = 0;
const Frame* g_mainStack = nullptr;   // the main thread's stack (for running() from anywhere on the main thread)
const int* g_mainDepth = nullptr;

std::string g_dir, g_exe;
std::vector<std::string> g_argvStore;
std::vector<char*> g_argv;
bool g_relaunchOk = false, g_relaunched = false;
double g_startTime = 0;
std::function<json()> g_session;
char g_terminateWhat[600] = "";
std::vector<Failure> g_failures;
std::set<std::pair<u32, std::string>> g_off;

[[maybe_unused]] const char* sigName(int s) {   // (platform: POSIX signals only)
  switch (s) {
    case SIGSEGV: return "segmentation fault (bad memory access)";
    case SIGABRT: return "abort";
    case SIGFPE: return "arithmetic error (division by zero?)";
    case SIGILL: return "illegal instruction";
#ifdef SIGBUS
    case SIGBUS: return "bus error";
#endif
  }
  return "fatal signal";
}

std::string frameText(const Frame& f, bool names) {
  std::string s = std::string(f.kind ? f.kind : "?") + " '" + (f.name ? f.name : "?") + "'";
  if (f.what) s += std::string(" ") + f.what;
  if (f.entity) s += strf(" on entity #%u", f.entity);
  if (names && f.entityName) s += std::string(" '") + f.entityName + "'";
  return s;
}

#ifndef _WIN32
volatile sig_atomic_t g_inHandler = 0, g_jmpOk = 0;
sigjmp_buf g_jmp;
alignas(16) char g_altStack[256 * 1024];

void writeAll(int fd, const char* s, size_t n) {
  while (n > 0 && fd >= 0) {
    ssize_t w = ::write(fd, s, n);
    if (w <= 0) return;
    s += w;
    n -= (size_t)w;
  }
}
void out(int fd, const char* s) {
  writeAll(fd, s, strlen(s));
  if (fd != 2) writeAll(2, s, strlen(s));
}
void num(char* buf, long long v) {   // itoa without the C library (async-signal-safe)
  char tmp[24];
  int n = 0;
  bool neg = v < 0;
  unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v;
  do tmp[n++] = (char)('0' + u % 10), u /= 10;
  while (u && n < 22);
  int i = 0;
  if (neg) buf[i++] = '-';
  while (n) buf[i++] = tmp[--n];
  buf[i] = 0;
}
void cat(char* dst, size_t cap, const char* s) {
  size_t a = strlen(dst), b = strlen(s);
  if (a + b + 1 > cap) b = cap - a - 1;
  memcpy(dst + a, s, b);
  dst[a + b] = 0;
}

void onAlarm(int) {   // a step hung (a lock the crash left held): go on with the next one
  if (g_inHandler && g_jmpOk) siglongjmp(g_jmp, 2);
  _exit(70);
}

void onSignal(int sig, siginfo_t* info, void*) {
  if (g_inHandler) {   // a fault inside a step of this handler: skip the step
    if (g_jmpOk) siglongjmp(g_jmp, 1);
    signal(sig, SIG_DFL);
    raise(sig);
    return;
  }
  g_inHandler = 1;
  alarm(10);
  // 1. the report: header, what ran, backtrace
  char stamp[24], path[1200] = "", line[1400] = "";
  num(stamp, (long long)time(nullptr));
  cat(path, sizeof path, g_dir.c_str());
  cat(path, sizeof path, "report-");
  cat(path, sizeof path, stamp);
  cat(path, sizeof path, ".txt");
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  cat(line, sizeof line, "\n==== Kosmos " KOSMOS_VERSION " crashed: ");
  cat(line, sizeof line, sigName(sig));
  char sn[24];
  num(sn, sig);
  cat(line, sizeof line, " (signal ");
  cat(line, sizeof line, sn);
  cat(line, sizeof line, ")\n");
  out(fd, line);
  if (g_terminateWhat[0]) {
    out(fd, "uncaught C++ exception: ");
    out(fd, g_terminateWhat);
    out(fd, "\n");
  }
  if (sig == SIGSEGV && info) {
    char a[24];
    num(a, (long long)(uintptr_t)info->si_addr);
    out(fd, "address: ");
    out(fd, a);
    out(fd, "\n");
  }
  out(fd, t_depth > 0 ? "while running (innermost first):\n" : "while running: engine code (no behaviour, script or game-module call)\n");
  for (int i = std::min(t_depth, kDepth) - 1; i >= 0; i--) {
    const Frame& f = t_stack[i];
    out(fd, "  ");
    out(fd, f.kind ? f.kind : "?");
    out(fd, " '");
    out(fd, f.name ? f.name : "?");
    out(fd, "'");
    if (f.what) {
      out(fd, " ");
      out(fd, f.what);
    }
    if (f.entity) {
      char e[24];
      num(e, f.entity);
      out(fd, " on entity #");
      out(fd, e);
    }
    out(fd, "\n");
  }
  if (&t_stack[0] != g_mainStack) out(fd, "(on a worker thread)\n");
  out(fd, "backtrace:\n");
  void* fr[64];
  int n = backtrace(fr, 64);
  backtrace_symbols_fd(fr, n, fd);
  backtrace_symbols_fd(fr, n, 2);
  static std::string running;   // (static: still valid after a jump out of step 2)
  // 2. names (pointers that may be stale) and the log's last lines
  g_jmpOk = 1;
  if (sigsetjmp(g_jmp, 1) == 0) {
    for (int i = std::min(t_depth, kDepth) - 1; i >= 0; i--) running += (running.empty() ? "" : " < ") + frameText(t_stack[i], true);
    std::string tail = "last log lines:\n";
    u64 last = logLastId();
    for (auto& l : logSince(last > 40 ? last - 40 : 0, 40)) tail += strf("  [%8.3f] %s\n", l.time, l.text.c_str());
    writeAll(fd, tail.data(), tail.size());
  }
  // 3. the editor's session: every open scene with its unsaved changes
  if (sigsetjmp(g_jmp, 1) == 0 && g_session) {
    json s = g_session();
    if (s.is_object() && !s.empty()) {
      s["report"] = path;
      s["signal"] = sigName(sig);
      s["running"] = running;
      if (g_terminateWhat[0]) s["exception"] = g_terminateWhat;
      s["crashedAt"] = (long long)time(nullptr);
      std::string txt = s.dump();
      std::string tmp = g_dir + "session.json.tmp", fin = g_dir + "session.json";
      int sf = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
      if (sf >= 0) {
        writeAll(sf, txt.data(), txt.size());
        close(sf);
        rename(tmp.c_str(), fin.c_str());
        out(fd, "the editor's session was saved: it is offered on the next start\n");
      }
    }
  }
  g_jmpOk = 0;
  alarm(0);
  if (fd >= 0) close(fd);
  out(2, "crash report: ");
  out(2, path);
  out(2, "\n");
  // 4. start the editor again (not in a loop: a crash right after a relaunch stays down)
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  double up = (double)ts.tv_sec + ts.tv_nsec * 1e-9 - g_startTime;
  if (g_relaunchOk && !(g_relaunched && up < 30)) {
    out(2, "starting the editor again...\n");
    execv(g_exe.c_str(), g_argv.data());
  }
  signal(sig, SIG_DFL);
  raise(sig);
}
#else
// (platform) Windows: an unhandled-exception filter (access violations, divide by zero, stack overflow...) and SIGABRT
// (abort, uncaught C++ exceptions). The same report: what ran, the exception, a stack walk as module+offset (no
// minidump; addr2line -e <module> <offset> names them), the log tail, then the session and a relaunch.
volatile LONG g_inHandler = 0;
void wout(HANDLE f, const char* s) {
  DWORD w = 0;
  if (f != INVALID_HANDLE_VALUE) WriteFile(f, s, (DWORD)strlen(s), &w, nullptr);
  fputs(s, stderr);
}
const char* excName(DWORD c) {
  switch (c) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation (bad memory access)";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error (a file the program maps went away)";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case 0xE06D7363: return "unhandled Microsoft C++ exception";
    case 0x20474343: return "uncaught C++ exception (no catch on this thread)";   // GCC's SEH code ("GCC ")
  }
  return "fatal exception";
}
void frameLine(HANDLE f, DWORD64 pc) {   // "  kosmos_engine.dll+0x1234"
  HMODULE m = nullptr;
  char line[MAX_PATH + 64] = "  ?";
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)pc, &m)) {
    char path[MAX_PATH] = "";
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* base = strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path;
    snprintf(line, sizeof line, "  %s+0x%llx", base, (unsigned long long)(pc - (DWORD64)m));
  } else snprintf(line, sizeof line, "  0x%llx", (unsigned long long)pc);
  wout(f, line);
  wout(f, "\n");
}
void report(const char* what, DWORD code, const void* addr, CONTEXT* ctx) {
  if (InterlockedExchange(&g_inHandler, 1)) return;   // a fault while reporting: stop here
  std::string path = g_dir + "report-" + std::to_string((long long)time(nullptr)) + ".txt";
  HANDLE f = CreateFileW(std::filesystem::path(path).wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
  char line[1400];
  snprintf(line, sizeof line, "\n==== Kosmos " KOSMOS_VERSION " crashed: %s (code 0x%08lx)\n", what, (unsigned long)code);
  wout(f, line);
  if (g_terminateWhat[0]) snprintf(line, sizeof line, "uncaught C++ exception: %s\n", g_terminateWhat), wout(f, line);
  if (addr) snprintf(line, sizeof line, "address: %p\n", addr), wout(f, line);
  wout(f, t_depth > 0 ? "while running (innermost first):\n" : "while running: engine code (no behaviour, script or game-module call)\n");
  std::string running;
  for (int i = std::min(t_depth, kDepth) - 1; i >= 0; i--) {
    std::string t = frameText(t_stack[i], false);
    wout(f, ("  " + t + "\n").c_str());
    running += (running.empty() ? "" : " < ") + frameText(t_stack[i], true);
  }
  if (&t_stack[0] != g_mainStack) wout(f, "(on a worker thread)\n");
  wout(f, "backtrace (module+offset):\n");
  if (ctx) {   // walk the faulting thread's stack from the exception's context (x64 unwind tables)
    CONTEXT c = *ctx;
    for (int i = 0; i < 64 && c.Rip; i++) {
      frameLine(f, c.Rip);
      DWORD64 base = 0;
      PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
      if (!fn) {   // a leaf function: the return address is on top of the stack
        c.Rip = *(DWORD64*)c.Rsp;
        c.Rsp += 8;
        continue;
      }
      void* handlerData = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handlerData, &frame, nullptr);
    }
  } else {
    void* fr[64];
    USHORT n = RtlCaptureStackBackTrace(1, 64, fr, nullptr);
    for (USHORT i = 0; i < n; i++) frameLine(f, (DWORD64)fr[i]);
  }
  std::string tail = "last log lines:\n";
  u64 last = logLastId();
  for (auto& l : logSince(last > 40 ? last - 40 : 0, 40)) tail += strf("  [%8.3f] %s\n", l.time, l.text.c_str());
  wout(f, tail.c_str());
  if (g_session && code != EXCEPTION_STACK_OVERFLOW) {   // the editor's session: every open scene with its unsaved changes
    json s = g_session();
    if (s.is_object() && !s.empty()) {
      s["report"] = path;
      s["signal"] = what;
      s["running"] = running;
      if (g_terminateWhat[0]) s["exception"] = g_terminateWhat;
      s["crashedAt"] = (long long)time(nullptr);
      if (writeFile(g_dir + "session.json", s.dump())) wout(f, "the editor's session was saved: it is offered on the next start\n");
    }
  }
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  fprintf(stderr, "crash report: %s\n", path.c_str());
  fflush(stderr);
  if (g_relaunchOk && !(g_relaunched && nowSeconds() - g_startTime < 30)) {   // start the editor again (not in a loop)
    fprintf(stderr, "starting the editor again...\n");
    fflush(stderr);
    os::spawn(g_exe, std::vector<std::string>(g_argvStore.begin() + 1, g_argvStore.end()));
  }
}
LONG WINAPI onException(EXCEPTION_POINTERS* ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  const void* addr = code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2
                         ? (const void*)ep->ExceptionRecord->ExceptionInformation[1] : ep->ExceptionRecord->ExceptionAddress;
  report(excName(code), code, addr, ep->ContextRecord);
  return EXCEPTION_EXECUTE_HANDLER;   // (ends the process)
}
void onAbort(int) {
  report("abort", 3, nullptr, nullptr);
  _exit(3);
}
#endif
}  // namespace

// ---- what runs now ---------------------------------------------------------------------------------------------------
Scope::Scope(const char* kind, const char* name, const char* what, u32 entity, const char* entityName) {
  if (t_depth < kDepth) t_stack[t_depth] = {kind, name, what, entity, entityName};
  t_depth++;
}
Scope::~Scope() { t_depth--; }

std::string running() {
  if (!g_mainStack || !g_mainDepth) return "";
  std::string s;
  for (int i = std::min(*g_mainDepth, kDepth) - 1; i >= 0; i--) s += (s.empty() ? "" : " < ") + frameText(g_mainStack[i], true);
  return s;
}

std::string crashDir() { return g_dir; }
bool relaunched() { return g_relaunched; }
void setSessionWriter(std::function<json()> fn) { g_session = std::move(fn); }

void install(int argc, char** argv) {
  g_mainStack = t_stack;
  g_mainDepth = &t_depth;
  g_startTime = nowSeconds();
  g_dir = paths::userFile("crash/");
  std::error_code ec;
  std::filesystem::create_directories(g_dir, ec);
  g_exe = paths::exeDir() + "/" + os::exeName("kosmos");   // (platform)
  auto has = [&](const char* a) {
    for (int i = 1; i < argc; i++)
      if (!strcmp(argv[i], a)) return true;
    return false;
  };
  g_relaunched = has("--crash-restore");
  g_relaunchOk = !has("--game") && !has("--server") && !has("--smoke-frames") && !has("--no-relaunch") && !getenv("KOSMOS_NO_CRASH_RELAUNCH") &&
                 settings().value("relaunchAfterCrash", true);
  for (int i = 0; i < argc; i++)
    if (strcmp(argv[i], "--resume") && strcmp(argv[i], "--crash-restore") && strcmp(argv[i], "--play")) g_argvStore.push_back(argv[i]);
  g_argvStore.push_back("--crash-restore");
  for (auto& s : g_argvStore) g_argv.push_back(s.data());
  g_argv.push_back(nullptr);
  std::set_terminate([] {
    std::string what = "an unknown exception";
    if (auto ep = std::current_exception()) {
      try {
        std::rethrow_exception(ep);
      } catch (const std::exception& e) {
        what = e.what();
      } catch (...) {}
    }
    snprintf(g_terminateWhat, sizeof g_terminateWhat, "%s", what.c_str());
    std::abort();
  });
#ifndef _WIN32
  {   // backtrace() loads libgcc the first time (it allocates): not inside the handler
    void* fr[4];
    backtrace(fr, 4);
  }
  stack_t ss{};
  ss.ss_sp = g_altStack;
  ss.ss_size = sizeof g_altStack;
  sigaltstack(&ss, nullptr);   // (a stack overflow still gets its report)
  struct sigaction sa {};
  sa.sa_sigaction = onSignal;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  for (int s : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS}) sigaction(s, &sa, nullptr);
  struct sigaction al {};
  al.sa_handler = onAlarm;
  al.sa_flags = SA_NODEFER;
  sigemptyset(&al.sa_mask);
  sigaction(SIGALRM, &al, nullptr);
#else
  ULONG guarantee = 64 * 1024;   // (platform) room for the report after a stack overflow
  SetThreadStackGuarantee(&guarantee);
  SetUnhandledExceptionFilter(onException);
  signal(SIGABRT, onAbort);
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   // no "stopped working" box: the report says it
#endif
}

// ---- guarded game code ------------------------------------------------------------------------------------------------
static void behaviourThrew(const std::string& name, const char* cb, Entity& e, const std::string& what) {
  g_off.insert({e.id, name});
  g_failures.push_back({e.id, e.name, name, cb, what, nowSeconds()});
  if (g_failures.size() > 100) g_failures.erase(g_failures.begin());
  KERR("behaviour '%s' (%s) on '%s' #%u threw: %s. It is switched off for this entity until the next Play (Problems panel: Switch on).",
       name.c_str(), cb, e.name.c_str(), e.id, what.c_str());
}
bool switchedOff(u32 entity, const std::string& behaviour) { return !g_off.empty() && g_off.count({entity, behaviour}) > 0; }
const std::vector<Failure>& failures() { return g_failures; }
void clearFailures(u32 entity) {
  if (!entity) {
    g_off.clear();
    g_failures.clear();
    return;
  }
  std::erase_if(g_off, [&](auto& p) { return p.first == entity; });
  std::erase_if(g_failures, [&](auto& f) { return f.entity == entity; });
}

template <class... A>
static std::function<void(Scene&, Entity&, Script&, A...)> wrapCb(std::function<void(Scene&, Entity&, Script&, A...)> f,
                                                                   std::shared_ptr<const std::string> name, const char* cb) {
  if (!f) return f;
  return [f = std::move(f), name, cb](Scene& sc, Entity& e, Script& s, A... a) {
    if (!g_off.empty() && g_off.count({e.id, *name})) return;
    Scope scope("behaviour", name->c_str(), cb, e.id, e.name.c_str());
    try {
      f(sc, e, s, a...);
    } catch (const std::exception& ex) {
      behaviourThrew(*name, cb, e, ex.what());
    } catch (...) {
      behaviourThrew(*name, cb, e, "an unknown C++ exception");
    }
  };
}

Behaviour guardBehaviour(Behaviour b) {
  auto name = std::make_shared<const std::string>(b.name);
  b.start = wrapCb(std::move(b.start), name, "start");
  b.stop = wrapCb(std::move(b.stop), name, "stop");
  b.update = wrapCb<double>(std::move(b.update), name, "update");
  b.lateUpdate = wrapCb<double>(std::move(b.lateUpdate), name, "lateUpdate");
  b.contact = wrapCb<const ContactEvent&>(std::move(b.contact), name, "contact");
  b.animEvent = wrapCb<const AnimEvent&>(std::move(b.animEvent), name, "animEvent");
  return b;
}

void hookThrew(const char* what, const char* message) {
  KERR("game module %s threw: %s (switched off until the module reloads)", what, message);
}

bool guarded(const char* what, const std::function<void()>& fn) {
  Scope scope("game module", what);
  try {
    fn();
    return true;
  } catch (const std::exception& e) {
    KERR("game module %s threw: %s", what, e.what());
  } catch (...) {
    KERR("game module %s threw an unknown exception", what);
  }
  return false;
}

}  // namespace kosmos::crash
