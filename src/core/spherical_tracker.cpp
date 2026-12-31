#include "spherical_tracker.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace frame_extractor::sphere {

cv::Matx33d measure(const TrackingState& state, const FlowStepDiagnostics& diagnostics,
                    cv::Size size, double percentile, double& score,
                    std::span<const cv::Vec3d> origins) {
  if (!origins.empty() && origins.size() != state.origin_points.size())
    throw std::invalid_argument("360 reference grid changed");
  std::vector<cv::Vec3d> a, b;
  a.reserve(state.origin_points.size());
  b.reserve(state.origin_points.size());
  for (std::size_t i = 0; i < state.origin_points.size(); ++i) {
    if (!state.alive_mask[i] || !diagnostics.in_bounds_mask[i]) continue;
    const auto p = state.origin_points[i], q = state.current_points[i];
    a.push_back(origins.empty() ? bearing(p.x, p.y, size) : origins[i]);
    b.push_back(bearing(q.x, q.y, size));
  }
  score = 0;
  if (a.size() < 6) return cv::Matx33d::eye();
  std::vector<double> errors(a.size()), weights(a.size(), 1.);
  cv::Matx33d rotation;
  for (int pass = 0; pass < 3; ++pass) {
    cv::Matx33d covariance = cv::Matx33d::zeros();
    for (std::size_t i = 0; i < a.size(); ++i)
      covariance += weights[i] * (b[i] * a[i].t());
    cv::Matx33d u, vt;
    cv::Vec3d singular;
    cv::SVD::compute(covariance, singular, u, vt);
    if (cv::determinant(u * vt) < 0)
      for (int row = 0; row < 3; ++row) u(row, 2) *= -1;
    rotation = u * vt;
    for (std::size_t i = 0; i < a.size(); ++i)
      errors[i] = std::acos(std::clamp((rotation * a[i]).dot(b[i]), -1., 1.)) * 180 / CV_PI;
    if (pass == 2) break;
    const double scale = std::max(0.1, 1.5 * linearPercentile(errors, 50));
    for (std::size_t i = 0; i < a.size(); ++i)
      weights[i] = scale / std::max(scale, errors[i]);
  }
  score = linearPercentile(errors, percentile);
  return rotation;
}

namespace {
// Compare local texture after DIS alignment. Zero flow on a uniform image
// provides no evidence that the predicted rotation was correct.
struct Patch {
  bool textured;
  bool matches;
};

Patch comparePatch(const cv::Mat& a, const cv::Mat& b, Point2f p, Point2f q) {
  constexpr int radius = 3;
  constexpr int width = 2 * radius + 1;
  constexpr int samples = width * width;
  const int x = cvRound(p.x), y = cvRound(p.y);
  const int u = cvRound(q.x), v = cvRound(q.y);
  if (std::min(y, v) < radius || std::max(y, v) + radius >= a.rows) return {};
  double sa{}, sb{}, aa{}, bb{}, ab{};
  for (int dy = -radius; dy <= radius; ++dy) {
    const auto* left = a.ptr<unsigned char>(y + dy);
    const auto* right = b.ptr<unsigned char>(v + dy);
    for (int dx = -radius; dx <= radius; ++dx) {
      const double l = left[(x + dx + a.cols) % a.cols];
      const double r = right[(u + dx + b.cols) % b.cols];
      sa += l;
      sb += r;
      aa += l*l;
      bb += r*r;
      ab += l*r;
    }
  }
  aa -= sa*sa / samples;
  bb -= sb*sb / samples;
  ab -= sa*sb / samples;
  // Require a standard deviation of three luma levels and positive correlation.
  constexpr double min_energy = 9.0 * samples;
  return {bb >= min_energy, aa >= min_energy && bb >= min_energy && ab > 0.5 * std::sqrt(aa*bb)};
}
}  // namespace

void SphericalTracker::reset(const cv::Mat& reference, const TrackingState& grid) {
  *this = SphericalTracker{};
  reference_ = reference;
  if (grid.origin_points.size() < 6) {
    throw std::invalid_argument("360 tracking needs at least six analysis points");
  }
  for (const auto p : grid.origin_points) origins_.push_back(bearing(p.x, p.y, reference.size()));
}

void SphericalTracker::update(const cv::Mat& current, TrackingState& grid,
                              FlowStepDiagnostics& diagnostics, cv::DISOpticalFlow& solver,
                              const Config& config, TrackingStepTimings& timings) {
  if (current.size() != reference_.size() || grid.origin_points.size() != origins_.size())
    throw std::invalid_argument("360 analysis dimensions changed");
  const auto prediction = velocity_ * pose_ * anchor_.t();
  const auto aligned = render(current, prediction, nullptr, config.output.sphere.fov);
  grid.current_points = grid.origin_points;
  std::fill(grid.alive_mask.begin(), grid.alive_mask.end(), 1);
  diagnostics = stepTracking(grid, reference_, aligned, solver, config, &timings);

  const auto started = std::chrono::steady_clock::now();
  // Gate the entire estimate. Filtering individual patches out of the
  // parallax percentile would bias selection against large displacements.
  std::array<bool, 4> sectors{};
  std::size_t matches{}, textured{};
  in_bounds_ = 0;
  for (std::size_t i = 0; i < origins_.size(); ++i) {
    if (!diagnostics.in_bounds_mask[i]) continue;
    ++in_bounds_;
    const auto p = grid.origin_points[i];
    auto& q = grid.current_points[i];
    const auto patch = comparePatch(reference_, aligned, p, q);
    if (patch.textured) ++textured;
    if (patch.matches) {
      ++matches;
      sectors[static_cast<std::size_t>(p.x) * sectors.size() / static_cast<std::size_t>(current.cols)] = true;
    }
    const auto pixel = project(prediction * bearing(q.x, q.y, current.size()), current.size());
    q = {static_cast<float>(pixel.x), static_cast<float>(pixel.y)};
  }
  const bool was_confident = confident_;
  ++steps_;
  parallax_ = 0;
  // Require at least 5% of the grid and support in two longitude sectors.
  confident_ = matches >= 6 && matches * 20 >= origins_.size()
      && std::count(sectors.begin(), sectors.end(), true) >= 2;
  if (!confident_) {
    velocity_ = cv::Matx33d::eye();
    // Hold the last known orientation through outages. If the scene has
    // changed completely, resume from a textured frame without a pose jump.
    if (textured >= 6 && ++misses_ >= 3) {
      reference_ = current;
      anchor_ = pose_;
      steps_ = 0;
      misses_ = 0;
    }
  } else {
    const auto prior = pose_;
    pose_ = measure(grid, diagnostics, current.size(), config.scoring.percentile,
                    parallax_, origins_) * anchor_;
    // Never extrapolate a correction spanning an outage as one frame of motion.
    velocity_ = (was_confident || steps_ == 1) ? pose_ * prior.t() : cv::Matx33d::eye();
    misses_ = 0;
  }
  scoring_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

FrameScores SphericalTracker::scores(std::int64_t index, double timestamp) const {
  return {index, timestamp, parallax_, in_bounds_,
          static_cast<double>(in_bounds_) / static_cast<double>(origins_.size())};
}

void SphericalTracker::acceptKeyframe(const cv::Mat& frame, bool selected, bool fixed) {
  // Bound the visual baseline even with a long fixed extraction interval.
  if (confident_ && (selected || (fixed && (steps_ >= 30 || in_bounds_ * 2 < origins_.size())))) {
    anchor_ = pose_;
    reference_ = frame;
    steps_ = 0;
  }
}

}  // namespace frame_extractor::sphere
