#ifndef BW_PLATFORM_WINDOW_CURSOR_CAPTURE_HPP
#define BW_PLATFORM_WINDOW_CURSOR_CAPTURE_HPP

#include "bw/platform/window/window.hpp"

#include <cstdint>

// Responsibility: a host's cursor capture policy, capture during a mouse
// button press or permanent capture (8), as a pure value (bw/platform/window/window.hpp, Capture:
// the window captures and releases when asked and releases by itself on
// focus loss, but never decides to capture). The host feeds it the window's
// events and the window's actual capture state and asks it each frame what
// to ask the window; the window's set_cursor_captured stays the only
// capture call. No OS call, clock or global is read.
//
// Contract.
//   1. A new policy wants no capture, holds no button, is not latched and
//      takes the window as focused only after focus(true).
//   2. press(button, inside): a press of `button` while the window is
//      focused and the pointer is inside the viewport (`inside`) wants
//      capture, unless the release latch (4) holds. The button is held
//      from its press to its release, whether or not the press wanted
//      capture.
//   3. release(button): the button is no longer held; when it was the last
//      held button the policy stops wanting capture and the latch (4)
//      clears. A release of a button not held changes nothing.
//   4. escape(): stops wanting capture. When a button is held, the release
//      latch is set: no press wants capture again until every button has
//      been released and a fresh press arrives. latched() says whether it
//      holds; while it does the host takes no drag or look motion.
//   5. focus(focused): losing focus stops wanting capture, forgets every
//      held button and clears the latch; gaining focus changes nothing
//      else: focus returning never wants capture by itself.
//   6. closing(): stops wanting capture for good; no later press wants it.
//   7. The desired state (wanted()) and the window's actual one are kept
//      apart: actual(captured) takes what set_cursor_captured returned or
//      cursor_captured() reads. request() is what to ask the window now:
//      Capture while capture is wanted and the window is not captured,
//      Release while it is not wanted and the window is captured, None
//      otherwise. So a capture the OS refused is asked again only while it
//      is still wanted, and a release the OS has not yet made is asked
//      again without ever making a capture wanted.
//   8. Modes. A policy is made in CaptureMode::DuringMouseDown (the
//      default: 2 to 7 as written) or CaptureMode::Permanently, a game's
//      form: the first focus(true) a policy is given wants capture (the
//      game takes the mouse at launch); a press as in 2 wants capture, and
//      a release (3) does not stop wanting it, so the capture holds with
//      no button held; Escape (4), focus loss (5) and closing (6) stop
//      wanting it as written, and focus returning never wants it: only a
//      fresh press does. consume_press(button) is true once for the press
//      of `button` that made capture wanted while the window was not
//      captured (actual(false)), so the host keeps that press from the
//      game; false otherwise and always in DuringMouseDown.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Engine/EngineBaseTypes.h:40-52
// (EMouseCaptureMode::CaptureDuringMouseDown: capture on a press, release on the button up).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:692-723 (the press in the
// viewport takes the capture), 817-868 (the release only once no left, middle or right button
// is still held).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/PlayerController.cpp:6398-6414 (a game-and-UI input mode
// releases the capture and uses capture during mouse down).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Engine/EngineBaseTypes.h:45 (CapturePermanently: capture
// when the viewport is clicked and consume that press);
// Engine/Source/Runtime/Engine/Private/PlayerController.cpp:6439-6450 (the game-only input mode
// uses it); Engine/Source/Runtime/Engine/Private/Slate/SceneViewport.cpp:696-698 (the capturing
// press is not given to the game), 712-722 (a press in the viewport captures),
// 1419-1436 (the game viewport receiving focus captures: the launch capture).
// Departure: the source captures again when the window is activated from the keyboard
// (SceneViewport.cpp:1498-1511); here focus returning waits for a press in every case.
// Departure: Escape releasing, and its latch until every button is up and a fresh press
// arrives, are this policy's own safety rules; the source's editor release binding is
// Shift+F1. The source's capture on a press also requires a game world with a local player
// (SceneViewport.cpp:744-751); here the host decides which presses it offers.
namespace bw::platform {

enum class CaptureRequest : std::uint8_t { None, Capture, Release };

// Contract 8.
enum class CaptureMode : std::uint8_t { DuringMouseDown, Permanently };

class CursorCapturePolicy {
public:
  // Contracts 1 and 8.
  explicit CursorCapturePolicy(CaptureMode mode = CaptureMode::DuringMouseDown) noexcept
      : mode_(mode) {}
  // Contract 2.
  void press(MouseButton button, bool inside) noexcept;
  // Contract 3.
  void release(MouseButton button) noexcept;
  // Contract 4.
  void escape() noexcept;
  // Contract 5.
  void focus(bool focused) noexcept;
  // Contract 6.
  void closing() noexcept;
  // Contract 7.
  void actual(bool captured) noexcept;
  [[nodiscard]] bool wanted() const noexcept;
  [[nodiscard]] bool latched() const noexcept;
  [[nodiscard]] CaptureRequest request() const noexcept;
  // Contract 8.
  [[nodiscard]] bool consume_press(MouseButton button) noexcept;

private:
  CaptureMode mode_;
  // The held buttons as mouse_button_bit bits.
  std::uint8_t held_{};
  bool wanted_{};
  bool latched_{};
  bool focused_{};
  bool closed_{};
  bool captured_{};
  // Contract 8: whether a focus(true) has been given; the presses to
  // consume, as mouse_button_bit bits.
  bool focused_once_{};
  std::uint8_t consumed_{};
};

} // namespace bw::platform
#endif
