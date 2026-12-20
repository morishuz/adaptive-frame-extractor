#pragma once

#include "frame_extractor/decoder.hpp"
#include "frame_extractor/detail/atomic_output_file.hpp"

struct AVCodecContext;
struct AVFormatContext;
struct AVPacket;
struct AVStream;
struct SwsContext;

namespace frame_extractor::detail {

// One packet timeline per run. The source timeline remains in keyframes.csv.
class VideoWriter {
 public:
  explicit VideoWriter(const std::filesystem::path& path);
  ~VideoWriter();

  void appendSdr(const cv::Mat& bgr);
  void appendHdr(const DecodedFrame& frame);
  void finish();

 private:
  void open(const AVFrame& source, int rotation);
  void append(const AVFrame& source, int rotation);
  void encode(AVFrame* frame);

  AtomicOutputFile output_;
  AVFormatContext* muxer_{};
  AVCodecContext* encoder_{};
  AVStream* stream_{};
  AVPacket* packet_{};
  SwsContext* scaler_{};
  std::int64_t frame_index_{};
};

}  // namespace frame_extractor::detail
