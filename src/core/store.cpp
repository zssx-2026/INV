#include "vanadium/store.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "vanadium/core.h"
#include "vanadium/crypto.h"
#include "vanadium/gen.h"
#include "vanadium/i18n.h"
#include "vanadium/ui.h"

namespace vd {
namespace {

constexpr const char* kMetaFile = "meta.json";
/* Layout v2: every archive byte lives in <root>/.inv (spec). */
constexpr const char* kInvDirName = ".inv";
constexpr int kLayoutVersion = 2;
/* v0.1.0 archives were written as invar.json; keep reading them. */
constexpr const char* kLegacyMetaFile = "invar.json";
constexpr const char* kObjectsDir = "objects";
constexpr const char* kBranchesDir = "branches";
constexpr const char* kHistoryFile = "history.jsonl";
constexpr const char* kHeadFile = "head.json";
constexpr u32 kObjectMagic = 0x315A5649u; /* "IVZ1" little endian */
constexpr u32 kObjectMagicRaw = 0x305A5649u; /* "IVZ0" little endian: stored raw */

/* ".invignore": one glob per line, "!" re-includes, "#" comments. A pattern
   without a slash matches any path segment (so "build" covers "src/build");
   one with a slash matches the whole relative path; a trailing slash means
   directories only. */
struct IgnoreRules {
  std::vector<std::string> patterns;
  bool empty() const { return patterns.empty(); }
};

IgnoreRules load_invignore(const std::string& base) {
  IgnoreRules rules;
  std::string text;
  if (!fs::read_file_opt(fs::join(base, ".invignore"), text)) return rules;
  std::size_t start = 0;
  while (start <= text.size()) {
    std::size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(start, end - start);
    start = end + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
      line.pop_back();
    std::size_t lead = 0;
    while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
    line = line.substr(lead);
    if (line.empty() || line[0] == '#') continue;
    rules.patterns.push_back(line);
  }
  return rules;
}

bool invignore_hit(const IgnoreRules& rules, const std::string& rel, bool dir) {
  if (rules.empty() || rel.empty()) return false;
  bool ignored = false;
  for (const auto& raw : rules.patterns) {
    bool negate = false;
    std::string pat = raw;
    if (!pat.empty() && pat[0] == '!') {
      negate = true;
      pat = pat.substr(1);
    }
    if (pat.empty()) continue;
    const bool dir_only = pat.back() == '/';
    if (dir_only) pat.pop_back();
    if (pat.empty()) continue;
    if (dir_only && !dir) continue;
    bool hit = false;
    if (pat.find('/') != std::string::npos) {
      const std::string bare = pat[0] == '/' ? pat.substr(1) : pat;
      hit = gen::glob_match(bare, rel);
    } else {
      /* Any segment of the path, so a directory pattern also covers its
         files ("build" hides "build/x.o"). */
      std::size_t pos = 0;
      while (pos <= rel.size()) {
        std::size_t slash = rel.find('/', pos);
        if (slash == std::string::npos) slash = rel.size();
        const std::string seg = rel.substr(pos, slash - pos);
        if (!seg.empty() && gen::glob_match(pat, seg)) {
          hit = true;
          break;
        }
        if (slash == rel.size()) break;
        pos = slash + 1;
      }
    }
    if (!hit) continue;
    ignored = !negate;
  }
  return ignored;
}

std::string canonical_branch(const std::string& raw) {
  std::string s = trim(raw);
  if (s.empty() || s == "/" || s == "\\" || s == ".") return "/";
  std::replace(s.begin(), s.end(), '\\', '/');
  while (!s.empty() && s.front() == '/') s.erase(s.begin());
  while (!s.empty() && s.back() == '/') s.pop_back();
  if (s.empty()) return "/";
  return "/" + s;
}

std::string branch_name_from_path(const std::string& path) {
  if (path == "/") return "root";
  const std::size_t pos = path.find_last_of('/');
  return pos == std::string::npos ? path : path.substr(pos + 1);
}

Json entry_to_json(const Entry& e) {
  Json j = Json::object();
  j.set("path", Json(e.path));
  j.set("dir", Json(e.dir));
  j.set("size", Json(static_cast<i64>(e.size)));
  j.set("sha", Json(e.sha));
  j.set("crc", Json(static_cast<i64>(e.crc)));
  j.set("mtime", Json(e.mtime));
  j.set("mode", Json(static_cast<i64>(e.mode)));
  return j;
}

Entry entry_from_json(const Json& j) {
  Entry e;
  if (j.contains("path")) e.path = j["path"].as_string();
  if (j.contains("dir")) e.dir = j["dir"].as_bool();
  if (j.contains("size")) e.size = static_cast<u64>(j["size"].as_int());
  if (j.contains("sha")) e.sha = j["sha"].as_string();
  if (j.contains("crc")) e.crc = static_cast<u64>(j["crc"].as_int());
  if (j.contains("mtime")) e.mtime = j["mtime"].as_int();
  if (j.contains("mode")) e.mode = static_cast<u32>(j["mode"].as_int(0644));
  return e;
}

Json snapshot_body(const Snapshot& s) {
  Json j = Json::object();
  j.set("seq", Json(s.seq));
  j.set("branch", Json(s.branch));
  j.set("time", Json(s.time_ms));
  j.set("message", Json(s.message));
  j.set("parent", Json(s.parent_sha));
  Json arr = Json::array();
  for (const auto& e : s.entries) arr.push(entry_to_json(e));
  j.set("entries", arr);
  return j;
}

std::string snapshot_id(const Snapshot& s) {
  const std::string body = snapshot_body(s).dump(-1);
  return Sha256::hex(body.data(), body.size());
}

Snapshot snapshot_from_json(const Json& j) {
  Snapshot s;
  if (j.contains("seq")) s.seq = j["seq"].as_int();
  if (j.contains("branch")) s.branch = j["branch"].as_string();
  if (j.contains("time")) s.time_ms = j["time"].as_int();
  if (j.contains("message")) s.message = j["message"].as_string();
  if (j.contains("parent")) s.parent_sha = j["parent"].as_string();
  if (j.contains("id")) s.id = j["id"].as_string();
  if (j.contains("entries") && j["entries"].is_array()) {
    const Json& arr = j["entries"];
    s.entries.reserve(arr.size());
    for (std::size_t i = 0; i < arr.size(); ++i) s.entries.push_back(entry_from_json(arr[i]));
  }
  if (s.id.empty()) s.id = snapshot_id(s);
  return s;
}

Json branch_to_json(const BranchInfo& b) {
  Json j = Json::object();
  j.set("id", Json(b.id));
  j.set("path", Json(b.path));
  j.set("name", Json(b.name));
  j.set("parent", Json(b.parent));
  j.set("created", Json(b.created_ms));
  j.set("head_seq", Json(b.head_seq));
  j.set("is_node", Json(b.is_node));
  j.set("system", Json(b.system));
  Json kids = Json::array();
  for (const auto& c : b.children) kids.push(Json(c));
  j.set("children", kids);
  return j;
}

BranchInfo branch_from_json(const Json& j) {
  BranchInfo b;
  if (j.contains("id")) b.id = j["id"].as_string();
  if (j.contains("path")) b.path = canonical_branch(j["path"].as_string());
  if (j.contains("name")) b.name = j["name"].as_string();
  if (j.contains("parent")) b.parent = j["parent"].as_string();
  if (j.contains("created")) b.created_ms = j["created"].as_int();
  if (j.contains("head_seq")) b.head_seq = j["head_seq"].as_int();
  if (j.contains("is_node")) b.is_node = j["is_node"].as_bool();
  if (j.contains("system")) b.system = j["system"].as_bool();
  if (j.contains("children") && j["children"].is_array()) {
    const Json& arr = j["children"];
    for (std::size_t i = 0; i < arr.size(); ++i) b.children.push_back(arr[i].as_string());
  }
  if (b.name.empty()) b.name = branch_name_from_path(b.path);
  return b;
}

std::string encode_object(const std::string& raw, int level) {
  /* level 0 stores the bytes verbatim ("IVZ0" header) when that is not larger
     than the LZ4 block; level >= 1 forces LZ4 ("IVZ1"). Both decode paths are
     always available, so old and new objects interoperate. */
  const std::string comp = lz4_compress(raw.data(), raw.size());
  const bool use_raw = level <= 0 && raw.size() + 12 <= comp.size() + 12;
  std::string out;
  out.reserve((use_raw ? raw.size() : comp.size()) + 12);
  const u32 magic = use_raw ? kObjectMagicRaw : kObjectMagic;
  const u32 raw_len = static_cast<u32>(raw.size());
  const u32 comp_len = static_cast<u32>(use_raw ? raw.size() : comp.size());
  out.append(reinterpret_cast<const char*>(&magic), 4);
  out.append(reinterpret_cast<const char*>(&raw_len), 4);
  out.append(reinterpret_cast<const char*>(&comp_len), 4);
  out += use_raw ? raw : comp;
  return out;
}

bool decode_object(const std::string& blob, std::string& out) {
  if (blob.size() < 12) return false;
  u32 magic = 0, raw_len = 0, comp_len = 0;
  std::memcpy(&magic, blob.data(), 4);
  std::memcpy(&raw_len, blob.data() + 4, 4);
  std::memcpy(&comp_len, blob.data() + 8, 4);
  if (magic == kObjectMagicRaw) {
    if (comp_len != raw_len || blob.size() < 12 + comp_len) return false;
    out.assign(blob.data() + 12, comp_len);
    return true;
  }
  if (magic != kObjectMagic) return false;
  if (blob.size() < 12 + comp_len) return false;
  return lz4_decompress(blob.data() + 12, comp_len, out, raw_len);
}

#ifdef _WIN32
/* The .inv data dir hides itself so a workspace keeps looking clean. */
void hide_dir(const std::string& p) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, nullptr, 0);
  if (n <= 0) return;
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w.data(), n);
  while (!w.empty() && w.back() == L'\0') w.pop_back();
  const DWORD attrs = GetFileAttributesW(w.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) return;
  SetFileAttributesW(w.c_str(), attrs | FILE_ATTRIBUTE_HIDDEN);
}
#else
void hide_dir(const std::string&) {}
#endif

}  // namespace

