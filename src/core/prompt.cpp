#include "core/prompt.hpp"

#include "core/templates.hpp"
#include "core/url.hpp"
#include "core/utf8.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace templlm::core {
namespace {

std::tm to_utc_tm(std::time_t t) {
  std::tm out{};
  gmtime_s(&out, &t);
  return out;
}

std::tm to_local_tm(std::time_t t) {
  std::tm out{};
  localtime_s(&out, &t);
  return out;
}

std::string instruction_for(const PromptIntent& intent, bool has_image) {
  if (const auto* qa = std::get_if<IntentQuickAction>(&intent)) {
    switch (qa->action) {
    case QuickAction::Explain:
      return templates::text(has_image ? templates::TemplateId::ExplainImage
                                       : templates::TemplateId::ExplainText);
    case QuickAction::Summarize:
      return templates::text(templates::TemplateId::Summarize);
    case QuickAction::Refine:
      return templates::text(templates::TemplateId::Refine);
    }
  }
  if (const auto* custom = std::get_if<IntentCustom>(&intent)) {
    return std::string(utf8::trim_ascii(custom->instruction));
  }
  const auto& research = std::get<IntentResearch>(intent);
  const std::string instr = std::string(utf8::trim_ascii(research.instruction));
  const std::array<templates::Binding, 1> bindings = {{{"instruction", instr}}};
  auto rendered = templates::render(templates::TemplateId::Research, bindings);
  return rendered ? rendered.value() : instr;
}

std::string format_context(const std::optional<PromptContext>& context) {
  if (!context.has_value())
    return {};
  std::string out;
  if (context->application_name.has_value()) {
    const std::string_view app = utf8::trim_ascii(*context->application_name);
    if (!app.empty()) {
      out.append("\nSource application: ");
      out.append(app);
    }
  }
  if (context->window_title.has_value()) {
    const std::string_view title = utf8::trim_ascii(*context->window_title);
    if (!title.empty()) {
      out.append("\nWindow title: ");
      out.append(title);
    }
  }
  return out;
}

} // namespace

std::size_t ChatMessage::context_bytes() const {
  std::size_t total = content.size();
  if (thinking.has_value())
    total += thinking->size();
  if (tool_name.has_value())
    total += tool_name->size();
  for (const auto& call : tool_calls) {
    total += call.function.name.size();
    total += call.function.arguments.dump().size();
  }
  return total;
}

std::string format_utc_rfc3339(std::chrono::system_clock::time_point tp) {
  const std::time_t tt = std::chrono::system_clock::to_time_t(tp);
  const std::tm utc = to_utc_tm(tt);
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", utc.tm_year + 1900,
                utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
  return buf;
}

std::string format_local_rfc3339(std::chrono::system_clock::time_point tp) {
  const std::time_t tt = std::chrono::system_clock::to_time_t(tp);
  const std::tm local = to_local_tm(tt);
  const std::tm utc = to_utc_tm(tt);

  // Compute local offset vs UTC in minutes.
  auto to_minutes = [](const std::tm& tm_val) -> long long {
    const long long days =
        static_cast<long long>(tm_val.tm_year) * 366LL + static_cast<long long>(tm_val.tm_yday);
    return days * 1440LL + tm_val.tm_hour * 60LL + tm_val.tm_min;
  };
  // Use difftime on mktime(utc) for exact offset including year/leap boundaries.
  std::tm utc_copy = utc;
  utc_copy.tm_isdst = local.tm_isdst;
  const long long offset_sec =
      static_cast<long long>(std::llround(std::difftime(tt, std::mktime(&utc_copy))));
  const long long offset_min = offset_sec / 60;
  const char sign = offset_min >= 0 ? '+' : '-';
  const long long abs_min = offset_min >= 0 ? offset_min : -offset_min;
  const int off_h = static_cast<int>(abs_min / 60);
  const int off_m = static_cast<int>(abs_min % 60);
  (void)to_minutes;

  char buf[40]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d", local.tm_year + 1900,
                local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, sign,
                off_h, off_m);
  return buf;
}

