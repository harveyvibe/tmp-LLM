#pragma once

// Agent Client Protocol (JSON-RPC over stdio) messages for the Antigravity CLI. Pure data: the
// process and pipes live in win32/antigravity_provider.

#include "core/attachments.hpp"
#include "core/prompt.hpp"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace templlm::core::acp {

inline constexpr std::string_view kAgentName = "templlm";
inline constexpr std::size_t kMaxInlineAttachmentBytes = 60000;

// Workspace agent definition. The tool list is what keeps the CLI agent away from files and the
// shell, so selected or captured text cannot drive it there.
[[nodiscard]] std::string agent_definition(bool web_search);

[[nodiscard]] bool tool_allowed(std::string_view name, bool web_search);

// Flattens a conversation into the content blocks of one session/prompt call.
[[nodiscard]] nlohmann::json prompt_blocks(const std::vector<ChatMessage>& messages);

// Builds prompt blocks for a turn: when reuse_session is true, sends only the latest user message
// so prior system instructions and turns stay in the existing ACP session without re-sending them.
[[nodiscard]] nlohmann::json prompt_blocks_for_turn(const std::vector<ChatMessage>& messages,
                                                    bool reuse_session);

// Attached file contents as reference text, cut off at the byte budget.
[[nodiscard]] std::string inline_attachments(const Attachments& attachments,
                                             std::size_t budget = kMaxInlineAttachmentBytes);

[[nodiscard]] std::string request_line(std::uint64_t id, std::string_view method,
                                       const nlohmann::json& params);
[[nodiscard]] std::string notification_line(std::string_view method, const nlohmann::json& params);

enum class MessageKind { Response, Text, ToolCall, ServerRequest, Other };

struct Message {
  MessageKind kind = MessageKind::Other;
  nlohmann::json id;      // Response and ServerRequest
  nlohmann::json result;  // Response
  std::string error;      // Response
  std::string session_id; // Text and ToolCall
  std::string text;       // Text chunk, tool name, or request method
};

[[nodiscard]] Message parse_line(std::string_view line);

// Refuses whatever the agent asks of the client.
[[nodiscard]] std::string refusal_line(const Message& request);

} // namespace templlm::core::acp
