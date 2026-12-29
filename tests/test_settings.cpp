#include "core/settings.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <string>

using namespace templlm::core;

TEST_CASE("DeepSeek Web round-trips independently of API and local model settings") {
  const auto cfg =
      nlohmann::json{{"backend", "deepseek-web"}, {"openaiModel", "other"}}.get<AppConfig>();
  const auto snap = make_settings_snapshot(cfg, "local-override", false, false);
  CHECK(nlohmann::json(cfg).at("backend") == "deepseek-web");
  CHECK(snap.effective_model == "DeepSeek Web");
  CHECK(snap.config.openai_model == "other");
  CHECK_FALSE(snap.has_openai_api_key);
}

TEST_CASE("AppConfig and Appearance defaults match specification") {
  const AppConfig cfg;
  CHECK(cfg.ollama_base_url == "http://localhost:11434");
  CHECK(cfg.openai_base_url == "https://api.openai.com/v1");
  CHECK(!cfg.model.has_value());
  CHECK(!cfg.openai_model.has_value());
  CHECK(cfg.ocr_engine == OcrEngine::Windows);
  CHECK(cfg.ocr_model == "glm-ocr:latest");
  CHECK(cfg.ocr_num_predict == 2048u);
  CHECK(cfg.ocr_num_ctx == 16384u);
  CHECK(cfg.web_search_enabled == true);
  CHECK(cfg.thinking == false);
  CHECK(cfg.automatic_updates == true);
  CHECK(cfg.has_completed_onboarding == false);
  CHECK(cfg.ocr_assistance == false);

  CHECK(cfg.shortcuts.open_popup == "Ctrl+Shift+Space");
  CHECK(cfg.shortcuts.summarize == "Ctrl+Shift+S");
  CHECK(cfg.shortcuts.explain == "Ctrl+Shift+E");
  CHECK(cfg.shortcuts.refine == "Ctrl+Shift+R");
  CHECK(cfg.shortcuts.capture_screen == "Ctrl+Shift+I");
  CHECK(cfg.shortcuts.capture_region == "Ctrl+Shift+G");

  CHECK(cfg.appearance.mode == ColorMode::System);
  CHECK(cfg.appearance.accent == "#8b5cf6");
  CHECK(!cfg.appearance.light_background.has_value());
  CHECK(!cfg.appearance.light_foreground.has_value());
  CHECK(!cfg.appearance.dark_background.has_value());
  CHECK(!cfg.appearance.dark_foreground.has_value());
  CHECK(cfg.appearance.ui_font == UiFont::System);
  CHECK(cfg.appearance.response_font == ResponseFont::Same);
  CHECK(cfg.appearance.code_font == CodeFont::CascadiaCode);
  CHECK(cfg.appearance.ui_font_size == 13u);
  CHECK(cfg.appearance.response_font_size == 14u);
  CHECK(cfg.appearance.code_font_size == 12u);
  CHECK(cfg.appearance.window_width == 510u);
  CHECK(cfg.appearance.chat_max_height == 900u);
  CHECK(cfg.appearance.settings_max_height == 680u);
  CHECK(cfg.appearance.opacity == 96u);
  CHECK(cfg.appearance.reduce_motion == MotionPreference::System);
}

TEST_CASE("AppConfig normalization trims URL slashes, model, and colors") {
  AppConfig cfg;
  cfg.ollama_base_url = "  https://ollama.example.com///  ";
  cfg.model = "  llama3.2:latest  ";
  cfg.openai_base_url = "  http://127.0.0.1:9000/v1///  ";
  cfg.openai_model = "  gpt-4o-mini  ";
  cfg.ocr_model = "  glm-ocr:latest  ";
  cfg.shortcuts.capture_region = "   ";
  cfg.appearance.accent = "  #AABBCC ";
  cfg.appearance.light_background = "   ";
  cfg.appearance.dark_background = "#010203";

  const auto norm = cfg.normalized();
  REQUIRE(norm.is_ok());
  CHECK(norm.value().ollama_base_url == "https://ollama.example.com");
  REQUIRE(norm.value().model.has_value());
  CHECK(*norm.value().model == "llama3.2:latest");
  CHECK(norm.value().openai_base_url == "http://127.0.0.1:9000/v1");
  REQUIRE(norm.value().openai_model.has_value());
  CHECK(*norm.value().openai_model == "gpt-4o-mini");
  CHECK(norm.value().ocr_model == "glm-ocr:latest");
  CHECK(norm.value().shortcuts.capture_region.empty());
  CHECK(norm.value().appearance.accent == "#aabbcc");
  CHECK(!norm.value().appearance.light_background.has_value());
  REQUIRE(norm.value().appearance.dark_background.has_value());
  CHECK(*norm.value().appearance.dark_background == "#010203");

  cfg.model = "   ";
  const auto empty_model = cfg.normalized();
  REQUIRE(empty_model.is_ok());
  CHECK(!empty_model.value().model.has_value());
}

