#include "frame_extractor/detail/exif_writer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace frame_extractor::detail {
namespace {

using Bytes = std::vector<unsigned char>;

enum ExifType : std::uint16_t {
  byte_type = 1,
  ascii = 2,
  short_type = 3,
  long_type = 4,
  rational = 5,
  undefined = 7,
  signed_rational = 10,
};

struct Order {
  bool little_endian{true};

  void put16(Bytes& out, std::uint32_t value) const {
    const auto low = static_cast<unsigned char>(value & 0xFFU);
    const auto high = static_cast<unsigned char>((value >> 8U) & 0xFFU);
    out.push_back(little_endian ? low : high);
    out.push_back(little_endian ? high : low);
  }
  void put32(Bytes& out, std::uint32_t value) const {
    for (int index = 0; index < 4; ++index) {
      const int shift = little_endian ? index * 8 : (3 - index) * 8;
      out.push_back(static_cast<unsigned char>((value >> shift) & 0xFFU));
    }
  }
  [[nodiscard]] std::uint32_t get16(const unsigned char* data) const {
    return little_endian ? (data[0] | (data[1] << 8U)) : ((data[0] << 8U) | data[1]);
  }
  [[nodiscard]] std::uint32_t get32(const unsigned char* data) const {
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
      value = little_endian ? (value | (static_cast<std::uint32_t>(data[index]) << (8 * index)))
                            : ((value << 8U) | data[index]);
    }
    return value;
  }
};

// One IFD entry. Entries copied from an existing file keep their raw 12 bytes,
// so any value offsets they hold stay valid.
struct Entry {
  std::uint16_t tag{};
  std::uint16_t type{};
  std::uint32_t count{};
  Bytes data{};
  std::optional<std::array<unsigned char, 12>> raw{};
};

Entry textEntry(std::uint16_t tag, std::string_view text) {
  Entry entry{tag, ascii, static_cast<std::uint32_t>(text.size() + 1U), {}, {}};
  entry.data.assign(text.begin(), text.end());
  entry.data.push_back(0);
  return entry;
}

Entry byteEntry(std::uint16_t tag, std::initializer_list<unsigned char> values, std::uint16_t type = byte_type) {
  return Entry{tag, type, static_cast<std::uint32_t>(values.size()), Bytes{values}, {}};
}

Entry rationalEntry(
    const Order& order,
    std::uint16_t tag,
    std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> values) {
  Entry entry{tag, rational, static_cast<std::uint32_t>(values.size()), {}, {}};
  for (const auto& [numerator, denominator] : values) {
    order.put32(entry.data, numerator);
    order.put32(entry.data, denominator);
  }
  return entry;
}

Entry shortEntry(const Order& order, std::uint16_t tag, std::uint32_t value) {
  Entry entry{tag, short_type, 1U, {}, {}};
  order.put16(entry.data, std::min<std::uint32_t>(value, 0xFFFFU));
  return entry;
}

Entry signedRationalEntry(const Order& order, std::uint16_t tag, std::int32_t numerator, std::int32_t denominator) {
  Entry entry{tag, signed_rational, 1U, {}, {}};
  order.put32(entry.data, static_cast<std::uint32_t>(numerator));
  order.put32(entry.data, static_cast<std::uint32_t>(denominator));
  return entry;
}

Entry longEntry(const Order& order, std::uint16_t tag, std::uint32_t value) {
  Entry entry{tag, long_type, 1U, {}, {}};
  order.put32(entry.data, value);
  return entry;
}

std::size_t serializedSize(const std::vector<Entry>& entries) {
  std::size_t size = 2U + 12U * entries.size() + 4U;
  for (const auto& entry : entries) {
    if (!entry.raw && entry.data.size() > 4U) {
      size += entry.data.size() + (entry.data.size() & 1U);
    }
  }
  return size;
}

