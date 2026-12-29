#include "extraction_controller.hpp"
#include "fixture_support.hpp"
#include "manual_frame_exporter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <opencv2/imgcodecs.hpp>

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>

namespace fe = frame_extractor;
namespace gui = frame_extractor::gui;
using frame_extractor::test::MaterializedFixture;

namespace {

gui::RunSnapshot waitForTerminal(gui::ExtractionController& controller) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < deadline) {
    auto snapshot = controller.takeSnapshot();
    if (gui::isTerminal(snapshot.phase)) {
      return snapshot;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  throw std::runtime_error("extraction controller did not finish before the test timeout");
}

std::filesystem::path uniqueOutputDirectory(std::string_view label) {
  return std::filesystem::temp_directory_path()
      / ("frame_extractor_controller_" + std::string{label} + "_"
         + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
}

}  // namespace

TEST_CASE("extraction controller completes and publishes output") {
  const MaterializedFixture fixture{"cfr_h264.mp4"};
  const auto output = uniqueOutputDirectory("complete");
  gui::ExtractionController controller;
  fe::ProcessOptions options;
  options.fixed_frame_interval = 8U;

  REQUIRE(controller.start(
      fixture.path(), output, fe::Config{}, options, fe::RunOutputOptions{}));
  const auto snapshot = waitForTerminal(controller);

  CHECK(snapshot.phase == gui::RunPhase::complete);
  REQUIRE(snapshot.outcome);
  CHECK(snapshot.outcome->processed_frames > 0U);
  CHECK(snapshot.outcome->selected_keyframes > 0U);
  CHECK(snapshot.outcome->outputs_finalized);
  CHECK(std::filesystem::is_regular_file(
      std::filesystem::path{snapshot.run_directory} / "summary.txt"));

  controller.join();
  std::filesystem::remove_all(output);
}

TEST_CASE("live preview and thumbnails match native-size HDR patches at both PNG depths") {
  const MaterializedFixture fixture{"smpte2084.mkv"};
  const auto output = uniqueOutputDirectory("srgb");
  for (auto depth : {fe::ImageDepth::eight, fe::ImageDepth::sixteen}) {
    gui::ExtractionController controller;
    fe::Config config;
    config.output = {fe::ImageFormat::png, depth};
    fe::ProcessOptions options;
    options.fixed_frame_interval = 1;
    options.max_frames = 2;
    REQUIRE(controller.start(fixture.path(), output, config, options, {}));
    // Collect the last preview and both thumbnails in a single snapshot.
    controller.join();
    const auto snapshot = controller.takeSnapshot();
    INFO(snapshot.error);
    REQUIRE(snapshot.phase == gui::RunPhase::complete);
    REQUIRE(snapshot.preview);
    REQUIRE(snapshot.preview->decoded_frame_index == 1);
    REQUIRE(snapshot.thumbnails.size() == 2);
    const auto path = std::filesystem::path{snapshot.run_directory}
        / "keyframes" / "keyframe_0001_000001.png";
    auto image = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
    const bool sixteen = depth == fe::ImageDepth::sixteen;
    REQUIRE(image.type() == (sixteen ? CV_16UC3 : CV_8UC3));
    gui::ManualFrameExporter manual;
    REQUIRE(manual.start(fixture.path(), output, snapshot.preview->timestamp_seconds,
                         {fe::ImageFormat::png, depth}));
    manual.join();
    const auto capture = manual.takeSnapshot();
    REQUIRE(capture.phase == gui::ManualFrameExportPhase::complete);
    const auto saved = cv::imread(capture.output_path.string(), cv::IMREAD_UNCHANGED);
    REQUIRE(saved.type() == image.type());
    CHECK(cv::norm(image, saved, cv::NORM_INF) == 0);
    if (sixteen) image.convertTo(image, CV_8U, 1.0 / 257.0);
    CHECK(cv::norm(image, snapshot.preview->bgr, cv::NORM_INF) <= (sixteen ? 1 : 0));
    CHECK(cv::norm(image, snapshot.thumbnails.back().bgr, cv::NORM_INF) <= (sixteen ? 1 : 0));
  }
  std::filesystem::remove_all(output);
}

TEST_CASE("desktop extraction keeps previews small and saves the full source resolution") {
  const MaterializedFixture fixture{"hd_h264.mp4"};
  const auto output = uniqueOutputDirectory("preview_size");
  gui::ExtractionController controller;
  fe::Config config;
  config.output.image_format = fe::ImageFormat::jpg;
  fe::ProcessOptions options;
  options.fixed_frame_interval = 1;
  options.max_frames = 2;
  REQUIRE(controller.start(fixture.path(), output, config, options, {}));
  controller.join();
  const auto snapshot = controller.takeSnapshot();
  INFO(snapshot.error);
  REQUIRE(snapshot.phase == gui::RunPhase::complete);
  REQUIRE(snapshot.preview);
  CHECK(snapshot.preview->bgr.size() == cv::Size{960, 540});
  REQUIRE(snapshot.thumbnails.size() == 2);
  CHECK(snapshot.thumbnails.back().bgr.size() == cv::Size{240, 135});
  const auto path = std::filesystem::path{snapshot.run_directory}
      / "keyframes" / "keyframe_0001_000001.jpg";
  const auto image = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
  CHECK(image.size() == cv::Size{1920, 1080});
  std::filesystem::remove_all(output);
}

TEST_CASE("extraction controller reports decoder failures") {
  const auto output = uniqueOutputDirectory("failure");
  gui::ExtractionController controller;

  REQUIRE(controller.start(
      output / "missing.mp4",
      output,
      fe::Config{},
      fe::ProcessOptions{},
      fe::RunOutputOptions{}));
  const auto snapshot = waitForTerminal(controller);

  CHECK(snapshot.phase == gui::RunPhase::failed);
  CHECK(snapshot.status == "Extraction failed.");
  CHECK_FALSE(snapshot.error.empty());
  REQUIRE(snapshot.outcome);
  CHECK_FALSE(snapshot.outcome->outputs_finalized);
  CHECK(snapshot.run_directory.empty());

  controller.join();
  std::filesystem::remove_all(output);
}
