#pragma once

#include "frame_extractor/detail/cpu_limits.hpp"
#include "frame_extractor/detail/image_writer.hpp"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace frame_extractor::detail {

struct AsyncImageWriterSettings {
  std::size_t worker_count{static_cast<std::size_t>(limitedThreads(2))};
  // Soft limit: one oversized image is admitted when the writer is otherwise idle.
  std::size_t memory_budget_bytes{128U * 1024U * 1024U};
  std::size_t job_limit{6U};
  ImageEncodingSettings encoding;
};

class AsyncImageWriter final {
 public:
  explicit AsyncImageWriter(
      ImageFormat format,
      AsyncImageWriterSettings settings = {});
  ~AsyncImageWriter();

  AsyncImageWriter(const AsyncImageWriter&) = delete;
  AsyncImageWriter& operator=(const AsyncImageWriter&) = delete;

  void enqueue(
      std::filesystem::path path,
      const RenderedStill& image,
      FrameMetadata metadata = {});
  void finish();

  [[nodiscard]] std::size_t writtenCount() const;
  // Only inspect after finish() joins the workers, even when it throws.
  [[nodiscard]] std::span<const std::uint8_t> published() const { return published_; }
  [[nodiscard]] const ImageEncodingSettings& encodingSettings() const noexcept;

 private:
  struct PendingImage {
    std::size_t ordinal;
    std::filesystem::path path;
    RenderedStill still;
    std::size_t memory_bytes{};
    FrameMetadata metadata{};
  };

  [[nodiscard]] bool canAccept(std::size_t image_bytes) const;
  void reserveCapacity(std::size_t memory_bytes);
  void releaseCapacity(std::size_t memory_bytes);
  void releaseCapacityLocked(std::size_t memory_bytes);
  void clearPendingLocked();
  void rethrowFailureLocked() const;
  void closeAndJoin();
  void run();

  const ImageFileWriter file_writer_;
  const AsyncImageWriterSettings settings_;
  mutable std::mutex mutex_;
  std::condition_variable work_available_;
  std::condition_variable queue_space_;
  std::deque<PendingImage> pending_;
  std::vector<std::thread> workers_;
  std::exception_ptr failure_;
  // One byte per enqueue in submission order. Workers can finish out of order.
  std::vector<std::uint8_t> published_;
  std::size_t written_count_{};
  std::size_t in_flight_bytes_{};
  std::size_t in_flight_images_{};
  bool finishing_{};
};

}  // namespace frame_extractor::detail
