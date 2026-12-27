#pragma once

namespace frame_extractor::detail {

// Call from the main thread before starting any OpenCV work.
void configureCpuThreads();

// Zero means no additional restriction was detected.
int cpuThreadLimit();
int limitedThreads(int requested);

}  // namespace frame_extractor::detail
