#include "video_scrubber.hpp"

#include "frame_extractor/render.hpp"

#include <algorithm>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

namespace frame_extractor::gui {
namespace {

using SourceGeneration = std::uint64_t;
using NavigationRevision = std::uint64_t;

struct OpenRequest {
  std::filesystem::path input_video;
  double initial_timestamp_seconds{};
  SourceGeneration generation{};
};
struct SeekRequest {
  double timestamp_seconds{};
  SourceGeneration generation{};
  NavigationRevision navigation_revision{};
};
struct StepRequest {
  int delta{};
  SourceGeneration generation{};
  NavigationRevision navigation_revision{};
};
using Request = std::variant<OpenRequest, SeekRequest, StepRequest>;

ScrubSourceFactory requireSourceFactory(ScrubSourceFactory source_factory) {
  if (!source_factory) {
    throw std::invalid_argument("Scrub source factory must be callable");
  }
  return source_factory;
}

// One contiguous window in presentation order. The decoder is positioned
// immediately after its last entry, even when the playhead moves backwards.
class PreviewCache {
 public:
  static constexpr std::size_t capacity = 24;

  void clear() {
    frames_.clear();
    position_ = 0;
  }
  bool empty() const { return frames_.empty(); }
  double timestamp() const { return frames_[position_].seconds; }

  void append(const DecodedFrame& frame, const VideoInfo& info) {
    auto preview = renderPreview(frame);
    if (frames_.size() == capacity) frames_.pop_front();
    frames_.push_back({std::move(preview), frame.decoded_frame_index,
                       relativeTimestampSeconds(frame, info)});
    position_ = frames_.size() - 1;
  }

  bool step(int direction) {
    if (direction > 0) {
      if (position_ + 1 >= frames_.size()) return false;
      ++position_;
    } else {
      if (position_ == 0) return false;
      --position_;
    }
    return true;
  }

  ScrubFrame current() const {
    const auto& entry = frames_[position_];
    return {entry.image.displayBgr(), entry.index, entry.seconds};
  }

 private:
  struct Entry {
    PreviewFrame image;
    std::int64_t index;
    double seconds;
  };
  std::deque<Entry> frames_;
  std::size_t position_{};
};

}  // namespace

class VideoScrubber::Impl {
 public:
  explicit Impl(ScrubSourceFactory source_factory)
      : source_factory_{requireSourceFactory(std::move(source_factory))},
        worker_{[this] { run(); }} {}

  ~Impl() {
    {
      std::lock_guard lock{mutex_};
      stopping_ = true;
    }
    wake_.notify_one();
    worker_.join();
  }

  void open(std::filesystem::path input_video, double initial_timestamp_seconds) {
    if (!std::isfinite(initial_timestamp_seconds) || initial_timestamp_seconds < 0.0) {
      throw std::invalid_argument(
          "initial scrubber timestamp must be finite and non-negative");
    }
    {
      std::lock_guard lock{mutex_};
      const SourceGeneration generation = ++requested_generation_;
      ++requested_navigation_revision_;
      pending_open_ = OpenRequest{
          std::move(input_video), initial_timestamp_seconds, generation};
      pending_navigation_.clear();
      snapshot_.loading = true;
      snapshot_.video_info.reset();
      snapshot_.frame.reset();
      snapshot_.error.clear();
    }
    wake_.notify_one();
  }

  void seek(double timestamp_seconds) {
    requestNavigation(SeekRequest{.timestamp_seconds = timestamp_seconds});
  }

  void step(int direction) {
    requestNavigation(StepRequest{.delta = direction < 0 ? -1 : 1});
  }

  ScrubberSnapshot takeSnapshot() {
    std::lock_guard lock{mutex_};
    auto frame = std::exchange(snapshot_.frame, {});
    ScrubberSnapshot result = snapshot_;
    result.frame = std::move(frame);
    return result;
  }

