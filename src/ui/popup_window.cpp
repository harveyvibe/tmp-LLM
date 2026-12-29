#include "ui/popup_window.hpp"

#include "core/acp.hpp"
#include "core/agent.hpp"
#include "core/markdown.hpp"
#include "core/popup_position.hpp"
#include "core/research.hpp"
#include "core/text_edit.hpp"
#include "core/utf8.hpp"
#include "core/webpage.hpp"

#include "win32/capture_input.hpp"
#include "win32/credentials.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/openai_provider.hpp"
#include "win32/selection_replacement.hpp"
#include "win32/win_utils.hpp"
#include "win32/winhttp_client.hpp"

// clang-format off
#include <objidl.h>
#include <gdiplus.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <commdlg.h>
#include <filesystem>
#include <fstream>
#include <richedit.h>
#include <shellapi.h>
#include <sstream>
#include <windowsx.h>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kPopupClass = L"TempLlmPopupWindowClass";

enum PopupMsg : UINT {
  kMsgStreamDelta = WM_APP + 1,
  kMsgStreamReset = WM_APP + 2,
  kMsgStatus = WM_APP + 3,
  kMsgTurnDone = WM_APP + 4,
};

enum CtrlId : int {
  kIdResponse = 110,
  kIdPrompt = 116,
};

enum PlusMenuId : UINT {
  kPlusAttachFile = 3001,
  kPlusAttachWindow = 3002,
  kPlusCaptureScreen = 3003,
  kPlusCaptureRegion = 3004,
  kPlusQuit = 3005,
  kPlusDeepSeekLink = 3006,
};

struct TurnDonePayload {
  ReplyImages images;
  bool generating_image = false;
  core::TurnIdentity identity;
  bool success = false;
  std::string final_text;
  std::string error_text;
  std::vector<core::ChatMessage> history_without_final;
  std::vector<core::Source> sources;
};

struct StatusPayload {
  std::string text;
  std::vector<core::Source> sources;
  bool has_sources = false;
};

Gdiplus::Color to_gp(COLORREF c, BYTE alpha = 255) {
  return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void add_rounded_rect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
  const float rr = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
  const float d = rr * 2.0f;
  if (rr <= 0.5f) {
    path.AddRectangle(Gdiplus::RectF(x, y, w, h));
    return;
  }
  path.AddArc(x, y, d, d, 180.0f, 90.0f);
  path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
  path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
  path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
  path.CloseFigure();
}

void fill_rounded_rect(Gdiplus::Graphics& g, const RECT& rc, float r, COLORREF fill,
                       COLORREF stroke = CLR_INVALID, float stroke_w = 1.0f) {
  const float x = static_cast<float>(rc.left);
  const float y = static_cast<float>(rc.top);
  const float w = static_cast<float>(rc.right - rc.left);
  const float h = static_cast<float>(rc.bottom - rc.top);
  if (w <= 0.0f || h <= 0.0f)
    return;
  Gdiplus::GraphicsPath path;
  add_rounded_rect(path, x, y, w, h, r);
  if (fill != CLR_INVALID) {
    Gdiplus::SolidBrush brush(to_gp(fill));
    g.FillPath(&brush, &path);
  }
  if (stroke != CLR_INVALID) {
    Gdiplus::Pen pen(to_gp(stroke), stroke_w);
    g.DrawPath(&pen, &path);
  }
}

bool pt_in_rect(const RECT& rc, int x, int y) {
  return rc.right > rc.left && rc.bottom > rc.top && x >= rc.left && x < rc.right && y >= rc.top &&
         y < rc.bottom;
}

std::wstring get_edit_wide(HWND hwnd) {
  const int len = GetWindowTextLengthW(hwnd);
  if (len <= 0)
    return {};
  std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
  // Keep Rich Edit's single CR per line break so selection offsets match.
  GETTEXTEX request{static_cast<DWORD>(buf.size() * sizeof(wchar_t)), GT_DEFAULT, 1200, nullptr,
                    nullptr};
  const auto copied = SendMessageW(hwnd, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&request),
                                   reinterpret_cast<LPARAM>(buf.data()));
  buf.resize(static_cast<std::size_t>(copied));
  return buf;
}

std::string get_edit_utf8(HWND hwnd) {
  return core::utf8::normalize_lf(win32::wide_to_utf8(get_edit_wide(hwnd)));
}

void style_prompt(HWND edit, const ResolvedTheme& theme) {
  SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(theme.ui_font), TRUE);
  SendMessageW(edit, EM_SETBKGNDCOLOR, 0, theme.composer_bg);
  CHARFORMAT2W format{};
  format.cbSize = sizeof(format);
  format.dwMask = CFM_COLOR;
  format.crTextColor = theme.foreground;
  SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
}

void set_ctrl_utf8(HWND hwnd, std::string_view utf8) {
  if (hwnd) {
    SetWindowTextW(hwnd, win32::utf8_to_wide(utf8).c_str());
  }
}

void perform_ctrl_backspace(HWND edit_hwnd) {
  DWORD sel_start = 0;
  DWORD sel_end = 0;
  SendMessageW(edit_hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start),
               reinterpret_cast<LPARAM>(&sel_end));
  const std::wstring wtext = get_edit_wide(edit_hwnd);
  const std::u16string_view u16(reinterpret_cast<const char16_t*>(wtext.data()), wtext.size());
  const core::DeleteRange range = core::compute_ctrl_backspace_range(u16, sel_start, sel_end);
  if (range.start < range.end) {
    SendMessageW(edit_hwnd, EM_SETSEL, static_cast<WPARAM>(range.start),
                 static_cast<LPARAM>(range.end));
    SendMessageW(edit_hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
  }
}

} // namespace

PopupWindow::PopupWindow(win32::SettingsStore& store, Callbacks callbacks)
    : store_(store), callbacks_(std::move(callbacks)) {
  if (auto snap = store_.snapshot()) {
    settings_ = snap.value();
  }
  conversation_.reset(next_conversation_id_++);
}

PopupWindow::~PopupWindow() {
  destroy();
}

bool PopupWindow::create(HICON app_icon) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PopupWindow::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPopupClass;
    RegisterClassExW(&wc);
    registered = true;
  }
  app_icon_ = app_icon;
  scale_factor_ = win32::monitor_scale_factor(nullptr);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);

  const int width = static_cast<int>(
      std::llround(std::max<int>(540, settings_.config.appearance.window_width) * scale_factor_));
  const int height = static_cast<int>(std::llround(
      std::min<int>(520, settings_.config.appearance.chat_max_height) * scale_factor_));

  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kPopupClass, L"TempLLM",
                          WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN, 100, 100, width, height,
                          nullptr, nullptr, GetModuleHandleW(nullptr), this);
  if (!hwnd_)
    return false;

  if (app_icon_) {
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app_icon_));
  }
  apply_opacity();
  apply_window_dwm_style(hwnd_, theme_.is_dark, true, theme_.border);
  create_controls();
  if (!prompt_edit_) {
    destroy();
    return false;
  }
  update_assistant_label();
  layout_controls();
  update_context_banner();
  update_action_buttons();
  restart_backend();
  return true;
}

