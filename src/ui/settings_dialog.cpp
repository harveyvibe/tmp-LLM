#include "ui/settings_dialog.hpp"

#include "core/prompt.hpp"
#include "core/utf8.hpp"

#include "win32/antigravity_provider.hpp"
#include "win32/autostart.hpp"
#include "win32/credentials.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/openai_provider.hpp"
#include "win32/win_utils.hpp"
#include "win32/winhttp_client.hpp"

#include <commctrl.h>
#include <string>
#include <vector>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kSettingsClass = L"TempLlmSettingsDialogClass";

enum ControlId : int {
  kTab = 100,
  kSave = 101,
  kCancel = 102,
  kStatus = 103,

  // General
  kBaseUrl = 201,
  kRefreshModels = 202,
  kModelCombo = 203,
  kThinking = 204,
  kAutostart = 205,
  kAutoUpdates = 206,
  kBackend = 207,
  kOpenAiApiKey = 208,
  kSaveOpenAiApiKey = 209,
  kRemoveOpenAiApiKey = 210,
  kOpenAiApiKeyStatus = 211,

  // Context
  kWebSearch = 301,
  kApiKey = 302,
  kSaveApiKey = 303,
  kRemoveApiKey = 304,
  kApiKeyStatus = 305,
  kOcrEngine = 306,
  kOcrModel = 307,
  kOcrAssist = 308,
  kOcrNumPredict = 309,
  kOcrNumCtx = 310,

  // Shortcuts
  kScOpen = 401,
  kScSummarize = 402,
  kScExplain = 403,
  kScRefine = 404,
  kScScreen = 405,
  kScRegion = 406,
  kScReset = 407,

  // Appearance
  kApMode = 501,
  kApAccent = 502,
  kApLightBg = 503,
  kApLightFg = 504,
  kApDarkBg = 505,
  kApDarkFg = 506,
  kApUiFont = 507,
  kApUiSize = 508,
  kApRespFont = 509,
  kApRespSize = 510,
  kApCodeFont = 511,
  kApCodeSize = 512,
  kApWinWidth = 513,
  kApChatHeight = 514,
  kApSettingsHeight = 515,
  kApMotion = 516,
  kApOpacity = 517,
};

struct SettingsState {
  win32::SettingsStore* store = nullptr;
  const ResolvedTheme* theme = nullptr;
  const std::function<void(const core::SettingsSnapshot&)>* on_saved = nullptr;
  core::AppConfig draft;
  core::Backend active_backend = core::Backend::Antigravity;
  bool has_api_key = false;
  bool has_openai_api_key = false;
  bool finished = false;

  HWND tab = nullptr;
  HWND status_label = nullptr;
  std::vector<HWND> pages[4];

  HWND base_url_label = nullptr;
  HWND base_url = nullptr;
  HWND refresh_models_btn = nullptr;
  HWND backend = nullptr;
  HWND model_combo = nullptr;
  HWND openai_api_key_edit = nullptr;
  HWND openai_save_key_btn = nullptr;
  HWND openai_remove_key_btn = nullptr;
  HWND openai_api_key_status = nullptr;
  HWND thinking = nullptr;
  HWND autostart = nullptr;
  HWND auto_updates = nullptr;

  HWND web_search = nullptr;
  HWND api_key_edit = nullptr;
  HWND api_key_status = nullptr;
  HWND ocr_engine = nullptr;
  HWND ocr_model = nullptr;
  HWND ocr_assist = nullptr;
  HWND ocr_num_predict = nullptr;
  HWND ocr_num_ctx = nullptr;

  HWND sc_open = nullptr;
  HWND sc_sum = nullptr;
  HWND sc_exp = nullptr;
  HWND sc_ref = nullptr;
  HWND sc_scr = nullptr;
  HWND sc_reg = nullptr;

  HWND ap_mode = nullptr;
  HWND ap_accent = nullptr;
  HWND ap_lbg = nullptr;
  HWND ap_lfg = nullptr;
  HWND ap_dbg = nullptr;
  HWND ap_dfg = nullptr;
  HWND ap_uifont = nullptr;
  HWND ap_uisize = nullptr;
  HWND ap_respfont = nullptr;
  HWND ap_respsize = nullptr;
  HWND ap_codefont = nullptr;
  HWND ap_codesize = nullptr;
  HWND ap_winw = nullptr;
  HWND ap_chath = nullptr;
  HWND ap_setth = nullptr;
  HWND ap_motion = nullptr;
  HWND ap_opacity = nullptr;
};

std::string get_text(HWND hwnd) {
  const int len = GetWindowTextLengthW(hwnd);
  if (len <= 0)
    return {};
  std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
  GetWindowTextW(hwnd, buf.data(), len + 1);
  buf.resize(static_cast<std::size_t>(len));
  return win32::wide_to_utf8(buf);
}

