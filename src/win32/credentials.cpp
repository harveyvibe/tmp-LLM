#include "win32/credentials.hpp"

#include "core/settings.hpp"

#include "win32/win_utils.hpp"

#include <vector>
#include <wincred.h>

namespace templlm::win32 {
namespace {

constexpr const wchar_t* kTargetName = L"TempLLM/You.com";
constexpr const wchar_t* kOpenAiTargetName = L"TempLLM/OpenAiApiKey";

core::Result<std::optional<std::string>> read_cred_key(const wchar_t* target_name,
                                                       const char* label) {
  PCREDENTIALW cred = nullptr;
  if (!CredReadW(target_name, CRED_TYPE_GENERIC, 0, &cred)) {
    const DWORD err = GetLastError();
    if (err == ERROR_NOT_FOUND) {
      return core::Result<std::optional<std::string>>::ok(std::nullopt);
    }
    return core::Result<std::optional<std::string>>::err(
        std::string("Could not read the ") + label + " from Windows Credential Manager.");
  }

  std::optional<std::string> key;
  if (cred->CredentialBlob != nullptr && cred->CredentialBlobSize > 0) {
    key = std::string(reinterpret_cast<const char*>(cred->CredentialBlob),
                      static_cast<std::size_t>(cred->CredentialBlobSize));
  }
  CredFree(cred);
  return core::Result<std::optional<std::string>>::ok(std::move(key));
}

core::Result<void> write_cred_key(const wchar_t* target_name, const char* label,
                                  const std::optional<std::string>& raw_key) {
  auto validated = core::validate_search_api_key(raw_key);
  if (!validated) {
    return core::Result<void>::err(validated.error());
  }

  if (!validated.value().has_value()) {
    if (!CredDeleteW(target_name, CRED_TYPE_GENERIC, 0)) {
      const DWORD err = GetLastError();
      if (err != ERROR_NOT_FOUND) {
        return core::Result<void>::err(std::string("Could not remove the ") + label +
                                       " from Windows Credential Manager.");
      }
    }
    return core::Result<void>::ok();
  }

  std::string key_bytes = *validated.value();
  std::wstring target(target_name);

  CREDENTIALW cred{};
  cred.Type = CRED_TYPE_GENERIC;
  cred.TargetName = target.data();
  cred.CredentialBlob = reinterpret_cast<LPBYTE>(key_bytes.data());
  cred.CredentialBlobSize = static_cast<DWORD>(key_bytes.size());
  cred.Persist = CRED_PERSIST_LOCAL_MACHINE;

  const BOOL ok = CredWriteW(&cred, 0);
  SecureZeroMemory(key_bytes.data(), key_bytes.size());
  if (!ok) {
    return core::Result<void>::err(std::string("Could not save the ") + label +
                                   " in Windows Credential Manager.");
  }
  return core::Result<void>::ok();
}

} // namespace

core::Result<std::optional<std::string>> read_search_api_key() {
  return read_cred_key(kTargetName, "You.com API key");
}

core::Result<void> write_search_api_key(const std::optional<std::string>& raw_key) {
  return write_cred_key(kTargetName, "You.com API key", raw_key);
}

core::Result<std::optional<std::string>> read_openai_api_key() {
  return read_cred_key(kOpenAiTargetName, "OpenAI-compatible API key");
}

core::Result<void> write_openai_api_key(const std::optional<std::string>& raw_key) {
  return write_cred_key(kOpenAiTargetName, "OpenAI-compatible API key", raw_key);
}

} // namespace templlm::win32
