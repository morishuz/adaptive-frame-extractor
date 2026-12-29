#include "frame_extractor/config.hpp"
#include "frame_extractor/detail/exif_writer.hpp"
#include "frame_extractor/detail/image_writer.hpp"
#include "frame_extractor/extraction_run.hpp"
#include "frame_extractor/telemetry.hpp"
#include "fixture_support.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <tiffio.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <filesystem>
#include <optional>
#include <tuple>
#include <string>
#include <string_view>
#include <vector>

namespace fe = frame_extractor;
using Catch::Approx;
using Bytes = std::vector<std::uint8_t>;

namespace {

// --- protobuf builders -----------------------------------------------------

Bytes varint(std::uint64_t value) {
  Bytes out;
  do {
    std::uint8_t byte = value & 0x7FU;
    value >>= 7U;
    out.push_back(value != 0U ? static_cast<std::uint8_t>(byte | 0x80U) : byte);
  } while (value != 0U);
  return out;
}

Bytes concat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& part : parts) {
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

Bytes key(std::uint32_t number, int wire) { return varint((number << 3U) | static_cast<unsigned>(wire)); }
Bytes lengthDelimited(std::uint32_t number, const Bytes& body) {
  return concat({key(number, 2), varint(body.size()), body});
}
Bytes text(std::uint32_t number, const std::string& value) {
  return lengthDelimited(number, Bytes{value.begin(), value.end()});
}
Bytes number(std::uint32_t field, std::uint64_t value) { return concat({key(field, 0), varint(value)}); }
Bytes real(std::uint32_t field, double value) {
  Bytes raw(8);
  std::memcpy(raw.data(), &value, 8);
  return concat({key(field, 1), raw});
}

// A Mini 5 Pro style sample: GPS message at 3-3-4-1, altitude in mm at 3-3-4-2.
Bytes miniSample(double latitude, double longitude, std::int64_t altitude_mm, bool with_time = true) {
  const Bytes gps = lengthDelimited(1, concat({number(1, 1), real(2, latitude), real(3, longitude)}));
  Bytes position = concat({gps, number(2, static_cast<std::uint64_t>(altitude_mm))});
  if (with_time) {
    position = concat({position, lengthDelimited(6, text(1, "2026-12-01 13:36:06.546"))});
  }
  const Bytes header = lengthDelimited(
      1,
      lengthDelimited(
          1, concat({text(1, "dvtm_Mini5Pro.proto"), text(5, "SERIAL123"), text(10, "FC9313")})));
  const Bytes body = lengthDelimited(
      3, concat({lengthDelimited(1, number(1, 47745)), lengthDelimited(3, lengthDelimited(4, position))}));
  return concat({header, body});
}

// --- EXIF read-back --------------------------------------------------------

struct ParsedExif {
  std::map<std::uint16_t, std::string> ifd0_text;
  std::map<std::uint16_t, std::string> gps_text;
  std::map<std::uint16_t, std::vector<double>> gps_rationals;
  std::map<std::uint16_t, std::string> exif_text;
  std::map<std::uint16_t, unsigned> gps_bytes;
  // RATIONAL and SRATIONAL values, and SHORT values, of the Exif IFD.
  std::map<std::uint16_t, double> exif_rationals;
  std::map<std::uint16_t, unsigned> exif_shorts;
  bool has_gps{};
};

struct Reader {
  const std::uint8_t* base;
  std::size_t size;
  bool little;
  unsigned u16(std::size_t at) const {
    return little ? (base[at] | (base[at + 1] << 8U)) : ((base[at] << 8U) | base[at + 1]);
  }
  std::uint32_t u32(std::size_t at) const {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      v = little ? (v | (static_cast<std::uint32_t>(base[at + i]) << (8U * i))) : ((v << 8U) | base[at + i]);
    }
    return v;
  }
};

template <typename Visit>
void walkIfd(const Reader& r, std::size_t ifd, Visit&& visit) {
  REQUIRE(ifd + 2 <= r.size);
  const unsigned count = r.u16(ifd);
  for (unsigned index = 0; index < count; ++index) {
    const std::size_t entry = ifd + 2 + 12U * index;
    REQUIRE(entry + 12 <= r.size);
    const auto tag = static_cast<std::uint16_t>(r.u16(entry));
    const unsigned type = r.u16(entry + 2);
    const std::uint32_t n = r.u32(entry + 4);
    const std::size_t unit = type == 5 || type == 10 ? 8U : type == 3 ? 2U : type == 4 ? 4U : 1U;
    const std::size_t total = unit * n;
    const std::size_t value = total <= 4U ? entry + 8 : r.u32(entry + 8);
    REQUIRE(value + total <= r.size);
    visit(tag, type, n, value);
  }
}

