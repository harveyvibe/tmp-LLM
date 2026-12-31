#include "core/base64.hpp"
#include "core/settings.hpp"
#include "ui/popup_selection.hpp"
#include "ui/reply_images.hpp"
#include "ui/rich_markdown.hpp"

#include "win32/antigravity_provider.hpp"
#include "win32/hotkeys.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/openai_provider.hpp"
#include "win32/screen_capture.hpp"
#include "win32/selection_capture.hpp"
#include "win32/selection_replacement.hpp"
#include "win32/settings_store.hpp"
#include "win32/win_utils.hpp"
#include "win32/windows_ocr.hpp"
#include "win32/winhttp_client.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

TEST_CASE("Concurrent Antigravity chats have separate agent files and logs") {
  const auto first = templlm::win32::discover_antigravity("test-account", true);
  const auto second = templlm::win32::discover_antigravity("test-account", true);
  const auto offline = templlm::win32::discover_antigravity("test-account", false);
  CHECK(first.workspace != second.workspace);
  CHECK(first.workspace != offline.workspace);
  CHECK(first.private_workspace);
}

namespace {

// Minimal local Winsock2 HTTP/1.1 loopback mock server for real WinHTTP integration tests.
class LoopbackHttpServer {
public:
  LoopbackHttpServer() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(listen_sock_ != INVALID_SOCKET);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // ephemeral port
    REQUIRE(bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    REQUIRE(listen(listen_sock_, 8) == 0);

    int addr_len = sizeof(addr);
    REQUIRE(getsockname(listen_sock_, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    port_ = ntohs(addr.sin_port);

    thread_ = std::thread([this]() { serve(); });
  }

  ~LoopbackHttpServer() {
    stop_.store(true);
    if (listen_sock_ != INVALID_SOCKET) {
      closesocket(listen_sock_);
      listen_sock_ = INVALID_SOCKET;
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

private:
  void serve() {
    while (!stop_.load()) {
      SOCKET client = accept(listen_sock_, nullptr, nullptr);
      if (client == INVALID_SOCKET)
        break;

      std::string req;
      char buf[4096];
      const int n = recv(client, buf, sizeof(buf) - 1, 0);
      if (n <= 0) {
        closesocket(client);
        continue;
      }
      req.assign(buf, static_cast<std::size_t>(n));
      // Closing with unread data resets the connection, so drain the whole body first.
      const std::size_t head_end = req.find("\r\n\r\n");
      const std::size_t length_at = req.find("Content-Length: ");
      if (head_end != std::string::npos && length_at < head_end) {
        const std::size_t total = head_end + 4 + std::stoul(req.substr(length_at + 16));
        while (req.size() < total) {
          const int more = recv(client, buf, sizeof(buf) - 1, 0);
          if (more <= 0)
            break;
          req.append(buf, static_cast<std::size_t>(more));
        }
      }

      const std::size_t first_nl = req.find("\r\n");
      const std::string request_line =
          (first_nl == std::string::npos) ? req : req.substr(0, first_nl);

      std::string body;
      std::string content_type = "application/json";
      if (request_line.find("GET /api/tags ") == 0) {
        body = R"({"models":[{"name":"llama3.2:latest"},{"name":"qwen2.5:7b"}]})";
      } else if (request_line.find("POST /api/show ") == 0) {
        body = R"({"capabilities":["completion","tools","vision"]})";
      } else if (request_line.find("POST /api/chat ") == 0) {
        content_type = "application/x-ndjson";
        body = "{\"message\":{\"content\":\"Hello \"},\"done\":false}\n"
               "{\"message\":{\"content\":\"WinHTTP!\"},\"done\":false}\n"
               "{\"message\":{\"content\":\"\"},\"done\":true,\"eval_count\":2,\"eval_duration\":"
               "500000000}\n";
      } else if (request_line.find("GET /v1/models ") == 0) {
        if (req.find("Authorization: Bearer test-token") == std::string::npos) {
          const std::string unauth =
              "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\nContent-Length: "
              "35\r\nConnection: close\r\n\r\n{\"error\":{\"message\":\"Bad token\"}}";
          send(client, unauth.data(), static_cast<int>(unauth.size()), 0);
          closesocket(client);
          continue;
        }
        body = R"({"object":"list","data":[{"id":"demo-model-1"},{"id":"demo-model-2"}]})";
      } else if (request_line.find("POST /v1/chat/completions ") == 0) {
        content_type = "text/event-stream";
        body = "data: {\"choices\":[{\"delta\":{\"content\":\"Hello \"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{\"content\":\"OpenAI!\"}}]}\n\n"
               "data: [DONE]\n\n";
      } else if (request_line.find("POST /v1-json/chat/completions ") == 0) {
        content_type = "application/json";
        body = R"({"choices":[{"message":{"role":"assistant","content":"Non-stream OK"}}]})";
      } else if (request_line.find("GET /api/slow ") == 0) {
        const std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: "
                                "100\r\nConnection: close\r\n\r\n";
        send(client, hdr.data(), static_cast<int>(hdr.size()), 0);
        for (int i = 0; i < 40 && !stop_.load(); ++i) {
          Sleep(50);
          send(client, "x", 1, 0);
        }
        closesocket(client);
        continue;
      } else {
        const std::string resp =
            "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send(client, resp.data(), static_cast<int>(resp.size()), 0);
        closesocket(client);
        continue;
      }

      std::ostringstream resp;
      resp << "HTTP/1.1 200 OK\r\n"
           << "Content-Type: " << content_type << "\r\n"
           << "Content-Length: " << body.size() << "\r\n"
           << "Connection: close\r\n\r\n"
           << body;
      const std::string raw = resp.str();
      send(client, raw.data(), static_cast<int>(raw.size()), 0);
      closesocket(client);
    }
  }

  SOCKET listen_sock_ = INVALID_SOCKET;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

templlm::win32::BgraImage make_solid_image(std::uint32_t w, std::uint32_t h, std::uint8_t b,
                                           std::uint8_t g, std::uint8_t r) {
  templlm::win32::BgraImage img;
  img.width = w;
  img.height = h;
  img.pixels.resize(static_cast<std::size_t>(w) * h * 4);
  for (std::size_t i = 0; i < img.pixels.size(); i += 4) {
    img.pixels[i] = b;
    img.pixels[i + 1] = g;
    img.pixels[i + 2] = r;
    img.pixels[i + 3] = 255;
  }
  return img;
}

} // namespace

TEST_CASE("win32 hotkey modifier mapping and shortcut parsing") {
  auto sc = templlm::core::parse_shortcut("Ctrl+Shift+Space");
  REQUIRE(sc.is_ok());
  const UINT mods = templlm::win32::to_win32_modifiers(sc.value().modifiers);
  CHECK((mods & MOD_CONTROL) != 0);
  CHECK((mods & MOD_SHIFT) != 0);
  CHECK((mods & MOD_NOREPEAT) != 0);
  CHECK(sc.value().vk_code == VK_SPACE);

  auto alt = templlm::core::parse_shortcut("Alt+G");
  REQUIRE(alt.is_ok());
  CHECK((templlm::win32::to_win32_modifiers(alt.value().modifiers) & MOD_ALT) != 0);
  CHECK(alt.value().vk_code == 'G');
}

TEST_CASE("win32 settings store round-trips atomically in temp dir") {
  const auto dir = std::filesystem::temp_directory_path() /
                   (L"templlm-settings-test-" + std::to_wstring(GetCurrentProcessId()));
  std::filesystem::remove_all(dir);
  const auto file = dir / L"settings.json";

  auto store_res = templlm::win32::SettingsStore::load_from(file);
  REQUIRE(store_res.is_ok());
  auto& store = store_res.value();

  templlm::core::AppConfig cfg;
  cfg.backend = templlm::core::Backend::Ollama;
  cfg.ollama_base_url = "http://localhost:11434/";
  cfg.model = "qwen2.5:7b";
  cfg.thinking = true;
  cfg.web_search_enabled = false;

  auto saved = store.update(cfg);
  REQUIRE(saved.is_ok());
  CHECK(saved.value().config.ollama_base_url == "http://localhost:11434");
  CHECK(saved.value().config.model == "qwen2.5:7b");
  CHECK(saved.value().config.thinking == true);
  CHECK(saved.value().config.web_search_enabled == false);

  auto reloaded = templlm::win32::SettingsStore::load_from(file);
  REQUIRE(reloaded.is_ok());
  auto snap = reloaded.value().snapshot();
  REQUIRE(snap.is_ok());
  CHECK(snap.value().config.model == "qwen2.5:7b");
  CHECK(snap.value().config.thinking == true);

  std::filesystem::remove_all(dir);
}

TEST_CASE("win32 credential key validation rejects invalid inputs") {
  CHECK(templlm::core::validate_search_api_key("valid-key-123").is_ok());
  CHECK(templlm::core::validate_search_api_key("has space").is_err());
  CHECK(templlm::core::validate_search_api_key("line1\nline2").is_err());
  CHECK(templlm::core::validate_search_api_key(std::string(4097, 'a')).is_err());
  auto empty = templlm::core::validate_search_api_key("   ");
  REQUIRE(empty.is_ok());
  CHECK(!empty.value().has_value());
}

TEST_CASE("win32 GDI+ resize, PNG encode, and Base64 round-trip") {
  auto img = make_solid_image(2400, 1200, 200, 100, 50);
  const auto [sw, sh] = templlm::win32::compute_scaled_dimensions(img.width, img.height, 1920);
  CHECK(sw == 1920);
  CHECK(sh == 960);

  auto resized = templlm::win32::resize_bgra(img, 320, 160);
  REQUIRE(resized.is_ok());
  CHECK(resized.value().width == 320);
  CHECK(resized.value().height == 160);

  auto png = templlm::win32::encode_png_bytes(resized.value());
  REQUIRE(png.is_ok());
  REQUIRE(png.value().size() > 8);
  CHECK(png.value()[0] == 0x89);
  CHECK(png.value()[1] == 'P');
  CHECK(png.value()[2] == 'N');
  CHECK(png.value()[3] == 'G');

  const std::string b64 = templlm::core::base64::encode(png.value());
  auto decoded = templlm::core::base64::decode(b64);
  REQUIRE(decoded.is_ok());
  CHECK(decoded.value() == png.value());
}

TEST_CASE("Reply images decode PNGs and reject invalid or out-of-scope sources") {
  templlm::win32::GdiPlusSession session;
  REQUIRE(session.ok());
  templlm::win32::WinHttpClient http;
  templlm::core::CancellationToken cancel;
  const auto png = templlm::win32::encode_png_bytes(make_solid_image(120, 64, 40, 50, 60));
  REQUIRE(png.is_ok());
  const auto data = templlm::core::base64::encode(png.value());
  std::string text = "![result](data:image/png;base64," + data +
                     ")\n"
                     "![broken](data:image/png;base64,AAAA)\n"
                     "![private](https://127.0.0.1/image.png)";
  const auto images = templlm::ui::load_reply_images(text, http, cancel, {});
  CHECK(text.find("base64") == std::string::npos);
  REQUIRE(images.size() == 3);
  CHECK(images.at("reply-image:0") != nullptr);
  CHECK(images.at("reply-image:1") == nullptr);
  CHECK(images.at("https://127.0.0.1/image.png") == nullptr);

  const auto dir = std::filesystem::temp_directory_path() /
                   ("templlm-reply-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir / "allowed");
  const auto& result = images.at("reply-image:0");
  REQUIRE(result != nullptr);
  CHECK(result->extension == L".png");
  const auto dib = result->clipboard_dib();
  REQUIRE(dib.size() == sizeof(BITMAPV5HEADER) + 120 * 64 * 4);
  BITMAPV5HEADER header{};
  std::memcpy(&header, dib.data(), sizeof(header));
  CHECK(header.bV5Width == 120);
  CHECK(header.bV5Height == -64);
  CHECK(header.bV5BitCount == 32);
  CHECK(dib[sizeof(header)] == 40);
  CHECK(dib[sizeof(header) + 1] == 50);
  CHECK(dib[sizeof(header) + 2] == 60);
  CHECK(dib.back() == 255);
  CHECK_FALSE(result->save(dir / "result.exe"));
  REQUIRE(result->save(dir / "result.png"));
  {
    std::ifstream file(dir / "result.png", std::ios::binary);
    const std::vector<std::uint8_t> saved(std::istreambuf_iterator<char>(file), {});
    CHECK(saved == png.value());
  }
  std::string local = "![result](result.png)";
  CHECK(templlm::ui::load_reply_images(local, http, cancel, {dir}).at("result.png") != nullptr);
  const std::filesystem::path relative_root = "relative-" + dir.filename().string();
  REQUIRE(std::filesystem::create_directory(relative_root));
  REQUIRE(result->save(relative_root / "result.png"));
  CHECK(templlm::ui::load_reply_images(local, http, cancel, {relative_root}).at("result.png") !=
        nullptr);
  std::filesystem::remove(relative_root / "result.png");
  std::filesystem::remove(relative_root);
  local = "![outside](../result.png)";
  CHECK(
      templlm::ui::load_reply_images(local, http, cancel, {dir / "allowed"}).at("../result.png") ==
      nullptr);
  std::filesystem::remove(dir / "result.png");
  std::filesystem::remove(dir / "allowed");
  std::filesystem::remove(dir);
}

TEST_CASE("win32 OCR image preparation geometry matches TempLLM limits") {
  auto tiny = make_solid_image(100, 24, 255, 255, 255);
  auto tiny_prep = templlm::win32::prepare_ocr_image(tiny, 2048);
  REQUIRE(tiny_prep.is_ok());
  CHECK(tiny_prep.value().width == 150);
  CHECK(tiny_prep.value().height == 80);

  auto large = make_solid_image(3840, 2160, 0, 0, 0);
  auto large_prep = templlm::win32::prepare_ocr_image(large, 2048);
  REQUIRE(large_prep.is_ok());
  CHECK(large_prep.value().width == 2048);
  CHECK(large_prep.value().height == 1152);
}

TEST_CASE("win32 selection normalization and replacement validation") {
  auto [norm, trunc] = templlm::win32::normalize_selection_text("Hello world");
  CHECK(norm == "Hello world");
  CHECK(!trunc);

  const std::string huge(20005, 'a');
  auto [norm_huge, trunc_huge] = templlm::win32::normalize_selection_text(huge);
  CHECK(norm_huge.size() == templlm::win32::kMaxSelectionChars);
  CHECK(trunc_huge);

  CHECK(templlm::win32::validate_replacement_text("Valid\nline 2").is_ok());
  CHECK(templlm::win32::validate_replacement_text("   ").is_err());
  CHECK(templlm::win32::validate_replacement_text(std::string("bad\0text", 8)).is_err());
  CHECK(templlm::win32::validate_replacement_text(std::string(32001, 'x')).is_err());
  CHECK(templlm::win32::to_windows_crlf("a\nb\r\nc\rd") == "a\r\nb\r\nc\r\nd");
}

TEST_CASE("win32 WinHttpClient and OllamaProvider loopback integration") {
  REQUIRE(templlm::win32::WinHttpClient::verify_session_available());

  LoopbackHttpServer server;
  templlm::win32::WinHttpClient http;
  auto prov_res = templlm::win32::OllamaProvider::create(http, server.base_url());
  REQUIRE(prov_res.is_ok());
  auto& provider = prov_res.value();

  auto models = provider.list_models();
  REQUIRE(models.is_ok());
  REQUIRE(models.value().size() == 2);
  CHECK(models.value()[0].name == "llama3.2:latest");

  templlm::core::CancellationToken cancel;
  auto tools_ok = provider.supports_tools("qwen2.5:7b", cancel);
  REQUIRE(tools_ok.is_ok());
  CHECK(tools_ok.value() == true);

  auto vision_ok = provider.supports_vision("qwen2.5:7b", cancel);
  REQUIRE(vision_ok.is_ok());
  CHECK(vision_ok.value() == true);

  templlm::core::GenerationRequest req;
  req.model = "qwen2.5:7b";
  req.messages.push_back(
      {templlm::core::ChatRole::User, "hi", std::nullopt, {}, std::nullopt, std::nullopt});
  std::string streamed;
  auto reply = provider.stream_chat(req, cancel,
                                    [&](const templlm::core::GenerationEvent& ev) {
                                      if (ev.kind == templlm::core::GenerationEventKind::Delta)
                                        streamed.append(ev.text);
                                    },
                                    {});
  REQUIRE(reply.is_ok());
  CHECK(streamed == "Hello WinHTTP!");
  CHECK(reply.value().content == "Hello WinHTTP!");

  // Chunks are delivered as they arrive, not once the response (2 s here) is complete.
  templlm::core::HttpRequest drip_req;
  drip_req.url = server.base_url() + "/api/slow";
  const ULONGLONG drip_start = GetTickCount64();
  ULONGLONG first_chunk_ms = 0;
  auto drip_res = http.send_stream(drip_req, cancel, [&](std::string_view) {
    first_chunk_ms = GetTickCount64() - drip_start;
    return false;
  });
  CHECK(drip_res.is_ok());
  CHECK(first_chunk_ms > 0);
  CHECK(first_chunk_ms < 1000);

  // Cancellation aborts an in-flight slow HTTP stream promptly.
  templlm::core::CancellationToken slow_cancel;
  std::thread canceller([slow_cancel]() {
    Sleep(120);
    slow_cancel.cancel();
  });
  templlm::core::HttpRequest slow_req;
  slow_req.method = "GET";
  slow_req.url = server.base_url() + "/api/slow";
  slow_req.timeout_ms = 5000;
  auto slow_res = http.send_stream(slow_req, slow_cancel, [](std::string_view) { return true; });
  canceller.join();
  REQUIRE(slow_res.is_err());
  CHECK(slow_res.error().kind == templlm::core::HttpError::Kind::Cancelled);
}

TEST_CASE("win32 OpenAiProvider loopback SSE, JSON fallback, and Bearer auth integration") {
  REQUIRE(templlm::win32::WinHttpClient::verify_session_available());

  LoopbackHttpServer server;
  templlm::win32::WinHttpClient http;

  // Missing token fails with 401.
  auto unauth_prov = templlm::win32::OpenAiProvider::create(http, server.base_url() + "/v1");
  REQUIRE(unauth_prov.is_ok());
  auto unauth_models = unauth_prov.value().list_models();
  REQUIRE(unauth_models.is_err());
  CHECK(unauth_models.error().message.find("401") != std::string::npos);

  // Valid Bearer token lists models and streams SSE chat.
  auto prov_res =
      templlm::win32::OpenAiProvider::create(http, server.base_url() + "/v1/", "test-token");
  REQUIRE(prov_res.is_ok());
  auto& provider = prov_res.value();

  auto models = provider.list_models();
  REQUIRE(models.is_ok());
  REQUIRE(models.value().size() == 2u);
  CHECK(models.value()[0].name == "demo-model-1");

  templlm::core::CancellationToken cancel;
  templlm::core::GenerationRequest req;
  req.model = "demo-model-1";
  req.messages.push_back(
      {templlm::core::ChatRole::User, "hi", std::nullopt, {}, std::nullopt, std::nullopt});
  std::string streamed;
  auto reply = provider.stream_chat(req, cancel,
                                    [&](const templlm::core::GenerationEvent& ev) {
                                      if (ev.kind == templlm::core::GenerationEventKind::Delta)
                                        streamed.append(ev.text);
                                    },
                                    {});
  REQUIRE(reply.is_ok());
  CHECK(streamed == "Hello OpenAI!");
  CHECK(reply.value().content == "Hello OpenAI!");

  // Non-streaming JSON fallback endpoint works seamlessly too.
  auto json_prov = templlm::win32::OpenAiProvider::create(http, server.base_url() + "/v1-json");
  REQUIRE(json_prov.is_ok());
  std::string non_streamed;
  auto json_reply =
      json_prov.value().stream_chat(req, cancel,
                                    [&](const templlm::core::GenerationEvent& ev) {
                                      if (ev.kind == templlm::core::GenerationEventKind::Delta)
                                        non_streamed.append(ev.text);
                                    },
                                    {});
  REQUIRE(json_reply.is_ok());
  CHECK(non_streamed == "Non-stream OK");
  CHECK(json_reply.value().content == "Non-stream OK");
}

TEST_CASE("Popup selection follows the submitted turn across retries and close") {
  templlm::ui::PopupSelection selection;
  templlm::win32::CapturedSelection text;
  text.text = "first";
  selection.capture(text);
  selection.begin();
  selection.finish(false); // Provider failure or Stop.
  CHECK(selection.pending());
  REQUIRE(selection.current());
  CHECK(selection.current()->text == "first");
  selection.begin();
  selection.finish(true);
  selection.capture(text);
  CHECK_FALSE(selection.pending());
  selection.capture(text, true); // Explicit quick actions must target the original text again.
  CHECK(selection.pending());
  selection.begin();
  selection.finish(true);
  CHECK_FALSE(selection.pending());

  text.text = "second";
  selection.capture(text);
  selection.begin();
  text.text = "newer";
  selection.capture(text);
  selection.finish(true);
  CHECK(selection.pending());
  REQUIRE(selection.current());
  CHECK(selection.current()->text == "newer");
  selection.reset(); // Rejected attachment or closed popup.
  CHECK_FALSE(selection.pending());
  CHECK_FALSE(selection.current());
  selection.capture(text);
  CHECK(selection.pending());
  selection.begin();
  selection.reset();
  selection.finish(false);
  CHECK_FALSE(selection.pending());
  CHECK_FALSE(selection.current());
}

TEST_CASE("Chat keeps previous turns while preparing and streaming a follow-up") {
  HWND parent = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
  REQUIRE(parent != nullptr);
  {
    const templlm::ui::ResolvedTheme theme;
    templlm::ui::RichMarkdownView view;
    REQUIRE(view.create(parent, 1, 0, 0, 640, 100));
    view.set_assistant_label("Assistant");
    view.begin_turn("one\ntwo", theme);
    const int two_lines = view.content_height();
    view.clear();
    view.begin_turn("one\n\n  two", theme);
    CHECK(view.content_height() > two_lines);
    CHECK(view.plain_text().starts_with(L"You\none\n\n  two\n"));
    view.clear();
    view.begin_turn("**first**\nquestion", theme);
    CHECK(view.plain_text().starts_with(L"You\n**first**\nquestion\n"));
    view.set_markdown("First answer", {}, theme);
    const int first = view.content_height();
    REQUIRE(first > 0);
    view.begin_turn("Follow-up", theme);
    CHECK(view.plain_text().find(L"First answer\nYou\nFollow-up") != std::wstring_view::npos);
    CHECK(view.content_height() > first);
    view.set_markdown("Second", {}, theme);
    CHECK(view.content_height() > first);
    const int partial = view.content_height();
    view.set_markdown("Second answer", {}, theme);
    CHECK(view.content_height() == partial);
    const std::wstring transcript(view.plain_text());
    CHECK(transcript == L"You\n**first**\nquestion\nAssistant\nFirst "
                        L"answer\nYou\nFollow-up\nAssistant\nSecond answer\n");
    view.move(0, 0, 520, 100);
    CHECK(view.plain_text() == transcript);
    view.begin_turn("Third question", theme);
    view.set_plain_status("Stopped", theme.error_text, theme);
    CHECK(view.plain_text().starts_with(transcript));
    CHECK(view.plain_text().ends_with(L"Third question\nStopped\n"));
    view.clear();
    CHECK(view.plain_text().empty());
    CHECK(view.content_height() == 0);
    view.begin_turn("New session", theme);
    CHECK(view.plain_text().find(L"First answer") == std::wstring_view::npos);
  }
  DestroyWindow(parent);
}

TEST_CASE("Two chat views keep interleaved replies and close independently") {
  HWND parent = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
  REQUIRE(parent != nullptr);
  {
    const templlm::ui::ResolvedTheme theme;
    templlm::ui::RichMarkdownView a;
    REQUIRE(a.create(parent, 1, 0, 0, 320, 240));
    a.begin_turn("Question A", theme);
    a.set_markdown("First A", {}, theme);
    {
      templlm::ui::RichMarkdownView b;
      REQUIRE(b.create(parent, 2, 320, 0, 320, 240));
      CHECK(b.plain_text().empty());
      b.begin_turn("Question B", theme);
      a.begin_turn("Follow-up A", theme);
      b.set_markdown("Reply B", {}, theme);
      a.set_markdown("Second A", {}, theme);
      CHECK(b.plain_text().find(L"Reply B") != std::wstring_view::npos);
      CHECK(b.plain_text().find(L"First A") == std::wstring_view::npos);
    }
    CHECK(a.plain_text().find(L"First A") != std::wstring_view::npos);
    CHECK(a.plain_text().find(L"Second A") != std::wstring_view::npos);
    CHECK(a.plain_text().find(L"Reply B") == std::wstring_view::npos);
  }
  DestroyWindow(parent);
}

TEST_CASE("Inline math keeps the line height of the surrounding text") {
  HWND parent = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
  REQUIRE(parent != nullptr);
  {
    const templlm::ui::ResolvedTheme theme;
    templlm::ui::RichMarkdownView view;
    REQUIRE(view.create(parent, 1, 0, 0, 640, 480));

    view.set_markdown("one line", {}, theme);
    const int one_line = view.content_height();
    view.set_markdown("one\n\ntwo", {}, theme);
    const int line_step = view.content_height() - one_line;
    REQUIRE(line_step > 0);

    view.set_markdown(R"(bound $c \cdot \hat{A}_t$ when $r_t(\theta)$ grows)", {}, theme);
    CHECK(view.content_height() - one_line < line_step / 2);

    view.set_markdown("$x$", {}, theme);
    CHECK(view.content_height() == one_line);
  }
  DestroyWindow(parent);
}
