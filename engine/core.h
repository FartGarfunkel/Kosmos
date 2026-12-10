// core.h: the base every other engine file uses. Math types, logging, paths and files, JSON, hashing and random
// numbers, the job system (worker threads + a main-thread queue), and the command registry shared by the editor
// console, the live API (tools/kctl) and the game module.
#pragma once
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/norm.hpp>
#include <nlohmann/json.hpp>

namespace kosmos {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i8 = int8_t;
using i16 = int16_t;
using i32 = int32_t;
using i64 = int64_t;
using glm::dmat3;
using glm::dmat4;
using glm::dquat;
using glm::dvec2;
using glm::dvec3;
using glm::dvec4;
using glm::ivec2;
using glm::ivec3;
using glm::ivec4;
using glm::mat3;
using glm::mat4;
using glm::quat;
using glm::uvec3;
using glm::vec2;
using glm::vec3;
using glm::vec4;
using json = nlohmann::json;

constexpr double PI = 3.14159265358979323846;
constexpr double TAU = 2.0 * PI;

// ---- logging: printed to stdout and kept in a ring the editor console and the live API read -------------------------
enum class LogLevel : u8 { Trace, Info, Warn, Error, Agent };   // Agent: something an AI agent did (live API)
struct LogLine {
  u64 id;
  double time;
  LogLevel level;
  std::string text;
};
// (platform) MinGW: GNU printf formats (%zu, %lld), which vsnprintf follows there with __USE_MINGW_ANSI_STDIO
#if defined(__MINGW32__)
#define KOSMOS_PRINTF(f, a) __attribute__((format(gnu_printf, f, a)))
#elif defined(__GNUC__)
#define KOSMOS_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define KOSMOS_PRINTF(f, a)
#endif
void logMsg(LogLevel lvl, const char* fmt, ...) KOSMOS_PRINTF(2, 3);
std::vector<LogLine> logSince(u64 afterId, size_t max = 2000);   // lines with id > afterId
u64 logLastId();
#define KLOG(...) ::kosmos::logMsg(::kosmos::LogLevel::Info, __VA_ARGS__)
#define KWARN(...) ::kosmos::logMsg(::kosmos::LogLevel::Warn, __VA_ARGS__)
#define KERR(...) ::kosmos::logMsg(::kosmos::LogLevel::Error, __VA_ARGS__)
std::string strf(const char* fmt, ...) KOSMOS_PRINTF(1, 2);

// ---- paths and files ------------------------------------------------------------------------------------------------
// root(): the folder holding data/, shaders/, assets/ (the source tree in development, so edits hot-reload; the
// install folder in a package). user(): saves, settings, screenshots (~/.local/share/Kosmos unless --userdir).
namespace paths {
void init(const char* argv0, const std::string& userOverride);
const std::string& root();
const std::string& user();
const std::string& exeDir();
std::string data(std::string_view rel);   // root()/data/rel
std::string shader(std::string_view rel);  // root()/shaders/rel
std::string asset(std::string_view rel);   // root()/assets/rel
std::string userFile(std::string_view rel);
// the open game project: projects/<name>/ (project.json, game/ code, scenes/, assets/, data/)
void setProject(const std::string& dir);
const std::string& project();
std::string projectFile(std::string_view rel);
// (polishC) player mods (mods.cpp): a function that may answer projectFile(rel) with another file (an active mod's,
// or game data merged with mods' patches); "" keeps the project's own
void setProjectOverlay(std::function<std::string(std::string_view rel)> fn);
std::string projectName();
std::string mountPack(const std::string& pakFile, const std::string& userDir);   // export.cpp: data.pak -> root folder
}  // namespace paths
// "/x", "\\x" or "C:\\x" / "C:/x" (platform: Windows paths are absolute too)
inline bool isAbsPath(std::string_view p) {
  return !p.empty() && (p[0] == '/' || p[0] == '\\' || (p.size() > 2 && p[1] == ':' && (p[2] == '/' || p[2] == '\\')));
}
bool readFile(const std::string& path, std::string& out);
bool writeFile(const std::string& path, std::string_view data);   // makes parent folders
bool fileExists(const std::string& path);
i64 fileMTime(const std::string& path);   // 0 if missing
std::vector<std::string> listDir(const std::string& path, bool dirs = false);
bool loadJson(const std::string& path, json& out);
bool saveJson(const std::string& path, const json& j);

double nowSeconds();   // monotonic

// ---- the operating system (core_os.cpp): the few things Linux and Windows do differently. Paths are UTF-8. --------
namespace os {
std::string exePath();                         // this program's file
std::string exeName(const std::string& base);  // "kosmos" -> "kosmos" / "kosmos.exe"
long pid();
bool processAlive(long pid);
// starts exe with args (not counting argv[0]); -1 if it could not start. inheritIO: the child shares our stdout/stderr
long spawn(const std::string& exe, const std::vector<std::string>& args, bool inheritIO = true);
bool processExited(long pid);                  // (non-blocking; reaps a finished child)
void terminate(long pid);
// becomes exe (POSIX execv); Windows starts it and the caller exits. Returns only if that failed
bool replaceProcess(const std::string& exe, const std::vector<std::string>& args);
void setEnv(const char* name, const char* value);   // value nullptr: unset
void sleepMs(int ms);
FILE* popenRead(const std::string& cmd);       // a shell command's output (sh -c / cmd /c)
int pcloseRead(FILE* f);
const char* nullDevice();                      // "/dev/null" / "NUL" (for shell redirections)
std::string shellQuote(const std::string& s);  // one word for popenRead's shell
bool localTime(i64 t, std::tm& out);
void netInit();                                // sockets ready (Winsock); once, any thread
void consoleInit();                            // Windows: a GUI program prints into the console it was started from
FILE* fopenUtf8(const std::string& path, const char* mode);
// blocking read of what stdin has (raw: no C stdio, whose stream lock a blocked reader would hold while exit() flushes
// every stream: the dedicated server hung there). false at end of input or on an error
bool readStdin(std::string& chunk);
// ends the process now: no static destructors or DLL detach (after a finished shutdown). Windows' dedicated server
// uses it: a thread blocked reading the console kept ExitProcess from finishing (under Wine, for ever)
[[noreturn]] void exitNow(int code);
}  // namespace os

// ---- hashing and random numbers (deterministic everywhere: the galaxy and planets come from these) ------------------
inline u64 hash64(u64 x) {
  x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27; x *= 0x94d049bb133111ebULL;
  x ^= x >> 31; return x;
}
inline u64 hashCombine(u64 a, u64 b) { return hash64(a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2))); }
u64 hashString(std::string_view s);
struct Rng {
  u64 s;
  explicit Rng(u64 seed = 1) : s(hash64(seed ^ 0x2545F4914F6CDD1DULL)) {}
  u64 next() { s += 0x9e3779b97f4a7c15ULL; return hash64(s); }
  double uniform() { return (next() >> 11) * (1.0 / 9007199254740992.0); }   // [0,1)
  double range(double a, double b) { return a + (b - a) * uniform(); }
  int irange(int a, int b) { return a + int(next() % u64(b - a + 1)); }   // [a,b]
  double normal();
  bool chance(double p) { return uniform() < p; }
};

