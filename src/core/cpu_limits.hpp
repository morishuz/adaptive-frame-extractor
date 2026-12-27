#pragma once

#include <filesystem>
#include <istream>

namespace frame_extractor::detail {

int linuxCpuLimit(int host, int affinity, const std::filesystem::path& root,
                  std::istream& membership);

}  // namespace frame_extractor::detail