const char* archive_type_name(ArchiveType t) {
  switch (t) {
    case ArchiveType::Full: return "full";
    case ArchiveType::Least: return "least";
    case ArchiveType::NodeOnly:
    default: return "nodeonly";
  }
}

ArchiveType archive_type_parse(const std::string& s) {
  const std::string v = to_lower(trim(s));
  if (v == "full" || v == "f") return ArchiveType::Full;
  if (v == "least" || v == "l") return ArchiveType::Least;
  return ArchiveType::NodeOnly;
}

/* -------------------------------------------------------------- ObjectStore */

ObjectStore::ObjectStore(std::string root) : root_(std::move(root)) {}

std::string ObjectStore::object_path(const std::string& sha) const {
  /* root_ is the archive data dir (<root>/.inv for layout v2). Objects written
     before the v2 layout live in the legacy flat <root>/objects; reads fall
     back there and upgrade() moves them on first open. */
  if (sha.size() < 4) return fs::join(fs::join(root_, kObjectsDir), sha);
  const std::string a = sha.substr(0, 2);
  const std::string b = sha.substr(2, 2);
  return fs::join(fs::join(fs::join(root_, kObjectsDir), a), fs::join(b, sha));
}

std::string ObjectStore::put(const std::string& data) {
  const std::string sha = Sha256::hex(data.data(), data.size());
  const std::string path = object_path(sha);
  if (fs::exists(path)) return sha;
  if (has(sha)) return sha;
  fs::mkdirs(fs::parent(path));
  fs::write_file_atomic(path, encode_object(data, compress_level_));
  return sha;
}

std::string ObjectStore::put_file(const std::string& path, u64* size_out) {
  std::string data = fs::read_file(path);
  if (size_out) *size_out = static_cast<u64>(data.size());
  return put(data);
}

/* Legacy flat layout: <root>/objects/../<sha> next to the data dir. Only exists
   for archives written before layout v2 (upgrade() moves those on first open). */
std::string ObjectStore::legacy_object_path(const std::string& sha) const {
  if (sha.size() < 4) return std::string();
  const std::string flat = fs::parent(root_);
  if (flat == root_) return std::string();
  const std::string a = sha.substr(0, 2);
  const std::string b = sha.substr(2, 2);
  return fs::join(fs::join(fs::join(flat, kObjectsDir), a), fs::join(b, sha));
}

