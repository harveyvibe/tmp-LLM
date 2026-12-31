#pragma once

#include "core/conversation.hpp"
#include "core/latex.hpp"
#include "core/markdown.hpp"
#include "ui/reply_images.hpp"
#include "ui/theme.hpp"

#include "win32/screen_capture.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace templlm::ui {

// Custom-painted double-buffered GDI/GDI+ Markdown + 2D LaTeX response view.
// Supports rounded inline code pills, 2D fractions/radicals/scripts/limits/matrices,
// smooth custom dark/light scrollbar, mouse text selection, Ctrl+C/Ctrl+A, and clickable links.
class RichMarkdownView {
public:
  RichMarkdownView() = default;
  ~RichMarkdownView();

  RichMarkdownView(const RichMarkdownView&) = delete;
  RichMarkdownView& operator=(const RichMarkdownView&) = delete;

  bool create(HWND parent, int control_id, int x, int y, int width, int height);
  void move(int x, int y, int width, int height);
  void apply_theme(const ResolvedTheme& theme);
  void set_assistant_label(std::string_view label);
  void begin_turn(std::string prompt, const ResolvedTheme& theme);
  [[nodiscard]] std::wstring_view plain_text() const noexcept { return plain_text_; }
  void set_markdown(std::string_view markdown, const std::vector<core::Source>& sources,
                    const ResolvedTheme& theme, ReplyImages images = {});
  void set_plain_status(std::string_view text, COLORREF color, const ResolvedTheme& theme);
  void clear();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
  [[nodiscard]] int content_height() const noexcept { return content_height_; }
  void handle_notify_link(NMHDR* nmhdr);

private:
  struct ThemeColors {
    bool is_dark = true;
    double scale = 1.0;
    COLORREF background = RGB(20, 20, 22);
    COLORREF foreground = RGB(238, 238, 242);
    COLORREF muted_text = RGB(148, 148, 160);
    COLORREF accent = RGB(139, 92, 246);
    COLORREF link = RGB(96, 165, 250);
    COLORREF code_bg = RGB(40, 40, 46);
    COLORREF code_border = RGB(56, 56, 64);
    COLORREF code_block_bg = RGB(27, 27, 32);
    COLORREF border = RGB(45, 45, 52);
    COLORREF selection_bg = RGB(62, 92, 152);
    COLORREF scrollbar_thumb = RGB(74, 74, 86);
    std::wstring ui_font_name = L"Segoe UI";
    std::wstring response_font_name = L"Segoe UI";
    std::wstring code_font_name = L"Consolas";
    int ui_font_px = 13;
    int response_font_px = 14;
    int code_font_px = 12;
  };

  struct MathBox;

  struct Segment {
    enum class Kind { Text, CodePill, Math, Image };
    Kind kind = Kind::Text;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int baseline = 0; // offset from segment y to text baseline
    std::wstring text;
    std::string url;
    COLORREF color = RGB(238, 238, 242);
    HFONT font = nullptr;
    bool underline = false;
    bool bold = false;
    std::shared_ptr<MathBox> math;
    std::shared_ptr<ReplyImage> image;
    std::size_t text_start = 0;
    std::size_t text_end = 0;
  };

  struct VisualLine {
    int cell_left = 0;
    int cell_right = 0;
    int y = 0;
    int h = 0;
    int baseline = 0;
    std::vector<Segment> segments;
  };

  struct CardRect {
    enum class Kind { CodeCard, MathCard, BlockQuoteBar, HorizontalRule, TableHeader, TableCell };
    Kind kind = Kind::CodeCard;
    RECT rc{};
    std::wstring header;
  };

  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

  void rebuild_fonts();
  void release_fonts();
  HFONT get_math_font(int px, core::MathStyle style);

  std::shared_ptr<MathBox> measure_math(HDC hdc, const core::MathNode& node, int font_px,
                                        bool display_mode, int depth);
  void draw_math(HDC hdc, const MathBox& box, int x, int baseline_y, COLORREF color);

  struct Turn {
    std::string prompt;
    std::string label;
    std::string markdown;
    ReplyImages images;
    std::vector<core::Source> sources;
    std::string status;
    COLORREF status_color = 0;
  };
  void layout_turn(HDC hdc, const Turn& turn, int& y);
  void relayout(bool stick_bottom, bool current_only = false);
  void paint(HDC hdc, const RECT& client);
  [[nodiscard]] int max_scroll() const;
  void clamp_scroll();
  [[nodiscard]] RECT scrollbar_thumb_rect(const RECT& client) const;
  [[nodiscard]] std::size_t hit_test_char(int mx, int my) const;
  [[nodiscard]] std::string hit_test_link(int mx, int my) const;
  [[nodiscard]] std::shared_ptr<ReplyImage> hit_test_image(int mx, int my) const;
  std::weak_ptr<ReplyImage> pressed_image_;
  void copy_selection_to_clipboard(bool copy_all, bool raw_markdown);
  void show_context_menu(int screen_x, int screen_y);

  win32::GdiPlusSession gdi_plus_;
  HWND hwnd_ = nullptr;
  ThemeColors colors_;

  std::string assistant_label_;
  std::vector<Turn> history_;
  Turn current_;
  // Layout before the streaming reply, rebuilt on width or font changes.
  struct LayoutPrefix {
    std::size_t cards, lines, chars;
    int y;
  } prefix_{};

  // Fonts owned by this view
  HFONT body_font_ = nullptr;
  HFONT body_bold_font_ = nullptr;
  HFONT body_italic_font_ = nullptr;
  HFONT body_bold_italic_font_ = nullptr;
  HFONT meta_font_ = nullptr;
  HFONT code_font_ = nullptr;
  HFONT code_bold_font_ = nullptr;
  HFONT code_header_font_ = nullptr;
  HFONT heading_fonts_[6]{};
  std::map<std::pair<int, int>, HFONT> math_fonts_;

  // Laid-out scene
  int layout_width_ = 0;
  int content_height_ = 0;
  int scroll_y_ = 0;
  std::vector<CardRect> cards_;
  std::vector<VisualLine> lines_;
  std::wstring plain_text_;

  // Selection & scrollbar drag state
  std::size_t sel_anchor_ = 0;
  std::size_t sel_focus_ = 0;
  bool selecting_ = false;
  bool dragging_thumb_ = false;
  int thumb_drag_offset_ = 0;
  int thumb_drag_start_scroll_ = 0;
};

} // namespace templlm::ui
