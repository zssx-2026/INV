#pragma once
#include <string>
#include "vd.h"

namespace vd {

/* Emitter funnels every user-visible string through the shell. */
class Emitter {
 public:
  Emitter() = default;
  Emitter(vd_event_cb cb, void* user) : cb_(cb), user_(user) {}

  void line(const std::string& text) const;
  /* keep=true: the line keeps a trailing-dot animation running (spec phase
     banners such as "Updating archive." updating to ".." and "..."). */
  void line(const std::string& text, bool keep) const;
  void warn(const std::string& text) const;
  void status(const std::string& key, const std::string& text) const;
  void clear_status() const;
  void progress(const std::string& phase, long long done, long long total,
                long long bytes, long long flags) const;
  bool prompt(const std::string& question, const std::string& hint = {}) const;
  /* Text question (VD_EV_PROMPT_TEXT): shell writes the answer into out (truncated).
     Returns false when no callback or the answer is empty. */
  bool prompt_text(const std::string& question, std::string& out,
                   const std::string& hint = {}) const;
  void summary(const std::string& json) const;
  void title(const std::string& text) const;
  void error(int code, const std::string& text) const;

  bool cancelled() const { return cancelled_; }
  void set_cancelled(bool v) { cancelled_ = v; }

 private:
  vd_event_cb cb_ = nullptr;
  void* user_ = nullptr;
  mutable bool cancelled_ = false;
};

/* Cross-command cancellation flag (Ctrl+C). The shell raises it from its
   console ctrl handler; long-running loops (serve) poll vd_cancel_flag(). */
void vd_cancel_request();
bool vd_cancel_flag();

}  // namespace vd
