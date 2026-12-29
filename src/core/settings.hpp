#pragma once

#include "core/appearance.hpp"
#include "core/result.hpp"

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace templlm::core {

inline constexpr std::string_view kDefaultOllamaBaseUrl = "http://localhost:11434";
inline constexpr std::string_view kDefaultOpenAiBaseUrl = "https://api.openai.com/v1";
inline constexpr std::string_view kDefaultOcrModel = "glm-ocr:latest";
inline constexpr std::uint32_t kDefaultOcrNumPredict = 2048;
inline constexpr std::uint32_t kDefaultOcrNumCtx = 16384;
inline constexpr std::uint32_t kMinOcrNumPredict = 256;
inline constexpr std::uint32_t kMaxOcrNumPredict = 8192;
inline constexpr std::uint32_t kMinOcrNumCtx = 4096;
inline constexpr std::uint32_t kMaxOcrNumCtx = 32768;
inline constexpr std::string_view kDefaultAntigravityModel = "gemini-helium-medium";
inline constexpr std::string_view kModelOverrideEnv = "TEMPLLM_OLLAMA_MODEL";

// Platform-independent modifier flags (aligned with Win32 MOD_* bits).
enum ShortcutModifier : std::uint32_t {
  kModAlt = 0x0001,
  kModCtrl = 0x0002,
  kModShift = 0x0004,
  kModWin = 0x0008,
};

struct ParsedShortcut {
  std::uint32_t modifiers = 0;
  std::uint32_t vk_code = 0;

  [[nodiscard]] std::uint64_t id() const noexcept {
    return (static_cast<std::uint64_t>(modifiers) << 32) | static_cast<std::uint64_t>(vk_code);
  }
  bool operator==(const ParsedShortcut& other) const = default;
};

[[nodiscard]] Result<ParsedShortcut> parse_shortcut(std::string_view text);

struct ShortcutConfig {
  std::string open_popup = "Ctrl+Shift+Space";
  std::string summarize = "Ctrl+Shift+S";
  std::string explain = "Ctrl+Shift+E";
  std::string refine = "Ctrl+Shift+R";
  std::string capture_screen = "Ctrl+Shift+I";
  std::string capture_region = "Ctrl+Shift+G";

  [[nodiscard]] std::array<std::pair<std::string_view, std::string_view>, 6> bindings() const;
  [[nodiscard]] Result<ShortcutConfig> normalized() const;
  bool operator==(const ShortcutConfig& other) const = default;
};

enum class OcrEngine { Windows, Ollama };
enum class Backend { Antigravity, Ollama, OpenAI, DeepSeekWeb };
enum class ModelSource { Settings, Environment, None };

struct AppConfig {
  Backend backend = Backend::Antigravity;
  std::string antigravity_model = std::string(kDefaultAntigravityModel);
  std::string antigravity_dir; // empty: pick a signed-in account automatically
  std::string ollama_base_url = std::string(kDefaultOllamaBaseUrl);
  std::optional<std::string> model;
  std::string openai_base_url = std::string(kDefaultOpenAiBaseUrl);
  std::optional<std::string> openai_model;
  OcrEngine ocr_engine = OcrEngine::Windows;
  std::string ocr_model = std::string(kDefaultOcrModel);
  std::uint32_t ocr_num_predict = kDefaultOcrNumPredict;
  std::uint32_t ocr_num_ctx = kDefaultOcrNumCtx;
  bool thinking = false;
  bool ocr_assistance = false;
  bool has_completed_onboarding = false;
  bool automatic_updates = true;
  bool web_search_enabled = true;
  ShortcutConfig shortcuts;
  Appearance appearance;

  [[nodiscard]] Result<AppConfig> normalized() const;
  bool operator==(const AppConfig& other) const = default;
};

struct SettingsSnapshot {
  AppConfig config;
  std::optional<std::string> effective_model;
  ModelSource model_source = ModelSource::None;
  bool has_search_api_key = false;
  bool has_openai_api_key = false;
};

[[nodiscard]] SettingsSnapshot
make_settings_snapshot(const AppConfig& config,
                       std::optional<std::string> env_model_override = std::nullopt,
                       bool has_search_api_key = false, bool has_openai_api_key = false);

// Validates an optional You.com API key before storing in Windows Credential Manager.
[[nodiscard]] Result<std::optional<std::string>>
validate_search_api_key(const std::optional<std::string>& raw_key);

[[nodiscard]] std::string to_string(Backend backend);
[[nodiscard]] std::string to_string(OcrEngine engine);
[[nodiscard]] std::string to_string(ModelSource source);

void to_json(nlohmann::json& j, const ShortcutConfig& s);
void from_json(const nlohmann::json& j, ShortcutConfig& s);
void to_json(nlohmann::json& j, const AppConfig& c);
void from_json(const nlohmann::json& j, AppConfig& c);

} // namespace templlm::core
