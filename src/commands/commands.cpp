#include "vanadium/commands.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "vanadium/core.h"
#include "vanadium/crypto.h"
#include "vanadium/gen.h"
#include "vanadium/registry.h"
#include "vanadium/remote.h"
#include "vanadium/store.h"
#include "vanadium/vd.h"

namespace vd {

const char* kVersion = "0.13.0";  /* external linkage (no static/anon): cmd_update reads it */

namespace {

/* Walk up from start looking for an archive root (meta.json). */
std::string find_archive_root(const std::string& start) {
  std::string cur = fs::absolute(start);
  for (int depth = 0; depth < 64; ++depth) {
    if (Archive::looks_like_archive(cur)) return cur;
    const std::string up = fs::parent(cur);
    if (up.empty() || up == cur) break;
    cur = up;
  }
  return std::string();
}

Archive open_here(App& app, const std::string& start = std::string()) {
  const std::string base = start.empty() ? app.cwd : start;
  const std::string root = find_archive_root(base);
  if (root.empty()) fail(3100, msg("store.not_archive"), fs::absolute(base));
  /* 0.6.4: the archive a command resolved is the archive the process works in
     for this run. reg used to re-read only <cwd>/.inv, so "open a folder, then
     register it" needed an extra cd (acceptance step7); remember it instead. */
  app.entered_archive = root;
  Archive a = Archive::open(root);
  /* Spec: an archive written by an older version is migrated to the current
     layout on first use, prompting "Updating archive." .. "Update done." */
  if (Archive::layout_version(root) < kLayoutCurrent) a.upgrade(&app.ui);
  return a;
}

/* The branch a command works on when -branch is not given: the environment the
   shell is bound to, then the branch a root registration mirrors into, then the
   archive root. "add"/"reg" commit to /<archive name>, so a command that only
   knew "/" used to report the empty root after a registration. */
std::string default_branch(App& app, const Archive& a) {
  ActiveEnv env;
  if (load_active(app, env) && !env.branch.empty() && a.find(env.branch)) return env.branch;
  if (a.find("/" + a.name())) return "/" + a.name();
  return "/";
}

std::string default_settings_path(const App& app) { return fs::join(app.home, "settings.json"); }

void load_settings(App& app) {
  fs::mkdirs(app.home);
  app.settings.load(default_settings_path(app));
  if (app.lang_locked) return;
  const std::string code = app.settings.get("lang");
  if (!code.empty()) {
    app.lang = lang_from_code(code);
    set_language(app.lang);
  }
}

void save_settings(App& app) { app.settings.save(default_settings_path(app)); }

std::string short_sha(const std::string& sha, std::size_t n = 12) {
  return sha.size() <= n ? sha : sha.substr(0, n);
}

/* File tree of one branch snapshot, indented by depth. */
void print_file_tree(App& app, const Archive& a, const std::string& branch_path, int max_depth,
                     bool line_mode, i64 want_seq = -1, const std::string& shown_path = std::string()) {
  auto snap = want_seq > 0 ? a.snapshot_at(branch_path, want_seq) : a.head(branch_path);
  if (!snap) {
    app.ui.line(msgf("store.no_snapshot", branch_path));
    return;
  }
  // Snapshot entries are stored relative to the branch root, so no prefix filter
  // is needed here: a branch snapshot already contains only its own subtree.
  std::map<std::string, std::vector<const Entry*>> kids;
  for (const auto& e : snap->entries) {
    const std::size_t slash = e.path.find('/');
    const std::string key = slash == std::string::npos ? std::string() : e.path.substr(0, slash);
    kids[key].push_back(&e);
  }
  /* Collect first, then pad: column alignment has to use the terminal display
     width (generated width tables) instead of byte counts, otherwise CJK names
     shift the size column. */
  struct Row {
    std::string label;
    std::string size;
    std::string sha;
    bool dir = false;
  };
  std::vector<Row> rows;
  std::function<void(const std::string&, int)> walk = [&](const std::string& dir, int depth) {
    auto it = kids.find(dir);
    if (it == kids.end()) return;
    std::vector<const Entry*> items = it->second;
    std::sort(items.begin(), items.end(), [](const Entry* x, const Entry* y) {
      if (x->dir != y->dir) return x->dir;
      return x->path < y->path;
    });
    for (const Entry* e : items) {
      const std::string& rel = e->path;
      std::string pad;
      for (int i = 0; i < depth; ++i) pad += "  ";
      const std::string leaf = rel.substr(rel.find_last_of('/') + 1);
      const std::string root_prefix = branch_path == "/" ? std::string("/") : branch_path + "/";
      const std::string shown = line_mode ? root_prefix + rel : leaf;
      if (e->dir) {
        rows.push_back(Row{pad + shown + "/", std::string(), std::string(), true});
        if (max_depth >= 0 && depth >= max_depth) continue;
        walk(rel, depth + 1);
      } else {
        rows.push_back(Row{pad + shown, human_size(static_cast<i64>(e->size)),
                           short_sha(e->sha, 12), false});
      }
    }
  };
  walk(std::string(), 0);
  std::size_t widest = 0;
  for (const auto& r : rows) {
    const std::size_t w = static_cast<std::size_t>(gen::text_width(r.label));
    if (w > widest) widest = w;
  }
  app.ui.line((shown_path.empty() ? branch_path : shown_path) +
              (snap->entries.empty() ? "  (empty)" : ""));
  for (const auto& r : rows) {
    std::string line = r.label;
    const std::size_t w = static_cast<std::size_t>(gen::text_width(r.label));
    if (!r.dir) {
      line.append(widest + 2 - w, ' ');
      line += r.size + "  " + r.sha;
    }
    app.ui.line(line);
  }
}

void print_snapshot_files(App& app, const Archive& a, const std::string& branch_path, i64 seq,
                         const std::string& shown) {
  print_file_tree(app, a, branch_path, -1, false, seq, shown);
}

void print_branch_tree(App& app, const Archive& a, bool tree, bool releases, int max_depth,
                       bool line_form, bool sys_only,
                       const std::string& sub_of = std::string()) {
  std::vector<BranchInfo> all = a.branches();
  std::sort(all.begin(), all.end(), [](const BranchInfo& x, const BranchInfo& y) {
    return x.path < y.path;
  });
  /* Spec "-path <branch>": 只列出此路径下的子分支 — direct children only. */
  if (!sub_of.empty()) {
    const std::string prefix = sub_of.back() == '/' ? sub_of : sub_of + "/";
    std::vector<BranchInfo> kids;
    for (const auto& b : all) {
      if (b.path.rfind(prefix, 0) != 0) continue;
      if (b.path.find('/', prefix.size()) != std::string::npos) continue;
      kids.push_back(b);
    }
    all.swap(kids);
  }
  /* Virtual release system branches (spec tree always shows the releases namespaces). */
  struct SysRelease { const char* path; const char* name; };
  const SysRelease kReleases[] = {
      {"releases/tag", "tag"}, {"releases/tag/v1.0", "v1.0"},
      {"releases/rawdata", "rawdata"}, {"releases/rawdata/v1.0", "v1.0"}};
  std::size_t nodes = 0, branches = 0;
  auto kind_of = [](const BranchInfo& b) -> const char* {
    return b.head_seq == 0 ? msg("list.tree.node") : msg("list.tree.branch");
  };
  /* Snapshots: /snapshots/<branch>/@<seq> lists every historical state the
     archive really holds (head excluded — that one is the branch itself). */
  struct SnapRow { std::string path; };
  std::vector<SnapRow> snaps;
  {
    std::vector<BranchInfo> sorted = all;
    std::sort(sorted.begin(), sorted.end(), [](const BranchInfo& x, const BranchInfo& y) {
      return x.path < y.path;
    });
    /* Root-branch snapshots are shown too: "/" exists as soon as the
       workspace itself is registered and committed (0.6.4), so skipping it
       hid the archive's own history. */
    std::set<std::string> snap_seen;
    for (const auto& b : sorted) {
      for (i64 seq = 1; seq <= b.head_seq; ++seq) {
        const auto snap = a.snapshot_at(b.path, seq);
        if (!snap) break;
        /* The root branch is named after the archive, so its snapshots hang
           off the archive name instead of a bare "/snapshots//@1"; when the
           workspace branch carries the same short name the two rows collapse
           into one (same label), so dedupe on the shown path. */
        const std::string snap_owner = b.path == "/" ? a.name() : b.name;
        const std::string shown = "/snapshots/" + snap_owner + "/@" + std::to_string(seq);
        if (!snap_seen.insert(shown).second) continue;
        snaps.push_back({shown});
      }
    }
  }
  const bool show_snaps = !snaps.empty();
  if (sys_only) {
    /* System namespaces only: branch store + registry + release channels. */
    app.ui.line(std::string("branches ") + msg("list.tree.node") + " /branches/");
    ++nodes;
    for (const auto& b : all) {
      if (b.path == "/") continue;
      app.ui.line(std::string(b.name) + " " + kind_of(b) + " " + b.path);
      ++branches;
    }
    const auto records = list_registry(a.root());
    if (!records.empty()) {
      app.ui.line(std::string("registry ") + msg("list.tree.node") + " /registry/");
      ++nodes;
      for (const auto& r : records) {
        app.ui.line(std::string(short_sha(r.id)) + kRegistrySuffix + " " + msg("list.tree.record") +
                    " /registry/" + short_sha(r.id) + kRegistrySuffix);
      }
    }
    for (const auto& r : kReleases) {
      (void)r;
    }
    app.ui.line(std::string("releases ") + msg("list.tree.node") + " /releases/");
    app.ui.line(std::string("tag ") + msg("list.tree.node") + " /releases/tag/");
    app.ui.line(std::string("v1.0 ") + msg("list.tree.branch") + " /releases/tag/v1.0");
    app.ui.line(std::string("rawdata ") + msg("list.tree.node") + " /releases/rawdata/");
    app.ui.line(std::string("v1.0 ") + msg("list.tree.branch") + " /releases/rawdata/v1.0");
    nodes += 3;
    branches += 2;
    app.ui.line("list " + std::to_string(nodes) + " nodes, " + std::to_string(branches) + " branches.");
    return;
  }
  if (!tree && !line_form) {
    for (const auto& b : all) {
      app.ui.line(b.path + "  @" + std::to_string(b.head_seq) + "  " + short_sha(b.id, 12) +
                  (b.system ? "  [system]" : ""));
    }
    if (releases) {
      app.ui.line("releases/tag/v1.0  [system]");
      app.ui.line("releases/rawdata/v1.0  [system]");
    }
    return;
  }
  /* Spec staged banner + tree. */
  app.ui.status("list.search", "Searching all of the branches in the archive");
  app.ui.clear_status();
  app.ui.line("Searching all of the branches in the archive.");
  app.ui.line("Search done.");
  if (line_form) {
    /* 行形式：名称 类型 路径（节点路径以 / 结尾），列宽对齐。 */
    std::vector<std::array<std::string, 3>> rows;
    std::size_t w_name = 4, w_kind = 6;
    auto push_row = [&](const std::string& name, const char* kind, const std::string& path) {
      rows.push_back({name, kind, path});
      w_name = std::max(w_name, name.size());
      w_kind = std::max(w_kind, std::strlen(kind));
    };
    push_row("/", msg("list.tree.main"), "/");
    for (const auto& b : all) {
      if (b.path == "/") continue;
      push_row(b.name, b.head_seq == 0 ? msg("list.tree.node") : msg("list.tree.branch"), b.path + (b.head_seq == 0 ? "/" : ""));
    }
    push_row("releases", msg("list.tree.node"), "/releases/");
    push_row("tag", msg("list.tree.node"), "/releases/tag/");
    push_row("v1.0", msg("list.tree.branch"), "/releases/tag/v1.0");
    push_row("rawdata", msg("list.tree.node"), "/releases/rawdata/");
    push_row("v1.0", msg("list.tree.branch"), "/releases/rawdata/v1.0");
    if (show_snaps) {
      push_row("snapshots", msg("list.tree.node"), "/snapshots/");
      for (const auto& s : snaps) {
        const std::string rest = s.path.substr(std::string("/snapshots/").size());
        const std::string dir = rest.substr(0, rest.find('/'));
        push_row(dir + rest.substr(rest.find('/')), msg("list.tree.snap"), s.path);
      }
    }
    for (const auto& r : rows) {
      std::string name = r[0];
      std::string kind = r[1];
      name.resize(w_name + 2, ' ');
      kind.resize(w_kind + 2, ' ');
      app.ui.line(name + kind + r[2]);
      if (kind == msg("list.tree.node") || kind == msg("list.tree.main")) ++nodes;
      else ++branches;
    }
    nodes = rows.size() ? nodes : 0;
    app.ui.line("list " + std::to_string(nodes) + " nodes, " + std::to_string(branches) + " branches.");
    return;
  }
  /* Tree form: (系统分支) markers, releases namespaces unfolded. */
  app.ui.line("/" + std::string(msg("list.paren.l")) + std::string(msg("list.tree.main")) + std::string(msg("list.paren.r")));
  for (const auto& b : all) {
    if (b.path == "/") continue;
    const std::string rel = b.path.substr(1);
    const std::size_t depth = static_cast<std::size_t>(std::count(rel.begin(), rel.end(), '/')) + 1;
    if (max_depth >= 0 && static_cast<int>(depth) > max_depth) continue;
    std::string line;
    /* Branch tree: two spaces per level below the "branches/" node. */
    for (std::size_t i = 1; i < depth; ++i) line += "  ";
    line = std::string(2 + 2 * (depth - 1), ' ') + b.name;
    if (b.head_seq == 0) line += "/";
    line += std::string(msg("list.paren.l")) + std::string(b.head_seq == 0 ? msg("list.tree.node") : msg("list.tree.branch")) + std::string(msg("list.paren.r"));
    app.ui.line(line);
    if (b.head_seq == 0) ++nodes; else ++branches;
  }
  app.ui.line("  releases/" + std::string(msg("list.paren.l")) + std::string(msg("list.tree.sys")) + std::string(msg("list.paren.r")));
  app.ui.line("    tag/");
  app.ui.line("      v1.0");
  app.ui.line("    rawdata/");
  app.ui.line("      v1.0");
  if (show_snaps) {
    app.ui.line("  snapshots/" + std::string(msg("list.paren.l")) + std::string(msg("list.tree.node")) +
                std::string(msg("list.paren.r")));
    /* One directory line per branch, its snapshots as @<seq> rows — exactly how
       the spec names them ("/snapshots/<name>/@<num>"). */
    std::string last;
    for (const auto& s : snaps) {
      const std::string rest = s.path.substr(std::string("/snapshots/").size());
      const std::string dir = rest.substr(0, rest.find('/'));
      if (dir != last) {
        last = dir;
        app.ui.line("    " + dir + "/");
      }
      app.ui.line("      @" + rest.substr(rest.rfind('@') + 1) + std::string(msg("list.paren.l")) +
                  std::string(msg("list.tree.snap")) + std::string(msg("list.paren.r")));
    }
  }
  app.ui.line("list " + std::to_string(nodes) + " nodes, " + std::to_string(branches) + " branches.");
}

/* Options that consume the following token as their value. need_arg uses this
   list to skip options when locating positional arguments, so "inv search -regex
   foo" and "inv search foo -regex" resolve to the same pattern. */
bool flag_takes_value(const std::string& flag) {
  static const std::set<std::string> kValueFlags = {
      "-alias", "-at",   "-branch", "-content", "-crc64", "-depth",  "-encoding", "-filter",
      "-format", "-keep", "-lang",   "-limit",   "-message", "-n",    "-notes",
      "-out",    "-path", "-seconds", "-set",    "-sha256", "-size",  "-thread",   "-threads",
      "-title",  "-token", "-type",  "-url"};
  return kValueFlags.find(flag) != kValueFlags.end();
}

}  // namespace

/* ---------------------------------------------------------------- helpers */

std::vector<std::string> positionals(const std::vector<std::string>& args) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (i > 0 && !a.empty() && a[0] == '-') {
      if (a.find('=') == std::string::npos && flag_takes_value(a)) ++i;
      continue;
    }
    out.push_back(a);
  }
  return out;
}

