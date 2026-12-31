#pragma once

#include "win32/selection_capture.hpp"

#include <optional>

namespace templlm::ui {

// A capture can change while an earlier request is still streaming.
class PopupSelection {
public:
  void capture(const win32::CapturedSelection& selection, bool quick_action = false) {
    if (quick_action || !current_ || current_->text != selection.text)
      state_ = State::Pending;
    current_ = selection;
  }

  [[nodiscard]] const std::optional<win32::CapturedSelection>& current() const { return current_; }
  [[nodiscard]] bool pending() const { return state_ == State::Pending; }

  void begin() {
    if (pending())
      state_ = State::Submitted;
  }

  void finish(bool committed) {
    if (state_ == State::Submitted)
      state_ = committed ? State::Committed : State::Pending;
  }

  void reset() {
    current_.reset();
    state_ = State::Empty;
  }

private:
  enum class State { Empty, Pending, Submitted, Committed };
  State state_ = State::Empty;
  std::optional<win32::CapturedSelection> current_;
};

} // namespace templlm::ui