void PopupWindow::destroy() {
  cancel_active_turn();
  if (worker_.joinable()) {
    worker_.join();
  }
  stop_warmup();
  antigravity_.reset();
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

void PopupWindow::apply_settings(const core::SettingsSnapshot& snapshot) {
  settings_ = snapshot;
  if (!hwnd_)
    return;
  scale_factor_ = win32::window_scale_factor(hwnd_);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);
  apply_window_dwm_style(hwnd_, theme_.is_dark, true, theme_.border);

  apply_opacity();
  update_assistant_label();
  response_view_.apply_theme(theme_);
  if (prompt_edit_) {
    style_prompt(prompt_edit_, theme_);
  }

  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  const int new_w = static_cast<int>(
      std::llround(std::max<int>(460, settings_.config.appearance.window_width) * scale_factor_));
  SetWindowPos(hwnd_, nullptr, rc.left, rc.top, new_w, rc.bottom - rc.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
  layout_controls();
  InvalidateRect(hwnd_, nullptr, FALSE);
  restart_backend();
}

void PopupWindow::stop_warmup() {
  warmup_cancel_.cancel();
  if (warmup_.joinable())
    warmup_.join();
}

void PopupWindow::restart_backend() {
  cancel_active_turn();
  stop_warmup();
  antigravity_.reset();
  if (settings_.config.backend != core::Backend::Antigravity)
    return;
  antigravity_ = std::make_shared<win32::AntigravityProvider>(win32::discover_antigravity(
      settings_.config.antigravity_dir, settings_.config.web_search_enabled));
  warmup_cancel_ = core::CancellationToken{};
  warmup_ = std::thread([provider = antigravity_, cancel = warmup_cancel_,
                         model = settings_.config.antigravity_model]() {
    (void)provider->prepare_model(model, cancel, {});
  });
}

void PopupWindow::create_controls() {
  HINSTANCE inst = GetModuleHandleW(nullptr);

  response_view_.create(hwnd_, kIdResponse, 0, 0, 100, 100);
  response_view_.apply_theme(theme_);

  static const HMODULE rich_edit = LoadLibraryW(L"Msftedit.dll");
  if (!rich_edit)
    return;
  prompt_edit_ = CreateWindowExW(
      0, MSFTEDIT_CLASS, L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, 0, 0, 10,
      10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPrompt)), inst, nullptr);
  if (!prompt_edit_)
    return;
  SendMessageW(prompt_edit_, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO, 0);
  style_prompt(prompt_edit_, theme_);
  SendMessageW(prompt_edit_, EM_SETEVENTMASK, 0, ENM_CHANGE);
  SetWindowSubclass(prompt_edit_, input_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(this));
}

