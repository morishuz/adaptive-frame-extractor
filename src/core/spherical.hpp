#pragma once

#include "frame_extractor/tracking.hpp"
#include <opencv2/core.hpp>
#include <array>
#include <string>

namespace frame_extractor::sphere {

struct Face {
  const char* name;
  cv::Matx33d axes;
  std::array<int, 4> quaternion;  // Unnormalized camera-from-rig, scalar first.
};
extern const std::array<Face, 6> faces;

// Returns the rotation mapping reference rays to current image rays.
cv::Matx33d measure(const TrackingState& state, const FlowStepDiagnostics& diagnostics,
                    cv::Size size, double percentile, double& score);
void mapToSource(TrackingState& state, cv::Size size, const cv::Matx33d& prediction);
cv::Mat render(const cv::Mat& source, const cv::Matx33d& camera_from_reference,
               const Face* face, int fov);
std::string rig(int width, int fov);
std::string panoramaXmp(cv::Size size);

}  // namespace frame_extractor::sphere