 private:
  void run() {
    while (true) {
      std::optional<Request> request;
      {
        std::unique_lock lock{mutex_};
        wake_.wait(lock, [this] {
          return stopping_ || pending_open_.has_value()
              || !pending_navigation_.empty();
        });
        if (stopping_) {
          return;
        }
        if (pending_open_) {
          request = std::exchange(pending_open_, {});
        } else {
          request = std::move(pending_navigation_.front());
          pending_navigation_.pop_front();
        }
      }
      try {
        std::visit([this](const auto& value) { handle(value); }, *request);
      } catch (const std::exception& error) {
        publishError(*request, error.what());
      }
    }
  }

  void handle(const OpenRequest& request) {
    source_.reset();
    active_generation_.reset();
    cache_.clear();
    auto source = source_factory_(request.input_video);
    if (!source) {
      throw std::runtime_error("Scrub source factory returned no source");
    }
    source_ = std::move(source);
    active_generation_ = request.generation;
    publishVideoInfo(request, source_->info());
    if (!isCurrent(request)) return;
    const double duration = source_->info().duration_seconds.value_or(
        request.initial_timestamp_seconds);
    const double target = std::clamp(
        request.initial_timestamp_seconds, 0.0, std::max(0.0, duration));
    if (target > 0.0) {
      (void)source_->seekToSeconds(target);
    }
    readThrough(request, target);
    publishCurrent(request);
  }

  void handle(const SeekRequest& request) {
    if (!source_ || active_generation_ != request.generation
        || !isCurrent(request)) {
      finishLoading(request);
      return;
    }
    const double duration = source_->info().duration_seconds.value_or(
        request.timestamp_seconds);
    const double target = std::clamp(
        request.timestamp_seconds, 0.0, std::max(0.0, duration));
    if (!source_->seekToSeconds(target)) {
      throw std::runtime_error("Video source does not support seeking");
    }
    readThrough(request, target);
    publishCurrent(request);
  }

  template <typename RequestType>
  void readThrough(const RequestType& request, double target) {
    cache_.clear();
    while (isCurrent(request)) {
      auto frame = source_->read();
      if (!frame || !isCurrent(request)) return;
      cache_.append(*frame, source_->info());
      if (cache_.timestamp() >= target - 1.0e-9) return;
    }
  }

  void handle(const StepRequest& request) {
    if (!source_ || active_generation_ != request.generation || cache_.empty()
        || !isCurrent(request)) {
      finishLoading(request);
      return;
    }
    const int direction = request.delta < 0 ? -1 : 1;
    const int count = std::abs(request.delta);
    for (int index = 0; index < count; ++index) {
      if (!isCurrent(request) || !stepOnce(direction, request)) {
        break;
      }
    }
    publishCurrent(request);
  }

  bool stepOnce(int direction, const StepRequest& request) {
    if (cache_.step(direction)) return true;
    if (direction > 0) {
      auto frame = source_->read();
      if (!frame) return false;
      cache_.append(*frame, source_->info());
      return true;
    }

    // FPS only estimates a seek starting point. Actual steps follow decoded
    // presentation order, including when the frame intervals vary.
    const double current_time = cache_.timestamp();
    if (current_time <= 1.0e-9) return false;
    const double fps = source_->info().framesPerSecond().value_or(30.0);
    const double lookback = std::max(
        0.5, static_cast<double>(PreviewCache::capacity + 4U) / std::max(fps, 1.0));
    if (!source_->seekToSeconds(std::max(0.0, current_time - lookback))) return false;
    readThrough(request, current_time);
    return !cache_.empty() && cache_.step(-1);
  }

  template <typename Navigation>
  void requestNavigation(Navigation request) {
    {
      std::lock_guard lock{mutex_};
      request.generation = requested_generation_;
      if constexpr (std::is_same_v<Navigation, SeekRequest>) {
        // The user's latest absolute position supersedes every older intent.
        request.navigation_revision = ++requested_navigation_revision_;
        pending_navigation_.clear();
      } else {
        request.navigation_revision = requested_navigation_revision_;
        // Opens and seeks clear the queue, so adjacent steps share a target.
        if (!pending_navigation_.empty()
            && std::holds_alternative<StepRequest>(pending_navigation_.back())) {
          request.delta = std::clamp(
              std::get<StepRequest>(pending_navigation_.back()).delta + request.delta,
              -maximum_pending_step_delta, maximum_pending_step_delta);
          pending_navigation_.pop_back();
        }
      }
      pending_navigation_.push_back(std::move(request));
      snapshot_.loading = true;
      snapshot_.frame.reset();
      snapshot_.error.clear();
    }
    wake_.notify_one();
  }