void set_text(HWND hwnd, std::string_view utf8) {
  SetWindowTextW(hwnd, win32::utf8_to_wide(utf8).c_str());
}

std::optional<std::string> get_opt_text(HWND hwnd) {
  const std::string t = std::string(core::utf8::trim_ascii(get_text(hwnd)));
  if (t.empty())
    return std::nullopt;
  return t;
}

HWND add_ctrl(HWND parent, int page, SettingsState& st, const wchar_t* cls, const wchar_t* text,
              DWORD style, DWORD ex_style, int x, int y, int w, int h, int id = 0) {
  HWND ctrl = CreateWindowExW(ex_style, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                              parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                              GetModuleHandleW(nullptr), nullptr);
  if (st.theme && st.theme->ui_font) {
    SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(st.theme->ui_font), TRUE);
  }
  if (page >= 0 && page < 4) {
    st.pages[page].push_back(ctrl);
  }
  return ctrl;
}

void show_page(SettingsState& st, int active) {
  for (int p = 0; p < 4; ++p) {
    const int cmd = (p == active) ? SW_SHOW : SW_HIDE;
    for (HWND h : st.pages[p]) {
      ShowWindow(h, cmd);
    }
  }
}

void populate_combo(HWND combo, const std::vector<const wchar_t*>& items, int selected_idx) {
  SendMessageW(combo, CB_RESETCONTENT, 0, 0);
  for (const wchar_t* s : items) {
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
  }
  SendMessageW(combo, CB_SETCURSEL, selected_idx, 0);
}

core::Backend selected_backend(const SettingsState& st) {
  const int idx = static_cast<int>(SendMessageW(st.backend, CB_GETCURSEL, 0, 0));
  if (idx == 1)
    return core::Backend::Ollama;
  if (idx == 2)
    return core::Backend::OpenAI;
  if (idx == 3)
    return core::Backend::DeepSeekWeb;
  return core::Backend::Antigravity;
}

void stash_active_backend_fields(SettingsState& st) {
  switch (st.active_backend) {
  case core::Backend::DeepSeekWeb:
    break;
  case core::Backend::Antigravity:
    st.draft.antigravity_model = get_text(st.model_combo);
    break;
  case core::Backend::Ollama:
    st.draft.ollama_base_url = get_text(st.base_url);
    st.draft.model = get_opt_text(st.model_combo);
    break;
  case core::Backend::OpenAI:
    st.draft.openai_base_url = get_text(st.base_url);
    st.draft.openai_model = get_opt_text(st.model_combo);
    break;
  }
}

