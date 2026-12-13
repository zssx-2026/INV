/* Infinity Ologin browser login: a loopback HTTP listener captures the redirect
   back from the Infinity login page. After the user signs in with their Infinity
   account, the page returns to http://127.0.0.1:<port>/callback with
   ?infinity_user=<user>&infinity_ns=<namespace>&state=<state>; we read the user
   and namespace off that request and hand them back to the login command. */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include <string>

#include "vanadium/core.h"
#include "vanadium/remote.h"

namespace vd::remote {
namespace {

#ifdef _WIN32
SOCKET g_listen = INVALID_SOCKET;
bool g_wsa = false;

bool ensure_wsa() {
  if (g_wsa) return true;
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
  g_wsa = true;
  return true;
}

int hex_val(char h) {
  if (h >= '0' && h <= '9') return h - '0';
  if (h >= 'a' && h <= 'f') return h - 'a' + 10;
  if (h >= 'A' && h <= 'F') return h - 'A' + 10;
  return -1;
}

/* Percent-decode a query value; '+' means space (form encoding). */
std::string url_decode(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '+') {
      out.push_back(' ');
      continue;
    }
    if (c == '%' && i + 2 < text.size()) {
      const int hi = hex_val(text[i + 1]);
      const int lo = hex_val(text[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>(hi * 16 + lo));
        i += 2;
        continue;
      }
    }
    out.push_back(c);
  }
  return out;
}

std::string query_value(const std::string& query, const std::string& key) {
  std::size_t pos = 0;
  while (pos <= query.size()) {
    const std::size_t amp = query.find('&', pos);
    const std::string pair =
        query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
    const std::size_t eq = pair.find('=');
    if (eq != std::string::npos && pair.compare(0, eq, key) == 0) {
      return url_decode(pair.substr(eq + 1));
    }
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return {};
}
#endif

}  // namespace

int ologin_listen(int& port_out) {
#ifdef _WIN32
  if (!ensure_wsa()) return -1;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return -1;
  BOOL yes = TRUE;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = 0; /* ephemeral */
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    closesocket(s);
    return -1;
  }
  if (listen(s, 4) != 0) {
    closesocket(s);
    return -1;
  }
  int len = static_cast<int>(sizeof(addr));
  if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    closesocket(s);
    return -1;
  }
  port_out = ntohs(addr.sin_port);
  g_listen = s;
  return 0;
#else
  (void)port_out;
  return -1;
#endif
}

bool ologin_serve_once(int timeout_ms, std::string& user, std::string& ns) {
#ifdef _WIN32
  if (g_listen == INVALID_SOCKET) return false;
  const i64 deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 1);
  const std::string ok_body =
      "<!doctype html><meta charset=\"utf-8\"><title>inv login</title>"
      "<body style=\"font-family:system-ui,-apple-system,Segoe UI,sans-serif;"
      "text-align:center;padding:64px;color:#17203a\">"
      "<h2>Signed in to Infinity</h2>"
      "<p>You can close this tab and return to the terminal.</p></body>";
  const std::string wait_body =
      "<!doctype html><meta charset=\"utf-8\"><title>inv login</title>"
      "<body style=\"font-family:system-ui,-apple-system,Segoe UI,sans-serif;"
      "text-align:center;padding:64px;color:#17203a\">"
      "<h2>Not signed in yet</h2>"
      "<p>Sign in to Infinity in this browser, then reopen the inv login link.</p></body>";
  while (true) {
    const i64 remain = deadline - now_ms();
    if (remain <= 0) return false;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(g_listen, &set);
    timeval tv{};
    tv.tv_sec = static_cast<long>(remain / 1000);
    tv.tv_usec = static_cast<long>((remain % 1000) * 1000);
    if (select(0, &set, nullptr, nullptr, &tv) <= 0) return false;
    SOCKET c = accept(g_listen, nullptr, nullptr);
    if (c == INVALID_SOCKET) continue;
    char buf[8192];
    const int n = recv(c, buf, sizeof(buf) - 1, 0);
    if (n <= 0) { /* browser preconnect or connection dropped without data */
      closesocket(c);
      continue;
    }
    buf[n] = '\0';
    const std::string req(buf, static_cast<std::size_t>(n));
    /* Request line: "GET /callback?infinity_user=..&infinity_ns=.. HTTP/1.1" */
    std::string target;
    const std::size_t sp = req.find(' ');
    if (sp != std::string::npos) {
      const std::size_t sp2 = req.find(' ', sp + 1);
      target = req.substr(sp + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp - 1);
    }
    std::string query;
    const std::size_t q = target.find('?');
    if (q != std::string::npos) query = target.substr(q + 1);
    std::string next_user = query_value(query, "infinity_user");
    std::string next_ns = query_value(query, "infinity_ns");
    /* The deployed Infinity OAuth/ologin page redirects back with
       token/auther/status=approved (measured from views/auth.js), not the
       infinity_user/ns the older docs describe. Accept either contract. */
    const std::string status = query_value(query, "status");
    const std::string auther = query_value(query, "auther");
    if (next_user.empty() && status == "approved") {
      next_user = auther.empty() ? std::string("approved") : ("approved:" + auther);
      next_ns = "infinity";
    }
    const std::string& body = next_user.empty() ? wait_body : ok_body;
    const std::string resp =
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(body.size()) +
        "\r\nConnection: close\r\n\r\n" + body;
    send(c, resp.data(), static_cast<int>(resp.size()), 0);
    closesocket(c);
    if (!next_user.empty()) {
      user = next_user;
      ns = next_ns;
      return true;
    }
    /* Empty bounce (page opened without a session): keep waiting. */
  }
#else
  (void)timeout_ms;
  (void)user;
  (void)ns;
  return false;
#endif
}

void ologin_close() {
#ifdef _WIN32
  if (g_listen != INVALID_SOCKET) {
    closesocket(g_listen);
    g_listen = INVALID_SOCKET;
  }
#endif
}

}  // namespace vd::remote
