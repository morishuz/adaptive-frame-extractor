#include "manual_frame_exporter.hpp"
#include "fixture_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fe = frame_extractor;
namespace gui = frame_extractor::gui;

namespace {

struct TestDirectory {
  explicit TestDirectory(std::string_view label)
      : path{std::filesystem::temp_directory_path()
             / (std::string{label} + '_'
                + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()))} {}

  ~TestDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }

  std::filesystem::path path;
};

struct FakeSourceState {
  std::mutex mutex;
  std::condition_variable changed;
  bool block_reads{};
  bool read_started{};
  bool release_read{};
  bool panorama{};
  double seek_target{-1.0};
  std::vector<double> timestamps{2.75, 3.0, 3.25};
};

class FakeSource final : public fe::FrameSource {
 public:
  explicit FakeSource(std::shared_ptr<FakeSourceState> state)
      : state_{std::move(state)} {
    info_.width = state_->panorama ? 256 : 31;
    info_.height = state_->panorama ? 128 : 19;
    info_.time_base = {1, 1000};
    info_.average_frame_rate = {4, 1};
    info_.duration_seconds = 4.0;
  }

  [[nodiscard]] const fe::VideoInfo& info() const override { return info_; }

  [[nodiscard]] std::optional<fe::DecodedFrame> read() override {
    {
      std::unique_lock lock{state_->mutex};
      state_->read_started = true;
      state_->changed.notify_all();
      state_->changed.wait(lock, [this] {
        return !state_->block_reads || state_->release_read;
      });
    }
    if (next_frame_ >= state_->timestamps.size()) {
      return std::nullopt;
    }
    const double timestamp = state_->timestamps[next_frame_++];
    fe::DecodedFrame frame;
    frame.bgr = cv::Mat(
        info_.height,
        info_.width,
        CV_8UC3,
        cv::Scalar{20.0 + static_cast<double>(next_frame_), 80.0, 140.0});
    frame.decoded_frame_index = static_cast<std::int64_t>(
        std::llround(timestamp * 4.0));
    frame.pts = static_cast<std::int64_t>(std::llround(timestamp * 1000.0));
    frame.time_base = info_.time_base;
    return frame;
  }

  bool seekToSeconds(double seconds) override {
    std::lock_guard lock{state_->mutex};
    state_->seek_target = seconds;
    next_frame_ = 0U;
    return true;
  }

 private:
  std::shared_ptr<FakeSourceState> state_;
  fe::VideoInfo info_;
  std::size_t next_frame_{};
};

gui::ManualFrameExportSnapshot waitForTerminal(gui::ManualFrameExporter& exporter) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
  while (std::chrono::steady_clock::now() < deadline) {
    auto snapshot = exporter.takeSnapshot();
    if (snapshot.phase == gui::ManualFrameExportPhase::complete
        || snapshot.phase == gui::ManualFrameExportPhase::failed) {
      return snapshot;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }
  throw std::runtime_error("Timed out waiting for manual frame export");
}

}  // namespace

TEST_CASE("manual frame exporter seeks and saves the first frame at or after the target") {
  TestDirectory output{"frame_extractor_manual_export"};
  const auto state = std::make_shared<FakeSourceState>();
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) {
        return std::make_unique<FakeSource>(state);
      }};

  REQUIRE(exporter.start(
      output.path / "film?cut.mov",
      output.path,
      3.1,
      {fe::ImageFormat::png}));
  const auto snapshot = waitForTerminal(exporter);
  REQUIRE(snapshot.phase == gui::ManualFrameExportPhase::complete);
  REQUIRE(snapshot.decoded_frame_index);
  REQUIRE(snapshot.timestamp_seconds);
  CHECK(*snapshot.decoded_frame_index == 13);
  CHECK(*snapshot.timestamp_seconds == 3.25);
  const auto source_directory =
      snapshot.output_path.parent_path().filename().string();
  CHECK(source_directory.starts_with("film_cut-"));
  CHECK(source_directory.size() == std::string{"film_cut-"}.size() + 16U);
  CHECK(snapshot.output_path.filename() == "frame_pts_00000000000000003250.png");
  CHECK_FALSE(snapshot.already_exists);
  CHECK(state->seek_target == 3.1);

  const cv::Mat saved = cv::imread(snapshot.output_path.string(), cv::IMREAD_COLOR);
  REQUIRE_FALSE(saved.empty());
  CHECK(saved.cols == 31);
  CHECK(saved.rows == 19);
}

