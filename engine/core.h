// core.h: the base every other engine file uses. Math types, logging, paths and files, JSON, hashing and random
// numbers, the job system (worker threads + a main-thread queue), and the command registry shared by the editor
// console, the live API (tools/kctl) and the game module.
#pragma once
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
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
void logMsg(LogLevel lvl, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
std::vector<LogLine> logSince(u64 afterId, size_t max = 2000);   // lines with id > afterId
u64 logLastId();
#define KLOG(...) ::kosmos::logMsg(::kosmos::LogLevel::Info, __VA_ARGS__)
#define KWARN(...) ::kosmos::logMsg(::kosmos::LogLevel::Warn, __VA_ARGS__)
#define KERR(...) ::kosmos::logMsg(::kosmos::LogLevel::Error, __VA_ARGS__)
std::string strf(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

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
std::string projectName();
}  // namespace paths
bool readFile(const std::string& path, std::string& out);
bool writeFile(const std::string& path, std::string_view data);   // makes parent folders
bool fileExists(const std::string& path);
i64 fileMTime(const std::string& path);   // 0 if missing
std::vector<std::string> listDir(const std::string& path, bool dirs = false);
bool loadJson(const std::string& path, json& out);
bool saveJson(const std::string& path, const json& j);

double nowSeconds();   // monotonic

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

// small helpers
inline float saturate(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
template <class T> T sq(T x) { return x * x; }
std::string fmtBytes(double bytes);
std::string fmtDistance(double meters);

}  // namespace kosmos
