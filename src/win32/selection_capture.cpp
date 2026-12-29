#include "win32/selection_capture.hpp"

#include "core/utf8.hpp"

#include "win32/selection_replacement.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <oleacc.h>
#include <thread>
#include <uiautomation.h>

namespace templlm::win32 {
namespace {

// Explicit GUID definitions ensure clean linking under both MinGW-w64 and MSVC.
// {ff48dba4-60ef-4201-aa87-54103eef594e}
const CLSID kClsidCUIAutomation = {
    0xff48dba4, 0x60ef, 0x4201, {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
// {30cbe57d-d9d0-452a-ab13-7ac5ac4825ee}
const IID kIidIUIAutomation = {
    0x30cbe57d, 0xd9d0, 0x452a, {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};
// {32eba289-3583-42c9-9c59-3b6d9a1e9b6a}
const IID kIidIUIAutomationTextPattern = {
    0x32eba289, 0x3583, 0x42c9, {0x9c, 0x59, 0x3b, 0x6d, 0x9a, 0x1e, 0x9b, 0x6a}};
// {a94cd8b1-0844-4cd6-9d2d-640537ab39e9}
const IID kIidIUIAutomationValuePattern = {
    0xa94cd8b1, 0x0844, 0x4cd6, {0x9d, 0x2d, 0x64, 0x05, 0x37, 0xab, 0x39, 0xe9}};

template <typename T> void safe_release(T*& ptr) {
  if (ptr != nullptr) {
    ptr->Release();
    ptr = nullptr;
  }
}

std::string bstr_to_utf8(BSTR bstr) {
  if (bstr == nullptr)
    return {};
  return wide_to_utf8(std::wstring_view(bstr, SysStringLen(bstr)));
}

std::optional<std::vector<std::int32_t>> read_runtime_id(IUIAutomationElement* elem) {
  if (!elem)
    return std::nullopt;
  SAFEARRAY* sa = nullptr;
  if (FAILED(elem->GetRuntimeId(&sa)) || sa == nullptr)
    return std::nullopt;
  LONG lbound = 0;
  LONG ubound = -1;
  std::optional<std::vector<std::int32_t>> out;
  if (SUCCEEDED(SafeArrayGetLBound(sa, 1, &lbound)) &&
      SUCCEEDED(SafeArrayGetUBound(sa, 1, &ubound)) && ubound >= lbound) {
    const LONG count = ubound - lbound + 1;
    std::vector<std::int32_t> ids;
    ids.reserve(static_cast<std::size_t>(count));
    for (LONG i = lbound; i <= ubound; ++i) {
      int val = 0;
      if (SUCCEEDED(SafeArrayGetElement(sa, &i, &val))) {
        ids.push_back(static_cast<std::int32_t>(val));
      }
    }
    if (!ids.empty())
      out = std::move(ids);
  }
  SafeArrayDestroy(sa);
  return out;
}

Editability detect_editability(IUIAutomationElement* elem, bool is_google_docs_proxy) {
  if (!elem || is_google_docs_proxy)
    return Editability::Unknown;

  CONTROLTYPEID ct = 0;
  elem->get_CurrentControlType(&ct);

  IUIAutomationValuePattern* val_pat = nullptr;
  if (SUCCEEDED(elem->GetCurrentPatternAs(UIA_ValuePatternId, kIidIUIAutomationValuePattern,
                                          reinterpret_cast<void**>(&val_pat))) &&
      val_pat != nullptr) {
    BOOL read_only = FALSE;
    const HRESULT hr = val_pat->get_CurrentIsReadOnly(&read_only);
    safe_release(val_pat);
    if (SUCCEEDED(hr)) {
      return read_only ? Editability::ReadOnly : Editability::Editable;
    }
  }

  if (ct == UIA_EditControlTypeId) {
    return Editability::Editable;
  }
  return Editability::Unknown;
}

std::optional<core::SelectionBounds> read_range_bounds(IUIAutomationTextRange* range) {
  if (!range)
    return std::nullopt;
  SAFEARRAY* rects = nullptr;
  if (FAILED(range->GetBoundingRectangles(&rects)) || rects == nullptr)
    return std::nullopt;

  LONG lbound = 0;
  LONG ubound = -1;
  std::optional<core::SelectionBounds> out;
  if (SUCCEEDED(SafeArrayGetLBound(rects, 1, &lbound)) &&
      SUCCEEDED(SafeArrayGetUBound(rects, 1, &ubound))) {
    const LONG count = ubound - lbound + 1;
    if (count >= 4 && count % 4 == 0) {
      auto get_rect = [&](LONG idx) -> core::ScreenRect {
        double vals[4]{};
        for (LONG k = 0; k < 4; ++k) {
          LONG pos = lbound + idx * 4 + k;
          SafeArrayGetElement(rects, &pos, &vals[k]);
        }
        return core::ScreenRect{
            static_cast<int>(vals[0]),
            static_cast<int>(vals[1]),
            static_cast<int>(vals[2]),
            static_cast<int>(vals[3]),
        };
      };
      const LONG rect_count = count / 4;
      const auto first = get_rect(0);
      const auto last = get_rect(rect_count - 1);
      if (last.width > 0 || last.height > 0) {
        out = core::SelectionBounds{first, last};
      }
    }
  }
  SafeArrayDestroy(rects);
  return out;
}

void detect_proxy_markers(IUIAutomationElement* elem, const std::string& window_title,
                          bool& is_gdocs, bool& is_monaco) {
  if (elem) {
    BSTR cls = nullptr;
    if (SUCCEEDED(elem->get_CurrentClassName(&cls)) && cls != nullptr) {
      const std::string lower = core::utf8::to_ascii_lower(bstr_to_utf8(cls));
      SysFreeString(cls);
      if (lower.find("docs-texteventtarget") != std::string::npos)
        is_gdocs = true;
      if (lower.find("monaco") != std::string::npos ||
          lower.find("inputarea") != std::string::npos) {
        is_monaco = true;
      }
    }
  }
  const std::string lower_title = core::utf8::to_ascii_lower(window_title);
  if (lower_title.find("google docs") != std::string::npos) {
    is_gdocs = true;
  }
  if (lower_title.find("visual studio code") != std::string::npos) {
    is_monaco = true;
  }
}

UiaProbeResult run_uia_worker(HWND target_hwnd, std::string window_title) {
  UiaProbeResult result;
  const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool should_uninit = SUCCEEDED(hr_co);

  IUIAutomation* uia = nullptr;
  if (SUCCEEDED(CoCreateInstance(kClsidCUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                 kIidIUIAutomation, reinterpret_cast<void**>(&uia))) &&
      uia != nullptr) {
    IUIAutomationElement* focused = nullptr;
    if (SUCCEEDED(uia->GetFocusedElement(&focused)) && focused != nullptr) {
      detect_proxy_markers(focused, window_title, result.is_google_docs_proxy,
                           result.is_monaco_proxy);
      result.focus_id = read_runtime_id(focused);
      result.editability = detect_editability(focused, result.is_google_docs_proxy);

      IUIAutomationTreeWalker* walker = nullptr;
      uia->get_RawViewWalker(&walker);

      IUIAutomationElement* current = focused;
      current->AddRef();

      for (int depth = 0; depth <= 10 && current != nullptr; ++depth) {
        IUIAutomationTextPattern* text_pat = nullptr;
        if (SUCCEEDED(current->GetCurrentPatternAs(UIA_TextPatternId, kIidIUIAutomationTextPattern,
                                                   reinterpret_cast<void**>(&text_pat))) &&
            text_pat != nullptr) {
          IUIAutomationTextRangeArray* selection = nullptr;
          if (SUCCEEDED(text_pat->GetSelection(&selection)) && selection != nullptr) {
            int len = 0;
            selection->get_Length(&len);
            if (len > 0) {
              std::string combined;
              bool any_bounds = false;
              for (int i = 0; i < len; ++i) {
                IUIAutomationTextRange* range = nullptr;
                if (SUCCEEDED(selection->GetElement(i, &range)) && range != nullptr) {
                  if (!any_bounds) {
                    result.bounds = read_range_bounds(range);
                    any_bounds = result.bounds.has_value();
                  }
                  BSTR txt = nullptr;
                  if (SUCCEEDED(range->GetText(static_cast<int>(kMaxSelectionChars + 1), &txt)) &&
                      txt != nullptr) {
                    combined.append(bstr_to_utf8(txt));
                    SysFreeString(txt);
                  }
                  safe_release(range);
                }
              }
              if (!core::utf8::trim_ascii(combined).empty()) {
                auto [norm, trunc] = normalize_selection_text(combined);
                result.text = std::move(norm);
                result.truncated = trunc;
                result.conclusive = true;
              } else if (!result.is_google_docs_proxy && !result.is_monaco_proxy) {
                result.conclusive = true;
              }
            }
            safe_release(selection);
          }
          safe_release(text_pat);
          if (result.text.has_value())
            break;
        }

        if (!walker)
          break;
        IUIAutomationElement* parent = nullptr;
        if (FAILED(walker->GetParentElement(current, &parent)))
          break;
        safe_release(current);
        current = parent;
      }

      safe_release(current);
      safe_release(walker);
      safe_release(focused);
    }
    safe_release(uia);
  }

  // Fallback to window IAccessible if UIA produced no text.
  if (!result.text.has_value() && target_hwnd != nullptr) {
    IAccessible* acc = nullptr;
    if (SUCCEEDED(AccessibleObjectFromWindow(target_hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                             IID_IAccessible, reinterpret_cast<void**>(&acc))) &&
        acc != nullptr) {
      VARIANT sel{};
      VariantInit(&sel);
      if (SUCCEEDED(acc->get_accSelection(&sel)) && sel.vt == VT_BSTR && sel.bstrVal != nullptr) {
        const std::string text = bstr_to_utf8(sel.bstrVal);
        if (!core::utf8::trim_ascii(text).empty()) {
          auto [norm, trunc] = normalize_selection_text(text);
          result.text = std::move(norm);
          result.truncated = trunc;
          result.conclusive = true;
        }
      }
      VariantClear(&sel);
      safe_release(acc);
    }
  }

  if (should_uninit) {
    CoUninitialize();
  }
  return result;
}

void send_ctrl_c() {
  INPUT inputs[4]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_CONTROL;
  inputs[1].type = INPUT_KEYBOARD;
  inputs[1].ki.wVk = 'C';
  inputs[2].type = INPUT_KEYBOARD;
  inputs[2].ki.wVk = 'C';
  inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
  inputs[3].type = INPUT_KEYBOARD;
  inputs[3].ki.wVk = VK_CONTROL;
  inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(4, inputs, sizeof(INPUT));
}

void gather_screen_metrics(CapturedSelection& out) {
  POINT pt{};
  GetCursorPos(&pt);
  out.cursor_pos = core::ScreenPoint{pt.x, pt.y};

  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (GetMonitorInfoW(mon, &mi)) {
    out.work_area = core::ScreenRect{
        mi.rcWork.left,
        mi.rcWork.top,
        mi.rcWork.right - mi.rcWork.left,
        mi.rcWork.bottom - mi.rcWork.top,
    };
  } else {
    out.work_area =
        core::ScreenRect{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }
  out.scale_factor = monitor_scale_factor(mon);
}

core::Result<CapturedSelection> capture_with_budgets(const CaptureTarget& target,
                                                     std::chrono::milliseconds uia_budget,
                                                     std::chrono::milliseconds copy_budget) {
  if (auto ok = target.validate(); !ok) {
    return core::Result<CapturedSelection>::err(ok.error());
  }

  CapturedSelection out;
  out.window_title = window_title_utf8(target.hwnd);
  out.application_name = window_process_name_utf8(target.hwnd);
  gather_screen_metrics(out);

  const UiaProbeResult probe = probe_uia_selection(target, uia_budget);
  out.editability = probe.editability;
  out.bounds = probe.bounds;
  out.focus_id = probe.focus_id;

  if (probe.text.has_value()) {
    out.text = *probe.text;
    out.truncated = probe.truncated;
    out.source = SelectionSource::Accessibility;
  } else if (probe.conclusive && !probe.is_google_docs_proxy && !probe.is_monaco_proxy) {
    // Confirmed empty selection; avoid sending Ctrl+C unnecessarily.
    return core::Result<CapturedSelection>::err("No text is currently selected.");
  } else {
    const auto effective_copy_budget =
        probe.is_google_docs_proxy ? std::chrono::milliseconds(600) : copy_budget;
    auto copied = capture_via_clipboard_copy(target, effective_copy_budget);
    if (!copied) {
      return core::Result<CapturedSelection>::err(copied.error());
    }
    auto [norm, trunc] = normalize_selection_text(copied.value());
    if (core::utf8::trim_ascii(norm).empty()) {
      return core::Result<CapturedSelection>::err("No text is currently selected.");
    }
    out.text = std::move(norm);
    out.truncated = trunc;
    out.source = SelectionSource::Clipboard;
  }

  if (auto tok = remember_replacement_target(target, out)) {
    out.replacement_token = *tok;
  }
  return core::Result<CapturedSelection>::ok(std::move(out));
}

} // namespace

std::pair<std::string, bool> normalize_selection_text(std::string_view raw) {
  std::string out;
  out.reserve(std::min<std::size_t>(raw.size(), kMaxSelectionChars * 4));
  std::size_t chars = 0;
  std::size_t idx = 0;
  bool truncated = false;
  while (idx < raw.size()) {
    const std::size_t start = idx;
    const auto cp = core::utf8::next_codepoint(raw, idx);
    if (!cp.has_value()) {
      ++idx;
      continue;
    }
    if (chars >= kMaxSelectionChars) {
      truncated = true;
      break;
    }
    out.append(raw.substr(start, idx - start));
    ++chars;
  }
  return {std::move(out), truncated};
}

bool CaptureTarget::is_valid() const noexcept {
  if (hwnd == nullptr || !IsWindow(hwnd))
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  return pid != 0 && pid == process_id;
}

core::Result<void> CaptureTarget::validate() const {
  if (!is_valid()) {
    return core::Result<void>::err("The source window is no longer available.");
  }
  return core::Result<void>::ok();
}

core::Result<void> CaptureTarget::activate() const {
  if (auto ok = validate(); !ok)
    return ok;
  if (IsIconic(hwnd)) {
    ShowWindow(hwnd, SW_RESTORE);
  }
  SetForegroundWindow(hwnd);
  Sleep(30);
  if (GetForegroundWindow() != hwnd) {
    return core::Result<void>::err("Could not return focus to the source application.");
  }
  return core::Result<void>::ok();
}

core::Result<CaptureTarget> capture_target(HWND own_window) {
  HWND fg = GetForegroundWindow();
  if (fg == nullptr || fg == own_window || !IsWindow(fg)) {
    return core::Result<CaptureTarget>::err("No active application window found.");
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  if (pid == 0 || pid == GetCurrentProcessId()) {
    return core::Result<CaptureTarget>::err("Focus another application before capturing text.");
  }
  return core::Result<CaptureTarget>::ok(CaptureTarget{fg, pid});
}

core::Result<void> wait_for_shortcut_release(std::chrono::steady_clock::time_point deadline) {
  constexpr int kModifiers[] = {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN};
  while (std::chrono::steady_clock::now() < deadline) {
    bool any_down = false;
    for (int vk : kModifiers) {
      if (is_key_down(vk)) {
        any_down = true;
        break;
      }
    }
    if (!any_down)
      return core::Result<void>::ok();
    Sleep(10);
  }
  return core::Result<void>::err("Release the shortcut keys and try again.");
}

UiaProbeResult probe_uia_selection(const CaptureTarget& target, std::chrono::milliseconds budget) {
  struct Shared {
    std::mutex mutex;
    bool done = false;
    UiaProbeResult result;
  };
  auto shared = std::make_shared<Shared>();
  const std::string title = window_title_utf8(target.hwnd);
  HWND hwnd = target.hwnd;

  std::thread([shared, hwnd, title]() {
    UiaProbeResult r = run_uia_worker(hwnd, title);
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->result = std::move(r);
    shared->done = true;
  }).detach();

  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      if (shared->done)
        return shared->result;
    }
    Sleep(10);
  }

  // Late UIA result is safely discarded.
  return UiaProbeResult{};
}

std::optional<std::string> read_clipboard_text() {
  if (!IsClipboardFormatAvailable(CF_UNICODETEXT))
    return std::nullopt;
  if (!OpenClipboard(nullptr))
    return std::nullopt;
  std::optional<std::string> result;
  HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
  if (hdata != nullptr) {
    const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hdata));
    if (ptr != nullptr) {
      result = wide_to_utf8(ptr);
      GlobalUnlock(hdata);
    }
  }
  CloseClipboard();
  return result;
}

core::Result<void> write_clipboard_text(std::string_view utf8, HWND owner) {
  const std::wstring wide = utf8_to_wide(utf8);
  const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
  HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (hmem == nullptr) {
    return core::Result<void>::err("Could not allocate clipboard memory.");
  }
  void* dst = GlobalLock(hmem);
  if (dst == nullptr) {
    GlobalFree(hmem);
    return core::Result<void>::err("Could not lock clipboard memory.");
  }
  memcpy(dst, wide.c_str(), bytes);
  GlobalUnlock(hmem);

  if (!OpenClipboard(owner)) {
    GlobalFree(hmem);
    return core::Result<void>::err("Could not open the Windows clipboard.");
  }
  EmptyClipboard();
  if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
    CloseClipboard();
    GlobalFree(hmem);
    return core::Result<void>::err("Could not write text to the clipboard.");
  }
  CloseClipboard();
  return core::Result<void>::ok();
}

core::Result<std::string> capture_via_clipboard_copy(const CaptureTarget& target,
                                                     std::chrono::milliseconds wait_budget) {
  if (auto ok = target.validate(); !ok) {
    return core::Result<std::string>::err(ok.error());
  }
  const auto release_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  (void)wait_for_shortcut_release(release_deadline);

  const auto prior_text = read_clipboard_text();
  const DWORD seq_before = GetClipboardSequenceNumber();

  send_ctrl_c();

  std::optional<std::string> copied;
  DWORD seq_after = seq_before;
  const auto deadline = std::chrono::steady_clock::now() + wait_budget;
  while (std::chrono::steady_clock::now() < deadline) {
    seq_after = GetClipboardSequenceNumber();
    if (seq_after != seq_before) {
      copied = read_clipboard_text();
      if (copied.has_value() && !core::utf8::trim_ascii(*copied).empty()) {
        break;
      }
    }
    Sleep(15);
  }

  // Restore previous plain-text clipboard if a new copy occurred.
  if (seq_after != seq_before && prior_text.has_value()) {
    (void)write_clipboard_text(*prior_text);
  }

  if (!copied.has_value() || core::utf8::trim_ascii(*copied).empty()) {
    return core::Result<std::string>::err("No text was copied from the active application.");
  }
  return core::Result<std::string>::ok(std::move(*copied));
}

core::Result<CapturedSelection> capture_for_popup(const CaptureTarget& target) {
  return capture_with_budgets(target, std::chrono::milliseconds(120),
                              std::chrono::milliseconds(180));
}

core::Result<CapturedSelection> capture_for_action(const CaptureTarget& target) {
  return capture_with_budgets(target, std::chrono::milliseconds(300),
                              std::chrono::milliseconds(350));
}

} // namespace templlm::win32
