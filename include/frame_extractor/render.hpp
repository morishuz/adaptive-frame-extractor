#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/decoder.hpp"

namespace frame_extractor {

// A bounded image independent of the decoder. HDR samples stay in their
// original transfer until the preview is displayed.
struct PreviewFrame {
  cv::Mat pixels;
  std::optional<HdrColor> hdr;

  [[nodiscard]] cv::Mat displayBgr() const;
};

[[nodiscard]] PreviewFrame renderPreview(
    const DecodedFrame& frame, cv::Size bounds = {960, 540});
[[nodiscard]] cv::Mat resizeToFit(const cv::Mat& image, cv::Size bounds);

struct RenderedStill {
  cv::Mat bgr;
  std::optional<HdrColor> source_hdr;
};

[[nodiscard]] RenderedStill renderStill(const DecodedFrame& frame, const OutputConfig& output);
[[nodiscard]] cv::Mat renderSdrVideo(const DecodedFrame& frame);

}  // namespace frame_extractor
