#pragma once

#include "spherical.hpp"
#include "frame_extractor/image_processing.hpp"

namespace frame_extractor::sphere {

class SphericalTracker {
 public:
  void reset(const cv::Mat& reference, const TrackingState& grid);
  void update(const cv::Mat& current, TrackingState& grid, FlowStepDiagnostics& diagnostics,
              cv::DISOpticalFlow& solver, const Config& config, TrackingStepTimings& timings);
  void acceptKeyframe(const cv::Mat& frame, bool selected, bool fixed);

  [[nodiscard]] const cv::Matx33d& pose() const { return pose_; }
  [[nodiscard]] double scoringSeconds() const { return scoring_seconds_; }
  [[nodiscard]] bool confident() const { return confident_; }
  [[nodiscard]] FrameScores scores(std::int64_t index, double timestamp) const;

 private:
  cv::Mat reference_;
  std::vector<cv::Vec3d> origins_;
  cv::Matx33d anchor_{cv::Matx33d::eye()};
  cv::Matx33d pose_{cv::Matx33d::eye()};
  cv::Matx33d velocity_{cv::Matx33d::eye()};
  std::size_t in_bounds_{};
  double parallax_{};
  double scoring_seconds_{};
  bool confident_{};
  int steps_{};
  int misses_{};
};

}  // namespace frame_extractor::sphere