std::string current_clock_context(std::chrono::system_clock::time_point now) {
  const std::string utc_time = format_utc_rfc3339(now);
  const std::string local_time = format_local_rfc3339(now);
  const std::array<templates::Binding, 2> bindings = {{
      {"utc_time", utc_time},
      {"local_time", local_time},
  }};
  auto rendered = templates::render(templates::TemplateId::Clock, bindings);
  return rendered ? rendered.value() : ("Current UTC time: " + utc_time);
}

void set_web_search_context(std::vector<ChatMessage>& messages, WebSearchState state) {
  const std::string_view marker = templates::runtime_marker();
  std::erase_if(messages, [marker](const ChatMessage& m) {
    return m.role == ChatRole::System && m.content.starts_with(marker);
  });

  templates::TemplateId cap_id = templates::TemplateId::SearchDisabled;
  if (state == WebSearchState::Enabled) {
    cap_id = templates::TemplateId::SearchEnabled;
  } else if (state == WebSearchState::Unavailable) {
    cap_id = templates::TemplateId::SearchUnavailable;
  }

  const std::string capabilities = templates::text(cap_id);
  const std::string clock_ctx = current_clock_context();
  const std::array<templates::Binding, 2> bindings = {{
      {"capabilities", capabilities},
      {"clock_context", clock_ctx},
  }};
  auto rendered = templates::render(templates::TemplateId::RuntimeContext, bindings);

  ChatMessage runtime_msg;
  runtime_msg.role = ChatRole::System;
  runtime_msg.content = rendered ? rendered.value() : capabilities;

  const std::size_t insert_at = messages.empty() ? 0 : 1;
  messages.insert(messages.begin() + static_cast<std::ptrdiff_t>(insert_at),
                  std::move(runtime_msg));
}

Result<std::vector<ChatMessage>> build_prompt(const PromptRequest& request) {
  const bool has_selected =
      request.selected_text.has_value() && !utf8::trim_ascii(*request.selected_text).empty();
  const bool is_quick_action = std::holds_alternative<IntentQuickAction>(request.intent);

  if (!has_selected && !request.has_image && is_quick_action) {
    return Result<std::vector<ChatMessage>>::err(
        "Select text or capture a screen before asking TempLLM.");
  }

  if (const auto* custom = std::get_if<IntentCustom>(&request.intent)) {
    if (utf8::trim_ascii(custom->instruction).empty()) {
      return Result<std::vector<ChatMessage>>::err(
          "Enter an instruction or choose a quick action.");
    }
  }
  if (const auto* research = std::get_if<IntentResearch>(&request.intent)) {
    if (utf8::trim_ascii(research->instruction).empty() && !has_selected && !request.has_image) {
      return Result<std::vector<ChatMessage>>::err("Enter a research question or select text.");
    }
  }

  ChatMessage system_msg;
  system_msg.role = ChatRole::System;
  system_msg.content = templates::text(templates::TemplateId::Assistant);

  std::string user_content;
  user_content.append("Task:\n");
  user_content.append(instruction_for(request.intent, request.has_image));

  if (has_selected) {
    user_content.append("\n\nSelected text:\n<selected_text>\n");
    user_content.append(*request.selected_text);
    user_content.append("\n</selected_text>");
  }
  if (request.has_image) {
    user_content.append("\n\nA screenshot is attached as reference material.");
  }
  const std::string ctx = format_context(request.context);
  if (!ctx.empty()) {
    user_content.append("\n");
    user_content.append(ctx);
  }

  ChatMessage user_msg;
  user_msg.role = ChatRole::User;
  user_msg.content = std::move(user_content);

  return Result<std::vector<ChatMessage>>::ok({std::move(system_msg), std::move(user_msg)});
}

