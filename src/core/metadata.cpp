#include "frame_extractor/detail/path.hpp"
#include "metadata_readers.hpp"
#include "frame_extractor/decoder.hpp"
#include "frame_extractor/diagnostics.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/parseutils.h>
}

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>

namespace frame_extractor {

std::optional<CaptureTime> detail::parseCaptureTime(std::string_view text, bool utc) {
  // Parse on a fixed clock so the host timezone cannot change DJI local time.
  if (text.size() < 19 || text.size() > 32 || text[4] != '-' || text[7] != '-'
      || (text[10] != 'T' && text[10] != ' ') || text[13] != ':' || text[16] != ':') return {};
  std::string stamp{text};
  const bool has_zone = stamp.ends_with('Z') || stamp.find_first_of("+-", 19) != stamp.npos;
  if (!has_zone) stamp += 'Z';
  std::int64_t micros{};
  if (av_parse_time(&micros, stamp.c_str(), 0) < 0) return {};
  using namespace std::chrono;
  return CaptureTime{sys_time<milliseconds>{milliseconds{micros / 1000}}, utc || has_zone};
}

bool GpsFix::valid() const {
  return std::abs(latitude) <= 90 && std::abs(longitude) <= 180
      && (latitude != 0 || longitude != 0);
}

void MetadataTrack::setModel(std::string_view model) {
  if (!model_.empty()) return;
  model = model.substr(0, model.find('\0'));
  if (model.size() <= 96 && std::ranges::all_of(model, [](char c) { return c >= 32 && c < 127; })) {
    model_ = model;
  }
}

void MetadataTrack::anchorClock(double pts, CaptureTime captured) {
  if (!clock_ && std::isfinite(pts)) clock_ = ClockAnchor{pts, captured};
}

void MetadataTrack::add(double start, double end, std::optional<GpsFix> gps,
                        std::optional<CaptureTime> captured) {
  if (!std::isfinite(start) || !std::isfinite(end) || end <= start
      || (!samples_.empty() && start <= samples_.back().start)) return;
  // Even an explicit no-fix cue ends an overlapping previous reading.
  if (!samples_.empty()) samples_.back().end = std::min(samples_.back().end, start);
  if (gps && !gps->valid()) gps.reset();
  if (gps && gps->altitude_m
      && (!std::isfinite(*gps->altitude_m) || std::abs(*gps->altitude_m) > 100000)) {
    gps->altitude_m.reset();
  }
  if (gps || captured) samples_.push_back({start, end, gps, captured});
}

FrameMetadata MetadataTrack::at(std::optional<double> pts_seconds) const {
  FrameMetadata result{.model = model_};
  if (!pts_seconds || !std::isfinite(*pts_seconds)) return result;
  const double t = *pts_seconds + timestamp_tolerance_;
  const auto next = std::ranges::upper_bound(samples_, t, {}, &Sample::start);
  if (next == samples_.begin()) return result;
  const auto& sample = *std::prev(next);
  if (t >= sample.end) return result;
  result.gps = sample.gps;
  // Compute elapsed time directly from the original frame PTS, rounding once.
  auto origin = sample.start;
  result.captured = sample.captured;
  if (!result.captured && clock_ && origin >= clock_->pts) {
    origin = clock_->pts;
    result.captured = clock_->captured;
  }
  if (result.captured) {
    const auto elapsed = std::max(0.0, *pts_seconds - origin);
    result.captured->time += std::chrono::milliseconds{std::llround(elapsed * 1000)};
  }
  return result;
}

namespace {

MetadataTrack readTrack(const std::filesystem::path& video, const VideoInfo& info,
                        const CancellationToken* cancellation) {
  // Only reopen QuickTime-family containers. Other formats can still use a sidecar.
  const auto* mov = av_find_input_format("mov");
  if (!mov || info.container_format != mov->name) return {};
  const auto name = detail::pathToUtf8(video);
  AVFormatContext* raw = nullptr;
  AVDictionary* options = nullptr;
  av_dict_set(&options, "protocol_whitelist", "file", 0);
  const int result = avformat_open_input(
      &raw, name.c_str(), mov, &options);
  av_dict_free(&options);
  if (result < 0) return {};
  const auto close = [](AVFormatContext* f) { avformat_close_input(&f); };
  std::unique_ptr<AVFormatContext, decltype(close)> input{raw, close};

  constexpr auto djmd = MKTAG('d', 'j', 'm', 'd');
  constexpr auto gpmd = MKTAG('g', 'p', 'm', 'd');
  AVStream* stream = nullptr;
  for (unsigned i = 0; i < input->nb_streams; ++i) {
    auto* candidate = input->streams[i];
    const auto tag = candidate->codecpar->codec_tag;
    if (!stream && candidate->codecpar->codec_type == AVMEDIA_TYPE_DATA
        && (tag == djmd || tag == gpmd)) {
      stream = candidate;
    } else {
      candidate->discard = AVDISCARD_ALL;
    }
  }
  MetadataTrack track;
  if (!stream) {
    // Only use explicit recording metadata. A generic creation_time can be
    // the time a video was re-encoded. A single location is not a GPS track.
    if (auto* model = av_dict_get(input->metadata, "com.apple.quicktime.model", nullptr, 0)) {
      track.setModel(model->value);
    }
    if (auto* date = av_dict_get(input->metadata, "com.apple.quicktime.creationdate", nullptr, 0)) {
      const double start = info.start_time_seconds.value_or(0);
      track.add(start, start + info.duration_seconds.value_or(0), {},
                detail::parseCaptureTime(date->value, false));
    }
    return track;
  }

  const auto free_packet = [](AVPacket* p) { av_packet_free(&p); };
  std::unique_ptr<AVPacket, decltype(free_packet)> packet{av_packet_alloc(), free_packet};
  if (!packet) throw std::bad_alloc{};
  detail::DjiReader dji;
  const double seconds = av_q2d(stream->time_base);
  while ((!cancellation || !cancellation->isCancellationRequested())
         && av_read_frame(input.get(), packet.get()) >= 0) {
    if (packet->stream_index == stream->index && packet->pts != AV_NOPTS_VALUE
        && packet->duration > 0 && packet->size > 0) {
      const double start = static_cast<double>(packet->pts) * seconds;
      const double duration = static_cast<double>(packet->duration) * seconds;
      const detail::PacketBytes data{packet->data, static_cast<std::size_t>(packet->size)};
      if (stream->codecpar->codec_tag == gpmd) {
        detail::readGoPro(data, start, duration, track);
      } else {
        dji.read(data, start, duration, track);
      }
    }
    av_packet_unref(packet.get());
  }
  return track;
}

}  // namespace

MetadataTrack MetadataTrack::load(const std::filesystem::path& video, const VideoInfo& info,
                                  const CancellationToken* cancellation) {
  if (cancellation && cancellation->isCancellationRequested()) return {};
  auto track = readTrack(video, info, cancellation);
  if (!track.samples_.empty()) return track;
  for (const char* extension : {".SRT", ".srt", ".Srt"}) {
    auto path = video;
    path.replace_extension(extension);
    std::error_code error;
    if (path == video || !std::filesystem::is_regular_file(path, error)) continue;
    if (std::filesystem::file_size(path, error) > 256U * 1024U * 1024U) continue;
    std::ifstream input{path};
    if (input) {
      auto srt = detail::readDjiSrt(input, info.start_time_seconds.value_or(0), cancellation);
      if (!srt.empty()) return srt;
      break;
    }
  }
  return track;
}

}  // namespace frame_extractor
