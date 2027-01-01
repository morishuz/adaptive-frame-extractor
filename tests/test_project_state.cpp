#include "project_state.hpp"
#include "profile_configs.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fe = frame_extractor;
namespace gui = frame_extractor::gui;

TEST_CASE("bundled GUI profiles preserve the current density ordering") {
  const auto directory = std::filesystem::path{FRAME_EXTRACTOR_SOURCE_DIR}
      / "configs/profiles";
  const auto profiles = gui::ProfileConfigs::load(directory);
  const auto& low = profiles.forSelection(gui::SelectionChoice::low);
  const auto& medium = profiles.forSelection(gui::SelectionChoice::medium);
  const auto& high = profiles.forSelection(gui::SelectionChoice::high);

  CHECK(medium == fe::Config{});
  CHECK(profiles.forSelection(gui::SelectionChoice::fixed) == medium);

  auto expected_low = medium;
  expected_low.trigger.min_frames_since_keyframe = 4;
  expected_low.trigger.max_frames_since_keyframe = 1500;
  expected_low.trigger.main_threshold_analysis_px = 150.0;
  expected_low.trigger.min_in_bounds_ratio = 0.25;
  CHECK(low == expected_low);

  auto expected_high = medium;
  expected_high.trigger.min_frames_since_keyframe = 1;
  expected_high.trigger.max_frames_since_keyframe = 500;
  expected_high.trigger.main_threshold_analysis_px = 62.5;
  expected_high.trigger.min_in_bounds_ratio = 0.55;
  CHECK(high == expected_high);
  auto expected_ultra = high;
  expected_ultra.trigger.main_threshold_analysis_px = 40.0;
  CHECK(profiles.forSelection(gui::SelectionChoice::ultra_high) == expected_ultra);
}

TEST_CASE("per-video GUI project state round trips profiles and regions") {
  const auto unique = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const auto directory = std::filesystem::temp_directory_path()
      / ("frame_extractor_project_state_" + unique);
  const auto input_video = directory / "example.mov";
  const gui::ProjectStore store{directory / "state"};

  gui::ProjectState saved;
  saved.selection = gui::SelectionChoice::fixed;
  saved.frame_interval = 10;
  saved.sphere = {true, true, true, 105};
  saved.image_format = fe::ImageFormat::tiff;
  saved.embed_metadata = true;
  saved.image_bit_depth = fe::ImageDepth::eight;
  saved.group_keyframes_by_region = true;
  saved.playhead_seconds = 12.75;
  saved.regions = {{8.0, 10.0}, {2.0, 4.0}};
  store.save(input_video, saved);

  const auto loaded = store.load(input_video);
  CHECK(loaded.selection == gui::SelectionChoice::fixed);
  CHECK(loaded.frame_interval == 10);
  CHECK(gui::configForProject(loaded, {}).output.sphere == saved.sphere);
  CHECK(gui::manualOutput(loaded).sphere == fe::SphericalConfig{true, false, false, 100});
  CHECK(loaded.image_format == fe::ImageFormat::tiff);
  CHECK(loaded.embed_metadata);
  CHECK(gui::manualOutput(loaded).embed_metadata);
  CHECK(gui::configForProject(loaded, {}).output.embed_metadata);
  CHECK(loaded.image_bit_depth == fe::ImageDepth::eight);
  CHECK(loaded.group_keyframes_by_region);
  CHECK(loaded.playhead_seconds == Catch::Approx(12.75));
  REQUIRE(loaded.regions.size() == 2U);
  CHECK(loaded.regions[0] == fe::TimeRange{2.0, 4.0});
  CHECK(loaded.regions[1] == fe::TimeRange{8.0, 10.0});

  saved.image_bit_depth = fe::ImageDepth::automatic;
  for (const int interval : {1, 2, 7, 32, 175}) {
    saved.frame_interval = interval;
    saved.image_format = interval == 2 ? fe::ImageFormat::mp4_hdr : fe::ImageFormat::png_hdr;
    store.save(input_video, saved);
    const auto restored = store.load(input_video);
    CHECK(restored.image_format == saved.image_format);
    CHECK(gui::processOptionsForProject(restored, "video").fixed_frame_interval
          == static_cast<std::size_t>(interval));
    CHECK(gui::outputOptionsForProject(restored).group_keyframes_by_region == (interval != 2));
  }
  saved.selection = gui::SelectionChoice::ultra_high;
  store.save(input_video, saved);
  CHECK(store.load(input_video).selection == saved.selection);

  const auto state_file = std::filesystem::directory_iterator{directory / "state"}->path();
  std::ofstream legacy{state_file, std::ios::binary | std::ios::trunc};
  legacy << "selection: fixed\nfixed_fps: 12\nplayhead_seconds: 0\n";
  legacy.close();
  const auto loaded_legacy = store.load(input_video);
  CHECK(loaded_legacy.frame_interval == 12);
  CHECK(loaded_legacy.image_format == fe::ImageFormat::jpg);
  CHECK_FALSE(loaded_legacy.embed_metadata);

  std::ofstream{state_file} << "selection: fixed\nframe_interval: 0\n";
  CHECK(store.load(input_video).frame_interval == 8);

  std::ofstream malformed{state_file, std::ios::binary | std::ios::trunc};
  malformed << "regions: [\n";
  malformed.close();
  const auto recovered = store.loadOrDefault(input_video);
  CHECK(recovered.state.selection == gui::SelectionChoice::medium);
  CHECK(recovered.state.frame_interval == 8);
  CHECK(recovered.state.regions.empty());
  CHECK_FALSE(recovered.warning.empty());

  std::filesystem::remove_all(directory);
}

