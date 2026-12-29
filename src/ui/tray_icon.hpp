#pragma once

#include "win32/single_instance.hpp"
#include "win32/win_utils.hpp"

#include <shellapi.h>

namespace templlm::ui {

inline constexpr UINT kTrayCallbackMessage = WM_APP + 50;

enum TrayMenuCommand : UINT {
  kTrayOpenPopup = 2001,
  kTrayCaptureScreen = 2002,
  kTrayCaptureRegion = 2003,
  kTraySettings = 2004,
  kTrayToggleAutostart = 2005,
  kTrayQuit = win32::kQuitCommand,
};

class TrayIcon {
public:
  TrayIcon() = default;
  ~TrayIcon();

  TrayIcon(const TrayIcon&) = delete;
  TrayIcon& operator=(const TrayIcon&) = delete;

  bool create(HWND owner_hwnd, HICON icon);
  void destroy();
  void show_context_menu(bool autostart_enabled) const;

private:
  NOTIFYICONDATAW nid_{};
  bool created_ = false;
};

} // namespace templlm::ui