bool ObjectStore::get(const std::string& sha, std::string& out) const {
  std::string blob;
  if (!fs::read_file_opt(object_path(sha), blob)) {
    const std::string legacy = legacy_object_path(sha);
    if (legacy.empty() || !fs::read_file_opt(legacy, blob)) return false;
  }
  return decode_object(blob, out);
}

bool ObjectStore::has(const std::string& sha) const {
  if (fs::is_file(object_path(sha))) return true;
  const std::string legacy = legacy_object_path(sha);
  return !legacy.empty() && fs::is_file(legacy);
}

u64 ObjectStore::stored_size(const std::string& sha) const {
  const std::string p = object_path(sha);
  if (fs::is_file(p)) return static_cast<u64>(fs::size(p));
  const std::string legacy = legacy_object_path(sha);
  if (!legacy.empty() && fs::is_file(legacy)) return static_cast<u64>(fs::size(legacy));
  return 0;
}

std::vector<std::string> ObjectStore::all_objects() const {
  std::vector<std::string> out;
  std::vector<std::string> bases = {fs::join(root_, kObjectsDir)};
  const std::string legacy = fs::parent(root_);
  if (!legacy.empty() && legacy != root_) bases.push_back(fs::join(legacy, kObjectsDir));
  for (const auto& base : bases) {
    if (!fs::is_dir(base)) continue;
    for (const auto& a : fs::list_dir(base)) {
      const std::string pa = fs::join(base, a);
      if (!fs::is_dir(pa)) continue;
      for (const auto& b : fs::list_dir(pa)) {
        const std::string pb = fs::join(pa, b);
        if (!fs::is_dir(pb)) continue;
        for (const auto& f : fs::list_dir(pb)) out.push_back(f);
      }
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

void ObjectStore::erase(const std::string& sha) {
  const std::string path = object_path(sha);
  if (fs::is_file(path)) fs::remove_file(path);
  const std::string legacy = legacy_object_path(sha);
  if (!legacy.empty() && fs::is_file(legacy)) fs::remove_file(legacy);
}

void ObjectStore::gc(const std::set<std::string>& live) {
  for (const auto& sha : all_objects()) {
    if (live.find(sha) == live.end()) erase(sha);
  }
}

u64 ObjectStore::total_bytes() const {
  u64 total = 0;
  for (const auto& sha : all_objects()) total += stored_size(sha);
  return total;
}

/* ------------------------------------------------------------------ Archive */

std::string Archive::data_dir(const std::string& root) { return fs::join(fs::absolute(root), kInvDirName); }

int Archive::layout_version(const std::string& root) {
  const std::string base = fs::absolute(root);
  if (fs::is_file(fs::join(fs::join(base, kInvDirName), kMetaFile))) return kLayoutVersion;
  if (fs::is_file(fs::join(base, kMetaFile))) return 1;
  if (fs::is_file(fs::join(base, kLegacyMetaFile))) return 1;
  return 0;
}

/* Moves the pre-v2 flat layout (meta.json, objects/, branches/, history.jsonl,
   head.json in <root>) into <root>/.inv. Idempotent: every step only runs while
   the new home is missing, and a half-done migration is completed on the next
   open. Objects are moved tree by tree so a large archive migrates without
   copying every object through memory. */
int Archive::upgrade(class Emitter* ui) {
  if (layout_version(root_) >= kLayoutCurrent) return 0;
  if (ui) {
    /* Spec banner: the shell animates the trailing dots on the status line. */
    ui->status("archive.update", "Updating archive");
    ui->clear_status();
    ui->line("Updating archive.", true);
  }
  const std::string dest = data_dir(root_);
  fs::mkdirs(dest);
  hide_dir(dest);
  int moved = 0;
  auto move_entry = [&](const std::string& name) {
    const std::string from = fs::join(root_, name);
    const std::string to = fs::join(dest, name);
    if (!fs::exists(from)) return;
    if (fs::exists(to)) return;
    fs::rename(from, to);
    ++moved;
  };
  move_entry(kObjectsDir);
  move_entry(kBranchesDir);
  move_entry(kMetaFile);
  move_entry(kLegacyMetaFile);
  move_entry(kHistoryFile);
  move_entry(kHeadFile);
  /* The meta document records the layout the archive is written in; older
     archives simply had no such key. */
  std::string text;
  const std::string meta = fs::join(dest, kMetaFile);
  if (fs::read_file_opt(meta, text)) {
    auto parsed = Json::try_parse(text);
    if (parsed && parsed->is_object()) {
      Json doc = *parsed;
      doc.set("layout", Json(kLayoutCurrent));
      fs::write_file_atomic(meta, doc.dump(2) + "\n");
    }
  }
  if (ui) {
    ui->line("Update done.", true);
    ui->clear_status();
  }
  return moved;
}

Archive Archive::create(const std::string& root, const std::string& name, ArchiveType type) {
  Archive a;
  a.root_ = fs::absolute(root);
  a.name_ = name.empty() ? fs::filename(a.root_) : name;
  a.type_ = type;
  a.created_ms_ = now_ms();
  fs::mkdirs(a.root_);
  /* Layout v2: the data dir is <root>/.inv and hides itself on Windows. */
  const std::string data_dir = fs::join(a.root_, kInvDirName);
  fs::mkdirs(data_dir);
  hide_dir(data_dir);
  fs::mkdirs(fs::join(data_dir, kObjectsDir));
  fs::mkdirs(fs::join(data_dir, kBranchesDir));
  a.archive_id_ = random_hex(16);
  a.objects_ = ObjectStore(data_dir);

  BranchInfo root_branch;
  root_branch.id = Sha256::hex("/", 1).substr(0, 12);
  root_branch.path = "/";
  root_branch.name = "root";
  root_branch.parent = "";
  root_branch.created_ms = a.created_ms_;
  root_branch.head_seq = 0;
  root_branch.is_node = true;
  root_branch.system = true;
  a.branches_.push_back(root_branch);
  fs::mkdirs(a.branch_dir(root_branch.id));
  a.save_meta();
  return a;
}

bool Archive::looks_like_archive(const std::string& root) {
  if (!fs::is_dir(root)) return false;
  /* Layout v2: everything in <root>/.inv. */
  const std::string data = fs::join(root, kInvDirName);
  if (fs::is_file(fs::join(data, kMetaFile)) &&
      (fs::is_dir(fs::join(data, kObjectsDir)) || fs::is_dir(fs::join(data, kBranchesDir)))) {
    return true;
  }
  if (!fs::is_file(fs::join(root, kMetaFile)) && !fs::is_file(fs::join(root, kLegacyMetaFile))) return false;
  return fs::is_dir(fs::join(root, kObjectsDir)) || fs::is_dir(fs::join(root, kBranchesDir));
}

Archive Archive::open(const std::string& root) {
  Archive a;
  a.root_ = fs::absolute(root);
  /* v2 archives keep meta.json in <root>/.inv; a flat meta.json next to the
     workspace root is the pre-v2 layout and is still read (upgrade() migrates it). */
  std::string data_dir = fs::join(a.root_, kInvDirName);
  if (!fs::is_file(fs::join(data_dir, kMetaFile))) data_dir = a.root_;
  a.objects_ = ObjectStore(data_dir);
  std::string text;
  if (!fs::read_file_opt(fs::join(data_dir, kMetaFile), text) &&
      !fs::read_file_opt(fs::join(data_dir, kLegacyMetaFile), text) &&
      !fs::read_file_opt(fs::join(a.root_, kMetaFile), text)) {
    fail(3001, msg("store.not_archive"), a.root_);
  }
  auto parsed = Json::try_parse(text);
  if (!parsed || !parsed->is_object()) fail(3002, msg("store.bad_meta"), a.root_);
  const Json& doc = *parsed;
  if (doc.contains("name")) a.name_ = doc["name"].as_string();
  if (a.name_.empty()) a.name_ = fs::filename(a.root_);
  if (doc.contains("type")) a.type_ = archive_type_parse(doc["type"].as_string());
  if (doc.contains("id")) a.archive_id_ = doc["id"].as_string();
  if (a.archive_id_.empty()) a.archive_id_ = random_hex(16);
  if (doc.contains("created")) a.created_ms_ = doc["created"].as_int();
  if (a.created_ms_ == 0) a.created_ms_ = now_ms();
  if (doc.contains("branches") && doc["branches"].is_array()) {
    const Json& arr = doc["branches"];
    a.branches_.reserve(arr.size());
    for (std::size_t i = 0; i < arr.size(); ++i) a.branches_.push_back(branch_from_json(arr[i]));
  }
  if (a.branches_.empty()) {
    BranchInfo root_branch;
    root_branch.id = Sha256::hex("/", 1).substr(0, 12);
    root_branch.path = "/";
    root_branch.name = "root";
    root_branch.created_ms = a.created_ms_;
    root_branch.is_node = true;
    root_branch.system = true;
    a.branches_.push_back(root_branch);
  }
  if (doc.contains("tags") && doc["tags"].is_object()) {
    const Json& tags = doc["tags"];
    for (const auto& name : tags.keys()) {
      const Json& e = tags[name];
      if (!e.is_object()) continue;
      TagRef ref;
      if (e.contains("branch")) ref.branch = e["branch"].as_string();
      if (e.contains("seq")) ref.seq = e["seq"].as_int();
      if (!ref.branch.empty() && ref.seq > 0) a.tags_[name] = ref;
    }
  }
  for (const auto& b : a.branches_) fs::mkdirs(a.branch_dir(b.id));
  fs::mkdirs(fs::join(data_dir, kObjectsDir));
  return a;
}

std::string Archive::meta_path() const { return fs::join(data_root(), kMetaFile); }

std::string Archive::branch_dir(const std::string& id) const {
  return fs::join(fs::join(data_root(), kBranchesDir), id);
}

std::vector<BranchInfo> Archive::branches() const { return branches_; }

std::optional<BranchInfo> Archive::find(const std::string& path) const {
  const std::string want = canonical_branch(path);
  for (const auto& b : branches_) {
    if (b.path == want) return b;
  }
  return std::nullopt;
}

bool Archive::branch_exists(const std::string& path) const { return find(path).has_value(); }

BranchInfo Archive::create_branch(const std::string& path, const std::string& name) {
  const std::string want = canonical_branch(path);
  if (want == "/") fail(3010, msg("store.branch_exists"), want);
  if (branch_exists(want)) fail(3010, msg("store.branch_exists"), want);

  /* Auto-create missing ancestors so nested paths like /a/b/c work in one call. */
  std::vector<std::string> chain;
  {
    std::string cur = want;
    while (cur != "/" && !cur.empty()) {
      chain.push_back(cur);
      const std::size_t pos = cur.find_last_of('/');
      cur = pos == 0 ? "/" : cur.substr(0, pos);
    }
  }
  std::reverse(chain.begin(), chain.end());
  for (const auto& step : chain) {
    if (branch_exists(step)) continue;
    const std::string parent_path = step.find_last_of('/') == 0 ? "/" : step.substr(0, step.find_last_of('/'));
    auto parent = find(parent_path);
    if (!parent) fail(3011, msg("store.no_parent"), parent_path);
    BranchInfo b;
    b.path = step;
    b.name = (step == want && !name.empty()) ? name : branch_name_from_path(step);
    b.parent = parent->path;
    b.created_ms = now_ms();
    b.id = Sha256::hex(step.data(), step.size()).substr(0, 12);
    for (std::size_t n = 1; n < 64; ++n) {
      bool clash = false;
      for (const auto& other : branches_) {
        if (other.id == b.id) {
          clash = true;
          break;
        }
      }
      if (!clash) break;
      const std::string salt = step + "#" + std::to_string(n);
      b.id = Sha256::hex(salt.data(), salt.size()).substr(0, 12);
    }
    b.is_node = step != want;
    fs::mkdirs(branch_dir(b.id));
    for (auto& other : branches_) {
      if (other.path == parent->path) {
        other.children.push_back(step);
        std::sort(other.children.begin(), other.children.end());
      }
    }
    branches_.push_back(b);
  }
  save_meta();
  for (const auto& b : branches_) {
    if (b.path == want) return b;
  }
  fail(3017, "internal: branch not created", want);
}

void Archive::remove_branch(const std::string& path, bool recursive) {
  const std::string want = canonical_branch(path);
  if (want == "/") fail(3012, msg("store.root_branch"), want);
  auto it = std::find_if(branches_.begin(), branches_.end(),
                         [&](const BranchInfo& b) { return b.path == want; });
  if (it == branches_.end()) fail(3013, msg("store.no_branch"), want);
  if (!it->children.empty() && !recursive) fail(3014, msg("store.has_children"), want);

  std::vector<std::string> doomed;
  std::vector<std::string> stack{it->id};
  while (!stack.empty()) {
    const std::string id = stack.back();
    stack.pop_back();
    doomed.push_back(id);
    for (const auto& b : branches_) {
      if (b.parent == want) stack.push_back(b.id);
    }
    for (auto& b : branches_) {
      if (b.id == id) {
        for (const auto& c : b.children) {
          auto child = find(c);
          if (child) stack.push_back(child->id);
        }
      }
    }
  }
  for (const auto& id : doomed) {
    fs::remove_all(branch_dir(id));
    branches_.erase(std::remove_if(branches_.begin(), branches_.end(),
                                   [&](const BranchInfo& b) { return b.id == id; }),
                    branches_.end());
  }
  for (auto& b : branches_) {
    b.children.erase(std::remove(b.children.begin(), b.children.end(), want), b.children.end());
  }
  save_meta();
}

std::optional<Snapshot> Archive::head(const std::string& path) const {
  auto b = find(path);
  if (!b || b->head_seq <= 0) return std::nullopt;
  return snapshot_at(path, b->head_seq);
}

/* 0.6.4: the last committed working tree (see commit_working_tree). The cache
   carries the same paths a scan of that directory produces, so it can stand in
   for the root head when the caller scans the tree that was just committed. */
bool Archive::root_matches_cache(const std::string& base) const {
  return !cached_working_tree_root.empty() && cached_working_tree_root == fs::absolute(base);
}

std::vector<Entry> Archive::cached_entries_for(const std::string& branch) const {
  auto it = cached_entries_.find(branch);
  if (it != cached_entries_.end()) return it->second;
  auto hd = head(branch);
  if (hd) return hd->entries;
  return std::vector<Entry>();
}

/* 0.6.4: committed working trees as a diff baseline. <base> is the directory a
   scan walks and <base_branch> the branch that owns it; any other branch
   registered from a directory inside <base> contributes its paths under the
   relative directory, which is what the scan of <base> sees. "add <base>"
   stores the whole tree under one branch and "add <base>/src" stores the slice
   under another, both from the same registry format, so the baseline is the
   union of every branch registered inside <base> (rooted on the local base). */
namespace {
std::string lower_dir(const std::string& p) {
  std::string out = fs::absolute(p);
  for (auto& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}
}  // namespace

bool Archive::same_dir(const std::string& a, const std::string& b) {
  if (a.empty() || b.empty()) return false;
  std::string x = lower_dir(a), y = lower_dir(b);
  while (x.size() > 1 && (x.back() == '\\' || x.back() == '/')) x.pop_back();
  while (y.size() > 1 && (y.back() == '\\' || y.back() == '/')) y.pop_back();
  return x == y;
}

std::string Archive::rel_under(const std::string& base, const std::string& dir) {
  if (base.empty() || dir.empty()) return std::string();
  std::string b = lower_dir(base), d = lower_dir(dir);
  while (b.size() > 1 && (b.back() == '\\' || b.back() == '/')) b.pop_back();
  while (d.size() > 1 && (d.back() == '\\' || d.back() == '/')) d.pop_back();
  if (d.size() <= b.size() || d.compare(0, b.size(), b) != 0) return std::string();
  if (d[b.size()] != '\\' && d[b.size()] != '/') return std::string();
  return d.substr(b.size() + 1);
}
/* Every path under `root`, relative to it (folders carry no content of their
   own: they are listed so a baseline can place files, never compared). */
namespace {
void scan_disk_entries(const std::string& root, const std::string& rel0,
                       std::vector<Entry>& out) {
  const std::string dir = rel0.empty() ? root : root + "/" + rel0;
  for (const auto& name : fs::list_dir(dir)) {
    if (name == ".git" || name == ".inv" || name == kMetaFile || name == kLegacyMetaFile ||
        name == kObjectsDir || name == kBranchesDir)
      continue;
    if (rel0.empty() && !name.empty() && name[0] == '.') continue;
    const std::string rel = rel0.empty() ? name : rel0 + "/" + name;
    const std::string full = fs::join(dir, name);
    if (fs::is_dir(full)) {
      Entry e;
      e.path = rel;
      e.dir = true;
      out.push_back(e);
      scan_disk_entries(root, rel, out);
    } else if (fs::is_file(full)) {
      Entry e;
      e.path = rel;
      e.size = static_cast<u64>(fs::size(full));
      const std::string data = fs::read_file(full);
      e.sha = Sha256::hex(data.data(), data.size());
      e.crc = crc64(data.data(), data.size());
      out.push_back(e);
    }
  }
}
}  // namespace

std::vector<Entry> Archive::committed_tree(const std::string& base,
                                           const std::string& base_branch,
                                           bool* exact) const {
  std::vector<Entry> out;
  if (exact) *exact = false;
  (void)base_branch;
  if (base.empty()) return out;
  /* 0.6.5: the baseline of a diff can only come from the archive itself - the
     process-local registration map is empty the next time the CLI runs, so
     every path used to look "added" forever. Walk the archive's own branches
     instead: every branch that holds a snapshot is a candidate slice.
       - a registration at the archive root (branch "/<archive>") or anywhere
         else under "/" is stored relative to that directory;
       - a registration of a sub folder becomes its own branch ("/sub",
         "/sub/deep"), whose snapshot is the subtree of that folder.
     The first rule covers the archive root; the second covers every branch
     below it. */
  auto strip_sep = [](std::string p) {
    while (!p.empty() && (p.back() == '/' || p.back() == '\\')) p.pop_back();
    while (!p.empty() && p.front() == '/') p.erase(p.begin());
    return p;
  };
  std::map<std::string, std::vector<Entry>> slices;  /* rel dir under base -> entries */
  auto add_slice = [&](const std::string& rel_dir, const std::vector<Entry>& entries) {
    if (rel_dir.empty() && exact) *exact = true;
    auto& slot = slices[rel_dir];
    for (const auto& e : entries) slot.push_back(e);
  };
  for (const auto& b : branches()) {
    if (b.is_node || b.head_seq <= 0) continue;
    const std::string name = strip_sep(b.path);
    if (name.empty()) continue;
    auto snap = head(b.path);
    if (!snap) continue;
    if (name.find('/') == std::string::npos) {
      add_slice(std::string(), snap->entries);           /* the base itself */
    } else {
      const std::size_t slash = name.find('/');
      add_slice(name.substr(slash + 1), snap->entries);  /* a sub folder */
    }
  }
  if (slices.empty()) return out;
  /* 0.6.9: the baseline is what the folder holds right now, filtered to the paths
     the archive already stores. Comparing recorded folder entries never worked:
     a folder's mtime moves with its children, so every nested folder used to show
     up as "added". Files still have to be placed under the deepest folder the
     slice knows, or they would flatten onto the wrong branch. */
  std::vector<Entry> disk;
  scan_disk_entries(base, std::string(), disk);
  /* The baseline must hide the same paths the working scan hides, or an
     ignored folder shows up as deleted on every status. */
  const IgnoreRules baseline_ignores = load_invignore(base);
  if (!baseline_ignores.empty()) {
    std::vector<Entry> kept;
    kept.reserve(disk.size());
    for (const auto& e : disk) {
      if (!invignore_hit(baseline_ignores, e.path, e.dir)) kept.push_back(e);
    }
    disk.swap(kept);
  }
  std::map<std::string, int> dir_depth;  /* rel path -> depth of owning slice */
  std::set<std::string> known_dirs;
  dir_depth[std::string()] = -1;         /* the base itself always owns */
  known_dirs.insert(std::string());
  {
    std::map<std::string, const Entry*> file_at;
    for (const auto& sl : slices)
      for (const auto& e : sl.second)
        if (!e.dir) file_at[sl.first.empty() ? e.path : sl.first + "/" + e.path] = &e;
    for (const auto& e : disk) {
      if (e.dir) {
        known_dirs.insert(e.path);
        dir_depth[e.path] = -1;
        continue;
      }
      auto it = file_at.find(e.path);
      if (it == file_at.end()) continue;
      for (std::size_t cut = e.path.find_last_of('/'); cut != std::string::npos;) {
        const std::string prefix = e.path.substr(0, cut);
        if (!dir_depth.count(prefix)) dir_depth[prefix] = static_cast<int>(
            std::count(prefix.begin(), prefix.end(), '/'));
        known_dirs.insert(prefix);
        if (cut == 0) break;
        cut = cut == 0 ? std::string::npos : e.path.find_last_of('/', cut - 1);
      }
    }
  }
  std::map<std::string, std::vector<std::pair<std::string, Entry>>> files;
  auto place = [&](const std::string& sl_dir, const std::string& rel, const Entry& e) {
    std::string best;
    for (std::size_t cut = rel.find_last_of('/'); cut != std::string::npos;) {
      const std::string prefix = rel.substr(0, cut);
      if (known_dirs.count(prefix)) { best = prefix; break; }
      if (cut == 0) break;
      cut = rel.find_last_of('/', cut - 1);
    }
    (void)sl_dir;
    Entry sub = e;
    sub.path = best.empty() ? rel : rel.substr(best.size() + 1);
    files[best].push_back(std::make_pair(sub.path, sub));
  };
  for (const auto& sl : slices) {
    if (!sl.first.empty()) continue;
    for (const auto& e : sl.second) {
      if (e.dir) continue;
      place(sl.first, e.path, e);
    }
  }
  /* Files captured by a branch below the base are re-based onto the archive root
     and placed under the deepest folder that slice knows. */
  for (const auto& sl : slices) {
    if (sl.first.empty()) continue;
    const int d = static_cast<int>(std::count(sl.first.begin(), sl.first.end(), '/'));
    const std::size_t slash = sl.first.find_last_of('/');
    const std::string leaf = slash == std::string::npos ? sl.first : sl.first.substr(slash + 1);
    if (!leaf.empty()) {
      auto it = dir_depth.find(leaf);
      if (it == dir_depth.end()) dir_depth[leaf] = d;
      known_dirs.insert(leaf);
    }
    for (const auto& e : sl.second) {
      const std::string rel = sl.first + "/" + e.path;
      if (e.dir) {
        auto it = dir_depth.find(rel);
        if (it == dir_depth.end()) dir_depth[rel] = d;
        known_dirs.insert(rel);
        continue;
      }
      place(sl.first, rel, e);
    }
  }
  for (auto& f : files) {
    if (f.second.size() < 2) continue;
    std::sort(f.second.begin(), f.second.end(),
              [](const std::pair<std::string, Entry>& x, const std::pair<std::string, Entry>& y) {
                return x.first < y.first;
              });
    f.second.erase(std::unique(f.second.begin(), f.second.end(),
                               [](const std::pair<std::string, Entry>& x,
                                  const std::pair<std::string, Entry>& y) {
                                 return x.first == y.first;
                               }),
                   f.second.end());
  }
  /* Folders are part of the listing, recorded by the slice that owns them: a
     folder belongs to the anchor that is its own parent, so the next scan finds
     it and stops reporting "A src" over and over. */
  std::set<std::string> placed_dir;
  for (const auto& e : disk) {
    if (!e.dir || !known_dirs.count(e.path)) continue;
    if (!placed_dir.insert(e.path).second) continue;
    out.push_back(e);
  }
  for (const auto& f : files) {
    for (const auto& kv : f.second) {
      Entry e = kv.second;
      e.path = f.first.empty() ? kv.first : f.first + "/" + kv.first;
      out.push_back(e);
    }
  }
  std::sort(out.begin(), out.end(), [](const Entry& x, const Entry& y) { return x.path < y.path; });
  return out;
}

Snapshot Archive::cached_snapshot() const {
  Snapshot s;
  s.seq = find(cached_snapshot_path) ? find(cached_snapshot_path)->head_seq : 0;
  s.branch = cached_snapshot_path;
  s.entries = cached_working_tree;
  return s;
}

std::string Archive::commit(const std::string& path, const std::vector<Entry>& entries,
                          const std::string& message, const std::string& dir_in) {
  /* The 3-argument overload is Archive::commit(path, entries, message): call it by
     signature so the new 4-argument overload cannot recurse into itself. */
  using Commit3 = std::string (Archive::*)(const std::string&, const std::vector<Entry>&,
                                           const std::string&);
  const std::string id = (this->*static_cast<Commit3>(&Archive::commit))(path, entries, message);
  commit_dirs_[path] = dir_in.empty() ? std::string() : fs::absolute(dir_in);
  cached_entries_[path] = entries;
  if (!dir_in.empty()) {
    cached_working_tree = entries;
    cached_working_tree_root = fs::absolute(dir_in);
    cached_snapshot_path = path;
  }
  return id;
}

bool Archive::remove_snapshot(const std::string& path, i64 seq) {
  auto b = find(path);
  if (!b || seq <= 0) return false;
  const std::string history_path = fs::join(branch_dir(b->id), kHistoryFile);
  std::string text;
  if (!fs::read_file_opt(history_path, text)) return false;
  std::string kept;
  bool found = false;
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(pos, nl - pos);
    pos = nl + 1;
    const std::string trimmed = trim(line);
    if (trimmed.empty()) continue;
    auto j = Json::try_parse(trimmed);
    if (!j) {
      kept += line + "\n";
      continue;
    }
    Snapshot parsed = snapshot_from_json(*j);
    if (parsed.seq == seq) {
      found = true;
      continue;
    }
    kept += line + "\n";
  }
  if (!found) return false;
  fs::write_file_atomic(history_path, kept);
  return true;
}

std::optional<Snapshot> Archive::snapshot_at(const std::string& path, i64 seq) const {
  auto b = find(path);
  if (!b) return std::nullopt;
  std::string text;
  if (!fs::read_file_opt(fs::join(branch_dir(b->id), kHistoryFile), text)) return std::nullopt;
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = trim(text.substr(pos, nl - pos));
    pos = nl + 1;
    if (line.empty()) continue;
    auto j = Json::try_parse(line);
    if (!j) continue;
    Snapshot s = snapshot_from_json(*j);
    if (s.seq == seq) return s;
  }
  return std::nullopt;
}

std::vector<Snapshot> Archive::history(const std::string& path, std::size_t limit) const {
  std::vector<Snapshot> out;
  auto b = find(path);
  if (!b) return out;
  std::string text;
  if (!fs::read_file_opt(fs::join(branch_dir(b->id), kHistoryFile), text)) return out;
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = trim(text.substr(pos, nl - pos));
    pos = nl + 1;
    if (line.empty()) continue;
    auto j = Json::try_parse(line);
    if (!j) continue;
    out.push_back(snapshot_from_json(*j));
  }
  std::sort(out.begin(), out.end(), [](const Snapshot& a, const Snapshot& b2) { return a.seq < b2.seq; });
  if (limit > 0 && out.size() > limit) out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(limit));
  return out;
}

