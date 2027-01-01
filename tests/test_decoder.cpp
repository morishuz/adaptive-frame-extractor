#include "frame_extractor/decoder.hpp"
#include "frame_extractor/processor.hpp"
#include "frame_extractor/render.hpp"
#include "fixture_support.hpp"
#include "cuda_analysis.hpp"
#include "hdr.hpp"
#include "pixel_conversion.hpp"

extern "C" {
#include <libswscale/swscale.h>
}
#include "video_timing.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <opencv2/imgproc.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace fe = frame_extractor;
using Catch::Approx;
using frame_extractor::test::MaterializedFixture;

TEST_CASE("P010 analysis matches planar ten-bit samples at native precision") {
  cv::Mat values(96, 160, CV_16U);
  cv::RNG rng(123);
  rng.fill(values, cv::RNG::UNIFORM, 0, 1024);
  cv::Mat packed;
  values.convertTo(packed, CV_16U, 64);
  const auto analysis = [](const cv::Mat& y, AVPixelFormat format, cv::Size target,
                           AVColorRange range) {
    AVFrame frame{};
    frame.format = format;
    frame.width = y.cols;
    frame.height = y.rows;
    frame.data[0] = y.data;
    frame.linesize[0] = static_cast<int>(y.step);
    frame.color_range = range;
    return fe::detail::convertNativeLumaWithOpenCv(frame, target).value();
  };
  for (auto range : {AVCOL_RANGE_JPEG, AVCOL_RANGE_MPEG}) {
    for (cv::Size size : {cv::Size{80, 48}, {40, 24}, {20, 12}, {63, 37}}) {
      CAPTURE(size.width, size.height);
      auto expected = analysis(values, AV_PIX_FMT_YUV420P10LE, size, range);
      auto actual = analysis(packed, AV_PIX_FMT_P010, size, range);
      CHECK(cv::norm(actual, expected, cv::NORM_INF) == 0);
      if (size.width != 63) {
        cv::Mat reduced;
        cv::resize(packed, reduced, size, 0, 0, cv::INTER_AREA);
        auto prescaled = analysis(reduced, AV_PIX_FMT_P010, size, range);
        CHECK(cv::norm(prescaled, expected, cv::NORM_INF) == 0);
      }
    }
  }
}

TEST_CASE("untagged SDR uses source size for the matrix and honours explicit tags") {
  for (const auto size : {cv::Size{720, 576}, {1280, 720}, {1080, 1920}, {1920, 960}}) {
    CAPTURE(size.width, size.height);
    AVFrame frame{};
    frame.width = size.width;
    frame.height = size.height;
    frame.format = AV_PIX_FMT_YUV420P;
    frame.color_range = AVCOL_RANGE_MPEG;
    cv::Mat y(size, CV_8U, cv::Scalar(63));
    cv::Mat u(size / 2, CV_8U, cv::Scalar(102));
    cv::Mat v(size / 2, CV_8U, cv::Scalar(240));
    frame.data[0] = y.data;
    frame.data[1] = u.data;
    frame.data[2] = v.data;
    frame.linesize[0] = size.width;
    frame.linesize[1] = frame.linesize[2] = size.width / 2;
    const auto red = [&](AVColorSpace matrix) {
      frame.colorspace = matrix;
      const auto pixels = fe::detail::convertToBgrOnce(frame, {160, 90}, SWS_AREA);
      return pixels.at<cv::Vec3b>(45, 80)[2];
    };
    const auto sd = red(AVCOL_SPC_SMPTE170M);
    const auto hd = red(AVCOL_SPC_BT709);
    REQUIRE(hd > sd + 10);
    CHECK(red(AVCOL_SPC_UNSPECIFIED) == (size.height == 576 ? sd : hd));
  }
}

TEST_CASE("NV12 and planar YUV420 produce identical colour at export and preview sizes") {
  cv::RNG rng(456);
  cv::Mat y(51, 160, CV_8U), uv(26, 80, CV_8UC2), planes[2];
  rng.fill(y, cv::RNG::UNIFORM, 0, 256);
  rng.fill(uv, cv::RNG::UNIFORM, 0, 256);
  cv::split(uv, planes);
  AVFrame frame{};
  frame.width = 95;
  frame.height = 49;
  frame.colorspace = AVCOL_SPC_BT709;
  frame.data[0] = y.data;
  frame.linesize[0] = 160;
  for (auto range : {AVCOL_RANGE_JPEG, AVCOL_RANGE_MPEG}) {
    frame.color_range = range;
    for (int sign : {1, -1}) {
      const int start = sign > 0 ? 0 : 24;
      for (cv::Size size : {cv::Size{95, 49}, {48, 24}}) {
        frame.format = AV_PIX_FMT_YUV420P;
        frame.data[1] = planes[0].ptr(start);
        frame.data[2] = planes[1].ptr(start);
        frame.linesize[1] = frame.linesize[2] = sign * 80;
        auto expected = fe::detail::convertToBgrOnce(frame, size, SWS_BILINEAR);
        frame.format = AV_PIX_FMT_NV12;
        frame.data[1] = uv.ptr(start);
        frame.data[2] = nullptr;
        frame.linesize[1] = sign * 160;
        auto actual = fe::detail::convertToBgrOnce(frame, size, SWS_BILINEAR);
        CHECK(cv::norm(actual, expected, cv::NORM_INF) == 0);
      }
    }
  }
}

