#ifndef BW_CONTENT_CONVERTER_AUTHORED_HPP
#define BW_CONTENT_CONVERTER_AUTHORED_HPP

#include <span>
#include <string_view>

// Responsibility: the descriptions under tools/content_converter/authored/,
// compiled into the converter (conversion.hpp, "Authored descriptions").
// Private to the tool; the definition is generated at build time by
// embed_authored.cmake from the files themselves.
namespace bw::content_converter {

struct AuthoredDescription {
  // The path under the authored directory, '/' separated.
  std::string_view path{};
  std::string_view text{};
};

// Every description, in path order.
[[nodiscard]] std::span<const AuthoredDescription> authored_descriptions() noexcept;

} // namespace bw::content_converter

#endif
