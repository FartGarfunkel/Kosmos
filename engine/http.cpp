// http.cpp (parity1): the HTTP client (see http.h) on cpp-httplib (MIT, (c) 2017 yhirose; third_party/httplib).
#include "http.h"

// HTTPS through Mbed TLS (third_party/mbedtls, Apache-2.0): server certificates are checked against the system's CA
// store (Linux CA bundle files, the Windows certificate store) or http::setCaFile's bundle.
#define CPPHTTPLIB_MBEDTLS_SUPPORT
#ifdef _WIN32
#define CPPHTTPLIB_MBEDTLS_SINGLE_THREADED   // no Mbed TLS threading layer on Windows: TLS requests take turns (g_tlsTurn)
#endif
#include <httplib.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "app.h"

namespace kosmos::http {
namespace {
struct Job {
  u32 id = 0;
  Request req;
  Callback cb;
  Response res;
};
// one state for the process, never destroyed: worker threads may still be waiting on a socket at exit
struct State {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::shared_ptr<Job>> queue, done;
  std::vector<std::thread> workers;
  std::atomic<u32> next{1};
  std::atomic<int> inFlight{0};
  u64 sent = 0, answered = 0, failed = 0;
};
State& st() {
  static State* s = new State;
  return *s;
}
constexpr int WORKERS = 4;   // requests at once (more wait in the queue)

void work() {
  State& S = st();
  for (;;) {
    std::shared_ptr<Job> j;
    {
      std::unique_lock lk(S.m);
      S.cv.wait(lk, [&] { return !S.queue.empty(); });
      j = S.queue.front();
      S.queue.pop_front();
    }
    j->res = fetch(j->req);
    std::lock_guard lk(S.m);
    S.done.push_back(j);
  }
}

bool lowerEq(const std::string& a, const std::string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return tolower(x) == tolower(y); });
}

// main thread, every frame: answers to their callbacks
void deliver() {
  State& S = st();
  std::deque<std::shared_ptr<Job>> d;
  {
    std::lock_guard lk(S.m);
    d.swap(S.done);
  }
  for (auto& j : d) {
    S.inFlight--;
    (j->res.status ? S.answered : S.failed)++;
    if (!j->cb) continue;
    try {
      j->cb(j->res);
    } catch (const std::exception& e) {
      KERR("http: callback for %s: %s", j->req.url.c_str(), e.what());
    }
  }
}
}  // namespace

std::string Response::header(const std::string& name) const {
  for (auto& [k, v] : headers)
    if (lowerEq(k, name)) return v;
  return "";
}
bool httpsAvailable() { return true; }
static std::mutex g_caMutex;
static std::string g_caFile;
void setCaFile(const std::string& pemFile) {
  std::lock_guard lk(g_caMutex);
  g_caFile = pemFile;
}
#ifdef _WIN32
static std::mutex g_tlsTurn;
#endif

Response fetch(const Request& r) {
  Response out;
  double t0 = nowSeconds();
  size_t sep = r.url.find("://");
  std::string scheme = sep == std::string::npos ? "http" : r.url.substr(0, sep);
  std::string rest = sep == std::string::npos ? r.url : r.url.substr(sep + 3);
  for (auto& c : scheme) c = (char)tolower(c);
  if (scheme != "http" && scheme != "https") return out.error = "not an http(s) URL: " + r.url, out;
  const bool tls = scheme == "https";
  size_t slash = rest.find('/');
  std::string host = rest.substr(0, slash), path = slash == std::string::npos ? "/" : rest.substr(slash);
  if (host.empty()) return out.error = "no host in " + r.url, out;
  try {
#ifdef _WIN32
    std::unique_lock turn(g_tlsTurn, std::defer_lock);
    if (tls) turn.lock();
#endif
    httplib::Client cli(scheme + "://" + host);
    if (tls) {
      cli.enable_server_certificate_verification(true);   // (the default; never switched off)
      std::string ca;
      {
        std::lock_guard lk(g_caMutex);
        ca = r.caFile.empty() ? g_caFile : r.caFile;
      }
      if (!ca.empty()) cli.set_ca_cert_path(ca);
    }
    time_t sec = (time_t)std::max(1.0f, r.timeout);
    cli.set_connection_timeout(sec);
    cli.set_read_timeout(sec);
    cli.set_write_timeout(sec);
    cli.set_follow_location(true);
    httplib::Request q;
    q.method = r.method.empty() ? "GET" : r.method;
    for (auto& c : q.method) c = (char)toupper(c);
    q.path = path;
    for (auto& [k, v] : r.headers) q.headers.emplace(k, v);
    if (!r.contentType.empty()) q.headers.emplace("Content-Type", r.contentType);
    if (q.headers.find("User-Agent") == q.headers.end()) q.headers.emplace("User-Agent", "Kosmos");
    q.body = r.body;
    auto res = cli.send(q);
    if (!res) {
      out.error = httplib::to_string(res.error());
      if (res.error() == httplib::Error::SSLServerVerification) out.error += " (the server's certificate is not trusted)";
      else if (res.error() == httplib::Error::SSLServerHostnameVerification) out.error += " (the certificate is for another host)";
    }
    else {
      out.status = res->status;
      out.body = std::move(res->body);
      for (auto& [k, v] : res->headers) out.headers.push_back({k, v});
    }
  } catch (const std::exception& e) {
    out.error = e.what();
  }
  out.seconds = nowSeconds() - t0;
  return out;
}

