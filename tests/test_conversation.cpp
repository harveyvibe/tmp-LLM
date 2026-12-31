#include "core/conversation.hpp"

#include <doctest/doctest.h>
#include <string>
#include <vector>

using namespace templlm::core;

namespace {

std::vector<ChatMessage> initial_prompt(std::string user_text) {
  return {
      ChatMessage{ChatRole::System, "System prompt", std::nullopt, {}, std::nullopt, std::nullopt},
      ChatMessage{
          ChatRole::User, std::move(user_text), std::nullopt, {}, std::nullopt, std::nullopt},
  };
}

} // namespace

TEST_CASE("Conversation reset, begin, ground_pending, and finish lifecycle") {
  Conversation conv;
  conv.reset(42);
  CHECK(conv.id() == 42u);
  CHECK(!conv.is_busy());
  CHECK(conv.messages().empty());
  CHECK(conv.sources().empty());

  const TurnIdentity t1{42, 1};
  auto started = conv.begin(t1, initial_prompt("Explain image"), std::nullopt, "base64-img");
  REQUIRE(started.is_ok());
  CHECK(conv.is_busy());
  REQUIRE(started.value().size() == 2u);
  REQUIRE(started.value()[1].images.has_value());
  CHECK((*started.value()[1].images)[0] == "base64-img");

  auto grounded_msgs = started.value();
  grounded_msgs.push_back(
      ChatMessage{ChatRole::User, "Evidence JSON", std::nullopt, {}, std::nullopt, std::nullopt});
  const std::vector<Source> sources = {
      {1, "Example", "https://example.com", "Excerpt", std::nullopt}};
  REQUIRE(conv.ground_pending(t1, grounded_msgs, sources).is_ok());

  CHECK(conv.finish(t1, "Here is the explanation."));
  CHECK(!conv.is_busy());
  REQUIRE(conv.messages().size() == 4u);
  CHECK(conv.messages().back().role == ChatRole::Assistant);
  CHECK(conv.messages().back().content == "Here is the explanation.");
  REQUIRE(conv.sources().size() == 1u);
  CHECK(conv.sources()[0].url == "https://example.com");
}

TEST_CASE("Failed or empty turns do not poison history and empty first reply allows retry") {
  Conversation conv;
  conv.reset(1);

  const TurnIdentity t1{1, 1};
  REQUIRE(conv.begin(t1, initial_prompt("First question"), std::nullopt).is_ok());
  const std::vector<Source> temp_sources = {
      {1, "Temp", "https://example.com/temp", "temp", std::nullopt}};
  REQUIRE(conv.ground_pending(t1, initial_prompt("Grounded first"), temp_sources).is_ok());

  // Empty/whitespace reply discards turn cleanly.
  CHECK(conv.finish(t1, "   \n"));
  CHECK(!conv.is_busy());
  CHECK(conv.messages().empty());
  CHECK(conv.sources().empty());

  // Follow-up before any successful initial reply is rejected.
  CHECK(conv.begin({1, 2}, std::nullopt, "Follow-up").is_err());

  // Retry initial turn succeeds.
  const TurnIdentity t3{1, 3};
  REQUIRE(conv.begin(t3, initial_prompt("Retried question"), std::nullopt).is_ok());
  CHECK(conv.finish(t3, "Initial answer"));
  REQUIRE(conv.messages().size() == 3u);

  // Follow-up failure (nullopt) does not append to history and can be retried.
  const TurnIdentity t4{1, 4};
  REQUIRE(conv.begin(t4, std::nullopt, "Follow-up 1").is_ok());
  CHECK(conv.finish(t4, std::nullopt));
  CHECK(conv.messages().size() == 3u);

  const TurnIdentity t5{1, 5};
  REQUIRE(conv.begin(t5, std::nullopt, "Follow-up 1 retry").is_ok());
  CHECK(conv.finish(t5, "Follow-up answer"));
  REQUIRE(conv.messages().size() == 5u);
  CHECK(conv.messages()[3].content == "Follow-up 1 retry");
}