TEST_CASE("AppConfig rejects invalid URL, OCR settings, shortcuts, and appearance") {
  SUBCASE("Invalid Ollama base URLs") {
    for (const char* bad : {"", "ftp://localhost:11434", "localhost:11434", "http://host:99999"}) {
      AppConfig cfg;
      cfg.ollama_base_url = bad;
      CHECK(cfg.normalized().is_err());
    }
  }

  SUBCASE("Invalid OpenAI base URLs") {
    for (const char* bad : {"", "ftp://api.openai.com/v1", "api.openai.com/v1"}) {
      AppConfig cfg;
      cfg.openai_base_url = bad;
      CHECK(cfg.normalized().is_err());
    }
  }

  SUBCASE("Invalid OCR model and token limits") {
    AppConfig cfg;
    cfg.ocr_model = "   ";
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.ocr_num_predict = 255;
    CHECK(cfg.normalized().is_err());
    cfg.ocr_num_predict = 8193;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.ocr_num_ctx = 4095;
    CHECK(cfg.normalized().is_err());
    cfg.ocr_num_ctx = 32769;
    CHECK(cfg.normalized().is_err());
  }

  SUBCASE("Invalid and duplicate shortcuts") {
    CHECK(parse_shortcut("").is_err());
    CHECK(parse_shortcut("Space").is_err());
    CHECK(parse_shortcut("Ctrl+").is_err());
    CHECK(parse_shortcut("Ctrl+A+B").is_err());
    CHECK(parse_shortcut("Ctrl+UnknownKey").is_err());

    const auto parsed = parse_shortcut("Ctrl+Shift+F12");
    REQUIRE(parsed.is_ok());
    CHECK(parsed.value().modifiers == (kModCtrl | kModShift));
    CHECK(parsed.value().vk_code == 0x7Bu);

    AppConfig cfg;
    cfg.shortcuts.explain = "NotAShortcut";
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.shortcuts.explain = "shift+ctrl+s";
    CHECK(cfg.normalized().is_err());
  }

  SUBCASE("Invalid appearance including CSS injection in accent") {
    for (const char* bad_color :
         {"#8b5cf6; background: red", "url(javascript:1)", "red", "#fff", "#12345g", "8b5cf6"}) {
      AppConfig cfg;
      cfg.appearance.accent = bad_color;
      CHECK(cfg.normalized().is_err());
    }

    AppConfig cfg;
    cfg.appearance.light_foreground = "#123456;color:blue";
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.ui_font_size = 11;
    CHECK(cfg.normalized().is_err());
    cfg.appearance.ui_font_size = 19;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.response_font_size = 23;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.code_font_size = 9;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.window_width = 459;
    CHECK(cfg.normalized().is_err());
    cfg.appearance.window_width = 1001;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.chat_max_height = 479;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.settings_max_height = 1201;
    CHECK(cfg.normalized().is_err());

    cfg = AppConfig{};
    cfg.appearance.opacity = 39;
    CHECK(cfg.normalized().is_err());
    cfg.appearance.opacity = 101;
    CHECK(cfg.normalized().is_err());
  }
}

TEST_CASE("Legacy JSON fields are ignored and no secrets are serialized") {
  const nlohmann::json legacy = {
      {"ollamaBaseUrl", "http://127.0.0.1:11434"},
      {"model", "qwen3:8b"},
      {"ocrEngine", "ollama"},
      {"visionEnabled", true},
      {"readRegion", true},
      {"readScreen", false},
      {"apiKey", "super-secret-value"},
      {"searchApiKey", "another-secret"},
      {"webSearchEnabled", false},
      {"thinking", true},
  };

  const AppConfig loaded = legacy.get<AppConfig>();
  CHECK(loaded.ollama_base_url == "http://127.0.0.1:11434");
  REQUIRE(loaded.model.has_value());
  CHECK(*loaded.model == "qwen3:8b");
  CHECK(loaded.ocr_engine == OcrEngine::Ollama);
  CHECK(loaded.web_search_enabled == false);
  CHECK(loaded.thinking == true);

  const nlohmann::json saved = loaded;
  CHECK(!saved.contains("apiKey"));
  CHECK(!saved.contains("searchApiKey"));
  CHECK(!saved.contains("visionEnabled"));
  CHECK(!saved.contains("readRegion"));
  CHECK(!saved.contains("readScreen"));
  CHECK(saved.dump().find("super-secret-value") == std::string::npos);
  CHECK(saved.dump().find("another-secret") == std::string::npos);

  const auto roundtrip = saved.get<AppConfig>();
  CHECK(roundtrip == loaded);
}

