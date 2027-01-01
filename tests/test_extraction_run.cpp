#include "frame_extractor/extraction_run.hpp"
#include "fixture_support.hpp"
#include "extraction_source.hpp"

#include <catch2/catch_test_macros.hpp>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <tiffio.h>
#include <lcms2.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

namespace fe = frame_extractor;
using frame_extractor::test::MaterializedFixture;

namespace {

std::filesystem::path uniqueOutputDirectory(std::string_view label) {
  return std::filesystem::temp_directory_path()
      / ("frame_extractor_" + std::string{label} + "_"
         + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
}

std::string readText(const std::filesystem::path& path) {
  std::ifstream input{path, std::ios::binary};
  REQUIRE(input.good());
  return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

void checkSrgbProfile(const void* data, std::uint32_t size) {
  std::unique_ptr<void, decltype(&cmsCloseProfile)> profile{
      cmsOpenProfileFromMem(data, size), cmsCloseProfile};
  REQUIRE(profile);
  CHECK(cmsGetColorSpace(profile.get()) == cmsSigRgbData);
  CHECK_FALSE(cmsIsTag(profile.get(), cmsSigcicpTag));
  for (auto tag : {cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag}) {
    const auto* curve = static_cast<const cmsToneCurve*>(cmsReadTag(profile.get(), tag));
    REQUIRE(curve);
    CHECK(std::abs(cmsEvalToneCurveFloat(curve, 0.02F) - 0.001548F) < 0.0001F);
    CHECK(std::abs(cmsEvalToneCurveFloat(curve, 0.5F) - 0.214041F) < 0.0001F);
  }
}

}  // namespace

TEST_CASE("extraction run publishes reports for a partial failure") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  const auto output = uniqueOutputDirectory("partial_run");
  fe::ProcessOptions options;
  options.input_label = fixture.path().string();
  options.fixed_frame_interval = 8U;
  options.regions = {{0.25, 5.0 / 12.0}, {99.0, 100.0}};

  const auto result = fe::runExtraction(fe::ExtractionRunRequest{
      fixture.path(), output, fe::Config{}, options, {}});

  CHECK(result.status == fe::ExtractionRunStatus::failed);
  CHECK(result.outputs_finalized);
  CHECK(result.processing.processed_frames > 0U);
  REQUIRE_FALSE(result.processing.selected_frames.empty());
  REQUIRE(result.output_paths);
  CHECK(std::filesystem::is_regular_file(result.output_paths->manifest_path));
  CHECK(std::filesystem::is_regular_file(result.output_paths->summary_path));
  const auto summary = readText(result.output_paths->summary_path);
  CHECK(summary.find("Failed\n") != std::string::npos);
  CHECK(summary.find("Selected region 2 contains no video frames") != std::string::npos);

  std::filesystem::remove_all(output);
}

TEST_CASE("failed still publication reports only saved files and preserves complete rigs") {
  bool views = false;
  SECTION("single images") {}
  SECTION("one missing face") { views = true; }
  const MaterializedFixture fixture{"panorama.mov"};
  const auto output = uniqueOutputDirectory("write_failure");
  fe::Config config;
  config.output.sphere = {views, views, false, 100};
  fe::ProcessOptions options;
  options.fixed_frame_interval = 1;
  options.max_frames = 2;
  const auto run = fe::runExtraction(
      {fixture.path(), output, config, options, {}}, nullptr, nullptr, nullptr, nullptr,
      [views](const fe::RunPaths& paths) {
        const auto dir = views ? paths.keyframe_dir / "down" : paths.keyframe_dir;
        std::filesystem::create_directories(dir / "keyframe_0001_000001.jpg");
      });
  INFO(run.error);
  REQUIRE(run.status == fe::ExtractionRunStatus::failed);
  REQUIRE(run.outputs_finalized);
  REQUIRE(run.output_paths);
  CHECK(run.saved_keyframes == 1);
  REQUIRE(run.error.find("Cannot publish") != std::string::npos);
  CHECK(run.error.find("Cannot publish") == run.error.rfind("Cannot publish"));
  const auto csv = readText(run.output_paths->manifest_path);
  CHECK(std::count(csv.begin(), csv.end(), '\n') == (views ? 12 : 2));
  CHECK(csv.find(views ? "down/keyframe_0001_" : "keyframes/keyframe_0001_") == std::string::npos);
  const auto summary = readText(run.output_paths->summary_path);
  CHECK(summary.find("Failed\n") != std::string::npos);
  CHECK(summary.find(run.error) != std::string::npos);
  if (views) {
    CHECK(csv.find("front/keyframe_0001_") != std::string::npos);
    CHECK(summary.find("Incomplete keyframe 1:") != std::string::npos);
    CHECK(summary.find("5 of 6 views saved") != std::string::npos);
  }
  std::filesystem::remove_all(output);
}

TEST_CASE("a report publication error does not retry finalization or suppress the other report") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  const auto output = uniqueOutputDirectory("report_failure");
  fe::ProcessOptions options;
  options.max_frames = 1;
  bool block_csv = true;
  SECTION("manifest") {}
  SECTION("summary") { block_csv = false; }
  const auto run = fe::runExtraction(
      {fixture.path(), output, {}, options, {}}, nullptr, nullptr, nullptr, nullptr,
      [block_csv](const fe::RunPaths& paths) {
        std::filesystem::create_directory(block_csv ? paths.manifest_path : paths.summary_path);
      });
  CHECK(run.status == fe::ExtractionRunStatus::failed);
  CHECK_FALSE(run.outputs_finalized);
  CHECK(run.saved_keyframes == 1);
  REQUIRE(run.output_paths);
  CHECK(run.error.find("already been finalized") == std::string::npos);
  if (block_csv) {
    CHECK(readText(run.output_paths->summary_path).find("Failed\n") != std::string::npos);
  } else {
    CHECK(readText(run.output_paths->manifest_path).find("keyframe_0000_") != std::string::npos);
  }
  std::filesystem::remove_all(output);
}

