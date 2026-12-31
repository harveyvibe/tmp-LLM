#pragma once

#include "ui/popup_window.hpp"
#include "ui/tray_icon.hpp"

#include "win32/hotkeys.hpp"
#include "win32/settings_store.hpp"
#include "win32/single_instance.hpp"

#include <list>
#include <memory>

namespace templlm::ui {

class TempLlmApp {
public:
  TempLlmApp();
  ~TempLlmApp();

  TempLlmApp(const TempLlmApp&) = delete;
  TempLlmApp& operator=(const TempLlmApp&) = delete;

  int run(HINSTANCE instance, bool start_hidden = false);

private:
  static LRESULT CALLBACK host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handle_host_message(UINT msg, WPARAM wp, LPARAM lp);

  void handle_hotkey(int hotkey_id);
  void open_popup_capture(std::optional<core::QuickAction> auto_action);
  PopupWindow* create_popup();
  PopupWindow* current_popup();
  PopupWindow* new_popup();
  void offset_if_overlapping(PopupWindow* popup);
  void open_blank_window();
  void capture_screen_flow(PopupWindow* popup);
  void capture_region_flow(PopupWindow* popup);
  void attach_window_flow(PopupWindow* popup);
  void open_settings(PopupWindow* popup);
  void apply_settings(const core::SettingsSnapshot& updated);
  void reload_hotkeys();

  HWND host_hwnd_ = nullptr;
  HICON app_icon_ = nullptr;
  bool ignore_tray_release_ = false;
  UINT focus_msg_ = 0;
  UINT taskbar_created_msg_ = 0;

  win32::SingleInstanceGuard instance_guard_;
  std::unique_ptr<win32::SettingsStore> store_;
  std::list<std::unique_ptr<PopupWindow>> popups_;
  TrayIcon tray_;
  win32::HotkeyManager hotkeys_;
  core::SettingsSnapshot settings_;
};

} // namespace templlm::ui