// Fills the URL/model controls for the selected backend and toggles API key fields.
void show_backend_model(SettingsState& st) {
  const core::Backend b = selected_backend(st);
  st.active_backend = b;

  SendMessageW(st.model_combo, CB_RESETCONTENT, 0, 0);
  std::string current_model;
  std::string current_url;

  if (b == core::Backend::Antigravity) {
    win32::AntigravityProvider provider{win32::AntigravityOptions{}};
    if (auto models = provider.list_models()) {
      for (const auto& m : models.value()) {
        const std::wstring name = win32::utf8_to_wide(m.name);
        SendMessageW(st.model_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
      }
    }
    current_model = st.draft.antigravity_model;
    current_url = st.draft.ollama_base_url;
    set_text(st.base_url_label, "Server URL (not used by Antigravity CLI):");
  } else if (b == core::Backend::DeepSeekWeb) {
    current_url = core::kDeepSeekChatUrl;
    current_model = "Choose Expert mode in DeepSeek Chat for harder questions";
    set_text(st.base_url_label, "Opens in your default browser (no API key):");
  } else if (b == core::Backend::Ollama) {
    current_model = st.draft.model.value_or("");
    current_url = st.draft.ollama_base_url;
    set_text(st.base_url_label, "Ollama server URL:");
  } else {
    current_model = st.draft.openai_model.value_or("");
    current_url = st.draft.openai_base_url;
    set_text(st.base_url_label, "OpenAI-compatible Base URL (e.g. .../v1):");
  }

  set_text(st.base_url, current_url);
  set_text(st.model_combo, current_model);

  const bool web = b == core::Backend::DeepSeekWeb;
  const BOOL enable_url = b == core::Backend::Ollama || b == core::Backend::OpenAI;
  EnableWindow(st.model_combo, !web);
  EnableWindow(st.thinking, !web);
  EnableWindow(st.web_search, !web);
  set_text(st.openai_api_key_status,
           web ? "Enter copies your question. Paste it in DeepSeek and send."
               : (st.has_openai_api_key
                      ? "Status: API key saved in Windows Credential Manager."
                      : "Status: No API key saved (optional for local servers)."));
  EnableWindow(st.base_url, enable_url);
  EnableWindow(st.refresh_models_btn, enable_url);

  const BOOL enable_openai_key = (b == core::Backend::OpenAI) ? TRUE : FALSE;
  EnableWindow(st.openai_api_key_edit, enable_openai_key);
  EnableWindow(st.openai_save_key_btn, enable_openai_key);
  EnableWindow(st.openai_remove_key_btn, enable_openai_key);
}

void refresh_models(SettingsState& st) {
  const core::Backend b = selected_backend(st);
  if (b == core::Backend::Antigravity || b == core::Backend::DeepSeekWeb) {
    show_backend_model(st);
    return;
  }
  const std::string url = get_text(st.base_url);
  set_text(st.status_label, b == core::Backend::OpenAI ? "Fetching models from API..."
                                                       : "Checking Ollama models...");
  UpdateWindow(st.status_label);

  win32::WinHttpClient http;
  core::Result<std::vector<core::ModelInfo>, core::ProviderError> models_res =
      core::Result<std::vector<core::ModelInfo>, core::ProviderError>::err(
          core::ProviderError::request_failed("Unable to list models."));

  if (b == core::Backend::OpenAI) {
    std::optional<std::string> api_key = get_opt_text(st.openai_api_key_edit);
    if (!api_key.has_value()) {
      if (auto saved = win32::read_openai_api_key(); saved && saved.value().has_value()) {
        api_key = *saved.value();
      }
    }
    auto prov_res = win32::OpenAiProvider::create(http, url, api_key);
    if (!prov_res) {
      set_text(st.status_label, prov_res.error().user_message());
      return;
    }
    models_res = prov_res.value().list_models();
  } else {
    auto prov_res = win32::OllamaProvider::create(http, url);
    if (!prov_res) {
      set_text(st.status_label, prov_res.error().user_message());
      return;
    }
    models_res = prov_res.value().list_models();
  }

  if (!models_res) {
    set_text(st.status_label, models_res.error().user_message());
    return;
  }

  const std::string current = get_text(st.model_combo);
  SendMessageW(st.model_combo, CB_RESETCONTENT, 0, 0);
  int match_idx = -1;
  for (std::size_t i = 0; i < models_res.value().size(); ++i) {
    const auto& name = models_res.value()[i].name;
    const std::wstring wname = win32::utf8_to_wide(name);
    SendMessageW(st.model_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wname.c_str()));
    if (name == current)
      match_idx = static_cast<int>(i);
  }
  if (match_idx >= 0) {
    SendMessageW(st.model_combo, CB_SETCURSEL, match_idx, 0);
  } else if (!current.empty()) {
    set_text(st.model_combo, current);
  } else if (!models_res.value().empty()) {
    SendMessageW(st.model_combo, CB_SETCURSEL, 0, 0);
  }
  set_text(st.status_label,
           "Found " + std::to_string(models_res.value().size()) + " available model(s).");
}

