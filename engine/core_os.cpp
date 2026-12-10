// core_os.cpp: the operating system behind small functions (core.h, namespace os): the program's own file, starting
// and stopping processes, a session restart, shell commands, sockets, console output. Linux (POSIX) and Windows.
// Paths are UTF-8 everywhere; on Windows the wide (W) API is used and the program's manifest (engine/kosmos.manifest)
// makes the narrow C library calls UTF-8 too.
#include "core.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace kosmos::os {

#ifdef _WIN32
static std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}
static std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}
// one argument for CreateProcess's command line (the Microsoft C runtime's quoting rules)
static std::wstring quoteArg(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring o = L"\"";
  for (size_t i = 0;; i++) {
    size_t bs = 0;
    while (i < a.size() && a[i] == L'\\') i++, bs++;
    if (i == a.size()) {
      o.append(bs * 2, L'\\');
      break;
    }
    if (a[i] == L'"') o.append(bs * 2 + 1, L'\\');
    else o.append(bs, L'\\');
    o += a[i];
  }
  return o + L"\"";
}
static std::mutex g_procMu;
static std::unordered_map<long, HANDLE> g_procs;   // children we started: their handles (exit status, terminate)

// CreateProcessW; only the standard handles are inherited (never the sockets: a restarted editor takes its ports again)
static long createProcess(const std::wstring& exe, std::wstring cmd, bool inheritIO, DWORD flags, HANDLE out = nullptr) {
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  HANDLE hs[3] = {GetStdHandle(STD_INPUT_HANDLE), out ? out : GetStdHandle(STD_OUTPUT_HANDLE), out ? out : GetStdHandle(STD_ERROR_HANDLE)};
  std::vector<HANDLE> inherit;
  for (HANDLE h : hs) {
    DWORD f = 0;
    if (h && h != INVALID_HANDLE_VALUE && GetHandleInformation(h, &f) && std::find(inherit.begin(), inherit.end(), h) == inherit.end()) {
      SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
      inherit.push_back(h);
    }
  }
  bool useIO = (inheritIO || out) && !inherit.empty();
  std::vector<char> attrBuf;
  if (useIO) {
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = hs[0];
    si.StartupInfo.hStdOutput = hs[1];
    si.StartupInfo.hStdError = hs[2];
    SIZE_T sz = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &sz);
    attrBuf.resize(sz);
    auto* al = (LPPROC_THREAD_ATTRIBUTE_LIST)attrBuf.data();
    if (InitializeProcThreadAttributeList(al, 1, 0, &sz) &&
        UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(), inherit.size() * sizeof(HANDLE), nullptr, nullptr)) {
      si.lpAttributeList = al;
      flags |= EXTENDED_STARTUPINFO_PRESENT;
    }
  }
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(exe.empty() ? nullptr : exe.c_str(), cmd.data(), nullptr, nullptr, useIO, flags, nullptr, nullptr, &si.StartupInfo, &pi);
  if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
  if (!ok) return -1;
  CloseHandle(pi.hThread);
  std::lock_guard lk(g_procMu);
  g_procs[(long)pi.dwProcessId] = pi.hProcess;
  return (long)pi.dwProcessId;
}
#endif

std::string exePath() {
#ifdef _WIN32
  std::wstring b(32768, L'\0');
  DWORD n = GetModuleFileNameW(nullptr, b.data(), (DWORD)b.size());
  b.resize(n);
  return narrow(b);
#else
  std::error_code ec;
  auto p = std::filesystem::canonical("/proc/self/exe", ec);
  return ec ? std::string() : p.string();
#endif
}

std::string exeName(const std::string& base) {
#ifdef _WIN32
  return base + ".exe";
#else
  return base;
#endif
}

long pid() {
#ifdef _WIN32
  return (long)GetCurrentProcessId();
#else
  return (long)getpid();
#endif
}

bool processAlive(long p) {
  if (p <= 0) return false;
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, (DWORD)p);
  if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
  bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
  CloseHandle(h);
  return alive;
#else
  return kill((pid_t)p, 0) == 0 || errno == EPERM;
#endif
}

long spawn(const std::string& exe, const std::vector<std::string>& args, bool inheritIO) {
#ifdef _WIN32
  std::wstring we = wide(exe), cmd = quoteArg(we);
  for (auto& a : args) cmd += L" " + quoteArg(wide(a));
  return createProcess(we, cmd, inheritIO, 0);
#else
  std::vector<std::string> a = {exe};
  a.insert(a.end(), args.begin(), args.end());
  std::vector<char*> av;
  for (auto& x : a) av.push_back(x.data());
  av.push_back(nullptr);
  pid_t p = 0;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  if (!inheritIO) {
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", 1 /*O_WRONLY*/, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", 1, 0);
  }
  int rc = posix_spawn(&p, exe.c_str(), &fa, nullptr, av.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  return rc == 0 ? (long)p : -1;
#endif
}

bool processExited(long p) {
  if (p <= 0) return true;
#ifdef _WIN32
  std::lock_guard lk(g_procMu);
  auto it = g_procs.find(p);
  if (it == g_procs.end()) return !processAlive(p);
  if (WaitForSingleObject(it->second, 0) == WAIT_TIMEOUT) return false;
  CloseHandle(it->second);
  g_procs.erase(it);
  return true;
#else
  int st = 0;
  pid_t r = waitpid((pid_t)p, &st, WNOHANG);
  return r == (pid_t)p || (r < 0 && errno == ECHILD);
#endif
}

