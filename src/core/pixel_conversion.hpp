#pragma once

#include <opencv2/core.hpp>

#include <optional>

struct AVFrame;

namespace frame_extractor::detail {

enum class BgrTarget { sdr8, sdr16, hdr16 };

cv::Mat applyDisplayRotation(cv::Mat image, int rotation_degrees);
std::optional<cv::Mat> convertNativeLumaWithOpenCv(
    const AVFrame& frame, cv::Size destination_size);
cv::Mat convertToBgrOnce(
    const AVFrame& frame, cv::Size destination_size, int scaling_flags,
    BgrTarget target = BgrTarget::sdr8);

}  // namespace frame_extractor::detail
