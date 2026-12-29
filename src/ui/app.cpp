#include "ui/app.hpp"

#include "ui/region_overlay.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/theme.hpp"
#include "ui/window_picker.hpp"

#include "win32/autostart.hpp"
#include "win32/screen_capture.hpp"
#include "win32/selection_capture.hpp"
#include "win32/window_capture.hpp"

#include <commctrl.h>
#include <thread>

#include "resource.h"

namespace templlm::ui {
namespace {

constexpr DWORD kQuitDeadlineMs = 3000;

} // namespace

TempLlmApp::TempLlmApp() = default;

TempLlmApp::~TempLlmApp() {
  hotkeys_.unregister_all();
  tray_.destroy();
  popup_.reset();
  if (host_hwnd_) {
    DestroyWindow(host_hwnd_);
    host_hwnd_ = nullptr;
  }
}

LRESULT CALLBACK TempLlmApp::host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  auto* self = reinterpret_cast<TempLlmApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_host_message(msg, wp, lp);
}

LRESULT TempLlmApp::handle_host_message(UINT msg, WPARAM wp, LPARAM lp) {
  if (focus_msg_ != 0 && msg == focus_msg_) {
    if (popup_ && IsWindowVisible(popup_->hwnd())) {
      ShowWindow(popup_->hwnd(), SW_SHOW);
      SetWindowPos(popup_->hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
      BringWindowToTop(popup_->hwnd());
      SetForegroundWindow(popup_->hwnd());
    } else {
      open_popup_capture(std::nullopt);
    }
    return 0;
  }
  if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
    tray_.create(host_hwnd_, app_icon_);
    return 0;
  }

  switch (msg) {
  case WM_HOTKEY:
    handle_hotkey(static_cast<int>(wp));
    return 0;
  case kTrayCallbackMessage:
    if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
      tray_.show_context_menu(win32::is_autostart_enabled());
    } else if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
      open_popup_capture(std::nullopt);
    }
    return 0;
  case WM_COMMAND:
    switch (LOWORD(wp)) {
    case kTrayOpenPopup:
      open_popup_capture(std::nullopt);
      return 0;
    case kTrayCaptureScreen:
      capture_screen_flow();
      return 0;
    case kTrayCaptureRegion:
      capture_region_flow();
      return 0;
    case kTraySettings:
      open_settings();
      return 0;
    case kTrayToggleAutostart: {
      const bool next = !win32::is_autostart_enabled();
      (void)win32::set_autostart_enabled(next);
      return 0;
    }
    case kTrayQuit:
      PostQuitMessage(0);
      return 0;
    default:
      break;
    }
    break;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(host_hwnd_, msg, wp, lp);
}

void TempLlmApp::handle_hotkey(int hotkey_id) {
  switch (hotkey_id) {
  case win32::kHotkeyOpenPopup:
    open_popup_capture(std::nullopt);
    break;
  case win32::kHotkeySummarize:
    open_popup_capture(core::QuickAction::Summarize);
    break;
  case win32::kHotkeyExplain:
    open_popup_capture(core::QuickAction::Explain);
    break;
  case win32::kHotkeyRefine:
    open_popup_capture(core::QuickAction::Refine);
    break;
  case win32::kHotkeyCaptureScreen:
    capture_screen_flow();
    break;
  case win32::kHotkeyCaptureRegion:
    capture_region_flow();
    break;
  default:
    break;
  }
}

void TempLlmApp::open_popup_capture(std::optional<core::QuickAction> auto_action) {
  std::optional<win32::CapturedSelection> sel;
  if (auto target = win32::capture_target(popup_ ? popup_->hwnd() : nullptr)) {
    auto cap = auto_action.has_value() ? win32::capture_for_action(target.value())
                                       : win32::capture_for_popup(target.value());
    if (cap) {
      sel = std::move(cap.value());
    }
  }
  if (popup_) {
    popup_->open_with_selection(sel, auto_action);
  }
}

void TempLlmApp::capture_screen_flow() {
  if (popup_ && IsWindowVisible(popup_->hwnd())) {
    ShowWindow(popup_->hwnd(), SW_HIDE);
    Sleep(80);
  }
  auto cap = win32::capture_current_monitor();
  if (!cap) {
    if (popup_)
      popup_->show_notice(cap.error());
    return;
  }
  if (popup_) {
    popup_->attach_image(std::move(cap.value()), "Screen capture");
  }
}

void TempLlmApp::capture_region_flow() {
  if (popup_ && IsWindowVisible(popup_->hwnd())) {
    ShowWindow(popup_->hwnd(), SW_HIDE);
    Sleep(80);
  }
  auto snap = win32::capture_current_monitor_snapshot();
  if (!snap) {
    if (popup_)
      popup_->show_notice(snap.error());
    return;
  }
  const COLORREF accent = parse_hex_colorref(settings_.config.appearance.accent, RGB(139, 92, 246));
  auto region = select_screen_region_modal(host_hwnd_, snap.value(), accent);
  if (!region.has_value()) {
    return;
  }
  auto cropped = win32::crop_region(snap.value(), *region);
  if (!cropped) {
    if (popup_)
      popup_->show_notice(cropped.error());
    return;
  }
  if (popup_) {
    popup_->attach_image(std::move(cropped.value()), "Region capture");
  }
}

