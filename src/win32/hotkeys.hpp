#pragma once

#include "core/result.hpp"
#include "core/settings.hpp"

#include "win32/win_utils.hpp"

#include <string>
#include <vector>

namespace templlm::win32 {

enum HotkeyId : int {
  kHotkeyOpenPopup = 1,
  kHotkeySummarize = 2,
  kHotkeyExplain = 3,
  kHotkeyRefine = 4,
  kHotkeyCaptureScreen = 5,
  kHotkeyCaptureRegion = 6,
};

struct RegisteredHotkey {
  int id = 0;
  std::string label;
  std::string binding;
};

class HotkeyManager {
public:
  HotkeyManager() = default;
  ~HotkeyManager();

  HotkeyManager(const HotkeyManager&) = delete;
  HotkeyManager& operator=(const HotkeyManager&) = delete;

  // Registers all non-empty shortcuts; returns non-fatal warnings if another app owns a key.
  [[nodiscard]] core::Result<std::vector<std::string>> apply(HWND target_window,
                                                             const core::ShortcutConfig& config);
  void unregister_all();

private:
  HWND hwnd_ = nullptr;
  std::vector<int> registered_ids_;
};

// Helper to translate platform-independent modifier bits to Win32 RegisterHotKey flags.
[[nodiscard]] UINT to_win32_modifiers(std::uint32_t core_mods);

} // namespace templlm::win32
