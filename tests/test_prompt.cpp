#include "core/prompt.hpp"
#include "core/templates.hpp"

#include <cctype>
#include <chrono>
#include <doctest/doctest.h>
#include <string>

using namespace templlm::core;

namespace {

bool is_digit(char c) {
  return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

} // namespace

TEST_CASE("DeepSeek Web keeps private text out of the default URL and omits window metadata") {
  PromptRequest req;
  req.intent = IntentCustom{"  Vì sao 2 + 2 = 4?  "};
  req.context = PromptContext{"private app", "private title"};
  const auto plain = build_deepseek_web_prompt(req, false, false);
  REQUIRE(plain);
  CHECK(plain.value().url == "https://chat.deepseek.com/");
  CHECK(plain.value().text == "Vì sao 2 + 2 = 4?");

  req.selected_text = "selected words";
  req.intent = IntentQuickAction{QuickAction::Summarize};
  const auto summary = build_deepseek_web_prompt(req, false, false);
  REQUIRE(summary);
  CHECK(summary.value().url == plain.value().url);
  CHECK(summary.value().text.find("private") == std::string::npos);
  CHECK(summary.value().text.find("selected words") != std::string::npos);
  CHECK(summary.value().text.find("Summarize") != std::string::npos);
  CHECK(build_deepseek_web_prompt(req, false, true).is_err());
  CHECK(build_deepseek_web_prompt(req, true, false).is_err());
  req.has_image = true;
  CHECK(build_deepseek_web_prompt(req, false, false).is_err());
}

TEST_CASE("DeepSeek Web direct links are opt-in, escaped and bounded") {
  PromptRequest req;
  req.intent = IntentCustom{"x&search=1 #? đ"};
  const auto link = build_deepseek_web_prompt(req, false, true);
  REQUIRE(link);
  CHECK(link.value().url.starts_with(
      "https://chat.deepseek.com/?q=x%26search%3D1%20%23%3F%20%C4%91&"));
  CHECK(link.value().url.find("&thinking=1") != std::string::npos);
  CHECK(link.value().url.find("&autosend=1") != std::string::npos);
  req.intent = IntentCustom{std::string(900, '&')};
  CHECK(build_deepseek_web_prompt(req, false, true).is_err());
  CHECK(build_deepseek_web_prompt(req, false, false).is_ok());
  req.intent = IntentCustom{"  "};
  CHECK(build_deepseek_web_prompt(req, false, false).is_err());
}

TEST_CASE("build_prompt supports QuickActions, Custom, and Research intents") {
  SUBCASE("Explain text vs image") {
    PromptRequest text_req;
    text_req.selected_text = "RAII manages resource lifetimes.";
    text_req.intent = IntentQuickAction{QuickAction::Explain};
    const auto text_res = build_prompt(text_req);
    REQUIRE(text_res.is_ok());
    REQUIRE(text_res.value().size() == 2u);
    CHECK(text_res.value()[0].role == ChatRole::System);
    CHECK(text_res.value()[1].role == ChatRole::User);
    CHECK(text_res.value()[1].content.find(templates::text(templates::TemplateId::ExplainText)) !=
          std::string::npos);
    CHECK(text_res.value()[1].content.find("RAII manages resource lifetimes.") !=
          std::string::npos);

    PromptRequest img_req;
    img_req.has_image = true;
    img_req.intent = IntentQuickAction{QuickAction::Explain};
    const auto img_res = build_prompt(img_req);
    REQUIRE(img_res.is_ok());
    CHECK(img_res.value()[1].content.find(templates::text(templates::TemplateId::ExplainImage)) !=
          std::string::npos);
    CHECK(img_res.value()[1].content.find("screenshot is attached") != std::string::npos);
  }

  SUBCASE("Summarize and Refine") {
    PromptRequest sum_req;
    sum_req.selected_text = "Long document body.";
    sum_req.intent = IntentQuickAction{QuickAction::Summarize};
    const auto sum_res = build_prompt(sum_req);
    REQUIRE(sum_res.is_ok());
    CHECK(sum_res.value()[1].content.find(templates::text(templates::TemplateId::Summarize)) !=
          std::string::npos);

    PromptRequest ref_req;
    ref_req.selected_text = "Rough draft sentence.";
    ref_req.intent = IntentQuickAction{QuickAction::Refine};
    const auto ref_res = build_prompt(ref_req);
    REQUIRE(ref_res.is_ok());
    CHECK(ref_res.value()[1].content.find(templates::text(templates::TemplateId::Refine)) !=
          std::string::npos);
  }

  SUBCASE("Custom intent with context") {
    PromptRequest custom_req;
    custom_req.intent = IntentCustom{"  Translate this to French.  "};
    custom_req.context = PromptContext{"Editor", "notes.md"};
    const auto res = build_prompt(custom_req);
    REQUIRE(res.is_ok());
    CHECK(res.value()[1].content.find("Translate this to French.") != std::string::npos);
    CHECK(res.value()[1].content.find("Source application: Editor") != std::string::npos);
    CHECK(res.value()[1].content.find("Window title: notes.md") != std::string::npos);
  }

  SUBCASE("Research intent") {
    PromptRequest req;
    req.intent = IntentResearch{"Latest C++20 compiler status"};
    const auto res = build_prompt(req);
    REQUIRE(res.is_ok());
    CHECK(res.value()[1].content.find("web_search") != std::string::npos);
    CHECK(res.value()[1].content.find("Latest C++20 compiler status") != std::string::npos);

    PromptRequest with_sel;
    with_sel.selected_text = "Some claim to verify.";
    with_sel.intent = IntentResearch{""};
    CHECK(build_prompt(with_sel).is_ok());
  }
}

TEST_CASE("build_prompt rejects empty instructions and missing reference") {
  PromptRequest missing_ref;
  missing_ref.intent = IntentQuickAction{QuickAction::Explain};
  CHECK(build_prompt(missing_ref).is_err());

  missing_ref.selected_text = "   \t\n  ";
  CHECK(build_prompt(missing_ref).is_err());

  PromptRequest empty_custom;
  empty_custom.selected_text = "Some text";
  empty_custom.intent = IntentCustom{"   "};
  CHECK(build_prompt(empty_custom).is_err());

  PromptRequest empty_research;
  empty_research.intent = IntentResearch{"  "};
  CHECK(build_prompt(empty_research).is_err());
}

TEST_CASE("RFC3339 clock formatters and current_clock_context") {
  const auto epoch = std::chrono::system_clock::time_point{};
  CHECK(format_utc_rfc3339(epoch) == "1970-01-01T00:00:00Z");

  const auto fixed = std::chrono::system_clock::from_time_t(1704067200);
  CHECK(format_utc_rfc3339(fixed) == "2024-01-01T00:00:00Z");

  const std::string local = format_local_rfc3339(fixed);
  REQUIRE(local.size() == 25u);
  CHECK(local[4] == '-');
  CHECK(local[7] == '-');
  CHECK(local[10] == 'T');
  CHECK(local[13] == ':');
  CHECK(local[16] == ':');
  CHECK((local[19] == '+' || local[19] == '-'));
  CHECK(local[22] == ':');
  CHECK(is_digit(local[20]));
  CHECK(is_digit(local[21]));
  CHECK(is_digit(local[23]));
  CHECK(is_digit(local[24]));

  const std::string clock_ctx = current_clock_context(fixed);
  CHECK(clock_ctx.find("2024-01-01T00:00:00Z") != std::string::npos);
  CHECK(clock_ctx.find(local) != std::string::npos);
}

TEST_CASE("set_web_search_context replaces previous runtime message at index 1") {
  PromptRequest req;
  req.selected_text = "Hello world";
  auto built = build_prompt(req);
  REQUIRE(built.is_ok());
  auto messages = built.value();

  set_web_search_context(messages, WebSearchState::Enabled);
  REQUIRE(messages.size() == 3u);
  CHECK(messages[0].role == ChatRole::System);
  CHECK(messages[1].role == ChatRole::System);
  CHECK(messages[1].content.starts_with(templates::runtime_marker()));
  CHECK(messages[1].content.find(templates::text(templates::TemplateId::SearchEnabled)) !=
        std::string::npos);
  CHECK(messages[2].role == ChatRole::User);

  set_web_search_context(messages, WebSearchState::Disabled);
  REQUIRE(messages.size() == 3u);
  CHECK(messages[1].content.find(templates::text(templates::TemplateId::SearchDisabled)) !=
        std::string::npos);
  CHECK(messages[1].content.find(templates::text(templates::TemplateId::SearchEnabled)) ==
        std::string::npos);

  set_web_search_context(messages, WebSearchState::Unavailable);
  REQUIRE(messages.size() == 3u);
  CHECK(messages[1].content.find(templates::text(templates::TemplateId::SearchUnavailable)) !=
        std::string::npos);

  std::vector<ChatMessage> empty_msgs;
  set_web_search_context(empty_msgs, WebSearchState::Disabled);
  REQUIRE(empty_msgs.size() == 1u);
  CHECK(empty_msgs[0].role == ChatRole::System);
  CHECK(empty_msgs[0].content.starts_with(templates::runtime_marker()));
}
