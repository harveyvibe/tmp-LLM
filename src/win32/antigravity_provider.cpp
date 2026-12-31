#include "win32/antigravity_provider.hpp"

#include <algorithm>
#include <atomic>
#include <fstream>

namespace templlm::win32 {
namespace {

using core::ProviderError;
namespace acp = core::acp;
namespace fs = std::filesystem;

constexpr auto kIdleTimeout = std::chrono::seconds(120);

ProviderError failed(std::string message) {
  return ProviderError::request_failed(std::move(message));
}

void close_handle(HANDLE& handle) {
  if (handle) {
    CloseHandle(handle);
    handle = nullptr;
  }
}

std::wstring quoted(const fs::path& path) {
  return L"\"" + path.wstring() + L"\"";
}

fs::path env_path(std::string_view name) {
  return fs::path(utf8_to_wide(get_env_utf8(name)));
}

fs::path token_file(const fs::path& gemini_dir) {
  return gemini_dir / L"antigravity-acp" / L"antigravity-oauth-token";
}

std::size_t non_system_message_count(const std::vector<core::ChatMessage>& messages) {
  std::size_t count = 0;
  for (const auto& m : messages) {
    if (m.role != core::ChatRole::System)
      ++count;
  }
  return count;
}

} // namespace

AntigravityOptions discover_antigravity(const std::string& account_dir, bool web_search) {
  AntigravityOptions out;
  out.web_search = web_search;
  // Each provider runs its own CLI. Its agent definition and log must be private to that chat.
  static std::atomic<unsigned long long> serial{0};
  out.workspace = app_config_dir() / L"agy-workspace" /
                  (std::to_wstring(GetCurrentProcessId()) + L"-" +
                   std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++serial));
  out.private_workspace = true;

  std::error_code ec;
  out.executable = env_path("TEMPLLM_AGY");
  if (out.executable.empty()) {
    const fs::path installed = env_path("LOCALAPPDATA") / L"agy" / L"bin" / L"agy.exe";
    out.executable = fs::exists(installed, ec) ? installed : fs::path(L"agy.exe");
  }

  if (!account_dir.empty()) {
    out.accounts.push_back({fs::path(utf8_to_wide(account_dir))});
    return out;
  }

  // Accounts signed in through T3 Code, most recently used first, then the CLI's own login.
  std::vector<std::pair<fs::file_time_type, fs::path>> found;
  const fs::path root =
      env_path("USERPROFILE") / L".t3" / L"userdata" / L"providers" / L"antigravity";
  for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code token_ec;
    const auto time = fs::last_write_time(token_file(it->path()), token_ec);
    if (!token_ec)
      found.emplace_back(time, it->path());
  }
  std::sort(found.begin(), found.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  for (auto& entry : found)
    out.accounts.push_back({std::move(entry.second)});
  out.accounts.push_back({});
  return out;
}

AntigravityProvider::AntigravityProvider(AntigravityOptions options)
    : options_(std::move(options)) {
  if (options_.accounts.empty())
    options_.accounts.push_back({});
}

AntigravityProvider::~AntigravityProvider() {
  stop_process();
  if (owns_workspace_) {
    // Leave generated images and any other files in place. Only remove empty directories.
    std::error_code ec;
    const auto agents = options_.workspace / L".agents" / L"agents";
    fs::remove(agents / (utf8_to_wide(acp::kAgentName) + L".md"), ec);
    fs::remove(options_.workspace / L"acp.log", ec);
    fs::remove(agents, ec);
    fs::remove(agents.parent_path(), ec);
    fs::remove(options_.workspace, ec);
  }
}

std::vector<fs::path> AntigravityProvider::image_roots() {
  std::lock_guard guard(mutex_);
  std::vector<fs::path> roots{options_.workspace};
  if (account_ < options_.accounts.size()) {
    const auto& dir = options_.accounts[account_].gemini_dir;
    if (dir.empty())
      roots.push_back(env_path("USERPROFILE") / L".gemini" / L"antigravity" / L"brain");
    else
      roots.push_back(dir / L"antigravity-acp" / L"brain");
  }
  return roots;
}

void AntigravityProvider::reset_session() {
  std::unique_lock guard(mutex_);
  active_session_id_.clear();
  active_session_model_.clear();
  active_session_turns_ = 0;
}

bool AntigravityProvider::lock(std::unique_lock<std::timed_mutex>& guard,
                               const core::CancellationToken& cancellation) {
  while (!guard.try_lock_for(std::chrono::milliseconds(20))) {
    if (cancellation.is_cancelled())
      return false;
  }
  return true;
}

