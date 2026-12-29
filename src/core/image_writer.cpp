#include "frame_extractor/detail/image_writer.hpp"

#include "frame_extractor/detail/atomic_output_file.hpp"
#include "frame_extractor/detail/exif_writer.hpp"
#include "tiff_writer.hpp"

#include <opencv2/imgcodecs.hpp>

extern "C" {
#include <libavutil/crc.h>
#include <libavutil/intreadwrite.h>
}

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

namespace frame_extractor::detail {
namespace {

// OpenCV encodes the 16-bit RGB samples losslessly but omits their transfer
// function. PNG requires cICP before the first PLTE or IDAT chunk.
void tagHdrPng(std::vector<unsigned char>& png, HdrColor color) {
  constexpr int after_header = 8 + 12 + 13;  // signature and IHDR
  if (png.size() < after_header || png[24] != 16 || png[25] != 2) {
    throw std::runtime_error("Expected a 16-bit RGB PNG");
  }
  std::array<std::uint8_t, 16> chunk{
      0, 0, 0, 4, 'c', 'I', 'C', 'P', color.primaries, color.transfer, 0, 1};
  const auto crc = av_crc(
      av_crc_get_table(AV_CRC_32_IEEE_LE), 0xffffffffU, chunk.data() + 4, 8);
  AV_WB32(chunk.data() + 12, crc ^ 0xffffffffU);
  png.insert(png.begin() + after_header, chunk.begin(), chunk.end());
}

bool extensionMatches(
    const std::filesystem::path& path,
    ImageFormat format) {
  auto extension = path.extension().string();
  std::ranges::transform(extension, extension.begin(), [](unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  if (isTiff(format)) return extension == ".tiff" || extension == ".tif";
  return format == ImageFormat::jpg
      ? extension == ".jpg" || extension == ".jpeg"
      : extension == ".png";
}

// libtiff writes the file itself, so the metadata is added to the finished
// temporary file before it is published.
void embedTiffTelemetry(
    const std::filesystem::path& path,
    const FrameTelemetry& telemetry) {
  std::vector<unsigned char> encoded(std::filesystem::file_size(path));
  std::ifstream input{path, std::ios::binary};
  input.read(
      reinterpret_cast<char*>(encoded.data()),
      static_cast<std::streamsize>(encoded.size()));
  if (!input.good()) {
    throw std::runtime_error("Cannot read TIFF output to add metadata");
  }
  input.close();
  encoded = embedExif(ImageFormat::tiff, std::move(encoded), telemetry);
  std::ofstream output{path, std::ios::binary | std::ios::trunc};
  output.write(
      reinterpret_cast<const char*>(encoded.data()),
      static_cast<std::streamsize>(encoded.size()));
  output.close();
  if (!output.good()) {
    throw std::runtime_error("Cannot write TIFF metadata");
  }
}

}  // namespace

ImageFileWriter::ImageFileWriter(
    ImageFormat format,
    ImageEncodingSettings settings)
    : format_{format},
      encoding_parameters_{format == ImageFormat::jpg
          ? std::vector<int>{cv::IMWRITE_JPEG_QUALITY, settings.jpeg_quality}
          : std::vector<int>{
                cv::IMWRITE_PNG_COMPRESSION,
                settings.png_compression_level}} {}

void ImageFileWriter::writeAtomically(
    const std::filesystem::path& path,
    const cv::Mat& frame_bgr,
    std::optional<HdrColor> hdr,
    const FrameTelemetry* telemetry) const {
  if (isHdrFormat(format_) && (!hdr || frame_bgr.type() != CV_16UC3)) {
    throw std::invalid_argument("HDR output requires a 16-bit frame with HDR color metadata");
  }
  if (isVideoFormat(format_) || path.empty() || !extensionMatches(path, format_)) {
    throw std::invalid_argument(
        "image path extension does not match the selected format: "
        + path.string());
  }
  if (frame_bgr.empty()) {
    throw std::invalid_argument("image must not be empty");
  }

  std::error_code error;
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, error);
    if (error) {
      throw std::runtime_error(
          "Cannot create image output directory: " + error.message());
    }
  }

  if (frame_bgr.type() != CV_8UC3 && (format_ == ImageFormat::jpg || frame_bgr.type() != CV_16UC3)) {
    throw std::invalid_argument("Expected RGB pixels at a supported bit depth");
  }
  AtomicOutputFile output_file{path};
  if (isTiff(format_)) {
    writeTiff(output_file.temporaryPath(), frame_bgr, isHdrFormat(format_) ? hdr : std::nullopt);
    if (telemetry != nullptr) {
      embedTiffTelemetry(output_file.temporaryPath(), *telemetry);
    }
    output_file.publish();
    return;
  }
  try {
    std::vector<unsigned char> encoded;
    if (!cv::imencode(path.extension().string(), frame_bgr, encoded, encoding_parameters_)) {
      throw std::runtime_error("encoder returned no output");
    }
    if (format_ == ImageFormat::png_hdr) {
      tagHdrPng(encoded, *hdr);
    }
    if (telemetry != nullptr) {
      encoded = embedExif(format_, std::move(encoded), *telemetry);
    }
    std::ofstream output{output_file.temporaryPath(), std::ios::binary};
    output.write(
        reinterpret_cast<const char*>(encoded.data()),
        static_cast<std::streamsize>(encoded.size()));
    output.close();
    if (!output.good()) {
      throw std::runtime_error("cannot write encoded image data");
    }
  } catch (const std::exception& error) {
    throw std::runtime_error(
        "Failed to write image " + path.string() + ": " + error.what());
  }
  output_file.publish();
}

}  // namespace frame_extractor::detail
