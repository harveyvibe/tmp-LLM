#pragma once

#include "core/settings.hpp"
#include "ui/theme.hpp"

#include "win32/settings_store.hpp"

#include <functional>

namespace templlm::ui {

bool focus_existing_settings();

// Opens a modal 4-tab Settings dialog (General, Context, Shortcuts, Appearance).
// Persists changes atomically via SettingsStore and invokes on_saved when settings change.
void show_settings_dialog_modal(HWND owner, win32::SettingsStore& store, const ResolvedTheme& theme,
                                const std::function<void(const core::SettingsSnapshot&)>& on_saved);

} // namespace templlm::ui
