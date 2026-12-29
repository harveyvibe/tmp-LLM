#pragma once

#include "core/result.hpp"

#include <optional>
#include <string>

namespace templlm::win32 {

// Reads the optional You.com API key from Windows Credential Manager ("TempLLM/You.com").
[[nodiscard]] core::Result<std::optional<std::string>> read_search_api_key();

// Writes (or deletes when nullopt/empty) the You.com API key in Windows Credential Manager.
// Never stores the key in settings.json or logs; zeroes temporary key memory after CredWriteW.
[[nodiscard]] core::Result<void> write_search_api_key(const std::optional<std::string>& raw_key);

// Reads/writes optional OpenAI-compatible chat API key from Windows Credential Manager
// ("TempLLM/OpenAiApiKey").
[[nodiscard]] core::Result<std::optional<std::string>> read_openai_api_key();
[[nodiscard]] core::Result<void> write_openai_api_key(const std::optional<std::string>& raw_key);

} // namespace templlm::win32