TEST_CASE("CUDA analysis accepts only supported exact halving sequences") {
  using fe::detail::cudaScaleStages;
  const cv::Size target{960, 540};
  CHECK(cudaScaleStages({1920, 1080}, target, AV_PIX_FMT_NV12) == 1);
  CHECK(cudaScaleStages({3840, 2160}, target, AV_PIX_FMT_P010) == 2);
  CHECK(cudaScaleStages({4320, 7680}, {540, 960}, AV_PIX_FMT_P010) == 3);
  CHECK(cudaScaleStages({3840, 2160}, target, AV_PIX_FMT_NV12) == 0);
  CHECK(cudaScaleStages({3840, 2160}, target, AV_PIX_FMT_YUV420P) == 0);
  CHECK(cudaScaleStages({3841, 2160}, target, AV_PIX_FMT_P010) == 0);
  CHECK(cudaScaleStages({1920, 1080}, {960, 539}, AV_PIX_FMT_P010) == 0);
  CHECK(cudaScaleStages(target, target, AV_PIX_FMT_P010) == 0);
  CHECK(cudaScaleStages(target, {}, AV_PIX_FMT_P010) == 0);
  fe::detail::CudaAnalysis scaler;
  AVFrame input{};
  input.format = AV_PIX_FMT_CUDA;
  CHECK_FALSE(scaler.configure(input, target, {1, 30}));
}

TEST_CASE("near-CFR metadata permits stable frame indices after seeking") {
  CHECK(fe::detail::hasStableSeekFrameIndices(
      {328350, 5473}, {60, 1}, 4378, 72.971667));
  CHECK(fe::detail::hasStableSeekFrameIndices(
      {120, 2}, {60, 1}, std::nullopt, std::nullopt));

  CHECK_FALSE(fe::detail::hasStableSeekFrameIndices(
      {125, 7}, {25, 1}, 5, 0.28));
  CHECK_FALSE(fe::detail::hasStableSeekFrameIndices(
      {5999, 100}, {60, 1}, 359940, 6000.0));
}

namespace {

class CancellingObserver final : public fe::DiagnosticObserver {
 public:
  CancellingObserver(fe::CancellationToken& token, std::size_t cancel_at)
      : token_{token}, cancel_at_{cancel_at} {}

  void onEvent(const fe::DiagnosticEvent& event) override {
    if (const auto* analyzed = std::get_if<fe::FrameAnalyzedEvent>(&event);
        analyzed != nullptr && analyzed->processed_index == cancel_at_) {
      token_.requestCancellation();
    }
  }

 private:
  fe::CancellationToken& token_;
  std::size_t cancel_at_{};
};

class CountingSource final : public fe::FrameSource {
 public:
  explicit CountingSource(std::int64_t frame_count) : frame_count_{frame_count} {}

  [[nodiscard]] const fe::VideoInfo& info() const override { return info_; }

  [[nodiscard]] std::optional<fe::DecodedFrame> read() override {
    if (next_index_ >= frame_count_) {
      return std::nullopt;
    }
    fe::DecodedFrame frame;
    frame.decoded_frame_index = next_index_++;
    frame.timings.packet_decode_seconds = 0.25;
    frame.timings.pixel_conversion_seconds = 0.5;
    return frame;
  }

  [[nodiscard]] std::int64_t nextIndex() const { return next_index_; }

 private:
  fe::VideoInfo info_{};
  std::int64_t frame_count_{};
  std::int64_t next_index_{};
};

}  // namespace

TEST_CASE("fixture decoder accepts an output filename without a parent directory") {
  const auto output = std::filesystem::path{
      "frame_extractor_bare_fixture_"
      + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count())
      + ".mp4"};
  const auto encoded = std::filesystem::path{FRAME_EXTRACTOR_SOURCE_DIR}
      / "fixtures/cfr_h264.mp4.b64";

  frame_extractor::test::decodeBase64File(encoded, output);

  CHECK(std::filesystem::is_regular_file(output));
  CHECK(std::filesystem::file_size(output) > 0U);
  std::filesystem::remove(output);
}

