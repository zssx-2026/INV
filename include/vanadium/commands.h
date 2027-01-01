#pragma once
#include <map>
#include <string>
#include <vector>
#include "core.h"
#include "store.h"
#include "i18n.h"
#include "settings.h"
#include "ui.h"

namespace vd {

struct App {
  std::string home;          /* %APPDATA%/inv (program data / cache root) */
  std::string data_home;     /* resolved data_path (settings or default) */
  std::string cache_home;    /* resolved temp_path (settings or %TEMP%) */
  std::string cwd;
  Lang lang = LANG_EN;
  bool lang_locked = false;  /* -lang / vd_create wins over the stored setting */
  Emitter ui;
  Settings settings;
  bool json = false;
  bool yes = false;          /* -yes / --yes skip prompts */
  bool quiet = false;
  bool verbose = false;      /* -verbose extra diagnostics */
  bool no_color = false;
  std::string entered_archive; /* archive resolved by open_here() for this run */
};

/* argv[0] is "inv"; argv[1] is the command. */
int dispatch(App& app, const std::vector<std::string>& args);

/* helpers shared by commands */
std::string need_arg(const std::vector<std::string>& args, std::size_t i, const char* name);
/* Positional tokens of a command line with options (and their values) removed;
   the command name stays at index 0. */
std::vector<std::string> positionals(const std::vector<std::string>& args);
std::string opt_value(const std::vector<std::string>& args, const std::string& key,
                      const std::string& def = {});
bool has_flag(const std::vector<std::string>& args, const std::string& flag);
void print_help(App& app, const std::string& command);

/* 1.11.0: line attribution, shared by "inv blame" and the serve API. */
struct BlameLine {
  i64 seq = 0;
  std::string sha;
  std::string message;
  std::string text;
};
/* Fills <out> with one entry per line of <path> at <seq> of <branch>. Returns
   false when the path is not a file of that snapshot. */
bool blame_lines(Archive& a, const std::string& branch, i64 seq, const std::string& path,
                 std::vector<BlameLine>& out);

/* Unified patch text (head -> disk, or @from -> @to) for paths matching <glob>;
   an empty glob means every path. */
std::string working_tree_patch(Archive& a, const std::string& branch, const std::string& glob);
std::string snapshot_patch(Archive& a, const std::string& branch, i64 from, i64 to,
                           const std::string& glob);

/* 2.16.0: where each branch forked from. A branch root snapshot carries no
   parent pointer, so the fork point is the snapshot of another branch whose
   tree (path -> blob sha) is identical to this branch's first snapshot. */
struct BranchFork {
  std::string branch; /* parent branch path: "/" for main, else /branches/<name> */
  i64 seq = 0;        /* the parent's snapshot with that tree */
  i64 root_seq = 0;   /* this branch's own first snapshot */
  bool found = false;
};
std::map<std::string, BranchFork> branch_forks(const Archive& a);
/* Display name of a branch path: "/" -> "main", "/branches/x" -> "x". */
std::string branch_label(const std::string& path);

/* Individual commands, one translation unit per family under src/commands. */
int cmd_help(App&, const std::vector<std::string>&);
int cmd_version(App&, const std::vector<std::string>&);
int cmd_info(App&, const std::vector<std::string>&);
int cmd_set(App&, const std::vector<std::string>&);
int cmd_init(App&, const std::vector<std::string>&);
int cmd_status(App&, const std::vector<std::string>&);
int cmd_push(App&, const std::vector<std::string>&);
int cmd_pull(App&, const std::vector<std::string>&);
int cmd_log(App&, const std::vector<std::string>&);
int cmd_diff(App&, const std::vector<std::string>&);
int cmd_merge(App&, const std::vector<std::string>&);
int cmd_cherry_pick(App&, const std::vector<std::string>&);
int cmd_revert(App&, const std::vector<std::string>&);
int cmd_restore(App&, const std::vector<std::string>&);
int cmd_blame(App&, const std::vector<std::string>&);
int cmd_reg(App&, const std::vector<std::string>&);
int cmd_name(App&, const std::vector<std::string>&);
int cmd_unreg(App&, const std::vector<std::string>&);
int cmd_list(App&, const std::vector<std::string>&);
int cmd_search(App&, const std::vector<std::string>&);
int cmd_grep(App&, const std::vector<std::string>&);
int cmd_rb(App&, const std::vector<std::string>&);
int cmd_export(App&, const std::vector<std::string>&);
int cmd_tag(App&, const std::vector<std::string>&);
int cmd_snapshot(App&, const std::vector<std::string>&);
int cmd_ignore(App&, const std::vector<std::string>&);
int cmd_rm(App&, const std::vector<std::string>&);
int cmd_clone(App&, const std::vector<std::string>&);
int cmd_fork(App&, const std::vector<std::string>&);
int cmd_serve(App&, const std::vector<std::string>&);
int cmd_cdn(App&, const std::vector<std::string>&);
int cmd_login(App&, const std::vector<std::string>&);
int cmd_whoami(App&, const std::vector<std::string>&);
int cmd_prompt(App&, const std::vector<std::string>&);
int cmd_shell_init(App&, const std::vector<std::string>&);
int cmd_release(App&, const std::vector<std::string>&);
int cmd_edit(App&, const std::vector<std::string>&);
int cmd_download(App&, const std::vector<std::string>&);
int cmd_verify(App&, const std::vector<std::string>&);
int cmd_gc(App&, const std::vector<std::string>&);
int cmd_doctor(App&, const std::vector<std::string>&);
int cmd_stats(App&, const std::vector<std::string>&);
int cmd_report(App&, const std::vector<std::string>&);
int cmd_remote(App&, const std::vector<std::string>&);
int cmd_self_test(App&, const std::vector<std::string>&);
int cmd_bench(App&, const std::vector<std::string>&);
int cmd_completion(App&, const std::vector<std::string>&);
int cmd_update(App& app, const std::vector<std::string>& args);
int cmd_active(App&, const std::vector<std::string>&);
int cmd_clear(App&, const std::vector<std::string>&);

/* Environment selected with "inv active" (stored in home/active.json). */
struct ActiveEnv {
  std::string path;
  std::string name;
  std::string branch;
};
bool load_active(const App& app, ActiveEnv& out);

}  // namespace vd
