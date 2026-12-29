#include "frame_extractor/telemetry.hpp"

extern "C" {
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
}

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace frame_extractor {
namespace {

using Bytes = std::span<const std::uint8_t>;

// --- Minimal protobuf reader -------------------------------------------------

struct Field {
  std::uint32_t number{};
  int wire_type{};
  std::uint64_t varint{};  // wire type 0, and the raw bits of types 1 and 5
  Bytes bytes{};           // wire type 2
};

bool readVarint(Bytes& rest, std::uint64_t& value) {
  value = 0;
  for (int shift = 0; shift < 64 && !rest.empty(); shift += 7) {
    const std::uint8_t byte = rest.front();
    rest = rest.subspan(1);
    value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
    if ((byte & 0x80U) == 0U) {
      return true;
    }
  }
  return false;
}

// Reads the next field. Returns false at the end of the message or on malformed
// data, so a corrupt sample yields fewer values instead of an exception.
bool nextField(Bytes& rest, Field& field) {
  std::uint64_t key{};
  if (rest.empty() || !readVarint(rest, key)) {
    return false;
  }
  field = Field{};
  field.number = static_cast<std::uint32_t>(key >> 3U);
  field.wire_type = static_cast<int>(key & 0x7U);
  switch (field.wire_type) {
    case 0:
      return readVarint(rest, field.varint);
    case 1:
    case 5: {
      const std::size_t size = field.wire_type == 1 ? 8U : 4U;
      if (rest.size() < size) {
        return false;
      }
      std::memcpy(&field.varint, rest.data(), size);  // little-endian hosts only
      rest = rest.subspan(size);
      return true;
    }
    case 2: {
      std::uint64_t length{};
      if (!readVarint(rest, length) || length > rest.size()) {
        return false;
      }
      field.bytes = rest.first(static_cast<std::size_t>(length));
      rest = rest.subspan(static_cast<std::size_t>(length));
      return true;
    }
    default:
      return false;
  }
}

// First occurrence of a field inside a message.
std::optional<Field> child(Bytes message, std::uint32_t number) {
  Field field;
  while (nextField(message, field)) {
    if (field.number == number) {
      return field;
    }
  }
  return std::nullopt;
}

std::optional<Field> find(Bytes message, std::initializer_list<std::uint32_t> path) {
  std::optional<Field> current;
  for (const auto number : path) {
    current = child(message, number);
    if (!current) {
      return std::nullopt;
    }
    message = current->bytes;
  }
  return current;
}

double asDouble(const Field& field) {
  double value{};
  std::memcpy(&value, &field.varint, sizeof value);
  return value;
}

std::string asString(const Field& field) {
  return {reinterpret_cast<const char*>(field.bytes.data()), field.bytes.size()};
}

bool isPrintable(std::string_view text) {
  return std::ranges::all_of(text, [](char character) {
    return character >= 0x20 && character <= 0x7E;
  });
}

// --- Sample interpretation -----------------------------------------------------

// Where each DJI protocol keeps its GPS message (fields: 1 units, 2 latitude,
// 3 longitude); the altitude, in millimetres, is field 2 of the same parent.
// The layouts match those documented by ExifTool.
struct GpsLayout {
  std::array<std::uint32_t, 4> path;
};
constexpr std::array<GpsLayout, 3> gps_layouts{{
    {{3, 3, 4, 1}},  // Mini 4/5, Air 3, Mavic 3/4, Matrice 4
    {{3, 4, 4, 1}},  // Avata 2, Neo
    {{3, 4, 2, 1}},  // Osmo Action 4+, Osmo 360
}};

// These protocols store degrees whatever their units field says.
bool alwaysDegrees(std::string_view protocol) {
  return protocol.starts_with("dvtm_Mini5Pro") || protocol.starts_with("dvtm_Mavic4")
      || protocol.starts_with("dvtm_NEO2") || protocol.starts_with("dvtm_Lito_X1");
}

// Finds a "dvtm_*.proto" name within the first levels of the message.
std::string findProtocol(Bytes message, int depth = 0) {
  Field field;
  while (nextField(message, field)) {
    if (field.wire_type != 2) {
      continue;
    }
    const auto text = asString(field);
    if (text.ends_with(".proto") && isPrintable(text)) {
      return text.substr(0, text.size() - 6);
    }
    if (depth < 2) {
      if (auto nested = findProtocol(field.bytes, depth + 1); !nested.empty()) {
        return nested;
      }
    }
  }
  return {};
}

// "2026-12-01 13:36:06.546" and similar -> "2026:12:01 13:36:06.546".
std::optional<std::string> normalizeDateTime(std::string_view text) {
  if (text.size() < 19U) {
    return std::nullopt;
  }
  std::string result{text.substr(0, 19)};
  const auto digit = [&](std::size_t index) {
    return std::isdigit(static_cast<unsigned char>(result[index])) != 0;
  };
  for (const std::size_t index : {0U, 1U, 2U, 3U, 5U, 6U, 8U, 9U, 11U, 12U, 14U, 15U, 17U, 18U}) {
    if (!digit(index)) {
      return std::nullopt;
    }
  }
  if ((result[4] != '-' && result[4] != ':') || (result[7] != '-' && result[7] != ':')
      || (result[10] != ' ' && result[10] != 'T') || result[13] != ':' || result[16] != ':') {
    return std::nullopt;
  }
  result[4] = result[7] = ':';
  result[10] = ' ';
  auto fraction = text.substr(19);
  if (fraction.starts_with('.')) {
    std::size_t end = 1U;
    while (end < fraction.size() && std::isdigit(static_cast<unsigned char>(fraction[end])) != 0) {
      ++end;
    }
    if (end > 1U) {
      result += fraction.substr(0, end);
    }
  }
  return result;
}

// Timestamps sit at different depths for different drones, so look for any
// string shaped like one rather than relying on a per-model path.
std::optional<std::string> findDateTime(Bytes message, int depth = 0) {
  Field field;
  while (nextField(message, field)) {
    if (field.wire_type != 2 || field.bytes.empty()) {
      continue;
    }
    const auto text = asString(field);
    if (isPrintable(text)) {
      if (auto parsed = normalizeDateTime(text)) {
        return parsed;
      }
    } else if (depth < 5) {
      if (auto nested = findDateTime(field.bytes, depth + 1)) {
        return nested;
      }
    }
  }
  return std::nullopt;
}

bool validPosition(double latitude, double longitude) {
  return std::isfinite(latitude) && std::isfinite(longitude) && std::abs(latitude) <= 90.0
      && std::abs(longitude) <= 180.0 && (latitude != 0.0 || longitude != 0.0);
}

}  // namespace

std::optional<FrameTelemetry> parseDjiTelemetrySample(Bytes sample, DjiParserState* state) {
  DjiParserState local;
  DjiParserState& known = state != nullptr ? *state : local;
  // The protocol name is only written in some samples; later ones rely on it.
  if (auto found = findProtocol(sample); !found.empty()) {
    known.protocol = std::move(found);
  }
  const auto& protocol = known.protocol;
  if (!protocol.starts_with("dvtm_")) {
    return std::nullopt;
  }

  FrameTelemetry telemetry;
  telemetry.make = "DJI";
  if (const auto model = find(sample, {1, 1, 10}); model && model->wire_type == 2) {
    if (const auto text = asString(*model); isPrintable(text) && !text.empty()) {
      known.model = text;
    }
  }
  telemetry.model = known.model;
  if (const auto serial = find(sample, {1, 1, 5}); serial && serial->wire_type == 2) {
    if (const auto text = asString(*serial); isPrintable(text) && !text.empty()) {
      known.serial_number = text;
    }
  }
  telemetry.serial_number = known.serial_number;
  if (const auto frame = find(sample, {3, 1, 1}); frame && frame->wire_type == 0) {
    telemetry.frame_number = static_cast<std::int64_t>(frame->varint);
  }

  for (const auto& layout : gps_layouts) {
    const auto& path = layout.path;
    const auto gps = find(sample, {path[0], path[1], path[2], path[3]});
    if (!gps || gps->wire_type != 2) {
      continue;
    }
    const auto latitude = child(gps->bytes, 2);
    const auto longitude = child(gps->bytes, 3);
    if (!latitude || !longitude || latitude->wire_type != 1 || longitude->wire_type != 1) {
      continue;
    }
    if (const auto units = child(gps->bytes, 1)) {
      known.coordinate_units = units->varint;
    }
    const bool degrees = alwaysDegrees(protocol) || known.coordinate_units == 1U;
    double lat = asDouble(*latitude);
    double lon = asDouble(*longitude);
    if (!degrees) {
      const double scale = 180.0 / std::numbers::pi;
      lat *= scale;
      lon *= scale;
    }
    if (!validPosition(lat, lon)) {
      continue;
    }
    telemetry.latitude = lat;
    telemetry.longitude = lon;
    if (const auto altitude = find(sample, {path[0], path[1], path[2], 2});
        altitude && altitude->wire_type == 0) {
      // Millimetres in a 64-bit field; DJI writes negatives sign-extended.
      telemetry.absolute_altitude =
          static_cast<double>(static_cast<std::int64_t>(altitude->varint)) / 1000.0;
    }
    break;
  }

  if (telemetry.hasPosition()) {
    if (const auto stamp = find(sample, {3})) {
      telemetry.gps_date_time = findDateTime(stamp->bytes);
    }
  }
  return telemetry;
}

DroneTelemetry::DroneTelemetry(std::vector<FrameTelemetry> samples)
    : samples_{std::move(samples)} {
  std::ranges::stable_sort(samples_, {}, &FrameTelemetry::time_seconds);
}

const FrameTelemetry* DroneTelemetry::nearest(double time_seconds) const {
  if (samples_.empty()) {
    return nullptr;
  }
  const auto upper = std::ranges::lower_bound(
      samples_, time_seconds, {}, &FrameTelemetry::time_seconds);
  if (upper == samples_.begin()) {
    return &*upper;
  }
  if (upper == samples_.end()) {
    return &samples_.back();
  }
  const auto lower = std::prev(upper);
  return time_seconds - lower->time_seconds <= upper->time_seconds - time_seconds
      ? &*lower
      : &*upper;
}

const FrameTelemetry* DroneTelemetry::atIndex(std::int64_t index) const {
  if (index < 0 || static_cast<std::size_t>(index) >= samples_.size()) {
    return nullptr;
  }
  return &samples_[static_cast<std::size_t>(index)];
}

namespace {

struct FormatDeleter {
  void operator()(AVFormatContext* context) const { avformat_close_input(&context); }
};
struct PacketDeleter {
  void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};

std::string avErrorText(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
  av_strerror(code, buffer.data(), buffer.size());
  return buffer.data();
}

}  // namespace

std::optional<DroneTelemetry> DroneTelemetry::load(const std::filesystem::path& video) {
  const auto encoded = video.u8string();
  const std::string path{reinterpret_cast<const char*>(encoded.data()), encoded.size()};

  // Same restriction as the video decoder: one local file, nothing else.
  AVDictionary* options = nullptr;
  av_dict_set(&options, "protocol_whitelist", "file", 0);
  AVFormatContext* opened = nullptr;
  const int result = avformat_open_input(&opened, path.c_str(), nullptr, &options);
  av_dict_free(&options);
  if (result < 0) {
    throw std::runtime_error("Cannot open video for telemetry: " + avErrorText(result));
  }
  std::unique_ptr<AVFormatContext, FormatDeleter> format{opened};

  // DJI drones write MP4/MOV. Refusing other containers also rules out the
  // demuxers that open further files.
  if (format->iformat == nullptr || format->iformat->name == nullptr
      || !std::string_view{format->iformat->name}.starts_with("mov")) {
    return std::nullopt;
  }

  constexpr std::uint32_t djmd_tag = MKTAG('d', 'j', 'm', 'd');
  int stream_index = -1;
  for (unsigned int index = 0; index < format->nb_streams; ++index) {
    const auto* parameters = format->streams[index]->codecpar;
    if (stream_index < 0 && parameters->codec_type == AVMEDIA_TYPE_DATA
        && parameters->codec_tag == djmd_tag) {
      stream_index = static_cast<int>(index);
    } else {
      format->streams[index]->discard = AVDISCARD_ALL;
    }
  }
  if (stream_index < 0) {
    return std::nullopt;
  }
  const auto time_base = format->streams[stream_index]->time_base;

  std::unique_ptr<AVPacket, PacketDeleter> packet{av_packet_alloc()};
  if (!packet) {
    throw std::bad_alloc{};
  }
  std::vector<FrameTelemetry> samples;
  DjiParserState parser_state;
  while (av_read_frame(format.get(), packet.get()) >= 0) {
    if (packet->stream_index == stream_index && packet->data != nullptr) {
      auto sample = parseDjiTelemetrySample(
          Bytes{packet->data, static_cast<std::size_t>(packet->size)}, &parser_state);
      const std::int64_t stamp = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
      if (sample && stamp != AV_NOPTS_VALUE) {
        sample->time_seconds = static_cast<double>(stamp) * av_q2d(time_base);
        samples.push_back(std::move(*sample));
      }
    }
    av_packet_unref(packet.get());
  }
  // A track that never got a satellite fix has nothing worth embedding.
  if (!std::ranges::any_of(samples, &FrameTelemetry::hasPosition)) {
    return std::nullopt;
  }
  return DroneTelemetry{std::move(samples)};
}

}  // namespace frame_extractor
