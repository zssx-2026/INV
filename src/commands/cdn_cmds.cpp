/* 2.2.0: "inv cdn <path> [port]" — publish one file over HTTP for other
 * devices, with the live line the caller asked for: who connected, how fast the
 * bytes move, how much has been sent and how many devices are attached.
 *
 * The server is deliberately small: one file, Range support so a player or a
 * downloader can resume, one thread per device, and a one-second stats tick on
 * the console. It stops on Ctrl+C, after -duration <sec>, or with -once when
 * every attached device has finished. */

#include "vanadium/commands.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "vanadium/core.h"
#include "vanadium/gen.h"
#include "vanadium/i18n.h"

namespace vd {
namespace {

struct CdnState {
  std::string path;      /* absolute file path */
  std::string name;      /* file name shown to clients */
  u64 size = 0;
  u64 sent = 0;          /* bytes actually written to sockets */
  std::atomic<int> active{0};
  std::atomic<u64> total_sent{0};
  std::mutex log;
  std::atomic<bool> stop{false};
  std::atomic<bool> any_done{false};
};

std::string local_ip() {
  char host[256] = {};
  if (gethostname(host, sizeof(host) - 1) != 0) return "127.0.0.1";
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host, nullptr, &hints, &res) != 0 || res == nullptr) return "127.0.0.1";
  std::string out = "127.0.0.1";
  for (addrinfo* it = res; it != nullptr; it = it->ai_next) {
    char buf[INET_ADDRSTRLEN] = {};
    const sockaddr_in* sin = reinterpret_cast<const sockaddr_in*>(it->ai_addr);
    if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) == nullptr) continue;
    const std::string ip(buf);
    if (ip.rfind("127.", 0) == 0) continue;
    out = ip;
    break;
  }
  freeaddrinfo(res);
  return out;
}

void send_all(SOCKET s, const char* data, std::size_t len, CdnState& st) {
  std::size_t at = 0;
  while (at < len && !st.stop.load()) {
    const int n = ::send(s, data + at, static_cast<int>(len - at), 0);
    if (n <= 0) return;
    at += static_cast<std::size_t>(n);
    st.total_sent.fetch_add(static_cast<u64>(n));
  }
}