TEST_CASE("extraction run removes empty output after early cancellation") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  const auto output = uniqueOutputDirectory("cancelled_run");
  fe::CancellationToken cancellation;
  cancellation.requestCancellation();
  std::filesystem::path announced_run;

  const auto result = fe::runExtraction(
      fe::ExtractionRunRequest{
          fixture.path(), output, fe::Config{}, fe::ProcessOptions{}, {}},
      nullptr,
      &cancellation,
      nullptr,
      nullptr,
      [&](const fe::RunPaths& paths) { announced_run = paths.run_dir; });

  CHECK(result.status == fe::ExtractionRunStatus::cancelled);
  CHECK_FALSE(result.outputs_finalized);
  CHECK_FALSE(result.output_paths);
  REQUIRE_FALSE(announced_run.empty());
  CHECK_FALSE(std::filesystem::exists(announced_run));

  std::filesystem::remove_all(output);
}

namespace {

class MetadataSource final : public fe::FrameSource {
 public:
  MetadataSource(bool fail, fe::CancellationToken* cancellation)
      : fail_{fail}, cancellation_{cancellation} {
    info_.width = 32;
    info_.height = 24;
    info_.time_base = {1, 1};
    info_.average_frame_rate = {1, 1};
  }

  const fe::VideoInfo& info() const override { return info_; }

  std::optional<fe::DecodedFrame> read() override {
    if (read_count_++ > 0) {
      if (fail_) {
        throw std::runtime_error("injected decode failure");
      }
      if (cancellation_) {
        cancellation_->requestCancellation();
        return fe::DecodedFrame{};
      }
      return std::nullopt;
    }
    info_.hardware_accelerated_decode = true;
    info_.decoder_name = "NVIDIA NVDEC then Software";
    info_.software_fallback = true;
    fe::DecodedFrame frame;
    frame.bgr = cv::Mat(24, 32, CV_8UC3, cv::Scalar{20, 80, 140});
    frame.pts = 0;
    frame.time_base = info_.time_base;
    return frame;
  }

 private:
  fe::VideoInfo info_;
  int read_count_{};
  bool fail_{};
  fe::CancellationToken* cancellation_{};
};

}  // namespace

