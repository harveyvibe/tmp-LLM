#pragma once

#include "core/result.hpp"

#include <chrono>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace templlm::core {

enum class QuickAction { Explain, Summarize, Refine };

struct IntentQuickAction {
  QuickAction action = QuickAction::Explain;
  bool operator==(const IntentQuickAction& other) const = default;
};

struct IntentCustom {
  std::string instruction;
  bool operator==(const IntentCustom& other) const = default;
};

struct IntentResearch {
  std::string instruction;
  bool operator==(const IntentResearch& other) const = default;
};

using PromptIntent = std::variant<IntentQuickAction, IntentCustom, IntentResearch>;

struct PromptContext {
  std::optional<std::string> application_name;
  std::optional<std::string> window_title;
};

struct PromptRequest {
  std::optional<std::string> selected_text;
  bool has_image = false;
  PromptIntent intent = IntentQuickAction{QuickAction::Explain};
  std::optional<PromptContext> context;
};

enum class ChatRole { System, User, Assistant, Tool };

struct ToolFunction {
  std::string name;
  nlohmann::json arguments = nlohmann::json::object();
  bool operator==(const ToolFunction& other) const = default;
};

struct ToolCall {
  ToolFunction function;
  bool operator==(const ToolCall& other) const = default;
};

struct ChatMessage {
  ChatRole role = ChatRole::User;
  std::string content;
  std::optional<std::vector<std::string>> images;
  std::vector<ToolCall> tool_calls;
  std::optional<std::string> tool_name;
  std::optional<std::string> thinking;

  [[nodiscard]] std::size_t context_bytes() const;
  bool operator==(const ChatMessage& other) const = default;
};

enum class WebSearchState { Disabled, Enabled, Unavailable };

[[nodiscard]] std::string format_utc_rfc3339(std::chrono::system_clock::time_point tp);
[[nodiscard]] std::string format_local_rfc3339(std::chrono::system_clock::time_point tp);
[[nodiscard]] std::string
current_clock_context(std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

// Refreshes the runtime system message at index 1 so settings/model switches update active chats.
void set_web_search_context(std::vector<ChatMessage>& messages, WebSearchState state);

[[nodiscard]] Result<std::vector<ChatMessage>> build_prompt(const PromptRequest& request);

inline constexpr char kDeepSeekChatUrl[] = "https://chat.deepseek.com/";

struct DeepSeekWebPrompt {
  std::string url;
  std::string text;
};

[[nodiscard]] Result<DeepSeekWebPrompt> build_deepseek_web_prompt(PromptRequest request,
                                                                  bool has_files, bool direct_link);

[[nodiscard]] std::string to_string(ChatRole role);
void to_json(nlohmann::json& j, const ChatMessage& m);
void from_json(const nlohmann::json& j, ChatMessage& m);

} // namespace templlm::core
