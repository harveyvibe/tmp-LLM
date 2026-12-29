<img src="assets/icon.svg" width="64" height="64" alt="TempLLM icon">

# TempLLM (Native C++20)

Voice conversations and live screen sharing have moved to [Live Agent](https://github.com/harveyvibe/Live-agent).

Trợ lý AI **C++20 native cho Windows** — không cần Node.js, WebView2 hay Rust runtime. TempLLM kết nối với Antigravity CLI, Ollama cục bộ hoặc bất kỳ API tương thích OpenAI nào để giải thích, tóm tắt, tinh chỉnh văn bản được chọn, đọc ảnh chụp màn hình/vùng chọn bằng OCR, đính kèm tệp và nghiên cứu web an toàn ngay trong cửa sổ popup nhẹ của Win32.

A lightweight **native C++20 Windows** AI assistant with zero Node.js, WebView2, or Rust runtime dependencies. TempLLM connects to Antigravity CLI, a local Ollama server, or any OpenAI-compatible API to explain, summarize, and refine selected text, run OCR on screen/region/window captures, inspect attached files, and perform SSRF-safe web research from a DWM-themed Win32 popup.

---

## Feature Parity Matrix / Ma trận tính năng

| Area / Nhóm | Capabilities / Tính năng | Status |
| --- | --- | --- |
| **Popup & Quick Actions** | Win32 popup with DWM dark/light theme, Markdown tables with column alignment, streaming responses, Explain / Summarize / Refine / Custom / Research intents | Implemented |
| **Text Capture & Replacement** | Selection capture (UIA / IAccessible / Clipboard fallback) and one-use selection replacement | Implemented |
| **Screen & Region Capture** | Full-screen, region overlay, and window picker capture via GDI+ | Implemented |
| **OCR** | Windows OCR bridge (default) and Ollama vision OCR (`glm-ocr:latest`) with repetition loop guard | Implemented |
| **Multi-turn Chat & Files** | Bounded conversation history (24 turns / 24 KB) and attached text files (up to 5 files, 512 KB each, 2 MB total) | Implemented |
| **Web Research & Reader** | You.com free MCP / keyed REST search + SSRF-safe DNS-pinned HTML-to-Markdown webpage reader | Implemented |
| **Agent Tool Loop** | Bounded tool calling (`web_search`, `read_webpage`, `read_attached_file`, max 12 steps) | Implemented |
| **Prompt Templates** | 17 embedded Markdown prompt templates under `prompts/` compiled into `embedded_prompts.hpp` | Implemented |
| **Security & Persistence** | Atomic `settings.json` writes; optional API keys stored only in Windows Credential Manager (`TempLLM/You.com`, `TempLLM/OpenAiApiKey`) | Implemented |
| **Desktop Integration** | System tray icon, configurable global hotkeys, single-instance guard, optional sign-in autostart | Implemented |
| **CLI & CI Verification** | Headless `--version` and `--smoke-test` flags, `doctest` suites, Windows-only CI/CD, Auto-PR workflow, NSIS & portable ZIP | Implemented |

---

## Default Keyboard Shortcuts / Phím tắt mặc định

In the prompt box, press `Ctrl+Z` to undo or `Ctrl+Y` to redo edits.

The popup shows image generation progress when Antigravity calls `generate_image`.
Replies can display embedded images, images from the agent's workspace or output directory,
and Markdown images downloaded automatically from public HTTPS hosts.
Click an image to enlarge it. Use the mouse wheel or `+` and `-` to zoom, drag to pan,
and press `0` to fit the image to the window. Press `Ctrl+S` to save the original file
or `Esc` to close the viewer.
Right-click an image in the chat or viewer to copy it at full resolution or save the original file.

The global shortcuts below can be customized or cleared (disabled) in Settings (`src/core/settings.hpp`).

| Action / Tác vụ | Default Shortcut |
| --- | --- |
| Open popup / Mở cửa sổ popup | `Ctrl+Shift+Space` |
| Summarize / Tóm tắt văn bản chọn | `Ctrl+Shift+S` |
| Explain / Giải thích văn bản chọn | `Ctrl+Shift+E` |
| Refine / Tinh chỉnh văn bản chọn | `Ctrl+Shift+R` |
| Capture screen / Chụp toàn màn hình | `Ctrl+Shift+I` |
| Capture region / Chụp vùng chọn | `Ctrl+Shift+G` |

## DeepSeek Web / Dùng tài khoản web DeepSeek

Chọn **Settings → General → Backend → DeepSeek Web (browser account) → Save**.
Nhấn `Ctrl+Shift+Space`, nhập câu hỏi và nhấn **Enter**. TempLLM sao chép câu hỏi
vào clipboard và mở [DeepSeek Chat](https://chat.deepseek.com/) trong trình duyệt mặc định.
Dán bằng **Ctrl+V**, chọn **Expert** nếu có, rồi gửi. Hỏi tiếp và đính kèm tệp
hoặc ảnh ngay trong cuộc trò chuyện trên web. Các phím tắt giải thích, tóm tắt
và viết lại cũng sao chép yêu cầu kèm đoạn văn bản đã chọn.

For short typed questions, **+ → Send via URL** tries DeepSeek's landing-page link
with thinking enabled. This option puts the question in the URL, which may be saved
in browser history and server logs. Use **Enter** for clipboard-only transfer instead.
Both actions replace the clipboard. If sign-in or a website change interrupts the link,
paste the copied question and send it once. Check the chat first to avoid sending twice.
Model availability, search, replies and follow-ups are managed by the website.
TempLLM does not need an API key, export browser cookies or import web responses.

---

## Requirements / Yêu cầu

### Runtime
- **Windows 10 / 11 (x64)** (`_WIN32_WINNT=0x0A00`).
- **Antigravity CLI** (`agy`), signed in. This is the default backend: chat, screenshots and attached files are sent to Google. Accounts signed in through T3 Code are picked up automatically; set `antigravityDir` in `settings.json` to pin one, or `TEMPLLM_AGY` to point at another executable.
- *(Alternative backend, Settings > General)* **[Ollama](https://ollama.com)** running locally (default: `http://localhost:11434`). You can override the selected model via the `TEMPLLM_OLLAMA_MODEL` environment variable.
- *(Alternative backend, Settings > General)* **OpenAI-Compatible API**: connect any server implementing `GET /models` and `POST /chat/completions` (streaming SSE or JSON, including OpenAI, OpenRouter, LM Studio, vLLM, llama.cpp, or custom local adapters), with optional API key stored in Windows Credential Manager (`TempLLM/OpenAiApiKey`).
- *(Optional)* **You.com API key** for keyed REST search (`https://ydc-index.io/v1/search`), stored securely in Windows Credential Manager. Without a key, TempLLM uses the free You.com MCP endpoint (`https://api.you.com/mcp?profile=free`).

### Build Tools
- **CMake 3.20+** and **Ninja**
- **MinGW-w64 UCRT64** (recommended default: `C:\msys64\ucrt64\bin`) **or** **MSVC x64** (Visual Studio Build Tools / VS 2022)
- *(Optional)* **NSIS 3** (`makensis`) for building the per-user setup installer (`packaging/installer.nsi`)
- *(Optional)* **clang-format** and **cppcheck** for formatting and static analysis

---

## Build, Run & Test / Biên dịch, chạy và kiểm thử

### MinGW-w64 UCRT64 (Windows)

Make sure MSYS2 UCRT64 is ahead of any legacy 32-bit MinGW on `PATH`:

```powershell
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"
cmake --preset windows-mingw-release
cmake --build --preset windows-mingw-release
ctest --preset windows-mingw-release --output-on-failure
```

Use `windows-mingw-debug` for debug builds (`TEMPLLM_WARNINGS_AS_ERRORS=OFF`).

### MSVC x64 (Windows)

Run from a **x64 Native Tools Command Prompt** (or after invoking `ilammy/msvc-dev-cmd`):

```powershell
cmake --preset windows-msvc-release
cmake --build --preset windows-msvc-release
ctest --preset windows-msvc-release --output-on-failure
```

Use `windows-msvc-debug` for debug builds.

### Running & Smoke Checks

```powershell
# Launch the desktop tray app
.\build\windows-mingw-release\TempLLM.exe

# Close the running copy, whichever version it is
.\build\windows-mingw-release\TempLLM.exe --quit

# Run beside the installed app instead of replacing it
$env:TEMPLLM_INSTANCE = "dev"; .\build\windows-mingw-release\TempLLM.exe

# Headless verification
.\build\windows-mingw-release\TempLLM.exe --version
.\build\windows-mingw-release\TempLLM.exe --smoke-test
```

---

## Automated PR & Superpowers Workflow / Quy trình PR tự động (Windows Only)

Repo tích hợp bộ skill **`obra/superpowers`** đã cắt gọn **chỉ giữ phần dùng trên Windows + Antigravity** trong [`.agents/skills/`](.agents/skills/) (đã loại bỏ hoàn toàn `.sh`, `.ts`, hook/plugin IDE khác và tài liệu không liên quan):

- `using-superpowers` (chỉ giữ `references/antigravity-tools.md`), `using-git-worktrees`, `finishing-a-development-branch`, `verification-before-completion`, `requesting-code-review`, `receiving-code-review`, `test-driven-development`, `systematic-debugging`, `writing-plans`, `executing-plans`, `dispatching-parallel-agents`.
- **`pr-workflow`** ([`.agents/skills/pr-workflow/SKILL.md`](.agents/skills/pr-workflow/SKILL.md)): quy trình PR tự động dành riêng cho repo C++20 này trên PowerShell.

### Mở PR tự động (local PowerShell)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\open-pr.ps1
```

Hỗ trợ `-Base <branch>`, `-Title "<title>"`, `-Preset windows-mingw-release`, `-SkipVerify`, `-Draft`.

### Mở PR tự động (GitHub Actions)

Khi push nhánh `feat/**`, `feature/**`, `fix/**`, `chore/**`, `refactor/**`, hoặc `docs/**`, [`.github/workflows/auto-pr.yml`](.github/workflows/auto-pr.yml) chạy trên `windows-latest` (`pwsh`) và tự tạo PR theo [`.github/PULL_REQUEST_TEMPLATE.md`](.github/PULL_REQUEST_TEMPLATE.md).

> **Lưu ý cấu hình GitHub:** Bật *Settings > Actions > General > Workflow permissions > Allow GitHub Actions to create and approve pull requests*.

---

## CI/CD Pipeline / Quy trình CI/CD (Windows Only)

### Local Reproducible CI (`scripts/ci.ps1`)

Runs 6 stages with timing and colored status output (auto-prepends `C:\msys64\ucrt64\bin` for `windows-mingw*` presets):

1. Format check (`clang-format --dry-run --Werror`)
2. Prompt (17 files) & `VERSION` / `CHANGELOG.md` consistency check
3. CMake configure + build
4. CTest full suite
5. Headless smoke checks (`--version`, `--smoke-test`)
6. Portable ZIP packaging (`dist/TempLLM-v<VERSION>-win64-portable.zip` + `dist/SHA256SUMS.txt`)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\ci.ps1
powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-msvc-release -SkipFormat
```

### GitHub Actions (100% `windows-latest` / `pwsh`)

- **[`.github/workflows/ci.yml`](.github/workflows/ci.yml)**: Runs on push (`main`/`master`/`feat/**`/`feature/**`/`fix/**`/`chore/**`/`refactor/**`/`docs/**`), pull requests, and manual dispatch:
  - `lint-and-format` (`windows-latest` + MSYS2 UCRT64: `clang-format`, `VERSION` semver, 17 prompt files, `CHANGELOG.md` heading, `cppcheck` on `src/core/`)
  - `build-windows-msvc` (`windows-latest` matrix: `debug`, `release`; uploads release `TempLLM.exe` artifact)
  - `build-windows-mingw` (`windows-latest` MSYS2 UCRT64: runs `scripts/ci.ps1 -Preset windows-mingw-release -SkipFormat`)
- **[`.github/workflows/auto-pr.yml`](.github/workflows/auto-pr.yml)**: Runs on feature/fix/chore/refactor/docs branch pushes (`windows-latest`, `pwsh`) and creates a PR automatically if none exists.
- **[`.github/workflows/release.yml`](.github/workflows/release.yml)**: Runs on `v*` tags (and manual dispatch):
  - Validates tag matches `VERSION` and `CHANGELOG.md` contains `## v<VERSION>`
  - Builds, tests, and smoke-checks `windows-msvc-release`
  - Packages `TempLLM-v<VERSION>-win64-portable.zip`, builds `TempLLM-v<VERSION>-win64-setup.exe` via NSIS (`packaging/installer.nsi`), generates `SHA256SUMS.txt`, and publishes a GitHub Release

---

## Architecture / Kiến trúc

TempLLM is organized into three strict layers: cross-platform core logic (`templlm_core`), the native Windows platform adapter (`templlm_win32`), and the lightweight Win32 UI (`src/ui/` compiled into `TempLLM.exe`).

See **[`docs/architecture.md`](docs/architecture.md)** for the dependency diagram, full module breakdown, SSRF/credential security notes, and CI/CD details.

---

## Documentation & License

- Architecture: [`docs/architecture.md`](docs/architecture.md)
- Changelog: [`CHANGELOG.md`](CHANGELOG.md)
- License: [MIT](LICENSE)
