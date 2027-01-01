#pragma once

#include <opencv2/core.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

struct AVFrame;

namespace frame_extractor {

struct Rational {
  int numerator{};
  int denominator{1};

  [[nodiscard]] double toSeconds(std::int64_t value) const;
  bool operator==(const Rational&) const = default;
};

// H.273 identifiers carried by the video stream and the PNG cICP chunk.
struct HdrColor {
  std::uint8_t primaries{};
  std::uint8_t transfer{};
  bool operator==(const HdrColor&) const = default;
};

// OpenCV remap requires both dimensions below SHRT_MAX.
[[nodiscard]] constexpr bool validPanoramaSize(int width, int height) noexcept {
  return width >= 128 && width < 32767 && width == 2LL * height;
}

enum class AssumedSdrMatrix { none, bt601, bt709 };

struct VideoInfo {
  int width{};
  int height{};
  Rational time_base{};
  Rational average_frame_rate{};
  std::optional<std::int64_t> reported_frame_count{};
  std::string codec_name{};
  int rotation_degrees{};
  std::optional<double> duration_seconds{};
  std::optional<double> start_time_seconds{};
  bool exact_frame_indices_after_seek{};
  bool hardware_accelerated_decode{};
  std::size_t cuda_scaled_frames{};
  std::string decoder_name{"Software"};
  bool software_fallback{};
  std::optional<HdrColor> hdr_color{};
  int source_bit_depth{};
  std::string container_format{};
  bool tagged_equirectangular{};
  AssumedSdrMatrix assumed_sdr_matrix{};

  [[nodiscard]] std::optional<double> framesPerSecond() const;
  [[nodiscard]] std::optional<double> estimatedDurationSeconds() const;
};

enum class AnalysisConversionMethod {
  none,
  opencv_native_luma,
  ffmpeg_fallback,
};

struct FrameDecodeTimings {
  double packet_decode_seconds{};
  double hardware_transfer_seconds{};
  double pixel_conversion_seconds{};
  double rotation_seconds{};
  AnalysisConversionMethod analysis_conversion_method{
      AnalysisConversionMethod::none};
};

struct DecodedFrame {
  mutable cv::Mat bgr{};
  std::int64_t decoded_frame_index{};
  std::optional<std::int64_t> pts{};
  Rational time_base{};
  FrameDecodeTimings timings{};
  cv::Mat analysis_gray{};
  // Retain original samples for high precision exports independently of previews.
  std::shared_ptr<const AVFrame> original_frame{};
  int rotation_degrees{};
  int source_bit_depth{};

  [[nodiscard]] std::optional<HdrColor> hdrColor() const;
  [[nodiscard]] cv::Mat hdrBgr16() const;
  [[nodiscard]] cv::Mat sdrBgr16() const;

  [[nodiscard]] std::optional<double> ptsSeconds() const;
  [[nodiscard]] const cv::Mat& fullBgr() const;
};

[[nodiscard]] double relativeTimestampSeconds(
    const DecodedFrame& frame,
    const VideoInfo& info);

class FrameSource {
 public:
  virtual ~FrameSource() = default;
  [[nodiscard]] virtual const VideoInfo& info() const = 0;
  [[nodiscard]] virtual std::optional<DecodedFrame> read() = 0;
  // Advances past one frame that the caller will discard. Decoders can skip
  // GPU-to-RAM transfer and pixel conversion; the default simply reads.
  [[nodiscard]] virtual std::optional<FrameDecodeTimings> skip() {
    auto frame = read();
    if (!frame) {
      return std::nullopt;
    }
    return frame->timings;
  }
  virtual bool seekToSeconds(double seconds) {
    (void)seconds;
    return false;
  }
};

struct VideoDecoderOptions {
  std::optional<int> target_analysis_area_px{};
  bool defer_full_bgr{};
  bool software_only{};
};

class VideoDecoder final : public FrameSource {
 public:
  explicit VideoDecoder(
      const std::filesystem::path& path,
      VideoDecoderOptions options = {});
  ~VideoDecoder();

  VideoDecoder(const VideoDecoder&) = delete;
  VideoDecoder& operator=(const VideoDecoder&) = delete;
  VideoDecoder(VideoDecoder&&) noexcept;
  VideoDecoder& operator=(VideoDecoder&&) noexcept;

  [[nodiscard]] const VideoInfo& info() const override;
  [[nodiscard]] std::optional<DecodedFrame> read() override;
  [[nodiscard]] std::optional<FrameDecodeTimings> skip() override;
  bool seekToSeconds(double seconds) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace frame_extractor
