#pragma once
#include <functional>
#include <string>
#include <vector>
#include "core.h"
#include "host.h"
#include "ui.h"

/* Human-readable transport backend name for the doctor output. Defined in the
   remote transport layer (transport.cpp, namespace vd). */
namespace vd {
const char* transport_backend_name();
}  // namespace vd

namespace vd::remote {

struct HttpResponse {
  int status = 0;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string header(const std::string& name) const;
  bool ok() const { return status >= 200 && status < 300; }
};

struct HttpOptions {
  std::string method = "GET";
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  int timeout_ms = 60000;
  int retries = 2;
  std::string user_agent = "inv/0.1 (+vanadium)";
  bool follow_redirects = true;
  /* Per-phase timeouts in milliseconds. 0 keeps the derived defaults
     (resolve min(timeout_ms,15s), connect min(timeout_ms,30s)); raise
     connect_ms on weak networks where the handshake alone takes >20s.
     The segmented downloader overrides both from the environment:
       INV_HTTP_RESOLVE_MS  default 15000, clamp [1000, 600000]
       INV_HTTP_CONNECT_MS  default 60000, clamp [1000, 600000]
     Set them to ride out a slow handshake without touching the CLI; the same
     names are documented in docs/IDM-NOTES.md section 9. */
  int resolve_ms = 0;
  int connect_ms = 0;
};

HttpResponse request(const std::string& url, const HttpOptions& opt);
HttpResponse get(const std::string& url, const std::string& token = {},
                 int timeout_ms = 60000);
HttpResponse post_json(const std::string& url, const std::string& token,
                       const Json& body, int timeout_ms = 60000);
HttpResponse put_json(const std::string& url, const std::string& token,
                      const Json& body, int timeout_ms = 60000);
HttpResponse upload_file(const std::string& url, const std::string& token,
                         const std::string& path, const std::string& content_type,
                         int timeout_ms = 600000);
HttpResponse del(const std::string& url, const std::string& token,
                 int timeout_ms = 60000);

/* Range request: [from, to] inclusive. Returns body bytes. */
bool fetch_range(const std::string& url, u64 from, u64 to, std::string& out,
                 int timeout_ms = 120000);

/* IDM-style segmented download: split the object into N ranges, fetch concurrently,
   merge in order, report per-thread progress. Returns false on failure. */
struct DownloadReport {
  u64 bytes = 0;
  i64 elapsed_ms = 0;
  int threads = 1;
  int retries = 0;
  /* Phase timestamps (ms since epoch) for the spec's Used-line split:
     connect = DNS+TCP+TLS+first byte of the probe, download = transfer
     window, verify = hashing after the transfer. */
  i64 connect_ms = 0;
  i64 download_ms = 0;
};
bool download_segmented(const std::string& url, const std::string& out_path, int threads,
                        Emitter* ui, DownloadReport* report);

class Github {
 public:
  explicit Github(std::string token, std::string api_base = "https://api.github.com");
  /* Host-aware construction: the profile (from host.h detect_host) selects the
     wire dialect. Default stays plain GitHub. */
  Github(std::string token, std::string api_base, struct HostProfile profile);
  /* Upload through the host's native path (gitee/gitcode: attach_files by
     release id; github: upload_url template). Returns the normalized asset
     Json: {name, state, browser_download_url?}. */
  Json upload_asset_to(long long release_id, const std::string& owner,
                       const std::string& repo, const std::string& path,
                       const std::string& asset_name);
  Json user();
  Json repo(const std::string& owner, const std::string& name);
  Json list_releases(const std::string& owner, const std::string& name, int per_page = 30);
  Json get_release(const std::string& owner, const std::string& name, const std::string& tag);
  Json create_release(const std::string& owner, const std::string& name,
                      const std::string& tag, const std::string& title,
                      const std::string& body, bool prerelease = false);
  Json update_release(const std::string& owner, const std::string& name,
                      long long id, const Json& patch);
  bool delete_release(const std::string& owner, const std::string& name, long long id);
  Json upload_asset(const std::string& upload_url_template, const std::string& path,
                    const std::string& asset_name);
  bool delete_asset(const std::string& owner, const std::string& name, long long asset_id);
  std::string token() const { return token_; }

 private:
  std::string auth_suffix() const;
  HttpResponse auth_get(const std::string& url, const std::string& what);
  HttpResponse auth_post(const std::string& url, const Json& body);
  HttpResponse auth_patch(const std::string& url, const Json& body);
  bool auth_del(const std::string& url);

 public:

 private:
  std::string token_;
  std::string api_;
  HostProfile profile_{};  // {} = GitHub dialect (Bearer/UploadUrl).
};

/* Parse https://github.com/<owner>/<repo> or git@github.com:owner/repo.git */
bool parse_repo_url(const std::string& url, std::string& owner, std::string& repo);

/* Credentials store: %APPDATA%/inv/credentials.json */
std::string load_token(const std::string& host);
std::string load_user(const std::string& host);
std::string load_saved_at(const std::string& host);
void save_token(const std::string& host, const std::string& user, const std::string& token);
bool forget_token(const std::string& host);

/* Every host with a stored credential, sorted by host, for `inv remote`. */
struct Credential {
  std::string host;
  std::string user;
  std::string saved_at;
};
std::vector<Credential> list_hosts();

/* Infinity Ologin browser login. ologin_listen() opens a loopback listener on an
   ephemeral port and reports it; ologin_serve_once() blocks for the redirect back
   from the Infinity login page (?infinity_user=..&infinity_ns=..) and returns the
   captured identity; ologin_close() releases the listener. */
int ologin_listen(int& port_out);
bool ologin_serve_once(int timeout_ms, std::string& user, std::string& ns);
void ologin_close();

}  // namespace vd::remote
