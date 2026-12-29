#include "frame_extractor/detail/cpu_limits.hpp"
#include "hdr.hpp"

#include "av_utils.hpp"

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/csp.h>
}

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace frame_extractor::detail {

std::optional<HdrColor> hdrColor(
    AVColorTransferCharacteristic transfer,
    AVColorPrimaries primaries) {
  if (transfer != AVCOL_TRC_ARIB_STD_B67 && transfer != AVCOL_TRC_SMPTE2084) {
    return std::nullopt;
  }
  if (primaries == AVCOL_PRI_UNSPECIFIED) {
    primaries = AVCOL_PRI_BT2020;
  }
  return HdrColor{
      static_cast<std::uint8_t>(primaries), static_cast<std::uint8_t>(transfer)};
}

namespace {

// Convert linear RGB to XYZ, scaling the primaries to the source white point.
cv::Matx33d rgbToXyz(AVColorPrimaries primaries) {
  const auto* desc = av_csp_primaries_desc_from_id(primaries);
  if (!desc) {
    throw std::runtime_error("Unsupported HDR color primaries");
  }
  const auto xyz = [](AVCIExy xy) {
    const double x = av_q2d(xy.x);
    const double y = av_q2d(xy.y);
    return cv::Vec3d{x / y, 1.0, (1.0 - x - y) / y};
  };
  const auto r = xyz(desc->prim.r);
  const auto g = xyz(desc->prim.g);
  const auto b = xyz(desc->prim.b);
  const cv::Matx33d basis{r[0], g[0], b[0], 1, 1, 1, r[2], g[2], b[2]};
  const auto scale = basis.inv() * xyz(desc->wp);
  return basis * cv::Matx33d::diag(scale);
}

// Match zscale's channel-wise transfer conversion with a 100-nit SDR white.
// The packaged FFmpeg has tonemap but does not require the optional zscale filter.
std::vector<float> linearValues(AVColorTransferCharacteristic transfer) {
  const auto eotf = av_csp_itu_eotf(transfer);
  std::vector<float> values(65536);
  for (std::size_t i = 0; i < values.size(); ++i) {
    const double v = static_cast<double>(i) / 65535.0;
    double rgb[]{v, v, v};
    eotf(1000.0, 0.0, rgb);
    values[i] = static_cast<float>(rgb[0] / 100.0);
  }
  return values;
}

}  // namespace

const std::vector<float>& linearTable(HdrColor color) {
  if (color.transfer == AVCOL_TRC_ARIB_STD_B67) {
    static const auto hlg = linearValues(AVCOL_TRC_ARIB_STD_B67);
    return hlg;
  }
  static const auto pq = linearValues(AVCOL_TRC_SMPTE2084);
  return pq;
}

namespace {

void filterHable(AVFrame& frame) {
  const auto release = [](AVFilterGraph* graph) { avfilter_graph_free(&graph); };
  std::unique_ptr<AVFilterGraph, decltype(release)> graph{avfilter_graph_alloc(), release};
  if (!graph) {
    throw std::bad_alloc{};
  }
  graph->nb_threads = limitedThreads(4);
  const auto add = [&](const char* name, const char* args) {
    const auto* filter = avfilter_get_by_name(name);
    if (!filter) {
      throw std::runtime_error(std::string{"FFmpeg is missing the HDR filter "} + name);
    }
    AVFilterContext* context = nullptr;
    checkAv(avfilter_graph_create_filter(
        &context, filter, name, args, nullptr, graph.get()), "Cannot create HDR filter");
    return context;
  };
  const auto args = "video_size=" + std::to_string(frame.width) + "x"
      + std::to_string(frame.height) + ":pix_fmt=" + std::to_string(frame.format)
      + ":time_base=1/1:pixel_aspect=1/1:colorspace=0:range=full";
  auto* source = add("buffer", args.c_str());
  auto* hable = add("tonemap", "tonemap=hable:peak=10:desat=0");
  auto* sink = add("buffersink", nullptr);
  checkAv(avfilter_link(source, 0, hable, 0), "Cannot connect HDR input");
  checkAv(avfilter_link(hable, 0, sink, 0), "Cannot connect HDR output");
  checkAv(avfilter_graph_config(graph.get(), nullptr), "Cannot configure Hable tone mapping");
  // The source takes the input buffers. Reuse the empty frame for the result.
  checkAv(av_buffersrc_add_frame(source, &frame), "Cannot submit HDR frame");
  checkAv(av_buffersink_get_frame(sink, &frame), "Cannot tone map HDR frame");
}

float* plane(AVFrame& frame, int index, int y) {
  return reinterpret_cast<float*>(frame.data[index] + y * frame.linesize[index]);
}

}  // namespace

cv::Mat toneMapHable(const cv::Mat& bgr16, HdrColor color, ToneMapTarget target) {
  const auto& linear = linearTable(color);
  const cv::Matx33f to709 = rgbToXyz(AVCOL_PRI_BT709).inv()
      * rgbToXyz(static_cast<AVColorPrimaries>(color.primaries));
  auto frame = makeAvFrame();
  frame->format = AV_PIX_FMT_GBRPF32;
  frame->width = bgr16.cols;
  frame->height = bgr16.rows;
  frame->color_trc = AVCOL_TRC_LINEAR;
  frame->color_primaries = AVCOL_PRI_BT709;
  frame->colorspace = AVCOL_SPC_RGB;
  frame->color_range = AVCOL_RANGE_JPEG;
  checkAv(av_frame_get_buffer(frame.get(), 0), "Cannot allocate linear HDR frame");
  cv::parallel_for_(cv::Range{0, frame->height}, [&](const cv::Range& rows) {
    for (int y = rows.start; y < rows.end; ++y) {
      const auto* in = bgr16.ptr<cv::Vec3w>(y);
      auto* g = plane(*frame, 0, y);
      auto* b = plane(*frame, 1, y);
      auto* r = plane(*frame, 2, y);
      for (int x = 0; x < frame->width; ++x) {
        const auto rgb = to709 * cv::Vec3f{
            linear[in[x][2]], linear[in[x][1]], linear[in[x][0]]};
        r[x] = rgb[0];
        g[x] = rgb[1];
        b[x] = rgb[2];
      }
    }
  });

  filterHable(*frame);

  // sRGB and BT.709 share primaries. Apply the destination transfer curve
  // directly to Hable's linear output, before quantizing to either bit depth.
  const auto encodeRows = [&]<typename Sample>(auto transfer) {
    const auto encode = [transfer](float value) {
      return cv::saturate_cast<Sample>(
          static_cast<float>(std::numeric_limits<Sample>::max())
          * transfer(std::clamp(value, 0.0F, 1.0F)));
    };
    cv::Mat result(bgr16.size(), cv::traits::Type<cv::Vec<Sample, 3>>::value);
    cv::parallel_for_(cv::Range{0, frame->height}, [&](const cv::Range& rows) {
      for (int y = rows.start; y < rows.end; ++y) {
        auto* out = result.ptr<cv::Vec<Sample, 3>>(y);
        const auto* g = plane(*frame, 0, y);
        const auto* b = plane(*frame, 1, y);
        const auto* r = plane(*frame, 2, y);
        for (int x = 0; x < frame->width; ++x) {
          out[x] = {encode(b[x]), encode(g[x]), encode(r[x])};
        }
      }
    });
    return result;
  };
  if (target == ToneMapTarget::bt709Video) {
    // Preserve the existing MP4 display encoding (inverse BT.1886, ideal black).
    return encodeRows.operator()<std::uint8_t>([](float v) { return std::pow(v, 1.0F / 2.4F); });
  }
  const auto srgb = [](float v) {
    return v <= 0.0031308F ? 12.92F * v : 1.055F * std::pow(v, 1.0F / 2.4F) - 0.055F;
  };
  return target == ToneMapTarget::srgb16 ? encodeRows.operator()<std::uint16_t>(srgb)
                                         : encodeRows.operator()<std::uint8_t>(srgb);
}

}  // namespace frame_extractor::detail
