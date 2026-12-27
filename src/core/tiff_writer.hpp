#pragma once

#include "frame_extractor/decoder.hpp"

namespace frame_extractor::detail {

void writeTiff(const std::filesystem::path& path, const cv::Mat& bgr, std::optional<HdrColor> hdr);

}  // namespace frame_extractor::detail
