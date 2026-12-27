#pragma once

#include <opencv2/core.hpp>

extern "C" {
#include <libavfilter/avfilter.h>
}

#include <memory>

namespace frame_extractor::detail {

// Each 2x bilinear stage averages four luma samples. P010's six unused low
// bits preserve three stages of fractional precision. For NV12 a second
// rounding could change motion scores, so only one stage is eligible.
[[nodiscard]] inline int cudaScaleStages(cv::Size input, cv::Size target, AVPixelFormat format) {
  const int limit = format == AV_PIX_FMT_P010 ? 3 : format == AV_PIX_FMT_NV12 ? 1 : 0;
  if (target.empty() || target.width % 2 || target.height % 2) {
    return 0;
  }
  for (int stage = 1; stage <= limit; ++stage) {
    if (input.width % 2 || input.height % 2) {
      break;
    }
    input = {input.width / 2, input.height / 2};
    if (input == target) {
      return stage;
    }
  }
  return 0;
}

class CudaAnalysis {
 public:
  [[nodiscard]] bool matches(const AVFrame& frame, cv::Size target) const;
  [[nodiscard]] bool configure(const AVFrame& frame, cv::Size target, AVRational time_base);
  [[nodiscard]] bool scale(AVFrame& input, AVFrame& output);

 private:
  struct ReleaseGraph {
    void operator()(AVFilterGraph* graph) const { avfilter_graph_free(&graph); }
  };
  std::unique_ptr<AVFilterGraph, ReleaseGraph> graph_;
  AVFilterContext* source_{};
  AVFilterContext* sink_{};
  const void* frames_context_{};
  cv::Size input_size_{};
  cv::Size target_{};
  AVPixelFormat format_{AV_PIX_FMT_NONE};
};

}  // namespace frame_extractor::detail
