/* 2.7.0: "inv cdn <path> [port]" — publish files over HTTP for other devices,
 * with a live console: every line is timestamped and follows the active
 * language, each client gets its own thread, and the operator can type commands
 * while the server runs (copy / add / del / refresh). */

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
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "vanadium/core.h"
#include "vanadium/gen.h"
#include "vanadium/i18n.h"

namespace vd {
namespace {

struct CdnFile {
  int id = 0;
  std::string path;    /* absolute path on disk */
  std::string name;    /* what the URL shows */
  std::string status;  /* "normal" or "error" */
  u64 size = 0;
  u64 sent = 0;
};

struct CdnState {
  std::mutex mu;
  std::vector<CdnFile> files;
  int next_id = 1;
  std::string password;
  int port = 0;
  std::atomic<u64> total_sent{0};
  std::atomic<u64> requests{0};
  std::atomic<int> active{0};
  std::atomic<bool> stop{false};
  std::atomic<bool> any_done{false};
  std::mutex log_mu;
  std::vector<std::pair<std::string, int>> pending; /* same line, one-second bucket */
  std::map<int, u64> live_sent;   /* file id -> bytes sent so far this run */
  std::map<int, u64> live_last;   /* file id -> bytes at the previous tick */
  std::map<int, u64> live_rate;   /* file id -> bytes/second at the last tick */
  std::map<int, int> live_requests; /* file id -> how many times it was served */
};

std::mutex g_print;
FILE* g_log_file = nullptr; /* -logfile: every console line is mirrored here */
bool g_ascii_only = false;  /* -ascii: stay in English even under zh-cn */
bool g_quiet = false;       /* -quiet: only errors and the closing summary */

std::string tr(const char* en, const char* zh) {
  if (g_ascii_only) return std::string(en);
  return language() == LANG_ZH_CN ? std::string(zh) : std::string(en);
}

std::string stamp() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &now);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
  return buf;
}

void cdn_line(const std::string& text) {
  std::lock_guard<std::mutex> lock(g_print);
  printf("[%s] %s\n", stamp().c_str(), text.c_str());
  if (g_log_file != nullptr) {
    fprintf(g_log_file, "[%s] %s\n", stamp().c_str(), text.c_str());
    fflush(g_log_file);
  }
  fflush(stdout);
}

/* Events raised within the same second are merged: one line, "[N]" when the
   same text was raised N times, which keeps a burst of devices readable. */
void cdn_event(CdnState& st, const std::string& text) {
  std::lock_guard<std::mutex> lock(st.log_mu);
  for (auto& item : st.pending) {
    if (item.first == text) {
      ++item.second;
      return;
    }
  }
  st.pending.emplace_back(text, 1);
}

void cdn_flush(CdnState& st) {
  std::vector<std::pair<std::string, int>> batch;
  {
    std::lock_guard<std::mutex> lock(st.log_mu);
    batch.swap(st.pending);
  }
  for (const auto& item : batch) {
    std::string line = item.first;
    if (item.second > 1) line += " [" + std::to_string(item.second) + "]";
    cdn_line(line);
  }
}

void cdn_raw(const std::string& text) {
  std::lock_guard<std::mutex> lock(g_print);
  printf("%s\n", text.c_str());
  if (g_log_file != nullptr) {
    fprintf(g_log_file, "%s\n", text.c_str());
    fflush(g_log_file);
  }
  fflush(stdout);
}

std::string fill(std::string tmpl, const std::vector<std::string>& args) {
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string needle = "%" + std::to_string(i + 1);
    const std::size_t at = tmpl.find(needle);
    if (at != std::string::npos) tmpl.replace(at, needle.size(), args[i]);
  }
  return tmpl;
}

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

