#pragma once

#include "frame_extractor/metadata.hpp"

#include <tiffio.h>

#include <vector>

namespace frame_extractor::detail {

void writeExif(TIFF* tiff, const FrameMetadata& metadata);
std::vector<unsigned char> encodeExif(const FrameMetadata& metadata);

}  // namespace frame_extractor::detail
