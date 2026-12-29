#pragma once

#include "frame_extractor/decoder.hpp"
#include <vector>

extern "C" {
#include <libavutil/pixfmt.h>
}

namespace frame_extractor::detail {

[[nodiscard]] std::optional<HdrColor> hdrColor(
    AVColorTransferCharacteristic transfer,
    AVColorPrimaries primaries);

[[nodiscard]] const std::vector<float>& linearTable(HdrColor color);

enum class ToneMapTarget { srgb8, srgb16, bt709Video };

[[nodiscard]] cv::Mat toneMapHable(const cv::Mat& bgr16, HdrColor color, ToneMapTarget target);

}  // namespace frame_extractor::detail