u64 send_all(SOCKET s, const char* data, std::size_t len, CdnState& st) {
  std::size_t at = 0;
  while (at < len && !st.stop.load()) {
    const int n = ::send(s, data + at, static_cast<int>(len - at), 0);
    if (n <= 0) break;
    at += static_cast<std::size_t>(n);
    st.total_sent.fetch_add(static_cast<u64>(n));
  }
  return static_cast<u64>(at);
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

std::wstring widen(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
  return out;
}
/* Fixed-width cells: clip with "..." when too long, pad with spaces when short,
   so every column starts at the same screen position on every line. */
std::string pad_right(std::string s, std::size_t width) {
  if (s.size() > width) s = s.substr(0, width - 3) + "...";
  if (s.size() < width) s.append(width - s.size(), ' ');
  return s;
}

/* A strong-enough validator: size and modification time, quoted. */
std::string etag_of(const std::string& path) {
  const i64 size = fs::size(path);
  const i64 mtime = fs::mtime_ms(path);
  return "\"" + std::to_string(size) + "-" + std::to_string(mtime) + "\"";
}

std::string pad_left(const std::string& s, std::size_t width) {
  if (s.size() >= width) return s;
  return std::string(width - s.size(), ' ') + s;
}

std::string url_of(const CdnState& st, const CdnFile& f) {
  return "http://" + local_ip() + ":" + std::to_string(st.port) + "/" + f.name;
}

void copy_to_clipboard(const std::string& text) {
  if (!OpenClipboard(nullptr)) return;
  EmptyClipboard();
  const int wide_len = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wide_len + 1) * sizeof(wchar_t));
  if (mem != nullptr) {
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem));
    if (dst != nullptr) {
      MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), dst, wide_len);
      dst[wide_len] = 0;
      GlobalUnlock(mem);
      SetClipboardData(CF_UNICODETEXT, mem);
    }
  }
  CloseClipboard();
}

void add_file_locked(CdnState& st, const std::string& abs, int* count) {
  if (!fs::is_file(abs)) return;
  for (const auto& f : st.files) {
    if (f.path == abs) return;
  }
  CdnFile f;
  f.id = st.next_id++;
  f.path = abs;
  f.name = fs::filename(abs);
  f.size = static_cast<u64>(fs::size(abs));
  f.status = "normal";
  st.files.push_back(f);
  if (count != nullptr) ++(*count);
}

void add_path(CdnState& st, const std::string& abs, int* count) {
  if (fs::is_file(abs)) {
    std::lock_guard<std::mutex> lock(st.mu);
    add_file_locked(st, abs, count);
    return;
  }
  if (!fs::is_dir(abs)) return;
  std::vector<std::string> stack{abs};
  while (!stack.empty()) {
    const std::string dir = stack.back();
    stack.pop_back();
    for (const auto& child : fs::list_dir(dir)) {
      const std::string full = fs::join(dir, child);
      if (fs::is_dir(full)) {
        stack.push_back(full);
      } else if (fs::is_file(full)) {
        std::lock_guard<std::mutex> lock(st.mu);
        add_file_locked(st, full, count);
      }
    }
  }
}

void refresh_data(CdnState& st, std::vector<CdnFile*> picked) {
  for (CdnFile* f : picked) {
    if (fs::is_file(f->path)) {
      f->size = static_cast<u64>(fs::size(f->path));
      f->status = "normal";
    } else {
      f->status = "error";
    }
  }
}

