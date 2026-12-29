#include "manual_frame_exporter.hpp"
#include "platform.hpp"

#include "frame_extractor/detail/image_writer.hpp"
#include "frame_extractor/telemetry.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace frame_extractor::gui {
namespace {

constexpr double timestamp_tolerance_seconds = 1.0e-9;
constexpr std::string_view invalid_filename_characters{"<>:\"/\\|?*"};

ManualFrameSourceFactory requireSourceFactory(
    ManualFrameSourceFactory source_factory) {
  if (!source_factory) {
    throw std::invalid_argument("Manual frame source factory must be callable");
  }
  return source_factory;
}

bool isWindowsDeviceName(std::string_view name) {
  const auto extension = name.find('.');
  std::string base{name.substr(0U, extension)};
  for (char& character : base) {
    if (character >= 'a' && character <= 'z') {
      character = static_cast<char>(character - 'a' + 'A');
    }
  }
  if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") {
    return true;
  }
  return base.size() == 4U
      && (base.starts_with("COM") || base.starts_with("LPT"))
      && base.back() >= '1' && base.back() <= '9';
}

std::string sanitizedVideoStem(const std::filesystem::path& input_video) {
  std::string result = pathToUtf8(input_video.stem());
  std::ranges::replace_if(result, [](char character) {
    const auto byte = static_cast<unsigned char>(character);
    return byte < 32U || byte == 127U
        || invalid_filename_characters.find(character) != std::string_view::npos;
  }, '_');
  while (!result.empty() && (result.back() == ' ' || result.back() == '.')) {
    result.pop_back();
  }
  if (result.empty() || result == "." || result == "..") {
    return "video";
  }
  if (isWindowsDeviceName(result)) {
    result.insert(result.begin(), '_');
  }
  return result;
}

std::string canonicalSourceKey(const std::filesystem::path& input_video) {
  std::error_code error;
  auto canonical = std::filesystem::weakly_canonical(input_video, error);
  if (error) {
    error.clear();
    canonical = std::filesystem::absolute(input_video, error);
  }
  return pathToUtf8((error ? input_video : canonical).lexically_normal());
}

std::uint64_t fnv1a(std::string_view value) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const char raw_character : value) {
    hash ^= static_cast<unsigned char>(raw_character);
    hash *= 1099511628211ULL;
  }
  return hash;
}

std::filesystem::path sourceDirectoryName(const std::filesystem::path& input_video) {
  std::ostringstream name;
  name << sanitizedVideoStem(input_video) << '-' << std::hex << std::setfill('0')
       << std::setw(16) << fnv1a(canonicalSourceKey(input_video));
  return pathFromUtf8(name.str());
}

std::filesystem::path outputPath(
    const std::filesystem::path& directory,
    const DecodedFrame& frame,
    ImageFormat image_format, bool high_depth, bool embed_drone_metadata) {
  std::ostringstream filename;
  // Seek-derived frame ordinals can collide on variable-rate video. Use the
  // source timestamp directly, without rounding it to a frame rate or seconds.
  if (frame.pts) {
    filename << "frame_pts_" << std::setfill('0') << std::setw(20) << *frame.pts;
  } else {
    filename << "frame_" << std::setfill('0') << std::setw(6)
             << std::max<std::int64_t>(0, frame.decoded_frame_index);
  }
  if (isHdrFormat(image_format)) filename << "_hdr";
  else if (high_depth) filename << "_16bit";
  // Keep captures with embedded metadata apart from those without it.
  if (embed_drone_metadata) filename << "_gps";
  filename << '.' << toString(withHdr(image_format, false));
  return directory / filename.str();
}

// A missing or unreadable telemetry track is not an error: the frame is saved
// without it.
std::optional<FrameTelemetry> telemetryForFrame(
    const std::filesystem::path& input_video,
    const ManualDroneMetadata& drone_metadata,
    const DecodedFrame& frame) {
  try {
    const auto telemetry =
        loadDroneTelemetry(input_video, drone_metadata.source, drone_metadata.srt_file).telemetry;
    if (!telemetry) {
      return std::nullopt;
    }
    const FrameTelemetry* sample = frame.ptsSeconds()
        ? telemetry->nearest(*frame.ptsSeconds())
        : telemetry->atIndex(frame.decoded_frame_index);
    if (sample == nullptr || !sample->hasEmbeddableData()) {
      return std::nullopt;
    }
    return *sample;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

bool existingRegularFile(const std::filesystem::path& path) {
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error) {
    throw std::runtime_error(
        "Cannot inspect manual frame output: " + error.message());
  }
  if (!exists) {
    return false;
  }
  if (!std::filesystem::is_regular_file(path, error)) {
    if (error) {
      throw std::runtime_error(
          "Cannot inspect manual frame output: " + error.message());
    }
    throw std::runtime_error(
        "Manual frame output path is not a file: " + path.string());
  }
  return true;
}

}  // namespace

class ManualFrameExporter::Impl {
 public:
  explicit Impl(ManualFrameSourceFactory source_factory)
      : source_factory_{requireSourceFactory(std::move(source_factory))} {}

  ~Impl() { join(); }