TEST_CASE("Conversation rejects parallel turns and stale turn identities") {
  Conversation conv;
  conv.reset(10);

  CHECK(conv.begin({9, 1}, initial_prompt("Wrong conv"), std::nullopt).is_err());

  const TurnIdentity active{10, 1};
  REQUIRE(conv.begin(active, initial_prompt("Active"), std::nullopt).is_ok());

  // Parallel turn rejected.
  CHECK(conv.begin({10, 2}, std::nullopt, "Parallel").is_err());

  // Stale ground_pending and finish rejected without disturbing active turn.
  CHECK(conv.ground_pending({10, 99}, initial_prompt("Stale"), {}).is_err());
  CHECK(conv.ground_pending({9, 1}, initial_prompt("Stale conv"), {}).is_err());
  CHECK(!conv.finish({10, 99}, "Wrong turn"));
  CHECK(!conv.finish({9, 1}, "Wrong conv"));
  CHECK(conv.is_busy());

  CHECK(conv.finish(active, "Completed"));
  CHECK(!conv.is_busy());
  // Calling finish again with same ID returns false.
  CHECK(!conv.finish(active, "Duplicate finish"));
}

TEST_CASE("Conversation enforces 24-turn limit") {
  Conversation conv;
  conv.reset(7);

  REQUIRE(conv.begin({7, 1}, initial_prompt("Start"), std::nullopt).is_ok());
  REQUIRE(conv.finish({7, 1}, "Reply 1"));

  for (std::size_t turn = 2; turn <= kMaxConversationTurns; ++turn) {
    const TurnIdentity id{7, static_cast<std::uint64_t>(turn)};
    REQUIRE(conv.begin(id, std::nullopt, "Q" + std::to_string(turn)).is_ok());
    REQUIRE(conv.finish(id, "A" + std::to_string(turn)));
  }

  CHECK(conv.begin({7, kMaxConversationTurns + 1}, std::nullopt, "One too many").is_err());
}

TEST_CASE("Conversation enforces 24KB context budget and preserves original reference and image") {
  Conversation conv;
  conv.reset(8);

  const std::string ref_text = "Original reference payload";
  const std::string ref_img = "base64-screenshot-data";
  REQUIRE(conv.begin({8, 1}, initial_prompt(ref_text), std::nullopt, ref_img).is_ok());
  REQUIRE(conv.finish({8, 1}, "Initial reply"));

  // Fill close to budget.
  const std::string large_chunk(kMaxConversationContextBytes / 2, 'x');
  REQUIRE(conv.begin({8, 2}, std::nullopt, large_chunk).is_ok());
  REQUIRE(conv.finish({8, 2}, "ok"));

  // Overflowing follow-up is rejected while original reference and image remain intact.
  const std::string overflow(kMaxConversationContextBytes / 2 + 100, 'y');
  CHECK(conv.begin({8, 3}, std::nullopt, overflow).is_err());
  CHECK(!conv.is_busy());
  REQUIRE(conv.messages().size() >= 2u);
  CHECK(conv.messages()[1].content == ref_text);
  REQUIRE(conv.messages()[1].images.has_value());
  CHECK((*conv.messages()[1].images)[0] == ref_img);

  // Oversized initial prompt is also rejected.
  Conversation big;
  big.reset(9);
  CHECK(big.begin({9, 1}, initial_prompt(std::string(kMaxConversationContextBytes + 1, 'z')),
                  std::nullopt)
            .is_err());
}

TEST_CASE("Concurrent chats with the same local turn IDs keep separate follow-up context") {
  Conversation a, b;
  a.reset(1);
  b.reset(1);
  const TurnIdentity start{1, 1};
  REQUIRE(a.begin(start, initial_prompt("private A"), std::nullopt, "image A").is_ok());
  REQUIRE(b.begin(start, initial_prompt("private B"), std::nullopt).is_ok());
  REQUIRE(b.finish(start, "reply B"));
  CHECK(a.is_busy());
  REQUIRE(a.finish(start, "reply A"));
  auto follow = b.begin({1, 2}, std::nullopt, "continue");
  REQUIRE(follow.is_ok());
  REQUIRE(follow.value().size() == 4u);
  CHECK(follow.value()[1].content == "private B");
  CHECK_FALSE(follow.value()[1].images.has_value());
  CHECK(follow.value()[2].content == "reply B");
  CHECK(a.messages().back().content == "reply A");
}