#ifdef _WIN32
static BOOL CALLBACK closeWindowsOf(HWND w, LPARAM lp) {   // asks a process's windows to close (SDL: SDL_QUIT)
  auto* st = (std::pair<DWORD, int>*)lp;
  DWORD p = 0;
  GetWindowThreadProcessId(w, &p);
  if (p == st->first) PostMessageW(w, WM_CLOSE, 0, 0), st->second++;
  return TRUE;
}
#endif

void terminate(long p) {
  if (p <= 0) return;
#ifdef _WIN32
  std::pair<DWORD, int> st{(DWORD)p, 0};   // the polite way first, like SIGTERM: the program saves and quits
  EnumWindows(closeWindowsOf, (LPARAM)&st);
  if (st.second) return;
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)p);
  if (h) TerminateProcess(h, 1), CloseHandle(h);
#else
  kill((pid_t)p, SIGTERM);
#endif
}

bool replaceProcess(const std::string& exe, const std::vector<std::string>& args) {
#ifdef _WIN32
  fflush(stdout);
  fflush(stderr);
  if (spawn(exe, args, true) < 0) return false;
  _exit(0);   // (the new program carries on; this one has shut down already)
#else
  std::vector<std::string> a = {exe};
  a.insert(a.end(), args.begin(), args.end());
  std::vector<char*> av;
  for (auto& x : a) av.push_back(x.data());
  av.push_back(nullptr);
  execv(exe.c_str(), av.data());
  return false;
#endif
}

void setEnv(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");   // ("" removes it)
#else
  if (value) setenv(name, value, 1);
  else unsetenv(name);
#endif
}

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

#ifdef _WIN32
static std::unordered_map<FILE*, long> g_pipes;
#endif
FILE* popenRead(const std::string& cmd) {
#ifdef _WIN32
  // cmd /c with its output on a pipe, without a console window popping up (_popen would show one from a GUI program)
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return nullptr;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  wchar_t comspec[MAX_PATH] = L"cmd.exe";
  GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH);
  std::wstring line = L"\"" + std::wstring(comspec) + L"\" /d /s /c \"" + wide(cmd) + L"\"";
  long p = createProcess(comspec, line, false, CREATE_NO_WINDOW, wr);
  CloseHandle(wr);
  if (p < 0) {
    CloseHandle(rd);
    return nullptr;
  }
  int fd = _open_osfhandle((intptr_t)rd, _O_RDONLY | _O_BINARY);
  FILE* f = fd >= 0 ? _fdopen(fd, "rb") : nullptr;
  if (!f) {
    CloseHandle(rd);
    return nullptr;
  }
  std::lock_guard lk(g_procMu);
  g_pipes[f] = p;
  return f;
#else
  return popen(cmd.c_str(), "r");
#endif
}

int pcloseRead(FILE* f) {
  if (!f) return -1;
#ifdef _WIN32
  long p = 0;
  {
    std::lock_guard lk(g_procMu);
    p = g_pipes[f];
    g_pipes.erase(f);
  }
  fclose(f);
  HANDLE h = nullptr;
  {
    std::lock_guard lk(g_procMu);
    if (auto it = g_procs.find(p); it != g_procs.end()) h = it->second, g_procs.erase(it);
  }
  if (!h) return -1;
  WaitForSingleObject(h, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(h, &code);
  CloseHandle(h);
  return (int)code;
#else
  return pclose(f);
#endif
}

const char* nullDevice() {
#ifdef _WIN32
  return "NUL";
#else
  return "/dev/null";
#endif
}

std::string shellQuote(const std::string& s) {
#ifdef _WIN32
  return "\"" + s + "\"";   // (cmd: Windows paths never hold a double quote)
#else
  std::string o = "'";
  for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return o + "'";
#endif
}

bool localTime(i64 t, std::tm& out) {
  std::time_t tt = (std::time_t)t;
#ifdef _WIN32
  return localtime_s(&out, &tt) == 0;
#else
  return localtime_r(&tt, &out) != nullptr;
#endif
}

void netInit() {
#ifdef _WIN32
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) KERR("network: WSAStartup failed (%d)", WSAGetLastError());
  });
#endif
}

void consoleInit() {
#ifdef _WIN32
  // a GUI-subsystem program has no console: started from cmd/PowerShell, print into that one (unless redirected)
  auto valid = [](DWORD which) {
    HANDLE h = GetStdHandle(which);
    return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
  };
  if (!valid(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
    if (!freopen("CONOUT$", "w", stdout)) return;
    if (!valid(STD_ERROR_HANDLE) && !freopen("CONOUT$", "w", stderr)) return;
  }
  SetConsoleOutputCP(CP_UTF8);
#endif
}

FILE* fopenUtf8(const std::string& path, const char* mode) {
#ifdef _WIN32
  return _wfopen(wide(path).c_str(), wide(mode).c_str());
#else
  return fopen(path.c_str(), mode);
#endif
}

bool readStdin(std::string& chunk) {
  char buf[4096];
#ifdef _WIN32
  DWORD n = 0;
  HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE || !ReadFile(h, buf, sizeof buf, &n, nullptr) || n == 0) return false;
#else
  ssize_t n;
  do n = ::read(0, buf, sizeof buf);
  while (n < 0 && errno == EINTR);
  if (n <= 0) return false;
#endif
  chunk.assign(buf, (size_t)n);
  return true;
}

void exitNow(int code) {
  fflush(nullptr);
#ifdef _WIN32
  TerminateProcess(GetCurrentProcess(), (UINT)code);
#endif
  _exit(code);
}

}  // namespace kosmos::os