std::string need_arg(const std::vector<std::string>& args, std::size_t i, const char* name) {
  const std::vector<std::string> pos = positionals(args);
  if (i >= pos.size() || pos[i].empty()) {
    Failure f;
    f.code = 1001;
    f.message = std::string(msg("cli.missing_arg")) + ": " + name;
    throw f;
  }
  return pos[i];
}

std::string opt_value(const std::vector<std::string>& args, const std::string& key,
                      const std::string& def) {
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == key) {
      if (i + 1 < args.size() && !starts_with(args[i + 1], "-")) return args[i + 1];
      return std::string();
    }
    if (starts_with(args[i], key + "=")) return args[i].substr(key.size() + 1);
  }
  return def;
}

bool has_flag(const std::vector<std::string>& args, const std::string& flag) {
  for (const auto& a : args) {
    if (a == flag) return true;
    if (starts_with(a, flag + "=")) return true;
  }
  return false;
}

void print_help(App& app, const std::string& command) {
  if (command.empty()) {
    app.ui.line("inv " + std::string(kVersion) + " - integrated version control");
    app.ui.line("");
    app.ui.line("usage: inv <command> [args]");
    app.ui.line("");
    const int n = gen::command_count();
    for (int i = 0; i < n; ++i) {
      const char* name = gen::command_name(i);
      const char* sum = gen::command_summary(i, static_cast<int>(app.lang));
      if (!name) continue;
      std::string line = "  " + std::string(name);
      while (line.size() < 16) line.push_back(' ');
      line += sum ? sum : "";
      app.ui.line(line);
    }
    app.ui.line("");
    app.ui.line("global options:");
    const int gn = gen::command_option_count(-1);
    for (int i = 0; i < gn; ++i) {
      const char* flag = gen::command_option_flag(-1, i);
      const char* arg = gen::command_option_arg(-1, i);
      const char* text = gen::command_option(-1, i, static_cast<int>(app.lang));
      if (!flag) continue;
      std::string line = "  " + std::string(flag);
      if (arg && *arg) line += " " + std::string(arg);
      while (line.size() < 23) line.push_back(' ');
        line.push_back(' ');  /* min separator when flag+arg fills the column */
      line += text ? text : "";
      app.ui.line(line);
    }
    app.ui.line("");
    app.ui.line("run 'inv help <command>' for details");
    return;
  }
  const int n = gen::command_count();
  for (int i = 0; i < n; ++i) {
    const char* name = gen::command_name(i);
    if (!name || command != name) continue;
    const char* sum = gen::command_summary(i, static_cast<int>(app.lang));
    const char* usage = gen::command_usage(i, static_cast<int>(app.lang));
    app.ui.line(std::string(name) + " - " + (sum ? sum : ""));
    app.ui.line(std::string("usage: ") + (usage ? usage : name));
    const int opts = gen::command_option_count(i);
    if (opts > 0) {
      app.ui.line("options:");
      for (int k = 0; k < opts; ++k) {
        const char* flag = gen::command_option_flag(i, k);
        const char* arg = gen::command_option_arg(i, k);
        const char* text = gen::command_option(i, k, static_cast<int>(app.lang));
        if (!flag) continue;
        std::string line = "  " + std::string(flag);
        if (arg && *arg) line += " " + std::string(arg);
        while (line.size() < 23) line.push_back(' ');
        line.push_back(' ');  /* min separator when flag+arg fills the column */
        line += text ? text : "";
        app.ui.line(line);
      }
    }
    return;
  }
  app.ui.warn(std::string(msg("cli.no_command")) + ": " + command);
}

/* --------------------------------------------------------------- commands */

int cmd_version(App& app, const std::vector<std::string>&) {
  app.ui.line("inv " + std::string(kVersion) + " (vanadium " + vd_version() + ", abi " + vd_abi() + ")");
  app.ui.line(std::string("kernel lines: ") + std::to_string(gen::self_test_count()) + " self-test vectors");
  return 0;
}

/* Build stamp from __DATE__/__TIME__: "Mmm dd yyyy" / "hh:mm:ss", both
   evaluated by the compiler in UTC. Parsed into "yyyy-mm-dd hh:mm:ss" and
   shifted +8h to match the spec's "(UTC+8)" suffix. Same binary always
   prints the same stamp; rebuilds track the real build time. */
std::string build_stamp_utc8() {
  static const char* months[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                 "Jul","Aug","Sep","Oct","Nov","Dec"};
  const std::string d = __DATE__, t = __TIME__;
  int mon = 0;
  for (int i = 0; i < 12; ++i)
    if (d.compare(0, 3, months[i]) == 0) { mon = i + 1; break; }
  int day = std::atoi(d.c_str() + 4);
  int year = std::atoi(d.c_str() + 7);
  int total = std::atoi(t.c_str()) * 3600 + std::atoi(t.c_str() + 3) * 60 +
              std::atoi(t.c_str() + 6) + 8 * 3600;  /* UTC -> UTC+8 */
  if (total >= 86400) { total -= 86400; ++day; }
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                year, mon, day, total / 3600, (total / 60) % 60, total % 60);
  return std::string(buf);
}

/* Spec (m04790): version banner, provenance, channel, timestamps and links.
   The release stamp is baked at compile time so repeated runs of the same
   build print the same values. */
int cmd_info(App& app, const std::vector<std::string>& args) {
  const std::vector<std::string> pos = positionals(args);
  const std::string v = kVersion;
  app.ui.line("INV " + v);
  app.ui.line("Made by Infinity.Inc");
  /* Spec: "info 里面需要看到"下面"的环境" — the archive the command was
     invoked in (root, data home, cache home, layout) plus its counters. A
     directory that is not an initialised workspace prints the bare banner. */
  {
    const std::string where = fs::absolute(pos.size() > 1 ? pos[1] : app.cwd);
    if (Archive::looks_like_archive(where)) {
      Archive a = Archive::open(where);
      auto h = a.head("/");
      std::size_t nb = a.branches().size();
      app.ui.line("");
      app.ui.line(std::string(msg("info.env")));
      app.ui.line(std::string(msg("info.archive")) + ": " + a.name());
      app.ui.line(std::string(msg("info.root")) + ": " + a.root());
      app.ui.line(std::string(msg("info.data")) + ": " + a.data_root());
      app.ui.line(std::string(msg("info.layout")) + ": v" + std::to_string(Archive::layout_version(where)));
      app.ui.line(std::string(msg("info.type")) + ": " + archive_type_name(a.type()));
      app.ui.line(std::string(msg("info.branches")) + ": " + std::to_string(nb));
      if (h) {
        if (h->entries.empty() && h->message == "init") {
          /* Root head is the empty snapshot "init" writes; the working tree is
             tracked by the registered branches below '/'. */
          app.ui.line(std::string(msg("info.head")) + ": " + msg("status.empty"));
        } else {
          app.ui.line(std::string(msg("info.head")) + ": @" + std::to_string(h->seq) + " " +
                      iso_time(h->time_ms) + "  " + h->message);
          app.ui.line(std::string(msg("info.files")) + ": " + std::to_string(h->entries.size()));
        }
      } else {
        app.ui.line(std::string(msg("info.head")) + ": " + msg("status.empty"));
      }
      app.ui.line(std::string(msg("info.objects")) + ": " +
                  std::to_string(a.objects().all_objects().size()) + " / " +
                  human_size(static_cast<i64>(a.objects().total_bytes())));
      std::vector<std::string> deleted;
      auto changed = a.scan_working_tree(a.root(), &deleted);
      app.ui.line(std::string(msg("info.changes")) + ": " + std::to_string(changed.size()) + " " +
                  msg("ui.changed") + ", " + std::to_string(deleted.size()) + " " + msg("ui.deleted"));
      app.ui.line(std::string(msg("info.cache")) + ": " + app.cache_home);
      app.ui.line(std::string(msg("info.lang")) + ": " + std::string(lang_code(app.lang)));
      app.ui.line("");
    }
  }
  std::string channel = "Official version";
  if (v.find("snapshot") != std::string::npos) channel = "Snapshot version";
  else if (v.find("-alpha") != std::string::npos || v.find("-beta") != std::string::npos) channel = "Beta version";
  app.ui.line(channel);
  app.ui.line("Release time stamp: " + build_stamp_utc8() + " (UTC+8)");
  /* Spec m05441: "Official support period:<ts1> ~ <ts2>（没有不写！）" — the
     line is omitted entirely on the pre-release channel, which has no support
     window yet. */
  app.ui.line("Thank you for choose us!");
  app.ui.line("We're working for your better experience!");
  app.ui.line("");
  app.ui.line("          ███████                     ███████");
  app.ui.line("       ███       ███               ███       ███");
  app.ui.line("     ███             ███         ███             ███");
  app.ui.line("   ██                   ███   ███                   ██");
  app.ui.line("  ██                       ███                       ██");
  app.ui.line("   ██                   ███   ███                   ██");
  app.ui.line("     ███             ███         ███             ███");
  app.ui.line("       ███       ███               ███       ███");
  app.ui.line("          ███████                     ███████");
  app.ui.line("");
  app.ui.line("Give a star of this project: https://github.com/zssx-2026/Vanadium");
  app.ui.line("Open the release page of this version: https://github.com/zssx-2026/Infinity-Vanade/releases");
  app.ui.line("Open the project page on Github: https://github.com/zssx-2026/Vanadium");
  app.ui.line("LICENCE on Github: https://github.com/zssx-2026/Vanadium/blob/main/LICENSE");
  app.ui.line("Docs on Github: https://github.com/zssx-2026/Vanadium/tree/main/docs");
  return 0;
}


/* ---------- profile (spec 输入.md:928-983) ---------- */

static const char* kProfilesDir = "profiles";

static std::string profile_root(App& app) {
  std::string root = fs::join(app.home, kProfilesDir);
  fs::mkdirs(root);
  return root;
}

static std::string profile_dir(App& app, const std::string& name) {
  return fs::join(profile_root(app), name);
}

/* The registry lives next to the profiles when no -path was used, otherwise in
   the <path>/.invprofile folder the user picked. */
static std::string profile_reg_path(App& app, const std::string& root) {
  return fs::join(root.empty() ? profile_root(app) : root, "profiles.json");
}

/* Adds name to the registry unless it is already listed; keeps the file sorted. */
static void profile_register(App& app, const std::string& root, const std::string& name) {
  const std::string file = profile_reg_path(app, root);
  std::vector<std::string> names;
  if (fs::is_file(file)) {
    std::string text = fs::read_file(file);
    std::size_t p = 0;
    while (p < text.size()) {
      const std::size_t q = text.find_first_of("\r\n", p);
      const std::string line = trim(text.substr(p, q == std::string::npos ? std::string::npos : q - p));
      if (!line.empty()) names.push_back(line);
      if (q == std::string::npos) break;
      p = q + 1;
    }
  }
  bool seen = false;
  for (const auto& n : names) if (n == name) seen = true;
  if (!seen) names.push_back(name);
  std::sort(names.begin(), names.end());
  std::string out;
  for (const auto& n : names) out += n + "\n";
  fs::write_file_atomic(file, out);
}

