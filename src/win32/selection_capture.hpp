#pragma once

#include "core/popup_position.hpp"
#include "core/result.hpp"

#include "win32/win_utils.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace templlm::win32 {

inline constexpr std::size_t kMaxSelectionChars = 20000;

enum class SelectionSource { Accessibility, Clipboard };
enum class Editability { Editable, ReadOnly, Unknown };

struct CaptureTarget {
  HWND hwnd = nullptr;
  DWORD process_id = 0;

  [[nodiscard]] bool is_valid() const noexcept;
  [[nodiscard]] core::Result<void> validate() const;
  [[nodiscard]] core::Result<void> activate() const;
};

struct CapturedSelection {
  std::string text;
  bool truncated = false;
  SelectionSource source = SelectionSource::Accessibility;
  Editability editability = Editability::Unknown;
  std::optional<core::SelectionBounds> bounds;
  std::optional<std::vector<std::int32_t>> focus_id;
  std::string application_name;
  std::string window_title;
  std::uint64_t replacement_token = 0;
  core::ScreenPoint cursor_pos;
  core::ScreenRect work_area;
  double scale_factor = 1.0;
};

struct UiaProbeResult {
  bool conclusive = false;
  std::optional<std::string> text;
  bool truncated = false;
  Editability editability = Editability::Unknown;
  std::optional<core::SelectionBounds> bounds;
  std::optional<std::vector<std::int32_t>> focus_id;
  bool is_google_docs_proxy = false;
  bool is_monaco_proxy = false;
};

// Pure helper: normalizes selected text line endings/limits. Returns (normalized_text, truncated).
[[nodiscard]] std::pair<std::string, bool> normalize_selection_text(std::string_view raw);

// Captures the currently focused foreground target window (excluding our own HWND).
[[nodiscard]] core::Result<CaptureTarget> capture_target(HWND own_window = nullptr);

// Waits until modifier keys from the triggering hotkey are released.
[[nodiscard]] core::Result<void>
wait_for_shortcut_release(std::chrono::steady_clock::time_point deadline);

// Runs UIA + legacy IAccessible probe on a short-lived STA worker thread.
[[nodiscard]] UiaProbeResult probe_uia_selection(const CaptureTarget& target,
                                                 std::chrono::milliseconds budget);

// Captures selected text using Ctrl+C fallback with plain-text clipboard restore.
[[nodiscard]] core::Result<std::string>
capture_via_clipboard_copy(const CaptureTarget& target, std::chrono::milliseconds wait_budget);

// Full popup capture workflow: UIA (120ms) -> Clipboard fallback (180ms or 600ms Google Docs).
[[nodiscard]] core::Result<CapturedSelection> capture_for_popup(const CaptureTarget& target);

// Action shortcut capture workflow with longer budget (300ms UIA).
[[nodiscard]] core::Result<CapturedSelection> capture_for_action(const CaptureTarget& target);

// Reads plain-text UTF-16 clipboard contents as UTF-8.
[[nodiscard]] std::optional<std::string> read_clipboard_text();

// Writes UTF-8 text as CF_UNICODETEXT to the Windows clipboard.
[[nodiscard]] core::Result<void> write_clipboard_text(std::string_view utf8, HWND owner = nullptr);

} // namespace templlm::win32