// ---- jobs: a priority queue of worker jobs; results come back through runOnMain -------------------------------------
class Jobs {
 public:
  ~Jobs() { stop(); }   // a joinable thread at exit would abort the program
  void start(int threads);
  void stop();
  void submit(std::function<void()> fn, int priority = 0);   // higher priority runs first
  void runOnMain(std::function<void()> fn);                   // queued, run by the main loop (any thread may call)
  void pumpMain(double budgetSec = 0.004);                     // main thread: run queued main jobs within a budget
  int queued() const { return queued_.load(); }
  int threads() const { return (int)workers_.size(); }
 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
  std::vector<std::thread> workers_;
  std::atomic<int> queued_{0};
};
Jobs& jobs();

// ---- commands: one registry for the editor console, the live API and game code ---------------------------------------
// A command takes its words (args[0] is its name) and returns JSON (a string, an object, or {"error":...}).
// Registrations remember the module that made them so a hot-reloaded game module's commands can be dropped.
using CommandFn = std::function<json(const std::vector<std::string>& args)>;
struct CommandInfo {
  std::string name, help;
  CommandFn fn;
  int module = 0;
};
void registerCommand(const std::string& name, const std::string& help, CommandFn fn);
json runCommand(const std::string& line);   // parses words ("quoted words" allowed)
// (polishC) a gate every command passes first: a non-empty answer refuses it with that error (the script debugger
// while it holds a script: only commands that cannot re-enter the paused scripts run)
void setCommandGate(std::function<std::string(const std::string& name)> gate);
const std::string& commandLine();           // the raw line of the command running now (for commands taking code: lua)
std::vector<std::string> splitWords(const std::string& line);
const std::vector<CommandInfo>& commands();
// modules: 0 = engine, 1.. = loaded game modules. Everything registered while a module is current is tagged with it.
int currentModule();
void setCurrentModule(int m);
void dropModuleCommands(int m);