void PopupWindow::layout_controls() {
  if (!hwnd_)
    return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int W = rc.right - rc.left;
  const int H = rc.bottom - rc.top;
  const double s = scale_factor_;
  const int pad_x = static_cast<int>(std::llround(18 * s));

  // Header row (painted in WM_PAINT)
  header_height_ = static_cast<int>(std::llround(48 * s));
  const int close_sz = static_cast<int>(std::llround(26 * s));
  const int header_btn_gap = static_cast<int>(std::llround(6 * s));
  close_btn_rc_ = RECT{W - pad_x - close_sz, (header_height_ - close_sz) / 2, W - pad_x,
                       (header_height_ + close_sz) / 2};
  settings_btn_rc_ =
      RECT{close_btn_rc_.left - header_btn_gap - close_sz, (header_height_ - close_sz) / 2,
           close_btn_rc_.left - header_btn_gap, (header_height_ + close_sz) / 2};

  // Measure title & model pill for accurate hover/click hit rects
  int title_w = static_cast<int>(std::llround(74 * s));
  int model_w = static_cast<int>(std::llround(160 * s));
  if (HDC hdc = GetDC(hwnd_)) {
    HGDIOBJ old = SelectObject(hdc, theme_.title_font);
    SIZE tsz{};
    GetTextExtentPoint32W(hdc, L"TempLLM", 7, &tsz);
    title_w = tsz.cx;

    SelectObject(hdc, theme_.ui_font);
    const std::string model_txt =
        settings_.effective_model.has_value() ? *settings_.effective_model : "No model";
    const std::wstring wmodel = win32::utf8_to_wide(model_txt + " \xE2\x96\xBE");
    SIZE msz{};
    GetTextExtentPoint32W(hdc, wmodel.c_str(), static_cast<int>(wmodel.size()), &msz);
    model_w = msz.cx;
    SelectObject(hdc, old);
    ReleaseDC(hwnd_, hdc);
  }

  const int pill_h = static_cast<int>(std::llround(26 * s));
  const int pill_x = pad_x + title_w + static_cast<int>(std::llround(12 * s));
  const int max_model_x = settings_btn_rc_.left - static_cast<int>(std::llround(10 * s));
  const int pill_r =
      std::min(max_model_x, pill_x + model_w + static_cast<int>(std::llround(16 * s)));
  model_pill_rc_ = RECT{pill_x, (header_height_ - pill_h) / 2, std::max(pill_x + 24, pill_r),
                        (header_height_ + pill_h) / 2};

  int y = header_height_;

  // Optional context chip row
  context_row_rc_ = RECT{};
  clear_img_rc_ = RECT{};
  if (!context_text_.empty()) {
    const int ctx_top = y + static_cast<int>(std::llround(8 * s));
    const int ctx_h = static_cast<int>(std::llround(26 * s));
    context_row_rc_ = RECT{pad_x, ctx_top, W - pad_x, ctx_top + ctx_h};
    if (pending_image_.has_value()) {
      const int clr_w = static_cast<int>(std::llround(58 * s));
      clear_img_rc_ = RECT{W - pad_x - clr_w, ctx_top, W - pad_x, ctx_top + ctx_h};
      context_row_rc_.right = clear_img_rc_.left - static_cast<int>(std::llround(6 * s));
    }
    y = ctx_top + ctx_h + static_cast<int>(std::llround(4 * s));
  }

  // Bottom composer pill geometry (auto-grows for multiline up to 4 lines)
  const int bottom_pad = static_cast<int>(std::llround(14 * s));
  const int comp_pad_x = static_cast<int>(std::llround(16 * s));
  int line_count = 1;
  if (prompt_edit_) {
    line_count =
        std::clamp(static_cast<int>(SendMessageW(prompt_edit_, EM_GETLINECOUNT, 0, 0)), 1, 4);
  }
  last_composer_lines_ = line_count;
  const int line_h = static_cast<int>(std::llround((theme_.ui_font_px + 6) * s));
  const int min_pill_h = static_cast<int>(std::llround(46 * s));
  const int comp_h =
      std::max(min_pill_h, line_count * line_h + static_cast<int>(std::llround(22 * s)));
  const int comp_top = H - bottom_pad - comp_h;
  composer_pill_rc_ = RECT{comp_pad_x, comp_top, W - comp_pad_x, comp_top + comp_h};

  const int icon_sz = static_cast<int>(std::llround(30 * s));
  const int inner_pad = static_cast<int>(std::llround(9 * s));
  const int icon_y = comp_top + (comp_h - icon_sz) / 2;
  plus_btn_rc_ = RECT{composer_pill_rc_.left + inner_pad, icon_y,
                      composer_pill_rc_.left + inner_pad + icon_sz, icon_y + icon_sz};
  send_btn_rc_ = RECT{composer_pill_rc_.right - inner_pad - icon_sz, icon_y,
                      composer_pill_rc_.right - inner_pad, icon_y + icon_sz};

  // Position borderless EDIT seamlessly inside the composer pill
  if (prompt_edit_) {
    const int edit_x = plus_btn_rc_.right + static_cast<int>(std::llround(6 * s));
    const int edit_w = std::max<int>(40, static_cast<int>(send_btn_rc_.left) -
                                             static_cast<int>(std::llround(8 * s)) - edit_x);
    const int edit_h = std::min(comp_h - static_cast<int>(std::llround(16 * s)),
                                std::max(line_h, line_count * line_h + 2));
    const int edit_y = comp_top + (comp_h - edit_h) / 2;
    MoveWindow(prompt_edit_, edit_x, edit_y, edit_w, edit_h, TRUE);
  }

  // Optional status / sources row right above composer pill
  status_row_rc_ = RECT{};
  sources_btn_rc_ = RECT{};
  int resp_bottom = comp_top - static_cast<int>(std::llround(10 * s));
  const bool has_status = !status_text_.empty() || !last_sources_.empty();
  if (has_status) {
    const int bar_h = static_cast<int>(std::llround(26 * s));
    const int bar_top = comp_top - static_cast<int>(std::llround(8 * s)) - bar_h;
    status_row_rc_ = RECT{pad_x, bar_top, W - pad_x, bar_top + bar_h};
    if (!last_sources_.empty()) {
      const int src_w = static_cast<int>(std::llround(88 * s));
      sources_btn_rc_ = RECT{W - pad_x - src_w, bar_top, W - pad_x, bar_top + bar_h};
      status_row_rc_.right = sources_btn_rc_.left - static_cast<int>(std::llround(8 * s));
    }
    resp_bottom = bar_top - static_cast<int>(std::llround(4 * s));
  }

  const int resp_h = std::max(60, resp_bottom - y);
  response_view_.move(0, y, W, resp_h);
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void PopupWindow::paint_chrome(HDC hdc, const RECT& client) {
  const int W = client.right - client.left;
  const int H = client.bottom - client.top;
  if (W <= 0 || H <= 0)
    return;

  HDC mem_dc = CreateCompatibleDC(hdc);
  HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
  HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

  FillRect(mem_dc, &client, theme_.bg_brush);

  const double s = scale_factor_;
  const int pad_x = static_cast<int>(std::llround(18 * s));

  {
    Gdiplus::Graphics g(mem_dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    // Subtle outer 1px border (fallback for Windows 10 where DWMWA_BORDER_COLOR is ignored)
    {
      Gdiplus::Pen border_pen(to_gp(theme_.border), 1.0f);
      g.DrawRectangle(&border_pen, 0.5f, 0.5f, static_cast<float>(W - 1),
                      static_cast<float>(H - 1));
    }

    // Header divider line
    {
      Gdiplus::Pen div_pen(to_gp(theme_.border), 1.0f);
      const float dy = static_cast<float>(header_height_ - 1);
      g.DrawLine(&div_pen, 0.0f, dy, static_cast<float>(W), dy);
    }

    // Model selector hover pill
    if (hover_target_ == HoverTarget::Model) {
      fill_rounded_rect(g, model_pill_rc_, static_cast<float>(6.0 * s), theme_.button_bg);
    }

    // Settings button (gear icon)
    if (hover_target_ == HoverTarget::Settings) {
      fill_rounded_rect(g, settings_btn_rc_, static_cast<float>(13.0 * s), theme_.button_bg);
    }
    {
      const float cx = static_cast<float>(settings_btn_rc_.left + settings_btn_rc_.right) * 0.5f;
      const float cy = static_cast<float>(settings_btn_rc_.top + settings_btn_rc_.bottom) * 0.5f;
      const float r_ring = static_cast<float>(4.4 * s);
      const float r_tooth_in = static_cast<float>(4.6 * s);
      const float r_tooth_out = static_cast<float>(6.3 * s);
      const COLORREF gear_col =
          hover_target_ == HoverTarget::Settings ? theme_.foreground : theme_.muted_text;
      Gdiplus::Pen gpen(to_gp(gear_col), static_cast<float>(1.5 * s));
      gpen.SetStartCap(Gdiplus::LineCapRound);
      gpen.SetEndCap(Gdiplus::LineCapRound);
      g.DrawEllipse(&gpen, cx - r_ring, cy - r_ring, r_ring * 2.0f, r_ring * 2.0f);
      constexpr float kPi = 3.14159265f;
      for (int i = 0; i < 8; ++i) {
        const float angle = static_cast<float>(i) * (kPi * 0.25f);
        const float dx = std::cos(angle);
        const float dy = std::sin(angle);
        g.DrawLine(&gpen, cx + dx * r_tooth_in, cy + dy * r_tooth_in, cx + dx * r_tooth_out,
                   cy + dy * r_tooth_out);
      }
      const float r_center = static_cast<float>(1.4 * s);
      Gdiplus::SolidBrush cbrush(to_gp(gear_col));
      g.FillEllipse(&cbrush, cx - r_center, cy - r_center, r_center * 2.0f, r_center * 2.0f);
    }

    // Close button (×)
    if (hover_target_ == HoverTarget::Close) {
      fill_rounded_rect(g, close_btn_rc_, static_cast<float>(13.0 * s), theme_.button_bg);
    }
    {
      const float cx = static_cast<float>(close_btn_rc_.left + close_btn_rc_.right) * 0.5f;
      const float cy = static_cast<float>(close_btn_rc_.top + close_btn_rc_.bottom) * 0.5f;
      const float r = static_cast<float>(4.2 * s);
      Gdiplus::Pen xpen(
          to_gp(hover_target_ == HoverTarget::Close ? theme_.foreground : theme_.muted_text),
          static_cast<float>(1.5 * s));
      xpen.SetStartCap(Gdiplus::LineCapRound);
      xpen.SetEndCap(Gdiplus::LineCapRound);
      g.DrawLine(&xpen, cx - r, cy - r, cx + r, cy + r);
      g.DrawLine(&xpen, cx + r, cy - r, cx - r, cy + r);
    }

    // Context chip
    if (context_row_rc_.right > context_row_rc_.left) {
      fill_rounded_rect(g, context_row_rc_, static_cast<float>(7.0 * s), theme_.code_block_bg,
                        theme_.border, 1.0f);
    }
    if (clear_img_rc_.right > clear_img_rc_.left) {
      fill_rounded_rect(g, clear_img_rc_, static_cast<float>(7.0 * s),
                        hover_target_ == HoverTarget::ClearImg ? theme_.button_hover
                                                               : theme_.button_bg,
                        theme_.border, 1.0f);
    }

    // Sources pill button
    if (sources_btn_rc_.right > sources_btn_rc_.left) {
      fill_rounded_rect(g, sources_btn_rc_, static_cast<float>(12.0 * s),
                        hover_target_ == HoverTarget::Sources ? theme_.button_hover
                                                              : theme_.code_block_bg,
                        theme_.border, 1.0f);
    }

    // Bottom composer rounded pill container
    const int pill_h = composer_pill_rc_.bottom - composer_pill_rc_.top;
    const float pill_r = (pill_h <= static_cast<int>(std::llround(54 * s)))
                             ? (static_cast<float>(pill_h) * 0.5f)
                             : static_cast<float>(18.0 * s);
    fill_rounded_rect(g, composer_pill_rc_, pill_r, theme_.composer_bg,
                      prompt_focused_ ? theme_.border_focus : theme_.border, 1.0f);

    // "+" button inside composer pill
    if (hover_target_ == HoverTarget::Plus) {
      fill_rounded_rect(g, plus_btn_rc_,
                        static_cast<float>(plus_btn_rc_.right - plus_btn_rc_.left) * 0.5f,
                        theme_.button_hover);
    }
    {
      const float cx = static_cast<float>(plus_btn_rc_.left + plus_btn_rc_.right) * 0.5f;
      const float cy = static_cast<float>(plus_btn_rc_.top + plus_btn_rc_.bottom) * 0.5f;
      const float arm = static_cast<float>(5.5 * s);
      Gdiplus::Pen ppen(
          to_gp(hover_target_ == HoverTarget::Plus ? theme_.foreground : theme_.muted_text),
          static_cast<float>(1.6 * s));
      ppen.SetStartCap(Gdiplus::LineCapRound);
      ppen.SetEndCap(Gdiplus::LineCapRound);
      g.DrawLine(&ppen, cx - arm, cy, cx + arm, cy);
      g.DrawLine(&ppen, cx, cy - arm, cx, cy + arm);
    }

    // Circular Send / Stop button inside composer pill
    {
      const bool active = generating_ || prompt_has_text_;
      COLORREF circle_fill = theme_.button_bg;
      COLORREF icon_col = theme_.muted_text;
      if (generating_) {
        circle_fill =
            (hover_target_ == HoverTarget::Send) ? theme_.error_text : theme_.button_hover;
        icon_col = theme_.foreground;
      } else if (active) {
        circle_fill = theme_.is_dark ? theme_.foreground : theme_.accent;
        icon_col = theme_.is_dark ? theme_.background : theme_.accent_text;
      } else if (hover_target_ == HoverTarget::Send) {
        circle_fill = theme_.button_hover;
        icon_col = theme_.foreground;
      }

      const float sr = static_cast<float>(send_btn_rc_.right - send_btn_rc_.left) * 0.5f;
      fill_rounded_rect(g, send_btn_rc_, sr, circle_fill);

      const float cx = static_cast<float>(send_btn_rc_.left + send_btn_rc_.right) * 0.5f;
      const float cy = static_cast<float>(send_btn_rc_.top + send_btn_rc_.bottom) * 0.5f;
      if (generating_) {
        const float sq = static_cast<float>(4.5 * s);
        RECT sq_rc{static_cast<int>(std::llround(cx - sq)), static_cast<int>(std::llround(cy - sq)),
                   static_cast<int>(std::llround(cx + sq)),
                   static_cast<int>(std::llround(cy + sq))};
        fill_rounded_rect(g, sq_rc, static_cast<float>(2.0 * s), icon_col);
      } else {
        const float stem = static_cast<float>(5.2 * s);
        const float head = static_cast<float>(4.0 * s);
        Gdiplus::Pen apen(to_gp(icon_col), static_cast<float>(1.7 * s));
        apen.SetStartCap(Gdiplus::LineCapRound);
        apen.SetEndCap(Gdiplus::LineCapRound);
        apen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawLine(&apen, cx, cy + stem, cx, cy - stem);
        Gdiplus::PointF chevron[3] = {
            {cx - head, cy - stem + head},
            {cx, cy - stem},
            {cx + head, cy - stem + head},
        };
        g.DrawLines(&apen, chevron, 3);
      }
    }
  }

  // Crisp ClearType text labels
  SetBkMode(mem_dc, TRANSPARENT);

  // Header title "TempLLM"
  {
    HGDIOBJ old = SelectObject(mem_dc, theme_.title_font);
    SetTextColor(mem_dc, theme_.foreground);
    RECT trc{pad_x, 0, model_pill_rc_.left - 4, header_height_};
    DrawTextW(mem_dc, L"TempLLM", -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, old);
  }

  // Header model selector "gemini-helium-medium ▾"
  {
    HGDIOBJ old = SelectObject(mem_dc, theme_.ui_font);
    SetTextColor(mem_dc,
                 hover_target_ == HoverTarget::Model ? theme_.foreground : theme_.muted_text);
    const std::string model_txt =
        settings_.effective_model.has_value() ? *settings_.effective_model : "No model";
    const std::wstring wmodel = win32::utf8_to_wide(model_txt + " \xE2\x96\xBE");
    RECT mrc = model_pill_rc_;
    mrc.left += static_cast<int>(std::llround(8 * s));
    mrc.right -= static_cast<int>(std::llround(6 * s));
    DrawTextW(mem_dc, wmodel.c_str(), -1, &mrc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(mem_dc, old);
  }

  // Context text & clear-img label
  if (context_row_rc_.right > context_row_rc_.left) {
    HGDIOBJ old = SelectObject(mem_dc, theme_.ui_font);
    SetTextColor(mem_dc, theme_.muted_text);
    RECT crc = context_row_rc_;
    crc.left += static_cast<int>(std::llround(10 * s));
    crc.right -= static_cast<int>(std::llround(8 * s));
    const std::wstring wctx = win32::utf8_to_wide(context_text_);
    DrawTextW(mem_dc, wctx.c_str(), -1, &crc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (clear_img_rc_.right > clear_img_rc_.left) {
      SetTextColor(mem_dc, theme_.foreground);
      DrawTextW(mem_dc, L"\x00D7 img", -1, &clear_img_rc_, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(mem_dc, old);
  }

  // Status & Sources labels
  if (status_row_rc_.right > status_row_rc_.left && !status_text_.empty()) {
    HGDIOBJ old = SelectObject(mem_dc, theme_.ui_font);
    SetTextColor(mem_dc, theme_.muted_text);
    const std::wstring wst = win32::utf8_to_wide(status_text_);
    DrawTextW(mem_dc, wst.c_str(), -1, &status_row_rc_,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(mem_dc, old);
  }
  if (sources_btn_rc_.right > sources_btn_rc_.left && !last_sources_.empty()) {
    HGDIOBJ old = SelectObject(mem_dc, theme_.ui_font);
    SetTextColor(mem_dc, theme_.foreground);
    const std::wstring wsrc =
        win32::utf8_to_wide("Sources (" + std::to_string(last_sources_.size()) + ")");
    DrawTextW(mem_dc, wsrc.c_str(), -1, &sources_btn_rc_, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, old);
  }

  BitBlt(hdc, 0, 0, W, H, mem_dc, 0, 0, SRCCOPY);
  SelectObject(mem_dc, old_bmp);
  DeleteObject(bmp);
  DeleteDC(mem_dc);
}

PopupWindow::HoverTarget PopupWindow::hit_test_chrome(int x, int y) const {
  if (pt_in_rect(model_pill_rc_, x, y))
    return HoverTarget::Model;
  if (pt_in_rect(settings_btn_rc_, x, y))
    return HoverTarget::Settings;
  if (pt_in_rect(close_btn_rc_, x, y))
    return HoverTarget::Close;
  if (pt_in_rect(clear_img_rc_, x, y))
    return HoverTarget::ClearImg;
  if (pt_in_rect(sources_btn_rc_, x, y))
    return HoverTarget::Sources;
  if (pt_in_rect(plus_btn_rc_, x, y))
    return HoverTarget::Plus;
  if (pt_in_rect(send_btn_rc_, x, y))
    return HoverTarget::Send;
  return HoverTarget::None;
}

void PopupWindow::update_assistant_label() {
  if (settings_.config.backend == core::Backend::Antigravity) {
    response_view_.set_assistant_label("Google Antigravity \xC2\xB7 Assistant");
  } else if (settings_.config.backend == core::Backend::DeepSeekWeb) {
    response_view_.set_assistant_label("DeepSeek Web");
  } else {
    response_view_.set_assistant_label("Ollama \xC2\xB7 Assistant");
  }
}

void PopupWindow::update_context_banner() {
  std::vector<std::string> parts;
  if (selection_.has_value()) {
    const std::size_t chars = core::utf8::codepoint_count(selection_->text);
    std::string s = "Text: " + std::to_string(chars) + " chars";
    if (selection_->editability == win32::Editability::Editable)
      s.append(" \xE2\x80\xA2 Editable");
    if (selection_->truncated)
      s.append(" \xE2\x80\xA2 Truncated");
    parts.push_back(std::move(s));
  }
  if (pending_image_.has_value()) {
    parts.push_back(pending_image_label_ + " (" + std::to_string(pending_image_->encoded_width) +
                    "x" + std::to_string(pending_image_->encoded_height) + ")");
  }
  const auto files = conversation_.attachments().infos();
  if (!files.empty()) {
    parts.push_back(std::to_string(files.size()) + " file(s)");
  }
  context_text_.clear();
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0)
      context_text_.append("  |  ");
    context_text_.append(parts[i]);
  }
  layout_controls();
}

void PopupWindow::set_status(std::string_view text) {
  status_text_.assign(text);
  layout_controls();
}

void PopupWindow::apply_opacity() {
  const int percent = std::clamp<int>(settings_.config.appearance.opacity, 40, 100);
  SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(percent * 255 / 100), LWA_ALPHA);
}

void PopupWindow::update_action_buttons() {
  if (hwnd_)
    InvalidateRect(hwnd_, &composer_pill_rc_, FALSE);
}

void PopupWindow::position_near(const std::optional<core::SelectionBounds>& bounds,
                                const std::optional<core::ScreenPoint>& cursor,
                                const core::ScreenRect& work_area, double scale) {
  if (!hwnd_ || drag_override_)
    return;
  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  core::PopupPositionInput input;
  input.bounds = bounds;
  input.cursor = cursor;
  input.work_area = work_area;
  input.size = core::PopupSize{rc.right - rc.left, rc.bottom - rc.top};
  input.scale_factor = scale;

  if (auto pt = core::compute_popup_position(input)) {
    SetWindowPos(hwnd_, HWND_TOPMOST, pt->x, pt->y, 0, 0, SWP_NOSIZE);
  }
}

void PopupWindow::start_new_conversation() {
  cancel_active_turn();
  if (antigravity_) {
    antigravity_->reset_session();
  }
  conversation_.reset(next_conversation_id_++);
  win32::clear_replacement_target();
  current_stream_text_.clear();
  last_sources_.clear();
  pending_image_.reset();
  pending_image_label_.clear();
  has_initial_turn_ = false;
  prompt_has_text_ = false;
  response_view_.clear();
  status_text_.clear();
  set_ctrl_utf8(prompt_edit_, "");
  update_context_banner();
  update_action_buttons();
}

void PopupWindow::open_with_selection(const std::optional<win32::CapturedSelection>& selection,
                                      std::optional<core::QuickAction> auto_action) {
  if (!hwnd_)
    return;
  start_new_conversation();
  selection_ = selection;
  drag_override_ = false;

  if (selection.has_value()) {
    scale_factor_ = selection->scale_factor;
    position_near(selection->bounds, selection->cursor_pos, selection->work_area, scale_factor_);
  } else {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const core::ScreenRect wa{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                              mi.rcWork.bottom - mi.rcWork.top};
    position_near(std::nullopt, core::ScreenPoint{pt.x, pt.y}, wa,
                  win32::monitor_scale_factor(mon));
  }

  update_context_banner();
  update_action_buttons();
  ShowWindow(hwnd_, SW_SHOW);
  SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  BringWindowToTop(hwnd_);
  SetForegroundWindow(hwnd_);
  SetFocus(prompt_edit_);

  if (auto_action.has_value() && selection_.has_value()) {
    submit_prompt(core::IntentQuickAction{*auto_action});
  }
}

void PopupWindow::attach_image(win32::CapturedImage image, const std::string& label,
                               const std::optional<core::ScreenPoint>& anchor_cursor) {
  if (!hwnd_)
    return;
  pending_image_ = std::move(image);
  pending_image_label_ = label;

  if (!IsWindowVisible(hwnd_)) {
    POINT pt{};
    if (anchor_cursor.has_value()) {
      pt.x = anchor_cursor->x;
      pt.y = anchor_cursor->y;
    } else {
      GetCursorPos(&pt);
    }
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const core::ScreenRect wa{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                              mi.rcWork.bottom - mi.rcWork.top};
    position_near(std::nullopt, core::ScreenPoint{pt.x, pt.y}, wa,
                  win32::monitor_scale_factor(mon));
    ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(hwnd_);
    SetForegroundWindow(hwnd_);
  }

  update_context_banner();
  update_action_buttons();
  SetFocus(prompt_edit_);
}

void PopupWindow::hide_and_cancel() {
  cancel_active_turn();
  if (hwnd_)
    ShowWindow(hwnd_, SW_HIDE);
}

void PopupWindow::show_notice(const std::string& message) {
  set_status(message);
}

void PopupWindow::cancel_active_turn() {
  active_cancel_.cancel();
  if (worker_.joinable()) {
    worker_.join();
  }
  generating_ = false;
  update_action_buttons();
}

void PopupWindow::open_deepseek(const core::PromptIntent& intent, bool direct_link) {
  core::PromptRequest req;
  req.intent = intent;
  if (selection_)
    req.selected_text = selection_->text;
  req.has_image = pending_image_.has_value();
  const auto prompt = core::build_deepseek_web_prompt(
      std::move(req), !conversation_.attachments().infos().empty(), direct_link);
  if (!prompt) {
    response_view_.set_plain_status(prompt.error(), theme_.error_text, theme_);
    return;
  }

  // Keep a paste fallback if the website ignores the link or asks for sign-in.
  if (auto copied = win32::write_clipboard_text(prompt.value().text, hwnd_); !copied) {
    response_view_.set_plain_status(copied.error(), theme_.error_text, theme_);
    return;
  }
  const auto url = win32::utf8_to_wide(prompt.value().url);
  const auto result = ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  if (reinterpret_cast<INT_PTR>(result) <= 32) {
    response_view_.set_plain_status(
        "Question copied. Open https://chat.deepseek.com/ and paste it.", theme_.error_text,
        theme_);
    return;
  }
  ShowWindow(hwnd_, SW_HIDE);
}

void PopupWindow::submit_prompt(const core::PromptIntent& intent) {
  if (generating_) {
    cancel_active_turn();
    return;
  }
  if (settings_.config.backend == core::Backend::DeepSeekWeb) {
    open_deepseek(intent, false);
    return;
  }
  if (!settings_.effective_model.has_value()) {
    response_view_.set_plain_status("No model selected. Open Settings to choose one.",
                                    theme_.error_text, theme_);
    return;
  }

  const bool is_initial = !has_initial_turn_;
  const bool explicit_research = std::holds_alternative<core::IntentResearch>(intent);
  const bool is_quick_action = std::holds_alternative<core::IntentQuickAction>(intent);

  std::optional<std::string> pending_b64;
  std::optional<win32::CapturedImage> img_copy = pending_image_;
  if (img_copy.has_value()) {
    pending_b64 = img_copy->png_base64;
  }

  const core::TurnIdentity identity{conversation_.id(), next_turn_id_++};
  core::Result<std::vector<core::ChatMessage>> begin_res =
      core::Result<std::vector<core::ChatMessage>>::err("Invalid turn state.");

  if (is_initial) {
    core::PromptRequest req;
    if (selection_.has_value())
      req.selected_text = selection_->text;
    req.has_image = pending_image_.has_value();
    req.intent = intent;
    if (selection_.has_value()) {
      req.context = core::PromptContext{selection_->application_name, selection_->window_title};
    }
    auto built = core::build_prompt(req);
    if (!built) {
      response_view_.set_plain_status(built.error(), theme_.error_text, theme_);
      return;
    }
    begin_res = conversation_.begin(identity, built.value(), std::nullopt, pending_b64);
  } else {
    std::string followup;
    if (const auto* c = std::get_if<core::IntentCustom>(&intent)) {
      followup = c->instruction;
    } else if (const auto* r = std::get_if<core::IntentResearch>(&intent)) {
      followup = "Research and cite sources: " + r->instruction;
    } else if (const auto* qa = std::get_if<core::IntentQuickAction>(&intent)) {
      followup = (qa->action == core::QuickAction::Explain)     ? "Explain this clearly."
                 : (qa->action == core::QuickAction::Summarize) ? "Summarize concisely."
                                                                : "Refine for clarity and polish.";
    }
    begin_res = conversation_.begin(identity, std::nullopt, followup, pending_b64);
  }

  if (!begin_res) {
    response_view_.set_plain_status(begin_res.error(), theme_.error_text, theme_);
    return;
  }

  current_stream_text_.clear();
  generating_ = true;
  response_view_.set_plain_status("Preparing request...", theme_.muted_text, theme_);
  set_status("Working...");
  if (!is_quick_action) {
    set_ctrl_utf8(prompt_edit_, "");
    prompt_has_text_ = false;
  }

  // Consume pending image preview upon send (retained in turn snapshot on success).
  pending_image_.reset();
  pending_image_label_.clear();
  update_context_banner();
  update_action_buttons();

  if (worker_.joinable())
    worker_.join();
  active_cancel_ = core::CancellationToken{};

  const core::AppConfig cfg = settings_.config;
  const std::string model = *settings_.effective_model;
  const auto messages_snapshot = begin_res.value();
  const auto attachments_snapshot = conversation_.attachments();
  const auto prev_sources = conversation_.sources();
  const auto cancel = active_cancel_;
  const HWND target_hwnd = hwnd_;
  const auto antigravity = antigravity_;

  worker_ = std::thread([=]() mutable {
    auto post_status = [&](const std::string& text,
                           const std::optional<std::vector<core::Source>>& srcs = std::nullopt) {
      auto* p = new StatusPayload{};
      p->text = text;
      if (srcs.has_value()) {
        p->sources = *srcs;
        p->has_sources = true;
      }
      if (!PostMessageW(target_hwnd, kMsgStatus, 0, reinterpret_cast<LPARAM>(p))) {
        delete p;
      }
    };

    auto finish_err = [&](const std::string& err_msg) {
      auto* done = new TurnDonePayload{};
      done->identity = identity;
      done->success = false;
      done->error_text = err_msg;
      if (!PostMessageW(target_hwnd, kMsgTurnDone, 0, reinterpret_cast<LPARAM>(done))) {
        delete done;
      }
    };

    win32::WinHttpClient http;
    std::optional<win32::OllamaProvider> ollama;
    std::optional<win32::OpenAiProvider> openai;
    core::LlmProvider* backend = antigravity.get();
    if (!backend) {
      if (cfg.backend == core::Backend::OpenAI) {
        std::optional<std::string> openai_key;
        if (auto k = win32::read_openai_api_key(); k && k.value().has_value()) {
          openai_key = *k.value();
        }
        auto prov_res = win32::OpenAiProvider::create(http, cfg.openai_base_url, openai_key);
        if (!prov_res) {
          finish_err(prov_res.error().user_message());
          return;
        }
        openai.emplace(std::move(prov_res.value()));
        backend = &*openai;
      } else {
        auto prov_res = win32::OllamaProvider::create(http, cfg.ollama_base_url);
        if (!prov_res) {
          finish_err(prov_res.error().user_message());
          return;
        }
        ollama.emplace(std::move(prov_res.value()));
        backend = &*ollama;
      }
    }
    auto& provider = *backend;

    auto prep_res = provider.prepare_model(model, cancel, [&](bool loading) {
      if (loading)
        post_status((antigravity ? "Starting " : "Loading model ") + model + "...");
    });
    if (!prep_res) {
      finish_err(prep_res.error().user_message());
      return;
    }

    core::GenerationRequest gen_req;
    gen_req.model = model;
    gen_req.messages = messages_snapshot;
    gen_req.thinking = cfg.thinking;

    if (img_copy.has_value()) {
      post_status("Inspecting screenshot...");
      auto cap_res = win32::prepare_capture_input(provider, gen_req, *img_copy, cfg, cancel);
      if (!cap_res) {
        finish_err(cap_res.error().user_message());
        return;
      }
    }

    bool generating_image = false;
    bool embedded_image = false;
    std::string tail;
    auto stream_cb = [&](const core::GenerationEvent& ev) {
      if (ev.kind == core::GenerationEventKind::GeneratingImage) {
        generating_image = true;
        post_status("Đang tạo ảnh…");
      } else if (ev.kind == core::GenerationEventKind::Reset) {
        embedded_image = false;
        tail.clear();
        PostMessageW(target_hwnd, kMsgStreamReset, 0, 0);
      } else if (!ev.text.empty()) {
        // Avoid laying out a partial base64 payload on every token.
        if (embedded_image)
          return;
        tail += ev.text;
        if (tail.find("data:image/") != tail.npos) {
          embedded_image = true;
          post_status("Đang nhận ảnh…");
          return;
        }
        if (tail.size() > 10)
          tail.erase(0, tail.size() - 10);
        auto* str = new std::string(ev.text);
        if (!PostMessageW(target_hwnd, kMsgStreamDelta, 0, reinterpret_cast<LPARAM>(str))) {
          delete str;
        }
      }
    };

    auto finish_reply = [&](TurnDonePayload* done) {
      done->generating_image = generating_image;
      if (done->final_text.find("![") != std::string::npos) {
        post_status("Đang tải ảnh…");
        done->images = load_reply_images(done->final_text, http, cancel,
                                         antigravity ? antigravity->image_roots()
                                                     : std::vector<std::filesystem::path>{});
      }
      if (!PostMessageW(target_hwnd, kMsgTurnDone, 0, reinterpret_cast<LPARAM>(done)))
        delete done;
    };

    if (antigravity) {
      // The CLI brings its own web search, so TempLLM's tool loop is not involved.
      post_status("Working...");
      core::set_web_search_context(gen_req.messages, cfg.web_search_enabled
                                                         ? core::WebSearchState::Enabled
                                                         : core::WebSearchState::Disabled);
      auto history = gen_req.messages;
      if (!is_quick_action && !gen_req.messages.empty()) {
        gen_req.messages.back().content += core::acp::inline_attachments(attachments_snapshot);
      }
      auto reply = provider.stream_chat(gen_req, cancel, stream_cb, {});
      if (!reply) {
        finish_err(reply.error().user_message());
        return;
      }
      auto* done = new TurnDonePayload{};
      done->identity = identity;
      done->success = true;
      done->final_text = std::move(reply.value().content);
      done->history_without_final = std::move(history);
      done->sources = prev_sources;
      finish_reply(done);
      return;
    }

    core::agent::ToolContext tool_ctx;
    tool_ctx.web_enabled = !is_quick_action && cfg.web_search_enabled;
    tool_ctx.attachments =
        is_quick_action ? std::vector<core::AttachmentInfo>{} : attachments_snapshot.infos();

    std::optional<std::string> api_key;
    if (auto k = win32::read_search_api_key(); k && k.value().has_value()) {
      api_key = *k.value();
    }

    auto exec_cb = [&](const core::agent::ToolRequest& treq)
        -> core::Result<core::agent::ToolOutput, core::ProviderError> {
      if (const auto* s = std::get_if<core::agent::ToolReqSearch>(&treq)) {
        auto res = core::research::search(http, s->query, api_key, cancel);
        if (!res)
          return core::Result<core::agent::ToolOutput, core::ProviderError>::err(res.error());
        return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
            core::agent::ToolOutputSearch{std::move(res.value())});
      }
      if (const auto* p = std::get_if<core::agent::ToolReqReadWebpage>(&treq)) {
        auto res = core::webpage::read(http, p->url, cancel);
        if (!res)
          return core::Result<core::agent::ToolOutput, core::ProviderError>::err(res.error());
        return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
            core::agent::ToolOutputWebpage{std::move(res.value())});
      }
      const auto& f = std::get<core::agent::ToolReqReadFile>(treq);
      auto res = attachments_snapshot.read(f.file_id, f.start_line, f.line_count);
      if (!res) {
        return core::Result<core::agent::ToolOutput, core::ProviderError>::err(
            core::ProviderError::request_failed(res.error()));
      }
      return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
          core::agent::ToolOutputFile{std::move(res.value())});
    };

    auto progress_cb = [&](const std::string& status, const std::optional<std::string>& detail,
                           const std::vector<core::Source>& srcs) {
      std::string msg = status;
      if (detail.has_value() && !detail->empty()) {
        msg.append(" ");
        msg.append(core::utf8::bounded(*detail, 48));
      }
      post_status(msg, srcs);
    };

    auto run_res = core::agent::run(provider, std::move(gen_req), tool_ctx, explicit_research,
                                    prev_sources, cancel, stream_cb, exec_cb, progress_cb);
    if (!run_res) {
      finish_err(run_res.error().user_message());
      return;
    }

    auto* done = new TurnDonePayload{};
    done->identity = identity;
    done->success = true;
    done->final_text = std::move(run_res.value().final_answer);
    done->history_without_final = std::move(run_res.value().history_without_final_answer);
    done->sources = std::move(run_res.value().sources);
    finish_reply(done);
  });
}

void PopupWindow::attach_file_dialog() {
  wchar_t path_buf[MAX_PATH]{};
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = hwnd_;
  ofn.lpstrFilter = L"Text & Source "
                    L"Files\0*.txt;*.md;*.cpp;*.hpp;*.c;*.h;*.py;*.js;*.ts;*.json;*.yaml;*.yml;*."
                    L"rs;*.go;*.java;*.cs;*.log;*.csv;*.html;*.css\0All Files\0*.*\0";
  ofn.lpstrFile = path_buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (!GetOpenFileNameW(&ofn))
    return;

  std::filesystem::path fpath(path_buf);
  std::ifstream in(fpath, std::ios::in | std::ios::binary);
  if (!in) {
    set_status("Could not open selected file.");
    return;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string raw = ss.str();
  const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(raw.data()),
                                            raw.size());
  auto res =
      conversation_.attachments().add(win32::wide_to_utf8(fpath.filename().wstring()), bytes);
  if (!res) {
    set_status(res.error());
  } else {
    set_status("Attached " + win32::wide_to_utf8(fpath.filename().wstring()));
    update_context_banner();
  }
}

void PopupWindow::show_plus_menu() {
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  if (settings_.config.backend == core::Backend::DeepSeekWeb) {
    const bool allowed = !selection_ && !pending_image_ && prompt_has_text_ &&
                         conversation_.attachments().infos().empty();
    AppendMenuW(menu, MF_STRING | (allowed ? MF_ENABLED : MF_GRAYED), kPlusDeepSeekLink,
                L"Send via URL (question visible in browser history)");
  } else {
    AppendMenuW(menu, MF_STRING, kPlusAttachFile, L"Add file...");
    AppendMenuW(menu, MF_STRING, kPlusAttachWindow, L"Add window...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kPlusCaptureScreen, L"Capture screen");
    AppendMenuW(menu, MF_STRING, kPlusCaptureRegion, L"Capture region");
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kPlusQuit, L"Quit TempLLM\tCtrl+Q");

  POINT pt{plus_btn_rc_.left, plus_btn_rc_.top};
  ClientToScreen(hwnd_, &pt);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y - 4, 0, hwnd_, nullptr));
  DestroyMenu(menu);

  switch (cmd) {
  case kPlusDeepSeekLink:
    open_deepseek(core::IntentCustom{get_edit_utf8(prompt_edit_)}, true);
    break;
  case kPlusAttachFile:
    attach_file_dialog();
    break;
  case kPlusAttachWindow:
    if (callbacks_.on_attach_window)
      callbacks_.on_attach_window();
    break;
  case kPlusCaptureScreen:
    if (callbacks_.on_capture_screen)
      callbacks_.on_capture_screen();
    break;
  case kPlusCaptureRegion:
    if (callbacks_.on_capture_region)
      callbacks_.on_capture_region();
    break;
  case kPlusQuit:
    if (callbacks_.on_quit)
      callbacks_.on_quit();
    break;
  default:
    break;
  }
}

