#include "spherical.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <new>
#include <stdexcept>

namespace frame_extractor::sphere {

// Columns are right, down and forward in the reference panorama.
const std::array<Face, 6> faces{{
    {"front", cv::Matx33d::eye(), {1,0,0,0}},
    {"right", {0,0,1, 0,1,0, -1,0,0}, {1,0,-1,0}},
    {"back", {-1,0,0, 0,1,0, 0,0,-1}, {0,0,1,0}},
    {"left", {0,0,-1, 0,1,0, 1,0,0}, {1,0,1,0}},
    {"up", {1,0,0, 0,0,-1, 0,1,0}, {1,-1,0,0}},
    {"down", {1,0,0, 0,0,1, 0,-1,0}, {1,1,0,0}},
}};

cv::Vec3d bearing(double x, double y, cv::Size size) {
  const double lon = ((x + 0.5) / size.width - 0.5) * 2 * CV_PI;
  const double lat = ((y + 0.5) / size.height - 0.5) * CV_PI;
  return {std::sin(lon)*std::cos(lat), std::sin(lat), std::cos(lon)*std::cos(lat)};
}

double focal(int edge, int fov) {
  return edge / (2 * std::tan(fov * CV_PI / 360));
}

cv::Point2d project(const cv::Vec3d& ray, cv::Size size) {
  return {(std::atan2(ray[0], ray[2]) / (2*CV_PI) + .5) * size.width - .5,
          (std::atan2(ray[1], std::hypot(ray[0], ray[2])) / CV_PI + .5) * size.height - .5};
}

namespace {

cv::Mat renderStrips(const cv::Mat& source, const cv::Matx33d& camera_from_reference,
                     const Face* face, int fov, cv::Mat* coordinates, cv::Mat* fractions) {
  const int edge = source.cols / 4;
  const auto size = face ? cv::Size(edge, edge) : source.size();
  const auto transform = face ? camera_from_reference * face->axes : camera_from_reference;
  const double f = focal(edge, fov);
  if (!face && transform == cv::Matx33d::eye()) return source;

  // Longitude is constant down a column and latitude across a row. Keep the
  // same double precision rays as bearing() without repeating trig per pixel.
  std::vector<cv::Vec2d> longitude;
  if (!face) {
    longitude.reserve(static_cast<std::size_t>(size.width));
    for (int x = 0; x < size.width; ++x) {
      const double lon = ((x + 0.5) / size.width - 0.5) * 2 * CV_PI;
      longitude.emplace_back(std::sin(lon), std::cos(lon));
    }
  }

  cv::Mat output(size, source.type());
  // Remap independent strips with a 1 MiB scratch budget per worker.
  constexpr int map_pixels = (1024 * 1024) / sizeof(cv::Vec2f);
  const int rows = std::clamp(map_pixels / size.width, 1, 32);
  const int strips = (size.height + rows - 1) / rows;
  cv::parallel_for_(cv::Range(0, strips), [&](const cv::Range& range) {
    cv::Mat scratch(rows, size.width, CV_32FC2);
    for (int strip = range.start; strip < range.end; ++strip) {
      const int start = strip * rows;
      const auto map = scratch.rowRange(0, std::min(rows, size.height - start));
      for (int row = 0; row < map.rows; ++row) {
        auto* pixels = scratch.ptr<cv::Vec2f>(row);
        const int y = start + row;
        const double lat = ((y + 0.5) / size.height - 0.5) * CV_PI;
        const double sin_lat = std::sin(lat), cos_lat = std::cos(lat);
        for (int x = 0; x < size.width; ++x) {
          cv::Vec3d direction;
          if (face) {
            direction = {(x + .5 - edge*.5)/f, (y + .5 - edge*.5)/f, 1.};
          } else {
            const auto& lon = longitude[static_cast<std::size_t>(x)];
            direction = {lon[0]*cos_lat, sin_lat, lon[1]*cos_lat};
          }
          const auto [u, v] = project(transform * direction, source.size());
          pixels[x] = {static_cast<float>(u), static_cast<float>(std::clamp(v, 0., source.rows - 1.))};
        }
      }
      if (coordinates) {
        cv::convertMaps(map, cv::noArray(), coordinates->rowRange(start, start + map.rows),
                        fractions->rowRange(start, start + map.rows), CV_16SC2);
      }
      cv::remap(source, output.rowRange(start, start + map.rows), map, cv::noArray(),
                cv::INTER_LINEAR, cv::BORDER_WRAP);
    }
  });
  return output;
}

}  // namespace

cv::Mat render(const cv::Mat& source, const cv::Matx33d& camera_from_reference,
               const Face* face, int fov) {
  return renderStrips(source, camera_from_reference, face, fov, nullptr, nullptr);
}

SixViewRenderer::SixViewRenderer(cv::Size source, int fov, bool stabilize, std::size_t budget_bytes)
    : size_{source}, fov_{fov}, stabilize_{stabilize} {
  const auto edge = static_cast<std::size_t>(size_.width / 4);
  constexpr auto bytes_per_pixel = sizeof(cv::Vec2s) + sizeof(std::uint16_t);
  cache_ = !stabilize && edge * edge * faces.size() * bytes_per_pixel <= budget_bytes;
}

cv::Mat SixViewRenderer::view(const cv::Mat& source, std::size_t index, const cv::Matx33d& pose) {
  if (source.size() != size_) throw std::invalid_argument("Panorama dimensions changed during export");
  const auto& face = faces.at(index);
  if (stabilize_) return render(source, pose, &face, fov_);
  if (cache_) {
    auto& xy = coordinates_[index];
    auto& weights = fractions_[index];
    if (!xy.empty()) {
      cv::Mat output;
      cv::remap(source, output, xy, weights, cv::INTER_LINEAR, cv::BORDER_WRAP);
      return output;
    }
    // Populate in strips on first use, without allocating a full float map.
    const int edge = size_.width / 4;
    try {
      xy.create(edge, edge, CV_16SC2);
      weights.create(edge, edge, CV_16UC1);
      return renderStrips(source, cv::Matx33d::eye(), &face, fov_, &xy, &weights);
    } catch (const cv::Exception& e) {
      if (e.code != cv::Error::StsNoMem) throw;
    } catch (const std::bad_alloc&) {
      // The cache is optional. Release it before falling back to strip rendering.
    }
    coordinates_ = {};
    fractions_ = {};
    cache_ = false;
  }
  return render(source, cv::Matx33d::eye(), &face, fov_);
}

}  // namespace frame_extractor::sphere
