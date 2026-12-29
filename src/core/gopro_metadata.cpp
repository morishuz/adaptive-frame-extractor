#include "metadata_readers.hpp"

extern "C" {
#include <libavutil/intreadwrite.h>
}

#include <cmath>
#include <string_view>

namespace frame_extractor::detail {
namespace {

// GoPro GPMF stores big-endian records padded to four bytes. SCAL and GPSF
// apply only to the stream containing them, never to the following stream.
struct Record {
  std::string_view key;
  unsigned type{}, size{}, count{};
  PacketBytes data;

  std::string_view text() const {
    return {reinterpret_cast<const char*>(data.data()), data.size()};
  }

  bool next(PacketBytes& input) {
    if (input.size() < 8) return false;
    key = {reinterpret_cast<const char*>(input.data()), 4};
    type = input[4];
    size = input[5];
    count = AV_RB16(input.data() + 6);
    const auto length = size * count;
    const auto padded = (length + 3U) & ~3U;
    if (padded > input.size() - 8) return false;
    data = input.subspan(8, length);
    input = input.subspan(8 + padded);
    return true;
  }
};

struct GpsStream {
  Record samples, scale;
  std::optional<CaptureTime> first;
  unsigned fix{};
};

GpsStream readStream(PacketBytes input) {
  GpsStream stream;
  Record field;
  while (field.next(input)) {
    if (field.key == "GPSF" && field.data.size() == 4) {
      stream.fix = AV_RB32(field.data.data());
    } else if (field.key == "GPSU" && field.data.size() == 16) {
      // GPSU timestamps the first GPS5 sample in YYMMDDhhmmss.sss form.
      std::string stamp = "20" + std::string{field.text()};
      stamp.insert(4, "-").insert(7, "-").insert(10, " ").insert(13, ":").insert(16, ":");
      stream.first = parseCaptureTime(stamp, true);
    } else if (field.key == "SCAL") {
      stream.scale = field;
    } else if (field.key == "GPS9" || (field.key == "GPS5" && stream.samples.key.empty())) {
      stream.samples = field;
    }
  }
  return stream;
}

void addSamples(const GpsStream& stream, double start, double duration, MetadataTrack& track) {
  using namespace std::chrono;
  const auto& samples = stream.samples;
  const auto& scale = stream.scale;
  const bool gps9 = samples.key == "GPS9";
  if (samples.type != 'l' || samples.size != (gps9 ? 36U : 20U)
      || scale.size != 4 || scale.count < (gps9 ? 9U : 3U) || scale.type != 'l') return;

  const auto* factors = scale.data.data();
  const double lat_scale = static_cast<std::int32_t>(AV_RB32(factors));
  const double lon_scale = static_cast<std::int32_t>(AV_RB32(factors + 4));
  const double alt_scale = static_cast<std::int32_t>(AV_RB32(factors + 8));
  if (lat_scale <= 0 || lon_scale <= 0) return;
  // GPS5 has one fix flag per packet. GPS9 has one per reading. Distribute
  // readings over their packet's duration, independent of the video fps.
  for (unsigned i = 0; i < samples.count; ++i) {
    const auto* data = samples.data.data() + i * samples.size;
    const auto fix = gps9 ? AV_RB32(data + 32) : stream.fix;
    if (fix != 2 && fix != 3) continue;
    GpsFix point{static_cast<std::int32_t>(AV_RB32(data)) / lat_scale,
                 static_cast<std::int32_t>(AV_RB32(data + 4)) / lon_scale};
    if (fix == 3 && alt_scale > 0) {
      point.altitude_m = static_cast<std::int32_t>(AV_RB32(data + 8)) / alt_scale;
    }
    const double offset = duration * i / samples.count;
    std::optional<CaptureTime> captured;
    if (gps9) {
      const auto day = AV_RB32(data + 20);
      const auto divisor = static_cast<std::int32_t>(AV_RB32(factors + 24));
      if (day < 36525 && divisor > 0) {
        const double seconds = static_cast<double>(AV_RB32(data + 24)) / divisor;
        if (seconds < 86400) {
          captured = CaptureTime{sys_days{year{2000}/1/1} + days{day}
                                     + milliseconds{std::llround(seconds * 1000)}, true};
        }
      }
    } else if (i == 0 && stream.first && point.valid()) {
      // GPS5 packet clocks can jump by a sample. Use the first fixed packet
      // as a time reference and keep each position's original interval.
      track.anchorClock(start, *stream.first);
    }
    track.add(start + offset, start + duration * (i + 1) / samples.count, point, captured);
  }
}

}  // namespace

void readGoPro(PacketBytes packet, double start, double duration, MetadataTrack& track) {
  Record device, stream;
  GpsStream gps;
  while (device.next(packet)) {
    if (device.key != "DEVC" || device.type != 0) continue;
    auto data = device.data;
    while (stream.next(data)) {
      if (stream.key == "DVNM" && stream.type == 'c') track.setModel(stream.text());
      if (stream.key == "STRM" && stream.type == 0) {
        // HERO11 can contain both. A GPS5 packet flag must never fill a GPS9 gap.
        const auto candidate = readStream(stream.data);
        if (candidate.samples.key == "GPS9" || gps.samples.key.empty()) gps = candidate;
      }
    }
  }
  addSamples(gps, start, duration, track);
}

}  // namespace frame_extractor::detail
