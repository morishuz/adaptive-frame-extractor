#pragma once

#include "model.hpp"
#include "preview_state.hpp"
#include "project_state.hpp"

#include <optional>
#include <string_view>

namespace frame_extractor::gui {

struct SidebarControlWidths {
  float button;
  float metric_label;
};

[[nodiscard]] constexpr SidebarControlWidths sidebarControlWidths(float display_scale) {
  return {130.0F * display_scale, 112.0F * display_scale};
}

enum class ControlAction {
  none,
  toggle_decoder,
  choose_video,
  choose_output_directory,
  start_extraction,
  cancel_extraction,
  quit,
  open_run_directory,
  open_summary,
};

struct ControlSidebarView {
  bool controls_enabled{};
  std::string_view input_video;
  std::string_view output_directory;
  std::string_view dialog_error;
  std::optional<double> source_fps;
  const VideoInfo* ready_input{};
  bool hdr_input{};
  int source_bit_depth{};
  bool software_only{};
  const RunSnapshot& snapshot;
  const PreviewState& preview;
};

struct ControlSidebarResult {
  ControlAction action{ControlAction::none};
  bool project_changed{};
};

[[nodiscard]] ControlSidebarResult drawControlSidebar(
    const ControlSidebarView& view,
    ProjectState& project,
    float height);

void drawLivePreview(const PreviewState& preview, float height);

}  // namespace frame_extractor::gui