ParsedExif parseTiff(const std::uint8_t* data, std::size_t size) {
  REQUIRE(size > 8);
  Reader r{data, size, data[0] == 'I', };
  REQUIRE(r.u16(2) == 42U);
  ParsedExif parsed;
  std::size_t exif_ifd = 0;
  std::size_t gps_ifd = 0;
  const auto str = [&](std::size_t at, std::uint32_t n) {
    return std::string{reinterpret_cast<const char*>(data + at), n > 0 ? n - 1 : 0};
  };
  walkIfd(r, r.u32(4), [&](std::uint16_t tag, unsigned type, std::uint32_t n, std::size_t value) {
    if (tag == 0x8769) {
      exif_ifd = r.u32(value);
    } else if (tag == 0x8825) {
      gps_ifd = r.u32(value);
    } else if (type == 2) {
      parsed.ifd0_text[tag] = str(value, n);
    }
  });
  if (exif_ifd != 0) {
    walkIfd(r, exif_ifd, [&](std::uint16_t tag, unsigned type, std::uint32_t n, std::size_t value) {
      if (type == 2) {
        parsed.exif_text[tag] = str(value, n);
      } else if (type == 3) {
        parsed.exif_shorts[tag] = r.u16(value);
      } else if (type == 5) {
        parsed.exif_rationals[tag] = static_cast<double>(r.u32(value)) / r.u32(value + 4U);
      } else if (type == 10) {
        parsed.exif_rationals[tag] = static_cast<double>(static_cast<std::int32_t>(r.u32(value)))
            / static_cast<std::int32_t>(r.u32(value + 4U));
      }
    });
  }
  parsed.has_gps = gps_ifd != 0;
  if (gps_ifd == 0) {
    return parsed;
  }
  walkIfd(r, gps_ifd, [&](std::uint16_t tag, unsigned type, std::uint32_t n, std::size_t value) {
    if (type == 2) {
      parsed.gps_text[tag] = str(value, n);
    } else if (type == 1) {
      parsed.gps_bytes[tag] = data[value];
    } else if (type == 5) {
      std::vector<double> values;
      for (std::uint32_t i = 0; i < n; ++i) {
        values.push_back(static_cast<double>(r.u32(value + 8U * i)) / static_cast<double>(r.u32(value + 8U * i + 4U)));
      }
      parsed.gps_rationals[tag] = values;
    }
  });
  return parsed;
}

ParsedExif readExif(fe::ImageFormat format, const Bytes& file) {
  switch (format) {
    case fe::ImageFormat::tiff:
    case fe::ImageFormat::tiff_hdr:
      return parseTiff(file.data(), file.size());
    case fe::ImageFormat::jpg: {
      // SOI, optional JFIF, then APP1 "Exif\0\0".
      std::size_t at = 2;
      while (at + 4 < file.size() && file[at] == 0xFF) {
        const std::size_t length = (static_cast<std::size_t>(file[at + 2]) << 8U) | file[at + 3];
        if (file[at + 1] == 0xE1 && std::memcmp(&file[at + 4], "Exif\0\0", 6) == 0) {
          return parseTiff(&file[at + 10], length - 8U);
        }
        at += 2 + length;
      }
      FAIL("no Exif APP1 segment");
      break;
    }
    case fe::ImageFormat::png:
    case fe::ImageFormat::png_hdr: {
      std::size_t at = 8;
      while (at + 12 <= file.size()) {
        const std::size_t length = (static_cast<std::size_t>(file[at]) << 24U) | (static_cast<std::size_t>(file[at + 1]) << 16U)
            | (static_cast<std::size_t>(file[at + 2]) << 8U) | file[at + 3];
        if (std::memcmp(&file[at + 4], "eXIf", 4) == 0) {
          return parseTiff(&file[at + 8], length);
        }
        at += 12 + length;
      }
      FAIL("no eXIf chunk");
      break;
    }
    case fe::ImageFormat::mp4:
    case fe::ImageFormat::mp4_hdr:
      FAIL("not an image format");
      break;
  }
  return {};
}

double degrees(const std::vector<double>& dms) { return dms[0] + dms[1] / 60.0 + dms[2] / 3600.0; }

std::filesystem::path uniquePath(const std::string& name) {
  return std::filesystem::temp_directory_path()
      / ("fe_telemetry_"
         + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + name);
}