std::string Archive::commit(const std::string& path, const std::vector<Entry>& entries,
                            const std::string& message) {
  auto b = find(path);
  if (!b) fail(3013, msg("store.no_branch"), canonical_branch(path));
  Snapshot s;
  s.seq = b->head_seq + 1;
  s.branch = b->path;
  s.time_ms = now_ms();
  s.message = message;
  if (b->head_seq > 0) {
    auto prev = snapshot_at(path, b->head_seq);
    if (prev) s.parent_sha = prev->id;
  }
  s.entries = entries;
  std::sort(s.entries.begin(), s.entries.end(),
            [](const Entry& x, const Entry& y) { return x.path < y.path; });
  s.id = snapshot_id(s);

  Json line = snapshot_body(s);
  line.set("id", Json(s.id));
  const std::string text = line.dump(-1) + "\n";
  const std::string history_path = fs::join(branch_dir(b->id), kHistoryFile);
  std::string existing;
  fs::read_file_opt(history_path, existing);
  fs::write_file_atomic(history_path, existing + text);

  Json head_doc = Json::object();
  head_doc.set("head_seq", Json(s.seq));
  head_doc.set("id", Json(s.id));
  head_doc.set("time", Json(s.time_ms));
  fs::write_file_atomic(fs::join(branch_dir(b->id), kHeadFile), head_doc.dump(2));

  for (auto& other : branches_) {
    if (other.id == b->id) other.head_seq = s.seq;
  }
  save_meta();
  return s.id;
}

