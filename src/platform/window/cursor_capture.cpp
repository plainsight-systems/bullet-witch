// The cursor capture policy (cursor_capture.hpp).
#include "bw/platform/window/cursor_capture.hpp"

namespace bw::platform {

// Contract 2.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:692-723
// Omitted: the source's check for a game world with a local player (744-751); the host decides
// which presses it offers.
void CursorCapturePolicy::press(MouseButton button, bool inside) noexcept {
  held_ = static_cast<std::uint8_t>(held_ | mouse_button_bit(button));
  if (focused_ && inside && !latched_ && !closed_) {
    // Contract 8: the press that takes a permanent capture is not the
    // game's.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:696-698
    if (mode_ == CaptureMode::Permanently && !captured_) {
      consumed_ = static_cast<std::uint8_t>(consumed_ | mouse_button_bit(button));
    }
    wanted_ = true;
  }
}

// Contract 3.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:817-868
void CursorCapturePolicy::release(MouseButton button) noexcept {
  const std::uint8_t bit = mouse_button_bit(button);
  if ((held_ & bit) == 0U) {
    return;
  }
  held_ = static_cast<std::uint8_t>(held_ & ~bit);
  if (held_ == 0U) {
    // Contract 8: a permanent capture outlasts the buttons.
    wanted_ = wanted_ && mode_ == CaptureMode::Permanently;
    latched_ = false;
  }
}

// Contract 4: this policy's own release rule, with no source.
void CursorCapturePolicy::escape() noexcept {
  wanted_ = false;
  if (held_ != 0U) {
    latched_ = true;
  }
}

// Contract 5; contract 8: the first focus of a permanent policy captures.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:1419-1436
// Departure: the source's later focus returns capture too (1498-1511); here only the first.
void CursorCapturePolicy::focus(bool focused) noexcept {
  focused_ = focused;
  if (!focused) {
    wanted_ = false;
    held_ = 0U;
    latched_ = false;
    consumed_ = 0U;
    return;
  }
  if (mode_ == CaptureMode::Permanently && !focused_once_ && !closed_) {
    wanted_ = true;
  }
  focused_once_ = true;
}

// Contract 6.
void CursorCapturePolicy::closing() noexcept {
  closed_ = true;
  wanted_ = false;
}

// Contract 7.
void CursorCapturePolicy::actual(bool captured) noexcept { captured_ = captured; }

bool CursorCapturePolicy::wanted() const noexcept { return wanted_; }

bool CursorCapturePolicy::latched() const noexcept { return latched_; }

CaptureRequest CursorCapturePolicy::request() const noexcept {
  if (wanted_ && !captured_) {
    return CaptureRequest::Capture;
  }
  if (!wanted_ && captured_) {
    return CaptureRequest::Release;
  }
  return CaptureRequest::None;
}

// Contract 8.
bool CursorCapturePolicy::consume_press(MouseButton button) noexcept {
  const std::uint8_t bit = mouse_button_bit(button);
  if ((consumed_ & bit) == 0U) {
    return false;
  }
  consumed_ = static_cast<std::uint8_t>(consumed_ & ~bit);
  return true;
}

} // namespace bw::platform