AntigravityProvider::Status AntigravityProvider::start_process() {
  std::error_code ec;
  if (options_.private_workspace && !owns_workspace_) {
    fs::create_directories(options_.workspace.parent_path(), ec);
    if (!fs::create_directory(options_.workspace, ec))
      return Status::err(failed("Could not create a private Antigravity workspace."));
    owns_workspace_ = true;
  }
  const fs::path agent_dir = options_.workspace / L".agents" / L"agents";
  fs::create_directories(agent_dir, ec);
  {
    const fs::path agent_file = agent_dir / (utf8_to_wide(acp::kAgentName) + L".md");
    std::ofstream agent(agent_file, std::ios::binary | std::ios::trunc);
    agent << acp::agent_definition(options_.web_search);
    if (!agent)
      return Status::err(failed("Could not write the Antigravity agent definition."));
  }

  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  HANDLE child_in = nullptr;
  HANDLE child_out = nullptr;
  if (!CreatePipe(&child_in, &input_, &inherit, 1 << 20) ||
      !CreatePipe(&output_, &child_out, &inherit, 1 << 20)) {
    close_handle(child_in);
    stop_process();
    return Status::err(failed("Could not create pipes for Antigravity."));
  }
  SetHandleInformation(input_, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(output_, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul =
      CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);

  std::wstring command = quoted(options_.executable) + L" acp --agent " +
                         utf8_to_wide(acp::kAgentName) +
                         L" --include-default-customizations=false --log-file " +
                         quoted(options_.workspace / L"acp.log");
  const fs::path& dir = options_.accounts[account_].gemini_dir;
  if (!dir.empty()) {
    command += L" --gemini-dir " + quoted(dir) + L" --app-data-dir antigravity-acp";
  }

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = child_in;
  startup.hStdOutput = child_out;
  startup.hStdError = nul;
  PROCESS_INFORMATION info{};
  const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                      options_.workspace.c_str(), &startup, &info);
  close_handle(child_in);
  close_handle(child_out);
  if (nul != INVALID_HANDLE_VALUE)
    CloseHandle(nul);
  if (!created) {
    stop_process();
    return Status::err(failed("Antigravity CLI (agy) was not found. Install it, or switch the "
                              "backend to Ollama in Settings."));
  }

  // The job takes the CLI's helper processes down with it, including when TempLLM exits.
  job_ = CreateJobObjectW(nullptr, nullptr);
  if (job_) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    AssignProcessToJobObject(job_, info.hProcess);
  }
  ResumeThread(info.hThread);
  CloseHandle(info.hThread);
  process_ = info.hProcess;
  return Status::ok();
}

void AntigravityProvider::stop_process() {
  close_handle(input_);
  if (process_)
    TerminateProcess(process_, 0);
  close_handle(job_);
  close_handle(process_);
  close_handle(output_);
  buffer_.clear();
  initialized_ = false;
  active_session_id_.clear();
  active_session_model_.clear();
  active_session_turns_ = 0;
}

AntigravityProvider::Status AntigravityProvider::write_line(const std::string& line) {
  std::size_t sent = 0;
  while (sent < line.size()) {
    DWORD written = 0;
    if (!input_ || !WriteFile(input_, line.data() + sent, static_cast<DWORD>(line.size() - sent),
                              &written, nullptr)) {
      return Status::err(failed("Antigravity stopped unexpectedly."));
    }
    sent += written;
  }
  return Status::ok();
}

core::Result<std::string, ProviderError>
AntigravityProvider::read_line(const core::CancellationToken& cancellation,
                               std::chrono::steady_clock::time_point deadline) {
  using Line = core::Result<std::string, ProviderError>;
  while (true) {
    const std::size_t end = buffer_.find('\n');
    if (end != std::string::npos) {
      std::string line = buffer_.substr(0, end);
      buffer_.erase(0, end + 1);
      return Line::ok(std::move(line));
    }
    if (cancellation.is_cancelled())
      return Line::err(ProviderError::cancelled());

    DWORD available = 0;
    if (!output_ || !PeekNamedPipe(output_, nullptr, 0, nullptr, &available, nullptr))
      return Line::err(failed("Antigravity stopped unexpectedly."));
    if (available == 0) {
      if (std::chrono::steady_clock::now() > deadline)
        return Line::err(failed("Antigravity did not answer in time."));
      Sleep(10);
      continue;
    }
    char chunk[8192];
    DWORD read = 0;
    if (!ReadFile(output_, chunk, std::min<DWORD>(available, sizeof(chunk)), &read, nullptr))
      return Line::err(failed("Antigravity stopped unexpectedly."));
    buffer_.append(chunk, read);
  }
}