u32 request(Request r, Callback cb) {
  State& S = st();
  auto j = std::make_shared<Job>();
  j->id = S.next++;
  j->req = std::move(r);
  j->cb = std::move(cb);
  std::lock_guard lk(S.m);
  if (S.workers.empty())
    for (int i = 0; i < WORKERS; i++) {
      S.workers.emplace_back(work);
      S.workers.back().detach();
    }
  S.queue.push_back(j);
  S.inFlight++;
  S.sent++;
  S.cv.notify_one();
  return j->id;
}
u32 get(const std::string& url, Callback cb, std::vector<std::pair<std::string, std::string>> headers) {
  Request r;
  r.url = url;
  r.headers = std::move(headers);
  return request(std::move(r), std::move(cb));
}
u32 post(const std::string& url, std::string body, const std::string& contentType, Callback cb, std::vector<std::pair<std::string, std::string>> headers) {
  Request r;
  r.method = "POST";
  r.url = url;
  r.body = std::move(body);
  r.contentType = contentType.empty() ? "application/octet-stream" : contentType;
  r.headers = std::move(headers);
  return request(std::move(r), std::move(cb));
}
int pending() { return st().inFlight.load(); }

static json toJson(const Response& r, bool withBody) {
  json h = json::object();
  for (auto& [k, v] : r.headers) h[k] = v;
  json j = {{"status", r.status}, {"ok", r.ok()}, {"seconds", r.seconds}, {"bytes", r.body.size()}, {"headers", h}};
  if (!r.error.empty()) j["error"] = r.error;
  if (withBody) j["body"] = r.body.size() > 65536 ? r.body.substr(0, 65536) + "..." : r.body;
  return j;
}

void registerHttp() {
  engine().addUpdateHook([](double) { deliver(); });
  registerCommand("http.get", "http.get <url>: fetch a URL and wait for it (at most 10 s; game code uses http::get, which never waits)", [](auto& a) -> json {
    if (a.size() < 2) return json{{"error", "http.get <url>"}};
    Request r;
    r.url = a[1];
    return toJson(fetch(r), true);
  });
  registerCommand("http.post", "http.post <url> <body> [content-type]: send and wait for the answer (at most 10 s)", [](auto& a) -> json {
    if (a.size() < 3) return json{{"error", "http.post <url> <body> [content-type]"}};
    Request r;
    r.method = "POST";
    r.url = a[1];
    r.body = a[2];
    r.contentType = a.size() > 3 ? a[3] : "application/json";
    return toJson(fetch(r), true);
  });
  registerCommand("http.stats", "http.stats: requests sent, answered, failed, in flight", [](auto&) -> json {
    State& S = st();
    std::lock_guard lk(S.m);
    return {{"sent", S.sent}, {"answered", S.answered}, {"failed", S.failed}, {"inFlight", S.inFlight.load()}, {"https", httpsAvailable()}};
  });
}
}  // namespace kosmos::http
