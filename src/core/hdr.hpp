#pragma once

#include "frame_extractor/decoder.hpp"

extern "C" {
#include <libavutil/pixfmt.h>
}

namespace frame_extractor::detail {

[[nodiscard]] std::optional<HdrColor> hdrColor(
    AVColorTransferCharacteristic transfer,
    AVColorPrimaries primaries);

[[nodiscard]] cv::Mat toneMapHable(const cv::Mat& bgr16, HdrColor color);

}  // namespace frame_extractor::detail
