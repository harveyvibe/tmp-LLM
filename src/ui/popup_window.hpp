#pragma once

#include "core/conversation.hpp"
#include "core/http_client.hpp"
#include "core/prompt.hpp"
#include "core/settings.hpp"
#include "ui/rich_markdown.hpp"
#include "ui/theme.hpp"

#include "win32/antigravity_provider.hpp"
#include "win32/screen_capture.hpp"
#include "win32/selection_capture.hpp"
#include "win32/settings_store.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace templlm::ui {

class PopupWindow {
public:
  struct Callbacks {
    std::function<void(const core::SettingsSnapshot&)> on_settings_changed;
    std::function<void()> on_new_window;
    std::function<void(PopupWindow*)> on_activate;
    std::function<void(PopupWindow*)> on_capture_screen;
    std::function<void(PopupWindow*)> on_capture_region;
    std::function<void(PopupWindow*)> on_attach_window;
    std::function<void(PopupWindow*)> on_open_settings;
    std::function<void()> on_quit;
  };

  PopupWindow(win32::SettingsStore& store, Callbacks callbacks);
  ~PopupWindow();

  PopupWindow(const PopupWindow&) = delete;
  PopupWindow& operator=(const PopupWindow&) = delete;

  bool create(HICON app_icon);
  void destroy();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
  void apply_settings(const core::SettingsSnapshot& snapshot);

  // Opens popup with optional selection context and optional immediate quick action.
  void open_with_selection(const std::optional<win32::CapturedSelection>& selection,
                           std::optional<core::QuickAction> auto_action = std::nullopt);

  // Attaches a captured image (screen, region, or window) to the current conversation.
  void attach_image(win32::CapturedImage image, const std::string& label,
                    const std::optional<core::ScreenPoint>& anchor_cursor = std::nullopt);

  void hide_and_cancel();
  bool opened() const { return opened_; }
  bool closed() const { return closed_; }
  void show_notice(const std::string& message);

private:
  enum class HoverTarget { None, Model, Settings, Close, ClearImg, Sources, Plus, Send };

  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  static LRESULT CALLBACK input_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                              UINT_PTR subclass_id, DWORD_PTR ref_data);

  LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
  void create_controls();
  void layout_controls();
  void paint_chrome(HDC hdc, const RECT& client);
  [[nodiscard]] HoverTarget hit_test_chrome(int x, int y) const;
  void update_context_banner();
  void update_action_buttons();
  void update_assistant_label();
  void set_status(std::string_view text);
  void apply_opacity();
  void restart_backend();
  void stop_warmup();
  bool opened_ = false;
  bool closed_ = false;
  void cancel_active_turn();
  void submit_prompt(const core::PromptIntent& intent);
  void attach_file_dialog();
  void show_plus_menu();
  void show_model_menu();
  void show_sources_popup();
  void position_near(const std::optional<core::SelectionBounds>& bounds,
                     const std::optional<core::ScreenPoint>& cursor,
                     const core::ScreenRect& work_area, double scale);

  win32::SettingsStore& store_;
  Callbacks callbacks_;
  HWND hwnd_ = nullptr;
  HICON app_icon_ = nullptr;

  core::SettingsSnapshot settings_;
  ResolvedTheme theme_;
  double scale_factor_ = 1.0;

  // Controls
  RichMarkdownView response_view_;
  HWND prompt_edit_ = nullptr;

  // Custom-painted chrome geometry
  int header_height_ = 46;
  RECT model_pill_rc_{};
  RECT settings_btn_rc_{};
  RECT close_btn_rc_{};
  RECT context_row_rc_{};
  RECT clear_img_rc_{};
  RECT status_row_rc_{};
  RECT sources_btn_rc_{};
  RECT composer_pill_rc_{};
  RECT plus_btn_rc_{};
  RECT send_btn_rc_{};
  HoverTarget hover_target_ = HoverTarget::None;
  bool tracking_mouse_ = false;
  bool prompt_focused_ = false;
  bool prompt_has_text_ = false;
  int last_composer_lines_ = 1;

  // Conversation & streaming state
  core::Conversation conversation_;
  std::uint64_t next_turn_id_ = 1;
  std::optional<win32::CapturedSelection> selection_;
  std::optional<win32::CapturedImage> pending_image_;
  std::string pending_image_label_;
  std::string current_stream_text_;
  std::string last_completed_reply_;
  std::string context_text_;
  std::string status_text_;
  std::vector<core::Source> last_sources_;
  bool generating_ = false;
  bool backend_restart_pending_ = false;
  bool has_initial_turn_ = false;
  bool drag_override_ = false;

  std::mutex stream_mutex_;
  core::CancellationToken active_cancel_;
  std::thread worker_;
  // Kept alive between turns so the CLI only starts once.
  std::shared_ptr<win32::AntigravityProvider> antigravity_;
  core::CancellationToken warmup_cancel_;
  std::thread warmup_;
};

} // namespace templlm::ui
