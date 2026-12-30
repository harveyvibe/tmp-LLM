# Changelog

## v0.13.1

- Fixed LaTeX formulas in replies: accents such as `\hat{A}` and subscripts were drawn far from their letter, and a line with a formula was several times too tall.
- Formulas in table cells now line up with the text in neighbouring cells.

## v0.13.0

- Moved voice conversations and live screen sharing to [Live Agent](https://github.com/harveyvibe/Live-agent). TempLLM keeps chat, attachments, quick actions, screenshots and OCR.

## v0.12.4

- Fixed the live model not loading when Ollama was not already running. The app gave Ollama 10 seconds to start, but it can need 12 to 40, and a second try did not wait at all. It now waits until Ollama is ready.
- Ollama starts in about half the time on computers with an NVIDIA GPU, and starts together with the voice service instead of after it.
- When the live model does not load, the voice bar says which model answers instead, or why there is none, and `voice-session.log` keeps the reason.

## v0.12.3

- Fixed voice answers about the shared screen that were made up. The live model shrinks a screenshot until its text is illegible, so it guessed. It now gets the text of the window under the mouse pointer (or the topmost window): exact text from the window itself, in any language, or Windows OCR when the window does not offer it.
- Answers about the screen start much sooner: reading a picture took the live model about 20 seconds on a 4 GB GPU, reading the text about 1 second. It still gets the picture when you ask about an image, or when the window has little text.
- The live model leaves GPU memory 5 minutes after the last use instead of 30.

## v0.12.2

- Fixed voice chat hearing nothing after the microphone was muted and unmuted. The Windows audio engine could keep handing silence to every app although the microphone worked. The app now notices this while you speak and restarts the stream by itself.
- When the microphone is muted in Windows, the voice bar's microphone button turns it back on.

## v0.12.1

- The voice bar says so when the microphone is muted in Windows, instead of showing "Đang nghe..." forever, and goes back to listening once it is unmuted.
- Quitting and restarting is reliable:
  - "Quit" was ignored while Settings, the window picker or the region overlay was open. It now always closes the app, within 3 seconds even if something hangs.
  - Starting TempLLM while an old copy hung or was still closing did nothing. The new one now waits up to 5 seconds, ends the old one and takes over.
  - Starting a different build replaces the running one, instead of bringing the old version to the front. The installer closes a running copy first.
  - "Quit TempLLM" is also in the popup's `+` menu and on `Ctrl+Q`; the close button only hides the popup. `TempLLM.exe --quit` does the same from a script.

## v0.12.0

- Live voice mode understands and speaks English as well as Vietnamese, and you can switch between turns. It used to force English speech through a Vietnamese-only recognizer, so the model answered nonsense. The two English models (about 170 MB) download in the background the first time live mode starts; `scripts/setup-voice.ps1` fetches them too.
- Fixed voice chat going deaf after a while:
  - Fan noise above the microphone threshold kept a turn open for up to 30 seconds. The threshold now follows the background noise.
  - A mouse click or knock was taken for the start of a sentence and held the turn open. It is now dropped.
  - A microphone or speaker that stops responding, for example after a headset is unplugged, is reopened instead of being waited on forever.
  - After an error the conversation continues by itself; it stops only after four failures in a row.
- Fixed replies to noise nobody said: the Vietnamese recognizer hears "ừ" in fan noise and key clicks.
- While the screen is shared, the model is told the text and window title under the mouse pointer, so "can I delete this?" refers to the item you point at. The text is read on this computer with Windows OCR and goes to the same model as the shared screen.
- Voice sessions write their timings and errors, never what was said, to `%APPDATA%\com.templlm.app\voice-session.log`.

## v0.11.1

- Fixed voice chat in the portable ZIP and the installer: neither included the voice server, so it could not start. Both now ship `voice/` and `scripts/setup-voice.ps1`; run that script once to install the speech engines.
- Added a Settings button to the popup header, also on `Ctrl+,`.

## v0.11.0

- Voice chat has a live mode, on by default (Settings > Voice): speech recognition, the model (`gemma4:e2b-it-qat` through Ollama) and the voice all run on this computer. It starts answering during a short pause, stays silent until the pause is clearly the end of the turn, and drops the answer if you keep talking. If the live model is not installed, the configured backend answers instead. Live mode recognizes Vietnamese only.
- The voice bar can share the screen (screen button or `S`). It is off by default, the button stays red while sharing, and frames are never written to disk. They go to whichever model answers: the live model on this computer, or the configured backend (possibly a cloud service) when live mode is off or its model is missing.
- Fixed streamed replies arriving in 16 KB blocks instead of word by word, in the popup as well as in voice chat.
- `scripts/setup-voice.ps1` must be run again to install the live speech models.

## v0.10.0

- Added native LaTeX math rendering (`$...$`, `\(...\)`, `$$...$$`, `\[...\]`) with a C++20 AST parser and 2D GDI+ layout for fractions, roots, scripts, big operators with limits, matrices/cases, accents, and Greek/math symbols.
- Redesigned the popup chat UI with a darker, more opaque response background (`#141416`, default opacity `96%`, configurable in Settings > Appearance), header model switcher dropdown, rounded inline code pills (fixing literal backticks inside bold code spans), sleek thin scrollbar, and rounded pill composer with `+` menu and circular send/stop button.
- Fixed `Ctrl+Backspace` (and `Ctrl+A`) in the chat input box with Unicode/Vietnamese word-boundary deletion, preventing stray `0x7F` characters.

## v0.9.0

- Chat now runs through the Antigravity CLI (`agy acp`), default model `gemini-helium-medium`. The process stays warm between turns and falls back to another signed-in account when one fails.
- Selected text, captures and attachments are sent to Google in this mode. Ollama remains available under Settings > General > Backend.
- The CLI agent has no file or shell tools; only web search, when enabled.

## v0.8.0

- Renamed the app to TempLLM.
- Popup reduced to the chat: removed the New, Capture, Settings, close, Explain, Summarize, Refine, Research, Copy, Replace and Retry buttons. `Esc` closes it; hotkeys and the tray menu are unchanged.
- Popup is translucent (`appearance.opacity`, default 85).

## v0.7.0

- Initial native C++20 release for Windows with zero Node.js, WebView2, or Rust runtime dependencies.
- Added modular architecture:
  - `templlm_core`: cross-platform C++20 domain library (prompts, settings, appearance, conversations, attachments, You.com MCP/REST research, SSRF-safe HTML-to-Markdown webpage reader, bounded agent loop, Ollama NDJSON/OCR protocol, Markdown parser, popup positioning, timing trace).
  - `templlm_win32`: native Windows platform layer (WinHTTP streaming with cancellation & DNS validation, Credential Manager, UIA/IAccessible/Clipboard selection capture & one-use replacement, GDI+ screen/region/window capture, Windows OCR bridge, autostart, single-instance guard, global hotkeys).
  - `templlm_ui`: native DWM-themed Win32 popup, RichEdit 4.1 Markdown viewer, system tray icon, region capture overlay, window picker, and tabbed settings dialog.
- Added headless CLI flags `--version` and `--smoke-test` for CI verification.
- Added full CI/CD pipeline:
  - CMake + CMakePresets (`windows-mingw-release/debug`, `windows-msvc-release/debug`, `linux-core-asan`).
  - `doctest` unit and Win32 loopback HTTP integration tests via CTest.
  - `.github/workflows/ci.yml` (formatting, cppcheck, Linux ASan/UBSan, Windows MSVC Debug/Release, Windows MinGW UCRT64).
  - `.github/workflows/release.yml` (portable ZIP, NSIS setup installer, SHA256SUMS, GitHub Release publishing).
  - `scripts/ci.ps1` local reproducible CI runner.
