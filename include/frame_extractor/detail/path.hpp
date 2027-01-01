#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace frame_extractor::detail {

[[nodiscard]] inline std::filesystem::path pathFromUtf8(std::string_view path) {
  if (path.empty()) {
    return {};
  }
  const auto* begin = reinterpret_cast<const char8_t*>(path.data());
  return std::filesystem::path{std::u8string{begin, begin + path.size()}};
}

[[nodiscard]] inline std::string pathToUtf8(const std::filesystem::path& path) {
  const auto encoded = path.u8string();
  if (encoded.empty()) {
    return {};
  }
  return {reinterpret_cast<const char*>(encoded.data()), encoded.size()};
}

}  // namespace frame_extractor::detail
