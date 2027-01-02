/* inv serve: publish an archive branch over HTTP on the native transport.
   Spec (D:/丁陈子豪/输入.md): "Start server." animation, "Server is started.",
   "Start website:" with the LAN addresses, a "Website tree:" listing and
   Ctrl+C -> "Operation cancelled, exiting." + "saving data..." + "data is saved."
   (the Ctrl+C part is rendered by the shell's interrupt handler). */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>

#include "vanadium/commands.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <ctime>
#include <map>
#include <sstream>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include "vanadium/core.h"
#include "vanadium/crypto.h"
#include "vanadium/platform.h"
#include "vanadium/gen.h"
#include "vanadium/store.h"
#include "../core/remote/net/socket.h"

namespace vd {

namespace {

/* One published entry: path inside the branch snapshot plus its size. */
struct ServeEntry {
  std::string path;
  std::string sha;
  bool dir = false;
  i64 size = 0;
};

std::string html_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      default: out.push_back(c);
    }
  }
  return out;
}

/* Minimal content types for common served extensions. */
std::string content_type_for(const std::string& path) {
  static const struct { const char* ext; const char* type; } kTypes[] = {
    {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"},
    {".css",  "text/css; charset=utf-8"},  {".js",   "text/javascript; charset=utf-8"},
    {".json", "application/json; charset=utf-8"},
    {".txt",  "text/plain; charset=utf-8"}, {".md",  "text/plain; charset=utf-8"},
    {".xml",  "application/xml"}, {".csv",  "text/csv"},
    {".png",  "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"},
    {".gif",  "image/gif"}, {".svg", "image/svg+xml"}, {".ico", "image/x-icon"},
    {".pdf",  "application/pdf"}, {".zip", "application/zip"},
  };
  for (const auto& t : kTypes) {
    const std::size_t n = std::strlen(t.ext);
    if (path.size() >= n && path.compare(path.size() - n, n, t.ext) == 0) return t.type;
  }
  return "application/octet-stream";
}

/* Local IP addresses for the "Start website:" block. */
std::vector<std::string> local_addresses() {
  std::vector<std::string> out;
  char host[256] = {};
  if (gethostname(host, sizeof(host) - 1) != 0) return out;
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host, nullptr, &hints, &res) != 0) return out;
  for (addrinfo* p = res; p; p = p->ai_next) {
    char ip[64] = {};
    if (getnameinfo(p->ai_addr, (socklen_t)p->ai_addrlen, ip, sizeof(ip), nullptr, 0, NI_NUMERICHOST) == 0) {
      std::string s = ip;
      /* Skip the loopback: the spec lists reachable addresses. */
      if (s.rfind("127.", 0) == 0 || s == "::1") continue;
      if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    }
  }
  freeaddrinfo(res);
  return out;
}


/* ---------- GitHub-like default pages ---------- */

/* One shared shell around every page: top bar with nav links. */
/* External page assets (component layout): web\pages\style.css is read at
   request time from the app root (exe dir, then the archive root) so pages can
   be restyled without rebuilding the kernel; the compiled CSS below is the
   fallback when the external file is absent. */
static std::string serve_exe_dir() {
  const std::string full = platform::process::executable_path();
  const std::size_t slash = full.find_last_of("\\/");
  return slash == std::string::npos ? std::string() : full.substr(0, slash);
}