/* One console command, e.g. "copy.url.all", "add.path C:\x\y.bin". */
void run_command(CdnState& st, const std::string& line) {
  std::istringstream is(line);
  std::string cmd;
  is >> cmd;
  if (cmd.empty()) return;
  std::string rest;
  std::getline(is, rest);
  while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.erase(rest.begin());
  while (!rest.empty() && (rest.back() == '\r' || rest.back() == '\n')) rest.pop_back();

  const auto say = [](const char* en, const char* zh, const std::vector<std::string>& args) {
    cdn_line(fill(tr(en, zh), args));
  };

  if (cmd == "copy.url.all" || cmd.rfind("copy.url.", 0) == 0) {
    const bool by_id = cmd.find("fileid") != std::string::npos;
    const bool by_name = cmd.find("filename") != std::string::npos;
    std::lock_guard<std::mutex> lock(st.mu);
    std::string text;
    int n = 0;
    for (const auto& f : st.files) {
      const bool hit = (!by_id && !by_name) ||
                       (by_id && std::to_string(f.id) == rest) || (by_name && f.name == rest);
      if (!hit) continue;
      if (!text.empty()) text += "\r\n";
      text += url_of(st, f);
      ++n;
    }
    if (n > 0) copy_to_clipboard(text);
    say("%1 file(s) url is/are copied.", "复制了%1个文件的URL。", {std::to_string(n)});
    return;
  }
  if (cmd.rfind("copy.fileid", 0) == 0) {
    const bool by_name = cmd.find("name") != std::string::npos;
    std::lock_guard<std::mutex> lock(st.mu);
    std::string text;
    int n = 0;
    for (const auto& f : st.files) {
      const bool hit = !by_name || f.name == rest;
      if (!hit) continue;
      if (!text.empty()) text += "\r\n";
      text += std::to_string(f.id);
      ++n;
    }
    if (n > 0) copy_to_clipboard(text);
    say("%1 file(s) ID is/are copied.", "复制了%1个文件的ID。", {std::to_string(n)});
    return;
  }
  if (cmd.rfind("add", 0) == 0) {
    int count = 0;
    /* A wildcard expands over its own folder, so add.path *.wav works. */
    if (rest.find('*') != std::string::npos || rest.find('?') != std::string::npos) {
      const std::string abs = fs::absolute(rest);
      const std::string dir = fs::parent(abs);
      const std::string pattern = fs::filename(abs);
      for (const auto& child : fs::list_dir(dir)) {
        if (gen::glob_match(pattern, child)) add_path(st, fs::join(dir, child), &count);
      }
    } else {
      add_path(st, fs::absolute(rest), &count);
    }
    say("%1 file(s) is/are added.", "添加了%1个文件。", {std::to_string(count)});
    return;
  }
  if (cmd.rfind("del", 0) == 0) {
    const bool by_id = cmd.find("id") != std::string::npos;
    std::lock_guard<std::mutex> lock(st.mu);
    int removed = 0;
    for (auto it = st.files.begin(); it != st.files.end();) {
      const bool hit = by_id ? (std::to_string(it->id) == rest) : (it->name == rest);
      if (hit) {
        it = st.files.erase(it);
        ++removed;
      } else {
        ++it;
      }
    }
    say("%1 file(s) is/are deleted.", "删除了%1个文件。", {std::to_string(removed)});
    return;
  }
  if (cmd.rfind("refresh", 0) == 0) {
    const bool data = cmd.find("data") != std::string::npos;
    const bool by_id = cmd.find("id") != std::string::npos;
    const bool by_name = cmd.find("name") != std::string::npos;
    std::lock_guard<std::mutex> lock(st.mu);
    std::vector<CdnFile*> picked;
    for (auto& f : st.files) {
      const bool hit = (!by_id && !by_name) ||
                       (by_id && std::to_string(f.id) == rest) || (by_name && f.name == rest);
      if (hit) picked.push_back(&f);
    }
    if (data) {
      refresh_data(st, picked);
      say("%1 file(s) data is/are refreshed.", "刷新了%1个文件的数据。",
          {std::to_string(picked.size())});
    } else {
      for (CdnFile* f : picked) {
        f->status = fs::is_file(f->path) ? "normal" : "error";
      }
      say("%1 file(s) status is/are refreshed.", "刷新了%1个文件的状态。",
          {std::to_string(picked.size())});
    }
    return;
  }
  if (cmd == "exit" || cmd == "quit" || cmd == "stop") {
    st.stop = true;
    return;
  }
  say("Unknown command: %1", "未知命令：%1", {cmd});
}