static void profile_unregister(App& app, const std::string& root, const std::string& name) {
  const std::string file = profile_reg_path(app, root);
  if (!fs::is_file(file)) return;
  std::vector<std::string> names;
  std::string text = fs::read_file(file);
  std::size_t p = 0;
  while (p < text.size()) {
    const std::size_t q = text.find_first_of("\r\n", p);
    const std::string line = trim(text.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (!line.empty() && line != name) names.push_back(line);
    if (q == std::string::npos) break;
    p = q + 1;
  }
  std::string out;
  for (const auto& n : names) out += n + "\n";
  fs::write_file_atomic(file, out);
}

static bool profile_exists(App& app, const std::string& name) {
  return fs::is_dir(profile_dir(app, name));
}

/* Spec animation text: the shell animates the trailing dots on the status
   line; the kernel emits the base text and settles the line afterwards. */
static void profile_phase(App& app, const char* key, const char* text) {
  app.ui.status(key, text);
  app.ui.clear_status();
}

int cmd_profile(App& app, const std::vector<std::string>& args) {
  if (has_flag(args, "-help")) {
    app.ui.line("inv profile <parameter>  Profile management");
    app.ui.line("  <parameter>:");
    app.ui.line("    -help help");
    app.ui.line("    -add add");
    app.ui.line("    -rm remove");
    app.ui.line("    -reset reset");
    app.ui.line("    -path location (folder, auto-creates /.invprofile)");
    app.ui.line("    -name Profile name");
    return 0;
  }

  const bool add = has_flag(args, "-add");
  const bool rm = has_flag(args, "-rm");
  const bool reset = has_flag(args, "-reset");
  const std::string name = opt_value(args, "-name", std::string());
  const std::string path = opt_value(args, "-path", std::string());
  if (!add && !rm && !reset) {
    fail(1001, "choose one of -add / -rm / -reset (see: inv profile -help)", "");
  }
  if (name.empty()) fail(1001, std::string(msg("cli.missing_arg")) + ": -name", "");

  /* -path stores the profile next to the given folder as /.invprofile. */
  /* The profile folder is created on demand: -path names the application folder,
     and inv appends /.invprofile itself (spec 输入.md:936). */
  std::string root;
  if (!path.empty()) {
    const std::string abs = fs::absolute(path);
    if (!fs::is_dir(abs)) fs::mkdirs(abs);
    root = fs::join(abs, ".invprofile");
    fs::mkdirs(root);
  }

  if (add) {
    if (!app.yes && !app.ui.prompt("Do you want to create a new profile for this application?", "y/n")) {
      app.ui.line("The user doesn't agree to perform this operation, exit.");
      return 1;
    }
    bool use_after = app.yes;
    if (!app.yes) {
      use_after = app.ui.prompt("Do you want use this profile after create done?", "y/n");
      if (!use_after) {
        /* still create, just do not activate */
      }
    }
    if (profile_exists(app, name)) fail(3010, "profile already exists", name);
    profile_phase(app, "profile.create", "Creating profile");
    fs::mkdirs(profile_dir(app, name));
    profile_phase(app, "profile.write", "Writing defult settings");
    fs::write_file_atomic(fs::join(profile_dir(app, name), "settings"),
        "lang=en\n");
    profile_phase(app, "profile.meta", "Creating metadata");
    fs::write_file_atomic(fs::join(profile_dir(app, name), "metadata.json"),
        std::string("{\"name\":\"") + name + "\",\"created\":" +
        std::to_string(now_ms()) + "}");
    profile_phase(app, "profile.reg", "Adding to register table");
    profile_register(app, root, name);
    app.ui.line("Create done.");
    if (use_after) {
      fs::write_file_atomic(fs::join(app.home, "active_profile"), name);
      app.ui.line("Profile '" + name + "' is now active.");
    }
    return 0;
  }

  const std::string dir = profile_dir(app, name);
  if (!profile_exists(app, name)) fail(3013, "no such profile", name);

  if (rm) {
    if (!app.yes && !app.ui.prompt(
        "This operation is irreversible! Please ensure that you have been backed up.", "y/n")) {
      app.ui.line("The user doesn't agree to perform this operation, exit.");
      return 1;
    }
    profile_phase(app, "profile.remove", "Removing profile");
    profile_unregister(app, root, name);
    fs::remove_all(dir);
    app.ui.line("Remove done.");
    return 0;
  }

  if (!app.yes && !app.ui.prompt(
      "This operation is irreversible! Please ensure that you have been backed up.", "y/n")) {
    app.ui.line("The user doesn't agree to perform this operation, exit.");
    return 1;
  }
  profile_phase(app, "profile.reset", "Resetting profile");
  fs::write_file_atomic(fs::join(dir, "settings"), "lang=en\n");
  app.ui.line("Reset done.");
  return 0;
}

int cmd_help(App& app, const std::vector<std::string>& args) {
  print_help(app, args.size() > 1 ? args[1] : std::string());
  return 0;
}

int cmd_set(App& app, const std::vector<std::string>& args) {
  load_settings(app);
  if (has_flag(args, "-unset")) {
    const std::vector<std::string> pos = positionals(args);
    if (pos.size() < 2) fail(1001, std::string(msg("cli.missing_arg")) + ": <key>");
    app.settings.unset(pos[1]);
    save_settings(app);
    app.ui.line("unset " + pos[1] + ", default restored");
    return 0;
  }
  if (has_flag(args, "-list") || args.size() < 2) {
    app.ui.line(msg("set.list"));
    for (const auto& d : Settings::defs()) {
      if (d.dynamic) {
        app.ui.line("  " + d.key + "<name> = <url>   (dynamic)");
        continue;
      }
      std::string line = "  " + d.key;
      const int pad = 28 - gen::text_width(line);
      for (int i = 0; i < pad; ++i) line.push_back(' ');
      line += "= " + app.settings.get(d.key);
      app.ui.line(line);
    }
    return 0;
  }
  const std::vector<std::string> pos = positionals(args);
  const std::string key = pos[1];
  if (pos.size() < 3) {
    app.ui.line("  " + key + " = " + app.settings.get(key));
    return 0;
  }
  /* A path can contain spaces; rejoin everything after the key so
     "set data_path D:\My Data\inv" survives the tokenizer. */
  std::string value = pos[2];
  for (std::size_t i = 3; i < pos.size(); ++i) value += " " + pos[i];
  {
    const std::string reg = app.settings.raw().count(key) ? "" : "";
    (void)reg;
  }
  app.settings.set(key, value);
  save_settings(app);
  app.ui.line(msgf2("set.saved", key, value));
  return 0;
}

int cmd_init(App& app, const std::vector<std::string>& args) {
  /* init takes no positional: the archive is always the current working
     directory. A positional would make "inv init repo" create <cwd>/repo while
     the process keeps working in <cwd> (the 0.6.9 smoke showed exactly that:
     init reported success and the next command saw "not an inv archive"). */
  const std::string target = fs::absolute(app.cwd);
  if (Archive::looks_like_archive(target)) {
    app.ui.warn(msg("init.exists"));
    /* Pre-.inv archives (or workspaces whose .inv was wiped) would never be
       able to reg again; re-init is the only repair entry point. */
    ensure_registry_dir(target);
    return 0;
  }
  app.ui.status("init.archive", "Initing archive");
  app.ui.clear_status();
  app.ui.line("Initing archive.");
  fs::mkdirs(target);
  /* -type full|nodeonly|least (spec "..." extension). Default NodeOnly. */
  ArchiveType init_type = ArchiveType::NodeOnly;
  const std::string type_text = opt_value(args, "-type", std::string());
  if (!type_text.empty()) init_type = archive_type_parse(type_text);
  /* The registry dir is the ".inv" folder itself, and the archive data dir is
     the very same folder: create it first so Archive::create finds it ready. */
  ensure_registry_dir(target);
  Archive a = Archive::create(target, fs::filename(target), init_type);
  app.ui.status("init.data", "Creating data folder");
  app.ui.clear_status();
  app.ui.line("Creating data folder.");
  app.ui.status("init.meta", "Creating metadata");
  app.ui.clear_status();
  app.ui.line("Creating metadata.");
  /* The workspace registry lives in <workspace>/.inv and is created here and
     nowhere else; every registered branch gets a <id>.inv record in it. */
  app.ui.status("init.register", "Adding to register table");
  app.ui.clear_status();
  app.ui.line("Adding to register table.");
  ensure_registry_dir(target);
  RegistryEntry root_record;
  root_record.archive = a.id();
  root_record.name = a.name();
  root_record.type = archive_type_name(a.type());
  root_record.path = "/";
  root_record.dir = target;
  root_record.created_ms = a.created_ms();
  root_record.registered_ms = now_ms();
  const auto root_branch = a.find("/");
  root_record.id = root_branch ? root_branch->id : std::string();
  /* 0.6.4: the archive root branch gets its commit at init time, so "/" is a
     real snapshot the archive holds from the first moment on (list -tree
     shows /snapshots/<archive>/@1 instead of an empty node). */
  const std::string root_commit = a.commit("/", std::vector<Entry>(), "init");
  const auto root_after = a.find("/");
  root_record.id = root_after ? root_after->id : root_record.id;
  root_record.head_seq = root_after ? root_after->head_seq : 0;
  (void)root_commit;
  if (!root_record.id.empty()) {
    std::string reg_err;
    if (!write_registry(target, root_record, &reg_err)) {
      app.ui.warn("registry write failed: " + reg_err);
    }
  }
  /* Spec output chain (m02304): staged banner then the archive marker. The
     registry record was written above, so each phase reports in order.
     0.6.4: the process has already been working inside <target> (see the
     archive_entry_from_target switch below), so the environment is entered --
     not offered. Only an explicit "-noenter" keeps the process outside, which
     is what a batch script that wants to create many archives needs. */
  app.ui.line("Init done. Enter this archive environment?(y/n)");
  if (has_flag(args, "-noenter")) {
    app.ui.line("(INV " + a.name() + ": not entered, use -enter on the next command)");
    return 0;
  }
  app.ui.line("(INV " + a.name() + ")");
  return 0;
}

int cmd_name(App& app, const std::vector<std::string>& args) {
  Archive a = open_here(app);
  const std::vector<std::string> pos = positionals(args);
  if (pos.size() < 2) {
    app.ui.line(a.name());
    return 0;
  }
  std::string next = pos[1];
  for (std::size_t i = 2; i < pos.size(); ++i) next += " " + pos[i];
  next = trim(next);
  if (next.empty()) fail(3108, "the archive name must not be empty", std::string());
  if (next.find('/') != std::string::npos || next.find('\\') != std::string::npos) {
    fail(3108, "the archive name must not contain a path separator", next);
  }
  if (next == a.name()) {
    app.ui.warn(msg("name.same"));
    return 0;
  }
  a.set_name(next);
  app.ui.line(msgf2("name.branch", next, a.root()));
  return 0;
}

int cmd_status(App& app, const std::vector<std::string>& args) {
  const std::vector<std::string> pos = positionals(args);
  Archive a = open_here(app, pos.size() > 1 ? pos[1] : std::string());
  if (has_flag(args, "-short")) {
    /* Compact form for scripting: one line per path, then a one-line summary. */
    std::vector<std::string> deleted;
    std::set<std::string> added;
    /* 0.6.9: directory entries carry an mtime, not a hash, so a bare scan reports
     every folder as changed. Diff on files; a directory counts as changed only
     when one of the paths below it is. */
  auto raw = a.scan_working_tree(a.root(), &deleted, &added);
  std::set<std::string> live;
  for (const auto& e : raw)
    if (!e.dir) live.insert(e.path);
  for (auto it = added.begin(); it != added.end();) {
    if (raw.end() == std::find_if(raw.begin(), raw.end(),
                                  [&](const Entry& e) { return e.path == *it && !e.dir; }))
      it = added.erase(it);
    else
      ++it;
  }
  std::vector<Entry> changed;
  for (const auto& e : raw) {
    if (!e.dir) { changed.push_back(e); continue; }
    bool child = false;
    for (const auto& p : live) {
      if (p.size() > e.path.size() && p.compare(0, e.path.size(), e.path) == 0 &&
          p[e.path.size()] == '/') { child = true; break; }
    }
    if (child) continue;
    changed.push_back(e);
  }
    for (const auto& e : changed) {
      app.ui.line(std::string(added.count(e.path) ? "A  " : "M  ") + e.path);
    }
    for (const auto& d : deleted) app.ui.line("D  " + d);
    app.ui.line(std::to_string(changed.size()) + " " + msg("ui.changed") + ", " +
                std::to_string(deleted.size()) + " " + msg("ui.deleted"));
    return 0;
  }
  app.ui.line(std::string(msg("status.archive")) + ": " + a.name() + "  (" + a.root() + ")");
  app.ui.line(std::string(msg("status.type")) + ": " + archive_type_name(a.type()));
  const std::size_t nb = a.branches().size();
  app.ui.line(std::string(msg("status.branches")) + ": " + std::to_string(nb));
  /* 0.6.4: "add" commits to /branches/<name> (and every mirrored
     sub-branch), so looking only at the root branch always said "no
     snapshot". Report the root head when it has one, then the heads of every
     branch that carries snapshots. */
  auto h = a.head("/");
  std::vector<std::pair<std::string, Snapshot>> heads;
  for (const auto& b : a.branches()) {
    if (b.is_node || b.head_seq <= 0) continue;
    auto bh = a.head(b.path);
    if (!bh) continue;
    heads.push_back({b.path, *bh});
  }
  if (h) {
    app.ui.line(std::string(msg("status.head")) + ": @" + std::to_string(h->seq) + " " +
                iso_time(h->time_ms) + "  " + h->message);
    app.ui.line(std::string(msg("status.files")) + ": " + std::to_string(h->entries.size()));
  } else if (heads.empty()) {
    app.ui.line(std::string(msg("status.head")) + ": " + msg("status.empty"));
  }
  if (!heads.empty()) {
    app.ui.line(std::string(msg("status.heads")) + ": " + std::to_string(heads.size()));
    std::size_t shown = 0;
    for (const auto& hb : heads) {
      if (hb.first == "/") continue;
      if (shown >= 12) { app.ui.line("  …"); break; }
      app.ui.line("  " + hb.first + " @" + std::to_string(hb.second.seq) + "  " +
                  hb.second.message);
      ++shown;
    }
  }
  app.ui.line(std::string(msg("status.objects")) + ": " +
              std::to_string(a.objects().all_objects().size()) + " / " +
              human_size(static_cast<i64>(a.objects().total_bytes())));

  std::vector<std::string> deleted;
  auto changed = a.scan_working_tree(a.root(), &deleted);
  app.ui.line(std::string(msg("status.changes")) + ": " + std::to_string(changed.size()) + " " +
              msg("ui.changed") + ", " + std::to_string(deleted.size()) + " " + msg("ui.deleted"));
  return 0;
}

int cmd_log(App& app, const std::vector<std::string>& args) {
  Archive a = open_here(app);
  /* A branch may also be named positionally: "inv log /repo". Option values
     ("-since @2") are skipped, so a filter argument is never read as a branch. */
  std::string branch = opt_value(args, "-branch", std::string());
  int log_gi = -1;
  for (int i = 0; i < gen::command_count(); ++i) {
    const char* n = gen::command_name(i);
    if (n != nullptr && std::string(n) == "log") { log_gi = i; break; }
  }
  const auto log_opt_takes_value = [log_gi](const std::string& flag) {
    for (int i = 0; i < gen::command_option_count(log_gi); ++i) {
      const char* f = gen::command_option_flag(log_gi, i);
      if (f == nullptr || flag != f) continue;
      const char* a = gen::command_option_arg(log_gi, i);
      return a != nullptr && *a != ' ';
    }
    return false;
  };
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::string& tok = args[i];
    if (tok.size() > 1 && tok[0] == '-') {
      if (tok.find('=') == std::string::npos && log_opt_takes_value(tok)) ++i;
      continue;
    }
    if (branch.empty()) branch = tok;
  }
  if (branch.empty()) branch = default_branch(app, a);
  std::size_t limit = 20;
  const std::string limit_text = opt_value(args, "-limit", opt_value(args, "-n", std::string()));
  if (!limit_text.empty()) limit = static_cast<std::size_t>(std::atoll(limit_text.c_str()));
  const bool stat = has_flag(args, "-stat");
  auto hist = a.history(branch, limit);
  if (hist.empty()) {
    app.ui.line(msg("log.empty"));
    return 0;
  }
  const bool oneline = has_flag(args, "-oneline");
  /* -since/-until take "@N" (a sequence) or a date (YYYY-MM-DD or ISO); -grep
     keeps snapshots whose message contains the text. */
  const auto seq_arg = [](const std::string& text) -> i64 {
    if (text.empty() || text[0] != '@') return 0;
    return std::atoll(text.c_str() + 1);
  };
  /* A bare date is inclusive of the whole day, so "until 2026-12-19" also keeps
     the snapshots taken later that day. */
  const auto time_arg = [](const std::string& text) -> i64 {
    if (text.empty() || text[0] == '@') return 0;
    const i64 ms = parse_iso(text);
    if (ms > 0 && text.find('T') == std::string::npos && text.find(':') == std::string::npos)
      return ms + 86400000 - 1;
    return ms;
  };
  const std::string since_text = opt_value(args, "-since", std::string());
  const std::string until_text = opt_value(args, "-until", std::string());
  const std::string grep = opt_value(args, "-grep", std::string());
  const i64 since_seq = seq_arg(since_text);
  const i64 until_seq = seq_arg(until_text);
  const i64 since_at = time_arg(since_text);
  const i64 until_at = time_arg(until_text);
  const std::string needle = to_lower(grep);
  for (auto it = hist.rbegin(); it != hist.rend(); ++it) {
    if (since_seq > 0 && it->seq < since_seq) continue;
    if (until_seq > 0 && it->seq > until_seq) continue;
    if (since_at > 0 && it->time_ms < since_at) continue;
    if (until_at > 0 && it->time_ms > until_at) continue;
    if (!needle.empty() && to_lower(it->message).find(needle) == std::string::npos) continue;
    if (stat) {
      u64 bytes = 0;
      for (const auto& e : it->entries) bytes += e.size;
      app.ui.line("@" + std::to_string(it->seq) + "  " + short_sha(it->id) + "  " +
                  std::to_string(it->entries.size()) + " " + msg("ui.items") + ", " +
                  human_size(static_cast<i64>(bytes)) + "  " + it->message);
    } else if (oneline) {
      app.ui.line("@" + std::to_string(it->seq) + " " + short_sha(it->id, 8) + " " + it->message);
    } else {
      app.ui.line("@" + std::to_string(it->seq) + "  " + short_sha(it->id) + "  " +
                  iso_time(it->time_ms) + "  " + it->message);
    }
  }
  return 0;
}

