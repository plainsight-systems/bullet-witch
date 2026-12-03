#ifndef BW_DEVELOPMENT_CONSOLE_HPP
#define BW_DEVELOPMENT_CONSOLE_HPP

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

// Responsibility: development switches as console variables and commands
// (docs/architecture/source-layout.md, src/engine/development): an
// explicitly owned registry, and registrations that live as long as the
// object that declares them, each with a name, a default, help text, a
// type and a range. A tool's keys, its script's `set NAME VALUE` and
// `command NAME` lines and any later console reach one registry; runtime
// owners never look a name up: their owner reads a variable's value, or
// takes its change notification, and hands them ordinary typed options.
// Development builds only: a Release or MinSizeRel build has no registry
// (CMakeLists.txt, BW_DEVELOPMENT).
//
// Contract.
//   1. ConsoleRegistry is owned by its composition (no global, no static
//      registration): created into a unique_ptr, neither copied nor moved,
//      used from one thread, the main thread; nothing in it is
//      synchronized. It outlives every registration made in it.
//   2. Registration. AutoConsoleVariable<T>(registry, name, default, help,
//      range, on_change), T one of bool, std::int32_t and float, registers
//      a variable at `default`; AutoConsoleCommand(registry, name, help,
//      run) registers a command. The name and help are copied. failure()
//      is None when registered, else, with nothing registered:
//      InvalidName for a name that is empty or holds a space, tab or line
//      end; DuplicateName for a name the registry holds; OutOfRange for a
//      default outside the range; NotFinite for a float default that is
//      not finite. A registration that failed takes no edit (UnknownName)
//      and reads its default. Destroying a registration unregisters it,
//      dropping its pending edits; its name may then be registered again.
//   3. Ranges: a range's bounds are inclusive and either may be absent (no
//      bound); a float value must also be finite. bool has no range.
//   4. Edits. set(name, value) and set_text(name, text) queue an
//      assignment; command(name) queues a run. Each is checked when it is
//      made and fails by name, leaving the registry and its queue as they
//      were: UnknownName for a name not registered; WrongKind for a
//      command's name given to set or set_text, or a variable's given to
//      command; WrongType for a value of another type than the variable's;
//      OutOfRange; NotFinite; InvalidValue for text that does not spell a
//      value of the variable's type (bool: true, false, 1 or 0; int32: a
//      decimal integer in range of int32; float: a finite decimal number,
//      an exponent allowed), spelled by the whole text. Nothing queued is
//      visible before commit: value() reads the committed value.
//   5. commit(), the frame's command boundary, takes the queue in the
//      order it was made: every assignment takes effect, a later one to
//      the same variable over an earlier; then each variable whose value
//      changed is notified once (on_change with its new value), in the
//      order its first assignment was queued; then each queued command
//      runs once, in order. The queue is then empty: a command never runs
//      again at a later commit. An edit made from inside a notification or
//      a command is queued for the next commit.
//   6. value(name) is the committed value of a registered variable, none
//      otherwise; a registration's value() is its own. help(name) is its
//      help text, none for a name not registered.
//
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:978
// (RegisterConsoleVariable: name, default, help), 1121 (RegisterConsoleCommand), 1213
// (FindConsoleVariable, a lookup by name), 687 (SetOnChangedCallback: a change notification),
// 1964-1969 and 2028 (TAutoConsoleVariable: a scoped registration of name, default and help),
// 2278 (FAutoConsoleCommand), 2132-2134 (the NO_CVARS build, which has none of them).
// Omitted: the set-by precedence of the flags (63) and the render-thread copies
// (GetValueOnRenderThread, 2077-2096): the registry has one main-thread owner and no other
// writer or reader; the console text entry, the remote console, ini persistence and cheat
// flags: no caller in a development tool reaches them. Departure: registrations go into an
// owned registry, not a process-wide manager, and edits take effect at the caller's commit,
// not at once; a Release build removes the registry entirely, stricter than the source's
// shipping builds.
namespace bw::development {

enum class ConsoleError : std::uint8_t {
  None,
  InvalidName,
  DuplicateName,
  UnknownName,
  WrongKind,
  WrongType,
  OutOfRange,
  NotFinite,
  InvalidValue,
};

struct ConsoleFailure {
  ConsoleError error{ConsoleError::None};
  // The name concerned.
  std::string name{};
  [[nodiscard]] bool ok() const noexcept { return error == ConsoleError::None; }
};

using ConsoleValue = std::variant<bool, std::int32_t, float>;

// Contract 3.
template <class T> struct ConsoleRange {
  std::optional<T> min{};
  std::optional<T> max{};
};

class ConsoleRegistry {
public:
  [[nodiscard]] static std::unique_ptr<ConsoleRegistry> create();
  ConsoleRegistry(const ConsoleRegistry&) = delete;
  ConsoleRegistry& operator=(const ConsoleRegistry&) = delete;
  ConsoleRegistry(ConsoleRegistry&&) = delete;
  ConsoleRegistry& operator=(ConsoleRegistry&&) = delete;
  ~ConsoleRegistry();

  // Contract 4.
  [[nodiscard]] ConsoleFailure set(std::string_view name, const ConsoleValue& value);
  [[nodiscard]] ConsoleFailure set_text(std::string_view name, std::string_view text);
  [[nodiscard]] ConsoleFailure command(std::string_view name);
  // Contract 5.
  void commit();
  // Contract 6.
  [[nodiscard]] std::optional<ConsoleValue> value(std::string_view name) const;
  [[nodiscard]] std::optional<std::string> help(std::string_view name) const;

private:
  ConsoleRegistry();
  template <class T> friend class AutoConsoleVariable;
  friend class AutoConsoleCommand;
  struct State;
  std::unique_ptr<State> state_;
};

// Contract 2. Defined for bool, std::int32_t and float.
template <class T> class AutoConsoleVariable {
public:
  AutoConsoleVariable(ConsoleRegistry& registry, std::string_view name, T default_value,
                      std::string_view help, ConsoleRange<T> range = {},
                      std::function<void(T)> on_change = {});
  AutoConsoleVariable(const AutoConsoleVariable&) = delete;
  AutoConsoleVariable& operator=(const AutoConsoleVariable&) = delete;
  AutoConsoleVariable(AutoConsoleVariable&&) = delete;
  AutoConsoleVariable& operator=(AutoConsoleVariable&&) = delete;
  ~AutoConsoleVariable();

  [[nodiscard]] const ConsoleFailure& failure() const noexcept;
  [[nodiscard]] T value() const noexcept;

private:
  ConsoleRegistry* registry_{};
  std::uint32_t slot_{};
  ConsoleFailure failure_{};
  T default_value_{};
};

extern template class AutoConsoleVariable<bool>;
extern template class AutoConsoleVariable<std::int32_t>;
extern template class AutoConsoleVariable<float>;

// Contract 2.
class AutoConsoleCommand {
public:
  AutoConsoleCommand(ConsoleRegistry& registry, std::string_view name, std::string_view help,
                     std::function<void()> run);
  AutoConsoleCommand(const AutoConsoleCommand&) = delete;
  AutoConsoleCommand& operator=(const AutoConsoleCommand&) = delete;
  AutoConsoleCommand(AutoConsoleCommand&&) = delete;
  AutoConsoleCommand& operator=(AutoConsoleCommand&&) = delete;
  ~AutoConsoleCommand();

  [[nodiscard]] const ConsoleFailure& failure() const noexcept;

private:
  ConsoleRegistry* registry_{};
  std::uint32_t slot_{};
  ConsoleFailure failure_{};
};

} // namespace bw::development
#endif