void PopupWindow::show_model_menu() {
  if (settings_.config.backend == core::Backend::DeepSeekWeb) {
    if (callbacks_.on_open_settings)
      callbacks_.on_open_settings();
    return;
  }
  std::vector<std::string> models;
  if (settings_.config.backend == core::Backend::Antigravity) {
    win32::AntigravityProvider prov{win32::AntigravityOptions{}};
    if (auto list = prov.list_models()) {
      for (const auto& m : list.value()) {
        models.push_back(m.name);
      }
    }
  } else if (settings_.config.backend == core::Backend::Ollama) {
    win32::WinHttpClient http;
    if (auto prov = win32::OllamaProvider::create(http, settings_.config.ollama_base_url)) {
      if (auto list = prov.value().list_models()) {
        for (const auto& m : list.value()) {
          models.push_back(m.name);
        }
      }
    }
  }
  if (models.empty())
    return;

  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  const std::string active = settings_.effective_model.value_or("");
  for (std::size_t i = 0; i < models.size(); ++i) {
    const UINT flags = MF_STRING | (models[i] == active ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(menu, flags, 6000 + static_cast<UINT>(i), win32::utf8_to_wide(models[i]).c_str());
  }

  POINT pt{model_pill_rc_.left, model_pill_rc_.bottom};
  ClientToScreen(hwnd_, &pt);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y + 4, 0, hwnd_, nullptr));
  DestroyMenu(menu);

  if (cmd >= 6000 && (cmd - 6000) < models.size()) {
    const std::string chosen = models[cmd - 6000];
    if (chosen == active)
      return;
    core::AppConfig cfg = settings_.config;
    if (cfg.backend == core::Backend::Antigravity) {
      cfg.antigravity_model = chosen;
    } else {
      cfg.model = chosen;
    }
    if (auto updated = store_.update(cfg)) {
      apply_settings(updated.value());
    }
  }
}

