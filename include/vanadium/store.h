#pragma once
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "core.h"

namespace vd {

enum class ArchiveType { Full, NodeOnly, Least };
const char* archive_type_name(ArchiveType t);
ArchiveType archive_type_parse(const std::string& s);

struct Entry {
  std::string path;      /* archive-relative, '/'-separated, no leading slash */
  bool dir = false;
  u64 size = 0;
  std::string sha;       /* sha256 hex of content (dirs: empty) */
  u64 crc = 0;
  i64 mtime = 0;
  u32 mode = 0644;
};

struct Snapshot {
  i64 seq = 0;
  std::string branch;
  i64 time_ms = 0;
  std::string message;
  std::string parent_sha;   /* snapshot id of parent commit */
  std::string id;           /* sha256 of canonical snapshot body */
  std::vector<Entry> entries;
};

/* Archive layout version (spec: every archive byte lives under <root>/.inv).
   v1 = the flat layout shipped up to 0.5.x (meta.json, objects/, branches/,
        history.jsonl, head.json straight in <root>); it is still read and is
        migrated in place on first open by upgrade().
   v2 = the .inv layout: <root>/.inv/{meta.json,objects,branches,history.jsonl,
        head.json}. Archives from 0.5.0 snapshot 3 on are opened as v2 and
        upgraded to the current writer when their layout version is older. */
constexpr int kLayoutCurrent = 2;

/* A tag names one snapshot of one branch ("inv tag v1 @3"). Tags live in
   meta.json under "tags" and survive compaction and gc. */
struct TagRef {
  std::string branch;
  i64 seq = 0;
};

struct BranchInfo {
  std::string id;
  std::string path;      /* canonical: /branches/a/b */
  std::string name;
  std::string parent;
  i64 created_ms = 0;
  i64 head_seq = 0;
  bool is_node = false;
  std::vector<std::string> children;
  bool system = false;
};

class ObjectStore {
 public:
  ObjectStore() = default;
  explicit ObjectStore(std::string root);
  std::string put(const std::string& data);
  /* Compact knob (inv compact -level): 0 = store bytes verbatim when smaller,
     1..9 = LZ4 recompress. Default 1 keeps historical behavior. */
  void set_compress_level(int level) { compress_level_ = level; }
  int compress_level() const { return compress_level_; }
  std::string put_file(const std::string& path, u64* size_out = nullptr);
  bool get(const std::string& sha, std::string& out) const;
  bool has(const std::string& sha) const;
  u64 stored_size(const std::string& sha) const;
  std::string object_path(const std::string& sha) const;
  /* Pre-v2 flat layout location (<root>/objects/ab/cd/<sha>); empty when the
     store already is the flat archive root. */
  std::string legacy_object_path(const std::string& sha) const;
  std::vector<std::string> all_objects() const;
  void erase(const std::string& sha);
  void gc(const std::set<std::string>& live);
  u64 total_bytes() const;

 private:
  std::string root_;
  int compress_level_ = 1;
};

class Archive {
 public:
  static bool looks_like_archive(const std::string& root);
  /* "<root>/.inv" — where every archive byte lives since layout v2. */
  static std::string data_dir(const std::string& root);
  static Archive create(const std::string& root, const std::string& name, ArchiveType type);
  static Archive open(const std::string& root);
  /* Layout version on disk: v2 when the archive lives in .inv, else v1 (legacy
     flat layout) or 0 when this is not an archive at all. */
  static int layout_version(const std::string& root);
  /* Migrates a v1/lower-layout archive in place to kLayoutCurrent. Emits the
     spec banner ("Updating archive" + animated dots, then "Update done.") when
     ui is not null. Returns the number of files moved. */
  int upgrade(class Emitter* ui = nullptr);
  std::string data_root() const { return fs::join(root_, ".inv"); }

