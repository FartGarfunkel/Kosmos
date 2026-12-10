// core.cpp: logging, paths/files, jobs, commands, settings. See core.h.
#include "core.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <queue>
#include <sstream>

namespace fs = std::filesystem;

namespace kosmos {

// ---- logging --------------------------------------------------------------------------------------------------------
namespace {
std::mutex g_logMu;
std::deque<LogLine> g_log;
u64 g_logId = 0;
const double g_t0 = nowSeconds();
}  // namespace

static std::string vstrf(const char* fmt, va_list ap) {
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(nullptr, 0, fmt, ap2);
  va_end(ap2);
  std::string s(n > 0 ? n : 0, '\0');
  if (n > 0) vsnprintf(s.data(), n + 1, fmt, ap);
  return s;
}

std::string strf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  return s;
}

void logMsg(LogLevel lvl, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  double t = nowSeconds() - g_t0;
  static const char* tag[] = {"trace", "info", "WARN", "ERROR", "agent"};
  {
    std::lock_guard lk(g_logMu);
    g_log.push_back({++g_logId, t, lvl, s});
    if (g_log.size() > 4000) g_log.pop_front();
  }
  FILE* out = lvl == LogLevel::Warn || lvl == LogLevel::Error ? stderr : stdout;
  fprintf(out, "[%8.3f %-5s] %s\n", t, tag[(int)lvl], s.c_str());
  fflush(out);
}

std::vector<LogLine> logSince(u64 afterId, size_t max) {
  std::lock_guard lk(g_logMu);
  std::vector<LogLine> r;
  for (auto it = g_log.rbegin(); it != g_log.rend() && it->id > afterId && r.size() < max; ++it) r.push_back(*it);
  std::reverse(r.begin(), r.end());
  return r;
}
u64 logLastId() {
  std::lock_guard lk(g_logMu);
  return g_logId;
}

// ---- paths and files ------------------------------------------------------------------------------------------------
namespace paths {
static std::string g_root, g_user, g_exe;

void init(const char* argv0, const std::string& userOverride) {
  std::error_code ec;
  std::string self = os::exePath();   // (platform) /proc/self/exe or GetModuleFileNameW
  fs::path exe = !self.empty() ? fs::path(self) : fs::absolute(argv0 ? argv0 : ".", ec);
  g_exe = exe.parent_path().string();
  // the root holds data/ and shaders/: $KOSMOS_ROOT, else walk up from the program (build/bin -> project), else cwd
  if (const char* r = getenv("KOSMOS_ROOT"); r && *r) g_root = r;
  else {
    fs::path p = exe.parent_path();
    for (int i = 0; i < 6 && !p.empty(); i++, p = p.parent_path())
      if (fs::exists(p / "data") && fs::exists(p / "shaders")) { g_root = p.string(); break; }
  }
  if (!userOverride.empty()) g_user = fs::absolute(userOverride).string();
  else {
#ifdef _WIN32
    const char* a = getenv("APPDATA");
    g_user = std::string(a ? a : ".") + "/Kosmos";
#else
    const char* x = getenv("XDG_DATA_HOME");
    const char* h = getenv("HOME");
    g_user = x && *x ? std::string(x) + "/Kosmos" : std::string(h ? h : ".") + "/.local/share/Kosmos";
#endif
  }
  fs::create_directories(g_user, ec);
  if (g_root.empty()) {   // (platform) an exported game: data.pak next to the program (export.cpp), else the cwd
    g_root = mountPack(g_exe + "/data.pak", g_user);
    if (g_root.empty()) g_root = fs::current_path().string();
  }
}
const std::string& root() { return g_root; }
const std::string& user() { return g_user; }
const std::string& exeDir() { return g_exe; }
std::string data(std::string_view rel) { return g_root + "/data/" + std::string(rel); }
std::string shader(std::string_view rel) { return g_root + "/shaders/" + std::string(rel); }
std::string asset(std::string_view rel) { return g_root + "/assets/" + std::string(rel); }
std::string userFile(std::string_view rel) { return g_user + "/" + std::string(rel); }
static std::string g_project;
void setProject(const std::string& dir) {
  std::error_code ec;
  g_project = fs::weakly_canonical(dir, ec).string();
}
const std::string& project() { return g_project; }
static std::function<std::string(std::string_view)> g_overlay;   // (polishC) player mods (mods.cpp)
void setProjectOverlay(std::function<std::string(std::string_view rel)> fn) { g_overlay = std::move(fn); }
std::string projectFile(std::string_view rel) {
  if (g_overlay)
    if (std::string o = g_overlay(rel); !o.empty()) return o;
  return g_project + "/" + std::string(rel);
}
std::string projectName() { return fs::path(g_project).filename().string(); }
}  // namespace paths

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}
bool writeFile(const std::string& path, std::string_view data) {
  std::error_code ec;
  fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string tmp = path + ".tmp";   // write then rename: a crash mid-write never leaves half a file
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f) return false;
    f.write(data.data(), (std::streamsize)data.size());
    if (!f) return false;
  }
  fs::rename(tmp, path, ec);
  return !ec;
}
bool fileExists(const std::string& path) {
  std::error_code ec;
  return fs::exists(path, ec);
}
i64 fileMTime(const std::string& path) {
  std::error_code ec;
  auto t = fs::last_write_time(path, ec);
  if (ec) return 0;
  return (i64)t.time_since_epoch().count();
}
std::vector<std::string> listDir(const std::string& path, bool dirs) {
  std::vector<std::string> r;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(path, ec))
    if (e.is_directory() == dirs) r.push_back(e.path().filename().string());
  std::sort(r.begin(), r.end());
  return r;
}
bool loadJson(const std::string& path, json& out) {
  std::string s;
  if (!readFile(path, s)) return false;
  try {
    out = json::parse(s, nullptr, true, true);   // comments allowed in data files
    return true;
  } catch (std::exception& e) {
    KERR("JSON %s: %s", path.c_str(), e.what());
    return false;
  }
}
bool saveJson(const std::string& path, const json& j) { return writeFile(path, j.dump(2)); }