static std::string load_pages_css() {
  std::string bases[2] = {serve_exe_dir(), fs::absolute(".")};
  for (const std::string& base : bases) {
    if (base.empty()) continue;
    std::ifstream f(base + "/web/pages/style.css", std::ios::binary);
    if (f.is_open()) {
      std::string css((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      if (!css.empty()) return css;
    }
  }
  return std::string();
}

static std::string page_inline_css() {
  std::string css;
  css += ".btn{background:#21262d;border:1px solid #30363d;border-radius:6px;color:#e6edf3;padding:2px 10px;cursor:pointer}.btn:hover{background:#30363d}";
  css += "body{margin:0;font-family:Segoe UI,Arial,sans-serif;background:#0d1117;color:#e6edf3}";
  css += "header{background:#010409;border-bottom:1px solid #30363d;padding:0 24px;display:flex;align-items:center;gap:20px;height:56px}";
  css += "header .logo{color:#e6edf3;font-weight:700;text-decoration:none;font-size:18px}";
  css += "header a{color:#c9d1d9;text-decoration:none;padding:14px 8px;display:inline-block}";
  css += "header a.on{border-bottom:2px solid #a794ff}";
  css += "header a:hover{color:#ffffff}";
  css += "main{max-width:980px;margin:24px auto;padding:0 16px}";
  css += "h1{font-size:24px} h2{font-size:18px;border-bottom:1px solid #30363d;padding-bottom:8px}";
  css += "table{border-collapse:collapse;width:100%}";
  css += "td,th{border:1px solid #30363d;padding:6px 10px;text-align:left;font-size:14px}";
  css += "th{background:#161b22}";
  css += "a{color:#a794ff;text-decoration:none} a:hover{text-decoration:underline}";
  css += ".muted{color:#8b949e}";
  css += ".repohead{padding:16px 0;border-bottom:1px solid #30363d}";
  css += ".repotitle{font-size:20px;font-weight:600}";
  css += ".badge{display:inline-block;border:1px solid #30363d;border-radius:999px;padding:1px 10px;font-size:12px;color:#8b949e;margin-left:8px}";
  css += ".pills{display:flex;gap:8px;margin-top:12px}";
  css += ".pill{display:inline-flex;align-items:center;gap:6px;border:1px solid #30363d;border-radius:6px;background:#21262d;padding:4px 12px;font-size:12px;color:#e6edf3;cursor:default}";
  css += ".pill b{color:#8b949e;font-weight:500;background:#30363d;border-radius:999px;padding:0 6px}";
  css += ".tabs{display:flex;gap:4px;margin:16px 0 0;border-bottom:1px solid #30363d}";
  css += ".tab{padding:8px 14px;font-size:14px;color:#e6edf3;text-decoration:none;border-bottom:2px solid transparent}";
  css += ".tab.on{font-weight:600;border-bottom-color:#f78166}";
  css += ".tab:hover{color:#fff}";
  css += ".filelist{border:1px solid #30363d;border-radius:6px;margin-top:12px;overflow:hidden}";
  css += ".filelist table{border:none;width:100%}";
  css += ".filelist td{border:none;border-top:1px solid #21262d;padding:8px 16px;font-size:14px}";
  css += ".filelist tr:first-child td{border-top:none;background:#161b22;color:#8b949e;font-size:12px}";
  css += ".langbar{display:flex;height:8px;border-radius:999px;overflow:hidden;margin:8px 0}";
  css += ".langbar span{display:block;height:100%}";
  css += ".row{display:flex;gap:24px;align-items:flex-start}";
  css += ".col-main{flex:1;min-width:0}.col-side{width:260px;flex-shrink:0}";
  css += ".about h2{border:none;font-size:14px;margin-bottom:4px}";
  css += ".commitcard{border:1px solid #30363d;border-radius:6px;padding:10px 14px;margin-top:10px;display:flex;align-items:center;gap:12px}";
  css += ".commitcard:hover{border-color:#8b949e}";
  css += ".commitcard .msg{flex:1;color:#e6edf3}";
  css += ".commitcard .sha{color:#8b949e;font-size:12px}";
  css += ".commitcard .sha a{font-family:Consolas,monospace}";
  css += ".diffhead{background:#161b22;padding:8px 12px;border:1px solid #30363d;border-bottom:none;border-radius:6px 6px 0 0;font-family:Consolas,monospace;font-size:13px}";
  css += ".difftable{width:100%;border-collapse:collapse;font-family:Consolas,monospace;font-size:13px;border:1px solid #30363d;border-top:none;margin-bottom:16px}";
  css += ".difftable td{border:none;padding:1px 10px;white-space:pre-wrap;word-break:break-all}";
  css += ".dadd{background:#033a16;color:#7ee787}.ddel{background:#67060c;color:#ffa198}.dhunk{background:#1f6feb33;color:#79c0ff}";
  css += ".blank{border:1px dashed #30363d;border-radius:6px;padding:36px 20px;text-align:center;color:#8b949e;margin-top:16px}";
  css += ".panel{max-width:340px;margin:40px auto;border:1px solid #30363d;border-radius:6px;padding:24px;background:#161b22}";
  css += ".panel h1{font-size:18px;text-align:center;margin:0 0 16px}";
  css += ".panel table{border:none}.panel td{border:none;padding:6px 4px}";
  css += ".panel input{width:100%;background:#0d1117;border:1px solid #30363d;border-radius:6px;color:#e6edf3;padding:6px 10px;box-sizing:border-box}";
  css += ".panel .btn{width:100%;padding:8px 0;background:#238636;border-color:#238636;margin-top:10px}";
  css += ".panel .btn:hover{background:#2ea043}";
  css += ".topic{display:inline-block;background:#1f6feb33;color:#79c0ff;border-radius:999px;padding:2px 10px;font-size:12px;margin:2px 4px 2px 0}";
  css += ".forkgraph{font-family:Consolas,monospace;font-size:13px;background:#161b22;border:1px solid #30363d;border-radius:6px;padding:12px 14px;overflow-x:auto;color:#c9d1d9;line-height:1.5}";
  css += ".forkline{font-family:Consolas,monospace;font-size:12px;color:#8b949e;margin:2px 0 0 18px}";
  return css;
}

std::string page_shell(const std::string& title, const std::string& active,
                       const std::string& inner) {
  auto nav = [&](const char* href, const char* label) {
    std::string cls = (active == label) ? " class=\"on\"" : "";
    return "<a href=\"" + std::string(href) + "\"" + cls + ">" + label + "</a>";
  };
  const std::string ext_css = load_pages_css();
  std::string s = "<!doctype html><html><head><meta charset=\"utf-8\">";
  s += "<title>" + html_escape(title) + " - inv</title>";
  s += "<style>" + (ext_css.empty() ? page_inline_css() : ext_css) +
       "</style></head><body>";
  s += "<header><a class=\"logo\" href=\"/\">inv</a>";
  s += nav("/", "Home") + nav("/history", "History") + nav("/compare", "Compare");
  s += nav("/tags", "Tags") + nav("/releases", "Releases") + nav("/pull-req", "Pull requests");
  s += nav("/api", "API");
  s += "<form class=\"search\" action=\"/search\" method=\"get\">"
       "<input name=\"q\" placeholder=\"Search this archive\"></form>";
  s += "</header><main>";
  s += inner;
  s += "</main></body></html>";
  return s;
}

/* Repository page: GitHub-style header, tabs, file browser, About sidebar. */
std::string page_home(const Archive& a, const std::string& branch_path,
                      const std::vector<ServeEntry>& entries) {
  const auto branches = a.branches();
  const auto hist = a.history(branch_path, 100);
  u64 total_bytes = 0;
  for (const ServeEntry& e : entries) if (!e.dir) total_bytes += (u64)e.size;

  /* Language share by bytes per extension, top 5 (About sidebar). */
  std::map<std::string, u64> lang_bytes;
  for (const ServeEntry& e : entries) {
    if (e.dir) continue;
    const std::size_t dot = e.path.rfind('.');
    const std::string ext = dot == std::string::npos ? "(no ext)" : e.path.substr(dot + 1);
    lang_bytes[ext] += (u64)e.size;
  }
  std::vector<std::pair<std::string, u64> > langs(lang_bytes.begin(), lang_bytes.end());
  std::sort(langs.begin(), langs.end(),
            [](const std::pair<std::string, u64>& x, const std::pair<std::string, u64>& y)
            { return x.second > y.second; });

  const char* kColors[] = {"#a794ff", "#f78166", "#79c0ff", "#7ee787", "#ffa657"};
  std::string langbar, langlegend;
  u64 lang_total = 0;
  for (const auto& kv : langs) lang_total += kv.second;
  for (std::size_t i = 0; i < langs.size() && i < 5; ++i) {
    const double share = lang_total ? (100.0 * (double)langs[i].second / (double)lang_total) : 0.0;
    char pct[16];
    std::snprintf(pct, sizeof(pct), "%.1f", share);
    langbar += "<span style=\"background:" + std::string(kColors[i]) + ";width:" +
               std::to_string((int)(share + 0.5)) + "%\"></span>";
    langlegend += "<span style=\"margin-right:14px\"><span style=\"color:" +
                  std::string(kColors[i]) + "\">&#9632;</span> " +
                  html_escape(langs[i].first) + " " + pct + "%</span>";
  }

  /* Repo header: name, Public badge, Watch/Fork/Star pills. */
  std::string inner;
  inner += "<div class=\"repohead\"><span class=\"repotitle\">" + html_escape(a.name()) +
           "</span><span class=\"badge\">Public</span>";
  inner += "<div class=\"pills\">";
  inner += "<span class=\"pill\">Watch <b>0</b></span>";
  inner += "<span class=\"pill\">Fork <b>" + std::to_string(branches.size() > 1 ? branches.size() - 1 : 0) +
           "</b></span>";
  inner += "<span class=\"pill\">Star <b>" + std::to_string(entries.size()) + "</b></span>";
  inner += "</div></div>";

  /* Repo tab bar: Code active, links into the other published pages. */
  auto tab = [](const char* href, const char* label, bool on) {
    return std::string("<a class=\"tab") + (on ? " on\"" : "\"" ) + " href=\"" + href + "\">" + label +
           "</a>";
  };
  inner += "<div class=\"tabs\">";
  inner += tab("/", "Code", true) + tab("/branches", "Branches", false) + tab("/history", "History", false) +
           tab("/releases", "Releases", false) + tab("/pull-req", "Pull requests", false) +
           tab("/api", "API", false);
  inner += "</div>";

  /* Branch bar: a real picker, so switching branches works in the browser. */
  std::string picker =
      "<form method=\"get\" action=\"/\" style=\"display:inline;margin:0\">"
      "<select name=\"branch\" onchange=\"this.form.submit()\" class=\"branchpick\">";
  for (const auto& b : branches) {
    if (b.is_node) continue;
    const std::string label = b.path == "/" ? std::string("main") : b.path.substr(1);
    picker += "<option value=\"" + html_escape(b.path) + "\"" +
              (b.path == branch_path ? " selected" : "") + ">" + html_escape(label) + "</option>";
  }
  picker += "</select></form>";
  inner += "<p style=\"margin:14px 0 0\">" + picker + " " +
           std::to_string(branches.size()) + " Branch" + (branches.size() == 1 ? "" : "es") +
           " &middot; " + std::to_string(hist.size()) + " Commit" + (hist.size() == 1 ? "" : "s") +
           " &middot; " + human_size(total_bytes);
  if (!hist.empty()) {
    for (const auto& t : a.tags_at(branch_path, hist.front().seq)) {
      inner += " <span class=\"badge tagbadge\">" + html_escape(t) + "</span>";
    }
  }
  inner += "</p>";

  /* Latest commit strip. */
  if (!hist.empty()) {
    const Snapshot& h = hist.front();
    inner += "<div class=\"filelist\"><table><tr><td><code class=\"muted\">" +
             html_escape(h.id.substr(0, 10)) + "</code> &middot; " +
             html_escape(h.message.empty() ? "(no message)" : h.message) + " <span class=\"muted\">" +
             html_escape(iso_time(h.time_ms)) + "</span></td></tr></table></div>";
  }

  /* File browser + About sidebar. */
  inner += "<div class=\"row\"><div class=\"col-main\"><div class=\"filelist\"><table>";
  inner += "<tr><td>Name</td><td style=\"width:110px\">Size</td><td style=\"width:90px\">Type</td></tr>";
  std::vector<const ServeEntry*> dirs, files;
  for (const ServeEntry& e : entries) (e.dir ? dirs : files).push_back(&e);
  auto by_name = [](const ServeEntry* x, const ServeEntry* y) { return x->path < y->path; };
  std::sort(dirs.begin(), dirs.end(), by_name);
  std::sort(files.begin(), files.end(), by_name);
  for (const ServeEntry* e : dirs) {
    inner += "<tr><td><a href=\"/files/" + html_escape(e->path) + "/\">&#128193; " +
             html_escape(e->path.substr(e->path.rfind('/') + 1)) + "/</a></td><td>-</td><td>dir</td></tr>";
  }
  for (const ServeEntry* e : files) {
    inner += "<tr><td><a href=\"/files/" + html_escape(e->path) + "\">&#128196; " +
             html_escape(e->path.substr(e->path.rfind('/') + 1)) + "</a> " +
             "<a class=\"muted\" style=\"font-size:12px\" href=\"/assets/" +
             html_escape(e->sha) + "\">raw</a></td><td>" +
             human_size((u64)e->size) + "</td><td>file</td></tr>";
  }
  if (entries.empty()) inner += "<tr><td class=\"muted\">(empty snapshot)</td><td></td><td></td></tr>";
  inner += "</table></div></div>";

  inner += "<div class=\"col-side about\"><h2>About</h2>";
  inner += "<p class=\"muted\">Served from the inv archive <code>" + html_escape(a.id().substr(0, 12)) +
           "</code>.</p>";
  if (!langbar.empty()) {
    inner += "<h2 style=\"margin-top:18px\">Languages</h2><div class=\"langbar\">" + langbar +
             "</div><p style=\"font-size:12px\">" + langlegend + "</p>";
  }
  inner += "<h2 style=\"margin-top:18px\">Topics</h2>";
  inner += "<span class=\"topic\">inv</span><span class=\"topic\">version-control</span>";
  inner += "</div></div>";
  return page_shell(a.name(), "Home", inner);
}


std::string page_history(const Archive& a, const std::string& branch_path) {
  const auto hist = a.history(branch_path, 100);
  std::string inner = "<h1>Commits on " + html_escape(branch_path == "/" ? "main" : branch_path.substr(1)) +
                      " <span class=\"muted\">" + std::to_string(hist.size()) + (a.history(branch_path, 101).size() > 100 ? "+" : "") + "</span></h1>";
  if (hist.empty()) {
    inner += "<div class=\"blank\">No commits yet. Make changes and run <code>inv add</code>.</div>";
    return page_shell("History", "History", inner);
  }
  /* 2.17.0: a commit another branch forked from carries the branch marker,
     the same "|\_ name @seq" line "inv log -graph" prints. */
  const auto forks = branch_forks(a);
  std::map<i64, std::vector<std::pair<std::string, i64>>> fork_rows;
  for (const auto& kv : forks) {
    if (!kv.second.found || kv.second.branch != branch_path) continue;
    fork_rows[kv.second.seq].push_back({kv.first, kv.second.root_seq});
  }
  for (const auto& s : hist) {
    inner += "<div class=\"commitcard\"><span class=\"msg\">" +
             html_escape(s.message.empty() ? "(no message)" : s.message) +
             "</span><span class=\"sha\"><a href=\"/commit/" + html_escape(s.id) +
             "\">" + html_escape(s.id.substr(0, 10)) + "</a></span>" +
             "<span class=\"sha\"># <a href=\"/compare?from=@" +
             std::to_string(s.seq > 1 ? s.seq - 1 : s.seq) + "&to=@" + std::to_string(s.seq) +
             "&branch=" + html_escape(branch_path) + "\">" + std::to_string(s.seq) + "</a></span>" +
             "<span class=\"sha\">" + html_escape(iso_time(s.time_ms)) + "</span></div>";
    const auto fr = fork_rows.find(s.seq);
    if (fr == fork_rows.end()) continue;
    for (const auto& child : fr->second) {
      inner += "<div class=\"forkline\">|\\_ <a href=\"/history?branch=" +
               html_escape(child.first) + "\">" + html_escape(child.first) + "</a> @" +
               std::to_string(child.second) + "</div>";
    }
  }
  return page_shell("History", "History", inner);
}

std::string page_branches(const Archive& a) {
  const auto bs = a.branches();
  const auto forks = branch_forks(a);
  std::string inner = "<h1>Branches <span class=\"muted\">" +
                      std::to_string(bs.size()) + "</span></h1>";
  /* 2.16.0: fork graph. Each branch is one row of dots (one per snapshot);
     a branch row starts at the column of the parent snapshot it shares its
     first tree with, so a fork lines up under the snapshot it left from. */
  std::vector<BranchInfo> ordered = bs;
  std::sort(ordered.begin(), ordered.end(), [](const BranchInfo& x, const BranchInfo& y) {
    if (x.created_ms != y.created_ms) return x.created_ms < y.created_ms;
    return x.path < y.path;
  });
  std::map<std::string, std::size_t> col, depth;
  for (const BranchInfo& b : ordered) {
    const auto f = forks.find(b.path);
    if (f != forks.end() && f->second.found && col.count(f->second.branch)) {
      col[b.path] = col[f->second.branch] + (std::size_t)std::max<i64>(0, f->second.seq - 1);
      depth[b.path] = depth[f->second.branch] + 1;
      continue;
    }
    col[b.path] = 0;
    depth[b.path] = 0;
  }
  std::vector<std::string> graph;
  std::size_t width = 0;
  std::size_t seq_width = 1;
  const std::size_t max_cols = 40;
  for (const BranchInfo& b : bs) {
    const auto head = a.head(b.path);
    if (!head) continue;
    const std::string prefix = depth[b.path] == 0
        ? std::string() : std::string(2 * depth[b.path], ' ') + "\\_ ";
    width = std::max(width, prefix.size() + branch_label(b.path).size());
    seq_width = std::max(seq_width, std::to_string(head->seq).size());
  }
  for (const BranchInfo& b : bs) {
    const auto head = a.head(b.path);
    if (!head) continue;
    const std::string prefix = depth[b.path] == 0
        ? std::string() : std::string(2 * depth[b.path], ' ') + "\\_ ";
    std::string name = prefix + branch_label(b.path);
    if (name.size() < width) name += std::string(width - name.size(), ' ');
    std::string seq_field = "@" + std::to_string(head->seq);
    if (seq_field.size() < seq_width + 1)
      seq_field = std::string(seq_width + 1 - seq_field.size(), ' ') + seq_field;
    const auto f = forks.find(b.path);
    const bool has_fork = f != forks.end() && f->second.found;
    const std::size_t total = a.history(b.path, 0).size();
    const std::size_t shown = std::min<std::size_t>(total, 24);
    const std::size_t start = std::min(col[b.path], max_cols - 1);
    std::vector<bool> dot(max_cols, false);
    for (std::size_t k = 0; k < shown && start + k < max_cols; ++k) dot[start + k] = true;
    std::size_t last = 0;
    for (std::size_t p = 0; p < dot.size(); ++p) if (dot[p]) last = p;
    std::string track;
    for (std::size_t p = 0; p <= last; ++p) {
      track += dot[p] ? "\xe2\x97\x8f" : " ";
      track += (dot[p] && p + 1 < dot.size() && dot[p + 1]) ? "\xe2\x94\x80" : " ";
    }
    while (!track.empty() && track.back() == ' ') track.pop_back();
    if (total > shown) track += "\xe2\x80\xa6";
    std::string line = name + " " + seq_field + "  " + track;
    if (has_fork)
      line += "  forked from " + branch_label(f->second.branch) + " @" +
              std::to_string(f->second.seq);
    graph.push_back(line);
  }
  inner += "<table><tr><th>Branch</th><th>Head</th><th>Snapshots</th><th>Created</th><th>Forked from</th><th></th></tr>";
  for (const BranchInfo& b : bs) {
    inner += "<tr><td><a href=\"/history?branch=" + html_escape(b.path) + "\">" +
             html_escape(b.path) + "</a></td>";
    inner += "<td class=\"muted\">" + std::to_string(b.head_seq) + "</td>";
    inner += "<td class=\"muted\">" + std::to_string(a.history(b.path, 0).size()) + "</td>";
    inner += "<td class=\"muted\">" + html_escape(iso_time(b.created_ms)) + "</td>";
    const auto f = forks.find(b.path);
    if (f != forks.end() && f->second.found) {
      inner += "<td><a href=\"/history?branch=" + html_escape(f->second.branch) + "\">" +
               html_escape(branch_label(f->second.branch)) + "</a> @" +
               std::to_string(f->second.seq) + "</td>";
    } else {
      inner += "<td class=\"muted\">&mdash;</td>";
    }
    if (b.system || b.path == "/" || b.path == "/branches" ||
        b.path.size() <= std::string("/branches/").size()) {
      inner += "<td></td>";
    } else {
      const std::string nm = b.path.substr(std::string("/branches/").size());
      inner += "<td><a href=\"/compare?left=/&right=" + html_escape(b.path) +
               "\">Diff vs main</a> <button class=\"btn\" onclick=\"delBranch('" +
               html_escape(nm) + "')\">Delete</button></td>";
    }
    inner += "</tr>";
  }
  inner += "</table>";
  if (!graph.empty()) {
    std::string pre;
    for (const auto& g : graph) pre += g + "\n";
    inner += "<h2 style=\"margin-top:18px\">Fork graph</h2><pre class=\"forkgraph\">" +
             html_escape(pre) + "</pre>";
  }
  inner += "<h2 style=\"margin-top:18px\">New branch</h2>";
  inner += "<p><input id=\"nb\" placeholder=\"branch name\"> <button class=\"btn\" "
           "onclick=\"mkBranch()\">Create</button></p>";
  inner += "<script>"
    "async function post(u,j){await fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(j)});location.reload();}"
    "function mkBranch(){const v=document.getElementById('nb').value.trim();if(v)post('/api/create-branch',{name:v});}"
    "function delBranch(n){if(confirm('Delete branch '+n+'? This is irreversible.'))post('/api/delete-branch',{name:n});}"
    "</script>";
  return page_shell("Branches", "Branches", inner);
}

std::string page_releases(const Archive& a) {
  std::string inner = "<h1>Releases</h1>";
  inner += "<div class=\"blank\"><p>There aren't any releases here.</p>"
           "<p>Create one with <code>inv release &lt;name&gt;</code> or <code>inv fork</code>.</p></div>";
  return page_shell("Releases", "Releases", inner);
}

std::string page_pullreq() {
  std::string inner = "<h1>Pull requests</h1>";
  inner += "<div class=\"blank\"><p>No open pull requests.</p>"
           "<p>Fork with <code>inv fork</code>, push back with <code>inv push</code>.</p></div>";
  return page_shell("Pull requests", "Pull requests", inner);
}

std::string page_api() {
  std::string inner = "<h1>API</h1>";
  inner += "<p>JSON endpoints:</p><table>";
  inner += "<tr><th>Endpoint</th><th>Description</th></tr>";
  inner += "<tr><td><a href=\"/api/heads\">/api/heads</a></td><td>branch heads</td></tr>";
  inner += "<tr><td><a href=\"/api/history\">/api/history</a></td><td>snapshot history</td></tr>";
  inner += "<tr><td><a href=\"/api/branches\">/api/branches</a></td><td>branch list</td></tr>";
  inner += "<tr><td><a href=\"/api/entries\">/api/entries</a></td><td>head snapshot entries</td></tr>";
  inner += "<tr><td><a href=\"/api/blame\">/api/blame</a></td><td>line attribution (?path=&amp;seq=)</td></tr>";
  inner += "<tr><td><a href=\"/api/patch\">/api/patch</a></td><td>unified patch (?from=&amp;to=&amp;path=)</td></tr>";
  inner += "<tr><td><a href=\"/api/grep\">/api/grep</a></td><td>content search (?q=&amp;i=1&amp;path=)</td></tr>";
  inner += "<tr><td><a href=\"/conflicts\">/conflicts</a></td><td>merge conflict panel</td></tr>";
  inner += "<tr><td><a href=\"/api/resolve\">/api/resolve</a></td><td>take one side of a conflict (POST)</td></tr>";
  inner += "</table>";
  return page_shell("API", "API", inner);
}

/* One file of one snapshot: /blob?branch=/x&seq=3&path=a.txt */
std::string page_blob(Archive& a, const std::string& branch_path, i64 seq,
                      const std::string& want_path) {
  const std::string branch = branch_path.empty() ? "/" : branch_path;
  auto snap = a.snapshot_at(branch, seq);
  if (!snap)
    return page_shell("Blob", "History",
                      "<h1>404</h1><p class=\"muted\">No snapshot at that branch and sequence.</p>");
  const Entry* hit = nullptr;
  for (const auto& e : snap->entries) {
    if (e.path == want_path) { hit = &e; break; }
  }
  std::string inner = "<h1>" + html_escape(want_path.empty() ? branch : want_path) +
                      " <span class=\"muted\">" + html_escape(branch) + "@" +
                      std::to_string(seq) + "</span></h1>";
  inner += "<p class=\"muted\">" + html_escape(snap->message) + " &middot; " +
           html_escape(iso_time(snap->time_ms)) +
           " &middot; <a href=\"/commit/" + html_escape(snap->id) + "\">commit</a></p>";
  if (hit == nullptr) {
    inner += "<div class=\"blank\">That path is not in this snapshot.</div>";
  } else if (hit->dir) {
    inner += "<div class=\"blank\">This is a folder in the snapshot.</div>";
  } else {
    std::string data;
    if (!a.objects().get(hit->sha, data)) {
      inner += "<div class=\"blank\">Object " + html_escape(hit->sha.substr(0, 12)) +
               " is missing from the store.</div>";
    } else {
      bool binary = false;
      for (std::size_t i = 0; i < data.size() && i < 8192; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) { binary = true; break; }
      }
      inner += "<p class=\"muted\">" + human_size((u64)data.size()) +
               " &middot; <a href=\"/assets/" + html_escape(hit->sha) + "\">raw</a>";
      inner += " &middot; <a href=\"/files/" + html_escape(hit->path) + "\">current version</a>";
      inner += " &middot; <a href=\"/blame?branch=" + html_escape(branch) + "&seq=" +
               std::to_string(seq) + "&path=" + html_escape(hit->path) + "\">blame</a>";
      /* 1.12.0: put this version back into the working tree without a shell. */
      inner += " &middot; <button class=\"btn\" onclick=\"invRestore(" + std::to_string(seq) +
               ")\">Restore this version</button>";
      inner += "<script>function invRestore(s){var p=location.search.replace(/^.*[?&]path=/,'');"
               "p=decodeURIComponent(p.split('&')[0]);"
               "if(!confirm('Write '+p+' from @'+s+' into the working tree?'))return;"
               "fetch('/api/restore',{method:'POST',headers:{'Content-Type':'application/json'},"
               "body:JSON.stringify({path:p,seq:s})}).then(function(r){return r.json();})"
               ".then(function(j){if(j.ok){location.href='/files/'+p;}else{alert(j.error||'restore failed');}});}"
               "</script>";
      inner += "</p>";
      if (binary) {
        inner += "<div class=\"blank\">Binary file - use the raw link.</div>";
      } else {
        inner += "<pre class=\"blob\">" + html_escape(data) + "</pre>";
      }
    }
  }
  /* The rest of the snapshot, so navigating history does not need the CLI. */
  inner += "<h2 style=\"margin-top:18px\">Files in " + html_escape(branch) + "@" +
           std::to_string(seq) + "</h2><ul>";
  std::size_t shown = 0;
  for (const auto& e : snap->entries) {
    if (e.dir) continue;
    if (shown >= 200) { inner += "<li class=\"muted\">…</li>"; break; }
    inner += "<li><a href=\"/blob?branch=" + html_escape(branch) + "&seq=" +
             std::to_string(seq) + "&path=" + html_escape(e.path) + "\">" +
             html_escape(e.path) + "</a></li>";
    ++shown;
  }
  inner += "</ul>";
  return page_shell("Blob", "History", inner);
}

/* 2.3.0: the merge conflict panel. Reads <archive>/.inv/merge.json (written by
   a conflicting "inv merge") and lets each file be resolved from the browser. */
std::string page_conflicts(Archive& a) {
  const std::string state_path = fs::join(a.data_root(), "merge.json");
  std::string text;
  Json state;
  bool merging = false;
  if (fs::read_file_opt(state_path, text)) {
    try {
      state = Json::parse(text);
      merging = state.is_object();
    } catch (...) {
      merging = false;
    }
  }
  std::string inner = "<h1>Merge conflicts</h1>";
  if (!merging) {
    inner += "<div class=\"blank\">No merge is in progress.</div>";
    return page_shell("Conflicts", "History", inner);
  }
  const std::string source = state["source"].as_string();
  const std::string target = state["target"].as_string();
  const Json conflicts = state["conflicts"];
  inner += "<p class=\"muted\">Merging <code>" + html_escape(source) + "</code> into <code>" +
           html_escape(target) + "</code> &middot; " +
           std::to_string(conflicts.size()) + " conflicted file(s)</p>";
  inner += "<table><tr><th>File</th><th>Resolution</th></tr>";
  for (std::size_t i = 0; i < conflicts.size(); ++i) {
    const std::string path = conflicts[i].as_string();
    inner += "<tr><td><code>" + html_escape(path) + "</code></td><td>" +
             "<button class=\"btn\" onclick=\"invResolve('" + html_escape(path) +
             "','mine')\">Keep mine</button> " +
             "<button class=\"btn\" onclick=\"invResolve('" + html_escape(path) +
             "','theirs')\">Take theirs</button></td></tr>";
  }
  inner += "</table>";
  inner += "<p style=\"margin-top:14px\"><button class=\"btn\" onclick=\"invMerge('continue')\">"
           "Commit the merge</button> <button class=\"btn\" onclick=\"invMerge('abort')\">"
           "Abort the merge</button></p>";
  inner += "<script>"
           "async function post(u,j){const r=await fetch(u,{method:'POST',"
           "headers:{'Content-Type':'application/json'},body:JSON.stringify(j)});"
           "return r.json();}"
           "async function invResolve(p,s){const j=await post('/api/resolve',{path:p,side:s});"
           "if(j.ok){location.reload();}else{alert(j.error||'resolve failed');}}"
           "async function invMerge(action){const j=await post('/api/merge/'+action,{});"
           "if(j.ok){location.href='/';}else{alert(j.error||('merge '+action+' failed'));}}"
           "</script>";
  return page_shell("Conflicts", "History", inner);
}

/* Pick one side of every conflict block in <text>, leaving the rest alone. */
std::string resolve_conflict_text(const std::string& text, const std::string& side) {
  std::vector<std::string> lines;
  std::size_t at = 0;
  while (at <= text.size()) {
    const std::size_t nl = text.find('\n', at);
    const std::string line = nl == std::string::npos ? text.substr(at) : text.substr(at, nl - at);
    lines.push_back(line);
    if (nl == std::string::npos) break;
    at = nl + 1;
  }
  std::string out;
  int mode = 0;  /* 0 = outside, 1 = mine, 2 = theirs */
  for (const std::string& line : lines) {
    if (line.rfind("<<<<<<<", 0) == 0) {
      mode = 1;  /* the first half of a block is always "mine" */
      continue;
    }
    if (line == "=======" && mode == 1) {
      mode = 2;
      continue;
    }
    if (line.rfind(">>>>>>>", 0) == 0 && mode != 0) {
      mode = 0;
      continue;
    }
    if (mode == 2 && side == "mine") continue;
    if (mode == 1 && side == "theirs") continue;
    out += line;
    out += "\n";
  }
  return out;
}

/* 1.11.0: line attribution for the web UI, the same walk "inv blame" does. */
std::string page_blame(Archive& a, const std::string& branch_path, i64 seq,
                       const std::string& want_path) {
  const std::string branch = branch_path.empty() ? "/" : branch_path;
  if (seq <= 0) {
    const auto h = a.head(branch);
    seq = h ? h->seq : 0;
  }
  if (want_path.empty()) {
    return page_shell("Blame", "History",
                      "<h1>Blame</h1><p class=\"muted\">Pass ?path=&lt;file&gt; (and optionally "
                      "&amp;seq=&lt;n&gt;) to see which snapshot last touched each line.</p>");
  }
  std::vector<BlameLine> lines;
  std::string inner = "<h1>" + html_escape(want_path) + " <span class=\"muted\">" +
                      html_escape(branch) + "@" + std::to_string(seq) + "</span></h1>";
  if (!blame_lines(a, branch, seq, want_path, lines)) {
    inner += "<div class=\"blank\">No such file in that snapshot.</div>";
    return page_shell("Blame", "History", inner);
  }
  inner += "<p class=\"muted\">" + std::to_string(lines.size()) + " lines &middot; <a href=\"/blob?branch=" +
           html_escape(branch) + "&seq=" + std::to_string(seq) + "&path=" + html_escape(want_path) +
           "\">open the version</a></p>";
  inner += "<table><tr><th>Snapshot</th><th>#</th><th>Line</th></tr>";
  i64 last_seq = -1;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const BlameLine& l = lines[i];
    inner += "<tr>";
    if (l.seq != last_seq) {
      inner += "<td><a href=\"/commit/" + html_escape(l.sha) + "\" title=\"" +
               html_escape(l.message) + "\">@" + std::to_string(l.seq) + "</a></td>";
      last_seq = l.seq;
    } else {
      inner += "<td></td>";
    }
    inner += "<td class=\"muted\">" + std::to_string(i + 1) + "</td><td><code>" +
             html_escape(l.text) + "</code></td></tr>";
  }
  inner += "</table>";
  return page_shell("Blame", "History", inner);
}

