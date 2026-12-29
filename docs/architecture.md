# Architecture

TempLLM is a native C++20 Windows desktop AI assistant. It removes Node.js, WebView2, and Rust runtime dependencies in favor of a three-layer architecture backed by CMake, CTest (`doctest`), and native Win32 APIs.

---

## Dependency Graph

```mermaid
flowchart TD
  exe["TempLLM.exe (WIN32 Executable)"]
  ui["templlm_ui (src/ui/ + src/main.cpp)"]
  win32["templlm_win32 (Static Library)"]
  core["templlm_core (Static Library)"]
  prompts["embedded_prompts.hpp (17 prompts/*.md)"]

  ollama["Ollama Server (HTTP/NDJSON)"]
  you["You.com (MCP / REST Search)"]
  web["Public Web (SSRF-Safe HTTP/HTTPS)"]
  osapi["Win32 APIs (WinHTTP, CredMan, UIA, GDI+, OCR, DWM)"]

  exe --> ui
  ui --> win32
  win32 --> core
  core --> prompts

  win32 --> osapi
  win32 --> ollama
  core --> you
  core --> web
```

> **Note on CMake targets:** In `CMakeLists.txt`, `templlm_core` and `templlm_win32` are static libraries. The UI layer (`src/ui/*.cpp`, `src/main.cpp`, and `src/resources/templlm.rc`) is compiled directly into the `templlm` (`TempLLM.exe`) executable target and links against `templlm_win32`, which publicly links `templlm_core`. The build explicitly targets Windows only (`if(NOT WIN32) message(FATAL_ERROR ...)`).

---

## Module Breakdown

### 1. Core Layer — `templlm_core` (`src/core/`)

Pure C++20 domain logic separated from Win32 UI/OS adapters for clean testability with `doctest`.

| Module | Responsibility |
| --- | --- |
| `result.hpp` | Typed `Result<T, E>` error propagation value type |
| `http_client.hpp` | Abstract `HttpClient` interface, `CancellationToken`, `HttpRequest` (with `pinned_ip`), `HttpResponse`, `HttpError` |
| `provider.hpp` | Abstract `LlmProvider` interface, `ProviderError`, `ModelInfo`, streaming callback types |
| `utf8.*`, `base64.*` | UTF-8 trimming/casing helpers and Base64 encoding/decoding |
| `url.*` | Strict HTTP/HTTPS URL parsing, query encoding, relative URL resolution, public IPv4/IPv6 checks |
| `templates.*` | Prompt template renderer consuming generated `embedded_prompts.hpp` (from 17 files under `prompts/`) |
| `appearance.*` | Theme/appearance configuration parsing and normalization |
| `settings.*` | `AppConfig`, `ShortcutConfig`, `SettingsSnapshot`, `TEMPLLM_OLLAMA_MODEL` override, API key validation |
| `prompt.*` | Prompt builder for Quick Actions (`Explain`, `Summarize`, `Refine`), `Custom`, and `Research`; clock and web-search runtime context |
| `attachments.*` | Bounded text file store (`5` files max, `512 KiB`/file, `2 MiB` total, `6000`-byte excerpts, `120` lines/read) |
| `conversation.*` | Turn-tracked conversation state (`24` turns / `24000` bytes context limit) with atomic begin/ground/finish semantics |
| `timing.*` | Lightweight timing trace helper for requests and research |
| `research.*` | You.com MCP JSON-RPC/SSE and REST search client (`kMaxSources = 5`), stable source ID merging, untrusted evidence grounding |
| `webpage.*` | SSRF-safe public HTML fetcher (`<= 4` redirects, `2 MiB` body cap) and HTML-to-Markdown extractor (`6000`-byte content cap) |
| `ollama_protocol.*` | Ollama request builders, `/api/tags` & `/api/show` parsing, NDJSON chunk parsers, `OcrOutputGuard` repetition deduplication |
| `agent.*` | Bounded tool-calling agent loop (`web_search`, `read_webpage`, `read_attached_file`; max `3` searches, `3` page reads, `5` file reads, `12` steps, `24000`-byte context) |
| `popup_position.*` | Monitor-aware popup window placement logic |
| `markdown.*` | Lightweight Markdown AST/block parser for UI rendering |

### 2. Platform Layer — `templlm_win32` (`src/win32/`)

Native Windows adapters implementing `templlm_core` abstractions and OS integrations.

