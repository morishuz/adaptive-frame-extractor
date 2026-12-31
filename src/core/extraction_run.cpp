#include "frame_extractor/extraction_run.hpp"

#include "frame_extractor/decoder.hpp"
#include "extraction_source.hpp"

#include <chrono>
#include <algorithm>
#include <cctype>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace frame_extractor {
namespace {

using Clock = std::chrono::steady_clock;

class CombinedSelectedFrameSink final : public SelectedFrameSink {
 public:
  CombinedSelectedFrameSink(SelectedFrameSink& first, SelectedFrameSink& second)
      : first_{first}, second_{second} {}

  void onFrameSelected(const SelectedFrame& selected, const cv::Mat& frame_bgr) override {
    first_.onFrameSelected(selected, frame_bgr);
    second_.onFrameSelected(selected, frame_bgr);
  }

  void onDecodedFrameSelected(const SelectedFrame& selected, const DecodedFrame& frame) override {
    first_.onDecodedFrameSelected(selected, frame);
    second_.onDecodedFrameSelected(selected, frame);
  }

  void onSelectionUpdated(const SelectedFrame& selected) override {
    first_.onSelectionUpdated(selected);
    second_.onSelectionUpdated(selected);
  }

 private:
  SelectedFrameSink& first_;
  SelectedFrameSink& second_;
};

std::string currentExceptionMessage() {
  try {
    throw;
  } catch (const std::exception& error) {
    return error.what();
  } catch (...) {
    return "Unknown extraction failure";
  }
}

void appendError(std::string& destination, std::string message) {
  if (message.empty()) {
    return;
  }
  if (!destination.empty()) {
    destination += "; ";
  }
  destination += std::move(message);
}

}  // namespace

ExtractionRunResult detail::runExtractionWithSource(
    ExtractionRunRequest request,
    const ExtractionSourceFactory& source_factory,
    DiagnosticObserver* observer,
    const CancellationToken* cancellation,
    SelectedFrameSink* additional_selected_frame_sink,
    FramePreviewSink* frame_preview_sink,
    RunOutputStartedCallback output_started) {
  ExtractionRunResult outcome;
  const auto started = Clock::now();
  std::unique_ptr<RunOutputWriter> writer;

  try {
    if (request.config.output.sphere.enabled) {
      request.config.output.validate();
      auto ext = request.input_video.extension().string();
      std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (ext != ".mp4") throw std::invalid_argument("360 input requires a stitched 2:1 MP4");
    }
    auto decoder = source_factory(request);
    if (!decoder) {
      throw std::runtime_error("Extraction source factory returned no source");
    }
    outcome.video_info = decoder->info();

    if (request.config.output.sphere.enabled &&
        (decoder->info().width != 2 * decoder->info().height ||
         decoder->info().width < 128 || decoder->info().width >= 32767)) {
      throw std::invalid_argument("360 input requires a 2:1 equirectangular MP4 (128 to 32766 pixels wide)");
    }
    if (isHdrFormat(request.config.output.image_format) && !outcome.video_info->hdr_color) {
      throw std::invalid_argument("HDR export requires an HLG or PQ video");
    }
    if (request.output_directory) {
      MetadataTrack metadata;
      const auto& output = request.config.output;
      if (output.embed_metadata && !isVideoFormat(output.image_format)) {
        metadata = MetadataTrack::load(request.input_video, decoder->info(), cancellation);
      } else if (output.embed_metadata && observer) {
        observer->onEvent(WarningEvent{"Camera metadata is only available for still images"});
      }
      writer = std::make_unique<RunOutputWriter>(
          *request.output_directory, request.config, request.output_options, std::move(metadata));
      outcome.output_paths = writer->paths();
      if (output_started) {
        output_started(*outcome.output_paths);
      }
    }

    std::unique_ptr<CombinedSelectedFrameSink> combined_sink;
    SelectedFrameSink* selected_sink = additional_selected_frame_sink;
    if (writer && additional_selected_frame_sink != nullptr) {
      combined_sink = std::make_unique<CombinedSelectedFrameSink>(
          *writer, *additional_selected_frame_sink);
      selected_sink = combined_sink.get();
    } else if (writer) {
      selected_sink = writer.get();
    }

    try {
      outcome.processing = processFrames(
          *decoder,
          request.config,
          request.process_options,
          observer,
          cancellation,
          selected_sink,
          frame_preview_sink,
          &outcome.processing);
    } catch (...) {
      // Capture metadata discovered during decoding before the source unwinds,
      // so partial-failure reports describe the decoder that actually ran.
      outcome.video_info = decoder->info();
      throw;
    }
    outcome.video_info = decoder->info();
    outcome.runtime = std::chrono::duration<double>(Clock::now() - started);

    if (writer) {
      if (outcome.processing.processed_frames > 0U) {
        outcome.runtime = writer->finalize(
            request.input_video,
            request.process_options,
            *outcome.video_info,
            outcome.processing,
            outcome.runtime);
        outcome.outputs_finalized = true;
        if (const auto missing = writer->missingGpsCount(); observer && missing) {
          observer->onEvent(WarningEvent{std::to_string(missing)
              + (missing == 1 ? " image saved" : " images saved") + " without a GPS fix"});
        }
      } else {
        writer->discardEmpty();
        outcome.output_paths.reset();
      }
    }
    outcome.status = outcome.processing.cancelled
        ? ExtractionRunStatus::cancelled
        : ExtractionRunStatus::completed;
    return outcome;
  } catch (...) {
    outcome.error = currentExceptionMessage();
  }

  outcome.status = ExtractionRunStatus::failed;
  outcome.runtime = std::chrono::duration<double>(Clock::now() - started);
  if (!writer) {
    return outcome;
  }

  try {
    if (!outcome.processing.selected_frames.empty() && outcome.video_info) {
      outcome.runtime = writer->finalize(
          request.input_video,
          request.process_options,
          *outcome.video_info,
          outcome.processing,
          outcome.runtime,
          outcome.error);
      outcome.outputs_finalized = true;
    } else {
      writer->discardEmpty();
      outcome.output_paths.reset();
    }
  } catch (...) {
    appendError(
        outcome.error,
        "Could not finalize partial output: " + currentExceptionMessage());
  }
  return outcome;
}

ExtractionRunResult runExtraction(
    ExtractionRunRequest request,
    DiagnosticObserver* observer,
    const CancellationToken* cancellation,
    SelectedFrameSink* additional_selected_frame_sink,
    FramePreviewSink* frame_preview_sink,
    RunOutputStartedCallback output_started) {
  return detail::runExtractionWithSource(
      std::move(request),
      [](const ExtractionRunRequest& source_request) {
        const bool adaptive = !source_request.process_options.fixed_frame_interval
            || source_request.config.output.sphere.stabilize;
        return std::make_unique<VideoDecoder>(
            source_request.input_video,
            VideoDecoderOptions{
                .target_analysis_area_px = adaptive
                    ? std::optional<int>{source_request.config.target_analysis_area_px}
                    : std::nullopt,
                .defer_full_bgr = true,
                .software_only = source_request.process_options.software_only});
      },
      observer,
      cancellation,
      additional_selected_frame_sink,
      frame_preview_sink,
      std::move(output_started));
}

}  // namespace frame_extractor
