#include "frame_extractor/diagnostics.hpp"
#include "frame_extractor/tracking.hpp"

#include "flow_sampling.hpp"
#include "spherical.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <opencv2/core.hpp>

#include <limits>
#include <vector>

namespace fe = frame_extractor;
using Catch::Approx;

TEST_CASE("analysis grid uses stable pixel spacing") {
  fe::Config config;
  const auto state = fe::initializeTrackingState(100, 60, config);
  const std::vector<fe::Point2f> expected{
      {4.0F, 4.0F}, {44.0F, 4.0F}, {84.0F, 4.0F},
      {4.0F, 44.0F}, {44.0F, 44.0F}, {84.0F, 44.0F}};
  CHECK(state.origin_points == expected);
  CHECK(state.alive_mask == std::vector<std::uint8_t>(expected.size(), 1U));
}

TEST_CASE("bilinear flow sampling handles interpolation and boundaries") {
  cv::Mat flow(2, 2, CV_32FC2);
  flow.at<cv::Vec2f>(0, 0) = {0.0F, 0.0F};
  flow.at<cv::Vec2f>(0, 1) = {2.0F, 4.0F};
  flow.at<cv::Vec2f>(1, 0) = {4.0F, 8.0F};
  flow.at<cv::Vec2f>(1, 1) = {6.0F, 12.0F};
  const auto sample = [&flow](std::span<const fe::Point2f> points) {
    return fe::detail::sampleBilinearFlow(
        flow.cols,
        flow.rows,
        points,
        [&flow](int x, int y) {
          const auto value = flow.at<cv::Vec2f>(y, x);
          return fe::Point2f{value[0], value[1]};
        });
  };
  const std::vector<fe::Point2f> interior{{0.5F, 0.25F}};
  const auto sampled = sample(interior);
  CHECK(sampled.values[0].x == Approx(2.0));
  CHECK(sampled.values[0].y == Approx(4.0));
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const std::vector<fe::Point2f> edges{{1.0F, 1.0F}, {-0.01F, 0.0F}, {2.0F, 1.0F}, {nan, 0.0F}};
  const auto edge_samples = sample(edges);
  CHECK(edge_samples.valid_mask == std::vector<std::uint8_t>{1U, 0U, 0U, 0U});
  CHECK(edge_samples.values[0] == fe::Point2f{6.0F, 12.0F});
}

TEST_CASE("image and lost-border masks have distinct boundaries") {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const std::vector<fe::Point2f> points{
      {0.0F, 0.0F}, {9.0F, 7.0F}, {-1.0F, 2.0F}, {-2.0F, 2.0F},
      {-2.01F, 2.0F}, {11.0F, 2.0F}, {11.01F, 2.0F}, {nan, 1.0F}};
  CHECK(fe::insideImage(points, 10, 8)
        == std::vector<std::uint8_t>{1U, 1U, 0U, 0U, 0U, 0U, 0U, 0U});
  CHECK(fe::beyondLostBorder(points, 10, 8, 2.0)
        == std::vector<std::uint8_t>{0U, 0U, 0U, 0U, 1U, 0U, 1U, 1U});
}

TEST_CASE("flow application clips motion and permanently loses points") {
  fe::Config config;
  config.max_step_norm_analysis_px = 5.0;
  config.sampling.lost_border_analysis_px = 1.0;
  fe::TrackingState state{{{1.0F, 1.0F}}, {{1.0F, 1.0F}}, {1U}};
  const fe::detail::SampledFlow flow{{{6.0F, 8.0F}}, {1U}};
  const auto diagnostics = fe::detail::applySampledFlow(state, flow, 3, 3, config);
  CHECK(state.current_points[0].x == Approx(4.0));
  CHECK(state.current_points[0].y == Approx(5.0));
  CHECK(diagnostics.in_bounds_mask == std::vector<std::uint8_t>{0U});
  CHECK(state.alive_mask == std::vector<std::uint8_t>{0U});
}

