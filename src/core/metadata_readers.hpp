#pragma once

#include "frame_extractor/metadata.hpp"

#include <cstdint>
#include <istream>
#include <span>

namespace frame_extractor::detail {

using PacketBytes = std::span<const std::uint8_t>;

// Some DJI models send protocol and units only once per video.
struct DjiReader {
  bool recognized{};
  bool always_degrees{};
  bool degrees{};
  void read(PacketBytes packet, double start, double duration, MetadataTrack& track);
};

std::optional<CaptureTime> parseCaptureTime(std::string_view text, bool utc);
void readGoPro(PacketBytes packet, double start, double duration, MetadataTrack& track);
MetadataTrack readDjiSrt(std::istream& input, double video_start, const CancellationToken* cancellation);

}  // namespace frame_extractor::detail