TEST_CASE("video metadata exposes validated frame rate and duration estimates") {
  fe::VideoInfo info;
  info.average_frame_rate = {25, 2};
  info.reported_frame_count = 50;
  CHECK(info.framesPerSecond() == Approx(12.5));
  CHECK(info.estimatedDurationSeconds() == Approx(4.0));

  info.duration_seconds = 3.75;
  CHECK(info.estimatedDurationSeconds() == Approx(3.75));

  info.average_frame_rate = {0, 1};
  info.duration_seconds.reset();
  CHECK_FALSE(info.framesPerSecond());
  CHECK_FALSE(info.estimatedDurationSeconds());
}

TEST_CASE("libav decoder preserves VFR presentation order and source time base") {
  const MaterializedFixture fixture{"vfr_timing.mov"};
  fe::VideoDecoder decoder{fixture.path()};
  const auto info = decoder.info();
  CHECK(info.width == 64);
  CHECK(info.height == 48);
  CHECK(info.time_base == fe::Rational{1, 600});
  CHECK(info.average_frame_rate == fe::Rational{125, 7});
  CHECK_FALSE(info.exact_frame_indices_after_seek);
  REQUIRE(info.reported_frame_count);
  CHECK(*info.reported_frame_count == 5);
  CHECK(info.codec_name == "h264");

  const std::vector<std::int64_t> expected_pts{0, 24, 72, 96, 168};
  std::vector<fe::DecodedFrame> frames;
  while (auto frame = decoder.read()) {
    frames.push_back(std::move(*frame));
  }
  REQUIRE(frames.size() == expected_pts.size());
  for (std::size_t index = 0; index < frames.size(); ++index) {
    CHECK(frames[index].decoded_frame_index == static_cast<std::int64_t>(index));
    REQUIRE(frames[index].pts);
    CHECK(*frames[index].pts == expected_pts[index]);
    REQUIRE(frames[index].ptsSeconds());
    CHECK(*frames[index].ptsSeconds()
          == Approx(static_cast<double>(expected_pts[index]) / 600.0).margin(1.0e-12));
    CHECK(frames[index].bgr.type() == CV_8UC3);
    CHECK(frames[index].bgr.cols == 64);
    CHECK(frames[index].bgr.rows == 48);
    CHECK(frames[index].timings.packet_decode_seconds >= 0.0);
    CHECK(frames[index].timings.hardware_transfer_seconds >= 0.0);
    CHECK(frames[index].timings.pixel_conversion_seconds >= 0.0);
    CHECK(frames[index].timings.rotation_seconds >= 0.0);
  }
}

TEST_CASE("libav decoder handles committed H264 and HEVC CFR fixtures") {
  struct Expectation {
    std::string name;
    std::string codec;
  };
  for (const auto& expected : std::vector<Expectation>{
           {"cfr_h264.mp4", "h264"},
           {"cfr_hevc.mp4", "hevc"}}) {
    DYNAMIC_SECTION(expected.name) {
      const MaterializedFixture fixture{expected.name};
      fe::VideoDecoder decoder{fixture.path()};
      const auto info = decoder.info();
      CHECK(info.codec_name == expected.codec);
      CHECK(info.width == 96);
      CHECK(info.height == 64);
      CHECK(info.average_frame_rate == fe::Rational{12, 1});
      CHECK(info.exact_frame_indices_after_seek);
      CHECK(info.rotation_degrees == 0);

      std::size_t count = 0;
      std::optional<std::int64_t> previous_pts;
      while (const auto frame = decoder.read()) {
        CHECK(frame->decoded_frame_index == static_cast<std::int64_t>(count));
        CHECK(frame->bgr.cols == 96);
        CHECK(frame->bgr.rows == 64);
        REQUIRE(frame->pts);
        if (previous_pts) {
          CHECK(*frame->pts > *previous_pts);
        }
        previous_pts = frame->pts;
        ++count;
      }
      CHECK(count == 12U);
    }
  }
}

TEST_CASE("libav decoder scales analysis and defers full BGR conversion") {
  const MaterializedFixture fixture{"cfr_hevc.mp4"};
  fe::VideoDecoder decoder{
      fixture.path(),
      fe::VideoDecoderOptions{
          .target_analysis_area_px = 48 * 32}};

  const auto frame = decoder.read();
  REQUIRE(frame);
  CHECK(frame->analysis_gray.type() == CV_8UC1);
  CHECK(frame->analysis_gray.cols == 48);
  CHECK(frame->analysis_gray.rows == 32);
  CHECK(frame->bgr.empty());

  const auto preview = fe::renderPreview(*frame, {40, 40}).displayBgr();
  CHECK(preview.type() == CV_8UC3);
  CHECK(preview.cols == 40);
  CHECK(preview.rows == 27);
  CHECK(frame->bgr.empty());

  const auto& full = frame->fullBgr();
  CHECK(full.type() == CV_8UC3);
  CHECK(full.cols == 96);
  CHECK(full.rows == 64);
  CHECK(frame->bgr.data == full.data);
}

