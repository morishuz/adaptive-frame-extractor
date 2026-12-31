#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace frame_extractor {

class CancellationToken;
struct VideoInfo;

struct GpsFix {
  double latitude{};
  double longitude{};
  std::optional<double> altitude_m{};

  [[nodiscard]] bool valid() const;
};

struct CaptureTime {
  std::chrono::sys_time<std::chrono::milliseconds> time;
  bool utc{};  // Otherwise the camera's wall clock, with unknown time zone.
};

struct FrameMetadata {
  std::string model;
  std::optional<GpsFix> gps;
  std::optional<CaptureTime> captured;

  bool panorama{};  // Structural XMP is independent of optional camera EXIF.

  [[nodiscard]] bool empty() const { return model.empty() && !gps && !captured; }
};

// Half-open intervals on the original container timeline. Missing fixes leave
// gaps, including when a region starts in the middle of a GPS outage.
class MetadataTrack {
 public:
  MetadataTrack() = default;
  explicit MetadataTrack(double timestamp_tolerance) : timestamp_tolerance_{timestamp_tolerance} {}

  static MetadataTrack load(const std::filesystem::path& video, const VideoInfo& info,
                            const CancellationToken* cancellation = nullptr);
  [[nodiscard]] FrameMetadata at(std::optional<double> pts_seconds) const;
  [[nodiscard]] bool empty() const { return model_.empty() && samples_.empty(); }

  void setModel(std::string_view model);
  // The first reliable time reference applies to later samples without their own time.
  void anchorClock(double pts, CaptureTime captured);
  void add(double start, double end, std::optional<GpsFix> gps,
           std::optional<CaptureTime> captured = {});

 private:
  struct ClockAnchor {
    double pts;
    CaptureTime captured;
  };
  struct Sample {
    double start, end;
    std::optional<GpsFix> gps;
    std::optional<CaptureTime> captured;
  };
  double timestamp_tolerance_{1e-9};
  std::string model_;
  std::optional<ClockAnchor> clock_;
  std::vector<Sample> samples_;
};

}  // namespace frame_extractor
