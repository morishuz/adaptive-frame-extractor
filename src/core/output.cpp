#include "frame_extractor/output.hpp"

#include "async_image_writer.hpp"
#include "run_files.hpp"
#include "video_writer.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace frame_extractor {
namespace {

std::tm localTime(std::time_t value) {
  std::tm result{};
#ifdef _WIN32
  localtime_s(&result, &value);
#else
  localtime_r(&value, &result);
#endif
  return result;
}

}  // namespace

RunPaths createRunPaths(const std::filesystem::path& base_output_dir) {
  if (base_output_dir.empty()) {
    throw std::invalid_argument("output directory must not be empty");
  }
  std::error_code error;
  std::filesystem::create_directories(base_output_dir, error);
  if (error) {
    throw std::runtime_error("Cannot create output directory: " + error.message());
  }

  const auto now = std::chrono::system_clock::now();
  const auto time = std::chrono::system_clock::to_time_t(now);
  const auto local = localTime(time);
  std::ostringstream stem;
  stem << std::put_time(&local, "%Y%m%d_%H%M%S");

  std::filesystem::path run_dir;
  for (std::size_t suffix = 0;; ++suffix) {
    std::ostringstream name;
    name << stem.str();
    if (suffix > 0U) {
      name << '_' << std::setfill('0') << std::setw(2) << suffix;
    }
    run_dir = base_output_dir / name.str();
    error.clear();
    if (std::filesystem::create_directory(run_dir, error)) {
      break;
    }
    if (error && error != std::errc::file_exists) {
      throw std::runtime_error("Cannot create run directory: " + error.message());
    }
  }

  const auto keyframe_dir = run_dir / "keyframes";
  if (!std::filesystem::create_directory(keyframe_dir, error) || error) {
    std::error_code cleanup_error;
    std::filesystem::remove_all(run_dir, cleanup_error);
    throw std::runtime_error("Cannot create keyframe directory: " + error.message());
  }
  return RunPaths{
      run_dir,
      keyframe_dir,
      run_dir / "config.yaml",
      run_dir / "keyframes.csv",
      run_dir / "summary.txt"};
}

RunOutputWriter::RunOutputWriter(
    const std::filesystem::path& base_output_dir,
    const Config& config,
    RunOutputOptions options)
    : output_{config.output},
      options_{options},
      paths_{createRunPaths(base_output_dir)} {
  try {
    output_.validate();
    detail::writeConfigSnapshot(paths_, config);
    if (isVideoFormat(output_.image_format)) {
      options_.group_keyframes_by_region = false;
      video_writer_ = std::make_unique<detail::VideoWriter>(paths_.keyframe_dir / "keyframes.mp4");
    } else {
      image_writer_ = std::make_unique<detail::AsyncImageWriter>(output_.image_format);
    }
  } catch (...) {
    std::error_code error;
    std::filesystem::remove_all(paths_.run_dir, error);
    throw;
  }
}

RunOutputWriter::~RunOutputWriter() = default;

std::optional<FrameTelemetry> RunOutputWriter::telemetryFor(const SelectedFrame& selected) const {
  if (!options_.drone_telemetry) {
    return std::nullopt;
  }
  const auto seconds = selected.ptsSeconds();
  const auto* sample = seconds
      ? options_.drone_telemetry->nearest(*seconds)
      : options_.drone_telemetry->atIndex(selected.decoded_frame_index);
  if (sample == nullptr || !sample->hasEmbeddableData()) {
    return std::nullopt;
  }
  return *sample;
}

void RunOutputWriter::onDecodedFrameSelected(
    const SelectedFrame& selected, const DecodedFrame& frame) {
  if (!isHdrFormat(output_.image_format)) {
    onFrameSelected(selected, output_.use16Bit(frame.source_bit_depth)
        ? frame.sdrBgr16() : frame.fullBgr());
    return;
  }
  if (selected.keyframe_index != enqueued_frames_) {
    throw std::runtime_error("keyframes must be written in sequential index order");
  }
  if (video_writer_) {
    video_writer_->appendHdr(frame);
  } else {
    const auto path = paths_.run_dir / detail::keyframeRelativePath(
        selected, output_.image_format, options_.group_keyframes_by_region);
    image_writer_->enqueue(path, frame.hdrBgr16(), frame.hdrColor(), telemetryFor(selected));
  }
  ++enqueued_frames_;
}

void RunOutputWriter::onFrameSelected(
    const SelectedFrame& selected,
    const cv::Mat& frame_bgr) {
  if (selected.keyframe_index != enqueued_frames_) {
    throw std::runtime_error("keyframes must be written in sequential index order");
  }
  if (frame_bgr.empty()) {
    throw std::invalid_argument("selected keyframe image must not be empty");
  }
  if (isHdrFormat(output_.image_format)) {
    throw std::invalid_argument("HDR export requires the original HLG or PQ frame");
  }
  if (video_writer_) {
    video_writer_->appendSdr(frame_bgr);
  } else {
    const auto image_path = paths_.run_dir / detail::keyframeRelativePath(
        selected, output_.image_format, options_.group_keyframes_by_region);
    image_writer_->enqueue(image_path, frame_bgr, {}, telemetryFor(selected));
  }
  ++enqueued_frames_;
}

std::chrono::duration<double> RunOutputWriter::finalize(
    const std::filesystem::path& input_video,
    const ProcessOptions& process_options,
    const VideoInfo& video_info,
    const ProcessingResult& result,
    std::chrono::duration<double> processing_runtime,
    std::string_view failure_message) {
  if (finalized_) {
    throw std::logic_error("run output has already been finalized");
  }
  if (result.processed_frames == 0U || result.selected_frames.empty()) {
    throw std::invalid_argument("cannot finalize an empty processing result");
  }

  const auto drain_started = std::chrono::steady_clock::now();
  if (image_writer_) {
    image_writer_->finish();
  }
  const auto written = image_writer_ ? image_writer_->writtenCount() : enqueued_frames_;
  if (written != result.selected_frames.size()) {
    throw std::runtime_error("written keyframe count does not match processing result");
  }

  // Draining the encoder and publishing the video and reports are one-shot operations.
  finalized_ = true;
  if (video_writer_) {
    video_writer_->finish();
  }
  const auto runtime = processing_runtime + std::chrono::duration<double>(
      std::chrono::steady_clock::now() - drain_started);
  detail::writeRunReports(
      paths_,
      input_video,
      process_options,
      video_info,
      result,
      runtime,
      output_,
      options_.group_keyframes_by_region,
      image_writer_ ? image_writer_->encodingSettings() : detail::ImageEncodingSettings{},
      failure_message);
  return runtime;
}

void RunOutputWriter::discardEmpty() {
  if (finalized_) {
    throw std::logic_error("run output has already been finalized");
  }
  if (image_writer_) {
    image_writer_->finish();
  }
  if (enqueued_frames_ != 0U) {
    throw std::logic_error("cannot discard run output after selecting frames");
  }
  std::error_code error;
  std::filesystem::remove_all(paths_.run_dir, error);
  if (error) {
    throw std::runtime_error("Cannot remove empty run directory: " + error.message());
  }
  finalized_ = true;
}

}  // namespace frame_extractor