TEST_CASE("analysis decoder avoids BGR without enlarging small inputs") {
  const MaterializedFixture fixture{"cfr_hevc.mp4"};
  fe::VideoDecoder decoder{
      fixture.path(),
      fe::VideoDecoderOptions{
          .target_analysis_area_px = 192 * 128}};

  const auto frame = decoder.read();
  REQUIRE(frame);
  CHECK(frame->analysis_gray.type() == CV_8UC1);
  CHECK(frame->analysis_gray.cols == 96);
  CHECK(frame->analysis_gray.rows == 64);
  CHECK(frame->bgr.empty());
}

TEST_CASE("automatic analysis records native luma routing for YUV input") {
  const MaterializedFixture fixture{"cfr_hevc.mp4"};
  fe::VideoDecoder decoder{
      fixture.path(),
      fe::VideoDecoderOptions{
          .target_analysis_area_px = 48 * 32}};

  const auto frame = decoder.read();
  REQUIRE(frame);
  CHECK(
      frame->timings.analysis_conversion_method
      == fe::AnalysisConversionMethod::opencv_native_luma);
}

TEST_CASE("automatic analysis records FFmpeg fallback for RGB input") {
  const MaterializedFixture fixture{"rgb_ffv1.mkv"};
  fe::VideoDecoder decoder{
      fixture.path(),
      fe::VideoDecoderOptions{
          .target_analysis_area_px = 16 * 12}};

  const auto frame = decoder.read();
  REQUIRE(frame);
  CHECK(frame->analysis_gray.size() == cv::Size{16, 12});
  CHECK(
      frame->timings.analysis_conversion_method
      == fe::AnalysisConversionMethod::ffmpeg_fallback);
}

TEST_CASE("automatic analysis rejects packed and interleaved luma layouts") {
  for (const auto& name : std::vector<std::string>{
           "packed_yuyv422.avi", "gray_alpha_ffv1.mkv"}) {
    DYNAMIC_SECTION(name) {
      const MaterializedFixture fixture{name};
      fe::VideoDecoder decoder{
          fixture.path(),
          fe::VideoDecoderOptions{
              .target_analysis_area_px = 16 * 12}};

      const auto frame = decoder.read();
      REQUIRE(frame);
      CHECK(frame->analysis_gray.type() == CV_8UC1);
      CHECK(frame->analysis_gray.size() == cv::Size{16, 12});
      CHECK(
          frame->timings.analysis_conversion_method
          == fe::AnalysisConversionMethod::ffmpeg_fallback);
    }
  }
}

TEST_CASE("automatic analysis preserves native planar high-bit-depth luma") {
  std::vector<cv::Mat> analysis_frames;
  for (const auto& name : std::vector<std::string>{
           "planar_10bit_ffv1.mkv",
           "planar_12bit_ffv1.mkv",
           "planar_16bit_ffv1.mkv"}) {
    INFO(name);
    const MaterializedFixture fixture{name};
    fe::VideoDecoder decoder{
        fixture.path(),
        fe::VideoDecoderOptions{
            .target_analysis_area_px = 16 * 12}};

    const auto frame = decoder.read();
    REQUIRE(frame);
    CHECK(frame->analysis_gray.type() == CV_8UC1);
    CHECK(frame->analysis_gray.size() == cv::Size{16, 12});
    CHECK(
        frame->timings.analysis_conversion_method
        == fe::AnalysisConversionMethod::opencv_native_luma);

    fe::VideoDecoder reference_decoder{
        fixture.path(),
        fe::VideoDecoderOptions{
            .target_analysis_area_px = 32 * 24}};
    const auto reference_frame = reference_decoder.read();
    REQUIRE(reference_frame);
    CHECK(
        reference_frame->timings.analysis_conversion_method
        == fe::AnalysisConversionMethod::ffmpeg_fallback);
    cv::Mat expected;
    cv::resize(
        reference_frame->analysis_gray,
        expected,
        cv::Size{16, 12},
        0.0,
        0.0,
        cv::INTER_AREA);
    CHECK(cv::norm(frame->analysis_gray, expected, cv::NORM_INF) <= 1.0);
    analysis_frames.push_back(frame->analysis_gray.clone());
  }

  REQUIRE(analysis_frames.size() == 3U);
  CHECK(cv::norm(analysis_frames[0], analysis_frames[1], cv::NORM_INF) <= 1.0);
  CHECK(cv::norm(analysis_frames[0], analysis_frames[2], cv::NORM_INF) <= 1.0);
}

