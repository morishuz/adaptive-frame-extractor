#pragma once

#include "async_image_writer.hpp"
#include "frame_extractor/output.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace frame_extractor::detail {

[[nodiscard]] std::filesystem::path keyframeRelativePath(
    const SelectedFrame& selected,
    ImageFormat format,
    bool group_by_region);

void writeConfigSnapshot(const RunPaths& paths, const Config& config);

struct ReportResult {
  std::size_t saved_keyframes{};  // Excludes incomplete six-view sets.
  std::string error;
};

ReportResult writeRunReports(
    const RunPaths& paths,
    const std::filesystem::path& input_video,
    const ProcessOptions& process_options,
    const VideoInfo& video_info,
    const ProcessingResult& result,
    std::chrono::duration<double> runtime,
    OutputConfig output,
    bool group_keyframes_by_region,
    const ImageEncodingSettings& encoding_settings,
    std::string_view failure_message,
    std::span<const std::uint8_t> published);

}  // namespace frame_extractor::detail