// Serializes an IFD that will live at absolute offset `start`.
Bytes serializeIfd(
    const Order& order,
    std::vector<Entry> entries,
    std::uint32_t start,
    std::uint32_t next_ifd) {
  std::ranges::stable_sort(entries, {}, &Entry::tag);
  Bytes table;
  Bytes overflow;
  order.put16(table, static_cast<std::uint32_t>(entries.size()));
  const auto overflow_start = static_cast<std::uint32_t>(start + 2U + 12U * entries.size() + 4U);
  for (const auto& entry : entries) {
    if (entry.raw) {
      table.insert(table.end(), entry.raw->begin(), entry.raw->end());
      continue;
    }
    order.put16(table, entry.tag);
    order.put16(table, entry.type);
    order.put32(table, entry.count);
    if (entry.data.size() <= 4U) {
      table.insert(table.end(), entry.data.begin(), entry.data.end());
      table.insert(table.end(), 4U - entry.data.size(), 0);
    } else {
      order.put32(table, static_cast<std::uint32_t>(overflow_start + overflow.size()));
      overflow.insert(overflow.end(), entry.data.begin(), entry.data.end());
      if ((entry.data.size() & 1U) != 0U) {
        overflow.push_back(0);
      }
    }
  }
  order.put32(table, next_ifd);
  table.insert(table.end(), overflow.begin(), overflow.end());
  return table;
}

struct DateTime {
  std::string date;      // YYYY:MM:DD
  std::string clock;     // HH:MM:SS
  std::string fraction;  // digits after the decimal point, may be empty
  unsigned hour{};
  unsigned minute{};
  double second{};
};

std::optional<DateTime> parseDateTime(const std::optional<std::string>& text) {
  if (!text || text->size() < 19U) {
    return std::nullopt;
  }
  DateTime result;
  result.date = text->substr(0, 10);
  result.clock = text->substr(11, 8);
  if (text->size() > 20U && (*text)[19] == '.') {
    result.fraction = text->substr(20);
  }
  try {
    result.hour = static_cast<unsigned>(std::stoul(result.clock.substr(0, 2)));
    result.minute = static_cast<unsigned>(std::stoul(result.clock.substr(3, 2)));
    result.second = std::stod(result.clock.substr(6, 2) + (result.fraction.empty() ? "" : "." + result.fraction));
  } catch (...) {
    return std::nullopt;
  }
  return result;
}

std::pair<std::uint32_t, std::uint32_t> scaled(double value, std::uint32_t denominator) {
  return {static_cast<std::uint32_t>(std::llround(value * denominator)), denominator};
}

Entry coordinateEntry(const Order& order, std::uint16_t tag, double degrees) {
  degrees = std::abs(degrees);
  const double whole = std::floor(degrees);
  const double minutes_total = (degrees - whole) * 60.0;
  const double minutes = std::floor(minutes_total);
  const double seconds = (minutes_total - minutes) * 60.0;
  return rationalEntry(
      order,
      tag,
      {{static_cast<std::uint32_t>(whole), 1U},
       {static_cast<std::uint32_t>(minutes), 1U},
       scaled(seconds, 1000000U)});
}

struct Blocks {
  std::vector<Entry> ifd0;
  std::vector<Entry> exif;
  std::vector<Entry> gps;
};

// 1/400 s is written as 1/400 rather than as a decimal fraction.
std::pair<std::uint32_t, std::uint32_t> exposureRational(double seconds) {
  if (seconds < 1.0) {
    const double reciprocal = 1.0 / seconds;
    if (reciprocal <= 1.0e9 && std::abs(reciprocal - std::round(reciprocal)) < 0.01) {
      return {1U, static_cast<std::uint32_t>(std::llround(reciprocal))};
    }
    return scaled(seconds, 1000000U);
  }
  return scaled(std::min(seconds, 4000.0), 1000U);
}

void addCaptureTime(Blocks& blocks, const Order& order, const FrameTelemetry& telemetry) {
  if (const auto moment = parseDateTime(telemetry.gps_date_time)) {
    if (telemetry.hasPosition()) {
      blocks.gps.push_back(rationalEntry(
          order, 0x0007, {{moment->hour, 1U}, {moment->minute, 1U}, scaled(moment->second, 1000U)}));
      blocks.gps.push_back(textEntry(0x001D, moment->date));
    }
    // The drone reports GPS time, which is UTC.
    const std::string stamp = moment->date + ' ' + moment->clock;
    blocks.ifd0.push_back(textEntry(0x0132, stamp));
    blocks.exif.push_back(textEntry(0x9003, stamp));
    blocks.exif.push_back(textEntry(0x9004, stamp));
    blocks.exif.push_back(textEntry(0x9011, "+00:00"));
    if (!moment->fraction.empty()) {
      blocks.exif.push_back(textEntry(0x9291, moment->fraction));
    }
  } else if (const auto local = parseDateTime(telemetry.local_date_time)) {
    // The camera clock's time zone is unknown, so no offset or GPS time is
    // written, as for a photo taken by the same camera.
    const std::string stamp = local->date + ' ' + local->clock;
    blocks.ifd0.push_back(textEntry(0x0132, stamp));
    blocks.exif.push_back(textEntry(0x9003, stamp));
    blocks.exif.push_back(textEntry(0x9004, stamp));
    if (!local->fraction.empty()) {
      blocks.exif.push_back(textEntry(0x9291, local->fraction));
    }
  }
}

