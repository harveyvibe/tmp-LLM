#include "win32/hotkeys.hpp"

#include "core/utf8.hpp"

#include <array>

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

namespace templlm::win32 {

UINT to_win32_modifiers(std::uint32_t core_mods) {
  UINT out = MOD_NOREPEAT;
  if (core_mods & core::kModAlt)
    out |= MOD_ALT;
  if (core_mods & core::kModCtrl)
    out |= MOD_CONTROL;
  if (core_mods & core::kModShift)
    out |= MOD_SHIFT;
  if (core_mods & core::kModWin)
    out |= MOD_WIN;
  return out;
}

HotkeyManager::~HotkeyManager() {
  unregister_all();
}

void HotkeyManager::unregister_all() {
  if (hwnd_ != nullptr) {
    for (int id : registered_ids_) {
      UnregisterHotKey(hwnd_, id);
    }
  }
  registered_ids_.clear();
  hwnd_ = nullptr;
}

core::Result<std::vector<std::string>> HotkeyManager::apply(HWND target_window,
                                                            const core::ShortcutConfig& config) {
  auto norm = config.normalized();
  if (!norm) {
    return core::Result<std::vector<std::string>>::err(norm.error());
  }

  unregister_all();
  hwnd_ = target_window;

  const auto& sc = norm.value();
  const std::array<RegisteredHotkey, 6> items = {{
      {kHotkeyOpenPopup, "Open popup", sc.open_popup},
      {kHotkeySummarize, "Summarize", sc.summarize},
      {kHotkeyExplain, "Explain", sc.explain},
      {kHotkeyRefine, "Refine", sc.refine},
      {kHotkeyCaptureScreen, "Capture screen", sc.capture_screen},
      {kHotkeyCaptureRegion, "Capture region", sc.capture_region},
  }};

  std::vector<std::string> warnings;
  for (const auto& item : items) {
    if (core::utf8::trim_ascii(item.binding).empty())
      continue;
    auto parsed = core::parse_shortcut(item.binding);
    if (!parsed) {
      warnings.push_back(item.label + ": " + parsed.error());
      continue;
    }
    const UINT mods = to_win32_modifiers(parsed.value().modifiers);
    const UINT vk = static_cast<UINT>(parsed.value().vk_code);
    if (RegisterHotKey(hwnd_, item.id, mods, vk)) {
      registered_ids_.push_back(item.id);
    } else {
      warnings.push_back(item.label + " (" + item.binding + ") is already in use by another app.");
    }
  }

  return core::Result<std::vector<std::string>>::ok(std::move(warnings));
}

} // namespace templlm::win32