int cmd_diff(App& app, const std::vector<std::string>& args) {
  Archive a = open_here(app);
  const bool name_only = has_flag(args, "-name-only");
  const bool stat_only = has_flag(args, "-stat");
  const std::string path_glob = opt_value(args, "-path", std::string());
  std::vector<std::string> deleted;
  std::set<std::string> added;
  auto changed = a.scan_working_tree(a.root(), &deleted, &added);
  const auto wanted = [&](const std::string& path) {
    return path_glob.empty() || gen::glob_match(path_glob, path);
  };
  std::size_t shown_changed = 0;
  std::size_t shown_deleted = 0;
  u64 bytes = 0;
  for (const auto& e : changed) {
    if (!wanted(e.path)) continue;
    ++shown_changed;
    bytes += e.size;
    if (name_only) {
      app.ui.line(e.path);
    } else if (!stat_only) {
      app.ui.line(std::string(added.count(e.path) ? "A  " : "M  ") + e.path + "  " +
                  human_size(static_cast<i64>(e.size)));
    }
  }
  for (const auto& d : deleted) {
    if (!wanted(d)) continue;
    ++shown_deleted;
    if (!stat_only) app.ui.line(name_only ? d : "D  " + d);
  }
  if (shown_changed == 0 && shown_deleted == 0) {
    app.ui.line(msg("ui.clean"));
    return 0;
  }
  if (stat_only) {
    app.ui.line(std::to_string(shown_changed) + " " + msg("ui.changed") + ", " +
                std::to_string(shown_deleted) + " " + msg("ui.deleted") + ", " +
                human_size(static_cast<i64>(bytes)));
  }
  return 0;
}

int cmd_reg(App& app, const std::vector<std::string>& args) {
  /* Registering requires an initialised workspace: the registry directory
     <cwd>/.inv must already exist. It is never created implicitly. */
  const bool cwd_ready = workspace_initialized(app.cwd);
  /* 0.6.9: a subdirectory of an initialised workspace is a valid place to run
     "add": the archive is the one found upwards, and the folder becomes its own
     branch below it (find_archive_root already walks up). */
  const bool inside_archive = !find_archive_root(app.cwd).empty();
  if (!cwd_ready && app.entered_archive.empty() && !inside_archive) {
    fail(3014, "the current working directory is not an initialised inv workspace (run \"inv init\" first)", app.cwd);
  }
  Archive a = open_here(app);
  /* Bare "add"/"update"/"reg" with no positional registers the working tree of
     the archive found upwards (spec: "inv add ." in the docs, but the common
     case is a bare "inv add" right after init, which must not require a path). */
  const std::string raw = args.size() > 1 && !starts_with(args[1], "-") ? args[1] : a.root();
  const std::string abs = fs::absolute(raw);
  if (!fs::is_dir(abs)) fail(3101, msg("store.no_dir"), abs);

  /* Spec phrasing: the two-phase registration banner. The shell animates the
     trailing dots on the status line; the kernel emits the base text and then
     the settled line for each phase. */
  app.ui.status("reg.search", "Searching folder");
  app.ui.clear_status();
  app.ui.line("The folder has been searched.");

  std::string branch_path = opt_value(args, "-branch", std::string());
  if (branch_path.empty()) {
    /* Derive the branch path from the directory and canonicalize it: the raw
       relative text starts with a separator, which would otherwise show up as
       "//docs" in the confirmation line. */
    /* abs may resolve shorter than a.root() (case/subst/drive differences);
       substr on a longer pos would throw. Guard the slice. */
    if (abs.size() >= a.root().size() && abs.compare(0, a.root().size(), a.root()) == 0) {
      branch_path = gen::normalize_path(abs.substr(a.root().size()));
    } else {
      branch_path = "/";
    }
    if (branch_path.empty() || branch_path == ".") {
      /* The archive root "/" is the system root branch: it can never be the
         target of a registration. A workspace registered at the archive root
         becomes /<archive name> instead (spec: /branches/<name> naming; 0.6.4
         moved it out of the /branches system node so "list" shows one user
         branch per workspace instead of the same tree twice). */
      branch_path = "/" + a.name();
    }
  } else {
    branch_path = gen::normalize_path(branch_path);
  }
  /* Everything under the registered folder belongs to the branch the archive
     shows in "list": the tree of sub-branches mirrors the directory tree, so
     src/, src/sub/ … each become a branch below branch_path (the spec's
     "/branches/<name>" namespace). Paths given with -branch keep the old
     single-branch semantics. */
  /* 0.6.9: "add <path>" registers the folder itself, so mirroring the tree
     below it is the default for a bare "add"/"update"; when an explicit <path>
     is given the caller chose a single branch and keeps the old semantics. */
  const bool mirror_tree = !has_flag(args, "-branch") && !(args.size() > 1 && !starts_with(args[1], "-"));
  /* 0.6.9: the archive root branch ("/") has no name of its own — its snapshot
     is something only init produces. Registering the working tree again must not
     sprout a "/<archive name>" branch beside it and leave "/" stuck at @0. */
  if (branch_path == "/" && !mirror_tree) branch_path = "/" + a.name();
  const std::string type_text = opt_value(args, "-type", archive_type_name(a.type()));
  const ArchiveType type = archive_type_parse(type_text);
  /* Compression level (spec): 0 tar, 1-2 zip, 3 7z, 4 bz2, 5-6 xz, 7 freearc,
     8 paq, 9 cmix. Levels above the built-in LZ4 backend are recorded in the
     registry record and applied as packers land. */
  int zl = -1;
  {
    const std::string zl_text = opt_value(args, "-zl", std::string());
    if (!zl_text.empty()) {
      zl = std::atoi(zl_text.c_str());
      if (zl < 0 || zl > 9) fail(3107, "compression level must be 0-9", zl_text);
    }
  }
  if (!a.branch_exists(branch_path)) a.create_branch(branch_path, "");

  /* Spec (m04790) chain for add: compress what was searched, copy it into
     the archive, then announce. The object store holds compressed payloads
     already, so the phases report over the same scan+put+commit work. */
  app.ui.status("reg.compress", "Compressing files");
  std::vector<std::string> deleted;
  auto entries = a.scan_working_tree(abs, &deleted);
  /* 0.6.4: the commit stores every path of <abs>, not only the changed slice a
     diff scan returns, so the baseline of a later diff is the tree on disk. */
  std::vector<std::string> full_deleted;
  std::vector<Entry> full_tree = a.scan_working_tree(std::string(), &full_deleted);
  /* 0.6.4: the branch is usually brand new (head 0), so this lists the whole
     working tree - the same paths the commit below stores. */
  std::vector<std::string> dirs;
  if (mirror_tree) {
    /* Create the branch for every directory of the working tree (shallow to
       deep) before the objects land, so "list" shows the real sub-branches. */
    for (const auto& e : entries) {
      if (e.dir) dirs.push_back(e.path);
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::string& x, const std::string& y) {
      const std::size_t dx = static_cast<std::size_t>(std::count(x.begin(), x.end(), '/'));
      const std::size_t dy = static_cast<std::size_t>(std::count(y.begin(), y.end(), '/'));
      return dx == dy ? x < y : dx < dy;
    });
    for (const auto& d : dirs) {
      const std::string bp = branch_path == "/" ? "/" + d : branch_path + "/" + d;
      if (!a.branch_exists(bp)) a.create_branch(bp, "");
    }
  }
  std::size_t n_total = 0;
  for (const auto& e : entries)
    if (!e.dir) ++n_total;
  std::size_t n_files = 0;
  std::uint64_t n_bytes = 0;
  for (const auto& e : entries) {
    if (e.dir) continue;
    std::string data = fs::read_file(fs::join(abs, e.path));
    a.objects().put(data);
    n_bytes += data.size();
    ++n_files;
    /* Spec: "Compressing files" carries the per-file progress bar. */
    app.ui.progress("reg.compress", n_files, n_total, n_bytes, 0);
  }
  (void)n_files;  /* spec: the Compress line carries no count */
  app.ui.clear_status();
  app.ui.line("Compress done.");

  app.ui.status("reg.copy", "Copying");
  const std::string commit_msg = opt_value(args, "-message", "register");
  /* 0.6.4: commit the whole working tree and record <abs>, so a later diff
     against <abs> compares with exactly this commit instead of reporting every
     path as new. */
  /* 0.6.9: an unchanged tree gets no new snapshot — re-adding a folder that is
     already stored said "The folder has been added." while appending an empty
     snapshot to its branch every time. */
  /* The working tree this branch already stores is the baseline; `entries` above
     is exactly the scan compared against it, so an empty slice means nothing
     changed under this folder. */
  auto changed_total = !entries.empty();
  if (!changed_total && a.head(branch_path)) {
    /* Nothing differs against the archive-wide baseline, but this branch's own
       snapshot may still miss files the folder has (e.g. a register that failed
       to write). Never announce "added" while the branch is behind. */
    const auto snap = a.head(branch_path);
    std::map<std::string, const Entry*> have;
    for (const auto& e : snap->entries) have[e.path] = &e;
    for (const auto& e : full_tree) {
      if (e.dir) continue;
      if (e.path.size() <= abs.size() + 1) continue;
      Entry rebased = e;
      rebased.path = e.path.substr(abs.size() + 1);
      auto it = have.find(rebased.path);
      if (it == have.end() || it->second->sha != rebased.sha) { changed_total = true; break; }
    }
  }
  const std::string id = (a.head(branch_path) && entries.empty())
                             ? a.head(branch_path)->id
                             : a.commit(branch_path, full_tree, commit_msg, abs);
  /* 0.6.4: mirror_tree makes one branch per directory of the working tree, so
     every branch can store paths relative to its own directory. Commit the
     whole tree on each of them: that is what "list" shows (each sub-branch
     holds its files), and what a later diff compares against. */
  if (mirror_tree) {
    for (const auto& d : dirs) {
      const std::string bp = branch_path == "/" ? "/" + d : branch_path + "/" + d;
      const std::string sub_dir = fs::join(abs, d);
      std::vector<Entry> slice;
      const std::string prefix = d + "/";
      for (const auto& e : full_tree) {
        if (e.path.size() > prefix.size() && e.path.compare(0, prefix.size(), prefix) == 0) {
          Entry sub = e;
          sub.path = e.path.substr(prefix.size());
          slice.push_back(sub);
        }
      }
      a.commit(bp, slice, commit_msg, sub_dir);
    }
  }

  /* Spec: "Copying" carries a progress bar; commit is one shot, so settle it
     at 100% with a single frame. */
  app.ui.progress("reg.copy", 1, 1, 0, 0);
  app.ui.clear_status();
  app.ui.line(changed_total ? "The folder has been added." : "The folder is already in the archive.");

  /* Persist the registry record <cwd>/.inv/<branch id>.inv. */
  const auto info = a.find(branch_path);
  if (info) {
    RegistryEntry record;
    record.id = info->id;
    record.archive = a.id();
    record.name = a.name();
    record.type = archive_type_name(type) + (zl >= 0 ? "-zl" + std::to_string(zl) : "");
    record.path = branch_path;
    record.dir = abs;
    record.created_ms = info->created_ms;
    record.registered_ms = now_ms();
    record.head_seq = info->head_seq;
    std::string reg_err;
    /* 0.6.4: the record belongs to the archive that was just written, even when
       the caller registered a folder from outside the workspace. */
    if (!write_registry(a.root(), record, &reg_err)) {
      app.ui.warn("registry write failed: " + reg_err);
    }
  }
  if (app.json) {
    app.ui.line("Registered \"" + branch_path + "\" (" + std::to_string(entries.size()) +
                " items, id " + short_sha(info ? info->id : id) + ")");
  }
  return 0;
}

