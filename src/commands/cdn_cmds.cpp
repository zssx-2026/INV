/* 2.4.0: "inv cdn <path> [port]" — publish a file or a folder over HTTP for
 * other devices, with the live line the caller asked for: who connected, how
 * fast the bytes move, how much has been sent and how many devices are
 * attached. A folder serves a listing page plus every file under it; -password
 * gates the whole thing behind a shared key.
 *
 * The server is deliberately small: one thread per device, Range support so a
 * downloader can resume, and a one-second stats tick on the console. It stops
 * on Ctrl+C, after -duration <sec>, or with -once when every device is done. */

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
  std::string root;        /* absolute file, or the folder being published */
  std::string name;        /* file name, or the folder's name */
  bool is_dir = false;
  std::string password;    /* empty = open */
  u64 size = 0;            /* file size (a file publish only) */
  std::atomic<int> active{0};
  std::atomic<u64> total_sent{0};
  std::atomic<u64> requests{0};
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

std::string url_decode_light(const std::string& in) {
  std::string out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const char c = in[i];
    if (c == '%' && i + 2 < in.size()) {
      const auto hex = [](char h) -> int {
        if (h >= '0' && h <= '9') return h - '0';
        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
        if (h >= 'A' && h <= 'F') return h - 'A' + 10;
        return -1;
      };
      const int a = hex(in[i + 1]);
      const int b = hex(in[i + 2]);
      if (a >= 0 && b >= 0) {
        out.push_back(static_cast<char>((a << 4) | b));
        i += 2;
        continue;
      }
    }
    out.push_back(c == '+' ? ' ' : c);
  }
  return out;
}

std::string html_safe(const std::string& s) {
  std::string out;
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c);
    }
  }
  return out;
}