void addCameraSettings(Blocks& blocks, const Order& order, const FrameTelemetry& telemetry) {
  auto& exif = blocks.exif;
  if (telemetry.exposure_time && *telemetry.exposure_time > 0.0) {
    exif.push_back(rationalEntry(order, 0x829A, {exposureRational(*telemetry.exposure_time)}));
    // ShutterSpeedValue, in APEX units.
    const double apex = std::clamp(-std::log2(*telemetry.exposure_time), -2000.0, 2000.0);
    exif.push_back(signedRationalEntry(
        order, 0x9201, static_cast<std::int32_t>(std::lround(apex * 1000.0)), 1000));
  }
  if (telemetry.f_number && *telemetry.f_number >= 1.0 && *telemetry.f_number < 1000.0) {
    exif.push_back(rationalEntry(order, 0x829D, {scaled(*telemetry.f_number, 100U)}));
    // ApertureValue, in APEX units.
    exif.push_back(rationalEntry(order, 0x9202, {scaled(2.0 * std::log2(*telemetry.f_number), 1000U)}));
  }
  if (telemetry.iso && *telemetry.iso > 0.0) {
    exif.push_back(shortEntry(order, 0x8827, static_cast<std::uint32_t>(std::llround(std::min(*telemetry.iso, 65535.0)))));
  }
  if (telemetry.exposure_bias && std::abs(*telemetry.exposure_bias) < 100.0) {
    exif.push_back(signedRationalEntry(
        order, 0x9204, static_cast<std::int32_t>(std::lround(*telemetry.exposure_bias * 100.0)), 100));
  }
  if (telemetry.focal_length_35mm && *telemetry.focal_length_35mm >= 1.0) {
    exif.push_back(shortEntry(order, 0xA405, static_cast<std::uint32_t>(std::llround(std::min(*telemetry.focal_length_35mm, 65535.0)))));
  }
}

Blocks buildEntries(const Order& order, const FrameTelemetry& telemetry) {
  Blocks blocks;
  if (telemetry.make) {
    blocks.ifd0.push_back(textEntry(0x010F, *telemetry.make));
  }
  if (telemetry.model) {
    blocks.ifd0.push_back(textEntry(0x0110, *telemetry.model));
  }

  if (telemetry.hasPosition()) {
    auto& gps = blocks.gps;
    gps.push_back(byteEntry(0x0000, {2, 3, 0, 0}));
    gps.push_back(textEntry(0x0001, *telemetry.latitude >= 0.0 ? "N" : "S"));
    gps.push_back(coordinateEntry(order, 0x0002, *telemetry.latitude));
    gps.push_back(textEntry(0x0003, *telemetry.longitude >= 0.0 ? "E" : "W"));
    gps.push_back(coordinateEntry(order, 0x0004, *telemetry.longitude));
    if (telemetry.absolute_altitude) {
      gps.push_back(byteEntry(0x0005, {static_cast<unsigned char>(*telemetry.absolute_altitude < 0.0 ? 1 : 0)}));
      gps.push_back(rationalEntry(order, 0x0006, {scaled(std::abs(*telemetry.absolute_altitude), 1000U)}));
    }
    gps.push_back(textEntry(0x0009, "A"));  // measurement active
    gps.push_back(textEntry(0x0012, "WGS-84"));
  }

  addCaptureTime(blocks, order, telemetry);
  addCameraSettings(blocks, order, telemetry);
  if (telemetry.serial_number) {
    blocks.exif.push_back(textEntry(0xA431, *telemetry.serial_number));
  }
  if (!blocks.exif.empty()) {
    // DJI photos say 0230; the OffsetTime tags written with GPS time need 0231.
    const bool has_offset = std::ranges::any_of(
        blocks.exif, [](const Entry& entry) { return entry.tag == 0x9011; });
    blocks.exif.push_back(has_offset ? byteEntry(0x9000, {'0', '2', '3', '1'}, undefined)
                                     : byteEntry(0x9000, {'0', '2', '3', '0'}, undefined));
  }
  return blocks;
}