double nowSeconds() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

u64 hashString(std::string_view s) {
  u64 h = 1469598103934665603ULL;
  for (char c : s) h = (h ^ (u8)c) * 1099511628211ULL;
  return hash64(h);
}

double Rng::normal() {
  double u1 = std::max(uniform(), 1e-12), u2 = uniform();
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(TAU * u2);
}

std::string fmtBytes(double b) {
  const char* u[] = {"B", "KB", "MB", "GB", "TB"};
  int i = 0;
  while (b >= 1024 && i < 4) b /= 1024, i++;
  return strf(i ? "%.1f %s" : "%.0f %s", b, u[i]);
}
std::string fmtDistance(double m) {
  double a = std::abs(m);
  if (a < 1000) return strf("%.1f m", m);
  if (a < 1e7) return strf("%.2f km", m / 1000);
  if (a < 1.496e11 * 0.01) return strf("%.0f Mm", m / 1e6);
  if (a < 9.461e15 * 0.01) return strf("%.3f AU", m / 1.496e11);
  return strf("%.2f ly", m / 9.461e15);
}

// ---- jobs -----------------------------------------------------------------------------------------------------------
struct Jobs::Impl {
  struct Job {
    int prio;
    u64 seq;
    std::function<void()> fn;
    bool operator<(const Job& o) const { return prio != o.prio ? prio < o.prio : seq > o.seq; }
  };
  std::mutex mu;
  std::condition_variable cv;
  std::priority_queue<Job> q;
  u64 seq = 0;
  bool quit = false;
  std::mutex mainMu;
  std::deque<std::function<void()>> mainQ;
};