/* One directory level of the published folder as a small HTML page. */
std::string folder_page(const CdnState& st, const std::string& rel, const std::string& key) {
  const std::string dir = rel.empty() ? st.root : fs::join(st.root, rel);
  std::string page =
      "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + html_safe(st.name) +
      "</title><style>body{font-family:Segoe UI,Arial,sans-serif;background:#0d1117;color:#e6edf3;"
      "margin:24px} a{color:#7ee787;text-decoration:none} a:hover{text-decoration:underline}"
      " li{margin:6px 0} .muted{color:#8b949e}</style></head><body>";
  page += "<h1>" + html_safe(st.name) + (rel.empty() ? "" : "/" + html_safe(rel)) + "</h1><ul>";
  if (!rel.empty()) page += "<li><a href=\"/\">..</a></li>";
  std::string q = key.empty() ? std::string() : ("?k=" + key);
  try {
    std::vector<std::string> names;
    for (const auto& p : fs::list_dir(dir)) names.push_back(p);
    std::sort(names.begin(), names.end());
    for (const auto& entry : names) {
      const std::string child = rel.empty() ? entry : rel + "/" + entry;
      const std::string abs = fs::join(st.root, child);
      const bool is_dir = fs::is_dir(abs);
      if (!is_dir && !fs::is_file(abs)) continue;
      page += "<li><a href=\"/" + html_safe(child) + (is_dir ? "/" : "") + q + "\">" +
              html_safe(entry) + (is_dir ? "/" : "") + "</a>";
      if (!is_dir) {
        page += " <span class=\"muted\">" + human_size(fs::size(abs)) + "</span>";
      }
      page += "</li>";
    }
  } catch (...) {
  }
  page += "</ul></body></html>";
  return page;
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
  st.requests.fetch_add(1);

  std::string req;
  char buf[4096];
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
  std::string query;
  const std::size_t qpos = target.find('?');
  if (qpos != std::string::npos) {
    query = target.substr(qpos + 1);
    target = target.substr(0, qpos);
  }
  const auto query_val = [&query](const std::string& key) -> std::string {
    const std::string needle = key + "=";
    const std::size_t k = query.find(needle);
    if (k == std::string::npos) return std::string();
    std::string raw = query.substr(k + needle.size());
    const std::size_t amp = raw.find('&');
    if (amp != std::string::npos) raw = raw.substr(0, amp);
    return url_decode_light(raw);
  };
  const std::string key = query_val("k");

  if (!st.password.empty() && key != st.password) {
    const std::string head = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n"
                             "WWW-Authenticate: x-cdn-key\r\nConnection: close\r\n\r\n";
    send_all(cs, head.data(), head.size(), st);
    shutdown(cs, SD_SEND);
    closesocket(cs);
    st.active.fetch_sub(1);
    st.any_done = true;
    return;
  }

  std::string rel = url_decode_light(target);
  while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
  while (!rel.empty() && rel.back() == '/') rel.pop_back();
  if (rel.find("..") != std::string::npos) rel.clear();

  /* A folder publish answers "/" and real directories with a listing. */
  std::string disk = st.root;
  bool listing = false;
  if (st.is_dir) {
    if (rel.empty()) {
      listing = true;
    } else {
      disk = fs::join(st.root, rel);
      if (fs::is_dir(disk)) listing = true;
    }
  }
  if (listing) {
    const std::string page = folder_page(st, rel, st.password.empty() ? std::string() : st.password);
    char head[256];
    const int hn = std::snprintf(head, sizeof(head),
                                "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                                "Content-Length: %llu\r\nConnection: close\r\n\r\n",
                                static_cast<unsigned long long>(page.size()));
    send_all(cs, head, static_cast<std::size_t>(hn), st);
    if (method != "HEAD") send_all(cs, page.data(), page.size(), st);
    shutdown(cs, SD_SEND);
    closesocket(cs);
    st.active.fetch_sub(1);
    st.any_done = true;
    return;
  }
  if (!fs::is_file(disk)) {
    const std::string body = "<h1>404</h1>";
    char head[256];
    const int hn = std::snprintf(head, sizeof(head),
                                "HTTP/1.1 404 Not Found\r\nContent-Type: text/html\r\n"
                                "Content-Length: %llu\r\nConnection: close\r\n\r\n",
                                static_cast<unsigned long long>(body.size()));
    send_all(cs, head, static_cast<std::size_t>(hn), st);
    if (method != "HEAD") send_all(cs, body.data(), body.size(), st);
    shutdown(cs, SD_SEND);
    closesocket(cs);
    st.active.fetch_sub(1);
    st.any_done = true;
    return;
  }

  const u64 size = st.is_dir ? static_cast<u64>(fs::size(disk)) : st.size;
  const std::string file_name = st.is_dir ? fs::filename(disk) : st.name;
  u64 start = 0;
  u64 end = size == 0 ? 0 : size - 1;
  const std::size_t rr = req.find("bytes=");
  if (rr != std::string::npos) {
    const std::size_t line_end = req.find('\n', rr);
    std::string spec =
        req.substr(rr + 6, (line_end == std::string::npos ? req.size() : line_end) - rr - 6);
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
  if (size == 0 || start > end) {
    const std::string head = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
    send_all(cs, head.data(), head.size(), st);
    shutdown(cs, SD_SEND);
    closesocket(cs);
    st.active.fetch_sub(1);
    st.any_done = true;
    return;
  }
  const u64 length = end - start + 1;
  const bool partial = start != 0 || end + 1 != size;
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
                       static_cast<unsigned long long>(size), file_name.c_str());
  } else {
    hn = std::snprintf(header, sizeof(header),
                       "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                       "Content-Length: %llu\r\nAccept-Ranges: bytes\r\n"
                       "Content-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
                       static_cast<unsigned long long>(length), file_name.c_str());
  }
  send_all(cs, header, static_cast<std::size_t>(hn), st);

  if (method != "HEAD") {
    std::ifstream in(disk.c_str(), std::ios::binary);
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
  std::string password;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::string& tok = args[i];
    if (tok == "-duration" || tok == "-bind") {
      ++i;
      continue;
    }
    if (tok == "-password" || tok == "-token") {
      if (i + 1 < args.size()) password = args[++i];
      continue;
    }
    if (tok.size() > 1 && tok[0] == '-') continue;
    if (raw_path.empty()) {
      raw_path = tok;
      continue;
    }
    if (port == 8388) port = std::atoi(tok.c_str());
  }
  if (raw_path.empty()) fail(3101, "cdn needs a file or folder to publish", std::string());
  const std::string abs = fs::absolute(raw_path);
  const bool is_dir = fs::is_dir(abs);
  if (!is_dir && !fs::is_file(abs)) fail(3101, msg("store.no_dir"), abs);

  CdnState st;
  st.root = abs;
  st.name = fs::filename(abs);
  st.is_dir = is_dir;
  st.password = password;
  st.size = is_dir ? 0 : static_cast<u64>(fs::size(abs));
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
  const std::string suffix = password.empty() ? std::string() : ("?k=" + password);
  const std::string tail = is_dir ? std::string() : st.name;
  const std::string link =
      "http://" + lan + ":" + std::to_string(port) + "/" + tail + suffix;
  printf("File [%s] was published.\n", st.name.c_str());
  printf("Link: %s\n", link.c_str());
  printf("Local: http://127.0.0.1:%d/%s%s\n", port, tail.c_str(), suffix.c_str());
  if (is_dir) {
    printf("Folder: %d entries, listing at /  Password: %s\n",
           static_cast<int>(fs::list_dir(abs).size()), password.empty() ? "(none)" : "required");
  } else {
    printf("Size: %s  Port: %d  Password: %s\n", human_size(static_cast<i64>(st.size)).c_str(),
           port, password.empty() ? "(none)" : "required");
  }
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
      char line[360];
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
  printf("Stopped. %s sent in total, %llu request(s).\n",
         human_size(static_cast<i64>(st.total_sent.load())).c_str(),
         static_cast<unsigned long long>(st.requests.load()));
  fflush(stdout);
  if (app.json) {
    Json out = Json::object();
    out.set("file", Json(st.name));
    out.set("port", Json(static_cast<i64>(port)));
    out.set("bytes", Json(static_cast<i64>(st.total_sent.load())));
    out.set("requests", Json(static_cast<i64>(st.requests.load())));
    app.ui.line(out.dump());
  }
  return 0;
}

}  // namespace vd