void save_settings(HWND hwnd, SettingsState& st) {
  stash_active_backend_fields(st);
  core::AppConfig cfg = st.draft;
  cfg.backend = selected_backend(st);
  cfg.thinking = (SendMessageW(st.thinking, BM_GETCHECK, 0, 0) == BST_CHECKED);
  cfg.automatic_updates = (SendMessageW(st.auto_updates, BM_GETCHECK, 0, 0) == BST_CHECKED);

  cfg.web_search_enabled = (SendMessageW(st.web_search, BM_GETCHECK, 0, 0) == BST_CHECKED);
  cfg.ocr_engine = (SendMessageW(st.ocr_engine, CB_GETCURSEL, 0, 0) == 1)
                       ? core::OcrEngine::Ollama
                       : core::OcrEngine::Windows;
  cfg.ocr_model = get_text(st.ocr_model);
  cfg.ocr_assistance = (SendMessageW(st.ocr_assist, BM_GETCHECK, 0, 0) == BST_CHECKED);
  try {
    cfg.ocr_num_predict = static_cast<std::uint32_t>(std::stoul(get_text(st.ocr_num_predict)));
    cfg.ocr_num_ctx = static_cast<std::uint32_t>(std::stoul(get_text(st.ocr_num_ctx)));
  } catch (...) {
    set_text(st.status_label, "OCR limits must be valid positive integers.");
    return;
  }

  cfg.shortcuts.open_popup = get_text(st.sc_open);
  cfg.shortcuts.summarize = get_text(st.sc_sum);
  cfg.shortcuts.explain = get_text(st.sc_exp);
  cfg.shortcuts.refine = get_text(st.sc_ref);
  cfg.shortcuts.capture_screen = get_text(st.sc_scr);
  cfg.shortcuts.capture_region = get_text(st.sc_reg);

  const int mode_idx = static_cast<int>(SendMessageW(st.ap_mode, CB_GETCURSEL, 0, 0));
  cfg.appearance.mode = (mode_idx == 1)   ? core::ColorMode::Light
                        : (mode_idx == 2) ? core::ColorMode::Dark
                                          : core::ColorMode::System;
  cfg.appearance.accent = get_text(st.ap_accent);
  cfg.appearance.light_background = get_opt_text(st.ap_lbg);
  cfg.appearance.light_foreground = get_opt_text(st.ap_lfg);
  cfg.appearance.dark_background = get_opt_text(st.ap_dbg);
  cfg.appearance.dark_foreground = get_opt_text(st.ap_dfg);

  const int uf = static_cast<int>(SendMessageW(st.ap_uifont, CB_GETCURSEL, 0, 0));
  cfg.appearance.ui_font = (uf == 1)   ? core::UiFont::SegoeUi
                           : (uf == 2) ? core::UiFont::Arial
                           : (uf == 3) ? core::UiFont::Georgia
                                       : core::UiFont::System;
  const int rf = static_cast<int>(SendMessageW(st.ap_respfont, CB_GETCURSEL, 0, 0));
  cfg.appearance.response_font = (rf == 1)   ? core::ResponseFont::SegoeUi
                                 : (rf == 2) ? core::ResponseFont::Arial
                                 : (rf == 3) ? core::ResponseFont::Georgia
                                             : core::ResponseFont::Same;
  const int cf = static_cast<int>(SendMessageW(st.ap_codefont, CB_GETCURSEL, 0, 0));
  cfg.appearance.code_font = (cf == 1)   ? core::CodeFont::Consolas
                             : (cf == 2) ? core::CodeFont::CourierNew
                                         : core::CodeFont::CascadiaCode;
  const int mot = static_cast<int>(SendMessageW(st.ap_motion, CB_GETCURSEL, 0, 0));
  cfg.appearance.reduce_motion = (mot == 1)   ? core::MotionPreference::On
                                 : (mot == 2) ? core::MotionPreference::Off
                                              : core::MotionPreference::System;
  try {
    cfg.appearance.ui_font_size = static_cast<std::uint8_t>(std::stoul(get_text(st.ap_uisize)));
    cfg.appearance.response_font_size =
        static_cast<std::uint8_t>(std::stoul(get_text(st.ap_respsize)));
    cfg.appearance.code_font_size = static_cast<std::uint8_t>(std::stoul(get_text(st.ap_codesize)));
    cfg.appearance.window_width = static_cast<std::uint16_t>(std::stoul(get_text(st.ap_winw)));
    cfg.appearance.chat_max_height = static_cast<std::uint16_t>(std::stoul(get_text(st.ap_chath)));
    cfg.appearance.settings_max_height =
        static_cast<std::uint16_t>(std::stoul(get_text(st.ap_setth)));
    cfg.appearance.opacity = static_cast<std::uint8_t>(std::stoul(get_text(st.ap_opacity)));
  } catch (...) {
    set_text(st.status_label, "Appearance sizes must be valid positive integers.");
    return;
  }

  cfg.has_completed_onboarding = true;

  auto snap_res = st.store->update(cfg);
  if (!snap_res) {
    set_text(st.status_label, snap_res.error());
    return;
  }

  const bool want_autostart = (SendMessageW(st.autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
  auto auto_res = win32::set_autostart_enabled(want_autostart);
  if (!auto_res) {
    set_text(st.status_label, auto_res.error());
    return;
  }

  if (st.on_saved && *st.on_saved) {
    (*st.on_saved)(snap_res.value());
  }
  DestroyWindow(hwnd);
}

LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
  case WM_NCCREATE: {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  case WM_CREATE: {
    st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    st->tab = add_ctrl(hwnd, -1, *st, WC_TABCONTROLW, L"", WS_TABSTOP, 0, 12, 10, 520, 444, kTab);

    auto insert_tab = [&](int idx, const wchar_t* label) {
      TCITEMW ti{};
      ti.mask = TCIF_TEXT;
      ti.pszText = const_cast<wchar_t*>(label);
      SendMessageW(st->tab, TCM_INSERTITEMW, idx, reinterpret_cast<LPARAM>(&ti));
    };
    insert_tab(0, L"General");
    insert_tab(1, L"Context");
    insert_tab(2, L"Shortcuts");
    insert_tab(3, L"Appearance");

    // Page 0: General
    add_ctrl(hwnd, 0, *st, L"STATIC", L"Backend:", 0, 0, 28, 48, 160, 20);
    st->backend = add_ctrl(hwnd, 0, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 28, 70,
                           482, 140, kBackend);
    const int initial_backend_idx = (st->draft.backend == core::Backend::Ollama)        ? 1
                                    : (st->draft.backend == core::Backend::OpenAI)      ? 2
                                    : (st->draft.backend == core::Backend::DeepSeekWeb) ? 3
                                                                                        : 0;
    populate_combo(st->backend,
                   {L"Antigravity CLI (cloud)", L"Ollama (local)", L"OpenAI-Compatible API",
                    L"DeepSeek Web (browser account)"},
                   initial_backend_idx);

    st->base_url_label =
        add_ctrl(hwnd, 0, *st, L"STATIC", L"Ollama server URL:", 0, 0, 28, 106, 340, 20);
    st->base_url =
        add_ctrl(hwnd, 0, *st, L"EDIT", win32::utf8_to_wide(st->draft.ollama_base_url).c_str(),
                 WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 28, 128, 340, 26, kBaseUrl);
    st->refresh_models_btn =
        add_ctrl(hwnd, 0, *st, L"BUTTON", L"Refresh Models", WS_TABSTOP | BS_PUSHBUTTON, 0, 378,
                 128, 132, 26, kRefreshModels);

    add_ctrl(hwnd, 0, *st, L"STATIC", L"Chat model:", 0, 0, 28, 164, 160, 20);
    st->model_combo =
        add_ctrl(hwnd, 0, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWN | WS_VSCROLL, 0, 28, 186,
                 482, 200, kModelCombo);

    add_ctrl(hwnd, 0, *st, L"STATIC",
             L"Optional API key (OpenAI-compatible, stored in Windows Credential Manager):", 0, 0,
             28, 224, 482, 18);
    st->openai_api_key_edit =
        add_ctrl(hwnd, 0, *st, L"EDIT", L"", WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                 WS_EX_CLIENTEDGE, 28, 246, 290, 26, kOpenAiApiKey);
    st->openai_save_key_btn =
        add_ctrl(hwnd, 0, *st, L"BUTTON", L"Save Key", WS_TABSTOP | BS_PUSHBUTTON, 0, 326, 246, 88,
                 26, kSaveOpenAiApiKey);
    st->openai_remove_key_btn =
        add_ctrl(hwnd, 0, *st, L"BUTTON", L"Remove", WS_TABSTOP | BS_PUSHBUTTON, 0, 422, 246, 88,
                 26, kRemoveOpenAiApiKey);
    st->openai_api_key_status =
        add_ctrl(hwnd, 0, *st, L"STATIC", L"", 0, 0, 28, 277, 482, 20, kOpenAiApiKeyStatus);

    st->thinking = add_ctrl(hwnd, 0, *st, L"BUTTON", L"Enable model thinking (reasoning mode)",
                            WS_TABSTOP | BS_AUTOCHECKBOX, 0, 28, 308, 420, 24, kThinking);
    SendMessageW(st->thinking, BM_SETCHECK, st->draft.thinking ? BST_CHECKED : BST_UNCHECKED, 0);

    st->autostart = add_ctrl(hwnd, 0, *st, L"BUTTON", L"Launch TempLLM when I sign in to Windows",
                             WS_TABSTOP | BS_AUTOCHECKBOX, 0, 28, 340, 420, 24, kAutostart);
    SendMessageW(st->autostart, BM_SETCHECK,
                 win32::is_autostart_enabled() ? BST_CHECKED : BST_UNCHECKED, 0);

    st->auto_updates = add_ctrl(hwnd, 0, *st, L"BUTTON", L"Check for updates automatically",
                                WS_TABSTOP | BS_AUTOCHECKBOX, 0, 28, 372, 420, 24, kAutoUpdates);
    SendMessageW(st->auto_updates, BM_SETCHECK,
                 st->draft.automatic_updates ? BST_CHECKED : BST_UNCHECKED, 0);

    // Page 1: Context
    st->web_search = add_ctrl(hwnd, 1, *st, L"BUTTON", L"Enable web search",
                              WS_TABSTOP | BS_AUTOCHECKBOX, 0, 28, 52, 420, 24, kWebSearch);
    SendMessageW(st->web_search, BM_SETCHECK,
                 st->draft.web_search_enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    add_ctrl(hwnd, 1, *st, L"STATIC",
             L"Optional You.com API key (stored in Windows Credential Manager):", 0, 0, 28, 86, 480,
             18);
    st->api_key_edit =
        add_ctrl(hwnd, 1, *st, L"EDIT", L"", WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                 WS_EX_CLIENTEDGE, 28, 108, 290, 26, kApiKey);
    add_ctrl(hwnd, 1, *st, L"BUTTON", L"Save Key", WS_TABSTOP | BS_PUSHBUTTON, 0, 326, 108, 88, 26,
             kSaveApiKey);
    add_ctrl(hwnd, 1, *st, L"BUTTON", L"Remove", WS_TABSTOP | BS_PUSHBUTTON, 0, 422, 108, 88, 26,
             kRemoveApiKey);
    st->api_key_status =
        add_ctrl(hwnd, 1, *st, L"STATIC",
                 st->has_api_key ? L"Status: API key saved in Windows Credential Manager."
                                 : L"Status: Using You.com free search (no key saved).",
                 0, 0, 28, 139, 480, 20, kApiKeyStatus);

    add_ctrl(hwnd, 1, *st, L"STATIC", L"OCR Engine:", 0, 0, 28, 174, 120, 20);
    st->ocr_engine = add_ctrl(hwnd, 1, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 156,
                              170, 200, 100, kOcrEngine);
    populate_combo(st->ocr_engine, {L"Windows OCR (local)", L"Ollama OCR model"},
                   st->draft.ocr_engine == core::OcrEngine::Ollama ? 1 : 0);

    add_ctrl(hwnd, 1, *st, L"STATIC", L"Ollama OCR Model:", 0, 0, 28, 208, 120, 20);
    st->ocr_model =
        add_ctrl(hwnd, 1, *st, L"EDIT", win32::utf8_to_wide(st->draft.ocr_model).c_str(),
                 WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 156, 204, 260, 24, kOcrModel);

    st->ocr_assist =
        add_ctrl(hwnd, 1, *st, L"BUTTON", L"Assist vision models with extracted OCR text",
                 WS_TABSTOP | BS_AUTOCHECKBOX, 0, 28, 240, 420, 24, kOcrAssist);
    SendMessageW(st->ocr_assist, BM_SETCHECK,
                 st->draft.ocr_assistance ? BST_CHECKED : BST_UNCHECKED, 0);

    add_ctrl(hwnd, 1, *st, L"STATIC", L"OCR max output (256-8192):", 0, 0, 28, 276, 190, 20);
    st->ocr_num_predict =
        add_ctrl(hwnd, 1, *st, L"EDIT", std::to_wstring(st->draft.ocr_num_predict).c_str(),
                 WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 226, 272, 90, 24, kOcrNumPredict);
    add_ctrl(hwnd, 1, *st, L"STATIC", L"OCR context (4096-32768):", 0, 0, 28, 308, 190, 20);
    st->ocr_num_ctx =
        add_ctrl(hwnd, 1, *st, L"EDIT", std::to_wstring(st->draft.ocr_num_ctx).c_str(),
                 WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 226, 304, 90, 24, kOcrNumCtx);

    // Page 2: Shortcuts
    auto add_sc_row = [&](int row, const wchar_t* label, const std::string& val, int id) -> HWND {
      const int y = 52 + row * 38;
      add_ctrl(hwnd, 2, *st, L"STATIC", label, 0, 0, 28, y + 3, 180, 20);
      return add_ctrl(hwnd, 2, *st, L"EDIT", win32::utf8_to_wide(val).c_str(),
                      WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 218, y, 260, 25, id);
    };
    st->sc_open = add_sc_row(0, L"Open popup & capture:", st->draft.shortcuts.open_popup, kScOpen);
    st->sc_sum =
        add_sc_row(1, L"Summarize selection:", st->draft.shortcuts.summarize, kScSummarize);
    st->sc_exp = add_sc_row(2, L"Explain selection:", st->draft.shortcuts.explain, kScExplain);
    st->sc_ref = add_sc_row(3, L"Refine selection:", st->draft.shortcuts.refine, kScRefine);
    st->sc_scr = add_sc_row(4, L"Capture screen:", st->draft.shortcuts.capture_screen, kScScreen);
    st->sc_reg = add_sc_row(5, L"Capture region:", st->draft.shortcuts.capture_region, kScRegion);
    add_ctrl(hwnd, 2, *st, L"BUTTON", L"Reset Defaults", WS_TABSTOP | BS_PUSHBUTTON, 0, 28, 294,
             130, 26, kScReset);

    // Page 3: Appearance
    add_ctrl(hwnd, 3, *st, L"STATIC", L"Color mode:", 0, 0, 28, 52, 100, 20);
    st->ap_mode = add_ctrl(hwnd, 3, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 134,
                           48, 120, 100, kApMode);
    populate_combo(st->ap_mode, {L"System", L"Light", L"Dark"},
                   static_cast<int>(st->draft.appearance.mode));

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Accent (#RRGGBB):", 0, 0, 272, 52, 120, 20);
    st->ap_accent =
        add_ctrl(hwnd, 3, *st, L"EDIT", win32::utf8_to_wide(st->draft.appearance.accent).c_str(),
                 WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 396, 48, 110, 24, kApAccent);

    auto opt_w = [](const std::optional<std::string>& v) {
      return v.has_value() ? win32::utf8_to_wide(*v) : std::wstring{};
    };
    add_ctrl(hwnd, 3, *st, L"STATIC", L"Light BG / FG:", 0, 0, 28, 86, 100, 20);
    st->ap_lbg =
        add_ctrl(hwnd, 3, *st, L"EDIT", opt_w(st->draft.appearance.light_background).c_str(),
                 WS_TABSTOP, WS_EX_CLIENTEDGE, 134, 82, 110, 24, kApLightBg);
    st->ap_lfg =
        add_ctrl(hwnd, 3, *st, L"EDIT", opt_w(st->draft.appearance.light_foreground).c_str(),
                 WS_TABSTOP, WS_EX_CLIENTEDGE, 254, 82, 110, 24, kApLightFg);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Dark BG / FG:", 0, 0, 28, 118, 100, 20);
    st->ap_dbg =
        add_ctrl(hwnd, 3, *st, L"EDIT", opt_w(st->draft.appearance.dark_background).c_str(),
                 WS_TABSTOP, WS_EX_CLIENTEDGE, 134, 114, 110, 24, kApDarkBg);
    st->ap_dfg =
        add_ctrl(hwnd, 3, *st, L"EDIT", opt_w(st->draft.appearance.dark_foreground).c_str(),
                 WS_TABSTOP, WS_EX_CLIENTEDGE, 254, 114, 110, 24, kApDarkFg);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"UI font / size:", 0, 0, 28, 156, 100, 20);
    st->ap_uifont = add_ctrl(hwnd, 3, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 134,
                             152, 140, 120, kApUiFont);
    populate_combo(st->ap_uifont, {L"System", L"Segoe UI", L"Arial", L"Georgia"},
                   static_cast<int>(st->draft.appearance.ui_font));
    st->ap_uisize =
        add_ctrl(hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.ui_font_size).c_str(),
                 WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 284, 152, 60, 24, kApUiSize);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Reply font / size:", 0, 0, 28, 188, 100, 20);
    st->ap_respfont = add_ctrl(hwnd, 3, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0,
                               134, 184, 140, 120, kApRespFont);
    populate_combo(st->ap_respfont, {L"Same as UI", L"Segoe UI", L"Arial", L"Georgia"},
                   static_cast<int>(st->draft.appearance.response_font));
    st->ap_respsize = add_ctrl(
        hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.response_font_size).c_str(),
        WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 284, 184, 60, 24, kApRespSize);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Code font / size:", 0, 0, 28, 220, 100, 20);
    st->ap_codefont = add_ctrl(hwnd, 3, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0,
                               134, 216, 140, 120, kApCodeFont);
    populate_combo(st->ap_codefont, {L"Cascadia Code", L"Consolas", L"Courier New"},
                   static_cast<int>(st->draft.appearance.code_font));
    st->ap_codesize = add_ctrl(
        hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.code_font_size).c_str(),
        WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 284, 216, 60, 24, kApCodeSize);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Window width (460-1000):", 0, 0, 28, 260, 180, 20);
    st->ap_winw =
        add_ctrl(hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.window_width).c_str(),
                 WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 218, 256, 80, 24, kApWinWidth);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Chat max height (480-1400):", 0, 0, 28, 292, 180, 20);
    st->ap_chath = add_ctrl(
        hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.chat_max_height).c_str(),
        WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 218, 288, 80, 24, kApChatHeight);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Settings max height:", 0, 0, 28, 324, 180, 20);
    st->ap_setth = add_ctrl(
        hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.settings_max_height).c_str(),
        WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 218, 320, 80, 24, kApSettingsHeight);

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Motion:", 0, 0, 324, 260, 60, 20);
    st->ap_motion = add_ctrl(hwnd, 3, *st, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 388,
                             256, 118, 100, kApMotion);
    populate_combo(st->ap_motion, {L"System", L"On", L"Off"},
                   static_cast<int>(st->draft.appearance.reduce_motion));

    add_ctrl(hwnd, 3, *st, L"STATIC", L"Opacity (40-100):", 0, 0, 324, 292, 104, 20);
    st->ap_opacity =
        add_ctrl(hwnd, 3, *st, L"EDIT", std::to_wstring(st->draft.appearance.opacity).c_str(),
                 WS_TABSTOP | ES_NUMBER, WS_EX_CLIENTEDGE, 434, 288, 72, 24, kApOpacity);

    // Footer
    st->status_label = add_ctrl(hwnd, -1, *st, L"STATIC", L"", 0, 0, 14, 464, 330, 28, kStatus);
    add_ctrl(hwnd, -1, *st, L"BUTTON", L"Save", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 354, 462, 84, 28,
             kSave);
    add_ctrl(hwnd, -1, *st, L"BUTTON", L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, 0, 446, 462, 84, 28,
             kCancel);

    show_backend_model(*st);
    show_page(*st, 0);
    if (st->theme)
      apply_window_dwm_style(hwnd, st->theme->is_dark);
    return 0;
  }
  case WM_NOTIFY: {
    const auto* hdr = reinterpret_cast<NMHDR*>(lp);
    if (hdr->idFrom == kTab && hdr->code == TCN_SELCHANGE && st) {
      const int sel = static_cast<int>(SendMessageW(st->tab, TCM_GETCURSEL, 0, 0));
      show_page(*st, sel);
      return 0;
    }
    break;
  }
  case WM_COMMAND: {
    if (!st)
      break;
    switch (LOWORD(wp)) {
    case kRefreshModels:
      refresh_models(*st);
      return 0;
    case kSaveApiKey: {
      const std::string key = get_text(st->api_key_edit);
      auto res = win32::write_search_api_key(key.empty() ? std::nullopt : std::optional(key));
      if (!res) {
        set_text(st->api_key_status, res.error());
      } else {
        st->has_api_key = !core::utf8::trim_ascii(key).empty();
        set_text(st->api_key_edit, "");
        set_text(st->api_key_status, st->has_api_key
                                         ? "Status: API key saved in Windows Credential Manager."
                                         : "Status: Using You.com free search (no key saved).");
      }
      return 0;
    }
    case kRemoveApiKey: {
      auto res = win32::write_search_api_key(std::nullopt);
      if (!res) {
        set_text(st->api_key_status, res.error());
      } else {
        st->has_api_key = false;
        set_text(st->api_key_edit, "");
        set_text(st->api_key_status, "Status: API key removed. Using free search.");
      }
      return 0;
    }
    case kScReset: {
      const core::ShortcutConfig defs;
      set_text(st->sc_open, defs.open_popup);
      set_text(st->sc_sum, defs.summarize);
      set_text(st->sc_exp, defs.explain);
      set_text(st->sc_ref, defs.refine);
      set_text(st->sc_scr, defs.capture_screen);
      set_text(st->sc_reg, defs.capture_region);
      set_text(st->status_label, "Shortcuts reset to defaults. Click Save to apply.");
      return 0;
    }
    case kSaveOpenAiApiKey: {
      const std::string key = get_text(st->openai_api_key_edit);
      auto res = win32::write_openai_api_key(key.empty() ? std::nullopt : std::optional(key));
      if (!res) {
        set_text(st->openai_api_key_status, res.error());
      } else {
        st->has_openai_api_key = !core::utf8::trim_ascii(key).empty();
        set_text(st->openai_api_key_edit, "");
        set_text(st->openai_api_key_status,
                 st->has_openai_api_key ? "Status: API key saved in Windows Credential Manager."
                                        : "Status: No API key saved (optional for local servers).");
      }
      return 0;
    }
    case kRemoveOpenAiApiKey: {
      auto res = win32::write_openai_api_key(std::nullopt);
      if (!res) {
        set_text(st->openai_api_key_status, res.error());
      } else {
        st->has_openai_api_key = false;
        set_text(st->openai_api_key_edit, "");
        set_text(st->openai_api_key_status, "Status: API key removed.");
      }
      return 0;
    }
    case kBackend:
      if (HIWORD(wp) == CBN_SELCHANGE) {
        stash_active_backend_fields(*st);
        show_backend_model(*st);
      }
      return 0;
    case kSave:
      save_settings(hwnd, *st);
      return 0;
    case kCancel:
    case IDCANCEL:
      DestroyWindow(hwnd);
      return 0;
    default:
      break;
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

void ensure_settings_class() {
  static bool registered = false;
  if (registered)
    return;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = settings_wnd_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kSettingsClass;
  RegisterClassExW(&wc);
  registered = true;
}

} // namespace

void show_settings_dialog_modal(
    HWND owner, win32::SettingsStore& store, const ResolvedTheme& theme,
    const std::function<void(const core::SettingsSnapshot&)>& on_saved) {
  ensure_settings_class();

  auto snap_res = store.snapshot();
  if (!snap_res)
    return;

  SettingsState st;
  st.store = &store;
  st.theme = &theme;
  st.on_saved = &on_saved;
  st.draft = snap_res.value().config;
  st.active_backend = st.draft.backend;
  st.has_api_key = snap_res.value().has_search_api_key;
  st.has_openai_api_key = snap_res.value().has_openai_api_key;

  const int w = 558;
  const int h = 540;
  const int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
  const int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

  HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kSettingsClass, L"TempLLM Settings",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, nullptr,
                              GetModuleHandleW(nullptr), &st);
  if (!hwnd)
    return;

  if (owner)
    EnableWindow(owner, FALSE);
  ShowWindow(hwnd, SW_SHOW);
  SetForegroundWindow(hwnd);

  MSG msg{};
  while (!st.finished && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      DestroyWindow(hwnd);
      continue;
    }
    if (!IsDialogMessageW(hwnd, &msg)) {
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
}

} // namespace templlm::ui