TEST_CASE("swscale preserves padding for eager, deferred and grayscale conversions") {
  // At this width some SIMD BGR24 writers store beyond the final pixel (issue #10).
  const MaterializedFixture fixture{"unpadded_width_ffv1.mkv"};
  fe::VideoDecoder eager{fixture.path()};
  fe::VideoDecoder deferred{
      fixture.path(), {.target_analysis_area_px = 72 * 34, .defer_full_bgr = true}};
  const auto check_buffer = [](const cv::Mat& image, int type) {
    REQUIRE(image.size() == cv::Size{72, 34});
    REQUIRE(image.type() == type);
    REQUIRE(image.isContinuous());
    const auto* end = image.ptr(image.rows - 1) + image.step[0];
    CHECK(image.datalimit - end >= 64);
  };

  for (int i = 0; i < 2; ++i) {
    CAPTURE(i);
    const auto frame = eager.read();
    const auto lazy = deferred.read();
    REQUIRE(frame);
    REQUIRE(lazy);
    check_buffer(frame->bgr, CV_8UC3);
    CHECK(lazy->bgr.empty());
    const auto& full = lazy->fullBgr();
    check_buffer(full, CV_8UC3);
    CHECK(cv::norm(frame->bgr, full, cv::NORM_INF) == 0.0);
    REQUIRE(lazy->timings.analysis_conversion_method == fe::AnalysisConversionMethod::ffmpeg_fallback);
    check_buffer(lazy->analysis_gray, CV_8UC1);
  }
  CHECK_FALSE(eager.read());
  CHECK_FALSE(deferred.read());
}

TEST_CASE("decoder can defer color conversion without adaptive analysis") {
  const MaterializedFixture fixture{"cfr_hevc.mp4"};
  fe::VideoDecoder decoder{
      fixture.path(),
      fe::VideoDecoderOptions{.defer_full_bgr = true}};

  const auto frame = decoder.read();
  REQUIRE(frame);
  CHECK(frame->analysis_gray.empty());
  CHECK(frame->bgr.empty());

  const auto preview = fe::renderPreview(*frame, {40, 40}).displayBgr();
  CHECK(preview.type() == CV_8UC3);
  CHECK(preview.cols == 40);
  CHECK(preview.rows == 27);
  CHECK(frame->bgr.empty());

  const auto& full = frame->fullBgr();
  CHECK(full.type() == CV_8UC3);
  CHECK(full.cols == 96);
  CHECK(full.rows == 64);
}

TEST_CASE("libav decoder seeks to a presentation-time neighborhood") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  fe::VideoDecoder decoder{fixture.path()};
  REQUIRE(decoder.info().duration_seconds);
  CHECK(*decoder.info().duration_seconds == Approx(1.0).margin(0.01));

  decoder.seekToSeconds(0.5);
  std::optional<fe::DecodedFrame> target;
  while (auto frame = decoder.read()) {
    if (frame->ptsSeconds() && *frame->ptsSeconds() >= 0.5 - 1.0e-9) {
      target = std::move(frame);
      break;
    }
  }
  REQUIRE(target);
  REQUIRE(target->ptsSeconds());
  CHECK(*target->ptsSeconds() == Approx(0.5).margin(1.0 / 12.0));
  CHECK(target->decoded_frame_index == 6);
}

TEST_CASE("libav decoder preserves odd frame dimensions") {
  const MaterializedFixture fixture{"odd_h264.mp4"};
  fe::VideoDecoder decoder{fixture.path()};
  CHECK(decoder.info().width == 95);
  CHECK(decoder.info().height == 63);
  CHECK(decoder.info().reported_frame_count == 7);
  const auto first = decoder.read();
  REQUIRE(first);
  CHECK(first->bgr.cols == 95);
  CHECK(first->bgr.rows == 63);
  CHECK(first->bgr.isContinuous());
  CHECK(first->bgr.datalimit - first->bgr.dataend >= 64);
}