core::Result<nlohmann::json, ProviderError>
AntigravityProvider::call(std::string_view method, const nlohmann::json& params,
                          const core::CancellationToken& cancellation,
                          const std::function<Status(const acp::Message&)>& on_other) {
  using Reply = core::Result<nlohmann::json, ProviderError>;
  const std::uint64_t id = next_id_++;
  if (auto sent = write_line(acp::request_line(id, method, params)); !sent)
    return Reply::err(sent.error());

  auto deadline = std::chrono::steady_clock::now() + kIdleTimeout;
  while (true) {
    auto line = read_line(cancellation, deadline);
    if (!line)
      return Reply::err(line.error());
    deadline = std::chrono::steady_clock::now() + kIdleTimeout;

    auto message = acp::parse_line(line.value());
    if (message.kind == acp::MessageKind::Response) {
      if (message.id != nlohmann::json(id))
        continue; // answer to a cancelled request
      if (!message.error.empty())
        return Reply::err(failed("Antigravity: " + message.error));
      return Reply::ok(std::move(message.result));
    }
    if (message.kind == acp::MessageKind::ServerRequest) {
      if (auto sent = write_line(acp::refusal_line(message)); !sent)
        return Reply::err(sent.error());
      continue;
    }
    if (on_other) {
      if (auto handled = on_other(message); !handled)
        return Reply::err(handled.error());
    }
  }
}

AntigravityProvider::Status
AntigravityProvider::ensure_started(const core::CancellationToken& cancellation) {
  if (process_ && WaitForSingleObject(process_, 0) != WAIT_TIMEOUT)
    stop_process();
  if (!process_) {
    if (auto started = start_process(); !started)
      return started;
  }
  if (!initialized_) {
    auto reply = call("initialize",
                      {{"protocolVersion", 1}, {"clientCapabilities", nlohmann::json::object()}},
                      cancellation);
    if (!reply)
      return Status::err(reply.error());
    initialized_ = true;
  }
  return Status::ok();
}

core::Result<std::string, ProviderError> AntigravityProvider::run_turn(
    const core::GenerationRequest& request, const core::CancellationToken& cancellation,
    const core::GenerationCallback& on_event, bool& emitted, bool& blocked) {
  using Text = core::Result<std::string, ProviderError>;
  if (auto ready = ensure_started(cancellation); !ready)
    return Text::err(ready.error());

  const std::size_t non_sys = non_system_message_count(request.messages);
  const bool is_followup = non_sys > 1;
  bool reusing_session = is_followup && !active_session_id_.empty() &&
                         active_session_model_ == request.model && active_session_turns_ > 0;

  if (!reusing_session) {
    active_session_id_.clear();
    active_session_model_.clear();
    active_session_turns_ = 0;

    auto session = call("session/new",
                        {{"cwd", wide_to_utf8(options_.workspace.wstring())},
                         {"mcpServers", nlohmann::json::array()}},
                        cancellation);
    if (!session)
      return Text::err(session.error());
    if (!session.value().contains("sessionId") || !session.value().at("sessionId").is_string())
      return Text::err(failed("Antigravity did not open a session."));
    active_session_id_ = session.value().at("sessionId").get<std::string>();

    auto selected =
        call("session/set_model", {{"sessionId", active_session_id_}, {"modelId", request.model}},
             cancellation);
    if (!selected) {
      active_session_id_.clear();
      return Text::err(selected.error());
    }
    active_session_model_ = request.model;
  }

  const std::string session_id = active_session_id_;
  std::string answer;
  auto on_update = [&](const acp::Message& m) -> Status {
    if (m.session_id != session_id)
      return Status::ok();
    if (m.kind == acp::MessageKind::ToolCall && m.text == "generate_image") {
      if (on_event)
        on_event({core::GenerationEventKind::GeneratingImage, {}});
      return Status::ok();
    }
    if (m.kind == acp::MessageKind::ToolCall && !acp::tool_allowed(m.text, options_.web_search)) {
      blocked = true;
      return Status::err(
          failed("Stopped: the model tried to use a blocked tool (" + m.text + ")."));
    }
    if (m.kind == acp::MessageKind::Text && !m.text.empty()) {
      emitted = true;
      answer.append(m.text);
      if (on_event)
        on_event({core::GenerationEventKind::Delta, m.text});
    }
    return Status::ok();
  };

  auto done = call("session/prompt",
                   {{"sessionId", session_id},
                    {"prompt", acp::prompt_blocks_for_turn(request.messages, reusing_session)}},
                   cancellation, on_update);
  if (!done) {
    if (done.error().kind == ProviderError::Kind::Cancelled) {
      (void)write_line(acp::notification_line("session/cancel", {{"sessionId", session_id}}));
    }
    active_session_id_.clear();
    active_session_model_.clear();
    active_session_turns_ = 0;
    if (reusing_session && !emitted && !blocked &&
        done.error().kind != ProviderError::Kind::Cancelled) {
      return run_turn(request, cancellation, on_event, emitted, blocked);
    }
    return Text::err(done.error());
  }
  if (answer.empty()) {
    active_session_id_.clear();
    active_session_model_.clear();
    active_session_turns_ = 0;
    return Text::err(failed("Antigravity returned an empty reply."));
  }
  ++active_session_turns_;
  return Text::ok(std::move(answer));
}

