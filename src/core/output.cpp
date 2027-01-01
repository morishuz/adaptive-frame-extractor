#include "frame_extractor/output.hpp"
#include "frame_extractor/render.hpp"

#include "async_image_writer.hpp"
#include "run_files.hpp"
#include "spherical.hpp"
#include "frame_extractor/detail/atomic_output_file.hpp"
#include "video_writer.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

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
    RunOutputOptions options,
    MetadataTrack metadata)
    : output_{config.output},
      options_{options},
      metadata_{std::move(metadata)},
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

void RunOutputWriter::onDecodedFrameSelected(
    const SelectedFrame& selected, const DecodedFrame& frame) {
  if (selected.keyframe_index != enqueued_frames_) {
    throw std::runtime_error("keyframes must be written in sequential index order");
  }
  if (image_writer_) {
    auto image = renderStill(frame, output_);
    const auto path = paths_.run_dir / detail::keyframeRelativePath(
        selected, output_.image_format, options_.group_keyframes_by_region);
    auto metadata = output_.embed_metadata ? metadata_.at(selected.ptsSeconds()) : FrameMetadata{};
    if (output_.embed_metadata && !metadata.gps) ++missing_gps_;
    const auto& mode = output_.sphere;
    if (mode.enabled && !validPanoramaSize(image.bgr.cols, image.bgr.rows))
      throw std::invalid_argument("Expected a full 2:1 panorama");
    const auto transform = mode.stabilize ? selected.camera_from_reference : cv::Matx33d::eye();
    if (mode.six_views) {
      if (enqueued_frames_ == 0) {
        views_ = std::make_unique<sphere::SixViewRenderer>(image.bgr.size(), mode.fov, mode.stabilize);
        detail::writeTextAtomically(paths_.run_dir / "rig_config.json",
                                    sphere::rig(image.bgr.cols, mode.fov));
      }
      for (std::size_t i = 0; i < sphere::faces.size(); ++i) {
        const auto& face = sphere::faces[i];
        const auto target = paths_.keyframe_dir / face.name / path.lexically_relative(paths_.keyframe_dir);
        image_writer_->enqueue(target, {views_->view(image.bgr, i, transform),
                                        image.source_hdr}, metadata);
      }
    } else {
      metadata.panorama = mode.enabled;
      if (mode.stabilize) image.bgr = sphere::render(image.bgr, transform, nullptr, mode.fov);
      image_writer_->enqueue(path, image, std::move(metadata));
    }
  } else if (isHdrFormat(output_.image_format)) {
    video_writer_->appendHdr(frame);
  } else {
    video_writer_->appendSdr(renderSdrVideo(frame));
  }
  ++enqueued_frames_;
}

void RunOutputWriter::onFrameSelected(
    const SelectedFrame& selected,
    const cv::Mat& frame_bgr) {
  if (frame_bgr.empty()) {
    throw std::invalid_argument("selected keyframe image must not be empty");
  }
  if (isHdrFormat(output_.image_format)) {
    throw std::invalid_argument("HDR export requires the original HLG or PQ frame");
  }
  onDecodedFrameSelected(selected, DecodedFrame{.bgr = frame_bgr});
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
  finalized_ = true;
  views_.reset();
  std::string output_error;
  if (image_writer_) {
    try {
      image_writer_->finish();
    } catch (const std::exception& error) {
      // enqueue() may already have propagated the same worker failure.
      if (failure_message != error.what()) output_error = error.what();
    }
    const auto expected = result.selected_frames.size() *
        (output_.sphere.six_views ? sphere::faces.size() : 1U);
    if (failure_message.empty() && output_error.empty() && image_writer_->writtenCount() != expected) {
      output_error = "written keyframe count does not match processing result";
    }
  } else {
    if (enqueued_frames_ != result.selected_frames.size()) {
      throw std::runtime_error("written keyframe count does not match processing result");
    }
    video_writer_->finish();
  }
  const auto runtime = processing_runtime + std::chrono::duration<double>(
      std::chrono::steady_clock::now() - drain_started);
  std::string status{failure_message};
  if (!output_error.empty()) {
    if (!status.empty()) status += "; ";
    status += output_error;
  }
  const auto reports = detail::writeRunReports(
      paths_, input_video, process_options, video_info, result, runtime, output_,
      options_.group_keyframes_by_region,
      image_writer_ ? image_writer_->encodingSettings() : detail::ImageEncodingSettings{},
      status, image_writer_ ? image_writer_->published() : std::span<const std::uint8_t>{});
  saved_keyframes_ = reports.saved_keyframes;
  reports_written_ = reports.error.empty();
  if (!reports.error.empty()) {
    if (!output_error.empty()) output_error += "; ";
    output_error += reports.error;
  }
  if (!output_error.empty()) throw std::runtime_error(output_error);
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
