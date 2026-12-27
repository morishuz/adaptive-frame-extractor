#pragma once

extern "C" {
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}

#include <array>
#include <memory>
#include <stdexcept>
#include <string>

namespace frame_extractor::detail {

inline void checkAv(int code, const std::string& operation) {
  if (code < 0) {
    std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
    av_strerror(code, buffer.data(), buffer.size());
    throw std::runtime_error(operation + ": " + buffer.data());
  }
}

inline auto makeAvFrame() {
  auto* frame = av_frame_alloc();
  if (!frame) {
    throw std::bad_alloc{};
  }
  auto release = [](AVFrame* value) { av_frame_free(&value); };
  return std::unique_ptr<AVFrame, decltype(release)>{frame, release};
}

// Keep the original CUDA surface until a preview or export needs its pixels.
inline std::shared_ptr<const AVFrame> softwareFrame(
    const std::shared_ptr<const AVFrame>& frame) {
  if (frame->format != AV_PIX_FMT_CUDA) {
    return frame;
  }
  auto downloaded = makeAvFrame();
  checkAv(av_hwframe_transfer_data(downloaded.get(), frame.get(), 0),
          "Cannot download original CUDA frame. Retry with Software only");
  checkAv(av_frame_copy_props(downloaded.get(), frame.get()), "Cannot copy frame metadata");
  return std::shared_ptr<const AVFrame>(std::move(downloaded));
}

}  // namespace frame_extractor::detail