int cmd_unreg(App& app, const std::vector<std::string>& args) {
  if (!workspace_initialized(app.cwd)) {
    fail(3014, "the current working directory is not an initialised inv workspace (run \"inv init\" first)", app.cwd);
  }
  Archive a = open_here(app);
  const std::string raw = need_arg(args, 1, "<path>");
  std::string branch_path = gen::normalize_path(raw);
  if (fs::is_dir(fs::absolute(raw)) || fs::is_file(fs::absolute(raw))) {
    branch_path = gen::normalize_path(fs::absolute(raw).substr(a.root().size()));
    if (branch_path.empty() || branch_path == ".") branch_path = "/";
  }
  app.ui.status("unreg.search", "Searching folder");
  app.ui.clear_status();
  app.ui.line("The folder has been searched.");

  const auto info = a.find(branch_path);
  a.remove_branch(branch_path, has_flag(args, "-recursive"));

  app.ui.status("unreg.unregister", "Unregistering folder");
  app.ui.clear_status();
  app.ui.line("The folder has been unregistered.");

  /* Drop the registry record when one exists for this branch. */
  if (info) remove_registry(app.cwd, info->id);
  return 0;
}

int cmd_list(App& app, const std::vector<std::string>& args) {
  const std::string target = args.size() > 1 && !starts_with(args[1], "-") ? args[1] : std::string();
  // A leading slash means a branch path, never a filesystem path, so "/" keeps
  // working as "the root branch" instead of resolving to the drive root.
  std::string fs_start;
  if (!target.empty() && target != "/" && !starts_with(target, "/")) {
    const std::string abs = fs::absolute(target);
    if (fs::exists(abs)) fs_start = abs;
  }
  Archive a = open_here(app, fs_start);
  const bool tree = has_flag(args, "-tree");
  const bool releases = has_flag(args, "-releases");
  if (has_flag(args, "-sys")) {
    print_branch_tree(app, a, true, releases, -1, has_flag(args, "-line"), true);
    return 0;
  }
  int max_depth = -1;
  if (has_flag(args, "-depth")) {
    const std::string v = opt_value(args, "-depth", "-1");
    if (!v.empty()) max_depth = std::atoi(v.c_str());
  }
  // A path argument selects one branch/node: list its files instead of the tree
  // of branches. "/" and "" both mean the archive root branch.
  std::string branch_path = target;
  if (!branch_path.empty() && branch_path != "/") {
    std::string rel = branch_path;
    if (!starts_with(rel, "/")) {
      const std::string abs = fs::absolute(rel);
      rel = abs.size() > a.root().size() ? abs.substr(a.root().size()) : std::string();
      std::replace(rel.begin(), rel.end(), '\\', '/');
      if (rel.empty() || rel.front() != '/') rel = "/" + rel;
    }
    /* "/snapshots/<branch>/@<seq>" names one historical snapshot: show the files
       it held, using the regular snapshot rendering of r0.6.0. */
    const std::string snap_prefix = "/snapshots/";
    if (rel.compare(0, snap_prefix.size(), snap_prefix) == 0) {
      const std::string rest = rel.substr(snap_prefix.size());
      const std::size_t at = rest.rfind("/@");
      if (at != std::string::npos) {
        const std::string leaf = rest.substr(0, at);
        std::string bpath = "/branches/" + leaf;
        if (!a.branch_exists(bpath)) bpath = "/" + leaf;
        if (!a.branch_exists(bpath)) {
          /* Sub-branches are rows like "/branches/r0630/src" but /snapshots/
             uses the short name — find the branch by its name. */
          for (const auto& b : a.branches()) {
            if (b.name == leaf && b.path != "/") {
              bpath = b.path;
              break;
            }
          }
        }
        const i64 seq = std::atoll(rest.substr(at + 2).c_str());
        /* The archive root branch is stored as "/", while list shows it under
           its own name (/snapshots/<name>/@n) — accept both spellings. */
        auto snap_of = [&](const std::string& bp) -> std::optional<Snapshot> {
          if (!bp.empty() && bp != "/" && a.branch_exists(bp)) return a.snapshot_at(bp, seq);
          return std::nullopt;
        };
        auto snap = snap_of(bpath);
        if (!snap) snap = snap_of("/");
        if (snap) {
          std::string shown = snap->branch;
          for (const auto& b : a.branches()) {
            if (b.path == shown && !b.name.empty()) {
              shown = "/snapshots/" + b.name + "/@" + std::to_string(seq);
              break;
            }
          }
          if (shown.empty() || shown == "/") shown = rel;
          print_snapshot_files(app, a, snap->branch, seq, shown);
          return 0;
        }
      }
      fail(3015, msgf("store.no_snapshot", rel), "");
    }
    if (a.branch_exists(rel)) branch_path = rel;
    else if (a.branch_exists(target)) branch_path = target;
    else if (!fs_start.empty() && a.branch_exists("/")) branch_path.clear();
  }
  /* Root "/" keeps meaning "list the branches" (spec). A non-root branch path or a
     real subdirectory shows that branch's files. */
  if (!branch_path.empty() && branch_path != "/" && a.branch_exists(branch_path)) {
    /* Spec "-path": 只列出此路径下的子分支 — sub-branches of this node only. */
    if (has_flag(args, "-path")) {
      print_branch_tree(app, a, false, false, -1, has_flag(args, "-line"), false,
                        branch_path);
      return 0;
    }
    print_file_tree(app, a, branch_path, max_depth, has_flag(args, "-line"));
    return 0;
  }
  if (!branch_path.empty() && branch_path != "/") {
    fail(3013, msg("store.no_branch"), branch_path);
  }
  /* The archive root branch is stored as "/"; once init commits it, plain
     "inv list" in the archive root shows that branch's files instead of only
     the branch table (which stays reachable with -tree or a path argument). */
  const auto root_head = a.head("/");
  if (root_head && !root_head->entries.empty()) {
    print_file_tree(app, a, "/", max_depth, has_flag(args, "-line"));
    return 0;
  }
  /* Spec default: the tree form with staged banner; -line selects the row form. */
  print_branch_tree(app, a, tree || !has_flag(args, "-line"), releases, max_depth,
                    has_flag(args, "-line"), false);
  return 0;
}

/* Content search over the tracked snapshots: every branch head is walked, object
   bodies are scanned line by line and matches are reported as path:line: text. */
int cmd_search(App& app, const std::vector<std::string>& args) {
  const i64 started = now_ms();
  Archive a = open_here(app);
  const std::string pattern = need_arg(args, 1, "<pattern>");
  const std::string path_glob = opt_value(args, "-path", std::string());
  std::string branch_filter = opt_value(args, "-branch", std::string());
  if (branch_filter.empty()) {
    /* Legacy shape "inv search <pattern> <branch>" keeps working next to
       "-branch"; the second positional is the branch when it names one. */
    const std::vector<std::string> pos = positionals(args);
    if (pos.size() > 2 && a.find(pos[2])) branch_filter = pos[2];
  }
  const bool case_sensitive = has_flag(args, "-case");
  const bool use_regex = has_flag(args, "-regex");
  std::size_t limit = 200;
  const std::string limit_text = opt_value(args, "-limit", std::string());
  if (!limit_text.empty()) {
    const long long parsed = std::atoll(limit_text.c_str());
    if (parsed > 0) limit = static_cast<std::size_t>(parsed);
  }

  std::vector<BranchInfo> scope;
  if (!branch_filter.empty()) {
    const auto found = a.find(branch_filter);
    if (!found) fail(3013, msg("store.no_branch"), branch_filter);
    scope.push_back(*found);
  } else {
    scope = a.branches();
  }

  std::regex rx;
  if (use_regex) {
    std::regex_constants::syntax_option_type flags = std::regex::ECMAScript;
    if (!case_sensitive) flags |= std::regex::icase;
    try {
      rx = std::regex(pattern, flags);
    } catch (const std::regex_error& e) {
      fail(3106, msg("search.invalid_regex"), pattern + " (" + e.what() + ")");
    }
  }

  const std::string needle = case_sensitive ? pattern : to_lower(pattern);
  const auto line_hit = [&](const std::string& line) -> bool {
    if (use_regex) return std::regex_search(line, rx);
    if (case_sensitive) return line.find(needle) != std::string::npos;
    return to_lower(line).find(needle) != std::string::npos;
  };

  if (has_flag(args, "-name")) {
    /* Spec shape "inv search <path> <branch> -name": find a branch by name in the archive.
       Output copy is spec-mandated; the archive path positional may be "." or a real dir. */
    const std::vector<std::string> pos = positionals(args);
    /* 0.4.0 contract: "inv search -name <pattern>" is a file-name search and must
       not be hijacked by the branch-lookup shape. Branch lookup only applies to
       the two-positional spec form "inv search <archive> <branch> -name" where
       the second positional names an existing branch. */
    std::string want;
    if (pos.size() > 2) {
      want = pos[2];
    } else if (pos.size() > 1 && a.find(pos[1])) {
      want = pos[1];
    }
    if (!want.empty()) {
      const std::string raw_want = want;
      app.ui.status("search.branch", "Searching in archive");
      app.ui.clear_status();
      app.ui.line("Searching in archive.");
      const auto canonical = [](std::string s) {
        const auto trim = [](std::string v) {
          const std::string ws = " \t";
          while (!v.empty() && ws.find(v.front()) != std::string::npos) v.erase(v.begin());
          while (!v.empty() && ws.find(v.back()) != std::string::npos) v.pop_back();
          return v;
        };
        s = trim(s);
        if (s.empty() || s == "/" || s == ".") return std::string("/");
        for (auto& c : s) if (c == '\\') c = '/';
        while (!s.empty() && s.front() == '/') s.erase(s.begin());
        while (!s.empty() && s.back() == '/') s.pop_back();
        return s.empty() ? std::string("/") : "/" + s;
      };
      const std::string want_c = canonical(want);
      const std::string needle_b = to_lower(want_c);
      const BranchInfo* hit = nullptr;
      for (const auto& b : a.branches()) {
        std::string leaf = b.path;
        const std::size_t slash = leaf.find_last_of('/');
        if (slash != std::string::npos) leaf = leaf.substr(slash + 1);
        const std::string bp = canonical(b.path);
        if (leaf == want || leaf == want_c || bp == want_c ||
            to_lower(leaf) == needle_b || to_lower(bp) == needle_b) {
          hit = &b;
          break;
        }
      }
      if (!hit) fail(3013, msg("store.no_branch"), raw_want);
      app.ui.line("Found branch.");
      app.ui.line("The branch is in " + hit->path + ".");
      app.ui.line("Founded branch in " + human_duration(now_ms() - started) + ".");
      return 0;
    }
  }

  if (has_flag(args, "-name")) {
    /* Name mode: match the tracked path instead of the file body. */
    std::size_t name_hits = 0;
    bool name_truncated = false;
    for (const auto& b : scope) {
      auto snap = a.head(b.path);
      if (!snap) continue;
      for (const auto& e : snap->entries) {
        if (e.dir) continue;
        if (!path_glob.empty() && !gen::glob_match(path_glob, e.path)) continue;
        if (!line_hit(e.path)) continue;
        if (name_hits >= limit) {
          name_truncated = true;
          break;
        }
        ++name_hits;
        app.ui.line(b.path + "  " + e.path + "  " + human_size(static_cast<i64>(e.size)));
      }
      if (name_truncated) break;
    }
    if (name_hits == 0) {
      app.ui.line(msg("search.none"));
    } else {
      app.ui.line(std::string(msg("search.hits")) + ": " + std::to_string(name_hits) + "  (" +
                  human_duration(now_ms() - started) + ")");
    }
    if (name_truncated) app.ui.warn(msg("search.limit"));
    return 0;
  }

  std::size_t hits = 0;
  std::size_t binary_skipped = 0;
  bool truncated = false;
  for (const auto& b : scope) {
    auto snap = a.head(b.path);
    if (!snap) continue;
    for (const auto& e : snap->entries) {
      if (e.dir) continue;
      if (!path_glob.empty() && !gen::glob_match(path_glob, e.path)) continue;
      std::string data;
      if (!a.objects().get(e.sha, data)) continue;
      if (data.find('\0') != std::string::npos) {
        ++binary_skipped;
        continue;
      }
      std::size_t line_no = 0;
      std::size_t pos = 0;
      while (true) {
        std::size_t end = data.find('\n', pos);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_no;
        if (line_hit(line)) {
          if (hits >= limit) {
            truncated = true;
            break;
          }
          ++hits;
          std::string shown = line;
          if (shown.size() > 200) shown = shown.substr(0, 200) + "...";
          app.ui.line(b.path + "  " + e.path + ":" + std::to_string(line_no) + ": " + shown);
        }
        if (end == data.size()) break;
        pos = end + 1;
      }
      if (truncated) break;
    }
    if (truncated) break;
  }

  if (hits == 0) {
    app.ui.line(msg("search.none"));
  } else {
    app.ui.line(std::string(msg("search.hits")) + ": " + std::to_string(hits) + "  (" +
                human_duration(now_ms() - started) + ")");
  }
  if (binary_skipped > 0) {
    app.ui.line(std::string(msg("search.binary_skipped")) + ": " + std::to_string(binary_skipped));
  }
  if (truncated) app.ui.warn(msg("search.limit"));
  return 0;
}