TEST_CASE("make_settings_snapshot applies TEMPLLM_OLLAMA_MODEL override") {
  CHECK(kModelOverrideEnv == "TEMPLLM_OLLAMA_MODEL");

  AppConfig cfg;
  const auto default_snap = make_settings_snapshot(cfg, "env-model", false);
  CHECK(default_snap.effective_model == std::string(kDefaultAntigravityModel));
  CHECK(default_snap.config.backend == Backend::Antigravity);

  cfg.backend = Backend::Ollama;
  const auto none_snap = make_settings_snapshot(cfg, std::nullopt, false);
  CHECK(!none_snap.effective_model.has_value());
  CHECK(none_snap.model_source == ModelSource::None);
  CHECK(none_snap.has_search_api_key == false);

  cfg.model = "gemma3:4b";
  const auto settings_snap = make_settings_snapshot(cfg, "   ", true);
  REQUIRE(settings_snap.effective_model.has_value());
  CHECK(*settings_snap.effective_model == "gemma3:4b");
  CHECK(settings_snap.model_source == ModelSource::Settings);
  CHECK(settings_snap.has_search_api_key == true);

  const auto env_snap = make_settings_snapshot(cfg, "  env-model:latest  ", true);
  REQUIRE(env_snap.effective_model.has_value());
  CHECK(*env_snap.effective_model == "env-model:latest");
  CHECK(env_snap.model_source == ModelSource::Environment);

  cfg.backend = Backend::OpenAI;
  cfg.openai_model = "  custom-model  ";
  const auto openai_snap = make_settings_snapshot(cfg, "ignored-env", false, true);
  REQUIRE(openai_snap.effective_model.has_value());
  CHECK(*openai_snap.effective_model == "custom-model");
  CHECK(openai_snap.model_source == ModelSource::Settings);
  CHECK(openai_snap.has_openai_api_key == true);
}

TEST_CASE("validate_search_api_key validates format, empties, whitespace, controls, and length") {
  const auto null_res = validate_search_api_key(std::nullopt);
  REQUIRE(null_res.is_ok());
  CHECK(!null_res.value().has_value());

  const auto empty_res = validate_search_api_key(std::string("   \t\r\n "));
  REQUIRE(empty_res.is_ok());
  CHECK(!empty_res.value().has_value());

  const auto valid_res = validate_search_api_key(std::string("  ydc-test-key_123  "));
  REQUIRE(valid_res.is_ok());
  REQUIRE(valid_res.value().has_value());
  CHECK(*valid_res.value() == "ydc-test-key_123");

  const std::string max_valid(4096, 'k');
  const auto max_res = validate_search_api_key(max_valid);
  REQUIRE(max_res.is_ok());
  REQUIRE(max_res.value().has_value());
  CHECK(max_res.value()->size() == 4096u);

  const std::string too_long(4097, 'k');
  CHECK(validate_search_api_key(too_long).is_err());

  CHECK(validate_search_api_key(std::string("abc def")).is_err());
  CHECK(validate_search_api_key(std::string("abc\ndef")).is_err());
  CHECK(validate_search_api_key(std::string("abc\tdef")).is_err());
  CHECK(validate_search_api_key(std::string("abc\x01"
                                            "def"))
            .is_err());
  CHECK(validate_search_api_key(std::string("abc\x7F"
                                            "def"))
            .is_err());
  CHECK(validate_search_api_key(std::string("abc\x80"
                                            "def"))
            .is_err());
}

TEST_CASE("Legacy speech settings cannot disable or replace chat shortcuts") {
  const nlohmann::json legacy = {{"voice", {{"ttsSpeed", -2}}},
                                 {"shortcuts", {{"openPopup", "Alt+P"}, {"voiceChat", "Alt+P"}}}};
  auto normalized = legacy.get<AppConfig>().normalized();
  REQUIRE(normalized.is_ok());
  CHECK(normalized.value().shortcuts.open_popup == "Alt+P");
  const nlohmann::json saved = normalized.value();
  CHECK_FALSE(saved.contains("voice"));
  CHECK_FALSE(saved.at("shortcuts").contains("voiceChat"));
}