TEST_CASE("run reports retain decoder metadata discovered while processing") {
  bool fail = false;
  bool cancel = false;
  SECTION("completed run") {}
  SECTION("partial failure") { fail = true; }
  SECTION("cancelled run") { cancel = true; }

  const auto output = uniqueOutputDirectory("decoder_metadata");
  fe::CancellationToken cancellation;
  fe::ProcessOptions options;
  options.fixed_frame_interval = 1U;
  const auto result = fe::detail::runExtractionWithSource(
      fe::ExtractionRunRequest{"video.mov", output, fe::Config{}, options, {}},
      [&](const fe::ExtractionRunRequest&) {
        return std::make_unique<MetadataSource>(fail, cancel ? &cancellation : nullptr);
      },
      nullptr, &cancellation);

  CHECK(result.status == (fail ? fe::ExtractionRunStatus::failed
      : cancel ? fe::ExtractionRunStatus::cancelled
               : fe::ExtractionRunStatus::completed));
  REQUIRE(result.video_info);
  CHECK(result.video_info->hardware_accelerated_decode);
  REQUIRE(result.outputs_finalized);
  REQUIRE(result.output_paths);
  const auto summary = readText(result.output_paths->summary_path);
  CHECK(summary.find("NVIDIA NVDEC then Software") != std::string::npos);
  CHECK(summary.find("Decoder fallback:") != std::string::npos);
  const auto label = summary.find("Hardware decoding:");
  REQUIRE(label != std::string::npos);
  CHECK(summary.substr(label, summary.find('\n', label) - label).ends_with("Yes"));
  std::filesystem::remove_all(output);
}

TEST_CASE("HDR PNGs preserve the samples and declare full-range RGB HLG or PQ") {
  for (const bool hlg : {true, false}) {
    const MaterializedFixture fixture{hlg ? "arib-std-b67.mkv" : "smpte2084.mkv"};
    const auto output = uniqueOutputDirectory("hdr_png");
    fe::Config config;
    config.output.image_format = fe::ImageFormat::png_hdr;
    fe::ProcessOptions options;
    options.max_frames = 1;
    options.fixed_frame_interval = 2;
    const auto run = fe::runExtraction({fixture.path(), output, config, options, {}});
    INFO(run.error);
    REQUIRE(run.outputs_finalized);
    REQUIRE(run.output_paths);
    CHECK(fe::loadConfig(run.output_paths->config_path) == config);
    const auto path = run.output_paths->keyframe_dir / "keyframe_0000_000000.png";
    const auto png = readText(path);
    const auto tag = png.find("cICP");
    REQUIRE(tag != std::string::npos);
    CHECK(tag < png.find("IDAT"));
    CHECK(png.find("sRGB") == std::string::npos);
    CHECK(png.substr(tag + 4, 4) == std::string(hlg ? "\x09\x12\0\1" : "\x09\x10\0\1", 4));
    auto saved = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
    REQUIRE(saved.type() == CV_16UC3);
    fe::VideoDecoder decoder{fixture.path()};
    const auto original = decoder.read();
    REQUIRE(original);
    CHECK(cv::norm(saved, original->hdrBgr16(), cv::NORM_INF) == 0);
    std::filesystem::remove_all(output);
  }
}

TEST_CASE("MP4 concatenates keyframes at 30 fps with one manifest row per source timestamp") {
  const MaterializedFixture fixture{"arib-std-b67.mkv"};
  for (const bool hdr : {false, true}) {
    CAPTURE(hdr);
    const auto output = uniqueOutputDirectory("mp4");
    fe::Config config;
    config.output.image_format = hdr ? fe::ImageFormat::mp4_hdr : fe::ImageFormat::mp4;
    fe::ProcessOptions options;
    options.fixed_frame_interval = 2;
    options.regions = {{0.0, 0.2}, {0.6, 0.8}};
    const auto run = fe::runExtraction({fixture.path(), output, config, options, {true}});
    INFO(run.error);
    REQUIRE(run.outputs_finalized);
    REQUIRE(run.output_paths);
    CHECK(fe::loadConfig(run.output_paths->config_path) == config);
    CHECK(run.processing.selected_frames.size() == 4U);
    const auto& paths = *run.output_paths;
    const auto file = paths.keyframe_dir / "keyframes.mp4";
    CHECK_FALSE(std::filesystem::exists(paths.keyframe_dir / "keyframes.part.mp4"));
    const auto manifest = readText(paths.manifest_path);
    CHECK(manifest.find("keyframes/keyframes.mp4,0,0,0,0,0,") != std::string::npos);
    CHECK(manifest.find("keyframes/keyframes.mp4,2,3,1,600,0.6,") != std::string::npos);

    AVFormatContext* input = nullptr;
    REQUIRE(avformat_open_input(&input, file.string().c_str(), nullptr, nullptr) == 0);
    const auto close = [](AVFormatContext* ptr) { avformat_close_input(&ptr); };
    {
      const std::unique_ptr<AVFormatContext, decltype(close)> context{input, close};
      REQUIRE(avformat_find_stream_info(input, nullptr) >= 0);
      REQUIRE(input->nb_streams == 1);
      const auto* params = input->streams[0]->codecpar;
      const auto* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(params->format));
      REQUIRE(desc);
      CHECK(desc->comp[0].depth == (hdr ? 10 : 8));
      CHECK(params->color_trc == (hdr ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_BT709));
      CHECK(params->color_primaries == (hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709));

      fe::VideoDecoder decoder{file};
      CHECK(decoder.info().average_frame_rate == fe::Rational{30, 1});
      CHECK(decoder.info().hdr_color.has_value() == hdr);
      int previous = -1;
      for (int i = 0; i < 4; ++i) {
        auto frame = decoder.read();
        REQUIRE(frame);
        REQUIRE(frame->ptsSeconds());
        CHECK(std::abs(*frame->ptsSeconds() - i / 30.0) < 0.00001);
        const int level = frame->fullBgr().at<cv::Vec3b>(48, 32)[1];
        if (!hdr && i == 1) {
          // The HLG gray patch is 65 for BT.709 video and 54 for an sRGB still.
          CHECK(std::abs(level - 65) <= 5);
        }
        CHECK(level > previous);
        previous = level;
      }
      CHECK_FALSE(decoder.read());
    }
    std::filesystem::remove_all(output);
  }
}