| Module | Responsibility |
| --- | --- |
| `win_utils.*` | Wide/UTF-8 conversion, config directory resolution (`app_config_dir()`), env lookup |
| `winhttp_client.*` | Concrete `core::HttpClient` over WinHTTP with handle-closing cancellation, streaming chunks, proxy/redirect control, and Winsock2 DNS resolution |
| `credentials.*` | Windows Credential Manager storage for `TempLLM/You.com` and `TempLLM/OpenAiApiKey` with `SecureZeroMemory` wipe |
| `settings_store.*` | Thread-safe `settings.json` loader and atomic writer (`tmp` file + flush + `MoveFileExW`) |
| `autostart.*` | Optional sign-in startup registration |
| `single_instance.*` | Single running instance guard |
| `hotkeys.*` | Global keyboard shortcut registration (`RegisterHotKey`) |
| `selection_capture.*` | Active text selection capture (UI Automation, IAccessible, Clipboard fallback) |
| `selection_replacement.*` | One-use in-place replacement of captured text |
| `screen_capture.*`, `window_capture.*` | Full-screen, region, and window bitmap capture via GDI+ |
| `capture_input.*` | Capture input coordination and helpers |
| `windows_ocr.*` | Native Windows OCR engine bridge |
| `ollama_provider.*` | Concrete `core::LlmProvider` backed by `WinHttpClient` and `ollama_protocol` |

### 3. UI Layer — `templlm_ui` (`src/ui/`, `src/main.cpp`, `src/resources/` -> `TempLLM.exe`)

| Module | Responsibility |
| --- | --- |
| `theme.*` | DWM dark/light palette and theming helpers |
| `tray_icon.*` | System tray icon, status, and context menu |
| `rich_markdown.*` | RichEdit 4.1 Markdown formatting and display |
| `region_overlay.*` | Interactive translucent region selection overlay |
| `window_picker.*` | Interactive window selection overlay |
| `settings_dialog.*` | Tabbed native settings dialog |
| `popup_window.*` | Main popup UI with streaming output, follow-ups, attachments, and sources |
| `app.*` | Application controller coordinating UI, hotkeys, captures, settings, and agent runs |
| `main.cpp` | `WinMain` entry point, CLI flags (`--version`, `--smoke-test`), single-instance handoff |
| `src/resources/` | Application icon (`templlm.ico`), manifest (`templlm.manifest`), version/resource script (`templlm.rc`) |

---

## Security, SSRF & Credential Design

### SSRF Protection (`url.*`, `webpage.*`, `winhttp_client.*`)
- **Strict URL validation:** Only `http` and `https` schemes are allowed on standard web ports (`80` / `443`). URLs with embedded userinfo are rejected, fragments are stripped, and relative links resolved from extracted HTML reject non-HTTP(S) schemes such as `javascript:` and `data:`.
- **Public IP enforcement:** Both IP literals (`is_public_ipv4`, `is_public_ipv6`) and DNS resolution results (`validate_addresses`) are checked. At least one IP must resolve, and **every** resolved address must be globally routable/public.
- **DNS pinning:** `HttpRequest::pinned_ip` binds the WinHTTP connection to a validated IP address to prevent DNS rebinding (TOCTOU) between lookup and request dispatch.
- **Bounded redirects & payloads:** Automatic redirects are disabled for webpage reads; manual hops are capped at `kMaxRedirects = 4` and re-validated at each step. Responses are capped at `kMaxBodyBytes = 2 MiB`, extracted Markdown at `kMaxContentBytes = 6000` bytes, and requests support proxy disabling and immediate handle cancellation.

### Untrusted Data & Bounded Execution
- Web search hits from You.com (free MCP endpoint `https://api.you.com/mcp?profile=free` or keyed REST endpoint `https://ydc-index.io/v1/search`) are capped at `5` sources and injected as untrusted JSON evidence (`prompts/web-evidence.md`).
- The agent loop enforces strict limits on searches (`3`), page reads (`3`), file reads (`5`), total steps (`12`), and accumulated context (`24000` bytes).
- Text attachments are held in memory with explicit size/file-count limits and read in bounded line excerpts.

### Credential Handling (`credentials.*`, `settings_store.*`, `settings.*`)
- The optional You.com API key is validated to contain only printable ASCII characters with no whitespace or control characters (max `4096` bytes).
- Keys are stored solely in Windows Credential Manager under generic targets `TempLLM/You.com` and `TempLLM/OpenAiApiKey` (`CRED_PERSIST_LOCAL_MACHINE`).
- Keys are never written to `settings.json` or logs; any legacy `apiKey` JSON fields are ignored during deserialization.
- Temporary plaintext key buffers are cleared with `SecureZeroMemory` immediately after `CredWriteW`.
- `settings.json` writes go to a `.tmp` file, flush, and replace the destination atomically via `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`.

### Installer & Privilege Model
- `packaging/installer.nsi` builds a per-user NSIS Modern UI 2 installer targeting `$LOCALAPPDATA\TempLLM` with `RequestExecutionLevel user` (no administrator elevation or UAC prompt).
- Uninstall cleanly removes installed files, Start Menu and optional Desktop shortcuts, optional `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` entry (`TempLLM`), and `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\TempLLM`.

---