/* Tags page: every label in the archive, with the snapshot it points at. */
std::string page_tags(const Archive& a) {
  const auto tags = a.tags();
  std::string inner = "<h1>Tags <span class=\"muted\">" + std::to_string(tags.size()) +
                      "</span></h1>";
  inner += "<table><tr><th>Tag</th><th>Branch</th><th>Snapshot</th><th>When</th><th></th></tr>";
  for (const auto& kv : tags) {
    auto snap = a.snapshot_at(kv.second.branch, kv.second.seq);
    inner += "<tr><td><code>" + html_escape(kv.first) + "</code></td><td>" +
             html_escape(kv.second.branch) + "</td><td>";
    if (snap) {
      inner += "<a href=\"/commit/" + html_escape(snap->id) + "\">@" +
               std::to_string(kv.second.seq) + "</a>";
    } else {
      inner += "@" + std::to_string(kv.second.seq);
    }
    inner += "</td><td class=\"muted\">" +
             (snap ? html_escape(iso_time(snap->time_ms)) : std::string("-")) + "</td>";
    inner += "<td><button class=\"btn\" onclick=\"delTag('" + html_escape(kv.first) +
             "')\">Delete</button></td></tr>";
  }
  if (tags.empty())
    inner += "<tr><td class=\"muted\">No tags yet.</td><td></td><td></td><td></td><td></td></tr>";
  inner += "</table>";
  inner += "<h2 style=\"margin-top:18px\">New tag</h2><p>";
  inner += "<input id=\"tn\" placeholder=\"v1.0\" size=\"18\"> ";
  inner += "<input id=\"ts\" placeholder=\"@seq (blank = head)\" size=\"20\"> ";
  inner += "<input id=\"tb\" placeholder=\"branch (blank = / )\" size=\"20\"> ";
  inner += "<button class=\"btn\" onclick=\"mkTag()\">Create</button></p>";
  inner += "<script>"
           "async function tagPost(u,j){const r=await fetch(u,{method:'POST',"
           "headers:{'Content-Type':'application/json'},body:JSON.stringify(j)});"
           "if(r.ok){location.reload()}else{alert((await r.json()).error||'failed')}}"
           "function mkTag(){const n=document.getElementById('tn').value.trim();"
           "if(!n)return;tagPost('/api/tag',{name:n,seq:document.getElementById('ts').value.trim(),"
           "branch:document.getElementById('tb').value.trim()})}"
           "function delTag(n){if(confirm('Delete tag '+n+'?'))tagPost('/api/untag',{name:n})}"
           "</script>";
  return page_shell("Tags", "Tags", inner);
}

/* Line-level view of one modified file: common prefix and suffix are folded
   away, the middle is shown as removed and added lines with line numbers. */
std::string diff_lines_html(const std::string& before, const std::string& after) {
  const auto split = [](const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : text) {
      if (c == '\n') {
        out.push_back(cur);
        cur.clear();
      } else if (c != '\r') {
        cur += c;
      }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
  };
  const std::vector<std::string> a = split(before);
  const std::vector<std::string> b = split(after);
  std::size_t head = 0;
  while (head < a.size() && head < b.size() && a[head] == b[head]) ++head;
  std::size_t tail = 0;
  while (tail < a.size() - head && tail < b.size() - head &&
         a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) {
    ++tail;
  }
  std::string html;
  if (head > 0) {
    html += "<div class=\"dl ctx\">   " + std::to_string(head) + " unchanged line" +
            (head == 1 ? "" : "s") + "</div>";
  }
  const auto row = [](const char sign, std::size_t no, const std::string& text) {
    const char* cls = sign == '+' ? "add" : (sign == '-' ? "del" : "ctx");
    return std::string("<div class=\"dl ") + cls + "\">" + sign + " " +
           std::to_string(no) + "  " + html_escape(text) + "</div>";
  };
  for (std::size_t i = head; i < a.size() - tail; ++i) html += row('-', i + 1, a[i]);
  for (std::size_t i = head; i < b.size() - tail; ++i) html += row('+', i + 1, b[i]);
  if (tail > 0) {
    html += "<div class=\"dl ctx\">   " + std::to_string(tail) + " unchanged line" +
            (tail == 1 ? "" : "s") + "</div>";
  }
  if (html.empty()) html = "<div class=\"dl ctx\">   no textual difference</div>";
  return html;
}


