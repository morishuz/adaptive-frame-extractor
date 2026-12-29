#include "app_panels.hpp"

#include "platform.hpp"
#include "widgets.hpp"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstdint>
#include <filesystem>
#include <string>

namespace frame_extractor::gui {
namespace {

constexpr float tracking_point_radius = 1.5F;

void drawCompactPathLabel(std::string_view path, const char* empty_label) {
  if (path.empty()) {
    ImGui::TextDisabled("%s", empty_label);
    return;
  }

  const std::filesystem::path filesystem_path = pathFromUtf8(path);
  auto display = pathToUtf8(filesystem_path.filename());
  if (display.empty()) {
    display = pathToUtf8(filesystem_path.parent_path().filename());
  }
  if (display.empty()) {
    display = path;
  }
  ImGui::TextDisabled("%s", display.c_str());
  ImGui::SetItemTooltip("%.*s", static_cast<int>(path.size()), path.data());
}

void drawTrackingDiagnostics(
    const PreviewState& preview,
    std::size_t selected_keyframes,
    float metric_label_width) {
  const auto& style = ImGui::GetStyle();
  ImGui::PushStyleVar(
      ImGuiStyleVar_ItemSpacing, ImVec2{style.ItemSpacing.x, 2.0F});
  ImGui::PushStyleVar(
      ImGuiStyleVar_CellPadding, ImVec2{style.CellPadding.x, 2.0F});
  ImGui::SeparatorText("Tracking diagnostics");
  constexpr ImGuiTableFlags table_flags = ImGuiTableFlags_BordersInnerV
      | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX;
  if (ImGui::BeginTable("Diagnostic values", 2, table_flags)) {
    ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthFixed, metric_label_width);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    const auto row = [](const char* label) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", label);
      ImGui::TableSetColumnIndex(1);
    };
    row("Frame");
    ImGui::Text("%lld", static_cast<long long>(preview.frame_index));
    row("Time");
    ImGui::Text("%.3f s", preview.timestamp_seconds);
    row("Since trigger");
    ImGui::Text("%d frames", preview.frames_since_keyframe);
    row("Keyframes");
    ImGui::Text("%zu", selected_keyframes);
    ImGui::EndTable();
  }
  ImGui::PopStyleVar(2);
}

}  // namespace

