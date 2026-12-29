#include "frame_extractor/telemetry.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace frame_extractor {
namespace {

// Larger files are not subtitle files from a drone.
constexpr std::uintmax_t max_srt_bytes = 256U * 1024U * 1024U;

bool isDigit(char character) {
  return std::isdigit(static_cast<unsigned char>(character)) != 0;
}

bool isKeyCharacter(char character) {
  return std::isalpha(static_cast<unsigned char>(character)) != 0 || character == '_';
}

std::string lowercase(std::string_view text) {
  std::string result{text};
  std::ranges::transform(result, result.begin(), [](char character) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  });
  return result;
}

// Locale-independent, so a decimal comma locale does not change the result.
std::optional<double> parseNumber(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  std::istringstream stream{std::string{text}};
  stream.imbue(std::locale::classic());
  double value{};
  stream >> value;
  if (stream.fail() || !stream.eof() || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

// "1/400.0" -> 0.0025, "0.5" -> 0.5.
std::optional<double> parseFraction(std::string_view text) {
  const auto slash = text.find('/');
  if (slash == std::string_view::npos) {
    return parseNumber(text);
  }
  const auto numerator = parseNumber(text.substr(0, slash));
  const auto denominator = parseNumber(text.substr(slash + 1U));
  if (!numerator || !denominator || *denominator <= 0.0) {
    return std::nullopt;
  }
  return *numerator / *denominator;
}

// "HH:MM:SS,mmm" (or with a '.') -> seconds.
std::optional<double> parseCueTime(std::string_view text) {
  while (!text.empty() && text.front() == ' ') {
    text.remove_prefix(1);
  }
  if (text.size() < 8U || text[2] != ':' || text[5] != ':') {
    return std::nullopt;
  }
  for (const std::size_t index : {0U, 1U, 3U, 4U, 6U, 7U}) {
    if (!isDigit(text[index])) {
      return std::nullopt;
    }
  }
  const auto two = [&](std::size_t index) {
    return (text[index] - '0') * 10 + (text[index + 1U] - '0');
  };
  double seconds = two(0) * 3600.0 + two(3) * 60.0 + two(6);
  if (text.size() > 9U && (text[8] == ',' || text[8] == '.')) {
    double scale = 0.1;
    for (std::size_t index = 9U; index < text.size() && isDigit(text[index]); ++index) {
      seconds += (text[index] - '0') * scale;
      scale /= 10.0;
    }
  }
  return seconds;
}

// "00:00:01,000 --> 00:00:01,016" -> the start time.
std::optional<double> parseTimingLine(std::string_view line) {
  const auto arrow = line.find("-->");
  if (arrow == std::string_view::npos) {
    return std::nullopt;
  }
  return parseCueTime(line.substr(0, arrow));
}

// Finds a "YYYY-MM-DD HH:MM:SS[.fff]" timestamp anywhere in the text and
// returns it as "YYYY:MM:DD HH:MM:SS[.fff]". Dates separated by '.' or '/',
// and fractions after a ',', are accepted too.
std::optional<std::string> findSrtDateTime(std::string_view text) {
  constexpr std::array<std::size_t, 14> digits{0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18};
  const auto date_separator = [](char character) {
    return character == '-' || character == '.' || character == '/' || character == ':';
  };
  for (std::size_t start = 0; start + 19U <= text.size(); ++start) {
    const auto candidate = text.substr(start);
    if (!std::ranges::all_of(digits, [&](std::size_t index) { return isDigit(candidate[index]); })
        || !date_separator(candidate[4]) || candidate[7] != candidate[4]
        || (candidate[10] != ' ' && candidate[10] != 'T') || candidate[13] != ':'
        || candidate[16] != ':' || (start > 0U && isDigit(text[start - 1U]))) {
      continue;
    }
    std::string result{candidate.substr(0, 19)};
    result[4] = result[7] = ':';
    result[10] = ' ';
    if (candidate.size() > 20U && (candidate[19] == '.' || candidate[19] == ',')
        && isDigit(candidate[20])) {
      std::size_t end = 20U;
      while (end < candidate.size() && end < 26U && isDigit(candidate[end])) {
        ++end;
      }
      result += '.';
      result += candidate.substr(20, end - 20U);
    }
    return result;
  }
  return std::nullopt;
}

bool validPosition(double latitude, double longitude) {
  return std::abs(latitude) <= 90.0 && std::abs(longitude) <= 180.0
      && (latitude != 0.0 || longitude != 0.0);
}

// Reads every "key: value" pair with a numeric value, such as
// "[iso: 100] [shutter: 1/400.0] [rel_alt: 32.000 abs_alt: 72.439]".
template <typename Callback>
void forEachValue(std::string_view text, Callback&& callback) {
  for (std::size_t colon = text.find(':'); colon != std::string_view::npos;
       colon = text.find(':', colon + 1U)) {
    std::size_t key_end = colon;
    while (key_end > 0U && text[key_end - 1U] == ' ') {
      --key_end;
    }
    std::size_t key_start = key_end;
    while (key_start > 0U && isKeyCharacter(text[key_start - 1U])) {
      --key_start;
    }
    if (key_start == key_end) {
      continue;
    }
    std::size_t value_start = colon + 1U;
    while (value_start < text.size() && text[value_start] == ' ') {
      ++value_start;
    }
    std::size_t value_end = value_start;
    while (value_end < text.size()
           && (isDigit(text[value_end]) || text[value_end] == '.' || text[value_end] == '/'
               || ((text[value_end] == '-' || text[value_end] == '+') && value_end == value_start))) {
      ++value_end;
    }
    if (value_end == value_start) {
      continue;
    }
    callback(
        lowercase(text.substr(key_start, key_end - key_start)),
        text.substr(value_start, value_end - value_start));
  }
}

std::optional<FrameTelemetry> parseCue(std::string_view text, double start_seconds) {
  FrameTelemetry telemetry;
  telemetry.time_seconds = start_seconds;
  std::optional<double> latitude;
  std::optional<double> longitude;
  std::optional<double> altitude;
  forEachValue(text, [&](const std::string& key, std::string_view value) {
    if (key == "shutter") {
      if (const auto seconds = parseFraction(value); seconds && *seconds > 0.0) {
        telemetry.exposure_time = seconds;
      }
      return;
    }
    const auto number = parseNumber(value);
    if (!number) {
      return;
    }
    if (key == "framecnt") {
      telemetry.frame_number = static_cast<std::int64_t>(*number);
    } else if (key == "latitude") {
      latitude = number;
    } else if (key == "longitude" || key == "longtitude") {  // older firmware misspells it
      longitude = number;
    } else if (key == "abs_alt") {
      telemetry.absolute_altitude = number;
    } else if (key == "altitude") {
      altitude = number;
    } else if (key == "rel_alt") {
      telemetry.relative_altitude = number;
    } else if (key == "iso" && *number > 0.0) {
      telemetry.iso = number;
    } else if (key == "fnum" && *number > 0.0) {
      // Some models write the f-number multiplied by 100 ("280" for f/2.8).
      telemetry.f_number = *number >= 100.0 ? *number / 100.0 : *number;
    } else if (key == "ev") {
      telemetry.exposure_bias = number;
    } else if (key == "focal_len" && *number > 0.0) {
      telemetry.focal_length_35mm = number;
    } else if (key == "ct" && *number > 0.0) {
      telemetry.color_temperature = number;
    }
  });
  if (latitude && longitude && validPosition(*latitude, *longitude)) {
    telemetry.latitude = latitude;
    telemetry.longitude = longitude;
  }
  if (!telemetry.absolute_altitude && altitude) {
    telemetry.absolute_altitude = altitude;
  }
  if (!telemetry.hasPosition()) {
    // Without a fix the altitudes are not meaningful either.
    telemetry.absolute_altitude.reset();
    telemetry.relative_altitude.reset();
  }
  if (!telemetry.hasEmbeddableData()) {
    return std::nullopt;
  }
  telemetry.make = "DJI";
  telemetry.local_date_time = findSrtDateTime(text);
  return telemetry;
}

// Subtitle markup such as <font size="28"> is not part of the values.
std::string stripTags(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  bool in_tag = false;
  for (const char character : text) {
    if (character == '<') {
      in_tag = true;
    } else if (character == '>' && in_tag) {
      in_tag = false;
      result += ' ';
    } else if (!in_tag) {
      result += character;
    }
  }
  return result;
}

}  // namespace

std::vector<FrameTelemetry> parseDjiSrt(std::string_view text) {
  if (text.starts_with("\xEF\xBB\xBF")) {
    text.remove_prefix(3);
  }
  std::vector<FrameTelemetry> samples;
  std::optional<double> cue_start;
  std::string cue_text;
  const auto finishCue = [&] {
    if (cue_start) {
      if (auto sample = parseCue(stripTags(cue_text), *cue_start)) {
        samples.push_back(std::move(*sample));
      }
    }
    cue_start.reset();
    cue_text.clear();
  };

  while (!text.empty()) {
    const auto newline = text.find('\n');
    auto line = text.substr(0, newline);
    text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1U);
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    if (const auto start = parseTimingLine(line)) {
      // A timing line always opens a new cue, even without a blank line
      // before it; the cue number line before it is then part of the old text,
      // which is harmless.
      finishCue();
      cue_start = start;
    } else if (line.find_first_not_of(" \t") == std::string_view::npos) {
      finishCue();
    } else if (cue_start) {
      cue_text.append(line);
      cue_text += '\n';
    }
  }
  finishCue();
  return samples;
}