std::string folder_page(const CdnState& st, const std::vector<CdnFile>& files,
                        const std::string& key) {
  std::string page =
      "<!doctype html><html><head><meta charset=\"utf-8\"><title>inv cdn</title><style>"
      "body{font-family:Segoe UI,Arial,sans-serif;background:#0d1117;color:#e6edf3;margin:24px}"
      " a{color:#7ee787;text-decoration:none} a:hover{text-decoration:underline}"
      " li{margin:6px 0} .muted{color:#8b949e} table{border-collapse:collapse}"
      " td,th{border:1px solid #30363d;padding:6px 10px;text-align:left}</style></head><body>";
  page += "<h1>" + html_safe(st.password.empty() ? std::string("inv cdn") : std::string("inv cdn")) +
          "</h1><table><tr><th>Filename</th><th>FileID</th><th>Size</th><th>Status</th></tr>";
  const std::string q = key.empty() ? std::string() : ("?k=" + key);
  for (const auto& f : files) {
    page += "<tr><td><a href=\"/" + html_safe(f.name) + q + "\">" + html_safe(f.name) +
            "</a></td><td>" + std::to_string(f.id) + "</td><td class=\"muted\">" +
            human_size(static_cast<i64>(f.size)) + "</td><td class=\"muted\">" + f.status +
            "</td></tr>";
  }
  page += "</table></body></html>";
  return page;
}

void handle_client(SOCKET cs, sockaddr_storage peer, CdnState& st) {
  const auto transfer_start = std::chrono::steady_clock::now();
  const u64 sent_before = st.total_sent.load();
  char peer_text[INET_ADDRSTRLEN] = "unknown";
  if (peer.ss_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&peer)->sin_addr, peer_text,
              sizeof(peer_text));
  } else if (peer.ss_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(&peer)->sin6_addr, peer_text,
              sizeof(peer_text));
  }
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
  cdn_event(st, fill(tr("An device from %1 has connected to %2, click [here] to stop.",
                        "来自 %1 的设备已连接到 %2，点击[这里]停止。"),
                     {std::string(peer_text),
                      "http://" + local_ip() + ":" + std::to_string(st.port) + target}));

  if (!st.password.empty() && key != st.password) {
    cdn_event(st, fill(tr("Error:[401 %1 needs the key]", "错误：[401 %1 需要口令]"), {target}));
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

  /* Find the file the request names: by URL name, by id, or ?id=. */
  std::string wanted = rel;
  const std::string id_query = query_val("id");
  if (!id_query.empty()) wanted = id_query;
  std::string disk;
  CdnFile* picked = nullptr;
  bool listing = rel.empty();
  {
    std::lock_guard<std::mutex> lock(st.mu);
    for (auto& f : st.files) {
      if (f.name == wanted || std::to_string(f.id) == wanted) {
        picked = &f;
        disk = f.path;
        break;
      }
    }
    if (listing) {
      const std::string page = folder_page(st, st.files, st.password.empty() ? std::string() : st.password);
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
  }
  if (picked == nullptr || !fs::is_file(disk)) {
    cdn_event(st, fill(tr("Error:[404 %1 not found]", "错误：[404 找不到 %1]"), {target}));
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

  const u64 size = static_cast<u64>(fs::size(disk));
  const std::string etag = etag_of(disk);
  {
    std::lock_guard<std::mutex> lock(st.mu);
    st.live_requests[picked->id] += 1;
  }
  if (req.find("If-None-Match: " + etag) != std::string::npos) {
    const std::string head = "HTTP/1.1 304 Not Modified\r\nETag: " + etag +
                             "\r\nConnection: close\r\n\r\n";
    send_all(cs, head.data(), head.size(), st);
    shutdown(cs, SD_SEND);
    closesocket(cs);
    st.active.fetch_sub(1);
    st.any_done = true;
    return;
  }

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
    cdn_event(st, fill(tr("Error:[416 bad range for %1]", "错误：[416 %1 的范围无效]"), {target}));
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
                       "Content-Length: %llu\r\nAccept-Ranges: bytes\r\nETag: %s\r\n"
                       "Content-Range: bytes %llu-%llu/%llu\r\n"
                       "Content-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
                       static_cast<unsigned long long>(length),
                       etag.c_str(), static_cast<unsigned long long>(start),
                       static_cast<unsigned long long>(end),
                       static_cast<unsigned long long>(size), picked->name.c_str());
  } else {
    hn = std::snprintf(header, sizeof(header),
                       "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                       "Content-Length: %llu\r\nAccept-Ranges: bytes\r\nETag: %s\r\n"
                       "Content-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
                       static_cast<unsigned long long>(length), etag.c_str(),
                       picked->name.c_str());
  }
  send_all(cs, header, static_cast<std::size_t>(hn), st);
  if (method != "HEAD") {
    /* Paths like D:\丁陈子豪\音乐\x.wav are UTF-8, not ANSI: open through the wide API. */
    std::ifstream in(widen(disk).c_str(), std::ios::binary);
    if (in) {
      in.seekg(static_cast<std::streamoff>(start), std::ios::beg);
      std::vector<char> chunk(1024 * 1024);
      u64 left = length;
      while (left > 0 && !st.stop.load()) {
        const std::size_t want = static_cast<std::size_t>(std::min<u64>(left, chunk.size()));
        in.read(chunk.data(), static_cast<std::streamsize>(want));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        const u64 wrote = send_all(cs, chunk.data(), static_cast<std::size_t>(got), st);
        {
          std::lock_guard<std::mutex> lock(st.mu);
          st.live_sent[picked->id] += wrote;
        }
        left -= static_cast<u64>(got);
      }
    }
  }
  shutdown(cs, SD_SEND);
  closesocket(cs);
  st.active.fetch_sub(1);
  st.any_done = true;
  {
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - transfer_start).count();
    const u64 bytes = st.total_sent.load() - sent_before;
    const u64 rate = seconds > 0.001 ? static_cast<u64>(static_cast<double>(bytes) / seconds) : 0;
    cdn_event(st, fill(tr("Transfer finished: %1 (%2 in %3s, average %4/s)",
                          "传输完成：%1（%2，用时 %3s，平均 %4/s）"),
                       {picked->name, human_size(static_cast<i64>(bytes)),
                        std::to_string(static_cast<int>(seconds * 10) / 10.0).substr(0, 4),
                        human_size(static_cast<i64>(rate))}));
  }
}

}  // namespace