TEST_CASE("manual frame exporter separates videos that share a filename") {
  TestDirectory output{"frame_extractor_manual_sources"};
  const auto state = std::make_shared<FakeSourceState>();
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) {
        return std::make_unique<FakeSource>(state);
      }};

  REQUIRE(exporter.start(
      output.path / "first" / "video.mov",
      output.path,
      3.0,
      {fe::ImageFormat::jpg}));
  const auto first = waitForTerminal(exporter);
  REQUIRE(first.phase == gui::ManualFrameExportPhase::complete);
  exporter.reset();
  REQUIRE(exporter.start(
      output.path / "second" / "video.mov",
      output.path,
      3.0,
      {fe::ImageFormat::jpg}));
  const auto second = waitForTerminal(exporter);
  REQUIRE(second.phase == gui::ManualFrameExportPhase::complete);

  CHECK(first.output_path.filename() == second.output_path.filename());
  CHECK(first.output_path.parent_path() != second.output_path.parent_path());
  CHECK(std::filesystem::is_regular_file(first.output_path));
  CHECK(std::filesystem::is_regular_file(second.output_path));
}

TEST_CASE("manual frame exporter neutralizes Windows device names") {
  TestDirectory output{"frame_extractor_manual_reserved_name"};
  const auto state = std::make_shared<FakeSourceState>();
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) {
        return std::make_unique<FakeSource>(state);
      }};

  REQUIRE(exporter.start(
      "con.archive.mov", output.path, 3.0, {fe::ImageFormat::jpg}));
  const auto snapshot = waitForTerminal(exporter);
  REQUIRE(snapshot.phase == gui::ManualFrameExportPhase::complete);
  CHECK(snapshot.output_path.parent_path().filename().string().starts_with(
      "_con.archive-"));
}

TEST_CASE("manual frame exporter treats an existing capture as success without rewriting it") {
  TestDirectory output{"frame_extractor_manual_collision"};
  const auto state = std::make_shared<FakeSourceState>();
  std::size_t source_factory_calls{};
  gui::ManualFrameExporter exporter{
      [state, &source_factory_calls](const std::filesystem::path&) {
        ++source_factory_calls;
        return std::make_unique<FakeSource>(state);
      }};

  REQUIRE(exporter.start(
      "video.mov", output.path, 3.0, {fe::ImageFormat::jpg}));
  const auto first = waitForTerminal(exporter);
  REQUIRE(first.phase == gui::ManualFrameExportPhase::complete);
  REQUIRE_FALSE(first.already_exists);
  {
    std::ofstream sentinel{first.output_path, std::ios::binary | std::ios::trunc};
    REQUIRE(sentinel.good());
    sentinel << "existing manual frame";
  }
  exporter.reset();
  REQUIRE(exporter.start(
      "video.mov", output.path, 3.0, {fe::ImageFormat::jpg}));
  const auto second = waitForTerminal(exporter);
  REQUIRE(second.phase == gui::ManualFrameExportPhase::complete);

  CHECK(first.output_path.filename() == "frame_pts_00000000000000003000.jpg");
  CHECK(second.output_path == first.output_path);
  CHECK(second.already_exists);
  CHECK(source_factory_calls == 2U);
  CHECK(std::filesystem::is_regular_file(first.output_path));
  std::ifstream contents{second.output_path, std::ios::binary};
  CHECK(std::string{
      std::istreambuf_iterator<char>{contents},
      std::istreambuf_iterator<char>{}} == "existing manual frame");
}

TEST_CASE("manual frame exporter rejects another export while busy") {
  TestDirectory output{"frame_extractor_manual_busy"};
  const auto state = std::make_shared<FakeSourceState>();
  state->block_reads = true;
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) {
        return std::make_unique<FakeSource>(state);
      }};

  REQUIRE(exporter.start(
      "video.mov", output.path, 3.0, {fe::ImageFormat::jpg}));
  bool read_started = false;
  {
    std::unique_lock lock{state->mutex};
    read_started = state->changed.wait_for(
        lock, std::chrono::seconds{3}, [state] { return state->read_started; });
  }
  CHECK_FALSE(exporter.start(
      "other.mov", output.path, 1.0, {fe::ImageFormat::png}));
  {
    std::lock_guard lock{state->mutex};
    state->release_read = true;
  }
  state->changed.notify_all();
  REQUIRE(read_started);
  CHECK(waitForTerminal(exporter).phase == gui::ManualFrameExportPhase::complete);
}