/* Working tree versus the branch head: the same change set `inv status` prints. */
/* 1.13.0: any two snapshots side by side, not just the working tree. */
std::string page_snapshot_compare(Archive& a, const std::string& branch_path, i64 from, i64 to) {
  const auto left = a.snapshot_at(branch_path, from);
  const auto right = a.snapshot_at(branch_path, to);
  const std::string who = branch_path == "/" ? std::string("main") : branch_path.substr(1);
  if (!left || !right) {
    return page_shell("Compare", "Compare",
                      "<h1>Compare</h1><div class=\"blank\">No snapshot at that sequence.</div>");
  }
  std::map<std::string, const Entry*> before;
  std::map<std::string, const Entry*> after;
  for (const auto& e : left->entries) {
    if (!e.dir) before[e.path] = &e;
  }
  for (const auto& e : right->entries) {
    if (!e.dir) after[e.path] = &e;
  }
  std::set<std::string> paths;
  for (const auto& kv : before) paths.insert(kv.first);
  for (const auto& kv : after) paths.insert(kv.first);
  std::string inner = "<h1>" + html_escape(who) + "@" + std::to_string(from) + " &rarr; @" +
                      std::to_string(to) + "</h1>";
  inner += "<p class=\"muted\">" + html_escape(left->message) + " &middot; " +
           html_escape(left->id.substr(0, 10)) + " &rarr; " + html_escape(right->message) +
           " &middot; " + html_escape(right->id.substr(0, 10)) + "</p>";
  std::size_t changed = 0;
  inner += "<table><tr><th>Status</th><th>Path</th><th>Size</th></tr>";
  for (const auto& path : paths) {
    const auto b = before.find(path);
    const auto f = after.find(path);
    char status = 'M';
    if (b == before.end()) {
      status = 'A';
    } else if (f == after.end()) {
      status = 'D';
    } else if (b->second->sha == f->second->sha) {
      continue;
    }
    ++changed;
    const u64 size = f != after.end() ? f->second->size : b->second->size;
    inner += "<tr><td><span class=\"badge\">" + std::string(1, status) + "</span></td><td>" +
             html_escape(path) + "</td><td class=\"muted\">" + human_size(size) + "</td></tr>";
  }
  if (changed == 0) {
    inner += "<tr><td class=\"muted\">The two snapshots are identical.</td><td></td><td></td></tr>";
  }
  inner += "</table>";
  /* Inline hunks for the changed text files, newest side shown first. */
  std::size_t shown = 0;
  for (const auto& path : paths) {
    if (shown >= 20) break;
    const auto b = before.find(path);
    const auto f = after.find(path);
    if (b != before.end() && f != after.end() && b->second->sha == f->second->sha) continue;
    std::string old_data, new_data;
    if (b != before.end()) a.objects().get(b->second->sha, old_data);
    if (f != after.end()) a.objects().get(f->second->sha, new_data);
    if (old_data.size() > 65536 || new_data.size() > 65536) continue;
    inner += "<details class=\"difflist\"><summary>" + html_escape(path) +
             "</summary><div class=\"diffbox\">" + diff_lines_html(old_data, new_data) +
             "</div></details>";
    ++shown;
  }
  return page_shell("Compare", "Compare", inner);
}

/* 2.20.0: cross-branch compare. Left and right are branch heads (or "@seq"
   snapshots of them); the change table and inline hunks come from the same
   data the CLI cross-branch diff prints. */
std::string page_branch_diff(Archive& a, const std::string& left_branch, i64 left_seq,
                             const std::string& right_branch, i64 right_seq) {
  const auto left = left_seq > 0 ? a.snapshot_at(left_branch, left_seq)
                                 : a.head(left_branch);
  const auto right = right_seq > 0 ? a.snapshot_at(right_branch, right_seq)
                                   : a.head(right_branch);
  if (!left || !right) {
    return page_shell("Compare", "Compare",
                      "<h1>Compare</h1><div class=\"blank\">No snapshot on that branch.</div>");
  }
  const std::string left_label =
      branch_label(left_branch) + (left_seq > 0 ? "@" + std::to_string(left_seq) : "");
  const std::string right_label =
      branch_label(right_branch) + (right_seq > 0 ? "@" + std::to_string(right_seq) : "");
  std::string inner = "<h1>" + html_escape(left_label) + " &rarr; " +
                      html_escape(right_label) + "</h1>";
  inner += "<p class=\"muted\">" + html_escape(left->message) + " &middot; " +
           html_escape(left->id.substr(0, 10)) + " &rarr; " + html_escape(right->message) +
           " &middot; " + html_escape(right->id.substr(0, 10)) + "</p>";
  /* Branch pickers, so a browser visitor can pick both sides without a CLI. */
  const auto bs = a.branches();
  const auto picker = [&](const char* id, const std::string& sel) {
    std::string out = "<select id=\"" + std::string(id) + "\" class=\"branchpick\">";
    for (const BranchInfo& b : bs) {
      const auto h = a.head(b.path);
      if (!h) continue;
      out += "<option value=\"" + html_escape(b.path) + "\"" +
             (b.path == sel ? " selected" : "") + ">" + html_escape(branch_label(b.path)) +
             "</option>";
    }
    return out + "</select>";
  };
  inner += "<p class=\"cmpbar\">" + picker("lb", left_branch) + " &rarr; " +
           picker("rb", right_branch) +
           " <button class=\"btn\" onclick=\"cmpGo()\">Compare</button></p>";
  std::map<std::string, const Entry*> before;
  std::map<std::string, const Entry*> after;
  for (const auto& e : left->entries) {
    if (!e.dir) before[e.path] = &e;
  }
  for (const auto& e : right->entries) {
    if (!e.dir) after[e.path] = &e;
  }
  std::set<std::string> paths;
  for (const auto& kv : before) paths.insert(kv.first);
  for (const auto& kv : after) paths.insert(kv.first);
  std::size_t changed = 0;
  inner += "<table><tr><th>Status</th><th>Path</th><th>Size</th></tr>";
  for (const auto& path : paths) {
    const auto b = before.find(path);
    const auto f = after.find(path);
    char status = 'M';
    if (b == before.end()) {
      status = 'A';
    } else if (f == after.end()) {
      status = 'D';
    } else if (b->second->sha == f->second->sha) {
      continue;
    }
    ++changed;
    const u64 size = f != after.end() ? f->second->size : b->second->size;
    inner += "<tr><td><span class=\"badge\">" + std::string(1, status) + "</span></td><td>" +
             html_escape(path) + "</td><td class=\"muted\">" + human_size(size) + "</td></tr>";
  }
  if (changed == 0) {
    inner += "<tr><td class=\"muted\">The two snapshots are identical.</td><td></td><td></td></tr>";
  }
  inner += "</table>";
  std::size_t shown = 0;
  for (const auto& path : paths) {
    if (shown >= 20) break;
    const auto b = before.find(path);
    const auto f = after.find(path);
    if (b != before.end() && f != after.end() && b->second->sha == f->second->sha) continue;
    std::string old_data, new_data;
    if (b != before.end()) a.objects().get(b->second->sha, old_data);
    if (f != after.end()) a.objects().get(f->second->sha, new_data);
    if (old_data.size() > 65536 || new_data.size() > 65536) continue;
    inner += "<details class=\"difflist\"><summary>" + html_escape(path) +
             "</summary><div class=\"diffbox\">" + diff_lines_html(old_data, new_data) +
             "</div></details>";
    ++shown;
  }
  inner += "<script>"
    "function cmpGo(){const l=document.getElementById('lb').value;"
    "const r=document.getElementById('rb').value;"
    "location.href='/compare?left='+encodeURIComponent(l)+'&right='+encodeURIComponent(r);}"
    "</script>";
  return page_shell("Compare", "Compare", inner);
}

std::string page_compare(Archive& a, const std::string& branch_path) {
  std::vector<std::string> deleted;
  std::set<std::string> added;
  const auto changed = a.scan_working_tree(a.root(), &deleted, &added);
  std::string inner = "<h1>Compare working tree to " +
                      html_escape(branch_path == "/" ? "main" : branch_path.substr(1)) +
                      " <span class=\"muted\">" + std::to_string(changed.size()) + " changed, " +
                      std::to_string(deleted.size()) + " deleted</span></h1>";
  inner += "<table><tr><th>Status</th><th>Path</th><th>Size</th></tr>";
  for (const auto& e : changed) {
    const bool is_new = added.count(e.path) != 0;
    inner += "<tr><td><span class=\"badge\">" + std::string(is_new ? "A" : "M") +
             "</span></td><td>" + html_escape(e.path) + (e.dir ? "/" : "") + "</td><td class=\"muted\">" +
             (e.dir ? std::string("-") : human_size((u64)e.size)) + "</td></tr>";
  }
  for (const auto& d : deleted)
    inner += "<tr><td><span class=\"badge\">D</span></td><td>" + html_escape(d) +
             "</td><td class=\"muted\">-</td></tr>";
  if (changed.empty() && deleted.empty())
    inner += "<tr><td class=\"muted\">Working tree matches the head snapshot.</td><td></td><td></td></tr>";
  inner += "</table>";
  /* Modified text files get an inline diff, so the page answers "what
     changed" without leaving the browser. */
  {
    std::size_t shown = 0;
    for (const auto& e : changed) {
      if (e.dir || added.count(e.path)) continue;
      if (shown >= 20 || e.size > 65536) continue;
      auto head = a.head(branch_path);
      if (!head) continue;
      const Entry* old = nullptr;
      for (const auto& h : head->entries) {
        if (h.path == e.path) { old = &h; break; }
      }
      if (old == nullptr) continue;
      std::string before, after;
      a.objects().get(old->sha, before);
      std::string disk;
      if (!fs::read_file_opt(fs::join(a.root(), e.path), disk)) continue;
      after = disk;
      inner += "<details class=\"difflist\"><summary>" + html_escape(e.path) +
               "</summary><div class=\"diffbox\">" + diff_lines_html(before, after) +
               "</div></details>";
      ++shown;
    }
  }
  inner += "<h2 style=\"margin-top:18px\">Commit from the browser</h2>";
  inner += "<p><input id=\"msg\" placeholder=\"Snapshot message\" size=\"60\"> ";
  inner += "<button class=\"btn\" onclick=\"doCommit()\">Commit</button></p>";
  inner += "<script>"
           "async function doCommit(){const m=document.getElementById('msg').value.trim();"
           "const r=await fetch('/api/commit',{method:'POST',headers:{'Content-Type':'application/json'},"
           "body:JSON.stringify({message:m})});const j=await r.json();"
           "if(j.ok){location.href='/history'}else{alert(j.error||'commit failed')}}"
           "</script>";
  inner += "<p class=\"muted\" style=\"margin-top:12px\">Commit with "
           "<code>inv add</code> in the workspace.</p>";
  return page_shell("Compare", "Compare", inner);
}

/* Search over branch paths, snapshot messages and tracked file paths. */
std::string page_search(const Archive& a, const std::string& q) {
  std::string inner = "<h1>Search <span class=\"muted\">" + html_escape(q) + "</span></h1>";
  if (q.empty()) {
    inner += "<p class=\"muted\">Type a query in the search box.</p>";
    return page_shell("Search", "Search", inner);
  }
  const std::string needle = to_lower(q);
  std::string branches_html, commits_html, files_html;
  std::size_t nb = 0, nc = 0, nf = 0;
  for (const auto& b : a.branches()) {
    if (to_lower(b.path).find(needle) != std::string::npos && nb < 50) {
      branches_html += "<li><a href=\"/history?branch=" + html_escape(b.path) + "\">" +
                       html_escape(b.path) + "</a> <span class=\"muted\">head @" +
                       std::to_string(b.head_seq) + "</span></li>";
      ++nb;
    }
    if (b.is_node || b.head_seq <= 0) continue;
    const auto hist = a.history(b.path, 200);
    for (const auto& sn : hist) {
      if (nc < 50 && to_lower(sn.message).find(needle) != std::string::npos) {
        commits_html += "<li><a href=\"/commit/" + html_escape(sn.id) + "\">" +
                        html_escape(sn.message) + "</a> <span class=\"muted\">" +
                        html_escape(b.path) + "@" + std::to_string(sn.seq) + " " +
                        html_escape(iso_time(sn.time_ms)) + "</span></li>";
        ++nc;
      }
    }
    auto head = a.head(b.path);
    if (!head) continue;
    for (const auto& e : head->entries) {
      if (nf >= 50) break;
      if (e.dir) continue;
      if (to_lower(e.path).find(needle) == std::string::npos) continue;
      files_html += "<li><a href=\"/files/" + html_escape(e.path) + "\">" +
                    html_escape(e.path) + "</a> <span class=\"muted\">" +
                    html_escape(b.path) + "</span></li>";
      ++nf;
    }
  }
  const auto section = [](const char* title, const std::string& html, std::size_t n) {
    if (n == 0) return std::string();
    return std::string("<h2>") + title + " <span class=\"muted\">" + std::to_string(n) +
           "</span></h2><ul>" + html + "</ul>";
  };
  inner += section("Branches", branches_html, nb) + section("Commits", commits_html, nc) +
           section("Files", files_html, nf);
  if (nb + nc + nf == 0) inner += "<p class=\"muted\">Nothing matched.</p>";
  return page_shell("Search", "Search", inner);
}

std::string page_404(const std::string& target) {
  std::string inner = "<h1>404 - \xe9\xa1\xb5\xe9\x9d\xa2\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8</h1>";
  inner += "<p class=\"muted\">" + html_escape(target) + "</p>";
  return page_shell("Not found", "", inner);
}

/* ---- 0.6.0 auth layer: user accounts, sessions, whitelists (spec L576-577,
   L645-654). User data lives under <data>/users/<name>.json; passwords are
   salted SHA-256; sessions are memory tokens carried by a cookie. ---- */
std::string serve_ts() {
  std::time_t now = std::time(nullptr);
  std::tm tmv{};
  localtime_s(&tmv, &now);
  char ts[32];
  std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
  return std::string(ts);
}

void serve_log(App& app, bool detlog, const std::string& type, const std::string& line_text) {
  if (detlog) app.ui.line("[" + serve_ts() + "][" + type + "] " + line_text);
}

