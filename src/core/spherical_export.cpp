#include "spherical.hpp"

#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace frame_extractor::sphere {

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
