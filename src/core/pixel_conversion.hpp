#pragma once

#include <opencv2/core.hpp>

#include <optional>

struct AVFrame;

namespace frame_extractor::detail {

std::optional<cv::Mat> convertNativeLumaWithOpenCv(
    const AVFrame& frame, cv::Size destination_size);
cv::Mat convertToBgrOnce(
    const AVFrame& frame, cv::Size destination_size, int scaling_flags,
    bool preserve_hdr = false, bool high_depth = false);

}  // namespace frame_extractor::detail