TEST_CASE("manual frame exporter reports source failures") {
  TestDirectory output{"frame_extractor_manual_failure"};
  gui::ManualFrameExporter exporter{
      [](const std::filesystem::path&) -> std::unique_ptr<fe::FrameSource> {
        throw std::runtime_error("decoder unavailable");
      }};

  REQUIRE(exporter.start(
      "video.mov", output.path, 1.0, {fe::ImageFormat::jpg}));
  const auto snapshot = waitForTerminal(exporter);
  CHECK(snapshot.phase == gui::ManualFrameExportPhase::failed);
  CHECK(snapshot.error.find("decoder unavailable") != std::string::npos);
  CHECK(snapshot.output_path.empty());
}

TEST_CASE("manual exports distinguish frames with colliding seek ordinals") {
  TestDirectory output{"frame_extractor_manual_vfr"};
  const auto state = std::make_shared<FakeSourceState>();
  // Both timestamps round to ordinal zero in this source's seek estimate.
  state->timestamps = {0.0, 0.04};
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) {
        return std::make_unique<FakeSource>(state);
      }};
  REQUIRE(exporter.start("vfr.mov", output.path, 0.0, {fe::ImageFormat::png}));
  const auto first = waitForTerminal(exporter);
  REQUIRE(first.phase == gui::ManualFrameExportPhase::complete);
  REQUIRE(exporter.start("vfr.mov", output.path, 0.04, {fe::ImageFormat::png}));
  const auto second = waitForTerminal(exporter);
  REQUIRE(second.phase == gui::ManualFrameExportPhase::complete);
  REQUIRE(first.decoded_frame_index == second.decoded_frame_index);
  CHECK(first.output_path != second.output_path);
  CHECK_FALSE(second.already_exists);
  CHECK(std::filesystem::is_regular_file(first.output_path));
  CHECK(std::filesystem::is_regular_file(second.output_path));
  const auto first_image = cv::imread(first.output_path.string());
  const auto second_image = cv::imread(second.output_path.string());
  REQUIRE_FALSE(first_image.empty());
  REQUIRE_FALSE(second_image.empty());
  CHECK(cv::norm(first_image, second_image, cv::NORM_INF) > 0.0);
  REQUIRE(exporter.start("vfr.mov", output.path, 0.04, {fe::ImageFormat::png}));
  const auto repeated = waitForTerminal(exporter);
  CHECK(repeated.output_path == second.output_path);
  CHECK(repeated.already_exists);
}

TEST_CASE("manual export uses the original timestamp of a real VFR frame") {
  const fe::test::MaterializedFixture fixture{"vfr_timing.mov"};
  TestDirectory output{"frame_extractor_manual_real_vfr"};
  fe::VideoDecoder decoder{fixture.path()};
  std::optional<fe::DecodedFrame> last;
  while (auto frame = decoder.read()) {
    last = std::move(frame);
  }
  REQUIRE(last);
  REQUIRE(last->pts);
  gui::ManualFrameExporter exporter;
  REQUIRE(exporter.start(
      fixture.path(), output.path,
      fe::relativeTimestampSeconds(*last, decoder.info()), {fe::ImageFormat::png}));
  const auto saved = waitForTerminal(exporter);
  REQUIRE(saved.phase == gui::ManualFrameExportPhase::complete);
  const auto timestamp = std::to_string(*last->pts);
  CHECK(saved.output_path.filename()
        == "frame_pts_" + std::string(20U - timestamp.size(), '0') + timestamp + ".png");
  const auto image = cv::imread(saved.output_path.string());
  REQUIRE_FALSE(image.empty());
  CHECK(cv::norm(image, last->fullBgr(), cv::NORM_INF) == 0.0);
}

