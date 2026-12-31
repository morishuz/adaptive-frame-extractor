#include "tiff_writer.hpp"
#include "spherical.hpp"
#include "exif_writer.hpp"
#include "hdr.hpp"
#include "icc_profile.hpp"

#include <lcms2.h>
#include <tiffio.h>
#include <opencv2/imgproc.hpp>

extern "C" {
#include <libavutil/csp.h>
}

#include <array>
#include <memory>
#include <stdexcept>
#include <vector>

namespace frame_extractor::detail {
namespace {

// The ICC cICP tag carries the same H.273 identifiers as PNG. Provide a
// normalized matrix/TRC fallback for readers that only understand SDR profiles.
std::vector<unsigned char> hdrProfile(HdrColor color) {
  const auto* desc = av_csp_primaries_desc_from_id(static_cast<AVColorPrimaries>(color.primaries));
  if (!desc) throw std::runtime_error("Unsupported TIFF color primaries");
  const auto xy = [](AVCIExy point) {
    return cmsCIExyY{av_q2d(point.x), av_q2d(point.y), 1.0};
  };
  const auto white = xy(desc->wp);
  const cmsCIExyYTRIPLE primaries{xy(desc->prim.r), xy(desc->prim.g), xy(desc->prim.b)};
  const auto& linear = linearTable(color);
  std::array<cmsUInt16Number, 4097> samples{};
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const auto index = (i * (linear.size() - 1) + 2048) / 4096;
    samples[i] = cv::saturate_cast<cmsUInt16Number>(65535.0F * linear[index] / linear.back());
  }
  std::unique_ptr<cmsToneCurve, decltype(&cmsFreeToneCurve)> curve{
      cmsBuildTabulatedToneCurve16(nullptr, 4097, samples.data()), cmsFreeToneCurve};
  if (!curve) throw std::runtime_error("Cannot create TIFF transfer curve");
  cmsToneCurve* curves[]{curve.get(), curve.get(), curve.get()};
  IccProfile profile{
      cmsCreateRGBProfile(&white, &primaries, curves), cmsCloseProfile};
  if (!profile) throw std::runtime_error("Cannot create TIFF color profile");
  cmsSetProfileVersion(profile.get(), 4.4);
  const cmsVideoSignalType signal{color.primaries, color.transfer, 0, 1};
  if (!cmsWriteTag(profile.get(), cmsSigcicpTag, &signal)) {
    throw std::runtime_error("Cannot tag HDR TIFF");
  }
  return serializeProfile(profile.get());
}

}  // namespace

void writeTiff(const std::filesystem::path& path, const RenderedStill& image,
               ImageFormat format, const FrameMetadata& metadata) {
  const auto& [bgr, source_hdr] = image;
#ifdef _WIN32
  TIFF* handle = TIFFOpenW(path.c_str(), "w");
#else
  TIFF* handle = TIFFOpen(path.c_str(), "w");
#endif
  std::unique_ptr<TIFF, decltype(&TIFFClose)> file{handle, TIFFClose};
  if (!file) throw std::runtime_error("Cannot open TIFF output");
  if (!metadata.empty()) writeExif(handle, metadata);
  const auto set = [&](ttag_t tag, auto... values) {
    if (!TIFFSetField(handle, tag, values...)) throw std::runtime_error("Cannot set TIFF field");
  };
  if (metadata.panorama) {
    const auto xmp = sphere::panoramaXmp(bgr.size());
    set(TIFFTAG_XMLPACKET, static_cast<std::uint32_t>(xmp.size()), xmp.data());
  }
  set(TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(bgr.cols));
  set(TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(bgr.rows));
  set(TIFFTAG_SAMPLESPERPIXEL, 3);
  set(TIFFTAG_BITSPERSAMPLE, bgr.depth() == CV_16U ? 16 : 8);
  set(TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  set(TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  // LZW can cost seconds per 8K frame with little size reduction after
  // tone mapping to 16-bit sRGB. Keep the original samples verbatim.
  if (!isHdrFormat(format) && bgr.depth() == CV_16U) {
    set(TIFFTAG_COMPRESSION, COMPRESSION_NONE);
  } else {
    set(TIFFTAG_COMPRESSION, COMPRESSION_LZW);
    set(TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
  }
  set(TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(handle, 0));
  if (source_hdr) {
    const auto& profile = isHdrFormat(format) ? hdrProfile(*source_hdr) : srgbProfile();
    set(TIFFTAG_ICCPROFILE, static_cast<std::uint32_t>(profile.size()), profile.data());
  }
  cv::Mat row;
  for (int y = 0; y < bgr.rows; ++y) {
    cv::cvtColor(bgr.row(y), row, cv::COLOR_BGR2RGB);
    if (TIFFWriteScanline(handle, row.data, static_cast<std::uint32_t>(y)) < 0) {
      throw std::runtime_error("Cannot write TIFF pixels");
    }
  }
  if (!TIFFWriteDirectory(handle) || !TIFFFlush(handle)) {
    throw std::runtime_error("Cannot finish TIFF output");
  }
}

}  // namespace frame_extractor::detail
