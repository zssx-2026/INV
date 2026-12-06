#include "vanadium/ui.h"

#include <atomic>
#include <cstring>

namespace vd {

void Emitter::line(const std::string& text) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_LINE;
  ev.b = nullptr;
  ev.a = text.c_str();
  cb_(user_, &ev);
}

/* Spec phase banner ("Updating archive" -> "Updating archive." -> ".." -> "..."):
   keep tells the shell to animate the trailing dots instead of printing once. */
void Emitter::line(const std::string& text, bool keep) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_LINE;
  ev.b = keep ? "keep" : nullptr;
  ev.a = text.c_str();
  cb_(user_, &ev);
}

void Emitter::warn(const std::string& text) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_WARN;
  ev.a = text.c_str();
  cb_(user_, &ev);
}

void Emitter::status(const std::string& key, const std::string& text) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_STATUS;
  ev.a = key.c_str();
  ev.b = text.c_str();
  if (cb_(user_, &ev) < 0) cancelled_ = true;
}

void Emitter::clear_status() const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_STATUS_CLEAR;
  cb_(user_, &ev);
}

void Emitter::progress(const std::string& phase, long long done, long long total,
                       long long bytes, long long flags) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_PROGRESS;
  ev.a = phase.c_str();
  ev.i1 = done;
  ev.i2 = total;
  ev.i3 = bytes;
  ev.i4 = flags;
  if (cb_(user_, &ev) < 0) cancelled_ = true;
}

bool Emitter::prompt(const std::string& question, const std::string& hint) const {
  if (!cb_) return false;
  vd_event ev{};
  ev.kind = VD_EV_PROMPT;
  ev.a = question.c_str();
  ev.b = hint.c_str();
  int r = cb_(user_, &ev);
  if (r == 1) return true;
  if (r < 0) cancelled_ = true;
  return false;
}

bool Emitter::prompt_text(const std::string& question, std::string& out, const std::string& hint) const {
  out.clear();
  if (!cb_) return false;
  char buf[512];
  vd_event ev{};
  ev.kind = VD_EV_PROMPT_TEXT;
  ev.a = question.c_str();
  ev.b = hint.c_str();
  ev.resp = buf;
  ev.resp_cap = (long long)sizeof(buf);
  int r = cb_(user_, &ev);
  if (r < 0) cancelled_ = true;
  if (r <= 0) return false;
  out.assign(buf, strnlen(buf, sizeof(buf)));
  return !out.empty();
}

void Emitter::summary(const std::string& json) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_SUMMARY;
  ev.a = json.c_str();
  cb_(user_, &ev);
}

void Emitter::title(const std::string& text) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_TITLE;
  ev.a = text.c_str();
  cb_(user_, &ev);
}

void Emitter::error(int code, const std::string& text) const {
  if (!cb_) return;
  vd_event ev{};
  ev.kind = VD_EV_ERROR;
  ev.a = text.c_str();
  ev.i1 = code;
  cb_(user_, &ev);
}

}  // namespace vd

/* ---- Ctrl+C flag ----------------------------------------------------- */

namespace {
std::atomic<int> g_cancel{0};
}  // namespace

void vd::vd_cancel_request() { g_cancel.store(1, std::memory_order_seq_cst); }
bool vd::vd_cancel_flag() { return g_cancel.load(std::memory_order_seq_cst) != 0; }

extern "C" {
/* Exported for the shell: raise the kernel cancel flag (console ctrl handler). */
void vd_cancel_request(void) { vd::vd_cancel_request(); }
}  // extern "C"