std::string signedFixed(double value, int decimals) {
  std::ostringstream stream;
  stream.imbue(std::locale::classic());
  stream << std::showpos << std::fixed << std::setprecision(decimals) << value;
  return stream.str();
}

// DJI photos keep values that EXIF has no tag for in XMP, in DJI's own
// "drone-dji" namespace. The same names are used here, and only values the
// telemetry carries are written. Empty when there are none.
std::string xmpPacket(const FrameTelemetry& telemetry) {
  std::vector<std::pair<std::string, std::string>> values;
  if (telemetry.hasPosition() && telemetry.absolute_altitude) {
    values.emplace_back("AbsoluteAltitude", signedFixed(*telemetry.absolute_altitude, 3));
  }
  if (telemetry.hasPosition() && telemetry.relative_altitude) {
    values.emplace_back("RelativeAltitude", signedFixed(*telemetry.relative_altitude, 3));
  }
  if (telemetry.color_temperature && *telemetry.color_temperature > 0.0
      && *telemetry.color_temperature < 100000.0) {
    values.emplace_back(
        "WhiteBalanceCCT", std::to_string(std::lround(*telemetry.color_temperature)));
  }
  if (values.empty()) {
    return {};
  }
  std::string packet =
      "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
      "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
      " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
      "  <rdf:Description rdf:about=\"DJI Meta Data\"\n"
      "    xmlns:drone-dji=\"http://www.dji.com/drone-dji/1.0/\"";
  for (const auto& [name, value] : values) {
    packet += "\n    drone-dji:" + name + "=\"" + value + "\"";
  }
  packet +=
      "/>\n"
      " </rdf:RDF>\n"
      "</x:xmpmeta>\n"
      "<?xpacket end=\"w\"?>";
  return packet;
}

// IFD0 (plus its sub-IFDs) laid out from `start`. `existing` holds entries kept
// from a file that already has an IFD0.
Bytes buildBlocks(
    const Order& order,
    const FrameTelemetry& telemetry,
    std::vector<Entry> existing,
    std::uint32_t start,
    std::uint32_t next_ifd,
    bool include_xmp = false) {
  auto blocks = buildEntries(order, telemetry);
  if (include_xmp) {
    if (const auto xmp = xmpPacket(telemetry); !xmp.empty()) {
      Entry entry{0x02BC, byte_type, static_cast<std::uint32_t>(xmp.size()), {}, {}};
      entry.data.assign(xmp.begin(), xmp.end());
      blocks.ifd0.push_back(std::move(entry));
    }
  }
  auto& ifd0 = existing;
  const auto present = [&](std::uint16_t tag) {
    return std::ranges::any_of(ifd0, [tag](const Entry& entry) { return entry.tag == tag; });
  };
  for (auto& entry : blocks.ifd0) {
    if (!present(entry.tag)) {
      ifd0.push_back(std::move(entry));
    }
  }
  const bool has_exif = !blocks.exif.empty();
  if (has_exif) {
    ifd0.push_back(longEntry(order, 0x8769, 0U));
  }
  const bool has_gps = !blocks.gps.empty();
  if (has_gps) {
    ifd0.push_back(longEntry(order, 0x8825, 0U));
  }

  const auto exif_start = static_cast<std::uint32_t>(start + serializedSize(ifd0));
  const auto gps_start = static_cast<std::uint32_t>(
      exif_start + (has_exif ? serializedSize(blocks.exif) : 0U));
  for (auto& entry : ifd0) {
    if (!entry.raw && entry.tag == 0x8769) {
      entry = longEntry(order, 0x8769, exif_start);
    } else if (!entry.raw && entry.tag == 0x8825) {
      entry = longEntry(order, 0x8825, gps_start);
    }
  }
  Bytes out = serializeIfd(order, std::move(ifd0), start, next_ifd);
  if (has_exif) {
    const auto exif = serializeIfd(order, std::move(blocks.exif), exif_start, 0U);
    out.insert(out.end(), exif.begin(), exif.end());
  }
  if (has_gps) {
    const auto gps = serializeIfd(order, std::move(blocks.gps), gps_start, 0U);
    out.insert(out.end(), gps.begin(), gps.end());
  }
  return out;
}

