#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/decoder.hpp"
#include "frame_extractor/metadata.hpp"

#include <opencv2/core/mat.hpp>

#include <filesystem>
#include <vector>

namespace frame_extractor::detail {

struct ImageEncodingSettings {
  int jpeg_quality{95};
  int png_compression_level{1};
};

class ImageFileWriter final {
 public:
  explicit ImageFileWriter(
      ImageFormat format,
      ImageEncodingSettings settings = {});

  // For an HDR source the format determines whether pixels preserve the
  // original transfer or have already been tone mapped to sRGB.
  void writeAtomically(
      const std::filesystem::path& path,
      const cv::Mat& frame_bgr,
      std::optional<HdrColor> source_hdr = {},
      const FrameMetadata& metadata = {}) const;

 private:
  ImageFormat format_;
  std::vector<int> encoding_parameters_;
};

}  // namespace frame_extractor::detail