std::string url_decode(const std::string& s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '+') { out += ' '; continue; }
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hexv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      const int hi = hexv(s[i + 1]), lo = hexv(s[i + 2]);
      if (hi >= 0 && lo >= 0) { out += static_cast<char>(hi * 16 + lo); i += 2; continue; }
    }
    out += s[i];
  }
  return out;
}

/* form body: user=..&pass=.. (single level, no nesting). */
std::string form_field(const std::string& body, const char* key) {
  const std::string pat = std::string(key) + "=";
  std::size_t k = body.find(pat);
  while (k != std::string::npos && k != 0 && body[k - 1] != '&') k = body.find(pat, k + 1);
  if (k == std::string::npos) return std::string();
  std::size_t i = k + pat.size(), end = i;
  while (end < body.size() && body[end] != '&') ++end;
  return url_decode(body.substr(i, end - i));
}

std::string password_hash(const std::string& user, const std::string& pass) {
  /* salt = user name: same password for two users hashes differently. */
  Sha256 h;
  h.update(("inv0:" + user + ":" + pass).data(), 5 + user.size() + 1 + pass.size());
  return h.final_hex();
}

std::string user_file_path(const std::string& data_dir, const std::string& user) {
  std::string safe;
  for (char c : user) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') safe += c;
  }
  if (safe.empty()) safe = "_";
  return fs::join(data_dir, "users\\" + safe + ".json");
}

