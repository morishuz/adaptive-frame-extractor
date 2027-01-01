#pragma once

#include "frame_extractor/detail/path.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace frame_extractor::gui {

[[nodiscard]] std::filesystem::path applicationDataDirectory();
[[nodiscard]] std::filesystem::path applicationResourceDirectory();
using detail::pathFromUtf8;
using detail::pathToUtf8;
[[nodiscard]] std::string pathToFileUrl(const std::filesystem::path& path);
[[nodiscard]] bool openPath(
    const std::filesystem::path& path,
    std::string& error);

}  // namespace frame_extractor::gui
