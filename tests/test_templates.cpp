#include "core/templates.hpp"

#include <array>
#include <doctest/doctest.h>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace templlm::core::templates;

namespace {

std::vector<Binding> bindings_for(TemplateId id) {
  switch (id) {
  case TemplateId::RuntimeContext:
    return {{"capabilities", "Search is ready."}, {"clock_context", "UTC 2026-01-01"}};
  case TemplateId::Clock:
    return {{"utc_time", "2026-01-01T00:00:00Z"}, {"local_time", "2026-01-01T00:00:00+00:00"}};
  case TemplateId::AttachedFiles:
    return {{"files", R"([{"fileId":"file-1","name":"notes.md"}])"}};
  case TemplateId::Research:
    return {{"instruction", "Check the latest specification."}};
  default:
    return {};
  }
}

} // namespace

TEST_CASE("All 17 templates have unique names and render cleanly") {
  const auto catalog = all();
  REQUIRE(catalog.size() == 17u);

  std::set<std::string_view> names;
  for (const auto& tpl : catalog) {
    CHECK(!tpl.name.empty());
    CHECK(names.insert(tpl.name).second);
    CHECK(get(tpl.id).name == tpl.name);

    const auto bindings = bindings_for(tpl.id);
    const auto rendered = render(tpl.id, bindings);
    REQUIRE(rendered.is_ok());
    CHECK(!rendered.value().empty());
    CHECK(rendered.value().find("{{") == std::string::npos);
  }
}

TEST_CASE("Template render performs single-pass literal substitution") {
  const Template tpl{TemplateId::Research, "test/single-pass",
                     "Query: {{instruction}} | Tail: {{suffix}}"};
  const std::array<Binding, 2> bindings = {{
      {"instruction", "explain {{suffix}} literally"},
      {"suffix", "DONE"},
  }};
  const auto res = render(tpl, bindings);
  REQUIRE(res.is_ok());
  CHECK(res.value() == "Query: explain {{suffix}} literally | Tail: DONE");

  const Template nested{TemplateId::Research, "test/no-recurse", "Input={{instruction}}"};
  const std::array<Binding, 1> nested_bindings = {{{"instruction", "{{missing_key}}"}}};
  const auto nested_res = render(nested, nested_bindings);
  REQUIRE(nested_res.is_ok());
  CHECK(nested_res.value() == "Input={{missing_key}}");
}

TEST_CASE("Template normalization converts CRLF and trims trailing newlines only") {
  const Template tpl{TemplateId::Assistant, "test/normalize",
                     "  \nLeading line\r\nLine {{val}}\r\n\r\n"};
  const std::array<Binding, 1> bindings = {{{"val", "2"}}};
  const auto res = render(tpl, bindings);
  REQUIRE(res.is_ok());
  CHECK(res.value() == "  \nLeading line\nLine 2");

  const std::string attached = text(TemplateId::AttachedFiles);
  REQUIRE(!attached.empty());
  CHECK(attached.front() == '\n');
  CHECK(attached.back() != '\n');
  CHECK(attached.find('\r') == std::string::npos);

  const std::string tool_loop = text(TemplateId::ToolLoop);
  REQUIRE(!tool_loop.empty());
  CHECK(tool_loop.front() == ' ');
  CHECK(tool_loop.back() != '\n');
}

TEST_CASE("runtime_marker returns exact first line of runtime-context template") {
  CHECK(runtime_marker() == "TempLLM runtime capabilities (trusted application state):");
  CHECK(text(TemplateId::RuntimeContext).starts_with(runtime_marker()));
}

TEST_CASE("Template render reports MissingValue and UnclosedPlaceholder errors") {
  const auto missing = render(TemplateId::Clock, {});
  REQUIRE(missing.is_err());
  CHECK(missing.error().kind == RenderError::Kind::MissingValue);
  CHECK(missing.error().template_name == "clock");
  CHECK(missing.error().key == "utc_time");
  CHECK(missing.error().message().find("utc_time") != std::string::npos);

  const std::array<Binding, 1> partial = {{{"utc_time", "2026-01-01T00:00:00Z"}}};
  const auto missing_second = render(TemplateId::Clock, partial);
  REQUIRE(missing_second.is_err());
  CHECK(missing_second.error().kind == RenderError::Kind::MissingValue);
  CHECK(missing_second.error().key == "local_time");

  const Template broken{TemplateId::Assistant, "test/broken", "Hello {{name"};
  const auto unclosed = render(broken, {});
  REQUIRE(unclosed.is_err());
  CHECK(unclosed.error().kind == RenderError::Kind::UnclosedPlaceholder);
  CHECK(unclosed.error().template_name == "test/broken");
  CHECK(unclosed.error().message().find("Unclosed") != std::string::npos);
}
