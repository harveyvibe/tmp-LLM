#include "core/acp.hpp"

#include <span>
#include <string>

#include "doctest/doctest.h"

using namespace templlm::core;

TEST_CASE("ACP handles image tool announcements, direct images and tool results") {
  const auto tool = acp::parse_line(
      R"({"method":"session/update","params":{"update":{"sessionUpdate":"tool_call","title":"generate_image"}}})");
  CHECK(tool.kind == acp::MessageKind::ToolCall);
  CHECK(tool.text == "generate_image");
  const auto direct = acp::parse_line(
      R"({"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"image","mimeType":"image/png","data":"AAAA"}}}})");
  CHECK(direct.kind == acp::MessageKind::Text);
  CHECK(direct.text == "\n![Image](data:image/png;base64,AAAA)\n");
  const auto result = acp::parse_line(
      R"({"method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","content":[{"type":"content","content":{"type":"image","mimeType":"image/png","data":"AAAA"}}]}}})");
  CHECK(result.text == direct.text);
}

TEST_CASE("acp agent definition grants no file or shell tools") {
  CHECK(acp::agent_definition(false).find("tools: [generate_image]") != std::string::npos);
  CHECK(acp::agent_definition(true).find("tools: [search_web, generate_image]") !=
        std::string::npos);
  CHECK(acp::tool_allowed("search_web", true));
  CHECK_FALSE(acp::tool_allowed("search_web", false));
  CHECK_FALSE(acp::tool_allowed("read_file", true));
  CHECK_FALSE(acp::tool_allowed("run_command", true));
  CHECK_FALSE(acp::tool_allowed("", true));
}

TEST_CASE("acp prompt_blocks_for_turn sends only latest user message when reusing session") {
  ChatMessage system;
  system.role = ChatRole::System;
  system.content = "Chat system prompt.";
  ChatMessage first;
  first.content = "first question";
  ChatMessage reply;
  reply.role = ChatRole::Assistant;
  reply.content = "first answer";
  ChatMessage next;
  next.content = "follow up";

  const auto reused = acp::prompt_blocks_for_turn({system, first, reply, next}, true);
  REQUIRE(reused.size() == 1u);
  CHECK(reused[0]["text"] == "follow up");
}

TEST_CASE("acp prompt blocks keep instructions, history and images") {
  ChatMessage system;
  system.role = ChatRole::System;
  system.content = "Be brief.";
  ChatMessage first;
  first.content = "hello";
  first.images = std::vector<std::string>{"QUJD"};
  ChatMessage reply;
  reply.role = ChatRole::Assistant;
  reply.content = "hi";
  ChatMessage next;
  next.content = "and now?";

  const auto blocks = acp::prompt_blocks({system, first, reply, next});
  REQUIRE(blocks.size() == 2);
  const std::string text = blocks[0]["text"];
  CHECK(text.find("Be brief.") == 0);
  CHECK(text.find("User: hello") != std::string::npos);
  CHECK(text.find("Assistant: hi") != std::string::npos);
  CHECK(text.rfind("and now?") == text.size() - 8);
  CHECK(blocks[1]["type"] == "image");
  CHECK(blocks[1]["data"] == "QUJD");
}

TEST_CASE("acp parses responses, chunks, tool calls and requests") {
  auto ok = acp::parse_line(R"({"jsonrpc":"2.0","id":3,"result":{"sessionId":"s"}})");
  CHECK(ok.kind == acp::MessageKind::Response);
  CHECK(ok.result["sessionId"] == "s");
  auto bad = acp::parse_line(R"({"id":4,"error":{"code":-1,"message":"quota"}})");
  CHECK(bad.error == "quota");
  auto chunk = acp::parse_line(
      R"({"method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Xin"}}}})");
  CHECK(chunk.kind == acp::MessageKind::Text);
  CHECK(chunk.session_id == "s");
  CHECK(chunk.text == "Xin");
  auto tool = acp::parse_line(
      R"({"method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call","name":"read_file"}}})");
  CHECK(tool.kind == acp::MessageKind::ToolCall);
  CHECK(tool.text == "read_file");
  auto ask = acp::parse_line(R"({"id":"1","method":"session/request_permission","params":{}})");
  CHECK(ask.kind == acp::MessageKind::ServerRequest);
  CHECK(acp::refusal_line(ask).find("cancelled") != std::string::npos);
  CHECK(acp::parse_line("not json").kind == acp::MessageKind::Other);
}

TEST_CASE("acp inlines attachments within a budget") {
  Attachments files;
  std::string body;
  for (int i = 0; i < 300; ++i)
    body += "line " + std::to_string(i) + "\n";
  const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(body.data()),
                                            body.size());
  REQUIRE(files.add("notes.txt", bytes).is_ok());

  const std::string all = acp::inline_attachments(files);
  CHECK(all.find("notes.txt") != std::string::npos);
  CHECK(all.find("line 299") != std::string::npos);
  CHECK(acp::inline_attachments(files, 200).find("[Attachment truncated]") != std::string::npos);
}