TEST_CASE("libav decoder applies display-matrix rotation like the Python backend") {
  const MaterializedFixture raw_fixture{"cfr_h264.mp4"};
  const MaterializedFixture rotated_fixture{"rotated_h264.mov"};
  fe::VideoDecoder raw_decoder{raw_fixture.path()};
  fe::VideoDecoder rotated_decoder{rotated_fixture.path()};
  CHECK(rotated_decoder.info().rotation_degrees == 90);
  CHECK(rotated_decoder.info().width == 64);
  CHECK(rotated_decoder.info().height == 96);

  const auto raw = raw_decoder.read();
  const auto rotated = rotated_decoder.read();
  REQUIRE(raw);
  REQUIRE(rotated);
  cv::Mat expected;
  cv::rotate(raw->bgr, expected, cv::ROTATE_90_COUNTERCLOCKWISE);
  REQUIRE(expected.size() == rotated->bgr.size());
  CHECK(cv::countNonZero(expected.reshape(1) != rotated->bgr.reshape(1)) == 0);
}

TEST_CASE("real decoder honors a nonzero bounded frame range") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  fe::VideoDecoder decoder{fixture.path()};
  fe::Config config;
  const auto result = fe::processFrames(decoder, config, {fixture.path().string(), 4, 3});
  CHECK(result.processed_frames == 3U);
  REQUIRE(result.selected_frames.size() == 2U);
  CHECK(result.selected_frames.front().decoded_frame_index == 4);
  CHECK(result.selected_frames.back().decoded_frame_index == 6);
  CHECK(result.timings.source_frames_read == 7U);
}

TEST_CASE("1080p automatic and software decoding preserve frame order and luma") {
  const MaterializedFixture fixture{"hd_h264.mp4"};
  fe::VideoDecoder automatic{fixture.path()};
  fe::VideoDecoder software{fixture.path(), {.software_only = true}};
  double last_level = -1.0;
  for (int i = 0; i < 4; ++i) {
    CAPTURE(i);
    const auto a = automatic.read();
    const auto b = software.read();
    REQUIRE(a);
    REQUIRE(b);
    CHECK(a->decoded_frame_index == i);
    CHECK(a->pts == b->pts);
    REQUIRE(a->bgr.size() == cv::Size{1920, 1080});
    REQUIRE(a->bgr.size() == b->bgr.size());
    const auto level = cv::mean(a->bgr)[0];
    CHECK(level > last_level);
    CHECK(level == Approx(cv::mean(b->bgr)[0]).margin(2.0));
    last_level = level;
  }
  CHECK_FALSE(automatic.read());
  CHECK_FALSE(software.read());
  CHECK_FALSE(software.info().hardware_accelerated_decode);
  CHECK_FALSE(software.info().software_fallback);
  CHECK(software.info().decoder_name == "Software");
  CHECK(automatic.info().hardware_accelerated_decode == (automatic.info().decoder_name != "Software"));
}

TEST_CASE("libav decoder skip advances exactly like read") {
  for (const std::string name : {"cfr_h264.mp4", "cfr_hevc.mp4", "vfr_timing.mov"}) {
    DYNAMIC_SECTION(name) {
      const MaterializedFixture fixture{name};
      std::vector<std::optional<std::int64_t>> read_pts;
      {
        fe::VideoDecoder decoder{fixture.path()};
        while (const auto frame = decoder.read()) {
          read_pts.push_back(frame->pts);
        }
      }
      REQUIRE(read_pts.size() >= 3U);

      for (std::size_t skipped = 1; skipped < read_pts.size(); ++skipped) {
        fe::VideoDecoder decoder{fixture.path()};
        for (std::size_t index = 0; index < skipped; ++index) {
          const auto timings = decoder.skip();
          REQUIRE(timings);
          CHECK(timings->packet_decode_seconds >= 0.0);
          CHECK(timings->hardware_transfer_seconds == 0.0);
          CHECK(timings->pixel_conversion_seconds == 0.0);
        }
        const auto next = decoder.read();
        REQUIRE(next);
        CHECK(next->decoded_frame_index == static_cast<std::int64_t>(skipped));
        CHECK(next->pts == read_pts[skipped]);
      }

      fe::VideoDecoder decoder{fixture.path()};
      for (std::size_t index = 0; index < read_pts.size(); ++index) {
        REQUIRE(decoder.skip());
      }
      CHECK_FALSE(decoder.skip());
      CHECK_FALSE(decoder.read());
    }
  }
}

TEST_CASE("libav decoder skip after a seek advances like read") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  std::vector<std::int64_t> read_indices;
  std::vector<std::optional<std::int64_t>> read_pts;
  {
    fe::VideoDecoder decoder{fixture.path()};
    decoder.seekToSeconds(0.5);
    while (const auto frame = decoder.read()) {
      read_indices.push_back(frame->decoded_frame_index);
      read_pts.push_back(frame->pts);
    }
  }
  REQUIRE(read_indices.size() >= 2U);

  fe::VideoDecoder decoder{fixture.path()};
  decoder.seekToSeconds(0.5);
  REQUIRE(decoder.skip());
  const auto next = decoder.read();
  REQUIRE(next);
  CHECK(next->decoded_frame_index == read_indices[1]);
  CHECK(next->pts == read_pts[1]);
}