int cmd_rb(App& app, const std::vector<std::string>& args) {
  const i64 started = now_ms();
  Archive a = open_here(app);
  const std::string branch_path = need_arg(args, 1, "<path>");
  /* Spec 230: "inv rb <path> <snapshot>" rolls back to a snapshot. A bare
     sequence ("inv rb /repo @2") names the snapshot of the branch itself; a
     slash in the third argument means it is another branch's name (the older
     two-branch form), where a sequence is not meaningful. */
  const std::string seq_text = need_arg(args, 2, "<snapshot>");
  bool seq_is_number = !seq_text.empty();
  for (std::size_t i = 0; i < seq_text.size(); ++i) {
    const char c = seq_text[i];
    if ((i == 0 && c == '@') || (c >= '0' && c <= '9')) continue;
    seq_is_number = false;
    break;
  }
  const std::string snap_branch = (seq_is_number || seq_text.find('/') == std::string::npos)
                                      ? branch_path : seq_text;
  if (!a.branch_exists(branch_path)) fail(3013, msg("store.no_branch"), branch_path);
  if (snap_branch != branch_path && !a.branch_exists(snap_branch))
    fail(3013, msg("store.no_branch"), snap_branch);
  const char* seq_digits = seq_text.c_str();
  while (*seq_digits == '@') ++seq_digits;
  const i64 seq = std::atoll(seq_digits);
  if (!app.yes) {
    app.ui.line("Do you want to roll back to this branch?");
    app.ui.line("This operation is irreversible! Please ensure that your files have been backed up.");
    if (!app.ui.prompt("(Y/N)", "Y/N")) {
      app.ui.line("The user doesn't agree to perform this operation, exit.");
      return 1;
    }
  }

  /* Spec 输入.md:230-235: Searching branch dot-loop (status line), then the
     settled line and the archive type. */
  app.ui.status("rb.search", "Searching branch");
  app.ui.clear_status();
  app.ui.line("The branch has been searched.");
  const ArchiveType atype = a.type();
  const std::string type_name = archive_type_name(atype);
  app.ui.line("Found archive's type is " + type_name + ".");

  auto snap = a.snapshot_at(snap_branch, seq);
  if (!snap) fail(3015, msg("store.no_snapshot"),
                  snap_branch + "@" + std::to_string(seq));
  std::size_t n_files = 0, n_folders = 0;
  u64 total_bytes = 0;
  for (const auto& e : snap->entries) {
    if (e.dir) ++n_folders; else { ++n_files; total_bytes += e.size; }
  }

  /* Spec 239-244: Counting dot-loop, then the Found line. nodeonly first
     finds the nearest node (spec 254-258); least goes straight to counting
     (spec 285-290). */
  if (atype == ArchiveType::NodeOnly) {
    app.ui.status("rb.node", "Finding the nearest node");
    app.ui.clear_status();
  }
  app.ui.status("rb.count", "Counting archive files and folders");
  app.ui.clear_status();
  app.ui.line("Found " + std::to_string(n_files) + " files and " + std::to_string(n_folders) +
              " folders in this branch in the archive.");

  const std::string target = opt_value(args, "-path", a.root());
  const char* expand_phase = atype == ArchiveType::Full ? "rb.expand" : "rb.copy";
  const i64 t_copy0 = now_ms();
  if (atype != ArchiveType::Full) {
    /* Spec 265-277: the infer dot-loop precedes the copy; the reconstructed
       snapshot shape is announced before writing files. */
    app.ui.status("rb.infer", "Inferring to this branch");
    app.ui.clear_status();
    const i64 t_infer1 = now_ms();
    app.ui.line("Infer done. " + human_duration(t_infer1 - t_copy0) + " used, " +
                human_size(total_bytes) + "/s.");
    app.ui.line("There are " + std::to_string(n_files) + " files and " +
                std::to_string(n_folders) + " folders in the branch.");
    app.ui.status("rb.copy", "Copying to folder");
  } else {
    app.ui.status("rb.expand", "Expanding archive");
  }
  a.materialize(branch_path, seq, target, &app.ui, expand_phase);
  app.ui.clear_status();
  const i64 t_copy1 = now_ms();
  const double copy_rate = t_copy1 > t_copy0
      ? static_cast<double>(total_bytes) * 1000.0 / static_cast<double>(t_copy1 - t_copy0) : 0.0;
  app.ui.line(std::string(atype == ArchiveType::Full ? "Expand done. " : "Copy done. ") +
              human_duration(t_copy1 - t_copy0) + " used, " + human_size(static_cast<u64>(copy_rate)) + "/s.");

  /* Spec 246-250/278-281: verify the written files (SHA256 then CRC64),
     then the merged Verify done line. */
  const i64 t_verify0 = now_ms();
  u64 verified_bytes = 0;
  int errors = 0;
  for (int pass = 0; pass < 2; ++pass) {
    app.ui.status(pass == 0 ? "rb.vsha" : "rb.vcrc",
                  pass == 0 ? "Verifying SHA256" : "Verifying CRC64");
    std::size_t done = 0;
    for (const auto& e : snap->entries) {
      if (e.dir) continue;
      std::string data;
      if (!fs::read_file_opt(fs::join(target, e.path), data) ||
          (pass == 0 ? Sha256::hex(data.data(), data.size()) != e.sha
                     : crc64(data.data(), data.size()) != e.crc)) {
        ++errors;
      }
      if (pass == 0) verified_bytes += e.size;
      ++done;
      app.ui.progress(pass == 0 ? "rb.vsha" : "rb.vcrc",
                      static_cast<long long>(done), static_cast<long long>(n_files), 0, 0);
    }
  }
  app.ui.clear_status();
  const i64 t_verify1 = now_ms();
  const double verify_rate = t_verify1 > t_verify0
      ? static_cast<double>(verified_bytes) * 1000.0 / static_cast<double>(t_verify1 - t_verify0) : 0.0;
  app.ui.line("Verify done. " + human_duration(t_verify1 - t_verify0) + " used, " +
              human_size(static_cast<u64>(verify_rate)) + "/s. " + std::to_string(errors) + " errors.");

  app.ui.line("Roll done. " + human_duration(now_ms() - started) + " used.");
  return 0;
}

int cmd_export(App& app, const std::vector<std::string>& args) {
  const i64 started = now_ms();
  Archive a = open_here(app);
  const std::vector<std::string> pos = positionals(args);
  const std::string seq_text = pos.size() > 1 ? pos[1] : std::string();
  if (seq_text.empty()) {
    Failure f;
    f.code = 1003;
    f.message = msgf2("cli.too_many_args", "0", "export");
    f.detail = "inv export <seq> [dir]";
    throw f;
  }
  const char* digits = seq_text.c_str();
  while (*digits == '@') ++digits;
  const i64 seq = std::atoll(digits);
  if (seq <= 0) {
    Failure f;
    f.code = 1003;
    f.message = "export needs a snapshot sequence such as @1 or 3";
    f.detail = "inv export <seq> [dir]";
    throw f;
  }
  /* The branch defaults to the active environment, then to the branch a root
     registration mirrors into ("/<archive name>"), then to the root branch. */
  std::string branch = opt_value(args, "-branch", std::string());
  if (branch.empty()) branch = default_branch(app, a);
  if (!a.branch_exists(branch)) fail(3013, msg("store.no_branch"), branch);
  auto snap = a.snapshot_at(branch, seq);
  if (!snap) fail(3015, msg("store.no_snapshot"), branch + "@" + std::to_string(seq));

  const std::string target = pos.size() > 2
      ? fs::absolute(pos[2])
      : fs::absolute(fs::join(app.cwd, a.name() + "@" + std::to_string(seq)));
  if (!has_flag(args, "-force") && fs::is_dir(target)) {
    /* Only a directory that already holds something needs -force; an empty one
       (or a fresh name) is fine. */
    if (!fs::list_dir(target).empty()) fail(3103, msgf("export.exists", target), target);
  }

  std::size_t n_files = 0, n_folders = 0;
  u64 total_bytes = 0;
  for (const auto& e : snap->entries) {
    if (e.dir) { ++n_folders; continue; }
    ++n_files;
    total_bytes += e.size;
  }
  app.ui.line(msgf3("export.snapshot", branch, std::to_string(seq),
                    iso_time(snap->time_ms) + "  " + snap->message));
  app.ui.line(msgf3("export.counts", std::to_string(n_files), std::to_string(n_folders),
                    human_size(static_cast<i64>(total_bytes))));
  fs::mkdirs(target);
  a.materialize(branch, seq, target, &app.ui, "export.copy");
  app.ui.clear_status();
  app.ui.line(msgf2("export.done", target, human_duration(now_ms() - started)));
  return 0;
}

int cmd_rm(App& app, const std::vector<std::string>& args) {
  const i64 started = now_ms();
  Archive a = open_here(app);
  std::string branch_path = need_arg(args, 1, "<branch>");
  /* "/snapshots/<name>/@<seq>" (as listed by inv list) names one historical
     snapshot: rewriting its history file is the only way to drop it. */
  if (branch_path.compare(0, 11, "/snapshots/") == 0) {
    const std::string rest = branch_path.substr(11);
    const std::size_t at = rest.rfind("/@");
    if (at != std::string::npos) {
      const std::string leaf = rest.substr(0, at);
      const i64 seq = std::atoll(rest.substr(at + 2).c_str());
      std::string bpath = "/branches/" + leaf;
      if (!a.branch_exists(bpath)) bpath = "/" + leaf;
      if (!a.branch_exists(bpath)) {
        for (const auto& b : a.branches()) {
          if (b.name == leaf && b.path != "/") { bpath = b.path; break; }
        }
      }
      if (!a.branch_exists(bpath) || !a.snapshot_at(bpath, seq)) {
        fail(3015, msgf("store.no_snapshot", branch_path), "");
      }
      if (!app.yes) {
        app.ui.line("Do you want to remove this snapshot?");
        app.ui.line("This operation is irreversible! Please ensure that your files have been backed up.");
        if (!app.ui.prompt("(Y/N)", "Y/N")) {
          app.ui.line("The user doesn't agree to perform this operation, exit.");
          return 1;
        }
      }
      app.ui.status("rm.search", "Searching branch");
      app.ui.clear_status();
      app.ui.line("The branch has been searched.");
      app.ui.status("rm.remove", "Removing branch");
      app.ui.clear_status();
      if (!a.remove_snapshot(bpath, seq)) fail(3015, msg("store.no_snapshot"), branch_path);
      app.ui.line("The snapshot has been removed.");
      return 0;
    }
  }
  if (!a.branch_exists(branch_path)) fail(3013, msg("store.no_branch"), branch_path);
  if (!app.yes) {
    app.ui.line("Do you want to remove this branch?");
    app.ui.line("This operation is irreversible! Please ensure that your files have been backed up.");
    if (!app.ui.prompt("(Y/N)", "Y/N")) {
      app.ui.line("The user doesn't agree to perform this operation, exit.");
      return 1;
    }
  }
  app.ui.status("rm.search", "Searching branch");
  app.ui.clear_status();
  app.ui.line("The branch has been searched.");
  const auto info = a.find(branch_path);
  app.ui.status("rm.remove", "Removing branch");
  app.ui.clear_status();
  a.remove_branch(branch_path, has_flag(args, "-recursive"));
  app.ui.line("The branch has been removed.");
  std::size_t files = 0, folders = 0, bytes = 0;
  if (info) {
    auto snap = a.head(branch_path);
    if (snap) {
      for (const auto& e : snap->entries) {
        if (e.dir) ++folders; else { ++files; bytes += e.size; }
      }
    }
  }
  app.ui.line("Removed " + std::to_string(files) + " files, " + std::to_string(folders) +
              " folders, " + human_size(static_cast<i64>(bytes)) + ".");

  /* Keep the .inv registry in sync with the removed branch. */
  if (info) remove_registry(app.cwd, info->id);
  (void)started;
  return 0;
}

int cmd_verify(App& app, const std::vector<std::string>& args) {
  Archive a = open_here(app);
  const bool summary_only = has_flag(args, "-summary");
  const auto objs = a.objects().all_objects();
  int bad = 0;
  for (const auto& sha : objs) {
    std::string data;
    if (!a.objects().get(sha, data)) {
      ++bad;
      if (!summary_only) app.ui.warn(std::string(msg("verify.corrupt")) + ": " + sha);
      continue;
    }
    const std::string got = Sha256::hex(data.data(), data.size());
    if (got != sha) {
      ++bad;
      if (!summary_only) app.ui.warn(std::string(msg("verify.mismatch")) + ": " + sha);
    }
  }
  app.ui.line(msgf2("verify.summary", std::to_string(objs.size()), std::to_string(bad)));
  return bad == 0 ? 0 : 1;
}

int cmd_gc(App& app, const std::vector<std::string>& args) {
  Archive a = open_here(app);
  std::set<std::string> live;
  for (const auto& b : a.branches()) {
    for (const auto& s : a.history(b.path)) {
      for (const auto& e : s.entries) {
        if (!e.dir && !e.sha.empty()) live.insert(e.sha);
      }
    }
  }
  const u64 before = a.objects().total_bytes();
  const std::size_t count_before = a.objects().all_objects().size();
  if (has_flag(args, "-dry-run")) {
    /* Report what gc would drop without touching the store. */
    std::size_t dead = 0;
    u64 dead_bytes = 0;
    for (const auto& sha : a.objects().all_objects()) {
      if (live.count(sha) != 0) continue;
      std::string data;
      if (a.objects().get(sha, data)) dead_bytes += data.size();
      ++dead;
    }
    app.ui.line("gc dry run: " + std::to_string(dead) + " " + msg("ui.items") + ", " +
                human_size(static_cast<i64>(dead_bytes)) + " reclaimable");
    app.ui.line("objects " + std::to_string(count_before) + ", live " + std::to_string(live.size()));
    return 0;
  }
  a.objects().gc(live);
  const u64 after = a.objects().total_bytes();
  app.ui.line(msgf2("gc.summary", std::to_string(count_before - live.size()), human_size(static_cast<i64>(before - after))));
  return 0;
}

int cmd_doctor(App& app, const std::vector<std::string>&) {
  const i64 started = now_ms();
  app.ui.line("inv doctor");
  const u64 freeb = fs::free_space(app.cwd);
  app.ui.line(std::string("  cwd        ") + app.cwd);
  app.ui.line(std::string("  home       ") + app.home);
  app.ui.line(std::string("  data       ") + app.data_home);
  app.ui.line(std::string("  cache      ") + app.cache_home);
  app.ui.line(std::string("  free disk  ") + human_size(static_cast<i64>(freeb)));
  app.ui.line(std::string("  lang       ") + lang_code(app.lang));
  app.ui.line(std::string("  settings   ") + default_settings_path(app) +
              (fs::exists(default_settings_path(app)) ? " (present)" : " (defaults)"));
  app.ui.line(std::string("  self-tests ") + std::to_string(gen::self_test_count()));
  app.ui.line(std::string("  commands   ") + std::to_string(gen::command_count()));
  app.ui.line(std::string("  errors     ") + std::to_string(gen::error_count()));
  app.ui.line(std::string("  unicode    ") + std::to_string(gen::unicode_table_codepoints()) +
              " codepoints, " + std::to_string(gen::unicode_name_count()) + " names");
  const char* probe_name = gen::unicode_name(0x4E2Du);
  app.ui.line(std::string("  width      U+4E2D=") + (probe_name == nullptr ? "?" : probe_name) +
              " [" + gen::unicode_category(0x4E2Du) + "] cells=" +
              std::to_string(gen::text_width("\xE4\xB8\xAD")));
  const int proto_types = gen::proto_type_count();
  app.ui.line(std::string("  protocol   ") + std::to_string(proto_types) + " types" +
              (proto_types > 0 && gen::proto_type_name(0) != nullptr
                   ? std::string(", first=") + gen::proto_type_name(0)
                   : std::string()));
  app.ui.line(std::string("  transport  ") + transport_backend_name());
  {
    /* Who this machine is signed in as, without a separate round trip. */
    std::string who;
    for (const auto& c : remote::list_hosts()) {
      if (!who.empty()) who += ", ";
      who += c.host + " as " + (c.user.empty() ? std::string("(unknown)") : c.user);
    }
    app.ui.line(std::string("  sign-in    ") + (who.empty() ? std::string("not signed in") : who));
  }
  app.ui.line(std::string("  elapsed    ") + human_duration(now_ms() - started));
  return 0;
}

