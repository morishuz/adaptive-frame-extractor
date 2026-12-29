#include "metadata_readers.hpp"
#include "frame_extractor/diagnostics.hpp"

extern "C" {
#include <libavutil/intreadwrite.h>
}

#include <bit>
#include <initializer_list>
#include <locale>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>

namespace frame_extractor::detail {
namespace {

// Read only the protobuf wire types needed to navigate a DJI djmd packet.
struct Field {
  std::uint32_t number{};
  int wire_type{};
  std::uint64_t varint{};  // wire type 0, or the raw bits of type 1
  PacketBytes bytes{};    // wire type 2
};

bool readVarint(PacketBytes& rest, std::uint64_t& value) {
  value = 0;
  for (int shift = 0; shift < 64 && !rest.empty(); shift += 7) {
    const std::uint8_t byte = rest.front();
    rest = rest.subspan(1);
    if (shift == 63 && byte > 1) return false;
    value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
    if ((byte & 0x80U) == 0U) {
      return true;
    }
  }
  return false;
}

// Reads the next field. Returns false at the end of the message or on malformed
// data, so a corrupt sample yields fewer values instead of an exception.
bool nextField(PacketBytes& rest, Field& field) {
  std::uint64_t key{};
  if (rest.empty() || !readVarint(rest, key)) {
    return false;
  }
  if ((key >> 3U) == 0 || (key >> 3U) > 0x1fffffff) return false;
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
      if (size == 8) field.varint = AV_RL64(rest.data());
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
std::optional<Field> child(PacketBytes message, std::uint32_t number) {
  Field field;
  while (nextField(message, field)) {
    if (field.number == number) {
      return field;
    }
  }
  return std::nullopt;
}

std::optional<Field> find(PacketBytes message, std::initializer_list<std::uint32_t> path) {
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

std::string_view protocolName(PacketBytes bytes, int depth = 0) {
  Field field;
  while (nextField(bytes, field)) {
    if (field.wire_type != 2) continue;
    const std::string_view text{reinterpret_cast<const char*>(field.bytes.data()), field.bytes.size()};
    if (text.starts_with("dvtm_") && text.ends_with(".proto")) return text;
    if (depth < 2) {
      const auto protocol = protocolName(field.bytes, depth + 1);
      if (!protocol.empty()) return protocol;
    }
  }
  return {};
}

std::string_view trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t");
  if (first == text.npos) return {};
  return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

std::optional<double> fieldValue(std::string_view text) {
  // Require the entire value. A decimal comma must never truncate a coordinate.
  std::istringstream input{std::string{trim(text)}};
  input.imbue(std::locale::classic());
  double value{};
  if (!(input >> value) || !input.eof()) return {};
  return value;
}

struct SrtCue {
  std::optional<double> start, end, latitude, longitude, altitude;
  std::optional<CaptureTime> captured;
  bool dji{};

  void readFields(std::string_view line) {
    while (true) {
      const auto open = line.find('[');
      if (open == line.npos) return;
      const auto close = line.find(']', open + 1);
      if (close == line.npos) return;
      auto field = trim(line.substr(open + 1, close - open - 1));
      line.remove_prefix(close + 1);
      // DJI also writes [rel_alt: 60 abs_alt: 100.125].
      if (field.starts_with("rel_alt")) {
        const auto absolute = field.find("abs_alt");
        if (absolute == field.npos) continue;
        field.remove_prefix(absolute);
      }
      const auto colon = field.find(':');
      if (colon == field.npos) continue;
      const auto key = trim(field.substr(0, colon));
      const auto value = field.substr(colon + 1);
      if (key == "latitude") latitude = fieldValue(value);
      if (key == "longitude" || key == "longtitude") longitude = fieldValue(value);
      if (key == "abs_alt") altitude = fieldValue(value);
    }
  }
};

std::optional<double> cueTime(std::string_view text) {
  if (text.size() < 12 || text[2] != ':' || text[5] != ':'
      || (text[8] != ',' && text[8] != '.')) return {};
  const auto digits = [&](std::size_t i, std::size_t count) {
    int value = 0;
    for (const char c : text.substr(i, count)) {
      if (c < '0' || c > '9') return -1;
      value = value * 10 + c - '0';
    }
    return value;
  };
  const int h = digits(0, 2), m = digits(3, 2), s = digits(6, 2), ms = digits(9, 3);
  if (h < 0 || m < 0 || m >= 60 || s < 0 || s >= 60 || ms < 0) return {};
  return h * 3600 + m * 60 + s + ms / 1000.0;
}

}  // namespace

void DjiReader::read(PacketBytes packet, double start, double duration, MetadataTrack& track) {
  if (!recognized) {
    const auto protocol = protocolName(packet);
    if (protocol.empty()) return;
    recognized = true;
    always_degrees = protocol.starts_with("dvtm_Mini5Pro") || protocol.starts_with("dvtm_Mavic4")
        || protocol.starts_with("dvtm_NEO2") || protocol.starts_with("dvtm_Lito_X1");
  }

  if (const auto model = find(packet, {1, 1, 10}); model && model->wire_type == 2) {
    track.setModel({reinterpret_cast<const char*>(model->bytes.data()), model->bytes.size()});
  }

  // Paths to DJI position messages, as documented in ExifTool's DJI tables.
  constexpr std::uint32_t paths[][2] = {{3, 4}, {4, 4}, {4, 2}};
  for (const auto& path : paths) {
    const auto position = find(packet, {3, path[0], path[1]});
    if (!position) continue;
    const auto gps = child(position->bytes, 1);
    if (!gps || gps->wire_type != 2) continue;
    if (const auto units = child(gps->bytes, 1)) {
      if (units->wire_type != 0 || units->varint > 1) return;
      degrees = units->varint == 1;
    }
    const auto lat = child(gps->bytes, 2);
    const auto lon = child(gps->bytes, 3);
    if (!lat || !lon || lat->wire_type != 1 || lon->wire_type != 1) continue;
    const double scale = always_degrees || degrees ? 1 : 180.0 / std::numbers::pi;
    GpsFix fix{std::bit_cast<double>(lat->varint) * scale, std::bit_cast<double>(lon->varint) * scale};
    if (const auto alt = child(position->bytes, 2); alt && alt->wire_type == 0) {
      fix.altitude_m = static_cast<double>(static_cast<std::int64_t>(alt->varint)) / 1000.0;
    }
    std::optional<CaptureTime> captured;
    if (const auto stamp = find(position->bytes, {6, 1}); stamp && stamp->wire_type == 2) {
      captured = parseCaptureTime(
          {reinterpret_cast<const char*>(stamp->bytes.data()), stamp->bytes.size()}, true);
    }
    track.add(start, start + duration, fix, captured);
    return;
  }
}

MetadataTrack readDjiSrt(std::istream& input, double video_start, const CancellationToken* cancellation) {
  MetadataTrack result{0.0005};  // SRT cues are rounded to milliseconds.
  SrtCue cue;
  const auto finish = [&] {
    if (cue.start && cue.end) {
      std::optional<GpsFix> gps;
      if (cue.latitude && cue.longitude) gps = GpsFix{*cue.latitude, *cue.longitude, cue.altitude};
      // An unreadable cue still ends the previous position if they overlap.
      result.add(video_start + *cue.start, video_start + *cue.end, gps,
                 gps || cue.dji ? cue.captured : std::nullopt);
    }
    cue = {};
  };
  for (std::string line; std::getline(input, line);) {
    if (cancellation && cancellation->isCancellationRequested()) return {};
    const auto arrow = line.find("-->");
    if (arrow != line.npos) {
      finish();
      const auto after = line.find_first_not_of(" \t", arrow + 3);
      cue.start = cueTime(line);
      if (after != line.npos) cue.end = cueTime(std::string_view{line}.substr(after));
    } else if (line.find_first_not_of(" \t\r") == line.npos) {
      finish();
    } else if (cue.start && cue.end) {
      if (line.ends_with('\r')) line.pop_back();
      if (line.find("FrameCnt:") != line.npos || line.find("SrtCnt") != line.npos) cue.dji = true;
      // Some older DJI cameras use hh:mm:ss,mmm,uuu.
      if (line.size() >= 23 && line[4] == '-' && line[7] == '-' && line[19] == ',') {
        line[19] = '.';
        line.resize(23);
      }
      if (!cue.captured) cue.captured = parseCaptureTime(line, false);
      cue.readFields(line);
    }
  }
  finish();
  return result;
}

}  // namespace frame_extractor::detail