void handle_client(SOCKET cs, sockaddr_storage peer, CdnState& st) {
  char peer_text[INET_ADDRSTRLEN] = "unknown";
  if (peer.ss_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&peer)->sin_addr, peer_text,
              sizeof(peer_text));
  } else if (peer.ss_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(&peer)->sin6_addr, peer_text,
              sizeof(peer_text));
  }
  {
    std::lock_guard<std::mutex> lock(st.log);
    printf("One device from %s has connected.\n", peer_text);
    fflush(stdout);
  }
  st.active.fetch_add(1);

  std::string req;
  char buf[2048];
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline) {
    const int n = ::recv(cs, buf, sizeof(buf), 0);
    if (n <= 0) break;
    req.append(buf, static_cast<std::size_t>(n));
    if (req.find("\r\n\r\n") != std::string::npos) break;
  }
  std::string method = "GET", target = "/";
  {
    const std::size_t sp1 = req.find(' ');
    if (sp1 != std::string::npos) {
      method = req.substr(0, sp1);
      const std::size_t sp2 = req.find(' ', sp1 + 1);
      if (sp2 != std::string::npos) target = req.substr(sp1 + 1, sp2 - sp1 - 1);
    }
  }
  /* Any path serves the published file; "?n=<name>" only changes the label. */
  u64 start = 0;
  u64 end = st.size == 0 ? 0 : st.size - 1;
  const std::size_t rk = req.find("Range: bytes=");
  if (rk == std::string::npos) {
    const std::size_t rk2 = req.find("range: bytes=");
    if (rk2 != std::string::npos) {
      /* lowercase header */
    }
  }
  const std::size_t rr = req.find("bytes=");
  if (rr != std::string::npos) {
    const std::size_t line_end = req.find('\n', rr);
    std::string spec = req.substr(rr + 6, (line_end == std::string::npos ? req.size() : line_end) - rr - 6);
    while (!spec.empty() && (spec.back() == '\r' || spec.back() == ' ')) spec.pop_back();
    const std::size_t dash = spec.find('-');
    if (dash != std::string::npos) {
      const std::string a = spec.substr(0, dash);
      const std::string b = spec.substr(dash + 1);
      if (!a.empty()) start = static_cast<u64>(std::atoll(a.c_str()));
      if (!b.empty()) {
        const u64 want = static_cast<u64>(std::atoll(b.c_str()));
        if (want < end) end = want;
      }
    }
  }
  if (st.size == 0 || start > end) {
    const std::string head = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
    send_all(cs, head.data(), head.size(), st);
    st.active.fetch_sub(1);
    closesocket(cs);
    return;
  }
  const u64 length = end - start + 1;
  const bool partial = start != 0 || end + 1 != st.size;
  char header[512];
  int hn = 0;
  if (partial) {
    hn = std::snprintf(header, sizeof(header),
                      "HTTP/1.1 206 Partial Content\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %llu\r\nAccept-Ranges: bytes\r\n"
                      "Content-Range: bytes %llu-%llu/%llu\r\n"
                      "Content-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
                      static_cast<unsigned long long>(length),
                      static_cast<unsigned long long>(start),
                      static_cast<unsigned long long>(end),
                      static_cast<unsigned long long>(st.size), st.name.c_str());
  } else {
    hn = std::snprintf(header, sizeof(header),
                      "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %llu\r\nAccept-Ranges: bytes\r\n"
                      "Content-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
                      static_cast<unsigned long long>(length), st.name.c_str());
  }
  send_all(cs, header, static_cast<std::size_t>(hn), st);

  if (method != "HEAD") {
    std::ifstream in(st.path.c_str(), std::ios::binary);
    if (!in) {
      closesocket(cs);
      st.active.fetch_sub(1);
      return;
    }
    in.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    std::vector<char> chunk(256 * 1024);
    u64 left = length;
    while (left > 0 && !st.stop.load()) {
      const std::size_t want = static_cast<std::size_t>(std::min<u64>(left, chunk.size()));
      in.read(chunk.data(), static_cast<std::streamsize>(want));
      const std::streamsize got = in.gcount();
      if (got <= 0) break;
      send_all(cs, chunk.data(), static_cast<std::size_t>(got), st);
      left -= static_cast<u64>(got);
    }
  }
  shutdown(cs, SD_SEND);
  closesocket(cs);
  st.active.fetch_sub(1);
  st.any_done = true;
  {
    std::lock_guard<std::mutex> lock(st.log);
    printf("Connection from %s finished.\n", peer_text);
    fflush(stdout);
  }
}

}  // namespace