TEST_CASE("HDR output modes reject SDR input before creating a run") {
  const MaterializedFixture fixture{"planar_10bit_ffv1.mkv"};
  for (const auto format : {fe::ImageFormat::png_hdr, fe::ImageFormat::mp4_hdr}) {
    const auto output = uniqueOutputDirectory("no_hdr");
    fe::Config config;
    config.output.image_format = format;
    const auto run = fe::runExtraction({fixture.path(), output, config, {}, {}});
    CHECK(run.status == fe::ExtractionRunStatus::failed);
    CHECK(run.error.find("HLG or PQ") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(output));
  }
}

TEST_CASE("JPEG embeds an sRGB ICC profile only for tone-mapped HDR sources") {
  for (const auto* name : {"smpte2084.mkv", "arib-std-b67.mkv", "cfr_h264.mp4"}) {
    CAPTURE(name);
    const MaterializedFixture fixture{name};
    const auto output = uniqueOutputDirectory("jpeg_colour");
    fe::ProcessOptions options;
    options.max_frames = 2;
    options.fixed_frame_interval = 1;
    fe::Config config;
    config.output.image_format = fe::ImageFormat::jpg;
    const auto run = fe::runExtraction({fixture.path(), output, config, options, {}});
    INFO(run.error);
    REQUIRE(run.outputs_finalized);
    REQUIRE(run.output_paths);
    const auto path = run.output_paths->keyframe_dir / "keyframe_0001_000001.jpg";
    const auto jpg = readText(path);
    const auto tag = jpg.find("ICC_PROFILE");
    if (std::string_view{name} == "cfr_h264.mp4") {
      CHECK(tag == std::string::npos);
    } else {
      REQUIRE(tag != std::string::npos);
      REQUIRE(tag >= 4);
      CHECK(jpg.substr(tag - 4, 2) == "\xff\xe2");
      CHECK(jpg.substr(tag, 14) == std::string("ICC_PROFILE\0\1\1", 14));
      const auto length = AV_RB16(jpg.data() + tag - 2);
      REQUIRE(length > 16);
      REQUIRE(tag - 2 + length <= jpg.size());
      checkSrgbProfile(jpg.data() + tag + 14, length - 16U);
      const auto image = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
      REQUIRE(image.type() == CV_8UC3);
      const int gray = image.at<cv::Vec3b>(48, 32)[0];
      CHECK(std::abs(gray - (std::string_view{name} == "smpte2084.mkv" ? 39 : 54)) <= 2);
    }
    std::filesystem::remove_all(output);
  }
}

