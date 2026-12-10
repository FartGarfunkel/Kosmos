// http.h (parity1): an HTTP/1.1 client for game code (leaderboards, web APIs, news feeds, telemetry, mod lists).
// Requests run on their own worker threads (never the frame); the callback runs on the main thread in a later frame.
//   http::get("http://example.com/scores?top=10", [](const http::Response& r) { if (r.ok()) KLOG("%s", r.body.c_str()); });
//   http::post("http://example.com/score", R"({"name":"Ann","score":12})", "application/json", cb);
// Redirects are followed; timeout per request (default 10 s); 4 requests run at once, more wait their turn.
// HTTPS (parity1b) through Mbed TLS 3.6: the server's certificate is always checked, against the system's CA store
// (Linux: the distribution's CA bundle; Windows: the certificate store) or a bundle given with setCaFile / Request::caFile.
// An untrusted or wrong-host certificate fails the request (error says which).
// Luau: http.get(url, fn[, {headers = {k = v}, timeout = s}]), http.post(url, body, fn[, {contentType, headers,
// timeout}]) (a table body is sent as JSON), http.request({method, url, body, headers, timeout}, fn) -> id;
// fn(res) gets {status, ok, body, error, headers, seconds}; res.json() decodes the body.
// Commands: http.get <url> (waits, at most 10 s: tests and tools), http.post <url> <body> [content-type], http.stats.
// Uses cpp-httplib (MIT, third_party/httplib) and Mbed TLS (Apache-2.0, third_party/mbedtls).
#pragma once
#include "core.h"

namespace kosmos::http {
struct Request {
  std::string method = "GET";
  std::string url;
  std::string body, contentType;
  std::vector<std::pair<std::string, std::string>> headers;
  float timeout = 10;                  // seconds (connect, and each read/write)
  std::string caFile;                  // https: trust this PEM bundle instead of the system's CA store
};
struct Response {
  int status = 0;                      // 0: no answer (see error)
  std::string body, error;
  std::vector<std::pair<std::string, std::string>> headers;
  double seconds = 0;                  // how long it took
  bool ok() const { return status >= 200 && status < 300; }
  std::string header(const std::string& name) const;   // case-insensitive, "" if none
};
using Callback = std::function<void(const Response&)>;

u32 request(Request r, Callback cb);   // async; the id (> 0)
u32 get(const std::string& url, Callback cb, std::vector<std::pair<std::string, std::string>> headers = {});
u32 post(const std::string& url, std::string body, const std::string& contentType, Callback cb, std::vector<std::pair<std::string, std::string>> headers = {});
Response fetch(const Request& r);      // blocking (worker threads, tools); not on the main thread of a running game
bool httpsAvailable();
void setCaFile(const std::string& pemFile);   // https: a PEM CA bundle for every request ("" = the system's store)
int pending();                         // requests in flight + answers not yet delivered
void registerHttp();                   // Engine::init: delivery each frame, http.* commands
}  // namespace kosmos::http