ControlSidebarResult drawControlSidebar(
    const ControlSidebarView& view,
    ProjectState& project,
    float height) {
  ControlSidebarResult result;
  const auto widths = sidebarControlWidths(ImGui::GetStyle().FontScaleDpi);
  const ImVec2 button_size{widths.button, 0.0F};
  const auto setAction = [&](ControlAction action) {
    if (result.action == ControlAction::none) {
      result.action = action;
    }
  };

  ImGui::BeginChild(
      "Control sidebar",
      ImVec2{0.0F, height},
      ImGuiChildFlags_Borders);
  ImGui::SeparatorText("Input and output");
  ImGui::BeginDisabled(!view.controls_enabled);
  if (ImGui::Button("Input video...", button_size)) {
    setAction(ControlAction::choose_video);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  drawCompactPathLabel(view.input_video, "Not selected");

  ImGui::BeginDisabled(!view.controls_enabled);
  if (ImGui::Button("Output folder...", button_size)) {
    setAction(ControlAction::choose_output_directory);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  drawCompactPathLabel(view.output_directory, "Not selected");

  ImGui::BeginDisabled(!view.controls_enabled);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Video decoding");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0F);
  int mode = view.software_only ? 1 : 0;
  if (ImGui::Combo("##Video decoding", &mode, "Automatic\0Software only\0")) {
    setAction(ControlAction::toggle_decoder);
  }
  ImGui::SetItemTooltip("Automatic uses hardware when available. Choose software for compatibility.");
  ImGui::EndDisabled();

  ImGui::SeparatorText("Output options");
  ImGui::BeginDisabled(!view.controls_enabled);
  const auto formatLabel = [](ImageFormat format) {
    if (isVideoFormat(format)) return "MP4";
    if (isTiff(format)) return "TIFF";
    return format == ImageFormat::jpg ? "JPEG" : "PNG";
  };
  const auto setOutput = [&](OutputConfig output) {
    project.image_format = output.image_format;
    project.image_bit_depth = output.image_bit_depth;
    result.project_changed = true;
  };
  const auto base = withHdr(project.image_format, false);
  constexpr char mode_label[] = "Colour mode";
  const float field_x = ImGui::GetCursorPosX() + ImGui::CalcTextSize(mode_label).x
      + ImGui::GetStyle().ItemSpacing.x;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Format");
  ImGui::SameLine(field_x);
  ImGui::SetNextItemWidth(-1.0F);
  if (ImGui::BeginCombo("##Output format", formatLabel(base))) {
    for (const auto format : {ImageFormat::jpg, ImageFormat::png,
                              ImageFormat::tiff, ImageFormat::mp4}) {
      if (ImGui::Selectable(formatLabel(format), base == format) && format != base) {
        setOutput(defaultOutput(format));
      }
    }
    ImGui::EndCombo();
  }

  const auto choices = outputChoices(project.image_format, view.source_bit_depth, view.hdr_input);
  const OutputConfig selected{project.image_format, project.image_bit_depth};
  const bool selectable = choices.size() > 1 && !isActive(view.snapshot.phase);
  if (selectable) {
    constexpr char help[] =
        "Sets the bit depth and dynamic range of exported files.\n"
        "8-bit SDR works with most software. Closest to source keeps\n"
        "the most colour precision and dynamic range this format allows.";
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(mode_label);
    ImGui::SetItemTooltip("%s", help);
    ImGui::SameLine(field_x);
    ImGui::SetNextItemWidth(-1.0F);
    const auto closest = choices.back();
    const std::string marked = std::string{outputLabel(closest)} + "  (Closest to source)";
    // Allow the popup to grow beyond the field on narrow or scaled sidebars.
    const float menu_width = ImGui::CalcTextSize(marked.c_str()).x
        + 2.0F * ImGui::GetStyle().WindowPadding.x;
    ImGui::SetNextWindowSizeConstraints(
        ImVec2{menu_width, 0.0F}, ImVec2{FLT_MAX, FLT_MAX});
    if (ImGui::BeginCombo("##Colour mode", outputLabel(selected))) {
      for (const auto& choice : choices) {
        const bool highlighted = choice == closest;
        if (highlighted) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{0.54F, 0.95F, 0.79F, 1.0F});
        }
        const auto* label = highlighted ? marked.c_str() : outputLabel(choice);
        if (ImGui::Selectable(label, selected == choice) && selected != choice) {
          setOutput(choice);
        }
        if (highlighted) ImGui::PopStyleColor();
        if (selected == choice) ImGui::SetItemDefaultFocus();
      }
      ImGui::EndCombo();
    } else {
      ImGui::SetItemTooltip("%s", help);
    }
  }
  const bool hdr = isHdrFormat(project.image_format);
  const char* conversion = hdr ? "HDR preserved"
      : view.hdr_input ? "Tone mapped to SDR"
      : view.source_bit_depth > 8 && project.image_bit_depth != ImageDepth::sixteen
          ? "Reduced to 8-bit" : "Source precision retained";
  if (!view.source_bit_depth && !view.hdr_input) {
    ImGui::TextDisabled("%s", outputLabel(selected));
  } else if (selectable) {
    ImGui::TextDisabled("%s", conversion);
  } else {
    ImGui::TextDisabled("%s  /  %s", outputLabel(selected), conversion);
  }
  if (view.hdr_input) {
    ImGui::SetItemTooltip("%s", hdr
        ? "Keeps the original transfer and primaries. Use an HDR-aware viewer."
        : "Hable tone mapping converts HDR to BT.709 SDR for standard displays.");
  }
  ImGui::EndDisabled();
  ImGui::BeginDisabled(!view.controls_enabled);
  if (ImGui::Checkbox("Embed drone GPS metadata", &project.embed_drone_metadata)) {
    result.project_changed = true;
  }
  ImGui::EndDisabled();
  ImGui::SetItemTooltip(
      "Copy each frame's GPS position, altitude, time, and camera settings "
      "from the DJI telemetry in the video or its SRT file into the image's "
      "EXIF data. Videos without telemetry are saved without it.");
  if (project.embed_drone_metadata) {
    ImGui::Indent();
    ImGui::BeginDisabled(!view.controls_enabled);
    constexpr std::array source_labels{"Automatic", "Video track", "SRT file"};
    constexpr std::array sources{
        DroneMetadataSource::automatic, DroneMetadataSource::video, DroneMetadataSource::srt};
    const auto current = static_cast<std::size_t>(
        std::ranges::find(sources, project.drone_metadata_source) - sources.begin());
    ImGui::SetNextItemWidth(sidebar_button_width);
    if (ImGui::BeginCombo("Source", source_labels[std::min(current, sources.size() - 1U)])) {
      for (std::size_t index = 0; index < sources.size(); ++index) {
        const bool selected = index == current;
        if (ImGui::Selectable(source_labels[index], selected)) {
          project.drone_metadata_source = sources[index];
          result.project_changed = true;
        }
        if (selected) {
          ImGui::SetItemDefaultFocus();
        }
      }
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip(
        "Automatic combines the telemetry track in the video with the SRT "
        "file the drone saved next to it, using whichever exists.");
    if (project.drone_metadata_source != DroneMetadataSource::video) {
      ImGui::BeginDisabled(!view.controls_enabled);
      if (ImGui::Button("Choose SRT...", ImVec2{sidebar_button_width, 0.0F})) {
        setAction(ControlAction::choose_srt_file);
      }
      ImGui::EndDisabled();
      ImGui::SameLine();
      if (!project.drone_metadata_srt.empty()) {
        drawCompactPathLabel(project.drone_metadata_srt, "");
        ImGui::SameLine();
        ImGui::BeginDisabled(!view.controls_enabled);
        if (ImGui::SmallButton("Reset")) {
          project.drone_metadata_srt.clear();
          result.project_changed = true;
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Use the SRT file next to the video instead.");
      } else {
        drawCompactPathLabel(view.sidecar_srt, "No SRT next to the video");
      }
    }
    ImGui::Unindent();
  }
  ImGui::Spacing();
  if (isVideoFormat(project.image_format)) {
    ImGui::TextDisabled("One silent video, 30 fps");
  } else {
    ImGui::BeginDisabled(!view.controls_enabled || project.regions.empty());
    if (ImGui::Checkbox("Separate region folders", &project.group_keyframes_by_region)) {
      result.project_changed = true;
    }
    ImGui::EndDisabled();
    if (project.regions.empty()) {
      ImGui::SetItemTooltip("Define one or more regions to enable region folders.");
    }
  }

  ImGui::SeparatorText("Extraction");
  ImGui::BeginDisabled(!view.controls_enabled);
  const auto profileRadio = [&](const char* label, SelectionChoice choice) {
    if (ImGui::RadioButton(label, project.selection == choice)) {
      project.selection = choice;
      result.project_changed = true;
    }
  };
  const float second_column = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x * 0.5F;
  profileRadio("Low", SelectionChoice::low);
  ImGui::SameLine(second_column);
  profileRadio("Medium", SelectionChoice::medium);
  profileRadio("High", SelectionChoice::high);
  ImGui::SameLine(second_column);
  profileRadio("Ultra High", SelectionChoice::ultra_high);
  profileRadio("Fixed interval", SelectionChoice::fixed);
  if (project.selection == SelectionChoice::fixed) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Frame ratio   1 /");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0F);
    if (ImGui::InputInt("##Frame interval", &project.frame_interval, 1, 10)) {
      project.frame_interval = std::max(1, project.frame_interval);
      result.project_changed = true;
    }
    ImGui::SetItemTooltip("Select every Nth source frame. Set 1 for every frame.");
    if (const auto estimate = estimateFixedInterval(view.source_fps, project.frame_interval)) {
      ImGui::TextDisabled(
          "Est. %.4g fps  /  %.5g ms apart",
          estimate->frames_per_second,
          estimate->milliseconds_between_frames);
      ImGui::SetItemTooltip(
          "Based on average source fps. MP4 playback is always 30 fps.");
    } else {
      ImGui::TextDisabled("Source frame rate unavailable");
    }
  }
  ImGui::EndDisabled();

  const bool can_start = view.controls_enabled
      && !view.input_video.empty() && !view.output_directory.empty()
      && (!isHdrFormat(project.image_format) || view.hdr_input);
  ImGui::SeparatorText("Actions");
  ImGui::BeginDisabled(!can_start);
  const char* const start_label = isTerminal(view.snapshot.phase)
      ? "Run again"
      : "Start extraction";
  if (ImGui::Button(start_label, button_size)) {
    setAction(ControlAction::start_extraction);
  }
  ImGui::EndDisabled();
  ImGui::BeginDisabled(
      !isActive(view.snapshot.phase)
      || view.snapshot.phase == RunPhase::cancelling);
  if (ImGui::Button("Cancel (Esc)", button_size)) {
    setAction(ControlAction::cancel_extraction);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Quit")) {
    setAction(ControlAction::quit);
  }
#if defined(__APPLE__)
  ImGui::SetItemTooltip("Quit (Cmd+Q)");
#else
  ImGui::SetItemTooltip("Quit (Ctrl+Q)");
#endif
  if (!isTerminal(view.snapshot.phase)) {
    ImGui::TextWrapped(
        "%s",
        view.snapshot.phase == RunPhase::idle && can_start
            ? "Ready."
            : view.snapshot.status.c_str());
  }
  if (!view.dialog_error.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{1.0F, 0.45F, 0.35F, 1.0F});
    ImGui::TextWrapped(
        "%.*s",
        static_cast<int>(view.dialog_error.size()),
        view.dialog_error.data());
    ImGui::PopStyleColor();
  }
  if (isTerminal(view.snapshot.phase)) {
    switch (drawRunResultPanel(view.snapshot, button_size)) {
      case RunResultAction::open_run_folder:
        setAction(ControlAction::open_run_directory);
        break;
      case RunResultAction::open_summary:
        setAction(ControlAction::open_summary);
        break;
      case RunResultAction::none:
        break;
    }
  } else {
    drawTrackingDiagnostics(view.preview, view.snapshot.selected_keyframes, widths.metric_label);
  }
  ImGui::EndChild();
  return result;
}

