#include "tiff_writer.hpp"
#include "hdr.hpp"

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
  std::unique_ptr<void, decltype(&cmsCloseProfile)> profile{
      cmsCreateRGBProfile(&white, &primaries, curves), cmsCloseProfile};
  if (!profile) throw std::runtime_error("Cannot create TIFF color profile");
  cmsSetProfileVersion(profile.get(), 4.4);
  const cmsVideoSignalType signal{color.primaries, color.transfer, 0, 1};
  cmsUInt32Number length{};
  if (!cmsWriteTag(profile.get(), cmsSigcicpTag, &signal)
      || !cmsSaveProfileToMem(profile.get(), nullptr, &length)) {
    throw std::runtime_error("Cannot tag HDR TIFF");
  }
  std::vector<unsigned char> bytes(length);
  if (!cmsSaveProfileToMem(profile.get(), bytes.data(), &length)) {
    throw std::runtime_error("Cannot serialize TIFF color profile");
  }
  return bytes;
}

}  // namespace

void writeTiff(const std::filesystem::path& path, const cv::Mat& bgr, std::optional<HdrColor> hdr) {
#ifdef _WIN32
  TIFF* handle = TIFFOpenW(path.c_str(), "w");
#else
  TIFF* handle = TIFFOpen(path.c_str(), "w");
#endif
  std::unique_ptr<TIFF, decltype(&TIFFClose)> file{handle, TIFFClose};
  if (!file) throw std::runtime_error("Cannot open TIFF output");
  const auto set = [&](ttag_t tag, auto... values) {
    if (!TIFFSetField(handle, tag, values...)) throw std::runtime_error("Cannot set TIFF field");
  };
  set(TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(bgr.cols));
  set(TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(bgr.rows));
  set(TIFFTAG_SAMPLESPERPIXEL, 3);
  set(TIFFTAG_BITSPERSAMPLE, bgr.depth() == CV_16U ? 16 : 8);
  set(TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  set(TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  set(TIFFTAG_COMPRESSION, COMPRESSION_LZW);
  set(TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
  set(TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(handle, 0));
  if (hdr) {
    auto profile = hdrProfile(*hdr);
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