void TempLlmApp::attach_window_flow() {
  if (!popup_)
    return;
  const auto theme =
      resolve_theme(settings_.config.appearance, win32::window_scale_factor(popup_->hwnd()));
  auto choice = show_window_picker_modal(popup_->hwnd(), theme);
  if (!choice.has_value())
    return;
  auto cap = win32::capture_context_window(choice->hwnd, choice->process_id);
  if (!cap) {
    popup_->show_notice(cap.error());
    return;
  }
  popup_->attach_image(std::move(cap.value()), choice->title);
}

void TempLlmApp::open_settings() {
  if (!store_ || !popup_)
    return;
  const HWND owner = IsWindowVisible(popup_->hwnd()) ? popup_->hwnd() : nullptr;
  const auto theme =
      resolve_theme(settings_.config.appearance, win32::window_scale_factor(popup_->hwnd()));
  show_settings_dialog_modal(owner, *store_, theme, [this](const core::SettingsSnapshot& updated) {
    settings_ = updated;
    popup_->apply_settings(updated);
    reload_hotkeys();
  });
}

void TempLlmApp::reload_hotkeys() {
  auto res = hotkeys_.apply(host_hwnd_, settings_.config.shortcuts);
  if (res && !res.value().empty() && popup_) {
    popup_->show_notice(res.value().front());
  }
}

int TempLlmApp::run(HINSTANCE instance, bool start_hidden) {
  switch (instance_guard_.claim()) {
  case win32::SingleInstanceGuard::Claim::Primary:
    break;
  case win32::SingleInstanceGuard::Claim::Existing:
    return 0;
  case win32::SingleInstanceGuard::Claim::Stuck:
    MessageBoxW(nullptr,
                L"Another copy of TempLLM is still running and could not be closed.\n"
                L"End TempLLM.exe in Task Manager, then start it again.",
                L"TempLLM", MB_OK | MB_ICONWARNING);
    return 1;
  }

  INITCOMMONCONTROLSEX icc{};
  icc.dwSize = sizeof(icc);
  icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES;
  InitCommonControlsEx(&icc);

  win32::GdiPlusSession gdi_session;

  auto store_res = win32::SettingsStore::load_default();
  if (store_res) {
    store_ = std::make_unique<win32::SettingsStore>(std::move(store_res.value()));
  } else {
    store_ = std::make_unique<win32::SettingsStore>(win32::app_config_dir() / L"settings.json");
  }
  if (auto snap = store_->snapshot()) {
    settings_ = snap.value();
  }

  focus_msg_ = win32::SingleInstanceGuard::focus_message_id();
  taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = host_wnd_proc;
  wc.hInstance = instance;
  wc.lpszClassName = win32::SingleInstanceGuard::host_window_class();
  RegisterClassExW(&wc);

  // Use a hidden top-level tool window (not HWND_MESSAGE) so broadcast messages such as
  // SingleInstanceGuard focus notifications and TaskbarCreated are delivered reliably.
  host_hwnd_ =
      CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"TempLlmHost",
                      WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
  if (!host_hwnd_)
    return 1;

  app_icon_ = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXSMICON),
                                            GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
  if (!app_icon_) {
    app_icon_ = LoadIconW(nullptr, IDI_APPLICATION);
  }

  PopupWindow::Callbacks cbs;
  cbs.on_capture_screen = [this]() { capture_screen_flow(); };
  cbs.on_capture_region = [this]() { capture_region_flow(); };
  cbs.on_attach_window = [this]() { attach_window_flow(); };
  cbs.on_open_settings = [this]() { open_settings(); };
  cbs.on_quit = []() { PostQuitMessage(0); };

  popup_ = std::make_unique<PopupWindow>(*store_, std::move(cbs));
  if (!popup_->create(app_icon_)) {
    return 1;
  }

  tray_.create(host_hwnd_, app_icon_);
  reload_hotkeys();

  if (!settings_.config.has_completed_onboarding) {
    open_settings();
  } else if (!start_hidden) {
    open_popup_capture(std::nullopt);
  }

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  // Cleaning up waits for network and model threads. If one of them hangs, end the process
  // anyway: an invisible leftover would keep the hotkeys and the instance lock.
  std::thread([] {
    Sleep(kQuitDeadlineMs);
    TerminateProcess(GetCurrentProcess(), 0);
  }).detach();
  return static_cast<int>(msg.wParam);
}

} // namespace templlm::ui