TEST_CASE("default frame source skip consumes one frame and reports its timings") {
  CountingSource source{2};

  const auto first = source.skip();
  REQUIRE(first);
  CHECK(first->packet_decode_seconds == Approx(0.25));
  CHECK(first->pixel_conversion_seconds == Approx(0.5));
  CHECK(source.nextIndex() == 1);

  REQUIRE(source.skip());
  CHECK(source.nextIndex() == 2);
  CHECK_FALSE(source.skip());
  CHECK(source.nextIndex() == 2);
}

TEST_CASE("real decoder processes disjoint presentation-time regions") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  fe::VideoDecoder decoder{fixture.path()};
  fe::ProcessOptions options;
  options.input_label = fixture.path().string();
  options.regions = {{3.0 / 12.0, 5.0 / 12.0}, {9.0 / 12.0, 10.0 / 12.0}};
  const auto result = fe::processFrames(decoder, fe::Config{}, options);

  CHECK(result.processed_frames == 5U);
  CHECK(result.regions_processed == 2U);
  REQUIRE(result.selected_frames.size() == 4U);
  CHECK(result.selected_frames[0].decoded_frame_index == 3);
  CHECK(result.selected_frames[1].decoded_frame_index == 5);
  CHECK(result.selected_frames[2].decoded_frame_index == 9);
  CHECK(result.selected_frames[3].decoded_frame_index == 10);
}

TEST_CASE("real decoder cancellation finalizes a longer run") {
  const MaterializedFixture fixture{"long_cfr_h264.mp4"};
  fe::VideoDecoder decoder{fixture.path()};
  fe::CancellationToken token;
  CancellingObserver observer{token, 24};
  const auto result = fe::processFrames(
      decoder, fe::Config{}, {fixture.path().string(), 0, std::nullopt}, &observer, &token);
  CHECK(result.cancelled);
  CHECK(result.processed_frames == 25U);
  REQUIRE_FALSE(result.selected_frames.empty());
  CHECK(result.selected_frames.back().processed_index == 24U);
  CHECK(result.selected_frames.back().selection_reason.ends_with("final"));
}

TEST_CASE("Hable preserves the linear segment of sRGB near black") {
  // A uniform PQ value of 8192/65535 maps to 0.002337 linear after Hable.
  const cv::Mat gray(8, 8, CV_16UC3, cv::Scalar::all(8192));
  const fe::HdrColor pq{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084};
  const auto eight = fe::detail::toneMapHable(gray, pq, fe::detail::ToneMapTarget::srgb8);
  const auto sixteen = fe::detail::toneMapHable(gray, pq, fe::detail::ToneMapTarget::srgb16);
  CHECK(eight.at<cv::Vec3b>(0, 0)[0] == 8);
  CHECK(sixteen.at<cv::Vec3w>(0, 0)[0] == Approx(1979).margin(2));
}

TEST_CASE("bounded HDR previews retain only small source pixels and leave exports untouched") {
  for (const auto* name : {"arib-std-b67.mkv", "smpte2084.mkv"}) {
    const MaterializedFixture fixture{name};
    fe::VideoDecoder decoder{fixture.path(), {.defer_full_bgr = true}};
    auto frame = decoder.read();
    REQUIRE(frame);
    const std::weak_ptr<const AVFrame> original = frame->original_frame;
    const auto preview = fe::renderPreview(*frame, {48, 32});
    REQUIRE(preview.hdr == frame->hdrColor());
    REQUIRE(preview.pixels.type() == CV_16UC3);
    REQUIRE(preview.pixels.size() == cv::Size{48, 32});
    CHECK(frame->bgr.empty());
    const auto still = fe::renderStill(*frame, {fe::ImageFormat::jpg});
    REQUIRE(still.bgr.size() == cv::Size{96, 64});
    const auto again = fe::renderPreview(*frame, {48, 32});
    CHECK(cv::norm(again.pixels, preview.pixels, cv::NORM_INF) == 0);
    frame.reset();
    CHECK(original.expired());
    const auto display = preview.displayBgr();
    REQUIRE(display.type() == CV_8UC3);
    CHECK(cv::norm(display.at<cv::Vec3b>(12, 12),
                   still.bgr.at<cv::Vec3b>(24, 24), cv::NORM_INF) <= 4);
  }
}