std::optional<DroneTelemetry> DroneTelemetry::loadSrt(const std::filesystem::path& srt_file) {
  std::error_code error;
  const auto size = std::filesystem::file_size(srt_file, error);
  if (error) {
    throw std::runtime_error("Cannot read SRT file: " + error.message());
  }
  if (size > max_srt_bytes) {
    throw std::runtime_error("SRT file is too large to be drone telemetry");
  }
  std::ifstream stream{srt_file, std::ios::binary};
  if (!stream) {
    throw std::runtime_error("Cannot open SRT file");
  }
  std::string text(static_cast<std::size_t>(size), '\0');
  stream.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<std::size_t>(stream.gcount()));
  if (stream.bad()) {
    throw std::runtime_error("Cannot read SRT file");
  }
  auto samples = parseDjiSrt(text);
  if (samples.empty()) {
    return std::nullopt;
  }
  return DroneTelemetry{std::move(samples)};
}

std::optional<std::filesystem::path> findSidecarSrt(const std::filesystem::path& video) {
  if (video.empty()) {
    return std::nullopt;
  }
  for (const char* extension : {".SRT", ".srt", ".Srt"}) {
    auto candidate = video;
    candidate.replace_extension(extension);
    std::error_code error;
    if (candidate != video && std::filesystem::is_regular_file(candidate, error)) {
      return candidate;
    }
  }
  return std::nullopt;
}

