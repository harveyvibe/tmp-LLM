#include "ui/window_picker.hpp"

#include "core/utf8.hpp"

#include "win32/win_utils.hpp"

#include <commctrl.h>
#include <vector>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kPickerClass = L"TempLlmWindowPickerClass";
constexpr int kIdFilter = 101;
constexpr int kIdList = 102;
constexpr int kIdAttach = 103;
constexpr int kIdCancel = 104;

struct PickerState {
  const ResolvedTheme* theme = nullptr;
  std::vector<win32::WindowChoice> all_windows;
  std::vector<std::size_t> filtered_indices;
  HWND filter_edit = nullptr;
  HWND list_view = nullptr;
  std::optional<win32::WindowChoice> chosen;
  bool finished = false;
};

void refresh_list(PickerState& st) {
  wchar_t buf[256]{};
  GetWindowTextW(st.filter_edit, buf, 255);
  const std::string query = core::utf8::to_ascii_lower(win32::wide_to_utf8(buf));

  SendMessageW(st.list_view, LVM_DELETEALLITEMS, 0, 0);
  st.filtered_indices.clear();

  for (std::size_t i = 0; i < st.all_windows.size(); ++i) {
    const auto& w = st.all_windows[i];
    if (!query.empty()) {
      const std::string hay = core::utf8::to_ascii_lower(w.title + " " + w.process_name);
      if (hay.find(query) == std::string::npos)
        continue;
    }

    const int row = static_cast<int>(st.filtered_indices.size());
    st.filtered_indices.push_back(i);

    std::wstring title_w = win32::utf8_to_wide(w.title + (w.minimized ? " (minimized)" : ""));
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.iSubItem = 0;
    item.pszText = title_w.data();
    SendMessageW(st.list_view, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));

    std::wstring proc_w = win32::utf8_to_wide(w.process_name);
    LVITEMW sub{};
    sub.iSubItem = 1;
    sub.pszText = proc_w.data();
    SendMessageW(st.list_view, LVM_SETITEMTEXTW, row, reinterpret_cast<LPARAM>(&sub));
  }
}

void accept_selection(HWND hwnd, PickerState& st) {
  const int sel = static_cast<int>(
      SendMessageW(st.list_view, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
  if (sel >= 0 && static_cast<std::size_t>(sel) < st.filtered_indices.size()) {
    st.chosen = st.all_windows[st.filtered_indices[static_cast<std::size_t>(sel)]];
    DestroyWindow(hwnd);
  }
}

LRESULT CALLBACK picker_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<PickerState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
  case WM_NCCREATE: {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  case WM_CREATE: {
    st = reinterpret_cast<PickerState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    const HFONT font = st->theme ? st->theme->ui_font : nullptr;

    HWND label = CreateWindowExW(0, L"STATIC", L"Search open windows:", WS_CHILD | WS_VISIBLE, 14,
                                 12, 460, 18, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    st->filter_edit = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 14, 34,
        460, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdFilter)),
        GetModuleHandleW(nullptr), nullptr);

    st->list_view = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 14, 68,
        460, 250, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)),
        GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(st->list_view, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    LVCOLUMNW col0{};
    col0.mask = LVCF_TEXT | LVCF_WIDTH;
    col0.cx = 320;
    wchar_t h0[] = L"Window Title";
    col0.pszText = h0;
    SendMessageW(st->list_view, LVM_INSERTCOLUMNW, 0, reinterpret_cast<LPARAM>(&col0));

    LVCOLUMNW col1{};
    col1.mask = LVCF_TEXT | LVCF_WIDTH;
    col1.cx = 120;
    wchar_t h1[] = L"App";
    col1.pszText = h1;
    SendMessageW(st->list_view, LVM_INSERTCOLUMNW, 1, reinterpret_cast<LPARAM>(&col1));

    HWND attach_btn = CreateWindowExW(
        0, L"BUTTON", L"Attach Window", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 274,
        328, 110, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAttach)),
        GetModuleHandleW(nullptr), nullptr);
    HWND cancel_btn = CreateWindowExW(
        0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 392, 328, 82,
        28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCancel)),
        GetModuleHandleW(nullptr), nullptr);

    if (font) {
      SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SendMessageW(st->filter_edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SendMessageW(st->list_view, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SendMessageW(attach_btn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SendMessageW(cancel_btn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }

    refresh_list(*st);
    if (st->theme)
      apply_window_dwm_style(hwnd, st->theme->is_dark);
    return 0;
  }
  case WM_COMMAND: {
    const int id = LOWORD(wp);
    const int code = HIWORD(wp);
    if (id == kIdFilter && code == EN_CHANGE && st) {
      refresh_list(*st);
      return 0;
    }
    if (id == kIdAttach && st) {
      accept_selection(hwnd, *st);
      return 0;
    }
    if (id == kIdCancel || id == IDCANCEL) {
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  }
  case WM_NOTIFY: {
    const auto* hdr = reinterpret_cast<NMHDR*>(lp);
    if (hdr->idFrom == kIdList && hdr->code == NM_DBLCLK && st) {
      accept_selection(hwnd, *st);
      return 0;
    }
    break;
  }
  case WM_CTLCOLORSTATIC:
    if (st && st->theme) {
      HDC hdc = reinterpret_cast<HDC>(wp);
      SetTextColor(hdc, st->theme->foreground);
      SetBkColor(hdc, st->theme->background);
      return reinterpret_cast<LRESULT>(st->theme->bg_brush);
    }
    break;
  case WM_ERASEBKGND:
    if (st && st->theme) {
      RECT rc{};
      GetClientRect(hwnd, &rc);
      FillRect(reinterpret_cast<HDC>(wp), &rc, st->theme->bg_brush);
      return 1;
    }
    break;
  case WM_DESTROY:
    if (st)
      st->finished = true;
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void ensure_picker_class() {
  static bool registered = false;
  if (registered)
    return;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = picker_wnd_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kPickerClass;
  RegisterClassExW(&wc);
  registered = true;
}

} // namespace

std::optional<win32::WindowChoice> show_window_picker_modal(HWND owner,
                                                            const ResolvedTheme& theme) {
  ensure_picker_class();

  PickerState st;
  st.theme = &theme;
  st.all_windows = win32::list_context_windows();

  const int w = 504;
  const int h = 408;
  const int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
  const int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

  HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kPickerClass, L"Attach Window",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, nullptr,
                              GetModuleHandleW(nullptr), &st);
  if (!hwnd)
    return std::nullopt;

  if (owner)
    EnableWindow(owner, FALSE);
  ShowWindow(hwnd, SW_SHOW);
  SetForegroundWindow(hwnd);
  SetFocus(st.filter_edit);

  MSG msg{};
  while (!st.finished && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    const bool in_dialog = msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd);
    if (in_dialog && msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      DestroyWindow(hwnd);
      continue;
    }
    if (!in_dialog || !IsDialogMessageW(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (!st.finished) { // the app is quitting: pass WM_QUIT on to the main loop
    DestroyWindow(hwnd);
    PostQuitMessage(0);
  }

  if (owner && IsWindow(owner)) {
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
  }
  return st.chosen;
}

} // namespace templlm::ui
