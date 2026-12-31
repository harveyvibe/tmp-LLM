#include "ui/rich_markdown.hpp"

#include "core/utf8.hpp"
#include "ui/image_viewer.hpp"

#include "win32/win_utils.hpp"

// clang-format off
#include <objidl.h>
#include <gdiplus.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shellapi.h>
#include <windowsx.h>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kMarkdownViewClass = L"TempLLMMarkdownViewClass";

enum ContextMenuId : UINT {
  kMenuCopySelection = 5001,
  kMenuCopyAll = 5002,
  kMenuCopyMarkdown = 5003,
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

void fill_rounded_rect(Gdiplus::Graphics& g, float x, float y, float w, float h, float r,
                       COLORREF fill, COLORREF stroke = CLR_INVALID, float stroke_w = 1.0f) {
  if (w <= 0.0f || h <= 0.0f)
    return;
  Gdiplus::GraphicsPath path;
  add_rounded_rect(path, x, y, w, h, r);
  Gdiplus::SolidBrush brush(to_gp(fill));
  g.FillPath(&brush, &path);
  if (stroke != CLR_INVALID) {
    Gdiplus::Pen pen(to_gp(stroke), stroke_w);
    g.DrawPath(&pen, &path);
  }
}

HFONT make_font(const std::wstring& face, int px, int weight, bool italic = false,
                bool underline = false) {
  return CreateFontW(-std::max(8, px), 0, 0, 0, weight, italic ? TRUE : FALSE,
                     underline ? TRUE : FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                     face.c_str());
}

int em(int font_px, double factor) {
  return static_cast<int>(std::llround(font_px * factor));
}

struct InkExtents {
  int ascent = 0;
  int descent = 0;
};

// Vertical extents of the glyphs themselves. Math layout must not use TEXTMETRIC: Cambria Math
// declares an ascent and descent several times the em size to leave room for its tallest glyphs.
InkExtents measure_ink(HDC hdc, const std::wstring& text, int font_px) {
  const InkExtents nominal{em(font_px, 0.72), em(font_px, 0.22)};
  const MAT2 identity{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
  InkExtents out;
  for (const wchar_t c : text) {
    WORD glyph = 0xFFFF;
    GLYPHMETRICS gm{};
    // Glyphs drawn through font fallback (or surrogate pairs) cannot be measured in this font.
    const bool measured =
        GetGlyphIndicesW(hdc, &c, 1, &glyph, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR &&
        glyph != 0xFFFF &&
        GetGlyphOutlineW(hdc, c, GGO_METRICS, &gm, 0, nullptr, &identity) != GDI_ERROR;
    const int top = static_cast<int>(gm.gmptGlyphOrigin.y);
    out.ascent = std::max(out.ascent, measured ? top : nominal.ascent);
    out.descent =
        std::max(out.descent, measured ? static_cast<int>(gm.gmBlackBoxY) - top : nominal.descent);
  }
  return out;
}

void draw_math_text(HDC hdc, HFONT font, const std::wstring& text, int x, int baseline_y,
                    COLORREF color) {
  HGDIOBJ old = SelectObject(hdc, font);
  const UINT old_align = SetTextAlign(hdc, TA_LEFT | TA_BASELINE);
  SetTextColor(hdc, color);
  SetBkMode(hdc, TRANSPARENT);
  ExtTextOutW(hdc, x, baseline_y, 0, nullptr, text.c_str(), static_cast<UINT>(text.size()),
              nullptr);
  SetTextAlign(hdc, old_align);
  SelectObject(hdc, old);
}

bool is_math_operator_spacing(std::string_view t) {
  return t == "+" || t == "\xE2\x88\x92" || t == "=" || t == "<" || t == ">" ||
         t == "\xE2\x89\xA4" || t == "\xE2\x89\xA5" || t == "\xE2\x89\xA0" || t == "\xE2\x89\x88" ||
         t == "\xE2\x89\xA1" || t == "\xC3\x97" || t == "\xC3\xB7" || t == "\xC2\xB1" ||
         t == "\xE2\x88\x93" || t == "\xE2\x86\x92" || t == "\xE2\x87\x92" || t == "\xE2\x87\x94" ||
         t == "\xE2\x88\x88" || t == "\xE2\x88\x89" || t == "\xE2\x8A\x82" || t == "\xE2\x8A\x86" ||
         t == "\xE2\x88\xAA" || t == "\xE2\x88\xA9" || t == "\xE2\x86\xA6" || t == "\xC2\xB7" ||
         t == "\xE2\x8B\x85";
}

bool is_word_wchar(wchar_t c) {
  if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
      c == L'_') {
    return true;
  }
  return c >= 0x00C0 && c != 0x00D7 && c != 0x00F7;
}

void draw_tall_delimiter(Gdiplus::Graphics& g, const std::string& delim, float x, float top,
                         float bottom, float w, COLORREF color) {
  if (delim.empty())
    return;
  const float h = std::max(8.0f, bottom - top);
  const float stroke = std::clamp(h * 0.045f, 1.15f, 2.0f);
  Gdiplus::Pen pen(to_gp(color), stroke);
  pen.SetStartCap(Gdiplus::LineCapRound);
  pen.SetEndCap(Gdiplus::LineCapRound);
  pen.SetLineJoin(Gdiplus::LineJoinRound);

  const float mid_y = top + h * 0.5f;
  const float pad = 1.5f;
  const float x0 = x + pad;
  const float x1 = x + w - pad;
  const float cx = x + w * 0.5f;

  if (delim == "(") {
    Gdiplus::GraphicsPath p;
    p.AddBezier(x1, top + 1.0f, x0, top + h * 0.25f, x0, bottom - h * 0.25f, x1, bottom - 1.0f);
    g.DrawPath(&pen, &p);
  } else if (delim == ")") {
    Gdiplus::GraphicsPath p;
    p.AddBezier(x0, top + 1.0f, x1, top + h * 0.25f, x1, bottom - h * 0.25f, x0, bottom - 1.0f);
    g.DrawPath(&pen, &p);
  } else if (delim == "[") {
    Gdiplus::PointF pts[4] = {
        {x1, top + 1.0f}, {x0, top + 1.0f}, {x0, bottom - 1.0f}, {x1, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 4);
  } else if (delim == "]") {
    Gdiplus::PointF pts[4] = {
        {x0, top + 1.0f}, {x1, top + 1.0f}, {x1, bottom - 1.0f}, {x0, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 4);
  } else if (delim == "{") {
    const float q = std::min(h * 0.18f, w * 0.8f);
    Gdiplus::GraphicsPath p;
    p.AddBezier(x1, top + 1.0f, cx, top + 1.0f, cx, top + q, cx, mid_y - q);
    p.AddBezier(cx, mid_y - q, cx, mid_y, x0, mid_y, x0, mid_y);
    p.AddBezier(x0, mid_y, cx, mid_y, cx, mid_y + q, cx, bottom - q);
    p.AddBezier(cx, bottom - q, cx, bottom - 1.0f, x1, bottom - 1.0f, x1, bottom - 1.0f);
    g.DrawPath(&pen, &p);
  } else if (delim == "}") {
    const float q = std::min(h * 0.18f, w * 0.8f);
    Gdiplus::GraphicsPath p;
    p.AddBezier(x0, top + 1.0f, cx, top + 1.0f, cx, top + q, cx, mid_y - q);
    p.AddBezier(cx, mid_y - q, cx, mid_y, x1, mid_y, x1, mid_y);
    p.AddBezier(x1, mid_y, cx, mid_y, cx, mid_y + q, cx, bottom - q);
    p.AddBezier(cx, bottom - q, cx, bottom - 1.0f, x0, bottom - 1.0f, x0, bottom - 1.0f);
    g.DrawPath(&pen, &p);
  } else if (delim == "|") {
    g.DrawLine(&pen, cx, top + 1.0f, cx, bottom - 1.0f);
  } else if (delim == "\xE2\x80\x96") { // ‖
    g.DrawLine(&pen, cx - 1.6f, top + 1.0f, cx - 1.6f, bottom - 1.0f);
    g.DrawLine(&pen, cx + 1.6f, top + 1.0f, cx + 1.6f, bottom - 1.0f);
  } else if (delim == "\xE2\x9F\xA8") { // ⟨
    Gdiplus::PointF pts[3] = {{x1, top + 1.0f}, {x0, mid_y}, {x1, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "\xE2\x9F\xA9") { // ⟩
    Gdiplus::PointF pts[3] = {{x0, top + 1.0f}, {x1, mid_y}, {x0, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "\xE2\x8C\x8A") { // ⌊
    Gdiplus::PointF pts[3] = {{x0, top + 1.0f}, {x0, bottom - 1.0f}, {x1, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "\xE2\x8C\x8B") { // ⌋
    Gdiplus::PointF pts[3] = {{x1, top + 1.0f}, {x1, bottom - 1.0f}, {x0, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "\xE2\x8C\x88") { // ⌈
    Gdiplus::PointF pts[3] = {{x1, top + 1.0f}, {x0, top + 1.0f}, {x0, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "\xE2\x8C\x89") { // ⌉
    Gdiplus::PointF pts[3] = {{x0, top + 1.0f}, {x1, top + 1.0f}, {x1, bottom - 1.0f}};
    g.DrawLines(&pen, pts, 3);
  } else if (delim == "/") {
    g.DrawLine(&pen, x1, top + 1.0f, x0, bottom - 1.0f);
  } else if (delim == "\\") {
    g.DrawLine(&pen, x0, top + 1.0f, x1, bottom - 1.0f);
  }
}

void write_clipboard_wide(HWND owner, const std::wstring& text) {
  if (text.empty())
    return;
  if (!OpenClipboard(owner))
    return;
  EmptyClipboard();
  const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (mem) {
    void* dst = GlobalLock(mem);
    if (dst) {
      std::memcpy(dst, text.c_str(), bytes);
      GlobalUnlock(mem);
      SetClipboardData(CF_UNICODETEXT, mem);
    } else {
      GlobalFree(mem);
    }
  }
  CloseClipboard();
}

} // namespace

struct RichMarkdownView::MathBox {
  core::MathNodeKind kind = core::MathNodeKind::Row;
  int w = 0;
  int ascent = 0;
  int descent = 0;
  int font_px = 14;
  int axis = 4;
  bool display_mode = false;

  std::wstring text;
  std::string accent_kind;
  std::string left_delim;
  std::string right_delim;
  int left_delim_w = 0;
  int right_delim_w = 0;
  int pad_left = 0;
  int radical_w = 0;
  HFONT font = nullptr;

  struct PlacedChild {
    std::shared_ptr<MathBox> box;
    int dx = 0;
    int dy = 0; // baseline offset relative to parent baseline
  };
  std::vector<PlacedChild> children;

  [[nodiscard]] int height() const noexcept { return ascent + descent; }
};

RichMarkdownView::~RichMarkdownView() {
  release_fonts();
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

bool RichMarkdownView::create(HWND parent, int control_id, int x, int y, int width, int height) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = RichMarkdownView::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    wc.lpszClassName = kMarkdownViewClass;
    RegisterClassExW(&wc);
    registered = true;
  }

  hwnd_ = CreateWindowExW(0, kMarkdownViewClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, x, y,
                          width, height, parent,
                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(control_id)),
                          GetModuleHandleW(nullptr), this);
  return hwnd_ != nullptr;
}

void RichMarkdownView::move(int x, int y, int width, int height) {
  if (!hwnd_)
    return;
  MoveWindow(hwnd_, x, y, width, height, TRUE);
}

void RichMarkdownView::release_fonts() {
  auto del = [](HFONT& f) {
    if (f) {
      DeleteObject(f);
      f = nullptr;
    }
  };
  del(body_font_);
  del(body_bold_font_);
  del(body_italic_font_);
  del(body_bold_italic_font_);
  del(meta_font_);
  del(code_font_);
  del(code_bold_font_);
  del(code_header_font_);
  for (HFONT& hf : heading_fonts_) {
    del(hf);
  }
  for (auto& [key, f] : math_fonts_) {
    if (f)
      DeleteObject(f);
  }
  math_fonts_.clear();
}

void RichMarkdownView::rebuild_fonts() {
  release_fonts();
  const double s = colors_.scale;
  const int body_px = std::max(11, static_cast<int>(std::llround(colors_.response_font_px * s)));
  const int meta_px = std::max(10, static_cast<int>(std::llround((colors_.ui_font_px - 1) * s)));
  const int code_px = std::max(10, static_cast<int>(std::llround(colors_.code_font_px * s)));

  body_font_ = make_font(colors_.response_font_name, body_px, FW_NORMAL);
  body_bold_font_ = make_font(colors_.response_font_name, body_px, FW_SEMIBOLD);
  body_italic_font_ = make_font(colors_.response_font_name, body_px, FW_NORMAL, true);
  body_bold_italic_font_ = make_font(colors_.response_font_name, body_px, FW_SEMIBOLD, true);
  meta_font_ = make_font(colors_.ui_font_name, meta_px, FW_NORMAL);
  code_font_ = make_font(colors_.code_font_name, code_px, FW_NORMAL);
  code_bold_font_ = make_font(colors_.code_font_name, code_px, FW_SEMIBOLD);
  code_header_font_ = make_font(colors_.ui_font_name, std::max(10, code_px - 1), FW_SEMIBOLD);

  const int deltas[6] = {6, 4, 3, 2, 1, 1};
  for (int i = 0; i < 6; ++i) {
    const int hpx =
        std::max(12, static_cast<int>(std::llround((colors_.response_font_px + deltas[i]) * s)));
    heading_fonts_[i] = make_font(colors_.response_font_name, hpx, FW_BOLD);
  }
}

HFONT RichMarkdownView::get_math_font(int px, core::MathStyle style) {
  const int clamped = std::clamp(px, 9, 48);
  const auto key = std::make_pair(clamped, static_cast<int>(style));
  if (const auto it = math_fonts_.find(key); it != math_fonts_.end()) {
    return it->second;
  }
  const std::wstring face =
      (style == core::MathStyle::Monospace) ? colors_.code_font_name : L"Cambria Math";
  const int weight = (style == core::MathStyle::Bold) ? FW_BOLD : FW_NORMAL;
  const bool italic = (style == core::MathStyle::Italic);
  HFONT f = make_font(face, clamped, weight, italic);
  math_fonts_.emplace(key, f);
  return f;
}

void RichMarkdownView::apply_theme(const ResolvedTheme& theme) {
  colors_.is_dark = theme.is_dark;
  colors_.scale = theme.scale_factor;
  colors_.background = theme.surface;
  colors_.foreground = theme.foreground;
  colors_.muted_text = theme.muted_text;
  colors_.accent = theme.accent;
  colors_.link = theme.link;
  colors_.code_bg = theme.code_bg;
  colors_.code_border = theme.code_border;
  colors_.code_block_bg = theme.code_block_bg;
  colors_.border = theme.border;
  colors_.selection_bg = theme.selection_bg;
  colors_.scrollbar_thumb = theme.scrollbar_thumb;
  colors_.ui_font_name = theme.ui_font_name;
  colors_.response_font_name = theme.response_font_name;
  colors_.code_font_name = theme.code_font_name;
  colors_.ui_font_px = theme.ui_font_px;
  colors_.response_font_px = theme.response_font_px;
  colors_.code_font_px = theme.code_font_px;

  rebuild_fonts();
  relayout(false);
  if (hwnd_)
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void RichMarkdownView::set_assistant_label(std::string_view label) {
  if (assistant_label_ == label)
    return;
  assistant_label_.assign(label);
  relayout(false);
  if (hwnd_)
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void RichMarkdownView::clear() {
  history_.clear();
  current_ = {};
  prefix_ = {};
  sel_anchor_ = 0;
  sel_focus_ = 0;
  scroll_y_ = 0;
  cards_.clear();
  lines_.clear();
  plain_text_.clear();
  content_height_ = 0;
  if (hwnd_)
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void RichMarkdownView::begin_turn(std::string prompt, const ResolvedTheme& theme) {
  if (!current_.prompt.empty())
    history_.push_back(std::move(current_));
  current_ = {};
  current_.prompt = std::move(prompt);
  current_.label = assistant_label_;
  prefix_ = {};
  set_plain_status("Preparing request...", theme.muted_text, theme);
}

void RichMarkdownView::set_plain_status(std::string_view text, COLORREF color,
                                        const ResolvedTheme& theme) {
  if (!hwnd_)
    return;
  if (body_font_ == nullptr)
    apply_theme(theme);
  const bool follow = !prefix_.y || max_scroll() - scroll_y_ <= 28 * colors_.scale;
  current_.images.clear();
  current_.sources.clear();
  current_.status.assign(text);
  current_.status_color = color;
  current_.markdown.clear();
  sel_anchor_ = sel_focus_ = 0;
  relayout(follow, true);
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void RichMarkdownView::set_markdown(std::string_view markdown,
                                    const std::vector<core::Source>& sources,
                                    const ResolvedTheme& theme, ReplyImages images) {
  if (!hwnd_)
    return;
  if (body_font_ == nullptr)
    apply_theme(theme);
  const bool near_bottom = (max_scroll() - scroll_y_) <= static_cast<int>(28 * colors_.scale);
  current_.status.clear();
  current_.markdown.assign(markdown);
  current_.images = std::move(images);
  current_.sources = sources;
  sel_anchor_ = sel_focus_ = 0;
  relayout(near_bottom, true);
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void RichMarkdownView::handle_notify_link(NMHDR*) {
  // Links are handled directly inside RichMarkdownView mouse events.
}

std::shared_ptr<RichMarkdownView::MathBox>
RichMarkdownView::measure_math(HDC hdc, const core::MathNode& node, int font_px, bool display_mode,
                               int depth) {
  auto box = std::make_shared<MathBox>();
  box->kind = node.kind;
  box->font_px = font_px;
  box->display_mode = display_mode;
  box->axis = std::max(3, static_cast<int>(std::llround(font_px * 0.30)));

  if (depth > 28) {
    return box;
  }

  switch (node.kind) {
  case core::MathNodeKind::Text: {
    box->font = get_math_font(font_px, node.style);
    box->text = win32::utf8_to_wide(node.text);
    HGDIOBJ old = SelectObject(hdc, box->font);
    const InkExtents ink = measure_ink(hdc, box->text, font_px);
    SIZE sz{};
    if (!box->text.empty()) {
      GetTextExtentPoint32W(hdc, box->text.c_str(), static_cast<int>(box->text.size()), &sz);
    }
    SelectObject(hdc, old);
    const int op_pad = is_math_operator_spacing(node.text) ? std::max(2, font_px / 5) : 0;
    const int italic_extra =
        (node.style == core::MathStyle::Italic) ? std::max(1, font_px / 10) : 0;
    box->pad_left = op_pad;
    const int punct_pad = (node.text == "," || node.text == ";") ? em(font_px, 0.17) : 0;
    box->w = sz.cx + op_pad * 2 + italic_extra + punct_pad;
    box->ascent = ink.ascent;
    box->descent = ink.descent;
    break;
  }
  case core::MathNodeKind::Space: {
    box->w = std::max(0, static_cast<int>(std::llround(node.space_em * font_px)));
    box->ascent = static_cast<int>(std::llround(font_px * 0.72));
    box->descent = static_cast<int>(std::llround(font_px * 0.22));
    break;
  }
  case core::MathNodeKind::Row: {
    int cur_x = 0;
    // Only the outermost row reserves a full text line; nested rows stay tight to their glyphs.
    int max_asc = depth == 0 ? em(font_px, 0.72) : 0;
    int max_desc = depth == 0 ? em(font_px, 0.22) : 0;
    for (const auto& ch : node.children) {
      auto cb = measure_math(hdc, ch, font_px, display_mode, depth + 1);
      if (cb->w == 0 && cb->children.empty() && cb->text.empty())
        continue;
      box->children.push_back({cb, cur_x, 0});
      cur_x += cb->w;
      max_asc = std::max(max_asc, cb->ascent);
      max_desc = std::max(max_desc, cb->descent);
    }
    box->w = cur_x;
    box->ascent = max_asc;
    box->descent = max_desc;
    break;
  }
  case core::MathNodeKind::Frac: {
    const int sub_px =
        std::max(10, static_cast<int>(std::llround(font_px * (display_mode ? 0.88 : 0.78))));
    auto num = node.children.size() >= 1
                   ? measure_math(hdc, node.children[0], sub_px, false, depth + 1)
                   : std::make_shared<MathBox>();
    auto den = node.children.size() >= 2
                   ? measure_math(hdc, node.children[1], sub_px, false, depth + 1)
                   : std::make_shared<MathBox>();
    const int hpad = std::max(3, font_px / 5);
    const int vgap = std::max(3, em(font_px, 0.22));
    const int inner_w = std::max(num->w, den->w);
    box->w = inner_w + hpad * 2;

    const int num_x = (box->w - num->w) / 2;
    const int den_x = (box->w - den->w) / 2;
    const int num_dy = -(box->axis + vgap + num->descent);
    const int den_dy = -box->axis + vgap + den->ascent;

    box->children.push_back({num, num_x, num_dy});
    box->children.push_back({den, den_x, den_dy});
    box->ascent = box->axis + vgap + num->height();
    box->descent = std::max(box->axis, den->height() + vgap - box->axis);
    break;
  }
  case core::MathNodeKind::Sqrt: {
    auto rad = !node.children.empty()
                   ? measure_math(hdc, node.children[0], font_px, display_mode, depth + 1)
                   : std::make_shared<MathBox>();
    std::shared_ptr<MathBox> idx;
    if (node.children.size() >= 2) {
      const int idx_px = std::max(9, static_cast<int>(std::llround(font_px * 0.60)));
      idx = measure_math(hdc, node.children[1], idx_px, false, depth + 1);
    }
    const int hook_w = std::max(10, static_cast<int>(std::llround(font_px * 0.62)));
    const int idx_extra = idx ? std::max(0, idx->w - hook_w / 2) : 0;
    const int top_pad = std::max(3, font_px / 5);
    const int right_pad = std::max(3, font_px / 6);

    box->radical_w = hook_w;
    box->pad_left = idx_extra;
    box->w = idx_extra + hook_w + rad->w + right_pad;
    box->ascent = std::max(rad->ascent, em(font_px, 0.60)) + top_pad;
    box->descent = std::max(rad->descent, 2);

    box->children.push_back({rad, idx_extra + hook_w, 0});
    if (idx) {
      const int idx_dy = -(box->ascent / 2);
      box->children.push_back({idx, 0, idx_dy});
    }
    break;
  }
  case core::MathNodeKind::Script: {
    auto base = !node.children.empty()
                    ? measure_math(hdc, node.children[0], font_px, display_mode, depth + 1)
                    : std::make_shared<MathBox>();
    const int scr_px = std::max(9, static_cast<int>(std::llround(font_px * 0.68)));
    std::shared_ptr<MathBox> sub;
    std::shared_ptr<MathBox> sup;
    if (node.children.size() >= 2 &&
        !(node.children[1].kind == core::MathNodeKind::Row && node.children[1].children.empty())) {
      sub = measure_math(hdc, node.children[1], scr_px, false, depth + 1);
    }
    if (node.children.size() >= 3 &&
        !(node.children[2].kind == core::MathNodeKind::Row && node.children[2].children.empty())) {
      sup = measure_math(hdc, node.children[2], scr_px, false, depth + 1);
    }

    // Scripts on a plain symbol sit at fixed offsets; on taller bases they follow its corners.
    const bool plain_base = base->kind == core::MathNodeKind::Text;
    int sup_shift = 0;
    int sub_shift = 0;
    if (sup) {
      sup_shift = std::max({em(font_px, 0.40), sup->descent + em(font_px, 0.12),
                            plain_base ? 0 : base->ascent - em(font_px, 0.28)});
    }
    if (sub) {
      sub_shift = std::max({em(font_px, 0.20), sub->ascent - em(font_px, 0.36),
                            plain_base ? 0 : base->descent + em(font_px, 0.06)});
    }
    if (sup && sub) {
      const int min_gap = std::max(1, em(font_px, 0.12));
      sub_shift = std::max(sub_shift, min_gap + sub->ascent + sup->descent - sup_shift);
    }

    int max_asc = base->ascent;
    int max_desc = base->descent;
    int extra_w = 0;

    box->children.push_back({base, 0, 0});
    if (sub) {
      box->children.push_back({sub, base->w, sub_shift});
      max_desc = std::max(max_desc, sub_shift + sub->descent);
      extra_w = std::max(extra_w, sub->w);
    }
    if (sup) {
      box->children.push_back({sup, base->w + 1, -sup_shift});
      max_asc = std::max(max_asc, sup_shift + sup->ascent);
      extra_w = std::max(extra_w, sup->w + 1);
    }
    box->w = base->w + extra_w + std::max(1, em(font_px, 0.06));
    box->ascent = max_asc;
    box->descent = max_desc;
    break;
  }
  case core::MathNodeKind::BigOp: {
    const bool is_word_op = !node.text.empty() && static_cast<unsigned char>(node.text[0]) < 128;
    const int op_px = is_word_op
                          ? font_px
                          : static_cast<int>(std::llround(font_px * (display_mode ? 1.50 : 1.15)));
    box->font = get_math_font(op_px, core::MathStyle::Normal);
    box->text = win32::utf8_to_wide(node.text);
    HGDIOBJ old = SelectObject(hdc, box->font);
    const InkExtents ink = measure_ink(hdc, box->text, op_px);
    SIZE sz{};
    GetTextExtentPoint32W(hdc, box->text.c_str(), static_cast<int>(box->text.size()), &sz);
    SelectObject(hdc, old);

    const int lim_px = std::max(9, static_cast<int>(std::llround(font_px * 0.68)));
    std::shared_ptr<MathBox> lo;
    std::shared_ptr<MathBox> hi;
    if (node.children.size() >= 1 &&
        !(node.children[0].kind == core::MathNodeKind::Row && node.children[0].children.empty())) {
      lo = measure_math(hdc, node.children[0], lim_px, false, depth + 1);
    }
    if (node.children.size() >= 2 &&
        !(node.children[1].kind == core::MathNodeKind::Row && node.children[1].children.empty())) {
      hi = measure_math(hdc, node.children[1], lim_px, false, depth + 1);
    }

    const int pad = std::max(3, font_px / 5);
    if (display_mode) {
      const int col_w = std::max({static_cast<int>(sz.cx), lo ? lo->w : 0, hi ? hi->w : 0});
      box->w = col_w + pad * 2;
      box->pad_left = (box->w - sz.cx) / 2;
      int asc = ink.ascent;
      int desc = ink.descent;
      if (hi) {
        const int hi_dy = -(ink.ascent + 2 + hi->descent);
        box->children.push_back({hi, (box->w - hi->w) / 2, hi_dy});
        asc = ink.ascent + 2 + hi->height();
      }
      if (lo) {
        const int lo_dy = ink.descent + 2 + lo->ascent;
        box->children.push_back({lo, (box->w - lo->w) / 2, lo_dy});
        desc = ink.descent + 2 + lo->height();
      }
      box->ascent = asc;
      box->descent = desc;
    } else {
      box->pad_left = pad / 2;
      int asc = ink.ascent;
      int desc = ink.descent;
      int lim_w = 0;
      const int lim_x = box->pad_left + sz.cx + 1;
      if (hi) {
        const int hi_dy = -(ink.ascent * 55 / 100);
        box->children.push_back({hi, lim_x, hi_dy});
        asc = std::max(asc, -hi_dy + hi->ascent);
        lim_w = std::max(lim_w, hi->w);
      }
      if (lo) {
        const int lo_dy = ink.descent + lo->ascent / 2;
        box->children.push_back({lo, lim_x, lo_dy});
        desc = std::max(desc, lo_dy + lo->descent);
        lim_w = std::max(lim_w, lo->w);
      }
      box->w = lim_x + lim_w + pad;
      box->ascent = asc;
      box->descent = desc;
    }
    break;
  }
  case core::MathNodeKind::Accent: {
    box->accent_kind = node.text;
    auto inner = !node.children.empty()
                     ? measure_math(hdc, node.children[0], font_px, display_mode, depth + 1)
                     : std::make_shared<MathBox>();
    const int extra = std::max(5, em(font_px, 0.34));
    box->w = std::max(inner->w, font_px / 2);
    const int ix = (box->w - inner->w) / 2;
    box->children.push_back({inner, ix, 0});
    if (node.text == "underline") {
      box->ascent = inner->ascent;
      box->descent = inner->descent + extra;
    } else {
      box->ascent = inner->ascent + extra;
      box->descent = inner->descent;
    }
    break;
  }
  case core::MathNodeKind::Delimited: {
    box->left_delim = node.left_delim;
    box->right_delim = node.right_delim;
    auto inner = !node.children.empty()
                     ? measure_math(hdc, node.children[0], font_px, display_mode, depth + 1)
                     : std::make_shared<MathBox>();
    const int dw = std::max(7, static_cast<int>(std::llround(font_px * 0.45)));
    box->left_delim_w = node.left_delim.empty() ? 0 : dw;
    box->right_delim_w = node.right_delim.empty() ? 0 : dw;
    box->w = box->left_delim_w + inner->w + box->right_delim_w;
    box->ascent = std::max(inner->ascent, em(font_px, 0.70)) + 2;
    box->descent = std::max(inner->descent, em(font_px, 0.20)) + 2;
    box->children.push_back({inner, box->left_delim_w, 0});
    break;
  }
  case core::MathNodeKind::Matrix: {
    box->left_delim = node.left_delim;
    box->right_delim = node.right_delim;
    const std::size_t cols = std::max<std::size_t>(1, node.matrix_cols);
    const std::size_t rows = (node.children.size() + cols - 1) / cols;
    const int cell_px =
        std::max(10, static_cast<int>(std::llround(font_px * (display_mode ? 0.92 : 0.80))));

    std::vector<std::shared_ptr<MathBox>> cells(rows * cols);
    std::vector<int> col_w(cols, 0);
    std::vector<int> row_asc(rows, cell_px * 7 / 10);
    std::vector<int> row_desc(rows, cell_px / 4);

    for (std::size_t r = 0; r < rows; ++r) {
      for (std::size_t c = 0; c < cols; ++c) {
        const std::size_t idx = r * cols + c;
        auto cb = (idx < node.children.size())
                      ? measure_math(hdc, node.children[idx], cell_px, false, depth + 1)
                      : std::make_shared<MathBox>();
        col_w[c] = std::max(col_w[c], cb->w);
        row_asc[r] = std::max(row_asc[r], cb->ascent);
        row_desc[r] = std::max(row_desc[r], cb->descent);
        cells[idx] = std::move(cb);
      }
    }

    const int col_gap = std::max(10, font_px * 3 / 4);
    const int row_gap = std::max(5, font_px / 3);
    int total_h = 0;
    for (std::size_t r = 0; r < rows; ++r) {
      total_h += row_asc[r] + row_desc[r];
      if (r + 1 < rows)
        total_h += row_gap;
    }
    int inner_w = 0;
    for (std::size_t c = 0; c < cols; ++c) {
      inner_w += col_w[c];
      if (c + 1 < cols)
        inner_w += col_gap;
    }

    const int dw = std::max(9, static_cast<int>(std::llround(font_px * 0.55)));
    box->left_delim_w = node.left_delim.empty() ? 0 : dw;
    box->right_delim_w = node.right_delim.empty() ? 0 : dw;
    const int hpad = 3;
    box->w = box->left_delim_w + hpad + inner_w + hpad + box->right_delim_w;
    box->ascent = total_h / 2 + box->axis;
    box->descent = std::max(2, total_h - box->ascent);

    const bool left_align = (node.left_delim == "{" && node.right_delim.empty()); // cases
    int cur_y = -box->ascent;
    for (std::size_t r = 0; r < rows; ++r) {
      const int row_base = cur_y + row_asc[r];
      int cur_x = box->left_delim_w + hpad;
      for (std::size_t c = 0; c < cols; ++c) {
        const auto& cb = cells[r * cols + c];
        const int cx = left_align ? cur_x : (cur_x + (col_w[c] - cb->w) / 2);
        box->children.push_back({cb, cx, row_base});
        cur_x += col_w[c] + col_gap;
      }
      cur_y += row_asc[r] + row_desc[r] + row_gap;
    }
    break;
  }
  }
  return box;
}

void RichMarkdownView::draw_math(HDC hdc, const MathBox& box, int x, int baseline_y,
                                 COLORREF color) {
  switch (box.kind) {
  case core::MathNodeKind::Text: {
    if (!box.text.empty() && box.font) {
      draw_math_text(hdc, box.font, box.text, x + box.pad_left, baseline_y, color);
    }
    break;
  }
  case core::MathNodeKind::Space:
    break;
  case core::MathNodeKind::Row:
  case core::MathNodeKind::Script: {
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    break;
  }
  case core::MathNodeKind::Frac: {
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float bar_y = static_cast<float>(baseline_y - box.axis);
    const float stroke = std::max(1.0f, static_cast<float>(box.font_px) * 0.075f);
    Gdiplus::Pen pen(to_gp(color), stroke);
    g.DrawLine(&pen, static_cast<float>(x + 1), bar_y, static_cast<float>(x + box.w - 1), bar_y);
    break;
  }
  case core::MathNodeKind::Sqrt: {
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float stroke = std::max(1.1f, static_cast<float>(box.font_px) * 0.075f);
    Gdiplus::Pen pen(to_gp(color), stroke);
    pen.SetLineJoin(Gdiplus::LineJoinMiter);

    const float rx = static_cast<float>(x + box.pad_left);
    const float rw = static_cast<float>(box.radical_w);
    const float top_y = static_cast<float>(baseline_y - box.ascent + 1);
    const float bot_y = static_cast<float>(baseline_y + box.descent - 1);
    const float mid_y = top_y + (bot_y - top_y) * 0.56f;

    Gdiplus::PointF pts[5] = {
        {rx + rw * 0.05f, mid_y + 1.5f},
        {rx + rw * 0.28f, mid_y},
        {rx + rw * 0.52f, bot_y},
        {rx + rw * 0.96f, top_y},
        {static_cast<float>(x + box.w - 1), top_y},
    };
    g.DrawLines(&pen, pts, 5);
    break;
  }
  case core::MathNodeKind::BigOp: {
    if (!box.text.empty() && box.font) {
      draw_math_text(hdc, box.font, box.text, x + box.pad_left, baseline_y, color);
    }
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    break;
  }
  case core::MathNodeKind::Accent: {
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen(to_gp(color), std::max(1.0f, static_cast<float>(box.font_px) * 0.075f));
    const float u = std::max(1.0f, static_cast<float>(box.font_px) / 16.0f);
    float x0 = static_cast<float>(x + 1);
    float x1 = static_cast<float>(x + box.w - 1);
    const float cx = (x0 + x1) * 0.5f;
    const float top_y = static_cast<float>(baseline_y - box.ascent) + u;
    if ((box.accent_kind == "hat" || box.accent_kind == "tilde") && x1 - x0 < 18.0f * u) {
      // Over a single letter: fixed width, nudged right to follow the italic slant.
      x0 = cx - 3.2f * u;
      x1 = cx + 4.8f * u;
    }
    if (box.accent_kind == "bar") {
      g.DrawLine(&pen, x0, top_y + u, x1, top_y + u);
    } else if (box.accent_kind == "underline") {
      const float bot_y = static_cast<float>(baseline_y + box.descent - 2);
      g.DrawLine(&pen, x0, bot_y, x1, bot_y);
    } else if (box.accent_kind == "hat") {
      const Gdiplus::PointF pts[3] = {
          {x0, top_y + 2.8f * u}, {(x0 + x1) * 0.5f, top_y}, {x1, top_y + 2.8f * u}};
      g.DrawLines(&pen, pts, 3);
    } else if (box.accent_kind == "vec") {
      const float y = top_y + 1.8f * u;
      g.DrawLine(&pen, x0, y, x1, y);
      g.DrawLine(&pen, x1 - 2.6f * u, y - 1.8f * u, x1, y);
      g.DrawLine(&pen, x1 - 2.6f * u, y + 1.8f * u, x1, y);
    } else if (box.accent_kind == "tilde") {
      const float y = top_y + 1.2f * u;
      g.DrawBezier(&pen, x0, y + 1.2f * u, x0 + (x1 - x0) * 0.33f, y - 2.5f * u,
                   x0 + (x1 - x0) * 0.66f, y + 3.5f * u, x1, y - 0.8f * u);
    } else if (box.accent_kind == "dot") {
      Gdiplus::SolidBrush br(to_gp(color));
      g.FillEllipse(&br, cx - 0.4f * u, top_y, 2.2f * u, 2.2f * u);
    } else if (box.accent_kind == "ddot") {
      Gdiplus::SolidBrush br(to_gp(color));
      g.FillEllipse(&br, cx - 2.4f * u, top_y, 2.2f * u, 2.2f * u);
      g.FillEllipse(&br, cx + 1.6f * u, top_y, 2.2f * u, 2.2f * u);
    }
    break;
  }
  case core::MathNodeKind::Delimited:
  case core::MathNodeKind::Matrix: {
    for (const auto& ch : box.children) {
      draw_math(hdc, *ch.box, x + ch.dx, baseline_y + ch.dy, color);
    }
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float top_y = static_cast<float>(baseline_y - box.ascent);
    const float bot_y = static_cast<float>(baseline_y + box.descent);
    if (box.left_delim_w > 0) {
      draw_tall_delimiter(g, box.left_delim, static_cast<float>(x), top_y, bot_y,
                          static_cast<float>(box.left_delim_w), color);
    }
    if (box.right_delim_w > 0) {
      draw_tall_delimiter(g, box.right_delim, static_cast<float>(x + box.w - box.right_delim_w),
                          top_y, bot_y, static_cast<float>(box.right_delim_w), color);
    }
    break;
  }
  }
}

void RichMarkdownView::relayout(bool stick_bottom, bool current_only) {
  if (!hwnd_ || !body_font_)
    return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int width = rc.right - rc.left;
  if (width <= 20)
    return;
  HDC hdc = GetDC(hwnd_);
  if (!hdc)
    return;

  const int pad = static_cast<int>(std::llround(14 * colors_.scale));
  if (!current_only || !prefix_.y || width != layout_width_) {
    layout_width_ = width;
    cards_.clear();
    lines_.clear();
    plain_text_.clear();
    int y = pad;
    for (const auto& turn : history_) {
      layout_turn(hdc, turn, y);
      y += pad;
    }
    prefix_ = {cards_.size(), lines_.size(), plain_text_.size(), y};
  } else {
    cards_.resize(prefix_.cards);
    lines_.resize(prefix_.lines);
    plain_text_.resize(prefix_.chars);
  }
  int y = prefix_.y;
  layout_turn(hdc, current_, y);
  content_height_ = lines_.empty() && cards_.empty() ? 0 : y + pad;
  ReleaseDC(hwnd_, hdc);
  if (stick_bottom)
    scroll_y_ = max_scroll();
  else
    clamp_scroll();
}

void RichMarkdownView::layout_turn(HDC hdc, const Turn& turn, int& y) {
  const double s = colors_.scale;
  const int pad_x = static_cast<int>(std::llround(20 * s));
  const int scrollbar_reserve = static_cast<int>(std::llround(10 * s));
  const int content_left = pad_x;
  const int content_w = std::max(80, layout_width_ - pad_x * 2 - scrollbar_reserve);

  auto measure_text = [&](HFONT font, std::wstring_view text, int& out_ascent, int& out_h) -> int {
    HGDIOBJ old = SelectObject(hdc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(hdc, &tm);
    SIZE sz{};
    if (!text.empty()) {
      GetTextExtentPoint32W(hdc, text.data(), static_cast<int>(text.size()), &sz);
    }
    SelectObject(hdc, old);
    out_ascent = tm.tmAscent;
    out_h = tm.tmHeight;
    return sz.cx;
  };

  auto append_plain_sep = [&]() {
    if (!plain_text_.empty() && plain_text_.back() != L'\n') {
      plain_text_.push_back(L'\n');
    }
  };

  // Helper to flow inline items (words, code pills, inline math) within [left_x, left_x + max_w].
  struct FlowItem {
    Segment::Kind kind = Segment::Kind::Text;
    std::wstring text;
    std::string url;
    COLORREF color = 0;
    HFONT font = nullptr;
    bool underline = false;
    bool bold = false;
    std::shared_ptr<MathBox> math;
    std::shared_ptr<ReplyImage> image;
    int w = 0;
    int h = 0;
    int baseline = 0;
  };

  auto flow_items = [&](const std::vector<FlowItem>& items, int left_x, int max_w, int extra_lead,
                        const std::wstring& prefix_marker, COLORREF marker_color, HFONT marker_font,
                        int marker_x, bool literal = false) {
    VisualLine cur;
    int cur_x = left_x;
    bool first_line = true;

    auto commit_line = [&]() {
      if (cur.segments.empty() && !first_line)
        return;
      int max_asc = 0;
      int max_desc = 0;
      for (const auto& seg : cur.segments) {
        max_asc = std::max(max_asc, seg.baseline);
        max_desc = std::max(max_desc, seg.h - seg.baseline);
      }
      if (max_asc == 0 && max_desc == 0) {
        int asc = 0;
        int h = 0;
        (void)measure_text(body_font_, L"Ay", asc, h);
        max_asc = asc;
        max_desc = h - asc;
      }

      if (first_line && !prefix_marker.empty()) {
        int masc = 0;
        int mh = 0;
        const int mw = measure_text(marker_font, prefix_marker, masc, mh);
        max_asc = std::max(max_asc, masc);
        max_desc = std::max(max_desc, mh - masc);
        Segment mseg;
        mseg.kind = Segment::Kind::Text;
        mseg.x = marker_x;
        mseg.y = y + (max_asc - masc);
        mseg.w = mw;
        mseg.h = mh;
        mseg.baseline = masc;
        mseg.text = prefix_marker;
        mseg.color = marker_color;
        mseg.font = marker_font;
        mseg.text_start = plain_text_.size();
        mseg.text_end = plain_text_.size();
        cur.segments.insert(cur.segments.begin(), std::move(mseg));
      }

      cur.y = y;
      cur.baseline = max_asc;
      cur.h = max_asc + max_desc + extra_lead;
      for (auto& seg : cur.segments) {
        seg.y = y + (max_asc - seg.baseline);
      }
      lines_.push_back(std::move(cur));
      y += lines_.back().h;
      cur = VisualLine{};
      cur_x = left_x;
      first_line = false;
    };

    for (const auto& it : items) {
      if (it.image) {
        if (!cur.segments.empty())
          commit_line();
        Segment seg;
        seg.kind = Segment::Kind::Image;
        seg.image = it.image;
        auto& bitmap = *it.image->bitmap;
        seg.w = std::min(max_w, static_cast<int>(bitmap.GetWidth()));
        seg.h = std::max(1, MulDiv(seg.w, bitmap.GetHeight(), bitmap.GetWidth()));
        seg.x = left_x;
        seg.baseline = seg.h;
        seg.text_start = plain_text_.size();
        plain_text_.append(it.text);
        seg.text_end = plain_text_.size();
        cur.segments.push_back(std::move(seg));
        commit_line();
        continue;
      }
      // Skip leading whitespace on a fresh wrapped line
      if (!literal && cur.segments.empty() && it.kind == Segment::Kind::Text && it.text == L" ") {
        continue;
      }

      // Wrap if overflowing
      if (!cur.segments.empty() && (cur_x - left_x) + it.w > max_w) {
        commit_line();
        if (!literal && it.kind == Segment::Kind::Text && it.text == L" ") {
          continue;
        }
      }

      // Break overlong single word cleanly if needed
      if (it.kind == Segment::Kind::Text && it.w > max_w && it.text.size() > 1) {
        std::size_t off = 0;
        while (off < it.text.size()) {
          const int avail = std::max(24, max_w - (cur_x - left_x));
          HGDIOBJ old = SelectObject(hdc, it.font);
          INT fit = 0;
          SIZE sz{};
          GetTextExtentExPointW(hdc, it.text.data() + off, static_cast<int>(it.text.size() - off),
                                avail, &fit, nullptr, &sz);
          SelectObject(hdc, old);
          const std::size_t take = static_cast<std::size_t>(std::max<INT>(1, fit));
          std::wstring piece = it.text.substr(off, take);
          int asc = 0;
          int h = 0;
          const int pw = measure_text(it.font, piece, asc, h);

          Segment seg;
          seg.kind = Segment::Kind::Text;
          seg.x = cur_x;
          seg.w = pw;
          seg.h = h;
          seg.baseline = asc;
          seg.url = it.url;
          seg.color = it.color;
          seg.font = it.font;
          seg.underline = it.underline;
          seg.bold = it.bold;
          seg.text_start = plain_text_.size();
          plain_text_.append(piece);
          seg.text_end = plain_text_.size();
          seg.text = std::move(piece);
          cur.segments.push_back(std::move(seg));
          cur_x += pw;
          off += take;
          if (off < it.text.size()) {
            commit_line();
          }
        }
        continue;
      }

      Segment seg;
      seg.kind = it.kind;
      seg.x = cur_x;
      seg.w = it.w;
      seg.h = it.h;
      seg.baseline = it.baseline;
      seg.url = it.url;
      seg.color = it.color;
      seg.font = it.font;
      seg.underline = it.underline;
      seg.bold = it.bold;
      seg.math = it.math;
      seg.text_start = plain_text_.size();
      plain_text_.append(it.text);
      seg.text_end = plain_text_.size();
      seg.text = it.text;
      cur.segments.push_back(std::move(seg));
      cur_x += it.w;
    }

    if (!cur.segments.empty() || (literal && items.empty())) {
      commit_line();
    }
    append_plain_sep();
  };

  auto build_flow_from_spans = [&](const std::vector<core::InlineSpan>& spans, HFONT base_font,
                                   COLORREF base_color, bool heading_mode, bool italic_base) {
    std::vector<FlowItem> items;
    const int pill_pad_x = static_cast<int>(std::llround(6 * s));
    const int pill_pad_y = static_cast<int>(std::llround(2 * s));
    const int math_px =
        std::max(12, static_cast<int>(std::llround((colors_.response_font_px + 1) * s)));

    auto push_text_tokens = [&](const std::wstring& wtext, HFONT font, COLORREF color,
                                const std::string& url, bool underline, bool bold) {
      std::size_t i = 0;
      while (i < wtext.size()) {
        std::size_t j = i;
        if (wtext[i] == L' ') {
          j = i + 1;
        } else {
          while (j < wtext.size() && wtext[j] != L' ')
            ++j;
        }
        std::wstring tok = wtext.substr(i, j - i);
        int asc = 0;
        int h = 0;
        const int tw = measure_text(font, tok, asc, h);
        FlowItem fi;
        fi.kind = Segment::Kind::Text;
        fi.text = std::move(tok);
        fi.url = url;
        fi.color = color;
        fi.font = font;
        fi.underline = underline;
        fi.bold = bold;
        fi.w = tw;
        fi.h = h;
        fi.baseline = asc;
        items.push_back(std::move(fi));
        i = j;
      }
    };

    for (const auto& sp : spans) {
      switch (sp.style) {
      case core::InlineStyle::Plain:
        push_text_tokens(win32::utf8_to_wide(sp.text), italic_base ? body_italic_font_ : base_font,
                         base_color, {}, false, heading_mode);
        break;
      case core::InlineStyle::Bold:
        push_text_tokens(win32::utf8_to_wide(sp.text), heading_mode ? base_font : body_bold_font_,
                         colors_.foreground, {}, false, true);
        break;
      case core::InlineStyle::Italic:
        push_text_tokens(win32::utf8_to_wide(sp.text), body_italic_font_, colors_.muted_text, {},
                         false, false);
        break;
      case core::InlineStyle::BoldItalic:
        push_text_tokens(win32::utf8_to_wide(sp.text), body_bold_italic_font_, colors_.foreground,
                         {}, false, true);
        break;
      case core::InlineStyle::Code:
      case core::InlineStyle::BoldCode: {
        const bool is_bc = (sp.style == core::InlineStyle::BoldCode);
        HFONT cf = is_bc ? code_bold_font_ : code_font_;
        std::wstring wcode = win32::utf8_to_wide(sp.text);
        int asc = 0;
        int h = 0;
        const int tw = measure_text(cf, wcode, asc, h);
        FlowItem fi;
        fi.kind = Segment::Kind::CodePill;
        fi.text = std::move(wcode);
        fi.color = colors_.foreground;
        fi.font = cf;
        fi.bold = is_bc;
        fi.w = tw + pill_pad_x * 2 + 2;
        fi.h = h + pill_pad_y * 2;
        fi.baseline = asc + pill_pad_y;
        items.push_back(std::move(fi));
        break;
      }
      case core::InlineStyle::Image: {
        const auto found = turn.images.find(sp.url);
        const auto label = sp.text.empty() ? L"Image" : win32::utf8_to_wide(sp.text);
        if (found != turn.images.end() && found->second) {
          FlowItem item;
          item.image = found->second;
          item.text = L"[" + label + L"]";
          items.push_back(std::move(item));
        } else {
          const bool link = sp.url.starts_with("https://");
          push_text_tokens(L"[" + label + L"]", base_font, link ? colors_.link : colors_.muted_text,
                           link ? sp.url : "", link, false);
        }
        break;
      }
      case core::InlineStyle::Link: {
        push_text_tokens(win32::utf8_to_wide(sp.text), base_font, colors_.link, sp.url, true,
                         heading_mode);
        break;
      }
      case core::InlineStyle::Citation:
        push_text_tokens(win32::utf8_to_wide(sp.text), body_bold_font_, colors_.accent, sp.url,
                         false, true);
        break;
      case core::InlineStyle::InlineMath: {
        const core::MathNode ast = core::parse_latex(sp.text);
        auto mbox = measure_math(hdc, ast, math_px, false, 0);
        FlowItem fi;
        fi.kind = Segment::Kind::Math;
        fi.text = win32::utf8_to_wide(core::math_to_plain_text(ast));
        fi.color = colors_.foreground;
        fi.math = mbox;
        fi.w = mbox->w + 4;
        // Reserve a full text line so a formula on its own lines up with text in nearby cells.
        int text_asc = 0;
        int text_h = 0;
        (void)measure_text(base_font, L"Ay", text_asc, text_h);
        fi.baseline = std::max(mbox->ascent, text_asc);
        fi.h = fi.baseline + std::max(mbox->descent, text_h - text_asc);
        items.push_back(std::move(fi));
        break;
      }
      }
    }
    return items;
  };

  auto label = [&](std::string_view text, COLORREF color) {
    if (text.empty())
      return;
    const std::wstring wmeta = win32::utf8_to_wide(text);
    int masc = 0;
    int mh = 0;
    const int mw = measure_text(meta_font_, wmeta, masc, mh);
    VisualLine ml;
    ml.y = y;
    ml.baseline = masc;
    ml.h = mh + static_cast<int>(std::llround(8 * s));
    Segment ms;
    ms.kind = Segment::Kind::Text;
    ms.x = content_left;
    ms.y = y;
    ms.w = mw;
    ms.h = mh;
    ms.baseline = masc;
    ms.text = wmeta;
    ms.color = color;
    ms.font = meta_font_;
    ms.text_start = plain_text_.size();
    plain_text_.append(wmeta);
    ms.text_end = plain_text_.size();
    append_plain_sep();
    ml.segments.push_back(std::move(ms));
    lines_.push_back(std::move(ml));
    y += lines_.back().h;
  };

  if (!turn.prompt.empty()) {
    label("You", colors_.accent);
    // User input is literal text, including Markdown syntax and line breaks.
    std::string_view remaining = turn.prompt;
    for (;;) {
      const auto end = remaining.find('\n');
      core::InlineSpan span{core::InlineStyle::Plain, std::string(remaining.substr(0, end)), {}};
      auto items = build_flow_from_spans({span}, body_font_, colors_.foreground, false, false);
      if (items.empty())
        plain_text_.push_back(L'\n');
      flow_items(items, content_left, content_w, static_cast<int>(std::llround(6 * s)), L"", 0,
                 nullptr, 0, true);
      if (end == remaining.npos)
        break;
      remaining.remove_prefix(end + 1);
    }
    y += static_cast<int>(std::llround(10 * s));
  }
  if (!turn.status.empty()) {
    core::InlineSpan sp{core::InlineStyle::Plain, turn.status, {}};
    auto items = build_flow_from_spans({sp}, body_italic_font_, turn.status_color, false, true);
    flow_items(items, content_left, content_w, static_cast<int>(std::llround(6 * s)), L"", 0,
               nullptr, 0);
    return;
  }
  if (turn.markdown.empty())
    return;
  label(turn.prompt.empty() ? assistant_label_ : turn.label, colors_.muted_text);
  const core::MarkdownDocument doc = core::parse_markdown(turn.markdown, turn.sources);
  const int line_lead = static_cast<int>(std::llround(7 * s));
  const int para_gap = static_cast<int>(std::llround(10 * s));

  for (std::size_t b = 0; b < doc.blocks.size(); ++b) {
    const auto& blk = doc.blocks[b];

    if (blk.kind == core::BlockKind::Table) {
      const int pad = static_cast<int>(std::llround(7 * s));
      const int columns = static_cast<int>(blk.alignment.size());
      const int per_band = std::min(columns, std::max(1, content_w / (pad * 8)));
      for (std::size_t r = 0; r < blk.rows.size(); ++r) {
        const auto& row = blk.rows[r];
        int bottom = y;
        std::size_t first_card = cards_.size();
        for (int c = 0; c < columns; ++c) {
          const int index = c % per_band;
          const int left = content_left + content_w * index / per_band;
          const int right = content_left + content_w * (index + 1) / per_band;
          const int width = right - left - 2 * pad;
          const int top = y;
          y += pad;
          if (static_cast<std::size_t>(c) < row.size() && !row[c].empty()) {
            auto items = build_flow_from_spans(row[c], r ? body_font_ : body_bold_font_,
                                               colors_.foreground, r == 0, false);
            for (auto& item : items) {
              if (item.w > width && item.kind != Segment::Kind::Text) {
                item.font = item.kind == Segment::Kind::Math ? body_font_ : code_font_;
                item.kind = Segment::Kind::Text;
                item.w = measure_text(item.font, item.text, item.baseline, item.h);
              }
            }
            const auto start = lines_.size();
            const auto before = plain_text_.size();
            flow_items(items, left + pad, width, line_lead / 2, L"", 0, nullptr, 0);
            if (plain_text_.size() > before && plain_text_.back() == L'\n')
              plain_text_.pop_back();
            for (auto i = start; i < lines_.size(); ++i) {
              auto& line = lines_[i];
              line.cell_left = left;
              line.cell_right = right;
              if (line.segments.empty())
                continue;
              const auto& last = line.segments.back();
              const int gap = std::max(0, right - pad - last.x - last.w);
              const auto align = blk.alignment[c];
              for (auto& seg : line.segments)
                seg.x += align == core::TableAlign::Center  ? gap / 2
                         : align == core::TableAlign::Right ? gap
                                                            : 0;
            }
          }
          plain_text_.push_back(c + 1 == columns ? L'\n' : L'\t');
          bottom = std::max(bottom, std::max(y + pad, top + 4 * pad));
          CardRect card;
          card.kind = r ? CardRect::Kind::TableCell : CardRect::Kind::TableHeader;
          card.rc = RECT{left, top, right, bottom};
          cards_.push_back(std::move(card));
          y = top;
          if (index + 1 == per_band || c + 1 == columns) {
            for (; first_card < cards_.size(); ++first_card)
              cards_[first_card].rc.bottom = bottom;
            y = bottom;
          }
        }
      }
      y += para_gap;
      continue;
    }

    if (blk.kind == core::BlockKind::HorizontalRule) {
      y += static_cast<int>(std::llround(6 * s));
      CardRect hr;
      hr.kind = CardRect::Kind::HorizontalRule;
      hr.rc = RECT{content_left, y, content_left + content_w, y + 1};
      cards_.push_back(std::move(hr));
      y += static_cast<int>(std::llround(12 * s));
      continue;
    }

    if (blk.kind == core::BlockKind::CodeBlock) {
      if (b > 0)
        y += static_cast<int>(std::llround(4 * s));
      const int card_top = y;
      const int card_pad_x = static_cast<int>(std::llround(14 * s));
      const int card_pad_y = static_cast<int>(std::llround(10 * s));
      y += card_pad_y;

      std::wstring lang_hdr;
      if (!blk.language.empty()) {
        lang_hdr = win32::utf8_to_wide(blk.language);
        y += static_cast<int>(std::llround(20 * s));
      }

      const int inner_x = content_left + card_pad_x;
      const int inner_w = std::max(60, content_w - card_pad_x * 2);
      const std::string norm = core::utf8::normalize_lf(blk.raw_code);
      std::size_t pos = 0;
      while (pos <= norm.size()) {
        const std::size_t nl = norm.find('\n', pos);
        const std::string_view raw_line = (nl == std::string_view::npos)
                                              ? std::string_view(norm).substr(pos)
                                              : std::string_view(norm).substr(pos, nl - pos);
        const std::wstring wline = win32::utf8_to_wide(raw_line);
        int asc = 0;
        int h = 0;
        (void)measure_text(code_font_, L"Mg", asc, h);

        if (wline.empty()) {
          VisualLine vl;
          vl.y = y;
          vl.baseline = asc;
          vl.h = h + static_cast<int>(std::llround(4 * s));
          lines_.push_back(std::move(vl));
          y += lines_.back().h;
          plain_text_.push_back(L'\n');
        } else {
          std::size_t off = 0;
          while (off < wline.size()) {
            HGDIOBJ old = SelectObject(hdc, code_font_);
            INT fit = 0;
            SIZE sz{};
            GetTextExtentExPointW(hdc, wline.data() + off, static_cast<int>(wline.size() - off),
                                  inner_w, &fit, nullptr, &sz);
            SelectObject(hdc, old);
            const std::size_t take = static_cast<std::size_t>(std::max<INT>(1, fit));
            std::wstring piece = wline.substr(off, take);
            const int pw = measure_text(code_font_, piece, asc, h);

            VisualLine vl;
            vl.y = y;
            vl.baseline = asc;
            vl.h = h + static_cast<int>(std::llround(4 * s));
            Segment seg;
            seg.kind = Segment::Kind::Text;
            seg.x = inner_x;
            seg.y = y;
            seg.w = pw;
            seg.h = h;
            seg.baseline = asc;
            seg.color = colors_.foreground;
            seg.font = code_font_;
            seg.text_start = plain_text_.size();
            plain_text_.append(piece);
            seg.text_end = plain_text_.size();
            seg.text = std::move(piece);
            vl.segments.push_back(std::move(seg));
            lines_.push_back(std::move(vl));
            y += lines_.back().h;
            off += take;
          }
          plain_text_.push_back(L'\n');
        }

        if (nl == std::string_view::npos)
          break;
        pos = nl + 1;
      }

      y += card_pad_y;
      CardRect card;
      card.kind = CardRect::Kind::CodeCard;
      card.rc = RECT{content_left, card_top, content_left + content_w, y};
      card.header = std::move(lang_hdr);
      cards_.push_back(std::move(card));
      y += para_gap;
      continue;
    }

    if (blk.kind == core::BlockKind::MathBlock) {
      if (b > 0)
        y += static_cast<int>(std::llround(4 * s));
      const int card_top = y;
      const int card_pad_x = static_cast<int>(std::llround(16 * s));
      const int card_pad_y = static_cast<int>(std::llround(14 * s));
      const int avail_w = std::max(60, content_w - card_pad_x * 2);

      const core::MathNode ast = core::parse_latex(blk.raw_math);
      int math_px =
          std::max(14, static_cast<int>(std::llround((colors_.response_font_px + 3) * s)));
      auto mbox = measure_math(hdc, ast, math_px, true, 0);
      while (mbox->w > avail_w && math_px > 11) {
        --math_px;
        mbox = measure_math(hdc, ast, math_px, true, 0);
      }

      y += card_pad_y;
      VisualLine vl;
      vl.y = y;
      vl.baseline = mbox->ascent;
      vl.h = mbox->height();

      Segment seg;
      seg.kind = Segment::Kind::Math;
      seg.x = content_left + std::max(card_pad_x, (content_w - mbox->w) / 2);
      seg.y = y;
      seg.w = mbox->w;
      seg.h = mbox->height();
      seg.baseline = mbox->ascent;
      seg.color = colors_.foreground;
      seg.math = mbox;
      seg.text_start = plain_text_.size();
      const std::wstring wmath = win32::utf8_to_wide(core::math_to_plain_text(ast));
      plain_text_.append(wmath);
      seg.text_end = plain_text_.size();
      seg.text = wmath;
      vl.segments.push_back(std::move(seg));
      lines_.push_back(std::move(vl));
      append_plain_sep();

      y += mbox->height() + card_pad_y;
      CardRect card;
      card.kind = CardRect::Kind::MathCard;
      card.rc = RECT{content_left, card_top, content_left + content_w, y};
      cards_.push_back(std::move(card));
      y += para_gap;
      continue;
    }

    if (blk.kind == core::BlockKind::Heading) {
      if (b > 0)
        y += static_cast<int>(std::llround(10 * s));
      const int idx = std::clamp(blk.heading_level - 1, 0, 5);
      auto items =
          build_flow_from_spans(blk.spans, heading_fonts_[idx], colors_.foreground, true, false);
      flow_items(items, content_left, content_w, static_cast<int>(std::llround(6 * s)), L"", 0,
                 nullptr, 0);
      y += static_cast<int>(std::llround(6 * s));
      continue;
    }

    if (blk.kind == core::BlockKind::ListItem) {
      const int indent = static_cast<int>(std::llround(18 * s));
      const int dot_x = content_left + static_cast<int>(std::llround(4 * s));
      auto items = build_flow_from_spans(blk.spans, body_font_, colors_.foreground, false, false);
      flow_items(items, content_left + indent, std::max(60, content_w - indent), line_lead,
                 L"\x2022", colors_.foreground, body_bold_font_, dot_x);
      y += static_cast<int>(std::llround(6 * s));
      continue;
    }

    if (blk.kind == core::BlockKind::OrderedListItem) {
      const int indent = static_cast<int>(std::llround(24 * s));
      auto items = build_flow_from_spans(blk.spans, body_font_, colors_.foreground, false, false);
      flow_items(items, content_left + indent, std::max(60, content_w - indent), line_lead,
                 win32::utf8_to_wide(blk.list_marker), colors_.muted_text, body_bold_font_,
                 content_left);
      y += static_cast<int>(std::llround(6 * s));
      continue;
    }

    if (blk.kind == core::BlockKind::BlockQuote) {
      const int top_y = y;
      const int indent = static_cast<int>(std::llround(14 * s));
      auto items =
          build_flow_from_spans(blk.spans, body_italic_font_, colors_.muted_text, false, true);
      flow_items(items, content_left + indent, std::max(60, content_w - indent), line_lead, L"", 0,
                 nullptr, 0);
      CardRect bar;
      bar.kind = CardRect::Kind::BlockQuoteBar;
      bar.rc = RECT{content_left + 2, top_y + 2, content_left + 5, y - 4};
      cards_.push_back(std::move(bar));
      y += para_gap;
      continue;
    }

    // Paragraph
    auto items = build_flow_from_spans(blk.spans, body_font_, colors_.foreground, false, false);
    flow_items(items, content_left, content_w, line_lead, L"", 0, nullptr, 0);
    y += para_gap;
  }
}

int RichMarkdownView::max_scroll() const {
  if (!hwnd_)
    return 0;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int view_h = rc.bottom - rc.top;
  return std::max(0, content_height_ - view_h);
}

void RichMarkdownView::clamp_scroll() {
  scroll_y_ = std::clamp(scroll_y_, 0, max_scroll());
}

RECT RichMarkdownView::scrollbar_thumb_rect(const RECT& client) const {
  const int view_h = client.bottom - client.top;
  if (content_height_ <= view_h || view_h <= 20) {
    return RECT{0, 0, 0, 0};
  }
  const int track_pad = static_cast<int>(std::llround(6 * colors_.scale));
  const int track_h = std::max(20, view_h - track_pad * 2);
  const int thumb_w = std::max(5, static_cast<int>(std::llround(5 * colors_.scale)));
  const int thumb_h = std::clamp(
      static_cast<int>(std::llround(static_cast<double>(view_h) * track_h / content_height_)),
      static_cast<int>(std::llround(28 * colors_.scale)), track_h);
  const int max_s = std::max(1, max_scroll());
  const int thumb_y =
      track_pad +
      static_cast<int>(std::llround(static_cast<double>(scroll_y_) * (track_h - thumb_h) / max_s));
  const int right_pad = static_cast<int>(std::llround(4 * colors_.scale));
  return RECT{client.right - right_pad - thumb_w, thumb_y, client.right - right_pad,
              thumb_y + thumb_h};
}

std::size_t RichMarkdownView::hit_test_char(int mx, int my) const {
  if (lines_.empty() || !hwnd_)
    return 0;
  const int doc_y = my + scroll_y_;

  const VisualLine* best_line = &lines_.front();
  for (const auto& ln : lines_) {
    if (ln.cell_right && (mx < ln.cell_left || mx >= ln.cell_right))
      continue;
    if (doc_y < ln.y)
      continue;
    best_line = &ln;
    if (doc_y <= ln.y + ln.h)
      break;
  }

  HDC hdc = GetDC(hwnd_);
  std::size_t result = plain_text_.size();
  bool found = false;

  for (const auto& seg : best_line->segments) {
    if (seg.text_start == seg.text_end)
      continue;
    if (!found) {
      result = seg.text_start;
      found = true;
    }
    if (mx < seg.x) {
      result = seg.text_start;
      break;
    }
    if (mx <= seg.x + seg.w) {
      if (seg.kind == Segment::Kind::Math || seg.kind == Segment::Kind::Image) {
        result = (mx < seg.x + seg.w / 2) ? seg.text_start : seg.text_end;
      } else if (hdc && seg.font && !seg.text.empty()) {
        const int pad = (seg.kind == Segment::Kind::CodePill)
                            ? static_cast<int>(std::llround(6 * colors_.scale))
                            : 0;
        const int rel_x = std::max(0, mx - (seg.x + pad));
        HGDIOBJ old = SelectObject(hdc, seg.font);
        INT fit = 0;
        SIZE sz{};
        GetTextExtentExPointW(hdc, seg.text.c_str(), static_cast<int>(seg.text.size()), rel_x, &fit,
                              nullptr, &sz);
        // Round to nearest character boundary
        if (fit < static_cast<INT>(seg.text.size())) {
          SIZE s0{};
          SIZE s1{};
          GetTextExtentPoint32W(hdc, seg.text.c_str(), fit, &s0);
          GetTextExtentPoint32W(hdc, seg.text.c_str(), fit + 1, &s1);
          if (rel_x - s0.cx > (s1.cx - s0.cx) / 2) {
            ++fit;
          }
        }
        SelectObject(hdc, old);
        result = seg.text_start + static_cast<std::size_t>(std::max<INT>(0, fit));
      } else {
        result = seg.text_end;
      }
      break;
    }
    result = seg.text_end;
  }

  if (hdc)
    ReleaseDC(hwnd_, hdc);
  return std::min(result, plain_text_.size());
}

std::shared_ptr<ReplyImage> RichMarkdownView::hit_test_image(int mx, int my) const {
  const int y = my + scroll_y_;
  for (const auto& line : lines_) {
    if (y < line.y || y >= line.y + line.h)
      continue;
    for (const auto& seg : line.segments) {
      if (seg.image && mx >= seg.x && mx < seg.x + seg.w && y >= seg.y && y < seg.y + seg.h)
        return seg.image;
    }
  }
  return {};
}

std::string RichMarkdownView::hit_test_link(int mx, int my) const {
  const int doc_y = my + scroll_y_;
  for (const auto& ln : lines_) {
    if (doc_y < ln.y || doc_y > ln.y + ln.h)
      continue;
    for (const auto& seg : ln.segments) {
      if (!seg.url.empty() && mx >= seg.x && mx <= seg.x + seg.w && doc_y >= seg.y &&
          doc_y <= seg.y + seg.h) {
        return seg.url;
      }
    }
  }
  return {};
}

void RichMarkdownView::copy_selection_to_clipboard(bool copy_all, bool raw_markdown) {
  if (raw_markdown) {
    const std::string formatted = core::format_reply_for_copy(current_.markdown, current_.sources);
    write_clipboard_wide(hwnd_, win32::utf8_to_wide(formatted));
    return;
  }
  if (copy_all || sel_anchor_ == sel_focus_) {
    write_clipboard_wide(hwnd_, plain_text_);
    return;
  }
  const std::size_t a = std::min(sel_anchor_, sel_focus_);
  const std::size_t b = std::min(plain_text_.size(), std::max(sel_anchor_, sel_focus_));
  if (b > a) {
    write_clipboard_wide(hwnd_, plain_text_.substr(a, b - a));
  }
}

void RichMarkdownView::show_context_menu(int screen_x, int screen_y) {
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  const bool has_sel = (sel_anchor_ != sel_focus_);
  AppendMenuW(menu, has_sel ? MF_STRING : (MF_STRING | MF_GRAYED), kMenuCopySelection, L"Copy");
  AppendMenuW(menu, !plain_text_.empty() ? MF_STRING : (MF_STRING | MF_GRAYED), kMenuCopyAll,
              L"Copy all text");
  AppendMenuW(menu, !current_.markdown.empty() ? MF_STRING : (MF_STRING | MF_GRAYED),
              kMenuCopyMarkdown, L"Copy Markdown / LaTeX");

  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screen_x, screen_y, 0, hwnd_, nullptr));
  DestroyMenu(menu);

  if (cmd == kMenuCopySelection) {
    copy_selection_to_clipboard(false, false);
  } else if (cmd == kMenuCopyAll) {
    copy_selection_to_clipboard(true, false);
  } else if (cmd == kMenuCopyMarkdown) {
    copy_selection_to_clipboard(true, true);
  }
}

void RichMarkdownView::paint(HDC hdc, const RECT& client) {
  const int W = client.right - client.left;
  const int H = client.bottom - client.top;
  if (W <= 0 || H <= 0)
    return;

  // Double-buffer to eliminate flicker during streaming and scrolling
  HDC mem_dc = CreateCompatibleDC(hdc);
  HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
  HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

  HBRUSH bg_br = CreateSolidBrush(colors_.background);
  FillRect(mem_dc, &client, bg_br);
  DeleteObject(bg_br);

  const double s = colors_.scale;

  // 1. Paint background cards (code blocks, display math cards, blockquote bars, horizontal rules)
  {
    Gdiplus::Graphics g(mem_dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    for (const auto& card : cards_) {
      const int top = card.rc.top - scroll_y_;
      const int bot = card.rc.bottom - scroll_y_;
      if (bot < -4 || top > H + 4)
        continue;
      if (card.kind == CardRect::Kind::CodeCard || card.kind == CardRect::Kind::MathCard) {
        fill_rounded_rect(g, static_cast<float>(card.rc.left), static_cast<float>(top),
                          static_cast<float>(card.rc.right - card.rc.left),
                          static_cast<float>(bot - top), static_cast<float>(8.0 * s),
                          colors_.code_block_bg, colors_.border, 1.0f);
      } else if (card.kind == CardRect::Kind::BlockQuoteBar) {
        fill_rounded_rect(g, static_cast<float>(card.rc.left), static_cast<float>(top),
                          static_cast<float>(card.rc.right - card.rc.left),
                          static_cast<float>(bot - top), 1.5f, colors_.accent);
      } else if (card.kind == CardRect::Kind::TableHeader ||
                 card.kind == CardRect::Kind::TableCell) {
        const Gdiplus::Rect rect(card.rc.left, top, card.rc.right - card.rc.left, bot - top);
        if (card.kind == CardRect::Kind::TableHeader) {
          Gdiplus::SolidBrush fill(to_gp(colors_.code_block_bg));
          g.FillRectangle(&fill, rect);
        }
        Gdiplus::Pen border(to_gp(colors_.border), 1.0f);
        g.DrawRectangle(&border, rect);
      } else if (card.kind == CardRect::Kind::HorizontalRule) {
        Gdiplus::Pen pen(to_gp(colors_.border), 1.0f);
        g.DrawLine(&pen, static_cast<float>(card.rc.left), static_cast<float>(top),
                   static_cast<float>(card.rc.right), static_cast<float>(top));
      }
    }
  }

  // Paint code block language headers
  for (const auto& card : cards_) {
    if (card.kind != CardRect::Kind::CodeCard || card.header.empty())
      continue;
    const int top = card.rc.top - scroll_y_;
    const int bot = card.rc.bottom - scroll_y_;
    if (bot < 0 || top > H)
      continue;
    HGDIOBJ old_f = SelectObject(mem_dc, code_header_font_);
    SetTextColor(mem_dc, colors_.muted_text);
    SetBkMode(mem_dc, TRANSPARENT);
    const int hx = card.rc.left + static_cast<int>(std::llround(14 * s));
    const int hy = top + static_cast<int>(std::llround(7 * s));
    ExtTextOutW(mem_dc, hx, hy, 0, nullptr, card.header.c_str(),
                static_cast<UINT>(card.header.size()), nullptr);
    SelectObject(mem_dc, old_f);
  }

  const std::size_t sel_lo = std::min(sel_anchor_, sel_focus_);
  const std::size_t sel_hi = std::max(sel_anchor_, sel_focus_);
  const int pill_pad_x = static_cast<int>(std::llround(6 * s));
  const int pill_pad_y = static_cast<int>(std::llround(2 * s));

  // 2. Paint visual lines & segments
  for (const auto& ln : lines_) {
    const int ly = ln.y - scroll_y_;
    if (ly + ln.h < -8 || ly > H + 8)
      continue;

    for (const auto& seg : ln.segments) {
      const int sy = seg.y - scroll_y_;
      const bool selected =
          (sel_hi > sel_lo) && (seg.text_end > sel_lo) && (seg.text_start < sel_hi);

      if (seg.image) {
        Gdiplus::Graphics g(mem_dc);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.DrawImage(seg.image->bitmap.get(), seg.x, sy, seg.w, seg.h);
        continue;
      }
      // Paint rounded pill background for inline code
      if (seg.kind == Segment::Kind::CodePill) {
        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        fill_rounded_rect(
            g, static_cast<float>(seg.x + 1), static_cast<float>(sy), static_cast<float>(seg.w - 2),
            static_cast<float>(seg.h), static_cast<float>(5.0 * s),
            selected ? colors_.selection_bg : colors_.code_bg, colors_.code_border, 1.0f);
      } else if (selected) {
        int hx0 = seg.x;
        int hx1 = seg.x + seg.w;
        if (seg.kind == Segment::Kind::Text && seg.font && !seg.text.empty()) {
          const std::size_t a = std::max(sel_lo, seg.text_start) - seg.text_start;
          const std::size_t b = std::min(sel_hi, seg.text_end) - seg.text_start;
          HGDIOBJ old = SelectObject(mem_dc, seg.font);
          SIZE s0{};
          SIZE s1{};
          if (a > 0)
            GetTextExtentPoint32W(mem_dc, seg.text.c_str(), static_cast<int>(a), &s0);
          GetTextExtentPoint32W(mem_dc, seg.text.c_str(), static_cast<int>(b), &s1);
          SelectObject(mem_dc, old);
          hx0 = seg.x + s0.cx;
          hx1 = seg.x + s1.cx;
        }
        HBRUSH sel_br = CreateSolidBrush(colors_.selection_bg);
        RECT hrc{hx0, sy, hx1, sy + seg.h};
        FillRect(mem_dc, &hrc, sel_br);
        DeleteObject(sel_br);
      }

      if (seg.kind == Segment::Kind::Math && seg.math) {
        draw_math(mem_dc, *seg.math, seg.x + 2, sy + seg.baseline, seg.color);
      } else if (seg.font && !seg.text.empty()) {
        HGDIOBJ old = SelectObject(mem_dc, seg.font);
        SetTextColor(mem_dc, seg.color);
        SetBkMode(mem_dc, TRANSPARENT);
        const int tx = (seg.kind == Segment::Kind::CodePill) ? (seg.x + 1 + pill_pad_x) : seg.x;
        const int ty = (seg.kind == Segment::Kind::CodePill) ? (sy + pill_pad_y) : sy;
        ExtTextOutW(mem_dc, tx, ty, 0, nullptr, seg.text.c_str(),
                    static_cast<UINT>(seg.text.size()), nullptr);
        SelectObject(mem_dc, old);

        if (seg.underline) {
          HPEN pen = CreatePen(PS_SOLID, 1, seg.color);
          HGDIOBJ old_p = SelectObject(mem_dc, pen);
          const int uy = sy + seg.baseline + static_cast<int>(std::llround(2 * s));
          MoveToEx(mem_dc, tx, uy, nullptr);
          LineTo(mem_dc, tx + seg.w, uy);
          SelectObject(mem_dc, old_p);
          DeleteObject(pen);
        }
      }
    }
  }

  // 3. Paint sleek custom scrollbar thumb
  const RECT thumb = scrollbar_thumb_rect(client);
  if (thumb.right > thumb.left && thumb.bottom > thumb.top) {
    Gdiplus::Graphics g(mem_dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    fill_rounded_rect(g, static_cast<float>(thumb.left), static_cast<float>(thumb.top),
                      static_cast<float>(thumb.right - thumb.left),
                      static_cast<float>(thumb.bottom - thumb.top),
                      static_cast<float>(thumb.right - thumb.left) * 0.5f, colors_.scrollbar_thumb);
  }

  BitBlt(hdc, 0, 0, W, H, mem_dc, 0, 0, SRCCOPY);
  SelectObject(mem_dc, old_bmp);
  DeleteObject(bmp);
  DeleteDC(mem_dc);
}

LRESULT CALLBACK RichMarkdownView::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  RichMarkdownView* self = nullptr;
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<RichMarkdownView*>(cs->lpCreateParams);
    self->hwnd_ = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return TRUE;
  }
  self = reinterpret_cast<RichMarkdownView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_message(msg, wp, lp);
}

LRESULT RichMarkdownView::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_ERASEBKGND:
    return 1;
  case WM_SIZE: {
    const int new_w = LOWORD(lp);
    if (new_w != layout_width_) {
      relayout(false);
    } else {
      clamp_scroll();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
  }
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    paint(hdc, rc);
    EndPaint(hwnd_, &ps);
    return 0;
  }
  case WM_MOUSEWHEEL: {
    const int delta = GET_WHEEL_DELTA_WPARAM(wp);
    const int step = static_cast<int>(std::llround(48 * colors_.scale));
    scroll_y_ -= (delta * step) / WHEEL_DELTA;
    clamp_scroll();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
  }
  case WM_SETCURSOR: {
    if (LOWORD(lp) == HTCLIENT) {
      POINT pt{};
      GetCursorPos(&pt);
      ScreenToClient(hwnd_, &pt);
      RECT client{};
      GetClientRect(hwnd_, &client);
      const RECT thumb = scrollbar_thumb_rect(client);
      if (thumb.right > thumb.left && pt.x >= thumb.left - 4) {
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
      } else if (hit_test_image(pt.x, pt.y) || !hit_test_link(pt.x, pt.y).empty()) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
      } else {
        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
      }
      return TRUE;
    }
    break;
  }
  case WM_LBUTTONDOWN: {
    SetFocus(hwnd_);
    const int mx = GET_X_LPARAM(lp);
    const int my = GET_Y_LPARAM(lp);
    RECT client{};
    GetClientRect(hwnd_, &client);
    const RECT thumb = scrollbar_thumb_rect(client);
    if (thumb.right > thumb.left && mx >= thumb.left - 4) {
      if (my >= thumb.top && my <= thumb.bottom) {
        dragging_thumb_ = true;
        thumb_drag_offset_ = my;
        thumb_drag_start_scroll_ = scroll_y_;
        SetCapture(hwnd_);
      } else {
        const int page = std::max(40, static_cast<int>(client.bottom - client.top) - 40);
        scroll_y_ += (my < thumb.top) ? -page : page;
        clamp_scroll();
        InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }

    pressed_image_ = hit_test_image(mx, my);
    const std::size_t idx = hit_test_char(mx, my);
    sel_anchor_ = idx;
    sel_focus_ = idx;
    selecting_ = true;
    SetCapture(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
  }
  case WM_MOUSEMOVE: {
    const int mx = GET_X_LPARAM(lp);
    const int my = GET_Y_LPARAM(lp);
    if (dragging_thumb_) {
      RECT client{};
      GetClientRect(hwnd_, &client);
      const RECT thumb = scrollbar_thumb_rect(client);
      const int track_pad = static_cast<int>(std::llround(6 * colors_.scale));
      const int track_h = std::max(1, static_cast<int>(client.bottom - client.top) - track_pad * 2 -
                                          static_cast<int>(thumb.bottom - thumb.top));
      const int dy = my - thumb_drag_offset_;
      scroll_y_ = thumb_drag_start_scroll_ +
                  static_cast<int>(std::llround(static_cast<double>(dy) * max_scroll() / track_h));
      clamp_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (selecting_) {
      sel_focus_ = hit_test_char(mx, my);
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    break;
  }
  case WM_LBUTTONUP: {
    const int mx = GET_X_LPARAM(lp);
    const int my = GET_Y_LPARAM(lp);
    if (dragging_thumb_) {
      dragging_thumb_ = false;
      ReleaseCapture();
      return 0;
    }
    if (selecting_) {
      selecting_ = false;
      ReleaseCapture();
      if (sel_anchor_ == sel_focus_) {
        if (auto image = pressed_image_.lock(); image && image == hit_test_image(mx, my)) {
          show_image_viewer(GetParent(hwnd_), std::move(image));
          return 0;
        }
        const std::string url = hit_test_link(mx, my);
        if (!url.empty()) {
          ShellExecuteW(nullptr, L"open", win32::utf8_to_wide(url).c_str(), nullptr, nullptr,
                        SW_SHOWNORMAL);
        }
      }
      return 0;
    }
    break;
  }
  case WM_LBUTTONDBLCLK: {
    const int mx = GET_X_LPARAM(lp);
    const int my = GET_Y_LPARAM(lp);
    const std::size_t idx = hit_test_char(mx, my);
    if (idx < plain_text_.size()) {
      std::size_t a = idx;
      std::size_t b = idx;
      const bool want_word = is_word_wchar(plain_text_[idx]);
      while (a > 0 && is_word_wchar(plain_text_[a - 1]) == want_word &&
             plain_text_[a - 1] != L'\n' && plain_text_[a - 1] != L' ') {
        --a;
      }
      while (b < plain_text_.size() && is_word_wchar(plain_text_[b]) == want_word &&
             plain_text_[b] != L'\n' && plain_text_[b] != L' ') {
        ++b;
      }
      sel_anchor_ = a;
      sel_focus_ = b;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
  }
  case WM_RBUTTONUP: {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    auto image = hit_test_image(pt.x, pt.y);
    ClientToScreen(hwnd_, &pt);
    if (image)
      show_image_menu(hwnd_, pt, std::move(image));
    else
      show_context_menu(pt.x, pt.y);
    return 0;
  }
  case WM_KEYDOWN: {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (wp == VK_ESCAPE) {
      SendMessageW(GetParent(hwnd_), WM_KEYDOWN, VK_ESCAPE, lp);
      return 0;
    }
    if (ctrl && wp == 'C') {
      copy_selection_to_clipboard(false, false);
      return 0;
    }
    if (ctrl && wp == 'A') {
      sel_anchor_ = 0;
      sel_focus_ = plain_text_.size();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    const int line_step = static_cast<int>(std::llround(32 * colors_.scale));
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int page_step = std::max(60, static_cast<int>(client.bottom - client.top) - 48);
    if (wp == VK_DOWN) {
      scroll_y_ += line_step;
      clamp_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (wp == VK_UP) {
      scroll_y_ -= line_step;
      clamp_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (wp == VK_NEXT) {
      scroll_y_ += page_step;
      clamp_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (wp == VK_PRIOR) {
      scroll_y_ -= page_step;
      clamp_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (wp == VK_HOME) {
      scroll_y_ = 0;
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    if (wp == VK_END) {
      scroll_y_ = max_scroll();
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    break;
  }
  default:
    break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace templlm::ui
