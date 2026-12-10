// profiler.cpp: the KPROFILE scope timer (core.h). The main thread keeps a tree of scopes per frame (first call
// order, calls and time summed); worker threads add to flat per-name totals under a lock (jobs are coarse: a few
// thousand scopes a second at most). profiler::frameMark() closes a frame into a 600-frame history the editor's
// Profiler panel draws. A capture (profile.start/stop) also keeps every scope as an event and writes a Chrome-trace
// JSON (chrome://tracing, ui.perfetto.dev) with a per-scope summary next to the events.
#include <algorithm>
#include <deque>
#include <map>

#include "core.h"

namespace kosmos::profiler {

namespace {
std::mutex g_nameMu;
std::deque<std::string> g_names;            // id -> name (a deque: references stay valid as it grows)
std::unordered_map<std::string, int> g_ids;
const std::thread::id g_main = std::this_thread::get_id();   // the engine library loads on the main thread

struct Open { int id, entry; };
std::vector<Open> g_stack;                  // main thread only
std::vector<Entry> g_cur;
std::vector<std::pair<int, double>> g_gpu;
double g_lastMark = 0;
u64 g_frameIndex = 0;
std::vector<Frame> g_hist;
constexpr size_t kHistory = 600;

std::mutex g_workMu;
std::map<int, Entry> g_work;

struct Ev { int id; int tid; double t0, t1; };
std::atomic<bool> g_capturing{false};
std::mutex g_capMu;
std::vector<Ev> g_events;
std::vector<std::pair<double, double>> g_capFrames;   // (start, ms) per captured frame
std::vector<Frame> g_capHist;                         // captured frames (summary)
double g_capT0 = 0;
constexpr size_t kMaxEvents = 4'000'000;
std::atomic<int> g_nextTid{1};
thread_local int t_tid = 0;
}  // namespace

bool isMainThread() { return std::this_thread::get_id() == g_main; }

int intern(const char* name) {
  std::lock_guard lk(g_nameMu);
  auto it = g_ids.find(name);
  if (it != g_ids.end()) return it->second;
  int id = (int)g_names.size();
  g_names.emplace_back(name);
  g_ids[name] = id;
  return id;
}
const std::string& name(int id) {
  std::lock_guard lk(g_nameMu);
  static const std::string none = "?";
  return id >= 0 && id < (int)g_names.size() ? g_names[id] : none;
}

void begin(int id) {
  if (!isMainThread()) return;
  int parent = g_stack.empty() ? -1 : g_stack.back().entry;
  int e = -1;
  for (int i = (int)g_cur.size() - 1; i > parent; i--)
    if (g_cur[i].parent == parent && g_cur[i].id == id) { e = i; break; }
  if (e < 0) {
    Entry en;
    en.id = id;
    en.parent = parent;
    en.depth = (int)g_stack.size();
    g_cur.push_back(en);
    e = (int)g_cur.size() - 1;
  }
  g_stack.push_back({id, e});
}

void end(int id, double t0) {
  double t1 = nowSeconds();
  double ms = (t1 - t0) * 1000.0;
  bool main = isMainThread();
  if (main) {
    if (g_stack.empty()) return;
    Entry& en = g_cur[g_stack.back().entry];
    en.ms += ms;
    en.calls++;
    g_stack.pop_back();
  } else {
    std::lock_guard lk(g_workMu);
    Entry& en = g_work[id];
    en.id = id;
    en.ms += ms;
    en.calls++;
  }
  if (g_capturing.load(std::memory_order_relaxed)) {
    if (!main && !t_tid) t_tid = g_nextTid++;
    std::lock_guard lk(g_capMu);
    if (g_events.size() < kMaxEvents) g_events.push_back({id, main ? 0 : t_tid, t0, t1});
  }
}

void gpu(const char* nm, double ms) {
  if (ms > 0) g_gpu.push_back({intern(nm), ms});
}

void frameMark() {
  double now = nowSeconds();
  Frame f;
  f.index = g_frameIndex++;
  f.ms = g_lastMark > 0 ? (now - g_lastMark) * 1000.0 : 0.0;
  g_lastMark = now;
  if (g_stack.empty()) {
    f.entries = std::move(g_cur);
    g_cur.clear();
  } else {   // marked inside a scope: keep the open scopes' places, zero the totals
    f.entries = g_cur;
    for (auto& e : g_cur) e.ms = 0, e.calls = 0;
  }
  {
    std::lock_guard lk(g_workMu);
    for (auto& [id, e] : g_work) f.workers.push_back(e);
    g_work.clear();
  }
  f.gpu = std::move(g_gpu);
  g_gpu.clear();
  if (g_capturing) {
    std::lock_guard lk(g_capMu);
    g_capFrames.push_back({now - f.ms / 1000.0, f.ms});
    if (g_capHist.size() < 100000) g_capHist.push_back(f);
  }
  g_hist.push_back(std::move(f));
  if (g_hist.size() > kHistory) g_hist.erase(g_hist.begin(), g_hist.begin() + (g_hist.size() - kHistory));
}

const std::vector<Frame>& history() { return g_hist; }
bool capturing() { return g_capturing; }

void captureStart() {
  std::lock_guard lk(g_capMu);
  g_events.clear();
  g_capFrames.clear();
  g_capHist.clear();
  g_capT0 = nowSeconds();
  g_capturing = true;
}
void captureStop() { g_capturing = false; }

// totals keyed by the scope's path ("frame/render/shadows"), averaged over frames
static json summarize(const std::vector<Frame>& frames, size_t from) {
  struct Acc { double ms = 0, max = 0; double calls = 0; int depth = 0; };
  std::map<std::string, Acc> main, work, gpuAcc;
  std::vector<std::string> order;
  double frameMs = 0, frameMax = 0;
  size_t n = 0;
  for (size_t i = from; i < frames.size(); i++, n++) {
    const Frame& f = frames[i];
    frameMs += f.ms;
    frameMax = std::max(frameMax, f.ms);
    std::vector<std::string> paths(f.entries.size());
    for (size_t k = 0; k < f.entries.size(); k++) {
      const Entry& e = f.entries[k];
      paths[k] = (e.parent >= 0 ? paths[e.parent] + "/" : std::string()) + name(e.id);
      auto [it, fresh] = main.try_emplace(paths[k]);
      if (fresh) order.push_back(paths[k]);
      it->second.ms += e.ms;
      it->second.max = std::max(it->second.max, e.ms);
      it->second.calls += e.calls;
      it->second.depth = e.depth;
    }
    for (auto& e : f.workers) {
      Acc& a = work[name(e.id)];
      a.ms += e.ms, a.calls += e.calls, a.max = std::max(a.max, e.ms);
    }
    for (auto& [id, ms] : f.gpu) {
      Acc& a = gpuAcc[name(id)];
      a.ms += ms, a.calls += 1, a.max = std::max(a.max, ms);
    }
  }
  json r;
  double dn = std::max<size_t>(n, 1);
  r["frames"] = n;
  r["frameMs"] = frameMs / dn;
  r["frameMaxMs"] = frameMax;
  r["fps"] = frameMs > 0 ? 1000.0 * dn / frameMs : 0.0;
  json m = json::array();
  for (auto& p : order) {
    Acc& a = main[p];
    m.push_back({{"scope", p}, {"avgMs", a.ms / dn}, {"maxMs", a.max}, {"callsPerFrame", a.calls / dn}, {"depth", a.depth}});
  }
  r["main"] = m;
  json w = json::array();
  for (auto& [k, a] : work) w.push_back({{"scope", k}, {"avgMsPerFrame", a.ms / dn}, {"maxMs", a.max}, {"callsPerFrame", a.calls / dn}});
  std::sort(w.begin(), w.end(), [](const json& a, const json& b) { return a["avgMsPerFrame"].get<double>() > b["avgMsPerFrame"].get<double>(); });
  r["workers"] = w;
  json g = json::object();
  for (auto& [k, a] : gpuAcc) g[k] = a.ms / dn;
  r["gpuMs"] = g;
  return r;
}

json summary(int frames) {
  size_t from = g_hist.size() > (size_t)std::max(frames, 1) ? g_hist.size() - frames : 0;
  return summarize(g_hist, from);
}

bool captureDump(const std::string& path, std::string* err) {
  std::lock_guard lk(g_capMu);
  if (g_events.empty() && g_capFrames.empty()) {
    if (err) *err = "nothing captured (profile.start first)";
    return false;
  }
  json ev = json::array();
  auto us = [](double t) { return std::max(0.0, (t - g_capT0) * 1e6); };
  ev.push_back({{"name", "process_name"}, {"ph", "M"}, {"pid", 1}, {"args", {{"name", "Kosmos"}}}});
  ev.push_back({{"name", "thread_name"}, {"ph", "M"}, {"pid", 1}, {"tid", 0}, {"args", {{"name", "main"}}}});
  for (auto& [t0, ms] : g_capFrames)
    ev.push_back({{"name", "frame"}, {"cat", "frame"}, {"ph", "X"}, {"pid", 1}, {"tid", 1000}, {"ts", us(t0)}, {"dur", ms * 1000.0}});
  for (auto& e : g_events)
    ev.push_back({{"name", name(e.id)}, {"cat", e.tid ? "worker" : "main"}, {"ph", "X"}, {"pid", 1}, {"tid", e.tid}, {"ts", us(e.t0)},
                  {"dur", (e.t1 - e.t0) * 1e6}});
  json out;
  out["traceEvents"] = ev;
  out["displayTimeUnit"] = "ms";
  out["summary"] = summarize(g_capHist, 0);
  out["events"] = g_events.size();
  out["truncated"] = g_events.size() >= kMaxEvents;
  if (!writeFile(path, out.dump())) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  return true;
}

}  // namespace kosmos::profiler