  template <typename RequestType>
  [[nodiscard]] bool isCurrent(const RequestType& request) {
    std::lock_guard lock{mutex_};
    // Opening must install the source, but a queued absolute seek can
    // supersede decoding the restored playhead on that source.
    if constexpr (std::is_same_v<RequestType, OpenRequest>) {
      if (!pending_navigation_.empty()
          && std::holds_alternative<SeekRequest>(pending_navigation_.front())) return false;
    }
    return isCurrentLocked(request);
  }

  template <typename RequestType>
  [[nodiscard]] bool isCurrentLocked(const RequestType& request) const {
    if (stopping_ || request.generation != requested_generation_) {
      return false;
    }
    if constexpr (std::is_same_v<RequestType, OpenRequest>) {
      return true;
    } else {
      return request.navigation_revision == requested_navigation_revision_;
    }
  }

  void publishVideoInfo(const OpenRequest& request, const VideoInfo& video_info) {
    std::lock_guard lock{mutex_};
    if (!isCurrentLocked(request)) {
      return;
    }
    snapshot_.video_info = video_info;
  }

  template <typename RequestType>
  void publishCurrent(const RequestType& request) {
    if (cache_.empty()) {
      finishLoading(request);
      return;
    }
    if (!isCurrent(request)) return;
    auto current = cache_.current();
    std::lock_guard lock{mutex_};
    if (!isCurrentLocked(request)) {
      return;
    }
    snapshot_.loading = !pending_navigation_.empty();
    if constexpr (std::is_same_v<RequestType, OpenRequest>) {
      if (snapshot_.loading) {
        return;
      }
    }
    snapshot_.video_info = source_->info();
    snapshot_.frame = std::move(current);
  }

  template <typename RequestType>
  void finishLoading(const RequestType& request) {
    std::lock_guard lock{mutex_};
    if (!isCurrentLocked(request)) {
      return;
    }
    snapshot_.loading = !pending_navigation_.empty();
  }

  void publishError(const Request& request, const std::string& error) {
    std::lock_guard lock{mutex_};
    const bool current = std::visit(
        [this](const auto& value) { return isCurrentLocked(value); },
        request);
    if (!current) {
      return;
    }
    pending_navigation_.clear();
    snapshot_.loading = false;
    snapshot_.error = error;
  }

  static constexpr int maximum_pending_step_delta = 120;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_{};
  SourceGeneration requested_generation_{};
  NavigationRevision requested_navigation_revision_{};
  std::optional<SourceGeneration> active_generation_;
  std::optional<OpenRequest> pending_open_;
  std::deque<Request> pending_navigation_;
  ScrubberSnapshot snapshot_;
  ScrubSourceFactory source_factory_;
  std::unique_ptr<FrameSource> source_;
  PreviewCache cache_;
  std::thread worker_;
};

VideoScrubber::VideoScrubber()
    : VideoScrubber{[](const std::filesystem::path& input_video) {
        return std::make_unique<VideoDecoder>(
            input_video,
            VideoDecoderOptions{.defer_full_bgr = true});
      }} {}

VideoScrubber::VideoScrubber(ScrubSourceFactory source_factory)
    : impl_{std::make_unique<Impl>(std::move(source_factory))} {}
VideoScrubber::~VideoScrubber() = default;

void VideoScrubber::open(
    std::filesystem::path input_video,
    double initial_timestamp_seconds) {
  impl_->open(std::move(input_video), initial_timestamp_seconds);
}
void VideoScrubber::seek(double timestamp_seconds) {
  impl_->seek(timestamp_seconds);
}
void VideoScrubber::stepForward() { impl_->step(1); }
void VideoScrubber::stepBackward() { impl_->step(-1); }
ScrubberSnapshot VideoScrubber::takeSnapshot() { return impl_->takeSnapshot(); }

}  // namespace frame_extractor::gui