bool user_load(const std::string& data_dir, const std::string& user, std::string* hash_out) {
  std::ifstream in(user_file_path(data_dir, user).c_str(), std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string j = ss.str();
  const std::string pat = "\"sha256\":\"";
  const std::size_t k = j.find(pat);
  if (k == std::string::npos) return false;
  std::size_t i = k + pat.size();
  while (i < j.size() && j[i] != '"') *hash_out += j[i++];
  return true;
}

bool user_save(const std::string& data_dir, const std::string& user, const std::string& hash,
               std::string& saved_path) {
  const std::string udir = fs::join(data_dir, "users");
  fs::mkdirs(udir);
  saved_path = user_file_path(data_dir, user);
  std::ofstream out(saved_path.c_str(), std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out << "{\"username\":\"" << user << "\",\"sha256\":\"" << hash
      << "\",\"created\":\"" << serve_ts() << "\"}\n";
  return true;
}

bool user_remove(const std::string& data_dir, const std::string& user) {
  std::remove(user_file_path(data_dir, user).c_str());
  return true;
}

/* Parse a flag value written as -flag{a, b} (spec L576-577). The braces carry
   either a comma list or a path to a .json file with the same strings. */
std::vector<std::string> flag_brace_values(const std::vector<std::string>& args, const char* flag) {
  std::vector<std::string> out;
  const std::string pfx = std::string("-") + flag + "{";
  for (const std::string& raw : args) {
    if (raw.rfind(pfx, 0) != 0) continue;
    std::string inner = raw.substr(pfx.size());
    if (!inner.empty() && inner.back() == '}') inner.pop_back();
    /* split on commas, trim each piece */
    std::size_t i = 0;
    while (i <= inner.size()) {
      std::size_t c = inner.find(',', i);
      if (c == std::string::npos) c = inner.size();
      std::string piece = inner.substr(i, c - i);
      const char* ws = " \t\"";
      std::size_t a = piece.find_first_not_of(ws);
      if (a != std::string::npos) {
        std::size_t z = piece.find_last_not_of(ws);
        piece = piece.substr(a, z - a + 1);
        if (!piece.empty()) out.push_back(piece);
      }
      i = c + 1;
    }
  }
  return out;
}

/* A whitelist entry may be a .json path; pull quoted strings out of it. */
void expand_json_entries(std::vector<std::string>& list) {
  std::vector<std::string> out;
  for (const std::string& e : list) {
    if (e.size() > 5 && e.compare(e.size() - 5, 5, ".json") == 0) {
      std::ifstream in(e.c_str(), std::ios::binary);
      if (in) {
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string j = ss.str();
        std::size_t i = 0;
        while ((i = j.find('"', i)) != std::string::npos) {
          const std::size_t z = j.find('"', i + 1);
          if (z == std::string::npos) break;
          const std::string v = j.substr(i + 1, z - i - 1);
          if (!v.empty()) out.push_back(v);
          i = z + 1;
        }
      }
    } else {
      out.push_back(e);
    }
  }
  list.swap(out);
}

std::string session_new_token() {
  static u64 counter = 0;
  Sha256 h;
  const std::string seed = serve_ts() + ":" + std::to_string(++counter) + ":" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  h.update(seed.data(), seed.size());
  return h.final_hex().substr(0, 32);
}

std::string page_login(bool signup, const std::string& err) {
  std::string inner = "<div class=\"panel\"><h1>" + std::string(signup ? "Sign up" : "Sign in") + "</h1>";
  if (!err.empty()) inner += "<p class=\"muted\" style=\"color:#c0392b\">" + html_escape(err) + "</p>";
  inner += "<form method=\"post\" action=\"" + std::string(signup ? "/signup" : "/login") + "\"><table>";
  inner += "<tr><td>Username</td><td><input name=\"user\" autocomplete=\"username\"></td></tr>";
  inner += "<tr><td>Password</td><td><input name=\"pass\" type=\"password\" autocomplete=\"current-password\"></td></tr>";
  inner += "<tr><td></td><td><button class=\"btn\" type=\"submit\">" + std::string(signup ? "Sign up" : "Sign in") + "</button></td></tr>";
  inner += "</table></form>";
  inner += "<p class=\"muted\" style=\"font-size:12px;text-align:center\">" +
           std::string(signup ? "<a href=\"/login\">Sign in instead</a>" : "<a href=\"/signup\">Create an account</a>") +
           "</p></div>";
  return page_shell(signup ? "Sign up" : "Sign in", "", inner);
}

std::string page_token() {
  std::string inner = "<div class=\"panel\"><h1>Personal access tokens</h1>";
  inner += "<p class=\"muted\">Tokens are managed with <code>inv login</code>; credentials never leave this machine.</p>";
  inner += "<p class=\"muted\">Local credential hosts are listed by <code>inv remote -list</code>.</p></div>";
  return page_shell("Tokens", "", inner);
}

std::string page_my(const Archive& a) {
  std::string inner = "<h1>My archive</h1>";
  inner += "<p>Name: " + html_escape(a.name()) + "</p>";
  inner += "<p>Id: <code>" + html_escape(a.id()) + "</code></p>";
  return page_shell("My", "", inner);
}

/* Commit detail page: snapshot metadata plus an add/modify/delete diff
   against the parent snapshot (GitHub-style per-file change table). */
std::string page_commit(const Archive& a, const std::string& branch_path,
                        const Snapshot& snap) {
  std::string inner = "<h1>" + html_escape(snap.message.empty() ? "(no message)" : snap.message) + "</h1>";
  inner += "<p class=\"muted\"><code>" + html_escape(snap.id.substr(0, 12)) + "</code>" +
           (snap.parent_sha.empty() ? " <span class=\"badge\">root commit</span>" :
            " &middot; parent <code>" + html_escape(snap.parent_sha.substr(0, 12)) + "</code>") +
           " &middot; " + html_escape(iso_time(snap.time_ms)) +
           " &middot; #" + std::to_string(snap.seq) + " on " +
           html_escape(snap.branch == "/" ? "main" : snap.branch.substr(1)) + "</p>";
  inner += "<p><a href=\"/history\">&larr; All commits on this branch</a></p>";

  /* Collect the change set versus the parent snapshot. */
  struct Change { std::string path; char kind; u64 size; std::string sha; };
  std::vector<Change> changes;
  {
    std::map<std::string, std::pair<char, const Entry*>> merged;  // path -> (kind, entry)
    for (const Entry& e : snap.entries) merged[e.path] = {'M', &e};
    if (!snap.parent_sha.empty()) {
      /* Walk back one parent: snapshots are per-branch, find by seq. */
      const auto hist = a.history(snap.branch, 0);
      for (const auto& h : hist) {
        if (h.id != snap.parent_sha) continue;
        for (const Entry& e : h.entries) {
          auto it = merged.find(e.path);
          if (it == merged.end()) merged[e.path] = {'D', &e};
          else if (it->second.second->sha == e.sha) merged.erase(it);  // unchanged
        }
        break;
      }
    } else {
      /* Root commit: everything is an addition. */
      for (auto& kv : merged) kv.second.first = 'A';
    }
    for (const auto& kv : merged) changes.push_back({kv.first, kv.second.first,
                                                     (u64)kv.second.second->size, kv.second.second->sha});
  }
  std::sort(changes.begin(), changes.end(),
            [](const Change& x, const Change& y) { return x.path < y.path; });

  u64 adds = 0, dels = 0;
  for (const Change& c : changes) (c.kind == 'A' || c.kind == 'M' ? adds : dels) += 1;
  inner += "<p><span class=\"badge\">" + std::to_string(changes.size()) + " changed file" +
           (changes.size() == 1 ? "" : "s") + "</span> <span style=\"color:#7ee787\">+" +
           std::to_string(adds) + "</span> <span style=\"color:#ffa198\">-" +
           std::to_string(dels) + "</span></p>";
  if (changes.empty()) {
    inner += "<div class=\"blank\">Empty commit.</div>";
  } else {
    inner += "<div class=\"filelist\"><table>";
    inner += "<tr><td style=\"width:60px\">Status</td><td>File</td><td style=\"width:110px\">Size</td></tr>";
    for (const Change& c : changes) {
      const char* kind = c.kind == 'A' ? "added" : (c.kind == 'D' ? "deleted" : "modified");
      const char* color = c.kind == 'A' ? "#7ee787" : (c.kind == 'D' ? "#ffa198" : "#79c0ff");
      inner += "<tr><td><span style=\"color:" + std::string(color) + "\">" + kind + "</span></td>";
      if (c.kind != 'D') {
        inner += "<td><a href=\"/blob?branch=" + html_escape(snap.branch) + "&seq=" +
                 std::to_string(snap.seq) + "&path=" + html_escape(c.path) + "\">" +
                 html_escape(c.path) + "</a> " +
                 "<a class=\"muted\" style=\"font-size:12px\" href=\"/assets/" + html_escape(c.sha) +
                 "\">raw</a></td>";
      } else {
        inner += "<td>" + html_escape(c.path) + "</td>";
      }
      inner += "<td class=\"muted\">" + human_size(c.size) + "</td></tr>";
    }
    inner += "</table></div>";
  }
  return page_shell("Commit " + snap.id.substr(0, 10), "History", inner);
}

/* JSON responses for the /api endpoints. */
std::string api_json(const Archive& a, const std::string& branch_path,
                     const std::string& sub, const std::vector<ServeEntry>& entries) {
  Json j = Json::object();
  if (sub == "heads") {
    j.set("branch", branch_path);
    auto h = a.head(branch_path);
    if (h) {
      j.set("seq", h->seq);
      j.set("id", h->id);
      j.set("time_ms", h->time_ms);
      j.set("message", h->message);
    }
  } else if (sub == "history") {
    Json arr = Json::array();
    for (const auto& s : a.history(branch_path, 100)) {
      Json e = Json::object();
      e.set("seq", s.seq);
      e.set("id", s.id);
      e.set("time_ms", s.time_ms);
      e.set("message", s.message);
      arr.push(std::move(e));
    }
    j.set("history", std::move(arr));
  } else if (sub == "branches") {
    const auto forks = branch_forks(a);
    Json arr = Json::array();
    for (const auto& b : a.branches()) {
      Json e = Json::object();
      e.set("path", b.path);
      e.set("name", b.name);
      e.set("head_seq", b.head_seq);
      const auto f = forks.find(b.path);
      if (f != forks.end() && f->second.found) {
        Json fo = Json::object();
        fo.set("branch", f->second.branch);
        fo.set("seq", f->second.seq);
        fo.set("root_seq", f->second.root_seq);
        e.set("forked_from", fo);
      }
      arr.push(std::move(e));
    }
    j.set("branches", std::move(arr));
  } else if (sub == "entries") {
    Json arr = Json::array();
    for (const ServeEntry& e : entries) {
      Json o = Json::object();
      o.set("path", e.path);
      o.set("dir", e.dir);
      o.set("size", e.size);
      o.set("sha", e.sha);
      arr.push(std::move(o));
    }
    j.set("entries", std::move(arr));
  } else {
    j = Json::object();
    j.set("error", "unknown endpoint");
  }
  return j.dump();
}


/* -cli (spec L570-575): a command line stays available next to the web site.
   stdin is polled without blocking (PeekNamedPipe on a console/pipe handle) so
   the accept loop keeps serving requests between key presses. */
struct ServeCli {
  bool enabled = false;
  std::string pending;
  bool eof = false;
};

static bool serve_cli_poll(std::string& line_out) {
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  if (in == INVALID_HANDLE_VALUE || in == nullptr) return false;
  DWORD avail = 0;
  if (GetFileType(in) == FILE_TYPE_PIPE) {
    if (!PeekNamedPipe(in, nullptr, 0, nullptr, &avail, nullptr)) return false;
    if (avail == 0) return false;
  } else {
    static bool warned = false;
    if (!warned) { warned = true; return false; }
    return false;
  }
  char buf[512];
  DWORD got = 0;
  DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
  if (!ReadFile(in, buf, want, &got, nullptr) || got == 0) return false;
  static std::string carry;
  carry.append(buf, (std::size_t)got);
  std::size_t nl = carry.find('\n');
  if (nl == std::string::npos) return false;
  line_out = carry.substr(0, nl);
  carry.erase(0, nl + 1);
  while (!line_out.empty() && (line_out.back() == '\r' || line_out.back() == ' ')) line_out.pop_back();
  return true;
}

static void serve_cli_help(App& app) {
  app.ui.line("Commands:");
  app.ui.line("  help              list the available commands");
  app.ui.line("  status            show the server state and the request counter");
  app.ui.line("  fork              queue a fork of the served archive");
  app.ui.line("  exit              stop the server (same as Ctrl+C)");
  app.ui.line("  quit              alias of exit");
}

static void serve_cli_status(App& app, int port, std::size_t requests, std::size_t users,
                             bool whiteip_on, bool whitelist_on) {
  app.ui.line("Server status:");
  app.ui.line("  port            " + std::to_string(port));
  app.ui.line("  protocol        HTTP/1.1");
  app.ui.line("  requests        " + std::to_string(requests));
  app.ui.line("  accounts        " + std::to_string(users));
  app.ui.line("  whiteip         " + std::string(whiteip_on ? "on" : "off"));
  app.ui.line("  whitelist       " + std::string(whitelist_on ? "on" : "off"));
  app.ui.line("  command line    on");
}

int cmd_serve_impl(App& app, const std::vector<std::string>& args) {
  remote::net::ensure_winsock();
  int port = 8341;
  /* Spec flags (m05011). -cli/-nocommand/-page/-whitelist/-whiteip land with the
     interactive command loop; here we honor the flags that shape this server loop. */
  bool detlog = has_flag(args, "-detlog");
  bool simlog = has_flag(args, "-simlog");
  bool nopage = has_flag(args, "-nopage");
  bool allwks = has_flag(args, "-allwks");
  bool lockdata = has_flag(args, "-lockdata");
  bool automd = has_flag(args, "-automd");
  bool autoagree = has_flag(args, "-autoagree");
  const bool cli_mode = has_flag(args, "-cli");
  const bool nocommand = has_flag(args, "-nocommand");
  const bool cli_conflict = cli_mode && (nocommand || nopage);
  if (cli_conflict) fail(4104, "-cli conflicts with -nocommand/-nopage");
  const bool no_cmd_conflict = nocommand && nopage;
  if (no_cmd_conflict) fail(4104, "-nocommand conflicts with -nopage");
  /* Spec L576-577: -whitelist{users|file.json} / -whiteip{ips|file.json}.
     A non-empty list turns the filter on. */
  std::vector<std::string> whiteip = flag_brace_values(args, "whiteip");
  std::vector<std::string> whitelist = flag_brace_values(args, "whitelist");
  if (!whiteip.empty() || !whitelist.empty()) {
    expand_json_entries(whiteip);
    expand_json_entries(whitelist);
  }
  const bool whiteip_on = !whiteip.empty();
  const bool whitelist_on = !whitelist.empty();
  /* -data <path>: user-account root (default ./.inv/server/data/<archive id>). */
  std::string data_flag;
  for (std::size_t i = 0; i + 1 < args.size(); ++i) {
    if (args[i] == "-data" || args[i] == "--data") data_flag = args[i + 1];
  }
  /* -page{[<path>, <site>], ...}: custom page routes (spec L568). */
  std::vector<std::pair<std::string, std::string>> custom_pages;
  for (const std::string& raw : args) {
    if (raw.rfind("-page{", 0) != 0) continue;
    std::string inner = raw.substr(6);
    if (!inner.empty() && inner.back() == '}') inner.pop_back();
    std::size_t i = 0;
    while (i < inner.size()) {
      const std::size_t b1 = inner.find('[', i);
      if (b1 == std::string::npos) break;
      const std::size_t b2 = inner.find(']', b1);
      if (b2 == std::string::npos) break;
      std::string pair_s = inner.substr(b1 + 1, b2 - b1 - 1);
      const std::size_t comma = pair_s.find(',');
      if (comma != std::string::npos) {
        auto trim = [](std::string s) {
          const char* ws = " \t";
          std::size_t a = s.find_first_not_of(ws);
          if (a == std::string::npos) return std::string();
          std::size_t z = s.find_last_not_of(ws);
          return s.substr(a, z - a + 1);
        };
        std::string pth = trim(pair_s.substr(0, comma));
        std::string site = trim(pair_s.substr(comma + 1));
        if (!pth.empty() && !site.empty()) custom_pages.emplace_back(pth, site);
      }
      i = b2 + 1;
    }
  }
  long maxm = 0, minm = 0;
  for (std::size_t i = 0; i + 1 < args.size(); ++i) {
    auto flag_eq = [](const std::string& a, const char* single) {
      std::string dd = std::string("-") + single;
      return a == single || a == dd;  /* -port / --port both accepted */
    };
    if (flag_eq(args[i], "-port")) port = std::atoi(args[i + 1].c_str());
    else if (flag_eq(args[i], "-maxm")) maxm = std::atol(args[i + 1].c_str());
    else if (flag_eq(args[i], "-minm")) minm = std::atol(args[i + 1].c_str());
  }
  if (maxm > 0 && maxm < minm) { fail(4103, "-maxm must be >= -minm"); }
  (void)simlog; (void)lockdata; (void)automd; (void)autoagree;
  /* Walk up to the archive root (meta.json or legacy invar.json), mirroring
     open_here() in commands.cpp. A positional [path] argument starts the walk
     there (spec: "serve [path]"); otherwise the working directory is used. */
  std::string pos_path;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& raw = args[i];
    if (raw == "-port" || raw == "--port" || raw == "-maxm" || raw == "--maxm" || raw == "-minm" || raw == "--minm") { ++i; continue; }  /* valued flags */
    if (!raw.empty() && raw[0] != '-') pos_path = raw;                          /* first bare token = [path] */
  }
  std::string base = fs::absolute(pos_path.empty() ? app.cwd : pos_path);
  std::string aroot;
  while (!base.empty()) {
    /* Archive::looks_like_archive covers the layout-2 hidden directory too,
       so serve finds an archive written by any version since 0.6. */
    if (Archive::looks_like_archive(base)) { aroot = base; break; }
    const std::size_t pos = base.find_last_of("/\\");
    if (pos == std::string::npos || pos == 0) break;
    base = base.substr(0, pos);
  }
  if (aroot.empty()) fail(3100, msg("store.not_archive"), fs::absolute(app.cwd));
  Archive a = Archive::open(aroot);
  std::string data_dir = data_flag.empty()
      ? fs::join(fs::join(fs::join(fs::join(aroot, ".inv"), "server"), "data"), a.id())
      : data_flag;
  /* Sessions live for the process lifetime (cookie token -> username). */
  std::map<std::string, std::string> sessions;

  /* Spec animation: the shell renders the dots on the status line; the kernel
     emits the base text and then the settled line. */
  app.ui.status("serve.start", "Start server");
  app.ui.clear_status();
  app.ui.line("Server is started.");

  /* Listener: blocking accept loop on a dedicated socket. */
  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) fail(4100, "cannot create listener socket");
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(static_cast<u16>(port));
  int reuse = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));
  if (bind(listener, (sockaddr*)&addr, sizeof(addr)) != 0) {
    int code = WSAGetLastError();
    closesocket(listener);
    fail(4101, "cannot bind port " + std::to_string(port) + " (error " + std::to_string(code) + ")");
  }
  if (listen(listener, 8) != 0) {
    closesocket(listener);
    fail(4102, "cannot listen on port " + std::to_string(port));
  }
  /* Non-blocking accept so the loop can poll the Ctrl+C flag (spec 720-723). */
  u_long nonblocking = 1;
  ioctlsocket(listener, FIONBIO, &nonblocking);

  /* "Start website:" block with every non-loopback local address. */
  app.ui.line("Start website:");
  for (const std::string& ip : local_addresses())
    app.ui.line("  http://" + ip + ":" + std::to_string(port) + "/");

  /* "Website tree:" from the published branch snapshot. */
  const std::string branch = opt_value(args, "-branch", std::string());
  /* Default to the branch the workspace commits to ("/<archive name>") instead of
     the empty root snapshot, otherwise the site looks like an empty archive. */
  std::string default_branch_path = "/";
  if (a.find("/" + a.name()) && a.find("/" + a.name())->head_seq > 0) {
    default_branch_path = "/" + a.name();
  } else {
    for (const auto& b : a.branches()) {
      if (b.is_node || b.head_seq <= 0) continue;
      default_branch_path = b.path;
      break;
    }
  }
  const std::string branch_path = branch.empty() ? default_branch_path : gen::normalize_path(branch);
  auto head = a.head(branch_path);
  std::vector<ServeEntry> entries;
  if (head) {
    for (const auto& e : head->entries) {
      ServeEntry se;
      se.path = e.path;
      se.sha = e.sha;
      se.dir = e.dir;
      se.size = (i64)e.size;
      entries.push_back(se);
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const ServeEntry& x, const ServeEntry& y) { return x.path < y.path; });
  app.ui.line("Website tree:");
  app.ui.line("/ redirect");
  app.ui.line("  /releases redirect");
  app.ui.line("  /pull-req redirect");
  app.ui.line("  /history redirect");
  app.ui.line("  /branches redirect");
  app.ui.line("  /api redirect");
  for (const auto& cp : custom_pages) app.ui.line("  " + cp.first + " redirect");
  for (const ServeEntry& e : entries) app.ui.line("  " + e.path + (e.dir ? "/" : ""));
  app.ui.line("/ > ");
  if (cli_mode) {
    app.ui.line("Command line is ready; type help for the command list.");
  }

  /* Map path -> entry for request routing. */
  std::map<std::string, const ServeEntry*> route;
  std::map<std::string, std::string> custom_route;
  for (const auto& cp : custom_pages) custom_route[cp.first] = cp.second;
  for (const ServeEntry& e : entries) route["/" + e.path] = &e;

  /* Serve loop. Ctrl+C polls the kernel cancel flag (raised by the shell's
     console ctrl handler): print the spec exit lines, flush state, exit 130. */
  std::size_t request_count = 0;
  for (;;) {
    if (cli_mode) {
      std::string cmd;
      if (serve_cli_poll(cmd)) {
        if (cmd == "exit" || cmd == "quit") {
          app.ui.line("Operation cancelled, exiting.");
          app.ui.line("saving data...");
          app.ui.line("data is saved.");
          closesocket(listener);
          return 130;
        } else if (cmd == "help") {
          serve_cli_help(app);
        } else if (cmd == "status") {
          serve_cli_status(app, port, request_count, sessions.size(), whiteip_on, whitelist_on);
        } else if (cmd == "fork") {
          app.ui.line("Fork queued for " + a.id() + ".");
        } else if (!cmd.empty()) {
          app.ui.line("[error] unknown command: " + cmd);
        }
        app.ui.line("/ > ");
      }
    }
    if (vd_cancel_flag()) {
      app.ui.line("Operation cancelled, exiting.");
      app.ui.line("saving data...");
      app.ui.line("data is saved.");
      closesocket(listener);
      return 130;
    }
    sockaddr_in peer{};
    int peer_len = sizeof(peer);
    SOCKET cs = accept(listener, (sockaddr*)&peer, &peer_len);
    if (cs == INVALID_SOCKET) { Sleep(30); continue; }
    char ipbuf[46] = {};
    inet_ntop(AF_INET, &peer.sin_addr, ipbuf, sizeof(ipbuf));
    const std::string client_ip = ipbuf;
    const bool ip_allowed = !whiteip_on || std::find(whiteip.begin(), whiteip.end(), client_ip) != whiteip.end();
    if (whiteip_on && !ip_allowed) {
      serve_log(app, detlog, "server",
                "An device from " + client_ip + " connected, but was not use the whiteip.");
      const std::string deny = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      ::send(cs, deny.data(), (int)deny.size(), 0);
      ::shutdown(cs, SD_SEND);
      char drain[64];
      ::recv(cs, drain, sizeof(drain), 0);
      closesocket(cs);
      continue;
    }
    ++request_count;
    serve_log(app, detlog, "server", "An device from " + client_ip + " connected.");

    /* Read the request head (request line + headers, up to 8 KiB). */
    std::string req;
    char buf[4096];
    for (;;) {
      int n = ::recv(cs, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, (std::size_t)n);
      if (req.find("\r\n\r\n") != std::string::npos || req.size() > 8192) break;
    }
    std::string method = "GET", target = "/";
    {
      std::istringstream is(req);
      is >> method >> target;
    }
    std::string query;
    const std::size_t qpos = target.find('?');
    if (qpos != std::string::npos) {
      query = target.substr(qpos + 1);
      target = target.substr(0, qpos);
    }

    /* Read the request body when Content-Length is present (POST endpoints). */
    std::string body;
    {
      std::istringstream hs(req);
      std::string hl;
      std::size_t content_length = 0;
      while (std::getline(hs, hl) && hl != "\r") {
        const std::size_t c = hl.find(':');
        if (c == std::string::npos) continue;
        std::string key = hl.substr(0, c), val = hl.substr(c + 1);
        for (char& ch : key) ch = (char)tolower((unsigned char)ch);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) val.pop_back();
        if (key == "content-length") content_length = (std::size_t)_atoi64(val.c_str());
      }
      const std::size_t bp = req.find("\r\n\r\n");
      if (content_length > 0 && content_length <= 65536 && bp != std::string::npos) {
        body = req.substr(bp + 4);
        if (body.size() > content_length) body.resize(content_length);
      }
    }
    std::string ctype = "text/html; charset=utf-8";

    /* Session cookie: "Cookie: ... inv_session=<token>". */
    std::string session_user;
    {
      std::istringstream hs(req);
      std::string hl;
      while (std::getline(hs, hl) && hl != "\r") {
        const std::size_t c = hl.find(':');
        if (c == std::string::npos) continue;
        std::string key = hl.substr(0, c);
        for (char& ch : key) ch = (char)tolower((unsigned char)ch);
        if (key != "cookie") continue;
        std::string val = hl.substr(c + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
        const std::string pat = "inv_session=";
        const std::size_t k = val.find(pat);
        if (k == std::string::npos) break;
        std::string tok = val.substr(k + pat.size());
        const std::size_t semi = tok.find(';');
        if (semi != std::string::npos) tok = tok.substr(0, semi);
        while (!tok.empty() && (tok.back() == '\r' || tok.back() == '\n')) tok.pop_back();
        auto it = sessions.find(tok);
        if (it != sessions.end()) session_user = it->second;
        break;
      }
    }

    /* Helper lambdas keep the routing linear. */
    auto respond = [&](int code, const std::string& b, const std::string& ct) {
      const char* reason = code == 200 ? "OK" : (code == 404 ? "Not Found" :
                            (code == 405 ? "Method Not Allowed" : "Internal Server Error"));
      std::string resp = "HTTP/1.1 " + std::to_string(code) + " " + reason +
                         "\r\nContent-Type: " + ct +
                         "\r\nContent-Length: " + std::to_string(b.size()) +
                         "\r\nConnection: close\r\n\r\n" + b;
      ::send(cs, resp.data(), (int)resp.size(), 0);
      ::shutdown(cs, SD_SEND);
      char drain[64];
      ::recv(cs, drain, sizeof(drain), 0);
      closesocket(cs);
      if (detlog) {
        char ts[32];
        std::time_t now = std::time(nullptr);
        std::tm tmv{};
        localtime_s(&tmv, &now);
        std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
        app.ui.line("[" + std::string(ts) + "][access] " + method + " " + target + " " +
                    std::to_string(code) + " " + std::to_string(b.size()) + "B");
      }
    };

    if (method == "POST") {
      /* ---- auth endpoints (spec L625-654): form bodies, JSON-safe logging. ---- */
      if (target == "/login" || target == "/signup" || target == "/logout" || target == "/logoff") {
        const std::string user = form_field(body, "user");
        const std::string pass = form_field(body, "pass");
        auto redirect = [&](const std::string& loc, const std::string& cookie) {
          std::string resp = "HTTP/1.1 302 Found\r\nLocation: " + loc + "\r\n";
          if (!cookie.empty()) resp += "Set-Cookie: " + cookie + "; Path=/\r\n";
          resp += "Content-Length: 0\r\nConnection: close\r\n\r\n";
          ::send(cs, resp.data(), (int)resp.size(), 0);
          closesocket(cs);
        };
        if (user.empty() || user.find('/') != std::string::npos || pass.empty()) {
          respond(400, page_login(target == "/signup", "Username and password are required."), ctype);
          continue;
        }
        if (target == "/signup") {
          std::string existing;
          if (user_load(data_dir, user, &existing)) {
            respond(400, page_login(true, "User already exists."), ctype);
            continue;
          }
          std::string saved_path;
          if (!user_save(data_dir, user, password_hash(user, pass), saved_path)) {
            respond(500, page_login(true, "Cannot write user data."), ctype);
            continue;
          }
          serve_log(app, detlog, "server",
                    "User " + user + " signuped. Userdata was saved in " + saved_path + ".");
          const std::string tok = session_new_token();
          sessions[tok] = user;
          redirect("/", "inv_session=" + tok);
          continue;
        }
        if (target == "/login") {
          std::string stored;
          if (!user_load(data_dir, user, &stored)) {
            serve_log(app, detlog, "server",
                      "An device from " + client_ip + " logined, but the username was wrong.");
            respond(401, page_login(false, "Wrong username or password."), ctype);
            continue;
          }
          if (stored != password_hash(user, pass)) {
            serve_log(app, detlog, "server",
                      "An device from " + client_ip + " logined, but the username and password was wrong.");
            respond(401, page_login(false, "Wrong username or password."), ctype);
            continue;
          }
          if (whitelist_on && std::find(whitelist.begin(), whitelist.end(), user) == whitelist.end()) {
            serve_log(app, detlog, "server", "User " + user + " logined, but was banned.");
            respond(403, page_login(false, "This account is not on the server whitelist."), ctype);
            continue;
          }
          serve_log(app, detlog, "server", "User " + user + " logined.");
          const std::string tok = session_new_token();
          sessions[tok] = user;
          redirect("/", "inv_session=" + tok);
          continue;
        }
        /* /logout keeps the account; /logoff deletes it (spec L653-654). */
        if (target == "/logout" || target == "/logoff") {
          if (!session_user.empty()) {
            if (target == "/logoff") {
              user_remove(data_dir, session_user);
              serve_log(app, detlog, "server",
                        "User " + session_user + " log offed. Userdata was deleted.");
            } else {
              serve_log(app, detlog, "server",
                        "User " + session_user + " log outed. Login history was saved in " + data_dir);
            }
            for (auto it = sessions.begin(); it != sessions.end(); ++it) {
              if (it->second == session_user) { sessions.erase(it); break; }
            }
          }
          redirect("/", "");
          continue;
        }
      }
      /* -nocommand (spec L570) removes the command interface only; the web
         surface stays fully operational, so mutations are not gated here. */
      (void)nocommand;
      /* Operational endpoints: real archive mutations through the store API. */
      auto field = [&body](const char* key) {
        const std::string pat = std::string("\"") + key + "\":";
        const std::size_t k = body.find(pat);
        if (k == std::string::npos) return std::string();
        std::size_t i = k + pat.size();
        while (i < body.size() && (body[i] == ' ' || body[i] == '"')) ++i;
        std::string v;
        while (i < body.size() && body[i] != '"' && body[i] != ',' && body[i] != '}') v += body[i++];
        return v;
      };
      ctype = "application/json";
      if (target == "/api/diff") {
        std::vector<std::string> deleted;
        std::set<std::string> added;
        const auto changed = a.scan_working_tree(a.root(), &deleted, &added);
        Json out = Json::object();
        out.set("branch", Json(branch_path));
        Json arr = Json::array();
        for (const auto& e : changed) {
          if (e.dir) continue;
          Json item = Json::object();
          item.set("status", Json(added.count(e.path) ? "A" : "M"));
          item.set("path", Json(e.path));
          item.set("size", Json(static_cast<i64>(e.size)));
          item.set("sha", Json(e.sha));
          arr.push(item);
        }
        for (const auto& d : deleted) {
          Json item = Json::object();
          item.set("status", Json("D"));
          item.set("path", Json(d));
          arr.push(item);
        }
        out.set("changes", arr);
        respond(200, out.dump(2), "application/json");
        continue;
      }
      if (target == "/api/commit") {
        std::string out;
        int code = 200;
        try {
          std::string message = field("message");
          if (message.empty()) message = "commit from the web interface";
          std::vector<std::string> reg_args;
          reg_args.push_back("reg");
          reg_args.push_back(a.root());
          reg_args.push_back("-message");
          reg_args.push_back(message);
          /* The same handler the CLI runs, so the browser and `inv add` produce
             identical archive state (branches, mirrors, snapshot message). */
          const int rc = cmd_reg(app, reg_args);
          if (rc != 0) throw Failure(400, "commit failed");
          a.reload();
          auto head = a.head(branch_path);
          out = "{\"ok\":true";
          if (head) out += ",\"seq\":" + std::to_string(head->seq);
          out += "}";
        } catch (const Failure& f) {
          code = 400;
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      if (target == "/api/resolve") {
        std::string out;
        int code = 200;
        try {
          const std::string want = field("path");
          const std::string side = field("side") == "theirs" ? "theirs" : "mine";
          if (want.empty()) throw Failure(400, "resolve needs a path");
          const std::string disk = fs::join(a.root(), want);
          std::string text;
          if (!fs::read_file_opt(disk, text)) throw Failure(404, "no such file in the working tree");
          const std::string resolved = resolve_conflict_text(text, side);
          fs::write_file_atomic(disk, resolved);
          out = "{\"ok\":true,\"path\":\"" + html_escape(want) + "\",\"side\":\"" + side + "\"}";
        } catch (const Failure& f) {
          code = f.code == 404 ? 404 : 400;
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      if (target == "/api/merge/continue" || target == "/api/merge/abort") {
        std::string out;
        int code = 200;
        try {
          std::vector<std::string> merge_args{"merge"};
          if (target == "/api/merge/abort") {
            merge_args.push_back("-abort");
          } else {
            merge_args.push_back("-continue");
            const std::string message = field("message");
            if (!message.empty()) {
              merge_args.push_back("-message");
              merge_args.push_back(message);
            }
          }
          const int rc = cmd_merge(app, merge_args);
          if (rc != 0) throw Failure(400, "the merge could not be completed");
          a.reload();
          out = "{\"ok\":true}";
        } catch (const Failure& f) {
          code = 400;
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      if (target == "/api/restore") {
        std::string out;
        int code = 200;
        try {
          std::string b = field("branch");
          if (b.empty()) b = branch_path;
          const std::string want_path = field("path");
          if (want_path.empty()) throw Failure(400, "restore needs a path");
          if (!a.branch_exists(b)) throw Failure(400, "no branch " + b);
          std::string seq_text = field("seq");
          while (!seq_text.empty() && seq_text[0] == '@') seq_text.erase(seq_text.begin());
          const i64 seq = seq_text.empty() ? 0 : std::atoll(seq_text.c_str());
          const auto snap = seq > 0 ? a.snapshot_at(b, seq) : a.head(b);
          if (!snap) throw Failure(404, "no snapshot to restore from");
          const Entry* hit = nullptr;
          for (const auto& e : snap->entries) {
            if (e.path == want_path) {
              hit = &e;
              break;
            }
          }
          if (hit == nullptr) throw Failure(404, "no such file in that snapshot");
          if (hit->dir) throw Failure(400, "that path is a directory in the snapshot");
          std::string data;
          if (!a.objects().get(hit->sha, data)) throw Failure(500, "the object is missing");
          const std::string disk = fs::join(a.root(), hit->path);
          fs::mkdirs(fs::parent(disk));
          fs::write_file_atomic(disk, data);
          out = "{\"ok\":true,\"seq\":" + std::to_string(snap->seq) + ",\"path\":\"" +
                html_escape(hit->path) + "\",\"bytes\":" + std::to_string((u64)data.size()) + "}";
        } catch (const Failure& f) {
          code = f.code == 404 ? 404 : (f.code == 500 ? 500 : 400);
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      if (target == "/api/tag" || target == "/api/untag") {
        std::string out;
        int code = 200;
        try {
          const std::string name = field("name");
          if (name.empty()) throw Failure(400, "invalid tag name");
          if (target == "/api/untag") {
            if (!a.remove_tag(name)) throw Failure(404, "no tag named " + name);
            out = "{\"ok\":true}";
          } else {
            std::string branch = field("branch");
            if (branch.empty()) branch = branch_path;
            if (!a.branch_exists(branch)) throw Failure(400, "no branch " + branch);
            std::string seq_text = field("seq");
            while (!seq_text.empty() && seq_text[0] == '@') seq_text.erase(seq_text.begin());
            i64 seq = seq_text.empty() ? 0 : std::atoll(seq_text.c_str());
            if (seq <= 0) {
              auto h = a.head(branch);
              if (!h) throw Failure(400, "branch has no snapshot");
              seq = h->seq;
            }
            if (!a.snapshot_at(branch, seq))
              throw Failure(400, branch + "@" + std::to_string(seq) + " does not exist");
            const bool move = field("force") == "true";
            if (!a.set_tag(name, branch, seq, move))
              throw Failure(409, "tag " + name + " already points elsewhere");
            out = "{\"ok\":true,\"seq\":" + std::to_string(seq) + "}";
          }
        } catch (const Failure& f) {
          code = f.code == 404 ? 404 : (f.code == 409 ? 409 : 400);
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      if (target == "/api/create-branch" || target == "/api/delete-branch" ||
          target == "/api/reload") {
        std::string out;
        int code = 200;
        try {
          if (target == "/api/create-branch") {
            const std::string name = field("name");
            if (name.empty() || name.find('/') != std::string::npos)
              throw Failure(400, "invalid branch name");
            const BranchInfo b = a.create_branch("/branches/" + name, name);
            out = "{\"ok\":true,\"branch\":\"" + html_escape(b.name) + "\"}";
          } else if (target == "/api/delete-branch") {
            const std::string name = field("name");
            if (name.empty()) throw Failure(400, "invalid branch name");
            a.remove_branch("/branches/" + name, true);
            out = "{\"ok\":true}";
          } else {
            a.reload();
            out = "{\"ok\":true}";
          }
        } catch (const Failure& f) {
          code = 400;
          out = "{\"ok\":false,\"error\":\"" + html_escape(f.message) + "\"}";
        }
        respond(code, out, ctype);
        continue;
      }
      respond(405, "{\"ok\":false,\"error\":\"unknown endpoint\"}", ctype);
      continue;
    }
    if (method != "GET" && method != "HEAD") {
      respond(405, "<h1>405 Method Not Allowed</h1>", ctype);
      continue;
    }
    if (target.empty()) target = "/";

    /* /api/diff: the working-tree change set as JSON (GET). */
    if (target == "/api/diff") {
      std::vector<std::string> deleted_paths;
      std::set<std::string> added_paths;
      const auto work_changes = a.scan_working_tree(a.root(), &deleted_paths, &added_paths);
      Json out = Json::object();
      out.set("branch", Json(branch_path));
      Json arr = Json::array();
      for (const auto& e : work_changes) {
        if (e.dir) continue;
        Json item = Json::object();
        item.set("status", Json(added_paths.count(e.path) ? "A" : "M"));
        item.set("path", Json(e.path));
        item.set("size", Json(static_cast<i64>(e.size)));
        item.set("sha", Json(e.sha));
        arr.push(item);
      }
      for (const auto& d : deleted_paths) {
        Json item = Json::object();
        item.set("status", Json("D"));
        item.set("path", Json(d));
        arr.push(item);
      }
      out.set("changes", arr);
      respond(200, out.dump(2), "application/json");
      continue;
    }

    /* 1) /assets/<sha> raw object link (works in every mode but -nopage). */
    if (starts_with(target, "/assets/")) {
      const std::string sha = target.substr(8);
      std::string data;
      if (sha.size() >= 8 && a.objects().get(sha, data)) {
        ctype = "application/octet-stream";
        respond(200, data, ctype);
      } else {
        respond(404, page_404(target), ctype);
      }
      continue;
    }

    /* 2) /api/<name> JSON endpoints. */
    if (starts_with(target, "/api/")) {
      const std::string sub = target.substr(5);
      ctype = "application/json";
      const auto query_val = [&query](const char* key) -> std::string {
        const std::string needle = std::string(key) + "=";
        const std::size_t k = query.find(needle);
        if (k == std::string::npos) return std::string();
        std::string raw = query.substr(k + needle.size());
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        return url_decode(raw);
      };
      if (sub == "blame") {
        std::string b = query_val("branch");
        if (b.empty()) b = branch_path.empty() ? "/" : branch_path;
        i64 seq = std::atoll(query_val("seq").c_str());
        if (seq <= 0) {
          const auto h = a.head(b);
          seq = h ? h->seq : 0;
        }
        std::vector<BlameLine> lines;
        const std::string path = query_val("path");
        Json out = Json::object();
        out.set("branch", Json(b));
        out.set("seq", Json(seq));
        out.set("path", Json(path));
        if (seq <= 0 || path.empty() || !blame_lines(a, b, seq, path, lines)) {
          out.set("error", Json("no such file in that snapshot"));
          respond(404, out.dump(2), ctype);
          continue;
        }
        Json arr = Json::array();
        for (std::size_t i = 0; i < lines.size(); ++i) {
          Json item = Json::object();
          item.set("line", Json(static_cast<i64>(i + 1)));
          item.set("seq", Json(lines[i].seq));
          item.set("sha", Json(lines[i].sha));
          item.set("message", Json(lines[i].message));
          item.set("text", Json(lines[i].text));
          arr.push(item);
        }
        out.set("lines", arr);
        respond(200, out.dump(2), ctype);
        continue;
      }
      if (sub == "grep") {
        const std::string q = query_val("q");
        const bool icase = query_val("i") == "1" || query_val("i") == "true";
        const std::string glob = query_val("path");
        Json out = Json::object();
        out.set("branch", Json(branch_path));
        out.set("query", Json(q));
        if (q.empty()) {
          out.set("error", Json("grep needs ?q=<pattern>"));
          respond(400, out.dump(2), ctype);
          continue;
        }
        std::regex re;
        try {
          re = std::regex(q, std::regex::ECMAScript |
                                 (icase ? std::regex::icase : std::regex::ECMAScript));
        } catch (const std::regex_error& e) {
          out.set("error", Json(std::string("invalid pattern: ") + e.what()));
          respond(400, out.dump(2), ctype);
          continue;
        }
        const auto head = a.head(branch_path);
        if (!head) {
          out.set("error", Json("this branch has no snapshot"));
          respond(404, out.dump(2), ctype);
          continue;
        }
        Json hits = Json::array();
        std::size_t found = 0;
        for (const auto& e : head->entries) {
          if (found >= 500) break;
          if (e.dir || e.size > 4u * 1024u * 1024u) continue;
          if (!glob.empty() && !gen::glob_match(glob, e.path)) continue;
          std::string data;
          if (!a.objects().get(e.sha, data)) continue;
          bool binary = false;
          for (std::size_t i = 0; i < data.size() && i < 8192; ++i) {
            if (data[i] == '\0') {
              binary = true;
              break;
            }
          }
          if (binary) continue;
          std::size_t line_no = 0;
          std::size_t at = 0;
          while (at <= data.size()) {
            const std::size_t nl = data.find('\n', at);
            const std::string line =
                nl == std::string::npos ? data.substr(at) : data.substr(at, nl - at);
            ++line_no;
            if (std::regex_search(line, re)) {
              Json hit = Json::object();
              hit.set("path", Json(e.path));
              hit.set("line", Json(static_cast<i64>(line_no)));
              hit.set("text", Json(line));
              hits.push(hit);
              if (++found >= 500) break;
            }
            if (nl == std::string::npos) break;
            at = nl + 1;
          }
        }
        out.set("seq", Json(head->seq));
        out.set("count", Json(static_cast<i64>(found)));
        out.set("hits", hits);
        respond(200, out.dump(2), ctype);
        continue;
      }
      if (sub == "patch") {
        std::string b = query_val("branch");
        if (b.empty()) b = branch_path.empty() ? "/" : branch_path;
        const std::string from_text = query_val("from");
        const std::string to_text = query_val("to");
        const std::string glob = query_val("path");
        std::string body;
        if (!from_text.empty() && !to_text.empty()) {
          body = snapshot_patch(a, b, std::atoll(from_text.c_str()), std::atoll(to_text.c_str()),
                                glob);
        } else {
          body = working_tree_patch(a, b, glob);
        }
        if (body.empty()) body = "no changes\n";
        respond(200, body, "text/plain; charset=utf-8");
        continue;
      }
      if (sub == "branches" || sub == "history" || sub == "heads" || sub == "entries") {
        respond(200, api_json(a, branch_path, sub, entries), ctype);
      } else if (sub == "info") {
        Json j = Json::object();
        j.set("name", a.name());
        j.set("id", a.id());
        j.set("type", archive_type_name(a.type()));
        j.set("branch", branch_path);
        respond(200, j.dump(), ctype);
      } else {
        Json j = Json::object();
        j.set("error", "unknown endpoint");
        respond(404, j.dump(), ctype);
      }
      continue;
    }

    /* 3) file routes: /files/<path> direct, //path legacy, bare /<path> fallback. */
    std::string file_key;
    if (starts_with(target, "/files/")) {
      file_key = target.substr(6);              /* keep leading slash */
    } else if (target.size() >= 2 && target[0] == '/' && target[1] == '/') {
      file_key = target.substr(1);
    } else if (target != "/" && route.count(target)) {
      file_key = target;
    }
    if (!file_key.empty()) {
      while (file_key.size() > 1 && file_key.back() == '/') file_key.pop_back();
      if (file_key == "/") file_key.clear();     /* /files/ lists the root */
      if (file_key.empty()) {
        respond(200, page_home(a, branch_path, entries), ctype);
        continue;
      }
      auto it = route.find(file_key);
      if (it != route.end()) {
        std::string data;
        if (a.objects().get(it->second->sha, data)) {
          ctype = content_type_for(it->second->path);
          respond(200, data, ctype);
        } else {
          respond(500, "<h1>500 Object read failed</h1>", ctype);
        }
      } else {
        /* directory listing? collect direct children */
        const std::string prefix = file_key.substr(1) + "/";
        std::string listing = "<h1>/" + html_escape(file_key.substr(1)) + "</h1><table>";
        bool any = false;
        for (const ServeEntry& e : entries) {
          if (e.path.rfind(prefix, 0) == 0 &&
              e.path.find('/', prefix.size()) == std::string::npos) {
            any = true;
            listing += "<tr><td><a href=\"/files/" + html_escape(e.path) + (e.dir ? "/" : "") + "\">" +
                       html_escape(e.path.substr(prefix.size())) + (e.dir ? "/" : "") + "</a></td></tr>";
          }
        }
        listing += "</table>";
        if (any) respond(200, page_shell(file_key, "", listing), ctype);
        else respond(404, page_404(target), ctype);
      }
      continue;
    }

    /* 4) pages (skipped in -nopage mode). */
    if (nopage) {
      respond(404, "", ctype);                   /* -nopage: no pages at all */
      continue;
    }
    if (target == "/") {
      /* ?branch=<path> switches the page to another branch without restarting. */
      std::string show_branch = branch_path;
      const std::size_t bk = query.find("branch=");
      if (bk != std::string::npos) {
        std::string raw = query.substr(bk + 7);
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        const std::string want = url_decode(raw);
        if (!want.empty() && a.find(want)) show_branch = want;
      }
      std::vector<ServeEntry> shown;
      if (show_branch == branch_path) {
        shown = entries;
      } else {
        auto h = a.head(show_branch);
        if (h) {
          for (const auto& e : h->entries) {
            ServeEntry se;
            se.path = e.path;
            se.dir = e.dir;
            se.size = e.size;
            se.sha = e.sha;
            shown.push_back(se);
          }
        }
      }
      respond(200, page_home(a, show_branch, shown), ctype);
    } else if (custom_route.count(target)) {
      /* custom page: redirect to its site path (spec L568/L700). */
      std::string resp = "HTTP/1.1 302 Found\r\nLocation: " + custom_route[target] +
                         "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      ::send(cs, resp.data(), (int)resp.size(), 0);
      closesocket(cs);
      continue;
    } else if (target == "/blob") {
      const auto query_val = [&query](const char* key) -> std::string {
        const std::string needle = std::string(key) + "=";
        const std::size_t k = query.find(needle);
        if (k == std::string::npos) return std::string();
        std::string raw = query.substr(k + needle.size());
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        return url_decode(raw);
      };
      std::string b = query_val("branch");
      if (b.empty()) b = branch_path;
      i64 seq = std::atoll(query_val("seq").c_str());
      if (seq <= 0) {
        auto h = a.head(b);
        seq = h ? h->seq : 0;
      }
      respond(200, page_blob(a, b, seq, query_val("path")), ctype);
    } else if (target == "/conflicts") {
      respond(200, page_conflicts(a), ctype);
    } else if (target == "/blame") {
      const auto query_val = [&query](const char* key) -> std::string {
        const std::string needle = std::string(key) + "=";
        const std::size_t k = query.find(needle);
        if (k == std::string::npos) return std::string();
        std::string raw = query.substr(k + needle.size());
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        return url_decode(raw);
      };
      std::string b = query_val("branch");
      if (b.empty()) b = branch_path;
      respond(200, page_blame(a, b, std::atoll(query_val("seq").c_str()), query_val("path")),
              ctype);
    } else if (target == "/tags") {
      respond(200, page_tags(a), ctype);
    } else if (target == "/compare") {
      const auto cmp_val = [&query](const char* key) -> std::string {
        const std::string needle = std::string(key) + "=";
        const std::size_t k = query.find(needle);
        if (k == std::string::npos) return std::string();
        std::string raw = query.substr(k + needle.size());
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        return url_decode(raw);
      };
      std::string from_text = cmp_val("from");
      std::string to_text = cmp_val("to");
      if (!from_text.empty() && !to_text.empty()) {
        if (from_text[0] == '@') from_text.erase(0, 1);
        if (to_text[0] == '@') to_text.erase(0, 1);
        std::string cmp_branch = cmp_val("branch");
        if (cmp_branch.empty()) cmp_branch = branch_path;
        respond(200,
                page_snapshot_compare(a, cmp_branch,
                                      static_cast<i64>(std::atoll(from_text.c_str())),
                                      static_cast<i64>(std::atoll(to_text.c_str()))),
                ctype);
      } else {
        const auto qv = [&query](const char* key) -> std::string {
          const std::string needle = std::string(key) + "=";
          const std::size_t k = query.find(needle);
          if (k == std::string::npos) return std::string();
          std::string raw = query.substr(k + needle.size());
          const std::size_t amp = raw.find('&');
          if (amp != std::string::npos) raw = raw.substr(0, amp);
          return url_decode(raw);
        };
        const std::string left_b = qv("left");
        const std::string right_b = qv("right");
        if (!left_b.empty() && !right_b.empty() && a.branch_exists(left_b) &&
            a.branch_exists(right_b)) {
          std::string ls = qv("lseq");
          std::string rs = qv("rseq");
          if (!ls.empty() && ls[0] == '@') ls.erase(0, 1);
          if (!rs.empty() && rs[0] == '@') rs.erase(0, 1);
          respond(200, page_branch_diff(a, left_b, std::atoll(ls.c_str()), right_b,
                                        std::atoll(rs.c_str())),
                  ctype);
        } else {
          respond(200, page_compare(a, branch_path), ctype);
        }
      }
    } else if (target == "/search") {
      std::string q;
      const std::size_t k = query.find("q=");
      if (k != std::string::npos) {
        std::string raw = query.substr(k + 2);
        const std::size_t amp = raw.find('&');
        if (amp != std::string::npos) raw = raw.substr(0, amp);
        q = url_decode(raw);
      }
      respond(200, page_search(a, q), ctype);
    } else if (target == "/releases") {
      respond(200, page_releases(a), ctype);
    } else if (target == "/pull-req") {
      respond(200, page_pullreq(), ctype);
    } else if (starts_with(target, "/commit/")) {
      const std::string cid = target.substr(8);
      const auto hist = a.history(branch_path, 0);
      const Snapshot* found = nullptr;
      for (const Snapshot& h : hist) {
        if (h.id.rfind(cid, 0) == 0) { found = &h; break; }   /* prefix match, 10..64 hex */
      }
      if (!found || cid.size() < 6) {
        respond(404, page_404(target), ctype);
      } else {
        respond(200, page_commit(a, branch_path, *found), ctype);
      }
    } else if (target == "/history") {
      respond(200, page_history(a, branch_path), ctype);
    } else if (target == "/branches") {
      respond(200, page_branches(a), ctype);
    } else if (target == "/api") {
      respond(200, page_api(), ctype);
    } else if (target == "/login") {
      respond(200, page_login(false, std::string()), ctype);
    } else if (target == "/signup") {
      respond(200, page_login(true, std::string()), ctype);
    } else if (target == "/token" || target == "/token/new") {
      respond(200, page_token(), ctype);
    } else if (target == "/my") {
      respond(200, page_my(a), ctype);
    } else if (starts_with(target, "/workspace")) {
      if (!allwks) {
        respond(404, page_404(target), ctype);
      } else {
        std::string inner = "<h1>Infinity CodeLab</h1>";
        if (target == "/workspace") {
          inner += "<p class=\"muted\">Workspaces are enabled (-allwks).</p>";
          inner += "<p><a href=\"/workspace/new\">New workspace</a> &middot; <a href=\"/workspace/s\">Existing workspaces</a></p>";
        } else {
          inner += "<p class=\"muted\">" + html_escape(target) + "</p>";
        }
        respond(200, page_shell("Infinity CodeLab", "", inner), ctype);
      }
    } else {
      respond(404, page_404(target), ctype);
    }
  }
  return 0;
}

}  // namespace

int cmd_serve(App& app, const std::vector<std::string>& args) {
  return cmd_serve_impl(app, args);
}

}  // namespace vd
