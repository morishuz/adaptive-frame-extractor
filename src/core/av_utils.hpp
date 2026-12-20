#pragma once

extern "C" {
#include <libavutil/error.h>
#include <libavutil/frame.h>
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

}  // namespace frame_extractor::detail
