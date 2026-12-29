#pragma once

#include "frame_extractor/config.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace frame_extractor {

// Per-frame metadata recorded by a DJI drone, either in the video's "djmd"
// timed metadata track or in the SRT subtitle file written next to the video.
// Only values the source carries are set.
struct FrameTelemetry {
  // Presentation time of the sample in the container's timeline.
  double time_seconds{};
  std::optional<std::int64_t> frame_number{};
  // WGS-84 degrees; both are set together.
  std::optional<double> latitude{};
  std::optional<double> longitude{};
  // Metres above mean sea level, negative below.
  std::optional<double> absolute_altitude{};
  // Metres above the take-off point (SRT files only). EXIF has no tag for it,
  // so it is embedded as XMP drone-dji:RelativeAltitude, as in DJI photos.
  std::optional<double> relative_altitude{};
  // UTC "YYYY:MM:DD HH:MM:SS[.fff]".
  std::optional<std::string> gps_date_time{};
  // The camera clock, "YYYY:MM:DD HH:MM:SS[.fff]", in an unknown time zone
  // (SRT files record local time). Used when there is no GPS time.
  std::optional<std::string> local_date_time{};
  // Camera settings (SRT files only).
  std::optional<double> iso{};
  std::optional<double> exposure_time{};  // seconds
  std::optional<double> f_number{};
  std::optional<double> exposure_bias{};  // EV
  std::optional<double> focal_length_35mm{};  // millimetres, 35 mm equivalent
  std::optional<double> color_temperature{};  // white balance, kelvin
  std::optional<std::string> make{};
  std::optional<std::string> model{};
  std::optional<std::string> serial_number{};

  [[nodiscard]] bool hasPosition() const {
    return latitude.has_value() && longitude.has_value();
  }
  [[nodiscard]] bool hasCameraSettings() const {
    return iso.has_value() || exposure_time.has_value() || f_number.has_value()
        || exposure_bias.has_value() || focal_length_35mm.has_value()
        || color_temperature.has_value();
  }
  // Whether the sample holds anything worth writing to an image.
  [[nodiscard]] bool hasEmbeddableData() const {
    return hasPosition() || hasCameraSettings();
  }
};

// Values DJI writes only in some samples of a track (typically the first) but
// which apply to all of them. Pass the same state to every sample of a track.
struct DjiParserState {
  std::string protocol{};
  std::optional<std::uint64_t> coordinate_units{};
  std::optional<std::string> model{};
  std::optional<std::string> serial_number{};
};

// Decodes one protobuf sample of a DJI "djmd" track. Returns nullopt when the
// bytes are not a recognised DJI sample. time_seconds is left at zero.
[[nodiscard]] std::optional<FrameTelemetry> parseDjiTelemetrySample(
    std::span<const std::uint8_t> sample,
    DjiParserState* state = nullptr);

// Parses the text of a DJI SRT subtitle file: one cue per video frame, each
// holding values such as "[latitude: 51.807104] [longitude: 5.838773]
// [rel_alt: 32.000 abs_alt: 72.439]", camera settings, and the camera's local
// date and time. time_seconds is the start of each cue. Cues that carry no
// recognised value are skipped; malformed text yields fewer samples rather
// than an exception.
[[nodiscard]] std::vector<FrameTelemetry> parseDjiSrt(std::string_view text);

// Telemetry for a whole video, ordered by time.
class DroneTelemetry final {
 public:
  DroneTelemetry() = default;
  explicit DroneTelemetry(std::vector<FrameTelemetry> samples);

  // Reads the djmd track of an MP4/MOV file. Returns nullopt when the file has
  // no such track or it holds no GPS position. Throws on I/O errors.
  [[nodiscard]] static std::optional<DroneTelemetry> load(
      const std::filesystem::path& video);

  // Reads a DJI SRT subtitle file. Returns nullopt when it holds no position
  // or camera settings. Throws on I/O errors.
  [[nodiscard]] static std::optional<DroneTelemetry> loadSrt(
      const std::filesystem::path& srt_file);

  // The sample closest in time to the given container timestamp.
  [[nodiscard]] const FrameTelemetry* nearest(double time_seconds) const;
  // The sample at a zero-based frame index, used when timestamps are missing.
  [[nodiscard]] const FrameTelemetry* atIndex(std::int64_t index) const;

  [[nodiscard]] std::size_t size() const noexcept { return samples_.size(); }
  [[nodiscard]] bool empty() const noexcept { return samples_.empty(); }
  [[nodiscard]] const std::vector<FrameTelemetry>& samples() const noexcept {
    return samples_;
  }

 private:
  std::vector<FrameTelemetry> samples_;
};

// The SRT file a DJI drone writes next to a video: same folder and name, with
// an .SRT or .srt extension. nullopt when there is none.
[[nodiscard]] std::optional<std::filesystem::path> findSidecarSrt(
    const std::filesystem::path& video);

struct DroneTelemetryLookup {
  // Null when no usable telemetry was found.
  std::shared_ptr<const DroneTelemetry> telemetry;
  // The file the telemetry came from.
  std::filesystem::path origin;
  // The SRT file combined with the video's track, when both were used.
  std::filesystem::path srt_origin;
  // Why nothing was found, or why a source was skipped.
  std::string warning;
};

// Fills values missing from each sample of `track` with those of the `srt`
// sample nearest in time (within half a second): camera settings, relative
// altitude, colour temperature, and, without a fix in the track, position.
// A track with fewer than half as many samples as the SRT has cues is taken
// as incomplete: the SRT samples are used instead, with the track's model and
// serial number.
[[nodiscard]] DroneTelemetry mergeDroneTelemetry(
    const DroneTelemetry& track,
    const DroneTelemetry& srt);

// Loads telemetry for a video from the chosen source. The automatic source
// combines the video's track with the SRT file when both exist, and uses
// either one alone otherwise. `srt_file` overrides the sidecar SRT for the
// automatic and srt sources; leave it empty to use the sidecar. Never throws
// for missing or unreadable sources: it reports them in `warning` instead.
[[nodiscard]] DroneTelemetryLookup loadDroneTelemetry(
    const std::filesystem::path& video,
    DroneMetadataSource source,
    const std::filesystem::path& srt_file = {});

}  // namespace frame_extractor