  bool start(
      std::filesystem::path input_video,
      std::filesystem::path output_directory,
      double timestamp_seconds,
      ImageFormat image_format, ImageDepth depth,
      ManualDroneMetadata drone_metadata) {
    reapFinished();
    if (worker_.joinable()) {
      return false;
    }

    if (input_video.empty() || output_directory.empty()
        || !std::isfinite(timestamp_seconds) || timestamp_seconds < 0.0) {
      std::lock_guard lock{mutex_};
      snapshot_ = ManualFrameExportSnapshot{
          .phase = ManualFrameExportPhase::failed,
          .error = "Manual frame export requires a video, output folder, and valid time."};
      return false;
    }

    {
      std::lock_guard lock{mutex_};
      snapshot_ = ManualFrameExportSnapshot{
          .phase = ManualFrameExportPhase::saving};
    }
    worker_done_.store(false, std::memory_order_relaxed);

    try {
      worker_ = std::thread{
          [this,
           input_video = std::move(input_video),
           output_directory = std::move(output_directory),
           timestamp_seconds,
           image_format, depth,
           drone_metadata = std::move(drone_metadata)] {
            run(
                input_video,
                output_directory,
                timestamp_seconds,
                image_format, depth, drone_metadata);
          }};
    } catch (const std::exception& error) {
      std::lock_guard lock{mutex_};
      snapshot_.phase = ManualFrameExportPhase::failed;
      snapshot_.error = error.what();
      worker_done_.store(true, std::memory_order_release);
      return false;
    }
    return true;
  }

  void reset() {
    reapFinished();
    if (worker_.joinable()) {
      return;
    }
    std::lock_guard lock{mutex_};
    snapshot_ = {};
  }

  ManualFrameExportSnapshot takeSnapshot() {
    reapFinished();
    std::lock_guard lock{mutex_};
    return snapshot_;
  }

  void join() {
    if (worker_.joinable()) {
      worker_.join();
    }
  }

 private:
  void run(
      const std::filesystem::path& input_video,
      const std::filesystem::path& output_directory,
      double target_seconds,
      ImageFormat image_format, ImageDepth depth,
      const ManualDroneMetadata& drone_metadata) noexcept {
    ManualFrameExportSnapshot result;
    try {
      const auto frame_directory = output_directory / "manual_frames"
          / sourceDirectoryName(input_video);
      auto source = source_factory_(input_video);
      if (!source) {
        throw std::runtime_error("Manual frame source factory returned no source");
      }
      if (!source->seekToSeconds(target_seconds) && target_seconds > 0.0) {
        throw std::runtime_error("Video source does not support seeking");
      }

      std::optional<DecodedFrame> selected;
      double selected_timestamp{};
      while (auto frame = source->read()) {
        const double timestamp = relativeTimestampSeconds(*frame, source->info());
        if (timestamp + timestamp_tolerance_seconds >= target_seconds) {
          selected_timestamp = timestamp;
          selected = std::move(*frame);
          break;
        }
      }
      if (!selected) {
        throw std::runtime_error("No video frame exists at or after the selected time");
      }

      const OutputConfig output{image_format, depth};
      output.validate();
      const bool high_depth = output.use16Bit(source->info().source_bit_depth);
      const auto output_path = outputPath(
          frame_directory, *selected, image_format, high_depth, drone_metadata.embed);
      const bool already_exists = existingRegularFile(output_path);

      if (!already_exists) {
        const auto telemetry = drone_metadata.embed
            ? telemetryForFrame(input_video, drone_metadata, *selected)
            : std::optional<FrameTelemetry>{};
        detail::ImageFileWriter{image_format}.writeAtomically(
            output_path,
            isHdrFormat(image_format) ? selected->hdrBgr16()
                : high_depth ? selected->sdrBgr16() : selected->fullBgr(),
            selected->hdrColor(),
            telemetry ? &*telemetry : nullptr);
      }

      result = ManualFrameExportSnapshot{
          .phase = ManualFrameExportPhase::complete,
          .output_path = output_path,
          .decoded_frame_index = selected->decoded_frame_index,
          .timestamp_seconds = selected_timestamp,
          .already_exists = already_exists};
    } catch (const std::exception& error) {
      result = ManualFrameExportSnapshot{
          .phase = ManualFrameExportPhase::failed,
          .error = error.what()};
    } catch (...) {
      result = ManualFrameExportSnapshot{
          .phase = ManualFrameExportPhase::failed,
          .error = "Manual frame export failed"};
    }
    // Publish the result only after decoder cleanup, when a new export can start.
    std::lock_guard lock{mutex_};
    snapshot_ = std::move(result);
    worker_done_.store(true, std::memory_order_release);
  }

  void reapFinished() {
    if (worker_.joinable() && worker_done_.load(std::memory_order_acquire)) {
      worker_.join();
    }
  }

  ManualFrameSourceFactory source_factory_;
  std::mutex mutex_;
  ManualFrameExportSnapshot snapshot_;
  std::thread worker_;
  std::atomic_bool worker_done_{false};
};

ManualFrameExporter::ManualFrameExporter()
    : ManualFrameExporter{[](const std::filesystem::path& input_video) {
        return std::make_unique<VideoDecoder>(
            input_video,
            VideoDecoderOptions{.defer_full_bgr = true});
      }} {}

ManualFrameExporter::ManualFrameExporter(
    ManualFrameSourceFactory source_factory)
    : impl_{std::make_unique<Impl>(std::move(source_factory))} {}

ManualFrameExporter::~ManualFrameExporter() = default;

bool ManualFrameExporter::start(
    std::filesystem::path input_video,
    std::filesystem::path output_directory,
    double timestamp_seconds,
    ImageFormat image_format, ImageDepth depth,
    ManualDroneMetadata drone_metadata) {
  return impl_->start(
      std::move(input_video),
      std::move(output_directory),
      timestamp_seconds,
      image_format, depth, std::move(drone_metadata));
}

void ManualFrameExporter::reset() { impl_->reset(); }

ManualFrameExportSnapshot ManualFrameExporter::takeSnapshot() {
  return impl_->takeSnapshot();
}

void ManualFrameExporter::join() { impl_->join(); }

}  // namespace frame_extractor::gui
