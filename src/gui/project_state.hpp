#pragma once

#include "frame_extractor/output.hpp"
#include "frame_extractor/processor.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace frame_extractor::gui {

enum class SelectionChoice { low, medium, high, ultra_high, fixed };

struct ProjectState {
  SelectionChoice selection{SelectionChoice::medium};
  int frame_interval{8};
  ImageFormat image_format{ImageFormat::jpg};
  ImageDepth image_bit_depth{ImageDepth::eight};
  bool embed_metadata{};
  bool group_keyframes_by_region{};
  double playhead_seconds{};
  std::vector<TimeRange> regions;
  SphericalConfig sphere{};
  bool projection_chosen{};
};

// Respect saved choices and edits made while the preview is loading.
bool presetPanorama(ProjectState& project, const VideoInfo& info);
// A null input means initial inspection has not finished.
[[nodiscard]] bool supportsExtraction(const ProjectState& project, const VideoInfo* input);

// The desktop UI offers finished outputs. Only the CLI uses automatic depth.
[[nodiscard]] OutputConfig defaultOutput(ImageFormat format);
// Reconcile only format and depth when the decoder reports source capabilities.
bool reconcileColourMode(ProjectState& project, int source_depth, bool hdr);
[[nodiscard]] OutputConfig manualOutput(const ProjectState& project);
[[nodiscard]] const char* outputLabel(OutputConfig output);
// First is the compatibility default. Last is the closest match to the source.
[[nodiscard]] std::span<const OutputConfig> outputChoices(
    ImageFormat format, int source_depth, bool hdr);

struct ProjectLoadResult {
  ProjectState state;
  std::string warning;
};

class ProjectStore {
 public:
  explicit ProjectStore(std::filesystem::path directory = {});

  [[nodiscard]] ProjectState load(const std::filesystem::path& input_video) const;
  [[nodiscard]] ProjectLoadResult loadOrDefault(
      const std::filesystem::path& input_video) const;
  void save(const std::filesystem::path& input_video, const ProjectState& state) const;

 private:
  [[nodiscard]] std::filesystem::path statePath(
      const std::filesystem::path& input_video) const;

  std::filesystem::path directory_;
};

[[nodiscard]] const char* selectionChoiceName(SelectionChoice selection);
[[nodiscard]] ProcessOptions processOptionsForProject(
    const ProjectState& state,
    std::string input_label);
[[nodiscard]] Config configForProject(const ProjectState& state, Config profile_config);
[[nodiscard]] RunOutputOptions outputOptionsForProject(const ProjectState& state);
[[nodiscard]] std::optional<std::size_t> regionIndexAt(
    std::span<const TimeRange> regions,
    double timestamp_seconds);
void addRegion(ProjectState& state, double first_seconds, double second_seconds);
[[nodiscard]] bool removeRegionAt(ProjectState& state, double timestamp_seconds);

}  // namespace frame_extractor::gui