void Archive::materialize(const std::string& path, i64 seq, const std::string& target,
                          Emitter* ui, const char* phase) {
  auto snap = snapshot_at(path, seq);
  if (!snap) fail(3015, msg("store.no_snapshot"), canonical_branch(path) + "@" + std::to_string(seq));
  fs::mkdirs(target);
  const std::size_t total = snap->entries.size();
  std::size_t done = 0;
  i64 bytes_written = 0;
  for (const auto& e : snap->entries) {
    const std::string dest = fs::join(target, e.path);
    if (e.dir) {
      fs::mkdirs(dest);
    } else {
      std::string data;
      if (!objects_.get(e.sha, data)) fail(3016, msg("store.missing_object"), e.sha);
      fs::mkdirs(fs::parent(dest));
      fs::write_file_atomic(dest, data);
      bytes_written += static_cast<i64>(data.size());
    }
    ++done;
    if (ui && total > 0 && (done % 64 == 0 || done == total)) {
      ui->progress(phase, static_cast<long long>(done), static_cast<long long>(total),
                   bytes_written, 0);
    }
  }
  if (ui) ui->clear_status();
}

std::vector<Entry> Archive::scan_working_tree(const std::string& root,
                                              std::vector<std::string>* deleted,
                                              std::set<std::string>* added) {
  std::vector<Entry> out;
  std::vector<std::string> stack;
  const std::string base = root.empty() ? std::string() : fs::absolute(root);
  const IgnoreRules ignores = load_invignore(base);
  stack.push_back(base);
  while (!stack.empty()) {
    const std::string dir = stack.back();
    stack.pop_back();
    const bool at_root = (dir == base);
    for (const auto& name : fs::list_dir(dir)) {
      if (name == ".git" || name == ".inv" || name == kMetaFile || name == kLegacyMetaFile ||
          name == kObjectsDir)
        continue;
      /* Every dot-entry at the workspace root is inv metadata (".inv" above,
         any future ".inv*"), never user content. */
      if (at_root && !name.empty() && name[0] == '.') continue;
      // Archive metadata lives in <root>/branches; it is not user content, so a
      // commit must not capture it and diff/status must not report it as changed.
      if (at_root && name == kBranchesDir) continue;
      const std::string full = fs::join(dir, name);
      std::string rel = full.substr(base.size());
      while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) rel.erase(rel.begin());
      std::replace(rel.begin(), rel.end(), '\\', '/');
      if (rel.empty()) continue;
      if (invignore_hit(ignores, rel, fs::is_dir(full))) continue;
      if (fs::is_dir(full)) {
        Entry e;
        e.path = rel;
        e.dir = true;
        e.mtime = fs::mtime_ms(full);
        out.push_back(e);
        stack.push_back(full);
      } else if (fs::is_file(full)) {
        Entry e;
        e.path = rel;
        e.size = static_cast<u64>(fs::size(full));
        e.mtime = fs::mtime_ms(full);
        std::string data = fs::read_file(full);
        e.sha = Sha256::hex(data.data(), data.size());
        e.crc = crc64(data.data(), data.size());
        out.push_back(e);
      }
    }
  }
  std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b2) { return a.path < b2.path; });

  if (deleted) deleted->clear();
  if (added) added->clear();
  std::optional<Snapshot> snap;
  if (!base.empty()) {
    bool exact = false;
    std::vector<Entry> baseline = committed_tree(base, "/", &exact);
    if (!baseline.empty() || exact) {
      snap = Snapshot();
      snap->branch = "/";
      snap->entries = baseline;
    }
  }
  {
    if (snap) {
      std::map<std::string, const Entry*> prev;
      for (const auto& e : snap->entries) prev[e.path] = &e;
      std::vector<Entry> changed;
      changed.reserve(out.size());

      for (const auto& e : out) {
        auto it = prev.find(e.path);
        if (it == prev.end()) {
          changed.push_back(e);
          if (added) added->insert(e.path);
          continue;
        }
        const Entry& old = *it->second;
        /* A folder is a container, not content: its mtime moves whenever a file
           below it is touched or added, so it must not count as a change. */
        if (e.dir) continue;
        if (e.dir != old.dir || e.size != old.size || e.sha != old.sha) changed.push_back(e);
      }
      /* A snapshot that was just committed from a sub-directory lists that
         directory only; paths outside it are not deletions. */
      if (deleted) {
        std::set<std::string> now;
        for (const auto& e : out) now.insert(e.path);
        for (const auto& kv : prev) {
          if (now.find(kv.first) == now.end()) deleted->push_back(kv.first);
        }
      }
      out.swap(changed);
    } else if (added) {
      /* No snapshot on the root branch yet: every scanned path is new. */
      for (const auto& e : out) added->insert(e.path);
    }
  }
  return out;
}