TEST_CASE("PNG and TIFF keep identical samples and label only HDR and tone-mapped images") {
  for (const auto* name : {"planar_10bit_ffv1.mkv", "planar_12bit_ffv1.mkv",
                           "cfr_h264.mp4", "arib-std-b67.mkv", "smpte2084.mkv"}) {
    CAPTURE(name);
    const MaterializedFixture fixture{name};
    const bool hdr = std::string_view{name} == "arib-std-b67.mkv"
        || std::string_view{name} == "smpte2084.mkv";
    for (auto depth : {fe::ImageDepth::automatic, fe::ImageDepth::eight, fe::ImageDepth::sixteen}) {
      const bool preserve = hdr && depth == fe::ImageDepth::automatic;
      const bool sixteen = depth == fe::ImageDepth::sixteen
          || (depth == fe::ImageDepth::automatic && std::string_view{name} != "cfr_h264.mp4");
      cv::Mat png;
      for (const auto base : {fe::ImageFormat::png, fe::ImageFormat::tiff}) {
        fe::Config config;
        config.output = {fe::withHdr(base, preserve), depth};
        const auto out = uniqueOutputDirectory("lossless");
        fe::ProcessOptions options;
        options.max_frames = 1;
        if (depth == fe::ImageDepth::eight) options.fixed_frame_interval = 2;
        const auto run = fe::runExtraction({fixture.path(), out, config, options, {}});
        INFO(run.error);
        REQUIRE(run.outputs_finalized);
        REQUIRE(run.output_paths);
        const auto path = run.output_paths->keyframe_dir / ("keyframe_0000_000000." + fe::toString(base));
        if (base == fe::ImageFormat::png) {
          png = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
          REQUIRE(png.type() == (sixteen ? CV_16UC3 : CV_8UC3));
          const auto bytes = readText(path);
          if (hdr && !preserve) {
            // sRGB, perceptual intent, including the length and CRC directly after IHDR.
            CHECK(bytes.substr(33, 13) == std::string("\0\0\0\1sRGB\0\xae\xce\x1c\xe9", 13));
            CHECK(bytes.find("cICP") == std::string::npos);
            CHECK(readText(run.output_paths->summary_path).find("Hable to sRGB") != std::string::npos);
            if (sixteen) {
              const double gray = png.at<cv::Vec3w>(4, 1)[0] / 65535.0;
              const auto linear = std::pow((gray + 0.055) / 1.055, 2.4);
              const bool pq = std::string_view{name} == "smpte2084.mkv";
              CHECK(std::abs(linear - (pq ? 0.020 : 0.037)) < 0.001);
              CHECK(png.at<cv::Vec3w>(4, 5)[0] < png.at<cv::Vec3w>(4, 2)[0]);
            }
          } else {
            CHECK(bytes.find("sRGB") == std::string::npos);
          }
        } else {
          std::unique_ptr<TIFF, decltype(&TIFFClose)> file{TIFFOpen(path.string().c_str(), "r"), TIFFClose};
          REQUIRE(file);
          std::uint16_t bits{}, compression{};
          REQUIRE(TIFFGetField(file.get(), TIFFTAG_BITSPERSAMPLE, &bits));
          REQUIRE(TIFFGetField(file.get(), TIFFTAG_COMPRESSION, &compression));
          REQUIRE(bits == (sixteen ? 16 : 8));
          const bool uncompressed = !preserve && sixteen;
          CHECK(compression == (uncompressed ? COMPRESSION_NONE : COMPRESSION_LZW));
          const auto summary = readText(run.output_paths->summary_path);
          CHECK(summary.find(uncompressed ? "uncompressed" : "LZW compression") != std::string::npos);
          std::uint32_t size{};
          void* data{};
          const bool tagged = TIFFGetField(file.get(), TIFFTAG_ICCPROFILE, &size, &data) != 0;
          REQUIRE(tagged == hdr);
          if (tagged && !preserve) {
            checkSrgbProfile(data, size);
          } else if (preserve) {
            std::unique_ptr<void, decltype(&cmsCloseProfile)> profile{
                cmsOpenProfileFromMem(data, size), cmsCloseProfile};
            REQUIRE(profile);
            const auto* signal = static_cast<const cmsVideoSignalType*>(
                cmsReadTag(profile.get(), cmsSigcicpTag));
            REQUIRE(signal);
            CHECK(signal->ColourPrimaries == AVCOL_PRI_BT2020);
            CHECK(signal->TransferCharacteristics == (std::string_view{name} == "arib-std-b67.mkv"
                ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_SMPTE2084));
            CHECK(signal->MatrixCoefficients == 0);
            CHECK(signal->VideoFullRangeFlag == 1);
          }
          cv::Mat rgb(png.size(), png.type());
          REQUIRE(TIFFScanlineSize(file.get()) == static_cast<tmsize_t>(rgb.step[0]));
          for (int y = 0; y < rgb.rows; ++y) {
            REQUIRE(TIFFReadScanline(file.get(), rgb.ptr(y), static_cast<std::uint32_t>(y)) == 1);
          }
          cv::cvtColor(rgb, rgb, cv::COLOR_RGB2BGR);
          CHECK(cv::norm(rgb, png, cv::NORM_INF) == 0);
        }
        std::filesystem::remove_all(out);
      }
    }
  }
}