TEST_CASE("percentile and frame scores match NumPy semantics") {
  const std::vector<double> values{0.0, 10.0, 20.0, 30.0, std::numeric_limits<double>::quiet_NaN()};
  CHECK(fe::linearPercentile(values, 50.0) == Approx(15.0));
  CHECK(fe::linearPercentile(values, 80.0) == Approx(24.0));
  CHECK(fe::linearPercentile({}, 80.0) == Approx(0.0));

  fe::Config config;
  config.scoring.percentile = 50.0;
  const fe::TrackingState state{
      {{0.0F, 0.0F}, {0.0F, 0.0F}, {0.0F, 0.0F}},
      {{1.5F, 2.0F}, {3.0F, 4.0F}, {10.0F, 10.0F}},
      {1U, 1U, 0U}};
  const auto scores = fe::computeFrameScores(state, {{1U, 1U, 1U}}, 7, 0.25, config);
  CHECK(scores.global_score == Approx(3.75));
  CHECK(scores.in_bounds_points == 2U);
  CHECK(scores.in_bounds_ratio == Approx(2.0 / 3.0));
}

TEST_CASE("triggers preserve cause order and interval age behavior") {
  fe::TriggerConfig config;
  config.min_frames_since_keyframe = 2;
  config.main_threshold_analysis_px = 10.0;
  config.min_in_bounds_ratio = 0.5;
  config.max_frames_since_keyframe = 3;
  const fe::FrameScores scores{4, 0.4, 10.0, 1U, 0.25};
  CHECK_FALSE(fe::decideTrigger(scores, 1, config).triggered);
  const auto combined = fe::decideTrigger(scores, 3, config);
  CHECK(combined.reason == "main+in_bounds+interval");
  CHECK(combined.displayReason() == "motion+low_points+interval");
  config.min_frames_since_keyframe = 10;
  config.max_frames_since_keyframe = 2;
  CHECK(fe::decideTrigger({2, 0.2, 0.0, 10U, 1.0}, 2, config).reason == "interval");
}

TEST_CASE("cancellation token supports event consumers") {
  fe::CancellationToken token;
  CHECK_FALSE(token.isCancellationRequested());
  token.requestCancellation();
  CHECK(token.isCancellationRequested());
}

TEST_CASE("360 scoring removes yaw through the seam and retains local parallax") {
  fe::Config config;
  config.output.sphere.enabled = true;
  auto state = fe::initializeTrackingState(1024, 512, config);
  for (auto& point : state.current_points) point.x = std::fmod(point.x + 256.F, 1024.F);
  fe::FlowStepDiagnostics diagnostics{state.alive_mask};
  double residual{};
  const auto rotation = fe::sphere::measure(state, diagnostics, {1024, 512}, 80, residual);
  CHECK(residual < 0.001);
  CHECK(rotation(0, 2) == Approx(1));
  for (std::size_t i = 0; i < state.current_points.size(); i += 3)
    state.current_points[i].y += 24;
  fe::sphere::measure(state, diagnostics, {1024, 512}, 80, residual);
  CHECK(residual > 3);
}

TEST_CASE("360 panorama sampling wraps longitude and preserves 16-bit values") {
  cv::Mat source(128, 256, CV_16UC1);
  cv::randu(source, 0, 65535);
  const auto rotated = fe::sphere::render(source, fe::sphere::faces[1].axes, nullptr, 100);
  CHECK(cv::norm(rotated.colRange(0,192), source.colRange(64,256), cv::NORM_INF) == 0);
  CHECK(cv::norm(rotated.colRange(192,256), source.colRange(0,64), cv::NORM_INF) == 0);
}

TEST_CASE("360 remapping handles partial strips and an unchanged reference") {
  // A half-turn about the forward axis reverses both panorama coordinates.
  cv::Mat source(131, 262, CV_16UC3);
  cv::randu(source, 0, 65535);
  const cv::Matx33d roll{-1,0,0, 0,-1,0, 0,0,1};
  const auto rotated = fe::sphere::render(source, roll, nullptr, 100);
  cv::Mat expected;
  cv::flip(source, expected, -1);
  CHECK(cv::norm(rotated, expected, cv::NORM_INF) == 0);
  const auto reference = fe::sphere::render(source, cv::Matx33d::eye(), nullptr, 100);
  CHECK(reference.data == source.data);
}

TEST_CASE("fractional longitude remains valid across a panorama seam") {
  fe::Config config;
  config.output.sphere.enabled = true;
  fe::TrackingState state{{{0, 20}}, {{0, 20}}, {1}};
  const auto diagnostics = fe::detail::applySampledFlow(state, {{{-0.25F, 0}}, {1}}, 128, 64, config);
  CHECK(state.current_points.front().x == 127.75F);
  CHECK(diagnostics.in_bounds_mask.front() == 1);
  CHECK(state.alive_mask.front() == 1);
}