Bytes readFile(const std::filesystem::path& path) {
  std::ifstream input{path, std::ios::binary};
  REQUIRE(input.good());
  return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

// Encodes with the application's own writer, which is what produces the files
// that metadata is added to (TIFFs come from libtiff, not OpenCV).
Bytes writeImage(
    fe::ImageFormat format,
    const cv::Mat& image,
    const fe::FrameTelemetry* telemetry = nullptr,
    std::optional<fe::HdrColor> hdr = {}) {
  const auto path = uniquePath("image." + fe::toString(fe::withHdr(format, false)));
  fe::detail::ImageFileWriter{format}.writeAtomically(path, image, hdr, telemetry);
  auto bytes = readFile(path);
  std::filesystem::remove(path);
  return bytes;
}

struct DecodedImage {
  cv::Mat bgr;
  std::uint32_t icc_size{};
};

DecodedImage readImage(fe::ImageFormat format, const Bytes& bytes) {
  if (!fe::isTiff(format)) {
    return {cv::imdecode(bytes, cv::IMREAD_UNCHANGED)};
  }
  const auto path = uniquePath("decode.tiff");
  {
    std::ofstream output{path, std::ios::binary};
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  DecodedImage result;
  {
    std::unique_ptr<TIFF, decltype(&TIFFClose)> file{TIFFOpen(path.string().c_str(), "r"), TIFFClose};
    REQUIRE(file);
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint16_t bits{};
    REQUIRE(TIFFGetField(file.get(), TIFFTAG_IMAGEWIDTH, &width));
    REQUIRE(TIFFGetField(file.get(), TIFFTAG_IMAGELENGTH, &height));
    REQUIRE(TIFFGetField(file.get(), TIFFTAG_BITSPERSAMPLE, &bits));
    void* icc{};
    if (TIFFGetField(file.get(), TIFFTAG_ICCPROFILE, &result.icc_size, &icc) == 0) {
      result.icc_size = 0;
    }
    cv::Mat rgb(static_cast<int>(height), static_cast<int>(width), bits == 16 ? CV_16UC3 : CV_8UC3);
    for (int y = 0; y < rgb.rows; ++y) {
      REQUIRE(TIFFReadScanline(file.get(), rgb.ptr(y), static_cast<std::uint32_t>(y)) == 1);
    }
    cv::cvtColor(rgb, result.bgr, cv::COLOR_RGB2BGR);
  }
  std::filesystem::remove(path);
  return result;
}

fe::FrameTelemetry sampleTelemetry() {
  fe::FrameTelemetry telemetry;
  telemetry.make = "DJI";
  telemetry.model = "FC9313";
  telemetry.latitude = 51.772664;
  telemetry.longitude = -5.937411;
  telemetry.absolute_altitude = -12.771;
  telemetry.gps_date_time = "2026:12:01 13:36:06.546";
  return telemetry;
}

}  // namespace

TEST_CASE("DJI telemetry sample is decoded") {
  const auto bytes = miniSample(51.7733, 5.9372, -12771);
  const auto telemetry = fe::parseDjiTelemetrySample(bytes);
  REQUIRE(telemetry);
  CHECK(telemetry->hasPosition());
  CHECK(*telemetry->latitude == Approx(51.7733));
  CHECK(*telemetry->longitude == Approx(5.9372));
  CHECK(*telemetry->absolute_altitude == Approx(-12.771));
  CHECK(*telemetry->frame_number == 47745);
  CHECK(*telemetry->model == "FC9313");
  CHECK(*telemetry->serial_number == "SERIAL123");
  CHECK(*telemetry->gps_date_time == "2026:12:01 13:36:06.546");
}

TEST_CASE("DJI telemetry samples reuse the protocol and units sent earlier") {
  // Only the first sample of a real track carries the header and unit fields.
  const auto bare = [](double latitude, double longitude, std::int64_t altitude_mm) {
    const Bytes gps = lengthDelimited(1, concat({real(2, latitude), real(3, longitude)}));
    return lengthDelimited(
        3, lengthDelimited(3, lengthDelimited(4, concat({gps, number(2, static_cast<std::uint64_t>(altitude_mm))}))));
  };
  const auto second = bare(51.8, 5.9, 2000);
  CHECK_FALSE(fe::parseDjiTelemetrySample(second));  // stateless: unknown protocol

  fe::DjiParserState state;
  const auto first = fe::parseDjiTelemetrySample(miniSample(51.7, 5.8, 1000), &state);
  const auto later = fe::parseDjiTelemetrySample(second, &state);
  REQUIRE((first && later));
  CHECK(*first->latitude == Approx(51.7));
  CHECK(*later->latitude == Approx(51.8));
  CHECK(*later->longitude == Approx(5.9));
  CHECK(*later->absolute_altitude == Approx(2.0));
  CHECK(*later->model == "FC9313");
}

TEST_CASE("DJI telemetry rejects data that is not a DJI sample") {
  CHECK_FALSE(fe::parseDjiTelemetrySample(Bytes{}));
  CHECK_FALSE(fe::parseDjiTelemetrySample(Bytes{0x08, 0x01}));
  // Truncated mid-field must not crash or invent a position.
  auto bytes = miniSample(51.0, 5.0, 1000);
  bytes.resize(bytes.size() / 2);
  const auto telemetry = fe::parseDjiTelemetrySample(bytes);
  CHECK((!telemetry || !telemetry->hasPosition()));
}

TEST_CASE("DJI telemetry without a GPS fix has no position") {
  CHECK_FALSE(fe::parseDjiTelemetrySample(miniSample(0.0, 0.0, 0))->hasPosition());
}

TEST_CASE("telemetry lookup picks the nearest sample") {
  std::vector<fe::FrameTelemetry> samples(3);
  samples[0].time_seconds = 0.0;
  samples[1].time_seconds = 1.0;
  samples[2].time_seconds = 2.0;
  const fe::DroneTelemetry telemetry{samples};
  CHECK(telemetry.nearest(-5.0)->time_seconds == 0.0);
  CHECK(telemetry.nearest(0.4)->time_seconds == 0.0);
  CHECK(telemetry.nearest(0.6)->time_seconds == 1.0);
  CHECK(telemetry.nearest(9.0)->time_seconds == 2.0);
  CHECK(telemetry.atIndex(2)->time_seconds == 2.0);
  CHECK(telemetry.atIndex(3) == nullptr);
  CHECK(fe::DroneTelemetry{}.nearest(1.0) == nullptr);
}

TEST_CASE("EXIF metadata is embedded in every image format") {
  const auto [format, type] = GENERATE(
      std::tuple{fe::ImageFormat::jpg, CV_8UC3},
      std::tuple{fe::ImageFormat::png, CV_8UC3},
      std::tuple{fe::ImageFormat::png, CV_16UC3},
      std::tuple{fe::ImageFormat::png_hdr, CV_16UC3},
      std::tuple{fe::ImageFormat::tiff, CV_8UC3},
      std::tuple{fe::ImageFormat::tiff, CV_16UC3},
      std::tuple{fe::ImageFormat::tiff_hdr, CV_16UC3});
  CAPTURE(fe::toString(format), type);
  cv::Mat image{48, 64, type, cv::Scalar{10, 20, 30}};
  cv::randu(image, 0, 200);
  const auto hdr = fe::isHdrFormat(format) ? std::optional{fe::HdrColor{9, 18}} : std::nullopt;
  const auto telemetry = sampleTelemetry();
  const auto plain = writeImage(format, image, nullptr, hdr);
  const auto embedded = writeImage(format, image, &telemetry, hdr);
  CHECK(embedded.size() > plain.size());

  // Still a valid image, and the metadata does not change its pixels or its
  // colour description.
  const auto expected = readImage(format, plain);
  const auto decoded = readImage(format, embedded);
  REQUIRE_FALSE(decoded.bgr.empty());
  CHECK(decoded.bgr.size() == image.size());
  CHECK(decoded.bgr.type() == image.type());
  CHECK(cv::norm(decoded.bgr, expected.bgr, cv::NORM_INF) == 0.0);
  CHECK(decoded.icc_size == expected.icc_size);
  CHECK((decoded.icc_size > 0U) == (format == fe::ImageFormat::tiff_hdr));
  if (format == fe::ImageFormat::png_hdr) {
    const std::string bytes{embedded.begin(), embedded.end()};
    const auto tag = bytes.find("cICP");
    REQUIRE(tag != std::string::npos);
    CHECK(tag < bytes.find("IDAT"));
  }

  const auto exif = readExif(format, embedded);
  CHECK(exif.ifd0_text.at(0x010F) == "DJI");
  CHECK(exif.ifd0_text.at(0x0110) == "FC9313");
  CHECK(exif.exif_text.at(0x9003) == "2026:12:01 13:36:06");
  CHECK(exif.exif_text.at(0x9291) == "546");
  CHECK(exif.gps_text.at(0x0001) == "N");
  CHECK(exif.gps_text.at(0x0003) == "W");
  CHECK(degrees(exif.gps_rationals.at(0x0002)) == Approx(51.772664).margin(1e-6));
  CHECK(degrees(exif.gps_rationals.at(0x0004)) == Approx(5.937411).margin(1e-6));
  CHECK(exif.gps_bytes.at(0x0005) == 1U);  // below sea level
  CHECK(exif.gps_rationals.at(0x0006).front() == Approx(12.771));
  CHECK(exif.gps_text.at(0x001D) == "2026:12:01");
  CHECK(exif.gps_rationals.at(0x0007).at(2) == Approx(6.546));
}

TEST_CASE("EXIF embedding leaves images alone without a position or when malformed") {
  cv::Mat image{16, 16, CV_8UC3, cv::Scalar{1, 2, 3}};
  std::vector<unsigned char> encoded;
  REQUIRE(cv::imencode(".png", image, encoded));
  CHECK(fe::detail::embedExif(fe::ImageFormat::png, encoded, fe::FrameTelemetry{}) == encoded);

  const std::vector<unsigned char> junk{1, 2, 3};
  for (const auto format : {fe::ImageFormat::jpg, fe::ImageFormat::png, fe::ImageFormat::tiff}) {
    CHECK(fe::detail::embedExif(format, junk, sampleTelemetry()) == junk);
  }
}

TEST_CASE("embed_drone_metadata config option") {
  CHECK_FALSE(fe::Config{}.output.embed_drone_metadata);
  const auto path = std::filesystem::temp_directory_path() / "fe_embed_metadata_test.yaml";
  {
    std::ofstream file{path};
    file << "output:\n  embed_drone_metadata: true\n";
  }
  const auto config = fe::loadConfig(path);
  std::filesystem::remove(path);
  CHECK(config.output.embed_drone_metadata);
  CHECK(fe::dumpConfigYaml(config).find("embed_drone_metadata: true") != std::string::npos);
}

// --- DJI SRT subtitle files --------------------------------------------------

namespace {

// The first cues of an SRT file from a DJI Mini 4 Pro class drone.
constexpr const char* mini_srt =
    "1\n"
    "00:00:00,000 --> 00:00:00,016\n"
    "<font size=\"28\">FrameCnt: 1, DiffTime: 16ms\n"
    "2026-12-11 11:21:56.295\n"
    "[iso: 100] [shutter: 1/400.0] [fnum: 1.8] [ev: 1.3] [color_md: default] [focal_len: 24.00] "
    "[latitude: 51.807104] [longitude: 5.838773] [rel_alt: 32.000 abs_alt: 72.439] [ct: 4900] </font>\n"
    "\n"
    "2\n"
    "00:00:00,016 --> 00:00:00,032\n"
    "<font size=\"28\">FrameCnt: 2, DiffTime: 16ms\n"
    "2026-12-11 11:21:56.312\n"
    "[iso: 100] [shutter: 1/400.0] [fnum: 1.8] [ev: -0.7] [color_md: default] [focal_len: 24.00] "
    "[latitude: 51.807110] [longitude: 5.838780] [rel_alt: 32.100 abs_alt: 72.539] [ct: 4900] </font>\n"
    "\n";

fe::FrameTelemetry srtSample() {
  const auto samples = fe::parseDjiSrt(mini_srt);
  REQUIRE(samples.size() == 2U);
  return samples.front();
}

std::filesystem::path writeTempFile(const std::string& name, std::string_view contents) {
  const auto path = std::filesystem::temp_directory_path() / name;
  std::ofstream file{path, std::ios::binary};
  file << contents;
  return path;
}

}  // namespace

TEST_CASE("DJI SRT cues are parsed") {
  const auto samples = fe::parseDjiSrt(mini_srt);
  REQUIRE(samples.size() == 2U);
  const auto& first = samples[0];
  CHECK(first.time_seconds == Approx(0.0));
  CHECK(first.frame_number == 1);
  CHECK(*first.latitude == Approx(51.807104));
  CHECK(*first.longitude == Approx(5.838773));
  CHECK(*first.absolute_altitude == Approx(72.439));
  CHECK(*first.relative_altitude == Approx(32.0));
  CHECK(*first.iso == Approx(100.0));
  CHECK(*first.exposure_time == Approx(1.0 / 400.0));
  CHECK(*first.f_number == Approx(1.8));
  CHECK(*first.exposure_bias == Approx(1.3));
  CHECK(*first.focal_length_35mm == Approx(24.0));
  CHECK(*first.color_temperature == Approx(4900.0));
  CHECK(first.local_date_time == "2026:12:11 11:21:56.295");
  CHECK_FALSE(first.gps_date_time.has_value());
  CHECK(first.make == "DJI");

  CHECK(samples[1].time_seconds == Approx(0.016));
  CHECK(samples[1].frame_number == 2);
  CHECK(*samples[1].exposure_bias == Approx(-0.7));
}

TEST_CASE("DJI SRT parsing accepts older layouts and line endings") {
  // Older firmware: "longtitude", a single "altitude", f-number times 100,
  // CRLF line endings, a byte order mark, and no blank line at the end.
  const std::string text =
      "\xEF\xBB\xBF" "1\r\n"
      "00:00:01,000 --> 00:00:01,033\r\n"
      "SrtCnt : 1, DiffTime : 33ms\r\n"
      "2019-06-02 10:31:22,345,678\r\n"
      "[iso : 110] [shutter : 1/200.0] [fnum : 280] [ev : 0] [ct : 5500] [color_md : default] "
      "[focal_len : 240] [latitude: -33.856159] [longtitude: 151.215256] [altitude: 21.5]";
  const auto samples = fe::parseDjiSrt(text);
  REQUIRE(samples.size() == 1U);
  const auto& sample = samples.front();
  CHECK(sample.time_seconds == Approx(1.0));
  CHECK(*sample.latitude == Approx(-33.856159));
  CHECK(*sample.longitude == Approx(151.215256));
  CHECK(*sample.absolute_altitude == Approx(21.5));
  CHECK(*sample.f_number == Approx(2.8));
  CHECK(*sample.iso == Approx(110.0));
  CHECK(sample.local_date_time == "2019:06:02 10:31:22.345");
}

TEST_CASE("DJI SRT cues without a GPS fix keep camera settings only") {
  const auto samples = fe::parseDjiSrt(
      "1\n00:00:00,000 --> 00:00:00,033\n"
      "[iso: 400] [shutter: 1/50.0] [latitude: 0.000000] [longitude: 0.000000] "
      "[rel_alt: 0.000 abs_alt: 0.000]\n\n"
      "2\n00:00:00,033 --> 00:00:00,066\nnothing useful here\n\n");
  REQUIRE(samples.size() == 1U);
  CHECK_FALSE(samples.front().hasPosition());
  CHECK_FALSE(samples.front().absolute_altitude.has_value());
  CHECK(*samples.front().iso == Approx(400.0));
  CHECK(fe::parseDjiSrt("not a subtitle file").empty());
  CHECK(fe::parseDjiSrt("").empty());
}

TEST_CASE("EXIF from an SRT sample carries camera settings and local time") {
  const auto format = GENERATE(fe::ImageFormat::jpg, fe::ImageFormat::png, fe::ImageFormat::tiff);
  cv::Mat image{32, 32, CV_8UC3, cv::Scalar{10, 20, 30}};
  const auto telemetry = srtSample();
  const auto embedded = writeImage(format, image, &telemetry);
  REQUIRE_FALSE(readImage(format, embedded).bgr.empty());

  const auto exif = readExif(format, Bytes{embedded.begin(), embedded.end()});
  CHECK(exif.ifd0_text.at(0x010F) == "DJI");
  CHECK(exif.exif_text.at(0x9003) == "2026:12:11 11:21:56");
  CHECK(exif.exif_text.at(0x9291) == "295");
  // The camera clock's zone is unknown: no offset and no GPS time.
  CHECK_FALSE(exif.exif_text.contains(0x9011));
  CHECK_FALSE(exif.gps_text.contains(0x001D));
  CHECK(exif.exif_rationals.at(0x829A) == Approx(1.0 / 400.0));
  CHECK(exif.exif_rationals.at(0x829D) == Approx(1.8));
  CHECK(exif.exif_rationals.at(0x9204) == Approx(1.3));
  CHECK(exif.exif_shorts.at(0x8827) == 100U);
  CHECK(exif.exif_shorts.at(0xA405) == 24U);
  CHECK(exif.exif_rationals.at(0x9201) == Approx(std::log2(400.0)).margin(1e-3));  // ShutterSpeedValue
  CHECK(exif.exif_rationals.at(0x9202) == Approx(2.0 * std::log2(1.8)).margin(1e-3));  // ApertureValue
  CHECK(exif.ifd0_text.at(0x0132) == "2026:12:11 11:21:56");  // ModifyDate
  CHECK(exif.gps_text.at(0x0009) == "A");
  REQUIRE(exif.has_gps);
  CHECK(degrees(exif.gps_rationals.at(0x0002)) == Approx(51.807104).margin(1e-6));
  CHECK(degrees(exif.gps_rationals.at(0x0004)) == Approx(5.838773).margin(1e-6));
  CHECK(exif.gps_rationals.at(0x0006).front() == Approx(72.439));
}

TEST_CASE("EXIF without a position has no GPS block") {
  fe::FrameTelemetry telemetry;
  telemetry.iso = 400.0;
  telemetry.exposure_time = 0.02;
  cv::Mat image{16, 16, CV_8UC3, cv::Scalar{1, 2, 3}};
  std::vector<unsigned char> encoded;
  REQUIRE(cv::imencode(".jpg", image, encoded));
  const auto embedded = fe::detail::embedExif(fe::ImageFormat::jpg, encoded, telemetry);
  const auto exif = readExif(fe::ImageFormat::jpg, Bytes{embedded.begin(), embedded.end()});
  CHECK_FALSE(exif.has_gps);
  CHECK(exif.exif_shorts.at(0x8827) == 400U);
  CHECK(exif.exif_rationals.at(0x829A) == Approx(0.02));
}

TEST_CASE("Drone telemetry is found in the SRT file next to a video") {
  const auto directory = std::filesystem::temp_directory_path() / "fe_srt_sidecar_test";
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  const auto video = directory / "DJI_0004_D.MP4";
  { std::ofstream file{video, std::ios::binary}; file << "not really a video"; }

  // No SRT yet: nothing found, with a reason.
  auto lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::automatic);
  CHECK_FALSE(lookup.telemetry);
  CHECK_FALSE(lookup.warning.empty());
  CHECK_FALSE(fe::findSidecarSrt(video).has_value());

  const auto sidecar = directory / "DJI_0004_D.SRT";
  { std::ofstream file{sidecar, std::ios::binary}; file << mini_srt; }
  REQUIRE(fe::findSidecarSrt(video).has_value());
  CHECK(fe::findSidecarSrt(video)->filename() == "DJI_0004_D.SRT");

  lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::automatic);
  REQUIRE(lookup.telemetry);
  CHECK(lookup.telemetry->size() == 2U);
  CHECK(lookup.origin == sidecar);
  CHECK(lookup.warning.empty());

  lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::srt);
  REQUIRE(lookup.telemetry);

  // The video source ignores the SRT file.
  lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::video);
  CHECK_FALSE(lookup.telemetry);

  // An explicitly chosen file is used instead of the sidecar.
  const auto other = writeTempFile("fe_srt_other.srt",
      "1\n00:00:00,000 --> 00:00:00,033\n[iso: 800] [latitude: 1.5] [longitude: 2.5]\n");
  lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::srt, other);
  REQUIRE(lookup.telemetry);
  CHECK(lookup.origin == other);
  CHECK(*lookup.telemetry->samples().front().iso == Approx(800.0));

  lookup = fe::loadDroneTelemetry(video, fe::DroneMetadataSource::srt, directory / "missing.srt");
  CHECK_FALSE(lookup.telemetry);
  CHECK(lookup.warning.find("missing.srt") != std::string::npos);

  std::filesystem::remove(other);
  std::filesystem::remove_all(directory);
}