int cmd_cdn(App& app, const std::vector<std::string>& args) {
  std::string raw_path;
  int port = 8388;
  std::string password;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::string& tok = args[i];
    if (tok == "-duration" || tok == "-bind" || tok == "-maxconn" || tok == "-logfile") {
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
    port = std::atoi(tok.c_str());
  }
  if (raw_path.empty()) fail(3101, "cdn needs a file or folder to publish", std::string());
  const std::string abs = fs::absolute(raw_path);
  if (!fs::is_file(abs) && !fs::is_dir(abs)) fail(3101, msg("store.no_dir"), abs);

  CdnState st;
  st.password = password;
  {
    int count = 0;
    add_path(st, abs, &count);
  }
  if (st.files.empty()) fail(3101, "nothing to publish there", abs);
  const double duration = [&]() {
    const std::string text = opt_value(args, "-duration", std::string());
    return text.empty() ? 0.0 : std::atof(text.c_str());
  }();
  const bool once = has_flag(args, "-once");
  g_ascii_only = has_flag(args, "-ascii");
  g_quiet = app.quiet || has_flag(args, "-quiet");
  const std::string maxconn_text = opt_value(args, "-maxconn", std::string());
  const int maxconn = maxconn_text.empty() ? 0 : std::atoi(maxconn_text.c_str());
  const std::string logfile = opt_value(args, "-logfile", std::string());
  if (!logfile.empty()) {
    g_log_file = _wfopen(widen(logfile).c_str(), L"ab");
    if (g_log_file == nullptr) fail(1002, "cannot open the log file", logfile);
  }
  std::string bind_addr = opt_value(args, "-bind", std::string());
  if (bind_addr.empty() || bind_addr == "all" || bind_addr == "*") bind_addr = "0.0.0.0";
  if (bind_addr == "localhost" || bind_addr == "local") bind_addr = "127.0.0.1";
  if (bind_addr == "lan" || bind_addr == "intranet") bind_addr = local_ip();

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
  st.port = port;
  const std::string lan = local_ip();
  const std::string key_suffix = password.empty() ? std::string() : ("?k=" + password);
  /* The advertised host follows the bind: 0.0.0.0 reaches every interface, so
     the table uses the LAN address; a narrower bind uses what it was given. */
  const std::string public_host = (bind_addr == "0.0.0.0") ? lan : bind_addr;

  cdn_line(tr("Server starting...", "服务器启动中……"));
  cdn_line(fill(tr("Server is started on %1.", "服务器已在 %1 上启动。"), {std::to_string(port)}));
  cdn_line(fill(tr("Listening on %1:%2 (localhost, LAN and 0.0.0.0 all reach it).",
                   "监听 %1:%2（localhost、内网与 0.0.0.0 都可以访问）。"),
                {bind_addr, std::to_string(port)}));
  if (!g_quiet) cdn_raw(tr("File URLs:", "文件链接："));
  if (!g_quiet) cdn_raw(pad_right(tr("Filename(Click to copy)", "文件名（点击复制）"), 32) + "  " +
           pad_left(tr("FileID(Click to copy)", "文件ID（点击复制）"), 21) + "  " +
           tr("URL(Click to copy)", "URL（点击复制）"));
  for (const auto& f : st.files) {
    std::string url = "http://" + public_host + ":" + std::to_string(port) + "/" + f.name + key_suffix;
    if (url.size() > 60) url = url.substr(0, 57) + "...";
    if (!g_quiet) cdn_raw(pad_right(f.name, 32) + "  " + pad_left(std::to_string(f.id), 21) + "  " + url);
  }
  if (!g_quiet) cdn_raw(fill(tr("Page URL(Click to copy): %1", "页面链接（点击复制）：%1"),
               {"http://" + public_host + ":" + std::to_string(port) + "/" + key_suffix}));
  if (!g_quiet) cdn_raw(fill(tr("Local URL: %1", "本地链接：%1"),
               {"http://127.0.0.1:" + std::to_string(port) + "/" + key_suffix}));
  if (!g_quiet) cdn_raw(fill(tr("LAN URL: %1", "内网链接：%1"),
               {"http://" + lan + ":" + std::to_string(port) + "/" + key_suffix}));
  if (!g_quiet) cdn_raw(fill(tr("Wildcard URL: %1", "通配链接：%1"),
               {"http://0.0.0.0:" + std::to_string(port) + "/" + key_suffix}));

  /* Console: read commands from stdin while the server runs. */
  std::thread console([&st]() {
    std::string line;
    while (!st.stop.load() && std::getline(std::cin, line)) {
      run_command(st, line);
    }
  });

  const auto started = std::chrono::steady_clock::now();
  std::vector<std::thread> workers;
  u64 last_sent = 0;
  auto last_tick = started;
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
        const int live = st.active.fetch_add(1);
        if (maxconn > 0 && live >= maxconn) {
          st.active.fetch_sub(1);
          const std::string busy =
              "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\nContent-Length: 0\r\n"
              "Connection: close\r\n\r\n";
          send_all(cs, busy.data(), busy.size(), st);
          shutdown(cs, SD_SEND);
          closesocket(cs);
          cdn_event(st, tr("Error:[503 too many connections]", "错误：[503 连接数已满]"));
          continue;
        }
        /* Full-speed sends: no Nagle delay, a wide kernel buffer, and the
           handler reads in 1 MB slabs. */
        BOOL nodelay = TRUE;
        setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay),
                   sizeof(nodelay));
        int sndbuf = 1024 * 1024;
        setsockopt(cs, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf),
                   sizeof(sndbuf));
        workers.emplace_back(handle_client, cs, peer, std::ref(st));
      }
    }
    const auto now = std::chrono::steady_clock::now();
    const double since = std::chrono::duration<double>(now - last_tick).count();
    if (since >= 1.0) {
      const u64 sent = st.total_sent.load();
      const u64 delta = sent - last_sent;
      const u64 rate = static_cast<u64>(static_cast<double>(delta) / since);
      bool all_ok = true;
      {
        std::lock_guard<std::mutex> lock(st.mu);
        for (const auto& f : st.files) {
          if (f.status != "normal") all_ok = false;
        }
      }
      const std::string status = all_ok ? std::string("normal") : std::string("error");
      cdn_flush(st);
      /* Per-file download speed: what moved since the previous tick. */
      std::string busiest;
      std::vector<std::string> active_lines;
      {
        std::lock_guard<std::mutex> lock(st.mu);
        u64 best = 0;
        std::string best_name;
        for (auto& f : st.files) {
          const u64 now_bytes = st.live_sent[f.id];
          const u64 prev = st.live_last[f.id];
          const u64 rate_file = static_cast<u64>(static_cast<double>(now_bytes - prev) / since);
          st.live_last[f.id] = now_bytes;
          st.live_rate[f.id] = rate_file;
          if (rate_file > best) {
            best = rate_file;
            best_name = f.name;
          }
          if (rate_file > 0) {
            active_lines.push_back(fill(
                tr("File:[%1] Speed:[%2/s] Sent:[%3/%4]",
                   "文件：[%1] 速度：[%2/s] 已传：[%3/%4]"),
                {pad_right(f.name, 24), pad_right(human_size(static_cast<i64>(rate_file)), 10),
                 pad_right(human_size(static_cast<i64>(now_bytes)), 10),
                 human_size(static_cast<i64>(f.size))}));
          }
        }
        if (best > 0) {
          busiest = best_name + " " + human_size(static_cast<i64>(best)) + "/s";
        }
      }
      if (!g_quiet) {
        cdn_line(fill(tr("File status:[%1] Download speed:[%2] Upload speed:[%3] Connection:[%4] "
                         "Totaldown:[%5] Totalup:[%6]",
                         "文件状态：[%1] 下载速度：[%2] 上传速度：[%3] 连接数：[%4] 总下载：[%5] 总上传：[%6]"),
                      {pad_right(status, 6),
                       pad_right(human_size(static_cast<i64>(rate)) + "/s", 10), "0 B/s      ",
                       pad_left(std::to_string(st.active.load()), 3),
                       pad_right(human_size(static_cast<i64>(sent)), 10), "0 B"}) +
                  (busiest.empty() ? std::string() : " Busiest:[" + busiest + "]"));
        for (const auto& line : active_lines) cdn_line(line);
      }
      last_sent = sent;
      last_tick = now;
    }
    if (duration > 0 && std::chrono::duration<double>(now - started).count() >= duration) break;
    if (once && st.any_done.load() && st.active.load() == 0) {
      /* Every published file must have been served at least once. */
      bool all_served = true;
      {
        std::lock_guard<std::mutex> lock(st.mu);
        for (const auto& f : st.files) {
          if (st.live_requests[f.id] == 0) {
            all_served = false;
            break;
          }
        }
      }
      if (all_served) break;
    }
  }
  st.stop = true;
  closesocket(listener);
  for (auto& w : workers) {
    if (w.joinable()) w.join();
  }
  if (console.joinable()) console.detach();
  WSACleanup();
  cdn_flush(st);
  if (g_log_file != nullptr) {
    fclose(g_log_file);
    g_log_file = nullptr;
  }
  cdn_line(fill(tr("Stopped. %1 sent in total, %2 request(s).", "已停止。共发送 %1，%2 个请求。"),
               {human_size(static_cast<i64>(st.total_sent.load())),
                std::to_string(st.requests.load())}));
  /* 2.14.0: where the bytes went, file by file. */
  {
    std::lock_guard<std::mutex> lock(st.mu);
    for (const auto& f : st.files) {
      const u64 bytes = st.live_sent[f.id];
      const int reqs = st.live_requests[f.id];
      if (bytes == 0 && reqs == 0) continue;
      cdn_line(fill(tr("Summary: %1 served %2 time(s), %3 of %4",
                       "汇总：%1 被请求 %2 次，%3 / %4"),
                    {pad_right(f.name, 24), pad_left(std::to_string(reqs), 3),
                     pad_right(human_size(static_cast<i64>(bytes)), 10),
                     human_size(static_cast<i64>(f.size))}));
    }
  }
  if (app.json) {
    Json out = Json::object();
    out.set("port", Json(static_cast<i64>(port)));
    out.set("bytes", Json(static_cast<i64>(st.total_sent.load())));
    out.set("requests", Json(static_cast<i64>(st.requests.load())));
    app.ui.line(out.dump());
  }
  return 0;
}

}  // namespace vd