TEST_CASE("spherical fit recovers combined yaw pitch and roll") {
  fe::Config config;
  config.output.sphere.enabled = true;
  const cv::Size size{1024, 512};
  auto grid = fe::initializeTrackingState(size.width, size.height, config);
  const cv::Matx33d yaw{0.8,0,0.6, 0,1,0, -0.6,0,0.8};
  const cv::Matx33d pitch{1,0,0, 0,0.8,-0.6, 0,0.6,0.8};
  const cv::Matx33d roll{0.8,-0.6,0, 0.6,0.8,0, 0,0,1};
  const auto rotation = yaw * pitch * roll;
  for (auto& p : grid.current_points) {
    const auto q = fe::sphere::project(rotation * fe::sphere::bearing(p.x, p.y, size), size);
    p = {static_cast<float>(q.x), static_cast<float>(q.y)};
  }
  double residual{};
  const auto fit = fe::sphere::measure(grid, {grid.alive_mask}, size, 80, residual);
  CHECK(cv::norm(fit - rotation) < 1e-5);
  CHECK(residual < 0.001);
}

TEST_CASE("six-view maps match strip rendering at both depths and respect the memory budget") {
  const cv::Size size{516, 258};
  const auto pose = fe::sphere::faces[1].axes;
  const auto identity = cv::Matx33d::eye();
  CHECK(fe::sphere::SixViewRenderer({8192, 4096}, 100, false).caching());
  CHECK_FALSE(fe::sphere::SixViewRenderer({16384, 8192}, 100, false).caching());
  for (const int fov : {90, 100, 120}) {
    fe::sphere::SixViewRenderer cached{size, fov, false};
    fe::sphere::SixViewRenderer small{size, fov, false, 1};
    fe::sphere::SixViewRenderer stabilized{size, fov, true};
    CHECK_FALSE(small.caching());
    CHECK_FALSE(stabilized.caching());
    for (const int type : {CV_8UC3, CV_16UC3}) {
      cv::Mat pixels(size, type);
      cv::randu(pixels, 0, type == CV_8UC3 ? 256 : 65536);
      for (std::size_t i = 0; i < fe::sphere::faces.size(); ++i) {
        CAPTURE(i, fov, type);
        const auto* face = &fe::sphere::faces[i];
        const auto normal = fe::sphere::render(pixels, identity, face, fov);
        CHECK(cv::norm(cached.view(pixels, i, identity), normal, cv::NORM_INF) == 0);
        CHECK(cv::norm(cached.view(pixels, i, pose), normal, cv::NORM_INF) == 0);
        CHECK(cv::norm(small.view(pixels, i, pose), normal, cv::NORM_INF) == 0);
        const auto rotated = fe::sphere::render(pixels, pose, face, fov);
        CHECK(cv::norm(stabilized.view(pixels, i, pose), rotated, cv::NORM_INF) == 0);
      }
      CHECK(cached.caching());
    }
  }
}

TEST_CASE("perspective views face the six cardinal directions and agree with rig rotations") {
  cv::Mat rays(258, 516, CV_32FC3);
  for (int y = 0; y < rays.rows; ++y)
    for (int x = 0; x < rays.cols; ++x)
      rays.at<cv::Vec3f>(y, x) = cv::Vec3f(fe::sphere::bearing(x, y, rays.size()));
  const cv::Vec3d directions[]{{0,0,1}, {1,0,0}, {0,0,-1}, {-1,0,0}, {0,-1,0}, {0,1,0}};
  for (std::size_t i = 0; i < fe::sphere::faces.size(); ++i) {
    const auto& face = fe::sphere::faces[i];
    CAPTURE(face.name);
    const auto view = fe::sphere::render(rays, cv::Matx33d::eye(), &face, 100);
    CHECK(cv::norm(cv::Vec3d(view.at<cv::Vec3f>(64, 64)) - directions[i]) < 0.01);
    const auto [w,x,y,z] = face.quaternion;
    const cv::Matx33d skew{0.,-double(z),double(y), double(z),0.,-double(x), -double(y),double(x),0.};
    const auto camera = cv::Matx33d::eye() + 2.0 / (w*w+x*x+y*y+z*z) * (w*skew + skew*skew);
    CHECK(cv::norm(camera * face.axes - cv::Matx33d::eye()) < 1e-10);
  }
}