void Jobs::start(int n) {
  impl_ = std::make_shared<Impl>();
  auto impl = impl_;
  for (int i = 0; i < n; i++)
    workers_.emplace_back([this, impl] {
      for (;;) {
        std::function<void()> fn;
        {
          std::unique_lock lk(impl->mu);
          impl->cv.wait(lk, [&] { return impl->quit || !impl->q.empty(); });
          if (impl->quit) return;
          fn = std::move(const_cast<Impl::Job&>(impl->q.top()).fn);
          impl->q.pop();
        }
        try {
          KPROFILE("job");   // every worker job (the Profiler panel's worker totals)
          fn();
        } catch (std::exception& e) {
          KERR("job threw: %s", e.what());
        }
        queued_--;
      }
    });
}
void Jobs::stop() {
  if (!impl_) return;
  {
    std::lock_guard lk(impl_->mu);
    impl_->quit = true;
  }
  impl_->cv.notify_all();
  for (auto& t : workers_) t.join();
  workers_.clear();
}
void Jobs::submit(std::function<void()> fn, int priority) {
  if (!impl_ || workers_.empty()) {   // no workers (tests): run now
    fn();
    return;
  }
  queued_++;
  {
    std::lock_guard lk(impl_->mu);
    impl_->q.push({priority, impl_->seq++, std::move(fn)});
  }
  impl_->cv.notify_one();
}
void Jobs::runOnMain(std::function<void()> fn) {
  std::lock_guard lk(impl_->mainMu);
  impl_->mainQ.push_back(std::move(fn));
}
void Jobs::pumpMain(double budget) {
  if (!impl_) return;
  KPROFILE("main-thread jobs");
  double t0 = nowSeconds();
  for (;;) {
    std::function<void()> fn;
    {
      std::lock_guard lk(impl_->mainMu);
      if (impl_->mainQ.empty()) return;
      fn = std::move(impl_->mainQ.front());
      impl_->mainQ.pop_front();
    }
    fn();
    if (nowSeconds() - t0 > budget) return;
  }
}
Jobs& jobs() {
  static Jobs j;
  return j;
}

// ---- commands -------------------------------------------------------------------------------------------------------
static std::vector<CommandInfo>& cmdList() {
  static std::vector<CommandInfo> v;
  return v;
}
static int g_module = 0;
int currentModule() { return g_module; }
void setCurrentModule(int m) { g_module = m; }

void registerCommand(const std::string& name, const std::string& help, CommandFn fn) {
  auto& v = cmdList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& c) { return c.name == name; }), v.end());
  v.push_back({name, help, std::move(fn), g_module});
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.name < b.name; });
}
const std::vector<CommandInfo>& commands() { return cmdList(); }
void dropModuleCommands(int m) {
  auto& v = cmdList();
  v.erase(std::remove_if(v.begin(), v.end(), [&](auto& c) { return c.module == m; }), v.end());
}

std::vector<std::string> splitWords(const std::string& line) {
  std::vector<std::string> w;
  std::string cur;
  bool q = false, any = false;
  for (char c : line) {
    if (c == '"') { q = !q; any = true; continue; }
    if (!q && (c == ' ' || c == '\t')) {
      if (any || !cur.empty()) w.push_back(cur);
      cur.clear();
      any = false;
      continue;
    }
    cur += c;
  }
  if (any || !cur.empty()) w.push_back(cur);
  return w;
}

static thread_local std::string g_cmdLine;
const std::string& commandLine() { return g_cmdLine; }
static std::function<std::string(const std::string&)> g_cmdGate;   // (polishC) setCommandGate
void setCommandGate(std::function<std::string(const std::string& name)> gate) { g_cmdGate = std::move(gate); }
json runCommand(const std::string& line) {
  auto w = splitWords(line);
  if (w.empty()) return json{{"error", "empty command"}};
  if (g_cmdGate)
    if (std::string refused = g_cmdGate(w[0]); !refused.empty()) return json{{"error", refused}};
  for (auto& c : cmdList())
    if (c.name == w[0]) {
      struct Keep {   // commands may run commands: the outer line comes back afterwards (also on a throw)
        std::string outer;
        ~Keep() { g_cmdLine = std::move(outer); }
      } keep{std::exchange(g_cmdLine, line)};
      try {
        return c.fn(w);
      } catch (std::exception& e) {
        return json{{"error", std::string("command failed: ") + e.what()}};
      }
    }
  return json{{"error", "unknown command '" + w[0] + "' (try: help)"}};
}

// ---- settings -------------------------------------------------------------------------------------------------------
json& settings() {
  static json s = [] {
    json j = json::object();
    loadJson(paths::userFile("settings.json"), j);
    if (!j.is_object()) j = json::object();
    return j;
  }();
  return s;
}
void saveSettings() { saveJson(paths::userFile("settings.json"), settings()); }

}  // namespace kosmos