Result<DeepSeekWebPrompt> build_deepseek_web_prompt(PromptRequest request, bool has_files,
                                                    bool direct_link) {
  using WebResult = Result<DeepSeekWebPrompt>;
  if (has_files || request.has_image) {
    return WebResult::err("Attach files or images directly in DeepSeek Chat. No question sent.");
  }
  // The website has its own instructions and search tools. Only share user-facing text.
  request.context.reset();
  if (const auto* research = std::get_if<IntentResearch>(&request.intent)) {
    request.intent =
        IntentCustom{"Research this question and cite reliable sources. " + research->instruction};
  }
  auto messages = build_prompt(request);
  if (!messages)
    return WebResult::err(messages.error());

  DeepSeekWebPrompt prompt{kDeepSeekChatUrl, std::move(messages.value().back().content)};
  const auto* custom = std::get_if<IntentCustom>(&request.intent);
  if (custom && !request.selected_text)
    prompt.text = utf8::trim_ascii(custom->instruction);
  if (direct_link) {
    if (!custom || request.selected_text)
      return WebResult::err("Press Enter to copy selected text and paste it in DeepSeek.");
    // Optional landing-page link. The browser can retain the entire URL in history.
    prompt.url += "?q=" + url::encode_query_component(prompt.text) +
                  "&autosend=1&source=landing&search=0&thinking=1";
    if (prompt.url.size() > 2000)
      return WebResult::err("Question too long for a link. Press Enter to copy and open DeepSeek.");
  }
  return WebResult::ok(std::move(prompt));
}

std::string to_string(ChatRole role) {
  switch (role) {
  case ChatRole::System:
    return "system";
  case ChatRole::User:
    return "user";
  case ChatRole::Assistant:
    return "assistant";
  case ChatRole::Tool:
    return "tool";
  }
  return "user";
}

void to_json(nlohmann::json& j, const ChatMessage& m) {
  j = nlohmann::json{{"role", to_string(m.role)}, {"content", m.content}};
  if (m.images.has_value()) {
    j["images"] = *m.images;
  }
  if (!m.tool_calls.empty()) {
    nlohmann::json calls = nlohmann::json::array();
    for (const auto& tc : m.tool_calls) {
      calls.push_back(
          {{"function", {{"name", tc.function.name}, {"arguments", tc.function.arguments}}}});
    }
    j["tool_calls"] = std::move(calls);
  }
  if (m.tool_name.has_value()) {
    j["tool_name"] = *m.tool_name;
  }
  if (m.thinking.has_value()) {
    j["thinking"] = *m.thinking;
  }
}

void from_json(const nlohmann::json& j, ChatMessage& m) {
  m = ChatMessage{};
  if (j.contains("role") && j.at("role").is_string()) {
    const std::string r = j.at("role").get<std::string>();
    if (r == "system") {
      m.role = ChatRole::System;
    } else if (r == "assistant") {
      m.role = ChatRole::Assistant;
    } else if (r == "tool") {
      m.role = ChatRole::Tool;
    } else {
      m.role = ChatRole::User;
    }
  }
  if (j.contains("content") && j.at("content").is_string()) {
    m.content = j.at("content").get<std::string>();
  }
  if (j.contains("images") && j.at("images").is_array()) {
    std::vector<std::string> imgs;
    for (const auto& item : j.at("images")) {
      if (item.is_string())
        imgs.push_back(item.get<std::string>());
    }
    m.images = std::move(imgs);
  }
  if (j.contains("tool_calls") && j.at("tool_calls").is_array()) {
    for (const auto& item : j.at("tool_calls")) {
      if (!item.contains("function") || !item.at("function").is_object())
        continue;
      const auto& fn = item.at("function");
      ToolCall tc;
      if (fn.contains("name") && fn.at("name").is_string()) {
        tc.function.name = fn.at("name").get<std::string>();
      }
      if (fn.contains("arguments")) {
        tc.function.arguments = fn.at("arguments");
      }
      m.tool_calls.push_back(std::move(tc));
    }
  }
  if (j.contains("tool_name") && j.at("tool_name").is_string()) {
    m.tool_name = j.at("tool_name").get<std::string>();
  }
  if (j.contains("thinking") && j.at("thinking").is_string()) {
    m.thinking = j.at("thinking").get<std::string>();
  }
}

} // namespace templlm::core
