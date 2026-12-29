#include "frame_extractor/render.hpp"

#include "av_utils.hpp"
#include "hdr.hpp"
#include "pixel_conversion.hpp"

#include <opencv2/imgproc.hpp>

extern "C" {
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace frame_extractor {
namespace {

using detail::BgrTarget;

cv::Size fit(cv::Size size, cv::Size bounds) {
  if (bounds.empty()) throw std::invalid_argument("preview dimensions must be positive");
  const double scale = std::min({
      1.0, static_cast<double>(bounds.width) / size.width,
      static_cast<double>(bounds.height) / size.height});
  return {std::max(1, static_cast<int>(std::lround(size.width * scale))),
          std::max(1, static_cast<int>(std::lround(size.height * scale)))};
}

cv::Mat renderOriginal(const DecodedFrame& frame, BgrTarget target,
                       std::optional<cv::Size> bounds = {}) {
  const auto source = detail::softwareFrame(frame.original_frame);
  const cv::Size native{source->width, source->height};
  if (bounds && (frame.rotation_degrees == 90 || frame.rotation_degrees == 270)) {
    std::swap(bounds->width, bounds->height);
  }
  const cv::Size size = bounds ? fit(native, *bounds) : native;
  return detail::applyDisplayRotation(
      detail::convertToBgrOnce(*source, size, size == native ? SWS_BILINEAR : SWS_AREA, target),
      frame.rotation_degrees);
}

}  // namespace

cv::Mat resizeToFit(const cv::Mat& image, cv::Size bounds) {
  const auto size = fit(image.size(), bounds);
  if (image.size() == size) return image;
  cv::Mat resized;
  cv::resize(image, resized, size, 0.0, 0.0, cv::INTER_AREA);
  return resized;
}

PreviewFrame renderPreview(const DecodedFrame& frame, cv::Size bounds) {
  if (!frame.original_frame) return {resizeToFit(frame.fullBgr(), bounds), {}};
  const auto hdr = frame.hdrColor();
  return {renderOriginal(frame, hdr ? BgrTarget::hdr16 : BgrTarget::sdr8, bounds), hdr};
}

cv::Mat PreviewFrame::displayBgr() const {
  return hdr ? detail::toneMapHable(pixels, *hdr, detail::ToneMapTarget::srgb8) : pixels;
}

const cv::Mat& DecodedFrame::fullBgr() const {
  if (bgr.empty()) {
    if (!original_frame) {
      throw std::runtime_error("decoded frame has no full-resolution BGR representation");
    }
    bgr = renderOriginal(*this, BgrTarget::sdr8);
  }
  return bgr;
}

cv::Mat DecodedFrame::hdrBgr16() const {
  if (!original_frame) throw std::runtime_error("HDR export requires HLG or PQ input");
  return renderOriginal(*this, BgrTarget::hdr16);
}

cv::Mat DecodedFrame::sdrBgr16() const {
  if (original_frame) return renderOriginal(*this, BgrTarget::sdr16);
  if (fullBgr().depth() == CV_16U) return bgr;
  cv::Mat expanded;
  fullBgr().convertTo(expanded, CV_16U, 257.0);
  return expanded;
}

RenderedStill renderStill(const DecodedFrame& frame, const OutputConfig& output) {
  if (isVideoFormat(output.image_format)) {
    throw std::invalid_argument("A still image format is required");
  }
  const auto hdr = frame.hdrColor();
  if (isHdrFormat(output.image_format)) return {frame.hdrBgr16(), hdr};
  if (output.use16Bit(frame.source_bit_depth)) return {frame.sdrBgr16(), hdr};
  return {frame.fullBgr(), hdr};
}

cv::Mat renderSdrVideo(const DecodedFrame& frame) {
  if (const auto hdr = frame.hdrColor()) {
    return detail::toneMapHable(frame.hdrBgr16(), *hdr, detail::ToneMapTarget::bt709Video);
  }
  return frame.fullBgr();
}

}  // namespace frame_extractor
