#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/decoder.hpp"

namespace frame_extractor::detail {

void writeTiff(const std::filesystem::path& path, const cv::Mat& bgr,
               ImageFormat format, std::optional<HdrColor> source_hdr);

}  // namespace frame_extractor::detail
