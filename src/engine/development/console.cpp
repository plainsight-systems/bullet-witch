// The console variable registry (bw/development/console.hpp).
#include "bw/development/console.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace bw::development {

// One registration's slot. Slots are never reused: a slot whose
// registration was destroyed stays dead, so a queued edit names its slot
// for good.
struct ConsoleRegistry::State {
  struct Entry {
    std::string name{};
    std::string help{};
    bool live{};
    bool command{};
    ConsoleValue value{};
    // Contract 3: the bounds, of the variable's type.
    std::optional<ConsoleValue> min{};
    std::optional<ConsoleValue> max{};
    std::function<void(const ConsoleValue&)> on_change{};
    std::function<void()> run{};
  };
  struct Edit {
    std::uint32_t slot{};
    bool run{};
    ConsoleValue value{};
  };
  std::vector<Entry> entries{};
  std::vector<Edit> queue{};

  [[nodiscard]] std::optional<std::uint32_t> find(std::string_view name) const {
    for (std::uint32_t slot = 0; slot < entries.size(); ++slot) {
      if (entries[slot].live && entries[slot].name == name) {
        return slot;
      }
    }
    return std::nullopt;
  }

  void unregister(std::uint32_t slot) {
    entries[slot].live = false;
    entries[slot].on_change = {};
    entries[slot].run = {};
    std::erase_if(queue, [slot](const Edit& edit) { return edit.slot == slot; });
  }
};

namespace {

// Contract 2: a name holds no blank or line end and is not empty.
bool valid_name(std::string_view name) {
  return !name.empty() && name.find_first_of(" \t\r\n") == std::string_view::npos;
}

bool finite(const ConsoleValue& value) {
  const float* number = std::get_if<float>(&value);
  return number == nullptr || std::isfinite(*number);
}

// Contract 3: inclusive bounds, either absent; bool has none.
bool in_range(const ConsoleValue& value, const std::optional<ConsoleValue>& min,
              const std::optional<ConsoleValue>& max) {
  return std::visit(
      [&min, &max](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
          return true;
        } else {
          return (!min.has_value() || std::get<T>(*min) <= v) &&
                 (!max.has_value() || v <= std::get<T>(*max));
        }
      },
      value);
}

// Contract 4: the whole text spells a value of `kind`'s type.
std::optional<ConsoleValue> parse_value(const ConsoleValue& kind, std::string_view text) {
  const char* first = text.data();
  const char* last = text.data() + text.size();
  if (std::holds_alternative<bool>(kind)) {
    if (text == "true" || text == "1") {
      return ConsoleValue{true};
    }
    if (text == "false" || text == "0") {
      return ConsoleValue{false};
    }
    return std::nullopt;
  }
  if (std::holds_alternative<std::int32_t>(kind)) {
    std::int32_t value = 0;
    const auto parsed = std::from_chars(first, last, value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != last) {
      return std::nullopt;
    }
    return ConsoleValue{value};
  }
  float value = 0.0F;
  const auto parsed = std::from_chars(first, last, value, std::chars_format::general);
  if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != last || !std::isfinite(value)) {
    return std::nullopt;
  }
  return ConsoleValue{value};
}

ConsoleFailure make_failure(ConsoleError error, std::string_view name) {
  return ConsoleFailure{error, std::string(name)};
}

} // namespace

ConsoleRegistry::ConsoleRegistry() : state_(std::make_unique<State>()) {}

ConsoleRegistry::~ConsoleRegistry() = default;

std::unique_ptr<ConsoleRegistry> ConsoleRegistry::create() {
  return std::unique_ptr<ConsoleRegistry>(new ConsoleRegistry());
}

