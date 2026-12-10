#include "recording_internal.h"

#include <algorithm>

namespace huxerui::desktop_capture::detail {

media::VideoFrame ConvertRecordingFrame(const Bitmap& bitmap) {
  const auto visible_width = bitmap.PixelWidth();
  const auto visible_height = bitmap.PixelHeight();
  const auto width = (visible_width + 1) & ~1u;
  const auto height = (visible_height + 1) & ~1u;
  const auto luma_bytes = static_cast<std::size_t>(width) * height;
  auto storage = std::make_shared<Bytes>(luma_bytes + luma_bytes / 2);
  const auto rgba = bitmap.Pixels();
  auto* luma = storage->data();
  auto* chroma = luma + luma_bytes;
  const auto encode = [](double value) {
    return static_cast<std::byte>(std::clamp(static_cast<int>(value + 0.5), 0, 255));
  };

  // Encode sRGB desktop pixels as limited-range BT.709 NV12. Extend the edge into even-sized padding.
  for (std::uint32_t row = 0; row < height; row += 2) {
    for (std::uint32_t column = 0; column < width; column += 2) {
      double cb = 0;
      double cr = 0;
      for (std::uint32_t dy = 0; dy < 2; ++dy) {
        for (std::uint32_t dx = 0; dx < 2; ++dx) {
          const auto source_x = std::min(column + dx, visible_width - 1);
          const auto source_y = std::min(row + dy, visible_height - 1);
          const auto* pixel = rgba.data() + (static_cast<std::size_t>(source_y) * visible_width + source_x) * 4;
          const double alpha = std::to_integer<unsigned>(pixel[3]) / 255.0;
          const double r = std::to_integer<unsigned>(pixel[0]) * alpha;
          const double g = std::to_integer<unsigned>(pixel[1]) * alpha;
          const double b = std::to_integer<unsigned>(pixel[2]) * alpha;
          const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
          luma[static_cast<std::size_t>(row + dy) * width + column + dx] = encode(16 + y * (219.0 / 255));
          cb += (b - y) / 1.8556;
          cr += (r - y) / 1.5748;
        }
      }
      auto* sample = chroma + static_cast<std::size_t>(row / 2) * width + column;
      sample[0] = encode(128 + cb * (56.0 / 255));
      sample[1] = encode(128 + cr * (56.0 / 255));
    }
  }
  const BufferReference pixels(*storage, storage);
  return media::VideoFrame({.width = width, .height = height, .visible = {0, 0, width, height},
                            .pixel_format = media::VideoPixelFormat::NV12, .primaries = media::ColorPrimaries::BT709,
                            .transfer = media::ColorTransfer::SRGB, .matrix = media::ColorMatrix::BT709,
                            .range = media::ColorRange::Limited},
                           {}, std::nullopt, {{pixels.Slice(0, luma_bytes), width, 1},
                                             {pixels.Slice(luma_bytes, luma_bytes / 2), width, 2}});
}

} // namespace huxerui::desktop_capture::detail