TEST_CASE("GUI project state owns profile and region editing behavior") {
  gui::ProjectState state;
  state.selection = gui::SelectionChoice::fixed;
  state.frame_interval = 8;
  state.image_format = fe::ImageFormat::png;
  state.group_keyframes_by_region = true;
  state.regions = {{8.0, 10.0}};

  const auto options = gui::processOptionsForProject(state, "video.mov");
  CHECK(options.input_label == "video.mov");
  CHECK(options.fixed_frame_interval == 8U);
  CHECK(options.selection_profile == "fixed");
  CHECK(options.regions == state.regions);
  const auto config = gui::configForProject(state, fe::Config{});
  CHECK(config.output.image_format == fe::ImageFormat::png);
  CHECK_FALSE(config.output.use16Bit(10));
  CHECK(gui::outputOptionsForProject(state).group_keyframes_by_region);

  state.regions.clear();
  CHECK_FALSE(gui::outputOptionsForProject(state).group_keyframes_by_region);
  state.regions = {{8.0, 10.0}};

  gui::addRegion(state, 4.0, 2.0);
  REQUIRE(state.regions.size() == 2U);
  CHECK(state.regions[0] == fe::TimeRange{2.0, 4.0});
  CHECK(gui::regionIndexAt(state.regions, 3.0) == 0U);
  CHECK_FALSE(gui::regionIndexAt(state.regions, 6.0));
  CHECK(gui::removeRegionAt(state, 3.0));
  CHECK_FALSE(gui::removeRegionAt(state, 3.0));
  CHECK(state.regions == std::vector<fe::TimeRange>{{8.0, 10.0}});
}

TEST_CASE("desktop output choices match the source and always start in 8-bit SDR") {
  using enum fe::ImageFormat;
  using enum fe::ImageDepth;
  for (auto format : {jpg, png, tiff, mp4}) {
    for (auto depth : {8, 10, 12}) {
      for (bool hdr : {false, true}) {
        CAPTURE(format, depth, hdr);
        const auto choices = gui::outputChoices(format, depth, hdr);
        REQUIRE_FALSE(choices.empty());
        CHECK(choices.front() == gui::defaultOutput(format));
        CHECK(std::string(gui::outputLabel(choices.front())) == "8-bit SDR");
        CHECK_FALSE(choices.front().use16Bit(depth));
        const bool lossless = format == png || format == tiff;
        const bool precise = lossless && (depth > 8 || hdr);
        const bool preserve = hdr && format != jpg;
        REQUIRE(choices.size() == 1U + precise + preserve);
        if (precise) CHECK(choices[1] == fe::OutputConfig{format, sixteen});
        if (precise && !hdr) {
          CHECK(choices.back() == fe::OutputConfig{format, sixteen});
        }
        if (preserve) {
          CHECK(fe::isHdrFormat(choices.back().image_format));
          CHECK(std::string(gui::outputLabel(choices.back()))
                == (lossless ? "16-bit HDR" : "10-bit HDR"));
        }
        for (auto choice : choices) {
          choice.validate();
          gui::ProjectState state;
          state.image_format = choice.image_format;
          state.image_bit_depth = choice.image_bit_depth;
          CHECK(gui::configForProject(state, {}).output == choice);
          const auto still = gui::manualOutput(state);
          still.validate();
          if (format == mp4) {
            CHECK(still.image_format == (fe::isHdrFormat(choice.image_format) ? png_hdr : png));
            CHECK(still.use16Bit(depth) == fe::isHdrFormat(choice.image_format));
          } else {
            CHECK(still == choice);
          }
        }
      }
    }
  }
}

