#include "spherical.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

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

namespace {
cv::Vec3d bearing(double x, double y, cv::Size size) {
  const double lon = ((x + 0.5) / size.width - 0.5) * 2 * CV_PI;
  const double lat = ((y + 0.5) / size.height - 0.5) * CV_PI;
  return {std::sin(lon)*std::cos(lat), std::sin(lat), std::cos(lon)*std::cos(lat)};
}

double focal(int edge, int fov) {
  return edge / (2 * std::tan(fov * CV_PI / 360));
}
}  // namespace

cv::Matx33d measure(const TrackingState& state, const FlowStepDiagnostics& diagnostics,
                    cv::Size size, double percentile, double& score) {
  std::vector<cv::Vec3d> a, b;
  for (std::size_t i = 0; i < state.origin_points.size(); ++i) {
    if (!state.alive_mask[i] || !diagnostics.in_bounds_mask[i]) continue;
    const auto p = state.origin_points[i], q = state.current_points[i];
    a.push_back(bearing(p.x, p.y, size));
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
    const double scale = std::max(0.1, 1.5 * linearPercentile(errors, 50));
    for (std::size_t i = 0; i < a.size(); ++i)
      weights[i] = scale / std::max(scale, errors[i]);
  }
  score = linearPercentile(errors, percentile);
  return rotation;
}

void mapToSource(TrackingState& state, cv::Size size, const cv::Matx33d& prediction) {
  for (auto& p : state.current_points) {
    const auto ray = prediction * bearing(p.x, p.y, size);
    const double u = (std::atan2(ray[0], ray[2]) / (2*CV_PI) + .5) * size.width - .5;
    const double v = (std::atan2(ray[1], std::hypot(ray[0], ray[2])) / CV_PI + .5) * size.height - .5;
    p = {static_cast<float>(u), static_cast<float>(v)};
  }
}

cv::Mat render(const cv::Mat& source, const cv::Matx33d& camera_from_reference,
               const Face* face, int fov) {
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
          const auto ray = transform * direction;
          const double u = (std::atan2(ray[0], ray[2]) / (2*CV_PI) + .5) * source.cols - .5;
          const double v = (std::atan2(ray[1], std::hypot(ray[0], ray[2])) / CV_PI + .5) * source.rows - .5;
          pixels[x] = {static_cast<float>(u), static_cast<float>(std::clamp(v, 0., source.rows - 1.))};
        }
      }
      cv::remap(source, output.rowRange(start, start + map.rows), map, cv::noArray(),
                cv::INTER_LINEAR, cv::BORDER_WRAP);
    }
  });
  return output;
}

std::string rig(int width, int fov) {
  const int edge = width / 4;
  const double f = focal(edge, fov);
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(14) << R"([{"cameras":[)";
  for (const auto& face : faces) {
    if (&face != &faces.front()) out << ',';
    out << R"({"image_prefix":")" << face.name
        << R"(/","camera_model_name":"PINHOLE","camera_params":[)"
        << f << ',' << f << ',' << edge*.5 << ',' << edge*.5 << "],";
    if (&face == &faces.front()) {
      out << R"("ref_sensor":true})";
    } else {
      const auto& q = face.quaternion;
      const double norm = std::sqrt(q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3]);
      out << R"("cam_from_rig_rotation":[)" << q[0]/norm << ',' << q[1]/norm << ','
          << q[2]/norm << ',' << q[3]/norm << R"(],"cam_from_rig_translation":[0,0,0]})";
    }
  }
  return out.str() + "]}]\n";
}

std::string panoramaXmp(cv::Size size) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">)"
      << R"(<rdf:Description rdf:about="" xmlns:GPano="http://ns.google.com/photos/1.0/panorama/")"
      << R"( GPano:ProjectionType="equirectangular" GPano:UsePanoramaViewer="True")"
      << R"( GPano:CroppedAreaLeftPixels="0" GPano:CroppedAreaTopPixels="0")"
      << R"( GPano:FullPanoWidthPixels=")" << size.width << R"(" GPano:FullPanoHeightPixels=")" << size.height
      << R"(" GPano:CroppedAreaImageWidthPixels=")" << size.width
      << R"(" GPano:CroppedAreaImageHeightPixels=")" << size.height << R"("/></rdf:RDF></x:xmpmeta>)";
  return out.str();
}
}  // namespace frame_extractor::sphere
