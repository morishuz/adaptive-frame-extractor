#pragma once

#include "frame_extractor/metadata.hpp"
#include "frame_extractor/render.hpp"

namespace frame_extractor::detail {

void writeTiff(const std::filesystem::path& path, const RenderedStill& image,
               ImageFormat format, const FrameMetadata& metadata);

}  // namespace frame_extractor::detail