core::Result<core::ChatMessage, ProviderError> AntigravityProvider::stream_chat(
    const core::GenerationRequest& request, const core::CancellationToken& cancellation,
    const core::GenerationCallback& on_event, const std::vector<nlohmann::json>&) {
  using Reply = core::Result<core::ChatMessage, ProviderError>;
  std::unique_lock guard(mutex_, std::defer_lock);
  if (!lock(guard, cancellation))
    return Reply::err(ProviderError::cancelled());

  ProviderError last = failed("No Antigravity account is available.");
  for (std::size_t attempt = 0; attempt < options_.accounts.size(); ++attempt) {
    bool emitted = false;
    bool blocked = false;
    auto text = run_turn(request, cancellation, on_event, emitted, blocked);
    if (text) {
      core::ChatMessage reply;
      reply.role = core::ChatRole::Assistant;
      reply.content = std::move(text.value());
      return Reply::ok(std::move(reply));
    }
    last = text.error();
    if (last.kind == ProviderError::Kind::Cancelled)
      break;
    stop_process();
    if (emitted || blocked)
      break;
    // Signed out or out of quota: try the next account.
    account_ = (account_ + 1) % options_.accounts.size();
  }
  return Reply::err(std::move(last));
}

core::Result<void, ProviderError>
AntigravityProvider::prepare_model(const std::string&, const core::CancellationToken& cancellation,
                                   const std::function<void(bool)>& on_loading) {
  std::unique_lock guard(mutex_, std::defer_lock);
  if (!lock(guard, cancellation))
    return Status::err(ProviderError::cancelled());
  if (process_ && initialized_)
    return Status::ok();
  if (on_loading)
    on_loading(true);
  auto ready = ensure_started(cancellation);
  if (!ready)
    stop_process();
  if (on_loading)
    on_loading(false);
  // A failed start is reported by the turn itself, which also tries the other accounts.
  if (!ready && ready.error().kind == ProviderError::Kind::Cancelled)
    return ready;
  return Status::ok();
}

core::Result<std::vector<core::ModelInfo>, ProviderError> AntigravityProvider::list_models() {
  std::vector<core::ModelInfo> models;
  for (const char* family : {"gemini-helium", "gemini-4-hydrogen"}) {
    for (const char* effort : {"low", "medium", "high", "xhigh"}) {
      models.push_back({std::string(family) + "-" + effort});
    }
  }
  return core::Result<std::vector<core::ModelInfo>, ProviderError>::ok(std::move(models));
}

core::Result<std::optional<bool>, ProviderError>
AntigravityProvider::supports_tools(const std::string&, const core::CancellationToken&) {
  // The CLI runs its own tools; it cannot call TempLLM's.
  return core::Result<std::optional<bool>, ProviderError>::ok(false);
}

core::Result<bool, ProviderError>
AntigravityProvider::supports_vision(const std::string&, const core::CancellationToken&) {
  return core::Result<bool, ProviderError>::ok(true);
}

core::Result<void, ProviderError> AntigravityProvider::stream_ocr(const std::string&,
                                                                  const std::string&,
                                                                  const core::OcrGenerationOptions&,
                                                                  const core::CancellationToken&,
                                                                  const core::GenerationCallback&) {
  return Status::err(failed("Ollama OCR needs the Ollama backend."));
}

} // namespace templlm::win32