TEST_CASE("metadata follows the original timeline across regions and leaves colour tags intact") {
  const MaterializedFixture fixture{"arib-std-b67.mkv"};
  const auto output = uniqueOutputDirectory("metadata");
  std::filesystem::create_directories(output);
  const auto video = output / "flight.mkv";
  std::filesystem::copy_file(fixture.path(), video);
  std::ofstream{output / "flight.SRT"}
      << "1\n00:00:00,000 --> 00:00:00,200\n2026-07-01 09:12:00.123\n"
         "[latitude: 40.0] [longitude: 1.5] [abs_alt: 90]\n\n"
         "2\n00:00:00,600 --> 00:00:00,800\n2026-07-01 09:12:01.723\n"
         "[latitude: -42.5] [longitude: 1.7] [abs_alt: -3]\n";
  fe::ProcessOptions options;
  options.regions = {{0, 0.2}, {0.6, 0.8}};
  options.fixed_frame_interval = 1;
  using enum fe::ImageFormat;
  for (const auto format : {jpg, png, png_hdr, tiff, tiff_hdr}) {
    CAPTURE(format);
    fe::Config config;
    config.output.image_format = format;
    const auto file = [&](bool enabled) {
      config.output.embed_metadata = enabled;
      const auto run = fe::runExtraction({video, output, config, options, {}});
      INFO(run.error);
      REQUIRE(run.outputs_finalized);
      REQUIRE(run.processing.regions_processed == 2);
      REQUIRE(run.output_paths);
      CHECK(fe::loadConfig(run.output_paths->config_path) == config);
      const auto path = [&](const char* name) {
        return run.output_paths->keyframe_dir
            / (std::string{name} + "." + fe::toString(fe::withHdr(format, false)));
      };
      CHECK(readText(path("keyframe_0001_000001")).find("2026:07:01") == std::string::npos);
      CHECK(readText(path("keyframe_0003_000004")).find("2026:07:01") == std::string::npos);
      return path("keyframe_0002_000003");
    };
    const auto plain = file(false);
    const auto tagged = file(true);
    CHECK(readText(plain).find("2026:07:01") == std::string::npos);
    const auto bytes = readText(tagged);
    CHECK(bytes.find("2026:07:01 09:12:01") != std::string::npos);
    CHECK(bytes.find("+00:00") == std::string::npos);
    if (fe::isTiff(format)) {
      std::unique_ptr<TIFF, decltype(&TIFFClose)> tif{TIFFOpen(tagged.string().c_str(), "r"), TIFFClose};
      REQUIRE(tif);
      std::uint32_t length{};
      void* profile{};
      REQUIRE(TIFFGetField(tif.get(), TIFFTAG_ICCPROFILE, &length, &profile));
      std::uint64_t gps{};
      REQUIRE(TIFFGetField(tif.get(), TIFFTAG_GPSIFD, &gps));
      REQUIRE(TIFFReadGPSDirectory(tif.get(), gps));
      char* ref{};
      double* lat{};
      REQUIRE(TIFFGetField(tif.get(), GPSTAG_LATITUDEREF, &ref));
      CHECK(std::string{ref} == "S");
      REQUIRE(TIFFGetField(tif.get(), GPSTAG_LATITUDE, &lat));
      CHECK(lat[0] == 42);
      CHECK(lat[1] == 30);
    } else {
      CHECK(bytes.find(format == jpg ? "Exif" : "eXIf") != std::string::npos);
      CHECK(bytes.find(format == jpg ? "ICC_PROFILE" : format == png ? "sRGB" : "cICP")
            != std::string::npos);
      const auto a = cv::imread(plain.string(), cv::IMREAD_UNCHANGED);
      const auto b = cv::imread(tagged.string(), cv::IMREAD_UNCHANGED);
      REQUIRE_FALSE(b.empty());
      CHECK(cv::norm(a, b, cv::NORM_INF) == 0);
    }
  }
  std::filesystem::remove_all(output);
}