namespace {

std::string displayName(const std::filesystem::path& path) {
  const auto name = path.filename().u8string();
  return {reinterpret_cast<const char*>(name.data()), name.size()};
}

void appendWarning(std::string& destination, const std::string& message) {
  if (!destination.empty()) {
    destination += "; ";
  }
  destination += message;
}

std::shared_ptr<const DroneTelemetry> tryVideo(
    const std::filesystem::path& video,
    std::string& warning) {
  try {
    if (auto telemetry = DroneTelemetry::load(video)) {
      return std::make_shared<const DroneTelemetry>(std::move(*telemetry));
    }
    appendWarning(warning, "no DJI GPS telemetry track in the video");
  } catch (const std::exception& error) {
    appendWarning(warning, std::string{"cannot read the video's telemetry: "} + error.what());
  }
  return nullptr;
}

// Sets `path` to the SRT file actually read.
std::shared_ptr<const DroneTelemetry> trySrt(
    const std::filesystem::path& video,
    std::filesystem::path& path,
    std::string& warning) {
  if (path.empty()) {
    const auto sidecar = findSidecarSrt(video);
    if (!sidecar) {
      appendWarning(warning, "no SRT file named like the video next to it");
      return nullptr;
    }
    path = *sidecar;
  }
  try {
    if (auto telemetry = DroneTelemetry::loadSrt(path)) {
      return std::make_shared<const DroneTelemetry>(std::move(*telemetry));
    }
    appendWarning(warning, "no DJI telemetry in " + displayName(path));
  } catch (const std::exception& error) {
    appendWarning(warning, displayName(path) + ": " + error.what());
  }
  return nullptr;
}

template <typename T>
void fillMissing(std::optional<T>& destination, const std::optional<T>& source) {
  if (!destination && source) {
    destination = source;
  }
}

}  // namespace

