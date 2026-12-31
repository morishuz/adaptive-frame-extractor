#pragma once

#include "frame_extractor/tracking.hpp"
#include <opencv2/core.hpp>
#include <array>
#include <string>
#include <span>

namespace frame_extractor::sphere {

struct Face {
  const char* name;
  cv::Matx33d axes;
  std::array<int, 4> quaternion;  // Unnormalized camera-from-rig, scalar first.
};
extern const std::array<Face, 6> faces;

// Returns the rotation mapping reference rays to current image rays.
cv::Matx33d measure(const TrackingState& state, const FlowStepDiagnostics& diagnostics,
                    cv::Size size, double percentile, double& score,
                    std::span<const cv::Vec3d> origins = {});
cv::Vec3d bearing(double x, double y, cv::Size size);
cv::Point2d project(const cv::Vec3d& ray, cv::Size size);
double focal(int edge, int fov);
cv::Mat render(const cv::Mat& source, const cv::Matx33d& camera_from_reference,
               const Face* face, int fov);
std::string rig(int width, int fov);
std::string panoramaXmp(cv::Size size);

}  // namespace frame_extractor::sphere
