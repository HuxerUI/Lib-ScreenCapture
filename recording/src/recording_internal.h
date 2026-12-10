#pragma once

#include "capture_clock.h"

#include <huxerui/desktop_recording.h>
#include <huxerui/media_codec.h>

namespace huxerui::desktop_capture::detail {

inline constexpr std::uint32_t recording_sample_rate = 48'000;

struct TimedPcm {
  CaptureTime first_sample;
  std::uint32_t sample_rate;
  std::uint32_t channels;
  std::vector<std::int16_t> samples;
};

// The recorder polls system audio on the same worker that opens the input.
class SystemAudioInput {
public:
  virtual ~SystemAudioInput() = default;
  virtual std::optional<TimedPcm> Poll() = 0;
};

bool SupportsDefaultOutputAudio();
std::unique_ptr<SystemAudioInput> OpenDefaultOutputAudio();

media::VideoFrame ConvertRecordingFrame(const Bitmap& bitmap);

} // namespace huxerui::desktop_capture::detail