// ---- settings (user()/settings.json): graphics, controls, last world... read and written as JSON ------------------
json& settings();
void saveSettings();

// ---- profiler: KPROFILE("name") times the enclosing scope (any thread; cheap when nobody looks) ---------------------
// The main thread's scopes nest (a per-frame tree: calls and milliseconds per scope, summed over the frame); worker
// threads' scopes are summed per name. profiler::frameMark() closes a frame (the main loop calls it). The editor's
// Profiler panel shows the history; `profile.start/stop/dump` record frames to a Chrome-trace JSON (Perfetto opens it).
namespace profiler {
int intern(const char* name);         // a stable id per scope name (KPROFILE does this once per call site)
void begin(int id);                   // main thread: push; workers: start a timer
void end(int id, double t0);
struct Entry {                        // one scope's total in a frame
  int id = 0, parent = -1, depth = 0; // parent: index into Frame::entries (-1 = top level)
  double ms = 0;
  int calls = 0;
};
struct Frame {
  u64 index = 0;
  double ms = 0;                      // wall time from the previous mark
  std::vector<Entry> entries;         // main thread, tree order (a parent before its children)
  std::vector<Entry> workers;         // worker threads, flat, summed over every thread
  std::vector<std::pair<int, double>> gpu;   // GPU stage times reported this frame (id, ms)
};
void gpu(const char* name, double ms);       // a GPU stage time for this frame (renderer timer queries)
void frameMark();                            // main thread, once per frame
const std::string& name(int id);
const std::vector<Frame>& history();         // the last ~600 frames, oldest first
bool capturing();
void captureStart();
void captureStop();
bool captureDump(const std::string& path, std::string* err = nullptr);   // Chrome trace events + a per-scope summary
json summary(int frames = 120);              // averages over the last frames (live API, tests)
bool isMainThread();
}  // namespace profiler
struct ProfileScope {
  int id;
  double t0;
  explicit ProfileScope(int i) : id(i), t0(nowSeconds()) { profiler::begin(i); }
  ~ProfileScope() { profiler::end(id, t0); }
  ProfileScope(const ProfileScope&) = delete;
  ProfileScope& operator=(const ProfileScope&) = delete;
};
#define KPROFILE_CAT2(a, b) a##b
#define KPROFILE_CAT(a, b) KPROFILE_CAT2(a, b)
#define KPROFILE(name)                                                                     \
  static const int KPROFILE_CAT(kprofId_, __LINE__) = ::kosmos::profiler::intern(name);    \
  ::kosmos::ProfileScope KPROFILE_CAT(kprof_, __LINE__)(KPROFILE_CAT(kprofId_, __LINE__))
// the same without a block: KPROFILE_BEGIN(x, "name"); ... KPROFILE_END(x); (no early return in between)
#define KPROFILE_BEGIN(var, name)                                                \
  static const int var##Id_ = ::kosmos::profiler::intern(name);                  \
  const double var##T0_ = ::kosmos::nowSeconds();                                \
  ::kosmos::profiler::begin(var##Id_)
#define KPROFILE_END(var) ::kosmos::profiler::end(var##Id_, var##T0_)

// small helpers
inline float saturate(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
template <class T> T sq(T x) { return x * x; }
std::string fmtBytes(double bytes);
std::string fmtDistance(double meters);

}  // namespace kosmos