TEST_CASE("manual HDR and standard PNG captures coexist at the same timestamp") {
  const fe::test::MaterializedFixture fixture{"arib-std-b67.mkv"};
  TestDirectory output{"frame_extractor_manual_hdr"};
  gui::ManualFrameExporter exporter;
  REQUIRE(exporter.start(fixture.path(), output.path, 0.0, {fe::ImageFormat::png}));
  const auto sdr = waitForTerminal(exporter);
  REQUIRE(sdr.phase == gui::ManualFrameExportPhase::complete);
  REQUIRE(exporter.start(fixture.path(), output.path, 0.0, {fe::ImageFormat::png_hdr}));
  const auto hdr = waitForTerminal(exporter);
  REQUIRE(hdr.phase == gui::ManualFrameExportPhase::complete);
  CHECK(sdr.output_path != hdr.output_path);
  CHECK(cv::imread(sdr.output_path.string(), cv::IMREAD_UNCHANGED).type() == CV_16UC3);
  REQUIRE(exporter.start(fixture.path(), output.path, 0.0, {fe::ImageFormat::png, fe::ImageDepth::eight}));
  const auto eight = waitForTerminal(exporter);
  REQUIRE(eight.phase == gui::ManualFrameExportPhase::complete);
  CHECK(eight.output_path != sdr.output_path);
  CHECK(cv::imread(eight.output_path.string(), cv::IMREAD_UNCHANGED).type() == CV_8UC3);
  REQUIRE(exporter.start(fixture.path(), output.path, 0.0, {fe::ImageFormat::tiff_hdr}));
  const auto tiff = waitForTerminal(exporter);
  REQUIRE(tiff.phase == gui::ManualFrameExportPhase::complete);
  CHECK(tiff.output_path.extension() == ".tiff");
  CHECK(cv::imread(hdr.output_path.string(), cv::IMREAD_UNCHANGED).type() == CV_16UC3);
}

TEST_CASE("a corrected DJI sidecar updates a manual capture without replacing the plain one") {
  const fe::test::MaterializedFixture fixture{"cfr_h264.mp4"};
  TestDirectory output{"manual_metadata"};
  std::filesystem::create_directories(output.path);
  const auto video = output.path / "flight.mp4";
  std::filesystem::copy_file(fixture.path(), video);
  gui::ManualFrameExporter exporter;
  const auto capture = [&](bool embed) {
    REQUIRE(exporter.start(video, output.path, 0, {fe::ImageFormat::jpg, fe::ImageDepth::eight, embed}));
    const auto saved = waitForTerminal(exporter);
    REQUIRE(saved.phase == gui::ManualFrameExportPhase::complete);
    return saved;
  };
  const auto plain = capture(false);
  const auto sidecar = output.path / "flight.srt";
  const auto write = [&](int lat) {
    std::ofstream{sidecar} << "1\n00:00:00,000 --> 00:00:00,083\n[latitude: "
                           << lat << "] [longitude: 5.5]\n";
  };
  write(14);
  const auto first = capture(true);
  CHECK_FALSE(first.missing_gps);
  REQUIRE(first.output_path != plain.output_path);
  const auto read = [](const auto& path) {
    std::ifstream f{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
  };
  const auto original = read(first.output_path);
  REQUIRE(original.find("Exif") != std::string::npos);
  write(27);
  const auto corrected = capture(true);
  CHECK_FALSE(corrected.already_exists);
  CHECK(corrected.output_path == first.output_path);
  CHECK(read(corrected.output_path) != original);
  std::ofstream{sidecar} << "1\n00:00:00,000 --> 00:00:00,083\n[latitude: 0] [longitude: 0]\n";
  const auto missing = capture(true);
  CHECK(missing.missing_gps);
  CHECK_FALSE(missing.already_exists);
  CHECK(missing.output_path == first.output_path);
  CHECK(read(first.output_path).find("Exif") == std::string::npos);
  CHECK(capture(false).already_exists);
  CHECK(read(plain.output_path).find("Exif") == std::string::npos);
}

TEST_CASE("manual panoramas preserve GPano without reusing an untagged capture") {
  TestDirectory output{"manual_panorama"};
  const auto state = std::make_shared<FakeSourceState>();
  state->panorama = true;
  gui::ManualFrameExporter exporter{
      [state](const std::filesystem::path&) { return std::make_unique<FakeSource>(state); }};
  fe::OutputConfig config{fe::ImageFormat::png};
  const auto capture = [&] {
    REQUIRE(exporter.start(output.path / "panorama.mp4", output.path, 3.1, config));
    auto snapshot = waitForTerminal(exporter);
    REQUIRE(snapshot.phase == gui::ManualFrameExportPhase::complete);
    return snapshot;
  };
  const auto plain = capture();
  config.sphere.enabled = true;
  const auto tagged = capture();
  CHECK(tagged.output_path != plain.output_path);
  CHECK_FALSE(tagged.already_exists);
  std::ifstream f{tagged.output_path, std::ios::binary};
  const std::string bytes{std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
  CHECK(bytes.find("GPano:ProjectionType") != std::string::npos);
  CHECK(capture().already_exists);
}