## CMake Presets (Windows Only)

| Preset | Platform / Toolchain | Build Type | App | Tests | `-Werror`/`/WX` |
| --- | --- | --- | --- | --- | --- |
| `windows-mingw-release` | Windows MinGW-w64 UCRT64 | Release | ON | ON | ON |
| `windows-mingw-debug` | Windows MinGW-w64 UCRT64 | Debug | ON | ON | OFF |
| `windows-msvc-release` | Windows MSVC x64 | Release | ON | ON | ON |
| `windows-msvc-debug` | Windows MSVC x64 | Debug | ON | ON | OFF |

---

## CI/CD & Automated PR Workflows (Windows Only)

### Local Runners
- **`scripts/ci.ps1`** (PowerShell 5.1+ compatible): When `-Preset` begins with `windows-mingw`, it prepends `C:\msys64\ucrt64\bin` to `PATH` if present so legacy 32-bit MinGW toolchains are never picked up accidentally. Runs:
  1. Format check (`clang-format --dry-run --Werror`, skippable with `-SkipFormat`)
  2. Prompt (17 files), `VERSION` semver, and `CHANGELOG.md` heading verification
  3. `cmake --preset` + `cmake --build --preset`
  4. `ctest --preset --output-on-failure`
  5. Headless binary smoke checks (`TempLLM.exe --version`, `TempLLM.exe --smoke-test`)
  6. Portable ZIP packaging (`dist/TempLLM-v<VERSION>-win64-portable.zip` + `dist/SHA256SUMS.txt`)
- **`scripts/open-pr.ps1`** (PowerShell 5.1+ compatible): Ensures current branch is not `main`/`master` and working tree is clean, runs `scripts\ci.ps1`, pushes the branch to `origin`, and opens a GitHub PR via `gh pr create` using a structured template (unless an open PR already exists).

### Continuous Integration — `.github/workflows/ci.yml`
Triggered on pushes to `main`/`master`/`feat/**`/`feature/**`/`fix/**`/`chore/**`/`refactor/**`/`docs/**`, pull requests, and `workflow_dispatch`, with concurrency cancellation for superseded runs on the same head branch (all jobs run on `windows-latest` with `pwsh`):

- **`lint-and-format`** (`windows-latest` + MSYS2 `UCRT64`): `clang-format --dry-run --Werror` on `src/` and `tests/`, `VERSION` semver check, 17 prompt files check, `CHANGELOG.md` heading check, and `cppcheck --enable=warning,performance,portability --inline-suppr --suppress=missingIncludeSystem --error-exitcode=1 -I src --std=c++20 src/core/`.
- **`build-windows-msvc`** (`windows-latest`, matrix `[debug, release]`): configures, builds, tests, runs `--version` & `--smoke-test`, and uploads the release `TempLLM.exe` artifact.
- **`build-windows-mingw`** (`windows-latest`, MSYS2 `UCRT64`): runs `scripts/ci.ps1 -Preset windows-mingw-release -SkipFormat` under `pwsh`.

### Automated Pull Requests — `.github/workflows/auto-pr.yml`
Triggered on pushes to `feat/**`, `feature/**`, `fix/**`, `chore/**`, `refactor/**`, and `docs/**` (`windows-latest`, `pwsh`). Creates a PR against the repository default branch using `gh pr create` if no open PR exists for the pushed branch. Requires repository setting *Settings > Actions > General > Workflow permissions > Allow GitHub Actions to create and approve pull requests*.

### Agent Skills — `.agents/skills/`
Contains trimmed Windows-only skills imported from [`obra/superpowers`](https://github.com/obra/superpowers) (Antigravity reference only, POSIX scripts and unrelated editor plugins removed) plus the repo-specific `pr-workflow` skill for branch isolation, `scripts\ci.ps1` verification, and automated PR handling.

### Release Automation — `.github/workflows/release.yml`
Triggered on `v*` tag pushes and `workflow_dispatch` (`permissions: contents: write`):

1. Validates `VERSION` is strict semver, confirms `GITHUB_REF_NAME == v<VERSION>` on tag pushes, and verifies `CHANGELOG.md` contains `## v<VERSION>`.
2. Builds `windows-msvc-release`, runs CTest, and executes `--version` & `--smoke-test`.
3. Creates `dist/TempLLM-v<VERSION>-win64-portable.zip` containing `TempLLM.exe`, `README.md`, `LICENSE`, and `CHANGELOG.md`.
4. Builds `dist/TempLLM-v<VERSION>-win64-setup.exe` with `makensis` and `packaging/installer.nsi`.
5. Generates `dist/SHA256SUMS.txt` (SHA-256 hex, lowercase, LF).
6. Uploads workflow artifacts and, on `v*` tag pushes, publishes the GitHub Release via `softprops/action-gh-release@v2` with auto-generated release notes.
