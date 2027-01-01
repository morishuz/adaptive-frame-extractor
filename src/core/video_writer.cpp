#include "frame_extractor/detail/path.hpp"
#include "frame_extractor/detail/cpu_limits.hpp"
#include "video_writer.hpp"

#include "av_utils.hpp"
#include "hdr.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cerrno>
#include <stdexcept>
#include <string>

namespace frame_extractor::detail {
namespace {

constexpr int fps = 30;

AVCodecContext* openEncoder(
    const char* name,
    const AVFrame& source,
    int width,
    int height,
    bool apple) {
  const auto* codec = avcodec_find_encoder_by_name(name);
  if (!codec) {
    return nullptr;
  }
  auto* context = avcodec_alloc_context3(codec);
  if (!context) {
    throw std::bad_alloc{};
  }
  const auto hdr = hdrColor(source.color_trc, source.color_primaries);
  context->width = width;
  context->height = height;
  context->time_base = {1, fps};
  context->framerate = {fps, 1};
  context->gop_size = fps;
  context->max_b_frames = 0;
  context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  context->pix_fmt = hdr
      ? (apple ? AV_PIX_FMT_P010 : AV_PIX_FMT_YUV420P10)
      : AV_PIX_FMT_YUV420P;
  context->color_range = AVCOL_RANGE_MPEG;
  context->color_primaries = hdr
      ? static_cast<AVColorPrimaries>(hdr->primaries) : AVCOL_PRI_BT709;
  context->color_trc = hdr ? source.color_trc : AVCOL_TRC_BT709;
  context->colorspace = AVCOL_SPC_BT709;
  if (hdr) {
    context->colorspace = source.colorspace == AVCOL_SPC_RGB
        ? AVCOL_SPC_BT2020_NCL : source.colorspace;
  }
  if (apple) {
    context->bit_rate = std::max<std::int64_t>(
        1000000, static_cast<std::int64_t>(width) * height * fps / 4);
    if (hdr) {
      context->profile = AV_PROFILE_HEVC_MAIN_10;
    }
  } else {
    // libaom is available in the portable packages, including on machines
    // without a usable hardware encoder. Limit lookahead memory for 4K frames.
    context->thread_count = limitedThreads(6);
    av_opt_set_int(context->priv_data, "cpu-used", 8, 0);
    av_opt_set_int(context->priv_data, "crf", 18, 0);
    av_opt_set_int(context->priv_data, "lag-in-frames", 0, 0);
  }
  const int status = avcodec_open2(context, codec, nullptr);
  if (status < 0) {
    avcodec_free_context(&context);
    if (!apple) {
      checkAv(status, "Cannot open MP4 encoder");
    }
  }
  return context;
}

auto allocatePicture(const AVCodecContext& encoder, int width, int height) {
  auto frame = makeAvFrame();
  frame->width = width;
  frame->height = height;
  frame->format = encoder.pix_fmt;
  frame->color_range = encoder.color_range;
  frame->colorspace = encoder.colorspace;
  frame->color_trc = encoder.color_trc;
  frame->color_primaries = encoder.color_primaries;
  checkAv(av_frame_get_buffer(frame.get(), 0), "Cannot allocate MP4 picture");
  return frame;
}

// Rotate the native 10-bit planes without a round trip through RGB. P010
// stores U and V as one interleaved pair per chroma sample.
cv::Mat planeView(AVFrame& frame, int index) {
  const bool uv = index != 0;
  const int type = uv && frame.format == AV_PIX_FMT_P010 ? CV_16UC2 : CV_16UC1;
  return cv::Mat{
      uv ? (frame.height + 1) / 2 : frame.height,
      uv ? (frame.width + 1) / 2 : frame.width,
      type, frame.data[index], static_cast<std::size_t>(frame.linesize[index])};
}

}  // namespace

VideoWriter::VideoWriter(const std::filesystem::path& path) : output_{path} {}

VideoWriter::~VideoWriter() {
  sws_freeContext(scaler_);
  av_packet_free(&packet_);
  avcodec_free_context(&encoder_);
  if (muxer_) {
    avio_closep(&muxer_->pb);
    avformat_free_context(muxer_);
  }
}

void VideoWriter::open(const AVFrame& source, int rotation) {
  const bool swap = rotation == 90 || rotation == 270;
  const int width = swap ? source.height : source.width;
  const int height = swap ? source.width : source.height;
#if defined(__APPLE__)
  if (width % 2 == 0 && height % 2 == 0 && width >= 64 && height >= 64) {
    const bool hdr = hdrColor(source.color_trc, source.color_primaries).has_value();
    encoder_ = openEncoder(
        hdr ? "hevc_videotoolbox" : "h264_videotoolbox", source, width, height, true);
  }
#endif
  if (!encoder_) {
    encoder_ = openEncoder("libaom-av1", source, width, height, false);
  }
  if (!encoder_) {
    throw std::runtime_error("MP4 output requires FFmpeg with VideoToolbox or libaom-av1");
  }
  checkAv(avformat_alloc_output_context2(&muxer_, nullptr, "mp4", nullptr),
          "Cannot create MP4 muxer");
  packet_ = av_packet_alloc();
  stream_ = avformat_new_stream(muxer_, nullptr);
  if (!packet_ || !stream_) {
    throw std::bad_alloc{};
  }
  stream_->time_base = encoder_->time_base;
  stream_->avg_frame_rate = encoder_->framerate;
  checkAv(avcodec_parameters_from_context(stream_->codecpar, encoder_),
          "Cannot set MP4 parameters");
  if (encoder_->codec_id == AV_CODEC_ID_HEVC) {
    stream_->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
  }
  const auto path = pathToUtf8(output_.temporaryPath());
  checkAv(avio_open(&muxer_->pb, path.c_str(), AVIO_FLAG_WRITE),
          "Cannot open MP4 output");
  checkAv(avformat_write_header(muxer_, nullptr), "Cannot write MP4 header");
}

void VideoWriter::appendSdr(const cv::Mat& bgr) {
  if (bgr.type() != CV_8UC3 || bgr.empty()) {
    throw std::invalid_argument("SDR MP4 requires an 8-bit BGR picture");
  }
  auto source = makeAvFrame();
  source->format = AV_PIX_FMT_BGR24;
  source->width = bgr.cols;
  source->height = bgr.rows;
  source->data[0] = bgr.data;
  source->linesize[0] = static_cast<int>(bgr.step[0]);
  source->color_range = AVCOL_RANGE_JPEG;
  source->colorspace = AVCOL_SPC_RGB;
  append(*source, 0);
}

void VideoWriter::appendHdr(const DecodedFrame& frame) {
  if (!frame.hdrColor()) {
    throw std::invalid_argument("HDR MP4 requires HLG or PQ input");
  }
  append(*softwareFrame(frame.original_frame), frame.rotation_degrees);
}

void VideoWriter::append(const AVFrame& source, int rotation) {
  if (!encoder_) {
    open(source, rotation);
  }
  const bool swap = rotation == 90 || rotation == 270;
  const auto hdr = hdrColor(source.color_trc, source.color_primaries);
  if (encoder_->width != (swap ? source.height : source.width)
      || encoder_->height != (swap ? source.width : source.height)
      || (hdr && (hdr->primaries != encoder_->color_primaries
                  || hdr->transfer != encoder_->color_trc))) {
    throw std::runtime_error("Video dimensions or HDR profile changed during MP4 extraction");
  }
  auto picture = allocatePicture(*encoder_, source.width, source.height);
  scaler_ = sws_getCachedContext(
      scaler_, source.width, source.height, static_cast<AVPixelFormat>(source.format),
      source.width, source.height, encoder_->pix_fmt, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!scaler_) {
    throw std::runtime_error("Cannot create MP4 pixel converter");
  }
  const auto* coefficients = sws_getCoefficients(encoder_->colorspace);
  checkAv(sws_setColorspaceDetails(
      scaler_, coefficients, source.color_range == AVCOL_RANGE_JPEG,
      coefficients, 0, 0, 1 << 16, 1 << 16), "Cannot set MP4 color range");
  const int rows = sws_scale(scaler_, source.data, source.linesize, 0, source.height,
                             picture->data, picture->linesize);
  if (rows != source.height) {
    throw std::runtime_error("Incomplete MP4 picture conversion");
  }
  if (rotation != 0) {
    auto oriented = allocatePicture(*encoder_, encoder_->width, encoder_->height);
    const int code = rotation == 180 ? cv::ROTATE_180
        : rotation == 90 ? cv::ROTATE_90_COUNTERCLOCKWISE : cv::ROTATE_90_CLOCKWISE;
    for (int i = 0; i < (encoder_->pix_fmt == AV_PIX_FMT_P010 ? 2 : 3); ++i) {
      auto destination = planeView(*oriented, i);
      cv::rotate(planeView(*picture, i), destination, code);
    }
    picture.swap(oriented);
  }
  picture->pts = frame_index_++;
  picture->duration = 1;
  encode(picture.get());
}

void VideoWriter::encode(AVFrame* frame) {
  checkAv(avcodec_send_frame(encoder_, frame), "Cannot encode MP4 frame");
  while (true) {
    const int status = avcodec_receive_packet(encoder_, packet_);
    if (status == AVERROR_EOF || (status == AVERROR(EAGAIN) && frame)) {
      return;
    }
    checkAv(status, "Cannot receive MP4 packet");
    packet_->stream_index = stream_->index;
    packet_->duration = 1;
    av_packet_rescale_ts(packet_, encoder_->time_base, stream_->time_base);
    checkAv(av_interleaved_write_frame(muxer_, packet_), "Cannot write MP4 frame");
  }
}

void VideoWriter::finish() {
  if (!encoder_) {
    throw std::runtime_error("No MP4 frames to finalize");
  }
  encode(nullptr);
  checkAv(av_write_trailer(muxer_), "Cannot finalize MP4");
  checkAv(avio_closep(&muxer_->pb), "Cannot close MP4");
  output_.publish();
}

}  // namespace frame_extractor::detail
