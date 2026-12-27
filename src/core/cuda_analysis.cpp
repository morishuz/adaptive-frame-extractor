#include "cuda_analysis.hpp"

extern "C" {
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

#include <string>

namespace frame_extractor::detail {

bool CudaAnalysis::matches(const AVFrame& frame, cv::Size target) const {
  return graph_ && frame.hw_frames_ctx && frame.hw_frames_ctx->data == frames_context_
      && input_size_ == cv::Size{frame.width, frame.height} && target_ == target;
}

bool CudaAnalysis::configure(const AVFrame& frame, cv::Size target, AVRational time_base) {
  if (frame.format != AV_PIX_FMT_CUDA || !frame.hw_frames_ctx) {
    return false;
  }
  const auto* context = reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data);
  format_ = context->sw_format;
  input_size_ = {frame.width, frame.height};
  target_ = target;
  const int stages = cudaScaleStages(input_size_, target, format_);
  const auto* buffer = avfilter_get_by_name("buffer");
  if (!stages || !buffer || !avfilter_get_by_name("scale_cuda")) {
    return false;
  }

  graph_.reset(avfilter_graph_alloc());
  if (!graph_) {
    return false;
  }
  graph_->nb_threads = 1;
  source_ = avfilter_graph_alloc_filter(graph_.get(), buffer, "input");
  if (!source_) {
    return false;
  }
  auto* params = av_buffersrc_parameters_alloc();
  if (!params) {
    return false;
  }
  params->format = frame.format;
  params->width = frame.width;
  params->height = frame.height;
  params->time_base = time_base;
  params->sample_aspect_ratio = frame.sample_aspect_ratio.num > 0
      ? frame.sample_aspect_ratio : AVRational{1, 1};
  params->hw_frames_ctx = frame.hw_frames_ctx;
  params->color_space = frame.colorspace;
  params->color_range = frame.color_range;
  const int result = av_buffersrc_parameters_set(source_, params);
  av_free(params);
  if (result < 0 || avfilter_init_str(source_, nullptr) < 0) {
    return false;
  }

  auto* tail = source_;
  const auto link = [&](const char* name, const char* args) {
    const AVFilter* filter = avfilter_get_by_name(name);
    AVFilterContext* next = nullptr;
    if (!filter || avfilter_graph_create_filter(
            &next, filter, nullptr, args, nullptr, graph_.get()) < 0
        || avfilter_link(tail, 0, next, 0) < 0) {
      return false;
    }
    tail = next;
    return true;
  };
  auto size = input_size_;
  for (int i = 0; i < stages; ++i) {
    size = {size.width / 2, size.height / 2};
    const auto args = "w=" + std::to_string(size.width) + ":h="
        + std::to_string(size.height) + ":interp_algo=bilinear";
    if (!link("scale_cuda", args.c_str())) {
      return false;
    }
  }
  if (!link("hwdownload", nullptr) || !link("format", av_get_pix_fmt_name(format_))
      || !link("buffersink", nullptr) || avfilter_graph_config(graph_.get(), nullptr) < 0) {
    return false;
  }
  sink_ = tail;
  frames_context_ = frame.hw_frames_ctx->data;
  return true;
}

bool CudaAnalysis::scale(AVFrame& input, AVFrame& output) {
  av_frame_unref(&output);
  return av_buffersrc_add_frame_flags(source_, &input, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0
      && av_buffersink_get_frame(sink_, &output) >= 0
      && output.width == target_.width && output.height == target_.height
      && output.format == format_ && output.pts == input.pts;
}

}  // namespace frame_extractor::detail