void PopupWindow::show_sources_popup() {
  if (last_sources_.empty())
    return;
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  for (std::size_t i = 0; i < last_sources_.size(); ++i) {
    const auto& s = last_sources_[i];
    const std::wstring label =
        win32::utf8_to_wide("[" + std::to_string(s.id) + "] " + core::utf8::bounded(s.title, 60));
    AppendMenuW(menu, MF_STRING, 4000 + static_cast<UINT>(i), label.c_str());
  }
  POINT pt{sources_btn_rc_.left, sources_btn_rc_.top};
  ClientToScreen(hwnd_, &pt);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y - 4, 0, hwnd_, nullptr));
  DestroyMenu(menu);
  if (cmd >= 4000 && (cmd - 4000) < last_sources_.size()) {
    const auto& url = last_sources_[cmd - 4000].url;
    ShellExecuteW(nullptr, L"open", win32::utf8_to_wide(url).c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
  }
}

LRESULT CALLBACK PopupWindow::input_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                                  UINT_PTR, DWORD_PTR ref_data) {
  auto* self = reinterpret_cast<PopupWindow*>(ref_data);
  if (msg == WM_KEYDOWN) {
    const bool ctrl = win32::is_key_down(VK_CONTROL);
    const bool alt = win32::is_key_down(VK_MENU);
    if (wp == VK_ESCAPE && self) {
      self->hide_and_cancel();
      return 0;
    }
    if ((wp == 'Z' || wp == 'Y') && ctrl && !alt) {
      SendMessageW(hwnd, wp == 'Y' ? EM_REDO : EM_UNDO, 0, 0);
      return 0;
    }
    if (wp == VK_BACK && ctrl && !alt) {
      perform_ctrl_backspace(hwnd);
      return 0;
    }
    if (wp == 'A' && ctrl && !alt) {
      SendMessageW(hwnd, EM_SETSEL, 0, -1);
      return 0;
    }
    if (wp == 'Q' && ctrl && !alt && self && self->callbacks_.on_quit) {
      self->callbacks_.on_quit();
      return 0;
    }
    if (wp == VK_OEM_COMMA && ctrl && !alt && self && self->callbacks_.on_open_settings) {
      self->callbacks_.on_open_settings();
      return 0;
    }
    if (wp == VK_RETURN && !win32::is_key_down(VK_SHIFT) && self) {
      const std::string prompt = get_edit_utf8(hwnd);
      if (!core::utf8::trim_ascii(prompt).empty()) {
        self->submit_prompt(core::IntentCustom{prompt});
      }
      return 0;
    }
  } else if (msg == WM_CHAR) {
    // Suppress translated characters for shortcuts already handled on keydown.
    if (wp == 0x7F || wp == 0x01 || wp == 0x19 || wp == 0x1A) {
      return 0;
    }
    if (wp == VK_RETURN && !win32::is_key_down(VK_SHIFT)) {
      return 0;
    }
  } else if (msg == WM_SETFOCUS && self) {
    self->prompt_focused_ = true;
    InvalidateRect(self->hwnd_, &self->composer_pill_rc_, FALSE);
  } else if (msg == WM_KILLFOCUS && self) {
    self->prompt_focused_ = false;
    InvalidateRect(self->hwnd_, &self->composer_pill_rc_, FALSE);
  } else if (msg == WM_PAINT && self) {
    const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
    if (GetWindowTextLengthW(hwnd) == 0) {
      HDC hdc = GetDC(hwnd);
      if (hdc) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HGDIOBJ old = SelectObject(hdc, self->theme_.ui_font);
        SetTextColor(hdc, self->theme_.muted_text);
        SetBkMode(hdc, TRANSPARENT);
        rc.left += 2;
        const auto* hint = self->settings_.config.backend == core::Backend::DeepSeekWeb
                               ? L"Enter copies your question. Paste in DeepSeek."
                               : L"Ask anything...";
        DrawTextW(hdc, hint, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(hdc, old);
        ReleaseDC(hwnd, hdc);
      }
    }
    return res;
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK PopupWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  PopupWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<PopupWindow*>(cs->lpCreateParams);
    self->hwnd_ = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return TRUE;
  }
  self = reinterpret_cast<PopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_message(msg, wp, lp);
}

