#include "frame_extractor/detail/path.hpp"
#include "frame_extractor/detail/image_writer.hpp"

#include "frame_extractor/detail/atomic_output_file.hpp"
#include "exif_writer.hpp"
#include "spherical.hpp"
#include "icc_profile.hpp"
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
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>

namespace frame_extractor::detail {
namespace {

// OpenCV omits colour metadata. Both sRGB and cICP precede PLTE and IDAT.
template <std::size_t N>
void tagPng(std::vector<unsigned char>& png, int depth,
            const std::array<unsigned char, N>& type_and_data) {
  constexpr int after_header = 8 + 12 + 13;  // signature and IHDR
  if (png.size() < after_header || png[24] != depth || png[25] != 2) {
    throw std::runtime_error("Expected an RGB PNG at the requested bit depth");
  }
  std::array<unsigned char, N + 8> chunk{};
  AV_WB32(chunk.data(), N - 4);
  std::copy(type_and_data.begin(), type_and_data.end(), chunk.begin() + 4);
  const auto crc = av_crc(
      av_crc_get_table(AV_CRC_32_IEEE_LE), 0xffffffffU, type_and_data.data(), N);
  AV_WB32(chunk.data() + 4 + N, crc ^ 0xffffffffU);
  png.insert(png.begin() + after_header, chunk.begin(), chunk.end());
}

void tagSrgbJpeg(std::vector<unsigned char>& jpeg) {
  if (jpeg.size() < 6 || AV_RB16(jpeg.data()) != 0xffd8) {
    throw std::runtime_error("Expected a JPEG");
  }
  // Keep JFIF's APP0 first when present. The Little CMS sRGB profile fits
  // in one APP2 segment (sequence number 1 of 1).
  std::size_t offset = 2;
  if (AV_RB16(jpeg.data() + 2) == 0xffe0) {
    offset = 4U + AV_RB16(jpeg.data() + 4);
    if (offset < 6 || offset > jpeg.size()) throw std::runtime_error("Invalid JPEG APP0");
  }
  const auto& profile = srgbProfile();
  std::vector<unsigned char> segment{
      0xff, 0xe2, 0, 0, 'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0, 1, 1};
  const auto length = segment.size() - 2 + profile.size();
  if (length > std::numeric_limits<std::uint16_t>::max()) {
    throw std::runtime_error("sRGB profile too large for JPEG APP2");
  }
  AV_WB16(segment.data() + 2, static_cast<std::uint16_t>(length));
  segment.insert(segment.end(), profile.begin(), profile.end());
  jpeg.insert(jpeg.begin() + static_cast<std::ptrdiff_t>(offset), segment.begin(), segment.end());
}

void tagPanorama(std::vector<unsigned char>& data, ImageFormat format, cv::Size size) {
  const auto xmp = sphere::panoramaXmp(size);
  if (format == ImageFormat::jpg) {
    constexpr char id[] = "http://ns.adobe.com/xap/1.0/";
    std::vector<unsigned char> app{0xff, 0xe1, 0, 0};
    app.insert(app.end(), id, id + sizeof(id));
    app.insert(app.end(), xmp.begin(), xmp.end());
    AV_WB16(app.data() + 2, static_cast<std::uint16_t>(app.size() - 2));
    const auto start = AV_RB16(data.data() + 2) == 0xffe0 ? 4U + AV_RB16(data.data() + 4) : 2U;
    data.insert(data.begin() + start, app.begin(), app.end());
  } else {
    constexpr char key[] = "iTXtXML:com.adobe.xmp";
    std::vector<unsigned char> chunk(4);
    chunk.insert(chunk.end(), key, key + sizeof(key));
    chunk.insert(chunk.end(), 4, 0);  // uncompressed, no language or translated keyword
    chunk.insert(chunk.end(), xmp.begin(), xmp.end());
    AV_WB32(chunk.data(), static_cast<std::uint32_t>(chunk.size() - 8));
    const auto crc = av_crc(av_crc_get_table(AV_CRC_32_IEEE_LE), 0xffffffffU,
                            chunk.data() + 4, chunk.size() - 4);
    chunk.resize(chunk.size() + 4);
    AV_WB32(chunk.data() + chunk.size() - 4, crc ^ 0xffffffffU);
    data.insert(data.begin() + 33, chunk.begin(), chunk.end());
  }
}

bool extensionMatches(
    const std::filesystem::path& path,
    ImageFormat format) {
  auto extension = pathToUtf8(path.extension());
  std::ranges::transform(extension, extension.begin(), [](unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  if (isTiff(format)) return extension == ".tiff" || extension == ".tif";
  return format == ImageFormat::jpg
      ? extension == ".jpg" || extension == ".jpeg"
      : extension == ".png";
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
                settings.png_compression_level,
                cv::IMWRITE_PNG_STRATEGY, cv::IMWRITE_PNG_STRATEGY_RLE}} {}

void ImageFileWriter::writeAtomically(
    const std::filesystem::path& path,
    const RenderedStill& image,
    const FrameMetadata& metadata) const {
  const auto& [frame_bgr, source_hdr] = image;
  if (isHdrFormat(format_) && (!source_hdr || frame_bgr.type() != CV_16UC3)) {
    throw std::invalid_argument("HDR output requires a 16-bit frame with HDR color metadata");
  }
  if (isVideoFormat(format_) || path.empty() || !extensionMatches(path, format_)) {
    throw std::invalid_argument(
        "image path extension does not match the selected format: "
        + pathToUtf8(path));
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
    writeTiff(output_file.temporaryPath(), image, format_, metadata);
    output_file.publish();
    return;
  }
  try {
    std::vector<unsigned char> encoded;
    const auto extension = pathToUtf8(path.extension());
    const bool ok = metadata.empty()
        ? cv::imencode(extension, frame_bgr, encoded, encoding_parameters_)
        : cv::imencodeWithMetadata(extension, frame_bgr, {cv::IMAGE_METADATA_EXIF},
              std::vector<std::vector<unsigned char>>{encodeExif(metadata)}, encoded, encoding_parameters_);
    if (!ok) {
      throw std::runtime_error("encoder returned no output");
    }
    if (format_ == ImageFormat::png_hdr) {
      tagPng<8>(encoded, 16, {'c', 'I', 'C', 'P', source_hdr->primaries, source_hdr->transfer, 0, 1});
    } else if (source_hdr && format_ == ImageFormat::png) {
      // Perceptual rendering intent.
      tagPng<5>(encoded, frame_bgr.depth() == CV_16U ? 16 : 8, {'s', 'R', 'G', 'B', 0});
    } else if (source_hdr && format_ == ImageFormat::jpg) {
      tagSrgbJpeg(encoded);
    }
    if (metadata.panorama) tagPanorama(encoded, format_, frame_bgr.size());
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
        "Failed to write image " + pathToUtf8(path) + ": " + error.what());
  }
  output_file.publish();
}

}  // namespace frame_extractor::detail
