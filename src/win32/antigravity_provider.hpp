#pragma once

#include "core/acp.hpp"
#include "core/provider.hpp"

#include "win32/win_utils.hpp"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace templlm::win32 {

struct AntigravityAccount {
  std::filesystem::path gemini_dir; // empty: the CLI's own signed-in account
};

struct AntigravityOptions {
  std::filesystem::path executable;
  std::vector<AntigravityAccount> accounts;
  std::filesystem::path workspace;
  bool web_search = false;
  bool private_workspace = false;
};

// Finds agy.exe and the accounts signed in on this machine. TEMPLLM_AGY overrides the executable;
// a non-empty account_dir restricts the choice to that account.
[[nodiscard]] AntigravityOptions discover_antigravity(const std::string& account_dir,
                                                      bool web_search);

// Chat through `agy acp`. The process stays alive between turns; a single ACP session is reused
// across turns of the same conversation to avoid re-sending system prompts and history.
class AntigravityProvider final : public core::LlmProvider {
public:
  explicit AntigravityProvider(AntigravityOptions options);
  ~AntigravityProvider() override;

  AntigravityProvider(const AntigravityProvider&) = delete;
  AntigravityProvider& operator=(const AntigravityProvider&) = delete;

  // Ends the active incognito ACP session so the next turn starts a fresh conversation.
  void reset_session();
  [[nodiscard]] std::vector<std::filesystem::path> image_roots();

  [[nodiscard]] core::Result<std::vector<core::ModelInfo>, core::ProviderError>
  list_models() override;
  [[nodiscard]] core::Result<std::optional<bool>, core::ProviderError>
  supports_tools(const std::string& model, const core::CancellationToken& cancellation) override;
  [[nodiscard]] core::Result<bool, core::ProviderError>
  supports_vision(const std::string& model, const core::CancellationToken& cancellation) override;
  // Starts the CLI if it is not running, so the next turn does not pay for startup.
  [[nodiscard]] core::Result<void, core::ProviderError>
  prepare_model(const std::string& model, const core::CancellationToken& cancellation,
                const std::function<void(bool)>& on_loading) override;
  [[nodiscard]] core::Result<core::ChatMessage, core::ProviderError>
  stream_chat(const core::GenerationRequest& request, const core::CancellationToken& cancellation,
              const core::GenerationCallback& on_event,
              const std::vector<nlohmann::json>& tools) override;
  [[nodiscard]] core::Result<void, core::ProviderError>
  stream_ocr(const std::string& model, const std::string& image_base64,
             const core::OcrGenerationOptions& options, const core::CancellationToken& cancellation,
             const core::GenerationCallback& on_event) override;

private:
  using Status = core::Result<void, core::ProviderError>;

  Status ensure_started(const core::CancellationToken& cancellation);
  Status start_process();
  void stop_process();
  Status write_line(const std::string& line);
  core::Result<std::string, core::ProviderError>
  read_line(const core::CancellationToken& cancellation,
            std::chrono::steady_clock::time_point deadline);
  // Sends a request and reads until its response, handing over other messages on the way.
  core::Result<nlohmann::json, core::ProviderError>
  call(std::string_view method, const nlohmann::json& params,
       const core::CancellationToken& cancellation,
       const std::function<Status(const core::acp::Message&)>& on_other = {});
  core::Result<std::string, core::ProviderError>
  run_turn(const core::GenerationRequest& request, const core::CancellationToken& cancellation,
           const core::GenerationCallback& on_event, bool& emitted, bool& blocked);
  bool lock(std::unique_lock<std::timed_mutex>& guard, const core::CancellationToken& cancellation);

  AntigravityOptions options_;
  bool owns_workspace_ = false;
  std::timed_mutex mutex_;
  std::size_t account_ = 0;
  std::uint64_t next_id_ = 1;
  bool initialized_ = false;
  std::string active_session_id_;
  std::string active_session_model_;
  std::size_t active_session_turns_ = 0;
  std::string buffer_;
  HANDLE process_ = nullptr;
  HANDLE job_ = nullptr;
  HANDLE input_ = nullptr;
  HANDLE output_ = nullptr;
};

} // namespace templlm::win32
