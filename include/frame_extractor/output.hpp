#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/decoder.hpp"
#include "frame_extractor/metadata.hpp"
#include "frame_extractor/processor.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

namespace frame_extractor {

namespace sphere {
class SixViewRenderer;
}

namespace detail {
class AsyncImageWriter;
class VideoWriter;
}

inline constexpr int keyframesCsvSchemaVersion = 5;
inline constexpr int panoramaCsvSchemaVersion = 6;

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
};

class RunOutputWriter final : public SelectedFrameSink {
 public:
  RunOutputWriter(
      const std::filesystem::path& base_output_dir,
      const Config& config,
      RunOutputOptions options = {},
      MetadataTrack metadata = {});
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

  [[nodiscard]] bool reportsWritten() const noexcept { return reports_written_; }
  [[nodiscard]] std::size_t savedKeyframes() const noexcept { return saved_keyframes_; }
  [[nodiscard]] std::size_t missingGpsCount() const { return missing_gps_; }
  [[nodiscard]] const RunPaths& paths() const noexcept { return paths_; }

 private:
  OutputConfig output_;
  RunOutputOptions options_;
  MetadataTrack metadata_;
  RunPaths paths_;
  std::unique_ptr<detail::AsyncImageWriter> image_writer_;
  std::unique_ptr<detail::VideoWriter> video_writer_;
  std::unique_ptr<sphere::SixViewRenderer> views_;
  std::size_t enqueued_frames_{};
  std::size_t missing_gps_{};
  bool finalized_{};
  bool reports_written_{};
  std::size_t saved_keyframes_{};
};

}  // namespace frame_extractor