LRESULT PopupWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_SIZE:
    layout_controls();
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    paint_chrome(hdc, rc);
    EndPaint(hwnd_, &ps);
    return 0;
  }
  case WM_NCHITTEST: {
    LRESULT hit = DefWindowProcW(hwnd_, msg, wp, lp);
    if (hit == HTCLIENT) {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd_, &pt);
      if (pt.y < header_height_ && hit_test_chrome(pt.x, pt.y) == HoverTarget::None) {
        drag_override_ = true;
        return HTCAPTION;
      }
    }
    return hit;
  }
  case WM_SETCURSOR: {
    if (LOWORD(lp) == HTCLIENT) {
      POINT pt{};
      GetCursorPos(&pt);
      ScreenToClient(hwnd_, &pt);
      if (hit_test_chrome(pt.x, pt.y) != HoverTarget::None) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
      }
      if (pt_in_rect(composer_pill_rc_, pt.x, pt.y)) {
        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        return TRUE;
      }
    }
    break;
  }
  case WM_MOUSEMOVE: {
    if (!tracking_mouse_) {
      TRACKMOUSEEVENT tme{};
      tme.cbSize = sizeof(tme);
      tme.dwFlags = TME_LEAVE;
      tme.hwndTrack = hwnd_;
      TrackMouseEvent(&tme);
      tracking_mouse_ = true;
    }
    const HoverTarget next = hit_test_chrome(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    if (next != hover_target_) {
      hover_target_ = next;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
  }
  case WM_MOUSELEAVE:
    tracking_mouse_ = false;
    if (hover_target_ != HoverTarget::None) {
      hover_target_ = HoverTarget::None;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
  case WM_LBUTTONUP: {
    const int mx = GET_X_LPARAM(lp);
    const int my = GET_Y_LPARAM(lp);
    switch (hit_test_chrome(mx, my)) {
    case HoverTarget::Model:
      show_model_menu();
      return 0;
    case HoverTarget::Settings:
      if (callbacks_.on_open_settings) {
        callbacks_.on_open_settings();
      }
      return 0;
    case HoverTarget::Close:
      hide_and_cancel();
      return 0;
    case HoverTarget::ClearImg:
      pending_image_.reset();
      pending_image_label_.clear();
      update_context_banner();
      return 0;
    case HoverTarget::Sources:
      show_sources_popup();
      return 0;
    case HoverTarget::Plus:
      show_plus_menu();
      return 0;
    case HoverTarget::Send:
      if (generating_) {
        cancel_active_turn();
      } else {
        const std::string prompt = get_edit_utf8(prompt_edit_);
        if (!core::utf8::trim_ascii(prompt).empty()) {
          submit_prompt(core::IntentCustom{prompt});
        }
      }
      return 0;
    case HoverTarget::None:
      if (pt_in_rect(composer_pill_rc_, mx, my) && prompt_edit_) {
        SetFocus(prompt_edit_);
      }
      break;
    }
    return 0;
  }
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE) {
      hide_and_cancel();
      return 0;
    }
    if (wp == 'Q' && win32::is_key_down(VK_CONTROL) && !win32::is_key_down(VK_MENU) &&
        callbacks_.on_quit) {
      callbacks_.on_quit();
      return 0;
    }
    if (wp == VK_OEM_COMMA && win32::is_key_down(VK_CONTROL) && !win32::is_key_down(VK_MENU) &&
        callbacks_.on_open_settings) {
      callbacks_.on_open_settings();
      return 0;
    }
    break;
  case WM_CLOSE:
    hide_and_cancel();
    return 0;
  case WM_NOTIFY:
    response_view_.handle_notify_link(reinterpret_cast<NMHDR*>(lp));
    return 0;
  case WM_COMMAND:
    if (LOWORD(wp) == kIdPrompt && HIWORD(wp) == EN_CHANGE && prompt_edit_) {
      const bool non_empty = !core::utf8::trim_ascii(get_edit_utf8(prompt_edit_)).empty();
      const int lines =
          std::clamp(static_cast<int>(SendMessageW(prompt_edit_, EM_GETLINECOUNT, 0, 0)), 1, 4);
      const bool changed_empty = (non_empty != prompt_has_text_);
      prompt_has_text_ = non_empty;
      if (lines != last_composer_lines_) {
        layout_controls();
      } else if (changed_empty) {
        InvalidateRect(hwnd_, &send_btn_rc_, FALSE);
      }
      if (GetWindowTextLengthW(prompt_edit_) == 0 || changed_empty) {
        InvalidateRect(prompt_edit_, nullptr, TRUE);
      }
      return 0;
    }
    break;
  case kMsgStreamDelta: {
    std::unique_ptr<std::string> chunk(reinterpret_cast<std::string*>(lp));
    if (chunk) {
      current_stream_text_.append(*chunk);
      response_view_.set_markdown(current_stream_text_, last_sources_, theme_);
    }
    return 0;
  }
  case kMsgStreamReset:
    current_stream_text_.clear();
    response_view_.set_plain_status("Working with tools...", theme_.muted_text, theme_);
    return 0;
  case kMsgStatus: {
    std::unique_ptr<StatusPayload> st(reinterpret_cast<StatusPayload*>(lp));
    if (st) {
      status_text_ = st->text;
      if (st->has_sources) {
        last_sources_ = std::move(st->sources);
      }
      layout_controls();
    }
    return 0;
  }
  case kMsgTurnDone: {
    std::unique_ptr<TurnDonePayload> done(reinterpret_cast<TurnDonePayload*>(lp));
    generating_ = false;
    if (done) {
      if (done->success) {
        (void)conversation_.ground_pending(done->identity, std::move(done->history_without_final),
                                           done->sources);
        conversation_.finish(done->identity, done->final_text);
        has_initial_turn_ = true;
        last_completed_reply_ = done->final_text;
        last_sources_ = std::move(done->sources);
        status_text_.clear();
        if (!done->images.empty()) {
          const auto loaded =
              std::count_if(done->images.begin(), done->images.end(),
                            [](const auto& entry) { return entry.second != nullptr; });
          if (loaded == 0)
            status_text_ = "Không thể hiển thị ảnh.";
          else if (static_cast<std::size_t>(loaded) != done->images.size())
            status_text_ = "Một số ảnh không hiển thị được.";
          else
            status_text_ = done->generating_image ? "Đã tạo ảnh." : "Đã nhận ảnh.";
        }
        response_view_.set_markdown(last_completed_reply_, last_sources_, theme_,
                                    std::move(done->images));
      } else {
        conversation_.finish(done->identity, std::nullopt);
        response_view_.set_plain_status(done->error_text, theme_.error_text, theme_);
        status_text_ = "Stopped or failed.";
      }
    }
    update_action_buttons();
    layout_controls();
    return 0;
  }
  case WM_CTLCOLOREDIT: {
    HDC hdc = reinterpret_cast<HDC>(wp);
    SetTextColor(hdc, theme_.foreground);
    SetBkColor(hdc, theme_.composer_bg);
    return reinterpret_cast<LRESULT>(theme_.composer_brush);
  }
  default:
    break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace templlm::ui