// Contract 4: checked when made, queued for the commit.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:1213
// (a variable found by name).
// Departure: the source's Set takes effect at once; here it waits for commit (5).
ConsoleFailure ConsoleRegistry::set(std::string_view name, const ConsoleValue& value) {
  const std::optional<std::uint32_t> slot = state_->find(name);
  if (!slot.has_value()) {
    return make_failure(ConsoleError::UnknownName, name);
  }
  const State::Entry& entry = state_->entries[*slot];
  if (entry.command) {
    return make_failure(ConsoleError::WrongKind, name);
  }
  if (value.index() != entry.value.index()) {
    return make_failure(ConsoleError::WrongType, name);
  }
  if (!finite(value)) {
    return make_failure(ConsoleError::NotFinite, name);
  }
  if (!in_range(value, entry.min, entry.max)) {
    return make_failure(ConsoleError::OutOfRange, name);
  }
  state_->queue.push_back(State::Edit{*slot, false, value});
  return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
ConsoleFailure ConsoleRegistry::set_text(std::string_view name, std::string_view text) {
  const std::optional<std::uint32_t> slot = state_->find(name);
  if (!slot.has_value()) {
    return make_failure(ConsoleError::UnknownName, name);
  }
  const State::Entry& entry = state_->entries[*slot];
  if (entry.command) {
    return make_failure(ConsoleError::WrongKind, name);
  }
  const std::optional<ConsoleValue> value = parse_value(entry.value, text);
  if (!value.has_value()) {
    return make_failure(ConsoleError::InvalidValue, name);
  }
  return set(name, *value);
}

// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:1121
// (a command registered by name and run).
ConsoleFailure ConsoleRegistry::command(std::string_view name) {
  const std::optional<std::uint32_t> slot = state_->find(name);
  if (!slot.has_value()) {
    return make_failure(ConsoleError::UnknownName, name);
  }
  if (!state_->entries[*slot].command) {
    return make_failure(ConsoleError::WrongKind, name);
  }
  state_->queue.push_back(State::Edit{*slot, true, {}});
  return {};
}

// Contract 5: assignments in queue order, then one notification per
// changed variable in the order of its first assignment, then the
// commands. The queue is taken first, so an edit made from a notification
// or a command waits for the next commit.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:687
// (SetOnChangedCallback: a change notification).
// Departure: the source notifies at each set; here once per variable at the commit.
void ConsoleRegistry::commit() {
  std::vector<State::Edit> edits = std::move(state_->queue);
  state_->queue.clear();
  std::vector<std::pair<std::uint32_t, ConsoleValue>> before{};
  for (const State::Edit& edit : edits) {
    if (edit.run) {
      continue;
    }
    State::Entry& entry = state_->entries[edit.slot];
    const bool seen = std::any_of(before.begin(), before.end(),
                                  [&edit](const auto& first) { return first.first == edit.slot; });
    if (!seen) {
      before.emplace_back(edit.slot, entry.value);
    }
    entry.value = edit.value;
  }
  for (const auto& [slot, old] : before) {
    State::Entry& entry = state_->entries[slot];
    if (entry.live && entry.value != old && entry.on_change) {
      // Copied: a notification may register, which moves the entries.
      const ConsoleValue now = entry.value;
      const std::function<void(const ConsoleValue&)> change = entry.on_change;
      change(now);
    }
  }
  for (const State::Edit& edit : edits) {
    const State::Entry& entry = state_->entries[edit.slot];
    if (edit.run && entry.live && entry.run) {
      const std::function<void()> run = entry.run;
      run();
    }
  }
}

std::optional<ConsoleValue> ConsoleRegistry::value(std::string_view name) const {
  const std::optional<std::uint32_t> slot = state_->find(name);
  if (!slot.has_value() || state_->entries[*slot].command) {
    return std::nullopt;
  }
  return state_->entries[*slot].value;
}

std::optional<std::string> ConsoleRegistry::help(std::string_view name) const {
  const std::optional<std::uint32_t> slot = state_->find(name);
  if (!slot.has_value()) {
    return std::nullopt;
  }
  return state_->entries[*slot].help;
}

// Contract 2: a scoped registration of name, default and help.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:978,1964-1969,2028
template <class T>
AutoConsoleVariable<T>::AutoConsoleVariable(ConsoleRegistry& registry, std::string_view name,
                                            T default_value, std::string_view help,
                                            ConsoleRange<T> range, std::function<void(T)> on_change)
    : default_value_(default_value) {
  const ConsoleValue value{default_value};
  std::optional<ConsoleValue> min{};
  std::optional<ConsoleValue> max{};
  if constexpr (!std::is_same_v<T, bool>) {
    if (range.min.has_value()) {
      min = ConsoleValue{*range.min};
    }
    if (range.max.has_value()) {
      max = ConsoleValue{*range.max};
    }
  }
  ConsoleRegistry::State& state = *registry.state_;
  if (!valid_name(name)) {
    failure_ = make_failure(ConsoleError::InvalidName, name);
  } else if (state.find(name).has_value()) {
    failure_ = make_failure(ConsoleError::DuplicateName, name);
  } else if (!finite(value)) {
    failure_ = make_failure(ConsoleError::NotFinite, name);
  } else if (!in_range(value, min, max)) {
    failure_ = make_failure(ConsoleError::OutOfRange, name);
  }
  if (!failure_.ok()) {
    return;
  }
  registry_ = &registry;
  slot_ = static_cast<std::uint32_t>(state.entries.size());
  ConsoleRegistry::State::Entry entry{};
  entry.name = std::string(name);
  entry.help = std::string(help);
  entry.live = true;
  entry.value = value;
  entry.min = min;
  entry.max = max;
  if (on_change) {
    entry.on_change = [change = std::move(on_change)](const ConsoleValue& now) {
      change(std::get<T>(now));
    };
  }
  state.entries.push_back(std::move(entry));
}

template <class T> AutoConsoleVariable<T>::~AutoConsoleVariable() {
  if (registry_ != nullptr) {
    registry_->state_->unregister(slot_);
  }
}

template <class T> const ConsoleFailure& AutoConsoleVariable<T>::failure() const noexcept {
  return failure_;
}

template <class T> T AutoConsoleVariable<T>::value() const noexcept {
  if (registry_ == nullptr) {
    return default_value_;
  }
  // The slot holds a T from its registration; set refuses another type.
  const T* value = std::get_if<T>(&registry_->state_->entries[slot_].value);
  return value != nullptr ? *value : default_value_;
}

template class AutoConsoleVariable<bool>;
template class AutoConsoleVariable<std::int32_t>;
template class AutoConsoleVariable<float>;

// Contract 2.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:2278
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
AutoConsoleCommand::AutoConsoleCommand(ConsoleRegistry& registry, std::string_view name,
                                       std::string_view help, std::function<void()> run) {
  ConsoleRegistry::State& state = *registry.state_;
  if (!valid_name(name)) {
    failure_ = make_failure(ConsoleError::InvalidName, name);
    return;
  }
  if (state.find(name).has_value()) {
    failure_ = make_failure(ConsoleError::DuplicateName, name);
    return;
  }
  registry_ = &registry;
  slot_ = static_cast<std::uint32_t>(state.entries.size());
  ConsoleRegistry::State::Entry entry{};
  entry.name = std::string(name);
  entry.help = std::string(help);
  entry.live = true;
  entry.command = true;
  entry.run = std::move(run);
  state.entries.push_back(std::move(entry));
}

AutoConsoleCommand::~AutoConsoleCommand() {
  if (registry_ != nullptr) {
    registry_->state_->unregister(slot_);
  }
}

const ConsoleFailure& AutoConsoleCommand::failure() const noexcept { return failure_; }

} // namespace bw::development
