#include "core/settings.hpp"

#include "core/url.hpp"
#include "core/utf8.hpp"

#include <charconv>
#include <unordered_set>

namespace templlm::core {
namespace {

std::optional<std::uint32_t> parse_key_vk(std::string_view key) {
  const std::string lower = utf8::to_ascii_lower(key);
  if (lower.size() == 1) {
    const char c = lower[0];
    if (c >= 'a' && c <= 'z') {
      return static_cast<std::uint32_t>(c - 'a' + 'A');
    }
    if (c >= '0' && c <= '9') {
      return static_cast<std::uint32_t>(c);
    }
  }
  if (lower == "space")
    return 0x20;
  if (lower == "enter" || lower == "return")
    return 0x0D;
  if (lower == "tab")
    return 0x09;
  if (lower == "esc" || lower == "escape")
    return 0x1B;
  if (lower == "backspace")
    return 0x08;
  if (lower == "delete" || lower == "del")
    return 0x2E;
  if (lower == "insert" || lower == "ins")
    return 0x2D;
  if (lower == "home")
    return 0x24;
  if (lower == "end")
    return 0x23;
  if (lower == "pageup" || lower == "pgup")
    return 0x21;
  if (lower == "pagedown" || lower == "pgdn")
    return 0x22;
  if (lower == "left" || lower == "arrowleft")
    return 0x25;
  if (lower == "up" || lower == "arrowup")
    return 0x26;
  if (lower == "right" || lower == "arrowright")
    return 0x27;
  if (lower == "down" || lower == "arrowdown")
    return 0x28;
  if (lower.size() >= 2 && lower[0] == 'f') {
    int num = 0;
    const auto* start = lower.data() + 1;
    const auto* end = lower.data() + lower.size();
    const auto [ptr, ec] = std::from_chars(start, end, num);
    if (ec == std::errc{} && ptr == end && num >= 1 && num <= 24) {
      return static_cast<std::uint32_t>(0x70 + (num - 1)); // VK_F1..VK_F24
    }
  }
  return std::nullopt;
}

} // namespace

Result<ParsedShortcut> parse_shortcut(std::string_view text) {
  const std::string_view trimmed = utf8::trim_ascii(text);
  if (trimmed.empty()) {
    return Result<ParsedShortcut>::err("Shortcut cannot be empty.");
  }

  std::uint32_t modifiers = 0;
  std::optional<std::uint32_t> vk;

  std::size_t pos = 0;
  while (pos <= trimmed.size()) {
    const std::size_t plus = trimmed.find('+', pos);
    const std::string_view raw_part =
        (plus == std::string_view::npos) ? trimmed.substr(pos) : trimmed.substr(pos, plus - pos);
    const std::string_view part = utf8::trim_ascii(raw_part);
    if (part.empty()) {
      return Result<ParsedShortcut>::err("Invalid shortcut syntax.");
    }
    const std::string lower = utf8::to_ascii_lower(part);
    if (lower == "ctrl" || lower == "control") {
      modifiers |= kModCtrl;
    } else if (lower == "shift") {
      modifiers |= kModShift;
    } else if (lower == "alt" || lower == "option") {
      modifiers |= kModAlt;
    } else if (lower == "win" || lower == "super" || lower == "meta" || lower == "cmd") {
      modifiers |= kModWin;
    } else {
      if (vk.has_value()) {
        return Result<ParsedShortcut>::err("Shortcut can only contain one primary key.");
      }
      vk = parse_key_vk(part);
      if (!vk.has_value()) {
        return Result<ParsedShortcut>::err("Unsupported shortcut key.");
      }
    }
    if (plus == std::string_view::npos)
      break;
    pos = plus + 1;
  }

  if (!vk.has_value() || modifiers == 0) {
    return Result<ParsedShortcut>::err(
        "Use at least one modifier (Ctrl, Shift, Alt, Win) plus a key.");
  }

  return Result<ParsedShortcut>::ok(ParsedShortcut{modifiers, *vk});
}

std::array<std::pair<std::string_view, std::string_view>, 6> ShortcutConfig::bindings() const {
  return {{
      {"Open popup", open_popup},
      {"Summarize", summarize},
      {"Explain", explain},
      {"Refine", refine},
      {"Capture screen", capture_screen},
      {"Capture region", capture_region},
  }};
}

Result<ShortcutConfig> ShortcutConfig::normalized() const {
  ShortcutConfig copy = *this;
  std::unordered_set<std::uint64_t> seen;

  const std::array<std::pair<std::string_view, std::string*>, 6> fields = {{
      {"Open popup", &copy.open_popup},
      {"Summarize", &copy.summarize},
      {"Explain", &copy.explain},
      {"Refine", &copy.refine},
      {"Capture screen", &copy.capture_screen},
      {"Capture region", &copy.capture_region},
  }};

  for (const auto& [name, ptr] : fields) {
    *ptr = std::string(utf8::trim_ascii(*ptr));
    if (ptr->empty())
      continue;
    auto parsed = parse_shortcut(*ptr);
    if (!parsed) {
      return Result<ShortcutConfig>::err(
          std::string(name) +
          " needs a shortcut such as Ctrl+Shift+S, or leave it blank to disable it.");
    }
    if (!seen.insert(parsed.value().id()).second) {
      return Result<ShortcutConfig>::err("Each shortcut needs a different key combination.");
    }
  }
  return Result<ShortcutConfig>::ok(std::move(copy));
}

Result<AppConfig> AppConfig::normalized() const {
  AppConfig copy = *this;

  std::string base = std::string(utf8::trim_ascii(copy.ollama_base_url));
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  auto parsed_url = url::parse_http_url(base);
  if (!parsed_url) {
    return Result<AppConfig>::err("Enter a valid http:// or https:// Ollama address.");
  }
  copy.ollama_base_url = std::move(base);

  if (copy.model.has_value()) {
    const std::string_view m = utf8::trim_ascii(*copy.model);
    if (m.empty()) {
      copy.model.reset();
    } else {
      copy.model = std::string(m);
    }
  }

  std::string openai_base = std::string(utf8::trim_ascii(copy.openai_base_url));
  while (!openai_base.empty() && openai_base.back() == '/') {
    openai_base.pop_back();
  }
  auto parsed_openai_url = url::parse_http_url(openai_base);
  if (!parsed_openai_url) {
    return Result<AppConfig>::err("Enter a valid http:// or https:// OpenAI-compatible API URL.");
  }
  copy.openai_base_url = std::move(openai_base);

  if (copy.openai_model.has_value()) {
    const std::string_view m = utf8::trim_ascii(*copy.openai_model);
    if (m.empty()) {
      copy.openai_model.reset();
    } else {
      copy.openai_model = std::string(m);
    }
  }

  copy.antigravity_model = std::string(utf8::trim_ascii(copy.antigravity_model));
  if (copy.antigravity_model.empty()) {
    copy.antigravity_model = std::string(kDefaultAntigravityModel);
  }
  copy.antigravity_dir = std::string(utf8::trim_ascii(copy.antigravity_dir));

  copy.ocr_model = std::string(utf8::trim_ascii(copy.ocr_model));
  if (copy.ocr_model.empty()) {
    return Result<AppConfig>::err("Choose an OCR model before using Ollama OCR.");
  }

  if (copy.ocr_num_predict < kMinOcrNumPredict || copy.ocr_num_predict > kMaxOcrNumPredict) {
    return Result<AppConfig>::err("OCR output limit must be between " +
                                  std::to_string(kMinOcrNumPredict) + " and " +
                                  std::to_string(kMaxOcrNumPredict) + " tokens.");
  }
  if (copy.ocr_num_ctx < kMinOcrNumCtx || copy.ocr_num_ctx > kMaxOcrNumCtx) {
    return Result<AppConfig>::err("OCR context must be between " + std::to_string(kMinOcrNumCtx) +
                                  " and " + std::to_string(kMaxOcrNumCtx) + " tokens.");
  }

  auto sc = copy.shortcuts.normalized();
  if (!sc)
    return Result<AppConfig>::err(sc.error());
  copy.shortcuts = std::move(sc.value());

  auto ap = copy.appearance.normalized();
  if (!ap)
    return Result<AppConfig>::err(ap.error());
  copy.appearance = std::move(ap.value());

  return Result<AppConfig>::ok(std::move(copy));
}

SettingsSnapshot make_settings_snapshot(const AppConfig& config,
                                        std::optional<std::string> env_model_override,
                                        bool has_search_api_key, bool has_openai_api_key) {
  SettingsSnapshot snap;
  snap.config = config;
  snap.has_search_api_key = has_search_api_key;
  snap.has_openai_api_key = has_openai_api_key;

  if (config.backend == Backend::DeepSeekWeb) {
    snap.effective_model = "DeepSeek Web";
    return snap;
  }

  if (config.backend == Backend::Antigravity) {
    snap.effective_model = config.antigravity_model;
    snap.model_source = ModelSource::Settings;
    return snap;
  }

  if (config.backend == Backend::OpenAI) {
    if (config.openai_model.has_value() && !utf8::trim_ascii(*config.openai_model).empty()) {
      snap.effective_model = std::string(utf8::trim_ascii(*config.openai_model));
      snap.model_source = ModelSource::Settings;
    } else {
      snap.effective_model = std::nullopt;
      snap.model_source = ModelSource::None;
    }
    return snap;
  }

  if (env_model_override.has_value()) {
    const std::string_view trimmed = utf8::trim_ascii(*env_model_override);
    if (!trimmed.empty()) {
      snap.effective_model = std::string(trimmed);
      snap.model_source = ModelSource::Environment;
      return snap;
    }
  }
  if (config.model.has_value() && !utf8::trim_ascii(*config.model).empty()) {
    snap.effective_model = std::string(utf8::trim_ascii(*config.model));
    snap.model_source = ModelSource::Settings;
    return snap;
  }
  snap.effective_model = std::nullopt;
  snap.model_source = ModelSource::None;
  return snap;
}

Result<std::optional<std::string>>
validate_search_api_key(const std::optional<std::string>& raw_key) {
  if (!raw_key.has_value()) {
    return Result<std::optional<std::string>>::ok(std::nullopt);
  }
  const std::string_view trimmed = utf8::trim_ascii(*raw_key);
  if (trimmed.empty()) {
    return Result<std::optional<std::string>>::ok(std::nullopt);
  }
  if (trimmed.size() > 4096) {
    return Result<std::optional<std::string>>::err(
        "Enter a valid You.com API key without spaces or line breaks.");
  }
  for (unsigned char ch : trimmed) {
    if (ch >= 0x80 || ch <= 0x20 || ch == 0x7F) {
      return Result<std::optional<std::string>>::err(
          "Enter a valid You.com API key without spaces or line breaks.");
    }
  }
  return Result<std::optional<std::string>>::ok(std::string(trimmed));
}

std::string to_string(Backend backend) {
  switch (backend) {
  case Backend::Antigravity:
    return "antigravity";
  case Backend::Ollama:
    return "ollama";
  case Backend::OpenAI:
    return "openai";
  case Backend::DeepSeekWeb:
    return "deepseek-web";
  }
  return "antigravity";
}

std::string to_string(OcrEngine engine) {
  return engine == OcrEngine::Ollama ? "ollama" : "windows";
}

std::string to_string(ModelSource source) {
  switch (source) {
  case ModelSource::Settings:
    return "settings";
  case ModelSource::Environment:
    return "environment";
  case ModelSource::None:
    return "none";
  }
  return "none";
}

void to_json(nlohmann::json& j, const ShortcutConfig& s) {
  j = nlohmann::json{
      {"openPopup", s.open_popup},
      {"summarize", s.summarize},
      {"explain", s.explain},
      {"refine", s.refine},
      {"captureScreen", s.capture_screen},
      {"captureRegion", s.capture_region},
  };
}

void from_json(const nlohmann::json& j, ShortcutConfig& s) {
  s = ShortcutConfig{};
  if (!j.is_object())
    return;
  auto read = [&](const char* key, std::string& target) {
    if (j.contains(key) && j.at(key).is_string()) {
      target = j.at(key).get<std::string>();
    }
  };
  read("openPopup", s.open_popup);
  read("summarize", s.summarize);
  read("explain", s.explain);
  read("refine", s.refine);
  read("captureScreen", s.capture_screen);
  read("captureRegion", s.capture_region);
}

void to_json(nlohmann::json& j, const AppConfig& c) {
  j = nlohmann::json{
      {"backend", to_string(c.backend)},
      {"antigravityModel", c.antigravity_model},
      {"antigravityDir", c.antigravity_dir},
      {"ollamaBaseUrl", c.ollama_base_url},
      {"model", c.model.has_value() ? nlohmann::json(*c.model) : nlohmann::json(nullptr)},
      {"openaiBaseUrl", c.openai_base_url},
      {"openaiModel",
       c.openai_model.has_value() ? nlohmann::json(*c.openai_model) : nlohmann::json(nullptr)},
      {"ocrEngine", to_string(c.ocr_engine)},
      {"ocrModel", c.ocr_model},
      {"ocrNumPredict", c.ocr_num_predict},
      {"ocrNumCtx", c.ocr_num_ctx},
      {"thinking", c.thinking},
      {"ocrAssistance", c.ocr_assistance},
      {"hasCompletedOnboarding", c.has_completed_onboarding},
      {"automaticUpdates", c.automatic_updates},
      {"webSearchEnabled", c.web_search_enabled},
      {"shortcuts", c.shortcuts},
      {"appearance", c.appearance},
  };
}

void from_json(const nlohmann::json& j, AppConfig& c) {
  c = AppConfig{};
  if (!j.is_object())
    return;
  if (j.contains("backend") && j.at("backend").is_string()) {
    const std::string b = j.at("backend").get<std::string>();
    if (b == "ollama") {
      c.backend = Backend::Ollama;
    } else if (b == "openai") {
      c.backend = Backend::OpenAI;
    } else if (b == "deepseek-web") {
      c.backend = Backend::DeepSeekWeb;
    } else {
      c.backend = Backend::Antigravity;
    }
  }
  if (j.contains("antigravityModel") && j.at("antigravityModel").is_string()) {
    c.antigravity_model = j.at("antigravityModel").get<std::string>();
  }
  if (j.contains("antigravityDir") && j.at("antigravityDir").is_string()) {
    c.antigravity_dir = j.at("antigravityDir").get<std::string>();
  }
  if (j.contains("ollamaBaseUrl") && j.at("ollamaBaseUrl").is_string()) {
    c.ollama_base_url = j.at("ollamaBaseUrl").get<std::string>();
  }
  if (j.contains("model") && j.at("model").is_string()) {
    c.model = j.at("model").get<std::string>();
  } else {
    c.model = std::nullopt;
  }
  if (j.contains("openaiBaseUrl") && j.at("openaiBaseUrl").is_string()) {
    c.openai_base_url = j.at("openaiBaseUrl").get<std::string>();
  }
  if (j.contains("openaiModel") && j.at("openaiModel").is_string()) {
    c.openai_model = j.at("openaiModel").get<std::string>();
  } else {
    c.openai_model = std::nullopt;
  }
  if (j.contains("ocrEngine") && j.at("ocrEngine").is_string()) {
    c.ocr_engine =
        (j.at("ocrEngine").get<std::string>() == "ollama") ? OcrEngine::Ollama : OcrEngine::Windows;
  }
  if (j.contains("ocrModel") && j.at("ocrModel").is_string()) {
    c.ocr_model = j.at("ocrModel").get<std::string>();
  }
  if (j.contains("ocrNumPredict") && j.at("ocrNumPredict").is_number_unsigned()) {
    c.ocr_num_predict = j.at("ocrNumPredict").get<std::uint32_t>();
  }
  if (j.contains("ocrNumCtx") && j.at("ocrNumCtx").is_number_unsigned()) {
    c.ocr_num_ctx = j.at("ocrNumCtx").get<std::uint32_t>();
  }
  if (j.contains("thinking") && j.at("thinking").is_boolean()) {
    c.thinking = j.at("thinking").get<bool>();
  }
  if (j.contains("ocrAssistance") && j.at("ocrAssistance").is_boolean()) {
    c.ocr_assistance = j.at("ocrAssistance").get<bool>();
  }
  if (j.contains("hasCompletedOnboarding") && j.at("hasCompletedOnboarding").is_boolean()) {
    c.has_completed_onboarding = j.at("hasCompletedOnboarding").get<bool>();
  }
  if (j.contains("automaticUpdates") && j.at("automaticUpdates").is_boolean()) {
    c.automatic_updates = j.at("automaticUpdates").get<bool>();
  }
  if (j.contains("webSearchEnabled") && j.at("webSearchEnabled").is_boolean()) {
    c.web_search_enabled = j.at("webSearchEnabled").get<bool>();
  }
  if (j.contains("shortcuts") && j.at("shortcuts").is_object()) {
    c.shortcuts = j.at("shortcuts").get<ShortcutConfig>();
  }
  if (j.contains("appearance") && j.at("appearance").is_object()) {
    c.appearance = j.at("appearance").get<Appearance>();
  }
  // Legacy fields (visionEnabled, readRegion, readScreen) and secrets (apiKey) are ignored.
}

} // namespace templlm::core
