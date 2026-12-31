#include "project_state.hpp"

#include "platform.hpp"

#include "frame_extractor/detail/atomic_output_file.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace frame_extractor::gui {
namespace {

std::string canonicalKey(const std::filesystem::path& path) {
  std::error_code error;
  const auto absolute = std::filesystem::absolute(path, error);
  return pathToUtf8((error ? path : absolute).lexically_normal());
}

std::uint64_t fnv1a(std::string_view value) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const char raw_character : value) {
    const auto character = static_cast<unsigned char>(raw_character);
    hash ^= character;
    hash *= 1099511628211ULL;
  }
  return hash;
}

SelectionChoice parseSelection(const std::string& value) {
  if (value == "low") {
    return SelectionChoice::low;
  }
  if (value == "high") {
    return SelectionChoice::high;
  }
  if (value == "ultra_high") {
    return SelectionChoice::ultra_high;
  }
  if (value == "fixed") {
    return SelectionChoice::fixed;
  }
  return SelectionChoice::medium;
}

}  // namespace

OutputConfig defaultOutput(ImageFormat format) {
  return outputChoices(format, 0, false).front();
}

bool presetPanorama(ProjectState& project, std::string_view input, const VideoInfo& info) {
  if (project.projection_chosen || project.sphere.enabled || !info.tagged_equirectangular ||
      isVideoFormat(project.image_format) || info.width < 128 || info.width >= 32767 ||
      info.width != 2LL * info.height) return false;
  auto extension = pathFromUtf8(input).extension().string();
  std::ranges::transform(extension, extension.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (extension != ".mp4") return false;
  project.sphere.enabled = true;
  return true;
}

bool reconcileColourMode(ProjectState& project, int source_depth, bool hdr) {
  const auto choices = outputChoices(project.image_format, source_depth, hdr);
  const OutputConfig colour{project.image_format, project.image_bit_depth};
  if (std::ranges::find(choices, colour) != choices.end()) return false;
  project.image_format = choices.front().image_format;
  project.image_bit_depth = choices.front().image_bit_depth;
  return true;
}

OutputConfig manualOutput(const ProjectState& project) {
  if (isVideoFormat(project.image_format)) {
    return isHdrFormat(project.image_format)
        ? OutputConfig{ImageFormat::png_hdr, ImageDepth::sixteen}
        : defaultOutput(ImageFormat::png);
  }
  OutputConfig still{project.image_format, project.image_bit_depth, project.embed_metadata};
  // Manual captures keep the source projection even during a six-view batch.
  still.sphere.enabled = project.sphere.enabled;
  return still;
}

const char* outputLabel(OutputConfig output) {
  if (isHdrFormat(output.image_format)) {
    return isVideoFormat(output.image_format) ? "10-bit HDR" : "16-bit HDR";
  }
  return output.image_bit_depth == ImageDepth::sixteen ? "16-bit SDR" : "8-bit SDR";
}

std::span<const OutputConfig> outputChoices(ImageFormat format, int source_depth, bool hdr) {
  static constexpr OutputConfig jpeg[]{{ImageFormat::jpg, ImageDepth::eight}};
  static constexpr OutputConfig video[]{{ImageFormat::mp4}, {ImageFormat::mp4_hdr}};
  static constexpr OutputConfig png[]{
      {ImageFormat::png, ImageDepth::eight}, {ImageFormat::png, ImageDepth::sixteen},
      {ImageFormat::png_hdr, ImageDepth::sixteen}};
  static constexpr OutputConfig tiff[]{
      {ImageFormat::tiff, ImageDepth::eight}, {ImageFormat::tiff, ImageDepth::sixteen},
      {ImageFormat::tiff_hdr, ImageDepth::sixteen}};
  if (format == ImageFormat::jpg) return jpeg;
  if (isVideoFormat(format)) return {video, hdr ? 2U : 1U};
  return {isTiff(format) ? tiff : png, hdr ? 3U : source_depth > 8 ? 2U : 1U};
}

ProjectStore::ProjectStore(std::filesystem::path directory)
    : directory_{directory.empty()
              ? applicationDataDirectory() / "projects"
              : std::move(directory)} {}

std::filesystem::path ProjectStore::statePath(
    const std::filesystem::path& input_video) const {
  std::ostringstream filename;
  filename << std::hex << std::setfill('0') << std::setw(16)
           << fnv1a(canonicalKey(input_video)) << ".yaml";
  return directory_ / filename.str();
}

ProjectState ProjectStore::load(const std::filesystem::path& input_video) const {
  const auto path = statePath(input_video);
  if (!std::filesystem::is_regular_file(path)) {
    return {};
  }
  std::ifstream input{path, std::ios::binary};
  if (!input.good()) {
    throw std::runtime_error("Cannot read saved project settings");
  }
  const auto root = YAML::Load(input);
  ProjectState state;
  state.selection = parseSelection(root["selection"].as<std::string>("medium"));
  const int schema_version = root["version"].as<int>(0);
  const int legacy_frame_interval = schema_version < 4
      ? root["fixed_fps"].as<int>(8)
      : 8;
  state.frame_interval = root["frame_interval"].as<int>(
      legacy_frame_interval);
  if (state.frame_interval < 1) {
    state.frame_interval = 8;
  }
  state.image_format = parseOutputFormat(root["image_format"].as<std::string>("jpg"))
      .value_or(ImageFormat::jpg);
  state.image_bit_depth = parseImageDepth(root["image_bit_depth"].as<std::string>("auto"));
  OutputConfig{state.image_format, state.image_bit_depth}.validate();
  if (!isVideoFormat(state.image_format) && state.image_bit_depth == ImageDepth::automatic) {
    state.image_bit_depth = isHdrFormat(state.image_format) ? ImageDepth::sixteen : ImageDepth::eight;
  }
  state.projection_chosen = root["equirectangular"].IsDefined();
  if (!isVideoFormat(state.image_format) && root["equirectangular"].as<bool>(false)) {
    state.sphere = {true, root["six_views"].as<bool>(false), root["stabilize"].as<bool>(false),
                    std::clamp(root["fov"].as<int>(100), 90, 120)};
  }
  state.embed_metadata = root["embed_metadata"].as<bool>(false);
  state.group_keyframes_by_region =
      root["group_keyframes_by_region"].as<bool>(false);
  state.playhead_seconds = root["playhead_seconds"].as<double>(0.0);
  if (!std::isfinite(state.playhead_seconds) || state.playhead_seconds < 0.0) {
    state.playhead_seconds = 0.0;
  }
  if (const auto regions = root["regions"]; regions && regions.IsSequence()) {
    for (const auto& region : regions) {
      state.regions.push_back(TimeRange{
          region["start_seconds"].as<double>(),
          region["end_seconds"].as<double>()});
    }
    state.regions = normalizeTimeRanges(state.regions);
  }
  return state;
}

ProjectLoadResult ProjectStore::loadOrDefault(
    const std::filesystem::path& input_video) const {
  try {
    return ProjectLoadResult{load(input_video), {}};
  } catch (const std::exception& error) {
    return ProjectLoadResult{
        {},
        "Saved project settings were ignored: " + std::string{error.what()}};
  }
}

void ProjectStore::save(
    const std::filesystem::path& input_video,
    const ProjectState& state) const {
  std::error_code error;
  std::filesystem::create_directories(directory_, error);
  if (error) {
    throw std::runtime_error("Cannot create project state directory: " + error.message());
  }

  YAML::Node root;
  root["version"] = 4;
  root["input_video"] = canonicalKey(input_video);
  root["selection"] = selectionChoiceName(state.selection);
  root["frame_interval"] = state.frame_interval;
  root["image_bit_depth"] = toString(state.image_bit_depth);
  root["image_format"] = toString(state.image_format);
  root["embed_metadata"] = state.embed_metadata;
  if (state.projection_chosen || state.sphere.enabled)
    root["equirectangular"] = state.sphere.enabled;
  root["six_views"] = state.sphere.six_views;
  root["stabilize"] = state.sphere.stabilize;
  root["fov"] = state.sphere.fov;
  root["group_keyframes_by_region"] = state.group_keyframes_by_region;
  root["playhead_seconds"] = state.playhead_seconds;
  for (const auto& region : normalizeTimeRanges(state.regions)) {
    YAML::Node item;
    item["start_seconds"] = region.start_seconds;
    item["end_seconds"] = region.end_seconds;
    root["regions"].push_back(item);
  }

  YAML::Emitter emitter;
  emitter << root;
  if (!emitter.good()) {
    throw std::runtime_error("Cannot serialize project state");
  }
  detail::writeTextAtomically(statePath(input_video), emitter.c_str());
}

const char* selectionChoiceName(SelectionChoice selection) {
  switch (selection) {
    case SelectionChoice::low:
      return "low";
    case SelectionChoice::medium:
      return "medium";
    case SelectionChoice::high:
      return "high";
    case SelectionChoice::ultra_high:
      return "ultra_high";
    case SelectionChoice::fixed:
      return "fixed";
  }
  return "medium";
}

ProcessOptions processOptionsForProject(
    const ProjectState& state,
    std::string input_label) {
  ProcessOptions options;
  options.input_label = std::move(input_label);
  options.regions = state.regions;
  options.selection_profile = selectionChoiceName(state.selection);
  if (state.selection == SelectionChoice::fixed) {
    options.fixed_frame_interval = static_cast<std::size_t>(state.frame_interval);
  }
  return options;
}

Config configForProject(const ProjectState& state, Config profile_config) {
  profile_config.output = {state.image_format, state.image_bit_depth,
                           state.embed_metadata && !isVideoFormat(state.image_format)};
  profile_config.output.sphere = state.sphere;
  return profile_config;
}

RunOutputOptions outputOptionsForProject(const ProjectState& state) {
  return RunOutputOptions{
      state.group_keyframes_by_region && !state.regions.empty()
      && !isVideoFormat(state.image_format)};
}

std::optional<std::size_t> regionIndexAt(
    std::span<const TimeRange> regions,
    double timestamp_seconds) {
  constexpr double tolerance = 1.0e-9;
  for (std::size_t index = 0; index < regions.size(); ++index) {
    if (timestamp_seconds >= regions[index].start_seconds - tolerance
        && timestamp_seconds <= regions[index].end_seconds + tolerance) {
      return index;
    }
  }
  return std::nullopt;
}

void addRegion(ProjectState& state, double first_seconds, double second_seconds) {
  state.regions.push_back(TimeRange{
      std::min(first_seconds, second_seconds),
      std::max(first_seconds, second_seconds)});
  state.regions = normalizeTimeRanges(state.regions);
}

bool removeRegionAt(ProjectState& state, double timestamp_seconds) {
  const auto index = regionIndexAt(state.regions, timestamp_seconds);
  if (!index) {
    return false;
  }
  state.regions.erase(state.regions.begin() + static_cast<std::ptrdiff_t>(*index));
  return true;
}

}  // namespace frame_extractor::gui