DroneTelemetry mergeDroneTelemetry(const DroneTelemetry& track, const DroneTelemetry& srt) {
  if (track.empty()) {
    return srt;
  }
  if (track.size() * 2U < srt.size()) {
    // A track with far fewer samples than the SRT has cues (one per frame)
    // was not fully understood, and its positions would repeat across many
    // frames. Use the SRT for everything but what only the track knows.
    std::vector<FrameTelemetry> samples = srt.samples();
    const auto& first = track.samples().front();
    for (auto& sample : samples) {
      fillMissing(sample.model, first.model);
      fillMissing(sample.serial_number, first.serial_number);
    }
    return DroneTelemetry{std::move(samples)};
  }
  constexpr double max_offset_seconds = 0.5;
  std::vector<FrameTelemetry> merged = track.samples();
  for (auto& sample : merged) {
    const FrameTelemetry* extra = srt.nearest(sample.time_seconds);
    if (extra == nullptr
        || std::abs(extra->time_seconds - sample.time_seconds) > max_offset_seconds) {
      continue;
    }
    if (!sample.hasPosition() && extra->hasPosition()) {
      sample.latitude = extra->latitude;
      sample.longitude = extra->longitude;
      sample.absolute_altitude = extra->absolute_altitude;
    }
    if (sample.hasPosition()) {
      fillMissing(sample.relative_altitude, extra->relative_altitude);
    }
    fillMissing(sample.local_date_time, extra->local_date_time);
    fillMissing(sample.iso, extra->iso);
    fillMissing(sample.exposure_time, extra->exposure_time);
    fillMissing(sample.f_number, extra->f_number);
    fillMissing(sample.exposure_bias, extra->exposure_bias);
    fillMissing(sample.focal_length_35mm, extra->focal_length_35mm);
    fillMissing(sample.color_temperature, extra->color_temperature);
    fillMissing(sample.make, extra->make);
  }
  return DroneTelemetry{std::move(merged)};
}

DroneTelemetryLookup loadDroneTelemetry(
    const std::filesystem::path& video,
    DroneMetadataSource source,
    const std::filesystem::path& srt_file) {
  DroneTelemetryLookup lookup;
  std::filesystem::path srt_path = srt_file;
  switch (source) {
    case DroneMetadataSource::video:
      lookup.telemetry = tryVideo(video, lookup.warning);
      lookup.origin = video;
      break;
    case DroneMetadataSource::srt:
      lookup.telemetry = trySrt(video, srt_path, lookup.warning);
      lookup.origin = srt_path;
      break;
    case DroneMetadataSource::automatic: {
      // The track has GPS time, model, and serial number; the SRT file has
      // camera settings and the height above take-off. Use whatever exists.
      auto track = tryVideo(video, lookup.warning);
      auto srt = trySrt(video, srt_path, lookup.warning);
      if (track && srt) {
        lookup.telemetry = std::make_shared<const DroneTelemetry>(mergeDroneTelemetry(*track, *srt));
        lookup.origin = video;
        lookup.srt_origin = srt_path;
      } else if (track) {
        lookup.telemetry = std::move(track);
        lookup.origin = video;
      } else if (srt) {
        lookup.telemetry = std::move(srt);
        lookup.origin = srt_path;
      }
      break;
    }
  }
  if (lookup.telemetry) {
    lookup.warning.clear();
  } else {
    lookup.origin.clear();
  }
  return lookup;
}

}  // namespace frame_extractor