// A complete TIFF structure for JPEG and PNG, which store EXIF as an embedded
// TIFF stream.
Bytes standaloneExif(const FrameTelemetry& telemetry) {
  const Order order{true};
  Bytes blob{'I', 'I', 42, 0, 8, 0, 0, 0};
  const auto blocks = buildBlocks(order, telemetry, {}, 8U, 0U);
  blob.insert(blob.end(), blocks.begin(), blocks.end());
  return blob;
}

std::vector<unsigned char> embedJpeg(Bytes encoded, const FrameTelemetry& telemetry) {
  if (encoded.size() < 4U || encoded[0] != 0xFF || encoded[1] != 0xD8) {
    return encoded;
  }
  std::size_t position = 2U;
  // Keep a leading JFIF segment first, as most readers expect.
  if (encoded[position] == 0xFF && encoded[position + 1U] == 0xE0 && encoded.size() >= position + 4U) {
    const std::size_t length = (static_cast<std::size_t>(encoded[position + 2U]) << 8U) | encoded[position + 3U];
    if (position + 2U + length <= encoded.size()) {
      position += 2U + length;
    }
  }
  Bytes payload{'E', 'x', 'i', 'f', 0, 0};
  const auto tiff = standaloneExif(telemetry);
  payload.insert(payload.end(), tiff.begin(), tiff.end());
  if (payload.size() + 2U > 0xFFFFU) {
    return encoded;
  }
  const auto app1 = [](const Bytes& body) {
    const auto length = static_cast<std::uint32_t>(body.size() + 2U);
    Bytes segment{0xFF, 0xE1, static_cast<unsigned char>(length >> 8U), static_cast<unsigned char>(length & 0xFFU)};
    segment.insert(segment.end(), body.begin(), body.end());
    return segment;
  };
  Bytes segment = app1(payload);
  if (const auto xmp = xmpPacket(telemetry); !xmp.empty()) {
    constexpr std::string_view xmp_header{"http://ns.adobe.com/xap/1.0/\0", 29};
    Bytes body{xmp_header.begin(), xmp_header.end()};
    body.insert(body.end(), xmp.begin(), xmp.end());
    if (body.size() + 2U <= 0xFFFFU) {
      const auto xmp_segment = app1(body);
      segment.insert(segment.end(), xmp_segment.begin(), xmp_segment.end());
    }
  }
  encoded.insert(encoded.begin() + static_cast<std::ptrdiff_t>(position), segment.begin(), segment.end());
  return encoded;
}