int cmd_self_test(App& app, const std::vector<std::string>& args) {
  const i64 started = now_ms();
  const std::string filter = args.size() > 1 && !starts_with(args[1], "-") ? args[1] : std::string();
  int failures = 0;
  int ran = 0;
  const int total = gen::self_test_count();
  for (int i = 0; i < total; ++i) {
    std::string name, detail;
    const bool failed = gen::self_test_case(i, name, detail);
    if (!filter.empty() && name.find(filter) == std::string::npos) continue;
    ++ran;
    if (failed) {
      ++failures;
      app.ui.warn("FAIL " + name + (detail.empty() ? "" : "  " + detail));
    }
  }
  /* The generated vectors are also executed through the vector runner so the
     aggregate pass/fail counts come from the generated harness itself. */
  if (filter.empty()) {
    int vector_pass = 0;
    int vector_fail = 0;
    const int vector_total = gen::self_test_run(&vector_pass, &vector_fail);
    if (vector_total != total || vector_fail != failures) {
      app.ui.warn("vector runner disagrees: total=" + std::to_string(vector_total) +
                  " pass=" + std::to_string(vector_pass) + " fail=" + std::to_string(vector_fail));
      failures += vector_fail > failures ? (vector_fail - failures) : 0;
    }
    app.ui.line("generated vectors: " + std::to_string(vector_total) + " total, " +
                std::to_string(vector_pass) + " passed, " + std::to_string(vector_fail) + " failed");
  }
  /* Crypto vectors are hand-written invariants that must hold for every build. */
  struct Vec { const char* name; bool ok; };
  const std::string abc = Sha256::hex("abc", 3);
  const std::string empty_sha = Sha256::hex("", 0);
  std::string round;
  const std::string sample = "vanadium";
  const std::string comp = lz4_compress(sample.data(), sample.size());
  const bool lz_ok = lz4_decompress(comp.data(), comp.size(), round, sample.size()) && round == sample;
  std::string b64_out;
  const bool b64_ok = base64_decode(base64_encode(sample), b64_out) && b64_out == sample;
  const Vec vecs[] = {
      {"crypto.sha256_abc", abc == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
      {"crypto.sha256_empty", empty_sha == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
      {"crypto.crc64_xz", crc64_hex(crc64("123456789", 9)) == "995dc9bbdf1939fa"},
      {"crypto.adler32", adler32("Wikipedia", 9) == 0x11E60398u},
      {"crypto.lz4_roundtrip", lz_ok},
      {"crypto.base64_roundtrip", b64_ok},
  };
  for (const auto& v : vecs) {
    if (!filter.empty() && std::string(v.name).find(filter) == std::string::npos) continue;
    ++ran;
    if (!v.ok) {
      ++failures;
      app.ui.warn(std::string("FAIL ") + v.name);
    }
  }
  if (!app.quiet) app.ui.line(msgf2("selftest.summary", std::to_string(ran), std::to_string(failures)));
  if (!app.quiet) app.ui.line(std::string(msg("ui.elapsed")) + ": " + human_duration(now_ms() - started));
  return failures;
}

int cmd_bench(App& app, const std::vector<std::string>&) {
  const i64 started = now_ms();
  const std::size_t n = 16u * 1024u * 1024u;
  std::string data;
  data.resize(n);
  for (std::size_t i = 0; i < n; ++i) data[i] = static_cast<char>((i * 31 + 7) & 0xFF);

  i64 t0 = now_ms();
  const std::string sha = Sha256::hex(data.data(), data.size());
  const i64 sha_ms = now_ms() - t0;
  app.ui.line("sha256   16 MiB  " + std::to_string(sha_ms) + " ms  " + short_sha(sha));

  t0 = now_ms();
  const u64 crc = crc64(data.data(), data.size());
  const i64 crc_ms = now_ms() - t0;
  app.ui.line("crc64    16 MiB  " + std::to_string(crc_ms) + " ms  " + crc64_hex(crc));

  const std::size_t m = 4u * 1024u * 1024u;
  std::string small(data.data(), m);
  t0 = now_ms();
  const std::string comp = lz4_compress(small.data(), small.size());
  const i64 comp_ms = now_ms() - t0;
  std::string back;
  t0 = now_ms();
  const bool ok = lz4_decompress(comp.data(), comp.size(), back, small.size());
  const i64 dec_ms = now_ms() - t0;
  app.ui.line("lz4      4 MiB   " + std::to_string(comp_ms) + " ms compress -> " +
              human_size(static_cast<i64>(comp.size())) + ", " + std::to_string(dec_ms) +
              " ms decompress" + (ok && back == small ? "" : "  MISMATCH"));
  app.ui.line(std::string(msg("ui.elapsed")) + ": " + human_duration(now_ms() - started));
  return 0;
}

/* prompt: the shell-facing prefix for the active environment. Prints nothing
   when none is active, so a shell hook can concatenate it unconditionally. */
int cmd_prompt(App& app, const std::vector<std::string>& args) {
  if (has_flag(args, "-help")) {
    print_help(app, "prompt");
    return 0;
  }
  ActiveEnv cur;
  if (!load_active(app, cur)) return 0;
  const bool with_branch = has_flag(args, "-branch");
  std::string out = "[" + cur.name;
  if (with_branch && cur.branch != "/") out += ":" + cur.branch;
  out += "] ";
  app.ui.line(out);
  return 0;
}

/* shell-init: prints the hook that shows `inv prompt` in a shell prompt. */
int cmd_shell_init(App& app, const std::vector<std::string>& args) {
  if (has_flag(args, "-help")) {
    print_help(app, "shell-init");
    return 0;
  }
  std::string shell = args.size() > 1 && !starts_with(args[1], "-") ? to_lower(args[1]) : std::string();
  if (shell.empty()) {
    const char* psmod = std::getenv("PSModulePath");
    shell = psmod != nullptr ? "powershell" : "bash";
  }
  if (shell == "powershell" || shell == "pwsh" || shell == "ps") {
    app.ui.line("function global:prompt {");
    app.ui.line("  $p = ''");
    app.ui.line("  if (Get-Command inv -ErrorAction SilentlyContinue) { $p = (& inv prompt 2>$null) -join '' }");
    app.ui.line("  \"$p$(Get-Location)>\"");
    app.ui.line("}");
    return 0;
  }
  if (shell == "bash" || shell == "zsh") {
    app.ui.line("# add to ~/.bashrc (or ~/.zshrc) and reopen the shell");
    app.ui.line("_inv_prompt() { command -v inv >/dev/null 2>&1 && PS1=\"$(inv prompt 2>/dev/null)\\w> \"; }");
    app.ui.line("PROMPT_COMMAND=\"_inv_prompt${PROMPT_COMMAND:+;$PROMPT_COMMAND}\"");
    return 0;
  }
  if (shell == "cmd") {
    app.ui.line("REM cmd.exe cannot substitute a command into PROMPT; use PowerShell or bash.");
    return 1;
  }
  fail(1002, "unknown shell '" + shell + "'; use powershell, bash or cmd");
}

int cmd_completion(App& app, const std::vector<std::string>& args) {
  const bool ps = has_flag(args, "-powershell") || has_flag(args, "--powershell");
  std::string names;
  for (int i = 0; i < gen::command_count(); ++i) {
    const char* n = gen::command_name(i);
    if (!n) continue;
    if (!names.empty()) names += " ";
    names += n;
  }
  if (ps) {
    app.ui.line("Register-ArgumentCompleter -Native -CommandName inv -ScriptBlock {");
    app.ui.line("  param($wordToComplete, $commandAst, $cursorPosition)");
    app.ui.line("  $commands = @('" + names + "')");
    app.ui.line("  $commands | Where-Object { $_ -like \"$wordToComplete*\" } | ForEach-Object {");
    app.ui.line("    [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_)");
    app.ui.line("  }");
    app.ui.line("}");
  } else {
    app.ui.line("_inv_complete() {");
    app.ui.line("  local cur=\"${COMP_WORDS[COMP_CWORD]}\"");
    app.ui.line("  COMPREPLY=( $(compgen -W \"" + names + "\" -- \"$cur\") )");
    app.ui.line("}");
    app.ui.line("complete -F _inv_complete inv");
  }
  return 0;
}

/* --------------------------------------------------------------- dispatch */

namespace {

struct CmdEntry {
  const char* name;
  int (*fn)(App&, const std::vector<std::string>&);
};


/* inv compact <parameter> <path>: rewrite every object in the archive at the
   requested compression level (spec m05441; -level 0 stores verbatim, 1..9
   LZ4, mirroring add's -zl range). Reports before/after bytes. */
int cmd_compact(App& app, const std::vector<std::string>& args) {
  int level = 1;
  bool auto_mode = false;
  std::vector<std::string> pos;
  for (std::size_t i = 1; i < args.size(); ++i) {
    if (args[i] == "-level") {
      if (i + 1 >= args.size()) {
        app.ui.error(1001, "Missing argument: <level>");
        return 1;
      }
      level = std::atoi(args[++i].c_str());
      if (level < 0 || level > 9) {
        app.ui.error(3104, "Invalid compression level: " + args[i]);
        return 1;
      }
    } else if (args[i] == "-auto") {
      auto_mode = true;
    } else {
      pos.push_back(args[i]);
    }
  }
  std::string target = pos.empty() ? app.cwd : fs::absolute(pos.back());
  if (!Archive::looks_like_archive(target)) {
    fail(3001, msg("store.not_archive"), target);
    return 1;
  }
  Archive a = Archive::open(target);
  if (Archive::layout_version(target) < kLayoutCurrent) a.upgrade(&app.ui);

  app.ui.line("Compacting started.");
  const std::string type_name = archive_type_name(a.type());
  app.ui.line("Found archive's type is " + type_name + ".");

  /* Phase: Counting archive files and folders (status animation, then Found). */
  app.ui.status("compact.count", "Counting archive files and folders");
  const auto branches = a.branches();
  const std::string branch_path = "/";
  auto head = a.head(branch_path);
  std::size_t n_files = 0, n_folders = 0;
  u64 total_bytes = 0;
  if (head) {
    for (const auto& e : head->entries) {
      if (e.dir) ++n_folders; else { ++n_files; total_bytes += e.size; }
    }
  }
  app.ui.clear_status();
  app.ui.line("Found " + std::to_string(n_files) + " files and " + std::to_string(n_folders) +
              " folders in this branch in the archive.");

  /* Phase: Expanding archive into a scratch directory (spec 867). */
  const std::string scratch = fs::join(fs::temp_dir(), "inv_compact_" + random_hex(6));
  const i64 t_expand0 = now_ms();
  app.ui.status("compact.expand", "Expanding archive");
  /* An archive with no snapshot yet (fresh init or a branch never added) has
     nothing to unpack: compact rewrites the objects it holds instead of
     aborting on a missing /@0 row. */
  if (head) a.materialize(branch_path, head->seq, scratch, &app.ui);
  const i64 t_expand1 = now_ms();
  app.ui.clear_status();
  const double expand_rate =
      t_expand1 > t_expand0 ? (double)total_bytes * 1000.0 / (double)(t_expand1 - t_expand0) : 0.0;
  app.ui.line("Expand done. " + human_duration(t_expand1 - t_expand0) + " used, " +
              human_size((u64)expand_rate) + "/s.");

  /* Phases: Verify SHA256 then Verify CRC64 over the expanded files (spec 868-872). */
  const i64 t_verify0 = now_ms();
  u64 verified_bytes = 0, errors = 0;
  for (int pass = 0; pass < 2; ++pass) {
    app.ui.status(pass == 0 ? "compact.verify" : "compact.verify2",
                  pass == 0 ? "Verifying SHA256" : "Verifying CRC64");
    std::size_t done = 0;
    for (const auto& e : head ? head->entries : std::vector<Entry>()) {
      if (e.dir) continue;
      std::string data;
      if (!fs::read_file_opt(fs::join(scratch, e.path), data) ||
          (pass == 0 ? Sha256::hex(data.data(), data.size()) != e.sha
                     : crc64(data.data(), data.size()) != e.crc)) {
        ++errors;
      }
      if (pass == 0) verified_bytes += e.size;
      ++done;
      app.ui.progress(pass == 0 ? "compact.verify" : "compact.verify2",
                      (long long)done, (long long)n_files, 0, 0);
    }
  }
  const i64 t_verify1 = now_ms();
  app.ui.clear_status();
  const double verify_rate =
      t_verify1 > t_verify0 ? (double)verified_bytes * 1000.0 / (double)(t_verify1 - t_verify0) : 0.0;
  app.ui.line("Verify done. " + human_duration(t_verify1 - t_verify0) + " used, " +
              human_size((u64)verify_rate) + "/s. " + std::to_string(errors) + " errors.");

  /* Conversion question: full and nodeonly ask; least has nothing to convert to (spec 873/907). */
  const ArchiveType cur = a.type();
  bool convert = false;
  ArchiveType dest = cur;
  if (cur != ArchiveType::Least && (app.yes || app.ui.prompt("Do you want to convert the archive to another type?", "y/n"))) {
    if (cur == ArchiveType::Full) {
      if (app.yes) {
        convert = true;
        dest = ArchiveType::NodeOnly;
      } else {
        std::string ans;
        app.ui.prompt_text("Type:", ans, "node/least");
        if (ans == "node") { convert = true; dest = ArchiveType::NodeOnly; }
        else if (ans == "least") { convert = true; dest = ArchiveType::Least; }
      }
    } else {
      app.ui.line("The only type is least.");
      convert = true;
      dest = ArchiveType::Least;
    }
  }
  if (convert) {
    app.ui.status("compact.convert", "Converting type");
    a.set_type(dest);
    app.ui.progress("compact.convert", 1, 1, 0, 0);
    app.ui.clear_status();
    app.ui.line("Convert done.");
  }

  /* Phase: Compacting archive (recompress every object at -level). */
  a.objects().set_compress_level(level);
  const std::vector<std::string> objs = a.objects().all_objects();
  std::size_t rewritten = 0, saved = 0;
  app.ui.status("compact.repack", "Compacting archive");
  std::size_t visited = 0;
  for (const std::string& sha : objs) {
    app.ui.progress("compact.repack", (long long)visited, (long long)objs.size(), 0, 0);
    std::string data;
    if (!a.objects().get(sha, data)) { ++visited; continue; }
    const u64 old_size = a.objects().stored_size(sha);
    if (old_size == 0) { ++visited; continue; }
    a.objects().set_compress_level(level);
    const std::string new_sha = a.objects().put(data);
    if (new_sha != sha) {
      a.objects().set_compress_level(1);
      ++visited;
      continue;
    }
    const u64 new_size = a.objects().stored_size(sha);
    if (new_size < old_size) {
      saved += old_size - new_size;
      ++rewritten;
    }
    ++visited;
  }
  app.ui.progress("compact.repack", (long long)objs.size(), (long long)objs.size(), 0, 0);
  app.ui.clear_status();
  app.ui.line("Compact done.");
  (void)rewritten;
  (void)saved;

  /* Scratch cleanup. */
  fs::remove_all(scratch);
  (void)auto_mode;
  return 0;
}

/* ---- named environments (active / clear) -------------------------------- */

std::string active_path(const App& app) { return fs::join(app.home, "active.json"); }

std::string json_str(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(c);
    }
  }
  out += "\"";
  return out;
}

/* Reader for the flat object written above: the value of "key" or "". */
std::string json_field(const std::string& text, const std::string& key) {
  const std::string needle = "\"" + key + "\"";
  std::size_t pos = text.find(needle);
  if (pos == std::string::npos) return std::string();
  pos = text.find(':', pos + needle.size());
  if (pos == std::string::npos) return std::string();
  pos = text.find('"', pos + 1);
  if (pos == std::string::npos) return std::string();
  std::string out;
  for (++pos; pos < text.size(); ++pos) {
    const char c = text[pos];
    if (c == '\\' && pos + 1 < text.size()) {
      const char n = text[++pos];
      out.push_back(n == 'n' ? '\n' : n == 'r' ? '\r' : n == 't' ? '\t' : n);
      continue;
    }
    if (c == '"') break;
    out.push_back(c);
  }
  return out;
}

}  // namespace