TEST_CASE("source colour reconciliation preserves 360 extraction and metadata") {
  gui::ProjectState project;
  project.sphere = {true, true, true, 105};
  project.embed_metadata = true;
  CHECK_FALSE(gui::reconcileColourMode(project, 8, false));
  project.image_format = fe::ImageFormat::png_hdr;
  project.image_bit_depth = fe::ImageDepth::sixteen;
  REQUIRE(gui::reconcileColourMode(project, 8, false));
  CHECK_FALSE(gui::reconcileColourMode(project, 8, false));
  const auto config = gui::configForProject(project, {});
  CHECK(config.output.image_format == fe::ImageFormat::png);
  CHECK(config.output.image_bit_depth == fe::ImageDepth::eight);
  CHECK(config.output.embed_metadata);
  CHECK(config.output.sphere == fe::SphericalConfig{true, true, true, 105});
}

TEST_CASE("only tagged 2:1 still extraction gets a panorama preset") {
  gui::ProjectState project;
  fe::VideoInfo info{3840, 1920};
  CHECK_FALSE(gui::presetPanorama(project, info));
  info.tagged_equirectangular = true;
  info.height = 2160;
  CHECK_FALSE(gui::presetPanorama(project, info));
  info.height = 1920;
  project.image_format = fe::ImageFormat::mp4;
  CHECK_FALSE(gui::presetPanorama(project, info));
  project.image_format = fe::ImageFormat::png;
  REQUIRE(gui::presetPanorama(project, info));
  CHECK(gui::configForProject(project, {}).output.sphere == fe::SphericalConfig{true, false, false, 100});
  CHECK_FALSE(gui::presetPanorama(project, info));
}

TEST_CASE("turning panorama off survives preview refresh and reopening the same video") {
  const auto directory = std::filesystem::temp_directory_path() /
      ("fe_projection_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const gui::ProjectStore store{directory};
  fe::VideoInfo info{3840, 1920};
  info.tagged_equirectangular = true;
  gui::ProjectState project;
  store.save("clip.mp4", project);
  project = store.load("clip.mp4");
  REQUIRE(gui::presetPanorama(project, info));
  project.sphere = {};
  project.projection_chosen = true;
  CHECK_FALSE(gui::presetPanorama(project, info));
  store.save("clip.mp4", project);
  auto restored = store.load("clip.mp4");
  CHECK_FALSE(gui::presetPanorama(restored, info));
  CHECK_FALSE(restored.sphere.enabled);
  std::filesystem::remove_all(directory);
}

TEST_CASE("MP4 output suspends panorama settings even across a project reload") {
  const auto directory = std::filesystem::temp_directory_path() /
      ("fe_mp4_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  gui::ProjectStore store{directory};
  gui::ProjectState project;
  project.projection_chosen = true;
  project.sphere = {true, true, true, 111};
  project.image_format = fe::ImageFormat::mp4;
  project.image_bit_depth = fe::ImageDepth::automatic;
  store.save("clip.mov", project);
  auto loaded = store.load("clip.mov");
  CHECK(loaded.sphere == project.sphere);
  CHECK(loaded.projection_chosen);
  auto config = gui::configForProject(loaded, {});
  CHECK_FALSE(config.output.sphere.enabled);
  CHECK_NOTHROW(config.output.validate());
  loaded.image_format = fe::ImageFormat::jpg;
  CHECK(gui::configForProject(loaded, {}).output.sphere == project.sphere);
  std::filesystem::remove_all(directory);
}

TEST_CASE("batch start waits for source inspection and validates the active output") {
  gui::ProjectState project;
  fe::VideoInfo input{1920, 1080};
  CHECK_FALSE(gui::supportsExtraction(project, nullptr));
  CHECK(gui::supportsExtraction(project, &input));
  project.sphere.enabled = true;
  CHECK_FALSE(gui::supportsExtraction(project, &input));
  project.image_format = fe::ImageFormat::mp4;
  CHECK(gui::supportsExtraction(project, &input));
  project.image_format = fe::ImageFormat::png_hdr;
  input.width = 2160;
  CHECK_FALSE(gui::supportsExtraction(project, &input));
  input.hdr_color = fe::HdrColor{9, 18};
  CHECK(gui::supportsExtraction(project, &input));
  CHECK_FALSE(fe::validPanoramaSize(126, 63));
  CHECK(fe::validPanoramaSize(128, 64));
  CHECK(fe::validPanoramaSize(32766, 16383));
  CHECK_FALSE(fe::validPanoramaSize(32768, 16384));
}
