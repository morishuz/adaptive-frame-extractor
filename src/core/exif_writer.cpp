#include "exif_writer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace frame_extractor::detail {
namespace {

std::array<double, 3> degreesMinutesSeconds(double degrees) {
  // Round before splitting so values near a minute boundary never produce 60 seconds.
  const auto micros = std::llround(std::abs(degrees) * 3600e6);
  return {static_cast<double>(micros / 3600000000LL),
          static_cast<double>(micros / 60000000 % 60),
          static_cast<double>(micros % 60000000) / 1e6};
}

// OpenCV accepts EXIF as a TIFF stream without pixel data. Keep it in memory
// and let libtiff lay out the same directories we use in actual TIFF images.
struct ExifBuffer {
  std::array<unsigned char, 4096> data{};
  toff_t pos{}, size{};

  static tmsize_t read(thandle_t handle, void* out, tmsize_t n) {
    auto& b = *static_cast<ExifBuffer*>(handle);
    if (b.pos >= b.size || n < 0) return 0;
    const auto count = std::min(static_cast<toff_t>(n), b.size - b.pos);
    std::memcpy(out, b.data.data() + b.pos, count);
    b.pos += count;
    return static_cast<tmsize_t>(count);
  }

  static tmsize_t write(thandle_t handle, void* in, tmsize_t n) {
    auto& b = *static_cast<ExifBuffer*>(handle);
    if (n < 0 || static_cast<toff_t>(n) > b.data.size() - b.pos) return -1;
    std::memcpy(b.data.data() + b.pos, in, static_cast<std::size_t>(n));
    b.pos += static_cast<toff_t>(n);
    b.size = std::max(b.size, b.pos);
    return n;
  }

  static toff_t seek(thandle_t handle, toff_t offset, int whence) {
    auto& b = *static_cast<ExifBuffer*>(handle);
    const auto base = whence == SEEK_END ? b.size : whence == SEEK_CUR ? b.pos : 0;
    if (offset > b.data.size() - base) return static_cast<toff_t>(-1);
    b.pos = base + offset;
    return b.pos;
  }
};

}  // namespace

void writeExif(TIFF* tiff, const FrameMetadata& metadata) {
  const auto set = [&](ttag_t tag, auto... args) {
    if (!TIFFSetField(tiff, tag, args...)) throw std::runtime_error("Cannot set EXIF field");
  };
  const auto finish = [&] {
    std::uint64_t offset{};
    if (!TIFFWriteCustomDirectory(tiff, &offset)) throw std::runtime_error("Cannot write EXIF");
    TIFFCreateDirectory(tiff);
    return offset;
  };
  std::uint64_t gps_offset{}, time_offset{};
  if (metadata.gps) {
    const auto& fix = *metadata.gps;
    const auto lat = degreesMinutesSeconds(fix.latitude);
    const auto lon = degreesMinutesSeconds(fix.longitude);
    const unsigned char version[]{2, 3, 0, 0};
    TIFFCreateGPSDirectory(tiff);
    set(GPSTAG_VERSIONID, version);
    set(GPSTAG_LATITUDEREF, fix.latitude < 0 ? "S" : "N");
    set(GPSTAG_LATITUDE, lat.data());
    set(GPSTAG_LONGITUDEREF, fix.longitude < 0 ? "W" : "E");
    set(GPSTAG_LONGITUDE, lon.data());
    if (fix.altitude_m) {
      set(GPSTAG_ALTITUDEREF, *fix.altitude_m < 0 ? 1 : 0);
      set(GPSTAG_ALTITUDE, std::abs(*fix.altitude_m));
    }
    gps_offset = finish();
  }
  if (metadata.captured) {
    using namespace std::chrono;
    const auto& capture = *metadata.captured;
    const auto day = floor<days>(capture.time);
    const year_month_day date{day};
    const hh_mm_ss clock{capture.time - day};
    char stamp[20], fraction[4];
    std::snprintf(stamp, sizeof stamp, "%04d:%02u:%02u %02d:%02d:%02d",
                  int(date.year()), unsigned(date.month()), unsigned(date.day()),
                  int(clock.hours().count()), int(clock.minutes().count()), int(clock.seconds().count()));
    std::snprintf(fraction, sizeof fraction, "%03d", int(clock.subseconds().count()));
    TIFFCreateEXIFDirectory(tiff);
    set(EXIFTAG_EXIFVERSION, "0231");
    set(EXIFTAG_DATETIMEORIGINAL, stamp);
    set(EXIFTAG_SUBSECTIMEORIGINAL, fraction);
    if (capture.utc) set(EXIFTAG_OFFSETTIMEORIGINAL, "+00:00");
    time_offset = finish();
  }
  if (gps_offset) set(TIFFTAG_GPSIFD, gps_offset);
  if (time_offset) set(TIFFTAG_EXIFIFD, time_offset);
  if (!metadata.model.empty()) set(TIFFTAG_MODEL, metadata.model.c_str());
}

std::vector<unsigned char> encodeExif(const FrameMetadata& metadata) {
  ExifBuffer buffer;
  std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff{
      TIFFClientOpen("EXIF", "wl", &buffer, ExifBuffer::read, ExifBuffer::write, ExifBuffer::seek,
                     [](thandle_t) { return 0; },
                     [](thandle_t h) { return static_cast<ExifBuffer*>(h)->size; }, nullptr, nullptr),
      TIFFClose};
  if (!tiff) throw std::runtime_error("Cannot create EXIF block");
  writeExif(tiff.get(), metadata);
  if (!TIFFWriteDirectory(tiff.get())) throw std::runtime_error("Cannot encode EXIF block");
  return {buffer.data.data(), buffer.data.data() + buffer.size};
}

}  // namespace frame_extractor::detail