int cmd_cdn(App& app, const std::vector<std::string>& args) {
  std::string raw_path;
  int port = 8388;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::string& tok = args[i];
    if (tok == "-duration" || tok == "-bind") {
      ++i;
      continue;
    }
    if (tok.size() > 1 && tok[0] == '-') continue;
    if (raw_path.empty()) {
      raw_path = tok;
      continue;
    }
    if (port == 8388) port = std::atoi(tok.c_str());
  }
  if (raw_path.empty()) fail(3101, "cdn needs a file to publish", std::string());
  const std::string abs = fs::absolute(raw_path);
  if (!fs::is_file(abs)) fail(3101, msg("store.no_dir"), abs);

  CdnState st;
  st.path = abs;
  st.name = fs::filename(abs);
  st.size = static_cast<u64>(fs::size(abs));
  const double duration = [&]() {
    const std::string text = opt_value(args, "-duration", std::string());
    return text.empty() ? 0.0 : std::atof(text.c_str());
  }();
  const bool once = has_flag(args, "-once");
  const std::string bind_addr = opt_value(args, "-bind", std::string("0.0.0.0"));

  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) fail(3101, "winsock did not start", std::string());
  SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) fail(3101, "cannot create a socket", std::string());
  BOOL reuse = TRUE;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
             sizeof(reuse));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<unsigned short>(port));
  inet_pton(AF_INET, bind_addr.c_str(), &addr.sin_addr);
  if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    closesocket(listener);
    WSACleanup();
    fail(3101, "cannot bind the port (is it in use?)", std::to_string(port));
  }
  if (::listen(listener, 16) != 0) {
    closesocket(listener);
    WSACleanup();
    fail(3101, "cannot listen on the port", std::to_string(port));
  }
  {
    sockaddr_in actual{};
    int len = sizeof(actual);
    getsockname(listener, reinterpret_cast<sockaddr*>(&actual), &len);
    port = ntohs(actual.sin_port);
  }

  const std::string lan = local_ip();
  std::string link = "http://" + lan + ":" + std::to_string(port) + "/" + st.name;
  printf("File [%s] was published.\n", st.name.c_str());
  printf("Link: %s\n", link.c_str());
  printf("Local: http://127.0.0.1:%d/%s\n", port, st.name.c_str());
  printf("Size: %s  Port: %d\n", human_size(static_cast<i64>(st.size)).c_str(), port);
  fflush(stdout);

  const auto started = std::chrono::steady_clock::now();
  std::vector<std::thread> workers;
  u64 last_sent = 0;
  auto last_tick = started;
  u64 peak_rate = 0;
  while (!st.stop.load()) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(listener, &set);
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    const int ready = select(0, &set, nullptr, nullptr, &tv);
    if (ready > 0 && FD_ISSET(listener, &set)) {
      sockaddr_storage peer{};
      int peer_len = sizeof(peer);
      SOCKET cs = accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_len);
      if (cs != INVALID_SOCKET) {
        workers.emplace_back(handle_client, cs, peer, std::ref(st));
      }
    }
    const auto now = std::chrono::steady_clock::now();
    const double since = std::chrono::duration<double>(now - last_tick).count();
    if (since >= 1.0) {
      const u64 sent = st.total_sent.load();
      const u64 delta = sent - last_sent;
      const u64 rate = static_cast<u64>(static_cast<double>(delta) / since);
      if (rate > peak_rate) peak_rate = rate;
      const double elapsed = std::chrono::duration<double>(now - started).count();
      char line[320];
      std::snprintf(line, sizeof(line),
                    "%6.1f MB/s  %s sent  devices: %d  up: %.0fs  peak: %s/s  file: %s (%s)",
                    static_cast<double>(rate) / (1024.0 * 1024.0),
                    human_size(static_cast<i64>(sent)).c_str(), st.active.load(), elapsed,
                    human_size(static_cast<i64>(peak_rate)).c_str(), st.name.c_str(),
                    human_size(static_cast<i64>(st.size)).c_str());
      std::lock_guard<std::mutex> lock(st.log);
      printf("%s\n", line);
      fflush(stdout);
      last_sent = sent;
      last_tick = now;
    }
    if (duration > 0 && std::chrono::duration<double>(now - started).count() >= duration) break;
    if (once && st.any_done.load() && st.active.load() == 0) break;
  }
  st.stop = true;
  closesocket(listener);
  for (auto& w : workers) {
    if (w.joinable()) w.join();
  }
  WSACleanup();
  printf("Stopped. %s sent in total.\n", human_size(static_cast<i64>(st.total_sent.load())).c_str());
  fflush(stdout);
  if (app.json) {
    Json out = Json::object();
    out.set("file", Json(st.name));
    out.set("port", Json(static_cast<i64>(port)));
    out.set("bytes", Json(static_cast<i64>(st.total_sent.load())));
    app.ui.line(out.dump());
  }
  return 0;
}

}  // namespace vd