std::uint32_t crc32(const unsigned char* data, std::size_t size) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> values{};
    for (std::uint32_t index = 0; index < 256U; ++index) {
      std::uint32_t value = index;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1U) != 0U ? 0xEDB88320U ^ (value >> 1U) : value >> 1U;
      }
      values[index] = value;
    }
    return values;
  }();
  std::uint32_t crc = 0xFFFFFFFFU;
  for (std::size_t index = 0; index < size; ++index) {
    crc = table[(crc ^ data[index]) & 0xFFU] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

std::vector<unsigned char> embedPng(Bytes encoded, const FrameTelemetry& telemetry) {
  constexpr std::array<unsigned char, 8> signature{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  // Signature, then IHDR: length(4) type(4) data(13) crc(4).
  constexpr std::size_t after_header = 8U + 25U;
  if (encoded.size() < after_header || !std::equal(signature.begin(), signature.end(), encoded.begin())
      || std::memcmp(encoded.data() + 12U, "IHDR", 4U) != 0) {
    return encoded;
  }
  const auto tiff = standaloneExif(telemetry);
  const Order big{false};
  Bytes chunk;
  big.put32(chunk, static_cast<std::uint32_t>(tiff.size()));
  const std::array<unsigned char, 4> type{'e', 'X', 'I', 'f'};
  chunk.insert(chunk.end(), type.begin(), type.end());
  chunk.insert(chunk.end(), tiff.begin(), tiff.end());
  big.put32(chunk, crc32(chunk.data() + 4U, chunk.size() - 4U));
  if (const auto xmp = xmpPacket(telemetry); !xmp.empty()) {
    // Uncompressed iTXt with the standard XMP keyword and empty language and
    // translated keyword.
    constexpr std::string_view keyword{"XML:com.adobe.xmp\0\0\0\0\0", 22};
    Bytes body{'i', 'T', 'X', 't'};
    body.insert(body.end(), keyword.begin(), keyword.end());
    body.insert(body.end(), xmp.begin(), xmp.end());
    big.put32(chunk, static_cast<std::uint32_t>(body.size() - 4U));
    chunk.insert(chunk.end(), body.begin(), body.end());
    big.put32(chunk, crc32(body.data(), body.size()));
  }
  encoded.insert(encoded.begin() + static_cast<std::ptrdiff_t>(after_header), chunk.begin(), chunk.end());
  return encoded;
}

std::vector<unsigned char> embedTiff(Bytes encoded, const FrameTelemetry& telemetry) {
  if (encoded.size() < 8U) {
    return encoded;
  }
  Order order;
  if (encoded[0] == 'I' && encoded[1] == 'I') {
    order.little_endian = true;
  } else if (encoded[0] == 'M' && encoded[1] == 'M') {
    order.little_endian = false;
  } else {
    return encoded;
  }
  if (order.get16(&encoded[2]) != 42U) {  // classic TIFF only
    return encoded;
  }
  const std::size_t ifd0 = order.get32(&encoded[4]);
  if (ifd0 < 8U || ifd0 + 2U > encoded.size()) {
    return encoded;
  }
  const std::size_t count = order.get16(&encoded[ifd0]);
  const std::size_t table_end = ifd0 + 2U + 12U * count + 4U;
  if (table_end > encoded.size() || encoded.size() > 0xFFFFFFF0U) {
    return encoded;
  }
  std::vector<Entry> existing;
  for (std::size_t index = 0; index < count; ++index) {
    const unsigned char* raw = &encoded[ifd0 + 2U + 12U * index];
    Entry entry;
    entry.tag = static_cast<std::uint16_t>(order.get16(raw));
    entry.type = static_cast<std::uint16_t>(order.get16(raw + 2));
    entry.count = order.get32(raw + 4);
    std::array<unsigned char, 12> copy{};
    std::copy_n(raw, 12, copy.begin());
    entry.raw = copy;
    if (entry.tag == 0x8769 || entry.tag == 0x8825) {
      return encoded;  // already carries EXIF; leave it alone
    }
    existing.push_back(std::move(entry));
  }
  const std::uint32_t next_ifd = order.get32(&encoded[table_end - 4U]);

  // Append a new IFD0 with the extra entries and re-point the header at it.
  // The old one stays as unreferenced bytes; all strip offsets remain valid.
  if ((encoded.size() & 1U) != 0U) {
    encoded.push_back(0);
  }
  const auto start = static_cast<std::uint32_t>(encoded.size());
  // TIFF keeps XMP in IFD0 (XMLPacket); JPEG and PNG have their own places.
  const auto blocks = buildBlocks(order, telemetry, std::move(existing), start, next_ifd, true);
  encoded.insert(encoded.end(), blocks.begin(), blocks.end());
  Bytes pointer;
  order.put32(pointer, start);
  std::copy(pointer.begin(), pointer.end(), encoded.begin() + 4);
  return encoded;
}

}  // namespace

std::vector<unsigned char> embedExif(
    ImageFormat format,
    std::vector<unsigned char> encoded,
    const FrameTelemetry& telemetry) {
  if (!telemetry.hasEmbeddableData()) {
    return encoded;
  }
  switch (format) {
    case ImageFormat::jpg:
      return embedJpeg(std::move(encoded), telemetry);
    case ImageFormat::png:
    case ImageFormat::png_hdr:
      return embedPng(std::move(encoded), telemetry);
    case ImageFormat::tiff:
    case ImageFormat::tiff_hdr:
      return embedTiff(std::move(encoded), telemetry);
    case ImageFormat::mp4:
    case ImageFormat::mp4_hdr:
      break;
  }
  return encoded;
}

}  // namespace frame_extractor::detail