TEST_CASE("drone_metadata_source config option") {
  CHECK(fe::Config{}.output.drone_metadata_source == fe::DroneMetadataSource::automatic);
  const auto path = writeTempFile(
      "fe_metadata_source_test.yaml", "output:\n  drone_metadata_source: SRT\n");
  const auto config = fe::loadConfig(path);
  CHECK(config.output.drone_metadata_source == fe::DroneMetadataSource::srt);
  CHECK(fe::dumpConfigYaml(config).find("drone_metadata_source: srt") != std::string::npos);

  const auto bad = writeTempFile(
      "fe_metadata_source_bad.yaml", "output:\n  drone_metadata_source: gopro\n");
  CHECK_THROWS_AS(fe::loadConfig(bad), std::invalid_argument);
  std::filesystem::remove(path);
  std::filesystem::remove(bad);
}

namespace {

std::string asText(const std::vector<unsigned char>& bytes) {
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

}  // namespace

TEST_CASE("Values without an EXIF tag are embedded as DJI XMP") {
  const auto format = GENERATE(fe::ImageFormat::jpg, fe::ImageFormat::png, fe::ImageFormat::tiff);
  cv::Mat image{32, 32, CV_8UC3, cv::Scalar{10, 20, 30}};
  const auto telemetry = srtSample();
  const auto embedded = writeImage(format, image, &telemetry);
  REQUIRE_FALSE(readImage(format, embedded).bgr.empty());

  const auto text = asText(embedded);
  CHECK(text.find("rdf:about=\"DJI Meta Data\"") != std::string::npos);
  CHECK(text.find("xmlns:drone-dji=\"http://www.dji.com/drone-dji/1.0/\"") != std::string::npos);
  CHECK(text.find("drone-dji:AbsoluteAltitude=\"+72.439\"") != std::string::npos);
  CHECK(text.find("drone-dji:RelativeAltitude=\"+32.000\"") != std::string::npos);
  CHECK(text.find("drone-dji:WhiteBalanceCCT=\"4900\"") != std::string::npos);
  if (format == fe::ImageFormat::jpg) {
    CHECK(text.find(std::string{"http://ns.adobe.com/xap/1.0/\0", 29}) != std::string::npos);
  } else if (format == fe::ImageFormat::png) {
    CHECK(text.find(std::string{"iTXtXML:com.adobe.xmp\0", 22}) != std::string::npos);
  }
  // EXIF is still readable next to it.
  CHECK(readExif(format, Bytes{embedded.begin(), embedded.end()}).has_gps);
}

TEST_CASE("XMP holds only the values the telemetry has") {
  cv::Mat image{16, 16, CV_8UC3, cv::Scalar{1, 2, 3}};
  std::vector<unsigned char> encoded;
  REQUIRE(cv::imencode(".jpg", image, encoded));
  fe::FrameTelemetry camera_only;
  camera_only.iso = 200.0;
  CHECK(asText(fe::detail::embedExif(fe::ImageFormat::jpg, encoded, camera_only))
            .find("drone-dji") == std::string::npos);

  // Only the values present are written.
  const auto embedded = fe::detail::embedExif(fe::ImageFormat::jpg, encoded, sampleTelemetry());
  CHECK(asText(embedded).find("drone-dji:AbsoluteAltitude=\"-12.771\"") != std::string::npos);
  CHECK(asText(embedded).find("RelativeAltitude") == std::string::npos);
  CHECK(asText(embedded).find("WhiteBalanceCCT") == std::string::npos);
  // GPS time comes with an offset, which needs EXIF 2.31.
  CHECK(asText(embedded).find("0231") != std::string::npos);
}

TEST_CASE("The video track and the SRT file are merged") {
  auto track_sample = sampleTelemetry();
  track_sample.time_seconds = 0.004;
  track_sample.serial_number = "98JFN3Q5S016S6";
  fe::FrameTelemetry no_fix;
  no_fix.time_seconds = 0.026;
  fe::FrameTelemetry far_away = sampleTelemetry();
  far_away.time_seconds = 5.0;
  const fe::DroneTelemetry track{{track_sample, no_fix, far_away}};
  const fe::DroneTelemetry srt{fe::parseDjiSrt(mini_srt)};

  const auto merged = fe::mergeDroneTelemetry(track, srt);
  REQUIRE(merged.size() == 3U);
  const auto& first = merged.samples()[0];
  // The track's own values win.
  CHECK(*first.latitude == Approx(51.772664));
  CHECK(first.model == "FC9313");
  CHECK(first.serial_number == "98JFN3Q5S016S6");
  CHECK(first.gps_date_time == "2026:12:01 13:36:06.546");
  // Missing ones come from the nearest SRT cue.
  CHECK(*first.iso == Approx(100.0));
  CHECK(*first.exposure_time == Approx(1.0 / 400.0));
  CHECK(*first.relative_altitude == Approx(32.0));
  CHECK(*first.color_temperature == Approx(4900.0));
  // Without a fix in the track, the SRT position is used.
  const auto& second = merged.samples()[1];
  CHECK(*second.latitude == Approx(51.807110));
  CHECK(*second.absolute_altitude == Approx(72.539));
  // No SRT cue within half a second: nothing is added.
  CHECK_FALSE(merged.samples()[2].iso.has_value());
}

TEST_CASE("Serial number is written as BodySerialNumber") {
  auto telemetry = sampleTelemetry();
  telemetry.serial_number = "98JFN3Q5S016S6";
  cv::Mat image{16, 16, CV_8UC3, cv::Scalar{1, 2, 3}};
  std::vector<unsigned char> encoded;
  REQUIRE(cv::imencode(".png", image, encoded));
  const auto embedded = fe::detail::embedExif(fe::ImageFormat::png, encoded, telemetry);
  CHECK(readExif(fe::ImageFormat::png, Bytes{embedded.begin(), embedded.end()}).exif_text.at(0xA431)
        == "98JFN3Q5S016S6");
}

TEST_CASE("An incomplete video track does not repeat one position for every frame") {
  // One track sample against many SRT cues, as when only the first sample of
  // a track could be decoded.
  auto only_sample = sampleTelemetry();
  only_sample.serial_number = "98JFN3Q5S016S6";
  const fe::DroneTelemetry track{{only_sample}};
  std::string text;
  for (int index = 0; index < 4; ++index) {
    text += std::to_string(index + 1) + "\n00:00:0" + std::to_string(index) + ",000 --> 00:00:0"
        + std::to_string(index) + ",500\n[latitude: 51.80" + std::to_string(index)
        + "] [longitude: 5.83] [iso: 100]\n\n";
  }
  const fe::DroneTelemetry srt{fe::parseDjiSrt(text)};
  REQUIRE(srt.size() == 4U);

  const auto merged = fe::mergeDroneTelemetry(track, srt);
  REQUIRE(merged.size() == 4U);
  for (int index = 0; index < 4; ++index) {
    const auto* sample = merged.nearest(index);
    REQUIRE(sample != nullptr);
    CHECK(*sample->latitude == Approx(51.80 + index * 0.001));
    CHECK(sample->model == "FC9313");
    CHECK(sample->serial_number == "98JFN3Q5S016S6");
  }
}

TEST_CASE("Extraction embeds SRT telemetry in images and skips it for MP4") {
  struct Warnings final : fe::DiagnosticObserver {
    void onEvent(const fe::DiagnosticEvent& event) override {
      if (const auto* warning = std::get_if<fe::WarningEvent>(&event)) {
        messages.push_back(warning->message);
      }
    }
    std::vector<std::string> messages;
  };
  const auto format = GENERATE(
      fe::ImageFormat::jpg, fe::ImageFormat::png_hdr, fe::ImageFormat::tiff,
      fe::ImageFormat::tiff_hdr, fe::ImageFormat::mp4);
  CAPTURE(fe::toString(format));
  const fe::test::MaterializedFixture fixture{"arib-std-b67.mkv"};
  const auto directory = uniquePath("run");
  std::filesystem::create_directories(directory);
  const auto srt = directory / "flight.srt";
  std::ofstream{srt} << mini_srt;

  fe::Config config;
  config.output.image_format = format;
  config.output.embed_drone_metadata = true;
  config.output.drone_metadata_source = fe::DroneMetadataSource::srt;
  fe::ProcessOptions options;
  options.max_frames = 1;
  options.fixed_frame_interval = 2;
  fe::RunOutputOptions output_options;
  output_options.drone_metadata_srt = srt;
  Warnings observer;
  const auto run = fe::runExtraction(
      {fixture.path(), directory / "out", config, options, output_options}, &observer);
  INFO(run.error);
  REQUIRE(run.outputs_finalized);
  REQUIRE(run.output_paths);
  CHECK(fe::loadConfig(run.output_paths->config_path) == config);
  if (fe::isVideoFormat(format)) {
    CHECK(std::filesystem::exists(run.output_paths->keyframe_dir / "keyframes.mp4"));
    REQUIRE(observer.messages.size() == 1U);
    CHECK(observer.messages.front().find("MP4") != std::string::npos);
  } else {
    const auto path = run.output_paths->keyframe_dir
        / ("keyframe_0000_000000." + fe::toString(fe::withHdr(format, false)));
    const auto exif = readExif(format, readFile(path));
    REQUIRE(exif.has_gps);
    CHECK(degrees(exif.gps_rationals.at(0x0002)) == Approx(51.807104).margin(1e-6));
    CHECK(observer.messages.empty());
  }
  std::filesystem::remove_all(directory);
}
