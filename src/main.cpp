#include "core/settings.hpp"
#include "core/templates.hpp"
#include "ui/app.hpp"

#include "win32/screen_capture.hpp"
#include "win32/single_instance.hpp"
#include "win32/win_utils.hpp"
#include "win32/winhttp_client.hpp"

#include <array>
#include <objbase.h>
#include <shellapi.h>
#include <string>
#include <string_view>

namespace {

void write_stdout_line(std::string_view line) {
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  bool attached = false;
  if (h == nullptr || h == INVALID_HANDLE_VALUE) {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
      attached = true;
      h = GetStdHandle(STD_OUTPUT_HANDLE);
    }
  }
  if (h != nullptr && h != INVALID_HANDLE_VALUE) {
    std::string data(line);
    data.push_back('\n');
    DWORD written = 0;
    WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
  }
  if (attached) {
    FreeConsole();
  }
}

int run_smoke_test() {
  const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  templlm::win32::GdiPlusSession gdi;
  if (!gdi.ok()) {
    write_stdout_line("SMOKE_TEST_FAIL: GDI+ init failed");
    if (SUCCEEDED(hr_co))
      CoUninitialize();
    return 1;
  }

  // Verify all embedded prompt templates render cleanly.
  const std::array<templlm::core::templates::Binding, 6> bindings = {{
      {"capabilities", "enabled"},
      {"clock_context", "clock"},
      {"utc_time", "2026-12-29T00:00:00Z"},
      {"local_time", "2026-12-29T07:00:00+07:00"},
      {"instruction", "task"},
      {"files", "[]"},
  }};
  for (const auto& tpl : templlm::core::templates::all()) {
    auto rendered = templlm::core::templates::render(tpl, bindings);
    if (!rendered || rendered.value().find("{{") != std::string::npos) {
      write_stdout_line("SMOKE_TEST_FAIL: prompt template render failed");
      if (SUCCEEDED(hr_co))
        CoUninitialize();
      return 2;
    }
  }

  // Verify default AppConfig and all default shortcuts normalize cleanly.
  templlm::core::AppConfig defaults;
  if (!defaults.normalized()) {
    write_stdout_line("SMOKE_TEST_FAIL: default AppConfig invalid");
    if (SUCCEEDED(hr_co))
      CoUninitialize();
    return 3;
  }

  // Verify WinHTTP session can open/close cleanly.
  if (!templlm::win32::WinHttpClient::verify_session_available()) {
    write_stdout_line("SMOKE_TEST_FAIL: WinHTTP session unavailable");
    if (SUCCEEDED(hr_co))
      CoUninitialize();
    return 4;
  }

  if (SUCCEEDED(hr_co))
    CoUninitialize();
  write_stdout_line("SMOKE_TEST_OK");
  return 0;
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  bool start_hidden = false;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv != nullptr) {
    for (int i = 1; i < argc; ++i) {
      const std::string arg = templlm::win32::wide_to_utf8(argv[i]);
      if (arg == "--version" || arg == "-v") {
        LocalFree(argv);
        write_stdout_line("TempLLM " TEMPLLM_VERSION_STR);
        return 0;
      }
      if (arg == "--smoke-test") {
        LocalFree(argv);
        return run_smoke_test();
      }
      if (arg == "--quit") {
        LocalFree(argv);
        return templlm::win32::SingleInstanceGuard::quit_running() ? 0 : 1;
      }
      if (arg == "--background" || arg == "--tray") {
        start_hidden = true;
      }
    }
    LocalFree(argv);
  }

  templlm::ui::TempLlmApp app;
  return app.run(instance, start_hidden);
}