void Archive::set_name(const std::string& name) {
  const std::string previous = name_;
  name_ = name;
  for (auto& b : branches_) {
    if (b.path == "/") b.name = name;
  }
  /* "reg <archive root>" creates the derived branch "/<archive name>" (see
     cmd_reg). It is named after the archive, so a rename carries it over and
     its descendants with it; otherwise the old "/<previous>" keeps a second
     copy of the same tree next to the new name. */
  auto derived = find("/" + previous);
  if (previous != name && derived && !branch_exists("/" + name)) {
    /* Rebuild the branch table below the derived branch: paths are denormalized
       on disk, so rekey them in place. */
    std::vector<BranchInfo> rebuilt;
    for (auto& b : branches_) {
      if (b.path == "/" + previous) {
        b.path = "/" + name;
        b.name = name;
      } else if (b.path.size() > previous.size() + 2 &&
                 b.path.compare(0, previous.size() + 2, "/" + previous + "/") == 0) {
        b.path = "/" + name + b.path.substr(previous.size() + 1);
      }
      rebuilt.push_back(b);
    }
    branches_.swap(rebuilt);
    /* Snapshot directories are keyed by branch id in meta, so nothing on disk
       moves (see branch_dir). */
  }
  save_meta();
}

void Archive::set_type(ArchiveType t) {
  type_ = t;
  save_meta();
}

