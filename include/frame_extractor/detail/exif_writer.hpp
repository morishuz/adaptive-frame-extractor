#pragma once

#include "frame_extractor/config.hpp"
#include "frame_extractor/telemetry.hpp"

#include <cstdint>
#include <vector>

namespace frame_extractor::detail {

// Adds EXIF metadata (camera make and model, capture time, GPS position and
// altitude, exposure settings) to an encoded JPEG, PNG, or TIFF image and
// returns the result. Values EXIF has no tag for (relative altitude, colour
// temperature) go into an XMP packet using DJI's drone-dji names. Embedding is best effort: input that is not a
// well-formed image of the given format is returned unchanged, and a sample
// with neither a position nor camera settings adds nothing.
[[nodiscard]] std::vector<unsigned char> embedExif(
    ImageFormat format,
    std::vector<unsigned char> encoded,
    const FrameTelemetry& telemetry);

}  // namespace frame_extractor::detail