TEST_CASE("previews respect display orientation, bounds and native size") {
  const MaterializedFixture fixture{"rotated_h264.mov"};
  fe::VideoDecoder decoder{fixture.path(), {.defer_full_bgr = true}};
  const auto frame = decoder.read();
  REQUIRE(frame);
  const auto preview = fe::renderPreview(*frame, {48, 48});
  CHECK_FALSE(preview.hdr);
  CHECK(preview.displayBgr().size() == cv::Size{32, 48});
  CHECK(fe::renderPreview(*frame).displayBgr().size() == cv::Size{64, 96});
  CHECK_THROWS_AS(fe::renderPreview(*frame, {0, 48}), std::invalid_argument);
  CHECK(frame->bgr.empty());
}

TEST_CASE("HLG and PQ previews match sRGB stills while video and HDR retain their encodings") {
  // Reference patches from zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,
  // tonemap=hable:peak=10:desat=0,zscale=t=iec61966-2-1 (or bt709 for video),format=gbrp.
  for (const bool hlg : {true, false}) {
    const MaterializedFixture fixture{hlg ? "arib-std-b67.mkv" : "smpte2084.mkv"};
    CAPTURE(hlg);
    fe::VideoDecoder decoder{fixture.path(), {.target_analysis_area_px = 48 * 32}};
    const auto frame = decoder.read();
    REQUIRE(frame);
    REQUIRE(decoder.info().hdr_color);
    CHECK(decoder.info().hdr_color->primaries == 9);
    CHECK(decoder.info().hdr_color->transfer == (hlg ? 18 : 16));
    CHECK(frame->analysis_gray.type() == CV_8UC1);
    CHECK(frame->bgr.empty());
    const auto preview = fe::renderPreview(*frame, {48, 32}).displayBgr();
    CHECK(preview.type() == CV_8UC3);
    CHECK(preview.size() == cv::Size{48, 32});
    const auto odd_preview = fe::renderPreview(*frame, {40, 30}).displayBgr();
    const auto native_preview = fe::renderPreview(*frame).displayBgr();
    CHECK(frame->bgr.empty());

    const auto& sdr = frame->fullBgr();
    REQUIRE(sdr.type() == CV_8UC3);
    CHECK(cv::norm(native_preview, sdr, cv::NORM_INF) == 0);
    CHECK(odd_preview.size() == cv::Size{40, 27});
    CHECK(sdr.at<cv::Vec3b>(4, 1)[0] == Approx(hlg ? 54 : 39).margin(1));
    CHECK(sdr.at<cv::Vec3b>(4, 2)[0] == Approx(hlg ? 117 : 147).margin(2));
    const cv::Vec3b patch = hlg ? cv::Vec3b{65, 66, 194} : cv::Vec3b{28, 0, 254};
    CHECK(cv::norm(sdr.at<cv::Vec3b>(24, 24), patch, cv::NORM_INF) <= 4);
    CHECK(cv::norm(preview.at<cv::Vec3b>(12, 12), patch, cv::NORM_INF) <= 4);

    const auto video = fe::renderSdrVideo(*frame);
    CHECK(video.at<cv::Vec3b>(4, 1)[0] == Approx(hlg ? 65 : 50).margin(1));
    CHECK(video.at<cv::Vec3b>(4, 2)[0] == Approx(hlg ? 124 : 153).margin(2));
    const cv::Vec3b video_patch = hlg ? cv::Vec3b{75, 76, 197} : cv::Vec3b{40, 0, 254};
    CHECK(cv::norm(video.at<cv::Vec3b>(24, 24), video_patch, cv::NORM_INF) <= 4);

    const auto hdr = frame->hdrBgr16();
    REQUIRE(hdr.type() == CV_16UC3);
    CHECK(hdr.size() == cv::Size{96, 64});
    CHECK(hdr.datalimit - hdr.dataend >= 64);
    const auto* row = hdr.ptr<cv::Vec3w>(4);
    CHECK(row[2][0] == Approx(32768).margin(180));
    CHECK(row[5][0] < row[2][0]);
    CHECK(row[2][0] < row[6][0]);
    CHECK(row[6][0] < row[7][0]);
    fe::VideoDecoder eager{fixture.path()};
    const auto first = eager.read();
    REQUIRE(first);
    CHECK(cv::norm(first->fullBgr(), sdr, cv::NORM_INF) == 0);
  }
}

TEST_CASE("untagged ten-bit video stays SDR") {
  const MaterializedFixture fixture{"planar_10bit_ffv1.mkv"};
  fe::VideoDecoder decoder{fixture.path()};
  const auto first = decoder.read();
  REQUIRE(first);
  CHECK_FALSE(decoder.info().hdr_color);
  CHECK(first->fullBgr().type() == CV_8UC3);
  CHECK_THROWS_AS(first->hdrBgr16(), std::runtime_error);
}
