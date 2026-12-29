#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/decoder.hpp"
#include "frame_extractor/processor.hpp"
#include "frame_extractor/telemetry.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

namespace frame_extractor {

namespace detail {
class AsyncImageWriter;
class VideoWriter;
}

inline constexpr int keyframesCsvSchemaVersion = 5;

struct RunPaths {
  std::filesystem::path run_dir;
  std::filesystem::path keyframe_dir;
  std::filesystem::path config_path;
  std::filesystem::path manifest_path;
  std::filesystem::path summary_path;
};

[[nodiscard]] RunPaths createRunPaths(const std::filesystem::path& base_output_dir);

struct RunOutputOptions {
  bool group_keyframes_by_region{};
  // When set, each saved image gets the EXIF metadata of the telemetry sample
  // closest to its frame.
  std::shared_ptr<const DroneTelemetry> drone_telemetry{};
  // An SRT file to read telemetry from instead of the one next to the video.
  // Used when the run loads telemetry itself (drone_telemetry is unset).
  std::filesystem::path drone_metadata_srt{};
};

class RunOutputWriter final : public SelectedFrameSink {
 public:
  RunOutputWriter(
      const std::filesystem::path& base_output_dir,
      const Config& config,
      RunOutputOptions options = {});
  ~RunOutputWriter() override;

  void onFrameSelected(const SelectedFrame& selected, const cv::Mat& frame_bgr) override;

  void onDecodedFrameSelected(const SelectedFrame& selected, const DecodedFrame& frame) override;

  // Drains queued encodes, writes the manifest and summary, and returns the
  // processing runtime with the remaining writer-drain time included. This is
  // a one-shot operation.
  std::chrono::duration<double> finalize(
      const std::filesystem::path& input_video,
      const ProcessOptions& process_options,
      const VideoInfo& video_info,
      const ProcessingResult& result,
      std::chrono::duration<double> processing_runtime,
      std::string_view failure_message = {});

  void discardEmpty();

  [[nodiscard]] const RunPaths& paths() const noexcept { return paths_; }

 private:
  // The telemetry sample closest to the frame, when there is one to embed.
  [[nodiscard]] std::optional<FrameTelemetry> telemetryFor(const SelectedFrame& selected) const;

  OutputConfig output_;
  RunOutputOptions options_;
  RunPaths paths_;
  std::unique_ptr<detail::AsyncImageWriter> image_writer_;
  std::unique_ptr<detail::VideoWriter> video_writer_;
  std::size_t enqueued_frames_{};
  bool finalized_{};
};

}  // namespace frame_extractor