std::optional<TagRef> Archive::tag(const std::string& name) const {
  auto it = tags_.find(name);
  if (it == tags_.end()) return std::nullopt;
  return it->second;
}

bool Archive::set_tag(const std::string& name, const std::string& branch, i64 seq, bool move) {
  if (name.empty() || seq <= 0) return false;
  auto it = tags_.find(name);
  if (it != tags_.end()) {
    if (it->second.branch == canonical_branch(branch) && it->second.seq == seq) return true;
    if (!move) return false;
  }
  TagRef ref;
  ref.branch = canonical_branch(branch);
  ref.seq = seq;
  tags_[name] = ref;
  save_meta();
  return true;
}

bool Archive::remove_tag(const std::string& name) {
  auto it = tags_.find(name);
  if (it == tags_.end()) return false;
  tags_.erase(it);
  save_meta();
  return true;
}

std::vector<std::string> Archive::tags_at(const std::string& branch, i64 seq) const {
  std::vector<std::string> out;
  const std::string want = canonical_branch(branch);
  for (const auto& kv : tags_) {
    if (kv.second.seq == seq && kv.second.branch == want) out.push_back(kv.first);
  }
  std::sort(out.begin(), out.end());
  return out;
}

void Archive::save_meta() {
  Json doc = Json::object();
  doc.set("version", Json(kLayoutCurrent));
  doc.set("name", Json(name_));
  doc.set("type", Json(std::string(archive_type_name(type_))));
  doc.set("id", Json(archive_id_));
  doc.set("created", Json(created_ms_));
  Json arr = Json::array();
  for (const auto& b : branches_) arr.push(branch_to_json(b));
  doc.set("branches", arr);
  if (!tags_.empty()) {
    Json tags = Json::object();
    for (const auto& kv : tags_) {
      Json e = Json::object();
      e.set("branch", Json(kv.second.branch));
      e.set("seq", Json(kv.second.seq));
      tags.set(kv.first, e);
    }
    doc.set("tags", tags);
  }
  if (extra_.is_object() && extra_.size() > 0) {
    for (const auto& key : extra_.keys()) doc.set(key, extra_[key]);
  }
  fs::mkdirs(data_root());
  fs::write_file_atomic(meta_path(), doc.dump(2) + "\n");
}

void Archive::reload() {
  Archive fresh = Archive::open(root_);
  name_ = fresh.name_;
  type_ = fresh.type_;
  archive_id_ = fresh.archive_id_;
  created_ms_ = fresh.created_ms_;
  branches_ = fresh.branches_;
  tags_ = fresh.tags_;
  objects_ = ObjectStore(data_root());
}

}  // namespace vd