void drawLivePreview(const PreviewState& preview, float height) {
  ImGui::SeparatorText("Live preview");
  ImGui::BeginChild(
      "Preview",
      ImVec2{0.0F, height},
      ImGuiChildFlags_Borders);
  if (!preview.texture.valid()) {
    ImGui::TextDisabled("The currently processed video frame will appear here.");
    ImGui::EndChild();
    return;
  }

  const ImVec2 image_available = ImGui::GetContentRegionAvail();
  const ImVec2 image_size = fitSize(
      preview.texture.width(), preview.texture.height(), image_available);
  const ImVec2 cursor = ImGui::GetCursorPos();
  ImGui::SetCursorPos(ImVec2{
      cursor.x + std::max(0.0F, (image_available.x - image_size.x) * 0.5F),
      cursor.y + std::max(0.0F, (image_available.y - image_size.y) * 0.5F)});
  const ImVec2 image_position = ImGui::GetCursorScreenPos();
  ImGui::Image(preview.texture.reference(), image_size);

  auto* const draw_list = ImGui::GetWindowDrawList();
  const ImVec2 image_end{
      image_position.x + image_size.x, image_position.y + image_size.y};
  draw_list->PushClipRect(image_position, image_end, true);
  for (const auto& point : preview.tracking_points) {
    const ImVec2 position{
        image_position.x + std::clamp(point.x, 0.0F, 1.0F) * image_size.x,
        image_position.y + std::clamp(point.y, 0.0F, 1.0F) * image_size.y};
    draw_list->AddCircleFilled(
        position, tracking_point_radius, IM_COL32(0, 0, 0, 255), 12);
  }
  draw_list->PopClipRect();
  ImGui::EndChild();
}

}  // namespace frame_extractor::gui