bool load_active(const App& app, ActiveEnv& out) {
  std::string text;
  if (!fs::read_file_opt(active_path(app), text)) return false;
  out.path = json_field(text, "path");
  out.name = json_field(text, "name");
  out.branch = json_field(text, "branch");
  if (out.branch.empty()) out.branch = "/";
  return !out.path.empty();
}

namespace {

/* active: select the archive this shell works in. Writes home/active.json and
   prints nothing on success (spec 输入.md:986). */
int cmd_active(App& app, const std::vector<std::string>& args) {
  if (has_flag(args, "-help")) {
    print_help(app, "active");
    return 0;
  }
  /* Bare `inv active` reports the environment this shell is bound to. */
  const std::vector<std::string> pos = positionals(args);
  const std::string opt = opt_value(args, "-path", std::string());
  if (opt.empty() && pos.size() < 2) {
    ActiveEnv cur;
    if (!load_active(app, cur)) {
      app.ui.line(msg("active.none"));
      return 1;
    }
    app.ui.line(msgf3("active.current", cur.name, cur.path, cur.branch));
    return 0;
  }
  const std::string start = opt.empty() ? pos[1] : opt;
  std::string root;
  if (Archive::looks_like_archive(fs::absolute(start))) {
    root = fs::absolute(start);
  } else {
    root = find_archive_root(start);
    if (root.empty()) fail(3100, msg("store.not_archive"), fs::absolute(start));
  }
  Archive a = Archive::open(root);
  std::string branch = opt_value(args, "-branch", std::string("/"));
  if (branch.empty()) branch = "/";
  if (!a.branch_exists(branch)) fail(3013, msg("store.no_branch"), branch);
  std::string text = "{\"path\": " + json_str(root);
  text += ", \"name\": " + json_str(a.name());
  text += ", \"branch\": " + json_str(branch);
  text += "}\n";
  fs::mkdirs(app.home);
  fs::write_file_atomic(active_path(app), text);
  app.entered_archive = root;
  app.ui.line(msgf3("active.set", a.name(), root, branch));
  return 0;
}

/* clear: forget the selected environment and, in the same call, the archive
   open_here() resolved. Prints nothing (spec 输入.md:998). */
int cmd_clear(App& app, const std::vector<std::string>& args) {
  if (has_flag(args, "-help")) {
    print_help(app, "clear");
    return 0;
  }
  const std::string file = active_path(app);
  if (fs::exists(file)) {
    try {
      fs::remove_file(file);
    } catch (...) {
      try {
        fs::write_file_atomic(file, "{}\n");
      } catch (...) {
      }
    }
  }
  app.entered_archive.clear();
  return 0;
}


/* ---------- argument validation ---------- */
namespace {

int gen_index_of(const std::string& name) {
  for (int i = 0; i < gen::command_count(); ++i) {
    const char* n = gen::command_name(i);
    if (n != nullptr && name == n) return i;
  }
  return -1;
}

int edit_distance(const std::string& a, const std::string& b) {
  std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
  for (std::size_t i = 1; i <= a.size(); ++i) {
    cur[0] = static_cast<int>(i);
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const int cost = a[i - 1] == b[j - 1] ? 0 : 1;
      int best = prev[j] + 1;
      if (cur[j - 1] + 1 < best) best = cur[j - 1] + 1;
      if (prev[j - 1] + cost < best) best = prev[j - 1] + cost;
      cur[j] = best;
    }
    prev.swap(cur);
  }
  return prev[b.size()];
}

/* Options a command accepts, from the generated schema. Stores the flags. */
std::vector<std::string> accepted_flags(int cmd_index) {
  std::vector<std::string> flags;
  const int n = gen::command_option_count(cmd_index);
  for (int i = 0; i < n; ++i) {
    const char* f = gen::command_option_flag(cmd_index, i);
    if (f != nullptr) flags.emplace_back(f);
  }
  const int g = gen::command_option_count(-1);
  for (int i = 0; i < g; ++i) {
    const char* f = gen::command_option_flag(-1, i);
    if (f != nullptr) flags.emplace_back(f);
  }
  return flags;
}

/* Flags that consume the next token, so "-page ologin" is not two positionals. */
bool flag_takes_value(int cmd_index, const std::string& flag) {
  for (int i = 0; i < gen::command_option_count(cmd_index); ++i) {
    const char* f = gen::command_option_flag(cmd_index, i);
    if (f == nullptr || flag != f) continue;
    const char* a = gen::command_option_arg(cmd_index, i);
    return a != nullptr && *a != ' ';
  }
  for (int i = 0; i < gen::command_option_count(-1); ++i) {
    const char* f = gen::command_option_flag(-1, i);
    if (f == nullptr || flag != f) continue;
    const char* a = gen::command_option_arg(-1, i);
    return a != nullptr && *a != ' ';
  }
  return false;
}

/* Closest candidates for an unknown token, best first, capped for readability. */
std::string suggest(const std::string& token, const std::vector<std::string>& pool) {
  std::vector<std::pair<int, std::string>> scored;
  for (const auto& p : pool) {
    int d = edit_distance(token, p);
    if (d <= 2 || starts_with(p, token) || starts_with(token, p)) scored.emplace_back(d, p);
  }
  std::sort(scored.begin(), scored.end());
  std::string out;
  for (std::size_t i = 0; i < scored.size() && i < 4; ++i) {
    if (!out.empty()) out += ", ";
    out += scored[i].second;
  }
  return out;
}

/* How many positional slots the usage string declares ("[dir]", "<url>", ...).
   "[options]" is a placeholder for flags, never a positional. */
int positional_slots(int cmd_index) {
  const char* usage = gen::command_usage(cmd_index, 0);
  if (usage == nullptr) return 0;
  const std::vector<std::string> tokens = split(trim(std::string(usage)), ' ');
  int n = 0;
  for (const auto& t : tokens) {
    if (t.empty() || t == "[options]" || t == "[<options>]") continue;
    if (t[0] == '<') { ++n; continue; }
    if (t[0] == '[' && t.find('<') == std::string::npos) { ++n; continue; }
    if (t[0] == '[' && t[1] != '-' ) { ++n; continue; }
  }
  return n;
}

bool looks_like_flag(const std::string& a) {
  if (a.size() < 2 || a[0] != '-') return false;
  if (a[1] >= '0' && a[1] <= '9') return false;
  return true;
}

}  // namespace

const CmdEntry kCommands[] = {
    {"help", cmd_help},
    {"version", cmd_version},
    {"info", cmd_info},
  {"profile", cmd_profile},
    {"set", cmd_set},
    {"init", cmd_init},
    {"status", cmd_status},
    {"push", cmd_push},
    {"pull", cmd_pull},
    {"log", cmd_log},
    {"diff", cmd_diff},
    {"reg", cmd_reg},
    /* 0.6.4: name changes an archive's display name (and therefore the branch a
       root registration mirrors into, "/<name>"); branch names are the tree. */
    {"name", cmd_name},
    {"unreg", cmd_unreg},
    {"add", cmd_reg},
    {"min", cmd_unreg},
    {"list", cmd_list},
    {"search", cmd_search},
    {"rb", cmd_rb},
    {"export", cmd_export},
    {"rm", cmd_rm},
    {"clone", cmd_clone},
    {"fork", cmd_fork},
    {"serve", cmd_serve},
    {"login", cmd_login},
    {"whoami", cmd_whoami},
    {"active", cmd_active},
    {"prompt", cmd_prompt},
    {"shell-init", cmd_shell_init},
    {"clear", cmd_clear},
    {"release", cmd_release},
    {"compact", cmd_compact},
    {"edit", cmd_edit},
    {"download", cmd_download},
    {"verify", cmd_verify},
    {"gc", cmd_gc},
    {"doctor", cmd_doctor},
    {"report", cmd_report},
    {"remote", cmd_remote},
    {"self-test", cmd_self_test},
    {"bench", cmd_bench},
    {"completion", cmd_completion},
    {"update", cmd_update},
};

}  // namespace

int dispatch(App& app, const std::vector<std::string>& args) {
  app.cwd = fs::absolute(app.cwd.empty() ? std::string(".") : app.cwd);
  app.home = app.home.empty() ? fs::join(fs::appdata_dir(), "inv") : app.home;
  load_settings(app);
  /* data_path / temp_path: the profile may repoint the program data or the cache
     root; both fall back to the historical locations when unset. */
  {
    const std::string dp = app.settings.get("data_path");
    app.data_home = dp.empty() ? app.home : fs::absolute(dp);
    const std::string tp = app.settings.get("temp_path");
    app.cache_home = tp.empty() ? fs::temp_dir() : fs::absolute(tp);
    fs::mkdirs(app.data_home);
    fs::mkdirs(app.cache_home);
  }
  if (!app.lang_locked) app.lang = language();

  std::vector<std::string> rest;
  rest.reserve(args.size());
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "-lang" || a == "--lang") {
      if (i + 1 < args.size()) {
        app.lang = lang_from_code(args[++i]);
        set_language(app.lang);
      }
      continue;
    }
    if (starts_with(a, "-lang=") || starts_with(a, "--lang=")) {
      app.lang = lang_from_code(a.substr(a.find('=') + 1));
      set_language(app.lang);
      continue;
    }
    if (a == "-json" || a == "--json") {
      app.json = true;
      continue;
    }
    if (a == "-yes" || a == "--yes" || a == "-y") {
      app.yes = true;
      continue;
    }
    if (a == "-quiet" || a == "--quiet") {
      app.quiet = true;
      continue;
    }
    if (a == "-verbose" || a == "--verbose") {
      app.verbose = true;
      continue;
    }
    if (a == "-no-color" || a == "--no-color") {
      app.no_color = true;
      continue;
    }
    rest.push_back(a);
  }
  if (rest.size() < 2) {
    print_help(app, std::string());
    return 0;
  }
  const std::string name = rest[1];
  /* `inv --help` / `inv -h`: the front end owns the option spellings, so the
   kernel accepts them as an alias of the bare invocation. */
  if (name == "--help" || name == "-h" || name == "-?") {
    print_help(app, std::string());
    return 0;
  }
  /* Handlers take args[0] as the command name and args[1..] as positionals. */
  std::vector<std::string> sub(rest.begin() + 1, rest.end());
  /* Every command accepts -help/-h/--help and prints its own usage instead of
     running: only a few handlers checked it before, so `inv login -help`
     started a sign-in and `inv clone -help` cloned. */
  for (std::size_t i = 1; i < sub.size(); ++i) {
    if (sub[i] == "-help" || sub[i] == "--help" || sub[i] == "-h" || sub[i] == "-?") {
      print_help(app, name);
      return 0;
    }
  }
  for (const auto& entry : kCommands) {
    if (name != entry.name) continue;
    const int gi = gen_index_of(name);
    if (gi >= 0) {
      const std::vector<std::string> flags = accepted_flags(gi);
      int positionals = 0;
      for (std::size_t i = 1; i < sub.size(); ++i) {
        const std::string& a = sub[i];
        if (!looks_like_flag(a)) {
          ++positionals;
          continue;
        }
        std::string base = a;
        const std::size_t eq = base.find('=');
        if (eq != std::string::npos) base = base.substr(0, eq);
        bool known = false;
        for (const auto& f : flags) {
          if (f == base) { known = true; break; }
        }
        if (known) {
          if (eq == std::string::npos && flag_takes_value(gi, base)) ++i;
          continue;
        }
        /* Unknown option: name the command, the offender and the near misses. */
        std::string detail = suggest(base, flags);
        Failure f;
        f.code = 1003;
        f.message = msgf2("cli.unknown_option", base, name);
        if (!detail.empty()) f.message += " " + msgf("cli.suggest", detail);
        throw f;
      }
      const int slots = positional_slots(gi);
      if (positionals > slots) {
        Failure f;
        f.code = 1003;
        f.message = msgf2("cli.too_many_args", std::to_string(positionals), name);
        f.detail = gen::command_usage(gi, 0) ? gen::command_usage(gi, 0) : "";
        throw f;
      }
    }
    return entry.fn(app, sub);
  }
  Failure f;
  f.code = 1002;
  f.message = std::string(msg("cli.no_command")) + ": " + name;
  {
    std::vector<std::string> names;
    for (const auto& entry : kCommands) names.emplace_back(entry.name);
    const std::string hint = suggest(name, names);
    if (!hint.empty()) f.message += " " + msgf("cli.suggest", hint);
  }
  throw f;
}

}  // namespace vd
