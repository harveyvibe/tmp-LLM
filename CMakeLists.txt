cmake_minimum_required(VERSION 3.20)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" TEMPLLM_VERSION_RAW)
string(STRIP "${TEMPLLM_VERSION_RAW}" TEMPLLM_VERSION)

project(templlm VERSION ${TEMPLLM_VERSION} LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "TempLLM C++ targets Windows only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TEMPLLM_BUILD_APP "Build the native Windows GUI application" ON)
option(TEMPLLM_BUILD_TESTS "Build unit and integration tests" ON)
option(TEMPLLM_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

include(cmake/CompilerWarnings.cmake)

# Generate embedded prompt header from prompts/*.md.
set(TEMPLLM_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(TEMPLLM_PROMPTS_HEADER "${TEMPLLM_GENERATED_DIR}/embedded_prompts.hpp")
file(GLOB_RECURSE TEMPLLM_PROMPT_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/prompts/*.md"
)

add_custom_command(
  OUTPUT "${TEMPLLM_PROMPTS_HEADER}"
  COMMAND "${CMAKE_COMMAND}"
    -DPROMPT_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/prompts
    -DPROMPT_OUTPUT_FILE=${TEMPLLM_PROMPTS_HEADER}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GeneratePrompts.cmake"
  DEPENDS ${TEMPLLM_PROMPT_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GeneratePrompts.cmake"
  COMMENT "Embedding prompt templates into embedded_prompts.hpp"
  VERBATIM
)

add_custom_target(templlm_generate_prompts DEPENDS "${TEMPLLM_PROMPTS_HEADER}")

# Global Windows definitions.
add_compile_definitions(
  WIN32_LEAN_AND_MEAN
  NOMINMAX
  UNICODE
  _UNICODE
  _WIN32_WINNT=0x0A00
)

# Cross-platform core library.
add_library(templlm_core STATIC
  src/core/utf8.cpp
  src/core/base64.cpp
  src/core/url.cpp
  src/core/templates.cpp
  src/core/appearance.cpp
  src/core/settings.cpp
  src/core/prompt.cpp
  src/core/attachments.cpp
  src/core/conversation.cpp
  src/core/timing.cpp
  src/core/research.cpp
  src/core/webpage.cpp
  src/core/ollama_protocol.cpp
  src/core/openai_protocol.cpp
  src/core/agent.cpp
  src/core/acp.cpp
  src/core/popup_position.cpp
  src/core/markdown.cpp
  src/core/latex.cpp
  src/core/text_edit.cpp
)
add_dependencies(templlm_core templlm_generate_prompts)
target_include_directories(templlm_core
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TEMPLLM_GENERATED_DIR}"
)
target_include_directories(templlm_core SYSTEM
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)
target_compile_definitions(templlm_core
  PUBLIC
    TEMPLLM_VERSION_STR="${PROJECT_VERSION}"
    TEMPLLM_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    TEMPLLM_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    TEMPLLM_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)
templlm_set_warnings(templlm_core)

# Windows native platform layer.
if(TEMPLLM_BUILD_APP)
  add_library(templlm_win32 STATIC
    src/win32/win_utils.cpp
    src/win32/winhttp_client.cpp
    src/win32/credentials.cpp
    src/win32/settings_store.cpp
    src/win32/autostart.cpp
    src/win32/single_instance.cpp
    src/win32/hotkeys.cpp
    src/win32/selection_capture.cpp
    src/win32/selection_replacement.cpp
    src/win32/screen_capture.cpp
    src/win32/window_capture.cpp
    src/win32/windows_ocr.cpp
    src/win32/ollama_provider.cpp
    src/win32/openai_provider.cpp
    src/win32/antigravity_provider.cpp
    src/win32/capture_input.cpp
  )
  target_link_libraries(templlm_win32
    PUBLIC
      templlm_core
      user32
      gdi32
      gdiplus
      comctl32
      comdlg32
      dwmapi
      shell32
      ole32
      oleaut32
      oleacc
      uuid
      winhttp
      advapi32
      crypt32
      ws2_32
      uxtheme
      shlwapi
      version
      msimg32
      runtimeobject
  )
  templlm_set_warnings(templlm_win32)

  # Native Win32 UI executable.
  add_executable(templlm WIN32
    src/ui/theme.cpp
    src/ui/tray_icon.cpp
    src/ui/rich_markdown.cpp
    src/ui/reply_images.cpp
    src/ui/image_viewer.cpp
    src/ui/region_overlay.cpp
    src/ui/window_picker.cpp
    src/ui/settings_dialog.cpp
    src/ui/popup_window.cpp
    src/ui/app.cpp
    src/main.cpp
    src/resources/templlm.rc
  )
  target_include_directories(templlm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/resources")
  set_target_properties(templlm PROPERTIES OUTPUT_NAME TempLLM)
  target_link_libraries(templlm PRIVATE templlm_win32)
  templlm_set_warnings(templlm)

  if(MINGW)
    target_link_options(templlm PRIVATE
      -static
      -static-libgcc
      -static-libstdc++
      $<$<CONFIG:Release>:-s>
    )
  elseif(MSVC)
    target_link_options(templlm PRIVATE /SUBSYSTEM:WINDOWS /MANIFEST:NO)
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
      target_compile_options(templlm PRIVATE /O2 /GL)
      target_link_options(templlm PRIVATE /LTCG)
    endif()
  endif()
endif()

# Tests via CTest + doctest.
if(TEMPLLM_BUILD_TESTS)
  enable_testing()

  add_executable(templlm_core_tests
    tests/test_main.cpp
    tests/test_templates.cpp
    tests/test_settings.cpp
    tests/test_prompt.cpp
    tests/test_conversation.cpp
    tests/test_attachments.cpp
    tests/test_research_webpage.cpp
    tests/test_agent.cpp
    tests/test_acp.cpp
    tests/test_ollama_protocol.cpp
    tests/test_openai_protocol.cpp
    tests/test_popup_position_markdown.cpp
    tests/test_latex_text_edit.cpp
  )
  target_link_libraries(templlm_core_tests PRIVATE templlm_core)
  target_compile_definitions(templlm_core_tests PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
  templlm_set_warnings(templlm_core_tests)
  add_test(NAME templlm_core_tests COMMAND templlm_core_tests)

  if(TEMPLLM_BUILD_APP)
    add_executable(templlm_win32_tests
      src/ui/theme.cpp
      src/ui/rich_markdown.cpp
      src/ui/reply_images.cpp
      src/ui/image_viewer.cpp
      tests/test_main.cpp
      tests/test_win32_smoke.cpp
    )
    target_link_libraries(templlm_win32_tests PRIVATE templlm_win32)
    target_compile_definitions(templlm_win32_tests PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
    templlm_set_warnings(templlm_win32_tests)
    if(MINGW)
      target_link_options(templlm_win32_tests PRIVATE
        -static
        -static-libgcc
        -static-libstdc++
      )
    endif()
    add_test(NAME templlm_win32_tests COMMAND templlm_win32_tests)
  endif()
endif()