  const std::string& root() const { return root_; }
  const std::string& name() const { return name_; }
  const std::string& id() const { return archive_id_; }
  i64 created_ms() const { return created_ms_; }
  ArchiveType type() const { return type_; }
  void set_type(ArchiveType t);
  void set_name(const std::string& name);
  ObjectStore& objects() { return objects_; }
  const ObjectStore& objects() const { return objects_; }

  std::vector<BranchInfo> branches() const;
  std::optional<BranchInfo> find(const std::string& path) const;
  bool branch_exists(const std::string& path) const;
  BranchInfo create_branch(const std::string& path, const std::string& name);
  void remove_branch(const std::string& path, bool recursive);

  /* Snapshots */
  std::optional<Snapshot> head(const std::string& path) const;
  std::optional<Snapshot> snapshot_at(const std::string& path, i64 seq) const;
  /* Drop one historical snapshot (the head stays); returns false when the
     branch or the sequence does not exist. */
  bool remove_snapshot(const std::string& path, i64 seq);
  std::vector<Snapshot> history(const std::string& path, std::size_t limit = 0) const;
  std::string commit(const std::string& path, const std::vector<Entry>& entries,
                     const std::string& message);
  /* 0.6.4: commit <entries> to <path>. Entries that come from a directory
     scan also carry "dir" (the working directory they were read from); the
     commit remembers "dir" so a later scan_working_tree(<dir>) diffs against
     this commit - the commit paths are relative to <path>, which for a
     sub-directory workspace is not what the scan of <dir> produces. */
  std::string commit(const std::string& path, const std::vector<Entry>& entries,
                     const std::string& message, const std::string& dir);

  /* Materialize a snapshot into a directory (rollback/compact/clone).
     phase is the progress event name the shell renders a bar for. */
  void materialize(const std::string& path, i64 seq, const std::string& target,
                   class Emitter* ui, const char* phase = "materialize");

  /* Diff working directory against head; returns entries to add/update/delete.
     When non-null, *added receives the paths that are new since head (the rest
     of the returned entries are modifications of known files). */
  std::vector<Entry> scan_working_tree(const std::string& root,
                                       std::vector<std::string>* deleted,
                                       std::set<std::string>* added = nullptr);

  /* Tags */
  std::map<std::string, TagRef> tags() const { return tags_; }
  std::optional<TagRef> tag(const std::string& name) const;
  /* Create or move a tag; returns false when it already points elsewhere and
     move is false. */
  bool set_tag(const std::string& name, const std::string& branch, i64 seq, bool move);
  bool remove_tag(const std::string& name);
  /* Names pointing at one snapshot, sorted, for "inv log -tags". */
  std::vector<std::string> tags_at(const std::string& branch, i64 seq) const;

  void save_meta();
  void reload();

 private:
  std::string meta_path() const;
  std::string branch_dir(const std::string& id) const;

  std::string root_;
  std::string name_;
  ArchiveType type_ = ArchiveType::NodeOnly;
  std::string archive_id_;
  i64 created_ms_ = 0;
  std::vector<BranchInfo> branches_;
  ObjectStore objects_;
  bool root_matches_cache(const std::string& base) const;
  Snapshot cached_snapshot() const;
  /* 0.6.4: entries of the working tree committed last by commit_working_tree. */
  std::vector<Entry> cached_working_tree;
  std::string cached_working_tree_root;
  std::string cached_snapshot_path;
  /* 0.6.4: directory each branch was committed from and the committed entries
     per branch; together they form the diff baseline (see committed_tree). */
  std::map<std::string, std::string> commit_dirs_;
  std::map<std::string, std::vector<Entry>> cached_entries_;
  std::map<std::string, TagRef> tags_;
  static bool same_dir(const std::string& a, const std::string& b);
  static std::string rel_under(const std::string& base, const std::string& dir);
  std::vector<Entry> committed_tree(const std::string& base, const std::string& base_branch,
                                    bool* exact) const;
  std::vector<Entry> cached_entries_for(const std::string& branch) const;
  Json extra_;
};

}  // namespace vd
